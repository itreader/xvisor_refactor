/**
 * @file drivers/pinctrl/pinmux.h
 * @brief 中文简要说明
 */
/*
 * Internal interface between the core pin control system and the
 * pinmux portions
 *
 * Copyright (C) 2011 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * Based on bits of regulator core, gpio core and clk core
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * License terms: GNU General Public License (GPL) version 2
 */

/**
 * @file pinmux.h
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pinctrl 核心与 pinmux 部分之间的内部接口
 *
 * @details 本头文件只被 `drivers/pinctrl/` 内部包含，不是对外 uapi。它按三个
 *          配置开关分成 `#ifdef`/`#else` 两套面孔：`CONFIG_PINMUX` 打开时给出
 *          `pinmux_check_ops()`、`pinmux_validate_map()`、`pinmux_request_gpio()`、
 *          `pinmux_free_gpio()`、`pinmux_gpio_direction()`、`pinmux_map_to_setting()`、
 *          `pinmux_free_setting()`、`pinmux_enable_setting()`、
 *          `pinmux_disable_setting()` 九个真实原型（实现在 `pinmux.c`），关闭时给出
 *          同名 `static inline` 桩，整数版一律返回 0（成功）、void 版一律空体，
 *          使未启用 pinmux 的板子也能编译同一份核心代码；
 *          `CONFIG_PINMUX` 与 `CONFIG_DEBUG_FS` 同时打开时给出 debugfs 的
 *          `pinmux_show_map()`/`pinmux_show_setting()`/
 *          `pinmux_init_device_debugfs()` 三个原型，否则同样降级成空桩；
 *          `CONFIG_GENERIC_PINMUX_FUNCTIONS` 打开时定义通用功能描述符
 *          `struct function_desc` 并给出 generic 功能表的增删查改与
 *          `pinmux_generic_free_functions()`，关闭时只留一个空的释放桩。
 *          本文件没有包含保护宏，靠"只被 pinctrl 内部包含"避免重复展开；
 *          整数桩返回值 0 在 pinctrl 语义里等价于成功，不代表硬件真的做过配置。
 */

#ifdef CONFIG_PINMUX

/** @brief 校验本 pin controller 的 pinmux 回调是否齐备（实现在 `pinmux.c`） */
int pinmux_check_ops(pinctrl_device_t *pctldev);

/** @brief 校验映射表第 `i` 项是否是合法的 MUX_GROUP 条目（实现在 `pinmux.c`） */
int pinmux_validate_map(const struct pinctrl_map *map, int i);

/** @brief 把 `pin` 申请为 GPIO 功能，并登记 `gpio` 编号所属的范围（实现在 `pinmux.c`） */
int  pinmux_request_gpio(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, unsigned gpio);

/** @brief 释放此前按 GPIO 用途申请走的 `pin`（实现在 `pinmux.c`） */
void pinmux_free_gpio(pinctrl_device_t *pctldev, unsigned pin, struct pinctrl_gpio_range *range);

/** @brief 请求把 `pin` 的 mux 切到输入（`input` 为真）或输出方向（实现在 `pinmux.c`） */
int pinmux_gpio_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, bool input);

/** @brief 把一条 MUX_GROUP 映射展开成一个 `pinctrl_setting`（实现在 `pinmux.c`） */
int  pinmux_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting);

/** @brief 释放 `pinmux_map_to_setting()` 为设置项动态申请的分组名内存（实现在 `pinmux.c`） */
void pinmux_free_setting(const struct pinctrl_setting *setting);

/** @brief 把单个 mux 设置写入硬件，并递增/记录被占用引脚（实现在 `pinmux.c`） */
int  pinmux_enable_setting(const struct pinctrl_setting *setting);

/** @brief 关闭单个 mux 设置，递减引脚占用计数并归还引脚所有权（实现在 `pinmux.c`） */
void pinmux_disable_setting(const struct pinctrl_setting *setting);

#else

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：回调校验恒通过
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @return 恒返回 0（视为校验通过）
 */
static inline int pinmux_check_ops(pinctrl_device_t *pctldev)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：映射表校验恒通过
 *
 * @param[in] map 映射表首地址，本桩不使用
 * @param[in] i   待校验条目下标，本桩不使用
 * @return 恒返回 0（视为条目合法）
 */
static inline int pinmux_validate_map(const struct pinctrl_map *map, int i)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：GPIO 申请直接成功
 *
 * @details 没有 pinmux 层时，引脚不需要切换功能即可交给 GPIO 使用，因此桩只要
 *          返回成功即可让 `gpiolib` 继续走后面的方向与配置流程。
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @param[in] range   命中该引脚的 GPIO 范围，本桩不使用
 * @param[in] pin     引脚在 pinctrl 中的编号，本桩不使用
 * @param[in] gpio    对应的 GPIO 编号，本桩不使用
 * @return 恒返回 0（申请成功）
 */
static inline int pinmux_request_gpio(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, unsigned gpio)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：释放 GPIO 申请不做任何事
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @param[in] pin     引脚编号，本桩不使用
 * @param[in] range   该引脚所属的 GPIO 范围，本桩不使用
 */
static inline void pinmux_free_gpio(pinctrl_device_t *pctldev, unsigned pin, struct pinctrl_gpio_range *range) {}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：方向切换恒成功
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @param[in] range   该引脚所属的 GPIO 范围，本桩不使用
 * @param[in] pin     引脚编号，本桩不使用
 * @param[in] input   为真表示请求输入方向，本桩不使用
 * @return 恒返回 0（视为方向设置成功）
 */
static inline int pinmux_gpio_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned pin, bool input)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：映射展开恒成功但不填充设置项
 *
 * @param[in]     map     待展开的映射条目
 * @param[in,out] setting 输出用的设置项；本桩不写入，调用方拿到的内容保持原状
 * @return 恒返回 0
 */
static inline int pinmux_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：设置项释放不做任何事
 *
 * @param[in] setting 待释放的设置项，本桩不使用
 */
static inline void pinmux_free_setting(const struct pinctrl_setting *setting) {}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：启用 mux 设置恒成功
 *
 * @param[in] setting 待写入硬件的 mux 设置，本桩不使用
 * @return 恒返回 0（视为已生效）
 */
static inline int pinmux_enable_setting(const struct pinctrl_setting *setting)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINMUX` 时的空实现：禁用 mux 设置不做任何事
 *
 * @param[in] setting 待关闭的 mux 设置，本桩不使用
 */
static inline void pinmux_disable_setting(const struct pinctrl_setting *setting) {}

#endif

#if defined(CONFIG_PINMUX) && defined(CONFIG_DEBUG_FS)

/** @brief 在 debugfs 里输出一条映射表的内容（实现在 `pinmux.c`） */
void pinmux_show_map(struct seq_file *s, const struct pinctrl_map *map);

/** @brief 在 debugfs 里输出一个设置项的内容（实现在 `pinmux.c`） */
void pinmux_show_setting(struct seq_file *s, const struct pinctrl_setting *setting);

/** @brief 在本设备的 debugfs 目录下建立 pinmux 相关节点（实现在 `pinmux.c`） */
void pinmux_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev);

#else

/**
 * @brief 无 debugfs 或无 pinmux 时的空实现：不输出映射表
 *
 * @param[in] s   序列化的 seq_file 输出目标，本桩不使用
 * @param[in] map 映射条目，本桩不使用
 */
static inline void pinmux_show_map(struct seq_file *s, const struct pinctrl_map *map) {}

/**
 * @brief 无 debugfs 或无 pinmux 时的空实现：不输出设置项
 *
 * @param[in] s       序列化的 seq_file 输出目标，本桩不使用
 * @param[in] setting 设置项，本桩不使用
 */
static inline void pinmux_show_setting(struct seq_file *s, const struct pinctrl_setting *setting) {}

/**
 * @brief 无 debugfs 或无 pinmux 时的空实现：不创建任何调试节点
 *
 * @param[in] devroot 本设备的 debugfs 根目录，本桩不使用
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 */
static inline void pinmux_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev) {}

#endif

#ifdef CONFIG_GENERIC_PINMUX_FUNCTIONS

/**
 * @brief 通用（generic）pinmux 功能描述符
 *
 * @details pinctrl 核心在 `pinmux.c` 的 generic 分支里按 `name` 建 radix tree，
 *          `group_names` 指向该功能可用的分组名数组，`num_group_names` 给出数组
 *          长度，`data` 留给驱动私有，核心从不读写。
 */
struct function_desc {
    const char  *name;           /**< 功能名，用于映射表与 debugfs 查找 */
    const char **group_names;    /**< 该功能可用的 pin 分组名数组 */
    int          num_group_names; /**< `group_names` 的元素个数 */
    void        *data;           /**< 驱动私有数据，pinctrl 核心不使用 */
};

/** @brief 返回本设备已注册的 generic 功能个数（实现在 `pinmux.c`） */
int pinmux_generic_get_function_count(pinctrl_device_t *pctldev);

/** @brief 按功能序号取 generic 功能名（实现在 `pinmux.c`） */
const char *pinmux_generic_get_function_name(pinctrl_device_t *pctldev, uint32_t selector);

/** @brief 按功能序号取该功能可用的分组名数组及其长度（实现在 `pinmux.c`） */
int pinmux_generic_get_function_groups(pinctrl_device_t *pctldev, uint32_t selector, const char *const **groups, unsigned *const num_groups);

/** @brief 按功能序号取 generic 功能描述符本体（实现在 `pinmux.c`） */
struct function_desc *pinmux_generic_get_function(pinctrl_device_t *pctldev, uint32_t selector);

/** @brief 注册一个 generic 功能，把分组名逐个复制进描述符（实现在 `pinmux.c`） */
int pinmux_generic_add_function(pinctrl_device_t *pctldev, const char *name, const char **groups, unsigned const num_groups, void *data);

/** @brief 按功能序号移除一个 generic 功能并释放其内存（实现在 `pinmux.c`） */
int pinmux_generic_remove_function(pinctrl_device_t *pctldev, uint32_t selector);

/**
 * @brief 移除最后注册的那个 generic 功能
 *
 * @details 供驱动在探测失败回退时使用：按 `num_functions - 1` 取序号转调
 *          `pinmux_generic_remove_function()`。若当前一个功能都没有，
 *          `num_functions` 为 0，传入的序号会下溢成极大值而由被调方判定失败。
 *
 * @param[in] pctldev 目标 pin controller 设备
 * @return 透传 `pinmux_generic_remove_function()` 的返回值
 *
 * @note 未判 `num_functions` 是否为 0，空表时传给被调方的下标是无符号回绕值。
 *       属代码现状，本批仅登记不改。
 */
static inline int pinmux_generic_remove_last_function(pinctrl_device_t *pctldev)
{
    return pinmux_generic_remove_function(pctldev, pctldev->num_functions - 1);
}

/** @brief 释放本设备所有 generic 功能及其占用的内存（实现在 `pinmux.c`） */
void pinmux_generic_free_functions(pinctrl_device_t *pctldev);

#else

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline void pinmux_generic_free_functions(pinctrl_device_t *pctldev) {}

#endif /* CONFIG_GENERIC_PINMUX_FUNCTIONS */
