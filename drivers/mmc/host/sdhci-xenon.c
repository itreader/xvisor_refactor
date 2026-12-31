/**
 * Copyright (c) 2018 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file sdhci-xenon.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Support for Xenon SDHC device on Marvell SOCs
 *
 * The source has been largely adapted from u-boot:
 * drivers/mmc/xenon_sdhci.c
 *
 * Driver for Marvell SOC Platform Group Xenon SDHC as a platform device
 *
 * Copyright (C) 2016 Marvell, All Rights Reserved.
 *
 * Author:  Victor Gu <xigu@marvell.com>
 * Date:    2016-8-24
 *
 * The original code is licensed under the GPL.
 */

#include <drv/clk.h>
#include <drv/mmc/sdhci.h>
#include <libs/mathlib.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>

#define MODULE_DESC                      "Marvell Xenon SDHC Driver"
#define MODULE_AUTHOR                    "Anup Patel"
#define MODULE_LICENSE                   "GPL"
#define MODULE_IPRIORITY                 (SDHCI_IPRIORITY + 1)
#define MODULE_INIT                      xenon_sdhci_driver_init
#define MODULE_EXIT                      xenon_sdhci_driver_exit

/* Register Offset of SD Host Controller SOCP self-defined register */
#define SDHC_SYS_CFG_INFO                0x0104
#define SLOT_TYPE_SDIO_SHIFT             24
#define SLOT_TYPE_EMMC_MASK              0xFF
#define SLOT_TYPE_EMMC_SHIFT             16
#define SLOT_TYPE_SD_SDIO_MMC_MASK       0xFF
#define SLOT_TYPE_SD_SDIO_MMC_SHIFT      8
#define NR_SUPPORTED_SLOT_MASK           0x7

#define SDHC_SYS_OP_CTRL                 0x0108
#define AUTO_CLKGATE_DISABLE_MASK        BIT(20)
#define SDCLK_IDLEOFF_ENABLE_SHIFT       8
#define SLOT_ENABLE_SHIFT                0

#define SDHC_SYS_EXT_OP_CTRL             0x010C
#define MASK_CMD_CONFLICT_ERROR          BIT(8)

#define SDHC_SLOT_RETUNING_REQ_CTRL      0x0144
/* retuning compatible */
#define RETUNING_COMPATIBLE              0x1

/* Xenon specific Mode Select value */
#define XENON_SDHCI_CTRL_HS200           0x5
#define XENON_SDHCI_CTRL_HS400           0x6

#define EMMC_PHY_REG_BASE                0x170
#define EMMC_PHY_TIMING_ADJUST           EMMC_PHY_REG_BASE
#define OUTPUT_QSN_PHASE_SELECT          BIT(17)
#define SAMPL_INV_QSP_PHASE_SELECT       BIT(18)
#define SAMPL_INV_QSP_PHASE_SELECT_SHIFT 18
#define EMMC_PHY_SLOW_MODE               BIT(29)
#define PHY_INITIALIZAION                BIT(31)
#define WAIT_CYCLE_BEFORE_USING_MASK     0xf
#define WAIT_CYCLE_BEFORE_USING_SHIFT    12
#define FC_SYNC_EN_DURATION_MASK         0xf
#define FC_SYNC_EN_DURATION_SHIFT        8
#define FC_SYNC_RST_EN_DURATION_MASK     0xf
#define FC_SYNC_RST_EN_DURATION_SHIFT    4
#define FC_SYNC_RST_DURATION_MASK        0xf
#define FC_SYNC_RST_DURATION_SHIFT       0

#define EMMC_PHY_FUNC_CONTROL            (EMMC_PHY_REG_BASE + 0x4)
#define DQ_ASYNC_MODE                    BIT(4)
#define DQ_DDR_MODE_SHIFT                8
#define DQ_DDR_MODE_MASK                 0xff
#define CMD_DDR_MODE                     BIT(16)

#define EMMC_PHY_PAD_CONTROL             (EMMC_PHY_REG_BASE + 0x8)
#define REC_EN_SHIFT                     24
#define REC_EN_MASK                      0xf
#define FC_DQ_RECEN                      BIT(24)
#define FC_CMD_RECEN                     BIT(25)
#define FC_QSP_RECEN                     BIT(26)
#define FC_QSN_RECEN                     BIT(27)
#define OEN_QSN                          BIT(28)
#define AUTO_RECEN_CTRL                  BIT(30)

#define EMMC_PHY_PAD_CONTROL1            (EMMC_PHY_REG_BASE + 0xc)
#define EMMC5_1_FC_QSP_PD                BIT(9)
#define EMMC5_1_FC_QSP_PU                BIT(25)
#define EMMC5_1_FC_CMD_PD                BIT(8)
#define EMMC5_1_FC_CMD_PU                BIT(24)
#define EMMC5_1_FC_DQ_PD                 0xff
#define EMMC5_1_FC_DQ_PU                 (0xff << 16)

#define SDHCI_RETUNE_EVT_INTSIG          0x00001000

/* Hyperion only have one slot 0 */
#define XENON_MMC_SLOT_ID_HYPERION       0

enum soc_pad_ctrl_type {
    SOC_PAD_SD,
    SOC_PAD_FIXED_1_8V,
};

struct xenon_sdhci_priv {
    uint8_t  timing;
    uint32_t irq;

    struct clk *clk;
    uint32_t    clock_freq;

    virtual_addr_t base;
    virtual_addr_t pad_base;

    void *pad_ctrl_reg;
    int   pad_type;
};

/**
 * @brief 初始化 Xenon SDHC 的 eMMC PHY
 *
 * @details 先在 EMMC_PHY_TIMING_ADJUST 中使能 QSP 采样反相；若当前
 *          timing 属于低速模式（SDR50/SDR25/SDR12/SD_HS/LEGACY）则
 *          额外置 SLOW_MODE。随后轮询 SDHCI_CLOCK_CONTROL 的
 *          INT_STABLE 位（最多 100 次、每次 100us），再置
 *          PHY_INITIALIZAION 并轮询该位清零，表示 PHY 初始化完成。
 *
 * @param[in] host SDHCI 主机控制器
 *
 * @return 0 表示成功；两个等待阶段超时返回 VMM_ERR_TIMEDOUT
 *
 * @note time 为 uint32_t，while(time--) 结束后必然回绕为 UINT_MAX，
 *       因此 if (time <= 0) 永不成立，两处超时判断实际失效；属代码
 *       现状，本批仅登记不改。
 */
static int xenon_mmc_phy_init(struct sdhci_host *host)
{
    struct xenon_sdhci_priv *private = sdhci_private(host);
    uint32_t clock                   = private->clock_freq;
    uint32_t time;
    uint32_t var;

    /* Enable QSP PHASE SELECT */
    var = sdhci_readl(host, EMMC_PHY_TIMING_ADJUST);
    var |= SAMPL_INV_QSP_PHASE_SELECT;

    if ((private->timing == MMC_TIMING_UHS_SDR50) || (private->timing == MMC_TIMING_UHS_SDR25) || (private->timing == MMC_TIMING_UHS_SDR12) ||
        (private->timing == MMC_TIMING_SD_HS) || (private->timing == MMC_TIMING_LEGACY)) {
        var |= EMMC_PHY_SLOW_MODE;
    }

    sdhci_writel(host, var, EMMC_PHY_TIMING_ADJUST);

    /* Poll for host MMC PHY clock init to be stable */
    /* Wait up to 10ms */
    time = 100;

    while (time--) {
        var = sdhci_readl(host, SDHCI_CLOCK_CONTROL);

        if (var & SDHCI_CLOCK_INT_STABLE) {
            break;
        }

        vmm_udelay(100);
    }

    if (time <= 0) {
        vmm_lerror(host->hw_name, "Failed to enable MMC internal clock in time\n");
        return VMM_ERR_TIMEDOUT;
    }

    /* Init PHY */
    var = sdhci_readl(host, EMMC_PHY_TIMING_ADJUST);
    var |= PHY_INITIALIZAION;
    sdhci_writel(host, var, EMMC_PHY_TIMING_ADJUST);

    if (clock == 0) {
        /* Use the possibly slowest bus frequency value */
        clock = 100000;
    }

    /* Poll for host eMMC PHY init to complete */
    /* Wait up to 10ms */
    time = 100;

    while (time--) {
        var = sdhci_readl(host, EMMC_PHY_TIMING_ADJUST);
        var &= PHY_INITIALIZAION;

        if (!var) {
            break;
        }

        /* wait for host eMMC PHY init to complete */
        vmm_udelay(100);
    }

    if (time <= 0) {
        vmm_lerror(host->hw_name, "Failed to init MMC PHY in time\n");
        return VMM_ERR_TIMEDOUT;
    }

    return 0;
}

#define ARMADA_3700_SOC_PAD_1_8V 0x1
#define ARMADA_3700_SOC_PAD_3_3V 0x0

/**
 * @brief 设置 Armada 3700 SoC PAD 的供电电压
 *
 * @details 依据 pad_type：固定 1.8V 的槽位把 PAD 控制寄存器写为
 *          ARMADA_3700_SOC_PAD_1_8V；普通 SD 槽位写为
 *          ARMADA_3700_SOC_PAD_3_3V。其他类型不做处理。
 *
 * @param[in] host SDHCI 主机控制器，私有数据中带 PAD 控制寄存器
 */
static void armada_3700_soc_pad_voltage_set(struct sdhci_host *host)
{
    struct xenon_sdhci_priv *private = sdhci_private(host);

    if (private->pad_type == SOC_PAD_FIXED_1_8V) {
        vmm_writel(ARMADA_3700_SOC_PAD_1_8V, private->pad_ctrl_reg);
    } else if (private->pad_type == SOC_PAD_SD) {
        vmm_writel(ARMADA_3700_SOC_PAD_3_3V, private->pad_ctrl_reg);
    }
}

/**
 * @brief 按当前 timing 重新配置 eMMC PHY
 *
 * @details 打开 PAD 控制的自动接收使能与 QSP/CMD/DQ 接收使能，配置
 *          CMD 与 DQ 上拉并关闭下拉；若 timing 属于高速档（HS400、
 *          HS200、SDR50、SDR104、DDR50、SDR25、DDR52）则使能 QSN 输出
 *          相位选择。由于修改 EMMC_PHY_FUNC_CONTROL 时 SD 时钟必须
 *          关闭，函数先清 CARD_EN、按卡是否工作在 DDR 模式设置 DQ/CMD
 *          DDR 位、再恢复 CARD_EN，最后调用 xenon_mmc_phy_init 完成
 *          PHY 初始化。
 *
 * @param[in] host SDHCI 主机控制器
 */
static void xenon_mmc_phy_set(struct sdhci_host *host)
{
    struct xenon_sdhci_priv *private = sdhci_private(host);
    uint32_t var;

    /* Setup pad, set bit[30], bit[28] and bits[26:24] */
    var = sdhci_readl(host, EMMC_PHY_PAD_CONTROL);
    var |= AUTO_RECEN_CTRL | OEN_QSN | FC_QSP_RECEN | FC_CMD_RECEN | FC_DQ_RECEN;
    sdhci_writel(host, var, EMMC_PHY_PAD_CONTROL);

    /* Set CMD and DQ Pull Up */
    var = sdhci_readl(host, EMMC_PHY_PAD_CONTROL1);
    var |= (EMMC5_1_FC_CMD_PU | EMMC5_1_FC_DQ_PU);
    var &= ~(EMMC5_1_FC_CMD_PD | EMMC5_1_FC_DQ_PD);
    sdhci_writel(host, var, EMMC_PHY_PAD_CONTROL1);

    /*
     * If timing belongs to high speed, set bit[17] of
     * EMMC_PHY_TIMING_ADJUST register
     */
    if ((private->timing == MMC_TIMING_MMC_HS400) || (private->timing == MMC_TIMING_MMC_HS200) || (private->timing == MMC_TIMING_UHS_SDR50) ||
        (private->timing == MMC_TIMING_UHS_SDR104) || (private->timing == MMC_TIMING_UHS_DDR50) || (private->timing == MMC_TIMING_UHS_SDR25) ||
        (private->timing == MMC_TIMING_MMC_DDR52)) {
        var = sdhci_readl(host, EMMC_PHY_TIMING_ADJUST);
        var |= OUTPUT_QSN_PHASE_SELECT;
        sdhci_writel(host, var, EMMC_PHY_TIMING_ADJUST);
    }

    /*
     * When setting EMMC_PHY_FUNC_CONTROL register,
     * SD clock should be disabled
     */
    var = sdhci_readl(host, SDHCI_CLOCK_CONTROL);
    var &= ~SDHCI_CLOCK_CARD_EN;
    sdhci_writew(host, var, SDHCI_CLOCK_CONTROL);

    var = sdhci_readl(host, EMMC_PHY_FUNC_CONTROL);

    if (host->mmc->card->ddr_mode) {
        var |= (DQ_DDR_MODE_MASK << DQ_DDR_MODE_SHIFT) | CMD_DDR_MODE;
    } else {
        var &= ~((DQ_DDR_MODE_MASK << DQ_DDR_MODE_SHIFT) | CMD_DDR_MODE);
    }

    sdhci_writel(host, var, EMMC_PHY_FUNC_CONTROL);

    /* Enable bus clock */
    var = sdhci_readl(host, SDHCI_CLOCK_CONTROL);
    var |= SDHCI_CLOCK_CARD_EN;
    sdhci_writew(host, var, SDHCI_CLOCK_CONTROL);

    xenon_mmc_phy_init(host);
}

/**
 * @brief 开关该槽位的自动时钟门控
 *
 * @details 自动门控由 SDHC_SYS_OP_CTRL 的 AUTO_CLKGATE_DISABLE 位反向
 *          控制：enable 为真时清除该位，否则置位。
 *
 * @param[in] host SDHCI 主机控制器
 * @param[in] enable true 表示启用自动时钟门控
 */
static void xenon_mmc_set_acg(struct sdhci_host *host, bool enable)
{
    uint32_t var;

    var = sdhci_readl(host, SDHC_SYS_OP_CTRL);

    if (enable) {
        var &= ~AUTO_CLKGATE_DISABLE_MASK;
    } else {
        var |= AUTO_CLKGATE_DISABLE_MASK;
    }

    sdhci_writel(host, var, SDHC_SYS_OP_CTRL);
}

#define SLOT_MASK(slot) BIT(slot)

/**
 * @brief 使能指定槽位
 *
 * @details 在 SDHC_SYS_OP_CTRL 中置位 SLOT_ENABLE 区域的 slot 号对应位。
 *
 * @param[in] host SDHCI 主机控制器
 * @param[in] slot 槽位编号
 */
static void xenon_mmc_enable_slot(struct sdhci_host *host, uint8_t slot)
{
    uint32_t var;

    var = sdhci_readl(host, SDHC_SYS_OP_CTRL);
    var |= SLOT_MASK(slot) << SLOT_ENABLE_SHIFT;
    sdhci_writel(host, var, SDHC_SYS_OP_CTRL);
}

/**
 * @brief 使能槽位的并行传输模式
 *
 * @details 在 SDHC_SYS_EXT_OP_CTRL 中置位 slot 对应的位。
 *
 * @param[in] host SDHCI 主机控制器
 * @param[in] slot 槽位编号
 */
static void xenon_mmc_enable_parallel_tran(struct sdhci_host *host, uint8_t slot)
{
    uint32_t var;

    var = sdhci_readl(host, SDHC_SYS_EXT_OP_CTRL);
    var |= SLOT_MASK(slot);
    sdhci_writel(host, var, SDHC_SYS_EXT_OP_CTRL);
}

/**
 * @brief 关闭槽位的重调谐（re-tuning）功能
 *
 * @details 清除 SDHC_SLOT_RETUNING_REQ_CTRL 中的 RETUNING_COMPATIBLE
 *          位，取消重调谐请求能力；再清除 SDHCI_SIGNAL_ENABLE 中的
 *          RETUNE_EVT 中断使能位，避免重调谐事件上报。slot 参数未使用。
 *
 * @param[in] host SDHCI 主机控制器
 * @param[in] slot 槽位编号（本实现未使用）
 */
static void xenon_mmc_disable_tuning(struct sdhci_host *host, uint8_t slot)
{
    uint32_t var;

    /* Clear the Re-Tuning Request functionality */
    var = sdhci_readl(host, SDHC_SLOT_RETUNING_REQ_CTRL);
    var &= ~RETUNING_COMPATIBLE;
    sdhci_writel(host, var, SDHC_SLOT_RETUNING_REQ_CTRL);

    /* Clear the Re-tuning Event Signal Enable */
    var = sdhci_readl(host, SDHCI_SIGNAL_ENABLE);
    var &= ~SDHCI_RETUNE_EVT_INTSIG;
    sdhci_writel(host, var, SDHCI_SIGNAL_ENABLE);
}

/**
 * @brief 屏蔽命令冲突错误
 *
 * @details 置位 SDHC_SYS_EXT_OP_CTRL 中的 MASK_CMD_CONFLICT_ERROR，
 *          使硬件不再上报命令冲突错误。
 *
 * @param[in] host SDHCI 主机控制器
 */
static void xenon_mask_cmd_conflict_err(struct sdhci_host *host)
{
    uint32_t reg;

    reg = sdhci_readl(host, SDHC_SYS_EXT_OP_CTRL);
    reg |= MASK_CMD_CONFLICT_ERROR;
    sdhci_writel(host, reg, SDHC_SYS_EXT_OP_CTRL);
}

/**
 * @brief set_ios 之后的平台相关收尾配置
 *
 * @details 读取电源寄存器判断是否 1.8V 供电，并据此与卡类型推导
 *          timing：SD 卡在 1.8V 下按 DDR 标志、速率是否超过 25MHz 选择
 *          DDR50/SDR25/SDR50，3.3V 下选择 LEGACY 或 SD_HS；eMMC 按 DDR
 *          标志、速率是否超过 26MHz 选择 DDR52/LEGACY/MMC_HS。更新
 *          timing 后重新配置 PHY。
 *
 * @param[in] host SDHCI 主机控制器
 */
static void xenon_sdhci_set_ios_post(struct sdhci_host *host)
{
    struct xenon_sdhci_priv *private = sdhci_private(host);
    uint32_t speed                   = host->mmc->card->tran_speed;
    int      pwr_18v                 = 0;

    if ((sdhci_readb(host, SDHCI_POWER_CONTROL) & ~SDHCI_POWER_ON) == SDHCI_POWER_180) {
        pwr_18v = 1;
    }

    /* Set timing variable according to the configured speed */
    if (IS_SD(host->mmc->card)) {
        /* SD/SDIO */
        if (pwr_18v) {
            if (host->mmc->card->ddr_mode) {
                private->timing = MMC_TIMING_UHS_DDR50;
            } else if (speed <= 25000000) {
                private->timing = MMC_TIMING_UHS_SDR25;
            } else {
                private->timing = MMC_TIMING_UHS_SDR50;
            }
        } else {
            if (speed <= 25000000) {
                private->timing = MMC_TIMING_LEGACY;
            } else {
                private->timing = MMC_TIMING_SD_HS;
            }
        }
    } else {
        /* eMMC */
        if (host->mmc->card->ddr_mode) {
            private->timing = MMC_TIMING_MMC_DDR52;
        } else if (speed <= 26000000) {
            private->timing = MMC_TIMING_LEGACY;
        } else {
            private->timing = MMC_TIMING_MMC_HS;
        }
    }

    /* Re-init the PHY */
    xenon_mmc_phy_set(host);
}

/**
 * @brief 探测并注册 Marvell Xenon SDHC 控制器
 *
 * @details 分配 host 与私有区后映射主寄存器（必需）与 PAD 寄存器
 *          （可选，失败则 pad_ctrl_reg 置空并继续）；解析中断、获取
 *          时钟与频率，设置 quirk（命令后等待、32 位 DMA 地址）与默认
 *          LEGACY timing。初始化阶段关闭自动时钟门控、使能槽位、按需
 *          设置 PAD 电压，并根据设备树 "bus-width"（8/4/1）补充位宽
 *          能力，非法值直接失败。注册 host 成功后再开启并行传输、关闭
 *          重调谐、恢复自动时钟门控并屏蔽命令冲突错误。
 *
 * @param[in] dev 匹配 xenon 兼容串的设备
 *
 * @return VMM_OK 表示成功；内存、映射、中断、时钟、bus-width 或注册
 *         失败时返回相应错误码
 */
static int xenon_sdhci_driver_probe(vmm_device_t *dev)
{
    int                rc;
    uint32_t           tmp;
    struct sdhci_host *host;
    struct xenon_sdhci_priv *private;

    host = sdhci_alloc_host(dev, sizeof(struct xenon_sdhci_private));

    if (!host) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    private = sdhci_private(host);

    rc      = vmm_device_tree_request_regmap(dev->of_node, &private->base, 0, "XENON SDHCI");

    if (rc) {
        goto free_host;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &private->pad_base, 1, "XENON SDHCI PAD");

    if (!rc) {
        private->pad_ctrl_reg = (void *)private->pad_base;
    } else {
        private->pad_ctrl_reg = NULL;
        rc                    = VMM_OK;
    }

    private->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!private->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    private->clk = clock_get(dev, NULL);

    if (VMM_IS_ERR_OR_NULL(private->clk)) {
        rc = VMM_PTR_ERR(private->clk);
        goto free_reg;
    }

    private->clock_freq = clock_get_rate(private->clk);

    /* Set name, irq, and register base */
    host->hw_name       = dev->name;
    host->irq           = (private->irq) ? private->irq : -1;
    host->ioaddr        = (void *)private->base;

    /* Set quirks */
    host->quirks        = SDHCI_QUIRK_WAIT_SEND_CMD | SDHCI_QUIRK_32BIT_DMA_ADDR;

    /* Set default timing */
    private->timing     = MMC_TIMING_LEGACY;

    /* Disable auto clock gating during init */
    xenon_mmc_set_acg(host, false);

    /* Enable slot */
    xenon_mmc_enable_slot(host, XENON_MMC_SLOT_ID_HYPERION);

    /*
     * Set default power on SoC PHY PAD register (currently only
     * available on the Armada 3700)
     */
    if (private->pad_ctrl_reg) {
        armada_3700_soc_pad_voltage_set(host);
    }

    /* Set MMC capabilities of SDHCI host */
    host->mmc_caps = MMC_CAP_MODE_HS | MMC_CAP_MODE_HS_52MHz | MMC_CAP_MODE_DDR_52MHz;
    rc             = vmm_device_tree_read_u32(dev->of_node, "bus-width", &tmp);

    if (rc) {
        goto free_clock;
    }

    switch (tmp) {
        case 8:
            host->mmc_caps |= MMC_CAP_MODE_8BIT;
            break;

        case 4:
            host->mmc_caps |= MMC_CAP_MODE_4BIT;
            break;

        case 1:
            break;

        default:
            vmm_lerror(host->hw_name, "Invalid \"bus-width\" value\n");
            rc = VMM_ERR_INVALID;
            goto free_clock;
    };

    /* Set ops */
    host->ops.set_ios_post = xenon_sdhci_set_ios_post;

    /* Set max clock */
    host->max_clock        = private->clock_freq;

    /* Register SDHCI host */
    rc                     = sdhci_add_host(host);

    if (rc) {
        goto free_clock;
    }

    dev->private = host;

    /* Enable parallel transfer */
    xenon_mmc_enable_parallel_tran(host, XENON_MMC_SLOT_ID_HYPERION);

    /* Disable tuning functionality of this slot */
    xenon_mmc_disable_tuning(host, XENON_MMC_SLOT_ID_HYPERION);

    /* Enable auto clock gating after init */
    xenon_mmc_set_acg(host, TRUE);

    xenon_mask_cmd_conflict_err(host);

    return VMM_OK;

free_clock:
    clock_put(private->clk);
free_reg:

    if (private->pad_ctrl_reg) {
        vmm_device_tree_regunmap_release(dev->of_node, private->pad_base, 1);
    }

    vmm_device_tree_regunmap_release(dev->of_node, private->base, 0);
free_host:
    sdhci_free_host(host);
free_nothing:
    return rc;
}

/**
 * @brief 卸载 Marvell Xenon SDHC 控制器
 *
 * @details host 或私有数据为空时返回 VMM_ERR_NODEV；否则移除主机、
 *          释放时钟、按需释放 PAD 与主寄存器映射并释放 host 内存，
 *          最后清空 dev->private。
 *
 * @param[in] dev 已绑定的设备
 *
 * @return VMM_OK 表示成功，VMM_ERR_NODEV 表示设备未正确初始化
 */
static int xenon_sdhci_driver_remove(vmm_device_t *dev)
{
    struct sdhci_host *host          = dev->private;
    struct xenon_sdhci_priv *private = sdhci_private(host);

    if (!host || !private) {
        return VMM_ERR_NODEV;
    }

    sdhci_remove_host(host, 1);

    clock_put(private->clk);

    if (private->pad_ctrl_reg) {
        vmm_device_tree_regunmap_release(dev->of_node, private->pad_base, 1);
    }

    vmm_device_tree_regunmap_release(dev->of_node, private->base, 0);

    sdhci_free_host(host);

    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid xenon_sdhci_devid_table[] = {
    {
     .compatible = "marvell,armada-ap806-sdhci",
     },
    {
     .compatible = "marvell,armada-cp110-sdhci",
     },
    {
     .compatible = "marvell,armada-3700-sdhci",
     },
    {/* end of list */},
};

static vmm_driver_t xenon_sdhci_driver = {
    .name        = "xenon_sdhci",
    .match_table = xenon_sdhci_devid_table,
    .probe       = xenon_sdhci_driver_probe,
    .remove      = xenon_sdhci_driver_remove,
};

/**
 * @brief 驱动模块初始化入口
 *
 * @details 向设备模型注册 xenon_sdhci_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */
static int __init xenon_sdhci_driver_init(void)
{
    return vmm_device_driver_register_driver(&xenon_sdhci_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit xenon_sdhci_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&xenon_sdhci_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
