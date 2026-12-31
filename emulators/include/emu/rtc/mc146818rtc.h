/**
 * @file emulators/include/emu/rtc/mc146818rtc.h
 * @brief 中文简要说明
 */
#ifndef MC146818RTC_H
#define MC146818RTC_H

/**
 * @file           mc146818rtc.h
 * @brief          MC146818（CMOS）实时时钟模拟器的状态定义
 * @details        声明 cmos_rtc_state 结构（CMOS RAM 内容、虚拟时间基准与
 *                 周期/更新两类定时器）以及供 x86 平台回填 CMOS 的弱符号接口。
 */

#include <vmm_timer.h>
#include "emu/rtc/mc146818rtc_regs.h"

/** @brief CMOS/RTC 模拟器状态（前向声明） */
struct cmos_rtc_state;
typedef struct cmos_rtc_state cmos_rtc_state_t;

/**
 * @brief          MC146818 CMOS/RTC 模拟器的完整状态
 *
 * @details        guest 时刻由 base_rtc 换算的纪元秒加上运行时长并对齐
 *                 offset 修正得到；periodic_timer 与 update_timer 分别驱动
 *                 周期中断与每 1/128 秒的寄存器更新中断。
 */
struct cmos_rtc_state {
    uint8_t             cmos_data[128]; /**< CMOS RAM 内容，含时间/报警寄存器与用户 RAM */
    uint8_t             cmos_index; /**< 当前被地址端口选中的 CMOS 偏移（写入时按 0x7f 掩码） */
    int32_t             base_year; /**< 年份基准（与两位年、世纪字合成 tm_year） */
    uint64_t            base_rtc; /**< 上次设置时间时的纪元秒基准 */
    uint64_t            last_update; /**< base_rtc 对应的虚拟时钟时间戳（纳秒） */
    int64_t             offset; /**< 相对真实时钟的累计偏移（纳秒） */
    uint32_t            irq; /**< RTC 连接的中断号 */
    int                 it_shift; /**< QEMU 遗留字段，本实现未使用 */
    /* periodic timer */
    vmm_timer_event_t   periodic_timer; /**< 周期中断定时器事件 */
    int64_t             next_periodic_time; /**< 下一次周期中断的绝对时间戳（纳秒） */
    /* update-ended timer */
    vmm_timer_event_t   update_timer; /**< 更新结束/报警中断定时器事件 */
    uint64_t            next_alarm_time; /**< 下一次报警匹配的时间（相对基准的纳秒数） */
    uint16_t            irq_reinject_on_ack_count; /**< QEMU 遗留字段，本实现未使用 */
    uint32_t            period; /**< 历史保留字段，本实现未使用 */
    struct vmm_guest   *guest; /**< 所属游客实例 */
    struct vmm_spinlock lock; /**< 保护 CMOS 访问与定时器更新状态 */
    uint8_t (*rtc_cmos_read)(struct cmos_rtc_state *state, uint32_t offset); /**< 按偏移读一个 CMOS 字节 */
    int (*rtc_cmos_write)(struct cmos_rtc_state *state, uint32_t offset, uint8_t value); /**< 按偏移写一个 CMOS 字节 */
};

/**
 * @brief          把当前 RTC 时间回填到平台 CMOS（架构可选实现）
 *
 * @details        弱符号，默认无实现；x86 架构提供版本，用于在游客读取
 *                 CMOS 前同步 BIOS 相关字段。
 *
 */
extern void __weak arch_guest_set_cmos(struct vmm_guest *guest, struct cmos_rtc_state *s);

#endif /* !MC146818RTC_H */
