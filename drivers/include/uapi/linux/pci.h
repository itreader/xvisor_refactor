/**
 * @file pci.h (UAPI)
 * @brief PCI 用户空间接口定义
 *
 * 定义 PCI 设备号编码宏和 /proc/bus/pci ioctl 命令码，
 * 供用户空间程序与 PCI 子系统交互使用。
 */

#ifndef _UAPILINUX_PCI_H
#define _UAPILINUX_PCI_H

#if 0
#include <linux/pci_regs.h>      /* PCI 寄存器定义 */
#else
#include <uapi/linux/pci_regs.h> /* PCI 寄存器定义 */
#endif

/**
 * @brief PCI 设备功能号编码
 *
 * PCI 接口将多功能设备视为独立设备。
 * 每个设备的插槽/功能地址编码在一个字节中:
 *   - 位 7:3 = 插槽号 (slot, 5位, 最多32个插槽)
 *   - 位 2:0 = 功能号 (function, 3位, 最多8个功能)
 */

/** @brief 将插槽号和功能号编码为 devfn 值 */
#define PCI_DEVFN(slot, func) ((((slot) & 0x1f) << 3) | ((func) & 0x07))
/** @brief 从 devfn 值中提取插槽号 */
#define PCI_SLOT(devfn)       (((devfn) >> 3) & 0x1f)
/** @brief 从 devfn 值中提取功能号 */
#define PCI_FUNC(devfn)       ((devfn) & 0x07)

/* /proc/bus/pci/X/Y 节点的 ioctl 命令码 */
/** @brief PCI ioctl 基础值 */
#define PCIIOC_BASE           ('P' << 24 | 'C' << 16 | 'I' << 8)
/** @brief 获取 PCI 设备的控制器信息 */
#define PCIIOC_CONTROLLER     (PCIIOC_BASE | 0x00)
/** @brief 设置 mmap 状态为 I/O 空间 */
#define PCIIOC_MMAP_IS_IO     (PCIIOC_BASE | 0x01)
/** @brief 设置 mmap 状态为内存空间 */
#define PCIIOC_MMAP_IS_MEM    (PCIIOC_BASE | 0x02)
/** @brief 启用/禁用写合并 (write-combining) */
#define PCIIOC_WRITE_COMBINE  (PCIIOC_BASE | 0x03)

#endif /* _UAPILINUX_PCI_H */
