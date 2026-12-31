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
 * @file rom.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 设备 ROM 的使能、映射与长度解析
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * drivers/pci/rom.c
 *
 * (C) Copyright 2004 Jon Smirl <jonsmirl@yahoo.com>
 * (C) Copyright 2004 Silicon Graphics, Inc. Jesse Barnes <jbarnes@sgi.com>
 *
 * PCI ROM access routines
 */
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>

#include "pci.h"

/**
 * @brief 打开设备 ROM 的地址译码
 *
 * @details 取 ROM 资源换算成总线地址，读回 ROM BAR，清掉地址掩码位后写入
 *          总线地址并置使能位。某些设备让 ROM 与其他资源共用译码器，打开
 *          ROM 可能同时影响 MMIO 或其他存储访问。
 *
 * @param[in] pdev 目标设备
 * @return 0 表示写入完成；ROM 资源未设置时返回 -1
 *
 * @note ROM 资源为空时用 -1 而不是标准错误码，配置空间读写结果也未检查；
 *       总线地址直接或进 32 位寄存器，高位会被截断。
 *       属代码现状，本批仅登记不改。
 */
int pci_enable_rom(struct pci_dev *pdev)
{
    struct resource      *res = pdev->resource + PCI_ROM_RESOURCE;
    struct pci_bus_region region;
    uint32_t              rom_addr;

    if (!res->flags) {
        return -1;
    }

    pcibios_resource_to_bus(pdev->bus, &region, res);
    pci_read_config_dword(pdev, pdev->rom_base_reg, &rom_addr);
    rom_addr &= ~PCI_ROM_ADDRESS_MASK;
    rom_addr |= region.start | PCI_ROM_ADDRESS_ENABLE;
    pci_write_config_dword(pdev, pdev->rom_base_reg, rom_addr);
    return 0;
}

EXPORT_SYMBOL_GPL(pci_enable_rom);

/**
 * @brief 关闭设备 ROM 的地址译码
 *
 * @details 读回 ROM BAR，清除使能位后再写回，地址字段保持不变。
 *
 * @param[in] pdev 目标设备
 */
void pci_disable_rom(struct pci_dev *pdev)
{
    uint32_t rom_addr;
    pci_read_config_dword(pdev, pdev->rom_base_reg, &rom_addr);
    rom_addr &= ~PCI_ROM_ADDRESS_ENABLE;
    pci_write_config_dword(pdev, pdev->rom_base_reg, rom_addr);
}

EXPORT_SYMBOL_GPL(pci_disable_rom);

/**
 * @brief 解析 ROM 镜像头，算出真实镜像长度
 *
 * @details 逐个镜像检查 55 AA 标识，按偏移 24 处的指针找到 PCI 数据
 *          结构并校验 PCIR 签名，读取镜像长度（以 512 字节为单位）与
 *          最后一镜像标志，直到遇到最后一块；最终长度被限制在窗口大小内。
 *
 * @param[in] pdev 目标设备，仅用于打印错误
 * @param[in] rom  已映射的 ROM 首地址
 * @param[in] size PCI 窗口大小
 * @return 不超过窗口大小的真实镜像长度
 *
 * @note 指针与长度字段都未按 size 做边界检查，畸形 ROM 可让循环读出
 *       映射范围之外。属代码现状，本批仅登记不改。
 */
size_t pci_get_rom_size(struct pci_dev *pdev, void __iomem *rom, size_t size)
{
    void __iomem *image;
    int           last_image;

    image = rom;

    do {
        void __iomem *pds;

        /* Standard PCI ROMs start out with these bytes 55 AA */
        if (readb(image) != 0x55) {
            dev_err(&pdev->dev, "Invalid ROM contents\n");
            break;
        }

        if (readb(image + 1) != 0xAA) {
            break;
        }

        /* get the PCI data structure and check its signature */
        pds = image + readw(image + 24);

        if (readb(pds) != 'P') {
            break;
        }

        if (readb(pds + 1) != 'C') {
            break;
        }

        if (readb(pds + 2) != 'I') {
            break;
        }

        if (readb(pds + 3) != 'R') {
            break;
        }

        last_image = readb(pds + 21) & 0x80;
        /* this length is reliable */
        image += readw(pds + 16) * 512;
    } while (!last_image);

    /* never return a size larger than the PCI resource window */
    /* there are known ROMs that get the size wrong */
    return min((size_t)(image - rom), size);
}

/**
 * @brief 把设备 ROM 映射到内核虚拟地址空间
 *
 * @details 影子 ROM 固定映射到 0xC0000、长度 0x20000；已复制的 ROM 直接
 *          返回保存的地址；其余情况先确保资源有地址，再打开 ROM 译码并
 *          ioremap，最后用 pci_get_rom_size 修正实际长度。映射失败时会
 *          视标志恢复译码状态。
 *
 * @param[in]  pdev 目标设备
 * @param[out] size 接收窗口大小，成功时改为真实镜像长度
 * @return 映射后的虚拟地址；无法映射时返回 NULL
 */
void __iomem *pci_map_rom(struct pci_dev *pdev, size_t *size)
{
    struct resource *res = &pdev->resource[PCI_ROM_RESOURCE];
    loff_t           start;
    void __iomem    *rom;

    /*
     * IORESOURCE_ROM_SHADOW set on x86, x86_64 and IA64 supports legacy
     * memory map if the VGA enable bit of the Bridge Control register is
     * set for embedded VGA.
     */
    if (res->flags & IORESOURCE_ROM_SHADOW) {
        /* primary video rom always starts here */
        start = (loff_t)0xC0000;
        *size = 0x20000; /* cover C000:0 through E000:0 */
    } else {
        if (res->flags & (IORESOURCE_ROM_COPY | IORESOURCE_ROM_BIOS_COPY)) {
            *size = pci_resource_len(pdev, PCI_ROM_RESOURCE);
            return (void __iomem *)(uint64_t)pci_resource_start(pdev, PCI_ROM_RESOURCE);
        } else {
            /* assign the ROM an address if it doesn't have one */
            if (res->parent == NULL && pci_assign_resource(pdev, PCI_ROM_RESOURCE)) {
                return NULL;
            }

            start = pci_resource_start(pdev, PCI_ROM_RESOURCE);
            *size = pci_resource_len(pdev, PCI_ROM_RESOURCE);

            if (*size == 0) {
                return NULL;
            }

            /* Enable ROM space decodes */
            if (pci_enable_rom(pdev)) {
                return NULL;
            }
        }
    }

    rom = ioremap(start, *size);

    if (!rom) {
        /* restore enable if ioremap fails */
        if (!(res->flags & (IORESOURCE_ROM_ENABLE | IORESOURCE_ROM_SHADOW | IORESOURCE_ROM_COPY))) {
            pci_disable_rom(pdev);
        }

        return NULL;
    }

    /*
     * Try to find the true size of the ROM since sometimes the PCI window
     * size is much larger than the actual size of the ROM.
     * True size is important if the ROM is going to be copied.
     */
    *size = pci_get_rom_size(pdev, rom, *size);
    return rom;
}

EXPORT_SYMBOL(pci_map_rom);

/**
 * @brief 解除 ROM 映射并按需关闭译码
 *
 * @details 复制型 ROM 不对应 ioremap，直接返回；其他情况先 iounmap，再在
 *          资源未标记为常开或影子 ROM 时关闭 ROM 译码。
 *
 * @param[in] pdev 目标设备
 * @param[in] rom  之前由 pci_map_rom 返回的地址
 */
void pci_unmap_rom(struct pci_dev *pdev, void __iomem *rom)
{
    struct resource *res = &pdev->resource[PCI_ROM_RESOURCE];

    if (res->flags & (IORESOURCE_ROM_COPY | IORESOURCE_ROM_BIOS_COPY)) {
        return;
    }

    iounmap(rom);

    /* Disable again before continuing, leave enabled if pci=rom */
    if (!(res->flags & (IORESOURCE_ROM_ENABLE | IORESOURCE_ROM_SHADOW))) {
        pci_disable_rom(pdev);
    }
}

EXPORT_SYMBOL(pci_unmap_rom);

/**
 * @brief 释放 ROM 副本并复位相关资源标志
 *
 * @details 仅当资源标记为复制型 ROM 时释放保存的缓冲区，并清掉复制标志、
 *          置未分配标志，把起止地址归零。
 *
 * @param[in] pdev 目标设备
 */
void pci_cleanup_rom(struct pci_dev *pdev)
{
    struct resource *res = &pdev->resource[PCI_ROM_RESOURCE];

    if (res->flags & IORESOURCE_ROM_COPY) {
        kfree((void *)(uint64_t)res->start);
        res->flags |= IORESOURCE_UNSET;
        res->flags &= ~IORESOURCE_ROM_COPY;
        res->start = 0;
        res->end   = 0;
    }
}

/**
 * @brief 返回平台预先提供的 ROM 镜像
 *
 * @details pdev 的 rom/romlen 都非 0 时，把物理地址转换为虚拟地址返回，
 *          并把长度写回 size。
 *
 * @param[in]  pdev 目标设备
 * @param[out] size 接收镜像长度
 * @return 平台 ROM 的虚拟地址；平台未提供时返回 NULL
 */
void __iomem *pci_platform_rom(struct pci_dev *pdev, size_t *size)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (pdev->rom && pdev->romlen) {
        *size = pdev->romlen;
        return phys_to_virt((phys_addr_t)pdev->rom);
    }

    return NULL;
}

EXPORT_SYMBOL(pci_platform_rom);
