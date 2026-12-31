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
 * @file virtual_screen.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于帧缓冲的虚拟屏幕实现（把虚拟显示的像素抓取到物理屏幕）
 */

#include <arch_atomic.h>
#include <libs/list.h>
#include <libs/mathlib.h>
#include <libs/virtual_screen.h>
#include <vio/vmm_keymaps.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_workqueue.h>

#define MODULE_DESC      "virtual_screen library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VSCREEN_IPRIORITY)
#define MODULE_INIT      virtual_screen_init
#define MODULE_EXIT      virtual_screen_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

typedef enum {
    VSCREEN_COLOR_BLACK,
    VSCREEN_COLOR_RED,
    VSCREEN_COLOR_GREEN,
    VSCREEN_COLOR_YELLOW,
    VSCREEN_COLOR_BLUE,
    VSCREEN_COLOR_MAGENTA,
    VSCREEN_COLOR_CYAN,
    VSCREEN_COLOR_WHITE,
} virtual_screen_color;

#define VSCREEN_DEFAULT_FC VSCREEN_COLOR_WHITE
#define VSCREEN_DEFAULT_BC VSCREEN_COLOR_BLACK

typedef enum {
    VSCREEN_WORK_EXIT,
    VSCREEN_MAX_WORK,
} virtual_screen_work_type;

struct virtual_screen_work {
    double_list_t head;
    uint32_t      type;
};

struct virtual_screen_context {
    /* Parameters */
    bool                               is_hard;
    uint32_t                           refresh_rate;
    uint32_t                           esc_key_code[3];
    struct frame_buffer_info          *info;
    struct vmm_virtual_display        *vdis;
    struct vmm_vkeyboard              *vkbd;
    struct vmm_vmouse                 *vmou;
    /* Common State */
    char                               name[32];
    bool                               freeze;
    uint32_t                           esc_key_state;
    struct input_handler               hndl;
    const struct fb_videomode         *mode;
    struct frame_buffer_var_screeninfo var;
    struct frame_buffer_cmap           cmap;
    uint32_t                           fc, bc;
    uint64_t                           smem_start;
    uint32_t                           smem_len;
    /* Input event tracking */
    bool                               key_event;
    uint32_t                           key_code;
    int                                key_value;
    bool                               mouse_event;
    int                                mouse_btn;
    int                                mouse_dx;
    int                                mouse_dy;
    int                                mouse_dz;
    /* Hard bind state */
    bool                               hard_vdis;
    const struct fb_videomode         *hard_mode;
    struct frame_buffer_var_screeninfo hard_var;
    physical_addr_t                    hard_smem_start;
    uint32_t                           hard_smem_len;
    /* Work queue */
    uint64_t                           work_timeout;
    vmm_spinlock_t                     work_list_lock;
    double_list_t                      work_list;
    vmm_completion_t                   work_avail;
    /* Notifier clients */
    vmm_notifier_block_t               vdis_client;
    vmm_notifier_block_t               vinp_client;
};

struct virtual_screen_ctrl {
    vmm_spinlock_t virtual_screen_list_lock;
    double_list_t  virtual_screen_list;
};

struct virtual_screen_list_elt {
    double_list_t                  head;
    vmm_thread_t                  *thread;
    struct virtual_screen_context *cntx;
    vmm_work_t                     cleanup_work;
};

static struct virtual_screen_ctrl virtual_screenctrl;

/**
 * @brief 向虚拟屏幕工作队列投递一个工作项
 *
 * @details 处于 freeze（屏幕已交还他人）状态或工作类型越界时直接打印错误并
 *          放弃投递；否则分配一个工作节点挂到 cntx->work_list 尾部（自旋锁
 *          保护），随后 complete work_avail 唤醒处理线程立即处理。
 *
 * @param[in] cntx 目标虚拟屏幕上下文
 * @param[in] type 工作类型，目前仅 VSCREEN_WORK_EXIT
 */
static void virtual_screen_enqueue_work(struct virtual_screen_context *cntx, uint32_t type)
{
    irq_flags_t                 flags;
    struct virtual_screen_work *work;

    if (cntx->freeze) {
        vmm_printf("%s: Cannot queue work when freezed\n", __func__);
        return;
    }

    if (VSCREEN_MAX_WORK <= type) {
        vmm_printf("%s: Invalid work type %d\n", __func__, type);
        return;
    }

    work = vmm_zalloc(sizeof(struct virtual_screen_work));

    if (!work) {
        vmm_printf("%s: Failed to alloc work\n", __func__);
        return;
    }

    INIT_LIST_HEAD(&work->head);
    work->type = type;

    vmm_spin_lock_irq_save(&cntx->work_list_lock, flags);
    list_add_tail(&work->head, &cntx->work_list);
    vmm_spin_unlock_irq_restore(&cntx->work_list_lock, flags);

    vmm_completion_complete(&cntx->work_avail);
}

/**
 * @brief 用背景色擦除整个屏幕
 *
 * @details 以帧缓冲像素坐标 (0,0) 为起点，按 xres_virtual × yres_virtual 的
 *          虚拟分辨率构造矩形，颜色取当前背景色 cntx->bc、ROP 为 ROP_COPY，
 *          交给 frame_buffer_fillrect() 完成整屏填充。
 *
 * @param[in] cntx 目标虚拟屏幕上下文
 */
static void virtual_screen_blank_display(struct virtual_screen_context *cntx)
{
    struct frame_buffer_fillrect rect;

    /* Blank frame buffer */
    rect.dx     = 0;
    rect.dy     = 0;
    rect.width  = cntx->info->var.xres_virtual;
    rect.height = cntx->info->var.yres_virtual;
    rect.color  = cntx->bc;
    rect.rop    = ROP_COPY;

    cntx->info->fbops->frame_buffer_fillrect(cntx->info, &rect);
}

/**
 * @brief 把输入子系统键码转换为 Xvisor 虚拟键值
 *
 * @details 按 switch 表逐一映射 KEY_*（字母、数字、功能键、小键盘、方向键、
 *          修饰键等）到对应的 VMM_VKEY_*；表中没有的键统一落到 default。
 *
 * @param[in] code Linux 输入子系统的键码（KEY_*）
 *
 * @return 对应的 VMM_VKEY_* 虚拟键值，未识别时返回 VMM_VKEY_MAX（调用者据此判无效）
 */
static int virtual_screen_code2vkey(uint32_t code)
{
    int ret;

    switch (code) {
        case KEY_LEFTSHIFT:
            ret = VMM_VKEY_SHIFT;
            break;

        case KEY_RIGHTSHIFT:
            ret = VMM_VKEY_SHIFT_R;
            break;

        case KEY_LEFTALT:
            ret = VMM_VKEY_ALT;
            break;

        case KEY_RIGHTALT:
            ret = VMM_VKEY_ALT_R;
            break;

        case KEY_LEFTCTRL:
            ret = VMM_VKEY_CTRL;
            break;

        case KEY_RIGHTCTRL:
            ret = VMM_VKEY_CTRL_R;
            break;

        case KEY_MENU:
            ret = VMM_VKEY_MENU;
            break;

        case KEY_ESC:
            ret = VMM_VKEY_ESC;
            break;

        case KEY_1:
            ret = VMM_VKEY_1;
            break;

        case KEY_2:
            ret = VMM_VKEY_2;
            break;

        case KEY_3:
            ret = VMM_VKEY_3;
            break;

        case KEY_4:
            ret = VMM_VKEY_4;
            break;

        case KEY_5:
            ret = VMM_VKEY_5;
            break;

        case KEY_6:
            ret = VMM_VKEY_6;
            break;

        case KEY_7:
            ret = VMM_VKEY_7;
            break;

        case KEY_8:
            ret = VMM_VKEY_8;
            break;

        case KEY_9:
            ret = VMM_VKEY_9;
            break;

        case KEY_0:
            ret = VMM_VKEY_0;
            break;

        case KEY_MINUS:
            ret = VMM_VKEY_MINUS;
            break;

        case KEY_EQUAL:
            ret = VMM_VKEY_EQUAL;
            break;

        case KEY_BACKSPACE:
            ret = VMM_VKEY_BACKSPACE;
            break;

        case KEY_TAB:
            ret = VMM_VKEY_TAB;
            break;

        case KEY_Q:
            ret = VMM_VKEY_Q;
            break;

        case KEY_W:
            ret = VMM_VKEY_W;
            break;

        case KEY_E:
            ret = VMM_VKEY_E;
            break;

        case KEY_R:
            ret = VMM_VKEY_R;
            break;

        case KEY_T:
            ret = VMM_VKEY_T;
            break;

        case KEY_Y:
            ret = VMM_VKEY_Y;
            break;

        case KEY_U:
            ret = VMM_VKEY_U;
            break;

        case KEY_I:
            ret = VMM_VKEY_I;
            break;

        case KEY_O:
            ret = VMM_VKEY_O;
            break;

        case KEY_P:
            ret = VMM_VKEY_P;
            break;

        case KEY_LEFTBRACE:
            ret = VMM_VKEY_BRACKET_LEFT;
            break;

        case KEY_RIGHTBRACE:
            ret = VMM_VKEY_BRACKET_RIGHT;
            break;

        case KEY_ENTER:
            ret = VMM_VKEY_RET;
            break;

        case KEY_A:
            ret = VMM_VKEY_A;
            break;

        case KEY_S:
            ret = VMM_VKEY_S;
            break;

        case KEY_D:
            ret = VMM_VKEY_D;
            break;

        case KEY_F:
            ret = VMM_VKEY_F;
            break;

        case KEY_G:
            ret = VMM_VKEY_G;
            break;

        case KEY_H:
            ret = VMM_VKEY_H;
            break;

        case KEY_J:
            ret = VMM_VKEY_J;
            break;

        case KEY_K:
            ret = VMM_VKEY_K;
            break;

        case KEY_L:
            ret = VMM_VKEY_L;
            break;

        case KEY_SEMICOLON:
            ret = VMM_VKEY_SEMICOLON;
            break;

        case KEY_APOSTROPHE:
            ret = VMM_VKEY_APOSTROPHE;
            break;

        case KEY_GRAVE:
            ret = VMM_VKEY_GRAVE_ACCENT;
            break;

        case KEY_BACKSLASH:
            ret = VMM_VKEY_BACKSLASH;
            break;

        case KEY_Z:
            ret = VMM_VKEY_Z;
            break;

        case KEY_X:
            ret = VMM_VKEY_X;
            break;

        case KEY_C:
            ret = VMM_VKEY_C;
            break;

        case KEY_V:
            ret = VMM_VKEY_V;
            break;

        case KEY_B:
            ret = VMM_VKEY_B;
            break;

        case KEY_N:
            ret = VMM_VKEY_N;
            break;

        case KEY_M:
            ret = VMM_VKEY_M;
            break;

        case KEY_COMMA:
            ret = VMM_VKEY_COMMA;
            break;

        case KEY_DOT:
            ret = VMM_VKEY_DOT;
            break;

        case KEY_SLASH:
            ret = VMM_VKEY_SLASH;
            break;

        case KEY_SPACE:
            ret = VMM_VKEY_SPC;
            break;

        case KEY_CAPSLOCK:
            ret = VMM_VKEY_CAPS_LOCK;
            break;

        case KEY_FN_F1:
            ret = VMM_VKEY_F1;
            break;

        case KEY_FN_F2:
            ret = VMM_VKEY_F2;
            break;

        case KEY_FN_F3:
            ret = VMM_VKEY_F3;
            break;

        case KEY_FN_F4:
            ret = VMM_VKEY_F4;
            break;

        case KEY_FN_F5:
            ret = VMM_VKEY_F5;
            break;

        case KEY_FN_F6:
            ret = VMM_VKEY_F6;
            break;

        case KEY_FN_F7:
            ret = VMM_VKEY_F7;
            break;

        case KEY_FN_F8:
            ret = VMM_VKEY_F8;
            break;

        case KEY_FN_F9:
            ret = VMM_VKEY_F9;
            break;

        case KEY_FN_F10:
            ret = VMM_VKEY_F10;
            break;

        case KEY_NUMLOCK:
            ret = VMM_VKEY_NUM_LOCK;
            break;

        case KEY_SCROLLLOCK:
            ret = VMM_VKEY_SCROLL_LOCK;
            break;

        case KEY_KPSLASH:
            ret = VMM_VKEY_KP_DIVIDE;
            break;

        case KEY_KPASTERISK:
            ret = VMM_VKEY_KP_MULTIPLY;
            break;

        case KEY_KPMINUS:
            ret = VMM_VKEY_KP_SUBTRACT;
            break;

        case KEY_KPPLUS:
            ret = VMM_VKEY_KP_ADD;
            break;

        case KEY_KPENTER:
            ret = VMM_VKEY_KP_ENTER;
            break;

        case KEY_KPDOT:
            ret = VMM_VKEY_KP_DECIMAL;
            break;

        case KEY_SYSRQ:
            ret = VMM_VKEY_SYSRQ;
            break;

        case KEY_KP0:
            ret = VMM_VKEY_KP_0;
            break;

        case KEY_KP1:
            ret = VMM_VKEY_KP_1;
            break;

        case KEY_KP2:
            ret = VMM_VKEY_KP_2;
            break;

        case KEY_KP3:
            ret = VMM_VKEY_KP_3;
            break;

        case KEY_KP4:
            ret = VMM_VKEY_KP_4;
            break;

        case KEY_KP5:
            ret = VMM_VKEY_KP_5;
            break;

        case KEY_KP6:
            ret = VMM_VKEY_KP_6;
            break;

        case KEY_KP7:
            ret = VMM_VKEY_KP_7;
            break;

        case KEY_KP8:
            ret = VMM_VKEY_KP_8;
            break;

        case KEY_KP9:
            ret = VMM_VKEY_KP_9;
            break;

        case KEY_FN_F11:
            ret = VMM_VKEY_F11;
            break;

        case KEY_FN_F12:
            ret = VMM_VKEY_F12;
            break;

        case KEY_PRINT:
            ret = VMM_VKEY_PRINT;
            break;

        case KEY_HOME:
            ret = VMM_VKEY_HOME;
            break;

        case KEY_PAGEUP:
            ret = VMM_VKEY_PGUP;
            break;

        case KEY_PAGEDOWN:
            ret = VMM_VKEY_PGDN;
            break;

        case KEY_END:
            ret = VMM_VKEY_END;
            break;

        case KEY_LEFT:
            ret = VMM_VKEY_LEFT;
            break;

        case KEY_UP:
            ret = VMM_VKEY_UP;
            break;

        case KEY_DOWN:
            ret = VMM_VKEY_DOWN;
            break;

        case KEY_RIGHT:
            ret = VMM_VKEY_RIGHT;
            break;

        case KEY_INSERT:
            ret = VMM_VKEY_INSERT;
            break;

        case KEY_DELETE:
            ret = VMM_VKEY_DELETE;
            break;

        case KEY_STOP:
            ret = VMM_VKEY_STOP;
            break;

        case KEY_AGAIN:
            ret = VMM_VKEY_AGAIN;
            break;

        case KEY_PROPS:
            ret = VMM_VKEY_PROPS;
            break;

        case KEY_UNDO:
            ret = VMM_VKEY_UNDO;
            break;

        case KEY_FRONT:
            ret = VMM_VKEY_FRONT;
            break;

        case KEY_COPY:
            ret = VMM_VKEY_COPY;
            break;

        case KEY_OPEN:
            ret = VMM_VKEY_OPEN;
            break;

        case KEY_PASTE:
            ret = VMM_VKEY_PASTE;
            break;

        case KEY_FIND:
            ret = VMM_VKEY_FIND;
            break;

        case KEY_CUT:
            ret = VMM_VKEY_CUT;
            break;

        case KEY_LINEFEED:
            ret = VMM_VKEY_LF;
            break;

        case KEY_HELP:
            ret = VMM_VKEY_HELP;
            break;

        case KEY_LEFTMETA:
            ret = VMM_VKEY_META_L;
            break;

        case KEY_RIGHTMETA:
            ret = VMM_VKEY_META_R;
            break;

        case KEY_COMPOSE:
            ret = VMM_VKEY_COMPOSE;
            break;

        default:
            ret = VMM_VKEY_MAX;
    };

    return ret;
}

/**
 * @brief 处理键盘事件：退出组合键检测与虚拟键盘注入
 *
 * @details 先用 esc_key_state 的 bit0~bit2 分别记录三个退出键的按下状态
 *          （value 为 0 清位、为 1 置位、为 2 的自动重复不改变状态），三位
 *          同时置位即向工作队列投递 VSCREEN_WORK_EXIT 请求退出；随后若未绑定
 *          虚拟键盘则直接返回，否则把键码转成虚拟键值、再转成扫描码：value
 *          非 0 时发送按下码（带 SCANCODE_GREY 的键先补发 SCANCODE_EMUL0
 *          前缀），value 为 0 时发送带 SCANCODE_UP 的抬起码。
 *
 * @param[in,out] cntx 目标虚拟屏幕上下文
 * @param[in] code 输入子系统的键码（KEY_*）
 * @param[in] value 键状态：0 释放、1 按下、2 自动重复
 */
static void virtual_screen_keyboard_event(struct virtual_screen_context *cntx, uint32_t code, int value)
{
    int i, vkey, vkeycode;

    /* Check for escape keys */
    for (i = 0; i < array_size(cntx->esc_key_code); i++) {
        if (code != cntx->esc_key_code[i]) {
            continue;
        }

        switch (value) {
            case 0: /* key-release */
                cntx->esc_key_state &= ~(1 << i);
                break;

            case 1: /* key-press */
                cntx->esc_key_state |= (1 << i);
                break;

            case 2: /* auto-repeat */
            default:
                break;
        };
    }

    if (cntx->esc_key_state == ((1 << array_size(cntx->esc_key_code)) - 1)) {
        /* All escape keys pressed hence signal exit */
        virtual_screen_enqueue_work(cntx, VSCREEN_WORK_EXIT);
    }

    /* If no virtual keyboard then do nothing */
    if (!cntx->vkbd) {
        return;
    }

    DPRINTF("%s: code=%d value=%d\n", __func__, code, value);

    /* Convert input code to virtual key */
    vkey = virtual_screen_code2vkey(code);

    if (VMM_VKEY_MAX <= vkey) {
        return;
    }

    /* Convert virtual key to virtual key code */
    vkeycode = vmm_vkey2vkeycode(vkey);

    DPRINTF("%s: vkey=%d vkeycode=%d\n", __func__, vkey, vkeycode);

    /* Inject virtual keyboard event */
    if (value) {
        if (vkeycode & SCANCODE_GREY) {
            vmm_vkeyboard_event(cntx->vkbd, SCANCODE_EMUL0, -1);
        }

        vmm_vkeyboard_event(cntx->vkbd, vkeycode & SCANCODE_KEYCODEMASK, vkey);
    } else {
        if (vkeycode & SCANCODE_GREY) {
            vmm_vkeyboard_event(cntx->vkbd, SCANCODE_EMUL0, -1);
        }

        vmm_vkeyboard_event(cntx->vkbd, vkeycode | SCANCODE_UP, vkey);
    }
}

/**
 * @brief 处理鼠标事件并注入虚拟鼠标
 *
 * @details 未绑定虚拟鼠标时直接返回；否则把按键状态与相对位移原样转交给
 *          vmm_vmouse_event()，由虚拟鼠标子系统完成坐标累加与事件分发。
 *
 * @param[in] cntx 目标虚拟屏幕上下文
 * @param[in] btn 按键位掩码（VMM_MOUSE_LBUTTON/RBUTTON/MBUTTON 的组合）
 * @param[in] dx X 方向相对位移
 * @param[in] dy Y 方向相对位移
 * @param[in] dz Z 方向（滚轮）相对位移
 */
static void virtual_screen_mouse_event(struct virtual_screen_context *cntx, int btn, int dx, int dy, int dz)
{
    /* If no virtual mouse then do nothing */
    if (!cntx->vmou) {
        return;
    }

    DPRINTF("%s: btn=%d dx=%d dy=%d dz=%d\n", __func__, btn, dx, dy, dz);

    /* Inject virtual mouse event */
    vmm_vmouse_event(cntx->vmou, dx, dy, dz, btn);
}

/**
 * @brief 输入事件回调：采集按键/鼠标状态并在 SYN 时统一注入
 *
 * @details freeze 状态下直接忽略全部事件。EV_KEY 中 BTN_TOUCH/BTN_LEFT、
 *          BTN_RIGHT、BTN_MIDDLE 用于维护 mouse_btn 的左/右/中键位，其余键
 *          记录到 key_code/key_value（value 为 2 的自动重复被丢弃）；EV_REL
 *          记录 REL_X/REL_Y/REL_Z 相对位移；EV_ABS 把触摸屏的绝对坐标按
 *          hard_var 的分辨率与设备 absinfo 的 maximum 归一化，再减去虚拟鼠标
 *          当前坐标换算成相对位移。真正的注入动作推迟到 EV_SYN 时刻完成，
 *          随后清零所有跟踪状态，保证一次 SYN 对应一次完整的事件上报。
 *
 * @param[in] ihnd 输入处理器，其 private 字段指向虚拟屏幕上下文
 * @param[in] idev 产生事件的输入设备，提供 absinfo（绝对值范围）
 * @param[in] type 事件类型（EV_SYN/EV_KEY/EV_REL/EV_ABS）
 * @param[in] code 事件码（按键码、相对轴、绝对轴等）
 * @param[in] value 事件值（按键状态或位移量）
 *
 * @return 恒为 VMM_OK
 *
 * @note EV_ABS 分支直接访问 cntx->vmou（vmm_vmouse_absolute_x() 与
 *       vmou->abs_y），未做空指针检查；若虚拟鼠标被销毁（通知回调已把
 *       vmou 置 NULL）后触摸屏仍上报绝对坐标，会发生空指针解引用。
 *       属代码现状，本批仅登记不改。
 */
static int virtual_screen_event(struct input_handler *ihnd, input_device_t *idev, uint32_t type, uint32_t code, int value)
{
    struct virtual_screen_context *cntx    = ihnd->private;
    struct input_absinfo *const    absinfo = idev->absinfo;

    /* Do nothing if freezed */
    if (cntx->freeze) {
        goto done;
    }

    DPRINTF("%s: type=%d code=%d value=%d\n", __func__, type, code, value);

    /* Process SYN, KEY and REL events */
    switch (type) {
        case EV_SYN:

            /* Process keyboard event */
            if (cntx->key_event) {
                virtual_screen_keyboard_event(cntx, cntx->key_code, cntx->key_value);
            }

            /* Process mouse event */
            if (cntx->mouse_event) {
                virtual_screen_mouse_event(cntx, cntx->mouse_btn, cntx->mouse_dx, cntx->mouse_dy, cntx->mouse_dz);
            }

            /* Reset event tracking state */
            cntx->key_event   = FALSE;
            cntx->key_code    = 0;
            cntx->key_value   = 0;
            cntx->mouse_event = FALSE;
            cntx->mouse_dx    = 0;
            cntx->mouse_dy    = 0;
            cntx->mouse_dz    = 0;
            break;

        case EV_KEY:
            switch (code) {
                case BTN_TOUCH:
                case BTN_LEFT:
                    cntx->mouse_event = TRUE;

                    if (value == 0) {        /* button-release */
                        cntx->mouse_btn &= ~VMM_MOUSE_LBUTTON;
                    } else if (value == 1) { /* button-press */
                        cntx->mouse_btn |= VMM_MOUSE_LBUTTON;
                    }

                    break;

                case BTN_RIGHT:
                    cntx->mouse_event = TRUE;

                    if (value == 0) {        /* button-release */
                        cntx->mouse_btn &= ~VMM_MOUSE_RBUTTON;
                    } else if (value == 1) { /* button-press */
                        cntx->mouse_btn |= VMM_MOUSE_RBUTTON;
                    }

                    break;

                case BTN_MIDDLE:
                    cntx->mouse_event = TRUE;

                    if (value == 0) {        /* button-release */
                        cntx->mouse_btn &= ~VMM_MOUSE_MBUTTON;
                    } else if (value == 1) { /* button-press */
                        cntx->mouse_btn |= VMM_MOUSE_MBUTTON;
                    }

                    break;

                default:
                    if (value != 2) { /* ignore auto-repeat events */
                        cntx->key_event = TRUE;
                        cntx->key_code  = code;
                        cntx->key_value = value;
                    }

                    break;
            };

            break;

        case EV_REL:
            switch (code) {
                case REL_X:
                    cntx->mouse_event = TRUE;
                    cntx->mouse_dx    = value;
                    break;

                case REL_Y:
                    cntx->mouse_event = TRUE;
                    cntx->mouse_dy    = value;
                    break;

                case REL_Z:
                    cntx->mouse_event = TRUE;
                    cntx->mouse_dz    = value;
                    break;

                default:
                    break;
            };

            break;

        case EV_ABS:
            switch (code) {
                case ABS_MT_POSITION_X:
                    cntx->mouse_event = TRUE;
                    value             = value * cntx->hard_var.xres;
                    value             = sdiv32(value, absinfo[ABS_X].maximum);
                    value             = value - vmm_vmouse_absolute_x(cntx->vmou);
                    cntx->mouse_dx    = value;
                    break;

                case ABS_MT_POSITION_Y:
                    cntx->mouse_event = TRUE;
                    value             = value * cntx->hard_var.yres;
                    value             = sdiv32(value, absinfo[ABS_Y].maximum);
                    value             = value - cntx->vmou->abs_y;
                    cntx->mouse_dy    = value;
                    break;

                default:
                    break;
            }

            break;

        default:
            break;
    };

done:
    return VMM_OK;
}

/**
 * @brief 软绑定方式刷新屏幕（直接拷贝像素数据）
 *
 * @details freeze 或未绑定虚拟显示时直接返回 VMM_OK；否则向虚拟显示查询
 *          像素格式、行列数与物理地址。当屏幕分辨率与位深同虚拟显示完全
 *          一致时，按 cols*rows*bits_per_pixel/8 计算数据量，用
 *          vmm_host_memory_read() 把虚拟显示的像素直接拷贝到帧缓冲
 *          screen_base；模式不一致时不做事并返回 VMM_ERR_FAIL（缩放尚未实现）。
 *
 * @param[in] cntx 目标虚拟屏幕上下文
 *
 * @return VMM_OK 表示已刷新或无需刷新；模式不一致返回 VMM_ERR_FAIL；
 *         其余为虚拟显示查询接口的错误码
 */
static int virtual_screen_soft_refresh(struct virtual_screen_context *cntx)
{
    int                    rc;
    uint32_t               rows, cols;
    uint32_t               screen_size;
    physical_addr_t        pa;
    struct vmm_pixelformat pf;

    /* Do nothing if freezed */
    if (cntx->freeze) {
        return VMM_OK;
    }

    /* Do nothing if virtual_display is NULL */
    if (!cntx->vdis) {
        return VMM_OK;
    }

    /* Try to get current pixeldata of virtual display */
    rc = vmm_virtual_display_get_pixeldata(cntx->vdis, &pf, &rows, &cols, &pa);

    if (rc != VMM_OK) {
        return rc;
    }

    /* If we are already using appropriate settings then do nothing */
    if (!cntx->hard_vdis && (cntx->info->var.xres_virtual == cols) && (cntx->info->var.yres_virtual == rows) &&
        (cntx->info->var.bits_per_pixel == pf.bits_per_pixel)) {
        screen_size = (cols * rows * pf.bits_per_pixel) >> 3;
        vmm_host_memory_read(pa, cntx->info->screen_base, screen_size, TRUE);
        return VMM_OK;
    }

    /*
     * TODO: If modes are not identical then we have to scale down
     * the image for smaller host framebuffer.
     *
     * To achieve this, we will have to create vmm_surface instance,
     * and update it over here using vmm_virtual_display_one_update() API.
     */

    return VMM_ERR_FAIL;
}

/**
 * @brief 撤销硬绑定，恢复帧缓冲原来的内存与模式
 *
 * @details 仅当处于硬绑定模式（is_hard）且当前确实占用了物理屏幕
 *          （hard_vdis）时才动作：把 smem 起始地址/长度与 variable screen info
 *          恢复成 setup 阶段保存的原始值，并把 hard_vdis 清零。
 *
 * @param[in,out] cntx 目标虚拟屏幕上下文
 */
static void virtual_screen_hard_switch_back(struct virtual_screen_context *cntx)
{
    /* Do nothing for soft bind */
    if (!cntx->is_hard) {
        return;
    }

    /* Do nothing if hard bind is off */
    if (!cntx->hard_vdis) {
        return;
    }

    /* Switch back to original smem settings */
    fb_set_smem(cntx->info, cntx->smem_start, cntx->smem_len);

    /* Switch back to original variable screen info */
    fb_set_var(cntx->info, &cntx->var);

    /* Mark hard bind as off */
    cntx->hard_vdis = FALSE;
}

/**
 * @brief 硬绑定方式刷新：把物理屏幕切到虚拟显示的内存
 *
 * @details freeze 或未绑定虚拟显示时直接返回 VMM_OK；查询虚拟显示像素数据
 *          失败时先撤销硬绑定再返回 VMM_OK。若当前分辨率、位深与物理地址
 *          已与虚拟显示一致则无需切换；否则记录虚拟显示的物理地址与长度，
 *          用 fb_find_best_mode() 找匹配模式，依次 fb_videomode_to_var()、
 *          fb_check_var()、fb_set_var()、fb_set_smem() 把物理屏幕指向虚拟
 *          显示的内存，成功后置 hard_vdis 为 TRUE；中途失败则打印诊断信息
 *          并返回错误码（错误路径不再恢复原设置）。
 *
 * @param[in,out] cntx 目标虚拟屏幕上下文
 *
 * @return VMM_OK 表示成功或无需切换；VMM_ERR_NOTAVAIL 表示找不到匹配模式；
 *         其余为 fb_* 接口返回的错误码
 */
static int virtual_screen_hard_refresh(struct virtual_screen_context *cntx)
{
    int                    rc;
    uint32_t               rows, cols;
    physical_addr_t        pa;
    struct vmm_pixelformat pf;

    /* Do nothing if freezed */
    if (cntx->freeze) {
        return VMM_OK;
    }

    /* Do nothing if virtual_display is NULL */
    if (!cntx->vdis) {
        return VMM_OK;
    }

    /* Try to get current pixeldata of virtual display */
    rc = vmm_virtual_display_get_pixeldata(cntx->vdis, &pf, &rows, &cols, &pa);

    if (rc) {
        virtual_screen_hard_switch_back(cntx);
        return VMM_OK;
    }

    /* If we are already using appropriate settings then do nothing */
    if (cntx->hard_vdis && (cntx->info->var.xres_virtual == cols) && (cntx->info->var.yres_virtual == rows) &&
        (cntx->info->var.bits_per_pixel == pf.bits_per_pixel) && (cntx->hard_smem_start == pa)) {
        return VMM_OK;
    }

    /* Save hard sem start and length */
    cntx->hard_smem_start = pa;
    cntx->hard_smem_len   = (rows * cols) * pf.bytes_per_pixel;

    /* Find best matching mode */
    memcpy(&cntx->hard_var, &cntx->var, sizeof(cntx->hard_var));
    cntx->hard_var.xres = cols;
    cntx->hard_var.yres = rows;
    cntx->hard_mode     = fb_find_best_mode(&cntx->hard_var, &cntx->info->modelist);

    if (!cntx->hard_mode || (cntx->hard_mode->xres != cols) || (cntx->hard_mode->yres != rows)) {
        rc = VMM_ERR_NOTAVAIL;
        vmm_printf("%s: fb_find_best_mode() failed\n", __func__);
        goto hard_bind_error;
    }

    /* Setup variable screen info matching virtual display */
    memset(&cntx->hard_var, 0, sizeof(cntx->hard_var));
    fb_videomode_to_var(&cntx->hard_var, cntx->hard_mode);
    cntx->hard_var.bits_per_pixel = pf.bits_per_pixel;
    cntx->hard_var.activate       = FB_ACTIVATE_NOW;

    /* Check and update hard variable screen info */
    rc                            = fb_check_var(cntx->info, &cntx->hard_var);

    if (rc) {
        vmm_printf("%s: fb_check_var() failed error %d\n", __func__, rc);
        goto hard_bind_error;
    }

    /* Set hard variable screen info as current */
    rc = fb_set_var(cntx->info, &cntx->hard_var);

    if (rc) {
        vmm_printf("%s: fb_set_var() failed error %d\n", __func__, rc);
        goto hard_bind_error;
    }

    /* Set hard sem start and length */
    rc = fb_set_smem(cntx->info, cntx->hard_smem_start, cntx->hard_smem_len);

    if (rc) {
        vmm_printf("%s: fb_set_smem() failed error %d\n", __func__, rc);
        goto hard_bind_error;
    }

    /* Mark hard bind as on */
    cntx->hard_vdis = TRUE;

    return VMM_OK;

hard_bind_error:
    vmm_printf("virtual_screen: %s: rows=%d\n", cntx->info->name, cntx->info->var.yres_virtual);
    vmm_printf("virtual_screen: %s: cols=%d\n", cntx->info->name, cntx->info->var.xres_virtual);
    vmm_printf("virtual_screen: %s: bits_per_pixel=%d\n", cntx->info->name, cntx->info->var.bits_per_pixel);
    vmm_printf("virtual_screen: %s: sem_start=0x%lx\n", cntx->info->name, cntx->smem_start);
    vmm_printf("virtual_screen: %s: sem_len=0x%x\n", cntx->info->name, cntx->smem_len);
    vmm_printf("virtual_screen: %s: rows=%d\n", cntx->vdis->name, rows);
    vmm_printf("virtual_screen: %s: cols=%d\n", cntx->vdis->name, cols);
    vmm_printf("virtual_screen: %s: bits_per_pixel=%d\n", cntx->vdis->name, pf.bits_per_pixel);
    vmm_printf("virtual_screen: %s: hard_sem_start=0x%" PRIPADDR "\n", cntx->vdis->name, cntx->hard_smem_start);
    vmm_printf("virtual_screen: %s: sem_len=0x%x\n", cntx->vdis->name, cntx->hard_smem_len);
    return rc;
}

/**
 * @brief 虚拟显示销毁通知回调
 *
 * @details 只处理 VMM_VDISPLAY_EVENT_DESTROY：若被销毁的虚拟显示正是本上下文
 *          绑定的 vdis，则投递 VSCREEN_WORK_EXIT 请求退出线程并清空 vdis
 *          指针，避免后续访问已释放对象；其他事件一律忽略。
 *
 * @param[in] nb 通知块，通过 container_of() 反查所属的虚拟屏幕上下文
 * @param[in] evt 事件类型
 * @param[in] data 事件数据，此处为 struct vmm_virtual_display_event *
 *
 * @return NOTIFY_OK 表示事件已处理，NOTIFY_DONE 表示不关心
 */
static int virtual_screen_virtual_display_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    struct vmm_virtual_display_event *event = data;
    struct virtual_screen_context    *cntx  = container_of(nb, struct virtual_screen_context, vdis_client);

    if (evt == VMM_VDISPLAY_EVENT_DESTROY) {
        if (cntx->vdis == event->data) {
            /* Signal Exit */
            virtual_screen_enqueue_work(cntx, VSCREEN_WORK_EXIT);
            /* Clear virtual_display pointer */
            cntx->vdis = NULL;
        }

        return NOTIFY_OK;
    }

    /* We are only interested in destroy events so,
     * don't care about this event.
     */
    return NOTIFY_DONE;
}

/**
 * @brief 虚拟键盘/鼠标销毁通知回调
 *
 * @details VMM_VINPUT_EVENT_DESTROY_KEYBOARD 且销毁的是本上下文的键盘时清空
 *          vkbd；VMM_VINPUT_EVENT_DESTROY_MOUSE 且销毁的是本上下文的鼠标时
 *          清空 vmou；两者都返回 NOTIFY_OK，其余事件返回 NOTIFY_DONE。
 *
 * @param[in] nb 通知块，通过 container_of() 反查所属的虚拟屏幕上下文
 * @param[in] evt 事件类型
 * @param[in] data 事件数据，此处为 struct vmm_virtual_input_event *
 *
 * @return NOTIFY_OK 表示事件已处理，NOTIFY_DONE 表示不关心
 */
static int virtual_screen_virtual_input_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    struct vmm_virtual_input_event *event = data;
    struct virtual_screen_context  *cntx  = container_of(nb, struct virtual_screen_context, vinp_client);

    if (evt == VMM_VINPUT_EVENT_DESTROY_KEYBOARD) {
        if (cntx->vkbd == event->data) {
            /* Clear vkeyboard pointer */
            cntx->vkbd = NULL;
        }

        return NOTIFY_OK;
    } else if (evt == VMM_VINPUT_EVENT_DESTROY_MOUSE) {
        if (cntx->vmou == event->data) {
            /* Clear vmouse pointer */
            cntx->vmou = NULL;
        }

        return NOTIFY_OK;
    }

    /* We are only interested in destroy events
     * so, don't care about this event.
     */
    return NOTIFY_DONE;
}

/**
 * @brief 帧缓冲被抢占时的保存回调
 *
 * @details 由 fb_open() 注册，在其它使用者要接管帧缓冲时被调用，依次：
 *          先置 freeze 阻断新的输入与刷新（必须是第一步），撤销硬绑定，
 *          断开输入处理器，复位按键/鼠标跟踪状态，最后用背景色擦除屏幕，
 *          把干净的屏幕交还出去。
 *
 * @param[in] info 被接管的帧缓冲，本函数未使用
 * @param[in] private 对应的虚拟屏幕上下文
 */
static void virtual_screen_save(struct frame_buffer_info *info, void *private)
{
    struct virtual_screen_context *cntx = private;

    /* Set freeze state (Must be first step) */
    cntx->freeze                        = TRUE;

    /* Switch back to original settings for hard bind */
    virtual_screen_hard_switch_back(cntx);

    /* Disconnect input handler */
    input_disconnect_handler(&cntx->hndl);

    /* Reset event tracking state */
    cntx->key_event   = FALSE;
    cntx->key_code    = 0;
    cntx->key_value   = 0;
    cntx->mouse_event = FALSE;
    cntx->mouse_btn   = 0;
    cntx->mouse_dx    = 0;
    cntx->mouse_dy    = 0;
    cntx->mouse_dz    = 0;

    /* Erase display */
    virtual_screen_blank_display(cntx);
}

/**
 * @brief 帧缓冲归还后的恢复回调
 *
 * @details 依次清空退出键状态、恢复 variable screen info 与颜色表、擦除
 *          屏幕、重新连接输入处理器，最后清除 freeze 标志（必须是最后一步，
 *          确保恢复期间不会收到事件）。
 *
 * @param[in] info 归还的帧缓冲，本函数未使用
 * @param[in] private 对应的虚拟屏幕上下文
 */
static void virtual_screen_restore(struct frame_buffer_info *info, void *private)
{
    struct virtual_screen_context *cntx = private;

    /* Clear escape key state */
    cntx->esc_key_state                 = 0;

    /* Set current variable screen info */
    fb_set_var(cntx->info, &cntx->var);

    /* Set current color map */
    fb_set_cmap(&cntx->cmap, cntx->info);

    /* Erase display */
    virtual_screen_blank_display(cntx);

    /* Connect input handler */
    input_connect_handler(&cntx->hndl);

    /* Clear freeze state (Must be last step) */
    cntx->freeze = FALSE;
}

/**
 * @brief 虚拟屏幕线程的主循环：等待工作或超时刷新
 *
 * @details 每次以 work_timeout（1e9/refresh_rate 纳秒）为超时等待 work_avail；
 *          超时说明该刷新了，按 is_hard 调用 virtual_screen_hard_refresh() 或
 *          virtual_screen_soft_refresh()；任何错误都跳出循环否则加锁取出一个
 *          工作节点，遇 VSCREEN_WORK_EXIT 置退出标志，释放节点后按标志跳出。
 *          循环结束后置 freeze 并清空队列中剩余的工作节点。
 *
 * @param[in,out] cntx 目标虚拟屏幕上下文
 */
static void virtual_screen_process(struct virtual_screen_context *cntx)
{
    int                         rc;
    uint64_t                    timeout;
    irq_flags_t                 flags;
    bool                        do_exit = FALSE;
    double_list_t              *l;
    struct virtual_screen_work *work;

    for (;;) {
        /* Try to wait for work with timeout */
        timeout = cntx->work_timeout;
        rc      = vmm_completion_wait_timeout(&cntx->work_avail, &timeout);

        /* If we timedout then refresh virtual screen */
        if (rc == VMM_ERR_TIMEDOUT) {
            if (cntx->is_hard) {
                rc = virtual_screen_hard_refresh(cntx);
            } else {
                rc = virtual_screen_soft_refresh(cntx);
            }
        }

        /* Got error hence bail-out */
        if (rc) {
            break;
        }

        /* Try to dequeue work */
        vmm_spin_lock_irq_save(&cntx->work_list_lock, flags);

        if (list_empty(&cntx->work_list)) {
            vmm_spin_unlock_irq_restore(&cntx->work_list_lock, flags);
            continue;
        }

        l    = list_pop(&cntx->work_list);
        work = list_entry(l, struct virtual_screen_work, head);
        vmm_spin_unlock_irq_restore(&cntx->work_list_lock, flags);

        /* Process work */
        switch (work->type) {
            case VSCREEN_WORK_EXIT:
                do_exit = TRUE;
                break;

            default:
                break;
        }

        /* Free work */
        vmm_free(work);

        /* If we got exit then break */
        if (do_exit) {
            break;
        }
    }

    /* Set freeze state */
    cntx->freeze = TRUE;

    /* Flush all pending work */
    vmm_spin_lock_irq_save(&cntx->work_list_lock, flags);

    while (!list_empty(&cntx->work_list)) {
        l    = list_pop(&cntx->work_list);
        work = list_entry(l, struct virtual_screen_work, head);
        vmm_free(work);
    }

    vmm_spin_unlock_irq_restore(&cntx->work_list_lock, flags);
}

/**
 * @brief 初始化虚拟屏幕上下文及其所有运行期资源
 *
 * @details 用静态原子计数生成 "virtual_screen-%d" 名字；清 freeze 与退出键
 *          状态；注册并连接输入处理器（订阅 EV_SYN/EV_KEY/EV_REL/EV_ABS）；
 *          fb_open() 注册 save/restore 回调；挑选不小于当前分辨率的视频模式
 *          并 fb_check_var()/fb_set_var()；分配 8 项颜色表并填入 8 种 ANSI
 *          颜色、置默认前景白/背景黑后 fb_set_cmap()；保存当前 smem 起始地址
 *          与长度；复位事件跟踪状态与硬绑定标志；按 refresh_rate 计算工作超时
 *          并初始化工作队列与完成量；最后注册虚拟显示与虚拟输入通知客户端。
 *          任一步失败都按 goto 标签逐级回滚已申请的资源。
 *
 * @param[in,out] cntx 待初始化的虚拟屏幕上下文
 *
 * @return VMM_OK 表示成功，否则返回首个失败步骤的错误码
 */
static int virtual_screen_setup(struct virtual_screen_context *cntx)
{
    int             rc;
    static atomic_t setup_count = ARCH_ATOMIC_INITIALIZER(0);

    /* Give some name to context */
    arch_atomic_inc(&setup_count);
    vmm_snprintf(cntx->name, sizeof(cntx->name), "virtual_screen-%d", (uint32_t)arch_atomic_read(&setup_count));

    /* Clear freeze state */
    cntx->freeze        = FALSE;

    /* Clear escape key state */
    cntx->esc_key_state = 0;

    /* Setup input handler */
    cntx->hndl.name     = cntx->name;
    cntx->hndl.evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY) | BIT_MASK(EV_REL) | BIT_MASK(EV_ABS);
    cntx->hndl.event    = virtual_screen_event;
    cntx->hndl.private  = cntx;
    rc                  = input_register_handler(&cntx->hndl);

    if (rc) {
        goto setup_fail;
    }

    /* Connect input handler */
    rc = input_connect_handler(&cntx->hndl);

    if (rc) {
        goto unreg_ihndl;
    }

    /* Open frame buffer*/
    rc = fb_open(cntx->info, virtual_screen_save, virtual_screen_restore, cntx);

    if (rc) {
        goto discon_ihndl;
    }

    /* Find video mode with equal or greater resolution */
    cntx->mode = fb_find_best_mode(&cntx->info->var, &cntx->info->modelist);

    if (!cntx->mode) {
        rc = VMM_ERR_FAIL;
        goto release_fb;
    }

    /* Convert video mode to variable screen info */
    fb_videomode_to_var(&cntx->var, cntx->mode);
    cntx->var.bits_per_pixel = cntx->info->var.bits_per_pixel;
    cntx->var.activate       = FB_ACTIVATE_NOW;

    /* Check and update variable screen info */
    rc                       = fb_check_var(cntx->info, &cntx->var);

    if (rc) {
        goto release_fb;
    }

    /* Set current variable screen info */
    rc = fb_set_var(cntx->info, &cntx->var);

    if (rc) {
        goto release_fb;
    }

    /* Alloc color map */
    rc = fb_alloc_cmap(&cntx->cmap, 8, 0);

    if (rc) {
        goto release_fb;
    }

    cntx->cmap.red[VSCREEN_COLOR_BLACK]     = 0x0000;
    cntx->cmap.green[VSCREEN_COLOR_BLACK]   = 0x0000;
    cntx->cmap.blue[VSCREEN_COLOR_BLACK]    = 0x0000;
    cntx->cmap.red[VSCREEN_COLOR_RED]       = 0xffff;
    cntx->cmap.green[VSCREEN_COLOR_RED]     = 0x0000;
    cntx->cmap.blue[VSCREEN_COLOR_RED]      = 0x0000;
    cntx->cmap.red[VSCREEN_COLOR_GREEN]     = 0x0000;
    cntx->cmap.green[VSCREEN_COLOR_GREEN]   = 0xffff;
    cntx->cmap.blue[VSCREEN_COLOR_GREEN]    = 0x0000;
    cntx->cmap.red[VSCREEN_COLOR_YELLOW]    = 0xffff;
    cntx->cmap.green[VSCREEN_COLOR_YELLOW]  = 0xffff;
    cntx->cmap.blue[VSCREEN_COLOR_YELLOW]   = 0x0000;
    cntx->cmap.red[VSCREEN_COLOR_BLUE]      = 0x0000;
    cntx->cmap.green[VSCREEN_COLOR_BLUE]    = 0x0000;
    cntx->cmap.blue[VSCREEN_COLOR_BLUE]     = 0xffff;
    cntx->cmap.red[VSCREEN_COLOR_MAGENTA]   = 0xffff;
    cntx->cmap.green[VSCREEN_COLOR_MAGENTA] = 0x0000;
    cntx->cmap.blue[VSCREEN_COLOR_MAGENTA]  = 0xffff;
    cntx->cmap.red[VSCREEN_COLOR_CYAN]      = 0x0000;
    cntx->cmap.green[VSCREEN_COLOR_CYAN]    = 0xffff;
    cntx->cmap.blue[VSCREEN_COLOR_CYAN]     = 0xffff;
    cntx->cmap.red[VSCREEN_COLOR_WHITE]     = 0xffff;
    cntx->cmap.green[VSCREEN_COLOR_WHITE]   = 0xffff;
    cntx->cmap.blue[VSCREEN_COLOR_WHITE]    = 0xffff;
    cntx->fc                                = VSCREEN_DEFAULT_FC;
    cntx->bc                                = VSCREEN_DEFAULT_BC;

    /* Set color map */
    rc                                      = fb_set_cmap(&cntx->cmap, cntx->info);

    if (rc) {
        goto dealloc_cmap;
    }

    /* Save current smem start address and length */
    rc = fb_get_smem(cntx->info, &cntx->smem_start, &cntx->smem_len);

    if (rc) {
        goto dealloc_cmap;
    }

    /* Reset event tracking state */
    cntx->key_event    = FALSE;
    cntx->key_code     = 0;
    cntx->key_value    = 0;
    cntx->mouse_event  = FALSE;
    cntx->mouse_btn    = 0;
    cntx->mouse_dx     = 0;
    cntx->mouse_dy     = 0;
    cntx->mouse_dz     = 0;

    /* Make sure hard bind state is off */
    cntx->hard_vdis    = FALSE;

    /* Setup work queue */
    cntx->work_timeout = udiv64(1000000000ULL, cntx->refresh_rate);
    INIT_SPIN_LOCK(&cntx->work_list_lock);
    INIT_LIST_HEAD(&cntx->work_list);
    INIT_COMPLETION(&cntx->work_avail);

    /* Register virtual_display notifier client */
    cntx->vdis_client.notifier_call = &virtual_screen_virtual_display_notification;
    cntx->vdis_client.priority      = 0;
    rc                              = vmm_virtual_display_register_client(&cntx->vdis_client);

    if (rc) {
        goto dealloc_cmap;
    }

    /* Register virtual_input notifier client */
    cntx->vinp_client.notifier_call = &virtual_screen_virtual_input_notification;
    cntx->vinp_client.priority      = 0;
    rc                              = vmm_virtual_input_register_client(&cntx->vinp_client);

    if (rc) {
        goto unreg_virtual_display_client;
    }

    return VMM_OK;

unreg_virtual_display_client:
    vmm_virtual_display_unregister_client(&cntx->vdis_client);
dealloc_cmap:
    fb_dealloc_cmap(&cntx->cmap);
release_fb:
    fb_release(cntx->info);
discon_ihndl:
    input_disconnect_handler(&cntx->hndl);
unreg_ihndl:
    input_unregister_handler(&cntx->hndl);
setup_fail:
    return rc;
}

/**
 * @brief 释放虚拟屏幕上下文占用的全部资源
 *
 * @details 依次撤销硬绑定、注销虚拟输入与虚拟显示通知客户端、释放颜色表、
 *          fb_release()、断开并注销输入处理器；三个可失败的调用按
 *          fb_release -> 断开 -> 注销 的顺序返回第一个错误码。
 *
 * @param[in,out] cntx 待清理的虚拟屏幕上下文
 *
 * @return VMM_OK 表示全部成功，否则返回首个非零错误码
 */
static int virtual_screen_cleanup(struct virtual_screen_context *cntx)
{
    int rc, rc1, rc2;

    /* Switch back to original settings for hard bind */
    virtual_screen_hard_switch_back(cntx);

    /* Unregister virtual_input notifier client */
    vmm_virtual_input_unregister_client(&cntx->vinp_client);

    /* Unregister virtual_display notifier client */
    vmm_virtual_display_unregister_client(&cntx->vdis_client);

    /* Dealloc color map */
    fb_dealloc_cmap(&cntx->cmap);

    /* Release frame buffer */
    rc  = fb_release(cntx->info);

    /* Disconnect input handler */
    rc1 = input_disconnect_handler(&cntx->hndl);

    /* Unregister input handler */
    rc2 = input_unregister_handler(&cntx->hndl);

    if (rc) {
        return rc;
    } else if (rc1) {
        return rc1;
    } else if (rc2) {
        return rc2;
    }

    return VMM_OK;
}

/**
 * @brief 延迟执行最终清理的工作项
 *
 * @details 由系统工作队列在虚拟屏幕线程之外执行：持锁把对应的链表元素从
 *          全局链表摘除，释放虚拟屏幕上下文，销毁（已退出的）工作线程，最后
 *          释放链表元素自身。
 *
 * @param[in] work 内嵌在 struct virtual_screen_list_elt 中的清理工作项
 */
static void virtual_screen_cleanup_work(vmm_work_t *work)
{
    struct virtual_screen_list_elt *velt = container_of(work, struct virtual_screen_list_elt, cleanup_work);
    irq_flags_t                     flags;

    /* Remove framebuffer from list */
    vmm_spin_lock_irq_save(&virtual_screenctrl.virtual_screen_list_lock, flags);
    list_del(&velt->head);
    vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);

    /* Free virtual_screen context */
    vmm_free(velt->cntx);

    /* Destroy thread */
    vmm_threads_destroy(velt->thread);

    /* Free virtual_screen list element */
    vmm_free(velt);
}

/**
 * @brief 虚拟屏幕线程入口
 *
 * @details 先进入 virtual_screen_process() 循环处理刷新与工作项，直到收到
 *          退出请求；随后调用 virtual_screen_cleanup() 释放资源，并把
 *          cleanup_work 投递到系统工作队列，由其它线程完成线程销毁与内存
 *          释放（避免线程销毁自身）。
 *
 * @param[in] data 指向 struct virtual_screen_list_elt 的链表元素
 *
 * @return virtual_screen_cleanup() 的返回值
 */
static int virtual_screen_thread(void *data)
{
    int                             rc   = VMM_OK;
    struct virtual_screen_list_elt *velt = data;
    struct virtual_screen_context  *cntx = velt->cntx;

    /* Process work until some one signals exit */
    virtual_screen_process(cntx);

    /* Cleanup virtual_screen */
    rc = virtual_screen_cleanup(cntx);

    /* Schedule a thread cleanup work */
    vmm_workqueue_schedule_work(NULL, &velt->cleanup_work);

    return rc;
}

/**
 * @brief 按帧缓冲查找已绑定的虚拟屏幕链表元素
 *
 * @details 持全局链表锁遍历 virtual_screen_list，比较元素的 cntx->info 与
 *          传入指针，命中后先解锁再返回。
 *
 * @param[in] info 待查找的帧缓冲
 *
 * @return 匹配的链表元素；未绑定则返回 NULL
 */
static struct virtual_screen_list_elt *virtual_screen_frame_buffer_info_find(struct frame_buffer_info *info)
{
    irq_flags_t                     flags;
    struct virtual_screen_list_elt *velt = NULL;

    vmm_spin_lock_irq_save(&virtual_screenctrl.virtual_screen_list_lock, flags);
    list_for_each_entry(velt, &virtual_screenctrl.virtual_screen_list, head)
    {
        if (velt->cntx->info == info) {
            vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);
            return velt;
        }
    }
    vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);

    return NULL;
}

/**
 * @brief 把指定的帧缓冲绑定为某个虚拟显示的镜像屏幕
 *
 * @details 只允许在 Orphan（或线程）上下文调用；校验 info/vdis 非空、
 *          refresh_rate 落在 [VSCREEN_REFRESH_RATE_MIN, VSCREEN_REFRESH_RATE_MAX]、
 *          帧缓冲为 FB_VISUAL_TRUECOLOR 且尚未被绑定；随后分配上下文、保存
 *          全部参数，调用 virtual_screen_setup()，分配并挂入全局链表元素，
 *          最后创建并启动名为 "virtual_screen/<info->name>" 的工作线程。
 *          任一步失败都沿 goto 标签逐级回滚。
 *
 * @param[in] is_hard 绑定方式：TRUE 为硬绑定（直接把物理屏幕切到虚拟显示内存），
 *            FALSE 为软绑定（周期性地把像素拷到帧缓冲）
 * @param[in] refresh_rate 屏幕刷新率（Hz）
 * @param[in] esc_key_code0 退出组合键中的第 0 个 input 键码
 * @param[in] esc_key_code1 退出组合键中的第 1 个 input 键码
 * @param[in] esc_key_code2 退出组合键中的第 2 个 input 键码
 * @param[in] info 要显示的目标帧缓冲
 * @param[in] vdis 被镜像的虚拟显示
 * @param[in] vkbd 用于注入键盘事件的虚拟键盘，可为 NULL
 * @param[in] vmou 用于注入鼠标事件的虚拟鼠标，可为 NULL
 *
 * @return VMM_OK 表示绑定成功，否则返回错误码
 */
int virtual_screen_bind(
    bool is_hard, uint32_t refresh_rate, uint32_t esc_key_code0, uint32_t esc_key_code1, uint32_t esc_key_code2, struct frame_buffer_info *info,
    struct vmm_virtual_display *vdis, struct vmm_vkeyboard *vkbd, struct vmm_vmouse *vmou)
{
    int                             rc = VMM_ERR_FAIL;
    struct virtual_screen_context  *cntx;
    struct virtual_screen_list_elt *velt = NULL;
    irq_flags_t                     flags;
    char                            name[VMM_FIELD_NAME_SIZE];

    /* Can be called from Orphan (or Thread) context only */
    BUG_ON(!vmm_scheduler_orphan_context());

    /* Sanity checks */
    if (!info || !vdis) {
        return VMM_ERR_INVALID;
    }

    if ((refresh_rate < VSCREEN_REFRESH_RATE_MIN) || (VSCREEN_REFRESH_RATE_MAX < refresh_rate) || (info->fix.visual != FB_VISUAL_TRUECOLOR)) {
        return VMM_ERR_INVALID;
    }

    /* Ensure this framebuffer is not already binded */
    if (NULL != virtual_screen_frame_buffer_info_find(info)) {
        return VMM_ERR_ALREADY;
    }

    /* Alloc virtual_screen context */
    cntx = vmm_zalloc(sizeof(struct virtual_screen_context));

    if (!cntx) {
        rc = VMM_ERR_NOMEM;
        goto err_list;
    }

    /* Save parameters */
    cntx->is_hard         = is_hard;
    cntx->refresh_rate    = refresh_rate;
    cntx->esc_key_code[0] = esc_key_code0;
    cntx->esc_key_code[1] = esc_key_code1;
    cntx->esc_key_code[2] = esc_key_code2;
    cntx->info            = info;
    cntx->vdis            = vdis;
    cntx->vkbd            = vkbd;
    cntx->vmou            = vmou;

    /* Setup and intialize virtual_screen */
    rc                    = virtual_screen_setup(cntx);

    if (rc) {
        goto err_cntx;
    }

    /* Allocate and add framebuffer info list element */
    velt = vmm_zalloc(sizeof(struct virtual_screen_list_elt));

    if (!velt) {
        rc = VMM_ERR_NOMEM;
        goto err_setup;
    }

    velt->cntx = cntx;
    INIT_LIST_HEAD(&velt->head);
    INIT_WORK(&velt->cleanup_work, virtual_screen_cleanup_work);

    vmm_spin_lock_irq_save(&virtual_screenctrl.virtual_screen_list_lock, flags);
    list_add(&velt->head, &virtual_screenctrl.virtual_screen_list);
    vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);

    /* Create and run virtual_screen thread */
    vmm_snprintf(name, sizeof(name), "virtual_screen/%s", info->name);
    velt->thread = vmm_threads_create(name, virtual_screen_thread, velt, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!velt->thread) {
        rc = VMM_ERR_FAIL;
        goto err_thread_create;
    }

    rc = vmm_threads_start(velt->thread);

    if (VMM_OK != rc) {
        goto err_thread_start;
    }

    return VMM_OK;

err_thread_start:
    vmm_threads_destroy(velt->thread);
err_thread_create:
    vmm_spin_lock_irq_save(&virtual_screenctrl.virtual_screen_list_lock, flags);
    list_del(&velt->head);
    vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);
    vmm_free(velt);
err_setup:
    virtual_screen_cleanup(cntx);
err_cntx:
    vmm_free(cntx);
err_list:

    return rc;
}

VMM_ERR_XPORT_SYMBOL(virtual_screen_bind);

/**
 * @brief 解除某个帧缓冲上的虚拟屏幕绑定
 *
 * @details 按帧缓冲查找绑定元素，找到后向对应上下文投递 VSCREEN_WORK_EXIT
 *          请求；函数本身只负责投递请求，实际的资源释放由该虚拟屏幕线程
 *          异步完成（最终由 cleanup_work 回收）。
 *
 * @param[in] info 要解除绑定的帧缓冲
 *
 * @return VMM_OK 表示退出请求已投递；未找到绑定则返回 VMM_ERR_NOTAVAIL
 */
int virtual_screen_unbind(struct frame_buffer_info *info)
{
    struct virtual_screen_list_elt *velt = NULL;

    velt                                 = virtual_screen_frame_buffer_info_find(info);

    if (NULL == velt) {
        return VMM_ERR_NOTAVAIL;
    }

    virtual_screen_enqueue_work(velt->cntx, VSCREEN_WORK_EXIT);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(virtual_screen_unbind);

/**
 * @brief 模块初始化入口
 *
 * @details 初始化全局虚拟屏幕链表的自旋锁与链表头，使后续 bind/unbind
 *          可以在加锁状态下操作链表。
 *
 * @return 恒为 0
 */
static int __init virtual_screen_init(void)
{
    INIT_SPIN_LOCK(&virtual_screenctrl.virtual_screen_list_lock);
    INIT_LIST_HEAD(&virtual_screenctrl.virtual_screen_list);

    return 0;
}

/**
 * @brief 模块退出入口
 *
 * @details 持锁遍历全局虚拟屏幕链表，为每个上下文投递 VSCREEN_WORK_EXIT，
 *          由各自的线程异步完成清理；源码 TODO 指出模块内存可能在退出
 *          工作真正执行之前就被释放。
 */
static void __exit virtual_screen_exit(void)
{
    irq_flags_t                     flags;
    struct virtual_screen_list_elt *velt = NULL;

    /* TODO: The module memory might be freed before exit work
     * is executed by virtual_screen thread.
     */
    vmm_spin_lock_irq_save(&virtual_screenctrl.virtual_screen_list_lock, flags);
    list_for_each_entry(velt, &virtual_screenctrl.virtual_screen_list, head)
    {
        virtual_screen_enqueue_work(velt->cntx, VSCREEN_WORK_EXIT);
    }
    vmm_spin_unlock_irq_restore(&virtual_screenctrl.virtual_screen_list_lock, flags);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
