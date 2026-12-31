/**
 * @file gpiolib.c
 * @brief GPIO 核心库：描述符与芯片管理、方向与电平操作、中断及引脚映射
 *
 * 维护全局的 gpio_desc 表与 gpio_chips 链表，向上提供按编号或按描述符的
 * GPIO 操作接口，向下把操作分派到各 gpio_chip 的回调；同时负责芯片的
 * sysfs/debugfs 导出、设备树与 ACPI 描述符解析，以及 pinctrl 引脚映射登记。
 */

#include <linux/acpi.h>
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/idr.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "gpiolib.h"

#if 0
#define CREATE_TRACE_POINTS
#include <trace/events/gpio.h>
#endif

/* Implementation infrastructure for GPIO interfaces.
 *
 * The GPIO programming interface allows for inlining speed-critical
 * get/set operations for common cases, so that access to SOC-integrated
 * GPIOs can sometimes cost only an instruction or two per bit.
 */

/* When debugging, extend minimal trust to callers and platform code.
 * Also emit diagnostic messages that may help initial bringup, when
 * board setup or driver bugs are most common.
 *
 * Otherwise, minimize overhead in what may be bitbanging codepaths.
 */
#ifdef DEBUG
#define extra_checks 1
#else
#define extra_checks 0
#endif
/* gpio_lock prevents conflicts during gpio_desc[] table updates.
 * While any GPIO is requested, its gpio_chip is not removable;
 * each GPIO's "requested" flag serves as a lock and refcount.
 */
DEFINE_SPINLOCK(gpio_lock);

static struct gpio_desc gpio_desc[ARCH_NR_GPIOS];

#define GPIO_OFFSET_VALID(chip, offset) (offset >= 0 && offset < chip->ngpio)

static DEFINE_MUTEX(gpio_lookup_lock);
static LIST_HEAD(gpio_lookup_list);
LIST_HEAD(gpio_chips);

/**
 * @brief 设置 GPIO 描述符的标签
 *
 * 仅保存指针，不复制字符串内容，因此标签必须是调用者保证生命周期的常量。
 *
 * @param[in,out] d     待设置标签的描述符
 * @param[in]     label 标签字符串，可为 NULL
 */
static inline void desc_set_label(struct gpio_desc *d, const char *label)
{
    d->label = label;
}

/**
 * @brief 把全局 GPIO 编号转换为描述符
 *
 * 编号通过 gpio_is_valid() 校验，非法时触发一次内核告警。
 *
 * @param[in] gpio 全局 GPIO 编号
 *
 * @return 描述符指针；编号非法时返回 NULL
 */
struct gpio_desc *gpio_to_desc(unsigned gpio)
{
    if (WARN(!gpio_is_valid(gpio), "invalid GPIO %d\n", gpio)) {
        return NULL;
    } else {
        return &gpio_desc[gpio];
    }
}

EXPORT_SYMBOL_GPL(gpio_to_desc);

/**
 * @brief 取芯片内部硬件编号对应的描述符
 *
 * @param[in] chip  所属的 GPIO 芯片
 * @param[in] hwnum 芯片内部的硬件编号，取值 0..ngpio-1
 *
 * @return 描述符指针；越界时返回 ERR_PTR(-EINVAL)
 */
struct gpio_desc *gpiochip_get_desc(struct gpio_chip *chip, uint16_t hwnum)
{
    if (hwnum >= chip->ngpio) {
        return ERR_PTR(-EINVAL);
    }

    return &chip->desc[hwnum];
}

/**
 * @brief 由描述符反推全局 GPIO 编号
 *
 * 依赖描述符位于全局 gpio_desc 数组内，用地址差换算编号；仅供错误信息与
 * sysfs 节点等仍以编号为标识的旧接口使用。
 *
 * @param[in] desc 描述符
 *
 * @return 对应的全局 GPIO 编号
 */
int desc_to_gpio(const struct gpio_desc *desc)
{
    return desc - &gpio_desc[0];
}

EXPORT_SYMBOL_GPL(desc_to_gpio);

/**
 * @brief 返回描述符所属的 GPIO 芯片
 *
 * @param[in] desc 描述符，可为 NULL
 *
 * @return 所属芯片；desc 为空时返回 NULL
 */
struct gpio_chip *gpiod_to_chip(const struct gpio_desc *desc)
{
    return desc ? desc->chip : NULL;
}

EXPORT_SYMBOL_GPL(gpiod_to_chip);

/**
 * @brief 为动态编号的芯片寻找一段连续空闲编号
 *
 * 从编号空间顶端向下扫描已注册芯片（链表按 base 升序），在相邻两项之间
 * 找到足够大的空洞。
 *
 * @param[in] ngpio 需要分配的 GPIO 条数
 *
 * @return 可用的起始编号；空间不足时返回 -ENOSPC
 *
 * @note 算法假定 gpio_chips 已按 base 升序排列；`chip->base - ngpio` 可能
 *       算出负值，仅依赖 gpio_is_valid() 兜底。属代码现状，本批仅登记不改。
 */
static int gpiochip_find_base(int ngpio)
{
    struct gpio_chip *chip;
    int               base = ARCH_NR_GPIOS - ngpio;

    list_for_each_entry_reverse(chip, &gpio_chips, list)
    {
        /* found a free space? */
        if (chip->base + chip->ngpio <= base) {
            break;
        } else {
            /* nope, check the space right before the chip */
            base = chip->base - ngpio;
        }
    }

    if (gpio_is_valid(base)) {
        pr_debug("%s: found new base at %d\n", __func__, base);
        return base;
    } else {
        pr_err("%s: cannot find free range\n", __func__);
        return -ENOSPC;
    }
}

/**
 * @brief 查询 GPIO 的当前方向
 *
 * 调用芯片的 get_direction 回调，并把结果同步到描述符的 FLAG_IS_OUT 缓存位。
 * 当 gpiod_cansleep() 为真时本函数可能睡眠。
 *
 * @param[in] desc 待查询的描述符
 *
 * @return 1 表示输入方向，0 表示输出方向，-EINVAL 表示芯片未实现该回调
 */
int gpiod_get_direction(const struct gpio_desc *desc)
{
    struct gpio_chip *chip;
    unsigned          offset;
    int               status = -EINVAL;

    chip                     = gpiod_to_chip(desc);
    offset                   = gpio_chip_hwgpio(desc);

    if (!chip->get_direction) {
        return status;
    }

    status = chip->get_direction(chip, offset);

    if (status > 0) {
        /* GPIOF_DIR_IN, or other positive */
        status = 1;
        /* FLAG_IS_OUT is just a cache of the result of get_direction(),
         * so it does not affect constness per se */
        clear_bit(FLAG_IS_OUT, &((struct gpio_desc *)desc)->flags);
    }

    if (status == 0) {
        /* GPIOF_DIR_OUT */
        set_bit(FLAG_IS_OUT, &((struct gpio_desc *)desc)->flags);
    }

    return status;
}

EXPORT_SYMBOL_GPL(gpiod_get_direction);

/**
 * @brief 把芯片按 base 升序插入全局芯片链表
 *
 * @param[in] chip 待注册的芯片，base 字段必须已确定
 *
 * @return 0 表示插入成功；与相邻芯片的编号空间重叠时返回 -EBUSY
 *
 * @note 只与插入点的直接前驱比较，正确性依赖链表始终有序；这一前提由本函数
 *       自身维持。属代码现状，本批仅登记不改。
 */
static int gpiochip_add_to_list(struct gpio_chip *chip)
{
    list_head_t      *pos = &gpio_chips;
    struct gpio_chip *_chip;
    int               err = 0;

    /* find where to insert our chip */
    list_for_each(pos, &gpio_chips)
    {
        _chip = list_entry(pos, struct gpio_chip, list);

        /* shall we insert before _chip? */
        if (_chip->base >= chip->base + chip->ngpio) {
            break;
        }
    }

    /* are we stepping on the chip right before? */
    if (pos != &gpio_chips && pos->prev != &gpio_chips) {
        _chip = list_entry(pos->prev, struct gpio_chip, list);

        if (_chip->base + _chip->ngpio > chip->base) {
            dev_err(chip->parent, "GPIO integer space overlap, cannot add chip\n");
            err = -EBUSY;
        }
    }

    if (!err) {
        list_add_tail(&chip->list, pos);
    }

    return err;
}

/**
 * @brief 注册一个 GPIO 芯片
 *
 * 校验编号范围，base 为负时动态分配，随后挂入全局链表、初始化描述符、
 * 注册 OF/ACPI 关联与 sysfs 导出。可在中断与内存分配尚不可用的早期启动阶段调用。
 *
 * @param[in,out] chip 待注册芯片，base 字段可为负表示动态分配
 *
 * @return 0 表示成功；否则返回负错误码（编号非法为 -EINVAL，空间不足为 -ENOSPC，
 *         重叠为 -EBUSY，导出失败为 gpiochip_export() 的错误码）
 *
 * @note 失败路径直接跳转 fail，既不撤销 of_gpiochip_add()/acpi_gpiochip_add()
 *       已建立的关联，也不把已插入链表的芯片摘除，重复尝试会残留脏状态；
 *       属代码现状，本批仅登记不改。
 */
int gpiochip_add(struct gpio_chip *chip)
{
    uint64_t flags;
    int      status = 0;
    unsigned id;
    int      base = chip->base;

    if ((!gpio_is_valid(base) || !gpio_is_valid(base + chip->ngpio - 1)) && base >= 0) {
        status = -EINVAL;
        goto fail;
    }

    spin_lock_irq_save(&gpio_lock, flags);

    if (base < 0) {
        base = gpiochip_find_base(chip->ngpio);

        if (base < 0) {
            status = base;
            goto unlock;
        }

        chip->base = base;
    }

    status = gpiochip_add_to_list(chip);

    if (status == 0) {
        chip->desc = &gpio_desc[chip->base];

        for (id = 0; id < chip->ngpio; id++) {
            struct gpio_desc *desc = &chip->desc[id];
            desc->chip             = chip;

            /* REVISIT:  most hardware initializes GPIOs as
             * inputs (often with pullups enabled) so power
             * usage is minimized.  Linux code should set the
             * gpio direction first thing; but until it does,
             * and in case chip->get_direction is not set,
             * we may expose the wrong direction in sysfs.
             */
            desc->flags            = !chip->direction_input ? (1 << FLAG_IS_OUT) : 0;
        }
    }

    spin_unlock_irq_restore(&gpio_lock, flags);

#ifdef CONFIG_PINCTRL
    INIT_LIST_HEAD(&chip->pin_ranges);
#endif

    of_gpiochip_add(chip);
    acpi_gpiochip_add(chip);

    if (status) {
        goto fail;
    }

    status = gpiochip_export(chip);

    if (status) {
        goto fail;
    }

    pr_debug("%s: registered GPIOs %d to %d on device: %s\n", __func__, chip->base, chip->base + chip->ngpio - 1, chip->label ?: "generic");

    return 0;

unlock:
    spin_unlock_irq_restore(&gpio_lock, flags);
fail:
    /* failures here can mean systems won't boot... */
    pr_err("%s: GPIOs %d..%d (%s) failed to register\n", __func__, chip->base, chip->base + chip->ngpio - 1, chip->label ?: "generic");
    return status;
}

EXPORT_SYMBOL_GPL(gpiochip_add);

/* Forward-declaration */
static void gpiochip_irqchip_remove(struct gpio_chip *gpiochip);

/**
 * @brief 注销一个 GPIO 芯片
 *
 * 依次解除 ACPI、irqchip、pinctrl 引脚映射与 OF 关联，清空所有描述符的芯片
 * 指针并摘除链表项，最后撤销 sysfs 导出。
 *
 * @param[in,out] chip 待注销的芯片
 *
 * @note 仍有 GPIO 被申请时只打印严重告警而继续注销；且在持有 gpio_lock 自旋锁
 *       期间调用 gpiochip_irqchip_remove()，其中 irq_dispose_mapping() 与
 *       irq_domain_remove() 可能睡眠。属代码现状，本批仅登记不改。
 */
void gpiochip_remove(struct gpio_chip *chip)
{
    uint64_t flags;
    unsigned id;

    acpi_gpiochip_remove(chip);

    spin_lock_irq_save(&gpio_lock, flags);

    gpiochip_irqchip_remove(chip);
    gpiochip_remove_pin_ranges(chip);
    of_gpiochip_remove(chip);

    for (id = 0; id < chip->ngpio; id++) {
        if (test_bit(FLAG_REQUESTED, &chip->desc[id].flags)) {
            dev_crit(chip->parent, "REMOVING GPIOCHIP WITH GPIOS STILL REQUESTED\n");
        }
    }

    for (id = 0; id < chip->ngpio; id++) {
        chip->desc[id].chip = NULL;
    }

    list_del(&chip->list);
    spin_unlock_irq_restore(&gpio_lock, flags);
    gpiochip_unexport(chip);
}

EXPORT_SYMBOL_GPL(gpiochip_remove);

/**
 * @brief 按回调条件查找 GPIO 芯片
 *
 * 在全局芯片链表中顺序调用 match，返回第一个命中的芯片。
 *
 * @param[in] data   透传给 match 的上下文
 * @param[in] match  匹配回调，返回非零表示命中
 *
 * @return 命中的芯片指针；无命中时返回 NULL
 *
 * @note match 在 gpio_lock 自旋锁内执行，不得睡眠。属代码现状，本批仅登记不改。
 */
struct gpio_chip *gpiochip_find(void *data, int (*match)(struct gpio_chip *chip, void *data))
{
    struct gpio_chip *chip;
    uint64_t          flags;

    spin_lock_irq_save(&gpio_lock, flags);

    list_for_each_entry(chip, &gpio_chips, list) if (match(chip, data)) break;

    /* No match? */
    if (&chip->list == &gpio_chips) {
        chip = NULL;
    }

    spin_unlock_irq_restore(&gpio_lock, flags);

    return chip;
}

EXPORT_SYMBOL_GPL(gpiochip_find);

/**
 * @brief 按芯片标签匹配的回调
 *
 * @param[in] chip 待比较的芯片
 * @param[in] data 目标标签字符串
 *
 * @return 标签完全相同时返回非零，否则返回 0
 */
static int gpiochip_match_name(struct gpio_chip *chip, void *data)
{
    const char *name = data;

    return !strcmp(chip->label, name);
}

/**
 * @brief 按标签查找 GPIO 芯片
 *
 * @param[in] name 目标芯片标签
 *
 * @return 命中的芯片指针；未找到时返回 NULL
 */
static struct gpio_chip *find_chip_by_name(const char *name)
{
    return gpiochip_find((void *)name, gpiochip_match_name);
}

#ifdef CONFIG_GPIOLIB_IRQCHIP

/*
 * The following is irqchip helper code for gpiochips.
 */

/**
 * @brief 为 GPIO 芯片建立级联中断控制器关系
 *
 * 要求芯片已创建 irq_domain；parent_handler 非空时把芯片注册为父中断的
 * handler_data 并安装级联入口，可睡眠的芯片不允许级联。最后把每条 GPIO 线的
 * 父中断都指向 parent_irq。
 *
 * @param[in] gpiochip       GPIO 芯片
 * @param[in] irqchip        与之关联的中断控制器（保留参数）
 * @param[in] parent_irq     父中断号
 * @param[in] parent_handler 父中断处理函数；嵌套中断模型下传 NULL
 *
 * @note 对尚未建立映射的线，irq_find_mapping() 返回 0，仍会执行
 *       irq_set_parent(0, parent_irq)。属代码现状，本批仅登记不改。
 */
void gpiochip_set_chained_irqchip(struct gpio_chip *gpiochip, struct irq_chip *irqchip, int parent_irq, irq_flow_handler_t parent_handler)
{
    uint32_t offset;

    if (!gpiochip->irq_domain) {
        chip_err(gpiochip, "called %s before setting up irqchip\n", __func__);
        return;
    }

    if (parent_handler) {
        if (gpiochip->can_sleep) {
            chip_err(
                gpiochip, "you cannot have chained interrupts on a "
                          "chip that may sleep\n");
            return;
        }

        /*
         * The parent irqchip is already using the chip_data for this
         * irqchip, so our callbacks simply use the handler_data.
         */
        irq_set_handler_data(parent_irq, gpiochip);
        irq_set_chained_handler(parent_irq, parent_handler);
    }

    /* Set the parent IRQ for all affected IRQs */
    for (offset = 0; offset < gpiochip->ngpio; offset++) {
        irq_set_parent(irq_find_mapping(gpiochip->irq_domain, offset), parent_irq);
    }
}

EXPORT_SYMBOL_GPL(gpiochip_set_chained_irqchip);

/*
 * This lock class tells lockdep that GPIO irqs are in a different
 * category than their parents, so it won't report false recursion.
 */
static struct lock_class_key gpiochip_irq_lock_class;

/**
 * @brief irq_domain 映射回调：把一条 GPIO 线接到中断子系统
 *
 * 设置 chip_data 与锁类，安装 irqchip 及处理函数；可睡眠且未声明线程化的芯片
 * 启用嵌套线程处理；ARM 上标记 IRQF_VALID，其他架构禁止探测；芯片声明了默认
 * 触发类型时同步配置硬件。
 *
 * @param[in] d          所属 irq_domain
 * @param[in] irq        全局中断号
 * @param[in] hw_irq_num 芯片内的硬件中断/引脚编号
 *
 * @return 恒为 0
 */
static int gpiochip_irq_map(struct irq_domain *d, uint32_t irq, irq_hw_number_t hw_irq_num)
{
    struct gpio_chip *chip = d->host_data;

    irq_set_chip_data(irq, chip);
    irq_set_lockdep_class(irq, &gpiochip_irq_lock_class);
    irq_set_chip_and_handler(irq, chip->irqchip, chip->irq_handler);

    /* Chips that can sleep need nested thread handlers */
    if (chip->can_sleep && !chip->irq_not_threaded) {
        irq_set_nested_thread(irq, 1);
    }

#ifdef CONFIG_ARM
    set_irq_flags(irq, IRQF_VALID);
#else
    irq_set_noprobe(irq);
#endif

    /*
     * No set-up of the hardware will happen if IRQ_TYPE_NONE
     * is passed as default type.
     */
    if (chip->irq_default_type != IRQ_TYPE_NONE) {
        irq_set_irq_type(irq, chip->irq_default_type);
    }

    return 0;
}

/**
 * @brief irq_domain 解除映射回调
 *
 * 清除嵌套线程设置以及中断号上的 chip/handler 与 chip_data；ARM 上清零 IRQ 标志。
 *
 * @param[in] d   所属 irq_domain
 * @param[in] irq 待解除的全局中断号
 */
static void gpiochip_irq_unmap(struct irq_domain *d, uint32_t irq)
{
    struct gpio_chip *chip = d->host_data;

#ifdef CONFIG_ARM
    set_irq_flags(irq, 0);
#endif

    if (chip->can_sleep) {
        irq_set_nested_thread(irq, 0);
    }

    irq_set_chip_and_handler(irq, NULL, NULL);
    irq_set_chip_data(irq, NULL);
}

static const struct irq_domain_ops gpiochip_domain_ops = {
    .map   = gpiochip_irq_map,
    .unmap = gpiochip_irq_unmap,
    /* Virtually all GPIO irqchips are twocell:ed */
    .xlate = irq_domain_xlate_twocell,
};

/**
 * @brief 中断资源申请回调
 *
 * 通过 gpio_lock_as_irq() 把对应 GPIO 锁定为中断用途，防止被当作输出驱动。
 *
 * @param[in] d 中断数据
 *
 * @return 0 表示成功；锁定失败返回 -EINVAL
 */
static int gpiochip_irq_reqres(struct irq_data *d)
{
    struct gpio_chip *chip = irq_data_get_irq_chip_data(d);

    if (gpio_lock_as_irq(chip, d->hw_irq_num)) {
        chip_err(chip, "unable to lock HW IRQ %lu for IRQ\n", d->hw_irq_num);
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 中断资源释放回调
 *
 * 解除 GPIO 的中断独占锁定。
 *
 * @param[in] d 中断数据
 */
static void gpiochip_irq_relres(struct irq_data *d)
{
    struct gpio_chip *chip = irq_data_get_irq_chip_data(d);

    gpio_unlock_as_irq(chip, d->hw_irq_num);
}

/**
 * @brief 把芯片内的 GPIO 偏移转换为全局中断号
 *
 * @param[in] chip   所属芯片
 * @param[in] offset 芯片内偏移
 *
 * @return irq_domain 中该偏移对应的中断号
 */
static int gpiochip_to_irq(struct gpio_chip *chip, unsigned offset)
{
    return irq_find_mapping(chip->irq_domain, offset);
}

/**
 * @brief 拆除 GPIO 芯片上的中断控制器
 *
 * 释放 ACPI 申请的中断，逐线销毁映射并删除 irq_domain，最后清空芯片的
 * irqchip 指针及其资源回调。仅由 gpiochip_remove() 调用。
 *
 * @param[in,out] gpiochip 待拆除中断控制器的芯片
 *
 * @note 调用者持有 gpio_lock 自旋锁，而 irq_dispose_mapping()/irq_domain_remove()
 *       可能睡眠。属代码现状，本批仅登记不改。
 */
static void gpiochip_irqchip_remove(struct gpio_chip *gpiochip)
{
    uint32_t offset;

    acpi_gpiochip_free_interrupts(gpiochip);

    /* Remove all IRQ mappings and delete the domain */
    if (gpiochip->irq_domain) {
        for (offset = 0; offset < gpiochip->ngpio; offset++) {
            irq_dispose_mapping(irq_find_mapping(gpiochip->irq_domain, offset));
        }

        irq_domain_remove(gpiochip->irq_domain);
    }

    if (gpiochip->irqchip) {
        gpiochip->irqchip->irq_request_resources = NULL;
        gpiochip->irqchip->irq_release_resources = NULL;
        gpiochip->irqchip                        = NULL;
    }
}

/**
 * @brief 为 GPIO 芯片挂接中断控制器
 *
 * 记录 irqchip、处理函数与默认触发类型，建立 two-cell 的 irq_domain，接管
 * 中断资源申请/释放回调，并为所有 GPIO 线预先创建映射、记录首条线的中断基址，
 * 最后注册 ACPI 中断。
 *
 * @param[in,out] gpiochip  已注册的 GPIO 芯片
 * @param[in,out] irqchip   待挂接的中断控制器
 * @param[in]     first_irq 静态分配时的起始中断号，0 表示由核心动态分配
 * @param[in]     handler   中断流处理函数
 * @param[in]     type      默认触发类型，IRQ_TYPE_NONE 表示不配置硬件
 *
 * @return 0 表示成功；参数为空、缺少父设备或创建 irq_domain 失败时返回 -EINVAL
 *
 * @note irq_domain 创建失败时只回退 irqchip 指针，to_irq/irq_handler 仍保留；
 *       ngpio 为 0 时 irq_base 不会被记录。属代码现状，本批仅登记不改。
 */
int gpiochip_irqchip_add(struct gpio_chip *gpiochip, struct irq_chip *irqchip, uint32_t first_irq, irq_flow_handler_t handler, uint32_t type)
{
    struct device_node *of_node;
    uint32_t            offset;
    unsigned            irq_base = 0;

    if (!gpiochip || !irqchip) {
        return -EINVAL;
    }

    if (!gpiochip->parent) {
        pr_err("missing gpiochip .dev parent pointer\n");
        return -EINVAL;
    }

    of_node = gpiochip->parent->of_node;
#ifdef CONFIG_OF_GPIO

    /*
     * If the gpiochip has an assigned OF node this takes precendence
     * FIXME: get rid of this and use gpiochip->parent->of_node everywhere
     */
    if (gpiochip->of_node) {
        of_node = gpiochip->of_node;
    }

#endif
    gpiochip->irqchip          = irqchip;
    gpiochip->irq_handler      = handler;
    gpiochip->irq_default_type = type;
    gpiochip->to_irq           = gpiochip_to_irq;
    gpiochip->irq_domain       = irq_domain_add_simple(of_node, gpiochip->ngpio, first_irq, &gpiochip_domain_ops, gpiochip);

    if (!gpiochip->irq_domain) {
        gpiochip->irqchip = NULL;
        return -EINVAL;
    }

    irqchip->irq_request_resources = gpiochip_irq_reqres;
    irqchip->irq_release_resources = gpiochip_irq_relres;

    /*
     * Prepare the mapping since the irqchip shall be orthogonal to
     * any gpiochip calls. If the first_irq was zero, this is
     * necessary to allocate descriptors for all IRQs.
     */
    for (offset = 0; offset < gpiochip->ngpio; offset++) {
        irq_base = irq_create_mapping(gpiochip->irq_domain, offset);

        if (offset == 0) {
            /*
             * Store the base into the gpiochip to be used when
             * unmapping the irqs.
             */
            gpiochip->irq_base = irq_base;
        }
    }

    acpi_gpiochip_request_interrupts(gpiochip);

    return 0;
}

EXPORT_SYMBOL_GPL(gpiochip_irqchip_add);

#else  /* CONFIG_GPIOLIB_IRQCHIP */

/**
 * @brief 未启用 CONFIG_GPIOLIB_IRQCHIP 时的空实现
 *
 * @param[in] gpiochip GPIO 芯片（未使用）
 */
static void gpiochip_irqchip_remove(struct gpio_chip *gpiochip) {}

#endif /* CONFIG_GPIOLIB_IRQCHIP */

/**
 * @brief 通过 pinctrl 把引脚切换为 GPIO 功能
 *
 * @param[in] chip   所属 GPIO 芯片
 * @param[in] offset 芯片内偏移
 *
 * @return pinctrl 的申请结果，0 表示成功
 */
int gpiochip_generic_request(struct gpio_chip *chip, unsigned offset)
{
    return pinctrl_gpio_request(chip->base + offset);
}

EXPORT_SYMBOL_GPL(gpiochip_generic_request);

/**
 * @brief 释放引脚上的 GPIO 功能
 *
 * @param[in] chip   所属芯片
 * @param[in] offset 芯片内偏移
 */
void gpiochip_generic_free(struct gpio_chip *chip, unsigned offset)
{
    pinctrl_gpio_free(chip->base + offset);
}

EXPORT_SYMBOL_GPL(gpiochip_generic_free);

#ifdef CONFIG_PINCTRL

/**
 * @brief 以引脚组为单位登记 GPIO 与引脚控制器的映射
 *
 * 分配映射记录，填写编号、芯片、基址与引脚控制器，然后加入引脚控制器的
 * range 列表和芯片自身的映射链表。
 *
 * @param[in] chip        所属 GPIO 芯片
 * @param[in] pctldev     目标引脚控制器
 * @param[in] gpio_offset 芯片内的起始偏移，同时用作 range 编号
 * @param[in] pin_group   引脚控制器的组名
 *
 * @return 0 表示成功；内存不足返回 -ENOMEM
 *
 * @note 解析组内引脚与数量的代码被 `#if 0` 关闭，range.npins 保持 0，导致调试
 *       信息中的 `gpio_offset + npins - 1` 下溢、映射范围不含任何引脚；
 *       属代码现状，本批仅登记不改。
 */
int gpiochip_add_pingroup_range(struct gpio_chip *chip, pinctrl_device_t *pctldev, uint32_t gpio_offset, const char *pin_group)
{
    struct gpio_pin_range *pin_range;
#if 0 /* FIXME: */
    int ret;
#endif

    pin_range = kzalloc(sizeof(*pin_range), GFP_KERNEL);

    if (!pin_range) {
        chip_err(chip, "failed to allocate pin ranges\n");
        return -ENOMEM;
    }

    /* Use local offset as range ID */
    pin_range->range.id   = gpio_offset;
    pin_range->range.gc   = chip;
    pin_range->range.name = chip->label;
    pin_range->range.base = chip->base + gpio_offset;
    pin_range->pctldev    = pctldev;

#if 0 /* FIXME: */
    ret = pinctrl_get_group_pins(pctldev, pin_group,
                                 &pin_range->range.pins,
                                 &pin_range->range.npins);

    if (ret < 0) {
        kfree(pin_range);
        return ret;
    }

#endif

    pinctrl_add_gpio_range(pctldev, &pin_range->range);

    chip_dbg(
        chip, "created GPIO range %d->%d ==> %s PINGRP %s\n", gpio_offset, gpio_offset + pin_range->range.npins - 1, pinctrl_dev_get_devname(pctldev),
        pin_group);

    list_add_tail(&pin_range->node, &chip->pin_ranges);

    return 0;
}

EXPORT_SYMBOL_GPL(gpiochip_add_pingroup_range);

/**
 * @brief 按连续编号区间登记 GPIO 与引脚的映射
 *
 * 分配映射记录并直接填写引脚区间，再按控制器名查找引脚控制器并加入 range；
 * 查找失败时释放记录。
 *
 * @param[in] chip         所属 GPIO 芯片
 * @param[in] pinctl_name  目标引脚控制器的设备名
 * @param[in] gpio_offset  芯片内的起始偏移，同时用作 range 编号
 * @param[in] pin_offset   引脚控制器侧的起始引脚号
 * @param[in] npins        区间内的引脚数量
 *
 * @return 0 表示成功；内存不足返回 -ENOMEM，查找失败返回对应错误码
 */
int gpiochip_add_pin_range(struct gpio_chip *chip, const char *pinctl_name, uint32_t gpio_offset, uint32_t pin_offset, uint32_t npins)
{
    struct gpio_pin_range *pin_range;
    int                    ret;

    pin_range = kzalloc(sizeof(*pin_range), GFP_KERNEL);

    if (!pin_range) {
        chip_err(chip, "failed to allocate pin ranges\n");
        return -ENOMEM;
    }

    /* Use local offset as range ID */
    pin_range->range.id       = gpio_offset;
    pin_range->range.gc       = chip;
    pin_range->range.name     = chip->label;
    pin_range->range.base     = chip->base + gpio_offset;
    pin_range->range.pin_base = pin_offset;
    pin_range->range.npins    = npins;
    pin_range->pctldev        = pinctrl_find_and_add_gpio_range(pinctl_name, &pin_range->range);

    if (IS_ERR(pin_range->pctldev)) {
        ret = PTR_ERR(pin_range->pctldev);
        chip_err(chip, "could not create pin range\n");
        kfree(pin_range);
        return ret;
    }

    chip_dbg(
        chip, "created GPIO range %d->%d ==> %s PIN %d->%d\n", gpio_offset, gpio_offset + npins - 1, pinctl_name, pin_offset, pin_offset + npins - 1);

    list_add_tail(&pin_range->node, &chip->pin_ranges);

    return 0;
}

EXPORT_SYMBOL_GPL(gpiochip_add_pin_range);

/**
 * @brief 移除芯片登记的全部 GPIO 与引脚映射
 *
 * @param[in,out] chip 所属 GPIO 芯片
 */
void gpiochip_remove_pin_ranges(struct gpio_chip *chip)
{
    struct gpio_pin_range *pin_range, *tmp;

    list_for_each_entry_safe(pin_range, tmp, &chip->pin_ranges, node)
    {
        list_del(&pin_range->node);
        pinctrl_remove_gpio_range(pin_range->pctldev, &pin_range->range);
        kfree(pin_range);
    }
}

EXPORT_SYMBOL_GPL(gpiochip_remove_pin_ranges);

#endif /* CONFIG_PINCTRL */

/**
 * @brief 在持锁保护下申请一个 GPIO 描述符
 *
 * 以 REQUESTED 标志做互斥与引用，设置标签后调用芯片的 request 回调；
 * 回调失败时回滚标志与标签。
 *
 * @param[in,out] desc  待申请的描述符
 * @param[in]     label 申请者标签
 *
 * @return 0 表示成功；已被申请返回 -EBUSY，芯片回调失败返回其错误码
 */
static int __gpiod_request(struct gpio_desc *desc, const char *label)
{
    struct gpio_chip *chip = desc->chip;
    int               status;
    uint64_t          flags;

    spin_lock_irq_save(&gpio_lock, flags);

    /* NOTE:  gpio_request() can be called in early boot,
     * before IRQs are enabled, for non-sleeping (SOC) GPIOs.
     */

    if (test_and_set_bit(FLAG_REQUESTED, &desc->flags) == 0) {
        desc_set_label(desc, label ?: "?");
        status = 0;
    } else {
        status = -EBUSY;
        goto done;
    }

    if (chip->request) {
        /* chip->request may sleep */
        spin_unlock_irq_restore(&gpio_lock, flags);
        status = chip->request(chip, gpio_chip_hwgpio(desc));
        spin_lock_irq_save(&gpio_lock, flags);

        if (status < 0) {
            desc_set_label(desc, NULL);
            clear_bit(FLAG_REQUESTED, &desc->flags);
            goto done;
        }
    }

    if (chip->get_direction) {
        /* chip->get_direction may sleep */
        spin_unlock_irq_restore(&gpio_lock, flags);
        gpiod_get_direction(desc);
        spin_lock_irq_save(&gpio_lock, flags);
    }

done:
    spin_unlock_irq_restore(&gpio_lock, flags);
    return status;
}

/**
 * @brief 申请 GPIO 描述符的对外入口
 *
 * 先引用芯片所属模块，再委托 __gpiod_request()；失败时撤销模块引用。
 *
 * @param[in,out] desc  待申请的描述符
 * @param[in]     label 申请者标签
 *
 * @return 0 表示成功；描述符无效返回 -EINVAL，芯片尚未就绪或模块引用失败返回
 *         -EPROBE_DEFER，其余为 __gpiod_request() 的错误码
 */
int gpiod_request(struct gpio_desc *desc, const char *label)
{
    int               status = -EPROBE_DEFER;
    struct gpio_chip *chip;

    if (!desc) {
        pr_warn("%s: invalid GPIO\n", __func__);
        return -EINVAL;
    }

    chip = desc->chip;

    if (!chip) {
        goto done;
    }

    if (try_module_get(chip->owner)) {
        status = __gpiod_request(desc, label);

        if (status < 0) {
            module_put(chip->owner);
        }
    }

done:

    if (status) {
        gpiod_dbg(desc, "%s: status %d\n", __func__, status);
    }

    return status;
}

/**
 * @brief 在持锁保护下释放一个 GPIO 描述符
 *
 * 先撤销 sysfs 导出，再调用芯片的 free 回调，最后清除标签以及 ACTIVE_LOW、
 * REQUESTED、OPEN_DRAIN、OPEN_SOURCE 等标志。
 *
 * @param[in,out] desc 待释放的描述符
 *
 * @return true 表示确实释放了一个已申请的 GPIO；false 表示该描述符原本未被申请
 */
static bool __gpiod_free(struct gpio_desc *desc)
{
    bool              ret = false;
    uint64_t          flags;
    struct gpio_chip *chip;

    might_sleep();

    gpiod_unexport(desc);

    spin_lock_irq_save(&gpio_lock, flags);

    chip = desc->chip;

    if (chip && test_bit(FLAG_REQUESTED, &desc->flags)) {
        if (chip->free) {
            spin_unlock_irq_restore(&gpio_lock, flags);
            might_sleep_if(chip->can_sleep);
            chip->free(chip, gpio_chip_hwgpio(desc));
            spin_lock_irq_save(&gpio_lock, flags);
        }

        desc_set_label(desc, NULL);
        clear_bit(FLAG_ACTIVE_LOW, &desc->flags);
        clear_bit(FLAG_REQUESTED, &desc->flags);
        clear_bit(FLAG_OPEN_DRAIN, &desc->flags);
        clear_bit(FLAG_OPEN_SOURCE, &desc->flags);
        ret = true;
    }

    spin_unlock_irq_restore(&gpio_lock, flags);
    return ret;
}

/**
 * @brief 释放 GPIO 描述符的对外入口
 *
 * 释放成功后撤销模块引用；描述符为空或原本未被申请时，仅在额外检查模式下告警。
 *
 * @param[in,out] desc 待释放的描述符，可为 NULL
 */
void gpiod_free(struct gpio_desc *desc)
{
    if (desc && __gpiod_free(desc)) {
        module_put(desc->chip->owner);
    } else {
        WARN_ON(extra_checks);
    }
}

/**
 * @brief 查询某条 GPIO 是否已被申请
 *
 * 供 GPIO 控制器驱动做诊断与复用检查。
 *
 * @param[in] chip   所属芯片
 * @param[in] offset 芯片内偏移
 *
 * @return 已申请时返回申请者标签（未传标签时为占位串 "?"）；越界或未申请返回 NULL
 */
const char *gpiochip_is_requested(struct gpio_chip *chip, unsigned offset)
{
    struct gpio_desc *desc;

    if (!GPIO_OFFSET_VALID(chip, offset)) {
        return NULL;
    }

    desc = &chip->desc[offset];

    if (test_bit(FLAG_REQUESTED, &desc->flags) == 0) {
        return NULL;
    }

    return desc->label;
}

EXPORT_SYMBOL_GPL(gpiochip_is_requested);

/**
 * @brief 芯片驱动申请自身拥有的 GPIO 描述符
 *
 * 与 gpiod_request() 的区别是不增加芯片模块的引用计数，允许模块随时卸载，
 * 由驱动自行负责释放。
 *
 * @param[in] chip  所属芯片
 * @param[in] hwnum 芯片内硬件编号
 * @param[in] label 申请者标签
 *
 * @return 描述符指针；取描述符或申请失败时返回 ERR_PTR()
 */
struct gpio_desc *gpiochip_request_own_desc(struct gpio_chip *chip, uint16_t hwnum, const char *label)
{
    struct gpio_desc *desc = gpiochip_get_desc(chip, hwnum);
    int               err;

    if (IS_ERR(desc)) {
        chip_err(chip, "failed to get GPIO descriptor\n");
        return desc;
    }

    err = __gpiod_request(desc, label);

    if (err < 0) {
        return ERR_PTR(err);
    }

    return desc;
}

EXPORT_SYMBOL_GPL(gpiochip_request_own_desc);

/**
 * @brief 释放芯片驱动自己申请的 GPIO 描述符
 *
 * @param[in,out] desc 待释放的描述符，可为 NULL
 */
void gpiochip_free_own_desc(struct gpio_desc *desc)
{
    if (desc) {
        __gpiod_free(desc);
    }
}

EXPORT_SYMBOL_GPL(gpiochip_free_own_desc);

/* Drivers MUST set GPIO direction before making get/set calls.  In
 * some cases this is done in early boot, before IRQs are enabled.
 *
 * As a rule these aren't called more than once (except for drivers
 * using the open-drain emulation idiom) so these are natural places
 * to accumulate extra debugging checks.  Note that we can't (yet)
 * rely on gpio_request() having been called beforehand.
 */

/**
 * @brief 把 GPIO 配置为输入方向
 *
 * 调用芯片的 direction_input 回调，成功后清除 FLAG_IS_OUT 缓存。
 *
 * @param[in] desc 目标描述符
 *
 * @return 0 表示成功；描述符无效返回 -EINVAL，芯片缺少 get/direction_input
 *         回调返回 -EIO，否则为芯片回调的错误码
 */
int gpiod_direction_input(struct gpio_desc *desc)
{
    struct gpio_chip *chip;
    int               status = -EINVAL;

    if (!desc || !desc->chip) {
        pr_warn("%s: invalid GPIO\n", __func__);
        return -EINVAL;
    }

    chip = desc->chip;

    if (!chip->get || !chip->direction_input) {
        gpiod_warn(desc, "%s: missing get() or direction_input() operations\n", __func__);
        return -EIO;
    }

    status = chip->direction_input(chip, gpio_chip_hwgpio(desc));

    if (status == 0) {
        clear_bit(FLAG_IS_OUT, &desc->flags);
    }

#if 0
    trace_gpio_direction(desc_to_gpio(desc), 1, status);
#endif

    return status;
}

EXPORT_SYMBOL_GPL(gpiod_direction_input);

/**
 * @brief 以原始电平把 GPIO 配置为输出
 *
 * 作为中断使用的线禁止设为输出；开漏线不允许驱动为 1、开源线不允许驱动为 0，
 * 这两种情况退化为输入。成功后置 FLAG_IS_OUT 缓存。
 *
 * @param[in] desc  目标描述符
 * @param[in] value 输出电平，不理会 ACTIVE_LOW 标志
 *
 * @return 0 表示成功；IRQ 线或芯片缺少 set/direction_output 回调返回 -EIO
 */
static int _gpiod_direction_output_raw(struct gpio_desc *desc, int value)
{
    struct gpio_chip *chip;
    int               status = -EINVAL;

    /* GPIOs used for IRQs shall not be set as output */
    if (test_bit(FLAG_USED_AS_IRQ, &desc->flags)) {
        gpiod_err(desc, "%s: tried to set a GPIO tied to an IRQ as output\n", __func__);
        return -EIO;
    }

    /* Open drain pin should not be driven to 1 */
    if (value && test_bit(FLAG_OPEN_DRAIN, &desc->flags)) {
        return gpiod_direction_input(desc);
    }

    /* Open source pin should not be driven to 0 */
    if (!value && test_bit(FLAG_OPEN_SOURCE, &desc->flags)) {
        return gpiod_direction_input(desc);
    }

    chip = desc->chip;

    if (!chip->set || !chip->direction_output) {
        gpiod_warn(desc, "%s: missing set() or direction_output() operations\n", __func__);
        return -EIO;
    }

    status = chip->direction_output(chip, gpio_chip_hwgpio(desc), value);

    if (status == 0) {
        set_bit(FLAG_IS_OUT, &desc->flags);
    }

#if 0
    trace_gpio_value(desc_to_gpio(desc), 0, value);
    trace_gpio_direction(desc_to_gpio(desc), 0, status);
#endif
    return status;
}

/**
 * @brief 以原始电平配置 GPIO 输出方向的对外接口
 *
 * @param[in] desc  目标描述符
 * @param[in] value 输出电平，不理会 ACTIVE_LOW 标志
 *
 * @return 0 表示成功；描述符无效返回 -EINVAL，其余见内部实现
 */
int gpiod_direction_output_raw(struct gpio_desc *desc, int value)
{
    if (!desc || !desc->chip) {
        pr_warn("%s: invalid GPIO\n", __func__);
        return -EINVAL;
    }

    return _gpiod_direction_output_raw(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_direction_output_raw);

/**
 * @brief 以逻辑电平配置 GPIO 输出方向
 *
 * 描述符带 ACTIVE_LOW 标志时先把逻辑电平取反，再按原始电平处理。
 *
 * @param[in] desc  目标描述符
 * @param[in] value 逻辑输出电平
 *
 * @return 0 表示成功；描述符无效返回 -EINVAL，其余见内部实现
 */
int gpiod_direction_output(struct gpio_desc *desc, int value)
{
    if (!desc || !desc->chip) {
        pr_warn("%s: invalid GPIO\n", __func__);
        return -EINVAL;
    }

    if (test_bit(FLAG_ACTIVE_LOW, &desc->flags)) {
        value = !value;
    }

    return _gpiod_direction_output_raw(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_direction_output);

/**
 * @brief 设置 GPIO 的消抖时间
 *
 * @param[in] desc     目标描述符
 * @param[in] debounce 消抖时间，单位微秒
 *
 * @return 0 表示成功；描述符无效返回 -EINVAL，芯片未实现消抖返回 -ENOTSUPP
 */
int gpiod_set_debounce(struct gpio_desc *desc, unsigned debounce)
{
    struct gpio_chip *chip;

    if (!desc || !desc->chip) {
        pr_warn("%s: invalid GPIO\n", __func__);
        return -EINVAL;
    }

    chip = desc->chip;

    if (!chip->set || !chip->set_debounce) {
        gpiod_dbg(desc, "%s: missing set() or set_debounce() operations\n", __func__);
        return -ENOTSUPP;
    }

    return chip->set_debounce(chip, gpio_chip_hwgpio(desc), debounce);
}

EXPORT_SYMBOL_GPL(gpiod_set_debounce);

/**
 * @brief 判断 GPIO 是否为低电平有效
 *
 * @param[in] desc 目标描述符
 *
 * @return 低电平有效返回 1，否则返回 0
 */
int gpiod_is_active_low(const struct gpio_desc *desc)
{
    return test_bit(FLAG_ACTIVE_LOW, &desc->flags);
}

EXPORT_SYMBOL_GPL(gpiod_is_active_low);

/**
 * @brief 读取 GPIO 的原始电平
 *
 * @param[in] desc 目标描述符
 *
 * @return 芯片 get 回调的结果；芯片未实现 get 回调时返回 false
 */
static bool _gpiod_get_raw_value(const struct gpio_desc *desc)
{
    struct gpio_chip *chip;
    bool              value;
    int               offset;

    chip   = desc->chip;
    offset = gpio_chip_hwgpio(desc);
    value  = chip->get ? chip->get(chip, offset) : false;
#if 0
    trace_gpio_value(desc_to_gpio(desc), 1, value);
#endif
    return value;
}

/**
 * @brief 读取 GPIO 的原始电平
 *
 * 不理会 ACTIVE_LOW 标志，且要求调用上下文不可睡眠。
 *
 * @param[in] desc 目标描述符
 *
 * @return 物理电平；描述符为空返回 0
 *
 * @note 若芯片声明 can_sleep 仍走到这里会触发告警，调用者应改用
 *       gpiod_get_raw_value_cansleep()。属代码现状，本批仅登记不改。
 */
int gpiod_get_raw_value(const struct gpio_desc *desc)
{
    if (!desc) {
        return 0;
    }

    /* Should be using gpio_get_value_cansleep() */
    WARN_ON(desc->chip->can_sleep);
    return _gpiod_get_raw_value(desc);
}

EXPORT_SYMBOL_GPL(gpiod_get_raw_value);

/**
 * @brief 读取 GPIO 的逻辑电平
 *
 * 描述符带 ACTIVE_LOW 标志时把物理电平取反；要求调用上下文不可睡眠。
 *
 * @param[in] desc 目标描述符
 *
 * @return 逻辑电平；描述符为空返回 0
 */
int gpiod_get_value(const struct gpio_desc *desc)
{
    int value;

    if (!desc) {
        return 0;
    }

    /* Should be using gpio_get_value_cansleep() */
    WARN_ON(desc->chip->can_sleep);

    value = _gpiod_get_raw_value(desc);

    if (test_bit(FLAG_ACTIVE_LOW, &desc->flags)) {
        value = !value;
    }

    return value;
}

EXPORT_SYMBOL_GPL(gpiod_get_value);

/**
 * @brief 以开漏方式输出电平
 *
 * 输出 1 时切为输入（由外部上拉），输出 0 时驱动为低。
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标电平
 */
static void _gpio_set_open_drain_value(struct gpio_desc *desc, bool value)
{
    int               err    = 0;
    struct gpio_chip *chip   = desc->chip;
    int               offset = gpio_chip_hwgpio(desc);

    if (value) {
        err = chip->direction_input(chip, offset);

        if (!err) {
            clear_bit(FLAG_IS_OUT, &desc->flags);
        }
    } else {
        err = chip->direction_output(chip, offset, 0);

        if (!err) {
            set_bit(FLAG_IS_OUT, &desc->flags);
        }
    }

#if 0
    trace_gpio_direction(desc_to_gpio(desc), value, err);
#endif

    if (err < 0) {
        gpiod_err(desc, "%s: Error in set_value for open drain err %d\n", __func__, err);
    }
}

/**
 * @brief 以开源方式输出电平
 *
 * 输出 1 时驱动为高，输出 0 时切为输入（由外部下拉）。
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标电平
 */
static void _gpio_set_open_source_value(struct gpio_desc *desc, bool value)
{
    int               err    = 0;
    struct gpio_chip *chip   = desc->chip;
    int               offset = gpio_chip_hwgpio(desc);

    if (value) {
        err = chip->direction_output(chip, offset, 1);

        if (!err) {
            set_bit(FLAG_IS_OUT, &desc->flags);
        }
    } else {
        err = chip->direction_input(chip, offset);

        if (!err) {
            clear_bit(FLAG_IS_OUT, &desc->flags);
        }
    }

#if 0
    trace_gpio_direction(desc_to_gpio(desc), !value, err);
#endif

    if (err < 0) {
        gpiod_err(desc, "%s: Error in set_value for open source err %d\n", __func__, err);
    }
}

/**
 * @brief 按描述符标志分派原始电平写入
 *
 * 开漏描述符走开漏路径，开源描述符走开源路径，其余直接调用芯片的 set 回调。
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标物理电平
 */
static void _gpiod_set_raw_value(struct gpio_desc *desc, bool value)
{
    struct gpio_chip *chip;

    chip = desc->chip;
#if 0
    trace_gpio_value(desc_to_gpio(desc), 0, value);
#endif

    if (test_bit(FLAG_OPEN_DRAIN, &desc->flags)) {
        _gpio_set_open_drain_value(desc, value);
    } else if (test_bit(FLAG_OPEN_SOURCE, &desc->flags)) {
        _gpio_set_open_source_value(desc, value);
    } else {
        chip->set(chip, gpio_chip_hwgpio(desc), value);
    }
}

/**
 * @brief 写入 GPIO 的原始电平
 *
 * 不理会 ACTIVE_LOW 标志，且要求调用上下文不可睡眠。
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标物理电平
 */
void gpiod_set_raw_value(struct gpio_desc *desc, int value)
{
    if (!desc) {
        return;
    }

    /* Should be using gpio_set_value_cansleep() */
    WARN_ON(desc->chip->can_sleep);
    _gpiod_set_raw_value(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_set_raw_value);

/**
 * @brief 写入 GPIO 的逻辑电平
 *
 * 描述符带 ACTIVE_LOW 标志时先把逻辑电平取反，再写入物理线。
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标逻辑电平
 */
void gpiod_set_value(struct gpio_desc *desc, int value)
{
    if (!desc) {
        return;
    }

    /* Should be using gpio_set_value_cansleep() */
    WARN_ON(desc->chip->can_sleep);

    if (test_bit(FLAG_ACTIVE_LOW, &desc->flags)) {
        value = !value;
    }

    _gpiod_set_raw_value(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_set_value);

/**
 * @brief 报告访问该 GPIO 是否可能睡眠
 *
 * @param[in] desc 目标描述符
 *
 * @return 芯片允许睡眠时返回非零；描述符为空返回 0
 */
int gpiod_cansleep(const struct gpio_desc *desc)
{
    if (!desc) {
        return 0;
    }

    return desc->chip->can_sleep;
}

EXPORT_SYMBOL_GPL(gpiod_cansleep);

/**
 * @brief 取得 GPIO 对应的中断号
 *
 * @param[in] desc 已申请的 GPIO 描述符
 *
 * @return 对应的全局中断号；描述符为空返回 -EINVAL，芯片未实现 to_irq 返回 -ENXIO
 */
int gpiod_to_irq(const struct gpio_desc *desc)
{
    struct gpio_chip *chip;
    int               offset;

    if (!desc) {
        return -EINVAL;
    }

    chip   = desc->chip;
    offset = gpio_chip_hwgpio(desc);
    return chip->to_irq ? chip->to_irq(chip, offset) : -ENXIO;
}

EXPORT_SYMBOL_GPL(gpiod_to_irq);

/**
 * @brief 把 GPIO 锁定为中断用途
 *
 * 供 GPIO 驱动在内部直接把某条线专用于中断。
 *
 * @param[in] chip   所属芯片
 * @param[in] offset 芯片内偏移
 *
 * @return 0 表示成功；越界返回 -EINVAL，该线已被配置为输出返回 -EIO
 */
int gpio_lock_as_irq(struct gpio_chip *chip, uint32_t offset)
{
    if (offset >= chip->ngpio) {
        return -EINVAL;
    }

    if (test_bit(FLAG_IS_OUT, &chip->desc[offset].flags)) {
        chip_err(chip, "%s: tried to flag a GPIO set as output for IRQ\n", __func__);
        return -EIO;
    }

    set_bit(FLAG_USED_AS_IRQ, &chip->desc[offset].flags);
    return 0;
}

EXPORT_SYMBOL_GPL(gpio_lock_as_irq);

/**
 * @brief 解除 GPIO 的中断独占锁定
 *
 * @param[in] chip   所属芯片
 * @param[in] offset 芯片内偏移，越界时直接返回
 */
void gpio_unlock_as_irq(struct gpio_chip *chip, uint32_t offset)
{
    if (offset >= chip->ngpio) {
        return;
    }

    clear_bit(FLAG_USED_AS_IRQ, &chip->desc[offset].flags);
}

EXPORT_SYMBOL_GPL(gpio_unlock_as_irq);

/**
 * @brief 在可睡眠上下文读取 GPIO 原始电平
 *
 * @param[in] desc 目标描述符
 *
 * @return 物理电平；描述符为空返回 0
 */
int gpiod_get_raw_value_cansleep(const struct gpio_desc *desc)
{
    might_sleep_if(extra_checks);

    if (!desc) {
        return 0;
    }

    return _gpiod_get_raw_value(desc);
}

EXPORT_SYMBOL_GPL(gpiod_get_raw_value_cansleep);

/**
 * @brief 在可睡眠上下文读取 GPIO 逻辑电平
 *
 * @param[in] desc 目标描述符
 *
 * @return 逻辑电平（已按 ACTIVE_LOW 取反）；描述符为空返回 0
 */
int gpiod_get_value_cansleep(const struct gpio_desc *desc)
{
    int value;

    might_sleep_if(extra_checks);

    if (!desc) {
        return 0;
    }

    value = _gpiod_get_raw_value(desc);

    if (test_bit(FLAG_ACTIVE_LOW, &desc->flags)) {
        value = !value;
    }

    return value;
}

EXPORT_SYMBOL_GPL(gpiod_get_value_cansleep);

/**
 * @brief 在可睡眠上下文写入 GPIO 原始电平
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标物理电平
 */
void gpiod_set_raw_value_cansleep(struct gpio_desc *desc, int value)
{
    might_sleep_if(extra_checks);

    if (!desc) {
        return;
    }

    _gpiod_set_raw_value(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_set_raw_value_cansleep);

/**
 * @brief 在可睡眠上下文写入 GPIO 逻辑电平
 *
 * @param[in,out] desc  目标描述符
 * @param[in]     value 目标逻辑电平（内部按 ACTIVE_LOW 取反）
 */
void gpiod_set_value_cansleep(struct gpio_desc *desc, int value)
{
    might_sleep_if(extra_checks);

    if (!desc) {
        return;
    }

    if (test_bit(FLAG_ACTIVE_LOW, &desc->flags)) {
        value = !value;
    }

    _gpiod_set_raw_value(desc, value);
}

EXPORT_SYMBOL_GPL(gpiod_set_value_cansleep);

/**
 * @brief 注册平台侧的 GPIO 查找表
 *
 * 供设备树/ACPI 之外的单板初始化代码声明消费设备与 GPIO 的对应关系。
 *
 * @param[in,out] table 待注册的查找表
 */
void gpiod_add_lookup_table(struct gpiod_lookup_table *table)
{
    mutex_lock(&gpio_lookup_lock);

    list_add_tail(&table->list, &gpio_lookup_list);

    mutex_unlock(&gpio_lookup_lock);
}

/**
 * @brief 从设备树解析 GPIO 描述符
 *
 * 依次尝试 `<con_id>-gpios`、`<con_id>-gpio`、`gpios`、`gpio` 四个属性名，
 * 命中或返回 -EPROBE_DEFER 时停止；解析到 OF_GPIO_ACTIVE_LOW 时补充低有效标志。
 *
 * @param[in]  dev     消费设备，其 of_node 必须有效
 * @param[in]  con_id  消费端连接名，可为 NULL
 * @param[in]  idx     多 GPIO 属性中的索引
 * @param[out] flags   解析出的查找标志，按需追加 GPIO_ACTIVE_LOW
 *
 * @return 描述符指针或 ERR_PTR()
 */
static struct gpio_desc *of_find_gpio(struct device *dev, const char *con_id, uint32_t idx, enum gpio_lookup_flags *flags)
{
    static const char *suffixes[] = {"gpios", "gpio"};
    char               prop_name[32]; /* 32 is max size of property name */
    enum of_gpio_flags of_flags;
    struct gpio_desc  *desc;
    uint32_t           i;

    for (i = 0; i < ARRAY_SIZE(suffixes); i++) {
        if (con_id) {
            snprintf(prop_name, 32, "%s-%s", con_id, suffixes[i]);
        } else {
            snprintf(prop_name, 32, "%s", suffixes[i]);
        }

        desc = of_get_named_gpiod_flags(dev->of_node, prop_name, idx, &of_flags);

        if (!IS_ERR(desc) || (PTR_ERR(desc) == -EPROBE_DEFER)) {
            break;
        }
    }

    if (IS_ERR(desc)) {
        return desc;
    }

    if (of_flags & OF_GPIO_ACTIVE_LOW) {
        *flags |= GPIO_ACTIVE_LOW;
    }

    return desc;
}

/**
 * @brief 从 ACPI 表解析 GPIO 描述符
 *
 * 描述符作为中断使用且低有效时，在查找标志中追加 GPIO_ACTIVE_LOW。
 *
 * @param[in]  dev    消费设备
 * @param[in]  con_id 消费端连接名（当前实现未使用）
 * @param[in]  idx    ACPI 资源索引
 * @param[out] flags  解析出的查找标志
 *
 * @return 描述符指针或 ERR_PTR()
 */
static struct gpio_desc *acpi_find_gpio(struct device *dev, const char *con_id, uint32_t idx, enum gpio_lookup_flags *flags)
{
    struct acpi_gpio_info info;
    struct gpio_desc     *desc;

    desc = acpi_get_gpiod_by_index(dev, idx, &info);

    if (IS_ERR(desc)) {
        return desc;
    }

    if (info.gpioint && info.active_low) {
        *flags |= GPIO_ACTIVE_LOW;
    }

    return desc;
}

/**
 * @brief 按设备名查找平台 GPIO 查找表
 *
 * 表项与设备名都存在时要求字符串相等；任一方为 NULL 时要求双方同为 NULL。
 *
 * @param[in] dev 消费设备，可为 NULL 表示系统全局 GPIO
 *
 * @return 命中的查找表；未命中返回 NULL
 */
static struct gpiod_lookup_table *gpiod_find_lookup_table(struct device *dev)
{
    const char                *dev_id = dev ? dev_name(dev) : NULL;
    struct gpiod_lookup_table *table;

    mutex_lock(&gpio_lookup_lock);

    list_for_each_entry(table, &gpio_lookup_list, list)
    {
        if (table->dev_id && dev_id) {
            /*
             * Valid strings on both ends, must be identical to have
             * a match
             */
            if (!strcmp(table->dev_id, dev_id)) {
                goto found;
            }
        } else {
            /*
             * One of the pointers is NULL, so both must be to have
             * a match
             */
            if (dev_id == table->dev_id) {
                goto found;
            }
        }
    }
    table = NULL;

found:
    mutex_unlock(&gpio_lookup_lock);
    return table;
}

/**
 * @brief 依据平台查找表解析 GPIO 描述符
 *
 * 先按设备名定位查找表，再要求索引精确相等、连接名（若表项声明）精确匹配，
 * 通过芯片标签找到芯片并校验硬件编号范围。
 *
 * @param[in]  dev    消费设备
 * @param[in]  con_id 消费端连接名
 * @param[in]  idx    索引
 * @param[out] flags  表项中声明的查找标志
 *
 * @return 描述符指针；无表项时返回 ERR_PTR(-ENOENT)，芯片缺失为 -ENODEV，
 *         编号越界为 -EINVAL
 */
static struct gpio_desc *gpiod_find(struct device *dev, const char *con_id, uint32_t idx, enum gpio_lookup_flags *flags)
{
    struct gpio_desc          *desc = ERR_PTR(-ENOENT);
    struct gpiod_lookup_table *table;
    struct gpiod_lookup       *p;

    table = gpiod_find_lookup_table(dev);

    if (!table) {
        return desc;
    }

    for (p = &table->table[0]; p->chip_label; p++) {
        struct gpio_chip *chip;

        /* idx must always match exactly */
        if (p->idx != idx) {
            continue;
        }

        /* If the lookup entry has a con_id, require exact match */
        if (p->con_id && (!con_id || strcmp(p->con_id, con_id))) {
            continue;
        }

        chip = find_chip_by_name(p->chip_label);

        if (!chip) {
            dev_err(dev, "cannot find GPIO chip %s\n", p->chip_label);
            return ERR_PTR(-ENODEV);
        }

        if (chip->ngpio <= p->chip_hwnum) {
            dev_err(dev, "requested GPIO %d is out of range [0..%d] for chip %s\n", idx, chip->ngpio, chip->label);
            return ERR_PTR(-EINVAL);
        }

        desc   = gpiochip_get_desc(chip, p->chip_hwnum);
        *flags = p->flags;

        return desc;
    }

    return desc;
}

/**
 * @brief 为指定功能获取 GPIO（索引固定为 0）
 *
 * @param[in] dev    消费设备，可为 NULL 表示系统全局 GPIO
 * @param[in] con_id 消费端功能名
 * @param[in] flags  初始化标志
 *
 * @return 描述符指针；无对应 GPIO 返回 ERR_PTR(-ENOENT)，其余为其他错误码
 */
struct gpio_desc *__must_check __gpiod_get(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return gpiod_get_index(dev, con_id, 0, flags);
}

EXPORT_SYMBOL_GPL(__gpiod_get);

/**
 * @brief 为指定功能获取可选 GPIO（索引固定为 0）
 *
 * 与 __gpiod_get() 的区别是：没有分配 GPIO 时返回 NULL 而非错误码。
 *
 * @param[in] dev    消费设备，可为 NULL
 * @param[in] con_id 消费端功能名
 * @param[in] flags  初始化标志
 *
 * @return 描述符指针；无对应 GPIO 时返回 NULL，其余错误仍以 ERR_PTR() 返回
 */
struct gpio_desc *__must_check __gpiod_get_optional(struct device *dev, const char *con_id, enum gpiod_flags flags)
{
    return gpiod_get_index_optional(dev, con_id, 0, flags);
}

EXPORT_SYMBOL_GPL(__gpiod_get_optional);

/**
 * @brief 为多功能 GPIO 获取指定索引的描述符
 *
 * 优先尝试设备树与 ACPI，二者都无结果时退回平台查找表；取得描述符后申请，
 * 套用低有效/开漏/开源标志，并按 flags 配置方向。
 *
 * @param[in] dev    消费设备，可为 NULL
 * @param[in] con_id 消费端功能名
 * @param[in] idx    功能内的 GPIO 索引
 * @param[in] flags  初始化标志，含方向与初值
 *
 * @return 描述符指针；查找或申请失败返回 ERR_PTR()，方向配置失败时先 gpiod_put()
 *         再返回错误
 */
struct gpio_desc *__must_check __gpiod_get_index(struct device *dev, const char *con_id, uint32_t idx, enum gpiod_flags flags)
{
    struct gpio_desc      *desc = NULL;
    int                    status;
    enum gpio_lookup_flags lookupflags = 0;

    dev_dbg(dev, "GPIO lookup for consumer %s\n", con_id);

    /* Using device tree? */
    if (IS_ENABLED(CONFIG_OF) && dev && dev->of_node) {
        dev_dbg(dev, "using device tree for GPIO lookup\n");
        desc = of_find_gpio(dev, con_id, idx, &lookupflags);
    } else if (IS_ENABLED(CONFIG_ACPI) && dev && ACPI_HANDLE(dev)) {
        dev_dbg(dev, "using ACPI for GPIO lookup\n");
        desc = acpi_find_gpio(dev, con_id, idx, &lookupflags);
    }

    /*
     * Either we are not using DT or ACPI, or their lookup did not return
     * a result. In that case, use platform lookup as a fallback.
     */
    if (!desc || desc == ERR_PTR(-ENOENT)) {
        dev_dbg(dev, "using lookup tables for GPIO lookup\n");
        desc = gpiod_find(dev, con_id, idx, &lookupflags);
    }

    if (IS_ERR(desc)) {
        dev_dbg(dev, "lookup for GPIO %s failed\n", con_id);
        return desc;
    }

    status = gpiod_request(desc, con_id);

    if (status < 0) {
        return ERR_PTR(status);
    }

    if (lookupflags & GPIO_ACTIVE_LOW) {
        set_bit(FLAG_ACTIVE_LOW, &desc->flags);
    }

    if (lookupflags & GPIO_OPEN_DRAIN) {
        set_bit(FLAG_OPEN_DRAIN, &desc->flags);
    }

    if (lookupflags & GPIO_OPEN_SOURCE) {
        set_bit(FLAG_OPEN_SOURCE, &desc->flags);
    }

    /* No particular flag request, return here... */
    if (!(flags & GPIOD_FLAGS_BIT_DIR_SET)) {
        return desc;
    }

    /* Process flags */
    if (flags & GPIOD_FLAGS_BIT_DIR_OUT) {
        status = gpiod_direction_output(desc, flags & GPIOD_FLAGS_BIT_DIR_VAL);
    } else {
        status = gpiod_direction_input(desc);
    }

    if (status < 0) {
        dev_dbg(dev, "setup of GPIO %s failed\n", con_id);
        gpiod_put(desc);
        return ERR_PTR(status);
    }

    return desc;
}

EXPORT_SYMBOL_GPL(__gpiod_get_index);

/**
 * @brief 为多功能 GPIO 获取指定索引的可选描述符
 *
 * -ENOENT 被转换为 NULL，便于驱动处理可选 GPIO。
 *
 * @param[in] dev    消费设备，可为 NULL
 * @param[in] con_id 消费端功能名
 * @param[in] index  功能内的 GPIO 索引
 * @param[in] flags  初始化标志
 *
 * @return 描述符指针；无对应 GPIO 时返回 NULL，其余错误仍以 ERR_PTR() 返回
 */
struct gpio_desc *__must_check __gpiod_get_index_optional(struct device *dev, const char *con_id, uint32_t index, enum gpiod_flags flags)
{
    struct gpio_desc *desc;

    desc = gpiod_get_index(dev, con_id, index, flags);

    if (IS_ERR(desc)) {
        if (PTR_ERR(desc) == -ENOENT) {
            return NULL;
        }
    }

    return desc;
}

EXPORT_SYMBOL_GPL(__gpiod_get_index_optional);

/**
 * @brief 释放 GPIO 描述符
 *
 * 调用 gpiod_put() 之后不得再使用该描述符。
 *
 * @param[in,out] desc 待释放的描述符
 */
void gpiod_put(struct gpio_desc *desc)
{
    gpiod_free(desc);
}

EXPORT_SYMBOL_GPL(gpiod_put);

/**
 * @brief 在 debugfs 中输出芯片内已申请 GPIO 的状态
 *
 * 逐条打印编号、标签、方向、电平、是否用于中断、中断号与标志位；未申请的线跳过。
 *
 * @param[in] s    seq_file 输出上下文
 * @param[in] chip 待输出的芯片
 */
static void gpiolib_dbg_show(struct seq_file *s, struct gpio_chip *chip)
{
    unsigned          i;
    unsigned          gpio  = chip->base;
    struct gpio_desc *gdesc = &chip->desc[0];
    int               is_out;
    int               is_irq;

    for (i = 0; i < chip->ngpio; i++, gpio++, gdesc++) {
        if (!test_bit(FLAG_REQUESTED, &gdesc->flags)) {
            continue;
        }

        gpiod_get_direction(gdesc);
        is_out = test_bit(FLAG_IS_OUT, &gdesc->flags);
        is_irq = test_bit(FLAG_USED_AS_IRQ, &gdesc->flags);
        seq_printf(
            s, " gpio-%-3d (%-20s) %s %s %s irq_no=%i, flags=0x%lx", gpio, gdesc->label, is_out ? "out" : "in ",
            chip->get ? (chip->get(chip, i) ? "high" : "low") : "?  ", is_irq ? "IRQ" : "   ", gpiod_to_irq(gdesc), gdesc->flags);
        seq_printf(s, "\n");
    }
}

#if 0

/**
 * @brief seq_file 起始回调：定位第 pos 个芯片
 *
 * @param[in] s   seq_file 上下文
 * @param[in] pos 起始索引
 *
 * @return 命中的芯片；越界返回 NULL
 *
 * @note 函数体处于 `#if 0` 中未参与编译；循环缺少花括号，`if` 直接作为
 *       list_for_each_entry 的循环体，可读性差。属代码现状，本批仅登记不改。
 */
static void *gpiolib_seq_start(struct seq_file *s, loff_t *pos)
{
    uint64_t flags;
    struct gpio_chip *chip = NULL;
    loff_t index = *pos;

    s->private = "";

    spin_lock_irq_save(&gpio_lock, flags);
    list_for_each_entry(chip, &gpio_chips, list)

    if (index-- == 0) {
        spin_unlock_irq_restore(&gpio_lock, flags);
        return chip;
    }

    spin_unlock_irq_restore(&gpio_lock, flags);

    return NULL;
}

/**
 * @brief seq_file 迭代回调：取链表中的下一个芯片
 *
 * @param[in] s   seq_file 上下文
 * @param[in] v   当前芯片
 * @param[in] pos 当前位置
 *
 * @return 下一个芯片；已到末尾返回 NULL
 *
 * @note 函数体处于 `#if 0` 中未参与编译。属代码现状，本批仅登记不改。
 */
static void *gpiolib_seq_next(struct seq_file *s, void *v, loff_t *pos)
{
    uint64_t flags;
    struct gpio_chip *chip = v;
    void *ret = NULL;

    spin_lock_irq_save(&gpio_lock, flags);

    if (list_is_last(&chip->list, &gpio_chips))
        ret = NULL;
    else
        ret = list_entry(chip->list.next, struct gpio_chip, list);

    spin_unlock_irq_restore(&gpio_lock, flags);

    s->private = "\n";
    ++*pos;

    return ret;
}

/**
 * @brief seq_file 停止回调
 *
 * 无持有资源需要释放，故为空实现。
 *
 * @param[in] s seq_file 上下文
 * @param[in] v 当前芯片
 *
 * @note 函数体处于 `#if 0` 中未参与编译。属代码现状，本批仅登记不改。
 */
static void gpiolib_seq_stop(struct seq_file *s, void *v)
{
}

/**
 * @brief 旧版 seq_file 输出回调（与 gpiolib_dump() 共用实现）
 *
 * @param[in] s seq_file 上下文
 * @param[in] v 当前芯片（未使用）
 *
 * @return 恒为 0
 *
 * @note 该声明处于 `#if 0` 分支，实际编译的是 `#else` 中的 gpiolib_dump()；
 *       两者共用同一函数体。属代码现状，本批仅登记不改。
 */
static int gpiolib_seq_show(struct seq_file *s, void *v)
#else

/**
 * @brief 输出所有 GPIO 芯片的概要
 *
 * 逐芯片打印编号区间、所属总线/设备、标签与是否可睡眠，随后调用芯片自带的
 * dbg_show，未提供时使用默认的 gpiolib_dbg_show()。
 *
 * @param[in] s seq_file 输出上下文
 *
 * @return 恒为 0
 */
int gpiolib_dump(struct seq_file *s)
#endif
{
    struct gpio_chip *chip;
    struct device    *dev;
    char              prefix[2] = {'\0', '\0'};

    list_for_each_entry(chip, &gpio_chips, list)
    {
        seq_printf(s, "%sGPIOs %d-%d", prefix, chip->base, chip->base + chip->ngpio - 1);
        dev = chip->parent;

        if (dev) {
            seq_printf(s, ", %s/%s", dev->bus ? dev->bus->name : "no-bus", dev_name(dev));
        }

        if (chip->label) {
            seq_printf(s, ", %s", chip->label);
        }

        if (chip->can_sleep) {
            seq_printf(s, ", can sleep");
        }

        seq_printf(s, ":\n");

        if (chip->dbg_show) {
            chip->dbg_show(s, chip);
        } else {
            gpiolib_dbg_show(s, chip);
        }

        prefix[0] = '\n';
    }

    return 0;
}
EXPORT_SYMBOL_GPL(gpiolib_dump);

#ifdef CONFIG_DEBUG_FS
static const struct seq_operations gpiolib_seq_ops = {
    .start = gpiolib_seq_start,
    .next  = gpiolib_seq_next,
    .stop  = gpiolib_seq_stop,
    .show  = gpiolib_seq_show,
};

/**
 * @brief debugfs 文件打开回调
 *
 * 用全局 seq_operations 初始化 seq_file。
 *
 * @param[in] inode 文件 inode（未使用）
 * @param[in] file  打开的文件
 *
 * @return seq_open() 的返回值
 */
static int gpiolib_open(struct inode *inode, struct file *file)
{
    return seq_open(file, &gpiolib_seq_ops);
}

static const struct file_operations gpiolib_operations = {
    .owner   = THIS_MODULE,
    .open    = gpiolib_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = seq_release,
};

/**
 * @brief 在 debugfs 中创建 GPIO 状态节点
 *
 * 创建 `/sys/kernel/debug/gpio`，其内容由 gpiolib_dump() 生成。
 *
 * @return 恒为 0
 */
static int __init gpiolib_debugfs_init(void)
{
    /* /sys/kernel/debug/gpio */
    (void)debugfs_create_file("gpio", S_IFREG | S_IRUGO, NULL, NULL, &gpiolib_operations);
    return 0;
}

subsys_initcall(gpiolib_debugfs_init);

#endif /* DEBUG_FS */
