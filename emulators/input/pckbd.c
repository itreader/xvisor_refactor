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
 * @file pckbd.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief i8042 键盘/鼠标控制器模拟器
 *
 * @details 本源文件实现 i8042（8042 键盘控制器）模拟器，负责命令寄存器、
 *          数据寄存器、状态寄存器、输出端口 P2 以及 IRQ1（键盘）/IRQ12
 *          （鼠标）中断的模拟；具体的键盘、鼠标协议字节由 PS/2 设备模型
 *          （ps2_emu）产生和消费。
 *
 * The source has been largely adapted from QEMU hw/input/pckbd.c
 *
 * QEMU PC keyboard emulation
 * Copyright (c) 2003 Fabrice Bellard
 *
 * The original code is licensed under the GPL.
 */

#include <emu/input/ps2_emu.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "i8042 Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (PS2_EMU_IPRIORITY + 1)
#define MODULE_INIT      i8042_emulator_init
#define MODULE_EXIT      i8042_emulator_exit

/* PC 键盘调试开关：打开 DEBUG_KBD 后 DPRINTF 才会真正输出 */
// #define DEBUG_KBD
#ifdef DEBUG_KBD
/** @brief 以 "KBD: " 为前缀输出键盘调试信息；未定义 DEBUG_KBD 时展开为空 */
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
        printf("KBD: " fmt, ##__VA_ARGS__);                                                                                                          \
    } while (0)
#else
#define DPRINTF(fmt, ...)
#endif

/** @name 键盘控制器命令（写入命令寄存器 0x64 的字节）
 *  @{
 */
#define KBD_CCMD_READ_MODE     0x20  /**< 读取方式寄存器 */
#define KBD_CCMD_WRITE_MODE    0x60  /**< 写入方式寄存器（后续一字节为方式值） */
#define KBD_CCMD_GET_VERSION   0xA1  /**< 读取控制器版本 */
#define KBD_CCMD_MOUSE_DISABLE 0xA7  /**< 禁止鼠标接口 */
#define KBD_CCMD_MOUSE_ENABLE  0xA8  /**< 使能鼠标接口 */
#define KBD_CCMD_TEST_MOUSE    0xA9  /**< 鼠标接口测试 */
#define KBD_CCMD_SELF_TEST     0xAA  /**< 控制器自身测试（成功回 0x55） */
#define KBD_CCMD_KBD_TEST      0xAB  /**< 键盘接口测试 */
#define KBD_CCMD_KBD_DISABLE   0xAD  /**< 禁止键盘接口 */
#define KBD_CCMD_KBD_ENABLE    0xAE  /**< 使能键盘接口 */
#define KBD_CCMD_READ_INPORT   0xC0  /**< 读取输入端口 P1 */
#define KBD_CCMD_READ_OUTPORT  0xD0  /**< 读取输出端口 P2 */
#define KBD_CCMD_WRITE_OUTPORT 0xD1  /**< 写入输出端口 P2（后续一字节为端口值） */
#define KBD_CCMD_WRITE_OBUF    0xD2  /**< 将后续一字节写入键盘输出缓冲 */
#define KBD_CCMD_WRITE_AUX_OBUF                                                                                                                      \
    0xD3                             /**< 将后续一字节写入输出缓冲，如同由辅助（鼠标）
                                        设备发起 */
#define KBD_CCMD_WRITE_MOUSE    0xD4 /**< 将后续一字节发给鼠标 */
#define KBD_CCMD_DISABLE_A20    0xDD /**< 关闭 A20 地址线（仅 HP vectra 支持？） */
#define KBD_CCMD_ENABLE_A20     0xDF /**< 打开 A20 地址线（仅 HP vectra 支持？） */
#define KBD_CCMD_PULSE_BITS_3_0 0xF0 /**< 脉冲输出端口 P2 的 bit3-0 */
#define KBD_CCMD_RESET          0xFE /**< 脉冲 P2 的 bit0，即令 CPU 复位 */
#define KBD_CCMD_NO_OP          0xFF /**< 不脉冲 P2 的任何位（空操作） */
/** @} */

/** @name 键盘命令（发给键盘设备的数据字节）
 *  @{
 */
#define KBD_CMD_SET_LEDS        0xED /**< 设置键盘指示灯 */
#define KBD_CMD_ECHO            0xEE /**< 回显命令 */
#define KBD_CMD_GET_ID          0xF2 /**< 读取键盘 ID */
#define KBD_CMD_SET_RATE        0xF3 /**< 设置重复（typematic）速率 */
#define KBD_CMD_ENABLE          0xF4 /**< 使能扫描 */
#define KBD_CMD_RESET_DISABLE   0xF5 /**< 复位并禁止扫描 */
#define KBD_CMD_RESET_ENABLE    0xF6 /**< 复位并使能扫描 */
#define KBD_CMD_RESET           0xFF /**< 复位键盘 */
/** @} */

/** @name 键盘应答字节
 *  @{
 */
#define KBD_REPLY_POR           0xAA /**< 上电复位完成 */
#define KBD_REPLY_ACK           0xFA /**< 命令应答（ACK） */
#define KBD_REPLY_RESEND        0xFE /**< 命令未应答（NACK），请重发 */
/** @} */

/** @name 状态寄存器位定义
 *  @{
 */
#define KBD_STAT_OBF            0x01 /**< 键盘输出缓冲非空 */
#define KBD_STAT_IBF            0x02 /**< 键盘输入缓冲满 */
#define KBD_STAT_SELFTEST       0x04 /**< 自身测试通过 */
#define KBD_STAT_CMD            0x08 /**< 上次写入为命令（0 表示数据） */
#define KBD_STAT_UNLOCKED       0x10 /**< 键盘未锁定（为 0 表示已锁定） */
#define KBD_STAT_MOUSE_OBF      0x20 /**< 鼠标输出缓冲非空 */
#define KBD_STAT_GTO            0x40 /**< 通用收发超时 */
#define KBD_STAT_PERR           0x80 /**< 奇偶校验错误 */
/** @} */

/** @name 控制器方式寄存器位定义
 *  @{
 */
#define KBD_MODE_KBD_INT        0x01 /**< 键盘数据触发 IRQ1 */
#define KBD_MODE_MOUSE_INT      0x02 /**< 鼠标数据触发 IRQ12 */
#define KBD_MODE_SYS            0x04 /**< 系统标志位（用途待定） */
#define KBD_MODE_NO_KEYLOCK     0x08 /**< 置位时 keylock 不影响键盘 */
#define KBD_MODE_DISABLE_KBD    0x10 /**< 禁止键盘接口 */
#define KBD_MODE_DISABLE_MOUSE  0x20 /**< 禁止鼠标接口 */
#define KBD_MODE_KCC            0x40 /**< 扫描码转换为 PC 格式 */
#define KBD_MODE_RFU            0x80 /**< 保留位 */
/** @} */

/** @name 输出端口 P2 位定义
 *  @{
 */
#define KBD_OUT_RESET           0x01 /**< 1 为正常工作，0 为复位 */
#define KBD_OUT_A20             0x02 /**< A20 地址线门控（仅 x86） */
#define KBD_OUT_OBF             0x10 /**< 键盘输出缓冲非空 */
#define KBD_OUT_MOUSE_OBF       0x20 /**< 鼠标输出缓冲非空 */
/** @} */

/** @name 鼠标（辅助设备）命令与应答
 *  @{
 */
#define AUX_SET_SCALE11         0xE6 /**< 设置 1:1 缩放 */
#define AUX_SET_SCALE21         0xE7 /**< 设置 2:1 缩放 */
#define AUX_SET_RES             0xE8 /**< 设置分辨率 */
#define AUX_GET_SCALE           0xE9 /**< 读取缩放因子 */
#define AUX_SET_STREAM          0xEA /**< 设置流模式 */
#define AUX_POLL                0xEB /**< 立即上报一个数据包 */
#define AUX_RESET_WRAP          0xEC /**< 退出回环（wrap）模式 */
#define AUX_SET_WRAP            0xEE /**< 进入回环（wrap）模式 */
#define AUX_SET_REMOTE          0xF0 /**< 设置远程模式 */
#define AUX_GET_TYPE            0xF2 /**< 读取鼠标类型 */
#define AUX_SET_SAMPLE          0xF3 /**< 设置采样率 */
#define AUX_ENABLE_DEV          0xF4 /**< 使能辅助设备 */
#define AUX_DISABLE_DEV         0xF5 /**< 禁止辅助设备 */
#define AUX_SET_DEFAULT         0xF6 /**< 恢复默认参数 */
#define AUX_RESET               0xFF /**< 复位辅助设备 */
#define AUX_ACK                 0xFA /**< 命令应答（ACK） */
/** @} */

/** @name 鼠标状态寄存器位
 *  @{
 */
#define MOUSE_STATUS_REMOTE     0x40 /**< 处于远程模式 */
#define MOUSE_STATUS_ENABLED    0x20 /**< 设备已使能 */
#define MOUSE_STATUS_SCALE21    0x10 /**< 处于 2:1 缩放 */
/** @} */

/** @name 待取数据设备位掩码（s->pending 的取值）
 *  @{
 */
#define KBD_PENDING_KBD         1    /**< 键盘有数据待取 */
#define KBD_PENDING_AUX         2    /**< 鼠标（辅助设备）有数据待取 */
/** @} */

/**
 * @brief i8042 键盘控制器模拟器的内部状态
 */
typedef struct i8042_emu_state {
    struct vmm_guest        *guest;      /**< 所属客户机，中断注入时使用 */
    struct ps2_emu_keyboard *kbd;        /**< 键盘 PS/2 设备模型 */
    struct ps2_emu_mouse    *mouse;      /**< 鼠标 PS/2 设备模型 */

    uint8_t is_mouse;                    /**< 移除时据此决定释放鼠标还是键盘 */
    uint8_t write_cmd;                   /**< 非 0 表示数据端口的下一次写入是命令的后续数据字节 */
    uint8_t status;                      /**< 状态寄存器（KBD_STAT_* 位） */
    uint8_t mode;                        /**< 方式寄存器（KBD_MODE_* 位） */
    uint8_t outport;                     /**< 输出端口 P2 的当前值 */
    uint8_t pending;                     /**< 已有数据待取的设备位掩码（KBD_PENDING_*） */

    uint32_t        irq_kbd;             /**< 键盘中断号（对应 IRQ1） */
    uint32_t        irq_mouse;           /**< 鼠标中断号（对应 IRQ12） */
    uint32_t       *a20_out;             /**< A20 门控输出（本实现未支持，仅打印提示） */
    physical_addr_t mask;                /**< 内存映射接口的地址掩码，用于区分状态/数据端口 */
    vmm_spinlock_t  lock;                /**< 保护上述寄存器状态的自旋锁 */
} i8042_emu_state_t;

/**
 * @brief          依据 pending 与方式寄存器刷新状态/输出端口，并向 guest 注入键盘、鼠标中断
 *
 * @param[in,out]  s  i8042 状态结构指针，读取 pending/mode 并更新 status、outport，
 *                   最终按计算出的电平注入 irq_kbd、irq_mouse
 *
 * @details        先清掉 KBD_STAT_OBF/KBD_STAT_MOUSE_OBF 与对应的输出端口位；
 *                 pending 非 0 时置 OBF（键盘数据优先级高于鼠标数据），仅当
 *                 pending 为 KBD_PENDING_AUX 时才额外置 MOUSE_OBF，并按方式
 *                 寄存器的鼠标/键盘中断使能位决定中断电平。
 *
 * @note           锁内只更新寄存器，中断注入在释放锁后进行。
 * @note           XXX：KBD_MODE_DISABLE_KBD 置位时不产生键盘中断的做法可能不
 *                 准确，但可避免模拟精确的时序延迟。
 */
static void i8042_update_irq(i8042_emu_state_t *s)
{
    int irq_kbd_level, irq_mouse_level;

    vmm_spin_lock(&s->lock);
    irq_kbd_level   = 0;
    irq_mouse_level = 0;
    s->status &= ~(KBD_STAT_OBF | KBD_STAT_MOUSE_OBF);
    s->outport &= ~(KBD_OUT_OBF | KBD_OUT_MOUSE_OBF);

    if (s->pending) {
        s->status |= KBD_STAT_OBF;
        s->outport |= KBD_OUT_OBF;

        /* kbd data takes priority over aux data.  */
        if (s->pending == KBD_PENDING_AUX) {
            s->status |= KBD_STAT_MOUSE_OBF;
            s->outport |= KBD_OUT_MOUSE_OBF;

            if (s->mode & KBD_MODE_MOUSE_INT) {
                irq_mouse_level = 1;
            }
        } else {
            if ((s->mode & KBD_MODE_KBD_INT) && !(s->mode & KBD_MODE_DISABLE_KBD)) {
                irq_kbd_level = 1;
            }
        }
    }

    vmm_spin_unlock(&s->lock);
    vmm_device_emulate_emulate_irq(s->guest, s->irq_kbd, irq_kbd_level);
    vmm_device_emulate_emulate_irq(s->guest, s->irq_mouse, irq_mouse_level);
}

/**
 * @brief          键盘 PS/2 设备的 IRQ 更新回调：记录键盘数据是否待取
 *
 * @param[in]      opaque  i8042 状态结构指针（由 PS/2 设备回传的上下文）
 * @param[in]      level   中断电平：非 0 表示键盘队列有数据，置 KBD_PENDING_KBD；
 *                         0 表示清除该挂起位
 *
 * @details        更新 pending 位后立即调用 i8042_update_irq() 重新计算状态
 *                 寄存器与 IRQ1 电平。
 */
static void kbd_update_kbd_irq(void *opaque, int level)
{
    i8042_emu_state_t *s = (i8042_emu_state_t *)opaque;

    if (level) {
        s->pending |= KBD_PENDING_KBD;
    } else {
        s->pending &= ~KBD_PENDING_KBD;
    }

    i8042_update_irq(s);
}

/**
 * @brief          鼠标 PS/2 设备的 IRQ 更新回调：记录鼠标数据是否待取
 *
 * @param[in]      opaque  i8042 状态结构指针（由 PS/2 设备回传的上下文）
 * @param[in]      level   中断电平：非 0 时置 KBD_PENDING_AUX，0 时清除该挂起位
 *
 * @details        更新 pending 位后调用 i8042_update_irq()，据此刷新状态寄存器
 *                 与 IRQ12 电平。
 */
static void kbd_update_aux_irq(void *opaque, int level)
{
    i8042_emu_state_t *s = (i8042_emu_state_t *)opaque;

    if (level) {
        s->pending |= KBD_PENDING_AUX;
    } else {
        s->pending &= ~KBD_PENDING_AUX;
    }

    i8042_update_irq(s);
}

/**
 * @brief          读取 i8042 状态寄存器（命令/状态端口 0x64）
 *
 * @param[in]      opaque  i8042 状态结构指针
 * @param[in]      addr    访问地址，本回调不使用（由调用方端口选择保证）
 * @param[in]      size    访问宽度，本回调不使用
 *
 * @return         状态寄存器 s->status 的当前值（低 8 位有效）
 */
static uint64_t kbd_read_status(void *opaque, physical_addr_t addr, unsigned size)
{
    i8042_emu_state_t *s = opaque;
    int                val;
    val = s->status;
    DPRINTF("kbd: read status=0x%02x\n", val);
    return val;
}

/**
 * @brief          把一个字节压入指定 PS/2 设备的数据队列
 *
 * @param[in]      s    i8042 状态结构指针，提供 kbd 与 mouse 设备模型
 * @param[in]      b    待入队的应答/数据字节
 * @param[in]      aux  非 0 表示目标为鼠标（辅助设备），0 表示键盘
 */
static void kbd_queue(i8042_emu_state_t *s, int b, int aux)
{
    if (aux) {
        ps2_emu_queue(&s->mouse->state, b);
    } else {
        ps2_emu_queue(&s->kbd->state, b);
    }
}

/**
 * @brief          写入输出端口 P2 并处理 A20 门控与 CPU 复位请求
 *
 * @param[in,out]  s    i8042 状态结构指针，val 存入其 outport 字段
 * @param[in]      val  输出端口值，bit0 为复位（0 表示请求复位），bit1 为 A20 门控
 *
 * @note           A20 中断输出与 guest 复位请求当前只打印提示信息，尚未真正
 *                 实现（QEMU 对应接口被注释掉）。
 */
static void outport_write(i8042_emu_state_t *s, uint32_t val)
{
    DPRINTF("kbd: write outport=0x%02x\n", val);
    s->outport = val;

    if (s->a20_out) {
        vmm_printf("i8042 Emulator: A20 IRQ not supported!\n");
        // qemu_set_irq(*s->a20_out, (val >> 1) & 1);
    }

    if (!(val & 1)) {
        vmm_printf("i8042 Emulator: Reset the guest.\n");
        // qemu_system_reset_request();
    }
}

/**
 * @brief          处理写入命令寄存器（0x64）的控制器命令
 *
 * @param[in]      opaque  i8042 状态结构指针
 * @param[in]      addr    访问地址，本回调不使用（由调用方端口选择保证）
 * @param[in]      val     控制器命令字节（KBD_CCMD_* 取值）
 * @param[in]      size    访问宽度，本回调不使用
 *
 * @details        读取类命令（读方式、读输入/输出端口、自检等）通过 kbd_queue()
 *                 把结果字节压入键盘队列；写入类命令（写方式、写输出端口、写
 *                 输出缓冲、写鼠标数据）记录到 s->write_cmd，等待下一次数据端口
 *                 写入由 kbd_write_data() 完成。使能/禁止键盘接口会同步更新
 *                 KBD_MODE_DISABLE_KBD 并刷新中断。
 *
 * @note           高 4 位全为 1 的 0xF? 命令属于脉冲命令族（判断依据为
 *                 KBD_CCMD_PULSE_BITS_3_0），此处按 bit0 把它改写成
 *                 KBD_CCMD_RESET（bit0 为 0）或 KBD_CCMD_NO_OP（bit0 为 1），
 *                 模拟脉冲输出端口 P2 bit0 以触发 CPU 复位的行为。
 * @note           未知命令仅打印告警，不会回送 NACK。
 */
static void kbd_write_command(void *opaque, physical_addr_t addr, uint64_t val, unsigned size)
{
    i8042_emu_state_t *s = opaque;

    DPRINTF("kbd: write cmd=0x%02x\n", val);

    /* Bits 3-0 of the output port P2 of the keyboard controller may be pulsed
     * low for approximately 6 micro seconds. Bits 3-0 of the KBD_CCMD_PULSE
     * command specify the output port bits to be pulsed.
     * 0: Bit should be pulsed. 1: Bit should not be modified.
     * The only useful version of this command is pulsing bit 0,
     * which does a CPU reset.
     */
    if ((val & KBD_CCMD_PULSE_BITS_3_0) == KBD_CCMD_PULSE_BITS_3_0) {
        if (!(val & 1)) {
            val = KBD_CCMD_RESET;
        } else {
            val = KBD_CCMD_NO_OP;
        }
    }

    switch (val) {
        case KBD_CCMD_READ_MODE:
            kbd_queue(s, s->mode, 0);
            break;

        case KBD_CCMD_WRITE_MODE:
        case KBD_CCMD_WRITE_OBUF:
        case KBD_CCMD_WRITE_AUX_OBUF:
        case KBD_CCMD_WRITE_MOUSE:
        case KBD_CCMD_WRITE_OUTPORT:
            s->write_cmd = val;
            break;

        case KBD_CCMD_MOUSE_DISABLE:
            s->mode |= KBD_MODE_DISABLE_MOUSE;
            break;

        case KBD_CCMD_MOUSE_ENABLE:
            s->mode &= ~KBD_MODE_DISABLE_MOUSE;
            break;

        case KBD_CCMD_TEST_MOUSE:
            kbd_queue(s, 0x00, 0);
            break;

        case KBD_CCMD_SELF_TEST:
            s->status |= KBD_STAT_SELFTEST;
            kbd_queue(s, 0x55, 0);
            break;

        case KBD_CCMD_KBD_TEST:
            kbd_queue(s, 0x00, 0);
            break;

        case KBD_CCMD_KBD_DISABLE:
            s->mode |= KBD_MODE_DISABLE_KBD;
            i8042_update_irq(s);
            break;

        case KBD_CCMD_KBD_ENABLE:
            s->mode &= ~KBD_MODE_DISABLE_KBD;
            i8042_update_irq(s);
            break;

        case KBD_CCMD_READ_INPORT:
            kbd_queue(s, 0x80, 0);
            break;

        case KBD_CCMD_READ_OUTPORT:
            kbd_queue(s, s->outport, 0);
            break;

        case KBD_CCMD_ENABLE_A20:
            if (s->a20_out) {
                vmm_printf("A20 Enable Interrupt not supported.\n");
                // qemu_irq_raise(*s->a20_out);
            }

            s->outport |= KBD_OUT_A20;
            break;

        case KBD_CCMD_DISABLE_A20:
            if (s->a20_out) {
                vmm_printf("A20 Disable Interrupt not supported.\n");
                // qemu_irq_lower(*s->a20_out);
            }

            s->outport &= ~KBD_OUT_A20;
            break;

        case KBD_CCMD_RESET:
            vmm_printf("i8042 Emulator: Guest wants to reset itself!\n");
            // qemu_system_reset_request();
            break;

        case KBD_CCMD_NO_OP:
            /* ignore that */
            break;

        default:
            vmm_printf("i8042 Emulator: Unsupported keyboard cmd=0x%02x\n", (int)val);
            break;
    }
}

/**
 * @brief          读取数据寄存器（0x60），即取走一个 PS/2 设备应答字节
 *
 * @param[in]      opaque  i8042 状态结构指针
 * @param[in]      addr    访问地址，本回调不使用（由调用方端口选择保证）
 * @param[in]      size    访问宽度，本回调不使用
 *
 * @return         鼠标（pending 为 KBD_PENDING_AUX）或键盘队列中的一个字节；
 *                 队列已空时 ps2_emu_read_data() 会重复返回上一个字节
 */
static uint64_t kbd_read_data(void *opaque, physical_addr_t addr, unsigned size)
{
    i8042_emu_state_t *s = opaque;
    uint32_t           val;

    if (s->pending == KBD_PENDING_AUX) {
        val = ps2_emu_read_data(&s->mouse->state);
    } else {
        val = ps2_emu_read_data(&s->kbd->state);
    }

    DPRINTF("kbd: read data=0x%02x\n", val);
    return val;
}

/**
 * @brief          处理写入数据端口（0x60）的数据字节
 *
 * @param[in]      opaque  i8042 状态结构指针
 * @param[in]      addr    访问地址，本回调不使用（由调用方端口选择保证）
 * @param[in]      val     数据端口写入值，作为上一条控制器命令的后续数据字节
 * @param[in]      size    访问宽度，本回调不使用
 *
 * @details        依据 s->write_cmd 分派：为 0 时把 val 交给键盘设备模型
 *                 （ps2_emu_write_keyboard）；否则按上一条控制器命令处理——
 *                 写方式寄存器（同时按 KBD_MODE_KCC 设置键盘扫描码转换）、
 *                 写输出缓冲（键盘或鼠标）、写输出端口 P2、写鼠标命令。
 *
 * @note           分派结束后无条件把 s->write_cmd 清零。
 */
static void kbd_write_data(void *opaque, physical_addr_t addr, uint64_t val, unsigned size)
{
    i8042_emu_state_t *s = opaque;

    DPRINTF("kbd: write data=0x%02x\n", val);

    switch (s->write_cmd) {
        case 0:
            ps2_emu_write_keyboard(s->kbd, val);
            break;

        case KBD_CCMD_WRITE_MODE:
            s->mode = val;
            ps2_emu_keyboard_set_translation(s->kbd, (s->mode & KBD_MODE_KCC) != 0);
            /* ??? */
            i8042_update_irq(s);
            break;

        case KBD_CCMD_WRITE_OBUF:
            kbd_queue(s, val, 0);
            break;

        case KBD_CCMD_WRITE_AUX_OBUF:
            kbd_queue(s, val, 1);
            break;

        case KBD_CCMD_WRITE_OUTPORT:
            outport_write(s, val);
            break;

        case KBD_CCMD_WRITE_MOUSE:
            ps2_emu_write_mouse(s->mouse, val);
            break;

        default:
            break;
    }

    s->write_cmd = 0;
}

/* Memory mapped interface */
/**
 * @brief          内存映射方式读取一个字节
 *
 * @param[in]      s     i8042 状态结构指针，提供地址掩码 mask
 * @param[in]      addr  寄存器偏移，仅按 addr 与 mask 相与的结果区分端口
 *
 * @return         addr 与 mask 相与非 0 时返回状态寄存器值，否则返回数据
 *                 寄存器值，两者均截断为 8 位
 */
static uint32_t kbd_mm_readb(i8042_emu_state_t *s, physical_addr_t addr)
{
    if (addr & s->mask) {
        return kbd_read_status(s, 0, 1) & 0xff;
    } else {
        return kbd_read_data(s, 0, 1) & 0xff;
    }
}

/**
 * @brief          内存映射方式写入一个字节
 *
 * @param[in]      s      i8042 状态结构指针，提供地址掩码 mask
 * @param[in]      addr   寄存器偏移，仅按 addr 与 mask 相与的结果区分端口
 * @param[in]      value  待写入的字节值，写入前截断为 8 位
 *
 * @details        addr 与 mask 相与非 0 时视为写命令寄存器（转给
 *                 kbd_write_command），否则视为写数据寄存器（转给
 *                 kbd_write_data）。
 */
static void kbd_mm_writeb(i8042_emu_state_t *s, physical_addr_t addr, uint32_t value)
{
    if (addr & s->mask) {
        kbd_write_command(s, 0, value & 0xff, 1);
    } else {
        kbd_write_data(s, 0, value & 0xff, 1);
    }
}

/**
 * @brief          读取 i8042 的一个 8 位寄存器
 *
 * @param[in]      s     i8042 状态结构指针
 * @param[in]      offset 寄存器偏移，透传给 kbd_mm_readb() 选择端口
 * @param[out]     dst   存放读回值的输出参数（低 8 位有效）
 *
 * @return         恒为 VMM_OK
 */
static int i8042_reg_read(i8042_emu_state_t *s, uint32_t offset, uint32_t *dst)
{
    *dst = kbd_mm_readb(s, offset);
    return VMM_OK;
}

/**
 * @brief          写入 i8042 的一个 8 位寄存器
 *
 * @param[in]      s         i8042 状态结构指针
 * @param[in]      offset    寄存器偏移，透传给 kbd_mm_writeb() 选择端口
 * @param[in]      src_mask  写掩码，本实现未使用（寄存器为 8 位，整字节覆盖写入）
 * @param[in]      val       待写入的值，kbd_mm_writeb() 内部截断为 8 位
 *
 * @return         恒为 VMM_OK
 */
static int i8042_reg_write(i8042_emu_state_t *s, uint32_t offset, uint32_t src_mask, uint32_t val)
{
    kbd_mm_writeb(s, offset, val);
    return VMM_OK;
}

/**
 * @brief          模拟器 8 位读回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内的字节偏移
 * @param[out]     dst     读回值低 8 位的存放地址；读失败时不被写
 *
 * @return         读成功返回 VMM_OK，否则返回 i8042_reg_read() 的错误码
 */
static int i8042_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = i8042_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          模拟器 16 位读回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内偏移
 * @param[out]     dst     读回值的存放地址；读失败时不被写
 *
 * @return         读成功返回 VMM_OK，否则返回 i8042_reg_read() 的错误码
 *
 * @note           i8042 只有 8 位寄存器，故高字节恒为 0。
 */
static int i8042_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = i8042_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          模拟器 32 位读回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内偏移
 * @param[out]     dst     读回值的存放地址
 *
 * @return         直接返回 i8042_reg_read() 的结果（当前实现恒为 VMM_OK）
 *
 * @note           i8042 只有 8 位寄存器，读回的 32 位值高 24 位恒为 0。
 */
static int i8042_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return i8042_reg_read(edev->private, offset, dst);
}

/**
 * @brief          模拟器 8 位写回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内偏移
 * @param[in]      src     待写入的字节值
 *
 * @return         直接返回 i8042_reg_write() 的结果（当前实现恒为 VMM_OK）
 *
 * @note           传给 i8042_reg_write() 的写掩码固定为 0xFFFFFF00，但该掩码
 *                 在底层未被使用，实际是整字节覆盖写入。
 */
static int i8042_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return i8042_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          模拟器 16 位写回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内偏移
 * @param[in]      src     待写入的值，底层只保留低 8 位
 *
 * @return         直接返回 i8042_reg_write() 的结果（当前实现恒为 VMM_OK）
 */
static int i8042_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return i8042_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          模拟器 32 位写回调
 *
 * @param[in]      edev    模拟器设备，private 字段为 i8042 状态结构
 * @param[in]      offset  设备内偏移
 * @param[in]      src     待写入的值，底层只保留低 8 位
 *
 * @return         直接返回 i8042_reg_write() 的结果（当前实现恒为 VMM_OK）
 */
static int i8042_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return i8042_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          模拟器 reset 回调：把控制器寄存器恢复为上电默认值
 *
 * @param[in]      edev  模拟器设备，private 字段为 i8042 状态结构
 *
 * @return         键盘与鼠标均复位成功返回 VMM_OK，否则返回 PS/2 复位失败的
 *                 错误码
 *
 * @details        锁内将方式寄存器置为键盘/鼠标中断使能，状态寄存器置为
 *                 KBD_STAT_CMD|KBD_STAT_UNLOCKED，输出端口置为
 *                 KBD_OUT_RESET|KBD_OUT_A20（正常模式且 A20 打开），并清空
 *                 pending；随后依次复位鼠标和键盘的 PS/2 设备模型。
 *
 * @note           鼠标复位失败时直接返回，不再复位键盘；键盘复位失败只打印
 *                 提示，但错误码仍会返回给调用方。
 */
static int i8042_emulator_reset(vmm_emulate_device_t *edev)
{
    int                rc = VMM_OK;
    i8042_emu_state_t *s  = edev->private;

    vmm_spin_lock(&s->lock);

    s->mode    = KBD_MODE_KBD_INT | KBD_MODE_MOUSE_INT;
    s->status  = KBD_STAT_CMD | KBD_STAT_UNLOCKED;
    s->outport = KBD_OUT_RESET | KBD_OUT_A20;
    s->pending = 0;

    vmm_spin_unlock(&s->lock);

    if ((rc = ps2_emu_reset_mouse(s->mouse)) != VMM_OK) {
        vmm_printf("Failed to reset mouse!\n");
        return rc;
    }

    if ((rc = ps2_emu_reset_keyboard(s->kbd)) != VMM_OK) {
        vmm_printf("Failed to reset keyboard!\n");
    }

    return rc;
}

/**
 * @brief          模拟器 probe 回调：分配并初始化 i8042 状态与 PS/2 设备模型
 *
 * @param[in]      guest  承载该模拟器的客户机，存入状态供中断注入使用
 * @param[in]      edev   模拟器设备；读取其设备树节点的 interrupts 属性，
 *                        成功后把新建状态写回 edev->private
 * @param[in]      eid    匹配到的设备树节点描述符，本函数未使用
 *
 * @return         成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM，设备名拼接
 *                 超出 64 字节缓冲区返回 VMM_ERR_OVERFLOW，读取中断属性
 *                 失败返回设备树的错误码
 *
 * @details        interrupts 属性的第 0 个单元作为键盘中断号、第 1 个单元
 *                 作为鼠标中断号；设备名由 "客户机名/DT 节点名" 拼成，
 *                 并分别创建键盘（回调 kbd_update_kbd_irq）与鼠标
 *                 （回调 kbd_update_aux_irq）的 PS/2 设备模型。
 *
 * @note           中途失败时只释放状态结构本身，已创建的键盘/鼠标对象
 *                 不会被销毁。
 */
static int i8042_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                rc = VMM_OK;
    char               name[64];
    i8042_emu_state_t *s;

    s = vmm_zalloc(sizeof(i8042_emu_state_t));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto i8042_emulator_probe_fail;
    }

    s->guest = guest;

    rc       = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq_kbd, 0);

    if (rc) {
        goto i8042_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq_mouse, 1);

    if (rc) {
        goto i8042_emulator_probe_freestate_fail;
    }

    INIT_SPIN_LOCK(&s->lock);

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto i8042_emulator_probe_freestate_fail;
    }

    s->mouse = ps2_emu_alloc_mouse(name, kbd_update_aux_irq, s);

    if (!s->mouse) {
        rc = VMM_ERR_NOMEM;
        goto i8042_emulator_probe_freestate_fail;
    }

    s->kbd = ps2_emu_alloc_keyboard(name, kbd_update_kbd_irq, s);

    if (!s->kbd) {
        rc = VMM_ERR_NOMEM;
        goto i8042_emulator_probe_freestate_fail;
    }

    edev->private = s;

    return VMM_OK;

i8042_emulator_probe_freestate_fail:
    vmm_free(s);
i8042_emulator_probe_fail:
    return rc;
}

/**
 * @brief          模拟器 remove 回调：销毁 PS/2 设备模型并释放状态
 *
 * @param[in]      edev  模拟器设备，其 private 字段为待释放的 i8042 状态
 *
 * @return         private 为空时返回 VMM_OK，否则返回 ps2_emu_free_mouse()
 *                 或 ps2_emu_free_keyboard() 的结果
 *
 * @note           分支依据是 s->is_mouse，而该字段在本文件从未被赋值
 *                 （分配时清零，故恒为 0），实际只会释放键盘，鼠标对象泄漏。
 */
static int i8042_emulator_remove(vmm_emulate_device_t *edev)
{
    int                rc = VMM_OK;
    i8042_emu_state_t *s  = edev->private;

    if (s) {
        if (s->is_mouse) {
            rc       = ps2_emu_free_mouse(s->mouse);
            s->mouse = NULL;
        } else {
            rc     = ps2_emu_free_keyboard(s->kbd);
            s->kbd = NULL;
        }

        vmm_free(s);
    }

    return rc;
}

/** @brief i8042 模拟器的设备树匹配表：输入类节点，compatible 为 i8042,keyboard,mouse */
static struct vmm_device_tree_nodeid i8042_emuid_table[] = {
    {
     .type       = "input",
     .compatible = "i8042,keyboard,mouse",
     .data       = (const void *)NULL,
     },
    {/* end of list */},
};

/**
 * @brief i8042 模拟器操作表
 *
 * @details 以小端方式向 guest 暴露 8/16/32 位读写接口，并挂接 probe、reset、
 *          remove 回调；寄存器实际都是 8 位，宽读只做零扩展，宽写只取低字节。
 */
static vmm_emulator_t i8042_emulator = {
    .name        = "i8042",
    .match_table = i8042_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = i8042_emulator_probe,
    .read8       = i8042_emulator_read8,
    .write8      = i8042_emulator_write8,
    .read16      = i8042_emulator_read16,
    .write16     = i8042_emulator_write16,
    .read32      = i8042_emulator_read32,
    .write32     = i8042_emulator_write32,
    .reset       = i8042_emulator_reset,
    .remove      = i8042_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 i8042 模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator() 的结果，
 *                 注册成功时为 VMM_OK
 */
static int __init i8042_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&i8042_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit i8042_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&i8042_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
