/**
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @file cpu_features.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief CPU specific features gathering information.
 */

#include <cpu_features.h>
#include <vmm_types.h>

struct cpuinfo_x86 cpu_info;

/* all the cache descriptor types we care about (no TLB or trace cache entries) */
static struct _cache_table cache_table[] = {
    {0x06, LVL_1_INST, 8   }, /* 4-way set assoc, 32 byte line size */
    {0x08, LVL_1_INST, 16  }, /* 4-way set assoc, 32 byte line size */
    {0x0a, LVL_1_DATA, 8   }, /* 2 way set assoc, 32 byte line size */
    {0x0c, LVL_1_DATA, 16  }, /* 4-way set assoc, 32 byte line size */
    {0x22, LVL_3,      512 }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x23, LVL_3,      1024}, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x25, LVL_3,      2048}, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x29, LVL_3,      4096}, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x2c, LVL_1_DATA, 32  }, /* 8-way set assoc, 64 byte line size */
    {0x30, LVL_1_INST, 32  }, /* 8-way set assoc, 64 byte line size */
    {0x39, LVL_2,      128 }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x3b, LVL_2,      128 }, /* 2-way set assoc, sectored cache, 64 byte line size */
    {0x3c, LVL_2,      256 }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x41, LVL_2,      128 }, /* 4-way set assoc, 32 byte line size */
    {0x42, LVL_2,      256 }, /* 4-way set assoc, 32 byte line size */
    {0x43, LVL_2,      512 }, /* 4-way set assoc, 32 byte line size */
    {0x44, LVL_2,      1024}, /* 4-way set assoc, 32 byte line size */
    {0x45, LVL_2,      2048}, /* 4-way set assoc, 32 byte line size */
    {0x60, LVL_1_DATA, 16  }, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x66, LVL_1_DATA, 8   }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x67, LVL_1_DATA, 16  }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x68, LVL_1_DATA, 32  }, /* 4-way set assoc, sectored cache, 64 byte line size */
    {0x70, LVL_TRACE,  12  }, /* 8-way set assoc */
    {0x71, LVL_TRACE,  16  }, /* 8-way set assoc */
    {0x72, LVL_TRACE,  32  }, /* 8-way set assoc */
    {0x78, LVL_2,      1024}, /* 4-way set assoc, 64 byte line size */
    {0x79, LVL_2,      128 }, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x7a, LVL_2,      256 }, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x7b, LVL_2,      512 }, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x7c, LVL_2,      1024}, /* 8-way set assoc, sectored cache, 64 byte line size */
    {0x7d, LVL_2,      2048}, /* 8-way set assoc, 64 byte line size */
    {0x7f, LVL_2,      512 }, /* 2-way set assoc, 64 byte line size */
    {0x82, LVL_2,      256 }, /* 8-way set assoc, 32 byte line size */
    {0x83, LVL_2,      512 }, /* 8-way set assoc, 32 byte line size */
    {0x84, LVL_2,      1024}, /* 8-way set assoc, 32 byte line size */
    {0x85, LVL_2,      2048}, /* 8-way set assoc, 32 byte line size */
    {0x86, LVL_2,      512 }, /* 4-way set assoc, 64 byte line size */
    {0x87, LVL_2,      1024}, /* 8-way set assoc, 64 byte line size */
    {0x00, 0,          0   }
};

/**
 * @brief 收集 CPU 家族信息：家族、型号、步进与处理器品牌字符串
 *
 * @param cpu_info 输出参数，写入解析出的 family/model/stepping 和
 *                 name_string 字段
 *
 * @details 从扩展特征叶解析：基础家族为 0xF 时叠加扩展家族位；型号由
 *          基础型号左移 4 位后并入扩展型号位；随后以三个扩展品牌字符串
 *          CPUID 叶直接填入 name_string。
 */
static inline void gather_cpu_brandinfo(struct cpuinfo_x86 *cpu_info)
{
    uint32_t a, b, c, d;

    cpuid(CPUID_EXTENDED_FEATURES, &a, &b, &c, &d);
    cpu_info->family = ((a >> CPUID_BASE_FAMILY_SHIFT) & CPUID_BASE_FAMILY_MASK);

    if (cpu_info->family == 0xf) {
        cpu_info->family += ((a >> CPUID_EXTD_FAMILY_SHIFT) & CPUID_EXTD_FAMILY_MASK);
    }

    cpu_info->model = ((a >> CPUID_BASE_MODEL_SHIFT) & CPUID_BASE_MODEL_MASK);
    cpu_info->model <<= 4;
    cpu_info->model |= ((a >> CPUID_EXTD_MODEL_SHIFT) & CPUID_EXTD_MODEL_MASK);

    cpu_info->stepping = ((a >> CPUID_STEPPING_SHIFT) & CPUID_STEPPING_MASK);

    /* processor identification name */
    cpuid(
        CPUID_EXTENDED_BRANDSTRING, (uint32_t *)&cpu_info->name_string[0], (uint32_t *)&cpu_info->name_string[4],
        (uint32_t *)&cpu_info->name_string[8], (uint32_t *)&cpu_info->name_string[12]);

    cpuid(
        CPUID_EXTENDED_BRANDSTRINGMORE, (uint32_t *)&cpu_info->name_string[16], (uint32_t *)&cpu_info->name_string[20],
        (uint32_t *)&cpu_info->name_string[24], (uint32_t *)&cpu_info->name_string[28]);

    cpuid(
        CPUID_EXTENDED_BRANDSTRINGEND, (uint32_t *)&cpu_info->name_string[32], (uint32_t *)&cpu_info->name_string[36],
        (uint32_t *)&cpu_info->name_string[40], (uint32_t *)&cpu_info->name_string[44]);
}

/**
 * @brief 收集 AMD CPU 特征：缓存参数与 SVM 硬件虚拟化能力
 *
 * @param cpu_info 输出参数，先由 gather_cpu_brandinfo() 填入家族信息，
 *                 再写入 L1/L2 缓存大小与行大小、虚拟化相关位
 *
 * @details 依次读取 AMD L1、扩展 L2 缓存/TLB 识别叶与扩展特征叶（位 2 为
 *          SVM 使能）；SVM 可用且厂商为 AMD 时再读 SVM 识别叶，取得嵌套
 *          分页支持位、ASID 数量与 decode assist 位。
 */
static inline void gather_amd_features(struct cpuinfo_x86 *cpu_info)
{
    uint32_t a, b, c, d;

    gather_cpu_brandinfo(cpu_info);

    cpuid(AMD_CPUID_EXTENDED_L1_CACHE_TLB_IDENTIFIER, &a, &b, &c, &d);
    cpu_info->l1_dcache_size      = ((c >> CPUID_L1_CACHE_SIZE_SHIFT) & CPUID_L1_CACHE_SIZE_MASK);
    cpu_info->l1_dcache_line_size = ((c >> CPUID_L1_CACHE_LINE_SHIFT) & CPUID_L1_CACHE_LINE_MASK);
    cpu_info->l1_icache_size      = ((d >> CPUID_L1_CACHE_SIZE_SHIFT) & CPUID_L1_CACHE_SIZE_MASK);
    cpu_info->l1_icache_line_size = ((d >> CPUID_L1_CACHE_LINE_SHIFT) & CPUID_L1_CACHE_LINE_MASK);

    cpuid(CPUID_EXTENDED_L2_CACHE_TLB_IDENTIFIER, &a, &b, &c, &d);
    cpu_info->l2_cache_size      = ((c >> CPUID_L2_CACHE_SIZE_SHIFT) & CPUID_L2_CACHE_SIZE_MASK);
    cpu_info->l2_cache_line_size = ((c >> CPUID_L2_CACHE_LINE_SHIFT) & CPUID_L2_CACHE_LINE_MASK);

    cpuid(CPUID_EXTENDED_FEATURES, &a, &b, &c, &d);
    cpu_info->hw_virt_available = ((c >> 2) & 1);

    if (cpu_info->hw_virt_available) {
        if (cpu_info->vendor == x86_VENDOR_AMD) {
            /* Check if nested paging is also available. */
            cpuid(AMD_CPUID_EXTENDED_SVM_IDENTIFIER, &a, &b, &c, &d);
            cpu_info->hw_nested_paging = (d & 0x1UL);
            cpu_info->hw_nr_asids      = b;
            cpu_info->decode_assist    = ((d >> 7) & 0x1);
        }
    }
}

/**
 * @brief 收集 Intel CPU 缓存信息：按缓存描述符表累加各级缓存大小
 *
 * @param cpu_info 输出参数，写入 l1_icache_size、l1_dcache_size、
 *                 l2_cache_size、l3_cache_size 字段
 *
 * @details 先读缓存描述符个数，再逐项读取描述符字节并在 cache_table 中
 *          查表，按类型分别累加一级指令/一级数据/L2/L3 缓存大小；
 *          跟踪缓存（LVL_TRACE）虽被累加但未写回 cpu_info。
 */
static inline void gather_intel_cacheinfo(struct cpuinfo_x86 *cpu_info)
{
    int            regs[4];
    int            i, n, j;
    unsigned char *dp    = (unsigned char *)regs;
    uint32_t       trace = 0, l1i = 0, l1d = 0, l2 = 0, l3 = 0; /* Cache sizes */

    cpuid(CPUID_BASE_FEATURES, (uint32_t *)&regs[0], (uint32_t *)&regs[1], (uint32_t *)&regs[2], (uint32_t *)&regs[3]);
    n = regs[0] & 0xff;

    for (i = 0; i < n; i++) {
        cpuid(CPUID_BASE_FEATURES, (uint32_t *)&regs[0], (uint32_t *)&regs[1], (uint32_t *)&regs[2], (uint32_t *)&regs[3]);

        for (j = 0; j < 3; j++) {
            if (regs[j] < 0) {
                regs[j] = 0;
            }
        }

        /* byte 0 is level counter */
        for (j = 1; j < 16; j++) {
            unsigned char des = dp[j];
            unsigned char k   = 0;

            /* look up this descriptor in the table */
            while (cache_table[k].descriptor != 0) {
                if (cache_table[k].descriptor == des) {
                    switch (cache_table[k].cache_type) {
                        case LVL_1_INST:
                            l1i += cache_table[k].size;
                            break;

                        case LVL_1_DATA:
                            l1d += cache_table[k].size;
                            break;

                        case LVL_2:
                            l2 += cache_table[k].size;
                            break;

                        case LVL_3:
                            l3 += cache_table[k].size;
                            break;

                        case LVL_TRACE:
                            trace += cache_table[k].size;
                            break;
                        default:
                            break;
                    }

                    break;
                }

                k++;
            }
        }
    }

    cpu_info->l2_cache_size  = l2;
    cpu_info->l3_cache_size  = l3;
    cpu_info->l1_icache_size = l1i;
    cpu_info->l1_dcache_size = l1d;
}

/**
 * @brief 收集 Intel CPU 特征：家族信息、缓存与 VMX 硬件虚拟化能力
 *
 * @param cpu_info 输出参数，先经 gather_cpu_brandinfo() 与
 *                 gather_intel_cacheinfo() 填充，再写入虚拟化与地址位宽
 *
 * @details 基础特征叶 ECX 位 5 为 VMX 使能标志；扩展地址位叶给出物理
 *          与虚拟地址位宽（phys_bits、virt_bits）。
 */
static inline void gather_intel_features(struct cpuinfo_x86 *cpu_info)
{
    uint32_t a, b, c, d;

    gather_cpu_brandinfo(cpu_info);
    gather_intel_cacheinfo(cpu_info);

    cpuid(CPUID_BASE_FEATURES, &a, &b, &c, &d);
    cpu_info->hw_virt_available = ((c >> 5) & 1);

    cpuid(CPUID_EXTENDED_ADDR_BITS, &a, &b, &c, &d);
    cpu_info->phys_bits = (a & 0xfful);
    cpu_info->virt_bits = ((a >> 8) & 0xfful);
}

/**
 * @brief 识别 CPU 厂商并收集处理器特性
 *
 * @details 执行 CPUID 叶 0 取得厂商字符串，匹配 AuthenticAMD/GenuineIntel 后
 *          设置 cpu_info.vendor；厂商未知时 vmm_panic() 终止启动。随后按厂商
 *          调用 gather_amd_features()/gather_intel_features() 收集品牌信息、
 *          cache 信息、硬件虚拟化支持与物理/虚拟地址位宽。
 */
void indentify_cpu(void)
{
    uint32_t tmp;

    cpuid(
        CPUID_BASE_LFUNCSTD, (uint32_t *)&tmp, (uint32_t *)&cpu_info.vendor_string[0], (uint32_t *)&cpu_info.vendor_string[8],
        (uint32_t *)&cpu_info.vendor_string[4]);

    if (!memcmp(cpu_info.vendor_string, "AuthenticAMD", PROCESSOR_VENDOR_ID_LEN)) {
        cpu_info.vendor = x86_VENDOR_AMD;
    } else if (!memcmp(cpu_info.vendor_string, "GenuineIntel", PROCESSOR_VENDOR_ID_LEN)) {
        cpu_info.vendor = x86_VENDOR_INTEL;
    } else {
        vmm_panic("Unknown Vendor: %s\n", cpu_info.vendor_string);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (cpu_info.vendor) {
        case x86_VENDOR_AMD:
            gather_amd_features(&cpu_info);
            break;

        case x86_VENDOR_INTEL:
            gather_intel_features(&cpu_info);
            break;
        default:
            break;
    }
}
