/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file i8254.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief i8254 可编程间隔定时器（PIT）模拟器
 *
 * @details 本源文件实现 i8253/i8254 PIT 的模拟，包含三个计数通道的
 *          模式换算、计数值锁存、状态锁存、I/O 端口读写以及通道 0
 *          经 IRQ 定时器向 guest 注入中断的逻辑。
 *
 * This work as largely been derived from Qemu hw/timer/i8254*
 * Copyright (c) 2003-2004 Fabrice Bellard
 */

#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#include <emu/i8254.h>
#include <libs/mathlib.h>

// #define DEBUG_PIT

/** @name 计数端口读写的字节/字访问状态（0 表示尚未设置）
 *  @{
 */
#define RW_STATE_LSB     1      /**< 只访问低字节 */
#define RW_STATE_MSB     2      /**< 只访问高字节 */
#define RW_STATE_WORD0   3      /**< 字访问的第一次（低字节） */
#define RW_STATE_WORD1   4      /**< 字访问的第二次（高字节） */
/** @} */

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "8253/8254 PIC Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      i8254_emulator_init
#define MODULE_EXIT      i8254_emulator_exit

/*
 * 内部函数的提前声明，完整注释见其定义处：
 * pit_irq_timer_update() 刷新通道 OUT 电平并安排下一次跳变中断。
 */
static void pit_irq_timer_update(pit_channel_state_t *s, int64_t current_time);

/**
 * @brief          获取通道 OUT 引脚在指定时刻的电平
 *
 * @param[in]      s            计数通道状态，提供计数值、装载时刻与工作方式
 * @param[in]      current_time 查询时刻，单位纳秒（虚拟定时器时间轴）
 *
 * @return         OUT 引脚电平，1 表示高电平、0 表示低电平
 *
 * @details        先把 current_time 相对 count_load_time 的差值换算成 PIT
 *                 时钟周期数 d，再按 mode 0~5 分别推导输出电平：模式 0 计满后
 *                 保持高电平，模式 1 在计满前保持高电平，模式 2（分频器）仅在
 *                 d 为计数值整数倍且非 0 的那一拍输出高电平，模式 3 在半个周期
 *                 （(count+1)/2）内输出高电平形成近似一半占空比的方波，模式 4/5
 *                 仅在 d 恰好等于计数值时输出高电平。
 *
 * @note           mode 为未定义值时按 default 分支走模式 0 的算法。
 */
int pit_get_out(pit_channel_state_t *s, int64_t current_time)
{
    uint64_t d;
    int      out;

    d = muldiv64(current_time - s->count_load_time, PIT_FREQ, 1000000000ul);

    switch (s->mode) {
        default:
        case 0:
            out = (d >= s->count);
            break;

        case 1:
            out = (d < s->count);
            break;

        case 2:
            if ((d % s->count) == 0 && d != 0) {
                out = 1;
            } else {
                out = 0;
            }

            break;

        case 3:
            out = (d % s->count) < ((s->count + 1) >> 1);
            break;

        case 4:
        case 5:
            out = (d == s->count);
            break;
    }

    return out;
}

/**
 * @brief          计算通道 OUT 引脚下一次跳变的时间戳
 *
 * @param[in]      s            计数通道状态，提供计数值、装载时刻与工作方式
 * @param[in]      current_time 计算的起点时间戳，单位纳秒（虚拟定时器时间轴）
 *
 * @return         下一次跳变的时间戳（纳秒）；若 OUT 引脚不再跳变则返回 -1
 *
 * @details        以 PIT 时钟周期数 d 表示 current_time 距装载时刻的进度，
 *                 按 mode 0~5 推出发生下一次跳变所需的周期数 next_time：
 *                 模式 0/1 计数未满时下一次跳变在计数结束、已计满则不再跳变；
 *                 模式 2 跳变位于每个计数周期的末尾及其后一拍；模式 3 在半个
 *                 周期与一个完整周期处交替跳变；模式 4/5 仅在计数结束及其后
 *                 一拍跳变，计满之后不再跳变。最后把周期数换算回纳秒并加上
 *                 装载时刻。
 *
 * @note           为避免单位换算的舍入误差使结果不晚于 current_time，返回前
 *                 会强制修正为 current_time + 1；原注释中的 "use a clock at
 *                 PIT_FREQ Hz" 说明这是临时方案。
 */
int64_t pit_get_next_transition_time(pit_channel_state_t *s, int64_t current_time)
{
    uint64_t d, next_time, base;
    int      period2;

    d = muldiv64(current_time - s->count_load_time, PIT_FREQ, 1000000000ul);

    switch (s->mode) {
        default:
        case 0:
        case 1:
            if (d < s->count) {
                next_time = s->count;
            } else {
                return -1;
            }

            break;

        case 2:
            base = (d / s->count) * s->count;

            if ((d - base) == 0 && d != 0) {
                next_time = base + s->count;
            } else {
                next_time = base + s->count + 1;
            }

            break;

        case 3:
            base    = (d / s->count) * s->count;
            period2 = ((s->count + 1) >> 1);

            if ((d - base) < period2) {
                next_time = base + period2;
            } else {
                next_time = base + s->count;
            }

            break;

        case 4:
        case 5:
            if (d < s->count) {
                next_time = s->count;
            } else if (d == s->count) {
                next_time = s->count + 1;
            } else {
                return -1;
            }

            break;
    }

    /* convert to timer units */
    next_time = s->count_load_time + muldiv64(next_time, 1000000000ul, PIT_FREQ);

    /* fix potential rounding problems */
    /* XXX: better solution: use a clock at PIT_FREQ Hz */
    if (next_time <= current_time) {
        next_time = current_time + 1;
    }

    return next_time;
}

/**
 * @brief          将三个计数通道恢复为上电默认状态
 *
 * @param[in,out]  pit  PIT 公共状态，其 channels[3] 全部被改写
 *
 * @details        逐通道设置工作方式 3（方波发生器）、门控 gate（通道 0/1 为
 *                 1，通道 2 为 0）、计数装载时刻为当前时间戳、计数值 0x10000
 *                 （即 16 位计数值 0 表示的 65536）。
 *
 * @note           仅通道 0 且其中断未被屏蔽时计算并记录 next_transition_time，
 *                 通道 1/2 的该字段保持不变；本函数不负责启动 IRQ 定时器。
 */
void pit_reset_common(pit_common_state_t *pit)
{
    pit_channel_state_t *s;
    int                  i;

    for (i = 0; i < 3; i++) {
        s                  = &pit->channels[i];
        s->mode            = 3;
        s->gate            = (i != 2);
        s->count_load_time = vmm_timer_timestamp();
        s->count           = 0x10000;

        if (i == 0 && !s->irq_disabled) {
            s->next_transition_time = pit_get_next_transition_time(s, s->count_load_time);
        }
    }
}

/**
 * @brief          读取通道当前的实时计数值
 *
 * @param[in]      s  计数通道状态，提供计数值、装载时刻与工作方式
 *
 * @return         按工作方式换算出的计数值（模式 0/1/4/5 已截为 16 位）
 *
 * @details        先把装载时刻到当前时间戳的间隔换算成 PIT 时钟周期数 d，
 *                 再按 mode 换算剩余计数：模式 0/1/4/5 为 count - d 的低 16 位；
 *                 模式 3（方波）每个周期递减两次，故为 count - (2*d % count)；
 *                 其余模式取 count - (d % count)。
 *
 * @note           代码内的 XXX 注释指出模式 3 在计数值为奇数时结果可能不准确；
 *                 本函数不考虑门控暂停计数的情况。
 */
static int pit_get_count(pit_channel_state_t *s)
{
    uint64_t d;
    int      counter;

    d = muldiv64(vmm_timer_timestamp() - s->count_load_time, PIT_FREQ, 1000000000UL);

    switch (s->mode) {
        case 0:
        case 1:
        case 4:
        case 5:
            counter = (s->count - d) & 0xffff;
            break;

        case 3:
            /* XXX: may be incorrect for odd counts */
            counter = s->count - ((2 * d) % s->count);
            break;

        default:
            counter = s->count - (d % s->count);
            break;
    }

    return counter;
}

#if 0
/* val must be 0 or 1 */
/**
 * @brief          更新 PIT 通道的 GATE 输入电平
 *
 * @details        按 sc->mode 分支处理：模式 0/4 仅在末尾记录新 GATE 值，
 *                 计数的暂停/恢复并未真正实现（原注释标为 XXX）；
 *                 模式 1/5 与 2/3 在 GATE 出现上升沿（sc->gate < val）时
 *                 以当前时间戳重建计数起点并刷新中断定时器，模式 2/3 同样
 *                 缺少计数暂停/恢复实现。无论哪种分支，最后都把 val 写回 sc->gate。
 *                 当前位于 #if 0 中未参与编译。
 *
 * @param[in]      s   PIT 公共状态指针（当前实现未使用）
 * @param[in,out]  sc  待更新 GATE 的通道状态指针
 * @param[in]      val 新的 GATE 电平，调用方约定只能为 0 或 1
 */
static void pit_set_channel_gate(pit_common_state_t *s, pit_channel_state_t *sc,
                                 int val)
{
    switch (sc->mode) {
    default:
    case 0:
    case 4:
        /* XXX: just disable/enable counting */
        break;

    case 1:
    case 5:
        if (sc->gate < val) {
            /* restart counting on rising edge */
            sc->count_load_time = vmm_timer_timestamp();
            pit_irq_timer_update(sc, sc->count_load_time);
        }

        break;

    case 2:
    case 3:
        if (sc->gate < val) {
            /* restart counting on rising edge */
            sc->count_load_time = vmm_timer_timestamp();
            pit_irq_timer_update(sc, sc->count_load_time);
        }

        /* XXX: disable/enable counting */
        break;
    }

    sc->gate = val;
}
#endif

/**
 * @brief          向通道装载新的计数值并刷新中断定时器
 *
 * @param[in,out]  s    计数通道状态，写入 count 与 count_load_time
 * @param[in]      val  装载的计数值；0 表示硬件约定的最大值，内部改写为 0x10000
 *
 * @details        以当前时间戳作为计数起点，把 val 记入 count，随后调用
 *                 pit_irq_timer_update() 重新计算 OUT 电平与下一次跳变。
 */
static inline void pit_load_count(pit_channel_state_t *s, int val)
{
    if (val == 0) {
        val = 0x10000;
    }

    s->count_load_time = vmm_timer_timestamp();
    s->count           = val;
    pit_irq_timer_update(s, s->count_load_time);
}

/**
 * @brief          锁存通道的当前计数值供后续读取
 *
 * @param[in,out]  s  计数通道状态；已锁存时不作任何修改，否则写入
 *                    latched_count 并把 count_latched 置为当前 rw_mode
 *
 * @note           锁存状态沿用 rw_mode 的取值（1/2/3/4），因此读取时能按
 *                 同样的低字节/高字节/字序列解锁；重复调用不会覆盖已有锁存值。
 */
static void pit_latch_count(pit_channel_state_t *s)
{
    if (!s->count_latched) {
        s->latched_count = pit_get_count(s);
        s->count_latched = s->rw_mode;
    }
}

/**
 * @brief          处理 guest 对 PIT I/O 端口（0x40~0x43）的写访问
 *
 * @param[in,out]  pit      PIT 公共状态，被写入命令/控制位或计数值
 * @param[in]      addr     端口偏移，低 2 位有效：0~2 为计数通道端口，3 为
 *                          命令/模式端口（写 0x43 读回命令亦走本函数）
 * @param[in]      src_mask 调用方传入的字节掩码，本函数未使用
 * @param[in]      val      写入值
 *
 * @return         恒为 VMM_OK
 *
 * @details        addr 为 3 时按命令字解析：val 的位 7:6 给出目标通道，为 3
 *                 表示读回命令——对位 (通道号+1)（即位 1~3 依次对应通道 0~2）
 *                 被置位的通道执行计数锁存（val 位 5 为 0 时）与状态锁存
 *                 （val 位 4 为 0 且尚未锁存时）；否则按访问方式 val 位 5:4
 *                 处理，0 表示仅锁存计数，非 0 时同时设置读写状态并把位 3:1
 *                 记为工作方式、位 0 记为 BCD 标志。
 *                 addr 为 0~2 时按该通道当前 write_state 决定本次写入的是低字节、
 *                 高字节还是字访问的低/高半部分，凑齐后调用 pit_load_count()。
 *
 * @note           状态锁存内容由 pit_get_out() 的当前电平（位 7）、rw_mode
 *                 （位 6:4）、mode（位 3:1）与 bcd（位 0）拼成，BCD 与空计数
 *                 未真实模拟；写入命令后代码内的 XXX 注释表明未立即刷新 IRQ
 *                 定时器。
 */
static int pit_ioport_write(pit_common_state_t *pit, uint32_t addr, uint32_t src_mask, uint32_t val)
{
    int                  channel, access;
    pit_channel_state_t *s;

    addr &= 3;

    if (addr == 3) {
        channel = val >> 6;

        if (channel == 3) {
            /* read back command */
            for (channel = 0; channel < 3; channel++) {
                s = &pit->channels[channel];

                if (val & (2 << channel)) {
                    if (!(val & 0x20)) {
                        pit_latch_count(s);
                    }

                    if (!(val & 0x10) && !s->status_latched) {
                        /* status latch */
                        /* XXX: add BCD and null count */
                        s->status         = (pit_get_out(s, vmm_timer_timestamp()) << 7) | (s->rw_mode << 4) | (s->mode << 1) | s->bcd;
                        s->status_latched = 1;
                    }
                }
            }
        } else {
            s      = &pit->channels[channel];
            access = (val >> 4) & 3;

            if (access == 0) {
                pit_latch_count(s);
            } else {
                s->rw_mode     = access;
                s->read_state  = access;
                s->write_state = access;

                s->mode        = (val >> 1) & 7;
                s->bcd         = val & 1;
                /* XXX: update irq timer ? */
            }
        }
    } else {
        s = &pit->channels[addr];

        switch (s->write_state) {
            default:
            case RW_STATE_LSB:
                pit_load_count(s, val);
                break;

            case RW_STATE_MSB:
                pit_load_count(s, val << 8);
                break;

            case RW_STATE_WORD0:
                s->write_latch = val;
                s->write_state = RW_STATE_WORD1;
                break;

            case RW_STATE_WORD1:
                pit_load_count(s, s->write_latch | (val << 8));
                s->write_state = RW_STATE_WORD0;
                break;
        }
    }

    return VMM_OK;
}

/**
 * @brief          处理 guest 对 PIT I/O 端口（0x40~0x43）的读访问
 *
 * @param[in,out]  pit   PIT 公共状态；读取会消费锁存标志并推进读写状态机
 * @param[in]      addr  端口偏移，仅取低 2 位，用作通道下标
 * @param[out]     dst   读出的 8 位字节值（锁存的状态或计数值）写回此处
 *
 * @return         恒为 VMM_OK
 *
 * @details        读取优先级为：状态锁存 > 计数锁存 > 实时计数。状态锁存一次
 *                 读取即清除；计数锁存按 rw_mode 记录的顺序先低字节后高字节，
 *                 字访问的首次读取把状态改为 RW_STATE_MSB 以便第二次读高字节；
 *                 无锁存时按 read_state 决定读实时计数的低字节还是高字节，并在
 *                 字访问的两个半字节间交替推进状态。
 *
 * @note           addr 只做了 & 3 掩码便直接作为 channels[] 下标，读到 0x43
 *                 命令端口（addr 为 3）时实际访问的是 channels[3]，越界于只有
 *                 3 个元素的通道数组；dst 为必填参数，函数不检查其是否为空。
 */
static uint64_t pit_ioport_read(pit_common_state_t *pit, uint32_t addr, uint32_t *dst)
{
    int                  ret, count;
    pit_channel_state_t *s;

    addr &= 3;
    s = &pit->channels[addr];

    if (s->status_latched) {
        s->status_latched = 0;
        ret               = s->status;
    } else if (s->count_latched) {
        switch (s->count_latched) {
            default:
            case RW_STATE_LSB:
                ret              = s->latched_count & 0xff;
                s->count_latched = 0;
                break;

            case RW_STATE_MSB:
                ret              = s->latched_count >> 8;
                s->count_latched = 0;
                break;

            case RW_STATE_WORD0:
                ret              = s->latched_count & 0xff;
                s->count_latched = RW_STATE_MSB;
                break;
        }
    } else {
        switch (s->read_state) {
            default:
            case RW_STATE_LSB:
                count = pit_get_count(s);
                ret   = count & 0xff;
                break;

            case RW_STATE_MSB:
                count = pit_get_count(s);
                ret   = (count >> 8) & 0xff;
                break;

            case RW_STATE_WORD0:
                count         = pit_get_count(s);
                ret           = count & 0xff;
                s->read_state = RW_STATE_WORD1;
                break;

            case RW_STATE_WORD1:
                count         = pit_get_count(s);
                ret           = (count >> 8) & 0xff;
                s->read_state = RW_STATE_WORD0;
                break;
        }
    }

    *dst = ret;

    return VMM_OK;
}

/**
 * @brief          按当前 OUT 电平注入通道中断并安排下一次跳变
 *
 * @param[in,out]  s            计数通道状态，写入 next_transition_time 并启停
 *                              其 IRQ 定时器
 * @param[in]      current_time 计算电平与跳变时刻的基准时间戳，单位纳秒
 *
 * @details        取得下一次跳变时刻与当前 OUT 电平后，用
 *                 vmm_device_emulate_emulate_irq() 把电平同步到 guest 的中断号
 *                 上，并把跳变时刻记入 next_transition_time；跳变时刻有效时
 *                 以（跳变时刻 - 计数装载时刻）为时长重启该通道的 IRQ 定时器，
 *                 否则停止定时器。
 *
 * @note           通道 irq_disabled 置位时直接返回，不改动电平与定时器；
 *                 DEBUG_PIT 打开时额外打印电平与下次中断的秒级延迟。
 */
static void pit_irq_timer_update(pit_channel_state_t *s, int64_t current_time)
{
    int64_t expire_time;
    int     irq_level;

    if (s->irq_disabled) {
        return;
    }

    expire_time = pit_get_next_transition_time(s, current_time);
    irq_level   = pit_get_out(s, current_time);
    vmm_device_emulate_emulate_irq(s->guest, s->irq, irq_level);
#ifdef DEBUG_PIT
    vmm_printf("irq_level=%d next_delay=%f\n", irq_level, (double)(expire_time - current_time) / 1000000000ull);
#endif
    s->next_transition_time = expire_time;

    if (expire_time != -1) {
        vmm_timer_event_stop(&s->irq_timer);
        vmm_timer_event_start(&s->irq_timer, (expire_time - s->count_load_time));
    } else {
        vmm_timer_event_stop(&s->irq_timer);
    }
}

/**
 * @brief          通道 IRQ 定时器的到期回调
 *
 * @param[in]      event  到期的定时器事件，其 private 指向对应的计数通道状态
 *
 * @details        以该通道记录的 next_transition_time 作为时间基准调用
 *                 pit_irq_timer_update()，重新评定 OUT 电平并顺延下一次中断。
 *
 * @note           由 probe 时为三个通道各自 INIT_TIMER_EVENT 绑定，回调内未
 *                 取得通道锁 channel_lock。
 */
static void pit_irq_timer(vmm_timer_event_t *event)
{
    pit_channel_state_t *s = event->private;

    pit_irq_timer_update(s, s->next_transition_time);
}

/**
 * @brief          复位 PIT 并重新启动通道 0 的中断定时器
 *
 * @param[in,out]  pit  PIT 公共状态，三个通道被恢复默认值，通道 0 的定时器被重启
 *
 * @details        先调用 pit_reset_common() 复位全部通道，再在通道 0 中断未被
 *                 屏蔽时停止其 IRQ 定时器并以复位后算出的 next_transition_time
 *                 为时长重新启动。
 *
 * @note           传给 vmm_timer_event_start() 的是复位时算出的跳变时刻（一个
 *                 绝对时间戳），而非相对延迟，与 pit_irq_timer_update() 中
 *                 减去 count_load_time 后得到的相对时长用法不一致。
 */
static void pit_reset(pit_common_state_t *pit)
{
    pit_channel_state_t *s;

    pit_reset_common(pit);

    s = &pit->channels[0];

    if (!s->irq_disabled) {
        vmm_timer_event_stop(&s->irq_timer);
        vmm_timer_event_start(&s->irq_timer, s->next_transition_time);
    }
}

#if 0
/**
 * @brief          开启或屏蔽通道 0 的 PIT 中断输出
 *
 * @details        供 HPET 遗留模式使用（原注释：HPET 处于 legacy mode 时需屏蔽
 *                 被忽略的 timer IRQ，退出 legacy mode 再恢复）：enable 非 0 时
 *                 清除 s->irq_disabled 并按当前时间戳刷新中断定时器；否则置位
 *                 irq_disabled 并停止该通道的 irq_timer。只作用于 channels[0]。
 *                 当前位于 #if 0 中未参与编译，且函数体引用了不存在的标识符
 *                 opaque（与形参列表矛盾），启用后会编译失败。
 *
 * @param[in]      pit    PIT 公共状态指针（未被读取，实际使用的是局部同名变量）
 * @param[in]      n      通道号（当前实现未使用，固定操作 channels[0]）
 * @param[in]      enable 非 0 恢复中断，0 屏蔽中断
 */
static void pit_irq_control(pit_common_state_t *pit, int n, int enable)
{
    pit_common_state_t *pit = opaque;
    pit_channel_state_t *s = &pit->channels[0];

    if (enable) {
        s->irq_disabled = 0;
        pit_irq_timer_update(s, vmm_timer_timestamp());
    } else {
        s->irq_disabled = 1;
        vmm_timer_event_stop(&s->irq_timer);
    }
}
#endif

/**
 * @brief          模拟设备复位回调
 *
 * @param[in]      edev  待复位的模拟设备，其 private 指向 PIT 公共状态
 *
 * @return         恒为 VMM_OK
 */
static int i8254_emulator_reset(vmm_emulate_device_t *edev)
{
    pit_common_state_t *s = edev->private;

    pit_reset(s);

    return VMM_OK;
}

/**
 * @brief          8 位端口读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[out]     dst    读取成功时回填的低 8 位结果
 *
 * @return         透传 pit_ioport_read() 的返回值（恒为 VMM_OK）
 *
 * @note           pit_ioport_read() 返回的是 64 位，此处按 int 接收，仅在其
 *                 为 0（成功）时才写出 dst。
 */
static int i8254_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pit_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          16 位端口读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[out]     dst    读取成功时回填的低 16 位结果
 *
 * @return         透传 pit_ioport_read() 的返回值（恒为 VMM_OK）
 *
 * @note           pit_ioport_read() 每次只产出一个字节，因此 16 位读到的
 *                 实际仍是单字节内容（高 8 位恒为 0）。
 */
static int i8254_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pit_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          32 位端口读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[out]     dst    读取到的端口值（单字节内容）写回此处
 *
 * @return         透传 pit_ioport_read() 的返回值（恒为 VMM_OK）
 *
 * @details        直接把 32 位读请求转发给 pit_ioport_read()，由其决定返回锁存
 *                 状态、锁存计数还是实时计数的高低字节。
 */
static int i8254_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pit_ioport_read(edev->private, offset, dst);
}

/**
 * @brief          8 位端口写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[in]      src    待写入的字节值
 *
 * @return         透传 pit_ioport_write() 的返回值（恒为 VMM_OK）
 */
static int i8254_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pit_ioport_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          16 位端口写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[in]      src    待写入的 16 位值
 *
 * @return         透传 pit_ioport_write() 的返回值（恒为 VMM_OK）
 */
static int i8254_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pit_ioport_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          32 位端口写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 PIT 公共状态
 * @param[in]      offset 端口偏移（0~3 对应 0x40~0x43）
 * @param[in]      src    待写入的全字值
 *
 * @return         透传 pit_ioport_write() 的返回值（恒为 VMM_OK）
 *
 * @note           传入的写掩码为 0x00000000，与 8/16 位回调的取值不一致，
 *                 但 pit_ioport_write() 并不使用该掩码。
 */
static int i8254_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pit_ioport_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          模拟设备移除回调
 *
 * @param[in]      edev  待移除的模拟设备，其 private 指向 PIT 公共状态
 *
 * @return         恒为 VMM_OK
 *
 * @note           仅释放状态结构，未停止三个通道的 IRQ 定时器，定时器再次
 *                 到期将访问已释放内存。
 */
static int i8254_emulator_remove(vmm_emulate_device_t *edev)
{
    struct pit_common_state_t *s = edev->private;

    vmm_free(s);

    return VMM_OK;
}

/**
 * @brief          设备树匹配成功时的探测回调
 *
 * @param[in]      guest  该模拟设备所属的虚拟机，记入三个通道供后续注入中断
 * @param[in,out]  edev   模拟设备实例；成功时把 PIT 公共状态写入其 private
 * @param[in]      eid    匹配到的设备树节点 id，本函数未使用
 *
 * @return         VMM_OK 表示探测并初始化成功；VMM_ERR_NOMEM 表示状态内存分配
 *                 失败；其余值为设备树中断号读取失败的错误码
 *
 * @details        分配并清零 PIT 公共状态，从 guest 设备树节点的 interrupts
 *                 属性取第 0 个元素作为通道 0 的中断号，为三个通道初始化自旋锁
 *                 与 IRQ 定时器事件（回调 pit_irq_timer，私有数据为各自通道
 *                 状态），绑定 guest 指针后把状态挂到 edev->private。
 *
 * @note           只有通道 0 的 irq 被赋值，通道 1/2 的 irq 保持 0（即可被
 *                 当作中断号 0 注入）；失败路径统一由 vmm_free() 释放状态，
 *                 不会遗留半个初始化。
 */
static int i8254_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    pit_common_state_t *s;

    s = vmm_zalloc(sizeof(pit_common_state_t));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto i8254_emulator_probe_done;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->channels[0].irq, 0);

    if (rc) {
        goto i8254_emulator_probe_freestate_fail;
    }

    INIT_SPIN_LOCK(&s->channels[0].channel_lock);
    INIT_SPIN_LOCK(&s->channels[1].channel_lock);
    INIT_SPIN_LOCK(&s->channels[2].channel_lock);

    INIT_TIMER_EVENT(&s->channels[0].irq_timer, pit_irq_timer, &s->channels[0]);
    INIT_TIMER_EVENT(&s->channels[1].irq_timer, pit_irq_timer, &s->channels[1]);
    INIT_TIMER_EVENT(&s->channels[2].irq_timer, pit_irq_timer, &s->channels[2]);

    s->channels[0].guest = guest;
    s->channels[1].guest = guest;
    s->channels[2].guest = guest;

    edev->private        = s;

    goto i8254_emulator_probe_done;

i8254_emulator_probe_freestate_fail:
    vmm_free(s);

i8254_emulator_probe_done:
    return rc;
}

/** 设备树匹配表：兼容 "i8253,i8254" 的 pit 类型节点 */
static struct vmm_device_tree_nodeid i8254_emulator_emuid_table[] = {
    {
     .type       = "pit",
     .compatible = "i8253,i8254",
     },
    {/* end of list */                  },
};

/** i8254 PIT 模拟器实例，注册后由设备树匹配触发探测 */
static vmm_emulator_t i8254_emulator = {
    .name        = "i8254",
    .match_table = i8254_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = i8254_emulator_probe,
    .read8       = i8254_emulator_read8,
    .write8      = i8254_emulator_write8,
    .read16      = i8254_emulator_read16,
    .write16     = i8254_emulator_write16,
    .read32      = i8254_emulator_read32,
    .write32     = i8254_emulator_write32,
    .reset       = i8254_emulator_reset,
    .remove      = i8254_emulator_remove,
};

/**
 * @brief          模块初始化入口，注册 i8254 模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator() 的返回值，
 *                 VMM_OK 表示注册成功
 */
static int __init i8254_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&i8254_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit i8254_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&i8254_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
