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
 * @file goldfish_rtc.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Google Goldfish RTC 模拟器
 * @details 本源文件实现 Google Goldfish 虚拟平台 RTC 设备：以纳秒为
 *          单位维护虚拟时钟（tick_offset 基准 + 宿主定时器时间戳差值），
 *          支持闹钟定时与电平中断输出。
 *
 * 更多 Goldfish 虚拟平台细节参见：
 * https://android.googlesource.com/platform/external/qemu/+/master/docs/GOLDFISH-VIRTUAL-HARDWARE.TXT
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_timer.h>
#include <vmm_wall_clock.h>

#define MODULE_DESC         "Goldfish RTC Emulator"
#define MODULE_AUTHOR       "Anup Patel"
#define MODULE_LICENSE      "GPL"
#define MODULE_IPRIORITY    0
#define MODULE_INIT         goldfish_rtc_emulator_init
#define MODULE_EXIT         goldfish_rtc_emulator_exit

/** @name Goldfish RTC 寄存器偏移（相对设备基址）
 * @{
 */
#define RTC_TIME_LOW        0x00 /**< 当前时间低 32 位（纳秒）（读写） */
#define RTC_TIME_HIGH       0x04 /**< 当前时间高 32 位（纳秒）（读写） */
#define RTC_ALARM_LOW       0x08 /**< 闹钟时刻低 32 位（纳秒）（读写，写低 32 位时装载闹钟） */
#define RTC_ALARM_HIGH      0x0c /**< 闹钟时刻高 32 位（纳秒）（读写） */
#define RTC_IRQ_ENABLED     0x10 /**< 中断使能位（读写，仅最低 1 位有效） */
#define RTC_CLEAR_ALARM     0x14 /**< 写任意值停止当前闹钟（只写） */
#define RTC_ALARM_STATUS    0x18 /**< 闹钟是否在运行（只读） */
#define RTC_CLEAR_INTERRUPT 0x1c /**< 写任意值清除挂起中断（只写） */
/** @} */

/**
 * @brief Goldfish RTC 模拟器运行状态
 *
 * @details 虚拟时间 = tick_offset +（当前宿主时间戳 - tick_tstamp），
 *          单位纳秒；所有字段由 s->lock 保护。
 */
struct goldfish_rtc_state {
    struct vmm_guest *guest;         /**< 所属客户机（Guest）实例 */
    vmm_timer_event_t event;         /**< 闹钟到期定时器事件 */
    vmm_spinlock_t    lock;          /**< 保护本结构的自旋锁 */
    uint32_t          irq;           /**< 向 guest 输出的中断号（来自设备树 interrupts 属性） */
    uint64_t          tick_offset;   /**< 虚拟时间基准（自 1970 年起的纳秒数） */
    uint64_t          tick_tstamp;   /**< 记录基准时的宿主定时器时间戳（纳秒） */
    uint64_t          alarm_next;    /**< 下一次闹钟到期的虚拟时间（纳秒） */
    uint32_t          alarm_running; /**< 闹钟是否正在运行（映射到 ALARM_STATUS） */
    uint32_t          irq_pending;   /**< 中断是否挂起（到期置 1，客户机清除置 0） */
    uint32_t          irq_enabled;   /**< 客户机是否使能中断（仅最低 1 位有效） */
};

/**
 * @brief          按挂起与使能状态刷新 guest 中断线电平
 *
 * @details        当中断挂起且已使能时向 guest 拉高中断线，否则拉低。
 *
 * @param[in]      s  RTC 状态（调用方须持有 s->lock）
 *
 * @note           必须在持有 s->lock 的情况下调用
 */
static void goldfish_rtc_update(struct goldfish_rtc_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, (s->irq_pending & s->irq_enabled) ? 1 : 0);
}

/**
 * @brief          闹钟定时器事件到期回调
 *
 * @details        闹钟到期：清除运行标志、置中断挂起，并刷新中断线
 *                 电平。
 *
 * @param[in]      event  到期的定时器事件，其 private 字段为本模块
 *                        的 goldfish_rtc_state 指针
 */
static void goldfish_rtc_timer_event(vmm_timer_event_t *event)
{
    struct goldfish_rtc_state *s = event->private;

    vmm_spin_lock(&s->lock);

    s->alarm_running = 0;
    s->irq_pending   = 1;
    goldfish_rtc_update(s);

    vmm_spin_unlock(&s->lock);
}

/**
 * @brief          读取 guest 视角的 RTC 当前计数
 *
 * @details        返回 tick_offset 加上自记录基准以来宿主定时器经过的
 *                 时间，即虚拟纳秒时间。
 *
 * @param[in]      s  RTC 状态（调用方须持有 s->lock）
 *
 * @return         当前虚拟时间，单位纳秒
 *
 * @note           必须在持有 s->lock 的情况下调用
 */
static uint64_t goldfish_rtc_get_count(struct goldfish_rtc_state *s)
{
    return s->tick_offset + (vmm_timer_timestamp() - s->tick_tstamp);
}

/**
 * @brief          停止并清除当前闹钟
 *
 * @details        停止定时器事件并清除闹钟运行标志（不清除挂起中断）。
 *
 * @param[in,out]  s  RTC 状态（调用方须持有 s->lock）
 *
 * @note           必须在持有 s->lock 的情况下调用
 */
static void goldfish_rtc_clear_alarm(struct goldfish_rtc_state *s)
{
    vmm_timer_event_stop(&s->event);
    s->alarm_running = 0;
}

/**
 * @brief          按 alarm_next 装载闹钟
 *
 * @details        若闹钟时刻已不晚于当前虚拟时间：立即清除闹钟并置
 *                 中断挂起、刷新中断线；否则置运行标志并启动定时器，
 *                 延时为闹钟与当前时间之差（纳秒）。
 *
 * @param[in,out]  s  RTC 状态（调用方须持有 s->lock）
 *
 * @note           必须在持有 s->lock 的情况下调用
 */
static void goldfish_rtc_set_alarm(struct goldfish_rtc_state *s)
{
    uint64_t now   = goldfish_rtc_get_count(s);
    uint64_t event = s->alarm_next;

    if (event <= now) {
        goldfish_rtc_clear_alarm(s);
        s->irq_pending = 1;
        goldfish_rtc_update(s);
    } else {
        s->alarm_running = 1;
        vmm_timer_event_start(&s->event, event - now);
    }
}

/**
 * @brief          MMIO 读入口
 *
 * @details        加锁后按偏移返回：TIME_LOW/TIME_HIGH 为当前虚拟时间
 *                 的低/高 32 位；ALARM_LOW/ALARM_HIGH 为闹钟时刻的低/
 *                 高 32 位；IRQ_ENABLED 为中断使能位；ALARM_STATUS 为
 *                 闹钟运行标志。CLEAR_ALARM 与 CLEAR_INTERRUPT 为只写
 *                 寄存器，读它们落入 default 返回错误。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 RTC 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    成功时存放读到的值
 * @param[in]      size   访问宽度（当前实现未使用，一律按 32 位返回）
 *
 * @return         成功返回 VMM_OK；偏移非法返回 VMM_ERR_INVALID
 */
static int goldfish_rtc_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    int                        rc = VMM_OK;
    struct goldfish_rtc_state *s  = edev->private;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case RTC_TIME_LOW:
            *dst = (uint32_t)goldfish_rtc_get_count(s);
            break;

        case RTC_TIME_HIGH:
            *dst = (uint32_t)(goldfish_rtc_get_count(s) >> 32);
            break;

        case RTC_ALARM_LOW:
            *dst = (uint32_t)s->alarm_next;
            break;

        case RTC_ALARM_HIGH:
            *dst = (uint32_t)(s->alarm_next >> 32);
            break;

        case RTC_IRQ_ENABLED:
            *dst = s->irq_enabled;
            break;

        case RTC_ALARM_STATUS:
            *dst = s->alarm_running;
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          MMIO 写入口
 *
 * @details        加锁后按偏移处理，合并方式为
 *                 新值 =（旧值 & src_mask）| src，即 src_mask 标记
 *                 本次写入需保留的旧值位：
 *                 - TIME_LOW/TIME_HIGH：更新 tick_offset 对应 32 位并
 *                   重置 tick_tstamp（时间被改写，中断线状态不变）；
 *                 - ALARM_LOW：更新闹钟低 32 位并调用 set_alarm 装载；
 *                 - ALARM_HIGH：仅更新闹钟高 32 位，不重新装载；
 *                 - IRQ_ENABLED：更新使能位（仅保留最低 1 位）并刷新
 *                   中断线；
 *                 - CLEAR_ALARM：停止闹钟；
 *                 - CLEAR_INTERRUPT：清除挂起并刷新中断线。
 *                 其余偏移返回错误。
 *
 * @param[in]      edev     模拟器设备实例（private 字段为 RTC 状态）
 * @param[in]      offset   寄存器字节偏移
 * @param[in]      src_mask 旧值保留掩码（置 1 的位保留旧值）
 * @param[in]      src      写入值（仅置位对应新值位）
 * @param[in]      size     访问宽度（当前实现未使用，一律按 32 位处理）
 *
 * @return         成功返回 VMM_OK；偏移非法返回 VMM_ERR_INVALID
 */
static int goldfish_rtc_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src_mask, uint32_t src, uint32_t size)
{
    uint32_t                   val;
    int                        rc = VMM_OK;
    struct goldfish_rtc_state *s  = edev->private;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case RTC_TIME_LOW:
            val = (uint32_t)s->tick_offset;
            val &= src_mask;
            val |= src;
            s->tick_offset &= (0xffffffffULL << 32);
            s->tick_offset |= ((uint64_t)val);
            s->tick_tstamp = vmm_timer_timestamp();
            break;

        case RTC_TIME_HIGH:
            val = (uint32_t)(s->tick_offset >> 32);
            val &= src_mask;
            val |= src;
            s->tick_offset &= 0xffffffffULL;
            s->tick_offset |= (((uint64_t)val) << 32);
            s->tick_tstamp = vmm_timer_timestamp();
            break;

        case RTC_ALARM_LOW:
            val = (uint32_t)s->alarm_next;
            val &= src_mask;
            val |= src;
            s->alarm_next &= (0xffffffffULL << 32);
            s->alarm_next |= ((uint64_t)val);
            goldfish_rtc_set_alarm(s);
            break;

        case RTC_ALARM_HIGH:
            val = (uint32_t)(s->alarm_next >> 32);
            val &= src_mask;
            val |= src;
            s->alarm_next &= 0xffffffffULL;
            s->alarm_next |= (((uint64_t)val) << 32);
            break;

        case RTC_IRQ_ENABLED:
            s->irq_enabled = ((s->irq_enabled & src_mask) | src) & 0x1;
            goldfish_rtc_update(s);
            break;

        case RTC_CLEAR_ALARM:
            goldfish_rtc_clear_alarm(s);
            break;

        case RTC_CLEAR_INTERRUPT:
            s->irq_pending = 0;
            goldfish_rtc_update(s);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          复位 RTC 设备
 *
 * @details        读取宿主壁钟（其秒字段已叠加时区向西偏移分钟数），
 *                 减去 tz_minutes_greenwich 换算的秒数以还原 UTC 时间，
 *                 换算为纳秒存入 tick_offset 并刷新 tick_tstamp；清空
 *                 闹钟（alarm_next 归到当前时间、运行标志清零）与中断
 *                 状态；最后停止定时器事件并刷新中断线。壁钟读取失败
 *                 时保持原状态直接返回错误。
 *
 * @param[in,out]  edev 模拟器设备实例（private 字段为 RTC 状态）
 *
 * @return         成功返回 VMM_OK；vmm_wall_clock_get_timeofday() 失败
 *                 时返回其错误码
 */
static int goldfish_rtc_emulator_reset(vmm_emulate_device_t *edev)
{
    struct goldfish_rtc_state *s = edev->private;
    vmm_time_value_t           tv;
    vmm_timezone_t             tz;
    int                        rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    if ((rc = vmm_wall_clock_get_timeofday(&tv, &tz))) {
        goto goldfish_rtc_emulator_reset_done;
    }

    s->tick_offset = (uint64_t)(tv.tv_sec - (tz.tz_minutes_greenwich * 60));
    s->tick_offset *= 1000000000ULL;
    s->tick_offset += (uint64_t)tv.tv_nsec;
    s->tick_tstamp   = vmm_timer_timestamp();

    s->alarm_next    = s->tick_offset;
    s->alarm_running = 0;
    s->irq_pending   = 0;
    s->irq_enabled   = 0;

    vmm_timer_event_stop(&s->event);

    goldfish_rtc_update(s);

goldfish_rtc_emulator_reset_done:

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          探测并初始化 Goldfish RTC 设备
 *
 * @details        分配并清零 RTC 状态，记录 guest、初始化自旋锁；从
 *                 设备树 "interrupts" 属性读取第 0 个中断号存入
 *                 s->irq；初始化闹钟定时器事件并把状态挂到
 *                 edev->private。读取中断号失败时释放状态。
 *
 * @param[in]      guest 客户机实例
 * @param[in,out]  edev  模拟器设备实例；成功时 private 字段被设置
 * @param[in]      eid   匹配到的设备树节点标识（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；内存分配失败返回 VMM_ERR_FAIL；
 *                 设备树缺少 interrupts 属性时返回其读取错误码
 */
static int goldfish_rtc_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                        rc = VMM_OK;
    struct goldfish_rtc_state *s;

    s = vmm_zalloc(sizeof(struct goldfish_rtc_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto goldfish_rtc_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        goto goldfish_rtc_emulator_probe_freestate_fail;
    }

    INIT_TIMER_EVENT(&s->event, &goldfish_rtc_timer_event, s);

    edev->private = s;

    goto goldfish_rtc_emulator_probe_done;

goldfish_rtc_emulator_probe_freestate_fail:
    vmm_free(s);
goldfish_rtc_emulator_probe_done:
    return rc;
}

/**
 * @brief          移除 RTC 设备并释放状态
 *
 * @details        停止闹钟定时器事件，释放状态并将 edev->private 置空。
 *
 * @param[in,out]  edev 模拟器设备实例
 *
 * @return         成功返回 VMM_OK；private 状态为空返回
 *                 VMM_ERR_INVALID
 */
static int goldfish_rtc_emulator_remove(vmm_emulate_device_t *edev)
{
    struct goldfish_rtc_state *s = edev->private;

    if (!s) {
        return VMM_ERR_INVALID;
    }

    vmm_timer_event_stop(&s->event);
    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid goldfish_rtc_emuid_table[] = {
    {
     .type       = "rtc",
     .compatible = "google,goldfish-rtc",
     .data       = NULL,
     },
    {/* end of list */},
};

VMM_DECLARE_EMULATOR_SIMPLE(
    goldfish_rtc_emulator, "goldfish_rtc_emulator", goldfish_rtc_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, goldfish_rtc_emulator_probe,
    goldfish_rtc_emulator_remove, goldfish_rtc_emulator_reset, NULL, goldfish_rtc_emulator_read, goldfish_rtc_emulator_write);

/**
 * @brief          模块初始化：注册 Goldfish RTC 模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator() 的结果，
 *                 成功为 VMM_OK
 */
static int __init goldfish_rtc_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&goldfish_rtc_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit goldfish_rtc_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&goldfish_rtc_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
