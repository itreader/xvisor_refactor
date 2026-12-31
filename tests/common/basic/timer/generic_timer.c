/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file generic_timer.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARMv7/ARMv8 Generic Timer（虚拟计数器 CNTV）驱动，basic 测试固件独立版
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 timer
 *          框架，只使用 EL1 可见的虚拟定时器接口：计数源是
 *          `CNTVCT_EL0`，事件周期写入递减的相对间隔寄存器
 *          `CNTV_TVAL_EL0`，开关与挂起状态读自/写向
 *          `CNTV_CTL_EL0` 的 ENABLE/IMASK/ISTATUS 三位，频率取自
 *          `CNTFRQ_EL0`（aarch32 下由 `arch_generic_timer.h` 的同名
 *          mcr/mrr 封装访问）。计数频率来自固件、不是常数，
 *          `calc_mult_shift()` 据此求出 tick 到纳秒的
 *          `timer_mult`/`timer_shift` 对，所以本文件的
 *          `generic_timer_timestamp()` 与 `generic_timer_irqdelay()`
 *          单位都是纳秒，而 `timer_period_ticks`、`CNTV_TVAL_EL0`
 *          的值都是 tick。虚拟定时器中断号由 `generic_timer_init()`
 *          的 `irq` 参数给定（板级传 PPI 编号，如 27）。
 *          本文件不含 MMIO 寄存器偏移宏组。
 */

#include <arch_generic_timer.h>
#include <arch_math.h>
#include <basic_irq.h>
#include <timer/generic_timer.h>

/** @name `CNTV_CTL_EL0` 控制位定义
 *  @{ */
#define GENERIC_TIMER_CTRL_ENABLE  (1 << 0) /**< CTL.ENABLE：虚拟定时器使能，1 表示开始倒计数 */
#define GENERIC_TIMER_CTRL_IT_MASK (1 << 1) /**< CTL.IMASK：置 1 屏蔽本定时器中断输出 */
#define GENERIC_TIMER_CTRL_IT_STAT (1 << 2) /**< CTL.ISTATUS：只读，比较器已到期（TVAL 减到 0） */
/**@}*/

/** @name 驱动内部状态（无 MMIO，均为软件累加量）
 *  @{ */
static uint64_t timer_irq_count;      /**< 已处理的定时器中断总次数，单位：次 */
static uint64_t timer_irq_tcount;     /**< 本轮延迟统计窗口内的中断计数，满 128 后清零 */
static uint64_t timer_irq_delay;      /**< 最近一次算得的平均 tick 间隔，单位：纳秒 */
static uint64_t timer_irq_tstamp;     /**< 本轮统计窗口的起始时间戳，单位：纳秒 */
static uint64_t timer_freq;           /**< `CNTFRQ_EL0` 读到的 tick 频率，单位：Hz（为 0 时回退 100MHz） */
static uint64_t timer_period_ticks;   /**< 定时器周期，单位：tick，写入 `CNTV_TVAL_EL0` */
static uint64_t timer_mult;           /**< tick 到纳秒的乘法换算因子 */
static uint32_t timer_shift;          /**< tick 到纳秒换算的右移位数（0～32） */
/**@}*/

/**
 * @brief 使能虚拟定时器并解除其中断屏蔽
 *
 * @details 读 `CNTV_CTL_EL0`，置 `GENERIC_TIMER_CTRL_ENABLE`、
 *          清 `GENERIC_TIMER_CTRL_IT_MASK` 后写回。本函数只动控制
 *          寄存器，不写 `CNTV_TVAL_EL0` 间隔寄存器，也不写
 *          `CNTV_CVAL_EL0` 绝对值寄存器，因此沿用上一次
 *          `generic_timer_change_period()`/`generic_timer_irqhndl()`
 *          留下的倒计数值。
 * @note aarch64 上 `arch_write_cntv_ctl()` 展开为不带 `memory`/`cc`
 *       clobber、也未插入 ISB 的 `msr`，写入到本函数返回之间的顺序
 *       不受保证。属代码现状，本批仅登记不改。
 */
void generic_timer_enable(void)
{
    uint64_t ctrl;

    ctrl = arch_read_cntv_ctl();
    ctrl |= GENERIC_TIMER_CTRL_ENABLE;
    ctrl &= ~GENERIC_TIMER_CTRL_IT_MASK;
    arch_write_cntv_ctl(ctrl);
}

/**
 * @brief 关闭虚拟定时器
 *
 * @details 读 `CNTV_CTL_EL0`，只清掉 `GENERIC_TIMER_CTRL_ENABLE`
 *          位后写回；`GENERIC_TIMER_CTRL_IT_MASK` 保持原值，
 *          `CNTV_TVAL_EL0` 的倒计数值与 `CNTVCT_EL0` 的计数值都
 *          不受影响（虚拟计数器本身始终在跑，只有 ENABLE=0 时定时器
 *          不再比较）。
 * @note 与 `generic_timer_enable()` 一样是读-改-写，且封装的 `mrs`/`msr`
 *       不带 `memory` clobber。属代码现状，本批仅登记不改。
 */
void generic_timer_disable(void)
{
    uint64_t ctrl;

    ctrl = arch_read_cntv_ctl();
    ctrl &= ~GENERIC_TIMER_CTRL_ENABLE;
    arch_write_cntv_ctl(ctrl);
}

/**
 * @brief 修改定时器周期并立即写入倒计数间隔寄存器
 *
 * @param[in] usec 期望的周期长度，单位：微秒
 *
 * @details 先按 `timer_period_ticks = (timer_freq / 1000000) * usec`
 *          把微秒折算为 tick（存回静态变量，供热路径
 *          `generic_timer_irqhndl()` 复用），随后把同一值写入
 *          `CNTV_TVAL_EL0`。本函数不碰 `CNTV_CTL_EL0`，因此不会
 *          改变 ENABLE/IMASK 状态。
 * @note 先做整数除法再乘：`timer_freq` 不是 1MHz 整数倍时向下取整
 *       （如 12.5MHz 记作 12），低于 1MHz 时商为 0；`timer_freq`
 *       尚未由 `generic_timer_init()` 赋值时同样得 0。周期为 0 意味着
 *       立即到期。属代码现状，本批仅登记不改。
 * @note `CNTV_TVAL_EL0` 是 32 位有符号寄存器，而 `timer_period_ticks`
 *       为 `uint64_t`，写入时被截断且不检查是否超出 32 位范围。
 *       属代码现状，本批仅登记不改。
 */
void generic_timer_change_period(uint32_t usec)
{
    timer_period_ticks = (arch_udiv64(timer_freq, 1000000) * usec);

    arch_write_cntv_tval(timer_period_ticks);
}

/**
 * @brief 取得累计的虚拟定时器 tick 中断次数
 *
 * @details 只读软件变量 `timer_irq_count`，不访问任何系统寄存器；
 *          该计数在 `generic_timer_irqhndl()` 中每进入一次自增 1，
 *          `generic_timer_init()` 也不会把它清零。
 *
 * @return 自系统起来（跨多次初始化累计）处理的定时器中断总数，单位：次
 */
uint64_t generic_timer_irqcount(void)
{
    return timer_irq_count;
}

/**
 * @brief 取得最近一轮统计得到的平均 tick 间隔
 *
 * @details 只读软件变量 `timer_irq_delay`，其值由
 *          `generic_timer_irqhndl()` 每累计 128 次中断刷新一次，
 *          等于该窗口内纳秒时间戳增量右移 7 位的结果。
 *
 * @return 平均每个定时器周期的实际时长，单位：纳秒；首个统计窗口
 *         凑满 128 次之前恒为 0
 */
uint64_t generic_timer_irqdelay(void)
{
    return timer_irq_delay;
}

/**
 * @brief 取得以纳秒为单位的当前时间戳
 *
 * @details 按时钟源惯用的乘/移位换算 (CNTVCT_EL0 计数 * timer_mult)
 *          >> timer_shift 把 tick 折算成纳秒，mult/shift 由
 *          `calc_mult_shift()` 以「一秒换算范围」为约束求出。
 *          aarch64 用一条 `mrs cntvct_el0`，aarch32 用一条
 *          `mrrc p15, 1, ...` 原子读出 64 位虚拟计数器。
 *
 * @return 纳秒时间戳；在 `generic_timer_init()` 之前 `timer_mult` 为 0，
 *         返回值恒为 0
 * @note 参与乘法的是计数器的绝对值而非单秒差值，`maxsec` 约束并不
 *       保证绝对值乘 `timer_mult` 不溢出 64 位，长时间运行后会发生
 *       回绕。属代码现状，本批仅登记不改。
 */
uint64_t generic_timer_timestamp(void)
{
    return (arch_read_cntvct() * timer_mult) >> timer_shift;
}

/**
 * @brief 虚拟定时器中断的处理入口
 *
 * @param[in] irq_no 中断号，未使用（`basic_irq_exec_handler()` 已按
 *                   `generic_timer_init()` 注册的号分发到此函数）
 * @param[in] regs 中断现场的寄存器上下文，未使用
 *
 * @details 顺序为：读 `CNTV_CTL_EL0`，若 ISTATUS 已置位则把 IMASK
 *          置 1 写回（先屏蔽本定时器中断，避免处理期间持续触发）→
 *          累计 `timer_irq_count` 与窗口计数 `timer_irq_tcount` →
 *          读纳秒时间戳 → 首次进入时把窗口基准 `timer_irq_tstamp`
 *          置为当前值 → 窗口计满 128 次时把时间戳增量右移 7 位写入
 *          `timer_irq_delay` 并重置基准 → 再次读 `CNTV_CTL_EL0` 并算出
 *          「ENABLE=1、IMASK=0」的 `ctrl` → 写 `CNTV_TVAL_EL0`
 *          装载 `timer_period_ticks` → 最后写 `CNTV_CTL_EL0` 使能定时器。
 *          虚拟定时器由硬件按 TVAL 倒计数自动重装，无需清任何
 *          挂起位。
 *
 * @return 恒为 0，不向中断框架返回错误码
 * @note 末尾对 `ctrl` 的读-改-写结果是死代码：实际写入
 *       `arch_write_cntv_ctl()` 的是常量 `GENERIC_TIMER_CTRL_ENABLE`，
 *       除低三位外的其他 CTL 位一律被清零，算出的值并未使用。
 *       属代码现状，本批仅登记不改。
 * @note 窗口凑满 128 次时基准取自第 1 次中断，实际增量只覆盖 127 个
 *       间隔却按 `>> 7`（除以 128）平均，结果系统性偏小约 1/128。
 *       属代码现状，本批仅登记不改。
 * @note 用 `timer_irq_tstamp == 0` 表示「窗口尚未建立」，与真实时间戳
 *       同为 0 的情形无法区分。属代码现状，本批仅登记不改。
 */
int generic_timer_irqhndl(uint32_t irq_no, struct pt_regs *regs)
{
    uint64_t ctrl;
    uint64_t tstamp;

    ctrl = arch_read_cntv_ctl();

    if (ctrl & GENERIC_TIMER_CTRL_IT_STAT) {
        ctrl |= GENERIC_TIMER_CTRL_IT_MASK;
        arch_write_cntv_ctl(ctrl);
    }

    timer_irq_count++;
    timer_irq_tcount++;

    tstamp = generic_timer_timestamp();

    if (!timer_irq_tstamp) {
        timer_irq_tstamp = tstamp;
    }

    if (timer_irq_tcount == 128) {
        timer_irq_delay  = (tstamp - timer_irq_tstamp) >> 7;
        timer_irq_tcount = 0;
        timer_irq_tstamp = tstamp;
    }

    ctrl = arch_read_cntv_ctl();
    ctrl |= GENERIC_TIMER_CTRL_ENABLE;
    ctrl &= ~GENERIC_TIMER_CTRL_IT_MASK;

    arch_write_cntv_tval(timer_period_ticks);
    arch_write_cntv_ctl(GENERIC_TIMER_CTRL_ENABLE);

    return 0;
}

/**
 * @brief 求解 `value * mult >> shift` 形式的单位换算因子
 *
 * @param[out] mult 结果乘法因子，写入的是最后一次试算得到的 `tmp`
 * @param[out] shift 结果右移位数，取值范围 0～32
 * @param[in] from 源单位在一秒内的计数值（本驱动传 `timer_freq`，
 *                 即 `CNTFRQ_EL0` 给出的每秒 tick 数）
 * @param[in] to 目标单位在一秒内的数值（本驱动传 1000000000，即纳秒）
 * @param[in] maxsec 需要保证不溢出的换算跨度，单位：秒
 *
 * @details 两步：先由 `(maxsec * from) >> 32` 的位数推出限制换算范围的
 *          最大位数 `sftacc`；再从 `sft = 32` 递减试算
 *          `tmp = (to << sft + from / 2) / from`（`from / 2` 是
 *          四舍五入），一旦 `tmp` 能装进 `sftacc` 位就停止，从而得到
 *          精度最高且不越界的 mult/shift 对。本驱动的调用约定是
 *          `from = timer_freq`、`to = 10^9`、`maxsec = 1`，即把 tick
 *          折算为纳秒并保证一秒内的差值不溢出。
 * @note 形参 `from` 是 `uint32_t`，而 `timer_freq` 为 `uint64_t`，
 *       实参传入时被静默截断（`CNTFRQ_EL0` 本身只有 32 位，故当前
 *       不会丢信息，但类型上不匹配）。属代码现状，本批仅登记不改。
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
 * @brief 初始化 Generic Timer 虚拟定时器源
 *
 * @param[in] usecs 定时器周期，单位：微秒，折算为 tick 后写入
 *                  `timer_period_ticks` 与 `CNTV_TVAL_EL0`
 * @param[in] irq 虚拟定时器中断号（aarch64/aarch32 的 PPI 编号），
 *                交给 `basic_irq_register()` 注册处理函数
 *
 * @details 先读 `CNTFRQ_EL0` 得到 tick 频率（为 0 时按 100MHz 兜底），
 *          用 `calc_mult_shift()` 求 tick 到纳秒的换算对，再把
 *          `usecs` 折算成 tick 周期；随后注册
 *          `generic_timer_irqhndl()`、写 `CNTV_TVAL_EL0` 装载周期，
 *          并写 `CNTV_CTL_EL0`。最后的控制寄存器写入用的是常量
 *          `GENERIC_TIMER_CTRL_IT_MASK`，即 ENABLE=0、IMASK=1，
 *          定时器处于「已装载但不计数、中断被屏蔽」的待命状态，
 *          需要调用者再显式调用 `generic_timer_enable()`。
 *
 * @return 恒为 0，不报告 `irq` 非法或周期折算为 0 等异常
 * @note `arch_write_cntv_ctl(GENERIC_TIMER_CTRL_IT_MASK)` 是直接赋值而非
 *       读-改-写，`CNTV_CTL_EL0` 除 IMASK 外的所有位（含 ENABLE）被
 *       清 0。属代码现状，本批仅登记不改。
 * @note 与 `riscv_timer_init()` 一样不清零 `timer_irq_count`、
 *       `timer_irq_tcount`、`timer_irq_delay`、`timer_irq_tstamp`，
 *       重复初始化会沿用上一轮的统计值。属代码现状，本批仅登记不改。
 * @note 周期换算同样是「先除后乘」，`timer_freq` 不是 1MHz 整数倍时
 *       向下取整、低于 1MHz 时结果为 0。属代码现状，本批仅登记不改。
 */
int generic_timer_init(uint32_t usecs, uint32_t irq)
{
    timer_freq = arch_read_cntfrq();

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (timer_freq == 0) {
        /* Assume 100 Mhz clock if cntfrq_el0 not programmed */
        timer_freq = 100000000;
    }

    calc_mult_shift(&timer_mult, &timer_shift, timer_freq, 1000000000, 1);

    timer_period_ticks = (arch_udiv64(timer_freq, 1000000) * usecs);

    basic_irq_register(irq, &generic_timer_irqhndl);

    arch_write_cntv_tval(timer_period_ticks);
    arch_write_cntv_ctl(GENERIC_TIMER_CTRL_IT_MASK);

    return 0;
}
