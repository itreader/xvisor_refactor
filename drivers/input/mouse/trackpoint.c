/**
 * @file drivers/input/mouse/trackpoint.c
 * @brief 中文简要说明
 */
/*
 * Stephen Evanchik <evanchsa@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 *
 * Trademarks are the property of their respective owners.
 */

#include "trackpoint.h"
#include <asm/uaccess.h>
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include "psmouse.h"

/**
 * @brief 读取 TrackPoint 控制器中一个字节的配置/状态寄存器
 *
 * @details 先发 TP_COMMAND 进入 TrackPoint 命令模式，再以带 1 字节响应的
 *          MAKE_PS2_CMD(0, 1, loc) 读回 1 字节写入 results。任一条命令失败即
 *          返回 -1。
 *
 * @param[in] ps2dev PS/2 设备
 * @param[in] loc 目标寄存器地址
 * @param[out] results 接收读回的 1 字节
 *
 * @return 0 成功，-1 失败
 */
static int trackpoint_read(struct ps2dev *ps2dev, unsigned char loc, unsigned char *results)
{
    if (ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, TP_COMMAND)) || ps2_command(ps2dev, results, MAKE_PS2_CMD(0, 1, loc))) {
        return -1;
    }

    return 0;
}

/**
 * @brief 向 TrackPoint 控制器写入一个字节的配置寄存器
 *
 * @details 依次发送 TP_COMMAND、TP_WRITE_MEM、寄存器地址 loc 和数据 val
 *          四条不带响应的命令，任何一条失败返回 -1。
 *
 * @param[in] ps2dev PS/2 设备
 * @param[in] loc 目标寄存器地址
 * @param[in] val 要写入的值
 *
 * @return 0 成功，-1 失败
 */

static int trackpoint_write(struct ps2dev *ps2dev, unsigned char loc, unsigned char val)
{
    if (ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, TP_COMMAND)) || ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, TP_WRITE_MEM)) ||
        ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, loc)) || ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, val))) {
        return -1;
    }

    return 0;
}

/**
 * @brief 翻转 TrackPoint 某配置寄存器中的指定位
 *
 * @details 先校验 loc 必须落在 [0x20, 0x2F) 区间（否则直接返回 -1，避免误改
 *          其他地址），然后依次发送 TP_COMMAND、TP_TOGGLE、loc、mask 四条
 *          命令，由控制器把 mask 指定的位取反。
 *
 * @param[in] ps2dev PS/2 设备
 * @param[in] loc 目标寄存器地址，必须位于 0x20～0x2E
 * @param[in] mask 需要翻转的位掩码
 *
 * @return 0 成功，-1 表示地址越界或命令失败
 */

static int trackpoint_toggle_bit(struct ps2dev *ps2dev, unsigned char loc, unsigned char mask)
{
    /* Bad things will happen if the loc param isn't in this range */
    if (loc < 0x20 || loc >= 0x2F) {
        return -1;
    }

    if (ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, TP_COMMAND)) || ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, TP_TOGGLE)) ||
        ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, loc)) || ps2_command(ps2dev, NULL, MAKE_PS2_CMD(0, 0, mask))) {
        return -1;
    }

    return 0;
}

#if 0
/*
 * Trackpoint-specific attributes
 */
struct trackpoint_attr_data {
    size_t field_offset;
    unsigned char command;
    unsigned char mask;
    unsigned char inverted;
};

/**
 * @brief 读取 TrackPoint 整型属性的 sysfs 回调（当前被 \#if 0 屏蔽）
 *
 * @details 按 trackpoint_attr_data.field_offset 从 trackpoint_data 中取出
 *          1 字节字段，inverted 为真时取反，再以十进制写入 buf。
 *
 * @param[in] psmouse 目标设备，private 指向 trackpoint_data
 * @param[in] data 指向 trackpoint_attr_data 的属性描述
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t trackpoint_show_int_attr(struct psmouse *psmouse, void *data, char *buf)
{
    struct trackpoint_data *tp = psmouse->private;
    struct trackpoint_attr_data *attr = data;
    unsigned char value = *(unsigned char *)((char *)tp + attr->field_offset);

    if (attr->inverted)
        value = !value;

    return sprintf(buf, "%u\n", value);
}

/**
 * @brief 写入 TrackPoint 整型属性的 sysfs 回调（当前被 \#if 0 屏蔽）
 *
 * @details 用 kstrtou8 以十进制解析 buf，写入对应字段并调用 trackpoint_write
 *          同步到硬件；解析失败直接返回错误码。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性描述，提供字段偏移与寄存器命令字
 * @param[in] buf 用户输入文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count，解析失败返回 kstrtou8 的错误码
 */

static ssize_t trackpoint_set_int_attr(struct psmouse *psmouse, void *data,
                                       const char *buf, size_t count)
{
    struct trackpoint_data *tp = psmouse->private;
    struct trackpoint_attr_data *attr = data;
    unsigned char *field = (unsigned char *)((char *)tp + attr->field_offset);
    unsigned char value;
    int err;

    err = kstrtou8(buf, 10, &value);

    if (err)
        return err;

    *field = value;
    trackpoint_write(&psmouse->ps2dev, attr->command, value);

    return count;
}

#define TRACKPOINT_INT_ATTR(_name, _command)                                                                                                         \
    static struct trackpoint_attr_data trackpoint_attr_##_name = {                                                                                   \
        .field_offset = offsetof(struct trackpoint_data, _name),                                                                                     \
        .command      = _command,                                                                                                                    \
    };                                                                                                                                               \
    PSMOUSE_DEFINE_ATTR(_name, S_IWUSR | S_IRUGO, &trackpoint_attr_##_name, trackpoint_show_int_attr, trackpoint_set_int_attr)

/**
 * @brief 写入 TrackPoint 位属性（开关类）的 sysfs 回调（当前被 \#if 0 屏蔽）
 *
 * @details 用 kstrtouint 解析十进制输入，大于 1 时返回 -EINVAL；inverted 为真时
 *          取反；仅当字段值与新值不同才写入字段并调用 trackpoint_toggle_bit
 *          翻转硬件位，避免无谓的硬件操作。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性描述，提供字段偏移、寄存器命令字与掩码
 * @param[in] buf 用户输入文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count；解析失败返回错误码，取值大于 1 返回 -EINVAL
 */

static ssize_t trackpoint_set_bit_attr(struct psmouse *psmouse, void *data,
                                       const char *buf, size_t count)
{
    struct trackpoint_data *tp = psmouse->private;
    struct trackpoint_attr_data *attr = data;
    unsigned char *field = (unsigned char *)((char *)tp + attr->field_offset);
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    if (value > 1)
        return -EINVAL;

    if (attr->inverted)
        value = !value;

    if (*field != value) {
        *field = value;
        trackpoint_toggle_bit(&psmouse->ps2dev, attr->command, attr->mask);
    }

    return count;
}

#define TRACKPOINT_BIT_ATTR(_name, _command, _mask, _inv)                                                                                            \
    static struct trackpoint_attr_data trackpoint_attr_##_name = {                                                                                   \
        .field_offset = offsetof(struct trackpoint_data, _name),                                                                                     \
        .command      = _command,                                                                                                                    \
        .mask         = _mask,                                                                                                                       \
        .inverted     = _inv,                                                                                                                        \
    };                                                                                                                                               \
    PSMOUSE_DEFINE_ATTR(_name, S_IWUSR | S_IRUGO, &trackpoint_attr_##_name, trackpoint_show_int_attr, trackpoint_set_bit_attr)

TRACKPOINT_INT_ATTR(sensitivity, TP_SENS);
TRACKPOINT_INT_ATTR(speed, TP_SPEED);
TRACKPOINT_INT_ATTR(inertia, TP_INERTIA);
TRACKPOINT_INT_ATTR(reach, TP_REACH);
TRACKPOINT_INT_ATTR(draghys, TP_DRAGHYS);
TRACKPOINT_INT_ATTR(mindrag, TP_MINDRAG);
TRACKPOINT_INT_ATTR(thresh, TP_THRESH);
TRACKPOINT_INT_ATTR(upthresh, TP_UP_THRESH);
TRACKPOINT_INT_ATTR(ztime, TP_Z_TIME);
TRACKPOINT_INT_ATTR(jenks, TP_JENKS_CURV);

TRACKPOINT_BIT_ATTR(press_to_select, TP_TOGGLE_PTSON, TP_MASK_PTSON, 0);
TRACKPOINT_BIT_ATTR(skipback, TP_TOGGLE_SKIPBACK, TP_MASK_SKIPBACK, 0);
TRACKPOINT_BIT_ATTR(ext_dev, TP_TOGGLE_EXT_DEV, TP_MASK_EXT_DEV, 1);

static struct attribute *trackpoint_attrs[] = {
    &psmouse_attr_sensitivity.dattr.attr,
    &psmouse_attr_speed.dattr.attr,
    &psmouse_attr_inertia.dattr.attr,
    &psmouse_attr_reach.dattr.attr,
    &psmouse_attr_draghys.dattr.attr,
    &psmouse_attr_mindrag.dattr.attr,
    &psmouse_attr_thresh.dattr.attr,
    &psmouse_attr_upthresh.dattr.attr,
    &psmouse_attr_ztime.dattr.attr,
    &psmouse_attr_jenks.dattr.attr,
    &psmouse_attr_press_to_select.dattr.attr,
    &psmouse_attr_skipback.dattr.attr,
    &psmouse_attr_ext_dev.dattr.attr,
    NULL
};

static struct attribute_group trackpoint_attr_group = {
    .attrs = trackpoint_attrs,
};
#endif

/**
 * @brief 探测 TrackPoint 并读取其固件版本号
 *
 * @details 以 MAKE_PS2_CMD(0, 2, TP_READ_ID) 读取 2 字节 ID；命令失败或首字节
 *          不等于 TP_MAGIC_IDENT 即判定不是 TrackPoint 并返回 -1。成功时若
 *          firmware_id 非空则回填第 2 字节。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] firmware_id 可为 NULL；非空时接收固件版本字节
 *
 * @return 0 表示是 TrackPoint，-1 表示不是或通信失败
 */

static int trackpoint_start_protocol(struct psmouse *psmouse, unsigned char *firmware_id)
{
    unsigned char param[2] = {0};

    if (ps2_command(&psmouse->ps2dev, param, MAKE_PS2_CMD(0, 2, TP_READ_ID))) {
        return -1;
    }

    if (param[0] != TP_MAGIC_IDENT) {
        return -1;
    }

    if (firmware_id) {
        *firmware_id = param[1];
    }

    return 0;
}

/**
 * @brief 把驱动内的配置同步到 TrackPoint 硬件
 *
 * @details 先读取并关闭三个可能让设备在本驱动下不可用的开关：双指手势
 *          (TP_TOGGLE_TWOHAND)、来源标记 (TP_TOGGLE_SOURCE_TAG) 与中键
 *          (TP_TOGGLE_MB)；随后把灵敏度、惯性、速度、reach、拖拽迟滞、最小
 *          拖拽、阈值、上阈值、Z 时间与 Jenks 曲线等整型参数逐个写入；最后
 *          按 tp 中的期望值校正 press_to_select、skipback、ext_dev 三个位开关
 *          （比较读取值与期望值，不一致才翻转）。所有底层命令的返回值均被
 *          忽略，函数恒返回 0。
 *
 * @param[in] psmouse psmouse 设备，private 指向 trackpoint_data
 *
 * @return 恒为 0
 *
 * @note trackpoint_read 失败时未检查返回值，栈上 toggle 会以未初始化值参与
 *       判断。属代码现状，本批仅登记不改。
 */

static int trackpoint_sync(struct psmouse *psmouse)
{
    struct trackpoint_data *tp = psmouse->private;
    unsigned char           toggle;

    /* Disable features that may make device unusable with this driver */
    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_TWOHAND, &toggle);

    if (toggle & TP_MASK_TWOHAND) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_TWOHAND, TP_MASK_TWOHAND);
    }

    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_SOURCE_TAG, &toggle);

    if (toggle & TP_MASK_SOURCE_TAG) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_SOURCE_TAG, TP_MASK_SOURCE_TAG);
    }

    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_MB, &toggle);

    if (toggle & TP_MASK_MB) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_MB, TP_MASK_MB);
    }

    /* Push the config to the device */
    trackpoint_write(&psmouse->ps2dev, TP_SENS, tp->sensitivity);
    trackpoint_write(&psmouse->ps2dev, TP_INERTIA, tp->inertia);
    trackpoint_write(&psmouse->ps2dev, TP_SPEED, tp->speed);

    trackpoint_write(&psmouse->ps2dev, TP_REACH, tp->reach);
    trackpoint_write(&psmouse->ps2dev, TP_DRAGHYS, tp->draghys);
    trackpoint_write(&psmouse->ps2dev, TP_MINDRAG, tp->mindrag);

    trackpoint_write(&psmouse->ps2dev, TP_THRESH, tp->thresh);
    trackpoint_write(&psmouse->ps2dev, TP_UP_THRESH, tp->upthresh);

    trackpoint_write(&psmouse->ps2dev, TP_Z_TIME, tp->ztime);
    trackpoint_write(&psmouse->ps2dev, TP_JENKS_CURV, tp->jenks);

    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_PTSON, &toggle);

    if (((toggle & TP_MASK_PTSON) == TP_MASK_PTSON) != tp->press_to_select) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_PTSON, TP_MASK_PTSON);
    }

    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_SKIPBACK, &toggle);

    if (((toggle & TP_MASK_SKIPBACK) == TP_MASK_SKIPBACK) != tp->skipback) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_SKIPBACK, TP_MASK_SKIPBACK);
    }

    trackpoint_read(&psmouse->ps2dev, TP_TOGGLE_EXT_DEV, &toggle);

    if (((toggle & TP_MASK_EXT_DEV) == TP_MASK_EXT_DEV) != tp->ext_dev) {
        trackpoint_toggle_bit(&psmouse->ps2dev, TP_TOGGLE_EXT_DEV, TP_MASK_EXT_DEV);
    }

    return 0;
}

/**
 * @brief 用编译期默认值填充 TrackPoint 运行参数
 *
 * @details 把 TP_DEF_* 常量写入 trackpoint_data 的按压选中、灵敏度、速度、
 *          reach、拖拽迟滞、最小拖拽、阈值、上阈值、Z 时间、Jenks 曲线、惯性
 *          及 skipback、ext_dev 等字段，作为用户未调整时的初值。
 *
 * @param[out] tp 待填充的参数结构
 */

static void trackpoint_defaults(struct trackpoint_data *tp)
{
    tp->press_to_select = TP_DEF_PTSON;
    tp->sensitivity     = TP_DEF_SENS;
    tp->speed           = TP_DEF_SPEED;
    tp->reach           = TP_DEF_REACH;

    tp->draghys         = TP_DEF_DRAGHYS;
    tp->mindrag         = TP_DEF_MINDRAG;

    tp->thresh          = TP_DEF_THRESH;
    tp->upthresh        = TP_DEF_UP_THRESH;

    tp->ztime           = TP_DEF_Z_TIME;
    tp->jenks           = TP_DEF_JENKS_CURV;

    tp->inertia         = TP_DEF_INERTIA;
    tp->skipback        = TP_DEF_SKIPBACK;
    tp->ext_dev         = TP_DEF_EXT_DEV;
}

/**
 * @brief TrackPoint 断开回调：释放私有数据
 *
 * @details 移除 sysfs 属性组的动作被 \#if 0 屏蔽，实际只释放私有数据并把
 *          psmouse->private 置空。
 *
 * @param[in] psmouse psmouse 设备
 */

static void trackpoint_disconnect(struct psmouse *psmouse)
{
#if 0
    sysfs_remove_group(&psmouse->ps2dev.serio->dev.kobj, &trackpoint_attr_group);
#endif

    kfree(psmouse->private);
    psmouse->private = NULL;
}

/**
 * @brief TrackPoint 重连回调：重新探测协议并同步配置
 *
 * @details 依次调用 trackpoint_start_protocol（不关心固件号）与
 *          trackpoint_sync；任一步失败返回 -1，否则返回 0。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 0 成功，-1 失败
 */

static int trackpoint_reconnect(struct psmouse *psmouse)
{
    if (trackpoint_start_protocol(psmouse, NULL)) {
        return -1;
    }

    if (trackpoint_sync(psmouse)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 探测 IBM TrackPoint 并（可选地）完成初始化
 *
 * @details 先调用 trackpoint_start_protocol 校验魔数并取得固件号；若不是
 *          TrackPoint 返回 -1。set_properties 为假时只做探测并返回 0，供上层
 *          在协议枚举阶段试探。为真时读取 TP_EXT_BTN 扩展按键信息（失败则
 *          告警并按 0 处理），分配 trackpoint_data，登记厂商、名称与
 *          reconnect/disconnect 回调，按键数不少于 3 时打开 BTN_MIDDLE，填入
 *          默认参数并同步到硬件；最后打印固件号与按键信息两个半字节。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] set_properties 是否执行完整初始化并登记回调
 *
 * @return 0 成功；-1 不是 TrackPoint 或初始化失败；-ENOMEM 表示私有数据分配失败
 */

int trackpoint_detect(struct psmouse *psmouse, bool set_properties)
{
#if 0
    struct ps2dev *ps2dev = &psmouse->ps2dev;
#endif
    unsigned char firmware_id;
    unsigned char button_info;
    int           error;

    if (trackpoint_start_protocol(psmouse, &firmware_id)) {
        return -1;
    }

    if (!set_properties) {
        return 0;
    }

    if (trackpoint_read(&psmouse->ps2dev, TP_EXT_BTN, &button_info)) {
        psmouse_warn(psmouse, "failed to get extended button data\n");
        button_info = 0;
    }

    psmouse->private = kzalloc(sizeof(struct trackpoint_data), GFP_KERNEL);

    if (!psmouse->private) {
        return -ENOMEM;
    }

    psmouse->vendor     = "IBM";
    psmouse->name       = "TrackPoint";

    psmouse->reconnect  = trackpoint_reconnect;
    psmouse->disconnect = trackpoint_disconnect;

    if ((button_info & 0x0f) >= 3) {
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
    }

    trackpoint_defaults(psmouse->private);
    trackpoint_sync(psmouse);

#if 0
    error = sysfs_create_group(&ps2dev->serio->dev.kobj, &trackpoint_attr_group);
#else
    error = 0;
#/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









endif

    if (error) {
        psmouse_err(psmouse, "failed to create sysfs attributes, error: %d\n", error);
        kfree(psmouse->private);
        psmouse->private = NULL;
        return -1;
    }

    psmouse_info(psmouse, "IBM TrackPoint firmware: 0x%02x, buttons: %d/%d\n", firmware_id, (button_info & 0xf0) >> 4, button_info & 0x0f);

    return 0;
}
