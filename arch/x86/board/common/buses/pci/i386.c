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
 * @file i386.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  Low-Level PCI Access for i386 machines
 *
 * Copyright 1993, 1994 Drew Eckhardt
 *      Visionary Computing
 *      (Unix and Linux consulting and custom programming)
 *      Drew@Colorado.EDU
 *      +1 (303) 786-7975
 *
 * Drew's work was sponsored by:
 *  iX Multiuser Multitasking Magazine
 *  Hannover, Germany
 *  hm@ix.de
 *
 * Copyright 1997--2000 Martin Mares <mj@ucw.cz>
 *
 * For more information, please consult the following manuals (look at
 * http://www.pcisig.com/ for how to get them):
 *
 * PCI BIOS Specification
 * PCI Local Bus Specification
 * PCI to PCI Bridge Specification
 * PCI System Design Guide
 *
 */

#include <asm/e820.h>
#include <asm/io_apic.h>
#include <asm/pat.h>
#include <asm/pci_x86.h>
#include <linux/bootmem.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/types.h>

/*
 * This list of dynamic mappings is for temporarily maintaining
 * original BIOS BAR addresses for possible reinstatement.
 */
struct pcibios_fwaddrmap {
    list_head_t     list;
    struct pci_dev *dev;
    resource_size_t fw_addr[DEVICE_COUNT_RESOURCE];
};

static LIST_HEAD(pcibios_fwaddrmappings);
static DEFINE_SPINLOCK(pcibios_fwaddrmap_lock);
static bool pcibios_fw_addr_done;

/**
 * @brief 在 BIOS 原始 BAR 地址映射表中查找指定设备对应的映射记录
 * @param dev 指向目标 PCI 设备的指针
 * @return 找到时返回映射记录指针，未找到时返回 NULL
 * @note 调用前必须持有 pcibios_fwaddrmap_lock 自旋锁
 */
static struct pcibios_fwaddrmap *pcibios_fwaddrmap_lookup(struct pci_dev *dev)
{
    struct pcibios_fwaddrmap *map;

    WARN_ON_SMP(!spin_is_locked(&pcibios_fwaddrmap_lock));

    list_for_each_entry(map, &pcibios_fwaddrmappings, list) if (map->dev == dev) return map;

    return NULL;
}

/**
 * @brief 将设备某个资源索引上 BIOS 分配的原始 BAR 地址保存到映射表
 *
 * @details 若该设备尚无映射记录则新建一条并挂入链表；映射表已被
 *          清理（pcibios_fw_addr_done 为真）时不做任何操作。
 *
 * @param dev 指向 PCI 设备的指针
 * @param idx 资源索引（设备 BAR 数组中的下标）
 * @param fw_addr BIOS 固件为该资源分配的原始地址
 */
static void pcibios_save_fw_addr(struct pci_dev *dev, int idx, resource_size_t fw_addr)
{
    uint64_t                  flags;
    struct pcibios_fwaddrmap *map;

    if (pcibios_fw_addr_done) {
        return;
    }

    spin_lock_irq_save(&pcibios_fwaddrmap_lock, flags);
    map = pcibios_fwaddrmap_lookup(dev);

    if (!map) {
        spin_unlock_irq_restore(&pcibios_fwaddrmap_lock, flags);
        map = kzalloc(sizeof(*map), GFP_KERNEL);

        if (!map) {
            return;
        }

        map->dev          = pci_dev_get(dev);
        map->fw_addr[idx] = fw_addr;
        INIT_LIST_HEAD(&map->list);

        spin_lock_irq_save(&pcibios_fwaddrmap_lock, flags);
        list_add_tail(&map->list, &pcibios_fwaddrmappings);
    } else {
        map->fw_addr[idx] = fw_addr;
    }

    spin_unlock_irq_restore(&pcibios_fwaddrmap_lock, flags);
}

/**
 * @brief 从映射表中读取设备某个资源索引上保存的 BIOS 原始 BAR 地址
 * @param dev 指向 PCI 设备的指针
 * @param idx 资源索引（设备 BAR 数组中的下标）
 * @return 命中记录时返回保存的原始地址；映射表已清理或未找到记录时返回 0
 */
resource_size_t pcibios_retrieve_fw_addr(struct pci_dev *dev, int idx)
{
    uint64_t                  flags;
    struct pcibios_fwaddrmap *map;
    resource_size_t           fw_addr = 0;

    if (pcibios_fw_addr_done) {
        return 0;
    }

    spin_lock_irq_save(&pcibios_fwaddrmap_lock, flags);
    map = pcibios_fwaddrmap_lookup(dev);

    if (map) {
        fw_addr = map->fw_addr[idx];
    }

    spin_unlock_irq_restore(&pcibios_fwaddrmap_lock, flags);

    return fw_addr;
}

#if 0
static void __init pcibios_fw_addr_list_del(void)
{
    uint64_t flags;
    struct pcibios_fwaddrmap *entry, *next;

    spin_lock_irq_save(&pcibios_fwaddrmap_lock, flags);
    list_for_each_entry_safe(entry, next, &pcibios_fwaddrmappings, list) {
        list_del(&entry->list);
        pci_dev_put(entry->dev);
        kfree(entry);
    }
    spin_unlock_irq_restore(&pcibios_fwaddrmap_lock, flags);
    pcibios_fw_addr_done = true;
}
#endif

/**
 * @brief 判断设备的 IO 资源分配是否可以跳过 ISA 对齐规则
 * @param dev 指向 PCI 设备的指针
 * @return 开启 PCI_CAN_SKIP_ISA_ALIGN 探测标志且设备所属总线的桥控制寄存器
 *         未置 PCI_BRIDGE_CTL_ISA 位（总线上无 ISA 设备）时返回 1，否则返回 0
 */
static int skip_isa_ioresource_align(struct pci_dev *dev)
{

    if ((pci_probe & PCI_CAN_SKIP_ISA_ALIGN) && !(dev->bus->bridge_ctl & PCI_BRIDGE_CTL_ISA)) {
        return 1;
    }

    return 0;
}

/*
 * We need to avoid collisions with `mirrored' VGA ports
 * and other strange ISA hardware, so we always want the
 * addresses to be allocated in the 0x000-0x0ff region
 * modulo 0x400.
 *
 * Why? Because some silly external IO cards only decode
 * the low 10 bits of the IO address. The 0x00-0xff region
 * is reserved for motherboard devices that decode all 16
 * bits, so it's ok to allocate at, say, 0x2800-0x28ff,
 * but we want to try to avoid allocating at 0x2900-0x2bff
 * which might have be mirrored at 0x0100-0x03ff..
 */
/**
 * @brief PCI 设备资源分配时的起始地址对齐回调
 *
 * @details IO 资源：若允许跳过 ISA 对齐则原样返回，否则将起始地址
 *          向上取整到 0x400 边界，避免与镜像 VGA 端口等 ISA 硬件冲突；
 *          MEM 资源：起始地址低于 BIOS_END（低 1MB 保留给 ISA 卡）时
 *          抬升到 BIOS_END。
 *
 * @param data 指向 PCI 设备的指针（以 void * 传入的 struct pci_dev *）
 * @param res  指向待分配资源项的指针，其 start 字段为候选起始地址
 * @param size 所需资源大小（本实现未使用）
 * @param align 要求的对齐粒度（本实现未使用）
 * @return 调整后的资源起始地址
 */
resource_size_t pcibios_align_resource(void *data, const struct resource *res, resource_size_t size, resource_size_t align)
{
    struct pci_dev *dev   = data;
    resource_size_t start = res->start;

    if (res->flags & IORESOURCE_IO) {
        if (skip_isa_ioresource_align(dev)) {
            return start;
        }

        if (start & 0x300) {
            start = (start + 0x3ff) & ~0x3ff;
        }
    } else if (res->flags & IORESOURCE_MEM) {
        /* The low 1MB range is reserved for ISA cards */
        if (start < BIOS_END) {
            start = BIOS_END;
        }
    }

    return start;
}

EXPORT_SYMBOL(pcibios_align_resource);

/*
 *  Handle resources of PCI devices.  If the world were perfect, we could
 *  just allocate all the resource regions and do nothing more.  It isn't.
 *  On the other hand, we cannot just re-allocate all devices, as it would
 *  require us to know lots of host bridge internals.  So we attempt to
 *  keep as much of the original configuration as possible, but tweak it
 *  when it's found to be wrong.
 *
 *  Known BIOS problems we have to work around:
 *  - I/O or memory regions not configured
 *  - regions configured, but not enabled in the command register
 *  - bogus I/O addresses above 64K used
 *  - expansion ROMs left enabled (this may sound harmless, but given
 *    the fact the PCI specs explicitly allow address decoders to be
 *    shared between expansion ROMs and other resource regions, it's
 *    at least dangerous)
 *  - bad resource sizes or overlaps with other regions
 *
 *  Our solution:
 *  (1) Allocate resources for all buses behind PCI-to-PCI bridges.
 *      This gives us fixed barriers on where we can allocate.
 *  (2) Allocate resources for all enabled devices.  If there is
 *      a collision, just mark the resource as unallocated. Also
 *      disable expansion ROMs during this step.
 *  (3) Try to allocate resources for disabled devices.  If the
 *      resources were assigned correctly, everything goes well,
 *      if they weren't, they won't disturb allocation of other
 *      resources.
 *  (4) Assign new addresses to resources which were either
 *      not configured at all or misconfigured.  If explicitly
 *      requested by the user, configure expansion ROM address
 *      as well.
 */

/**
 * @brief 认领（claim）PCI-to-PCI 桥设备自身的桥资源（含其后的桥接资源）
 *
 * @details 遍历 PCI_BRIDGE_RESOURCES 之后的各资源：未设置标志或已有
 *          父资源（已分配）则跳过；认领失败（或起始地址无效）时将资源
 *          置为无效（start=end=0、flags=0），以防止子资源在该范围内分配。
 *
 * @param dev 指向桥设备（pci_dev）的指针
 */
static void pcibios_allocate_bridge_resources(struct pci_dev *dev)
{
    int              idx;
    struct resource *r;

    for (idx = PCI_BRIDGE_RESOURCES; idx < PCI_NUM_RESOURCES; idx++) {
        r = &dev->resource[idx];

        if (!r->flags) {
            continue;
        }

        if (r->parent) { /* Already allocated */
            continue;
        }

        if (!r->start || pci_claim_resource(dev, idx) < 0) {
            /*
             * Something is wrong with the region.
             * Invalidate the resource to prevent
             * child resource allocations in this
             * range.
             */
            r->start = r->end = 0;
            r->flags          = 0;
        }
    }
}

/**
 * @brief 沿总线树深度优先递归分配各级桥的总线资源
 * @param bus 指向待处理的 PCI 总线的指针
 */
static void pcibios_allocate_bus_resources(struct pci_bus *bus)
{
    struct pci_bus *child;

    /* Depth-First Search on bus tree */
    if (bus->self) {
        pcibios_allocate_bridge_resources(bus->self);
    }

    list_for_each_entry(child, &bus->children, node) pcibios_allocate_bus_resources(child);
}

struct pci_check_idx_range {
    int start;
    int end;
};

/**
 * @brief 按轮次认领设备标准 BAR（及 IOV BAR）资源区域
 *
 * @details 依据命令寄存器判断各资源对应功能是否被禁用，仅处理
 *          pass 与 disabled 相等的资源；认领失败且资源非固定时，
 *          保存 BIOS 原始地址并把区间改为待重新分配（end 变为大小、
 *          start 清零）。pass 为 0 时还会关闭已使能的扩展 ROM
 *          （保留区域但不注册）。
 *
 * @param dev  指向 PCI 设备的指针
 * @param pass 分配轮次：0 处理已启用设备的资源，1 处理已禁用设备的资源
 */
static void pcibios_allocate_dev_resources(struct pci_dev *dev, int pass)
{
    int              idx, disabled, i;
    uint16_t         command;
    struct resource *r;

    struct pci_check_idx_range idx_range[] = {
        {PCI_STD_RESOURCES, PCI_STD_RESOURCE_END},
#ifdef CONFIG_PCI_IOV
        {PCI_IOV_RESOURCES, PCI_IOV_RESOURCE_END},
#endif
    };

    pci_read_config_word(dev, PCI_COMMAND, &command);

    for (i = 0; i < ARRAY_SIZE(idx_range); i++) {
        for (idx = idx_range[i].start; idx <= idx_range[i].end; idx++) {
            r = &dev->resource[idx];

            if (r->parent) { /* Already allocated */
                continue;
            }

            if (!r->start) { /* Address not assigned at all */
                continue;
            }

            if (r->flags & IORESOURCE_IO) {
                disabled = !(command & PCI_COMMAND_IO);
            } else {
                disabled = !(command & PCI_COMMAND_MEMORY);
            }

            if (pass == disabled) {
                dev_dbg(&dev->dev, "BAR %d: reserving %pr (d=%d, p=%d)\n", idx, r, disabled, pass);

                if (pci_claim_resource(dev, idx) < 0) {
                    if (r->flags & IORESOURCE_PCI_FIXED) {
                        dev_info(&dev->dev, "BAR %d %pR is immovable\n", idx, r);
                    } else {
                        /* We'll assign a new address later */
                        pcibios_save_fw_addr(dev, idx, r->start);
                        r->end -= r->start;
                        r->start = 0;
                    }
                }
            }
        }
    }

    if (!pass) {
        r = &dev->resource[PCI_ROM_RESOURCE];

        if (r->flags & IORESOURCE_ROM_ENABLE) {
            /* Turn the ROM off, leave the resource region,
             * but keep it unregistered. */
            uint32_t reg;
            dev_dbg(&dev->dev, "disabling ROM %pR\n", r);
            r->flags &= ~IORESOURCE_ROM_ENABLE;
            pci_read_config_dword(dev, dev->rom_base_reg, &reg);
            pci_write_config_dword(dev, dev->rom_base_reg, reg & ~PCI_ROM_ADDRESS_ENABLE);
        }
    }
}

/**
 * @brief 遍历总线上全部设备执行资源认领，并递归处理桥设备挂载的子总线
 * @param bus  指向待处理的 PCI 总线的指针
 * @param pass 分配轮次：0 处理已启用设备的资源，1 处理已禁用设备的资源
 */
static void pcibios_allocate_resources(struct pci_bus *bus, int pass)
{
    struct pci_dev *dev;
    struct pci_bus *child;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        pcibios_allocate_dev_resources(dev, pass);

        child = dev->subordinate;

        if (child) {
            pcibios_allocate_resources(child, pass);
        }
    }
}

/**
 * @brief 尝试认领设备扩展 ROM 的 BIOS 分配地址
 *
 * @details ROM 资源无标志或起始地址时直接返回；已分配（存在父资源）
 *          时跳过；认领失败则把区间改为待重新分配（end 变为大小、
 *          start 清零），留给 pci_assign_unassigned_resources() 处理。
 *
 * @param dev 指向 PCI 设备的指针
 */
static void pcibios_allocate_dev_rom_resource(struct pci_dev *dev)
{
    struct resource *r;

    /*
     * Try to use BIOS settings for ROMs, otherwise let
     * pci_assign_unassigned_resources() allocate the new
     * addresses.
     */
    r = &dev->resource[PCI_ROM_RESOURCE];

    if (!r->flags || !r->start) {
        return;
    }

    if (r->parent) { /* Already allocated */
        return;
    }

    if (pci_claim_resource(dev, PCI_ROM_RESOURCE) < 0) {
        r->end -= r->start;
        r->start = 0;
    }
}

/**
 * @brief 遍历总线上全部设备尝试认领扩展 ROM 资源，并递归处理子总线
 * @param bus 指向待处理的 PCI 总线的指针
 */
static void pcibios_allocate_rom_resources(struct pci_bus *bus)
{
    struct pci_dev *dev;
    struct pci_bus *child;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        pcibios_allocate_dev_rom_resource(dev);

        child = dev->subordinate;

        if (child) {
            pcibios_allocate_rom_resources(child);
        }
    }
}

#if 0
/* FIXME: Add this to board late call. */
static int __init pcibios_assign_resources(void)
{
    struct pci_bus *bus;

    if (!(pci_probe & PCI_ASSIGN_ROMS))
        list_for_each_entry(bus, &pci_root_buses, node)
        pcibios_allocate_rom_resources(bus);

    pci_assign_unassigned_resources();
    pcibios_fw_addr_list_del();

    return 0;
}
#endif

/**
 * @brief 对指定 PCI 总线执行完整的资源调查与分配流程
 *
 * @details 依次为：递归分配桥/总线资源 → 两轮认领设备资源（先启用
 *          后禁用）→ 未设置 PCI_ASSIGN_ROMS 探测标志时认领 ROM 资源。
 *
 * @param bus 指向待调查的 PCI 总线的指针
 */
void pcibios_resource_survey_bus(struct pci_bus *bus)
{
    dev_printk(KERN_DEBUG, &bus->dev, "Allocating resources\n");

    pcibios_allocate_bus_resources(bus);

    pcibios_allocate_resources(bus, 0);
    pcibios_allocate_resources(bus, 1);

    if (!(pci_probe & PCI_ASSIGN_ROMS)) {
        pcibios_allocate_rom_resources(bus);
    }
}

/**
 * @brief 对全部 PCI 根总线做资源调查与认领
 *
 * @details 分三轮遍历 pci_root_buses：先递归分配桥/总线资源窗口，再以
 *          "启用"和"禁用"两种策略各认领一次设备 BAR 资源，使 BIOS 已分配的
 *          窗口被标记为已占用，避免后续重复分配。原 Linux 代码中保留 E820 与
 *          IO-APIC 资源的片段在此被 #if 0 屏蔽，故不做处理。
 */
void __init pcibios_resource_survey(void)
{
    struct pci_bus *bus;

    DBG("PCI: Allocating resources\n");

    list_for_each_entry(bus, &pci_root_buses, node) pcibios_allocate_bus_resources(bus);

    list_for_each_entry(bus, &pci_root_buses, node) pcibios_allocate_resources(bus, 0);
    list_for_each_entry(bus, &pci_root_buses, node) pcibios_allocate_resources(bus, 1);

#if 0
    e820_reserve_resources_late();
    /*
     * Insert the IO APIC resources after PCI initialization has
     * occurred to handle IO APICS that are mapped in on a BAR in
     * PCI space, but before trying to assign unassigned pci res.
     */
    ioapic_insert_resources();
#endif
}

#if 0
static const struct vm_operations_struct pci_mmap_ops = {
    .access = generic_access_phys,
};

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int pci_mmap_page_range(struct pci_dev *dev, struct vm_area_struct *vma,
                        enum pci_mmap_state mmap_state, int write_combine)
{
    uint64_t prot;

    /* I/O space cannot be accessed via normal processor loads and
     * stores on this platform.
     */
    if (mmap_state == pci_mmap_io)
        return -EINVAL;

    prot = pgprot_val(vma->vm_page_prot);

    /*
     * Return error if pat is not enabled and write_combine is requested.
     * Caller can followup with UC MINUS request and add a WC mtrr if there
     * is a free mtrr slot.
     */
    if (!pat_enabled && write_combine)
        return -EINVAL;

    if (pat_enabled && write_combine)
        prot |= cachemode2protval(_PAGE_CACHE_MODE_WC);
    else if (pat_enabled || boot_cpu_data.x86 > 3)
        /*
         * ioremap() and ioremap_nocache() defaults to UC MINUS for now.
         * To avoid attribute conflicts, request UC MINUS here
         * as well.
         */
        prot |= cachemode2protval(_PAGE_CACHE_MODE_UC_MINUS);

    vma->vm_page_prot = __pgprot(prot);

    if (io_remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff,
                           vma->vm_end - vma->vm_start,
                           vma->vm_page_prot))
        return -EAGAIN;

    vma->vm_ops = &pci_mmap_ops;

    return 0;
}
#endif
