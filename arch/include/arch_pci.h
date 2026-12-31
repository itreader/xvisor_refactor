/**
 * @file arch_pci.h
 * @brief 架构相关 PCI 钩子函数声明
 *
 * 定义了所有架构必须实现的 PCI BIOS 钩子函数接口。
 * 每个架构 (x86/ARM/ARM64) 提供自己的实现。
 * 标记为 weak 的函数提供默认实现，架构可选择性覆盖。
 */

#ifndef __ARCH_PCI_H
#define __ARCH_PCI_H

struct pci_bus;
struct pci_dev;
struct pci_host_bridge;
struct resource;

/** @brief PCI I/O 端口起始地址 (架构特定实现提供) */
extern physical_addr_t pci_io_start;
/** @brief PCI 内存空间起始地址 (架构特定实现提供) */
extern physical_addr_t pci_mem_start;

/**
 * @brief 准备 PCI 根桥接器
 *
 * 架构特定的根桥接器初始化钩子。默认提供弱符号实现。
 *
 * @param bridge  PCI 主桥接器结构体
 * @return 成功返回 0，失败返回负数错误码
 * @note 架构特定版本可覆盖此弱符号
 */
int pcibios_root_bridge_prepare(struct pci_host_bridge *bridge);

/**
 * @brief PCI 总线架构特定修复
 *
 * 在每条总线探测后、检查其子设备之前调用。
 * 用于架构特定的总线配置修复。
 *
 * @param b  要修复的 PCI 总线
 */
void pcibios_fixup_bus(struct pci_bus *b);

/**
 * @brief 检查 PCI 总线的资源需求
 *
 * 架构特定的总线资源调查钩子。
 *
 * @param bus  PCI 总线
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_resource_survey_bus(struct pci_bus *bus);

/**
 * @brief 添加 PCI 总线钩子
 *
 * 在 PCI 总线添加到系统时调用的架构特定钩子。
 *
 * @param bus  被添加的 PCI 总线
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_add_bus(struct pci_bus *bus);

/**
 * @brief 移除 PCI 总线钩子
 *
 * 在 PCI 总线从系统移除时调用的架构特定钩子。
 *
 * @param bus  被移除的 PCI 总线
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_remove_bus(struct pci_bus *bus);

/**
 * @brief 调整 PCI 总线窗口对齐
 *
 * 返回指定类型资源的窗口对齐要求。
 *
 * @param bus   PCI 总线
 * @param type  资源类型 (IORESOURCE_IO 或 IORESOURCE_MEM)
 * @return 对齐值
 * @note 架构特定版本可覆盖此弱符号
 */
resource_size_t pcibios_window_alignment(struct pci_bus *bus, uint64_t type);

/**
 * @brief 设置 PCI 设备为总线主控
 *
 * 配置 PCI 设备的总线主控能力。
 *
 * @param dev  PCI 设备
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_set_master(struct pci_dev *dev);

/**
 * @brief 重置次要 PCI 总线
 *
 * 对连接到 PCI 桥的次要总线执行重置操作。
 *
 * @param dev  PCI 桥设备
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_reset_secondary_bus(struct pci_dev *dev);

/**
 * @brief 获取 PCI 设备的固件地址
 *
 * 从固件获取指定 PCI 设备的基址寄存器 (BAR) 地址。
 *
 * @param dev  PCI 设备
 * @param idx  BAR 索引
 * @return 固件地址，未找到时返回无效地址
 * @note 架构特定版本可覆盖此弱符号
 */
resource_size_t pcibios_retrieve_fw_addr(struct pci_dev *dev, int idx);

/**
 * @brief 更新 PCIe 设备重置状态
 *
 * 设置 PCIe 设备的重置状态 (正常、热重置、基本重置等)。
 *
 * @param dev    PCI 设备
 * @param state  目标重置状态
 * @return 成功返回 0，不支持返回负数错误码
 * @note 架构特定版本可覆盖此弱符号
 */
int pcibios_set_pcie_reset_state(struct pci_dev *dev, enum pcie_reset_state state);

/**
 * @brief 添加 PCI 设备钩子
 *
 * 在 PCI 设备添加到系统时调用的架构特定钩子。
 *
 * @param dev  PCI 设备
 * @return 成功返回 0，失败返回负数错误码
 * @note 架构特定版本可覆盖此弱符号
 */
int pcibios_add_device(struct pci_dev *dev);

/**
 * @brief 释放 PCI 设备钩子
 *
 * 在 PCI 设备从系统释放时调用的架构特定钩子。
 *
 * @param dev  PCI 设备
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_release_device(struct pci_dev *dev);

/**
 * @brief 启用 PCI 设备
 *
 * 启用 PCI 设备的资源 (内存和 I/O 空间)。
 *
 * @param dev   PCI 设备
 * @param mask  要启用的 BAR 资源掩码
 * @return 成功返回 0，失败返回负数错误码
 * @note 架构特定版本可覆盖此弱符号
 */
int pcibios_enable_device(struct pci_dev *dev, int mask);

/**
 * @brief 禁用 PCI 设备
 *
 * 禁用 PCI 设备的资源。
 *
 * @param dev  PCI 设备
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_disable_device(struct pci_dev *dev);

/**
 * @brief 惩罚传统 ISA IRQ
 *
 * 将指定的 ISA IRQ 标记为已被使用，避免 PCI IRQ 分配冲突。
 *
 * @param irq     ISA IRQ 号
 * @param active  是否当前活跃
 * @note 架构特定版本可覆盖此弱符号
 */
void pcibios_penalize_isa_irq(int irq, int active);

/**
 * @brief 处理 "pci=" 早期引导参数
 *
 * 解析 PCI 子系统的早期引导命令行参数。
 *
 * @param str  参数字符串
 * @return 解析后的剩余字符串
 * @note 架构特定版本可覆盖此弱符号
 */
char *pcibios_setup(char *str);

/**
 * @brief PCI 资源对齐
 *
 * 传统 ISA 设备需要资源重新对齐，此函数实现架构特定的
 * 资源对齐策略。
 *
 * @param data   调用者数据
 * @param res    资源
 * @param size   资源大小
 * @param align  对齐要求
 * @return 对齐后的起始地址
 */
resource_size_t pcibios_align_resource(void *, const struct resource *, resource_size_t, resource_size_t);

/**
 * @brief 检查是否应重新分配所有 PCI 总线号
 *
 * @return 返回非零值表示应重新分配所有总线号，返回 0 表示使用固件分配
 */
uint32_t pcibios_assign_all_busses(void);

#endif /* __ARCH_PCI_H */
