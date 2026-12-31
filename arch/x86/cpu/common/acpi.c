/**
 * Copyright (c) 2012 Himanshu Chauhan.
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
 * @file acpi.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief ACPI parser.
 * Some part of the code for MADT and other SDT parsing
 * is taken, with some modifications, from MINIX3.
 *
 * My sincere thanks for MINIX3 developers.
 */

#include <acpi.h>
#include <arch_cpu.h>
#include <cpu_apic.h>
#include <cpu_features.h>
#include <cpu_mmu.h>
#include <libs/stringlib.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

struct acpi_search_area acpi_areas[] = {
    {"Extended BIOS Data Area (EBDA)", 0x0009FC00, 0x0009FFFF},
    {"BIOS Read-Only Memory",          0xE0000,    0xFFFFF   },
    {NULL,                             0,          0         },
};

/**
 * @brief 在已映射的 BIOS 区域内按 16 字节对齐步长搜索 RSDP 签名
 *
 * ACPI 规范要求 RSDP 落在 16 字节段落边界上，故循环每次递增 16 字节，
 * 用 memcmp() 比对 RSDP_SIGNATURE。
 *
 * @param vaddr 搜索区域的宿主虚拟地址（由物理区域映射而来）
 * @param size 搜索区域的字节大小
 * @return 找到 RSDP 时返回其虚拟地址；遍历完整个区域仍未匹配则返回 0
 */
static uint64_t __init locate_rsdp_in_area(virtual_addr_t vaddr, uint32_t size)
{
    virtual_addr_t addr;

    for (addr = vaddr; addr < (vaddr + size); addr += 16) {
        if (!memcmp((const void *)addr, RSDP_SIGNATURE, RSDP_SIGN_LEN)) {
            return addr;
        }
    }

    return 0;
}

/**
 * @brief 校验 ACPI 表的字节和校验和
 *
 * 按 ACPI 规范，把表的前 size 字节逐字节累加（忽略进位），合法表的
 * 校验和字段会使总和的低 8 位恰好为 0。
 *
 * @param tb 待校验的 ACPI 表头（按其后的原始字节参与累加）
 * @param size 参与累加的表字节长度
 * @return 校验通过（累加结果为 0）返回 0；否则返回 -1
 */
static int __init acpi_check_csum(struct acpi_sdt_hdr *tb, size_t size)
{
    uint8_t total = 0;
    int     i;

    for (i = 0; i < size; i++) {
        total += ((unsigned char *)tb)[i];
    }

    return total == 0 ? 0 : -1;
}

/**
 * @brief 比较 ACPI 表签名与目标签名
 *
 * 只比较 SDT_SIGN_LEN（4）字节，不做字符串长度检查，因此调用方需保证
 * 两处签名缓冲区至少含 4 字节有效数据。
 *
 * @param orig 表中读到的签名
 * @param match 期望匹配的签名
 * @return 签名一致返回 0；不一致返回 strncmp() 的非零差值
 */
static int __init acpi_check_signature(const char *orig, const char *match)
{
    return strncmp(orig, match, SDT_SIGN_LEN);
}

/**
 * @brief 从已映射的表地址读取并校验一张 ACPI SDT 表
 *
 * 先复制表头，比对签名与缓冲区大小，再复制整张表并校验字节和。若 tb 为
 * NULL，则仅读取表头以获知表长度（用于探测表大小）。
 *
 * @param sdt_va 表在宿主页面上的虚拟地址
 * @param tb 存放表内容的缓冲区；为 NULL 时只返回表长度不复制表体
 * @param size tb 缓冲区的可用字节数，必须不小于表头声明的 len
 * @param name 期望的表签名，同时用于错误信息打印
 * @return 成功返回实际读取的表长度（tb 为 NULL 时返回表头声明的长度）；
 *         签名不匹配、缓冲区过小或校验和错误时打印 ACPI 错误并返回
 *         VMM_ERR_FAIL（负值）
 */
static int __init acpi_read_sdt_at(void *sdt_va, struct acpi_sdt_hdr *tb, size_t size, const char *name)
{
    struct acpi_sdt_hdr hdr;

    /* if NULL is supplied, we only return the size of the table */
    if (tb == NULL) {
        memcpy(&hdr, sdt_va, sizeof(struct acpi_sdt_hdr));
        return hdr.len;
    }

    memcpy(tb, sdt_va, sizeof(struct acpi_sdt_hdr));

    if (acpi_check_signature((const char *)tb->signature, (const char *)name)) {
        vmm_printf("ACPI ERROR: acpi %s signature does not match\n", name);
        return VMM_ERR_FAIL;
    }

    if (size < tb->len) {
        vmm_printf("ACPI ERROR: acpi buffer too small for %s\n", name);
        return VMM_ERR_FAIL;
    }

    memcpy(tb, sdt_va, tb->len);

    if (acpi_check_csum(tb, tb->len)) {
        vmm_printf("ACPI ERROR: acpi %s checksum does not match\n", name);
        return VMM_ERR_FAIL;
    }

    return tb->len;
}

/**
 * @brief 在 MADT 表中按类型取第 idx 个条目
 *
 * 从 MADT 表头之后开始，依据每个条目的 struct acpi_madt_item_hdr 中的
 * length 字段逐项前移，直到表尾（hdr->hdr.len）。
 *
 * @param hdr MADT（ACPI 签名 APIC）表头指针
 * @param type 目标条目类型，如 ACPI_MADT_TYPE_IOAPIC、ACPI_MADT_TYPE_LAPIC
 * @param idx 同一类型中的第几个条目（从 0 开始计数）
 * @return 命中时返回该条目起始地址（指向原始表内）；类型或序号不存在时返回 NULL
 */
static void *__init acpi_madt_get_typed_item(struct acpi_madt_hdr *hdr, unsigned char type, unsigned idx)
{
    uint8_t *t, *end;
    int      i;

    t   = (uint8_t *)hdr + sizeof(struct acpi_madt_hdr);
    end = (uint8_t *)hdr + hdr->hdr.len;

    i   = 0;

    while (t < end) {
        if (type == ((struct acpi_madt_item_hdr *)t)->type) {
            if (i == idx) {
                return t;
            } else {
                i++;
            }
        }

        t += ((struct acpi_madt_item_hdr *)t)->length;
    }

    return NULL;
}

/**
 * @brief 在 BIOS 保留区域中查找根系统描述指针 RSDP
 *
 * 逐个遍历 acpi_areas[] 中的搜索区域（EBDA 与 BIOS 只读 ROM），把区域物理
 * 地址范围映射为无缓存的宿主虚拟地址后调用 locate_rsdp_in_area() 搜索。
 * 搜索失败的区域会被解除映射并继续下一个；找到的区域不做解除映射，因为
 * 后续还要通过该虚拟地址读取 RSDP。
 *
 * @return 找到时返回 RSDP 的宿主虚拟地址（非 0）；所有区域都没有 RSDP 时返回 0
 */
static virtual_addr_t __init find_root_system_descriptor(void)
{
    struct acpi_search_area *carea = &acpi_areas[0];
    virtual_addr_t           area_map;
    virtual_addr_t           rsdp_base = 0;
    virtual_size_t           size      = 0;

    while (carea->area_name) {
        vmm_printf("Search for RSDP in %s... ", carea->area_name);

        size     = carea->phys_end - carea->phys_start;

        area_map = vmm_host_memory_map(carea->phys_start, size, VMM_MEMORY_FLAGS_NORMAL_NOCACHE);

        BUG_ON((void *)area_map == NULL);

        if ((rsdp_base = locate_rsdp_in_area(area_map, size)) != 0) {
            vmm_printf("found.\n");
            break;
        }

        rsdp_base = 0;
        carea++;
        vmm_host_memory_unmap(area_map);
        vmm_printf("not found.\n");
    }

    if (likely(rsdp_base)) {
        vmm_printf("RSDP Base: 0x%" PRIADDR "\n", rsdp_base);
    }

    return rsdp_base;
}

/**
 * @brief 依据 MADT 中的 IOAPIC 条目填充设备树
 *
 * 反复取出下一个 IOAPIC 条目，在父节点下建立 ioapic@N 节点，写入 phys_addr
 * 与 gint_base 属性；条目取完（或属性写入失败）后退出循环，并把统计到的
 * IOAPIC 个数写入父节点的 nr_ioapic 属性。
 *
 * @param madt_hdr MADT 表头指针，用于遍历 IOAPIC 条目
 * @param cnode 承载 ioapic 子节点的设备树父节点
 * @return 全部属性写入成功返回 VMM_OK；任一属性设置失败返回 VMM_ERR_FAIL
 */
static int __init acpi_populate_ioapic_device_tree(struct acpi_madt_hdr *madt_hdr, vmm_device_tree_node_t *cnode)
{
    uint32_t                 idx = 0;
    int                      ret = VMM_OK;
    struct acpi_madt_ioapic *ioapic;
    char                     ioapic_nm[256];

    for (;;) {
        ioapic = (struct acpi_madt_ioapic *)acpi_madt_get_typed_item(madt_hdr, ACPI_MADT_TYPE_IOAPIC, idx);

        if (!ioapic) {
            break;
        }

        memset(ioapic_nm, 0, sizeof(ioapic_nm));
        vmm_sprintf(ioapic_nm, VMM_DEVICE_TREE_IOAPIC_NODE_FMT, idx);
        vmm_device_tree_node_t *nnode = vmm_device_tree_addnode(cnode, ioapic_nm);

        if (vmm_device_tree_setattr(
                nnode, VMM_DEVICE_TREE_IOAPIC_PADDR_ATTR_NAME, &ioapic->address, VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR, sizeof(physical_addr_t), FALSE) !=
            VMM_OK) {
            ret = VMM_ERR_FAIL;
            break;
        }

        if (vmm_device_tree_setattr(
                nnode, VMM_DEVICE_TREE_IOAPIC_GINT_BASE_ATTR_NAME, &ioapic->global_int_base, VMM_DEVICE_TREE_ATTRTYPE_UINT32,
                sizeof(ioapic->global_int_base), FALSE) != VMM_OK) {
            ret = VMM_ERR_FAIL;
            break;
        }

        idx++;
    }

    vmm_device_tree_setattr(cnode, VMM_DEVICE_TREE_NR_IOAPIC_ATTR_NAME, &idx, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(idx), FALSE);

    return ret;
}

/**
 * @brief 依据 MADT 中的 LAPIC 条目填充设备树
 *
 * 反复取出下一个 LAPIC 条目，在父节点下建立 lapic@N 节点，写入 acpi_cpu_id
 * 与 lapic_id 属性；条目取完（或属性写入失败）后退出循环，并把统计到的
 * LAPIC 个数写入父节点的 nr_lapic 属性。
 *
 * @param madt_hdr MADT 表头指针，用于遍历 LAPIC 条目
 * @param cnode 承载 lapic 子节点的设备树父节点
 * @return 全部属性写入成功返回 VMM_OK；任一属性设置失败返回 VMM_ERR_FAIL
 */
static int __init acpi_populate_lapic_device_tree(struct acpi_madt_hdr *madt_hdr, vmm_device_tree_node_t *cnode)
{
    uint32_t                idx = 0;
    int                     ret = VMM_OK;
    struct acpi_madt_lapic *lapic;
    char                    lapic_nm[256];

    for (;;) {
        lapic = (struct acpi_madt_lapic *)acpi_madt_get_typed_item(madt_hdr, ACPI_MADT_TYPE_LAPIC, idx);

        if (!lapic) {
            break;
        }

        memset(lapic_nm, 0, sizeof(lapic_nm));
        vmm_sprintf(lapic_nm, VMM_DEVICE_TREE_LAPIC_PCPU_NODE_FMT, idx);
        vmm_device_tree_node_t *nnode = vmm_device_tree_addnode(cnode, lapic_nm);

        if (vmm_device_tree_setattr(
                nnode, VMM_DEVICE_TREE_LAPIC_CPU_ID_ATTR_NAME, &lapic->acpi_cpu_id, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(lapic->acpi_cpu_id),
                FALSE) != VMM_OK) {
            ret = VMM_ERR_FAIL;
            break;
        }

        if (vmm_device_tree_setattr(
                nnode, VMM_DEVICE_TREE_LAPIC_LAPIC_ID_ATTR_NAME, &lapic->apic_id, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(lapic->apic_id), FALSE) !=
            VMM_OK) {
            ret = VMM_ERR_FAIL;
            break;
        }

        idx++;
    }

    vmm_device_tree_setattr(cnode, VMM_DEVICE_TREE_NR_LAPIC_ATTR_NAME, &idx, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(idx), FALSE);

    return ret;
}

/**
 * @brief 处理单张 ACPI SDT 表并写入设备树
 *
 * 先在 motherboard 节点下以表签名为名建立子节点（父节点引用随即释放），再
 * 按签名分派：APIC（MADT）交给 IOAPIC/LAPIC 填充函数；HPET 先用
 * acpi_read_sdt_at() 校验表，再按 acpi_timer_blocks 大小算出定时器块数量，
 * 写入 nr_hpet 并为每个定时器块建立 hpet@N 节点，记录 asid 与 base；其它
 * 签名只建节点，不做解析。
 *
 * @param tab_sign 表签名字符串，同时用作新建设备树节点的名字
 * @param tab_data 表内容在宿主页面上的虚拟地址
 * @return 处理成功返回 VMM_OK；MADT 填充失败、HPET 表校验失败或 HPET
 *         节点属性设置失败时返回 VMM_ERR_FAIL
 */
static int __init process_acpi_sdt_table(char *tab_sign, void *tab_data)
{
    vmm_device_tree_node_t *node  = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_MOTHERBOARD_NODE_NAME);
    /* FIXME: First find if tab_size already exists. */
    vmm_device_tree_node_t *cnode = vmm_device_tree_addnode(node, tab_sign);

    vmm_device_tree_dref_node(node);

    if (!strncmp(tab_sign, APIC_SIGNATURE, strlen(APIC_SIGNATURE))) {
        struct acpi_madt_hdr *madt_hdr;
        madt_hdr = (struct acpi_madt_hdr *)tab_data;

        if (acpi_populate_ioapic_device_tree(madt_hdr, cnode) != VMM_OK) {
            return VMM_ERR_FAIL;
        }

        if (acpi_populate_lapic_device_tree(madt_hdr, cnode) != VMM_OK) {
            return VMM_ERR_FAIL;
        }
    } else if (!strncmp(tab_sign, HPET_SIGNATURE, strlen(HPET_SIGNATURE))) {
        struct acpi_hpet hpet_chip, *hpet;
        int              nr_hpet_blocks, i;
        char             hpet_nm[256];

        if (acpi_read_sdt_at(tab_data, (struct acpi_sdt_hdr *)&hpet_chip, sizeof(struct acpi_hpet), HPET_SIGNATURE) < 0) {
            return VMM_ERR_FAIL;
        }

        hpet           = (struct acpi_hpet *)tab_data;
        nr_hpet_blocks = (hpet->hdr.len - sizeof(struct acpi_sdt_hdr)) / sizeof(struct acpi_timer_blocks);

        vmm_device_tree_setattr(
            cnode, VMM_DEVICE_TREE_NR_HPET_ATTR_NAME, &nr_hpet_blocks, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(nr_hpet_blocks), FALSE);

        for (i = 0; i < nr_hpet_blocks; i++) {
            memset(hpet_nm, 0, sizeof(hpet_nm));
            vmm_sprintf(hpet_nm, VMM_DEVICE_TREE_HPET_NODE_FMT, i);
            vmm_device_tree_node_t *nnode = vmm_device_tree_addnode(cnode, hpet_nm);

            BUG_ON(nnode == NULL);

            if (vmm_device_tree_setattr(
                    nnode, VMM_DEVICE_TREE_HPET_ID_ATTR_NAME, &hpet->tmr_blocks[i].asid, VMM_DEVICE_TREE_ATTRTYPE_UINT32,
                    sizeof(hpet->tmr_blocks[i].asid), FALSE) != VMM_OK) {
                return VMM_ERR_FAIL;
            }

            if (vmm_device_tree_setattr(
                    nnode, VMM_DEVICE_TREE_HPET_PADDR_ATTR_NAME, &hpet->tmr_blocks[i].base, VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR,
                    sizeof(physical_addr_t), FALSE) != VMM_OK) {
                return VMM_ERR_FAIL;
            }
        }
    }

    return VMM_OK;
}

/**
 * @brief 解析宿主 ACPI 表并把设备信息导出到设备树
 *
 * 流程：查找 RSDP -> 取出其中的 RSDT 物理地址并映射 -> 用
 * acpi_read_sdt_at() 校验并读取 RSDT -> 由表长推算系统描述头个数 ->
 * 逐项映射各表、复制 4 字节签名后交给 process_acpi_sdt_table() 解析，
 * 解析完毕即解除该表映射。出错时按 sdt_fail/rsdt_fail/rdesc_fail 逐级
 * 解除已建立的映射。
 *
 * @return 全部表解析成功返回 VMM_OK；未找到 RSDP、RSDT 地址无效或映射
 *         失败、RSDT/子表解析失败时返回 VMM_ERR_FAIL
 */
int __init acpi_init(void)
{
    int               i, nr_sys_hdr, ret = VMM_ERR_FAIL;
    struct acpi_rsdp *root_desc = NULL;
    struct acpi_rsdt  rsdt, *prsdt;

    vmm_printf("Starting to parse ACPI tables...\n");
    root_desc = (struct acpi_rsdp *)find_root_system_descriptor();

    if (root_desc == NULL) {
        vmm_printf("ACPI ERROR: No root system descriptor"
                   " table found!\n");
        goto rdesc_fail;
    }

    if (root_desc->rsdt_addr == 0) {
        vmm_printf("ACPI ERROR: No root descriptor found"
                   " in RSD Pointer!\n");
        goto rsdt_fail;
    }

    prsdt = (struct acpi_rsdt *)vmm_host_iomap(root_desc->rsdt_addr, PAGE_SIZE);

    if (unlikely(!prsdt)) {
        vmm_printf("ACPI ERROR: Failed to map physical address 0x%x.\n", root_desc->rsdt_addr);
        goto rsdt_fail;
    }

    if (acpi_read_sdt_at(prsdt, (struct acpi_sdt_hdr *)&rsdt, sizeof(struct acpi_rsdt), RSDT_SIGNATURE) < 0) {
        goto sdt_fail;
    }

    nr_sys_hdr = (rsdt.hdr.len - sizeof(struct acpi_sdt_hdr)) / sizeof(uint32_t);

    for (i = 0; i < nr_sys_hdr; i++) {
        struct acpi_sdt_hdr *hdr;
        char                 sign[32];

        memset(sign, 0, sizeof(sign));
        hdr = (struct acpi_sdt_hdr *)vmm_host_iomap(rsdt.data[i], PAGE_SIZE);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (hdr == NULL) {
            vmm_printf("ACPI ERROR: Cannot read header at 0x%x\n", rsdt.data[i]);
            goto sdt_fail;
        }

        memcpy(sign, hdr->signature, SDT_SIGN_LEN);
        sign[SDT_SIGN_LEN] = 0;

        if (process_acpi_sdt_table((char *)sign, (void *)hdr) != VMM_OK) {
            vmm_host_iounmap((virtual_addr_t)hdr);
            goto sdt_fail;
        }

        vmm_host_iounmap((virtual_addr_t)hdr);
    }

    ret = VMM_OK;

sdt_fail:
    vmm_host_iounmap((virtual_addr_t)prsdt);

rsdt_fail:

    vmm_host_iounmap((virtual_addr_t)root_desc);
rdesc_fail:

    return ret;
}
