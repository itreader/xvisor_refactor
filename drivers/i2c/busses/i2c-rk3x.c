/**
 * @file drivers/i2c/busses/i2c-rk3x.c
 * @brief 中文简要说明
 */
/*
 * Driver for I2C adapter in Rockchip RK3xxx SoC
 *
 * Max Schwarz <max.schwarz@online.de>
 * based on the patches by Rockchip Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/spinlock.h>
#include <linux/wait.h>

/* Register Map */
#define REG_CON       0x00 /* control register */
#define REG_CLKDIV    0x04 /* clock divisor register */
#define REG_MRXADDR   0x08 /* slave address for REGISTER_TX */
#define REG_MRXRADDR  0x0c /* slave register address for REGISTER_TX */
#define REG_MTXCNT    0x10 /* number of bytes to be transmitted */
#define REG_MRXCNT    0x14 /* number of bytes to be received */
#define REG_IEN       0x18 /* interrupt enable */
#define REG_IPD       0x1c /* interrupt pending */
#define REG_FCNT      0x20 /* finished count */

/* Data buffer offsets */
#define TXBUFFER_BASE 0x100
#define RXBUFFER_BASE 0x200

/* REG_CON bits */
#define REG_CON_EN    BIT(0)

enum {
    REG_CON_MOD_TX = 0,      /* transmit data */
    REG_CON_MOD_REGISTER_TX, /* select register and restart */
    REG_CON_MOD_RX,          /* receive data */
    REG_CON_MOD_REGISTER_RX, /* broken: transmits read addr AND writes
                              * register addr */
};

#define REG_CON_MOD(mod)     ((mod) << 1)
#define REG_CON_MOD_MASK     (BIT(1) | BIT(2))
#define REG_CON_START        BIT(3)
#define REG_CON_STOP         BIT(4)
#define REG_CON_LASTACK      BIT(5) /* 1: send NACK after last received byte */
#define REG_CON_ACTACK       BIT(6) /* 1: stop if NACK is received */

#define REG_CON_TUNING_MASK  GENMASK_ULL(15, 8)

#define REG_CON_SDA_CFG(cfg) ((cfg) << 8)
#define REG_CON_STA_CFG(cfg) ((cfg) << 12)
#define REG_CON_STO_CFG(cfg) ((cfg) << 14)

/* REG_MRXADDR bits */
#define REG_MRXADDR_VALID(x) BIT(24 + (x)) /* [x*8+7:x*8] of MRX[R]ADDR valid */

/* REG_IEN/REG_IPD bits */
#define REG_INT_BTF          BIT(0) /* a byte was transmitted */
#define REG_INT_BRF          BIT(1) /* a byte was received */
#define REG_INT_MBTF         BIT(2) /* master data transmit finished */
#define REG_INT_MBRF         BIT(3) /* master data receive finished */
#define REG_INT_START        BIT(4) /* START condition generated */
#define REG_INT_STOP         BIT(5) /* STOP condition generated */
#define REG_INT_NAKRCV       BIT(6) /* NACK received */
#define REG_INT_ALL          0xff

/* Disable i2c all irqs */
#define IEN_ALL_DISABLE      0

/* Constants */
#define WAIT_TIMEOUT         1000         /* ms */
#define DEFAULT_SCL_RATE     (100 * 1000) /* Hz */

/**
 * struct i2c_spec_values:
 * - min_hold_start_ns: min hold time (repeated) START condition
 * - min_low_ns: min LOW period of the SCL clock
 * - min_high_ns: min HIGH period of the SCL cloc
 * - min_setup_start_ns: min set-up time for a repeated START conditio
 * - max_data_hold_ns: max data hold time
 * - min_data_setup_ns: min data set-up time
 * - min_setup_stop_ns: min set-up time for STOP condition
 * - min_hold_buffer_ns: min bus free time between a STOP and
 * START condition
 */
struct i2c_spec_values {
    uint64_t min_hold_start_ns;
    uint64_t min_low_ns;
    uint64_t min_high_ns;
    uint64_t min_setup_start_ns;
    uint64_t max_data_hold_ns;
    uint64_t min_data_setup_ns;
    uint64_t min_setup_stop_ns;
    uint64_t min_hold_buffer_ns;
};

static const struct i2c_spec_values standard_mode_spec = {
    .min_hold_start_ns  = 4000,
    .min_low_ns         = 4700,
    .min_high_ns        = 4000,
    .min_setup_start_ns = 4700,
    .max_data_hold_ns   = 3450,
    .min_data_setup_ns  = 250,
    .min_setup_stop_ns  = 4000,
    .min_hold_buffer_ns = 4700,
};

static const struct i2c_spec_values fast_mode_spec = {
    .min_hold_start_ns  = 600,
    .min_low_ns         = 1300,
    .min_high_ns        = 600,
    .min_setup_start_ns = 600,
    .max_data_hold_ns   = 900,
    .min_data_setup_ns  = 100,
    .min_setup_stop_ns  = 600,
    .min_hold_buffer_ns = 1300,
};

static const struct i2c_spec_values fast_mode_plus_spec = {
    .min_hold_start_ns  = 260,
    .min_low_ns         = 500,
    .min_high_ns        = 260,
    .min_setup_start_ns = 260,
    .max_data_hold_ns   = 400,
    .min_data_setup_ns  = 50,
    .min_setup_stop_ns  = 260,
    .min_hold_buffer_ns = 500,
};

/**
 * struct rk3x_i2c_calced_timings:
 * - div_low: Divider output for low
 * - div_high: Divider output for high
 * - tuning: Used to adjust setup/hold data time,
 * setup/hold start time and setup stop time for
 * v1's calc_timings, the tuning should all be 0
 * for old hardware anyone using v0's calc_timings.
 */
struct rk3x_i2c_calced_timings {
    uint64_t div_low;
    uint64_t div_high;
    uint32_t tuning;
};

enum rk3x_i2c_state {
    STATE_IDLE,
    STATE_START,
    STATE_READ,
    STATE_WRITE,
    STATE_STOP
};

/**
 * - grf_offset: offset inside the grf regmap for setting the i2c type
 * - calc_timings: Callback function for i2c timing information calculated
 */
struct rk3x_i2c_soc_data {
    int grf_offset;
    int (*calc_timings)(uint64_t, struct i2c_timings *, struct rk3x_i2c_calced_timings *);
};

/**
 * struct rk3x_i2c - private data of the controller
 * - adap: corresponding I2C adapter
 * - dev: device for this controller
 * - soc_data: related soc data struct
 * - regs: virtual memory area
 * - clk: function clk for rk3399 or function & Bus clks for others
 * - pclk: Bus clk for rk3399
 * - clock_rate_nb: i2c clk rate change notify
 * - t: I2C known timing information
 * - lock: spinlock for the i2c bus
 * - wait: the waitqueue to wait for i2c transfer
 * - busy: the condition for the event to wait for
 * - msg: current i2c message
 * - addr: addr of i2c slave device
 * - mode: mode of i2c transfer
 * - is_last_msg: flag determines whether it is the last msg in this transfer
 * - state: state of i2c transfer
 * - processed: byte length which has been send or received
 * - error: error code for i2c transfer
 * - i2c_restart_nb: make sure the i2c transfer to be finished
 */
struct rk3x_i2c {
    struct i2c_adapter        adap;
    struct device            *dev;
    struct rk3x_i2c_soc_data *soc_data;

    /* Hardware resources */
    void __iomem         *regs;
    struct clk           *clk;
    struct clk           *pclk;
    struct notifier_block clock_rate_nb;

    /* Settings */
    struct i2c_timings t;

    /* Synchronization & notification */
    spinlock_t        lock;
    wait_queue_head_t wait;
    bool              busy;

    /* Current message */
    struct i2c_msg *msg;
    uint8_t         addr;
    uint32_t        mode;
    bool            is_last_msg;

    /* I2C state machine */
    enum rk3x_i2c_state state;
    uint32_t            processed;
    int                 error;
    uint32_t            suspended : 1;

    struct notifier_block i2c_restart_nb;
};

/**
 * @brief 写 RK3x I2C 控制器寄存器
 *
 * @details 把 value 写入 i2c->regs 加 offset 处。
 *
 * @param[in] i2c    控制器私有数据
 * @param[in] value  要写入的 32 位值
 * @param[in] offset 寄存器偏移
 */

static inline void i2c_writel(struct rk3x_i2c *i2c, uint32_t value, uint32_t offset)
{
    writel(value, i2c->regs + offset);
}

/**
 * @brief 读 RK3x I2C 控制器寄存器
 *
 * @param[in] i2c    控制器私有数据
 * @param[in] offset 寄存器偏移
 *
 * @return 寄存器当前值
 */

static inline uint32_t i2c_readl(struct rk3x_i2c *i2c, uint32_t offset)
{
    return readl(i2c->regs + offset);
}

/**
 * @brief 清除全部中断挂起位
 *
 * @details 向 REG_IPD 写入 REG_INT_ALL（0xff），该寄存器为写 1 清零。
 *
 * @param[in] i2c 控制器私有数据
 */
static inline void rk3x_i2c_clean_ipd(struct rk3x_i2c *i2c)
{
    i2c_writel(i2c, REG_INT_ALL, REG_IPD);
}

/**
 * @brief 关闭控制器的全部中断
 *
 * @details 向 REG_IEN 写入 IEN_ALL_DISABLE（0）。
 *
 * @param[in] i2c 控制器私有数据
 */

static inline void rk3x_i2c_disable_irq(struct rk3x_i2c *i2c)
{
    i2c_writel(i2c, IEN_ALL_DISABLE, REG_IEN);
}

/**
 * @brief 关闭 I2C 控制器
 *
 * @details 读 REG_CON，仅保留 tuning 字段（bit15:8），其余位
 *          （EN、模式、START、STOP、ACK 控制）全部清零后写回。
 *
 * @param[in] i2c 控制器私有数据
 */

static inline void rk3x_i2c_disable(struct rk3x_i2c *i2c)
{
    uint32_t val = i2c_readl(i2c, REG_CON) & REG_CON_TUNING_MASK;

    i2c_writel(i2c, val, REG_CON);
}

/**
 * @brief 发起 START 条件
 *
 * @details 实现要点：
 *          - 保留 REG_CON 的 tuning 字段，使能 START 中断；
 *          - 置 EN、当前传输模式与 START 位；
 *          - 若消息未设置 I2C_M_IGNORE_NAK，则同时置 ACTACK，
 *            收到 NACK 时硬件自动停止；
 *          - 硬件产生 START 条件后触发 REG_INT_START 中断。
 *
 * @param[in] i2c 控制器私有数据，i2c->msg 与 i2c->mode 必须已设置
 */
static void rk3x_i2c_start(struct rk3x_i2c *i2c)
{
    uint32_t val = i2c_readl(i2c, REG_CON) & REG_CON_TUNING_MASK;

    i2c_writel(i2c, REG_INT_START, REG_IEN);

    /* enable adapter with correct mode, send START condition */
    val |= REG_CON_EN | REG_CON_MOD(i2c->mode) | REG_CON_START;

    /* if we want to react to NACK, set ACTACK bit */
    if (!(i2c->msg->flags & I2C_M_IGNORE_NAK)) {
        val |= REG_CON_ACTACK;
    }

    i2c_writel(i2c, val, REG_CON);
}

/**
 * @brief 结束当前消息或整个传输
 *
 * @details 实现要点：
 *          - 先复位 processed、msg 并记录 error；
 *          - 若 is_last_msg 为真：使能 STOP 中断、状态转为 STATE_STOP，
 *            并在 REG_CON 中置 STOP 位，等待中断确认；
 *          - 否则：清 busy、状态回到 STATE_IDLE，仅保留 tuning 字段
 *            以复位硬件内部状态（硬件不支持重复 START，用普通 START
 *            模拟），然后唤醒等待队列让 rk3x_i2c_xfer() 继续下一条消息。
 *
 * @param[in] i2c   控制器私有数据
 * @param[in] error 本次传输要上报的错误码，0 表示成功
 */
static void rk3x_i2c_stop(struct rk3x_i2c *i2c, int error)
{
    uint32_t ctrl;

    i2c->processed = 0;
    i2c->msg       = NULL;
    i2c->error     = error;

    if (i2c->is_last_msg) {
        /* Enable stop interrupt */
        i2c_writel(i2c, REG_INT_STOP, REG_IEN);

        i2c->state = STATE_STOP;

        ctrl       = i2c_readl(i2c, REG_CON);
        ctrl |= REG_CON_STOP;
        i2c_writel(i2c, ctrl, REG_CON);
    } else {
        /* Signal rk3x_i2c_xfer to start the next message. */
        i2c->busy  = false;
        i2c->state = STATE_IDLE;

        /*
         * The HW is actually not capable of REPEATED START. But we can
         * get the intended effect by resetting its internal state
         * and issuing an ordinary START.
         */
        ctrl       = i2c_readl(i2c, REG_CON) & REG_CON_TUNING_MASK;
        i2c_writel(i2c, ctrl, REG_CON);

        /* signal that we are finished with the current msg */
        wake_up(&i2c->wait);
    }
}

/**
 * @brief 为当前消息准备一次读取
 *
 * @details 实现要点：
 *          - 计算剩余长度，硬件单次最多读 32 字节：超过 32 时截断为 32
 *            并清除 LASTACK（读完本块后回 ACK）；不超过 32 时置 LASTACK
 *            （最后一个字节回 NACK）；
 *          - 若不是首块（processed 非 0），强制切换到普通 RX 模式；
 *          - 写回 REG_CON 并把块长度写入 REG_MRXCNT。
 *
 * @param[in] i2c 控制器私有数据，i2c->msg 必须有效
 */
static void rk3x_i2c_prepare_read(struct rk3x_i2c *i2c)
{
    uint32_t len = i2c->msg->len - i2c->processed;
    uint32_t con;

    con = i2c_readl(i2c, REG_CON);

    /*
     * The hw can read up to 32 bytes at a time. If we need more than one
     * chunk, send an ACK after the last byte of the current chunk.
     */
    if (len > 32) {
        len = 32;
        con &= ~REG_CON_LASTACK;
    } else {
        con |= REG_CON_LASTACK;
    }

    /* make sure we are in plain RX mode if we read a second chunk */
    if (i2c->processed != 0) {
        con &= ~REG_CON_MOD_MASK;
        con |= REG_CON_MOD(REG_CON_MOD_RX);
    }

    i2c_writel(i2c, con, REG_CON);
    i2c_writel(i2c, len, REG_MRXCNT);
}

/**
 * @brief 把待发送数据装入硬件发送缓冲
 *
 * @details 实现要点：
 *          - 发送缓冲为 8 个 32 位字，每字最多打包 4 字节；
 *          - 首个字节位置填入从机地址 (addr & 0x7f) << 1，其余字节
 *            从 msg->buf 依次取出并推进 processed；
 *          - 内层遇到“已到消息末尾且已装入过字节”即停止，外层在
 *            processed 达到 msg->len 时提前结束；
 *          - 最后把实际装入的字节数写入 REG_MTXCNT 启动发送。
 *
 * @param[in] i2c 控制器私有数据，i2c->msg 必须有效
 */
static void rk3x_i2c_fill_transmit_buf(struct rk3x_i2c *i2c)
{
    uint32_t i, j;
    uint32_t cnt = 0;
    uint32_t val;
    uint8_t  byte;

    for (i = 0; i < 8; ++i) {
        val = 0;

        for (j = 0; j < 4; ++j) {
            if ((i2c->processed == i2c->msg->len) && (cnt != 0)) {
                break;
            }

            if (i2c->processed == 0 && cnt == 0) {
                byte = (i2c->addr & 0x7f) << 1;
            } else {
                byte = i2c->msg->buf[i2c->processed++];
            }

            val |= byte << (j * 8);
            cnt++;
        }

        i2c_writel(i2c, val, TXBUFFER_BASE + 4 * i);

        if (i2c->processed == i2c->msg->len) {
            break;
        }
    }

    i2c_writel(i2c, cnt, REG_MTXCNT);
}

/**
 * @brief 处理 STATE_START 状态的中断
 *
 * @details 实现要点：
 *          - 若挂起位中没有 START，说明时序异常：以 -EIO 结束传输、
 *            打印告警并清除全部挂起位；
 *          - 正常时确认 START 中断、清除 REG_CON 的 START 位；
 *          - 发送模式：使能 MBTF 与 NAKRCV 中断，状态转 STATE_WRITE，
 *            并填充发送缓冲；
 *          - 其余模式一律按接收处理：使能 MBRF 与 NAKRCV 中断，
 *            状态转 STATE_READ，并调用 rk3x_i2c_prepare_read()。
 *
 * @param[in] i2c 控制器私有数据
 * @param[in] ipd 本次读到的中断挂起位
 */

static void rk3x_i2c_handle_start(struct rk3x_i2c *i2c, uint32_t ipd)
{
    if (!(ipd & REG_INT_START)) {
        rk3x_i2c_stop(i2c, -EIO);
        dev_warn(i2c->dev, "unexpected irq in START: 0x%x\n", ipd);
        rk3x_i2c_clean_ipd(i2c);
        return;
    }

    /* ack interrupt */
    i2c_writel(i2c, REG_INT_START, REG_IPD);

    /* disable start bit */
    i2c_writel(i2c, i2c_readl(i2c, REG_CON) & ~REG_CON_START, REG_CON);

    /* enable appropriate interrupts and transition */
    if (i2c->mode == REG_CON_MOD_TX) {
        i2c_writel(i2c, REG_INT_MBTF | REG_INT_NAKRCV, REG_IEN);
        i2c->state = STATE_WRITE;
        rk3x_i2c_fill_transmit_buf(i2c);
    } else {
        /* in any other case, we are going to be reading. */
        i2c_writel(i2c, REG_INT_MBRF | REG_INT_NAKRCV, REG_IEN);
        i2c->state = STATE_READ;
        rk3x_i2c_prepare_read(i2c);
    }
}

/**
 * @brief 处理 STATE_WRITE 状态的中断
 *
 * @details 实现要点：
 *          - 若不是 MBTF（发送完成）中断，以 -EIO 结束传输、打印错误
 *            并清除挂起位；
 *          - 确认 MBTF 后，若 processed 已达消息长度则调用
 *            rk3x_i2c_stop() 收尾，否则继续填充发送缓冲。
 *
 * @param[in] i2c 控制器私有数据
 * @param[in] ipd 本次读到的中断挂起位
 */

static void rk3x_i2c_handle_write(struct rk3x_i2c *i2c, uint32_t ipd)
{
    if (!(ipd & REG_INT_MBTF)) {
        rk3x_i2c_stop(i2c, -EIO);
        dev_err(i2c->dev, "unexpected irq in WRITE: 0x%x\n", ipd);
        rk3x_i2c_clean_ipd(i2c);
        return;
    }

    /* ack interrupt */
    i2c_writel(i2c, REG_INT_MBTF, REG_IPD);

    /* are we finished? */
    if (i2c->processed == i2c->msg->len) {
        rk3x_i2c_stop(i2c, i2c->error);
    } else {
        rk3x_i2c_fill_transmit_buf(i2c);
    }
}

/**
 * @brief 处理 STATE_READ 状态的中断
 *
 * @details 实现要点：
 *          - 只关心 MBRF（接收完成）中断，其他挂起位直接忽略并返回；
 *          - 确认中断后按剩余长度截断到最多 32 字节；
 *          - 每 4 字节从接收缓冲取一个 32 位字，按小端顺序拆成字节
 *            写入 msg->buf 并推进 processed；
 *          - 若已收满则 rk3x_i2c_stop() 收尾，否则为下一块调用
 *            rk3x_i2c_prepare_read()。
 *
 * @param[in] i2c 控制器私有数据
 * @param[in] ipd 本次读到的中断挂起位
 */

static void rk3x_i2c_handle_read(struct rk3x_i2c *i2c, uint32_t ipd)
{
    uint32_t i;
    uint32_t len = i2c->msg->len - i2c->processed;
#if 0
    uint32_t uninitialized_var(val);
#else
    uint32_t val = val;
#endif
    uint8_t byte;

    /* we only care for MBRF here. */
    if (!(ipd & REG_INT_MBRF)) {
        return;
    }

    /* ack interrupt */
    i2c_writel(i2c, REG_INT_MBRF, REG_IPD);

    /* Can only handle a maximum of 32 bytes at a time */
    if (len > 32) {
        len = 32;
    }

    /* read the data from receive buffer */
    for (i = 0; i < len; ++i) {
        if (i % 4 == 0) {
            val = i2c_readl(i2c, RXBUFFER_BASE + (i / 4) * 4);
        }

        byte                            = (val >> ((i % 4) * 8)) & 0xff;
        i2c->msg->buf[i2c->processed++] = byte;
    }

    /* are we finished? */
    if (i2c->processed == i2c->msg->len) {
        rk3x_i2c_stop(i2c, i2c->error);
    } else {
        rk3x_i2c_prepare_read(i2c);
    }
}

/**
 * @brief 处理 STATE_STOP 状态的中断
 *
 * @details 实现要点：
 *          - 若不是 STOP 中断，以 -EIO 结束传输、打印错误并清挂起位；
 *          - 确认 STOP 中断并清除 REG_CON 的 STOP 位；
 *          - 清 busy、状态回到 STATE_IDLE，唤醒等待传输完成的
 *            rk3x_i2c_xfer()。
 *
 * @param[in] i2c 控制器私有数据
 * @param[in] ipd 本次读到的中断挂起位
 */

static void rk3x_i2c_handle_stop(struct rk3x_i2c *i2c, uint32_t ipd)
{
    uint32_t con;

    if (!(ipd & REG_INT_STOP)) {
        rk3x_i2c_stop(i2c, -EIO);
        dev_err(i2c->dev, "unexpected irq in STOP: 0x%x\n", ipd);
        rk3x_i2c_clean_ipd(i2c);
        return;
    }

    /* ack interrupt */
    i2c_writel(i2c, REG_INT_STOP, REG_IPD);

    /* disable STOP bit */
    con = i2c_readl(i2c, REG_CON);
    con &= ~REG_CON_STOP;
    i2c_writel(i2c, con, REG_CON);

    i2c->busy  = false;
    i2c->state = STATE_IDLE;

    /* signal rk3x_i2c_xfer that we are finished */
    wake_up(&i2c->wait);
}

/**
 * @brief RK3x I2C 中断处理函数
 *
 * @details 实现要点：
 *          - 取锁后读取 REG_IPD；若状态为 IDLE，打印告警、清挂起位
 *            并直接返回；
 *          - 忽略 BRF/BTF 位；若出现 NAKRCV，先确认并清除该位，
 *            在未设置 I2C_M_IGNORE_NAK 时以 -ENXIO 结束传输；
 *          - 若已无待处理位则返回；
 *          - 否则按 state 分派到 START/WRITE/READ/STOP 处理函数；
 *          - 全程持锁，返回 IRQ_HANDLED。
 *
 * @param[in] irqno  中断号（未使用）
 * @param[in] dev_id 注册时传入的 rk3x_i2c 指针
 *
 * @return IRQ_HANDLED
 */

static irqreturn_t rk3x_i2c_irq(int irqno, void *dev_id)
{
    struct rk3x_i2c *i2c = dev_id;
    uint32_t         ipd;

    spin_lock(&i2c->lock);

    ipd = i2c_readl(i2c, REG_IPD);

    if (i2c->state == STATE_IDLE) {
        dev_warn(i2c->dev, "irq in STATE_IDLE, ipd = 0x%x\n", ipd);
        rk3x_i2c_clean_ipd(i2c);
        goto out;
    }

    dev_dbg(i2c->dev, "IRQ: state %d, ipd: %x\n", i2c->state, ipd);

    /* Clean interrupt bits we don't care about */
    ipd &= ~(REG_INT_BRF | REG_INT_BTF);

    if (ipd & REG_INT_NAKRCV) {
        /*
         * We got a NACK in the last operation. Depending on whether
         * IGNORE_NAK is set, we have to stop the operation and report
         * an error.
         */
        i2c_writel(i2c, REG_INT_NAKRCV, REG_IPD);

        ipd &= ~REG_INT_NAKRCV;

        if (!(i2c->msg->flags & I2C_M_IGNORE_NAK)) {
            rk3x_i2c_stop(i2c, -ENXIO);
            goto out;
        }
    }

    /* is there anything left to handle? */
    if ((ipd & REG_INT_ALL) == 0) {
        goto out;
    }

    switch (i2c->state) {
        case STATE_START:
            rk3x_i2c_handle_start(i2c, ipd);
            break;

        case STATE_WRITE:
            rk3x_i2c_handle_write(i2c, ipd);
            break;

        case STATE_READ:
            rk3x_i2c_handle_read(i2c, ipd);
            break;

        case STATE_STOP:
            rk3x_i2c_handle_stop(i2c, ipd);
            break;

        case STATE_IDLE:
            break;
        default:
            break;
    }

out:
    spin_unlock(&i2c->lock);
    return IRQ_HANDLED;
}

/**
 * @brief 按目标速率选择 I2C 规范时序参数
 *
 * @details 速率不超过 100kHz 用标准模式；不超过 400kHz 用快速模式；
 *          更高则用快速模式增强（Fast-mode Plus）。
 *
 * @param[in] speed 目标 SCL 频率（Hz）
 *
 * @return 指向对应静态规范表的指针
 */
static const struct i2c_spec_values *rk3x_i2c_get_spec(uint32_t speed)
{
    if (speed <= 100000) {
        return &standard_mode_spec;
    } else if (speed <= 400000) {
        return &fast_mode_spec;
    } else {
        return &fast_mode_plus_spec;
    }
}

/**
 * @brief 计算 v0 硬件所需的分频值
 *
 * @details 实现要点：
 *          - 仅支持标准/快速模式：bus_freq_hz 被钳位到 1000..400000，
 *            越界时触发 WARN 并就地修正；
 *          - 计入上升/下降时间，并按“SDA 在 7/8 高电平处释放、SCL 保持
 *            2 倍高电平”的硬件行为修正最小高电平时间；
 *          - 由时钟频率与目标速率求最小总分频，由保持时间要求求
 *            最小低/高分频；保持时间占优时直接采用，否则把多余分频
 *            按低电平优先的比例分配；
 *          - 减去硬件隐含的 +1，tuning 置 0（v0 不更新 tuning 字段）；
 *          - 分频超过 0xffff 时截断并返回 -EINVAL。
 *
 * @param[in]  clock_rate I2C 输入时钟频率（Hz）
 * @param[in]  t          已知时序信息，可能被就地钳位修正
 * @param[out] t_calc     计算出的低/高分频与 tuning 值
 *
 * @return 0 表示成功；-EINVAL 表示目标速率过低，已返回尽力而为的分频
 */
static int rk3x_i2c_v0_calc_timings(uint64_t clock_rate, struct i2c_timings *t, struct rk3x_i2c_calced_timings *t_calc)
{
    uint64_t min_low_ns, min_high_ns;
    uint64_t max_low_ns, min_total_ns;

    uint64_t clock_rate_khz, scl_rate_khz;

    uint64_t min_low_div, min_high_div;
    uint64_t max_low_div;

    uint64_t min_div_for_hold, min_total_div;
    uint64_t extra_div, extra_low_div, ideal_low_div;

    uint64_t                      data_hold_buffer_ns = 50;
    const struct i2c_spec_values *spec;
    int                           ret = 0;

    /* Only support standard-mode and fast-mode */
    if (WARN_ON(t->bus_freq_hz > 400000)) {
        t->bus_freq_hz = 400000;
    }

    /* prevent scl_rate_khz from becoming 0 */
    if (WARN_ON(t->bus_freq_hz < 1000)) {
        t->bus_freq_hz = 1000;
    }

    /*
     * min_low_ns:  The minimum number of ns we need to hold low to
     *      meet I2C specification, should include fall time.
     * min_high_ns: The minimum number of ns we need to hold high to
     *      meet I2C specification, should include rise time.
     * max_low_ns:  The maximum number of ns we can hold low to meet
     *      I2C specification.
     *
     * Note: max_low_ns should be (maximum data hold time * 2 - buffer)
     *   This is because the i2c host on Rockchip holds the data line
     *   for half the low time.
     */
    spec             = rk3x_i2c_get_spec(t->bus_freq_hz);
    min_high_ns      = t->scl_rise_ns + spec->min_high_ns;

    /*
     * Timings for repeated start:
     * - controller appears to drop SDA at .875x (7/8) programmed clk high.
     * - controller appears to keep SCL high for 2x programmed clk high.
     *
     * We need to account for those rules in picking our "high" time so
     * we meet tSU;STA and tHD;STA times.
     */
    min_high_ns      = max(min_high_ns, DIV_ROUND_UP((t->scl_rise_ns + spec->min_setup_start_ns) * 1000, 875));
    min_high_ns      = max(min_high_ns, DIV_ROUND_UP((t->scl_rise_ns + spec->min_setup_start_ns + t->sda_fall_ns + spec->min_high_ns), 2));

    min_low_ns       = t->scl_fall_ns + spec->min_low_ns;
    max_low_ns       = spec->max_data_hold_ns * 2 - data_hold_buffer_ns;
    min_total_ns     = min_low_ns + min_high_ns;

    /* Adjust to avoid overflow */
    clock_rate_khz   = DIV_ROUND_UP(clock_rate, 1000);
    scl_rate_khz     = t->bus_freq_hz / 1000;

    /*
     * We need the total div to be >= this number
     * so we don't clock too fast.
     */
    min_total_div    = DIV_ROUND_UP(clock_rate_khz, scl_rate_khz * 8);

    /* These are the min dividers needed for min hold times. */
    min_low_div      = DIV_ROUND_UP(clock_rate_khz * min_low_ns, 8 * 1000000);
    min_high_div     = DIV_ROUND_UP(clock_rate_khz * min_high_ns, 8 * 1000000);
    min_div_for_hold = (min_low_div + min_high_div);

    /*
     * This is the maximum divider so we don't go over the maximum.
     * We don't round up here (we round down) since this is a maximum.
     */
    max_low_div      = clock_rate_khz * max_low_ns / (8 * 1000000);

    if (min_low_div > max_low_div) {
        WARN_ONCE(true, "Conflicting, min_low_div %lu, max_low_div %lu\n", min_low_div, max_low_div);
        max_low_div = min_low_div;
    }

    if (min_div_for_hold > min_total_div) {
        /*
         * Time needed to meet hold requirements is important.
         * Just use that.
         */
        t_calc->div_low  = min_low_div;
        t_calc->div_high = min_high_div;
    } else {
        /*
         * We've got to distribute some time among the low and high
         * so we don't run too fast.
         */
        extra_div     = min_total_div - min_div_for_hold;

        /*
         * We'll try to split things up perfectly evenly,
         * biasing slightly towards having a higher div
         * for low (spend more time low).
         */
        ideal_low_div = DIV_ROUND_UP(clock_rate_khz * min_low_ns, scl_rate_khz * 8 * min_total_ns);

        /* Don't allow it to go over the maximum */
        if (ideal_low_div > max_low_div) {
            ideal_low_div = max_low_div;
        }

        /*
         * Handle when the ideal low div is going to take up
         * more than we have.
         */
        if (ideal_low_div > min_low_div + extra_div) {
            ideal_low_div = min_low_div + extra_div;
        }

        /* Give low the "ideal" and give high whatever extra is left */
        extra_low_div    = ideal_low_div - min_low_div;
        t_calc->div_low  = ideal_low_div;
        t_calc->div_high = min_high_div + (extra_div - extra_low_div);
    }

    /*
     * Adjust to the fact that the hardware has an implicit "+1".
     * NOTE: Above calculations always produce div_low > 0 and div_high > 0.
     */
    t_calc->div_low--;
    t_calc->div_high--;

    /* Give the tuning value 0, that would not update con register */
    t_calc->tuning = 0;

    /* Maximum divider supported by hw is 0xffff */
    if (t_calc->div_low > 0xffff) {
        t_calc->div_low = 0xffff;
        ret             = -EINVAL;
    }

    if (t_calc->div_high > 0xffff) {
        t_calc->div_high = 0xffff;
        ret              = -EINVAL;
    }

    return ret;
}

/**
 * @brief 计算 v1 硬件所需的分频与 tuning 值
 *
 * @details 实现要点：
 *          - 支持标准/快速/快速增强模式：bus_freq_hz 被钳位到
 *            1000..1000000，越界时触发 WARN 并就地修正；
 *          - 最小高/低分频均不小于 2（否则硬件不输出 SCL）；
 *          - 保持时间需求不小于总需求时直接采用最小分频，否则按
 *            最小低/高分频的比例分配多余分频；
 *          - 从 3 递减搜索 SDA 更新配置，使数据保持时间小于规范上限
 *            且建立时间大于规范下限；
 *          - 由上升时间与规范值推导 START/STOP 建立配置，并按
 *            REG_CON_SDA_CFG/STA_CFG/STO_CFG 编码（各自先减 1）后
 *            写入 tuning；
 *          - 分频减 1，超过 0xffff 时截断并返回 -EINVAL。
 *
 * @param[in]  clock_rate I2C 输入时钟频率（Hz）
 * @param[in]  t          已知时序信息，可能被就地钳位修正
 * @param[out] t_calc     计算出的低/高分频与 tuning 值
 *
 * @return 0 表示成功；-EINVAL 表示目标速率过低，已返回尽力而为的分频
 */
static int rk3x_i2c_v1_calc_timings(uint64_t clock_rate, struct i2c_timings *t, struct rk3x_i2c_calced_timings *t_calc)
{
    uint64_t min_low_ns, min_high_ns;
    uint64_t min_setup_start_ns, min_setup_data_ns;
    uint64_t min_setup_stop_ns, max_hold_data_ns;

    uint64_t clock_rate_khz, scl_rate_khz;

    uint64_t min_low_div, min_high_div;

    uint64_t min_div_for_hold, min_total_div;
    uint64_t extra_div, extra_low_div;
    uint64_t sda_update_cfg, stp_sta_cfg, stp_sto_cfg;

    const struct i2c_spec_values *spec;
    int                           ret = 0;

    /* Support standard-mode, fast-mode and fast-mode plus */
    if (WARN_ON(t->bus_freq_hz > 1000000)) {
        t->bus_freq_hz = 1000000;
    }

    /* prevent scl_rate_khz from becoming 0 */
    if (WARN_ON(t->bus_freq_hz < 1000)) {
        t->bus_freq_hz = 1000;
    }

    /*
     * min_low_ns: The minimum number of ns we need to hold low to
     *         meet I2C specification, should include fall time.
     * min_high_ns: The minimum number of ns we need to hold high to
     *          meet I2C specification, should include rise time.
     */
    spec             = rk3x_i2c_get_spec(t->bus_freq_hz);

    /* calculate min-divh and min-divl */
    clock_rate_khz   = DIV_ROUND_UP(clock_rate, 1000);
    scl_rate_khz     = t->bus_freq_hz / 1000;
    min_total_div    = DIV_ROUND_UP(clock_rate_khz, scl_rate_khz * 8);

    min_high_ns      = t->scl_rise_ns + spec->min_high_ns;
    min_high_div     = DIV_ROUND_UP(clock_rate_khz * min_high_ns, 8 * 1000000);

    min_low_ns       = t->scl_fall_ns + spec->min_low_ns;
    min_low_div      = DIV_ROUND_UP(clock_rate_khz * min_low_ns, 8 * 1000000);

    /*
     * Final divh and divl must be greater than 0, otherwise the
     * hardware would not output the i2c clk.
     */
    min_high_div     = (min_high_div < 1) ? 2 : min_high_div;
    min_low_div      = (min_low_div < 1) ? 2 : min_low_div;

    /* These are the min dividers needed for min hold times. */
    min_div_for_hold = (min_low_div + min_high_div);

    /*
     * This is the maximum divider so we don't go over the maximum.
     * We don't round up here (we round down) since this is a maximum.
     */
    if (min_div_for_hold >= min_total_div) {
        /*
         * Time needed to meet hold requirements is important.
         * Just use that.
         */
        t_calc->div_low  = min_low_div;
        t_calc->div_high = min_high_div;
    } else {
        /*
         * We've got to distribute some time among the low and high
         * so we don't run too fast.
         * We'll try to split things up by the scale of min_low_div and
         * min_high_div, biasing slightly towards having a higher div
         * for low (spend more time low).
         */
        extra_div        = min_total_div - min_div_for_hold;
        extra_low_div    = DIV_ROUND_UP(min_low_div * extra_div, min_div_for_hold);

        t_calc->div_low  = min_low_div + extra_low_div;
        t_calc->div_high = min_high_div + (extra_div - extra_low_div);
    }

    /*
     * calculate sda data hold count by the rules, data_upd_st:3
     * is a appropriate value to reduce calculated times.
     */
    for (sda_update_cfg = 3; sda_update_cfg > 0; sda_update_cfg--) {
        max_hold_data_ns  = DIV_ROUND_UP((sda_update_cfg * (t_calc->div_low) + 1) * 1000000, clock_rate_khz);
        min_setup_data_ns = DIV_ROUND_UP(((8 - sda_update_cfg) * (t_calc->div_low) + 1) * 1000000, clock_rate_khz);

        if ((max_hold_data_ns < spec->max_data_hold_ns) && (min_setup_data_ns > spec->min_data_setup_ns)) {
            break;
        }
    }

    /* calculate setup start config */
    min_setup_start_ns = t->scl_rise_ns + spec->min_setup_start_ns;
    stp_sta_cfg        = DIV_ROUND_UP(clock_rate_khz * min_setup_start_ns - 1000000, 8 * 1000000 * (t_calc->div_high));

    /* calculate setup stop config */
    min_setup_stop_ns  = t->scl_rise_ns + spec->min_setup_stop_ns;
    stp_sto_cfg        = DIV_ROUND_UP(clock_rate_khz * min_setup_stop_ns - 1000000, 8 * 1000000 * (t_calc->div_high));

    t_calc->tuning     = REG_CON_SDA_CFG(--sda_update_cfg) | REG_CON_STA_CFG(--stp_sta_cfg) | REG_CON_STO_CFG(--stp_sto_cfg);

    t_calc->div_low--;
    t_calc->div_high--;

    /* Maximum divider supported by hw is 0xffff */
    if (t_calc->div_low > 0xffff) {
        t_calc->div_low = 0xffff;
        ret             = -EINVAL;
    }

    if (t_calc->div_high > 0xffff) {
        t_calc->div_high = 0xffff;
        ret              = -EINVAL;
    }

    return ret;
}

/**
 * @brief 按给定输入时钟重新配置 SCL 分频
 *
 * @details 实现要点：
 *          - 调用 SoC 相关的 calc_timings 计算分频，失败仅告警；
 *          - 临时使能 pclk，在锁内保留 REG_CON 的 tuning 字段并写入
 *            新 tuning，再把高/低分频写入 REG_CLKDIV
 *            （高 16 位为 div_high，低 16 位为 div_low）；
 *          - 解锁后关闭 pclk；调试构建下额外打印实际低/高电平时间。
 *
 * @param[in] i2c        控制器私有数据
 * @param[in] clock_rate 当前 I2C 输入时钟频率（Hz）
 */

static void rk3x_i2c_adapt_div(struct rk3x_i2c *i2c, uint64_t clock_rate)
{
    struct i2c_timings            *t = &i2c->t;
    struct rk3x_i2c_calced_timings calc;
#if defined(DEV_DEBUG)
    uint64_t t_low_ns, t_high_ns;
#endif
    uint64_t flags;
    uint32_t val;
    int      ret;

    ret = i2c->soc_data->calc_timings(clock_rate, t, &calc);
    WARN_ONCE(ret != 0, "Could not reach SCL freq %u", t->bus_freq_hz);

    clock_enable(i2c->pclk);

    spin_lock_irq_save(&i2c->lock, flags);
    val = i2c_readl(i2c, REG_CON);
    val &= ~REG_CON_TUNING_MASK;
    val |= calc.tuning;
    i2c_writel(i2c, val, REG_CON);
    i2c_writel(i2c, (calc.div_high << 16) | (calc.div_low & 0xffff), REG_CLKDIV);
    spin_unlock_irq_restore(&i2c->lock, flags);

    clock_disable(i2c->pclk);

#if defined(DEV_DEBUG)
    t_low_ns  = div_u64(((uint64_t)calc.div_low + 1) * 8 * 1000000000, clock_rate);
    t_high_ns = div_u64(((uint64_t)calc.div_high + 1) * 8 * 1000000000, clock_rate);
    dev_dbg(i2c->dev, "CLK %lukhz, Req %uns, Act low %lluns high %lluns\n", clock_rate / 1000, 1000000000 / t->bus_freq_hz, t_low_ns, t_high_ns);
#endif
}

/**
 * @brief 时钟频率变化通知回调
 *
 * @details 实现要点：
 *          - PRE_RATE_CHANGE：先用新速率试算分频，失败则返回
 *            NOTIFY_STOP 阻止时钟变更；成功且为升频时，在变更前
 *            就写入新分频；
 *          - POST_RATE_CHANGE：降频时在变更后写入新分频；
 *          - ABORT_RATE_CHANGE：若此前已按升频改过分频，则用旧速率
 *            重新配置恢复；
 *          - 其他事件返回 NOTIFY_DONE。
 *
 * @param[in] nb    通知块，由此取得 rk3x_i2c
 * @param[in] event 时钟通知事件
 * @param[in] data  clock_notifier_data，含新旧速率
 *
 * @return NOTIFY_STOP 表示应中止变更，NOTIFY_OK 表示确认，
 *         NOTIFY_DONE 表示与本驱动无关
 */
static int rk3x_i2c_clock_notifier_cb(struct notifier_block *nb, uint64_t event, void *data)
{
    struct clock_notifier_data    *ndata = data;
    struct rk3x_i2c               *i2c   = container_of(nb, struct rk3x_i2c, clock_rate_nb);
    struct rk3x_i2c_calced_timings calc;

    switch (event) {
        case PRE_RATE_CHANGE:

            /*
             * Try the calculation (but don't store the result) ahead of
             * time to see if we need to block the clock change.  Timings
             * shouldn't actually take effect until rk3x_i2c_adapt_div().
             */
            if (i2c->soc_data->calc_timings(ndata->new_rate, &i2c->t, &calc) != 0) {
                return NOTIFY_STOP;
            }

            /* scale up */
            if (ndata->new_rate > ndata->old_rate) {
                rk3x_i2c_adapt_div(i2c, ndata->new_rate);
            }

            return NOTIFY_OK;

        case POST_RATE_CHANGE:

            /* scale down */
            if (ndata->new_rate < ndata->old_rate) {
                rk3x_i2c_adapt_div(i2c, ndata->new_rate);
            }

            return NOTIFY_OK;

        case ABORT_RATE_CHANGE:

            /* scale up */
            if (ndata->new_rate > ndata->old_rate) {
                rk3x_i2c_adapt_div(i2c, ndata->old_rate);
            }

            return NOTIFY_OK;

        default:
            return NOTIFY_DONE;
    }
}

/**
 * @brief 为一批消息配置硬件并返回本次可处理的消息数
 *
 * @details 实现要点（调用者必须持有 i2c->lock）：
 *          - 硬件加速路径：当至少两条消息、第一条为长度小于 4 的写、
 *            第二条为读时，把第一条的寄存器地址逐字节装入 MRXRADDR
 *            并置 VALID 位，用 REG_CON_MOD_REGISTER_TX 由硬件先写地址
 *            再读，此时只处理 msgs[1]，返回 2；
 *          - 通用路径：逐条处理，读消息把地址置读位后借助
 *            REG_CON_MOD_REGISTER_TX 先发地址，写消息用普通 TX 模式，
 *            返回 1；
 *          - 两条路径都记录从机地址，置 busy、状态 STATE_START，
 *            复位 processed/error 并清除全部中断挂起位。
 *
 * @param[in] i2c  控制器私有数据
 * @param[in] msgs 待处理消息数组
 * @param[in] num  数组中剩余消息数
 *
 * @return 本次已配置并消费的消息条数（1 或 2），失败时为负错误码
 */
static int rk3x_i2c_setup(struct rk3x_i2c *i2c, struct i2c_msg *msgs, int num)
{
    uint32_t addr = (msgs[0].addr & 0x7f) << 1;
    int      ret  = 0;

    /*
     * The I2C adapter can issue a small (len < 4) write packet before
     * reading. This speeds up SMBus-style register reads.
     * The MRXADDR/MRXRADDR hold the slave address and the slave register
     * address in this case.
     */

    if (num >= 2 && msgs[0].len < 4 && !(msgs[0].flags & I2C_M_RD) && (msgs[1].flags & I2C_M_RD)) {
        uint32_t reg_addr = 0;
        int      i;

        dev_dbg(i2c->dev, "Combined write/read from addr 0x%x\n", addr >> 1);

        /* Fill MRXRADDR with the register address(es) */
        for (i = 0; i < msgs[0].len; ++i) {
            reg_addr |= msgs[0].buf[i] << (i * 8);
            reg_addr |= REG_MRXADDR_VALID(i);
        }

        /* msgs[0] is handled by hw. */
        i2c->msg  = &msgs[1];

        i2c->mode = REG_CON_MOD_REGISTER_TX;

        i2c_writel(i2c, addr | REG_MRXADDR_VALID(0), REG_MRXADDR);
        i2c_writel(i2c, reg_addr, REG_MRXRADDR);

        ret = 2;
    } else {
        /*
         * We'll have to do it the boring way and process the msgs
         * one-by-one.
         */

        if (msgs[0].flags & I2C_M_RD) {
            addr |= 1; /* set read bit */

            /*
             * We have to transmit the slave addr first. Use
             * MOD_REGISTER_TX for that purpose.
             */
            i2c->mode = REG_CON_MOD_REGISTER_TX;
            i2c_writel(i2c, addr | REG_MRXADDR_VALID(0), REG_MRXADDR);
            i2c_writel(i2c, 0, REG_MRXRADDR);
        } else {
            i2c->mode = REG_CON_MOD_TX;
        }

        i2c->msg = &msgs[0];

        ret      = 1;
    }

    i2c->addr      = msgs[0].addr;
    i2c->busy      = true;
    i2c->state     = STATE_START;
    i2c->processed = 0;
    i2c->error     = 0;

    rk3x_i2c_clean_ipd(i2c);

    return ret;
}

/**
 * @brief 执行一次 I2C 传输
 *
 * @details 实现要点：
 *          - 控制器挂起时返回 -EACCES；
 *          - 取锁并使能总线与外围时钟，循环调用 rk3x_i2c_setup() 配置
 *            消息；在最后一批时置 is_last_msg 以产生 STOP；
 *          - 每次 rk3x_i2c_start() 后释放锁，等待 busy 清零（超时
 *            WAIT_TIMEOUT 毫秒），再重新取锁；
 *          - 超时时关闭中断、直接置 EN|STOP 强制产生停止条件、状态
 *            转 IDLE 并返回 -ETIMEDOUT；中断处理记录的错误则原样返回；
 *          - 结束后关闭中断、关闭控制器、关闭两个时钟并释放锁；
 *            成功时返回已处理的消息数 num。
 *
 * @param[in] adap I2C 适配器，algo_data 指向 rk3x_i2c
 * @param[in] msgs 消息数组
 * @param[in] num  消息条数
 *
 * @return 成功时为 num，否则为负错误码
 */

static int rk3x_i2c_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    struct rk3x_i2c *i2c = (struct rk3x_i2c *)adap->algo_data;
    uint64_t         timeout, flags;
    uint32_t         val;
    int              ret = 0;
    int              i;

    if (i2c->suspended) {
        return -EACCES;
    }

    spin_lock_irq_save(&i2c->lock, flags);

    clock_enable(i2c->clk);
    clock_enable(i2c->pclk);

    i2c->is_last_msg = false;

    /*
     * Process msgs. We can handle more than one message at once (see
     * rk3x_i2c_setup()).
     */
    for (i = 0; i < num; i += ret) {
        ret = rk3x_i2c_setup(i2c, msgs + i, num - i);

        if (ret < 0) {
            dev_err(i2c->dev, "rk3x_i2c_setup() failed\n");
            break;
        }

        if (i + ret >= num) {
            i2c->is_last_msg = true;
        }

        rk3x_i2c_start(i2c);

        spin_unlock_irq_restore(&i2c->lock, flags);

        timeout = wait_event_timeout(i2c->wait, !i2c->busy, msecs_to_jiffies(WAIT_TIMEOUT));

        spin_lock_irq_save(&i2c->lock, flags);

        if (timeout == 0) {
            dev_err(i2c->dev, "timeout, ipd: 0x%02x, state: %d\n", i2c_readl(i2c, REG_IPD), i2c->state);

            /* Force a STOP condition without interrupt */
            rk3x_i2c_disable_irq(i2c);
            val = i2c_readl(i2c, REG_CON) & REG_CON_TUNING_MASK;
            val |= REG_CON_EN | REG_CON_STOP;
            i2c_writel(i2c, val, REG_CON);

            i2c->state = STATE_IDLE;

            ret        = -ETIMEDOUT;
            break;
        }

        if (i2c->error) {
            ret = i2c->error;
            break;
        }
    }

    rk3x_i2c_disable_irq(i2c);
    rk3x_i2c_disable(i2c);

    clock_disable(i2c->pclk);
    clock_disable(i2c->clk);

    spin_unlock_irq_restore(&i2c->lock, flags);

    return ret < 0 ? ret : num;
}

/**
 * @brief 重启前的 I2C 总线收尾通知
 *
 * @details 若控制器不处于 IDLE，则在最多 WAIT_TIMEOUT*1000 微秒内
 *          轮询 busy 并手工调用中断处理函数，推动未完成的事务结束；
 *          若仍超时，则关闭中断、直接置 EN|STOP 强制停止并转 IDLE。
 *
 * @param[in] this 通知块，由此取得 rk3x_i2c
 * @param[in] mode 重启模式（未使用）
 * @param[in] cmd  重启命令（未使用）
 *
 * @return NOTIFY_DONE
 */

static int rk3x_i2c_restart_notify(struct notifier_block *this, uint64_t mode, void *cmd)
{
    struct rk3x_i2c *i2c = container_of(this, struct rk3x_i2c, i2c_restart_nb);
    int              tmo = WAIT_TIMEOUT * USEC_PER_MSEC;
    uint32_t         val;

    if (i2c->state != STATE_IDLE) {
        /* complete the unfinished job */
        while (tmo-- && i2c->busy) {
            udelay(1);
            rk3x_i2c_irq(0, i2c);
        }
    }

    if (tmo <= 0) {
        dev_err(i2c->dev, "restart timeout, ipd: 0x%02x, state: %d\n", i2c_readl(i2c, REG_IPD), i2c->state);

        /* Force a STOP condition without interrupt */
        i2c_writel(i2c, 0, REG_IEN);
        val = i2c_readl(i2c, REG_CON) & REG_CON_TUNING_MASK;
        val |= REG_CON_EN | REG_CON_STOP;
        i2c_writel(i2c, val, REG_CON);

        udelay(10);
        i2c->state = STATE_IDLE;
    }

    return NOTIFY_DONE;
}

/**
 * @brief no-IRQ 阶段挂起回调
 *
 * @details 在适配器锁保护下置 suspended 标志，阻止挂起期间新的
 *          I2C 传输进入，避免总线活动导致超时。
 *
 * @param[in] dev 设备，drvdata 指向 rk3x_i2c
 *
 * @return 恒为 0
 */

static __maybe_unused int rk3x_i2c_suspend_noirq(struct device *dev)
{
    struct rk3x_i2c *i2c = dev_get_drvdata(dev);

    /*
     * Below code is needed only to ensure that there are no
     * activities on I2C bus. if at this moment any driver
     * is trying to use I2C bus - this may cause i2c timeout.
     *
     * So forbid access to I2C device using i2c->suspended flag.
     */
    i2c_lock_adapter(&i2c->adap);
    i2c->suspended = 1;
    i2c_unlock_adapter(&i2c->adap);

    return 0;
}

/**
 * @brief no-IRQ 阶段恢复回调
 *
 * @details 先按当前时钟频率重新配置 SCL 分频，再在适配器锁保护下
 *          清除 suspended 标志，允许新的传输。
 *
 * @param[in] dev 设备，drvdata 指向 rk3x_i2c
 *
 * @return 恒为 0
 */

static __maybe_unused int rk3x_i2c_resume_noirq(struct device *dev)
{
    struct rk3x_i2c *i2c = dev_get_drvdata(dev);

    rk3x_i2c_adapt_div(i2c, clock_get_rate(i2c->clk));

    /* Allow access to I2C bus */
    i2c_lock_adapter(&i2c->adap);
    i2c->suspended = 0;
    i2c_unlock_adapter(&i2c->adap);

    return 0;
}

/**
 * @brief 报告适配器支持的功能
 *
 * @details 支持普通 I2C、SMBus 模拟以及协议改造（protocol mangling）。
 *
 * @param[in] adap I2C 适配器（未使用）
 *
 * @return 功能位掩码
 */

static uint32_t rk3x_i2c_func(struct i2c_adapter *adap)
{
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL | I2C_FUNC_PROTOCOL_MANGLING;
}

static const struct i2c_algorithm rk3x_i2c_algorithm = {
    .master_xfer   = rk3x_i2c_xfer,
    .functionality = rk3x_i2c_func,
};

static const struct rk3x_i2c_soc_data rv1108_soc_data = {
    .grf_offset   = -1,
    .calc_timings = rk3x_i2c_v1_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3066_soc_data = {
    .grf_offset   = 0x154,
    .calc_timings = rk3x_i2c_v0_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3188_soc_data = {
    .grf_offset   = 0x0a4,
    .calc_timings = rk3x_i2c_v0_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3228_soc_data = {
    .grf_offset   = -1,
    .calc_timings = rk3x_i2c_v0_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3288_soc_data = {
    .grf_offset   = -1,
    .calc_timings = rk3x_i2c_v0_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3328_soc_data = {
    .grf_offset   = -1,
    .calc_timings = rk3x_i2c_v1_calc_timings,
};

static const struct rk3x_i2c_soc_data rk3399_soc_data = {
    .grf_offset   = -1,
    .calc_timings = rk3x_i2c_v1_calc_timings,
};

static const struct of_device_id rk3x_i2c_match[] = {
    {.compatible = "rockchip,rv1108-i2c", .data = (void *)&rv1108_soc_data},
    {.compatible = "rockchip,rk3066-i2c", .data = (void *)&rk3066_soc_data},
    {.compatible = "rockchip,rk3188-i2c", .data = (void *)&rk3188_soc_data},
    {.compatible = "rockchip,rk3228-i2c", .data = (void *)&rk3228_soc_data},
    {.compatible = "rockchip,rk3288-i2c", .data = (void *)&rk3288_soc_data},
    {.compatible = "rockchip,rk3328-i2c", .data = (void *)&rk3328_soc_data},
    {.compatible = "rockchip,rk3399-i2c", .data = (void *)&rk3399_soc_data},
    {},
};
MODULE_DEVICE_TABLE(of, rk3x_i2c_match);

/**
 * @brief 探测并注册 RK3x I2C 控制器
 *
 * @details 实现要点：
 *          - 分配并清零私有结构，按设备树匹配项取得 SoC 数据与时序；
 *          - 初始化适配器字段、自旋锁、等待队列与重启通知块
 *            （重启处理器的注册在移植时被 \#if 0 关闭）；
 *          - 通过 vmm_device_tree_request_regmap() 映射寄存器；
 *          - 若 SoC 需要，则通过 "rockchip,grf" 系统控制器写入
 *            切换位，使能新寄存器接口，此路径要求存在 i2cX 别名；
 *          - 解析并申请共享中断，设置 drvdata；
 *          - v0 硬件只取一个时钟同时作为总线与外围时钟，v1 硬件
 *            分别取 "i2c" 与 "pclk"；
 *          - 准备时钟、注册时钟频率变化通知、按当前频率配置分频，
 *            最后注册 I2C 适配器。
 *
 * @param[in] dev 平台设备
 *
 * @return 0 表示成功，否则为内存、映射、GRF、中断、时钟或适配器
 *         注册错误码
 *
 * @note 属代码现状，本批仅登记不改：request_irq 之后的多个失败分支
 *       （中断申请失败、取时钟/准备时钟失败、适配器注册失败）直接返回，
 *       未注销已申请的中断，也未释放已获取的寄存器映射。
 */

static int rk3x_i2c_probe(vmm_device_t *dev)
{
    struct device_node        *np = dev->of_node;
    const struct of_device_id *match;
    struct rk3x_i2c           *i2c;
#if 0
    struct resource *mem;
#else
    virtual_addr_t mem;
#endif
    int      ret = 0;
    int      bus_nr;
    uint32_t value;
    int      irq;
    uint64_t clock_rate;

    i2c = devm_kzalloc(dev, sizeof(struct rk3x_i2c), GFP_KERNEL);

    if (!i2c) {
        return -ENOMEM;
    }

    match         = of_match_node(rk3x_i2c_match, np);
    i2c->soc_data = (struct rk3x_i2c_soc_data *)match->data;

    /* use common interface to get I2C timing properties */
    i2c_parse_fw_timings(dev, &i2c->t, true);

    strlcpy(i2c->adap.name, "rk3x-i2c", sizeof(i2c->adap.name));
    device_initialize(&i2c->adap.dev);
    i2c->adap.owner       = THIS_MODULE;
    i2c->adap.algo        = &rk3x_i2c_algorithm;
    i2c->adap.retries     = 3;
    i2c->adap.dev.of_node = np;
    i2c->adap.algo_data   = i2c;
    i2c->adap.dev.parent  = dev;

    i2c->dev              = dev;

    spin_lock_init(&i2c->lock);
    init_waitqueue_head(&i2c->wait);

    i2c->i2c_restart_nb.notifier_call = rk3x_i2c_restart_notify;
    i2c->i2c_restart_nb.priority      = 128;
#if 0
    ret = register_i2c_restart_handler(&i2c->i2c_restart_nb);

    if (ret) {
        dev_err(dev, "failed to setup i2c restart handler.\n");
        return ret;
    }

#endif
#if 0
    mem = platform_get_resource(dev, IORESOURCE_MEM, 0);
    i2c->regs = devm_ioremap_resource(dev, mem);

    if (IS_ERR(i2c->regs))
        return PTR_ERR(i2c->regs);

#else
    ret = vmm_device_tree_request_regmap(dev->of_node, &mem, 0, "RK3X I2C");

    if (ret) {
        return ret;
    }

    i2c->regs = (void *)mem;
#endif

    /* Try to set the I2C adapter number from dt */
    bus_nr = of_alias_get_id(np, "i2c");

    /*
     * Switch to new interface if the SoC also offers the old one.
     * The control bit is located in the GRF register space.
     */
    if (i2c->soc_data->grf_offset >= 0) {
        struct regmap *grf;

        grf = syscon_regmap_lookup_by_phandle(np, "rockchip,grf");

        if (IS_ERR(grf)) {
            dev_err(dev, "rk3x-i2c needs 'rockchip,grf' property\n");
            return PTR_ERR(grf);
        }

        if (bus_nr < 0) {
            dev_err(dev, "rk3x-i2c needs i2cX alias");
            return -EINVAL;
        }

        /* 27+i: write mask, 11+i: value */
        value = BIT(27 + bus_nr) | BIT(11 + bus_nr);

        ret   = regmap_write(grf, i2c->soc_data->grf_offset, value);

        if (ret != 0) {
            dev_err(i2c->dev, "Could not write to GRF: %d\n", ret);
            return ret;
        }
    }

    /* IRQ setup */
#if 0
    irq = platform_get_irq(dev, 0);

    if (irq < 0) {
        dev_err(dev, "cannot find rk3x IRQ\n");
        return irq;
    }

    ret = devm_request_irq(dev, irq, rk3x_i2c_irq,
                           0, dev_name(dev), i2c);
#else
    irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!irq) {
        dev_err(dev, "No IRQ resource\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c->regs, 0);
        return -ENODEV;
    }

    ret = request_irq(irq, rk3x_i2c_irq, IRQF_SHARED, dev_name(dev), i2c);
#endif

    if (ret < 0) {
        dev_err(dev, "cannot request IRQ\n");
        return ret;
    }

    platform_set_drvdata(dev, i2c);

    if (i2c->soc_data->calc_timings == rk3x_i2c_v0_calc_timings) {
        /* Only one clock to use for bus clock and peripheral clock */
        i2c->clk  = devm_clock_get(dev, NULL);
        i2c->pclk = i2c->clk;
    } else {
        i2c->clk  = devm_clock_get(dev, "i2c");
        i2c->pclk = devm_clock_get(dev, "pclk");
    }

    if (IS_ERR(i2c->clk)) {
        ret = PTR_ERR(i2c->clk);

        if (ret != -EPROBE_DEFER) {
            dev_err(dev, "Can't get bus clk: %d\n", ret);
        }

        return ret;
    }

    if (IS_ERR(i2c->pclk)) {
        ret = PTR_ERR(i2c->pclk);

        if (ret != -EPROBE_DEFER) {
            dev_err(dev, "Can't get periph clk: %d\n", ret);
        }

        return ret;
    }

    ret = clock_prepare(i2c->clk);

    if (ret < 0) {
        dev_err(dev, "Can't prepare bus clk: %d\n", ret);
        return ret;
    }

    ret = clock_prepare(i2c->pclk);

    if (ret < 0) {
        dev_err(dev, "Can't prepare periph clock: %d\n", ret);
        goto err_clock;
    }

    i2c->clock_rate_nb.notifier_call = rk3x_i2c_clock_notifier_cb;
    ret                              = clock_notifier_register(i2c->clk, &i2c->clock_rate_nb);

    if (ret != 0) {
        dev_err(dev, "Unable to register clock notifier\n");
        goto err_pclk;
    }

    clock_rate = clock_get_rate(i2c->clk);
    rk3x_i2c_adapt_div(i2c, clock_rate);

    ret = i2c_add_adapter(&i2c->adap);

    if (ret < 0) {
        dev_err(dev, "Could not register adapter\n");
        goto err_clock_notifier;
    }

    dev_info(dev, "Initialized RK3xxx I2C bus at %p\n", i2c->regs);

    return 0;

err_clock_notifier:
    clock_notifier_unregister(i2c->clk, &i2c->clock_rate_nb);
err_pclk:
    clock_unprepare(i2c->pclk);
err_clock:
    clock_unprepare(i2c->clk);
    return ret;
}

/**
 * @brief 注销 RK3x I2C 控制器
 *
 * @details 删除 I2C 适配器，注销时钟频率变化通知（重启通知的注销在
 *          移植时被 \#if 0 关闭），最后解除两个时钟的 prepare。
 *
 * @param[in] dev 平台设备，drvdata 指向 rk3x_i2c
 *
 * @return 恒为 0
 */

static int rk3x_i2c_remove(vmm_device_t *dev)
{
    struct rk3x_i2c *i2c = platform_get_drvdata(dev);

    i2c_del_adapter(&i2c->adap);

    clock_notifier_unregister(i2c->clk, &i2c->clock_rate_nb);
#if 0
    unregister_i2c_restart_handler(&i2c->i2c_restart_nb);
#endif
    clock_unprepare(i2c->pclk);
    clock_unprepare(i2c->clk);

    return 0;
}
#if 0
const static struct dev_pm_ops rk3x_i2c_pm_ops = {
    SET_NOIRQ_SYSTEM_SLEEP_PM_OPS(rk3x_i2c_suspend_noirq,
                                  rk3x_i2c_resume_noirq)
};

static struct platform_driver rk3x_i2c_driver = {
    .probe   = rk3x_i2c_probe,
    .remove  = rk3x_i2c_remove,
    .driver  = {
        .name  = "rk3x-i2c",
        .of_match_table = rk3x_i2c_match,
        .pm = &rk3x_i2c_pm_ops,
    },
};

module_platform_driver(rk3x_i2c_driver);

MODULE_DESCRIPTION("Rockchip RK3xxx I2C Bus driver");
MODULE_AUTHOR("Max Schwarz <max.schwarz@online.de>");
MODULE_LICENSE("GPL v2");
#else
static vmm_driver_t rk3x_i2c_driver = {
    .name        = "rk3c-i2c",
    .probe       = rk3x_i2c_probe,
    .remove      = rk3x_i2c_remove,
    .match_table = rk3x_i2c_match,
};

/**
 * @brief 驱动模块初始化
 *
 * @details 向设备驱动框架注册 rk3x_i2c_driver，匹配表覆盖
 *          rv1108/rk3066/rk3188/rk3228/rk3288/rk3328/rk3399。
 *
 * @return 注册结果，0 表示成功
 */

static int __init rk3x_i2c_driver_init(void)
{
    return vmm_device_driver_register_driver(&rk3x_i2c_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit rk3x_i2c_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&rk3x_i2c_driver);
}

VMM_DECLARE_MODULE("Rockchip RK3xxx I2C Bus driver", "Max Schwarz", "GPLv2", (I2C_IPRIORITY + 1), rk3x_i2c_driver_init, rk3x_i2c_driver_exit);
#endif
