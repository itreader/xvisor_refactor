/**
 * @file drivers/pinctrl/core.c
 * @brief 中文简要说明
 */
/*
 * Core driver for the pin control subsystem
 *
 * Copyright (C) 2011-2012 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * Based on bits of regulator core, gpio core and clk core
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * Copyright (C) 2012 NVIDIA CORPORATION. All rights reserved.
 *
 * License terms: GNU General Public License (GPL) version 2
 */
/**
 * @file core.c
 * @author Linus Walleij (linus.walleij@linaro.org)
 * @brief pin control 子系统的核心实现：控制器注册、映射表管理、句柄与状态选择
 *
 * @details 本文件是 pinctrl 框架的中枢，按职责分为六块：
 *          一、控制器注册与引脚描述：pinctrl_init_controller() 校验驱动提供的
 *          pctlops、pmxops、confops 三张回调表，并把 desc 里的每个引脚建成
 *          struct pin_desc 存进 pctldev 的 pin_desc_tree 基数树；
 *          pinctrl_register()、pinctrl_register_and_init() 与 pinctrl_enable()
 *          是三种注册入口，pinctrl_unregister() 负责逆序拆除（函数表、分组表、
 *          引脚树、GPIO 范围）并释放设备对象。
 *          二、映射表登记与查表：pinctrl_register_map() 先逐条做与类型相关的
 *          校验，再把映射数组挂进全局 pinctrl_maps 链表（受
 *          pinctrl_maps_mutex 保护）；pinctrl_register_mappings() 登记深拷贝，
 *          pinctrl_unregister_map() 按数组首地址摘掉对应节点。
 *          三、句柄的取得与释放：pinctrl_get() 与其背后的 create_pinctrl()
 *          遍历映射表，把属于本设备的条目展开成状态与设置项，失败时按
 *          -EPROBE_DEFER 语义回退；pinctrl_put() 经 kref 引用计数归零后由
 *          pinctrl_free() 统一回收；devm_ 前缀的变体把这套生命周期交给
 *          设备资源管理。
 *          四、状态选择：pinctrl_lookup_state() 按名查状态，必要时可伪造
 *          dummy 状态；pinctrl_select_state() 与 pinctrl_commit_state() 先解除
 *          旧状态的 mux 占用再逐条生效，任一条目失败即回滚已生效部分并尝试恢复
 *          旧状态；CONFIG_PM 下另有 default、sleep、idle 三个入口。
 *          五、引脚占用与释放、GPIO 范围与 hogs：pinctrl_gpio_request()、
 *          pinctrl_gpio_free()、pinctrl_gpio_direction_input()、
 *          pinctrl_gpio_direction_output()、pinctrl_gpio_set_config() 只供
 *          gpiolib 内部调用，先用 GPIO 范围把全局 gpio 号换算成本控制器引脚号，
 *          再由 pinmux_request_gpio() 等维护 pin_desc 的占用计数与占用者；
 *          GPIO 范围的增删查由 pinctrl_add_gpio_range() 一组接口维护；
 *          pinctrl_claim_hogs() 为控制器自身建立 pinctrl 句柄并立即选中
 *          default 状态。
 *          六、debugfs 展示（整段受 CONFIG_DEBUG_FS 控制）：每设备的 pins、
 *          pingroups、gpio-ranges 三个节点，加上 pinctrl-devices、
 *          pinctrl-maps、pinctrl-handles 三个全局节点。
 *          并发约定：每个 pinctrl_device_t 的内部动作都要先持有
 *          pctldev->mutex；pinctrldev_list、pinctrl_list、pinctrl_maps 三条
 *          全局链表各有独立互斥锁；基数树本身不提供保护，依赖调用方持锁。
 *          数据结构定义与跨文件内部接口见 core.h。
 */
#define pr_fmt(fmt) "pinctrl core: " fmt

#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

#ifdef CONFIG_GPIOLIB
#include <asm-generic/gpio.h>
#endif

#include "core.h"
#include "devicetree.h"
#include "pinconf.h"
#include "pinmux.h"

/* 平台是否允许核心伪造 dummy 状态，由 pinctrl_provide_dummies() 置位 */
static bool pinctrl_dummy_state;

/* 保护 pinctrl_list（每设备句柄链表）的互斥锁 */
static DEFINE_MUTEX(pinctrl_list_mutex);

/* 保护 pinctrl_maps（映射表链表）的互斥锁，供 pinmux、pinconf 等文件共用 */
DEFINE_MUTEX(pinctrl_maps_mutex);

/* 保护 pinctrldev_list（控制器链表）的互斥锁 */
static DEFINE_MUTEX(pinctrldev_list_mutex);

/* 全局 pin controller 设备链表，元素为 pinctrl_device_t */
static LIST_HEAD(pinctrldev_list);

/* 全局 pinctrl 句柄链表，元素为 struct pinctrl */
static LIST_HEAD(pinctrl_list);

/* 全局映射表链表，元素为 struct pinctrl_maps */
LIST_HEAD(pinctrl_maps);

/**
 * @brief 声明本平台允许 pinctrl 核心伪造 dummy 状态
 *
 * @details 只把文件内的静态开关 pinctrl_dummy_state 置为真。没有 pinctrl
 *          驱动、却复用了会调用 pinctrl 接口的公共驱动的平台的探测路径早期
 *          调用本函数；此后 pinctrl_lookup_state() 查不到状态时不再返回
 *          -ENODEV，而是就地新建一个同名空状态，使调用方能够继续探测。
 *          开关无锁保护，也没有反向关闭的接口，属代码现状，本批仅登记不改。
 */
void pinctrl_provide_dummies(void)
{
    pinctrl_dummy_state = true;
}

/**
 * @brief 取 pin controller 的驱动侧名字
 *
 * @details 直接返回 desc 里的 name 字段，不取锁、不校验入参。注册流程
 *          pinctrl_init_controller() 已拒绝无名设备，因此返回值非空。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 该控制器注册时提供的名字
 */
const char *pinctrl_dev_get_name(pinctrl_device_t *pctldev)
{
    /* We're not allowed to register devices without name */
    return pctldev->desc->name;
}

EXPORT_SYMBOL_GPL(pinctrl_dev_get_name);

/**
 * @brief 取 pin controller 对应的设备模型名字
 *
 * @details 转调 dev_name() 读取 pctldev 的 device 对象名字，与
 *          pinctrl_dev_get_name() 返回的驱动侧 desc 名字可能不同；
 *          get_pinctrl_dev_from_devname() 的查表用的正是后者这种设备名。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 设备模型上的实例名
 */
const char *pinctrl_dev_get_devname(pinctrl_device_t *pctldev)
{
    return dev_name(pctldev->dev);
}

EXPORT_SYMBOL_GPL(pinctrl_dev_get_devname);

/**
 * @brief 取注册时随控制器传入的驱动私有数据
 *
 * @details 返回 pinctrl_register() 或 pinctrl_register_and_init() 传下来的
 *          driver_data 字段原值，pinctrl 核心从不读写它。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 驱动私有数据指针，未设置时为 `NULL`
 */
void *pinctrl_dev_get_drvdata(pinctrl_device_t *pctldev)
{
    return pctldev->driver_data;
}

EXPORT_SYMBOL_GPL(pinctrl_dev_get_drvdata);

/**
 * @brief 按设备实例名在全局控制器链表里查 pin controller 设备
 *
 * @details 持有 pinctrldev_list_mutex 遍历 pinctrldev_list，对每个设备取
 *          dev_name() 与入参逐字符比较，首个相等即命中；命中后先解锁再返回，
 *          遍历结束仍未命中时解锁并返回空指针。入参为空直接返回空指针。
 *          add_setting() 展开映射条目时用它在控制设备名字与本地 pctldev
 *          之间做转换。
 *
 * @param[in] devname 设备实例名，即 dev_name() 的返回值形式
 *
 * @return 命中时返回对应的 pinctrl_device_t；名为空或未命中时返回 `NULL`
 *
 * @note 上游内核文档还提到“按裸设备指针匹配且优先级更高”，本实现只做名字
 *       比较，没有该分支；原文与代码不符，已按实现改写。
 */
pinctrl_device_t *get_pinctrl_dev_from_devname(const char *devname)
{
    pinctrl_device_t *pctldev = NULL;

    if (!devname) {
        return NULL;
    }

    mutex_lock(&pinctrldev_list_mutex);

    list_for_each_entry(pctldev, &pinctrldev_list, node)
    {
        if (!strcmp(dev_name(pctldev->dev), devname)) {
            /* Matched on device name */
            mutex_unlock(&pinctrldev_list_mutex);
            return pctldev;
        }
    }

    mutex_unlock(&pinctrldev_list_mutex);

    return NULL;
}

/**
 * @brief 按设备树节点查 pin controller 设备
 *
 * @details 与 get_pinctrl_dev_from_devname() 同样的锁与遍历骨架，只是比较
 *          的对象换成每个设备 device 对象的 of_node 指针是否等于入参。
 *          本改编版本的结构体 device 若无 of_node 成员则整段无法编译，
 *          属代码现状，本批仅登记不改。
 *
 * @param[in] np 待匹配的设备树节点
 *
 * @return 命中时返回对应的 pinctrl_device_t；未命中时返回 `NULL`
 */
pinctrl_device_t *get_pinctrl_dev_from_of_node(struct device_node *np)
{
    pinctrl_device_t *pctldev;

    mutex_lock(&pinctrldev_list_mutex);

    list_for_each_entry(pctldev, &pinctrldev_list, node) if (pctldev->dev->of_node == np)
    {
        mutex_unlock(&pinctrldev_list_mutex);
        return pctldev;
    }

    mutex_unlock(&pinctrldev_list_mutex);

    return NULL;
}

/**
 * @brief 按引脚名反查该控制器内的引脚编号
 *
 * @details 不使用基数树，而是按下标 0 到 npins-1 遍历 desc 的 pins 数组，
 *          取出每一项的 number 再用 pin_desc_get() 到 pin_desc_tree 里取
 *          描述符；描述符存在且名字与入参完全相等时返回该编号。引脚号空间
 *          允许稀疏，故描述符为空时跳过继续。函数自身不加 pctldev->mutex，
 *          依赖调用方持锁或引脚表已稳定。
 *
 * @param[in] pctldev 在其中查找的 pin controller 设备
 * @param[in] name    待查找的引脚名
 *
 * @return 命中时返回引脚编号；遍历完未命中返回 -EINVAL
 */
int pin_get_from_name(pinctrl_device_t *pctldev, const char *name)
{
    unsigned i, pin;

    /* The pin number can be retrived from the pin controller descriptor */
    for (i = 0; i < pctldev->desc->npins; i++) {
        struct pin_desc *desc;

        pin  = pctldev->desc->pins[i].number;
        desc = pin_desc_get(pctldev, pin);

        /* Pin space may be sparse */
        if (desc && !strcmp(name, desc->name)) {
            return pin;
        }
    }

    return -EINVAL;
}

/**
 * @brief 按引脚编号取该引脚的名字
 *
 * @details 一次 pin_desc_tree 基数树查找：命中则返回描述符的 name，
 *          未命中则用 dev_err 打印出错的引脚号后返回空指针。
 *          原内核文档把第二个参数误写成引脚名，实际入参是编号。
 *
 * @param[in] pctldev 在其中查找的 pin controller 设备
 * @param[in] pin     引脚在本控制器编号空间里的序号
 *
 * @return 命中时返回引脚名；未命中时返回 `NULL`
 */
const char *pin_get_name(pinctrl_device_t *pctldev, const unsigned pin)
{
    const struct pin_desc *desc;

    desc = pin_desc_get(pctldev, pin);

    if (!desc) {
        dev_err(pctldev->dev, "failed to get pin(%d) name\n", pin);
        return NULL;
    }

    return desc->name;
}

/**
 * @brief 判断某个引脚在本控制器上是否真实存在
 *
 * @details 负数编号先直接判为无效；否则持 pctldev->mutex 到
 *          pin_desc_tree 里查一次，查到描述符即为有效。因为引脚号空间
 *          可以稀疏，desc->npins 之外的编号都可能不存在。
 *
 * @param[in] pctldev 待检查的 pin controller 设备
 * @param[in] pin     引脚编号，采用控制器本地编号空间
 *
 * @return 引脚存在返回真；编号为负或未注册返回假
 */
bool pin_is_valid(pinctrl_device_t *pctldev, int pin)
{
    struct pin_desc *pindesc;

    if (pin < 0) {
        return false;
    }

    mutex_lock(&pctldev->mutex);
    pindesc = pin_desc_get(pctldev, pin);
    mutex_unlock(&pctldev->mutex);

    return pindesc != NULL;
}

EXPORT_SYMBOL_GPL(pin_is_valid);

/**
 * @brief 批量删除一段引脚描述符并释放其内存
 *
 * @details 按下标遍历传入的 pins 数组的前 num_pins 项，拿每项的 number 到
 *          pin_desc_tree 里 radix_tree_lookup()：查到了就 radix_tree_delete()
 *          摘掉，并在 dynamic_name 为真时先释放动态分配的引脚名；循环体外层
 *          统一 kfree 描述符本身，未查到时该指针为空，释放空指针不产生作用。
 *          不加 pctldev->mutex：两条调用路径都已在安全时机——注册失败的
 *          错误回退（pinctrl_init_controller()）与控制器注销
 *          （pinctrl_unregister() 持锁段内）。
 *
 * @param[in] pctldev  持有引脚基数树的 pin controller 设备
 * @param[in] pins     待删除的引脚描述数组
 * @param[in] num_pins pins 数组中要处理的元素个数
 */
static void pinctrl_free_pindescs(pinctrl_device_t *pctldev, const struct pinctrl_pin_desc *pins, unsigned num_pins)
{
    int i;

    for (i = 0; i < num_pins; i++) {
        struct pin_desc *pindesc;

        pindesc = radix_tree_lookup(&pctldev->pin_desc_tree, pins[i].number);

        if (pindesc) {
            radix_tree_delete(&pctldev->pin_desc_tree, pins[i].number);

            if (pindesc->dynamic_name) {
                kfree(pindesc->name);
            }
        }

        kfree(pindesc);
    }
}

/**
 * @brief 把单个引脚登记进本控制器的引脚基数树
 *
 * @details 先用 pin_desc_get() 查重：编号已存在则 dev_err 报“重复注册”并返回
 *          -EINVAL。随后 kzalloc 一个 pin_desc，失败返回 -ENOMEM；填好
 *          pctldev 归属后，若驱动给了名字就直接引用（不拷贝），没给名字则
 *          动态生成：本改编版走的是恒真分支，用 vmm_zalloc 申请 64 字节缓冲，
 *          再由 vmm_snprintf 拼出形如 PIN 加无符号编号的名字；上游原来的
 *          kasprintf 写法留在恒假预处理分支里不参编。动态命名成功后置
 *          dynamic_name 为真，提示释放时要连带回收名字。最后填上 drv_data，
 *          radix_tree_insert() 入树并打 pr_debug。
 *
 * @param[in] pctldev 接收该引脚的 pin controller 设备
 * @param[in] pin     驱动提供的引脚描述项，取其 number、name、drv_data
 *
 * @return 登记成功返回 0；编号重复返回 -EINVAL；内存不足返回 -ENOMEM
 *
 * @note 动态命名分支里分配失败直接调用 BUG()，把可恢复的内存不足变成致命
 *       错误；因此其后的“名字为空即返回 -ENOMEM”判断永不生效。
 *       属代码现状，本批仅登记不改。
 */
static int pinctrl_register_one_pin(pinctrl_device_t *pctldev, const struct pinctrl_pin_desc *pin)
{
    struct pin_desc *pindesc;

    pindesc = pin_desc_get(pctldev, pin->number);

    if (pindesc) {
        dev_err(pctldev->dev, "pin %d already registered\n", pin->number);
        return -EINVAL;
    }

    pindesc = kzalloc(sizeof(*pindesc), GFP_KERNEL);

    if (!pindesc) {
        return -ENOMEM;
    }

    /* Set owner */
    pindesc->pctldev = pctldev;

    /* Copy basic pin info */
    if (pin->name) {
        pindesc->name = pin->name;
    } else {
#if 0
        pindesc->name = kasprintf(GFP_KERNEL, "PIN%u", pin->number);
#else
        char *str = vmm_zalloc(64);

        if (!str) {
            BUG();
        }

        vmm_snprintf(str, 64, "PIN%u", pin->number);
        pindesc->name = str;
#endif

        if (!pindesc->name) {
            kfree(pindesc);
            return -ENOMEM;
        }

        pindesc->dynamic_name = true;
    }

    pindesc->drv_data = pin->drv_data;

    radix_tree_insert(&pctldev->pin_desc_tree, pin->number, pindesc);
    pr_debug("registered pin %d (%s) on %s\n", pin->number, pindesc->name, pctldev->desc->name);
    return 0;
}

/**
 * @brief 依次登记驱动描述的全部引脚
 *
 * @details 从下标 0 走到 num_descs-1，逐项转调 pinctrl_register_one_pin()，
 *          任何一项失败立即把它的错误码原样返回，不做已登记引脚的回退；
 *          清理工作交由调用方 pinctrl_init_controller() 的错误路径统一用
 *          pinctrl_free_pindescs() 完成。
 *
 * @param[in] pctldev  接收这些引脚的 pin controller 设备
 * @param[in] pins     驱动提供的引脚描述数组
 * @param[in] num_descs pins 数组的元素个数
 *
 * @return 全部登记成功返回 0；中途失败返回该项的错误码
 */
static int pinctrl_register_pins(pinctrl_device_t *pctldev, const struct pinctrl_pin_desc *pins, unsigned num_descs)
{
    unsigned i;
    int      ret = 0;

    for (i = 0; i < num_descs; i++) {
        ret = pinctrl_register_one_pin(pctldev, &pins[i]);

        if (ret) {
            return ret;
        }
    }

    return 0;
}

/**
 * @brief 用给定 GPIO 范围把全局 gpio 号换算成本控制器的引脚号
 *
 * @details 先算偏移量：入参 gpio 减去范围的 base。范围若带 pins 指针，
 *          说明是引脚列表型范围，取 pins 数组里对应下标的元素作为引脚号；
 *          否则是线性范围，用 pin_base 加同一个偏移量。两种形态的差异
 *          就靠这一处分支消化。
 *          调用方必须先确认该 gpio 确实落在 range 内，例如先由
 *          pinctrl_get_device_gpio_range() 找到匹配范围；本函数无越界检查，
 *          偏移量直接当数组下标用。
 *
 * @param[in] range 用于换算的 GPIO 范围
 * @param[in] gpio  GPIO 子系统编号空间里的脚号
 *
 * @return 该 GPIO 对应的控制器本地引脚号
 */
static inline int gpio_to_pin(struct pinctrl_gpio_range *range, uint32_t gpio)
{
    uint32_t offset = gpio - range->base;

    if (range->pins) {
        return range->pins[offset];
    } else {
        return range->pin_base + offset;
    }
}

/**
 * @brief 在本控制器负责的 GPIO 范围里查找容纳给定 gpio 号的那一段
 *
 * @details 取 pctldev->mutex 后遍历 gpio_ranges 链表，按区间左闭右开判断
 *          base 到 base 加 npins 是否覆盖入参；命中即先解锁再返回该范围，
 *          全部不覆盖则解锁返回空指针。判断只看 gpio 号，不区分线性范围与
 *          引脚列表范围。
 *
 * @param[in] pctldev 待检查的 pin controller 设备
 * @param[in] gpio    GPIO 子系统编号空间里的脚号
 *
 * @return 命中时返回容纳该 gpio 的 GPIO 范围；未命中返回 `NULL`
 */
static struct pinctrl_gpio_range *pinctrl_match_gpio_range(pinctrl_device_t *pctldev, unsigned gpio)
{
    struct pinctrl_gpio_range *range = NULL;

    mutex_lock(&pctldev->mutex);
    /* Loop over the ranges */
    list_for_each_entry(range, &pctldev->gpio_ranges, node)
    {
        /* Check if we're in the valid range */
        if (gpio >= range->base && gpio < range->base + range->npins) {
            mutex_unlock(&pctldev->mutex);
            return range;
        }
    }
    mutex_unlock(&pctldev->mutex);
    return NULL;
}

#ifdef CONFIG_GPIOLIB
/**
 * @brief 判断与给定 gpio 同属一个 gpio_chip 的其它脚是否已有后端 pinctrl 范围
 *
 * @details 是 pinctrl_match_gpio_range() 的补充：后者查不到范围时，用本函数
 *          区分“控制器还没注册（该延迟探测）”与“这块 gpio_chip 本就没有
 *          pinctrl 后端（可以放过）”。先由 gpio_to_chip() 拿到该 gpio 所属
 *          的 chip，取不到就 WARN 并判为未就绪；随后持
 *          pinctrldev_list_mutex 遍历每个控制器，内层再持各自的
 *          pctldev->mutex 遍历其 gpio_ranges，只要有一段范围的 gpio 区间与
 *          chip 的 base 到 base 加 ngpio 区间相交，就提前解锁并返回真。
 *          双层锁在每条返回路径上都成对释放。全部不相交则返回假。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号
 *
 * @return 存在与本片 gpio_chip 重叠的范围（说明控制器已就绪）返回真；
 *         chip 取不到或一段都不重叠返回假
 */
static bool pinctrl_ready_for_gpio_range(unsigned gpio)
{
    pinctrl_device_t          *pctldev;
    struct pinctrl_gpio_range *range = NULL;
    struct gpio_chip          *chip  = gpio_to_chip(gpio);

    if (WARN(!chip, "no gpio_chip for gpio%i?", gpio)) {
        return false;
    }

    mutex_lock(&pinctrldev_list_mutex);

    /* Loop over the pin controllers */
    list_for_each_entry(pctldev, &pinctrldev_list, node)
    {
        /* Loop over the ranges */
        mutex_lock(&pctldev->mutex);
        list_for_each_entry(range, &pctldev->gpio_ranges, node)
        {
            /* Check if any gpio range overlapped with gpio chip */
            if (range->base + range->npins - 1 < chip->base || range->base > chip->base + chip->ngpio - 1) {
                continue;
            }

            mutex_unlock(&pctldev->mutex);
            mutex_unlock(&pinctrldev_list_mutex);
            return true;
        }
        mutex_unlock(&pctldev->mutex);
    }

    mutex_unlock(&pinctrldev_list_mutex);

    return false;
}
#else
/**
 * @brief 未启用 gpiolib 时的空桩：一律认为 pinctrl 已就绪
 *
 * @details 没有 gpio_chip 概念，无从判断范围是否重叠，故直接返回真，
 *          让 pinctrl_gpio_request() 在找不到 GPIO 范围时把错误码改成 0
 *          而不是继续向上报 -EPROBE_DEFER。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号，本实现不使用
 *
 * @return 恒为真
 */
static bool pinctrl_ready_for_gpio_range(unsigned gpio)
{
    return true;
}
#endif

/**
 * @brief 跨全部控制器找出负责某个 gpio 号的设备与其范围
 *
 * @details 持 pinctrldev_list_mutex 遍历 pinctrldev_list，对每个控制器调用
 *          pinctrl_match_gpio_range()（该调用内部会去取、放该设备的
 *          pctldev->mutex，因此这里的顺序是全局锁嵌套设备锁）；一旦命中，
 *          把设备与范围写进出参，解锁全局链表后返回 0。全程无人认领时
 *          解锁返回 -EPROBE_DEFER，表示该范围所属的控制器可能还没注册，
 *          调用方应推迟探测。
 *          出参不做判空，必须由调用方保证有效。
 *
 * @param[in]  gpio     GPIO 子系统编号空间里的脚号
 * @param[out] outdev   命中时写入负责该脚号的 pin controller 设备
 * @param[out] outrange 命中时写入被匹配到的 GPIO 范围
 *
 * @return 命中返回 0；无任何控制器覆盖该 gpio 返回 -EPROBE_DEFER
 */
static int pinctrl_get_device_gpio_range(unsigned gpio, pinctrl_device_t **outdev, struct pinctrl_gpio_range **outrange)
{
    pinctrl_device_t *pctldev = NULL;

    mutex_lock(&pinctrldev_list_mutex);

    /* Loop over the pin controllers */
    list_for_each_entry(pctldev, &pinctrldev_list, node)
    {
        struct pinctrl_gpio_range *range;

        range = pinctrl_match_gpio_range(pctldev, gpio);

        if (range) {
            *outdev   = pctldev;
            *outrange = range;
            mutex_unlock(&pinctrldev_list_mutex);
            return 0;
        }
    }

    mutex_unlock(&pinctrldev_list_mutex);

    return -EPROBE_DEFER;
}

/**
 * @brief 给某个控制器登记一段它负责的 GPIO 范围
 *
 * @details 持 pctldev->mutex 把 range 的链表节点追加到该设备的 gpio_ranges
 *          末尾，随后解锁。范围结构体由调用方持有，核心既不拷贝也不分配，
 *          因此其生命周期必须长于控制器；也不查重叠，重复登记会累积在表里。
 *          应在注册完 pin controller 之后调用。
 *
 * @param[in] pctldev 接收该范围的 pin controller 设备
 * @param[in] range   待登记的 GPIO 范围，其 node 字段被占用
 */
void pinctrl_add_gpio_range(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range)
{
    mutex_lock(&pctldev->mutex);
    list_add_tail(&range->node, &pctldev->gpio_ranges);
    mutex_unlock(&pctldev->mutex);
}

EXPORT_SYMBOL_GPL(pinctrl_add_gpio_range);

/**
 * @brief 一次给控制器登记多段连续的 GPIO 范围
 *
 * @details 按下标从 0 到 nranges-1 逐项转调 pinctrl_add_gpio_range()，
 *          即 ranges 数组必须是连续存放的、每项自带 node 的结构体数组；
 *          逐项加锁放锁，不保证整批的原子性，中途也不会失败回退。
 *
 * @param[in] pctldev 接收这些范围的 pin controller 设备
 * @param[in] ranges  GPIO 范围数组首地址
 * @param[in] nranges 数组中要登记的段数
 */
void pinctrl_add_gpio_ranges(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *ranges, unsigned nranges)
{
    int i;

    for (i = 0; i < nranges; i++) {
        pinctrl_add_gpio_range(pctldev, &ranges[i]);
    }
}

EXPORT_SYMBOL_GPL(pinctrl_add_gpio_ranges);

/**
 * @brief 按设备名找到控制器并把 GPIO 范围挂上去
 *
 * @details 先调 get_pinctrl_dev_from_devname() 查控制器；查不到时认为该设备
 *          尚未探测，返回 ERR_PTR 包装的 -EPROBE_DEFER 让调用方延后重试。
 *          查到了就调 pinctrl_add_gpio_range() 追加范围，并把设备指针返回。
 *          常用于机器表或驱动在控制器注册之后补登记 GPIO 范围的场景。
 *
 * @param[in] devname 目标 pin controller 的设备实例名
 * @param[in] range   待登记的 GPIO 范围，由调用方保活
 *
 * @return 成功返回挂上范围后的 pinctrl_device_t；设备名未命中返回
 *         ERR_PTR 包装的 -EPROBE_DEFER
 */
pinctrl_device_t *pinctrl_find_and_add_gpio_range(const char *devname, struct pinctrl_gpio_range *range)
{
    pinctrl_device_t *pctldev;

    pctldev = get_pinctrl_dev_from_devname(devname);

    /*
     * If we can't find this device, let's assume that is because
     * it has not probed yet, so the driver trying to register this
     * range need to defer probing.
     */
    if (!pctldev) {
        return ERR_PTR(-EPROBE_DEFER);
    }

    pinctrl_add_gpio_range(pctldev, range);

    return pctldev;
}

EXPORT_SYMBOL_GPL(pinctrl_find_and_add_gpio_range);

/**
 * @brief 按分组名取出该分组的引脚编号数组与个数
 *
 * @details 三步：先确认驱动的 pctlops 提供了 get_group_pins 回调，没有就返回
 *          -EINVAL；再用 pinctrl_get_group_selector() 把分组名换成分组序号，
 *          换不到时把它的负错误码原样返回；最后带着序号转调回调，把引脚数组
 *          与个数写进出参。自身不加 pctldev->mutex，回调返回的数据由驱动
 *          保活。
 *
 * @param[in]  pctldev   提供该分组的 pin controller 设备
 * @param[in]  pin_group 分组名
 * @param[out] pins      写入分组内引脚编号数组的首地址
 * @param[out] num_pins  写入分组内引脚个数
 *
 * @return 成功返回 0；驱动未提供回调或分组名无效返回 -EINVAL 或其透传值
 */
int pinctrl_get_group_pins(pinctrl_device_t *pctldev, const char *pin_group, const unsigned **pins, unsigned *num_pins)
{
    const struct pinctrl_ops *pctlops = pctldev->desc->pctlops;
    int                       gs;

    if (!pctlops->get_group_pins) {
        return -EINVAL;
    }

    gs = pinctrl_get_group_selector(pctldev, pin_group);

    if (gs < 0) {
        return gs;
    }

    return pctlops->get_group_pins(pctldev, gs, pins, num_pins);
}

EXPORT_SYMBOL_GPL(pinctrl_get_group_pins);

/**
 * @brief 不加锁地按控制器本地引脚号反查所属 GPIO 范围
 *
 * @details 遍历 pctldev->gpio_ranges：范围带 pins 数组时逐个元素与入参引脚号
 *          比较（引脚列表型范围允许非连续）；不带 pins 时按 pin_base 到
 *          pin_base 加 npins 的左闭右开区间判断。任一命中即返回该范围，
 *          遍历结束返回空指针。方向与 pinctrl_match_gpio_range() 相反，
 *          那边是 gpio 号进、引脚号出。
 *          调用前必须已持有 pctldev->mutex，或保证范围表不会并发改动，
 *          函数本身不取锁，故命名带 nolock。
 *
 * @param[in] pctldev 待查找的 pin controller 设备
 * @param[in] pin     控制器本地编号空间里的引脚号
 *
 * @return 命中时返回包含该引脚的 GPIO 范围；未命中返回 `NULL`
 */
struct pinctrl_gpio_range *pinctrl_find_gpio_range_from_pin_nolock(pinctrl_device_t *pctldev, uint32_t pin)
{
    struct pinctrl_gpio_range *range;

    /* Loop over the ranges */
    list_for_each_entry(range, &pctldev->gpio_ranges, node)
    {
        /* Check if we're in the valid range */
        if (range->pins) {
            int a;

            for (a = 0; a < range->npins; a++) {
                if (range->pins[a] == pin) {
                    return range;
                }
            }
        } else if (pin >= range->pin_base && pin < range->pin_base + range->npins) {
            return range;
        }
    }

    return NULL;
}

EXPORT_SYMBOL_GPL(pinctrl_find_gpio_range_from_pin_nolock);

/**
 * @brief 按控制器本地引脚号反查所属 GPIO 范围（加锁版）
 *
 * @details 只是 pinctrl_find_gpio_range_from_pin_nolock() 的加锁包装：
 *          取 pctldev->mutex，查完立即释放再返回结果。返回的范围指针在解锁后
 *          即失去保护，调用方只能读取快照信息。
 *
 * @param[in] pctldev 待查找的 pin controller 设备
 * @param[in] pin     控制器本地编号空间里的引脚号
 *
 * @return 命中时返回包含该引脚的 GPIO 范围；未命中返回 `NULL`
 */
struct pinctrl_gpio_range *pinctrl_find_gpio_range_from_pin(pinctrl_device_t *pctldev, uint32_t pin)
{
    struct pinctrl_gpio_range *range;

    mutex_lock(&pctldev->mutex);
    range = pinctrl_find_gpio_range_from_pin_nolock(pctldev, pin);
    mutex_unlock(&pctldev->mutex);

    return range;
}

EXPORT_SYMBOL_GPL(pinctrl_find_gpio_range_from_pin);

/**
 * @brief 从控制器上摘掉一段 GPIO 范围
 *
 * @details 持 pctldev->mutex 对 range 的链表节点执行 list_del() 后解锁。
 *          只做 unlink，不会把节点重新初始化，也不释放结构体本身，内存归
 *          调用方管；不校验该范围是否真的挂在本设备上，传错设备会导致
 *          链表破坏。
 *
 * @param[in] pctldev 要移除范围的 pin controller 设备
 * @param[in] range   待移除的 GPIO 范围
 */
void pinctrl_remove_gpio_range(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range)
{
    mutex_lock(&pctldev->mutex);
    list_del(&range->node);
    mutex_unlock(&pctldev->mutex);
}

EXPORT_SYMBOL_GPL(pinctrl_remove_gpio_range);

#ifdef CONFIG_GENERIC_PINCTRL_GROUPS

/**
 * @brief 返回本控制器已注册的 pin 分组个数
 *
 * @details 直接读 pctldev 的 num_groups 计数字段，不查基数树也不取锁；
 *          该计数由 pinctrl_generic_add_group() 与
 *          pinctrl_generic_remove_group() 维护。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 已注册分组数
 */
int pinctrl_generic_get_group_count(pinctrl_device_t *pctldev)
{
    return pctldev->num_groups;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_get_group_count);

/**
 * @brief 按分组序号返回该 pin 分组的名字
 *
 * @details 到 pctldev 的 pin_group_tree 基数树里 radix_tree_lookup()，
 *          查不到不报错，静默返回空指针；查到则返回 group_desc 的 name。
 *          不取 pctldev->mutex，依赖调用方持锁。
 *
 * @param[in] pctldev  目标 pin controller 设备
 * @param[in] selector 分组序号
 *
 * @return 命中时返回分组名；序号无效时返回 `NULL`
 */
const char *pinctrl_generic_get_group_name(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct group_desc *group;

    group = radix_tree_lookup(&pctldev->pin_group_tree, selector);

    if (!group) {
        return NULL;
    }

    return group->name;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_get_group_name);

/**
 * @brief 按分组序号取出分组成员引脚数组与其个数
 *
 * @details 到 pin_group_tree 里查该序号：查不到时用 dev_err 打印本函数名与
 *          出错的序号并返回 -EINVAL；查到则把 group_desc 里的 pins 与
 *          num_pins 原样写进出参，不做拷贝，返回 0。
 *          出参未判空，调用方必须传有效地址；不取 pctldev->mutex。
 *
 * @param[in]  pctldev   目标 pin controller 设备
 * @param[in]  selector  分组序号
 * @param[out] pins      写入分组成员引脚编号数组的首地址
 * @param[out] num_pins  写入分组成员个数
 *
 * @return 命中返回 0；序号无效返回 -EINVAL
 *
 * @note 分组描述符里成员数组是有符号整型指针，而出参声明为无符号 32 位
 *       整型指针，赋值两侧类型并不兼容；本工程 uint32_t 即 unsigned int，
 *       这里存在真实的指针类型不一致。属代码现状，本批仅登记不改。
 */
int pinctrl_generic_get_group_pins(pinctrl_device_t *pctldev, uint32_t selector, const uint32_t **pins, uint32_t *num_pins)
{
    struct group_desc *group;

    group = radix_tree_lookup(&pctldev->pin_group_tree, selector);

    if (!group) {
        dev_err(pctldev->dev, "%s could not find pingroup%i\n", __func__, selector);
        return -EINVAL;
    }

    *pins     = group->pins;
    *num_pins = group->num_pins;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_get_group_pins);

/**
 * @brief 按分组序号返回分组描述符本身
 *
 * @details 一次 pin_group_tree 基数树查找，查到返回 struct group_desc 指针，
 *          查不到返回空指针，由调用方自行判错。给出完整描述符是为了让驱动
 *          取到 data 私有字段，前两个 getter 只暴露名字与成员。
 *
 * @param[in] pctldev  目标 pin controller 设备
 * @param[in] selector 分组序号（上游文档里误写作 gselector）
 *
 * @return 命中返回分组描述符；未命中返回 `NULL`
 */
struct group_desc *pinctrl_generic_get_group(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct group_desc *group;

    group = radix_tree_lookup(&pctldev->pin_group_tree, selector);

    if (!group) {
        return NULL;
    }

    return group;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_get_group);

/**
 * @brief 新建并登记一个 pin 分组
 *
 * @details 用 devm_kzalloc 随设备分配一个 group_desc，失败返回 -ENOMEM；
 *          填入名字、成员引脚数组、个数与驱动私有数据四个字段后，以当前
 *          num_groups 作为索引 radix_tree_insert() 进 pin_group_tree，
 *          再把计数加一。因此分组序号总是按注册顺序递增分配，索引空间
 *          从 0 开始。
 *          锁由调用方负责：必须在持有 pctldev->mutex 时调用。
 *
 * @param[in] pctldev  接收该分组的 pin controller 设备
 * @param[in] name     分组名，由调用方保活
 * @param[in] pins     分组成员引脚编号数组
 * @param[in] num_pins 分组成员个数
 * @param[in] data     驱动私有数据，pinctrl 核心不读写
 *
 * @return 分配成功返回 0；内存不足返回 -ENOMEM
 *
 * @note radix_tree_insert() 的返回值被忽略，插入失败（例如同序号重复）时
 *       仍会把计数加一，造成表与计数不一致且不会报错。属代码现状，
 *       本批仅登记不改。
 */
int pinctrl_generic_add_group(pinctrl_device_t *pctldev, const char *name, int *pins, int num_pins, void *data)
{
    struct group_desc *group;

    group = devm_kzalloc(pctldev->dev, sizeof(*group), GFP_KERNEL);

    if (!group) {
        return -ENOMEM;
    }

    group->name     = name;
    group->pins     = pins;
    group->num_pins = num_pins;
    group->data     = data;

    radix_tree_insert(&pctldev->pin_group_tree, pctldev->num_groups, group);

    pctldev->num_groups++;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_add_group);

/**
 * @brief 按序号删除一个 pin 分组
 *
 * @details 先 radix_tree_lookup() 取描述符，取不到返回 -ENOENT；取到则
 *          radix_tree_delete() 摘掉节点、devm_kfree() 释放描述符，并把
 *          num_groups 计数减一，返回 0。锁由调用方负责。
 *          删除中间序号会在基数树里留下空洞，而计数只是简单减一，
 *          此后序号与树索引不再一一对应。
 *
 * @param[in] pctldev  目标 pin controller 设备
 * @param[in] selector 待删除分组的序号
 *
 * @return 删除成功返回 0；序号无效返回 -ENOENT
 *
 * @note 非末尾序号删除后 num_groups 与最大有效序号脱节，
 *       后续 pinctrl_generic_remove_last_group() 用计数减一当序号会删错
 *       或删空。属代码现状，本批仅登记不改。
 */
int pinctrl_generic_remove_group(pinctrl_device_t *pctldev, uint32_t selector)
{
    struct group_desc *group;

    group = radix_tree_lookup(&pctldev->pin_group_tree, selector);

    if (!group) {
        return -ENOENT;
    }

    radix_tree_delete(&pctldev->pin_group_tree, selector);
    devm_kfree(pctldev->dev, group);

    pctldev->num_groups--;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_generic_remove_group);

/**
 * @brief 清空本控制器的全部 pin 分组
 *
 * @details 用 radix_tree_for_each_slot() 从索引 0 起遍历 pin_group_tree，
 *          每命中一个槽就按该槽索引 radix_tree_delete() 摘掉，最后把
 *          num_groups 归零。描述符本身由 devm_kzalloc 随设备分配，
 *          这里刻意不释放，设备解绑时由资源管理回收。
 *          锁由调用方负责；唯一调用点是 pinctrl_unregister() 的持锁段。
 *
 * @param[in] pctldev 待清空的 pin controller 设备
 */
static void pinctrl_generic_free_groups(pinctrl_device_t *pctldev)
{
    struct radix_tree_iter iter;
    void __rcu           **slot;

    radix_tree_for_each_slot(slot, &pctldev->pin_group_tree, &iter, 0) radix_tree_delete(&pctldev->pin_group_tree, iter.index);

    pctldev->num_groups = 0;
}

#else
/**
 * @brief 未启用通用分组时释放分组的空实现
 *
 * @param[in] pctldev pin 控制器，未使用
 */
static inline void pinctrl_generic_free_groups(pinctrl_device_t *pctldev) {}
#endif /* CONFIG_GENERIC_PINCTRL_GROUPS */

/**
 * @brief 把 pin 分组的名字翻译成分组序号
 *
 * @details 走的是驱动回调而非通用基数树：先取 pctlops 的 get_groups_count
 *          得到分组总数，再从序号 0 逐个调用 get_group_name 取名字与入参
 *          比较，命中时 dev_dbg 打印命中序号并返回；走完全部序号仍不相等
 *          就 dev_err 报“无此分组”并返回 -EINVAL。
 *          不加 pctldev->mutex，也不检查 get_group_name 的返回值。
 *
 * @param[in] pctldev  负责该分组的 pin controller 设备
 * @param[in] pin_group 待查找的分组名
 *
 * @return 命中返回分组序号；未命中返回 -EINVAL
 *
 * @note 驱动回调若对某个序号返回空名字，strcmp 会直接解引用空指针；
 *       分组总数为 0 时也是直接落到报错分支。属代码现状，本批仅登记不改。
 */
int pinctrl_get_group_selector(pinctrl_device_t *pctldev, const char *pin_group)
{
    const struct pinctrl_ops *pctlops        = pctldev->desc->pctlops;
    unsigned                  ngroups        = pctlops->get_groups_count(pctldev);
    unsigned                  group_selector = 0;

    while (group_selector < ngroups) {
        const char *gname = pctlops->get_group_name(pctldev, group_selector);

        if (!strcmp(gname, pin_group)) {
            dev_dbg(pctldev->dev, "found group selector %u for %s\n", group_selector, pin_group);
            return group_selector;
        }

        group_selector++;
    }

    dev_err(pctldev->dev, "does not have pin group %s\n", pin_group);

    return -EINVAL;
}

/**
 * @brief 申请把一个 gpio 用作 GPIO 功能
 *
 * @details 只给 gpiolib 的 gpio_request() 语义调用，平台与其它驱动不得直接使用。
 *          先用 pinctrl_get_device_gpio_range() 定位控制器与范围：失败时若
 *          pinctrl_ready_for_gpio_range() 判定同片 gpio_chip 已有后端范围，
 *          就把错误码改写为 0 放过（说明这个 gpio 本就没有 pinctrl 后端），否则把
 *          -EPROBE_DEFER 原样返回让上层延迟。命中后持 pctldev->mutex，
 *          用 gpio_to_pin() 换算成本地引脚号，再交给
 *          pinmux_request_gpio() 记账并驱动占用，解锁后返回其结果。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号
 *
 * @return 申请成功或判定无需后端返回 0；找不到控制器且可能未就绪返回
 *         -EPROBE_DEFER；其它情况透传 pinmux 的错误码
 */
int pinctrl_gpio_request(unsigned gpio)
{
    pinctrl_device_t          *pctldev;
    struct pinctrl_gpio_range *range;
    int                        ret;
    int                        pin;

    ret = pinctrl_get_device_gpio_range(gpio, &pctldev, &range);

    if (ret) {
        if (pinctrl_ready_for_gpio_range(gpio)) {
            ret = 0;
        }

        return ret;
    }

    mutex_lock(&pctldev->mutex);

    /* Convert to the pin controllers number space */
    pin = gpio_to_pin(range, gpio);

    ret = pinmux_request_gpio(pctldev, range, pin, gpio);

    mutex_unlock(&pctldev->mutex);

    return ret;
}

EXPORT_SYMBOL_GPL(pinctrl_gpio_request);

/**
 * @brief 释放一个当前用作 GPIO 的引脚
 *
 * @details 与 pinctrl_gpio_request() 成对，只给 gpiolib 的 gpio_free() 语义
 *          调用。先定位 GPIO 范围，找不到就直接返回，不做任何补偿动作，
 *          也不借用 pinctrl_ready_for_gpio_range() 的判断；命中后持
 *          pctldev->mutex，把 gpio 号换算成本地引脚号，交给
 *          pinmux_free_gpio() 递减占用计数并在归零时清掉占用者，最后解锁。
 *          没有返回值，故释放失败无从上报。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号
 */
void pinctrl_gpio_free(unsigned gpio)
{
    pinctrl_device_t          *pctldev;
    struct pinctrl_gpio_range *range;
    int                        ret;
    int                        pin;

    ret = pinctrl_get_device_gpio_range(gpio, &pctldev, &range);

    if (ret) {
        return;
    }

    mutex_lock(&pctldev->mutex);

    /* Convert to the pin controllers number space */
    pin = gpio_to_pin(range, gpio);

    pinmux_free_gpio(pctldev, pin, range);

    mutex_unlock(&pctldev->mutex);
}

EXPORT_SYMBOL_GPL(pinctrl_gpio_free);

/**
 * @brief 请求把某个 gpio 的方向设为输入或输出
 *
 * @details 两个对外方向的公共实现：定位 GPIO 范围，失败时把错误码原样返回
 *          （不做未就绪放行）；成功则持 pctldev->mutex，把 gpio 号换算成
 *          本地引脚号后连同 input 标志交给 pinmux_gpio_direction()，
 *          解锁后透传其返回值。input 为真表示输入，为假表示输出。
 *
 * @param[in] gpio  GPIO 子系统编号空间里的脚号
 * @param[in] input 真表示切到输入方向，假表示切到输出方向
 *
 * @return 成功返回 0；找不到 GPIO 范围返回其错误码；否则透传 pinmux 的返回值
 */
static int pinctrl_gpio_direction(unsigned gpio, bool input)
{
    pinctrl_device_t          *pctldev;
    struct pinctrl_gpio_range *range;
    int                        ret;
    int                        pin;

    ret = pinctrl_get_device_gpio_range(gpio, &pctldev, &range);

    if (ret) {
        return ret;
    }

    mutex_lock(&pctldev->mutex);

    /* Convert to the pin controllers number space */
    pin = gpio_to_pin(range, gpio);
    ret = pinmux_gpio_direction(pctldev, range, pin, input);

    mutex_unlock(&pctldev->mutex);

    return ret;
}

/**
 * @brief 请求把某个 gpio 切到输入方向
 *
 * @details 仅给 gpiolib 的 gpio_direction_input() 语义使用，平台与其它驱动
 *          不得直接调用；实现即把 input 置真后转调 pinctrl_gpio_direction()。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号
 *
 * @return 透传 pinctrl_gpio_direction() 的返回值
 */
int pinctrl_gpio_direction_input(unsigned gpio)
{
    return pinctrl_gpio_direction(gpio, true);
}

EXPORT_SYMBOL_GPL(pinctrl_gpio_direction_input);

/**
 * @brief 请求把某个 gpio 切到输出方向
 *
 * @details 仅给 gpiolib 的 gpio_direction_output() 语义使用，平台与其它驱动
 *          不得直接调用；实现即把 input 置假后转调
 *          pinctrl_gpio_direction()。
 *
 * @param[in] gpio GPIO 子系统编号空间里的脚号
 *
 * @return 透传 pinctrl_gpio_direction() 的返回值
 */
int pinctrl_gpio_direction_output(unsigned gpio)
{
    return pinctrl_gpio_direction(gpio, false);
}

EXPORT_SYMBOL_GPL(pinctrl_gpio_direction_output);

/**
 * @brief 给某个用作 GPIO 的引脚下发一条配置
 *
 * @details 仅给 gpiolib 内部使用，例如改抖动滤波时间。流程与其它 gpio 入口
 *          相同：先定位 GPIO 范围，失败即返回错误码；随后持 pctldev->mutex，
 *          把 gpio 号换成本地引脚号，把入参配置打包成只含一个元素的
 *          数组，连同数组长度交给 pinconf_set_config() 写进硬件，解锁后
 *          透传返回值。
 *
 * @param[in] gpio   GPIO 子系统编号空间里的脚号
 * @param[in] config 要下发的单条配置编码，格式由具体控制器定义
 *
 * @return 成功返回 0；找不到 GPIO 范围返回其错误码；否则透传 pinconf 的返回值
 */
int pinctrl_gpio_set_config(unsigned gpio, uint64_t config)
{
    uint64_t                   configs[] = {config};
    struct pinctrl_gpio_range *range;
    pinctrl_device_t          *pctldev;
    int                        ret, pin;

    ret = pinctrl_get_device_gpio_range(gpio, &pctldev, &range);

    if (ret) {
        return ret;
    }

    mutex_lock(&pctldev->mutex);
    pin = gpio_to_pin(range, gpio);
    ret = pinconf_set_config(pctldev, pin, configs, ARRAY_SIZE(configs));
    mutex_unlock(&pctldev->mutex);

    return ret;
}

EXPORT_SYMBOL_GPL(pinctrl_gpio_set_config);

/**
 * @brief 在某个句柄的状态链表里按名字查状态
 *
 * @details 逐个比较 struct pinctrl_state 的 name 与入参，命中即返回首个
 *          匹配项；只比指针指向的字符串，不比较内容来源。不加任何锁，
 *          依赖调用方（add_setting、pinctrl_lookup_state）保证句柄稳定。
 *
 * @param[in] p    待查找的 pinctrl 句柄
 * @param[in] name 状态名，对应设备树里 pinctrl-N 属性的取值
 *
 * @return 命中返回该状态；未命中返回 `NULL`
 */
static struct pinctrl_state *find_state(struct pinctrl *p, const char *name)
{
    struct pinctrl_state *state;

    list_for_each_entry(state, &p->states, node) if (!strcmp(state->name, name)) return state;

    return NULL;
}

/**
 * @brief 新建一个空的 pinctrl 状态并挂到句柄上
 *
 * @details kzalloc 一个 pinctrl_state，失败返回 ERR_PTR 包装的 -ENOMEM；
 *          成功后把名字指针直接存入（不拷贝，字符串必须由映射表或调用方
 *          保活），初始化 settings 空链表，再追加到句柄的 states 末尾。
 *          不取 pinctrl_list_mutex，也不检查同名状态是否已存在，
 *          调用方需先经 find_state() 判过重。
 *
 * @param[in] p    承载新状态的 pinctrl 句柄
 * @param[in] name 状态名，只保存指针不改写内容
 *
 * @return 成功返回新建状态指针；内存不足返回 ERR_PTR 包装的 -ENOMEM
 */
static struct pinctrl_state *create_state(struct pinctrl *p, const char *name)
{
    struct pinctrl_state *state;

    state = kzalloc(sizeof(*state), GFP_KERNEL);

    if (!state) {
        return ERR_PTR(-ENOMEM);
    }

    state->name = name;
    INIT_LIST_HEAD(&state->settings);

    list_add_tail(&state->node, &p->states);

    return state;
}

/**
 * @brief 把一条映射条目展开成状态里的一条设置项
 *
 * @details 先在句柄里按映射条目的状态名找状态，没有就 create_state() 新建，
 *          新建失败（返回错误指针）时把错误码透传出去。DUMMY 型条目只要
 *          状态建好即可，直接返回 0 不产生设置项。随后 kzalloc 一个
 *          pinctrl_setting：类型取自条目；pctldev 优先用调用方传入的设备，
 *          为空时按条目的控制设备名 get_pinctrl_dev_from_devname() 查。
 *          两者都拿不到时释放设置项并区分情形报错——名字表明这是本设备
 *          自己的 hog（控制设备名与使用设备名相同）时返回 -ENODEV，因为
 *          hog 不能延迟；否则视为驱动尚未探测，打 dev_info 后返回
 *          -EPROBE_DEFER。设备确定后按条目类型分别交给
 *          pinmux_map_to_setting() 或 pinconf_map_to_setting() 解析载荷，
 *          未知类型给 -EINVAL；解析失败则释放设置项并回传错误码，
 *          成功才把它追加到状态的 settings 末尾。
 *          不加锁，由 create_pinctrl() 在持有 pinctrl_maps_mutex 时调用。
 *
 * @param[in] p       接收该设置项的 pinctrl 句柄
 * @param[in] pctldev 直接服务该条目的控制器；为空时按条目里的设备名自行查找
 * @param[in] map     待展开的映射条目
 *
 * @return 成功返回 0；内存不足返回 -ENOMEM；控制器缺位时按是否为 hog 返回
 *         -ENODEV 或 -EPROBE_DEFER；载荷解析失败透传其错误码或返回 -EINVAL
 */
static int add_setting(struct pinctrl *p, pinctrl_device_t *pctldev, const struct pinctrl_map *map)
{
    struct pinctrl_state   *state;
    struct pinctrl_setting *setting;
    int                     ret;

    state = find_state(p, map->name);

    if (!state) {
        state = create_state(p, map->name);
    }

    if (IS_ERR(state)) {
        return PTR_ERR(state);
    }

    if (map->type == PIN_MAP_TYPE_DUMMY_STATE) {
        return 0;
    }

    setting = kzalloc(sizeof(*setting), GFP_KERNEL);

    if (!setting) {
        return -ENOMEM;
    }

    setting->type = map->type;

    if (pctldev) {
        setting->pctldev = pctldev;
    } else {
        setting->pctldev = get_pinctrl_dev_from_devname(map->ctrl_dev_name);
    }

    if (!setting->pctldev) {
        kfree(setting);

        /* Do not defer probing of hogs (circular loop) */
        if (!strcmp(map->ctrl_dev_name, map->dev_name)) {
            return -ENODEV;
        }

        /*
         * OK let us guess that the driver is not there yet, and
         * let's defer obtaining this pinctrl handle to later...
         */
        dev_info(p->dev, "unknown pinctrl device %s in map entry, deferring probe", map->ctrl_dev_name);
        return -EPROBE_DEFER;
    }

    setting->dev_name = map->dev_name;

    switch (map->type) {
        case PIN_MAP_TYPE_MUX_GROUP:
            ret = pinmux_map_to_setting(map, setting);
            break;

        case PIN_MAP_TYPE_CONFIGS_PIN:
        case PIN_MAP_TYPE_CONFIGS_GROUP:
            ret = pinconf_map_to_setting(map, setting);
            break;

        default:
            ret = -EINVAL;
            break;
    }

    if (ret < 0) {
        kfree(setting);
        return ret;
    }

    list_add_tail(&setting->node, &state->settings);

    return 0;
}

/**
 * @brief 在全局句柄链表里按设备查找已存在的 pinctrl 句柄
 *
 * @details 持 pinctrl_list_mutex 遍历 pinctrl_list，比较每个句柄的 dev 指针
 *          是否等于入参设备；命中即解锁返回，遍历结束解锁返回空指针。
 *          返回的句柄不增加 kref 引用计数，调用方若要长期持有必须自行
 *          kref_get，否则可能与并发的 pinctrl_put() 竞争而被释放。
 *
 * @param[in] dev 待匹配的设备
 *
 * @return 命中返回该设备的 pinctrl 句柄；未命中返回 `NULL`
 *
 * @note 交出指针时不加引用也不持锁，句柄可能在调用方使用前被他人释放。
 *       属代码现状，本批仅登记不改。
 */
static struct pinctrl *find_pinctrl(struct device *dev)
{
    struct pinctrl *p;

    mutex_lock(&pinctrl_list_mutex);

    list_for_each_entry(p, &pinctrl_list, node) if (p->dev == dev)
    {
        mutex_unlock(&pinctrl_list_mutex);
        return p;
    }

    mutex_unlock(&pinctrl_list_mutex);
    return NULL;
}

static void pinctrl_free(struct pinctrl *p, bool inlist);

/**
 * @brief 为一台设备（或为一个控制器的 hog）新建 pinctrl 句柄
 *
 * @details kzalloc 一个 struct pinctrl，失败返回 ERR_PTR 包装的 -ENOMEM；
 *          记下设备指针并初始化 states 与 dt_maps 两条空链表，然后先调
 *          pinctrl_device_tree_to_map() 从设备树解析出该设备专属的映射，
 *          解析报错就释放句柄并把错误码转成 ERR_PTR 返回。
 *          接着持 pinctrl_maps_mutex 用 for_each_maps 双层遍历全局映射表，
 *          跳过 dev_name 与本设备名不符的条目；pctldev 非空表示这是在为
 *          该控制器认领 hog，此时连控制设备名不是它自己的条目也一并跳过。
 *          留下的条目交给 add_setting() 展开：返回 -EPROBE_DEFER 时立即
 *          解锁、pinctrl_free() 整个句柄并原样返回错误，因为延迟是最坏情况。
 *          出循环后若最后一条记录的结果仍是负值，同样回退并返回 ERR_PTR；
 *          一切正常则 kref_init() 置引用计数为 1，在 pinctrl_list_mutex
 *          保护下把句柄挂进全局 pinctrl_list 后返回。
 *
 * @param[in] dev     为该设备建立句柄，其设备名用于筛选映射条目
 * @param[in] pctldev 非空表示为这台控制器认领自身 hog，只收它自己服务的条目
 *
 * @return 成功返回新的 pinctrl 句柄；失败返回 ERR_PTR 包装的 -ENOMEM、
 *         -EPROBE_DEFER 或设备树解析、add_setting() 透传的错误码
 *
 * @note 循环外只判一次 ret，取的是最后一条映射的处理结果：更早条目的
 *       非延迟错误会被后续成功覆盖，与循环内注释宣称的“累积错误”不符。
 *       属代码现状，本批仅登记不改。
 */
static struct pinctrl *create_pinctrl(struct device *dev, pinctrl_device_t *pctldev)
{
    struct pinctrl           *p;
    const char               *devname;
    struct pinctrl_maps      *maps_node;
    int                       i;
    const struct pinctrl_map *map;
    int                       ret;

    /*
     * create the state cookie holder struct pinctrl for each
     * mapping, this is what consumers will get when requesting
     * a pin control handle with pinctrl_get()
     */
    p = kzalloc(sizeof(*p), GFP_KERNEL);

    if (!p) {
        return ERR_PTR(-ENOMEM);
    }

    p->dev = dev;
    INIT_LIST_HEAD(&p->states);
    INIT_LIST_HEAD(&p->dt_maps);

    ret = pinctrl_device_tree_to_map(p, pctldev);

    if (ret < 0) {
        kfree(p);
        return ERR_PTR(ret);
    }

    devname = dev_name(dev);

    mutex_lock(&pinctrl_maps_mutex);
    /* Iterate over the pin control maps to locate the right ones */
    for_each_maps(maps_node, i, map)
    {
        /* Map must be for this device */
        if (strcmp(map->dev_name, devname)) {
            continue;
        }

        /*
         * If pctldev is not null, we are claiming hog for it,
         * that means, setting that is served by pctldev by itself.
         *
         * Thus we must skip map that is for this device but is served
         * by other device.
         */
        if (pctldev && strcmp(dev_name(pctldev->dev), map->ctrl_dev_name)) {
            continue;
        }

        ret = add_setting(p, pctldev, map);

        /*
         * At this point the adding of a setting may:
         *
         * - Defer, if the pinctrl device is not yet available
         * - Fail, if the pinctrl device is not yet available,
         *   AND the setting is a hog. We cannot defer that, since
         *   the hog will kick in immediately after the device
         *   is registered.
         *
         * If the error returned was not -EPROBE_DEFER then we
         * accumulate the errors to see if we end up with
         * an -EPROBE_DEFER later, as that is the worst case.
         */
        if (ret == -EPROBE_DEFER) {
            pinctrl_free(p, false);
            mutex_unlock(&pinctrl_maps_mutex);
            return ERR_PTR(ret);
        }
    }
    mutex_unlock(&pinctrl_maps_mutex);

    if (ret < 0) {
        /* If some other error than deferral occurred, return here */
        pinctrl_free(p, false);
        return ERR_PTR(ret);
    }

    kref_init(&p->users);

    /* Add the pinctrl handle to the global list */
    mutex_lock(&pinctrl_list_mutex);
    list_add_tail(&p->node, &pinctrl_list);
    mutex_unlock(&pinctrl_list_mutex);

    return p;
}

/**
 * @brief 取得某设备的 pinctrl 句柄
 *
 * @details 入参设备为空时 WARN 并返回 ERR_PTR 包装的 -EINVAL。否则先
 *          find_pinctrl() 查全局链表：已有句柄（例如设备核心已经取过）
 *          就打个 dev_dbg，把 kref 引用计数加一后返回同一个句柄；
 *          查不到则 create_pinctrl() 现场展开映射新建一个，其错误码
 *          以 ERR_PTR 形式透传给调用方。
 *
 * @param[in] dev 需要引脚控制句柄的设备
 *
 * @return 成功返回句柄（新建立或复用并已加引用）；失败返回 ERR_PTR 包装的
 *         -EINVAL、-ENOMEM、-EPROBE_DEFER 等错误码
 */
struct pinctrl *pinctrl_get(struct device *dev)
{
    struct pinctrl *p;

    if (WARN_ON(!dev)) {
        return ERR_PTR(-EINVAL);
    }

    /*
     * See if somebody else (such as the device core) has already
     * obtained a handle to the pinctrl for this device. In that case,
     * return another pointer to it.
     */
    p = find_pinctrl(dev);

    if (p) {
        dev_dbg(dev, "obtain a copy of previously claimed pinctrl\n");
        kref_get(&p->users);
        return p;
    }

    return create_pinctrl(dev, NULL);
}

EXPORT_SYMBOL_GPL(pinctrl_get);

/**
 * @brief 释放单条设置项，必要时先解除其硬件占用
 *
 * @details 按设置项类型分派：MUX 型在 disable_setting 为真时先调
 *          pinmux_disable_setting() 归还引脚占用计数，随后一律
 *          pinmux_free_setting() 释放其动态载荷；两种 CONFIGS 型只调
 *          pinconf_free_setting() 释放载荷，配置本身不回滚——引脚电气配置
 *          没有“取消”语义；其余类型什么都不做。
 *          不负责把设置项从链表摘除，也不 kfree 设置项本身，那是调用方
 *          pinctrl_free() 的事。
 *
 * @param[in] disable_setting 真表示该设置项属于当前生效状态，需要先在软件
 *                            记录中解除 mux 占用
 * @param[in] setting         待释放的设置项
 */
static void pinctrl_free_setting(bool disable_setting, struct pinctrl_setting *setting)
{
    switch (setting->type) {
        case PIN_MAP_TYPE_MUX_GROUP:
            if (disable_setting) {
                pinmux_disable_setting(setting);
            }

            pinmux_free_setting(setting);
            break;

        case PIN_MAP_TYPE_CONFIGS_PIN:
        case PIN_MAP_TYPE_CONFIGS_GROUP:
            pinconf_free_setting(setting);
            break;

        default:
            break;
    }
}

/**
 * @brief 释放一个 pinctrl 句柄及其全部状态与设置项
 *
 * @details 全程持 pinctrl_list_mutex：用 safe 版本双层遍历句柄的 states 与
 *          每个状态的 settings，先经 pinctrl_free_setting() 处理——传入的
 *          解除标志是“该状态正等于 p->state”，即只对当前生效状态的 mux
 *          设置做软件解除——再 list_del 并 kfree 设置项；内层结束后 list_del
 *          并 kfree 状态本身。之后 pinctrl_device_tree_free_maps() 释放设备树
 *          解析出来的映射块。inlist 为真时把句柄从全局 pinctrl_list 摘掉，
 *          为假时（新建失败的回退路径，句柄还没入表）跳过这步，最后 kfree
 *          句柄并解锁。
 *
 * @param[in] p      待释放的 pinctrl 句柄
 * @param[in] inlist 真表示句柄已挂在全局链表上，需要一并摘除
 *
 * @note 整个清理过程跨着 pinctrl_list_mutex 调用 pinmux、pinconf 的驱动
 *       回调，锁粒度很大；释放完也没把 p->state 置空。属代码现状，
 *       本批仅登记不改。
 */
static void pinctrl_free(struct pinctrl *p, bool inlist)
{
    struct pinctrl_state   *state, *n1;
    struct pinctrl_setting *setting, *n2;

    mutex_lock(&pinctrl_list_mutex);
    list_for_each_entry_safe(state, n1, &p->states, node)
    {
        list_for_each_entry_safe(setting, n2, &state->settings, node)
        {
            pinctrl_free_setting(state == p->state, setting);
            list_del(&setting->node);
            kfree(setting);
        }
        list_del(&state->node);
        kfree(state);
    }

    pinctrl_device_tree_free_maps(p);

    if (inlist) {
        list_del(&p->node);
    }

    kfree(p);
    mutex_unlock(&pinctrl_list_mutex);
}

/**
 * @brief kref 引用计数归零时的释放回调
 *
 * @details 由 kref_put() 在引用计数降到 0 时调用，用 container_of 从嵌入的
 *          users 字段反推回 struct pinctrl，再以 inlist 为真调用
 *          pinctrl_free()，即连同全局 pinctrl_list 上的节点一起摘除并释放。
 *
 * @param[in] kref 句柄内嵌的引用计数对象，不是句柄本身
 */
static void pinctrl_release(struct kref *kref)
{
    struct pinctrl *p = container_of(kref, struct pinctrl, users);

    pinctrl_free(p, true);
}

/**
 * @brief 减少 pinctrl 句柄的引用计数，归零即回收
 *
 * @details 只做一次 kref_put()，把释放动作交给 pinctrl_release()。
 *          因此计数大于 1 时句柄仍然有效且留在全局链表上；降到 0 时才会
 *          拆除状态、设置项与设备树映射。控制器 hog 用的句柄在
 *          pinctrl_claim_hogs() 里额外加过一次引用，要等注销控制器时才归零。
 *          入参不判空也不校验有效性，重复 put 会导致提前释放或计数下溢。
 *
 * @param[in] p 之前由 pinctrl_get() 或 devm_pinctrl_get() 取得的句柄
 */
void pinctrl_put(struct pinctrl *p)
{
    kref_put(&p->users, pinctrl_release);
}

EXPORT_SYMBOL_GPL(pinctrl_put);

/**
 * @brief 从 pinctrl 句柄里按名字取状态
 *
 * @details 先 find_state() 精确匹配名字；查不到时看平台是否调用过
 *          pinctrl_provide_dummies()：允许伪造就 dev_dbg 后 create_state()
 *          建一个同名空状态返回（其错误码以 ERR_PTR 形式带出），不允许则
 *          返回 ERR_PTR 包装的 -ENODEV。调用方必须用 IS_ERR 判定。
 *
 * @param[in] p    待查找的 pinctrl 句柄
 * @param[in] name 状态名，如 default、sleep、init
 *
 * @return 命中或伪造成功返回状态指针；不允许伪造时返回 ERR_PTR 包装的
 *         -ENODEV，伪造时内存不足返回 ERR_PTR 包装的 -ENOMEM
 */
struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name)
{
    struct pinctrl_state *state;

    state = find_state(p, name);

    if (!state) {
        if (pinctrl_dummy_state) {
            /* create dummy state */
            dev_dbg(p->dev, "using pinctrl dummy state (%s)\n", name);
            state = create_state(p, name);
        } else {
            state = ERR_PTR(-ENODEV);
        }
    }

    return state;
}

EXPORT_SYMBOL_GPL(pinctrl_lookup_state);

/**
 * @brief 把一个 pinctrl 状态真正写到硬件上
 *
 * @details 先把旧状态里所有 MUX 型设置项逐条 pinmux_disable_setting()，
 *          仅清掉软件侧的引脚归属记录，新状态仍占用的分组会在下面的启用
 *          循环里被重新认领；随后把 p->state 置空——这是为了让失败回滚路径
 *          里的递归调用不再重复解除旧状态。接着遍历新状态的设置项，
 *          MUX 型走 pinmux_enable_setting()，两种 CONFIGS 型走
 *          pinconf_apply_setting()，其它类型直接判 -EINVAL；任一条失败就跳到
 *          回滚：dev_err 报“正在反向回退”，从头遍历新状态直到失败项之前，
 *          对其中 MUX 型逐条 pinmux_disable_setting()（电气配置无法撤销），
 *          然后若原先存在旧状态就用 pinctrl_select_state() 试图恢复，
 *          最后把失败码返回。全部成功则把 p->state 指向新状态并返回 0。
 *          整个过程不加 pinctrl_list_mutex 也不加各控制器的 pctldev->mutex，
 *          并发保护依赖调用方串行化。
 *
 * @param[in] p     请求切换状态的 pinctrl 句柄
 * @param[in] state 要选中并写到硬件的状态
 *
 * @return 切换成功返回 0；某条设置项应用失败返回其错误码，未知设置类型
 *         返回 -EINVAL
 *
 * @note 失败回滚只覆盖 MUX 设置，已写入的引脚电气配置留在硬件上；恢复旧状态
 *       时自身又失败也不上报。属代码现状，本批仅登记不改。
 */
static int pinctrl_commit_state(struct pinctrl *p, struct pinctrl_state *state)
{
    struct pinctrl_setting *setting, *setting2;
    struct pinctrl_state   *old_state = p->state;
    int                     ret;

    if (p->state) {
        /*
         * For each pinmux setting in the old state, forget SW's record
         * of mux owner for that pingroup. Any pingroups which are
         * still owned by the new state will be re-acquired by the call
         * to pinmux_enable_setting() in the loop below.
         */
        list_for_each_entry(setting, &p->state->settings, node)
        {
            if (setting->type != PIN_MAP_TYPE_MUX_GROUP) {
                continue;
            }

            pinmux_disable_setting(setting);
        }
    }

    p->state = NULL;

    /* Apply all the settings for the new state */
    list_for_each_entry(setting, &state->settings, node)
    {
        switch (setting->type) {
            case PIN_MAP_TYPE_MUX_GROUP:
                ret = pinmux_enable_setting(setting);
                break;

            case PIN_MAP_TYPE_CONFIGS_PIN:
            case PIN_MAP_TYPE_CONFIGS_GROUP:
                ret = pinconf_apply_setting(setting);
                break;

            default:
                ret = -EINVAL;
                break;
        }

        if (ret < 0) {
            goto unapply_new_state;
        }
    }

    p->state = state;

    return 0;

unapply_new_state:
    dev_err(p->dev, "Error applying setting, reverse things back\n");

    list_for_each_entry(setting2, &state->settings, node)
    {
        if (&setting2->node == &setting->node) {
            break;
        }

        /*
         * All we can do here is pinmux_disable_setting.
         * That means that some pins are muxed differently now
         * than they were before applying the setting (We can't
         * "unmux a pin"!), but it's not a big deal since the pins
         * are free to be muxed by another apply_setting.
         */
        if (setting2->type == PIN_MAP_TYPE_MUX_GROUP) {
            pinmux_disable_setting(setting2);
        }
    }

    /* There's no infinite recursive loop here because p->state is NULL */
    if (old_state) {
        pinctrl_select_state(p, old_state);
    }

    return ret;
}

/**
 * @brief 选中并激活一个 pinctrl 状态
 *
 * @details 幂等入口：句柄当前状态已经就是入参状态时直接返回 0，避免重复
 *          写硬件；否则交给 pinctrl_commit_state() 做真正的解除与生效。
 *          调用方需保证 state 是有效指针而非 ERR_PTR。
 *
 * @param[in] p     请求切换的 pinctrl 句柄
 * @param[in] state 要选中的状态
 *
 * @return 已是当前状态返回 0；否则透传 pinctrl_commit_state() 的结果
 */
int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *state)
{
    if (p->state == state) {
        return 0;
    }

    return pinctrl_commit_state(p, state);
}

EXPORT_SYMBOL_GPL(pinctrl_select_state);

/**
 * @brief 设备资源管理框架回调：释放托管的 pinctrl 句柄
 *
 * @details 把 res 当作保存句柄指针的槽位来解引用，取出句柄后调 pinctrl_put()
 *          减一次引用。设备解绑时由资源管理逐条触发，也可由
 *          devm_pinctrl_put() 提前主动触发。
 *
 * @param[in] dev 持有该资源的设备，本实现不使用
 * @param[in] res 资源记录，实际内容是 pinctrl 句柄指针所占的槽
 */
static void devm_pinctrl_release(struct device *dev, void *res)
{
    pinctrl_put(*(struct pinctrl **)res);
}

/**
 * @brief 资源托管版的 pinctrl_get()
 *
 * @details 先为“存放句柄指针的槽”分配一条设备资源记录，分配不到返回
 *          ERR_PTR 包装的 -ENOMEM；随后调 pinctrl_get() 拿句柄，成功就把
 *          句柄写进槽里并登记到设备上（解绑时自动 pinctrl_put），失败则
 *          回收那条槽并把错误指针原样返回。
 *          若需要提前销毁句柄，必须用 devm_pinctrl_put() 而不是普通
 *          pinctrl_put()，否则资源记录会残留。
 *
 * @param[in] dev 需要引脚控制句柄的设备
 *
 * @return 成功返回句柄；失败返回 ERR_PTR 包装的 -ENOMEM 或 pinctrl_get()
 *         透传的错误码
 */
struct pinctrl *devm_pinctrl_get(struct device *dev)
{
    struct pinctrl **ptr, *p;

    ptr = device_resource_alloc(devm_pinctrl_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    p = pinctrl_get(dev);

    if (!IS_ERR(p)) {
        *ptr = p;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return p;
}

EXPORT_SYMBOL_GPL(devm_pinctrl_get);

/**
 * @brief 资源管理框架的匹配回调：判断某条资源记录是否握着给定句柄
 *
 * @details 把 res 解释为句柄指针的槽，比较槽内的句柄指针与 data 是否相同，
 *          相同返回真。不校验 res 与槽内容的有效性。
 *
 * @param[in] dev  设备，本实现不使用
 * @param[in] res  待匹配的资源记录
 * @param[in] data 调用方要找的 pinctrl 句柄
 *
 * @return 记录中的句柄等于 data 返回真，否则返回假
 */
static int devm_pinctrl_match(struct device *dev, void *res, void *data)
{
    struct pinctrl **p = res;

    return *p == data;
}

/**
 * @brief 资源托管版的 pinctrl_put()
 *
 * @details 用句柄里记下的设备指针调 device_resource_release()，以
 *          devm_pinctrl_match 找到对应资源记录并触发 devm_pinctrl_release，
 *          从而真正减一次引用；正常情况下资源会被自动释放，只有需要提前
 *          归还时才调用本函数。释放失败（句柄不是用 devm_pinctrl_get()
 *          拿的）时结果被 WARN_ON 打印但不改变返回，函数本身无返回值。
 *
 * @param[in] p 之前由 devm_pinctrl_get() 取得的句柄
 */
void devm_pinctrl_put(struct pinctrl *p)
{
    WARN_ON(device_resource_release(p->dev, devm_pinctrl_release, devm_pinctrl_match, p));
}

EXPORT_SYMBOL_GPL(devm_pinctrl_put);

/**
 * @brief 校验一批映射条目并把它们登记进全局映射表链表
 *
 * @details 分两阶段。第一阶段逐条做静态检查，任何一条不合格立即返回，
 *          此时还没分配任何东西：dev_name 缺失报“没给设备”，name 缺失报
 *          “没给映射名”，非 DUMMY 型还要求 ctrl_dev_name 存在；随后按类型
 *          交给 pinmux_validate_map() 或 pinconf_validate_map() 深检，
 *          未知类型直接 pr_err 并返回 -EINVAL。
 *          第二阶段 kzalloc 一个 pinctrl_maps 节点，写入条目数；dup 为真时
 *          用 kmemdup 深拷贝整张条目数组（拷贝失败则释放节点返回 -ENOMEM），
 *          为假时只保存调用方数组的指针。最后在 pinctrl_maps_mutex 保护下
 *          把节点追加到 pinctrl_maps 末尾并解锁。
 *
 * @param[in] maps     映射条目数组首地址
 * @param[in] num_maps 数组元素个数
 * @param[in] dup      真表示核心需要自己拷一份；假表示只引用调用方的数组，
 *                     其生命周期必须长于这次登记
 *
 * @return 登记成功返回 0；条目字段缺失或类型非法返回 -EINVAL；
 *         节点或拷贝内存不足返回 -ENOMEM；类型深检失败透传其错误码
 *
 * @note dup 为真时链表里存的是副本指针，pinctrl_unregister_map() 按原始数组
 *       地址比对找不到该节点，故这类登记实际无法注销。属代码现状，
 *       本批仅登记不改。
 */
int pinctrl_register_map(const struct pinctrl_map *maps, unsigned num_maps, bool dup)
{
    int                  i, ret;
    struct pinctrl_maps *maps_node;

    pr_debug("add %u pinctrl maps\n", num_maps);

    /* First sanity check the new mapping */
    for (i = 0; i < num_maps; i++) {
        if (!maps[i].dev_name) {
            pr_err("failed to register map %s (%d): no device given\n", maps[i].name, i);
            return -EINVAL;
        }

        if (!maps[i].name) {
            pr_err("failed to register map %d: no map name given\n", i);
            return -EINVAL;
        }

        if (maps[i].type != PIN_MAP_TYPE_DUMMY_STATE && !maps[i].ctrl_dev_name) {
            pr_err("failed to register map %s (%d): no pin control device given\n", maps[i].name, i);
            return -EINVAL;
        }

        switch (maps[i].type) {
            case PIN_MAP_TYPE_DUMMY_STATE:
                break;

            case PIN_MAP_TYPE_MUX_GROUP:
                ret = pinmux_validate_map(&maps[i], i);

                if (ret < 0) {
                    return ret;
                }

                break;

            case PIN_MAP_TYPE_CONFIGS_PIN:
            case PIN_MAP_TYPE_CONFIGS_GROUP:
                ret = pinconf_validate_map(&maps[i], i);

                if (ret < 0) {
                    return ret;
                }

                break;

            default:
                pr_err("failed to register map %s (%d): invalid type given\n", maps[i].name, i);
                return -EINVAL;
        }
    }

    maps_node = kzalloc(sizeof(*maps_node), GFP_KERNEL);

    if (!maps_node) {
        return -ENOMEM;
    }

    maps_node->num_maps = num_maps;

    if (dup) {
        maps_node->maps = kmemdup(maps, sizeof(*maps) * num_maps, GFP_KERNEL);

        if (!maps_node->maps) {
            kfree(maps_node);
            return -ENOMEM;
        }
    } else {
        maps_node->maps = maps;
    }

    mutex_lock(&pinctrl_maps_mutex);
    list_add_tail(&maps_node->node, &pinctrl_maps);
    mutex_unlock(&pinctrl_maps_mutex);

    return 0;
}

/**
 * @brief 登记一整张机器侧引脚映射表
 *
 * @details 对 pinctrl_register_map() 的一层封装，固定以 dup 为真调用，
 *          即核心会为条目数组做一份浅拷贝（逐条拷结构体本身，数组里的
 *          名字与配置数组仍指向原处）。
 *
 * @param[in] maps     待登记的映射表条目数组
 * @param[in] num_maps 条目个数
 *
 * @return 透传 pinctrl_register_map() 的返回值
 */
int pinctrl_register_mappings(const struct pinctrl_map *maps, unsigned num_maps)
{
    return pinctrl_register_map(maps, num_maps, true);
}

EXPORT_SYMBOL_GPL(pinctrl_register_mappings);

/**
 * @brief 注销一批映射条目
 *
 * @details 在 pinctrl_maps_mutex 保护下遍历 pinctrl_maps 链表，比较节点的
 *          maps 指针是否等于入参数组地址；命中即 list_del 摘掉节点、kfree
 *          节点本身、解锁后返回，只处理第一个命中项。条目数组由调用方持有，
 *          本函数不释放它。
 *
 * @param[in] map 当初登记时传入的映射条目数组首地址
 *
 * @note 命中条件只看数组地址：以拷贝方式（dup 为真）登记的节点存的是副本
 *       地址，用原数组来注销永远找不到；注销也不检查是否仍有句柄在用这些
 *       条目。属代码现状，本批仅登记不改。
 */
void pinctrl_unregister_map(const struct pinctrl_map *map)
{
    struct pinctrl_maps *maps_node;

    mutex_lock(&pinctrl_maps_mutex);
    list_for_each_entry(maps_node, &pinctrl_maps, node)
    {
        if (maps_node->maps == map) {
            list_del(&maps_node->node);
            kfree(maps_node);
            mutex_unlock(&pinctrl_maps_mutex);
            return;
        }
    }
    mutex_unlock(&pinctrl_maps_mutex);
}

/**
 * @brief 把某个控制器自身切到 sleep 状态
 *
 * @details 供系统级睡眠流程调用：控制器自己的 hog 句柄与 sleep 状态都在
 *          pinctrl_claim_hogs() 里备好，两者都有效（非 ERR_PTR）时用
 *          pinctrl_commit_state() 直接生效并透传结果；任一不存在就静默
 *          返回 0，视作无需切换。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 无需切换返回 0；否则透传 pinctrl_commit_state() 的结果
 *
 * @note 判定只用了 IS_ERR，空指针也会被当成有效值送进 commit，
 *       而两者初值恰恰都是空（kzalloc 出来的设备对象）。属代码现状，
 *       本批仅登记不改。
 */
int pinctrl_force_sleep(pinctrl_device_t *pctldev)
{
    if (!IS_ERR(pctldev->p) && !IS_ERR(pctldev->hog_sleep)) {
        return pinctrl_commit_state(pctldev->p, pctldev->hog_sleep);
    }

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_force_sleep);

/**
 * @brief 把某个控制器自身切回 default 状态
 *
 * @details 与 pinctrl_force_sleep() 对称：hog 句柄与 hog_default 都有效
 *          （非 ERR_PTR）时用 pinctrl_commit_state() 生效并透传结果，
 *          否则静默返回 0。
 *
 * @param[in] pctldev 目标 pin controller 设备
 *
 * @return 无需切换返回 0；否则透传 pinctrl_commit_state() 的结果
 *
 * @note 同样只判 IS_ERR 不判空，未认领过 hog 的设备对象里两个字段都是空
 *       指针，此时会把空句柄送进 commit。属代码现状，本批仅登记不改。
 */
int pinctrl_force_default(pinctrl_device_t *pctldev)
{
    if (!IS_ERR(pctldev->p) && !IS_ERR(pctldev->hog_default)) {
        return pinctrl_commit_state(pctldev->p, pctldev->hog_default);
    }

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_force_default);

/**
 * @brief 设备探测完成时把引脚从 init 状态切到 default 状态
 *
 * @details 四道前置判断，任一不满足都返回 0 什么都不做：设备的 pins 信息
 *          不存在；init 状态是错误指针（没有该状态）；当前生效状态已经不是
 *          init（驱动自己选了别的状态）；default 状态是错误指针。全部通过
 *          才调 pinctrl_select_state() 选中 default，失败时 dev_err 报
 *          “无法激活 default 状态”并把错误码返回。
 *          对 pins 信息里的 p 句柄未判空，直接解引用。
 *
 * @param[in] dev 已完成探测、需要收尾切换引脚状态的设备
 *
 * @return 无需切换返回 0；切换成功返回 0；切换失败返回
 *         pinctrl_select_state() 的错误码
 */
int pinctrl_init_done(struct device *dev)
{
    struct dev_pin_info *pins = dev->pins;
    int                  ret;

    if (!pins) {
        return 0;
    }

    if (IS_ERR(pins->init_state)) {
        return 0; /* No such state */
    }

    if (pins->p->state != pins->init_state) {
        return 0; /* Not at init anyway */
    }

    if (IS_ERR(pins->default_state)) {
        return 0; /* No default state */
    }

    ret = pinctrl_select_state(pins->p, pins->default_state);

    if (ret) {
        dev_err(dev, "failed to activate default pinctrl state\n");
    }

    return ret;
}

#ifdef CONFIG_PM

/**
 * @brief 电源管理路径上选中指定状态的公共实现
 *
 * @details 状态是错误指针（该平台没配这个状态）时静默返回 0；否则拿设备
 *          pins 信息里记着的句柄调 pinctrl_select_state()，失败时 dev_err
 *          打印状态名并返回错误码。
 *          不判 dev->pins 是否为空，判空由三个上层入口负责。
 *
 * @param[in] dev   要切换引脚状态的设备
 * @param[in] state 目标状态，允许是 ERR_PTR 表示不存在
 *
 * @return 状态不存在或切换成功返回 0；否则返回 pinctrl_select_state() 的错误码
 */
static int pinctrl_pm_select_state(struct device *dev, struct pinctrl_state *state)
{
    struct dev_pin_info *pins = dev->pins;
    int                  ret;

    if (IS_ERR(state)) {
        return 0; /* No such state */
    }

    ret = pinctrl_select_state(pins->p, state);

    if (ret) {
        dev_err(dev, "failed to activate pinctrl state %s\n", state->name);
    }

    return ret;
}

/**
 * @brief 电源管理恢复路径：把设备引脚切回 default 状态
 *
 * @details 设备的 pins 信息不存在时直接返回 0，否则把 pins 里缓存的
 *          default 状态交给 pinctrl_pm_select_state()。
 *
 * @param[in] dev 要恢复默认引脚配置的设备
 *
 * @return 无需处理或切换成功返回 0；否则透传下层错误码
 */
int pinctrl_pm_select_default_state(struct device *dev)
{
    if (!dev->pins) {
        return 0;
    }

    return pinctrl_pm_select_state(dev, dev->pins->default_state);
}

EXPORT_SYMBOL_GPL(pinctrl_pm_select_default_state);

/**
 * @brief 电源管理挂起路径：把设备引脚切到 sleep 状态
 *
 * @details 设备的 pins 信息不存在时直接返回 0，否则把 pins 里缓存的
 *          sleep 状态交给 pinctrl_pm_select_state()。
 *
 * @param[in] dev 要切到睡眠引脚配置的设备
 *
 * @return 无需处理或切换成功返回 0；否则透传下层错误码
 */
int pinctrl_pm_select_sleep_state(struct device *dev)
{
    if (!dev->pins) {
        return 0;
    }

    return pinctrl_pm_select_state(dev, dev->pins->sleep_state);
}

EXPORT_SYMBOL_GPL(pinctrl_pm_select_sleep_state);

/**
 * @brief 电源管理空闲路径：把设备引脚切到 idle 状态
 *
 * @details 设备的 pins 信息不存在时直接返回 0，否则把 pins 里缓存的
 *          idle 状态交给 pinctrl_pm_select_state()。
 *
 * @param[in] dev 要进入空闲引脚配置的设备
 *
 * @return 无需处理或切换成功返回 0；否则透传下层错误码
 */
int pinctrl_pm_select_idle_state(struct device *dev)
{
    if (!dev->pins) {
        return 0;
    }

    return pinctrl_pm_select_state(dev, dev->pins->idle_state);
}

EXPORT_SYMBOL_GPL(pinctrl_pm_select_idle_state);
#endif

#ifdef CONFIG_DEBUG_FS

/**
 * @brief debugfs 回调：按引脚逐行 dump 本控制器已注册引脚
 *
 * @details 先输出已注册引脚总数，再持 pctldev->mutex 按下标遍历 desc 的
 *          pins 数组，取出编号后用 pin_desc_get() 查描述符；查不到说明
 *          引脚号空间稀疏，跳过不输出。命中则打印引脚号与名字，若驱动
 *          提供了 pin_dbg_show 回调，把 seq_file 与原引脚号一并交给它
 *          追加每引脚的私有信息，最后补一个换行。全程只读，解锁后返回 0。
 *
 * @param[in] s    seq_file 输出流，其 private 字段是本控制器设备
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 恒为 0
 */
static int pinctrl_pins_show(struct seq_file *s, void *what)
{
    pinctrl_device_t         *pctldev = s->private;
    const struct pinctrl_ops *ops     = pctldev->desc->pctlops;
    unsigned                  i, pin;

    seq_printf(s, "registered pins: %d\n", pctldev->desc->npins);

    mutex_lock(&pctldev->mutex);

    /* The pin number can be retrived from the pin controller descriptor */
    for (i = 0; i < pctldev->desc->npins; i++) {
        struct pin_desc *desc;

        pin  = pctldev->desc->pins[i].number;
        desc = pin_desc_get(pctldev, pin);

        /* Pin space may be sparse */
        if (!desc) {
            continue;
        }

        seq_printf(s, "pin %d (%s) ", pin, desc->name);

        /* Driver-specific info per pin */
        if (ops->pin_dbg_show) {
            ops->pin_dbg_show(pctldev, s, pin);
        }

        seq_puts(s, "\n");
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl_pins);

/**
 * @brief debugfs 回调：dump 本控制器的全部 pin 分组及其成员引脚
 *
 * @details 持 pctldev->mutex 后先问驱动的 get_groups_count 拿分组总数并打表头，
 *          再从序号 0 逐个走：取分组名，若驱动提供 get_group_pins 就调用它
 *          取成员数组与个数；调用报错的分组打印名字加“取引脚失败”标记，
 *          否则打印分组名，再逐个成员用 pin_get_name() 取名字打印。
 *          名字取不到时 WARN，并负责解锁后直接返回 -EINVAL——这是本函数
 *          唯一的非零出口，其余错误（驱动回调缺失）只是少打信息。
 *          驱动未提供 get_group_pins 时个数保持 0，只打印分组名行。
 *
 * @param[in] s    seq_file 输出流，其 private 字段是本控制器设备
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 正常输出完毕返回 0；某成员取不到引脚名返回 -EINVAL
 */
static int pinctrl_groups_show(struct seq_file *s, void *what)
{
    pinctrl_device_t         *pctldev = s->private;
    const struct pinctrl_ops *ops     = pctldev->desc->pctlops;
    unsigned                  ngroups, selector = 0;

    mutex_lock(&pctldev->mutex);

    ngroups = ops->get_groups_count(pctldev);

    seq_puts(s, "registered pin groups:\n");

    while (selector < ngroups) {
        const unsigned *pins     = NULL;
        unsigned        num_pins = 0;
        const char     *gname    = ops->get_group_name(pctldev, selector);
        const char     *pname;
        int             ret = 0;
        int             i;

        if (ops->get_group_pins) {
            ret = ops->get_group_pins(pctldev, selector, &pins, &num_pins);
        }

        if (ret) {
            seq_printf(s, "%s [ERROR GETTING PINS]\n", gname);
        } else {
            seq_printf(s, "group: %s\n", gname);

            for (i = 0; i < num_pins; i++) {
                pname = pin_get_name(pctldev, pins[i]);

                if (WARN_ON(!pname)) {
                    mutex_unlock(&pctldev->mutex);
                    return -EINVAL;
                }

                seq_printf(s, "pin %d (%s)\n", pins[i], pname);
            }

            seq_puts(s, "\n");
        }

        selector++;
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl_groups);

/**
 * @brief debugfs 回调：dump 本控制器登记的 GPIO 范围
 *
 * @details 打表头后持 pctldev->mutex 遍历 gpio_ranges，每段输出范围 id、
 *          名字与它所覆盖的 gpio 区间（base 到 base 加 npins 减一）。
 *          引脚列表型范围（带 pins 数组）额外把引脚号逐个列在花括号里，
 *          分隔符循环走到倒数第二个、末尾单独收尾；线性范围则改为打印
 *          pin_base 起始的引脚号区间。输出完解锁返回 0。
 *
 * @param[in] s    seq_file 输出流，其 private 字段是本控制器设备
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 恒为 0
 *
 * @note 花括号分支直接用 npins 减一作为循环上界，若某段引脚列表范围的
 *       个数为 0，无符号回绕成巨大上界并且随后越界读一次数组。
 *       属代码现状，本批仅登记不改。
 */
static int pinctrl_gpioranges_show(struct seq_file *s, void *what)
{
    pinctrl_device_t          *pctldev = s->private;
    struct pinctrl_gpio_range *range   = NULL;

    seq_puts(s, "GPIO ranges handled:\n");

    mutex_lock(&pctldev->mutex);

    /* Loop over the ranges */
    list_for_each_entry(range, &pctldev->gpio_ranges, node)
    {
        if (range->pins) {
            int a;
            seq_printf(s, "%u: %s GPIOS [%u - %u] PINS {", range->id, range->name, range->base, (range->base + range->npins - 1));

            for (a = 0; a < range->npins - 1; a++) {
                seq_printf(s, "%u, ", range->pins[a]);
            }

            seq_printf(s, "%u}\n", range->pins[a]);
        } else {
            seq_printf(
                s, "%u: %s GPIOS [%u - %u] PINS [%u - %u]\n", range->id, range->name, range->base, (range->base + range->npins - 1), range->pin_base,
                (range->pin_base + range->npins - 1));
        }
    }

    mutex_unlock(&pctldev->mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl_gpioranges);

/**
 * @brief debugfs 回调：列出全局已注册的 pin controller 及其能力
 *
 * @details 先打表头，然后在 pinctrldev_list_mutex 保护下遍历 pinctrldev_list，
 *          每个设备打印一行：驱动侧名字，随后按 desc 里是否挂了 pmxops、
 *          confops 分别打 yes 或 no，表示该控制器是否实现 pinmux 与 pinconf。
 *          不进入各设备的 pctldev->mutex，只读注册期就固定的字段。
 *
 * @param[in] s    seq_file 输出流
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 恒为 0
 */
static int pinctrl_devices_show(struct seq_file *s, void *what)
{
    pinctrl_device_t *pctldev;

    seq_puts(s, "name [pinmux] [pinconf]\n");

    mutex_lock(&pinctrldev_list_mutex);

    list_for_each_entry(pctldev, &pinctrldev_list, node)
    {
        seq_printf(s, "%s ", pctldev->desc->name);

        if (pctldev->desc->pmxops) {
            seq_puts(s, "yes ");
        } else {
            seq_puts(s, "no ");
        }

        if (pctldev->desc->confops) {
            seq_puts(s, "yes");
        } else {
            seq_puts(s, "no");
        }

        seq_puts(s, "\n");
    }

    mutex_unlock(&pinctrldev_list_mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl_devices);

/**
 * @brief 把映射类型枚举翻译成供 debugfs 打印的短字符串
 *
 * @details 函数内部有一张静态名字表，顺序按枚举值排定（无效、伪状态、
 *          复用分组、单引脚配置、分组配置）。序号落在表内就返回对应名字，
 *          否则返回 UNKNOWN，避免越界读表。
 *
 * @param[in] type 映射条目或设置项的类型枚举值
 *
 * @return 类型对应的可读名字，越界时为 UNKNOWN
 *
 * @note 名字表与枚举值的对应关系靠人工维护，枚举一旦插入新项而表未同步，
 *       打印出的类型名就会错位而不报错。属代码现状，本批仅登记不改。
 */
static inline const char *map_type(enum pinctrl_map_type type)
{
    static const char *const names[] = {
        "INVALID", "DUMMY_STATE", "MUX_GROUP", "CONFIGS_PIN", "CONFIGS_GROUP",
    };

    if (type >= ARRAY_SIZE(names)) {
        return "UNKNOWN";
    }

    return names[type];
}

/**
 * @brief debugfs 回调：dump 全局映射表里的每一条映射
 *
 * @details 打表头后持 pinctrl_maps_mutex，用 for_each_maps 双层宏依次走链表
 *          节点与节点内条目：每条先打印使用设备名、状态名与 map_type()
 *          翻译出的类型（同时带原始枚举值），非 DUMMY 型再补一行控制设备名；
 *          然后 MUX 型交给 pinmux_show_map()、两种 CONFIGS 型交给
 *          pinconf_show_map() 追加各自细节，其余类型不追加，最后补一个换行。
 *          遍历结束解锁返回 0，全程只读链表快照。
 *
 * @param[in] s    seq_file 输出流
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 恒为 0
 */
static int pinctrl_maps_show(struct seq_file *s, void *what)
{
    struct pinctrl_maps      *maps_node;
    int                       i;
    const struct pinctrl_map *map;

    seq_puts(s, "Pinctrl maps:\n");

    mutex_lock(&pinctrl_maps_mutex);
    for_each_maps(maps_node, i, map)
    {
        seq_printf(s, "device %s\nstate %s\ntype %s (%d)\n", map->dev_name, map->name, map_type(map->type), map->type);

        if (map->type != PIN_MAP_TYPE_DUMMY_STATE) {
            seq_printf(s, "controlling device %s\n", map->ctrl_dev_name);
        }

        switch (map->type) {
            case PIN_MAP_TYPE_MUX_GROUP:
                pinmux_show_map(s, map);
                break;

            case PIN_MAP_TYPE_CONFIGS_PIN:
            case PIN_MAP_TYPE_CONFIGS_GROUP:
                pinconf_show_map(s, map);
                break;

            default:
                break;
        }

        seq_putc(s, '\n');
    }
    mutex_unlock(&pinctrl_maps_mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl_maps);

/**
 * @brief debugfs 回调：dump 全部 pinctrl 句柄及其展开出来的设置项
 *
 * @details 打表头后持 pinctrl_list_mutex 三层遍历：每个句柄打印设备名与
 *          当前生效状态（没有则打 none）；每个状态缩进打印状态名；
 *          每条设置项先打印 map_type() 翻译的类型与服务它的控制器名
 *          （经 pinctrl_dev_get_name() 取），再按类型把细节交给
 *          pinmux_show_setting() 或 pinconf_show_setting() 追加，未知类型
 *          不追加内容。遍历结束解锁返回 0。
 *          只锁了句柄链表，不锁各控制器的 pctldev->mutex，也不锁状态的
 *          settings 链表。
 *
 * @param[in] s    seq_file 输出流
 * @param[in] what seq_file 遍历回调的附加参数，本实现不使用
 *
 * @return 恒为 0
 *
 * @note 与并发的状态切换或句柄释放之间存在数据竞争，debugfs 读取时
 *       可能踩到正在被拆开的设置项。属代码现状，本批仅登记不改。
 */
static int pinctrl_show(struct seq_file *s, void *what)
{
    struct pinctrl         *p;
    struct pinctrl_state   *state;
    struct pinctrl_setting *setting;

    seq_puts(s, "Requested pin control handlers their pinmux maps:\n");

    mutex_lock(&pinctrl_list_mutex);

    list_for_each_entry(p, &pinctrl_list, node)
    {
        seq_printf(s, "device: %s current state: %s\n", dev_name(p->dev), p->state ? p->state->name : "none");

        list_for_each_entry(state, &p->states, node)
        {
            seq_printf(s, "  state: %s\n", state->name);

            list_for_each_entry(setting, &state->settings, node)
            {
                pinctrl_device_t *pctldev = setting->pctldev;

                seq_printf(s, "    type: %s controller %s ", map_type(setting->type), pinctrl_dev_get_name(pctldev));

                switch (setting->type) {
                    case PIN_MAP_TYPE_MUX_GROUP:
                        pinmux_show_setting(s, setting);
                        break;

                    case PIN_MAP_TYPE_CONFIGS_PIN:
                    case PIN_MAP_TYPE_CONFIGS_GROUP:
                        pinconf_show_setting(s, setting);
                        break;

                    default:
                        break;
                }
            }
        }
    }

    mutex_unlock(&pinctrl_list_mutex);

    return 0;
}

DEFINE_SHOW_ATTRIBUTE(pinctrl);

/* pinctrl 在 debugfs 里的根目录，由 pinctrl_init_debugfs() 建立 */
static struct dentry *debugfs_root;

/**
 * @brief 为单个 pin controller 建立它在 debugfs 下的目录与只读节点
 *
 * @details 目录名优先做区分：若驱动侧名字与设备实例名不同，用
 *          devm_kasprintf 把两者用短横线拼起来（分配失败打 pr_warn 后直接
 *          放弃）；相同则直接用设备实例名。随后在 pinctrl 根目录下建目录，
 *          句柄存进 pctldev->device_root，建不出来（错误指针或空）就告警返回。
 *          目录就绪后固定创建 pins、pingroups、gpio-ranges 三个只读文件，
 *          把本设备指针作为 seq 回调的 private；再按 desc 是否提供 pmxops、
 *          confops 分别请 pinmux 与 pinconf 层往同一目录追加各自节点。
 *          调用点 pinctrl_enable() 已把设备挂上全局链表，这里不额外加锁。
 *
 * @param[in] pctldev 需要建立调试目录的 pin controller 设备
 */
static void pinctrl_init_device_debugfs(pinctrl_device_t *pctldev)
{
    struct dentry *device_root;
    const char    *debugfs_name;

    if (pctldev->desc->name && strcmp(dev_name(pctldev->dev), pctldev->desc->name)) {
        debugfs_name = devm_kasprintf(pctldev->dev, GFP_KERNEL, "%s-%s", dev_name(pctldev->dev), pctldev->desc->name);

        if (!debugfs_name) {
            pr_warn("failed to determine debugfs dir name for %s\n", dev_name(pctldev->dev));
            return;
        }
    } else {
        debugfs_name = dev_name(pctldev->dev);
    }

    device_root          = debugfs_create_dir(debugfs_name, debugfs_root);
    pctldev->device_root = device_root;

    if (IS_ERR(device_root) || !device_root) {
        pr_warn("failed to create debugfs directory for %s\n", dev_name(pctldev->dev));
        return;
    }

    debugfs_create_file("pins", S_IFREG | S_IRUGO, device_root, pctldev, &pinctrl_pins_fops);
    debugfs_create_file("pingroups", S_IFREG | S_IRUGO, device_root, pctldev, &pinctrl_groups_fops);
    debugfs_create_file("gpio-ranges", S_IFREG | S_IRUGO, device_root, pctldev, &pinctrl_gpioranges_fops);

    if (pctldev->desc->pmxops) {
        pinmux_init_device_debugfs(device_root, pctldev);
    }

    if (pctldev->desc->confops) {
        pinconf_init_device_debugfs(device_root, pctldev);
    }
}

/**
 * @brief 递归删掉某个 pin controller 的 debugfs 目录
 *
 * @details 只调一次 debugfs_remove_recursive() 摘掉 pctldev->device_root
 *          及其下全部节点；句柄字段不清空，重复调用会二次删除同一 dentry。
 *          由 pinctrl_unregister() 在持有 pctldev->mutex 时调用。
 *
 * @param[in] pctldev 要清理调试目录的 pin controller 设备
 */
static void pinctrl_remove_device_debugfs(pinctrl_device_t *pctldev)
{
    debugfs_remove_recursive(pctldev->device_root);
}

/**
 * @brief 建立 pinctrl 子系统在 debugfs 里的根目录与全局只读节点
 *
 * @details 在 debugfs 根部建名为 pinctrl 的目录；失败（错误指针或空）时
 *          pr_warn 告警并把根句柄置空后返回，后续每设备的目录建在空根下
 *          由 debugfs 接口自行容错。成功后创建三个只读文件：
 *          pinctrl-devices 列出控制器、pinctrl-maps 列出映射表、
 *          pinctrl-handles 列出句柄，三者的 private 都为空，数据源是各自
 *          加锁遍历的全局链表。由模块初始化函数 pinctrl_init() 调用一次。
 */
static void pinctrl_init_debugfs(void)
{
    debugfs_root = debugfs_create_dir("pinctrl", NULL);

    if (IS_ERR(debugfs_root) || !debugfs_root) {
        pr_warn("failed to create debugfs directory\n");
        debugfs_root = NULL;
        return;
    }

    debugfs_create_file("pinctrl-devices", S_IFREG | S_IRUGO, debugfs_root, NULL, &pinctrl_devices_fops);
    debugfs_create_file("pinctrl-maps", S_IFREG | S_IRUGO, debugfs_root, NULL, &pinctrl_maps_fops);
    debugfs_create_file("pinctrl-handles", S_IFREG | S_IRUGO, debugfs_root, NULL, &pinctrl_fops);
}

#else /* CONFIG_DEBUG_FS */

/**
 * @brief 未启用 debugfs 时为单个 pin controller 建目录的空实现
 *
 * @param[in] pctldev pin 控制器，未使用
 */
static void pinctrl_init_device_debugfs(pinctrl_device_t *pctldev) {}

/**
 * @brief 未启用 debugfs 时注册 pinctrl 根目录的空实现
 */
static void pinctrl_init_debugfs(void) {}

/**
 * @brief 未启用 debugfs 时删除目录的空实现
 *
 * @param[in] pctldev pin 控制器，未使用
 */
static void pinctrl_remove_device_debugfs(pinctrl_device_t *pctldev) {}

#endif

/**
 * @brief 校验控制器核心回调 pctlops 是否具备最低能力
 *
 * @details 三项硬性要求：回调表本身存在，且提供 get_groups_count 与
 *          get_group_name。分组引脚查询与每引脚调试输出都允许缺省。
 *          由 pinctrl_init_controller() 在分配好设备对象之后、登记引脚
 *          之前调用，此时设备尚未发布，函数自身不取锁。
 *
 * @param[in] pctldev 待校验的 pin controller 设备，其 desc 提供 pctlops 表
 *
 * @return 校验通过返回 0；回调表缺失或必备回调为空返回 -EINVAL
 */
static int pinctrl_check_ops(pinctrl_device_t *pctldev)
{
    const struct pinctrl_ops *ops = pctldev->desc->pctlops;

    if (!ops || !ops->get_groups_count || !ops->get_group_name) {
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 分配并初始化一个 pin controller 设备对象，但还不对外发布
 *
 * @details 先做参数与命名检查：描述符为空或没有名字一律返回 ERR_PTR 包装的
 *          -EINVAL。kzalloc 出 pinctrl_device_t，失败返回 -ENOMEM；填入 owner、
 *          desc、driver_data 与 device 指针，初始化引脚描述基数树、
 *          （按配置）分组基数树与功能基数树、gpio_ranges 与全局链表节点，
 *          并 mutex_init 每设备互斥锁。
 *          随后依次做能力校验：pinctrl_check_ops() 必查；desc 带 pmxops 时
 *          查 pinmux_check_ops()，带 confops 时查 pinconf_check_ops()。
 *          最后打 pr_debug 并调 pinctrl_register_pins() 把 desc 的全部引脚
 *          登记进基数树，失败时 dev_err 报错、用 pinctrl_free_pindescs()
 *          回收已登记的引脚。任一环节出错都汇到统一出口：销毁互斥锁、
 *          kfree 设备对象并返回 ERR_PTR 包装的错误码。
 *          pinctrl_register() 与 pinctrl_register_and_init() 共用本函数，
 *          后者正是为了让驱动先拿到 pctldev 再去解析设备树才引入的。
 *
 * @param[in] pctldesc     驱动提供的控制器描述符，本对象只保存其指针不拷贝
 * @param[in] dev          该 pin controller 对应的物理设备，用于日志与 devres
 * @param[in] driver_data  驱动私有数据，原样存入供 pinctrl_dev_get_drvdata() 取用
 *
 * @return 成功返回初始化好的 pinctrl_device_t；参数非法返回 ERR_PTR 包装的
 *         -EINVAL；内存不足返回 ERR_PTR 包装的 -ENOMEM；能力校验或引脚登记
 *         失败返回对应错误码
 *
 * @note 设备对象只保存 desc、dev 与 owner 三个指针，既不拷贝描述符也不为
 *       模块增加引用，驱动侧一旦在注册后释放这些对象就会留下悬空指针。
 *       属代码现状，本批仅登记不改。
 */
static pinctrl_device_t *pinctrl_init_controller(struct pinctrl_desc *pctldesc, struct device *dev, void *driver_data)
{
    pinctrl_device_t *pctldev;
    int               ret;

    if (!pctldesc) {
        return ERR_PTR(-EINVAL);
    }

    if (!pctldesc->name) {
        return ERR_PTR(-EINVAL);
    }

    pctldev = kzalloc(sizeof(*pctldev), GFP_KERNEL);

    if (!pctldev) {
        return ERR_PTR(-ENOMEM);
    }

    /* Initialize pin control device struct */
    pctldev->owner       = pctldesc->owner;
    pctldev->desc        = pctldesc;
    pctldev->driver_data = driver_data;
    INIT_RADIX_TREE(&pctldev->pin_desc_tree, GFP_KERNEL);
#ifdef CONFIG_GENERIC_PINCTRL_GROUPS
    INIT_RADIX_TREE(&pctldev->pin_group_tree, GFP_KERNEL);
#endif
#ifdef CONFIG_GENERIC_PINMUX_FUNCTIONS
    INIT_RADIX_TREE(&pctldev->pin_function_tree, GFP_KERNEL);
#endif
    INIT_LIST_HEAD(&pctldev->gpio_ranges);
    INIT_LIST_HEAD(&pctldev->node);
    pctldev->dev = dev;
    mutex_init(&pctldev->mutex);

    /* check core ops for sanity */
    ret = pinctrl_check_ops(pctldev);

    if (ret) {
        dev_err(dev, "pinctrl ops lacks necessary functions\n");
        goto out_err;
    }

    /* If we're implementing pinmuxing, check the ops for sanity */
    if (pctldesc->pmxops) {
        ret = pinmux_check_ops(pctldev);

        if (ret) {
            goto out_err;
        }
    }

    /* If we're implementing pinconfig, check the ops for sanity */
    if (pctldesc->confops) {
        ret = pinconf_check_ops(pctldev);

        if (ret) {
            goto out_err;
        }
    }

    /* Register all the pins */
    dev_dbg(dev, "try to register %d pins ...\n", pctldesc->npins);
    ret = pinctrl_register_pins(pctldev, pctldesc->pins, pctldesc->npins);

    if (ret) {
        dev_err(dev, "error during pin registration\n");
        pinctrl_free_pindescs(pctldev, pctldesc->pins, pctldesc->npins);
        goto out_err;
    }

    return pctldev;

out_err:
    mutex_destroy(&pctldev->mutex);
    kfree(pctldev);
    return ERR_PTR(ret);
}

/**
 * @brief 为控制器自身认领它的 hog 状态并立即生效 default
 *
 * @details 以 pctldev 自己作为设备调用 create_pinctrl(dev, pctldev)，
 *          只收它自己服务的映射条目。结果为 -ENODEV 时说明根本没有 hog，
 *          打 pr_debug 后按成功返回 0，句柄字段留着错误指针；
 *          其它错误指针则 dev_err 打印并把错误码返回。
 *          句柄有效时先 kref_get 额外加一次引用（这样普通消费者 put 完
 *          也不会把 hog 句柄拆掉），再查 default 状态：查到就用
 *          pinctrl_select_state() 立刻写到硬件，失败仅 dev_err 而不影响
 *          返回；查不到只打 pr_debug。最后再查一次 sleep 状态存起来备用，
 *          查不到同样只打调试信息，一律返回 0。
 *          由 pinctrl_enable() 在把设备发布到全局链表之前调用。
 *
 * @param[in] pctldev 要认领 hog 的 pin controller 设备，结果写回其句柄、
 *                    hog_default 与 hog_sleep 三个字段
 *
 * @return 无 hog 或认领成功返回 0；创建句柄失败返回其错误码
 */
static int pinctrl_claim_hogs(pinctrl_device_t *pctldev)
{
    pctldev->p = create_pinctrl(pctldev->dev, pctldev);

    if (PTR_ERR(pctldev->p) == -ENODEV) {
        dev_dbg(pctldev->dev, "no hogs found\n");

        return 0;
    }

    if (IS_ERR(pctldev->p)) {
        dev_err(pctldev->dev, "error claiming hogs: %li\n", PTR_ERR(pctldev->p));

        return PTR_ERR(pctldev->p);
    }

    kref_get(&pctldev->p->users);
    pctldev->hog_default = pinctrl_lookup_state(pctldev->p, PINCTRL_STATE_DEFAULT);

    if (IS_ERR(pctldev->hog_default)) {
        dev_dbg(pctldev->dev, "failed to lookup the default state\n");
    } else {
        if (pinctrl_select_state(pctldev->p, pctldev->hog_default)) {
            dev_err(pctldev->dev, "failed to select default state\n");
        }
    }

    pctldev->hog_sleep = pinctrl_lookup_state(pctldev->p, PINCTRL_STATE_SLEEP);

    if (IS_ERR(pctldev->hog_sleep)) {
        dev_dbg(pctldev->dev, "failed to lookup the sleep state\n");
    }

    return 0;
}

/**
 * @brief 发布一个已初始化好的 pin controller 设备
 *
 * @details 供分两步注册的驱动使用：pinctrl_register_and_init() 之后、
 *          驱动准备好回调与 GPIO 范围时调用本函数。先 pinctrl_claim_hogs()
 *          认领 hog 并应用 default 状态；失败时 dev_err 报错、销毁互斥锁并
 *          kfree 掉设备对象后返回错误码。成功则在 pinctrldev_list_mutex
 *          保护下把设备追加到全局 pinctrldev_list，解锁后建立该设备的
 *          debugfs 目录，返回 0。
 *          不加 pctldev->mutex，因为此刻设备尚未被他人可见。
 *
 * @param[in] pctldev 已由 pinctrl_init_controller() 初始化好的设备对象
 *
 * @return 发布成功返回 0；认领 hog 失败返回其错误码
 *
 * @note hog 认领失败时本函数直接把 pctldev 释放掉，而调用方手里仍握着
 *       这个指针，只能靠错误码判断它已失效。属代码现状，本批仅登记不改。
 */
int pinctrl_enable(pinctrl_device_t *pctldev)
{
    int error;

    error = pinctrl_claim_hogs(pctldev);

    if (error) {
        dev_err(pctldev->dev, "could not claim hogs: %i\n", error);
        mutex_destroy(&pctldev->mutex);
        kfree(pctldev);

        return error;
    }

    mutex_lock(&pinctrldev_list_mutex);
    list_add_tail(&pctldev->node, &pinctrldev_list);
    mutex_unlock(&pinctrldev_list_mutex);

    pinctrl_init_device_debugfs(pctldev);

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_enable);

/**
 * @brief 一步完成 pin controller 的初始化与发布
 *
 * @details 先 pinctrl_init_controller() 建对象、校验回调、登记引脚，
 *          失败时把错误指针原样返回；成功再 pinctrl_enable() 认领 hog 并
 *          挂上全局链表，其错误码以 ERR_PTR 形式返回。
 *          已知问题：设备树解析等驱动回调是在驱动还没拿到 pctldev 句柄的
 *          时候被调用的，驱动只能靠 dev 指针反查自己；需要规避该时序的驱动
 *          应改用 pinctrl_register_and_init() 加 pinctrl_enable() 的两步式接口。
 *
 * @param[in] pctldesc    驱动提供的控制器描述符
 * @param[in] dev         该 pin controller 对应的物理设备
 * @param[in] driver_data 驱动私有数据
 *
 * @return 成功返回注册好的 pinctrl_device_t；失败返回 ERR_PTR 包装的
 *         -EINVAL、-ENOMEM 或注册、启用过程中的错误码
 */
pinctrl_device_t *pinctrl_register(struct pinctrl_desc *pctldesc, struct device *dev, void *driver_data)
{
    pinctrl_device_t *pctldev;
    int               error;

    pctldev = pinctrl_init_controller(pctldesc, dev, driver_data);

    if (IS_ERR(pctldev)) {
        return pctldev;
    }

    error = pinctrl_enable(pctldev);

    if (error) {
        return ERR_PTR(error);
    }

    return pctldev;
}

EXPORT_SYMBOL_GPL(pinctrl_register);

/**
 * @brief 只初始化并发布句柄，把启用留给驱动
 *
 * @details 调 pinctrl_init_controller() 完成对象分配、回调校验与引脚登记，
 *          失败时返回其错误码（错误指针里取出的整数值），此时出参不被写入；
 *          成功后立刻把设备指针输出给驱动，使驱动在后续解析设备树、
 *          登记 GPIO 范围时就能拿到 pctldev，避免 pinctrl_register() 的
 *          句柄时序问题。
 *          本函数不做 hog 认领也不把设备挂上全局链表，驱动准备好之后必须
 *          自行调用 pinctrl_enable()。
 *
 * @param[in]  pctldesc    驱动提供的控制器描述符
 * @param[in]  dev         该 pin controller 对应的物理设备
 * @param[in]  driver_data 驱动私有数据
 * @param[out] pctldev     成功时写入新建的 pin controller 设备指针
 *
 * @return 成功返回 0；初始化失败返回其错误码（-EINVAL、-ENOMEM 等）
 */
int pinctrl_register_and_init(struct pinctrl_desc *pctldesc, struct device *dev, void *driver_data, pinctrl_device_t **pctldev)
{
    pinctrl_device_t *p;

    p = pinctrl_init_controller(pctldesc, dev, driver_data);

    if (IS_ERR(p)) {
        return PTR_ERR(p);
    }

    /*
     * We have pinctrl_start() call functions in the pin controller
     * driver with create_pinctrl() for at least dt_node_to_map(). So
     * let's make sure pctldev is properly initialized for the
     * pin controller driver before we do anything.
     */
    *pctldev = p;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_register_and_init);

/**
 * @brief 注销一个 pin controller，逆序拆掉它的全部登记内容
 *
 * @details 入参为空直接返回。先持 pctldev->mutex 删掉它的 debugfs 目录再解锁；
 *          随后若 hog 句柄存在且不是错误指针就 pinctrl_put() 归还 claim 时
 *          多握的那次引用（计数归零会顺带把状态、设置项拆掉）。
 *          接着按 pinctrldev_list_mutex 外层、pctldev->mutex 内层的顺序取两把锁，
 *          把设备从全局 pinctrldev_list 摘掉，令后续查表不再命中；
 *          然后依次 pinmux_generic_free_functions() 释放功能表、
 *          pinctrl_generic_free_groups() 释放分组表、
 *          pinctrl_free_pindescs() 按 desc 的引脚数组销毁引脚描述符树，
 *          最后用 safe 遍历把 gpio_ranges 上每段只做 list_del 摘链（结构体
 *          归调用方释放）。全部完成后解锁、销毁互斥锁并 kfree 设备对象。
 *
 * @param[in] pctldev 要注销的 pin controller 设备
 *
 * @note 不检查是否仍有 mux 处于活跃状态（代码里也留着这条 TODO），也不检查
 *       其它设备是否还握着指向本 pctldev 的设置项；kfree 之后这些引用即悬空。
 *       属代码现状，本批仅登记不改。
 */
void pinctrl_unregister(pinctrl_device_t *pctldev)
{
    struct pinctrl_gpio_range *range, *n;

    if (!pctldev) {
        return;
    }

    mutex_lock(&pctldev->mutex);
    pinctrl_remove_device_debugfs(pctldev);
    mutex_unlock(&pctldev->mutex);

    if (!IS_ERR_OR_NULL(pctldev->p)) {
        pinctrl_put(pctldev->p);
    }

    mutex_lock(&pinctrldev_list_mutex);
    mutex_lock(&pctldev->mutex);
    /* TODO: check that no pinmuxes are still active? */
    list_del(&pctldev->node);
    pinmux_generic_free_functions(pctldev);
    pinctrl_generic_free_groups(pctldev);
    /* Destroy descriptor tree */
    pinctrl_free_pindescs(pctldev, pctldev->desc->pins, pctldev->desc->npins);
    /* remove gpio ranges map */
    list_for_each_entry_safe(range, n, &pctldev->gpio_ranges, node) list_del(&range->node);

    mutex_unlock(&pctldev->mutex);
    mutex_destroy(&pctldev->mutex);
    kfree(pctldev);
    mutex_unlock(&pinctrldev_list_mutex);
}

EXPORT_SYMBOL_GPL(pinctrl_unregister);

/**
 * @brief 设备资源管理框架回调：注销托管的 pin controller 设备
 *
 * @details 把 res 当作存放设备指针的槽，解引用取出 pctldev 后调
 *          pinctrl_unregister() 做完整拆除。设备解绑时自动触发，
 *          也可由 devm_pinctrl_unregister() 提前触发。
 *
 * @param[in] dev 持有该资源的设备，本实现不使用
 * @param[in] res 资源记录，实际内容是 pinctrl_device_t 指针所占的槽
 */
static void devm_pinctrl_dev_release(struct device *dev, void *res)
{
    pinctrl_device_t *pctldev = *(pinctrl_device_t **)res;

    pinctrl_unregister(pctldev);
}

/**
 * @brief 资源管理框架的匹配回调：判断某条记录是否握着给定控制器
 *
 * @details 把 res 解释成设备指针的槽，槽或槽内指针为空时 WARN 并判为不匹配
 *          （返回 0）；否则比较槽内指针与 data 是否相同。
 *
 * @param[in] dev  设备，本实现不使用
 * @param[in] res  待匹配的资源记录
 * @param[in] data 调用方要找的 pin controller 设备指针
 *
 * @return 记录中的设备等于 data 返回真，否则返回假
 *
 * @note 局部变量用了一个从未定义的结构体标签 pctldev 作为指针类型，
 *       与被匹配对象的真实类型 pinctrl_device_t 并无关联，只是指针比较
 *       恰好成立。属代码现状，本批仅登记不改。
 */
static int devm_pinctrl_dev_match(struct device *dev, void *res, void *data)
{
    struct pctldev **r = res;

    if (WARN_ON(!r || !*r)) {
        return 0;
    }

    return *r == data;
}

/**
 * @brief 资源托管版的 pinctrl_register()
 *
 * @details 先为“存放设备指针的槽”分配一条设备资源记录，分配不到返回
 *          ERR_PTR 包装的 -ENOMEM；然后正常调 pinctrl_register()，
 *          失败就回收那条槽并把错误指针原样返回；成功则把设备写进槽、
 *          登记到 dev 上，之后设备解绑时自动走 pinctrl_unregister()。
 *
 * @param[in] dev         该 pin controller 对应的物理设备，也是资源的宿主
 * @param[in] pctldesc    驱动提供的控制器描述符
 * @param[in] driver_data 驱动私有数据
 *
 * @return 注册成功返回 pinctrl_device_t 句柄；否则返回 ERR_PTR 包装的
 *         -ENOMEM 或 pinctrl_register() 的错误码
 */
pinctrl_device_t *devm_pinctrl_register(struct device *dev, struct pinctrl_desc *pctldesc, void *driver_data)
{
    pinctrl_device_t **ptr, *pctldev;

    ptr = device_resource_alloc(devm_pinctrl_dev_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    pctldev = pinctrl_register(pctldesc, dev, driver_data);

    if (IS_ERR(pctldev)) {
        device_resource_free(ptr);
        return pctldev;
    }

    *ptr = pctldev;
    device_resource_add(dev, ptr);

    return pctldev;
}

EXPORT_SYMBOL_GPL(devm_pinctrl_register);

/**
 * @brief 资源托管版的 pinctrl_register_and_init()
 *
 * @details 先分配存放设备指针的槽，失败返回 -ENOMEM；成功则转调
 *          pinctrl_register_and_init()，由其把新建的控制器写进出参 pctldev，
 *          出错时回收槽并透传错误码。一切正常时把出参里的设备指针复制进
 *          槽并登记到 dev 上，设备解绑时自动 pinctrl_unregister()。
 *          仍然需要驱动之后自行调用 pinctrl_enable()。
 *
 * @param[in]  dev         该 pin controller 对应的物理设备，也是资源的宿主
 * @param[in]  pctldesc    驱动提供的控制器描述符
 * @param[in]  driver_data 驱动私有数据
 * @param[out] pctldev     成功时由下层写入新建的 pin controller 设备指针
 *
 * @return 成功返回 0；槽分配失败返回 -ENOMEM；否则透传
 *         pinctrl_register_and_init() 的错误码
 */
int devm_pinctrl_register_and_init(struct device *dev, struct pinctrl_desc *pctldesc, void *driver_data, pinctrl_device_t **pctldev)
{
    pinctrl_device_t **ptr;
    int                error;

    ptr = device_resource_alloc(devm_pinctrl_dev_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return -ENOMEM;
    }

    error = pinctrl_register_and_init(pctldesc, dev, driver_data, pctldev);

    if (error) {
        device_resource_free(ptr);
        return error;
    }

    *ptr = *pctldev;
    device_resource_add(dev, ptr);

    return 0;
}

EXPORT_SYMBOL_GPL(devm_pinctrl_register_and_init);

/**
 * @brief 资源托管版的 pinctrl_unregister()
 *
 * @details 不直接调 pinctrl_unregister()，而是用 devm_pinctrl_dev_match 在
 *          dev 的资源表里找到握着这个 pctldev 的记录并释放之，释放动作
 *          即 devm_pinctrl_dev_release，效果等同注销。找不到记录时
 *          由 WARN_ON 打印，函数本身无返回值。
 *
 * @param[in] dev     当初分配该资源时使用的设备
 * @param[in] pctldev 要注销的 pin controller 设备
 */
void devm_pinctrl_unregister(struct device *dev, pinctrl_device_t *pctldev)
{
    WARN_ON(device_resource_release(dev, devm_pinctrl_dev_release, devm_pinctrl_dev_match, pctldev));
}

EXPORT_SYMBOL_GPL(devm_pinctrl_unregister);

/**
 * @brief pinctrl 子系统的模块初始化入口
 *
 * @details 打一条 pr_info 表明核心已就绪，随后调 pinctrl_init_debugfs()
 *          建立 debugfs 根目录与三个全局节点，恒返回 0，初始化失败不会阻断
 *          模块加载。本文件末尾用模块声明宏把它登记为模块 init，退出函数
 *          为空；上游原本想以更早的核心级 initcall 抢在依赖引脚的驱动之前
 *          初始化，该写法留在恒假预处理分支里不参编。
 *
 * @return 恒为 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init pinctrl_init(void)
{
    pr_info("initialized pinctrl subsystem\n");
    pinctrl_init_debugfs();
    return 0;
}

#if 0
/* init early since many drivers really need to initialized pinmux early */
core_initcall(pinctrl_init);
#else

#define MODULE_DESC      "Pinctrl Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (0)
#define MODULE_INIT      pinctrl_init
#define MODULE_EXIT      NULL

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
