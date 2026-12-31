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
 * @file arch_barrier.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 体系结构相关的内存屏障
 *
 * @details 基于 RISC-V FENCE 指令实现编译器屏障与内存屏障。FENCE 的两个
 * 操作数分别描述前序访问集合（predecessor）与后继访问集合（successor），
 * 可取值 i（设备输入）、o（设备输出）、r（内存读）、w（内存写）及其组合。
 */
#ifndef __ARCH_BARRIER_H__
#define __ARCH_BARRIER_H__

#ifdef CONFIG_SMP
/** @brief SMP 下的获取（acquire）屏障：保证后续读写不被重排到之前 */
#define RISCV_ACQUIRE_BARRIER "\tfence r , rw\n"
/** @brief SMP 下的释放（release）屏障：保证之前的读写不被重排到之后 */
#define RISCV_RELEASE_BARRIER "\tfence rw,  w\n"
#else
/** @brief 单核下获取屏障为空操作 */
#define RISCV_ACQUIRE_BARRIER
/** @brief 单核下释放屏障为空操作 */
#define RISCV_RELEASE_BARRIER
#endif

/**
 * @brief 生成一条 RISC-V FENCE 指令
 *
 * @param p 前序访问集合，如 iorw、ir、rw、r 等
 * @param s 后继访问集合，如 iorw、ir、rw、w 等
 *
 * @note 参数通过字符串化拼入汇编模板，因此不能为其添加括号（MISRA 20.7 偏离项）。
 */
#define RISCV_FENCE(p, s) __asm__ __volatile__("fence " #p "," #s : : : "memory")

/** @brief 读 & 写内存屏障（包含设备访问） */
#define arch_mb()         RISCV_FENCE(iorw, iorw)

/** @brief 读内存屏障（包含设备读） */
#define arch_rmb()        RISCV_FENCE(ir, ir)

/** @brief 写内存屏障（包含设备写） */
#define arch_wmb()        RISCV_FENCE(ow, ow)

/** @brief SMP 读 & 写内存屏障 */
#define arch_smp_mb()     RISCV_FENCE(rw, rw)

/** @brief SMP 读内存屏障 */
#define arch_smp_rmb()    RISCV_FENCE(r, r)

/** @brief SMP 写内存屏障 */
#define arch_smp_wmb()    RISCV_FENCE(w, w)

/** @brief 忙循环中的 CPU 放松（编译器屏障），不产生实际指令 */
#define arch_cpu_relax()  asm volatile("" : : : "memory")

/** @brief 带释放语义的存储：先执行 fence rw,w 再写入
 *
 * @param p 目标地址指针
 * @param v 待写入的值
 */
#define __smp_store_release(p, v)                                                                                                                    \
    do {                                                                                                                                             \
        RISCV_FENCE(rw, w);                                                                                                                          \
        *(p) = (v);                                                                                                                                  \
    } while (0)

/** @brief 带获取语义的加载：读取后用 fence r,rw 约束重排，并返回读取值
 *
 * @param p 源地址指针
 */
#define __smp_load_acquire(p)                                                                                                                        \
    ({                                                                                                                                               \
        typeof(*p) ___p1 = *(p);                                                                                                                     \
        RISCV_FENCE(r, rw);                                                                                                                          \
        ___p1;                                                                                                                                       \
    })

#endif /* __ARCH_BARRIER_H__ */
