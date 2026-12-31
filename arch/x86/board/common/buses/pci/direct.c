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
 * @file direct.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * direct.c - Low-level direct PCI config space access
 */

#include <asm/pci_x86.h>
#include <linux/dmi.h>
#include <linux/init.h>
#include <linux/pci.h>

bool port_cf9_safe = false;

/*
 * Functions for accessing PCI base (first 256 bytes) and extended
 * (4096 bytes per PCI function) configuration space with type 1
 * accesses.
 */

#define PCI_CONF1_ADDRESS(bus, devfn, reg) (0x80000000 | ((reg & 0xF00) << 16) | (bus << 16) | (devfn << 8) | (reg & 0xFC))

/**
 * @brief 使用 Type 1 配置机制（0xCF8/0xCFC 端口）直接读取 PCI 配置空间
 *
 * 向 0xCF8 写入 PCI_CONF1_ADDRESS 编码的配置地址，再按 len 从 0xCFC
 * 相应偏移读取 1/2/4 字节。整个过程持 pci_config_lock 并关中断保护。
 * 仅支持段号 0，reg 最大可达 4095（扩展配置空间）。
 *
 * @param seg PCI 段（domain）号，非 0 视为非法参数
 * @param bus 总线号，不得超过 255
 * @param devfn 设备/功能号（device<<3|function 编码），不得超过 255
 * @param reg 配置空间寄存器偏移，不得超过 4095
 * @param len 访问宽度，须为 1、2 或 4；其它值不改动 *value
 * @param value 输出参数，写入读回的配置数据
 * @return 成功返回 0；参数越界时向 *value 写入 -1 并返回 -EINVAL
 */
static int pci_conf1_read(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    uint64_t flags;

    if (seg || (bus > 255) || (devfn > 255) || (reg > 4095)) {
        *value = -1;
        return -EINVAL;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    outl(PCI_CONF1_ADDRESS(bus, devfn, reg), 0xCF8);

    switch (len) {
        case 1:
            *value = inb(0xCFC + (reg & 3));
            break;

        case 2:
            *value = inw(0xCFC + (reg & 2));
            break;

        case 4:
            *value = inl(0xCFC);
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return 0;
}

/**
 * @brief 使用 Type 1 配置机制（0xCF8/0xCFC 端口）直接写入 PCI 配置空间
 *
 * 向 0xCF8 写入 PCI_CONF1_ADDRESS 编码的配置地址，再按 len 向 0xCFC
 * 相应偏移写入 1/2/4 字节。整个过程持 pci_config_lock 并关中断保护。
 * 仅支持段号 0，reg 最大可达 4095（扩展配置空间）。
 *
 * @param seg PCI 段（domain）号，非 0 视为非法参数
 * @param bus 总线号，不得超过 255
 * @param devfn 设备/功能号（device<<3|function 编码），不得超过 255
 * @param reg 配置空间寄存器偏移，不得超过 4095
 * @param len 访问宽度，须为 1、2 或 4；其它值不执行写入
 * @param value 待写入的配置数据，按 len 截断为 8/16/32 位
 * @return 成功返回 0；参数越界时返回 -EINVAL
 */
static int pci_conf1_write(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    uint64_t flags;

    if (seg || (bus > 255) || (devfn > 255) || (reg > 4095)) {
        return -EINVAL;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    outl(PCI_CONF1_ADDRESS(bus, devfn, reg), 0xCF8);

    switch (len) {
        case 1:
            outb((uint8_t)value, 0xCFC + (reg & 3));
            break;

        case 2:
            outw((uint16_t)value, 0xCFC + (reg & 2));
            break;

        case 4:
            outl((uint32_t)value, 0xCFC);
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return 0;
}

#undef PCI_CONF1_ADDRESS

const struct pci_raw_ops pci_direct_conf1 = {
    .read  = pci_conf1_read,
    .write = pci_conf1_write,
};

/*
 * Functions for accessing PCI configuration space with type 2 accesses
 */

#define PCI_CONF2_ADDRESS(dev, reg) (uint16_t)(0xC000 | (dev << 8) | reg)

/**
 * @brief 使用 Type 2 配置机制（0xCF8/0xCFA 加 0xC000 窗口）读取 PCI 配置空间
 *
 * 先经 0xCF8/0xCFA 选择功能号与总线，再从 0xC000|(dev<<8)|reg 窗口按
 * len 读取 1/2/4 字节，读完后向 0xCF8 写 0 关闭机制。段号非 0 触发
 * WARN_ON；仅支持基础配置空间（reg ≤ 255），且设备号 bit4 置位
 * （dev ≥ 16）的设备不可寻址。
 *
 * @param seg PCI 段（domain）号，非 0 时仅告警仍继续尝试
 * @param bus 总线号，不得超过 255
 * @param devfn 设备/功能号（device<<3|function 编码），不得超过 255
 * @param reg 配置空间寄存器偏移，不得超过 255
 * @param len 访问宽度，须为 1、2 或 4；其它值不改动 *value
 * @param value 输出参数，写入读回的配置数据
 * @return 成功返回 0；参数越界时向 *value 写入 -1 并返回 -EINVAL；
 *         设备号超出 Type 2 可寻址范围时返回 PCIBIOS_DEVICE_NOT_FOUND
 */
static int pci_conf2_read(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    uint64_t flags;
    int      dev, fn;

    WARN_ON(seg);

    if ((bus > 255) || (devfn > 255) || (reg > 255)) {
        *value = -1;
        return -EINVAL;
    }

    dev = PCI_SLOT(devfn);
    fn  = PCI_FUNC(devfn);

    if (dev & 0x10) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    outb((uint8_t)(0xF0 | (fn << 1)), 0xCF8);
    outb((uint8_t)bus, 0xCFA);

    switch (len) {
        case 1:
            *value = inb(PCI_CONF2_ADDRESS(dev, reg));
            break;

        case 2:
            *value = inw(PCI_CONF2_ADDRESS(dev, reg));
            break;

        case 4:
            *value = inl(PCI_CONF2_ADDRESS(dev, reg));
            break;
        default:
            break;
    }

    outb(0, 0xCF8);

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return 0;
}

/**
 * @brief 使用 Type 2 配置机制（0xCF8/0xCFA 加 0xC000 窗口）写入 PCI 配置空间
 *
 * 先经 0xCF8/0xCFA 选择功能号与总线，再向 0xC000|(dev<<8)|reg 窗口按
 * len 写入 1/2/4 字节，写完后向 0xCF8 写 0 关闭机制。段号非 0 触发
 * WARN_ON；仅支持基础配置空间（reg ≤ 255），且设备号 bit4 置位
 * （dev ≥ 16）的设备不可寻址。
 *
 * @param seg PCI 段（domain）号，非 0 时仅告警仍继续尝试
 * @param bus 总线号，不得超过 255
 * @param devfn 设备/功能号（device<<3|function 编码），不得超过 255
 * @param reg 配置空间寄存器偏移，不得超过 255
 * @param len 访问宽度，须为 1、2 或 4；其它值不执行写入
 * @param value 待写入的配置数据，按 len 截断为 8/16/32 位
 * @return 成功返回 0；参数越界时返回 -EINVAL；设备号超出 Type 2
 *         可寻址范围时返回 PCIBIOS_DEVICE_NOT_FOUND
 */
static int pci_conf2_write(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    uint64_t flags;
    int      dev, fn;

    WARN_ON(seg);

    if ((bus > 255) || (devfn > 255) || (reg > 255)) {
        return -EINVAL;
    }

    dev = PCI_SLOT(devfn);
    fn  = PCI_FUNC(devfn);

    if (dev & 0x10) {
        return PCIBIOS_DEVICE_NOT_FOUND;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    outb((uint8_t)(0xF0 | (fn << 1)), 0xCF8);
    outb((uint8_t)bus, 0xCFA);

    switch (len) {
        case 1:
            outb((uint8_t)value, PCI_CONF2_ADDRESS(dev, reg));
            break;

        case 2:
            outw((uint16_t)value, PCI_CONF2_ADDRESS(dev, reg));
            break;

        case 4:
            outl((uint32_t)value, PCI_CONF2_ADDRESS(dev, reg));
            break;
        default:
            break;
    }

    outb(0, 0xCF8);

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return 0;
}

#undef PCI_CONF2_ADDRESS

static const struct pci_raw_ops pci_direct_conf2 = {
    .read  = pci_conf2_read,
    .write = pci_conf2_write,
};

/*
 * Before we decide to use direct hardware access mechanisms, we try to do some
 * trivial checks to ensure it at least _seems_ to be working -- we just test
 * whether bus 00 contains a host bridge (this is similar to checking
 * techniques used in XFree86, but ours should be more reliable since we
 * attempt to make use of direct access hints provided by the PCI BIOS).
 *
 * This should be close to trivial, but it isn't, because there are buggy
 * chipsets (yes, you guessed it, by Intel and Compaq) that have no class ID.
 */
/**
 * @brief 对指定 PCI 直接访问机制做 sanity 检查，确认其看似可用
 *
 * 设定 PCI_NO_CHECKS 标志或 BIOS 日期在 2001 年及以后时直接判定可用；
 * 否则遍历总线 0 的 0..0xFF 功能号，读取设备类别与厂商 ID，出现
 * 宿主机/ VGA 类别或 Intel/Compaq 厂商即认为机制可用。
 *
 * @param o 待检查的 PCI 原始配置空间操作集（Type 1 或 Type 2）
 * @return 机制可用（或跳过检查）返回 1；检查失败返回 0
 */
static int __init pci_sanity_check(const struct pci_raw_ops *o)
{
    uint32_t x = 0;
    int      year, devfn;

    if (pci_probe & PCI_NO_CHECKS) {
        return 1;
    }

    /* Assume Type 1 works for newer systems.
       This handles machines that don't have anything on PCI Bus 0. */
    dmi_get_date(DMI_BIOS_DATE, &year, NULL, NULL);

    if (year >= 2001) {
        return 1;
    }

    for (devfn = 0; devfn < 0x100; devfn++) {
        if (o->read(0, 0, devfn, PCI_CLASS_DEVICE, 2, &x)) {
            continue;
        }

        if (x == PCI_CLASS_BRIDGE_HOST || x == PCI_CLASS_DISPLAY_VGA) {
            return 1;
        }

        if (o->read(0, 0, devfn, PCI_VENDOR_ID, 2, &x)) {
            continue;
        }

        if (x == PCI_VENDOR_ID_INTEL || x == PCI_VENDOR_ID_COMPAQ) {
            return 1;
        }
    }

    DBG(KERN_WARNING "PCI: Sanity check failed\n");
    return 0;
}

/**
 * @brief 探测 Type 1 配置机制是否可工作
 *
 * 关中断后向 0xCF8 写入 0x80000000 并回读验证端口可写，再调用
 * pci_sanity_check 检查 Type 1 操作集，最后恢复 0xCF8 原值。
 *
 * @return 可用返回 1，不可用返回 0
 */
static int __init pci_check_type1(void)
{
    uint64_t flags;
    uint32_t tmp;
    int      works = 0;

    local_irq_save(flags);

    outb(0x01, 0xCFB);
    tmp = inl(0xCF8);
    outl(0x80000000, 0xCF8);

    if (inl(0xCF8) == 0x80000000 && pci_sanity_check(&pci_direct_conf1)) {
        works = 1;
    }

    outl(tmp, 0xCF8);
    local_irq_restore(flags);

    return works;
}

/**
 * @brief 探测 Type 2 配置机制是否可工作
 *
 * 关中断后经 0xCFB 选择 Type 2 机制，向 0xCF8/0xCFA 写 0 并回读验证
 * 端口可写，再调用 pci_sanity_check 检查 Type 2 操作集。
 *
 * @return 可用返回 1，不可用返回 0
 */
static int __init pci_check_type2(void)
{
    uint64_t flags;
    int      works = 0;

    local_irq_save(flags);

    outb(0x00, 0xCFB);
    outb(0x00, 0xCF8);
    outb(0x00, 0xCFA);

    if (inb(0xCF8) == 0x00 && inb(0xCFA) == 0x00 && pci_sanity_check(&pci_direct_conf2)) {
        works = 1;
    }

    local_irq_restore(flags);

    return works;
}

/**
 * @brief 按指定配置机制类型初始化 PCI 直接访问操作集
 *
 * type 为 0 时不做任何事；为 1 时将 raw_pci_ops 设为 Type 1 操作集，
 * 并在尚无扩展操作集且 pci_probe 含 PCI_HAS_IO_ECS 时把
 * raw_pci_ext_ops 也指向 Type 1 操作集；其它非 0 值（即 Type 2）将
 * raw_pci_ops 设为 Type 2 操作集。
 *
 * @param type 配置机制类型：0 表示不使用，1 表示 Type 1，其它表示 Type 2
 */
void __init pci_direct_init(int type)
{
    if (type == 0) {
        return;
    }

    printk(KERN_INFO "PCI: Using configuration type %d for base access\n", type);

    if (type == 1) {
        raw_pci_ops = &pci_direct_conf1;

        if (raw_pci_ext_ops) {
            return;
        }

        if (!(pci_probe & PCI_HAS_IO_ECS)) {
            return;
        }

        printk(KERN_INFO "PCI: Using configuration type 1 "
                         "for extended access\n");
        raw_pci_ext_ops = &pci_direct_conf1;
        return;
    }

    raw_pci_ops = &pci_direct_conf2;
}

/**
 * @brief 探测并选择可用的 PCI 直接配置访问机制（Type 1 优先，其次 Type 2）
 *
 * 若允许 PCI_PROBE_CONF1 且能申请 0xCF8 端口区域，则探测 Type 1，成功
 * 时设置 raw_pci_ops 与 port_cf9_safe 并返回 1；否则转向 Type 2：在
 * 允许 PCI_PROBE_CONF2 且能申请 0xCF8/0xC000 区域时探测 Type 2，成功
 * 同样设置操作集并返回 2。所有探测失败时释放已申请区域并返回 0。
 *
 * @return 1 表示 Type 1 机制可用，2 表示 Type 2 机制可用，0 表示均不可用
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int __init pci_direct_probe(void)
{
    if ((pci_probe & PCI_PROBE_CONF1) == 0) {
        goto type2;
    }

    if (!request_region(0xCF8, 8, "PCI conf1")) {
        goto type2;
    }

    if (pci_check_type1()) {
        raw_pci_ops   = &pci_direct_conf1;
        port_cf9_safe = true;
        return 1;
    }

    release_region(0xCF8, 8);

type2:

    if ((pci_probe & PCI_PROBE_CONF2) == 0) {
        return 0;
    }

    if (!request_region(0xCF8, 4, "PCI conf2")) {
        return 0;
    }

    if (!request_region(0xC000, 0x1000, "PCI conf2")) {
        goto fail2;
    }

    if (pci_check_type2()) {
        raw_pci_ops   = &pci_direct_conf2;
        port_cf9_safe = true;
        return 2;
    }

    release_region(0xC000, 0x1000);
fail2:
    release_region(0xCF8, 4);
    return 0;
}
