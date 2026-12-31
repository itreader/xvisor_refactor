/**
 * @file gpio.h
 * @brief Linux 老式数字 GPIO 接口与 devm 资源管理接口在 Xvisor 中的兼容层头文件。
 *
 * 本头文件为从 Linux 移植而来的驱动提供遗留的 gpio_* 数字接口、devm_gpio_*
 * 托管接口以及 GPIOF_ 系列配置标志位定义。文件本身不带版权横幅，因此本注释
 * 直接置于包含保护宏之前；行内注释仅提示接口约定见 Linux 的 gpio 文档。
 * GPIOF_ 标志位定义在包含保护之后、任何条件分支之前展开，使各配置面都能取到。
 *
 * 头文件按以下条件面展开：
 * - 启用 CONFIG_GPIOLIB 时，若同时启用 CONFIG_ARCH_HAVE_CUSTOM_GPIO_H，则整段
 *   转向平台自带的 asm 头文件；否则包含通用 asm 头文件，并把 gpio_get_value、
 *   gpio_set_value、gpio_cansleep、gpio_to_irq 内联转发到其 __gpio 前缀实现，
 *   irq_to_gpio 恒返回负 EINVAL，devm_gpio_* 只给出外部声明待驱动侧实现；
 * - 未启用 CONFIG_GPIOLIB 时，全部接口退化为返回负错误码、或先触发 WARN_ON
 *   告警再返回固定值的空桩，仅保证未启用 GPIO 库的配置能够通过编译。
 *
 * 通用 asm 头文件内部还按 CONFIG_GPIOLIB 与 CONFIG_PINCTRL 继续分面，因此本
 * 文件的空桩与 GPIO 核的真实实现不会同时可见。
 */
#ifndef __LINUX_GPIO_H
#define __LINUX_GPIO_H

#include <linux/errno.h>

/* see Documentation/gpio.txt */

/* make these flag values available regardless of GPIO kconfig options */
#define GPIOF_DIR_OUT               (0 << 0)
#define GPIOF_DIR_IN                (1 << 0)

#define GPIOF_INIT_LOW              (0 << 1)
#define GPIOF_INIT_HIGH             (1 << 1)

#define GPIOF_IN                    (GPIOF_DIR_IN)
#define GPIOF_OUT_INIT_LOW          (GPIOF_DIR_OUT | GPIOF_INIT_LOW)
#define GPIOF_OUT_INIT_HIGH         (GPIOF_DIR_OUT | GPIOF_INIT_HIGH)

/* Gpio pin is active-low */
#define GPIOF_ACTIVE_LOW            (1 << 2)

/* Gpio pin is open drain */
#define GPIOF_OPEN_DRAIN            (1 << 3)

/* Gpio pin is open source */
#define GPIOF_OPEN_SOURCE           (1 << 4)

#define GPIOF_EXPORT                (1 << 5)
#define GPIOF_EXPORT_CHANGEABLE     (1 << 6)
#define GPIOF_EXPORT_DIR_FIXED      (GPIOF_EXPORT)
#define GPIOF_EXPORT_DIR_CHANGEABLE (GPIOF_EXPORT | GPIOF_EXPORT_CHANGEABLE)

/**
 * @brief 描述一个 GPIO 编号及其期望配置的记录结构，供批量申请接口使用。
 *
 * - gpio：GPIO 编号
 * - flags：GPIO 配置，取值为上文 GPIOF_ 系列宏的按位组合
 * - label：该 GPIO 的字面描述字符串，用于申请时登记用途
 */
struct gpio {
    unsigned    gpio;
    uint64_t    flags;
    const char *label;
};

#ifdef CONFIG_GPIOLIB

#ifdef CONFIG_ARCH_HAVE_CUSTOM_GPIO_H
#include <asm/gpio.h>
#else

#include <asm-generic/gpio.h>

/**
 * @brief 读取指定 GPIO 的原始电平，兼容 Linux 老式数字接口。
 * @param[in] gpio 待读取的 GPIO 编号。
 * @return GPIO 当前电平：非 0 表示高电平，0 表示低电平。
 * @note  纯转发：先由编号取得描述符，再调用 Xvisor GPIO 核的原始值读取入口，
 *       因此只在启用 CONFIG_GPIOLIB 且未启用平台自定义头文件的面上可见。
 */
static inline int gpio_get_value(uint32_t gpio)
{
    return __gpio_get_value(gpio);
}

/**
 * @brief 设置指定 GPIO 的原始输出电平，兼容 Linux 老式数字接口。
 * @param[in] gpio  待设置的 GPIO 编号。
 * @param[in] value 目标电平：非 0 表示输出高电平，0 表示输出低电平。
 * @note  纯转发到通用层的原始值写入入口，不检查方向也不容忍睡眠。
 */
static inline void gpio_set_value(uint32_t gpio, int value)
{
    __gpio_set_value(gpio, value);
}

/**
 * @brief 查询指定 GPIO 的控制器是否允许访问过程中睡眠。
 * @param[in] gpio 待查询的 GPIO 编号。
 * @return 非 0 表示该 GPIO 经 I2C、SPI 等会睡眠的总线访问，0 表示可直接访问。
 * @note  纯转发到通用层的可睡眠判定入口，用于调用者选择 cansleep 变体接口。
 */
static inline int gpio_cansleep(uint32_t gpio)
{
    return __gpio_cansleep(gpio);
}

/**
 * @brief 把指定 GPIO 反向映射为可用于申请的中断号。
 * @param[in] gpio 待查询的 GPIO 编号。
 * @return 成功时返回该 GPIO 对应的中断号；失败时返回负错误码。
 * @note  纯转发到通用层的中断映射入口，实际换算由 GPIO 核的 to_irq 回调完成。
 */
static inline int gpio_to_irq(uint32_t gpio)
{
    return __gpio_to_irq(gpio);
}

/**
 * @brief 由中断号反查 GPIO 编号的兼容占位接口。
 * @param[in] irq 待反查的中断号；本实现完全不读取该形参。
 * @return 恒返回负 EINVAL，即反查永远失败。
 * @note  启用 GPIO 库的面上该接口也未提供真实反查表，函数体直接返回错误码，
 *       属代码现状，本批仅登记不改。
 */
static inline int irq_to_gpio(uint32_t irq)
{
    return -EINVAL;
}

#endif /* ! CONFIG_ARCH_HAVE_CUSTOM_GPIO_H */

/* CONFIG_GPIOLIB: bindings for managed devices that want to request gpios */

struct device;

/**
 * @brief 向设备资源管理框架登记一次 GPIO 申请，设备卸载时自动释放。
 * @param[in] dev   申请该 GPIO 的设备对象。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] label 描述该 GPIO 用途的字符串，会登记到 GPIO 核中。
 * @return 成功时返回 0；失败时返回负错误码。
 * @note  启用 GPIO 库的面上仅有外部声明，本仓库内没有对应实现体，链接依赖由
 *       驱动侧配置决定，属代码现状，本批仅登记不改。
 */
int  devm_gpio_request(struct device *dev, unsigned gpio, const char *label);

/**
 * @brief 登记一次带初始配置的 GPIO 申请，设备卸载时自动释放。
 * @param[in] dev   申请该 GPIO 的设备对象。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] flags 申请时一并生效的 GPIOF_ 系列配置标志位组合。
 * @param[in] label 描述该 GPIO 用途的字符串。
 * @return 成功时返回 0；失败时返回负错误码。
 * @note  同上，仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
int  devm_gpio_request_one(struct device *dev, unsigned gpio, uint64_t flags, const char *label);

/**
 * @brief 释放先前通过托管接口申请的 GPIO。
 * @param[in] dev  持有该 GPIO 资源的设备对象。
 * @param[in] gpio 待释放的 GPIO 编号。
 * @note  仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
void devm_gpio_free(struct device *dev, uint32_t gpio);

#else /* ! CONFIG_GPIOLIB */

#include <linux/bug.h>
#include <linux/kernel.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/types.h>

struct device;
struct gpio_chip;

/**
 * @brief 判断给定编号是否为合法 GPIO 编号。
 * @param[in] number 待校验的编号。
 * @return 恒返回 false，即本面上不承认任何 GPIO 编号合法。
 * @note  未启用 GPIO 库时编号空间不存在，桩实现直接判否，属代码现状，本批仅登记不改。
 */
static inline bool gpio_is_valid(int number)
{
    return false;
}

/**
 * @brief 申请占用一个 GPIO 的兼容桩接口。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] label 描述该 GPIO 用途的字符串；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、申请永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_request(unsigned gpio, const char *label)
{
    return -ENOSYS;
}

/**
 * @brief 按指定配置一次性申请并初始化一个 GPIO 的兼容桩接口。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] flags GPIOF_ 系列配置标志位的按位组合；本实现不使用。
 * @param[in] label 描述该 GPIO 用途的字符串；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、申请永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_request_one(unsigned gpio, uint64_t flags, const char *label)
{
    return -ENOSYS;
}

/**
 * @brief 批量申请一组 GPIO 的兼容桩接口。
 * @param[in] array 指向 gpio 记录数组首元素的指针；本实现不使用。
 * @param[in] num   数组中待申请的 GPIO 个数；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、申请永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_request_array(const struct gpio *array, size_t num)
{
    return -ENOSYS;
}

/**
 * @brief 释放先前申请的单个 GPIO 的兼容桩接口。
 * @param[in] gpio 待释放的 GPIO 编号；本实现不使用。
 * @note  函数体只声明可能睡眠再触发一次 WARN_ON 告警，因为本面上 GPIO 不可能
 *       曾被申请；无任何真实释放动作，属代码现状，本批仅登记不改。
 */
static inline void gpio_free(unsigned gpio)
{
    might_sleep();

    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 批量释放一组先前申请的 GPIO 的兼容桩接口。
 * @param[in] array 指向 gpio 记录数组首元素的指针；本实现不使用。
 * @param[in] num   数组中待释放的 GPIO 个数；本实现不使用。
 * @note  同样只声明可能睡眠再触发 WARN_ON 告警，无真实释放动作，
 *       属代码现状，本批仅登记不改。
 */
static inline void gpio_free_array(const struct gpio *array, size_t num)
{
    might_sleep();

    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 把指定 GPIO 配置为输入方向的兼容桩接口。
 * @param[in] gpio 待设置的 GPIO 编号；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、方向设置永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_direction_input(unsigned gpio)
{
    return -ENOSYS;
}

/**
 * @brief 把指定 GPIO 配置为输出方向并写入初始电平的兼容桩接口。
 * @param[in] gpio  待设置的 GPIO 编号；本实现不使用。
 * @param[in] value 期望的初始输出电平；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、方向设置永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_direction_output(unsigned gpio, int value)
{
    return -ENOSYS;
}

/**
 * @brief 为指定 GPIO 设置输入消抖时间的兼容桩接口。
 * @param[in] gpio     待设置的 GPIO 编号；本实现不使用。
 * @param[in] debounce 期望的消抖时间，单位为微秒；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现、设置永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int gpio_set_debounce(unsigned gpio, unsigned debounce)
{
    return -ENOSYS;
}

/**
 * @brief 读取指定 GPIO 电平的兼容桩接口。
 * @param[in] gpio 待读取的 GPIO 编号；本实现不使用。
 * @return 恒返回 0，即在本面上永远读出低电平。
 * @note  函数体只触发一次 WARN_ON 告警后返回零值占位，因为本面上 GPIO 不可能
 *       曾被申请或设置方向，属代码现状，本批仅登记不改。
 */
static inline int gpio_get_value(unsigned gpio)
{
    /* GPIO can never have been requested or set as {in,out}put */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 设置指定 GPIO 输出电平的兼容桩接口。
 * @param[in] gpio  待设置的 GPIO 编号；本实现不使用。
 * @param[in] value 期望的输出电平；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无任何写动作，属代码现状，本批仅登记不改。
 */
static inline void gpio_set_value(unsigned gpio, int value)
{
    /* GPIO can never have been requested or set as output */
    WARN_ON(1);
}

/**
 * @brief 查询指定 GPIO 访问过程是否允许睡眠的兼容桩接口。
 * @param[in] gpio 待查询的 GPIO 编号；本实现不使用。
 * @return 恒返回 0，即本面上认为没有 GPIO 需要睡眠容忍。
 * @note  函数体只触发一次 WARN_ON 告警后返回零值占位，属代码现状，本批仅登记不改。
 */
static inline int gpio_cansleep(unsigned gpio)
{
    /* GPIO can never have been requested or set as {in,out}put */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 读取允许睡眠的 GPIO 电平的兼容桩接口。
 * @param[in] gpio 待读取的 GPIO 编号；本实现不使用。
 * @return 恒返回 0，即在本面上永远读出低电平。
 * @note  函数体只触发一次 WARN_ON 告警后返回零值占位，属代码现状，本批仅登记不改。
 */
static inline int gpio_get_value_cansleep(unsigned gpio)
{
    /* GPIO can never have been requested or set as {in,out}put */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 设置允许睡眠的 GPIO 输出电平的兼容桩接口。
 * @param[in] gpio  待设置的 GPIO 编号；本实现不使用。
 * @param[in] value 期望的输出电平；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无任何写动作，属代码现状，本批仅登记不改。
 */
static inline void gpio_set_value_cansleep(unsigned gpio, int value)
{
    /* GPIO can never have been requested or set as output */
    WARN_ON(1);
}

/**
 * @brief 把指定 GPIO 导出到设备模型文件系统供用户态使用的兼容桩接口。
 * @param[in] gpio                 待导出的 GPIO 编号；本实现不使用。
 * @param[in] direction_may_change 是否允许用户态后续改变方向；本实现不使用。
 * @return 恒返回负 EINVAL，表示导出永远失败。
 * @note  函数体先触发 WARN_ON 告警再返回错误码，因为本面上 GPIO 不可能曾被申请，
 *       属代码现状，本批仅登记不改。
 */
static inline int gpio_export(unsigned gpio, bool direction_may_change)
{
    /* GPIO can never have been requested or set as {in,out}put */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 在设备模型文件系统中为某个 GPIO 建立命名链接的兼容桩接口。
 * @param[in] dev  挂载该链接的设备对象；本实现不使用。
 * @param[in] name 用户态看到的链接名字；本实现不使用。
 * @param[in] gpio 需要被链接的 GPIO 编号；本实现不使用。
 * @return 恒返回负 EINVAL，表示建立链接永远失败。
 * @note  函数体先触发 WARN_ON 告警再返回错误码，因为本面上 GPIO 不可能曾被导出，
 *       属代码现状，本批仅登记不改。
 */
static inline int gpio_export_link(struct device *dev, const char *name, unsigned gpio)
{
    /* GPIO can never have been exported */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 通过设备模型文件系统接口改变已导出 GPIO 的有效电平极性。
 * @param[in] gpio  已导出的 GPIO 编号；本实现不使用。
 * @param[in] value 极性选择：非 0 表示改为低有效，0 表示改回高有效；本实现不使用。
 * @return 恒返回负 EINVAL，表示极性设置永远失败。
 * @note  函数体先触发 WARN_ON 告警再返回错误码，因为本面上 GPIO 不可能曾被申请，
 *       属代码现状，本批仅登记不改。
 */
static inline int gpio_sysfs_set_active_low(unsigned gpio, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 撤销先前对某个 GPIO 的设备模型文件系统导出。
 * @param[in] gpio 待取消导出的 GPIO 编号；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无真实取消动作，因为本面上 GPIO 不可能
 *       曾被导出，属代码现状，本批仅登记不改。
 */
static inline void gpio_unexport(unsigned gpio)
{
    /* GPIO can never have been exported */
    WARN_ON(1);
}

/**
 * @brief 把指定 GPIO 映射为中断号的兼容桩接口。
 * @param[in] gpio 待映射的 GPIO 编号；本实现不使用。
 * @return 恒返回负 EINVAL，表示映射永远失败。
 * @note  函数体先触发 WARN_ON 告警再返回错误码，因为本面上 GPIO 不可能曾被申请
 *       为输入，属代码现状，本批仅登记不改。
 */
static inline int gpio_to_irq(unsigned gpio)
{
    /* GPIO can never have been requested or set as input */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 把芯片内某个引脚锁定为中断用途的兼容桩接口。
 * @param[in] chip   持有该引脚的 gpio_chip 对象指针；本实现不使用。
 * @param[in] offset 引脚在芯片内部的编号；本实现不使用。
 * @return 恒返回负 EINVAL，表示锁定永远失败。
 * @note  函数体只触发一次 WARN_ON 告警再返回错误码，属代码现状，本批仅登记不改。
 */
static inline int gpio_lock_as_irq(struct gpio_chip *chip, uint32_t offset)
{
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 解除引脚中断锁定的兼容桩接口，与锁定接口成对出现。
 * @param[in] chip   持有该引脚的 gpio_chip 对象指针；本实现不使用。
 * @param[in] offset 引脚在芯片内部的编号；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无真实解锁动作，属代码现状，本批仅登记不改。
 */
static inline void gpio_unlock_as_irq(struct gpio_chip *chip, uint32_t offset)
{
    WARN_ON(1);
}

/**
 * @brief 由中断号反查 GPIO 编号的兼容桩接口。
 * @param[in] irq 待反查的中断号；本实现不使用。
 * @return 恒返回负 EINVAL，表示反查永远失败。
 * @note  函数体先触发 WARN_ON 告警再返回错误码，因为本面上中断号不可能来自
 *       gpio_to_irq 的返回，属代码现状，本批仅登记不改。
 */
static inline int irq_to_gpio(unsigned irq)
{
    /* irq can never have been returned from gpio_to_irq() */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 为一个 GPIO 芯片登记一段连续引脚映射范围的兼容桩接口。
 * @param[in] chip        待登记的 gpio_chip 对象指针；本实现不使用。
 * @param[in] pinctl_name 提供引脚的引脚控制设备名称；本实现不使用。
 * @param[in] gpio_offset 该段范围在芯片内的起始引脚编号；本实现不使用。
 * @param[in] pin_offset  映射到引脚控制侧的起始全局引脚编号；本实现不使用。
 * @param[in] npins       该段范围覆盖的引脚个数；本实现不使用。
 * @return 恒返回负 EINVAL，表示登记永远失败。
 * @note  未启用 GPIO 库时没有引脚控制关联可登记，函数体只触发 WARN_ON 告警后
 *       返回错误码，属代码现状，本批仅登记不改。
 */
static inline int gpiochip_add_pin_range(struct gpio_chip *chip, const char *pinctl_name, uint32_t gpio_offset, uint32_t pin_offset, uint32_t npins)
{
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 为一个 GPIO 芯片按引脚组登记映射范围的兼容桩接口。
 * @param[in] chip        待登记的 gpio_chip 对象指针；本实现不使用。
 * @param[in] pctldev     提供引脚组的引脚控制设备句柄；本实现不使用。
 * @param[in] gpio_offset 该段范围在芯片内的起始引脚编号；本实现不使用。
 * @param[in] pin_group   引脚控制侧的引脚组名称；本实现不使用。
 * @return 恒返回负 EINVAL，表示登记永远失败。
 * @note  函数体只触发 WARN_ON 告警后返回错误码，属代码现状，本批仅登记不改。
 */
static inline int gpiochip_add_pingroup_range(struct gpio_chip *chip, pinctrl_device_t *pctldev, uint32_t gpio_offset, const char *pin_group)
{
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 撤销一个 GPIO 芯片上全部引脚映射范围的兼容桩接口。
 * @param[in] chip 待清理的 gpio_chip 对象指针；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无真实撤销动作，属代码现状，本批仅登记不改。
 */
static inline void gpiochip_remove_pin_ranges(struct gpio_chip *chip)
{
    WARN_ON(1);
}

/**
 * @brief 托管方式申请单个 GPIO 的兼容桩接口。
 * @param[in] dev   申请该 GPIO 的设备对象；本实现不使用。
 * @param[in] gpio  待申请的 GPIO 编号；本实现不使用。
 * @param[in] label 描述该 GPIO 用途的字符串；本实现不使用。
 * @return 恒返回负 EINVAL，表示申请永远失败。
 * @note  函数体只触发 WARN_ON 告警后返回错误码，与启用 GPIO 库面上的同名外部声明
 *       形成互斥的两个面，属代码现状，本批仅登记不改。
 */
static inline int devm_gpio_request(struct device *dev, unsigned gpio, const char *label)
{
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 托管方式按配置申请并初始化单个 GPIO 的兼容桩接口。
 * @param[in] dev   申请该 GPIO 的设备对象；本实现不使用。
 * @param[in] gpio  待申请的 GPIO 编号；本实现不使用。
 * @param[in] flags GPIOF_ 系列配置标志位的按位组合；本实现不使用。
 * @param[in] label 描述该 GPIO 用途的字符串；本实现不使用。
 * @return 恒返回负 EINVAL，表示申请永远失败。
 * @note  函数体只触发 WARN_ON 告警后返回错误码，属代码现状，本批仅登记不改。
 */
static inline int devm_gpio_request_one(struct device *dev, unsigned gpio, uint64_t flags, const char *label)
{
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 撤销托管方式申请的 GPIO 的兼容桩接口。
 * @param[in] dev  持有该 GPIO 资源的设备对象；本实现不使用。
 * @param[in] gpio 待释放的 GPIO 编号；本实现不使用。
 * @note  函数体只触发一次 WARN_ON 告警，无真实释放动作，属代码现状，本批仅登记不改。
 */
static inline void devm_gpio_free(struct device *dev, uint32_t gpio)
{
    WARN_ON(1);
}

#endif /* ! CONFIG_GPIOLIB */

#endif /* __LINUX_GPIO_H */
