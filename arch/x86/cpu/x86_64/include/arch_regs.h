/**
 * @file arch/x86/cpu/x86_64/include/arch_regs.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_REGS_H__
#define _ARCH_REGS_H__

#include <cpu_mmu.h>
#include <vmm_types.h>

/*
 * Stack State at the entry of exception.
 *
 *      |               |
 *      |               |
 *      +---------------+
 *      |      SS       | +40
 *      +---------------+
 *      |     RSP       | +32
 *      +---------------+
 *      |    RFLAGS     | +24
 *      +---------------+
 *      |      CS       | +16
 *      +---------------+
 *      |     RIP       | +08
 *      +---------------+
 *      |  HW Err Code  | +00
 *      +---------------+
 *      |               |
 *      |               |
 */
struct arch_regs {
    /*
     * x86_64_todo: With VT enabled, CPU saves the
     * context of the guest. There is a section
     * of particular format that needs to be defined
     * here for CPU to save context on a vm_exit.
     */
    uint64_t rax;
    uint64_t rbx;
    uint64_t rcx;
    uint64_t rdx;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rbp;
    uint64_t r8;
    uint64_t r9;
    uint64_t r10;
    uint64_t r11;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t hw_err_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} __packed;

typedef struct arch_regs arch_regs_t;

#endif
