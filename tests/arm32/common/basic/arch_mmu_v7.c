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
 * @file arch_mmu_v7.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARMv7（含 v7ve）版 "basic" 客户机 MMU 测试实现
 *
 * @details 以 ARMv7 短描述符编码构造两级页表（L1 section/coarse 表 + L2
 *          4KB 小页表），通过真实触发数据异常并由 `arm_mmu_data_abort()`
 *          比对 DFSR/DFAR 的方式，验证翻译故障、域（DACR）与 AP 权限矩阵
 *          等 MMU 语义。页表项位域与故障编码以本目录 `arm_defines.h`
 *          为准；`board_arch` 为 v7/v7ve 时由 Makefile.inc 选入编译。
 */

#include <arch_board.h>
#include <arch_mmu.h>
#include <arm_defines.h>
#include <arm_inline_asm.h>

/* MMU 测试页表与测试区状态（仅本文件可见）。
 * Doxygen 无法解析夹在类型与变量名之间的 __attribute__((aligned(...)))，
 * 故这一段用 Doxygen 的条件注释从文档中隐去，各变量的说明保留在行尾普通注释里。 */
/** @cond MMU_TEST_STATE */
uint32_t __attribute__((aligned(TTBL_L1TBL_SIZE))) l1[TTBL_L1TBL_SIZE / 4]; /* L1 页表：16KB 对齐、4096 项，每项覆盖 1MB 的 section 或 coarse 页表窗口 */
uint32_t __attribute__((aligned(TTBL_L2TBL_SIZE))) l2[TTBL_L2TBL_SIZE / 4]; /*  L2 小页表：1KB 对齐、256 项，物理基址即本数组地址，挂在 l2_mapva 的 coarse 表项下 */
uint32_t                                           l2_mapva;                /**< L2 页表的虚拟映射基址（1MB 对齐），页级故障地址 = 表项下标<<12 + l2_mapva */

uint32_t test_area_pa;   /**< 测试数据区物理基址（复用代码段之后第二个额外 1MB 段，与 l2_mapva 同值，恒等映射） */
uint32_t test_area_size; /**< 测试数据区大小，恒置为 1 个 section（0x100000），当前无读取者 */
/** @endcond */

/**
 * @brief SWI（软件中断）测试路径：识别 `svc 0x1` 并切回 Supervisor 模式
 *
 * @details 异常入口 `_software_interrupt`（lr 偏移 4）已把 `lr_svc` 归一到
 *          SVC 指令本身，故 `regs->pc` 即引发异常的指令地址：读出该 32 位
 *          指令字并屏蔽高 8 位条件域，比较 SWI 立即数（低 24 位）。立即数
 *          为 `0x1`（即 `ARM_MMU_TEST_SWITCH_TO_SUPER()`）时，把保存的 CPSR
 *          模式域改写为 Supervisor、pc 加 4 跳过该指令，异常返回
 *          （`movs pc, lr`）后测试代码即以特权模式继续执行——这是用户模式
 *          权限测试结束后返回特权上下文的唯一通道；其他立即数不做处理。
 * @param[in,out] regs 异常现场快照，本函数修改其 cpsr 模式域与 pc
 *
 * @note 对立即数非 0x1 的 SVC 不推进 pc，异常返回后会在原地址反复陷入，
 *       形成死循环；且只识别 ARM 态编码，Thumb 态 `svc` 无法匹配。属代码
 *       现状，本批仅登记不改。
 */
void arm_mmu_syscall(struct pt_regs *regs)
{
    uint32_t inst = 0x0;
    inst          = *((uint32_t *)regs->pc);
    inst &= 0x00FFFFFF;

    if (inst == 0x1) {
        regs->cpsr &= ~CPSR_MODE_MASK;
        regs->cpsr |= CPSR_MODE_SUPERVISOR;
        regs->pc += 4;
    }
}

extern void _switch_to_user_mode(uint32_t, uint32_t); /**< 汇编入口：切换到用户模式并把栈切到 usr 栈（见 arch_entry_v7.S） */

/** @name 特权/用户模式切换测试宏
 *  @{ */
#define ARM_MMU_TEST_SWITCH_TO_USER()  _switch_to_user_mode(0x0, 0x0) /**< 调用汇编例程切入用户模式（返回地址由汇编内部保存） */
#define ARM_MMU_TEST_SWITCH_TO_SUPER() asm("svc 0x1")                 /**< 以立即数 0x1 触发 SVC，由 arm_mmu_syscall() 把现场切回 Supervisor 模式 */
/**@}*/

/** @name 取指异常测试期望与结果
 *  @{ */
uint32_t test_prefetch_abort_fs;     /**< 期望的取指故障状态编码（6 位长描述符编码） */
uint32_t test_prefetch_abort_far;    /**< 期望的取指故障地址（IFAR 值） */
uint32_t test_prefetch_abort_result; /**< 命中期望时由处理程序置 1 的结果标志 */
/**@}*/

/**
 * @brief 取指异常（Prefetch Abort）测试路径：核对 IFSR/IFAR 后跳过故障指令
 *
 * @details 读取 CP15 的 IFSR 与 IFAR，按 ARMv7 短描述符的长故障编码拼出
 *          6 位故障码 `FS = (IFSR[10] << 4) | IFSR[3:0]`（FS4 位位于
 *          IFSR[10]）。仅当故障码与故障地址同时等于期望的
 *          `test_prefetch_abort_fs/test_prefetch_abort_far` 时，才把
 *          `test_prefetch_abort_result` 记为 1；随后 `regs->pc += 4`：
 *          入口已把 lr_ifabt 减 4 指向故障取指，加 4 即跳过该指令继续执行
 *          （而不是按体系结构惯例原地重试取指）。
 * @param[in,out] regs 异常现场快照，本函数修改其 pc
 *
 * @note `test_prefetch_abort_fs/far` 在当前全部测试序列中从未被赋值，
 *       即期望值恒为 0，正常故障不可能同时命中两者，取指异常核对实际是
 *       休眠路径；`test_prefetch_abort_result` 也没有任何消费者。属代码
 *       现状，本批仅登记不改。
 */
void arm_mmu_prefetch_abort(struct pt_regs *regs)
{
    uint32_t ifsr, ifar, fs;

    ifsr = read_ifsr();
    ifar = read_ifar();
    fs   = (ifsr & IFSR_FS4_MASK) >> IFSR_FS4_SHIFT;
    fs   = (fs << 4) | (ifsr & IFSR_FS_MASK);

    if ((fs == test_prefetch_abort_fs) && (ifar == test_prefetch_abort_far)) {
        test_prefetch_abort_result = 1;
    }

    regs->pc += 4;
}

/** @name 数据异常测试期望与结果
 *  @{ */
uint32_t test_data_abort_fs;     /**< 期望的数据故障状态编码（6 位，DFSR[10]<<4 | DFSR[3:0]） */
uint32_t test_data_abort_far;    /**< 期望的数据故障地址（DFAR 值） */
uint32_t test_data_abort_wnr;    /**< 期望的访问方向：1 为写，0 为读（DFSR[11]） */
uint32_t test_data_abort_dom;    /**< 期望的故障域编号；当前实现仅用于自比对（见处理程序说明） */
uint32_t test_data_abort_result; /**< 命中全部期望时由处理程序置 1 的结果标志，测试体据此记 pass/fail */
/**@}*/

/**
 * @brief 数据异常（Data Abort）测试路径：核对 DFSR 故障码/地址/读写方向
 *
 * @details 读取 DFSR 与 DFAR：6 位故障码 `FS = (DFSR[10] << 4) | DFSR[3:0]`
 *          （ARMv7 短描述符长编码），读写方向 `WNR = DFSR[11]`（1 写 0 读）。
 *          域编号 DFSR[7:4] 本可用来区分故障所属域，但因 QEMU 在该字段生成
 *          错误值（见代码中 `#if 0` 的 FIXME 注释），改取
 *          `dom = test_data_abort_dom` 绕过；仅当 `fs`、`dfar`、`wnr`、
 *          `dom` 四项全部匹配期望时置 `test_data_abort_result = 1`。最后
 *          `regs->pc += 4`：入口已把 lr_dfabt 减 8 指向故障访存指令，加 4
 *          即跳过该次访问（体系结构惯例是返回时原地重试，本测试主动放弃
 *          重执行，使计数得以继续）。
 * @param[in,out] regs 异常现场快照，本函数修改其 pc
 *
 * @note dom 直接取期望值赋值，条件里 `(dom == test_data_abort_dom)` 恒真，
 *       域故障与权限故障实际只靠 `fs` 编码区分（DOMAIN/PERM/TRANS 各不相同），
 *       结论仍成立但核对逻辑被削弱。属代码现状，本批仅登记不改。
 */
void arm_mmu_data_abort(struct pt_regs *regs)
{
    uint32_t dfsr, dfar, fs, dom, wnr;

    dfsr = read_dfsr();
    dfar = read_dfar();
    fs   = (dfsr & DFSR_FS4_MASK) >> DFSR_FS4_SHIFT;
    fs   = (fs << 4) | (dfsr & DFSR_FS_MASK);
    wnr  = (dfsr & DFSR_WNR_MASK) >> DFSR_WNR_SHIFT;
#if 0 /* FIXME: QEMU generate wrong domain value in DFSR */
    dom = (dfsr & DFSR_DOM_MASK) >> DFSR_DOM_SHIFT;
#else
    dom = test_data_abort_dom;
#endif

    if ((fs == test_data_abort_fs) && (dfar == test_data_abort_far) && (wnr == test_data_abort_wnr) && (dom == test_data_abort_dom)) {
        test_data_abort_result = 1;
    }

    regs->pc += 4;
}

/**
 * @brief 对一组空闲 L1 表项执行 Section 级（1MB）页表测试序列
 *
 * @details 以两个当前处于故障态（未映射）的 L1 表项索引 free_sec0/free_sec1
 *          （对应虚拟地址 = 索引 << 20）为载体，按四个阶段逐项检查并累加
 *          total/pass/fail；故障期望经文件全局 `test_data_abort_*` 变量传给
 *          `arm_mmu_data_abort()`，由 `test_data_abort_result` 回读判定：
 *          - 阶段 1（未映射读写）：对段首、段中（-4）、段尾（-4）三个地址
 *            先写后读，期望 Section 级转换故障 `DFSR_FS_TRANS_FAULT_SECTION`
 *            （6 位编码 5），写/读时分别期望 WNR=1/0；
 *          - 阶段 2（映射别名读写）：把两个表项都指向物理测试区
 *            `test_area_pa`（域=DOM_CHECKAP 即域 0、AP=`TTBL_AP_SRW_URW`、
 *            C=1、section 类型），在两个别名窗口交叉写入 0xC001BABE/
 *            0xD00DFEED 并逐点核对，随后清表项并 `invalid_tlb()`；
 *          - 阶段 3（域检查）：域 0=Client 且 AP=`TTBL_AP_S_U` 时特权写/读
 *            期望权限故障（PERM_FAULT_SECTION）；域 1=Manager 时 AP 被绕过、
 *            写读应成功；域 2=NoAccess 时任意访问期望域故障
 *            （DOMAIN_FAULT_SECTION）；
 *          - 阶段 4（AP 权限矩阵）：按 ARMv7 section 的 AP[2:0] 编码逐一
 *            验证 S_U、SRW_U、SRW_UR、SRW_URW、SR_U、SR_UR_DEPRICATED、
 *            SR_UR 各组合在特权/用户（经 ARM_MMU_TEST_SWITCH_TO_USER()/
 *            SUPER() 切换现场模式）下的读写许可；其中 3 位编码的
 *            SR_U/SR_UR(_DEPRICATED) 必须拆成 AP2（bit 15）与 AP[1:0]
 *            （bits[11:10]）两段写入表项。
 *          页表项位域均按本目录 `arm_defines.h` 的宏定义拼装。
 * @param[in] free_sec0 第一个空闲 L1 表项索引（作为主要测试窗口）
 * @param[in] free_sec1 第二个空闲 L1 表项索引（与 free_sec0 别名到同一物理区）
 * @param[out] total 累加子检查点总数
 * @param[out] pass 累加判定通过的子检查点数
 * @param[out] fail 累加判定失败的子检查点数
 *
 * @note 局部变量 `tmp` 身兼两职：既是"读操作触发异常"时的接收变量，又是
 *       页表项模板，读到的值从不校验（读访问仅为制造 WNR=0 的故障场景）；
 *       阶段 4 的 4.5/4.6/4.7 先用 `TTBL_AP_SRW_U` 建立表项写入签名值再
 *       重建为 AP2 拆分布局，属预期的准备步骤。另每次改写表项后都调用
 *       `invalid_tlb()` 全局作废 TLB，未用按 MVA 作废的粒度。属代码现状，
 *       本批仅登记不改。
 */
static void arm_mmu_section_test_iter(uint32_t free_sec0, uint32_t free_sec1, uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    volatile uint32_t *test_ptr = NULL;
    uint32_t           tmp;

    /* 1. Unmapped Read/Write test */
    /* 1.1 */
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 1.2 */
    test_ptr               = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 4);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 1.3 */
    test_ptr               = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 4);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 2. Mapped Read/Write test */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    l1[free_sec1] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    test_ptr      = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 8);
    test_ptr[0]   = 0xC001BABE;
    test_ptr      = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    test_ptr[0]   = 0xC001BABE;
    test_ptr      = (uint32_t *)(free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)((free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 8);
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)((free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 8);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)(free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 8);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_sec1 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[free_sec0] = 0x0;
    l1[free_sec1] = 0x0;
    invalid_tlb();

    /* 3. Domain Access test */
    /* 3.1 */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 3.2 */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_BYPASSAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    test_ptr[0]   = 0xC001BABE;
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 3.3 */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_NOACCESS << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_DOMAIN_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_NOACCESS;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr               = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + (TTBL_L1TBL_SECTION_PAGE_SIZE / 2) - 8);
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr               = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[free_sec0] = 0x0;
    invalid_tlb();

    /* 4. Permission Access test */
    /* 4.1 TTBL_AP_S_U */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.2 TTBL_AP_SRW_U */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    test_ptr[1]   = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.3 TTBL_AP_SRW_UR */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_UR << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0x0;
    test_ptr[1]   = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0xC001BABE;
    test_ptr[1] = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    test_ptr[0]            = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.4 TTBL_AP_SRW_URW */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    test_ptr[1]   = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_ptr[0] = 0xC001BABE;
    test_ptr[1] = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.5 TTBL_AP_SR_U */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    l1[free_sec0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (((TTBL_AP_SR_U & 0x4) >> 2) << TTBL_L1TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_U & 0x3) << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.6 TTBL_AP_SR_UR_DEPRICATED */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    l1[free_sec0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (((TTBL_AP_SR_UR_DEPRICATED & 0x4) >> 2) << TTBL_L1TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_UR_DEPRICATED & 0x3) << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();
    /* 4.7 TTBL_AP_SR_UR */
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0] = tmp | (test_area_pa);
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_ptr[0]   = 0xC001BABE;
    l1[free_sec0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    tmp |= (((TTBL_AP_SR_UR & 0x4) >> 2) << TTBL_L1TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_UR & 0x3) << TTBL_L1TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L1TBL_TTE_C_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l1[free_sec0] = 0x0;
    invalid_tlb();

    return;
}

/**
 * @brief 对一组空闲 L2 表项执行小页（4KB）级页表测试序列
 *
 * @details 测试载体是挂在 L1 coarse 表项下的 4KB 页表 `l2[]`：页虚拟地址 =
 *          表项索引 << 12 + `l2_mapva`。与 Section 测试同构地分四个阶段
 *          累加 total/pass/fail，故障期望同样经 `test_data_abort_*` 全局
 *          与 `arm_mmu_data_abort()` 交互，但期望编码换成页级：
 *          - 阶段 1：未映射页的先写后读，期望
 *            `DFSR_FS_TRANS_FAULT_PAGE`（6 位编码 7），与 Section 级编码 5
 *            区分页/段两级转换故障；
 *          - 阶段 2：两个空闲表项以 `TTBL_AP_SRW_URW` + C=1 +
 *            `TTBL_L2TBL_TTE_TYPE_SMALL_XN`（小页且不可执行，数据测试不需
 *            取指）映射到 `test_area_pa`，别名窗口交叉读写校验后清表并
 *            `invalid_tlb()`；
 *          - 阶段 3（域检查）：改写 `l2_mapva` 所在 L1 coarse 表项的域字段
 *            （原值先存于 `tmp1`，各子项测完恢复），Client 域期望页级权限
 *            故障、Manager 域应直接可读写、NoAccess 域期望
 *            `DFSR_FS_DOMAIN_FAULT_PAGE`；
 *          - 阶段 4（AP 权限矩阵）：小页表项用 AP2（bit 9）+ AP[1:0]
 *            （bits[5:4]）的 ARMv7 编码，逐一验证 7 种 AP 组合的特权/用户
 *            许可；3 位编码组合以 `(值 & 0x4) >> 2` 与 `(值 & 0x3)` 拆分
 *            写入，测试用户模式时经 ARM_MMU_TEST_SWITCH_TO_USER()/
 *            SUPER() 进出。
 * @param[in] free_page0 第一个空闲 L2 表项索引（主要测试窗口）
 * @param[in] free_page1 第二个空闲 L2 表项索引（与 free_page0 别名到同一物理页）
 * @param[out] total 累加子检查点总数
 * @param[out] pass 累加判定通过的子检查点数
 * @param[out] fail 累加判定失败的子检查点数
 *
 * @note 与 Section 测试一样用 `tmp` 兼任故障读接收与表项模板；阶段 3 恢复
 *       L1 表项时只回写 `tmp1`，对 L2 表项单独清零后依赖 `invalid_tlb()`
 *       全局作废，粒度粗但正确。属代码现状，本批仅登记不改。
 */
static void arm_mmu_page_test_iter(uint32_t free_page0, uint32_t free_page1, uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    volatile uint32_t *test_ptr = NULL;
    uint32_t           tmp, tmp1;

    /* 1. Unmapped Read/Write test */
    /* 1.1 */
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 1.2 */
    test_ptr               = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 4);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 1.3 */
    test_ptr               = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 4);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_TRANS_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    /* 2. Mapped Read/Write test */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    l2[free_page1] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr       = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 8);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr       = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr       = (uint32_t *)(free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[1]    = 0xD00DFEED;
    test_ptr       = (uint32_t *)((free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 8);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[1]    = 0xD00DFEED;
    test_ptr       = (uint32_t *)((free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[1]    = 0xD00DFEED;
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 8);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)(free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 8);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_page1 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l2[free_page0] = 0x0;
    l2[free_page1] = 0x0;
    invalid_tlb();

    /* 3. Domain Access test */
    tmp1 = l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT];
    /* 3.1 */
    tmp  = l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT];
    tmp &= ~TTBL_L1TBL_TTE_DOM_MASK;
    tmp |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp1;
    l2[free_page0]                              = 0x0;
    invalid_tlb();
    /* 3.2 */
    tmp = l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT];
    tmp &= ~TTBL_L1TBL_TTE_DOM_MASK;
    tmp |= (TTBL_L1TBL_TTE_DOM_BYPASSAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr[1]    = 0xD00DFEED;
    test_ptr       = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr[1]    = 0xD00DFEED;
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp1;
    l2[free_page0]                              = 0x0;
    invalid_tlb();
    /* 3.3 */
    tmp = l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT];
    tmp &= ~TTBL_L1TBL_TTE_DOM_MASK;
    tmp |= (TTBL_L1TBL_TTE_DOM_NOACCESS << TTBL_L1TBL_TTE_DOM_SHIFT);
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_DOMAIN_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_NOACCESS;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr               = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + (TTBL_L2TBL_SMALL_PAGE_SIZE / 2) - 8);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr               = (uint32_t *)((free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT) + TTBL_L2TBL_SMALL_PAGE_SIZE - 8);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp1;
    l2[free_page0]                              = 0x0;
    invalid_tlb();

    /* 4. Permission Access test */
    /* 4.1 TTBL_AP_S_U */
    tmp = 0x0;
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_wnr    = 1;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.2 TTBL_AP_SRW_U */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr[1]    = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.3 TTBL_AP_SRW_UR */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_UR << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0x0;
    test_ptr[1]    = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0xC001BABE;
    test_ptr[1] = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    test_ptr[0]            = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.4 TTBL_AP_SRW_URW */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    test_ptr[1]    = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_ptr[0] = 0xC001BABE;
    test_ptr[1] = 0xD00DFEED;
    (*total)++;

    if (test_ptr[0] == 0xC001BABE && test_ptr[1] == 0xD00DFEED) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_ptr[0] = 0x0;
    test_ptr[1] = 0x0;
    (*total)++;

    if (test_ptr[0] == 0x0 && test_ptr[1] == 0x0) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.5 TTBL_AP_SR_U */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    l2[free_page0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (((TTBL_AP_SR_U & 0x4) >> 2) << TTBL_L2TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_U & 0x3) << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_wnr    = 0;
    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.6 TTBL_AP_SR_UR_DEPRICATED */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    l2[free_page0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (((TTBL_AP_SR_UR_DEPRICATED & 0x4) >> 2) << TTBL_L2TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_UR_DEPRICATED & 0x3) << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();
    /* 4.7 TTBL_AP_SR_UR */
    tmp = 0x0;
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0] = tmp | (test_area_pa);
    test_ptr       = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr       = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_ptr[0]    = 0xC001BABE;
    l2[free_page0] = 0x0;
    invalid_tlb();
    tmp = 0x0;
    tmp |= (((TTBL_AP_SR_UR & 0x4) >> 2) << TTBL_L2TBL_TTE_AP2_SHIFT);
    tmp |= ((TTBL_AP_SR_UR & 0x3) << TTBL_L2TBL_TTE_AP_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_XN;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *test_ptr              = 0x0;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_wnr    = 1;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    (*total)++;

    if (test_ptr[0] == 0xC001BABE) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_SUPER();
    l2[free_page0] = 0x0;
    invalid_tlb();

    return;
}

#define TEST_SECTION_COUNT 10 /**< Section 测试套一次扫描收集并迭代的空闲 L1 表项个数 */

/**
 * @brief Section 级 MMU 测试套入口（`mmu_test` 命令调用）
 *
 * @details 先读 SCTLR 的 M 位：若 MMU 未开启则记 setup_required 并调用
 *          `arch_mmu_setup()` 自建最小页表环境，结束时同样按需
 *          `arch_mmu_cleanup()` 关闭，保证在裸机与已开 MMU 两种上下文下
 *          都能自洽运行。随后清零 total/pass/fail，扫描整张 L1 表
 *          （`TTBL_L1TBL_SIZE / 4` 项）收集表项类型为
 *          `TTBL_L1TBL_TTE_TYPE_FAULT` 的空闲下标，凑满
 *          `TEST_SECTION_COUNT`（10）个即停；最后对第 i 个空闲表项调用
 *          `arm_mmu_section_test_iter()`，配对窗口取其环形下一项
 *          （i+1 mod 10）以覆盖双别名场景。
 * @param[out] total 本套子检查点总数（由迭代函数累加）
 * @param[out] pass 判定通过的子检查点数
 * @param[out] fail 判定失败的子检查点数；`fail == 0` 即 ARMv7 Section
 *                  语义全部符合预期，`arch_mmu_page_test()` 同理
 *
 * @note 若空闲表项不足 10 个，`free_sec[]` 的剩余元素未初始化即被当作
 *       表项下标使用，可能越界访问页表。属代码现状，本批仅登记不改。
 */
void arch_mmu_section_test(uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    int      setup_required = 0;
    uint32_t ite, pos, free_sec[TEST_SECTION_COUNT];
    uint32_t sctlr = read_sctlr();

    if (!(sctlr & SCTLR_M_MASK)) {
        setup_required = 1;
    }

    if (setup_required) {
        arch_mmu_setup();
    }

    /* Initialize statistics */
    *total = 0x0;
    *pass  = 0x0;
    *fail  = 0x0;

    /* Prepare list of free sections */
    pos    = 0;

    for (ite = 0; ite < (TTBL_L1TBL_SIZE / 4); ite++) {
        if ((l1[ite] & TTBL_L1TBL_TTE_TYPE_MASK) == TTBL_L1TBL_TTE_TYPE_FAULT) {
            free_sec[pos] = ite;
            pos++;
        }

        if (pos == TEST_SECTION_COUNT) {
            break;
        }
    }

    /* Run a fixed set of test for all free sections */
    for (ite = 0; ite < TEST_SECTION_COUNT; ite++) {
        arm_mmu_section_test_iter(free_sec[ite], free_sec[(ite + 1) % TEST_SECTION_COUNT], total, pass, fail);
    }

    if (setup_required) {
        arch_mmu_cleanup();
    }

    return;
}

#define TEST_PAGE_COUNT 10 /**< 页级测试套一次扫描收集并迭代的空闲 L2 表项个数 */

/**
 * @brief 小页级 MMU 测试套入口（`mmu_test` 命令调用）
 *
 * @details 流程与 `arch_mmu_section_test()` 相同：按需 `arch_mmu_setup()`
 *          补齐 MMU 环境、清零统计，然后扫描整张 L2 表
 *          （`TTBL_L2TBL_SIZE / 4` 项）收集类型为
 *          `TTBL_L2TBL_TTE_TYPE_FAULT` 的空闲页表项，凑满
 *          `TEST_PAGE_COUNT`（10）个即停，对相邻环形配对调用
 *          `arm_mmu_page_test_iter()`。区别在于测试对象是 4KB 小页描述
 *          符（AP/C/XN 位域与故障编码均为页级），且故障地址受
 *          `l2_mapva` 基址约束。
 * @param[out] total 本套子检查点总数（由迭代函数累加）
 * @param[out] pass 判定通过的子检查点数
 * @param[out] fail 判定失败的子检查点数
 *
 * @note 同样存在空闲项不足 10 个时 `free_page[]` 读未初始化的风险；
 *       L2 表整体只有 256 项，若已被 `arch_mmu_setup()` 之外的测试占用
 *       过多则更容易触发。属代码现状，本批仅登记不改。
 */
void arch_mmu_page_test(uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    int      setup_required = 0;
    uint32_t ite, pos, free_page[TEST_PAGE_COUNT];
    uint32_t sctlr = read_sctlr();

    if (!(sctlr & SCTLR_M_MASK)) {
        setup_required = 1;
    }

    if (setup_required) {
        arch_mmu_setup();
    }

    /* Initialize statistics */
    *total = 0x0;
    *pass  = 0x0;
    *fail  = 0x0;

    /* Prepare list of free sections */
    pos    = 0;

    for (ite = 0; ite < (TTBL_L2TBL_SIZE / 4); ite++) {
        if ((l2[ite] & TTBL_L2TBL_TTE_TYPE_MASK) == TTBL_L2TBL_TTE_TYPE_FAULT) {
            free_page[pos] = ite;
            pos++;
        }

        if (pos == TEST_PAGE_COUNT) {
            break;
        }
    }

    /* Run a fixed set of test for all free sections */
    for (ite = 0; ite < TEST_PAGE_COUNT; ite++) {
        arm_mmu_page_test_iter(free_page[ite], free_page[(ite + 1) % TEST_PAGE_COUNT], total, pass, fail);
    }

    if (setup_required) {
        arch_mmu_cleanup();
    }

    return;
}

/**
 * @brief 查询 MMU 地址转换是否开启
 *
 * @details 读取 SCTLR 并测试 M 位（bit 0）。
 * @return M 位置位返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_is_enabled(void)
{
    uint32_t sctlr = read_sctlr();

    if (sctlr & SCTLR_M_MASK) {
        return TRUE;
    }

    return FALSE;
}

extern uint8_t _code_start; /**< 链接脚本 firmware.ld 给出的代码段起始地址符号 */
extern uint8_t _code_end;   /**< 链接脚本 firmware.ld 给出的代码段结束地址符号 */

/**
 * @brief 构造 "basic" 客户机在 ARMv7 上的最小可用翻译环境并开启 MMU
 *
 * @details SCTLR.M 已置位时直接返回。否则依次：清空 `l2[]`、`l1[]`；以
 *          "域号=DOM_CHECKAP（域 0）、AP=`TTBL_AP_SRW_URW`、C=1、section
 *          类型"为代码段模板，把覆盖 [_code_start, _code_end] 的所有 1MB
 *          段映射为恒等段，代码不在 0 地址时补映射 0x0 的异常向量段；再
 *          在代码段之后额外映射两个 1MB 段——第一个留给测试写数据，第二
 *          个的段号 `sec_end` 同时用作 L2 页表的虚拟基址 `l2_mapva`、L1
 *          coarse 表项落点和数据测试区物理基址 `test_area_pa`（恒等映射）；
 *          外设映射把模板 C 位清除并置 `TTBL_L1TBL_TTE_XN_MASK`（按本目录
 *          `arm_defines.h` 的位定义），按 arch_board_iosection_count()/
 *          addr() 枚举的每个 IO 段建立不可执行、不可缓存的 section；
 *          L2 表所在段用 `TTBL_L1TBL_TTE_TYPE_L2TBL` coarse 表项指向物理
 *          地址 `&l2`。最后写 DACR：域 0=Client（校验 AP）、域 1=Manager
 *          （绕过 AP）、域 2=NoAccess（一律拒绝）——页表项宏
 *          DOM_CHECKAP/BYPASSAP/NOACCESS 同时充当域编号，使测试只需改写
 *          表项域字段即可切换 DACR 语义；写 TTBR0=`&l1` 后在原有 SCTLR
 *          值上仅叠加 M 位并写回。
 *
 * @note 本测试只使用 TTBR0 单表翻译，未触碰 TTBCR（PD0/AMA/S 等 ARMv7
 *       位）与 Auxiliary Control Register，沿用复位/hypervisor 已配置值，
 *       与 arch/arm/cpu/arm32ve 的完整初始化不同；另 IO 段用的
 *       `TTBL_L1TBL_TTE_XN_MASK` 与 v5 的 `REQ` 位同为 0x10，其 section
 *       位域位置以测试头文件定义为准。属代码现状，本批仅登记不改。
 */
void arch_mmu_setup(void)
{
    uint32_t s, sec, sec_tmpl = 0x0, sec_start = 0x0, sec_end = 0x0;
    uint32_t sctlr = read_sctlr();

    /* If MMU already enabled then return */
    if (sctlr & SCTLR_M_MASK) {
        return;
    }

    /* Reset memory for L2 */
    for (sec = 0; sec < (TTBL_L2TBL_SIZE / 4); sec++) {
        l2[sec] = 0x0;
    }

    /* Reset memory for L1 */
    for (sec = 0; sec < (TTBL_L1TBL_SIZE / 4); sec++) {
        l1[sec] = 0x0;
    }

    /* Section entry template for code */
    sec_tmpl = 0x0;
    sec_tmpl |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    sec_tmpl |= (TTBL_AP_SRW_URW << TTBL_L1TBL_TTE_AP_SHIFT);
    sec_tmpl |= TTBL_L1TBL_TTE_C_MASK;
    sec_tmpl |= TTBL_L1TBL_TTE_TYPE_SECTION;

    /* Create section entries for code */
    sec_start = ((uint32_t)&_code_start) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);
    sec_end   = ((uint32_t)&_code_end) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);

    for (sec = sec_start; sec <= sec_end; sec += TTBL_L1TBL_SECTION_PAGE_SIZE) {
        l1[sec / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec;
    }

    sec_end += TTBL_L1TBL_SECTION_PAGE_SIZE;

    /* Creation section entries for exception vectors */
    if (sec_start > 0x0) {
        l1[0] = sec_tmpl | 0x0;
    }

    /* Map an additional section after code */
    sec                                    = sec_end;
    l1[sec / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec;
    sec_end += TTBL_L1TBL_SECTION_PAGE_SIZE;

    /* Section entry template for I/O */
    sec_tmpl &= ~TTBL_L1TBL_TTE_C_MASK;
    sec_tmpl |= TTBL_L1TBL_TTE_XN_MASK;

    /* Create section entries for IO */
    for (s = 0; s < arch_board_iosection_count(); s++) {
        sec                                    = arch_board_iosection_addr(s) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);
        l1[sec / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec;
    }

    /* Map an l2 table after (code + additional section) */
    sec_tmpl = 0x0;
    sec_tmpl |= TTBL_L1TBL_TTE_TYPE_L2TBL;
    l2_mapva                                    = sec_end;
    l1[l2_mapva / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | (uint32_t)(&l2);

    /* Setup test area in physical RAM */
    test_area_pa                                = sec_end;
    test_area_size                              = TTBL_L1TBL_SECTION_PAGE_SIZE;

    /* Write DACR */
    sec                                         = 0x0;
    sec |= (TTBL_DOM_CLIENT << (2 * TTBL_L1TBL_TTE_DOM_CHECKAP));
    sec |= (TTBL_DOM_MANAGER << (2 * TTBL_L1TBL_TTE_DOM_BYPASSAP));
    sec |= (TTBL_DOM_NOACCESS << (2 * TTBL_L1TBL_TTE_DOM_NOACCESS));
    write_dacr(sec);

    /* Write TTBR0 */
    write_ttbr0((uint32_t)&l1);

    /* Enable MMU */
    sctlr |= SCTLR_M_MASK;
    write_sctlr(sctlr);

    return;
}

/**
 * @brief 关闭本文件 arch_mmu_setup() 开启的 MMU（ARMv7）
 *
 * @details 先读回 SCTLR，若 M 位本已为 0 则直接返回；否则仅清除 M 位并
 *          写回，不触碰其他控制位。页表内容（l1/l2、l2_mapva、
 *          test_area_pa）与 DACR/TTBR0 均保留，下次 setup 会重建。ARMv7
 *          不需要像 ARMv6 版那样连带清除 `SCTLR_V6_MASK`。
 *
 * @note 依赖代码/栈地址恒等映射的假设，关 M 后当前执行流地址不变；未
 *       做 TLB/缓存的全局清理，残留表项可能在下次开启后短期被复用。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_mmu_cleanup(void)
{
    uint32_t sctlr = read_sctlr();

    /* If MMU already disabled then return */
    if (!(sctlr & SCTLR_M_MASK)) {
        return;
    }

    /* Disable MMU */
    sctlr &= ~SCTLR_M_MASK;
    write_sctlr(sctlr);

    return;
}
