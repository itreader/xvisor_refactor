/**
 * @file drivers/include/linux/gpio/consumer.h
 * @brief 中文简要说明
 */
#ifndef __LINUX_GPIO_CONSUMER_H
#define __LINUX_GPIO_CONSUMER_H

#include <linux/bug.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/kernel.h>

struct device;

/**
 * @struct gpio_desc
 * @brief GPIO 描述符的不透明类型，是优于旧整数编号句柄的 GPIO 句柄。
 *
 * 描述符经 gpiod_get 系列接口取得，成员布局只在 GPIO 库内部头文件中可见。
 * 与整数编号不同，指向 gpio_desc 的指针在该 GPIO 被释放之前保证有效。
 */
struct gpio_desc;

#define GPIOD_FLAGS_BIT_DIR_SET BIT(0)
#define GPIOD_FLAGS_BIT_DIR_OUT BIT(1)
#define GPIOD_FLAGS_BIT_DIR_VAL BIT(2)

/**
 * @brief 取得描述符时可附带执行的方向与初始输出值配置枚举。
 *
 * 该枚举传给 gpiod_get 系列接口，在占用 GPIO 后一并完成初始化；四个取值
 * 互斥，由下文三个方向位组合而来，不可再按位或叠加出新语义。
 * - GPIOD_ASIS：值为 0，不配置方向，保持引脚现状。
 * - GPIOD_IN：仅置方向有效位，配置为输入。
 * - GPIOD_OUT_LOW：方向有效位加输出位，配置为输出且初始逻辑低电平。
 * - GPIOD_OUT_HIGH：再叠加输出值位，配置为输出且初始逻辑高电平。
 */
enum gpiod_flags {
    GPIOD_ASIS     = 0,
    GPIOD_IN       = GPIOD_FLAGS_BIT_DIR_SET,
    GPIOD_OUT_LOW  = GPIOD_FLAGS_BIT_DIR_SET | GPIOD_FLAGS_BIT_DIR_OUT,
    GPIOD_OUT_HIGH = GPIOD_FLAGS_BIT_DIR_SET | GPIOD_FLAGS_BIT_DIR_OUT | GPIOD_FLAGS_BIT_DIR_VAL,
};

#ifdef CONFIG_GPIOLIB

/* Acquire and dispose GPIOs */
/**
 * @brief 按连接名取得 GPIO 描述符，可选完成方向初始化（供宏转接）。
 * @param[in] dev    GPIO 使用者设备，空指针表示系统全局 GPIO。
 * @param[in] con_id GPIO 在使用者内部的功能连接名，兼作申请标签。
 * @param[in] flags  取得后一并生效的方向与初始输出值配置。
 * @return 成功返回描述符指针；功能未分配 GPIO 返回带负 ENOENT 的错误指针，
 *         其余失败返回对应 IS_ERR 错误指针。
 * @note 实现转接到 gpiod_get_index 并固定取序号 0；文件末尾的变参宏把
 *       省略方向标志的旧式调用折叠到本接口并补 flags 为 0。
 */
struct gpio_desc *__must_check __gpiod_get(struct device *dev, const char *con_id, enum gpiod_flags flags);
/**
 * @brief 取得某功能内第 idx 个 GPIO 描述符，可选完成方向初始化。
 * @param[in] dev    GPIO 使用者设备，空指针表示系统全局 GPIO。
 * @param[in] con_id 功能连接名。
 * @param[in] idx    功能内 GPIO 的索引，自 0 起。
 * @param[in] flags  方向与初始输出值配置，见 gpiod_flags。
 * @return 成功返回描述符指针；未分配返回带负 ENOENT 的错误指针；解析、
 *         占用或方向配置失败返回对应 IS_ERR 错误指针。
 * @note 实现按设备树、ACPI、板级查找表的次序解析连接名，命中后先
 *       gpiod_request 占用并落实低有效、开漏、开源属性，再按 flags 设置
 *       方向；方向设置失败会 gpiod_put 回滚并返回错误指针。
 */
struct gpio_desc *__must_check __gpiod_get_index(struct device *dev, const char *con_id, uint32_t idx, enum gpiod_flags flags);
/**
 * @brief 取得可选的 GPIO 描述符，未分配不视为错误。
 * @param[in] dev    GPIO 使用者设备，可空。
 * @param[in] con_id 功能连接名。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；功能未分配该 GPIO 时返回空指针；其余失败
 *         返回 IS_ERR 错误指针。
 * @note 实现转接到 gpiod_get_index_optional 并固定序号 0，仅把负 ENOENT
 *       错误指针转换为空指针返回。
 */
struct gpio_desc *__must_check __gpiod_get_optional(struct device *dev, const char *con_id, enum gpiod_flags flags);
/**
 * @brief 取得多索引功能中第 index 个可选 GPIO 描述符。
 * @param[in] dev    GPIO 使用者设备，可空。
 * @param[in] con_id 功能连接名。
 * @param[in] index  功能内 GPIO 的索引。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；未分配返回空指针；其余失败返回 IS_ERR
 *         错误指针。
 * @note 实现调用 gpiod_get_index 后仅把负 ENOENT 错误指针转换为空指针，
 *       其他错误码原样透传。
 */
struct gpio_desc *__must_check __gpiod_get_index_optional(struct device *dev, const char *con_id, uint32_t index, enum gpiod_flags flags);
/**
 * @brief 释放由 gpiod_get 系列取得的 GPIO 描述符。
 * @param[in] desc 待释放的描述符；调用之后不得再使用该指针。
 * @note 实现转接到 gpiod_free：先解除 sysfs 导出，在 gpio_lock 临界区内
 *       调用芯片 free 回调并清除低有效、申请占用、开漏、开源标志，随后
 *       归还芯片模块引用；对未持有描述符的多余释放只在调试配置下告警。
 */
void                           gpiod_put(struct gpio_desc *desc);

/**
 * @brief 以设备资源托管方式取得 GPIO 描述符，设备卸载时自动释放。
 * @param[in] dev    GPIO 使用者设备。
 * @param[in] con_id 功能连接名。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；失败返回 IS_ERR 错误指针。
 * @note 启用 GPIO 库的面上仅有外部声明，本仓库内没有实现体，链接依赖由
 *       驱动侧配置决定，属代码现状，本批仅登记不改。
 */
struct gpio_desc *__must_check __devm_gpiod_get(struct device *dev, const char *con_id, enum gpiod_flags flags);
/**
 * @brief 托管方式取得多索引功能中第 idx 个 GPIO 描述符。
 * @param[in] dev    GPIO 使用者设备。
 * @param[in] con_id 功能连接名。
 * @param[in] idx    功能内 GPIO 的索引。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；失败返回 IS_ERR 错误指针。
 * @note 仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
struct gpio_desc *__must_check __devm_gpiod_get_index(struct device *dev, const char *con_id, uint32_t idx, enum gpiod_flags flags);
/**
 * @brief 托管方式取得可选 GPIO 描述符，未分配返回空指针。
 * @param[in] dev    GPIO 使用者设备。
 * @param[in] con_id 功能连接名。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；未分配返回空指针；其余失败返回 IS_ERR
 *         错误指针。
 * @note 仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
struct gpio_desc *__must_check __devm_gpiod_get_optional(struct device *dev, const char *con_id, enum gpiod_flags flags);
/**
 * @brief 托管方式取得多索引功能中第 index 个可选 GPIO 描述符。
 * @param[in] dev    GPIO 使用者设备。
 * @param[in] con_id 功能连接名。
 * @param[in] index  功能内 GPIO 的索引。
 * @param[in] flags  方向与初始输出值配置。
 * @return 成功返回描述符指针；未分配返回空指针；其余失败返回 IS_ERR
 *         错误指针。
 * @note 仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
struct gpio_desc *__must_check __devm_gpiod_get_index_optional(struct device *dev, const char *con_id, uint32_t index, enum gpiod_flags flags);
/**
 * @brief 主动释放此前托管登记的 GPIO 描述符。
 * @param[in] dev  登记该资源的设备对象。
 * @param[in] desc 待释放的描述符；调用之后不得再使用。
 * @note 仅有外部声明而无实现体，属代码现状，本批仅登记不改。
 */
void                           devm_gpiod_put(struct device *dev, struct gpio_desc *desc);

/**
 * @brief 读取 GPIO 当前的方向。
 * @param[in] desc 待查询的描述符，只读使用。
 * @return 输入方向归一返回 1，输出方向返回 0；芯片缺少 get_direction
 *         回调返回负 EINVAL；其余为回调返回值。
 * @note 实现调用芯片回调并把结果回写 FLAG_IS_OUT 缓存位，正数一律折算
 *       为 1；本函数不对描述符或其芯片做空指针检查，未绑定的芯片会直接
 *       解引用，属代码现状，本批仅登记不改。芯片可睡眠时本函数可能睡眠。
 */
int gpiod_get_direction(const struct gpio_desc *desc);
/**
 * @brief 将 GPIO 配置为输入方向。
 * @param[in] desc 待设置的描述符。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；芯片缺少 get 或
 *         direction_input 回调返回负 EIO；其余为回调的负错误码。
 * @note 实现在调用芯片 direction_input 回调成功后清除 FLAG_IS_OUT 缓存位。
 */
int gpiod_direction_input(struct gpio_desc *desc);
/**
 * @brief 将 GPIO 配置为输出方向并按逻辑值写入初始电平。
 * @param[in] desc  待设置的描述符。
 * @param[in] value 初始逻辑输出值，非 0 表示逻辑有效，考虑低有效翻转。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；其余透传原始版
 *         方向设置的错误码。
 * @note 实现先按 FLAG_ACTIVE_LOW 取反 value，再转调
 *       gpiod_direction_output_raw；后者会拒绝已用作 IRQ 的线，并把开漏
 *       请求高、开源请求低两种非法驱动退化为切输入。
 */
int gpiod_direction_output(struct gpio_desc *desc, int value);
/**
 * @brief 将 GPIO 配置为输出方向并按原始电平写入初始值。
 * @param[in] desc  待设置的描述符。
 * @param[in] value 初始原始输出电平，不做低有效翻转。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；该线已锁作 IRQ 或
 *         芯片缺少 set、direction_output 回调返回负 EIO；其余为回调错误码。
 * @note 实现成功后置位 FLAG_IS_OUT 方向缓存；物理线路电平即 value 本身。
 */
int gpiod_direction_output_raw(struct gpio_desc *desc, int value);

/* Value get/set from non-sleeping context */
/**
 * @brief 在不可睡眠上下文中读取 GPIO 的逻辑值。
 * @param[in] desc 待读取的描述符，只读使用。
 * @return 逻辑值：置位低有效标志时对物理线路电平取反返回；描述符为空
 *         返回 0。
 * @note 实现读取原始电平后按 FLAG_ACTIVE_LOW 翻转；芯片标记可睡眠时触发
 *       WARN_ON 告警，此类控制器应改用 cansleep 变体。
 */
int  gpiod_get_value(const struct gpio_desc *desc);
/**
 * @brief 在不可睡眠上下文中写入 GPIO 的逻辑值。
 * @param[in] desc  待写入的描述符。
 * @param[in] value 逻辑输出值，非 0 表示逻辑有效，考虑低有效翻转。
 * @note 实现按 FLAG_ACTIVE_LOW 决定是否翻转后转原始写路径；开漏与开源
 *       引脚通过切换输入输出方向模拟，其余直接调用芯片 set 回调；
 *       描述符为空时静默返回，芯片可睡眠时触发 WARN_ON 告警。
 */
void gpiod_set_value(struct gpio_desc *desc, int value);
/**
 * @brief 在不可睡眠上下文中读取 GPIO 的物理原始电平。
 * @param[in] desc 待读取的描述符，只读使用。
 * @return 物理线路电平，非 0 为高，不做低有效翻转；描述符为空返回 0。
 * @note 实现在芯片缺少 get 回调时返回假低电平；芯片可睡眠时触发 WARN_ON
 *       告警，此类控制器应改用 cansleep 变体。
 */
int  gpiod_get_raw_value(const struct gpio_desc *desc);
/**
 * @brief 在不可睡眠上下文中写入 GPIO 的物理原始电平。
 * @param[in] desc  待写入的描述符。
 * @param[in] value 原始输出电平，非 0 为高，不做低有效翻转。
 * @note 实现按标志位分派：开漏走方向切换模拟，开源走方向切换模拟，其余
 *       直接调用芯片 set 回调；描述符为空时静默返回，芯片可睡眠时
 *       触发 WARN_ON 告警。
 */
void gpiod_set_raw_value(struct gpio_desc *desc, int value);

/* Value get/set from sleeping context */
/**
 * @brief 在可睡眠上下文中读取 GPIO 的逻辑值。
 * @param[in] desc 待读取的描述符，只读使用。
 * @return 逻辑值：置位低有效标志时对原始电平取反返回；描述符为空返回 0。
 * @note 实现先声明可能睡眠，再读原始电平并按 FLAG_ACTIVE_LOW 翻转；
 *       适用于经 I2C、SPI 等阻塞总线访问的扩展器芯片。
 */
int  gpiod_get_value_cansleep(const struct gpio_desc *desc);
/**
 * @brief 在可睡眠上下文中写入 GPIO 的逻辑值。
 * @param[in] desc  待写入的描述符。
 * @param[in] value 逻辑输出值，非 0 表示逻辑有效，考虑低有效翻转。
 * @note 实现声明可能睡眠后按 FLAG_ACTIVE_LOW 翻转，再走原始写路径；
 *       描述符为空时静默返回，不做芯片可睡眠告警。
 */
void gpiod_set_value_cansleep(struct gpio_desc *desc, int value);
/**
 * @brief 在可睡眠上下文中读取 GPIO 的物理原始电平。
 * @param[in] desc 待读取的描述符，只读使用。
 * @return 物理线路电平，非 0 为高，不做低有效翻转；描述符为空返回 0。
 * @note 实现先声明可能睡眠再转内部原始读路径，适用于阻塞总线控制器。
 */
int  gpiod_get_raw_value_cansleep(const struct gpio_desc *desc);
/**
 * @brief 在可睡眠上下文中写入 GPIO 的物理原始电平。
 * @param[in] desc  待写入的描述符。
 * @param[in] value 原始输出电平，非 0 为高，不做低有效翻转。
 * @note 实现声明可能睡眠后转内部原始写路径，开漏开源仍按方向切换模拟；
 *       描述符为空时静默返回。
 */
void gpiod_set_raw_value_cansleep(struct gpio_desc *desc, int value);

/**
 * @brief 为 GPIO 设置输入消抖时间。
 * @param[in] desc     待设置的描述符。
 * @param[in] debounce 消抖时间，单位微秒。
 * @return 成功返回 0；描述符或其芯片为空返回负 EINVAL；芯片缺少 set 或
 *         set_debounce 回调返回负 ENOTSUPP；其余为回调的负错误码。
 */
int gpiod_set_debounce(struct gpio_desc *desc, unsigned debounce);

/**
 * @brief 判断 GPIO 是否被标记为低有效。
 * @param[in] desc 待测试的描述符，只读使用。
 * @return 置位 FLAG_ACTIVE_LOW 标志返回 1，否则返回 0。
 * @note 实现直接对描述符标志位做原子测试，不做空指针检查。
 */
int gpiod_is_active_low(const struct gpio_desc *desc);
/**
 * @brief 报告访问该 GPIO 是否可能睡眠。
 * @param[in] desc 待查询的描述符，只读使用。
 * @return 芯片的 can_sleep 字段值，非 0 表示可能睡眠；描述符为空返回 0。
 */
int gpiod_cansleep(const struct gpio_desc *desc);

/**
 * @brief 返回该 GPIO 对应的中断号。
 * @param[in] desc 待映射的描述符，应当已申请占用，只读使用。
 * @return 成功返回中断号；描述符为空返回负 EINVAL；芯片缺少 to_irq 回调
 *         返回负 ENXIO；其余为回调的负错误码。
 */
int gpiod_to_irq(const struct gpio_desc *desc);

/* Convert between the old gpio_ and new gpiod_ interfaces */
/**
 * @brief 把旧式整数编号换算为 GPIO 描述符指针。
 * @param[in] gpio 待换算的 GPIO 编号。
 * @return 成功返回指向静态描述符表元素的指针；编号非法时告警并返回
 *         空指针（注意不是错误指针）。
 * @note 实现位于 gpiolib.c：合法编号直接取全局 gpio_desc 表下标，表项
 *       常驻，不增加引用。
 */
struct gpio_desc *gpio_to_desc(unsigned gpio);
/**
 * @brief 把 GPIO 描述符指针换算回整数编号空间。
 * @param[in] desc 待换算的描述符，只读使用。
 * @return 该描述符对应的整数编号。
 * @note 实现为描述符指针减全局表首元素的下标运算，不做任何合法性检查，
 *       越界或伪造指针会得到任意数值。
 */
int               desc_to_gpio(const struct gpio_desc *desc);

#else  /* CONFIG_GPIOLIB */

/**
 * @brief 无 GPIO 库时取得描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针，表示接口未实现。
 * @note 空桩，不做任何查找或分配。
 */
static inline struct gpio_desc *__must_check __gpiod_get(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时按索引取得描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] idx    GPIO 索引；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针，表示接口未实现。
 * @note 空桩，不做任何查找或分配。
 */
static inline struct gpio_desc *__must_check __gpiod_get_index(struct device *dev, const char *con_id, uint32_t idx, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时取得可选描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针，连空指针形式的未分配都不表示。
 * @note 空桩，本面上不可能有 GPIO 被分配。
 */
static inline struct gpio_desc *__must_check __gpiod_get_optional(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 未启用 GPIOLIB 时可选获取指定索引描述符的桩
 *
 * @param[in] dev    申请 GPIO 的消费设备，本实现未使用
 * @param[in] con_id 连接标识，本实现未使用
 * @param[in] index  同一连接器内的索引，本实现未使用
 * @param[in] flags  方向与偏置请求标志，本实现未使用
 * @return 恒为 `ERR_PTR(-ENOSYS)`，与"资源不存在返回 NULL"的可选语义不同
 */
static inline struct gpio_desc *__must_check
__gpiod_get_index_optional(struct device *dev, const char *con_id, uint32_t index, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时释放描述符的空桩。
 * @param[in] desc 待释放的描述符；本实现不使用。
 * @note 空桩：先声明可能睡眠，再触发一次 WARN_ON 告警，因为本面上 GPIO
 *       不可能曾被申请，无任何真实释放动作。
 */
static inline void gpiod_put(struct gpio_desc *desc)
{
    might_sleep();

    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时托管取得描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针，表示接口未实现。
 * @note 空桩，本面没有设备资源管理框架的支持实现。
 */
static inline struct gpio_desc *__must_check __devm_gpiod_get(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时托管按索引取得描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] idx    GPIO 索引；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针，表示接口未实现。
 * @note 空桩，不做任何查找或分配。
 */
static inline struct gpio_desc *__must_check __devm_gpiod_get_index(struct device *dev, const char *con_id, uint32_t idx, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时托管取得可选描述符的恒失败空桩。
 * @param[in] dev    使用者设备；本实现不使用。
 * @param[in] con_id 功能连接名；本实现不使用。
 * @param[in] flags  方向与初始输出值配置；本实现不使用。
 * @return 恒返回带负 ENOSYS 的错误指针。
 * @note 空桩，本面上不可能有 GPIO 被分配。
 */
static inline struct gpio_desc *__must_check __devm_gpiod_get_optional(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 未启用 GPIOLIB 时可选的托管获取描述符桩
 *
 * @param[in] dev    登记资源的设备，本实现未使用
 * @param[in] con_id 连接标识，本实现未使用
 * @param[in] index  同一连接器内的索引，本实现未使用
 * @param[in] flags  方向与偏置请求标志，本实现未使用
 * @return 恒为 `ERR_PTR(-ENOSYS)`
 */
static inline struct gpio_desc *__must_check
__devm_gpiod_get_index_optional(struct device *dev, const char *con_id, uint32_t index, enum gpiod_flags flags)
{
    return ERR_PTR(-ENOSYS);
}

/**
 * @brief 无 GPIO 库时托管释放描述符的空桩。
 * @param[in] dev  持有资源的设备对象；本实现不使用。
 * @param[in] desc 待释放的描述符；本实现不使用。
 * @note 空桩：声明可能睡眠后触发一次 WARN_ON 告警，无任何释放动作。
 */
static inline void devm_gpiod_put(struct device *dev, struct gpio_desc *desc)
{
    might_sleep();

    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时查询方向的恒失败空桩。
 * @param[in] desc 待查询的描述符；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现。
 * @note 空桩，先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int gpiod_get_direction(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -ENOSYS;
}

/**
 * @brief 无 GPIO 库时设置输入方向的恒失败空桩。
 * @param[in] desc 待设置的描述符；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现。
 * @note 空桩，先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int gpiod_direction_input(struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -ENOSYS;
}

/**
 * @brief 无 GPIO 库时设置输出方向的恒失败空桩。
 * @param[in] desc  待设置的描述符；本实现不使用。
 * @param[in] value 初始输出值；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现。
 * @note 空桩，先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int gpiod_direction_output(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -ENOSYS;
}

/**
 * @brief 无 GPIO 库时设置输出方向原始版的恒失败空桩。
 * @param[in] desc  待设置的描述符；本实现不使用。
 * @param[in] value 初始原始输出值；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现。
 * @note 空桩，先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int gpiod_direction_output_raw(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -ENOSYS;
}

/**
 * @brief 无 GPIO 库时读取逻辑值的恒零空桩。
 * @param[in] desc 待读取的描述符；本实现不使用。
 * @return 恒返回 0，即永远读出低电平。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位，不返回错误码。
 */
static inline int gpiod_get_value(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时写入逻辑值的空桩。
 * @param[in] desc  待写入的描述符；本实现不使用。
 * @param[in] value 目标逻辑值；本实现不使用。
 * @note 空桩，函数体只触发一次 WARN_ON 告警，无任何写动作。
 */
static inline void gpiod_set_value(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时读取原始电平的恒零空桩。
 * @param[in] desc 待读取的描述符；本实现不使用。
 * @return 恒返回 0，即永远读出低电平。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位。
 */
static inline int gpiod_get_raw_value(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时写入原始电平的空桩。
 * @param[in] desc  待写入的描述符；本实现不使用。
 * @param[in] value 目标原始电平；本实现不使用。
 * @note 空桩，函数体只触发一次 WARN_ON 告警，无任何写动作。
 */
static inline void gpiod_set_raw_value(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时在可睡眠上下文读取逻辑值的恒零空桩。
 * @param[in] desc 待读取的描述符；本实现不使用。
 * @return 恒返回 0，即永远读出低电平。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位。
 */
static inline int gpiod_get_value_cansleep(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时在可睡眠上下文写入逻辑值的空桩。
 * @param[in] desc  待写入的描述符；本实现不使用。
 * @param[in] value 目标逻辑值；本实现不使用。
 * @note 空桩，函数体只触发一次 WARN_ON 告警，无任何写动作。
 */
static inline void gpiod_set_value_cansleep(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时在可睡眠上下文读取原始电平的恒零空桩。
 * @param[in] desc 待读取的描述符；本实现不使用。
 * @return 恒返回 0，即永远读出低电平。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位。
 */
static inline int gpiod_get_raw_value_cansleep(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时在可睡眠上下文写入原始电平的空桩。
 * @param[in] desc  待写入的描述符；本实现不使用。
 * @param[in] value 目标原始电平；本实现不使用。
 * @note 空桩，函数体只触发一次 WARN_ON 告警，无任何写动作。
 */
static inline void gpiod_set_raw_value_cansleep(struct gpio_desc *desc, int value)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
}

/**
 * @brief 无 GPIO 库时设置消抖时间的恒失败空桩。
 * @param[in] desc     待设置的描述符；本实现不使用。
 * @param[in] debounce 消抖时间，单位微秒；本实现不使用。
 * @return 恒返回负 ENOSYS，表示接口未实现。
 * @note 空桩，先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int gpiod_set_debounce(struct gpio_desc *desc, unsigned debounce)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -ENOSYS;
}

/**
 * @brief 无 GPIO 库时判断低有效标志的恒零空桩。
 * @param[in] desc 待测试的描述符；本实现不使用。
 * @return 恒返回 0，即认为引脚高有效。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位。
 */
static inline int gpiod_is_active_low(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时查询可睡眠属性的恒零空桩。
 * @param[in] desc 待查询的描述符；本实现不使用。
 * @return 恒返回 0，即认为不需要睡眠容忍。
 * @note 空桩：先触发一次 WARN_ON 告警再返回零值占位。
 */
static inline int gpiod_cansleep(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return 0;
}

/**
 * @brief 无 GPIO 库时映射中断号的恒失败空桩。
 * @param[in] desc 待映射的描述符；本实现不使用。
 * @return 恒返回负 EINVAL，表示映射永远失败。
 * @note 空桩：先触发一次 WARN_ON 告警再返回错误码，注意返回的是负 EINVAL
 *       而非负 ENOSYS。
 */
static inline int gpiod_to_irq(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -EINVAL;
}

/**
 * @brief 无 GPIO 库时编号换描述符的恒失败空桩。
 * @param[in] gpio 待换算的编号；本实现不使用。
 * @return 恒返回带负 EINVAL 的错误指针，即任何编号都换不出描述符。
 * @note 空桩；与启用库面上非法编号返回空指针的约定不同，本面返回错误
 *       指针，调用方的判空检查在本面并不能拦住失败。
 */
static inline struct gpio_desc *gpio_to_desc(unsigned gpio)
{
    return ERR_PTR(-EINVAL);
}

/**
 * @brief 无 GPIO 库时描述符换编号的恒失败空桩。
 * @param[in] desc 待换算的描述符；本实现不使用。
 * @return 恒返回负 EINVAL，表示换算永远失败。
 * @note 空桩：先触发一次 WARN_ON 告警再返回错误码。
 */
static inline int desc_to_gpio(const struct gpio_desc *desc)
{
    /* GPIO can never have been requested */
    WARN_ON(1);
    return -EINVAL;
}

#endif /* CONFIG_GPIOLIB */

/*
 * Vararg-hacks! This is done to transition the kernel to always pass
 * the options flags argument to the below functions. During a transition
 * phase these vararg macros make both old-and-newstyle code compile,
 * but when all calls to the elder API are removed, these should go away
 * and the __gpiod_get() etc functions above be renamed just gpiod_get()
 * etc.
 */
#define __gpiod_get(dev, con_id, flags, ...)                            __gpiod_get(dev, con_id, flags)
#define gpiod_get(varargs...)                                           __gpiod_get(varargs, 0)
#define __gpiod_get_index(dev, con_id, index, flags, ...)               __gpiod_get_index(dev, con_id, index, flags)
#define gpiod_get_index(varargs...)                                     __gpiod_get_index(varargs, 0)
#define __gpiod_get_optional(dev, con_id, flags, ...)                   __gpiod_get_optional(dev, con_id, flags)
#define gpiod_get_optional(varargs...)                                  __gpiod_get_optional(varargs, 0)
#define __gpiod_get_index_optional(dev, con_id, index, flags, ...)      __gpiod_get_index_optional(dev, con_id, index, flags)
#define gpiod_get_index_optional(varargs...)                            __gpiod_get_index_optional(varargs, 0)
#define __devm_gpiod_get(dev, con_id, flags, ...)                       __devm_gpiod_get(dev, con_id, flags)
#define devm_gpiod_get(varargs...)                                      __devm_gpiod_get(varargs, 0)
#define __devm_gpiod_get_index(dev, con_id, index, flags, ...)          __devm_gpiod_get_index(dev, con_id, index, flags)
#define devm_gpiod_get_index(varargs...)                                __devm_gpiod_get_index(varargs, 0)
#define __devm_gpiod_get_optional(dev, con_id, flags, ...)              __devm_gpiod_get_optional(dev, con_id, flags)
#define devm_gpiod_get_optional(varargs...)                             __devm_gpiod_get_optional(varargs, 0)
#define __devm_gpiod_get_index_optional(dev, con_id, index, flags, ...) __devm_gpiod_get_index_optional(dev, con_id, index, flags)
#define devm_gpiod_get_index_optional(varargs...)                       __devm_gpiod_get_index_optional(varargs, 0)

#if IS_ENABLED(CONFIG_GPIOLIB) && IS_ENABLED(CONFIG_GPIO_SYSFS)

/**
 * @brief 把 GPIO 导出到 sysfs 供用户态按文件访问。
 * @param[in] desc                 待导出的描述符，应当已申请占用。
 * @param[in] direction_may_change 是否允许用户态随后改变方向。
 * @return 成功返回 0；失败返回负错误码。
 * @note 该原型仅在 GPIO 库与 GPIO sysfs 同时启用时可见，本仓库没有对应
 *       实现体，属代码现状，本批仅登记不改。
 */
int  gpiod_export(struct gpio_desc *desc, bool direction_may_change);
/**
 * @brief 在指定设备目录下建立指向已导出 GPIO 的符号链接。
 * @param[in] dev  承载链接的设备对象。
 * @param[in] name 链接名称。
 * @param[in] desc 被链接的 GPIO 描述符。
 * @return 成功返回 0；失败返回负错误码。
 * @note 与 gpiod_export 同面，仅有声明而无实现体，
 *       属代码现状，本批仅登记不改。
 */
int  gpiod_export_link(struct device *dev, const char *name, struct gpio_desc *desc);
/**
 * @brief 调整已导出 GPIO 在 sysfs 视图中的有效电平极性。
 * @param[in] desc  待调整的描述符，必须已导出。
 * @param[in] value 非 0 置为低有效，0 恢复高有效。
 * @return 成功返回 0；失败返回负错误码。
 * @note 与 gpiod_export 同面，仅有声明而无实现体，
 *       属代码现状，本批仅登记不改。
 */
int  gpiod_sysfs_set_active_low(struct gpio_desc *desc, int value);
/**
 * @brief 撤销 GPIO 的 sysfs 导出。
 * @param[in] desc 待取消导出的描述符。
 * @note 与 gpiod_export 同面，仅有声明而无实现体，
 *       属代码现状，本批仅登记不改。
 */
void gpiod_unexport(struct gpio_desc *desc);

#else  /* CONFIG_GPIOLIB && CONFIG_GPIO_SYSFS */

/**
 * @brief 未启用 sysfs 支持时导出 GPIO 的恒失败空桩。
 * @param[in] desc                 待导出的描述符；本实现不使用。
 * @param[in] direction_may_change 是否允许改变方向；本实现不使用。
 * @return 恒返回负 ENOSYS，表示导出永远失败。
 * @note 空桩，不创建任何用户态节点。
 */
static inline int gpiod_export(struct gpio_desc *desc, bool direction_may_change)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 sysfs 支持时建立别名链接的恒失败空桩。
 * @param[in] dev  设备对象；本实现不使用。
 * @param[in] name 链接名称；本实现不使用。
 * @param[in] desc 被链接的描述符；本实现不使用。
 * @return 恒返回负 ENOSYS，表示建立链接永远失败。
 * @note 空桩。
 */
static inline int gpiod_export_link(struct device *dev, const char *name, struct gpio_desc *desc)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 sysfs 支持时调整有效极性的恒失败空桩。
 * @param[in] desc  待调整的描述符；本实现不使用。
 * @param[in] value 目标极性；本实现不使用。
 * @return 恒返回负 ENOSYS，表示调整永远失败。
 * @note 空桩。
 */
static inline int gpiod_sysfs_set_active_low(struct gpio_desc *desc, int value)
{
    return -ENOSYS;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline void gpiod_unexport(struct gpio_desc *desc) {}

#endif /* CONFIG_GPIOLIB && CONFIG_GPIO_SYSFS */

#endif
