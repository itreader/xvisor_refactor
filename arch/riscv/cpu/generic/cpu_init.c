/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cpu_init.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V CPU 的初始化函数
 *
 * @details 提供代码段地址查询、设备树 CPU 节点解析、ISA 字符串生成与
 *          解析，以及 nascent/early/final 各阶段的 CPU 初始化流程。
 */

#include <arch_cpu.h>
#include <generic_mmu.h>
#include <libs/bitmap.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_params.h>
#include <vmm_stdio.h>

#include <cpu_hwcap.h>
#include <cpu_sbi.h>
#include <cpu_tlb.h>
#include <riscv_csr.h>
#include <riscv_encoding.h>

extern uint8_t         _code_start;
extern uint8_t         _code_end;
extern physical_addr_t _load_start;
extern physical_addr_t _load_end;

/**
 * @brief 获取代码段的虚拟起始地址
 *
 * @return 代码段起始虚拟地址
 */
virtual_addr_t arch_code_vaddr_start(void)
{
    return (virtual_addr_t)&_code_start;
}

/**
 * @brief 获取代码段的加载物理起始地址
 *
 * @return 代码段加载物理地址
 */
physical_addr_t arch_code_paddr_start(void)
{
    return (physical_addr_t)_load_start;
}

/**
 * @brief 获取代码段大小
 *
 * @return 代码段大小（字节）
 */
virtual_size_t arch_code_size(void)
{
    return (virtual_size_t)(&_code_end - &_code_start);
}

/**
 * @brief 从设备树 CPU 节点解析 HART ID
 *
 * @param node 设备树 CPU 节点
 * @param hart_id 输出：HART ID；为 NULL 时仅校验节点
 * @return 成功返回 VMM_OK，节点为空返回 VMM_ERR_INVALID，
 *         节点不兼容返回 VMM_ERR_NODEV，读取属性失败返回对应错误码
 */
int riscv_node_to_hartid(vmm_device_tree_node_t *node, uint32_t *hart_id)
{
    int rc;

    if (!node) {
        return VMM_ERR_INVALID;
    }

    if (!vmm_device_tree_is_compatible(node, "riscv")) {
        return VMM_ERR_NODEV;
    }

    if (hart_id != NULL) {
        rc = vmm_device_tree_read_u32(node, "reg", hart_id);

        if (rc != 0) {
            return rc;
        }
    }

    return VMM_OK;
}

/** @brief 宿主 ISA 扩展位图 */
static DECLARE_BITMAP(riscv_isa, RISCV_ISA_EXT_MAX) = {0};

/**
 * @brief 根据 ISA 扩展位图生成 ISA 字符串
 *
 * @param xlen 目标 XLEN（32 或 64）
 * @param isa_bitmap ISA 扩展位图；为 NULL 时使用宿主 ISA 位图
 * @param out 输出缓冲区
 * @param out_sz 输出缓冲区大小（至少 16 字节）
 * @return 成功返回 VMM_OK，参数非法返回 VMM_ERR_INVALID
 *
 * @details 输出形如 "rv64..." 的字符串，依次追加单字母扩展和
 *          smaia、smstateen、ssaia、sstc 等多字母扩展。
 */
int riscv_isa_populate_string(uint64_t xlen, const uint64_t *isa_bitmap, char *out, size_t out_sz)
{
    size_t          i;
    size_t          pos;
    size_t          index;
    size_t          valid_isa_len;
    const char     *valid_isa_order = "IEMAFDQCLBJTPVNSUHKORWXYZG";
    const uint64_t *bmap            = (isa_bitmap) ? isa_bitmap : riscv_isa;

    if (!out || (out_sz < 16)) {
        return VMM_ERR_INVALID;
    }

    memset(out, 0, out_sz);

    if (xlen == 32) {
        vmm_snprintf(out, out_sz, "rv%d", 32);
    } else if (xlen == 64) {
        vmm_snprintf(out, out_sz, "rv%d", 64);
    } else {
        return VMM_ERR_INVALID;
    }

    pos           = strlen(out);
    valid_isa_len = strlen(valid_isa_order);

    for (i = 0; (i < valid_isa_len) && (pos < (out_sz - 1)); i++) {
        index = valid_isa_order[i] - 'A';

        if (test_bit(index, bmap) && (pos < (out_sz - 1))) {
            out[pos++] = 'a' + index;
        }
    }

/** @brief 若扩展位已置位，则向 ISA 字符串追加对应扩展名 */
#define SET_ISA_EXT_MAP(name, bit)                                                                                                                   \
    do {                                                                                                                                             \
        if (test_bit((bit), bmap)) {                                                                                                                 \
            strncat(&out[pos], "_" name, (out_sz) - pos - 1);                                                                                        \
            pos += strlen("_" name);                                                                                                                 \
        }                                                                                                                                            \
    } while (false)

    SET_ISA_EXT_MAP("smaia", RISCV_ISA_EXT_SMAIA);
    SET_ISA_EXT_MAP("smstateen", RISCV_ISA_EXT_SMSTATEEN);
    SET_ISA_EXT_MAP("ssaia", RISCV_ISA_EXT_SSAIA);
    SET_ISA_EXT_MAP("sstc", RISCV_ISA_EXT_SSTC);
#undef SET_ISA_EXT_MAP

    return VMM_OK;
}

/**
 * @brief 解析 ISA 字符串为 XLEN 与扩展位图
 *
 * @param isa ISA 字符串
 * @param out_xlen 输出：解析得到的 XLEN
 * @param out_bitmap 输出：扩展位图
 * @param out_bitmap_sz 位图大小（bit）
 * @return 成功返回 VMM_OK，格式非法或参数无效返回 VMM_ERR_INVALID
 *
 * @details 支持 "rv32..."/"rv64..." 前缀、单字母扩展，以及以下划线
 *          分隔的多字母扩展（smaia、smstateen、ssaia、sstc）。
 */
int riscv_isa_parse_string(const char *isa, uint64_t *out_xlen, uint64_t *out_bitmap, size_t out_bitmap_sz)
{
    size_t i;
    size_t j;
    size_t isa_len;
    char   mstr[RISCV_ISA_EXT_NAME_LEN_MAX];

    if (!isa || !out_xlen || !out_bitmap || (out_bitmap_sz < __riscv_xlen)) {
        return VMM_ERR_INVALID;
    }

    *out_xlen = 0;
    bitmap_zero(out_bitmap, out_bitmap_sz);

    i       = 0;
    isa_len = strlen(isa);

    if ((isa[i] == 'r') || (isa[i] == 'R')) {
        i++;
    } else {
        return VMM_ERR_INVALID;
    }

    if ((isa[i] == 'v') || (isa[i] == 'V')) {
        i++;
    } else {
        return VMM_ERR_INVALID;
    }

    if (isa[i] == '3' || isa[i + 1] == '2') {
        *out_xlen = 32;
        i += 2;
    } else if (isa[i] == '6' || isa[i + 1] == '4') {
        *out_xlen = 64;
        i += 2;
    } else {
        return VMM_ERR_INVALID;
    }

    for (; i < isa_len; i++) {
        if (isa[i] == '_') {
            break;
        }

        if (('a' <= isa[i]) && (isa[i] <= 'z')) {
            __set_bit(isa[i] - 'a', out_bitmap);
        }

        if (('A' <= isa[i]) && (isa[i] <= 'Z')) {
            __set_bit(isa[i] - 'A', out_bitmap);
        }
    }

    while (i < isa_len) {
        if (isa[i] != '_') {
            i++;
            continue;
        }

        /* 跳过 '_' 字符 */
        i++;

        /* 提取多字母扩展名 */
        j = 0;

        while ((i < isa_len) && (isa[i] != '_') && (j < (sizeof(mstr) - 1))) {
            mstr[j++] = isa[i++];
        }

        mstr[j] = '\0';

        /* 跳过空的多字母扩展名 */
        if (!j) {
            continue;
        }

/** @brief 若扩展名匹配，则设置对应的扩展位 */
#define SET_ISA_EXT_MAP(name, bit)                                                                                                                   \
    do {                                                                                                                                             \
        if (!strcmp(mstr, (name))) {                                                                                                                 \
            __set_bit((bit), out_bitmap);                                                                                                            \
            continue;                                                                                                                                \
        }                                                                                                                                            \
    } while (false)

        SET_ISA_EXT_MAP("smaia", RISCV_ISA_EXT_SMAIA);
        SET_ISA_EXT_MAP("smstateen", RISCV_ISA_EXT_SMSTATEEN);
        SET_ISA_EXT_MAP("ssaia", RISCV_ISA_EXT_SSAIA);
        SET_ISA_EXT_MAP("sstc", RISCV_ISA_EXT_SSTC);
#undef SET_ISA_EXT_MAP
    }

    return VMM_OK;
}

/**
 * @brief 获取宿主 ISA 扩展位图
 *
 * @return 指向宿主 ISA 扩展位图的指针
 */
const uint64_t *riscv_isa_extension_host(void)
{
    return riscv_isa;
}

/**
 * @brief 判断指定 ISA 扩展是否可用
 *
 * @param isa_bitmap ISA 扩展位图；为 NULL 时使用宿主位图
 * @param bit 扩展的逻辑 ID
 * @return 扩展可用返回 true，否则返回 false
 */
bool __riscv_isa_extension_available(const uint64_t *isa_bitmap, int bit)
{
    const uint64_t *bmap = (isa_bitmap) ? isa_bitmap : riscv_isa;

    if (bit >= RISCV_ISA_EXT_MAX) {
        return false;
    }

    return test_bit(bit, bmap) ? true : false;
}

/** @brief RISC-V 的 XLEN（寄存器位宽） */
uint64_t riscv_xlen = 0;
#ifdef CONFIG_64BIT
/** @brief 第二阶段 MMU 模式（默认 Sv39x4） */
uint64_t riscv_stage2_mode = HGATP_MODE_SV39X4;
#else
/** @brief 第二阶段 MMU 模式（默认 Sv32x4） */
uint64_t riscv_stage2_mode = HGATP_MODE_SV32X4;
#endif
/** @brief 第二阶段 VMID 的位数 */
uint64_t riscv_stage2_vmid_bits   = 0;
/** @brief 可用于嵌套虚拟化的第二阶段 VMID 数量 */
uint64_t riscv_stage2_vmid_nested = 0;
/** @brief 是否使用硬件 VMID */
bool     riscv_stage2_use_vmid    = false;
/** @brief 定时器的时间基准频率（Hz） */
uint64_t riscv_timer_hz           = 0;

/**
 * @brief CPU nascent 阶段初始化
 *
 * @return 成功返回 VMM_OK，失败返回相应错误码
 *
 * @details 初始化 SBI，解析设备树 cpus 节点获取定时器频率和各 HART 的
 *          ISA 扩展交集，并探测第二阶段 MMU 模式与 VMID 位数。
 */
int __init arch_cpu_nascent_init(void)
{
    DECLARE_BITMAP(this_isa, RISCV_ISA_EXT_MAX);
    vmm_device_tree_node_t *dn;
    vmm_device_tree_node_t *cpus;
    const char             *isa;
    const char             *str;
    uint64_t                val;
    uint64_t                this_xlen;
    int                     rc = VMM_OK;
    uint32_t                tmp;

    /* 此时宿主地址空间、堆和设备树已可用。 */

    rc = sbi_init();

    if (rc != 0) {
        vmm_printf("%s: SBI init failed (error %d)\n", __func__, rc);
        return rc;
    }

    cpus = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING "cpus");

    if (!cpus) {
        vmm_printf("%s: Failed to find cpus node\n", __func__);
        return VMM_ERR_NOTAVAIL;
    }

    rc = vmm_device_tree_read_u32(cpus, "timebase-frequency", &tmp);

    if (rc != 0) {
        vmm_device_tree_dref_node(cpus);
        vmm_printf(
            "%s: Failed to read timebase-frequency from "
            "cpus node\n",
            __func__);
        return rc;
    }

    riscv_timer_hz = tmp;

    dn             = NULL;
    vmm_device_tree_for_each_child(dn, cpus)
    {
        this_xlen = 0;
        bitmap_zero(this_isa, RISCV_ISA_EXT_MAX);

        str = NULL;
        rc  = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME, &str);

        if (rc || !str) {
            rc = 0;
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU) != 0) {
            continue;
        }

        isa = NULL;
        rc  = vmm_device_tree_read_string(dn, "riscv,isa", &isa);

        if (rc || !isa) {
            vmm_device_tree_dref_node(dn);
            rc = VMM_ERR_NOTAVAIL;
            break;
        }

        rc = riscv_isa_parse_string(isa, &this_xlen, this_isa, RISCV_ISA_EXT_MAX);

        if (rc != 0) {
            vmm_device_tree_dref_node(dn);
            break;
        }

        if (riscv_xlen != 0) {
            if (riscv_xlen != this_xlen || riscv_xlen != __riscv_xlen) {
                vmm_device_tree_dref_node(dn);
                rc = VMM_ERR_INVALID;
                break;
            }

            bitmap_and(riscv_isa, riscv_isa, this_isa, RISCV_ISA_EXT_MAX);
        } else {
            riscv_xlen = this_xlen;
            bitmap_copy(riscv_isa, this_isa, RISCV_ISA_EXT_MAX);
        }

        /*
         * TODO: 若某个 HART 未开启 H 扩展应当如何处理；
         * 可维护一个掩码，禁止客户机在这些 HART 上启动。
         */
    }
    vmm_device_tree_dref_node(cpus);

    /* 设置第二阶段模式与第二阶段 VMID 位数 */
    if (riscv_isa_extension_available(NULL, h)) {
        csr_write(CSR_HGATP, HGATP_VMID);
        val                      = csr_read(CSR_HGATP) & HGATP_VMID;
        riscv_stage2_vmid_bits   = fls_long(val >> HGATP_VMID_SHIFT);
        riscv_stage2_vmid_nested = (1UL << riscv_stage2_vmid_bits) / 2;

#ifdef CONFIG_64BIT
        /* 尝试 Sv57x4 模式 */
        csr_write(CSR_HGATP, HGATP_VMID | (HGATP_MODE_SV57X4 << HGATP_MODE_SHIFT));
        val = csr_read(CSR_HGATP) >> HGATP_MODE_SHIFT;

        if (val == HGATP_MODE_SV57X4) {
            riscv_stage2_mode = HGATP_MODE_SV57X4;
            goto skip_hgatp_sv48x4_test;
        }

        /* 尝试 Sv48x4 模式 */
        csr_write(CSR_HGATP, HGATP_VMID | (HGATP_MODE_SV48X4 << HGATP_MODE_SHIFT));
        val = csr_read(CSR_HGATP) >> HGATP_MODE_SHIFT;

        if (val == HGATP_MODE_SV48X4) {
            riscv_stage2_mode = HGATP_MODE_SV48X4;
        }

    skip_hgatp_sv48x4_test:
#endif

        csr_write(CSR_HGATP, 0);
        __hfence_gvma_all();
    }

    return rc;
}

/**
 * @brief CPU early 阶段初始化
 *
 * @return 成功返回 VMM_OK，失败返回相应错误码
 *
 * @details 此时宿主虚拟内存、设备树、堆和宿主中断已可用；在此解析启动
 *          参数并初始化 SBI IPI。
 */
int __init arch_cpu_early_init(void)
{
    int                     rc;
    const char             *options;
    vmm_device_tree_node_t *node;

    /*
     * 此时宿主虚拟内存、设备树、堆和宿主中断已可用。
     * 可在此完成必要的早期工作，例如 IO 设备内存映射
     * 或启动阶段内存预留。
     */

    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node) {
        return VMM_ERR_NODEV;
    }

    if (vmm_device_tree_read_string(node, VMM_DEVICE_TREE_BOOTARGS_ATTR_NAME, &options) == VMM_OK) {
        vmm_parse_early_options(options);
    }

    vmm_device_tree_dref_node(node);

    rc = sbi_ipi_init();

    if (rc != 0) {
        vmm_printf("%s: SBI IPI init failed (error %d)\n", __func__, rc);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 打印指定 CPU 的信息
 *
 * @param cdev 输出字符设备（当前未使用）
 * @param cpu CPU 编号（当前未使用）
 *
 * @details 当前尚未实现，保留为空函数。
 */
void arch_cpu_print(vmm_char_device_t *cdev, uint32_t cpu)
{
    /* FIXME: 待实现。 */
}

/**
 * @brief 打印 CPU 概要信息
 *
 * @param cdev 输出字符设备
 *
 * @details 输出 ISA 字符串、第一/第二阶段 MMU 模式、第二阶段 VMID
 *          位数以及定时器频率。
 */
void arch_cpu_print_summary(vmm_char_device_t *cdev)
{
    char isa[256];
#ifdef CONFIG_64BIT
    riscv_isa_populate_string(64, NULL, isa, sizeof(isa));
#else
    riscv_isa_populate_string(32, NULL, isa, sizeof(isa));
#endif

    vmm_cdev_printf(cdev, "%-25s: %s\n", "CPU ISA String", isa);

    switch (riscv_stage1_mode) {
        case SATP_MODE_SV32:
            strcpy(isa, "Sv32");
            break;

        case SATP_MODE_SV39:
            strcpy(isa, "Sv39");
            break;

        case SATP_MODE_SV48:
            strcpy(isa, "Sv48");
            break;

        case SATP_MODE_SV57:
            strcpy(isa, "Sv57");
            break;

        default:
            strcpy(isa, "Unknown");
            break;
    };

    vmm_cdev_printf(cdev, "%-25s: %s\n", "CPU Hypervisor MMU Mode", isa);

    switch (riscv_stage2_mode) {
        case HGATP_MODE_SV32X4:
            strcpy(isa, "Sv32x4");
            break;

        case HGATP_MODE_SV39X4:
            strcpy(isa, "Sv39x4");
            break;

        case HGATP_MODE_SV48X4:
            strcpy(isa, "Sv48x4");
            break;

        case HGATP_MODE_SV57X4:
            strcpy(isa, "Sv57x4");
            break;

        default:
            strcpy(isa, "Unknown");
            break;
    };

    vmm_cdev_printf(cdev, "%-25s: %s\n", "CPU Stage2 MMU Mode", isa);

    vmm_cdev_printf(cdev, "%-25s: %ld\n", "CPU Stage2 VMID Bits", riscv_stage2_vmid_bits);

    vmm_cdev_printf(cdev, "%-25s: %ld Hz\n", "CPU Time Base", riscv_timer_hz);
}

/**
 * @brief CPU final 阶段初始化
 *
 * @return 始终返回 VMM_OK
 *
 * @details 此时全部 VMM API 均可用，可在此注册 CPU 相关资源。
 */
int __init arch_cpu_final_init(void)
{
    /* 此时所有 VMM API 均可用 */
    /* 可在此注册 CPU 相关资源 */
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void __init cpu_init(void)
{
    /* 初始化 VMM（此后 API 才可用） */
    vmm_init();

    /* 不会从这里返回 */
    vmm_hang();
}
