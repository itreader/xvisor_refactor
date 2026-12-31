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
 * @file emulate_arm.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief header file to emulate ARM instructions
 */
#ifndef _EMULATE_ARM_H__
#define _EMULATE_ARM_H__

#include <vmm_types.h>

enum arm_shift_type {
    arm_shift_lsl,
    arm_shift_lsr,
    arm_shift_asr,
    arm_shift_ror,
    arm_shift_rrx
};

#define ARM_INST_BIT(inst, start)          (((inst) >> (start)) & 0x1)
#define ARM_INST_BITS(inst, end, start)    (((inst) << (31 - (end))) >> (31 + (start) - (end)))
#define ARM_INST_DECODE(inst, mask, shift) (((inst) & (mask)) >> (shift))
#define ARM_INST_ENCODE(val, mask, shift)  (((val) << (shift)) & (mask))

#define ARM_INST_LDRSTR_REGFORM2_END       25
#define ARM_INST_LDRSTR_REGFORM2_START     25
#define ARM_INST_LDRSTR_P_END              24
#define ARM_INST_LDRSTR_P_START            24
#define ARM_INST_LDRSTR_U_END              23
#define ARM_INST_LDRSTR_U_START            23
#define ARM_INST_LDRSTR_REGFORM1_END       22
#define ARM_INST_LDRSTR_REGFORM1_START     22
#define ARM_INST_LDRSTR_W_END              21
#define ARM_INST_LDRSTR_W_START            21
#define ARM_INST_LDRSTR_RN_END             19
#define ARM_INST_LDRSTR_RN_START           16
#define ARM_INST_LDRSTR_RT_END             15
#define ARM_INST_LDRSTR_RT_START           12
#define ARM_INST_LDRSTR_IMM12_END          11
#define ARM_INST_LDRSTR_IMM12_START        0
#define ARM_INST_LDRSTR_IMM5_END           11
#define ARM_INST_LDRSTR_IMM5_START         7
#define ARM_INST_LDRSTR_TYPE_END           6
#define ARM_INST_LDRSTR_TYPE_START         5
#define ARM_INST_LDRSTR_IMM4H_END          11
#define ARM_INST_LDRSTR_IMM4H_START        8
#define ARM_INST_LDRSTR_IMM4L_END          3
#define ARM_INST_LDRSTR_IMM4L_START        0
#define ARM_INST_LDRSTR_RM_END             3
#define ARM_INST_LDRSTR_RM_START           0

#define ARM_INST_DATAPROC_OP_MASK          0x02000000
#define ARM_INST_DATAPROC_OP_SHIFT         25
#define ARM_INST_DATAPROC_OP1_MASK         0x01F00000
#define ARM_INST_DATAPROC_OP1_SHIFT        20
#define ARM_INST_DATAPROC_RN_MASK          0x000F0000
#define ARM_INST_DATAPROC_RN_SHIFT         16
#define ARM_INST_DATAPROC_OP2_MASK         0x000000F0
#define ARM_INST_DATAPROC_OP2_SHIFT        4

#define ARM_INST_LDRSTR_A_MASK             0x02000000
#define ARM_INST_LDRSTR_A_SHIFT            25
#define ARM_INST_LDRSTR_OP1_MASK           0x01F00000
#define ARM_INST_LDRSTR_OP1_SHIFT          20
#define ARM_INST_LDRSTR_RN_MASK            0x000F0000
#define ARM_INST_LDRSTR_RN_SHIFT           16
#define ARM_INST_LDRSTR_B_MASK             0x00000010
#define ARM_INST_LDRSTR_B_SHIFT            4

#define ARM_INST_LDMSTM_W_END              21
#define ARM_INST_LDMSTM_W_START            21
#define ARM_INST_LDMSTM_RN_END             19
#define ARM_INST_LDMSTM_RN_START           16
#define ARM_INST_LDMSTM_REGLIST_END        15
#define ARM_INST_LDMSTM_REGLIST_START      0

#define ARM_INST_MOVW_I_IMM4_END           19
#define ARM_INST_MOVW_I_IMM4_START         16
#define ARM_INST_MOVW_I_RD_END             15
#define ARM_INST_MOVW_I_RD_START           12
#define ARM_INST_MOVW_I_IMM12_END          11
#define ARM_INST_MOVW_I_IMM12_START        0

#define ARM_INST_BRBLK_OP_END              25
#define ARM_INST_BRBLK_OP_START            20

#define ARM_INST_STCX_P_END                24
#define ARM_INST_STCX_P_START              24
#define ARM_INST_STCX_U_END                23
#define ARM_INST_STCX_U_START              23
#define ARM_INST_STCX_D_END                22
#define ARM_INST_STCX_D_START              22
#define ARM_INST_STCX_W_END                21
#define ARM_INST_STCX_W_START              21
#define ARM_INST_STCX_RN_END               19
#define ARM_INST_STCX_RN_START             16
#define ARM_INST_STCX_CRD_END              15
#define ARM_INST_STCX_CRD_START            12
#define ARM_INST_STCX_COPROC_END           11
#define ARM_INST_STCX_COPROC_START         8
#define ARM_INST_STCX_IMM8_END             7
#define ARM_INST_STCX_IMM8_START           0

#define ARM_INST_LDCX_I_P_END              24
#define ARM_INST_LDCX_I_P_START            24
#define ARM_INST_LDCX_I_U_END              23
#define ARM_INST_LDCX_I_U_START            23
#define ARM_INST_LDCX_I_D_END              22
#define ARM_INST_LDCX_I_D_START            22
#define ARM_INST_LDCX_I_W_END              21
#define ARM_INST_LDCX_I_W_START            21
#define ARM_INST_LDCX_I_RN_END             19
#define ARM_INST_LDCX_I_RN_START           16
#define ARM_INST_LDCX_I_CRD_END            15
#define ARM_INST_LDCX_I_CRD_START          12
#define ARM_INST_LDCX_I_COPROC_END         11
#define ARM_INST_LDCX_I_COPROC_START       8
#define ARM_INST_LDCX_I_IMM8_END           7
#define ARM_INST_LDCX_I_IMM8_START         0

#define ARM_INST_LDCX_L_P_END              24
#define ARM_INST_LDCX_L_P_START            24
#define ARM_INST_LDCX_L_U_END              23
#define ARM_INST_LDCX_L_U_START            23
#define ARM_INST_LDCX_L_D_END              22
#define ARM_INST_LDCX_L_D_START            22
#define ARM_INST_LDCX_L_W_END              21
#define ARM_INST_LDCX_L_W_START            21
#define ARM_INST_LDCX_L_CRD_END            15
#define ARM_INST_LDCX_L_CRD_START          12
#define ARM_INST_LDCX_L_COPROC_END         11
#define ARM_INST_LDCX_L_COPROC_START       8
#define ARM_INST_LDCX_L_IMM8_END           7
#define ARM_INST_LDCX_L_IMM8_START         0

#define ARM_INST_MCRRX_RT2_END             19
#define ARM_INST_MCRRX_RT2_START           16
#define ARM_INST_MCRRX_RT_END              15
#define ARM_INST_MCRRX_RT_START            12
#define ARM_INST_MCRRX_COPROC_END          11
#define ARM_INST_MCRRX_COPROC_START        8
#define ARM_INST_MCRRX_OPC1_END            7
#define ARM_INST_MCRRX_OPC1_START          4
#define ARM_INST_MCRRX_CRM_END             3
#define ARM_INST_MCRRX_CRM_START           0

#define ARM_INST_MRRCX_RT2_END             19
#define ARM_INST_MRRCX_RT2_START           16
#define ARM_INST_MRRCX_RT_END              15
#define ARM_INST_MRRCX_RT_START            12
#define ARM_INST_MRRCX_COPROC_END          11
#define ARM_INST_MRRCX_COPROC_START        8
#define ARM_INST_MRRCX_OPC1_END            7
#define ARM_INST_MRRCX_OPC1_START          4
#define ARM_INST_MRRCX_CRM_END             3
#define ARM_INST_MRRCX_CRM_START           0

#define ARM_INST_CDPX_OPC1_END             23
#define ARM_INST_CDPX_OPC1_START           20
#define ARM_INST_CDPX_CRN_END              19
#define ARM_INST_CDPX_CRN_START            16
#define ARM_INST_CDPX_CRD_END              15
#define ARM_INST_CDPX_CRD_START            12
#define ARM_INST_CDPX_COPROC_END           11
#define ARM_INST_CDPX_COPROC_START         8
#define ARM_INST_CDPX_OPC2_END             7
#define ARM_INST_CDPX_OPC2_START           5
#define ARM_INST_CDPX_CRM_END              3
#define ARM_INST_CDPX_CRM_START            0

#define ARM_INST_MCRX_OPC1_END             23
#define ARM_INST_MCRX_OPC1_START           21
#define ARM_INST_MCRX_CRN_END              19
#define ARM_INST_MCRX_CRN_START            16
#define ARM_INST_MCRX_RT_END               15
#define ARM_INST_MCRX_RT_START             12
#define ARM_INST_MCRX_COPROC_END           11
#define ARM_INST_MCRX_COPROC_START         8
#define ARM_INST_MCRX_OPC2_END             7
#define ARM_INST_MCRX_OPC2_START           5
#define ARM_INST_MCRX_CRM_END              3
#define ARM_INST_MCRX_CRM_START            0

#define ARM_INST_MRCX_OPC1_END             23
#define ARM_INST_MRCX_OPC1_START           21
#define ARM_INST_MRCX_CRN_END              19
#define ARM_INST_MRCX_CRN_START            16
#define ARM_INST_MRCX_RT_END               15
#define ARM_INST_MRCX_RT_START             12
#define ARM_INST_MRCX_COPROC_END           11
#define ARM_INST_MRCX_COPROC_START         8
#define ARM_INST_MRCX_OPC2_END             7
#define ARM_INST_MRCX_OPC2_START           5
#define ARM_INST_MRCX_CRM_END              3
#define ARM_INST_MRCX_CRM_START            0

#define ARM_INST_COPROC_OP1_MASK           0x03F00000
#define ARM_INST_COPROC_OP1_SHIFT          20
#define ARM_INST_COPROC_RN_MASK            0x000F0000
#define ARM_INST_COPROC_RN_SHIFT           16
#define ARM_INST_COPROC_CPRO_MASK          0x00000F00
#define ARM_INST_COPROC_CPRO_SHIFT         8
#define ARM_INST_COPROC_OP_MASK            0x00000010
#define ARM_INST_COPROC_OP_SHIFT           4

#define ARM_INST_UNCOND_OP1_MASK           0x0FF00000
#define ARM_INST_UNCOND_OP1_SHIFT          20

#define ARM_INST_COND_MASK                 0xF0000000
#define ARM_INST_COND_SHIFT                28
#define ARM_INST_OP1_MASK                  0x0E000000
#define ARM_INST_OP1_SHIFT                 25
#define ARM_INST_OP_MASK                   0x00000010
#define ARM_INST_OP_SHIFT                  4

#define arm_zero_extend(imm, bits)         ((uint32_t)(imm))
#define arm_align(addr, nbytes)            ((addr) - ((addr) % (nbytes)))

/**
 * @brief 报告不可预测指令并挂起对应虚拟 CPU
 *
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param vcpu 目标虚拟 CPU
 * @param inst 触发不可预测行为的指令编码
 * @param reason 不可预测原因说明字符串
 */
void arm_unpredictable(arch_regs_t *regs, vmm_vcpu_t *vcpu, uint32_t inst, const char *reason);

/**
 * @brief 对立即数按指定有效位宽做符号扩展
 *
 * @param imm 待符号扩展的立即数
 * @param len 立即数的有效位宽
 * @param bits 结果保留的位宽
 * @return 返回符号扩展并截断到 bits 位后的值
 */
uint32_t arm_sign_extend(uint32_t imm, uint32_t len, uint32_t bits);

/**
 * @brief 根据条件码与 CPSR 标志位判定条件是否满足
 *
 * @param cond 指令的 4 位条件码
 * @param regs 虚拟 CPU 的寄存器上下文
 * @return 条件满足返回 TRUE，否则返回 FALSE；条件码 0xE 恒为真
 */
bool arm_condition_check(uint32_t cond, arch_regs_t *regs);

#define arm_condition_passed(cond, regs) (((cond) == 0xE) ? TRUE : arm_condition_check((cond), (regs)))

/**
 * @brief 解码桶形移位器的立即数移位类型与移位量
 *
 * @param type 移位类型编码（0~3，分别对应 LSL/LSR/ASR/ROR 或 RRX）
 * @param imm5 5 位立即数移位量
 * @param shift_t 输出参数，写入解析得到的移位类型
 * @return 返回实际移位量（LSR/ASR 且 imm5 为 0 时取 32，RRX 时取 1）；
 *         type 非法时返回 0
 */
uint32_t arm_decode_imm_shift(uint32_t type, uint32_t imm5, uint32_t *shift_t);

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
uint32_t arm_shift_c(uint32_t val, uint32_t shift_t, uint32_t shift_n, uint32_t cin, uint32_t *cout);

/**
 * @brief 按指定移位类型对值进行移位（不关心进位输出）
 *
 * @param val 待移位的值
 * @param shift_t 移位类型（LSL/LSR/ASR/ROR/RRX）
 * @param shift_n 移位位数
 * @param cin 进位输入
 * @return 返回移位后的值
 */
static inline uint32_t arm_shift(uint32_t val, uint32_t shift_t, uint32_t shift_n, uint32_t cin)
{
    return arm_shift_c(val, shift_t, shift_n, cin, NULL);
}

/**
 * @brief 展开 12 位数据加工立即数并计算进位
 *
 * @param imm12 12 位立即数（低 8 位为值，高 4 位为右移倍数）
 * @param cin 进位输入
 * @param cout 输出参数，非空时写入旋转移位后的进位
 * @return 返回按 imm12 高 4 位旋转移位后的立即数值
 */
static inline uint32_t arm_expand_imm_c(uint32_t imm12, uint32_t cin, uint32_t *cout)
{
    return arm_shift_c((imm12 & 0xFF), arm_shift_ror, 2 * (imm12 >> 8), cin, cout);
}

/**
 * @brief 展开 12 位数据加工立即数（进位取自 CPSR）
 *
 * @param regs 虚拟 CPU 的寄存器上下文，提供 CPSR 进位标志
 * @param imm12 12 位立即数（低 8 位为值，高 4 位为右移倍数）
 * @return 返回按 imm12 高 4 位旋转移位后的立即数值
 */
static inline uint32_t arm_expand_imm(arch_regs_t *regs, uint32_t imm12)
{
    return arm_expand_imm_c(imm12, (arm_cpsr(regs) >> CPSR_CARRY_SHIFT) & 0x1, NULL);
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
uint32_t arm_add_with_carry(uint32_t x, uint32_t y, uint32_t cin, uint32_t *cout, uint32_t *oout);

/**
 * @brief ARM 指令模拟入口，按条件码与顶层操作字段分发指令组
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param inst 当前待模拟的 ARM 指令编码
 * @return 返回相应指令组的模拟结果；vcpu 为空或非普通模式、
 *         指令不可预测时返回 VMM_ERR_FAIL
 */
int emulate_arm_inst(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t inst);

#endif
