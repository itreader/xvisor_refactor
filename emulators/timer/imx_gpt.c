/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @brief i.MX GPT 通用定时器模拟器
 *
 * @details 以软件方式模拟 NXP i.MX6 的 GPT 定时器（控制寄存器 CR、预分频
 *          寄存器 PR、状态寄存器 SR、中断屏蔽寄存器 IR、三个输出比较寄存器
 *          OC1~OC3 与计数寄存器 CNT），基于宿主定时器时间轴推导计数值，
 *          并在输出比较匹配时向 guest 注入中断。
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC        "i.MX GPT emulator"
#define MODULE_AUTHOR      "Jimmy Durand Wesolowski"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   0
#define MODULE_INIT        imx_gpt_emulator_init
#define MODULE_EXIT        imx_gpt_emulator_exit

/** @name GPT 寄存器偏移及位域定义
 *  @{
 */
#define GPT_CR             0               /**< 控制寄存器偏移 */
#define GPT_CR_SW          (1 << 15)       /**< 软件复位位：复位计数器并重新装载各通道 */
#define GPT_CR_FRR         (1 << 9)        /**< 翻转标志位：清零时 OC1 匹配会使计数器清零重启，置位时计数器按自然回绕继续 */
#define GPT_CR_CLKSRC_MASK (7 << 6)        /**< 时钟源选择位域（本实现不模拟时钟源切换） */
#define GPT_CR_STOPEN      (1 << 5)        /**< STOP 模式下调试继续运行使能位 */
#define GPT_CR_WAITEN      (1 << 3)        /**< WAIT 模式下调试继续运行使能位 */
#define GPT_CR_DBGEN       (1 << 2)        /**< DEBUG 模式下调试继续运行使能位 */
#define GPT_CR_ENMOD       (1 << 1)        /**< 使能模式位：置位时使能后从 0 开始计数 */
#define GPT_CR_EN          (1 << 0)        /**< 计数器使能位 */
#define GPT_PR             0x4             /**< 预分频寄存器偏移 */
#define GPT_PR_MASK        0xFFF           /**< 预分频值有效位掩码（低 12 位） */
#define GPT_SR             0x8             /**< 状态寄存器偏移 */
#define GPT_SR_MASK        0x3F            /**< 状态位有效掩码（低 6 位，写 1 清除） */
#define GPT_IR             0xC             /**< 中断屏蔽寄存器偏移 */
#define GPT_IR_ROVIE       (1 << 5)        /**< 计数溢出中断使能位（本实现不支持） */
#define GPT_IR_MASK        0x3F            /**< 中断屏蔽有效掩码（低 6 位） */
#define GPT_OC1            0x10            /**< 输出比较寄存器 1 偏移 */
#define GPT_OC2            0x14            /**< 输出比较寄存器 2 偏移 */
#define GPT_OC3            0x18            /**< 输出比较寄存器 3 偏移 */
#define GPT_CNT            0x24            /**< 计数寄存器偏移（只读，由时间差推导） */
/** @} */

/** @brief 计算静态数组元素个数 */
#define ARRAY_SIZE(arr)    (sizeof(arr) / sizeof((arr)[0]))

/**
 * @brief i.MX GPT 定时器设备状态
 */
struct gpt_t {
    struct vmm_guest *guest;          /**< 所属客户机 */
    /** OCR1、OCR2、OCR3 三个通道对应的宿主定时器事件 */
    vmm_timer_event_t event[3];
    /** 注入 guest 的中断号 */
    uint32_t          irq;

    uint32_t control;                 /**< 控制寄存器 GPT_CR 当前值 */
    uint32_t output_compare[3];       /**< 三个输出比较寄存器 OC1~OC3 当前值 */
    uint32_t prescaler;               /**< 预分频寄存器 GPT_PR 当前值 */
    uint32_t freq;                    /**< 每个计数 tick 对应的纳秒数（1e9 / 时钟频率） */
    uint32_t status;                  /**< 状态寄存器 GPT_SR 当前值 */

    /** 计数基准：guest 使能计数器时的 Xvisor 时间戳偏移 */
    uint64_t offset;

    /** 中断屏蔽寄存器 GPT_IR 当前值（各通道中断使能位） */
    uint32_t irq_ena;

    /** 计数器停止（禁用）时刻冻结的计数值 */
    uint32_t freeze;

    /** 保护各寄存器读写的读写锁 */
    vmm_rwlock_t lock;
};

/**
 * @brief 获取 GPT 计数器的当前计数值
 * @param gpt GPT 设备状态指针
 * @return 计数器使能时返回自基准时刻起经过的 tick 数；计数器停止且为
 *         使能模式（ENMOD 置位）时返回 0；计数器停止且非使能模式时返回
 *         冻结值 freeze
 *
 * @details 使能状态下按 (宿主时间戳 - offset) / freq 换算 tick 数，
 *          freq 为每 tick 的纳秒数。
 */
static uint32_t imx_gpt_cnt(struct gpt_t *gpt)
{

    if (likely(!(gpt->control & GPT_CR_EN))) {
        if (gpt->control & GPT_CR_ENMOD) {
            return 0;
        } else {
            return gpt->freeze;
        }
    }

    return (uint32_t)udiv64(vmm_timer_timestamp() - gpt->offset, gpt->freq);
}

/**
 * @brief 将 GPT 各寄存器恢复为默认初始状态
 * @param gpt GPT 设备状态指针
 *
 * @details 三个输出比较寄存器置为 0xFFFFFFFF；控制寄存器仅保留
 *          EN、ENMOD、STOPEN、WAITEN、DBGEN 位，其余位清零；预分频、
 *          状态与中断屏蔽寄存器清零；计数基准 offset 重置为当前宿主
 *          时间戳。
 * @note    调用者需自行持有 gpt->lock 写锁。
 */
static void _imx_gpt_reset(struct gpt_t *gpt)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(gpt->output_compare); ++i) {
        gpt->output_compare[i] = 0xFFFFFFFF;
    }

    gpt->control &= GPT_CR_EN | GPT_CR_ENMOD | GPT_CR_STOPEN | GPT_CR_WAITEN | GPT_CR_DBGEN;
    gpt->prescaler = 0;
    gpt->status    = 0;
    gpt->irq_ena   = 0;
    gpt->offset    = vmm_timer_timestamp();
}

/**
 * @brief 处理 guest 对 GPT 寄存器区域的读访问
 * @param edev   被仿真的设备实例，其 private 指向 GPT 设备状态
 * @param offset 设备区域内的字节偏移（按 4 字节对齐后译码为寄存器）
 * @param dst    返回读到的 32 位寄存器值
 * @param size   访问宽度（字节数），当前实现未使用
 * @return 恒为 VMM_OK；未知寄存器仅输出告警，dst 内容不更新
 *
 * @details 依次可读取 CR、PR、SR、IR、OC1~OC3 与 CNT；读 CNT 时按
 *          imx_gpt_cnt() 实时推导计数值。
 */
static int imx_gpt_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    struct gpt_t *gpt = edev->private;
    uint16_t      reg = offset & ~0x3;

    vmm_read_lock(&gpt->lock);

    switch (reg) {
        case GPT_CR:
            *dst = gpt->control;
            break;

        case GPT_PR:
            *dst = gpt->prescaler;
            break;

        case GPT_SR:
            *dst = gpt->status;
            break;

        case GPT_IR:
            *dst = gpt->irq_ena;
            break;

        case GPT_OC1:
            *dst = gpt->output_compare[0];
            break;

        case GPT_OC2:
            *dst = gpt->output_compare[1];
            break;

        case GPT_OC3:
            *dst = gpt->output_compare[2];
            break;

        case GPT_CNT:
            *dst = imx_gpt_cnt(gpt);
            break;

        default:
            vmm_lwarning(NULL, "i.MX GPT read at unknown register 0x%" PRIPADDR "\n", offset);
    }

    vmm_read_unlock(&gpt->lock);

    return VMM_OK;
}

/**
 * @brief 按输出比较值重启指定通道的宿主定时器事件
 * @param gpt       GPT 设备状态指针
 * @param timer_idx 通道索引（0~2），对应 OCR1~OCR3
 * @param timestamp 当前计数值（tick 数），用于计算与比较值的差值
 *
 * @details 先求比较值与当前计数值的差值 delta（计数溢出回绕时按
 *          32 位取模计算），再换算为纳秒延迟：
 *          delta * (预分频值 + 1) * 每 tick 纳秒数，最后停止并以该延迟
 *          重新启动 event[timer_idx]。
 * @note    调用时 gpt->lock 已被持有；本函数在停止/启动定时器前会执行
 *          一次 vmm_read_unlock(&gpt->lock)。
 */
static void _imx_gpt_restart_timer(struct gpt_t *gpt, int timer_idx, uint32_t timestamp)
{
    uint32_t delta   = 0;
    uint64_t delta64 = 0UL;

    if (likely((gpt->output_compare[timer_idx] > timestamp))) {
        /* Usual case */
        delta = gpt->output_compare[timer_idx] - timestamp;
    } else {
        delta = ~timestamp + 1 + gpt->output_compare[timer_idx];
    }

    delta64 = delta;
    delta64 *= (gpt->prescaler + 1) * gpt->freq;
    vmm_read_unlock(&gpt->lock);

    vmm_timer_event_stop(&gpt->event[timer_idx]);
    vmm_timer_event_start(&gpt->event[timer_idx], delta64);
}

/**
 * @brief 停止指定通道的宿主定时器事件
 * @param gpt       GPT 设备状态指针
 * @param timer_idx 通道索引（0~2），对应 event[] 中的定时器
 */
static void _imx_gpt_stop_timer(struct gpt_t *gpt, int timer_idx)
{
    vmm_timer_event_stop(&gpt->event[timer_idx]);
}

/**
 * @brief 按新的使能请求启动或停止 GPT 计数
 * @param gpt    GPT 设备状态指针
 * @param enable 期望的使能状态，非 0 表示启动、0 表示停止（内部归一为 0/1）
 *
 * @details 若请求状态与控制寄存器当前 EN 位相同则直接返回。启动时：
 *          使能模式（ENMOD 置位）从 0 开始计数，否则以冻结值 freeze
 *          续算，据此重设计数基准 offset 并重启全部三个通道的定时器；
 *          停止时：停掉全部通道定时器并把当前计数值冻结到 freeze。
 * @note    调用方应在用新值更新 gpt->control 之前调用本函数，
 *          否则此处对旧 EN 位的比较将失效。
 */
static void _imx_gpt_enable(struct gpt_t *gpt, int enable)
{
    int i  = 0;

    enable = !!enable;

    if (enable == (gpt->control & 1)) {
        return;
    }

    /* Enabling timer */
    if (enable) {
        uint32_t cnt = 0;

        /*
         * If the timer has never run before, set the first restart.
         * If it is in ENMOD, the timer must be reset when enabled.
         * It is frozen otherwise.
         */
        if (gpt->control & GPT_CR_ENMOD) {
            cnt = 0;
        } else {
            cnt = gpt->freeze;
        }

        gpt->offset = vmm_timer_timestamp() - cnt * gpt->freq;

        for (i = 0; i < ARRAY_SIZE(gpt->event); ++i) {
            _imx_gpt_restart_timer(gpt, i, cnt);
        }
    } else {
        for (i = 0; i < ARRAY_SIZE(gpt->event); ++i) {
            _imx_gpt_stop_timer(gpt, i);
        }

        gpt->freeze = imx_gpt_cnt(gpt);
    }
}

/**
 * @brief 输出比较匹配后更新指定通道的基准计数值
 * @param gpt    GPT 设备状态指针
 * @param cmpidx 发生匹配的输出比较通道索引（0~2）
 * @param cnt    输出参数，写回用于重算下次匹配的计数值
 *
 * @details 仅当通道 0（OC1）匹配且未开启溢出翻转位 FRR 时，重置计数
 *          基准 offset 并把 *cnt 置 0（计数器随匹配清零重启）；其余情况
 *          *cnt 取 imx_gpt_cnt() 推导的当前计数值。
 */
static void _imx_gpt_cnt_update(struct gpt_t *gpt, int cmpidx, uint32_t *cnt)
{
    /* Is the counter restarted (OCR1 match only)? */
    if ((0 == cmpidx) && !(gpt->control & GPT_CR_FRR)) {
        gpt->offset = vmm_timer_timestamp();
        *cnt        = 0;
    } else {
        *cnt = imx_gpt_cnt(gpt);
    }
}

/**
 * @brief 处理 guest 对 GPT 寄存器区域的写访问
 * @param edev    被仿真的设备实例，其 private 指向 GPT 设备状态
 * @param offset  设备区域内的字节偏移（按 4 字节对齐后译码为寄存器）
 * @param regmask 指定读改写时保留的当前寄存器位掩码
 * @param regval  待写入的新值位
 * @param size    访问宽度（字节数），当前实现未使用
 * @return 恒为 VMM_OK；未知寄存器仅打印提示，不修改任何状态
 *
 * @details 写 CR 时：SW 位置位先执行复位，随后按新 EN 位启停计数并合并
 *          寄存器值；写 PR 更新预分频（限低 12 位）；写 SR 按写 1 清除
 *          语义清状态位，状态全部清零时撤销 guest 中断；写 IR 记录中断
 *          使能位，ROVIE 置位时打印“溢出中断不支持”告警；写 OC1~OC3
 *          时更新对应比较值，并在计数器已使能的情况下按当前计数值重启
 *          该通道定时器。
 */
static int imx_gpt_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size)
{
    struct gpt_t *gpt = edev->private;
    uint32_t      idx = 0;
    uint32_t      cnt = 0;
    uint16_t      reg = offset & ~0x3;

    vmm_write_lock(&gpt->lock);

    switch (reg) {
        case GPT_CR:
            if (regval & GPT_CR_SW) {
                _imx_gpt_reset(gpt);
            }

            _imx_gpt_enable(gpt, regval & GPT_CR_EN);
            gpt->control = (gpt->control & regmask) | (regval & ~regmask);
            break;

        case GPT_PR:
            gpt->prescaler = (gpt->prescaler & regmask) | (regval & regmask & GPT_PR_MASK);
            break;

        case GPT_SR:
            gpt->status &= ~regval;
            gpt->status &= GPT_SR_MASK;

            if (!(gpt->status & GPT_SR_MASK)) {
                vmm_device_emulate_emulate_irq(gpt->guest, gpt->irq, 0);
            }

            break;

        case GPT_IR:
            if (regval & GPT_IR_ROVIE) {
                vmm_lwarning(NULL, "Rollover interrupt not supported\n");
            }

            gpt->irq_ena = regval & GPT_IR_MASK;
            break;

        case GPT_OC1:
        case GPT_OC2:
        case GPT_OC3:
            idx = (reg - GPT_OC1) >> 2;
            _imx_gpt_cnt_update(gpt, idx, &cnt);
            gpt->output_compare[idx] = regval;

            if (gpt->control & GPT_CR_EN) {
                _imx_gpt_restart_timer(gpt, idx, cnt);
            }

            break;

        default:
            vmm_printf("i.MX GPT write at unknown register 0x%" PRIPADDR "\n", offset);
    }

    vmm_write_unlock(&gpt->lock);

    return VMM_OK;
}

/**
 * @brief 复位 GPT 仿真设备
 * @param edev 被仿真的设备实例，其 private 指向 GPT 设备状态
 * @return 恒为 VMM_OK
 *
 * @details 持有写锁的情况下调用 _imx_gpt_reset() 恢复寄存器默认值。
 */
static int imx_gpt_emulator_reset(vmm_emulate_device_t *edev)
{
    struct gpt_t *gpt = edev->private;

    vmm_write_lock(&gpt->lock);
    _imx_gpt_reset(edev->private);
    vmm_write_unlock(&gpt->lock);

    return VMM_OK;
}

/**
 * @brief 输出比较匹配时的宿主定时器事件回调
 * @param event 到期的定时器事件，其 private 指向 GPT 设备状态
 *
 * @details 在 event[] 中定位到期的通道：若计数器未使能则直接解锁返回；
 *          否则先经 _imx_gpt_cnt_update() 重算基准计数值，将状态寄存器
 *          SR 的第 i 位置 1（记录该通道匹配标志），当该通道中断使能位
 *          有效时向 guest 断言中断，最后按新的计数值重启该通道定时器。
 */
static void imx_gpt_event(vmm_timer_event_t *event)
{
    int           i   = 0;
    struct gpt_t *gpt = event->private;

    vmm_write_lock(&gpt->lock);

    for (i = 0; i < ARRAY_SIZE(gpt->event); ++i) {
        if (event == &gpt->event[i]) {
            uint32_t cnt;

            /* Is the GPT enabled? */
            if (!(gpt->control & 1)) {
                goto unlock;
            }

            _imx_gpt_cnt_update(gpt, i, &cnt);
            gpt->status |= 1 << i;

            /* Is the corresponding IRQ enabled */
            if (gpt->irq_ena & (1 << i)) {
                vmm_device_emulate_emulate_irq(gpt->guest, gpt->irq, 1);
            }

            _imx_gpt_restart_timer(gpt, i, cnt);
        }
    }

unlock:
    vmm_write_unlock(&gpt->lock);
}

/**
 * @brief 探测并初始化 GPT 仿真设备实例
 * @param guest 所属客户机
 * @param edev  被探测的设备实例，成功后其 private 指向新建的 GPT 状态
 * @param eid   匹配到的设备树节点标识，本函数未使用
 * @return 成功返回 VMM_OK；内存分配失败返回 VMM_ERR_NOMEM；
 *         设备树 interrupts 属性读取失败返回对应的错误码
 *
 * @details 从设备树读取中断号；若存在 clock-frequency 属性则按
 *          1e9 / 频率（纳秒每 tick）设置 freq，否则按默认 32kHz 时钟
 *          计算；随后初始化读写锁并为三个输出比较通道注册定时器事件。
 */
static int imx_gpt_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int           i, rc;
    uint32_t      freq = 0;
    struct gpt_t *gpt  = NULL;

    gpt                = vmm_zalloc(sizeof(struct gpt_t));

    if (NULL == gpt) {
        return VMM_ERR_NOMEM;
    }

    gpt->guest = guest;

    rc         = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &gpt->irq, 0);

    if (rc) {
        vmm_free(gpt);
        return rc;
    }

    rc = vmm_device_tree_read_u32(edev->node, "clock-frequency", &freq);

    if (VMM_OK == rc) {
        gpt->freq = udiv32(1000000000UL, freq);
    } else {
        gpt->freq = 1000000000UL / 32000;
    }

    INIT_RW_LOCK(&gpt->lock);

    for (i = 0; i < ARRAY_SIZE(gpt->event); ++i) {
        INIT_TIMER_EVENT(&gpt->event[i], &imx_gpt_event, gpt);
    }

    edev->private = gpt;

    return VMM_OK;
}

/**
 * @brief 释放 GPT 仿真设备实例的资源
 * @param edev 被移除的设备实例，其 private 指向 GPT 设备状态
 * @return 恒为 VMM_OK
 *
 * @details 释放设备状态并将 edev->private 置为空。
 */
static int imx_gpt_emulator_remove(vmm_emulate_device_t *edev)
{
    struct gpt_t *gpt = edev->private;
    vmm_free(gpt);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief 设备树匹配表：兼容 "fsl,imx6q-gpt" 的定时器节点 */
static struct vmm_device_tree_nodeid imx_gpt_emuid_table[] = {
    {
     .type       = "timer",
     .compatible = "fsl,imx6q-gpt",
     },
    {/* end of list */                    },
};

VMM_DECLARE_EMULATOR_SIMPLE(
    imx_gpt_emulator, "imx_gpt", imx_gpt_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, imx_gpt_emulator_probe, imx_gpt_emulator_remove,
    imx_gpt_emulator_reset, NULL, imx_gpt_emulator_read, imx_gpt_emulator_write);

/**
 * @brief 模块初始化：向设备仿真框架注册 GPT 模拟器
 * @return vmm_device_emulate_register_emulator() 的返回值，成功为 VMM_OK
 */
static int __init imx_gpt_emulator_init(void)
{
    int rc = vmm_device_emulate_register_emulator(&imx_gpt_emulator);
    return rc;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit imx_gpt_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&imx_gpt_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
