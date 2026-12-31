/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * Generic pwmlib implementation
 *
 * Copyright (C) 2011 Sascha Hauer <s.hauer@pengutronix.de>
 * Copyright (C) 2011-2012 Avionic Design GmbH
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2, or (at your option)
 *  any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; see the file COPYING.  If not, write to
 *  the Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file core.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief 通用 PWM 设备框架：芯片注册、设备申请/配置/使能与设备树解析
 */

/* This header needs to be here, since drv/pwm.h uses 'struct device *' */
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pwm.h>
#include <linux/radix-tree.h>
#include <linux/seq_file.h>
#include <linux/slab.h>

#define MAX_PWMS 1024

static DEFINE_MUTEX(pwm_lookup_lock);
static LIST_HEAD(pwm_lookup_list);
static DEFINE_MUTEX(pwm_lock);
static LIST_HEAD(pwm_chips);
static DECLARE_BITMAP(allocated_pwms, MAX_PWMS);
static RADIX_TREE(pwm_tree, GFP_KERNEL);

/**
 * @brief 按全局编号查找 PWM 设备
 *
 * @details 在全局基数树中以编号为键查找已注册的 PWM 设备节点。
 *
 * @param[in] pwm 全局 PWM 编号
 *
 * @return 找到返回设备指针，否则返回 NULL
 */

static struct pwm_device *pwm_to_device(uint32_t pwm)
{
    return radix_tree_lookup(&pwm_tree, pwm);
}

/**
 * @brief 为 PWM 芯片分配编号区间
 *
 * @details 从全局位图中查找一段空闲编号；pwm 为非负时要求起始编号恰好
 *          等于该值，否则返回冲突错误。
 *
 * @param[in] pwm 期望的起始编号，负数表示由框架动态选择
 * @param[in] count 需要分配的 PWM 数量
 *
 * @return 成功返回起始编号；越界返回 @c -EINVAL，指定编号被占用返回
 *         @c -EEXIST，数量超出上限返回 @c -ENOSPC
 *
 * @note 空闲区查找范围写死为 BITS_PER_LONG 位，与 MAX_PWMS（1024）不一致，
 *       实际最多只能分配 64 个编号；且在返回 @c -EEXIST 或 @c -ENOSPC 前
 *       未释放已标记的位图区间。属代码现状，本批仅登记不改。
 */

static int alloc_pwms(int pwm, uint32_t count)
{
    uint32_t start;

    if (pwm >= MAX_PWMS) {
        return -EINVAL;
    }

    /*
     * FIXME: Check bitmap API to ensure usage of
     * 'bitmap_find_free_region'
     */
    start = bitmap_find_free_region(allocated_pwms, BITS_PER_LONG, 0);

    if (pwm >= 0 && start != pwm) {
        return -EEXIST;
    }

    if (start + count > MAX_PWMS) {
        return -ENOSPC;
    }

    return start;
}

/**
 * @brief 释放 PWM 芯片占用的编号与设备数组
 *
 * @details 逐个把芯片内的 PWM 设备从全局基数树删除，清除位图中的编号
 *          区间，最后释放设备数组。
 *
 * @param[in] chip 待释放的 PWM 芯片
 */

static void free_pwms(struct pwm_chip *chip)
{
    uint32_t i;

    for (i = 0; i < chip->npwm; i++) {
        struct pwm_device *pwm = &chip->pwms[i];
        radix_tree_delete(&pwm_tree, pwm->pwm);
    }

    bitmap_clear(allocated_pwms, chip->base, chip->npwm);

    kfree(chip->pwms);
    chip->pwms = NULL;
}

/**
 * @brief 按设备名查找 PWM 芯片
 *
 * @details 遍历全局芯片链表，比较 @c chip->dev->name 与给定名称；函数
 *          返回前已释放 pwm_lock。
 *
 * @param[in] name 芯片设备名，NULL 时直接返回 NULL
 *
 * @return 找到返回芯片指针，否则返回 NULL
 *
 * @note 返回的是未加引用的裸指针，调用者使用期间芯片可能被并发注销。
 *       属代码现状，本批仅登记不改。
 */

static struct pwm_chip *pwmchip_find_by_name(const char *name)
{
    struct pwm_chip *chip;

    if (!name) {
        return NULL;
    }

    mutex_lock(&pwm_lock);

    list_for_each_entry(chip, &pwm_chips, list)
    {
        const char *chip_name = chip->dev->name;

        if (chip_name && strcmp(chip_name, name) == 0) {
            mutex_unlock(&pwm_lock);
            return chip;
        }
    }

    mutex_unlock(&pwm_lock);

    return NULL;
}

/**
 * @brief 标记 PWM 设备已被申请
 *
 * @details 先检查 PWMF_REQUESTED 位避免重复申请；持有芯片模块引用后
 *          调用芯片可选的 request 回调，成功后置位并记录标签。
 *
 * @param[in] pwm 待申请的 PWM 设备
 * @param[in] label 申请者标签
 *
 * @return 成功返回 0；已被申请返回 @c -EBUSY；模块引用失败返回
 *         @c -ENODEV；芯片回调失败时透传其错误码
 */

static int pwm_device_request(struct pwm_device *pwm, const char *label)
{
    int err;

    if (test_bit(PWMF_REQUESTED, &pwm->flags)) {
        return -EBUSY;
    }

    if (!try_module_get(pwm->chip->ops->owner)) {
        return -ENODEV;
    }

    if (pwm->chip->ops->request) {
        err = pwm->chip->ops->request(pwm->chip, pwm);

        if (err) {
            module_put(pwm->chip->ops->owner);
            return err;
        }
    }

    set_bit(PWMF_REQUESTED, &pwm->flags);
    pwm->label = label;

    return 0;
}

/**
 * @brief 解析带极性标志的设备树 PWM 描述符
 *
 * @details 描述符包含 PWM 索引、周期和标志三个 cell。周期写入设备，
 *          标志中的 @c PWM_POLARITY_INVERTED 决定采用反相还是正常极性。
 *
 * @param[in] pc 提供该 PWM 的芯片
 * @param[in] args 设备树解析出的参数
 *
 * @return 成功返回已申请的 PWM 设备；cell 数量不足或索引越界时返回
 *         @c ERR_PTR(-EINVAL)
 */

struct pwm_device *of_pwm_xlate_with_flags(struct pwm_chip *pc, const struct of_phandle_args *args)
{
    struct pwm_device *pwm;

    if (pc->of_pwm_n_cells < 3) {
        return ERR_PTR(-EINVAL);
    }

    if (args->args[0] >= pc->npwm) {
        return ERR_PTR(-EINVAL);
    }

    pwm = pwm_request_from_chip(pc, args->args[0], NULL);

    if (IS_ERR(pwm)) {
        return pwm;
    }

    pwm_set_period(pwm, args->args[1]);

    if (args->args[2] & PWM_POLARITY_INVERTED) {
        pwm_set_polarity(pwm, PWM_POLARITY_INVERSED);
    } else {
        pwm_set_polarity(pwm, PWM_POLARITY_NORMAL);
    }

    return pwm;
}

EXPORT_SYMBOL_GPL(of_pwm_xlate_with_flags);

/**
 * @brief 解析简单两 cell 设备树 PWM 描述符
 *
 * @details 描述符仅含 PWM 索引和周期，极性保持芯片默认值。
 *
 * @param[in] pc 提供该 PWM 的芯片
 * @param[in] args 设备树解析出的参数
 *
 * @return 成功返回已申请的 PWM 设备；cell 数量不足或索引越界时返回
 *         @c ERR_PTR(-EINVAL)
 */

static struct pwm_device *of_pwm_simple_xlate(struct pwm_chip *pc, const struct of_phandle_args *args)
{
    struct pwm_device *pwm;

    if (pc->of_pwm_n_cells < 2) {
        return ERR_PTR(-EINVAL);
    }

    if (args->args[0] >= pc->npwm) {
        return ERR_PTR(-EINVAL);
    }

    pwm = pwm_request_from_chip(pc, args->args[0], NULL);

    if (IS_ERR(pwm)) {
        return pwm;
    }

    pwm_set_period(pwm, args->args[1]);

    return pwm;
}

/**
 * @brief 为 PWM 芯片补齐设备树翻译函数
 *
 * @details 仅当芯片绑定到设备树节点时生效：未指定 of_xlate 时安装简单
 *          两 cell 版本，并持有设备树节点引用。
 *
 * @param[in] chip PWM 芯片
 */

static void of_pwmchip_add(struct pwm_chip *chip)
{
    if (!chip->dev || !chip->dev->of_node) {
        return;
    }

    if (!chip->of_xlate) {
        chip->of_xlate       = of_pwm_simple_xlate;
        chip->of_pwm_n_cells = 2;
    }

    of_node_get(chip->dev->of_node);
}

/**
 * @brief 释放 PWM 芯片持有的设备树节点引用
 *
 * @param[in] chip PWM 芯片
 */

static void of_pwmchip_remove(struct pwm_chip *chip)
{
    if (chip->dev && chip->dev->of_node) {
        of_node_put(chip->dev->of_node);
    }
}

/**
 * @brief 设置 PWM 设备的芯片私有数据
 *
 * @param[in] pwm PWM 设备
 * @param[in] data 芯片私有数据指针
 *
 * @return 成功返回 0，pwm 为 NULL 返回 @c -EINVAL
 */
int pwm_set_chip_data(struct pwm_device *pwm, void *data)
{
    if (!pwm) {
        return -EINVAL;
    }

    pwm->chip_data = data;

    return 0;
}

EXPORT_SYMBOL_GPL(pwm_set_chip_data);

/**
 * @brief 获取 PWM 设备的芯片私有数据
 *
 * @param[in] pwm PWM 设备
 *
 * @return 私有数据指针；pwm 为 NULL 时返回 NULL
 */
void *pwm_get_chip_data(struct pwm_device *pwm)
{
    return pwm ? pwm->chip_data : NULL;
}

EXPORT_SYMBOL_GPL(pwm_get_chip_data);

/**
 * @brief 注册一个新的 PWM 芯片
 *
 * @details 校验芯片操作集（config/enable/disable 必需），在 pwm_lock
 *          保护下分配编号区间、创建 PWM 设备数组并填入全局基数树与
 *          位图，再把芯片加入全局链表并完成设备树相关初始化。
 *
 * @param[in] chip 待注册的 PWM 芯片，base 为负数表示动态分配编号
 *
 * @return 成功返回 0；参数非法返回 @c -EINVAL；编号分配失败返回对应
 *         错误码（@c -EEXIST 或 @c -ENOSPC）；内存不足返回 @c -ENOMEM
 *
 * @note kzalloc 失败时未归还 alloc_pwms() 已占用的位图区间，
 *       radix_tree_insert() 的返回值也未检查；sysfs 导出代码被
 *       @c \#if 0 关闭。属代码现状，本批仅登记不改。
 */
int pwmchip_add(struct pwm_chip *chip)
{
    struct pwm_device *pwm;
    uint32_t           i;
    int                ret;

    if (!chip || !chip->dev || !chip->ops || !chip->ops->config || !chip->ops->enable || !chip->ops->disable) {
        return -EINVAL;
    }

    mutex_lock(&pwm_lock);

    ret = alloc_pwms(chip->base, chip->npwm);

    if (ret < 0) {
        goto out;
    }

    chip->pwms = kzalloc(chip->npwm * sizeof(*pwm), GFP_KERNEL);

    if (!chip->pwms) {
        ret = -ENOMEM;
        goto out;
    }

    chip->base = ret;

    for (i = 0; i < chip->npwm; i++) {
        pwm        = &chip->pwms[i];

        pwm->chip  = chip;
        pwm->pwm   = chip->base + i;
        pwm->hwpwm = i;

        radix_tree_insert(&pwm_tree, pwm->pwm, pwm);
    }

    bitmap_set(allocated_pwms, chip->base, chip->npwm);

    INIT_LIST_HEAD(&chip->list);
    list_add(&chip->list, &pwm_chips);

    ret = 0;

    if (IS_ENABLED(CONFIG_OF)) {
        of_pwmchip_add(chip);
    }

#if 0
    pwmchip_sysfs_export(chip);
#endif /* 0 */

out:
    mutex_unlock(&pwm_lock);
    return ret;
}

EXPORT_SYMBOL_GPL(pwmchip_add);

/**
 * @brief 注销 PWM 芯片
 *
 * @details 只要芯片内还有被申请的 PWM 就返回忙；否则从全局链表摘除、
 *          释放设备树引用并回收编号与设备数组。
 *
 * @param[in] chip 待注销的 PWM 芯片
 *
 * @return 成功返回 0；仍有 PWM 被申请返回 @c -EBUSY
 */
int pwmchip_remove(struct pwm_chip *chip)
{
    uint32_t i;
    int      ret = 0;

    mutex_lock(&pwm_lock);

    for (i = 0; i < chip->npwm; i++) {
        struct pwm_device *pwm = &chip->pwms[i];

        if (test_bit(PWMF_REQUESTED, &pwm->flags)) {
            ret = -EBUSY;
            goto out;
        }
    }

    list_del_init(&chip->list);

    if (IS_ENABLED(CONFIG_OF)) {
        of_pwmchip_remove(chip);
    }

    free_pwms(chip);

#if 0
    pwmchip_sysfs_unexport(chip);
#endif /* 0 */

out:
    mutex_unlock(&pwm_lock);
    return ret;
}

EXPORT_SYMBOL_GPL(pwmchip_remove);

/**
 * @brief 按全局编号申请 PWM 设备（已废弃）
 *
 * @details 兼容旧接口，新代码应改用 pwm_get()。申请过程在 pwm_lock
 *          保护下完成。
 *
 * @param[in] pwm 全局 PWM 编号
 * @param[in] label 申请者标签
 *
 * @return 成功返回 PWM 设备；编号越界返回 @c ERR_PTR(-EINVAL)；设备尚未
 *         注册返回 @c ERR_PTR(-EPROBE_DEFER)；申请失败时返回对应错误指针
 */
struct pwm_device *pwm_request(int pwm, const char *label)
{
    struct pwm_device *dev;
    int                err;

    if (pwm < 0 || pwm >= MAX_PWMS) {
        return ERR_PTR(-EINVAL);
    }

    mutex_lock(&pwm_lock);

    dev = pwm_to_device(pwm);

    if (!dev) {
        dev = ERR_PTR(-EPROBE_DEFER);
        goto out;
    }

    err = pwm_device_request(dev, label);

    if (err < 0) {
        dev = ERR_PTR(err);
    }

out:
    mutex_unlock(&pwm_lock);

    return dev;
}

EXPORT_SYMBOL_GPL(pwm_request);

/**
 * @brief 相对 PWM 芯片申请设备
 *
 * @param[in] chip PWM 芯片
 * @param[in] index 芯片内索引
 * @param[in] label 申请者标签
 *
 * @return 成功返回 PWM 设备；chip 为空或索引越界返回 @c ERR_PTR(-EINVAL)；
 *         申请失败时返回对应错误指针
 */
struct pwm_device *pwm_request_from_chip(struct pwm_chip *chip, uint32_t index, const char *label)
{
    struct pwm_device *pwm;
    int                err;

    if (!chip || index >= chip->npwm) {
        return ERR_PTR(-EINVAL);
    }

    mutex_lock(&pwm_lock);
    pwm = &chip->pwms[index];

    err = pwm_device_request(pwm, label);

    if (err < 0) {
        pwm = ERR_PTR(err);
    }

    mutex_unlock(&pwm_lock);
    return pwm;
}

EXPORT_SYMBOL_GPL(pwm_request_from_chip);

/**
 * @brief 释放 PWM 设备（已废弃）
 *
 * @details 直接转发到 pwm_put()。
 *
 * @param[in] pwm PWM 设备
 */
void pwm_free(struct pwm_device *pwm)
{
    pwm_put(pwm);
}

EXPORT_SYMBOL_GPL(pwm_free);

/**
 * @brief 配置 PWM 的占空比与周期
 *
 * @details 校验占空比非负、周期为正且占空比不超过周期后调用芯片回调，
 *          成功时在设备上记录新的 duty_cycle 与 period。
 *
 * @param[in] pwm PWM 设备
 * @param[in] duty_ns 高电平时间（纳秒）
 * @param[in] period_ns 周期（纳秒）
 *
 * @return 成功返回 0；参数非法返回 @c -EINVAL；芯片回调失败时透传其错误码
 */
int pwm_config(struct pwm_device *pwm, int duty_ns, int period_ns)
{
    int err;

    if (!pwm || duty_ns < 0 || period_ns <= 0 || duty_ns > period_ns) {
        return -EINVAL;
    }

    err = pwm->chip->ops->config(pwm->chip, pwm, duty_ns, period_ns);

    if (err) {
        return err;
    }

    pwm->duty_cycle = duty_ns;
    pwm->period     = period_ns;

    return 0;
}

EXPORT_SYMBOL_GPL(pwm_config);

/**
 * @brief 设置 PWM 输出极性
 *
 * @details 极性只能在设备未使能时修改；芯片未实现极性回调时直接返回
 *          不支持。
 *
 * @param[in] pwm PWM 设备
 * @param[in] polarity 新极性
 *
 * @return 成功返回 0；参数非法返回 @c -EINVAL；芯片不支持返回
 *         @c -ENOSYS；设备已使能返回 @c -EBUSY；芯片回调失败时透传其
 *         错误码
 */
int pwm_set_polarity(struct pwm_device *pwm, enum pwm_polarity polarity)
{
    int err;

    if (!pwm || !pwm->chip->ops) {
        return -EINVAL;
    }

    if (!pwm->chip->ops->set_polarity) {
        return -ENOSYS;
    }

    if (test_bit(PWMF_ENABLED, &pwm->flags)) {
        return -EBUSY;
    }

    err = pwm->chip->ops->set_polarity(pwm->chip, pwm, polarity);

    if (err) {
        return err;
    }

    pwm->polarity = polarity;

    return 0;
}

EXPORT_SYMBOL_GPL(pwm_set_polarity);

/**
 * @brief 启动 PWM 输出
 *
 * @details 以 PWMF_ENABLED 位做幂等：仅首次调用时下发芯片 enable 回调，
 *          重复调用直接返回 0。
 *
 * @param[in] pwm PWM 设备
 *
 * @return 成功或已使能返回 0；pwm 为 NULL 返回 @c -EINVAL；芯片回调
 *         失败时透传其错误码
 *
 * @note 芯片 enable 失败时 PWMF_ENABLED 位不会回滚，设备会被误标为使能。
 *       属代码现状，本批仅登记不改。
 */
int pwm_enable(struct pwm_device *pwm)
{
    if (pwm && !test_and_set_bit(PWMF_ENABLED, &pwm->flags)) {
        return pwm->chip->ops->enable(pwm->chip, pwm);
    }

    return pwm ? 0 : -EINVAL;
}

EXPORT_SYMBOL_GPL(pwm_enable);

/**
 * @brief 停止 PWM 输出
 *
 * @details 仅当 PWMF_ENABLED 位原为 1 时清除该位并下发芯片 disable 回调，
 *          因此重复调用是安全的。
 *
 * @param[in] pwm PWM 设备，NULL 时直接返回
 */
void pwm_disable(struct pwm_device *pwm)
{
    if (pwm && test_and_clear_bit(PWMF_ENABLED, &pwm->flags)) {
        pwm->chip->ops->disable(pwm->chip, pwm);
    }
}

EXPORT_SYMBOL_GPL(pwm_disable);

/**
 * @brief 由设备树节点查找对应 PWM 芯片
 *
 * @param[in] np 设备树节点
 *
 * @return 找到返回芯片指针，否则返回 @c ERR_PTR(-EPROBE_DEFER)
 *
 * @note 返回时 pwm_lock 已释放，芯片生命周期不受保护。属代码现状，
 *       本批仅登记不改。
 */

static struct pwm_chip *of_node_to_pwmchip(struct device_node *np)
{
    struct pwm_chip *chip;

    mutex_lock(&pwm_lock);

    list_for_each_entry(chip, &pwm_chips, list) if (chip->dev && chip->dev->of_node == np)
    {
        mutex_unlock(&pwm_lock);
        return chip;
    }

    mutex_unlock(&pwm_lock);

    return ERR_PTR(-EPROBE_DEFER);
}

/**
 * @brief 按设备树描述获取 PWM 设备
 *
 * @details 可选地先用 "pwm-names" 把消费者名反查成索引，再解析 "pwms"
 *          属性得到提供者节点与参数，经芯片的 of_xlate 申请设备；未显式
 *          给出 con_id 时回退到 "pwm-names" 或节点名作为标签。
 *
 * @param[in] np 消费者设备树节点
 * @param[in] con_id 消费者连接名，可为 NULL
 *
 * @return 成功返回已申请的 PWM 设备；解析、查找或申请失败时返回对应
 *         错误指针
 *
 * @note 函数未检查 np 是否为 NULL，标签还可能直接指向设备树节点的
 *       name 字段。属代码现状，本批仅登记不改。
 */
struct pwm_device *of_pwm_get(struct device_node *np, const char *con_id)
{
    struct pwm_device     *pwm = NULL;
    struct of_phandle_args args;
    struct pwm_chip       *pc;
    int                    index = 0;
    int                    err;

    if (con_id) {
        index = of_property_match_string(np, "pwm-names", con_id);

        if (index < 0) {
            return ERR_PTR(index);
        }
    }

    err = of_parse_phandle_with_args(np, "pwms", "#pwm-cells", index, &args);

    if (err) {
        pr_debug("%s(): can't parse \"pwms\" property\n", __func__);
        return ERR_PTR(err);
    }

    pc = of_node_to_pwmchip(args.np);

    if (IS_ERR(pc)) {
        pr_debug("%s(): PWM chip not found\n", __func__);
        pwm = ERR_CAST(pc);
        goto put;
    }

    if (args.args_count != pc->of_pwm_n_cells) {
        pr_debug("%s: wrong #pwm-cells for %s\n", np->full_name, args.np->full_name);
        pwm = ERR_PTR(-EINVAL);
        goto put;
    }

    pwm = pc->of_xlate(pc, &args);

    if (IS_ERR(pwm)) {
        goto put;
    }

    /*
     * If a consumer name was not given, try to look it up from the
     * "pwm-names" property if it exists. Otherwise use the name of
     * the user device node.
     */
    if (!con_id) {
        err = of_property_read_string_index(np, "pwm-names", index, &con_id);

        if (err < 0) {
            con_id = np->name;
        }
    }

    pwm->label = con_id;

put:
    of_node_put(args.np);

    return pwm;
}

EXPORT_SYMBOL_GPL(of_pwm_get);

/**
 * @brief 注册 PWM 消费者查找表
 *
 * @details 把调用者提供的表项逐个追加到全局查找链表，板级代码应在
 *          pwm_get() 之前调用；函数返回后表项内存仍被框架引用。
 *
 * @param[in] table 消费者表项数组
 * @param[in] num 表项数量
 */
void __init pwm_add_table(struct pwm_lookup *table, size_t num)
{
    mutex_lock(&pwm_lookup_lock);

    while (num--) {
        list_add_tail(&table->list, &pwm_lookup_list);
        table++;
    }

    mutex_unlock(&pwm_lookup_lock);
}

/**
 * @brief 查找并申请 PWM 设备
 *
 * @details 消费者绑定设备树时优先走 of_pwm_get()；否则在静态查找表中做
 *          模糊匹配，权重为设备名+连接名（3）> 仅设备名（2）> 仅连接名
 *          （1），选中后按提供者名找到芯片并申请对应索引，最后写入表中
 *          记录的周期与极性。
 *
 * @param[in] dev 消费者设备，可为 NULL
 * @param[in] con_id 消费者连接名，可为 NULL
 *
 * @return 成功返回 PWM 设备；未匹配到表项或提供者芯片尚未注册时返回
 *         @c ERR_PTR(-EPROBE_DEFER)；申请失败时返回对应错误指针
 */
struct pwm_device *pwm_get(struct device *dev, const char *con_id)
{
    struct pwm_device *pwm    = ERR_PTR(-EPROBE_DEFER);
    const char        *dev_id = dev ? dev_name(dev) : NULL;
    struct pwm_chip   *chip   = NULL;
    uint32_t           best   = 0;
    struct pwm_lookup *p, *chosen = NULL;
    uint32_t           match;

    /* look up via DT first */
    if (IS_ENABLED(CONFIG_OF) && dev && dev->of_node) {
        return of_pwm_get(dev->of_node, con_id);
    }

    /*
     * We look up the provider in the static table typically provided by
     * board setup code. We first try to lookup the consumer device by
     * name. If the consumer device was passed in as NULL or if no match
     * was found, we try to find the consumer by directly looking it up
     * by name.
     *
     * If a match is found, the provider PWM chip is looked up by name
     * and a PWM device is requested using the PWM device per-chip index.
     *
     * The lookup algorithm was shamelessly taken from the clock
     * framework:
     *
     * We do slightly fuzzy matching here:
     *  An entry with a NULL ID is assumed to be a wildcard.
     *  If an entry has a device ID, it must match
     *  If an entry has a connection ID, it must match
     * Then we take the most specific entry - with the following order
     * of precedence: dev+con > dev only > con only.
     */
    mutex_lock(&pwm_lookup_lock);

    list_for_each_entry(p, &pwm_lookup_list, list)
    {
        match = 0;

        if (p->dev_id) {
            if (!dev_id || strcmp(p->dev_id, dev_id)) {
                continue;
            }

            match += 2;
        }

        if (p->con_id) {
            if (!con_id || strcmp(p->con_id, con_id)) {
                continue;
            }

            match += 1;
        }

        if (match > best) {
            chosen = p;

            if (match != 3) {
                best = match;
            } else {
                break;
            }
        }
    }

    if (!chosen) {
        goto out;
    }

    chip = pwmchip_find_by_name(chosen->provider);

    if (!chip) {
        goto out;
    }

    pwm = pwm_request_from_chip(chip, chosen->index, con_id ?: dev_id);

    if (IS_ERR(pwm)) {
        goto out;
    }

    pwm_set_period(pwm, chosen->period);
    pwm_set_polarity(pwm, chosen->polarity);

out:
    mutex_unlock(&pwm_lookup_lock);
    return pwm;
}

EXPORT_SYMBOL_GPL(pwm_get);

/**
 * @brief 释放 PWM 设备
 *
 * @details 清除 PWMF_REQUESTED 位；若设备本未申请则告警并返回。成功
 *          路径调用芯片可选的 free 回调、清除标签并释放模块引用。
 *
 * @param[in] pwm PWM 设备，NULL 时直接返回
 */
void pwm_put(struct pwm_device *pwm)
{
    if (!pwm) {
        return;
    }

    mutex_lock(&pwm_lock);

    if (!test_and_clear_bit(PWMF_REQUESTED, &pwm->flags)) {
        pr_warn("PWM device already freed\n");
        goto out;
    }

    if (pwm->chip->ops->free) {
        pwm->chip->ops->free(pwm->chip, pwm);
    }

    pwm->label = NULL;

    module_put(pwm->chip->ops->owner);
out:
    mutex_unlock(&pwm_lock);
}

EXPORT_SYMBOL_GPL(pwm_put);

/**
 * @brief devm 资源释放回调：释放 PWM 设备
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 保存 PWM 设备指针的资源槽
 */

static void devm_pwm_release(struct device *dev, void *res)
{
    pwm_put(*(struct pwm_device **)res);
}

/**
 * @brief 受设备生命周期管理的 pwm_get()
 *
 * @details 先分配一个保存 PWM 指针的资源槽，再申请设备；成功时把指针
 *          挂到设备资源链，驱动解绑时自动调用 pwm_put()。
 *
 * @param[in] dev 消费者设备
 * @param[in] con_id 消费者连接名
 *
 * @return 成功返回 PWM 设备；资源槽分配失败返回 @c ERR_PTR(-ENOMEM)；
 *         否则透传 pwm_get() 的结果
 */
struct pwm_device *devm_pwm_get(struct device *dev, const char *con_id)
{
    struct pwm_device **ptr, *pwm;

    ptr = device_resource_alloc(devm_pwm_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    pwm = pwm_get(dev, con_id);

    if (!IS_ERR(pwm)) {
        *ptr = pwm;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return pwm;
}

EXPORT_SYMBOL_GPL(devm_pwm_get);

/**
 * @brief 受设备生命周期管理的 of_pwm_get()
 *
 * @details 先分配资源槽，再按设备树节点申请 PWM；成功时挂到设备资源链，
 *          驱动解绑时自动释放。
 *
 * @param[in] dev 消费者设备
 * @param[in] np 消费者设备树节点
 * @param[in] con_id 消费者连接名
 *
 * @return 成功返回 PWM 设备；资源槽分配失败返回 @c ERR_PTR(-ENOMEM)；
 *         否则透传 of_pwm_get() 的结果
 */
struct pwm_device *devm_of_pwm_get(struct device *dev, struct device_node *np, const char *con_id)
{
    struct pwm_device **ptr, *pwm;

    ptr = device_resource_alloc(devm_pwm_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    pwm = of_pwm_get(np, con_id);

    if (!IS_ERR(pwm)) {
        *ptr = pwm;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return pwm;
}

EXPORT_SYMBOL_GPL(devm_of_pwm_get);

/**
 * @brief devm 资源匹配回调：判断资源槽是否保存指定 PWM
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 资源槽
 * @param[in] data 目标 PWM 设备
 *
 * @return 槽内指针等于目标时返回 1，否则返回 0
 */

static int devm_pwm_match(struct device *dev, void *res, void *data)
{
    struct pwm_device **p = res;

    if (WARN_ON(!p || !*p)) {
        return 0;
    }

    return *p == data;
}

/**
 * @brief 提前释放受管理的 PWM 设备
 *
 * @details 找到并释放对应资源槽；通常无需调用，驱动解绑时会自动释放。
 *
 * @param[in] dev 消费者设备
 * @param[in] pwm 待释放的 PWM 设备
 *
 * @note 未找到匹配资源（例如并非通过 devm 接口获取）时触发 WARN_ON。
 *       属代码现状，本批仅登记不改。
 */
void devm_pwm_put(struct device *dev, struct pwm_device *pwm)
{
    WARN_ON(device_resource_release(dev, devm_pwm_release, devm_pwm_match, pwm));
}

EXPORT_SYMBOL_GPL(devm_pwm_put);

/**
 * @brief 查询访问 PWM 是否会睡眠
 *
 * @param[in] pwm PWM 设备
 *
 * @return 芯片的 can_sleep 标志为真时返回 TRUE，否则返回 FALSE
 */
bool pwm_can_sleep(struct pwm_device *pwm)
{
    return pwm->chip->can_sleep;
}

EXPORT_SYMBOL_GPL(pwm_can_sleep);

VMM_DECLARE_MODULE2(pwm, "PWM device support", "Jimmy Durand Wesolowski", "GPL", PWM_IPRIORITY, NULL, NULL);
