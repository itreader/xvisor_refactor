/**
 * @file drivers/pinctrl/pinconf.h
 * @brief 中文简要说明
 */
/*
 * Internal interface between the core pin control system and the
 * pin config portions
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
 * @file pinconf.h
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pinctrl 核心与 pin config（引脚电气配置）部分之间的内部接口
 *
 * @details 本头文件只被 `drivers/pinctrl/` 内部包含。接口按三个开关分层：
 *          `CONFIG_PINCONF` 打开时给出 `pinconf_check_ops()`、
 *          `pinconf_validate_map()`、`pinconf_map_to_setting()`、
 *          `pinconf_free_setting()`、`pinconf_apply_setting()`、
 *          `pinconf_set_config()` 六个原型（实现在 `pinconf.c`）与
 *          `pin_config_get_for_pin()`、`pin_config_group_get()` 两个调试用途接口；
 *          关闭时给出同名 `static inline` 桩——校验类返回 0（视为通过）、
 *          释放类空体，但 `pinconf_set_config()` 返回 `-ENOTSUPP`，即"未启用
 *          PINCONF 就不可能配置引脚"；`pin_config_get_for_pin()` 与
 *          `pin_config_group_get()` 在关闭分支**没有桩**，按文件内注释的说法是
 *          "只有用 PINCONF 才会需要它们"。随后 `CONFIG_PINCONF` 分支给出 debugfs
 *          的 `pinconf_show_map()`/`pinconf_show_setting()`，并在再叠加
 *          `CONFIG_DEBUG_FS` 时给出 `pinconf_init_device_debugfs()`；
 *          `CONFIG_GENERIC_PINCONF` 与 `CONFIG_DEBUG_FS` 同时打开时给出通用
 *          pin config 的两个 dump 接口，否则给出空体桩；
 *          `CONFIG_GENERIC_PINCONF` 与 `CONFIG_OF` 同时打开时给出
 *          `pinconf_generic_parse_device_tree_config()`，从设备树解析配置数组。
 *          本文件没有包含保护宏，靠"只被 pinctrl 内部包含"避免重复展开。
 */

#ifdef CONFIG_PINCONF

/** @brief 校验本 pin controller 的 pinconfig 回调是否齐备（实现在 `pinconf.c`） */
int  pinconf_check_ops(pinctrl_device_t *pctldev);

/** @brief 校验映射表第 `i` 项是否是合法的 CONFIGS 条目（实现在 `pinconf.c`） */
int  pinconf_validate_map(const struct pinctrl_map *map, int i);

/** @brief 把一条 CONFIGS 映射展开成带配置数组的设置项（实现在 `pinconf.c`） */
int  pinconf_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting);

/** @brief 释放 `pinconf_map_to_setting()` 复制出来的配置数组（实现在 `pinconf.c`） */
void pinconf_free_setting(const struct pinctrl_setting *setting);

/** @brief 把一个配置设置项逐条写入硬件（实现在 `pinconf.c`） */
int  pinconf_apply_setting(const struct pinctrl_setting *setting);

/** @brief 对单个引脚应用一组配置，供 gpio 等子系统直接调用（实现在 `pinconf.c`） */
int pinconf_set_config(pinctrl_device_t *pctldev, unsigned pin, uint64_t *configs, size_t nconfigs);

/*
 * You will only be interested in these if you're using PINCONF
 * so don't supply any stubs for these.
 */
/** @brief 读取单个引脚当前的配置值（实现在 `pinconf.c`；未启用 PINCONF 时**无桩可用**） */
int pin_config_get_for_pin(pinctrl_device_t *pctldev, unsigned pin, uint64_t *config);

/** @brief 读取整个分组当前的配置值（实现在 `pinconf.c`；未启用 PINCONF 时**无桩可用**） */
int pin_config_group_get(const char *dev_name, const char *pin_group, uint64_t *config);

#else

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：回调校验恒通过
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @return 恒返回 0
 */
static inline int pinconf_check_ops(pinctrl_device_t *pctldev)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：映射表校验恒通过
 *
 * @param[in] map 映射表首地址，本桩不使用
 * @param[in] i   待校验条目下标，本桩不使用
 * @return 恒返回 0
 */
static inline int pinconf_validate_map(const struct pinctrl_map *map, int i)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：映射展开恒成功但不填充设置项
 *
 * @param[in]     map     待展开的映射条目
 * @param[in,out] setting 输出用的设置项；本桩不写入
 * @return 恒返回 0
 */
static inline int pinconf_map_to_setting(const struct pinctrl_map *map, struct pinctrl_setting *setting)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：释放配置数组不做任何事
 *
 * @param[in] setting 待释放的设置项，本桩不使用
 */
static inline void pinconf_free_setting(const struct pinctrl_setting *setting) {}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：应用配置恒成功
 *
 * @details 没有 pinconfig 层时引脚保持硬件复位默认值，核心据此认为状态切换完成。
 *
 * @param[in] setting 待写入硬件的配置设置项，本桩不使用
 * @return 恒返回 0
 */
static inline int pinconf_apply_setting(const struct pinctrl_setting *setting)
{
    return 0;
}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的桩：直接报告不支持
 *
 * @param[in] pctldev  目标 pin controller 设备，本桩不使用
 * @param[in] pin      引脚编号，本桩不使用
 * @param[in] configs  配置数组，本桩不使用
 * @param[in] nconfigs 配置数组长度，本桩不使用
 * @return 恒返回 `-ENOTSUPP`（未启用 PINCONF，无法配置引脚）
 */
static inline int pinconf_set_config(pinctrl_device_t *pctldev, unsigned pin, uint64_t *configs, size_t nconfigs)
{
    return -ENOTSUPP;
}

#endif

#if defined(CONFIG_PINCONF)

/** @brief 在 debugfs 里输出一条 CONFIGS 映射的内容（实现在 `pinconf.c`） */
void pinconf_show_map(struct seq_file *s, const struct pinctrl_map *map);

/** @brief 在 debugfs 里输出一个配置设置项的内容（实现在 `pinconf.c`） */
void pinconf_show_setting(struct seq_file *s, const struct pinctrl_setting *setting);
#if defined(CONFIG_DEBUG_FS)
/** @brief 在本设备的 debugfs 目录下建立 pinconf 相关节点（实现在 `pinconf.c`） */
void pinconf_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev);
#endif

#else

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：不输出映射表
 *
 * @param[in] s   seq_file 输出目标，本桩不使用
 * @param[in] map 映射条目，本桩不使用
 */
static inline void pinconf_show_map(struct seq_file *s, const struct pinctrl_map *map) {}

/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：不输出设置项
 *
 * @param[in] s       seq_file 输出目标，本桩不使用
 * @param[in] setting 设置项，本桩不使用
 */
static inline void pinconf_show_setting(struct seq_file *s, const struct pinctrl_setting *setting) {}

#if defined(CONFIG_DEBUG_FS)
/**
 * @brief 未启用 `CONFIG_PINCONF` 时的空实现：不创建 pinconf 调试节点
 *
 * @param[in] devroot 本设备的 debugfs 根目录，本桩不使用
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 */
static inline void pinconf_init_device_debugfs(struct dentry *devroot, pinctrl_device_t *pctldev) {}
#endif

#endif

/*
 * The following functions are available if the driver uses the generic
 * pin config.
 */

#if defined(CONFIG_GENERIC_PINCONF) && defined(CONFIG_DEBUG_FS)

/** @brief 输出若干引脚（或整个分组）当前的通用配置（实现在 `pinconf-generic.c`） */
void pinconf_generic_dump_pins(pinctrl_device_t *pctldev, struct seq_file *s, const char *gname, unsigned pin);

/** @brief 把一条通用配置编码展开成可读文本输出（实现在 `pinconf-generic.c`） */
void pinconf_generic_dump_config(pinctrl_device_t *pctldev, struct seq_file *s, uint64_t config);
#else

/**
 * @brief 无通用 pin config 或无 debugfs 时的空实现：不 dump 引脚配置
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @param[in] s       seq_file 输出目标，本桩不使用
 * @param[in] gname   分组名，本桩不使用
 * @param[in] pin     引脚编号，本桩不使用
 */
static inline void pinconf_generic_dump_pins(pinctrl_device_t *pctldev, struct seq_file *s, const char *gname, unsigned pin)
{
    return;
}

/**
 * @brief 无通用 pin config 或无 debugfs 时的空实现：不展开配置编码
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @param[in] s       seq_file 输出目标，本桩不使用
 * @param[in] config  待展开的配置编码，本桩不使用
 */
static inline void pinconf_generic_dump_config(pinctrl_device_t *pctldev, struct seq_file *s, uint64_t config)
{
    return;
}
#endif

#if defined(CONFIG_GENERIC_PINCONF) && defined(CONFIG_OF)
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










int pinconf_generic_parse_device_tree_config(struct device_node *np, pinctrl_device_t *pctldev, uint64_t **configs, uint32_t *nconfigs);
#endif
