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
 * @file irq.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  Low-Level PCI Support for PC -- Routing of Interrupts
 *
 *  (c) 1999--2000 Martin Mares <mj@ucw.cz>
 */

#include <asm/io_apic.h>
#include <asm/page.h>
#include <asm/pci_x86.h>
#include <linux/acpi.h>
#include <linux/dmi.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/smp.h>
#include <linux/types.h>

#define PIRQ_SIGNATURE (('$' << 0) + ('P' << 8) + ('I' << 16) + ('R' << 24))
#define PIRQ_VERSION   0x0100

static int broken_hp_bios_irq9;
static int acer_tm360_irqrouting;

static struct irq_routing_table *pirq_table;

static int  pirq_enable_irq(struct pci_dev *dev);
static void pirq_disable_irq(struct pci_dev *dev);

extern struct pci_bus *pcibios_scan_root(int);

/*
 * Never use: 0, 1, 2 (timer, keyboard, and cascade)
 * Avoid using: 13, 14 and 15 (FP error and IDE).
 * Penalize: 3, 4, 6, 7, 12 (known ISA uses: serial, floppy, parallel and mouse)
 */
uint32_t pcibios_irq_mask   = 0xfff8;

static int pirq_penalty[16] = {1000000, 1000000, 1000000, 1000, 1000, 0, 1000, 1000, 0, 0, 0, 0, 1000, 100000, 100000, 100000};

struct irq_router {
    char    *name;
    uint16_t vendor, device;
    int (*get)(struct pci_dev *router, struct pci_dev *dev, int pirq);
    int (*set)(struct pci_dev *router, struct pci_dev *dev, int pirq, int new);
};

struct irq_router_handler {
    uint16_t vendor;
    int (*probe)(struct irq_router *r, struct pci_dev *router, uint16_t device);
};

int (*pcibios_enable_irq)(struct pci_dev *dev)   = pirq_enable_irq;
void (*pcibios_disable_irq)(struct pci_dev *dev) = pirq_disable_irq;

/**
 * @brief  检查传入地址处的 PCI IRQ 路由表
 *
 *  校验 PCI IRQ Routing Table 的签名与版本，确认表尺寸合法后
 *  逐字节求和验证校验和。
 *
 * @param[in]  addr  待检查的路由表起始地址
 *
 * @return 校验通过返回路由表指针；签名、版本、尺寸或校验和
 *         不合法时返回 NULL
 */

static inline struct irq_routing_table *pirq_check_routing_table(uint8_t *addr)
{
    struct irq_routing_table *rt;
    int                       i;
    uint8_t                   sum;

    rt = (struct irq_routing_table *)addr;

    if (rt->signature != PIRQ_SIGNATURE || rt->version != PIRQ_VERSION || rt->size % 16 || rt->size < sizeof(struct irq_routing_table)) {
        return NULL;
    }

    sum = 0;

    for (i = 0; i < rt->size; i++) {
        sum += addr[i];
    }

    if (!sum) {
        DBG(KERN_DEBUG "PCI: Interrupt Routing Table found at 0x%p\n", rt);
        return rt;
    }

    return NULL;
}

/**
 * @brief  搜索 PCI IRQ 路由表
 *
 *  优先在 pirq_table_addr 指定地址处查找，失败后在 0xf0000--0xfffff
 *  范围内以 16 字节步长逐一扫描。
 *
 * @return 找到返回路由表指针，未找到返回 NULL
 */

static struct irq_routing_table *__init pirq_find_routing_table(void)
{
    uint8_t                  *addr;
    struct irq_routing_table *rt;

    if (pirq_table_addr) {
        rt = pirq_check_routing_table((uint8_t *)__va(pirq_table_addr));

        if (rt) {
            return rt;
        }

        printk(KERN_WARNING "PCI: PIRQ table NOT found at pirqaddr\n");
    }

    for (addr = (uint8_t *)__va(0xf0000); addr < (uint8_t *)__va(0x100000); addr += 16) {
        rt = pirq_check_routing_table(addr);

        if (rt) {
            return rt;
        }
    }

    return NULL;
}

/**
 * @brief 借助 PIRQ 路由表发现对等主桥上的总线
 *
 * @details 先按路由表的槽位条目收集出现过的总线号到 busmap，再对 1-255 中
 *          出现在表内、且尚未被 pci_find_bus(0, i) 找到的总线逐个调用
 *          pcibios_scan_root() 探测（即所谓 peer host bridge）；最后把
 *          pcibios_last_bus 置为 -1，表示 BIOS 上报的末总线信息已用尽。
 */
static void __init pirq_peer_trick(void)
{
    struct irq_routing_table *rt = pirq_table;
    uint8_t                   busmap[256];
    int                       i;
    struct irq_info          *e;

    memset(busmap, 0, sizeof(busmap));

    for (i = 0; i < (rt->size - sizeof(struct irq_routing_table)) / sizeof(struct irq_info); i++) {
        e = &rt->slots[i];
#ifdef DEBUG
        {
            int j;
            DBG(KERN_DEBUG "%02x:%02x slot=%02x", e->bus, e->devfn / 8, e->slot);

            for (j = 0; j < 4; j++) {
                DBG(" %d:%02x/%04x", j, e->irq[j].link, e->irq[j].bitmap);
            }

            DBG("\n");
        }
#endif
        busmap[e->bus] = 1;
    }

    for (i = 1; i < 256; i++) {
        if (!busmap[i] || pci_find_bus(0, i)) {
            continue;
        }

        pcibios_scan_root(i);
    }

    pcibios_last_bus = -1;
}

/*
 *  Code for querying and setting of IRQ routes on various interrupt routers.
 */

/**
 * @brief  将指定中断设置为电平触发
 *
 *  通过 EISA 中断触发方式寄存器（0x4d0/0x4d1）把对应 IRQ 置为
 *  电平触发；每个 IRQ 只处理一次，irq 不小于 16 时直接返回。
 *
 * @param[in]  irq  要设置为电平触发的中断号（0-15）
 */
void eisa_set_level_irq(uint32_t irq)
{
    unsigned char   mask = 1 << (irq & 7);
    uint32_t        port = 0x4d0 + (irq >> 3);
    unsigned char   val;
    static uint16_t eisa_irq_mask;

    if (irq >= 16 || (1 << irq) & eisa_irq_mask) {
        return;
    }

    eisa_irq_mask |= (1 << irq);
    printk(KERN_DEBUG "PCI: setting IRQ %u as level-triggered\n", irq);
    val = inb(port);

    if (!(val & mask)) {
        DBG(KERN_DEBUG " -> edge");
        outb(val | mask, port);
    }
}

/*
 * Common IRQ routing practice: nibbles in config space,
 * offset by some magic constant.
 */
/**
 * @brief  读取路由器配置空间中指定半字节（4 位）的 IRQ 路由值
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  offset  配置空间寄存器基偏移（魔术常数）
 * @param[in]  nr      半字节编号，偶数取低 4 位，奇数取高 4 位
 *
 * @return 读取到的 4 位路由值
 */
static uint32_t read_config_nybble(struct pci_dev *router, unsigned offset, unsigned nr)
{
    uint8_t  x;
    unsigned reg = offset + (nr >> 1);

    pci_read_config_byte(router, reg, &x);
    return (nr & 1) ? (x >> 4) : (x & 0xf);
}

/**
 * @brief  写入路由器配置空间中指定半字节（4 位）的 IRQ 路由值
 *
 *  读回原配置字节，按 nr 奇偶替换对应半字节后写回。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  offset  配置空间寄存器基偏移（魔术常数）
 * @param[in]  nr      半字节编号，偶数写低 4 位，奇数写高 4 位
 * @param[in]  val     要写入的 4 位路由值
 */
static void write_config_nybble(struct pci_dev *router, unsigned offset, unsigned nr, uint32_t val)
{
    uint8_t  x;
    unsigned reg = offset + (nr >> 1);

    pci_read_config_byte(router, reg, &x);
    x = (nr & 1) ? ((x & 0x0f) | (val << 4)) : ((x & 0xf0) | val);
    pci_write_config_byte(router, reg, x);
}

/*
 * ALI pirq entries are damn ugly, and completely undocumented.
 * This has been figured out from pirq tables, and it's not a pretty
 * picture.
 */
/**
 * @brief  查询 ALI 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  经 irqmap 转换配置偏移 0x48 处半字节的编码值。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-16，实际按 pirq-1 访问）
 *
 * @return 映射后的系统 IRQ 号，映射无效时返回 0
 */
static int pirq_ali_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    static const unsigned char irqmap[16] = {0, 9, 3, 10, 4, 5, 7, 6, 1, 11, 0, 12, 0, 14, 0, 15};

    WARN_ON_ONCE(pirq > 16);
    return irqmap[read_config_nybble(router, 0x48, pirq - 1)];
}

/**
 * @brief  设置 ALI 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 *  将 irq 经 irqmap 编码后写入配置偏移 0x48 处的半字节。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-16，实际按 pirq-1 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 写入成功返回 1；irq 无有效编码（映射值为 0）时返回 0
 */
static int pirq_ali_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    static const unsigned char irqmap[16] = {0, 8, 0, 2, 4, 5, 7, 6, 0, 1, 3, 9, 11, 0, 13, 15};
    uint32_t                   val        = irqmap[irq];

    WARN_ON_ONCE(pirq > 16);

    if (val) {
        write_config_nybble(router, 0x48, pirq - 1, val);
        return 1;
    }

    return 0;
}

/*
 * The Intel PIIX4 pirq rules are fairly simple: "pirq" is
 * just a pointer to the config space.
 */
/**
 * @brief  查询 Intel PIIX4 路由器上指定 PIRQ 映射的系统 IRQ
 *
 *  PIIX4 的 pirq 值即为配置空间寄存器偏移，直接读取该字节。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    配置空间寄存器偏移（即 PIRQ 链接值）
 *
 * @return 寄存器值小于 16 时返回该值作为 IRQ 号，否则返回 0
 */
static int pirq_piix_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    uint8_t x;

    pci_read_config_byte(router, pirq, &x);
    return (x < 16) ? x : 0;
}

/**
 * @brief  设置 Intel PIIX4 路由器上指定 PIRQ 映射到系统 IRQ
 *
 *  将 irq 直接写入以 pirq 为偏移的配置字节。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    配置空间寄存器偏移（即 PIRQ 链接值）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_piix_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    pci_write_config_byte(router, pirq, irq);
    return 1;
}

/*
 * The VIA pirq rules are nibble-based, like ALI,
 * but without the ugly irq number munging.
 * However, PIRQD is in the upper instead of lower 4 bits.
 */
/**
 * @brief  查询 VIA 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x55；PIRQD 位于高 4 位，故链接 4
 *  按编号 5 访问。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4）
 *
 * @return 读取到的 4 位路由值（即系统 IRQ 号）
 */
static int pirq_via_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    return read_config_nybble(router, 0x55, pirq == 4 ? 5 : pirq);
}

/**
 * @brief  设置 VIA 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4，链接 4 按编号 5 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_via_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    write_config_nybble(router, 0x55, pirq == 4 ? 5 : pirq, irq);
    return 1;
}

/*
 * The VIA pirq rules are nibble-based, like ALI,
 * but without the ugly irq number munging.
 * However, for 82C586, nibble map is different .
 */
/**
 * @brief  查询 VIA 82C586 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x55，但 nibble 编号需经 pirqmap 重排。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-5，实际按 pirqmap[pirq-1] 访问）
 *
 * @return 读取到的 4 位路由值（即系统 IRQ 号）
 */
static int pirq_via586_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    static const uint32_t pirqmap[5] = {3, 2, 5, 1, 1};

    WARN_ON_ONCE(pirq > 5);
    return read_config_nybble(router, 0x55, pirqmap[pirq - 1]);
}

/**
 * @brief  设置 VIA 82C586 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-5，实际按 pirqmap[pirq-1] 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_via586_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    static const uint32_t pirqmap[5] = {3, 2, 5, 1, 1};

    WARN_ON_ONCE(pirq > 5);
    write_config_nybble(router, 0x55, pirqmap[pirq - 1], irq);
    return 1;
}

/*
 * ITE 8330G pirq rules are nibble-based
 * FIXME: pirqmap may be { 1, 0, 3, 2 },
 *    2+3 are both mapped to irq 9 on my system
 */
/**
 * @brief  查询 ITE 8330G 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x43，nibble 编号经 pirqmap 映射。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4，实际按 pirqmap[pirq-1] 访问）
 *
 * @return 读取到的 4 位路由值（即系统 IRQ 号）
 */
static int pirq_ite_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    static const unsigned char pirqmap[4] = {1, 0, 2, 3};

    WARN_ON_ONCE(pirq > 4);
    return read_config_nybble(router, 0x43, pirqmap[pirq - 1]);
}

/**
 * @brief  设置 ITE 8330G 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4，实际按 pirqmap[pirq-1] 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_ite_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    static const unsigned char pirqmap[4] = {1, 0, 2, 3};

    WARN_ON_ONCE(pirq > 4);
    write_config_nybble(router, 0x43, pirqmap[pirq - 1], irq);
    return 1;
}

/*
 * OPTI: high four bits are nibble pointer..
 * I wonder what the low bits do?
 */
/**
 * @brief  查询 OPTI 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  PIRQ 值的高 4 位即半字节指针，访问配置偏移 0xb8。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（高 4 位为半字节编号）
 *
 * @return 读取到的 4 位路由值（即系统 IRQ 号）
 */
static int pirq_opti_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    return read_config_nybble(router, 0xb8, pirq >> 4);
}

/**
 * @brief  设置 OPTI 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（高 4 位为半字节编号）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_opti_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    write_config_nybble(router, 0xb8, pirq >> 4, irq);
    return 1;
}

/*
 * Cyrix: nibble offset 0x5C
 * 0x5C bits 7:4 is INTB bits 3:0 is INTA
 * 0x5D bits 7:4 is INTD bits 3:0 is INTC
 */
/**
 * @brief  查询 Cyrix 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x5C，编号按 (pirq-1)^1 交换。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4）
 *
 * @return 读取到的 4 位路由值（即系统 IRQ 号）
 */
static int pirq_cyrix_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    return read_config_nybble(router, 0x5C, (pirq - 1) ^ 1);
}

/**
 * @brief  设置 Cyrix 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4，按 (pirq-1)^1 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_cyrix_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    write_config_nybble(router, 0x5C, (pirq - 1) ^ 1, irq);
    return 1;
}

/*
 *  PIRQ routing for SiS 85C503 router used in several SiS chipsets.
 *  We have to deal with the following issues here:
 *  - vendors have different ideas about the meaning of link values
 *  - some onboard devices (integrated in the chipset) have special
 *    links and are thus routed differently (i.e. not via PCI INTA-INTD)
 *  - different revision of the router have a different layout for
 *    the routing registers, particularly for the onchip devices
 *
 *  For all routing registers the common thing is we have one byte
 *  per routeable link which is defined as:
 *       bit 7      IRQ mapping enabled (0) or disabled (1)
 *       bits [6:4] reserved (sometimes used for onchip devices)
 *       bits [3:0] IRQ to map to
 *           allowed: 3-7, 9-12, 14-15
 *           reserved: 0, 1, 2, 8, 13
 *
 *  The config-space registers located at 0x41/0x42/0x43/0x44 are
 *  always used to route the normal PCI INT A/B/C/D respectively.
 *  Apparently there are systems implementing PCI routing table using
 *  link values 0x01-0x04 and others using 0x41-0x44 for PCI INTA..D.
 *  We try our best to handle both link mappings.
 *
 *  Currently (2003-05-21) it appears most SiS chipsets follow the
 *  definition of routing registers from the SiS-5595 southbridge.
 *  According to the SiS 5595 datasheets the revision id's of the
 *  router (ISA-bridge) should be 0x01 or 0xb0.
 *
 *  Furthermore we've also seen lspci dumps with revision 0x00 and 0xb1.
 *  Looks like these are used in a number of SiS 5xx/6xx/7xx chipsets.
 *  They seem to work with the current routing code. However there is
 *  some concern because of the two USB-OHCI HCs (original SiS 5595
 *  had only one). YMMV.
 *
 *  Onchip routing for router rev-id 0x01/0xb0 and probably 0x00/0xb1:
 *
 *  0x61:   IDEIRQ:
 *      bits [6:5] must be written 01
 *      bit 4 channel-select primary (0), secondary (1)
 *
 *  0x62:   USBIRQ:
 *      bit 6 OHCI function disabled (0), enabled (1)
 *
 *  0x6a:   ACPI/SCI IRQ: bits 4-6 reserved
 *
 *  0x7e:   Data Acq. Module IRQ - bits 4-6 reserved
 *
 *  We support USBIRQ (in addition to INTA-INTD) and keep the
 *  IDE, ACPI and DAQ routing untouched as set by the BIOS.
 *
 *  Currently the only reported exception is the new SiS 65x chipset
 *  which includes the SiS 69x southbridge. Here we have the 85C503
 *  router revision 0x04 and there are changes in the register layout
 *  mostly related to the different USB HCs with USB 2.0 support.
 *
 *  Onchip routing for router rev-id 0x04 (try-and-error observation)
 *
 *  0x60/0x61/0x62/0x63:    1xEHCI and 3xOHCI (companion) USB-HCs
 *              bit 6-4 are probably unused, not like 5595
 */

#define PIRQ_SIS_IRQ_MASK    0x0f
#define PIRQ_SIS_IRQ_DISABLE 0x80
#define PIRQ_SIS_USB_ENABLE  0x40

/**
 * @brief  查询 SiS 85C503 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  链接值 1-4 会加上 0x40 换算成配置寄存器偏移；路由字节
 *  bit7 为 1 表示映射被禁用。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4 或直接的寄存器偏移）
 *
 * @return 映射被禁用时返回 0，否则返回低 4 位的 IRQ 号
 */
static int pirq_sis_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    uint8_t x;
    int     reg;

    reg = pirq;

    if (reg >= 0x01 && reg <= 0x04) {
        reg += 0x40;
    }

    pci_read_config_byte(router, reg, &x);
    return (x & PIRQ_SIS_IRQ_DISABLE) ? 0 : (x & PIRQ_SIS_IRQ_MASK);
}

/**
 * @brief  设置 SiS 85C503 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 *  irq 为 0 时置位 bit7 以禁用该路由。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4 或直接的寄存器偏移）
 * @param[in]  irq     要映射到的系统 IRQ 号，0 表示禁用映射
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_sis_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    uint8_t x;
    int     reg;

    reg = pirq;

    if (reg >= 0x01 && reg <= 0x04) {
        reg += 0x40;
    }

    pci_read_config_byte(router, reg, &x);
    x &= ~(PIRQ_SIS_IRQ_MASK | PIRQ_SIS_IRQ_DISABLE);
    x |= irq ? irq : PIRQ_SIS_IRQ_DISABLE;
    pci_write_config_byte(router, reg, x);
    return 1;
}

/*
 * VLSI: nibble offset 0x74 - educated guess due to routing table and
 *       config space of VLSI 82C534 PCI-bridge/router (1004:0102)
 *       Tested on HP OmniBook 800 covering PIRQ 1, 2, 4, 8 for onboard
 *       devices, PIRQ 3 for non-pci(!) soundchip and (untested) PIRQ 6
 *       for the busbridge to the docking station.
 */

/**
 * @brief  查询 VLSI 82C534 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x74；仅支持 PIRQ 1-8。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（越界时用于打印日志）
 * @param[in]  pirq    PIRQ 链接值（1-8，实际按 pirq-1 访问）
 *
 * @return 读取到的 4 位路由值；pirq 大于 8 时打印日志并返回 0
 */
static int pirq_vlsi_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    WARN_ON_ONCE(pirq >= 9);

    if (pirq > 8) {
        dev_info(&dev->dev, "VLSI router PIRQ escape (%d)\n", pirq);
        return 0;
    }

    return read_config_nybble(router, 0x74, pirq - 1);
}

/**
 * @brief  设置 VLSI 82C534 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（越界时用于打印日志）
 * @param[in]  pirq    PIRQ 链接值（1-8，实际按 pirq-1 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 写入成功返回 1；pirq 大于 8 时打印日志并返回 0
 */
static int pirq_vlsi_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    WARN_ON_ONCE(pirq >= 9);

    if (pirq > 8) {
        dev_info(&dev->dev, "VLSI router PIRQ escape (%d)\n", pirq);
        return 0;
    }

    write_config_nybble(router, 0x74, pirq - 1, irq);
    return 1;
}

/*
 * ServerWorks: PCI interrupts mapped to system IRQ lines through Index
 * and Redirect I/O registers (0x0c00 and 0x0c01).  The Index register
 * format is (PCIIRQ## | 0x10), e.g.: PCIIRQ10=0x1a.  The Redirect
 * register is a straight binary coding of desired PIC IRQ (low nibble).
 *
 * The 'link' value in the PIRQ table is already in the correct format
 * for the Index register.  There are some special index values:
 * 0x00 for ACPI (SCI), 0x01 for USB, 0x02 for IDE0, 0x04 for IDE1,
 * and 0x03 for SMBus.
 */
/**
 * @brief  查询 ServerWorks 路由器上指定 PIRQ 映射的系统 IRQ
 *
 *  先向索引寄存器 0xc000 写入 pirq，再读重定向寄存器 0xc001。
 *
 * @param[in]  router  路由器 PCI 设备（本实现未使用，走 I/O 端口访问）
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 索引值（路由表 link 值，即 PCIIRQ 编号）
 *
 * @return 重定向寄存器低 4 位，即映射到的系统 IRQ 号
 */
static int pirq_serverworks_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    outb(pirq, 0xc00);
    return inb(0xc01) & 0xf;
}

/**
 * @brief  设置 ServerWorks 路由器上指定 PIRQ 映射到系统 IRQ
 *
 * @param[in]  router  路由器 PCI 设备（本实现未使用，走 I/O 端口访问）
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 索引值，写入索引寄存器 0xc000
 * @param[in]  irq     要映射到的系统 IRQ 号，写入重定向寄存器 0xc001
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_serverworks_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    outb(pirq, 0xc00);
    outb(irq, 0xc01);
    return 1;
}

/* Support for AMD756 PCI IRQ Routing
 * Jhon H. Caicedo <jhcaiced@osso.org.co>
 * Jun/21/2001 0.2.0 Release, fixed to use "nybble" functions... (jhcaiced)
 * Jun/19/2001 Alpha Release 0.1.0 (jhcaiced)
 * The AMD756 pirq rules are nibble-based
 * offset 0x56 0-3 PIRQA  4-7  PIRQB
 * offset 0x57 0-3 PIRQC  4-7  PIRQD
 */
/**
 * @brief  查询 AMD756 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  半字节方式访问配置偏移 0x56，仅处理 PIRQ 1-4，并打印查询日志。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待查询的 PCI 设备（用于打印厂商/设备 ID 日志）
 * @param[in]  pirq    PIRQ 链接值（1-4，实际按 pirq-1 访问）
 *
 * @return 读取到的系统 IRQ 号；pirq 超出 1-4 时返回 0
 */
static int pirq_amd756_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    uint8_t irq;
    irq = 0;

    if (pirq <= 4) {
        irq = read_config_nybble(router, 0x56, pirq - 1);
    }

    dev_info(&dev->dev, "AMD756: dev [%04x:%04x], router PIRQ %d get IRQ %d\n", dev->vendor, dev->devid, pirq, irq);
    return irq;
}

/**
 * @brief  设置 AMD756 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 *  仅对 PIRQ 1-4 写入配置偏移 0x56 处的半字节，并打印设置日志。
 *
 * @param[in]  router  路由器 PCI 设备
 * @param[in]  dev     待设置的 PCI 设备（用于打印厂商/设备 ID 日志）
 * @param[in]  pirq    PIRQ 链接值（1-4 才实际写入，实际按 pirq-1 访问）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（即使 pirq 超出 1-4 未写入）
 */
static int pirq_amd756_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    dev_info(&dev->dev, "AMD756: dev [%04x:%04x], router PIRQ %d set IRQ %d\n", dev->vendor, dev->devid, pirq, irq);

    if (pirq <= 4) {
        write_config_nybble(router, 0x56, pirq - 1, irq);
    }

    return 1;
}

/*
 * PicoPower PT86C523
 */
/**
 * @brief  查询 PicoPower PT86C523 路由器上指定 PIRQ 链接映射的系统 IRQ
 *
 *  先向端口 0x24 写入索引 0x10+(pirq-1)/2，再从端口 0x26 读对应半字节。
 *
 * @param[in]  router  路由器 PCI 设备（本实现未使用，走 I/O 端口访问）
 * @param[in]  dev     待查询的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4）
 *
 * @return 读到的半字节路由值：奇数编号取高 4 位，偶数取低 4 位
 */
static int pirq_pico_get(struct pci_dev *router, struct pci_dev *dev, int pirq)
{
    outb(0x10 + ((pirq - 1) >> 1), 0x24);
    return ((pirq - 1) & 1) ? (inb(0x26) >> 4) : (inb(0x26) & 0xf);
}

/**
 * @brief  设置 PicoPower PT86C523 路由器上指定 PIRQ 链接映射到系统 IRQ
 *
 *  经端口 0x24 选择索引后，对端口 0x26 的字节做读改写。
 *
 * @param[in]  router  路由器 PCI 设备（本实现未使用，走 I/O 端口访问）
 * @param[in]  dev     待设置的 PCI 设备（本实现未使用）
 * @param[in]  pirq    PIRQ 链接值（1-4）
 * @param[in]  irq     要映射到的系统 IRQ 号
 *
 * @return 恒返回 1（写入总是成功）
 */
static int pirq_pico_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    uint32_t x;
    outb(0x10 + ((pirq - 1) >> 1), 0x24);
    x = inb(0x26);
    x = ((pirq - 1) & 1) ? ((x & 0x0f) | (irq << 4)) : ((x & 0xf0) | (irq));
    outb(x, 0x26);
    return 1;
}

#ifdef CONFIG_PCI_BIOS

/**
 * @brief 通过 PCI BIOS 调用设置设备的 PIRQ 路由
 *
 * @details 由设备与所属桥取得其中断引脚号，再以桥设备、引脚索引 pin-1 和
 *          目标 IRQ 调用 pcibios_set_irq_routing()，即让 BIOS 的
 *          PCIBIOS_SET_PCI_HW_INT 服务改写路由寄存器。
 *
 * @param[in] router PIRQ 路由器设备（本实现未使用）
 * @param[in] dev 待设置路由的 PCI 设备
 * @param[in] pirq PIRQ 链接号（本实现未直接使用，引脚由设备配置空间推导）
 * @param[in] irq 目标系统 IRQ 号
 *
 * @return BIOS 调用成功返回 1，失败返回 0
 */
static int pirq_bios_set(struct pci_dev *router, struct pci_dev *dev, int pirq, int irq)
{
    struct pci_dev *bridge;
    int             pin = pci_get_interrupt_pin(dev, &bridge);
    return pcibios_set_irq_routing(bridge, pin - 1, irq);
}

#endif

/**
 * @brief  探测 Intel 路由器并按设备 ID 填充 PIIX/ICH 的 get/set 回调
 *
 *  若系统中存在 440GX（其专有 PIRQ 路由器不使用）则直接失配；
 *  匹配已知 PIIX/ICH 及 LPC 系列设备 ID 范围。
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int intel_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    static struct pci_device_id __initdata pirq_440gx[] = {
        {PCI_DEVICE(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443GX_0)},
        {PCI_DEVICE(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82443GX_2)},
        {},
    };

    /* 440GX has a proprietary PIRQ router -- don't use it */
    if (pci_dev_present(pirq_440gx)) {
        return 0;
    }

    switch (device) {
        case PCI_DEVICE_ID_INTEL_82371FB_0:
        case PCI_DEVICE_ID_INTEL_82371SB_0:
        case PCI_DEVICE_ID_INTEL_82371AB_0:
        case PCI_DEVICE_ID_INTEL_82371MX:
        case PCI_DEVICE_ID_INTEL_82443MX_0:
        case PCI_DEVICE_ID_INTEL_82801AA_0:
        case PCI_DEVICE_ID_INTEL_82801AB_0:
        case PCI_DEVICE_ID_INTEL_82801BA_0:
        case PCI_DEVICE_ID_INTEL_82801BA_10:
        case PCI_DEVICE_ID_INTEL_82801CA_0:
        case PCI_DEVICE_ID_INTEL_82801CA_12:
        case PCI_DEVICE_ID_INTEL_82801DB_0:
        case PCI_DEVICE_ID_INTEL_82801E_0:
        case PCI_DEVICE_ID_INTEL_82801EB_0:
        case PCI_DEVICE_ID_INTEL_ESB_1:
        case PCI_DEVICE_ID_INTEL_ICH6_0:
        case PCI_DEVICE_ID_INTEL_ICH6_1:
        case PCI_DEVICE_ID_INTEL_ICH7_0:
        case PCI_DEVICE_ID_INTEL_ICH7_1:
        case PCI_DEVICE_ID_INTEL_ICH7_30:
        case PCI_DEVICE_ID_INTEL_ICH7_31:
        case PCI_DEVICE_ID_INTEL_TGP_LPC:
        case PCI_DEVICE_ID_INTEL_ESB2_0:
        case PCI_DEVICE_ID_INTEL_ICH8_0:
        case PCI_DEVICE_ID_INTEL_ICH8_1:
        case PCI_DEVICE_ID_INTEL_ICH8_2:
        case PCI_DEVICE_ID_INTEL_ICH8_3:
        case PCI_DEVICE_ID_INTEL_ICH8_4:
        case PCI_DEVICE_ID_INTEL_ICH9_0:
        case PCI_DEVICE_ID_INTEL_ICH9_1:
        case PCI_DEVICE_ID_INTEL_ICH9_2:
        case PCI_DEVICE_ID_INTEL_ICH9_3:
        case PCI_DEVICE_ID_INTEL_ICH9_4:
        case PCI_DEVICE_ID_INTEL_ICH9_5:
        case PCI_DEVICE_ID_INTEL_EP80579_0:
        case PCI_DEVICE_ID_INTEL_ICH10_0:
        case PCI_DEVICE_ID_INTEL_ICH10_1:
        case PCI_DEVICE_ID_INTEL_ICH10_2:
        case PCI_DEVICE_ID_INTEL_ICH10_3:
        case PCI_DEVICE_ID_INTEL_PATSBURG_LPC_0:
        case PCI_DEVICE_ID_INTEL_PATSBURG_LPC_1:
            r->name = "PIIX/ICH";
            r->get  = pirq_piix_get;
            r->set  = pirq_piix_set;
            return 1;
        default:
            break;
    }

    if ((device >= PCI_DEVICE_ID_INTEL_5_3400_SERIES_LPC_MIN && device <= PCI_DEVICE_ID_INTEL_5_3400_SERIES_LPC_MAX) ||
        (device >= PCI_DEVICE_ID_INTEL_COUGARPOINT_LPC_MIN && device <= PCI_DEVICE_ID_INTEL_COUGARPOINT_LPC_MAX) ||
        (device >= PCI_DEVICE_ID_INTEL_DH89XXCC_LPC_MIN && device <= PCI_DEVICE_ID_INTEL_DH89XXCC_LPC_MAX) ||
        (device >= PCI_DEVICE_ID_INTEL_PANTHERPOINT_LPC_MIN && device <= PCI_DEVICE_ID_INTEL_PANTHERPOINT_LPC_MAX)) {
        r->name = "PIIX/ICH";
        r->get  = pirq_piix_get;
        r->set  = pirq_piix_set;
        return 1;
    }

    return 0;
}

/**
 * @brief  探测 VIA 路由器并按设备 ID 填充对应的 get/set 回调
 *
 *  对 82C586 兼容 ID 做错误 BIOS 上报的修正（依据路由器实际设备
 *  ID 改写为 82C686/8235/8237），再匹配 586 或其它 VIA 南桥。
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（用于读取真实设备 ID 做修正）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int via_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    /* FIXME: We should move some of the quirk fixup stuff here */

    /*
     * workarounds for some buggy BIOSes
     */
    if (device == PCI_DEVICE_ID_VIA_82C586_0) {
        switch (router->devid) {
            case PCI_DEVICE_ID_VIA_82C686:
                /*
                 * Asus k7m bios wrongly reports 82C686A
                 * as 586-compatible
                 */
                device = PCI_DEVICE_ID_VIA_82C686;
                break;

            case PCI_DEVICE_ID_VIA_8235:
                /**
                 * Asus a7v-x bios wrongly reports 8235
                 * as 586-compatible
                 */
                device = PCI_DEVICE_ID_VIA_8235;
                break;

            case PCI_DEVICE_ID_VIA_8237:
                /**
                 * Asus a7v600 bios wrongly reports 8237
                 * as 586-compatible
                 */
                device = PCI_DEVICE_ID_VIA_8237;
                break;
            default:
                break;
        }
    }

    switch (device) {
        case PCI_DEVICE_ID_VIA_82C586_0:
            r->name = "VIA";
            r->get  = pirq_via586_get;
            r->set  = pirq_via586_set;
            return 1;

        case PCI_DEVICE_ID_VIA_82C596:
        case PCI_DEVICE_ID_VIA_82C686:
        case PCI_DEVICE_ID_VIA_8231:
        case PCI_DEVICE_ID_VIA_8233A:
        case PCI_DEVICE_ID_VIA_8235:
        case PCI_DEVICE_ID_VIA_8237:
            /* FIXME: add new ones for 8233/5 */
            r->name = "VIA";
            r->get  = pirq_via_get;
            r->set  = pirq_via_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 VLSI 路由器（仅匹配 82C534）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int vlsi_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_VLSI_82C534:
            r->name = "VLSI 82C534";
            r->get  = pirq_vlsi_get;
            r->set  = pirq_vlsi_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 ServerWorks 路由器（匹配 OSB4/CSB5）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int serverworks_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_SERVERWORKS_OSB4:
        case PCI_DEVICE_ID_SERVERWORKS_CSB5:
            r->name = "ServerWorks";
            r->get  = pirq_serverworks_get;
            r->set  = pirq_serverworks_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 SiS 路由器（仅匹配 503 南桥）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int sis_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    if (device != PCI_DEVICE_ID_SI_503) {
        return 0;
    }

    r->name = "SIS";
    r->get  = pirq_sis_get;
    r->set  = pirq_sis_set;
    return 1;
}

/**
 * @brief  探测 Cyrix/NatSemi 路由器（仅匹配 5520）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int cyrix_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_CYRIX_5520:
            r->name = "NatSemi";
            r->get  = pirq_cyrix_get;
            r->set  = pirq_cyrix_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 OPTI 路由器（仅匹配 82C700）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int opti_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_OPTI_82C700:
            r->name = "OPTI";
            r->get  = pirq_opti_get;
            r->set  = pirq_opti_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 ITE 路由器（仅匹配 IT8330G）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int ite_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_ITE_IT8330G_0:
            r->name = "ITE";
            r->get  = pirq_ite_get;
            r->set  = pirq_ite_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 ALI 路由器（匹配 M1533/M1563）并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int ali_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_AL_M1533:
        case PCI_DEVICE_ID_AL_M1563:
            r->name = "ALI";
            r->get  = pirq_ali_get;
            r->set  = pirq_ali_set;
            return 1;
        default:
            break;
    }

    return 0;
}

/**
 * @brief  探测 AMD 路由器并按设备 ID 设置 AMD756/766/768 名称与回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int amd_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_AMD_VIPER_740B:
            r->name = "AMD756";
            break;

        case PCI_DEVICE_ID_AMD_VIPER_7413:
            r->name = "AMD766";
            break;

        case PCI_DEVICE_ID_AMD_VIPER_7443:
            r->name = "AMD768";
            break;

        default:
            return 0;
    }

    r->get = pirq_amd756_get;
    r->set = pirq_amd756_set;
    return 1;
}

/**
 * @brief  探测 PicoPower PT86C523 路由器并填充 get/set 回调
 *
 * @param[out] r       命中时填入名称与 get/set 回调的路由器描述符
 * @param[in]  router  路由器 PCI 设备（本实现未使用）
 * @param[in]  device  用于匹配的路由器设备 ID
 *
 * @return 匹配成功返回 1，否则返回 0
 */
static __init int pico_router_probe(struct irq_router *r, struct pci_dev *router, uint16_t device)
{
    switch (device) {
        case PCI_DEVICE_ID_PICOPOWER_PT86C523:
            r->name = "PicoPower PT86C523";
            r->get  = pirq_pico_get;
            r->set  = pirq_pico_set;
            return 1;

        case PCI_DEVICE_ID_PICOPOWER_PT86C523BBP:
            r->name = "PicoPower PT86C523 rev. BB+";
            r->get  = pirq_pico_get;
            r->set  = pirq_pico_set;
            return 1;
        default:
            break;
    }

    return 0;
}

static __initdata struct irq_router_handler pirq_routers[] = {
    {PCI_VENDOR_ID_INTEL,       intel_router_probe      },
    {PCI_VENDOR_ID_AL,          ali_router_probe        },
    {PCI_VENDOR_ID_ITE,         ite_router_probe        },
    {PCI_VENDOR_ID_VIA,         via_router_probe        },
    {PCI_VENDOR_ID_OPTI,        opti_router_probe       },
    {PCI_VENDOR_ID_SI,          sis_router_probe        },
    {PCI_VENDOR_ID_CYRIX,       cyrix_router_probe      },
    {PCI_VENDOR_ID_VLSI,        vlsi_router_probe       },
    {PCI_VENDOR_ID_SERVERWORKS, serverworks_router_probe},
    {PCI_VENDOR_ID_AMD,         amd_router_probe        },
    {PCI_VENDOR_ID_PICOPOWER,   pico_router_probe       },
    /* Someone with docs needs to add the ATI Radeon IGP */
    {0,                         NULL                    }
};
static struct irq_router pirq_router;
static struct pci_dev   *pirq_router_dev;

/*
 *  FIXME: should we have an option to say "generic for
 *  chipset" ?
 */

/**
 * @brief  依据 IRQ 路由表头声明的厂商/设备查找并探测 PIRQ 路由器
 *
 *  先在 pirq_routers[] 中按路由表声明的厂商探测，未命中则回退按
 *  路由器设备自身的厂商/设备 ID 探测，结果同时记录到全局
 *  pirq_router 与 pirq_router_dev。
 *
 * @param[out] r  填入探测到的路由器名称及 get/set 回调
 */
static void __init pirq_find_router(struct irq_router *r)
{
    struct irq_routing_table  *rt = pirq_table;
    struct irq_router_handler *h;

#ifdef CONFIG_PCI_BIOS

    if (!rt->signature) {
        printk(KERN_INFO "PCI: Using BIOS for IRQ routing\n");
        r->set  = pirq_bios_set;
        r->name = "BIOS";
        return;
    }

#endif

    /* Default unless a driver reloads it */
    r->name = "default";
    r->get  = NULL;
    r->set  = NULL;

    DBG(KERN_DEBUG "PCI: Attempting to find IRQ router for [%04x:%04x]\n", rt->rtr_vendor, rt->rtr_device);

    pirq_router_dev = pci_get_bus_and_slot(rt->rtr_bus, rt->rtr_devfn);

    if (!pirq_router_dev) {
        DBG(KERN_DEBUG "PCI: Interrupt router not found at "
                       "%02x:%02x\n",
            rt->rtr_bus, rt->rtr_devfn);
        return;
    }

    for (h = pirq_routers; h->vendor; h++) {
        /* First look for a router match */
        if (rt->rtr_vendor == h->vendor && h->probe(r, pirq_router_dev, rt->rtr_device)) {
            break;
        }

        /* Fall back to a device match */
        if (pirq_router_dev->vendor == h->vendor && h->probe(r, pirq_router_dev, pirq_router_dev->devid)) {
            break;
        }
    }

    dev_info(&pirq_router_dev->dev, "%s IRQ router [%04x:%04x]\n", pirq_router.name, pirq_router_dev->vendor, pirq_router_dev->devid);

    /* The device remains referenced for the kernel lifetime */
}

/**
 * @brief  在 IRQ 路由表中查找设备对应的路由表项
 *
 *  以总线号加 PCI 槽位号作为匹配条件遍历路由表所有表项。
 *
 * @param[in]  dev  要查找路由表项的 PCI 设备
 *
 * @return 找到返回对应的 irq_info 表项指针，否则返回 NULL
 */
static struct irq_info *pirq_get_info(struct pci_dev *dev)
{
    struct irq_routing_table *rt      = pirq_table;
    int                       entries = (rt->size - sizeof(struct irq_routing_table)) / sizeof(struct irq_info);
    struct irq_info          *info;

    for (info = rt->slots; entries--; info++) {
        if (info->bus == dev->bus->number && PCI_SLOT(info->devfn) == PCI_SLOT(dev->devfn)) {
            return info;
        }
    }

    return NULL;
}

/**
 * @brief  依据 PIRQ 路由表为 PCI 设备的中断引脚查找（并按需分配）系统 IRQ
 *
 *  读取设备中断引脚，经路由器 get/set 回调确定或写入 IRQ，处理
 *  HP/Acer BIOS 已知问题，并把同一 PIRQ 上的其它设备一并更新。
 *
 * @param[in]      dev     待查找 IRQ 的 PCI 设备，命中后更新其 irq 字段
 * @param[in]      assign  非 0 时允许在候选掩码内挑选空闲 IRQ 并写入路由器
 *
 * @return 成功路由返回 1；无中断引脚、使用 IO-APIC、无路由表、
 *         表项缺失或找不到可用 IRQ 时返回 0
 */
static int pcibios_lookup_irq(struct pci_dev *dev, int assign)
{
    uint8_t            pin;
    struct irq_info   *info;
    int                i, pirq, newirq;
    int                irq = 0;
    uint32_t           mask;
    struct irq_router *r    = &pirq_router;
    struct pci_dev    *dev2 = NULL;
    char              *msg  = NULL;

    /* Find IRQ pin */
    pci_read_config_byte(dev, PCI_INTERRUPT_PIN, &pin);

    if (!pin) {
        dev_dbg(&dev->dev, "no interrupt pin\n");
        return 0;
    }

    if (io_apic_assign_pci_irqs) {
        return 0;
    }

    /* Find IRQ routing entry */

    if (!pirq_table) {
        return 0;
    }

    info = pirq_get_info(dev);

    if (!info) {
        dev_dbg(&dev->dev, "PCI INT %c not found in routing table\n", 'A' + pin - 1);
        return 0;
    }

    pirq = info->irq[pin - 1].link;
    mask = info->irq[pin - 1].bitmap;

    if (!pirq) {
        dev_dbg(&dev->dev, "PCI INT %c not routed\n", 'A' + pin - 1);
        return 0;
    }

    dev_dbg(&dev->dev, "PCI INT %c -> PIRQ %02x, mask %04x, excl %04x", 'A' + pin - 1, pirq, mask, pirq_table->exclusive_irqs);
    mask &= pcibios_irq_mask;

    /* Work around broken HP Pavilion Notebooks which assign USB to
       IRQ 9 even though it is actually wired to IRQ 11 */

    if (broken_hp_bios_irq9 && pirq == 0x59 && dev->irq == 9) {
        dev->irq = 11;
        pci_write_config_byte(dev, PCI_INTERRUPT_LINE, 11);
        r->set(pirq_router_dev, dev, pirq, 11);
    }

    /* same for Acer Travelmate 360, but with CB and irq 11 -> 10 */
    if (acer_tm360_irqrouting && dev->irq == 11 && dev->vendor == PCI_VENDOR_ID_O2) {
        pirq     = 0x68;
        mask     = 0x400;
        dev->irq = r->get(pirq_router_dev, dev, pirq);
        pci_write_config_byte(dev, PCI_INTERRUPT_LINE, dev->irq);
    }

    /*
     * Find the best IRQ to assign: use the one
     * reported by the device if possible.
     */
    newirq = dev->irq;

    if (newirq && !((1 << newirq) & mask)) {
        if (pci_probe & PCI_USE_PIRQ_MASK) {
            newirq = 0;
        } else {
            dev_warn(
                &dev->dev,
                "IRQ %d doesn't match PIRQ mask "
                "%#x; try pci=usepirqmask\n",
                newirq, mask);
        }
    }

    if (!newirq && assign) {
        for (i = 0; i < 16; i++) {
            if (!(mask & (1 << i))) {
                continue;
            }

            if (pirq_penalty[i] < pirq_penalty[newirq] && can_request_irq(i, IRQF_SHARED)) {
                newirq = i;
            }
        }
    }

    dev_dbg(&dev->dev, "PCI INT %c -> newirq %d", 'A' + pin - 1, newirq);

    /* Check if it is hardcoded */
    if ((pirq & 0xf0) == 0xf0) {
        irq = pirq & 0xf;
        msg = "hardcoded";
    } else if (r->get && (irq = r->get(pirq_router_dev, dev, pirq)) && ((!(pci_probe & PCI_USE_PIRQ_MASK)) || ((1 << irq) & mask))) {
        msg = "found";
        eisa_set_level_irq(irq);
    } else if (newirq && r->set && (dev->class >> 8) != PCI_CLASS_DISPLAY_VGA) {
        if (r->set(pirq_router_dev, dev, pirq, newirq)) {
            eisa_set_level_irq(newirq);
            msg = "assigned";
            irq = newirq;
        }
    }

    if (!irq) {
        if (newirq && mask == (1 << newirq)) {
            msg = "guessed";
            irq = newirq;
        } else {
            dev_dbg(&dev->dev, "can't route interrupt\n");
            return 0;
        }
    }

    dev_info(&dev->dev, "%s PCI INT %c -> IRQ %d\n", msg, 'A' + pin - 1, irq);

    /* Update IRQ for all devices with the same pirq value */
    for_each_pci_dev(dev2)
    {
        pci_read_config_byte(dev2, PCI_INTERRUPT_PIN, &pin);

        if (!pin) {
            continue;
        }

        info = pirq_get_info(dev2);

        if (!info) {
            continue;
        }

        if (info->irq[pin - 1].link == pirq) {
            /*
             * We refuse to override the dev->irq
             * information. Give a warning!
             */
            if (dev2->irq && dev2->irq != irq && (!(pci_probe & PCI_USE_PIRQ_MASK) || ((1 << dev2->irq) & mask))) {
#ifndef CONFIG_PCI_MSI
                dev_info(
                    &dev2->dev,
                    "IRQ routing conflict: "
                    "have IRQ %d, want IRQ %d\n",
                    dev2->irq, irq);
#endif
                continue;
            }

            dev2->irq = irq;
            pirq_penalty[irq]++;

            if (dev != dev2) {
                dev_info(&dev->dev, "sharing IRQ %d with %s\n", irq, pci_name(dev2));
            }
        }
    }
    return 1;
}

/**
 * @brief 修正 PCI 设备的中断号并统计 IRQ 使用惩罚值
 *
 * @details 第一轮遍历所有 PCI 设备：把超出 16 的非法 IRQ 清零；若某 IRQ 已被
 *          PCI 设备占用则清除其 ISA 惩罚值，否则累加惩罚值，用于后续仲裁。
 *          若 io_apic_assign_pci_irqs 为真（由 IO-APIC 统一分配），到此即返回；
 *          否则再遍历一次，对已配置中断引脚但 irq 仍为 0 的设备调用
 *          pcibios_lookup_irq() 从 PIRQ 路由表推断中断号并写回 dev->irq。
 */
void __init pcibios_fixup_irqs(void)
{
    struct pci_dev *dev = NULL;
    uint8_t         pin;

    DBG(KERN_DEBUG "PCI: IRQ fixup\n");
    for_each_pci_dev(dev)
    {
        /*
         * If the BIOS has set an out of range IRQ number, just
         * ignore it.  Also keep track of which IRQ's are
         * already in use.
         */
        if (dev->irq >= 16) {
            dev_dbg(&dev->dev, "ignoring bogus IRQ %d\n", dev->irq);
            dev->irq = 0;
        }

        /*
         * If the IRQ is already assigned to a PCI device,
         * ignore its ISA use penalty
         */
        if (pirq_penalty[dev->irq] >= 100 && pirq_penalty[dev->irq] < 100000) {
            pirq_penalty[dev->irq] = 0;
        }

        pirq_penalty[dev->irq]++;
    }

    if (io_apic_assign_pci_irqs) {
        return;
    }

    dev = NULL;
    for_each_pci_dev(dev)
    {
        pci_read_config_byte(dev, PCI_INTERRUPT_PIN, &pin);

        if (!pin) {
            continue;
        }

        /*
         * Still no IRQ? Try to lookup one...
         */
        if (!dev->irq) {
            pcibios_lookup_irq(dev, 0);
        }
    }
}

/*
 * Work around broken HP Pavilion Notebooks which assign USB to
 * IRQ 9 even though it is actually wired to IRQ 11
 */
/**
 * @brief  标记 HP Pavilion 笔记本 BIOS 的 USB IRQ 9 路由错误
 *
 *  首次匹配时置位 broken_hp_bios_irq9 并打印提示信息。
 *
 * @param[in]  d  触发本回调的 DMI 系统匹配信息（提供机型名称）
 *
 * @return 恒返回 0（不终止后续 DMI 表匹配）
 */
static int __init fix_broken_hp_bios_irq9(const struct dmi_system_id *d)
{
    if (!broken_hp_bios_irq9) {
        broken_hp_bios_irq9 = 1;
        printk(KERN_INFO "%s detected - fixing broken IRQ routing\n", d->ident);
    }

    return 0;
}

/*
 * Work around broken Acer TravelMate 360 Notebooks which assign
 * Cardbus to IRQ 11 even though it is actually wired to IRQ 10
 */
/**
 * @brief  标记 Acer TravelMate 360 笔记本 BIOS 的 Cardbus IRQ 路由错误
 *
 *  首次匹配时置位 acer_tm360_irqrouting 并打印提示信息。
 *
 * @param[in]  d  触发本回调的 DMI 系统匹配信息（提供机型名称）
 *
 * @return 恒返回 0（不终止后续 DMI 表匹配）
 */
static int __init fix_acer_tm360_irqrouting(const struct dmi_system_id *d)
{
    if (!acer_tm360_irqrouting) {
        acer_tm360_irqrouting = 1;
        printk(KERN_INFO "%s detected - fixing broken IRQ routing\n", d->ident);
    }

    return 0;
}

static struct dmi_system_id __initdata pciirq_dmi_table[] = {
    {
     .callback = fix_broken_hp_bios_irq9,
     .ident    = "HP Pavilion N5400 Series Laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Hewlett-Packard"),
                DMI_MATCH(DMI_BIOS_VERSION, "GE.M1.03"),
                DMI_MATCH(DMI_PRODUCT_VERSION, "HP Pavilion Notebook Model GE"),
                DMI_MATCH(DMI_BOARD_VERSION, "OmniBook N32N-736"),
            }, },
    {
     .callback = fix_acer_tm360_irqrouting,
     .ident    = "Acer TravelMate 36x Laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "Acer"),
                DMI_MATCH(DMI_PRODUCT_NAME, "TravelMate 360"),
            }, },
    {}
};

/**
 * @brief PCI 中断路由初始化
 *
 * @details 无 raw_pci_ops 时直接返回；否则先应用 DMI 修正表，再在
 *          0xF0000-0xFFFFF 及 BIOS 提供的地址中查找 PIRQ 路由表，找不到且允许
 *          BIOS 中断扫描时通过 PCI BIOS 获取。取得路由表后：调用
 *          pirq_peer_trick() 探测对等总线、识别 PIRQ 路由器，并按
 *          exclusive_irqs 位图为未独占的 IRQ 增加惩罚值；若使用 IO-APIC 则丢弃
 *          该路由表；最后在 pci=routeirq 时对所有设备调用 pirq_enable_irq()。
 */
void __init pcibios_irq_init(void)
{
    DBG(KERN_DEBUG "PCI: IRQ init\n");

    if (raw_pci_ops == NULL) {
        return;
    }

    dmi_check_system(pciirq_dmi_table);

    pirq_table = pirq_find_routing_table();

#ifdef CONFIG_PCI_BIOS

    if (!pirq_table && (pci_probe & PCI_BIOS_IRQ_SCAN)) {
        pirq_table = pcibios_get_irq_routing_table();
    }

#endif

    if (pirq_table) {
        pirq_peer_trick();
        pirq_find_router(&pirq_router);

        if (pirq_table->exclusive_irqs) {
            int i;

            for (i = 0; i < 16; i++) {
                if (!(pirq_table->exclusive_irqs & (1 << i))) {
                    pirq_penalty[i] += 100;
                }
            }
        }

        /*
         * If we're using the I/O APIC, avoid using the PCI IRQ
         * routing table
         */
        if (io_apic_assign_pci_irqs) {
            pirq_table = NULL;
        }
    }

#if 0
    x86_init.pci.fixup_irqs();
#endif

    if (io_apic_assign_pci_irqs && pci_routeirq) {
        struct pci_dev *dev = NULL;
        /*
         * PCI IRQ routing is set up by pci_enable_device(), but we
         * also do it here in case there are still broken drivers that
         * don't use pci_enable_device().
         */
        printk(KERN_INFO "PCI: Routing PCI interrupts for all devices because \"pci=routeirq\" specified\n");
        for_each_pci_dev(dev) pirq_enable_irq(dev);
    }
}

/**
 * @brief  对 ISA 中断施加惩罚值，降低其被分配给 PCI 设备的倾向
 *
 *  ISAPnP 设备上报的候选 IRQ 会累加惩罚：活跃中断加重罚，
 *  非活跃加轻罚；仅 IRQ 0-15 有效。
 *
 * @param[in]  irq     ISA 中断号（超出 0-15 时不做处理）
 * @param[in]  active  非 0 表示该中断正在使用，惩罚 +1000，否则 +100
 */
static void pirq_penalize_isa_irq(int irq, int active)
{
    /*
     *  If any ISAPnP device reports an IRQ in its list of possible
     *  IRQ's, we try to avoid assigning it to PCI devices.
     */
    if (irq < 16) {
        if (active) {
            pirq_penalty[irq] += 1000;
        } else {
            pirq_penalty[irq] += 100;
        }
    }
}

/**
 * @brief  ISA 中断惩罚入口函数，当前直接转调 pirq_penalize_isa_irq()
 *
 *  ACPI 分支（acpi_penalize_isa_irq）已被禁用。
 *
 * @param[in]  irq     ISA 中断号
 * @param[in]  active  非 0 表示该中断正在使用
 */
void pcibios_penalize_isa_irq(int irq, int active)
{
#ifdef CONFIG_ACPI
#if 0

    if (!acpi_noirq)
        acpi_penalize_isa_irq(irq, active);
    else
#endif
#endif
    pirq_penalize_isa_irq(irq, active);
}

/**
 * @brief  使能 PCI 设备中断：先尝试 PIRQ 路由查找，失败后经
 *         IO-APIC/BIOS 等途径补齐 dev->irq
 *
 * @param[in]  dev  要使能中断的 PCI 设备，成功时更新其 irq 字段
 *
 * @return 当前实现各分支均返回 0（成功）；找不到 IRQ 时仅打印
 *         告警而不返回错误码
 */
static int pirq_enable_irq(struct pci_dev *dev)
{
    uint8_t pin = 0;

    pci_read_config_byte(dev, PCI_INTERRUPT_PIN, &pin);

    if (pin && !pcibios_lookup_irq(dev, 1)) {
        char *msg = "";

        if (!io_apic_assign_pci_irqs && dev->irq) {
            return 0;
        }

        if (io_apic_assign_pci_irqs) {
#ifdef CONFIG_X86_IO_APIC
            struct pci_dev *temp_dev;
            int             irq;

            if (dev->irq_managed && dev->irq > 0) {
                return 0;
            }

            irq      = IO_APIC_get_PCI_irq_vector(dev->bus->number, PCI_SLOT(dev->devfn), pin - 1);
            /*
             * Busses behind bridges are typically not listed in the MP-table.
             * In this case we have to look up the IRQ based on the parent bus,
             * parent slot, and pin number. The SMP code detects such bridged
             * busses itself so we should get into this branch reliably.
             */
            temp_dev = dev;

            while (irq < 0 && dev->bus->parent) { /* go back to the bridge */
                struct pci_dev *bridge = dev->bus->self;

                pin                    = pci_swizzle_interrupt_pin(dev, pin);
                irq                    = IO_APIC_get_PCI_irq_vector(bridge->bus->number, PCI_SLOT(bridge->devfn), pin - 1);

                if (irq >= 0) {
                    dev_warn(
                        &dev->dev,
                        "using bridge %s "
                        "INT %c to get IRQ %d\n",
                        pci_name(bridge), 'A' + pin - 1, irq);
                }

                dev = bridge;
            }

            dev = temp_dev;

            if (irq >= 0) {
                dev->irq_managed = 1;
                dev->irq         = irq;
                dev_info(
                    &dev->dev,
                    "PCI->APIC IRQ transform: "
                    "INT %c -> IRQ %d\n",
                    'A' + pin - 1, irq);
                return 0;
            } else {
                msg = "; probably buggy MP table";
            }

#endif
        } else if (pci_probe & PCI_BIOS_IRQ_SCAN) {
            msg = "";
        } else {
            msg = "; please try using pci=biosirq";
        }

        /*
         * With IDE legacy devices the IRQ lookup failure is not
         * a problem..
         */
        if (dev->class >> 8 == PCI_CLASS_STORAGE_IDE && !(dev->class & 0x5)) {
            return 0;
        }

        dev_warn(&dev->dev, "can't find IRQ for PCI INT %c%s\n", 'A' + pin - 1, msg);
    }

    return 0;
}

/**
 * @brief  判断设备当前是否应保留其中断映射（电源管理场景）
 *
 * @param[in]  dev  待检查的设备
 *
 * @return 启用 CONFIG_PM 时，设备处于 PM 准备或挂起流程中返回
 *         true；其余情况（含未启用 CONFIG_PM）返回 false
 */
bool mp_should_keep_irq(struct device *dev)
{
#ifdef CONFIG_PM

    if (dev->power.is_prepared) {
        return true;
    }

    if (dev->power.runtime_status == RPM_SUSPENDING) {
        return true;
    }

#endif

    return false;
}

/**
 * @brief  关闭 PCI 设备中断：解除其 IO-APIC 中断映射并清零 irq
 *
 *  仅当使用 IO-APIC 分配、设备 IRQ 受管且已分配、且电源管理
 *  不要求保留（mp_should_keep_irq 为假）时才执行解映射。
 *
 * @param[in]  dev  要关闭中断的 PCI 设备
 */
static void pirq_disable_irq(struct pci_dev *dev)
{
    if (io_apic_assign_pci_irqs && !mp_should_keep_irq(&dev->dev) && dev->irq_managed && dev->irq) {
        mp_unmap_irq(dev->irq);
        dev->irq         = 0;
        dev->irq_managed = 0;
    }
}
