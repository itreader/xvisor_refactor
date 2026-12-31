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
 * @file early.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#include <asm/io.h>
#include <asm/pci-direct.h>
#include <asm/pci_x86.h>
#include <linux/kernel.h>
#include <linux/pci.h>

/* Direct PCI access. This is used for PCI accesses in early boot before
   the PCI subsystem works. */

/**
 * @brief 早期启动阶段以 PCI 机制一端口读取 32 位配置字
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 *
 * @return 返回从 0xCFC 端口读回的 32 位配置数据
 *
 * @note 先向地址端口 0xCF8 写入带使能位（0x80000000）的配置地址，
 *       再从数据端口 0xCFC 读取；供 PCI 子系统初始化之前使用
 */
uint32_t read_pci_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint32_t v;
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    v = inl(0xcfc);
    return v;
}

/**
 * @brief 早期启动阶段以 PCI 机制一端口读取 8 位配置字节
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 *
 * @return 返回从数据端口偏移 (offset & 3) 处读回的 8 位配置数据
 *
 * @note 写 0xCF8 选择配置地址后，按 offset 低 2 位在 0xCFC 上定位字节
 */
uint8_t read_pci_config_byte(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint8_t v;
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    v = inb(0xcfc + (offset & 3));
    return v;
}

/**
 * @brief 早期启动阶段以 PCI 机制一端口读取 16 位配置字
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 *
 * @return 返回从数据端口偏移 (offset & 2) 处读回的 16 位配置数据
 */
uint16_t read_pci_config_16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint16_t v;
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    v = inw(0xcfc + (offset & 2));
    return v;
}

/**
 * @brief 早期启动阶段以 PCI 机制一端口写入 32 位配置字
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 * @param[in] val    待写入的 32 位配置数据
 *
 * @note 先向 0xCF8 写入带使能位的配置地址，再向 0xCFC 写数据
 */
void write_pci_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val)
{
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    outl(val, 0xcfc);
}

/**
 * @brief 早期启动阶段以 PCI 机制一端口写入 8 位配置字节
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 * @param[in] val    待写入的 8 位配置数据
 *
 * @note 写 0xCF8 选择配置地址后，按 offset 低 2 位在 0xCFC 上定位字节写入
 */
void write_pci_config_byte(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t val)
{
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    outb(val, 0xcfc + (offset & 3));
}

/**
 * @brief 早期启动阶段以 PCI 机制一端口写入 16 位配置字
 *
 * @param[in] bus    PCI 总线号
 * @param[in] slot   设备槽位号
 * @param[in] func   功能号
 * @param[in] offset 配置空间字节偏移
 * @param[in] val    待写入的 16 位配置数据
 *
 * @note 写 0xCF8 选择配置地址后，按 offset 低 2 位在 0xCFC 上定位字写入
 */
void write_pci_config_16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val)
{
    outl(0x80000000 | (bus << 16) | (slot << 11) | (func << 8) | offset, 0xcf8);
    outw(val, 0xcfc + (offset & 2));
}

/**
 * @brief 判断是否允许使用早期 PCI 配置访问
 *
 * @return pci_probe 置有 PCI_PROBE_CONF1 且未置 PCI_PROBE_NOEARLY
 *         时返回 1，否则返回 0
 */
int early_pci_allowed(void)
{
    return (pci_probe & (PCI_PROBE_CONF1 | PCI_PROBE_NOEARLY)) == PCI_PROBE_CONF1;
}

/**
 * @brief 打印指定 PCI 设备功能的全部 256 字节配置空间
 *
 * @param[in] bus  PCI 总线号
 * @param[in] slot 设备槽位号
 * @param[in] func 功能号
 *
 * @note 以 4 字节为单位循环调用 read_pci_config 读取，每行按 16 字节
 *       分组输出十六进制值
 */
void early_dump_pci_device(uint8_t bus, uint8_t slot, uint8_t func)
{
    int      i;
    int      j;
    uint32_t val;

    printk(KERN_INFO "pci 0000:%02x:%02x.%d config space:", bus, slot, func);

    for (i = 0; i < 256; i += 4) {
        if (!(i & 0x0f)) {
            printk("\n  %02x:", i);
        }

        val = read_pci_config(bus, slot, func, i);

        for (j = 0; j < 4; j++) {
            printk(" %02x", val & 0xff);
            val >>= 8;
        }
    }

    printk("\n");
}

/**
 * @brief 在早期启动阶段转储全部 PCI 设备的配置空间
 *
 * @details 仅在 early_pci_allowed()（命令行给出 earlydump）时执行：遍历
 *          总线 0-255、设备 0-31、功能 0-7，读取 class/revision 寄存器，值为
 *          0xffffffff 的空槽跳过，其余按 16 字节一行打印 256 字节配置空间；
 *          功能 0 的 header type 未置多功能位时提前结束该设备的扫描。
 *
 * @note 全总线全功能扫描在无设备的总线上会产生大量无效配置周期，
 *       属代码现状，本批仅登记不改。
 */
void early_dump_pci_devices(void)
{
    unsigned bus, slot, func;

    if (!early_pci_allowed()) {
        return;
    }

    for (bus = 0; bus < 256; bus++) {
        for (slot = 0; slot < 32; slot++) {
            for (func = 0; func < 8; func++) {
                uint32_t class;
                uint8_t type;

                class = read_pci_config(bus, slot, func, PCI_CLASS_REVISION);

                if (class == 0xffffffff) {
                    continue;
                }

                early_dump_pci_device(bus, slot, func);

                /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (func == 0) {
                    type = read_pci_config_byte(bus, slot, func, PCI_HEADER_TYPE);

                    if (!(type & 0x80)) {
                        break;
                    }
                }
            }
        }
    }
}
