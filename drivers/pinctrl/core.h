/**
 * @file drivers/pinctrl/core.h
 * @brief 中文简要说明
 */
/*
 * Core private header for the pin control subsystem
 *
 * Copyright (C) 2011 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * License terms: GNU General Public License (GPL) version 2
 */

/**
 * @file core.h
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pinctrl 子系统的内部私有头：核心数据结构与跨文件内部接口
 *
 * @details 本头文件被 `drivers/pinctrl/` 下的 `core.c`、`pinmux.c`、`pinconf.c`、
 *          `devicetree.c`、`pinctrl-utils.c` 及各具体控制器驱动共享，声明的内容
 *          都不对外暴露。数据侧定义 pinctrl 的五级模型：`pinctrl_device`
 *          （一个 pin controller 实例，内含引脚/分组/功能三棵基数树与一把互斥锁）、
 *          `pinctrl`（某设备调用 `pinctrl_get()` 得到的句柄，带引用计数）、
 *          `pinctrl_state`（设备的一种引脚状态，如 default、sleep）、
 *          `pinctrl_setting`（状态里的单条 mux 或 config 设置，载荷由联合 `data`
 *          承载）与 `pin_desc`（物理引脚描述符，记录 mux 占用计数、占用者名字与
 *          最近一次生效的 mux 设置）；`pinctrl_maps` 则是映射表链表的载体。
 *          分组与功能两组接口分别受 `CONFIG_GENERIC_PINCTRL_GROUPS` 与
 *          `CONFIG_GENERIC_PINMUX_FUNCTIONS` 控制，函数侧只提供声明，实体在
 *          `core.c`/`pinmux.c`；`pin_desc_get()` 与
 *          `pinctrl_generic_remove_last_group()` 是本头文件内的 `static inline`。
 *          宏 `for_each_maps` 展开成"外层遍历映射块 + 内层遍历块内条目"的双层
 *          `for`，调用方必须自行保证两层各自的分号与花括号成对。
 */

#ifndef __PINCTRL_CORE_H__
#define __PINCTRL_CORE_H__

#include <linux/kref.h>
#include <linux/mutex.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/radix-tree.h>

struct pinctrl_gpio_range;

/**
 * @brief pin controller 的类设备（每 pin controller 一份的核心状态）
 *
 * - node：把本 pin controller 挂进全局 pinctrl 设备链表的节点
 * - desc：初始化本 pin controller 时由驱动提供的描述符
 * - pin_desc_tree：本设备全部引脚描述符（struct pin_desc）存放于此基数树
 * - pin_group_tree：（启用通用分组时）全部 pin 分组存放于此基数树
 * - num_groups：（启用通用分组时）已注册分组个数
 * - pin_function_tree：（启用通用功能时）全部功能存放于此基数树
 * - num_functions：（启用通用功能时）已注册功能个数
 * - gpio_ranges：本 pin controller 负责的 GPIO 范围链表，运行时追加
 * - dev：本 pin controller 对应的 device 对象
 * - owner：提供该 pin controller 的模块，用于引用计数
 * - driver_data：注册进 pinctrl 子系统的驱动私有数据
 * - p：本设备调用 pinctrl_get() 得到的句柄
 * - hog_default：本设备占用（hog）引脚时使用的 default 状态
 * - hog_sleep：本设备占用（hog）引脚时使用的 sleep 状态
 * - mutex：执行任何与本 pin controller 相关的动作前都要持有的互斥锁
 * - device_root：本设备在 debugfs 下的根目录
 */
struct pinctrl_device {
    list_head_t            node;
    struct pinctrl_desc   *desc;
    struct radix_tree_root pin_desc_tree;
#ifdef CONFIG_GENERIC_PINCTRL_GROUPS
    struct radix_tree_root pin_group_tree;
    uint32_t               num_groups;
#endif
#ifdef CONFIG_GENERIC_PINMUX_FUNCTIONS
    struct radix_tree_root pin_function_tree;
    uint32_t               num_functions;
#endif
    list_head_t           gpio_ranges;
    struct device        *dev;
    struct module        *owner;
    void                 *driver_data;
    struct pinctrl       *p;
    struct pinctrl_state *hog_default;
    struct pinctrl_state *hog_sleep;
    struct mutex          mutex;
#ifdef CONFIG_DEBUG_FS
    struct dentry *device_root;
#endif
};

// typedef struct pinctrl_device pinctrl_device_t;

/**
 * @brief 每设备的 pinctrl 状态持有者（pinctrl_get() 的返回）
 *
 * - node：挂进全局 pinctrl 链表所用的节点
 * - dev：使用本句柄的设备
 * - states：本设备可用的 pinctrl 状态链表
 * - state：当前生效的状态
 * - dt_maps：本设备由设备树动态解析出来的映射块链表（可为空）
 * - users：句柄引用计数（kref）
 */
struct pinctrl {
    list_head_t           node;
    struct device        *dev;
    list_head_t           states;
    struct pinctrl_state *state;
    list_head_t           dt_maps;
    struct kref           users;
};

/**
 * @brief 设备的一个 pinctrl 状态
 *
 * - node：挂进 struct pinctrl 的 states 链表的节点
 * - name：状态名，对应设备树里的 pinctrl-N 属性取值
 * - settings：本状态包含的设置项链表
 */
struct pinctrl_state {
    list_head_t node;
    const char *name;
    list_head_t settings;
};

/**
 * @brief MAP_TYPE_MUX_GROUP 类型设置项的载荷
 *
 * - group：要写入硬件的分组序号
 * - func：要写入硬件的功能序号
 */
struct pinctrl_setting_mux {
    unsigned group;
    unsigned func;
};

/**
 * @brief MAP_TYPE_CONFIGS_ 系列类型设置项的载荷*
 *
 * - group_or_pin：要配置的对象——分组序号或引脚编号
 * - configs：指向待写入硬件的配置参数/取值数组；编码格式与含义由各
 *  pin controller 自行定义
 * - num_configs：configs 数组的元素个数
 */
struct pinctrl_setting_configs {
    unsigned  group_or_pin;
    uint64_t *configs;
    unsigned  num_configs;
};

/**
 * @brief 单个 mux 或 config 设置项
 *
 * - node：挂进 struct pinctrl_state 的 settings 链表的节点
 * - type：设置项类型（取自 pinctrl_map_type）
 * - pctldev：负责执行本设置项的 pin controller；DUMMY 状态不使用该字段
 * - dev_name：使用本状态的设备名，用于跨设备查找 pctldev
 * - data：随 type 变化的载荷联合，取 mux 或 configs
 */
struct pinctrl_setting {
    list_head_t           node;
    enum pinctrl_map_type type;
    pinctrl_device_t     *pctldev;
    const char           *dev_name;

    union {
        struct pinctrl_setting_mux     mux;
        struct pinctrl_setting_configs configs;
    } data;
};

/**
 * @brief 每个物理引脚的描述符
 *
 * - pctldev：该引脚所属的 pin controller
 * - name：引脚名，通常取自数据手册上的 pin/pad 名称
 * - dynamic_name：name 是否为动态分配（释放时需要一并 free）
 * - drv_data：驱动的每引脚私有数据，pinctrl 核心不读写
 * - mux_usecount：为 0 表示引脚未被占用、owner 应为 NULL；非 0 表示已被
 *  owner 所指设备占用。之所以用整数而非布尔，是因为 pinctrl_get() 可能展开
 *  多条引用同一分组或引脚的映射条目，每命中一次都要让该计数加一
 * - mux_owner：调用 pinctrl_get() 占用该引脚的设备名
 * - mux_setting：该引脚最近一次生效的 mux 设置（若有）
 * - gpio_owner：若该引脚被 pinctrl_gpio_request() 申请走，这里记录申请方
 *  的 GPIO 名称
 */
struct pin_desc {
    pinctrl_device_t *pctldev;
    const char       *name;
    bool              dynamic_name;
    void             *drv_data;
    /* These fields only added when supporting pinmux drivers */
#ifdef CONFIG_PINMUX
    unsigned                          mux_usecount;
    const char                       *mux_owner;
    const struct pinctrl_setting_mux *mux_setting;
    const char                       *gpio_owner;
#endif
};

/**
 * @brief 映射表链表的一项，承载一段映射表条目
 *
 * - node：挂进全局 pinctrl_maps 链表的节点
 * - maps：本段映射表条目数组的首地址
 * - num_maps：maps 数组的元素个数
 */
struct pinctrl_maps {
    list_head_t               node;
    const struct pinctrl_map *maps;
    unsigned                  num_maps;
};

#ifdef CONFIG_GENERIC_PINCTRL_GROUPS

/**
 * @brief 通用（generic）pin 分组描述符
 *
 * - name：分组名
 * - pins：属于该分组的引脚编号数组
 * - num_pins：分组内引脚个数
 * - data：驱动私有数据，pinctrl 核心不使用
 */
struct group_desc {
    const char *name;
    int        *pins;
    int         num_pins;
    void       *data;
};

int pinctrl_generic_get_group_count(pinctrl_device_t *pctldev);

const char *pinctrl_generic_get_group_name(pinctrl_device_t *pctldev, uint32_t group_selector);

int pinctrl_generic_get_group_pins(pinctrl_device_t *pctldev, uint32_t group_selector, const uint32_t **pins, uint32_t *npins);

struct group_desc *pinctrl_generic_get_group(pinctrl_device_t *pctldev, uint32_t group_selector);

int pinctrl_generic_add_group(pinctrl_device_t *pctldev, const char *name, int *gpins, int ngpins, void *data);

int pinctrl_generic_remove_group(pinctrl_device_t *pctldev, uint32_t group_selector);

/**
 * @brief 移除最后注册的那个 pin 分组
 *
 * @details 供驱动在探测失败回退时使用：按 `num_groups - 1` 取序号转调
 *          `pinctrl_generic_remove_group()`。若当前一个分组都没有，
 *          `num_groups` 为 0，传给被调方的下标会下溢成极大值而由其判定失败。
 *
 * @param[in] pctldev 目标 pin controller 设备
 * @return 透传 `pinctrl_generic_remove_group()` 的返回值
 *
 * @note 未判 `num_groups` 是否为 0，空表时传给被调方的下标是无符号回绕值。
 *       属代码现状，本批仅登记不改。
 */
static inline int pinctrl_generic_remove_last_group(pinctrl_device_t *pctldev)
{
    return pinctrl_generic_remove_group(pctldev, pctldev->num_groups - 1);
}

#endif /* CONFIG_GENERIC_PINCTRL_GROUPS */

pinctrl_device_t *get_pinctrl_dev_from_devname(const char *dev_name);
pinctrl_device_t *get_pinctrl_dev_from_of_node(struct device_node *np);
int               pin_get_from_name(pinctrl_device_t *pctldev, const char *name);
const char       *pin_get_name(pinctrl_device_t *pctldev, const unsigned pin);
int               pinctrl_get_group_selector(pinctrl_device_t *pctldev, const char *pin_group);

/**
 * @brief 按引脚编号取该 pin controller 的引脚描述符
 *
 * @details 直接在本设备的 `pin_desc_tree` 基数树里查 `pin`，是 pinctrl 内部
 *          由编号定位 `struct pin_desc` 的唯一途径；调用方需已持有
 *          `pctldev->mutex` 或保证引脚表在此期间不会变动。
 *
 * @param[in] pctldev 目标 pin controller 设备
 * @param[in] pin     引脚在 pinctrl 中的编号
 * @return 命中时返回该引脚的 `struct pin_desc`；编号未注册时返回 `NULL`
 */
static inline struct pin_desc */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









pin_desc_get(pinctrl_device_t *pctldev, uint32_t pin)
{
    return radix_tree_lookup(&pctldev->pin_desc_tree, pin);
}

extern struct pinctrl_gpio_range *pinctrl_find_gpio_range_from_pin_nolock(pinctrl_device_t *pctldev, uint32_t pin);

int  pinctrl_register_map(const struct pinctrl_map *maps, unsigned num_maps, bool dup);
void pinctrl_unregister_map(const struct pinctrl_map *map);

extern int pinctrl_force_sleep(pinctrl_device_t *pctldev);
extern int pinctrl_force_default(pinctrl_device_t *pctldev);

extern struct mutex pinctrl_maps_mutex;
extern list_head_t  pinctrl_maps;

#define for_each_maps(_maps_node_, _i_, _map_)                                                                                                       \
    list_for_each_entry(_maps_node_, &pinctrl_maps, node) for (_i_ = 0, _map_ = &_maps_node_->maps[_i_]; _i_ < _maps_node_->num_maps;                \
                                                               _i_++, _map_   = &_maps_node_->maps[_i_])

#endif /* __PINCTRL_CORE_H__ */
