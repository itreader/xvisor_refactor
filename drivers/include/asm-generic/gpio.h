/**
 * @file gpio.h
 * @brief 通用（asm-generic）旧式整数编号 GPIO 接口门面，向 gpiolib 描述符接口转接。
 *
 * 本头文件是遗留 gpio_ 整数编号接口在 Xvisor 中的通用实现，文件不带版权
 * 横幅，注释直接置于包含保护宏之前。启用 CONFIG_GPIOLIB 时，各静态内联
 * 入口一律先经 gpio_to_desc 把编号换算成 gpio_desc 描述符，再转接到
 * drivers/gpio/gpiolib.c 的描述符接口；申请、批量配置等管理调用以外部
 * 函数原型转接到 drivers/gpio/gpiolib-legacy.c；引脚区间接口在
 * CONFIG_PINCTRL 启用面给出真实原型，未启用时退化为返回 0 或空操作的
 * 恒零桩。
 *
 * 接口允许的合法编号本应为 0 到最大整数，但通用实现受静态描述符表限制，
 * 只承认 0 到 ARCH_NR_GPIOS 减 1；ARCH_NR_GPIOS 缺省取
 * CONFIG_ARCH_NR_GPIO。未启用 CONFIG_GPIOLIB 时本文件只保留四个内联桩：
 * 编号校验只要求非负，可睡眠查询恒返回 0，两个可睡眠读写桩转调平台自带
 * 的双下划线前缀实现，本面不提供任何真实 GPIO 访问。
 */
#ifndef _ASM_GENERIC_GPIO_H
#define _ASM_GENERIC_GPIO_H

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/seq_file.h>
#include <linux/types.h>

#ifdef CONFIG_GPIOLIB

#include <linux/compiler.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>

/* Platforms may implement their GPIO interface with library code,
 * at a small performance cost for non-inlined operations and some
 * extra memory (for code and for per-GPIO table entries).
 *
 * While the GPIO programming interface defines valid GPIO numbers
 * to be in the range 0..MAX_INT, this library restricts them to the
 * smaller range 0..ARCH_NR_GPIOS-1.
 *
 * ARCH_NR_GPIOS is somewhat arbitrary; it usually reflects the sum of
 * builtin/SoC GPIOs plus a number of GPIOs on expanders; the latter is
 * actually an estimate of a board-specific value.
 */

#ifndef ARCH_NR_GPIOS
#define ARCH_NR_GPIOS CONFIG_ARCH_NR_GPIO
#endif

/*
 * "valid" GPIO numbers are nonnegative and may be passed to
 * setup routines like gpio_request().  only some valid numbers
 * can successfully be requested and used.
 *
 * Invalid GPIO numbers are useful for indicating no-such-GPIO in
 * platform data and other tables.
 */

/**
 * @brief 校验给定编号是否落在本库承认的 GPIO 编号区间内。
 * @param[in] number 待校验的 GPIO 编号。
 * @return 编号落在 0 到 ARCH_NR_GPIOS 减 1 区间内返回真，否则返回假。
 * @note 启用 GPIO 库时合法编号还受静态描述符表大小限制，须同时通过
 *       非负与小于 ARCH_NR_GPIOS 两道检查。
 */
static inline bool gpio_is_valid(int number)
{
    return number >= 0 && number < ARCH_NR_GPIOS;
}

struct device;
struct gpio;
struct seq_file;
struct module;
struct device_node;
struct gpio_desc;

/* caller holds gpio_lock *OR* gpio is marked as requested */
/**
 * @brief 由 GPIO 编号反查其所属的 gpio_chip 控制器对象。
 * @param[in] gpio 待查询的 GPIO 编号。
 * @return 该编号对应的控制器指针；编号非法或描述符尚未绑定芯片时返回空指针。
 * @note 纯转发：先经 gpio_to_desc 换取描述符（非法编号触发 WARN 并返回空
 *       指针），再调用 gpiod_to_chip 取芯片（对空描述符直接返回空指针）。
 *       调用者必须已持有 gpio_lock，或该 GPIO 已被标记为申请占用。
 */
static inline struct gpio_chip *gpio_to_chip(unsigned gpio)
{
    return gpiod_to_chip(gpio_to_desc(gpio));
}

/**
 * @brief 申请占用一个 GPIO 并登记用途标签。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] label 描述该 GPIO 用途的字符串，随申请登记进描述符，空指针时以问号占位。
 * @return 成功返回 0；编号换不出描述符返回负 EINVAL；已被他人占用返回负
 *         EBUSY；编号尚无所属芯片或芯片模块引用取得失败返回负 EPROBE_DEFER。
 * @note 实现位于 gpiolib-legacy.c，转接到 gpiod_request：在 gpio_lock 自旋锁
 *       临界区内以原子置位 FLAG_REQUESTED 占位；芯片的 request 与
 *       get_direction 回调可能睡眠，调用前后临时放锁再重新持锁。管理类
 *       调用一律走库代码路径，中断关闭前的早期启动阶段也可使用。
 */
extern int  gpio_request(unsigned gpio, const char *label);
/**
 * @brief 释放先前申请的 GPIO。
 * @param[in] gpio 待释放的 GPIO 编号。
 * @note 实现位于 drivers/gpio/gpiolib-legacy.c，转接到 gpiod_free：先解除该
 *       线的 sysfs 导出，再在 gpio_lock 临界区内调用芯片 free 回调（可睡眠
 *       时临时放锁执行）并清除低有效、申请占用、开漏、开源标志位，成功
 *       释放后归还芯片模块引用。管理类调用一律走库代码，可能涉及睡眠。
 */
extern void gpio_free(unsigned gpio);

/**
 * @brief 把指定 GPIO 配置为输入方向。
 * @param[in] gpio 待设置的 GPIO 编号。
 * @return 成功返回 0；描述符为空或其芯片为空返回负 EINVAL；芯片缺少 get
 *         或 direction_input 回调返回负 EIO；其余为芯片回调的负错误码。
 * @note 纯转发到 gpiod_direction_input，由其调用芯片回调并在成功后清除
 *       FLAG_IS_OUT 方向缓存。
 */
static inline int gpio_direction_input(unsigned gpio)
{
    return gpiod_direction_input(gpio_to_desc(gpio));
}

/**
 * @brief 把指定 GPIO 设为输出方向并按原始电平写入初始值。
 * @param[in] gpio  待设置的 GPIO 编号。
 * @param[in] value 初始输出电平，按物理线路原始值理解，不做低有效翻转。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；该线已用作 IRQ 或
 *         芯片缺少 set、direction_output 回调返回负 EIO；其余为回调错误码。
 * @note 纯转发到 gpiod_direction_output_raw：已锁作中断用的线拒绝改输出；
 *       开漏线请求高电平、开源线请求低电平时退化为切输入；成功后置位
 *       FLAG_IS_OUT 方向缓存。
 */
static inline int gpio_direction_output(unsigned gpio, int value)
{
    return gpiod_direction_output_raw(gpio_to_desc(gpio), value);
}

/**
 * @brief 为指定 GPIO 设置输入消抖时间。
 * @param[in] gpio     待设置的 GPIO 编号。
 * @param[in] debounce 消抖时间，单位微秒。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；芯片缺少 set 或
 *         set_debounce 回调返回负 ENOTSUPP；其余为芯片回调的负错误码。
 * @note 纯转发到 gpiod_set_debounce。
 */
static inline int gpio_set_debounce(unsigned gpio, unsigned debounce)
{
    return gpiod_set_debounce(gpio_to_desc(gpio), debounce);
}

/**
 * @brief 以"可能睡眠"方式读取 GPIO 原始电平
 *
 * 把编号换成描述符后转交 `gpiod_get_raw_value_cansleep()`，供经 I2C/SPI
 * 等会阻塞总线的扩展器使用。
 *
 * @param[in] gpio GPIO 编号
 * @return 原始物理电平，非 0 为高，不做低有效翻转
 */
static inline int gpio_get_value_cansleep(unsigned gpio)
{
    return gpiod_get_raw_value_cansleep(gpio_to_desc(gpio));
}

/**
 * @brief 以"可能睡眠"方式写入 GPIO 原始电平
 *
 * @param[in] gpio  GPIO 编号
 * @param[in] value 目标原始电平，非 0 为高，不做低有效翻转
 */
static inline void gpio_set_value_cansleep(unsigned gpio, int value)
{
    return gpiod_set_raw_value_cansleep(gpio_to_desc(gpio), value);
}

/**
 * @brief 读取指定 GPIO 的物理原始电平，供平台内联层转发。
 * @param[in] gpio 待读取的 GPIO 编号。
 * @return 物理线路电平，非 0 为高，不做低有效翻转；描述符为空返回 0。
 * @note 纯转发到 gpiod_get_raw_value；芯片标记可睡眠时在实现内触发
 *       WARN_ON 告警，经阻塞总线访问的控制器须改用
 *       gpio_get_value_cansleep。平台若持有恒在的控制器，本可在其自定义
 *       头文件中内联寄存器读写，通用实现不做内联。
 */
static inline int __gpio_get_value(unsigned gpio)
{
    return gpiod_get_raw_value(gpio_to_desc(gpio));
}

/**
 * @brief 写入指定 GPIO 的原始输出电平，供平台内联层转发。
 * @param[in] gpio  待设置的 GPIO 编号。
 * @param[in] value 目标原始电平，非 0 为高，不考虑低有效翻转。
 * @note 纯转发到 gpiod_set_raw_value；芯片标记可睡眠时在实现内触发 WARN_ON
 *       告警，经阻塞总线访问的控制器须改用 gpio_set_value_cansleep。
 */
static inline void __gpio_set_value(unsigned gpio, int value)
{
    return gpiod_set_raw_value(gpio_to_desc(gpio), value);
}

/**
 * @brief 查询指定 GPIO 的控制器访问过程是否可能睡眠。
 * @param[in] gpio 待查询的 GPIO 编号。
 * @return 非 0 表示该芯片经会睡眠的总线访问，0 表示可直接访问或描述符为空。
 * @note 纯转发到 gpiod_cansleep，即返回芯片的 can_sleep 字段。
 */
static inline int __gpio_cansleep(unsigned gpio)
{
    return gpiod_cansleep(gpio_to_desc(gpio));
}

/**
 * @brief 将指定 GPIO 映射为可申请的中断号。
 * @param[in] gpio 待映射的 GPIO 编号。
 * @return 成功返回对应中断号；描述符为空返回负 EINVAL；芯片缺少 to_irq
 *         回调返回负 ENXIO；其余为芯片回调的负错误码。
 * @note 纯转发到 gpiod_to_irq，实际换算由芯片的 to_irq 回调完成。
 */
static inline int __gpio_to_irq(unsigned gpio)
{
    return gpiod_to_irq(gpio_to_desc(gpio));
}

/**
 * @brief 一次性申请 GPIO 并按 GPIOF_ 标志完成初始配置。
 * @param[in] gpio  待申请的 GPIO 编号。
 * @param[in] flags GPIOF_ 系列配置标志位的按位组合。
 * @param[in] label 描述该 GPIO 用途的字符串，作为申请标签登记。
 * @return 成功返回 0；任一步失败返回负错误码，且已自动释放申请不留残留。
 * @note 实现位于 gpiolib-legacy.c：先 gpiod_request 占用，再依次落实开漏、
 *       开源、低有效位；按 GPIOF_DIR_IN 切输入，否则以 GPIOF_INIT_HIGH
 *       决定初始原始电平切输出；置位 GPIOF_EXPORT 时再导出到 sysfs，
 *       失败即回滚 gpiod_free。
 */
extern int  gpio_request_one(unsigned gpio, uint64_t flags, const char *label);
/**
 * @brief 以单条调用批量申请一组 GPIO。
 * @param[in] array 指向 gpio 记录数组首元素的指针，逐条读取编号、配置与标签。
 * @param[in] num   数组中记录的个数。
 * @return 全部成功返回 0；中途失败返回该次的负错误码，并逐项释放此前
 *         已成功申请的 GPIO。
 * @note 实现逐项调用 gpio_request_one；回滚只针对已成功项本身用 gpio_free，
 *       不会撤销失败项。
 */
extern int  gpio_request_array(const struct gpio *array, size_t num);
/**
 * @brief 以单条调用批量释放一组先前申请的 GPIO。
 * @param[in] array 指向 gpio 记录数组首元素的指针。
 * @param[in] num   数组中记录的个数。
 * @note 实现自前向后逐项调用 gpio_free，忽略各编号的实际释放结果。
 */
extern void gpio_free_array(const struct gpio *array, size_t num);

/*
 * A sysfs interface can be exported by individual drivers if they want,
 * but more typically is configured entirely from userspace.
 */
/**
 * @brief 把 GPIO 导出到 sysfs 供用户态访问
 *
 * 编号换成描述符后转交 `gpiod_export()`；通常由驱动在注册后显式调用，
 * 用户态配置路径一般不需要它。
 *
 * @param[in] gpio                 GPIO 编号
 * @param[in] direction_may_change 允许用户态改方向时置真，写入 `direction` 链接
 * @return 成功返回 0，否则为描述符转换或导出过程的负错误码
 */
static inline int gpio_export(unsigned gpio, bool direction_may_change)
{
    return gpiod_export(gpio_to_desc(gpio), direction_may_change);
}

/**
 * @brief 在指定设备的 sysfs 目录下为 GPIO 建立别名链接。
 * @param[in] dev  承载链接的设备对象。
 * @param[in] name 链接名称。
 * @param[in] gpio 被链接的 GPIO 编号。
 * @return 成功返回 0；失败返回负错误码。
 * @note 纯转发到 gpiod_export_link；该函数仅在 sysfs 支持启用面给出声明，
 *       本仓库没有其函数体，未启用时落到恒返回负 ENOSYS 的桩，
 *       属代码现状，本批仅登记不改。
 */
static inline int gpio_export_link(struct device *dev, const char *name, unsigned gpio)
{
    return gpiod_export_link(dev, name, gpio_to_desc(gpio));
}

/**
 * @brief 切换已导出 GPIO 在 sysfs 视图中的有效电平极性。
 * @param[in] gpio  待调整极性的 GPIO 编号。
 * @param[in] value 非 0 置为低有效，0 恢复高有效。
 * @return 成功返回 0；失败返回负错误码。
 * @note 纯转发到 gpiod_sysfs_set_active_low，仅对已导出到 sysfs 的线有效；
 *       其实现与 gpiod_export 同面，无函数体或未启用时为负 ENOSYS 桩，
 *       属代码现状，本批仅登记不改。
 */
static inline int gpio_sysfs_set_active_low(unsigned gpio, int value)
{
    return gpiod_sysfs_set_active_low(gpio_to_desc(gpio), value);
}

/**
 * @brief 撤销指定 GPIO 的 sysfs 导出。
 * @param[in] gpio 待取消导出的 GPIO 编号。
 * @note 纯转发到 gpiod_unexport；未启用 sysfs 支持时该目标为空桩，
 *       什么都不做。
 */
static inline void gpio_unexport(unsigned gpio)
{
    gpiod_unexport(gpio_to_desc(gpio));
}

#ifdef CONFIG_PINCTRL

/**
 * struct gpio_pin_range - pin range controlled by a gpio chip
 * @head: list for maintaining set of pin ranges, used internally
 * @pctldev: pinctrl device which handles corresponding pins
 * @range: actual range of pins controlled by a gpio controller
 */

/**
 * @struct gpio_pin_range
 * @brief GPIO 芯片所控制的一段引脚映射区间记录。
 * - node：挂入芯片 pin_ranges 链表的节点，内部使用。
 * - pctldev：处理对应引脚的引脚控制器设备对象。
 * - range：实际的 GPIO 到引脚编号映射区间描述。
 */
struct gpio_pin_range {
    list_head_t               node;
    pinctrl_device_t         *pctldev;
    struct pinctrl_gpio_range range;
};

/**
 * @brief 为指定芯片登记一段 GPIO 编号到引脚编号的映射区间。
 * @param[in] chip        待登记区间的 GPIO 芯片。
 * @param[in] pinctl_name 目标引脚控制器的设备名字符串。
 * @param[in] gpio_offset 区间在芯片编号空间内的起始偏移。
 * @param[in] pin_offset  区间在引脚控制器编号空间内的起始引脚偏移。
 * @param[in] npins       区间覆盖的引脚数量。
 * @return 成功返回 0；内存分配失败返回负 ENOMEM；查找或挂接区间失败返回
 *         其负错误码并释放区间对象。
 * @note 实现位于 drivers/gpio/gpiolib.c：以 gpio_offset 作区间 id，填充
 *       芯片指针、标签、base 加偏移的起始编号、pin_base 与数量，经
 *       pinctrl_find_and_add_gpio_range 取得控制器并挂接，最后把区间链入
 *       芯片的 pin_ranges 链表。
 */
int  gpiochip_add_pin_range(struct gpio_chip *chip, const char *pinctl_name, uint32_t gpio_offset, uint32_t pin_offset, uint32_t npins);
/**
 * @brief 为指定芯片登记一段按引脚组划分的 GPIO 到引脚映射。
 * @param[in] chip        待登记的 GPIO 芯片。
 * @param[in] pctldev     目标引脚控制器设备对象。
 * @param[in] gpio_offset 区间在芯片编号空间内的起始偏移。
 * @param[in] pin_group   引脚控制器中引脚组的名称。
 * @return 成功返回 0；内存分配失败返回负 ENOMEM。
 * @note 实现以 gpio_offset 作区间 id 填充后调用 pinctrl_add_gpio_range 挂入
 *       控制器，再链入芯片 pin_ranges 链表；本应查询引脚组引脚集合与数量
 *       的分支留在恒为假的预处理分支中未启用，区间数量因此保持 0，
 *       属代码现状，本批仅登记不改。
 */
int  gpiochip_add_pingroup_range(struct gpio_chip *chip, pinctrl_device_t *pctldev, uint32_t gpio_offset, const char *pin_group);
/**
 * @brief 摘除指定芯片登记的全部 GPIO 与引脚映射区间。
 * @param[in] chip 待清理的 GPIO 芯片。
 * @note 实现在芯片 pin_ranges 链表上安全迭代：逐个摘链、调用
 *       pinctrl_remove_gpio_range 解除控制器侧挂接，再释放区间对象内存。
 */
void gpiochip_remove_pin_ranges(struct gpio_chip *chip);

#else

/**
 * @brief 未启用引脚控制器时登记 GPIO 引脚区间的恒零桩。
 * @param[in] chip        待登记的 GPIO 芯片；本实现不使用。
 * @param[in] pinctl_name 引脚控制器设备名；本实现不使用。
 * @param[in] gpio_offset 区间起始 GPIO 偏移；本实现不使用。
 * @param[in] pin_offset  区间起始引脚偏移；本实现不使用。
 * @param[in] npins       区间引脚数量；本实现不使用。
 * @return 恒返回 0，假装登记成功。
 * @note 空桩，不建立任何 GPIO 与引脚映射关系。
 */
static inline int gpiochip_add_pin_range(struct gpio_chip *chip, const char *pinctl_name, uint32_t gpio_offset, uint32_t pin_offset, uint32_t npins)
{
    return 0;
}

/**
 * @brief 未启用引脚控制器时登记引脚组映射区间的恒零桩。
 * @param[in] chip        待登记的 GPIO 芯片；本实现不使用。
 * @param[in] pctldev     引脚控制器设备对象；本实现不使用。
 * @param[in] gpio_offset 区间起始 GPIO 偏移；本实现不使用。
 * @param[in] pin_group   引脚组名称；本实现不使用。
 * @return 恒返回 0，假装登记成功。
 * @note 空桩，不建立任何 GPIO 与引脚映射关系。
 */
static inline int gpiochip_add_pingroup_range(struct gpio_chip *chip, pinctrl_device_t *pctldev, uint32_t gpio_offset, const char *pin_group)
{
    return 0;
}

/**
 * @brief 未启用引脚控制器时摘除全部映射区间的空桩。
 * @param[in] chip 待清理的 GPIO 芯片；本实现不使用。
 * @note 空桩，函数体为空，不摘除也不释放任何对象。
 */
static inline void gpiochip_remove_pin_ranges(struct gpio_chip *chip) {}

#endif /* CONFIG_PINCTRL */

/**
 * @brief 把所有已注册 GPIO 芯片及其已申请线路的状态打印到 seq_file。
 * @param[in] s 接收输出的 seq_file 会话对象。
 * @return 恒返回 0。
 * @note 实现遍历 gpio_chips 链表，按芯片输出编号区间、父设备的总线与名字、
 *       标签及可睡眠标记，再调用芯片 dbg_show 回调；无回调时默认逐线打印
 *       已申请线的方向、电平、中断映射与标志位。
 */
int gpiolib_dump(struct seq_file *s);

#else  /* !CONFIG_GPIOLIB */

static inline bool gpio_is_valid(int number)
{
    /* only non-negative numbers are valid */
    return number >= 0;
}

/* platforms that don't directly support access to GPIOs through I2C, SPI,
 * or other blocking infrastructure can use these wrappers.
 */

/**
 * @brief 未启用 GPIOLIB 时查询 GPIO 访问是否可能睡眠
 *
 * @param[in] gpio GPIO 编号，本实现未使用
 * @return 恒为 0，即认为可直接访问
 */
static inline int gpio_cansleep(unsigned gpio)
{
    return 0;
}

/**
 * @brief 未启用 GPIOLIB 时以可睡眠方式读取 GPIO
 *
 * 声明可能睡眠后转交 `__gpio_get_value()`，由平台内联层完成实际读取。
 *
 * @param[in] gpio GPIO 编号
 * @return 原始物理电平，非 0 为高；平台未提供实现时通常为 0
 */
static inline int gpio_get_value_cansleep(unsigned gpio)
{
    might_sleep();
    return __gpio_get_value(gpio);
}

/**
 * @brief 未启用 GPIOLIB 时以可睡眠方式写入 GPIO
 *
 * @param[in] gpio  GPIO 编号
 * @param[in] value 目标原始电平，非 0 为高
 */
static inline void gpio_set_value_cansleep(unsigned gpio, int value)
{
    might_sleep();
    __gpio_set_value(gpio, value);
}

#endif /* !CONFIG_GPIOLIB */

#endif /* _ASM_GENERIC_GPIO_H */
