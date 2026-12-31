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
 * @file probe.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * @brief PCI 设备与总线探测、配置空间初始化
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * probe.c - PCI detection and setup code
 */

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/pci.h>

#ifdef CONFIG_PCI_HOTPLUG
#include <linux/pci_hotplug.h>
#endif

#include <asm-generic/pci-bridge.h>
#include <linux/module.h>
#include <linux/slab.h>
#include "pci.h"

#define CARDBUS_LATENCY_TIMER 176 /* secondary latency timer */
#define CARDBUS_RESERVE_BUSNR 3

extern vmm_class_t pcibus_class;

static struct resource busn_resource = {
    .name  = "PCI busn",
    .start = 0,
    .end   = 255,
    .flags = IORESOURCE_BUS,
};

/* Ugh.  Need to stop exporting this to modules. */
LIST_HEAD(pci_root_buses);
EXPORT_SYMBOL(pci_root_buses);

static LIST_HEAD(pci_domain_busn_res_list);

struct pci_domain_busn_res {
    list_head_t     list;
    struct resource res;
    int             domain_nr;
};

/**
 * @brief 获取指定 PCI 域的根总线号资源
 *
 * @details 在 pci_domain_busn_res_list 中按域号查找缓存的根资源；未命中时
 *          分配一个描述 0x00 到 0xff 总线号、带 IORESOURCE_BUS 与
 *          IORESOURCE_PCI_FIXED 标志的资源并追加到链表。
 *
 * @param[in] domain_nr PCI 域号
 * @return 命中的根总线号资源；内存分配失败时返回 NULL
 */
static struct resource *get_pci_domain_busn_res(int domain_nr)
{
    struct pci_domain_busn_res *r;

    list_for_each_entry(r, &pci_domain_busn_res_list, list) if (r->domain_nr == domain_nr) return &r->res;

    r = kzalloc(sizeof(*r), GFP_KERNEL);

    if (!r) {
        return NULL;
    }

    r->domain_nr = domain_nr;
    r->res.start = 0;
    r->res.end   = 0xff;
    r->res.flags = IORESOURCE_BUS | IORESOURCE_PCI_FIXED;

    list_add_tail(&r->list, &pci_domain_busn_res_list);

    return &r->res;
}

/**
 * @brief 设备匹配回调，总是命中
 *
 * @details 作为 bus_find_device() 的匹配函数使用，只关心总线上是否存在
 *          任意设备，因此无条件返回 1。
 *
 * @param[in] dev  候选设备（未使用）
 * @param[in] data 私有数据（未使用）
 * @return 恒为 1
 */
static int find_anything(struct device *dev, void *data)
{
    return 1;
}

/**
 * @brief 判断 PCI 总线上是否还没有任何设备
 *
 * @details 用恒真匹配回调在 pci_bus_type 上查找第一个设备，取得结果后
 *          立即 put_device() 归还引用，只保留“是否找到”的布尔结论。
 *          用于判断 PCI 子系统是否已经完成初始化。
 *
 * @return 总线上没有设备时返回 1，否则返回 0
 */
int no_pci_devices(void)
{
    struct device *dev;
    int            no_devices;

    dev        = bus_find_device(&pci_bus_type, NULL, NULL, find_anything);
    no_devices = (dev == NULL);
    put_device(dev);
    return no_devices;
}

EXPORT_SYMBOL(no_pci_devices);

/**
 * @brief 由 BAR 的回读掩码推算资源跨度
 *
 * @details mask 与 maxbase 相与得到 BAR 中可写为 1 的有效位，取其中最低
 *          的有效位减 1 得到跨度（size - 1 形式）。若 base 与 maxbase
 *          相等但掩码未被全部覆盖，则判定该 BAR 无效。
 *
 * @param[in] base    BAR 原始值
 * @param[in] maxbase BAR 全 1 回读值
 * @param[in] mask    该 BAR 类型的地址掩码
 * @return 资源跨度减 1；BAR 未实现或无效时返回 0
 */
static uint64_t pci_size(uint64_t base, uint64_t maxbase, uint64_t mask)
{
    uint64_t size = mask & maxbase; /* Find the significant bits */

    if (!size) {
        return 0;
    }

    /* Get the lowest of them to find the decode size, and
       from that the extent.  */
    size = (size & ~(size - 1)) - 1;

    /* base == maxbase can be valid only if the BAR has
       already been programmed with all 1s.  */
    if (base == maxbase && ((base | size) & mask) != mask) {
        return 0;
    }

    return size;
}

/**
 * @brief 由 BAR 原始值解析资源类型标志
 *
 * @details 低两位为 1 时按 I/O BAR 处理，其余按内存 BAR 处理；内存 BAR
 *          根据预取位补充 IORESOURCE_PREFETCH，并根据类型位区分 32 位、
 *          1M 与 64 位 BAR，64 位时补充 IORESOURCE_MEM_64。
 *
 * @param[in] dev 所属 PCI 设备（未使用）
 * @param[in] bar BAR 原始寄存器值
 * @return 由 BAR 位域与 IORESOURCE 类型组成的标志字
 */
static inline uint64_t decode_bar(struct pci_dev *dev, uint32_t bar)
{
    uint32_t mem_type;
    uint64_t flags;

    if ((bar & PCI_BASE_ADDRESS_SPACE) == PCI_BASE_ADDRESS_SPACE_IO) {
        flags = bar & ~PCI_BASE_ADDRESS_IO_MASK;
        flags |= IORESOURCE_IO;
        return flags;
    }

    flags = bar & ~PCI_BASE_ADDRESS_MEM_MASK;
    flags |= IORESOURCE_MEM;

    if (flags & PCI_BASE_ADDRESS_MEM_PREFETCH) {
        flags |= IORESOURCE_PREFETCH;
    }

    mem_type = bar & PCI_BASE_ADDRESS_MEM_TYPE_MASK;

    switch (mem_type) {
        case PCI_BASE_ADDRESS_MEM_TYPE_32:
            break;

        case PCI_BASE_ADDRESS_MEM_TYPE_1M:
            /* 1M mem BAR treated as 32-bit BAR */
            break;

        case PCI_BASE_ADDRESS_MEM_TYPE_64:
            flags |= IORESOURCE_MEM_64;
            break;

        default:
            /* mem unknown type treated as 32-bit BAR */
            break;
    }

    return flags;
}

#define PCI_COMMAND_DECODE_ENABLE (PCI_COMMAND_MEMORY | PCI_COMMAND_IO)

/**
 * @brief 探测单个 BAR 或 ROM 的地址与大小
 *
 * @details 先关闭设备的 I/O 与内存译码，向 BAR 写入全 1 再回读以得到可写
 *          位掩码，随后恢复原值并重新打开译码；据此结合 pci_size() 算出
 *          资源跨度。64 位 BAR 会额外探测高位寄存器。最后把总线地址区间
 *          转换为 CPU 资源地址，并用“反向转换应还原原值”的校验判断初始
 *          BAR 地址是否有效，无效时置 IORESOURCE_UNSET。
 *
 * @param[in]  dev  目标 PCI 设备
 * @param[in]  type BAR 类型，pci_bar_unknown 表示普通 BAR，其余表示 ROM
 * @param[out] res  待填充的资源结构
 * @param[in]  pos  BAR 在配置空间中的偏移
 * @return 该 BAR 为 64 位时返回 1，32 位或无效时返回 0
 */
int __pci_read_base(struct pci_dev *dev, enum pci_bar_type type, struct resource *res, uint32_t pos)
{
    uint32_t              l, size, mask;
    uint64_t              l64, sz64, mask64;
    uint16_t              orig_cmd;
    struct pci_bus_region region, inverted_region;

    mask = type ? PCI_ROM_ADDRESS_MASK : ~0;

    /* No printks while decoding is disabled! */
    if (!dev->mmio_always_on) {
        pci_read_config_word(dev, PCI_COMMAND, &orig_cmd);

        if (orig_cmd & PCI_COMMAND_DECODE_ENABLE) {
            pci_write_config_word(dev, PCI_COMMAND, orig_cmd & ~PCI_COMMAND_DECODE_ENABLE);
        }
    }

    res->name = pci_name(dev);

    pci_read_config_dword(dev, pos, &l);
    pci_write_config_dword(dev, pos, l | mask);
    pci_read_config_dword(dev, pos, &size);
    pci_write_config_dword(dev, pos, l);

    /*
     * All bits set in size means the device isn't working properly.
     * If the BAR isn't implemented, all bits must be 0.  If it's a
     * memory BAR or a ROM, bit 0 must be clear; if it's an io BAR, bit
     * 1 must be clear.
     */
    if (size == 0xffffffff) {
        size = 0;
    }

    /*
     * I don't know how l can have all bits set.  Copied from old code.
     * Maybe it fixes a bug on some ancient platform.
     */
    if (l == 0xffffffff) {
        l = 0;
    }

    if (type == pci_bar_unknown) {
        res->flags = decode_bar(dev, l);
        res->flags |= IORESOURCE_SIZEALIGN;

        if (res->flags & IORESOURCE_IO) {
            l64    = l & PCI_BASE_ADDRESS_IO_MASK;
            sz64   = size & PCI_BASE_ADDRESS_IO_MASK;
            mask64 = PCI_BASE_ADDRESS_IO_MASK & (uint32_t)IO_SPACE_LIMIT;
        } else {
            l64    = l & PCI_BASE_ADDRESS_MEM_MASK;
            sz64   = size & PCI_BASE_ADDRESS_MEM_MASK;
            mask64 = (uint32_t)PCI_BASE_ADDRESS_MEM_MASK;
        }
    } else {
        res->flags |= (l & IORESOURCE_ROM_ENABLE);
        l64    = l & PCI_ROM_ADDRESS_MASK;
        sz64   = size & PCI_ROM_ADDRESS_MASK;
        mask64 = (uint32_t)PCI_ROM_ADDRESS_MASK;
    }

    if (res->flags & IORESOURCE_MEM_64) {
        pci_read_config_dword(dev, pos + 4, &l);
        pci_write_config_dword(dev, pos + 4, ~0);
        pci_read_config_dword(dev, pos + 4, &size);
        pci_write_config_dword(dev, pos + 4, l);

        l64 |= ((uint64_t)l << 32);
        sz64 |= ((uint64_t)size << 32);
        mask64 |= ((uint64_t)~0 << 32);
    }

    if (!dev->mmio_always_on && (orig_cmd & PCI_COMMAND_DECODE_ENABLE)) {
        pci_write_config_word(dev, PCI_COMMAND, orig_cmd);
    }

    if (!sz64) {
        goto fail;
    }

    sz64 = pci_size(l64, sz64, mask64);

    if (!sz64) {
        vmm_printf("reg 0x%x: invalid BAR (can't size)\n", pos);
        goto fail;
    }

    if (res->flags & IORESOURCE_MEM_64) {
        if ((sizeof(dma_addr_t) < 8 || sizeof(resource_size_t) < 8) && sz64 > 0x100000000ULL) {
            res->flags |= IORESOURCE_UNSET | IORESOURCE_DISABLED;
            res->start = 0;
            res->end   = 0;
            dev_err(&dev->dev, "reg 0x%x: can't handle BAR larger than 4GB (size %#010llx)\n", pos, (uint64_t)sz64);
            goto out;
        }

        if ((sizeof(dma_addr_t) < 8) && l) {
            /* Above 32-bit boundary; try to reallocate */
            res->flags |= IORESOURCE_UNSET;
            res->start = 0;
            res->end   = sz64;
            dev_info(&dev->dev, "reg 0x%x: can't handle BAR above 4GB (bus address %#010llx)\n", pos, (uint64_t)l64);
            goto out;
        }
    }

    region.start = l64;
    region.end   = l64 + sz64;

    pcibios_bus_to_resource(dev->bus, res, &region);
    pcibios_resource_to_bus(dev->bus, &inverted_region, res);

    /*
     * If "A" is a BAR value (a bus address), "bus_to_resource(A)" is
     * the corresponding resource address (the physical address used by
     * the CPU.  Converting that resource address back to a bus address
     * should yield the original BAR value:
     *
     *     resource_to_bus(bus_to_resource(A)) == A
     *
     * If it doesn't, CPU accesses to "bus_to_resource(A)" will not
     * be claimed by the device.
     */
    if (inverted_region.start != region.start) {
        res->flags |= IORESOURCE_UNSET;
        res->start = 0;
        res->end   = region.end - region.start;
        dev_info(&dev->dev, "reg 0x%x: initial BAR value %#010llx invalid\n", pos, (uint64_t)region.start);
    }

    goto out;

fail:
    res->flags = 0;
out:

    if (res->flags) {
        dev_printk(KERN_WARNING, &dev->dev, "reg 0x%x: %pR\n", pos, res);
    }

    return (res->flags & IORESOURCE_MEM_64) ? 1 : 0;
}

/**
 * @brief 读取设备的全部 BAR 与可选的 ROM 资源
 *
 * @details 从 BAR0 开始逐个调用 __pci_read_base()，并根据返回值跳过 64 位
 *          BAR 的高半部分。rom 非 0 时还按 ROM 类型探测 PCI_ROM_RESOURCE
 *          槽，并预先置上内存、预取、只读、可缓存与尺寸对齐标志。
 *
 * @param[in] dev     目标 PCI 设备
 * @param[in] howmany BAR 个数
 * @param[in] rom     ROM BAR 的配置空间偏移，0 表示没有 ROM
 */
static void pci_read_bases(struct pci_dev *dev, uint32_t howmany, int rom)
{
    uint32_t pos, reg;

    for (pos = 0; pos < howmany; pos++) {
        struct resource *res = &dev->resource[pos];
        reg                  = PCI_BASE_ADDRESS_0 + (pos << 2);
        pos += __pci_read_base(dev, pci_bar_unknown, res, reg);
    }

    if (rom) {
        struct resource *res = &dev->resource[PCI_ROM_RESOURCE];
        dev->rom_base_reg    = rom;
        res->flags           = IORESOURCE_MEM | IORESOURCE_PREFETCH | IORESOURCE_READONLY | IORESOURCE_CACHEABLE | IORESOURCE_SIZEALIGN;
        __pci_read_base(dev, pci_bar_mem32, res, rom);
    }
}

/**
 * @brief 读取 PCI 桥的 I/O 窗口范围
 *
 * @details 从 IO_BASE/IO_LIMIT 寄存器解出基址与上限，32 位范围类型时再
 *          拼接高 16 位寄存器。粒度默认 4K，桥支持 1K 窗口时改用 1K 掩码
 *          与 0x400 粒度。区间有效（base 不大于 limit）时转换总线地址并
 *          写入 child->resource[0]。
 *
 * @param[in] child 桥下方的子总线
 */
static void pci_read_bridge_io(struct pci_bus *child)
{
    struct pci_dev       *dev = child->self;
    uint8_t               io_base_lo, io_limit_lo;
    uint64_t              io_mask, io_granularity, base, limit;
    struct pci_bus_region region;
    struct resource      *res;

    io_mask        = PCI_IO_RANGE_MASK;
    io_granularity = 0x1000;

    if (dev->io_window_1k) {
        /* Support 1K I/O space granularity */
        io_mask        = PCI_IO_1K_RANGE_MASK;
        io_granularity = 0x400;
    }

    res = child->resource[0];
    pci_read_config_byte(dev, PCI_IO_BASE, &io_base_lo);
    pci_read_config_byte(dev, PCI_IO_LIMIT, &io_limit_lo);
    base  = (io_base_lo & io_mask) << 8;
    limit = (io_limit_lo & io_mask) << 8;

    if ((io_base_lo & PCI_IO_RANGE_TYPE_MASK) == PCI_IO_RANGE_TYPE_32) {
        uint16_t io_base_hi, io_limit_hi;

        pci_read_config_word(dev, PCI_IO_BASE_UPPER16, &io_base_hi);
        pci_read_config_word(dev, PCI_IO_LIMIT_UPPER16, &io_limit_hi);
        base |= ((uint64_t)io_base_hi << 16);
        limit |= ((uint64_t)io_limit_hi << 16);
    }

    if (base <= limit) {
        res->flags   = (io_base_lo & PCI_IO_RANGE_TYPE_MASK) | IORESOURCE_IO;
        region.start = base;
        region.end   = limit + io_granularity - 1;
        pcibios_bus_to_resource(dev->bus, res, &region);
        dev_printk(KERN_DEBUG, &dev->dev, "  bridge window %pR\n", res);
    }
}

/**
 * @brief 读取 PCI 桥的普通内存窗口范围
 *
 * @details 从 MEMORY_BASE/MEMORY_LIMIT 取基址与上限，按 1MB 粒度把
 *          limit 扩展成闭区间，转换到 CPU 资源地址后写入
 *          child->resource[1]。
 *
 * @param[in] child 桥下方的子总线
 */
static void pci_read_bridge_mmio(struct pci_bus *child)
{
    struct pci_dev       *dev = child->self;
    uint16_t              mem_base_lo, mem_limit_lo;
    uint64_t              base, limit;
    struct pci_bus_region region;
    struct resource      *res;

    res = child->resource[1];
    pci_read_config_word(dev, PCI_MEMORY_BASE, &mem_base_lo);
    pci_read_config_word(dev, PCI_MEMORY_LIMIT, &mem_limit_lo);
    base  = ((uint64_t)mem_base_lo & PCI_MEMORY_RANGE_MASK) << 16;
    limit = ((uint64_t)mem_limit_lo & PCI_MEMORY_RANGE_MASK) << 16;

    if (base <= limit) {
        res->flags   = (mem_base_lo & PCI_MEMORY_RANGE_TYPE_MASK) | IORESOURCE_MEM;
        region.start = base;
        region.end   = limit + 0xfffff;
        pcibios_bus_to_resource(dev->bus, res, &region);
        dev_printk(KERN_DEBUG, &dev->dev, "  bridge window %pR\n", res);
    }
}

/**
 * @brief 读取 PCI 桥的预取内存窗口范围
 *
 * @details 解析 PREF_MEMORY_BASE/LIMIT 与可选的 64 位高位寄存器；若高位
 *          基址大于上限（部分桥或固件的默认值）则忽略高位。基址超出
 *          dma_addr_t 可表示范围时放弃该窗口。有效时写入包含
 *          IORESOURCE_PREFETCH（可能还有 IORESOURCE_MEM_64）的
 *          child->resource[2]。
 *
 * @param[in] child 桥下方的子总线
 */
static void pci_read_bridge_mmio_pref(struct pci_bus *child)
{
    struct pci_dev       *dev = child->self;
    uint16_t              mem_base_lo, mem_limit_lo;
    uint64_t              base64, limit64;
    dma_addr_t            base, limit;
    struct pci_bus_region region;
    struct resource      *res;

    res = child->resource[2];
    pci_read_config_word(dev, PCI_PREF_MEMORY_BASE, &mem_base_lo);
    pci_read_config_word(dev, PCI_PREF_MEMORY_LIMIT, &mem_limit_lo);
    base64  = (mem_base_lo & PCI_PREF_RANGE_MASK) << 16;
    limit64 = (mem_limit_lo & PCI_PREF_RANGE_MASK) << 16;

    if ((mem_base_lo & PCI_PREF_RANGE_TYPE_MASK) == PCI_PREF_RANGE_TYPE_64) {
        uint32_t mem_base_hi, mem_limit_hi;

        pci_read_config_dword(dev, PCI_PREF_BASE_UPPER32, &mem_base_hi);
        pci_read_config_dword(dev, PCI_PREF_LIMIT_UPPER32, &mem_limit_hi);

        /*
         * Some bridges set the base > limit by default, and some
         * (broken) BIOSes do not initialize them.  If we find
         * this, just assume they are not being used.
         */
        if (mem_base_hi <= mem_limit_hi) {
            base64 |= (uint64_t)mem_base_hi << 32;
            limit64 |= (uint64_t)mem_limit_hi << 32;
        }
    }

    base  = (dma_addr_t)base64;
    limit = (dma_addr_t)limit64;

    if (base != base64) {
        dev_err(&dev->dev, "can't handle bridge window above 4GB (bus address %#010llx)\n", (uint64_t)base64);
        return;
    }

    if (base <= limit) {
        res->flags = (mem_base_lo & PCI_PREF_RANGE_TYPE_MASK) | IORESOURCE_MEM | IORESOURCE_PREFETCH;

        if (res->flags & PCI_PREF_RANGE_TYPE_64) {
            res->flags |= IORESOURCE_MEM_64;
        }

        region.start = base;
        region.end   = limit + 0xfffff;
        pcibios_bus_to_resource(dev->bus, res, &region);
        dev_printk(KERN_DEBUG, &dev->dev, "  bridge window %pR\n", res);
    }
}

/**
 * @brief 读取桥窗口并把子总线资源绑定到桥设备
 *
 * @details 根总线没有桥窗口，直接返回。否则先清空子总线资源表，把
 *          child->resource[0..2] 指向桥设备的 PCI_BRIDGE_RESOURCES 槽位，
 *          再分别读取 I/O、内存与预取内存窗口。桥为透明（subtractive
 *          decode）时把父总线上的资源也加入子总线资源表。
 *
 * @param[in] child 子总线
 */
void pci_read_bridge_bases(struct pci_bus *child)
{
    struct pci_dev  *dev = child->self;
    struct resource *res;
    int              i;

    if (pci_is_root_bus(child)) { /* It's a host bus, nothing to read */
        return;
    }

    dev_info(&dev->dev, "PCI bridge to %pR%s\n", &child->busn_res, dev->transparent ? " (subtractive decode)" : "");

    pci_bus_remove_resources(child);

    for (i = 0; i < PCI_BRIDGE_RESOURCE_NUM; i++) {
        child->resource[i] = &dev->resource[PCI_BRIDGE_RESOURCES + i];
    }

    pci_read_bridge_io(child);
    pci_read_bridge_mmio(child);
    pci_read_bridge_mmio_pref(child);

    if (dev->transparent) {
        pci_bus_for_each_resource(child->parent, res, i)
        {
            if (res && res->flags) {
                pci_bus_add_resource(child, res, PCI_SUBTRACTIVE_DECODE);
                dev_printk(KERN_DEBUG, &dev->dev, "  bridge window %pR (subtractive decode)\n", res);
            }
        }
    }
}

/**
 * @brief 分配并初始化一条 PCI 总线结构
 *
 * @details 零初始化 pci_bus，初始化 node/children/devices/slots/resources
 *          五个链表，把总线速率置为未知；父总线存在时继承其域号。
 *          本函数只分配内存，不注册设备。
 *
 * @param[in] parent 父总线，可为 NULL
 * @return 新总线；内存分配失败时返回 NULL
 */
static struct pci_bus *pci_alloc_bus(struct pci_bus *parent)
{
    struct pci_bus *b;

    b = kzalloc(sizeof(*b), GFP_KERNEL);

    if (!b) {
        return NULL;
    }

    INIT_LIST_HEAD(&b->node);
    INIT_LIST_HEAD(&b->children);
    INIT_LIST_HEAD(&b->devices);
    INIT_LIST_HEAD(&b->slots);
    INIT_LIST_HEAD(&b->resources);
    b->max_bus_speed = PCI_SPEED_UNKNOWN;
    b->cur_bus_speed = PCI_SPEED_UNKNOWN;
#ifdef CONFIG_PCI_DOMAINS_GENERIC

    if (parent) {
        b->domain_nr = parent->domain_nr;
    }

#endif
    return b;
}

/**
 * @brief 宿主桥设备的析构回调
 *
 * @details 由设备模型在引用计数归零时调用：先执行平台注册的 release_fn，
 *          再释放宿主桥窗口链表与桥结构本身。
 *
 * @param[in] dev 宿主桥内嵌的通用设备
 */
static void pci_release_host_bridge_dev(struct device *dev)
{
    struct pci_host_bridge *bridge = to_pci_host_bridge(dev);

    if (bridge->release_fn) {
        bridge->release_fn(bridge);
    }

    pci_free_resource_list(&bridge->windows);

    kfree(bridge);
}

/**
 * @brief 分配宿主桥结构并绑定根总线
 *
 * @details 零初始化 pci_host_bridge，初始化其窗口链表并记录所属根总线。
 *          设备的初始化与注册由 pci_create_root_bus() 完成。
 *
 * @param[in] b 根总线
 * @return 新的宿主桥；内存分配失败时返回 NULL
 */
static struct pci_host_bridge *pci_alloc_host_bridge(struct pci_bus *b)
{
    struct pci_host_bridge *bridge;

    bridge = kzalloc(sizeof(*bridge), GFP_KERNEL);

    if (!bridge) {
        return NULL;
    }

    INIT_LIST_HEAD(&bridge->windows);
    bridge->bus = b;
    return bridge;
}

static const unsigned char pcix_bus_speed[] = {
    PCI_SPEED_UNKNOWN,         /* 0 */
    PCI_SPEED_66MHz_PCIX,      /* 1 */
    PCI_SPEED_100MHz_PCIX,     /* 2 */
    PCI_SPEED_133MHz_PCIX,     /* 3 */
    PCI_SPEED_UNKNOWN,         /* 4 */
    PCI_SPEED_66MHz_PCIX_ECC,  /* 5 */
    PCI_SPEED_100MHz_PCIX_ECC, /* 6 */
    PCI_SPEED_133MHz_PCIX_ECC, /* 7 */
    PCI_SPEED_UNKNOWN,         /* 8 */
    PCI_SPEED_66MHz_PCIX_266,  /* 9 */
    PCI_SPEED_100MHz_PCIX_266, /* A */
    PCI_SPEED_133MHz_PCIX_266, /* B */
    PCI_SPEED_UNKNOWN,         /* C */
    PCI_SPEED_66MHz_PCIX_533,  /* D */
    PCI_SPEED_100MHz_PCIX_533, /* E */
    PCI_SPEED_133MHz_PCIX_533  /* F */
};

const unsigned char pcie_link_speed[] = {
    PCI_SPEED_UNKNOWN, /* 0 */
    PCIE_SPEED_2_5GT,  /* 1 */
    PCIE_SPEED_5_0GT,  /* 2 */
    PCIE_SPEED_8_0GT,  /* 3 */
    PCI_SPEED_UNKNOWN, /* 4 */
    PCI_SPEED_UNKNOWN, /* 5 */
    PCI_SPEED_UNKNOWN, /* 6 */
    PCI_SPEED_UNKNOWN, /* 7 */
    PCI_SPEED_UNKNOWN, /* 8 */
    PCI_SPEED_UNKNOWN, /* 9 */
    PCI_SPEED_UNKNOWN, /* A */
    PCI_SPEED_UNKNOWN, /* B */
    PCI_SPEED_UNKNOWN, /* C */
    PCI_SPEED_UNKNOWN, /* D */
    PCI_SPEED_UNKNOWN, /* E */
    PCI_SPEED_UNKNOWN  /* F */
};

/**
 * @brief 由链路状态寄存器更新总线的当前速率
 *
 * @details 用 LNKSTA 中的速率编码查 pcie_link_speed 表，结果写入
 *          bus->cur_bus_speed。
 *
 * @param[out] bus     目标总线
 * @param[in]  linksta 链路状态寄存器值
 */
void pcie_update_link_speed(struct pci_bus *bus, uint16_t linksta)
{
    bus->cur_bus_speed = pcie_link_speed[linksta & PCI_EXP_LNKSTA_CLS];
}

EXPORT_SYMBOL_GPL(pcie_update_link_speed);

static unsigned char agp_speeds[] = {AGP_UNKNOWN, AGP_1X, AGP_2X, AGP_4X, AGP_8X};

/**
 * @brief 把 AGP 状态位翻译成总线速率枚举
 *
 * @details 取状态低 3 位的速率档位查 agp_speeds 表；agp3 非 0 时档位整体
 *          后移两档，越界后回落到未知。无任何速率位时同样返回未知。
 *
 * @param[in] agp3    非 0 表示 AGP 3.0 模式
 * @param[in] agpstat AGP 状态或命令寄存器的速率位
 * @return 对应的 pci_bus_speed 枚举值
 */
static enum pci_bus_speed agp_speed(int agp3, int agpstat)
{
    int index = 0;

    if (agpstat & 4) {
        index = 3;
    } else if (agpstat & 2) {
        index = 2;
    } else if (agpstat & 1) {
        index = 1;
    } else {
        goto out;
    }

    if (agp3) {
        index += 2;

        if (index == 5) {
            index = 0;
        }
    }

out:
    return agp_speeds[index];
}

/**
 * @brief 探测桥的总线最大速率与当前速率
 *
 * @details 依次尝试 AGP、PCI-X 与 PCIe：AGP 读取状态与命令寄存器分别得到
 *          最大与当前速率；PCI-X 由桥状态寄存器判定最高档位与当前频率；
 *          PCIe 读取 LNKCAP 与 LNKSTA。命中 PCI-X 后直接返回。
 *
 * @param[in,out] bus 子总线，速率字段在此填写
 */
static void pci_set_bus_speed(struct pci_bus *bus)
{
    struct pci_dev *bridge = bus->self;
    int             pos;

    pos = pci_find_capability(bridge, PCI_CAP_ID_AGP);

    if (!pos) {
        pos = pci_find_capability(bridge, PCI_CAP_ID_AGP3);
    }

    if (pos) {
        uint32_t agpstat, agpcmd;

        pci_read_config_dword(bridge, pos + PCI_AGP_STATUS, &agpstat);
        bus->max_bus_speed = agp_speed(agpstat & 8, agpstat & 7);

        pci_read_config_dword(bridge, pos + PCI_AGP_COMMAND, &agpcmd);
        bus->cur_bus_speed = agp_speed(agpstat & 8, agpcmd & 7);
    }

    pos = pci_find_capability(bridge, PCI_CAP_ID_PCIX);

    if (pos) {
        uint16_t           status;
        enum pci_bus_speed max;

        pci_read_config_word(bridge, pos + PCI_X_BRIDGE_SSTATUS, &status);

        if (status & PCI_X_SSTATUS_533MHZ) {
            max = PCI_SPEED_133MHz_PCIX_533;
        } else if (status & PCI_X_SSTATUS_266MHZ) {
            max = PCI_SPEED_133MHz_PCIX_266;
        } else if (status & PCI_X_SSTATUS_133MHZ) {
            if ((status & PCI_X_SSTATUS_VERS) == PCI_X_SSTATUS_V2) {
                max = PCI_SPEED_133MHz_PCIX_ECC;
            } else {
                max = PCI_SPEED_133MHz_PCIX;
            }
        } else {
            max = PCI_SPEED_66MHz_PCIX;
        }

        bus->max_bus_speed = max;
        bus->cur_bus_speed = pcix_bus_speed[(status & PCI_X_SSTATUS_FREQ) >> 6];

        return;
    }

    if (pci_is_pcie(bridge)) {
        uint32_t linkcap;
        uint16_t linksta;

        pcie_capability_read_dword(bridge, PCI_EXP_LNKCAP, &linkcap);
        bus->max_bus_speed = pcie_link_speed[linkcap & PCI_EXP_LNKCAP_SLS];

        pcie_capability_read_word(bridge, PCI_EXP_LNKSTA, &linksta);
        pcie_update_link_speed(bus, linksta);
    }
}

/**
 * @brief 分配子总线并完成设备注册
 *
 * @details 继承父总线的操作表、sysdata 与总线标志，设置设备类与
 *          “域号:总线号”名称后初始化设备，并设置总线号、primary 与
 *          busn_res。存在桥设备时记录 child->self/bridge、增加桥的引用、
 *          同步设备树节点并探测总线速率，同时把桥的三个窗口资源绑定到
 *          child->resource；最后注册总线设备并调用平台钩子与 legacy 文件
 *          创建。
 *
 * @param[in] parent 父总线
 * @param[in] bridge 桥设备，根总线为 NULL
 * @param[in] busnr  子总线号
 * @return 注册完成的子总线；失败时返回 NULL
 */
static struct pci_bus *pci_alloc_child_bus(struct pci_bus *parent, struct pci_dev *bridge, int busnr)
{
    struct pci_bus *child;
    int             i;
    int             ret;

    /*
     * Allocate a new bus, and inherit stuff from the parent..
     */
    child = pci_alloc_bus(parent);

    if (!child) {
        return NULL;
    }

    child->parent = parent;
    child->ops    = parent->ops;
#if 0
    child->msi = parent->msi;
#endif
    child->sysdata   = parent->sysdata;
    child->bus_flags = parent->bus_flags;

    /* initialize some portions of the bus device, but don't register it
     * now as the parent is not properly set up yet.
     */
    child->dev.class = &pcibus_class;
    dev_set_name(&child->dev, "%04x:%02x", pci_domain_nr(child), busnr);
    device_initialize(&child->dev);

    /*
     * Set up the primary, secondary and subordinate
     * bus numbers.
     */
    child->number = child->busn_res.start = busnr;
    child->primary                        = parent->busn_res.start;
    child->busn_res.end                   = 0xff;

    if (!bridge) {
        child->dev.parent = parent->bridge;
        goto add_dev;
    }

    child->self = bridge;
    get_device(&bridge->dev);
    child->bridge     = &bridge->dev;
    child->dev.parent = child->bridge;
    pci_set_bus_of_node(child);
    pci_set_bus_speed(child);

    /* Set up default resource pointers and names.. */
    for (i = 0; i < PCI_BRIDGE_RESOURCE_NUM; i++) {
        child->resource[i]       = &bridge->resource[PCI_BRIDGE_RESOURCES + i];
        child->resource[i]->name = child->name;
    }

    bridge->subordinate = child;

add_dev:
    ret = device_register(&child->dev);
    WARN_ON(ret < 0);

    pcibios_add_bus(child);

    /* Create legacy_io and legacy_mem files for this bus */
    pci_create_legacy_files(child);

    return child;
}

/**
 * @brief 新建子总线并挂到父总线链表尾部
 *
 * @details 调用 pci_alloc_child_bus() 完成分配与注册，成功后持有
 *          pci_bus_sem 写锁把子总线加入 parent->children。
 *
 * @param[in] parent 父总线
 * @param[in] dev    桥设备，可为 NULL
 * @param[in] busnr  子总线号
 * @return 新子总线；失败时返回 NULL
 */
struct pci_bus *pci_add_new_bus(struct pci_bus *parent, struct pci_dev *dev, int busnr)
{
    struct pci_bus *child;

    child = pci_alloc_child_bus(parent, dev, busnr);

    if (child) {
        down_write(&pci_bus_sem);
        list_add_tail(&child->node, &parent->children);
        up_write(&pci_bus_sem);
    }

    return child;
}

EXPORT_SYMBOL(pci_add_new_bus);

/**
 * @brief 为根端口打开配置请求重试状态可见性
 *
 * @details 仅在编译 CONFIG_PCIEASPM 时生效：读取根端口能力寄存器，支持
 *          CRS Software Visibility 时在根控制寄存器中置位，使上游能感知
 *          下游设备尚未就绪的重试状态。
 *
 * @param[in,out] pdev 待配置的 PCI 设备
 */
static void pci_enable_crs(struct pci_dev *pdev)
{
#ifdef CONFIG_PCIEASPM
    uint16_t root_cap = 0;

    /* Enable CRS Software Visibility if supported */
    pcie_capability_read_word(pdev, PCI_EXP_RTCAP, &root_cap);

    if (root_cap & PCI_EXP_RTCAP_CRSVIS) {
        pcie_capability_set_word(pdev, PCI_EXP_RTCTL, PCI_EXP_RTCTL_CRSSVE);
    }

#endif
}

/**
 * @brief 扫描桥后方总线并在必要时重新编号
 *
 * @details 读取 primary/secondary/subordinate 三个总线号并校验配置是否
 *          合理；探测期间临时关闭 Master Abort 模式以免误报总线错误。
 *          固件已配置且无需重新分配时，第一遍直接复用现有总线号并扫描
 *          子总线；否则在第二遍分配新的总线区间、一次性写回三个总线号，
 *          CardBus 桥额外预留若干总线号。最后更新 busn 资源、修正子总线
 *          名称并回写桥控制寄存器。
 *
 * @param[in] bus  桥所在的总线
 * @param[in] dev  桥设备
 * @param[in] max  当前已用的最大总线号
 * @param[in] pass 扫描轮次，0 为第一遍，1 为第二遍
 * @return 扫描结束后已用的最大总线号
 */
int pci_scan_bridge(struct pci_bus *bus, struct pci_dev *dev, int max, int pass)
{
    struct pci_bus *child;
    int             is_cardbus = (dev->hdr_type == PCI_HEADER_TYPE_CARDBUS);
    uint32_t        buses, i, j = 0;
    uint16_t        bctl;
    uint8_t         primary, secondary, subordinate;
    int             broken = 0;

    pci_read_config_dword(dev, PCI_PRIMARY_BUS, &buses);
    primary     = buses & 0xFF;
    secondary   = (buses >> 8) & 0xFF;
    subordinate = (buses >> 16) & 0xFF;

    dev_dbg(&dev->dev, "scanning [bus %02x-%02x] behind bridge, pass %d\n", secondary, subordinate, pass);

    if (!primary && (primary != bus->number) && secondary && subordinate) {
        dev_warn(&dev->dev, "Primary bus is hard wired to 0\n");
        primary = bus->number;
    }

    /* Check if setup is sensible at all */
    if (!pass && (primary != bus->number || secondary <= bus->number || secondary > subordinate)) {
        dev_info(&dev->dev, "bridge configuration invalid ([bus %02x-%02x]), reconfiguring\n", secondary, subordinate);
        broken = 1;
    }

    /* Disable MasterAbortMode during probing to avoid reporting
       of bus errors (in some architectures) */
    pci_read_config_word(dev, PCI_BRIDGE_CONTROL, &bctl);
    pci_write_config_word(dev, PCI_BRIDGE_CONTROL, bctl & ~PCI_BRIDGE_CTL_MASTER_ABORT);

    pci_enable_crs(dev);

    if ((secondary || subordinate) && !pcibios_assign_all_busses() && !is_cardbus && !broken) {
        uint32_t cmax;

        /*
         * Bus already configured by firmware, process it in the first
         * pass and just note the configuration.
         */
        if (pass) {
            goto out;
        }

        /*
         * The bus might already exist for two reasons: Either we are
         * rescanning the bus or the bus is reachable through more than
         * one bridge. The second case can happen with the i450NX
         * chipset.
         */
        child = pci_find_bus(pci_domain_nr(bus), secondary);

        if (!child) {
            child = pci_add_new_bus(bus, dev, secondary);

            if (!child) {
                goto out;
            }

            child->primary = primary;
            pci_bus_insert_busn_res(child, secondary, subordinate);
            child->bridge_ctl = bctl;
        }

        cmax = pci_scan_child_bus(child);

        if (cmax > subordinate) {
            dev_warn(&dev->dev, "bridge has subordinate %02x but max busn %02x\n", subordinate, cmax);
        }

        /* subordinate should equal child->busn_res.end */
        if (subordinate > max) {
            max = subordinate;
        }
    } else {
        /*
         * We need to assign a number to this bus which we always
         * do in the second pass.
         */
        if (!pass) {
            if (pcibios_assign_all_busses() || broken || is_cardbus) {
                /* Temporarily disable forwarding of the
                   configuration cycles on all bridges in
                   this bus segment to avoid possible
                   conflicts in the second pass between two
                   bridges programmed with overlapping
                   bus ranges. */
                pci_write_config_dword(dev, PCI_PRIMARY_BUS, buses & ~0xffffff);
            }

            goto out;
        }

        /* Clear errors */
        pci_write_config_word(dev, PCI_STATUS, 0xffff);

        /* Prevent assigning a bus number that already exists.
         * This can happen when a bridge is hot-plugged, so in
         * this case we only re-scan this bus. */
        child = pci_find_bus(pci_domain_nr(bus), max + 1);

        if (!child) {
            child = pci_add_new_bus(bus, dev, max + 1);

            if (!child) {
                goto out;
            }

            pci_bus_insert_busn_res(child, max + 1, 0xff);
        }

        max++;
        buses = (buses & 0xff000000) | ((uint32_t)(child->primary) << 0) | ((uint32_t)(child->busn_res.start) << 8) |
                ((uint32_t)(child->busn_res.end) << 16);

        /*
         * yenta.c forces a secondary latency timer of 176.
         * Copy that behaviour here.
         */
        if (is_cardbus) {
            buses &= ~0xff000000;
            buses |= CARDBUS_LATENCY_TIMER << 24;
        }

        /*
         * We need to blast all three values with a single write.
         */
        pci_write_config_dword(dev, PCI_PRIMARY_BUS, buses);

        if (!is_cardbus) {
            child->bridge_ctl = bctl;
            max               = pci_scan_child_bus(child);
        } else {
            /*
             * For CardBus bridges, we leave 4 bus numbers
             * as cards with a PCI-to-PCI bridge can be
             * inserted later.
             */
            for (i = 0; i < CARDBUS_RESERVE_BUSNR; i++) {
                struct pci_bus *parent = bus;

                if (pci_find_bus(pci_domain_nr(bus), max + i + 1)) {
                    break;
                }

                while (parent->parent) {
                    if ((!pcibios_assign_all_busses()) && (parent->busn_res.end > max) && (parent->busn_res.end <= max + i)) {
                        j = 1;
                    }

                    parent = parent->parent;
                }

                if (j) {
                    /*
                     * Often, there are two cardbus bridges
                     * -- try to leave one valid bus number
                     * for each one.
                     */
                    i /= 2;
                    break;
                }
            }

            max += i;
        }

        /*
         * Set the subordinate bus number to its real value.
         */
        pci_bus_update_busn_res_end(child, max);
        pci_write_config_byte(dev, PCI_SUBORDINATE_BUS, max);
    }

    sprintf(child->name, (is_cardbus ? "PCI CardBus %04x:%02x" : "PCI Bus %04x:%02x"), pci_domain_nr(bus), child->number);

    /* Has only triggered on CardBus, fixup is in yenta_socket */
    while (bus->parent) {
        if ((child->busn_res.end > bus->busn_res.end) || (child->number > bus->busn_res.end) || (child->number < bus->number) ||
            (child->busn_res.end < bus->number)) {
            dev_info(
                &child->dev, "%pR %s hidden behind%s bridge %s %pR\n", &child->busn_res,
                (bus->number > child->busn_res.end && bus->busn_res.end < child->number) ? "wholly" : "partially",
                bus->self->transparent ? " transparent" : "", dev_name(&bus->dev), &bus->busn_res);
        }

        bus = bus->parent;
    }

out:
    pci_write_config_word(dev, PCI_BRIDGE_CONTROL, bctl);

    return max;
}

EXPORT_SYMBOL(pci_scan_bridge);

/**
 * @brief 读取设备的中断引脚与中断线
 *
 * @details 先读 PCI_INTERRUPT_PIN 存入 dev->pin；引脚非 0 时再读
 *          PCI_INTERRUPT_LINE 作为 dev->irq，否则 dev->irq 直接置 0。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void pci_read_irq(struct pci_dev *dev)
{
    unsigned char irq;

    pci_read_config_byte(dev, PCI_INTERRUPT_PIN, &irq);
    dev->pin = irq;

    if (irq) {
        pci_read_config_byte(dev, PCI_INTERRUPT_LINE, &irq);
    }

    dev->irq = irq;
}

/**
 * @brief 记录设备的 PCIe 能力位置、标志与最大负载
 *
 * @details 查找 PCI_CAP_ID_EXP 能力，不存在时直接返回；命中后保存能力
 *          偏移与 PCI_EXP_FLAGS 原值，并从 DEVCAP 的低 3 位取出设备支持
 *          的最大负载尺寸。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
void set_pcie_port_type(struct pci_dev *pdev)
{
    int      pos;
    uint16_t reg16;

    pos = pci_find_capability(pdev, PCI_CAP_ID_EXP);

    if (!pos) {
        return;
    }

    pdev->pcie_cap = pos;
    pci_read_config_word(pdev, pos + PCI_EXP_FLAGS, &reg16);
    pdev->pcie_flags_reg = reg16;
    pci_read_config_word(pdev, pos + PCI_EXP_DEVCAP, &reg16);
    pdev->pcie_mpss = reg16 & PCI_EXP_DEVCAP_PAYLOAD;
}

/**
 * @brief 标记支持热插拔的 PCIe 桥
 *
 * @details 读取槽位能力寄存器，HPC 位非 0 时把设备标记为热插拔桥。
 *
 * @param[in,out] pdev 目标 PCI 设备
 */
void set_pcie_hotplug_bridge(struct pci_dev *pdev)
{
    uint32_t reg32;

    pcie_capability_read_dword(pdev, PCI_EXP_SLTCAP, &reg32);

    if (reg32 & PCI_EXP_SLTCAP_HPC) {
        pdev->is_hotplug_bridge = 1;
    }
}

/**
 * @brief 判断扩展配置空间是否只是标准配置空间的别名
 *
 * @details 部分 PCIe 转 PCI 桥在转发配置请求时直接丢弃扩展寄存器地址，
 *          使 256 字节之后的空间重复映射标准配置头部。函数以
 *          PCI_VENDOR_ID 的值为参照，逐 256 字节比较扩展空间中各别名槽
 *          的第一个双字，全部相同即判定为别名，从而避免误用虚假的 4K
 *          配置空间。
 *
 * @param[in] dev 目标 PCI 设备
 * @return 扩展配置空间是别名时返回 true，否则返回 false
 *
 * @note 仅在 CONFIG_PCI_QUIRKS 下真正执行检测，否则恒返回 false。
 */
static bool pci_ext_cfg_is_aliased(struct pci_dev *dev)
{
#ifdef CONFIG_PCI_QUIRKS
    int      pos;
    uint32_t header, tmp;

    pci_read_config_dword(dev, PCI_VENDOR_ID, &header);

    for (pos = PCI_CFG_SPACE_SIZE; pos < PCI_CFG_SPACE_EXP_SIZE; pos += PCI_CFG_SPACE_SIZE) {
        if (pci_read_config_dword(dev, pos, &tmp) != PCIBIOS_SUCCESSFUL || header != tmp) {
            return false;
        }
    }

    return true;
#else
    return false;
#endif
}

/**
 * @brief 探测设备是否可访问扩展配置空间
 *
 * @details 尝试读取偏移 0x100 处的双字：读取失败、读回全 1 或检测到扩展
 *          空间只是标准空间的别名时，判定只能使用 256 字节配置空间；
 *          否则返回 4096 字节。
 *
 * @param[in] dev 目标 PCI 设备
 * @return 可用的配置空间字节数
 */
static int pci_cfg_space_size_ext(struct pci_dev *dev)
{
    uint32_t status;
    int      pos = PCI_CFG_SPACE_SIZE;

    if (pci_read_config_dword(dev, pos, &status) != PCIBIOS_SUCCESSFUL) {
        goto fail;
    }

    if (status == 0xffffffff || pci_ext_cfg_is_aliased(dev)) {
        goto fail;
    }

    return PCI_CFG_SPACE_EXP_SIZE;

fail:
    return PCI_CFG_SPACE_SIZE;
}

/**
 * @brief 计算 PCI 设备的配置空间大小
 *
 * @details 宿主桥类设备直接探测扩展配置空间；非 PCIe 设备需具备 PCI-X
 *          能力且状态寄存器支持 266MHz 或 533MHz 模式才继续探测，否则按
 *          256 字节处理；其余设备交由 pci_cfg_space_size_ext() 判定。
 *
 * @param[in] dev 目标 PCI 设备（需已填好 class）
 * @return 256 或 4096
 */
int pci_cfg_space_size(struct pci_dev *dev)
{
    int      pos;
    uint32_t status;
    uint16_t class;

    class = dev->class >> 8;

    if (class == PCI_CLASS_BRIDGE_HOST) {
        return pci_cfg_space_size_ext(dev);
    }

    if (!pci_is_pcie(dev)) {
        pos = pci_find_capability(dev, PCI_CAP_ID_PCIX);

        if (!pos) {
            goto fail;
        }

        pci_read_config_dword(dev, pos + PCI_X_STATUS, &status);

        if (!(status & (PCI_X_STATUS_266MHZ | PCI_X_STATUS_533MHZ))) {
            goto fail;
        }
    }

    return pci_cfg_space_size_ext(dev);

fail:
    return PCI_CFG_SPACE_SIZE;
}

#define LEGACY_IO_RESOURCE (IORESOURCE_IO | IORESOURCE_PCI_FIXED)

/**
 * @brief 读取设备头部信息并完成基础初始化
 *
 * @details 读取头部类型并填充 sysdata、父设备、总线、多功能标记与初始
 *          通道状态，随后读取 class/revision、配置空间大小并执行 early
 *          fixup。按普通、PCI 桥、CardBus 三种头部类型分别读取中断、BAR
 *          与子系统 ID 等信息；普通设备遇到 IDE 类且编程接口为 legacy
 *          模式时，按规范补齐固定 I/O 资源。头部类型与 class 不匹配时把
 *          class 改写为未定义并继续，未知头部类型则报错退出。
 *
 * @param[in,out] dev 已分配但尚未填充的 PCI 设备
 * @return 成功返回 0；读取头部失败或头部类型未知时返回 -EIO
 */
int pci_setup_device(struct pci_dev *dev)
{
    uint32_t class;
    uint8_t               hdr_type;
    struct pci_slot      *slot;
    int                   pos = 0;
    struct pci_bus_region region;
    struct resource      *res;

    if (pci_read_config_byte(dev, PCI_HEADER_TYPE, &hdr_type)) {
        return -EIO;
    }

    dev->sysdata       = dev->bus->sysdata;
    dev->dev.parent    = dev->bus->bridge;
    dev->dev.bus       = &pci_bus_type;
    dev->hdr_type      = hdr_type & 0x7f;
    dev->multifunction = !!(hdr_type & 0x80);
    dev->error_state   = pci_channel_io_normal;
    set_pcie_port_type(dev);

    list_for_each_entry(slot, &dev->bus->slots, list) if (PCI_SLOT(dev->devfn) == slot->number) dev->slot = slot;

    /* Assume 32-bit PCI; let 64-bit PCI cards (which are far rarer)
       set this higher, assuming the system even supports it.  */
    dev->dma_mask                                                                                         = 0xffffffff;

    dev_set_name(&dev->dev, "%04x:%02x:%02x.%d", pci_domain_nr(dev->bus), dev->bus->number, PCI_SLOT(dev->devfn), PCI_FUNC(dev->devfn));

    pci_read_config_dword(dev, PCI_CLASS_REVISION, &class);
    dev->revision = class & 0xff;
    dev->class    = class >> 8; /* upper 3 bytes */

    dev_printk(KERN_DEBUG, &dev->dev, "[%04x:%04x] type %02x class %#08x\n", dev->vendor, dev->devid, dev->hdr_type, dev->class);

    /* need to have dev->class ready */
    dev->cfg_size = pci_cfg_space_size(dev);

#ifdef CONFIG_PCI_PM
    /* "Unknown power state" */
    dev->current_state = PCI_UNKNOWN;
#endif

    /* Early fixups, before probing the BARs */
    pci_fixup_device(pci_fixup_early, dev);
    /* device class may be changed after fixup */
    class = dev->class >> 8;

    switch (dev->hdr_type) {         /* header type */
        case PCI_HEADER_TYPE_NORMAL: /* standard header */
            if (class == PCI_CLASS_BRIDGE_PCI) {
                goto bad;
            }

            pci_read_irq(dev);
            pci_read_bases(dev, 6, PCI_ROM_ADDRESS);
            pci_read_config_word(dev, PCI_SUBSYSTEM_VENDOR_ID, &dev->subsystem_vendor);
            pci_read_config_word(dev, PCI_SUBSYSTEM_ID, &dev->subsystem_device);

            /*
             * Do the ugly legacy mode stuff here rather than broken chip
             * quirk code. Legacy mode ATA controllers have fixed
             * addresses. These are not always echoed in BAR0-3, and
             * BAR0-3 in a few cases contain junk!
             */
            if (class == PCI_CLASS_STORAGE_IDE) {
                uint8_t progif;
                pci_read_config_byte(dev, PCI_CLASS_PROG, &progif);

                if ((progif & 1) == 0) {
                    region.start = 0x1F0;
                    region.end   = 0x1F7;
                    res          = &dev->resource[0];
                    res->flags   = LEGACY_IO_RESOURCE;
                    pcibios_bus_to_resource(dev->bus, res, &region);
                    dev_dbg(&dev->dev, "legacy IDE quirk: reg 0x10: %pR\n", res);
                    region.start = 0x3F6;
                    region.end   = 0x3F6;
                    res          = &dev->resource[1];
                    res->flags   = LEGACY_IO_RESOURCE;
                    pcibios_bus_to_resource(dev->bus, res, &region);
                    dev_dbg(&dev->dev, "legacy IDE quirk: reg 0x14: %pR\n", res);
                }

                if ((progif & 4) == 0) {
                    region.start = 0x170;
                    region.end   = 0x177;
                    res          = &dev->resource[2];
                    res->flags   = LEGACY_IO_RESOURCE;
                    pcibios_bus_to_resource(dev->bus, res, &region);
                    dev_dbg(&dev->dev, "legacy IDE quirk: reg 0x18: %pR\n", res);
                    region.start = 0x376;
                    region.end   = 0x376;
                    res          = &dev->resource[3];
                    res->flags   = LEGACY_IO_RESOURCE;
                    pcibios_bus_to_resource(dev->bus, res, &region);
                    dev_dbg(&dev->dev, "legacy IDE quirk: reg 0x1c: %pR\n", res);
                }
            }

            break;

        case PCI_HEADER_TYPE_BRIDGE: /* bridge header */
            if (class != PCI_CLASS_BRIDGE_PCI) {
                goto bad;
            }

            /* The PCI-to-PCI bridge spec requires that subtractive
               decoding (i.e. transparent) bridge must have programming
               interface code of 0x01. */
            pci_read_irq(dev);
            dev->transparent = ((dev->class & 0xff) == 1);
            pci_read_bases(dev, 2, PCI_ROM_ADDRESS1);
            set_pcie_hotplug_bridge(dev);
            pos = pci_find_capability(dev, PCI_CAP_ID_SSVID);

            if (pos) {
                pci_read_config_word(dev, pos + PCI_SSVID_VENDOR_ID, &dev->subsystem_vendor);
                pci_read_config_word(dev, pos + PCI_SSVID_DEVICE_ID, &dev->subsystem_device);
            }

            break;

        case PCI_HEADER_TYPE_CARDBUS: /* CardBus bridge header */
            if (class != PCI_CLASS_BRIDGE_CARDBUS) {
                goto bad;
            }

            pci_read_irq(dev);
            pci_read_bases(dev, 1, 0);
            pci_read_config_word(dev, PCI_CB_SUBSYSTEM_VENDOR_ID, &dev->subsystem_vendor);
            pci_read_config_word(dev, PCI_CB_SUBSYSTEM_ID, &dev->subsystem_device);
            break;

        default: /* unknown header */
            dev_err(&dev->dev, "unknown header type %02x, ignoring device\n", dev->hdr_type);
            return -EIO;

        bad:
            dev_err(&dev->dev, "ignoring class %#08x (doesn't match header type %02x)\n", dev->class, dev->hdr_type);
            dev->class = PCI_CLASS_NOT_DEFINED;
    }

    /* We found a fine healthy device, go go go... */
    return 0;
}

#if 0
static struct hpp_type0 pci_default_type0 = {
    .revision = 1,
    .cache_line_size = 8,
    .latency_timer = 0x40,
    .enable_serr = 0,
    .enable_perr = 0,
};

/**
 * @brief 按 _HPX type0 参数配置传统 PCI 设置
 *
 * @details 参数为空或版本高于 1 时改用内置默认值。写入 cache line size 与
 *          latency timer，并按需在命令寄存器中打开 SERR 与奇偶校验；设备
 *          为 PCI 桥时同步配置 secondary latency timer 与桥控制寄存器。
 *
 * @param[in,out] dev 目标 PCI 设备
 * @param[in]     hpp type0 参数，NULL 表示使用默认值
 */
static void program_hpp_type0(struct pci_dev *dev, struct hpp_type0 *hpp)
{
    uint16_t pci_cmd, pci_bctl;

    if (!hpp)
        hpp = &pci_default_type0;

    if (hpp->revision > 1) {
        dev_warn(&dev->dev,
                 "PCI settings rev %d not supported; using defaults\n",
                 hpp->revision);
        hpp = &pci_default_type0;
    }

    pci_write_config_byte(dev, PCI_CACHE_LINE_SIZE, hpp->cache_line_size);
    pci_write_config_byte(dev, PCI_LATENCY_TIMER, hpp->latency_timer);
    pci_read_config_word(dev, PCI_COMMAND, &pci_cmd);

    if (hpp->enable_serr)
        pci_cmd |= PCI_COMMAND_SERR;

    if (hpp->enable_perr)
        pci_cmd |= PCI_COMMAND_PARITY;

    pci_write_config_word(dev, PCI_COMMAND, pci_cmd);

    /* Program bridge control value */
    if ((dev->class >> 8) == PCI_CLASS_BRIDGE_PCI) {
        pci_write_config_byte(dev, PCI_SEC_LATENCY_TIMER,
                              hpp->latency_timer);
        pci_read_config_word(dev, PCI_BRIDGE_CONTROL, &pci_bctl);

        if (hpp->enable_serr)
            pci_bctl |= PCI_BRIDGE_CTL_SERR;

        if (hpp->enable_perr)
            pci_bctl |= PCI_BRIDGE_CTL_PARITY;

        pci_write_config_word(dev, PCI_BRIDGE_CONTROL, pci_bctl);
    }
}

/**
 * @brief 处理 _HPX type1 参数
 *
 * @details 当前实现不支持 PCI-X 设置，仅在提供参数时打印一条告警。
 *
 * @param[in] dev 目标 PCI 设备（未使用）
 * @param[in] hpp type1 参数
 */
static void program_hpp_type1(struct pci_dev *dev, struct hpp_type1 *hpp)
{
    if (hpp)
        dev_warn(&dev->dev, "PCI-X settings not supported\n");
}

/**
 * @brief 按 _HPX type2 参数配置 PCIe 寄存器
 *
 * @details 强制保留 MPS 与 MRRS 位不受参数影响，以免与平台整体配置冲突；
 *          随后以“清除掩码 + 置位掩码”的方式改写设备控制寄存器，设备
 *          具备链路控制寄存器时一并改写。若设备带 AER 扩展能力，再按参数
 *          改写不可纠正错误掩码与严重级别、可纠正错误掩码以及高级错误
 *          能力寄存器。
 *
 * @param[in,out] dev 目标 PCI 设备
 * @param[in]     hpp type2 参数，NULL 时立即返回
 */
static void program_hpp_type2(struct pci_dev *dev, struct hpp_type2 *hpp)
{
    int pos;
    uint32_t reg32;

    if (!hpp)
        return;

    if (hpp->revision > 1) {
        dev_warn(&dev->dev, "PCIe settings rev %d not supported\n",
                 hpp->revision);
        return;
    }

    /*
     * Don't allow _HPX to change MPS or MRRS settings.  We manage
     * those to make sure they're consistent with the rest of the
     * platform.
     */
    hpp->pci_exp_devctl_and |= PCI_EXP_DEVCTL_PAYLOAD |
                               PCI_EXP_DEVCTL_READRQ;
    hpp->pci_exp_devctl_or &= ~(PCI_EXP_DEVCTL_PAYLOAD |
                                PCI_EXP_DEVCTL_READRQ);

    /* Initialize Device Control Register */
    pcie_capability_clear_and_set_word(dev, PCI_EXP_DEVCTL,
                                       ~hpp->pci_exp_devctl_and, hpp->pci_exp_devctl_or);

    /* Initialize Link Control Register */
    if (pcie_cap_has_lnkctl(dev))
        pcie_capability_clear_and_set_word(dev, PCI_EXP_LNKCTL,
                                           ~hpp->pci_exp_lnkctl_and, hpp->pci_exp_lnkctl_or);

    /* Find Advanced Error Reporting Enhanced Capability */
    pos = pci_find_ext_capability(dev, PCI_EXT_CAP_ID_ERR);

    if (!pos)
        return;

    /* Initialize Uncorrectable Error Mask Register */
    pci_read_config_dword(dev, pos + PCI_ERR_UNCOR_MASK, &reg32);
    reg32 = (reg32 & hpp->unc_err_mask_and) | hpp->unc_err_mask_or;
    pci_write_config_dword(dev, pos + PCI_ERR_UNCOR_MASK, reg32);

    /* Initialize Uncorrectable Error Severity Register */
    pci_read_config_dword(dev, pos + PCI_ERR_UNCOR_SEVER, &reg32);
    reg32 = (reg32 & hpp->unc_err_sever_and) | hpp->unc_err_sever_or;
    pci_write_config_dword(dev, pos + PCI_ERR_UNCOR_SEVER, reg32);

    /* Initialize Correctable Error Mask Register */
    pci_read_config_dword(dev, pos + PCI_ERR_COR_MASK, &reg32);
    reg32 = (reg32 & hpp->cor_err_mask_and) | hpp->cor_err_mask_or;
    pci_write_config_dword(dev, pos + PCI_ERR_COR_MASK, reg32);

    /* Initialize Advanced Error Capabilities and Control Register */
    pci_read_config_dword(dev, pos + PCI_ERR_CAP, &reg32);
    reg32 = (reg32 & hpp->adv_err_cap_and) | hpp->adv_err_cap_or;
    pci_write_config_dword(dev, pos + PCI_ERR_CAP, reg32);

    /*
     * FIXME: The following two registers are not supported yet.
     *
     *   o Secondary Uncorrectable Error Severity Register
     *   o Secondary Uncorrectable Error Mask Register
     */
}
#endif

/**
 * @brief 按平台提供的 _HPX 参数配置设备
 *
 * @details 仅在 CONFIG_PCI_HOTPLUG 下有效：取回平台的 hotplug 参数后依次
 *          应用 type2、type1、type0 三类设置；取参失败时不做任何配置。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void pci_configure_device(struct pci_dev *dev)
{
#ifdef CONFIG_PCI_HOTPLUG
    struct hotplug_params hpp;
    int                   ret;

    memset(&hpp, 0, sizeof(hpp));
    ret = pci_get_hp_params(dev, &hpp);

    if (ret) {
        return;
    }

    program_hpp_type2(dev, hpp.t2);
    program_hpp_type1(dev, hpp.t1);
    program_hpp_type0(dev, hpp.t0);
#endif
}

/**
 * @brief 释放设备能力相关的附属资源
 *
 * @details 依次释放 VPD、SR-IOV 与能力保存缓冲区，在 pci_release_dev()
 *          中于设备结构释放前调用。
 *
 * @param[in] dev 目标 PCI 设备
 */
static void pci_release_capabilities(struct pci_dev *dev)
{
    pci_vpd_release(dev);
    pci_iov_release(dev);
    pci_free_cap_save_buffers(dev);
}

/**
 * @brief PCI 设备的析构回调
 *
 * @details 设备引用计数归零时由设备模型调用：释放能力相关资源、设备树
 *          节点与平台侧资源，归还所属总线的引用，最后释放 driver_override
 *          字符串与 pci_dev 本身。
 *
 * @param[in] dev 内嵌的通用设备
 */
static void pci_release_dev(struct device *dev)
{
    struct pci_dev *pci_dev;

    pci_dev = to_pci_dev(dev);
    pci_release_capabilities(pci_dev);
    pci_release_of_node(pci_dev);
    pcibios_release_device(pci_dev);
    pci_bus_put(pci_dev->bus);
    kfree(pci_dev->driver_override);
    kfree(pci_dev);
}

/**
 * @brief 分配 PCI 设备结构并绑定总线
 *
 * @details 零初始化 pci_dev，初始化 bus_list 与内嵌设备模型对象，并增加
 *          所属总线的引用。设备尚未加入总线链表。
 *
 * @param[in] bus 设备所在总线
 * @return 新设备；内存分配失败时返回 NULL
 */
struct pci_dev *pci_alloc_dev(struct pci_bus *bus)
{
    struct pci_dev *dev;

    dev = kzalloc(sizeof(struct pci_dev), GFP_KERNEL);

    if (!dev) {
        return NULL;
    }

    INIT_LIST_HEAD(&dev->bus_list);

    device_initialize(&dev->dev);

#if 0
    dev->dev.type = &pci_dev_type;
#endif
    dev->bus = pci_bus_get(bus);

    return dev;
}

EXPORT_SYMBOL(pci_alloc_dev);

/**
 * @brief 读取指定槽位的厂商/设备 ID 并处理重试状态
 *
 * @details 先用配置读取出首双字，全 0、全 1 以及常见空槽返回值的组合都
 *          视为无设备。若厂商 ID 为 0x0001（配置请求重试状态），在
 *          crs_timeout 允许范围内按指数退避轮询，超时或不再允许重试时
 *          返回失败。
 *
 * @param[in]  bus         目标总线
 * @param[in]  devfn       设备/功能号
 * @param[out] l           读出的首双字（厂商 ID 在低 16 位）
 * @param[in]  crs_timeout 重试等待上限（毫秒），0 表示不重试
 * @return 读到有效设备返回 true，否则返回 false
 */
bool pci_bus_read_dev_vendor_id(struct pci_bus *bus, int devfn, uint32_t *l, int crs_timeout)
{
    int delay = 1;

    if (pci_bus_read_config_dword(bus, devfn, PCI_VENDOR_ID, l)) {
        return false;
    }

    /* some broken boards return 0 or ~0 if a slot is empty: */
    if (*l == 0xffffffff || *l == 0x00000000 || *l == 0x0000ffff || *l == 0xffff0000) {
        return false;
    }

    /*
     * Configuration Request Retry Status.  Some root ports return the
     * actual device ID instead of the synthetic ID (0xFFFF) required
     * by the PCIe spec.  Ignore the device ID and only check for
     * (vendor id == 1).
     */
    while ((*l & 0xffff) == 0x0001) {
        if (!crs_timeout) {
            return false;
        }

        msleep(delay);
        delay *= 2;

        if (pci_bus_read_config_dword(bus, devfn, PCI_VENDOR_ID, l)) {
            return false;
        }

        /* Card hasn't responded in 60 seconds?  Must be stuck. */
        if (delay > crs_timeout) {
            printk(KERN_WARNING "pci %04x:%02x:%02x.%d: not responding\n", pci_domain_nr(bus), bus->number, PCI_SLOT(devfn), PCI_FUNC(devfn));
            return false;
        }
    }

    return true;
}

EXPORT_SYMBOL(pci_bus_read_dev_vendor_id);

/**
 * @brief 探测单个功能并完成设备基础配置
 *
 * @details 读取厂商/设备 ID 失败时返回 NULL；成功则分配 pci_dev，填入
 *          devfn、vendor、devid 与设备树节点，再调用 pci_setup_device()
 *          读取头部与 BAR。初始化失败时归还总线引用并释放设备。
 *
 * @param[in] bus   目标总线
 * @param[in] devfn 设备/功能号
 * @return 初始化完成的设备；槽位为空或初始化失败时返回 NULL
 */
static struct pci_dev *pci_scan_device(struct pci_bus *bus, int devfn)
{
    struct pci_dev *dev;
    uint32_t        l;

    if (!pci_bus_read_dev_vendor_id(bus, devfn, &l, 60 * 1000)) {
        return NULL;
    }

    dev = pci_alloc_dev(bus);

    if (!dev) {
        return NULL;
    }

    dev->devfn  = devfn;
    dev->vendor = l & 0xffff;
    dev->devid  = (l >> 16) & 0xffff;

    pci_set_of_node(dev);

    if (pci_setup_device(dev)) {
        pci_bus_put(dev->bus);
        kfree(dev);
        return NULL;
    }

    return dev;
}

/**
 * @brief 初始化设备检测到的各类 PCI 能力
 *
 * @details 依次初始化 MSI/MSI-X 链表、PCIe/PCI-X 能力保存缓冲区、电源
 *          管理、ARI、SR-IOV 与 ACS。VPD 初始化在当前代码中未启用。
 *
 * @param[in,out] dev 目标 PCI 设备
 */
static void pci_init_capabilities(struct pci_dev *dev)
{
    /* MSI/MSI-X list */
    pci_msi_init_pci_dev(dev);

    /* Buffers for saving PCIe and PCI-X capabilities */
    pci_allocate_cap_save_buffers(dev);

    /* Power Management */
    pci_pm_init(dev);

#if 0
    /* Vital Product Data */
    pci_vpd_pci22_init(dev);
#endif

    /* Alternative Routing-ID Forwarding */
    pci_configure_ari(dev);

    /* Single Root I/O Virtualization */
    pci_iov_init(dev);

    /* Enable ACS P2P upstream forwarding */
    pci_enable_acs(dev);
}

/**
 * @brief 把新探测到的设备接入设备模型与总线链表
 *
 * @details 先应用平台 _HPX 配置、设置析构回调与 DMA 段限制，执行 header
 *          fixup 与资源对齐修正；随后初始化能力，在 pci_bus_sem 写锁内把
 *          设备加入 bus->devices，调用平台添加钩子，并在暂时禁止驱动匹配
 *          的前提下注册设备。
 *
 * @param[in,out] dev 已完成 pci_setup_device() 的设备
 * @param[in]     bus 设备所在总线
 */
void pci_device_add(struct pci_dev *dev, struct pci_bus *bus)
{
    int ret;

    pci_configure_device(dev);

    dev->dev.release = pci_release_dev;

#if 0
    set_dev_node(&dev->dev, pcibus_to_node(bus));
#endif

    pci_set_dma_max_seg_size(dev, 65536);
    pci_set_dma_seg_boundary(dev, 0xffffffff);

    /* Fix up broken headers */
    pci_fixup_device(pci_fixup_header, dev);

    /* moved out from quirk header fixup code */
    pci_reassigndev_resource_alignment(dev);

    /* Clear the state_saved flag. */
    dev->state_saved = false;

    /* Initialize various capabilities */
    pci_init_capabilities(dev);

    /*
     * Add the device to our list of discovered devices
     * and the bus list for fixup functions, etc.
     */
    down_write(&pci_bus_sem);
    list_add_tail(&dev->bus_list, &bus->devices);
    up_write(&pci_bus_sem);

    ret = pcibios_add_device(dev);
    WARN_ON(ret < 0);

    /* Notifier could use PCI capabilities */
    dev->match_driver = false;
    ret               = device_add(&dev->dev);
    WARN_ON(ret < 0);
}

/**
 * @brief 扫描单个设备/功能号，已存在时直接复用
 *
 * @details 先在总线上按 devfn 查找已有设备，命中则归还临时引用并返回该
 *          设备；否则执行 pci_scan_device() 并把新设备通过
 *          pci_device_add() 接入设备模型。
 *
 * @param[in] bus   目标总线
 * @param[in] devfn 设备/功能号
 * @return 找到或新建的设备；槽位为空时返回 NULL
 */
struct pci_dev *pci_scan_single_device(struct pci_bus *bus, int devfn)
{
    struct pci_dev *dev;

    dev = pci_get_slot(bus, devfn);

    if (dev) {
        pci_dev_put(dev);
        return dev;
    }

    dev = pci_scan_device(bus, devfn);

    if (!dev) {
        return NULL;
    }

    pci_device_add(dev, bus);

    return dev;
}

EXPORT_SYMBOL(pci_scan_single_device);

/**
 * @brief 计算同一槽位中下一个待扫描的功能号
 *
 * @details 启用 ARI 时从 ARI 能力寄存器读取下一个功能号，若不大于当前值
 *          则视为链损坏并停止；未启用 ARI 时，多功能设备按 0 到 7 循环，
 *          单功能设备或设备缺失时返回 0 结束扫描。
 *
 * @param[in] bus 目标总线
 * @param[in] dev 当前功能对应的设备，可为 NULL
 * @param[in] fn  当前功能号
 * @return 下一个功能号；0 表示扫描结束
 */
static unsigned next_fn(struct pci_bus *bus, struct pci_dev *dev, unsigned fn)
{
    int      pos;
    uint16_t cap = 0;
    unsigned next_fn;

    if (pci_ari_enabled(bus)) {
        if (!dev) {
            return 0;
        }

        pos = pci_find_ext_capability(dev, PCI_EXT_CAP_ID_ARI);

        if (!pos) {
            return 0;
        }

        pci_read_config_word(dev, pos + PCI_ARI_CAP, &cap);
        next_fn = PCI_ARI_CAP_NFN(cap);

        if (next_fn <= fn) {
            return 0; /* protect against malformed list */
        }

        return next_fn;
    }

    /* dev may be NULL for non-contiguous multifunction devices */
    if (!dev || dev->multifunction) {
        return (fn + 1) % 8;
    }

    return 0;
}

/**
 * @brief 判断桥后方是否只允许存在一个设备
 *
 * @details 根端口，以及未设置 PCI_SCAN_ALL_PCIE_DEVS 时的下行端口，按规范
 *          只连接一个设备，返回 1 以便跳过同槽位其余功能的扫描。
 *
 * @param[in] bus 待判断的总线
 * @return 只允许一个设备时返回 1，否则返回 0
 */
static int only_one_child(struct pci_bus *bus)
{
    struct pci_dev *parent = bus->self;

    if (!parent || !pci_is_pcie(parent)) {
        return 0;
    }

    if (pci_pcie_type(parent) == PCI_EXP_TYPE_ROOT_PORT) {
        return 1;
    }

    if (pci_pcie_type(parent) == PCI_EXP_TYPE_DOWNSTREAM && !pci_has_flag(PCI_SCAN_ALL_PCIE_DEVS)) {
        return 1;
    }

    return 0;
}

/**
 * @brief 扫描一个槽位上的全部功能
 *
 * @details 桥后只允许单设备且 devfn 非 0 时直接返回。先扫描功能 0，再按
 *          next_fn() 给出的顺序扫描其余功能，并补记多功能标记；返回新增
 *          设备数量。存在上游桥且确有新增时，在 CONFIG_PCIEASPM 下初始化
 *          该链路的 ASPM 状态。
 *
 * @param[in] bus   目标总线
 * @param[in] devfn 槽位号（功能号必须为 0）
 * @return 本次新发现的设备数量
 */
int pci_scan_slot(struct pci_bus *bus, int devfn)
{
    unsigned        fn, nr = 0;
    struct pci_dev *dev;

    if (only_one_child(bus) && (devfn > 0)) {
        return 0; /* Already scanned the entire slot */
    }

    dev = pci_scan_single_device(bus, devfn);

    if (!dev) {
        return 0;
    }

    if (!dev->is_added) {
        nr++;
    }

    for (fn = next_fn(bus, dev, 0); fn > 0; fn = next_fn(bus, dev, fn)) {
        dev = pci_scan_single_device(bus, devfn + fn);

        if (dev) {
            if (!dev->is_added) {
                nr++;
            }

            dev->multifunction = 1;
        }
    }

#ifdef CONFIG_PCIEASPM

    /* only one slot has pcie device */
    if (bus->self && nr) {
        pcie_aspm_init_link_state(bus->self);
    }

#endif

    return nr;
}

EXPORT_SYMBOL(pci_scan_slot);

#ifdef CONFIG_PCIEASPM
/**
 * @brief 遍历设备并收敛总线的 MPS 最大值
 *
 * @details 作为 pci_walk_bus() 的回调：非 PCIe 设备跳过。含热插拔能力的
 *          非根端口桥会把结果压到最小档位 0（128 字节），以免热插入只支持
 *          最小 MPS 的设备后不匹配；随后取当前结果与设备 MPSS 的较小值。
 *
 * @param[in]     dev  当前设备
 * @param[in,out] data 指向共享的 MPS 编码（2 的幂次）
 * @return 恒为 0，遍历继续
 */
static int pcie_find_smpss(struct pci_dev *dev, void *data)
{
    uint8_t *smpss = data;

    if (!pci_is_pcie(dev)) {
        return 0;
    }

    /*
     * We don't have a way to change MPS settings on devices that have
     * drivers attached.  A hot-added device might support only the minimum
     * MPS setting (MPS=128).  Therefore, if the fabric contains a bridge
     * where devices may be hot-added, we limit the fabric MPS to 128 so
     * hot-added devices will work correctly.
     *
     * However, if we hot-add a device to a slot directly below a Root
     * Port, it's impossible for there to be other existing devices below
     * the port.  We don't limit the MPS in this case because we can
     * reconfigure MPS on both the Root Port and the hot-added device,
     * and there are no other devices involved.
     *
     * Note that this PCIE_BUS_SAFE path assumes no peer-to-peer DMA.
     */
    if (dev->is_hotplug_bridge && pci_pcie_type(dev) != PCI_EXP_TYPE_ROOT_PORT) {
        *smpss = 0;
    }

    if (*smpss > dev->pcie_mpss) {
        *smpss = dev->pcie_mpss;
    }

    return 0;
}

/**
 * @brief 按总线配置策略写入设备的 MPS
 *
 * @details 性能模式下按设备 MPSS 计算目标值，非根端口且存在上游桥时进一步
 *          取与上游 MPS 的较小值，保证自顶向下收敛。最终调用
 *          pcie_set_mps() 写入，失败时打印错误。
 *
 * @param[in,out] dev 目标 PCIe 设备
 * @param[in]     mps 建议的 MPS 字节数，性能模式下载荷会重新计算
 */
static void pcie_write_mps(struct pci_dev *dev, int mps)
{
    int rc;

    if (pcie_bus_config == PCIE_BUS_PERFORMANCE) {
        mps = 128 << dev->pcie_mpss;

        if (pci_pcie_type(dev) != PCI_EXP_TYPE_ROOT_PORT && dev->bus->self) {
            /* For "Performance", the assumption is made that
             * downstream communication will never be larger than
             * the MRRS.  So, the MPS only needs to be configured
             * for the upstream communication.  This being the case,
             * walk from the top down and set the MPS of the child
             * to that of the parent bus.
             *
             * Configure the device MPS with the smaller of the
             * device MPSS or the bridge MPS (which is assumed to be
             * properly configured at this point to the largest
             * allowable MPS based on its parent bus).
             */
            mps = min(mps, pcie_get_mps(dev->bus->self));
        }
    }

    rc = pcie_set_mps(dev, mps);

    if (rc) {
        dev_err(&dev->dev, "Failed attempting to set the MPS\n");
    }
}

/**
 * @brief 按性能模式设置设备的最大读请求尺寸
 *
 * @details 非性能模式直接返回，避免在部分设备上把 MRRS 置 0 引发问题。
 *          性能模式下以设备当前 MPS 为目标值，反复尝试写入并回读，直至
 *          硬件接受或该值降到 128 以下；无法收敛时打印错误并建议改用
 *          pci=pcie_bus_safe。
 *
 * @param[in,out] dev 目标 PCIe 设备
 */
static void pcie_write_mrrs(struct pci_dev *dev)
{
    int rc, mrrs;

    /* In the "safe" case, do not configure the MRRS.  There appear to be
     * issues with setting MRRS to 0 on a number of devices.
     */
    if (pcie_bus_config != PCIE_BUS_PERFORMANCE) {
        return;
    }

    /* For Max performance, the MRRS must be set to the largest supported
     * value.  However, it cannot be configured larger than the MPS the
     * device or the bus can support.  This should already be properly
     * configured by a prior call to pcie_write_mps.
     */
    mrrs = pcie_get_mps(dev);

    /* MRRS is a R/W register.  Invalid values can be written, but a
     * subsequent read will verify if the value is acceptable or not.
     * If the MRRS value provided is not acceptable (e.g., too large),
     * shrink the value until it is acceptable to the HW.
     */
    while (mrrs != pcie_get_readrq(dev) && mrrs >= 128) {
        rc = pcie_set_readrq(dev, mrrs);

        if (!rc) {
            break;
        }

        dev_warn(&dev->dev, "Failed attempting to set the MRRS\n");
        mrrs /= 2;
    }

    if (mrrs < 128) {
        dev_err(&dev->dev, "MRRS was unable to be configured with a safe value.  If problems are experienced, try running with pci=pcie_bus_safe\n");
    }
}

/**
 * @brief 检查设备 MPS 与上游桥是否一致
 *
 * @details 无上游桥时直接返回；否则比较设备与桥的 MPS，不一致时打印
 *          告警并提示可用 pci=pcie_bus_safe 规避。
 *
 * @param[in] dev 目标 PCIe 设备
 */
static void pcie_bus_detect_mps(struct pci_dev *dev)
{
    struct pci_dev *bridge = dev->bus->self;
    int             mps, p_mps;

    if (!bridge) {
        return;
    }

    mps   = pcie_get_mps(dev);
    p_mps = pcie_get_mps(bridge);

    if (mps != p_mps) {
        dev_warn(
            &dev->dev, "Max Payload Size %d, but upstream %s set to %d; if necessary, use \"pci=pcie_bus_safe\" and report a bug\n", mps,
            pci_name(bridge), p_mps);
    }
}

/**
 * @brief 配置单个 PCIe 设备的 MPS 与 MRRS
 *
 * @details 作为 pci_walk_bus() 的回调：非 PCIe 设备跳过。TUNE_OFF 策略下
 *          只做一致性检测后返回；其余策略按 data 给出的 MPS 编码写入
 *          MPS、设置 MRRS，并打印调整前后的取值。
 *
 * @param[in,out] dev  当前设备
 * @param[in]     data 指向 MPS 编码（2 的幂次）
 * @return 恒为 0，遍历继续
 */
static int pcie_bus_configure_set(struct pci_dev *dev, void *data)
{
    int mps, orig_mps;

    if (!pci_is_pcie(dev)) {
        return 0;
    }

    if (pcie_bus_config == PCIE_BUS_TUNE_OFF) {
        pcie_bus_detect_mps(dev);
        return 0;
    }

    mps      = 128 << *(uint8_t *)data;
    orig_mps = pcie_get_mps(dev);

    pcie_write_mps(dev, mps);
    pcie_write_mrrs(dev);

    dev_info(
        &dev->dev, "Max Payload Size set to %4d/%4d (was %4d), Max Read Rq %4d\n", pcie_get_mps(dev), 128 << dev->pcie_mpss, orig_mps,
        pcie_get_readrq(dev));

    return 0;
}

/**
 * @brief 配置整条 PCIe 总线的 MPS 与 MRRS
 *
 * @details 根总线或非 PCIe 上游桥直接返回。PEER2PEER 策略把 MPS 强制为
 *          最小值；SAFE 策略先以桥的 MPSS 为初值，再用 pcie_find_smpss()
 *          自顶向下收敛。最后对桥自身与总线上所有设备应用配置。
 *
 * @param[in,out] bus 待配置的总线
 *
 * @note 该函数依赖 pci_walk_bus() 保持先父后子的遍历顺序。
 */
void pcie_bus_configure_settings(struct pci_bus *bus)
{
    uint8_t smpss = 0;

    if (!bus->self) {
        return;
    }

    if (!pci_is_pcie(bus->self)) {
        return;
    }

    /* FIXME - Peer to peer DMA is possible, though the endpoint would need
     * to be aware of the MPS of the destination.  To work around this,
     * simply force the MPS of the entire system to the smallest possible.
     */
    if (pcie_bus_config == PCIE_BUS_PEER2PEER) {
        smpss = 0;
    }

    if (pcie_bus_config == PCIE_BUS_SAFE) {
        smpss = bus->self->pcie_mpss;

        pcie_find_smpss(bus->self, &smpss);
        pci_walk_bus(bus, pcie_find_smpss, &smpss);
    }

    pcie_bus_configure_set(bus->self, &smpss);
    pci_walk_bus(bus, pcie_bus_configure_set, &smpss);
}

EXPORT_SYMBOL_GPL(pcie_bus_configure_settings);
#endif /* CONFIG_PCIEASPM */

/**
 * @brief 扫描总线上所有槽位与桥后子总线
 *
 * @details 以步长 8 遍历 256 个功能号，并为 SR-IOV 预留总线号；总线首次
 *          扫描时执行平台 fixup 并置 is_added。随后两遍遍历总线上的桥：
 *          第一遍复用固件配置，第二遍为未配置的桥分配总线号，从而深度
 *          优先地枚举整棵子树。
 *
 * @param[in] bus 待扫描的总线
 * @return 扫描结束后已用的最大总线号
 */
uint32_t pci_scan_child_bus(struct pci_bus *bus)
{
    uint32_t        devfn, pass, max = bus->busn_res.start;
    struct pci_dev *dev;

    dev_dbg(&bus->dev, "scanning bus\n");

    /* Go find them, Rover! */
    for (devfn = 0; devfn < 0x100; devfn += 8) {
        pci_scan_slot(bus, devfn);
    }

    /* Reserve buses for SR-IOV capability. */
    max += pci_iov_bus_range(bus);

    /*
     * After performing arch-dependent fixup of the bus, look behind
     * all PCI-to-PCI bridges on this bus.
     */
    if (!bus->is_added) {
        dev_dbg(&bus->dev, "fixups for bus\n");
        pcibios_fixup_bus(bus);
        bus->is_added = 1;
    }

    for (pass = 0; pass < 2; pass++) {
        list_for_each_entry(dev, &bus->devices, bus_list)
        {
            if (pci_is_bridge(dev)) {
                max = pci_scan_bridge(bus, dev, max, pass);
            }
        }
    }

    /*
     * We've scanned the bus and so we know all about what's on
     * the other side of any bridges that may be on this bus plus
     * any devices.
     *
     * Return how far we've got finding sub-buses.
     */
    dev_dbg(&bus->dev, "bus scan returning with max=%02x\n", max);
    return max;
}

EXPORT_SYMBOL_GPL(pci_scan_child_bus);

/**
 * @brief 平台相关的宿主桥准备工作
 *
 * @details 默认实现为空并返回 0；需要额外初始化的体系结构可提供同名强
 *          符号覆盖该弱符号。
 *
 * @param[in,out] bridge 待准备的宿主桥
 * @return 恒为 0
 */
int __weak pcibios_root_bridge_prepare(struct pci_host_bridge *bridge)
{
    return 0;
}

/**
 * @brief 平台相关的新总线添加钩子
 *
 * @details 默认实现为空，体系结构可覆盖。
 *
 * @param[in] bus 新添加的总线
 */
void __weak pcibios_add_bus(struct pci_bus *bus) {}

/**
 * @brief 平台相关的总线移除钩子
 *
 * @details 默认实现为空，体系结构可覆盖。
 *
 * @param[in] bus 待移除的总线
 */
void __weak pcibios_remove_bus(struct pci_bus *bus) {}

/**
 * @brief 创建根总线与宿主桥
 *
 * @details 分配总线并填入 sysdata、操作表与总线号，确定 PCI 域号后检查
 *          该总线是否已由其他桥注册。随后分配宿主桥、初始化并注册其设备，
 *          再注册总线设备与 legacy 文件。调用方传入的资源链表被转移到
 *          宿主桥窗口链表：总线号资源插入 busn_res，其余作为总线资源
 *          加入；最后把根总线挂到全局 pci_root_buses。
 *
 * @param[in] parent    父设备，可为 NULL
 * @param[in] bus       根总线号
 * @param[in] ops       配置空间访问操作表
 * @param[in] sysdata   平台私有数据
 * @param[in] resources 初始资源链表，成功后其节点被移走
 * @return 注册完成的根总线；失败时返回 NULL
 */
struct pci_bus *pci_create_root_bus(struct device *parent, int bus, struct pci_ops *ops, void *sysdata, list_head_t *resources)
{
    int                            error;
    struct pci_host_bridge        *bridge;
    struct pci_bus                *b, *b2;
    struct pci_host_bridge_window *window, *n;
    struct resource               *res;
    resource_size_t                offset;
    char                           bus_addr[64];
    char                          *fmt;

    b = pci_alloc_bus(NULL);

    if (!b) {
        return NULL;
    }

    b->sysdata = sysdata;
    b->ops     = ops;
    b->number = b->busn_res.start = bus;
    pci_bus_assign_domain_nr(b, parent);
    b2 = pci_find_bus(pci_domain_nr(b), bus);

    if (b2) {
        /* If we already got to this bus through a different bridge, ignore it */
        dev_dbg(&b2->dev, "bus already known\n");
        goto err_out;
    }

    bridge = pci_alloc_host_bridge(b);

    if (!bridge) {
        goto err_out;
    }

    vmm_device_driver_initialize_device(&bridge->dev);
    bridge->dev.parent  = parent;
    bridge->dev.release = pci_release_host_bridge_dev;
    bridge->dev.class   = &pcibus_class;
    dev_set_name(&bridge->dev, "pci%04x:%02x", pci_domain_nr(b), bus);
    error = pcibios_root_bridge_prepare(bridge);

    if (error) {
        kfree(bridge);
        goto err_out;
    }

    error = device_register(&bridge->dev);

    if (error) {
        put_device(&bridge->dev);
        goto err_out;
    }

    get_device(&bridge->dev);
    b->bridge = &bridge->dev;

#ifdef CONFIG_PCI_PM
    device_enable_async_suspend(b->bridge);
#endif
    pci_set_bus_of_node(b);

#if 0

    if (!parent)
        set_dev_node(b->bridge, pcibus_to_node(b));

#endif

    b->dev.class  = &pcibus_class;
    b->dev.parent = b->bridge;
    dev_set_name(&b->dev, "%04x:%02x", pci_domain_nr(b), bus);
    error = device_register(&b->dev);

    if (error) {
        goto class_dev_reg_err;
    }

    pcibios_add_bus(b);

    /* Create legacy_io and legacy_mem files for this bus */
    pci_create_legacy_files(b);

    if (parent) {
        dev_info(parent, "PCI host bridge to bus %s\n", dev_name(&b->dev));
    } else {
        printk(KERN_INFO "PCI host bridge to bus %s\n", dev_name(&b->dev));
    }

    /* Add initial resources to the bus */
    list_for_each_entry_safe(window, n, resources, list)
    {
        list_move_tail(&window->list, &bridge->windows);
        res    = window->res;
        offset = window->offset;

        if (res->flags & IORESOURCE_BUS) {
            pci_bus_insert_busn_res(b, bus, res->end);
        } else {
            pci_bus_add_resource(b, res, 0);
        }

        if (offset) {
            if (resource_type(res) == IORESOURCE_IO) {
                fmt = " (bus address [%#06llx-%#06llx])";
            } else {
                fmt = " (bus address [%#010llx-%#010llx])";
            }

            snprintf(bus_addr, sizeof(bus_addr), fmt, (uint64_t)(res->start - offset), (uint64_t)(res->end - offset));
        } else {
            bus_addr[0] = '\0';
        }

        dev_dbg(&b->dev, "root bus resource %pR%s\n", res, bus_addr);
    }

    down_write(&pci_bus_sem);
    list_add_tail(&b->node, &pci_root_buses);
    up_write(&pci_bus_sem);

    return b;

class_dev_reg_err:
    put_device(&bridge->dev);
    device_unregister(&bridge->dev);
err_out:
    kfree(b);
    return NULL;
}

/**
 * @brief 把总线号区间登记到资源树
 *
 * @details 用 bus 与 bus_max 填充 busn_res 后，非根总线挂到父总线的
 *          busn_res 之下，根总线挂到所属域的根总线号资源之下并标记
 *          IORESOURCE_PCI_FIXED。插入冲突时打印调试信息。
 *
 * @param[in,out] b       目标总线
 * @param[in]     bus     区间起始总线号
 * @param[in]     bus_max 区间结束总线号
 * @return 插入成功返回 1，存在冲突返回 0
 */
int pci_bus_insert_busn_res(struct pci_bus *b, int bus, int bus_max)
{
    struct resource *res = &b->busn_res;
    struct resource *parent_res, *conflict;

    res->start = bus;
    res->end   = bus_max;
    res->flags = IORESOURCE_BUS;

    if (!pci_is_root_bus(b)) {
        parent_res = &b->parent->busn_res;
    } else {
        parent_res = get_pci_domain_busn_res(pci_domain_nr(b));
        res->flags |= IORESOURCE_PCI_FIXED;
    }

    conflict = request_resource_conflict(parent_res, res);

    if (conflict) {
        dev_printk(
            KERN_DEBUG, &b->dev, "busn_res: can not insert %pR under %s%pR (conflicts with %s %pR)\n", res, pci_is_root_bus(b) ? "domain " : "",
            parent_res, conflict->name, conflict);
    }

    return conflict == NULL;
}

/**
 * @brief 调整总线号区间的结束值
 *
 * @details 起始值大于新上限时返回 -EINVAL；否则用 adjust_resource() 把区间
 *          收缩或扩展到新长度。调整成功后若区间尚未挂入资源树（parent
 *          为空），重新调用 pci_bus_insert_busn_res() 完成登记。
 *
 * @param[in,out] b       目标总线
 * @param[in]     bus_max 新的结束总线号
 * @return 0 表示成功；-EINVAL 表示上限小于起始值；其余负值为
 *         adjust_resource() 的失败码
 */
int pci_bus_update_busn_res_end(struct pci_bus *b, int bus_max)
{
    struct resource *res     = &b->busn_res;
    struct resource  old_res = *res;
    resource_size_t  size;
    int              ret;

    if (res->start > bus_max) {
        return -EINVAL;
    }

    size = bus_max - res->start + 1;
    ret  = adjust_resource(res, res->start, size);
    dev_printk(KERN_DEBUG, &b->dev, "busn_res: %pR end %s updated to %02x\n", &old_res, ret ? "can not be" : "is", bus_max);

    if (!ret && !res->parent) {
        pci_bus_insert_busn_res(b, res->start, res->end);
    }

    return ret;
}

/**
 * @brief 把总线号区间从资源树中释放
 *
 * @details 区间无标志或未挂入资源树时直接返回；否则调用
 *          release_resource() 摘除并打印调试信息。
 *
 * @param[in,out] b 目标总线
 */
void pci_bus_release_busn_res(struct pci_bus *b)
{
    struct resource *res = &b->busn_res;
    int              ret;

    if (!res->flags || !res->parent) {
        return;
    }

    ret = release_resource(res);
    dev_printk(KERN_DEBUG, &b->dev, "busn_res: %pR %s released\n", res, ret ? "can not be" : "is");
}

/**
 * @brief 创建根总线并扫描其下全部设备
 *
 * @details 先检查调用方资源链表中是否已提供总线号资源；创建根总线后若
 *          未提供，则按 0x00 到 0xff 插入临时 busn 资源。扫描子总线后，
 *          在未提供总线号资源的情况下用实际扫描到的最大总线号收缩区间。
 *
 * @param[in] parent    父设备
 * @param[in] bus       根总线号
 * @param[in] ops       配置空间访问操作表
 * @param[in] sysdata   平台私有数据
 * @param[in] resources 初始资源链表
 * @return 创建并扫描完成的根总线；失败时返回 NULL
 */
struct pci_bus *pci_scan_root_bus(struct device *parent, int bus, struct pci_ops *ops, void *sysdata, list_head_t *resources)
{
    struct pci_host_bridge_window *window;
    bool                           found = false;
    struct pci_bus                *b;
    int                            max;

    list_for_each_entry(window, resources, list) if (window->res->flags & IORESOURCE_BUS)
    {
        found = true;
        break;
    }

    b = pci_create_root_bus(parent, bus, ops, sysdata, resources);

    if (!b) {
        return NULL;
    }

    if (!found) {
        dev_info(&b->dev, "No busn resource found for root bus, will use [bus %02x-ff]\n", bus);
        pci_bus_insert_busn_res(b, bus, 255);
    }

    max = pci_scan_child_bus(b);

    if (!found) {
        pci_bus_update_busn_res_end(b, max);
    }

    return b;
}

EXPORT_SYMBOL(pci_scan_root_bus);

/**
 * @brief 以全局根资源创建并扫描根总线
 *
 * @details 把 ioport_resource、iomem_resource 与 busn_resource 加入临时
 *          链表后调用 pci_create_root_bus()，成功则扫描子总线。与
 *          pci_scan_bus() 不同，这里不调用 pci_bus_add_devices()，设备由
 *          调用者自行添加。
 *
 * @param[in] parent  父设备
 * @param[in] bus     根总线号
 * @param[in] ops     配置空间访问操作表
 * @param[in] sysdata 平台私有数据
 * @return 创建成功的根总线；失败时返回 NULL
 *
 * @note 接口已被 pci_scan_root_bus() 取代，新代码不应再使用。
 */
struct pci_bus *pci_scan_bus_parented(struct device *parent, int bus, struct pci_ops *ops, void *sysdata)
{
    LIST_HEAD(resources);
    struct pci_bus *b;

    pci_add_resource(&resources, &ioport_resource);
    pci_add_resource(&resources, &iomem_resource);
    pci_add_resource(&resources, &busn_resource);
    b = pci_create_root_bus(parent, bus, ops, sysdata, &resources);

    if (b) {
        pci_scan_child_bus(b);
    } else {
        pci_free_resource_list(&resources);
    }

    return b;
}

EXPORT_SYMBOL(pci_scan_bus_parented);

/**
 * @brief 创建根总线、扫描设备并把设备接入驱动模型
 *
 * @details 以 ioport_resource、iomem_resource 与 busn_resource 创建根
 *          总线，成功后扫描子总线并调用 pci_bus_add_devices() 触发驱动
 *          匹配；创建失败时释放临时资源链表。
 *
 * @param[in] bus     根总线号
 * @param[in] ops     配置空间访问操作表
 * @param[in] sysdata 平台私有数据
 * @return 创建完成的根总线；失败时返回 NULL
 */
struct pci_bus *pci_scan_bus(int bus, struct pci_ops *ops, void *sysdata)
{
    LIST_HEAD(resources);
    struct pci_bus *b;

    pci_add_resource(&resources, &ioport_resource);
    pci_add_resource(&resources, &iomem_resource);
    pci_add_resource(&resources, &busn_resource);
    b = pci_create_root_bus(NULL, bus, ops, sysdata, &resources);

    if (b) {
        pci_scan_child_bus(b);
        pci_bus_add_devices(b);
    } else {
        pci_free_resource_list(&resources);
    }

    return b;
}

EXPORT_SYMBOL(pci_scan_bus);

/**
 * @brief 重新扫描桥后方总线并调整桥窗口后接入设备
 *
 * @details 对桥的 subordinate 总线执行 pci_scan_child_bus()，再按扫描结果
 *          重新分配桥的 I/O 与内存窗口，最后调用 pci_bus_add_devices()
 *          让新设备参与驱动匹配。调用者需预先移除子设备，窗口调整才有
 *          空间可用。
 *
 * @param[in] bridge 待重新扫描的桥设备
 * @return 扫描到的最大下级总线号
 */
uint32_t pci_rescan_bus_bridge_resize(struct pci_dev *bridge)
{
    uint32_t        max;
    struct pci_bus *bus = bridge->subordinate;

    max                 = pci_scan_child_bus(bus);

    pci_assign_unassigned_bridge_resources(bridge);

    pci_bus_add_devices(bus);

    return max;
}

/**
 * @brief 重新扫描总线及其子总线并接入设备
 *
 * @details 扫描整棵子树后为其分配尚未分配的资源，最后调用
 *          pci_bus_add_devices() 让新设备参与驱动匹配。
 *
 * @param[in] bus 待重新扫描的总线
 * @return 扫描到的最大下级总线号
 */
uint32_t pci_rescan_bus(struct pci_bus *bus)
{
    uint32_t max;

    max = pci_scan_child_bus(bus);
    pci_assign_unassigned_bus_resources(bus);
    pci_bus_add_devices(bus);

    return max;
}

EXPORT_SYMBOL(pci_rescan_bus);

DEFINE_MUTEX(pci_rescan_remove_lock);

/**
 * @brief 获取重新扫描/移除互斥锁
 *
 * @details 重新扫描、桥窗口调整与设备移除流程共用
 *          pci_rescan_remove_lock，防止热插拔路径并发操作同一总线树。
 */
void pci_lock_rescan_remove(void)
{
    vmm_mutex_lock(&pci_rescan_remove_lock);
}

/**
 * @brief 释放重新扫描/移除互斥锁
 *
 * @details 与 pci_lock_rescan_remove() 配对使用。
 */
void pci_unlock_rescan_remove(void)
{
    vmm_mutex_unlock(&pci_rescan_remove_lock);
}

#if 0
/**
 * @brief 按域号、总线号、设备号比较两个 PCI 设备
 *
 * @details 依次比较域号、总线号与 devfn，返回 -1、0 或 1，用作广度优先
 *          排序的比较函数。
 *
 * @param[in] d_a 设备 A
 * @param[in] d_b 设备 B
 * @return A 小于 B 返回 -1，相等返回 0，大于返回 1
 */
static int __init pci_sort_bf_cmp(const struct device *d_a,
                                  const struct device *d_b)
{
    const struct pci_dev *a = to_pci_dev(d_a);
    const struct pci_dev *b = to_pci_dev(d_b);

    if      (pci_domain_nr(a->bus) < pci_domain_nr(b->bus)) return -1;
    else if (pci_domain_nr(a->bus) > pci_domain_nr(b->bus)) return  1;

    if      (a->bus->number < b->bus->number) return -1;
    else if (a->bus->number > b->bus->number) return  1;

    if      (a->devfn < b->devfn) return -1;
    else if (a->devfn > b->devfn) return  1;

    return 0;
}

/**
 * @brief 对 PCI 总线上的设备做广度优先排序
 *
 * @details 以 pci_sort_bf_cmp 为比较函数调用 bus_sort_breadthfirst()，
 *          重排设备注册顺序，使父总线上的设备先于子总线设备出现。
 */
void __init pci_sort_breadthfirst(void)
{
    bus_sort_breadthfirst(&pci_bus_type, &pci_sort_bf_cmp);
}
#else
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void __init pci_sort_breadthfirst(void) {}
#endif
