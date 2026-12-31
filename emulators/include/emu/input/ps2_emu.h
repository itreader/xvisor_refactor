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
 * @file ps2_emu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief PS/2 keyboard/mouse emulation
 *
 * The source has been largely adapted from QEMU include/hw/input/ps2.h
 *
 * QEMU PS/2 keyboard/mouse emulation
 *
 * Copyright (c) 2003 Fabrice Bellard
 *
 * The original code is licensed under the GPL.
 */
#ifndef __PS2_EMU_H__
#define __PS2_EMU_H__

#include <vio/vmm_virtual_input.h>
#include <vmm_spinlocks.h>

/** @brief PS/2 模拟器模块初始化优先级，紧随虚拟输入子系统之后 */
#define PS2_EMU_IPRIORITY     (VMM_VINPUT_IPRIORITY + 1)

/**
 * @name 键盘命令（主机发往键盘）
 * @{
 */
#define KBD_CMD_SET_LEDS      0xED /* Set keyboard leds */ /**< 设置指示灯 */
#define KBD_CMD_ECHO          0xEE /**< 回显下一字节 */
#define KBD_CMD_SCANCODE      0xF0 /* Get/set scancode set */ /**< 读取或设置扫描码集 */
#define KBD_CMD_GET_ID        0xF2 /* get keyboard ID */ /**< 读取键盘 ID */
#define KBD_CMD_SET_RATE      0xF3 /* Set typematic rate */ /**< 设置重复速率 */
#define KBD_CMD_ENABLE        0xF4 /* Enable scanning */ /**< 使能扫描 */
#define KBD_CMD_RESET_DISABLE 0xF5 /* reset and disable scanning */ /**< 复位并禁止扫描 */
#define KBD_CMD_RESET_ENABLE  0xF6 /* reset and enable scanning */ /**< 复位并使能扫描 */
#define KBD_CMD_RESET         0xFF /* Reset */ /**< 复位键盘 */
/** @} */

/**
 * @name 键盘应答
 * @{
 */
#define KBD_REPLY_POR         0xAA /* Power on reset */ /**< 上电复位自检通过 */
#define KBD_REPLY_ID          0xAB /**< 命令字节回显 */
#define KBD_REPLY_ACK         0xFA /* Command ACK */ /**< 命令已被接受 */
#define KBD_REPLY_RESEND      0xFE /* Command NACK, send the cmd again */ /**< 命令校验失败，要求重发 */
/** @} */

/**
 * @name 鼠标命令（主机发往鼠标）
 * @{
 */
#define AUX_SET_SCALE11       0xE6 /* Set 1:1 scaling */ /**< 设置 1:1 缩放 */
#define AUX_SET_SCALE21       0xE7 /* Set 2:1 scaling */ /**< 设置 2:1 缩放 */
#define AUX_SET_RES           0xE8 /* Set resolution */ /**< 设置分辨率（后跟一个字节） */
#define AUX_GET_SCALE         0xE9 /**< 读取状态并复位会话 */
#define AUX_SET_STREAM        0xEA /* Set stream mode */ /**< 进入流模式 */
#define AUX_POLL              0xEB /* Poll */ /**< 立即返回一帧状态包 */
#define AUX_RESET_WRAP        0xEC /* Reset wrap mode */ /**< 退出回环模式 */
#define AUX_SET_WRAP          0xEE /* Set wrap mode */ /**< 进入回环模式 */
#define AUX_SET_REMOTE        0xF0 /* Set remote mode */ /**< 进入远程模式 */
#define AUX_GET_TYPE          0xF2 /* Get type */ /**< 读取设备类型 */
#define AUX_SET_SAMPLE        0xF3 /* Set sample rate */ /**< 设置采样率（后跟一个字节） */
#define AUX_ENABLE_DEV        0xF4 /* Enable aux device */ /**< 使能鼠标 */
#define AUX_DISABLE_DEV       0xF5 /* Disable aux device */ /**< 禁止鼠标 */
#define AUX_SET_DEFAULT       0xF6 /**< 恢复默认数据上报配置 */
#define AUX_RESET             0xFF /* Reset aux device */ /**< 复位鼠标 */
#define AUX_ACK               0xFA /* Command byte ACK. */ /**< 命令应答 */
/** @} */

/**
 * @name 鼠标状态位（AUX_GET_SCALE/AUX_POLL 返回的状态字节）
 * @{
 */
#define MOUSE_STATUS_REMOTE   0x40 /**< 处于远程模式 */
#define MOUSE_STATUS_ENABLED  0x20 /**< 设备已使能 */
#define MOUSE_STATUS_SCALE21  0x10 /**< 采用 2:1 缩放 */
/** @} */

/** @brief PS/2 输出队列容量（字节） */
#define PS2_EMU_QUEUE_SIZE    256

/**
 * @brief          PS/2 设备的字节环形输出队列
 *
 * @details        设备产生的应答与数据包先入队，由键盘控制器读取；
 *                 队列满时丢弃新字节并撤销待触发的中断。
 */
struct ps2_emu_queue {
    uint8_t data[PS2_EMU_QUEUE_SIZE]; /**< 环形缓冲区 */
    int     rptr, wptr, count; /**< 读指针、写指针与当前有效字节数 */
};

/**
 * @brief          PS/2 设备公共状态（键盘与鼠标共用）
 *
 * @details        write_cmd 记录正在等待参数字节的命令；每当队列由空变非空，
 *                 通过 update_irq 回调通知键盘控制器拉低/拉高中断线。
 */
struct ps2_emu_state {
    vmm_spinlock_t       lock; /**< 保护队列与命令状态的自旋锁 */
    struct ps2_emu_queue queue; /**< 待主机读取的输出队列 */
    int32_t              write_cmd; /**< 最近接收的命令字节，0 表示无待处理命令 */
    void (*update_irq)(void *, int); /**< 通知控制器更新中断电平的回调 */
    void *update_arg; /**< 上述回调的上下文参数 */
};

/**
 * @brief          PS/2 键盘模拟实例
 *
 * @details        扫描码翻译（translate）按 PC 转换集 1 规则把高位扫描码展开，
 *                 ledstate 由 KBD_CMD_SET_LEDS 写入并同步给虚拟键盘。
 */
struct ps2_emu_keyboard {
    vmm_spinlock_t        lock; /**< 保护键盘实例状态的自旋锁 */
    struct ps2_emu_state  state; /**< 队列与命令状态 */
    int                   scan_enabled; /**< 扫描是否使能 */
    /* Xvisor uses QEMU-like translated PC scancodes internally.
     * To avoid multiple conversions we do the translation (if any)
     * in the PS/2 emulation not the keyboard controller.
     */
    int                   translate; /**< 是否输出转换后的 PC 扫描码 */
    int                   scancode_set; /* 1=XT, 2=AT, 3=PS/2 */ /**< 当前扫描码集 */
    int                   ledstate; /**< 指示灯状态位 */
    struct vmm_vkeyboard *keyboard; /**< 挂接的虚拟键盘设备 */
};

/**
 * @brief          PS/2 鼠标模拟实例
 *
 * @details        位移在流模式下由事件回调累积并按 mouse_type 规定的包长上报，
 *                 远程模式下仅在 AUX_POLL 时输出；mouse_detect_state 用于
 *                 IntelliMouse/Explorer 的分阶段类型探测。
 */
struct ps2_emu_mouse {
    vmm_spinlock_t       lock; /**< 保护鼠标实例状态的自旋锁 */
    struct ps2_emu_state state; /**< 队列与命令状态 */
    uint8_t              mouse_status; /**< 缩放/远程/使能等状态位 */
    uint8_t              mouse_resolution; /**< 分辨率代码（AUX_SET_RES 参数） */
    uint8_t              mouse_sample_rate; /**< 采样率（AUX_SET_SAMPLE 参数） */
    uint8_t              mouse_wrap; /**< 是否处于回环模式 */
    uint8_t              mouse_type; /* 0 = PS2, 3 = IMPS/2, 4 = IMEX */ /**< 鼠标类型，决定包长 */
    uint8_t              mouse_detect_state; /**< 类型探测进度 */
    int                  mouse_dx;   /* current values, needed for 'poll' mode */ /**< 待上报的 X 位移 */
    int                  mouse_dy; /**< 待上报的 Y 位移 */
    int                  mouse_dz; /**< 待上报的滚轮位移 */
    uint8_t              mouse_buttons; /**< 待上报的按键状态位 */
    struct vmm_vmouse   *mouse; /**< 挂接的虚拟鼠标设备 */
};

/* ===== PS/2 Queue APIs ===== */
/**
 * @brief          把一个应答/数据字节压入 PS/2 设备输出队列
 *
 */
void     ps2_emu_queue(struct ps2_emu_state *s, int b);

/**
 * @brief          从 PS/2 设备输出队列取出一个字节
 *
 *
 */
uint32_t ps2_emu_read_data(struct ps2_emu_state *s);

/* ===== Keyboard Emulation APIs ===== */
/**
 * @brief          分配并初始化一个 PS/2 键盘模拟实例
 *
 */
struct ps2_emu_keyboard *ps2_emu_alloc_keyboard(const char *name, void (*update_irq)(void *, int), void *update_arg);

/**
 * @brief          销毁 PS/2 键盘实例并释放其内存
 *
 *
 */
int                      ps2_emu_free_keyboard(struct ps2_emu_keyboard *k);

/**
 * @brief          硬复位 PS/2 键盘：清空队列并回到初始扫描配置
 *
 */
int                      ps2_emu_reset_keyboard(struct ps2_emu_keyboard *k);

/**
 * @brief          键盘命令状态机：处理控制器发往键盘的数据字节
 *
 *
 */
int                      ps2_emu_write_keyboard(struct ps2_emu_keyboard *k, int val);

/**
 * @brief          设置键盘扫描码转换标志
 *
 */
int                      ps2_emu_keyboard_set_translation(struct ps2_emu_keyboard *k, int mode);

/* ===== Mouse Emulation APIs ===== */
/**
 * @brief          分配并初始化一个 PS/2 鼠标模拟实例
 *
 */
struct ps2_emu_mouse *ps2_emu_alloc_mouse(const char *name, void (*update_irq)(void *, int), void *update_arg);

/**
 * @brief          销毁 PS/2 鼠标实例并释放其内存
 *
 *
 */
int                   ps2_emu_free_mouse(struct ps2_emu_mouse *m);

/**
 * @brief          复位 PS/2 鼠标：清空队列并把全部设备参数归零
 *
 */
int                   ps2_emu_reset_mouse(struct ps2_emu_mouse *m);

/**
 * @brief          鼠标命令状态机：处理控制器发往鼠标的数据字节
 *
 *
 */
int                   ps2_emu_write_mouse(struct ps2_emu_mouse *m, int val);

/**
 * @brief          向鼠标模型注入一个假的位移事件
 *
 * @details        用于在没有真实输入时保持主机侧鼠标状态同步。
 *
 */
int                   ps2_emu_mouse_fake_event(struct ps2_emu_mouse *m);

#endif /* __PS2_EMU_H__ */
