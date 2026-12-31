/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file arch_regs.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 寄存器相关的公共头文件
 *
 * @details 定义虚拟 CPU 的通用寄存器现场、浮点/RVV/嵌套虚拟化等架构私有
 *          状态，以及浮点寄存器在保存区中的偏移常量。
 */
#ifndef _ARCH_REGS_H__
#define _ARCH_REGS_H__

#include <vmm_const.h>

/** @name 单精度浮点寄存器与 fcsr 在保存区中的字节偏移
 * @{
 */
#define RISCV_PRIV_FP_F_F0   _AC(0x000, UL)
#define RISCV_PRIV_FP_F_F1   _AC(0x004, UL)
#define RISCV_PRIV_FP_F_F2   _AC(0x008, UL)
#define RISCV_PRIV_FP_F_F3   _AC(0x00c, UL)
#define RISCV_PRIV_FP_F_F4   _AC(0x010, UL)
#define RISCV_PRIV_FP_F_F5   _AC(0x014, UL)
#define RISCV_PRIV_FP_F_F6   _AC(0x018, UL)
#define RISCV_PRIV_FP_F_F7   _AC(0x01c, UL)
#define RISCV_PRIV_FP_F_F8   _AC(0x020, UL)
#define RISCV_PRIV_FP_F_F9   _AC(0x024, UL)
#define RISCV_PRIV_FP_F_F10  _AC(0x028, UL)
#define RISCV_PRIV_FP_F_F11  _AC(0x02c, UL)
#define RISCV_PRIV_FP_F_F12  _AC(0x030, UL)
#define RISCV_PRIV_FP_F_F13  _AC(0x034, UL)
#define RISCV_PRIV_FP_F_F14  _AC(0x038, UL)
#define RISCV_PRIV_FP_F_F15  _AC(0x03c, UL)
#define RISCV_PRIV_FP_F_F16  _AC(0x040, UL)
#define RISCV_PRIV_FP_F_F17  _AC(0x044, UL)
#define RISCV_PRIV_FP_F_F18  _AC(0x048, UL)
#define RISCV_PRIV_FP_F_F19  _AC(0x04c, UL)
#define RISCV_PRIV_FP_F_F20  _AC(0x050, UL)
#define RISCV_PRIV_FP_F_F21  _AC(0x054, UL)
#define RISCV_PRIV_FP_F_F22  _AC(0x058, UL)
#define RISCV_PRIV_FP_F_F23  _AC(0x05c, UL)
#define RISCV_PRIV_FP_F_F24  _AC(0x060, UL)
#define RISCV_PRIV_FP_F_F25  _AC(0x064, UL)
#define RISCV_PRIV_FP_F_F26  _AC(0x068, UL)
#define RISCV_PRIV_FP_F_F27  _AC(0x06c, UL)
#define RISCV_PRIV_FP_F_F28  _AC(0x070, UL)
#define RISCV_PRIV_FP_F_F29  _AC(0x074, UL)
#define RISCV_PRIV_FP_F_F30  _AC(0x078, UL)
#define RISCV_PRIV_FP_F_F31  _AC(0x07c, UL)
#define RISCV_PRIV_FP_F_FCSR _AC(0x080, UL)
/** @} */

/** @name 双精度浮点寄存器与 fcsr 在保存区中的字节偏移
 * @{
 */
#define RISCV_PRIV_FP_D_F0   _AC(0x000, UL)
#define RISCV_PRIV_FP_D_F1   _AC(0x008, UL)
#define RISCV_PRIV_FP_D_F2   _AC(0x010, UL)
#define RISCV_PRIV_FP_D_F3   _AC(0x018, UL)
#define RISCV_PRIV_FP_D_F4   _AC(0x020, UL)
#define RISCV_PRIV_FP_D_F5   _AC(0x028, UL)
#define RISCV_PRIV_FP_D_F6   _AC(0x030, UL)
#define RISCV_PRIV_FP_D_F7   _AC(0x038, UL)
#define RISCV_PRIV_FP_D_F8   _AC(0x040, UL)
#define RISCV_PRIV_FP_D_F9   _AC(0x048, UL)
#define RISCV_PRIV_FP_D_F10  _AC(0x050, UL)
#define RISCV_PRIV_FP_D_F11  _AC(0x058, UL)
#define RISCV_PRIV_FP_D_F12  _AC(0x060, UL)
#define RISCV_PRIV_FP_D_F13  _AC(0x068, UL)
#define RISCV_PRIV_FP_D_F14  _AC(0x070, UL)
#define RISCV_PRIV_FP_D_F15  _AC(0x078, UL)
#define RISCV_PRIV_FP_D_F16  _AC(0x080, UL)
#define RISCV_PRIV_FP_D_F17  _AC(0x088, UL)
#define RISCV_PRIV_FP_D_F18  _AC(0x090, UL)
#define RISCV_PRIV_FP_D_F19  _AC(0x098, UL)
#define RISCV_PRIV_FP_D_F20  _AC(0x0a0, UL)
#define RISCV_PRIV_FP_D_F21  _AC(0x0a8, UL)
#define RISCV_PRIV_FP_D_F22  _AC(0x0b0, UL)
#define RISCV_PRIV_FP_D_F23  _AC(0x0b8, UL)
#define RISCV_PRIV_FP_D_F24  _AC(0x0c0, UL)
#define RISCV_PRIV_FP_D_F25  _AC(0x0c8, UL)
#define RISCV_PRIV_FP_D_F26  _AC(0x0d0, UL)
#define RISCV_PRIV_FP_D_F27  _AC(0x0d8, UL)
#define RISCV_PRIV_FP_D_F28  _AC(0x0e0, UL)
#define RISCV_PRIV_FP_D_F29  _AC(0x0e8, UL)
#define RISCV_PRIV_FP_D_F30  _AC(0x0f0, UL)
#define RISCV_PRIV_FP_D_F31  _AC(0x0f8, UL)
#define RISCV_PRIV_FP_D_FCSR _AC(0x100, UL)
/** @} */

#ifndef __ASSEMBLY__

#include <vmm_compiler.h>
#include <vmm_types.h>

/**
 * @brief 虚拟 CPU 的通用寄存器现场
 *
 * @details 字段顺序与 cpu_vcpu_switch.S 中的保存/恢复顺序一致，可通过
 *          riscv_asm.h 中的 RISCV_ARCH_REGS_* 下标以汇编方式访问。
 */
struct arch_regs {
    /** 零寄存器 x0，恒为 0 */
    uint64_t zero;
    uint64_t ra;
    uint64_t sp;
    uint64_t gp;
    uint64_t tp;
    uint64_t t0;
    uint64_t t1;
    uint64_t t2;
    uint64_t s0;
    uint64_t s1;
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
    uint64_t a4;
    uint64_t a5;
    uint64_t a6;
    uint64_t a7;
    uint64_t s2;
    uint64_t s3;
    uint64_t s4;
    uint64_t s5;
    uint64_t s6;
    uint64_t s7;
    /** s8 寄存器（因 s8 与定长整数类型名冲突而改用 int8_t 命名） */
    uint64_t int8_t;
    uint64_t s9;
    uint64_t s10;
    uint64_t s11;
    uint64_t t3;
    uint64_t t4;
    uint64_t t5;
    uint64_t t6;
    /** 异常返回地址（SEPC） */
    uint64_t sepc;
    /** 监管者状态寄存器（SSTATUS） */
    uint64_t sstatus;
    /** 虚拟化监管者状态寄存器（HSTATUS） */
    uint64_t hstatus;
    /** 异常处理栈指针（进入异常处理时切换到该栈） */
    uint64_t sp_exec;
};

typedef struct arch_regs arch_regs_t;

/** @brief 单精度浮点上下文（32 个 32 位浮点寄存器 + fcsr） */
struct riscv_priv_fp_f {
    /** 32 个单精度浮点寄存器 */
    uint32_t f[32];
    /** 浮点控制与状态寄存器 */
    uint32_t fcsr;
};

/** @brief 双精度浮点上下文（32 个 64 位浮点寄存器 + fcsr） */
struct riscv_priv_fp_d {
    /** 32 个双精度浮点寄存器 */
    uint64_t f[32];
    /** 浮点控制与状态寄存器 */
    uint32_t fcsr;
};

/** @brief 浮点上下文，按当前浮点寄存器宽度选择单精度或双精度视图 */
union riscv_priv_fp {
    struct riscv_priv_fp_f f;
    struct riscv_priv_fp_d d;
};

/** @brief RVV（向量扩展）上下文 */
struct riscv_priv_rvv {
    /** 向量类型寄存器 vtype */
    uint64_t vtype;
    /** 向量长度寄存器 vl */
    uint64_t vl;
    /** 向量定点舍入模式 vxrm */
    uint64_t vxrm;
    /** 向量定点饱和标志 vxsat */
    uint64_t vxsat;
    /** 向量起始元素索引 vstart */
    uint64_t vstart;
    /** 向量控制与状态寄存器 vcsr */
    uint64_t vcsr;
    /** 每个向量寄存器的字节数（vlenb） */
    uint64_t vlenb;
    /* 动态分配，大小为 32 * vlenb */
    uint8_t *v;
};

/** @brief 嵌套虚拟化状态 */
struct riscv_priv_nested {
    /* 嵌套虚拟化状态 */
    bool                   virt;
    /* 嵌套软件 TLB */
    void                  *software_tlb;
    /* 嵌套影子页表 */
    struct mmu_page_table *page_table;
    /* 嵌套共享内存 */
    void                  *shmem;
    /* 嵌套 CSR 状态 */
    uint64_t               hstatus;
    uint64_t               hedeleg;
    uint64_t               hideleg;
    uint64_t               hvip;
    uint64_t               hcounteren;
    uint64_t               htimedelta;
    uint64_t               htimedeltah;
    uint64_t               htval;
    uint64_t               htinst;
    uint64_t               henvcfg;
    uint64_t               henvcfgh;
    uint64_t               hgatp;
    uint64_t               vsstatus;
    uint64_t               vsie;
    uint64_t               vstvec;
    uint64_t               vsscratch;
    uint64_t               vsepc;
    uint64_t               vscause;
    uint64_t               vstval;
    uint64_t               vsatp;
    /* 嵌套 AIA CSR 状态 */
    uint64_t               hvictl;
};

/** @brief 异常原因（trap cause）计数器数组的长度，覆盖 0x0~0x17 */
#define RISCV_PRIV_MAX_TRAP_CAUSE 0x18

/** @brief 虚拟 CPU 的统计信息 */
struct riscv_priv_stats {
    /** 按异常原因分类的陷入次数 */
    uint64_t trap[RISCV_PRIV_MAX_TRAP_CAUSE];
    /** 进入嵌套虚拟化的次数 */
    uint64_t nested_enter;
    /** 退出嵌套虚拟化的次数 */
    uint64_t nested_exit;
    /** 嵌套虚拟化下注入 VS 中断的次数 */
    uint64_t nested_vsirq;
    /** 嵌套虚拟化下模拟 S 模式 CSR 读改写的次数 */
    uint64_t nested_smode_csr_rmw;
    /** 嵌套虚拟化下模拟 H 扩展 CSR 读改写的次数 */
    uint64_t nested_hext_csr_rmw;
    /** 嵌套客户机加载页错误次数 */
    uint64_t nested_load_guest_page_fault;
    /** 嵌套客户机存储页错误次数 */
    uint64_t nested_store_guest_page_fault;
    /** 嵌套客户机取指页错误次数 */
    uint64_t nested_fetch_guest_page_fault;
    /** 重定向后的嵌套客户机加载页错误次数 */
    uint64_t nested_redir_load_guest_page_fault;
    /** 重定向后的嵌套客户机存储页错误次数 */
    uint64_t nested_redir_store_guest_page_fault;
    /** 重定向后的嵌套客户机取指页错误次数 */
    uint64_t nested_redir_fetch_guest_page_fault;
    /** 嵌套 HFENCE.VVMA 次数 */
    uint64_t nested_hfence_vvma;
    /** 嵌套 HFENCE.GVMA 次数 */
    uint64_t nested_hfence_gvma;
    /** 嵌套 HLV 指令模拟次数 */
    uint64_t nested_hlv;
    /** 嵌套 HSV 指令模拟次数 */
    uint64_t nested_hsv;
    /** 嵌套 SBI 调用次数 */
    uint64_t nested_sbi;
};

/** @brief 虚拟 CPU 的架构私有状态 */
struct riscv_priv {
    /* 寄存器宽度（XLEN） */
    uint64_t                 xlen;
    /* ISA 特性位图 */
    uint64_t                *isa;
    /* 统计数据 */
    struct riscv_priv_stats  stats;
    /* CSR 状态 */
    uint64_t                 hie;
    uint64_t                 hip;
    uint64_t                 hvip;
    uint64_t                 henvcfg;
    uint64_t                 vsstatus;
    uint64_t                 vstvec;
    uint64_t                 vsscratch;
    uint64_t                 vsepc;
    uint64_t                 vscause;
    uint64_t                 vstval;
    uint64_t                 vsatp;
    uint64_t                 scounteren;
    /* Sstateen 状态 */
    uint64_t                 hstateen0;
    uint64_t                 sstateen0;
    /* 嵌套虚拟化状态 */
    struct riscv_priv_nested nested;
    /* 浮点状态 */
    union riscv_priv_fp      fp;
    /* RVV 状态 */
    struct riscv_priv_rvv    rvv;
    /* 指向定时器私有数据的无类型指针 */
    void                    *timer_private;
    /* 指向 SBI 私有数据的无类型指针 */
    void                    *sbi_private;
};

/** @brief 客户机（guest）的架构私有状态 */
struct riscv_guest_priv {
    /* 时间偏移量 */
    uint64_t               time_delta;
    /* 第二阶段页表 */
    struct mmu_page_table *page_table;
    /* 指向虚拟串口数据的无类型指针 */
    void                  *guest_serial;
};

/** @name 虚拟 CPU / 客户机私有状态的访问宏
 * @{
 */
/** @brief 获取虚拟 CPU 的通用寄存器现场 */
#define riscv_regs(vcpu)           (&((vcpu)->regs))
/** @brief 获取虚拟 CPU 的架构私有状态 */
#define riscv_private(vcpu)        ((struct riscv_priv *)((vcpu)->arch_private))
/** @brief 获取虚拟 CPU 的统计信息 */
#define riscv_stats_private(vcpu)  (&riscv_private(vcpu)->stats)
/** @brief 获取虚拟 CPU 的嵌套虚拟化状态 */
#define riscv_nested_private(vcpu) (&riscv_private(vcpu)->nested)
/** @brief 判断虚拟 CPU 是否处于嵌套虚拟化状态 */
#define riscv_nested_virt(vcpu)    (riscv_nested_private(vcpu)->virt)
/** @brief 获取虚拟 CPU 的浮点状态 */
#define riscv_fp_private(vcpu)     (&riscv_private(vcpu)->fp)
/** @brief 获取虚拟 CPU 的定时器私有数据 */
#define riscv_timer_private(vcpu)  (riscv_private(vcpu)->timer_private)
/** @brief 获取虚拟 CPU 的 SBI 私有数据 */
#define riscv_sbi_private(vcpu)    (riscv_private(vcpu)->sbi_private)
/** @brief 获取客户机的架构私有状态 */
#define riscv_guest_private(guest) ((struct riscv_guest_priv *)((guest)->arch_private))
/** @brief 获取客户机的虚拟串口数据 */
#define riscv_guest_serial(guest)  (riscv_guest_private(guest)->guest_serial)
/** @} */

#endif

#endif
