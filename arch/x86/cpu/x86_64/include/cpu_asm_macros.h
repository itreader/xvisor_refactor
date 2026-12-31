/**
 * @file arch/x86/cpu/x86_64/include/cpu_asm_macros.h
 * @brief 中文简要说明
 */
#ifndef _CPU_ASM_MACROS_H__
#define _CPU_ASM_MACROS_H__

#define IRQ_VECTOR_ALIGN_SZ 1024
#define DUMMY_HW_ECODE1     0xdeadbeef
#define DUMMY_HW_ECODE2     0xd00dface

#ifdef __ASSEMBLY__

#define SAVE_ALL                                                                                                                                     \
    pushq % r15;                                                                                                                                     \
    pushq % r14;                                                                                                                                     \
    pushq % r13;                                                                                                                                     \
    pushq % r12;                                                                                                                                     \
    pushq % r11;                                                                                                                                     \
    pushq % r10;                                                                                                                                     \
    pushq % r9;                                                                                                                                      \
    pushq % r8;                                                                                                                                      \
    pushq % rbp;                                                                                                                                     \
    pushq % rsi;                                                                                                                                     \
    pushq % rdi;                                                                                                                                     \
    pushq % rdx;                                                                                                                                     \
    pushq % rcx;                                                                                                                                     \
    pushq % rbx;                                                                                                                                     \
    pushq % rax;

#define SAVE_ALL_IRQ                                                                                                                                 \
    pushq % rbp;                                                                                                                                     \
    SAVE_ALL

#define RESTORE_ALL                                                                                                                                  \
    popq % rax;                                                                                                                                      \
    popq % rbx;                                                                                                                                      \
    popq % rcx;                                                                                                                                      \
    popq % rdx;                                                                                                                                      \
    popq % rdi;                                                                                                                                      \
    popq % rsi;                                                                                                                                      \
    popq % rbp;                                                                                                                                      \
    popq % r8;                                                                                                                                       \
    popq % r9;                                                                                                                                       \
    popq % r10;                                                                                                                                      \
    popq % r11;                                                                                                                                      \
    popq % r12;                                                                                                                                      \
    popq % r13;                                                                                                                                      \
    popq % r14;                                                                                                                                      \
    popq % r15;

#define RESTORE_ALL_IRQ                                                                                                                              \
    RESTORE_ALL                                                                                                                                      \
    popq % rbp;

#define FUNCTION(__symbol)                                                                                                                           \
    .globl __symbol;                                                                                                                                 \
    .type  __symbol, @function;                                                                                                                      \
    __symbol:

#define EXCEPTION_HANDLER(_symbol)                                                                                                                   \
    FUNCTION(_symbol)                                                                                                                                \
    SAVE_ALL

#define END_EXCEPTION_HANDLER                                                                                                                        \
    RESTORE_ALL                                                                                                                                      \
    iretq

#define IRQ_HANDLER(_symbol)                                                                                                                         \
    FUNCTION(_symbol)                                                                                                                                \
    SAVE_ALL_IRQ

#define END_IRQ_HANDLER                                                                                                                              \
    RESTORE_ALL_IRQ                                                                                                                                  \
    iretq

#define num_to_string(s) to_string(s)
#define to_string(s)     #s

#define BUILD_IRQ(__n, __who)                                                                                                                        \
    .align IRQ_VECTOR_ALIGN_SZ;                                                                                                                      \
    IRQ_HANDLER(__IRQ_##__n)                                                                                                                         \
    movq $__n, % rdi;                                                                                                                                \
    movq % rsp, % rsi;                                                                                                                               \
    callq __who;                                                                                                                                     \
    END_IRQ_HANDLER

#endif /* __ASSEMBLY__ */

#endif /* _CPU_ASM_MACROS_H__ */
