/**
 * @file drivers/gpio/gpiolib-legacy.c
 * @brief 中文简要说明
 */
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>

#include <linux/gpio.h>

#include "gpiolib.h"

/**
 * @brief 释放一个以全局编号申请的 GPIO
 *
 * @details 老式（整数编号）接口的薄封装：先把全局编号翻译成描述符，再交给
 *      gpiod_free()。编号非法时 gpio_to_desc() 返回 NULL，gpiod_free() 会
 *      直接返回而不做任何事。
 *
 * @param[in] gpio 全局 GPIO 编号。
 */

void gpio_free(unsigned gpio)
{
    gpiod_free(gpio_to_desc(gpio));
}

EXPORT_SYMBOL_GPL(gpio_free);

/**
 * @brief 申请单个 GPIO 并按 flags 完成初始配置
 *
 * @details 先 gpiod_request() 占位并记录 label，再依次根据 GPIOF_OPEN_DRAIN、
 *      GPIOF_OPEN_SOURCE、GPIOF_ACTIVE_LOW 置位描述符标志；随后按
 *      GPIOF_DIR_IN 选择输入方向，否则配置为输出且初值由 GPIOF_INIT_HIGH
 *      决定（未置位则为低）。若要求 GPIOF_EXPORT 还会导出到 sysfs，第二个
 *      参数为 GPIOF_EXPORT_CHANGEABLE 时允许改变方向。任一步失败都会
 *      gpiod_free() 回滚已申请的 GPIO。
 *
 * @param[in] gpio 全局 GPIO 编号。
 * @param[in] flags GPIOF_* 标志组合。
 * @param[in] label 该 GPIO 的用途描述字符串，可为 NULL。
 *
 * @return 0 表示成功；否则返回 gpiod_request()、方向设置或导出步骤的错误码，
 *      失败时 GPIO 已被释放。
 */
int gpio_request_one(unsigned gpio, uint64_t flags, const char *label)
{
    struct gpio_desc *desc;
    int               err;

    desc = gpio_to_desc(gpio);

    err  = gpiod_request(desc, label);

    if (err) {
        return err;
    }

    if (flags & GPIOF_OPEN_DRAIN) {
        set_bit(FLAG_OPEN_DRAIN, &desc->flags);
    }

    if (flags & GPIOF_OPEN_SOURCE) {
        set_bit(FLAG_OPEN_SOURCE, &desc->flags);
    }

    if (flags & GPIOF_ACTIVE_LOW) {
        set_bit(FLAG_ACTIVE_LOW, &desc->flags);
    }

    if (flags & GPIOF_DIR_IN) {
        err = gpiod_direction_input(desc);
    } else {
        err = gpiod_direction_output_raw(desc, (flags & GPIOF_INIT_HIGH) ? 1 : 0);
    }

    if (err) {
        goto free_gpio;
    }

    if (flags & GPIOF_EXPORT) {
        err = gpiod_export(desc, flags & GPIOF_EXPORT_CHANGEABLE);

        if (err) {
            goto free_gpio;
        }
    }

    return 0;

free_gpio:
    gpiod_free(desc);
    return err;
}

EXPORT_SYMBOL_GPL(gpio_request_one);

/**
 * @brief 按全局编号申请一个 GPIO
 *
 * @details 老式接口薄封装，等价于 gpiod_request(gpio_to_desc(gpio), label)，
 *      不改变引脚方向，也不设置任何标志。
 *
 * @param[in] gpio 全局 GPIO 编号。
 * @param[in] label 用途描述字符串，可为 NULL。
 *
 * @return 0 表示成功；否则为 gpiod_request() 的错误码（如编号越界或已被占用）。
 */

int gpio_request(unsigned gpio, const char *label)
{
    return gpiod_request(gpio_to_desc(gpio), label);
}

EXPORT_SYMBOL_GPL(gpio_request);

/**
 * @brief 一次性申请一组 GPIO
 *
 * @details 顺序遍历数组，逐项调用 gpio_request_one()。任一项失败即回退：
 *      把此前已成功申请的 num 个条目按逆序 gpio_free()，保证不留下部分占用。
 *      num 为 0 时直接成功。
 *
 * @param[in] array struct gpio 数组，每项含 gpio、flags、label。
 * @param[in] num 数组元素个数。
 *
 * @return 0 表示全部申请成功；否则返回首个失败项的错误码，且已申请的项已释放。
 */
int gpio_request_array(const struct gpio *array, size_t num)
{
    int i, err;

    for (i = 0; i < num; i++, array++) {
        err = gpio_request_one(array->gpio, array->flags, array->label);

        if (err) {
            goto err_free;
        }
    }

    return 0;

err_free:

    while (i--) {
        gpio_free((--array)->gpio);
    }

    return err;
}

EXPORT_SYMBOL_GPL(gpio_request_array);

/**
 * @brief 一次性释放一组 GPIO
 *
 * @details 按数组正序逐个 gpio_free()，共释放 num 个，不检查返回值也不做
 *      任何错误处理；调用者应保证这些 GPIO 确实由 gpio_request_array() 或
 *      等价的单项申请获得。
 *
 * @param[in] array struct gpio 数组，仅使用其中的 gpio 字段。
 * @param[in] num 要释放的元素个数。
 */
void gpio_free_array(const struct gpio *array, size_t num)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (num--) {
        gpio_free((array++)->gpio);
    }
}

EXPORT_SYMBOL_GPL(gpio_free_array);
