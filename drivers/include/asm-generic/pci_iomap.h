/**
 * @file pci_iomap.h
 * @brief PCI I/O 内存映射通用接口
 *
 * 提供 PCI BAR (基址寄存器) 的虚拟地址映射功能，
 * 支持内存映射和 I/O 端口两种类型的 BAR。
 */

#ifndef __ASM_GENERIC_PCI_IOMAP_H
#define __ASM_GENERIC_PCI_IOMAP_H

struct pci_dev;
#ifdef CONFIG_PCI
/**
 * @brief 为 PCI BAR 创建虚拟地址映射
 *
 * 将指定 PCI 设备的 BAR (内存或 I/O) 映射到虚拟地址空间，
 * 返回可用于读写的虚拟地址 cookie。
 *
 * @param dev  PCI 设备
 * @param bar  BAR 索引号 (0-5)
 * @param max  最大映射长度，0 表示映射整个 BAR
 * @return 成功返回映射后的虚拟地址，失败返回 NULL
 */
extern void __iomem *pci_iomap(struct pci_dev *dev, int bar, uint64_t max);

/**
 * @brief 为 PCI I/O 端口创建虚拟映射 (内部接口)
 *
 * 架构可覆盖此函数以实现自定义的 I/O 端口映射。
 * 不应直接调用，应使用 pci_iomap。
 *
 * @param dev   PCI 设备
 * @param port  I/O 端口基地址
 * @param nr    端口数量
 * @return 映射后的虚拟地址
 */
#ifdef CONFIG_NO_GENERIC_PCI_IOPORT_MAP
extern void __iomem *__pci_ioport_map(struct pci_dev *dev, uint64_t port, uint32_t nr);
#else
#define __pci_ioport_map(dev, port, nr) ioport_map((port), (nr))
#endif

#elif defined(CONFIG_GENERIC_PCI_IOMAP)
/**
 * @brief 未启用通用 PCI iomap 时的退化实现
 *
 * `CONFIG_GENERIC_PCI_IOMAP` 打开但没有架构实现时使用的桩：不建立任何映射。
 *
 * @param[in] dev 目标 PCI 设备（桩内未使用）
 * @param[in] bar 目标 BAR 索引（桩内未使用）
 * @param[in] max 期望映射长度（桩内未使用）
 * @return 恒为 NULL，调用方必须按映射失败处理
 */
static inline void __iomem */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
pci_iomap(struct pci_dev *dev, int bar, uint64_t max)
{
    return NULL;
}
#endif

#endif /* __ASM_GENERIC_IO_H */
