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
 * @file pcie-designware.h
 * @brief Synopsys DesignWare PCIe 主机控制器驱动头文件
 *
 * 定义 DWC PCIe IP 核心的寄存器偏移、数据结构和函数原型。
 * 仅支持 Root Complex (RC) 模式，不包含 EP/EDMA/debugfs。
 *
 * 参考 Linux 内核: drivers/pci/controller/dwc/pcie-designware.h
 * Copyright (C) 2013 Samsung Electronics Co., Ltd.
 */

#ifndef _PCIE_DESIGNWARE_H
#define _PCIE_DESIGNWARE_H

#include <linux/types.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/pci.h>
#include <linux/delay.h>

/* ============================================================================
 * DWC PCIe IP 核心版本定义
 * ============================================================================ */

#define DW_PCIE_VER_460A                  0x3436302a
#define DW_PCIE_VER_470A                  0x3437302a
#define DW_PCIE_VER_480A                  0x3438302a
#define DW_PCIE_VER_490A                  0x3439302a
#define DW_PCIE_VER_500A                  0x3530302a
#define DW_PCIE_VER_520A                  0x3532302a
#define DW_PCIE_VER_540A                  0x3534302a

/* ============================================================================
 * Synopsys 特定端口逻辑寄存器
 * ============================================================================ */

#define PCIE_PORT_LINK_CONTROL            0x710
#define PORT_LINK_DLL_LINK_EN             BIT(5)
#define PORT_LINK_FAST_LINK_MODE          BIT(7)
#define PORT_LINK_MODE_MASK               GENMASK(21, 16)
#define PORT_LINK_MODE(n)                 FIELD_PREP(PORT_LINK_MODE_MASK, n)
#define PORT_LINK_MODE_1_LANES            PORT_LINK_MODE(0x1)
#define PORT_LINK_MODE_2_LANES            PORT_LINK_MODE(0x3)
#define PORT_LINK_MODE_4_LANES            PORT_LINK_MODE(0x7)
#define PORT_LINK_MODE_8_LANES            PORT_LINK_MODE(0xf)

#define PCIE_PORT_DEBUG0                  0x728
#define PORT_LOGIC_LTSSM_STATE_MASK       0x3f
#define PORT_LOGIC_LTSSM_STATE_L0         0x11

#define PCIE_PORT_DEBUG1                  0x72C
#define PCIE_PORT_DEBUG1_LINK_UP          BIT(4)
#define PCIE_PORT_DEBUG1_LINK_IN_TRAINING BIT(29)

#define PCIE_LINK_WIDTH_SPEED_CONTROL     0x80C
#define PORT_LOGIC_SPEED_CHANGE           BIT(17)
#define PORT_LOGIC_LINK_WIDTH_MASK        GENMASK(12, 8)
#define PORT_LOGIC_LINK_WIDTH(n)          FIELD_PREP(PORT_LOGIC_LINK_WIDTH_MASK, n)

#define PCIE_VERSION_NUMBER               0x8F8
#define PCIE_VERSION_TYPE                 0x8FC

#define PCIE_MISC_CONTROL_1_OFF           0x8BC
#define PCIE_DBI_RO_WR_EN                 BIT(0)

/* ============================================================================
 * iATU (地址转译单元) 寄存器定义
 *
 * DWC PCIe v4.80a 之前使用 viewport 间接访问;
 * v4.80a+ 使用 unroll 直接访问。两种模式均支持。
 * ============================================================================ */

/* iATU viewport 模式 (v4.80a 之前) */
#define PCIE_ATU_VIEWPORT                 0x900
#define PCIE_ATU_REGION_DIR_IB            BIT(31)
#define PCIE_ATU_REGION_DIR_OB            0

/* iATU unroll 基地址 (v4.80a+) */
#define PCIE_ATU_VIEWPORT_BASE            0x904
#define PCIE_ATU_UNROLL_BASE(dir, index)  (((index) << 9) | ((dir == PCIE_ATU_REGION_DIR_IB) ? BIT(8) : 0))
#define PCIE_ATU_VIEWPORT_SIZE            0x2C

/* iATU 区域寄存器偏移 */
#define PCIE_ATU_REGION_CTRL1             0x000
#define PCIE_ATU_TYPE_MEM                 0x0
#define PCIE_ATU_TYPE_IO                  0x2
#define PCIE_ATU_TYPE_CFG0                0x4
#define PCIE_ATU_TYPE_CFG1                0x5
#define PCIE_ATU_TYPE_MSG                 0x10
#define PCIE_ATU_FUNC_NUM(pf)             ((pf) << 20)

#define PCIE_ATU_REGION_CTRL2             0x004
#define PCIE_ATU_ENABLE                   BIT(31)
#define PCIE_ATU_BAR_MODE_ENABLE          BIT(30)
#define PCIE_ATU_CFG_SHIFT_MODE_ENABLE    BIT(28)
#define PCIE_ATU_FUNC_NUM_MATCH_EN        BIT(19)

#define PCIE_ATU_LOWER_BASE               0x008
#define PCIE_ATU_UPPER_BASE               0x00C
#define PCIE_ATU_LIMIT                    0x010
#define PCIE_ATU_LOWER_TARGET             0x014
#define PCIE_ATU_UPPER_TARGET             0x018

/* iATU unroll 寄存器偏移 */
#define PCIE_ATU_UNR_REGION_CTRL1         0x00
#define PCIE_ATU_UNR_REGION_CTRL2         0x04
#define PCIE_ATU_UNR_LOWER_BASE           0x08
#define PCIE_ATU_UNR_UPPER_BASE           0x0C
#define PCIE_ATU_UNR_LOWER_LIMIT          0x10
#define PCIE_ATU_UNR_LOWER_TARGET         0x14
#define PCIE_ATU_UNR_UPPER_TARGET         0x18

/* iATU 等待参数 */
#define LINK_WAIT_MAX_IATU_RETRIES        5
#define LINK_WAIT_IATU                    9

/* ============================================================================
 * MSI 寄存器定义
 * ============================================================================ */

#define PCIE_MSI_ADDR_LO                  0x820
#define PCIE_MSI_ADDR_HI                  0x824
#define PCIE_MSI_INTR0_ENABLE             0x828
#define PCIE_MSI_INTR0_MASK               0x82C
#define PCIE_MSI_INTR0_STATUS             0x830

#define MAX_MSI_IRQS                      256
#define MAX_MSI_IRQS_PER_CTRL             32
#define MAX_MSI_CTRLS                     (MAX_MSI_IRQS / MAX_MSI_IRQS_PER_CTRL)
#define MSI_REG_CTRL_BLOCK_SIZE           12
#define MSI_DEF_NUM_VECTORS               32

/* ============================================================================
 * Gen3/Gen4 相关寄存器
 * ============================================================================ */

#define GEN3_RELATED_OFF                  0x890
#define GEN3_RELATED_OFF_EQ_PHASE_2_3     BIT(9)

#define GEN3_EQ_CONTROL_OFF               0x8A8

/* 最大 iATU 窗口数 */
#define MAX_IATU_IN                       256
#define MAX_IATU_OUT                      256

/* 默认 DBI 到 ATU 偏移 */
#define DEFAULT_DBI_ATU_OFFSET            (0x3 << 20)

/* ============================================================================
 * DWC PCIe 能力标志
 * ============================================================================ */

#define DW_PCIE_CAP_IATU_UNROLL           1

/* ============================================================================
 * 数据结构定义
 * ============================================================================ */

struct dw_pcie;

/**
 * @brief DWC PCIe 出站 iATU 配置
 */
struct dw_pcie_ob_atu_cfg {
    int index;           /**< iATU 窗口索引 */
    int type;            /**< 窗口类型 (MEM/IO/CFG) */
    u64 parent_bus_addr; /**< CPU 侧物理地址 */
    u64 pci_addr;        /**< PCI 侧地址 */
    u64 size;            /**< 窗口大小 */
};

/**
 * @brief DWC PCIe Root Port 上下文
 *
 * 保存主机控制器的运行时状态，包括 DBI/iATU 寄存器基地址、
 * iATU 窗口配置、中断资源和 ECAM 配置窗口。
 */
struct dw_pcie_rp {
    u64           cfg0_base;    /**< 配置空间 0 物理基地址 */
    void __iomem *va_cfg0_base; /**< 配置空间 0 虚拟地址 */
    u32           cfg0_size;    /**< 配置空间 0 大小 */
    int           irq;          /**< 中断号 */
    int           num_lanes;    /**< 链路宽度 */
    int           link_gen;     /**< 链路速率代数 (1/2/3/4/5) */
};

/**
 * @brief DWC PCIe 操作回调集
 *
 * 平台驱动可覆盖 DBI 读写和链路控制操作。
 */
struct dw_pcie_ops {
    /** CPU 地址修正 (CPU 地址到 iATU 输入地址) */
    u64 (*cpu_addr_fixup)(struct dw_pcie *pci, u64 cpu_addr);
    /** DBI 寄存器读取 */
    u32 (*read_dbi)(struct dw_pcie *pci, void __iomem *base, u32 reg, size_t size);
    /** DBI 寄存器写入 */
    void (*write_dbi)(struct dw_pcie *pci, void __iomem *base, u32 reg, size_t size, u32 val);
    /** DBI2 寄存器写入 */
    void (*write_dbi2)(struct dw_pcie *pci, void __iomem *base, u32 reg, size_t size, u32 val);
    /** 检查链路是否已建立 */
    bool (*link_up)(struct dw_pcie *pci);
    /** 启动链路训练 */
    int (*start_link)(struct dw_pcie *pci);
    /** 停止链路 */
    void (*stop_link)(struct dw_pcie *pci);
};

/**
 * @brief DWC PCIe 主结构体
 *
 * 描述一个完整的 DWC PCIe 控制器实例，包括寄存器基地址、
 * iATU 配置、版本信息和 Root Port 上下文。
 */
struct dw_pcie {
    void __iomem             *dbi_base;       /**< DBI 寄存器虚拟基地址 */
    physical_addr_t           dbi_phys_addr;  /**< DBI 寄存器物理基地址 */
    void __iomem             *atu_base;       /**< iATU 寄存器虚拟基地址 */
    u32                       num_ib_windows; /**< 入站 iATU 窗口数 */
    u32                       num_ob_windows; /**< 出站 iATU 窗口数 */
    u32                       region_align;   /**< iATU 区域对齐 */
    u64                       region_limit;   /**< iATU 区域大小限制 */
    struct dw_pcie_rp         pp;             /**< Root Port 上下文 */
    const struct dw_pcie_ops *ops;            /**< 操作回调 */
    u32                       version;        /**< IP 版本号 */
    unsigned long             caps;           /**< 能力标志位图 */
    int                       num_lanes;      /**< 链路宽度 */
    int                       max_link_speed; /**< 最大链路速率 */
};

/* ============================================================================
 * 辅助宏
 * ============================================================================ */

/** 从 Root Port 指针获取 dw_pcie 结构体 */
#define to_dw_pcie_from_pp(port) container_of((port), struct dw_pcie, pp)

/* ============================================================================
 * 核心函数声明
 * ============================================================================ */

/* DBI 寄存器访问 */
u32  dw_pcie_read_dbi(struct dw_pcie *pci, u32 reg, size_t size);
void dw_pcie_write_dbi(struct dw_pcie *pci, u32 reg, size_t size, u32 val);

/* 链路管理 */
bool dw_pcie_link_up(struct dw_pcie *pci);
int  dw_pcie_wait_for_link(struct dw_pcie *pci);

/* iATU 管理 */
void dw_pcie_iatu_detect(struct dw_pcie *pci);
int  dw_pcie_prog_outbound_atu(struct dw_pcie *pci, const struct dw_pcie_ob_atu_cfg *atu);
void dw_pcie_disable_atu(struct dw_pcie *pci, u32 dir, int index);

/* RC 主机管理 */
int dw_pcie_setup_rc(struct dw_pcie_rp *pp);
int dw_pcie_host_init(struct dw_pcie_rp *pp);

/* ============================================================================
 * Inline 便捷函数
 * ============================================================================ */

/**
 * @brief 32位 DBI 读取
 * @param pci  DWC PCIe 实例
 * @param reg  寄存器偏移
 * @return 读取到的 32 位值
 */
static inline u32 dw_pcie_readl_dbi(struct dw_pcie *pci, u32 reg)
{
    return dw_pcie_read_dbi(pci, reg, 0x4);
}

/**
 * @brief 32位 DBI 写入
 * @param pci  DWC PCIe 实例
 * @param reg  寄存器偏移
 * @param val  要写入的 32 位值
 */
static inline void dw_pcie_writel_dbi(struct dw_pcie *pci, u32 reg, u32 val)
{
    dw_pcie_write_dbi(pci, reg, 0x4, val);
}

/**
 * @brief 16位 DBI 读取
 */
static inline u16 dw_pcie_readw_dbi(struct dw_pcie *pci, u32 reg)
{
    return dw_pcie_read_dbi(pci, reg, 0x2);
}

/**
 * @brief 16位 DBI 写入
 */
static inline void dw_pcie_writew_dbi(struct dw_pcie *pci, u32 reg, u16 val)
{
    dw_pcie_write_dbi(pci, reg, 0x2, val);
}

/**
 * @brief 8位 DBI 读取
 */
static inline u8 dw_pcie_readb_dbi(struct dw_pcie *pci, u32 reg)
{
    return dw_pcie_read_dbi(pci, reg, 0x1);
}

/**
 * @brief 8位 DBI 写入
 */
static inline void dw_pcie_writeb_dbi(struct dw_pcie *pci, u32 reg, u8 val)
{
    dw_pcie_write_dbi(pci, reg, 0x1, val);
}

/**
 * @brief 启用 DBI 只读寄存器写入
 *
 * 设置 PCIE_MISC_CONTROL_1_OFF 寄存器中的 PCIE_DBI_RO_WR_EN 位，
 * 允许写入只读的 DBI 配置寄存器 (如 BAR 大小寄存器)。
 *
 * @param pci  DWC PCIe 实例
 */
static inline void dw_pcie_dbi_ro_wr_en(struct dw_pcie *pci)
{
    u32 val;

    val = dw_pcie_readl_dbi(pci, PCIE_MISC_CONTROL_1_OFF);
    val |= PCIE_DBI_RO_WR_EN;
    dw_pcie_writel_dbi(pci, PCIE_MISC_CONTROL_1_OFF, val);
}

/**
 * @brief 禁用 DBI 只读寄存器写入
 *
 * @param pci  DWC PCIe 实例
 */
static inline void dw_pcie_dbi_ro_wr_dis(struct dw_pcie *pci)
{
    u32 val;

    val = dw_pcie_readl_dbi(pci, PCIE_MISC_CONTROL_1_OFF);
    val &= ~PCIE_DBI_RO_WR_EN;
    dw_pcie_writel_dbi(pci, PCIE_MISC_CONTROL_1_OFF, val);
}

/**
 * @brief 启动链路训练
 *
 * 委托给平台驱动的 start_link 回调。
 *
 * @param pci  DWC PCIe 实例
 * @return 成功返回 0，失败返回负数错误码
 */
static inline int dw_pcie_start_link(struct dw_pcie *pci)
{
    if (pci->ops && pci->ops->start_link) {
        return pci->ops->start_link(pci);
    }

    return 0;
}

/**
 * @brief 停止链路
 *
 * @param pci  DWC PCIe 实例
 */
static inline void dw_pcie_stop_link(struct dw_pcie *pci)
{
    if (pci->ops && pci->ops->stop_link) {
        pci->ops->stop_link(pci);
    }
}

#endif /* _PCIE_DESIGNWARE_H */
