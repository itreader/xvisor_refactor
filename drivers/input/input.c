/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file input.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Input device framework source
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/input.c
 *
 * Copyright (c) 1999-2002 Vojtech Pavlik
 *
 * The original code is licensed under the GPL.
 */

#include <drv/input.h>
#include <drv/input/mt.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_NAME      input_core
#define MODULE_DESC      "Input Device Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY INPUT_IPRIORITY
#define MODULE_INIT      input_init
#define MODULE_EXIT      input_exit

typedef struct input_ctrl {
    vmm_spinlock_t dev_list_lock;
    double_list_t  dev_list;
    vmm_spinlock_t hnd_list_lock;
    double_list_t  hnd_list;
    vmm_spinlock_t hnd_conn_lock[EV_CNT];
    double_list_t  hnd_conn[EV_CNT];
    uint32_t       hnd_conn_count[EV_CNT];
} input_ctrl_t;

static struct input_ctrl ictrl;

/**
 * @brief 判断某个事件码是否在给定的能力位图中登记
 *
 * @details 要求 code 不超过 max 且位图 bm 中对应位为 1；两者同时满足才算支持。
 *
 * @param[in] code 事件码
 * @param[in] bm 能力位图（如 keybit、relbit）
 * @param[in] max 该位图允许的最大事件码
 *
 * @return 支持返回非 0，不支持返回 0
 */

static inline int is_event_supported(uint32_t code, uint64_t *bm, uint32_t max)
{
    return code <= max && test_bit(code, bm);
}

/**
 * @brief 对绝对轴新值做去抖处理，抑制小幅抖动
 *
 * @details fuzz 为 0 时原样返回。否则按三档处理：
 *          - 新值落在 old_val ± fuzz/2 之内：直接返回旧值（完全忽略）；
 *          - 落在 old_val ± fuzz 之内：返回 (old_val×3 + value)/4，小幅平滑；
 *          - 落在 old_val ± fuzz×2 之内：返回 (old_val + value)/2，中等平滑；
 *          - 更远则原样返回新值。
 *
 * @param[in] value 驱动上报的新值
 * @param[in] old_val 设备记录的旧值
 * @param[in] fuzz 去抖容差
 *
 * @return 处理后实际应采用的值
 */

static int input_defuzz_abs_event(int value, int old_val, int fuzz)
{
    if (fuzz) {
        if (value > old_val - fuzz / 2 && value < old_val + fuzz / 2) {
            return old_val;
        }

        if (value > old_val - fuzz && value < old_val + fuzz) {
            return (old_val * 3 + value) / 4;
        }

        if (value > old_val - fuzz * 2 && value < old_val + fuzz * 2) {
            return (old_val + value) / 2;
        }
    }

    return value;
}

#define INPUT_DO_TOGGLE(dev, type, bits, on)                                                                                                         \
    do {                                                                                                                                             \
        int  i;                                                                                                                                      \
        bool active;                                                                                                                                 \
                                                                                                                                                     \
        if (!test_bit(EV_##type, dev->evbit))                                                                                                        \
            break;                                                                                                                                   \
                                                                                                                                                     \
        for (i = 0; i < type##_MAX; i++) {                                                                                                           \
            if (!test_bit(i, dev->bits##bit))                                                                                                        \
                continue;                                                                                                                            \
                                                                                                                                                     \
            active = test_bit(i, dev->bits);                                                                                                         \
            if (!active && !on)                                                                                                                      \
                continue;                                                                                                                            \
                                                                                                                                                     \
            dev->event(dev, EV_##type, i, on ? active : 0);                                                                                          \
        }                                                                                                                                            \
    } while (0)

/**
 * @brief 在设备打开/恢复时回放 LED、声音与自动重复参数
 *
 * @details 设备未注册 event 回调时直接返回。否则借助 INPUT_DO_TOGGLE 宏：
 *          activate 为真时把当前处于点亮/发声状态的 LED、SND 位上报为 1（关闭
 *          状态的位被跳过）；activate 为假时把设备支持的所有 LED、SND 位上报
 *          为 0。activate 为真且置有 EV_REP 时，再上报当前的 REP_PERIOD 与
 *          REP_DELAY 两个重复参数。
 *
 * @param[in] dev 输入设备
 * @param[in] activate true 表示设备被打开/恢复，false 表示被关闭
 */

static void input_device_toggle(input_device_t *dev, bool activate)
{
    if (!dev->event) {
        return;
    }

    INPUT_DO_TOGGLE(dev, LED, led, activate);
    INPUT_DO_TOGGLE(dev, SND, snd, activate);

    if (activate && test_bit(EV_REP, dev->evbit)) {
        dev->event(dev, EV_REP, REP_PERIOD, dev->rep[REP_PERIOD]);
        dev->event(dev, EV_REP, REP_DELAY, dev->rep[REP_DELAY]);
    }
}

/**
 * @brief 把事件分发给订阅了该事件类型的所有输入处理器
 *
 * @details 在 ictrl.hnd_conn_lock[type] 保护下遍历 ictrl.hnd_conn[type] 链表中
 *          的处理器，逐个调用 handler->event(handler, dev, type, code, value)。
 *          调用者必须已持有 dev->event_lock 并关中断（注释中明确此约定）。
 *
 * @param[in] dev 输入设备
 * @param[in] type 事件类型（必须小于 EV_CNT）
 * @param[in] code 事件码
 * @param[in] value 事件值
 */
static void input_pass_event(input_device_t *dev, uint32_t type, uint32_t code, int value)
{
    irq_flags_t           flags;
    double_list_t        *l;
    struct input_handler *handler;

    vmm_spin_lock_irq_save(&ictrl.hnd_conn_lock[type], flags);

    list_for_each(l, &ictrl.hnd_conn[type])
    {
        handler = list_entry(l, struct input_handler, conn_head[type]);
        handler->event(handler, dev, type, code, value);
    }

    vmm_spin_unlock_irq_restore(&ictrl.hnd_conn_lock[type], flags);
}

/**
 * @brief 自动重复定时器回调：补发一次按键按下事件并续期定时器
 *
 * @details 由 ev->private 取回输入设备，在 dev->event_lock 保护下检查
 *          dev->repeat_key 是否仍处于按下状态且受支持。满足条件时以 value=2
 *          经 input_pass_event 上报 EV_KEY（2 表示自动重复，不改变按键状态）；
 *          若 dev->sync 为真（驱动此刻不在解析硬件包），再补发 SYN_REPORT。
 *          最后在 REP_PERIOD 非零时把定时器按 REP_PERIOD 微秒换算为纳秒重新
 *          启动，否则不再续期、重复自然停止。
 *
 * @param[in] ev 定时器事件，private 指向对应的 input_device_t
 */
static void input_repeat_key(vmm_timer_event_t *ev)
{
    uint64_t        duration;
    irq_flags_t     flags;
    input_device_t *dev = (void *)ev->private;

    vmm_spin_lock_irq_save(&dev->event_lock, flags);

    if (test_bit(dev->repeat_key, dev->key) && is_event_supported(dev->repeat_key, dev->keybit, KEY_MAX)) {

        input_pass_event(dev, EV_KEY, dev->repeat_key, 2);

        if (dev->sync) {
            /*
             * Only send SYN_REPORT if we are not in a middle
             * of driver parsing a new hardware packet.
             * Otherwise assume that the driver will send
             * SYN_REPORT once it's done.
             */
            input_pass_event(dev, EV_SYN, SYN_REPORT, 1);
        }

        if (dev->rep[REP_PERIOD]) {
            duration = dev->rep[REP_PERIOD];
            duration = duration * 1000000;
            vmm_timer_event_start(&dev->repeat_ev, duration);
        }
    }

    vmm_spin_unlock_irq_restore(&dev->event_lock, flags);
}

/**
 * @brief 为一次按键按下启动自动重复定时器
 *
 * @details 仅当设备置有 EV_REP、REP_PERIOD 与 REP_DELAY 均非零、且
 *          repeat_ev.private 已绑定（即定时器已初始化）时才动作：记录
 *          dev->repeat_key = code，并以 REP_DELAY 微秒换算为纳秒启动一次性
 *          定时器，到点后由 input_repeat_key 续期。
 *
 * @param[in] dev 输入设备
 * @param[in] code 被按下的按键码
 */

static void input_start_autorepeat(input_device_t *dev, int code)
{
    uint32_t duration;

    if (test_bit(EV_REP, dev->evbit) && dev->rep[REP_PERIOD] && dev->rep[REP_DELAY] && dev->repeat_ev.private) {
        dev->repeat_key = code;
        duration        = dev->rep[REP_DELAY];
        duration        = duration * 1000000;
        vmm_timer_event_start(&dev->repeat_ev, duration);
    }
}

/**
 * @brief 停止自动重复定时器
 *
 * @details 直接调用 vmm_timer_event_stop 停掉 dev->repeat_ev，用于按键抬起或
 *          按键状态被重置时，避免继续补发重复事件。
 *
 * @param[in] dev 输入设备
 */

static void input_stop_autorepeat(input_device_t *dev)
{
    vmm_timer_event_stop(&dev->repeat_ev);
}

#define INPUT_IGNORE_EVENT     0
#define INPUT_PASS_TO_HANDLERS 1
#define INPUT_PASS_TO_DEVICE   2
#define INPUT_PASS_TO_ALL      (INPUT_PASS_TO_HANDLERS | INPUT_PASS_TO_DEVICE)

/**
 * @brief 处理绝对轴事件：暂存槽切换、去抖并决定是否上抛
 *
 * @details 两类特殊处理：
 *          - ABS_MT_SLOT：不立即上报，仅在槽号合法（非负且小于槽数）时更新
 *            mt->slot，作为"暂存"的槽切换，返回 @c INPUT_IGNORE_EVENT，等真正
 *            的触点数据到来时再冲刷；
 *          - 其他 MT 轴（ABS_MT_FIRST～ABS_MT_LAST）：有 MT 槽时旧值取自当前槽
 *            的 abs 数组，无槽时 pold 为 NULL，绕过去抖直接上抛；非 MT 轴旧值
 *            取自 dev->absinfo[code].value。
 *          对 pold 非空的情况先做 input_defuzz_abs_event 去抖，值未变化则忽略，
 *          变化则写回旧值存储。若本事件是 MT 轴且暂存的槽号与已上报的
 *          ABS_MT_SLOT 值不同，先补发一次 ABS_MT_SLOT 事件。
 *
 * @param[in] dev 输入设备
 * @param[in] code 绝对轴码
 * @param[in,out] pval 待上报的值，去抖后可能被就地修改
 *
 * @return @c INPUT_IGNORE_EVENT 表示丢弃，@c INPUT_PASS_TO_HANDLERS 表示上抛
 */

static int input_handle_abs_event(input_device_t *dev, uint32_t code, int *pval)
{
    struct input_mt *mt = dev->mt;
    bool             is_mt_event;
    int             *pold;

    if (code == ABS_MT_SLOT) {
        /*
         * "Stage" the event; we'll flush it later, when we
         * get actual touch data.
         */
        if (mt && *pval >= 0 && *pval < mt->num_slots) {
            mt->slot = *pval;
        }

        return INPUT_IGNORE_EVENT;
    }

    is_mt_event = code >= ABS_MT_FIRST && code <= ABS_MT_LAST;

    if (!is_mt_event) {
        pold = &dev->absinfo[code].value;
    } else if (dev->mt) {
        pold = &mt->slots[mt->slot].abs[code - ABS_MT_FIRST];
    } else {
        /*
         * Bypass filtering for multi-touch events when
         * not employing slots.
         */
        pold = NULL;
    }

    if (pold) {
        *pval = input_defuzz_abs_event(*pval, *pold, dev->absinfo[code].fuzz);

        if (*pold == *pval) {
            return INPUT_IGNORE_EVENT;
        }

        *pold = *pval;
    }

    /* Flush pending "slot" event */
    if (is_mt_event && mt && mt->slot != input_abs_get_val(dev, ABS_MT_SLOT)) {
        input_abs_set_val(dev, ABS_MT_SLOT, mt->slot);
        input_pass_event(dev, EV_ABS, ABS_MT_SLOT, mt->slot);
    }

    return INPUT_PASS_TO_HANDLERS;
}

/**
 * @brief 事件过滤与状态维护的核心分发函数
 *
 * @details 按事件类型决定处置方式（IGNORE/PASS_TO_HANDLERS/PASS_TO_DEVICE/ALL）：
 *          - EV_SYN：SYN_CONFIG 全放行；SYN_REPORT 仅在 dev->sync 为假时置真并
 *            上抛处理器（去重）；SYN_MT_REPORT 清 dev->sync 并上抛；
 *          - EV_KEY：码受支持且按下状态确有变化时，value 不为 2（自动重复）才
 *            翻转 key 位并启动/停止自动重复，然后上抛；
 *          - EV_SW：码受支持且状态变化时上抛（只上报，不改 dev->sw）；
 *          - EV_ABS：码受支持时交给 input_handle_abs_event 决定；
 *          - EV_REL：码受支持且值非零时上抛；
 *          - EV_MSC：码受支持则全放行；
 *          - EV_LED / EV_SND：状态变化时翻转对应位并全放行（EV_SND 无论是否
 *            变化都放行）；
 *          - EV_REP：码在 REP_MAX 内、值非负且与当前值不同时更新 rep 并全放行；
 *          - EV_FF：值非负时全放行；EV_PWR：恒放行。
 *          除 EV_SYN 外，任何被接受的事件都会清 dev->sync；最后按处置位调用
 *          dev->event 与 input_pass_event。
 *
 * @param[in] dev 输入设备
 * @param[in] type 事件类型
 * @param[in] code 事件码
 * @param[in] value 事件值
 */

static void input_handle_event(input_device_t *dev, uint32_t type, uint32_t code, int value)
{
    int disposition = INPUT_IGNORE_EVENT;

    switch (type) {

        case EV_SYN:
            switch (code) {
                case SYN_CONFIG:
                    disposition = INPUT_PASS_TO_ALL;
                    break;

                case SYN_REPORT:
                    if (!dev->sync) {
                        dev->sync   = TRUE;
                        disposition = INPUT_PASS_TO_HANDLERS;
                    }

                    break;

                case SYN_MT_REPORT:
                    dev->sync   = FALSE;
                    disposition = INPUT_PASS_TO_HANDLERS;
                    break;
                default:
                    break;
            }

            break;

        case EV_KEY:
            if (is_event_supported(code, dev->keybit, KEY_MAX) && !!test_bit(code, dev->key) != value) {

                if (value != 2) {
                    __change_bit(code, dev->key);

                    if (value) {
                        input_start_autorepeat(dev, code);
                    } else {
                        input_stop_autorepeat(dev);
                    }
                }

                disposition = INPUT_PASS_TO_HANDLERS;
            }

            break;

        case EV_SW:
            if (is_event_supported(code, dev->swbit, SW_MAX) && !!test_bit(code, dev->sw) != value) {

                disposition = INPUT_PASS_TO_HANDLERS;
            }

            break;

        case EV_ABS:
            if (is_event_supported(code, dev->absbit, ABS_MAX)) {
                disposition = input_handle_abs_event(dev, code, &value);
            }

            break;

        case EV_REL:
            if (is_event_supported(code, dev->relbit, REL_MAX) && value) {
                disposition = INPUT_PASS_TO_HANDLERS;
            }

            break;

        case EV_MSC:
            if (is_event_supported(code, dev->mscbit, MSC_MAX)) {
                disposition = INPUT_PASS_TO_ALL;
            }

            break;

        case EV_LED:
            if (is_event_supported(code, dev->ledbit, LED_MAX) && !!test_bit(code, dev->led) != value) {

                __change_bit(code, dev->led);
                disposition = INPUT_PASS_TO_ALL;
            }

            break;

        case EV_SND:
            if (is_event_supported(code, dev->sndbit, SND_MAX)) {

                if (!!test_bit(code, dev->snd) != !!value) {
                    __change_bit(code, dev->snd);
                }

                disposition = INPUT_PASS_TO_ALL;
            }

            break;

        case EV_REP:
            if (code <= REP_MAX && value >= 0 && dev->rep[code] != value) {
                dev->rep[code] = value;
                disposition    = INPUT_PASS_TO_ALL;
            }

            break;

        case EV_FF:
            if (value >= 0) {
                disposition = INPUT_PASS_TO_ALL;
            }

            break;

        case EV_PWR:
            disposition = INPUT_PASS_TO_ALL;
            break;
        default:
            break;
    };

    if (disposition != INPUT_IGNORE_EVENT && type != EV_SYN) {
        dev->sync = FALSE;
    }

    if ((disposition & INPUT_PASS_TO_DEVICE) && dev->event) {
        dev->event(dev, type, code, value);
    }

    if (disposition & INPUT_PASS_TO_HANDLERS) {
        input_pass_event(dev, type, code, value);
    }
}

/**
 * @brief 上报一个输入事件的公共入口
 *
 * @details 先检查 type 是否在 dev->evbit 中登记且不超过 EV_MAX，未登记的事件
 *          被静默丢弃；通过后在 dev->event_lock（关中断）保护下调用
 *          input_handle_event 完成过滤与分发。
 *
 * @param[in] dev 输入设备
 * @param[in] type 事件类型
 * @param[in] code 事件码
 * @param[in] value 事件值
 */

void input_event(input_device_t *dev, uint32_t type, uint32_t code, int value)
{
    irq_flags_t flags;

    if (is_event_supported(type, dev->evbit, EV_MAX)) {
        vmm_spin_lock_irq_save(&dev->event_lock, flags);
        input_handle_event(dev, type, code, value);
        vmm_spin_unlock_irq_restore(&dev->event_lock, flags);
    }
}

VMM_ERR_XPORT_SYMBOL(input_event);

/**
 * @brief 登记设备支持的某类事件码
 *
 * @details 按 type 把 code 写入对应的能力位图（keybit、relbit、absbit、mscbit、
 *          swbit、ledbit、sndbit、ffbit）；EV_PWR 无需位图，直接跳过；未知类型
 *          会触发 vmm_panic 并返回。无论哪种类型，最后都会在 evbit 中置位该
 *          事件类型。
 *
 * @param[in,out] dev 输入设备
 * @param[in] type 事件类型
 * @param[in] code 事件码
 */

void input_set_capability(input_device_t *dev, uint32_t type, uint32_t code)
{
    switch (type) {
        case EV_KEY:
            __set_bit(code, dev->keybit);
            break;

        case EV_REL:
            __set_bit(code, dev->relbit);
            break;

        case EV_ABS:
            __set_bit(code, dev->absbit);
            break;

        case EV_MSC:
            __set_bit(code, dev->mscbit);
            break;

        case EV_SW:
            __set_bit(code, dev->swbit);
            break;

        case EV_LED:
            __set_bit(code, dev->ledbit);
            break;

        case EV_SND:
            __set_bit(code, dev->sndbit);
            break;

        case EV_FF:
            __set_bit(code, dev->ffbit);
            break;

        case EV_PWR:
            /* do nothing */
            break;

        default:
            vmm_panic("%s: unknown type %u (code %u)\n", __func__, type, code);
            return;
    }

    __set_bit(type, dev->evbit);
}

VMM_ERR_XPORT_SYMBOL(input_set_capability);

/**
 * @brief 把 keymap 项中的扫描码按长度解释为标量
 *
 * @details 依据 ke->len 取 1、2 或 4 字节并零扩展为 uint32_t，分别按 8/16/32 位
 *          读取 ke->scancode。其他长度视为非法。
 *
 * @param[in] ke keymap 项
 * @param[out] scancode 接收解释后的扫描码
 *
 * @return VMM_OK 成功，VMM_ERR_INVALID 表示长度不是 1、2、4
 */

int input_scancode_to_scalar(const struct input_keymap_entry *ke, uint32_t *scancode)
{
    switch (ke->len) {
        case 1:
            *scancode = (uint32_t)(*((uint8_t *)ke->scancode));
            break;

        case 2:
            *scancode = (uint32_t)(*((uint16_t *)ke->scancode));
            break;

        case 4:
            *scancode = (uint32_t)(*((uint32_t *)ke->scancode));
            break;

        default:
            return VMM_ERR_INVALID;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(input_scancode_to_scalar);

/**
 * @brief 按驱动设置的 keycode 元素宽度取出第 index 个键码
 *
 * @details keycodesize 为 1 时按 uint8_t 数组读取、为 2 时按 uint16_t 读取，
 *          其他取值（通常为 4）按 uint32_t 读取。
 *
 * @param[in] dev 输入设备
 * @param[in] index 键码表下标
 *
 * @return 该下标的键码
 */

static uint32_t input_fetch_keycode(input_device_t *dev, uint32_t index)
{
    switch (dev->keycodesize) {
        case 1:
            return ((uint8_t *)dev->keycode)[index];

        case 2:
            return ((uint16_t *)dev->keycode)[index];

        default:
            return ((uint32_t *)dev->keycode)[index];
    }
}

/**
 * @brief 默认的键码查询实现：按索引或扫描码返回键码
 *
 * @details 设备未设置 keycodesize 时返回 VMM_ERR_INVALID。ke->flags 含
 *          INPUT_KEYMAP_BY_INDEX 时直接用 ke->index，否则用
 *          input_scancode_to_scalar 把扫描码转成索引。索引不小于 keycodemax 时
 *          返回 VMM_ERR_INVALID；否则填入 ke->keycode、ke->index，
 *          把 ke->len 置为 4 并把索引本身复制进 ke->scancode。
 *
 * @param[in] dev 输入设备
 * @param[in,out] ke keymap 项，输入查询条件、输出键码
 *
 * @return 0 成功，VMM_ERR_INVALID 表示未设键码表或索引越界
 */

static int input_default_getkeycode(input_device_t *dev, struct input_keymap_entry *ke)
{
    uint32_t index;
    int      error;

    if (!dev->keycodesize) {
        return VMM_ERR_INVALID;
    }

    if (ke->flags & INPUT_KEYMAP_BY_INDEX) {
        index = ke->index;
    } else {
        error = input_scancode_to_scalar(ke, &index);

        if (error) {
            return error;
        }
    }

    if (index >= dev->keycodemax) {
        return VMM_ERR_INVALID;
    }

    ke->keycode = input_fetch_keycode(dev, index);
    ke->index   = index;
    ke->len     = sizeof(index);
    memcpy(ke->scancode, &index, sizeof(index));

    return 0;
}

/**
 * @brief 默认的键码设置实现：改写键码表并维护 keybit
 *
 * @details 与查询相同的索引解析方式；索引越界、或 keycodesize 小于 4 且新键码
 *          超出该宽度可表示的范围时返回 VMM_ERR_INVALID。随后按 keycodesize
 *          把新键码写入键码表，并通过 old_keycode 返回原键码。接着在 keybit 中
 *          清除旧键码、置位新键码，再扫描整个键码表：若旧键码仍被其他表项使用，
 *          则重新置位旧键码（只要命中一次即可）。
 *
 * @param[in,out] dev 输入设备
 * @param[in] ke keymap 项，提供索引与目标键码
 * @param[out] old_keycode 接收被替换掉的旧键码
 *
 * @return 0 成功，VMM_ERR_INVALID 表示索引或键码非法
 */

static int input_default_setkeycode(input_device_t *dev, const struct input_keymap_entry *ke, uint32_t *old_keycode)
{
    uint32_t index;
    int      error;
    int      i;

    if (!dev->keycodesize) {
        return VMM_ERR_INVALID;
    }

    if (ke->flags & INPUT_KEYMAP_BY_INDEX) {
        index = ke->index;
    } else {
        error = input_scancode_to_scalar(ke, &index);

        if (error) {
            return error;
        }
    }

    if (index >= dev->keycodemax) {
        return VMM_ERR_INVALID;
    }

    if (dev->keycodesize < sizeof(ke->keycode) && (ke->keycode >> (dev->keycodesize * 8))) {
        return VMM_ERR_INVALID;
    }

    switch (dev->keycodesize) {
        case 1:
        {
            uint8_t *k   = (uint8_t *)dev->keycode;
            *old_keycode = k[index];
            k[index]     = ke->keycode;
            break;
        }

        case 2:
        {
            uint16_t *k  = (uint16_t *)dev->keycode;
            *old_keycode = k[index];
            k[index]     = ke->keycode;
            break;
        }

        default:
        {
            uint32_t *k  = (uint32_t *)dev->keycode;
            *old_keycode = k[index];
            k[index]     = ke->keycode;
            break;
        }
    }

    __clear_bit(*old_keycode, dev->keybit);
    __set_bit(ke->keycode, dev->keybit);

    for (i = 0; i < dev->keycodemax; i++) {
        if (input_fetch_keycode(dev, i) == *old_keycode) {
            __set_bit(*old_keycode, dev->keybit);
            break; /* Setting the bit twice is useless, so break */
        }
    }

    return 0;
}

/**
 * @brief 确保设备已分配绝对轴信息数组
 *
 * @details dev->absinfo 为空时按 ABS_CNT 个 input_absinfo 分配；分配失败则触发
 *          BUG_ON，因为后续所有绝对轴操作都假定该数组存在。已分配时不做任何事。
 *
 * @param[in,out] dev 输入设备
 */

void input_alloc_absinfo(input_device_t *dev)
{
    if (!dev->absinfo) {
        dev->absinfo = vmm_malloc(ABS_CNT * sizeof(struct input_absinfo));
    }

    BUG_ON(!dev->absinfo);
}

VMM_ERR_XPORT_SYMBOL(input_alloc_absinfo);

/**
 * @brief 设置一个绝对轴的量程、去抖与平坦度并登记该轴
 *
 * @details 先经 input_alloc_absinfo 保证数组存在（失败时直接返回），然后把
 *          minimum、maximum、fuzz、flat 写入 absinfo[axis]，并在 absbit 中置位
 *          该轴码。注意不会修改该轴的当前值与分辨率。
 *
 * @param[in,out] dev 输入设备
 * @param[in] axis 绝对轴码
 * @param[in] min 最小值
 * @param[in] max 最大值
 * @param[in] fuzz 去抖容差
 * @param[in] flat 平坦度
 */

void input_set_abs_params(input_device_t *dev, uint32_t axis, int min, int max, int fuzz, int flat)
{
    struct input_absinfo *absinfo;

    input_alloc_absinfo(dev);

    if (!dev->absinfo) {
        return;
    }

    absinfo          = &dev->absinfo[axis];
    absinfo->minimum = min;
    absinfo->maximum = max;
    absinfo->fuzz    = fuzz;
    absinfo->flat    = flat;

    dev->absbit[BIT_WORD(axis)] |= BIT_MASK(axis);
}

VMM_ERR_XPORT_SYMBOL(input_set_abs_params);

/**
 * @brief 查询键码的对外入口：在事件锁保护下调用设备钩子
 *
 * @details 使用 dev->event_lock（关中断）串行化对键码表的访问，随后调用
 *          dev->getkeycode（初始化时默认填为 input_default_getkeycode）完成实际
 *          查询。返回值原样透传。
 *
 * @param[in] dev 输入设备
 * @param[in,out] ke keymap 项，输入查询条件、输出键码
 *
 * @return 钩子返回值，0 表示成功
 */

int input_get_keycode(input_device_t *dev, struct input_keymap_entry *ke)
{
    irq_flags_t flags;
    int         rc;

    vmm_spin_lock_irq_save(&dev->event_lock, flags);
    rc = dev->getkeycode(dev, ke);
    vmm_spin_unlock_irq_restore(&dev->event_lock, flags);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(input_get_keycode);

/**
 * @brief 设置键码的对外入口，并处理旧键码的遗留按下状态
 *
 * @details ke->keycode 超过 KEY_MAX 时直接返回 VMM_ERR_INVALID。持 dev->event_lock
 *          调用 dev->setkeycode 完成键码表改写；失败则原样返回。成功后清除
 *          KEY_RESERVED 能力位，避免保留码被上报。随后若设备支持 EV_KEY、旧
 *          键码已不在 keybit 中（映射被彻底移除）且该键当前处于按下状态，则
 *          清除按下位并补发一次松开事件，dev->sync 为真时再补发 SYN_REPORT，
 *          防止按键"卡住"。
 *
 * @param[in,out] dev 输入设备
 * @param[in] ke keymap 项，提供索引与目标键码
 *
 * @return 0 成功；VMM_ERR_INVALID 表示键码超范围；其他为 setkeycode 钩子错误码
 */

int input_set_keycode(input_device_t *dev, const struct input_keymap_entry *ke)
{
    int         rc;
    irq_flags_t flags;
    uint32_t    old_keycode;

    if (ke->keycode > KEY_MAX) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&dev->event_lock, flags);

    rc = dev->setkeycode(dev, ke, &old_keycode);

    if (rc) {
        goto out;
    }

    /* Make sure KEY_RESERVED did not get enabled. */
    __clear_bit(KEY_RESERVED, dev->keybit);

    /*
     * Simulate keyup event if keycode is not present
     * in the keymap anymore
     */
    if (test_bit(EV_KEY, dev->evbit) && !is_event_supported(old_keycode, dev->keybit, KEY_MAX) && __test_and_clear_bit(old_keycode, dev->key)) {

        input_pass_event(dev, EV_KEY, old_keycode, 0);

        if (dev->sync) {
            input_pass_event(dev, EV_SYN, SYN_REPORT, 1);
        }
    }

out:
    vmm_spin_unlock_irq_restore(&dev->event_lock, flags);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(input_set_keycode);

static vmm_class_t input_class = {
    .name = INPUT_DEVICE_CLASS_NAME,
};

/**
 * @brief 分配并初始化一个输入设备结构
 *
 * @details 以零初始化方式分配 input_device_t，失败返回 NULL；成功后初始化
 *          head 链表节点、event_lock 与 ops_lock 两个自旋锁，调用
 *          vmm_device_driver_initialize_device 初始化内嵌的 vmm_device，并把其
 *          class 指向全局 input_class。此时设备尚未注册。
 *
 * @return 新设备指针，分配失败返回 NULL
 */

input_device_t *input_allocate_device(void)
{
    input_device_t *dev;

    dev = vmm_zalloc(sizeof(input_device_t));

    if (!dev) {
        return NULL;
    }

    INIT_LIST_HEAD(&dev->head);
    INIT_SPIN_LOCK(&dev->event_lock);
    INIT_SPIN_LOCK(&dev->ops_lock);
    vmm_device_driver_initialize_device(&dev->dev);
    dev->dev.class = &input_class;

    return dev;
}

VMM_ERR_XPORT_SYMBOL(input_allocate_device);

/**
 * @brief 释放输入设备结构
 *
 * @details 仅在 dev 为空指针时调用 vmm_free。
 *
 * @param[in] dev 待释放的设备
 *
 * @note 条件写反：本应在 dev 非空时释放，当前实现对空指针调用 vmm_free 而让
 *       真实设备泄漏。属代码现状，本批仅登记不改。
 */

void input_free_device(input_device_t *dev)
{
    if (!dev) {
        vmm_free(dev);
    }
}

VMM_ERR_XPORT_SYMBOL(input_free_device);

/**
 * @brief 估算一个硬件数据包最多会产生多少个输入事件
 *
 * @details 先确定 MT 槽数：已初始化 MT 时取 mt->num_slots；否则若登记了
 *          ABS_MT_TRACKING_ID，用其量程（max-min+1）夹到 2～32；否则若登记了
 *          ABS_MT_POSITION_X 取 2；都没有则为 0。基础事件数为槽数加 1（含
 *          SYN_MT_REPORT 与 SYN_REPORT）。再遍历全部绝对轴：MT 轴每个按槽数
 *          计、普通轴计 1；遍历全部相对轴各计 1；最后固定加 7 为按键与 MSC
 *          事件预留空间。结果供上层分配事件缓冲区参考。
 *
 * @param[in] dev 输入设备
 *
 * @return 估算的单包事件数
 */

static uint32_t input_estimate_events_per_packet(input_device_t *dev)
{
    int      mt_slots;
    int      i;
    uint32_t events;

    if (dev->mt) {
        mt_slots = dev->mt->num_slots;
    } else if (test_bit(ABS_MT_TRACKING_ID, dev->absbit)) {
        mt_slots = dev->absinfo[ABS_MT_TRACKING_ID].maximum - dev->absinfo[ABS_MT_TRACKING_ID].minimum + 1, mt_slots = clamp(mt_slots, 2, 32);
    } else if (test_bit(ABS_MT_POSITION_X, dev->absbit)) {
        mt_slots = 2;
    } else {
        mt_slots = 0;
    }

    events = mt_slots + 1; /* count SYN_MT_REPORT and SYN_REPORT */

    for (i = 0; i < ABS_CNT; i++) {
        if (test_bit(i, dev->absbit)) {
            if (input_is_mt_axis(i)) {
                events += mt_slots;
            } else {
                events++;
            }
        }
    }

    for (i = 0; i < REL_CNT; i++) {
        if (test_bit(i, dev->relbit)) {
            events++;
        }
    }

    /* Make room for KEY and MSC events */
    events += 7;

    return events;
}

#define INPUT_CLEANSE_BITMASK(dev, type, bits)                                                                                                       \
    do {                                                                                                                                             \
        if (!test_bit(EV_##type, dev->evbit))                                                                                                        \
            memset(dev->bits##bit, 0, sizeof(dev->bits##bit));                                                                                       \
    } while (0)

/**
 * @brief 清空未在 evbit 中声明的事件类型的残留能力位
 *
 * @details 对 KEY、REL、ABS、MSC、LED、SND、FF、SW 八种类型，若 evbit 中未置
 *          位对应 EV_*，则把相应能力位图整体清零，防止驱动误置的位被上报。
 *
 * @param[in,out] dev 输入设备
 */

static void input_cleanse_bitmasks(input_device_t *dev)
{
    INPUT_CLEANSE_BITMASK(dev, KEY, key);
    INPUT_CLEANSE_BITMASK(dev, REL, rel);
    INPUT_CLEANSE_BITMASK(dev, ABS, abs);
    INPUT_CLEANSE_BITMASK(dev, MSC, msc);
    INPUT_CLEANSE_BITMASK(dev, LED, led);
    INPUT_CLEANSE_BITMASK(dev, SND, snd);
    INPUT_CLEANSE_BITMASK(dev, FF, ff);
    INPUT_CLEANSE_BITMASK(dev, SW, sw);
}

/**
 * @brief 注册输入设备并完成核心侧初始化
 *
 * @details 先校验 dev、dev->phys、dev->name 均非空，否则返回 VMM_ERR_FAIL；
 *          用 strlcpy 把 phys 复制为设备名，长度不足返回 VMM_ERR_OVERFLOW。随后
 *          把 dev 设为 vmm 设备的私有数据并注册到 input_class，失败直接返回。
 *          注册成功后置 EV_SYN、清除 KEY_RESERVED 能力位、清理未声明类型的
 *          残留位图，并在驱动未指定时估算 hint_events_per_packet。接着初始化
 *          自动重复定时器，若 REP_DELAY/REP_PERIOD 都未设置则填默认 250/33；
 *          未提供键码钩子时装上默认实现。再在 ops_lock 下把 users 置 0，并累加
 *          各已支持事件类型上已连接处理器的数量；若有处理器且设备提供 open
 *          回调则调用它。最后把设备加入全局 dev_list。
 *
 * @param[in,out] dev 待注册的输入设备
 *
 * @return 0 成功；VMM_ERR_FAIL 参数非法；VMM_ERR_OVERFLOW 名称过长；其他为
 *         设备注册错误码或 open 回调返回值
 */

int input_register_device(input_device_t *dev)
{
    int         i, rc;
    irq_flags_t flags, flags1;

    if (!(dev && dev->phys && dev->name)) {
        return VMM_ERR_FAIL;
    }

    if (strlcpy(dev->dev.name, dev->phys, sizeof(dev->dev.name)) >= sizeof(dev->dev.name)) {
        return VMM_ERR_OVERFLOW;
    }

    vmm_device_driver_set_data(&dev->dev, dev);

    dev->dev.class = &input_class;
    rc             = vmm_device_driver_register_device(&dev->dev);

    if (rc) {
        return rc;
    }

    /* Every input device generates EV_SYN/SYN_REPORT events. */
    __set_bit(EV_SYN, dev->evbit);

    /* KEY_RESERVED is not supposed to be transmitted to userspace. */
    __clear_bit(KEY_RESERVED, dev->keybit);

    /* Make sure that bitmasks not mentioned in dev->evbit are clean. */
    input_cleanse_bitmasks(dev);

    if (!dev->hint_events_per_packet) {
        dev->hint_events_per_packet = input_estimate_events_per_packet(dev);
    }

    /* If delay and period are pre-set by the driver, then autorepeating
     * is handled by the driver itself and we don't do it in input.c.
     */
    INIT_TIMER_EVENT(&dev->repeat_ev, input_repeat_key, dev);

    if (!dev->rep[REP_DELAY] && !dev->rep[REP_PERIOD]) {
        dev->rep[REP_DELAY]  = 250;
        dev->rep[REP_PERIOD] = 33;
    }

    if (!dev->getkeycode) {
        dev->getkeycode = input_default_getkeycode;
    }

    if (!dev->setkeycode) {
        dev->setkeycode = input_default_setkeycode;
    }

    vmm_spin_lock_irq_save(&dev->ops_lock, flags);
    dev->users = 0;

    for (i = 0; i < EV_CNT; i++) {
        if (!test_bit(i, &dev->evbit[0])) {
            continue;
        }

        vmm_spin_lock_irq_save(&ictrl.hnd_conn_lock[i], flags1);
        dev->users += ictrl.hnd_conn_count[i];
        vmm_spin_unlock_irq_restore(&ictrl.hnd_conn_lock[i], flags1);
    }

    if (dev->users && dev->open) {
        rc = dev->open(dev);
    }

    vmm_spin_unlock_irq_restore(&dev->ops_lock, flags);

    vmm_spin_lock_irq_save(&ictrl.dev_list_lock, flags);
    list_add_tail(&dev->head, &ictrl.dev_list);
    vmm_spin_unlock_irq_restore(&ictrl.dev_list_lock, flags);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(input_register_device);

/**
 * @brief 注销输入设备并清理核心侧状态
 *
 * @details dev 为空返回 VMM_ERR_FAIL。否则先在 dev_list_lock 下把设备从全局
 *          链表摘除，停止自动重复定时器；再在 ops_lock 下，若有用户且提供
 *          close 回调，则把 users 清零并调用 close。最后注销底层的 vmm 设备并
 *          返回其结果。
 *
 * @param[in,out] dev 待注销的设备
 *
 * @return 0 成功，VMM_ERR_FAIL 参数为空，其他为底层注销错误码
 */

int input_unregister_device(input_device_t *dev)
{
    irq_flags_t flags;

    if (!dev) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&ictrl.dev_list_lock, flags);
    list_del(&dev->head);
    vmm_spin_unlock_irq_restore(&ictrl.dev_list_lock, flags);

    vmm_timer_event_stop(&dev->repeat_ev);

    vmm_spin_lock_irq_save(&dev->ops_lock, flags);

    if (dev->users && dev->close) {
        dev->users = 0;
        dev->close(dev);
    }

    vmm_spin_unlock_irq_restore(&dev->ops_lock, flags);

    return vmm_device_driver_unregister_device(&dev->dev);
}

VMM_ERR_XPORT_SYMBOL(input_unregister_device);

/**
 * @brief 为所有仍处于按下状态的按键补发松开事件
 *
 * @details 调用者必须已持有 dev->event_lock（见函数上方注释）。设备支持 EV_KEY
 *          时遍历 0～KEY_MAX，对既受支持又确实按下的码清除按下位并经
 *          input_pass_event 上报 value=0；遍历结束后统一补发一次 SYN_REPORT。
 *          用于挂起/恢复等场景，避免恢复后出现"卡键"。
 *
 * @param[in,out] dev 输入设备
 */
static void input_device_release_keys(input_device_t *dev)
{
    int code;

    if (is_event_supported(EV_KEY, dev->evbit, EV_MAX)) {
        for (code = 0; code <= KEY_MAX; code++) {
            if (is_event_supported(code, dev->keybit, KEY_MAX) && __test_and_clear_bit(code, dev->key)) {
                input_pass_event(dev, EV_KEY, code, 0);
            }
        }

        input_pass_event(dev, EV_SYN, SYN_REPORT, 1);
    }
}

/**
 * @brief 重置设备的事件状态（挂起/恢复或重新打开时使用）
 *
 * @details dev 为空直接返回。在 dev->ops_lock 下，仅当设备有用户（users 非零）
 *          时才动作：先 input_device_toggle(dev, TRUE) 回放 LED/SND/重复参数，
 *          再在 dev->event_lock 下调用 input_device_release_keys 松开所有按键。
 *
 * @param[in,out] dev 输入设备
 */

void input_reset_device(input_device_t *dev)
{
    irq_flags_t flags, flags1;

    if (!dev) {
        return;
    }

    vmm_spin_lock_irq_save(&dev->ops_lock, flags);

    if (dev->users) {
        input_device_toggle(dev, TRUE);

        /* Keys that have been pressed at suspend time are unlikely
         * to be still pressed when we resume.
         */
        vmm_spin_lock_irq_save(&dev->event_lock, flags1);
        input_device_release_keys(dev);
        vmm_spin_unlock_irq_restore(&dev->event_lock, flags1);
    }

    vmm_spin_unlock_irq_restore(&dev->ops_lock, flags);
}

VMM_ERR_XPORT_SYMBOL(input_reset_device);

/**
 * @brief 请求设备冲刷其内部事件队列
 *
 * @details dev 为空返回 VMM_ERR_FAIL；设备未提供 flush 回调时直接返回 VMM_OK；
 *          否则在 dev->ops_lock 保护下调用 dev->flush 并返回其结果。
 *
 * @param[in,out] dev 输入设备
 *
 * @return 0 成功或无 flush 回调；VMM_ERR_FAIL 参数为空；其他为 flush 返回值
 */

int input_flush_device(input_device_t *dev)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    if (!dev) {
        return VMM_ERR_FAIL;
    }

    if (dev->flush) {
        vmm_spin_lock_irq_save(&dev->ops_lock, flags);
        rc = dev->flush(dev);
        vmm_spin_unlock_irq_restore(&dev->ops_lock, flags);
    }

    return rc;
}

VMM_ERR_XPORT_SYMBOL(input_flush_device);

/**
 * @brief 按设备名（phys）在 input_class 中查找输入设备
 *
 * @details 调用 vmm_device_driver_class_find_device_by_name 查找底层设备，未找到
 *          返回 NULL；找到后取出其私有数据，即注册时写入的 input_device_t。
 *
 * @param[in] phys 设备名（注册时由 dev->phys 复制而来）
 *
 * @return 对应设备指针，未找到返回 NULL
 */

input_device_t *input_find_device(const char *phys)
{
    vmm_device_t *dev;

    dev = vmm_device_driver_class_find_device_by_name(&input_class, phys);

    if (!dev) {
        return NULL;
    }

    return vmm_device_driver_get_data(dev);
}

VMM_ERR_XPORT_SYMBOL(input_find_device);

struct input_iterate_device_priv {
    void *data;
    int (*fn)(input_device_t *dev, void *data);
};

/**
 * @brief 设备迭代回调适配器：把 vmm 设备转换为输入设备后转发
 *
 * @details data 指向 input_iterate_device 在栈上构造的
 *          input_iterate_device_priv，内含用户回调 fn 与用户数据。函数取出 vmm
 *          设备的私有数据作为 input_device_t，再调用 p->fn(idev, p->data)，返回
 *          值原样透传（非 0 可让迭代提前结束，取决于底层迭代器约定）。
 *
 * @param[in] dev 底层 vmm 设备
 * @param[in] data 指向 input_iterate_device_priv
 *
 * @return 用户回调的返回值
 */

static int __input_iterate_device(vmm_device_t *dev, void *data)
{
    struct input_iterate_device_priv *p    = data;
    input_device_t                   *idev = vmm_device_driver_get_data(dev);

    return p->fn(idev, p->data);
}

/**
 * @brief 遍历 input_class 中的输入设备
 *
 * @details fn 为空返回 VMM_ERR_INVALID。把 start（可为 NULL，表示从头开始）转换
 *          为底层 vmm 设备作为迭代起点，封装用户回调与数据后调用
 *          vmm_device_driver_class_device_iterate。
 *
 * @param[in] start 起始设备，NULL 表示从第一个开始
 * @param[in] data 传给 fn 的用户数据
 * @param[in] fn 遍历回调，返回非 0 时的语义由底层迭代器决定
 *
 * @return 0 成功，VMM_ERR_INVALID 表示 fn 为空，其他为底层迭代器返回值
 */

int input_iterate_device(input_device_t *start, void *data, int (*fn)(input_device_t *dev, void *data))
{
    vmm_device_t                    *st = (start) ? &start->dev : NULL;
    struct input_iterate_device_priv p;

    if (!fn) {
        return VMM_ERR_INVALID;
    }

    p.data = data;
    p.fn   = fn;

    return vmm_device_driver_class_device_iterate(&input_class, st, &p, __input_iterate_device);
}

VMM_ERR_XPORT_SYMBOL(input_iterate_device);

/**
 * @brief 统计已注册的输入设备数量
 *
 * @details 直接返回 vmm_device_driver_class_device_count(&input_class) 的结果。
 *
 * @return 设备数量
 */

uint32_t input_count_device(void)
{
    return vmm_device_driver_class_device_count(&input_class);
}

VMM_ERR_XPORT_SYMBOL(input_count_device);

/**
 * @brief 注册一个输入事件处理器
 *
 * @details 要求 ihnd、ihnd->name、ihnd->event 均非空，否则返回 VMM_ERR_FAIL。
 *          在 ictrl.hnd_list_lock 下检查全局处理器链表，若已有同名处理器则返回
 *          VMM_ERR_FAIL。否则初始化 ihnd->head、把 connected 置 FALSE、初始化
 *          每个事件类型的 conn_head 链表，最后把处理器加入 hnd_list 尾部。
 *
 * @param[in,out] ihnd 待注册的处理器
 *
 * @return VMM_OK 成功，VMM_ERR_FAIL 表示参数非法或名称重复
 */

int input_register_handler(struct input_handler *ihnd)
{
    int                   i;
    bool                  found;
    irq_flags_t           flags;
    double_list_t        *l;
    struct input_handler *ih;

    if (!(ihnd && ihnd->name && ihnd->event)) {
        return VMM_ERR_FAIL;
    }

    ih    = NULL;
    found = FALSE;

    vmm_spin_lock_irq_save(&ictrl.hnd_list_lock, flags);

    list_for_each(l, &ictrl.hnd_list)
    {
        ih = list_entry(l, struct input_handler, head);

        if (strcmp(ih->name, ihnd->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);
        return VMM_ERR_FAIL;
    }

    INIT_LIST_HEAD(&ihnd->head);
    ihnd->connected = FALSE;

    for (i = 0; i < EV_CNT; i++) {
        INIT_LIST_HEAD(&ihnd->conn_head[i]);
    }

    list_add_tail(&ihnd->head, &ictrl.hnd_list);

    vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(input_register_handler);

/**
 * @brief 注销一个输入事件处理器
 *
 * @details ihnd 为空或全局处理器链表为空时返回 VMM_ERR_FAIL。在
 *          ictrl.hnd_list_lock 下按名称查找处理器，未找到返回 VMM_ERR_NOTAVAIL；
 *          找到后从链表摘除并返回 VMM_OK。函数不会处理 connected 状态，调用者
 *          需先自行断开连接。
 *
 * @param[in] ihnd 待注销的处理器
 *
 * @return VMM_OK 成功，VMM_ERR_FAIL 参数为空或链表为空，VMM_ERR_NOTAVAIL 未找到
 */

int input_unregister_handler(struct input_handler *ihnd)
{
    bool                  found;
    irq_flags_t           flags;
    double_list_t        *l;
    struct input_handler *ih;

    if (!ihnd) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&ictrl.hnd_list_lock, flags);

    if (list_empty(&ictrl.hnd_list)) {
        vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);
        return VMM_ERR_FAIL;
    }

    ih    = NULL;
    found = FALSE;
    list_for_each(l, &ictrl.hnd_list)
    {
        ih = list_entry(l, struct input_handler, head);

        if (strcmp(ih->name, ihnd->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);
        return VMM_ERR_NOTAVAIL;
    }

    list_del(&ih->head);

    vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(input_unregister_handler);

/**
 * @brief 把处理器接入全局事件分发，并打开匹配的输入设备
 *
 * @details ihnd 为空或已 connected 时返回 VMM_ERR_FAIL。对处理器 evbit 中每个
 *          已置位的事件类型 i：在 ictrl.hnd_conn_lock[i] 下初始化并挂入
 *          ictrl.hnd_conn[i]、把 ictrl.hnd_conn_count[i] 加一；再在 dev_list_lock
 *          下遍历所有支持该类型的设备，逐个在 ops_lock 内于首个用户到来时调用
 *          dev->open（失败仅打印，不中断流程），随后把 dev->users 加一。全部
 *          处理完后把 connected 置 TRUE 并返回 VMM_OK。
 *
 * @param[in,out] ihnd 待连接的处理器
 *
 * @return VMM_OK 成功，VMM_ERR_FAIL 表示参数为空或已连接
 */

int input_connect_handler(struct input_handler *ihnd)
{
    int             i, rc;
    irq_flags_t     flags, flags1;
    double_list_t  *l;
    input_device_t *dev;

    if (!ihnd || ihnd->connected) {
        return VMM_ERR_FAIL;
    }

    for (i = 0; i < EV_CNT; i++) {
        if (!test_bit(i, &ihnd->evbit[0])) {
            continue;
        }

        vmm_spin_lock_irq_save(&ictrl.hnd_conn_lock[i], flags);
        INIT_LIST_HEAD(&ihnd->conn_head[i]);
        list_add_tail(&ihnd->conn_head[i], &ictrl.hnd_conn[i]);
        ictrl.hnd_conn_count[i]++;
        vmm_spin_unlock_irq_restore(&ictrl.hnd_conn_lock[i], flags);

        vmm_spin_lock_irq_save(&ictrl.dev_list_lock, flags);
        list_for_each(l, &ictrl.dev_list)
        {
            dev = list_entry(l, input_device_t, head);

            if (!test_bit(i, &dev->evbit[0])) {
                continue;
            }

            vmm_spin_lock_irq_save(&dev->ops_lock, flags1);

            if (!dev->users && dev->open) {
                rc = dev->open(dev);

                if (rc) {
                    vmm_printf("%s: failed to open %s", __func__, dev->phys);
                }
            }

            dev->users++;
            vmm_spin_unlock_irq_restore(&dev->ops_lock, flags1);
        }
        vmm_spin_unlock_irq_restore(&ictrl.dev_list_lock, flags);
    }

    ihnd->connected = TRUE;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(input_connect_handler);

/**
 * @brief 断开处理器与全局事件分发的连接，并关闭不再使用的设备
 *
 * @details ihnd 为空或未连接时返回 VMM_ERR_FAIL。对处理器 evbit 中每个事件
 *          类型：在 ictrl.hnd_conn_lock[i] 下把 conn_head[i] 从 ictrl.hnd_conn[i]
 *          摘除并把 hnd_conn_count[i] 减一（计数为零时不减，避免下溢）；再在
 *          dev_list_lock 下遍历支持该类型的设备，当 users 恰为 1 且提供 close
 *          回调时调用 close，随后在 users 非零时减一。最后把 connected 置 FALSE。
 *
 * @param[in,out] ihnd 待断开的处理器
 *
 * @return VMM_OK 成功，VMM_ERR_FAIL 表示参数为空或未连接
 */

int input_disconnect_handler(struct input_handler *ihnd)
{
    int             i;
    irq_flags_t     flags, flags1;
    double_list_t  *l;
    input_device_t *dev;

    if (!ihnd || !ihnd->connected) {
        return VMM_ERR_FAIL;
    }

    for (i = 0; i < EV_CNT; i++) {
        if (!test_bit(i, &ihnd->evbit[0])) {
            continue;
        }

        vmm_spin_lock_irq_save(&ictrl.hnd_conn_lock[i], flags);
        list_del(&ihnd->conn_head[i]);

        if (ictrl.hnd_conn_count[i]) {
            ictrl.hnd_conn_count[i]--;
        }

        vmm_spin_unlock_irq_restore(&ictrl.hnd_conn_lock[i], flags);

        vmm_spin_lock_irq_save(&ictrl.dev_list_lock, flags);
        list_for_each(l, &ictrl.dev_list)
        {
            dev = list_entry(l, input_device_t, head);

            if (!test_bit(i, &dev->evbit[0])) {
                continue;
            }

            vmm_spin_lock_irq_save(&dev->ops_lock, flags1);

            if ((dev->users == 1) && dev->close) {
                dev->close(dev);
            }

            if (dev->users) {
                dev->users--;
            }

            vmm_spin_unlock_irq_restore(&dev->ops_lock, flags1);
        }
        vmm_spin_unlock_irq_restore(&ictrl.dev_list_lock, flags);
    }

    ihnd->connected = FALSE;

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(input_disconnect_handler);

/**
 * @brief 按名称查找已注册的输入处理器
 *
 * @details name 为空返回 NULL。在 ictrl.hnd_list_lock 下线性遍历 hnd_list 比较
 *          名称，找到即返回其地址，否则返回 NULL。
 *
 * @param[in] name 处理器名称
 *
 * @return 命中的处理器指针，未找到返回 NULL
 */

struct input_handler *input_find_handler(const char *name)
{
    bool                  found;
    irq_flags_t           flags;
    double_list_t        *l;
    struct input_handler *ihnd;

    if (!name) {
        return NULL;
    }

    found = FALSE;
    ihnd  = NULL;

    vmm_spin_lock_irq_save(&ictrl.hnd_list_lock, flags);

    list_for_each(l, &ictrl.hnd_list)
    {
        ihnd = list_entry(l, struct input_handler, head);

        if (strcmp(ihnd->name, name) == 0) {
            found = TRUE;
            break;
        }
    }

    vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);

    if (!found) {
        return NULL;
    }

    return ihnd;
}

VMM_ERR_XPORT_SYMBOL(input_find_handler);

/**
 * @brief 按下标取已注册的输入处理器
 *
 * @details index 为负返回 NULL。在 ictrl.hnd_list_lock 下遍历 hnd_list，用递减
 *          计数的方式定位第 index 个（从 0 开始）处理器；超出范围返回 NULL。
 *
 * @param[in] index 处理器下标（从 0 开始）
 *
 * @return 对应处理器指针，越界返回 NULL
 */

struct input_handler *input_get_handler(int index)
{
    bool                  found;
    irq_flags_t           flags;
    double_list_t        *l;
    struct input_handler *ret;

    if (index < 0) {
        return NULL;
    }

    ret   = NULL;
    found = FALSE;

    vmm_spin_lock_irq_save(&ictrl.hnd_list_lock, flags);

    list_for_each(l, &ictrl.hnd_list)
    {
        ret = list_entry(l, struct input_handler, head);

        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);

    if (!found) {
        return NULL;
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(input_get_handler);

/**
 * @brief 统计已注册的输入处理器数量
 *
 * @details 在 ictrl.hnd_list_lock 保护下遍历 hnd_list 计数，返回累加结果。
 *
 * @return 处理器数量
 */

uint32_t input_count_handler(void)
{
    uint32_t       retval = 0;
    irq_flags_t    flags;
    double_list_t *l;

    vmm_spin_lock_irq_save(&ictrl.hnd_list_lock, flags);

    list_for_each(l, &ictrl.hnd_list)
    {
        retval++;
    }

    vmm_spin_unlock_irq_restore(&ictrl.hnd_list_lock, flags);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(input_count_handler);

/**
 * @brief 输入核心模块初始化：初始化全局控制块并注册设备类
 *
 * @details 先整体清零 ictrl，再初始化设备链表与处理器链表及其自旋锁；随后对
 *          0～EV_CNT-1 的每个事件类型初始化连接锁、连接链表并把连接计数清零。
 *          最后向设备驱动框架注册 input_class，并返回其结果。
 *
 * @return 0 成功，非 0 为注册设备类的错误码
 */

static int __init input_init(void)
{
    int i;

    memset(&ictrl, 0, sizeof(input_ctrl_t));

    INIT_SPIN_LOCK(&ictrl.dev_list_lock);
    INIT_LIST_HEAD(&ictrl.dev_list);
    INIT_SPIN_LOCK(&ictrl.hnd_list_lock);
    INIT_LIST_HEAD(&ictrl.hnd_list);

    for (i = 0; i < EV_CNT; i++) {
        INIT_SPIN_LOCK(&ictrl.hnd_conn_lock[i]);
        INIT_LIST_HEAD(&ictrl.hnd_conn[i]);
        ictrl.hnd_conn_count[i] = 0;
    }

    return vmm_device_driver_register_class(&input_class);
}

/**
 * @brief 输入核心模块退出：注销设备类
 *
 * @details 调用 vmm_device_driver_unregister_class 注销 input_class，不做其他
 *          资源回收（假定调用前设备与处理器均已注销）。
 */

static void input_exit(void)
{
    vmm_device_driver_unregister_class(&input_class);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
