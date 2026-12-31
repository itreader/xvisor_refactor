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
 * @file arch_guest_helper.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief x86 客户机地址翻译、影子页表与事件注入的架构辅助接口
 *
 * @details 声明 x86 客户机私有数据 struct x86_guest_priv，以及客户机
 *          虚实地址翻译（gva_to_gpa/gpa_to_hpa）、32 位影子页表的建立与
 *          回收、客户机 TLB 失效、中断与异常注入等辅助函数。
 */

#ifndef __ARCH_GUEST_HELPER_H_
#define __ARCH_GUEST_HELPER_H_

#include <cpu_vm.h>
#include <emu/i8259.h>
#include <emu/rtc/mc146818rtc.h>
#include <vm/svm_intercept.h>
#include <vmm_manager.h>

/** @name 客户机地址判定与软件中断码
 * @{
 */
#define EPT_BOOT_PAGE                  (0xFFFFF000UL) /**< EPT 引导用的 4KB 对齐页基址（位于 4GB 边界之下）；当前代码树中未见使用 */

/** @brief 判断某内存区域标志是否属于 BIOS/ROM 类只读区域 */
#define IS_BIOS_ADDRESS(_address_flag) (_address_flag & (VMM_REGION_READONLY | VMM_REGION_IS_ROM | VMM_REGION_REAL))

#define GUEST_HALT_SW_CODE             0x80    /**< 通过 int 0x80 请求挂起客户机的软件调用码 */
/* When CPU exited from VM mode for VMM to handle */
#define GUEST_VM_EXIT_SW_CODE          0x81    /**< 通过 int 0x80 请求宿主处理一次 VM EXIT 的软件调用码 */
/** @} */

/**
 * @brief x86 客户机架构私有数据
 *
 * @details 保存客户机使用的 PIC 链表、主 8259 状态、CMOS RTC 状态与
 *          客户机内存总量；各字段由 PIC/RTC 模拟器负责填写与查询，
 *          客户机代码不直接感知。
 */
struct x86_guest_priv {
    /**< List of all PICs associated with guest. Guest code is not directly
     * know about any of the fields. PIC emulator will set this and query
     * when required.
     */
    void                  *pic_list;
    struct cmos_rtc_state *rtc_cmos;     /**< 客户机 CMOS RTC 状态 */
    struct i8259_state    *master_pic;   /**< 主 8259 中断控制器状态 */
    uint64_t               tot_ram_sz;   /**< 客户机可用内存总量（字节） */
};

/*!def x86_guest_private(guest) is to access guest private information */
/**
 * @brief 取出客户机对象挂接的 x86 架构私有数据
 *
 * @param guest struct vmm_guest 指针，其 arch_private 字段指向私有数据
 * @return struct x86_guest_priv 指针（未做类型与空值检查）
 */
#define x86_guest_private(guest) ((struct x86_guest_priv *)(guest->arch_private))

/**
 * @brief 把客户机虚拟地址转换为客户机物理地址
 *
 * 未开启分页时虚拟地址即物理地址（实模式还会叠加 CS 段基址）；
 * 开启分页时交由 lookup_guest_pagetable() 遍历客户机页表。
 *
 * @param context 发生陷入的虚拟 CPU 硬件上下文
 * @param vaddr 待转换的客户机虚拟地址
 * @param gpa 输出参数，写入转换得到的客户机物理地址
 * @return 转换成功返回 VMM_OK；客户机页表中无有效表项时返回 VMM_ERR_FAIL
 */
extern int            gva_to_gpa(struct vcpu_hw_context *context, virtual_addr_t vaddr, physical_addr_t *gpa);
/**
 * @brief 把客户机地址经影子页表转换为宿主物理地址
 *
 * 以 VMCB 的 CR3 为影子页表基址，按 32 位两级页表格式依次取出
 * 页目录项和页表项，两者都必须置 Present 位；仅支持 32 位
 * 非 PAE、非 PSE 的分页。
 *
 * @param context 发生陷入的虚拟 CPU 硬件上下文
 * @param vaddr 待转换的客户机地址（用于索引影子页表）
 * @param hpa 输出参数，写入对应的宿主物理地址
 * @return 转换成功返回 VMM_OK；宿主内存读写失败或表项不存在时返回 VMM_ERR_FAIL
 */
extern int            gpa_to_hpa(struct vcpu_hw_context *context, physical_addr_t vaddr, physical_addr_t *hpa);
/**
 * @brief 从影子页表页池取一个专用于页表的空闲页
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pg_list 页池
 * @param page_phys 输出参数，非空时写入该页对应的宿主物理地址
 * @return 该页在宿主的虚拟地址；页池无空闲页或虚实地址转换失败时返回 0
 */
extern virtual_addr_t get_free_page_for_pagemap(struct vcpu_hw_context *context, physical_addr_t *page_phys);
/**
 * @brief 清空 32 位客户机的影子页表页池
 *
 * 位图全部置为空闲、页池整块清零并复位空闲索引缓存，
 * 在客户机开启分页或改写 CR3 时由拦截代码调用。
 *
 * @param context 目标虚拟 CPU 的硬件上下文
 * @return 恒返回 VMM_OK
 */
extern int            purge_guest_shadow_pagetable(struct vcpu_hw_context *context);
/**
 * @brief 在 32 位影子页表中建立一条客户机地址到宿主物理地址的映射
 *
 * 页目录项缺失时从页池取一页作为页表页并应用 pdprot；目标
 * 页表项已存在时直接失败（不覆盖既有映射），成功后对客户机
 * 地址执行 invlpg。
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt 与页池
 * @param vaddr 作为影子页表索引的客户机地址
 * @param paddr 要映射到的宿主物理地址
 * @param size 映射长度；当前实现未使用，固定建立一页（4KB）映射
 * @param pdprot 新建页表页时写入影子页目录项的保护位
 * @param pgprot 写入影子页表项的保护位
 * @return 建立成功返回 VMM_OK；无空闲页、表项已存在或宿主内存读写失败时返回 VMM_ERR_FAIL
 */
extern int            create_guest_shadow_map(
               struct vcpu_hw_context *context, virtual_addr_t vaddr, physical_addr_t paddr, size_t size, uint32_t pdprot, uint32_t pgprot);
/**
 * @brief 更新 32 位影子页表中某一级的保护位
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt
 * @param vaddr 作为影子页表索引的客户机地址
 * @param level 页表级别：GUEST_PG_LVL_1 对应页目录一级，GUEST_PG_LVL_2 对应页表一级
 * @param pgprot 要写入的保护位
 * @return 更新成功返回 VMM_OK；目录项或页表项不存在、宿主内存读写失败时返回 VMM_ERR_FAIL
 */
extern int update_guest_shadow_pgprot(struct vcpu_hw_context *context, virtual_addr_t vaddr, uint32_t level, uint32_t pgprot);
/**
 * @brief 清除影子页表中指定地址范围的映射
 *
 * 当前为空实现，只做参数占位：既不回收页表项，也不释放页池中的页。
 *
 * @param context 虚拟 CPU 的硬件上下文（当前实现未使用）
 * @param vaddr 待清除映射的客户机地址（当前实现未使用）
 * @param size 待清除的映射长度（当前实现未使用）
 * @return 恒返回 VMM_OK
 */
extern int purge_guest_shadow_map(struct vcpu_hw_context *context, virtual_addr_t vaddr, size_t size);
/**
 * @brief 遍历客户机自己的 32 位两级页表
 *
 * 用 fault_addr 的高位段作为目录/页表索引，经 vmm_guest_memory_read()
 * 依次读出目录项和页表项，得到的是客户机物理地址；不支持 PAE、
 * PSE 大页与 long mode。
 *
 * @param context 虚拟 CPU 的硬件上下文，其 g_cr3 为客户机页目录基址
 * @param fault_addr 待翻译的陷入地址（按 32 位分页格式解析）
 * @param lookedup_addr 输出参数，写入页表项对应的客户机物理地址，不允许为空
 * @param pde 输出参数，非空时拷贝命中的页目录项
 * @param pte 输出参数，非空时拷贝命中的页表项
 * @return 翻译成功返回 VMM_OK；g_cr3 或 lookedup_addr 为空、读失败或表项不存在时返回 VMM_ERR_FAIL
 */
extern int lookup_guest_pagetable(
    struct vcpu_hw_context *context, physical_addr_t fault_addr, physical_addr_t *lookedup_addr, union page32 *pde, union page32 *pte);
/**
 * @brief 遍历虚拟 CPU 的影子页表
 *
 * 索引方式与 lookup_guest_pagetable() 相同，但页表基址取自 VMCB 的
 * cr3（宿主维护的影子页表），用 vmm_host_memory_read() 访问宿主内存，
 * 翻译结果是宿主物理地址。
 *
 * @param context 虚拟 CPU 的硬件上下文，其 VMCB.cr3 为影子页目录基址
 * @param fault_addr 待翻译的陷入地址（按 32 位分页格式解析）
 * @param lookedup_addr 输出参数，写入影子页表项对应的宿主物理地址，不允许为空
 * @param pde 输出参数，非空时拷贝命中的影子页目录项
 * @param pte 输出参数，非空时拷贝命中的影子页表项
 * @return 翻译成功返回 VMM_OK；影子页目录基址或 lookedup_addr 为空、读失败或表项不存在时返回 VMM_ERR_FAIL
 */
extern int lookup_shadow_pagetable(
    struct vcpu_hw_context *context, physical_addr_t fault_addr, physical_addr_t *lookedup_addr, union page32 *pde, union page32 *pte);
/**
 * @brief 作废影子页表中 invl_va 对应的一条页表项
 *
 * 只清零页表项的 Present、R/W 与物理页号，不清理上层目录项，
 * 也不失效 TLB（需由调用者另行处理）。
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt
 * @param invl_va 需要作废映射的客户机地址
 */
extern void invalidate_shadow_entry(struct vcpu_hw_context *context, virtual_addr_t invl_va);
/**
 * @brief 标记客户机有中断待处理
 *
 * 在虚拟 CPU 私有锁保护下写 VMCB 的 VINTR 字段：irq 置 1、
 * tpr/prio/ign_tpr 清零、intr_masking 置 1、向量填 48。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 VINTR 控制块
 * @param intno 待通知的中断号；当前实现未使用，向量硬编码为 48
 */
extern void mark_guest_interrupt_pending(struct vcpu_hw_context *context, uint32_t intno);
/**
 * @brief 向客户机注入一个异常
 *
 * EVENTINJ 已有待注入事件时直接返回；页故障异常先写客户机 CR2
 * 并以 exitinfo1 为错误码注入，调试异常注入但不带错误码，
 * 其余异常向量不会被注入。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 EVENTINJ
 * @param exception 异常向量号（VM_EXCEPTION_xxx）
 */
extern void inject_guest_exception(struct vcpu_hw_context *context, uint32_t exception);
/**
 * @brief 向客户机注入一个外部中断
 *
 * EVENTINJ 已有待注入事件时本次注入被静默丢弃；否则以 intno
 * 为向量写入 EVENTINJ，并复位 VINTR 取消挂起标记。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 EVENTINJ 与 VINTR
 * @param intno 注入给客户机的中断向量号
 */
extern void inject_guest_interrupt(struct vcpu_hw_context *context, uint32_t intno);
/**
 * @brief 失效客户机 TLB 中指定地址的表项
 *
 * 用 SVM 的 invlpga 指令仅失效客户机 ASID 下对应地址的影子
 * TLB 表项，不影响宿主自身的 TLB。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 提供客户机 ASID
 * @param inval_va 需要失效 TLB 表项的地址（32 位，高位会被截断）
 */
extern void invalidate_guest_tlb(struct vcpu_hw_context *context, uint32_t inval_va);
/**
 * @brief 以软件中断方式挂起指定客户机
 *
 * 用 int $0x80 把 GUEST_HALT_SW_CODE 送入 rdi、guest 指针送入 rsi，
 * 由 x86_64 的通用中断处理程序识别后调用 vmm_manager_guest_halt()。
 *
 * @param guest 请求挂起的客户机对象
 */
extern void arch_guest_halt(struct vmm_guest *guest);
/**
 * @brief 以异常方式转入 VM EXIT 处理
 *
 * Xvisor 把 VM EXIT 视为一次异常：用 int $0x80 软件中断诱发伪异常，
 * 把 GUEST_VM_EXIT_SW_CODE 送入 rdi、context 送入 rsi，完整的
 * VM EXIT 处理在该异常处理程序中完成。
 *
 * @param context 触发本次 VM EXIT 的虚拟 CPU 硬件上下文
 */
extern void arch_guest_handle_vm_exit(struct vcpu_hw_context *context);

#endif /* __ARCH_GUEST_HELPER_H_ */
