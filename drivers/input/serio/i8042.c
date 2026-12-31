/**
 * @file drivers/input/serio/i8042.c
 * @brief 中文简要说明
 */
/*
 *  i8042 keyboard and mouse controller driver for Linux
 *
 *  Copyright (c) 1999-2004 Vojtech Pavlik
 *  Modified and ported to XVisor by Himanshu Chauhan <hschauhan@nulltrace.org>
 */

/*
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file i8042.c
 * @brief PS/2 控制器 8042 的 serio 端口驱动：注册键盘与辅助口、收发命令与数据字节、
 *        处理中断并支持主动多路复用与挂起/恢复
 *
 * @details 本文件是 XVisor 从 Linux 3.x 移植的 i8042 键盘/鼠标控制器驱动，向
 *          serio 子系统注册若干串行端口（PS/2 键盘口、PS/2 辅助口，或主动多路复用
 *          模式下的 4 个 mux 口），并把控制器 0x60（数据）与 0x64（命令/状态）端口
 *          上产生的字节向上层协议（如 libps2、atkbd、psmouse）投递。主要职责：
 *          1) 命令与数据字节收发：i8042_wait_read、i8042_wait_write 轮询状态寄存器的
 *             输出缓冲满位（OBF）与输入缓冲满位（IBF）做握手；__i8042_command 依据
 *             command 高 4 位（响应字节数）与次高 4 位（参数字节数）编排
 *             "写命令—写参数—读响应"序列；i8042_command 在其外加 i8042_lock 自旋锁，
 *             i8042_kbd_write、i8042_aux_write 分别把字节送往键盘口与辅助口。
 *          2) AUX/KBD 多路复用：i8042_set_mux_mode 通过内部自环命令探测控制器是否
 *             支持 Synaptics/Phoenix/Insyde/LCS 主动多路复用规范，i8042_check_mux 据此
 *             切换模式，i8042_enable_mux_ports 逐个启用 4 个 mux 口；中断侧按状态字节
 *             高两位解出 mux 口号。
 *          3) 中断处理：i8042_interrupt 是最核心入口，读状态与数据、判定端口归属、
 *             经 i8042_filter 过滤杂字节后调用 serio_interrupt；i8042_aux_test_irq 仅
 *             用于探测期验证 AUX 中断是否真的可达。
 *          4) 探测与初始化：i8042_controller_check、i8042_controller_selftest、
 *             i8042_controller_init 完成存在性确认、上电自检与 CTR 设定（含非翻译
 *             模式与键盘锁处理），i8042_check_aux 以多重自环/外联测试判定 AUX 口存在。
 *          5) 挂起/恢复：CONFIG_PM 下 i8042_controller_reset 把控制器还原为 BIOS 初始
 *             CTR，i8042_controller_resume 重新拉起端口与 mux；对应的 pm ops 由
 *             i8042_pm_suspend/resume/thaw/reset/restore 提供。
 *          6) 主动模式与 panic 灯语：i8042_start/i8042_stop 由 serio 核心在端口注册/
 *             注销时调用来开关 port->exists 标志；i8042_panic_blink 在内核 panic 时
 *             闪烁键盘 LED，并被登记进全局 panic_blink 函数指针。
 *          7) 模块 init/exit：i8042_init 依次做平台初始化、控制器存在性确认、注册
 *             panic_blink 并登记 vmm 驱动；i8042_exit 反向注销。i8042_driver_probe
 *             按内核参数开关（nokbd、noaux、nomux 等）编排 setup_aux/setup_kbd，
 *             最终 i8042_register_ports 注册所有 serio 端口。
 *          并发纪律：i8042_lock（自旋锁）串行化 i8042_command 与中断处理，且要求
 *          i8042_wait_read/write 必须在持锁状态下调用；i8042_mutex（互斥锁，经
 *          i8042_lock_chip/unlock_chip 存取）供写 AUX/KBD 口或直接下发命令的高层
 *          使用者持有，防止两个端口的并发命令相互中断。
 *          本文件保留了若干被预处理关闭或半成形的代码路径（如被零恒假预处理分支
 *          屏蔽的 i8042_shutdown、被 FIXME 绕过的 AUX 中断自检），均按现状登记。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/serio/i8042.c
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/delay.h>
#include <linux/err.h>
#include <linux/i8042.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include <linux/types.h>

#include <asm/io.h>

#define MODULE_DESC      "i8042 keyboard and mouse controller driver"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIO_IPRIORITY + 1)
#define MODULE_INIT      i8042_init
#define MODULE_EXIT      i8042_exit

/* FIXME: The panic_blink function pointer is provided by linux kernel
 * in <linux_source>/kernel/panic.c
 *
 * This function pointer in only set by i8042 driver in linux
 * kernel hence, we provide it here.
 */
long (*panic_blink)(int state);
EXPORT_SYMBOL(panic_blink);

static bool i8042_nokbd;
module_param_named(nokbd, i8042_nokbd, bool, 0);
MODULE_PARM_DESC(nokbd, "Do not probe or use KBD port.");

static bool i8042_noaux;
module_param_named(noaux, i8042_noaux, bool, 0);
MODULE_PARM_DESC(noaux, "Do not probe or use AUX (mouse) port.");

static bool i8042_nomux;
module_param_named(nomux, i8042_nomux, bool, 0);
MODULE_PARM_DESC(nomux, "Do not check whether an active multiplexing controller is present.");

static bool i8042_unlock;
module_param_named(unlock, i8042_unlock, bool, 0);
MODULE_PARM_DESC(unlock, "Ignore keyboard lock.");

static bool i8042_reset;
module_param_named(reset, i8042_reset, bool, 0);
MODULE_PARM_DESC(reset, "Reset controller during init and cleanup.");

static bool i8042_direct;
module_param_named(direct, i8042_direct, bool, 0);
MODULE_PARM_DESC(direct, "Put keyboard port into non-translated mode.");

static bool i8042_dumbkbd;
module_param_named(dumbkbd, i8042_dumbkbd, bool, 0);
MODULE_PARM_DESC(dumbkbd, "Pretend that controller can only read data from keyboard");

static bool i8042_noloop;
module_param_named(noloop, i8042_noloop, bool, 0);
MODULE_PARM_DESC(noloop, "Disable the AUX Loopback command while probing for the AUX port");

static bool i8042_notimeout;
module_param_named(notimeout, i8042_notimeout, bool, 0);
MODULE_PARM_DESC(notimeout, "Ignore timeouts signalled by i8042");

#ifdef CONFIG_X86
static bool i8042_dritek;
module_param_named(dritek, i8042_dritek, bool, 0);
MODULE_PARM_DESC(dritek, "Force enable the Dritek keyboard extension");
#endif

#ifdef CONFIG_PNP
static bool i8042_nopnp;
module_param_named(nopnp, i8042_nopnp, bool, 0);
MODULE_PARM_DESC(nopnp, "Do not use PNP to detect controller settings");
#endif

#define DEBUG
#ifdef DEBUG
static bool i8042_debug;
module_param_named(debug, i8042_debug, bool, 0600);
MODULE_PARM_DESC(debug, "Turn i8042 debugging mode on and off");
#endif

/* FIXME: We cannot do i8042_check_aux() hence bypass it. */
static bool i8042_bypass_aux_irq_test = TRUE;

#include "i8042.h"

/*
 * i8042_lock protects serialization between i8042_command and
 * the interrupt handler.
 */
static DEFINE_SPINLOCK(i8042_lock);

/*
 * Writers to AUX and KBD ports as well as users issuing i8042_command
 * directly should acquire i8042_mutex (by means of calling
 * i8042_lock_chip() and i8042_unlock_ship() helpers) to ensure that
 * they do not disturb each other (unfortunately in many i8042
 * implementations write to one of the ports will immediately abort
 * command that is being processed by another port).
 */
static DEFINE_MUTEX(i8042_mutex);

struct i8042_port {
    struct serio *serio;
    int           irq;
    bool          exists;
    signed char   mux;
};

#define I8042_KBD_PORT_NO 0
#define I8042_AUX_PORT_NO 1
#define I8042_MUX_PORT_NO 2
#define I8042_NUM_PORTS   (I8042_NUM_MUX_PORTS + 2)

static struct i8042_port i8042_ports[I8042_NUM_PORTS];

static unsigned char i8042_initial_ctr;
static unsigned char i8042_ctr;
static bool          i8042_mux_present;
static bool          i8042_kbd_irq_registered;
static bool          i8042_aux_irq_registered;
static unsigned char i8042_suppress_kbd_ack;
static vmm_device_t *i8042_platform_device;

static irqreturn_t i8042_interrupt(int irq, void *dev_id);
static bool (*i8042_platform_filter)(unsigned char data, unsigned char str, struct serio *serio);

/**
 * @brief 获取 i8042 芯片级互斥锁，保护一段跨端口的命令序列
 *
 * @details 对 i8042_mutex 加锁。许多 i8042 实现里向一个端口写数据会立刻打断
 *          另一端口正在处理的命令，因此上层（如 libps2 在探测设备时）在连续下发
 *          多条命令前应持有此锁，使各端口操作彼此串行化。与 i8042_unlock_chip
 *          成对使用。注意它与仅保护单次命令与中断互斥的 i8042_lock 自旋锁不同。
 */
void i8042_lock_chip(void)
{
    mutex_lock(&i8042_mutex);
}

EXPORT_SYMBOL(i8042_lock_chip);

/**
 * @brief 释放 i8042 芯片级互斥锁
 *
 * @details 对 i8042_mutex 解锁，与 i8042_lock_chip 成对，标志一段跨端口命令序列
 *          结束、允许其他端口操作继续。
 */
void i8042_unlock_chip(void)
{
    mutex_unlock(&i8042_mutex);
}

EXPORT_SYMBOL(i8042_unlock_chip);

/**
 * @brief 安装一个平台级数据过滤器，用于在中断里拦截不想要的输入字节
 *
 * @details 在持有 i8042_lock（关中断保存标志）下检查全局钩子 i8042_platform_filter：
 *          若已存在过滤器则不动并返回 -EBUSY；否则把 filter 记入该钩子。该钩子随后
 *          由 i8042_filter 在中断上下文调用，命中即丢弃对应字节。
 *
 * @param[in] filter 形如 bool (*)(data, str, serio) 的过滤回调；返回 true 表示该
 *                   字节应被丢弃
 * @return 0 表示安装成功；-EBUSY 表示已有过滤器在场
 */
int i8042_install_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *serio))
{
    uint64_t flags;
    int      ret = 0;

    spin_lock_irq_save(&i8042_lock, flags);

    if (i8042_platform_filter) {
        ret = -EBUSY;
        goto out;
    }

    i8042_platform_filter = filter;

out:
    spin_unlock_irq_restore(&i8042_lock, flags);
    return ret;
}

EXPORT_SYMBOL(i8042_install_filter);

/**
 * @brief 卸载此前由 i8042_install_filter 安装的平台级数据过滤器
 *
 * @details 在持有 i8042_lock（关中断保存标志）下比较全局钩子 i8042_platform_filter
 *          与传入的 filter：只有完全匹配才把钩子清空并返回 0，否则不动并返回 -EINVAL，
 *          以防误删他人安装的过滤器。
 *
 * @param[in] filter 待卸载的过滤回调，须与当前注册的钩子为同一指针
 * @return 0 表示成功卸载；-EINVAL 表示传入指针与当前钩子不匹配
 */
int i8042_remove_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *port))
{
    uint64_t flags;
    int      ret = 0;

    spin_lock_irq_save(&i8042_lock, flags);

    if (i8042_platform_filter != filter) {
        ret = -EINVAL;
        goto out;
    }

    i8042_platform_filter = NULL;

out:
    spin_unlock_irq_restore(&i8042_lock, flags);
    return ret;
}

EXPORT_SYMBOL(i8042_remove_filter);

/*
 * The i8042_wait_read() and i8042_wait_write functions wait for the i8042 to
 * be ready for reading values from it / writing values to it.
 * Called always with i8042_lock held.
 */

/**
 * @brief 轮询等待控制器输出缓冲区就绪（可读）
 *
 * @details 反复读取状态寄存器，只要 OBF（输出缓冲满）位为 0 就说明还没有数据可读，
 *          于是 udelay(50) 后重试，最多 I8042_CTL_TIMEOUT（10000）次；一旦 OBF 置位
 *          或达到上限即退出循环。须持有 i8042_lock 调用。
 *
 * @return 0 表示已可读；-1 表示超时仍未等到 OBF（即 i 计到 I8042_CTL_TIMEOUT）
 */
static int i8042_wait_read(void)
{
    int i = 0;

    while ((~i8042_read_status() & I8042_STR_OBF) && (i < I8042_CTL_TIMEOUT)) {
        udelay(50);
        i++;
    }

    return -(i == I8042_CTL_TIMEOUT);
}

/**
 * @brief 轮询等待控制器输入缓冲区腾空（可写）
 *
 * @details 反复读取状态寄存器，只要 IBF（输入缓冲满）位为 1 就说明控制器还在接收、
 *          不能写入，于是 udelay(50) 后重试，最多 I8042_CTL_TIMEOUT 次；一旦 IBF
 *          清零或达到上限即退出。须持有 i8042_lock 调用。
 *
 * @return 0 表示已可写；-1 表示超时 IBF 仍未清零
 */
static int i8042_wait_write(void)
{
    int i = 0;

    while ((i8042_read_status() & I8042_STR_IBF) && (i < I8042_CTL_TIMEOUT)) {
        udelay(50);
        i++;
    }

    return -(i == I8042_CTL_TIMEOUT);
}

/**
 * @brief 排空控制器键盘与鼠标缓冲区内所有滞留的数据字节
 *
 * @details 持有 i8042_lock（关中断保存标志）后反复读状态：只要 OBF 置位就 udelay(50)
 *          并读走数据端口一个字节（按 AUXDATA 位区分 aux/kbd 做调试打印），最多取走
 *          I8042_BUFFER_SIZE（16）个即停，避免在无控制器时空转。用于命令序列前后清理
 *          残留字节。
 *
 * @return 实际取走（丢弃）的字节数 i；等于 I8042_BUFFER_SIZE 时常被调用方当作
 *         "控制器不存在/缓冲区异常"的判据
 */
static int i8042_flush(void)
{
    uint64_t      flags;
    unsigned char data, str;
    int           i = 0;

    spin_lock_irq_save(&i8042_lock, flags);

    while (((str = i8042_read_status()) & I8042_STR_OBF) && (i < I8042_BUFFER_SIZE)) {
        udelay(50);
        data = i8042_read_data();
        i++;
        dbg("%02x <- i8042 (flush, %s)\n", data, str & I8042_STR_AUXDATA ? "aux" : "kbd");
    }

    spin_unlock_irq_restore(&i8042_lock, flags);

    return i;
}

/**
 * @brief 在控制器上执行一条命令的无锁内核实现
 *
 * @details 命令号 command 用高位段编码字节数：bit 12-15 是待写入的参数字节数，
 *          bit 8-11 是待读回的响应字节数，command 低 8 位才是真正下发给命令寄存器的
 *          命令码。处理流程：
 *          1) 若 noloop 标志开启且命令恰为 AUX_LOOP，直接返回 -1（不做自环）；
 *          2) i8042_wait_write 确认 IBF 清后，把 command 低 8 位写入命令寄存器；
 *          3) 逐个参数字节：每次先 i8042_wait_write，再把 param[i] 写入数据端口；
 *          4) 逐个响应字节：每次先 i8042_wait_read，若命令是 AUX_LOOP 还要确认状态
 *             的 AUXDATA 位置位（否则视为 auxerr 返回 -1），随后从数据端口读回存入
 *             param[i]（输入输出复用同一数组）。
 *          任一步握手超时即返回该负值错误码。本函数不加锁，是否持 i8042_lock 由
 *          调用方负责（i8042_command 会在其外加锁；i8042_check_aux 在中断自检段
 *          已自行持锁后调用它）。
 *
 * @param[in,out] param   参数字节由此读入、响应字节由此写回，输入输出复用同一数组
 * @param[in]     command 编码后的命令号（含参数字节数、响应字节数与命令码）
 * @return 0 表示命令与所有参数/响应字节均成功交换；-1 表示 noloop 屏蔽、读超时、
 *         AUX_LOOP 未走辅助口（auxerr）或握手超时（i8042_wait_* 返回的负值）
 *
 * @note 函数体内的超时返回值直接取自 i8042_wait_*（为 -1），而参数/响应字节数的位域
 *       与上层 i8042.h 宏定义耦合；本文件原注释曾把参数字节数错写成 "bits 8-11"，
 *       本批已据实现更正为 bit 12-15。属代码现状，本批仅登记不改。
 */
static int __i8042_command(unsigned char *param, int command)
{
    int i, error;

    if (i8042_noloop && command == I8042_CMD_AUX_LOOP) {
        return -1;
    }

    error = i8042_wait_write();

    if (error) {
        return error;
    }

    dbg("%02x -> i8042 (command)\n", command & 0xff);
    i8042_write_command(command & 0xff);

    for (i = 0; i < ((command >> 12) & 0xf); i++) {
        error = i8042_wait_write();

        if (error) {
            return error;
        }

        dbg("%02x -> i8042 (parameter)\n", param[i]);
        i8042_write_data(param[i]);
    }

    for (i = 0; i < ((command >> 8) & 0xf); i++) {
        error = i8042_wait_read();

        if (error) {
            dbg("     -- i8042 (timeout)\n");
            return error;
        }

        if (command == I8042_CMD_AUX_LOOP && !(i8042_read_status() & I8042_STR_AUXDATA)) {
            dbg("     -- i8042 (auxerr)\n");
            return -1;
        }

        param[i] = i8042_read_data();
        dbg("%02x <- i8042 (return)\n", param[i]);
    }

    return 0;
}

/**
 * @brief 对外的加锁命令执行入口
 *
 * @details 在持有 i8042_lock（关中断保存标志）下调用 __i8042_command 完成"写命令—
 *          写参数—读响应"序列，随后释放锁。这把锁同时保证与 i8042_interrupt 的互斥：
 *          命令期间不会被中断处理抢走数据端口。导出的通用命令接口，供 libps2 等上层
 *          及本驱动内部各处使用。
 *
 * @param[in,out] param   参数字节输入缓冲兼响应字节输出缓冲，含义同 __i8042_command
 * @param[in]     command 编码后的命令号（参数量、响应量、命令码）
 * @return __i8042_command 的结果：0 表示成功；负值表示超时、auxerr 或被 noloop 屏蔽
 */
int i8042_command(unsigned char *param, int command)
{
    uint64_t flags;
    int      retval;

    spin_lock_irq_save(&i8042_lock, flags);
    retval = __i8042_command(param, command);
    spin_unlock_irq_restore(&i8042_lock, flags);

    return retval;
}

EXPORT_SYMBOL(i8042_command);

/**
 * @brief 通过键盘接口向外发送一个字节
 *
 * @details 作为键盘 serio 端口的 write 回调。持有 i8042_lock（关中断保存标志）后先
 *          i8042_wait_write 等待 IBF 清零，成功才把 c 直接写入数据端口（即把字节转发给
 *          键盘外设）；超时则不写并返回错误码，锁随即释放。
 *
 * @param[in] port 目标 serio 端口（此处仅为占位，函数体未使用它）
 * @param[in] c    要送往键盘接口的字节
 * @return 0 表示已写入；-1 表示等待输入缓冲区腾空超时
 */
static int i8042_kbd_write(struct serio *port, unsigned char c)
{
    uint64_t flags;
    int      retval = 0;

    spin_lock_irq_save(&i8042_lock, flags);

    if (!(retval = i8042_wait_write())) {
        dbg("%02x -> i8042 (kbd-data)\n", c);
        i8042_write_data(c);
    }

    spin_unlock_irq_restore(&i8042_lock, flags);

    return retval;
}

/**
 * @brief 通过辅助（AUX/鼠标）接口向外发送一个字节
 *
 * @details 作为辅助口 serio 端口的 write 回调。从 serio->port_data 取出 i8042_port，
 *          据其 mux 号选择命令：mux 为 -1 表示传统单 AUX 口，走 I8042_CMD_AUX_SEND；
 *          否则是主动多路复用子口，走 I8042_CMD_MUX_SEND 加上子口号。命令经由加锁的
 *          i8042_command 下发，参数即待发送的字节 c。
 *
 * @param[in] serio 目标 serio 端口，其 port_data 指向对应的 i8042_port
 * @param[in] c     要送往辅助接口的字节
 * @return i8042_command 的返回值：0 表示成功，负值表示命令超时或被屏蔽
 */
static int i8042_aux_write(struct serio *serio, unsigned char c)
{
    struct i8042_port *port = serio->port_data;

    return i8042_command(&c, port->mux == -1 ? I8042_CMD_AUX_SEND : I8042_CMD_MUX_SEND + port->mux);
}

/**
 * @brief 关闭 serio 端口时清复位该端口状态：先关中断再重新激活端口
 *
 * @details 键盘口与辅助口共用本函数。依据 serio 是否为 I8042_AUX_PORT_NO 选定对应的
 *          中断位（AUXINT/KBDINT）、禁用位（AUXDIS/KBDDIS）与调试用端口名。流程：
 *          1) 清除中断位、写回 CTR（失败仅 pr_warn），使端口暂时不再发中断；
 *          2) udelay(50) 后清除禁用位并重新置起中断位、写回 CTR（失败 pr_err），
 *             即把端口重新激活；
 *          3) 最后调用 i8042_interrupt(0, NULL) 探测并在处理期间是否有数据冒出来，
 *             顺带把它取走。
 *
 * @param[in] serio 正在被关闭的 serio 端口，用于判定目标是 AUX 口还是 KBD 口
 *
 * @note 原注释称其为 i8042_aux_close 且笼统描述为"先禁用再启用"，但本函数实际同时服务
 *       KBD 口，且第一步只关闭中断位、真正被清除的是禁用位（等于启用端口）；本批已据
 *       实现更正表述。属代码现状，本批仅登记不改。
 */
static void i8042_port_close(struct serio *serio)
{
    int         irq_bit;
    int         disable_bit;
    const char *port_name;

    if (serio == i8042_ports[I8042_AUX_PORT_NO].serio) {
        irq_bit     = I8042_CTR_AUXINT;
        disable_bit = I8042_CTR_AUXDIS;
        port_name   = "AUX";
    } else {
        irq_bit     = I8042_CTR_KBDINT;
        disable_bit = I8042_CTR_KBDDIS;
        port_name   = "KBD";
    }

    i8042_ctr &= ~irq_bit;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_warn("Can't write CTR while closing %s port\n", port_name);
    }

    udelay(50);

    i8042_ctr &= ~disable_bit;
    i8042_ctr |= irq_bit;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_err("Can't reactivate %s port\n", port_name);
    }

    /*
     * See if there is any data appeared while we were messing with
     * port state.
     */
    i8042_interrupt(0, NULL);
}

/**
 * @brief serio 核心在端口即将完成注册时调用：把端口标记为存在
 *
 * @details 从 serio->port_data 取出 i8042_port，置其 exists 为 true 并用 mb() 保证
 *          该标志对中断处理可见，此后 i8042_interrupt 才会向该端口投递数据。
 *
 * @param[in] serio 正在注册的 serio 端口
 * @return 恒为 0（成功）
 */
static int i8042_start(struct serio *serio)
{
    struct i8042_port *port = serio->port_data;

    port->exists            = true;
    mb();
    return 0;
}

/**
 * @brief serio 核心在注销流程中调用：把端口标记为不存在并等待在途中断结束
 *
 * @details 取出 i8042_port 后先把 exists 置 false，使 i8042_interrupt 不再向这个即将
 *          消失的端口发送数据。随后对 AUX 与 KBD 两个 IRQ 都执行 synchronize_irq——
 *          因为存在极小概率 AUX 中断服务于 KBD 口（反之亦然），需同时排空两者；最后把
 *          port->serio 清空。
 *
 * @param[in] serio 正在注销的 serio 端口
 */
static void i8042_stop(struct serio *serio)
{
    struct i8042_port *port = serio->port_data;

    port->exists            = false;

    /*
     * We synchronize with both AUX and KBD IRQs because there is
     * a (very unlikely) chance that AUX IRQ is raised for KBD port
     * and vice versa.
     */
    synchronize_irq(I8042_AUX_IRQ);
    synchronize_irq(I8042_KBD_IRQ);
    port->serio = NULL;
}

/**
 * @brief 过滤掉输入数据流中不希望上报给上层的字节
 *
 * @details 由 i8042_interrupt 调用，运行于关中断且持有 i8042_lock 的上下文。两级过滤：
 *          1) 当 i8042_suppress_kbd_ack 计数非零、且该字节来自键盘口（AUXDATA 位为 0）、
 *             又是 ACK（0xfa）或重发请求（0xfe）时，抑制计数减一并丢弃——用于消化
 *             panic_blink 设 LED 命令带来的多余应答；
 *          2) 若装有 i8042_platform_filter 且其回调返回 true，则同样丢弃该字节。
 *          否则放行。
 *
 * @param[in] data  刚从数据端口读出的字节
 * @param[in] str   与之对应的状态寄存器值，用于区分 aux/kbd 口
 * @param[in] serio 该字节将归属的 serio 端口（可能为 NULL），传给平台过滤器
 * @return true 表示该字节已被过滤、不应上报；false 表示放行
 */
static bool i8042_filter(unsigned char data, unsigned char str, struct serio *serio)
{
    if (unlikely(i8042_suppress_kbd_ack)) {
        if ((~str & I8042_STR_AUXDATA) && (data == 0xfa || data == 0xfe)) {
            i8042_suppress_kbd_ack--;
            dbg("Extra keyboard ACK - filtered out\n");
            return true;
        }
    }

    if (i8042_platform_filter && i8042_platform_filter(data, str, serio)) {
        dbg("Filtered out by platform filter\n");
        return true;
    }

    return false;
}

/**
 * @brief 核心中断处理：读取控制器送来的字节并投递给上层 serio
 *
 * @details 本驱动最重要的入口。进入后立即持有 i8042_lock（关中断保存标志）并读状态：
 *          1) 若 OBF 未置位，说明没有数据（多为误触发的共享中断），释放锁、当 irq 非零
 *             时调试打印，令 ret 为 0 后跳到 out 返回"未处理"；
 *          2) 否则读走数据字节，随后据是否处于主动多路复用（i8042_mux_present 且状态带
 *             AUXDATA）分两条路径确定端口号与标志：
 *             - mux 路径：若带 MUXERR，规范上数据寄存器只会是 0xfd/0xfe/0xff，但现实
 *               中部分控制器会返回 0xfc（端口无连接）甚至保留上一次数据。这里对 0xfc/
 *               0xfd/0xfe 一律当作超时（置 SERIO_TIMEOUT、数据归 0xfe），0xff 当奇偶错
 *               （置 SERIO_PARITY、数据归 0xfe）；其余值若距上次发送不足 HZ/10（用
 *               静态 last_transmit/last_str 判定）则复用上次 str 继续处理，否则 fall
 *               through 也按超时上报。端口号取 I8042_MUX_PORT_NO 加状态高两位；
 *             - 传统路径：由 PARITY 位与非 i8042_notimeout 时的 TIMEOUT 位合成 dfl，
 *               端口号依 AUXDATA 位在 AUX 口与 KBD 口间取。
 *          3) 由端口号定位 i8042_port 并读其 serio（exists 为真才有效），调用
 *             i8042_filter 决定是否丢弃；随后释放 i8042_lock，再在端口存在且未被过滤时
 *             调用 serio_interrupt 把 data 与 dfl 上报。
 *
 * @param[in] irq     触发的中断号；被直接以 0 调用时仅用于调试打印与误触发判定
 * @param[in] dev_id  注册时传入的设备指针，本函数未使用
 * @return IRQ_RETVAL(ret)：读到并处理了数据返回 IRQ_HANDLED，无数据的误触发返回
 *         IRQ_NONE（ret 为 0）
 *
 * @note 本函数除作为真实中断线程外，还被 i8042_port_close 与 i8042_controller_resume
 *       以 irq 传 0、dev_id 传 NULL 的方式直接调用来主动排空滞留数据，此时它并非运行在
 *       中断上下文；mux 路径的 last_transmit/last_str 是函数内静态变量、被 AUX 与 KBD
 *       两条 IRQ 共享，理论上存在串扰窗口。属代码现状，本批仅登记不改。
 */
static irqreturn_t i8042_interrupt(int irq, void *dev_id)
{
    struct i8042_port *port;
    struct serio      *serio;
    uint64_t           flags;
    unsigned char      str, data;
    uint32_t           dfl;
    uint32_t           port_no;
    bool               filtered;
    int                ret = 1;

    spin_lock_irq_save(&i8042_lock, flags);

    str = i8042_read_status();

    if (unlikely(~str & I8042_STR_OBF)) {
        spin_unlock_irq_restore(&i8042_lock, flags);

        if (irq) {
            dbg("Interrupt %d, without any data\n", irq);
        }

        ret = 0;
        goto out;
    }

    data = i8042_read_data();

    if (i8042_mux_present && (str & I8042_STR_AUXDATA)) {
        static uint64_t      last_transmit;
        static unsigned char last_str;

        dfl = 0;

        if (str & I8042_STR_MUXERR) {
            dbg("MUX error, status is %02x, data is %02x\n", str, data);
            /*
             * When MUXERR condition is signalled the data register can only contain
             * 0xfd, 0xfe or 0xff if implementation follows the spec. Unfortunately
             * it is not always the case. Some KBCs also report 0xfc when there is
             * nothing connected to the port while others sometimes get confused which
             * port the data came from and signal error leaving the data intact. They
             * _do not_ revert to legacy mode (actually I've never seen KBC reverting
             * to legacy mode yet, when we see one we'll add proper handling).
             * Anyway, we process 0xfc, 0xfd, 0xfe and 0xff as timeouts, and for the
             * rest assume that the data came from the same serio last byte
             * was transmitted (if transmission happened not too long ago).
             */

            switch (data) {
                default:
                    if (time_before(jiffies, last_transmit + HZ / 10)) {
                        str = last_str;
                        break;
                    }

                /* fall through - report timeout */
                case 0xfc:
                case 0xfd:
                case 0xfe:
                    dfl  = SERIO_TIMEOUT;
                    data = 0xfe;
                    break;

                case 0xff:
                    dfl  = SERIO_PARITY;
                    data = 0xfe;
                    break;
            }
        }

        port_no       = I8042_MUX_PORT_NO + ((str >> 6) & 3);
        last_str      = str;
        last_transmit = jiffies;
    } else {

        dfl     = ((str & I8042_STR_PARITY) ? SERIO_PARITY : 0) | ((str & I8042_STR_TIMEOUT && !i8042_notimeout) ? SERIO_TIMEOUT : 0);

        port_no = (str & I8042_STR_AUXDATA) ? I8042_AUX_PORT_NO : I8042_KBD_PORT_NO;
    }

    port  = &i8042_ports[port_no];
    serio = port->exists ? port->serio : NULL;

    dbg("%02x <- i8042 (interrupt, %d, %d%s%s)\n", data, port_no, irq, dfl & SERIO_PARITY ? ", bad parity" : "",
        dfl & SERIO_TIMEOUT ? ", timeout" : "");

    filtered = i8042_filter(data, str, serio);

    spin_unlock_irq_restore(&i8042_lock, flags);

    if (likely(port->exists && !filtered)) {
        serio_interrupt(serio, data, dfl);
    }

out:
    return IRQ_RETVAL(ret);
}

/**
 * @brief 在芯片上启用键盘端口及其中断
 *
 * @details 修改影子控制寄存器 i8042_ctr：清除 KBDDIS（启用键盘口）、置起 KBDINT（启用
 *          键盘中断），再通过 i8042_command 以 CTL_WCTR 写回。写回失败则回滚两比特
 *          （重新置 KBDDIS、清 KBDINT）、pr_err 报错并返回 -EIO。
 *
 * @return 0 表示启用成功；-EIO 表示写 CTR 命令失败
 */
static int i8042_enable_kbd_port(void)
{
    i8042_ctr &= ~I8042_CTR_KBDDIS;
    i8042_ctr |= I8042_CTR_KBDINT;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        i8042_ctr &= ~I8042_CTR_KBDINT;
        i8042_ctr |= I8042_CTR_KBDDIS;
        pr_err("Failed to enable KBD port\n");
        return -EIO;
    }

    return 0;
}

/**
 * @brief 在芯片上启用辅助（鼠标）端口及其中断
 *
 * @details 修改影子控制寄存器 i8042_ctr：清除 AUXDIS（启用辅助口）、置起 AUXINT
 *          （启用辅助中断），再通过 i8042_command 以 CTL_WCTR 写回。写回失败则回滚
 *          两比特并 pr_err 报错返回 -EIO。
 *
 * @return 0 表示启用成功；-EIO 表示写 CTR 命令失败
 */
static int i8042_enable_aux_port(void)
{
    i8042_ctr &= ~I8042_CTR_AUXDIS;
    i8042_ctr |= I8042_CTR_AUXINT;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        i8042_ctr &= ~I8042_CTR_AUXINT;
        i8042_ctr |= I8042_CTR_AUXDIS;
        pr_err("Failed to enable AUX port\n");
        return -EIO;
    }

    return 0;
}

/**
 * @brief 切换到主动多路复用模式后逐个启用 4 个独立 AUX 子口
 *
 * @details 对每个 mux 子口先发 I8042_CMD_MUX_PFX 加子口号以选中该口，失败则 pr_err
 *          跳过；再发 I8042_CMD_AUX_ENABLE 启用被选中的子口，失败则 pr_err 报错。全部
 *          子口处理完后，最后调用 i8042_enable_aux_port 启用总 AUX 口并返回其结果。
 *
 * @return i8042_enable_aux_port 的返回值：0 表示总 AUX 口启用成功，-EIO 表示失败
 */
static int i8042_enable_mux_ports(void)
{
    unsigned char param;
    int           i;

    for (i = 0; i < I8042_NUM_MUX_PORTS; i++) {
        if (i8042_command(&param, I8042_CMD_MUX_PFX + i)) {
            pr_err("Failed to set port %d in MUX\n", i);
            continue;
        }

        if (i8042_command(&param, I8042_CMD_AUX_ENABLE)) {
            pr_err("Failed to enable port %d\n", i);
        }
    }

    return i8042_enable_aux_port();
}

/**
 * @brief 探测控制器是否带主动多路复用器，并把芯片切到复用或传统模式
 *
 * @details 先 i8042_flush 清掉队列残留，再用三次内部 AUX 自环命令（发字节应从鼠标口
 *          原样回读）完成模式判定与切换：
 *          1) 发 0xf0 并要求回读等于 0xf0，确认自环通路可用；
 *          2) 发 multiplex 为真时的 0x56、为假时的 0xf6，要求回读一致，触发模式切换；
 *          3) 发 multiplex 为真时的 0xa4、为假时的 0xa5，此时要求回读不等于发送值，
 *             回读的字节即复用器版本号；若等于则失败返回 -1。
 *          此外对回读恰为 0xac 的情形返回 -1：这是 USB 传统仿真造成的 v10.12 假 MUX
 *          误报，需排除。成功后把版本号经 mux_version 输出（该指针可为 NULL）。
 *
 * @param[in]  multiplex   true 请求切入主动多路复用模式，false 请求切回传统模式
 * @param[out] mux_version 若提供，则写入探测到的复用器版本字节；可为 NULL
 * @return 0 表示模式设置成功；-1 表示控制器非复用/自环不符/命中 0xac 假 MUX/切换失败
 */
static int i8042_set_mux_mode(bool multiplex, unsigned char *mux_version)
{

    unsigned char param, val;
    /*
     * Get rid of bytes in the queue.
     */

    i8042_flush();

    /*
     * Internal loopback test - send three bytes, they should come back from the
     * mouse interface, the last should be version.
     */

    param = val = 0xf0;

    if (i8042_command(&param, I8042_CMD_AUX_LOOP) || param != val) {
        return -1;
    }

    param = val = multiplex ? 0x56 : 0xf6;

    if (i8042_command(&param, I8042_CMD_AUX_LOOP) || param != val) {
        return -1;
    }

    param = val = multiplex ? 0xa4 : 0xa5;

    if (i8042_command(&param, I8042_CMD_AUX_LOOP) || param == val) {
        return -1;
    }

    /*
     * Workaround for interference with USB Legacy emulation
     * that causes a v10.12 MUX to be found.
     */
    if (param == 0xac) {
        return -1;
    }

    if (mux_version) {
        *mux_version = param;
    }

    return 0;
}

/**
 * @brief 检查控制器是否支持 PS/2 主动多路复用规范并置位复用标志
 *
 * @details 调用 i8042_set_mux_mode 请求切入复用模式，失败即返回 -1；成功则 pr_info
 *          报告版本后，通过把 AUXDIS 置位、AUXINT 清除并写回 CTR 来一并禁用所有 mux
 *          子口（写回失败 pr_err 返回 -EIO），最后把全局 i8042_mux_present 置 true。
 *          仅在初始化期（__init）执行。
 *
 * @return 0 表示检测到主动复用控制器并已置标志；-1 表示不支持复用模式；
 *         -EIO 表示禁用 AUX 口写 CTR 失败
 */
static int __init i8042_check_mux(void)
{
    unsigned char mux_version;

    if (i8042_set_mux_mode(true, &mux_version)) {
        return -1;
    }

    pr_info("Detected active multiplexing controller, rev %d.%d\n", (mux_version >> 4) & 0xf, mux_version & 0xf);

    /*
     * Disable all muxed ports by disabling AUX.
     */
    i8042_ctr |= I8042_CTR_AUXDIS;
    i8042_ctr &= ~I8042_CTR_AUXINT;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_err("Failed to disable AUX port, can't use MUX\n");
        return -EIO;
    }

    i8042_mux_present = true;

    return 0;
}

/*
 * The following is used to test AUX IRQ delivery.
 */
static struct completion i8042_aux_irq_delivered __initdata;
static bool i8042_irq_being_tested               __initdata;

/**
 * @brief 探测期专用中断处理：验证 AUX 中断是否真的可达
 *
 * @details 仅在初始化期（__init）注册，用于 i8042_check_aux 的 AUX 中断投递测试。持有
 *          i8042_lock（关中断保存标志）读状态，若 OBF 置位则读走数据；当处于测试中
 *          （i8042_irq_being_tested）且回读字节恰为 0xa5、并带 AUXDATA（确认来自辅助口）
 *          时，complete(&i8042_aux_irq_delivered) 唤醒等待方，并把 ret 记为 1。
 *
 * @param[in] irq    中断号，本函数体未使用
 * @param[in] dev_id 注册时传入的设备指针，本函数未使用
 * @return IRQ_RETVAL(ret)：读到并检查了数据返回 IRQ_HANDLED，否则返回 IRQ_NONE
 */
static irqreturn_t __init i8042_aux_test_irq(int irq, void *dev_id)
{
    uint64_t      flags;
    unsigned char str, data;
    int           ret = 0;

    spin_lock_irq_save(&i8042_lock, flags);
    str = i8042_read_status();

    if (str & I8042_STR_OBF) {
        data = i8042_read_data();
        dbg("%02x <- i8042 (aux_test_irq, %s)\n", data, str & I8042_STR_AUXDATA ? "aux" : "kbd");

        if (i8042_irq_being_tested && data == 0xa5 && (str & I8042_STR_AUXDATA)) {
            complete(&i8042_aux_irq_delivered);
        }

        ret = 1;
    }

    spin_unlock_irq_restore(&i8042_lock, flags);

    return IRQ_RETVAL(ret);
}

/**
 * @brief 经命令启用或停用 AUX 端口，并通过回读 CTR 校验结果
 *
 * @details 下发 I8042_CMD_AUX_ENABLE（on 为真）或 I8042_CMD_AUX_DISABLE（为假）；失败
 *          立即返回 -1。之后最多 100 次、每次 udelay(50) 后用 CTL_RCTR 回读 CTR（读失败
 *          返回 -1），一旦 AUXDIS 位的状态与期望一致（on 时 AUXDIS 应清、off 时应置）即
 *          返回 0。这段等待是因为部分芯片需要时间才更新 AUXDIS 位。仅在初始化期执行。
 *
 * @param[in] on true 表示启用 AUX 口，false 表示停用 AUX 口
 * @return 0 表示端口状态已如预期；-1 表示命令失败、回读 CTR 失败或 100 次轮询内未生效
 */
static int __init i8042_toggle_aux(bool on)
{
    unsigned char param;
    int           i;

    if (i8042_command(&param, on ? I8042_CMD_AUX_ENABLE : I8042_CMD_AUX_DISABLE)) {
        return -1;
    }

    /* some chips need some time to set the I8042_CTR_AUXDIS bit */
    for (i = 0; i < 100; i++) {
        udelay(50);

        if (i8042_command(&param, I8042_CMD_CTL_RCTR)) {
            return -1;
        }

        if ((!(param & I8042_CTR_AUXDIS)) == on) {
            return 0;
        }
    }

    return -1;
}

/**
 * @brief 以尽可能多的偏执手段判定 AUX（鼠标）接口是否存在
 *
 * @details 仅在初始化期执行，逐层测试：
 *          1) i8042_flush 清队列；发内部 AUX 自环命令回读 0x5a，过滤掉 AT 型控制器；
 *             若自环失败或回读不符，再做外联测试 AUX_TEST（0x00 与 0xfa 视为无错、
 *             0xff 视为通用错、其余视为错误直接返回 -1）；自环"命令成功但数据不符"
 *             时把 aux_loop_broken 置真；
 *          2) i8042_toggle_aux 先关后开 AUX 口以过滤处于 AT 模式的 PS/2 控制器，关失败
 *             仅 pr_warn 继续，开失败则返回 -1；
 *          3) 若 noloop、i8042_bypass_aux_irq_test 或 aux_loop_broken 任一成立，则无法用
 *             LOOP 命令测中断，直接假定端口可用（retval=0）跳到收尾；否则注册临时
 *             aux_test_irq、启用 AUX 口，在持 i8042_lock 下用 __i8042_command 发一条屏蔽
 *             了同步读回位（AUX_LOOP 与 0xf0ff，即只写参数不阻塞取响应）的自环，让字节
 *             改由中断回送，再用 wait_for_completion_timeout 等待 250ms：超时未达则
 *             i8042_flush 排空并把 retval 记 -1；
 *          4) 收尾统一以写 CTR 关闭 AUX 口与其中断（失败置 retval=-1），若注册过临时
 *             中断则 free_irq。
 *
 * @return 0 表示判定 AUX 口存在；-1 表示不存在或某一步失败
 *
 * @note 本文件上方把 i8042_bypass_aux_irq_test 硬编码为 TRUE，并附 FIXME 说明
 *       "无法执行 i8042_check_aux 的中断自检，故绕过它"；因此在当前配置下第 3 步的
 *       AUX 中断投递验证永远不会真正运行，端口可用性只是被假定成立。属代码现状，本批
 *       仅登记不改。
 */
static int __init i8042_check_aux(void)
{
    int           retval          = -1;
    bool          irq_registered  = false;
    bool          aux_loop_broken = false;
    uint64_t      flags;
    unsigned char param;

    /*
     * Get rid of bytes in the queue.
     */

    i8042_flush();

    /*
     * Internal loopback test - filters out AT-type i8042's. Unfortunately
     * SiS screwed up and their 5597 doesn't support the LOOP command even
     * though it has an AUX port.
     */

    param  = 0x5a;
    retval = i8042_command(&param, I8042_CMD_AUX_LOOP);

    if (retval || param != 0x5a) {

        /*
         * External connection test - filters out AT-soldered PS/2 i8042's
         * 0x00 - no error, 0x01-0x03 - clock/data stuck, 0xff - general error
         * 0xfa - no error on some notebooks which ignore the spec
         * Because it's common for chipsets to return error on perfectly functioning
         * AUX ports, we test for this only when the LOOP command failed.
         */

        if (i8042_command(&param, I8042_CMD_AUX_TEST) || (param && param != 0xfa && param != 0xff)) {
            return -1;
        }

        /*
         * If AUX_LOOP completed without error but returned unexpected data
         * mark it as broken
         */
        if (!retval) {
            aux_loop_broken = true;
        }
    }

    /*
     * Bit assignment test - filters out PS/2 i8042's in AT mode
     */

    if (i8042_toggle_aux(false)) {
        pr_warn("Failed to disable AUX port, but continuing anyway... Is this a SiS?\n");
        pr_warn("If AUX port is really absent please use the 'i8042.noaux' option\n");
    }

    if (i8042_toggle_aux(true)) {
        return -1;
    }

    /*
     * Test AUX IRQ delivery to make sure BIOS did not grab the IRQ and
     * used it for a PCI card or somethig else.
     */

    if (i8042_noloop || i8042_bypass_aux_irq_test || aux_loop_broken) {
        /*
         * Without LOOP command we can't test AUX IRQ delivery. Assume the port
         * is working and hope we are right.
         */
        retval = 0;
        goto out;
    }

    if (request_irq(I8042_AUX_IRQ, i8042_aux_test_irq, IRQF_SHARED, "i8042", i8042_platform_device)) {
        goto out;
    }

    irq_registered = true;

    if (i8042_enable_aux_port()) {
        goto out;
    }

    spin_lock_irq_save(&i8042_lock, flags);

    init_completion(&i8042_aux_irq_delivered);
    i8042_irq_being_tested = true;

    param                  = 0xa5;
    retval                 = __i8042_command(&param, I8042_CMD_AUX_LOOP & 0xf0ff);

    spin_unlock_irq_restore(&i8042_lock, flags);

    if (retval) {
        goto out;
    }

    if (wait_for_completion_timeout(&i8042_aux_irq_delivered, msecs_to_jiffies(250)) == 0) {
        /*
         * AUX IRQ was never delivered so we need to flush the controller to
         * get rid of the byte we put there; otherwise keyboard may not work.
         */
        dbg("     -- i8042 (aux irq test timeout)\n");
        i8042_flush();
        retval = -1;
    }

out:

    /*
     * Disable the interface.
     */

    i8042_ctr |= I8042_CTR_AUXDIS;
    i8042_ctr &= ~I8042_CTR_AUXINT;

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        retval = -1;
    }

    if (irq_registered) {
        free_irq(I8042_AUX_IRQ, i8042_platform_device);
    }

    return retval;
}

/**
 * @brief 确认控制器存在：通过排空缓冲区判断有无卡死的滞留数据
 *
 * @details 调用 i8042_flush 排空输出缓冲；若一次就取满了 I8042_BUFFER_SIZE 个字节，
 *          说明缓冲区被无控制器/异常状态填满，pr_err 报告未发现控制器并返回 -ENODEV，
 *          否则视为存在返回 0。
 *
 * @return 0 表示控制器存在；-ENODEV 表示 flush 取满缓冲、判定无控制器
 */
static int i8042_controller_check(void)
{
    if (i8042_flush() == I8042_BUFFER_SIZE) {
        pr_err("No controller found\n");
        return -ENODEV;
    }

    return 0;
}

/**
 * @brief 触发控制器上电自检命令并核对返回码
 *
 * @details 反复下发 I8042_CMD_CTL_TEST（自环由命令寄存器完成，回读 1 个响应字节）。
 *          命令本身超时则 pr_err 返回 -ENODEV；回读恰为 I8042_RET_CTL_TEST（0x55）即自检
 *          通过返回 0；否则 dbg 报告不符、msleep(50) 后重试。循环条件为 i++ < 5，故含
 *          首次在内共尝试约 6 次。放弃后行为依体系结构分叉：CONFIG_X86 下 pr_info 提示
 *          仍继续并返回 0（寄望键盘口依旧可用，对上网本尤为重要）；其余架构 pr_err 并
 *          返回 -EIO。
 *
 * @return 0 表示自检通过（或 x86 下放弃后视为可继续）；-ENODEV 表示命令超时；
 *         -EIO 表示非 x86 下多次自检仍失败
 */
static int i8042_controller_selftest(void)
{
    unsigned char param;
    int           i = 0;

    /*
     * We try this 5 times; on some really fragile systems this does not
     * take the first time...
     */
    do {

        if (i8042_command(&param, I8042_CMD_CTL_TEST)) {
            pr_err("i8042 controller selftest timeout\n");
            return -ENODEV;
        }

        if (param == I8042_RET_CTL_TEST) {
            return 0;
        }

        dbg("i8042 controller selftest: %#x != %#x\n", param, I8042_RET_CTL_TEST);
        msleep(50);
    } while (i++ < 5);

#ifdef CONFIG_X86
    /*
     * On x86, we don't fail entire i8042 initialization if controller
     * reset fails in hopes that keyboard port will still be functional
     * and user will still get a working keyboard. This is especially
     * important on netbooks. On other arches we trust hardware more.
     */
    pr_info("giving up on controller selftest, continuing anyway...\n");
    return 0;
#else
    pr_err("i8042 controller selftest failed\n");
    return -EIO;
#endif
}

/**
 * @brief 初始化控制器：读取稳定 CTR、处理键盘锁并按需切非翻译模式后写回
 *
 * @details 先用 CTL_RCTR 连续读控制寄存器，直到相邻两次读数一致（最多 10 次，超限或
 *          读失败返回 -EIO），把该值同时存入 i8042_initial_ctr（供卸载/重启还原）与
 *          i8042_ctr。随后在 i8042_ctr 中关闭键盘接口与其中断；在持 i8042_lock（关中断
 *          保存标志）下检查状态键锁位：若键盘被锁且开了 unlock 则置 IGNKEYLOCK 忽略，
 *          否则 pr_warn 提示。若 BIOS 已把芯片设为非翻译模式则顺势置 i8042_direct；当
 *          direct 为真时清除 XLATE 位（把键盘口降级为普通串口号）。最后写回 CTR（失败
 *          -EIO）并 i8042_flush 清掉禁用键盘口期间积累的字节。
 *
 * @return 0 表示初始化成功；-EIO 表示读不到稳定 CTR、读或写 CTR 命令失败
 *
 * @note 函数中"若 BIOS 设为非翻译则置 i8042_direct"这一步会在后续 direct 判定里反过来
 *       清除 XLATE，等于把 BIOS 的非翻译配置沿用并强化；原注释保留了对 notebook BIOS
 *       可能被非翻译模式弄乱的告诫。属代码现状，本批仅登记不改。
 */
static int i8042_controller_init(void)
{
    uint64_t      flags;
    int           n = 0;
    unsigned char ctr[2];

    /*
     * Save the CTR for restore on unload / reboot.
     */

    do {
        if (n >= 10) {
            pr_err("Unable to get stable CTR read\n");
            return -EIO;
        }

        if (n != 0) {
            udelay(50);
        }

        if (i8042_command(&ctr[n++ % 2], I8042_CMD_CTL_RCTR)) {
            pr_err("Can't read CTR while initializing i8042\n");
            return -EIO;
        }

    } while (n < 2 || ctr[0] != ctr[1]);

    i8042_initial_ctr = i8042_ctr = ctr[0];

    /*
     * Disable the keyboard interface and interrupt.
     */

    i8042_ctr |= I8042_CTR_KBDDIS;
    i8042_ctr &= ~I8042_CTR_KBDINT;

    /*
     * Handle keylock.
     */

    spin_lock_irq_save(&i8042_lock, flags);

    if (~i8042_read_status() & I8042_STR_KEYLOCK) {
        if (i8042_unlock) {
            i8042_ctr |= I8042_CTR_IGNKEYLOCK;
        } else {
            pr_warn("Warning: Keylock active\n");
        }
    }

    spin_unlock_irq_restore(&i8042_lock, flags);

    /*
     * If the chip is configured into nontranslated mode by the BIOS, don't
     * bother enabling translating and be happy.
     */

    if (~i8042_ctr & I8042_CTR_XLATE) {
        i8042_direct = true;
    }

    /*
     * Set nontranslated mode for the kbd interface if requested by an option.
     * After this the kbd interface becomes a simple serial in/out, like the aux
     * interface is. We don't do this by default, since it can confuse notebook
     * BIOSes.
     */

    if (i8042_direct) {
        i8042_ctr &= ~I8042_CTR_XLATE;
    }

    /*
     * Write CTR back.
     */

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_err("Can't write CTR while initializing i8042\n");
        return -EIO;
    }

    /*
     * Flush whatever accumulated while we were disabling keyboard port.
     */

    i8042_flush();

    return 0;
}

/**
 * @brief 复位控制器：关闭两端接口、必要时切回传统模式并还原 BIOS 初始 CTR
 *
 * @details 先 i8042_flush 清缓冲；把 KBD 与 AUX 的接口禁用位都置起、中断位都清除并写回
 *          CTR（失败 pr_warn），以免两端在复位过程中干扰；若检测到复用控制器则调用
 *          i8042_set_mux_mode(false, NULL) 关掉复用模式；当 i8042_reset 或 force_reset 为
 *          真时执行一次 i8042_controller_selftest；最后把 BIOS 起初保存的 i8042_initial_ctr
 *          写回控制寄存器（失败 pr_warn），把控制器恢复到开机状态。
 *
 * @param[in] force_reset 即使未开启 i8042_reset 参数也强制执行自检复位（挂起恢复用）
 */
static void i8042_controller_reset(bool force_reset)
{
    i8042_flush();

    /*
     * Disable both KBD and AUX interfaces so they don't get in the way
     */

    i8042_ctr |= I8042_CTR_KBDDIS | I8042_CTR_AUXDIS;
    i8042_ctr &= ~(I8042_CTR_KBDINT | I8042_CTR_AUXINT);

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_warn("Can't write CTR while resetting\n");
    }

    /*
     * Disable MUX mode if present.
     */

    if (i8042_mux_present) {
        i8042_set_mux_mode(false, NULL);
    }

    /*
     * Reset the controller if requested.
     */

    if (i8042_reset || force_reset) {
        i8042_controller_selftest();
    }

    /*
     * Restore the original control register setting.
     */

    if (i8042_command(&i8042_initial_ctr, I8042_CMD_CTL_WCTR)) {
        pr_warn("Can't restore CTR\n");
    }
}

/*
 * i8042_panic_blink() will turn the keyboard LEDs on or off and is called
 * when kernel panics. Flashing LEDs is useful for users running X who may
 * not see the console and will help distingushing panics from "real"
 * lockups.
 *
 * Note that DELAY has a limit of 10ms so we will not get stuck here
 * waiting for KBC to free up even if KBD interrupt is off
 */

#define DELAY                                                                                                                                        \
    do {                                                                                                                                             \
        mdelay(1);                                                                                                                                   \
        if (++delay > 10)                                                                                                                            \
            return delay;                                                                                                                            \
    } while (0)

/**
 * @brief 内核 panic 时点亮或熄灭键盘 LED，由 panic_blink 钩子反复调用形成闪烁
 *
 * @details 供全局 panic_blink 函数指针使用：state 非零时把 LED 掩码取 0x01|0x04（点亮
 *          两枚灯），否则取 0（全灭）。流程为：等待输入缓冲区腾空后写 0xed（设置 LED
 *          命令），置 i8042_suppress_kbd_ack 为 2 以吞掉随后键盘回的两条多余应答，再等
 *          IBF 清后写出具体的 led 掩码值。其中反复使用的 DELAY 宏每次 mdelay(1) 并递增
 *          delay，一旦 delay 超过 10 就直接返回——因此即使键盘中断已关、控制器迟迟不
 *          就绪，本函数最长也只停留约 10ms，不会把 panic 路径卡死。
 *
 * @param[in] state 非零表示点亮 LED，零表示熄灭 LED
 * @return 累计的 delay 计数（每次 DELAY 递增，超过 10 提前返回）；正常完成时为所用
 *         等待步数
 *
 * @note 本函数运行于 panic 上下文，刻意不获取 i8042_lock 也不走 i8042_command，而是直接
 *       读写端口并靠 DELAY 步数上限兜底，故与正常命令路径的加锁纪律不一致——这是 panic
 *       下的有意取舍。属代码现状，本批仅登记不改。
 */
static long i8042_panic_blink(int state)
{
    long delay = 0;
    char led;

    led = (state) ? 0x01 | 0x04 : 0;

    while (i8042_read_status() & I8042_STR_IBF) {
        DELAY;
    }

    dbg("%02x -> i8042 (panic blink)\n", 0xed);
    i8042_suppress_kbd_ack = 2;
    i8042_write_data(0xed); /* set leds */
    DELAY;

    while (i8042_read_status() & I8042_STR_IBF) {
        DELAY;
    }

    DELAY;
    dbg("%02x -> i8042 (panic blink)\n", led);
    i8042_write_data(led);
    DELAY;
    return delay;
}

#undef DELAY

#ifdef CONFIG_X86
/**
 * @brief 启用 DriteK 键盘扩展功能（仅 x86 下编译）
 *
 * @details 通过 i8042_command 下发厂商扩展命令 0x1059（带一个参数字节 0x90）以开启
 *          DriteK 芯片的键盘扩展；命令失败则 pr_warn 报告错误码。仅在配置了 CONFIG_X86
 *          时参与编译。
 */
static void i8042_dritek_enable(void)
{
    unsigned char param = 0x90;
    int           error;

    error = i8042_command(&param, 0x1059);

    if (error) {
        pr_warn("Failed to enable DRITEK extension: %d\n", error);
    }
}
#endif

#ifdef CONFIG_PM

/**
 * @brief 恢复控制器到挂起前的工作状态（CONFIG_PM 下，供 resume/restore 使用）
 *
 * @details 依次：i8042_controller_check 确认控制器仍在（失败即返回）；若开启 i8042_reset
 *          或 force_reset 则做一次自检（失败返回）；把 i8042_ctr 复原为 initial_ctr，
 *          direct 为真时清 XLATE，再置 AUXDIS|KBDDIS 并清两中断写回 CTR——若写失败则
 *          msleep(50) 重试，再失败 pr_err 返回 -EIO。x86 下按需启用 DriteK。随后：处于
 *          复用模式则切回复用并启用 mux 口（失败 pr_warn），否则若存在传统 AUX 口则启用
 *          AUX；存在 KBD 口则启用 KBD。最后以 i8042_interrupt(0, NULL) 排空滞留数据。
 *
 * @param[in] force_reset 传 true 表示即便未开 i8042_reset 也强制复位后再拉起（S2R 恢复）
 * @return 0 表示恢复成功；-ENODEV 表示控制器已不在；-EIO 表示自检失败或写 CTR 重试失败
 */
static int i8042_controller_resume(bool force_reset)
{
    int error;

    error = i8042_controller_check();

    if (error) {
        return error;
    }

    if (i8042_reset || force_reset) {
        error = i8042_controller_selftest();

        if (error) {
            return error;
        }
    }

    /*
     * Restore original CTR value and disable all ports
     */

    i8042_ctr = i8042_initial_ctr;

    if (i8042_direct) {
        i8042_ctr &= ~I8042_CTR_XLATE;
    }

    i8042_ctr |= I8042_CTR_AUXDIS | I8042_CTR_KBDDIS;
    i8042_ctr &= ~(I8042_CTR_AUXINT | I8042_CTR_KBDINT);

    if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
        pr_warn("Can't write CTR to resume, retrying...\n");
        msleep(50);

        if (i8042_command(&i8042_ctr, I8042_CMD_CTL_WCTR)) {
            pr_err("CTR write retry failed\n");
            return -EIO;
        }
    }

#ifdef CONFIG_X86

    if (i8042_dritek) {
        i8042_dritek_enable();
    }

#endif

    if (i8042_mux_present) {
        if (i8042_set_mux_mode(true, NULL) || i8042_enable_mux_ports()) {
            pr_warn("failed to resume active multiplexor, mouse won't work\n");
        }
    } else if (i8042_ports[I8042_AUX_PORT_NO].serio) {
        i8042_enable_aux_port();
    }

    if (i8042_ports[I8042_KBD_PORT_NO].serio) {
        i8042_enable_kbd_port();
    }

    i8042_interrupt(0, NULL);

    return 0;
}

/**
 * @brief 系统挂起（suspend）回调：把控制器还原为 BIOS 初始状态以免扰动
 *
 * @details 调用 i8042_controller_reset 并传 force_reset 为真，把两端接口关闭、复用
 *          模式解除并把 CTR 复原，使设备进入可挂起状态。
 *
 * @param[in] dev 平台设备的 PM 结构指针，本函数未使用
 * @return 恒为 0
 */
static int i8042_pm_suspend(struct device *dev)
{
    i8042_controller_reset(true);

    return 0;
}

/**
 * @brief 系统恢复（resume）回调：强制复位并把控制器重新拉起
 *
 * @details 从 S2R（挂起到内存）恢复时始终尝试复位控制器以回到合理状态；S2D（挂起到
 *          磁盘）时预期由 BIOS 代为复位。这里直接返回 i8042_controller_resume(true)。
 *
 * @param[in] dev 平台设备的 PM 结构指针，本函数未使用
 * @return i8042_controller_resume 的结果：0 成功，或 -ENODEV/-EIO 表示失败
 */
static int i8042_pm_resume(struct device *dev)
{
    /*
     * On resume from S2R we always try to reset the controller
     * to bring it in a sane state. (In case of S2D we expect
     * BIOS to reset the controller for us.)
     */
    return i8042_controller_resume(true);
}

/**
 * @brief 休眠恢复（thaw）回调：仅排空控制器滞留数据
 *
 * @details 冻结解除时端口状态并未被重置，这里只是以 i8042_interrupt(0, NULL) 主动取走
 *          期间可能滞留的字节，不重建控制器状态。
 *
 * @param[in] dev 平台设备的 PM 结构指针，本函数未使用
 * @return 恒为 0
 */
static int i8042_pm_thaw(struct device *dev)
{
    i8042_interrupt(0, NULL);

    return 0;
}

/**
 * @brief 关机（poweroff）前回调：非强制地把控制器复位到 BIOS 初始状态
 *
 * @details 调用 i8042_controller_reset 并传 force_reset 为假，仅在用户开启 i8042_reset
 *          参数时才执行自检复位，其余还原动作照常进行。
 *
 * @param[in] dev 平台设备的 PM 结构指针，本函数未使用
 * @return 恒为 0
 */
static int i8042_pm_reset(struct device *dev)
{
    i8042_controller_reset(false);

    return 0;
}

/**
 * @brief 电源状态还原（restore）回调：非强制地把控制器重新拉起
 *
 * @details 与 i8042_pm_resume 对应，但用于 poweroff 后的还原路径，传 force_reset 为假，
 *          即只在开启 i8042_reset 时才额外自检。返回 i8042_controller_resume(false)。
 *
 * @param[in] dev 平台设备的 PM 结构指针，本函数未使用
 * @return i8042_controller_resume 的结果：0 成功，或 -ENODEV/-EIO 表示失败
 */
static int i8042_pm_restore(struct device *dev)
{
    return i8042_controller_resume(false);
}

static const struct dev_pm_ops i8042_pm_ops = {
    .suspend  = i8042_pm_suspend,
    .resume   = i8042_pm_resume,
    .thaw     = i8042_pm_thaw,
    .poweroff = i8042_pm_reset,
    .restore  = i8042_pm_restore,
};

#endif /* CONFIG_PM */

#if 0
/**
 * @brief 系统关机时把 8042 还原为原始模式，以免令 BIOS 困惑
 *
 * @details 调用 i8042_controller_reset(false) 关闭两端接口并复原 BIOS 初始 CTR。
 *
 * @param[in] dev 平台设备指针，本函数未使用
 *
 * @note 整个函数被一个零恒假预处理分支屏蔽，当前不参与编译，故关机回调实际未接入。
 *       属代码现状，本批仅登记不改。
 */

static void i8042_shutdown(struct platform_device *dev)
{
    i8042_controller_reset(false);
}
#endif

/**
 * @brief 分配并填充键盘 serio 端口结构，登记到端口表
 *
 * @details kzalloc 一个 serio，失败返回 -ENOMEM。按 direct 决定 id.type（非翻译为
 *          SERIO_8042，否则 SERIO_8042_XL），依 dumbkbd 决定是否提供 write 回调；填入
 *          start/stop/close、port_data（指向 KBD 口表项）、名称与物理描述串，并把
 *          port->serio 指向新对象、port->irq 设为键盘中断号。仅在初始化期执行。
 *
 * @return 0 表示创建成功；-ENOMEM 表示内存分配失败
 *
 * @note 原应设置的 serio 父设备指针被 FIXME 注释掉，未与平台设备建立父子关系，导致
 *       设备模型缺少层级信息。属代码现状，本批仅登记不改。
 */
static int __init i8042_create_kbd_port(void)
{
    struct serio      *serio;
    struct i8042_port *port = &i8042_ports[I8042_KBD_PORT_NO];

    serio                   = kzalloc(sizeof(struct serio), GFP_KERNEL);

    if (!serio) {
        return -ENOMEM;
    }

    serio->id.type   = i8042_direct ? SERIO_8042 : SERIO_8042_XL;
    serio->write     = i8042_dumbkbd ? NULL : i8042_kbd_write;
    serio->start     = i8042_start;
    serio->stop      = i8042_stop;
    serio->close     = i8042_port_close;
    serio->port_data = port;
    /* FIXME: serio->dev.parent = &i8042_platform_device->dev; */
    strlcpy(serio->name, "i8042 KBD port", sizeof(serio->name));
    strlcpy(serio->phys, I8042_KBD_PHYS_DESC, sizeof(serio->phys));

    port->serio = serio;
    port->irq   = I8042_KBD_IRQ;

    return 0;
}

/**
 * @brief 分配并填充一个辅助（AUX/复用子）serio 端口结构
 *
 * @details kzalloc 一个 serio，失败返回 -ENOMEM。端口号由 idx 决定：idx 为负取传统单
 *          AUX 口表项，非负则为复用子口号（I8042_MUX_PORT_NO 加 idx）。id.type 恒为
 *          SERIO_8042、write 用 i8042_aux_write，并填 start/stop、port_data。idx 为负时
 *          设名称为传统 AUX、物理描述用 AUX 串、并挂 close 回调；否则名称带子口编号、
 *          物理描述套用 mux 模板、不设 close。最后写入 port->serio、port->mux（即 idx）、
 *          port->irq（辅助中断号）。仅在初始化期执行。
 *
 * @param[in] idx 子口索引：负值表示传统 AUX 口，非负表示主动复用模式下的第 idx 个 mux 口
 * @return 0 表示创建成功；-ENOMEM 表示内存分配失败
 *
 * @note 与键盘口创建一样，serio 父设备指针被 FIXME 注释掉而未设置。属代码现状，本批
 *       仅登记不改。
 */
static int __init i8042_create_aux_port(int idx)
{
    struct serio      *serio;
    int                port_no = idx < 0 ? I8042_AUX_PORT_NO : I8042_MUX_PORT_NO + idx;
    struct i8042_port *port    = &i8042_ports[port_no];

    serio                      = kzalloc(sizeof(struct serio), GFP_KERNEL);

    if (!serio) {
        return -ENOMEM;
    }

    serio->id.type   = SERIO_8042;
    serio->write     = i8042_aux_write;
    serio->start     = i8042_start;
    serio->stop      = i8042_stop;
    serio->port_data = port;

    /* FIXME: serio->dev.parent = &i8042_platform_device->dev; */
    if (idx < 0) {
        strlcpy(serio->name, "i8042 AUX port", sizeof(serio->name));
        strlcpy(serio->phys, I8042_AUX_PHYS_DESC, sizeof(serio->phys));
        serio->close = i8042_port_close;
    } else {
        snprintf(serio->name, sizeof(serio->name), "i8042 AUX%d port", idx);
        snprintf(serio->phys, sizeof(serio->phys), I8042_MUX_PHYS_DESC, idx + 1);
    }

    port->serio = serio;
    port->mux   = idx;
    port->irq   = I8042_AUX_IRQ;

    return 0;
}

/**
 * @brief 释放键盘端口占用的 serio 结构并把表项指针清空
 *
 * @details kfree 掉 KBD 表项的 serio 后置 NULL。仅在初始化期的失败回滚路径执行。
 */
static void __init i8042_free_kbd_port(void)
{
    kfree(i8042_ports[I8042_KBD_PORT_NO].serio);
    i8042_ports[I8042_KBD_PORT_NO].serio = NULL;
}

/**
 * @brief 释放全部辅助端口（含传统 AUX 口与各复用子口）的 serio 结构
 *
 * @details 从 AUX 口表项起遍历到端口表末尾，逐个 kfree 其 serio 并置 NULL（kfree 空指针
 *          安全）。仅在初始化期用于失败回滚，避免残留半初始化的辅助口对象。
 */
static void __init i8042_free_aux_ports(void)
{
    int i;

    for (i = I8042_AUX_PORT_NO; i < I8042_NUM_PORTS; i++) {
        kfree(i8042_ports[i].serio);
        i8042_ports[i].serio = NULL;
    }
}

/**
 * @brief 向 serio 子系统注册所有已创建的端口
 *
 * @details 遍历整张端口表，对存在 serio 对象的表项先以 printk 打印其名称、数据/命令端口
 *          地址与中断号，再调用 serio_register_port 正式注册。仅在初始化期由 probe 调用。
 */
static void __init i8042_register_ports(void)
{
    int i;

    for (i = 0; i < I8042_NUM_PORTS; i++) {
        if (i8042_ports[i].serio) {
            printk(
                KERN_INFO "serio: %s at %#lx,%#lx irq %d\n", i8042_ports[i].serio->name, (uint64_t)I8042_DATA_REG, (uint64_t)I8042_COMMAND_REG,
                i8042_ports[i].irq);
            serio_register_port(i8042_ports[i].serio);
        }
    }
}

/**
 * @brief 注销所有已注册的 serio 端口并清空端口表指针
 *
 * @details 遍历端口表，对存在 serio 的表项调用 serio_unregister_port 注销，随后把表项
 *          指针置 NULL。注销会触发 serio 核心的 stop/close 回调（即 i8042_stop 等），
 *          故须在中断仍可用时进行。用于驱动移除路径。
 */
static void i8042_unregister_ports(void)
{
    int i;

    for (i = 0; i < I8042_NUM_PORTS; i++) {
        if (i8042_ports[i].serio) {
            serio_unregister_port(i8042_ports[i].serio);
            i8042_ports[i].serio = NULL;
        }
    }
}

/**
 * @brief 判断给定的 serio 端口是否由本 i8042 控制器持有
 *
 * @details 遍历端口表比对 serio 指针，命中说明该端口属于本驱动（供 libps2 等上层决定
 *          是否需要经 i8042_lock_chip 锁住整颗芯片）。
 *
 * @param[in] port 待判定的 serio 端口指针
 * @return true 表示端口属于本 i8042；false 表示不属于
 */
bool i8042_check_port_owner(const struct serio *port)
{
    int i;

    for (i = 0; i < I8042_NUM_PORTS; i++) {
        if (i8042_ports[i].serio == port) {
            return true;
        }
    }

    return false;
}

EXPORT_SYMBOL(i8042_check_port_owner);

/**
 * @brief 释放本驱动注册的辅助口与键盘口中断
 *
 * @details 依据 i8042_aux_irq_registered 与 i8042_kbd_irq_registered 两个标志分别
 *          free_irq（以平台设备指针作为匹配 id），随后把两个标志一并清零，避免重复释放。
 */
static void i8042_free_irqs(void)
{
    if (i8042_aux_irq_registered) {
        free_irq(I8042_AUX_IRQ, i8042_platform_device);
    }

    if (i8042_kbd_irq_registered) {
        free_irq(I8042_KBD_IRQ, i8042_platform_device);
    }

    i8042_aux_irq_registered = i8042_kbd_irq_registered = false;
}

/**
 * @brief 探测并搭建辅助（鼠标）一侧：判定 AUX 口、决定传统或复用端口、注册中断并启用
 *
 * @details 先 i8042_check_aux 判定 AUX 口存在，否则返回 -ENODEV。若开启 nomux 或
 *          i8042_check_mux 探测复用失败，则创建单个传统 AUX 口并把启用函数设为
 *          i8042_enable_aux_port；否则创建 I8042_NUM_MUX_PORTS 个复用子口、启用函数设为
 *          i8042_enable_mux_ports。随后以 i8042_interrupt 请求共享的辅助口中断。任一步
 *          失败按 err_free_ports / err_free_irq 标签回滚已建的端口或中断。仅在初始化期
 *          执行。
 *
 * @return 0 表示辅助侧搭建成功；-ENODEV 表示无 AUX 口；其他负值为创建端口、请求中断或
 *         启用端口失败的错误码
 */
static int __init i8042_setup_aux(void)
{
    int (*aux_enable)(void);
    int error;
    int i;

    if (i8042_check_aux()) {
        return -ENODEV;
    }

    if (i8042_nomux || i8042_check_mux()) {
        error = i8042_create_aux_port(-1);

        if (error) {
            goto err_free_ports;
        }

        aux_enable = i8042_enable_aux_port;
    } else {
        for (i = 0; i < I8042_NUM_MUX_PORTS; i++) {
            error = i8042_create_aux_port(i);

            if (error) {
                goto err_free_ports;
            }
        }

        aux_enable = i8042_enable_mux_ports;
    }

    error = request_irq(I8042_AUX_IRQ, i8042_interrupt, IRQF_SHARED, "i8042", i8042_platform_device);

    if (error) {
        goto err_free_ports;
    }

    if (aux_enable()) {
        goto err_free_irq;
    }

    i8042_aux_irq_registered = true;
    return 0;

err_free_irq:
    free_irq(I8042_AUX_IRQ, i8042_platform_device);
err_free_ports:
    i8042_free_aux_ports();
    return error;
}

/**
 * @brief 搭建键盘一侧：创建键盘口、注册中断并启用键盘端口
 *
 * @details 先 i8042_create_kbd_port（失败直接返回其错误码），再以 i8042_interrupt 请求
 *          共享的键盘中断（失败走 err_free_port 回收端口），然后 i8042_enable_kbd_port
 *          启用键盘口（失败走 err_free_irq 再 err_free_port 逐级回滚）。全部成功则置
 *          i8042_kbd_irq_registered 为真并返回 0。仅在初始化期执行。
 *
 * @return 0 表示键盘侧搭建成功；其他负值为创建端口、请求中断或启用端口失败的错误码
 */
static int __init i8042_setup_kbd(void)
{
    int error;

    error = i8042_create_kbd_port();

    if (error) {
        return error;
    }

    error = request_irq(I8042_KBD_IRQ, i8042_interrupt, IRQF_SHARED, "i8042", i8042_platform_device);

    if (error) {
        goto err_free_port;
    }

    error = i8042_enable_kbd_port();

    if (error) {
        goto err_free_irq;
    }

    i8042_kbd_irq_registered = true;
    return 0;

err_free_irq:
    free_irq(I8042_KBD_IRQ, i8042_platform_device);
err_free_port:
    i8042_free_kbd_port();
    return error;
}

/**
 * @brief vmm 设备模型探测入口：编排控制器初始化与两端搭建并最终注册端口
 *
 * @details 先把 dev 记入全局 i8042_platform_device（供中断注册与父设备引用）。开启
 *          i8042_reset 时先自检（失败即返回）；再 i8042_controller_init 初始化 CTR（失败
 *          返回）。x86 下按需启用 DriteK。随后在未禁辅助口（noaux 为假）时调用
 *          i8042_setup_aux，其返回 -ENODEV 或 -EBUSY 视为可容忍而不中止；在未禁键盘口
 *          （nokbd 为假）时调用 i8042_setup_kbd（失败即回滚）。两步都通过后
 *          i8042_register_ports 注册所有 serio 端口并返回 0。失败经 out_fail 标签释放
 *          辅助端口（即便键盘失败而辅助已成功也一并回收）、释放中断、复位控制器、清空
 *          平台设备指针后返回错误码。
 *
 * @param[in] dev 匹配到的 vmm 设备指针，保存为全局平台设备
 * @return 0 表示探测成功；其他负值为自检、控制器初始化或某侧端口搭建失败的错误码
 */
static int i8042_driver_probe(vmm_device_t *dev)
{
    int error;

    i8042_platform_device = dev;

    if (i8042_reset) {
        error = i8042_controller_selftest();

        if (error) {
            return error;
        }
    }

    error = i8042_controller_init();

    if (error) {
        return error;
    }

#ifdef CONFIG_X86

    if (i8042_dritek) {
        i8042_dritek_enable();
    }

#endif

    if (!i8042_noaux) {
        error = i8042_setup_aux();

        if (error && error != -ENODEV && error != -EBUSY) {
            goto out_fail;
        }
    }

    if (!i8042_nokbd) {
        error = i8042_setup_kbd();

        if (error) {
            goto out_fail;
        }
    }

    /*
     * Ok, everything is ready, let's register all serio ports
     */
    i8042_register_ports();

    return 0;

out_fail:
    i8042_free_aux_ports(); /* in case KBD failed but AUX not */
    i8042_free_irqs();
    i8042_controller_reset(false);
    i8042_platform_device = NULL;

    return error;
}

/**
 * @brief vmm 设备模型移除入口：注销端口、释放中断并复位控制器
 *
 * @details 依次调用 i8042_unregister_ports（会触发各端口 stop/close）、i8042_free_irqs、
 *          i8042_controller_reset(false) 还原 BIOS 初始 CTR，并清空平台设备指针。
 *
 * @param[in] dev 待移除的 vmm 设备指针，本函数未使用
 * @return 恒为 0
 */
static int i8042_driver_remove(vmm_device_t *dev)
{
    i8042_unregister_ports();
    i8042_free_irqs();
    i8042_controller_reset(false);
    i8042_platform_device = NULL;

    return 0;
}

static struct vmm_device_tree_nodeid def_i8042_devid_table[] = {
    {.compatible = "i8042"},
    {/* end of list */},
};

static vmm_driver_t i8042_driver = {
    .name        = "i8042_driver",
    .match_table = def_i8042_devid_table,
    .probe       = i8042_driver_probe,
    .remove      = i8042_driver_remove,
};

/**
 * @brief 模块初始化入口：平台初始化、控制器确认、登记 panic 灯语并注册驱动
 *
 * @details 先 dbg_init 记录调试时间基准；调用 i8042_platform_init 做平台侧检查（失败
 *          直接返回其错误码）；再 i8042_controller_check 确认控制器存在（失败走
 *          err_platform_exit 调用 i8042_platform_exit 后返回）。通过后把全局 panic_blink
 *          指向 i8042_panic_blink，并以 vmm_device_driver_register_driver 登记 i8042_driver
 *          交由设备模型触发后续 probe。仅在初始化期执行。
 *
 * @return 0 或 vmm_device_driver_register_driver 的结果表示成功；负值为平台初始化、
 *         控制器确认或驱动注册失败的错误码
 */
static int __init i8042_init(void)
{
    int err;

    dbg_init();

    err = i8042_platform_init();

    if (err) {
        return err;
    }

    err = i8042_controller_check();

    if (err) {
        goto err_platform_exit;
    }

    panic_blink = i8042_panic_blink;

    return vmm_device_driver_register_driver(&i8042_driver);

err_platform_exit:
    i8042_platform_exit();
    return err;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit i8042_exit(void)
{
    vmm_device_driver_unregister_driver(&i8042_driver);
    i8042_platform_exit();

    panic_blink = NULL;
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
