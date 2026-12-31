/**
 * @file drivers/spi/spi-imx.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 drivers/spi/spi-imx.c
 *
 * Copyright 2004-2007 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2008 Juergen Beisert
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation
 * 51 Franklin Street, Fifth Floor
 * Boston, MA  02110-1301, USA.
 *
 * @file spi-imx.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief i.MX SPI driver
 */

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/spi/spi_bitbang.h>
#include <linux/types.h>

#include <linux/platform_data/spi-imx.h>

#define DRIVER_NAME    "spi_imx"

#define MXC_CSPIRXDATA 0x00
#define MXC_CSPITXDATA 0x04
#define MXC_CSPICTRL   0x08
#define MXC_CSPIINT    0x0c
#define MXC_RESET      0x1c

/* generic defines to abstract from the different register layouts */
#define MXC_INT_RR     (1 << 0) /* Receive data ready interrupt */
#define MXC_INT_TE     (1 << 1) /* Transmit FIFO empty interrupt */

struct spi_imx_config {
    uint32_t speed_hz;
    uint32_t bpw;
    uint32_t mode;
    uint8_t  cs;
};

enum spi_imx_devtype {
    IMX1_CSPI,
    IMX21_CSPI,
    IMX27_CSPI,
    IMX31_CSPI,
    IMX35_CSPI,  /* CSPI on all i.mx except above */
    IMX51_ECSPI, /* ECSPI on i.mx51 and later */
};

struct spi_imx_data;

struct spi_imx_devtype_data {
    void (*intctrl)(struct spi_imx_data *, int);
    int (*config)(struct spi_imx_data *, struct spi_imx_config *);
    void (*trigger)(struct spi_imx_data *);
    int (*rx_available)(struct spi_imx_data *);
    void (*reset)(struct spi_imx_data *);
    enum spi_imx_devtype devtype;
};

struct spi_imx_data {
    struct spi_bitbang bitbang;

    struct completion xfer_done;
    void __iomem     *base;
    uint32_t          irq;
    struct clk       *clock_per;
    struct clk       *clock_ipg;
    uint64_t          spi_clock;

    uint32_t count;
    void (*tx)(struct spi_imx_data *);
    void (*rx)(struct spi_imx_data *);
    void       *rx_buf;
    const void *tx_buf;
    uint32_t    txfifo; /* number of words pushed in tx FIFO */

    const struct spi_imx_devtype_data *devtype_data;
    int                                chipselect[0];
};

/**
 * @brief 判断控制器是否为 i.MX27 CSPI 变体
 *
 * @param[in] d SPI 控制器私有数据
 *
 * @return 是 IMX27_CSPI 返回 1，否则返回 0
 */

static inline int is_imx27_cspi(struct spi_imx_data *d)
{
    return d->devtype_data->devtype == IMX27_CSPI;
}

/**
 * @brief 判断控制器是否为 i.MX35 CSPI 变体
 *
 * @param[in] d SPI 控制器私有数据
 *
 * @return 是 IMX35_CSPI 返回 1，否则返回 0
 */

static inline int is_imx35_cspi(struct spi_imx_data *d)
{
    return d->devtype_data->devtype == IMX35_CSPI;
}

/**
 * @brief 获取控制器 FIFO 深度
 *
 * @details i.MX51 eCSPI 的 FIFO 为 64 项，其余 CSPI 变体为 8 项。
 *
 * @param[in] d SPI 控制器私有数据
 *
 * @return FIFO 可容纳的字数
 */

static inline unsigned spi_imx_get_fifosize(struct spi_imx_data *d)
{
    return (d->devtype_data->devtype == IMX51_ECSPI) ? 64 : 8;
}

#define MXC_SPI_BUF_RX(type)                                                                                                                         \
    static void spi_imx_buf_rx_##type(struct spi_imx_data *spi_imx)                                                                                  \
    {                                                                                                                                                \
        uint32_t val = readl(spi_imx->base + MXC_CSPIRXDATA);                                                                                        \
                                                                                                                                                     \
        if (spi_imx->rx_buf) {                                                                                                                       \
            *(type *)spi_imx->rx_buf = val;                                                                                                          \
            spi_imx->rx_buf += sizeof(type);                                                                                                         \
        }                                                                                                                                            \
    }

#define MXC_SPI_BUF_TX(type)                                                                                                                         \
    static void spi_imx_buf_tx_##type(struct spi_imx_data *spi_imx)                                                                                  \
    {                                                                                                                                                \
        type val = 0;                                                                                                                                \
                                                                                                                                                     \
        if (spi_imx->tx_buf) {                                                                                                                       \
            val = *(type *)spi_imx->tx_buf;                                                                                                          \
            spi_imx->tx_buf += sizeof(type);                                                                                                         \
        }                                                                                                                                            \
                                                                                                                                                     \
        spi_imx->count -= sizeof(type);                                                                                                              \
                                                                                                                                                     \
        writel(val, spi_imx->base + MXC_CSPITXDATA);                                                                                                 \
    }

MXC_SPI_BUF_RX(uint8_t)
MXC_SPI_BUF_TX(uint8_t)
MXC_SPI_BUF_RX(uint16_t)
MXC_SPI_BUF_TX(uint16_t)
MXC_SPI_BUF_RX(uint32_t)
MXC_SPI_BUF_TX(uint32_t)

/* First entry is reserved, second entry is valid only if SDHC_SPIEN is set
 * (which is currently not the case in this driver)
 */
static int mxc_clockdivs[] = {0, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024};

/**
 * @brief 为 i.MX21/27 CSPI 查表选择时钟分频档位
 *
 * @details 从 mxc_clockdivs 的第 2 项开始（第 0/1 项保留）线性搜索，
 *          返回第一个满足 fspi * div >= fin 的下标；找不到时返回 max。
 *
 * @param[in] fin 输入时钟频率
 * @param[in] fspi 目标 SPI 时钟频率
 * @param[in] max 搜索上界（i.MX27 为 16，其余为 18）
 *
 * @return 分频档位下标，或 max 表示使用最慢档
 */
static uint32_t spi_imx_clockdiv_1(uint32_t fin, uint32_t fspi, uint32_t max)
{
    int i;

    for (i = 2; i < max; i++) {
        if (fspi * mxc_clockdivs[i] >= fin) {
            return i;
        }
    }

    return max;
}

/**
 * @brief 为 i.MX1/31/35 CSPI 按 2 的幂搜索时钟分频档位
 *
 * @details 分频值从 4 开始每轮翻倍，共尝试 7 档（i = 0..6），返回第一个
 *          满足 fspi * div >= fin 的档位下标；都不满足时返回 7。
 *
 * @param[in] fin 输入时钟频率
 * @param[in] fspi 目标 SPI 时钟频率
 *
 * @return 分频档位（0..7）
 */
static uint32_t spi_imx_clockdiv_2(uint32_t fin, uint32_t fspi)
{
    int i, div = 4;

    for (i = 0; i < 7; i++) {
        if (fspi * div >= fin) {
            return i;
        }

        div <<= 1;
    }

    return 7;
}

#define MX51_ECSPI_CTRL                0x08
#define MX51_ECSPI_CTRL_ENABLE         (1 << 0)
#define MX51_ECSPI_CTRL_XCH            (1 << 2)
#define MX51_ECSPI_CTRL_MODE_MASK      (0xf << 4)
#define MX51_ECSPI_CTRL_POSTDIV_OFFSET 8
#define MX51_ECSPI_CTRL_PREDIV_OFFSET  12
#define MX51_ECSPI_CTRL_CS(cs)         ((cs) << 18)
#define MX51_ECSPI_CTRL_BL_OFFSET      20

#define MX51_ECSPI_CONFIG              0x0c
#define MX51_ECSPI_CONFIG_SCLKPHA(cs)  (1 << ((cs) + 0))
#define MX51_ECSPI_CONFIG_SCLKPOL(cs)  (1 << ((cs) + 4))
#define MX51_ECSPI_CONFIG_SBBCTRL(cs)  (1 << ((cs) + 8))
#define MX51_ECSPI_CONFIG_SSBPOL(cs)   (1 << ((cs) + 12))
#define MX51_ECSPI_CONFIG_SCLKCTL(cs)  (1 << ((cs) + 20))

#define MX51_ECSPI_INT                 0x10
#define MX51_ECSPI_INT_TEEN            (1 << 0)
#define MX51_ECSPI_INT_RREN            (1 << 3)

#define MX51_ECSPI_STAT                0x18
#define MX51_ECSPI_STAT_RR             (1 << 3)

/**
 * @brief 计算 i.MX51 eCSPI 的前分频与后分频字段
 *
 * @details 后分频按 2^post 计算：先由 fls 差值得出满足
 *          fin <= fspi << post 的最小 post，并限制不小于 4；post - 4 超过
 *          0xf 时打印错误并返回 0xff。前分频为
 *          pre = ceil(fin / (fspi << post)) - 1。返回值按寄存器布局把 pre
 *          放在 PREDIV_OFFSET、post 放在 POSTDIV_OFFSET。
 *
 * @param[in] fin 输入时钟频率
 * @param[in] fspi 目标 SPI 时钟频率
 *
 * @return 可直接或入 CTRL 寄存器的分频字段；无法配置时返回 0xff，目标
 *         频率高于输入时钟时返回 0
 */
static uint32_t mx51_ecspi_clockdiv(uint32_t fin, uint32_t fspi)
{
    /*
     * there are two 4-bit dividers, the pre-divider divides by
     * $pre, the post-divider by 2^$post
     */
    uint32_t pre, post;

    if (unlikely(fspi > fin)) {
        return 0;
    }

    post = fls(fin) - fls(fspi);

    if (fin > fspi << post) {
        post++;
    }

    /* now we have: (fin <= fspi << post) with post being minimal */

    post = max(4U, post) - 4;

    if (unlikely(post > 0xf)) {
        pr_err("%s: cannot set clock freq: %u (base freq: %u)\n", __func__, fspi, fin);
        return 0xff;
    }

    pre = DIV_ROUND_UP(fin, fspi << post) - 1;

    pr_debug("%s: fin: %u, fspi: %u, post: %u, pre: %u\n", __func__, fin, fspi, post, pre);
    return (pre << MX51_ECSPI_CTRL_PREDIV_OFFSET) | (post << MX51_ECSPI_CTRL_POSTDIV_OFFSET);
}

/**
 * @brief 设置 i.MX51 eCSPI 的中断使能
 *
 * @details 按 enable 中的 MXC_INT_TE / MXC_INT_RR 位分别置 INT 寄存器的
 *          TEEN / RREN，未置位的对应中断被关闭。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] enable 中断使能掩码
 */

static void __maybe_unused mx51_ecspi_intctrl(struct spi_imx_data *spi_imx, int enable)
{
    unsigned val = 0;

    if (enable & MXC_INT_TE) {
        val |= MX51_ECSPI_INT_TEEN;
    }

    if (enable & MXC_INT_RR) {
        val |= MX51_ECSPI_INT_RREN;
    }

    writel(val, spi_imx->base + MX51_ECSPI_INT);
}

/**
 * @brief 触发 i.MX51 eCSPI 开始一次传输
 *
 * @details 读 CTRL 寄存器后置 XCH 位写回，硬件随即开始移位收发。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx51_ecspi_trigger(struct spi_imx_data *spi_imx)
{
    uint32_t reg;

    reg = readl(spi_imx->base + MX51_ECSPI_CTRL);
    reg |= MX51_ECSPI_CTRL_XCH;
    writel(reg, spi_imx->base + MX51_ECSPI_CTRL);
}

/**
 * @brief 按配置设置 i.MX51 eCSPI 的控制与配置寄存器
 *
 * @details CTRL 中置使能位、把所有通道都设为主机模式（规避切换通道时的
 *          硬件竞争）、写入时钟分频、片选号以及 (bpw - 1) 位长的突发长度；
 *          CONFIG 中为该通道置 SBBCTRL，并按 mode 设置 CPHA、CPOL（同时置
 *          SCLKCTL）与 CS_HIGH 对应的 SSBPOL。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] config 传输配置（频率、位宽、模式、片选）
 *
 * @return 恒为 0
 */

static int __maybe_unused mx51_ecspi_config(struct spi_imx_data *spi_imx, struct spi_imx_config *config)
{
    uint32_t ctrl = MX51_ECSPI_CTRL_ENABLE, cfg = 0;

    /*
     * The hardware seems to have a race condition when changing modes. The
     * current assumption is that the selection of the channel arrives
     * earlier in the hardware than the mode bits when they are written at
     * the same time.
     * So set master mode for all channels as we do not support slave mode.
     */
    ctrl |= MX51_ECSPI_CTRL_MODE_MASK;

    /* set clock speed */
    ctrl |= mx51_ecspi_clockdiv(spi_imx->spi_clock, config->speed_hz);

    /* set chip select to use */
    ctrl |= MX51_ECSPI_CTRL_CS(config->cs);

    ctrl |= (config->bpw - 1) << MX51_ECSPI_CTRL_BL_OFFSET;

    cfg |= MX51_ECSPI_CONFIG_SBBCTRL(config->cs);

    if (config->mode & SPI_CPHA) {
        cfg |= MX51_ECSPI_CONFIG_SCLKPHA(config->cs);
    }

    if (config->mode & SPI_CPOL) {
        cfg |= MX51_ECSPI_CONFIG_SCLKPOL(config->cs);
        cfg |= MX51_ECSPI_CONFIG_SCLKCTL(config->cs);
    }

    if (config->mode & SPI_CS_HIGH) {
        cfg |= MX51_ECSPI_CONFIG_SSBPOL(config->cs);
    }

    writel(ctrl, spi_imx->base + MX51_ECSPI_CTRL);
    writel(cfg, spi_imx->base + MX51_ECSPI_CONFIG);

    return 0;
}

/**
 * @brief 查询 i.MX51 eCSPI 是否有接收数据
 *
 * @param[in] spi_imx SPI 控制器私有数据
 *
 * @return STAT 的 RR 位，非 0 表示可读
 */

static int __maybe_unused mx51_ecspi_rx_available(struct spi_imx_data *spi_imx)
{
    return readl(spi_imx->base + MX51_ECSPI_STAT) & MX51_ECSPI_STAT_RR;
}

/**
 * @brief 复位 i.MX51 eCSPI：排空接收 FIFO
 *
 * @details 只要 STAT 指示还有数据就持续读 RXDATA 丢弃，直至 FIFO 为空。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx51_ecspi_reset(struct spi_imx_data *spi_imx)
{
    /* drain receive buffer */
    while (mx51_ecspi_rx_available(spi_imx)) {
        readl(spi_imx->base + MXC_CSPIRXDATA);
    }
}

#define MX31_INTREG_TEEN       (1 << 0)
#define MX31_INTREG_RREN       (1 << 3)

#define MX31_CSPICTRL_ENABLE   (1 << 0)
#define MX31_CSPICTRL_MASTER   (1 << 1)
#define MX31_CSPICTRL_XCH      (1 << 2)
#define MX31_CSPICTRL_POL      (1 << 4)
#define MX31_CSPICTRL_PHA      (1 << 5)
#define MX31_CSPICTRL_SSCTL    (1 << 6)
#define MX31_CSPICTRL_SSPOL    (1 << 7)
#define MX31_CSPICTRL_BC_SHIFT 8
#define MX35_CSPICTRL_BL_SHIFT 20
#define MX31_CSPICTRL_CS_SHIFT 24
#define MX35_CSPICTRL_CS_SHIFT 12
#define MX31_CSPICTRL_DR_SHIFT 16

#define MX31_CSPISTATUS        0x14
#define MX31_STATUS_RR         (1 << 3)

/**
 * @brief 设置 i.MX31/35 CSPI 的中断使能
 *
 * @details 按 enable 中的 TE / RR 位组合出 INT 寄存器值并整体写入，
 *          未使能的中断随之关闭。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] enable 中断使能掩码
 */
static void __maybe_unused mx31_intctrl(struct spi_imx_data *spi_imx, int enable)
{
    uint32_t val = 0;

    if (enable & MXC_INT_TE) {
        val |= MX31_INTREG_TEEN;
    }

    if (enable & MXC_INT_RR) {
        val |= MX31_INTREG_RREN;
    }

    writel(val, spi_imx->base + MXC_CSPIINT);
}

/**
 * @brief 触发 i.MX31/35 CSPI 开始一次传输
 *
 * @details 读 CSPICTRL 后置 XCH 位写回。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx31_trigger(struct spi_imx_data *spi_imx)
{
    uint32_t reg;

    reg = readl(spi_imx->base + MXC_CSPICTRL);
    reg |= MX31_CSPICTRL_XCH;
    writel(reg, spi_imx->base + MXC_CSPICTRL);
}

/**
 * @brief 按配置设置 i.MX31/35 CSPI 控制寄存器
 *
 * @details 置使能与主机位，写入由 spi_imx_clockdiv_2 得到的分频；i.MX35
 *          使用 BL 位段（20 位处）并额外置 SSCTL，其他变体使用 BC 位段；
 *          再按 mode 设置 PHA、POL、SSPOL；若该通道映射为负的 GPIO 编号，
 *          则把 (cs + 32) 编码进片选位段。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] config 传输配置
 *
 * @return 恒为 0
 */

static int __maybe_unused mx31_config(struct spi_imx_data *spi_imx, struct spi_imx_config *config)
{
    uint32_t reg = MX31_CSPICTRL_ENABLE | MX31_CSPICTRL_MASTER;
    int      cs  = spi_imx->chipselect[config->cs];

    reg |= spi_imx_clockdiv_2(spi_imx->spi_clock, config->speed_hz) << MX31_CSPICTRL_DR_SHIFT;

    if (is_imx35_cspi(spi_imx)) {
        reg |= (config->bpw - 1) << MX35_CSPICTRL_BL_SHIFT;
        reg |= MX31_CSPICTRL_SSCTL;
    } else {
        reg |= (config->bpw - 1) << MX31_CSPICTRL_BC_SHIFT;
    }

    if (config->mode & SPI_CPHA) {
        reg |= MX31_CSPICTRL_PHA;
    }

    if (config->mode & SPI_CPOL) {
        reg |= MX31_CSPICTRL_POL;
    }

    if (config->mode & SPI_CS_HIGH) {
        reg |= MX31_CSPICTRL_SSPOL;
    }

    if (cs < 0) {
        reg |= (cs + 32) << (is_imx35_cspi(spi_imx) ? MX35_CSPICTRL_CS_SHIFT : MX31_CSPICTRL_CS_SHIFT);
    }

    writel(reg, spi_imx->base + MXC_CSPICTRL);

    return 0;
}

/**
 * @brief 查询 i.MX31/35 CSPI 是否有接收数据
 *
 * @param[in] spi_imx SPI 控制器私有数据
 *
 * @return CSPISTATUS 的 RR 位，非 0 表示可读
 */

static int __maybe_unused mx31_rx_available(struct spi_imx_data *spi_imx)
{
    return readl(spi_imx->base + MX31_CSPISTATUS) & MX31_STATUS_RR;
}

/**
 * @brief 复位 i.MX31/35 CSPI：排空接收 FIFO
 *
 * @details 只要 CSPISTATUS 的 RR 位仍置位就持续读 RXDATA 丢弃。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx31_reset(struct spi_imx_data *spi_imx)
{
    /* drain receive buffer */
    while (readl(spi_imx->base + MX31_CSPISTATUS) & MX31_STATUS_RR) {
        readl(spi_imx->base + MXC_CSPIRXDATA);
    }
}

#define MX21_INTREG_RR         (1 << 4)
#define MX21_INTREG_TEEN       (1 << 9)
#define MX21_INTREG_RREN       (1 << 13)

#define MX21_CSPICTRL_POL      (1 << 5)
#define MX21_CSPICTRL_PHA      (1 << 6)
#define MX21_CSPICTRL_SSPOL    (1 << 8)
#define MX21_CSPICTRL_XCH      (1 << 9)
#define MX21_CSPICTRL_ENABLE   (1 << 10)
#define MX21_CSPICTRL_MASTER   (1 << 11)
#define MX21_CSPICTRL_DR_SHIFT 14
#define MX21_CSPICTRL_CS_SHIFT 19

/**
 * @brief 设置 i.MX21/27 CSPI 的中断使能
 *
 * @details 按 enable 中的 TE / RR 位组合出 INT 寄存器值并整体写入。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] enable 中断使能掩码
 */

static void __maybe_unused mx21_intctrl(struct spi_imx_data *spi_imx, int enable)
{
    uint32_t val = 0;

    if (enable & MXC_INT_TE) {
        val |= MX21_INTREG_TEEN;
    }

    if (enable & MXC_INT_RR) {
        val |= MX21_INTREG_RREN;
    }

    writel(val, spi_imx->base + MXC_CSPIINT);
}

/**
 * @brief 触发 i.MX21/27 CSPI 开始一次传输
 *
 * @details 读 CSPICTRL 后置 XCH 位写回。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx21_trigger(struct spi_imx_data *spi_imx)
{
    uint32_t reg;

    reg = readl(spi_imx->base + MXC_CSPICTRL);
    reg |= MX21_CSPICTRL_XCH;
    writel(reg, spi_imx->base + MXC_CSPICTRL);
}

/**
 * @brief 按配置设置 i.MX21/27 CSPI 控制寄存器
 *
 * @details 置使能与主机位；分频由 spi_imx_clockdiv_1 查表得到，i.MX27 的
 *          搜索上界为 16、其余为 18，结果左移到 DR 位段；写入 bpw - 1，
 *          再按 mode 设置 PHA、POL、SSPOL；若该通道映射为负的 GPIO 编号，
 *          把 (cs + 32) 编码进片选位段。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] config 传输配置
 *
 * @return 恒为 0
 */

static int __maybe_unused mx21_config(struct spi_imx_data *spi_imx, struct spi_imx_config *config)
{
    uint32_t reg = MX21_CSPICTRL_ENABLE | MX21_CSPICTRL_MASTER;
    int      cs  = spi_imx->chipselect[config->cs];
    uint32_t max = is_imx27_cspi(spi_imx) ? 16 : 18;

    reg |= spi_imx_clockdiv_1(spi_imx->spi_clock, config->speed_hz, max) << MX21_CSPICTRL_DR_SHIFT;
    reg |= config->bpw - 1;

    if (config->mode & SPI_CPHA) {
        reg |= MX21_CSPICTRL_PHA;
    }

    if (config->mode & SPI_CPOL) {
        reg |= MX21_CSPICTRL_POL;
    }

    if (config->mode & SPI_CS_HIGH) {
        reg |= MX21_CSPICTRL_SSPOL;
    }

    if (cs < 0) {
        reg |= (cs + 32) << MX21_CSPICTRL_CS_SHIFT;
    }

    writel(reg, spi_imx->base + MXC_CSPICTRL);

    return 0;
}

/**
 * @brief 查询 i.MX21/27 CSPI 是否有接收数据
 *
 * @param[in] spi_imx SPI 控制器私有数据
 *
 * @return INT 寄存器的 RR 位，非 0 表示可读
 */

static int __maybe_unused mx21_rx_available(struct spi_imx_data *spi_imx)
{
    return readl(spi_imx->base + MXC_CSPIINT) & MX21_INTREG_RR;
}

/**
 * @brief 复位 i.MX21/27 CSPI
 *
 * @details 向 RESET 寄存器写 1，由硬件清空内部 FIFO 状态。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx21_reset(struct spi_imx_data *spi_imx)
{
    writel(1, spi_imx->base + MXC_RESET);
}

#define MX1_INTREG_RR         (1 << 3)
#define MX1_INTREG_TEEN       (1 << 8)
#define MX1_INTREG_RREN       (1 << 11)

#define MX1_CSPICTRL_POL      (1 << 4)
#define MX1_CSPICTRL_PHA      (1 << 5)
#define MX1_CSPICTRL_XCH      (1 << 8)
#define MX1_CSPICTRL_ENABLE   (1 << 9)
#define MX1_CSPICTRL_MASTER   (1 << 10)
#define MX1_CSPICTRL_DR_SHIFT 13

/**
 * @brief 设置 i.MX1 CSPI 的中断使能
 *
 * @details 按 enable 中的 TE / RR 位组合出 INT 寄存器值并整体写入。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] enable 中断使能掩码
 */

static void __maybe_unused mx1_intctrl(struct spi_imx_data *spi_imx, int enable)
{
    uint32_t val = 0;

    if (enable & MXC_INT_TE) {
        val |= MX1_INTREG_TEEN;
    }

    if (enable & MXC_INT_RR) {
        val |= MX1_INTREG_RREN;
    }

    writel(val, spi_imx->base + MXC_CSPIINT);
}

/**
 * @brief 触发 i.MX1 CSPI 开始一次传输
 *
 * @details 读 CSPICTRL 后置 XCH 位写回。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx1_trigger(struct spi_imx_data *spi_imx)
{
    uint32_t reg;

    reg = readl(spi_imx->base + MXC_CSPICTRL);
    reg |= MX1_CSPICTRL_XCH;
    writel(reg, spi_imx->base + MXC_CSPICTRL);
}

/**
 * @brief 按配置设置 i.MX1 CSPI 控制寄存器
 *
 * @details 置使能与主机位，写入 spi_imx_clockdiv_2 得到的分频与 bpw - 1，
 *          并按 mode 设置 PHA、POL。i.MX1 不支持 CS_HIGH，也不编码片选。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 * @param[in] config 传输配置
 *
 * @return 恒为 0
 */

static int __maybe_unused mx1_config(struct spi_imx_data *spi_imx, struct spi_imx_config *config)
{
    uint32_t reg = MX1_CSPICTRL_ENABLE | MX1_CSPICTRL_MASTER;

    reg |= spi_imx_clockdiv_2(spi_imx->spi_clock, config->speed_hz) << MX1_CSPICTRL_DR_SHIFT;
    reg |= config->bpw - 1;

    if (config->mode & SPI_CPHA) {
        reg |= MX1_CSPICTRL_PHA;
    }

    if (config->mode & SPI_CPOL) {
        reg |= MX1_CSPICTRL_POL;
    }

    writel(reg, spi_imx->base + MXC_CSPICTRL);

    return 0;
}

/**
 * @brief 查询 i.MX1 CSPI 是否有接收数据
 *
 * @param[in] spi_imx SPI 控制器私有数据
 *
 * @return INT 寄存器的 RR 位，非 0 表示可读
 */

static int __maybe_unused mx1_rx_available(struct spi_imx_data *spi_imx)
{
    return readl(spi_imx->base + MXC_CSPIINT) & MX1_INTREG_RR;
}

/**
 * @brief 复位 i.MX1 CSPI
 *
 * @details 向 RESET 寄存器写 1，由硬件清空内部 FIFO 状态。
 *
 * @param[in] spi_imx SPI 控制器私有数据
 */

static void __maybe_unused mx1_reset(struct spi_imx_data *spi_imx)
{
    writel(1, spi_imx->base + MXC_RESET);
}

static const struct spi_imx_devtype_data imx1_cspi_devtype_data = {
    .intctrl      = mx1_intctrl,
    .config       = mx1_config,
    .trigger      = mx1_trigger,
    .rx_available = mx1_rx_available,
    .reset        = mx1_reset,
    .devtype      = IMX1_CSPI,
};

static const struct spi_imx_devtype_data imx21_cspi_devtype_data = {
    .intctrl      = mx21_intctrl,
    .config       = mx21_config,
    .trigger      = mx21_trigger,
    .rx_available = mx21_rx_available,
    .reset        = mx21_reset,
    .devtype      = IMX21_CSPI,
};

static const struct spi_imx_devtype_data imx27_cspi_devtype_data = {
    /* i.mx27 cspi shares the functions with i.mx21 one */
    .intctrl = mx21_intctrl,           .config = mx21_config, .trigger = mx21_trigger,
    .rx_available = mx21_rx_available, .reset = mx21_reset,   .devtype = IMX27_CSPI,
};

static const struct spi_imx_devtype_data imx31_cspi_devtype_data = {
    .intctrl      = mx31_intctrl,
    .config       = mx31_config,
    .trigger      = mx31_trigger,
    .rx_available = mx31_rx_available,
    .reset        = mx31_reset,
    .devtype      = IMX31_CSPI,
};

static const struct spi_imx_devtype_data imx35_cspi_devtype_data = {
    /* i.mx35 and later cspi shares the functions with i.mx31 one */
    .intctrl = mx31_intctrl,           .config = mx31_config, .trigger = mx31_trigger,
    .rx_available = mx31_rx_available, .reset = mx31_reset,   .devtype = IMX35_CSPI,
};

static const struct spi_imx_devtype_data imx51_ecspi_devtype_data = {
    .intctrl      = mx51_ecspi_intctrl,
    .config       = mx51_ecspi_config,
    .trigger      = mx51_ecspi_trigger,
    .rx_available = mx51_ecspi_rx_available,
    .reset        = mx51_ecspi_reset,
    .devtype      = IMX51_ECSPI,
};

static struct vmm_device_tree_nodeid spi_imx_devtype[] = {
    {
     .compatible = "fsl,imx1-cspi",
     .data       = &imx1_cspi_devtype_data,
     },
    {
     .compatible = "fsl,imx21-cspi",
     .data       = &imx21_cspi_devtype_data,
     },
    {
     .compatible = "fsl,imx27-cspi",
     .data       = &imx27_cspi_devtype_data,
     },
    {
     .compatible = "fsl,imx31-cspi",
     .data       = &imx31_cspi_devtype_data,
     },
    {
     .compatible = "fsl,imx35-cspi",
     .data       = &imx35_cspi_devtype_data,
     },
    {
     .compatible = "fsl,imx51-ecspi",
     .data       = &imx51_ecspi_devtype_data,
     },
    {
     /* sentinel */
    }
};

/**
 * @brief 通过 GPIO 控制 SPI 片选
 *
 * @details 仅当该通道配置了有效 GPIO 时才操作：根据 is_active 与
 *          SPI_CS_HIGH 决定有效电平，用异或运算得到最终电平后 gpio_set_value。
 *          未配置 GPIO 的通道依赖控制器硬件自动片选。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] is_active BITBANG_CS_ACTIVE 表示选中，BITBANG_CS_INACTIVE 表示释放
 */

static void spi_imx_chipselect(struct spi_device *spi, int is_active)
{
    struct spi_imx_data *spi_imx          = spi_master_get_devdata(spi->master);
    int                  gpio             = spi_imx->chipselect[spi->chip_select];
    int                  active           = is_active != BITBANG_CS_INACTIVE;
    int                  dev_is_lowactive = !(spi->mode & SPI_CS_HIGH);

    if (!gpio_is_valid(gpio)) {
        return;
    }

    gpio_set_value(gpio, dev_is_lowactive ^ active);
}

/**
 * @brief 填充发送 FIFO 并触发传输
 *
 * @details 只要 FIFO 未满且仍有待发送字节（count 非 0），就调用 tx 回调
 *          写入一个字并递增 txfifo；填完后调用 trigger 启动硬件移位。
 *
 * @param[in,out] spi_imx SPI 控制器私有数据，count/txfifo 被更新
 */

static void spi_imx_push(struct spi_imx_data *spi_imx)
{
    while (spi_imx->txfifo < spi_imx_get_fifosize(spi_imx)) {
        if (!spi_imx->count) {
            break;
        }

        spi_imx->tx(spi_imx);
        spi_imx->txfifo++;
    }

    spi_imx->devtype_data->trigger(spi_imx);
}

/**
 * @brief i.MX SPI 中断处理程序
 *
 * @details 实现要点：
 *          1. 只要接收数据可读就调用 rx 回调并在 txfifo 中递减计数；
 *          2. 若仍有待发送字节，调用 spi_imx_push 继续填充并返回；
 *          3. 若没有待发送字节但 txfifo 非 0，说明还在等接收数据，仅使能
 *             接收中断后返回；
 *          4. 否则关闭全部中断并 complete(xfer_done) 结束本次传输。
 *
 * @param[in] irq 中断号（本实现未使用）
 * @param[in] dev_id 指向 struct spi_imx_data
 *
 * @return 恒为 IRQ_HANDLED
 */

static irqreturn_t spi_imx_isr(int irq, void *dev_id)
{
    struct spi_imx_data *spi_imx = dev_id;

    while (spi_imx->devtype_data->rx_available(spi_imx)) {
        spi_imx->rx(spi_imx);
        spi_imx->txfifo--;
    }

    if (spi_imx->count) {
        spi_imx_push(spi_imx);
        return IRQ_HANDLED;
    }

    if (spi_imx->txfifo) {
        /* No data left to push, but still waiting for rx data,
         * enable receive data available interrupt.
         */
        spi_imx->devtype_data->intctrl(spi_imx, MXC_INT_RR);
        return IRQ_HANDLED;
    }

    spi_imx->devtype_data->intctrl(spi_imx, 0);
    complete(&spi_imx->xfer_done);

    return IRQ_HANDLED;
}

/**
 * @brief 为一次传输选择收发例程并配置控制器
 *
 * @details 位宽取 t->bits_per_word（t 为空时取 spi->bits_per_word，仍为 0
 *          时再回退到 spi->bits_per_word），频率取 t->speed_hz（为 0 时回退
 *          到 spi->max_speed_hz）；按位宽不大于 8/16 或更大选择 u8/u16/u32
 *          的收发回调，最后调用 devtype 的 config 写寄存器。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] t 传输描述，可为 NULL
 *
 * @return 恒为 0
 *
 * @note 此处的函数指针名（spi_imx_buf_rx_u8 等）与上方
 *       MXC_SPI_BUF_RX/MXC_SPI_BUF_TX 宏生成的
 *       spi_imx_buf_rx_uint8_t 等名称不一致，当前代码无法通过编译。
 */

static int spi_imx_setupxfer(struct spi_device *spi, struct spi_transfer *t)
{
    struct spi_imx_data  *spi_imx = spi_master_get_devdata(spi->master);
    struct spi_imx_config config;

    config.bpw      = t ? t->bits_per_word : spi->bits_per_word;
    config.speed_hz = t ? t->speed_hz : spi->max_speed_hz;
    config.mode     = spi->mode;
    config.cs       = spi->chip_select;

    if (!config.speed_hz) {
        config.speed_hz = spi->max_speed_hz;
    }

    if (!config.bpw) {
        config.bpw = spi->bits_per_word;
    }

    /* Initialize the functions for transfer */
    if (config.bpw <= 8) {
        spi_imx->rx = spi_imx_buf_rx_u8;
        spi_imx->tx = spi_imx_buf_tx_u8;
    } else if (config.bpw <= 16) {
        spi_imx->rx = spi_imx_buf_rx_u16;
        spi_imx->tx = spi_imx_buf_tx_u16;
    } else {
        spi_imx->rx = spi_imx_buf_rx_u32;
        spi_imx->tx = spi_imx_buf_tx_u32;
    }

    spi_imx->devtype_data->config(spi_imx, &config);

    return 0;
}

/**
 * @brief 执行一次 spi_transfer（bitbang 的 txrx_bufs 回调）
 *
 * @details 记录收发缓冲区与长度、清零 txfifo、重新初始化 xfer_done，
 *          先 push 一轮，再使能发送 FIFO 空中断，然后带 100 个时间单位的
 *          超时等待完成量；若等待超时，则重新使能发送中断并改为无限期
 *          等待，直到中断处理程序 complete 为止。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] transfer 传输描述
 *
 * @return 恒为 transfer->len（即使超时也不报告错误）
 */

static int spi_imx_transfer(struct spi_device *spi, struct spi_transfer *transfer)
{
    struct spi_imx_data *spi_imx = spi_master_get_devdata(spi->master);
    uint64_t             timeout = 100;

    spi_imx->tx_buf              = transfer->tx_buf;
    spi_imx->rx_buf              = transfer->rx_buf;
    spi_imx->count               = transfer->len;
    spi_imx->txfifo              = 0;

    init_completion(&spi_imx->xfer_done);

    spi_imx_push(spi_imx);

    spi_imx->devtype_data->intctrl(spi_imx, MXC_INT_TE);

    vmm_completion_wait_timeout(&spi_imx->xfer_done, &timeout);

    if (!timeout) {
        spi_imx->devtype_data->intctrl(spi_imx, MXC_INT_TE);
        vmm_completion_wait(&spi_imx->xfer_done);
    }

    return transfer->len;
}

/**
 * @brief 设备级 setup：初始化片选 GPIO 并取消选中
 *
 * @details 若该通道对应有效 GPIO，则按 SPI_CS_HIGH 决定初始电平并配置为
 *          输出；随后调用 spi_imx_chipselect 取消片选。
 *
 * @param[in] spi 目标 SPI 设备
 *
 * @return 恒为 0
 */

static int spi_imx_setup(struct spi_device *spi)
{
    struct spi_imx_data *spi_imx = spi_master_get_devdata(spi->master);
    int                  gpio    = spi_imx->chipselect[spi->chip_select];

    dev_dbg(&spi->dev, "%s: mode %d, %u bpw, %d hz\n", __func__, spi->mode, spi->bits_per_word, spi->max_speed_hz);

    if (gpio_is_valid(gpio)) {
        gpio_direction_output(gpio, spi->mode & SPI_CS_HIGH ? 0 : 1);
    }

    spi_imx_chipselect(spi, BITBANG_CS_INACTIVE);

    return 0;
}

/**
 * @brief 释放 spi_device 时调用的清理钩子（空实现）
 *
 * @param[in] spi SPI 设备，未使用
 */
static void spi_imx_cleanup(struct spi_device *spi) {}

/**
 * @brief 消息开始处理前使能控制器时钟
 *
 * @details 先使能 per 时钟，再使能 ipg 时钟；ipg 失败时回退关闭 per。
 *
 * @param[in] master SPI 控制器
 * @param[in] msg 待处理消息（本实现未使用）
 *
 * @return 0 表示成功，否则为时钟使能的错误码
 */

static int spi_imx_prepare_message(struct spi_master *master, struct spi_message *msg)
{
    struct spi_imx_data *spi_imx = spi_master_get_devdata(master);
    int                  ret;

    ret = clock_enable(spi_imx->clock_per);

    if (ret) {
        return ret;
    }

    ret = clock_enable(spi_imx->clock_ipg);

    if (ret) {
        clock_disable(spi_imx->clock_per);
        return ret;
    }

    return 0;
}

/**
 * @brief 消息处理完毕后关闭控制器时钟
 *
 * @details 依次关闭 ipg 与 per 时钟。
 *
 * @param[in] master SPI 控制器
 * @param[in] msg 已处理的消息（本实现未使用）
 *
 * @return 恒为 0
 */

static int spi_imx_unprepare_message(struct spi_master *master, struct spi_message *msg)
{
    struct spi_imx_data *spi_imx = spi_master_get_devdata(master);

    clock_disable(spi_imx->clock_ipg);
    clock_disable(spi_imx->clock_per);
    return 0;
}

/**
 * @brief i.MX SPI 控制器 probe
 *
 * @details 实现要点：
 *          1. 匹配设备树 nodeid 并检查设备可用性，读取
 *             "fsl,spi-num-chipselects"；
 *          2. 分配 spi_master，并在其私有数据尾部预留 chipselect 数组；
 *          3. 逐通道解析 "cs-gpios" 并申请 GPIO；
 *          4. 安装 bitbang 与 master 的回调（chipselect/setup_transfer/
 *             txrx_bufs、setup/cleanup/prepare_message/unprepare_message 等）；
 *          5. 申请寄存器映射、由别名取得总线号、解析并注册中断；
 *          6. 获取 ipg/per 时钟并使能，记录 per 频率，复位控制器并关闭中断，
 *             最后 spi_bitbang_start 启动队列。
 *          失败路径依次释放 GPIO 并 spi_master_put。
 *
 * @param[in] dev 设备模型中的 i.MX SPI 设备
 *
 * @return 成功返回 0，否则为负错误码
 *
 * @note 寄存器映射失败时错误码取自 PTR_ERR(spi_imx->base)，而此刻 base
 *       仍为 NULL，因此该失败路径会返回 0 被误认为成功。
 */

static int spi_imx_probe(vmm_device_t *dev)
{
    virtual_addr_t                       vaddr = 0;
    struct spi_master                   *master;
    struct spi_imx_data                 *spi_imx;
    int                                  i;
    int                                  ret = VMM_OK;
    uint32_t                             num_cs;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        dev_info(dev, "nodeid not found\n");
        return VMM_ERR_NODEV;
    }

    if (!vmm_device_tree_is_available(dev->of_node)) {
        dev_info(dev, "device is disabled\n");
        return ret;
    }

    ret = vmm_device_tree_read_u32(dev->of_node, "fsl,spi-num-chipselects", &num_cs);

    if (ret < 0) {
        return ret;
    }

    master = spi_alloc_master(dev, sizeof(struct spi_imx_data) + sizeof(int) * num_cs);

    if (!master) {
        dev_err(dev, "cannot allocate master\n");
        return -ENOMEM;
    }

    vmm_device_driver_set_data(dev, master);

    master->bits_per_word_mask = SPI_BPW_RANGE_MASK(1, 32);
    master->num_chipselect     = num_cs;

    spi_imx                    = spi_master_get_devdata(master);
    spi_imx->bitbang.master    = master;

    for (i = 0; i < master->num_chipselect; i++) {
        int cs_gpio            = of_get_named_gpio(dev->of_node, "cs-gpios", i);

        spi_imx->chipselect[i] = cs_gpio;

        if (!gpio_is_valid(cs_gpio)) {
            continue;
        }

        ret = gpio_request(spi_imx->chipselect[i], DRIVER_NAME);

        if (ret) {
            dev_err(dev, "can't get cs gpios\n");
            goto out_gpio_free;
        }
    }

    spi_imx->bitbang.chipselect                = spi_imx_chipselect;
    spi_imx->bitbang.setup_transfer            = spi_imx_setupxfer;
    spi_imx->bitbang.txrx_bufs                 = spi_imx_transfer;
    spi_imx->bitbang.master->setup             = spi_imx_setup;
    spi_imx->bitbang.master->cleanup           = spi_imx_cleanup;
    spi_imx->bitbang.master->prepare_message   = spi_imx_prepare_message;
    spi_imx->bitbang.master->unprepare_message = spi_imx_unprepare_message;
    spi_imx->bitbang.master->mode_bits         = SPI_CPOL | SPI_CPHA | SPI_CS_HIGH;

    init_completion(&spi_imx->xfer_done);

    spi_imx->devtype_data = devid->data;

    ret                   = vmm_device_tree_request_regmap(dev->of_node, &vaddr, 0, "i.MX SPI");

    if (VMM_OK != ret) {
        ret = PTR_ERR(spi_imx->base);
        goto out_gpio_free;
    }

    spi_imx->base   = (void __iomem *)vaddr;
    master->bus_num = vmm_device_tree_alias_get_id(dev->of_node, "spi");

    if (0 > master->bus_num) {
        ret = master->bus_num;
        goto out_gpio_free;
    }

    spi_imx->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!spi_imx->irq) {
        ret = VMM_ERR_NODEV;
        goto out_gpio_free;
    }

    ret = request_irq(spi_imx->irq, spi_imx_isr, 0, DRIVER_NAME, spi_imx);

    if (VMM_OK != ret) {
        dev_err(dev, "can't get irq%d: %d\n", spi_imx->irq, ret);
        goto out_gpio_free;
    }

    spi_imx->clock_ipg = clock_get(dev, "ipg");

    if (IS_ERR(spi_imx->clock_ipg)) {
        ret = PTR_ERR(spi_imx->clock_ipg);
        goto out_gpio_free;
    }

    spi_imx->clock_per = clock_get(dev, "per");

    if (IS_ERR(spi_imx->clock_per)) {
        ret = PTR_ERR(spi_imx->clock_per);
        goto out_gpio_free;
    }

    ret = clock_prepare_enable(spi_imx->clock_per);

    if (ret) {
        goto out_gpio_free;
    }

    ret = clock_prepare_enable(spi_imx->clock_ipg);

    if (ret) {
        goto out_put_per;
    }

    spi_imx->spi_clock = clock_get_rate(spi_imx->clock_per);

    spi_imx->devtype_data->reset(spi_imx);

    spi_imx->devtype_data->intctrl(spi_imx, 0);

    master->dev.of_node = dev->of_node;
    ret                 = spi_bitbang_start(&spi_imx->bitbang);

    if (ret) {
        dev_err(dev, "bitbang start failed with %d\n", ret);
        goto out_clock_put;
    }

    /* FIXME: This should not disable the clock, as they are still set as
       used by the UART */
#if 0
    clock_disable(spi_imx->clock_ipg);
    clock_disable(spi_imx->clock_per);
#endif

    return ret;

out_clock_put:
    /* FIXME: This should not disable the clock, as they are still set as
       used by the UART */
#if 0
    clock_disable_unprepare(spi_imx->clock_ipg);
#endif
out_put_per:
    /* FIXME: This should not disable the clock, as they are still set as
       used by the UART */
#if 0
    clock_disable_unprepare(spi_imx->clock_per);
#endif
out_gpio_free:

    while (i-- > 0) {
        gpio_free(spi_imx->chipselect[i]);
    }

    spi_master_put(master);

    dev_err(dev, "probing failed\n");

    return ret;
}

/**
 * @brief i.MX SPI 控制器 remove
 *
 * @details 停止 bitbang 队列、写 0 关闭 CSPICTRL、关闭 ipg 与 per 时钟，
 *          并释放 master 引用。
 *
 * @param[in] dev 设备模型中的 i.MX SPI 设备
 *
 * @return 恒为 0
 */

static int spi_imx_remove(vmm_device_t *dev)
{
    struct spi_master   *master  = vmm_device_driver_get_data(dev);
    struct spi_imx_data *spi_imx = spi_master_get_devdata(master);

    spi_bitbang_stop(&spi_imx->bitbang);

    writel(0, spi_imx->base + MXC_CSPICTRL);
    clock_disable_unprepare(spi_imx->clock_ipg);
    clock_disable_unprepare(spi_imx->clock_per);
    spi_master_put(master);

    return 0;
}

static vmm_driver_t spi_imx_driver = {
    .name        = DRIVER_NAME,
    .match_table = spi_imx_devtype,
    .probe       = spi_imx_probe,
    .remove      = spi_imx_remove,
};

/**
 * @brief 模块初始化：注册 i.MX SPI 控制器驱动
 *
 * @details 匹配表覆盖 fsl,imx1-cspi 至 fsl,imx51-ecspi 共六种 compatible。
 *
 * @return 注册结果，0 表示成功
 */

static int __init spi_imx_driver_init(void)
{
    return vmm_device_driver_register_driver(&spi_imx_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit spi_imx_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&spi_imx_driver);
}

VMM_DECLARE_MODULE("i.MX SPI driver", "Jimmy Durand Wesolowski", "GPL", (SPI_IPRIORITY + 1), spi_imx_driver_init, spi_imx_driver_exit);

#if 0
MODULE_DESCRIPTION("SPI Master Controller driver");
MODULE_AUTHOR("Sascha Hauer, Pengutronix");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:" DRIVER_NAME);
#endif
