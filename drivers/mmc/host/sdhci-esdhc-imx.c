/**
 * @file drivers/mmc/host/sdhci-esdhc-imx.c
 * @brief 中文简要说明
 */
/*
 * Freescale eSDHC i.MX controller driver for the platform bus.
 *
 * derived from the OF-version.
 * Adapted from the 3.13.6 Linux kernel for Xvisor.
 *
 * Copyright (c) 2010 Pengutronix e.K.
 *   Author: Wolfram Sang <w.sang@pengutronix.de>
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License.
 *
 * @file sdhci-esdhc-imx.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale eSDHC i.MX controller driver for the platform bus adapted
 * for Xvisor
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/slot-gpio.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_data/mmc-esdhc-imx.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include "sdhci-esdhc.h"
#include "sdhci-pltfm.h"

#define MODULE_DESC                    "i.MX eSDHC Driver"
#define MODULE_AUTHOR                  "Jimmy Durand Wesolowski"
#define MODULE_LICENSE                 "GPL"
#define MODULE_IPRIORITY               (SDHCI_IPRIORITY + 1)
#define MODULE_INIT                    sdhci_esdhc_imx_init
#define MODULE_EXIT                    sdhci_esdhc_imx_exit

#define ESDHC_CTRL_D3CD                0x08
/* VENDOR SPEC register */
#define ESDHC_VENDOR_SPEC              0xc0
#define ESDHC_VENDOR_SPEC_SDIO_QUIRK   (1 << 1)
#define ESDHC_VENDOR_SPEC_VSELECT      (1 << 1)
#define ESDHC_VENDOR_SPEC_FRC_SDCLK_ON (1 << 8)
#define ESDHC_WTMK_LVL                 0x44
#define ESDHC_MIX_CTRL                 0x48
#define ESDHC_MIX_CTRL_DMAEN           (1 << 0)
#define ESDHC_MIX_CTRL_BCEN            (1 << 1)
#define ESDHC_MIX_CTRL_AC12EN          (1 << 2)
#define ESDHC_MIX_CTRL_DDREN           (1 << 3)
#define ESDHC_MIX_CTRL_AC23EN          (1 << 7)
#define ESDHC_MIX_CTRL_EXE_TUNE        (1 << 22)
#define ESDHC_MIX_CTRL_SMPCLK_SEL      (1 << 23)
#define ESDHC_MIX_CTRL_FBCLK_SEL       (1 << 25)
/* Bits 3 and 6 are not SDHCI standard definitions */
#define ESDHC_MIX_CTRL_SDHCI_MASK      0xb7
/* Tuning bits */
#define ESDHC_MIX_CTRL_TUNING_MASK     0x03c00000

/* dll control register */
#define ESDHC_DLL_CTRL                 0x60
#define ESDHC_DLL_OVERRIDE_VAL_SHIFT   9
#define ESDHC_DLL_OVERRIDE_EN_SHIFT    8

/* tune control register */
#define ESDHC_TUNE_CTRL_STATUS         0x68
#define ESDHC_TUNE_CTRL_STEP           1
#define ESDHC_TUNE_CTRL_MIN            0
#define ESDHC_TUNE_CTRL_MAX            ((1 << 7) - 1)

#define ESDHC_TUNING_CTRL              0xcc
#define ESDHC_STD_TUNING_EN            (1 << 24)
/* NOTE: the minimum valid tuning start tap for mx6sl is 1 */
#define ESDHC_TUNING_START_TAP         0x1

#define ESDHC_TUNING_BLOCK_PATTERN_LEN 64

/* pinctrl state */
#define ESDHC_PINCTRL_STATE_100MHZ     "state_100mhz"
#define ESDHC_PINCTRL_STATE_200MHZ     "state_200mhz"

/*
 * Our interpretation of the SDHCI_HOST_CONTROL register
 */
#define ESDHC_CTRL_4BITBUS             (0x1 << 1)
#define ESDHC_CTRL_8BITBUS             (0x2 << 1)
#define ESDHC_CTRL_BUSWIDTH_MASK       (0x3 << 1)

/*
 * There is an INT DMA ERR mis-match between eSDHC and STD SDHC SPEC:
 * Bit25 is used in STD SPEC, and is reserved in fsl eSDHC design,
 * but bit28 is used as the INT DMA ERR in fsl eSDHC design.
 * Define this macro DMA error INT for fsl eSDHC
 */
#define ESDHC_INT_VENDOR_SPEC_DMA_ERR  (1 << 28)

/*
 * The CMDTYPE of the CMD register (offset 0xE) should be set to
 * "11" when the STOP CMD12 is issued on imx53 to abort one
 * open ended multi-blk IO. Otherwise the TC INT wouldn't
 * be generated.
 * In exact block transfer, the controller doesn't complete the
 * operations automatically as required at the end of the
 * transfer and remains on hold if the abort command is not sent.
 * As a result, the TC flag is not asserted and SW  received timeout
 * exeception. Bit1 of Vendor Spec registor is used to fix it.
 */
#define ESDHC_FLAG_MULTIBLK_NO_INT     BIT(1)
/*
 * The flag enables the workaround for ESDHC errata ENGcm07207 which
 * affects i.MX25 and i.MX35.
 */
#define ESDHC_FLAG_ENGCM07207          BIT(2)
/*
 * The flag tells that the ESDHC controller is an USDHC block that is
 * integrated on the i.MX6 series.
 */
#define ESDHC_FLAG_USDHC               BIT(3)
/* The IP supports manual tuning process */
#define ESDHC_FLAG_MAN_TUNING          BIT(4)
/* The IP supports standard tuning process */
#define ESDHC_FLAG_STD_TUNING          BIT(5)
/* The IP has SDHCI_CAPABILITIES_1 register */
#define ESDHC_FLAG_HAVE_CAP1           BIT(6)

struct esdhc_soc_data {
    uint32_t flags;
};

static struct esdhc_soc_data esdhc_imx25_data = {
    .flags = ESDHC_FLAG_ENGCM07207,
};

static struct esdhc_soc_data esdhc_imx35_data = {
    .flags = ESDHC_FLAG_ENGCM07207,
};

static struct esdhc_soc_data esdhc_imx51_data = {
    .flags = 0,
};

static struct esdhc_soc_data esdhc_imx53_data = {
    .flags = ESDHC_FLAG_MULTIBLK_NO_INT,
};

static struct esdhc_soc_data usdhc_imx6q_data = {
    .flags = ESDHC_FLAG_USDHC | ESDHC_FLAG_MAN_TUNING,
};

static struct esdhc_soc_data usdhc_imx6sl_data = {
    .flags = ESDHC_FLAG_USDHC | ESDHC_FLAG_STD_TUNING | ESDHC_FLAG_HAVE_CAP1,
};

struct pltfm_imx_data {
    uint32_t                     scratchpad;
    struct pinctrl              *pinctrl;
    struct pinctrl_state        *pins_default;
    struct pinctrl_state        *pins_100mhz;
    struct pinctrl_state        *pins_200mhz;
    const struct esdhc_soc_data *socdata;
    struct esdhc_platform_data   boarddata;
    struct clk                  *clock_ipg;
    struct clk                  *clock_ahb;
    struct clk                  *clock_per;

    enum {
        NO_CMD_PENDING,      /* no multiblock command pending*/
        MULTIBLK_IN_PROCESS, /* exact multiblock cmd in process */
        WAIT_FOR_INT,        /* sent CMD12, waiting for response INT */
    } multiblock_status;

    uint32_t uhs_mode;
    uint32_t is_ddr;
};

static const struct of_device_id imx_esdhc_device_tree_ids[] = {
    {
     .compatible = "fsl,imx25-esdhc",
     .data       = &esdhc_imx25_data,
     },
    {
     .compatible = "fsl,imx35-esdhc",
     .data       = &esdhc_imx35_data,
     },
    {
     .compatible = "fsl,imx51-esdhc",
     .data       = &esdhc_imx51_data,
     },
    {
     .compatible = "fsl,imx53-esdhc",
     .data       = &esdhc_imx53_data,
     },
    {
     .compatible = "fsl,imx6sl-usdhc",
     .data       = &usdhc_imx6sl_data,
     },
    {
     .compatible = "fsl,imx6q-usdhc",
     .data       = &usdhc_imx6q_data,
     },
    {/* sentinel */}
};
MODULE_DEVICE_TABLE(of, imx_esdhc_device_tree_ids);

/**
 * @brief 判断当前控制器是否为 i.MX25 的 eSDHC
 * @details 通过比较 socdata 指针与 esdhc_imx25_data 的地址来识别。
 * @param[in] data 平台私有数据
 * @return 非 0 表示是 i.MX25
 */
static inline int is_imx25_esdhc(struct pltfm_imx_data *data)
{
    return data->socdata == &esdhc_imx25_data;
}

/**
 * @brief 判断当前控制器是否为 i.MX53 的 eSDHC
 * @details 通过比较 socdata 指针与 esdhc_imx53_data 的地址来识别。
 * @param[in] data 平台私有数据
 * @return 非 0 表示是 i.MX53
 */
static inline int is_imx53_esdhc(struct pltfm_imx_data *data)
{
    return data->socdata == &esdhc_imx53_data;
}

/**
 * @brief 判断当前控制器是否为 i.MX6Q 的 uSDHC
 * @details 通过比较 socdata 指针与 usdhc_imx6q_data 的地址来识别。
 * @param[in] data 平台私有数据
 * @return 非 0 表示是 i.MX6Q
 */
static inline int is_imx6q_usdhc(struct pltfm_imx_data *data)
{
    return data->socdata == &usdhc_imx6q_data;
}

/**
 * @brief 判断控制器是否为 uSDHC 类型
 * @details 检查 SoC 数据中的 ESDHC_FLAG_USDHC 标志，uSDHC 具有与普通
 *          eSDHC 不同的寄存器布局与调优机制。
 * @param[in] data 平台私有数据
 * @return 非 0 表示是 uSDHC
 */
static inline int esdhc_is_usdhc(struct pltfm_imx_data *data)
{
    return !!(data->socdata->flags & ESDHC_FLAG_USDHC);
}

/**
 * @brief 在 32 位寄存器中按字节通道清除并置位
 * @details 以 reg 对齐到 4 字节得到基址、以 reg 的低 2 位乘以 8 得到移位，
 *          读改写该 32 位寄存器：先清除 mask 左移后的位，再置入 val
 *          左移后的值。用于以 8 位或 16 位语义访问宽寄存器中的一段。
 * @param[in] host SDHCI 主机
 * @param[in] mask 待清除的位掩码（尚未移位）
 * @param[in] val 待置入的值（尚未移位）
 * @param[in] reg 寄存器偏移
 * @return 无
 */
static inline void esdhc_clrset_le(struct sdhci_host *host, uint32_t mask, uint32_t val, int reg)
{
    void __iomem *base  = host->ioaddr + (reg & ~0x3);
    uint32_t      shift = (reg & 0x3) * 8;

    writel(((readl(base) & ~(mask << shift)) | (val << shift)), base);
}

/**
 * @brief 读取 32 位控制器寄存器并做平台适配
 * @details 先直接读寄存器，再按地址做特殊处理：PRESENT_STATE 把数据线
 *          状态位、命令线状态位与时钟稳定位搬到 SDHCI 标准位置；带
 *          HAVE_CAP1 的芯片在 CAPABILITIES 中忽略低 16 位（那里存放的是
 *          能力寄存器 1）；用 ADMA1 能力位伪装 ADMA2 能力；uSDHC 的
 *          CAPABILITIES_1 依据芯片特性读取真实低 16 位或伪造 SDR50/SDR104/
 *          DDR50 支持；uSDHC 的最大电流寄存器固定返回三个 0xFF；中断
 *          状态寄存器把厂商定义的 bit28 DMA 错误映射为标准 ADMA 错误，
 *          并在手工发送 CMD12 后屏蔽其响应中断。
 * @param[in] host SDHCI 主机
 * @param[in] reg 寄存器偏移
 * @return 读取并适配后的值
 */
static uint32_t esdhc_readl_le(struct sdhci_host *host, int reg)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    uint32_t               val      = readl(host->ioaddr + reg);

    if (unlikely(reg == SDHCI_PRESENT_STATE)) {
        uint32_t fsl_prss = val;
        /* save the least 20 bits */
        val               = fsl_prss & 0x000FFFFF;
        /* move dat[0-3] bits */
        val |= (fsl_prss & 0x0F000000) >> 4;
        /* move cmd line bit */
        val |= (fsl_prss & 0x00800000) << 1;
        /* Move SD clock stable bit */
        val |= (fsl_prss & 0x00000008) << 14;
    }

    if (unlikely(reg == SDHCI_CAPABILITIES)) {
        /* ignore bit[0-15] as it stores cap_1 register val for mx6sl */
        if (imx_data->socdata->flags & ESDHC_FLAG_HAVE_CAP1) {
            val &= 0xffff0000;
        }

        /* In FSL esdhc IC module, only bit20 is used to indicate the
         * ADMA2 capability of esdhc, but this bit is messed up on
         * some SOCs (e.g. on MX25, MX35 this bit is set, but they
         * don't actually support ADMA2). So set the BROKEN_ADMA
         * uirk on MX25/35 platforms.
         */

        if (val & SDHCI_CAN_DO_ADMA1) {
            val &= ~SDHCI_CAN_DO_ADMA1;
            val |= SDHCI_CAN_DO_ADMA2;
        }
    }

    if (unlikely(reg == SDHCI_CAPABILITIES_1)) {
        if (esdhc_is_usdhc(imx_data)) {
            if (imx_data->socdata->flags & ESDHC_FLAG_HAVE_CAP1) {
                val = readl(host->ioaddr + SDHCI_CAPABILITIES) & 0xFFFF;
            } else {
                /* imx6q/dl does not have cap_1 register, fake one */
                val = SDHCI_SUPPORT_DDR50 | SDHCI_SUPPORT_SDR104 | SDHCI_SUPPORT_SDR50 | SDHCI_USE_SDR50_TUNING;
            }
        }
    }

    if (unlikely(reg == SDHCI_MAX_CURRENT) && esdhc_is_usdhc(imx_data)) {
        val = 0;
        val |= 0xFF << SDHCI_MAX_CURRENT_330_SHIFT;
        val |= 0xFF << SDHCI_MAX_CURRENT_300_SHIFT;
        val |= 0xFF << SDHCI_MAX_CURRENT_180_SHIFT;
    }

    if (unlikely(reg == SDHCI_INT_STATUS)) {
        if (val & ESDHC_INT_VENDOR_SPEC_DMA_ERR) {
            val &= ~ESDHC_INT_VENDOR_SPEC_DMA_ERR;
            val |= SDHCI_INT_ADMA_ERROR;
        }

        /*
         * mask off the interrupt we get in response to the manually
         * sent CMD12
         */
        if ((imx_data->multiblock_status == WAIT_FOR_INT) && ((val & SDHCI_INT_RESPONSE) == SDHCI_INT_RESPONSE)) {
            val &= ~SDHCI_INT_RESPONSE;
            writel(SDHCI_INT_RESPONSE, host->ioaddr + SDHCI_INT_STATUS);
        }
    }

    return val;
}

/**
 * @brief 写入 32 位控制器寄存器并做平台适配
 * @details 写 HOST_CONTROL 时把 DMA 选择位整体左移 5 位以匹配厂商布局；
 *          写中断使能或信号使能且包含卡中断位时，通过先清后置 D3CD 位
 *          让控制器重新采样卡中断；在带 MULTIBLK_NO_INT 标志的芯片上写
 *          中断状态且包含数据传输完成位时清除厂商寄存器的 SDIO 怪癖位；
 *          写中断使能或信号使能时把标准 ADMA 错误位替换为厂商的 bit28。
 *          最后执行实际写入。
 * @param[in] host SDHCI 主机
 * @param[in] val 要写入的值
 * @param[in] reg 寄存器偏移
 * @return 无
 */
static void esdhc_writel_le(struct sdhci_host *host, uint32_t val, int reg)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    uint32_t               data;

    if (unlikely(reg == SDHCI_HOST_CONTROL)) {
        uint32_t new_val = val & ~SDHCI_CTRL_DMA_MASK;
        new_val |= (val & SDHCI_CTRL_DMA_MASK) << 5;
        writel(new_val, host->ioaddr + SDHCI_HOST_CONTROL);
    }

    if (unlikely(reg == SDHCI_INT_ENABLE || reg == SDHCI_SIGNAL_ENABLE)) {
        if (val & SDHCI_INT_CARD_INT) {
            /*
             * Clear and then set D3CD bit to avoid missing the
             * card interrupt.  This is a eSDHC controller problem
             * so we need to apply the following workaround: clear
             * and set D3CD bit will make eSDHC re-sample the card
             * interrupt. In case a card interrupt was lost,
             * re-sample it by the following steps.
             */
            data = readl(host->ioaddr + SDHCI_HOST_CONTROL);
            data &= ~ESDHC_CTRL_D3CD;
            writel(data, host->ioaddr + SDHCI_HOST_CONTROL);
            data |= ESDHC_CTRL_D3CD;
            writel(data, host->ioaddr + SDHCI_HOST_CONTROL);
        }
    }

    if (unlikely((imx_data->socdata->flags & ESDHC_FLAG_MULTIBLK_NO_INT) && (reg == SDHCI_INT_STATUS) && (val & SDHCI_INT_DATA_END))) {
        uint32_t v;
        v = readl(host->ioaddr + ESDHC_VENDOR_SPEC);
        v &= ~ESDHC_VENDOR_SPEC_SDIO_QUIRK;
        writel(v, host->ioaddr + ESDHC_VENDOR_SPEC);
    }

    if (unlikely(reg == SDHCI_INT_ENABLE || reg == SDHCI_SIGNAL_ENABLE)) {
        if (val & SDHCI_INT_ADMA_ERROR) {
            val &= ~SDHCI_INT_ADMA_ERROR;
            val |= ESDHC_INT_VENDOR_SPEC_DMA_ERR;
        }
    }

    writel(val, host->ioaddr + reg);
}

/**
 * @brief 读取 16 位控制器寄存器并做平台适配
 * @details 读 HOST_VERSION 时先交换字节序；uSDHC 的版本寄存器返回值有误，
 *          直接报告 SDHCI 3.00。读 HOST_CONTROL2 时不直接读硬件，而是由
 *          厂商寄存器中的 1.8 V 选择位、调优状态位（按芯片取自 MIX_CTRL
 *          或 ACMD12_ERR）、已调优时钟位与内部记录的 uhs_mode 组合而成，
 *          并清除预置值使能位。其余寄存器按 16 位直接读取。
 * @param[in] host SDHCI 主机
 * @param[in] reg 寄存器偏移
 * @return 读取并适配后的值
 */
static uint16_t esdhc_readw_le(struct sdhci_host *host, int reg)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    uint16_t               ret      = 0;
    uint32_t               val;

    if (unlikely(reg == SDHCI_HOST_VERSION)) {
        reg ^= 2;

        if (esdhc_is_usdhc(imx_data)) {
            /*
             * The usdhc register returns a wrong host version.
             * Correct it here.
             */
            return SDHCI_SPEC_300;
        }
    }

    if (unlikely(reg == SDHCI_HOST_CONTROL2)) {
        val = readl(host->ioaddr + ESDHC_VENDOR_SPEC);

        if (val & ESDHC_VENDOR_SPEC_VSELECT) {
            ret |= SDHCI_CTRL_VDD_180;
        }

        if (esdhc_is_usdhc(imx_data)) {
            if (imx_data->socdata->flags & ESDHC_FLAG_MAN_TUNING) {
                val = readl(host->ioaddr + ESDHC_MIX_CTRL);
            } else if (imx_data->socdata->flags & ESDHC_FLAG_STD_TUNING) {
                /* the std tuning bits is in ACMD12_ERR for imx6sl */
                val = readl(host->ioaddr + SDHCI_ACMD12_ERR);
            }
        }

        if (val & ESDHC_MIX_CTRL_EXE_TUNE) {
            ret |= SDHCI_CTRL_EXEC_TUNING;
        }

        if (val & ESDHC_MIX_CTRL_SMPCLK_SEL) {
            ret |= SDHCI_CTRL_TUNED_CLK;
        }

        ret |= (imx_data->uhs_mode & SDHCI_CTRL_UHS_MASK);
        ret &= ~SDHCI_CTRL_PRESET_VAL_ENABLE;

        return ret;
    }

    return readw(host->ioaddr + reg);
}

/**
 * @brief 写入 16 位控制器寄存器并做平台适配
 * @details CLOCK_CONTROL：仅根据卡时钟使能位维护厂商寄存器的强制时钟位；
 *          HOST_CONTROL2：维护 1.8 V 选择位与记录的 uhs_mode，并按芯片
 *          类型在 MIX_CTRL 或 ACMD12_ERR/TUNING_CTRL 中更新调优使能、
 *          采样时钟选择与反馈时钟选择；TRANSFER_MODE：uSDHC 下与
 *          MIX_CTRL 合并写入并转换 ACMD23 位、按多块与 DMA 置位对应
 *          使能位，非 uSDHC 则暂存到 scratchpad 等待随命令一起写入；
 *          COMMAND：停止传输命令附加中止标志，uSDHC 把命令值左移 16 位
 *          写入传输模式寄存器，否则把命令与暂存的传输模式合并写入；
 *          BLOCK_SIZE：清除块大小字段后按通用路径写回。其余寄存器走
 *          esdhc_clrset_le 的 16 位通道。
 * @param[in] host SDHCI 主机
 * @param[in] val 要写入的值
 * @param[in] reg 寄存器偏移
 * @return 无
 */
static void esdhc_writew_le(struct sdhci_host *host, uint16_t val, int reg)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    uint32_t               new_val  = 0;

    switch (reg) {
        case SDHCI_CLOCK_CONTROL:
            new_val = readl(host->ioaddr + ESDHC_VENDOR_SPEC);

            if (val & SDHCI_CLOCK_CARD_EN) {
                new_val |= ESDHC_VENDOR_SPEC_FRC_SDCLK_ON;
            } else {
                new_val &= ~ESDHC_VENDOR_SPEC_FRC_SDCLK_ON;
            }

            writel(new_val, host->ioaddr + ESDHC_VENDOR_SPEC);
            return;

        case SDHCI_HOST_CONTROL2:
            new_val = readl(host->ioaddr + ESDHC_VENDOR_SPEC);

            if (val & SDHCI_CTRL_VDD_180) {
                new_val |= ESDHC_VENDOR_SPEC_VSELECT;
            } else {
                new_val &= ~ESDHC_VENDOR_SPEC_VSELECT;
            }

            writel(new_val, host->ioaddr + ESDHC_VENDOR_SPEC);
            imx_data->uhs_mode = val & SDHCI_CTRL_UHS_MASK;

            if (imx_data->socdata->flags & ESDHC_FLAG_MAN_TUNING) {
                new_val = readl(host->ioaddr + ESDHC_MIX_CTRL);

                if (val & SDHCI_CTRL_TUNED_CLK) {
                    new_val |= ESDHC_MIX_CTRL_SMPCLK_SEL;
                } else {
                    new_val &= ~ESDHC_MIX_CTRL_SMPCLK_SEL;
                }

                writel(new_val, host->ioaddr + ESDHC_MIX_CTRL);
            } else if (imx_data->socdata->flags & ESDHC_FLAG_STD_TUNING) {
                uint32_t v = readl(host->ioaddr + SDHCI_ACMD12_ERR);
                uint32_t m = readl(host->ioaddr + ESDHC_MIX_CTRL);
                new_val    = readl(host->ioaddr + ESDHC_TUNING_CTRL);

                if (val & SDHCI_CTRL_EXEC_TUNING) {
                    new_val |= ESDHC_STD_TUNING_EN | ESDHC_TUNING_START_TAP;
                    v |= ESDHC_MIX_CTRL_EXE_TUNE;
                    m |= ESDHC_MIX_CTRL_FBCLK_SEL;
                } else {
                    new_val &= ~ESDHC_STD_TUNING_EN;
                    v &= ~ESDHC_MIX_CTRL_EXE_TUNE;
                    m &= ~ESDHC_MIX_CTRL_FBCLK_SEL;
                }

                if (val & SDHCI_CTRL_TUNED_CLK) {
                    v |= ESDHC_MIX_CTRL_SMPCLK_SEL;
                } else {
                    v &= ~ESDHC_MIX_CTRL_SMPCLK_SEL;
                }

                writel(new_val, host->ioaddr + ESDHC_TUNING_CTRL);
                writel(v, host->ioaddr + SDHCI_ACMD12_ERR);
                writel(m, host->ioaddr + ESDHC_MIX_CTRL);
            }

            return;

        case SDHCI_TRANSFER_MODE:
            if (esdhc_is_usdhc(imx_data)) {
                uint32_t m = readl(host->ioaddr + ESDHC_MIX_CTRL);

                /* Swap AC23 bit */
                if (val & SDHCI_TRNS_ACMD23) {
                    val &= ~SDHCI_TRNS_ACMD23;
                    val |= ESDHC_MIX_CTRL_AC23EN;
                }

                m = val | (m & ~ESDHC_MIX_CTRL_SDHCI_MASK);

                if (val & SDHCI_TRNS_MULTI) {
                    m |= ESDHC_MIX_CTRL_AC12EN | ESDHC_MIX_CTRL_BCEN;
                }

                if (val & SDHCI_TRNS_DMA) {
                    m |= ESDHC_MIX_CTRL_DMAEN;
                }

                writel(m, host->ioaddr + ESDHC_MIX_CTRL);
            } else {
                /*
                 * Postpone this write, we must do it together with a
                 * command write that is down below.
                 */
                imx_data->scratchpad = val;
            }

            return;

        case SDHCI_COMMAND:
            if (host->cmd->cmdidx == MMC_CMD_STOP_TRANSMISSION) {
                val |= SDHCI_CMD_ABORTCMD;
            }

            if (esdhc_is_usdhc(imx_data)) {
                writel(val << 16, host->ioaddr + SDHCI_TRANSFER_MODE);
            } else {
                writel(val << 16 | imx_data->scratchpad, host->ioaddr + SDHCI_TRANSFER_MODE);
            }

            return;

        case SDHCI_BLOCK_SIZE:
            val &= ~SDHCI_MAKE_BLKSZ(0x7, 0);
            break;
        default:
            break;
    }

    esdhc_clrset_le(host, 0xffff, val, reg);
}

/**
 * @brief 写入 8 位控制器寄存器并做平台适配
 * @details POWER_CONTROL 被厂商占用，直接忽略。HOST_CONTROL 需要手工
 *          组装：保留 LED 与 4 位总线位、把 8 位总线编码为 0x4、强制小端
 *          位，非 i.MX25 还要把 DMA 选择位左移 5 位，并在清除时避开
 *          D3CD 位。其余寄存器按 8 位通道写入；若写的是软件复位且置位
 *          复位位，则重新打开系统控制中的时钟，以保持卡检测电路工作，
 *          uSDHC 还会在保留调优位的前提下清除 MIX_CTRL 并复位 DDR 标志。
 * @param[in] host SDHCI 主机
 * @param[in] val 要写入的值
 * @param[in] reg 寄存器偏移
 * @return 无
 */
static void esdhc_writeb_le(struct sdhci_host *host, uint8_t val, int reg)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    uint32_t               new_val;
    uint32_t               mask;

    switch (reg) {
        case SDHCI_POWER_CONTROL:
            /*
             * FSL put some DMA bits here
             * If your board has a regulator, code should be here
             */
            return;

        case SDHCI_HOST_CONTROL:
            /* FSL messed up here, so we need to manually compose it. */
            new_val = val & (SDHCI_CTRL_LED | SDHCI_CTRL_4BITBUS);

            if (val & SDHCI_CTRL_8BITBUS) {
                new_val |= 0x2 << 1;
            }

            /* ensure the endianness */
            new_val |= ESDHC_HOST_CONTROL_LE;

            /* bits 8&9 are reserved on mx25 */
            if (!is_imx25_esdhc(imx_data)) {
                /* DMA mode bits are shifted */
                new_val |= (val & SDHCI_CTRL_DMA_MASK) << 5;
            }

            /*
             * Do not touch the D3CD bit either which is used for the
             * SDIO interrupt errata workaround.
             */
            mask = 0xffff & ~ESDHC_CTRL_D3CD;

            esdhc_clrset_le(host, mask, new_val, reg);
            return;
        default:
            break;
    }

    esdhc_clrset_le(host, 0xff, val, reg);

    /*
     * The esdhc has a design violation to SDHC spec which tells
     * that software reset should not affect card detection circuit.
     * But esdhc clears its SYSCTL register bits [0..2] during the
     * software reset.  This will stop those clocks that card detection
     * circuit relies on.  To work around it, we turn the clocks on back
     * to keep card detection circuit functional.
     */
    if ((reg == SDHCI_SOFTWARE_RESET) && (val & 1)) {
        esdhc_clrset_le(host, 0x7, 0x7, ESDHC_SYSTEM_CONTROL);

        /*
         * The reset on usdhc fails to clear MIX_CTRL register.
         * Do it manually here.
         */
        if (esdhc_is_usdhc(imx_data)) {
            /* the tuning bits should be kept during reset */
            new_val = readl(host->ioaddr + ESDHC_MIX_CTRL);
            writel(new_val & ESDHC_MIX_CTRL_TUNING_MASK, host->ioaddr + ESDHC_MIX_CTRL);
            imx_data->is_ddr = 0;
        }
    }
}

#if 0
/**
 * @brief 取得控制器支持的最高时钟
 * @details 板级配置了 f_max 且小于外设时钟时返回该值，否则返回外设时钟
 *          频率。该函数位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @return 最高时钟频率
 */
static uint32_t esdhc_pltfm_get_max_clock(struct sdhci_host *host)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    struct esdhc_platform_data *boarddata = &imx_data->boarddata;

    if (boarddata->f_max && (boarddata->f_max <
                             clock_get_rate(imx_data->clock_per)))
        return boarddata->f_max;
    else
        return clock_get_rate(imx_data->clock_per);
}

/**
 * @brief 取得控制器支持的最低时钟
 * @details 返回外设时钟频率除以 256 再除以 16 的结果（最大分频）。
 *          该函数位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @return 最低时钟频率
 */
static uint32_t esdhc_pltfm_get_min_clock(struct sdhci_host *host)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);

    return clock_get_rate(imx_data->clock_per) / 256 / 16;
}
#endif /* 0 */

/**
 * @brief 设置 eSDHC 的 SD 时钟
 * @details clock 为 0 时关闭 uSDHC 的强制时钟位并结束。否则先忙等
 *          PRESENT_STATE 的时钟稳定位；uSDHC 且非 DDR 模式时预分频初值
 *          取 1。清空系统控制中的时钟使能位与分频字段后，先按 16 倍
 *          外设时钟关系倍增预分频（上限 256），再递增分频值（上限 16）
 *          直到不超过目标频率；记录实际频率，按 DDR/非 DDR 折算预分频
 *          编码并写回系统控制寄存器，uSDHC 再打开强制时钟位，最后再次
 *          忙等时钟稳定。
 * @param[in] host SDHCI 主机
 * @param[in] clock 目标时钟频率，0 表示关闭时钟
 * @return 无
 * @note 两处等待时钟稳定的循环没有超时，异常时可能永久阻塞，
 *       属代码现状，本批仅登记不改。
 */
static inline void esdhc_pltfm_set_clock(struct sdhci_host *host, uint32_t clock)
{
    struct pltfm_imx_data *imx_data   = sdhci_private(host);
    uint32_t               host_clock = clock_get_rate(imx_data->clock_per);
    int                    pre_div    = 2;
    int                    div        = 1;
    uint32_t               temp, val;

    if (clock == 0) {
        if (esdhc_is_usdhc(imx_data)) {
            val = readl(host->ioaddr + ESDHC_VENDOR_SPEC);
            writel(val & ~ESDHC_VENDOR_SPEC_FRC_SDCLK_ON, host->ioaddr + ESDHC_VENDOR_SPEC);
        }

        goto out;
    }

    while (!(readl(host->ioaddr + SDHCI_PRESENT_STATE) & (1 << 3)))
        ;

    if (esdhc_is_usdhc(imx_data) && !imx_data->is_ddr) {
        pre_div = 1;
    }

    temp = sdhci_readl(host, ESDHC_SYSTEM_CONTROL);
    temp &= ~(ESDHC_CLOCK_IPGEN | ESDHC_CLOCK_HCKEN | ESDHC_CLOCK_PEREN | ESDHC_CLOCK_MASK);
    sdhci_writel(host, temp, ESDHC_SYSTEM_CONTROL);

    while (udiv32(host_clock, pre_div * 16) > clock && pre_div < 256) {
        pre_div *= 2;
    }

    while (udiv32(host_clock, pre_div * div) > clock && div < 16) {
        div++;
    }

    host->clock = udiv32(host_clock, pre_div * div);
    dev_info(host->mmc->dev, "desired SD clock: %d, actual: %d\n", clock, host->clock);

    if (imx_data->is_ddr) {
        pre_div >>= 2;
    } else {
        pre_div >>= 1;
    }

    div--;

    temp = sdhci_readl(host, ESDHC_SYSTEM_CONTROL);
    temp |= (ESDHC_CLOCK_IPGEN | ESDHC_CLOCK_HCKEN | ESDHC_CLOCK_PEREN | (div << ESDHC_DIVIDER_SHIFT) | (pre_div << ESDHC_PREDIV_SHIFT));
    sdhci_writel(host, temp, ESDHC_SYSTEM_CONTROL);

    if (esdhc_is_usdhc(imx_data)) {
        val = readl(host->ioaddr + ESDHC_VENDOR_SPEC);
        writel(val | ESDHC_VENDOR_SPEC_FRC_SDCLK_ON, host->ioaddr + ESDHC_VENDOR_SPEC);
    }

    while (!(readl(host->ioaddr + SDHCI_PRESENT_STATE) & (1 << 3)))
        ;

out:
    host->clock = clock;
}

#if 0
/**
 * @brief 取得卡写保护状态
 * @details 按板级配置的写保护类型处理：GPIO 类型读取插槽 GPIO，控制器
 *          类型读取 PRESENT_STATE 的写保护位并取反，未配置时返回
 *          -ENOSYS。该函数位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @return 非 0 表示只读
 */
static uint32_t esdhc_pltfm_get_ro(struct sdhci_host *host)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    struct esdhc_platform_data *boarddata = &imx_data->boarddata;

    switch (boarddata->wp_type) {
    case ESDHC_WP_GPIO:
        return mmc_gpio_get_ro(host->mmc);

    case ESDHC_WP_CONTROLLER:
        return !(readl(host->ioaddr + SDHCI_PRESENT_STATE) &
                 SDHCI_WRITE_PROTECT);

    case ESDHC_WP_NONE:
        break;
    default:
break;
}

    return -ENOSYS;
}

/**
 * @brief 设置控制器的总线位宽
 * @details 把 8 位、4 位或 1 位位宽换算为寄存器编码，在 HOST_CONTROL 的
 *          位宽字段中完成清除与置位。该函数位于条件编译块中，当前未被
 *          编译。
 * @param[in] host SDHCI 主机
 * @param[in] width 总线位宽
 * @return 始终返回 0
 */
static int esdhc_pltfm_bus_width(struct sdhci_host *host, int width)
{
    uint32_t ctrl;

    switch (width) {
    case MMC_BUS_WIDTH_8:
        ctrl = ESDHC_CTRL_8BITBUS;
        break;

    case MMC_BUS_WIDTH_4:
        ctrl = ESDHC_CTRL_4BITBUS;
        break;

    default:
        ctrl = 0;
        break;
    }

    esdhc_clrset_le(host, ESDHC_CTRL_BUSWIDTH_MASK, ctrl,
                    SDHCI_HOST_CONTROL);

    return 0;
}

/**
 * @brief 以指定延时值准备一次调优
 * @details 先延时 1 ms 让卡准备好，再在 MIX_CTRL 中置位执行调优、采样时钟
 *          选择与反馈时钟选择位，最后把延时值左移 8 位写入调优控制状态
 *          寄存器。该函数位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @param[in] val 调优延时抽头值
 * @return 无
 */
static void esdhc_prepare_tuning(struct sdhci_host *host, uint32_t val)
{
    uint32_t reg;

    /* FIXME: delay a bit for card to be ready for next tuning due to errors */
    mdelay(1);

    reg = readl(host->ioaddr + ESDHC_MIX_CTRL);
    reg |= ESDHC_MIX_CTRL_EXE_TUNE | ESDHC_MIX_CTRL_SMPCLK_SEL |
           ESDHC_MIX_CTRL_FBCLK_SEL;
    writel(reg, host->ioaddr + ESDHC_MIX_CTRL);
    writel(val << 8, host->ioaddr + ESDHC_TUNE_CTRL_STATUS);
    dev_dbg(mmc_dev(host->mmc),
            "tunning with delay 0x%x ESDHC_TUNE_CTRL_STATUS 0x%x\n",
            val, readl(host->ioaddr + ESDHC_TUNE_CTRL_STATUS));
}

/**
 * @brief 调优请求完成回调
 * @details 完成请求中的完成量，唤醒等待调优命令结束的线程。该函数位于
 *          条件编译块中，当前未被编译。
 * @param[in] mrq 已完成的 MMC 请求
 * @return 无
 */
static void esdhc_request_done(struct mmc_request *mrq)
{
    complete(&mrq->completion);
}

/**
 * @brief 同步发送一条调优命令
 * @details 组装使用 64 字节调优块、单块读的请求，初始化完成量与回调，
 *          在关闭中断并持有主机锁的情况下交给 sdhci_send_command，随后
 *          恢复中断并等待完成；最后依次返回命令错误或数据错误。该函数
 *          位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @param[in] opcode 调优命令号
 * @return 0 表示成功，否则返回命令或数据阶段的错误码
 * @note 零初始化时把 struct mmc_request 的大小用于 struct mmc_data，
 *       存在越界写；同时持有自旋锁调用会等待完成的发送函数，属代码
 *       现状，本批仅登记不改。
 */
static int esdhc_send_tuning_cmd(struct sdhci_host *host, uint32_t opcode)
{
    struct mmc_cmd cmd = {0};
    struct mmc_request mrq = {0};
    struct mmc_data data;
    struct scatterlist sg;
    char tuning_pattern[ESDHC_TUNING_BLOCK_PATTERN_LEN];

    memset(&data, 0, sizeof (struct mmc_request));
    cmd.cmdidx = opcode;
    cmd.cmdarg = 0;
    cmd.resp_type = MMC_RSP_R1 | MMC_CMD_ADTC;

    data.blocksize = ESDHC_TUNING_BLOCK_PATTERN_LEN;
    data.blocks = 1;
    data.flags = MMC_DATA_READ;
    data.sg = &sg;
    data.sg_len = 1;

    sg_init_one(&sg, tuning_pattern, sizeof(tuning_pattern));

    mrq.cmd = &cmd;
    mrq.cmd->mrq = &mrq;
    mrq.data = &data;
    mrq.data->mrq = &mrq;
    mrq.cmd->data = mrq.data;

    mrq.done = esdhc_request_done;
    init_completion(&(mrq.completion));

    disable_irq(host->irq);
    spin_lock(&host->lock);
    host->mrq = &mrq;

    sdhci_send_command(host->mmc, mrq.cmd, mrq.data);

    spin_unlock(&host->lock);
    enable_irq(host->irq);

    wait_for_completion(&mrq.completion);

    if (cmd.error)
        return cmd.error;

    if (data.error)
        return data.error;

    return 0;
}

/**
 * @brief 结束调优并清除执行调优标志
 * @details 读取 MIX_CTRL，清除执行调优位后写回。该函数位于条件编译块中，
 *          当前未被编译。
 * @param[in] host SDHCI 主机
 * @return 无
 */
static void esdhc_post_tuning(struct sdhci_host *host)
{
    uint32_t reg;

    reg = readl(host->ioaddr + ESDHC_MIX_CTRL);
    reg &= ~ESDHC_MIX_CTRL_EXE_TUNE;
    writel(reg, host->ioaddr + ESDHC_MIX_CTRL);
}

/**
 * @brief 通过扫描延时抽头执行调优
 * @details 先从最小值向上寻找首个能通过调优的抽头；再从该值向上寻找首个
 *          失败点并回退一步得到可用的最大抽头；最后取二者中值作为最佳
 *          延时，重新发送一次调优命令确认后清除调优标志并返回结果。
 *          该函数位于条件编译块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @param[in] opcode 调优命令号
 * @return 0 表示调优通过，否则返回错误码
 */
static int esdhc_executing_tuning(struct sdhci_host *host, uint32_t opcode)
{
    int min, max, avg, ret;

    /* find the mininum delay first which can pass tuning */
    min = ESDHC_TUNE_CTRL_MIN;

    while (min < ESDHC_TUNE_CTRL_MAX) {
        esdhc_prepare_tuning(host, min);

        if (!esdhc_send_tuning_cmd(host, opcode))
            break;

        min += ESDHC_TUNE_CTRL_STEP;
    }

    /* find the maxinum delay which can not pass tuning */
    max = min + ESDHC_TUNE_CTRL_STEP;

    while (max < ESDHC_TUNE_CTRL_MAX) {
        esdhc_prepare_tuning(host, max);

        if (esdhc_send_tuning_cmd(host, opcode)) {
            max -= ESDHC_TUNE_CTRL_STEP;
            break;
        }

        max += ESDHC_TUNE_CTRL_STEP;
    }

    /* use average delay to get the best timing */
    avg = (min + max) / 2;
    esdhc_prepare_tuning(host, avg);
    ret = esdhc_send_tuning_cmd(host, opcode);
    esdhc_post_tuning(host);

    dev_dbg(mmc_dev(host->mmc), "tunning %s at 0x%x ret %d\n",
            ret ? "failed" : "passed", avg, ret);

    return ret;
}

/**
 * @brief 按总线时序切换引脚复用状态
 * @details 若 pinctrl 或任一引脚状态无效则返回 -EINVAL；SDR50 选择
 *          100 MHz 状态、SDR104 选择 200 MHz 状态，其余时序回到默认状态，
 *          最后调用 pinctrl_select_state 切换。该函数位于条件编译块中，
 *          当前未被编译。
 * @param[in] host SDHCI 主机
 * @param[in] uhs 总线时序模式
 * @return 0 表示成功，否则返回错误码
 */
static int esdhc_change_pinstate(struct sdhci_host *host,
                                 uint32_t uhs)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    struct pinctrl_state *pinctrl;

    dev_dbg(mmc_dev(host->mmc), "change pinctrl state for uhs %d\n", uhs);

    if (IS_ERR(imx_data->pinctrl) ||
            IS_ERR(imx_data->pins_default) ||
            IS_ERR(imx_data->pins_100mhz) ||
            IS_ERR(imx_data->pins_200mhz))
        return -EINVAL;

    switch (uhs) {
    case MMC_TIMING_UHS_SDR50:
        pinctrl = imx_data->pins_100mhz;
        break;

    case MMC_TIMING_UHS_SDR104:
        pinctrl = imx_data->pins_200mhz;
        break;

    default:
        /* back to default state for other legacy timing */
        pinctrl = imx_data->pins_default;
    }

    return pinctrl_select_state(imx_data->pinctrl, pinctrl);
}

/**
 * @brief 设置高速（UHS）信号模式
 * @details 把 uhs 映射为控制器内部记录的 uhs_mode；DDR50 模式还会在
 *          MIX_CTRL 中置 DDR 使能位、记录 DDR 标志，并在板级配置了延时线
 *          时按 i.MX53 与否写入 DLL 控制寄存器的覆盖值与使能位。最后
 *          调用 esdhc_change_pinstate 切换引脚状态。该函数位于条件编译
 *          块中，当前未被编译。
 * @param[in] host SDHCI 主机
 * @param[in] uhs 总线时序模式
 * @return 引脚切换结果
 */
static int esdhc_set_uhs_signaling(struct sdhci_host *host, uint32_t uhs)
{
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    struct esdhc_platform_data *boarddata = &imx_data->boarddata;

    switch (uhs) {
    case MMC_TIMING_UHS_SDR12:
        imx_data->uhs_mode = SDHCI_CTRL_UHS_SDR12;
        break;

    case MMC_TIMING_UHS_SDR25:
        imx_data->uhs_mode = SDHCI_CTRL_UHS_SDR25;
        break;

    case MMC_TIMING_UHS_SDR50:
        imx_data->uhs_mode = SDHCI_CTRL_UHS_SDR50;
        break;

    case MMC_TIMING_UHS_SDR104:
        imx_data->uhs_mode = SDHCI_CTRL_UHS_SDR104;
        break;

    case MMC_TIMING_UHS_DDR50:
        imx_data->uhs_mode = SDHCI_CTRL_UHS_DDR50;
        writel(readl(host->ioaddr + ESDHC_MIX_CTRL) |
               ESDHC_MIX_CTRL_DDREN,
               host->ioaddr + ESDHC_MIX_CTRL);
        imx_data->is_ddr = 1;

        if (boarddata->delay_line) {
            uint32_t v;
            v = boarddata->delay_line <<
                ESDHC_DLL_OVERRIDE_VAL_SHIFT |
                (1 << ESDHC_DLL_OVERRIDE_EN_SHIFT);

            if (is_imx53_esdhc(imx_data))
                v <<= 1;

            writel(v, host->ioaddr + ESDHC_DLL_CTRL);
        }

        break;
    default:
break;
}

    return esdhc_change_pinstate(host, uhs);
}
#endif /* 0 */

#ifdef CONFIG_OF
/**
 * @brief 从设备树解析板级配置
 * @details 依次检查 non-removable、fsl,cd-controller、fsl,wp-controller
 *          属性确定卡检测与写保护方式，读取 cd-gpios 与 wp-gpios，若为
 *          有效 GPIO 则覆盖前述方式；再读取 bus-width、max-frequency、
 *          no-1-8-v 与 fsl,delay-line 属性。未提供延时线属性时置 0。
 * @param[in] np 设备树节点
 * @param[out] boarddata 待填充的板级配置
 * @return 0 表示成功，节点为空时返回 -ENODEV
 */
static int sdhci_esdhc_imx_probe_dt(struct device_node *np, struct esdhc_platform_data *boarddata)
{
    int len = 0;

    if (!np) {
        return -ENODEV;
    }

    if (of_get_property(np, "non-removable", &len)) {
        boarddata->cd_type = ESDHC_CD_PERMANENT;
    }

    if (of_get_property(np, "fsl,cd-controller", &len)) {
        boarddata->cd_type = ESDHC_CD_CONTROLLER;
    }

    if (of_get_property(np, "fsl,wp-controller", &len)) {
        boarddata->wp_type = ESDHC_WP_CONTROLLER;
    }

    boarddata->cd_gpio = of_get_named_gpio(np, "cd-gpios", 0);

    if (gpio_is_valid(boarddata->cd_gpio)) {
        boarddata->cd_type = ESDHC_CD_GPIO;
    }

    boarddata->wp_gpio = of_get_named_gpio(np, "wp-gpios", 0);

    if (gpio_is_valid(boarddata->wp_gpio)) {
        boarddata->wp_type = ESDHC_WP_GPIO;
    }

    of_property_read_u32(np, "bus-width", &boarddata->max_bus_width);

    of_property_read_u32(np, "max-frequency", &boarddata->f_max);

    if (of_find_property(np, "no-1-8-v", &len)) {
        boarddata->support_vsel = false;
    } else {
        boarddata->support_vsel = true;
    }

    if (of_property_read_u32(np, "fsl,delay-line", &boarddata->delay_line)) {
        boarddata->delay_line = 0;
    }

    return 0;
}
#else
/**
 * @brief 未启用设备树时的板级配置桩函数
 * @details 直接从设备树读取配置不可用，返回 -ENODEV，使探测流程失败。
 * @param[in] pdev 平台设备，本实现未使用
 * @param[out] boarddata 板级配置，本实现未使用
 * @return 始终返回 -ENODEV
 */
static inline int sdhci_esdhc_imx_probe_dt(struct platform_device *pdev, struct esdhc_platform_data *boarddata)
{
    return -ENODEV;
}
#endif

/**
 * @brief i.MX eSDHC 控制器探测入口
 * @details 校验匹配到的节点 ID 与设备可用性后分配 SDHCI 主机，映射寄存器、
 *          解析中断、获取 ipg/ahb/per 三个时钟并使能，填充读写寄存器
 *          回调与 set_clock 回调、设置一组默认怪癖；获取 pinctrl 与默认
 *          引脚状态，按 SoC 标志补充 ENGCM07207 怪癖，uSDHC 还要修正
 *          水印并禁用预置值。随后解析板级配置，按需申请写保护与卡检测
 *          GPIO 并调整怪癖与能力，按总线位宽设置能力，启用自动 CMD12，
 *          在支持 1.8 V 时查找高速引脚状态，确定最高时钟后注册主机；任一
 *          失败按已完成的步骤关闭时钟、解除映射并释放主机。
 * @param[in] dev 平台设备
 * @return 0 表示成功，否则返回相应错误码
 * @note 多处 mmc->caps 的置位发生在 sdhci_add_host 之前，而后者会整体
 *       重新赋值 caps，导致这些能力位实际不生效；探测过程也没有把 host
 *       保存到 dev->private，属代码现状，本批仅登记不改。
 */
static int sdhci_esdhc_imx_probe(vmm_device_t *dev)
{
    struct sdhci_host                   *host;
    struct esdhc_platform_data          *boarddata;
    uint32_t                             err = VMM_OK;
    struct pltfm_imx_data               *imx_data;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        dev_info(dev, "nodeid not found\n");
        return VMM_ERR_NOMEM;
    }

    if (!vmm_device_tree_is_available(dev->of_node)) {
        dev_info(dev, "device is disabled\n");
        return err;
    }

    host = sdhci_alloc_host(dev, sizeof(struct pltfm_imx_data));

    if (!host) {
        err = VMM_ERR_NOMEM;
        dev_err(dev, "fail to allocate host SDHCI\n");
        goto free_nothing;
    }

    imx_data = sdhci_private(host);
    err      = vmm_device_tree_regmap(dev->of_node, (virtual_addr_t *)&host->ioaddr, 0);

    if (err) {
        dev_err(dev, "fail to map registers from the device tree\n");
        goto free_sdhci;
    }

    host->irq = irq_of_parse_and_map(dev->of_node, 0);

    if (!host->irq) {
        err = VMM_ERR_NODEV;
        dev_err(dev, "fail to get IRQ from the device tree\n");
        goto free_reg;
    }

    vmm_writel(0, host->ioaddr + SDHCI_PRESENT_STATE);

    imx_data->socdata   = devid->data;
    imx_data->clock_ipg = devm_clock_get(dev, "ipg");

    if (IS_ERR(imx_data->clock_ipg)) {
        dev_err(dev, "fail to get the \"ipg\" clock\n");
        err = PTR_ERR(imx_data->clock_ipg);
        goto free_reg;
    }

    imx_data->clock_ahb = devm_clock_get(dev, "ahb");

    if (IS_ERR(imx_data->clock_ahb)) {
        dev_err(dev, "fail to get the \"ahb\" clock\n");
        err = PTR_ERR(imx_data->clock_ahb);
        goto free_reg;
    }

    imx_data->clock_per = devm_clock_get(dev, "per");

    if (IS_ERR(imx_data->clock_per)) {
        dev_err(dev, "fail to get the \"per\" clock\n");
        err = PTR_ERR(imx_data->clock_per);
        goto free_reg;
    }

    clock_prepare_enable(imx_data->clock_per);
    clock_prepare_enable(imx_data->clock_ipg);
    clock_prepare_enable(imx_data->clock_ahb);

    host->quirks = ESDHC_DEFAULT_QUIRKS | SDHCI_QUIRK_NO_HISPD_BIT | SDHCI_QUIRK_NO_ENDATTR_IN_NOPDESC | SDHCI_QUIRK_BROKEN_ADMA_ZEROLEN_DESC |
                   SDHCI_QUIRK_BROKEN_CARD_DETECTION;
    host->ops.read_l    = esdhc_readl_le;
    host->ops.read_w    = esdhc_readw_le;
    host->ops.write_l   = esdhc_writel_le;
    host->ops.write_w   = esdhc_writew_le;
    host->ops.write_b   = esdhc_writeb_le;
    host->ops.set_clock = esdhc_pltfm_set_clock;

    imx_data->pinctrl   = devm_pinctrl_get(dev);

    if (IS_ERR(imx_data->pinctrl)) {
        err = PTR_ERR(imx_data->pinctrl);
        goto disable_clock;
    }

    imx_data->pins_default = pinctrl_lookup_state(imx_data->pinctrl, PINCTRL_STATE_DEFAULT);

    if (IS_ERR(imx_data->pins_default)) {
        err = VMM_ERR_FAIL;
        dev_err(dev, "could not get default state\n");
        goto disable_clock;
    }

    host->quirks |= SDHCI_QUIRK_BROKEN_TIMEOUT_VAL;

    if (imx_data->socdata->flags & ESDHC_FLAG_ENGCM07207) {
        /* Fix errata ENGcm07207 present on i.MX25 and i.MX35 */
        host->quirks |= SDHCI_QUIRK_NO_MULTIBLOCK | SDHCI_QUIRK_BROKEN_ADMA;
    }

    /*
     * The imx6q ROM code will change the default watermark level setting
     * to something insane.  Change it back here.
     */
    if (esdhc_is_usdhc(imx_data)) {
        writel(0x08100810, host->ioaddr + ESDHC_WTMK_LVL);
        host->quirks2 |= SDHCI_QUIRK2_PRESET_VALUE_BROKEN;
    }

    if (imx_data->socdata->flags & ESDHC_FLAG_MAN_TUNING) {
        dev_warn(dev, "Manual tuning not implemented yet\n");
        /* sdhci_esdhc_ops.platform_execute_tuning = */
        /*          esdhc_executing_tuning; */
    }

    boarddata = &imx_data->boarddata;

    if (sdhci_esdhc_imx_probe_dt(dev->of_node, boarddata) < 0) {
        err = -EINVAL;
        goto disable_clock;
    }

    /* write_protect */
    if (boarddata->wp_type == ESDHC_WP_GPIO) {
        err = mmc_gpio_request_ro(host->mmc, boarddata->wp_gpio);

        if (err) {
            dev_err(dev, "failed to request write-protect gpio!\n");
            goto disable_clock;
        }

        host->mmc->caps2 |= MMC_CAP2_RO_ACTIVE_HIGH;
    }

    /* card_detect */
    switch (boarddata->cd_type) {
        case ESDHC_CD_GPIO:
            err = mmc_gpio_request_cd(host->mmc, boarddata->cd_gpio, 0);

            if (err) {
                dev_err(dev, "failed to request card-detect gpio!\n");
                goto disable_clock;
            }

            /* fall through */

        case ESDHC_CD_CONTROLLER:
            /* we have a working card_detect back */
            host->quirks &= ~SDHCI_QUIRK_BROKEN_CARD_DETECTION;
            break;

        case ESDHC_CD_PERMANENT:
            host->mmc->caps = MMC_CAP_NONREMOVABLE;
            break;

        case ESDHC_CD_NONE:
            break;
        default:
            break;
    }

    switch (boarddata->max_bus_width) {
        case 8:
            host->mmc->caps |= MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT;
            break;

        case 4:
            host->mmc->caps |= MMC_CAP_MODE_4BIT;
            break;

        case 1:
        default:
            host->quirks |= SDHCI_QUIRK_FORCE_1_BIT_DATA;
            break;
    }

    host->mmc->caps2 |= MMC_CAP2_AUTO_CMD12;

    /* sdr50 and sdr104 needs work on 1.8v signal voltage */
    if ((boarddata->support_vsel) && esdhc_is_usdhc(imx_data)) {
        imx_data->pins_100mhz = pinctrl_lookup_state(imx_data->pinctrl, ESDHC_PINCTRL_STATE_100MHZ);
        imx_data->pins_200mhz = pinctrl_lookup_state(imx_data->pinctrl, ESDHC_PINCTRL_STATE_200MHZ);

        if (IS_ERR(imx_data->pins_100mhz) || IS_ERR(imx_data->pins_200mhz)) {
            dev_warn(
                dev, "could not get ultra high speed state, "
                     "work on normal mode\n");
            /* fall back to not support uhs by specify no 1.8v quirk */
            host->quirks2 |= SDHCI_QUIRK2_NO_1_8_V;
        }
    } else {
        host->quirks2 |= SDHCI_QUIRK2_NO_1_8_V;
    }

    if (boarddata->f_max) {
        host->max_clock = boarddata->f_max;
    } else {
        host->max_clock = clock_get_rate(imx_data->clock_per);
    }

    err = sdhci_add_host(host);

    if (err) {
        goto disable_clock;
    }

    return 0;

disable_clock:
    clock_disable_unprepare(imx_data->clock_per);
    clock_disable_unprepare(imx_data->clock_ipg);
    clock_disable_unprepare(imx_data->clock_ahb);
free_reg:
    vmm_device_tree_regunmap(dev->of_node, (virtual_addr_t)host->ioaddr, 0);
free_sdhci:
    sdhci_free_host(host);
free_nothing:
    return err;
}

/**
 * @brief i.MX eSDHC 控制器移除入口
 * @details 读取中断状态判断控制器是否已失效，调用 sdhci_remove_host，
 *          随后关闭三个时钟、解除寄存器映射并释放主机。
 * @param[in] dev 平台设备
 * @return 始终返回 0
 * @note 直接从 dev->private 取主机指针，而探测流程从未设置该字段，
 *       属代码现状，本批仅登记不改。
 */
static int sdhci_esdhc_imx_remove(vmm_device_t *dev)
{
    struct sdhci_host     *host     = dev->private;
    struct pltfm_imx_data *imx_data = sdhci_private(host);
    int                    dead     = (readl(host->ioaddr + SDHCI_INT_STATUS) == 0xffffffff);

    sdhci_remove_host(host, dead);

    clock_disable_unprepare(imx_data->clock_per);
    clock_disable_unprepare(imx_data->clock_ipg);
    clock_disable_unprepare(imx_data->clock_ahb);

    vmm_device_tree_regunmap(dev->of_node, (virtual_addr_t)host->ioaddr, 0);
    sdhci_free_host(host);

    return 0;
}

static vmm_driver_t sdhci_esdhc_imx_driver = {
    .name        = "sdhci-esdhc-imx",
    .match_table = imx_esdhc_device_tree_ids,
    .probe       = sdhci_esdhc_imx_probe,
    .remove      = sdhci_esdhc_imx_remove,
};

/**
 * @brief 驱动模块初始化入口
 * @details 向设备驱动框架注册 i.MX eSDHC 平台驱动。
 * @return 注册结果
 */
static int __init sdhci_esdhc_imx_init(void)
{
    return vmm_device_driver_register_driver(&sdhci_esdhc_imx_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sdhci_esdhc_imx_exit(void)
{
    vmm_device_driver_unregister_driver(&sdhci_esdhc_imx_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
