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
 * @file serio.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief The Serio abstraction interface
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * include/linux/serio.h
 *
 * Copyright (C) 1999-2002 Vojtech Pavlik
 *
 * The original code is licensed under the GPL.
 */

#ifndef _SERIO_H
#define _SERIO_H

#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/list.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>

/** SERIO module intialization priority */
#define SERIO_IPRIORITY 1

struct serio {
    void *port_data;

    char name[32];
    char phys[32];

    bool manual_bind; /* For xvisor, we ignore this field */

    struct serio_device_id id;

    spinlock_t lock; /* protects critical sections from port's interrupt handler */

    int (*write)(struct serio *, unsigned char);
    int (*open)(struct serio *);
    void (*close)(struct serio *);
    int (*start)(struct serio *);
    void (*stop)(struct serio *);

    struct serio *parent;
    list_head_t   child_node;       /* Entry in parent->children list */
    list_head_t   children;
    uint32_t      depth;            /* level of nesting in serio hierarchy */

    struct serio_driver *drv;       /* accessed from interrupt, must be protected by serio->lock and serio->sem */
    struct mutex         drv_mutex; /* protects serio->drv so attributes can pin driver */

    struct device dev;

    list_head_t node;
};

#define to_serio_port(d) container_of(d, struct serio, dev)

struct serio_driver {
    const char *name; /* Only for xvisor */
    const char *description;

    const struct serio_device_id *id_table;
    bool                          manual_bind; /* For xvisor, we ignore this field */

    void (*write_wakeup)(struct serio *);
    irqreturn_t (*interrupt)(struct serio *, unsigned char, uint32_t);
    int (*connect)(struct serio *, struct serio_driver *drv);
    int (*reconnect)(struct serio *);
    void (*disconnect)(struct serio *);
    void (*cleanup)(struct serio *);

    struct device_driver driver;
};

#define to_serio_driver(d) container_of(d, struct serio_driver, driver)

int         serio_open(struct serio *serio, struct serio_driver *drv);
void        serio_close(struct serio *serio);
void        serio_rescan(struct serio *serio);
void        serio_reconnect(struct serio *serio);
irqreturn_t serio_interrupt(struct serio *serio, unsigned char data, uint32_t flags);

void __serio_register_port(struct serio *serio);

/**
 * @brief 注册一个 serio 端口
 *
 * 直接转发到 `__serio_register_port()`；端口对象须由调用方保证生命周期，
 * 注册成功后由 serio 核心负责其后续注销。
 *
 * @param[in,out] serio 待注册的端口
 */
static inline void serio_register_port(struct serio *serio)
{
    __serio_register_port(serio);
}

void serio_unregister_port(struct serio *serio);
void serio_unregister_child_port(struct serio *serio);

int __serio_register_driver(struct serio_driver *drv);

/**
 * @brief 注册一个 serio 驱动
 *
 * @param[in] drv 待注册的驱动
 * @return 成功返回 0，否则为负错误码
 */
static inline int serio_register_driver(struct serio_driver *drv)
{
    return __serio_register_driver(drv);
}

void serio_unregister_driver(struct serio_driver *drv);

/**
 * @brief 通过端口的写回调发送一个字节
 *
 * @param[in] serio 目标端口
 * @param[in] data  待发送字节
 * @return 写回调的返回值；端口未提供写回调时返回 -1（不是标准负错误码）
 *
 * @note 用 -1 表示"无写回调"，与 `VMM_ERR_*` 体系不一致，调用方需单独识别。属代码现状，本批仅登记不改。
 */
static inline int serio_write(struct serio *serio, unsigned char data)
{
    if (serio->write) {
        return serio->write(serio, data);
    } else {
        return -1;
    }
}

/**
 * @brief 通知驱动"可以继续写"的唤醒回调
 *
 * 仅在端口已绑定驱动且驱动实现了 `write_wakeup` 时调用，否则静默返回。
 *
 * @param[in] serio 目标端口
 */
static inline void serio_drv_write_wakeup(struct serio *serio)
{
    if (serio->drv && serio->drv->write_wakeup) {
        serio->drv->write_wakeup(serio);
    }
}

/*
 * Use the following functions to manipulate serio's per-port
 * driver-specific data.
 */
/**
 * @brief 取得端口的驱动私有数据
 *
 * 复用内嵌 `struct device` 的 drvdata 字段存放。
 *
 * @param[in] serio 目标端口
 * @return 此前通过 `serio_set_drvdata()` 存放的指针
 */
static inline void *serio_get_drvdata(struct serio *serio)
{
    return dev_get_drvdata(&serio->dev);
}

/**
 * @brief 设置端口的驱动私有数据
 *
 * @param[in,out] serio 目标端口
 * @param[in]     data  私有数据指针
 */
static inline void serio_set_drvdata(struct serio *serio, void *data)
{
    dev_set_drvdata(&serio->dev, data);
}

/*
 * Use the following functions to protect critical sections in
 * driver code from port's interrupt handler
 */
/**
 * @brief 暂停端口的接收处理（进入临界区）
 *
 * 获取端口自旋锁并关中断，中断处理函数因此无法并发访问端口状态；
 * 必须与 `serio_continue_rx()` 成对使用。
 *
 * @param[in,out] serio 目标端口
 */
static inline void serio_pause_rx(struct serio *serio)
{
    spin_lock_irq(&serio->lock);
}

/**
 * @brief 恢复端口的接收处理（离开临界区）
 *
 * 释放 `serio_pause_rx()` 获取的自旋锁并恢复中断。
 *
 * @param[in,out] serio 目标端口
 */
static inline void serio_continue_rx(struct serio *serio)
{
    spin_unlock_irq(&serio->lock);
}

/*
 * bit masks for use in "interrupt" flags (3rd argument)
 */
#define SERIO_TIMEOUT    1
#define SERIO_PARITY     2
#define SERIO_FRAME      4

/*
 * Serio types
 */
#define SERIO_XT         0x00
#define SERIO_8042       0x01
#define SERIO_RS232      0x02
#define SERIO_HIL_MLC    0x03
#define SERIO_PS_PSTHRU  0x05
#define SERIO_8042_XL    0x06

/*
 * Serio protocols
 */
#define SERIO_UNKNOWN    0x00
#define SERIO_MSC        0x01
#define SERIO_SUN        0x02
#define SERIO_MS         0x03
#define SERIO_MP         0x04
#define SERIO_MZ         0x05
#define SERIO_MZP        0x06
#define SERIO_MZPP       0x07
#define SERIO_VSXXXAA    0x08
#define SERIO_SUNKBD     0x10
#define SERIO_WARRIOR    0x18
#define SERIO_SPACEORB   0x19
#define SERIO_MAGELLAN   0x1a
#define SERIO_SPACEBALL  0x1b
#define SERIO_GUNZE      0x1c
#define SERIO_IFORCE     0x1d
#define SERIO_STINGER    0x1e
#define SERIO_NEWTON     0x1f
#define SERIO_STOWAWAY   0x20
#define SERIO_H3600      0x21
#define SERIO_PS2SER     0x22
#define SERIO_TWIDKBD    0x23
#define SERIO_TWIDJOY    0x24
#define SERIO_HIL        0x25
#define SERIO_SNES232    0x26
#define SERIO_SEMTECH    0x27
#define SERIO_LKKBD      0x28
#define SERIO_ELO        0x29
#define SERIO_MICROTOUCH 0x30
#define SERIO_PENMOUNT   0x31
#define SERIO_TOUCHRIGHT 0x32
#define SERIO_TOUCHWIN   0x33
#define SERIO_TAOSEVM    0x34
#define SERIO_FUJITSU    0x35
#define SERIO_ZHENHUA    0x36
#define SERIO_INEXIO     0x37
#define SERIO_TOUCHIT213 0x38
#define SERIO_W8001      0x39
#define SERIO_DYNAPRO    0x3a
#define SERIO_HAMPSHIRE  0x3b
#define SERIO_PS2MULT    0x3c

#endif /* _SERIO_H */
