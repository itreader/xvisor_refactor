/**
 * Copyright (c) 2024 Xvisor Project.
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
 * @file pcie-designware.c
 * @brief Synopsys DesignWare PCIe 核心功能实现
 *
 * 实现 DWC PCIe IP 核心的 DBI 寄存器访问、iATU 地址转译、
 * 链路管理和 RC 初始化功能。仅支持 Root Complex 模式。
 *
 * 参考 Linux 内核: drivers/pci/controller/dwc/pcie-designware.c
 * Copyright (C) 2013 Samsung Electronics Co., Ltd.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/pci_regs.h>

#include "pcie-designware.h"

/* 链路等待参数 */
#define PCIE_LINK_WAIT_MAX_RETRIES 10
#define PCIE_LINK_WAIT_SLEEP_MS    100

/* ============================================================================
 * iATU 辅助函数 (静态)
 * ============================================================================ */

/**
 * @brief 选择 iATU 访问模式 (unroll 或 viewport)
 *
 * 根据能力标志选择正确的 iATU 寄存器基地址。
 * unroll 模式下直接索引; viewport 模式下通过选择器切换。
 *
 * @param pci    DWC PCIe 实例
 * @param dir    方向 (PCIE_ATU_REGION_DIR_OB 或 IB)
 * @param index  窗口索引
 * @return iATU 寄存器虚拟基地址
 */
static inline void __iomem *dw_pcie_select_atu(struct dw_pcie *pci, u32 dir, u32 index)
{
    if (test_bit(DW_PCIE_CAP_IATU_UNROLL, &pci->caps)) {
        return pci->atu_base + PCIE_ATU_UNROLL_BASE(dir, index);
    }

    dw_pcie_writel_dbi(pci, PCIE_ATU_VIEWPORT, dir | index);
    return pci->atu_base;
}

/**
 * @brief 读取 iATU 寄存器
 */
static u32 dw_pcie_readl_atu(struct dw_pcie *pci, u32 dir, u32 index, u32 reg)
{
    void __iomem *base;

    base = dw_pcie_select_atu(pci, dir, index);
    return readl(base + reg);
}

/**
 * @brief 写入 iATU 寄存器
 */
static void dw_pcie_writel_atu(struct dw_pcie *pci, u32 dir, u32 index, u32 reg, u32 val)
{
    void __iomem *base;

    base = dw_pcie_select_atu(pci, dir, index);
    writel(val, base + reg);
}

/** @brief 读取出站 iATU 寄存器 */
static inline u32 dw_pcie_readl_atu_ob(struct dw_pcie *pci, u32 index, u32 reg)
{
    return dw_pcie_readl_atu(pci, PCIE_ATU_REGION_DIR_OB, index, reg);
}

/** @brief 写入出站 iATU 寄存器 */
static inline void dw_pcie_writel_atu_ob(struct dw_pcie *pci, u32 index, u32 reg, u32 val)
{
    dw_pcie_writel_atu(pci, PCIE_ATU_REGION_DIR_OB, index, reg, val);
}

/** @brief 读取入站 iATU 寄存器 */
static inline u32 dw_pcie_readl_atu_ib(struct dw_pcie *pci, u32 index, u32 reg)
{
    return dw_pcie_readl_atu(pci, PCIE_ATU_REGION_DIR_IB, index, reg);
}

/** @brief 写入入站 iATU 寄存器 */
static inline void dw_pcie_writel_atu_ib(struct dw_pcie *pci, u32 index, u32 reg, u32 val)
{
    dw_pcie_writel_atu(pci, PCIE_ATU_REGION_DIR_IB, index, reg, val);
}

/* ============================================================================
 * DBI 寄存器访问
 * ============================================================================ */

/**
 * @brief 通过 DBI 接口读取寄存器
 *
 * 如果平台驱动提供了自定义 read_dbi 回调则使用之，
 * 否则直接通过内存映射读取 dbi_base + reg。
 *
 * @param pci   DWC PCIe 实例
 * @param reg   寄存器偏移
 * @param size  读取大小 (1/2/4 字节)
 * @return 读取到的值
 */
u32 dw_pcie_read_dbi(struct dw_pcie *pci, u32 reg, size_t size)
{
    u32 val = 0;

    if (pci->ops && pci->ops->read_dbi) {
        return pci->ops->read_dbi(pci, pci->dbi_base, reg, size);
    }

    if (size == 4) {
        val = readl(pci->dbi_base + reg);
    } else if (size == 2) {
        val = readw(pci->dbi_base + reg);
    } else if (size == 1) {
        val = readb(pci->dbi_base + reg);
    }

    return val;
}

/**
 * @brief 通过 DBI 接口写入寄存器
 *
 * @param pci   DWC PCIe 实例
 * @param reg   寄存器偏移
 * @param size  写入大小 (1/2/4 字节)
 * @param val   要写入的值
 */
void dw_pcie_write_dbi(struct dw_pcie *pci, u32 reg, size_t size, u32 val)
{
    if (pci->ops && pci->ops->write_dbi) {
        pci->ops->write_dbi(pci, pci->dbi_base, reg, size, val);
        return;
    }

    if (size == 4) {
        writel(val, pci->dbi_base + reg);
    } else if (size == 2) {
        writew(val, pci->dbi_base + reg);
    } else if (size == 1) {
        writeb(val, pci->dbi_base + reg);
    }
}

/* ============================================================================
 * 链路管理
 * ============================================================================ */

/**
 * @brief 检查 PCIe 链路是否已建立
 *
 * 读取 PCIE_PORT_DEBUG1 寄存器，检查 LINK_UP 位为 1 且
 * LINK_IN_TRAINING 位为 0，表示链路已稳定建立。
 *
 * @param pci  DWC PCIe 实例
 * @return true 表示链路已建立，false 表示链路未建立
 */
bool dw_pcie_link_up(struct dw_pcie *pci)
{
    u32 val;

    if (pci->ops && pci->ops->link_up) {
        return pci->ops->link_up(pci);
    }

    val = dw_pcie_readl_dbi(pci, PCIE_PORT_DEBUG1);
    return ((val & PCIE_PORT_DEBUG1_LINK_UP) && (!(val & PCIE_PORT_DEBUG1_LINK_IN_TRAINING)));
}

/**
 * @brief 等待 PCIe 链路建立
 *
 * 轮询检查链路状态直到建立或超时。链路建立后，
 * 如果速率高于 5.0 GT/s (Gen2)，额外等待 100ms 以满足
 * PCIe 规范 r6.0 sec 6.6.1 的配置请求延迟要求。
 *
 * @param pci  DWC PCIe 实例
 * @return 0 链路已建立, -ETIMEDOUT 超时, -ENODEV 无设备
 */
int dw_pcie_wait_for_link(struct dw_pcie *pci)
{
    int retries;

    for (retries = 0; retries < PCIE_LINK_WAIT_MAX_RETRIES; retries++) {
        if (dw_pcie_link_up(pci)) {
            break;
        }
        mdelay(PCIE_LINK_WAIT_SLEEP_MS);
    }

    if (retries >= PCIE_LINK_WAIT_MAX_RETRIES) {
        u32 ltssm = dw_pcie_readl_dbi(pci, PCIE_PORT_DEBUG0) & PORT_LOGIC_LTSSM_STATE_MASK;

        if (ltssm == 0x0 || ltssm == 0x1) {
            /* Detect.Quiet / Detect.Active: 无设备 */
            printk(KERN_INFO "DWC PCIe: Device not found\n");
            return -ENODEV;
        }

        printk(KERN_ERR "DWC PCIe: Link failed (LTSSM=0x%x)\n", ltssm);
        return -ETIMEDOUT;
    }

    /* Gen3+ 需要额外等待 100ms */
    if (pci->max_link_speed > 2) {
        mdelay(100);
    }

    printk(KERN_INFO "DWC PCIe: Link up\n");
    return 0;
}

/* ============================================================================
 * iATU 管理
 * ============================================================================ */

/**
 * @brief 检测 iATU 能力
 *
 * 探测 DWC PCIe 控制器的 iATU (地址转译单元) 配置：
 * 1. 检测是否支持 unroll 模式 (v4.80a+)
 * 2. 统计出站和入站 iATU 窗口数
 * 3. 计算区域对齐和大小限制
 *
 * @param pci  DWC PCIe 实例
 */
void dw_pcie_iatu_detect(struct dw_pcie *pci)
{
    int max_region, ob, ib;
    u32 val, min;
    u64 max;

    val = dw_pcie_readl_dbi(pci, PCIE_ATU_VIEWPORT);
    if (val == 0xFFFFFFFF) {
        /* unroll 模式: viewport 返回全1，说明寄存器不存在 */
        set_bit(DW_PCIE_CAP_IATU_UNROLL, &pci->caps);

        max_region = pci->atu_size / 512;
        if (max_region > 256) {
            max_region = 256;
        }
    } else {
        /* viewport 模式 */
        pci->atu_base = pci->dbi_base + PCIE_ATU_VIEWPORT_BASE;

        dw_pcie_writel_dbi(pci, PCIE_ATU_VIEWPORT, 0xFF);
        max_region = dw_pcie_readl_dbi(pci, PCIE_ATU_VIEWPORT) + 1;
    }

    /* 探测出站窗口数 */
    for (ob = 0; ob < max_region; ob++) {
        dw_pcie_writel_atu_ob(pci, ob, PCIE_ATU_LOWER_TARGET, 0x11110000);
        val = dw_pcie_readl_atu_ob(pci, ob, PCIE_ATU_LOWER_TARGET);
        if (val != 0x11110000) {
            break;
        }
    }

    /* 探测入站窗口数 */
    for (ib = 0; ib < max_region; ib++) {
        dw_pcie_writel_atu_ib(pci, ib, PCIE_ATU_LOWER_TARGET, 0x11110000);
        val = dw_pcie_readl_atu_ib(pci, ib, PCIE_ATU_LOWER_TARGET);
        if (val != 0x11110000) {
            break;
        }
    }

    pci->num_ob_windows = ob;
    pci->num_ib_windows = ib;

    /* 计算对齐和限制 (简化: 使用默认值) */
    pci->region_align   = SZ_64K;
    pci->region_limit   = (u64)SZ_4G - 1;

    printk(
        KERN_INFO "DWC PCIe: iATU unroll=%s, ob=%u, ib=%u\n", test_bit(DW_PCIE_CAP_IATU_UNROLL, &pci->caps) ? "T" : "F", pci->num_ob_windows,
        pci->num_ib_windows);
}

/**
 * @brief 配置出站 iATU 窗口
 *
 * 将 CPU 侧物理地址范围映射到 PCI 地址空间。
 * 用于 MEM/IO/CFG 类型的地址转译。
 *
 * @param pci  DWC PCIe 实例
 * @param atu  出站 iATU 配置结构体
 * @return 0 成功, -ENOSPC 索引超限, -EINVAL 参数无效, -ETIMEDOUT 使能超时
 */
int dw_pcie_prog_outbound_atu(struct dw_pcie *pci, const struct dw_pcie_ob_atu_cfg *atu)
{
    u32 retries, val;
    u64 limit_addr;

    if (atu->index >= pci->num_ob_windows) {
        return -ENOSPC;
    }

    limit_addr = atu->parent_bus_addr + atu->size - 1;

    if (!atu->size || !IS_ALIGNED(atu->parent_bus_addr, pci->region_align) || !IS_ALIGNED(atu->pci_addr, pci->region_align)) {
        return -EINVAL;
    }

    /* 设置基地址 */
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_LOWER_BASE, lower_32_bits(atu->parent_bus_addr));
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_UPPER_BASE, upper_32_bits(atu->parent_bus_addr));

    /* 设置限制地址 */
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_LIMIT, lower_32_bits(limit_addr));

    /* 设置目标地址 */
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_LOWER_TARGET, lower_32_bits(atu->pci_addr));
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_UPPER_TARGET, upper_32_bits(atu->pci_addr));

    /* 设置控制寄存器 1: 类型 */
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_REGION_CTRL1, atu->type);

    /* 设置控制寄存器 2: 使能 */
    dw_pcie_writel_atu_ob(pci, atu->index, PCIE_ATU_REGION_CTRL2, PCIE_ATU_ENABLE);

    /* 等待 iATU 使能生效 */
    for (retries = 0; retries < LINK_WAIT_MAX_IATU_RETRIES; retries++) {
        val = dw_pcie_readl_atu_ob(pci, atu->index, PCIE_ATU_REGION_CTRL2);
        if (val & PCIE_ATU_ENABLE) {
            return 0;
        }
        mdelay(LINK_WAIT_IATU);
    }

    printk(KERN_ERR "DWC PCIe: Outbound iATU not enabled\n");
    return -ETIMEDOUT;
}

/**
 * @brief 禁用 iATU 窗口
 *
 * @param pci   DWC PCIe 实例
 * @param dir   方向 (PCIE_ATU_REGION_DIR_OB 或 IB)
 * @param index 窗口索引
 */
void dw_pcie_disable_atu(struct dw_pcie *pci, u32 dir, int index)
{
    dw_pcie_writel_atu(pci, dir, index, PCIE_ATU_REGION_CTRL2, 0);
}

/* ============================================================================
 * RC 主机管理
 * ============================================================================ */

/**
 * @brief 设置 DWC PCIe Root Complex
 *
 * 配置 RC 模式下的链路宽度和速率，清除 BAR 配置，
 * 为 PCI 总线扫描做准备。
 *
 * 1. 设置链路宽度 (num-lanes)
 * 2. 配置最大链路速率 (max-link-speed)
 * 3. 使能 DBI 只读写入，清除 BAR 0-5
 * 4. 配置 iATU 窗口
 *
 * @param pp  Root Port 上下文
 * @return 0 成功, 负数错误码
 */
int dw_pcie_setup_rc(struct dw_pcie_rp *pp)
{
    struct dw_pcie *pci = to_dw_pcie_from_pp(pp);
    u32             val;
    u8              offset;

    if (!pci->dbi_base) {
        return -EINVAL;
    }

    /* 1. 设置链路宽度 */
    if (pp->num_lanes > 0) {
        val = dw_pcie_readl_dbi(pci, PCIE_PORT_LINK_CONTROL);
        val &= ~PORT_LINK_MODE_MASK;
        switch (pp->num_lanes) {
            case 1:
                val |= PORT_LINK_MODE_1_LANES;
                break;
            case 2:
                val |= PORT_LINK_MODE_2_LANES;
                break;
            case 4:
                val |= PORT_LINK_MODE_4_LANES;
                break;
            case 8:
                val |= PORT_LINK_MODE_8_LANES;
                break;
            default:
                printk(KERN_ERR "DWC PCIe: Invalid num-lanes %d\n", pp->num_lanes);
                return -EINVAL;
        }
        dw_pcie_writel_dbi(pci, PCIE_PORT_LINK_CONTROL, val);

        /* 设置 Link Width Speed Control */
        val = dw_pcie_readl_dbi(pci, PCIE_LINK_WIDTH_SPEED_CONTROL);
        val &= ~PORT_LOGIC_LINK_WIDTH_MASK;
        val |= PORT_LOGIC_LINK_WIDTH(pp->num_lanes);
        dw_pcie_writel_dbi(pci, PCIE_LINK_WIDTH_SPEED_CONTROL, val);
    }

    /* 2. 使能 DBI 只读寄存器写入 (用于清除 BAR) */
    dw_pcie_dbi_ro_wr_en(pci);

    /* 清除 BAR 0-5 配置 */
    for (offset = PCI_BASE_ADDRESS_0; offset <= PCI_BASE_ADDRESS_5; offset += 4) {
        dw_pcie_writel_dbi(pci, offset, 0);
    }

    /* 清除 ROM BAR */
    dw_pcie_writel_dbi(pci, PCI_ROM_ADDRESS, 0);

    /* 禁用 DBI 只读写入 */
    dw_pcie_dbi_ro_wr_dis(pci);

    /* 3. 配置 iATU */
    dw_pcie_iatu_detect(pci);

    /* 禁用所有出站/入站 iATU 窗口 */
    for (val = 0; val < pci->num_ob_windows; val++) {
        dw_pcie_disable_atu(pci, PCIE_ATU_REGION_DIR_OB, val);
    }

    for (val = 0; val < pci->num_ib_windows; val++) {
        dw_pcie_disable_atu(pci, PCIE_ATU_REGION_DIR_IB, val);
    }

    printk(KERN_INFO "DWC PCIe: RC setup complete\n");
    return 0;
}

/**
 * @brief DWC PCIe 主机初始化
 *
 * 主机控制器驱动的初始化入口，完成以下工作：
 * 1. 设置 RC (链路宽度、BAR 清除、iATU)
 * 2. 启动链路训练
 * 3. 等待链路建立
 *
 * @param pp  Root Port 上下文
 * @return 0 成功, 负数错误码
 */
int dw_pcie_host_init(struct dw_pcie_rp *pp)
{
    struct dw_pcie *pci = to_dw_pcie_from_pp(pp);
    int             ret;

    /* 设置 RC */
    ret = dw_pcie_setup_rc(pp);
    if (ret) {
        printk(KERN_ERR "DWC PCIe: Failed to setup RC (%d)\n", ret);
        return ret;
    }

    /* 启动链路训练 */
    ret = dw_pcie_start_link(pci);
    if (ret) {
        printk(KERN_ERR "DWC PCIe: Failed to start link (%d)\n", ret);
        return ret;
    }

    /* 等待链路建立 */
    ret = dw_pcie_wait_for_link(pci);
    if (ret) {
        printk(KERN_WARNING "DWC PCIe: Link not up (%d)\n", ret);
        /* 链路未建立不一定是致命错误，某些平台可能需要后续配置 */
    }

    return 0;
}
