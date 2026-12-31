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
 * @file pci-direct.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#ifndef _ASM_X86_PCI_DIRECT_H
#define _ASM_X86_PCI_DIRECT_H

#include <linux/types.h>

/**
 * @defgroup pci_direct PCI 直接配置空间访问 (x86 早期引导)
 * @ingroup pci
 * @brief x86 架构早期引导阶段的 PCI 配置空间直接访问接口
 *
 * 这些函数在 PCI 子系统初始化之前使用，通过 x86 的 I/O 端口
 * (0xCF8/0xCFC) 直接读写 PCI 配置空间。仅用于早期引导和调试。
 * @{
 */

/**
 * @brief 读取 PCI 配置空间的 32 位双字
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽 (设备) 号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移 (必须4字节对齐)
 * @return 读取到的 32 位配置值
 */
extern uint32_t read_pci_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);

/**
 * @brief 读取 PCI 配置空间的 8 位字节
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移
 * @return 读取到的 8 位配置值
 */
extern uint8_t read_pci_config_byte(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);

/**
 * @brief 读取 PCI 配置空间的 16 位字
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移 (必须2字节对齐)
 * @return 读取到的 16 位配置值
 */
extern uint16_t read_pci_config_16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);

/**
 * @brief 写入 PCI 配置空间的 32 位双字
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移
 * @param val    要写入的 32 位值
 */
extern void write_pci_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);

/**
 * @brief 写入 PCI 配置空间的 8 位字节
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移
 * @param val    要写入的 8 位值
 */
extern void write_pci_config_byte(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t val);

/**
 * @brief 写入 PCI 配置空间的 16 位字
 * @param bus    PCI 总线号
 * @param slot   PCI 插槽号
 * @param func   PCI 功能号
 * @param offset 配置空间内的寄存器偏移
 * @param val    要写入的 16 位值
 */
extern void write_pci_config_16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val);

/**
 * @brief 检查早期 PCI 访问是否被允许
 * @return 允许返回非零值，否则返回 0
 */
extern int early_pci_allowed(void);

/** @brief PCI 早期调试转储寄存器掩码，控制哪些寄存器需要转储 */
extern uint32_t pci_early_dump_regs;

/**
 * @brief 转储指定 PCI 设备的配置寄存器 (早期调试用)
 * @param bus  PCI 总线号
 * @param slot PCI 插槽号
 * @param func PCI 功能号
 */
extern void early_dump_pci_device(uint8_t bus, uint8_t slot, uint8_t func);

/**
 * @brief 转储所有 PCI 设备的配置寄存器 (早期调试用)
 *
 * 遍历所有总线上的所有 PCI 设备并转储其配置空间。
 */
extern void early_dump_pci_devices(void);

/** @} */ /* end of pci_direct group */
#endif    /* _ASM_X86_PCI_DIRECT_H */
