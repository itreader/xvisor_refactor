/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file sp804.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM SP804 双模式定时器，basic 测试固件的独立驱动
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 timer
 *          框架。SP804 每个通道都是「先装载 `TIMERLOAD`、再向下减到
 *          0、按 `TIMERCONTROL` 决定单次/周期重载」的 32 位递减计数器，
 *          `TIMERVALUE` 给出当前剩余值。本驱动把两个通道分工使用：
 *          通道 0（基址 + 偏移 0x00）作周期事件源，配成
 *          32 位 + 周期模式 +（Versatile 平台的）中断使能，中断经
 *          `basic_irq_register()` 挂到板级给定的 `irq`，触发后写
 *          `TIMERINTCLR` 清除；通道 1（基址 + 硬编码偏移 `0x20`）配成
 *          32 位 + 周期 + 使能的自由运行计数器，装载值 0xFFFFFFFF，
 *          专门给 `sp804_timestamp()` 取时间——对它读到的 `TIMERVALUE`
 *          取反即得上电以来走过的 tick 数，再按板级传入的
 *          `counter_mult`/`counter_shift` 折算成时间累加量。
 *          由于通道 0 的重载值直接写入微秒数（见
 *          `sp804_change_period()`），本驱动隐含「定时器输入时钟为
 *          1MHz，即 1 tick = 1µs」的假设；时间戳本身的单位则由
 *          板级 mult/shift 决定，代码不做换算。
 */

#include <arch_io.h>
#include <basic_irq.h>
#include <timer/sp804.h>

/** @name SP804 通道寄存器偏移（相对该通道基址；通道 1 需再加 0x20）
 *  @{ */
#define TIMER_LOAD          0x00        /**< TIMERLOAD：装载值，减到 0 后按周期模式重载 */
#define TIMER_VALUE         0x04        /**< TIMERVALUE：只读的当前倒计数值 */
#define TIMER_CTRL          0x08        /**< TIMERCONTROL：本通道的模式与使能控制 */
#define TIMER_CTRL_ONESHOT  (1 << 0)    /**< CSR.OneShot：1 表示匹配后停止，不再重载（本文件未使用） */
#define TIMER_CTRL_32BIT    (1 << 1)    /**< CSR.Size：1 表示 32 位计数器，0 表示 16 位 */
#define TIMER_CTRL_DIV1     (0 << 2)    /**< CSR.Div[1:0] 取值 0：输入时钟不分频 */
#define TIMER_CTRL_DIV16    (1 << 2)    /**< CSR.Div[1:0] 取值 1：输入时钟 16 分频（本文件未使用） */
#define TIMER_CTRL_DIV256   (2 << 2)    /**< CSR.Div[1:0] 取值 2：输入时钟 256 分频（本文件未使用） */
#define TIMER_CTRL_IE       (1 << 5)    /**< 中断使能位，仅 Versatile/Integrator 平台有效，真正的 SP804 中该位保留 */
#define TIMER_CTRL_PERIODIC (1 << 6)    /**< CSR.Periodic：1 表示匹配后从 TIMERLOAD 重载继续计数 */
#define TIMER_CTRL_ENABLE   (1 << 7)    /**< CSR.Enable：计数器使能，enable/disable 只动这一位 */

#define TIMER_INTCLR        0x0c        /**< TIMERINTCLR：写任意非 0 值清除本通道中断 */
#define TIMER_RIS           0x10        /**< TIMERINTRAW：原始中断状态（本文件未引用） */
#define TIMER_MIS           0x14        /**< TIMERINTMASKED：屏蔽后的中断状态（本文件未引用） */
#define TIMER_BGLOAD        0x18        /**< TIMERBGLOAD：运行期后台装载新值（本文件未引用） */
/**@}*/

/** @name 驱动内部状态
 *  @{ */
static uint32_t sp804_base;           /**< 定时器模块基址，通道 0 直接用、通道 1 再加 0x20 */
static uint32_t sp804_irq;            /**< 通道 0 的中断号，仅用于注册处理函数 */
static uint64_t sp804_irq_count;      /**< 已处理的定时器中断总次数，单位：次 */
static uint64_t sp804_irq_tcount;     /**< 本轮延迟统计窗口内的中断计数，满 256 后清零 */
static uint64_t sp804_irq_tstamp;     /**< 本轮统计窗口的起始时间戳 */
static uint64_t sp804_irq_delay;      /**< 最近一次算得的平均 tick 间隔，单位同时间戳 */
static uint64_t sp804_counter_mask;   /**< 通道 1 计数取反后的有效位掩码，由板级传入 */
static uint64_t sp804_counter_shift;  /**< 通道 1 tick 折算时间的右移位数，由板级传入 */
static uint64_t sp804_counter_mult;   /**< 通道 1 tick 折算时间的乘法因子，由板级传入 */
static uint64_t sp804_counter_last;   /**< 上次读到的通道 1 倒计数取反值，用于求增量 */
static uint64_t sp804_time_stamp;     /**< 累加得到的时间戳，单位由板级 mult/shift 决定 */
/**@}*/

/**
 * @brief 使能通道 0 的计数器
 *
 * @details 对通道 0 的 `TIMER_CTRL` 做读-改-写，只置
 *          `TIMER_CTRL_ENABLE` 位；不写 `TIMER_LOAD` 装载值，也不动
 *          `TIMER_CTRL_IE` 中断使能位——中断使能只在
 *          `sp804_init()` 里设置一次。通道 1（自由运行计数器）不受
 *          本函数影响。
 * @note 读-改-写非原子且无内存屏障；另外 `sp804_init()` 结束时通道 0
 *       的 ENABLE 仍为 0，必须由调用者显式执行本函数才会有周期事件。
 *       属代码现状，本批仅登记不改。
 */
void sp804_enable(void)
{
    uint32_t ctrl;

    ctrl = arch_readl((void *)(sp804_base + TIMER_CTRL));
    ctrl |= TIMER_CTRL_ENABLE;
    arch_writel(ctrl, (void *)(sp804_base + TIMER_CTRL));
}

/**
 * @brief 关闭通道 0 的计数器
 *
 * @details 对通道 0 的 `TIMER_CTRL` 做读-改-写，只清掉
 *          `TIMER_CTRL_ENABLE` 位；`TIMER_LOAD` 的装载值、
 *          `TIMER_VALUE` 的当前倒计数值、已挂起的中断状态与
 *          `TIMER_CTRL_IE` 都保持原样，通道 1 的自由运行计数器也
 *          继续计时（因此时间戳仍在推进）。
 */
void sp804_disable(void)
{
    uint32_t ctrl;

    ctrl = arch_readl((void *)(sp804_base + TIMER_CTRL));
    ctrl &= ~TIMER_CTRL_ENABLE;
    arch_writel(ctrl, (void *)(sp804_base + TIMER_CTRL));
}

/**
 * @brief 修改通道 0 的周期（直接写装载寄存器）
 *
 * @param[in] usec 期望的周期，单位：微秒；该值被原样写入
 *                 `TIMER_LOAD`，即按「1 tick = 1µs」理解
 *
 * @details 唯一的动作是 `arch_writel(usec, sp804_base + TIMER_LOAD)`：
 *          既不读写 `TIMER_CTRL`，也不清除已挂起的中断。SP804 在
 *          周期模式下于计数器减到 0 后取走缓冲的装载值，故新周期
 *          从下一个轮回开始生效。
 * @note 未按定时器输入时钟做单位换算，参数名 usec 与寄存器语义
 *       （tick 数）只有在时钟恰为 1MHz 时才等价；时钟为 25MHz 等
 *       其他频率时实际周期会按比例缩短。`usec` 为 0 时装载值 0，
 *       计数器行为依实现（可能立即匹配）。属代码现状，本批仅登记不改。
 */
void sp804_change_period(uint32_t usec)
{
    arch_writel(usec, (void *)(sp804_base + TIMER_LOAD));
}

/**
 * @brief 取得累计的定时器中断次数
 *
 * @details 只读软件变量 `sp804_irq_count`，不访问任何寄存器；该变量在
 *          `sp804_irqhndl()` 中自增，并在 `sp804_init()` 里被清零。
 *
 * @return 本次初始化以来处理的定时器中断总数，单位：次
 */
uint64_t sp804_irqcount(void)
{
    return sp804_irq_count;
}

/**
 * @brief 取得最近一轮统计得到的平均 tick 间隔
 *
 * @details 只读软件变量 `sp804_irq_delay`，它由 `sp804_irqhndl()` 每
 *          累计 256 次中断刷新一次：把窗口内的时间戳增量右移 8 位
 *          （除以 256）作为平均间隔。
 *
 * @return 平均每个定时器周期的实际时长，单位与
 *         `sp804_timestamp()` 相同（由板级传入的 mult/shift 决定，
 *         通常按纳秒配置）；首个窗口凑满 256 次之前恒为 0
 */
uint64_t sp804_irqdelay(void)
{
    return sp804_irq_delay;
}

/**
 * @brief 由通道 1 的自由运行计数器取得单调递增时间戳
 *
 * @details 读 `sp804_base + 0x20 + TIMER_VALUE`（通道 1 的倒计数值）并
 *          取按位反，得到「自装载值 0xFFFFFFFF 起已走过的 tick 数」；
 *          与上次读数 `sp804_counter_last` 相减并按 `sp804_counter_mask`
 *          取模得上限增量，折算 (delta * sp804_counter_mult)
 *          >> sp804_counter_shift 后累加进 `sp804_time_stamp` 并返回。
 *          通道 1 被 `sp804_init()` 配成 32 位 + 周期 + 使能，因此
 *          会自然绕过 0xFFFFFFFF，取反后的读数随之回卷。
 *
 * @return 累加后的时间戳，单位完全由板级传入的 mult/shift 决定
 *         （按 `10^9 / 时钟频率` 配置时即纳秒），本文件不做换算；
 *         `sp804_init()` 之前为 0
 * @note 本函数带副作用：会更新 `sp804_counter_last` 与
 *       `sp804_time_stamp`，因此不是只读快照。
 * @note 增量先经 `sp804_counter_mask` 取模，两次调用之间计数器若绕过
 *       多圈，只计入掩码范围内的那一部分，长时间不轮询会丢时间。
 *       属代码现状，本批仅登记不改。
 * @note `sp804_counter_last` 复位为 0 的前提是通道 1 使能时即从
 *       0xFFFFFFFF 重新装载；`sp804_init()` 未读回 `TIMER_VALUE`
 *       加以确认。属代码现状，本批仅登记不改。
 */
uint64_t sp804_timestamp(void)
{
    uint64_t sp804_counter_now, sp804_counter_delta, offset;
    sp804_counter_now   = ~arch_readl((void *)(sp804_base + 0x20 + TIMER_VALUE));
    sp804_counter_delta = (sp804_counter_now - sp804_counter_last) & sp804_counter_mask;
    sp804_counter_last  = sp804_counter_now;
    offset              = (sp804_counter_delta * sp804_counter_mult) >> sp804_counter_shift;
    sp804_time_stamp += offset;
    return sp804_time_stamp;
}

/**
 * @brief SP804 通道 0 定时中断的处理入口
 *
 * @param[in] irq_no 中断号，未使用（`basic_irq_exec_handler()` 已按
 *                   `sp804_init()` 注册的号分发到此函数）
 * @param[in] regs 中断现场的寄存器上下文，未使用
 *
 * @details 顺序为：取 `sp804_timestamp()` 时间戳 → 首次进入时把窗口
 *          基准 `sp804_irq_tstamp` 置为当前值 → 入口时
 *          `sp804_irq_tcount` 已累到 256 则把时间戳增量右移 8 位写入
 *          `sp804_irq_delay`、清零窗口计数并重置基准 → 窗口计数与总
 *          计数各自自增 → 向 `TIMER_INTCLR` 写 1 清除通道 0 的中断。
 *          全程不停计数器、不重写 `TIMER_LOAD`，周期模式下由硬件
 *          自动重载下一个周期。
 *
 * @return 恒为 0，不向中断框架返回错误码
 * @note 窗口计数在判断之后才自增，故第 257 次中断时增量恰好覆盖 256
 *       个间隔，`>> 8` 的平均值是正确的（与 riscv/generic timer 驱动
 *       每 128 次少算一个间隔的情况不同）。
 * @note 用 `sp804_irq_tstamp == 0` 表示「窗口尚未建立」，与真实时间戳
 *       同为 0 的情形无法区分。属代码现状，本批仅登记不改。
 * @note 只清 `TIMER_INTCLR`，不检查 `TIMER_RIS`/`TIMER_MIS` 是否真的
 *       置位，也不区分中断来源是否为本定时器。
 */
int sp804_irqhndl(uint32_t irq_no, struct pt_regs *regs)
{
    uint64_t tstamp = sp804_timestamp();

    if (!sp804_irq_tstamp) {
        sp804_irq_tstamp = tstamp;
    }

    if (sp804_irq_tcount == 256) {
        sp804_irq_delay  = (tstamp - sp804_irq_tstamp) >> 8;
        sp804_irq_tcount = 0;
        sp804_irq_tstamp = tstamp;
    }

    sp804_irq_tcount++;
    sp804_irq_count++;

    arch_writel(1, (void *)(sp804_base + TIMER_INTCLR));

    return 0;
}

/**
 * @brief 初始化 SP804：通道 0 作周期事件源，通道 1 作自由运行计数源
 *
 * @param[in] usecs 通道 0 的周期，单位：微秒，按「1 tick = 1µs」的假设
 *                  原样写入 `TIMER_LOAD`
 * @param[in] base 定时器模块基址（通道 0 用 `base`，通道 1 用
 *                 `base + 0x20`）
 * @param[in] irq 通道 0 的中断号，交给 `basic_irq_register()` 注册
 * @param[in] counter_mask 通道 1 计数增量的有效位掩码，由板级提供
 * @param[in] counter_mult 通道 1 tick 折算时间的乘法因子，由板级提供
 * @param[in] counter_shift 通道 1 tick 折算时间的右移位数，由板级提供
 *
 * @details 先记录基址、中断号与三个换算参数，并把 `sp804_irq_count`、
 *          `sp804_irq_tcount`、`sp804_irq_tstamp`、`sp804_irq_delay`、
 *          `sp804_counter_last`、`sp804_time_stamp` 全部清零；注册
 *          `sp804_irqhndl()` 后配置通道 0：读 `TIMER_CTRL`、清
 *          `TIMER_CTRL_ENABLE`、置
 *          `TIMER_CTRL_32BIT | TIMER_CTRL_PERIODIC | TIMER_CTRL_IE`
 *          写回，再经 `sp804_change_period()` 写 `TIMER_LOAD`。
 *          随后配置通道 1：先写 `TIMER_CTRL = 0` 停计数器，装载值写
 *          0xFFFFFFFF，最后写
 *          `TIMER_CTRL_32BIT | TIMER_CTRL_PERIODIC | TIMER_CTRL_ENABLE`
 *          让它自由倒计数，通道 1 不置中断使能位。
 *
 * @return 恒为 0，不报告任何失败
 * @note 本函数结束时通道 0 的 ENABLE 为 0、通道 1 的 ENABLE 为 1：
 *       周期事件必须再由调用者执行 `sp804_enable()` 才会开始。
 *       属代码现状，本批仅登记不改。
 * @note 对 `base`、`irq`、`counter_mask/mult/shift` 均无校验；`usecs`
 *       与寄存器单位混用（见 `sp804_change_period()`）。通道 1 的
 *       通道偏移 `0x20` 与装载值 `0xFFFFFFFF` 都是字面量，缺少宏。
 *       属代码现状，本批仅登记不改。
 * @note `TIMER_CTRL_IE`（bit 5）只有 Versatile/Integrator 平台的定时器
 *       模块才解释为中断使能，真正的 SP804 中该位保留；`TIMER_RIS`、
 *       `TIMER_MIS`、`TIMER_BGLOAD` 三个已定义偏移本文件未使用。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int sp804_init(uint32_t usecs, uint32_t base, uint32_t irq, uint64_t counter_mask, uint64_t counter_mult, uint64_t counter_shift)
{
    uint32_t val;

    sp804_base          = base;

    sp804_counter_mask  = counter_mask;
    sp804_counter_shift = counter_shift;
    sp804_counter_mult  = counter_mult;
    sp804_counter_last  = 0;
    sp804_time_stamp    = 0;

    sp804_irq           = irq;
    sp804_irq_count     = 0;
    sp804_irq_tcount    = 0;
    sp804_irq_tstamp    = 0;
    sp804_irq_delay     = 0;

    /* Register interrupt handler */
    basic_irq_register(sp804_irq, &sp804_irqhndl);

    /* Setup Timer0 for generating irq */
    val = arch_readl((void *)(sp804_base + TIMER_CTRL));
    val &= ~TIMER_CTRL_ENABLE;
    val |= (TIMER_CTRL_32BIT | TIMER_CTRL_PERIODIC | TIMER_CTRL_IE);
    arch_writel(val, (void *)(sp804_base + TIMER_CTRL));
    sp804_change_period(usecs);

    /* Setup Timer1 for free running counter */
    arch_writel(0x0, (void *)(sp804_base + 0x20 + TIMER_CTRL));
    arch_writel(0xFFFFFFFF, (void *)(sp804_base + 0x20 + TIMER_LOAD));
    val = (TIMER_CTRL_32BIT | TIMER_CTRL_PERIODIC | TIMER_CTRL_ENABLE);
    arch_writel(val, (void *)(sp804_base + 0x20 + TIMER_CTRL));

    return 0;
}
