/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file dwc2.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Designware USB2.0 host controller driver.
 *
 * This source is largely adapted from u-boot sources:
 * <u-boot>/drivers/usb/host/dwc2.c
 *
 * Copyright (C) 2012 Oleksandr Tymoshenko <gonzo@freebsd.org>
 * Copyright (C) 2014 Marek Vasut <marex@denx.de>
 *
 * SPDX-License-Identifier:     GPL-2.0+
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_completion.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_irq.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_platform.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_workqueue.h>

#include <drv/usb/ch11.h>
#include <drv/usb/hcd.h>
#include <drv/usb/roothubdesc.h>

#include "dwc2.h"

#undef DEBUG

#if defined(DEBUG)
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define MODULE_DESC          "Designware USB2.0 HCD Driver"
#define MODULE_AUTHOR        "Anup Patel"
#define MODULE_LICENSE       "GPL"
#define MODULE_IPRIORITY     (USB_CORE_IPRIORITY + 1)
#define MODULE_INIT          dwc2_driver_init
#define MODULE_EXIT          dwc2_driver_exit

#define DWC2_STATUS_BUF_SIZE 64
#define DWC2_DATA_BUF_SIZE   (64 * 1024)
#define DWC2_MAX_DEVICE      16
#define DWC2_MAX_ENDPOINT    16

/**
 * @brief DWC2 控制器可配置参数集
 *
 * @details 描述 OTG 能力与版本、DMA 使能与突发长度、最大工作速度、动态 FIFO
 *      使能以及 Rx/非周期 Tx/周期 Tx 三个 FIFO 的深度（单位为 4 字节字）、
 *      最大传输长度与最大包数、主机通道数、PHY 类型与 UTMI+/ULPI 细节、VBUS
 *      与 I2C 选项、TS Dline 脉冲、HFIR 动态重载、GAHBCFG 覆盖值、微帧调度、
 *      IC_USB 能力以及 DMA 地址偏移。任一取值为 -1 或越界时表示“读硬件或
 *      采用内建默认值”。
 *
 * @note 所有成员均为 int（bool 例外），因为参数批量赋值逻辑依赖该布局。
 */
struct dwc2_core_params {
    /*
     * Don't add any non-int members here, this will break
     * dwc2_set_all_params!
     */
    int      otg_cap;
    int      otg_ver;
    int      dma_enable;
    int      dma_desc_enable;
    int      dma_burst_size;
    int      speed;
    int      enable_dynamic_fifo;
    int      en_multiple_tx_fifo;
    int      host_rx_fifo_size;
    int      host_nperio_tx_fifo_size;
    int      host_perio_tx_fifo_size;
    int      max_transfer_size;
    int      max_packet_count;
    int      host_channels;
    int      phy_type;
    int      phy_utmi_width;
    int      phy_ulpi_ddr;
    int      phy_ulpi_ext_vbus;
    bool     oc_disable;
    int      i2c_enable;
    int      ulpi_fs_ls;
    int      host_support_fs_ls_low_power;
    int      host_ls_low_power_phy_clock;
    int      ts_dline;
    int      reload_ctl;
    int      ahbcfg;
    int      uframe_sched;
    int      ic_usb_cap;
    uint32_t dma_offset;
};

struct dwc2_hc {
    int                  index;
    struct dwc2_control *dwc2;
    struct dwc2_hc_regs *regs;
    struct urb          *urb_int;
    double_list_t        urb_pending_list;
    uint8_t             *status_buffer;
};

struct dwc2_control {
    struct usb_hcd                *hcd;
    const struct dwc2_core_params *params;
    struct dwc2_core_regs         *regs;
    uint32_t                       irq;
    uint32_t                       rh_devnum;

    uint8_t in_data_toggle[DWC2_MAX_DEVICE][DWC2_MAX_ENDPOINT];
    uint8_t out_data_toggle[DWC2_MAX_DEVICE][DWC2_MAX_ENDPOINT];

    vmm_spinlock_t host_regs_lock;

    vmm_completion_t worker_urb_pending;
    vmm_completion_t worker_irq_wait;
    vmm_thread_t    *worker_thread;

    uint32_t hc_count;

    vmm_spinlock_t hcs_lock;
    DECLARE_BITMAP(hcs_int_bmap, 16);
    struct dwc2_hc hcs[16];
};

/**
 * @brief 轮询寄存器直到指定位达到期望状态
 *
 * @details 最多循环 1000000 次，每次读寄存器并按需取反：set 为 true 时要求
 *      (val & mask) == mask，为 false 时要求对应位全为 0。每次检查失败后
 *      vmm_udelay(1) 等待 1 微秒，因此总超时约为 1 秒。
 *
 * @param[in] reg 寄存器地址。
 * @param[in] mask 关注的位掩码。
 * @param[in] set true 表示等待置位，false 表示等待清零。
 *
 * @return 0 表示条件满足；超时返回 VMM_ERR_TIMEDOUT。
 */

static int wait_for_bit(void *reg, const uint32_t mask, bool set)
{
    uint32_t timeout = 1000000;
    uint32_t val;

    while (--timeout) {
        val = vmm_readl(reg);

        if (!set) {
            val = ~val;
        }

        if ((val & mask) == mask) {
            return 0;
        }

        vmm_udelay(1);
    }

    return VMM_ERR_TIMEDOUT;
}

/**
 * @brief 按 PHY 类型配置 HCFG 的 FSLSPclkSel 字段
 *
 * @details 全速 PHY（phy_type 为 0）选 48MHz；高速 PHY 选 30/60MHz。若启用
 *      ulpi_fs_ls 且硬件配置显示 HS PHY 为 ULPI、FS PHY 为全速，则改用
 *      48MHz。结果经清位-置位方式写入 HCFG.FSLSPclksel。
 *
 * @param[in,out] dwc2 控制器实例，使用其参数与寄存器基址。
 */
static void dwc2_init_fslspclksel(struct dwc2_control *dwc2)
{
    uint32_t phyclk;

    if (dwc2->params->phy_type == 0) {
        phyclk = DWC2_HCFG_FSLSPCLKSEL_48_MHZ; /* Full speed PHY */
    } else {
        /* High speed PHY running at full speed or high speed */
        phyclk = DWC2_HCFG_FSLSPCLKSEL_30_60_MHZ;
    }

    if (dwc2->params->ulpi_fs_ls) {
        uint32_t ghwcfg2 = vmm_readl(&dwc2->regs->ghwcfg2);
        uint32_t hval    = (ghwcfg2 & DWC2_HWCFG2_HS_PHY_TYPE_MASK) >> DWC2_HWCFG2_HS_PHY_TYPE_OFFSET;
        uint32_t fval    = (ghwcfg2 & DWC2_HWCFG2_FS_PHY_TYPE_MASK) >> DWC2_HWCFG2_FS_PHY_TYPE_OFFSET;

        if (hval == 2 && fval == 1) {
            phyclk = DWC2_HCFG_FSLSPCLKSEL_48_MHZ; /* Full speed PHY */
        }
    }

    vmm_clrsetbits_le32(&dwc2->regs->host_regs.hcfg, DWC2_HCFG_FSLSPCLKSEL_MASK, phyclk << DWC2_HCFG_FSLSPCLKSEL_OFFSET);
}

/**
 * @brief 冲刷一个或全部发送 FIFO
 *
 * @details 置位 GRSTCTL.TxFFlsh 并写入目标 FIFO 号，然后等待该位自动清零；
 *      超时只打印提示，随后固定延时 10 微秒等待 3 个 PHY 时钟。
 *
 * @param[in,out] dwc2 控制器实例。
 * @param[in] num FIFO 编号，0x10 表示全部 Tx FIFO。
 */
static void dwc2_flush_tx_fifo(struct dwc2_control *dwc2, const int num)
{
    int ret;

    vmm_writel(DWC2_GRSTCTL_TXFFLSH | (num << DWC2_GRSTCTL_TXFNUM_OFFSET), &dwc2->regs->grstctl);
    ret = wait_for_bit(&dwc2->regs->grstctl, DWC2_GRSTCTL_TXFFLSH, 0);

    if (ret) {
        vmm_printf("%s: Timeout!\n", __func__);
    }

    /* Wait for 3 PHY Clocks */
    vmm_usleep(10);
}

/**
 * @brief 冲刷接收 FIFO
 *
 * @details 置位 GRSTCTL.RxFFlsh 后等待硬件清零，超时只打印提示，最后延时
 *      10 微秒等待 3 个 PHY 时钟。
 *
 * @param[in,out] dwc2 控制器实例。
 */
static void dwc2_flush_rx_fifo(struct dwc2_control *dwc2)
{
    int ret;

    vmm_writel(DWC2_GRSTCTL_RXFFLSH, &dwc2->regs->grstctl);
    ret = wait_for_bit(&dwc2->regs->grstctl, DWC2_GRSTCTL_RXFFLSH, 0);

    if (ret) {
        vmm_printf("%s: Timeout!\n", __func__);
    }

    /* Wait for 3 PHY Clocks */
    vmm_usleep(10);
}

/**
 * @brief 对 DWC2 内核做软复位
 *
 * @details 先等待 GRSTCTL.AHBIdle 置位（AHB 主控空闲），再写 CSFTRST 触发
 *      软复位并等待其清零。两次等待超时都只打印提示、继续执行，最后固定
 *      睡眠 100 毫秒让内核退出复位；注释强调这段长延时对保持主机模式必不
 *      可少。
 *
 * @param[in,out] dwc2 控制器实例，复位会清除其内部状态机。
 */
static void dwc2_core_reset(struct dwc2_control *dwc2)
{
    int rc;

    /* Wait for AHB master IDLE state. */
    rc = wait_for_bit(&dwc2->regs->grstctl, DWC2_GRSTCTL_AHBIDLE, 1);

    if (rc == VMM_ERR_TIMEDOUT) {
        vmm_printf("%s: Timeout!\n", __func__);
    }

    /* Core Soft Reset */
    vmm_writel(DWC2_GRSTCTL_CSFTRST, &dwc2->regs->grstctl);
    rc = wait_for_bit(&dwc2->regs->grstctl, DWC2_GRSTCTL_CSFTRST, 0);

    if (rc == VMM_ERR_TIMEDOUT) {
        vmm_printf("%s: Timeout!\n", __func__);
    }

    /*
     * Wait for core to come out of reset.
     * NOTE: This long sleep is _very_ important, otherwise the
     * core will not stay in host mode after a connector ID change!
     */
    vmm_msleep(100);
}

/**
 * @brief 读取硬件支持的主机通道数
 *
 * @details 从 GHWCFG2.NumHostChan 字段取值并加 1（该字段编码为“通道数-1”）。
 *
 * @param[in] dwc2 控制器实例。
 *
 * @return 主机通道数量。
 */

static uint32_t dwc2_hc_count(struct dwc2_control *dwc2)
{
    uint32_t num_channels;

    num_channels = vmm_readl(&dwc2->regs->ghwcfg2);
    num_channels &= DWC2_HWCFG2_NUM_HOST_CHAN_MASK;
    num_channels >>= DWC2_HWCFG2_NUM_HOST_CHAN_OFFSET;
    num_channels += 1;

    return num_channels;
}

/**
 * @brief 把控制器初始化为主机模式
 *
 * @details 先重启 PHY 时钟并初始化 FSLSPclkSel；全速模式置 HCFG.FSLSSupp；
 *      在硬件支持动态 FIFO 时按参数写入 Rx、非周期 Tx、周期 Tx 的深度与起始
 *      地址；清除 GOTGCTL 的 HNP 使能，冲刷全部 Tx/Rx FIFO；随后对所有通道
 *      先置 CHDIS 再置 CHDIS|CHEN 并等待 CHEN 清零，把通道停到已知状态；最后
 *      若当前处于主机模式且端口未上电，则置 HPRT0.PrtPwr 给下游供电。
 *
 * @param[in,out] dwc2 控制器实例。
 */
static void dwc2_core_host_init(struct dwc2_control *dwc2)
{
    int      i, ret, num_channels;
    uint32_t nptxfifosize = 0, ptxfifosize = 0, hprt0 = 0;

    /* Restart the Phy Clock */
    vmm_writel(0, &dwc2->regs->pcgcctl);

    /* Initialize Host Configuration Register */
    dwc2_init_fslspclksel(dwc2);

    if (dwc2->params->speed == 1) {
        vmm_setbits_le32(&dwc2->regs->host_regs.hcfg, DWC2_HCFG_FSLSSUPP);
    }

    /* Configure data FIFO sizes */
    if (dwc2->params->enable_dynamic_fifo && (vmm_readl(&dwc2->regs->ghwcfg2) & DWC2_HWCFG2_DYNAMIC_FIFO)) {
        /* Rx FIFO */
        vmm_writel(dwc2->params->host_rx_fifo_size, &dwc2->regs->grxfsiz);

        /* Non-periodic Tx FIFO */
        nptxfifosize |= dwc2->params->host_nperio_tx_fifo_size << DWC2_FIFOSIZE_DEPTH_OFFSET;
        nptxfifosize |= dwc2->params->host_rx_fifo_size << DWC2_FIFOSIZE_STARTADDR_OFFSET;
        vmm_writel(nptxfifosize, &dwc2->regs->gnptxfsiz);

        /* Periodic Tx FIFO */
        ptxfifosize |= dwc2->params->host_perio_tx_fifo_size << DWC2_FIFOSIZE_DEPTH_OFFSET;
        ptxfifosize |= (dwc2->params->host_rx_fifo_size + dwc2->params->host_nperio_tx_fifo_size) << DWC2_FIFOSIZE_STARTADDR_OFFSET;
        vmm_writel(ptxfifosize, &dwc2->regs->hptxfsiz);
    }

    /* Clear Host Set HNP Enable in the OTG Control Register */
    vmm_clrbits_le32(&dwc2->regs->gotgctl, DWC2_GOTGCTL_HSTSETHNPEN);

    /* Make sure the FIFOs are flushed. */
    dwc2_flush_tx_fifo(dwc2, 0x10); /* All Tx FIFOs */
    dwc2_flush_rx_fifo(dwc2);

    /* Flush out any leftover queued requests. */
    num_channels = vmm_readl(&dwc2->regs->ghwcfg2);
    num_channels &= DWC2_HWCFG2_NUM_HOST_CHAN_MASK;
    num_channels >>= DWC2_HWCFG2_NUM_HOST_CHAN_OFFSET;
    num_channels += 1;

    for (i = 0; i < num_channels; i++) {
        vmm_clrsetbits_le32(&dwc2->regs->hc_regs[i].hcchar, DWC2_HCCHAR_CHEN | DWC2_HCCHAR_EPDIR, DWC2_HCCHAR_CHDIS);
    }

    /* Halt all channels to put them into a known state. */
    for (i = 0; i < num_channels; i++) {
        vmm_clrsetbits_le32(&dwc2->regs->hc_regs[i].hcchar, DWC2_HCCHAR_EPDIR, DWC2_HCCHAR_CHEN | DWC2_HCCHAR_CHDIS);
        ret = wait_for_bit(&dwc2->regs->hc_regs[i].hcchar, DWC2_HCCHAR_CHEN, 0);

        if (ret) {
            vmm_printf("%s: Timeout!\n", __func__);
        }
    }

    /* Turn on the vbus power. */
    if (vmm_readl(&dwc2->regs->gintsts) & DWC2_GINTSTS_CURMODE_HOST) {
        hprt0 = vmm_readl(&dwc2->regs->hprt0);
        hprt0 &= ~(DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET);
        hprt0 &= ~(DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG);

        if (!(hprt0 & DWC2_HPRT0_PRTPWR)) {
            hprt0 |= DWC2_HPRT0_PRTPWR;
            vmm_writel(hprt0, &dwc2->regs->hprt0);
        }
    }
}

/**
 * @brief 完成 DWC2 内核的通用初始化
 *
 * @details 先按参数改写 GUSBCFG 的 ULPI 外部 VBUS、指示器透传与 TS Dline
 *      脉冲位，然后软复位。全速 PHY 模式走专门序列：置 PHYsSel、再次复位、
 *      必要时配置 FSLSPclkSel 与 I2C 接口；其余模式选择 ULPI/UTMI+ 接口、
 *      UTMI 位宽或 ULPI DDR，写回后再次复位。随后配置 ULPI FS/LS 位，按
 *      GHWCFG2 的架构类型（Slave、外部 DMA、内部 DMA）计算 GAHBCFG 的突发
 *      长度并按需使能 DMA，最后置 HNP/SRP 能力与可选 IC_USB 能力。
 *
 * @param[in,out] dwc2 控制器实例。
 */
static void dwc2_core_init(struct dwc2_control *dwc2)
{
    uint32_t ahbcfg = 0, usbcfg = 0;
    uint8_t  brst_sz = dwc2->params->dma_burst_size;

    /* Common Initialization */
    usbcfg           = vmm_readl(&dwc2->regs->gusbcfg);

    /* Program the ULPI External VBUS bit if needed */
    if (dwc2->params->phy_ulpi_ext_vbus) {
        usbcfg |= DWC2_GUSBCFG_ULPI_EXT_VBUS_DRV;

        if (!dwc2->params->oc_disable) {
            usbcfg |= DWC2_GUSBCFG_ULPI_INT_VBUS_INDICATOR | DWC2_GUSBCFG_INDICATOR_PASSTHROUGH;
        }
    } else {
        usbcfg &= ~DWC2_GUSBCFG_ULPI_EXT_VBUS_DRV;
    }

    /* Set external TS Dline pulsing */
    if (dwc2->params->ts_dline) {
        usbcfg |= DWC2_GUSBCFG_TERM_SEL_DL_PULSE;
    } else {
        usbcfg &= ~DWC2_GUSBCFG_TERM_SEL_DL_PULSE;
    }

    vmm_writel(usbcfg, &dwc2->regs->gusbcfg);

    /* Reset the Controller */
    dwc2_core_reset(dwc2);

    /*
     * This programming sequence needs to happen in FS mode before
     * any other programming occurs
     */
    if ((dwc2->params->speed == 1) && (dwc2->params->phy_type == 0)) {
        /* If FS mode with FS PHY */
        vmm_setbits_le32(&dwc2->regs->gusbcfg, DWC2_GUSBCFG_PHYSEL);

        /* Reset after a PHY select */
        dwc2_core_reset(dwc2);

        /*
         * Program DCFG.DevSpd or HCFG.FSLSPclkSel to 48Mhz in FS.
         * Also do this on HNP Dev/Host mode switches (done in
         * dev_init and host_init).
         */
        if (vmm_readl(&dwc2->regs->gintsts) & DWC2_GINTSTS_CURMODE_HOST) {
            dwc2_init_fslspclksel(dwc2);
        }

        if (dwc2->params->i2c_enable) {
            /* Program GUSBCFG.OtgUtmifsSel to I2C */
            vmm_setbits_le32(&dwc2->regs->gusbcfg, DWC2_GUSBCFG_OTGUTMIFSSEL);

            /* Program GI2CCTL.I2CEn */
            vmm_clrsetbits_le32(&dwc2->regs->gi2cctl, DWC2_GI2CCTL_I2CEN | DWC2_GI2CCTL_I2CDEVADDR_MASK, 1 << DWC2_GI2CCTL_I2CDEVADDR_OFFSET);
            vmm_setbits_le32(&dwc2->regs->gi2cctl, DWC2_GI2CCTL_I2CEN);
        }
    } else {
        /* High speed PHY. */

        /*
         * HS PHY parameters. These parameters are preserved during
         * soft reset so only program the first time. Do a soft reset
         * immediately after setting phyif.
         */
        usbcfg &= ~(DWC2_GUSBCFG_ULPI_UTMI_SEL | DWC2_GUSBCFG_PHYIF);
        usbcfg |= dwc2->params->phy_type << DWC2_GUSBCFG_ULPI_UTMI_SEL_OFFSET;

        if (usbcfg & DWC2_GUSBCFG_ULPI_UTMI_SEL) {
            /* ULPI interface */
            if (dwc2->params->phy_ulpi_ddr) {
                usbcfg |= DWC2_GUSBCFG_DDRSEL;
            } else {
                usbcfg &= ~DWC2_GUSBCFG_DDRSEL;
            }
        } else {
            /* UTMI+ interface */
            if (dwc2->params->phy_utmi_width == 16) {
                usbcfg |= DWC2_GUSBCFG_PHYIF;
            }
        }

        vmm_writel(usbcfg, &dwc2->regs->gusbcfg);

        /* Reset after setting the PHY parameters */
        dwc2_core_reset(dwc2);
    }

    usbcfg = vmm_readl(&dwc2->regs->gusbcfg);
    usbcfg &= ~(DWC2_GUSBCFG_ULPI_FSLS | DWC2_GUSBCFG_ULPI_CLK_SUS_M);

    if (dwc2->params->ulpi_fs_ls) {
        uint32_t ghwcfg2 = vmm_readl(&dwc2->regs->ghwcfg2);
        uint32_t hval    = (ghwcfg2 & DWC2_HWCFG2_HS_PHY_TYPE_MASK) >> DWC2_HWCFG2_HS_PHY_TYPE_OFFSET;
        uint32_t fval    = (ghwcfg2 & DWC2_HWCFG2_FS_PHY_TYPE_MASK) >> DWC2_HWCFG2_FS_PHY_TYPE_OFFSET;

        if (hval == 2 && fval == 1) {
            usbcfg |= DWC2_GUSBCFG_ULPI_FSLS;
            usbcfg |= DWC2_GUSBCFG_ULPI_CLK_SUS_M;
        }
    }

    vmm_writel(usbcfg, &dwc2->regs->gusbcfg);

    /* Program the GAHBCFG Register. */
    switch (vmm_readl(&dwc2->regs->ghwcfg2) & DWC2_HWCFG2_ARCHITECTURE_MASK) {
        case DWC2_HWCFG2_ARCHITECTURE_SLAVE_ONLY:
            break;

        case DWC2_HWCFG2_ARCHITECTURE_EXT_DMA:
            while (brst_sz > 1) {
                ahbcfg |= ahbcfg + (1 << DWC2_GAHBCFG_HBURSTLEN_OFFSET);
                ahbcfg &= DWC2_GAHBCFG_HBURSTLEN_MASK;
                brst_sz >>= 1;
            }

            if (dwc2->params->dma_enable) {
                ahbcfg |= DWC2_GAHBCFG_DMAENABLE;
            }

            break;

        case DWC2_HWCFG2_ARCHITECTURE_INT_DMA:
            ahbcfg |= DWC2_GAHBCFG_HBURSTLEN_INCR4;

            if (dwc2->params->dma_enable) {
                ahbcfg |= DWC2_GAHBCFG_DMAENABLE;
            }

            break;
        default:
            break;
    }

    vmm_writel(ahbcfg, &dwc2->regs->gahbcfg);

    /* Program the GUSBCFG register for HNP/SRP. */
    vmm_setbits_le32(&dwc2->regs->gusbcfg, DWC2_GUSBCFG_HNPCAP | DWC2_GUSBCFG_SRPCAP);

    if (dwc2->params->ic_usb_cap) {
        vmm_setbits_le32(&dwc2->regs->gusbcfg, DWC2_GUSBCFG_IC_USB_CAP);
    }
}

/**
 * @brief 按端点特性初始化一个主机通道
 *
 * @details 把设备地址、端点号、方向、端点类型与最大包长拼进 HCCHAR，低速
 *      设备额外置 LSPdDev 位，写回 HCCHAR 后把 HCSPLT 清零（默认不做
 *      SPLIT 事务）。
 *
 * @param[in,out] hc_regs 目标通道寄存器组。
 * @param[in] dev_addr USB 设备地址。
 * @param[in] ep_num 端点号。
 * @param[in] ep_is_in 非 0 表示 IN 方向。
 * @param[in] ep_type DWC2_HCCHAR_EPTYPE_* 端点类型。
 * @param[in] max_packet 端点最大包长。
 * @param[in] speed 设备速度，USB_SPEED_LOW 时置低速标志。
 */
static void dwc2_hc_init(
    struct dwc2_hc_regs *hc_regs, uint8_t dev_addr, uint8_t ep_num, uint8_t ep_is_in, uint8_t ep_type, uint16_t max_packet, int speed)
{
    uint32_t hcchar = (dev_addr << DWC2_HCCHAR_DEVADDR_OFFSET) | (ep_num << DWC2_HCCHAR_EPNUM_OFFSET) | (ep_is_in << DWC2_HCCHAR_EPDIR_OFFSET) |
                      (ep_type << DWC2_HCCHAR_EPTYPE_OFFSET) | (max_packet << DWC2_HCCHAR_MPS_OFFSET);

    if (speed == USB_SPEED_LOW) {
        hcchar |= DWC2_HCCHAR_LSPDDEV;
    }

    /*
     * Program the HCCHARn register with the endpoint characteristics
     * for the current transfer.
     */
    vmm_writel(hcchar, &hc_regs->hcchar);

    /* Program the HCSPLIT register for SPLITs */
    vmm_writel(0, &hc_regs->hcsplt);
}

/**
 * @brief 为高速 hub 后的全速/低速设备配置 SPLIT 事务
 *
 * @details 在 HCSPLT 中使能 SPLT，并填入 hub 设备地址与 hub 端口号，使后续
 *      传输经由该 hub 做 split。
 *
 * @param[in,out] hc_regs 目标通道寄存器组。
 * @param[in] hub_devnum 高速 hub 的设备地址。
 * @param[in] hub_port 设备所接的 hub 端口号。
 */

static void dwc2_hc_init_split(struct dwc2_hc_regs *hc_regs, uint8_t hub_devnum, uint8_t hub_port)
{
    uint32_t hcsplt = 0;

    hcsplt          = DWC2_HCSPLT_SPLTENA;
    hcsplt |= hub_devnum << DWC2_HCSPLT_HUBADDR_OFFSET;
    hcsplt |= hub_port << DWC2_HCSPLT_PRTADDR_OFFSET;

    /* Program the HCSPLIT register for SPLITs */
    vmm_writel(hcsplt, &hc_regs->hcsplt);
}

/*
 * DWC2 to USB API interface
 */

/**
 * @brief 模拟根 hub 的 GET_STATUS 请求
 *
 * @details 按接收者返回不同内容：设备返回 2 字节的 1；接口与端点返回 2 字节
 *      的 0；类请求（接收者为其他）返回 4 字节的 0；“其他+类”组合则从 HPRT0
 *      解析端口状态与变化位（连接、使能、挂起、过流、复位、上电），并恒置
 *      USB_PORT_STAT_HIGH_SPEED，把变化位放在高 16 位。实际长度取数据长度与
 *      缓冲区长度的较小值。
 *
 * @param[in] dwc2 控制器实例。
 * @param[in,out] u 根 hub 的控制 URB，输出 actual_length。
 * @param[in] cmd 已解析的控制请求。
 *
 * @return VMM_OK 表示应答完成；不支持的接收者返回 VMM_ERR_NOTAVAIL。
 */
static int dwc2_rh_msg_in_status(struct dwc2_control *dwc2, struct urb *u, struct usb_ctrlrequest *cmd)
{
    int      len = 0, rc = VMM_OK;
    uint32_t hprt0 = 0, port_status = 0, port_change = 0;
    void    *buffer     = u->transfer_buffer;
    int      buffer_len = u->transfer_buffer_length;

    switch (cmd->bRequestType & ~USB_DIR_IN) {
        case 0:
            *(uint16_t *)buffer = vmm_cpu_to_le16(1);
            len                 = 2;
            break;

        case USB_RECIP_INTERFACE:
        case USB_RECIP_ENDPOINT:
            *(uint16_t *)buffer = vmm_cpu_to_le16(0);
            len                 = 2;
            break;

        case USB_TYPE_CLASS:
            *(uint32_t *)buffer = vmm_cpu_to_le32(0);
            len                 = 4;
            break;

        case USB_RECIP_OTHER | USB_TYPE_CLASS:
            hprt0 = vmm_readl(&dwc2->regs->hprt0);

            if (hprt0 & DWC2_HPRT0_PRTCONNSTS) {
                port_status |= USB_PORT_STAT_CONNECTION;
            }

            if (hprt0 & DWC2_HPRT0_PRTENA) {
                port_status |= USB_PORT_STAT_ENABLE;
            }

            if (hprt0 & DWC2_HPRT0_PRTSUSP) {
                port_status |= USB_PORT_STAT_SUSPEND;
            }

            if (hprt0 & DWC2_HPRT0_PRTOVRCURRACT) {
                port_status |= USB_PORT_STAT_OVERCURRENT;
            }

            if (hprt0 & DWC2_HPRT0_PRTRST) {
                port_status |= USB_PORT_STAT_RESET;
            }

            if (hprt0 & DWC2_HPRT0_PRTPWR) {
                port_status |= USB_PORT_STAT_POWER;
            }

            port_status |= USB_PORT_STAT_HIGH_SPEED;

            if (hprt0 & DWC2_HPRT0_PRTENCHNG) {
                port_change |= USB_PORT_STAT_C_ENABLE;
            }

            if (hprt0 & DWC2_HPRT0_PRTCONNDET) {
                port_change |= USB_PORT_STAT_C_CONNECTION;
            }

            if (hprt0 & DWC2_HPRT0_PRTOVRCURRCHNG) {
                port_change |= USB_PORT_STAT_C_OVERCURRENT;
            }

            *(uint32_t *)buffer = vmm_cpu_to_le32(port_status | (port_change << 16));
            len                 = 4;
            break;

        default:
            rc = VMM_ERR_NOTAVAIL;
            break;
    };

    if (rc == VMM_ERR_NOTAVAIL) {
        vmm_printf("%s: dev=%s unsupported root hub command\n", __func__, u->dev->dev.name);
    }

    u->actual_length = min(len, buffer_len);

    return rc;
}

/**
 * @brief 模拟根 hub 的 GET_DESCRIPTOR 请求
 *
 * @details 接收者为设备时按 wValue 高字节区分：0x01 返回设备描述符、0x02 返回
 *      配置描述符、0x03 按低字节返回 0..3 号字符串描述符；数据均来自
 *      roothubdesc.h 中的静态描述符。接收者为类时在栈上现场组装 9 字节 hub
 *      类描述符（仅 1 个端口、无电源切换与过流保护），并按端口数决定是否
 *      追加 2 字节的设备 removable 位图。拷贝长度取缓冲区长度与 wLength 的
 *      较小值。
 *
 * @param[in] dwc2 控制器实例，本函数不使用。
 * @param[in,out] u 根 hub 的控制 URB，输出 actual_length。
 * @param[in] cmd 已解析的控制请求。
 *
 * @return VMM_OK 表示应答完成；不支持的类型返回 VMM_ERR_NOTAVAIL。
 */
static int dwc2_rh_msg_in_descriptor(struct dwc2_control *dwc2, struct urb *u, struct usb_ctrlrequest *cmd)
{
    uint32_t dsc;
    uint8_t  data[32];
    int      len = 0, rc = VMM_OK;
    uint16_t wValue     = vmm_cpu_to_le16(cmd->wValue);
    uint16_t wLength    = vmm_cpu_to_le16(cmd->wLength);
    void    *buffer     = u->transfer_buffer;
    int      buffer_len = u->transfer_buffer_length;

    switch (cmd->bRequestType & ~USB_DIR_IN) {
        case 0:
            switch (wValue & 0xff00) {
                case 0x0100: /* device descriptor */
                    len = min3(buffer_len, (int)sizeof(root_hub_dev_desc), (int)wLength);
                    memcpy(buffer, root_hub_dev_desc, len);
                    break;

                case 0x0200: /* configuration descriptor */
                    len = min3(buffer_len, (int)sizeof(root_hub_config_desc), (int)wLength);
                    memcpy(buffer, root_hub_config_desc, len);
                    break;

                case 0x0300: /* string descriptors */
                    switch (wValue & 0xff) {
                        case 0x00:
                            len = min3(buffer_len, (int)sizeof(root_hub_str_index0), (int)wLength);
                            memcpy(buffer, root_hub_str_index0, len);
                            break;

                        case 0x01:
                            len = min3(buffer_len, (int)sizeof(root_hub_str_index1), (int)wLength);
                            memcpy(buffer, root_hub_str_index1, len);
                            break;

                        case 0x02:
                            len = min3(buffer_len, (int)sizeof(root_hub_str_index2), (int)wLength);
                            memcpy(buffer, root_hub_str_index2, len);
                            break;

                        case 0x03:
                            len = min3(buffer_len, (int)sizeof(root_hub_str_index3), (int)wLength);
                            memcpy(buffer, root_hub_str_index3, len);
                            break;
                        default:
                            break;
                    };

                    break;

                default:
                    rc = VMM_ERR_NOTAVAIL;
                    break;
            };

            break;

        case USB_TYPE_CLASS:
            /* Root port config, set 1 port and nothing else. */
            dsc     = 0x00000001;

            data[0] = 9; /* min length; */
            data[1] = 0x29;
            data[2] = dsc & RH_A_NDP;
            data[3] = 0;

            if (dsc & RH_A_PSM) {
                data[3] |= 0x1;
            }

            if (dsc & RH_A_NOCP) {
                data[3] |= 0x10;
            } else if (dsc & RH_A_OCPM) {
                data[3] |= 0x8;
            }

            /* corresponds to data[4-7] */
            data[5] = (dsc & RH_A_POTPGT) >> 24;
            data[7] = dsc & RH_B_DR;

            if (data[2] < 7) {
                data[8] = 0xff;
            } else {
                data[0] += 2;
                data[8]  = (dsc & RH_B_DR) >> 8;
                data[9]  = 0xff;
                data[10] = data[9];
            }

            len = min3(buffer_len, (int)data[0], (int)wLength);
            memcpy(buffer, data, len);
            break;

        default:
            rc = VMM_ERR_NOTAVAIL;
            break;
    };

    if (rc == VMM_ERR_NOTAVAIL) {
        vmm_printf("%s: dev=%s unsupported root hub command\n", __func__, u->dev->dev.name);
    }

    u->actual_length = min(len, buffer_len);

    return rc;
}

/**
 * @brief 模拟根 hub 的 GET_CONFIGURATION 请求
 *
 * @details 仅支持接收者为设备的情形，返回 1 字节配置值 1；其他接收者视为
 *      不支持。
 *
 * @param[in] dwc2 控制器实例，本函数不使用。
 * @param[in,out] u 根 hub 的控制 URB，输出 actual_length。
 * @param[in] cmd 已解析的控制请求。
 *
 * @return VMM_OK 表示应答完成；不支持的接收者返回 VMM_ERR_NOTAVAIL。
 */
static int dwc2_rh_msg_in_configuration(struct dwc2_control *dwc2, struct urb *u, struct usb_ctrlrequest *cmd)
{
    int   len = 0, rc = VMM_OK;
    void *buffer     = u->transfer_buffer;
    int   buffer_len = u->transfer_buffer_length;

    switch (cmd->bRequestType & ~USB_DIR_IN) {
        case 0:
            *(uint8_t *)buffer = 0x01;
            len                = 1;
            break;

        default:
            rc = VMM_ERR_NOTAVAIL;
            break;
    }

    if (rc == VMM_ERR_NOTAVAIL) {
        vmm_printf("%s: dev=%s unsupported root hub command\n", __func__, u->dev->dev.name);
    }

    u->actual_length = min(len, buffer_len);

    return rc;
}

/**
 * @brief 分发根 hub 的 IN 方向控制请求
 *
 * @details 按 bRequest 分派到 GET_STATUS、GET_DESCRIPTOR、
 *      GET_CONFIGURATION 三个处理函数；其余请求打印提示并返回
 *      VMM_ERR_INVALID。
 *
 * @param[in] dwc2 控制器实例。
 * @param[in,out] u 根 hub 的控制 URB。
 * @param[in] cmd 已解析的控制请求。
 *
 * @return 对应处理函数的结果；未知请求返回 VMM_ERR_INVALID。
 */
static int dwc2_rh_msg_in(struct dwc2_control *dwc2, struct urb *u, struct usb_ctrlrequest *cmd)
{
    switch (cmd->bRequest) {
        case USB_REQ_GET_STATUS:
            return dwc2_rh_msg_in_status(dwc2, u, cmd);

        case USB_REQ_GET_DESCRIPTOR:
            return dwc2_rh_msg_in_descriptor(dwc2, u, cmd);

        case USB_REQ_GET_CONFIGURATION:
            return dwc2_rh_msg_in_configuration(dwc2, u, cmd);

        default:
            break;
    }

    vmm_printf("%s: dev=%s unsupported root hub command\n", __func__, u->dev->dev.name);

    return VMM_ERR_INVALID;
}

/**
 * @brief 模拟根 hub 的 OUT 方向控制请求
 *
 * @details 把 bRequestType 与 bRequest 拼成一个 16 位键进行匹配：
 *      CLEAR_FEATURE（端点/类）直接成功；CLEAR_FEATURE（其他+类）在特性为
 *      C_CONNECTION 时置 HPRT0.PrtConnDet 清除连接变化；SET_FEATURE（其他+
 *      类）中 SUSPEND 与 ENABLE 不做动作，RESET 先置 PrtRst 延时 50ms 再清除，
 *      POWER 分支也写 PrtRst；SET_ADDRESS 记录根 hub 设备号；SET_CONFIGURATION
 *      直接成功。其余请求返回 VMM_ERR_NOTAVAIL。
 *
 * @param[in,out] dwc2 控制器实例，SET_ADDRESS 会更新 rh_devnum。
 * @param[in,out] u 根 hub 的控制 URB，actual_length 固定置 0。
 * @param[in] cmd 已解析的控制请求。
 *
 * @return VMM_OK 表示已处理；不支持的请求返回 VMM_ERR_NOTAVAIL。
 *
 * @note 属代码现状，本批仅登记不改：SET_FEATURE 的 POWER 分支复用了端口复位
 *      的写法（置 PrtRst），并没有置 PrtPwr 给端口上电。
 */
static int dwc2_rh_msg_out(struct dwc2_control *dwc2, struct urb *u, struct usb_ctrlrequest *cmd)
{
    int      rc           = VMM_OK;
    uint16_t bmrtype_breq = cmd->bRequestType | (cmd->bRequest << 8);
    uint16_t wValue       = vmm_cpu_to_le16(cmd->wValue);

    switch (bmrtype_breq & ~USB_DIR_IN) {
        case (USB_REQ_CLEAR_FEATURE << 8) | USB_RECIP_ENDPOINT:
        case (USB_REQ_CLEAR_FEATURE << 8) | USB_TYPE_CLASS:
            break;

        case (USB_REQ_CLEAR_FEATURE << 8) | USB_RECIP_OTHER | USB_TYPE_CLASS:
            switch (wValue) {
                case USB_PORT_FEAT_C_CONNECTION:
                    vmm_setbits_le32(&dwc2->regs->hprt0, DWC2_HPRT0_PRTCONNDET);
                    break;
                default:
                    break;
            };

            break;

        case (USB_REQ_SET_FEATURE << 8) | USB_RECIP_OTHER | USB_TYPE_CLASS:
            switch (wValue) {
                case USB_PORT_FEAT_SUSPEND:
                    break;

                case USB_PORT_FEAT_RESET:
                    vmm_clrsetbits_le32(
                        &dwc2->regs->hprt0, DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET | DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG,
                        DWC2_HPRT0_PRTRST);
                    vmm_msleep(50);
                    vmm_clrbits_le32(&dwc2->regs->hprt0, DWC2_HPRT0_PRTRST);
                    break;

                case USB_PORT_FEAT_POWER:
                    vmm_clrsetbits_le32(
                        &dwc2->regs->hprt0, DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET | DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG,
                        DWC2_HPRT0_PRTRST);
                    break;

                case USB_PORT_FEAT_ENABLE:
                    break;
                default:
                    break;
            };

            break;

        case (USB_REQ_SET_ADDRESS << 8):
            dwc2->rh_devnum = wValue;
            break;

        case (USB_REQ_SET_CONFIGURATION << 8):
            break;

        default:
            rc = VMM_ERR_NOTAVAIL;
            break;
    };

    if (rc == VMM_ERR_NOTAVAIL) {
        vmm_printf("%s: dev=%s unsupported root hub command\n", __func__, u->dev->dev.name);
    }

    u->actual_length = 0;

    return rc;
}

/**
 * @brief 根 hub 控制请求的统一入口
 *
 * @details 从 URB 的 setup_packet 取出控制请求，按 bRequestType 的方向位
 *      选择 IN 或 OUT 分发函数；这两条路径都由软件直接填充数据，不经过
 *      硬件通道。
 *
 * @param[in] dwc2 控制器实例。
 * @param[in,out] u 根 hub 的控制 URB。
 *
 * @return 分发函数的结果。
 */

static int dwc2_control_rh_msg(struct dwc2_control *dwc2, struct urb *u)
{
    int                     rc;
    struct usb_ctrlrequest *cmd = (struct usb_ctrlrequest *)u->setup_packet;

    if (cmd->bRequestType & USB_DIR_IN) {
        rc = dwc2_rh_msg_in(dwc2, u, cmd);
    } else {
        rc = dwc2_rh_msg_out(dwc2, u, cmd);
    }

    return rc;
}

/**
 * @brief DWC2 主机控制器中断处理
 *
 * @details 在 host_regs_lock 保护下读取 HAINT，对每个有待处理通道的位清除
 *      HAINTMSK 中对应使能位，从而只唤醒一次工作线程；若有任何通道待处理则
 *      完成 worker_irq_wait 完成量，由 dwc2_worker 去读 HCINT 并推进传输。
 *      不直接处理具体通道状态。
 *
 * @param[in] hcd 主机控制器，其私有区为 struct dwc2_control。
 *
 * @return 恒为 VMM_IRQ_HANDLED。
 */

static vmm_irq_return_t dwc2_irq(struct usb_hcd *hcd)
{
    irq_flags_t          flags;
    uint32_t             i, wake, chnmsk, haintmsk;
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    vmm_spin_lock_irq_save(&dwc2->host_regs_lock, flags);

    wake   = 0;
    chnmsk = vmm_readl(&dwc2->regs->host_regs.haint);

    /* detect HC channel and release waiting thread */
    for (i = 0; i < dwc2->hc_count; i++) {
        if ((1 << i) & chnmsk) {
            haintmsk = vmm_readl(&dwc2->regs->host_regs.haintmsk);
            haintmsk &= ~(1 << i);
            vmm_writel(haintmsk, &dwc2->regs->host_regs.haintmsk);
            wake = 1;
        }
    }

    vmm_spin_unlock_irq_restore(&dwc2->host_regs_lock, flags);

    if (wake) {
        vmm_completion_complete(&dwc2->worker_irq_wait);
    }

    return VMM_IRQ_HANDLED;
}

static int dwc2_eptype[] = {
    DWC2_HCCHAR_EPTYPE_ISOC,
    DWC2_HCCHAR_EPTYPE_INTR,
    DWC2_HCCHAR_EPTYPE_CONTROL,
    DWC2_HCCHAR_EPTYPE_BULK,
};

/**
 * @brief 等待通道暂停并解析本次传输结果
 *
 * @details 先等待 HCINT.CHHLTD 置位，然后读取 HCINT 与 HCTSIZ，输出剩余传输
 *      长度与 PID（数据翻转）状态。HCINT 含 XFERCOMP 视为成功；SETUP 阶段
 *      出现 XACTERR（设备忙未应答）以及 NAK、帧溢出都返回 VMM_ERR_AGAIN 以便
 *      上层重试；其他错误返回 VMM_ERR_INVALID。
 *
 * @param[in] hc 目标主机通道。
 * @param[out] sub 剩余未传输的字节数。
 * @param[in,out] toggle 输入的当前 PID，输出硬件更新后的 PID。
 *
 * @return VMM_OK 表示传输完成；VMM_ERR_AGAIN 表示可重试；其余为错误。
 */

static int wait_for_chhltd(struct dwc2_hc *hc, uint32_t *sub, uint8_t *toggle)
{
    int      ret;
    uint32_t hcint, hctsiz;
    uint8_t  pid = *toggle;

    ret          = wait_for_bit(&hc->regs->hcint, DWC2_HCINT_CHHLTD, 1);

    if (ret) {
        return ret;
    }

    hcint   = vmm_readl(&hc->regs->hcint);
    hctsiz  = vmm_readl(&hc->regs->hctsiz);
    *sub    = (hctsiz & DWC2_HCTSIZ_XFERSIZE_MASK) >> DWC2_HCTSIZ_XFERSIZE_OFFSET;
    *toggle = (hctsiz & DWC2_HCTSIZ_PID_MASK) >> DWC2_HCTSIZ_PID_OFFSET;

    DPRINTF("%s: HCINT=%08x sub=%u toggle=%d\n", __func__, hcint, *sub, *toggle);

    if (hcint & DWC2_HCINT_XFERCOMP) {
        return VMM_OK;
    }

    /*
     * The USB function can respond to a Setup packet with ACK or, in
     * case it's busy, it can ignore the Setup packet. The USB function
     * usually gets busy if we hammer it with Control EP transfers too
     * much (ie. sending multiple Get Descriptor requests in a single
     * microframe tends to trigger it on certain USB sticks). The DWC2
     * controller will interpret not receiving an ACK after Setup packet
     * as XACTERR. Check for this condition and if it happens, retry
     * sending the Setup packet.
     */

    if (hcint & DWC2_HCINT_XACTERR && (pid == DWC2_HC_PID_SETUP)) {
        return VMM_ERR_AGAIN;
    }

    if (hcint & (DWC2_HCINT_NAK | DWC2_HCINT_FRMOVRUN)) {
        return VMM_ERR_AGAIN;
    }

    DPRINTF("%s: Error (HCINT=%08x)\n", __func__, hcint);
    return VMM_ERR_INVALID;
}

/**
 * @brief 在主机通道上发起一个数据块传输并等待完成
 *
 * @details 先写 HCTSIZ（长度、包数、PID），把缓冲区映射为 DMA 地址并按
 *      dma_offset 加上平台偏移后写入 HCDMA；清除 HCINT 旧状态。中断管道额外
 *      打开该通道的 HCINTMSK 与 HAINTMSK，并限时 3 秒等待 worker_irq_wait；
 *      随后置 CHEN（同时设置 MULTICNT 与 ODD/sFr 位）启动传输，再
 *      wait_for_chhltd() 轮询结果。成功时把 actual_len 设为请求长度；结束前
 *      恢复中断使能并解除 DMA 映射。
 *
 * @param[in,out] dwc2 控制器实例。
 * @param[in,out] hc 目标主机通道。
 * @param[in,out] pid 输入当前 PID，输出硬件更新后的 PID。
 * @param[in] in 非 0 表示 IN 传输。
 * @param[in,out] buffer 数据缓冲区，必须满足 DMA 映射要求。
 * @param[in] num_packets 本块允许的最大包数。
 * @param[in] xfer_len 本块字节数。
 * @param[out] actual_len 成功时写为 xfer_len，失败时不修改。
 * @param[in] odd_frame 非 0 表示按奇数帧调度（置 ODD/sFr）。
 * @param[in] xfer_intr 非 0 表示中断管道，需走中断等待路径。
 *
 * @return VMM_OK 表示完成；其他为等待或传输错误码。
 */

static int transfer_chunk(
    struct dwc2_control *dwc2, struct dwc2_hc *hc, uint8_t *pid, int in, void *buffer, int num_packets, int xfer_len, int *actual_len, int odd_frame,
    int xfer_intr)
{
    int                    ret = 0;
    uint32_t               sub, haintmsk;
    physical_addr_t        pa;
    uint64_t               timeout;
    irq_flags_t            flags;
    struct dwc2_host_regs *host_regs = &dwc2->regs->host_regs;

    DPRINTF("%s: chunk: pid %d xfer_len %u pkts %u\n", __func__, *pid, xfer_len, num_packets);

    vmm_writel(
        (xfer_len << DWC2_HCTSIZ_XFERSIZE_OFFSET) | (num_packets << DWC2_HCTSIZ_PKTCNT_OFFSET) | (*pid << DWC2_HCTSIZ_PID_OFFSET), &hc->regs->hctsiz);

    pa = vmm_dma_map((virtual_addr_t)buffer, xfer_len, in ? DMA_FROM_DEVICE : DMA_TO_DEVICE);

    vmm_writel((uint32_t)pa + dwc2->params->dma_offset, &hc->regs->hcdma);

    /* Clear old interrupt conditions for this host channel. */
    vmm_writel(0x3fff, &hc->regs->hcint);

    if (xfer_intr) {
        vmm_writel(0x3fff, &hc->regs->hcintmsk);
        vmm_spin_lock_irq_save(&dwc2->host_regs_lock, flags);
        haintmsk = vmm_readl(&host_regs->haintmsk);
        haintmsk |= (1 << hc->index);
        vmm_writel(haintmsk, &host_regs->haintmsk);
        vmm_spin_unlock_irq_restore(&dwc2->host_regs_lock, flags);
    }

    /* Set host channel enable after all other setup is complete. */
    vmm_clrsetbits_le32(
        &hc->regs->hcchar, DWC2_HCCHAR_MULTICNT_MASK | DWC2_HCCHAR_CHEN | DWC2_HCCHAR_CHDIS | DWC2_HCCHAR_ODDFRM,
        (1 << DWC2_HCCHAR_MULTICNT_OFFSET) | (odd_frame << DWC2_HCCHAR_ODDFRM_OFFSET) | DWC2_HCCHAR_CHEN);

    /* Wait for channel to halt */
    if (xfer_intr) {
        timeout = 3000000000; /* 3 seconds */
        vmm_completion_wait_timeout(&dwc2->worker_irq_wait, &timeout);
    }

    ret = wait_for_chhltd(hc, &sub, pid);

    if (ret < 0) {
        goto done;
    }

    *actual_len = xfer_len;

done:

    if (xfer_intr) {
        vmm_writel(0x0, &hc->regs->hcint);
        vmm_writel(0x0, &hc->regs->hcintmsk);
    }

    vmm_dma_unmap(pa, xfer_len, in ? DMA_FROM_DEVICE : DMA_TO_DEVICE);

    return ret;
}

/**
 * @brief 把一个 URB 的数据按通道能力切块传输
 *
 * @details 由管道解析设备地址、端点、最大包长与端点类型，并按编译期上限算出
 *      单次最大传输长度（不超过 CONFIG_DWC2_MAX_PACKET_COUNT 个包、
 *      CONFIG_DWC2_MAX_TRANSFER_SIZE 与 DWC2_DATA_BUF_SIZE）。初始化通道后，
 *      若设备不是高速且根端口为高速，则查询其所属 USB2 hub 并配置 SPLIT，
 *      同时把单块限制为一个包。循环中逐块调用 transfer_chunk()，处理
 *      complete-split 的 NYET（帧差超过 4 视为需重试）与 start-split 的 ACK
 *      （记录帧号并转入 complete split）；出错即退出，短包则停止后续传输。
 *      结束时把 urb->status 清零、actual_length 置为累计长度，非中断管道还会
 *      清空 HCINT 与 HCINTMSK。
 *
 * @param[in,out] dwc2 控制器实例。
 * @param[in,out] hc 使用的空闲主机通道。
 * @param[in,out] u 待传输的 URB，输出 actual_length。
 * @param[in,out] pid 输入当前 PID，输出硬件更新后的 PID（用于数据翻转）。
 * @param[in] in 非 0 表示 IN 方向。
 * @param[in] buffer 数据缓冲区。
 * @param[in] len 本次要传的字节数。
 *
 * @return VMM_OK 表示传输完成；否则为通道等待或传输错误码。
 */

static int chunk_msg(struct dwc2_control *dwc2, struct dwc2_hc *hc, struct urb *u, uint8_t *pid, int in, void *buffer, int len)
{
    int                    ret            = 0;
    struct dwc2_host_regs *host_regs      = &dwc2->regs->host_regs;
    int                    devnum         = usb_pipedevice(u->pipe);
    int                    ep             = usb_pipeendpoint(u->pipe);
    int                    max            = usb_maxpacket(u->dev, u->pipe);
    int                    eptype         = dwc2_eptype[usb_pipetype(u->pipe)];
    int                    done           = 0;
    int                    do_split       = 0;
    int                    complete_split = 0;
    uint32_t               xfer_len;
    uint32_t               num_packets;
    int                    stop_transfer = 0;
    uint32_t               max_xfer_len;
    int                    ssplit_frame_num = 0;
    irq_flags_t            flags;
    int                    xfer_intr = 0;

    DPRINTF("%s: msg: pipe %x pid %d in %d len %d\n", __func__, u->pipe, *pid, in, len);

    if (usb_pipetype(u->pipe) == USB_PIPE_INTERRUPT) {
        xfer_intr = 1;
    }

    max_xfer_len = CONFIG_DWC2_MAX_PACKET_COUNT * max;

    if (max_xfer_len > CONFIG_DWC2_MAX_TRANSFER_SIZE) {
        max_xfer_len = CONFIG_DWC2_MAX_TRANSFER_SIZE;
    }

    if (max_xfer_len > DWC2_DATA_BUF_SIZE) {
        max_xfer_len = DWC2_DATA_BUF_SIZE;
    }

    /* Make sure that max_xfer_len is a multiple of max packet size. */
    num_packets  = udiv32(max_xfer_len, max);
    max_xfer_len = num_packets * max;

    /* Initialize channel */
    dwc2_hc_init(hc->regs, devnum, ep, in, eptype, max, u->dev->speed);

    /* Check if the target is a FS/LS device behind a HS hub */
    if (u->dev->speed != USB_SPEED_HIGH) {
        uint8_t  hub_addr = 0;
        uint8_t  hub_port = 0;
        uint32_t hprt0    = vmm_readl(&dwc2->regs->hprt0);

        if ((hprt0 & DWC2_HPRT0_PRTSPD_MASK) == DWC2_HPRT0_PRTSPD_HIGH) {
            usb_get_usb2_hub_address_port(u->dev, &hub_addr, &hub_port);
            dwc2_hc_init_split(hc->regs, hub_addr, hub_port);
            do_split     = 1;
            num_packets  = 1;
            max_xfer_len = max;
        }
    }

    do {
        int      actual_len = 0;
        uint32_t hcint;
        int      odd_frame = 0;
        xfer_len           = len - done;

        if (xfer_len > max_xfer_len) {
            xfer_len = max_xfer_len;
        } else if (xfer_len > max) {
            num_packets = udiv32((xfer_len + max - 1), max);
        } else {
            num_packets = 1;
        }

        if (complete_split) {
            vmm_setbits_le32(&hc->regs->hcsplt, DWC2_HCSPLT_COMPSPLT);
        } else if (do_split) {
            vmm_clrbits_le32(&hc->regs->hcsplt, DWC2_HCSPLT_COMPSPLT);
        }

        if (eptype == DWC2_HCCHAR_EPTYPE_INTR) {
            uint32_t uframe_num;
            vmm_spin_lock_irq_save(&dwc2->host_regs_lock, flags);
            uframe_num = vmm_readl(&host_regs->hfnum);
            vmm_spin_unlock_irq_restore(&dwc2->host_regs_lock, flags);

            if (!(uframe_num & 0x1)) {
                odd_frame = 1;
            }
        }

        ret   = transfer_chunk(dwc2, hc, pid, in, (char *)buffer + done, num_packets, xfer_len, &actual_len, odd_frame, xfer_intr);

        hcint = vmm_readl(&hc->regs->hcint);

        if (complete_split) {
            stop_transfer = 0;

            if (hcint & DWC2_HCINT_NYET) {
                ret = 0;
                uint32_t frame_num;
                vmm_spin_lock_irq_save(&dwc2->host_regs_lock, flags);
                frame_num = DWC2_HFNUM_MAX_FRNUM & vmm_readl(&host_regs->hfnum);
                vmm_spin_unlock_irq_restore(&dwc2->host_regs_lock, flags);

                if (((frame_num - ssplit_frame_num) & DWC2_HFNUM_MAX_FRNUM) > 4) {
                    ret = VMM_ERR_AGAIN;
                }
            } else {
                complete_split = 0;
            }
        } else if (do_split) {
            if (hcint & DWC2_HCINT_ACK) {
                vmm_spin_lock_irq_save(&dwc2->host_regs_lock, flags);
                ssplit_frame_num = DWC2_HFNUM_MAX_FRNUM & vmm_readl(&host_regs->hfnum);
                vmm_spin_unlock_irq_restore(&dwc2->host_regs_lock, flags);
                ret            = 0;
                complete_split = 1;
            }
        }

        if (ret) {
            break;
        }

        if (actual_len < xfer_len) {
            stop_transfer = 1;
        }

        done += actual_len;

        /* Transactions are done when when either all data is
         * transferred or there is a short transfer. In case of
         * a SPLIT make sure the CSPLIT is executed.
         */
    } while (((done < len) && !stop_transfer) || complete_split);

    u->status        = 0;
    u->actual_length = done;

    if (xfer_intr == 0) {
        vmm_writel(0xFFFF, &hc->regs->hcint);
        vmm_writel(0xFFFFFFFF, &hc->regs->hcintmsk);
    }

    return ret;
}

/**
 * @brief 在主机通道上执行一次控制传输
 *
 * @details 若 URB 的设备号等于 rh_devnum（根 hub），改由
 *      dwc2_control_rh_msg() 软件模拟。否则依次执行三个阶段：SETUP 阶段以
 *      SETUP PID 发送 8 字节 setup 包；DATA 阶段在存在数据缓冲时以 DATA1 PID
 *      按管道方向分块传输并累计长度；STATUS 阶段同样用 DATA1 PID，有数据时
 *      方向取管道输出的反方向，无数据时固定为 IN，借用通道的 status_buffer
 *      发送零长度事务。每个阶段遇到 VMM_ERR_AGAIN 都会重试。
 *
 * @param[in,out] dwc2 控制器实例。
 * @param[in,out] hc 目标主机通道。
 * @param[in,out] u 控制 URB，输出 actual_length。
 *
 * @return VMM_OK 表示三阶段完成；否则为失败阶段的错误码。
 */

static int dwc2_control_msg(struct dwc2_control *dwc2, struct dwc2_hc *hc, struct urb *u)
{
    int     ret, act_len;
    int     status_direction;
    void   *buffer = u->transfer_buffer;
    int     len    = u->transfer_buffer_length;
    uint8_t pid;

    /* Process root hub control messages differently */
    if (u->dev->devnum == dwc2->rh_devnum) {
        return dwc2_control_rh_msg(dwc2, u);
    }

    /* SETUP stage */
    pid = DWC2_HC_PID_SETUP;

    do {
        ret = chunk_msg(dwc2, hc, u, &pid, 0, u->setup_packet, 8);
    } while (ret == VMM_ERR_AGAIN);

    if (ret) {
        return ret;
    }

    /* DATA stage */
    act_len = 0;

    if (buffer) {
        pid = DWC2_HC_PID_DATA1;

        do {
            ret = chunk_msg(dwc2, hc, u, &pid, usb_pipein(u->pipe), buffer, len);
            act_len += u->actual_length;
            buffer += u->actual_length;
            len -= u->actual_length;
        } while (ret == VMM_ERR_AGAIN);

        if (ret) {
            return ret;
        }

        status_direction = usb_pipeout(u->pipe);
    } else {
        /* No-data CONTROL always ends with an IN transaction */
        status_direction = 1;
    }

    /* STATUS stage */
    pid = DWC2_HC_PID_DATA1;

    do {
        ret = chunk_msg(dwc2, hc, u, &pid, status_direction, hc->status_buffer, 0);
    } while (ret == VMM_ERR_AGAIN);

    if (ret) {
        return ret;
    }

    u->actual_length = act_len;

    return VMM_OK;
}

/**
 * @brief 在主机通道上执行一次批量传输
 *
 * @details 先拒绝设备号越界（不小于 DWC2_MAX_DEVICE）以及设备号为根 hub 的
 *      URB，并把 urb->status 置 0；要求传输缓冲区按缓存行对齐，否则告警并
 *      返回 VMM_ERR_IO；然后按方向选取该设备该端点的数据翻转状态，交给
 *      chunk_msg() 完成实际传输。
 *
 * @param[in,out] dwc2 控制器实例，提供数据翻转表。
 * @param[in,out] hc 目标主机通道。
 * @param[in,out] u 批量 URB。
 *
 * @return VMM_OK 表示完成；设备号非法返回 VMM_ERR_INVALID；缓冲未对齐返回
 *      VMM_ERR_IO；其余为 chunk_msg 的错误码。
 */

static int dwc2_bulk_msg(struct dwc2_control *dwc2, struct dwc2_hc *hc, struct urb *u)
{
    int      devnum = u->dev->devnum;
    int      ep     = usb_pipeendpoint(u->pipe);
    void    *buffer = u->transfer_buffer;
    int      len    = u->transfer_buffer_length;
    uint8_t *pid;

    if ((devnum >= DWC2_MAX_DEVICE) || (devnum == dwc2->rh_devnum)) {
        u->status = 0;
        return VMM_ERR_INVALID;
    }

    /* Ensure that transfer buffer is cache aligned */
    if ((uint64_t)buffer & (VMM_CACHE_LINE_SIZE - 1)) {
        WARN_ON(1);
        vmm_printf("%s: dev=%s transfer buffer not cache aligned\n", __func__, u->dev->dev.name);
        return VMM_ERR_IO;
    }

    if (usb_pipein(u->pipe)) {
        pid = &dwc2->in_data_toggle[devnum][ep];
    } else {
        pid = &dwc2->out_data_toggle[devnum][ep];
    }

    return chunk_msg(dwc2, hc, u, pid, usb_pipein(u->pipe), buffer, len);
}

/**
 * @brief 轮询方式启动一次中断端点传输
 *
 * @details 按 USB_TIMEOUT_MS(pipe) 计算截止时间（中断管道为 1000ms），在
 *      截止前反复调用 dwc2_bulk_msg()，直到返回值不再是 VMM_ERR_AGAIN（即
 *      传输完成或出现硬错误）。超时打印提示并返回 VMM_ERR_TIMEDOUT。
 *
 * @param[in,out] dwc2 控制器实例。
 * @param[in,out] hc 目标主机通道。
 * @param[in,out] u 中断 URB。
 *
 * @return 非重试的传输结果；超时返回 VMM_ERR_TIMEDOUT。
 */

static int dwc2_int_msg_start(struct dwc2_control *dwc2, struct dwc2_hc *hc, struct urb *u)
{
    uint64_t timeout;
    int      ret;

    timeout = USB_TIMEOUT_MS(u->pipe) * (uint64_t)1000000;
    timeout = timeout + vmm_timer_timestamp();

    for (;;) {
        if (vmm_timer_timestamp() > timeout) {
            vmm_printf("Timeout poll on interrupt endpoint\n");
            return VMM_ERR_TIMEDOUT;
        }

        ret = dwc2_bulk_msg(dwc2, hc, u);

        if (ret != VMM_ERR_AGAIN) {
            return ret;
        }
    }

    return VMM_OK;
}

/**
 * @brief 停止中断端点传输并释放 URB 引用
 *
 * @details 主动停止通道的逻辑尚未实现（仅有 TODO 注释），函数只通过
 *      usb_free_urb() 归还 URB 在提交时增加的引用。
 *
 * @param[in] dwc2 控制器实例，本函数不使用。
 * @param[in] hc 目标主机通道，本函数不使用。
 * @param[in,out] u 要释放引用的 URB。
 * @param[in] urb_int_active 是否仍有活跃的中断传输，本实现未使用。
 */

static void dwc2_int_msg_stop(struct dwc2_control *dwc2, struct dwc2_hc *hc, struct urb *u, bool urb_int_active)
{
    if (urb_int_active) {
        /* TODO: Forcefully stop the host channel interrupt message */
    }

    /* Free the URB because we had got URB with incremented ref count */
    usb_free_urb(u);
}

/**
 * @brief DWC2 的 URB 处理工作线程
 *
 * @details 无限循环：先等待 worker_urb_pending 完成量，然后在 hcs_lock 保护下
 *      从上次位置开始轮转遍历所有主机通道，取第一个非空待处理链表，摘下首个
 *      URB 并记录其通道；没有可取 URB 时继续等待。随后按管道类型分派给控制、
 *      批量或中断处理函数；控制与批量传输结束后调用 usb_hcd_giveback_urb()
 *      上报结果，中断传输则只轮询结果，不调用 giveback（其引用由撤销路径的
 *      dwc2_int_msg_stop() 释放）。
 *
 * @param[in] data 指向 struct dwc2_control 的控制器实例。
 *
 * @return 永不返回；线程被 vmm_threads_stop() 终止。
 */

static int dwc2_worker(void *data)
{
    int                  i, rc;
    int                  pos = 0;
    struct urb          *u;
    irq_flags_t          f;
    struct dwc2_hc      *phc, *hc;
    struct dwc2_control *dwc2 = data;
    struct usb_hcd      *hcd  = dwc2->hcd;

    for (;;) {
        vmm_completion_wait(&dwc2->worker_urb_pending);

        u  = NULL;
        hc = NULL;

        vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);

        for (i = 0; i < dwc2->hc_count; i++) {
            phc = &dwc2->hcs[pos];
            pos++;

            if (pos == dwc2->hc_count) {
                pos = 0;
            }

            if (!list_empty(&phc->urb_pending_list)) {
                hc = phc;
                u  = list_first_entry(&hc->urb_pending_list, struct urb, urb_list);
                list_del(&u->urb_list);
                break;
            }
        }

        vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);

        if (!u || !hc) {
            continue;
        }

        rc = VMM_OK;

        switch (usb_pipetype(u->pipe)) {
            case USB_PIPE_CONTROL:
                rc = dwc2_control_msg(dwc2, hc, u);
                break;

            case USB_PIPE_BULK:
                rc = dwc2_bulk_msg(dwc2, hc, u);
                break;

            case USB_PIPE_INTERRUPT:
                rc = dwc2_int_msg_start(dwc2, hc, u);
                break;

            default:
                rc = VMM_ERR_INVALID;
                break;
        };

        if (usb_pipetype(u->pipe) != USB_PIPE_INTERRUPT) {
            usb_hcd_giveback_urb(hcd, u, rc);
        }
    }

    return VMM_OK;
}

/**
 * @brief 以失败状态冲刷所有通道上待处理的 URB
 *
 * @details 在 hcs_lock 保护下遍历全部通道，逐个摘下待处理链表中的 URB；
 *      每次先解锁再调用 usb_hcd_giveback_urb(hcd, u, VMM_ERR_FAIL)，避免在
 *      持锁状态下执行完成回调，上报后重新加锁继续。
 *
 * @param[in] hcd 主机控制器，其私有区为 struct dwc2_control。
 */

static void dwc2_flush_work(struct usb_hcd *hcd)
{
    uint32_t             i;
    struct urb          *u;
    irq_flags_t          f;
    struct dwc2_hc      *hc;
    struct dwc2_control *dwc2 = (struct dwc2_control *)usb_hcd_private(hcd);

    vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);

    for (i = 0; i < dwc2->hc_count; i++) {
        hc = &dwc2->hcs[i];

        while (!list_empty(&hc->urb_pending_list)) {
            u = list_first_entry(&hc->urb_pending_list, struct urb, urb_list);
            list_del(&u->urb_list);
            vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);
            usb_hcd_giveback_urb(hcd, u, VMM_ERR_FAIL);
            vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);
        }
    }

    vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);
}

/**
 * @brief 主机控制器的一次性初始化回调
 *
 * @details 清除记录的根 hub 设备号 rh_devnum，并对 DWC2 内核执行软复位，
 *      供 usb_add_hcd() 在启动控制器前调用。
 *
 * @param[in,out] hcd 主机控制器。
 *
 * @return 恒为 VMM_OK。
 */

static int dwc2_reset(struct usb_hcd *hcd)
{
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    /* Clear root hub device number */
    dwc2->rh_devnum           = 0;

    /* Soft-reset controller */
    dwc2_core_reset(dwc2);

    return VMM_OK;
}

/**
 * @brief 启动主机控制器
 *
 * @details 依次完成内核通用初始化和主机模式初始化，然后对端口 0 做一次复位
 *      脉冲（置 PrtRst 保持 50ms 后清除，同时清掉各变化位）；把全部设备、
 *      全部端点的输入/输出数据翻转重置为 DATA0；若控制器处于主机模式，再
 *      延时 1 秒，给总线扫描留出稳定时间。
 *
 * @param[in,out] hcd 主机控制器。
 *
 * @return 恒为 VMM_OK。
 */

static int dwc2_start(struct usb_hcd *hcd)
{
    uint32_t             i, j;
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    /* General init */
    dwc2_core_init(dwc2);

    /* Init host mode */
    dwc2_core_host_init(dwc2);

    /* Reset port0 */
    vmm_clrsetbits_le32(
        &dwc2->regs->hprt0, DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET | DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG, DWC2_HPRT0_PRTRST);
    vmm_msleep(50);
    vmm_clrbits_le32(
        &dwc2->regs->hprt0, DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET | DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG | DWC2_HPRT0_PRTRST);

    /* Control & Bulk endpoint status flags */
    for (i = 0; i < DWC2_MAX_DEVICE; i++) {
        for (j = 0; j < DWC2_MAX_ENDPOINT; j++) {
            dwc2->in_data_toggle[i][j]  = DWC2_HC_PID_DATA0;
            dwc2->out_data_toggle[i][j] = DWC2_HC_PID_DATA0;
        }
    }

    /*
     * Add a 1 second delay here. This gives the host controller
     * a bit time before the comminucation with the USB devices
     * is started (the bus is scanned) and fixes the USB detection
     * problems with some problematic USB keys.
     */
    if (vmm_readl(&dwc2->regs->gintsts) & DWC2_GINTSTS_CURMODE_HOST) {
        vmm_msleep(1000);
    }

    return VMM_OK;
}

/**
 * @brief 停止主机控制器
 *
 * @details 先 dwc2_flush_work() 以失败状态归还所有待处理 URB，然后把端口
 *      置入复位状态（置 HPRT0.PrtRst），使控制器不再产生总线活动。
 *
 * @param[in,out] hcd 主机控制器。
 */

static void dwc2_stop(struct usb_hcd *hcd)
{
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    /* Flush the all pending work */
    dwc2_flush_work(hcd);

    /* Put everything in reset. */
    vmm_clrsetbits_le32(
        &dwc2->regs->hprt0, DWC2_HPRT0_PRTENA | DWC2_HPRT0_PRTCONNDET | DWC2_HPRT0_PRTENCHNG | DWC2_HPRT0_PRTOVRCURRCHNG, DWC2_HPRT0_PRTRST);
}

/**
 * @brief 把 URB 放入主机通道的待处理队列
 *
 * @details 在 hcs_lock 保护下选通道：中断管道从位图的高半区
 *      （hc_count/2 起）动态分配一个空闲通道，失败即返回；其他管道按设备号
 *      对 hc_count/2 取模固定映射到低半区。中断 URB 若是该通道第一个，还会
 *      记录到 hc->urb_int。随后把 URB 追加到通道的待处理链表，解锁并完成
 *      worker_urb_pending 以唤醒工作线程。
 *
 * @param[in,out] hcd 主机控制器。
 * @param[in,out] urb 待入队的 URB。
 *
 * @return VMM_OK 表示入队成功；中断通道位图耗尽时返回其负索引错误码。
 *
 * @note 非中断 URB 只使用前一半通道，后一半保留给中断端点；若硬件通道数为
 *      1，hc_count/2 为 0，取模与位图操作都会失效。
 */

static int dwc2_urb_enqueue(struct usb_hcd *hcd, struct urb *urb)
{
    int                  i;
    irq_flags_t          f;
    struct dwc2_hc      *hc;
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);

    if (usb_pipetype(urb->pipe) == USB_PIPE_INTERRUPT) {
        i = bitmap_find_free_region(dwc2->hcs_int_bmap, dwc2->hc_count / 2, 0);

        if (i < 0) {
            vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);
            return i;
        }

        i += dwc2->hc_count / 2;
    } else {
        i = umod32(usb_pipedevice(urb->pipe), dwc2->hc_count / 2);
    }

    hc = &dwc2->hcs[i];

    if ((usb_pipetype(urb->pipe) == USB_PIPE_INTERRUPT) && (hc->urb_int == NULL)) {
        hc->urb_int = urb;
    }

    list_add_tail(&urb->urb_list, &hc->urb_pending_list);

    vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);

    vmm_completion_complete(&dwc2->worker_urb_pending);

    return VMM_OK;
}

/**
 * @brief 从待处理队列中撤销一个 URB
 *
 * @details 中断管道在 hcs_lock 下从高半区通道中查找该 URB，命中后从链表摘除、
 *      清除 hc->urb_int、释放位图并调用 dwc2_int_msg_stop() 释放引用，解锁后
 *      以给定状态 giveback；非中断管道按设备号定位通道后从链表摘除，不做
 *      giveback。未找到返回 VMM_ERR_NOTAVAIL。
 *
 * @param[in,out] hcd 主机控制器。
 * @param[in,out] urb 要撤销的 URB。
 * @param[in] status 上报给完成回调的取消状态。
 *
 * @return VMM_OK 表示已撤销；未在队列中找到返回 VMM_ERR_NOTAVAIL。
 *
 * @note 属代码现状，本批仅登记不改：两条分支在遍历
 *      list_for_each_entry(u, &hc->urb_pending_list, ...) 时 hc 仍是初值
 *      NULL（非中断分支甚至尚未计算通道），会直接解引用空指针。
 */

static int dwc2_urb_dequeue(struct usb_hcd *hcd, struct urb *urb, int status)
{
    uint32_t             i;
    irq_flags_t          f;
    struct urb          *u;
    bool                 urb_int_active = FALSE;
    struct dwc2_hc      *hc             = NULL;
    struct dwc2_control *dwc2           = usb_hcd_private(hcd);

    if (usb_pipetype(urb->pipe) == USB_PIPE_INTERRUPT) {
        vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);

        for (i = dwc2->hc_count / 2; i < dwc2->hc_count; i++) {
            list_for_each_entry(u, &hc->urb_pending_list, urb_list)
            {
                if (u == urb) {
                    list_del(&urb->urb_list);

                    if (hc->urb_int == urb) {
                        urb_int_active = TRUE;
                        hc->urb_int    = NULL;
                    }

                    hc = &dwc2->hcs[i];
                    break;
                }
            }

            if (hc) {
                break;
            }
        }

        if (hc) {
            bitmap_release_region(dwc2->hcs_int_bmap, hc->index - dwc2->hc_count / 2, 0);

            dwc2_int_msg_stop(dwc2, hc, urb, urb_int_active);
        }

        vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);

        usb_hcd_giveback_urb(hcd, urb, status);
    } else {
        i = umod32(usb_pipedevice(urb->pipe), dwc2->hc_count / 2);

        vmm_spin_lock_irq_save(&dwc2->hcs_lock, f);

        list_for_each_entry(u, &hc->urb_pending_list, urb_list)
        {
            if (u == urb) {
                list_del(&urb->urb_list);
                hc = &dwc2->hcs[i];
                break;
            }
        }

        vmm_spin_unlock_irq_restore(&dwc2->hcs_lock, f);
    }

    if (!hc) {
        return VMM_ERR_NOTAVAIL;
    }

    return VMM_OK;
}

static const struct hc_driver dwc2_hc = {
    .description   = "DWC2",
    .product_desc  = "Designware USB2.0 OTG Controller",
    .hcd_priv_size = sizeof(struct dwc2_control),
    .flags         = (HCD_MEMORY | HCD_USB2),
    .irq           = dwc2_irq,
    .reset         = dwc2_reset,
    .start         = dwc2_start,
    .stop          = dwc2_stop,
    .urb_enqueue   = dwc2_urb_enqueue,
    .urb_dequeue   = dwc2_urb_dequeue,
};

/**
 * @brief 打开控制器的全局中断
 *
 * @details 读改写 GAHBCFG，置位 GLBLIntrMsk，使控制器向 CPU 上报中断。
 *
 * @param[in,out] dwc2 控制器实例。
 */

static void dwc2_interrupts_enable(struct dwc2_control *dwc2)
{
    uint32_t ahbcfg = vmm_readl(&dwc2->regs->gahbcfg);
    ahbcfg |= DWC2_GAHBCFG_GLBLINTRMSK;
    vmm_writel(ahbcfg, &dwc2->regs->gahbcfg);
}

/**
 * @brief 关闭控制器的全局中断
 *
 * @details 读改写 GAHBCFG，清除 GLBLIntrMsk，控制器不再向 CPU 上报中断。
 *
 * @param[in,out] dwc2 控制器实例。
 */

static void dwc2_interrupts_disable(struct dwc2_control *dwc2)
{
    uint32_t ahbcfg = vmm_readl(&dwc2->regs->gahbcfg);
    ahbcfg &= ~(DWC2_GAHBCFG_GLBLINTRMSK);
    vmm_writel(ahbcfg, &dwc2->regs->gahbcfg);
}

/**
 * @brief DWC2 平台设备的探测与注册
 *
 * @details 匹配设备树项取得参数集后创建 hcd，读取寄存器地址与长度并映射，
 *      解析中断；初始化锁，校验 SNPSID 确为 DWC2 2.x 内核，读取通道数并为每个
 *      通道建立待处理链表、记录寄存器组并分配 DMA 状态缓冲；初始化两个完成量
 *      与工作线程；最后 usb_add_hcd() 启动控制器，成功后把 hcd 存入
 *      dev->private，清 GINTSTS 并写 GINTMSK（第 25 位）后打开全局中断。
 *
 * @param[in,out] dev 平台设备，成功后其 private 指向 usb_hcd。
 *
 * @return VMM_OK 表示注册成功；无匹配项、无中断、SNPSID 不符返回
 *      VMM_ERR_NODEV；内存不足返回 VMM_ERR_NOMEM；线程创建失败返回
 *      VMM_ERR_NOSPC；其余为各步骤错误码。
 */

static int dwc2_driver_probe(vmm_device_t *dev)
{
    int                                  rc = VMM_OK;
    uint32_t                             i, snpsid;
    virtual_addr_t                       regs;
    struct usb_hcd                      *hcd;
    struct dwc2_hc                      *hc;
    struct dwc2_control                 *dwc2;
    const struct vmm_device_tree_nodeid *devid;
    const struct dwc2_core_params       *params;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        rc = VMM_ERR_NODEV;
        goto fail;
    }

    params = devid->data;

    hcd    = usb_create_hcd(&dwc2_hc, dev, "dwc2");

    if (!hcd) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    dwc2         = (struct dwc2_control *)usb_hcd_private(hcd);
    dwc2->hcd    = hcd;
    dwc2->params = params;

    rc           = vmm_device_tree_regaddr(dev->of_node, &hcd->resource_addr_start, 0);

    if (rc) {
        goto fail_destroy_hcd;
    }

    rc = vmm_device_tree_regsize(dev->of_node, &hcd->resource_addr_len, 0);

    if (rc) {
        goto fail_destroy_hcd;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &regs, 0, "DWC2");

    if (rc) {
        goto fail_destroy_hcd;
    }

    dwc2->regs = (struct dwc2_core_regs *)regs;

    dwc2->irq  = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!dwc2->irq) {
        rc = VMM_ERR_NODEV;
        goto fail_unmap_regs;
    }

    dwc2->rh_devnum = 0;

    INIT_SPIN_LOCK(&dwc2->host_regs_lock);

    snpsid = vmm_readl((void *)&dwc2->regs->gsnpsid);

    if ((snpsid & DWC2_SNPSID_DEVID_MASK) != DWC2_SNPSID_DEVID_VER_2xx) {
        vmm_lerror(dev->name, "SNPSID invalid (not DWC2 OTG device): %08x\n", snpsid);
        rc = VMM_ERR_NODEV;
        goto fail_unmap_regs;
    }

    dwc2->hc_count = dwc2_hc_count(dwc2);

    INIT_SPIN_LOCK(&dwc2->hcs_lock);
    bitmap_zero(dwc2->hcs_int_bmap, 16);

    for (i = 0; i < dwc2->hc_count; i++) {
        hc          = &dwc2->hcs[i];
        hc->index   = i;
        hc->dwc2    = dwc2;
        hc->regs    = &dwc2->regs->hc_regs[i];
        hc->urb_int = NULL;
        INIT_LIST_HEAD(&hc->urb_pending_list);
        hc->status_buffer = vmm_dma_zalloc(DWC2_STATUS_BUF_SIZE);

        if (!hc->status_buffer) {
            rc = VMM_ERR_NOMEM;
            goto fail_cleanup_hcs;
        }
    }

    INIT_COMPLETION(&dwc2->worker_irq_wait);
    INIT_COMPLETION(&dwc2->worker_urb_pending);
    dwc2->worker_thread = vmm_threads_create("dwc2_worker", dwc2_worker, dwc2, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!dwc2->worker_thread) {
        rc = VMM_ERR_NOSPC;
        goto fail_cleanup_hcs;
    }

    vmm_threads_start(dwc2->worker_thread);

    vmm_linfo(dev->name, "Core Release %x.%03x with %d Channels\n", snpsid >> 12 & 0xf, snpsid & 0xfff, dwc2->hc_count);

    rc = usb_add_hcd(hcd, dwc2->irq, 0);

    if (rc) {
        goto fail_cleanup_hcs;
    }

    dev->private = hcd;

    vmm_writel(0x0000, &dwc2->regs->gintsts);
    vmm_writel((1 << 25), &dwc2->regs->gintmsk);

    dwc2_interrupts_enable(dwc2);

    return VMM_OK;

fail_cleanup_hcs:

    if (dwc2->worker_thread) {
        vmm_threads_stop(dwc2->worker_thread);
        vmm_threads_destroy(dwc2->worker_thread);
        dwc2->worker_thread = NULL;
    }

    for (i = 0; i < dwc2->hc_count; i++) {
        hc = &dwc2->hcs[i];

        if (hc->status_buffer) {
            vmm_dma_free(hc->status_buffer);
            hc->status_buffer = NULL;
        }
    }

fail_unmap_regs:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)dwc2->regs, 0);
fail_destroy_hcd:
    usb_dref_hcd(hcd);
fail:
    return rc;
}

/**
 * @brief DWC2 平台设备的移除处理
 *
 * @details 先关闭全局中断，调用 usb_remove_hcd() 注销根 hub 并停控制器；随后
 *      停止并销毁工作线程，释放每个通道的 DMA 状态缓冲，解除寄存器映射，
 *      最后 usb_dref_hcd() 递减 HCD 引用计数。
 *
 * @param[in,out] dev 平台设备，其 private 为 probe 时保存的 usb_hcd。
 *
 * @return 恒为 VMM_OK。
 */

static int dwc2_driver_remove(vmm_device_t *dev)
{
    uint32_t             i;
    struct dwc2_hc      *hc;
    struct usb_hcd      *hcd  = dev->private;
    struct dwc2_control *dwc2 = usb_hcd_private(hcd);

    dwc2_interrupts_disable(dwc2);

    usb_remove_hcd(hcd);

    if (dwc2->worker_thread) {
        vmm_threads_stop(dwc2->worker_thread);
        vmm_threads_destroy(dwc2->worker_thread);
        dwc2->worker_thread = NULL;
    }

    for (i = 0; i < dwc2->hc_count; i++) {
        hc = &dwc2->hcs[i];

        if (hc->status_buffer) {
            vmm_dma_free(hc->status_buffer);
            hc->status_buffer = NULL;
        }
    }

    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)dwc2->regs, 0);

    usb_dref_hcd(hcd);

    return VMM_OK;
}

static const struct dwc2_core_params params_bcm2835 = {
    .otg_cap                      = 0, /* HNP/SRP capable */
    .otg_ver                      = 0, /* 1.3 */
    .dma_enable                   = 1,
    .dma_desc_enable              = 0,
    .dma_burst_size               = 32,
    .speed                        = 0,   /* High Speed */
    .enable_dynamic_fifo          = 1,
    .en_multiple_tx_fifo          = 1,
    .host_rx_fifo_size            = 532, /* 532 DWORDs */
    .host_nperio_tx_fifo_size     = 256, /* 256 DWORDs */
    .host_perio_tx_fifo_size      = 512, /* 512 DWORDs */
    .max_transfer_size            = 65535,
    .max_packet_count             = 511,
    .host_channels                = 8,
    .phy_type                     = 1, /* UTMI */
    .phy_utmi_width               = 8, /* 8 bits */
    .phy_ulpi_ddr                 = 0, /* Single */
    .phy_ulpi_ext_vbus            = 1,
    .oc_disable                   = FALSE,
    .i2c_enable                   = 0,
    .ulpi_fs_ls                   = 0,
    .host_support_fs_ls_low_power = 0,
    .host_ls_low_power_phy_clock  = 0, /* 48 MHz */
    .ts_dline                     = 0,
    .reload_ctl                   = 0,
    .ahbcfg                       = 0x10,
    .uframe_sched                 = 0,
    .ic_usb_cap                   = 0,
    .dma_offset                   = 0x40000000,
};

static const struct dwc2_core_params params_bcm2836 = {
    .otg_cap                      = 0, /* HNP/SRP capable */
    .otg_ver                      = 0, /* 1.3 */
    .dma_enable                   = 1,
    .dma_desc_enable              = 0,
    .dma_burst_size               = 32,
    .speed                        = 0,   /* High Speed */
    .enable_dynamic_fifo          = 1,
    .en_multiple_tx_fifo          = 1,
    .host_rx_fifo_size            = 532, /* 532 DWORDs */
    .host_nperio_tx_fifo_size     = 256, /* 256 DWORDs */
    .host_perio_tx_fifo_size      = 512, /* 512 DWORDs */
    .max_transfer_size            = 65535,
    .max_packet_count             = 511,
    .host_channels                = 8,
    .phy_type                     = 1, /* UTMI */
    .phy_utmi_width               = 8, /* 8 bits */
    .phy_ulpi_ddr                 = 0, /* Single */
    .phy_ulpi_ext_vbus            = 1,
    .oc_disable                   = FALSE,
    .i2c_enable                   = 0,
    .ulpi_fs_ls                   = 0,
    .host_support_fs_ls_low_power = 0,
    .host_ls_low_power_phy_clock  = 0, /* 48 MHz */
    .ts_dline                     = 0,
    .reload_ctl                   = 0,
    .ahbcfg                       = 0x10,
    .uframe_sched                 = 0,
    .ic_usb_cap                   = 0,
    .dma_offset                   = 0xc0000000,
};

static struct vmm_device_tree_nodeid dwc2_devid_table[] = {
    {.compatible = "brcm,bcm2835-usb", .data = &params_bcm2835},
    {.compatible = "brcm,bcm2836-usb", .data = &params_bcm2836},
    {/* end of list */},
};

static vmm_driver_t dwc2_driver = {
    .name        = "dwc2",
    .match_table = dwc2_devid_table,
    .probe       = dwc2_driver_probe,
    .remove      = dwc2_driver_remove,
};

/**
 * @brief DWC2 驱动模块初始化
 *
 * @details 向 VMM 设备驱动框架注册 dwc2_driver，匹配表为 dwc2_devid_table
 *      （BCM2835/BCM2836 的 Designware USB 控制器）。
 *
 * @return 驱动注册结果，VMM_OK 表示成功。
 */

static int __init dwc2_driver_init(void)
{
    return vmm_device_driver_register_driver(&dwc2_driver);
}

/**
 * @brief DWC2 驱动模块卸载
 *
 * @details 从 VMM 设备驱动框架注销 dwc2_driver，已探测的设备会依次走 remove
 *      路径释放资源。
 */

static void __exit dwc2_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&dwc2_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
