/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_hwcap.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief RISC-V CPU 硬件能力（ISA 扩展）检测接口
 *
 * @details 提供主机 ISA 扩展位图的获取、扩展可用性检查、ISA 字符串
 *          与位图之间的转换，以及第二阶段 MMU 和定时器相关的主机参数。
 */

#ifndef _CPU_HWCAP_H__
#define _CPU_HWCAP_H__

#include <libs/bitops.h>
#include <vmm_types.h>

/** @name 单字母 ISA 扩展的逻辑 ID
 * 逻辑 ID 等于扩展字母与 'a' 的差值，便于直接索引位图。
 * @{
 */
#define RISCV_ISA_EXT_a            ('a' - 'a') /**< A 扩展：原子操作 */
#define RISCV_ISA_EXT_c            ('c' - 'a') /**< C 扩展：压缩指令 */
#define RISCV_ISA_EXT_d            ('d' - 'a') /**< D 扩展：双精度浮点 */
#define RISCV_ISA_EXT_f            ('f' - 'a') /**< F 扩展：单精度浮点 */
#define RISCV_ISA_EXT_h            ('h' - 'a') /**< H 扩展：虚拟化 */
#define RISCV_ISA_EXT_i            ('i' - 'a') /**< I 扩展：基础整数指令 */
#define RISCV_ISA_EXT_m            ('m' - 'a') /**< M 扩展：整数乘除 */
#define RISCV_ISA_EXT_s            ('s' - 'a') /**< S 扩展：监管者模式 */
#define RISCV_ISA_EXT_u            ('u' - 'a') /**< U 扩展：用户模式 */
#define RISCV_ISA_EXT_v            ('v' - 'a') /**< V 扩展：向量 */
/** @} */

/**
 * @brief ISA 扩展位图支持的最大扩展数量
 *
 * 随着内核支持的 ISA 扩展增多，可适当增大该值。
 */
#define RISCV_ISA_EXT_MAX          64
/** @brief ISA 扩展名称字符串的最大长度 */
#define RISCV_ISA_EXT_NAME_LEN_MAX 32

/** @brief 多字母 ISA 扩展的起始逻辑 ID */
#define RISCV_ISA_EXT_BASE         26

/**
 * @brief 多字母 RISC-V ISA 扩展的逻辑 ID
 *
 * 每个多字母扩展的逻辑 ID 从 RISCV_ISA_EXT_BASE 开始分配，
 * 且不得超过 RISCV_ISA_EXT_MAX。0-25 保留给单字母扩展使用。
 */
enum riscv_isa_ext_id {
    RISCV_ISA_EXT_SSAIA = RISCV_ISA_EXT_BASE, /**< Ssaia：监管者级高级中断架构 */
    RISCV_ISA_EXT_SMAIA,                      /**< Smaia：机器级高级中断架构 */
    RISCV_ISA_EXT_SSTC,                       /**< Sstc：监管者级定时器比较 */
    RISCV_ISA_EXT_SMSTATEEN,                  /**< Smstateen：状态使能控制 */
    RISCV_ISA_EXT_ID_MAX = RISCV_ISA_EXT_MAX, /**< 扩展 ID 数量上限 */
};

/** @brief 兼容旧命名的 SxAIA 扩展别名 */
#define RISCV_ISA_EXT_SxAIA RISCV_ISA_EXT_SSAIA

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

/**
 * @brief 从 HART 设备树节点中获取 HART ID
 *
 * @param node HART 设备树节点
 * @param hart_id 用于返回 HART ID 的指针
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx
 */
int riscv_node_to_hartid(vmm_device_tree_node_t *node, uint32_t *hart_id);

/**
 * @brief 获取主机的 ISA 扩展位图
 *
 * @return 指向主机 ISA 扩展位图的常量指针
 */
const uint64_t *riscv_isa_extension_host(void);

/**
 * @brief 构造指定扩展对应的位掩码
 *
 * @param ext 扩展名称（单字母或多字母逻辑 ID 后缀）
 */
#define riscv_isa_extension_mask(ext) (BIT_MASK(RISCV_ISA_EXT_##ext))

/**
 * @brief 检查指定 ISA 扩展是否可用
 *
 * @param isa_bitmap 要查询的 ISA 扩展位图
 * @param bit 目标扩展在位图中的位位置
 * @return 扩展可用返回 true，否则返回 false
 *
 * @note 若 isa_bitmap 为 NULL，则使用主机的 ISA 扩展位图。
 */
bool __riscv_isa_extension_available(const uint64_t *isa_bitmap, int bit);

/**
 * @brief 检查指定 ISA 扩展是否可用（按扩展名称）
 *
 * @param isa_bitmap 要查询的 ISA 扩展位图
 * @param ext 扩展名称
 */
#define riscv_isa_extension_available(isa_bitmap, ext) (__riscv_isa_extension_available((isa_bitmap), RISCV_ISA_EXT_##ext))

/**
 * @brief 生成 ISA 特性的字符串表示
 *
 * @param xlen 寄存器位宽
 * @param isa_bitmap 要使用的 ISA 扩展位图
 * @param out 输出字符串缓冲区
 * @param out_sz 输出字符串缓冲区大小
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx
 *
 * @note 输出缓冲区至少需要 16 字节。
 * @note 若 isa_bitmap 为 NULL，则使用主机的 ISA 扩展位图。
 */
int riscv_isa_populate_string(uint64_t xlen, const uint64_t *isa_bitmap, char *out, size_t out_sz);

/**
 * @brief 解析 ISA 特性的字符串表示
 *
 * @param isa 输入的 ISA 特性字符串
 * @param out_xlen 用于返回寄存器位宽的指针
 * @param out_bitmap 用于返回 ISA 扩展位图的指针
 * @param out_bitmap_sz ISA 扩展位图缓冲区的大小
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx
 */
int riscv_isa_parse_string(const char *isa, uint64_t *out_xlen, uint64_t *out_bitmap, size_t out_bitmap_sz);

/** @brief RISC-V 的 XLEN（寄存器位宽） */
extern uint64_t riscv_xlen;

/** @brief RISC-V 第二阶段 MMU 的模式 */
extern uint64_t riscv_stage2_mode;

/** @brief RISC-V 第二阶段 VMID 的位数 */
extern uint64_t riscv_stage2_vmid_bits;

/** @brief RISC-V 可用于嵌套虚拟化的第二阶段 VMID 数量 */
extern uint64_t riscv_stage2_vmid_nested;

/** @brief 判断剩余的第二阶段 VMID 是否足以支撑所有客户机 */
#define riscv_stage2_vmid_available() (CONFIG_MAX_GUEST_COUNT <= riscv_stage2_vmid_nested)

/** @brief RISC-V 定时器的时间基准频率（Hz） */
extern uint64_t riscv_timer_hz;

#endif
