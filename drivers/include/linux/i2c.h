/**
 * @file drivers/include/linux/i2c.h
 * @brief 中文简要说明
 */
/*
 * ------------------------------------------------------------------------- *
 *                                       *
 * i2c.h - definitions for the i2c-bus interface                 *
 *                                       *
 * ------------------------------------------------------------------------- *
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWid
 * All rights reserved.
 *
 *   Copyright (C) 1995-2000 Simon G. Vogl
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 *  MA 02110-1301 USA.
 * ------------------------------------------------------------------------- *
 * With some changes from Kyösti Mälkki <kmalkki@cc.hut.fi> and
 *   Frodo Looijaard <frodol@dds.nl>
 *
 * Modified by Jimmy Durand Wesolowski to be ported on Xvisor.
 *
 * @file i2c.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Definitions for the i2c-bus interface
 */

#ifndef _LINUX_I2C_H
#define _LINUX_I2C_H

#include <linux/device.h>          /* for struct device */
#include <linux/mod_devicetable.h> /* for i2c_device_id */
#include <linux/mutex.h>
#include <linux/of.h>              /* for struct device_node */
#include <linux/sched.h>           /* for completion */
#include <linux/swab.h>            /* for swab16 */
#include <uapi/linux/i2c.h>

/* Xvisor module init priority level */
#define I2C_IPRIORITY 1

extern struct bus_type    i2c_bus_type;
extern struct device_type i2c_adapter_type;

/* --- General options ------------------------------------------------ */

struct i2c_msg;
struct i2c_algorithm;
struct i2c_adapter;
struct i2c_client;
struct i2c_driver;
union i2c_smbus_data;
struct i2c_board_info;

#if defined(CONFIG_I2C) || defined(CONFIG_I2C_MODULE)
/*
 * The master routines are the ones normally used to transmit data to devices
 * on a bus (or read from them). Apart from two basic transfer functions to
 * transmit one message at a time, a more complex version can be used to
 * transmit an arbitrary number of messages without interruption.
 * @count must be be less than 64k since msg.len is uint16_t.
 */
extern int i2c_master_send(const struct i2c_client *client, const char *buf, int count);
extern int i2c_master_recv(const struct i2c_client *client, char *buf, int count);

/* Transfer num messages.
 */
extern int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
/* Unlocked flavor */
extern int __i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);

/* This is the very generalized SMBus access routine. You probably do not
   want to use this, though; one of the functions below may be much easier,
   and probably just as fast.
   Note that we use i2c_adapter here, because you do not need a specific
   smbus adapter to call this function. */
extern int32_t i2c_smbus_xfer(
    struct i2c_adapter *adapter, uint16_t addr, unsigned short flags, char read_write, uint8_t command, int size, union i2c_smbus_data *data);

/* Now follow the 'nice' access routines. These also document the calling
   conventions of i2c_smbus_xfer. */

extern int32_t i2c_smbus_read_byte(const struct i2c_client *client);
extern int32_t i2c_smbus_write_byte(const struct i2c_client *client, uint8_t value);
extern int32_t i2c_smbus_read_byte_data(const struct i2c_client *client, uint8_t command);
extern int32_t i2c_smbus_write_byte_data(const struct i2c_client *client, uint8_t command, uint8_t value);
extern int32_t i2c_smbus_read_word_data(const struct i2c_client *client, uint8_t command);
extern int32_t i2c_smbus_write_word_data(const struct i2c_client *client, uint8_t command, uint16_t value);

/**
 * @brief 读一个 16 位 SMBus 字并按字节序交换返回
 *
 * 调用 i2c_smbus_read_word_data()；返回值非负时用 swab16() 交换高低字节，为负
 * （错误码）则原样返回。
 *
 * @param[in] client  目标客户端
 * @param[in] command 命令/寄存器编号
 * @return 交换字节后的 16 位值；出错时返回负错误码
 */
static inline int32_t i2c_smbus_read_word_swapped(const struct i2c_client *client, uint8_t command)
{
    int32_t value = i2c_smbus_read_word_data(client, command);

    return (value < 0) ? value : swab16(value);
}

/**
 * @brief 写一个 16 位 SMBus 字，写入前先交换字节序
 *
 * 把 value 用 swab16() 交换字节后交给 i2c_smbus_write_word_data()。
 *
 * @param[in] client  目标客户端
 * @param[in] command 命令/寄存器编号
 * @param[in] value   要写入的 16 位值（按本机字节序传入，写入前被交换）
 * @return i2c_smbus_write_word_data() 的返回值，0 表示成功，负值表示错误
 */
static inline int32_t i2c_smbus_write_word_swapped(const struct i2c_client *client, uint8_t command, uint16_t value)
{
    return i2c_smbus_write_word_data(client, command, swab16(value));
}

/* Returns the number of read bytes */
extern int32_t i2c_smbus_read_block_data(const struct i2c_client *client, uint8_t command, uint8_t *values);
extern int32_t i2c_smbus_write_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, const uint8_t *values);
/* Returns the number of read bytes */
extern int32_t i2c_smbus_read_i2c_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, uint8_t *values);
extern int32_t i2c_smbus_write_i2c_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, const uint8_t *values);
#endif /* I2C */

/**
 * @struct i2c_driver
 * @brief 表示一个 I2C 设备驱动
 *
 * - class：本驱动实例化的 I2C 设备类别（用于 detect）
 * - attach_adapter：总线新增时的回调（已废弃）
 * - probe：设备绑定的回调
 * - remove：设备解绑的回调
 * - shutdown：设备关闭的回调
 * - suspend：设备挂起的回调
 * - resume：设备恢复的回调
 * - alert：Alert 回调，例如用于 SMBus alert 协议
 * - command：全总线信令的回调（可选）
 * - driver：设备模型驱动结构
 * - id_table：本驱动支持的 I2C 设备列表
 * - detect：设备检测的回调
 * - address_list：要探测的 I2C 地址（用于 detect）
 * - clients：本驱动所创建的已检测客户端链表（仅供 i2c-core 使用）
 *
 * driver.owner 字段应设为本驱动的模块 owner，driver.name 字段应设为本驱动的名字。
 *
 * 要做自动设备检测，detect 与 address_list 都必须定义；class 也应设置，否则只会
 * 创建由模块参数强制指定的设备。detect 函数必须在成功检测时至少填好它被交给的
 * i2c_board_info 结构的 name 字段，并可能同时填好 flags 字段。
 *
 * 若缺少 detect，驱动对枚举出来的设备仍可正常工作，只是不再支持检测出的设备。
 * 对于众多无法可靠检测、或总能实际枚举出来的 I2C/SMBus 设备，这正是预期行为。
 *
 * 交给 detect 回调的 i2c_client 结构并非真正的 i2c_client。它只是被初始化到足以
 * 在其上调用 i2c_smbus_read_byte_data 等函数的程度，不要对它做别的事。特别地，
 * 不允许在它上面调用 dev_dbg 等函数。
 */
struct i2c_driver {
    uint32_t class;

    /* Notifies the driver that a new bus has appeared. You should avoid
     * using this, it will be removed in a near future.
     */
    int (*attach_adapter)(struct i2c_adapter *) __deprecated;

    /* Standard driver model interfaces */
    int (*probe)(struct i2c_client *, const struct i2c_device_id *);
    int (*remove)(struct i2c_client *);

    /* driver model interfaces that don't relate to enumeration  */
    void (*shutdown)(struct i2c_client *);
#if 0
    int (*suspend)(struct i2c_client *, pm_message_t mesg);
    int (*resume)(struct i2c_client *);
#endif /* 0 */

    /* Alert callback, for example for the SMBus alert protocol.
     * The format and meaning of the data value depends on the protocol.
     * For the SMBus alert protocol, there is a single bit of data passed
     * as the alert response's low bit ("event flag").
     */
    void (*alert)(struct i2c_client *, uint32_t data);

    /* a ioctl like command that can be used to perform specific functions
     * with the device.
     */
    int (*command)(struct i2c_client *client, uint32_t cmd, void *arg);

    struct device_driver        driver;
    const struct i2c_device_id *id_table;

    /* Device detection callback for automatic device creation */
    int (*detect)(struct i2c_client *, struct i2c_board_info *);
    const unsigned short *address_list;
    list_head_t           clients;
};

#define to_i2c_driver(d) container_of(d, struct i2c_driver, driver)

/**
 * @struct i2c_client
 * @brief 表示一个 I2C 从设备
 *
 * - flags：I2C_CLIENT_TEN 表示器件使用 10 位芯片地址；I2C_CLIENT_PEC 表示
 *   它使用 SMBus 包错误校验
 * - addr：在连到父 adapter 的 I2C 总线上使用的地址（注意按低 7 位存放）
 * - name：表明器件类型，通常是一个足以掩盖二供与兼容版本的芯片名
 * - adapter：托管本 I2C 设备的那段总线的管理者
 * - dev：该从设备的设备模型节点
 * - irq：本器件产生的中断号（若有）
 * - detected：属于某个 i2c_driver.clients 链表或 i2c-core 的 userspace_devices 链表的成员
 *
 * 一个 i2c_client 标识连接到某条 i2c 总线上的单个器件（即芯片）。对外暴露的行为
 * 由管理该器件的驱动决定。
 */
struct i2c_client {
    unsigned short      flags; /* div., see below        */
    unsigned short      addr;  /* chip address - NOTE: 7bit  */
    /* addresses are stored in the  */
    /* _LOWER_ 7 bits       */
    char                name[I2C_NAME_SIZE];
    struct i2c_adapter *adapter; /* the adapter we sit on   */
    struct device       dev;     /* the device structure        */
    int                 irq;     /* irq issued by device        */
    double_list_t       detected;
};

#define to_i2c_client(d) container_of(d, struct i2c_client, dev)

extern struct i2c_client  *i2c_verify_client(struct device *dev);
extern struct i2c_adapter *i2c_verify_adapter(struct device *dev);

#if 0
/**
 * @brief 由 kobject 指针反推出对应的 i2c_client
 *
 * 先用 container_of 从 device.kobj 得到外层 device，再用 to_i2c_client 从
 * device 得到 i2c_client。当前位于恒假预处理分支中，未被启用。
 *
 * @param[in] kobj 指向 struct kobject 的指针，通常是 device.kobj
 * @return 对应的 i2c_client 指针
 */
static inline struct i2c_client *kobj_to_i2c_client(struct kobject *kobj)
{
    struct device * const dev = container_of(kobj, struct device, kobj);
    return to_i2c_client(dev);
}
#endif /* 0 */

/**
 * @brief 取回 i2c_client 上绑定的驱动私有数据
 *
 * 透传到 dev_get_drvdata()，从 client 的 dev 成员读取。
 *
 * @param[in] dev 目标 i2c_client（形参名为 dev）
 * @return 此前绑定的驱动私有数据指针
 */
static inline void *i2c_get_clientdata(const struct i2c_client *dev)
{
    return dev_get_drvdata(&dev->dev);
}

/**
 * @brief 为 i2c_client 绑定驱动私有数据
 *
 * 透传到 dev_set_drvdata()，数据挂在 client 的 dev 成员上。
 *
 * @param[in] dev  目标 i2c_client（形参名为 dev）
 * @param[in] data 驱动私有数据指针
 */
static inline void i2c_set_clientdata(struct i2c_client *dev, void *data)
{
    dev_set_drvdata(&dev->dev, data);
}

/**
 * @struct i2c_board_info
 * @brief 用于创建设备的模板
 *
 * - type：芯片类型，用来初始化 i2c_client.name
 * - flags：用来初始化 i2c_client.flags
 * - addr：存入 i2c_client.addr
 * - platform_data：存入 i2c_client.dev.platform_data
 * - archdata：拷贝进 i2c_client.dev.archdata
 * - of_node：指向 OpenFirmware 设备节点
 * - acpi_node：ACPI 设备节点
 * - irq：存入 i2c_client.irq
 *
 * I2C 实际上不支持硬件探测，尽管控制器与器件也许能用 I2C_SMBUS_QUICK 判断某个地址
 * 上是否存在器件。驱动通常还需要比这更多的信息，例如芯片类型、配置、相关 IRQ 等。
 *
 * i2c_board_info 用于建立列出在场 I2C 器件的信息表，这些信息用来生长设备模型树。
 * 对于主板，这通过 i2c_register_board_info() 静态完成，总线号标识那些尚未就绪的
 * adapter。对于扩展板，i2c_new_device() 在 adapter 已知时动态完成。
 */
struct i2c_board_info {
    char           type[I2C_NAME_SIZE];
    unsigned short flags;
    unsigned short addr;
    void          *platform_data;
#if 0
    struct dev_archdata *archdata;
#endif /* 0 */
    struct device_node *of_node;
#if 0
    struct acpi_dev_node acpi_node;
#endif /* 0 */
    int irq;
};

/**
 * @brief 用于列举一个 i2c 器件及其地址的宏
 *
 * - dev_type：标识器件类型
 * - dev_addr：器件在总线上的地址
 *
 * 该宏初始化 struct i2c_board_info 的关键字段，表明在特定板上提供了哪些内容。
 * 可选字段（如相关 irq，或器件专有的 platform_data）用常规语法提供。
 */
#define I2C_BOARD_INFO(dev_type, dev_addr) .type = dev_type, .addr = (dev_addr)

#if defined(CONFIG_I2C) || defined(CONFIG_I2C_MODULE)
/* Add-on boards should register/unregister their devices; e.g. a board
 * with integrated I2C, a config eeprom, sensors, and a codec that's
 * used in conjunction with the primary hardware.
 */
extern struct i2c_client *i2c_new_device(struct i2c_adapter *adap, struct i2c_board_info const *info);

/* If you don't know the exact address of an I2C device, use this variant
 * instead, which can probe for device presence in a list of possible
 * addresses. The "probe" callback function is optional. If it is provided,
 * it must return 1 on successful probe, 0 otherwise. If it is not provided,
 * a default probing method is used.
 */
extern struct i2c_client *i2c_new_probed_device(
    struct i2c_adapter *adap, struct i2c_board_info *info, unsigned short const *addr_list, int (*probe)(struct i2c_adapter *, unsigned short addr));

/* Common custom probe functions */
extern int i2c_probe_func_quick_read(struct i2c_adapter *, unsigned short addr);

/* For devices that use several addresses, use i2c_new_dummy() to make
 * client handles for the extra addresses.
 */
extern struct i2c_client *i2c_new_dummy(struct i2c_adapter *adap, uint16_t address);

extern void i2c_unregister_device(struct i2c_client *);
#endif /* I2C */

/* Mainboard arch_initcall() code should register all its I2C devices.
 * This is done at arch_initcall time, before declaring any i2c adapters.
 * Modules for add-on boards must use other calls.
 */
#ifdef CONFIG_I2C_BOARDINFO
extern int i2c_register_board_info(int busnum, struct i2c_board_info const *info, unsigned n);
#else
/**
 * @brief 未启用板级信息支持时注册静态 I2C 设备的桩
 *
 * 真实的 i2c_register_board_info 会把主板上的静态设备描述排进队列，等对应
 * 总线号适配器注册时再统一创建 client；本桩直接返回成功，不记录任何信息。
 *
 * @param[in] busnum 目标总线号，本实现未使用
 * @param[in] info   板级设备描述数组，本实现未使用
 * @param[in] n      数组元素个数，本实现未使用
 * @return 恒为 0
 *
 * @note CONFIG_I2C_BOARDINFO 关闭时调用本函数不会报错，但静态设备也不会
 *       出现，调用方不应据此认为设备已就绪。
 */
static inline int i2c_register_board_info(int busnum, struct i2c_board_info const *info, unsigned n)
{
    return 0;
}
#endif /* I2C_BOARDINFO */

/**
 * @struct i2c_algorithm
 * @brief 表示 I2C 的传输方法
 *
 * - master_xfer：向由 adap 指定的 I2C adapter 发起一组由 msgs 数组定义、共 num
 *   条报文的 I2C 事务
 * - smbus_xfer：向给定 I2C adapter 发起 smbus 事务；若未提供，总线层会尝试把
 *   SMBus 调用转换成 I2C 传输
 * - functionality：返回本算法/adapter 组合所支持的、来自 I2C_FUNC_* 的标志
 *
 * 下面这些结构是为那些喜欢实现新总线驱动的人准备的：i2c_algorithm 是一类可用相同
 * 总线算法访问的硬件方案的接口——即位操作模拟或 PCF8584，仅举两种最常见的。
 *
 * master_xfer 字段的返回码应指示传输过程中发生的错误类型，正如内核文档
 * Documentation/i2c/fault-codes 中所记载。
 */
struct i2c_algorithm {
    /* If an adapter algorithm can't do I2C-level access, set master_xfer
       to NULL. If an adapter algorithm can do SMBus access, set
       smbus_xfer. If set to NULL, the SMBus protocol is simulated
       using common I2C messages */
    /* master_xfer should return the number of messages successfully
       processed, or a negative value on error */
    int (*master_xfer)(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
    int (*smbus_xfer)(
        struct i2c_adapter *adap, uint16_t addr, unsigned short flags, char read_write, uint8_t command, int size, union i2c_smbus_data *data);

    /* To determine what the adapter supports */
    uint32_t (*functionality)(struct i2c_adapter *);
};

/**
 * @struct i2c_timings
 * @brief I2C 时序信息
 *
 * - bus_freq_hz：总线频率，单位为 Hz
 * - scl_rise_ns：SCL 信号上升所需时间（纳秒），对应 I2C 规范中的 t(r)
 * - scl_fall_ns：SCL 信号下降所需时间（纳秒），对应 I2C 规范中的 t(f)
 * - scl_int_delay_ns：IP 核额外需要用来建立 SCL 的时间（纳秒）
 * - sda_fall_ns：SDA 信号下降所需时间（纳秒），对应 I2C 规范中的 t(f)
 */
struct i2c_timings {
    uint32_t bus_freq_hz;
    uint32_t scl_rise_ns;
    uint32_t scl_fall_ns;
    uint32_t scl_int_delay_ns;
    uint32_t sda_fall_ns;
};

/**
 * @struct i2c_bus_recovery_info
 * @brief I2C 总线恢复信息
 *
 * - recover_bus：恢复例程；填入驱动自己的 recover_bus()，或
 *   i2c_generic_scl_recovery()、i2c_generic_gpio_recovery()
 * - get_scl：读取 SCL 线当前值；通用 SCL 恢复必需，通用 GPIO 恢复内部使用
 * - set_scl：置起/清除 SCL 线；通用 SCL 恢复必需，通用 GPIO 恢复内部使用
 * - get_sda：读取 SDA 线当前值；通用 SCL 恢复可选；当 sda_gpio 是有效 GPIO 时，
 *   通用 GPIO 恢复内部使用它
 * - prepare_recovery：在恢复开始前调用；平台可在此为 SDA/SCL 线配置引脚复用或做别的
 * - unprepare_recovery：在恢复完成后调用；平台可在此为 SDA/SCL 线配置引脚复用或做别的
 * - scl_gpio：SCL 线的 GPIO 编号；仅 GPIO 恢复需要
 * - sda_gpio：SDA 线的 GPIO 编号；仅 GPIO 恢复需要
 */
struct i2c_bus_recovery_info {
    int (*recover_bus)(struct i2c_adapter *);

    int (*get_scl)(struct i2c_adapter *);
    void (*set_scl)(struct i2c_adapter *, int val);
    int (*get_sda)(struct i2c_adapter *);

    void (*prepare_recovery)(struct i2c_bus_recovery_info *bri);
    void (*unprepare_recovery)(struct i2c_bus_recovery_info *bri);

    /* gpio recovery */
    int scl_gpio;
    int sda_gpio;
};

int i2c_recover_bus(struct i2c_adapter *adap);

/* Generic recovery routines */
int i2c_generic_gpio_recovery(struct i2c_adapter *adap);
int i2c_generic_scl_recovery(struct i2c_adapter *adap);

/*
 * i2c_adapter is the structure used to identify a physical i2c bus along
 * with the access algorithms necessary to access it.
 */
struct i2c_adapter {
    struct module *owner;
    uint32_t class;                   /* classes to allow probing for */
    const struct i2c_algorithm *algo; /* the algorithm to access the bus */
    void                       *algo_data;

    /* data fields that are valid for all devices   */
    struct rt_mutex bus_lock;

    int           timeout; /* in jiffies */
    int           retries;
    struct device dev;     /* the adapter device */

    int               nr;
    char              name[48];
    struct completion dev_released;

    struct mutex userspace_clients_lock;
    list_head_t  userspace_clients;

    struct i2c_bus_recovery_info *bus_recovery_info;
};

#define to_i2c_adapter(d) container_of(d, struct i2c_adapter, dev)

/**
 * @brief 取得适配器上挂载的驱动私有数据
 *
 * 适配器的私有数据存放在其内嵌 device 的 driver_data 字段里。
 *
 * @param[in] dev 目标适配器
 * @return 之前由 i2c_set_adapdata 设置的指针；未设置时为 NULL
 */
static inline void *i2c_get_adapdata(const struct i2c_adapter *dev)
{
    return dev_get_drvdata(&dev->dev);
}

/**
 * @brief 在适配器上挂载驱动私有数据
 *
 * 写入适配器内嵌 device 的 driver_data 字段，覆盖原有值，不做任何类型检查。
 *
 * @param[out] dev  目标适配器
 * @param[in]  data 待挂载的私有数据指针，可为 NULL
 */
static inline void i2c_set_adapdata(struct i2c_adapter *dev, void *data)
{
    dev_set_drvdata(&dev->dev, data);
}

/**
 * @brief 判断适配器的父设备是不是另一个 I2C 适配器
 *
 * 用于识别 I2C 多路复用器后面的子适配器。仅在 I2C_MUX 启用时检查父设备
 * 的类型标签，命中则把父设备转回适配器。
 *
 * @param[in] adapter 待检查的适配器
 * @return 父适配器指针；I2C_MUX 未启用、没有父设备或父设备不是 I2C 适配器
 *         时返回 NULL
 */
static inline struct i2c_adapter *i2c_parent_is_i2c_adapter(const struct i2c_adapter *adapter)
{
#if IS_ENABLED(I2C_MUX)
    struct device *parent = adapter->dev.parent;

    if (parent != NULL && parent->type == &i2c_adapter_type) {
        return to_i2c_adapter(parent);
    } else
#endif
        return NULL;
}

int i2c_for_each_dev(void *data, int (*fn)(struct device *, void *));

/* Adapter locking functions, exported for shared pin cases */
void i2c_lock_adapter(struct i2c_adapter *);
void i2c_unlock_adapter(struct i2c_adapter *);

/*flags for the client struct: */
#define I2C_CLIENT_PEC            0x04 /* Use Packet Error Checking */
#define I2C_CLIENT_TEN            0x10 /* we have a ten bit chip address */
/* Must equal I2C_M_TEN below */
#define I2C_CLIENT_WAKE           0x80   /* for board_info; true iff can wake */
#define I2C_CLIENT_SCCB           0x9000 /* Use Omnivision SCCB protocol */
/* Must match I2C_M_STOP|IGNORE_NAK */

/* i2c adapter classes (bitmask) */
#define I2C_CLASS_HWMON           (1 << 0) /* lm_sensors, ... */
#define I2C_CLASS_DDC             (1 << 3) /* DDC bus on graphics adapters */
#define I2C_CLASS_SPD             (1 << 7) /* Memory modules */
#define I2C_CLASS_DEPRECATED      (1 << 8) /* Warn users that adapter will stop using classes */

/* Internal numbers to terminate lists */
#define I2C_CLIENT_END            0xfffeU

/* Construct an I2C_CLIENT_END-terminated array of i2c addresses */
#define I2C_ADDRS(addr, addrs...) ((const unsigned short[]){addr, ##addrs, I2C_CLIENT_END})

/* ----- functions exported by i2c.o */

/* administration...
 */
#if defined(CONFIG_I2C) || defined(CONFIG_I2C_MODULE)
extern int  i2c_add_adapter(struct i2c_adapter *);
extern void i2c_del_adapter(struct i2c_adapter *);
extern int  i2c_add_numbered_adapter(struct i2c_adapter *);

extern int  i2c_register_driver(struct module *, struct i2c_driver *);
extern void i2c_del_driver(struct i2c_driver *);

/* use a define to avoid include chaining to get THIS_MODULE */
#define i2c_add_driver(driver) i2c_register_driver(THIS_MODULE, driver)

extern struct i2c_client *i2c_use_client(struct i2c_client *client);
extern void               i2c_release_client(struct i2c_client *client);

/* call the i2c_client->command() of all attached clients with
 * the given arguments */
extern void i2c_clients_command(struct i2c_adapter *adap, uint32_t cmd, void *arg);

extern struct i2c_adapter *i2c_get_adapter(int nr);
extern void                i2c_put_adapter(struct i2c_adapter *adap);

void i2c_parse_fw_timings(struct device *dev, struct i2c_timings *t, bool use_defaults);

/* Return the functionality mask */
/**
 * @brief 取得适配器支持的功能位掩码
 *
 * 直接调用适配器算法的 functionality 回调。
 *
 * @param[in] adap 目标适配器
 * @return I2C_FUNC_* 位掩码
 *
 * @note 调用方须保证适配器的 `algo` 及其 `functionality` 回调已经填好，
 *       本函数不做空指针检查。
 */
static inline uint32_t i2c_get_functionality(struct i2c_adapter *adap)
{
    return adap->algo->functionality(adap);
}

/* Return 1 if adapter supports everything we need, 0 if not. */
/**
 * @brief 检查适配器是否支持所需的全部功能
 *
 * 只要 `func` 的每一位都包含在适配器的功能掩码里就算满足，是子集判断而非
 * 相等比较。
 *
 * @param[in] adap 目标适配器
 * @param[in] func 需要的能力位掩码
 * @return 全部支持返回非 0，缺少任一位返回 0
 */
static inline int i2c_check_functionality(struct i2c_adapter *adap, uint32_t func)
{
    return (func & i2c_get_functionality(adap)) == func;
}

/* Return the adapter number for a specific adapter */
/**
 * @brief 取得适配器的总线编号
 *
 * @param[in] adap 目标适配器
 * @return 适配器注册时分配的总线号
 */
static inline int i2c_adapter_id(struct i2c_adapter *adap)
{
    return adap->nr;
}

/**
 * module_i2c_driver() - Helper macro for registering a I2C driver
 * @__i2c_driver: i2c_driver struct
 *
 * Helper macro for I2C drivers which do not do anything special in module
 * init/exit. This eliminates a lot of boilerplate. Each module may only
 * use this macro once, and calling it replaces module_init() and module_exit()
 */
#define module_i2c_driver(__desc, __author, __license, __i2c_driver)                                                                                 \
    module_driver(__desc, __author, __license, I2C_IPRIORITY + 1, __i2c_driver, i2c_add_driver, i2c_del_driver)

#endif /* I2C */

#if IS_ENABLED(CONFIG_OF)
/* must call put_device() when done with returned i2c_client device */
extern struct i2c_client *of_find_i2c_device_by_node(struct device_node *node);

/* must call put_device() when done with returned i2c_adapter device */
extern struct i2c_adapter *of_find_i2c_adapter_by_node(struct device_node *node);

#else

/**
 * @brief 未启用设备树时按节点查找 I2C client 的桩
 *
 * @param[in] node 设备树节点，本实现未使用
 * @return 恒为 NULL
 */
static inline struct i2c_client *of_find_i2c_device_by_node(struct device_node *node)
{
    return NULL;
}

/**
 * @brief 未启用设备树时按节点查找 I2C 适配器的桩
 *
 * @param[in] node 设备树节点，本实现未使用
 * @return 恒为 NULL
 */
static inline struct i2c_adapter *of_find_i2c_adapter_by_node(struct device_node *node)
{
    return NULL;
}
#endif /* CONFIG_OF */

#ifdef CONFIG_ACPI
void acpi_i2c_register_devices(struct i2c_adapter *adap);
#else
static inline void acpi_i2c_register_devices(struct i2c_adapter *adap) {}
#endif /* CONFIG_ACPI */

#ifdef CONFIG_ACPI_I2C_OPREGION
int  acpi_i2c_install_space_handler(struct i2c_adapter *adapter);
void acpi_i2c_remove_space_handler(struct i2c_adapter *adapter);
#else
static inline void acpi_i2c_remove_space_handler(struct i2c_adapter *adapter) {}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline int acpi_i2c_install_space_handler(struct i2c_adapter *adapter)
{
    return 0;
}
#endif /* CONFIG_ACPI_I2C_OPREGION */

#endif /* _LINUX_I2C_H */
