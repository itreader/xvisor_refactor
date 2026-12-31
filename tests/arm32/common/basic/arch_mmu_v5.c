/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file arch_mmu_v5.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief ARMv5 版 "basic" 客户机 MMU 测试实现
 *
 * @details 测试思路与 v6/v7 版相同——构造 L1 section 表 + L2 coarse
 *          小页表，用真实数据异常核对故障状态来验证转换故障、DACR 域
 *          与 AP 权限矩阵；但全部改用 ARMv5 短描述符的旧编码：状态
 *          寄存器只有低 4 位 FS 短编码（无 ARMv6 的 6 位长编码，也无
 *          WNR 读写方向位，取指故障更无 IFAR 可比对）；L1 section 的
 *          AP 为 bits[11:10] 的 2 位编码（无 AP2），权限矩阵只测 4 种
 *          组合；L2 小页用 AP00..AP03 四个 2 位字段分别控制页内 4 个
 *          1KB 子页，页类型为可执行的 `TTBL_L2TBL_TTE_TYPE_SMALL_X`
 *          （ARMv5 无 XN 位）；各表项模板需带上 `TTBL_L1TBL_TTE_REQ_MASK`
 *          （bit 4，v5 节描述符的实现定义位）。位域定义取自本目录
 *          `arm_defines.h`，`board_arch` 为 v5 时由 Makefile.inc 选入。
 */

#include <arch_board.h>
#include <arch_mmu.h>
#include <arm_defines.h>
#include <arm_inline_asm.h>
#include <basic_string.h>

/* MMU 测试页表与测试区状态（仅本文件可见）。
 * Doxygen 无法解析夹在类型与变量名之间的 __attribute__((aligned(...)))，
 * 故这一段用 Doxygen 的条件注释从文档中隐去，各变量的说明保留在行尾普通注释里。 */
/** @cond MMU_TEST_STATE */
static uint32_t __attribute__((aligned(TTBL_L1TBL_SIZE))) l1[TTBL_L1TBL_SIZE / 4]; /* L1 页表：16KB 对齐、4096 项，每项覆盖 1MB 的 section 或 coarse 页表窗口 */
static uint32_t __attribute__((aligned(TTBL_L2TBL_SIZE))) l2[TTBL_L2TBL_SIZE / 4]; /*  L2 小页表：1KB 对齐、256 项，物理基址即本数组地址，挂在 l2_mapva 的 coarse 表项下 */
static uint32_t                                           l2_mapva;                /**< L2 页表的虚拟映射基址（1MB 对齐），页级故障地址 = 表项下标<<12 + l2_mapva */

static uint32_t test_area_pa;   /**< 测试数据区物理基址（代码段之后第二个额外 1MB 段，与 l2_mapva 同值，恒等映射） */
static uint32_t test_area_size; /**< 测试数据区大小，恒置为 1 个 section（0x100000），当前无读取者 */
/** @endcond */

/**
 * @brief SWI（软件中断）测试路径：识别 `svc 0x1` 并把现场切回 Supervisor 模式
 *
 * @details `_software_interrupt` 入口（arch_entry_v5.S，lr 偏移 4）把
 *          `lr_svc` 归一到 SVC 指令地址，因此 `regs->pc` 就是引发异常的
 *          指令：读取该指令字、屏蔽高 8 位条件域后比较低 24 位 SWI 立即数。
 *          立即数为 `0x1`（`ARM_MMU_TEST_SWITCH_TO_SUPER()` 的编码）时，
 *          改写保存的 CPSR 模式域为 Supervisor、pc 前移 4 跳过该指令，
 *          异常返回后测试代码恢复特权执行——用户模式权限用例即靠它返回；
 *          其余立即数一律忽略。
 * @param[in,out] regs 异常现场快照，本函数修改其 cpsr 模式域与 pc
 *
 * @note 立即数非 0x1 的 SVC 不会被跳过，异常返回后原地反复陷入；且仅识别
 *       ARM 态指令编码。属代码现状，本批仅登记不改。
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

extern void _switch_to_user_mode(uint32_t, uint32_t, uint32_t); /**< 汇编入口：切入用户模式并换用 usr 栈（见 arch_entry_v5.S），实参仅作占位 */

/** @name 特权/用户模式切换测试宏
 *  @{ */
#define ARM_MMU_TEST_SWITCH_TO_USER()  _switch_to_user_mode(0x0, 0x0, 0) /**< 调用汇编例程切入用户模式，三个实参仅为占位 */
#define ARM_MMU_TEST_SWITCH_TO_SUPER() asm("svc 0x1")                   /**< 触发立即数 0x1 的 SVC，借 arm_mmu_syscall() 切回 Supervisor 模式 */
/**@}*/

/** @name 取指异常测试期望与结果（ARMv5 短编码，无故障地址项）
 *  @{ */
static uint32_t test_prefetch_abort_fs;     /**< 期望的取指故障状态编码（IFSR 低 4 位短编码） */
static uint32_t test_prefetch_abort_result; /**< 命中期望时由处理程序置 1 的结果标志 */
/**@}*/

/**
 * @brief 取指异常（Prefetch Abort）测试路径：比对 IFSR 短编码后跳过故障取指
 *
 * @details ARMv5 的取指故障状态只有 FSR 低 4 位的短编码，既没有 ARMv6
 *          起才有的 FS4 长编码位，也没有 IFAR 可供比对故障地址，因此本
 *          处理程序仅取 `ifsr & IFSR_FS_MASK` 与
 *          `test_prefetch_abort_fs` 比较，命中即置
 *          `test_prefetch_abort_result = 1`。之后 `regs->pc += 4` 跳过
 *          故障指令——入口已把 lr_ifabt 减 4，即现场 PC 指向被放弃取指
 *          的那条指令，加 4 等于"跳过而非重试"。
 * @param[in,out] regs 异常现场快照，本函数修改其 pc
 *
 * @note 期望值 test_prefetch_abort_fs 在本文件与其余测试代码中均从未被
 *       赋值（恒 0，正常故障不可能命中），结果标志也无消费者，取指异常
 *       核对实为休眠路径。属代码现状，本批仅登记不改。
 */
void arm_mmu_prefetch_abort(struct pt_regs *regs)
{
    uint32_t ifsr, fs;

    ifsr = read_ifsr();
    fs   = (ifsr & IFSR_FS_MASK);

    if (fs == test_prefetch_abort_fs) {
        test_prefetch_abort_result = 1;
    }

    regs->pc += 4;
}

/** @name 数据异常测试期望与结果（ARMv5 无 WNR 方向位）
 *  @{ */
static uint32_t test_data_abort_fs;     /**< 期望的数据故障状态编码（DFSR 低 4 位短编码） */
static uint32_t test_data_abort_far;    /**< 期望的数据故障地址（DFAR 值） */
static uint32_t test_data_abort_dom;    /**< 期望的故障域编号；当前实现仅用于自比对（见处理程序说明） */
static uint32_t test_data_abort_result; /**< 命中全部期望时由处理程序置 1 的结果标志，测试体据此记 pass/fail */
/**@}*/

/**
 * @brief 数据异常（Data Abort）测试路径：核对 DFSR 短编码故障码与 DFAR
 *
 * @details ARMv5 使用短状态编码：故障类型只取 DFSR 低 4 位（无 ARMv6
 *          的 FS4 拼接位，也无 WNR 读写方向位，故读/写两次触发期望
 *          完全相同）；从 DFAR 读故障地址。域字段 DFSR[7:4] 的读取
 *          位于 `#if 0` 休眠分支，活动路径改令 dom =
 *          test_data_abort_dom 绕过，`fs`、`dfar`、`dom` 三项全部
 *          匹配期望才置 `test_data_abort_result = 1`；末尾
 *          `regs->pc += 4` 跳过故障访存指令——入口把 lr_dfabt 减 8
 *          归一到该指令，加 4 表示放弃体系结构惯例的"返回重试"，让
 *          测试计数继续推进。
 * @param[in,out] regs 异常现场快照，本函数修改其 pc
 *
 * @note `dom` 由期望值直接赋值，`dom == test_data_abort_dom` 恒真，
 *       域故障/权限故障的区分实际只剩 `fs` 编码一项；且短编码下读、
 *       写故障无法从状态位区分访问方向。属代码现状，本批仅登记不改。
 */
void arm_mmu_data_abort(struct pt_regs *regs)
{
    uint32_t dfsr, dfar, fs, dom;

    dfsr = read_dfsr();
    dfar = read_dfar();
    fs   = (dfsr & DFSR_FS_MASK);
#if 0
    dom = (dfsr & DFSR_DOM_MASK) >> DFSR_DOM_SHIFT;
#else
    dom = test_data_abort_dom;
#endif

    if ((fs == test_data_abort_fs) && (dfar == test_data_abort_far) && (dom == test_data_abort_dom)) {
        test_data_abort_result = 1;
    }

    regs->pc += 4;
}

/**
 * @brief 对一对空闲一级表项跑完 section 粒度的 38 个数据异常用例
 *
 * @details 用例按四个阶段顺序展开，全部通过真实的数据异常来验证 ARMv5
 *  *          转换（`arm_mmu_data_abort()` 比对 `DFSR` 短编码与 `DFAR`
 *  *          后置 `test_data_abort_result`）：
 *  *          1. 未映射读写（1.1~1.3）：把 `free_sec0` 对应的 1 MB 段的
 *  *             首地址、段中前一字、段末前一字当作访问目标（表项保持
 *  *             FAULT），期望 `DFSR_FS_TRANS_FAULT_SECTION`，写与读各
 *  *             记一个用例，共 6 个。
 *  *          2. 已映射读写：给 `free_sec0` 与 `free_sec1` 两个表项写入
 *  *             `DOM_CHECKAP` + `TTBL_AP_SRW_URW` + `C` + `REQ` +
 *  *             section 类型且基址取 `test_area_pa` 的表项，于是两段
 *  *             虚拟地址都指向同一物理 1 MB 区域；在 `free_sec0` 的三个
 *  *             位置写 `0xC01BABE`、在 `free_sec1` 的对应位置写
 *  *             `0xD00DFEED`，再回读校验两者共存，验证恒等段与重叠映射
 *  *             的读写正确性；结束后清两个表项并 `invalid_tlb()`。
 *  *          3. 域访问（3.1~3.3）：只改表项的域字段来切换 DACR 语义——
 *  *             `DOM_CHECKAP`（域 0，Client，校验 AP）配 `TTBL_AP_S_U`
 *  *             并期望 `DFSR_FS_PERM_FAULT_SECTION`；`DOM_BYPASSAP`
 *  *             （域 1，Manager，绕过 AP）下即便 AP 只允许特权读写也
 *  *             应访问成功，用两个位置的回读校验；`DOM_NOACCESS`
 *  *             （域 2）配 `TTBL_AP_SRW_URW` 期望
 *  *             `DFSR_FS_DOMAIN_FAULT_SECTION`，写与读各记用例。
 *  *          4. 权限访问（4.1~4.4）：域固定为 `DOM_CHECKAP`，只改 AP
 *  *             字段，分别取 `TTBL_AP_S_U`（仅特权读写）、
 *  *             `TTBL_AP_SRW_U`（特权读写、用户只读）、
 *  *             `TTBL_AP_SRW_UR`（特权只读、用户只读）、
 *  *             `TTBL_AP_SRW_URW`（双方均可读写）四种组合，每种先在
 *  *             特权态访问，再用 `ARM_MMU_TEST_SWITCH_TO_USER()` 切到
 *  *             用户态访问；被拒绝的一侧期望
 *  *             `DFSR_FS_PERM_FAULT_SECTION`（读与写各记一个用例），
 *  *             允许的一侧用值回读记用例；结束时
 *  *             `ARM_MMU_TEST_SWITCH_TO_SUPER()` 回到特权态、清表项并
 *  *             `invalid_tlb()`。
 *  *          合计 `(*total)++` 出现 38 次，即每个空闲段贡献 38 个用例。
 *  * @param[in]     free_sec0 第一个空闲一级表项下标，段虚拟基址为
 *  *                         `free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT`
 *  * @param[in]     free_sec1 第二个空闲一级表项下标，与 `free_sec0`
 *  *                         同时映射到 `test_area_pa` 以验证重叠映射
 *  * @param[in,out] total     用例总数累加（本函数加 38）
 *  * @param[in,out] pass      通过数累加
 *  * @param[in,out] fail      失败数累加
 *  * @note ARMv5 没有 XN 位、也没有 WNR 方向位，`TTBL_L1TBL_TTE_REQ_MASK`
 *  *       是 AP[0]/TEX 相关的保留位组合，因此本文件不测执行权限，
 *  *       读写两次触发的期望状态码也完全相同。属代码现状，本批仅登记不改。
 *  * @note 阶段 2 之后的映射写用例直接落在 `test_area_pa` 上，
 *  *       `tmp = *(test_ptr)` 一类读结果只用于触发异常而不参与判定；
 *  *       `(*total)++` 的期望异常与判定都依赖 `test_data_abort_result`
 *  *       这个文件级标志，异常处理若未运行则会静默记为 fail。
 *  *       属代码现状，本批仅登记不改。
 *  * @note `test_data_abort_dom` 在本函数里被赋成期望的域编号，但
 *  *       `arm_mmu_data_abort()` 的活动路径把 `dom` 直接取自该期望值
 *  *       （见其 `#if 0` 分支），因此域编号并不真正参与判定。
 *  *       属代码现状，本批仅登记不改。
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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_ptr[0]   = 0xD00DFEED;
    test_ptr[1]   = 0xC001BABE;
    test_ptr      = (uint32_t *)((free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT) + TTBL_L1TBL_SECTION_PAGE_SIZE - 8);
    test_ptr[0]   = 0xC001BABE;
    test_ptr[1]   = 0xD00DFEED;
    test_ptr      = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    (*total)++;

    if (test_ptr[1] == 0xC001BABE && test_ptr[0] == 0xD00DFEED) {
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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_DOMAIN_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_NOACCESS;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    tmp |= TTBL_L1TBL_TTE_TYPE_SECTION;
    l1[free_sec0]          = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_sec0 << TTBL_L1TBL_TTE_BASE20_SHIFT);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_SECTION;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();

    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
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
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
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

    return;
}

/**
 * @brief 对一对空闲二级表项跑完小页粒度的 38 个数据异常用例
 *
 * @details 结构与 `arm_mmu_section_test_iter()` 一一对应，差别全在粒度
 *  *          与表项层级：访问的虚拟地址是 l2_mapva + (free_pageN <<
 *  *          TTBL_L2TBL_TTE_BASE12_SHIFT)（外加段内 1/2 与末尾偏移），
 *  *          页大小取 `TTBL_L2TBL_SMALL_PAGE_SIZE`（1 KB 小页），
 *  *          表项写在 `l2[]` 里，类型用 `TTBL_L2TBL_TTE_TYPE_SMALL_X`，
 *  *          权限位需同时给四个子页：`AP00`~`AP03` 各写同一
 *  *          `TTBL_AP_*` 值。期望的故障状态码换成分页版本
 *  *          （`DFSR_FS_TRANS_FAULT_PAGE`、`DFSR_FS_PERM_FAULT_PAGE`、
 *  *          `DFSR_FS_DOMAIN_FAULT_PAGE`）。四个阶段依次是未映射读写、
 *  *          重叠映射读写、域访问（`DOM_CHECKAP`/`DOM_BYPASSAP`/
 *  *          `DOM_NOACCESS`）、权限访问（四种 AP 组合配合特权/用户态
 *  *          切换），每个阶段结束后清 `l2[]` 表项并 `invalid_tlb()`。
 *  *          合计 `(*total)++` 出现 38 次。
 *  * @param[in]     free_page0 第一个空闲二级表项下标（0~255）
 *  * @param[in]     free_page1 第二个空闲二级表项下标，与 `free_page0`
 *  *                          同时映射到 `test_area_pa`
 *  * @param[in,out] total      用例总数累加（本函数加 38）
 *  * @param[in,out] pass       通过数累加
 *  * @param[in,out] fail       失败数累加
 *  * @note 小页的四个 AP 字段若不全部设置，未覆盖的子页会落到 AP[0]
 *  *       = 0 的"无访问"语义上；本函数按四个字段一并写入，
 *  *       但 `TTBL_L2TBL_TTE_TYPE_SMALL_X` 的执行权限（XN 等价位）
 *  *       并未测试。属代码现状，本批仅登记不改。
 *  * @note 与 section 版同样依赖 `test_data_abort_result` 全局标志与
 *  *       `test_data_abort_dom` 的自比对，判定强度弱于表面对应的注释。
 *  *       属代码现状，本批仅登记不改。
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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_dom    = 0x0;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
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
    tmp |= TTBL_L1TBL_TTE_REQ_MASK;
    l1[l2_mapva >> TTBL_L1TBL_TTE_BASE20_SHIFT] = tmp;
    tmp                                         = 0x0;
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_DOMAIN_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_NOACCESS;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_S_U << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
    l2[free_page0]         = tmp | (test_area_pa);
    test_ptr               = (uint32_t *)(free_page0 << TTBL_L2TBL_TTE_BASE12_SHIFT);
    test_ptr               = (uint32_t *)((uint32_t)test_ptr + l2_mapva);
    test_data_abort_fs     = DFSR_FS_PERM_FAULT_PAGE;
    test_data_abort_far    = (uint32_t)test_ptr;
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    test_data_abort_result = 0;
    tmp                    = *(test_ptr);
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

    ARM_MMU_TEST_SWITCH_TO_USER();
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_SRW_U << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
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
    test_data_abort_dom    = TTBL_L1TBL_TTE_DOM_CHECKAP;
    test_data_abort_result = 0;
    *(test_ptr)            = 0xC001BABE;
    (*total)++;

    if (test_data_abort_result) {
        (*pass)++;
    } else {
        (*fail)++;
    }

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
    tmp |= (TTBL_AP_SRW_UR << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_SRW_UR << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_SRW_UR << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_SRW_UR << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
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
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP00_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP01_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP02_SHIFT);
    tmp |= (TTBL_AP_SRW_URW << TTBL_L2TBL_TTE_AP03_SHIFT);
    tmp |= TTBL_L2TBL_TTE_C_MASK;
    tmp |= TTBL_L2TBL_TTE_TYPE_SMALL_X;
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

    return;
}


/**
 * @brief section 用例要覆盖的空闲一级表项个数
 *
 * @details `arch_mmu_section_test()` 在一级表里最多找这么多个 FAULT
 *          表项，每个交给 `arm_mmu_section_test_iter()` 产生 38 个用例。
 */
#define TEST_SECTION_COUNT 10

/**
 * @brief 在一级表里挑选空闲 section 槽位并批量执行块映射用例
 *
 * @details MMU 未开（`SCTLR.M` = 0）时先调 `arch_mmu_setup()` 建立翻译，
 *  *          并记住 `setup_required`；随后把三个出参清零，从头扫描
 *  *          `l1[]`（`TTBL_L1TBL_SIZE / 4` 项）收集类型字段为
 *  *          `TTBL_L1TBL_TTE_TYPE_FAULT` 的表项下标，攒够
 *  *          `TEST_SECTION_COUNT`（10）个就停止；最后成对
 *  *          （`free_sec[ite]` 与 `free_sec[(ite+1) % 10]`）调用
 *  *          `arm_mmu_section_test_iter()`，每个槽位 38 个用例。
 *  *          若本次是自己开的 MMU，结束时调 `arch_mmu_cleanup()` 关回。
 *  * @param[out] total 用例总数（找满 10 个空闲槽时为 380）
 *  * @param[out] pass  通过的用例数
 *  * @param[out] fail  失败的用例数
 *  * @note 三个出参未判空即解引用；现有调用者传的是栈上变量地址。
 *  *       属代码现状，本批仅登记不改。
 *  * @note 扫描不足 `TEST_SECTION_COUNT` 个空闲表项时，
 *  *       `free_sec[]` 的剩余元素是未初始化值，仍会被取下标使用；
 *  *       另外 `ite + 1 % TEST_SECTION_COUNT` 的配对方式会重复使用
 *  *       同一个槽位两次（作为 0 号与 1 号各一次）。属代码现状，
 *  *       本批仅登记不改。
 *  * @note 用例执行期间对 `l1[]` 的改写是原地进行的，异常处理与
 *  *       `invalid_tlb()` 之后才继续，若中途挂死则一级表处于半改状态；
 *  *       结束也没有把 `test_area_pa` 段回收。属代码现状，本批仅登记不改。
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


/**
 * @brief 页用例要覆盖的空闲二级表项个数
 *
 * @details `arch_mmu_page_test()` 在 `l2[]` 里最多找这么多个 FAULT
 *          表项，每个交给 `arm_mmu_page_test_iter()` 产生 38 个用例。
 */
#define TEST_PAGE_COUNT 10

/**
 * @brief 在二级表里挑选空闲页槽位并批量执行小页映射用例
 *
 * @details 与 `arch_mmu_section_test()` 同一套流程，只是扫描对象换成
 *  *          `l2[]`（`TTBL_L2TBL_SIZE / 4` 项）、判据换成
 *  *          `TTBL_L2TBL_TTE_TYPE_FAULT`，收集 `TEST_PAGE_COUNT`（10）
 *  *          个下标后成对调用 `arm_mmu_page_test_iter()`；MMU 未开时
 *  *          同样先 `arch_mmu_setup()`、结束时按需 `arch_mmu_cleanup()`。
 *  * @param[out] total 用例总数（找满 10 个空闲槽时为 380）
 *  * @param[out] pass  通过的用例数
 *  * @param[out] fail  失败的用例数
 *  * @note 二级表必须已经被一级表映射（`l2_mapva` 由
 *  *       `arch_mmu_setup()` 建立），否则 `l2[]` 的扫描本身就依赖
 *  *       恒等映射成立。属代码现状，本批仅登记不改。
 *  * @note 出参未判空、空闲槽不足时使用未初始化下标、配对复用同一槽位
 *  *       等问题与 `arch_mmu_section_test()` 相同。属代码现状，
 *  *       本批仅登记不改。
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
 *  * @return M 位置位返回 `TRUE`，否则返回 `FALSE`
 *  * @note `bool` 在本项目是 `unsigned int` 的别名，`TRUE`/`FALSE` 取自
 *  *       `arch_types.h`。属代码现状，本批仅登记不改。
 */
bool arch_mmu_is_enabled(void)
{
    uint32_t sctlr = read_sctlr();

    if (sctlr & SCTLR_M_MASK) {
        return TRUE;
    }

    return FALSE;
}


/**
 * @brief 链接脚本给出的代码段边界符号
 *
 * @details 以 `uint8_t` 外部变量声明、只取其地址，由
 *          `arch_mmu_setup()` 用来计算需要恒等映射的 1 MB section 范围。
 */
extern uint8_t _code_start; /**< 链接脚本 firmware.ld 给出的代码段起始地址符号 */
extern uint8_t _code_end;   /**< 链接脚本 firmware.ld 给出的代码段结束地址符号 */

/**
 * @brief 构造 basic 客户机在 ARMv5 上的最小可用翻译环境并开启 MMU
 *
 * @details `SCTLR.M` 已置位时直接返回。否则依次：清空 `l2[]` 与 `l1[]`；
 *  *          以"域号 = `TTBL_L1TBL_TTE_DOM_CHECKAP`（域 0）、
 *  *          AP = `TTBL_AP_SRW_URW`、C = 1、`REQ` 位置位、section 类型"
 *  *          为代码段模板，把覆盖 `_code_start`~`_code_end` 的所有 1 MB
 *  *          段映射为恒等段，代码段不在 0 地址时补映射 0x0 的异常向量
 *  *          段；再在代码段之后额外映射一个 1 MB 段，并把
 *  *          `sec_end += 1 MB` 后的段号同时用作二级页表的虚拟基址
 *  *          `l2_mapva`、一级 coarse 表项的落点与数据测试区物理基址
 *  *          `test_area_pa`（即恒等映射）；外设映射把模板的 C 位清除，
 *  *          按 `arch_board_iosection_count()/addr()` 枚举的每个 IO 段
 *  *          建立不可缓存的 section；`l2_mapva` 所在段用
 *  *          `TTBL_L1TBL_TTE_TYPE_L2TBL` coarse 表项指向物理地址 `&l2`。
 *  *          最后写 DACR：域 0 = Client（校验 AP）、域 1 = Manager
 *  *          （绕过 AP）、域 2 = NoAccess（一律拒绝）——表项宏
 *  *          `DOM_CHECKAP`/`DOM_BYPASSAP`/`DOM_NOACCESS` 同时充当域编号，
 *  *          使测试只需改写表项域字段即可切换 DACR 语义；写
 *  *          TTBR0 = `&l1` 后在原有 SCTLR 值上仅叠加 M 位并写回。
 *  * @note 只使用 TTBR0 单表翻译，不碰 TTBCR 与辅助控制寄存器，沿用
 *  *       复位/hypervisor 已配置值；开启 MMU 前也没有无效化 TLB 或
 *  *       清理 D-Cache/I-Cache（ARMv5 需要 `mcr p15, 0, r0, c7, c*, *`
 *  *       系列操作），因此若复位后缓存里有陈旧内容，首次翻译可能命中
 *  *       旧表项。属代码现状，本批仅登记不改。
 *  * @note IO 段模板仍保留 `REQ` 位与 `AP_SRW_URW`，与代码段唯一区别是
 *  *       C 位；ARMv5 没有 XN 位，因此外设区仍可被执行。
 *  *       属代码现状，本批仅登记不改。
 */
void arch_mmu_setup(void)
{
    uint32_t s, sec, sec_tmpl, sec_start, sec_end;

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
    sec_tmpl = TTBL_L1TBL_TTE_REQ_MASK;
    sec_tmpl |= (TTBL_L1TBL_TTE_DOM_CHECKAP << TTBL_L1TBL_TTE_DOM_SHIFT);
    sec_tmpl |= (TTBL_AP_SRW_URW << TTBL_L1TBL_TTE_AP_SHIFT);
    sec_tmpl |= TTBL_L1TBL_TTE_C_MASK;
    sec_tmpl |= TTBL_L1TBL_TTE_TYPE_SECTION;

    /* compute section start and end */
    sec_start = ((uint32_t)&_code_start) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);
    sec_end   = ((uint32_t)&_code_end) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);

    /* Creation section entries for exception vectors */
    if (sec_start > 0x0) {
        l1[0] = sec_tmpl | 0x0;
    }

    /* Create section entries for code */
    for (sec = sec_start; sec <= sec_end; sec += TTBL_L1TBL_SECTION_PAGE_SIZE) {
        l1[sec / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec;
    }

    sec_end += TTBL_L1TBL_SECTION_PAGE_SIZE;

    /* Map an additional section after code */
    l1[sec_end / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec_end;
    sec_end += TTBL_L1TBL_SECTION_PAGE_SIZE;

    /* Section entry template for I/O */
    sec_tmpl &= ~TTBL_L1TBL_TTE_C_MASK;

    /* Create section entries for IO */
    for (s = 0; s < arch_board_iosection_count(); s++) {
        sec                                    = arch_board_iosection_addr(s) & ~(TTBL_L1TBL_SECTION_PAGE_SIZE - 1);
        l1[sec / TTBL_L1TBL_SECTION_PAGE_SIZE] = sec_tmpl | sec;
    }

    /* Map an l2 table after (code + additional section) */
    sec_tmpl = TTBL_L1TBL_TTE_REQ_MASK;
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
 * @brief 关闭 MMU 地址转换（只清 SCTLR 的 M 位）
 *
 * @details 先读回 SCTLR，M 位本已为 0 就直接返回；否则仅清除 M 位并
 *  *          写回，不触碰 C（D-Cache）与 I（I-Cache）使能位。
 *  *          页表内容（`l1[]`、`l2[]`、`l2_mapva`、`test_area_pa`）与
 *  *          DACR/TTBR0 均保留，下次 `arch_mmu_setup()` 会重建。
 *  * @note 依赖代码与栈地址恒等映射的假设，关 M 之后当前执行流的地址
 *  *       不变；关闭前后没有做 TLB/缓存的全局清理，残留表项可能在下次
 *  *       开启后被短期复用。属代码现状，本批仅登记不改。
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
