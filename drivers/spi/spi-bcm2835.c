/**
 * @file drivers/spi/spi-bcm2835.c
 * @brief 中文简要说明
 */
/*
 * Driver for Broadcom BCM2835 SPI Controllers
 *
 * Copyright (C) 2012 Chris Boot
 * Copyright (C) 2013 Stephen Warren
 *
 * This driver is inspired by:
 * spi-ath79.c, Copyright (C) 2009-2011 Gabor Juhos <juhosg@openwrt.org>
 * spi-atmel.c, Copyright (C) 2006 Atmel Corporation
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 */

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/log2.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/spi/spi.h>

/* SPI register offsets */
#define BCM2835_SPI_CS          0x00
#define BCM2835_SPI_FIFO        0x04
#define BCM2835_SPI_CLK         0x08
#define BCM2835_SPI_DLEN        0x0c
#define BCM2835_SPI_LTOH        0x10
#define BCM2835_SPI_DC          0x14

/* Bitfields in CS */
#define BCM2835_SPI_CS_LEN_LONG 0x02000000
#define BCM2835_SPI_CS_DMA_LEN  0x01000000
#define BCM2835_SPI_CS_CSPOL2   0x00800000
#define BCM2835_SPI_CS_CSPOL1   0x00400000
#define BCM2835_SPI_CS_CSPOL0   0x00200000
#define BCM2835_SPI_CS_RXF      0x00100000
#define BCM2835_SPI_CS_RXR      0x00080000
#define BCM2835_SPI_CS_TXD      0x00040000
#define BCM2835_SPI_CS_RXD      0x00020000
#define BCM2835_SPI_CS_DONE     0x00010000
#define BCM2835_SPI_CS_LEN      0x00002000
#define BCM2835_SPI_CS_REN      0x00001000
#define BCM2835_SPI_CS_ADCS     0x00000800
#define BCM2835_SPI_CS_INTR     0x00000400
#define BCM2835_SPI_CS_INTD     0x00000200
#define BCM2835_SPI_CS_DMAEN    0x00000100
#define BCM2835_SPI_CS_TA       0x00000080
#define BCM2835_SPI_CS_CSPOL    0x00000040
#define BCM2835_SPI_CS_CLEAR_RX 0x00000020
#define BCM2835_SPI_CS_CLEAR_TX 0x00000010
#define BCM2835_SPI_CS_CPOL     0x00000008
#define BCM2835_SPI_CS_CPHA     0x00000004
#define BCM2835_SPI_CS_CS_10    0x00000002
#define BCM2835_SPI_CS_CS_01    0x00000001

#define BCM2835_SPI_TIMEOUT_MS  30000
#define BCM2835_SPI_MODE_BITS   (SPI_CPOL | SPI_CPHA | SPI_CS_HIGH | SPI_NO_CS)

#define DRV_NAME                "spi-bcm2835"

struct bcm2835_spi {
    void __iomem     *regs;
    struct clk       *clk;
    int               irq;
    struct completion done;
    const uint8_t    *tx_buf;
    uint8_t          *rx_buf;
    int               len;
};

/**
 * @brief 读取 BCM2835 SPI 寄存器
 *
 * @param[in] bs 控制器私有结构，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 寄存器值
 */

static inline uint32_t bcm2835_rd(struct bcm2835_spi *bs, unsigned reg)
{
    return readl(bs->regs + reg);
}

/**
 * @brief 写 BCM2835 SPI 寄存器
 *
 * @param[in] bs 控制器私有结构，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static inline void bcm2835_wr(struct bcm2835_spi *bs, unsigned reg, uint32_t val)
{
    writel(val, bs->regs + reg);
}

/**
 * @brief 从 RX FIFO 读出指定数量的字节
 *
 * @details 连续读 len 次 FIFO 寄存器；若设置了 rx_buf，则依次写入接收
 *          缓冲区并推进指针，否则丢弃数据。
 *
 * @param[in,out] bs 控制器私有结构，rx_buf 指针会被推进
 * @param[in] len 要读取的字节数
 */

static inline void bcm2835_rd_fifo(struct bcm2835_spi *bs, int len)
{
    uint8_t byte;

    while (len--) {
        byte = bcm2835_rd(bs, BCM2835_SPI_FIFO);

        if (bs->rx_buf) {
            *bs->rx_buf++ = byte;
        }
    }
}

/**
 * @brief 向 TX FIFO 写入最多 len 个字节
 *
 * @details 实际写入量同时受 bs->len（剩余待发送字节数）限制；tx_buf 为空
 *          时写入 0 以产生时钟。每写一个字节递减 bs->len，因此该函数同时
 *          维护传输进度。
 *
 * @param[in,out] bs 控制器私有结构，tx_buf 与 len 会被更新
 * @param[in] len 本次希望写入的字节数
 */

static inline void bcm2835_wr_fifo(struct bcm2835_spi *bs, int len)
{
    uint8_t byte;

    if (len > bs->len) {
        len = bs->len;
    }

    while (len--) {
        byte = bs->tx_buf ? *bs->tx_buf++ : 0;
        bcm2835_wr(bs, BCM2835_SPI_FIFO, byte);
        bs->len--;
    }
}

/**
 * @brief BCM2835 SPI 中断处理程序
 *
 * @details 读取 CS 寄存器后分两种情况：
 *          1. RXR（接收 FIFO 需要读取）且仍有待发送字节时，读走 12 字节
 *             并补写最多 12 字节，然后直接返回，以保持 FIFO 流水；
 *          2. DONE（TX 空）时，若仍有待发送字节（传输刚开始）则先填充
 *             16 字节；否则说明传输结束，关闭 INTR/INTD 中断位并
 *             complete(&bs->done) 唤醒 bcm2835_spi_transfer_one。
 *          其他情况返回 IRQ_NONE。
 *
 * @param[in] irq 中断号（本实现未使用）
 * @param[in] dev_id spi_master 指针
 *
 * @return IRQ_HANDLED 表示已处理，IRQ_NONE 表示非本设备中断
 */

static irqreturn_t bcm2835_spi_interrupt(int irq, void *dev_id)
{
    struct spi_master  *master = dev_id;
    struct bcm2835_spi *bs     = spi_master_get_devdata(master);
    uint32_t            cs     = bcm2835_rd(bs, BCM2835_SPI_CS);

    /*
     * RXR - RX needs Reading. This means 12 (or more) bytes have been
     * transmitted and hence 12 (or more) bytes have been received.
     *
     * The FIFO is 16-bytes deep. We check for this interrupt to keep the
     * FIFO full; we have a 4-byte-time buffer for IRQ latency. We check
     * this before DONE (TX empty) just in case we delayed processing this
     * interrupt for some reason.
     *
     * We only check for this case if we have more bytes to TX; at the end
     * of the transfer, we ignore this pipelining optimization, and let
     * bcm2835_spi_finish_transfer() drain the RX FIFO.
     */
    if (bs->len && (cs & BCM2835_SPI_CS_RXR)) {
        /* Read 12 bytes of data */
        bcm2835_rd_fifo(bs, 12);

        /* Write up to 12 bytes */
        bcm2835_wr_fifo(bs, 12);

        /*
         * We must have written something to the TX FIFO due to the
         * bs->len check above, so cannot be DONE. Hence, return
         * early. Note that DONE could also be set if we serviced an
         * RXR interrupt really late.
         */
        return IRQ_HANDLED;
    }

    /*
     * DONE - TX empty. This occurs when we first enable the transfer
     * since we do not pre-fill the TX FIFO. At any other time, given that
     * we refill the TX FIFO above based on RXR, and hence ignore DONE if
     * RXR is set, DONE really does mean end-of-transfer.
     */
    if (cs & BCM2835_SPI_CS_DONE) {
        if (bs->len) { /* First interrupt in a transfer */
            bcm2835_wr_fifo(bs, 16);
        } else {       /* Transfer complete */
            /* Disable SPI interrupts */
            cs &= ~(BCM2835_SPI_CS_INTR | BCM2835_SPI_CS_INTD);
            bcm2835_wr(bs, BCM2835_SPI_CS, cs);

            /*
             * Wake up bcm2835_spi_transfer_one(), which will call
             * bcm2835_spi_finish_transfer(), to drain the RX FIFO.
             */
            complete(&bs->done);
        }

        return IRQ_HANDLED;
    }

    return IRQ_NONE;
}

/**
 * @brief 启动一次 SPI 传输
 *
 * @details 实现要点：
 *          1. 依据 tfr->speed_hz 与控制器时钟计算分频：频率不低于时钟一半
 *             时取 2，否则取不小于 clock/spi 的 2 的幂，超过 65535 时改用
 *             0（最慢）；speed_hz 为 0 时也用 0；
 *          2. 按 spi->mode 设置 CPOL、CPHA，若非 SPI_NO_CS 则按
 *             SPI_CS_HIGH 设置片选极性并写入片选号；
 *          3. 重置 done 完成量、记录 tx_buf/rx_buf/len，写 CLK 分频后写
 *             CS（含 TA 位）启动硬件，硬件会立即产生一次 DONE 中断。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] tfr 本次传输描述
 *
 * @return 恒为 0
 */

static int bcm2835_spi_start_transfer(struct spi_device *spi, struct spi_transfer *tfr)
{
    struct bcm2835_spi *bs = spi_master_get_devdata(spi->master);
    uint64_t            spi_hz, clock_hz, cdiv;
    uint32_t            cs = BCM2835_SPI_CS_INTR | BCM2835_SPI_CS_INTD | BCM2835_SPI_CS_TA;

    spi_hz                 = tfr->speed_hz;
    clock_hz               = clock_get_rate(bs->clk);

    if (spi_hz >= clock_hz / 2) {
        cdiv = 2; /* clock_hz/2 is the fastest we can go */
    } else if (spi_hz) {
        /* CDIV must be a power of two */
        cdiv = roundup_pow_of_two(DIV_ROUND_UP(clock_hz, spi_hz));

        if (cdiv >= 65536) {
            cdiv = 0; /* 0 is the slowest we can go */
        }
    } else {
        cdiv = 0;     /* 0 is the slowest we can go */
    }

    if (spi->mode & SPI_CPOL) {
        cs |= BCM2835_SPI_CS_CPOL;
    }

    if (spi->mode & SPI_CPHA) {
        cs |= BCM2835_SPI_CS_CPHA;
    }

    if (!(spi->mode & SPI_NO_CS)) {
        if (spi->mode & SPI_CS_HIGH) {
            cs |= BCM2835_SPI_CS_CSPOL;
            cs |= BCM2835_SPI_CS_CSPOL0 << spi->chip_select;
        }

        cs |= spi->chip_select;
    }

    reinit_completion(&bs->done);
    bs->tx_buf = tfr->tx_buf;
    bs->rx_buf = tfr->rx_buf;
    bs->len    = tfr->len;

    bcm2835_wr(bs, BCM2835_SPI_CLK, cdiv);
    /*
     * Enable the HW block. This will immediately trigger a DONE (TX
     * empty) interrupt, upon which we will fill the TX FIFO with the
     * first TX bytes. Pre-filling the TX FIFO here to avoid the
     * interrupt doesn't work:-(
     */
    bcm2835_wr(bs, BCM2835_SPI_CS, cs);

    return 0;
}

/**
 * @brief 结束一次 SPI 传输：排空 RX FIFO 并按需释放片选
 *
 * @details 只要 CS 中 RXD 位仍置位就继续读走 1 字节，直至 RX FIFO 空；
 *          若 tfr->delay_usecs 非零则延时；cs_change 为真时清除 TA 位
 *          以结束本次片选。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] tfr 本次传输描述
 * @param[in] cs_change 是否在本次传输后释放片选
 *
 * @return 恒为 0
 */

static int bcm2835_spi_finish_transfer(struct spi_device *spi, struct spi_transfer *tfr, bool cs_change)
{
    struct bcm2835_spi *bs = spi_master_get_devdata(spi->master);
    uint32_t            cs = bcm2835_rd(bs, BCM2835_SPI_CS);

    /* Drain RX FIFO */
    while (cs & BCM2835_SPI_CS_RXD) {
        bcm2835_rd_fifo(bs, 1);
        cs = bcm2835_rd(bs, BCM2835_SPI_CS);
    }

    if (tfr->delay_usecs) {
        udelay(tfr->delay_usecs);
    }

    if (cs_change) {
        /* Clear TA flag */
        bcm2835_wr(bs, BCM2835_SPI_CS, cs & ~BCM2835_SPI_CS_TA);
    }

    return 0;
}

/**
 * @brief 逐条执行消息中的传输
 *
 * @details 对 m->transfers 中每个 transfer 依次执行 start_transfer，然后
 *          以 BCM2835_SPI_TIMEOUT_MS 为超时等待 done 完成量；超时则置
 *          -ETIMEDOUT。随后根据 tfr->cs_change 或是否为最后一条决定是否
 *          释放片选并调用 finish_transfer，累加 actual_length。
 *          退出时清空收发 FIFO、记录 mesg->status 并结束当前消息。
 *
 * @param[in] master SPI 控制器
 * @param[in,out] mesg 待处理消息，status 与 actual_length 会被更新
 *
 * @return 恒为 0（真正的错误通过 mesg->status 返回）
 */

static int bcm2835_spi_transfer_one(struct spi_master *master, struct spi_message *mesg)
{
    struct bcm2835_spi  *bs = spi_master_get_devdata(master);
    struct spi_transfer *tfr;
    struct spi_device   *spi = mesg->spi;
    int                  err = 0;
    uint32_t             timeout;
    bool                 cs_change;

    list_for_each_entry(tfr, &mesg->transfers, transfer_list)
    {
        err = bcm2835_spi_start_transfer(spi, tfr);

        if (err) {
            goto out;
        }

        timeout = wait_for_completion_timeout(&bs->done, msecs_to_jiffies(BCM2835_SPI_TIMEOUT_MS));

        if (!timeout) {
            err = -ETIMEDOUT;
            goto out;
        }

        cs_change = tfr->cs_change || list_is_last(&tfr->transfer_list, &mesg->transfers);

        err       = bcm2835_spi_finish_transfer(spi, tfr, cs_change);

        if (err) {
            goto out;
        }

        mesg->actual_length += (tfr->len - bs->len);
    }

out:
    /* Clear FIFOs, and disable the HW block */
    bcm2835_wr(bs, BCM2835_SPI_CS, BCM2835_SPI_CS_CLEAR_RX | BCM2835_SPI_CS_CLEAR_TX);
    mesg->status = err;
    spi_finalize_current_message(master);

    return 0;
}

/**
 * @brief BCM2835 SPI 控制器 probe
 *
 * @details 实现要点：
 *          1. spi_alloc_master 分配控制器，保存到设备私有数据；
 *          2. 设置 mode_bits、8 位字宽、3 个片选、总线号 0 及
 *             transfer_one_message 回调，初始化 done 完成量；
 *          3. 申请寄存器映射、取时钟并使能、解析并注册中断；
 *          4. 清空收发 FIFO 完成硬件初始配置，最后注册 spi_master。
 *          失败路径分别解映射、关时钟并释放 master。
 *
 * @param[in] dev 设备模型中的 BCM2835 SPI 设备
 *
 * @return 0 表示成功，否则为负错误码
 */

static int bcm2835_spi_probe(vmm_device_t *dev)
{
    struct spi_master  *master;
    struct bcm2835_spi *bs;
#if 0
    struct resource *res;
#endif
    virtual_addr_t mem;
#if 0
    int err, ret;
#endif
    int err;

    master = spi_alloc_master(dev, sizeof(*bs));

    if (!master) {
        dev_err(dev, "spi_alloc_master() failed\n");
        return -ENOMEM;
    }

#if 0
    platform_set_drvdata(pdev, master);
#endif
    vmm_device_driver_set_data(dev, master);
    master->mode_bits            = BCM2835_SPI_MODE_BITS;
    master->bits_per_word_mask   = SPI_BPW_MASK(8);
    master->num_chipselect       = 3;
    master->bus_num              = 0;
    master->transfer_one_message = bcm2835_spi_transfer_one;
    master->dev.of_node          = dev->of_node;

    bs                           = spi_master_get_devdata(master);

    init_completion(&bs->done);
#if 0
    res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    bs->regs = devm_ioremap_resource(&pdev->dev, res);

    if (IS_ERR(bs->regs)) {
        err = PTR_ERR(bs->regs);
        goto out_master_put;
    }

    bs->clk = devm_clock_get(&pdev->dev, NULL);

    if (IS_ERR(bs->clk)) {
        err = PTR_ERR(bs->clk);
        dev_err(&pdev->dev, "could not get clk: %d\n", err);
        goto out_master_put;
    }

    bs->irq = irq_of_parse_and_map(pdev->dev.of_node, 0);

    if (bs->irq <= 0) {
        dev_err(&pdev->dev, "could not get IRQ: %d\n", bs->irq);
        err = bs->irq ? bs->irq : -ENODEV;
        goto out_master_put;
    }

#endif
    err = vmm_device_tree_request_regmap(dev->of_node, &mem, 0, "BCM2835 SPI");

    if (err) {
        goto out_master_put;
    }

    bs->regs = (void *)mem;
    bs->clk  = devm_clock_get(dev, NULL);

    if (IS_ERR(bs->clk)) {
        dev_err(dev, "Could not get clock\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)bs->regs, 0);
        err = PTR_ERR(bs->clk);
        goto out_master_put;
    }

    bs->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!bs->irq) {
        dev_err(dev, "No IRQ resource\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)bs->regs, 0);
        err = -ENODEV;
        goto out_master_put;
    }

    clock_prepare_enable(bs->clk);
#if 0
    err = devm_request_irq(&pdev->dev, bs->irq, bcm2835_spi_interrupt, 0,
                           dev_name(&pdev->dev), master);

    if (err) {
        dev_err(&pdev->dev, "could not request IRQ: %d\n", err);
        goto out_clock_disable;
    }

#endif
    err = request_irq(bs->irq, bcm2835_spi_interrupt, IRQF_SHARED, dev_name(dev), master);

    if (err) {
        dev_err(dev, "Could not request IRQ\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)bs->regs, 0);
        goto out_clock_disable;
    }

    /* initialise the hardware */
    bcm2835_wr(bs, BCM2835_SPI_CS, BCM2835_SPI_CS_CLEAR_RX | BCM2835_SPI_CS_CLEAR_TX);
#if 0
    err = devm_spi_register_master(&pdev->dev, master);

    if (err) {
        dev_err(&pdev->dev, "could not register SPI master: %d\n", err);
        goto out_clock_disable;
    }

#endif
    err = spi_register_master(master);

    if (err) {
        dev_err(dev, "could not register SPI master: %d\n", err);
        goto out_clock_disable;
    }

    dev_info(dev, "BCM2835 SPI Probe completed\n");
    return 0;

out_clock_disable:
    clock_disable_unprepare(bs->clk);
out_master_put:
    spi_master_put(master);
    return err;
}

/**
 * @brief BCM2835 SPI 控制器 remove
 *
 * @details 清空收发 FIFO、释放中断、解映射寄存器并关闭时钟。
 *
 * @param[in] dev 设备模型中的 BCM2835 SPI 设备
 *
 * @return 恒为 0
 *
 * @note 此处以 bs 作为 dev_id 调用 free_irq，而 probe 中注册时传入的
 *       dev_id 是 master，两者不一致；同时未调用 spi_master_put 释放
 *       控制器的引用。
 */

static int bcm2835_spi_remove(vmm_device_t *dev)
{
    struct spi_master  *master = vmm_device_driver_get_data(dev);
    struct bcm2835_spi *bs     = spi_master_get_devdata(master);
    /* Clear FIFOs, and disable the HW block */
    bcm2835_wr(bs, BCM2835_SPI_CS, BCM2835_SPI_CS_CLEAR_RX | BCM2835_SPI_CS_CLEAR_TX);

    free_irq(bs->irq, bs);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)bs->regs, 0);
    clock_disable_unprepare(bs->clk);
    return 0;
}

static const struct of_device_id bcm2835_spi_match[] = {
    {
     .compatible = "brcm,bcm2835-spi",
     },
    {}
};
MODULE_DEVICE_TABLE(of, bcm2835_spi_match);
#if 0
static struct platform_driver bcm2835_spi_driver = {
    .driver     = {
        .name       = DRV_NAME,
        .owner      = THIS_MODULE,
        .of_match_table = bcm2835_spi_match,
    },
    .probe      = bcm2835_spi_probe,
    .remove     = bcm2835_spi_remove,
};
module_platform_driver(bcm2835_spi_driver);

MODULE_DESCRIPTION("SPI controller driver for Broadcom BCM2835");
MODULE_AUTHOR("Chris Boot <bootc@bootc.net>");
MODULE_LICENSE("GPL v2");
#endif

static vmm_driver_t bcm2835_spi_driver = {
    .name        = "BCM2835 SPI driver",
    .match_table = bcm2835_spi_match,
    .probe       = bcm2835_spi_probe,
    .remove      = bcm2835_spi_remove,
};

/**
 * @brief 模块初始化：注册 BCM2835 SPI 控制器驱动
 *
 * @details 以 compatible = "brcm,bcm2835-spi" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，0 表示成功
 */

static int __init bcm_spi_init(void)
{
    return vmm_device_driver_register_driver(&bcm2835_spi_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit bcm_spi_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm2835_spi_driver);
}

#define MODULE_DESC      "SPI controller driver for Broadcom BCM2835"
#define MODULE_AUTHOR    "Chaitanya Dhere"
#define MODULE_LICENSE   "GPL v2"
#define MODULE_IPRIORITY (SPI_IPRIORITY + 1)
#define MODULE_INIT      bcm_spi_init
#define MODULE_EXIT      bcm_spi_exit

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
