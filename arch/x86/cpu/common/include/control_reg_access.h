/**
 * @file control_reg_access.h
 * @brief x86 控制寄存器、MSR 与 RFLAGS 的内联访问封装
 *
 * @details 用 volatile 内联汇编读写 CR0/CR2/CR3/CR4/CR8、rdmsr/wrmsr
 *          与 pushf 取标志寄存器，并借助 __force_order 变量强制访问顺序，
 *          避免编译器重排这些对硬件状态有副作用的读写。接口形式改编自
 *          Linux 内核的 arch/x86 同名头文件。
 */

#ifndef __CONTROL_REG_ACCESS_H
#define __CONTROL_REG_ACCESS_H

#include <arch_types.h>
#include <vmm_compiler.h>

/*
 * Volatile isn't enough to prevent the compiler from reordering the
 * read/write functions for the control registers and messing everything up.
 * A memory clobber would solve the problem, but would prevent reordering of
 * all loads stores around it, which can hurt performance. Solution is to
 * use a variable and mimic reads and writes to it to enforce serialization
 */
extern uint64_t __force_order;

/**
 * @brief 读取控制寄存器 CR0
 *
 * @return CR0 的当前值
 */
static inline uint64_t read_cr0(void)
{
    uint64_t val;
    asm volatile("mov %%cr0,%0\n\t" : "=r"(val), "=m"(__force_order));
    return val;
}

/**
 * @brief 写入控制寄存器 CR0
 *
 * @param[in] val 要写入 CR0 的值
 */
static inline void write_cr0(uint64_t val)
{
    asm volatile("mov %0,%%cr0" : : "r"(val), "m"(__force_order));
}

/**
 * @brief 读取控制寄存器 CR2（页错误线性地址寄存器）
 *
 * @return CR2 的当前值，即最近一次页错误（#PF）的线性地址
 */
static inline uint64_t read_cr2(void)
{
    uint64_t val;
    asm volatile("mov %%cr2,%0\n\t" : "=r"(val), "=m"(__force_order));
    return val;
}

/**
 * @brief 写入控制寄存器 CR2
 *
 * @param[in] val 要写入 CR2 的值
 */
static inline void write_cr2(uint64_t val)
{
    asm volatile("mov %0,%%cr2" : : "r"(val), "m"(__force_order));
}

/**
 * @brief 读取控制寄存器 CR3（页目录基址寄存器）
 *
 * @return CR3 的当前值
 */
static inline uint64_t read_cr3(void)
{
    uint64_t val;
    asm volatile("mov %%cr3,%0\n\t" : "=r"(val), "=m"(__force_order));
    return val;
}

/**
 * @brief 写入控制寄存器 CR3
 *
 * @param[in] val 要写入 CR3 的值
 */
static inline void write_cr3(uint64_t val)
{
    asm volatile("mov %0,%%cr3" : : "r"(val), "m"(__force_order));
}

/**
 * @brief 读取控制寄存器 CR4
 *
 * @return CR4 的当前值
 */
static inline uint64_t read_cr4(void)
{
    uint64_t val;
    asm volatile("mov %%cr4,%0\n\t" : "=r"(val), "=m"(__force_order));
    return val;
}

/**
 * @brief 安全读取控制寄存器 CR4
 *
 * x86_32 上 CR4 可能不存在，读取失败时借助异常表返回 0；
 * x86_64 上 CR4 必然存在，直接调用 read_cr4()。
 *
 * @return CR4 的当前值
 */
static inline uint64_t read_cr4_safe(void)
{
    uint64_t val;
    /* This could fault if %cr4 does not exist. In x86_64, a cr4 always
     * exists, so it will never fail. */
#ifdef CONFIG_X86_32
    asm volatile("1: mov %%cr4, %0\n"
                 "2:\n" _ASM_EXCEPTION_TABLE(1b, 2b)
                 : "=r"(val), "=m"(__force_order)
                 : ""(0));
#else
    val = read_cr4();
#endif
    return val;
}

/**
 * @brief 写入控制寄存器 CR4
 *
 * @param[in] val 要写入 CR4 的值
 */
static inline void write_cr4(uint64_t val)
{
    asm volatile("mov %0,%%cr4" : : "r"(val), "m"(__force_order));
}

#ifdef CONFIG_X86_64
/**
 * @brief 读取控制寄存器 CR8（任务优先级寄存器 TPR）
 *
 * 仅在 x86_64 下提供，CR8 即 APIC 任务优先级的寄存器视图。
 *
 * @return CR8 的当前值
 */
static inline uint64_t read_cr8(void)
{
    uint64_t cr8;
    asm volatile("movq %%cr8,%0" : "=r"(cr8));
    return cr8;
}

/**
 * @brief 写入控制寄存器 CR8（任务优先级寄存器 TPR）
 *
 * @param[in] val 要写入 CR8 的值
 */
static inline void write_cr8(uint64_t val)
{
    asm volatile("movq %0,%%cr8" ::"r"(val) : "memory");
}
#endif

/**
 * @brief 执行 WBINVD，写回并无效化所有处理器内部缓存
 *
 * @details 带 memory 修饰，确保缓存失效后的内存访问不被编译器提前。
 */
static inline void wbinvd(void)
{
    asm volatile("wbinvd" : : : "memory");
}

/**
 * @brief 置位控制寄存器 CR4 中 mask 指定的特征位
 *
 * 读-改-写：先读取 CR4，与 mask 相或后写回。
 *
 * @param[in] mask 需要置位的 CR4 特征位掩码
 */
static inline __always_inline void set_in_cr4(uint64_t mask)
{
    // mmu_cr4_features |= mask;
    write_cr4(read_cr4() | mask);
}

/**
 * @brief 清零控制寄存器 CR4 中 mask 指定的特征位
 *
 * 读-改-写：先读取 CR4，与 mask 取反后相与再写回。
 *
 * @param[in] mask 需要清零的 CR4 特征位掩码
 */
static inline __always_inline void clear_in_cr4(uint64_t mask)
{
    // mmu_cr4_features &= ~mask;
    write_cr4(read_cr4() & ~mask);
}

/**
 * @brief 读取模型特定寄存器（MSR）
 *
 * 通过 rdmsr 指令读取，返回值由 eax（低 32 位）与 edx（高 32 位）合并而成。
 *
 * @param[in] msr MSR 索引编号
 * @return 读出的 64 位 MSR 值
 */
static inline uint64_t read_msr(uint32_t msr)
{
    uint32_t low, high;

    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));

    return low | ((uint64_t)high << 32);
}

/**
 * @brief 写入模型特定寄存器（MSR）
 *
 * 通过 wrmsr 指令写入：val 的低 32 位送 eax，高 32 位送 edx。
 *
 * @param[in] msr MSR 索引编号
 * @param[in] val 要写入 MSR 的 64 位值
 */
static inline void write_msr(uint32_t msr, uint64_t val)
{
    asm volatile("wrmsr"
                 : /* no output */
                 : "c"(msr), "a"(val), "d"(val >> 32)
                 : "memory");
}

/**
 * @brief 读取 RFLAGS 寄存器
 *
 * 通过 pushf/popq 取出标志寄存器，返回值截断为 32 位。
 *
 * @return 当前 RFLAGS 的低 32 位值
 */
static inline uint32_t read_rflags(void)
{
    uint32_t rflags;

    asm volatile("pushf\n\t"
                 "popq %%rax\n\t"
                 : "=a"(rflags)::"memory");

    return rflags;
}

#endif /* __CONTROL_REG_ACCESS_H */
