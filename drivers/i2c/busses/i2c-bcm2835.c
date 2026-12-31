/**
 * @file drivers/i2c/busses/i2c-bcm2835.c
 * @brief 中文简要说明
 */
/*
 * BCM2835 master mode driver
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#define BCM2835_I2C_C       0x0
#define BCM2835_I2C_S       0x4
#define BCM2835_I2C_DLEN    0x8
#define BCM2835_I2C_A       0xc
#define BCM2835_I2C_FIFO    0x10
#define BCM2835_I2C_DIV     0x14
#define BCM2835_I2C_DEL     0x18
#define BCM2835_I2C_CLKT    0x1c

#define BCM2835_I2C_C_READ  BIT(0)
#define BCM2835_I2C_C_CLEAR BIT(4) /* bits 4 and 5 both clear */
#define BCM2835_I2C_C_ST    BIT(7)
#define BCM2835_I2C_C_INTD  BIT(8)
#define BCM2835_I2C_C_INTT  BIT(9)
#define BCM2835_I2C_C_INTR  BIT(10)
#define BCM2835_I2C_C_I2CEN BIT(15)

#define BCM2835_I2C_S_TA    BIT(0)
#define BCM2835_I2C_S_DONE  BIT(1)
#define BCM2835_I2C_S_TXW   BIT(2)
#define BCM2835_I2C_S_RXR   BIT(3)
#define BCM2835_I2C_S_TXD   BIT(4)
#define BCM2835_I2C_S_RXD   BIT(5)
#define BCM2835_I2C_S_TXE   BIT(6)
#define BCM2835_I2C_S_RXF   BIT(7)
#define BCM2835_I2C_S_ERR   BIT(8)
#define BCM2835_I2C_S_CLKT  BIT(9)
#define BCM2835_I2C_S_LEN   BIT(10) /* Fake bit for SW error reporting */

#define BCM2835_I2C_TIMEOUT (msecs_to_jiffies(1000))

struct bcm2835_i2c_dev {
    struct device     *dev;
    void __iomem      *regs;
    struct clk        *clk;
    int                irq;
    struct i2c_adapter adapter;
    struct completion  completion;
    uint32_t           msg_err;
    uint8_t           *msg_buf;
    size_t             msg_buf_remaining;
};

/**
 * @brief 写 BCM2835 I2C 寄存器
 *
 * @param[in] i2c_dev 控制器私有数据，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static inline void bcm2835_i2c_writel(struct bcm2835_i2c_dev *i2c_dev, uint32_t reg, uint32_t val)
{
    writel(val, i2c_dev->regs + reg);
}

/**
 * @brief 读 BCM2835 I2C 寄存器
 *
 * @param[in] i2c_dev 控制器私有数据，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 寄存器当前值
 */

static inline uint32_t bcm2835_i2c_readl(struct bcm2835_i2c_dev *i2c_dev, uint32_t reg)
{
    return readl(i2c_dev->regs + reg);
}

/**
 * @brief 向发送 FIFO 填充数据
 *
 * @details 只要还有待发字节，就读取状态寄存器；状态中 TXD 位表示 FIFO
 *          仍可写入，置位则写入一个字节并推进缓冲区指针、减少剩余计数；
 *          TXD 未置位（FIFO 已满）时立即返回，等待后续中断再继续。
 *
 * @param[in,out] i2c_dev 控制器私有数据，msg_buf 与 msg_buf_remaining 会被推进
 */

static void bcm2835_fill_txfifo(struct bcm2835_i2c_dev *i2c_dev)
{
    uint32_t val;

    while (i2c_dev->msg_buf_remaining) {
        val = bcm2835_i2c_readl(i2c_dev, BCM2835_I2C_S);

        if (!(val & BCM2835_I2C_S_TXD)) {
            break;
        }

        bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_FIFO, *i2c_dev->msg_buf);
        i2c_dev->msg_buf++;
        i2c_dev->msg_buf_remaining--;
    }
}

/**
 * @brief 从接收 FIFO 取出数据
 *
 * @details 只要还有待收字节，就读取状态寄存器；状态中 RXD 位表示 FIFO
 *          有数据，置位则读出一个字节写入缓冲区并推进指针、减少剩余计数；
 *          RXD 未置位（FIFO 为空）时立即返回。
 *
 * @param[in,out] i2c_dev 控制器私有数据，msg_buf 与 msg_buf_remaining 会被推进
 */

static void bcm2835_drain_rxfifo(struct bcm2835_i2c_dev *i2c_dev)
{
    uint32_t val;

    while (i2c_dev->msg_buf_remaining) {
        val = bcm2835_i2c_readl(i2c_dev, BCM2835_I2C_S);

        if (!(val & BCM2835_I2C_S_RXD)) {
            break;
        }

        *i2c_dev->msg_buf = bcm2835_i2c_readl(i2c_dev, BCM2835_I2C_FIFO);
        i2c_dev->msg_buf++;
        i2c_dev->msg_buf_remaining--;
    }
}

/**
 * @brief BCM2835 I2C 中断处理
 *
 * @details 实现要点：
 *          - 读状态寄存器并把原值写回（写 1 清标志）；
 *          - 出现 CLKT（时钟拉伸超时）或 ERR（NAK）时记录错误码并唤醒等待者；
 *          - RXD 置位时先排空接收 FIFO，若传输未完成则直接返回；
 *          - DONE 置位时按剩余字节数记录 LEN 错误（伪错误位）或清零错误码，
 *            并唤醒等待者；
 *          - TXD 置位时继续填充发送 FIFO；
 *          - 以上均不满足时返回 IRQ_NONE。
 *
 * @param[in] this_irq 中断号（未使用）
 * @param[in] data 注册时传入的 struct bcm2835_i2c_dev 指针
 *
 * @return IRQ_HANDLED 或 IRQ_NONE
 */

static irqreturn_t bcm2835_i2c_isr(int this_irq, void *data)
{
    struct bcm2835_i2c_dev *i2c_dev = data;
    uint32_t                val, err;

    val = bcm2835_i2c_readl(i2c_dev, BCM2835_I2C_S);
    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_S, val);

    err = val & (BCM2835_I2C_S_CLKT | BCM2835_I2C_S_ERR);

    if (err) {
        i2c_dev->msg_err = err;
        complete(&i2c_dev->completion);
        return IRQ_HANDLED;
    }

    if (val & BCM2835_I2C_S_RXD) {
        bcm2835_drain_rxfifo(i2c_dev);

        if (!(val & BCM2835_I2C_S_DONE)) {
            return IRQ_HANDLED;
        }
    }

    if (val & BCM2835_I2C_S_DONE) {
        if (i2c_dev->msg_buf_remaining) {
            i2c_dev->msg_err = BCM2835_I2C_S_LEN;
        } else {
            i2c_dev->msg_err = 0;
        }

        complete(&i2c_dev->completion);
        return IRQ_HANDLED;
    }

    if (val & BCM2835_I2C_S_TXD) {
        bcm2835_fill_txfifo(i2c_dev);
        return IRQ_HANDLED;
    }

    return IRQ_NONE;
}

/**
 * @brief 在 BCM2835 控制器上完成一条 I2C 消息
 *
 * @details 实现要点：
 *          - 记录缓冲区与长度，重置完成量，写 C 寄存器清空 FIFO；
 *          - 读消息置 READ|INTR，写消息置 INTT 并预先填充发送 FIFO；
 *          - 追加 ST（起始）、INTD（DONE 中断）、I2CEN（使能）位；
 *          - 依次写地址、长度与控制寄存器启动传输，等待 1 秒超时；
 *          - 超时后清 FIFO 并返回 -ETIMEDOUT；
 *          - 无错误返回 0；若为 NAK 且消息带 I2C_M_IGNORE_NAK 也返回 0；
 *            其余情况按 ERR 位返回 -EREMOTEIO，否则 -EIO。
 *
 * @param[in,out] i2c_dev 控制器私有数据
 * @param[in] msg 待传输的消息
 *
 * @return 0 表示成功，负值表示超时或总线错误
 */

static int bcm2835_i2c_xfer_msg(struct bcm2835_i2c_dev *i2c_dev, struct i2c_msg *msg)
{
    uint32_t c;
    uint64_t time_left;

    i2c_dev->msg_buf           = msg->buf;
    i2c_dev->msg_buf_remaining = msg->len;
    reinit_completion(&i2c_dev->completion);

    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_C, BCM2835_I2C_C_CLEAR);

    if (msg->flags & I2C_M_RD) {
        c = BCM2835_I2C_C_READ | BCM2835_I2C_C_INTR;
    } else {
        c = BCM2835_I2C_C_INTT;
        bcm2835_fill_txfifo(i2c_dev);
    }

    c |= BCM2835_I2C_C_ST | BCM2835_I2C_C_INTD | BCM2835_I2C_C_I2CEN;

    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_A, msg->addr);
    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_DLEN, msg->len);
    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_C, c);

    time_left = wait_for_completion_timeout(&i2c_dev->completion, BCM2835_I2C_TIMEOUT);
    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_C, BCM2835_I2C_C_CLEAR);

    if (!time_left) {
        dev_err(i2c_dev->dev, "i2c transfer timed out\n");
        return -ETIMEDOUT;
    }

    if (likely(!i2c_dev->msg_err)) {
        return 0;
    }

    if ((i2c_dev->msg_err & BCM2835_I2C_S_ERR) && (msg->flags & I2C_M_IGNORE_NAK)) {
        return 0;
    }

    dev_err(i2c_dev->dev, "i2c transfer failed: %x\n", i2c_dev->msg_err);

    if (i2c_dev->msg_err & BCM2835_I2C_S_ERR) {
        return -EREMOTEIO;
    } else {
        return -EIO;
    }
}

/**
 * @brief 顺序传输一组 I2C 消息
 *
 * @details 逐条调用 bcm2835_i2c_xfer_msg()，遇到错误立即停止。
 *
 * @param[in] adap I2C 适配器，其数据指向 struct bcm2835_i2c_dev
 * @param[in] msgs 消息数组
 * @param[in] num 消息个数
 *
 * @return 成功时返回已传输的消息条数；出错时返回该条消息的错误码
 */

static int bcm2835_i2c_xfer(struct i2c_adapter *adap, struct i2c_msg msgs[], int num)
{
    struct bcm2835_i2c_dev *i2c_dev = i2c_get_adapdata(adap);
    int                     i;
    int                     ret = 0;

    for (i = 0; i < num; i++) {
        ret = bcm2835_i2c_xfer_msg(i2c_dev, &msgs[i]);

        if (ret) {
            break;
        }
    }

    return ret ?: i;
}

/**
 * @brief 报告适配器支持的功能
 *
 * @param[in] adap I2C 适配器（未使用）
 *
 * @return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL
 */

static uint32_t bcm2835_i2c_func(struct i2c_adapter *adap)
{
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL;
}

static const struct i2c_algorithm bcm2835_i2c_algo = {
    .master_xfer   = bcm2835_i2c_xfer,
    .functionality = bcm2835_i2c_func,
};

/**
 * @brief BCM2835 I2C 控制器探测
 *
 * @details 实现要点：
 *          - 分配并清零私有结构，保存为驱动数据，初始化完成量；
 *          - 映射第 0 个寄存器区域，取得时钟；
 *          - 读取 clock-frequency（缺失时按 100KHz），按核心时钟向上取整算出分频值，
 *            若为奇数再加一（硬件忽略最低位）；
 *          - 解析第 0 个中断并注册共享中断处理；
 *          - 填充 i2c_adapter（名称、算法、父设备、设备树节点），清控制寄存器
 *            后调用 i2c_add_adapter() 注册适配器；
 *          - 失败路径会注销中断并解除寄存器映射。
 *
 * @param[in] dev 匹配 "brcm,bcm2835-i2c" 的设备
 *
 * @return 0 表示成功，负值表示内存、映射、时钟、中断或适配器注册失败
 */

static int bcm2835_i2c_probe(vmm_device_t *dev)
{
    struct bcm2835_i2c_dev *i2c_dev;
    virtual_addr_t          mem;
    uint32_t                bus_clock_rate, divider;
    int                     ret;
    struct i2c_adapter     *adap;

    i2c_dev = devm_kzalloc(dev, sizeof(*i2c_dev), GFP_KERNEL);

    if (!i2c_dev) {
        return -ENOMEM;
    }

    vmm_device_driver_set_data(dev, i2c_dev);
    i2c_dev->dev = dev;
    init_completion(&i2c_dev->completion);

    ret = vmm_device_tree_request_regmap(dev->of_node, &mem, 0, "BCM2835 I2C");

    if (ret) {
        return ret;
    }

    i2c_dev->regs = (void *)mem;

    i2c_dev->clk  = devm_clock_get(dev, NULL);

    if (IS_ERR(i2c_dev->clk)) {
        dev_err(dev, "Could not get clock\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c_dev->regs, 0);
        return PTR_ERR(i2c_dev->clk);
    }

    ret = of_property_read_u32(dev->of_node, "clock-frequency", &bus_clock_rate);

    if (ret < 0) {
        dev_warn(dev, "Could not read clock-frequency property\n");
        bus_clock_rate = 100000;
    }

    divider = DIV_ROUND_UP(clock_get_rate(i2c_dev->clk), bus_clock_rate);

    /*
     * Per the datasheet, the register is always interpreted as an even
     * number, by rounding down. In other words, the LSB is ignored. So,
     * if the LSB is set, increment the divider to avoid any issue.
     */
    if (divider & 1) {
        divider++;
    }

    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_DIV, divider);

    i2c_dev->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!i2c_dev->irq) {
        dev_err(dev, "No IRQ resource\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c_dev->regs, 0);
        return -ENODEV;
    }

    ret = request_irq(i2c_dev->irq, bcm2835_i2c_isr, IRQF_SHARED, dev_name(dev), i2c_dev);

    if (ret) {
        dev_err(dev, "Could not request IRQ\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c_dev->regs, 0);
        return -ENODEV;
    }

    adap = &i2c_dev->adapter;
    i2c_set_adapdata(adap, i2c_dev);
    adap->owner = THIS_MODULE;
    adap->class = I2C_CLASS_DEPRECATED;
    strlcpy(adap->name, "bcm2835 I2C adapter", sizeof(adap->name));
    adap->algo        = &bcm2835_i2c_algo;
    adap->dev.parent  = dev;
    adap->dev.of_node = dev->of_node;

    bcm2835_i2c_writel(i2c_dev, BCM2835_I2C_C, 0);

    ret = i2c_add_adapter(adap);

    if (ret) {
        free_irq(i2c_dev->irq, i2c_dev);
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c_dev->regs, 0);
    }

    return ret;
}

/**
 * @brief BCM2835 I2C 控制器移除
 *
 * @details 注销中断、解除寄存器映射、删除 I2C 适配器。
 *
 * @param[in] dev 待移除的设备
 *
 * @return 始终返回 0
 */

static int bcm2835_i2c_remove(vmm_device_t *dev)
{
    struct bcm2835_i2c_dev *i2c_dev = vmm_device_driver_get_data(dev);

    free_irq(i2c_dev->irq, i2c_dev);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)i2c_dev->regs, 0);
    i2c_del_adapter(&i2c_dev->adapter);

    return 0;
}

static const struct of_device_id bcm2835_i2c_of_match[] = {
    {.compatible = "brcm,bcm2835-i2c"},
    {},
};
MODULE_DEVICE_TABLE(of, bcm2835_i2c_of_match);

#if 0
static struct platform_driver bcm2835_i2c_driver = {
    .probe      = bcm2835_i2c_probe,
    .remove     = bcm2835_i2c_remove,
    .driver     = {
        .name   = "i2c-bcm2835",
        .of_match_table = bcm2835_i2c_of_match,
    },
};
module_platform_driver(bcm2835_i2c_driver);

MODULE_AUTHOR("Stephen Warren <swarren@wwwdotorg.org>");
MODULE_DESCRIPTION("BCM2835 I2C bus adapter");
MODULE_LICENSE("GPL v2");
MODULE_ALIAS("platform:i2c-bcm2835");
#else
static vmm_driver_t bcm2835_i2c_driver = {
    .name        = "i2c-bcm2835",
    .probe       = bcm2835_i2c_probe,
    .remove      = bcm2835_i2c_remove,
    .match_table = bcm2835_i2c_of_match,
};

/**
 * @brief BCM2835 I2C 驱动模块初始化
 *
 * @details 向设备驱动框架注册 bcm2835_i2c_driver。
 *
 * @return 注册结果，0 表示成功
 */

static int __init bcm2835_i2c_driver_init(void)
{
    return vmm_device_driver_register_driver(&bcm2835_i2c_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit bcm2835_i2c_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm2835_i2c_driver);
}

VMM_DECLARE_MODULE("BCM2835 I2C bus adapter", "Stephen Warren", "GPLv2", (I2C_IPRIORITY + 1), bcm2835_i2c_driver_init, bcm2835_i2c_driver_exit);
#endif
