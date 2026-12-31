/**
 * @file drivers/include/linux/regulator/consumer.h
 * @brief 中文简要说明
 */
/*
 * consumer.h -- SoC Regulator consumer support.
 *
 * Copyright (C) 2007, 2008 Wolfson Microelectronics PLC.
 *
 * Author: Liam Girdwood <lrg@slimlogic.co.uk>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Regulator Consumer Interface.
 *
 * A Power Management Regulator framework for SoC based devices.
 * Features:-
 *   o Voltage and current level control.
 *   o Operating mode control.
 *   o Regulator status.
 *   o sysfs entries for showing client devices and status
 *
 * EXPERIMENTAL FEATURES:
 *   Dynamic Regulator operating Mode Switching (DRMS) - allows regulators
 *   to use most efficient operating mode depending upon voltage and load and
 *   is transparent to client drivers.
 *
 *   e.g. Devices x,y,z share regulator r. Device x and y draw 20mA each during
 *   IO and 1mA at idle. Device z draws 100mA when under load and 5mA when
 *   idling. Regulator r has > 90% efficiency in NORMAL mode at loads > 100mA
 *   but this drops rapidly to 60% when below 100mA. Regulator r has > 90%
 *   efficiency in IDLE mode at loads < 10mA. Thus regulator r will operate
 *   in normal mode for loads > 10mA and in IDLE mode for load <= 10mA.
 *
 */

/**
 * @file consumer.h
 * @brief SoC 稳压器（regulator）消费者侧兼容头，改编自 Linux 的稳压器消费者接口
 * @details 本仓库没有稳压器核心框架：宏 CONFIG_REGULATOR 开启的分支只提供函数
 *          声明且全仓库没有任何定义；实际可编译的是宏关闭时的退化桩分支，
 *          各接口固定返回成功、常规值或空指针，参数一律不被使用。
 *          文件还给出调节模式与事件掩码常量、批量供给的数据结构，
 *          以及两个容差内联封装。
 */
#ifndef __LINUX_REGULATOR_CONSUMER_H_
#define __LINUX_REGULATOR_CONSUMER_H_

#include <linux/device.h>
#include <linux/err.h>
#include <linux/notifier.h>

#if 0
struct device;
struct notifier_block;
#endif

/*
 * Regulator operating modes.
 *
 * Regulators can run in a variety of different operating modes depending on
 * output load. This allows further system power savings by selecting the
 * best (and most efficient) regulator mode for a desired load.
 *
 * Most drivers will only care about NORMAL. The modes below are generic and
 * will probably not match the naming convention of your regulator data sheet
 * but should match the use cases in the datasheet.
 *
 * In order of power efficiency (least efficient at top).
 *
 *  Mode       Description
 *  FAST       Regulator can handle fast changes in it's load.
 *             e.g. useful in CPU voltage & frequency scaling where
 *             load can quickly increase with CPU frequency increases.
 *
 *  NORMAL     Normal regulator power supply mode. Most drivers will
 *             use this mode.
 *
 *  IDLE       Regulator runs in a more efficient mode for light
 *             loads. Can be used for devices that have a low power
 *             requirement during periods of inactivity. This mode
 *             may be more noisy than NORMAL and may not be able
 *             to handle fast load switching.
 *
 *  STANDBY    Regulator runs in the most efficient mode for very
 *             light loads. Can be used by devices when they are
 *             in a sleep/standby state. This mode is likely to be
 *             the most noisy and may not be able to handle fast load
 *             switching.
 *
 * NOTE: Most regulators will only support a subset of these modes. Some
 * will only just support NORMAL.
 *
 * These modes can be OR'ed together to make up a mask of valid register modes.
 */

#define REGULATOR_MODE_FAST            0x1
#define REGULATOR_MODE_NORMAL          0x2
#define REGULATOR_MODE_IDLE            0x4
#define REGULATOR_MODE_STANDBY         0x8

/*
 * Regulator notifier events.
 *
 * UNDER_VOLTAGE  Regulator output is under voltage.
 * OVER_CURRENT   Regulator output current is too high.
 * REGULATION_OUT Regulator output is out of regulation.
 * FAIL           Regulator output has failed.
 * OVER_TEMP      Regulator over temp.
 * FORCE_DISABLE  Regulator forcibly shut down by software.
 * VOLTAGE_CHANGE Regulator voltage changed.
 * DISABLE        Regulator was disabled.
 *
 * NOTE: These events can be OR'ed together when passed into handler.
 */

#define REGULATOR_EVENT_UNDER_VOLTAGE  0x01
#define REGULATOR_EVENT_OVER_CURRENT   0x02
#define REGULATOR_EVENT_REGULATION_OUT 0x04
#define REGULATOR_EVENT_FAIL           0x08
#define REGULATOR_EVENT_OVER_TEMP      0x10
#define REGULATOR_EVENT_FORCE_DISABLE  0x20
#define REGULATOR_EVENT_VOLTAGE_CHANGE 0x40
#define REGULATOR_EVENT_DISABLE        0x80

struct regulator;

/**
 * @struct regulator_bulk_data
 * @brief 批量稳压器接口使用的单路供给数据
 * @details 驱动准备该结构数组，先填好每路的 supply 名称再交给
 *          regulator_bulk_ 系列接口；consumer 字段由批量接口回填。
 * - supply：供给名称字符串，调用批量接口前由使用者填好
 * - consumer：该路供给对应的稳压器句柄，由批量接口维护
 * - ret：核心内部使用的暂存返回值，驱动不应读写
 */
struct regulator_bulk_data {
    const char       *supply;
    struct regulator *consumer;

    /* private: Internal use */
    int ret;
};

#if defined(CONFIG_REGULATOR)

/* regulator get and put */
/**
 * @brief 取得消费者设备某路线束的稳压器句柄（声明）
 * @details 仅在宏 CONFIG_REGULATOR 开启时可见；本仓库无对应实现，关闭时改走
 *          退化桩分支并恒返回空指针。声明契约：按设备与供给名建立或复用
 *          消费者关系，句柄须由 regulator_put() 成对归还；需设备卸载自动
 *          归还时改用 devm_regulator_get()。
 * @param[in] dev 消费者设备
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄、失败返回错误指针；退化桩分支恒返回空指针
 */
struct regulator *__must_check regulator_get(struct device *dev, const char *id);
/**
 * @brief 资源托管版 regulator_get（声明）
 * @details 句柄登记为 dev 的设备资源，设备卸载时自动按 regulator_put 语义归还；
 *          不得再对本返回值调用 regulator_put()，只有需提前归还时才用
 *          devm_regulator_put()。关闭宏 CONFIG_REGULATOR 时改走退化桩。
 * @param[in] dev 消费者设备，资源挂在其上
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄；退化桩分支恒返回空指针
 */
struct regulator *__must_check devm_regulator_get(struct device *dev, const char *id);
/**
 * @brief 取得独占使用的稳压器句柄（声明）
 * @details 与 regulator_get 同型，声明契约要求该供给仅允许本消费者；
 *          仍由 regulator_put() 成对归还。关闭宏 CONFIG_REGULATOR 时改走退化桩。
 * @param[in] dev 消费者设备
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄；退化桩分支恒返回空指针
 */
struct regulator *__must_check regulator_get_exclusive(struct device *dev, const char *id);
/**
 * @brief 资源托管版 regulator_get_exclusive（声明）
 * @details 句柄随设备资源管理，卸载时自动归还。
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] dev 消费者设备，资源挂在其上
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄、失败返回错误指针
 */
struct regulator *__must_check devm_regulator_get_exclusive(struct device *dev, const char *id);
/**
 * @brief 取得允许缺失的供给句柄（声明）
 * @details 声明契约：供给不存在时返回错误指针而非阻塞探测，供可选电源场景；
 *          由 regulator_put() 归还。关闭宏 CONFIG_REGULATOR 时改走退化桩。
 * @param[in] dev 消费者设备
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄、供给缺失返回错误指针；退化桩分支恒返回空指针
 */
struct regulator *__must_check regulator_get_optional(struct device *dev, const char *id);
/**
 * @brief 资源托管版 regulator_get_optional（声明）
 * @details 句柄随设备资源管理，卸载时自动归还，需提前归还有 devm_regulator_put()。
 * @param[in] dev 消费者设备，资源挂在其上
 * @param[in] id  供给名称字符串
 * @return 声明约定成功返回句柄；退化桩分支恒返回空指针
 */
struct regulator *__must_check devm_regulator_get_optional(struct device *dev, const char *id);
/**
 * @brief 归还由非托管 regulator_get 系列取得的句柄（声明）
 * @details 与 regulator_get、regulator_get_exclusive、regulator_get_optional
 *          成对；devm 系列取得的句柄应改用 devm_regulator_put() 或等设备卸载。
 *          关闭宏 CONFIG_REGULATOR 时退化桩是空函数体，什么都不做。
 * @param[in] regulator 待归还的句柄
 */
void                           regulator_put(struct regulator *regulator);
/**
 * @brief 提前归还 devm 系列取得的句柄并移除资源记录（声明）
 * @details 正常路径靠设备卸载自动完成，仅提前释放时需要显式调用；
 *          关闭宏 CONFIG_REGULATOR 时退化桩是空函数体。
 * @param[in] regulator 待归还的托管句柄
 */
void                           devm_regulator_put(struct regulator *regulator);

/* regulator output control and status */
/**
 * @brief 使能稳压器输出（声明）
 * @param[in] regulator 目标句柄
 * @return 声明约定成功返回 0、失败返回负错误码；关闭宏 CONFIG_REGULATOR 时
 *         退化桩恒返回 0
 */
int __must_check regulator_enable(struct regulator *regulator);
/**
 * @brief 关闭稳压器输出（声明）
 * @details 声明契约：仍有其他使用者时返回错误拒绝关闭。
 * @param[in] regulator 目标句柄
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int              regulator_disable(struct regulator *regulator);
/**
 * @brief 无视使用者计数强制关闭输出（声明）
 * @param[in] regulator 目标句柄
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int              regulator_force_disable(struct regulator *regulator);
/**
 * @brief 查询稳压器当前是否已使能（声明）
 * @details 声明契约返回正数表示已使能、零表示未使能、负数表示错误；
 *          关闭宏 CONFIG_REGULATOR 时退化桩恒返回 1，即始终视为已使能。
 * @param[in] regulator 目标句柄
 * @return 退化桩恒返回 1
 */
int              regulator_is_enabled(struct regulator *regulator);
/**
 * @brief 延迟若干毫秒后关闭稳压器输出（声明）
 * @details 声明契约：把关闭动作排入延迟工作队列。退化桩不排队任何工作，
 *          毫秒参数被忽略，恒返回 0。
 * @param[in] regulator 目标句柄
 * @param[in] ms        延迟毫秒数，退化桩未使用
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int              regulator_disable_deferred(struct regulator *regulator, int ms);

/**
 * @brief 批量取得多路线束的稳压器句柄（声明）
 * @details 声明契约：逐个按数组里的 supply 名称建立消费者关系并回填 consumer
 *          字段，与 regulator_bulk_free() 成对。退化桩不碰数组内容，恒返回 0。
 * @param[in]     dev           消费者设备
 * @param[in]     num_consumers 数组元素个数
 * @param[in,out] consumers     批量供给数据数组，成功时 consumer 字段被回填
 * @return 声明约定成功返回 0、失败返回负错误码；退化桩恒返回 0
 */
int __must_check regulator_bulk_get(struct device *dev, int num_consumers, struct regulator_bulk_data *consumers);
/**
 * @brief 资源托管版 regulator_bulk_get（声明）
 * @details 声明契约：句柄随设备卸载自动释放，无需手动 regulator_bulk_free()。
 *          退化桩不回填数组、不登记资源，恒返回 0。
 * @param[in]     dev           消费者设备
 * @param[in]     num_consumers 数组元素个数
 * @param[in,out] consumers     批量供给数据数组
 * @return 退化桩恒返回 0
 */
int __must_check devm_regulator_bulk_get(struct device *dev, int num_consumers, struct regulator_bulk_data *consumers);
/**
 * @brief 批量使能数组里全部供给（声明）
 * @param[in] num_consumers 数组元素个数
 * @param[in] consumers     已由批量获取接口填好句柄的数组
 * @return 声明约定成功返回 0、失败返回负错误码；退化桩恒返回 0
 */
int __must_check regulator_bulk_enable(int num_consumers, struct regulator_bulk_data *consumers);
/**
 * @brief 批量关闭数组里全部供给（声明）
 * @param[in] num_consumers 数组元素个数
 * @param[in] consumers     批量供给数据数组
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int              regulator_bulk_disable(int num_consumers, struct regulator_bulk_data *consumers);
/**
 * @brief 无视使用者计数批量强制关闭（声明）
 * @param[in] num_consumers 数组元素个数
 * @param[in] consumers     批量供给数据数组
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int              regulator_bulk_force_disable(int num_consumers, struct regulator_bulk_data *consumers);
/**
 * @brief 释放 regulator_bulk_get() 取得的批量句柄（声明）
 * @details 与 regulator_bulk_get() 成对，devm 版取得的不应交给它。退化桩是
 *          空函数体，不写回数组也不释放任何东西。
 * @param[in] num_consumers 数组元素个数
 * @param[in] consumers     批量供给数据数组
 */
void             regulator_bulk_free(int num_consumers, struct regulator_bulk_data *consumers);

/**
 * @brief 判断该稳压器是否允许调压（声明）
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @return 声明约定正数表示可以调压，零或负错误码表示不行
 */
int      regulator_can_change_voltage(struct regulator *regulator);
/**
 * @brief 查询稳压器可选的电压档位数（声明）
 * @param[in] regulator 目标句柄
 * @return 声明约定返回档位数或负错误码；退化桩恒返回 0，即没有任何档位
 */
int      regulator_count_voltages(struct regulator *regulator);
/**
 * @brief 把电压档位序号换算为微伏值（声明）
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @param[in] selector  档位序号
 * @return 声明约定返回该档位微伏电压或负错误码
 */
int      regulator_list_voltage(struct regulator *regulator, unsigned selector);
/**
 * @brief 查询是否存在落在给定区间的电压（声明）
 * @details 声明契约正数表示支持；退化桩恒返回 0，即任何区间都不支持。
 * @param[in] regulator 目标句柄
 * @param[in] min_uV    区间下限（微伏）
 * @param[in] max_uV    区间上限（微伏）
 * @return 退化桩恒返回 0
 */
int      regulator_is_supported_voltage(struct regulator *regulator, int min_uV, int max_uV);
/**
 * @brief 取得稳压器线性调压步进（声明）
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @return 声明约定返回线性步进微伏值，无线性步进返回 0
 */
uint32_t regulator_get_linear_step(struct regulator *regulator);
/**
 * @brief 在给定约束区间内设定输出电压（声明）
 * @param[in] regulator 目标句柄
 * @param[in] min_uV    电压下限（微伏）
 * @param[in] max_uV    电压上限（微伏）
 * @return 声明约定成功返回 0；退化桩恒返回 0 且不写任何硬件
 */
int      regulator_set_voltage(struct regulator *regulator, int min_uV, int max_uV);
/**
 * @brief 估算电压爬升所需时间（声明）
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @param[in] old_uV    当前电压（微伏）
 * @param[in] new_uV    目标电压（微伏）
 * @return 声明约定返回爬升时间（微秒）或负错误码
 */
int      regulator_set_voltage_time(struct regulator *regulator, int old_uV, int new_uV);
/**
 * @brief 读取稳压器当前输出电压（声明）
 * @details 声明契约返回微伏电压或负错误码。
 * @note 退化桩返回负 EINVAL，而 regulator_get 桩体内的旧注释写到调用方需应对
 *       "regulator_get_voltage() 返回 0"的情况，两者不一致。属代码现状，
 *       本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @return 退化桩恒返回负 EINVAL
 */
int      regulator_get_voltage(struct regulator *regulator);
/**
 * @brief 按当前约束重新下发电压（声明）
 * @note 退化桩分支没有为它提供同名内联桩，关闭宏 CONFIG_REGULATOR 后
 *       引用它的代码无法编译。属代码现状，本批仅登记不改。
 * @param[in] regulator 目标句柄
 * @return 声明约定成功返回 0、失败返回负错误码
 */
int      regulator_sync_voltage(struct regulator *regulator);
/**
 * @brief 在给定区间内设定输出电流上限（声明）
 * @param[in] regulator 目标句柄
 * @param[in] min_uA    电流下限（微安）
 * @param[in] max_uA    电流上限（微安）
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int      regulator_set_current_limit(struct regulator *regulator, int min_uA, int max_uA);
/**
 * @brief 读取当前输出电流上限（声明）
 * @param[in] regulator 目标句柄
 * @return 声明约定返回微安值或负错误码；退化桩恒返回 0
 */
int      regulator_get_current_limit(struct regulator *regulator);

/**
 * @brief 设定稳压器工作模式（声明）
 * @details mode 取本文件 REGULATOR_MODE_ 系列掩码之一。
 * @param[in] regulator 目标句柄
 * @param[in] mode      目标模式掩码
 * @return 声明约定成功返回 0；退化桩恒返回 0 且不记录模式
 */
int      regulator_set_mode(struct regulator *regulator, uint32_t mode);
/**
 * @brief 读取稳压器当前工作模式（声明）
 * @param[in] regulator 目标句柄
 * @return 声明约定返回当前模式掩码；退化桩恒返回 REGULATOR_MODE_NORMAL
 */
uint32_t regulator_get_mode(struct regulator *regulator);
/**
 * @brief 按负载电流挑选最省的工作模式（声明）
 * @details 声明契约返回被选中的模式掩码而非 0 或负错误码；退化桩忽略负载、
 *          恒返回 REGULATOR_MODE_NORMAL，即把返回值当 0 判成功的写法在
 *          两种分支下含义不同。
 * @param[in] regulator 目标句柄
 * @param[in] load_uA   预期负载电流（微安）
 * @return 声明约定返回选中的模式；退化桩恒返回 REGULATOR_MODE_NORMAL
 */
int      regulator_set_optimum_mode(struct regulator *regulator, int load_uA);

/**
 * @brief 允许或禁止稳压器旁路（声明）
 * @param[in] regulator 目标句柄
 * @param[in] allow     真表示允许旁路
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int regulator_allow_bypass(struct regulator *regulator, bool allow);

/* regulator notifier block */
/**
 * @brief 把通知块挂到稳压器事件链（声明）
 * @details 声明契约：通知块由调用方提供并保活，注销须成对调用
 *          regulator_unregister_notifier()。退化桩不登记 nb，事件也不会来。
 * @param[in] regulator 目标句柄
 * @param[in] nb        调用方持有的通知块
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int regulator_register_notifier(struct regulator *regulator, struct notifier_block *nb);
/**
 * @brief 从稳压器事件链摘除通知块（声明）
 * @param[in] regulator 目标句柄
 * @param[in] nb        之前登记的通知块
 * @return 声明约定成功返回 0；退化桩恒返回 0
 */
int regulator_unregister_notifier(struct regulator *regulator, struct notifier_block *nb);

/* driver data - core doesn't touch */
/**
 * @brief 读取挂在稳压器上的驱动私有数据（声明）
 * @details 稳压器核心不触碰该数据。退化桩恒返回空指针。
 * @param[in] regulator 目标句柄
 * @return 之前 regulator_set_drvdata() 存入的指针；退化桩恒返回空
 */
void *regulator_get_drvdata(struct regulator *regulator);
/**
 * @brief 把驱动私有数据挂到稳压器上（声明）
 * @details 与 regulator_get_drvdata() 成对。退化桩是空函数体，数据被直接丢弃。
 * @param[in] regulator 目标句柄
 * @param[in] data      任意私有数据指针
 */
void  regulator_set_drvdata(struct regulator *regulator, void *data);

#else

/*
 * Make sure client drivers will still build on systems with no software
 * controllable voltage or current regulators.
 */
/**
 * @brief regulator_get 的退化桩：直接返回空指针
 * @details 宏 CONFIG_REGULATOR 关闭时的实际编译产物：不建立任何消费者关系，
 *          两个参数都未被使用，也没有需要归还的资源。桩体内保留的旧注释
 *          提醒调用方只应把返回值用于判错，并跳过全部稳压器接口调用。
 * @param[in] dev 消费者设备，桩内未使用
 * @param[in] id  供给名称，桩内未使用
 * @return 恒返回空指针
 */
static inline struct regulator *__must_check regulator_get(struct device *dev, const char *id)
{
    /* Nothing except the stubbed out regulator API should be
     * looking at the value except to check if it is an error
     * value. Drivers are free to handle NULL specifically by
     * skipping all regulator API calls, but they don't have to.
     * Drivers which don't, should make sure they properly handle
     * corner cases of the API, such as regulator_get_voltage()
     * returning 0.
     */
    return NULL;
}

/**
 * @brief devm_regulator_get 的退化桩：返回空指针
 * @details 不向设备登记任何资源记录，因此也不存在卸载时自动释放一说。
 * @param[in] dev 消费者设备，桩内未使用
 * @param[in] id  供给名称，桩内未使用
 * @return 恒返回空指针
 */
static inline struct regulator *__must_check devm_regulator_get(struct device *dev, const char *id)
{
    return NULL;
}

/**
 * @brief regulator_get_exclusive 的退化桩：返回空指针
 * @param[in] dev 消费者设备，桩内未使用
 * @param[in] id  供给名称，桩内未使用
 * @return 恒返回空指针
 */
static inline struct regulator *__must_check regulator_get_exclusive(struct device *dev, const char *id)
{
    return NULL;
}

/**
 * @brief regulator_get_optional 的退化桩：返回空指针
 * @details 可选供给缺失的语义在这里退化为"恒无供给"。
 * @param[in] dev 消费者设备，桩内未使用
 * @param[in] id  供给名称，桩内未使用
 * @return 恒返回空指针
 */
static inline struct regulator *__must_check regulator_get_optional(struct device *dev, const char *id)
{
    return NULL;
}

/**
 * @brief devm_regulator_get_optional 的退化桩：返回空指针
 * @param[in] dev 消费者设备，桩内未使用
 * @param[in] id  供给名称，桩内未使用
 * @return 恒返回空指针
 */
static inline struct regulator *__must_check devm_regulator_get_optional(struct device *dev, const char *id)
{
    return NULL;
}

/**
 * @brief regulator_put 的退化桩：空函数体
 * @details 桩分支的 get 系列什么都没分配，这里也就无需归还任何东西。
 * @param[in] regulator 句柄，桩内未使用
 */
static inline void regulator_put(struct regulator *regulator) {}

/**
 * @brief devm_regulator_put 的退化桩：空函数体
 * @param[in] regulator 句柄，桩内未使用
 */
static inline void devm_regulator_put(struct regulator *regulator) {}

/**
 * @brief regulator_enable 的退化桩：恒返回 0
 * @details 不做任何硬件操作，调用方会误以为输出已使能。
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_enable(struct regulator *regulator)
{
    return 0;
}

/**
 * @brief regulator_disable 的退化桩：恒返回 0
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_disable(struct regulator *regulator)
{
    return 0;
}

/**
 * @brief regulator_force_disable 的退化桩：恒返回 0
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_force_disable(struct regulator *regulator)
{
    return 0;
}

/**
 * @brief regulator_disable_deferred 的退化桩：恒返回 0
 * @details 不会排队任何延迟工作，毫秒数被忽略。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] ms        延迟毫秒数，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_disable_deferred(struct regulator *regulator, int ms)
{
    return 0;
}

/**
 * @brief regulator_is_enabled 的退化桩：恒返回 1
 * @details 与 Linux 原版的返回 0 不同，本桩把电源恒视为已使能。
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 1
 */
static inline int regulator_is_enabled(struct regulator *regulator)
{
    return 1;
}

/**
 * @brief regulator_bulk_get 的退化桩：恒返回 0
 * @details 既不读取 supply 名称也不回填 consumer 字段，数组内容原样保留；
 *          后续对数组里句柄的调用同样落到各自的桩上。
 * @param[in]     dev           设备，桩内未使用
 * @param[in]     num_consumers 数组元素个数，桩内未使用
 * @param[in,out] consumers     批量供给数组，桩内未触碰
 * @return 恒返回 0
 */
static inline int regulator_bulk_get(struct device *dev, int num_consumers, struct regulator_bulk_data *consumers)
{
    return 0;
}

/**
 * @brief devm_regulator_bulk_get 的退化桩：恒返回 0
 * @details 不向设备登记资源，数组也不被回填。
 * @param[in]     dev           设备，桩内未使用
 * @param[in]     num_consumers 数组元素个数，桩内未使用
 * @param[in,out] consumers     批量供给数组，桩内未触碰
 * @return 恒返回 0
 */
static inline int devm_regulator_bulk_get(struct device *dev, int num_consumers, struct regulator_bulk_data *consumers)
{
    return 0;
}

/**
 * @brief regulator_bulk_enable 的退化桩：恒返回 0
 * @param[in] num_consumers 数组元素个数，桩内未使用
 * @param[in] consumers     批量供给数组，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_bulk_enable(int num_consumers, struct regulator_bulk_data *consumers)
{
    return 0;
}

/**
 * @brief regulator_bulk_disable 的退化桩：恒返回 0
 * @param[in] num_consumers 数组元素个数，桩内未使用
 * @param[in] consumers     批量供给数组，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_bulk_disable(int num_consumers, struct regulator_bulk_data *consumers)
{
    return 0;
}

/**
 * @brief regulator_bulk_force_disable 的退化桩：恒返回 0
 * @param[in] num_consumers 数组元素个数，桩内未使用
 * @param[in] consumers     批量供给数组，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_bulk_force_disable(int num_consumers, struct regulator_bulk_data *consumers)
{
    return 0;
}

/**
 * @brief regulator_bulk_free 的退化桩：空函数体
 * @details 数组与其中字段都不被修改或释放。
 * @param[in] num_consumers 数组元素个数，桩内未使用
 * @param[in] consumers     批量供给数组，桩内未使用
 */
static inline void regulator_bulk_free(int num_consumers, struct regulator_bulk_data *consumers) {}

/**
 * @brief regulator_set_voltage 的退化桩：恒返回 0
 * @details 约束区间被忽略，等于把调压请求静默吞掉。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] min_uV    下限微伏，桩内未使用
 * @param[in] max_uV    上限微伏，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_set_voltage(struct regulator *regulator, int min_uV, int max_uV)
{
    return 0;
}

/**
 * @brief regulator_get_voltage 的退化桩：恒返回负 EINVAL
 * @details 以负错误码表达"读不到电压"，调用方不能把返回值当微伏电压用。
 * @note 与 regulator_get 桩体内注释所述"返回 0"的边界约定不一致。
 *       属代码现状，本批仅登记不改。
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回负 EINVAL
 */
static inline int regulator_get_voltage(struct regulator *regulator)
{
    return -EINVAL;
}

/**
 * @brief regulator_is_supported_voltage 的退化桩：恒返回 0
 * @details 即任何电压区间都被判定为不支持。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] min_uV    下限微伏，桩内未使用
 * @param[in] max_uV    上限微伏，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_is_supported_voltage(struct regulator *regulator, int min_uV, int max_uV)
{
    return 0;
}

/**
 * @brief regulator_set_current_limit 的退化桩：恒返回 0
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] min_uA    下限微安，桩内未使用
 * @param[in] max_uA    上限微安，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_set_current_limit(struct regulator *regulator, int min_uA, int max_uA)
{
    return 0;
}

/**
 * @brief regulator_get_current_limit 的退化桩：恒返回 0
 * @details 返回 0 微安而非错误码，调用方无法区分"限流为零"与"没有稳压器"。
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_get_current_limit(struct regulator *regulator)
{
    return 0;
}

/**
 * @brief regulator_set_mode 的退化桩：恒返回 0
 * @details 目标模式不被记录。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] mode      目标模式掩码，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_set_mode(struct regulator *regulator, uint32_t mode)
{
    return 0;
}

/**
 * @brief regulator_get_mode 的退化桩：恒返回 NORMAL 模式
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 REGULATOR_MODE_NORMAL 掩码
 */
static inline uint32_t regulator_get_mode(struct regulator *regulator)
{
    return REGULATOR_MODE_NORMAL;
}

/**
 * @brief regulator_set_optimum_mode 的退化桩：恒返回 NORMAL 模式
 * @details 返回值语义是模式掩码（非零），按其是否为零判断成败的写法会出错。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] load_uA   负载电流微安，桩内未使用
 * @return 恒返回 REGULATOR_MODE_NORMAL
 */
static inline int regulator_set_optimum_mode(struct regulator *regulator, int load_uA)
{
    return REGULATOR_MODE_NORMAL;
}

/**
 * @brief regulator_allow_bypass 的退化桩：恒返回 0
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] allow     是否允许旁路，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_allow_bypass(struct regulator *regulator, bool allow)
{
    return 0;
}

/**
 * @brief regulator_register_notifier 的退化桩：恒返回 0
 * @details 通知块不会挂到任何事件链，之后也不会收到回调。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] nb        调用方的通知块，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_register_notifier(struct regulator *regulator, struct notifier_block *nb)
{
    return 0;
}

/**
 * @brief regulator_unregister_notifier 的退化桩：恒返回 0
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] nb        通知块，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_unregister_notifier(struct regulator *regulator, struct notifier_block *nb)
{
    return 0;
}

/**
 * @brief regulator_get_drvdata 的退化桩：恒返回空指针
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回空指针
 */
static inline void *regulator_get_drvdata(struct regulator *regulator)
{
    return NULL;
}

/**
 * @brief regulator_set_drvdata 的退化桩：空函数体
 * @details 数据指针被直接丢弃，随后 regulator_get_drvdata 桩仍返回空，
 *          存取这一对在本分支下不对称。
 * @param[in] regulator 句柄，桩内未使用
 * @param[in] data      私有数据指针，桩内未使用
 */
static inline void regulator_set_drvdata(struct regulator *regulator, void *data) {}

/**
 * @brief regulator_count_voltages 的退化桩：恒返回 0
 * @details 即不存在任何电压档位。
 * @param[in] regulator 句柄，桩内未使用
 * @return 恒返回 0
 */
static inline int regulator_count_voltages(struct regulator *regulator)
{
    return 0;
}
#endif

/**
 * @brief 带容差地设置电压的公共内联封装
 * @details 先用"下限为 new_uV、上限为 new_uV 加 tol_uV"的非对称窗口调
 *          regulator_set_voltage()；返回值不为 0 时再以对称窗口
 *          （下限减 tol_uV、上限加 tol_uV）重试一次并返回重试结果。
 *          宏 CONFIG_REGULATOR 关闭时底层桩恒返回 0，因此总走首个窗口、
 *          返回 0。
 * @param[in] regulator 目标句柄
 * @param[in] new_uV    目标电压（微伏）
 * @param[in] tol_uV    容差（微伏），首次尝试只放宽上限
 * @return 首次尝试成功返回 0，否则返回对称窗口重试的结果
 */
static inline int regulator_set_voltage_tol(struct regulator *regulator, int new_uV, int tol_uV)
{
    if (regulator_set_voltage(regulator, new_uV, new_uV + tol_uV) == 0) {
        return 0;
    } else {
        return regulator_set_voltage(regulator, new_uV - tol_uV, new_uV + tol_uV);
    }
}

/**
 * @brief 以对称容差窗口查询电压是否支持的公共内联封装
 * @details 把目标电压加减 tol_uV 后原样转发 regulator_is_supported_voltage()。
 *          宏 CONFIG_REGULATOR 关闭时该桩恒返回 0，即任何电压都判为不支持。
 * @param[in] regulator 目标句柄
 * @param[in] target_uV 目标电压（微伏）
 * @param[in] tol_uV    上下对称容差（微伏）
 * @return 透传被转接接口的返回值；退化桩分支恒返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int regulator_is_supported_voltage_tol(struct regulator *regulator, int target_uV, int tol_uV)
{
    return regulator_is_supported_voltage(regulator, target_uV - tol_uV, target_uV + tol_uV);
}

#endif
