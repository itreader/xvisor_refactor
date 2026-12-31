/**
 * @file pwm.h
 * @brief PWM（脉宽调制）子系统兼容层头文件
 *
 * 声明 PWM 设备的申请与释放、周期/占空比配置、启停输出、极性设置等接口，并定义
 * pwm_device、pwm_chip、pwm_ops 与 pwm_lookup 等核心数据结构。启用 CONFIG_PWM 时
 * 由具体驱动实现；未启用时提供返回固定错误码的静态内联桩，使调用方无需条件编译。
 */

#ifndef __LINUX_PWM_H
#define __LINUX_PWM_H

#include <linux/err.h>
#include <linux/of.h>

/* Additional includes for Xvisor */
#include <linux/device.h>
#include <linux/seq_file.h>

/* Xvisor module init priority level */
#define PWM_IPRIORITY 1

struct pwm_device;
#if 0
struct seq_file;
#endif

#define PWM_POLARITY_INVERTED (1 << 0)

#if IS_ENABLED(CONFIG_PWM)
/*
 * pwm_request - request a PWM device
 */
struct pwm_device *pwm_request(int pwm_id, const char *label);

/*
 * pwm_free - free a PWM device
 */
void pwm_free(struct pwm_device *pwm);

/*
 * pwm_config - change a PWM device configuration
 */
int pwm_config(struct pwm_device *pwm, int duty_ns, int period_ns);

/*
 * pwm_enable - start a PWM output toggling
 */
int pwm_enable(struct pwm_device *pwm);

/*
 * pwm_disable - stop a PWM output toggling
 */
void pwm_disable(struct pwm_device *pwm);
#else
/**
 * @brief 未启用 PWM 框架时申请 PWM 设备的桩
 *
 * @param[in] pwm_id 全局 PWM 编号，本实现未使用
 * @param[in] label  申请者标签，本实现未使用
 * @return 恒为 ERR_PTR(-ENODEV)，调用方须用 IS_ERR() 判定
 */
static inline struct pwm_device *pwm_request(int pwm_id, const char *label)
{
    return ERR_PTR(-ENODEV);
}

/**
 * @brief 未启用 PWM 框架时释放 PWM 设备的桩
 *
 * @param[in] pwm PWM 设备，本实现未使用
 */
static inline void pwm_free(struct pwm_device *pwm) {}

/**
 * @brief 未启用 PWM 框架时配置 PWM 的桩
 *
 * @param[in] pwm       PWM 设备，本实现未使用
 * @param[in] duty_ns   高电平时间，单位纳秒，本实现未使用
 * @param[in] period_ns 周期，单位纳秒，本实现未使用
 * @return 恒为 -EINVAL
 */
static inline int pwm_config(struct pwm_device *pwm, int duty_ns, int period_ns)
{
    return -EINVAL;
}

/**
 * @brief 未启用 PWM 框架时启动 PWM 输出的桩
 *
 * @param[in] pwm PWM 设备，本实现未使用
 * @return 恒为 -EINVAL
 */
static inline int pwm_enable(struct pwm_device *pwm)
{
    return -EINVAL;
}

/**
 * @brief 未启用 PWM 框架时停止 PWM 输出的桩
 *
 * @param[in] pwm PWM 设备，本实现未使用
 */
static inline void pwm_disable(struct pwm_device *pwm) {}
#endif

struct pwm_chip;

/**
 * enum pwm_polarity - polarity of a PWM signal
 * - PWM_POLARITY_NORMAL：a high signal for the duration of the duty-
 * cycle, followed by a low signal for the remainder of the pulse
 * period
 * - PWM_POLARITY_INVERSED：a low signal for the duration of the duty-
 * cycle, followed by a high signal for the remainder of the pulse
 * period
 */
enum pwm_polarity {
    PWM_POLARITY_NORMAL,
    PWM_POLARITY_INVERSED,
};

enum {
    PWMF_REQUESTED = 1 << 0,
    PWMF_ENABLED   = 1 << 1,
    PWMF_EXPORTED  = 1 << 2,
};

struct pwm_device {
    const char      *label;
    uint64_t         flags;
    uint32_t         hwpwm;
    uint32_t         pwm;
    struct pwm_chip *chip;
    void            *chip_data;

    uint32_t          period;     /* in nanoseconds */
    uint32_t          duty_cycle; /* in nanoseconds */
    enum pwm_polarity polarity;
};

/**
 * @brief 记录 PWM 的周期
 *
 * @details 只更新软件侧缓存字段，不写硬件；pwm 为空时什么也不做。
 *
 * @param[out] pwm    PWM 设备，可为 NULL
 * @param[in]  period 周期，单位纳秒
 */
static inline void pwm_set_period(struct pwm_device *pwm, uint32_t period)
{
    if (pwm) {
        pwm->period = period;
    }
}

/**
 * @brief 取得 PWM 的周期
 *
 * @param[in] pwm PWM 设备，可为 NULL
 * @return 周期（纳秒）；pwm 为空时返回 0
 */
static inline uint32_t pwm_get_period(struct pwm_device *pwm)
{
    return pwm ? pwm->period : 0;
}

/**
 * @brief 记录 PWM 的占空比
 *
 * @details 只更新软件侧缓存字段，不写硬件；pwm 为空时什么也不做。
 *
 * @param[out] pwm  PWM 设备，可为 NULL
 * @param[in]  duty 高电平时间，单位纳秒
 */
static inline void pwm_set_duty_cycle(struct pwm_device *pwm, uint32_t duty)
{
    if (pwm) {
        pwm->duty_cycle = duty;
    }
}

/**
 * @brief 取得 PWM 的占空比
 *
 * @param[in] pwm PWM 设备，可为 NULL
 * @return 高电平时间（纳秒）；pwm 为空时返回 0
 */
static inline uint32_t pwm_get_duty_cycle(struct pwm_device *pwm)
{
    return pwm ? pwm->duty_cycle : 0;
}

/*
 * pwm_set_polarity - configure the polarity of a PWM signal
 */
int pwm_set_polarity(struct pwm_device *pwm, enum pwm_polarity polarity);

/**
 * struct pwm_ops - PWM controller operations
 * - request：optional hook for requesting a PWM
 * - free：optional hook for freeing a PWM
 * - config：configure duty cycles and period length for this PWM
 * - set_polarity：configure the polarity of this PWM
 * - enable：enable PWM output toggling
 * - disable：disable PWM output toggling
 * - dbg_show：optional routine to show contents in debugfs
 * - owner：helps prevent removal of modules exporting active PWMs
 */
struct pwm_ops {
    int (*request)(struct pwm_chip *chip, struct pwm_device *pwm);
    void (*free)(struct pwm_chip *chip, struct pwm_device *pwm);
    int (*config)(struct pwm_chip *chip, struct pwm_device *pwm, int duty_ns, int period_ns);
    int (*set_polarity)(struct pwm_chip *chip, struct pwm_device *pwm, enum pwm_polarity polarity);
    int (*enable)(struct pwm_chip *chip, struct pwm_device *pwm);
    void (*disable)(struct pwm_chip *chip, struct pwm_device *pwm);
#ifdef CONFIG_DEBUG_FS
    void (*dbg_show)(struct pwm_chip *chip, struct seq_file *s);
#endif
    struct module *owner;
};

/**
 * struct pwm_chip - abstract a PWM controller
 * - dev：device providing the PWMs
 * - list：list node for internal use
 * - ops：callbacks for this PWM controller
 * - base：number of first PWM controlled by this chip
 * - npwm：number of PWMs controlled by this chip
 * - pwms：array of PWM devices allocated by the framework
 * - can_sleep：must be true if the .config(), .enable() or .disable()
 *             operations may sleep
 */
struct pwm_chip {
    struct device        *dev;
    list_head_t           list;
    const struct pwm_ops *ops;
    int                   base;
    uint32_t              npwm;

    struct pwm_device *pwms;

    struct pwm_device *(*of_xlate)(struct pwm_chip *pc, const struct of_phandle_args *args);
    uint32_t of_pwm_n_cells;
    bool     can_sleep;
};

int   pwm_set_chip_data(struct pwm_device *pwm, void *data);
void *pwm_get_chip_data(struct pwm_device *pwm);

int                pwmchip_add(struct pwm_chip *chip);
int                pwmchip_remove(struct pwm_chip *chip);
struct pwm_device *pwm_request_from_chip(struct pwm_chip *chip, uint32_t index, const char *label);

struct pwm_device *of_pwm_xlate_with_flags(struct pwm_chip *pc, const struct of_phandle_args *args);

struct pwm_device *pwm_get(struct device *dev, const char *con_id);
struct pwm_device *of_pwm_get(struct device_node *np, const char *con_id);
void               pwm_put(struct pwm_device *pwm);

struct pwm_device *devm_pwm_get(struct device *dev, const char *con_id);
struct pwm_device *devm_of_pwm_get(struct device *dev, struct device_node *np, const char *con_id);
void               devm_pwm_put(struct device *dev, struct pwm_device *pwm);

bool pwm_can_sleep(struct pwm_device *pwm);

struct pwm_lookup {
    list_head_t       list;
    const char       *provider;
    uint32_t          index;
    const char       *dev_id;
    const char       *con_id;
    uint32_t          period;
    enum pwm_polarity polarity;
};

#define PWM_LOOKUP(_provider, _index, _dev_id, _con_id, _period, _polarity)                                                                          \
    {                                                                                                                                                \
        .provider = _provider, .index = _index, .dev_id = _dev_id, .con_id = _con_id, .period = _period, .polarity = _polarity                       \
    }

#if CONFIG_PWM
void pwm_add_table(struct pwm_lookup *table, size_t num);
#/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









else
static inline void pwm_add_table(struct pwm_lookup *table, size_t num) {}
#endif

#endif /* __LINUX_PWM_H */
