/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file riscv_timer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 定时器源，basic 测试固件里的 SBI 定时器驱动
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 timer
 *          框架：计数源是 RISC-V S 模式的 `time` CSR（`rdtime` /
 *          `rdtimeh` 指令），比较值经 SBI 0.1 的 `set_timer` 调用下发
 *          （固件侧写入 `stimecmp`/`mtimecmp`），周期事件即
 *          `IRQ_S_TIMER`（编号 5）的 supervisor timer 中断。
 *          tick 频率由 `riscv_timer_init()` 的 `freq` 参数决定
 *          （传 0 时回退为 10MHz，virt 板级固定传 10000000），
 *          `calc_mult_shift()` 据此求出把 tick 换算成纳秒的
 *          `timer_mult`/`timer_shift` 对，故 `riscv_timer_timestamp()`
 *          与 `riscv_timer_irqdelay()` 的单位均为纳秒，而
 *          `timer_period_ticks`、`riscv_timer_config()` 的 `evt`
 *          及 `riscv_timer_change_period()` 换算出的周期都以 tick 计。
 *          本文件没有寄存器偏移宏组，驱动状态全部集中在下面的
 *          `static` 变量里。
 */

#include <arch_asm.h>
#include <arch_math.h>
#include <arch_sbi.h>
#include <basic_irq.h>
#include <timer/riscv_timer.h>

/** @name 驱动内部状态（无硬件寄存器，均为软件累加量）
 *  @{ */
static uint64_t timer_irq_count;      /**< 已处理的定时器中断总次数，单位：次 */
static uint64_t timer_irq_tcount;     /**< 本轮延迟统计窗口内的中断计数，满 128 后清零 */
static uint64_t timer_irq_delay;      /**< 最近一次算得的平均 tick 间隔，单位：纳秒 */
static uint64_t timer_irq_tstamp;     /**< 本轮统计窗口的起始时间戳，单位：纳秒 */
static uint64_t timer_freq;           /**< `time` CSR 的 tick 频率，单位：Hz（0 时回退 10MHz） */
static uint64_t timer_period_ticks;   /**< 定时器周期，单位：tick，由微秒换算而来 */
static uint64_t timer_mult;           /**< tick 到纳秒的乘法换算因子 */
static uint32_t timer_shift;          /**< tick 到纳秒换算的右移位数（0～32） */
/**@}*/

/**
 * @brief 读取 64 位 `time` CSR 计数值
 *
 * @details RV64 用单条 `rdtime` 直接取 64 位值；RV32 必须分两次读
 *          高低半字，故内联汇编按「高 32 位、低 32 位、再读高 32 位」
 *          的顺序取值，若两次高半字不相等则用 `bne` 回跳重试，
 *          以保证拼出的 64 位值取自同一个高半段。
 *
 * @return 上电以来累加的 `time` 计数值，单位是 tick（频率见
 *         `timer_freq`，10MHz 时 1 tick = 100ns）
 * @note 汇编只声明了 `"=&r"` 早期输出约束，既无 `"memory"` clobber
 *       也不含栅栏，编译器仍可把它与其他访存相互重排；`__volatile__`
 *       只保证本条语句不被删除或在多条易失汇编之间重排。
 *       属代码现状，本批仅登记不改。
 */
static uint64_t riscv_rdtime(void)
{
#if __riscv_xlen == 32
    uint32_t lo, hi, tmp;

    __asm__ __volatile__("1:\n"
                         "rdtimeh %0\n"
                         "rdtime %1\n"
                         "rdtimeh %2\n"
                         "bne %0, %2, 1b"
                         : "=&r"(hi), "=&r"(lo), "=&r"(tmp));

    return ((uint64_t)hi << 32) | lo;
#else
    uint64_t n;

    __asm__ __volatile__("rdtime %0" : "=r"(n));

    return n;
#endif
}

/**
 * @brief 打开 supervisor 定时器中断并编程下一次到期时刻
 *
 * @param[in] evt 超时时长，单位是 tick，内部会加上当前 `time` 值
 *                换算为绝对到期时刻
 *
 * @details 两步动作：先用 `csr_set()` 置位 `SIE_STIE`
 *          （sie 的 bit 5）打开本中断源的屏蔽；再调用 `sbi_set_timer()`
 *          把「当前计数 riscv_rdtime() 加上 evt」交给固件写入比较器。
 *          因此本函数同时操作中断线与比较器，是 enable 语义的实现体。
 * @note `evt` 为 0 时到期时刻就是当前计数值，事件会立刻触发；调用前
 *       未对 `evt` 做任何范围校验。
 */
static void riscv_timer_config(uint64_t evt)
{
    csr_set(sie, SIE_STIE);
    sbi_set_timer(riscv_rdtime() + evt);
}

/**
 * @brief 使能定时器源
 *
 * @details 转调 `riscv_timer_config(timer_period_ticks)`，所以本函数
 *          不只拉中断线：既置位 `sie.STIE`，也经 SBI 重新写入比较器
 *          的到期时刻，周期长度取 `timer_period_ticks`（单位 tick）。
 * @note 无返回值，也不检查 `riscv_timer_init()` 是否已经执行；
 *       此时 `timer_period_ticks` 可能仍是 0，导致立即到期。
 */
void riscv_timer_enable(void)
{
    riscv_timer_config(timer_period_ticks);
}

/**
 * @brief 关闭定时器源
 *
 * @details 先 `sbi_clear_timer()` 让固件把比较器写成全 1
 *          （`0xFFFFFFFFFFFFFFFF`，等价于取消待发生的定时事件），
 *          再 `csr_clear(sie, SIE_STIE)` 屏蔽 `sie.STIE` 中断线。
 *          计数源 `time` CSR 本身由硬件维持，不受本函数影响。
 * @note 调用后不回读任何状态确认事件已撤销；`sip.STIP` 由固件按
 *       比较器与 `time` 的大小关系驱动，其撤销时机依实现而定。
 */
void riscv_timer_disable(void)
{
    sbi_clear_timer();
    csr_clear(sie, SIE_STIE);
}

/**
 * @brief 取得累计的定时器 tick 中断次数
 *
 * @details 只读软件变量 `timer_irq_count`，不访问任何 CSR 或 SBI 调用；
 *          该计数在 `riscv_timer_irqhndl()` 中每进入一次自增 1，
 *          且没有任何接口能把它清零。
 *
 * @return 自本次初始化以来处理的定时器中断总数，单位：次
 */
uint64_t riscv_timer_irqcount(void)
{
    return timer_irq_count;
}

/**
 * @brief 取得最近一轮统计得到的平均 tick 间隔
 *
 * @details 只读软件变量 `timer_irq_delay`，其值由
 *          `riscv_timer_irqhndl()` 每累计 128 次中断刷新一次，
 *          等于该窗口内时间戳增量右移 7 位的结果。
 *
 * @return 平均每个定时器周期的实际时长，单位：纳秒；在窗口第一次
 *         凑满 128 次之前恒为 0
 */
uint64_t riscv_timer_irqdelay(void)
{
    return timer_irq_delay;
}

/**
 * @brief 取得以纳秒为单位的当前时间戳
 *
 * @details 按时钟源惯用的乘/移位换算：(time 绝对计数 * timer_mult)
 *          >> timer_shift，把 tick 折算成纳秒；mult/shift 由
 *          `calc_mult_shift()` 以「1 秒换算范围」为约束求出。
 *
 * @return 纳秒时间戳；在 `riscv_timer_init()` 之前 `timer_mult` 为 0，
 *         返回值恒为 0
 * @note 参与乘法的是计数器的绝对值而非单秒差值，`maxsec` 约束并不
 *       保证绝对值乘 `timer_mult` 不溢出 64 位，长时间运行后会发生
 *       回绕。属代码现状，本批仅登记不改。
 */
uint64_t riscv_timer_timestamp(void)
{
    return (riscv_rdtime() * timer_mult) >> timer_shift;
}

/**
 * @brief supervisor 定时器中断处理入口
 *
 * @param[in] irq_no 中断号，未使用（`basic_irq_exec_handler()` 已经按
 *                   `IRQ_S_TIMER` 分发到此函数）
 * @param[in] regs 中断现场的寄存器上下文，未使用
 *
 * @details 执行顺序为：清 `sie.STIE` 屏蔽定时器中断（避免处理期间
 *          重入）→ 累计 `timer_irq_count` 与窗口计数
 *          `timer_irq_tcount` → 读纳秒时间戳 → 首次进入时把窗口基准
 *          `timer_irq_tstamp` 置为当前时间戳 → 窗口计满 128 次时把
 *          时间戳增量右移 7 位写入 `timer_irq_delay` 并重置基准 →
 *          最后调 `riscv_timer_config(timer_period_ticks)` 重新编程
 *          比较器并重新打开 `sie.STIE`。
 *
 * @return 恒为 0，不向中断框架返回任何错误码
 * @note 窗口凑满 128 次时，时间戳基准取自第 1 次中断，实际增量只覆盖
 *       127 个间隔却按 `>> 7`（除以 128）平均，结果系统性偏小约
 *       1/128。属代码现状，本批仅登记不改。
 * @note 用 `timer_irq_tstamp == 0` 表示「窗口尚未建立」，与真实时间戳
 *       可能同为 0 的情形无法区分。属代码现状，本批仅登记不改。
 */
int riscv_timer_irqhndl(uint32_t irq_no, struct pt_regs *regs)
{
    uint64_t tstamp;

    csr_clear(sie, SIE_STIE);

    timer_irq_count++;
    timer_irq_tcount++;

    tstamp = riscv_timer_timestamp();

    if (!timer_irq_tstamp) {
        timer_irq_tstamp = tstamp;
    }

    if (timer_irq_tcount == 128) {
        timer_irq_delay  = (tstamp - timer_irq_tstamp) >> 7;
        timer_irq_tcount = 0;
        timer_irq_tstamp = tstamp;
    }

    riscv_timer_config(timer_period_ticks);

    return 0;
}

/**
 * @brief 修改定时器周期（仅更新软件状态，不碰硬件）
 *
 * @param[in] usecs 期望的周期长度，单位：微秒
 *
 * @details 按 `timer_period_ticks = (timer_freq / 1000000) * usecs`
 *          把微秒折算为 tick，只写 `timer_period_ticks` 一个变量；
 *          新的周期要等到下一次 `riscv_timer_enable()` 或
 *          `riscv_timer_irqhndl()` 里的 `riscv_timer_config()` 才真正
 *          下发到比较器。
 * @note 先做 `timer_freq / 1000000` 的整数除法再乘 `usecs`：当频率不是
 *       1MHz 的整数倍时向下取整（例如 1.5MHz 记作 1），当频率低于
 *       1MHz（如 32.768kHz）时商为 0，周期变成 0 tick 即立即到期。
 *       属代码现状，本批仅登记不改。
 */
void riscv_timer_change_period(uint32_t usecs)
{
    timer_period_ticks = (arch_udiv64(timer_freq, 1000000) * usecs);
}

/**
 * @brief 求解 `value * mult >> shift` 形式的单位换算因子
 *
 * @param[out] mult 结果乘法因子，写入的是最后一次试算得到的 `tmp`
 * @param[out] shift 结果右移位数，取值范围 0～32
 * @param[in] from 源单位在一秒内的计数值（本驱动传 `timer_freq`，
 *                 即每秒 tick 数）
 * @param[in] to 目标单位在一秒内的数值（本驱动传 1000000000，即纳秒）
 * @param[in] maxsec 需要保证不溢出的换算跨度，单位：秒
 *
 * @details 两步：先由 `(maxsec * from) >> 32` 的位数推出限制换算范围的
 *          最大位数 `sftacc`；再从 `sft = 32` 递减试算
 *          `tmp = (to << sft + from / 2) / from`（`from / 2` 是四舍五入），
 *          一旦 `tmp` 能装进 `sftacc` 位就停止，从而得到精度最高且
 *          不越界的 mult/shift 对。本驱动的调用约定是
 *          `from = timer_freq`、`to = 10^9`、`maxsec = 1`，即把 tick
 *          折算为纳秒并保证一秒内的差值不溢出。
 * @note 形参 `from` 是 `uint32_t`，而实参 `timer_freq` 为 `uint64_t`，
 *       频率超过 4GHz 时会被静默截断。属代码现状，本批仅登记不改。
 * @note 若 `for` 循环一路试到 `sft` 递减为 0 仍未 break，则写出的
 *       `*shift` 是 0 而 `*mult` 仍是 `sft == 1` 那次试算的值，
 *       两者不构成同一个换算对。属代码现状，本批仅登记不改。
 */
static void calc_mult_shift(uint64_t *mult, uint32_t *shift, uint32_t from, uint32_t to, uint32_t maxsec)
{
    uint64_t tmp;
    uint32_t sft, sftacc = 32;

    /* Calculate the shift factor which is limiting
     * the conversion range:
     */
    tmp = ((uint64_t)maxsec * from) >> 32;

    while (tmp) {
        tmp >>= 1;
        sftacc--;
    }

    /* Find the conversion shift/mult pair which has the best
     * accuracy and fits the maxsec conversion range:
     */
    for (sft = 32; sft > 0; sft--) {
        tmp = (uint64_t)to << sft;
        tmp += from / 2;
        tmp = arch_udiv64(tmp, from);

        if ((tmp >> sftacc) == 0) {
            break;
        }
    }

    *mult  = tmp;
    *shift = sft;
}

/**
 * @brief 初始化 RISC-V 定时器源
 *
 * @param[in] usecs 定时器周期，单位：微秒，用于算出
 *                  `timer_period_ticks`（单位 tick）
 * @param[in] freq `time` CSR 的 tick 频率，单位：Hz；传 0 时按 10MHz
 *                 （10000000）兜底
 *
 * @details 依次记录频率、用 `calc_mult_shift()` 求 tick 到纳秒的
 *          换算对、把 `usecs` 折算成 tick 周期，最后把
 *          `riscv_timer_irqhndl()` 注册到本地中断号 `IRQ_S_TIMER`（5）。
 *          本函数不编程比较器也不打开 `sie.STIE`，需要调用者再显式调用
 *          `riscv_timer_enable()`。
 *
 * @return 恒为 0，不反映 `usecs` 折算后为 0 等异常情况
 * @note 未清零 `timer_irq_count`、`timer_irq_tcount`、
 *       `timer_irq_delay`、`timer_irq_tstamp`，重复初始化会沿用上一轮的
 *       统计值（对比 `imx_gpt_init()` 会清 `irq_count`）。
 *       属代码现状，本批仅登记不改。
 */
int riscv_timer_init(uint32_t usecs, uint64_t freq)
{
    timer_freq = freq;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (timer_freq == 0) {
        /* Assume 10 Mhz clock */
        timer_freq = 10000000;
    }

    calc_mult_shift(&timer_mult, &timer_shift, timer_freq, 1000000000, 1);

    timer_period_ticks = (arch_udiv64(timer_freq, 1000000) * usecs);

    basic_irq_register(IRQ_S_TIMER, &riscv_timer_irqhndl);

    return 0;
}
