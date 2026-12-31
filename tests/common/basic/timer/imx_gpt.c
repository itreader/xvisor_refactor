/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * Inspired by sp804.c, Copyright (c) 2013 Anup Patel.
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
 * @file imx_gpt.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief NXP/Freescale i.MX6 GPT 定时器，basic 测试固件的独立驱动
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 timer
 *          框架，只用 General Timer（GPT）模块的通道 1：以 `GPT_CNT`
 *          为 32 位计数源、`GPT_OC1` 为比较寄存器、`GPT_SR` 的 OF1
 *          为中断状态、`GPT_IR` 的 OF1IE 为中断屏蔽位，周期事件经
 *          `basic_irq_register()` 挂到平台给定的 GPT 中断号上。
 *          计数频率按 `GPT_FREQ` 常量（32000Hz，即 1 tick = 31.25µs）
 *          硬编码，代码从不读写预分频寄存器 `GPT_PR`，因此隐含
 *          「预分频为 1」的假设。驱动有两种由 `freerun` 选择的模式
 *          （`GPT_CR_ENMOD` 在两种模式下都会被置位）：自由运行模式
 *          额外置 `GPT_CR_FRR`，比较后计数器继续累加，时间戳靠检测
 *          32 位回绕拼成 64 位；重启模式不置 `FRR`，比较后计数器从 0
 *          重新开始，时间戳靠软件累加 `imx_gpt_timestamp_sum`。
 *          注意 `imx_gpt_timestamp()`
 *          返回的是「计数值 × `GPT_FREQ`」这一自造单位，并非纳秒，
 *          与其他 timer 驱动的时间戳不可直接比较。
 */

#include <arch_io.h>
#include <arch_math.h>
#include <basic_irq.h>
#include <timer/imx_gpt.h>

/** @name GPT 寄存器偏移（相对模块基址）与位定义
 *  @{ */
#define GPT_CR       0                  /**< 控制寄存器 CR：使能、比较后模式、软复位 */
#define GPT_CR_SW    (1 << 15)          /**< CR.SW：软件复位，置位后清除除 EN 外所有位（本文件未引用） */
#define GPT_CR_FRR   (1 << 9)           /**< CR.FRR：比较后计数器继续计数（自由运行） */
#define GPT_CR_ENMOD (1 << 1)           /**< CR.ENMOD：1 表示比较后计数器从 0 重启 */
#define GPT_CR_EN    (1 << 0)           /**< CR.EN：计数器使能，enable/disable 只动这一位 */
#define GPT_PR       0x4                /**< 预分频寄存器 PR（本文件未引用，故隐含 PR=0） */
#define GPT_PR_MASK  0xFFF              /**< PR 的有效位宽 12 位（本文件未引用） */
#define GPT_SR       0x8                /**< 状态寄存器 SR：OF1~OF6 比较标志，写 1 清除 */
#define GPT_SR_MASK  0x3F               /**< SR 的有效掩码，对应 6 个通道标志（本文件未引用） */
#define GPT_IR       0xC                /**< 中断使能寄存器 IR：OF1IE~OF6IE，写 1 使能该通道中断 */
#define GPT_IR_MASK  0x3F               /**< IR 的有效掩码（本文件未引用） */
#define GPT_OC1      0x10               /**< 通道 1 比较值寄存器，本驱动唯一的周期事件目标 */
#define GPT_OC2      0x14               /**< 通道 2 比较值寄存器（本文件未引用） */
#define GPT_OC3      0x18               /**< 通道 3 比较值寄存器（本文件未引用） */
#define GPT_CNT      0x24               /**< 32 位递增计数器当前值，计数源 */
#define GPT_FREQ     32000              /**< 假定计数频率，单位 Hz，即 1 tick = 31.25µs */
/**@}*/

/** @name 驱动内部状态
 *  @{ */
static uint32_t imx_gpt_base;           /**< GPT 模块基址，由 `imx_gpt_init()` 记录 */
static uint32_t imx_gpt_irq;            /**< GPT 通道 1 对应的中断号 */
static uint64_t imx_gpt_period        = 0; /**< 周期长度，单位：tick，由微秒折算而来 */
static uint64_t imx_gpt_irq_count     = 0; /**< 已处理的定时器中断总次数，单位：次 */
static uint64_t imx_gpt_irq_tstamp    = 0; /**< 上一次中断的时间戳，用于算中断间隔 */
static uint64_t imx_gpt_irq_delay     = 0; /**< 上一次中断的实际间隔（首个间隔见 `imx_gpt_irqhndl()` 的说明） */
static uint64_t imx_gpt_freerun       = 0; /**< 非 0 表示自由运行模式，0 表示比较后重启模式 */
static uint64_t imx_gpt_timestamp_sum = 0; /**< 重启模式下累加的已过 tick 数，用于拼出连续计数值 */
/**@}*/

/**
 * @brief 使能 GPT 计数器
 *
 * @details 对 `GPT_CR` 做读-改-写，只置位 `GPT_CR_EN`；不写
 *          `GPT_OC1` 比较值，也不改 `GPT_IR` 中断屏蔽位，因此若
 *          比较中断尚未使能，仅靠本函数不会产生周期事件。
 * @note 读-改-写之间没有任何内存屏障，也非原子操作，与其他 CPU
 *       并发访问 `GPT_CR` 时可能丢失更新。属代码现状，本批仅登记不改。
 */
void imx_gpt_enable(void)
{
    uint32_t ctrl;

    ctrl = arch_readl((void *)(imx_gpt_base + GPT_CR));
    ctrl |= GPT_CR_EN;
    arch_writel(ctrl, (void *)(imx_gpt_base + GPT_CR));
}

/**
 * @brief 关闭 GPT 计数器
 *
 * @details 对 `GPT_CR` 做读-改-写，只清掉 `GPT_CR_EN` 位；`GPT_OC1`
 *          中的比较值、`GPT_IR` 的使能位与 `GPT_SR` 的挂起标志都保持
 *          原样，`GPT_CNT` 的计数值也不再前进。
 * @note 与 `imx_gpt_enable()` 同样的非原子读-改-写问题。
 */
void imx_gpt_disable(void)
{
    uint32_t ctrl;

    ctrl = arch_readl((void *)(imx_gpt_base + GPT_CR));
    ctrl &= ~GPT_CR_EN;
    arch_writel(ctrl, (void *)(imx_gpt_base + GPT_CR));
}

/**
 * @brief 编程通道 1 的下一次比较事件
 *
 * @details 自由运行模式下先读 `GPT_CNT` 的当前计数值，写入
 *          `GPT_OC1` 的是「当前值 + `imx_gpt_period`」这样的绝对比较值；
 *          重启模式（比较后计数器归零）下 `cnt` 保持 0，写入的就是
 *          周期本身。本函数只碰 `GPT_OC1`，不改 `GPT_CR` 的 EN 位，
 *          也不写 `GPT_IR`。
 * @note `cnt + imx_gpt_period` 是 32 位运算，可能回绕出比当前计数值
 *       更小的比较值，此时通道 1 要等计数器绕过 0xFFFFFFFF 才能再次
 *       匹配。属代码现状，本批仅登记不改。
 * @note 读 `GPT_CNT` 与写 `GPT_OC1` 之间流逝的若干 tick 未做补偿，
 *       实际间隔略短于 `imx_gpt_period`。
 */
static void imx_gpt_next_event(void)
{
    uint32_t cnt = 0;

    if (imx_gpt_freerun) {
        cnt = arch_readl((void *)(imx_gpt_base + GPT_CNT));
    }

    arch_writel(cnt + imx_gpt_period, (void *)(imx_gpt_base + GPT_OC1));
}

/**
 * @brief 修改定时器周期并立即重新编程比较值
 *
 * @param[in] usec 期望的周期长度，单位：微秒
 *
 * @details 重启模式下先把当前 `GPT_CNT` 值并入 `imx_gpt_timestamp_sum`
 *          （保留本已走过的部分周期），再用 `do_udiv32(usec, 32, &rem)`
 *          把微秒折算为 tick 存入 `imx_gpt_period`，最后调用
 *          `imx_gpt_next_event()` 写 `GPT_OC1`；本函数不读写 `GPT_CR`，
 *          计数器停止时同样可以改周期。
 * @note 折算分母是 `GPT_FREQ / 1000`（即每毫秒 tick 数 32），而严格换算
 *       应为 `usec * GPT_FREQ / 1000000`（即 `usec / 31.25`）。整数除法
 *       使周期系统性偏短约 2.3%，且不足 1 tick 的请求会折算为 0。
 *       属代码现状，本批仅登记不改。
 * @note 局部变量 `rem` 被 `do_udiv32()` 写入余数后再未被读取，小数部分
 *       完全丢弃；缺少 `usec` 为 0 的校验。属代码现状，本批仅登记不改。
 */
void imx_gpt_change_period(uint32_t usec)
{
    uint32_t rem;

    if (!imx_gpt_freerun) {
        imx_gpt_timestamp_sum += arch_readl((void *)(imx_gpt_base + GPT_CNT));
    }

    imx_gpt_period = do_udiv32(usec, (GPT_FREQ / 1000), &rem);
    imx_gpt_next_event();
}

/**
 * @brief 取得累计的定时器中断次数
 *
 * @details 只读软件变量 `imx_gpt_irq_count`，不访问任何寄存器；
 *          该变量在 `imx_gpt_irqhndl()` 中自增，并在
 *          `imx_gpt_init()` 里被清零。
 *
 * @return 本次初始化以来处理的定时器中断总数，单位：次
 */
uint64_t imx_gpt_irqcount(void)
{
    return imx_gpt_irq_count;
}

/**
 * @brief 取得最近两次定时器中断之间的实测间隔
 *
 * @details 只读软件变量 `imx_gpt_irq_delay`，它由 `imx_gpt_irqhndl()`
 *          在每次中断里用「本次时间戳 - 上次时间戳」直接赋值，
 *          没有滑动窗口或多轮平均（与 riscv/generic timer 驱动每
 *          128 次取平均的做法不同）。
 *
 * @return 间隔值，单位与 `imx_gpt_timestamp()` 相同（计数值 × `GPT_FREQ`
 *         的自造单位，1 tick 对应 32000），并非纳秒；中断尚未发生时
 *         为 0
 */
uint64_t imx_gpt_irqdelay(void)
{
    return imx_gpt_irq_delay;
}

/**
 * @brief 取得换算后的 64 位定时器时间戳
 *
 * @details 先读一次 `GPT_CNT` 的 32 位当前值，再按模式拼出 64 位计数：
 *          自由运行模式下比较本次读数与静态的 `imx_gpt_counter_last`，
 *          若变小则说明计数器回绕一圈、`imx_gpt_up` 加 1，最后用
 *          `(回绕次数 << 32) | 当前值` 组成连续 tick 数；重启模式下
 *          直接用软件累加的 `imx_gpt_timestamp_sum` 加上当前值。
 *          返回值再乘 `GPT_FREQ`，即 `tick 数 × 32000`。
 *
 * @return 时间戳，单位是「tick × `GPT_FREQ`」的自造刻度
 *         （1 tick 记作 32000，故 1 毫秒为 1024000），不是纳秒；
 *         由于 1 tick = 1/`GPT_FREQ` 秒，换算成秒需再除以 `GPT_FREQ`
 *         的平方
 * @note 本函数会修改 `imx_gpt_counter_last`、`imx_gpt_up` 等静态状态，
 *       并非只读快照，重复调用不幂等。
 * @note 自由运行模式下只检测「一次」回绕：两次调用之间计数器若绕过
 *       多圈，多出的圈数会被丢失。属代码现状，本批仅登记不改。
 * @note 局部变量 `counter` 与静态 `imx_gpt_counter_last` 的初值 0
 *       在首次读取后即被覆盖，属于无效初始化。
 */
uint64_t imx_gpt_timestamp(void)
{
    static uint32_t imx_gpt_counter_last = 0;
    static uint32_t imx_gpt_up           = 0;
    uint32_t        counter              = 0;
    uint64_t        timestamp;

    counter = arch_readl((void *)(imx_gpt_base + GPT_CNT));

    if (imx_gpt_freerun) {
        /*
         * In freerun mode, we only have to make a 64 bit counter
         * from a 32 bit one.
         */
        if (counter < imx_gpt_counter_last) {
            ++imx_gpt_up;
        };

        imx_gpt_counter_last = counter;

        timestamp            = imx_gpt_up;

        timestamp            = (timestamp << 32) | counter;
    } else {
        /*
         * In restart mode, we retrieve the period sum and the
         * current value
         */
        timestamp = imx_gpt_timestamp_sum + counter;
    }

    return timestamp * GPT_FREQ;
}

/**
 * @brief GPT 通道 1 比较匹配中断的处理入口
 *
 * @param[in] irq_no 中断号，未使用（`basic_irq_exec_handler()` 已按
 *                   `imx_gpt_init()` 注册的号分发到此函数）
 * @param[in] regs 中断现场的寄存器上下文，未使用
 *
 * @details 顺序为：`imx_gpt_disable()` 清 `GPT_CR.EN` 停计数器 →
 *          取时间戳并把它与上次的差写入 `imx_gpt_irq_delay`、更新
 *          `imx_gpt_irq_tstamp` → `imx_gpt_irq_count` 自增 →
 *          重启模式下把 `imx_gpt_period` 累进 `imx_gpt_timestamp_sum` →
 *          `imx_gpt_next_event()` 重新编程 `GPT_OC1` → 向 `GPT_SR`
 *          写 1 清除 OF1 比较标志 → `imx_gpt_enable()` 重新置位 EN。
 *          全程不改 `GPT_IR`，中断使能位由 `imx_gpt_init()` 设置一次。
 *
 * @return 恒为 0，不向中断框架返回错误码
 * @note 首个中断没有「基准尚未建立」的判断，`imx_gpt_irq_tstamp` 为 0，
 *       于是 `imx_gpt_irq_delay` 第一次被写入的是绝对时间戳本身。
 *       属代码现状，本批仅登记不改。
 * @note 计数在处理器执行期间被 EN 冻结，因此 `imx_gpt_irq_delay`
 *       反映的是计数间隔，不含本处理函数的耗时，并非真实中断延迟。
 * @note 局部变量 `tstamp` 的初值 0 在赋值后即失效，属于无效初始化；
 *       清 `GPT_SR` 前也未读回该标志。属代码现状，本批仅登记不改。
 */
int imx_gpt_irqhndl(uint32_t irq_no, struct pt_regs *regs)
{
    uint64_t tstamp = 0;

    imx_gpt_disable();

    tstamp             = imx_gpt_timestamp();
    imx_gpt_irq_delay  = tstamp - imx_gpt_irq_tstamp;
    imx_gpt_irq_tstamp = tstamp;
    imx_gpt_irq_count++;

    if (!imx_gpt_freerun) {
        imx_gpt_timestamp_sum += imx_gpt_period;
    }

    imx_gpt_next_event();
    arch_writel(1, (void *)(imx_gpt_base + GPT_SR));
    imx_gpt_enable();

    return 0;
}

/**
 * @brief 初始化 i.MX6 GPT 定时器源
 *
 * @param[in] usecs 定时器周期，单位：微秒，转交
 *                  `imx_gpt_change_period()` 折算为 tick
 * @param[in] base GPT 模块的 MMIO 基址，写入 `imx_gpt_base`
 * @param[in] irq 通道 1 比较匹配的中断号，用于 `basic_irq_register()`
 * @param[in] freerun 工作模式选择：非 0 为自由运行（额外置
 *                    `GPT_CR_FRR`），0 为比较后从 0 重启
 *
 * @details 依次记录基址与中断号并清零 `imx_gpt_irq_count`，把
 *          `imx_gpt_irqhndl()` 注册到 `irq`；随后读 `GPT_CR`，按需
 *          置 `GPT_CR_FRR`，无条件置 `GPT_CR_ENMOD` 后写回；再走
 *          disable、change_period（写 `GPT_OC1`）、enable 的流程，
 *          最后向 `GPT_IR` 写 1 使能通道 1 的 OF1IE 比较中断。
 *
 * @return 恒为 0，不报告任何失败
 * @note `imx_gpt_freerun` 只在 `freerun` 非 0 时置 1，没有清零的
 *       `else` 分支；重复初始化时传入 0 无法退出自由运行模式。
 *       属代码现状，本批仅登记不改。
 * @note 使能 `GPT_IR` 之前既没用 `GPT_CR_SW` 软复位模块，也没清 `GPT_SR`
 *       可能已挂起的 OF1 标志；`imx_gpt_timestamp_sum`、
 *       `imx_gpt_irq_tstamp`、`imx_gpt_irq_delay` 同样未清零。
 *       属代码现状，本批仅登记不改。
 * @note `GPT_CR_ENMOD`（比较后归零）与 `GPT_CR_FRR`（比较后继续计数）
 *       按手册语义互斥，本函数在 `freerun` 时把两位同时置 1，实际行为
 *       依硬件/模拟器实现而定。属代码现状，本批仅登记不改。
 * @note `base` 为 `uint32_t`，寄存器访问又按 `(void *)` 指针拼接，
 *       在 64 位地址空间下只能访问低 4GB 的 MMIO，且不校验对齐。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int imx_gpt_init(uint32_t usecs, uint32_t base, uint32_t irq, uint32_t freerun)
{
    uint32_t val;

    imx_gpt_base      = base;
    imx_gpt_irq       = irq;
    imx_gpt_irq_count = 0;

    /* Register interrupt handler */
    basic_irq_register(imx_gpt_irq, &imx_gpt_irqhndl);

    val = arch_readl((void *)(imx_gpt_base + GPT_CR));

    if (freerun) {
        imx_gpt_freerun = 1;
        val |= GPT_CR_FRR;
    }

    val |= GPT_CR_ENMOD;
    arch_writel(val, (void *)(imx_gpt_base + GPT_CR));

    imx_gpt_disable();
    imx_gpt_change_period(usecs);
    imx_gpt_enable();

    /* 只置 OF1IE（bit 0），即允许通道 1 的比较匹配产生中断 */
    arch_writel(1, (void *)(imx_gpt_base + GPT_IR));

    return 0;
}
