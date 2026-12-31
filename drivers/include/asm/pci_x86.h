/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file pci_x86.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * Derived work from Linux.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  Low-Level PCI Access for i386 machines.
 *
 *  (c) 1999 Martin Mares <mj@ucw.cz>
 */

#include <arch_types.h>
#include <libs/list.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/pci.h>
#include <linux/spinlock.h>

#undef DEBUG

#ifdef DEBUG
#define DBG(fmt, ...) printk(fmt, ##__VA_ARGS__)
#else
#define DBG(fmt, ...)                                                                                                                                \
    do {                                                                                                                                             \
        if (0)                                                                                                                                       \
            printk(fmt, ##__VA_ARGS__);                                                                                                              \
    } while (0)
#endif

/** @name x86 PCI 探测方式标志 */
/** @{ */
/** @brief 通过 BIOS 探测 PCI */
#define PCI_PROBE_BIOS              0x0001
/** @brief 通过 Type 1 配置机制 (0xCF8/0xCFC) 探测 PCI */
#define PCI_PROBE_CONF1             0x0002
/** @brief 通过 Type 2 配置机制探测 PCI */
#define PCI_PROBE_CONF2             0x0004
/** @brief 通过 MMCONFIG (内存映射配置) 探测 PCI */
#define PCI_PROBE_MMCONF            0x0008
/** @brief PCI 探测方式掩码 */
#define PCI_PROBE_MASK              0x000f
/** @brief 禁止早期 PCI 探测 */
#define PCI_PROBE_NOEARLY           0x0010
/** @} */

/** @name x86 PCI 配置选项标志 */
/** @{ */
/** @brief 不检查 PCI 设备 */
#define PCI_NO_CHECKS               0x0400
/** @brief 使用 PIRQ 掩码 */
#define PCI_USE_PIRQ_MASK           0x0800
/** @brief 分配 Option ROM */
#define PCI_ASSIGN_ROMS             0x1000
/** @brief BIOS IRQ 扫描 */
#define PCI_BIOS_IRQ_SCAN           0x2000
/** @brief 重新分配所有总线号 */
#define PCI_ASSIGN_ALL_BUSSES       0x4000
/** @brief 可跳过 ISA 对齐 */
#define PCI_CAN_SKIP_ISA_ALIGN      0x8000
/** @brief 使用 _CRS 资源信息 */
#define PCI_USE__CRS                0x10000
/** @brief 检查 AMD MMCONFIG 是否可用 */
#define PCI_CHECK_ENABLE_AMD_MMCONF 0x20000
/** @brief 具有 I/O ECS 能力 */
#define PCI_HAS_IO_ECS              0x40000
/** @brief 不分配 Option ROM */
#define PCI_NOASSIGN_ROMS           0x80000
/** @brief 根总线不使用 _CRS */
#define PCI_ROOT_NO_CRS             0x100000
/** @brief 不分配 BAR 资源 */
#define PCI_NOASSIGN_BARS           0x200000
/** @} */

/** @brief PCI 探测标志位，控制 PCI 子系统的探测和配置行为 */
extern uint32_t pci_probe;
/** @brief PIRQ 表地址，用于 x86 IRQ 路由 */
extern uint64_t pirq_table_addr;

/** @brief PCI BF 排序状态枚举，控制 PCI 设备的排序策略 */
enum pci_bf_sort_state {
    pci_bf_sort_default, /**<  默认排序 */
    pci_force_nobf,      /**<  强制不使用 breadth-first 排序 */
    pci_force_bf,        /**<  强制使用 breadth-first 排序 */
    pci_dmi_bf,          /**<  由 DMI 信息决定的 breadth-first 排序 */
};

/* pci-i386.c - x86 PCI 资源调查和初始化 */

/** @brief 执行 x86 PCI 资源调查和分配 */
void pcibios_resource_survey(void);
/** @brief 设置 x86 PCI 缓存行大小 */
void pcibios_set_cache_line_size(void);

/* pci-pc.c - PCI 探测和根总线操作 */

/** @brief 最后一条 PCI 总线号 (由 BIOS 探测设置) */
extern int            pcibios_last_bus;
/** @brief x86 PCI 根总线操作集 */
extern struct pci_ops pci_root_ops;

/** @brief 扫描指定的 PCI 总线 */
void pcibios_scan_specific_bus(int busn);

/* pci-irq.c - PCI IRQ 路由 */

/**
 * @brief x86 PCI IRQ 路由信息结构体
 *
 * 描述一个 PCI 插槽的 IRQ 路由信息，包括总线、设备功能号
 * 和四个 INTA-INTD 引脚的 IRQ 链接和可用 IRQ 位图。
 */
struct irq_info {
    uint8_t bus, devfn;               /**<  总线号、设备号和功能号 */

    struct {
        uint8_t  link;                /**<  IRQ 线路 ID (芯片组相关, 0=未路由) */
        uint16_t bitmap;              /**<  可用 IRQ 位图 */
    } __attribute__((packed)) irq[4]; /**<  四个 INT 引脚 (INTA-INTD) */

    uint8_t slot;                     /**<  插槽号, 0=板载设备 */
    uint8_t rfu;                      /**<  保留字段 */
} __attribute__((packed));

/**
 * @brief x86 PCI IRQ 路由表
 *
 * 描述系统中所有 PCI 设备的 IRQ 路由信息，对应 BIOS 的
 * $PIR 表。包含中断路由器信息和所有插槽的路由信息。
 */
struct irq_routing_table {
    uint32_t        signature;              /**<  PIRQ_SIGNATURE 签名 */
    uint16_t        version;                /**<  PIRQ_VERSION 版本号 */
    uint16_t        size;                   /**<  表格大小 (字节) */
    uint8_t         rtr_bus, rtr_devfn;     /**<  中断路由器的总线/设备位置 */
    uint16_t        exclusive_irqs;         /**<  专用于 PCI 的 IRQ */
    uint16_t        rtr_vendor, rtr_device; /**<  中断路由器的厂商/设备 ID */
    uint32_t        miniport_data;          /**<  miniport 数据 (未使用) */
    uint8_t         rfu[11];                /**<  保留字段 */
    uint8_t         checksum;               /**<  校验和 (模256应为0) */
    struct irq_info slots[0];               /**<  插槽 IRQ 信息数组 (可变长) */
} __attribute__((packed));

/** @brief PCI BIOS IRQ 掩码，指示哪些 IRQ 可用于 PCI 设备 */
extern uint32_t pcibios_irq_mask;

/** @brief PCI 配置空间访问自旋锁，保护并发配置空间访问 */
extern raw_spinlock_t pci_config_lock;

/** @brief PCI IRQ 启用回调函数指针 (架构特定实现) */
extern int (*pcibios_enable_irq)(struct pci_dev *dev);
/** @brief PCI IRQ 禁用回调函数指针 (架构特定实现) */
extern void (*pcibios_disable_irq)(struct pci_dev *dev);

extern bool mp_should_keep_irq(struct device *dev);

/**
 * @brief x86 PCI 原始配置空间操作接口
 *
 * 提供底层 PCI 配置空间的直接读写操作，
 * 不依赖 PCI 总线结构体。
 */
struct pci_raw_ops {
    /** @brief 读取 PCI 配置空间 */
    int (*read)(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *val);
    /** @brief 写入 PCI 配置空间 */
    int (*write)(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t val);
};

/** @brief 当前活动的 PCI 原始操作集 (标准配置空间, 0-255 字节) */
extern const struct pci_raw_ops *raw_pci_ops;
/** @brief 扩展 PCI 原始操作集 (扩展配置空间, 256-4095 字节) */
extern const struct pci_raw_ops *raw_pci_ext_ops;

/** @brief MMCONFIG (内存映射配置) 操作集 */
extern const struct pci_raw_ops pci_mmcfg;
/** @brief Type 1 配置机制 (0xCF8/0xCFC) 操作集 */
extern const struct pci_raw_ops pci_direct_conf1;
/** @brief CF9 端口安全标志，控制是否可使用 CF9 复位 */
extern bool                     port_cf9_safe;

/* arch_initcall 级别初始化函数 */
/** @brief 探测 PCI 直接访问机制 (conf1/conf2) */
extern int         pci_direct_probe(void);
/** @brief 初始化 PCI 直接访问 (type: 1=conf1, 2=conf2) */
extern void        pci_direct_init(int type);
/** @brief 初始化 PCI BIOS 访问 */
extern void        pci_pcbios_init(void);
/** @brief 通过 DMI 检查是否应使用 PCI 探测 */
extern void __init dmi_check_pciprobe(void);
/** @brief 通过 DMI 检查是否可跳过 ISA 对齐 */
extern void __init dmi_check_skip_isa_align(void);

/* 常用的 subsys_initcall 初始化函数 */
/** @brief ACPI PCI 初始化 */
extern int __init  pci_acpi_init(void);
/** @brief PCI BIOS IRQ 初始化 */
extern void __init pcibios_irq_init(void);
/** @brief PCI BIOS 子系统初始化 */
extern int __init  pcibios_init(void);
/** @brief PCI 传统初始化 */
extern int         pci_legacy_init(void);
/** @brief 修复 PCI IRQ 分配 */
extern void        pcibios_fixup_irqs(void);

/* pci-mmconfig.c - MMCONFIG (内存映射配置空间) */

/** @brief MMCFG 资源名称字符串长度 ("PCI MMCONFIG %04x [bus %02x-%02x]") */
#define PCI_MMCFG_RESOURCE_NAME_LEN (22 + 4 + 2 + 2)

/**
 * @brief x86 MMCONFIG 区域结构体
 *
 * 描述一个 MMCONFIG (Memory-Mapped Configuration) 区域，
 * 将 PCI Express 配置空间映射到内存地址空间。
 */
struct pci_mmcfg_region {
    list_head_t     list;                              /**<  链表节点，链接多个 MMCFG 区域 */
    struct resource res;                               /**<  内存资源描述 */
    uint64_t        address;                           /**<  MMCFG 区域的物理基地址 */
    char __iomem   *virt;                              /**<  ioremap 后的虚拟地址 */
    uint16_t        segment;                           /**<  PCI 段号 */
    uint8_t         start_bus;                         /**<  起始总线号 */
    uint8_t         end_bus;                           /**<  结束总线号 */
    char            name[PCI_MMCFG_RESOURCE_NAME_LEN]; /**<  资源名称字符串 */
};

/** @brief 初始化 MMCONFIG 架构层 */
extern int __init               pci_mmcfg_arch_init(void);
/** @brief 释放 MMCONFIG 架构层资源 */
extern void __init              pci_mmcfg_arch_free(void);
/** @brief 映射指定的 MMCONFIG 区域到虚拟地址空间 */
extern int                      pci_mmcfg_arch_map(struct pci_mmcfg_region *cfg);
/** @brief 解除 MMCONFIG 区域的虚拟地址映射 */
extern void                     pci_mmcfg_arch_unmap(struct pci_mmcfg_region *cfg);
/** @brief 插入新的 MMCONFIG 区域 */
extern int                      pci_mmconfig_insert(struct device *dev, uint16_t seg, uint8_t start, uint8_t end, phys_addr_t addr);
/** @brief 删除指定的 MMCONFIG 区域 */
extern int                      pci_mmconfig_delete(uint16_t seg, uint8_t start, uint8_t end);
/** @brief 查找覆盖指定段和总线的 MMCONFIG 区域 */
extern struct pci_mmcfg_region *pci_mmconfig_lookup(int segment, int bus);

/** @brief MMCFG 区域链表头 */
extern list_head_t pci_mmcfg_list;

/** @brief 从总线号计算 MMCFG 地址偏移 (每总线占 1MB) */
#define PCI_MMCFG_BUS_OFFSET(bus) ((bus) << 20)

/*
 * AMD Fam10h CPU 存在 bug，无法通过普通 IOMEM 访问其北桥的
 * MMIO 配置空间，必须使用以下特殊的 mmio-config 访问函数。
 * 请使用 pci_config_* 系列函数，不要直接使用其他 IOMEM 访问。
 */

/** @brief MMIO 配置空间字节读取 (AMD Fam10h 兼容) */
static inline unsigned char mmio_config_readb(void __iomem *pos)
{
    uint8_t val;
    asm volatile("movb (%1),%%al" : "=a"(val) : "r"(pos));
    return val;
}

/** @brief MMIO 配置空间字读取 (AMD Fam10h 兼容) */
static inline unsigned short mmio_config_readw(void __iomem *pos)
{
    uint16_t val;
    asm volatile("movw (%1),%%ax" : "=a"(val) : "r"(pos));
    return val;
}

/** @brief MMIO 配置空间双字读取 (AMD Fam10h 兼容) */
static inline uint32_t mmio_config_readl(void __iomem *pos)
{
    uint32_t val;
    asm volatile("movl (%1),%%eax" : "=a"(val) : "r"(pos));
    return val;
}

/** @brief MMIO 配置空间字节写入 (AMD Fam10h 兼容) */
static inline void mmio_config_writeb(void __iomem *pos, uint8_t val)
{
    asm volatile("movb %%al,(%1)" : : "a"(val), "r"(pos) : "memory");
}

/** @brief MMIO 配置空间字写入 (AMD Fam10h 兼容) */
static inline void mmio_config_writew(void __iomem *pos, uint16_t val)
{
    asm volatile("movw %%ax,(%1)" : : "a"(val), "r"(pos) : "memory");
}

/** @brief MMIO 配置空间双字写入 (AMD Fam10h 兼容) */
static inline void mmio_config_writel(void __iomem *pos, uint32_t val)
{
    asm volatile("movl %%eax,(%1)" : : "a"(val), "r"(pos) : "memory");
}

#ifdef CONFIG_PCI
#ifdef CONFIG_ACPI
#define x86_default_pci_init pci_acpi_init
#else
#define x86_default_pci_init pci_legacy_init
#endif
#define x86_default_pci_init_irq   pcibios_irq_init
#define x86_default_pci_fixup_irqs pcibios_fixup_irqs
#else
#define x86_default_pci_init       NULL
#define x86_default_pci_init_irq   NULL
#define x86_default_pci_fixup_irqs NULL
#endif
