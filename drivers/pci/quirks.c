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
 * @file quirks.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 针对已知 PCI 硬件缺陷的设备修正（quirk）集合
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  This file contains work-arounds for many known PCI hardware
 *  bugs.  Devices present only on certain architectures (host
 *  bridges et cetera) should be handled in arch-specific code.
 *
 *  Note: any quirks for hotpluggable devices must _NOT_ be declared __init.
 *
 *  Copyright (c) 1999 Martin Mares <mj@ucw.cz>
 *
 *  Init/reset quirks for USB host controllers should be in the
 *  USB quirks file, where their drivers can access reuse it.
 */

#include <asm/dma.h> /* isa_dma_bridge_buggy */
#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kallsyms.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/pci-aspm.h>
#include <linux/pci.h>
#include <linux/sched.h>
#include <linux/types.h>
#include "pci.h"

/**
 * @brief 标记宿主桥设备在 BAR 探测期间保持 MMIO 译码开启
 *
 * @details BAR 尺寸探测通常要先关闭设备译码以避免冲突，但宿主桥等关键
 *          设备关闭译码会导致系统异常，因此置 dev->mmio_always_on，
 *          让探测路径保持译码开启。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_mmio_always_on(struct pci_dev *dev)
{
    dev->mmio_always_on = 1;
}

DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_BRIDGE_HOST, 8, quirk_mmio_always_on);

/**
 * @brief 把 Mellanox Tavor 标记为奇偶校验状态不可信
 *
 * @details 该器件会上报虚假的奇偶校验错误，置 broken_parity_status 后
 *          PCI 扫描代码会跳过该设备，避免误判总线故障。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_mellanox_tavor(struct pci_dev *dev)
{
    dev->broken_parity_status = 1; /* This device gives false positives */
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_MELLANOX, PCI_DEVICE_ID_MELLANOX_TAVOR, quirk_mellanox_tavor);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_MELLANOX, PCI_DEVICE_ID_MELLANOX_TAVOR_BRIDGE, quirk_mellanox_tavor);

/**
 * @brief 为未开启 Passive Release 的 BIOS 补写 PIIX3 寄存器
 *
 * @details 遍历所有 82371SB ISA 桥，读取偏移 0x82 并检查 bit1；未置位时
 *          打印提示并把该位置 1，使芯片组被动释放与 82441FX 的 MTRR
 *          配合工作。遍历结束后释放临时设备引用。
 *
 * @param[in] dev 触发该 quirk 的 82441FX 设备（未使用）
 */
static void quirk_passive_release(struct pci_dev *dev)
{
    struct pci_dev *d = NULL;
    unsigned char   dlc;

    /* We have to make sure a particular bit is set in the PIIX3
       ISA bridge, so we have to go out and find it. */
    while ((d = pci_get_device(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82371SB_0, d))) {
        pci_read_config_byte(d, 0x82, &dlc);

        if (!(dlc & 1 << 1)) {
            dev_info(&d->dev, "PIIX3: Enabling Passive Release\n");
            dlc |= 1 << 1;
            pci_write_config_byte(d, 0x82, dlc);
        }
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82441, quirk_passive_release);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82441, quirk_passive_release);

/**
 * @brief 打开 ISA DMA 挂起规避开关
 *
 * @details 首次命中时把全局 isa_dma_bridge_buggy 置 1 并打印提示；后续
 *          设备不再重复打印。该标志让 ISA DMA 路径采用规避措施。
 *
 * @param[in] dev 触发该 quirk 的设备
 */

static void quirk_isa_dma_hangs(struct pci_dev *dev)
{
    if (!isa_dma_bridge_buggy) {
        isa_dma_bridge_buggy = 1;
        dev_info(&dev->dev, "Activating ISA DMA hang workarounds\n");
    }
}

/*
 * Its not totally clear which chipsets are the problematic ones
 * We know 82C586 and 82C596 variants are affected.
 */
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C586_0, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C596, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82371SB_0, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AL, PCI_DEVICE_ID_AL_M1533, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NEC, PCI_DEVICE_ID_NEC_CBUS_1, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NEC, PCI_DEVICE_ID_NEC_CBUS_2, quirk_isa_dma_hangs);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NEC, PCI_DEVICE_ID_NEC_CBUS_3, quirk_isa_dma_hangs);

/**
 * @brief 清除 TigerPoint LPC 的 BM_STS 位
 *
 * @details 从配置偏移 0x40 取得 PMBASE 并对齐到 0x80 边界，读取 PM1a
 *          状态寄存器；若 BM_STS（0x10）置位，打印固件缺陷提示并写 1
 *          清除该位，避免部分 HT 机器进入 C4 时挂起。
 *
 * @param[in] dev 目标 PCI 设备
 */
static void quirk_tigerpoint_bm_sts(struct pci_dev *dev)
{
    uint32_t pmbase;
    uint16_t pm1a;

    pci_read_config_dword(dev, 0x40, &pmbase);
    pmbase = pmbase & 0xff80;
    pm1a   = inw(pmbase);

    if (pm1a & 0x10) {
        dev_info(&dev->dev, FW_BUG "TigerPoint LPC.BM_STS cleared\n");
        outw(0x10, pmbase);
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_TGP_LPC, quirk_tigerpoint_bm_sts);

/**
 * @brief 禁用存在缺陷芯片组的直接 PCI/PCI 传输
 *
 * @details 首次命中时把 PCIPCI_FAIL 标志并入全局 pci_pci_problems 并
 *          打印提示，后续设备不重复处理。
 *
 * @param[in] dev 触发该 quirk 的设备
 */
static void quirk_nopcipci(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_FAIL) == 0) {
        dev_info(&dev->dev, "Disabling direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_FAIL;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_5597, quirk_nopcipci);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_496, quirk_nopcipci);

/**
 * @brief 处理 AMD 8151 勘误 24：禁用直接 PCI/AGP 传输
 *
 * @details 读取设备版本号，若为 0x13 则置 PCIAGP_FAIL 标志并打印提示。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void quirk_nopciamd(struct pci_dev *dev)
{
    uint8_t rev;
    pci_read_config_byte(dev, 0x08, &rev);

    if (rev == 0x13) {
        /* Erratum 24 */
        dev_info(&dev->dev, "Chipset erratum: Disabling direct PCI/AGP transfers\n");
        pci_pci_problems |= PCIAGP_FAIL;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8151_0, quirk_nopciamd);

/**
 * @brief 对 Intel Triton 芯片组限制直接 PCI/PCI 传输
 *
 * @details 首次命中时把 PCIPCI_TRITON 并入全局 pci_pci_problems 并打印
 *          提示，供后续总线传输路径采用规避措施。
 *
 * @param[in] dev 触发该 quirk 的设备
 */
static void quirk_triton(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_TRITON) == 0) {
        dev_info(&dev->dev, "Limiting direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_TRITON;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82437, quirk_triton);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82437VX, quirk_triton);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82439, quirk_triton);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82439TX, quirk_triton);

/**
 * @brief 修正 VIA KT133 的 PCI 主设备仲裁延迟
 *
 * @details 先查找 82C686（版本 0x40 到 0x42）或 8231（版本 0x10 到 0x12）
 *          南桥，版本不在缺陷范围时直接退出。命中后把偏移 0x76 的 bit5
 *          清零、bit4 置 1，使主设备优先级在每个 PCI 主设备授权时轮转，
 *          避免高负载下 CPU 被占用三个总线周期而丢失数据。
 *
 * @param[in] dev 目标 PCI 设备
 */
static void quirk_vialatency(struct pci_dev *dev)
{
    struct pci_dev *p;
    uint8_t         busarb;
    /* Ok we have a potential problem chipset here. Now see if we have
       a buggy southbridge */

    p = pci_get_device(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686, NULL);

    if (p != NULL) {
        /* 0x40 - 0x4f == 686B, 0x10 - 0x2f == 686A; thanks Dan Hollis */
        /* Check for buggy part revisions */
        if (p->revision < 0x40 || p->revision > 0x42) {
            goto exit;
        }
    } else {
        p = pci_get_device(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8231, NULL);

        if (p == NULL) { /* No problem parts */
            goto exit;
        }

        /* Check for buggy part revisions */
        if (p->revision < 0x10 || p->revision > 0x12) {
            goto exit;
        }
    }

    /*
     *  Ok we have the problem. Now set the PCI master grant to
     *  occur every master grant. The apparent bug is that under high
     *  PCI load (quite common in Linux of course) you can get data
     *  loss when the CPU is held off the bus for 3 bus master requests
     *  This happens to include the IDE controllers....
     *
     *  VIA only apply this fix when an SB Live! is present but under
     *  both Linux and Windows this isn't enough, and we have seen
     *  corruption without SB Live! but with things like 3 UDMA IDE
     *  controllers. So we ignore that bit of the VIA recommendation..
     */

    pci_read_config_byte(dev, 0x76, &busarb);
    /* Set bit 4 and bi 5 of byte 76 to 0x01
       "Master priority rotation on every PCI master grant */
    busarb &= ~(1 << 5);
    busarb |= (1 << 4);
    pci_write_config_byte(dev, 0x76, busarb);
    dev_info(&dev->dev, "Applying VIA southbridge workaround\n");
exit:
    pci_dev_put(p);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8363_0, quirk_vialatency);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8371_1, quirk_vialatency);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8361, quirk_vialatency);
/* Must restore this on a resume from RAM */
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8363_0, quirk_vialatency);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8371_1, quirk_vialatency);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8361, quirk_vialatency);

/**
 * @brief 为 VIA VP3 的 BT848/878 场景设置 ETBF 规避标志
 *
 * @details 首次命中时把 PCIPCI_VIAETBF 并入全局 pci_pci_problems 并打印
 *          提示。
 *
 * @param[in] dev 触发该 quirk 的设备
 */
static void quirk_viaetbf(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_VIAETBF) == 0) {
        dev_info(&dev->dev, "Limiting direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_VIAETBF;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C597_0, quirk_viaetbf);

/**
 * @brief 为 VIA 82C576 设置 VSFX 规避标志
 *
 * @details 首次命中时把 PCIPCI_VSFX 并入全局 pci_pci_problems 并打印提示。
 *
 * @param[in] dev 触发该 quirk 的设备
 */

static void quirk_vsfx(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_VSFX) == 0) {
        dev_info(&dev->dev, "Limiting direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_VSFX;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C576, quirk_vsfx);

/**
 * @brief 为 ALi Magik 设置 DMA 到 AGP 空间的规避标志
 *
 * @details 首次命中时同时置上 PCIPCI_ALIMAGIK 与 PCIPCI_TRITON，使驱动
 *          在向 AGP 空间 DMA 时采用延迟设置与 Triton 规避措施。
 *
 * @param[in] dev 触发该 quirk 的设备
 */
static void quirk_alimagik(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_ALIMAGIK) == 0) {
        dev_info(&dev->dev, "Limiting direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_ALIMAGIK | PCIPCI_TRITON;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AL, PCI_DEVICE_ID_AL_M1647, quirk_alimagik);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AL, PCI_DEVICE_ID_AL_M1651, quirk_alimagik);

/**
 * @brief 为 Intel Natoma 芯片组设置边界条件规避标志
 *
 * @details 首次命中时把 PCIPCI_NATOMA 并入全局 pci_pci_problems 并打印
 *          提示，用于限制与 Zoran 设备的直接 PCI/PCI 传输。
 *
 * @param[in] dev 触发该 quirk 的设备
 */
static void quirk_natoma(struct pci_dev *dev)
{
    if ((pci_pci_problems & PCIPCI_NATOMA) == 0) {
        dev_info(&dev->dev, "Limiting direct PCI/PCI transfers\n");
        pci_pci_problems |= PCIPCI_NATOMA;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82441, quirk_natoma);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443LX_0, quirk_natoma);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443LX_1, quirk_natoma);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443BX_0, quirk_natoma);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443BX_1, quirk_natoma);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443BX_2, quirk_natoma);

/**
 * @brief 缩短 IBM Citrine 的可访问配置空间
 *
 * @details 该芯片在 DMA 进行时读取偏移 0xA0 会引发奇偶校验错误，因此把
 *          cfg_size 限制为 0xA0，使配置空间访问止于该偏移之前。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_citrine(struct pci_dev *dev)
{
    dev->cfg_size = 0xA0;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_IBM, PCI_DEVICE_ID_IBM_CITRINE, quirk_citrine);

/**
 * @brief 把不足一页的 BAR 扩展到整页
 *
 * @details 遍历标准 BAR，凡属内存类型且跨度小于 PAGE_SIZE 的资源，都把
 *          区间改为从 0 开始的整页并置 IORESOURCE_UNSET，要求重新分配，
 *          以适配 IBM Crocodile ipr SAS 适配器。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_extend_bar_to_page(struct pci_dev *dev)
{
    int i;

    for (i = 0; i < PCI_STD_RESOURCE_END; i++) {
        struct resource *r = &dev->resource[i];

        if (r->flags & IORESOURCE_MEM && resource_size(r) < PAGE_SIZE) {
            r->end   = PAGE_SIZE - 1;
            r->start = 0;
            r->flags |= IORESOURCE_UNSET;
            dev_info(&dev->dev, "expanded BAR %d to page size: %pR\n", i, r);
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_IBM, 0x034a, quirk_extend_bar_to_page);

/**
 * @brief 修正 S3 868/968 报告的 32M 窗口为实际译码的 64M
 *
 * @details 若 BAR0 起始地址未对齐 64M 或结束地址不等于起始加 0x3ffffff，
 *          则把区间改为 0 到 0x3ffffff 并置 IORESOURCE_UNSET，触发重新
 *          分配。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_s3_64M(struct pci_dev *dev)
{
    struct resource *r = &dev->resource[0];

    if ((r->start & 0x3ffffff) || r->end != r->start + 0x3ffffff) {
        r->flags |= IORESOURCE_UNSET;
        r->start = 0;
        r->end   = 0x3ffffff;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_S3, PCI_DEVICE_ID_S3_868, quirk_s3_64M);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_S3, PCI_DEVICE_ID_S3_968, quirk_s3_64M);

/**
 * @brief 修正 CS5536 ISA 桥 BAR0 的尺寸信息
 *
 * @details 部分 BIOS 把本应为 8 字节的 BAR0 描述成更大的范围，函数在长度
 *          不等于 8 时把区间收缩为 8 字节并打印提示，避免与 BAR1 冲突。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_cs5536_vsa(struct pci_dev *dev)
{
    if (pci_resource_len(dev, 0) != 8) {
        struct resource *res = &dev->resource[0];
        res->end             = res->start + 8 - 1;
        dev_info(&dev->dev, "CS5536 ISA bridge bug detected (incorrect header); workaround applied\n");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_CS5536_ISA, quirk_cs5536_vsa);

/**
 * @brief 从配置寄存器解析 I/O 区间并尝试占用
 *
 * @details 读取 port 处的 16 位寄存器，按 size 对齐后作为总线地址；为 0
 *          表示该区间被禁用。有效时把区间转换到 CPU 资源地址写入
 *          dev->resource[nr]，并调用 pci_claim_resource() 登记，成功时
 *          打印占用信息。
 *
 * @param[in,out] dev  目标 PCI 设备
 * @param[in]     port 指向区间基址的配置寄存器偏移
 * @param[in]     size 区间字节数
 * @param[in]     nr   写入 dev->resource 的槽位号
 * @param[in]     name 用于日志的区间名称
 */

static void quirk_io_region(struct pci_dev *dev, int port, unsigned size, int nr, const char *name)
{
    uint16_t              region;
    struct pci_bus_region bus_region;
    struct resource      *res = dev->resource + nr;

    pci_read_config_word(dev, port, &region);
    region &= ~(size - 1);

    if (!region) {
        return;
    }

    res->name        = pci_name(dev);
    res->flags       = IORESOURCE_IO;

    /* Convert from PCI bus to resource space */
    bus_region.start = region;
    bus_region.end   = region + size - 1;
    pcibios_bus_to_resource(dev->bus, res, &bus_region);

    if (!pci_claim_resource(dev, nr)) {
        dev_info(&dev->dev, "quirk: %pR claimed by %s\n", res, name);
    }
}

/**
 * @brief 预留 ATI 北桥会触发 MCE 的 I/O 端口
 *
 * @details 把 0x3b0 到 0x3bb 以及 0x3d3 登记为 RadeonIGP 占用，阻止其他
 *          驱动访问这些会导致处理器机器检查异常的端口。
 *
 * @param[in] dev 目标 PCI 设备
 */
static void quirk_ati_exploding_mce(struct pci_dev *dev)
{
    dev_info(&dev->dev, "ATI Northbridge, reserving I/O ports 0x3b0 to 0x3bb\n");
    /* Mae rhaid i ni beidio ag edrych ar y lleoliadiau I/O hyn */
    request_region(0x3b0, 0x0C, "RadeonIGP");
    request_region(0x3d3, 0x01, "RadeonIGP");
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_RS100, quirk_ati_exploding_mce);

/**
 * @brief 把 AMD NL 平台的 USB 设备改标为普通 USB 设备
 *
 * @details 该设备原始 class 为 XHCI 主机控制器，会被 xhci 驱动抢占；
 *          改为规范定义的“USB device (not host controller)”，使更专用的
 *          dwc3 驱动能按厂商与设备 ID 匹配。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
static void quirk_amd_nl_class(struct pci_dev *pdev)
{
    /*
     * Use 'USB Device' (0x0c03fe) instead of PCI header provided
     */
    pdev->class = 0x0c03fe;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_NL_USB, quirk_amd_nl_class);

/**
 * @brief 显式登记 ALi M7101 的 ACPI 与 SMB I/O 区间
 *
 * @details 由偏移 0xE0 描述 64 字节 ACPI 寄存器、0xE2 描述 32 字节 SMB
 *          寄存器，分别登记到桥资源槽，避免其他代码误探测 ACPI 区域。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_ali7101_acpi(struct pci_dev *dev)
{
    quirk_io_region(dev, 0xE0, 64, PCI_BRIDGE_RESOURCES, "ali7101 ACPI");
    quirk_io_region(dev, 0xE2, 32, PCI_BRIDGE_RESOURCES + 1, "ali7101 SMB");
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AL, PCI_DEVICE_ID_AL_M7101, quirk_ali7101_acpi);

/**
 * @brief 解析并打印 PIIX4 可编程 I/O 资源
 *
 * @details 读取 port 处的双字，enable 位未全部置位时表示该资源未启用。
 *          由高 16 位的尺寸掩码从 16 字节开始逐次折半求出实际尺寸，再按
 *          尺寸对齐基址并打印区间。当前只打印，不占用资源。
 *
 * @param[in] dev    目标 PCI 设备
 * @param[in] name   资源名称
 * @param[in] port   配置寄存器偏移
 * @param[in] enable 启用位掩码
 */

static void piix4_io_quirk(struct pci_dev *dev, const char *name, uint32_t port, uint32_t enable)
{
    uint32_t devres;
    uint32_t mask, size, base;

    pci_read_config_dword(dev, port, &devres);

    if ((devres & enable) != enable) {
        return;
    }

    mask = (devres >> 16) & 15;
    base = devres & 0xffff;
    size = 16;

    for (;;) {
        unsigned bit = size >> 1;

        if ((bit & mask) == bit) {
            break;
        }

        size = bit;
    }

    /*
     * For now we only print it out. Eventually we'll want to
     * reserve it (at least if it's in the 0x1000+ range), but
     * let's get enough confirmation reports first.
     */
    base &= -size;
    dev_info(&dev->dev, "%s PIO at %04x-%04x\n", name, base, base + size - 1);
}

/**
 * @brief 解析并打印 PIIX4 可编程内存资源
 *
 * @details 读取 port 处的双字，enable 位未全部置位时返回。由低 6 位的
 *          尺寸掩码从 8MB 开始逐次折半求出实际尺寸，再按尺寸对齐基址并
 *          打印区间。当前只打印，不占用资源。
 *
 * @param[in] dev    目标 PCI 设备
 * @param[in] name   资源名称
 * @param[in] port   配置寄存器偏移
 * @param[in] enable 启用位掩码
 */

static void piix4_mem_quirk(struct pci_dev *dev, const char *name, uint32_t port, uint32_t enable)
{
    uint32_t devres;
    uint32_t mask, size, base;

    pci_read_config_dword(dev, port, &devres);

    if ((devres & enable) != enable) {
        return;
    }

    base = devres & 0xffff0000;
    mask = (devres & 0x3f) << 16;
    size = 128 << 16;

    for (;;) {
        unsigned bit = size >> 1;

        if ((bit & mask) == bit) {
            break;
        }

        size = bit;
    }

    /*
     * For now we only print it out. Eventually we'll want to
     * reserve it, but let's get enough confirmation reports first.
     */
    base &= -size;
    dev_info(&dev->dev, "%s MMIO at %04x-%04x\n", name, base, base + size - 1);
}

/**
 * @brief 登记 PIIX4 的 ACPI、SMB 与可编程设备资源
 *
 * @details 由偏移 0x40 描述 64 字节 ACPI 区间、0x90 描述 16 字节 SMB
 *          区间；随后按偏移 0x5c 的使能位，有条件地解析 devres B、C、E 到
 *          J 对应的 I/O 与内存资源并打印。设备 12 与 13 的使能分别由
 *          该寄存器的 bit29 与 bit30 控制。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_piix4_acpi(struct pci_dev *dev)
{
    uint32_t res_a;

    quirk_io_region(dev, 0x40, 64, PCI_BRIDGE_RESOURCES, "PIIX4 ACPI");
    quirk_io_region(dev, 0x90, 16, PCI_BRIDGE_RESOURCES + 1, "PIIX4 SMB");

    /* Device resource A has enables for some of the other ones */
    pci_read_config_dword(dev, 0x5c, &res_a);

    piix4_io_quirk(dev, "PIIX4 devres B", 0x60, 3 << 21);
    piix4_io_quirk(dev, "PIIX4 devres C", 0x64, 3 << 21);

    /* Device resource D is just bitfields for static resources */

    /* Device 12 enabled? */
    if (res_a & (1 << 29)) {
        piix4_io_quirk(dev, "PIIX4 devres E", 0x68, 1 << 20);
        piix4_mem_quirk(dev, "PIIX4 devres F", 0x6c, 1 << 7);
    }

    /* Device 13 enabled? */
    if (res_a & (1 << 30)) {
        piix4_io_quirk(dev, "PIIX4 devres G", 0x70, 1 << 20);
        piix4_mem_quirk(dev, "PIIX4 devres H", 0x74, 1 << 7);
    }

    piix4_io_quirk(dev, "PIIX4 devres I", 0x78, 1 << 20);
    piix4_io_quirk(dev, "PIIX4 devres J", 0x7c, 1 << 20);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82371AB_3, quirk_piix4_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443MX_3, quirk_piix4_acpi);

#define ICH_PMBASE     0x40
#define ICH_ACPI_CNTL  0x44
#define ICH4_ACPI_EN   0x10
#define ICH6_ACPI_EN   0x80
#define ICH4_GPIOBASE  0x58
#define ICH4_GPIO_CNTL 0x5c
#define ICH4_GPIO_EN   0x10
#define ICH6_GPIOBASE  0x48
#define ICH6_GPIO_CNTL 0x4c
#define ICH6_GPIO_EN   0x10

/**
 * @brief 登记 ICH4/ICH5 LPC 的 ACPI 与 GPIO I/O 区间
 *
 * @details 读取 ACPI 控制寄存器，使能位置位时把 PMBASE 起的 128 字节
 *          登记为 ACPI/GPIO/TCO 区间；再读取 GPIO 控制寄存器，使能位置位
 *          时把 GPIOBASE 起的 64 字节登记为 GPIO 区间。低端遗留端口是否
 *          冲突无法判定，由 pci_claim_resource() 的结果决定。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_ich4_lpc_acpi(struct pci_dev *dev)
{
    uint8_t enable;

    /*
     * The check for PCIBIOS_MIN_IO is to ensure we won't create a conflict
     * with low legacy (and fixed) ports. We don't know the decoding
     * priority and can't tell whether the legacy device or the one created
     * here is really at that address.  This happens on boards with broken
     * BIOSes.
     */

    pci_read_config_byte(dev, ICH_ACPI_CNTL, &enable);

    if (enable & ICH4_ACPI_EN) {
        quirk_io_region(dev, ICH_PMBASE, 128, PCI_BRIDGE_RESOURCES, "ICH4 ACPI/GPIO/TCO");
    }

    pci_read_config_byte(dev, ICH4_GPIO_CNTL, &enable);

    if (enable & ICH4_GPIO_EN) {
        quirk_io_region(dev, ICH4_GPIOBASE, 64, PCI_BRIDGE_RESOURCES + 1, "ICH4 GPIO");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801AA_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801AB_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801BA_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801BA_10, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_12, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_12, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801EB_0, quirk_ich4_lpc_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ESB_1, quirk_ich4_lpc_acpi);

/**
 * @brief 登记 ICH6 及以上 LPC 的 ACPI 与 GPIO I/O 区间
 *
 * @details 与 ICH4 逻辑相同，只是使能位改为 ICH6 定义的位：ACPI 控制
 *          寄存器 bit7 控制 128 字节 ACPI/GPIO/TCO 区间，GPIO 控制寄存器
 *          bit4 控制 64 字节 GPIO 区间。
 *
 * @param[in,out] dev 目标 PCI 设备
 */

static void ich6_lpc_acpi_gpio(struct pci_dev *dev)
{
    uint8_t enable;

    pci_read_config_byte(dev, ICH_ACPI_CNTL, &enable);

    if (enable & ICH6_ACPI_EN) {
        quirk_io_region(dev, ICH_PMBASE, 128, PCI_BRIDGE_RESOURCES, "ICH6 ACPI/GPIO/TCO");
    }

    pci_read_config_byte(dev, ICH6_GPIO_CNTL, &enable);

    if (enable & ICH6_GPIO_EN) {
        quirk_io_region(dev, ICH6_GPIOBASE, 64, PCI_BRIDGE_RESOURCES + 1, "ICH6 GPIO");
    }
}

/**
 * @brief 打印 ICH6 LPC 通用 I/O 译码区间
 *
 * @details 读取 reg 处的双字，bit0 为 0 表示未启用。基址取 bit15 到
 *          bit2，按尺寸对齐后打印。dynsize 非 0 时实际尺寸由其他寄存器
 *          决定，此处仅按 16 字节近似；否则按 128 字节计算。当前只打印，
 *          不占用资源。
 *
 * @param[in] dev     目标 PCI 设备
 * @param[in] reg     配置寄存器偏移
 * @param[in] name    资源名称
 * @param[in] dynsize 非 0 表示尺寸需动态判定
 */

static void ich6_lpc_generic_decode(struct pci_dev *dev, unsigned reg, const char *name, int dynsize)
{
    uint32_t val;
    uint32_t size, base;

    pci_read_config_dword(dev, reg, &val);

    /* Enabled? */
    if (!(val & 1)) {
        return;
    }

    base = val & 0xfffc;

    if (dynsize) {
        /*
         * This is not correct. It is 16, 32 or 64 bytes depending on
         * register D31:F0:ADh bits 5:4.
         *
         * But this gets us at least _part_ of it.
         */
        size = 16;
    } else {
        size = 128;
    }

    base &= ~(size - 1);

    /* Just print it out for now. We should reserve it after more debugging */
    dev_info(&dev->dev, "%s PIO at %04x-%04x\n", name, base, base + size - 1);
}

/**
 * @brief 初始化 ICH6 LPC 的 ACPI/GPIO 与通用译码信息
 *
 * @details 先调用共享的 ICH6 ACPI/GPIO 登记例程，再解析偏移 0x84 与 0x88
 *          两个通用 I/O 译码寄存器，后者尺寸需动态判定。
 *
 * @param[in,out] dev 目标 PCI 设备
 */

static void quirk_ich6_lpc(struct pci_dev *dev)
{
    /* Shared ACPI/GPIO decode with all ICH6+ */
    ich6_lpc_acpi_gpio(dev);

    /* ICH6-specific generic IO decode */
    ich6_lpc_generic_decode(dev, 0x84, "LPC Generic IO decode 1", 0);
    ich6_lpc_generic_decode(dev, 0x88, "LPC Generic IO decode 2", 1);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_0, quirk_ich6_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_1, quirk_ich6_lpc);

/**
 * @brief 打印 ICH7 及以上 LPC 通用 I/O 译码区间
 *
 * @details 读取 reg 处的双字，bit0 为 0 表示未启用。基址取 bit15 到
 *          bit2，掩码取 bit23 到 bit18 并补上低两位，随后打印基址与掩码。
 *          当前只打印，不占用资源。
 *
 * @param[in] dev  目标 PCI 设备
 * @param[in] reg  配置寄存器偏移
 * @param[in] name 资源名称
 */

static void ich7_lpc_generic_decode(struct pci_dev *dev, unsigned reg, const char *name)
{
    uint32_t val;
    uint32_t mask, base;

    pci_read_config_dword(dev, reg, &val);

    /* Enabled? */
    if (!(val & 1)) {
        return;
    }

    /*
     * IO base in bits 15:2, mask in bits 23:18, both
     * are dword-based
     */
    base = val & 0xfffc;
    mask = (val >> 16) & 0xfc;
    mask |= 3;

    /* Just print it out for now. We should reserve it after more debugging */
    dev_info(&dev->dev, "%s PIO at %04x (mask %04x)\n", name, base, mask);
}

/**
 * @brief 初始化 ICH7 到 ICH10 LPC 的译码信息
 *
 * @details 先调用共享的 ICH6 ACPI/GPIO 登记例程，再依次解析偏移 0x84、
 *          0x88、0x8c、0x90 四个 ICH7 及以上通用 I/O 译码寄存器。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_ich7_lpc(struct pci_dev *dev)
{
    /* We share the common ACPI/GPIO decode with ICH6 */
    ich6_lpc_acpi_gpio(dev);

    /* And have 4 ICH7+ generic decodes */
    ich7_lpc_generic_decode(dev, 0x84, "ICH7 LPC Generic IO decode 1");
    ich7_lpc_generic_decode(dev, 0x88, "ICH7 LPC Generic IO decode 2");
    ich7_lpc_generic_decode(dev, 0x8c, "ICH7 LPC Generic IO decode 3");
    ich7_lpc_generic_decode(dev, 0x90, "ICH7 LPC Generic IO decode 4");
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH7_0, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH7_1, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH7_31, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH8_0, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH8_2, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH8_3, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH8_1, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH8_4, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH9_2, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH9_4, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH9_7, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH9_8, quirk_ich7_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH10_1, quirk_ich7_lpc);

/**
 * @brief 登记 VIA VT82C586 的 ACPI I/O 区间
 *
 * @details 仅当版本号 bit4 置位时，把偏移 0x48 描述的 256 字节区间登记为
 *          桥资源槽中的 ACPI 区间。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_vt82c586_acpi(struct pci_dev *dev)
{
    if (dev->revision & 0x10) {
        quirk_io_region(dev, 0x48, 256, PCI_BRIDGE_RESOURCES, "vt82c586 ACPI");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C586_3, quirk_vt82c586_acpi);

/**
 * @brief 登记 VIA VT82C686 的 ACPI、硬件监控与 SMB I/O 区间
 *
 * @details 先按 VT82C586 的规则登记 ACPI 区间，再把偏移 0x70 描述的
 *          128 字节区间登记为硬件监控、0x90 描述的 16 字节区间登记为
 *          SMB。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_vt82c686_acpi(struct pci_dev *dev)
{
    quirk_vt82c586_acpi(dev);

    quirk_io_region(dev, 0x70, 128, PCI_BRIDGE_RESOURCES + 1, "vt82c686 HW-mon");

    quirk_io_region(dev, 0x90, 16, PCI_BRIDGE_RESOURCES + 2, "vt82c686 SMB");
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686_4, quirk_vt82c686_acpi);

/**
 * @brief 登记 VIA VT8235 的电源管理与 SMB I/O 区间
 *
 * @details 把偏移 0x88 描述的 128 字节区间登记为桥资源槽中的电源管理
 *          区间，偏移 0xd0 描述的 16 字节区间登记为 SMB 区间。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_vt8235_acpi(struct pci_dev *dev)
{
    quirk_io_region(dev, 0x88, 128, PCI_BRIDGE_RESOURCES, "vt8235 PM");
    quirk_io_region(dev, 0xd0, 16, PCI_BRIDGE_RESOURCES + 1, "vt8235 SMB");
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8235, quirk_vt8235_acpi);

/**
 * @brief 关闭 TI XIO2000a 下游设备的快速背靠背传输
 *
 * @details 该桥错误地声明支持快速背靠背事务，函数遍历其 subordinate
 *          总线上的设备，把命令寄存器中的 PCI_COMMAND_FAST_BACK 位清除，
 *          避免不支持的传输模式。
 *
 * @param[in] dev 目标 PCIe 转 PCI 桥
 */
static void quirk_xio2000a(struct pci_dev *dev)
{
    struct pci_dev *pdev;
    uint16_t        command;

    dev_warn(&dev->dev, "TI XIO2000a quirk detected; secondary bus fast back-to-back transfers disabled\n");
    list_for_each_entry(pdev, &dev->subordinate->devices, bus_list)
    {
        pci_read_config_word(pdev, PCI_COMMAND, &command);

        if (command & PCI_COMMAND_FAST_BACK) {
            pci_write_config_word(pdev, PCI_COMMAND, command & ~PCI_COMMAND_FAST_BACK);
        }
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_TI, PCI_DEVICE_ID_TI_XIO2000A, quirk_xio2000a);

#ifdef CONFIG_X86_IO_APIC

#include <asm/io_apic.h>

/**
 * @brief 把 VIA 686 的片上中断路由到外部 APIC
 *
 * @details 系统存在 I/O APIC 时向配置偏移 0x58 写入 0x1f，把 4 到 0 号
 *          片上中断源全部路由到外部 APIC；没有 I/O APIC 时写 0 关闭路由。
 *          同时按结果打印启用或禁用信息。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_via_ioapic(struct pci_dev *dev)
{
    uint8_t tmp;

    if (nr_ioapics < 1) {
        tmp = 0;    /* nothing routed to external APIC */
    } else {
        tmp = 0x1f; /* all known bits (4-0) routed to external APIC */
    }

    dev_info(&dev->dev, "%sbling VIA external APIC routing\n", tmp == 0 ? "Disa" : "Ena");

    /* Offset 0x58: External APIC IRQ output control */
    pci_write_config_byte(dev, 0x58, tmp);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686, quirk_via_ioapic);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686, quirk_via_ioapic);

/**
 * @brief 打开 VIA 8237 的 APIC 去断言旁路
 *
 * @details 读取偏移 0x5B，若 BYPASS_APIC_DEASSERT 位未置位则写入置位后的
 *          值并打印提示，避免电平中断被重复触发而浪费总线周期。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_via_vt8237_bypass_apic_deassert(struct pci_dev *dev)
{
    uint8_t misc_control2;
#define BYPASS_APIC_DEASSERT 8

    pci_read_config_byte(dev, 0x5B, &misc_control2);

    if (!(misc_control2 & BYPASS_APIC_DEASSERT)) {
        dev_info(&dev->dev, "Bypassing VIA 8237 APIC De-Assert Message\n");
        pci_write_config_byte(dev, 0x5B, misc_control2 | BYPASS_APIC_DEASSERT);
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, quirk_via_vt8237_bypass_apic_deassert);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, quirk_via_vt8237_bypass_apic_deassert);

/**
 * @brief 提示 AMD 7410 可能受勘误 22 影响
 *
 * @details 版本号不小于 0x02 时打印警告，说明 I/O APIC 在屏蔽中断时可能
 *          挂死系统，并建议在不稳定时使用 noapic 启动参数。该勘误被标为
 *          不修复，函数不做寄存器改动。
 *
 * @param[in] dev 目标 PCI 设备
 */
static void quirk_amd_ioapic(struct pci_dev *dev)
{
    if (dev->revision >= 0x02) {
        dev_warn(&dev->dev, "I/O APIC: AMD Erratum #22 may be present. In the event of instability try\n");
        dev_warn(&dev->dev, "        : booting with the \"noapic\" option\n");
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_VIPER_7410, quirk_amd_ioapic);

/**
 * @brief 识别需要读改写规避的 SiS 中断控制器
 *
 * @details 若设备位于 0 号总线的 0 号功能，则置全局 sis_apic_bug，供
 *          I/O APIC 访问路径改用读改写方式避免丢失写入。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void quirk_ioapic_rmw(struct pci_dev *dev)
{
    if (dev->devfn == 0 && dev->bus->number == 0) {
        sis_apic_bug = 1;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SI, PCI_ANY_ID, quirk_ioapic_rmw);
#endif /* CONFIG_X86_IO_APIC */

/**
 * @brief 禁止 AMD 8131 早期版本修改 MMRBC
 *
 * @details 桥存在下级总线且版本号不大于 0x12 时，在子总线标志中置
 *          PCI_BUS_FLAGS_NO_MMRBC，阻止后续代码更改 MMRBC 设置以避免
 *          数据损坏。
 *
 * @param[in,out] dev 目标 PCI 桥
 */
static void quirk_amd_8131_mmrbc(struct pci_dev *dev)
{
    if (dev->subordinate && dev->revision <= 0x12) {
        dev_info(&dev->dev, "AMD8131 rev %x detected; disabling PCI-X MMRBC\n", dev->revision);
        dev->subordinate->bus_flags |= PCI_BUS_FLAGS_NO_MMRBC;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8131_BRIDGE, quirk_amd_8131_mmrbc);

/**
 * @brief 用 ACPI SCI 编号修正 VIA ACPI 设备的中断号
 *
 * @details 该设备不支持 PCI_INTERRUPT_LINE，SCI 中断号实际位于配置偏移
 *          0x42 的低 4 位。读取后若为非 0 且不等于 2，则写入 d->irq。
 *
 * @param[in,out] d 目标 VIA ACPI 设备
 */
static void quirk_via_acpi(struct pci_dev *d)
{
    /*
     * VIA ACPI device: SCI IRQ line in PCI config byte 0x42
     */
    uint8_t irq;
    pci_read_config_byte(d, 0x42, &irq);
    irq &= 0xf;

    if (irq && (irq != 2)) {
        d->irq = irq;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C586_3, quirk_via_acpi);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686_4, quirk_via_acpi);

/*
 *  VIA bridges which have VLink
 */

static int via_vlink_dev_lo = -1, via_vlink_dev_hi = 18;

/**
 * @brief 记录 VIA 南桥的 VLink 内部设备号范围
 *
 * @details 按设备 ID 设定全局 via_vlink_dev_lo/hi：82C686 的所有子设备
 *          与桥同槽位，因此上下限都取该槽位号；8237/8237A 下限为 15，
 *          8235 为 16，8231 与 8233 系列为 17，上限保持默认 18。
 *
 * @param[in] dev 目标 VIA 南桥
 */

static void quirk_via_bridge(struct pci_dev *dev)
{
    /* See what bridge we have and find the device ranges */
    switch (dev->device) {
        case PCI_DEVICE_ID_VIA_82C686:
            /* The VT82C686 is special, it attaches to PCI and can have
               any device number. All its subdevices are functions of
               that single device. */
            via_vlink_dev_lo = PCI_SLOT(dev->devfn);
            via_vlink_dev_hi = PCI_SLOT(dev->devfn);
            break;

        case PCI_DEVICE_ID_VIA_8237:
        case PCI_DEVICE_ID_VIA_8237A:
            via_vlink_dev_lo = 15;
            break;

        case PCI_DEVICE_ID_VIA_8235:
            via_vlink_dev_lo = 16;
            break;

        case PCI_DEVICE_ID_VIA_8231:
        case PCI_DEVICE_ID_VIA_8233_0:
        case PCI_DEVICE_ID_VIA_8233A:
        case PCI_DEVICE_ID_VIA_8233C_0:
            via_vlink_dev_lo = 17;
            break;
        default:
            break;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C686, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8231, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8233_0, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8233A, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8233C_0, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8235, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, quirk_via_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237A, quirk_via_bridge);

/**
 * @brief 为重定向到 PIC 的 VIA 内部设备补写中断线寄存器
 *
 * @details 未检测到 VLink（via_vlink_dev_lo 为 -1）时返回。中断号不在
 *          1 到 15 范围内时返回；设备必须位于 0 号总线且槽位号处于 VLink
 *          记录范围内才继续。若 dev->irq 与配置寄存器中的中断线不同，
 *          延时后把正确值写回 PCI_INTERRUPT_LINE 并打印修正信息。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void quirk_via_vlink(struct pci_dev *dev)
{
    uint8_t irq, new_irq;

    /* Check if we have VLink at all */
    if (via_vlink_dev_lo == -1) {
        return;
    }

    new_irq = dev->irq;

    /* Don't quirk interrupts outside the legacy IRQ range */
    if (!new_irq || new_irq > 15) {
        return;
    }

    /* Internal device ? */
    if (dev->bus->number != 0 || PCI_SLOT(dev->devfn) > via_vlink_dev_hi || PCI_SLOT(dev->devfn) < via_vlink_dev_lo) {
        return;
    }

    /* This is an internal VLink device on a PIC interrupt. The BIOS
       ought to have set this but may not have, so we redo it */

    pci_read_config_byte(dev, PCI_INTERRUPT_LINE, &irq);

    if (new_irq != irq) {
        dev_info(&dev->dev, "VIA VLink IRQ fixup, from %d to %d\n", irq, new_irq);
        udelay(15); /* unknown if delay really needed */
        pci_write_config_byte(dev, PCI_INTERRUPT_LINE, new_irq);
    }
}

DECLARE_PCI_FIXUP_ENABLE(PCI_VENDOR_ID_VIA, PCI_ANY_ID, quirk_via_vlink);

/**
 * @brief 关闭 VT82C598 的兼容设备 ID 以读出真实型号
 *
 * @details 向配置偏移 0xfc 写 0 关闭可编程设备 ID 的兼容映射，再重新读取
 *          PCI_DEVICE_ID 写回 dev->device。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_vt82c598_id(struct pci_dev *dev)
{
    pci_write_config_byte(dev, 0xfc, 0);
    pci_read_config_word(dev, PCI_DEVICE_ID, &dev->device);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_82C597_0, quirk_vt82c598_id);

/**
 * @brief 清除 CardBus 控制器的 legacy 模式基址
 *
 * @details 把 PCI_CB_LEGACY_MODE_BASE 写 0，禁止控制器以 i82365 PCMCIA
 *          控制器身份响应，避免与 CardBus 驱动之外的代码冲突。
 *
 * @param[in] dev 目标 CardBus 控制器
 */
static void quirk_cardbus_legacy(struct pci_dev *dev)
{
    pci_write_config_dword(dev, PCI_CB_LEGACY_MODE_BASE, 0);
}

DECLARE_PCI_FIXUP_CLASS_FINAL(PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_BRIDGE_CARDBUS, 8, quirk_cardbus_legacy);
DECLARE_PCI_FIXUP_CLASS_RESUME_EARLY(PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_BRIDGE_CARDBUS, 8, quirk_cardbus_legacy);

/**
 * @brief 补开 AMD 762 的 PCI 顺序规则
 *
 * @details 读取偏移 0x4C，若 bit1 与 bit2 未同时置位，则置位二者并打印
 *          告警，再读取 0x84 置上 bit23（该模式要求），恢复符合 PCI 规范
 *          的排序行为。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_amd_ordering(struct pci_dev *dev)
{
    uint32_t pcic;
    pci_read_config_dword(dev, 0x4C, &pcic);

    if ((pcic & 6) != 6) {
        pcic |= 6;
        dev_warn(&dev->dev, "BIOS failed to enable PCI standards compliance; fixing this error\n");
        pci_write_config_dword(dev, 0x4C, pcic);
        pci_read_config_dword(dev, 0x84, &pcic);
        pcic |= (1 << 23); /* Required in this mode */
        pci_write_config_dword(dev, 0x84, pcic);
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_FE_GATE_700C, quirk_amd_ordering);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_FE_GATE_700C, quirk_amd_ordering);

/**
 * @brief 为 Dunord I-3000 预留更大的 BAR1 空间
 *
 * @details 该卡会译码未分配给它的地址，因此把 BAR1 改为 0 到 0xffffff 的
 *          16MB 区间并置 IORESOURCE_UNSET，保证重新分配时与相邻设备保持
 *          足够距离。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_dunord(struct pci_dev *dev)
{
    struct resource *r = &dev->resource[1];

    r->flags |= IORESOURCE_UNSET;
    r->start = 0;
    r->end   = 0xffffff;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_DUNORD, PCI_DEVICE_ID_DUNORD_I3000, quirk_dunord);

/**
 * @brief 把编程接口错误的桥标记为透明译码
 *
 * @details i82380FB 等桥的 ProgIf 被写成 0x80 而非规范要求的 0x01，函数
 *          直接置 dev->transparent，使资源分配按 subtractive decode
 *          处理。
 *
 * @param[in,out] dev 目标 PCI 桥
 */
static void quirk_transparent_bridge(struct pci_dev *dev)
{
    dev->transparent = 1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82380FB, quirk_transparent_bridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_TOSHIBA, 0x605, quirk_transparent_bridge);

/**
 * @brief 修正 MediaGX/Geode PCI 主设备的从设备断开边界
 *
 * @details 读取偏移 0x41，若 bit1 置位会显著降低 PCI 带宽，则清除该位、
 *          写回并打印修正信息。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_mediagx_master(struct pci_dev *dev)
{
    uint8_t reg;

    pci_read_config_byte(dev, 0x41, &reg);

    if (reg & 2) {
        reg &= ~2;
        dev_info(&dev->dev, "Fixup for MediaGX/Geode Slave Disconnect Boundary (0x41=0x%02x)\n", reg);
        pci_write_config_byte(dev, 0x41, reg);
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_CYRIX, PCI_DEVICE_ID_CYRIX_PCI_MASTER, quirk_mediagx_master);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_CYRIX, PCI_DEVICE_ID_CYRIX_PCI_MASTER, quirk_mediagx_master);

/**
 * @brief 关闭 450NX C0 版本的 PCI 重流
 *
 * @details 仅版本号 0x04 的设备需要处理；读取偏移 0x40，若 bit6 置位则
 *          清除并写回，避免未关闭重流导致的数据损坏。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
static void quirk_disable_pxb(struct pci_dev *pdev)
{
    uint16_t config;

    if (pdev->revision != 0x04) { /* Only C0 requires this */
        return;
    }

    pci_read_config_word(pdev, 0x40, &config);

    if (config & (1 << 6)) {
        config &= ~(1 << 6);
        pci_write_config_word(pdev, 0x40, config);
        dev_info(&pdev->dev, "C0 revision 450NX. Disabling PCI restreaming\n");
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82454NX, quirk_disable_pxb);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82454NX, quirk_disable_pxb);

/**
 * @brief 把 AMD SATA 控制器的 IDE 模式切换为 AHCI 模式
 *
 * @details 读取 class 设备字段，值为 0x01（IDE）时临时打开配置偏移 0x40
 *          的 bit0，写入偏移 0x9 与 0xa 切换到 AHCI，再恢复原 0x40 值，
 *          最后把 class 改为 SATA AHCI 并打印提示。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */

static void quirk_amd_ide_mode(struct pci_dev *pdev)
{
    /* set SBX00/Hudson-2 SATA in IDE mode to AHCI mode */
    uint8_t tmp;

    pci_read_config_byte(pdev, PCI_CLASS_DEVICE, &tmp);

    if (tmp == 0x01) {
        pci_read_config_byte(pdev, 0x40, &tmp);
        pci_write_config_byte(pdev, 0x40, tmp | 1);
        pci_write_config_byte(pdev, 0x9, 1);
        pci_write_config_byte(pdev, 0xa, 6);
        pci_write_config_byte(pdev, 0x40, tmp);

        pdev->class = PCI_CLASS_STORAGE_SATA_AHCI;
        dev_info(&pdev->dev, "set SATA to AHCI mode\n");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_IXP600_SATA, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_IXP600_SATA, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_IXP700_SATA, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_IXP700_SATA, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_HUDSON2_SATA_IDE, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_HUDSON2_SATA_IDE, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AMD, 0x7900, quirk_amd_ide_mode);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_AMD, 0x7900, quirk_amd_ide_mode);

/**
 * @brief 关闭 ServerWorks CSB5 IDE 的本地模式位
 *
 * @details 读取编程接口寄存器，若包含本地模式相关位则清除，并同步清除
 *          dev->class 中的对应位后写回，交由 PCI 资源层重新处理。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
static void quirk_svwks_csb5ide(struct pci_dev *pdev)
{
    uint8_t prog;
    pci_read_config_byte(pdev, PCI_CLASS_PROG, &prog);

    if (prog & 5) {
        prog &= ~5;
        pdev->class &= ~5;
        pci_write_config_byte(pdev, PCI_CLASS_PROG, prog);
        /* PCI layer will sort out resources */
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_CSB5IDE, quirk_svwks_csb5ide);

/**
 * @brief 强制 ICH3-M 的两个 IDE 通道使用相同模式
 *
 * @details 当主/从通道模式位不一致时，清除两个模式位、同步修正
 *          dev->class 并写回，使控制器退回 legacy 模式，符合芯片数据手册
 *          要求。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
static void quirk_ide_samemode(struct pci_dev *pdev)
{
    uint8_t prog;

    pci_read_config_byte(pdev, PCI_CLASS_PROG, &prog);

    if (((prog & 1) && !(prog & 4)) || ((prog & 4) && !(prog & 1))) {
        dev_info(&pdev->dev, "IDE mode mismatch; forcing legacy mode\n");
        prog &= ~5;
        pdev->class &= ~5;
        pci_write_config_byte(pdev, PCI_CLASS_PROG, prog);
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_10, quirk_ide_samemode);

/**
 * @brief 禁止旧式 ATA 设备进入 D3 电源状态
 *
 * @details 在 dev_flags 中置 PCI_DEVICE_FLAGS_NO_D3，避免部分 ATA 控制器
 *          进入 D3 后无法恢复。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */

static void quirk_no_ata_d3(struct pci_dev *pdev)
{
    pdev->dev_flags |= PCI_DEVICE_FLAGS_NO_D3;
}

/* Quirk the legacy ATA devices only. The AHCI ones are ok */
DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_SERVERWORKS, PCI_ANY_ID, PCI_CLASS_STORAGE_IDE, 8, quirk_no_ata_d3);
DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_ATI, PCI_ANY_ID, PCI_CLASS_STORAGE_IDE, 8, quirk_no_ata_d3);
/* ALi loses some register settings that we cannot then restore */
DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_AL, PCI_ANY_ID, PCI_CLASS_STORAGE_IDE, 8, quirk_no_ata_d3);
/* VIA comes back fine but we need to keep it alive or ACPI GTM failures
   occur when mode detecting */
DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_VIA, PCI_ANY_ID, PCI_CLASS_STORAGE_IDE, 8, quirk_no_ata_d3);

/**
 * @brief 修正 i82375 PCI/EISA 桥的未分类 class
 *
 * @details 该桥在配置空间中显示为未分类设备，函数把 class 改为
 *          PCI_CLASS_BRIDGE_EISA，使其被正确识别。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_eisa_bridge(struct pci_dev *dev)
{
    dev->class = PCI_CLASS_BRIDGE_EISA << 8;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82375, quirk_eisa_bridge);

/*
 * On ASUS P4B boards, the SMBus PCI Device within the ICH2/4 southbridge
 * is not activated. The myth is that Asus said that they do not want the
 * users to be irritated by just another PCI Device in the Win98 device
 * manager. (see the file prog/hotplug/README.p4b in the lm_sensors
 * package 2.7.0 for details)
 *
 * The SMBus PCI Device can be activated by setting a bit in the ICH LPC
 * bridge. Unfortunately, this device has no subvendor/subdevice ID. So it
 * becomes necessary to do this tweak in two steps -- the chosen trigger
 * is either the Host bridge (preferred) or on-board VGA controller.
 *
 * Note that we used to unhide the SMBus that way on Toshiba laptops
 * (Satellite A40 and Tecra M2) but then found that the thermal management
 * was done by SMM code, which could cause unsynchronized concurrent
 * accesses to the SMBus registers, with potentially bad effects. Thus you
 * should be very careful when adding new entries: if SMM is accessing the
 * Intel SMBus, this is a very good reason to leave it hidden.
 *
 * Likewise, many recent laptops use ACPI for thermal management. If the
 * ACPI DSDT code accesses the SMBus, then Linux should not access it
 * natively, and keeping the SMBus hidden is the right thing to do. If you
 * are about to add an entry in the table below, please first disassemble
 * the DSDT and double-check that there is no code accessing the SMBus.
 */
static int asus_hides_smbus;

/**
 * @brief 识别隐藏 SMBus 的 ASUS/HP 等主板
 *
 * @details 该 quirk 自身不直接改寄存器，而是作为两步修正的触发点：按
 *          子系统厂商与设备 ID 匹配已知主板型号（ASUS、HP、Samsung、
 *          Compaq 等），命中后把全局 asus_hides_smbus 置 1，后续 LPC
 *          桥 quirk 据此打开被隐藏的 SMBus 设备。
 *
 * @param[in] dev 宿主桥或板载显示/USB 控制器
 */

static void asus_hides_smbus_hostbridge(struct pci_dev *dev)
{
    if (unlikely(dev->subsystem_vendor == PCI_VENDOR_ID_ASUSTEK)) {
        if (dev->device == PCI_DEVICE_ID_INTEL_82845_HB) {
            switch (dev->subsystem_device) {
                case 0x8025: /* P4B-LX */
                case 0x8070: /* P4B */
                case 0x8088: /* P4B533 */
                case 0x1626: /* L3C notebook */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82845G_HB) {
            switch (dev->subsystem_device) {
                case 0x80b1: /* P4GE-V */
                case 0x80b2: /* P4PE */
                case 0x8093: /* P4B533-V */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82850_HB) {
            switch (dev->subsystem_device) {
                case 0x8030: /* P4T533 */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_7205_0) {
            switch (dev->subsystem_device) {
                case 0x8070: /* P4G8X Deluxe */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_E7501_MCH) {
            switch (dev->subsystem_device) {
                case 0x80c9: /* PU-DLS */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82855GM_HB) {
            switch (dev->subsystem_device) {
                case 0x1751: /* M2N notebook */
                case 0x1821: /* M5N notebook */
                case 0x1897: /* A6L notebook */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82855PM_HB) {
            switch (dev->subsystem_device) {
                case 0x184b: /* W1N notebook */
                case 0x186a: /* M6Ne notebook */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82865_HB) {
            switch (dev->subsystem_device) {
                case 0x80f2: /* P4P800-X */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82915GM_HB) {
            switch (dev->subsystem_device) {
                case 0x1882: /* M6V notebook */
                case 0x1977: /* A6VA notebook */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        }
    } else if (unlikely(dev->subsystem_vendor == PCI_VENDOR_ID_HP)) {
        if (dev->device == PCI_DEVICE_ID_INTEL_82855PM_HB) {
            switch (dev->subsystem_device) {
                case 0x088C: /* HP Compaq nc8000 */
                case 0x0890: /* HP Compaq nc6000 */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82865_HB) {
            switch (dev->subsystem_device) {
                case 0x12bc: /* HP D330L */
                case 0x12bd: /* HP D530 */
                case 0x006a: /* HP Compaq nx9500 */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82875_HB) {
            switch (dev->subsystem_device) {
                case 0x12bf: /* HP xw4100 */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        }
    } else if (unlikely(dev->subsystem_vendor == PCI_VENDOR_ID_SAMSUNG)) {
        if (dev->device == PCI_DEVICE_ID_INTEL_82855PM_HB) {
            switch (dev->subsystem_device) {
                case 0xC00C: /* Samsung P35 notebook */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        }
    } else if (unlikely(dev->subsystem_vendor == PCI_VENDOR_ID_COMPAQ)) {
        if (dev->device == PCI_DEVICE_ID_INTEL_82855PM_HB) {
            switch (dev->subsystem_device) {
                case 0x0058: /* Compaq Evo N620c */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82810_IG3) {
            switch (dev->subsystem_device) {
                case 0xB16C: /* Compaq Deskpro EP 401963-001 (PCA# 010174) */
                    /* Motherboard doesn't have Host bridge
                     * subvendor/subdevice IDs, therefore checking
                     * its on-board VGA controller */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82801DB_2) {
            switch (dev->subsystem_device) {
                case 0x00b8: /* Compaq Evo D510 CMT */
                case 0x00b9: /* Compaq Evo D510 SFF */
                case 0x00ba: /* Compaq Evo D510 USDT */
                    /* Motherboard doesn't have Host bridge
                     * subvendor/subdevice IDs and on-board VGA
                     * controller is disabled if an AGP card is
                     * inserted, therefore checking USB UHCI
                     * Controller #1 */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        } else if (dev->device == PCI_DEVICE_ID_INTEL_82815_CGC) {
            switch (dev->subsystem_device) {
                case 0x001A: /* Compaq Deskpro EN SSF P667 815E */
                    /* Motherboard doesn't have host bridge
                     * subvendor/subdevice IDs, therefore checking
                     * its on-board VGA controller */
                    asus_hides_smbus = 1;
                default:
                    break;
            }
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82845_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82845G_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82850_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82865_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82875_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_7205_0, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_E7501_MCH, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82855PM_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82855GM_HB, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82915GM_HB, asus_hides_smbus_hostbridge);

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82810_IG3, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_2, asus_hides_smbus_hostbridge);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82815_CGC, asus_hides_smbus_hostbridge);

/**
 * @brief 打开被主板隐藏的 i801 SMBus 设备
 *
 * @details 未命中已知主板（asus_hides_smbus 为 0）时返回。读取 LPC 桥
 *          偏移 0xF2，若 bit3 置位则清除并回读确认；仍置位时打印“继续
 *          躲藏”提示，否则打印已启用信息。
 *
 * @param[in,out] dev 目标 LPC 桥
 */

static void asus_hides_smbus_lpc(struct pci_dev *dev)
{
    uint16_t val;

    if (likely(!asus_hides_smbus)) {
        return;
    }

    pci_read_config_word(dev, 0xF2, &val);

    if (val & 0x8) {
        pci_write_config_word(dev, 0xF2, val & (~0x8));
        pci_read_config_word(dev, 0xF2, &val);

        if (val & 0x8) {
            dev_info(&dev->dev, "i801 SMBus device continues to play 'hide and seek'! 0x%x\n", val);
        } else {
            dev_info(&dev->dev, "Enabled i801 SMBus device\n");
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801AA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801BA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_12, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_12, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801EB_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801AA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801BA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_0, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801CA_12, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801DB_12, asus_hides_smbus_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82801EB_0, asus_hides_smbus_lpc);

/* It appears we just have one such device. If not, we have a warning */
static void __iomem *asus_rcba_base;

/**
 * @brief 挂起时为 ICH6 SMBus 修正映射 RCBA 空间
 *
 * @details 未命中已知主板时返回。若 asus_rcba_base 已存在则告警，随后从
 *          偏移 0xF0 读取 RCBA 基址，按 16KB 对齐映射 0x4000 字节，映射
 *          结果留待恢复阶段使用。
 *
 * @param[in] dev 目标 LPC 桥
 */

static void asus_hides_smbus_lpc_ich6_suspend(struct pci_dev *dev)
{
    uint32_t rcba;

    if (likely(!asus_hides_smbus)) {
        return;
    }

    WARN_ON(asus_rcba_base);

    pci_read_config_dword(dev, 0xF0, &rcba);
    /* use bits 31:14, 16 kB aligned */
    asus_rcba_base = ioremap_nocache(rcba & 0xFFFFC000, 0x4000);

    if (asus_rcba_base == NULL) {
        return;
    }
}

/**
 * @brief 恢复早期阶段清除 ICH6 的功能禁用位
 *
 * @details 未命中主板或 RCBA 未映射时返回；否则在 RCBA 偏移 0x3418 的
 *          功能禁用寄存器中清除 bit3，重新使能 SMBus 设备。
 *
 * @param[in] dev 目标 LPC 桥
 */

static void asus_hides_smbus_lpc_ich6_resume_early(struct pci_dev *dev)
{
    uint32_t val;

    if (likely(!asus_hides_smbus || !asus_rcba_base)) {
        return;
    }

    /* read the Function Disable register, dword mode only */
    val = readl(asus_rcba_base + 0x3418);
    writel(val & 0xFFFFFFF7, asus_rcba_base + 0x3418); /* enable the SMBus device */
}

/**
 * @brief 恢复阶段解除 RCBA 映射
 *
 * @details 未命中主板或 RCBA 未映射时返回；否则 iounmap 映射并清空
 *          asus_rcba_base，同时打印 SMBus 已启用信息。
 *
 * @param[in] dev 目标 LPC 桥
 */

static void asus_hides_smbus_lpc_ich6_resume(struct pci_dev *dev)
{
    if (likely(!asus_hides_smbus || !asus_rcba_base)) {
        return;
    }

    iounmap(asus_rcba_base);
    asus_rcba_base = NULL;
    dev_info(&dev->dev, "Enabled ICH6/i801 SMBus device\n");
}

/**
 * @brief 一次性完成 ICH6 SMBus 的挂起、恢复与解除映射
 *
 * @details 用于初始扫描阶段：依次调用挂起、恢复早期与恢复三个步骤，使
 *          设备在扫描时立即打开 SMBus 而不必等待真实电源状态迁移。
 *
 * @param[in] dev 目标 LPC 桥
 */

static void asus_hides_smbus_lpc_ich6(struct pci_dev *dev)
{
    asus_hides_smbus_lpc_ich6_suspend(dev);
    asus_hides_smbus_lpc_ich6_resume_early(dev);
    asus_hides_smbus_lpc_ich6_resume(dev);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_1, asus_hides_smbus_lpc_ich6);
DECLARE_PCI_FIXUP_SUSPEND(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_1, asus_hides_smbus_lpc_ich6_suspend);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_1, asus_hides_smbus_lpc_ich6_resume);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ICH6_1, asus_hides_smbus_lpc_ich6_resume_early);

/**
 * @brief 打开被 BIOS 隐藏的 SiS 96x SMBus 设备
 *
 * @details 读取偏移 0x77，bit4 置位表示 SMBus 被隐藏；清除该位写回并
 *          打印启用信息。
 *
 * @param[in,out] dev 目标 SiS 南桥
 */
static void quirk_sis_96x_smbus(struct pci_dev *dev)
{
    uint8_t val = 0;
    pci_read_config_byte(dev, 0x77, &val);

    if (val & 0x10) {
        dev_info(&dev->dev, "Enabling SiS 96x SMBus\n");
        pci_write_config_byte(dev, 0x77, val & ~0x10);
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_961, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_962, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_963, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_LPC, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_961, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_962, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_963, quirk_sis_96x_smbus);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_LPC, quirk_sis_96x_smbus);

/*
 * ... This is further complicated by the fact that some SiS96x south
 * bridges pretend to be 85C503/5513 instead.  In that case see if we
 * spotted a compatible north bridge to make sure.
 * (pci_find_device doesn't work yet)
 *
 * We can also enable the sis96x bit in the discovery register..
 */
#define SIS_DETECT_REGISTER 0x40

/**
 * @brief 处理伪装成 85C503/5513 的 SiS 96x 南桥
 *
 * @details 先在检测寄存器中置上 bit6 让设备暴露真实 ID，再读取设备 ID；
 *          若不属于 0x0960 系列且不是 0x0018，则恢复检测寄存器原值并
 *          返回。确认是 96x 后更新 dev->device 并手工调用
 *          quirk_sis_96x_smbus()，避免依赖 quirk 的注册顺序。
 *
 * @param[in,out] dev 目标 SiS 南桥
 */

static void quirk_sis_503(struct pci_dev *dev)
{
    uint8_t  reg;
    uint16_t devid;

    pci_read_config_byte(dev, SIS_DETECT_REGISTER, &reg);
    pci_write_config_byte(dev, SIS_DETECT_REGISTER, reg | (1 << 6));
    pci_read_config_word(dev, PCI_DEVICE_ID, &devid);

    if (((devid & 0xfff0) != 0x0960) && (devid != 0x0018)) {
        pci_write_config_byte(dev, SIS_DETECT_REGISTER, reg);
        return;
    }

    /*
     * Ok, it now shows up as a 96x.. run the 96x quirk by
     * hand in case it has already been processed.
     * (depends on link order, which is apparently not guaranteed)
     */
    dev->device = devid;
    quirk_sis_96x_smbus(dev);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_503, quirk_sis_503);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_503, quirk_sis_503);

/**
 * @brief 打开 ASUS A8V 主板上被隐藏的 AC97/MC97 设备
 *
 * @details 仅在设备为 ASUS 子系统且为 VT8237 时继续。读取偏移 0x50，若
 *          bit6 或 bit7 置位则清除并回读：仍置位时打印“继续躲藏”提示，
 *          否则打印已启用信息。
 *
 * @param[in,out] dev 目标 LPC 桥
 */
static void asus_hides_ac97_lpc(struct pci_dev *dev)
{
    uint8_t val;
    int     asus_hides_ac97 = 0;

    if (likely(dev->subsystem_vendor == PCI_VENDOR_ID_ASUSTEK)) {
        if (dev->device == PCI_DEVICE_ID_VIA_8237) {
            asus_hides_ac97 = 1;
        }
    }

    if (!asus_hides_ac97) {
        return;
    }

    pci_read_config_byte(dev, 0x50, &val);

    if (val & 0xc0) {
        pci_write_config_byte(dev, 0x50, val & (~0xc0));
        pci_read_config_byte(dev, 0x50, &val);

        if (val & 0xc0) {
            dev_info(&dev->dev, "Onboard AC97/MC97 devices continue to play 'hide and seek'! 0x%x\n", val);
        } else {
            dev_info(&dev->dev, "Enabled onboard AC97/MC97 devices\n");
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, asus_hides_ac97_lpc);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, asus_hides_ac97_lpc);

#if defined(CONFIG_ATA) || defined(CONFIG_ATA_MODULE)

/**
 * @brief 按型号重配 JMicron ATA 控制器的功能与 class
 *
 * @details 只处理功能 0。读取偏移 0x40 与 0x80 的配置字，先清掉功能与
 *          模式相关位，再按具体型号设置：单口/双口 SATA 型号强制单功能
 *          AHCI；365/366 额外重定向第二个 PATA 端口，并与 361/363/369
 *          一样启用双功能模式（功能 0 为 AHCI、功能 1 为 IDE）；368 则
 *          保持单功能 IDE 模式。写回后重新读取头部类型与 class，使扫描
 *          代码看到修正后的功能布局。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
static void quirk_jmicron_ata(struct pci_dev *pdev)
{
    uint32_t conf1, conf5, class;
    uint8_t  hdr;

    /* Only poke fn 0 */
    if (PCI_FUNC(pdev->devfn)) {
        return;
    }

    pci_read_config_dword(pdev, 0x40, &conf1);
    pci_read_config_dword(pdev, 0x80, &conf5);

    conf1 &= ~0x00CFF302;                  /* Clear bit 1, 8, 9, 12-19, 22, 23 */
    conf5 &= ~(1 << 24);                   /* Clear bit 24 */

    switch (pdev->device) {
        case PCI_DEVICE_ID_JMICRON_JMB360: /* SATA single port */
        case PCI_DEVICE_ID_JMICRON_JMB362: /* SATA dual ports */
        case PCI_DEVICE_ID_JMICRON_JMB364: /* SATA dual ports */
            /* The controller should be in single function ahci mode */
            conf1 |= 0x0002A100; /* Set 8, 13, 15, 17 */
            break;

        case PCI_DEVICE_ID_JMICRON_JMB365:
        case PCI_DEVICE_ID_JMICRON_JMB366:
            /* Redirect IDE second PATA port to the right spot */
            conf5 |= (1 << 24);

        /* Fall through */
        case PCI_DEVICE_ID_JMICRON_JMB361:
        case PCI_DEVICE_ID_JMICRON_JMB363:
        case PCI_DEVICE_ID_JMICRON_JMB369:
            /* Enable dual function mode, AHCI on fn 0, IDE fn1 */
            /* Set the class codes correctly and then direct IDE 0 */
            conf1 |= 0x00C2A1B3; /* Set 0, 1, 4, 5, 7, 8, 13, 15, 17, 22, 23 */
            break;

        case PCI_DEVICE_ID_JMICRON_JMB368:
            /* The controller should be in single function IDE mode */
            conf1 |= 0x00C00000; /* Set 22, 23 */
            break;
        default:
            break;
    }

    pci_write_config_dword(pdev, 0x40, conf1);
    pci_write_config_dword(pdev, 0x80, conf5);

    /* Update pdev accordingly */
    pci_read_config_byte(pdev, PCI_HEADER_TYPE, &hdr);
    pdev->hdr_type      = hdr & 0x7f;
    pdev->multifunction = !!(hdr & 0x80);

    pci_read_config_dword(pdev, PCI_CLASS_REVISION, &class);
    pdev->class = class >> 8;
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB360, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB361, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB362, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB363, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB364, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB365, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB366, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB368, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB369, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB360, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB361, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB362, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB363, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB364, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB365, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB366, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB368, quirk_jmicron_ata);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB369, quirk_jmicron_ata);

#endif

#ifdef CONFIG_X86_IO_APIC
/**
 * @brief 清理 Alder 平台 IO APIC 的异常 BAR
 *
 * @details 仅处理 class 为 0xff00 的设备。BAR0 指向 I/O APIC，已被固定
 *          映射占用，函数在区间有效时把它插入 iomem 资源树，避免被再次
 *          分配；其余 5 个 BAR 内容无意义，直接清零。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */

static void quirk_alder_ioapic(struct pci_dev *pdev)
{
    int i;

    if ((pdev->class >> 8) != 0xff00) {
        return;
    }

    /* the first BAR is the location of the IO APIC...we must
     * not touch this (and it's already covered by the fixmap), so
     * forcibly insert it into the resource tree */
    if (pci_resource_start(pdev, 0) && pci_resource_len(pdev, 0)) {
        insert_resource(&iomem_resource, &pdev->resource[0]);
    }

    /* The next five BARs all seem to be rubbish, so just clean
     * them out */
    for (i = 1; i < 6; i++) {
        memset(&pdev->resource[i], 0, sizeof(pdev->resource[i]));
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_EESSC, quirk_alder_ioapic);
#endif

/**
 * @brief 关闭 Intel PCIe 内存控制器中枢的 MSI
 *
 * @details 调用 pci_msi_off() 并置 no_msi，避免这些设备使用 MSI 中断。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */

static void quirk_pcie_mch(struct pci_dev *pdev)
{
    pci_msi_off(pdev);
    pdev->no_msi = 1;
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_E7520_MCH, quirk_pcie_mch);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_E7320_MCH, quirk_pcie_mch);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_E7525_MCH, quirk_pcie_mch);

/**
 * @brief 关闭 PXH 桥的 MSI 以避免与 SHPC/ACPI 冲突
 *
 * @details 在特定 PXH 系统上 SHPC 与 ACPI 同时使用会破坏 MSI，因此调用
 *          pci_msi_off()、置 no_msi 并打印告警。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void quirk_pcie_pxh(struct pci_dev *dev)
{
    pci_msi_off(dev);
    dev->no_msi = 1;
    dev_warn(&dev->dev, "PXH quirk detected; SHPC device MSI disabled\n");
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXHD_0, quirk_pcie_pxh);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXHD_1, quirk_pcie_pxh);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_0, quirk_pcie_pxh);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_1, quirk_pcie_pxh);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXHV, quirk_pcie_pxh);

/**
 * @brief 修正 Intel PCIe 芯片组的下游设备电源管理行为
 *
 * @details 将全局 D3 延时调整为 120ms，并禁止设备进入 D1/D2 状态，
 *          规避部分 Intel PCIe 芯片组与下游设备之间的电源管理兼容问题。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_intel_pcie_pm(struct pci_dev *dev)
{
    pci_pm_d3_delay = 120;
    dev->no_d1d2    = 1;
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e2, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e3, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e4, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e5, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e6, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25e7, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25f7, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25f8, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25f9, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x25fa, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2601, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2602, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2603, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2604, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2605, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2606, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2607, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2608, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x2609, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x260a, quirk_intel_pcie_pm);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x260b, quirk_intel_pcie_pm);

#ifdef CONFIG_X86_IO_APIC
/**
 * @brief 将中断重定向到 boot interrupt 线
 *
 * @details 部分芯片组的 boot interrupt 无法关闭；若未禁用 IO-APIC 修正
 *          与中断重路由，则把设备的 irq_reroute_variant 设为 Intel 变体，
 *          使中断处理程序安装在 boot interrupt 线上。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_reroute_to_boot_interrupts_intel(struct pci_dev *dev)
{
    if (noioapicquirk || noioapicreroute) {
        return;
    }

    dev->irq_reroute_variant = INTEL_IRQ_REROUTE_VARIANT;
    dev_info(&dev->dev, "rerouting interrupts for [%04x:%04x]\n", dev->vendor, dev->device);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80333_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80333_1, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ESB2_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_1, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXHV, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80332_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80332_1, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80333_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80333_1, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ESB2_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXH_1, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_PXHV, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80332_0, quirk_reroute_to_boot_interrupts_intel);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_80332_1, quirk_reroute_to_boot_interrupts_intel);

/*
 * On some chipsets we can disable the generation of legacy INTx boot
 * interrupts.
 */

/*
 * IO-APIC1 on 6300ESB generates boot interrupts, see intel order no
 * 300641-004US, section 5.7.3.
 */
#define INTEL_6300_IOAPIC_ABAR      0x40
#define INTEL_6300_DISABLE_BOOT_IRQ (1 << 14)

/**
 * @brief 关闭 Intel 6300ESB 的 IO-APIC boot interrupt 产生
 *
 * @details 在 ABAR 配置寄存器 0x40 中置位 bit14，禁止该芯片组
 *          继续产生遗留 INTx boot interrupt。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_disable_intel_boot_interrupt(struct pci_dev *dev)
{
    uint16_t pci_config_word;

    if (noioapicquirk) {
        return;
    }

    pci_read_config_word(dev, INTEL_6300_IOAPIC_ABAR, &pci_config_word);
    pci_config_word |= INTEL_6300_DISABLE_BOOT_IRQ;
    pci_write_config_word(dev, INTEL_6300_IOAPIC_ABAR, pci_config_word);

    dev_info(&dev->dev, "disabled boot interrupts on device [%04x:%04x]\n", dev->vendor, dev->device);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ESB_10, quirk_disable_intel_boot_interrupt);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_ESB_10, quirk_disable_intel_boot_interrupt);

/*
 * disable boot interrupts on HT-1000
 */
#define BC_HT1000_FEATURE_REG     0x64
#define BC_HT1000_PIC_REGS_ENABLE (1 << 0)
#define BC_HT1000_MAP_IDX         0xC00
#define BC_HT1000_MAP_DATA        0xC01

/**
 * @brief 关闭 Broadcom HT-1000 的 boot interrupt
 *
 * @details 先使能 0x64 寄存器中的 PIC 寄存器映射，再通过索引/数据端口
 *          依次将 IRQ 0x10..0x2f 的映射清零，最后恢复原寄存器值。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_disable_broadcom_boot_interrupt(struct pci_dev *dev)
{
    uint32_t pci_config_dword;
    uint8_t  irq;

    if (noioapicquirk) {
        return;
    }

    pci_read_config_dword(dev, BC_HT1000_FEATURE_REG, &pci_config_dword);
    pci_write_config_dword(dev, BC_HT1000_FEATURE_REG, pci_config_dword | BC_HT1000_PIC_REGS_ENABLE);

    for (irq = 0x10; irq < 0x10 + 32; irq++) {
        outb(irq, BC_HT1000_MAP_IDX);
        outb(0x00, BC_HT1000_MAP_DATA);
    }

    pci_write_config_dword(dev, BC_HT1000_FEATURE_REG, pci_config_dword);

    dev_info(&dev->dev, "disabled boot interrupts on device [%04x:%04x]\n", dev->vendor, dev->device);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_HT1000SB, quirk_disable_broadcom_boot_interrupt);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_HT1000SB, quirk_disable_broadcom_boot_interrupt);

/*
 * disable boot interrupts on AMD and ATI chipsets
 */
/*
 * NOIOAMODE needs to be disabled to disable "boot interrupts". For AMD 8131
 * rev. A0 and B0, NOIOAMODE needs to be disabled anyway to fix IO-APIC mode
 * (due to an erratum).
 */
#define AMD_813X_MISC      0x40
#define AMD_813X_NOIOAMODE (1 << 0)
#define AMD_813X_REV_B1    0x12
#define AMD_813X_REV_B2    0x13

/**
 * @brief 关闭 AMD 8131/8132 芯片组的 boot interrupt
 *
 * @details 清除 MISC 寄存器 0x40 的 NOIOAMODE 位；rev B1/B2 的 8131
 *          已通过关闭该位修正 IO-APIC 模式，故跳过。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_disable_amd_813x_boot_interrupt(struct pci_dev *dev)
{
    uint32_t pci_config_dword;

    if (noioapicquirk) {
        return;
    }

    if ((dev->revision == AMD_813X_REV_B1) || (dev->revision == AMD_813X_REV_B2)) {
        return;
    }

    pci_read_config_dword(dev, AMD_813X_MISC, &pci_config_dword);
    pci_config_dword &= ~AMD_813X_NOIOAMODE;
    pci_write_config_dword(dev, AMD_813X_MISC, pci_config_dword);

    dev_info(&dev->dev, "disabled boot interrupts on device [%04x:%04x]\n", dev->vendor, dev->device);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8131_BRIDGE, quirk_disable_amd_813x_boot_interrupt);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8131_BRIDGE, quirk_disable_amd_813x_boot_interrupt);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8132_BRIDGE, quirk_disable_amd_813x_boot_interrupt);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8132_BRIDGE, quirk_disable_amd_813x_boot_interrupt);

#define AMD_8111_PCI_IRQ_ROUTING 0x56

/**
 * @brief 关闭 AMD 8111 SMBus 控制器所在的 boot interrupt
 *
 * @details 读取 PCI IRQ 路由寄存器 0x56，若其非零则整体写 0，
 *          使该芯片组不再产生 boot interrupt。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_disable_amd_8111_boot_interrupt(struct pci_dev *dev)
{
    uint16_t pci_config_word;

    if (noioapicquirk) {
        return;
    }

    pci_read_config_word(dev, AMD_8111_PCI_IRQ_ROUTING, &pci_config_word);

    if (!pci_config_word) {
        dev_info(&dev->dev, "boot interrupts on device [%04x:%04x] already disabled\n", dev->vendor, dev->device);
        return;
    }

    pci_write_config_word(dev, AMD_8111_PCI_IRQ_ROUTING, 0);
    dev_info(&dev->dev, "disabled boot interrupts on device [%04x:%04x]\n", dev->vendor, dev->device);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8111_SMBUS, quirk_disable_amd_8111_boot_interrupt);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8111_SMBUS, quirk_disable_amd_8111_boot_interrupt);
#endif /* CONFIG_X86_IO_APIC */

/**
 * @brief 修正 Toshiba TC86C001 IDE 控制器 BAR0 的地址对齐
 *
 * @details 该控制器声明 8 字节 BAR0，但若 BAR0 起始地址落在奇数 8 字节
 *          边界上 PIO 传输会失败；此时将资源标记为未设置并强制 16 字节长度，
 *          交由资源分配器重新分配。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_tc86c001_ide(struct pci_dev *dev)
{
    struct resource *r = &dev->resource[0];

    if (r->start & 0x8) {
        r->flags |= IORESOURCE_UNSET;
        r->start = 0;
        r->end   = 0xf;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_TOSHIBA_2, PCI_DEVICE_ID_TOSHIBA_TC86C001_IDE, quirk_tc86c001_ide);

/**
 * @brief 修正 PLX PCI 9050 桥接器 BAR 的 bit7 问题
 *
 * @details rev 2 之前的芯片在 BAR 基址 bit7 置位时无法正确访问本地配置
 *          寄存器；对长度为 0x80 且 bit7 为 1 的 BAR0/BAR1，将其资源
 *          标记为未设置并改为 256 字节，由资源分配器重新分配。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_plx_pci9050(struct pci_dev *dev)
{
    uint32_t bar;

    /* Fixed in revision 2 (PCI 9052). */
    if (dev->revision >= 2) {
        return;
    }

    for (bar = 0; bar <= 1; bar++) {
        if (pci_resource_len(dev, bar) == 0x80 && (pci_resource_start(dev, bar) & 0x80)) {
            struct resource *r = &dev->resource[bar];
            dev_info(&dev->dev, "Re-allocating PLX PCI 9050 BAR %u to length 256 to avoid bit 7 bug\n", bar);
            r->flags |= IORESOURCE_UNSET;
            r->start = 0;
            r->end   = 0xff;
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_PLX, PCI_DEVICE_ID_PLX_9050, quirk_plx_pci9050);
/*
 * The following Meilhaus (vendor ID 0x1402) device IDs (amongst others)
 * may be using the PLX PCI 9050: 0x0630, 0x0940, 0x0950, 0x0960, 0x100b,
 * 0x1400, 0x140a, 0x140b, 0x14e0, 0x14ea, 0x14eb, 0x1604, 0x1608, 0x160c,
 * 0x168f, 0x2000, 0x2600, 0x3000, 0x810a, 0x810b.
 *
 * Currently, device IDs 0x2000 and 0x2600 are used by the Comedi "me_daq"
 * driver.
 */
DECLARE_PCI_FIXUP_HEADER(0x1402, 0x2000, quirk_plx_pci9050);
DECLARE_PCI_FIXUP_HEADER(0x1402, 0x2600, quirk_plx_pci9050);

/**
 * @brief 修正 Netmos 多串口设备的类别码
 *
 * @details 这些多串口/并口组合设备即使带并口也被标识为 SERIAL，
 *          会被串口驱动抢占；当子系统 ID 表明存在并口时，
 *          将类别改为 COMMUNICATION_OTHER，交给 parport_serial 处理。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_netmos(struct pci_dev *dev)
{
    uint32_t num_parallel = (dev->subsystem_device & 0xf0) >> 4;
    uint32_t num_serial   = dev->subsystem_device & 0xf;

    /*
     * These Netmos parts are multiport serial devices with optional
     * parallel ports.  Even when parallel ports are present, they
     * are identified as class SERIAL, which means the serial driver
     * will claim them.  To prevent this, mark them as class OTHER.
     * These combo devices should be claimed by parport_serial.
     *
     * The subdevice ID is of the form 0x00PS, where <P> is the number
     * of parallel ports and <S> is the number of serial ports.
     */
    switch (dev->device) {
        case PCI_DEVICE_ID_NETMOS_9835:

            /* Well, this rule doesn't hold for the following 9835 device */
            if (dev->subsystem_vendor == PCI_VENDOR_ID_IBM && dev->subsystem_device == 0x0299) {
                return;
            }

        case PCI_DEVICE_ID_NETMOS_9735:
        case PCI_DEVICE_ID_NETMOS_9745:
        case PCI_DEVICE_ID_NETMOS_9845:
        case PCI_DEVICE_ID_NETMOS_9855:
            if (num_parallel) {
                dev_info(
                    &dev->dev, "Netmos %04x (%u parallel, %u serial); changing class SERIAL to OTHER (use parport_serial)\n", dev->device,
                    num_parallel, num_serial);
                dev->class = (PCI_CLASS_COMMUNICATION_OTHER << 8) | (dev->class & 0xff);
            }
        default:
            break;
    }
}

DECLARE_PCI_FIXUP_CLASS_HEADER(PCI_VENDOR_ID_NETMOS, PCI_ANY_ID, PCI_CLASS_COMMUNICATION_SERIAL, 8, quirk_netmos);

/**
 * @brief 关闭固件遗留开启的 Intel e100 网卡中断
 *
 * @details 仅处理 e100 系列设备：要求设备处于 D0 且内存空间已映射，
 *          若 CSR 中命令寄存器高位为 0 则写 1，避免驱动加载前的中断风暴。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_e100_interrupt(struct pci_dev *dev)
{
    uint16_t         command, pmcsr;
    uint8_t __iomem *csr;
    uint8_t          cmd_hi;

    switch (dev->device) {
        /* PCI IDs taken from drivers/net/e100.c */
        case 0x1029:
        case 0x1030 ... 0x1034:
        case 0x1038 ... 0x103E:
        case 0x1050 ... 0x1057:
        case 0x1059:
        case 0x1064 ... 0x106B:
        case 0x1091 ... 0x1095:
        case 0x1209:
        case 0x1229:
        case 0x2449:
        case 0x2459:
        case 0x245D:
        case 0x27DC:
            break;

        default:
            return;
    }

    /*
     * Some firmware hands off the e100 with interrupts enabled,
     * which can cause a flood of interrupts if packets are
     * received before the driver attaches to the device.  So
     * disable all e100 interrupts here.  The driver will
     * re-enable them when it's ready.
     */
    pci_read_config_word(dev, PCI_COMMAND, &command);

    if (!(command & PCI_COMMAND_MEMORY) || !pci_resource_start(dev, 0)) {
        return;
    }

    /*
     * Check that the device is in the D0 power state. If it's not,
     * there is no point to look any further.
     */
    if (dev->pm_cap) {
        pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);

        if ((pmcsr & PCI_PM_CTRL_STATE_MASK) != PCI_D0) {
            return;
        }
    }

    /* Convert from PCI bus to resource space.  */
    csr = ioremap(pci_resource_start(dev, 0), 8);

    if (!csr) {
        dev_warn(&dev->dev, "Can't map e100 registers\n");
        return;
    }

    cmd_hi = readb(csr + 3);

    if (cmd_hi == 0) {
        dev_warn(&dev->dev, "Firmware left e100 interrupts enabled; disabling\n");
        writeb(1, csr + 3);
    }

    iounmap(csr);
}

DECLARE_PCI_FIXUP_CLASS_FINAL(PCI_VENDOR_ID_INTEL, PCI_ANY_ID, PCI_CLASS_NETWORK_ETHERNET, 8, quirk_e100_interrupt);

/**
 * @brief 禁用 Intel 82575/82598 链路的 L0S 电源状态
 *
 * @details 这些设备退出 L0S 时可能出现数据损坏，
 *          调用 pci_disable_link_state() 关闭 L0S。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_disable_aspm_l0s(struct pci_dev *dev)
{
    dev_info(&dev->dev, "Disabling L0s\n");
    pci_disable_link_state(dev, PCIE_LINK_STATE_L0S);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10a7, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10a9, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10b6, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10c6, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10c7, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10c8, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10d6, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10db, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10dd, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10e1, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10ec, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10f1, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x10f4, quirk_disable_aspm_l0s);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x1508, quirk_disable_aspm_l0s);

/**
 * @brief 为 rev 1 的 NCR 53c810 补齐类别码
 *
 * @details 该类芯片未设置类别码，导致资源不会被重新映射；
 *          若类别为 PCI_CLASS_NOT_DEFINED 则设为 STORAGE_SCSI。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void fixup_rev1_53c810(struct pci_dev *dev)
{
    /* rev 1 ncr53c810 chips don't set the class at all which means
     * they don't get their resources remapped. Fix that here.
     */

    if (dev->class == PCI_CLASS_NOT_DEFINED) {
        dev_info(&dev->dev, "NCR 53c810 rev 1 detected; setting PCI class\n");
        dev->class = PCI_CLASS_STORAGE_SCSI;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_NCR, PCI_DEVICE_ID_NCR_53C810, fixup_rev1_53c810);

/**
 * @brief 启用 Intel P64H2 的 1KB I/O 空间粒度
 *
 * @details 读取 0x40 寄存器的 bit9，若已置位则设置 io_window_1k，
 *          使后续 I/O 窗口按 1KB 粒度对齐。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_p64h2_1k_io(struct pci_dev *dev)
{
    uint16_t en1k;

    pci_read_config_word(dev, 0x40, &en1k);

    if (en1k & 0x200) {
        dev_info(&dev->dev, "Enable I/O Space to 1KB granularity\n");
        dev->io_window_1k = 1;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x1460, quirk_p64h2_1k_io);

/**
 * @brief 强制链接 NVIDIA CK804 的 AER 扩展能力
 *
 * @details 某些情况下 AER 未链接到扩展能力链；在配置空间 0xf41 中
 *          置位 bit5，将其挂入扩展能力链。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_nvidia_ck804_pcie_aer_ext_cap(struct pci_dev *dev)
{
    uint8_t b;

    if (pci_read_config_byte(dev, 0xf41, &b) == 0) {
        if (!(b & 0x20)) {
            pci_write_config_byte(dev, 0xf41, b | 0x20);
            dev_info(&dev->dev, "Linking AER extended capability\n");
        }
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_CK804_PCIE, quirk_nvidia_ck804_pcie_aer_ext_cap);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_CK804_PCIE, quirk_nvidia_ck804_pcie_aer_ext_cap);

/**
 * @brief 关闭 VIA CX700 的 PCI 总线停泊与主设备读缓存
 *
 * @details 仅当总线上存在第二个（外置）VT6212L 时生效：清除 0x76 的
 *          bit6 关闭总线停泊，并在 0x72 非零时清读缓存、将总线超时
 *          设为 1x16 PCLK 并关闭读 FIFO 定时器，避免 USB2.0 丢包。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_via_cx700_pci_parking_caching(struct pci_dev *dev)
{
    /*
     * Disable PCI Bus Parking and PCI Master read caching on CX700
     * which causes unspecified timing errors with a VT6212L on the PCI
     * bus leading to USB2.0 packet loss.
     *
     * This quirk is only enabled if a second (on the external PCI bus)
     * VT6212L is found -- the CX700 core itself also contains a USB
     * host controller with the same PCI ID as the VT6212L.
     */

    /* Count VT6212L instances */
    struct pci_dev *p = pci_get_device(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8235_USB_2, NULL);
    uint8_t         b;

    /* p should contain the first (internal) VT6212L -- see if we have
       an external one by searching again */
    p = pci_get_device(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8235_USB_2, p);

    if (!p) {
        return;
    }

    pci_dev_put(p);

    if (pci_read_config_byte(dev, 0x76, &b) == 0) {
        if (b & 0x40) {
            /* Turn off PCI Bus Parking */
            pci_write_config_byte(dev, 0x76, b ^ 0x40);

            dev_info(&dev->dev, "Disabling VIA CX700 PCI parking\n");
        }
    }

    if (pci_read_config_byte(dev, 0x72, &b) == 0) {
        if (b != 0) {
            /* Turn off PCI Master read caching */
            pci_write_config_byte(dev, 0x72, 0x0);

            /* Set PCI Master Bus time-out to "1x16 PCLK" */
            pci_write_config_byte(dev, 0x75, 0x1);

            /* Disable "Read FIFO Timer" */
            pci_write_config_byte(dev, 0x77, 0x0);

            dev_info(&dev->dev, "Disabling VIA CX700 PCI caching\n");
        }
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, 0x324e, quirk_via_cx700_pci_parking_caching);

/**
 * @brief 限制 Broadcom 570x 网卡 VPD 的读写长度
 *
 * @details 5706/5706S/5708/5708S 及 rev A 的 5709 在读取超过 VPD
 *          结束标签后会挂死，故将 vpd->len 限制为 0x80。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_brcm_570x_limit_vpd(struct pci_dev *dev)
{
    /*
     * Only disable the VPD capability for 5706, 5706S, 5708,
     * 5708S and 5709 rev. A
     */
    if ((dev->device == PCI_DEVICE_ID_NX2_5706) || (dev->device == PCI_DEVICE_ID_NX2_5706S) || (dev->device == PCI_DEVICE_ID_NX2_5708) ||
        (dev->device == PCI_DEVICE_ID_NX2_5708S) || ((dev->device == PCI_DEVICE_ID_NX2_5709) && (dev->revision & 0xf0) == 0x0)) {
        if (dev->vpd) {
            dev->vpd->len = 0x80;
        }
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5706, quirk_brcm_570x_limit_vpd);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5706S, quirk_brcm_570x_limit_vpd);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5708, quirk_brcm_570x_limit_vpd);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5708S, quirk_brcm_570x_limit_vpd);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5709, quirk_brcm_570x_limit_vpd);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_NX2_5709S, quirk_brcm_570x_limit_vpd);

/**
 * @brief 限制 Broadcom 5719 A0 的最大读请求大小
 *
 * @details 通过 0xf4 寄存器识别 5719 A0（0x05719000），
 *          若当前 MRRS 大于 2048 字节则下调为 2048。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_brcm_5719_limit_mrrs(struct pci_dev *dev)
{
    uint32_t rev;

    pci_read_config_dword(dev, 0xf4, &rev);

    /* Only CAP the MRRS if the device is a 5719 A0 */
    if (rev == 0x05719000) {
        int readrq = pcie_get_readrq(dev);

        if (readrq > 2048) {
            pcie_set_readrq(dev, 2048);
        }
    }
}

DECLARE_PCI_FIXUP_ENABLE(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5719, quirk_brcm_5719_limit_mrrs);

/**
 * @brief 暴露 Intel 82865/82875 MCH 的隐藏设备 6
 *
 * @details BIOS 通常隐藏用于配置溢出设备访问的 device 6；
 *          在 0xF4 寄存器中置位 bit1 使其可见。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_unhide_mch_dev6(struct pci_dev *dev)
{
    uint8_t reg;

    if (pci_read_config_byte(dev, 0xF4, &reg) == 0 && !(reg & 0x02)) {
        dev_info(&dev->dev, "Enabling MCH 'Overflow' Device\n");
        pci_write_config_byte(dev, 0xF4, reg | 0x02);
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82865_HB, quirk_unhide_mch_dev6);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82875_HB, quirk_unhide_mch_dev6);

#ifdef CONFIG_TILEPRO
/**
 * @brief 将 Tilera tilepro 平台的 PLX PEX8624 链路速度固定为 Gen1
 *
 * @details 仅当平台变量 tile_plx_gen1 置位时，向链路控制 2 寄存器
 *          0x98 写入 1 并延时 50ms，避免交换机错误地协商到 5GT/s。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_tile_plx_gen1(struct pci_dev *dev)
{
    if (tile_plx_gen1) {
        pci_write_config_dword(dev, 0x98, 0x1);
        mdelay(50);
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_PLX, 0x8624, quirk_tile_plx_gen1);
#endif /* CONFIG_TILEPRO */

#ifdef CONFIG_PCI_MSI
/**
 * @brief 全局禁用 MSI
 *
 * @details 部分芯片组不支持 MSI，且其控制的总线无法逐一标记；
 *          直接调用 pci_no_msi() 在整个系统中关闭 MSI。
 *
 * @param[in] dev 触发修正的 PCI 设备
 */
static void quirk_disable_all_msi(struct pci_dev *dev)
{
    pci_no_msi();
    dev_warn(&dev->dev, "MSI quirk detected; MSI disabled\n");
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_GCNB_LE, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_RS400_200, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_RS480, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_VT3336, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_VT3351, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_VT3364, quirk_disable_all_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8380_0, quirk_disable_all_msi);

/**
 * @brief 禁用下级总线上的 MSI
 *
 * @details 若设备带有下级总线，则在其 bus_flags 中置
 *          PCI_BUS_FLAGS_NO_MSI，禁止该总线上的设备使用 MSI。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_disable_msi(struct pci_dev *dev)
{
    if (dev->subordinate) {
        dev_warn(&dev->dev, "MSI quirk detected; subordinate MSI disabled\n");
        dev->subordinate->bus_flags |= PCI_BUS_FLAGS_NO_MSI;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8131_BRIDGE, quirk_disable_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_VIA, 0xa238, quirk_disable_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x5a3f, quirk_disable_msi);

/**
 * @brief 修正 AMD 780 北桥中 APC 桥的 MSI 支持
 *
 * @details 由于勘误 18，APC 桥的厂商/设备 ID 不可靠，故按槽位 1
 *          查找该桥，确认设备 ID 为 0x9602 后对其禁用 MSI。
 *
 * @param[in] host_bridge AMD 780 系列北桥设备
 */
static void quirk_amd_780_apc_msi(struct pci_dev *host_bridge)
{
    struct pci_dev *apc_bridge;

    apc_bridge = pci_get_slot(host_bridge->bus, PCI_DEVFN(1, 0));

    if (apc_bridge) {
        if (apc_bridge->device == 0x9602) {
            quirk_disable_msi(apc_bridge);
        }

        pci_dev_put(apc_bridge);
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, 0x9600, quirk_amd_780_apc_msi);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AMD, 0x9601, quirk_amd_780_apc_msi);

/**
 * @brief 判断设备的 HT MSI 映射能力是否已使能
 *
 * @details 遍历 HyperTransport 能力链查找 HT_CAPTYPE_MSI_MAPPING，
 *          读取其标志字节并返回使能状态；最多检查 48 项以防环链。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 找到且已使能返回 1，否则返回 0
 */
static int msi_ht_cap_enabled(struct pci_dev *dev)
{
    int pos, ttl = 48;

    pos = pci_find_ht_capability(dev, HT_CAPTYPE_MSI_MAPPING);

    while (pos && ttl--) {
        uint8_t flags;

        if (pci_read_config_byte(dev, pos + HT_MSI_FLAGS, &flags) == 0) {
            dev_info(&dev->dev, "Found %s HT MSI Mapping\n", flags & HT_MSI_FLAGS_ENABLE ? "enabled" : "disabled");
            return (flags & HT_MSI_FLAGS_ENABLE) != 0;
        }

        pos = pci_find_next_ht_capability(dev, pos, HT_CAPTYPE_MSI_MAPPING);
    }

    return 0;
}

/**
 * @brief 依据 HT MSI 映射状态禁用下级总线的 MSI
 *
 * @details 若设备带有下级总线且其 HT MSI 映射未使能，
 *          在下级总线的 bus_flags 中置 PCI_BUS_FLAGS_NO_MSI。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_msi_ht_cap(struct pci_dev *dev)
{
    if (dev->subordinate && !msi_ht_cap_enabled(dev)) {
        dev_warn(&dev->dev, "MSI quirk detected; subordinate MSI disabled\n");
        dev->subordinate->bus_flags |= PCI_BUS_FLAGS_NO_MSI;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_HT2000_PCIE, quirk_msi_ht_cap);

/**
 * @brief 修正 NVIDIA CK804 双 HT MSI 映射的 MSI 使能判断
 *
 * @details CK804 可能有两个 HT MSI 映射，只要其中任一使能即支持 MSI；
 *          同时检查本设备与同总线槽位 0 的根设备，两者均未使能时
 *          禁用下级总线的 MSI。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_nvidia_ck804_msi_ht_cap(struct pci_dev *dev)
{
    struct pci_dev *pdev;

    if (!dev->subordinate) {
        return;
    }

    /* check HT MSI cap on this chipset and the root one.
     * a single one having MSI is enough to be sure that MSI are supported.
     */
    pdev = pci_get_slot(dev->bus, 0);

    if (!pdev) {
        return;
    }

    if (!msi_ht_cap_enabled(dev) && !msi_ht_cap_enabled(pdev)) {
        dev_warn(&dev->dev, "MSI quirk detected; subordinate MSI disabled\n");
        dev->subordinate->bus_flags |= PCI_BUS_FLAGS_NO_MSI;
    }

    pci_dev_put(pdev);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_CK804_PCIE, quirk_nvidia_ck804_msi_ht_cap);

/**
 * @brief 强制使能 HT 桥的 MSI 映射能力
 *
 * @details 遍历 HyperTransport 能力链中的所有 HT_CAPTYPE_MSI_MAPPING，
 *          在其标志字节中置 HT_MSI_FLAGS_ENABLE。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void ht_enable_msi_mapping(struct pci_dev *dev)
{
    int pos, ttl = 48;

    pos = pci_find_ht_capability(dev, HT_CAPTYPE_MSI_MAPPING);

    while (pos && ttl--) {
        uint8_t flags;

        if (pci_read_config_byte(dev, pos + HT_MSI_FLAGS, &flags) == 0) {
            dev_info(&dev->dev, "Enabling HT MSI Mapping\n");

            pci_write_config_byte(dev, pos + HT_MSI_FLAGS, flags | HT_MSI_FLAGS_ENABLE);
        }

        pos = pci_find_next_ht_capability(dev, pos, HT_CAPTYPE_MSI_MAPPING);
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SERVERWORKS, PCI_DEVICE_ID_SERVERWORKS_HT1000_PXB, ht_enable_msi_mapping);

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_AMD, PCI_DEVICE_ID_AMD_8132_BRIDGE, ht_enable_msi_mapping);

/**
 * @brief 在华硕 P5N32-SLI 主板上禁用 MCP55 网卡的 MSI
 *
 * @details 通过 DMI 主板名称匹配 P5N32-SLI PREMIUM 或 P5N32-E SLI，
 *          命中则将设备的 no_msi 置 1。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void nvenet_msi_disable(struct pci_dev *dev)
{
    const char *board_name = dmi_get_system_info(DMI_BOARD_NAME);

    if (board_name && (strstr(board_name, "P5N32-SLI PREMIUM") || strstr(board_name, "P5N32-E SLI"))) {
        dev_info(&dev->dev, "Disabling msi for MCP55 NIC on P5N32-SLI\n");
        dev->no_msi = 1;
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_NVENET_15, nvenet_msi_disable);

/**
 * @brief 修正 NVIDIA MCP55 桥的遗留中断路由寄存器
 *
 * @details 仅处理带 HyperTransport 能力的设备；读取寄存器 0x74，
 *          清除 bit2 与 bit15，使遗留中断广播到所有在线 CPU 而非仅 BSP。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void nvbridge_check_legacy_irq_routing(struct pci_dev *dev)
{
    uint32_t cfg;

    if (!pci_find_capability(dev, PCI_CAP_ID_HT)) {
        return;
    }

    pci_read_config_dword(dev, 0x74, &cfg);

    if (cfg & ((1 << 2) | (1 << 15))) {
        printk(KERN_INFO "Rewriting irq routing register on MCP55\n");
        cfg &= ~((1 << 2) | (1 << 15));
        pci_write_config_dword(dev, 0x74, cfg);
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_MCP55_BRIDGE_V0, nvbridge_check_legacy_irq_routing);

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_MCP55_BRIDGE_V4, nvbridge_check_legacy_irq_routing);

/**
 * @brief 检查设备的 HT MSI 映射能力存在与使能情况
 *
 * @details 遍历 HyperTransport 能力链：发现映射能力记 found=1，
 *          发现任一映射已使能则记 found=2 并提前结束。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 0 表示无映射能力，1 表示存在但未使能，2 表示已使能
 */

static int ht_check_msi_mapping(struct pci_dev *dev)
{
    int pos, ttl = 48;
    int found = 0;

    /* check if there is HT MSI cap or enabled on this device */
    pos       = pci_find_ht_capability(dev, HT_CAPTYPE_MSI_MAPPING);

    while (pos && ttl--) {
        uint8_t flags;

        if (found < 1) {
            found = 1;
        }

        if (pci_read_config_byte(dev, pos + HT_MSI_FLAGS, &flags) == 0) {
            if (flags & HT_MSI_FLAGS_ENABLE) {
                if (found < 2) {
                    found = 2;
                    break;
                }
            }
        }

        pos = pci_find_next_ht_capability(dev, pos, HT_CAPTYPE_MSI_MAPPING);
    }

    return found;
}

/**
 * @brief 判断 HT 主桥下方是否存在带 MSI 映射的叶子设备
 *
 * @details 从主桥所在槽位之后开始扫描同一总线上的设备，
 *          遇到下一个 HT 从桥则停止；若途中发现带 HT MSI 映射的设备
 *          则返回 1。
 *
 * @param[in] host_bridge 待检查的 HT 主桥设备
 *
 * @return 存在带 MSI 映射的叶子设备返回 1，否则返回 0
 */

static int host_bridge_with_leaf(struct pci_dev *host_bridge)
{
    struct pci_dev *dev;
    int             pos;
    int             i, dev_no;
    int             found = 0;

    dev_no                = host_bridge->devfn >> 3;

    for (i = dev_no + 1; i < 0x20; i++) {
        dev = pci_get_slot(host_bridge->bus, PCI_DEVFN(i, 0));

        if (!dev) {
            continue;
        }

        /* found next host bridge ?*/
        pos = pci_find_ht_capability(dev, HT_CAPTYPE_SLAVE);

        if (pos != 0) {
            pci_dev_put(dev);
            break;
        }

        if (ht_check_msi_mapping(dev)) {
            found = 1;
            pci_dev_put(dev);
            break;
        }

        pci_dev_put(dev);
    }

    return found;
}

#define PCI_HT_CAP_SLAVE_CTRL0 4 /* link control */
#define PCI_HT_CAP_SLAVE_CTRL1 8 /* link control to */

/**
 * @brief 判断 HT 设备是否为链末端
 *
 * @details 读取 HT 从桥能力中的链路控制寄存器（由能力标志 bit10
 *          选择 CTRL0 或 CTRL1），若 bit6 置位则认为是链末端。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 链末端返回 1，否则返回 0
 */

static int is_end_of_ht_chain(struct pci_dev *dev)
{
    int      pos, ctrl_off;
    int      end = 0;
    uint16_t flags, ctrl;

    pos = pci_find_ht_capability(dev, HT_CAPTYPE_SLAVE);

    if (!pos) {
        goto out;
    }

    pci_read_config_word(dev, pos + PCI_CAP_FLAGS, &flags);

    ctrl_off = ((flags >> 10) & 1) ? PCI_HT_CAP_SLAVE_CTRL0 : PCI_HT_CAP_SLAVE_CTRL1;
    pci_read_config_word(dev, pos + ctrl_off, &ctrl);

    if (ctrl & (1 << 6)) {
        end = 1;
    }

out:
    return end;
}

/**
 * @brief 为 NVIDIA HT 设备启用 MSI 映射
 *
 * @details 从当前设备所在槽位向上查找带 HT 从桥能力的主桥；
 *          若不存在、当前设备本身是带叶子的链末端、或主桥已使能
 *          HT MSI 映射，则不做处理；否则对该设备启用 MSI 映射。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void nv_ht_enable_msi_mapping(struct pci_dev *dev)
{
    struct pci_dev *host_bridge;
    int             pos;
    int             i, dev_no;
    int             found = 0;

    dev_no                = dev->devfn >> 3;

    for (i = dev_no; i >= 0; i--) {
        host_bridge = pci_get_slot(dev->bus, PCI_DEVFN(i, 0));

        if (!host_bridge) {
            continue;
        }

        pos = pci_find_ht_capability(host_bridge, HT_CAPTYPE_SLAVE);

        if (pos != 0) {
            found = 1;
            break;
        }

        pci_dev_put(host_bridge);
    }

    if (!found) {
        return;
    }

    /* don't enable end_device/host_bridge with leaf directly here */
    if (host_bridge == dev && is_end_of_ht_chain(host_bridge) && host_bridge_with_leaf(host_bridge)) {
        goto out;
    }

    /* root did that ! */
    if (msi_ht_cap_enabled(host_bridge)) {
        goto out;
    }

    ht_enable_msi_mapping(dev);

out:
    pci_dev_put(host_bridge);
}

/**
 * @brief 关闭设备上的 HT MSI 映射
 *
 * @details 遍历所有 HT_CAPTYPE_MSI_MAPPING 能力，
 *          清除其标志字节中的 HT_MSI_FLAGS_ENABLE。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void ht_disable_msi_mapping(struct pci_dev *dev)
{
    int pos, ttl = 48;

    pos = pci_find_ht_capability(dev, HT_CAPTYPE_MSI_MAPPING);

    while (pos && ttl--) {
        uint8_t flags;

        if (pci_read_config_byte(dev, pos + HT_MSI_FLAGS, &flags) == 0) {
            dev_info(&dev->dev, "Disabling HT MSI Mapping\n");

            pci_write_config_byte(dev, pos + HT_MSI_FLAGS, flags & ~HT_MSI_FLAGS_ENABLE);
        }

        pos = pci_find_next_ht_capability(dev, pos, HT_CAPTYPE_MSI_MAPPING);
    }
}

/**
 * @brief NVIDIA/ALi HT MSI 映射修正的公共实现
 *
 * @details 若设备带 HT MSI 映射能力：主桥支持 HT 且映射尚未使能时，
 *          按 all 决定是直接使能还是仅对叶子设备使能；主桥不支持 HT
 *          但映射已使能时，关闭该设备上的映射。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 * @param[in] all 非零表示对所有匹配设备使能映射，零表示仅对叶子设备
 */

static void __nv_msi_ht_cap_quirk(struct pci_dev *dev, int all)
{
    struct pci_dev *host_bridge;
    int             pos;
    int             found;

    if (!pci_msi_enabled()) {
        return;
    }

    /* check if there is HT MSI cap or enabled on this device */
    found = ht_check_msi_mapping(dev);

    /* no HT MSI CAP */
    if (found == 0) {
        return;
    }

    /*
     * HT MSI mapping should be disabled on devices that are below
     * a non-Hypertransport host bridge. Locate the host bridge...
     */
    host_bridge = pci_get_bus_and_slot(0, PCI_DEVFN(0, 0));

    if (host_bridge == NULL) {
        dev_warn(&dev->dev, "nv_msi_ht_cap_quirk didn't locate host bridge\n");
        return;
    }

    pos = pci_find_ht_capability(host_bridge, HT_CAPTYPE_SLAVE);

    if (pos != 0) {
        /* Host bridge is to HT */
        if (found == 1) {
            /* it is not enabled, try to enable it */
            if (all) {
                ht_enable_msi_mapping(dev);
            } else {
                nv_ht_enable_msi_mapping(dev);
            }
        }

        goto out;
    }

    /* HT MSI is not enabled */
    if (found == 1) {
        goto out;
    }

    /* Host bridge is not to HT, disable HT MSI mapping on this device */
    ht_disable_msi_mapping(dev);

out:
    pci_dev_put(host_bridge);
}

/**
 * @brief 对设备执行全量 HT MSI 映射修正
 *
 * @details 以 all=1 调用 __nv_msi_ht_cap_quirk()，
 *          对所有匹配设备尝试使能映射。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void nv_msi_ht_cap_quirk_all(struct pci_dev *dev)
{
    return __nv_msi_ht_cap_quirk(dev, 1);
}

/**
 * @brief 对设备执行仅叶子的 HT MSI 映射修正
 *
 * @details 以 all=0 调用 __nv_msi_ht_cap_quirk()，
 *          仅对叶子设备使能映射。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void nv_msi_ht_cap_quirk_leaf(struct pci_dev *dev)
{
    return __nv_msi_ht_cap_quirk(dev, 0);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_NVIDIA, PCI_ANY_ID, nv_msi_ht_cap_quirk_leaf);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_NVIDIA, PCI_ANY_ID, nv_msi_ht_cap_quirk_leaf);

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_AL, PCI_ANY_ID, nv_msi_ht_cap_quirk_all);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_AL, PCI_ANY_ID, nv_msi_ht_cap_quirk_all);

/**
 * @brief 标记设备存在 MSI 与 INTx 互斥缺陷
 *
 * @details 置位 PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG，
 *          供后续 MSI 使能逻辑避开该问题。
 *
 * @param[in,out] dev 待标记的 PCI 设备
 */

static void quirk_msi_intx_disable_bug(struct pci_dev *dev)
{
    dev->dev_flags |= PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG;
}

/**
 * @brief 按 SB700 修订号标记 MSI 与 INTx 互斥缺陷
 *
 * @details 查找 ATI SBx00 SMBus 控制器，若其修订号在 0x30~0x3A 之间
 *          （A21 之前的 SB700），则置位
 *          PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG。
 *
 * @param[in,out] dev 待标记的 PCI 设备
 */

static void quirk_msi_intx_disable_ati_bug(struct pci_dev *dev)
{
    struct pci_dev *p;

    /* SB700 MSI issue will be fixed at HW level from revision A21,
     * we need check PCI REVISION ID of SMBus controller to get SB700
     * revision.
     */
    p = pci_get_device(PCI_VENDOR_ID_ATI, PCI_DEVICE_ID_ATI_SBX00_SMBUS, NULL);

    if (!p) {
        return;
    }

    if ((p->revision < 0x3B) && (p->revision >= 0x30)) {
        dev->dev_flags |= PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG;
    }

    pci_dev_put(p);
}

/**
 * @brief 按芯片修订号标记 QCA 网卡 MSI 与 INTx 互斥缺陷
 *
 * @details AR816X/AR817X/E210X 从 rev 0x18 起硬件修复该问题，
 *          修订号更低时置位 PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG。
 *
 * @param[in,out] dev 待标记的 PCI 设备
 */

static void quirk_msi_intx_disable_qca_bug(struct pci_dev *dev)
{
    /* AR816X/AR817X/E210X MSI is fixed at HW level from revision 0x18 */
    if (dev->revision < 0x18) {
        dev_info(&dev->dev, "set MSI_INTX_DISABLE_BUG flag\n");
        dev->dev_flags |= PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG;
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5780, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5780S, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5714, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5714S, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5715, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_TIGON3_5715S, quirk_msi_intx_disable_bug);

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4390, quirk_msi_intx_disable_ati_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4391, quirk_msi_intx_disable_ati_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4392, quirk_msi_intx_disable_ati_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4393, quirk_msi_intx_disable_ati_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4394, quirk_msi_intx_disable_ati_bug);

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4373, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4374, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATI, 0x4375, quirk_msi_intx_disable_bug);

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1062, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1063, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x2060, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x2062, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1073, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1083, quirk_msi_intx_disable_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1090, quirk_msi_intx_disable_qca_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x1091, quirk_msi_intx_disable_qca_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x10a0, quirk_msi_intx_disable_qca_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0x10a1, quirk_msi_intx_disable_qca_bug);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_ATTANSIC, 0xe091, quirk_msi_intx_disable_qca_bug);
#endif /* CONFIG_PCI_MSI */

/**
 * @brief 将设备标记为热插拔桥
 *
 * @details 置位 is_hotplug_bridge，使资源分配支持通过
 *          pci=hpmemsize/pci=hpiosize 参数为热插拔预留窗口。
 *
 * @param[in,out] dev 待标记的 PCI 设备
 */
static void quirk_hotplug_bridge(struct pci_dev *dev)
{
    dev->is_hotplug_bridge = 1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_HINT, 0x0020, quirk_hotplug_bridge);

/*
 * This is a quirk for the Ricoh MMC controller found as a part of
 * some mulifunction chips.

 * This is very similar and based on the ricoh_mmc driver written by
 * Philip Langdale. Thank you for these magic sequences.
 *
 * These chips implement the four main memory card controllers (SD, MMC, MS, xD)
 * and one or both of cardbus or firewire.
 *
 * It happens that they implement SD and MMC
 * support as separate controllers (and PCI functions). The linux SDHCI
 * driver supports MMC cards but the chip detects MMC cards in hardware
 * and directs them to the MMC controller - so the SDHCI driver never sees
 * them.
 *
 * To get around this, we must disable the useless MMC controller.
 * At that point, the SDHCI controller will start seeing them
 * It seems to be the case that the relevant PCI registers to deactivate the
 * MMC controller live on PCI function 0, which might be the cardbus controller
 * or the firewire controller, depending on the particular chip in question
 *
 * This has to be done early, because as soon as we disable the MMC controller
 * other pci functions shift up one level, e.g. function #2 becomes function
 * #1, and this will confuse the pci core.
 */

#ifdef CONFIG_MMC_RICOH_MMC
/**
 * @brief 通过 CardBus 接口关闭 Ricoh RL5C476 的专有 MMC 控制器
 *
 * @details 仅处理功能 0：若 0xB7 的 bit1 未置位，则借助 0x8E 写使能
 *          与 0x8D 目标寄存器置位该位，使 MMC 卡交由标准 SDHCI
 *          控制器处理。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void ricoh_mmc_fixup_rl5c476(struct pci_dev *dev)
{
    /* disable via cardbus interface */
    uint8_t write_enable;
    uint8_t write_target;
    uint8_t disable;

    /* disable must be done via function #0 */
    if (PCI_FUNC(dev->devfn)) {
        return;
    }

    pci_read_config_byte(dev, 0xB7, &disable);

    if (disable & 0x02) {
        return;
    }

    pci_read_config_byte(dev, 0x8E, &write_enable);
    pci_write_config_byte(dev, 0x8E, 0xAA);
    pci_read_config_byte(dev, 0x8D, &write_target);
    pci_write_config_byte(dev, 0x8D, 0xB7);
    pci_write_config_byte(dev, 0xB7, disable | 0x02);
    pci_write_config_byte(dev, 0x8E, write_enable);
    pci_write_config_byte(dev, 0x8D, write_target);

    dev_notice(&dev->dev, "proprietary Ricoh MMC controller disabled (via cardbus function)\n");
    dev_notice(&dev->dev, "MMC cards are now supported by standard SDHCI controller\n");
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_RL5C476, ricoh_mmc_fixup_rl5c476);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_RL5C476, ricoh_mmc_fixup_rl5c476);

/**
 * @brief 通过 FireWire 接口关闭 Ricoh R5C832 的专有 MMC 控制器
 *
 * @details 仅处理功能 0：对 R5CE822/R5CE823 先用 0xf9/0xfc 密钥
 *          将 SD 基频从 200MHz 降到 50MHz；随后通过 0xCA 写使能
 *          置位 0xCB 的 bit1，禁用 MMC 控制器。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void ricoh_mmc_fixup_r5c832(struct pci_dev *dev)
{
    /* disable via firewire interface */
    uint8_t write_enable;
    uint8_t disable;

    /* disable must be done via function #0 */
    if (PCI_FUNC(dev->devfn)) {
        return;
    }

    /*
     * RICOH 0xe822 and 0xe823 SD/MMC card readers fail to recognize
     * certain types of SD/MMC cards. Lowering the SD base
     * clock frequency from 200Mhz to 50Mhz fixes this issue.
     *
     * 0x150 - SD2.0 mode enable for changing base clock
     *     frequency to 50Mhz
     * 0xe1  - Base clock frequency
     * 0x32  - 50Mhz new clock frequency
     * 0xf9  - Key register for 0x150
     * 0xfc  - key register for 0xe1
     */
    if (dev->device == PCI_DEVICE_ID_RICOH_R5CE822 || dev->device == PCI_DEVICE_ID_RICOH_R5CE823) {
        pci_write_config_byte(dev, 0xf9, 0xfc);
        pci_write_config_byte(dev, 0x150, 0x10);
        pci_write_config_byte(dev, 0xf9, 0x00);
        pci_write_config_byte(dev, 0xfc, 0x01);
        pci_write_config_byte(dev, 0xe1, 0x32);
        pci_write_config_byte(dev, 0xfc, 0x00);

        dev_notice(&dev->dev, "MMC controller base frequency changed to 50Mhz.\n");
    }

    pci_read_config_byte(dev, 0xCB, &disable);

    if (disable & 0x02) {
        return;
    }

    pci_read_config_byte(dev, 0xCA, &write_enable);
    pci_write_config_byte(dev, 0xCA, 0x57);
    pci_write_config_byte(dev, 0xCB, disable | 0x02);
    pci_write_config_byte(dev, 0xCA, write_enable);

    dev_notice(&dev->dev, "proprietary Ricoh MMC controller disabled (via firewire function)\n");
    dev_notice(&dev->dev, "MMC cards are now supported by standard SDHCI controller\n");
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5C832, ricoh_mmc_fixup_r5c832);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5C832, ricoh_mmc_fixup_r5c832);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5CE822, ricoh_mmc_fixup_r5c832);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5CE822, ricoh_mmc_fixup_r5c832);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5CE823, ricoh_mmc_fixup_r5c832);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_RICOH, PCI_DEVICE_ID_RICOH_R5CE823, ricoh_mmc_fixup_r5c832);
#endif /*CONFIG_MMC_RICOH_MMC*/

#ifdef CONFIG_DMAR_TABLE
#define VTUNCERRMSK_REG     0x1ac
#define VTD_MSK_SPEC_ERRORS (1 << 31)

/**
 * @brief 屏蔽 VT-d 规范定义错误的平台错误上报
 *
 * @details 在 VTUNCERRMSK 寄存器 0x1ac 中置位 bit31，避免 Intel 7500/5500
 *          等芯片组因 VT-d 错误产生 NMI/SMI 导致系统挂起；这些错误
 *          已由 VT-d 代码自行处理。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void vtd_mask_spec_errors(struct pci_dev *dev)
{
    uint32_t word;

    pci_read_config_dword(dev, VTUNCERRMSK_REG, &word);
    pci_write_config_dword(dev, VTUNCERRMSK_REG, word | VTD_MSK_SPEC_ERRORS);
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, 0x342e, vtd_mask_spec_errors);
DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_INTEL, 0x3c28, vtd_mask_spec_errors);
#endif

/**
 * @brief 为 TI 816x PCIe 设备补齐类别码
 *
 * @details 该系列设备在 PCIe 启动模式下未设置类别码，
 *          此处将其设为多媒体视频设备类。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void fixup_ti816x_class(struct pci_dev *dev)
{
    /* TI 816x devices do not have class code set when in PCIe boot mode */
    dev_info(&dev->dev, "Setting PCI class for 816x PCIe device\n");
    dev->class = PCI_CLASS_MULTIMEDIA_VIDEO;
}

DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_TI, 0xb800, PCI_CLASS_NOT_DEFINED, 0, fixup_ti816x_class);

/**
 * @brief 将设备支持的最大负载大小限制为 256 字节
 *
 * @details 部分 PCIe 设备按声明的 MPSS 工作不可靠，
 *          直接将 pcie_mpss 置为 1（对应 256 字节）。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void fixup_mpss_256(struct pci_dev *dev)
{
    dev->pcie_mpss = 1; /* 256 bytes */
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SOLARFLARE, PCI_DEVICE_ID_SOLARFLARE_SFC4000A_0, fixup_mpss_256);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SOLARFLARE, PCI_DEVICE_ID_SOLARFLARE_SFC4000A_1, fixup_mpss_256);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SOLARFLARE, PCI_DEVICE_ID_SOLARFLARE_SFC4000B, fixup_mpss_256);

/**
 * @brief 关闭 Intel 5000/5100 内存控制器的读完成合并
 *
 * @details 这些控制器在 256B MPS 下存在读完成合并勘误；当 PCIe 总线
 *          未被配置为 TUNE_OFF 时，清除 0x48 寄存器的 bit10 关闭合并，
 *          且不会重新开启（可能热插入 256B MPS 设备）。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_intel_mc_errata(struct pci_dev *dev)
{
    int      err;
    uint16_t rcc;

    if (pcie_bus_config == PCIE_BUS_TUNE_OFF) {
        return;
    }

    /* Intel errata specifies bits to change but does not say what they are.
     * Keeping them magical until such time as the registers and values can
     * be explained.
     */
    err = pci_read_config_word(dev, 0x48, &rcc);

    if (err) {
        dev_err(&dev->dev, "Error attempting to read the read completion coalescing register\n");
        return;
    }

    if (!(rcc & (1 << 10))) {
        return;
    }

    rcc &= ~(1 << 10);

    err = pci_write_config_word(dev, 0x48, rcc);

    if (err) {
        dev_err(&dev->dev, "Error attempting to write the read completion coalescing register\n");
        return;
    }

    pr_info_once("Read completion coalescing disabled due to hardware errata relating to 256B MPS\n");
}

/* Intel 5000 series memory controllers and ports 2-7 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25c0, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25d0, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25d4, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25d8, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e2, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e3, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e4, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e5, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e6, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25e7, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25f7, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25f8, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25f9, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x25fa, quirk_intel_mc_errata);
/* Intel 5100 series memory controllers and ports 2-7 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65c0, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e2, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e3, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e4, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e5, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e6, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65e7, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65f7, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65f8, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65f9, quirk_intel_mc_errata);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x65fa, quirk_intel_mc_errata);

/**
 * @brief 修正 Ivytown NTB 的 BAR 大小
 *
 * @details 硬件勘误导致 BAR 大小上报错误；读取 0xD0/0xD1 中记录的
 *          实际大小指数，按 2 的幂重算 resource[2] 与 resource[4] 的 end。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_intel_ntb(struct pci_dev *dev)
{
    int     rc;
    uint8_t val;

    rc = pci_read_config_byte(dev, 0x00D0, &val);

    if (rc) {
        return;
    }

    dev->resource[2].end = dev->resource[2].start + ((uint64_t)1 << val) - 1;

    rc                   = pci_read_config_byte(dev, 0x00D1, &val);

    if (rc) {
        return;
    }

    dev->resource[4].end = dev->resource[4].start + ((uint64_t)1 << val) - 1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x0e08, quirk_intel_ntb);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x0e0d, quirk_intel_ntb);

/**
 * @brief 记录修正函数调用的起始时间
 *
 * @details 输出调试信息；当 initcall_debug 打开时获取当前时间戳，
 *          供 fixup_debug_report() 计算耗时。
 *
 * @param[in] dev 正在修正的 PCI 设备
 * @param[in] fn 即将调用的修正函数
 *
 * @return initcall_debug 打开时返回起始时间戳，否则返回 0
 */

static ktime_t fixup_debug_start(struct pci_dev *dev, void (*fn)(struct pci_dev *dev))
{
    ktime_t calltime = ktime_set(0, 0);

    dev_dbg(&dev->dev, "calling %pF\n", fn);

    if (initcall_debug) {
        pr_debug("calling  %pF @ %i for %s\n", fn, task_pid_nr(current), dev_name(&dev->dev));
        calltime = ktime_get();
    }

    return calltime;
}

/**
 * @brief 输出修正函数调用的耗时
 *
 * @details 当 initcall_debug 打开时，计算与起始时间戳的差值，
 *          以微秒为单位打印修正函数的执行时间。
 *
 * @param[in] dev 正在修正的 PCI 设备
 * @param[in] calltime fixup_debug_start() 返回的起始时间戳
 * @param[in] fn 已调用的修正函数
 */

static void fixup_debug_report(struct pci_dev *dev, ktime_t calltime, void (*fn)(struct pci_dev *dev))
{
    ktime_t  delta, rettime;
    uint64_t duration;

    if (initcall_debug) {
        rettime  = ktime_get();
        delta    = ktime_sub(rettime, calltime);
        duration = (uint64_t)ktime_to_ns(delta) >> 10;
        pr_debug("pci fixup %pF returned after %lld usecs for %s\n", fn, duration, dev_name(&dev->dev));
    }
}

/*
 * Some BIOS implementations leave the Intel GPU interrupts enabled,
 * even though no one is handling them (f.e. i915 driver is never loaded).
 * Additionally the interrupt destination is not set up properly
 * and the interrupt ends up -somewhere-.
 *
 * These spurious interrupts are "sticky" and the kernel disables
 * the (shared) interrupt line after 100.000+ generated interrupts.
 *
 * Fix it by disabling the still enabled interrupts.
 * This resolves crashes often seen on monitor unplug.
 */
#define I915_DEIER_REG 0x4400c

/**
 * @brief 关闭 BIOS 遗留开启的 Intel 集成显卡中断
 *
 * @details 映射 BAR0 后检查 DEIER 寄存器 0x4400c，若非零则清零，
 *          避免无人处理的中断持续触发后被内核关闭共享中断线。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void disable_igfx_irq(struct pci_dev *dev)
{
    void __iomem *regs = pci_iomap(dev, 0, 0);

    if (regs == NULL) {
        dev_warn(&dev->dev, "igfx quirk: Can't iomap PCI device\n");
        return;
    }

    /* Check if any interrupt line is still enabled */
    if (readl(regs + I915_DEIER_REG) != 0) {
        dev_warn(&dev->dev, "BIOS left Intel GPU interrupts enabled; disabling\n");

        writel(0, regs + I915_DEIER_REG);
    }

    pci_iounmap(dev, regs);
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x0102, disable_igfx_irq);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x010a, disable_igfx_irq);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x0152, disable_igfx_irq);

/**
 * @brief 取消设备进入 D3 状态前的 10ms 延时
 *
 * @details 部分 Intel 芯片上的设备无需该延时，将 d3_delay 置 0。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_remove_d3_delay(struct pci_dev *dev)
{
    dev->d3_delay = 0;
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x0c00, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x0412, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x0c0c, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c31, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c3a, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c3d, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c2d, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c20, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c18, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c1c, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c26, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c4e, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c02, quirk_remove_d3_delay);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, 0x8c22, quirk_remove_d3_delay);

/**
 * @brief 标记设备不支持 INTx 屏蔽
 *
 * @details 部分设备通过 PCI_COMMAND_INTX_DISABLE 的自检但实际不支持
 *          该特性，置位 broken_intx_masking 使上层避开 INTx 屏蔽。
 *
 * @param[in,out] dev 待标记的 PCI 设备
 */
static void quirk_broken_intx_masking(struct pci_dev *dev)
{
    dev->broken_intx_masking = 1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_CHELSIO, 0x0030, quirk_broken_intx_masking);
DECLARE_PCI_FIXUP_HEADER(
    0x1814, 0x0601, /* Ralink RT2800 802.11n PCI */
    quirk_broken_intx_masking);
/*
 * Realtek RTL8169 PCI Gigabit Ethernet Controller (rev 10)
 * Subsystem: Realtek RTL8169/8110 Family PCI Gigabit Ethernet NIC
 *
 * RTL8110SC - Fails under PCI device assignment using DisINTx masking.
 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_REALTEK, 0x8169, quirk_broken_intx_masking);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MELLANOX, PCI_ANY_ID, quirk_broken_intx_masking);

#ifdef CONFIG_ACPI
/**
 * @brief 在挂起前切断 Apple Cactus Ridge Thunderbolt 控制器电源
 *
 * @details 仅对 Apple 主板的 PCIe 上行端口生效，且需存在
 *          DSB0.NHI0.SXIO/SXFP/SXLV 三个 ACPI 方法；按固定时序
 *          调用这些方法断电，恢复时由硬件自动上电。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_apple_poweroff_thunderbolt(struct pci_dev *dev)
{
    acpi_handle bridge, SXIO, SXFP, SXLV;

    if (!dmi_match(DMI_BOARD_VENDOR, "Apple Inc.")) {
        return;
    }

    if (pci_pcie_type(dev) != PCI_EXP_TYPE_UPSTREAM) {
        return;
    }

    bridge = ACPI_HANDLE(&dev->dev);

    if (!bridge) {
        return;
    }

    /*
     * SXIO and SXLV are present only on machines requiring this quirk.
     * TB bridges in external devices might have the same device id as those
     * on the host, but they will not have the associated ACPI methods. This
     * implicitly checks that we are at the right bridge.
     */
    if (ACPI_FAILURE(acpi_get_handle(bridge, "DSB0.NHI0.SXIO", &SXIO)) || ACPI_FAILURE(acpi_get_handle(bridge, "DSB0.NHI0.SXFP", &SXFP)) ||
        ACPI_FAILURE(acpi_get_handle(bridge, "DSB0.NHI0.SXLV", &SXLV))) {
        return;
    }

    dev_info(&dev->dev, "quirk: cutting power to thunderbolt controller...\n");

    /* magic sequence */
    acpi_execute_simple_method(SXIO, NULL, 1);
    acpi_execute_simple_method(SXFP, NULL, 0);
    msleep(300);
    acpi_execute_simple_method(SXLV, NULL, 0);
    acpi_execute_simple_method(SXIO, NULL, 0);
    acpi_execute_simple_method(SXLV, NULL, 0);
}

DECLARE_PCI_FIXUP_SUSPEND_LATE(PCI_VENDOR_ID_INTEL, 0x1547, quirk_apple_poweroff_thunderbolt);

/**
 * @brief 恢复时等待 Apple Thunderbolt 控制器重建 PCI 隧道
 *
 * @details 仅对 Apple 主板的下行端口生效；通过兄弟槽位定位 NHI 设备
 *          并校验其 ID，随后等待 NHI 完成恢复，确保隧道桥可用。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */
static void quirk_apple_wait_for_thunderbolt(struct pci_dev *dev)
{
    struct pci_dev *sibling = NULL;
    struct pci_dev *nhi     = NULL;

    if (!dmi_match(DMI_BOARD_VENDOR, "Apple Inc.")) {
        return;
    }

    if (pci_pcie_type(dev) != PCI_EXP_TYPE_DOWNSTREAM) {
        return;
    }

    /*
     * Find the NHI and confirm that we are a bridge on the tb host
     * controller and not on a tb endpoint.
     */
    sibling = pci_get_slot(dev->bus, 0x0);

    if (sibling == dev) {
        goto out; /* we are the downstream bridge to the NHI */
    }

    if (!sibling || !sibling->subordinate) {
        goto out;
    }

    nhi = pci_get_slot(sibling->subordinate, 0x0);

    if (!nhi) {
        goto out;
    }

    if (nhi->vendor != PCI_VENDOR_ID_INTEL || (nhi->device != 0x1547 && nhi->device != 0x156c) || nhi->subsystem_vendor != 0x2222 ||
        nhi->subsystem_device != 0x1111) {
        goto out;
    }

    dev_info(&dev->dev, "quirk: wating for thunderbolt to reestablish pci tunnels...\n");
    device_pm_wait_for_dev(&dev->dev, &nhi->dev);
out:
    pci_dev_put(nhi);
    pci_dev_put(sibling);
}

DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, 0x1547, quirk_apple_wait_for_thunderbolt);
DECLARE_PCI_FIXUP_RESUME_EARLY(PCI_VENDOR_ID_INTEL, 0x156d, quirk_apple_wait_for_thunderbolt);
#endif

/**
 * @brief 遍历并执行匹配的 PCI 修正项
 *
 * @details 对区间 [f, end) 中的每个修正项，按类别、厂商与设备 ID
 *          匹配后调用其钩子，并在 initcall_debug 打开时记录耗时。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 * @param[in] f 修正项区间起始
 * @param[in] end 修正项区间结束（不含）
 */

static void pci_do_fixups(struct pci_dev *dev, struct pci_fixup *f, struct pci_fixup *end)
{
    ktime_t calltime;

    for (; f < end; f++) {
        if ((f->class == (uint32_t)(dev->class >> f->class_shift) || f->class == (uint32_t)PCI_ANY_ID) &&
            (f->vendor == dev->vendor || f->vendor == (uint16_t)PCI_ANY_ID) && (f->device == dev->device || f->device == (uint16_t)PCI_ANY_ID)) {
            calltime = fixup_debug_start(dev, f->hook);
            f->hook(dev);
            fixup_debug_report(dev, calltime, f->hook);
        }
    }
}

extern struct pci_fixup __start_pci_fixups_early[];
extern struct pci_fixup __end_pci_fixups_early[];
extern struct pci_fixup __start_pci_fixups_header[];
extern struct pci_fixup __end_pci_fixups_header[];
extern struct pci_fixup __start_pci_fixups_final[];
extern struct pci_fixup __end_pci_fixups_final[];
extern struct pci_fixup __start_pci_fixups_enable[];
extern struct pci_fixup __end_pci_fixups_enable[];
extern struct pci_fixup __start_pci_fixups_resume[];
extern struct pci_fixup __end_pci_fixups_resume[];
extern struct pci_fixup __start_pci_fixups_resume_early[];
extern struct pci_fixup __end_pci_fixups_resume_early[];
extern struct pci_fixup __start_pci_fixups_suspend[];
extern struct pci_fixup __end_pci_fixups_suspend[];
extern struct pci_fixup __start_pci_fixups_suspend_late[];
extern struct pci_fixup __end_pci_fixups_suspend_late[];

static bool pci_apply_fixup_final_quirks;

/**
 * @brief 对设备执行指定阶段的 PCI 修正
 *
 * @details 根据修正阶段选择对应的链接器段区间并调用 pci_do_fixups()；
 *          final 阶段仅在 pci_apply_final_quirks 之后才会执行。
 *
 * @param[in] pass 修正阶段
 * @param[in,out] dev 待修正的 PCI 设备
 */

void pci_fixup_device(enum pci_fixup_pass pass, struct pci_dev *dev)
{
    struct pci_fixup *start, *end;

    switch (pass) {
        case pci_fixup_early:
            start = __start_pci_fixups_early;
            end   = __end_pci_fixups_early;
            break;

        case pci_fixup_header:
            start = __start_pci_fixups_header;
            end   = __end_pci_fixups_header;
            break;

        case pci_fixup_final:
            if (!pci_apply_fixup_final_quirks) {
                return;
            }

            start = __start_pci_fixups_final;
            end   = __end_pci_fixups_final;
            break;

        case pci_fixup_enable:
            start = __start_pci_fixups_enable;
            end   = __end_pci_fixups_enable;
            break;

        case pci_fixup_resume:
            start = __start_pci_fixups_resume;
            end   = __end_pci_fixups_resume;
            break;

        case pci_fixup_resume_early:
            start = __start_pci_fixups_resume_early;
            end   = __end_pci_fixups_resume_early;
            break;

        case pci_fixup_suspend:
            start = __start_pci_fixups_suspend;
            end   = __end_pci_fixups_suspend;
            break;

        case pci_fixup_suspend_late:
            start = __start_pci_fixups_suspend_late;
            end   = __end_pci_fixups_suspend_late;
            break;

        default:
            /* stupid compiler warning, you would think with an enum... */
            return;
    }

    pci_do_fixups(dev, start, end);
}

EXPORT_SYMBOL(pci_fixup_device);

/**
 * @brief 对所有 PCI 设备执行 final 阶段修正并确定缓存行大小
 *
 * @details 使能 final 修正后遍历全部 PCI 设备；若架构未显式设置
 *          pci_cache_line_size，则取各设备共享的 CLS 值，
 *          出现不一致时回退到默认值。
 *
 * @return 始终返回 0
 */

static int __init pci_apply_final_quirks(void)
{
    struct pci_dev *dev = NULL;
    uint8_t         cls = 0;
    uint8_t         tmp;

    if (pci_cache_line_size) {
        printk(KERN_DEBUG "PCI: CLS %u bytes\n", pci_cache_line_size << 2);
    }

    pci_apply_fixup_final_quirks = true;
    for_each_pci_dev(dev)
    {
        pci_fixup_device(pci_fixup_final, dev);

        /*
         * If arch hasn't set it explicitly yet, use the CLS
         * value shared by all PCI devices.  If there's a
         * mismatch, fall back to the default value.
         */
        if (!pci_cache_line_size) {
            pci_read_config_byte(dev, PCI_CACHE_LINE_SIZE, &tmp);

            if (!cls) {
                cls = tmp;
            }

            if (!tmp || cls == tmp) {
                continue;
            }

            printk(KERN_DEBUG "PCI: CLS mismatch (%u != %u), using %u bytes\n", cls << 2, tmp << 2, pci_dfl_cache_line_size << 2);
            pci_cache_line_size = pci_dfl_cache_line_size;
        }
    }

    if (!pci_cache_line_size) {
        printk(KERN_DEBUG "PCI: CLS %u bytes, default %u\n", cls << 2, pci_dfl_cache_line_size << 2);
        pci_cache_line_size = cls ? cls : pci_dfl_cache_line_size;
    }

    return 0;
}

fs_initcall_sync(pci_apply_final_quirks);

/**
 * @brief Intel USB 控制器的通用设备复位方法
 *
 * @details 设备专用复位方法用于在 FLR、PM D0->D3 等方法不可用时
 *          复位单个功能。本方法仅支持串行 USB 类设备：查找厂商自定义
 *          能力，向能力偏移 0x4 写入 1 并延时 100ms 完成复位。
 *
 * @param[in] dev 待复位的 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持该复位方法
 *
 * @return 成功返回 0，不支持返回 -ENOTTY
 */
static int reset_intel_generic_dev(struct pci_dev *dev, int probe)
{
    int pos;

    /* only implement PCI_CLASS_SERIAL_USB at present */
    if (dev->class == PCI_CLASS_SERIAL_USB) {
        pos = pci_find_capability(dev, PCI_CAP_ID_VNDR);

        if (!pos) {
            return -ENOTTY;
        }

        if (probe) {
            return 0;
        }

        pci_write_config_byte(dev, pos + 0x4, 1);
        msleep(100);

        return 0;
    } else {
        return -ENOTTY;
    }
}

/**
 * @brief 对 Intel 82599 SFP 虚拟功能执行 FLR 复位
 *
 * @details 82599 的 VF 仅在 PF DEVCAP 中声明 FLR 支持，无法使用
 *          pcie_flr()；此处直接等待未完成事务后置位 BCR_FLR 并延时 100ms。
 *
 * @param[in] dev 待复位的 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持该复位方法
 *
 * @return 始终返回 0
 */

static int reset_intel_82599_sfp_virtual_func(struct pci_dev *dev, int probe)
{
    /*
     * http://www.intel.com/content/dam/doc/datasheet/82599-10-gbe-controller-datasheet.pdf
     *
     * The 82599 supports FLR on VFs, but FLR support is reported only
     * in the PF DEVCAP (sec 9.3.10.4), not in the VF DEVCAP (sec 9.5).
     * Therefore, we can't use pcie_flr(), which checks the VF DEVCAP.
     */

    if (probe) {
        return 0;
    }

    if (!pci_wait_for_pending_transaction(dev)) {
        dev_err(&dev->dev, "transaction is not cleared; proceeding with reset anyway\n");
    }

    pcie_capability_set_word(dev, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_BCR_FLR);

    msleep(100);

    return 0;
}

#include "../gpu/drm/i915/i915_reg.h"
#define MSG_CTL               0x45010
#define NSDE_PWR_STATE        0xd0100
#define IGD_OPERATION_TIMEOUT 10000 /* set timeout 10 seconds */

/**
 * @brief 对 Ivy Bridge 集成显卡执行设备专用复位
 *
 * @details 映射 BAR0 后按固定序列写 MSG_CTL、SOUTH_CHICKEN2 与
 *          PCH_PP_CONTROL，轮询 PCH_PP_STATUS 直到复位完成，
 *          超时（10 秒）则仅告警；最后写 NSDE_PWR_STATE 并解除映射。
 *
 * @param[in] dev 待复位的 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持该复位方法
 *
 * @return 成功返回 0，映射失败返回 -ENOMEM
 */

static int reset_ivb_igd(struct pci_dev *dev, int probe)
{
    void __iomem *mmio_base;
    uint64_t      timeout;
    uint32_t      val;

    if (probe) {
        return 0;
    }

    mmio_base = pci_iomap(dev, 0, 0);

    if (!mmio_base) {
        return -ENOMEM;
    }

    iowrite32(0x00000002, mmio_base + MSG_CTL);

    /*
     * Clobbering SOUTH_CHICKEN2 register is fine only if the next
     * driver loaded sets the right bits. However, this's a reset and
     * the bits have been set by i915 previously, so we clobber
     * SOUTH_CHICKEN2 register directly here.
     */
    iowrite32(0x00000005, mmio_base + SOUTH_CHICKEN2);

    val = ioread32(mmio_base + PCH_PP_CONTROL) & 0xfffffffe;
    iowrite32(val, mmio_base + PCH_PP_CONTROL);

    timeout = jiffies + msecs_to_jiffies(IGD_OPERATION_TIMEOUT);

    do {
        val = ioread32(mmio_base + PCH_PP_STATUS);

        if ((val & 0xb0000000) == 0) {
            goto reset_complete;
        }

        msleep(10);
    } while (time_before(jiffies, timeout));

    dev_warn(&dev->dev, "timeout during reset\n");

reset_complete:
    iowrite32(0x00000002, mmio_base + NSDE_PWR_STATE);

    pci_iounmap(dev, mmio_base);
    return 0;
}

/**
 * @brief Chelsio T4 系列适配器的设备专用复位方法
 *
 * @details 仅处理设备 ID 高半字节为 0x4 的 T4 设备：复位期间保持
 *          总线主控使能并临时开启 MSI-X，避免芯片楔死或队头阻塞，
 *          执行 FLR 后恢复原配置。
 *
 * @param[in] dev 待复位的 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持该复位方法
 *
 * @return 成功返回 0，非 T4 设备返回 -ENOTTY
 */
static int reset_chelsio_generic_dev(struct pci_dev *dev, int probe)
{
    uint16_t old_command;
    uint16_t msix_flags;

    /*
     * If this isn't a Chelsio T4-based device, return -ENOTTY indicating
     * that we have no device-specific reset method.
     */
    if ((dev->device & 0xf000) != 0x4000) {
        return -ENOTTY;
    }

    /*
     * If this is the "probe" phase, return 0 indicating that we can
     * reset this device.
     */
    if (probe) {
        return 0;
    }

    /*
     * T4 can wedge if there are DMAs in flight within the chip and Bus
     * Master has been disabled.  We need to have it on till the Function
     * Level Reset completes.  (BUS_MASTER is disabled in
     * pci_reset_function()).
     */
    pci_read_config_word(dev, PCI_COMMAND, &old_command);
    pci_write_config_word(dev, PCI_COMMAND, old_command | PCI_COMMAND_MASTER);

    /*
     * Perform the actual device function reset, saving and restoring
     * configuration information around the reset.
     */
    pci_save_state(dev);

    /*
     * T4 also suffers a Head-Of-Line blocking problem if MSI-X interrupts
     * are disabled when an MSI-X interrupt message needs to be delivered.
     * So we briefly re-enable MSI-X interrupts for the duration of the
     * FLR.  The pci_restore_state() below will restore the original
     * MSI-X state.
     */
    pci_read_config_word(dev, dev->msix_cap + PCI_MSIX_FLAGS, &msix_flags);

    if ((msix_flags & PCI_MSIX_FLAGS_ENABLE) == 0) {
        pci_write_config_word(dev, dev->msix_cap + PCI_MSIX_FLAGS, msix_flags | PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL);
    }

    /*
     * Start of pcie_flr() code sequence.  This reset code is a copy of
     * the guts of pcie_flr() because that's not an exported function.
     */

    if (!pci_wait_for_pending_transaction(dev)) {
        dev_err(&dev->dev, "transaction is not cleared; proceeding with reset anyway\n");
    }

    pcie_capability_set_word(dev, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_BCR_FLR);
    msleep(100);

    /*
     * End of pcie_flr() code sequence.
     */

    /*
     * Restore the configuration information (BAR values, etc.) including
     * the original PCI Configuration Space Command word, and return
     * success.
     */
    pci_restore_state(dev);
    pci_write_config_word(dev, PCI_COMMAND, old_command);
    return 0;
}

#define PCI_DEVICE_ID_INTEL_82599_SFP_VF 0x10ed
#define PCI_DEVICE_ID_INTEL_IVB_M_VGA    0x0156
#define PCI_DEVICE_ID_INTEL_IVB_M2_VGA   0x0166

static const struct pci_dev_reset_methods pci_dev_reset_methods[] = {
    {PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82599_SFP_VF, reset_intel_82599_sfp_virtual_func},
    {PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_IVB_M_VGA, reset_ivb_igd},
    {PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_IVB_M2_VGA, reset_ivb_igd},
    {PCI_VENDOR_ID_INTEL, PCI_ANY_ID, reset_intel_generic_dev},
    {PCI_VENDOR_ID_CHELSIO, PCI_ANY_ID, reset_chelsio_generic_dev},
    {0}
};

/**
 * @brief 按厂商/设备 ID 查找并执行设备专用复位方法
 *
 * @details 复位方法放在此处而非驱动中，是因为宿主机把设备分配给
 *          客户机时可能需要复位设备，而宿主机通常没有对应驱动。
 *          函数遍历 pci_dev_reset_methods 表，命中首个匹配项后调用
 *          其复位钩子。
 *
 * @param[in] dev 待复位的 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持复位
 *
 * @return 复位方法的返回值，无匹配方法返回 -ENOTTY
 */
int pci_dev_specific_reset(struct pci_dev *dev, int probe)
{
    const struct pci_dev_reset_methods *i;

    for (i = pci_dev_reset_methods; i->reset; i++) {
        if ((i->vendor == dev->vendor || i->vendor == (uint16_t)PCI_ANY_ID) && (i->device == dev->device || i->device == (uint16_t)PCI_ANY_ID)) {
            return i->reset(dev, probe);
        }
    }

    return -ENOTTY;
}

/**
 * @brief 将非功能 0 设备的 DMA 别名指向同一槽位的功能 0
 *
 * @details 部分设备以功能 0 作为 DMA 请求者 ID；当当前功能不为 0 时
 *          设置 dma_alias_devfn 并置位 PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_dma_func0_alias(struct pci_dev *dev)
{
    if (PCI_FUNC(dev->devfn) != 0) {
        dev->dma_alias_devfn = PCI_DEVFN(PCI_SLOT(dev->devfn), 0);
        dev->dev_flags |= PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN;
    }
}

/*
 * https://bugzilla.redhat.com/show_bug.cgi?id=605888
 *
 * Some Ricoh devices use function 0 as the PCIe requester ID for DMA.
 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_RICOH, 0xe832, quirk_dma_func0_alias);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_RICOH, 0xe476, quirk_dma_func0_alias);

/**
 * @brief 将非功能 1 设备的 DMA 别名指向同一槽位的功能 1
 *
 * @details 部分 Marvell 等设备以功能 1 作为 DMA 请求者 ID（即使该功能
 *          可能不存在）；当前功能不为 1 时设置 dma_alias_devfn
 *          并置位 PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN。
 *
 * @param[in,out] dev 待修正的 PCI 设备
 */

static void quirk_dma_func1_alias(struct pci_dev *dev)
{
    if (PCI_FUNC(dev->devfn) != 1) {
        dev->dma_alias_devfn = PCI_DEVFN(PCI_SLOT(dev->devfn), 1);
        dev->dev_flags |= PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN;
    }
}

/*
 * Marvell 88SE9123 uses function 1 as the requester ID for DMA.  In some
 * SKUs function 1 is present and is a legacy IDE controller, in other
 * SKUs this function is not present, making this a ghost requester.
 * https://bugzilla.kernel.org/show_bug.cgi?id=42679
 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x9123, quirk_dma_func1_alias);
/* https://bugzilla.kernel.org/show_bug.cgi?id=42679#c14 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x9130, quirk_dma_func1_alias);
/* https://bugzilla.kernel.org/show_bug.cgi?id=42679#c47 + c57 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x9172, quirk_dma_func1_alias);
/* https://bugzilla.kernel.org/show_bug.cgi?id=42679#c59 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x917a, quirk_dma_func1_alias);
/* https://bugzilla.kernel.org/show_bug.cgi?id=42679#c46 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x91a0, quirk_dma_func1_alias);
/* https://bugzilla.kernel.org/show_bug.cgi?id=42679#c49 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_MARVELL_EXT, 0x9230, quirk_dma_func1_alias);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_TTI, 0x0642, quirk_dma_func1_alias);
/* https://bugs.gentoo.org/show_bug.cgi?id=497630 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_JMICRON, PCI_DEVICE_ID_JMICRON_JMB388_ESD, quirk_dma_func1_alias);

/**
 * @brief 为未暴露 PCIe 能力的 PCIe-to-PCI 桥启用 DMA 别名
 *
 * @details 若设备位于非根总线、是 PCI 桥头、自身无 PCIe 能力，
 *          而其上游设备是 PCIe 设备且不是 PCIe-to-PCI 桥，
 *          则说明该设备实际上是 PCIe-to-PCI 桥，置位
 *          PCI_DEVICE_FLAG_PCIE_BRIDGE_ALIAS。
 *
 * @param[in,out] pdev 待修正的 PCI 设备
 */
static void quirk_use_pcie_bridge_dma_alias(struct pci_dev *pdev)
{
    if (!pci_is_root_bus(pdev->bus) && pdev->hdr_type == PCI_HEADER_TYPE_BRIDGE && !pci_is_pcie(pdev) && pci_is_pcie(pdev->bus->self) &&
        pci_pcie_type(pdev->bus->self) != PCI_EXP_TYPE_PCI_BRIDGE) {
        pdev->dev_flags |= PCI_DEVICE_FLAG_PCIE_BRIDGE_ALIAS;
    }
}

/* ASM1083/1085, https://bugzilla.kernel.org/show_bug.cgi?id=44881#c46 */
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_ASMEDIA, 0x1080, quirk_use_pcie_bridge_dma_alias);
/* Tundra 8113, https://bugzilla.kernel.org/show_bug.cgi?id=44881#c43 */
DECLARE_PCI_FIXUP_HEADER(0x10e3, 0x8113, quirk_use_pcie_bridge_dma_alias);
/* ITE 8892, https://bugzilla.kernel.org/show_bug.cgi?id=73551 */
DECLARE_PCI_FIXUP_HEADER(0x1283, 0x8892, quirk_use_pcie_bridge_dma_alias);
/* Intel 82801, https://bugzilla.kernel.org/show_bug.cgi?id=44881#c49 */
DECLARE_PCI_FIXUP_HEADER(0x8086, 0x244e, quirk_use_pcie_bridge_dma_alias);

/**
 * @brief 判断 AMD 南桥多功能设备是否满足 ACS 语义
 *
 * @details AMD 表示所列南桥设备在系统带 AMD IOMMU 时不支持点对点传输。
 *          仅对根总线上的多功能设备生效，且需存在描述 AMD IOMMU 的
 *          IVRS 表；过滤掉不适用于多功能设备的标志后，若仅剩 RR/CR
 *          则认为 ACS 等效可用。
 *
 * @param[in] dev 待检查的 PCI 设备
 * @param[in] acs_flags 设备上报的 ACS 能力标志
 *
 * @return 1 表示 ACS 等效可用，0 表示不可用，-ENODEV 表示不适用
 */
static int pci_quirk_amd_sb_acs(struct pci_dev *dev, uint16_t acs_flags)
{
#ifdef CONFIG_ACPI
    struct acpi_table_header *header = NULL;
    acpi_status               status;

    /* Targeting multifunction devices on the SB (appears on root bus) */
    if (!dev->multifunction || !pci_is_root_bus(dev->bus)) {
        return -ENODEV;
    }

    /* The IVRS table describes the AMD IOMMU */
    status = acpi_get_table("IVRS", 0, &header);

    if (ACPI_FAILURE(status)) {
        return -ENODEV;
    }

    /* Filter out flags not applicable to multifunction */
    acs_flags &= (PCI_ACS_RR | PCI_ACS_CR | PCI_ACS_EC | PCI_ACS_DT);

    return acs_flags & ~(PCI_ACS_RR | PCI_ACS_CR) ? 0 : 1;
#else
    return -ENODEV;
#endif
}

/*
 * Many Intel PCH root ports do provide ACS-like features to disable peer
 * transactions and validate bus numbers in requests, but do not provide an
 * actual PCIe ACS capability.  This is the list of device IDs known to fall
 * into that category as provided by Intel in Red Hat bugzilla 1037684.
 */
static const uint16_t pci_quirk_intel_pch_acs_ids[] = {
    /* Ibexpeak PCH */
    0x3b42,
    0x3b43,
    0x3b44,
    0x3b45,
    0x3b46,
    0x3b47,
    0x3b48,
    0x3b49,
    0x3b4a,
    0x3b4b,
    0x3b4c,
    0x3b4d,
    0x3b4e,
    0x3b4f,
    0x3b50,
    0x3b51,
    /* Cougarpoint PCH */
    0x1c10,
    0x1c11,
    0x1c12,
    0x1c13,
    0x1c14,
    0x1c15,
    0x1c16,
    0x1c17,
    0x1c18,
    0x1c19,
    0x1c1a,
    0x1c1b,
    0x1c1c,
    0x1c1d,
    0x1c1e,
    0x1c1f,
    /* Pantherpoint PCH */
    0x1e10,
    0x1e11,
    0x1e12,
    0x1e13,
    0x1e14,
    0x1e15,
    0x1e16,
    0x1e17,
    0x1e18,
    0x1e19,
    0x1e1a,
    0x1e1b,
    0x1e1c,
    0x1e1d,
    0x1e1e,
    0x1e1f,
    /* Lynxpoint-H PCH */
    0x8c10,
    0x8c11,
    0x8c12,
    0x8c13,
    0x8c14,
    0x8c15,
    0x8c16,
    0x8c17,
    0x8c18,
    0x8c19,
    0x8c1a,
    0x8c1b,
    0x8c1c,
    0x8c1d,
    0x8c1e,
    0x8c1f,
    /* Lynxpoint-LP PCH */
    0x9c10,
    0x9c11,
    0x9c12,
    0x9c13,
    0x9c14,
    0x9c15,
    0x9c16,
    0x9c17,
    0x9c18,
    0x9c19,
    0x9c1a,
    0x9c1b,
    /* Wildcat PCH */
    0x9c90,
    0x9c91,
    0x9c92,
    0x9c93,
    0x9c94,
    0x9c95,
    0x9c96,
    0x9c97,
    0x9c98,
    0x9c99,
    0x9c9a,
    0x9c9b,
    /* Patsburg (X79) PCH */
    0x1d10,
    0x1d12,
    0x1d14,
    0x1d16,
    0x1d18,
    0x1d1a,
    0x1d1c,
    0x1d1e,
};

/**
 * @brief 判断设备是否为已知缺少 ACS 能力的 Intel PCH 根端口
 *
 * @details 要求设备具备 PCIe 能力且类型为根端口，
 *          并在 pci_quirk_intel_pch_acs_ids 表中查找其设备 ID。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 匹配返回 true，否则返回 false
 */

static bool pci_quirk_intel_pch_acs_match(struct pci_dev *dev)
{
    int i;

    /* Filter out a few obvious non-matches first */
    if (!pci_is_pcie(dev) || pci_pcie_type(dev) != PCI_EXP_TYPE_ROOT_PORT) {
        return false;
    }

    for (i = 0; i < ARRAY_SIZE(pci_quirk_intel_pch_acs_ids); i++) {
        if (pci_quirk_intel_pch_acs_ids[i] == dev->device) {
            return true;
        }
    }

    return false;
}

#define INTEL_PCH_ACS_FLAGS (PCI_ACS_RR | PCI_ACS_CR | PCI_ACS_UF | PCI_ACS_SV)

/**
 * @brief 判定 Intel PCH 根端口的 ACS 等效支持情况
 *
 * @details 仅对匹配的 PCH 根端口生效；若已通过
 *          PCI_DEVICE_FLAGS_ACS_ENABLED_QUIRK 启用等效 ACS，
 *          则允许 INTEL_PCH_ACS_FLAGS 范围内的标志。
 *
 * @param[in] dev 待检查的 PCI 设备
 * @param[in] acs_flags 设备上报的 ACS 能力标志
 *
 * @return 1 表示 ACS 等效可用，0 表示不可用，-ENOTTY 表示不适用
 */

static int pci_quirk_intel_pch_acs(struct pci_dev *dev, uint16_t acs_flags)
{
    uint16_t flags = dev->dev_flags & PCI_DEVICE_FLAGS_ACS_ENABLED_QUIRK ? INTEL_PCH_ACS_FLAGS : 0;

    if (!pci_quirk_intel_pch_acs_match(dev)) {
        return -ENOTTY;
    }

    return acs_flags & ~flags ? 0 : 1;
}

/**
 * @brief 判定多功能端点是否可视为满足 ACS 语义
 *
 * @details 厂商已确认这些设备不会在功能之间进行点对点传输，
 *          故将 SV/TB/RR/CR/UF/DT 标志全部屏蔽，剩余标志为零即视为可用。
 *
 * @param[in] dev 待检查的 PCI 设备
 * @param[in] acs_flags 设备上报的 ACS 能力标志
 *
 * @return 1 表示 ACS 等效可用，0 表示不可用
 */

static int pci_quirk_mf_endpoint_acs(struct pci_dev *dev, uint16_t acs_flags)
{
    /*
     * SV, TB, and UF are not relevant to multifunction endpoints.
     *
     * Multifunction devices are only required to implement RR, CR, and DT
     * in their ACS capability if they support peer-to-peer transactions.
     * Devices matching this quirk have been verified by the vendor to not
     * perform peer-to-peer with other functions, allowing us to mask out
     * these bits as if they were unimplemented in the ACS capability.
     */
    acs_flags &= ~(PCI_ACS_SV | PCI_ACS_TB | PCI_ACS_RR | PCI_ACS_CR | PCI_ACS_UF | PCI_ACS_DT);

    return acs_flags ? 0 : 1;
}

static const struct pci_dev_acs_enabled {
    uint16_t vendor;
    uint16_t device;
    int (*acs_enabled)(struct pci_dev *dev, uint16_t acs_flags);
} pci_dev_acs_enabled[] = {
    {PCI_VENDOR_ID_ATI, 0x4385, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_ATI, 0x439c, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_ATI, 0x4383, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_ATI, 0x439d, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_ATI, 0x4384, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_ATI, 0x4399, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_AMD, 0x780f, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_AMD, 0x7809, pci_quirk_amd_sb_acs},
    {PCI_VENDOR_ID_SOLARFLARE, 0x0903, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_SOLARFLARE, 0x0923, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10C6, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10DB, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10DD, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10E1, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10F1, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10F7, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10F8, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10F9, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10FA, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10FB, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x10FC, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x1507, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x1514, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x151C, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x1529, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x152A, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x154D, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x154F, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x1551, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, 0x1558, pci_quirk_mf_endpoint_acs},
    {PCI_VENDOR_ID_INTEL, PCI_ANY_ID, pci_quirk_intel_pch_acs},
    {0}
};

/**
 * @brief 查询设备是否通过专用逻辑提供 ACS 等效支持
 *
 * @details 遍历 pci_dev_acs_enabled 表，命中首个返回非负值的匹配项
 *          即采用其结果，允许未暴露标准 PCIe ACS 能力的设备声明支持。
 *
 * @param[in] dev 待检查的 PCI 设备
 * @param[in] acs_flags 设备上报的 ACS 能力标志
 *
 * @return 1 表示 ACS 等效可用，0 表示不可用，-ENOTTY 表示无匹配项
 */

int pci_dev_specific_acs_enabled(struct pci_dev *dev, uint16_t acs_flags)
{
    const struct pci_dev_acs_enabled *i;
    int                               ret;

    /*
     * Allow devices that do not expose standard PCIe ACS capabilities
     * or control to indicate their support here.  Multi-function express
     * devices which do not allow internal peer-to-peer between functions,
     * but do not implement PCIe ACS may wish to return true here.
     */
    for (i = pci_dev_acs_enabled; i->acs_enabled; i++) {
        if ((i->vendor == dev->vendor || i->vendor == (uint16_t)PCI_ANY_ID) && (i->device == dev->device || i->device == (uint16_t)PCI_ANY_ID)) {
            ret = i->acs_enabled(dev, acs_flags);

            if (ret >= 0) {
                return ret;
            }
        }
    }

    return -ENOTTY;
}

/* Config space offset of Root Complex Base Address register */
#define INTEL_LPC_RCBA_REG    0xf0
/* 31:14 RCBA address */
#define INTEL_LPC_RCBA_MASK   0xffffc000
/* RCBA Enable */
#define INTEL_LPC_RCBA_ENABLE (1 << 0)

/* Backbone Scratch Pad Register */
#define INTEL_BSPR_REG        0x1104
/* Backbone Peer Non-Posted Disable */
#define INTEL_BSPR_REG_BPNPD  (1 << 8)
/* Backbone Peer Posted Disable */
#define INTEL_BSPR_REG_BPPD   (1 << 9)

/* Upstream Peer Decode Configuration Register */
#define INTEL_UPDCR_REG       0x1114
/* 5:0 Peer Decode Enable bits */
#define INTEL_UPDCR_REG_MASK  0x3f

/**
 * @brief 通过 LPC 的 RCBA 寄存器启用 Intel PCH 的 ACS 等效功能
 *
 * @details 读取 D31:F0 的 RCBA 寄存器并检查使能位，映射 RCBA 空间后
 *          检查 BSPR 是否已禁止对等传输；否则清除 UPDCR 的对等译码
 *          使能位，达到 RR/CR/UF 的 ACS 等效效果。
 *
 * @param[in] dev 待处理的 PCH 根端口
 *
 * @return 成功返回 0，RCBA 未使能返回 -EINVAL，映射失败返回 -ENOMEM
 */

static int pci_quirk_enable_intel_lpc_acs(struct pci_dev *dev)
{
    uint32_t      rcba, bspr, updcr;
    void __iomem *rcba_mem;

    /*
     * Read the RCBA register from the LPC (D31:F0).  PCH root ports
     * are D28:F* and therefore get probed before LPC, thus we can't
     * use pci_get_slot/pci_read_config_dword here.
     */
    pci_bus_read_config_dword(dev->bus, PCI_DEVFN(31, 0), INTEL_LPC_RCBA_REG, &rcba);

    if (!(rcba & INTEL_LPC_RCBA_ENABLE)) {
        return -EINVAL;
    }

    rcba_mem = ioremap_nocache(rcba & INTEL_LPC_RCBA_MASK, PAGE_ALIGN(INTEL_UPDCR_REG));

    if (!rcba_mem) {
        return -ENOMEM;
    }

    /*
     * The BSPR can disallow peer cycles, but it's set by soft strap and
     * therefore read-only.  If both posted and non-posted peer cycles are
     * disallowed, we're ok.  If either are allowed, then we need to use
     * the UPDCR to disable peer decodes for each port.  This provides the
     * PCIe ACS equivalent of PCI_ACS_RR | PCI_ACS_CR | PCI_ACS_UF
     */
    bspr = readl(rcba_mem + INTEL_BSPR_REG);
    bspr &= INTEL_BSPR_REG_BPNPD | INTEL_BSPR_REG_BPPD;

    if (bspr != (INTEL_BSPR_REG_BPNPD | INTEL_BSPR_REG_BPPD)) {
        updcr = readl(rcba_mem + INTEL_UPDCR_REG);

        if (updcr & INTEL_UPDCR_REG_MASK) {
            dev_info(&dev->dev, "Disabling UPDCR peer decodes\n");
            updcr &= ~INTEL_UPDCR_REG_MASK;
            writel(updcr, rcba_mem + INTEL_UPDCR_REG);
        }
    }

    iounmap(rcba_mem);
    return 0;
}

/* Miscellaneous Port Configuration register */
#define INTEL_MPC_REG        0xd8
/* MPC: Invalid Receive Bus Number Check Enable */
#define INTEL_MPC_REG_IRBNCE (1 << 26)

/**
 * @brief 通过 MPC 寄存器为 Intel 根端口启用源验证
 *
 * @details 若 MPC 寄存器 0xd8 的 IRBNCE 位未置位，则置位，
 *          使根端口校验请求者 ID 落在其总线号范围内（等效 PCI_ACS_SV）。
 *
 * @param[in,out] dev 待处理的 PCH 根端口
 *
 * @note 读取 MPC 使用 32 位配置接口而写回使用 16 位接口，
 *       高 16 位会被截断，IRBNCE（bit26）实际无法写入。
 *       属代码现状，本批仅登记不改。
 */

static void pci_quirk_enable_intel_rp_mpc_acs(struct pci_dev *dev)
{
    uint32_t mpc;

    /*
     * When enabled, the IRBNCE bit of the MPC register enables the
     * equivalent of PCI ACS Source Validation (PCI_ACS_SV), which
     * ensures that requester IDs fall within the bus number range
     * of the bridge.  Enable if not already.
     */
    pci_read_config_dword(dev, INTEL_MPC_REG, &mpc);

    if (!(mpc & INTEL_MPC_REG_IRBNCE)) {
        dev_info(&dev->dev, "Enabling MPC IRBNCE\n");
        mpc |= INTEL_MPC_REG_IRBNCE;
        pci_write_config_word(dev, INTEL_MPC_REG, mpc);
    }
}

/**
 * @brief 为 Intel PCH 根端口启用 ACS 等效功能
 *
 * @details 仅对匹配的 PCH 根端口生效；先通过 LPC 的 RCBA 配置启用
 *          ACS 等效，再启用 MPC 源验证，最后置位
 *          PCI_DEVICE_FLAGS_ACS_ENABLED_QUIRK 标记已处理。
 *
 * @param[in,out] dev 待处理的 PCI 设备
 *
 * @return 匹配并处理返回 0，不匹配返回 -ENOTTY
 */

static int pci_quirk_enable_intel_pch_acs(struct pci_dev *dev)
{
    if (!pci_quirk_intel_pch_acs_match(dev)) {
        return -ENOTTY;
    }

    if (pci_quirk_enable_intel_lpc_acs(dev)) {
        dev_warn(&dev->dev, "Failed to enable Intel PCH ACS quirk\n");
        return 0;
    }

    pci_quirk_enable_intel_rp_mpc_acs(dev);

    dev->dev_flags |= PCI_DEVICE_FLAGS_ACS_ENABLED_QUIRK;

    dev_info(&dev->dev, "Intel PCH root port ACS workaround enabled\n");

    return 0;
}

static const struct pci_dev_enable_acs {
    uint16_t vendor;
    uint16_t device;
    int (*enable_acs)(struct pci_dev *dev);
} pci_dev_enable_acs[] = {
    {PCI_VENDOR_ID_INTEL, PCI_ANY_ID, pci_quirk_enable_intel_pch_acs},
    {0}
};

/**
 * @brief 按厂商/设备 ID 执行设备专用的 ACS 启用逻辑
 *
 * @details 遍历 pci_dev_enable_acs 表，命中首个返回非负值的匹配项
 *          即完成处理。
 *
 * @param[in,out] dev 待处理的 PCI 设备
 */

void pci_dev_specific_enable_acs(struct pci_dev *dev)
{
    const struct pci_dev_enable_acs *i;
    int                              ret;

    for (i = pci_dev_enable_acs; i->enable_acs; i++) {
        if ((i->vendor == dev->vendor || i->vendor == (uint16_t)PCI_ANY_ID) && (i->device == dev->device || i->device == (uint16_t)PCI_ANY_ID)) {
            ret = i->enable_acs(dev);

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret >= 0) {
                return;
            }
        }
    }
}
