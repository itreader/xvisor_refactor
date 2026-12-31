/**
 * @file drivers/gpio/gpiolib.h
 * @brief 中文简要说明
 */
/*
 * Internal GPIO functions.
 *
 * Copyright (C) 2013, Intel Corporation
 * Author: Mika Westerberg <mika.westerberg@linux.intel.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#ifndef GPIOLIB_H
#define GPIOLIB_H

#include <linux/device.h>
#include <linux/err.h>

enum of_gpio_flags;

/**
 * @brief ACPI GPIO 资源的附加信息
 *
 * @details gpioint 为 true 表示该资源类型是 GpioInt（中断），否则为 GpioIo
 *      （普通输入输出）；active_low 仅在 gpioint 为 true 时有意义，表示该
 *      引脚低电平有效。
 */
struct acpi_gpio_info {
    bool gpioint;
    bool active_low;
};

#ifdef CONFIG_ACPI
void acpi_gpiochip_add(struct gpio_chip *chip);
void acpi_gpiochip_remove(struct gpio_chip *chip);

void acpi_gpiochip_request_interrupts(struct gpio_chip *chip);
void acpi_gpiochip_free_interrupts(struct gpio_chip *chip);

struct gpio_desc *acpi_get_gpiod_by_index(struct device *dev, int index, struct acpi_gpio_info *info);
#else
static inline void acpi_gpiochip_add(struct gpio_chip *chip) {}

static inline void acpi_gpiochip_remove(struct gpio_chip *chip) {}

static inline void acpi_gpiochip_request_interrupts(struct gpio_chip *chip) {}

static inline void acpi_gpiochip_free_interrupts(struct gpio_chip *chip) {}

/**
 * @brief 未启用 ACPI 时按索引取 GPIO 描述符的桩实现
 *
 * @details 仅在 CONFIG_ACPI 未定义时编入，固定返回 ERR_PTR(-ENOSYS)，表示当前
 *      系统不支持从 ACPI 资源表解析 GPIO，调用者须用 IS_ERR() 判断。
 *
 * @param[in] dev 拥有该 GPIO 资源的设备，本桩实现不使用。
 * @param[in] index 资源索引，本桩实现不使用。
 * @param[out] info ACPI GPIO 信息输出，本桩实现不写出。
 *
 * @return 恒为 ERR_PTR(-ENOSYS)。
 */

static inline struct gpio_desc *acpi_get_gpiod_by_index(struct device *dev, int index, struct acpi_gpio_info *info)
{
    return ERR_PTR(-ENOSYS);
}
#endif

struct gpio_desc *of_get_named_gpiod_flags(struct device_node *np, const char *list_name, int index, enum of_gpio_flags *flags);

struct gpio_desc *gpiochip_get_desc(struct gpio_chip *chip, uint16_t hwnum);

extern spinlock_t  gpio_lock;
extern list_head_t gpio_chips;

struct gpio_desc {
    struct gpio_chip *chip;
    uint64_t          flags;
    /* flag symbols are bit numbers */
#define FLAG_REQUESTED    0
#define FLAG_IS_OUT       1
#define FLAG_EXPORT       2  /* protected by sysfs_lock */
#define FLAG_SYSFS        3  /* exported via /sys/class/gpio/control */
#define FLAG_TRIG_FALL    4  /* trigger on falling edge */
#define FLAG_TRIG_RISE    5  /* trigger on rising edge */
#define FLAG_ACTIVE_LOW   6  /* value has active low */
#define FLAG_OPEN_DRAIN   7  /* Gpio is open drain type */
#define FLAG_OPEN_SOURCE  8  /* Gpio is open source type */
#define FLAG_USED_AS_IRQ  9  /* GPIO is connected to an IRQ */

#define ID_SHIFT          16 /* add new flags before this one */

#define GPIO_FLAGS_MASK   ((1 << ID_SHIFT) - 1)
#define GPIO_TRIGGER_MASK (BIT(FLAG_TRIG_FALL) | BIT(FLAG_TRIG_RISE))

    const char *label;
};

int  gpiod_request(struct gpio_desc *desc, const char *label);
void gpiod_free(struct gpio_desc *desc);

/**
 * @brief 计算描述符在其所属 GPIO 芯片内的硬件编号
 *
 * @details 利用描述符指针与 chip->desc[] 数组首地址的差值得到芯片内偏移，
 *      即该 GPIO 在该芯片上的 hwnum。要求 chip->desc 指向连续数组且 desc
 *      由 gpiochip_add() 为同一芯片分配。
 *
 * @param[in] desc GPIO 描述符，不能为 NULL 且必须属于 desc->chip。
 *
 * @return 描述符相对 chip->desc[0] 的索引，即硬件 GPIO 编号。
 *
 * @note 不做归属校验：若 desc 不属于 desc->chip，返回值无意义（可能为负）。
 */
static int __maybe_unused gpio_chip_hwgpio(const struct gpio_desc *desc)
{
    return desc - &desc->chip->desc[0];
}

/* With descriptor prefix */

#define gpiod_emerg(desc, fmt, ...) pr_emerg("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)
#define gpiod_crit(desc, fmt, ...)  pr_crit("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)
#define gpiod_err(desc, fmt, ...)   pr_err("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)
#define gpiod_warn(desc, fmt, ...)  pr_warn("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)
#define gpiod_info(desc, fmt, ...)  pr_info("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)
#define gpiod_dbg(desc, fmt, ...)   pr_debug("gpio-%d (%s): " fmt, desc_to_gpio(desc), desc->label ?: "?", ##__VA_ARGS__)

/* With chip prefix */

#define chip_emerg(chip, fmt, ...)  pr_emerg("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)
#define chip_crit(chip, fmt, ...)   pr_crit("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)
#define chip_err(chip, fmt, ...)    pr_err("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)
#define chip_warn(chip, fmt, ...)   pr_warn("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)
#define chip_info(chip, fmt, ...)   pr_info("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)
#define chip_dbg(chip, fmt, ...)    pr_debug("GPIO chip %s: " fmt, chip->label, ##__VA_ARGS__)

#ifdef CONFIG_GPIO_SYSFS

int  gpiochip_export(struct gpio_chip *chip);
void gpiochip_unexport(struct gpio_chip *chip);

#else

/**
 * @brief 未启用 GPIO sysfs 时的导出桩实现
 *
 * @details CONFIG_GPIO_SYSFS 未定义时，gpiochip_add() 调用本桩函数导出芯片，
 *      直接返回成功而不创建任何 sysfs 节点。
 *
 * @param[in] chip GPIO 芯片，本桩实现不使用。
 *
 * @return 恒为 0（成功）。
 */

static inline int gpiochip_export(struct gpio_chip *chip)
{
    return 0;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void gpiochip_unexport(struct gpio_chip *chip) {}

#endif /* CONFIG_GPIO_SYSFS */

#endif /* GPIOLIB_H */
