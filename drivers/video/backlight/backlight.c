/**
 * @file drivers/video/backlight/backlight.c
 * @brief 中文简要说明
 */
/*
 * Backlight Lowlevel Control Abstraction
 *
 * Copyright (C) 2003,2004 Hewlett-Packard Company
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * @file backlight.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief Backlight Lowlevel Control Abstraction
 */

#define pr_fmt(fmt) VMM_MODNAME ": " fmt

#include <linux/backlight.h>
#include <linux/ctype.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/frame_buffer.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/slab.h>

#define MODULE_DESC      "Backlight lowlevel control"
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski"
#define MODULE_LICENSE   1
#define MODULE_IPRIORITY 1
#define MODULE_INIT      backlight_class_init
#define MODULE_EXIT      backlight_class_exit

list_head_t                          backlight_dev_list;
static struct mutex                  backlight_dev_list_mutex;
static struct blocking_notifier_head backlight_notifier;

#if 0
static const char *const backlight_types[] = {
    [BACKLIGHT_RAW] = "raw",
    [BACKLIGHT_PLATFORM] = "platform",
    [BACKLIGHT_FIRMWARE] = "firmware",
};
#endif

#if defined(CONFIG_FB) || (defined(CONFIG_FB_MODULE) && defined(CONFIG_BACKLIGHT_CLASS_DEVICE_MODULE))
/**
 * @brief 帧缓冲消隐事件回调：联动开关背光电源状态
 *
 * @details 只处理 @c FB_EVENT_BLANK 与 @c FB_EVENT_CONBLANK，其它事件
 *          立即返回。通过 @c container_of 从通知块取回背光设备并持有
 *          @c ops_lock；仅当驱动存在且（未提供 @c check_fb 或它对当前
 *          framebuffer 返回真）时才处理。取消消隐且该 fb 尚未点亮时置
 *          @c fb_bl_on[node]，在 @c use_count 自增后由 0 变 1 时清除
 *          @c BL_CORE_FBBLANK 并刷新硬件；消隐且该 fb 处于点亮状态时清
 *          标志，在 @c use_count 减到 0 时置 @c BL_CORE_FBBLANK 并刷新。
 *          多个 framebuffer 共享一个背光时以计数避免提前关灯。
 *
 * @param[in] self 通知块，内嵌于 @c struct backlight_device
 * @param[in] event 帧缓冲事件类型
 * @param[in] data 指向 @c struct fb_event 的事件数据
 *
 * @return 恒为 0（不拦截事件）
 */
static int fb_notifier_callback(struct notifier_block *self, uint64_t event, void *data)
{
    struct backlight_device *bd;
    struct fb_event         *evdata   = data;
    int                      node     = evdata->info->node;
    int                      fb_blank = 0;

    /* If we aren't interested in this event, skip it immediately ... */
    if (event != FB_EVENT_BLANK && event != FB_EVENT_CONBLANK) {
        return 0;
    }

    bd = container_of(self, struct backlight_device, fb_notif);
    mutex_lock(&bd->ops_lock);

    if (bd->ops) {
        if (!bd->ops->check_fb || bd->ops->check_fb(bd, evdata->info)) {
            fb_blank = *(int *)evdata->data;

            if (fb_blank == FB_BLANK_UNBLANK && !bd->fb_bl_on[node]) {
                bd->fb_bl_on[node] = true;

                if (!bd->use_count++) {
                    bd->props.state &= ~BL_CORE_FBBLANK;
                    bd->props.fb_blank = FB_BLANK_UNBLANK;
                    backlight_update_status(bd);
                }
            } else if (fb_blank != FB_BLANK_UNBLANK && bd->fb_bl_on[node]) {
                bd->fb_bl_on[node] = false;

                if (!(--bd->use_count)) {
                    bd->props.state |= BL_CORE_FBBLANK;
                    bd->props.fb_blank = fb_blank;
                    backlight_update_status(bd);
                }
            }
        }
    }

    mutex_unlock(&bd->ops_lock);
    return 0;
}

/**
 * @brief 注册帧缓冲通知回调（启用 CONFIG_FB 时）
 *
 * @details 清零通知块、设置回调为 @c fb_notifier_callback，并挂入
 *          framebuffer 通知链，使消隐事件可驱动背光。
 *
 * @param[in] bd 背光设备
 *
 * @return 0 表示注册成功；否则为通知链注册失败的错误码
 */

static int backlight_register_fb(struct backlight_device *bd)
{
    memset(&bd->fb_notif, 0, sizeof(bd->fb_notif));
    bd->fb_notif.notifier_call = fb_notifier_callback;

    return fb_register_client(&bd->fb_notif);
}

/**
 * @brief 从帧缓冲通知链注销背光回调（启用 CONFIG_FB 时）
 *
 * @param[in] bd 背光设备
 */

static void backlight_unregister_fb(struct backlight_device *bd)
{
    fb_unregister_client(&bd->fb_notif);
}
#else
/**
 * @brief 未启用 CONFIG_FB 时的空实现
 *
 * @details 不注册任何回调，直接返回成功；与之配对的注销函数体为空。
 *
 * @param[in] bd 背光设备（未使用）
 *
 * @return 恒为 0
 */

static inline int backlight_register_fb(struct backlight_device *bd)
{
    return 0;
}

/**
 * @brief 未启用帧缓冲时注销 sysfs 关联的空实现
 *
 * @param[in] bd 背光设备，未使用
 */
static inline void backlight_unregister_fb(struct backlight_device *bd) {}
#endif /* CONFIG_FB */

/**
 * @brief 向上层通告背光状态变化（当前为空实现）
 *
 * @details 原实现通过 @c kobject_uevent_env 与 @c sysfs_notify 通知用户态，
 *          相关代码被 @c “#if 0” 屏蔽，因此函数体为空：既不产生 uevent，
 *          也不调用 sysfs 通知。@p bd 与 @p reason 均未被使用。
 *
 * @param[in] bd 背光设备（未使用）
 * @param[in] reason 更新原因（未使用）
 */

static void backlight_generate_event(struct backlight_device *bd, enum backlight_update_reason reason)
{
#if 0
    char *envp[2];

    switch (reason) {
    case BACKLIGHT_UPDATE_SYSFS:
        envp[0] = "SOURCE=sysfs";
        break;

    case BACKLIGHT_UPDATE_HOTKEY:
        envp[0] = "SOURCE=hotkey";
        break;

    default:
        envp[0] = "SOURCE=unknown";
        break;
    }

    envp[1] = NULL;
    kobject_uevent_env(&bd->dev.kobj, KOBJ_CHANGE, envp);
    sysfs_notify(&bd->dev.kobj, NULL, "actual_brightness");
#endif /* 0 */
}

#if 0
/**
 * @brief 读取背光电源属性
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为把
 *          @c props.power 以十进制写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t bl_power_show(struct device *dev, struct device_attribute *attr,
                             char *buf)
{
    struct backlight_device *bd = to_backlight_device(dev);

    return sprintf(buf, "%d\n", bd->props.power);
}

/**
 * @brief 写入背光电源属性
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为解析十进制/
 *          十六进制数，持锁后若驱动存在且电源值发生变化则更新属性并刷新
 *          硬件，成功返回 @p count；无驱动时返回 @c -ENXIO。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[in] buf 用户输入字符串
 * @param[in] count 输入长度
 *
 * @return @p count 表示成功；@c -ENXIO 表示背光驱动已注销；
 *         其余为解析错误
 */

static ssize_t bl_power_store(struct device *dev, struct device_attribute *attr,
                              const char *buf, size_t count)
{
    int rc;
    struct backlight_device *bd = to_backlight_device(dev);
    uint64_t power;

    rc = kstrtoul(buf, 0, &power);

    if (rc)
        return rc;

    rc = -ENXIO;
    mutex_lock(&bd->ops_lock);

    if (bd->ops) {
        pr_debug("set power to %lu\n", power);

        if (bd->props.power != power) {
            bd->props.power = power;
            backlight_update_status(bd);
        }

        rc = count;
    }

    mutex_unlock(&bd->ops_lock);

    return rc;
}
static DEVICE_ATTR_RW(bl_power);

/**
 * @brief 读取当前亮度属性
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为把
 *          @c props.brightness 以十进制写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t brightness_show(struct device *dev,
                               struct device_attribute *attr, char *buf)
{
    struct backlight_device *bd = to_backlight_device(dev);

    return sprintf(buf, "%d\n", bd->props.brightness);
}

/**
 * @brief 写入亮度属性并立即刷新硬件
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为解析数值，
 *          持锁后在驱动存在时校验是否超过 @c max_brightness：超过返回
 *          @c -EINVAL，否则更新并刷新，返回 @p count；之后无论成功与否都
 *          调用 @c backlight_generate_event 通告用户态。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[in] buf 用户输入字符串
 * @param[in] count 输入长度
 *
 * @return @p count 表示成功；@c -EINVAL 表示超出最大亮度；
 *         @c -ENXIO 表示驱动已注销；其余为解析错误
 */

static ssize_t brightness_store(struct device *dev,
                                struct device_attribute *attr, const char *buf, size_t count)
{
    int rc;
    struct backlight_device *bd = to_backlight_device(dev);
    uint64_t brightness;

    rc = kstrtoul(buf, 0, &brightness);

    if (rc)
        return rc;

    rc = -ENXIO;

    mutex_lock(&bd->ops_lock);

    if (bd->ops) {
        if (brightness > bd->props.max_brightness)
            rc = -EINVAL;
        else {
            pr_debug("set brightness to %lu\n", brightness);
            bd->props.brightness = brightness;
            backlight_update_status(bd);
            rc = count;
        }
    }

    mutex_unlock(&bd->ops_lock);

    backlight_generate_event(bd, BACKLIGHT_UPDATE_SYSFS);

    return rc;
}
static DEVICE_ATTR_RW(brightness);

/**
 * @brief 读取背光类型名称
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为以
 *          @c props.type 为下标从 @c backlight_types 取出 “raw/platform/
 *          firmware” 字符串写入缓冲区，因此要求 type 已在合法范围内。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t type_show(struct device *dev, struct device_attribute *attr,
                         char *buf)
{
    struct backlight_device *bd = to_backlight_device(dev);

    return sprintf(buf, "%s\n", backlight_types[bd->props.type]);
}
static DEVICE_ATTR_RO(type);

/**
 * @brief 读取最大亮度属性
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为把
 *          @c props.max_brightness 以十进制写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t max_brightness_show(struct device *dev,
                                   struct device_attribute *attr, char *buf)
{
    struct backlight_device *bd = to_backlight_device(dev);

    return sprintf(buf, "%d\n", bd->props.max_brightness);
}
static DEVICE_ATTR_RO(max_brightness);

/**
 * @brief 查询并返回硬件中的实际亮度
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译；逻辑为持锁后若
 *          驱动存在且实现 @c get_brightness，则把读回值格式化进缓冲区，
 *          否则返回 @c -ENXIO。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数；无驱动或无 @c get_brightness 时返回 @c -ENXIO
 */

static ssize_t actual_brightness_show(struct device *dev,
                                      struct device_attribute *attr, char *buf)
{
    int rc = -ENXIO;
    struct backlight_device *bd = to_backlight_device(dev);

    mutex_lock(&bd->ops_lock);

    if (bd->ops && bd->ops->get_brightness)
        rc = sprintf(buf, "%d\n", bd->ops->get_brightness(bd));

    mutex_unlock(&bd->ops_lock);

    return rc;
}
static DEVICE_ATTR_RO(actual_brightness);
#endif /* 0 */

static vmm_class_t *backlight_class;

#ifdef CONFIG_PM_SLEEP
/**
 * @brief 系统挂起时按需标记背光挂起并刷新硬件
 *
 * @details 持 @c ops_lock 后检查驱动是否存在且 @c options 含
 *          @c BL_CORE_SUSPENDRESUME：满足则置 @c BL_CORE_SUSPENDED 并调用
 *          @c backlight_update_status，由驱动决定低功耗亮度；否则不做处理。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 */

static int backlight_suspend(struct device *dev)
{
    struct backlight_device *bd = to_backlight_device(dev);

    mutex_lock(&bd->ops_lock);

    if (bd->ops && bd->ops->options & BL_CORE_SUSPENDRESUME) {
        bd->props.state |= BL_CORE_SUSPENDED;
        backlight_update_status(bd);
    }

    mutex_unlock(&bd->ops_lock);

    return 0;
}

/**
 * @brief 系统恢复时清除背光挂起标志并刷新硬件
 *
 * @details 与 @c backlight_suspend 对称：驱动存在且支持挂起恢复时清除
 *          @c BL_CORE_SUSPENDED 并刷新硬件，恢复原亮度。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 */

static int backlight_resume(struct device *dev)
{
    struct backlight_device *bd = to_backlight_device(dev);

    mutex_lock(&bd->ops_lock);

    if (bd->ops && bd->ops->options & BL_CORE_SUSPENDRESUME) {
        bd->props.state &= ~BL_CORE_SUSPENDED;
        backlight_update_status(bd);
    }

    mutex_unlock(&bd->ops_lock);

    return 0;
}
#endif

#if 0
static SIMPLE_DEVICE_PM_OPS(backlight_class_dev_pm_ops, backlight_suspend,
                            backlight_resume);
#endif /* 0 */

/**
 * @brief 设备引用计数归零时释放背光设备内存
 *
 * @details 通过 @c to_backlight_device 由内嵌的 @c dev 反推背光设备并
 *          @c kfree；该函数由设备模型在 @c device_unregister 后调用。
 *
 * @param[in] dev 内嵌于背光设备的设备对象
 */

static void bl_device_release(struct device *dev)
{
    struct backlight_device *bd = to_backlight_device(dev);
    kfree(bd);
}

#if 0
static struct attribute *bl_device_attrs[] = {
    &dev_attr_bl_power.attr,
    &dev_attr_brightness.attr,
    &dev_attr_actual_brightness.attr,
    &dev_attr_max_brightness.attr,
    &dev_attr_type.attr,
    NULL,
};
ATTRIBUTE_GROUPS(bl_device);
#endif /* 0 */

/**
 * @brief 硬件状态被动变化后同步软件亮度缓存
 *
 * @details 持锁后若驱动存在且实现 @c get_brightness，则用它读回的值覆盖
 *          @c props.brightness；随后解锁并调用 @c backlight_generate_event
 *          通告（当前该函数为空实现，不会产生 uevent）。
 *
 * @param[in] bd 背光设备
 * @param[in] reason 更新原因，原样传给事件通告函数
 */
void backlight_force_update(struct backlight_device *bd, enum backlight_update_reason reason)
{
    mutex_lock(&bd->ops_lock);

    if (bd->ops && bd->ops->get_brightness) {
        bd->props.brightness = bd->ops->get_brightness(bd);
    }

    mutex_unlock(&bd->ops_lock);
    backlight_generate_event(bd, reason);
}

EXPORT_SYMBOL(backlight_force_update);

/**
 * @brief 创建并注册一个背光设备
 *
 * @details 分配并清零背光设备，初始化 @c update_lock 与 @c ops_lock，设置
 *          设备类、父设备、release 回调、设备名与驱动数据；若提供 @p props
 *          则整份拷贝并校验 @c type（非法时告警并回退为 @c BACKLIGHT_RAW），
 *          否则类型取 @c BACKLIGHT_RAW。随后注册设备、注册帧缓冲通知，
 *          成功后保存 @c ops、加入全局设备链表并广播
 *          @c BACKLIGHT_REGISTERED 事件。设备注册失败会用 @c put_device
 *          释放，通知注册失败则注销设备，两者都返回错误指针。
 *
 * @param[in] name 设备名，通常与对应 framebuffer 名一致
 * @param[in] parent 父设备
 * @param[in] devdata 驱动私有数据，可用 @c bl_get_data 取回
 * @param[in] ops 背光操作集
 * @param[in] props 初始属性，可为 NULL
 *
 * @return 成功返回背光设备指针；失败返回 @c ERR_PTR 编码的错误码
 */
struct backlight_device *backlight_device_register(
    const char *name, struct device *parent, void *devdata, const struct backlight_ops *ops, const struct backlight_properties *props)
{
    struct backlight_device *new_bd;
    int                      rc;

    pr_debug("backlight_device_register: name=%s\n", name);

    new_bd = kzalloc(sizeof(struct backlight_device), GFP_KERNEL);

    if (!new_bd) {
        return ERR_PTR(-ENOMEM);
    }

    mutex_init(&new_bd->update_lock);
    mutex_init(&new_bd->ops_lock);

    new_bd->dev.class   = backlight_class;
    new_bd->dev.parent  = parent;
    new_bd->dev.release = bl_device_release;
    dev_set_name(&new_bd->dev, "%s", name);
    dev_set_drvdata(&new_bd->dev, devdata);

    /* Set default properties */
    if (props) {
        memcpy(&new_bd->props, props, sizeof(struct backlight_properties));

        if (props->type <= 0 || props->type >= BACKLIGHT_TYPE_MAX) {
            WARN(1, "%s: invalid backlight type", name);
            new_bd->props.type = BACKLIGHT_RAW;
        }
    } else {
        new_bd->props.type = BACKLIGHT_RAW;
    }

    rc = device_register(&new_bd->dev);

    if (rc) {
        put_device(&new_bd->dev);
        return ERR_PTR(rc);
    }

    rc = backlight_register_fb(new_bd);

    if (rc) {
        device_unregister(&new_bd->dev);
        return ERR_PTR(rc);
    }

    new_bd->ops = ops;

#ifdef CONFIG_PMAC_BACKLIGHT
    mutex_lock(&pmac_backlight_mutex);

    if (!pmac_backlight) {
        pmac_backlight = new_bd;
    }

    mutex_unlock(&pmac_backlight_mutex);
#endif

    mutex_lock(&backlight_dev_list_mutex);
    list_add(&new_bd->entry, &backlight_dev_list);
    mutex_unlock(&backlight_dev_list_mutex);

    blocking_notifier_call_chain(&backlight_notifier, BACKLIGHT_REGISTERED, new_bd);

    return new_bd;
}

EXPORT_SYMBOL(backlight_device_register);

/**
 * @brief 判断指定类型的背光设备是否已注册
 *
 * @details 持全局链表锁遍历 @c backlight_dev_list，比较 @c props.type，
 *          命中即提前返回。
 *
 * @param[in] type 背光类型
 *
 * @return true 表示存在该类型的已注册设备，false 表示不存在
 */

bool backlight_device_registered(enum backlight_type type)
{
    bool                     found = false;
    struct backlight_device *bd;

    mutex_lock(&backlight_dev_list_mutex);
    list_for_each_entry(bd, &backlight_dev_list, entry)
    {
        if (bd->props.type == type) {
            found = true;
            break;
        }
    }
    mutex_unlock(&backlight_dev_list_mutex);

    return found;
}

EXPORT_SYMBOL(backlight_device_registered);

/**
 * @brief 注销并释放背光设备
 *
 * @details 允许 @p bd 为 NULL（直接返回）。否则先从全局链表摘除并广播
 *          @c BACKLIGHT_UNREGISTERED，持 @c ops_lock 把 @c ops 置空以阻止
 *          新的状态更新，注销帧缓冲通知，最后 @c device_unregister 触发
 *          @c bl_device_release 释放内存。
 *
 * @param[in] bd 要注销的背光设备，可为 NULL
 */
void backlight_device_unregister(struct backlight_device *bd)
{
    if (!bd) {
        return;
    }

    mutex_lock(&backlight_dev_list_mutex);
    list_del(&bd->entry);
    mutex_unlock(&backlight_dev_list_mutex);

#ifdef CONFIG_PMAC_BACKLIGHT
    mutex_lock(&pmac_backlight_mutex);

    if (pmac_backlight == bd) {
        pmac_backlight = NULL;
    }

    mutex_unlock(&pmac_backlight_mutex);
#endif

    blocking_notifier_call_chain(&backlight_notifier, BACKLIGHT_UNREGISTERED, bd);

    mutex_lock(&bd->ops_lock);
    bd->ops = NULL;
    mutex_unlock(&bd->ops_lock);

    backlight_unregister_fb(bd);
    device_unregister(&bd->dev);
}

EXPORT_SYMBOL(backlight_device_unregister);

/**
 * @brief devm 资源释放回调：注销托管的背光设备
 *
 * @details @p res 指向存放背光设备指针的资源槽，取出后调用
 *          @c backlight_device_unregister。
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 资源槽，内容为 @c struct backlight_device *
 */

static void devm_backlight_device_release(struct device *dev, void *res)
{
    struct backlight_device *backlight = *(struct backlight_device **)res;

    backlight_device_unregister(backlight);
}

/**
 * @brief devm 资源匹配回调：判断资源槽是否对应指定背光设备
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 资源槽，内容为 @c struct backlight_device *
 * @param[in] data 待比较的背光设备指针
 *
 * @return 非 0 表示匹配，0 表示不匹配
 */

static int devm_backlight_device_match(struct device *dev, void *res, void *data)
{
    struct backlight_device **r = res;

    return *r == data;
}

/**
 * @brief 注册背光设备注册/注销事件的通知块
 *
 * @param[in] nb 通知块
 *
 * @return 0 表示成功；否则为通知链注册失败的错误码
 */
int backlight_register_notifier(struct notifier_block *nb)
{
    return blocking_notifier_chain_register(&backlight_notifier, nb);
}

EXPORT_SYMBOL(backlight_register_notifier);

/**
 * @brief 注销背光设备注册/注销事件的通知块
 *
 * @param[in] nb 通知块
 *
 * @return 0 表示成功；否则为通知链注销失败的错误码
 */
int backlight_unregister_notifier(struct notifier_block *nb)
{
    return blocking_notifier_chain_unregister(&backlight_notifier, nb);
}

EXPORT_SYMBOL(backlight_unregister_notifier);

/**
 * @brief 资源托管的背光设备注册
 *
 * @details 先分配一个存放设备指针的资源槽，再调用
 *          @c backlight_device_register；注册成功则把指针存入资源槽并挂到
 *          @p dev 上，设备卸载时自动注销，失败则释放资源槽。其它参数含义
 *          与 @c backlight_device_register 相同。
 *
 * @param[in] dev 资源归属设备
 * @param[in] name 背光设备名
 * @param[in] parent 父设备
 * @param[in] devdata 驱动私有数据
 * @param[in] ops 背光操作集
 * @param[in] props 初始属性，可为 NULL
 *
 * @return 成功返回背光设备指针；失败返回 @c ERR_PTR 编码的错误码
 */
struct backlight_device *devm_backlight_device_register(
    struct device *dev, const char *name, struct device *parent, void *devdata, const struct backlight_ops *ops,
    const struct backlight_properties *props)
{
    struct backlight_device **ptr, *backlight;

    ptr = device_resource_alloc(devm_backlight_device_release, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return ERR_PTR(-ENOMEM);
    }

    backlight = backlight_device_register(name, parent, devdata, ops, props);

    if (!IS_ERR(backlight)) {
        *ptr = backlight;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return backlight;
}

EXPORT_SYMBOL(devm_backlight_device_register);

/**
 * @brief 主动释放资源托管的背光设备
 *
 * @details 通过资源框架按匹配回调定位 @p bd 对应的资源并触发释放（即
 *          注销设备）；正常流程由设备卸载自动完成，无需显式调用。释放
 *          失败时以 @c WARN_ON 报告。
 *
 * @param[in] dev 资源归属设备
 * @param[in] bd 要注销的背光设备
 */
void devm_backlight_device_unregister(struct device *dev, struct backlight_device *bd)
{
    int rc;

    rc = device_resource_release(dev, devm_backlight_device_release, devm_backlight_device_match, bd);
    WARN_ON(rc);
}

EXPORT_SYMBOL(devm_backlight_device_unregister);

/**
 * @brief 设备匹配回调：父设备的设备树节点是否等于给定节点
 *
 * @details 仅当设备有父设备且父设备的 @c of_node 等于 @p data 时匹配，
 *          用于按设备树节点反查背光设备。
 *
 * @param[in] dev 待检查设备
 * @param[in] data 目标设备树节点
 *
 * @return 非 0 表示匹配，0 表示不匹配
 */

static int of_parent_match(struct device *dev, void *data)
{
    return dev->parent && dev->parent->of_node == data;
}

/**
 * @brief 按设备树节点查找背光设备
 *
 * @details 在背光设备类中查找父设备节点匹配的设备并转换为背光设备指针。
 *          注意调用 @c vmm_device_driver_class_find_device 时传入的匹配
 *          数据为 NULL，而非参数 @p node，因此实际比较的是
 *          “父设备的 of_node 是否为 NULL”，通常无法命中目标设备。
 *
 * @param[in] node 背光设备的设备树节点
 *
 * @return 找到则返回背光设备指针，否则返回 NULL
 *
 * @note 属代码现状，本批仅登记不改：@p node 未被传给匹配回调，按节点
 *       查找实际失效。
 */
struct backlight_device *of_find_backlight_by_node(struct device_node *node)
{
    struct device *dev;

    dev = vmm_device_driver_class_find_device(backlight_class, NULL, of_parent_match);

    return dev ? to_backlight_device(dev) : NULL;
}

EXPORT_SYMBOL(of_find_backlight_by_node);

/**
 * @brief 模块退出入口：注销并释放背光设备类
 *
 * @details 先向设备驱动框架注销 @c backlight_class，再释放其内存。
 */

static void __exit backlight_class_exit(void)
{
    vmm_device_driver_unregister_class(backlight_class);
    vmm_free(backlight_class);
}

/**
 * @brief 模块初始化入口：创建背光设备类并初始化全局资源
 *
 * @details 分配并清零 @c vmm_class_t，设置类名为 “backlight” 后注册；
 *          随后初始化全局设备链表、链表互斥量与阻塞通知链。sysfs 属性组
 *          与电源管理操作因相关代码被 @c “#if 0” 屏蔽而未挂接。
 *
 * @return 0 表示成功；类内存分配失败时返回 @c VMM_PTR_ERR 编码的错误码
 */

static int __init backlight_class_init(void)
{
    backlight_class = vmm_zalloc(sizeof(vmm_class_t));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (NULL == backlight_class) {
        vmm_printf("Unable to create backlight class; errno = %ld\n", VMM_PTR_ERR(backlight_class));
        return VMM_PTR_ERR(backlight_class);
    }

    strncpy(backlight_class->name, "backlight", sizeof(backlight_class->name));
    vmm_device_driver_register_class(backlight_class);

#if 0
    backlight_class->dev_groups = bl_device_groups;
    backlight_class->pm = &backlight_class_dev_pm_ops;
#endif /* 0 */

    INIT_LIST_HEAD(&backlight_dev_list);
    INIT_MUTEX(&backlight_dev_list_mutex);
    BLOCKING_INIT_NOTIFIER_HEAD(&backlight_notifier);

    return 0;
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
