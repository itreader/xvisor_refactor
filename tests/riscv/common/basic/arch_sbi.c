/**
 * Copyright (c) 2022 Ventana Micro Systems Inc.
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
 * @file arch_sbi.c
 * @author Anup Patel (apatel@ventanamicro.com)
 * @brief basic 测试固件的 SBI（Supervisor Binary Interface）调用封装
 *
 * @details 以 Linux 4.x 的 `arch/riscv` SBI 封装为蓝本：`sbi_ecall()` 用
 *          内联汇编按约定把扩展 ID 装入 `a7`、扩展内功能号装入 `a6`、
 *          前六个参数装入 `a0-a5` 后执行 `ecall`；陷入 hypervisor（或
 *          OpenSBI 之类的固件）后，返回时 `a0` 为错误码、`a1` 为返回值，
 *          封装成 `struct sbiret`。向上提供 v0.1 遗留扩展（定时器、
 *          控制台、IPI、远程 fence、关机）、v0.2 BASE 扩展探测、SRST
 *          复位以及 Xvisor 私有厂商扩展的 ISA 字符串拼接。语义与
 *          hypervisor 侧 `arch/riscv/cpu/generic/cpu_vcpu_sbi_*.c`
 *          （legacy / base / xvisor）交叉对应。
 */

#include <arch_sbi.h>
#include <basic_stdio.h>
#include <basic_string.h>

/** @brief SBI 返回值结构，对应 `ecall` 返回后的 `a0`/`a1` 寄存器 */
struct sbiret {
    long error; /**< 错误码：0 表示成功，负值为 SBI 规范定义的错误码（`SBI_ERR_*`） */
    long value; /**< 返回值：扩展返回的数据（探测结果、字符、版本号等） */
};

/**
 * @brief 发起一次 SBI ECALL 请求（所有封装函数的统一出口）
 *
 * @details 按 SBI 调用约定用 `register ... asm("aN")` 变量绑定寄存器：
 *          `a0-a5` 承载 `arg0-arg5`，`a6` 承载扩展内功能号 `fid`，
 *          `a7` 承载扩展 ID `ext`；随后执行 `asm volatile("ecall")`，
 *          其中 `a0`/`a1` 声明为读写（`"+r"`）以接收返回的错误码与
 *          返回值，其余寄存器只读，`"memory"` clobber 阻止编译器把
 *          内存访问跨 `ecall` 重排。v0.1 遗留调用没有独立的 `fid`
 *          概念，扩展侧（见 `cpu_vcpu_sbi_legacy.c`）直接把 `a7` 里的
 *          `0x0-0x8` 功能 ID 当作扩展 ID 分发，此时 `fid` 传 0。
 * @param[in] ext   扩展 ID，装入 `a7`（v0.1 遗留功能 ID 或 v0.2 扩展 ID）
 * @param[in] fid   扩展内功能号，装入 `a6`
 * @param[in] arg0  第 1 个参数，装入 `a0`
 * @param[in] arg1  第 2 个参数，装入 `a1`
 * @param[in] arg2  第 3 个参数，装入 `a2`
 * @param[in] arg3  第 4 个参数，装入 `a3`
 * @param[in] arg4  第 5 个参数，装入 `a4`
 * @param[in] arg5  第 6 个参数，装入 `a5`
 * @return `struct sbiret`：`error` 取自返回的 `a0`，`value` 取自 `a1`
 */
static struct sbiret sbi_ecall(int ext, int fid, uint64_t arg0, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4, uint64_t arg5)
{
    struct sbiret ret;

    register uint64_t a0 asm("a0") = (arg0);
    register uint64_t a1 asm("a1") = (arg1);
    register uint64_t a2 asm("a2") = (arg2);
    register uint64_t a3 asm("a3") = (arg3);
    register uint64_t a4 asm("a4") = (arg4);
    register uint64_t a5 asm("a5") = (arg5);
    register uint64_t a6 asm("a6") = (fid);
    register uint64_t a7 asm("a7") = (ext);
    asm volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a6), "r"(a7) : "memory");
    ret.error = a0;
    ret.value = a1;

    return ret;
}

/**
 * @brief 通过 BASE 扩展的 PROBE_EXT 功能探测某个扩展 ID 是否可用
 *
 * @details 发起 `SBI_EXT_BASE` / `SBI_EXT_BASE_PROBE_EXT` 调用，把待探测
 *          的扩展 ID 放在 `a0`。hypervisor 侧
 *          （`cpu_vcpu_sbi_base.c`）按 `cpu_vcpu_sbi_find_extension()`
 *          命中与否返回 1/0（较新的 SBI 规范会返回扩展的实现版本）。
 *          注意 v0.1 下该调用不被支持（`error` 为负），因此探测失败
 *          与本函数返回 -1 等价。
 * @param[in] extid 待探测的扩展 ID（如 `SBI_EXT_SRST`、`SBI_EXT_XVISOR`）
 * @return 扩展存在时返回非零值（探测到的版本或 1）；不存在、探测出错
 *         或当前为 v0.1 时返回 -1
 */
static int sbi_probe_extension(long extid)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_BASE, SBI_EXT_BASE_PROBE_EXT, extid, 0, 0, 0, 0, 0);

    if (!ret.error && ret.value) {
        return ret.value;
    }

    return -1;
}

/** @brief 缓存的 SBI 规范版本编码；保持默认值 `SBI_SPEC_VERSION_DEFAULT`（`0x1`）即视为 v0.1，由 `sbi_init()` 探测后刷新 */
static uint64_t sbi_spec_version = SBI_SPEC_VERSION_DEFAULT;

/**
 * @brief 判断当前 SBI 是否仍按 v0.1 规范工作
 *
 * @details 缓存的版本编码未被 `sbi_init()` 刷新（仍等于默认值 `0x1`）
 *          即认为处于 v0.1。v0.1 没有 BASE 探测/多扩展机制，调用方据此
 *          在遗留功能 ID（`SBI_EXT_0_1_*`）与 v0.2 扩展之间做取舍。
 * @return v0.1 返回 1，已探测到 v0.2 及以后的规范版本时返回 0
 */
int sbi_spec_is_0_1(void)
{
    return (sbi_spec_version == SBI_SPEC_VERSION_DEFAULT) ? 1 : 0;
}

/**
 * @brief 取缓存 SBI 规范版本编码中的主版本号
 *
 * @details 版本编码为 `(major << 24) | minor`，主版本号占高 7 位
 *          （`SBI_SPEC_VERSION_MAJOR_MASK` = 0x7f）。v0.1 下缓存值为
 *          默认编码 `0x1`，此函数返回 0。
 * @return 主版本号（如 v0.2 返回 0，v1.0 返回 1）
 */
uint64_t sbi_major_version(void)
{
    return (sbi_spec_version >> SBI_SPEC_VERSION_MAJOR_SHIFT) & SBI_SPEC_VERSION_MAJOR_MASK;
}

/**
 * @brief 取缓存 SBI 规范版本编码中的次版本号
 *
 * @details 次版本号占低 24 位（`SBI_SPEC_VERSION_MINOR_MASK`）。
 *          v0.1 下缓存值为默认编码 `0x1`，此函数返回 1。
 * @return 次版本号
 */
uint64_t sbi_minor_version(void)
{
    return sbi_spec_version & SBI_SPEC_VERSION_MINOR_MASK;
}

/**
 * @brief 通过 SBI 控制台输出一个字符（阻塞）
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_CONSOLE_PUTCHAR`（0x1），
 *          字符放在 `a0`。hypervisor 侧把它写入客户机的虚拟串口
 *          （`cpu_vcpu_sbi_legacy.c` 中经 `vmm_vserial_receive()`）。
 *          v0.2 起该方式被 DBCN 扩展取代，但本封装仍走遗留路径。
 * @param[in] ch 待输出的字符（按 `uint8_t` 截断发送）
 */
void sbi_console_putchar(int ch)
{
    sbi_ecall(SBI_EXT_0_1_CONSOLE_PUTCHAR, 0, ch, 0, 0, 0, 0, 0);
}

/**
 * @brief 通过 SBI 控制台读取一个字符
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_CONSOLE_GETCHAR`（0x2）。
 *          按 v0.1 规范，接收字符（或 -1 表示无字符）经 `a0` 返回，
 *          因此这里返回 `ret.error` 与 Linux 4.x 的处理一致。
 * @return 读到的字符；无字符按规范返回 -1。Xvisor hypervisor 侧的
 *         legacy 处理目前对该功能固定返回 `SBI_ERR_NOT_SUPPORTED`
 *         （-2），调用方拿到的将是 -2（`cpu_vcpu_sbi_legacy.c`，
 *         属 hypervisor 代码现状）
 */
int sbi_console_getchar(void)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_0_1_CONSOLE_GETCHAR, 0, 0, 0, 0, 0, 0, 0);

    return ret.error;
}

/**
 * @brief 设置（编程）监督者定时器到指定的绝对到期值
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_SET_TIMER`（0x0）。
 *          RV32 下 64 位到期值拆成 `a0`（低 32 位）与 `a1`（高 32 位）
 *          两个参数传递；RV64 下整个值放在 `a0`，`a1` 置 0。
 *          hypervisor 侧据此调用 `cpu_vcpu_timer_start()`，到期后向
 *          虚拟 CPU 注入 `IRQ_VS_TIMER`（STI）。`stime_value` 是绝对
 *          时间（`mtime` 计数值），不是相对间隔。
 * @param[in] stime_value 定时器到期的绝对时间值
 */
void sbi_set_timer(uint64_t stime_value)
{
#if __riscv_xlen == 32
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, stime_value, stime_value >> 32, 0, 0, 0, 0);
#else
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, stime_value, 0, 0, 0, 0, 0);
#endif
}

/**
 * @brief 清除/取消当前监督者定时器
 *
 * @details 通过把到期时间设为全 1 的 64 位最大值（`u64` 全 `1`）
 *          让定时器实际上永不触发，是 v0.1 语境下"取消定时器"的惯用
 *          做法；RV32 下高 32 位同样填 `0xFFFFFFFF`。
 */
void sbi_clear_timer(void)
{
#if __riscv_xlen == 32
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, -1UL, -1UL, 0, 0, 0, 0);
#else
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, -1UL, 0, 0, 0, 0, 0);
#endif
}

/**
 * @brief 清除自身挂起的监督者软件中断
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_CLEAR_IPI`（0x3），无参数。
 *          hypervisor 侧调用 `vmm_vcpu_irq_clear(vcpu, IRQ_VS_SOFT)`，
 *          即清掉 `sip.SSIP` 中挂起的虚拟软件中断。v0.1 时代
 *          SSIP 写权限被陷入固件，故需要本调用；SBI v0.2 后监督者
 *          可直接写 `sip`，该调用已不被新规范推荐。
 */
void sbi_clear_ipi(void)
{
    sbi_ecall(SBI_EXT_0_1_CLEAR_IPI, 0, 0, 0, 0, 0, 0, 0);
}

/**
 * @brief 向 hart 掩码指定的目标 hart 发送核间中断（IPI）
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_SEND_IPI`（0x4）。按 v0.1
 *          规范 `a0` 传递的是存放 hart 掩码的**客户机物理地址**
 *          （要求 4 字节对齐），而非掩码值本身；Xvisor hypervisor 侧
 *          （`cpu_vcpu_sbi_legacy.c`）用 `__cpu_vcpu_unpriv_read_ulong()`
 *          从该客户机地址读出 64 位掩码，再对掩码中每个处于
 *          INTERRUPTIBLE 状态的虚拟 CPU 注入 `IRQ_VS_SOFT`。
 * @note `a0` 为 0 时 hypervisor 实现选择向客户机全部虚拟 CPU 广播，
 *       这是 Xvisor 的扩展约定而非 v0.1 规范内容；掩码按 64 位读取
 *       也与 v0.1 的 32 位掩码规定不一致。属代码现状，本批仅登记不改。
 * @param[in] hart_mask 指向 hart 掩码（位图，bit N 对应 hart N）的指针，
 *                      直接作为 `a0` 的客户机地址传递
 */
void sbi_send_ipi(const uint64_t *hart_mask)
{
    sbi_ecall(SBI_EXT_0_1_SEND_IPI, 0, (uint64_t)hart_mask, 0, 0, 0, 0, 0);
}

/**
 * @brief 请求目标 hart 远程执行 `fence.i`（指令流栅栏）
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_REMOTE_FENCE_I`（0x5）。
 *          `a0` 同样按客户机物理地址传 hart 掩码（与 `sbi_send_ipi`
 *          的约定一致，0 表示广播）；hypervisor 侧把目标虚拟 CPU 当前
 *          所在的宿主 CPU 收集成掩码后，调用宿主的
 *          `sbi_remote_fence_i()` 完成跨 hart 的指令缓存同步。
 * @param[in] hart_mask 指向 hart 掩码的指针
 */
void sbi_remote_fence_i(const uint64_t *hart_mask)
{
    sbi_ecall(SBI_EXT_0_1_REMOTE_FENCE_I, 0, (uint64_t)hart_mask, 0, 0, 0, 0, 0);
}

/**
 * @brief 请求目标 hart 远程执行指定地址范围的 `sfence.vma`
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_REMOTE_SFENCE_VMA`（0x6）：
 *          `a0` = hart 掩码地址（0 广播），`a1` = 起始地址，`a2` = 长度。
 *          hypervisor 侧将其映射为宿主对 `HFENCE.VVMA` 的远程调用
 *          （`sbi_remote_hfence_vvma()`），使目标 hart 上客户机的
 *          两级 TLB 中该范围的项失效。
 * @param[in] hart_mask 指向 hart 掩码的指针
 * @param[in] start     失效范围的起始（客户机虚拟）地址
 * @param[in] size      失效范围的长度
 */
void sbi_remote_sfence_vma(const uint64_t *hart_mask, uint64_t start, uint64_t size)
{
    sbi_ecall(SBI_EXT_0_1_REMOTE_SFENCE_VMA, 0, (uint64_t)hart_mask, start, size, 0, 0, 0);
}

/**
 * @brief 请求目标 hart 按 ASID 远程失效指定地址范围的 TLB 项
 *
 * @details 使用 v0.1 遗留功能 `SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID`（0x7）：
 *          `a0` = hart 掩码地址（0 广播），`a1` = 起始地址，`a2` = 长度，
 *          `a3` = ASID。hypervisor 侧对应
 *          `sbi_remote_hfence_vvma_asid()`，只失效匹配该 ASID 的
 *          `HFENCE.VVMA` 项。
 * @param[in] hart_mask 指向 hart 掩码的指针
 * @param[in] start     失效范围的起始（客户机虚拟）地址
 * @param[in] size      失效范围的长度
 * @param[in] asid      要匹配的 ASID
 */
void sbi_remote_sfence_vma_asid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t asid)
{
    sbi_ecall(SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID, 0, (uint64_t)hart_mask, start, size, asid, 0, 0);
}

/**
 * @brief 调用 SRST 扩展执行系统复位/关机（内部公共例程）
 *
 * @details SBI v0.2 的 SRST 扩展（`SBI_EXT_SRST` = `0x53525354`，即
 *          ASCII "SRST"）功能 0（`SBI_EXT_SRST_RESET`）：`a0` = 复位
 *          类型，`a1` = 复位原因。调用后固件/ hypervisor 不会再返回
 *          到调用点（正常路径下 hart 被关停或重启）。
 * @note Xvisor hypervisor 侧当前没有注册 SRST 扩展处理器，探测结果
 *       为 0，因此本函数在 Xvisor 上实际不会被调用（见
 *       `sbi_shutdown()`/`sbi_reset()` 的回退分支）。属代码现状，
 *       本批仅登记不改。
 * @param[in] type   复位类型（`SBI_SRST_RESET_TYPE_*`：0 关机、
 *                   1 冷重启、2 热重启）
 * @param[in] reason 复位原因（`SBI_SRST_RESET_REASON_*`：0 无原因、
 *                   1 系统故障）
 */
static void __sbi_srst_reset(uint64_t type, uint64_t reason)
{
    sbi_ecall(SBI_EXT_SRST, SBI_EXT_SRST_RESET, type, reason, 0, 0, 0, 0);
}

/**
 * @brief 请求系统关机
 *
 * @details 优先走 v0.2 SRST 扩展：非 v0.1 且 `SBI_EXT_SRST` 探测成功时
 *          用 `__sbi_srst_reset()` 发起关机（类型 `SHUTDOWN`、原因
 *          `NONE`）；否则回退到 v0.1 遗留功能
 *          `SBI_EXT_0_1_SHUTDOWN`（0x8），hypervisor 侧据此发起客户机
 *          关机请求（`vmm_manager_guest_shutdown_request()`）。
 * @note 关机成功后预期不再返回调用点；若固件拒绝或失败则可能返回，
 *       调用方不应继续依赖执行流。
 */
void sbi_shutdown(void)
{
    /* Must have SBI SRST extension */
    if (!sbi_spec_is_0_1() && (sbi_probe_extension(SBI_EXT_SRST) > 0)) {
        __sbi_srst_reset(SBI_SRST_RESET_TYPE_SHUTDOWN, SBI_SRST_RESET_REASON_NONE);
    } else {
        sbi_ecall(SBI_EXT_0_1_SHUTDOWN, 0, 0, 0, 0, 0, 0, 0);
    }
}

/**
 * @brief 请求系统冷重启
 *
 * @details 与 `sbi_shutdown()` 同样的分支策略：SRST 扩展可用时发起
 *          冷重启（类型 `COLD_REBOOT`、原因 `NONE`）。
 * @note 回退分支执行的是 `SBI_EXT_0_1_SHUTDOWN`——关机而非重启，
 *       即在没有 SRST 扩展的环境（含 Xvisor，见
 *       `__sbi_srst_reset()` 的说明）下"重启"请求实际表现为关机。
 *       该行为与 Linux 4.x 早期封装一致。属代码现状，本批仅登记不改。
 */
void sbi_reset(void)
{
    /* Must have SBI SRST extension */
    if (!sbi_spec_is_0_1() && (sbi_probe_extension(SBI_EXT_SRST) > 0)) {
        __sbi_srst_reset(SBI_SRST_RESET_TYPE_COLD_REBOOT, SBI_SRST_RESET_REASON_NONE);
    } else {
        sbi_ecall(SBI_EXT_0_1_SHUTDOWN, 0, 0, 0, 0, 0, 0, 0);
    }
}

/** @name Xvisor 私有 SBI 扩展与 ISA 扩展逻辑 ID
 *  @{
 */
#define SBI_EXT_XVISOR         (SBI_EXT_FIRMWARE_START + 0x2) /**< Xvisor 私有扩展 ID：固件扩展区间起始 + 实现 ID 2（与 hypervisor 侧 `CPU_VCPU_SBI_IMPID` 一致） */
#define SBI_EXT_XVISOR_ISA_EXT 0x0                            /**< Xvisor 扩展内功能号：探测单个 ISA 扩展是否可用 */

#define RISCV_ISA_EXT_MAX      64 /**< ISA 扩展逻辑 ID 的上限（支持更多扩展时需增大），也是 hypervisor 侧参数合法性的判据 */

#define RISCV_ISA_EXT_BASE     26 /**< 多字母 ISA 扩展逻辑 ID 的起始编号（0-25 保留给单字母扩展） */
/**@}*/

/**
 * @brief 多字母 RISC-V ISA 扩展的逻辑 ID 枚举
 *
 * @details 逻辑 ID 从 `RISCV_ISA_EXT_BASE`（26）开始顺序分配，不得超过
 *          `RISCV_ISA_EXT_MAX`（64）；0-25 区间保留给单字母扩展。
 *          与 hypervisor 侧 `cpu_hwcap.h` 的同名枚举逐项一致，
 *          用作 `SBI_EXT_XVISOR_ISA_EXT` 调用的参数编号。
 */
enum riscv_isa_ext_id {
    RISCV_ISA_EXT_SSAIA = RISCV_ISA_EXT_BASE, /**< Ssaia：监督者级高级中断架构 */
    RISCV_ISA_EXT_SMAIA,                      /**< SMAIA：机器级高级中断架构 */
    RISCV_ISA_EXT_SSTC,                       /**< SSTC：监督者级定时器比较（stimecmp） */
    RISCV_ISA_EXT_ID_MAX = RISCV_ISA_EXT_MAX, /**< 逻辑 ID 上限，非真实扩展 */
};

/**
 * @brief 通过 Xvisor 私有 SBI 扩展探测并拼接客户机 ISA 字符串
 *
 * @details 先在缓冲区写入前缀 `rv64`/`rv32`（按 `__riscv_xlen` 选择）；
 *          若处于 v0.1 或 XVISOR 私有扩展探测失败，回退为直接追加
 *          `g`、`c` 两个字母（即 `rv64gc` 形式）返回。否则按
 *          `valid_isa_order` 给出的字母顺序逐一向
 *          `SBI_EXT_XVISOR_ISA_EXT` 传"字母 - 'a'"的逻辑 ID 探测，
 *          hypervisor 侧（`cpu_vcpu_sbi_xvisor.c`）在逻辑 ID 小于
 *          `RISCV_ISA_EXT_MAX` 时返回该虚拟 CPU 对应扩展的可用性；
 *          支持的字母追加进字符串。最后探测多字母扩展 SSTC
 *          （逻辑 ID 28），支持则追加 `_sstc` 后缀。
 * @note 已知越界风险：回退分支的 `max_len > 3` 不足以保证还有 2 字节
 *       写 `gc`（`max_len` 为 4 或 5 时 `out_isa[4]`/`out_isa[5]` 越界）；
 *       字母循环与 `_sstc` 拼接也未对 `max_len - pos` 做完整检查，且
 *       不保证以 NUL 结尾（依赖入口处的 `basic_memset` 清零）。
 *       属代码现状，本批仅登记不改。
 * @param[out] out_isa 输出缓冲区，由本函数写入 ISA 字符串
 * @param[in]  max_len 缓冲区容量（字节数）
 * @return 实际写入的字节长度（含 `rv64`/`rv32` 前缀）；`out_isa` 为空
 *         或容量不足 5 字节时返回当前已写长度（0）
 */
uint64_t sbi_xvisor_isa_string(char *out_isa, uint64_t max_len)
{
    struct sbiret ret;
    uint64_t      pos = 0;
    size_t        i, valid_isa_len;
    const char   *valid_isa_order = "iemafdqclbjtpvnhkorwyg";

    if (!out_isa || (max_len - pos) < 5) {
        return pos;
    }

    basic_memset(out_isa, 0, max_len);

#if __riscv_xlen == 64
    basic_strcpy(&out_isa[pos], "rv64");
#elif __riscv_xlen == 32
    basic_strcpy(&out_isa[pos], "rv32");
#else
#error "Unexpected __riscv_xlen"
#endif
    pos += 4;

    if (sbi_spec_is_0_1() || (sbi_probe_extension(SBI_EXT_XVISOR) <= 0)) {
        if (max_len > 3) {
            out_isa[pos++] = 'g';
            out_isa[pos++] = 'c';
            pos += 2;
            return pos;
        }
    }

    valid_isa_len = basic_strlen(valid_isa_order);

    for (i = 0; i < valid_isa_len && pos < max_len; i++) {
        ret = sbi_ecall(SBI_EXT_XVISOR, SBI_EXT_XVISOR_ISA_EXT, valid_isa_order[i] - 'a', 0, 0, 0, 0, 0);

        if (ret.error || !ret.value) {
            continue;
        }

        out_isa[pos++] = valid_isa_order[i];
    }

#define SET_ISA_EXT_MAP(__name, __bit)                                                                                                               \
    do {                                                                                                                                             \
        ret = sbi_ecall(SBI_EXT_XVISOR, SBI_EXT_XVISOR_ISA_EXT, __bit, 0, 0, 0, 0, 0);                                                               \
        if (!ret.error && ret.value) {                                                                                                               \
            basic_strcat(&out_isa[pos], "_" __name);                                                                                                 \
            pos += basic_strlen("_" __name);                                                                                                         \
        }                                                                                                                                            \
    } while (0)

    SET_ISA_EXT_MAP("sstc", RISCV_ISA_EXT_SSTC);
#undef SET_ISA_EXT_MAP

    return pos;
}

/**
 * @brief 调用 BASE 扩展的某个查询功能并拆出返回值
 *
 * @details 发起 `SBI_EXT_BASE` / `fid` 的 ECALL（无参数）；成功时返回
 *          `a1` 中的值，失败时把负的 SBI 错误码原样作为 `long` 返回，
 *          由调用方（如 `sbi_init()`）用符号判断成败。
 * @param[in] fid BASE 扩展内功能号（`SBI_EXT_BASE_GET_*`）
 * @return 成功返回扩展给出的 `value`（规范版本、实现 ID/版本等）；
 *         出错返回负的错误码（v0.1 下 BASE 扩展整体不可用，恒为负）
 */
static long sbi_ext_base_func(long fid)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_BASE, fid, 0, 0, 0, 0, 0, 0);

    if (!ret.error) {
        return ret.value;
    } else {
        return ret.error;
    }
}

/** @name BASE 扩展查询宏（把 `sbi_ext_base_func()` 包装成无参调用）
 *  @{
 */
#define sbi_get_spec_version()     sbi_ext_base_func(SBI_EXT_BASE_GET_SPEC_VERSION)  /**< 取 SBI 规范版本编码 `(major << 24) | minor` */

#define sbi_get_firmware_id()      sbi_ext_base_func(SBI_EXT_BASE_GET_IMP_ID)        /**< 取 SBI 实现（固件）ID，Xvisor 上报 `CPU_VCPU_SBI_IMPID` = 2 */

#define sbi_get_firmware_version() sbi_ext_base_func(SBI_EXT_BASE_GET_IMP_VERSION)   /**< 取 SBI 实现版本编码 `(VMM 主版本 << 24) | (次版本 << 12) | 修订号` */
/**@}*/

/**
 * @brief 初始化 SBI 层：探测规范版本并打印实现信息
 *
 * @details 先调用 `sbi_get_spec_version()`，仅当返回值大于 0（BASE 扩展
 *          可用）才刷新全局缓存 `sbi_spec_version`，否则维持默认值
 *          即按 v0.1 处理；随后打印解析出的主/次版本号，非 v0.1 时再
 *          打印 SBI 实现 ID 与实现版本。basic 测试镜像在板级
 *          `arch_early_init()`（如 virt64 的 `arch_board.c`）中调用本
 *          函数，之后才能安全使用 `sbi_spec_is_0_1()` 与依赖它的
 *          `sbi_shutdown()`/`sbi_reset()` 分支。
 */
void sbi_init(void)
{
    int ret;

    ret = sbi_get_spec_version();

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret > 0) {
        sbi_spec_version = ret;
    }

    basic_printf("RISC-V SBI specification v%d.%d detected\n", (uint32_t)sbi_major_version(), (uint32_t)sbi_minor_version());

    if (!sbi_spec_is_0_1()) {
        basic_printf("RISC-V SBI implementation ID=0x%lx Version=0x%lx\n", sbi_get_firmware_id(), sbi_get_firmware_version());
    }

    basic_printf("\n");
}
