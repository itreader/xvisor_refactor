/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file emulate_arm.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source code to emulate ARM instructions
 */

#include <arch_regs.h>
#include <cpu_defines.h>
#include <cpu_vcpu_coproc.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_mem.h>
#include <emulate_arm.h>
#include <vmm_error.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 报告不可预测的 ARM 指令并挂起虚拟 CPU
 *
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @param inst 触发不可预测行为的指令编码
 * @param reason 不可预测原因说明字符串
 *
 * @details 打印指令编码与原因后调用 cpu_vcpu_halt 挂起该虚拟 CPU。
 */
void arm_unpredictable(arch_regs_t *regs, vmm_vcpu_t *vcpu, uint32_t inst, const char *reason)
{
    vmm_printf("Unprecidable Instruction 0x%08x\n", inst);
    vmm_printf("Reason: %s\n", reason);
    cpu_vcpu_halt(vcpu, regs);
}

/**
 * @brief 对立即数按指定有效位宽做符号扩展
 *
 * @param imm 待符号扩展的立即数
 * @param len 立即数的有效位宽
 * @param bits 结果保留的位宽
 * @return 返回符号扩展并截断到 bits 位后的值
 */
uint32_t arm_sign_extend(uint32_t imm, uint32_t len, uint32_t bits)
{
    if (imm & (1 << (len - 1))) {
        imm = imm | (~((1 << len) - 1));
    }

    return imm & ((1 << bits) - 1);
}

/**
 * @brief 根据条件码与 CPSR 标志位判定条件是否满足
 *
 * @param cond 指令的 4 位条件码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @return 条件满足返回 TRUE，否则返回 FALSE
 *
 * @details 条件码 0xE 恒为真；其它条件依据 Z/C/N/V 标志位计算，
 *          并在 cond 最低位为 1 且非 0xF 时取反。
 */
bool arm_condition_check(uint32_t cond, arch_regs_t *regs)
{
    bool ret = FALSE;

    if (cond == 0xE) {
        return TRUE;
    }

    switch (cond >> 1) {
        case 0:
            ret = (arm_cpsr(regs) & CPSR_ZERO_MASK) ? TRUE : FALSE;
            break;

        case 1:
            ret = (arm_cpsr(regs) & CPSR_CARRY_MASK) ? TRUE : FALSE;
            break;

        case 2:
            ret = (arm_cpsr(regs) & CPSR_NEGATIVE_MASK) ? TRUE : FALSE;
            break;

        case 3:
            ret = (arm_cpsr(regs) & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            break;

        case 4:
            ret = (arm_cpsr(regs) & CPSR_CARRY_MASK) ? TRUE : FALSE;
            ret = (ret && !(arm_cpsr(regs) & CPSR_ZERO_MASK)) ? TRUE : FALSE;
            break;

        case 5:
            if (arm_cpsr(regs) & CPSR_NEGATIVE_MASK) {
                ret = (arm_cpsr(regs) & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (arm_cpsr(regs) & CPSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            break;

        case 6:
            if (arm_cpsr(regs) & CPSR_NEGATIVE_MASK) {
                ret = (arm_cpsr(regs) & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (arm_cpsr(regs) & CPSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            ret = (ret && !(arm_cpsr(regs) & CPSR_ZERO_MASK)) ? TRUE : FALSE;
            break;

        case 7:
            ret = TRUE;
            break;

        default:
            break;
    };

    if ((cond & 0x1) && (cond != 0xF)) {
        ret = !ret;
    }

    return ret;
}

/**
 * @brief 解码桶形移位器的立即数移位类型与移位量
 *
 * @param type 移位类型编码（0~3）
 * @param imm5 5 位立即数移位量
 * @param shift_t 输出参数，写入解析得到的移位类型
 * @return 返回实际移位量；type 非法时返回 0
 *
 * @details LSR/ASR 的 imm5 为 0 时移位量取 32，RRX 类型移位量取 1。
 */
uint32_t arm_decode_imm_shift(uint32_t type, uint32_t imm5, uint32_t *shift_t)
{
    switch (type) {
        case 0:
            *shift_t = arm_shift_lsl;
            return imm5;
            break;

        case 1:
            *shift_t = arm_shift_lsr;
            return (imm5) ? imm5 : 32;
            break;

        case 2:
            *shift_t = arm_shift_asr;
            return (imm5) ? imm5 : 32;
            break;

        case 3:
            if (imm5) {
                *shift_t = arm_shift_ror;
                return imm5;
            } else {
                *shift_t = arm_shift_rrx;
                return 1;
            }

            break;

        default:
            break;
    };

    return 0;
}

/**
 * @brief 按指定移位类型对值进行移位并计算进位
 *
 * @param val 待移位的值
 * @param shift_t 移位类型（LSL/LSR/ASR/ROR/RRX）
 * @param shift_n 移位位数，为 0 时不改变 val
 * @param cin 进位输入
 * @param cout 输出参数，非空时写入移位后的进位
 * @return 返回移位后的值
 */
uint32_t arm_shift_c(uint32_t val, uint32_t shift_t, uint32_t shift_n, uint32_t cin, uint32_t *cout)
{
    uint64_t rval;
    uint32_t carry = cin;

    if (shift_n) {
        switch (shift_t) {
            case arm_shift_lsl:
                rval  = val;
                rval  = rval << shift_n;
                carry = (rval >> 32) & 0x1;
                val   = rval;
                break;

            case arm_shift_lsr:
                rval  = val;
                rval  = rval >> (shift_n - 1);
                carry = rval & 0x1;
                val   = (rval >> 1);
                break;

            case arm_shift_asr:
                rval = val;

                if (val & 0x80000000) {
                    rval |= 0xFFFFFFFF00000000ULL;
                }

                rval  = rval >> (shift_n - 1);
                carry = rval & 0x1;
                val   = (rval >> 1);
                break;

            case arm_shift_ror:
                val   = (val >> (shift_n % 32)) | (val << (32 - (shift_n % 32)));
                carry = (val >> 31);
                break;

            case arm_shift_rrx:
                carry = val & 0x1;
                val   = (cin << 31) | (val >> 1);
                break;
            default:
                break;
        };
    }

    if (cout) {
        *cout = carry;
    }

    return val;
}

/**
 * @brief 带进位加法并计算无符号进位与有符号溢出
 *
 * @param x 加数
 * @param y 被加数
 * @param cin 进位输入
 * @param cout 输出参数，非空时写入无符号进位
 * @param oout 输出参数，非空时写入有符号溢出
 * @return 返回 x + y + cin 的无符号和
 */
uint32_t arm_add_with_carry(uint32_t x, uint32_t y, uint32_t cin, uint32_t *cout, uint32_t *oout)
{
    uint32_t uresult = x + y + cin;

    if (cout) {
        if ((uresult < x) || (uresult < y)) {
            *cout = 1;
        } else {
            *cout = 0;
        }
    }

    if (oout) {
        int32_t sresult = (int32_t)x + (int32_t)y + (int32_t)cin;

        if ((int32_t)uresult == sresult) {
            *oout = 0;
        } else {
            *oout = 1;
        }
    }

    return uresult;
}

/**
 * @brief 模拟 'ldrh（立即数偏移）' 半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrh_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, offset_addr, address;
    uint16_t data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 15) || (wback && (Rn == Rt))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrh（字面量偏移）' 半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrh_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm4H, imm4L;
    uint32_t imm32, address;
    uint16_t data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrh（寄存器偏移）' 半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrh_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint16_t data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_t = arm_shift_lsl;
    shift_n = 0;

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrht' 非特权半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrht(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, Rm, imm4H, imm4L;
    uint32_t imm32, offset, offset_addr, address;
    uint16_t data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm4H   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM1_END, ARM_INST_LDRSTR_REGFORM1_START) ? FALSE : TRUE;

    if (regform) {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt) || (Rm == 15)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = 0;
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? cpu_vcpu_reg_read(vcpu, regs, Rm) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrex' 独占加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrex(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, Rn, Rt;
    uint32_t address, data;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);

    if ((Rt == 15) || (Rn == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = cpu_vcpu_reg_read(vcpu, regs, Rn);

        if ((rc = cpu_vcpu_mem_readex(vcpu, regs, address, &data, sizeof(data), FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strex' 独占存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 *
 * @details 编码中 Rd 复用 Rt 字段、Rt 复用 Rm 字段。
 */
static int arm_inst_strex(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, Rn, Rt, Rd;
    uint32_t address, data;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    /* Rd field in strex encoding is in place of Rt */
    Rd   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    /* Rt field in strex encoding is in place of Rm */
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((Rd == 15) || (Rt == 15) || (Rn == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((Rd == Rn) || (Rd == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = cpu_vcpu_reg_read(vcpu, regs, Rn);
        data    = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_writeex(vcpu, regs, address, &data, sizeof(data), FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rd, 0);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strh（立即数偏移）' 半字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strh_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, address, offset_addr;
    uint16_t data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 15) || (wback && ((Rn == 15) || (Rn == Rt)))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFFFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strh（寄存器偏移）' 半字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strh_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint16_t data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_t = arm_shift_lsl;
    shift_n = 0;

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFFFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strht' 非特权半字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strht(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, Rm, imm4H, imm4L;
    uint32_t imm32, offset, offset_addr, address;
    uint16_t data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm4H   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM1_END, ARM_INST_LDRSTR_REGFORM1_START) ? FALSE : TRUE;

    if (regform) {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt) || (Rm == 15)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = 0;
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? cpu_vcpu_reg_read(vcpu, regs, Rm) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFFFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 2, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsh（立即数偏移）' 有符号半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsh_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, offset_addr, address;
    uint16_t data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 15) || (wback && (Rn == Rt))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 16, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsh（字面量偏移）' 有符号半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsh_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm4H, imm4L;
    uint32_t imm32, address;
    uint16_t data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 16, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsh（寄存器偏移）' 有符号半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsh_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint16_t data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_t = arm_shift_lsl;
    shift_n = 0;

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 16, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsht' 非特权有符号半字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsht(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, Rm, imm4H, imm4L;
    uint32_t imm32, offset, offset_addr, address;
    uint16_t data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm4H   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM1_END, ARM_INST_LDRSTR_REGFORM1_START) ? FALSE : TRUE;

    if (regform) {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt) || (Rm == 15)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = 0;
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? cpu_vcpu_reg_read(vcpu, regs, Rm) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 2, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 16, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsb（立即数偏移）' 有符号字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsb_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 15) || (wback && (Rn == Rt))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 8, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsb（字面量偏移）' 有符号字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsb_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm4H, imm4L;
    uint32_t imm32, address;
    uint8_t  data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 8, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsb（寄存器偏移）' 有符号字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsb_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_t = arm_shift_lsl;
    shift_n = 0;

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 8, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrsbt' 非特权有符号字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrsbt(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, Rm, imm4H, imm4L;
    uint32_t imm32, offset, offset_addr, address;
    uint8_t  data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm4H   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM1_END, ARM_INST_LDRSTR_REGFORM1_START) ? FALSE : TRUE;

    if (regform) {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt) || (Rm == 15)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = 0;
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? cpu_vcpu_reg_read(vcpu, regs, Rm) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_sign_extend(data, 8, 32));
        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrd（立即数偏移）' 双字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 *
 * @details 连续读取两个 4 字节字并写入 Rt 与 Rt + 1。
 */
static int arm_inst_ldrd_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, offset_addr, address, data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if (Rt & 0x1) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if (wback && ((Rn == Rt) || (Rn == (Rt + 1)))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (Rt == 14) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
        data = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address + 4, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt + 1, data);

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrd（字面量偏移）' 双字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrd_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm4H, imm4L;
    uint32_t imm32, address, data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if (Rt & 0x1) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (Rt == 14) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
        data = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address + 4, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt + 1, data);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrd（寄存器偏移）' 双字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrd_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t offset, offset_addr, address, data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if (Rt & 0x1) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 14) || (Rm == 15) || (Rm == Rt) || (Rm == (Rt + 1))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || (Rn == Rt) || (Rn == (Rt + 1)))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = cpu_vcpu_reg_read(vcpu, regs, Rm);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
        data = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address + 4, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt + 1, data);

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strd（立即数偏移）' 双字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strd_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm4H, imm4L;
    uint32_t imm32, offset_addr, address, data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm4H = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4H_END, ARM_INST_LDRSTR_IMM4H_START);
    imm4L = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM4L_END, ARM_INST_LDRSTR_IMM4L_START);

    if (Rt & 0x1) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend((imm4H << 4) | imm4L, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if (wback && ((Rn == 15) || (Rn == Rt) || (Rn == (Rt + 1)))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (Rt == 14) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        data = cpu_vcpu_reg_read(vcpu, regs, Rt + 1);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address + 4, &data, 4, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strd（寄存器偏移）' 双字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL；Rt 为奇数时
 *         判定为未定义指令并返回 VMM_OK
 */
static int arm_inst_strd_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, Rm;
    uint32_t offset, offset_addr, address, data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if (Rt & 0x1) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if ((Rt == 14) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || (Rn == Rt) || (Rn == (Rt + 1)))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = cpu_vcpu_reg_read(vcpu, regs, Rm);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        data = cpu_vcpu_reg_read(vcpu, regs, Rt + 1);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address + 4, &data, 4, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'movw（16 位立即数）' 数据传送指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL
 */
static int arm_inst_movw_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t cond, Rd, imm4, imm12;
    uint32_t result;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    Rd    = ARM_INST_BITS(inst, ARM_INST_MOVW_I_RD_END, ARM_INST_MOVW_I_RD_START);
    imm4  = ARM_INST_BITS(inst, ARM_INST_MOVW_I_IMM4_END, ARM_INST_MOVW_I_IMM4_START);
    imm12 = ARM_INST_BITS(inst, ARM_INST_MOVW_I_IMM12_END, ARM_INST_MOVW_I_IMM12_START);

    if (Rd == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    result = (imm4 << 12) | imm12;

    if (arm_condition_passed(cond, regs)) {
        if (Rd == 15) {
            arm_pc(regs) = result;
        } else {
            cpu_vcpu_reg_write(vcpu, regs, Rd, result);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 分派数据处理与附加 load/store、同步原语类指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 返回被分派指令模拟函数的结果；未匹配到时返回 VMM_ERR_FAIL
 */
static int arm_instgrp_dataproc(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t op, op1, Rn, op2;

    op  = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_OP_MASK, ARM_INST_DATAPROC_OP_SHIFT);
    op1 = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_OP1_MASK, ARM_INST_DATAPROC_OP1_SHIFT);

    if (op) {
        switch (op1) {
            case 0B10000: /* 10000 */
                /* MOVW (immediate) */
                return arm_inst_movw_i(inst, regs, vcpu);

            case 0B10100: /* 10100 */
                /* FIXME:
                 * High halfword 16-bit immediate load, MOVT
                 */
                break;

            case 0B10010: /* 10x10 */
            case 0B10110:
                /* FIXME:
                 * MSR (immediate), and hints
                 */
                break;

            default: /* not 10xx0 */
                /* FIXME:
                 * Data-processing (immediate)
                 */
                break;
        };
    } else {
        op2 = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_OP2_MASK, ARM_INST_DATAPROC_OP2_SHIFT);

        if (!(op1 & 0B10000) && (op1 & 0B00010)) {
            /* Extra load/store instructions (unpriviledged) */
            switch (op2) {
                case 0B1011:
                    if (op1 & 0B00001) {
                        /* LDRHT */
                        return arm_inst_ldrht(inst, regs, vcpu);
                    } else {
                        /* STRHT */
                        return arm_inst_strht(inst, regs, vcpu);
                    }

                    break;

                case 0B1101:
                    if (op1 & 0B00001) {
                        /* LDRSBT */
                        return arm_inst_ldrsbt(inst, regs, vcpu);
                    }

                    break;

                case 0B1111:
                    if (op1 & 0B00001) {
                        /* LDRSHT */
                        return arm_inst_ldrsht(inst, regs, vcpu);
                    }

                    break;

                default:
                    break;
            };
        } else {
            /* Extra load/store instructions */
            switch (op2) {
                case 0B1011:
                    switch (op1) {
                        case 0B00000: /* xx0x0 */
                        case 0B00010:
                        case 0B01000:
                        case 0B01010:
                        case 0B10000:
                        case 0B10010:
                        case 0B11000:
                        case 0B11010:
                            /* STRH (register) */
                            return arm_inst_strh_r(inst, regs, vcpu);

                        case 0B00001: /* xx0x1 */
                        case 0B00011:
                        case 0B01001:
                        case 0B01011:
                        case 0B10001:
                        case 0B10011:
                        case 0B11001:
                        case 0B11011:
                            /* LDRH (register) */
                            return arm_inst_ldrh_r(inst, regs, vcpu);

                        case 0B00100: /* xx1x0 */
                        case 0B00110:
                        case 0B01100:
                        case 0B01110:
                        case 0B10100:
                        case 0B10110:
                        case 0B11100:
                        case 0B11110:
                            /* STRH (immediate, ARM) */
                            return arm_inst_strh_i(inst, regs, vcpu);

                        case 0B00101: /* xx1x1 */
                        case 0B00111:
                        case 0B01101:
                        case 0B01111:
                        case 0B10101:
                        case 0B10111:
                        case 0B11101:
                        case 0B11111:
                            Rn = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_RN_MASK, ARM_INST_DATAPROC_RN_SHIFT);

                            if (Rn == 0xF) {
                                /* LDRH (literal) */
                                return arm_inst_ldrh_l(inst, regs, vcpu);
                            } else {
                                /* LDRH (immediate, ARM) */
                                return arm_inst_ldrh_i(inst, regs, vcpu);
                            }

                            break;

                        default:
                            break;
                    };

                    break;

                case 0B1101:
                    switch (op1) {
                        case 0B00000: /* xx0x0 */
                        case 0B00010:
                        case 0B01000:
                        case 0B01010:
                        case 0B10000:
                        case 0B10010:
                        case 0B11000:
                        case 0B11010:
                            /* LDRD (register) */
                            return arm_inst_ldrd_r(inst, regs, vcpu);

                        case 0B00001: /* xx0x1 */
                        case 0B00011:
                        case 0B01001:
                        case 0B01011:
                        case 0B10001:
                        case 0B10011:
                        case 0B11001:
                        case 0B11011:
                            /* LDRSB (register) */
                            return arm_inst_ldrsb_r(inst, regs, vcpu);

                        case 0B00100: /* xx1x0 */
                        case 0B00110:
                        case 0B01100:
                        case 0B01110:
                        case 0B10100:
                        case 0B10110:
                        case 0B11100:
                        case 0B11110:
                            Rn = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_RN_MASK, ARM_INST_DATAPROC_RN_SHIFT);

                            if (Rn == 0xF) {
                                /* LDRD (literal) */
                                return arm_inst_ldrd_l(inst, regs, vcpu);
                            } else {
                                /* LDRD (immediate) */
                                return arm_inst_ldrd_i(inst, regs, vcpu);
                            }

                            break;

                        case 0B00101: /* xx1x1 */
                        case 0B00111:
                        case 0B01101:
                        case 0B01111:
                        case 0B10101:
                        case 0B10111:
                        case 0B11101:
                        case 0B11111:
                            Rn = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_RN_MASK, ARM_INST_DATAPROC_RN_SHIFT);

                            if (Rn == 0xF) {
                                /* LDRSB (literal) */
                                return arm_inst_ldrsb_l(inst, regs, vcpu);
                            } else {
                                /* LDRSB (immediate) */
                                return arm_inst_ldrsb_i(inst, regs, vcpu);
                            }

                            break;

                        default:
                            break;
                    };

                    break;

                case 0B1111:
                    switch (op1) {
                        case 0B00000: /* xx0x0 */
                        case 0B00010:
                        case 0B01000:
                        case 0B01010:
                        case 0B10000:
                        case 0B10010:
                        case 0B11000:
                        case 0B11010:
                            /* STRD (register) */
                            return arm_inst_strd_r(inst, regs, vcpu);

                        case 0B00001: /* xx0x1 */
                        case 0B00011:
                        case 0B01001:
                        case 0B01011:
                        case 0B10001:
                        case 0B10011:
                        case 0B11001:
                        case 0B11011:
                            /* LDRSH (register) */
                            return arm_inst_ldrsh_r(inst, regs, vcpu);

                        case 0B00100: /* xx1x0 */
                        case 0B00110:
                        case 0B01100:
                        case 0B01110:
                        case 0B10100:
                        case 0B10110:
                        case 0B11100:
                        case 0B11110:
                            /* STRD (immediate) */
                            return arm_inst_strd_i(inst, regs, vcpu);

                        case 0B00101: /* xx1x1 */
                        case 0B00111:
                        case 0B01101:
                        case 0B01111:
                        case 0B10101:
                        case 0B10111:
                        case 0B11101:
                        case 0B11111:
                            Rn = ARM_INST_DECODE(inst, ARM_INST_DATAPROC_RN_MASK, ARM_INST_DATAPROC_RN_SHIFT);

                            if (Rn == 0xF) {
                                /* LDRSH (literal) */
                                return arm_inst_ldrsh_l(inst, regs, vcpu);
                            } else {
                                /* LDRSH (immediate) */
                                return arm_inst_ldrsh_i(inst, regs, vcpu);
                            }

                            break;

                        default:
                            break;
                    };

                    break;

                default:
                    break;
            };
        }

        if ((op1 & 0B10000) && (op2 == 0B1001)) {
            /* Synchronization primitives */
            switch (op1) {
                case 0B11000:
                    /* STREX */
                    return arm_inst_strex(inst, regs, vcpu);

                case 0B11001:
                    /* LDREX */
                    return arm_inst_ldrex(inst, regs, vcpu);

                default:
                    break;
            };
        }
    }

    arm_unpredictable(regs, vcpu, inst, __func__);
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 'str（立即数偏移）' 字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_str_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t          data;
    register int      rc;
    register uint32_t cond, P, U, W, Rn, Rt, imm32;
    register uint32_t address, offset_addr;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BIT(inst, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BIT(inst, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BIT(inst, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm32 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    imm32 = arm_zero_extend(imm32, 32);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (((P == 0) || (W == 1)) && ((Rn == 15) || (Rn == Rt))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (U == 1) ? (address + imm32) : (address - imm32);
        address     = (P == 1) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        if ((P == 0) || (W == 1)) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'str（寄存器偏移）' 字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_str_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address, data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_n = arm_decode_imm_shift(type, imm5, &shift_t);

    if (Rm == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strt' 非特权字存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strt(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, imm12, imm32, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint32_t data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm12   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM2_END, ARM_INST_LDRSTR_REGFORM2_START) ? TRUE : FALSE;

    if (regform) {
        if ((Rm == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = 0;
        shift_n = arm_decode_imm_shift(type, imm5, &shift_t);
    } else {
        if ((Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = arm_zero_extend(imm12, 32);
        shift_t = 0;
        shift_n = 0;
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strb（立即数偏移）' 字节存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strb_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm12;
    uint32_t imm32, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm12 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend(imm12, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && ((Rn == 15) || (Rn == Rt))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strb（寄存器偏移）' 字节存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strb_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_n = arm_decode_imm_shift(type, imm5, &shift_t);

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) & CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'strbt' 非特权字节存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_strbt(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, imm12, imm32, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint8_t  data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm12   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM2_END, ARM_INST_LDRSTR_REGFORM2_START) ? TRUE : FALSE;

    if (regform) {
        if ((Rt == 15) || (Rm == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = 0;
        shift_n = arm_decode_imm_shift(type, imm5, &shift_t);
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = arm_zero_extend(imm12, 32);
        shift_t = 0;
        shift_n = 0;
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = cpu_vcpu_reg_read(vcpu, regs, Rt) & 0xFF;

        if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 1, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldr（立即数偏移）' 字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldr_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t          data;
    register int      rc;
    register uint32_t cond, P, U, W, Rn, Rt, imm32;
    register uint32_t offset_addr, address;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BIT(inst, ARM_INST_LDRSTR_P_START);
    W    = ARM_INST_BIT(inst, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (((P == 0) || (W == 1)) && (Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        U           = ARM_INST_BIT(inst, ARM_INST_LDRSTR_U_START);
        imm32       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
        imm32       = arm_zero_extend(imm32, 32);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (U == 1) ? (address + imm32) : (address - imm32);
        address     = (P == 1) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);

        if ((P == 0) || (W == 1)) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldr（字面量偏移）' 字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldr_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm12;
    uint32_t imm32, address, data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm12 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    imm32 = arm_zero_extend(imm12, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldr（寄存器偏移）' 字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldr_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address, data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_n = arm_decode_imm_shift(type, imm5, &shift_t);

    if (Rm == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrt' 非特权字加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrt(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, imm12, imm32, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint32_t data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm12   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM2_END, ARM_INST_LDRSTR_REGFORM2_START) ? TRUE : FALSE;

    if (regform) {
        if ((Rt == 15) || (Rm == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = 0;
        shift_n = arm_decode_imm_shift(type, imm5, &shift_t);
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = arm_zero_extend(imm12, 32);
        shift_t = 0;
        shift_n = 0;
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        data = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrb（立即数偏移）' 字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrb_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm12;
    uint32_t imm32, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm12 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    imm32 = arm_zero_extend(imm12, 32);
    index = (P == 1) ? TRUE : FALSE;
    add   = (U == 1) ? TRUE : FALSE;
    wback = ((P == 0) || (W == 1)) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + imm32) : (address - imm32);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrb（字面量偏移）' 字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrb_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rt, imm12;
    uint32_t imm32, address;
    uint8_t  data;
    bool     add;
    cond  = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U     = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rt    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm12 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    imm32 = arm_zero_extend(imm12, 32);
    add   = (U == 1) ? TRUE : FALSE;

    if (Rt == 15) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        address = arm_align(arm_pc(regs), 4);
        address = (add) ? (address + imm32) : (address - imm32);
        data    = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrb（寄存器偏移）' 字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrb_r(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, P, U, W, Rn, Rt, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint8_t  data;
    bool     index, add, wback;
    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_P_END, ARM_INST_LDRSTR_P_START);
    U    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    W    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_W_END, ARM_INST_LDRSTR_W_START);
    Rn   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5 = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);

    if ((P == 0) && (W == 1)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    index   = (P == 1) ? TRUE : FALSE;
    add     = (U == 1) ? TRUE : FALSE;
    wback   = ((P == 0) || (W == 1)) ? TRUE : FALSE;
    shift_n = arm_decode_imm_shift(type, imm5, &shift_t);

    if ((Rt == 15) || (Rm == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (Rn == 15 || Rn == Rt)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (arm_condition_passed(cond, regs)) {
        offset      = arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1);
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        address     = (index) ? offset_addr : address;
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, FALSE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));

        if (wback) {
            cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldrbt' 非特权字节加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldrbt(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int      rc;
    uint32_t cond, U, Rn, Rt, imm12, imm32, imm5, type, Rm;
    uint32_t shift_t, shift_n, offset, offset_addr, address;
    uint8_t  data;
    bool     regform, add;
    cond    = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    U       = ARM_INST_BITS(inst, ARM_INST_LDRSTR_U_END, ARM_INST_LDRSTR_U_START);
    Rn      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RN_END, ARM_INST_LDRSTR_RN_START);
    Rt      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RT_END, ARM_INST_LDRSTR_RT_START);
    imm5    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM5_END, ARM_INST_LDRSTR_IMM5_START);
    type    = ARM_INST_BITS(inst, ARM_INST_LDRSTR_TYPE_END, ARM_INST_LDRSTR_TYPE_START);
    Rm      = ARM_INST_BITS(inst, ARM_INST_LDRSTR_RM_END, ARM_INST_LDRSTR_RM_START);
    imm12   = ARM_INST_BITS(inst, ARM_INST_LDRSTR_IMM12_END, ARM_INST_LDRSTR_IMM12_START);
    regform = ARM_INST_BITS(inst, ARM_INST_LDRSTR_REGFORM2_END, ARM_INST_LDRSTR_REGFORM2_START) ? TRUE : FALSE;

    if (regform) {
        if ((Rt == 15) || (Rm == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = 0;
        shift_n = arm_decode_imm_shift(type, imm5, &shift_t);
    } else {
        if ((Rt == 15) || (Rn == 15) || (Rn == Rt)) {
            arm_unpredictable(regs, vcpu, inst, __func__);
            return VMM_ERR_FAIL;
        }

        imm32   = arm_zero_extend(imm12, 32);
        shift_t = 0;
        shift_n = 0;
    }

    add = (U == 1) ? TRUE : FALSE;

    if (arm_condition_passed(cond, regs)) {
        offset      = (regform) ? arm_shift(cpu_vcpu_reg_read(vcpu, regs, Rm), shift_t, shift_n, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1) : imm32;
        address     = cpu_vcpu_reg_read(vcpu, regs, Rn);
        offset_addr = (add) ? (address + offset) : (address - offset);
        data        = 0x0;

        if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 1, TRUE))) {
            return rc;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, arm_zero_extend(data, 32));
        cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 分派字与无符号字节的 load/store 指令组
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 返回被分派指令模拟函数的结果；未匹配到时返回 VMM_ERR_FAIL
 */
static int arm_instgrp_ldrstr(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t op1, rn;

    op1 = ARM_INST_DECODE(inst, ARM_INST_LDRSTR_OP1_MASK, ARM_INST_LDRSTR_OP1_SHIFT);

    if (!(inst & ARM_INST_LDRSTR_A_MASK)) {
        switch (op1) {
            case 0B00000: /* xx0x0 not 0x010 */
            case 0B01000:
            case 0B10000:
            case 0B10010:
            case 0B11000:
            case 0B11010:
                /* STR (immediate) */
                return arm_inst_str_i(inst, regs, vcpu);

            case 0B00010: /* 0x010 */
            case 0B01010:
                /* STRT */
                return arm_inst_strt(inst, regs, vcpu);

            case 0B00001: /* xx0x1 not 0x011 */
            case 0B01001:
            case 0B10001:
            case 0B10011:
            case 0B11001:
            case 0B11011:
                rn = ARM_INST_DECODE(inst, ARM_INST_LDRSTR_RN_MASK, ARM_INST_LDRSTR_RN_SHIFT);

                if (rn == 0xF) {
                    /* LDR (literal) */
                    return arm_inst_ldr_l(inst, regs, vcpu);
                } else {
                    /* LDR (immediate) */
                    return arm_inst_ldr_i(inst, regs, vcpu);
                }

                break;

            case 0B00011: /* 0x011 */
            case 0B01011:
                /* LDRT */
                return arm_inst_ldrt(inst, regs, vcpu);

            case 0B00100: /* xx1x0 not 0x110 */
            case 0B01100:
            case 0B10100:
            case 0B10110:
            case 0B11100:
            case 0B11110:
                /* STRB (immediate) */
                return arm_inst_strb_i(inst, regs, vcpu);

            case 0B00110: /* 0x110 */
            case 0B01110:
                /* STRBT */
                return arm_inst_strbt(inst, regs, vcpu);

            case 0B00101: /* xx1x1 not 0x111 */
            case 0B01101:
            case 0B10101:
            case 0B10111:
            case 0B11101:
            case 0B11111:
                rn = ARM_INST_DECODE(inst, ARM_INST_LDRSTR_RN_MASK, ARM_INST_LDRSTR_RN_SHIFT);

                if (rn == 0xF) {
                    /* LDRB (literal) */
                    return arm_inst_ldrb_l(inst, regs, vcpu);
                } else {
                    /* LDRB (immediate) */
                    return arm_inst_ldrb_i(inst, regs, vcpu);
                }

                break;

            case 0B00111: /* 0x111 */
            case 0B01111:
                /* LDRBT */
                return arm_inst_ldrbt(inst, regs, vcpu);

            default:
                break;
        };
    } else if (!(inst & ARM_INST_LDRSTR_B_MASK)) {
        switch (op1) {
            case 0B00000: /* xx0x0 not 0x010 */
            case 0B01000:
            case 0B10000:
            case 0B10010:
            case 0B11000:
            case 0B11010:
                /* STR (register) */
                return arm_inst_str_r(inst, regs, vcpu);

            case 0B00010: /* 0x010 */
            case 0B01010:
                /* STRT */
                return arm_inst_strt(inst, regs, vcpu);

            case 0B00001: /* xx0x1 not 0x011 */
            case 0B01001:
            case 0B10001:
            case 0B10011:
            case 0B11001:
            case 0B11011:
                /* LDR (register) */
                return arm_inst_ldr_r(inst, regs, vcpu);

            case 0B00011: /* 0x011 */
            case 0B01011:
                /* LDRT */
                return arm_inst_ldrt(inst, regs, vcpu);

            case 0B00100: /* xx1x0 not 0x110 */
            case 0B01100:
            case 0B10100:
            case 0B10110:
            case 0B11100:
            case 0B11110:
                /* STRB (register) */
                return arm_inst_strb_r(inst, regs, vcpu);

            case 0B00110: /* 0x110 */
            case 0B01110:
                /* STRBT */
                return arm_inst_strbt(inst, regs, vcpu);

            case 0B00101: /* xx1x1 not 0x111 */
            case 0B01101:
            case 0B10101:
            case 0B10111:
            case 0B11101:
            case 0B11111:
                /* LDRB (register) */
                return arm_inst_ldrb_r(inst, regs, vcpu);

            case 0B00111: /* 0x111 */
            case 0B01111:
                /* LDRBT */
                return arm_inst_ldrbt(inst, regs, vcpu);

            default:
                break;
        };
    }

    arm_unpredictable(regs, vcpu, inst, __func__);
    return VMM_ERR_FAIL;
}

/**
 * @brief 分派媒体（乘加与 SIMD 算术）指令组
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 该指令组尚未实现，始终返回 VMM_ERR_FAIL
 */
static int arm_instgrp_media(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    arm_unpredictable(regs, vcpu, inst, __func__);
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟块加载（LDMIA、LDMDA、LDMIB、LDMDB）指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_ldm(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t cond, wback, Rn, op, reg_list, rc;
    bool     is_xx1xxx; /* whether increment or decrement */
    bool     is_x1xxxx; /* whether before or after */
    uint32_t mask = 0, bit_count = 0;
    uint32_t data    = 0;
    uint32_t address = 0, old_address = 0;
    int      i = 0;

    cond       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    op         = ARM_INST_BITS(inst, ARM_INST_BRBLK_OP_END, ARM_INST_BRBLK_OP_START);
    Rn         = ARM_INST_BITS(inst, ARM_INST_LDMSTM_RN_END, ARM_INST_LDMSTM_RN_START);
    reg_list   = ARM_INST_BITS(inst, ARM_INST_LDMSTM_REGLIST_END, ARM_INST_LDMSTM_REGLIST_START);

    wback      = ARM_INST_BITS(inst, ARM_INST_LDMSTM_W_END, ARM_INST_LDMSTM_W_START);

    if ((Rn == 15) || (!reg_list)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if (wback && (reg_list & (0x1 << Rn))) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    /* get all the flags */
    is_xx1xxx = !!(op & 0x08);
    is_x1xxxx = !!(op & 0x10);

    mask      = 0x1;

    /* get the bitcount */
    for (i = 0; i <= 15; i++) {
        if (reg_list & mask) {
            bit_count++;
        }

        mask = mask << 1;
    }

    if (arm_condition_passed(cond, regs)) {
        old_address = cpu_vcpu_reg_read(vcpu, regs, Rn);

        if (is_xx1xxx) {
            /* increment operation, if before then add 4 to it */
            address = old_address + (4 * is_x1xxxx);
        } else {
            /* decrement operation if after then add 4 to it */
            address = old_address - (4 * bit_count) + (4 * !(is_x1xxxx));
        }

        mask = 0x1;

        /* parse through reg_list */
        for (i = 0; i < 15; i++) {
            if (reg_list & mask) {
                if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
                    return rc;
                }

                cpu_vcpu_reg_write(vcpu, regs, i, data);
                address = address + 4;
            }

            mask = mask << 1;
        }

        if (reg_list >> 15) {
            /* TODO: check the address bits to select instruction set */
            if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &(arm_pc(regs)), 4, FALSE))) {
                return rc;
            }
        }

        if (wback) {
            if (is_xx1xxx) {
                /* increment operation */
                cpu_vcpu_reg_write(vcpu, regs, Rn, old_address + (4 * bit_count));
            } else {
                /* decrement operation */
                cpu_vcpu_reg_write(vcpu, regs, Rn, old_address - (4 * bit_count));
            }
        }
    }

    arm_pc(regs) += 4;

    return VMM_OK;
}

/**
 * @brief 模拟块存储（STMIA、STMDA、STMIB、STMDB）指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码
 */
static int arm_inst_stm(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t cond, wback, Rn, op, reg_list, rc;
    bool     is_xx1xxx; /* whether increment or decrement */
    bool     is_x1xxxx; /* whether before or after */
    uint32_t mask = 0, bit_count = 0;
    uint32_t data    = 0;
    uint32_t address = 0, old_address = 0;
    int      i = 0;

    cond       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    op         = ARM_INST_BITS(inst, ARM_INST_BRBLK_OP_END, ARM_INST_BRBLK_OP_START);
    Rn         = ARM_INST_BITS(inst, ARM_INST_LDMSTM_RN_END, ARM_INST_LDMSTM_RN_START);
    reg_list   = ARM_INST_BITS(inst, ARM_INST_LDMSTM_REGLIST_END, ARM_INST_LDMSTM_REGLIST_START);

    wback      = ARM_INST_BITS(inst, ARM_INST_LDMSTM_W_END, ARM_INST_LDMSTM_W_START);

    if ((Rn == 15) || (!reg_list)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    /* get all the flags */
    is_xx1xxx = !!(op & 0x08);
    is_x1xxxx = !!(op & 0x10);

    mask      = 0x1;

    /* get the bitcount */
    for (i = 0; i <= 15; i++) {
        if (reg_list & mask) {
            bit_count++;
        }

        mask = mask << 1;
    }

    if (arm_condition_passed(cond, regs)) {
        old_address = cpu_vcpu_reg_read(vcpu, regs, Rn);

        if (is_xx1xxx) {
            /* increment operation, if before then add 4 to it */
            address = old_address + (4 * is_x1xxxx);
        } else {
            /* decrement operation if after then add 4 to it */
            address = old_address - (4 * bit_count) + (4 * !(is_x1xxxx));
        }

        mask = 0x1;

        /* parse through reg_list */
        for (i = 0; i < 15; i++) {
            if (reg_list & mask) {
                data = cpu_vcpu_reg_read(vcpu, regs, i);

                if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
                    return rc;
                }

                address = address + 4;
            }

            mask = mask << 1;
        }

        if (reg_list >> 15) {
            data = arm_pc(regs) + 8;

            if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
                return rc;
            }
        }

        if (wback) {
            if (is_xx1xxx) {
                /* increment operation */
                cpu_vcpu_reg_write(vcpu, regs, Rn, old_address + (4 * bit_count));
            } else {
                /* decrement operation */
                cpu_vcpu_reg_write(vcpu, regs, Rn, old_address - (4 * bit_count));
            }
        }
    }

    arm_pc(regs) += 4;

    return VMM_OK;
}

/**
 * @brief 分派分支、带链接分支与块数据传输指令组
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 返回被分派块传输函数的结果；分支与 PUSH/POP 尚未实现，
 *         对应场景返回 VMM_ERR_FAIL
 */
static int arm_instgrp_brblk(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t op, Rn, reg_list;
    uint32_t is_1xxxxx;     /* whether branch or block */
    uint32_t is_xxxxx1;     /* whether load or store */
    bool     is_list_geq_2; /* whether reg_list length is greater than equal to 2 */

    op            = ARM_INST_BITS(inst, ARM_INST_BRBLK_OP_END, ARM_INST_BRBLK_OP_START);
    Rn            = ARM_INST_BITS(inst, ARM_INST_LDMSTM_RN_END, ARM_INST_LDMSTM_RN_START);
    reg_list      = ARM_INST_BITS(inst, ARM_INST_LDMSTM_REGLIST_END, ARM_INST_LDMSTM_REGLIST_START);
    is_1xxxxx     = (op & 0x20);
    is_list_geq_2 = !!(reg_list && ((reg_list - 1) & reg_list));

    if (!is_1xxxxx) {
        is_xxxxx1 = (op & 0x01);

        if (!is_xxxxx1) {
            /* Emulate Store block transfer instructions */
            if ((op == 0x12) && (Rn == 13) && is_list_geq_2) {
                /* TODO: Emulate PUSH instruction */

            } else {
                /* Emulate rest of the store multiple */
                return arm_inst_stm(inst, regs, vcpu);
            }
        } else {
            /* Emulate Load block transfer instructions */
            if ((op == 0x0B) && (Rn == 13) && is_list_geq_2) {
                /* TODO: Emulate POP instruction */

            } else {
                /* Emulate rest of the load multiple */
                return arm_inst_ldm(inst, regs, vcpu);
            }
        }

    } else {
        /* TODO: Emulate branch and branch with link instructions */
    }

    arm_unpredictable(regs, vcpu, inst, __func__);
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 'stc/stc2' 协处理器存储指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码；
 *         协处理器不接受该指令时触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_stcx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int                     rc;
    uint32_t                cond, P, U, D, W, Rn, CRd, coproc, imm8;
    uint32_t                imm32, offset_addr, address, i, data;
    bool                    index, add, wback, uopt;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P                          = ARM_INST_BITS(inst, ARM_INST_STCX_P_END, ARM_INST_STCX_P_START);
    U                          = ARM_INST_BITS(inst, ARM_INST_STCX_U_END, ARM_INST_STCX_U_START);
    D                          = ARM_INST_BITS(inst, ARM_INST_STCX_D_END, ARM_INST_STCX_D_START);
    W                          = ARM_INST_BITS(inst, ARM_INST_STCX_W_END, ARM_INST_STCX_W_START);
    Rn                         = ARM_INST_BITS(inst, ARM_INST_STCX_RN_END, ARM_INST_STCX_RN_START);
    CRd                        = ARM_INST_BITS(inst, ARM_INST_STCX_CRD_END, ARM_INST_STCX_CRD_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_STCX_COPROC_END, ARM_INST_STCX_COPROC_START);
    imm8                       = ARM_INST_BITS(inst, ARM_INST_STCX_IMM8_END, ARM_INST_STCX_IMM8_START);
    imm32                      = arm_zero_extend((imm8 << 2), 32);
    index                      = (P == 1) ? TRUE : FALSE;
    add                        = (U == 1) ? TRUE : FALSE;
    wback                      = (W == 1) ? TRUE : FALSE;
    uopt                       = ((P == 0) && (W == 0) && (U == 1)) ? TRUE : FALSE;
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((Rn == 15) && wback) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((cp->ldcstc_accept == NULL) || (cp->ldcstc_done == NULL) || (cp->ldcstc_read == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        if (!cp->ldcstc_accept(vcpu, regs, D, CRd, uopt, imm8)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        } else {
            data        = cpu_vcpu_reg_read(vcpu, regs, Rn);
            offset_addr = (add) ? (data + imm32) : (data - imm32);
            address     = (index) ? offset_addr : data;
            i           = 0;

            while (!cp->ldcstc_done(vcpu, regs, i, D, CRd, uopt, imm8)) {
                data = cp->ldcstc_read(vcpu, regs, i, D, CRd, uopt, imm8);

                if ((rc = cpu_vcpu_mem_write(vcpu, regs, address, &data, 4, FALSE))) {
                    return rc;
                }

                address += 4;
                i++;
            }

            if (wback) {
                cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
            }
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldc/ldc2（立即数偏移）' 协处理器加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码；
 *         协处理器不接受该指令时触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_ldcx_i(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int                     rc;
    uint32_t                cond, P, U, D, W, Rn, CRd, coproc, imm8;
    uint32_t                imm32, offset_addr, address, i, data;
    bool                    index, add, wback, uopt;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P                          = ARM_INST_BITS(inst, ARM_INST_LDCX_I_P_END, ARM_INST_LDCX_I_P_START);
    U                          = ARM_INST_BITS(inst, ARM_INST_LDCX_I_U_END, ARM_INST_LDCX_I_U_START);
    D                          = ARM_INST_BITS(inst, ARM_INST_LDCX_I_D_END, ARM_INST_LDCX_I_D_START);
    W                          = ARM_INST_BITS(inst, ARM_INST_LDCX_I_W_END, ARM_INST_LDCX_I_W_START);
    Rn                         = ARM_INST_BITS(inst, ARM_INST_LDCX_I_RN_END, ARM_INST_LDCX_I_RN_START);
    CRd                        = ARM_INST_BITS(inst, ARM_INST_LDCX_I_CRD_END, ARM_INST_LDCX_I_CRD_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_LDCX_I_COPROC_END, ARM_INST_LDCX_I_COPROC_START);
    imm8                       = ARM_INST_BITS(inst, ARM_INST_LDCX_I_IMM8_END, ARM_INST_LDCX_I_IMM8_START);
    imm32                      = arm_zero_extend((imm8 << 2), 32);
    index                      = (P == 1) ? TRUE : FALSE;
    add                        = (U == 1) ? TRUE : FALSE;
    wback                      = (W == 1) ? TRUE : FALSE;
    uopt                       = ((P == 0) && (W == 0) && (U == 1)) ? TRUE : FALSE;
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((Rn == 15) && wback) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((cp->ldcstc_accept == NULL) || (cp->ldcstc_done == NULL) || (cp->ldcstc_write == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        if (!cp->ldcstc_accept(vcpu, regs, D, CRd, uopt, imm8)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        } else {
            data        = cpu_vcpu_reg_read(vcpu, regs, Rn);
            offset_addr = (add) ? (data + imm32) : (data - imm32);
            address     = (index) ? offset_addr : data;
            i           = 0;

            while (!cp->ldcstc_done(vcpu, regs, i, D, CRd, uopt, imm8)) {
                data = 0x0;

                if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
                    return rc;
                }

                cp->ldcstc_write(vcpu, regs, i, D, CRd, uopt, imm8, data);
                address += 4;
                i++;
            }

            if (wback) {
                cpu_vcpu_reg_write(vcpu, regs, Rn, offset_addr);
            }
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'ldc/ldc2（字面量偏移）' 协处理器加载指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL，内存访问失败时返回底层错误码；
 *         协处理器不接受该指令时触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_ldcx_l(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    int                     rc;
    uint32_t                cond, P, U, D, W, CRd, coproc, imm8;
    uint32_t                imm32, offset_addr, address, i, data;
    bool                    index, add, uopt;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    P                          = ARM_INST_BITS(inst, ARM_INST_LDCX_L_P_END, ARM_INST_LDCX_L_P_START);
    U                          = ARM_INST_BITS(inst, ARM_INST_LDCX_L_U_END, ARM_INST_LDCX_L_U_START);
    D                          = ARM_INST_BITS(inst, ARM_INST_LDCX_L_D_END, ARM_INST_LDCX_L_D_START);
    W                          = ARM_INST_BITS(inst, ARM_INST_LDCX_L_W_END, ARM_INST_LDCX_L_W_START);
    CRd                        = ARM_INST_BITS(inst, ARM_INST_LDCX_L_CRD_END, ARM_INST_LDCX_L_CRD_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_LDCX_L_COPROC_END, ARM_INST_LDCX_L_COPROC_START);
    imm8                       = ARM_INST_BITS(inst, ARM_INST_LDCX_L_IMM8_END, ARM_INST_LDCX_L_IMM8_START);
    imm32                      = arm_zero_extend((imm8 << 2), 32);
    index                      = (P == 1) ? TRUE : FALSE;
    add                        = (U == 1) ? TRUE : FALSE;
    uopt                       = ((P == 0) && (W == 0) && (U == 1)) ? TRUE : FALSE;
    cp                         = cpu_vcpu_coproc_get(coproc);

    if (W == 1) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((cp->ldcstc_accept == NULL) || (cp->ldcstc_done == NULL) || (cp->ldcstc_write == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        if (!cp->ldcstc_accept(vcpu, regs, D, CRd, uopt, imm8)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        } else {
            offset_addr = (add) ? (arm_align(arm_pc(regs), 4) + imm32) : (arm_align(arm_pc(regs), 4) - imm32);
            address     = (index) ? offset_addr : arm_align(arm_pc(regs), 4);
            i           = 0;

            while (!cp->ldcstc_done(vcpu, regs, i, D, CRd, uopt, imm8)) {
                data = 0x0;

                if ((rc = cpu_vcpu_mem_read(vcpu, regs, address, &data, 4, FALSE))) {
                    return rc;
                }

                cp->ldcstc_write(vcpu, regs, i, D, CRd, uopt, imm8, data);
                address += 4;
                i++;
            }
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'mcrr/mcrr2' 双寄存器写入协处理器指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL；协处理器无 write2 回调
 *         或不接受时触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_mcrrx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t                cond, Rt2, Rt, coproc, opc1, CRm;
    uint32_t                data, data2;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    Rt2                        = ARM_INST_BITS(inst, ARM_INST_MCRRX_RT2_END, ARM_INST_MCRRX_RT2_START);
    Rt                         = ARM_INST_BITS(inst, ARM_INST_MCRRX_RT_END, ARM_INST_MCRRX_RT_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_MCRRX_COPROC_END, ARM_INST_MCRRX_COPROC_START);
    opc1                       = ARM_INST_BITS(inst, ARM_INST_MCRRX_OPC1_END, ARM_INST_MCRRX_OPC1_START);
    CRm                        = ARM_INST_BITS(inst, ARM_INST_MCRRX_CRM_END, ARM_INST_MCRRX_CRM_START);
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((Rt == 15) || (Rt2 == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((cp->write2 == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        data  = cpu_vcpu_reg_read(vcpu, regs, Rt);
        data2 = cpu_vcpu_reg_read(vcpu, regs, Rt2);

        if (!cp->write2(vcpu, regs, opc1, CRm, data, data2)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'mrrc/mrrc2' 从协处理器读取双寄存器指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，指令不可预测时返回 VMM_ERR_FAIL；协处理器无 read2 回调
 *         或不接受时触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_mrrcx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t                cond, Rt2, Rt, coproc, opc1, CRm;
    uint32_t                data, data2;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    Rt2                        = ARM_INST_BITS(inst, ARM_INST_MRRCX_RT2_END, ARM_INST_MRRCX_RT2_START);
    Rt                         = ARM_INST_BITS(inst, ARM_INST_MRRCX_RT_END, ARM_INST_MRRCX_RT_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_MRRCX_COPROC_END, ARM_INST_MRRCX_COPROC_START);
    opc1                       = ARM_INST_BITS(inst, ARM_INST_MRRCX_OPC1_END, ARM_INST_MRRCX_OPC1_START);
    CRm                        = ARM_INST_BITS(inst, ARM_INST_MRRCX_CRM_END, ARM_INST_MRRCX_CRM_START);
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((Rt == 15) || (Rt2 == 15)) {
        arm_unpredictable(regs, vcpu, inst, __func__);
        return VMM_ERR_FAIL;
    }

    if ((cp->read2 == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        data  = 0x0;
        data2 = 0x0;

        if (!cp->read2(vcpu, regs, opc1, CRm, &data, &data2)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        }

        cpu_vcpu_reg_write(vcpu, regs, Rt, data);
        cpu_vcpu_reg_write(vcpu, regs, Rt2, data2);
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'cdp/cdp2' 协处理器数据处理指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK；协处理器无 data_process 回调或不接受时
 *         触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_cdpx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t                cond, opc1, opc2, coproc, CRd, CRn, CRm;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    opc1                       = ARM_INST_BITS(inst, ARM_INST_CDPX_OPC1_END, ARM_INST_CDPX_OPC1_START);
    CRn                        = ARM_INST_BITS(inst, ARM_INST_CDPX_CRN_END, ARM_INST_CDPX_CRN_START);
    CRd                        = ARM_INST_BITS(inst, ARM_INST_CDPX_CRD_END, ARM_INST_CDPX_CRD_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_CDPX_COPROC_END, ARM_INST_CDPX_COPROC_START);
    opc2                       = ARM_INST_BITS(inst, ARM_INST_CDPX_OPC2_END, ARM_INST_CDPX_OPC2_START);
    CRm                        = ARM_INST_BITS(inst, ARM_INST_CDPX_CRM_END, ARM_INST_CDPX_CRM_START);
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((cp->data_process == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        if (!cp->data_process(vcpu, regs, opc1, opc2, CRd, CRn, CRm)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'mcr/mcr2' 从 ARM 核心寄存器写入协处理器指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK；协处理器无 write 回调或不接受时
 *         触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_mcrx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t                cond, opc1, opc2, coproc, Rt, CRn, CRm;
    uint32_t                data;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    opc1                       = ARM_INST_BITS(inst, ARM_INST_MCRX_OPC1_END, ARM_INST_MCRX_OPC1_START);
    CRn                        = ARM_INST_BITS(inst, ARM_INST_MCRX_CRN_END, ARM_INST_MCRX_CRN_START);
    Rt                         = ARM_INST_BITS(inst, ARM_INST_MCRX_RT_END, ARM_INST_MCRX_RT_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_MCRX_COPROC_END, ARM_INST_MCRX_COPROC_START);
    opc2                       = ARM_INST_BITS(inst, ARM_INST_MCRX_OPC2_END, ARM_INST_MCRX_OPC2_START);
    CRm                        = ARM_INST_BITS(inst, ARM_INST_MCRX_CRM_END, ARM_INST_MCRX_CRM_START);
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((cp->write == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        data = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if (!cp->write(vcpu, regs, opc1, opc2, CRn, CRm, data)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'mrc/mrc2' 从协处理器读取到 ARM 核心寄存器指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK；协处理器无 read 回调或不接受时
 *         触发未定义指令异常并返回 VMM_OK
 */
static int arm_inst_mrcx(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t                cond, opc1, opc2, coproc, Rt, CRn, CRm;
    uint32_t                data;
    struct cpu_vcpu_coproc *cp = NULL;
    cond                       = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    opc1                       = ARM_INST_BITS(inst, ARM_INST_MRCX_OPC1_END, ARM_INST_MRCX_OPC1_START);
    CRn                        = ARM_INST_BITS(inst, ARM_INST_MRCX_CRN_END, ARM_INST_MRCX_CRN_START);
    Rt                         = ARM_INST_BITS(inst, ARM_INST_MRCX_RT_END, ARM_INST_MRCX_RT_START);
    coproc                     = ARM_INST_BITS(inst, ARM_INST_MRCX_COPROC_END, ARM_INST_MRCX_COPROC_START);
    opc2                       = ARM_INST_BITS(inst, ARM_INST_MRCX_OPC2_END, ARM_INST_MRCX_OPC2_START);
    CRm                        = ARM_INST_BITS(inst, ARM_INST_MRCX_CRM_END, ARM_INST_MRCX_CRM_START);
    cp                         = cpu_vcpu_coproc_get(coproc);

    if ((cp->read == NULL)) {
        vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
        return VMM_OK;
    }

    if (arm_condition_passed(cond, regs)) {
        data = 0x0;

        if (!cp->read(vcpu, regs, opc1, opc2, CRn, CRm, &data)) {
            vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
            return VMM_OK;
        }

        /* If the PC is the target register then the mrc
         * instruction does not change its value.
         */
        if (Rt < 15) {
            cpu_vcpu_reg_write(vcpu, regs, Rt, data);
        }
    }

    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 模拟 'svc' 特权呼叫指令
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 当前不做任何处理，仅前进 PC 并返回 VMM_OK
 */
static int arm_inst_svc(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    /* For now don't do anything for SVC instructions */
    arm_pc(regs) += 4;
    return VMM_OK;
}

/**
 * @brief 分派特权呼叫与协处理器指令组
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 返回被分派协处理器/SVC 函数的结果；未匹配到时返回 VMM_ERR_FAIL
 */
static int arm_instgrp_coproc(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t op1, rn, cpro;

    op1  = ARM_INST_DECODE(inst, ARM_INST_COPROC_OP1_MASK, ARM_INST_COPROC_OP1_SHIFT);
    cpro = ARM_INST_DECODE(inst, ARM_INST_COPROC_CPRO_MASK, ARM_INST_COPROC_CPRO_SHIFT);

    switch (cpro) {
        case 0B1010:           /* SMID and Floating point instructions */
        case 0B1011:
            switch (op1) {
                case 0B000000: /* 00000x */
                case 0B000001:
                    /* Undefined instructions */
                    vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
                    return VMM_OK;

                case 0B000010: /* 0xxxxx not 000x0x*/
                case 0B000011:
                case 0B000110:
                case 0B000111:
                case 0B001000:
                case 0B001001:
                case 0B001010:
                case 0B001011:
                case 0B001100:
                case 0B001101:
                case 0B001110:
                case 0B001111:
                case 0B010000:
                case 0B010001:
                case 0B010010:
                case 0B010011:
                case 0B010100:
                case 0B010101:
                case 0B010110:
                case 0B010111:
                case 0B011000:
                case 0B011001:
                case 0B011010:
                case 0B011011:
                case 0B011100:
                case 0B011101:
                case 0B011110:
                case 0B011111:
                    /* FIXME:
                     * Advanced SIMD, VFP Extension register
                     * load/store instructions
                     */
                    break;

                case 0B000100: /* 00010x */
                case 0B000101:
                    /* FIXME:
                     * Advanced SIMD, VFP 64-bit transfers between
                     * ARM core and extension registers
                     */
                    break;

                case 0B100000: /* 10xxxx */
                case 0B100001:
                case 0B100010:
                case 0B100011:
                case 0B100100:
                case 0B100101:
                case 0B100110:
                case 0B100111:
                case 0B101000:
                case 0B101001:
                case 0B101010:
                case 0B101011:
                case 0B101100:
                case 0B101101:
                case 0B101110:
                case 0B101111:
                    if (inst & ARM_INST_COPROC_OP_MASK) {
                        /* FIXME:
                         * Advanced SIMD, VFP 8, 16, & 32-bit
                         * transfer between ARM core and extension
                         * registers
                         */
                        if (cpro == 10) {
                            switch (op1 & 0xF) {
                                case 0xF:
                                    return arm_inst_mrcx(inst, regs, vcpu);

                                case 0xE:
                                    return arm_inst_mcrx(inst, regs, vcpu);

                                default:
                                    break;
                            };
                        }
                    } else {
                        /* FIXME:
                         * VFP data-processing instructions
                         */
                    }

                    break;

                case 0B110000: /* 11xxxx */
                case 0B110001:
                case 0B110010:
                case 0B110011:
                case 0B110100:
                case 0B110101:
                case 0B110110:
                case 0B110111:
                case 0B111000:
                case 0B111001:
                case 0B111010:
                case 0B111011:
                case 0B111100:
                case 0B111101:
                case 0B111110:
                case 0B111111:
                    /* Supervisor Call SVC (previously SWI) */
                    return arm_inst_svc(inst, regs, vcpu);

                default:
                    break;
            };

            break;

        default:               /* Generic coprocessor instructions */
            switch (op1) {
                case 0B000000: /* 00000x */
                case 0B000001:
                    /* Undefined instructions */
                    vmm_vcpu_irq_assert(vcpu, CPU_UNDEF_INST_IRQ, 0x0);
                    return VMM_OK;

                case 0B000010: /* 0xxxx0 not 000x00*/
                case 0B000110:
                case 0B001000:
                case 0B001010:
                case 0B001100:
                case 0B001110:
                case 0B010000:
                case 0B010010:
                case 0B010100:
                case 0B010110:
                case 0B011000:
                case 0B011010:
                case 0B011100:
                case 0B011110:
                    /* Store Coprocessor
                     * STC, STC2
                     */
                    return arm_inst_stcx(inst, regs, vcpu);

                case 0B000011: /* 0xxxx1 not 000x01 */
                case 0B000111:
                case 0B001001:
                case 0B001011:
                case 0B001101:
                case 0B001111:
                case 0B010001:
                case 0B010011:
                case 0B010101:
                case 0B010111:
                case 0B011001:
                case 0B011011:
                case 0B011101:
                case 0B011111:
                    rn = ARM_INST_DECODE(inst, ARM_INST_COPROC_RN_MASK, ARM_INST_COPROC_RN_SHIFT);

                    if (rn == 0xF) {
                        /* Load Coprocessor
                         * LDC, LDC2 (literal)
                         */
                        return arm_inst_ldcx_l(inst, regs, vcpu);
                    } else {
                        /* Load Coprocessor
                         * LDC, LDC2 (immediate)
                         */
                        return arm_inst_ldcx_i(inst, regs, vcpu);
                    }

                    break;

                case 0B000100: /* 000100 */
                    /* Move to Coprocessor from two ARM core registers
                     * MCRR, MCRR2
                     */
                    return arm_inst_mcrrx(inst, regs, vcpu);

                case 0B000101: /* 000101 */
                    /* Move to two ARM core registers from Coprocessor
                     * MRRC, MRRC2
                     */
                    return arm_inst_mrrcx(inst, regs, vcpu);

                case 0B100000: /* 10xxx0 */
                case 0B100010:
                case 0B100100:
                case 0B100110:
                case 0B101000:
                case 0B101010:
                case 0B101100:
                case 0B101110:
                    if (inst & ARM_INST_COPROC_OP_MASK) {
                        /* Move to Coprocessor from ARM core register
                         * MCR, MCR2
                         */
                        return arm_inst_mcrx(inst, regs, vcpu);
                    } else {
                        /* Coprocessor data operations
                         * CDP, CDP2
                         */
                        return arm_inst_cdpx(inst, regs, vcpu);
                    }

                    break;

                case 0B100001: /* 10xxx1 */
                case 0B100011:
                case 0B100101:
                case 0B100111:
                case 0B101001:
                case 0B101011:
                case 0B101101:
                case 0B101111:
                    if (inst & ARM_INST_COPROC_OP_MASK) {
                        /* Move to ARM core register from Coprocessor
                         * MRC, MRC2
                         */
                        return arm_inst_mrcx(inst, regs, vcpu);
                    } else {
                        /* Coprocessor data operations
                         * CDP, CDP2
                         */
                        return arm_inst_cdpx(inst, regs, vcpu);
                    }

                    break;

                case 0B110000: /* 11xxxx */
                case 0B110001:
                case 0B110010:
                case 0B110011:
                case 0B110100:
                case 0B110101:
                case 0B110110:
                case 0B110111:
                case 0B111000:
                case 0B111001:
                case 0B111010:
                case 0B111011:
                case 0B111100:
                case 0B111101:
                case 0B111110:
                case 0B111111:
                    /* Supervisor Call SVC (previously SWI) */
                    return arm_inst_svc(inst, regs, vcpu);

                default:
                    break;
            };

            break;
    };

    arm_unpredictable(regs, vcpu, inst, __func__);

    return VMM_ERR_FAIL;
}

/**
 * @brief 分派无条件执行指令组
 *
 * @param inst 当前待模拟的 ARM 指令编码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @return 预加载指令按 NOP 处理并返回 VMM_OK，其余返回 VMM_ERR_FAIL
 */
static int arm_instgrp_uncond(uint32_t inst, arch_regs_t *regs, vmm_vcpu_t *vcpu)
{
    uint32_t op1;

    op1 = ARM_INST_DECODE(inst, ARM_INST_UNCOND_OP1_MASK, ARM_INST_UNCOND_OP1_SHIFT);

    if (!(op1 & 0x80)) {
        /* Memory hints and advanced SIMD instructions */
        switch (op1) {
            case 0B01000101:
            case 0B01001101:
            case 0B01010001:
            case 0B01011001:
            case 0B01010101:
            case 0B01011101:
            case 0B01100101:
            case 0B01101101:
            case 0B01110001:
            case 0B01111001:
                /* Treat all preload instructions as NOPs */
                arm_pc(regs) += 4;
                return VMM_OK;

            default:
                break;
        };
    }

    arm_unpredictable(regs, vcpu, inst, __func__);
    return VMM_ERR_FAIL;
}

/**
 * @brief ARM 指令模拟入口，按条件码与顶层操作字段分发指令组
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param inst 当前待模拟的 ARM 指令编码
 * @return 返回相应指令组的模拟结果；vcpu 为空或非普通模式、指令不可预测时
 *         返回 VMM_ERR_FAIL
 */
int emulate_arm_inst(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t inst)
{
    uint32_t cond, op1, op;

    /* Sanity check */
    if (!vcpu) {
        return VMM_ERR_FAIL;
    }

    if (!vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    cond = ARM_INST_DECODE(inst, ARM_INST_COND_MASK, ARM_INST_COND_SHIFT);
    op1  = ARM_INST_DECODE(inst, ARM_INST_OP1_MASK, ARM_INST_OP1_SHIFT);

    if (cond != 0xF) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (op1 & 0x6) {
            case 0x0:
                /* Data-processing and
                 * miscellaneous instructions */
                return arm_instgrp_dataproc(inst, regs, vcpu);

            case 0x2:
                op = ARM_INST_DECODE(inst, ARM_INST_OP_MASK, ARM_INST_OP_SHIFT);

                if (((op1 & 0x1) == 0x0) || (((op1 & 0x1) == 0x1) && op == 0x0)) {
                    /* Load/store word and
                     * unsigned byte instructions */
                    return arm_instgrp_ldrstr(inst, regs, vcpu);
                } else {
                    /* Media instructions */
                    return arm_instgrp_media(inst, regs, vcpu);
                }

                break;

            case 0x4:
                /* Branch, branch with link, and
                 * block data transfer instructions */
                return arm_instgrp_brblk(inst, regs, vcpu);

            case 0x6:
                /* Supervisor Call, and
                 * coprocessor instructions */
                return arm_instgrp_coproc(inst, regs, vcpu);

            default:
                break;
        };
    } else {
        /* Unconditional instructions */
        return arm_instgrp_uncond(inst, regs, vcpu);
    }

    arm_unpredictable(regs, vcpu, inst, __func__);

    return VMM_ERR_FAIL;
}
