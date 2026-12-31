/**
 * @file pci-bridge.h
 * @brief PCI 桥接器通用标志和配置接口
 *
 * 定义 PCI/PCIe 桥接器扫描和资源配置的全局标志位，
 * 用于控制 PCI 子系统的资源分配策略。
 */

#ifndef _ASM_GENERIC_PCI_BRIDGE_H
#define _ASM_GENERIC_PCI_BRIDGE_H

#ifdef __KERNEL__

/**
 * @brief PCI 桥接器扫描和配置标志枚举
 *
 * 这些标志控制 PCI 子系统的资源分配、总线编号和扫描行为。
 */
enum {
    /** @brief 强制重新分配所有资源 (完全忽略固件设置) */
    PCI_REASSIGN_ALL_RSRC   = 0x00000001,

    /** @brief 重新分配所有总线号 */
    PCI_REASSIGN_ALL_BUS    = 0x00000002,

    /** @brief 仅探测不分配，使用固件现有设置 */
    PCI_PROBE_ONLY          = 0x00000004,

    /** @brief 可跳过 ISA 对齐 (除非桥接器启用了 ISA 转发) */
    PCI_CAN_SKIP_ISA_ALIGN  = 0x00000008,

    /** @brief 在 /proc 中启用域号显示 */
    PCI_ENABLE_PROC_DOMAINS = 0x00000010,

    /** @brief 域号为 0 时使用兼容模式 (不显示域号) */
    PCI_COMPAT_DOMAIN_0     = 0x00000020,

    /** @brief PCIe 下游端口扫描所有设备 (而不仅是设备0) */
    PCI_SCAN_ALL_PCIE_DEVS  = 0x00000040,
};

#ifdef CONFIG_PCI
/** @brief PCI 全局标志位，控制 PCI 子系统的扫描和资源分配行为 */
extern uint32_t pci_flags;

/**
 * @brief 设置 PCI 全局标志位
 * @param flags  新的标志值 (覆盖原有设置)
 */
static inline void pci_set_flags(int flags)
{
    pci_flags = flags;
}

/**
 * @brief 添加 PCI 标志位 (置位)
 * @param flags  要设置的标志位掩码
 */
static inline void pci_add_flags(int flags)
{
    pci_flags |= flags;
}

/**
 * @brief 清除 PCI 标志位
 * @param flags  要清除的标志位掩码
 */
static inline void pci_clear_flags(int flags)
{
    pci_flags &= ~flags;
}

/**
 * @brief 检查指定 PCI 标志位是否设置
 * @param flag  要检查的标志位
 * @return 已设置返回非零值，未设置返回 0
 */
static inline int pci_has_flag(int flag)
{
    return pci_flags & flag;
}
#else
static inline void pci_set_flags(int flags) {}

static inline void pci_add_flags(int flags) {}

static inline void pci_clear_flags(int flags) {}

/**
 * @brief 未启用 PCI 时检查全局 PCI 标志位的退化实现
 *
 * `CONFIG_PCI` 关闭分支下的桩：不读取任何状态，恒定报告标志位未设置，
 * 因此依赖 `pci_ide`、`pci_probe` 等标志的上游代码一律走"能力不可用"路径。
 *
 * @param[in] flag 待检查的 `PCI_FLAG_*` 位
 * @return 恒为 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int pci_has_flag(int flag)
{
    return 0;
}
#endif /* CONFIG_PCI */

#endif /* __KERNEL__ */
#endif /* _ASM_GENERIC_PCI_BRIDGE_H */
