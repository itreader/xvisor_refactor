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
 * @file pcbios.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * BIOS32 and PCI BIOS handling.
 */

#include <asm/cacheflush.h>
#include <asm/pci-functions.h>
#include <asm/pci_x86.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

/* BIOS32 signature: "_32_" */
#define BIOS32_SIGNATURE      (('_' << 0) + ('3' << 8) + ('2' << 16) + ('_' << 24))

/* PCI signature: "PCI " */
#define PCI_SIGNATURE         (('P' << 0) + ('C' << 8) + ('I' << 16) + (' ' << 24))

/* PCI service signature: "$PCI" */
#define PCI_SERVICE           (('$' << 0) + ('P' << 8) + ('C' << 16) + ('I' << 24))

/* PCI BIOS hardware mechanism flags */
#define PCIBIOS_HW_TYPE1      0x01
#define PCIBIOS_HW_TYPE2      0x02
#define PCIBIOS_HW_TYPE1_SPEC 0x10
#define PCIBIOS_HW_TYPE2_SPEC 0x20

int pcibios_enabled;

/**
 * @brief 把 PCI BIOS 服务区标记为可执行并记录已启用 PCI BIOS
 *
 * @details 置 pcibios_enabled 后，把 BIOS_BEGIN 到 BIOS_END（0xE0000-0xFFFFF）
 *          对应的页改为可执行，因为经 BIOS32 服务目录进入的实模式/16 位
 *          BIOS 代码需要在该区间取指；若 CPU 支持 NX 位则额外打印提示，
 *          说明该区域同时可写可执行。
 */
static inline void set_bios_x(void)
{
    pcibios_enabled = 1;
    set_memory_x(PAGE_OFFSET + BIOS_BEGIN, (BIOS_END - BIOS_BEGIN) >> PAGE_SHIFT);

    if (__supported_pte_mask & _PAGE_NX) {
        printk(KERN_INFO "PCI : PCI BIOS area is rw and x. Use pci=nobios if you want it NX.\n");
    }
}

/*
 * This is the standard structure used to identify the entry point
 * to the BIOS32 Service Directory, as documented in
 *  Standard BIOS 32-bit Service Directory Proposal
 *  Revision 0.4 May 24, 1993
 *  Phoenix Technologies Ltd.
 *  Norwood, MA
 * and the PCI BIOS specification.
 */

union bios32 {
    struct {
        uint64_t      signature;   /* _32_ */
        uint64_t      entry;       /* 32 bit physical address */
        unsigned char revision;    /* Revision level, 0 */
        unsigned char length;      /* Length in paragraphs should be 01 */
        unsigned char checksum;    /* All bytes must add up to zero */
        unsigned char reserved[5]; /* Must be zero */
    } fields;

    char chars[16];
};

/*
 * Physical address of the service directory.  I don't know if we're
 * allowed to have more than one of these or not, so just in case
 * we'll make pcibios_present() take a memory start parameter and store
 * the array there.
 */

static struct {
    uint64_t       address;
    unsigned short segment;
} bios32_indirect __initdata = {0, __KERNEL_CS};

/**
 * @brief 通过 BIOS32 服务目录查询指定服务的入口点
 *
 * @param[in] service 32 位服务标识（如 PCI_SERVICE "$PCI"）
 *
 * @return 成功返回服务入口点地址（%ebx 段基址与 %edx 偏移之和）；
 *         服务不存在（返回码 0x80）或返回异常（BIOS bug）时返回 0
 *
 * @note 以 lcall 调用 bios32_indirect 记录的服务目录，全程关闭本地中断
 */
static uint64_t __init bios32_service(uint64_t service)
{
    unsigned char return_code; /* %al */
    uint64_t      address;     /* %ebx */
    uint64_t      length;      /* %ecx */
    uint64_t      entry;       /* %edx */
    uint64_t      flags;

    local_irq_save(flags);
    __asm__("lcall *(%%edi); cld" : "=a"(return_code), "=b"(address), "=c"(length), "=d"(entry) : "0"(service), "1"(0), "D"(&bios32_indirect));
    local_irq_restore(flags);

    switch (return_code) {
        case 0:
            return address + entry;

        case 0x80: /* Not present */
            printk(KERN_WARNING "bios32_service(0x%lx): not present\n", service);
            return 0;

        default: /* Shouldn't happen */
            printk(KERN_WARNING "bios32_service(0x%lx): returned 0x%x -- BIOS bug!\n", service, return_code);
            return 0;
    }
}

static struct {
    uint64_t       address;
    unsigned short segment;
} pci_indirect = {0, __KERNEL_CS};

static int pci_bios_present;

/**
 * @brief 探测并校验 PCI BIOS（PCIBIOS_PCI_BIOS_PRESENT 接口）
 *
 * @return PCI BIOS 存在且签名校验通过返回 1；服务入口缺失或 BIOS
 *         返回状态异常时返回 0
 *
 * @note 以 lcall 获取修订版本、最后总线号与硬件机制标志；pcibios_last_bus
 *       尚未确定时以 BIOS 返回值填充；CONFIG_PCI_DIRECT 开启时依据
 *       Type 1/Type 2 机制支持情况调整 pci_probe 探测位
 */
static int __init check_pcibios(void)
{
    uint32_t signature, eax, ebx, ecx;
    uint8_t  status, major_ver, minor_ver, hw_mech;
    uint64_t flags, pcibios_entry;

    if ((pcibios_entry = bios32_service(PCI_SERVICE))) {
        pci_indirect.address = pcibios_entry + PAGE_OFFSET;

        local_irq_save(flags);
        __asm__("lcall *(%%edi); cld\n\t"
                "jc 1f\n\t"
                "xor %%ah, %%ah\n"
                "1:"
                : "=d"(signature), "=a"(eax), "=b"(ebx), "=c"(ecx)
                : "1"(PCIBIOS_PCI_BIOS_PRESENT), "D"(&pci_indirect)
                : "memory");
        local_irq_restore(flags);

        status    = (eax >> 8) & 0xff;
        hw_mech   = eax & 0xff;
        major_ver = (ebx >> 8) & 0xff;
        minor_ver = ebx & 0xff;

        if (pcibios_last_bus < 0) {
            pcibios_last_bus = ecx & 0xff;
        }

        DBG("PCI: BIOS probe returned s=%02x hw=%02x ver=%02x.%02x l=%02x\n", status, hw_mech, major_ver, minor_ver, pcibios_last_bus);

        if (status || signature != PCI_SIGNATURE) {
            printk(KERN_ERR "PCI: BIOS BUG #%x[%08x] found\n", status, signature);
            return 0;
        }

        printk(KERN_INFO "PCI: PCI BIOS revision %x.%02x entry at 0x%lx, last bus=%d\n", major_ver, minor_ver, pcibios_entry, pcibios_last_bus);
#ifdef CONFIG_PCI_DIRECT

        if (!(hw_mech & PCIBIOS_HW_TYPE1)) {
            pci_probe &= ~PCI_PROBE_CONF1;
        }

        if (!(hw_mech & PCIBIOS_HW_TYPE2)) {
            pci_probe &= ~PCI_PROBE_CONF2;
        }

#endif
        return 1;
    }

    return 0;
}

/**
 * @brief 通过 PCI BIOS 读取设备配置空间
 *
 * @param[in] seg PCI 段号（仅支持 0，非零时触发 WARN_ON）
 * @param[in] bus 总线号（上限 255）
 * @param[in] devfn 设备与功能号合成值（上限 255）
 * @param[in] reg 配置空间寄存器偏移（上限 255，传统配置空间）
 * @param[in] len 访问宽度（字节），支持 1、2、4
 * @param[out] value 读取结果缓冲区指针，不可为空
 *
 * @return BIOS 调用成功返回 0；参数非法返回 -EINVAL；否则返回 BIOS
 *         错误码（%eax 高字节右移 8 位的结果）
 *
 * @note 1/2 字节读取结果会自行零扩展到 32 位，不信任 BIOS 已完成扩展；
 *       访问在 pci_config_lock 自旋锁保护下进行
 */
static int pci_bios_read(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    uint64_t result = 0;
    uint64_t flags;
    uint64_t bx = (bus << 8) | devfn;

    WARN_ON(seg);

    if (!value || (bus > 255) || (devfn > 255) || (reg > 255)) {
        return -EINVAL;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    switch (len) {
        case 1:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=c"(*value), "=a"(result)
                    : "1"(PCIBIOS_READ_CONFIG_BYTE), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            /*
             * Zero-extend the result beyond 8 bits, do not trust the
             * BIOS having done it:
             */
            *value &= 0xff;
            break;

        case 2:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=c"(*value), "=a"(result)
                    : "1"(PCIBIOS_READ_CONFIG_WORD), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            /*
             * Zero-extend the result beyond 16 bits, do not trust the
             * BIOS having done it:
             */
            *value &= 0xffff;
            break;

        case 4:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=c"(*value), "=a"(result)
                    : "1"(PCIBIOS_READ_CONFIG_DWORD), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return (int)((result & 0xff00) >> 8);
}

/**
 * @brief 通过 PCI BIOS 写入设备配置空间
 *
 * @param[in] seg PCI 段号（仅支持 0，非零时触发 WARN_ON）
 * @param[in] bus 总线号（上限 255）
 * @param[in] devfn 设备与功能号合成值（上限 255）
 * @param[in] reg 配置空间寄存器偏移（上限 255，传统配置空间）
 * @param[in] len 访问宽度（字节），支持 1、2、4
 * @param[in] value 待写入的配置值
 *
 * @return BIOS 调用成功返回 0；参数非法返回 -EINVAL；否则返回 BIOS
 *         错误码（%eax 高字节右移 8 位的结果）
 *
 * @note 访问在 pci_config_lock 自旋锁保护下进行；len 为其它值时不执行写入
 */
static int pci_bios_write(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    uint64_t result = 0;
    uint64_t flags;
    uint64_t bx = (bus << 8) | devfn;

    WARN_ON(seg);

    if ((bus > 255) || (devfn > 255) || (reg > 255)) {
        return -EINVAL;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    switch (len) {
        case 1:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=a"(result)
                    : "0"(PCIBIOS_WRITE_CONFIG_BYTE), "c"(value), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            break;

        case 2:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=a"(result)
                    : "0"(PCIBIOS_WRITE_CONFIG_WORD), "c"(value), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            break;

        case 4:
            __asm__("lcall *(%%esi); cld\n\t"
                    "jc 1f\n\t"
                    "xor %%ah, %%ah\n"
                    "1:"
                    : "=a"(result)
                    : "0"(PCIBIOS_WRITE_CONFIG_DWORD), "c"(value), "b"(bx), "D"((long)reg), "S"(&pci_indirect));
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);

    return (int)((result & 0xff00) >> 8);
}

/*
 * Function table for BIOS32 access
 */

static const struct pci_raw_ops pci_bios_access = {.read = pci_bios_read, .write = pci_bios_write};

/**
 * @brief 扫描定位 PCI BIOS 并返回其配置访问接口
 *
 * @return 找到可用的 BIOS32 目录且 PCI BIOS 探测通过时返回
 *         pci_bios_access 操作表指针；未发现或入口位于高地址不可用时返回 NULL
 *
 * @note 在 0xe0000-0xfffff 范围内扫描 BIOS32 签名结构，逐项校验长度、
 *       校验和与修订版本；命中后记录服务目录入口、开放 BIOS 区执行权限
 *       （set_bios_x）并调用 check_pcibios 验证 PCI 服务
 */
static const struct pci_raw_ops *__init pci_find_bios(void)
{
    union bios32 *check;
    unsigned char sum;
    int           i, length;

    /*
     * Follow the standard procedure for locating the BIOS32 Service
     * directory by scanning the permissible address range from
     * 0xe0000 through 0xfffff for a valid BIOS32 structure.
     */

    for (check = (union bios32 *)__va(0xe0000); check <= (union bios32 *)__va(0xffff0); ++check) {
        long sig;

        if (probe_kernel_address(&check->fields.signature, sig)) {
            continue;
        }

        if (check->fields.signature != BIOS32_SIGNATURE) {
            continue;
        }

        length = check->fields.length * 16;

        if (!length) {
            continue;
        }

        sum = 0;

        for (i = 0; i < length; ++i) {
            sum += check->chars[i];
        }

        if (sum != 0) {
            continue;
        }

        if (check->fields.revision != 0) {
            printk("PCI: unsupported BIOS32 revision %d at 0x%p\n", check->fields.revision, check);
            continue;
        }

        DBG("PCI: BIOS32 Service Directory structure at 0x%p\n", check);

        if (check->fields.entry >= 0x100000) {
            printk(
                "PCI: BIOS32 entry (0x%p) in high memory, "
                "cannot use.\n",
                check);
            return NULL;
        } else {
            uint64_t bios32_entry = check->fields.entry;
            DBG("PCI: BIOS32 Service Directory entry at 0x%lx\n", bios32_entry);
            bios32_indirect.address = bios32_entry + PAGE_OFFSET;
            set_bios_x();

            if (check_pcibios()) {
                return &pci_bios_access;
            }
        }

        break; /* Hopefully more than one BIOS32 cannot happen... */
    }

    return NULL;
}

/*
 *  BIOS Functions for IRQ Routing
 */

struct irq_routing_options {
    uint16_t         size;
    struct irq_info *table;
    uint16_t         segment;
} __attribute__((packed));

/**
 * @brief 通过 PCI BIOS 获取 IRQ 路由表
 *
 * @return 成功返回新分配的 irq_routing_table 指针（内含 BIOS 报告的
 *         插槽路由信息与独占中断数）；PCI BIOS 不存在、内存分配失败
 *         或 BIOS 返回错误时返回 NULL
 *
 * @note 先用一页临时缓冲接收路由表项，再复制进 kmalloc 分配的完整
 *       结构；无论成败均释放临时页
 */
struct irq_routing_table *pcibios_get_irq_routing_table(void)
{
    struct irq_routing_options opt;
    struct irq_routing_table  *rt = NULL;
    int                        ret, map;
    uint64_t                   page;

    if (!pci_bios_present) {
        return NULL;
    }

    page = __get_free_page(GFP_KERNEL);

    if (!page) {
        return NULL;
    }

    opt.table   = (struct irq_info *)page;
    opt.size    = PAGE_SIZE;
    opt.segment = __KERNEL_DS;

    DBG("PCI: Fetching IRQ routing table... ");
    __asm__("push %%es\n\t"
            "push %%ds\n\t"
            "pop  %%es\n\t"
            "lcall *(%%esi); cld\n\t"
            "pop %%es\n\t"
            "jc 1f\n\t"
            "xor %%ah, %%ah\n"
            "1:"
            : "=a"(ret), "=b"(map), "=m"(opt)
            : "0"(PCIBIOS_GET_ROUTING_OPTIONS), "1"(0), "D"((long)&opt), "S"(&pci_indirect), "m"(opt)
            : "memory");
    DBG("OK  ret=%d, size=%d, map=%x\n", ret, opt.size, map);

    if (ret & 0xff00) {
        printk(KERN_ERR "PCI: Error %02x when fetching IRQ routing table.\n", (ret >> 8) & 0xff);
    } else if (opt.size) {
        rt = kmalloc(sizeof(struct irq_routing_table) + opt.size, GFP_KERNEL);

        if (rt) {
            memset(rt, 0, sizeof(struct irq_routing_table));
            rt->size           = opt.size + sizeof(struct irq_routing_table);
            rt->exclusive_irqs = map;
            memcpy(rt->slots, (void *)page, opt.size);
            printk(KERN_INFO "PCI: Using BIOS Interrupt Routing Table\n");
        }
    }

    free_page(page);
    return rt;
}

EXPORT_SYMBOL(pcibios_get_irq_routing_table);

/**
 * @brief 通过 PCI BIOS 设置设备中断引脚的路由（PCIBIOS_SET_PCI_HW_INT）
 *
 * @param[in] dev 目标 PCI 设备，总线号与功能号合成后经 %bx 传给 BIOS
 * @param[in] pin 中断引脚索引（0-3），按 BIOS 接口约定加 10 编码进 %cl
 * @param[in] irq 目标 IRQ 号，编码进 %ch
 *
 * @return 路由设置成功返回 1；BIOS 返回错误码时返回 0
 */
int pcibios_set_irq_routing(struct pci_dev *dev, int pin, int irq)
{
    int ret;

    __asm__("lcall *(%%esi); cld\n\t"
            "jc 1f\n\t"
            "xor %%ah, %%ah\n"
            "1:"
            : "=a"(ret)
            : "0"(PCIBIOS_SET_PCI_HW_INT), "b"((dev->bus->number << 8) | dev->devfn), "c"((irq << 8) | (pin + 10)), "S"(&pci_indirect));
    return !(ret & 0xff00);
}

EXPORT_SYMBOL(pcibios_set_irq_routing);

/**
 * @brief 尝试使用 PCI BIOS 作为 PCI 配置空间访问方式
 *
 * @details 仅在探测标志包含 PCI_PROBE_BIOS 且 pci_find_bios() 成功找到
 *          BIOS32/PCI BIOS 服务目录时，安装 BIOS 版 raw_pci_ops 并置
 *          pci_bios_present；否则保持原有直接访问方式不变。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void __init pci_pcbios_init(void)
{
    if ((pci_probe & PCI_PROBE_BIOS) && ((raw_pci_ops = pci_find_bios()))) {
        pci_bios_present = 1;
    }
}
