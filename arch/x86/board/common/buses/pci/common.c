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
 * @file common.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  Low-Level PCI Support for PC
 *
 *  (c) 1999--2000 Martin Mares <mj@ucw.cz>
 */

#include <linux/dmi.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/pci-acpi.h>
#include <linux/pci.h>
#include <linux/sched.h>
#include <linux/slab.h>

#include <asm-generic/pci-bridge.h>
#include <asm/acpi.h>
#include <asm/io.h>
#include <asm/pci_x86.h>
#include <asm/segment.h>
#include <asm/setup.h>
#include <asm/smp.h>

uint32_t pci_probe = PCI_PROBE_BIOS | PCI_PROBE_CONF1 | PCI_PROBE_CONF2 | PCI_PROBE_MMCONF;

uint32_t   pci_early_dump_regs;
static int pci_bf_sort;
static int smbios_type_b1_flag;
int        pci_routeirq;
int        noioapicquirk;
#ifdef CONFIG_X86_REROUTE_FOR_BROKEN_BOOT_IRQS
int noioapicreroute = 0;
#else
int noioapicreroute = 1;
#endif
int                                     pcibios_last_bus = -1;
uint64_t                                pirq_table_addr;
const struct pci_raw_ops *__read_mostly raw_pci_ops;
const struct pci_raw_ops *__read_mostly raw_pci_ext_ops;

/**
 * @brief 读取 PCI 设备配置空间（通用入口）
 *
 * 域 0 且寄存器偏移小于 256 时使用传统配置访问操作（raw_pci_ops），
 * 否则使用扩展配置访问操作（raw_pci_ext_ops）。
 *
 * @param domain PCI 域编号
 * @param bus PCI 总线编号
 * @param devfn 设备/功能号组合
 * @param reg 配置空间寄存器偏移
 * @param len 读取字节数（1/2/4）
 * @param val 输出参数，存放读取到的配置值
 * @return 成功返回底层访问操作的状态码（通常为 0），未注册相应操作时返回 -EINVAL
 */
int raw_pci_read(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *val)
{
    if (domain == 0 && reg < 256 && raw_pci_ops) {
        return raw_pci_ops->read(domain, bus, devfn, reg, len, val);
    }

    if (raw_pci_ext_ops) {
        return raw_pci_ext_ops->read(domain, bus, devfn, reg, len, val);
    }

    return -EINVAL;
}

/**
 * @brief 写入 PCI 设备配置空间（通用入口）
 *
 * 域 0 且寄存器偏移小于 256 时使用传统配置访问操作（raw_pci_ops），
 * 否则使用扩展配置访问操作（raw_pci_ext_ops）。
 *
 * @param domain PCI 域编号
 * @param bus PCI 总线编号
 * @param devfn 设备/功能号组合
 * @param reg 配置空间寄存器偏移
 * @param len 写入字节数（1/2/4）
 * @param val 待写入的配置值
 * @return 成功返回底层访问操作的状态码（通常为 0），未注册相应操作时返回 -EINVAL
 */
int raw_pci_write(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t val)
{
    if (domain == 0 && reg < 256 && raw_pci_ops) {
        return raw_pci_ops->write(domain, bus, devfn, reg, len, val);
    }

    if (raw_pci_ext_ops) {
        return raw_pci_ext_ops->write(domain, bus, devfn, reg, len, val);
    }

    return -EINVAL;
}

/**
 * @brief 根总线配置空间读回调（供 pci_root_ops 使用）
 *
 * 从总线对象取出域编号与总线编号后转发给 raw_pci_read。
 *
 * @param bus PCI 总线对象
 * @param devfn 设备/功能号组合
 * @param where 配置空间寄存器偏移
 * @param size 读取字节数（1/2/4）
 * @param value 输出参数，存放读取到的配置值
 * @return 返回 raw_pci_read 的执行状态码，成功为 0，失败为负错误码
 */
static int pci_read(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t *value)
{
    return raw_pci_read(pci_domain_nr(bus), bus->number, devfn, where, size, value);
}

/**
 * @brief 根总线配置空间写回调（供 pci_root_ops 使用）
 *
 * 从总线对象取出域编号与总线编号后转发给 raw_pci_write。
 *
 * @param bus PCI 总线对象
 * @param devfn 设备/功能号组合
 * @param where 配置空间寄存器偏移
 * @param size 写入字节数（1/2/4）
 * @param value 待写入的配置值
 * @return 返回 raw_pci_write 的执行状态码，成功为 0，失败为负错误码
 */
static int pci_write(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t value)
{
    return raw_pci_write(pci_domain_nr(bus), bus->number, devfn, where, size, value);
}

struct pci_ops pci_root_ops = {
    .read  = pci_read,
    .write = pci_write,
};

/*
 * This interrupt-safe spinlock protects all accesses to PCI
 * configuration space.
 */
DEFINE_RAW_SPINLOCK(pci_config_lock);

/**
 * @brief DMI 匹配回调：标记本机可跳过 PCI IO 资源的 ISA 对齐
 *
 * 置位 PCI_CAN_SKIP_ISA_ALIGN 探测标志并打印检测结果。
 *
 * @param d 匹配到的 DMI 系统标识项
 * @return 固定返回 0（表示继续遍历 DMI 表）
 */
static int __init can_skip_ioresource_align(const struct dmi_system_id *d)
{
    pci_probe |= PCI_CAN_SKIP_ISA_ALIGN;
    printk(KERN_INFO "PCI: %s detected, can skip ISA alignment\n", d->ident);
    return 0;
}

static const struct dmi_system_id can_skip_pciprobe_dmi_table[] __initconst = {
    /*
     * Systems where PCI IO resource ISA alignment can be skipped
     * when the ISA enable bit in the bridge control is not set
     */
    {
     .callback = can_skip_ioresource_align,
     .ident    = "IBM System x3800",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "IBM"),
                DMI_MATCH(DMI_PRODUCT_NAME, "x3800"),
            }, },
    {
     .callback = can_skip_ioresource_align,
     .ident    = "IBM System x3850",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "IBM"),
                DMI_MATCH(DMI_PRODUCT_NAME, "x3850"),
            }, },
    {
     .callback = can_skip_ioresource_align,
     .ident    = "IBM System x3950",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "IBM"),
                DMI_MATCH(DMI_PRODUCT_NAME, "x3950"),
            }, },
    {}
};

/**
 * @brief 按 DMI 表判断本机能否跳过 PCI IO 资源的 ISA 对齐
 *
 * @details 遍历 can_skip_pciprobe_dmi_table（IBM System x3800/x3850/x3950 等），
 *          命中时由回调置 PCI_CAN_SKIP_ISA_ALIGN 探测标志，后续资源分配不再
 *          为满足 ISA 桥而额外对齐 IO 窗口。
 */
void __init dmi_check_skip_isa_align(void)
{
    dmi_check_system(can_skip_pciprobe_dmi_table);
}

/**
 * @brief 修正 PCI 设备的资源信息
 *
 * 若 BIOS 未分配 BAR（PCI_NOASSIGN_BARS），清零未分配的资源项，
 * 避免内核后续在 pci_assign_unassigned_resources 中重复分配；
 * 若设置了 PCI_NOASSIGN_ROMS，则清零无父资源且起始地址为 0 的 ROM 资源。
 *
 * @param dev 待修正资源的 PCI 设备
 */
static void pcibios_fixup_device_resources(struct pci_dev *dev)
{
    struct resource *rom_r = &dev->resource[PCI_ROM_RESOURCE];
    struct resource *bar_r;
    int              bar;

    if (pci_probe & PCI_NOASSIGN_BARS) {
        /*
         * If the BIOS did not assign the BAR, zero out the
         * resource so the kernel doesn't attmept to assign
         * it later on in pci_assign_unassigned_resources
         */
        for (bar = 0; bar <= PCI_STD_RESOURCE_END; bar++) {
            bar_r = &dev->resource[bar];

            if (bar_r->start == 0 && bar_r->end != 0) {
                bar_r->flags = 0;
                bar_r->end   = 0;
            }
        }
    }

    if (pci_probe & PCI_NOASSIGN_ROMS) {
        if (rom_r->parent) {
            return;
        }

        if (rom_r->start) {
            /* we deal with BIOS assigned ROM later */
            return;
        }

        rom_r->start = rom_r->end = rom_r->flags = 0;
    }
}

/*
 *  Called after each bus is probed, but before its children
 *  are examined.
 */

/**
 * @brief 总线探测完成后的平台修正钩子
 *
 * 在每条 PCI 总线探测完成、其子总线被检查之前调用：
 * 读取桥设备的总线号基址，并逐个修正总线上设备的资源信息。
 *
 * @param b 已完成探测的 PCI 总线
 */
void pcibios_fixup_bus(struct pci_bus *b)
{
    struct pci_dev *dev;

    pci_read_bridge_bases(b);
    list_for_each_entry(dev, &b->devices, bus_list) pcibios_fixup_device_resources(dev);
}

/**
 * @brief PCI 总线加入系统时的平台钩子
 *
 * 原 ACPI 总线路径注册调用（acpi_pci_add_bus）已被 #if 0 禁用，函数体为空。
 *
 * @param bus 新加入的 PCI 总线
 */
void pcibios_add_bus(struct pci_bus *bus)
{
#if 0
    acpi_pci_add_bus(bus);
#endif
}

/**
 * @brief PCI 总线从系统移除时的平台钩子
 *
 * 原 ACPI 总线路径注销调用（acpi_pci_remove_bus）已被 #if 0 禁用，函数体为空。
 *
 * @param bus 即将移除的 PCI 总线
 */
void pcibios_remove_bus(struct pci_bus *bus)
{
#if 0
    acpi_pci_remove_bus(bus);
#endif
}

/*
 * Only use DMI information to set this if nothing was passed
 * on the kernel command line (which was parsed earlier).
 */

/**
 * @brief DMI 匹配回调：启用 PCI 设备广度优先排序（pci=bfsort）
 *
 * 仅当内核命令行未指定排序方式（pci_bf_sort 仍为默认值）时，
 * 才根据 DMI 信息启用 bfsort。
 *
 * @param d 匹配到的 DMI 系统标识项
 * @return 固定返回 0（表示继续遍历 DMI 表）
 */
static int __init set_bf_sort(const struct dmi_system_id *d)
{
    if (pci_bf_sort == pci_bf_sort_default) {
        pci_bf_sort = pci_dmi_bf;
        printk(KERN_INFO "PCI: %s detected, enabling pci=bfsort.\n", d->ident);
    }

    return 0;
}

/**
 * @brief dmi_walk 回调：解析 DMI 0xB1 类型记录中的排序标志
 *
 * 仅处理类型为 0xB1 的记录：读取记录内偏移 4 处 32 位字的 bit[10:9]，
 * 1 表示应设置 pci=bfsort，2 表示不应设置，分别记入全局标志
 * smbios_type_b1_flag；其它取值不改变标志。
 *
 * @param dm 遍历到的 DMI 记录头
 * @param private_data 回调私有数据（本函数未使用）
 */
static void __init read_dmi_type_b1(const struct dmi_header *dm, void *private_data)
{
    uint8_t *d = (uint8_t *)dm + 4;

    if (dm->type != 0xB1) {
        return;
    }

    switch (((*(uint32_t *)d) >> 9) & 0x03) {
        case 0x00:
            printk(KERN_INFO "dmi type 0xB1 record - unknown flag\n");
            break;

        case 0x01: /* set pci=bfsort */
            smbios_type_b1_flag = 1;
            break;

        case 0x02: /* do not set pci=bfsort */
            smbios_type_b1_flag = 2;
            break;

        default:
            break;
    }
}

/**
 * @brief DMI 匹配回调：通过 SMBIOS 0xB1 记录判断是否启用 bfsort
 *
 * 遍历全部 DMI 记录读取 0xB1 标志，若标志为 1 则调用 set_bf_sort。
 *
 * @param d 匹配到的 DMI 系统标识项
 * @return 命中 0xB1 启用标志并处理后返回 0，否则返回 -1
 */
static int __init find_sort_method(const struct dmi_system_id *d)
{
    dmi_walk(read_dmi_type_b1, NULL);

    if (smbios_type_b1_flag == 1) {
        set_bf_sort(d);
        return 0;
    }

    return -1;
}

/*
 * Enable renumbering of PCI bus# ranges to reach all PCI busses (Cardbus)
 */
#ifdef __i386__

/**
 * @brief DMI 回调：启用 PCI 总线号重排（仅 i386）
 *
 * @details 置位 PCI_ASSIGN_ALL_BUSSES 并打印命中机型。之后枚举时会对根总线
 *          重新编号，使 BIOS 未正确分配编号的 Cardbus 后方总线也能被发现。
 *
 * @param[in] d 匹配到的 DMI 系统标识项，仅用于打印机型名
 *
 * @return 恒返回 0，表示继续遍历 DMI 表
 */
static int __init assign_all_busses(const struct dmi_system_id *d)
{
    pci_probe |= PCI_ASSIGN_ALL_BUSSES;
    printk(
        KERN_INFO "%s detected: enabling PCI bus# renumbering"
                  " (pci=assign-busses)\n",
        d->ident);
    return 0;
}
#endif

/**
 * @brief DMI 匹配回调：启用 pci=pcie_scan_all（扫描全部 PCIe 设备）
 *
 * @param d 匹配到的 DMI 系统标识项
 * @return 固定返回 0（表示继续遍历 DMI 表）
 */
static int __init set_scan_all(const struct dmi_system_id *d)
{
    printk(KERN_INFO "PCI: %s detected, enabling pci=pcie_scan_all\n", d->ident);
    pci_add_flags(PCI_SCAN_ALL_PCIE_DEVS);
    return 0;
}

static const struct dmi_system_id pciprobe_dmi_table[] __initconst = {
#ifdef __i386__
    /*
     * Laptops which need pci=assign-busses to see Cardbus cards
     */
    {
     .callback = assign_all_busses,
     .ident    = "Samsung X20 Laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Samsung Electronics"),
                DMI_MATCH(DMI_PRODUCT_NAME, "SX20S"),
            }, },
#endif  /* __i386__ */
    {
     .callback = set_bf_sort,
     .ident    = "Dell PowerEdge 1950",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PowerEdge 1950"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "Dell PowerEdge 1955",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PowerEdge 1955"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "Dell PowerEdge 2900",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PowerEdge 2900"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "Dell PowerEdge 2950",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PowerEdge 2950"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "Dell PowerEdge R900",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PowerEdge R900"),
            }, },
    {
     .callback = find_sort_method,
     .ident    = "Dell System",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Dell Inc"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL20p G3",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL20p G3"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL20p G4",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL20p G4"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL30p G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL30p G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL25p G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL25p G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL35p G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL35p G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL45p G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL45p G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL45p G2",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL45p G2"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL460c G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL460c G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL465c G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL465c G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL480c G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL480c G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant BL685c G1",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant BL685c G1"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant DL360",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant DL360"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant DL380",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant DL380"),
            }, },
#ifdef __i386__
    {
     .callback = assign_all_busses,
     .ident    = "Compaq EVO N800c",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Compaq"),
                DMI_MATCH(DMI_PRODUCT_NAME, "EVO N800c"),
            }, },
#endif
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant DL385 G2",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant DL385 G2"),
            }, },
    {
     .callback = set_bf_sort,
     .ident    = "HP ProLiant DL585 G2",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "HP"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ProLiant DL585 G2"),
            }, },
    {
     .callback = set_scan_all,
     .ident    = "Stratus/NEC ftServer",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Stratus"),
                DMI_MATCH(DMI_PRODUCT_NAME, "ftServer"),
            }, },
    {}
};

/**
 * @brief 按 DMI 表修正特定机型的 PCI 探测方式
 *
 * @details 遍历 pciprobe_dmi_table：命中的机型可能启用总线号重排
 *          （assign_all_busses）、强制广度优先排序（set_bf_sort）或扫描全部
 *          PCIe 设备（set_scan_all），从而绕过有缺陷的 BIOS 行为。
 */
void __init dmi_check_pciprobe(void)
{
    dmi_check_system(pciprobe_dmi_table);
}

/* FIXME: HIMANSHU: relocate this */

/**
 * @brief 查询 PCI 根总线所属的 NUMA 节点（定义于 bus_numa.c）
 *
 * @param bus PCI 根总线编号
 * @return 返回该根总线对应的 NUMA 节点编号
 */
extern int  x86_pci_root_bus_node(int bus);

/**
 * @brief 收集 PCI 根总线的 IO/MMIO 资源（定义于 bus_numa.c）
 *
 * @param bus PCI 根总线编号
 * @param resources 输出参数，存放分配给该根总线的资源链表
 */
extern void x86_pci_root_bus_resources(int bus, list_head_t *resources);

/**
 * @brief 探测并注册一个 PCI 根总线
 *
 * @details 为根总线分配 pci_sysdata，查询其所属 NUMA 节点并收集该根总线的
 *          IO/MMIO 资源窗口，然后调用 pci_scan_root_bus() 枚举总线上的设备；
 *          枚举失败时释放资源链表与 sysdata，返回 NULL。
 *
 * @param[in] busnum 根总线编号
 *
 * @return 成功返回新建的 pci_bus 指针，内存不足或枚举失败时返回 NULL
 */
struct pci_bus *pcibios_scan_root(int busnum)
{
    struct pci_bus     *bus;
    struct pci_sysdata *sd;
    LIST_HEAD(resources);

    sd = kzalloc(sizeof(*sd), GFP_KERNEL);

    if (!sd) {
        printk(KERN_ERR "PCI: OOM, skipping PCI bus %02x\n", busnum);
        return NULL;
    }

    sd->node = x86_pci_root_bus_node(busnum);
    x86_pci_root_bus_resources(busnum, &resources);
    printk(KERN_DEBUG "PCI: Probing PCI hardware (bus %02x)\n", busnum);
    bus = pci_scan_root_bus(NULL, busnum, &pci_root_ops, sd, &resources);

    if (!bus) {
        pci_free_resource_list(&resources);
        kfree(sd);
    }

    return bus;
}

/**
 * @brief 设置 PCI 设备使用的 cache line 大小
 *
 * @details 当前实现整体被 #if 0 屏蔽，函数体为空：原本应根据 CPU 的
 *          x86_clflush_size 推导 pci_dfl_cache_line_size，现不做任何设置。
 */
void __init pcibios_set_cache_line_size(void)
{
#if 0
    struct cpuinfo_x86 *c = &boot_cpu_data;

    /*
     * Set PCI cacheline size to that of the CPU if the CPU has reported it.
     * (For older CPUs that don't support cpuid, we se it to 32 bytes
     * It's also good for 386/486s (which actually have 16)
     * as quite a few PCI devices do not support smaller values.
     */
    if (c->x86_clflush_size > 0) {
        pci_dfl_cache_line_size = c->x86_clflush_size >> 2;
        printk(KERN_DEBUG "PCI: pci_cache_line_size set to %d bytes\n",
               pci_dfl_cache_line_size << 2);
    } else {
        pci_dfl_cache_line_size = 32 >> 2;
        printk(KERN_DEBUG "PCI: Unknown cacheline size. Setting to 32 bytes\n");
    }

#endif
}

/**
 * @brief PCI 子系统初始化入口
 *
 * @details 若尚未安装 raw_pci_ops，说明平台不支持 PCI，打印告警后直接返回；
 *          否则设置 cache line 大小、对根总线做资源调查（认领 BIOS 已分配的
 *          IO/MMIO 窗口），并在 pci_bf_sort 达到强制级别时按广度优先重排设备。
 *
 * @return 恒返回 0
 */
int __init pcibios_init(void)
{
    if (!raw_pci_ops) {
        printk(KERN_WARNING "PCI: System does not support PCI\n");
        return 0;
    }

    pcibios_set_cache_line_size();
    pcibios_resource_survey();

    if (pci_bf_sort >= pci_force_bf) {
        pci_sort_breadthfirst();
    }

    return 0;
}

/**
 * @brief 解析 pci= 内核命令行参数
 *
 * 识别 off/bfsort/nobfsort 等选项并设置 pci_probe、pci_bf_sort 等全局状态，
 * 部分分支受 CONFIG_PCI_BIOS/CONFIG_PCI_DIRECT/CONFIG_PCI_MMCONFIG 条件编译控制。
 *
 * @param str 待解析的参数字符串
 * @return 参数被识别并处理时返回 NULL，未识别时返回原始字符串指针 str
 */
char *__init pcibios_setup(char *str)
{
    if (!strcmp(str, "off")) {
        pci_probe = 0;
        return NULL;
    } else if (!strcmp(str, "bfsort")) {
        pci_bf_sort = pci_force_bf;
        return NULL;
    } else if (!strcmp(str, "nobfsort")) {
        pci_bf_sort = pci_force_nobf;
        return NULL;
    }

#ifdef CONFIG_PCI_BIOS
    else if (!strcmp(str, "bios")) {
        pci_probe = PCI_PROBE_BIOS;
        return NULL;
    } else if (!strcmp(str, "nobios")) {
        pci_probe &= ~PCI_PROBE_BIOS;
        return NULL;
    } else if (!strcmp(str, "biosirq")) {
        pci_probe |= PCI_BIOS_IRQ_SCAN;
        return NULL;
    } else if (!strncmp(str, "pirqaddr=", 9)) {
        pirq_table_addr = simple_strtoul(str + 9, NULL, 0);
        return NULL;
    }

#endif
#ifdef CONFIG_PCI_DIRECT
    else if (!strcmp(str, "conf1")) {
        pci_probe = PCI_PROBE_CONF1 | PCI_NO_CHECKS;
        return NULL;
    } else if (!strcmp(str, "conf2")) {
        pci_probe = PCI_PROBE_CONF2 | PCI_NO_CHECKS;
        return NULL;
    }

#endif
#ifdef CONFIG_PCI_MMCONFIG
    else if (!strcmp(str, "nommconf")) {
        pci_probe &= ~PCI_PROBE_MMCONF;
        return NULL;
    } else if (!strcmp(str, "check_enable_amd_mmconf")) {
        pci_probe |= PCI_CHECK_ENABLE_AMD_MMCONF;
        return NULL;
    }

#endif
    else if (!strcmp(str, "noacpi")) {
#if 0
        acpi_noirq_set();
#endif
        return NULL;
    } else if (!strcmp(str, "noearly")) {
        pci_probe |= PCI_PROBE_NOEARLY;
        return NULL;
    } else if (!strcmp(str, "usepirqmask")) {
        pci_probe |= PCI_USE_PIRQ_MASK;
        return NULL;
    } else if (!strncmp(str, "irqmask=", 8)) {
        pcibios_irq_mask = simple_strtol(str + 8, NULL, 0);
        return NULL;
    } else if (!strncmp(str, "lastbus=", 8)) {
        pcibios_last_bus = simple_strtol(str + 8, NULL, 0);
        return NULL;
    } else if (!strcmp(str, "rom")) {
        pci_probe |= PCI_ASSIGN_ROMS;
        return NULL;
    } else if (!strcmp(str, "norom")) {
        pci_probe |= PCI_NOASSIGN_ROMS;
        return NULL;
    } else if (!strcmp(str, "nobar")) {
        pci_probe |= PCI_NOASSIGN_BARS;
        return NULL;
    } else if (!strcmp(str, "assign-busses")) {
        pci_probe |= PCI_ASSIGN_ALL_BUSSES;
        return NULL;
    } else if (!strcmp(str, "use_crs")) {
        pci_probe |= PCI_USE__CRS;
        return NULL;
    } else if (!strcmp(str, "nocrs")) {
        pci_probe |= PCI_ROOT_NO_CRS;
        return NULL;
    } else if (!strcmp(str, "earlydump")) {
        pci_early_dump_regs = 1;
        return NULL;
    } else if (!strcmp(str, "routeirq")) {
        pci_routeirq = 1;
        return NULL;
    } else if (!strcmp(str, "skip_isa_align")) {
        pci_probe |= PCI_CAN_SKIP_ISA_ALIGN;
        return NULL;
    } else if (!strcmp(str, "noioapicquirk")) {
        noioapicquirk = 1;
        return NULL;
    } else if (!strcmp(str, "ioapicreroute")) {
        if (noioapicreroute != -1) {
            noioapicreroute = 0;
        }

        return NULL;
    } else if (!strcmp(str, "noioapicreroute")) {
        if (noioapicreroute != -1) {
            noioapicreroute = 1;
        }

        return NULL;
    }

    return str;
}

/**
 * @brief 查询是否需要对所有 PCI 总线重新编号
 *
 * @return 已设置 PCI_ASSIGN_ALL_BUSSES 探测标志时返回 1，否则返回 0
 */
uint32_t pcibios_assign_all_busses(void)
{
    return (pci_probe & PCI_ASSIGN_ALL_BUSSES) ? 1 : 0;
}

/**
 * @brief PCI 设备加入系统时的平台钩子
 *
 * 原从 setup_data 中匹配并记录设备 ROM 镜像位置的逻辑已被 #if 0 禁用，
 * 当前实现直接返回成功。
 *
 * @param dev 新加入的 PCI 设备
 * @return 固定返回 0（成功）
 */
int pcibios_add_device(struct pci_dev *dev)
{
#if 0
    struct setup_data *data;
    struct pci_setup_rom *rom;
    uint64_t pa_data;

    pa_data = boot_params.hdr.setup_data;

    while (pa_data) {
        data = ioremap(pa_data, sizeof(*rom));

        if (!data)
            return -ENOMEM;

        if (data->type == SETUP_PCI) {
            rom = (struct pci_setup_rom *)data;

            if ((pci_domain_nr(dev->bus) == rom->segment) &&
                    (dev->bus->number == rom->bus) &&
                    (PCI_SLOT(dev->devfn) == rom->device) &&
                    (PCI_FUNC(dev->devfn) == rom->function) &&
                    (dev->vendor == rom->vendor) &&
                    (dev->device == rom->devid)) {
                dev->rom = pa_data +
                           offsetof(struct pci_setup_rom, romdata);
                dev->romlen = rom->pcilen;
            }
        }

        pa_data = data->next;
        iounmap(data);
    }

    return 0;
#else
    return 0;
#endif
}

/**
 * @brief 使能 PCI 设备的资源与中断
 *
 * 先按掩码使能设备 BAR 资源；若设备未使用 MSI 中断，再使能传统 PCI 中断。
 *
 * @param dev 待使能的 PCI 设备
 * @param mask 需要使能的 BAR 资源位掩码
 * @return 成功返回 0，资源或中断使能失败返回负错误码
 */
int pcibios_enable_device(struct pci_dev *dev, int mask)
{
    int err;

    if ((err = pci_enable_resources(dev, mask)) < 0) {
        return err;
    }

    if (!pci_dev_msi_enabled(dev)) {
        return pcibios_enable_irq(dev);
    }

    return 0;
}

/**
 * @brief 关闭 PCI 设备时的平台钩子
 *
 * 设备未使用 MSI 且存在传统中断关闭回调时，释放其传统 PCI 中断。
 *
 * @param dev 即将关闭的 PCI 设备
 */
void pcibios_disable_device(struct pci_dev *dev)
{
    if (!pci_dev_msi_enabled(dev) && pcibios_disable_irq) {
        pcibios_disable_irq(dev);
    }
}

/**
 * @brief 查询扩展配置空间（256 字节以上）是否可访问
 *
 * @return 已注册 raw_pci_ext_ops 时返回 1，否则返回 0
 */
int pci_ext_cfg_avail(void)
{
    if (raw_pci_ext_ops) {
        return 1;
    } else {
        return 0;
    }
}
