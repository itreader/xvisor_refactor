/**
 * @file drivers/include/linux/of_gpio.h
 * @brief 中文简要说明
 */
/*
 * OF helpers for the GPIO API
 *
 * Copyright (c) 2007-2008  MontaVista Software, Inc.
 *
 * Author: Anton Vorontsov <avorontsov@ru.mvista.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/**
 * @file of_gpio.h
 * @brief Linux 设备树 GPIO 解析接口在 Xvisor 中的兼容层头文件。
 *
 * 本头文件紧接上方版权横幅之后展开，为移植驱动提供从设备树节点取得 GPIO 编号
 * 的一组接口、有效电平标志枚举以及内存映射 GPIO 芯片的辅助结构。文件按一个
 * 条件面切分：
 * - 启用 CONFIG_OF_GPIO 时给出解析入口与芯片注册接口的外部实现声明、内存映射
 *   芯片结构以及容器取回内联函数，实际工作由驱动侧的 GPIO 设备树支持文件承担；
 * - 未启用 CONFIG_OF_GPIO 时，上述接口全部退化为返回负 ENOSYS 的空桩或空函数体，
 *   让并不严格依赖 GPIO 支持的驱动也能完成链接。
 * 文件后半部分的计数与取号接口位于该条件面之外，两个配置面都能看到，但其调用
 * 目标随配置面而变，其中之一的真实调用还被恒假预处理分支整段屏蔽。
 */
#ifndef __LINUX_OF_GPIO_H
#define __LINUX_OF_GPIO_H

#include <linux/compiler.h>
#include <linux/errno.h>
#include <linux/gpio.h>
#include <linux/kernel.h>
#include <linux/of.h>

struct device_node;

/*
 * This is Linux-specific flags. By default controllers' and Linux' mapping
 * match, but GPIO controllers are free to translate their own flags to
 * Linux-specific in their .xlate callback. Though, 1:1 mapping is recommended.
 */
enum of_gpio_flags {
    OF_GPIO_ACTIVE_LOW = 0x1,
};

#ifdef CONFIG_OF_GPIO

/*
 * OF GPIO chip for memory mapped banks
 */
struct of_mm_gpio_chip {
    struct gpio_chip gc;
    void (*save_regs)(struct of_mm_gpio_chip *mm_gc);
    void __iomem *regs;
};

/**
 * @brief 由内嵌的芯片对象指针反推外层内存映射 GPIO 芯片结构指针。
 * @param[in] gc 嵌在目标结构中的 gpio_chip 成员指针。
 * @return 指向外层 of_mm_gpio_chip 结构的指针，可直接访问其寄存器基址等信息。
 * @note  仅做编译期成员偏移换算，不校验指针的真实归属；把非该结构内嵌的芯片
 *       指针传入会得到越界地址，调用方须自行保证来源。
 */
static inline struct of_mm_gpio_chip *to_of_mm_gpio_chip(struct gpio_chip *gc)
{
    return container_of(gc, struct of_mm_gpio_chip, gc);
}

/**
 * @brief 从设备树节点的命名列表属性中取出第若干个 GPIO 编号及其标志。
 * @param[in]  np        待解析的设备节点。
 * @param[in]  list_name 存放 GPIO 说明符列表的属性名，例如 gpios。
 * @param[in]  index     需要取出的说明符在列表中的下标。
 * @param[out] flags 可为空指针；非空时用于回填该 GPIO 的标志位。
 * @return 成功时返回可直接用于通用 GPIO 接口的编号；失败时返回负错误码。
 * @note  启用设备树 GPIO 支持的面上此处仅为外部声明，定义在驱动侧实现中，会先取
 *       描述符再换算为编号；未启用该支持的面上由同名空桩顶替。
 */
extern int of_get_named_gpio_flags(struct device_node *np, const char *list_name, int index, enum of_gpio_flags *flags);

/**
 * @brief 注册一个内存映射式的 GPIO 芯片分组。
 * @param[in] np    该芯片对应的设备节点。
 * @param[in] mm_gc 由调用方分配并填写好的内存映射芯片结构指针。
 * @return 成功时返回 0；失败时返回负错误码。
 * @note  仅外部声明，定义在驱动侧实现中：注册成功时会替调用方映射寄存器基址，
 *       并可选地保存芯片原有寄存器状态。
 */
extern int of_mm_gpiochip_add(struct device_node *np, struct of_mm_gpio_chip *mm_gc);

/**
 * @brief 把一个 GPIO 芯片登记到设备树解析框架中。
 * @param[in] gc 待登记的 gpio_chip 对象指针。
 * @note  仅外部声明，定义在驱动侧实现中：会补齐设备节点来源、在缺少转换回调时
 *       安装简单转换回调并挂上引脚映射范围，同时增加设备节点引用计数。
 */
extern void of_gpiochip_add(struct gpio_chip *gc);
/**
 * @brief 撤销 GPIO 芯片在设备树解析框架中的登记。
 * @param[in] gc 此前已登记的 gpio_chip 对象指针。
 * @note  仅外部声明，定义在驱动侧实现中：移除引脚映射范围并释放设备节点引用计数。
 */
extern void of_gpiochip_remove(struct gpio_chip *gc);
/**
 * @brief 通用的两元说明符设备树到 GPIO 编号转换回调。
 * @param[in]  gpiospec 从设备树中读到的 GPIO 说明符参数组。
 * @param[in]  gc       执行转换的 gpio_chip 对象指针。
 * @param[out] flags    可为空指针；非空时用于回填第二个参数中的标志位。
 * @return 成功时返回芯片内的 GPIO 编号；说明符元数不足或编号越界时返回负 EINVAL。
 * @note  仅外部声明，定义在驱动侧实现中，只做芯片内编号越界这一项检查。
 */
extern int  of_gpio_simple_xlate(struct gpio_chip *gc, const struct of_phandle_args *gpiospec, uint32_t *flags);

#else  /* CONFIG_OF_GPIO */

/* Drivers may not strictly depend on the GPIO support, so let them link. */
/**
 * @brief 设备树取 GPIO 编号及标志接口在未启用设备树 GPIO 支持时的空桩。
 * @param[in] np        待解析的设备节点；本实现不使用。
 * @param[in] list_name 存放 GPIO 说明符列表的属性名；本实现不使用。
 * @param[in] index     说明符在列表中的下标；本实现不使用。
 * @param[out] flags 回填标志位的输出指针；本实现从不写入该地址。
 * @return 恒返回负 ENOSYS，表示功能未实现、解析永远失败。
 * @note  形参一律不读取，仅保证链接通过，属代码现状，本批仅登记不改。
 */
static inline int of_get_named_gpio_flags(struct device_node *np, const char *list_name, int index, enum of_gpio_flags *flags)
{
    return -ENOSYS;
}

/**
 * @brief 通用说明符转换回调在未启用设备树 GPIO 支持时的空桩。
 * @param[in] gc       执行转换的 gpio_chip 对象指针；本实现不使用。
 * @param[in] gpiospec 从设备树中读到的 GPIO 说明符参数组；本实现不使用。
 * @param[out] flags 回填标志位的输出指针；本实现从不写入该地址。
 * @return 恒返回负 ENOSYS，表示功能未实现、转换永远失败。
 * @note  属代码现状，本批仅登记不改。
 */
static inline int of_gpio_simple_xlate(struct gpio_chip *gc, const struct of_phandle_args *gpiospec, uint32_t *flags)
{
    return -ENOSYS;
}

/**
 * @brief 芯片登记到设备树框架的接口在未启用设备树 GPIO 支持时的空桩。
 * @param[in] gc 待登记的 gpio_chip 对象指针；本实现不使用。
 * @note  函数体为一对空花括号，不做任何事，只让调用它的驱动能够链接，
 *       属代码现状，本批仅登记不改。
 */
static inline void of_gpiochip_add(struct gpio_chip *gc) {}

/**
 * @brief 撤销芯片设备树登记的接口在未启用设备树 GPIO 支持时的空桩。
 * @param[in] gc 此前登记的 gpio_chip 对象指针；本实现不使用。
 * @note  函数体为一对空花括号，不做任何事，属代码现状，本批仅登记不改。
 */
static inline void of_gpiochip_remove(struct gpio_chip *gc) {}

#endif /* CONFIG_OF_GPIO */

/**
 * @brief 统计设备节点中指定属性所列出的 GPIO 个数。
 * @param[in] np       需要统计 GPIO 数量的设备节点。
 * @param[in] propname 存放 GPIO 说明符列表的属性名。
 * @return 语义上应返回属性中定义的 GPIO 个数，说明符格式错误时返回负 EINVAL，
 *         属性缺失时返回负 ENOENT。
 * @note  真实计数本应交给按 gpio-cells 元数解析句柄参数的通用设备树函数完成，但
 *       该调用整段被恒假预处理分支屏蔽，函数体只剩返回零值的占位语句，因此上述
 *       错误码在当前实现里永远不会返回，属代码现状，本批仅登记不改。
 *
 * 设备树示例中一次列出四个 GPIO，其中第一与第三个位置是未指定的空说明符：其余
 * 两个位置分别由某个控制器引用加上编号与标志构成。按语义该函数应返回计数四。
 */
static inline int of_gpio_named_count(struct device_node *np, const char *propname)
{
    /* Fixme */
#if 0
    return of_count_phandle_with_args(np, propname, "#gpio-cells");
#endif
    return 0;
}

/**
 * @brief 统计设备节点中默认 gpios 属性所列出的 GPIO 个数。
 * @param[in] np 需要统计 GPIO 数量的设备节点。
 * @return 转发命名属性计数接口的返回值；受该接口占位实现限制，当前恒返回零。
 * @note  与按属性名计数的接口完全等价，只是把属性名硬编码为 gpios。
 */
static inline int of_gpio_count(struct device_node *np)
{
    return of_gpio_named_count(np, "gpios");
}

/**
 * @brief 取得设备节点默认 gpios 属性中第若干个 GPIO 的编号与标志。
 * @param[in]  np    需要从中取得 GPIO 的设备节点。
 * @param[in]  index 目标 GPIO 在属性列表中的下标。
 * @param[out] flags 用于回填该 GPIO 标志位的输出指针，允许为空。
 * @return 成功时返回可直接用于通用 GPIO 接口的编号，失败时返回相应的负错误码。
 * @note  转发到按属性名取号的接口，把属性名固定为 gpios；未启用设备树 GPIO 支持的
 *       面上由返回负 ENOSYS 的同名空桩接管调用目标。
 */
static inline int of_get_gpio_flags(struct device_node *np, int index, enum of_gpio_flags *flags)
{
    return of_get_named_gpio_flags(np, "gpios", index, flags);
}

/**
 * @brief 按指定属性名取得设备节点中某个 GPIO 的编号，不关心其标志位。
 * @param[in] np       需要从中取得 GPIO 的设备节点。
 * @param[in] propname 存放 GPIO 说明符列表的属性名。
 * @param[in] index    目标 GPIO 在属性列表中的下标。
 * @return 成功时返回可直接用于通用 GPIO 接口的编号，失败时返回相应的负错误码。
 * @note  转发到带标志输出的取号接口，并把标志输出指针置为空，表示调用方不消费
 *       有效电平一类的附加信息。
 */
static inline int of_get_named_gpio(struct device_node *np, const char *propname, int index)
{
    return of_get_named_gpio_flags(np, propname, index, NULL);
}

/**
 * @brief 从设备节点默认 gpios 属性中取得某个 GPIO 的编号，不关心其标志位。
 * @param[in] np    需要从中取得 GPIO 的设备节点。
 * @param[in] index 目标 GPIO 在属性列表中的下标。
 * @return 成功时返回可直接用于通用 GPIO 接口的编号，失败时返回相应的负错误码。
 * @note  转发到带标志输出的取号接口，属性名固定为 gpios 且标志输出指针置为空。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int of_get_gpio(struct device_node *np, int index)
{
    return of_get_gpio_flags(np, index, NULL);
}

#endif /* __LINUX_OF_GPIO_H */
