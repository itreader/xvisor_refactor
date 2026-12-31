/**
 * @file drivers/i2c/busses/i2c-imx.c
 * @brief 中文简要说明
 */
/*
 *  Copyright (C) 2002 Motorola GSG-China
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License
 *  as published by the Free Software Foundation; either version 2
 *  of the License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 *  USA.
 *
 * Author:
 *  Darius Augulis, Teltonika Inc.
 *
 * Desc.:
 *  Implementation of I2C Adapter/Algorithm Driver
 *  for I2C Bus integrated in Freescale i.MX/MXC processors
 *
 *  Derived from Motorola GSG China I2C example driver
 *
 *  Copyright (C) 2005 Torsten Koschorrek <koschorrek at synertronixx.de
 *  Copyright (C) 2005 Matthias Blaschke <blaschke at synertronixx.de
 *  Copyright (C) 2007 RightHand Technologies, Inc.
 *  Copyright (C) 2008 Darius Augulis <darius.augulis at teltonika.lt>
 *
 *  Copyright 2013 Freescale Semiconductor, Inc.
 *      Copyright (C) 2014 Institut de Recherche Technologique SystemX and
 *      OpenWide.
 *      All rights reserved.
 *      Modified by Jimmy Durand Wesolowski for Xvisor
 *         <jimmy.durand-wesolowski@openwide.fr>
 *
 *
 * @file i2c-imx.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief I2C Adapter/Algorithm Driver Implementation for i.MX/MXC processors
 */

/** Includes *******************************************************************
*******************************************************************************/

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_data/i2c-imx.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/slab.h>

/** Defines ********************************************************************
*******************************************************************************/

/* This will be the driver name the kernel reports */
#define DRIVER_NAME         "imx-i2c"

/* Default value */
#define IMX_I2C_BIT_RATE    100000 /* 100kHz */

/* IMX I2C registers:
 * the I2C register offset is different between SoCs,
 * to provid support for all these chips, split the
 * register offset into a fixed base address and a
 * variable shift value, then the full register offset
 * will be calculated by
 * reg_off = ( reg_base_addr << reg_shift)
 */
#define IMX_I2C_IADR        0x00 /* i2c slave address */
#define IMX_I2C_IFDR        0x01 /* i2c frequency divider */
#define IMX_I2C_I2CR        0x02 /* i2c control */
#define IMX_I2C_I2SR        0x03 /* i2c status */
#define IMX_I2C_I2DR        0x04 /* i2c transfer data */

#define IMX_I2C_REGSHIFT    2
#define VF610_I2C_REGSHIFT  0

/* Bits of IMX I2C registers */
#define I2SR_RXAK           0x01
#define I2SR_IIF            0x02
#define I2SR_SRW            0x04
#define I2SR_IAL            0x10
#define I2SR_IBB            0x20
#define I2SR_IAAS           0x40
#define I2SR_ICF            0x80
#define I2CR_RSTA           0x04
#define I2CR_TXAK           0x08
#define I2CR_MTX            0x10
#define I2CR_MSTA           0x20
#define I2CR_IIEN           0x40
#define I2CR_IEN            0x80

/* register bits different operating codes definition:
 * 1) I2SR: Interrupt flags clear operation differ between SoCs:
 * - write zero to clear(w0c) INT flag on i.MX,
 * - but write one to clear(w1c) INT flag on Vybrid.
 * 2) I2CR: I2C module enable operation also differ between SoCs:
 * - set I2CR_IEN bit enable the module on i.MX,
 * - but clear I2CR_IEN bit enable the module on Vybrid.
 */
#define I2SR_CLR_OPCODE_W0C 0x0
#define I2SR_CLR_OPCODE_W1C (I2SR_IAL | I2SR_IIF)
#define I2CR_IEN_OPCODE_0   0x0
#define I2CR_IEN_OPCODE_1   I2CR_IEN

/** Variables ******************************************************************
*******************************************************************************/

/*
 * sorted list of clock divider, register value pairs
 * taken from table 26-5, p.26-9, Freescale i.MX
 * Integrated Portable System Processor Reference Manual
 * Document Number: MC9328MXLRM, Rev. 5.1, 06/2007
 *
 * Duplicated divider values removed from list
 */
struct imx_i2c_clock_pair {
    uint16_t div;
    uint16_t val;
};

static struct imx_i2c_clock_pair imx_i2c_clock_div[] = {
    {22,   0x20},
    {24,   0x21},
    {26,   0x22},
    {28,   0x23},
    {30,   0x00},
    {32,   0x24},
    {36,   0x25},
    {40,   0x26},
    {42,   0x03},
    {44,   0x27},
    {48,   0x28},
    {52,   0x05},
    {56,   0x29},
    {60,   0x06},
    {64,   0x2A},
    {72,   0x2B},
    {80,   0x2C},
    {88,   0x09},
    {96,   0x2D},
    {104,  0x0A},
    {112,  0x2E},
    {128,  0x2F},
    {144,  0x0C},
    {160,  0x30},
    {192,  0x31},
    {224,  0x32},
    {240,  0x0F},
    {256,  0x33},
    {288,  0x10},
    {320,  0x34},
    {384,  0x35},
    {448,  0x36},
    {480,  0x13},
    {512,  0x37},
    {576,  0x14},
    {640,  0x38},
    {768,  0x39},
    {896,  0x3A},
    {960,  0x17},
    {1024, 0x3B},
    {1152, 0x18},
    {1280, 0x3C},
    {1536, 0x3D},
    {1792, 0x3E},
    {1920, 0x1B},
    {2048, 0x3F},
    {2304, 0x1C},
    {2560, 0x1D},
    {3072, 0x1E},
    {3840, 0x1F}
};

/* Vybrid VF610 clock divider, register value pairs */
static struct imx_i2c_clock_pair vf610_i2c_clock_div[] = {
    {20,   0x00},
    {22,   0x01},
    {24,   0x02},
    {26,   0x03},
    {28,   0x04},
    {30,   0x05},
    {32,   0x09},
    {34,   0x06},
    {36,   0x0A},
    {40,   0x07},
    {44,   0x0C},
    {48,   0x0D},
    {52,   0x43},
    {56,   0x0E},
    {60,   0x45},
    {64,   0x12},
    {68,   0x0F},
    {72,   0x13},
    {80,   0x14},
    {88,   0x15},
    {96,   0x19},
    {104,  0x16},
    {112,  0x1A},
    {128,  0x17},
    {136,  0x4F},
    {144,  0x1C},
    {160,  0x1D},
    {176,  0x55},
    {192,  0x1E},
    {208,  0x56},
    {224,  0x22},
    {228,  0x24},
    {240,  0x1F},
    {256,  0x23},
    {288,  0x5C},
    {320,  0x25},
    {384,  0x26},
    {448,  0x2A},
    {480,  0x27},
    {512,  0x2B},
    {576,  0x2C},
    {640,  0x2D},
    {768,  0x31},
    {896,  0x32},
    {960,  0x2F},
    {1024, 0x33},
    {1152, 0x34},
    {1280, 0x35},
    {1536, 0x36},
    {1792, 0x3A},
    {1920, 0x37},
    {2048, 0x3B},
    {2304, 0x3C},
    {2560, 0x3D},
    {3072, 0x3E},
    {3584, 0x7A},
    {3840, 0x3F},
    {4096, 0x7B},
    {5120, 0x7D},
    {6144, 0x7E},
};

enum imx_i2c_type {
    IMX1_I2C,
    IMX21_I2C,
    VF610_I2C,
};

struct imx_i2c_hwdata {
    enum imx_i2c_type          devtype;
    unsigned                   regshift;
    struct imx_i2c_clock_pair *clock_div;
    unsigned                   ndivs;
    unsigned                   i2sr_clr_opcode;
    unsigned                   i2cr_ien_opcode;
};

struct imx_i2c_struct {
    struct i2c_adapter           adapter;
    struct clk                  *clk;
    void __iomem                *base;
    wait_queue_head_t            queue;
    uint64_t                     i2csr;
    uint32_t                     disable_delay;
    int                          stopped;
    uint32_t                     ifdr; /* IMX_I2C_IFDR */
    uint32_t                     cur_clock;
    uint32_t                     bitrate;
    const struct imx_i2c_hwdata *hwdata;
};

static const struct imx_i2c_hwdata imx1_i2c_hwdata = {
    .devtype         = IMX1_I2C,
    .regshift        = IMX_I2C_REGSHIFT,
    .clock_div       = imx_i2c_clock_div,
    .ndivs           = ARRAY_SIZE(imx_i2c_clock_div),
    .i2sr_clr_opcode = I2SR_CLR_OPCODE_W0C,
    .i2cr_ien_opcode = I2CR_IEN_OPCODE_1,

};

static const struct imx_i2c_hwdata imx21_i2c_hwdata = {
    .devtype         = IMX21_I2C,
    .regshift        = IMX_I2C_REGSHIFT,
    .clock_div       = imx_i2c_clock_div,
    .ndivs           = ARRAY_SIZE(imx_i2c_clock_div),
    .i2sr_clr_opcode = I2SR_CLR_OPCODE_W0C,
    .i2cr_ien_opcode = I2CR_IEN_OPCODE_1,

};

static struct imx_i2c_hwdata vf610_i2c_hwdata = {
    .devtype         = VF610_I2C,
    .regshift        = VF610_I2C_REGSHIFT,
    .clock_div       = vf610_i2c_clock_div,
    .ndivs           = ARRAY_SIZE(vf610_i2c_clock_div),
    .i2sr_clr_opcode = I2SR_CLR_OPCODE_W1C,
    .i2cr_ien_opcode = I2CR_IEN_OPCODE_0,

};

static const struct of_device_id i2c_imx_device_tree_ids[] = {
    {
     .compatible = "fsl,imx1-i2c",
     .data       = &imx1_i2c_hwdata,
     },
    {
     .compatible = "fsl,imx21-i2c",
     .data       = &imx21_i2c_hwdata,
     },
    {
     .compatible = "fsl,vf610-i2c",
     .data       = &vf610_i2c_hwdata,
     },
    {/* sentinel */                            }
};
#if 0
MODULE_DEVICE_TABLE(of, i2c_imx_device_tree_ids);
#endif /* 0 */

/**
 * @brief 判断控制器是否为 i.MX1 变体
 *
 * @details i.MX1 的停止位需要额外延时，因此需要区分该型号。
 *
 * @param[in] i2c_imx 控制器私有数据
 *
 * @return 非 0 表示 i.MX1 变体，0 表示其他变体
 */

static inline int is_imx1_i2c(struct imx_i2c_struct *i2c_imx)
{
    return i2c_imx->hwdata->devtype == IMX1_I2C;
}

/**
 * @brief 按寄存器偏移写 8 位控制器寄存器
 *
 * @details 实际地址为 base + (reg << regshift)，i.MX 系列的 regshift 为 2，
 *          Vybrid VF610 为 0。
 *
 * @param[in] val 待写入的值
 * @param[in] i2c_imx 控制器私有数据
 * @param[in] reg 寄存器编号（未移位的逻辑编号）
 */

static inline void imx_i2c_write_reg(uint32_t val, struct imx_i2c_struct *i2c_imx, uint32_t reg)
{
    writeb(val, i2c_imx->base + (reg << i2c_imx->hwdata->regshift));
}

/**
 * @brief 按寄存器偏移读 8 位控制器寄存器
 *
 * @details 实际地址为 base + (reg << regshift)。
 *
 * @param[in] i2c_imx 控制器私有数据
 * @param[in] reg 寄存器编号（未移位的逻辑编号）
 *
 * @return 寄存器值
 */

static inline unsigned char imx_i2c_read_reg(struct imx_i2c_struct *i2c_imx, uint32_t reg)
{
    return readb(i2c_imx->base + (reg << i2c_imx->hwdata->regshift));
}

/**
 * @brief 轮询等待 I2C 总线状态
 *
 * @details 循环读取 I2SR 的 IBB 位：for_busy 为真时等待总线变忙（IBB 置位），
 *          为假时等待总线空闲（IBB 清零）。每轮调用 schedule() 让出 CPU，
 *          超过 500ms 返回 -ETIMEDOUT。
 *
 * @param[in] i2c_imx 控制器私有数据
 * @param[in] for_busy 非 0 等待总线忙，0 等待总线空闲
 *
 * @return 0 表示状态达成，-ETIMEDOUT 表示超时
 */

static int i2c_imx_bus_busy(struct imx_i2c_struct *i2c_imx, int for_busy)
{
    uint64_t orig_jiffies = jiffies;
    uint32_t temp;

    dev_dbg(&i2c_imx->adapter.dev, "<%s>\n", __func__);

    for (;;) {
        temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2SR);

        if (for_busy && (temp & I2SR_IBB)) {
            break;
        }

        if (!for_busy && !(temp & I2SR_IBB)) {
            break;
        }

        if (time_after(jiffies, orig_jiffies + msecs_to_jiffies(500))) {
            dev_dbg(&i2c_imx->adapter.dev, "<%s> I2C bus is busy\n", __func__);
            return -ETIMEDOUT;
        }

        schedule();
    }

    return 0;
}

/**
 * @brief 等待一次字节传输完成
 *
 * @details 在等待队列上等待 i2csr 的 IIF 位置位，超时为 HZ/10（约 100ms）；
 *          超时返回 -ETIMEDOUT，否则清零 i2csr 并返回 0。
 *
 * @param[in,out] i2c_imx 控制器私有数据
 *
 * @return 0 表示完成，-ETIMEDOUT 表示超时
 */

static int i2c_imx_trx_complete(struct imx_i2c_struct *i2c_imx)
{
    wait_event_timeout(i2c_imx->queue, i2c_imx->i2csr & I2SR_IIF, HZ / 10);

    if (unlikely(!(i2c_imx->i2csr & I2SR_IIF))) {
        dev_dbg(&i2c_imx->adapter.dev, "<%s> Timeout\n", __func__);
        return -ETIMEDOUT;
    }

    dev_dbg(&i2c_imx->adapter.dev, "<%s> TRX complete\n", __func__);
    i2c_imx->i2csr = 0;
    return 0;
}

/**
 * @brief 检查从机是否应答
 *
 * @details 读取 I2SR，若 RXAK 置位表示收到 NAK。
 *
 * @param[in] i2c_imx 控制器私有数据
 *
 * @return 0 表示收到 ACK，-EIO 表示收到 NAK
 */

static int i2c_imx_acked(struct imx_i2c_struct *i2c_imx)
{
    if (imx_i2c_read_reg(i2c_imx, IMX_I2C_I2SR) & I2SR_RXAK) {
        dev_dbg(&i2c_imx->adapter.dev, "<%s> No ACK\n", __func__);
        return -EIO; /* No ACK */
    }

    dev_dbg(&i2c_imx->adapter.dev, "<%s> ACK received\n", __func__);
    return 0;
}

/**
 * @brief 计算并记录 I2C 分频值
 *
 * @details 实现要点：
 *          - 若核心时钟频率与上次相同则直接返回，避免重复计算；
 *          - 分频值 div = ceil(核心时钟 / 目标波特率)，在硬件分频表中查找
 *            第一个不小于 div 的表项（超出范围时取首项或末项）；
 *          - 记录 IFDR 寄存器值，并按“一个 I2C 时钟周期”换算出停止位所需
 *            的微秒级延时 disable_delay（i.MX1 的硬件缺陷补偿）。
 *
 * @param[in,out] i2c_imx 控制器私有数据，ifdr 与 disable_delay 被更新
 */

static void i2c_imx_set_clock(struct imx_i2c_struct *i2c_imx)
{
    struct imx_i2c_clock_pair *i2c_clock_div = i2c_imx->hwdata->clock_div;
    uint32_t                   i2c_clock_rate;
    uint32_t                   div;
    int                        i;

    /* Divider value calculation */
    i2c_clock_rate = clock_get_rate(i2c_imx->clk);

    if (i2c_imx->cur_clock == i2c_clock_rate) {
        return;
    } else {
        i2c_imx->cur_clock = i2c_clock_rate;
    }

    div = udiv32(i2c_clock_rate + i2c_imx->bitrate - 1, i2c_imx->bitrate);

    if (div < i2c_clock_div[0].div) {
        i = 0;
    } else if (div > i2c_clock_div[i2c_imx->hwdata->ndivs - 1].div) {
        i = i2c_imx->hwdata->ndivs - 1;
    } else {
        for (i = 0; i2c_clock_div[i].div < div; i++) {
        }
    }

    /* Store divider value */
    i2c_imx->ifdr          = i2c_clock_div[i].val;

    /*
     * There dummy delay is calculated.
     * It should be about one I2C clock period long.
     * This delay is used in I2C bus disable function
     * to fix chip hardware bug.
     */
    i2c_imx->disable_delay = udiv32(500000U * i2c_clock_div[i].div + (i2c_clock_rate / 2) - 1, i2c_clock_rate / 2);

#ifdef CONFIG_I2C_DEBUG_BUS
    dev_dbg(&i2c_imx->adapter.dev, "I2C_CLK=%d, REQ DIV=%d\n", i2c_clock_rate, div);
    dev_dbg(&i2c_imx->adapter.dev, "IFDR[IC]=0x%x, REAL DIV=%d\n", i2c_clock_div[i].val, i2c_clock_div[i].div);
#endif
}

/**
 * @brief 启动一次 I2C 传输
 *
 * @details 实现要点：
 *          - 先按当前时钟更新分频值，再准备并使能控制器时钟；
 *          - 写 IFDR，清除状态寄存器，按变体写入使能控制码，延时 50us；
 *          - 置 MSTA 产生起始条件并等待总线变忙；
 *          - 置 IIEN、MTX、TXAK，进入发送模式，标记 stopped = 0。
 *
 * @param[in,out] i2c_imx 控制器私有数据
 *
 * @return 0 表示成功，否则为时钟使能失败或总线忙超时的错误码
 */

static int i2c_imx_start(struct imx_i2c_struct *i2c_imx)
{
    uint32_t temp = 0;
    int      result;

    dev_dbg(&i2c_imx->adapter.dev, "<%s>\n", __func__);

    i2c_imx_set_clock(i2c_imx);

    result = clock_prepare_enable(i2c_imx->clk);

    if (result) {
        return result;
    }

    imx_i2c_write_reg(i2c_imx->ifdr, i2c_imx, IMX_I2C_IFDR);
    /* Enable I2C controller */
    imx_i2c_write_reg(i2c_imx->hwdata->i2sr_clr_opcode, i2c_imx, IMX_I2C_I2SR);
    imx_i2c_write_reg(i2c_imx->hwdata->i2cr_ien_opcode, i2c_imx, IMX_I2C_I2CR);

    /* Wait controller to be stable */
    udelay(50);

    /* Start I2C transaction */
    temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
    temp |= I2CR_MSTA;
    imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
    result = i2c_imx_bus_busy(i2c_imx, 1);

    if (result) {
        return result;
    }

    i2c_imx->stopped = 0;

    temp |= I2CR_IIEN | I2CR_MTX | I2CR_TXAK;
    imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
    return result;
}

/**
 * @brief 结束一次 I2C 传输
 *
 * @details 实现要点：
 *          - 尚未停止时清除 MSTA 与 MTX 以产生停止条件；
 *          - i.MX1 变体需延时 disable_delay，否则硬件不产生 STOP 位；
 *          - 等待总线空闲并标记 stopped = 1；
 *          - 最后按变体写入控制器关闭码并关闭控制器时钟。
 *
 * @param[in,out] i2c_imx 控制器私有数据
 */

static void i2c_imx_stop(struct imx_i2c_struct *i2c_imx)
{
    uint32_t temp = 0;

    if (!i2c_imx->stopped) {
        /* Stop I2C transaction */
        dev_dbg(&i2c_imx->adapter.dev, "<%s>\n", __func__);
        temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
        temp &= ~(I2CR_MSTA | I2CR_MTX);
        imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
    }

    if (is_imx1_i2c(i2c_imx)) {
        /*
         * This delay caused by an i.MXL hardware bug.
         * If no (or too short) delay, no "STOP" bit will be generated.
         */
        udelay(i2c_imx->disable_delay);
    }

    if (!i2c_imx->stopped) {
        i2c_imx_bus_busy(i2c_imx, 0);
        i2c_imx->stopped = 1;
    }

    /* Disable I2C controller */
    temp = i2c_imx->hwdata->i2cr_ien_opcode ^ I2CR_IEN, imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
    clock_disable_unprepare(i2c_imx->clk);
}

/**
 * @brief i.MX I2C 中断处理
 *
 * @details 读取 I2SR；IIF 置位时把状态保存到 i2csr，按硬件约定（i.MX 写 0、
 *          Vybrid 写 1）清除 IIF，然后唤醒等待队列。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 注册时传入的 struct imx_i2c_struct 指针
 *
 * @return IIF 置位时返回 IRQ_HANDLED，否则返回 IRQ_NONE
 */

static irqreturn_t i2c_imx_isr(int irq, void *dev_id)
{
    struct imx_i2c_struct *i2c_imx = dev_id;
    uint32_t               temp;

    temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2SR);

    if (temp & I2SR_IIF) {
        /* save status register */
        i2c_imx->i2csr = temp;
        temp &= ~I2SR_IIF;
        temp |= (i2c_imx->hwdata->i2sr_clr_opcode & I2SR_IIF);
        imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2SR);
        wake_up(&i2c_imx->queue);
        return IRQ_HANDLED;
    }

    return IRQ_NONE;
}

/**
 * @brief 执行一条写消息
 *
 * @details 先发送 (addr << 1) 写地址，等待传输完成并检查应答；
 *          随后逐字节写数据，每个字节同样等待完成并检查应答，任一失败立即返回。
 *
 * @param[in] i2c_imx 控制器私有数据
 * @param[in] msgs 待发送的写消息
 *
 * @return 0 表示成功，否则为超时或 NAK 错误码
 */

static int i2c_imx_write(struct imx_i2c_struct *i2c_imx, struct i2c_msg *msgs)
{
    int i, result;

    dev_dbg(&i2c_imx->adapter.dev, "<%s> write slave address: addr=0x%x\n", __func__, msgs->addr << 1);

    /* write slave address */
    imx_i2c_write_reg(msgs->addr << 1, i2c_imx, IMX_I2C_I2DR);
    result = i2c_imx_trx_complete(i2c_imx);

    if (result) {
        return result;
    }

    result = i2c_imx_acked(i2c_imx);

    if (result) {
        return result;
    }

    dev_dbg(&i2c_imx->adapter.dev, "<%s> write data\n", __func__);

    /* write data */
    for (i = 0; i < msgs->len; i++) {
        dev_dbg(&i2c_imx->adapter.dev, "<%s> write byte: B%d=0x%X\n", __func__, i, msgs->buf[i]);
        imx_i2c_write_reg(msgs->buf[i], i2c_imx, IMX_I2C_I2DR);
        result = i2c_imx_trx_complete(i2c_imx);

        if (result) {
            return result;
        }

        result = i2c_imx_acked(i2c_imx);

        if (result) {
            return result;
        }
    }

    return 0;
}

/**
 * @brief 执行一条读消息
 *
 * @details 实现要点：
 *          - 发送 (addr << 1) | 1 读地址，等待完成并检查应答；
 *          - 清 MTX 切到接收模式，非单字节或 SMBus 块读时清 TXAK，然后做一次
 *            哑读以启动接收；
 *          - 逐字节等待 IIF 并读取 I2DR；SMBus 块读时首字节为长度，
 *            校验 1..I2C_SMBUS_BLOCK_MAX 后累加到 msgs->len；
 *          - 读最后一个字节前，若是最后一条消息则清 MSTA 提前产生 STOP，
 *            否则置 MTX 以便后续重复起始；倒数第二个字节前置 TXAK 以回 NAK；
 *          - 块读时把长度写到 buf[0]。
 *
 * @param[in,out] i2c_imx 控制器私有数据
 * @param[in,out] msgs 读消息，buf 与 len 会被更新（块读时 len 增大）
 * @param[in] is_lastmsg 非 0 表示为消息序列中的最后一条
 *
 * @return 0 表示成功，否则为超时、NAK 或块长度非法的 -EPROTO
 *
 * @note 属代码现状，本批仅登记不改：处理重复起始与最后一字节的两处
 *       控制寄存器读写直接使用 readb/writeb(base + IMX_I2C_I2CR)，
 *       未按 regshift 移位。对 regshift 为 2 的 i.MX 变体会访问错误偏移
 *       （0x02 而非 0x08），仅 VF610（regshift 为 0）行为正确。
 */

static int i2c_imx_read(struct imx_i2c_struct *i2c_imx, struct i2c_msg *msgs, bool is_lastmsg)
{
    int      i, result;
    uint32_t temp;
    int      block_data = msgs->flags & I2C_M_RECV_LEN;

    dev_dbg(&i2c_imx->adapter.dev, "<%s> write slave address: addr=0x%x\n", __func__, (msgs->addr << 1) | 0x01);

    /* write slave address */
    imx_i2c_write_reg((msgs->addr << 1) | 0x01, i2c_imx, IMX_I2C_I2DR);
    result = i2c_imx_trx_complete(i2c_imx);

    if (result) {
        return result;
    }

    result = i2c_imx_acked(i2c_imx);

    if (result) {
        return result;
    }

    dev_dbg(&i2c_imx->adapter.dev, "<%s> setup bus\n", __func__);

    /* setup bus to read data */
    temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
    temp &= ~I2CR_MTX;

    /*
     * Reset the I2CR_TXAK flag initially for SMBus block read since the
     * length is unknown
     */
    if ((msgs->len - 1) || block_data) {
        temp &= ~I2CR_TXAK;
    }

    imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
    imx_i2c_read_reg(i2c_imx, IMX_I2C_I2DR); /* dummy read */

    dev_dbg(&i2c_imx->adapter.dev, "<%s> read data\n", __func__);

    /* read data */
    for (i = 0; i < msgs->len; i++) {
        uint8_t len = 0;
        result      = i2c_imx_trx_complete(i2c_imx);

        if (result) {
            return result;
        }

        /*
         * First byte is the length of remaining packet
         * in the SMBus block data read. Add it to
         * msgs->len.
         */
        if ((!i) && block_data) {
            len = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2DR);

            if ((len == 0) || (len > I2C_SMBUS_BLOCK_MAX)) {
                return -EPROTO;
            }

            dev_dbg(&i2c_imx->adapter.dev, "<%s> read length: 0x%X\n", __func__, len);
            msgs->len += len;
        }

        if (i == (msgs->len - 1)) {
            if (is_lastmsg) {
                /*
                 * It must generate STOP before read I2DR to prevent
                 * controller from generating another clock cycle
                 */
                dev_dbg(&i2c_imx->adapter.dev, "<%s> clear MSTA\n", __func__);
                temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
                temp &= ~(I2CR_MSTA | I2CR_MTX);
                imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
                i2c_imx_bus_busy(i2c_imx, 0);
                i2c_imx->stopped = 1;
            } else {
                /*
                 * For i2c master receiver repeat restart operation like:
                 * read -> repeat MSTA -> read/write
                 * The controller must set MTX before read the last byte in
                 * the first read operation, otherwise the first read cost
                 * one extra clock cycle.
                 */
                temp = readb(i2c_imx->base + IMX_I2C_I2CR);
                temp |= I2CR_MTX;
                writeb(temp, i2c_imx->base + IMX_I2C_I2CR);
            }
        } else if (i == (msgs->len - 2)) {
            dev_dbg(&i2c_imx->adapter.dev, "<%s> set TXAK\n", __func__);
            temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
            temp |= I2CR_TXAK;
            imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
        }

        if ((!i) && block_data) {
            msgs->buf[0] = len;
        } else {
            msgs->buf[i] = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2DR);
        }

        dev_dbg(&i2c_imx->adapter.dev, "<%s> read byte: B%d=0x%X\n", __func__, i, msgs->buf[i]);
    }

    return 0;
}

/**
 * @brief 传输一组 I2C 消息
 *
 * @details 先启动传输，然后逐条处理：从第二条起先置 RSTA 产生重复起始并等待
 *          总线变忙，再按消息方向调用读或写子函数；无论成功与否最后都调用
 *          i2c_imx_stop() 结束传输。
 *
 * @param[in] adapter I2C 适配器，其数据指向 struct imx_i2c_struct
 * @param[in] msgs 消息数组
 * @param[in] num 消息个数
 *
 * @return 成功返回已处理的消息条数，失败返回负的错误码
 */

static int i2c_imx_xfer(struct i2c_adapter *adapter, struct i2c_msg *msgs, int num)
{
    uint32_t               i, temp;
    int                    result;
    bool                   is_lastmsg = false;
    struct imx_i2c_struct *i2c_imx    = i2c_get_adapdata(adapter);

    dev_dbg(&i2c_imx->adapter.dev, "<%s>\n", __func__);

    /* Start I2C transfer */
    result = i2c_imx_start(i2c_imx);

    if (result) {
        goto fail0;
    }

    /* read/write data */
    for (i = 0; i < num; i++) {
        if (i == num - 1) {
            is_lastmsg = true;
        }

        if (i) {
            dev_dbg(&i2c_imx->adapter.dev, "<%s> repeated start\n", __func__);
            temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
            temp |= I2CR_RSTA;
            imx_i2c_write_reg(temp, i2c_imx, IMX_I2C_I2CR);
            result = i2c_imx_bus_busy(i2c_imx, 1);

            if (result) {
                goto fail0;
            }
        }

        dev_dbg(&i2c_imx->adapter.dev, "<%s> transfer message: %d\n", __func__, i);
        /* write/read data */
#ifdef CONFIG_I2C_DEBUG_BUS
        temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2CR);
        dev_dbg(
            &i2c_imx->adapter.dev,
            "<%s> CONTROL: IEN=%d, IIEN=%d, "
            "MSTA=%d, MTX=%d, TXAK=%d, RSTA=%d\n",
            __func__, (temp & I2CR_IEN ? 1 : 0), (temp & I2CR_IIEN ? 1 : 0), (temp & I2CR_MSTA ? 1 : 0), (temp & I2CR_MTX ? 1 : 0),
            (temp & I2CR_TXAK ? 1 : 0), (temp & I2CR_RSTA ? 1 : 0));
        temp = imx_i2c_read_reg(i2c_imx, IMX_I2C_I2SR);
        dev_dbg(
            &i2c_imx->adapter.dev,
            "<%s> STATUS: ICF=%d, IAAS=%d, IBB=%d, "
            "IAL=%d, SRW=%d, IIF=%d, RXAK=%d\n",
            __func__, (temp & I2SR_ICF ? 1 : 0), (temp & I2SR_IAAS ? 1 : 0), (temp & I2SR_IBB ? 1 : 0), (temp & I2SR_IAL ? 1 : 0),
            (temp & I2SR_SRW ? 1 : 0), (temp & I2SR_IIF ? 1 : 0), (temp & I2SR_RXAK ? 1 : 0));
#endif

        if (msgs[i].flags & I2C_M_RD) {
            result = i2c_imx_read(i2c_imx, &msgs[i], is_lastmsg);
        } else {
            result = i2c_imx_write(i2c_imx, &msgs[i]);
        }

        if (result) {
            goto fail0;
        }
    }

fail0:
    /* Stop I2C transfer */
    i2c_imx_stop(i2c_imx);

    dev_dbg(&i2c_imx->adapter.dev, "<%s> exit with: %s: %d\n", __func__, (result < 0) ? "error" : "success msg", (result < 0) ? result : num);
    return (result < 0) ? result : num;
}

/**
 * @brief 报告适配器支持的功能
 *
 * @param[in] adapter I2C 适配器（未使用）
 *
 * @return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL | I2C_FUNC_SMBUS_READ_BLOCK_DATA
 */

static uint32_t i2c_imx_func(struct i2c_adapter *adapter)
{
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL | I2C_FUNC_SMBUS_READ_BLOCK_DATA;
}

static struct i2c_algorithm i2c_imx_algo = {
    .master_xfer   = i2c_imx_xfer,
    .functionality = i2c_imx_func,
};

/**
 * @brief i.MX I2C 控制器探测
 *
 * @details 实现要点：
 *          - 通过匹配表取得硬件描述（决定 regshift、分频表、清零/使能编码），
 *            并检查设备树节点是否可用；
 *          - 解析第 0 个中断、映射第 0 个寄存器区域，分配并清零私有结构；
 *          - 填充适配器：名称、算法、父设备、由 "i2c" 别名得到的编号、设备树节点；
 *          - 取得并使能 I2C 时钟，注册中断处理，初始化等待队列与适配器数据；
 *          - 读取 clock-frequency（缺省 100kHz），把控制/状态寄存器复位为默认值；
 *          - 注册带编号的适配器，成功后关闭时钟并保存驱动数据；
 *          - 失败路径按逆序注销中断、关闭并释放时钟、释放内存、解除映射。
 *
 * @param[in] dev 匹配 fsl,imx1-i2c / fsl,imx21-i2c / fsl,vf610-i2c 的设备
 *
 * @return 0 表示成功，负值表示设备不可用、内存、时钟、中断或注册失败
 */

static int i2c_imx_probe(vmm_device_t *dev)
{
    const struct vmm_device_tree_nodeid *devid;
    struct imx_i2c_struct               *i2c_imx;
    virtual_addr_t                       base = 0;
    uint32_t                             irq  = 0;
    int                                  ret  = VMM_OK;

    devid                                     = vmm_platform_match_nodeid(dev);

    if (!devid) {
        dev_info(dev, "nodeid not found\n");
        return -ENODEV;
    };

    if (!vmm_device_tree_is_available(dev->of_node)) {
        dev_info(dev, "device is disabled\n");
        return -ENODEV;
    }

    irq = irq_of_parse_and_map(dev->of_node, 0);

    if (!irq) {
        dev_err(dev, "can't get irq number\n");
        return -ENODEV;
    }

    ret = vmm_device_tree_request_regmap(dev->of_node, &base, 0, "i.MX I2C");

    if (VMM_OK != ret) {
        dev_err(dev, "can't get mapping\n");
        return ret;
    }

    i2c_imx = devm_kzalloc(dev, sizeof(struct imx_i2c_struct), GFP_KERNEL);

    if (!i2c_imx) {
        dev_err(dev, "can't allocate i.MX i2c structure\n");
        ret = -ENOMEM;
        goto err_alloc;
    }

    i2c_imx->hwdata = devid->data;

    /* Setup i2c_imx driver structure */
    strlcpy(i2c_imx->adapter.name, dev->name, sizeof(i2c_imx->adapter.name));
    device_initialize(&i2c_imx->adapter.dev);
    i2c_imx->adapter.algo        = &i2c_imx_algo;
    i2c_imx->adapter.dev.parent  = dev;
    i2c_imx->adapter.nr          = vmm_device_tree_alias_get_id(dev->of_node, "i2c");
    i2c_imx->adapter.dev.of_node = dev->of_node;
    i2c_imx->base                = (void __iomem *)base;

    /* Get I2C clock */
    i2c_imx->clk                 = devm_clock_get(dev, NULL);

    if (IS_ERR(i2c_imx->clk)) {
        dev_err(dev, "can't get I2C clock\n");
        ret = PTR_ERR(i2c_imx->clk);
        goto err_pa;
    }

    ret = clock_prepare_enable(i2c_imx->clk);

    if (ret) {
        dev_err(dev, "can't enable I2C clock\n");
        goto err_clock_enable;
    }

    /* Request IRQ */
    ret = vmm_host_irq_register(irq, dev->name, i2c_imx_isr, i2c_imx);

    if (ret) {
        dev_err(dev, "can't claim irq %d\n", irq);
        goto err_irq_req;
    }

    /* Init queue */
    init_waitqueue_head(&i2c_imx->queue);

    /* Set up adapter data */
    i2c_set_adapdata(&i2c_imx->adapter, i2c_imx);

    /* Set up clock divider */
    ret = of_property_read_u32(dev->of_node, "clock-frequency", &i2c_imx->bitrate);

    if (ret < 0) {
        i2c_imx->bitrate = IMX_I2C_BIT_RATE;
    }

    /* Set up chip registers to defaults */
    imx_i2c_write_reg(i2c_imx->hwdata->i2cr_ien_opcode ^ I2CR_IEN, i2c_imx, IMX_I2C_I2CR);
    imx_i2c_write_reg(i2c_imx->hwdata->i2sr_clr_opcode, i2c_imx, IMX_I2C_I2SR);

    /* Add I2C adapter */
    ret = i2c_add_numbered_adapter(&i2c_imx->adapter);

    if (ret < 0) {
        dev_err(dev, "registration failed\n");
        goto err_add_adapter;
    }

#if 0
    /* Set up platform driver data */
    platform_set_drvdata(pdev, i2c_imx);
#endif /* 0 */
    clock_disable_unprepare(i2c_imx->clk);
    vmm_device_driver_set_data(dev, i2c_imx);

    dev_dbg(&i2c_imx->adapter.dev, "claimed irq %d\n", irq);
    dev_dbg(&i2c_imx->adapter.dev, "adapter name: \"%s\"\n", i2c_imx->adapter.name);
    dev_info(&i2c_imx->adapter.dev, "IMX I2C adapter registered\n");

    return 0; /* Return OK */

err_add_adapter:
    vmm_host_irq_unregister(irq, i2c_imx);
err_irq_req:
    clock_disable_unprepare(i2c_imx->clk);
err_clock_enable:
    devm_clock_put(dev, i2c_imx->clk);
err_pa:
    devm_kfree(dev, i2c_imx);
err_alloc:
    vmm_device_tree_regunmap(dev->of_node, base, 0);
    return ret;
}

/**
 * @brief i.MX I2C 控制器移除
 *
 * @details 删除 I2C 适配器，并把 IADR、IFDR、I2CR、I2SR 全部清零。
 *
 * @param[in] dev 待移除的设备
 *
 * @return 始终返回 0
 *
 * @note 属代码现状，本批仅登记不改：探测阶段注册的中断未注销、
 *       映射的寄存器区域也未解除映射，移除后中断与映射仍然残留。
 */

static int i2c_imx_remove(vmm_device_t *dev)
{
    struct imx_i2c_struct *i2c_imx = vmm_device_driver_get_data(dev);

    /* remove adapter */
    dev_dbg(&i2c_imx->adapter.dev, "adapter removed\n");
    i2c_del_adapter(&i2c_imx->adapter);

    /* setup chip registers to defaults */
    imx_i2c_write_reg(0, i2c_imx, IMX_I2C_IADR);
    imx_i2c_write_reg(0, i2c_imx, IMX_I2C_IFDR);
    imx_i2c_write_reg(0, i2c_imx, IMX_I2C_I2CR);
    imx_i2c_write_reg(0, i2c_imx, IMX_I2C_I2SR);

    return 0;
}

static vmm_driver_t i2c_imx_driver = {
    .name        = DRIVER_NAME,
    .probe       = i2c_imx_probe,
    .remove      = i2c_imx_remove,
    .match_table = i2c_imx_device_tree_ids,
};

/**
 * @brief i.MX I2C 驱动模块初始化
 *
 * @details 向设备驱动框架注册 i2c_imx_driver。
 *
 * @return 注册结果，0 表示成功
 */

static int __init i2c_adap_imx_init(void)
{
    return vmm_device_driver_register_driver(&i2c_imx_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit i2c_adap_imx_exit(void)
{
    vmm_device_driver_unregister_driver(&i2c_imx_driver);
}

VMM_DECLARE_MODULE("i.MX I2C driver", "Jimmy Durand Wesolowski", "GPL", (I2C_IPRIORITY + 1), i2c_adap_imx_init, i2c_adap_imx_exit);
