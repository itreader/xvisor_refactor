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
 * @file ps2_emu.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief PS/2 键盘/鼠标设备模拟
 *
 * @details 本源文件实现 PS/2 设备公共队列（数据入队、出队、复位）以及键盘、
 *          鼠标两套命令状态机：键盘处理扫描码集切换、指示灯、回显等命令，
 *          鼠标处理缩放、分辨率、采样率、回环与 IMPS/2、IMEX 探测。宿主输入
 *          事件由虚拟输入设备 vmm_vkeyboard/vmm_vmouse 回调送入。
 *
 * The source has been largely adapted from QEMU hw/input/ps2.c
 *
 * QEMU PS/2 keyboard/mouse emulation
 *
 * Copyright (c) 2003 Fabrice Bellard
 *
 * The original code is licensed under the GPL.
 */

#include <emu/input/ps2_emu.h>
#include <vio/vmm_virtual_input.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

/** 模块静态描述信息；本模块无初始/退出函数，仅导出 PS/2 符号供控制器模拟器使用 */
#define MODULE_DESC      "PS/2 Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (PS2_EMU_IPRIORITY)
#define MODULE_INIT      NULL
#define MODULE_EXIT      NULL

/* ===== PS/2 Queue APIs ===== */

/**
 * @brief          把一个应答/数据字节压入 PS/2 设备的输出队列
 *
 * @param[in]      s  PS/2 设备公共状态指针，为空时直接返回
 * @param[in]      b  待入队的字节
 *
 * @details        队列满（count 达到 PS2_EMU_QUEUE_SIZE）时丢弃该字节；
 *                 入队成功后通过 update_irq 回调把中断电平置为 1，通知
 *                 控制器侧数据已就绪。
 *
 * @note           整个过程在 state 自旋锁（关中断）保护下进行。
 */
void ps2_emu_queue(struct ps2_emu_state *s, int b)
{
    irq_flags_t           flags;
    struct ps2_emu_queue *q;

    if (!s) {
        return;
    }

    vmm_spin_lock_irq_save(&s->lock, flags);

    q = &s->queue;

    if (q->count >= PS2_EMU_QUEUE_SIZE) {
        vmm_spin_unlock_irq_restore(&s->lock, flags);
        return;
    }

    q->data[q->wptr] = b;

    if (++q->wptr == PS2_EMU_QUEUE_SIZE) {
        q->wptr = 0;
    }

    q->count++;

    vmm_spin_unlock_irq_restore(&s->lock, flags);

    if (s->update_irq) {
        s->update_irq(s->update_arg, 1);
    }
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_queue);

/**
 * @brief          从 PS/2 设备输出队列取出一个字节
 *
 * @param[in]      s  PS/2 设备公共状态指针
 *
 * @return         队首字节；s 为空时返回 0；队列已空时返回上一个字节
 *                 （rptr 的前一格，供 EMM386 之类的驱动重复读取）
 *
 * @details        真正取走数据（count 减 1）后，先通过 update_irq 拉低中断，
 *                 再按队列是否仍有数据重新抬高中断，从而在控制器侧形成
 *                 一次电平跳变。
 *
 * @note           队列为空时重复返回旧数据；本实现没有定时器配合，时序并不精确。
 */
uint32_t ps2_emu_read_data(struct ps2_emu_state *s)
{
    uint32_t              val;
    int                   index, level = 0;
    bool                  update = FALSE;
    irq_flags_t           flags;
    struct ps2_emu_queue *q;

    if (!s) {
        return 0;
    }

    vmm_spin_lock_irq_save(&s->lock, flags);

    q = &s->queue;

    if (q->count == 0) {
        /* NOTE: if no data left, we return the
         * last keyboard one (needed for EMM386)
         */
        /* XXX: need a timer to do things correctly */
        index = q->rptr - 1;

        if (index < 0) {
            index = PS2_EMU_QUEUE_SIZE - 1;
        }

        val = q->data[index];
    } else {
        val = q->data[q->rptr];

        if (++q->rptr == PS2_EMU_QUEUE_SIZE) {
            q->rptr = 0;
        }

        q->count--;
        update = TRUE;
        level  = q->count != 0;
    }

    vmm_spin_unlock_irq_restore(&s->lock, flags);

    if (update && s->update_irq) {
        /* reading deasserts IRQ */
        s->update_irq(s->update_arg, 0);
        /* reassert IRQs if data left */
        s->update_irq(s->update_arg, level);
    }

    return val;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_read_data);

/**
 * @brief          查询 PS/2 设备输出队列中待取数据的字节数
 *
 * @param[in]      s  PS/2 设备公共状态指针
 *
 * @return         队列当前计数 s->queue.count
 */
static int ps2_emu_queue_count(struct ps2_emu_state *s)
{
    int         ret;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&s->lock, flags);
    ret = s->queue.count;
    vmm_spin_unlock_irq_restore(&s->lock, flags);

    return ret;
}

/**
 * @brief          读取 PS/2 设备的待续写命令状态
 *
 * @param[in]      s  PS/2 设备公共状态指针
 *
 * @return         s->write_cmd：-1 表示下一条数据就是设备命令本身，
 *                 其他值表示正在等待该命令的数据参数
 */
static int32_t ps2_emu_get_write_cmd(struct ps2_emu_state *s)
{
    int32_t     ret;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&s->lock, flags);
    ret = s->write_cmd;
    vmm_spin_unlock_irq_restore(&s->lock, flags);

    return ret;
}

/**
 * @brief          设置 PS/2 设备的待续写命令状态
 *
 * @param[in]      s          PS/2 设备公共状态指针
 * @param[in]      write_cmd  新的命令状态：设备命令编号，或 -1 表示无待处理参数
 */
static void ps2_emu_set_write_cmd(struct ps2_emu_state *s, int32_t write_cmd)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&s->lock, flags);
    s->write_cmd = write_cmd;
    vmm_spin_unlock_irq_restore(&s->lock, flags);
}

/**
 * @brief          复位 PS/2 设备公共状态：清空队列并把中断拉低
 *
 * @param[in,out]  s  PS/2 设备公共状态指针，write_cmd 置为 -1，队列的读写指针
 *                   与计数全部清零
 *
 * @details        锁外再通过 update_irq 回调上报电平 0，使控制器侧的
 *                 输出缓冲非空中断随之撤销。
 */
static void ps2_emu_common_reset(struct ps2_emu_state *s)
{
    irq_flags_t           flags;
    struct ps2_emu_queue *q;

    vmm_spin_lock_irq_save(&s->lock, flags);

    s->write_cmd = -1;
    q            = &s->queue;
    q->rptr      = 0;
    q->wptr      = 0;
    q->count     = 0;

    vmm_spin_unlock_irq_restore(&s->lock, flags);

    if (s->update_irq) {
        s->update_irq(s->update_arg, 0);
    }
}

/* ===== Keyboard Emulation APIs ===== */

/** @brief PC 扫描码到原始扫描码的转换表，用于扫描码集 2（未开启转换时） */
/* Table to convert from PC scancodes to raw scancodes.  */
static const unsigned char ps2_raw_keycode[128] = {
    0,   118, 22,  30,  38,  37,  46,  54,  61, 62,  70, 69, 78, 85, 102, 13, 21, 29,  36,  45,  44,  53,  60,  67,  68,  77,
    84,  91,  90,  20,  28,  27,  35,  43,  52, 51,  59, 66, 75, 76, 82,  14, 18, 93,  26,  34,  33,  42,  50,  49,  58,  65,
    73,  74,  89,  124, 17,  41,  88,  5,   6,  4,   12, 3,  11, 2,  10,  1,  9,  119, 126, 108, 117, 125, 123, 107, 115, 116,
    121, 105, 114, 122, 112, 113, 127, 96,  97, 120, 7,  15, 23, 31, 39,  47, 55, 63,  71,  79,  86,  94,  8,   16,  24,  32,
    40,  48,  56,  64,  72,  80,  87,  111, 19, 25,  57, 81, 83, 92, 95,  98, 99, 100, 101, 103, 104, 106, 109, 110};
/** @brief PC 扫描码到原始扫描码的转换表，用于扫描码集 3 */
static const unsigned char ps2_raw_keycode_set3[128] = {
    0,   8,   22,  30,  38,  37,  46,  54,  61, 62, 70, 69, 78, 85, 102, 13, 21, 29,  36,  45,  44,  53,  60,  67,  68,  77,
    84,  91,  90,  17,  28,  27,  35,  43,  52, 51, 59, 66, 75, 76, 82,  14, 18, 92,  26,  34,  33,  42,  50,  49,  58,  65,
    73,  74,  89,  126, 25,  41,  20,  7,   15, 23, 31, 39, 47, 2,  63,  71, 79, 118, 95,  108, 117, 125, 132, 107, 115, 116,
    124, 105, 114, 122, 112, 113, 127, 96,  97, 86, 94, 15, 23, 31, 39,  47, 55, 63,  71,  79,  86,  94,  8,   16,  24,  32,
    40,  48,  56,  64,  72,  80,  87,  111, 19, 25, 57, 81, 83, 92, 95,  98, 99, 100, 101, 103, 104, 106, 109, 110};

/**
 * @brief          把一个按键事件转换成 PS/2 扫描码并压入键盘队列
 *
 * @param[in]      k        键盘状态指针，提供 translate 与 scancode_set，
 *                          数据经其 state 队列送出
 * @param[in]      keycode  按键码：bit7 为 0 表示按下、1 表示松开，
 *                          bit6-0 为已转换成 PC 格式的扫描码
 *
 * @details        当未启用扫描码转换、keycode 小于 0xe0 且扫描码集大于 1 时：
 *                 松开事件先入队 0xf0 前缀，再按扫描码集 2 或 3 查转换表把
 *                 PC 扫描码换成原始扫描码；其他情况（含扫描码集 1，本实现
 *                 尚未支持）直接把 keycode 入队。
 *
 * @note           调用前必须已经持有键盘锁。
 */
static void __ps2_emu_keyboard_event(struct ps2_emu_keyboard *k, int keycode)
{
    /* XXX: add support for scancode set 1 */
    if (!k->translate && keycode < 0xe0 && k->scancode_set > 1) {
        if (keycode & 0x80) {
            ps2_emu_queue(&k->state, 0xf0);
        }

        if (k->scancode_set == 2) {
            keycode = ps2_raw_keycode[keycode & 0x7f];
        } else if (k->scancode_set == 3) {
            keycode = ps2_raw_keycode_set3[keycode & 0x7f];
        }
    }

    ps2_emu_queue(&k->state, keycode);
}

/**
 * @brief          虚拟键盘事件回调：加锁后把按键送入 PS/2 键盘模型
 *
 * @param[in]      vkbd     虚拟键盘设备，其 private 字段为 ps2_emu_keyboard
 * @param[in]      keycode  按键码，语义见 __ps2_emu_keyboard_event()
 * @param[in]      key      虚拟键值（VKEY 索引），本回调未使用
 *
 * @details        持有 k->lock 调用 __ps2_emu_keyboard_event()，扫描码入队
 *                 过程中可能通过 state 的 update_irq 回调拉起中断。
 */
static void ps2_emu_keyboard_event(struct vmm_vkeyboard *vkbd, int keycode, int key)
{
    irq_flags_t              flags;
    struct ps2_emu_keyboard *k = vmm_vkeyboard_private(vkbd);

    vmm_spin_lock_irq_save(&k->lock, flags);
    __ps2_emu_keyboard_event(k, keycode);
    vmm_spin_unlock_irq_restore(&k->lock, flags);
}

/**
 * @brief          分配并初始化一个 PS/2 键盘模拟实例
 *
 * @param[in]      name        虚拟键盘设备名；为空时不分配
 * @param[in]      update_irq  队列数据变化时的中断更新回调，可为 NULL
 * @param[in]      update_arg  传给 update_irq 的上下文（通常是控制器状态）
 *
 * @return         成功返回键盘实例指针；name 为空、内存不足或虚拟键盘创建
 *                 失败返回 NULL
 *
 * @details        初始化键盘锁与队列锁，把中断回调存入 state，扫描码集默认
 *                 设为 2（AT），并注册 ps2_emu_keyboard_event 作为虚拟键盘
 *                 事件回调。虚拟键盘创建失败时会释放已分配的实例。
 */
struct ps2_emu_keyboard *ps2_emu_alloc_keyboard(const char *name, void (*update_irq)(void *, int), void *update_arg)
{
    struct ps2_emu_keyboard *k;

    if (!name) {
        return NULL;
    };

    k = vmm_zalloc(sizeof(struct ps2_emu_keyboard));

    if (!k) {
        return NULL;
    }

    INIT_SPIN_LOCK(&k->lock);
    INIT_SPIN_LOCK(&k->state.lock);
    k->state.update_irq = update_irq;
    k->state.update_arg = update_arg;
    k->scancode_set     = 2;

    k->keyboard         = vmm_vkeyboard_create(name, ps2_emu_keyboard_event, k);

    if (!k->keyboard) {
        vmm_free(k);
        return NULL;
    }

    return k;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_alloc_keyboard);

/**
 * @brief          销毁 PS/2 键盘实例并释放其内存
 *
 * @param[in]      k  待释放的键盘实例指针
 *
 * @return         k 为空返回 VMM_ERR_INVALID，否则返回 vmm_vkeyboard_destroy() 的结果
 *
 * @note           无论虚拟键盘销毁是否成功都会释放 k 本身。
 */
int ps2_emu_free_keyboard(struct ps2_emu_keyboard *k)
{
    int rc;

    if (!k) {
        return VMM_ERR_INVALID;
    }

    rc = vmm_vkeyboard_destroy(k->keyboard);
    vmm_free(k);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_free_keyboard);

/**
 * @brief          硬复位 PS/2 键盘：清空队列并回到初始扫描配置
 *
 * @param[in]      k  键盘实例指针
 *
 * @return         k 为空返回 VMM_ERR_INVALID，否则返回 VMM_OK
 *
 * @details        在 ps2_emu_common_reset() 的基础上把 scan_enabled、
 *                 translate、scancode_set 全部清零，即停止扫描、关闭扫描
 *                 码转换并把扫描码集复位为 0。
 */
int ps2_emu_reset_keyboard(struct ps2_emu_keyboard *k)
{
    irq_flags_t flags;

    if (!k) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&k->lock, flags);

    ps2_emu_common_reset(&k->state);
    k->scan_enabled = 0;
    k->translate    = 0;
    k->scancode_set = 0;

    vmm_spin_unlock_irq_restore(&k->lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_reset_keyboard);

/* Note: This function must be called with keyboard lock held */
/**
 * @brief          记录键盘指示灯状态并同步到虚拟键盘设备
 *
 * @param[in]      k         键盘实例指针，指示灯状态存入其 ledstate 字段
 * @param[in]      ledstate  指示灯位图（Scroll/Num/Caps Lock）
 */
static void __ps2_emu_set_ledstate(struct ps2_emu_keyboard *k, int ledstate)
{
    k->ledstate = ledstate;
    vmm_vkeyboard_set_ledstate(k->keyboard, ledstate);
}

/* Note: This function must be called with keyboard lock held */
/**
 * @brief          软复位键盘：恢复到上电后的默认扫描配置
 *
 * @param[in]      k  键盘实例指针：使能扫描、扫描码集置为 2（AT），
 *                   并把指示灯全部关闭
 *
 * @details        与 ps2_emu_reset_keyboard() 的硬复位不同，本函数不清空
 *                 输出队列、也不关闭扫描（scan_enabled 置 1）。
 */
static void __ps2_emu_soft_reset_keyboard(struct ps2_emu_keyboard *k)
{
    k->scan_enabled = 1;
    k->scancode_set = 2;
    __ps2_emu_set_ledstate(k, 0);
}

/**
 * @brief          键盘命令状态机：处理控制器发往键盘的数据字节
 *
 * @param[in]      k    键盘实例指针
 * @param[in]      val  键盘命令或其数据参数（KBD_CMD_* 取值）
 *
 * @return         k 为空返回 VMM_ERR_INVALID，否则返回 VMM_OK
 *
 * @details        先取 state 的 write_cmd 判定当前阶段：
 *                 - -1（无待处理参数）时把 val 当作命令本身处理：0x00 回 ACK、
 *                   0x05 回 RESEND、回显 0xEE、读 ID（按是否启用转换回 0x41 或
 *                   0x83，模拟 MF2 AT 键盘）、使能扫描、软复位并开关扫描，
 *                   设置扫描码集/指示灯/速率时记下 write_cmd 等待下一字节，
 *                   其余命令一律回 ACK；
 *                 - 其他值时把 val 当作该命令的数据参数：设置扫描码集
 *                   （val 为 0 表示读取当前集，通过按键事件上报对应扫描码）、
 *                   设置指示灯、设置速率（仅回 ACK，不改变行为），完成后把
 *                   write_cmd 恢复为 -1。
 *                 非法命令同样回 ACK。
 *
 * @note           整个处理过程持有 k->lock，入队可能经 update_irq 拉起中断。
 */
int ps2_emu_write_keyboard(struct ps2_emu_keyboard *k, int val)
{
    irq_flags_t flags;

    if (!k) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&k->lock, flags);

    switch (ps2_emu_get_write_cmd(&k->state)) {
        default:
        case -1:
            switch (val) {
                case 0x00:
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;

                case 0x05:
                    ps2_emu_queue(&k->state, KBD_REPLY_RESEND);
                    break;

                case KBD_CMD_GET_ID:
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    /* We emulate a MF2 AT keyboard here */
                    ps2_emu_queue(&k->state, KBD_REPLY_ID);

                    if (k->translate) {
                        ps2_emu_queue(&k->state, 0x41);
                    } else {
                        ps2_emu_queue(&k->state, 0x83);
                    }

                    break;

                case KBD_CMD_ECHO:
                    ps2_emu_queue(&k->state, KBD_CMD_ECHO);
                    break;

                case KBD_CMD_ENABLE:
                    k->scan_enabled = 1;
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;

                case KBD_CMD_SCANCODE:
                case KBD_CMD_SET_LEDS:
                case KBD_CMD_SET_RATE:
                    ps2_emu_set_write_cmd(&k->state, val);
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;

                case KBD_CMD_RESET_DISABLE:
                    __ps2_emu_soft_reset_keyboard(k);
                    k->scan_enabled = 0;
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;

                case KBD_CMD_RESET_ENABLE:
                    __ps2_emu_soft_reset_keyboard(k);
                    k->scan_enabled = 1;
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;

                case KBD_CMD_RESET:
                    __ps2_emu_soft_reset_keyboard(k);
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    ps2_emu_queue(&k->state, KBD_REPLY_POR);
                    break;

                default:
                    ps2_emu_queue(&k->state, KBD_REPLY_ACK);
                    break;
            };

            break;

        case KBD_CMD_SCANCODE:
            if (val == 0) {
                if (k->scancode_set == 1) {
                    __ps2_emu_keyboard_event(k, 0x43);
                } else if (k->scancode_set == 2) {
                    __ps2_emu_keyboard_event(k, 0x41);
                } else if (k->scancode_set == 3) {
                    __ps2_emu_keyboard_event(k, 0x3f);
                }
            } else {
                if (val >= 1 && val <= 3) {
                    k->scancode_set = val;
                }

                ps2_emu_queue(&k->state, KBD_REPLY_ACK);
            }

            ps2_emu_set_write_cmd(&k->state, -1);
            break;

        case KBD_CMD_SET_LEDS:
            __ps2_emu_set_ledstate(k, val);
            ps2_emu_queue(&k->state, KBD_REPLY_ACK);
            ps2_emu_set_write_cmd(&k->state, -1);
            break;

        case KBD_CMD_SET_RATE:
            ps2_emu_queue(&k->state, KBD_REPLY_ACK);
            ps2_emu_set_write_cmd(&k->state, -1);
            break;
    };

    vmm_spin_unlock_irq_restore(&k->lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_write_keyboard);

/**
 * @brief          设置键盘扫描码转换标志
 *
 * @param[in]      k     键盘实例指针
 * @param[in]      mode  非 0 表示扫描码已由控制器转换为 PC 格式，直接原样入队；
 *                       0 表示需要按当前扫描码集查表转换为原始扫描码
 *
 * @return         k 为空返回 VMM_ERR_INVALID，否则返回 VMM_OK
 *
 * @note           该标志由控制器写方式寄存器时按 KBD_MODE_KCC 位设置，真正的
 *                 转换发生在 __ps2_emu_keyboard_event() 中。
 */
int ps2_emu_keyboard_set_translation(struct ps2_emu_keyboard *k, int mode)
{
    irq_flags_t flags;

    if (!k) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&k->lock, flags);
    k->translate = mode;
    vmm_spin_unlock_irq_restore(&k->lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_keyboard_set_translation);

/* ===== Mouse Emulation APIs ===== */

/* Note: This function must be called with mouse lock held */
/**
 * @brief          按鼠标类型组装并发送一个 PS/2 数据包
 *
 * @param[in,out]  m  鼠标实例指针：读取 mouse_dx/dy/dz 与 mouse_buttons、
 *                   mouse_type，入队数据包并把已上报的位移从 dx/dy/dz 中扣除
 *
 * @details        第一个字节固定 bit3 为 1，bit4/bit5 分别是 X、Y 的符号位，
 *                 bit2:0 为按键位，随后是 X、Y 位移的低 8 位（均限幅到
 *                 ±127）。IMPS/2（mouse_type 为 3）追加滚轮字节（限幅 ±127），
 *                 IMEX（mouse_type 为 4）追加滚轮与侧键字节：低 4 位为滚轮
 *                 增量（限幅 ±7），bit5:4 为第 4、5 按键。
 *
 * @note           调用前必须已经持有鼠标锁。
 */
static void __ps2_emu_mouse_send_packet(struct ps2_emu_mouse *m)
{
    uint32_t b;
    int      dx1, dy1, dz1;

    dx1 = m->mouse_dx;
    dy1 = m->mouse_dy;
    dz1 = m->mouse_dz;

    /* XXX: increase range to 8 bits ? */
    if (dx1 > 127) {
        dx1 = 127;
    } else if (dx1 < -127) {
        dx1 = -127;
    }

    if (dy1 > 127) {
        dy1 = 127;
    } else if (dy1 < -127) {
        dy1 = -127;
    }

    b = 0x08 | ((dx1 < 0) << 4) | ((dy1 < 0) << 5) | (m->mouse_buttons & 0x07);

    ps2_emu_queue(&m->state, b);
    ps2_emu_queue(&m->state, dx1 & 0xff);
    ps2_emu_queue(&m->state, dy1 & 0xff);

    /* extra byte for IMPS/2 or IMEX */
    switch (m->mouse_type) {
        default:
            break;

        case 3:
            if (dz1 > 127) {
                dz1 = 127;
            } else if (dz1 < -127) {
                dz1 = -127;
            }

            ps2_emu_queue(&m->state, dz1 & 0xff);
            break;

        case 4:
            if (dz1 > 7) {
                dz1 = 7;
            } else if (dz1 < -7) {
                dz1 = -7;
            }

            b = (dz1 & 0x0f) | ((m->mouse_buttons & 0x18) << 1);
            ps2_emu_queue(&m->state, b);
            break;
    };

    /* update deltas */
    m->mouse_dx -= dx1;

    m->mouse_dy -= dy1;

    m->mouse_dz -= dz1;
}

/**
 * @brief          虚拟鼠标事件回调：累加位移并在流模式下发送数据包
 *
 * @param[in]      vmou           虚拟鼠标设备，其 private 字段为 ps2_emu_mouse
 * @param[in]      dx             X 方向位移增量（向右为正）
 * @param[in]      dy             Y 方向位移增量（向下为正，入队时取反）
 * @param[in]      dz             滚轮位移增量
 * @param[in]      buttons_state  按键状态位图，覆盖 mouse_buttons
 *
 * @details        鼠标未使能（MOUSE_STATUS_ENABLED 清零）时直接丢弃事件，
 *                 且不记录位移；否则累加 dx、-dy、dz，若位移与按键均无变化
 *                 也视为空事件丢弃；非远程（MOUSE_STATUS_REMOTE 清零）且队列
 *                 剩余空间足够（计数小于 PS2_EMU_QUEUE_SIZE - 16）时，循环
 *                 调用 __ps2_emu_mouse_send_packet() 直到本次位移全部上报。
 *
 * @note           远程模式下只累加位移，等控制器发 AUX_POLL 时再取数据包。
 */
static void ps2_emu_mouse_event(struct vmm_vmouse *vmou, int dx, int dy, int dz, int buttons_state)
{
    irq_flags_t           flags;
    struct ps2_emu_mouse *m = vmm_vmouse_private(vmou);

    vmm_spin_lock_irq_save(&m->lock, flags);

    /* check if deltas are recorded when disabled */
    if (!(m->mouse_status & MOUSE_STATUS_ENABLED)) {
        vmm_spin_unlock_irq_restore(&m->lock, flags);
        return;
    }

    m->mouse_dx += dx;
    m->mouse_dy -= dy;
    m->mouse_dz += dz;

    /* XXX: SDL sometimes generates nul events: we delete them */
    if (m->mouse_dx == 0 && m->mouse_dy == 0 && m->mouse_dz == 0 && m->mouse_buttons == buttons_state) {
        vmm_spin_unlock_irq_restore(&m->lock, flags);
        return;
    }

    m->mouse_buttons = buttons_state;

    if (!(m->mouse_status & MOUSE_STATUS_REMOTE) && (ps2_emu_queue_count(&m->state) < (PS2_EMU_QUEUE_SIZE - 16))) {
        for (;;) {
            /* If not remote, send event. Multiple events
             * are sent if too big deltas
             */
            __ps2_emu_mouse_send_packet(m);

            if (m->mouse_dx == 0 && m->mouse_dy == 0 && m->mouse_dz == 0) {
                break;
            }
        }
    }

    vmm_spin_unlock_irq_restore(&m->lock, flags);
}

/**
 * @brief          分配并初始化一个 PS/2 鼠标模拟实例
 *
 * @param[in]      name        虚拟鼠标设备名；为空时不分配
 * @param[in]      update_irq  队列数据变化时的中断更新回调，可为 NULL
 * @param[in]      update_arg  传给 update_irq 的上下文（通常是控制器状态）
 *
 * @return         成功返回鼠标实例指针；name 为空、内存不足或虚拟鼠标创建
 *                 失败返回 NULL
 *
 * @details        初始化鼠标锁与队列锁，把中断回调存入 state，并以相对坐标
 *                 方式（absolute 为 FALSE）注册 ps2_emu_mouse_event 回调创建
 *                 虚拟鼠标；创建失败时释放已分配的实例。
 */
struct ps2_emu_mouse *ps2_emu_alloc_mouse(const char *name, void (*update_irq)(void *, int), void *update_arg)
{
    struct ps2_emu_mouse *m;

    if (!name) {
        return NULL;
    };

    m = vmm_zalloc(sizeof(struct ps2_emu_mouse));

    if (!m) {
        return NULL;
    }

    INIT_SPIN_LOCK(&m->lock);

    INIT_SPIN_LOCK(&m->state.lock);
    m->state.update_irq = update_irq;
    m->state.update_arg = update_arg;

    m->mouse            = vmm_vmouse_create(name, FALSE, ps2_emu_mouse_event, m);

    if (!m->mouse) {
        vmm_free(m);
        return NULL;
    }

    return m;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_alloc_mouse);

/**
 * @brief          销毁 PS/2 鼠标实例并释放其内存
 *
 * @param[in]      m  待释放的鼠标实例指针
 *
 * @return         m 为空返回 VMM_ERR_INVALID，否则返回 vmm_vmouse_destroy() 的结果
 *
 * @note           无论虚拟鼠标销毁是否成功都会释放 m 本身。
 */
int ps2_emu_free_mouse(struct ps2_emu_mouse *m)
{
    int rc;

    if (!m) {
        return VMM_ERR_INVALID;
    }

    rc = vmm_vmouse_destroy(m->mouse);
    vmm_free(m);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_free_mouse);

/**
 * @brief          复位 PS/2 鼠标：清空队列并把全部设备参数归零
 *
 * @param[in]      m  鼠标实例指针
 *
 * @return         m 为空返回 VMM_ERR_INVALID，否则返回 VMM_OK
 *
 * @details        除 ps2_emu_common_reset() 处理的队列与 write_cmd 外，还把
 *                 状态位、分辨率、采样率、回环标志、鼠标类型、探测状态以及
 *                 dx/dy/dz 与按键清零，并复位底层虚拟鼠标设备。
 *
 * @note           与 AUX_RESET/AUX_SET_DEFAULT 命令不同，复位后采样率与
 *                 分辨率保持 0，而非默认的 100 与 2。
 */
int ps2_emu_reset_mouse(struct ps2_emu_mouse *m)
{
    irq_flags_t flags;

    if (!m) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&m->lock, flags);

    ps2_emu_common_reset(&m->state);
    vmm_vmouse_reset(m->mouse);
    m->mouse_status       = 0;
    m->mouse_resolution   = 0;
    m->mouse_sample_rate  = 0;
    m->mouse_wrap         = 0;
    m->mouse_type         = 0;
    m->mouse_detect_state = 0;
    m->mouse_dx           = 0;
    m->mouse_dy           = 0;
    m->mouse_dz           = 0;
    m->mouse_buttons      = 0;

    vmm_spin_unlock_irq_restore(&m->lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_reset_mouse);

/**
 * @brief          鼠标命令状态机：处理控制器发往鼠标的数据字节
 *
 * @param[in]      m    鼠标实例指针
 * @param[in]      val  鼠标命令或其数据参数（AUX_* 取值）
 *
 * @return         m 为空返回 VMM_ERR_INVALID，其余情况返回 VMM_OK
 *
 * @details        write_cmd 为 -1 时把 val 当命令处理：处于回环（wrap）模式
 *                 时除 AUX_RESET_WRAP（退出回环）和 AUX_RESET 之外的字节一律
 *                 原样回送；正常模式下设置缩放/流模式/回环/远程模式、读取
 *                 类型与缩放状态、轮询（立即发一个数据包）、使能与禁止设备、
 *                 恢复默认值（采样率 100、分辨率 2），并对 AUX_SET_RES、
 *                 AUX_SET_SAMPLE 记下 write_cmd 等待参数。未实现的命令
 *                 （如 0xFF 之外的未知值）不回 ACK。
 *
 * @note           AUX_SET_SAMPLE 的数据字节同时用于 IMPS/2/IMEX 探测：
 *                 依次写 200、100、80 得到 IMPS/2（mouse_type 为 3），
 *                 依次写 200、200、80 得到 IMEX（mouse_type 为 4）；
 *                 AUX_SET_RES 的数据字节只写入 mouse_resolution。
 */
int ps2_emu_write_mouse(struct ps2_emu_mouse *m, int val)
{
    irq_flags_t flags;

    if (!m) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&m->lock, flags);

    switch (ps2_emu_get_write_cmd(&m->state)) {
        default:
        case -1:

            /* mouse command */
            if (m->mouse_wrap) {
                if (val == AUX_RESET_WRAP) {
                    m->mouse_wrap = 0;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    vmm_spin_unlock_irq_restore(&m->lock, flags);
                    return VMM_OK;
                } else if (val != AUX_RESET) {
                    ps2_emu_queue(&m->state, val);
                    vmm_spin_unlock_irq_restore(&m->lock, flags);
                    return VMM_OK;
                }
            }

            switch (val) {
                case AUX_SET_SCALE11:
                    m->mouse_status &= ~MOUSE_STATUS_SCALE21;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_SET_SCALE21:
                    m->mouse_status |= MOUSE_STATUS_SCALE21;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_SET_STREAM:
                    m->mouse_status &= ~MOUSE_STATUS_REMOTE;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_SET_WRAP:
                    m->mouse_wrap = 1;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_SET_REMOTE:
                    m->mouse_status |= MOUSE_STATUS_REMOTE;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_GET_TYPE:
                    ps2_emu_queue(&m->state, AUX_ACK);
                    ps2_emu_queue(&m->state, m->mouse_type);
                    break;

                case AUX_SET_RES:
                case AUX_SET_SAMPLE:
                    ps2_emu_set_write_cmd(&m->state, val);
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_GET_SCALE:
                    ps2_emu_queue(&m->state, AUX_ACK);
                    ps2_emu_queue(&m->state, m->mouse_status);
                    ps2_emu_queue(&m->state, m->mouse_resolution);
                    ps2_emu_queue(&m->state, m->mouse_sample_rate);
                    break;

                case AUX_POLL:
                    ps2_emu_queue(&m->state, AUX_ACK);
                    __ps2_emu_mouse_send_packet(m);
                    break;

                case AUX_ENABLE_DEV:
                    m->mouse_status |= MOUSE_STATUS_ENABLED;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_DISABLE_DEV:
                    m->mouse_status &= ~MOUSE_STATUS_ENABLED;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_SET_DEFAULT:
                    m->mouse_sample_rate = 100;
                    m->mouse_resolution  = 2;
                    m->mouse_status      = 0;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    break;

                case AUX_RESET:
                    m->mouse_sample_rate = 100;
                    m->mouse_resolution  = 2;
                    m->mouse_status      = 0;
                    m->mouse_type        = 0;
                    ps2_emu_queue(&m->state, AUX_ACK);
                    ps2_emu_queue(&m->state, 0xaa);
                    ps2_emu_queue(&m->state, m->mouse_type);
                    break;

                default:
                    break;
            }

            break;

        case AUX_SET_SAMPLE:
            m->mouse_sample_rate = val;

            /* detect IMPS/2 or IMEX */
            switch (m->mouse_detect_state) {
                default:
                case 0:
                    if (val == 200) {
                        m->mouse_detect_state = 1;
                    }

                    break;

                case 1:
                    if (val == 100) {
                        m->mouse_detect_state = 2;
                    } else if (val == 200) {
                        m->mouse_detect_state = 3;
                    } else {
                        m->mouse_detect_state = 0;
                    }

                    break;

                case 2:
                    if (val == 80) {
                        m->mouse_type = 3; /* IMPS/2 */
                    }

                    m->mouse_detect_state = 0;
                    break;

                case 3:
                    if (val == 80) {
                        m->mouse_type = 4; /* IMEX */
                    }

                    m->mouse_detect_state = 0;
                    break;
            }

            ps2_emu_queue(&m->state, AUX_ACK);
            ps2_emu_set_write_cmd(&m->state, -1);
            break;

        case AUX_SET_RES:
            m->mouse_resolution = val;
            ps2_emu_queue(&m->state, AUX_ACK);
            ps2_emu_set_write_cmd(&m->state, -1);
            break;
    }

    vmm_spin_unlock_irq_restore(&m->lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_write_mouse);

/**
 * @brief          向鼠标模型注入一个假的位移事件
 *
 * @param[in]      m  鼠标实例指针
 *
 * @return         m 为空返回 VMM_ERR_INVALID，否则返回 VMM_OK
 *
 * @details        直接调用 ps2_emu_mouse_event() 上报 X 方向 +1、无按键变化
 *                 的事件；鼠标未使能时该事件同样会被丢弃。
 */
int ps2_emu_mouse_fake_event(struct ps2_emu_mouse *m)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!m) {
        return VMM_ERR_INVALID;
    }

    ps2_emu_mouse_event(m->mouse, 1, 0, 0, 0);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ps2_emu_mouse_fake_event);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
