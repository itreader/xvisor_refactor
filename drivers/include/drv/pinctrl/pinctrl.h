/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file pinctrl.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Interface the pinctrl subsystem
 *
 * Adapted from linux/include/linux/pinctrl/pinctrl.h
 *
 * Copyright (C) 2011 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * This interface is used in the core to keep track of pins.
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * The original source is licensed under GPL.
 */
#ifndef __PINCTRL_PINCTRL_H__
#define __PINCTRL_PINCTRL_H__

#ifdef CONFIG_PINCTRL

#include <drv/pinctrl/devinfo.h>
#include <drv/pinctrl/pinctrl-state.h>
#include <libs/list.h>
#include <libs/radix-tree.h>
#include <vmm_char_device.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>

struct vmm_device;
typedef struct vmm_device vmm_device_t;
struct pinctrl_device;
typedef struct pinctrl_device pinctrl_device_t;
struct pinctrl_map;
struct pinmux_ops;
struct pinconf_ops;
struct pin_config_item;
struct gpio_chip;
struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

/**
 * struct pinctrl_pin_desc - boards/machines provide information on their
 * pins, pads or other muxable units in this struct
 * @number: unique pin number from the global pin number space
 * @name: a name for this pin
 * @drv_data: driver-defined per-pin data. pinctrl core does not touch this
 */
struct pinctrl_pin_desc {
    unsigned    number;
    const char *name;
    void       *drv_data;
};

/* Convenience macro to define a single named or anonymous pin descriptor */
#define PINCTRL_PIN(a, b)                                                                                                                            \
    {                                                                                                                                                \
        .number = a, .name = b                                                                                                                       \
    }
#define PINCTRL_PIN_ANON(a)                                                                                                                          \
    {                                                                                                                                                \
        .number = a                                                                                                                                  \
    }

/**
 * struct pinctrl_gpio_range - each pin controller can provide subranges of
 * the GPIO number space to be handled by the controller
 * @node: list node for internal use
 * @name: a name for the chip in this range
 * @id: an ID number for the chip in this range
 * @base: base offset of the GPIO range
 * @pin_base: base pin number of the GPIO range if pins == NULL
 * @pins: enumeration of pins in GPIO range or NULL
 * @npins: number of pins in the GPIO range, including the base number
 * @gc: an optional pointer to a gpio_chip
 */
struct pinctrl_gpio_range {
    list_head_t       node;
    const char       *name;
    uint32_t          id;
    uint32_t          base;
    uint32_t          pin_base;
    unsigned const   *pins;
    uint32_t          npins;
    struct gpio_chip *gc;
};

/**
 * struct pinctrl_ops - global pin control operations, to be implemented by
 * pin controller drivers.
 * @get_groups_count: Returns the count of total number of groups registered.
 * @get_group_name: return the group name of the pin group
 * @get_group_pins: return an array of pins corresponding to a certain
 *  group selector @pins, and the size of the array in @num_pins
 * @pin_dbg_show: optional debugfs display hook that will provide per-device
 *  info for a certain pin in debugfs
 * @dt_node_to_map: parse a device tree "pin configuration node", and create
 *  mapping table entries for it. These are returned through the @map and
 *  @num_maps output parameters. This function is optional, and may be
 *  omitted for pinctrl drivers that do not support device tree.
 * @dt_free_map: free mapping table entries created via @dt_node_to_map. The
 *  top-level @map pointer must be freed, along with any dynamically
 *  allocated members of the mapping table entries themselves. This
 *  function is optional, and may be omitted for pinctrl drivers that do
 *  not support device tree.
 */
struct pinctrl_ops {
    int (*get_groups_count)(pinctrl_device_t *pctldev);
    const char *(*get_group_name)(pinctrl_device_t *pctldev, unsigned selector);
    int (*get_group_pins)(pinctrl_device_t *pctldev, unsigned selector, const unsigned **pins, unsigned *num_pins);
    void (*pin_dbg_show)(pinctrl_device_t *pctldev, vmm_char_device_t *s, unsigned offset);
    int (*dt_node_to_map)(pinctrl_device_t *pctldev, vmm_device_tree_node_t *np_config, struct pinctrl_map **map, unsigned *num_maps);
    void (*dt_free_map)(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps);
};

/**
 * struct pinctrl_desc - pin controller descriptor, register this to pin
 * control subsystem
 * @name: name for the pin controller
 * @pins: an array of pin descriptors describing all the pins handled by
 *  this pin controller
 * @npins: number of descriptors in the array, usually just ARRAY_SIZE()
 *  of the pins field above
 * @pctlops: pin control operation vtable, to support global concepts like
 *  grouping of pins, this is optional.
 * @pmxops: pinmux operations vtable, if you support pinmuxing in your driver
 * @confops: pin config operations vtable, if you support pin configuration in
 *  your driver
 * @owner: module providing the pin controller, used for refcounting
 * @num_custom_params: Number of driver-specific custom parameters to be parsed
 *  from the hardware description
 * @custom_params: List of driver_specific custom parameters to be parsed from
 *  the hardware description
 * @custom_conf_items: Information how to print @params in debugfs, must be
 *  the same size as the @custom_params, i.e. @num_custom_params
 */
struct pinctrl_desc {
    const char                    *name;
    const struct pinctrl_pin_desc *pins;
    uint32_t                       npins;
    const struct pinctrl_ops      *pctlops;
    const struct pinmux_ops       *pmxops;
    const struct pinconf_ops      *confops;
    struct module                 *owner;
#ifdef CONFIG_GENERIC_PINCONF
    uint32_t                             num_custom_params;
    const struct pinconf_generic_params *custom_params;
    const struct pin_config_item        *custom_conf_items;
#endif
};

/* External interface to pin controller */

extern int pinctrl_register_and_init(struct pinctrl_desc *pctldesc, vmm_device_t *dev, void *driver_data, pinctrl_device_t **pctldev);
extern int pinctrl_enable(pinctrl_device_t *pctldev);

/* Please use pinctrl_register_and_init() and pinctrl_enable() instead */
extern pinctrl_device_t *pinctrl_register(struct pinctrl_desc *pctldesc, vmm_device_t *dev, void *driver_data);

extern void pinctrl_unregister(pinctrl_device_t *pctldev);

extern int devm_pinctrl_register_and_init(vmm_device_t *dev, struct pinctrl_desc *pctldesc, void *driver_data, pinctrl_device_t **pctldev);

/* Please use devm_pinctrl_register_and_init() instead */
extern pinctrl_device_t *devm_pinctrl_register(vmm_device_t *dev, struct pinctrl_desc *pctldesc, void *driver_data);

extern void devm_pinctrl_unregister(vmm_device_t *dev, pinctrl_device_t *pctldev);

extern bool pin_is_valid(pinctrl_device_t *pctldev, int pin);
extern void pinctrl_add_gpio_range(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range);
extern void pinctrl_add_gpio_ranges(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *ranges, unsigned nranges);
extern void pinctrl_remove_gpio_range(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range);

extern pinctrl_device_t          *pinctrl_find_and_add_gpio_range(const char *devname, struct pinctrl_gpio_range *range);
extern struct pinctrl_gpio_range *pinctrl_find_gpio_range_from_pin(pinctrl_device_t *pctldev, uint32_t pin);
extern int                        pinctrl_get_group_pins(pinctrl_device_t *pctldev, const char *pin_group, const unsigned **pins, unsigned *num_pins);

#ifdef CONFIG_OF
extern pinctrl_device_t *of_pinctrl_get(vmm_device_tree_node_t *np);
#else
/**
 * @brief 未启用设备树时按节点取引脚控制器的桩
 *
 * @param[in] np 目标设备节点，本实现未使用
 * @return 恒为 NULL
 */
static inline pinctrl_device_t *of_pinctrl_get(vmm_device_tree_node_t *np)
{
    return NULL;
}
#endif /* CONFIG_OF */

extern const char *pinctrl_dev_get_name(pinctrl_device_t *pctldev);
extern const char *pinctrl_dev_get_devname(pinctrl_device_t *pctldev);
extern void       *pinctrl_dev_get_drvdata(pinctrl_device_t *pctldev);
#else

struct pinctrl_device;
typedef struct pinctrl_device pinctrl_device_t;

/* Sufficiently stupid default functions when pinctrl is not in use */
/**
 * @brief 未启用 PINCTRL 时判断引脚编号是否可用
 *
 * @note 控制器形参被忽略，只判编号非负，因此任何正数都被当作有效引脚。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] pctldev 引脚控制器，本实现未使用
 * @param[in] pin     引脚编号
 * @return 编号非负返回真
 */
static inline bool pin_is_valid(pinctrl_device_t *pctldev, int pin)
{
    return pin >= 0;
}

#endif /* !CONFIG_PINCTRL */

#endif /* __PINCTRL_PINCTRL_H__ */
