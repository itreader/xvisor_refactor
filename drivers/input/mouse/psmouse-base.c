/**
 * @file drivers/input/mouse/psmouse-base.c
 * @brief 中文简要说明
 */
/*
 * PS/2 mouse driver
 *
 * Copyright (c) 1999-2002 Vojtech Pavlik
 * Copyright (c) 2003-2004 Dmitry Torokhov
 */

/*
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#define pr_fmt(fmt)      KBUILD_MODNAME ": " fmt
#define psmouse_fmt(fmt) fmt

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/serio.h>
#include <linux/slab.h>

#include "alps.h"
#include "elantech.h"
#include "hgpk.h"
#include "lifebook.h"
#include "logips2pp.h"
#include "psmouse.h"
#include "sentelic.h"
#include "synaptics.h"
#include "touchkit_ps2.h"
#include "trackpoint.h"

#define DRIVER_DESC      "PS/2 mouse driver"

#define MODULE_NAME      psmouse
#define MODULE_DESC      DRIVER_DESC
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIO_IPRIORITY + 1)
#define MODULE_INIT      psmouse_init
#define MODULE_EXIT      psmouse_exit

#if 0
MODULE_AUTHOR("Vojtech Pavlik <vojtech@suse.cz>");
MODULE_DESCRIPTION(DRIVER_DESC);
MODULE_LICENSE("GPL");
#endif

static uint32_t psmouse_max_proto = PSMOUSE_AUTO;
#if 0
static int psmouse_set_maxproto(const char *val, const struct kernel_param *);
static int psmouse_get_maxproto(char *buffer, const struct kernel_param *kp);
static struct kernel_param_ops param_ops_proto_abbrev = {
    .set = psmouse_set_maxproto,
    .get = psmouse_get_maxproto,
};
#define param_check_proto_abbrev(name, p) __param_check(name, p, uint32_t)
#endif
module_param_named(proto, psmouse_max_proto, proto_abbrev, 0644);
MODULE_PARM_DESC(proto, "Highest protocol extension to probe (bare, imps, exps, any). Useful for KVM switches.");

static uint32_t psmouse_resolution = 200;
module_param_named(resolution, psmouse_resolution, uint, 0644);
MODULE_PARM_DESC(resolution, "Resolution, in dpi.");

static uint32_t psmouse_rate = 100;
module_param_named(rate, psmouse_rate, uint, 0644);
MODULE_PARM_DESC(rate, "Report rate, in reports per second.");

static bool psmouse_smartscroll = 1;
module_param_named(smartscroll, psmouse_smartscroll, bool, 0644);
MODULE_PARM_DESC(smartscroll, "Logitech Smartscroll autorepeat, 1 = enabled (default), 0 = disabled.");

static uint32_t psmouse_resetafter = 5;
module_param_named(resetafter, psmouse_resetafter, uint, 0644);
MODULE_PARM_DESC(resetafter, "Reset device after so many bad packets (0 = never).");

static uint32_t psmouse_resync_time;
module_param_named(resync_time, psmouse_resync_time, uint, 0644);
MODULE_PARM_DESC(resync_time, "How long can mouse stay idle before forcing resync (in seconds, 0 = never).");

#if 0
PSMOUSE_DEFINE_ATTR(protocol, S_IWUSR | S_IRUGO,
                    NULL,
                    psmouse_attr_show_protocol, psmouse_attr_set_protocol);
PSMOUSE_DEFINE_ATTR(rate, S_IWUSR | S_IRUGO,
                    (void *) offsetof(struct psmouse, rate),
                    psmouse_show_int_attr, psmouse_attr_set_rate);
PSMOUSE_DEFINE_ATTR(resolution, S_IWUSR | S_IRUGO,
                    (void *) offsetof(struct psmouse, resolution),
                    psmouse_show_int_attr, psmouse_attr_set_resolution);
PSMOUSE_DEFINE_ATTR(resetafter, S_IWUSR | S_IRUGO,
                    (void *) offsetof(struct psmouse, resetafter),
                    psmouse_show_int_attr, psmouse_set_int_attr);
PSMOUSE_DEFINE_ATTR(resync_time, S_IWUSR | S_IRUGO,
                    (void *) offsetof(struct psmouse, resync_time),
                    psmouse_show_int_attr, psmouse_set_int_attr);

static struct attribute *psmouse_attributes[] = {
    &psmouse_attr_protocol.dattr.attr,
    &psmouse_attr_rate.dattr.attr,
    &psmouse_attr_resolution.dattr.attr,
    &psmouse_attr_resetafter.dattr.attr,
    &psmouse_attr_resync_time.dattr.attr,
    NULL
};

static struct attribute_group psmouse_attribute_group = {
    .attrs  = psmouse_attributes,
};
#endif

/*
 * psmouse_mutex protects all operations changing state of mouse
 * (connecting, disconnecting, changing rate or resolution via
 * sysfs). We could use a per-device semaphore but since there
 * rarely more than one PS/2 mouse connected and since semaphore
 * is taken in "slow" paths it is not worth it.
 */
static DEFINE_MUTEX(psmouse_mutex);

static struct workqueue_struct *kpsmoused_wq;

struct psmouse_protocol {
    enum psmouse_type type;
    bool              maxproto;
    bool              ignore_parity; /* Protocol should ignore parity errors from KBC */
    const char       *name;
    const char       *alias;
    int (*detect)(struct psmouse *, bool);
    int (*init)(struct psmouse *);
};

/**
 * @brief 标准 PS/2 鼠标协议处理：收满一包后上报按键、位移与滚轮
 *
 * @details pktcnt 小于 pktsize 时返回 PSMOUSE_GOOD_DATA。收满后按协议类型
 *          处理扩展数据：IMPS/GENPS 把 packet[3] 作为有符号滚轮量；IMEX 按
 *          packet[3] 高两位区分垂直滚动、水平滚动与侧键/扩展键；GENPS 从
 *          packet[0] 高两位取侧键与扩展键；THINKPS 从 packet[0] bit3 取
 *          扩展键并修正 Y 的符号位；CORTRON 从 packet[0] bit3 取侧键并强制
 *          该位。随后上报左/中/右三键，以及带符号的 REL_X/REL_Y（对应分量
 *          为 0 时位移报 0），同步后返回 PSMOUSE_FULL_PACKET。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return PSMOUSE_GOOD_DATA 或 PSMOUSE_FULL_PACKET
 */

psmouse_ret_t psmouse_process_byte(struct psmouse *psmouse)
{
    input_device_t *dev    = psmouse->dev;
    unsigned char  *packet = psmouse->packet;

    if (psmouse->pktcnt < psmouse->pktsize) {
        return PSMOUSE_GOOD_DATA;
    }

    /*
     * Full packet accumulated, process it
     */

    /*
     * Scroll wheel on IntelliMice, scroll buttons on NetMice
     */

    if (psmouse->type == PSMOUSE_IMPS || psmouse->type == PSMOUSE_GENPS) {
        input_report_rel(dev, REL_WHEEL, -(signed char)packet[3]);
    }

    /*
     * Scroll wheel and buttons on IntelliMouse Explorer
     */

    if (psmouse->type == PSMOUSE_IMEX) {
        switch (packet[3] & 0xC0) {
            case 0x80: /* vertical scroll on IntelliMouse Explorer 4.0 */
                input_report_rel(dev, REL_WHEEL, (int)(packet[3] & 32) - (int)(packet[3] & 31));
                break;

            case 0x40: /* horizontal scroll on IntelliMouse Explorer 4.0 */
                input_report_rel(dev, REL_HWHEEL, (int)(packet[3] & 32) - (int)(packet[3] & 31));
                break;

            case 0x00:
            case 0xC0:
                input_report_rel(dev, REL_WHEEL, (int)(packet[3] & 8) - (int)(packet[3] & 7));
                input_report_key(dev, BTN_SIDE, (packet[3] >> 4) & 1);
                input_report_key(dev, BTN_EXTRA, (packet[3] >> 5) & 1);
                break;
            default:
                break;
        }
    }

    /*
     * Extra buttons on Genius NewNet 3D
     */

    if (psmouse->type == PSMOUSE_GENPS) {
        input_report_key(dev, BTN_SIDE, (packet[0] >> 6) & 1);
        input_report_key(dev, BTN_EXTRA, (packet[0] >> 7) & 1);
    }

    /*
     * Extra button on ThinkingMouse
     */
    if (psmouse->type == PSMOUSE_THINKPS) {
        input_report_key(dev, BTN_EXTRA, (packet[0] >> 3) & 1);
        /* Without this bit of weirdness moving up gives wildly high Y changes. */
        packet[1] |= (packet[0] & 0x40) << 1;
    }

    /*
     * Cortron PS2 Trackball reports SIDE button on the 4th bit of the first
     * byte.
     */
    if (psmouse->type == PSMOUSE_CORTRON) {
        input_report_key(dev, BTN_SIDE, (packet[0] >> 3) & 1);
        packet[0] |= 0x08;
    }

    /*
     * Generic PS/2 Mouse
     */

    input_report_key(dev, BTN_LEFT, packet[0] & 1);
    input_report_key(dev, BTN_MIDDLE, (packet[0] >> 2) & 1);
    input_report_key(dev, BTN_RIGHT, (packet[0] >> 1) & 1);

    input_report_rel(dev, REL_X, packet[1] ? (int)packet[1] - (int)((packet[0] << 4) & 0x100) : 0);
    input_report_rel(dev, REL_Y, packet[2] ? (int)((packet[0] << 3) & 0x100) - (int)packet[2] : 0);

    input_sync(dev);

    return PSMOUSE_FULL_PACKET;
}

/**
 * @brief 把延迟工作项投递到 psmouse 专用工作队列
 *
 * @details 调用 queue_delayed_work 将 work 排入 kpsmoused_wq，延迟 delay 个
 *          jiffies 后执行；psmouse 参数当前仅用于表明归属，未参与计算。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] work 待投递的延迟工作项
 * @param[in] delay 延迟时间（jiffies）
 */

void psmouse_queue_work(struct psmouse *psmouse, struct delayed_work *work, uint64_t delay)
{
    queue_delayed_work(kpsmoused_wq, work, delay);
}

/**
 * @brief 无条件设置 psmouse 状态并清零收发计数与标志
 *
 * @details 写入 state，清零 pktcnt 与 out_of_sync_cnt，清零 ps2dev.flags，
 *          并把 last 更新为当前 jiffies。调用者需自行保证与中断处理的互斥。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] new_state 新状态
 */

static inline void __psmouse_set_state(struct psmouse *psmouse, enum psmouse_state new_state)
{
    psmouse->state  = new_state;
    psmouse->pktcnt = psmouse->out_of_sync_cnt = 0;
    psmouse->ps2dev.flags                      = 0;
    psmouse->last                              = jiffies;
}

/**
 * @brief 在 serio 接收暂停保护下切换 psmouse 状态
 *
 * @details 调用 serio_pause_rx 后执行 __psmouse_set_state，再恢复接收，
 *          避免与中断处理竞争。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] new_state 新状态
 */

void psmouse_set_state(struct psmouse *psmouse, enum psmouse_state new_state)
{
    serio_pause_rx(psmouse->ps2dev.serio);
    __psmouse_set_state(psmouse, new_state);
    serio_continue_rx(psmouse->ps2dev.serio);
}

/**
 * @brief 调用协议处理函数并按返回值维护同步状态
 *
 * @details 调用 psmouse->protocol_handler。返回 BAD_DATA 时，若设备已激活
 *          则打印丢失同步告警并递增 out_of_sync_cnt；计数达到 resetafter 时
 *          切到 PSMOUSE_IGNORE、请求 serio 重连并返回 -1，否则清零 pktcnt
 *          后继续。返回 FULL_PACKET 时清零 pktcnt，若此前存在失步计数则清零
 *          并打印已重新同步。GOOD_DATA 不做处理。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示正常，-1 表示已触发重连
 */

static int psmouse_handle_byte(struct psmouse *psmouse)
{
    psmouse_ret_t rc = psmouse->protocol_handler(psmouse);

    switch (rc) {
        case PSMOUSE_BAD_DATA:
            if (psmouse->state == PSMOUSE_ACTIVATED) {
                psmouse_warn(psmouse, "%s at %s lost sync at byte %d\n", psmouse->name, psmouse->phys, psmouse->pktcnt);

                if (++psmouse->out_of_sync_cnt == psmouse->resetafter) {
                    __psmouse_set_state(psmouse, PSMOUSE_IGNORE);
                    psmouse_notice(psmouse, "issuing reconnect request\n");
                    serio_reconnect(psmouse->ps2dev.serio);
                    return -1;
                }
            }

            psmouse->pktcnt = 0;
            break;

        case PSMOUSE_FULL_PACKET:
            psmouse->pktcnt = 0;

            if (psmouse->out_of_sync_cnt) {
                psmouse->out_of_sync_cnt = 0;
                psmouse_notice(psmouse, "%s at %s - driver resynced.\n", psmouse->name, psmouse->phys);
            }

            break;

        case PSMOUSE_GOOD_DATA:
            break;
        default:
            break;
    }

    return 0;
}

/**
 * @brief PS/2 鼠标中断处理：组包、命令应答与失步检测
 *
 * @details IGNORE 状态直接返回。出现超时或（未设置 ignore_parity 时的）奇偶
 *          错误时，激活状态下告警并调用 ps2_cmd_aborted 终止当前命令后返回。
 *          随后先处理 ACK 与命令响应。RESYNCING 及以下状态不参与组包。
 *          激活状态下若已有半包且距上次数据超过 0.5 s，记录 badbyte、切到
 *          RESYNCING 并调度 resync 工作项。否则把字节存入 packet 并递增
 *          pktcnt；当首字节为 0xAA 且只收到 1 字节时仅更新时间，收到第二
 *          字节为 0x00（HGPK 为 0xAA）时判定设备重新宣告，切到 IGNORE 并
 *          重连；否则回退为按普通首字节处理。再检查激活状态下空闲超过
 *          resync_time 的情况，记录 badbyte 后调度 resync。最后更新 last
 *          并调用 psmouse_handle_byte。
 *
 * @param[in] serio 产生数据的 serio 端口
 * @param[in] data 收到的字节
 * @param[in] flags serio 事件标志
 *
 * @return IRQ_HANDLED
 */

static irqreturn_t psmouse_interrupt(struct serio *serio, unsigned char data, uint32_t flags)
{
    struct psmouse *psmouse = serio_get_drvdata(serio);

    if (psmouse->state == PSMOUSE_IGNORE) {
        goto out;
    }

    if (unlikely((flags & SERIO_TIMEOUT) || ((flags & SERIO_PARITY) && !psmouse->ignore_parity))) {

        if (psmouse->state == PSMOUSE_ACTIVATED) {
            psmouse_warn(psmouse, "bad data from KBC -%s%s\n", flags & SERIO_TIMEOUT ? " timeout" : "", flags & SERIO_PARITY ? " bad parity" : "");
        }

        ps2_cmd_aborted(&psmouse->ps2dev);
        goto out;
    }

    if (unlikely(psmouse->ps2dev.flags & PS2_FLAG_ACK)) {
        if (ps2_handle_ack(&psmouse->ps2dev, data)) {
            goto out;
        }
    }

    if (unlikely(psmouse->ps2dev.flags & PS2_FLAG_CMD)) {
        if (ps2_handle_response(&psmouse->ps2dev, data)) {
            goto out;
        }
    }

    if (psmouse->state <= PSMOUSE_RESYNCING) {
        goto out;
    }

    if (psmouse->state == PSMOUSE_ACTIVATED && psmouse->pktcnt && time_after(jiffies, psmouse->last + HZ / 2)) {
        psmouse_info(psmouse, "%s at %s lost synchronization, throwing %d bytes away.\n", psmouse->name, psmouse->phys, psmouse->pktcnt);
        psmouse->badbyte = psmouse->packet[0];
        __psmouse_set_state(psmouse, PSMOUSE_RESYNCING);
        psmouse_queue_work(psmouse, &psmouse->resync_work, 0);
        goto out;
    }

    psmouse->packet[psmouse->pktcnt++] = data;

    /*
     * Check if this is a new device announcement (0xAA 0x00)
     */
    if (unlikely(psmouse->packet[0] == PSMOUSE_RET_BAT && psmouse->pktcnt <= 2)) {
        if (psmouse->pktcnt == 1) {
            psmouse->last = jiffies;
            goto out;
        }

        if (psmouse->packet[1] == PSMOUSE_RET_ID || (psmouse->type == PSMOUSE_HGPK && psmouse->packet[1] == PSMOUSE_RET_BAT)) {
            __psmouse_set_state(psmouse, PSMOUSE_IGNORE);
            serio_reconnect(serio);
            goto out;
        }

        /*
         * Not a new device, try processing first byte normally
         */
        psmouse->pktcnt = 1;

        if (psmouse_handle_byte(psmouse)) {
            goto out;
        }

        psmouse->packet[psmouse->pktcnt++] = data;
    }

    /*
     * See if we need to force resync because mouse was idle for too long
     */
    if (psmouse->state == PSMOUSE_ACTIVATED && psmouse->pktcnt == 1 && psmouse->resync_time &&
        time_after(jiffies, psmouse->last + psmouse->resync_time * HZ)) {
        psmouse->badbyte = psmouse->packet[0];
        __psmouse_set_state(psmouse, PSMOUSE_RESYNCING);
        psmouse_queue_work(psmouse, &psmouse->resync_work, 0);
        goto out;
    }

    psmouse->last = jiffies;
    psmouse_handle_byte(psmouse);

out:
    return IRQ_HANDLED;
}

/**
 * @brief 用切片语法发送扩展 PS/2 命令
 *
 * @details 先发送 SETSCALE11 作为前缀，然后把 command 从 bit7 到 bit0 每两位
 *          一组（i 为 6、4、2、0）作为 SETRES 参数依次发送，供 Logitech、
 *          Synaptics 等高级设备识别。任一步失败返回 -1。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] command 待发送的命令字节
 *
 * @return 0 表示成功，-1 表示命令失败
 */
int psmouse_sliced_command(struct psmouse *psmouse, unsigned char command)
{
    int i;

    if (ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_SETSCALE11)) {
        return -1;
    }

    for (i = 6; i >= 0; i -= 2) {
        unsigned char d = (command >> i) & 3;

        if (ps2_command(&psmouse->ps2dev, &d, PSMOUSE_CMD_SETRES)) {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief 复位鼠标到上电默认状态
 *
 * @details 发送 RESET_BAT，期望设备返回 0xAA（BAT 完成）与 0x00（鼠标 ID）；
 *          命令失败或响应不符时返回 -1。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 *
 * @note 响应校验用 && 连接两个不等式，导致只要任一字节匹配就会被接受
 *       （正确语义应为 ||）。属代码现状，本批仅登记不改。
 */
int psmouse_reset(struct psmouse *psmouse)
{
    unsigned char param[2];

    if (ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_RESET_BAT)) {
        return -1;
    }

    if (param[0] != PSMOUSE_RET_BAT && param[1] != PSMOUSE_RET_ID) {
        return -1;
    }

    return 0;
}

/**
 * @brief 设置鼠标分辨率
 *
 * @details resolution 为 0 或超过 200 时按 200 处理；以
 *          params[resolution / 50]（取值 0..3）作为 SETRES 参数下发，并把
 *          psmouse->resolution 记录为 25<<p，即 25/50/100/200 dpi。
 *          ps2_command 的返回值未检查。
 *
 * @param[in,out] psmouse PS/2 设备，resolution 字段被更新
 * @param[in] resolution 期望分辨率（dpi）
 */

void psmouse_set_resolution(struct psmouse *psmouse, uint32_t resolution)
{
    static const unsigned char params[] = {0, 1, 2, 2, 3};
    unsigned char              p;

    if (resolution == 0 || resolution > 200) {
        resolution = 200;
    }

    p = params[resolution / 50];
    ps2_command(&psmouse->ps2dev, &p, PSMOUSE_CMD_SETRES);
    psmouse->resolution = 25 << p;
}

/**
 * @brief 把上报速率调整为设备支持的档位
 *
 * @details 在 rates[]（200、100、80、60、40、20、10、0）中找第一个不大于
 *          rate 的档位（rate 大于 200 时取 200），下发 SETRATE 并回写
 *          psmouse->rate。ps2_command 的返回值未检查。
 *
 * @param[in,out] psmouse PS/2 设备，rate 字段被更新
 * @param[in] rate 期望速率（次/秒）
 */

static void psmouse_set_rate(struct psmouse *psmouse, uint32_t rate)
{
    static const unsigned char rates[] = {200, 100, 80, 60, 40, 20, 10, 0};
    unsigned char              r;
    int                        i = 0;

    while (rates[i] > rate) {
        i++;
    }

    r = rates[i];
    ps2_command(&psmouse->ps2dev, &r, PSMOUSE_CMD_SETRATE);
    psmouse->rate = r;
}

/**
 * @brief 默认轮询处理：按 pktsize 读取一包数据
 *
 * @details 发送 POLL 命令（命令字高 4 位携带 pktsize），响应直接写入
 *          psmouse->packet。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return ps2_command 的结果，0 表示成功
 */

static int psmouse_poll(struct psmouse *psmouse)
{
    return ps2_command(&psmouse->ps2dev, psmouse->packet, PSMOUSE_CMD_POLL | (psmouse->pktsize << 8));
}

/**
 * @brief 探测 Genius NetMouse
 *
 * @details 以 SETRES 参数 3、三次 SETSCALE11、GETINFO 触发魔术序列，要求
 *          响应为 00 33 55。set_properties 为真时启用中键、侧键、扩展键与
 *          REL_WHEEL，设置 vendor 为 "Genius"、name 为 "Mouse"、pktsize 为 4。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 0 表示匹配，-1 表示不匹配
 */
static int genius_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[4];

    param[0] = 3;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO);

    if (param[0] != 0x00 || param[1] != 0x33 || param[2] != 0x55) {
        return -1;
    }

    if (set_properties) {
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        __set_bit(BTN_EXTRA, psmouse->dev->keybit);
        __set_bit(BTN_SIDE, psmouse->dev->keybit);
        __set_bit(REL_WHEEL, psmouse->dev->relbit);

        psmouse->vendor  = "Genius";
        psmouse->name    = "Mouse";
        psmouse->pktsize = 4;
    }

    return 0;
}

/**
 * @brief 探测 IntelliMouse（滚轮鼠标）
 *
 * @details 依次以 200、100、80 调用 SETRATE，再发 GETID，要求返回 3。
 *          set_properties 为真时启用中键与 REL_WHEEL，vendor/name 仅在为空
 *          时填 "Generic"/"Wheel Mouse"，pktsize 置 4。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 0 表示匹配，-1 表示不匹配
 */
static int intellimouse_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[2];

    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 100;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 80;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    ps2_command(ps2dev, param, PSMOUSE_CMD_GETID);

    if (param[0] != 3) {
        return -1;
    }

    if (set_properties) {
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        __set_bit(REL_WHEEL, psmouse->dev->relbit);

        if (!psmouse->vendor) {
            psmouse->vendor = "Generic";
        }

        if (!psmouse->name) {
            psmouse->name = "Wheel Mouse";
        }

        psmouse->pktsize = 4;
    }

    return 0;
}

/**
 * @brief 探测 IntelliMouse Explorer（5 键 + 双轴滚轮）
 *
 * @details 先调用 intellimouse_detect(psmouse, 0) 完成前置魔术序列并忽略其
 *          结果，再以 200、200、80 调用 SETRATE 后 GETID，要求返回 4；随后
 *          再以 200、80、40 调用 SETRATE 启用水平滚动。set_properties 为真
 *          时启用中键、REL_WHEEL/REL_HWHEEL、侧键与扩展键，vendor/name 为空
 *          时填 "Generic"/"Explorer Mouse"，pktsize 置 4。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 0 表示匹配，-1 表示不匹配
 */
static int im_explorer_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[2];

    intellimouse_detect(psmouse, 0);

    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 80;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    ps2_command(ps2dev, param, PSMOUSE_CMD_GETID);

    if (param[0] != 4) {
        return -1;
    }

    /* Magic to enable horizontal scrolling on IntelliMouse 4.0 */
    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 80;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 40;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);

    if (set_properties) {
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        __set_bit(REL_WHEEL, psmouse->dev->relbit);
        __set_bit(REL_HWHEEL, psmouse->dev->relbit);
        __set_bit(BTN_SIDE, psmouse->dev->keybit);
        __set_bit(BTN_EXTRA, psmouse->dev->keybit);

        if (!psmouse->vendor) {
            psmouse->vendor = "Generic";
        }

        if (!psmouse->name) {
            psmouse->name = "Explorer Mouse";
        }

        psmouse->pktsize = 4;
    }

    return 0;
}

/**
 * @brief 探测 Kensington ThinkingMouse/ExpertMouse
 *
 * @details 先 SETRATE 10、SETRES 0，再按 seq[]（20、60、40、20、20、60、
 *          40、20、20）依次 SETRATE，最后 GETID，要求返回 2。
 *          set_properties 为真时启用中键与扩展键，并设置 vendor 为
 *          "Kensington"、name 为 "ThinkingMouse"。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 0 表示匹配，-1 表示不匹配
 */
static int thinking_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev             *ps2dev = &psmouse->ps2dev;
    unsigned char              param[2];
    static const unsigned char seq[] = {20, 60, 40, 20, 20, 60, 40, 20, 20};
    int                        i;

    param[0] = 10;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 0;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);

    for (i = 0; i < ARRAY_SIZE(seq); i++) {
        param[0] = seq[i];
        ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    }

    ps2_command(ps2dev, param, PSMOUSE_CMD_GETID);

    if (param[0] != 2) {
        return -1;
    }

    if (set_properties) {
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        __set_bit(BTN_EXTRA, psmouse->dev->keybit);

        psmouse->vendor = "Kensington";
        psmouse->name   = "ThinkingMouse";
    }

    return 0;
}

/**
 * @brief 裸 PS/2 鼠标的兜底探测（总是成功）
 *
 * @details set_properties 为真时在 vendor/name 为空时填 "Generic"/"Mouse"，
 *          并假定设备有三个按键而启用 BTN_MIDDLE。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 固定返回 0
 */
static int ps2bare_detect(struct psmouse *psmouse, bool set_properties)
{
    if (set_properties) {
        if (!psmouse->vendor) {
            psmouse->vendor = "Generic";
        }

        if (!psmouse->name) {
            psmouse->name = "Mouse";
        }

        /*
         * We have no way of figuring true number of buttons so let's
         * assume that the device has 3.
         */
        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
    }

    return 0;
}

/**
 * @brief Cortron PS/2 轨迹球探测（需手动指定协议）
 *
 * @details 该设备没有可靠的自动识别手段，只能由用户通过协议属性强制选择。
 *          set_properties 为真时设置 vendor 为 "Cortron"、name 为
 *          "PS/2 Trackball"，并启用中键与侧键。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 固定返回 0
 */
static int cortron_detect(struct psmouse *psmouse, bool set_properties)
{
    if (set_properties) {
        psmouse->vendor = "Cortron";
        psmouse->name   = "PS/2 Trackball";

        __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        __set_bit(BTN_SIDE, psmouse->dev->keybit);
    }

    return 0;
}

/**
 * @brief 把输入设备能力与操作函数重置为裸 PS/2 默认值
 *
 * @details 清空 evbit/keybit/relbit/absbit/mscbit；启用 EV_KEY、EV_REL、
 *          BTN_LEFT/BTN_RIGHT 与 REL_X/REL_Y；把 set_rate/set_resolution/
 *          poll/protocol_handler 设为默认实现，pktsize 置 3，并清空
 *          reconnect/disconnect/cleanup/pt_activate/pt_deactivate。
 *
 * @param[in,out] psmouse PS/2 设备
 */

static void psmouse_apply_defaults(struct psmouse *psmouse)
{
    input_device_t *input_device = psmouse->dev;

    memset(input_device->evbit, 0, sizeof(input_device->evbit));
    memset(input_device->keybit, 0, sizeof(input_device->keybit));
    memset(input_device->relbit, 0, sizeof(input_device->relbit));
    memset(input_device->absbit, 0, sizeof(input_device->absbit));
    memset(input_device->mscbit, 0, sizeof(input_device->mscbit));

    __set_bit(EV_KEY, input_device->evbit);
    __set_bit(EV_REL, input_device->evbit);

    __set_bit(BTN_LEFT, input_device->keybit);
    __set_bit(BTN_RIGHT, input_device->keybit);

    __set_bit(REL_X, input_device->relbit);
    __set_bit(REL_Y, input_device->relbit);

    psmouse->set_rate         = psmouse_set_rate;
    psmouse->set_resolution   = psmouse_set_resolution;
    psmouse->poll             = psmouse_poll;
    psmouse->protocol_handler = psmouse_process_byte;
    psmouse->pktsize          = 3;
    psmouse->reconnect        = NULL;
    psmouse->disconnect       = NULL;
    psmouse->cleanup          = NULL;
    psmouse->pt_activate      = NULL;
    psmouse->pt_deactivate    = NULL;
}

/**
 * @brief 按需先应用默认设置再调用协议探测函数
 *
 * @details set_properties 为真时先调用 psmouse_apply_defaults，再调用
 *          detect 并返回其结果。
 *
 * @param[in] detect 协议探测函数
 * @param[in,out] psmouse PS/2 设备
 * @param[in] set_properties 是否应用默认能力
 *
 * @return detect 的返回值，0 表示匹配
 */
static int psmouse_do_detect(int (*detect)(struct psmouse *psmouse, bool set_properties), struct psmouse *psmouse, bool set_properties)
{
    if (set_properties) {
        psmouse_apply_defaults(psmouse);
    }

    return detect(psmouse, set_properties);
}

/**
 * @brief 依次探测基本 PS/2 协议之上的各种扩展
 *
 * @details 按顺序尝试，max_proto 控制尝试范围。lifebook 始终检测；
 *          ThinkingMouse 先于 Synaptics 探测（后者会干扰前者）；Synaptics
 *          命中后若支持则尝试初始化，否则把 max_proto 降到 IMEX 并调用
 *          synaptics_reset 使其回到相对模式。随后在 RESET_DIS 之后依次尝试
 *          ALPS、HGPK、Elantech，初始化失败均降级到 IMEX；再尝试 Genius、
 *          PS2++、TrackPoint、TouchKit，最后尝试 FSP。全部失败后执行
 *          RESET_DIS 与完整复位，再依次尝试 IMEX、IMPS，仍失败则用
 *          ps2bare_detect 兜底。若曾识别出 Synaptics 硬件但最终未采用其
 *          协议，会再次复位触摸板，避免直通口上的指点杆被探测过程禁用。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] max_proto 允许探测的最高协议
 * @param[in] set_properties 是否写入设备能力与名称
 *
 * @return 选定的协议类型
 */

static int psmouse_extensions(struct psmouse *psmouse, uint32_t max_proto, bool set_properties)
{
    bool synaptics_hardware = false;

    /*
     * We always check for lifebook because it does not disturb mouse
     * (it only checks DMI information).
     */
    if (psmouse_do_detect(lifebook_detect, psmouse, set_properties) == 0) {
        if (max_proto > PSMOUSE_IMEX) {
            if (!set_properties || lifebook_init(psmouse) == 0) {
                return PSMOUSE_LIFEBOOK;
            }
        }
    }

    /*
     * Try Kensington ThinkingMouse (we try first, because synaptics probe
     * upsets the thinkingmouse).
     */

    if (max_proto > PSMOUSE_IMEX && psmouse_do_detect(thinking_detect, psmouse, set_properties) == 0) {
        return PSMOUSE_THINKPS;
    }

    /*
     * Try Synaptics TouchPad. Note that probing is done even if Synaptics protocol
     * support is disabled in config - we need to know if it is synaptics so we
     * can reset it properly after probing for intellimouse.
     */
    if (max_proto > PSMOUSE_PS2 && psmouse_do_detect(synaptics_detect, psmouse, set_properties) == 0) {
        synaptics_hardware = true;

        if (max_proto > PSMOUSE_IMEX) {
            /*
             * Try activating protocol, but check if support is enabled first, since
             * we try detecting Synaptics even when protocol is disabled.
             */
            if (synaptics_supported() && (!set_properties || synaptics_init(psmouse) == 0)) {
                return PSMOUSE_SYNAPTICS;
            }

            /*
             * Some Synaptics touchpads can emulate extended protocols (like IMPS/2).
             * Unfortunately Logitech/Genius probes confuse some firmware versions so
             * we'll have to skip them.
             */
            max_proto = PSMOUSE_IMEX;
        }

        /*
         * Make sure that touchpad is in relative mode, gestures (taps) are enabled
         */
        synaptics_reset(psmouse);
    }

    /*
     * Try ALPS TouchPad
     */
    if (max_proto > PSMOUSE_IMEX) {
        ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_RESET_DIS);

        if (psmouse_do_detect(alps_detect, psmouse, set_properties) == 0) {
            if (!set_properties || alps_init(psmouse) == 0) {
                return PSMOUSE_ALPS;
            }

            /*
             * Init failed, try basic relative protocols
             */
            max_proto = PSMOUSE_IMEX;
        }
    }

    /*
     * Try OLPC HGPK touchpad.
     */
    if (max_proto > PSMOUSE_IMEX && psmouse_do_detect(hgpk_detect, psmouse, set_properties) == 0) {
        if (!set_properties || hgpk_init(psmouse) == 0) {
            return PSMOUSE_HGPK;
        }

        /*
         * Init failed, try basic relative protocols
         */
        max_proto = PSMOUSE_IMEX;
    }

    /*
     * Try Elantech touchpad.
     */
    if (max_proto > PSMOUSE_IMEX && psmouse_do_detect(elantech_detect, psmouse, set_properties) == 0) {
        if (!set_properties || elantech_init(psmouse) == 0) {
            return PSMOUSE_ELANTECH;
        }

        /*
         * Init failed, try basic relative protocols
         */
        max_proto = PSMOUSE_IMEX;
    }

    if (max_proto > PSMOUSE_IMEX) {
        if (psmouse_do_detect(genius_detect, psmouse, set_properties) == 0) {
            return PSMOUSE_GENPS;
        }

        if (psmouse_do_detect(ps2pp_init, psmouse, set_properties) == 0) {
            return PSMOUSE_PS2PP;
        }

        if (psmouse_do_detect(trackpoint_detect, psmouse, set_properties) == 0) {
            return PSMOUSE_TRACKPOINT;
        }

        if (psmouse_do_detect(touchkit_ps2_detect, psmouse, set_properties) == 0) {
            return PSMOUSE_TOUCHKIT_PS2;
        }
    }

    /*
     * Try Finger Sensing Pad. We do it here because its probe upsets
     * Trackpoint devices (causing TP_READ_ID command to time out).
     */
    if (max_proto > PSMOUSE_IMEX) {
        if (psmouse_do_detect(fsp_detect, psmouse, set_properties) == 0) {
            if (!set_properties || fsp_init(psmouse) == 0) {
                return PSMOUSE_FSP;
            }

            /*
             * Init failed, try basic relative protocols
             */
            max_proto = PSMOUSE_IMEX;
        }
    }

    /*
     * Reset to defaults in case the device got confused by extended
     * protocol probes. Note that we follow up with full reset because
     * some mice put themselves to sleep when they see PSMOUSE_RESET_DIS.
     */
    ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_RESET_DIS);
    psmouse_reset(psmouse);

    if (max_proto >= PSMOUSE_IMEX && psmouse_do_detect(im_explorer_detect, psmouse, set_properties) == 0) {
        return PSMOUSE_IMEX;
    }

    if (max_proto >= PSMOUSE_IMPS && psmouse_do_detect(intellimouse_detect, psmouse, set_properties) == 0) {
        return PSMOUSE_IMPS;
    }

    /*
     * Okay, all failed, we have a standard mouse here. The number of the buttons
     * is still a question, though. We assume 3.
     */
    psmouse_do_detect(ps2bare_detect, psmouse, set_properties);

    if (synaptics_hardware) {
        /*
         * We detected Synaptics hardware but it did not respond to IMPS/2 probes.
         * We need to reset the touchpad because if there is a track point on the
         * pass through port it could get disabled while probing for protocol
         * extensions.
         */
        psmouse_reset(psmouse);
    }

    return PSMOUSE_PS2;
}

static const struct psmouse_protocol psmouse_protocols[] = {
    {
     .type          = PSMOUSE_PS2,
     .name          = "PS/2",
     .alias         = "bare",
     .maxproto      = true,
     .ignore_parity = true,
     .detect        = ps2bare_detect,
     },
#ifdef CONFIG_MOUSE_PS2_LOGIPS2PP
    {
     .type   = PSMOUSE_PS2PP,
     .name   = "PS2++",
     .alias  = "logitech",
     .detect = ps2pp_init,
     },
#endif
    {
     .type   = PSMOUSE_THINKPS,
     .name   = "ThinkPS/2",
     .alias  = "thinkps",
     .detect = thinking_detect,
     },
    {
     .type   = PSMOUSE_GENPS,
     .name   = "GenPS/2",
     .alias  = "genius",
     .detect = genius_detect,
     },
    {
     .type          = PSMOUSE_IMPS,
     .name          = "ImPS/2",
     .alias         = "imps",
     .maxproto      = true,
     .ignore_parity = true,
     .detect        = intellimouse_detect,
     },
    {
     .type          = PSMOUSE_IMEX,
     .name          = "ImExPS/2",
     .alias         = "exps",
     .maxproto      = true,
     .ignore_parity = true,
     .detect        = im_explorer_detect,
     },
#ifdef CONFIG_MOUSE_PS2_SYNAPTICS
    {
     .type   = PSMOUSE_SYNAPTICS,
     .name   = "SynPS/2",
     .alias  = "synaptics",
     .detect = synaptics_detect,
     .init   = synaptics_init,
     },
    {
     .type   = PSMOUSE_SYNAPTICS_RELATIVE,
     .name   = "SynRelPS/2",
     .alias  = "synaptics-relative",
     .detect = synaptics_detect,
     .init   = synaptics_init_relative,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_ALPS
    {
     .type   = PSMOUSE_ALPS,
     .name   = "AlpsPS/2",
     .alias  = "alps",
     .detect = alps_detect,
     .init   = alps_init,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_LIFEBOOK
    {
     .type  = PSMOUSE_LIFEBOOK,
     .name  = "LBPS/2",
     .alias = "lifebook",
     .init  = lifebook_init,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_TRACKPOINT
    {
     .type   = PSMOUSE_TRACKPOINT,
     .name   = "TPPS/2",
     .alias  = "trackpoint",
     .detect = trackpoint_detect,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_TOUCHKIT
    {
     .type   = PSMOUSE_TOUCHKIT_PS2,
     .name   = "touchkitPS/2",
     .alias  = "touchkit",
     .detect = touchkit_ps2_detect,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_OLPC
    {
     .type   = PSMOUSE_HGPK,
     .name   = "OLPC HGPK",
     .alias  = "hgpk",
     .detect = hgpk_detect,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_ELANTECH
    {
     .type   = PSMOUSE_ELANTECH,
     .name   = "ETPS/2",
     .alias  = "elantech",
     .detect = elantech_detect,
     .init   = elantech_init,
     },
#endif
#ifdef CONFIG_MOUSE_PS2_SENTELIC
    {
     .type   = PSMOUSE_FSP,
     .name   = "FSPPS/2",
     .alias  = "fsp",
     .detect = fsp_detect,
     .init   = fsp_init,
     },
#endif
    {
     .type   = PSMOUSE_CORTRON,
     .name   = "CortronPS/2",
     .alias  = "cortps",
     .detect = cortron_detect,
     },
    {
     .type     = PSMOUSE_AUTO,
     .name     = "auto",
     .alias    = "any",
     .maxproto = true,
     },
};

/**
 * @brief 按协议类型查找协议描述表项
 *
 * @details 线性扫描 psmouse_protocols；未找到时触发 WARN_ON 并返回表首项
 *          （裸 PS/2）。
 *
 * @param[in] type 协议类型
 *
 * @return 对应的协议描述指针
 */

static const struct psmouse_protocol *psmouse_protocol_by_type(enum psmouse_type type)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(psmouse_protocols); i++) {
        if (psmouse_protocols[i].type == type) {
            return &psmouse_protocols[i];
        }
    }

    WARN_ON(1);
    return &psmouse_protocols[0];
}

#if 0
/**
 * @brief 按名称或别名查找协议描述（未编译）
 *
 * @details 位于 \#if 0 分支。遍历协议表，比较 name 或 alias 的长度与内容，
 *          命中即返回对应表项，否则返回 NULL。
 *
 * @param[in] name 协议名称或别名
 * @param[in] len 名称长度
 *
 * @return 协议描述指针，未找到返回 NULL
 */

static const struct psmouse_protocol *psmouse_protocol_by_name(const char *name, size_t len)
{
    const struct psmouse_protocol *p;
    int i;

    for (i = 0; i < ARRAY_SIZE(psmouse_protocols); i++) {
        p = &psmouse_protocols[i];

        if ((strlen(p->name) == len && !strncmp(p->name, name, len)) ||
                (strlen(p->alias) == len && !strncmp(p->alias, name, len)))
            return &psmouse_protocols[i];
    }

    return NULL;
}
#endif

/**
 * @brief 探测端口上是否为 PS/2 鼠标
 *
 * @details 先发 GETID，要求响应首字节为 0x00、0x03 或 0x04；Sunrex K8561
 *          IR 键盘/鼠标因固件缺陷会返回 0xff，也一并接受。随后发送
 *          RESET_DIS 让鼠标停止上报，命令失败仅告警而不中止探测。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示是鼠标，-1 表示不是鼠标或 GETID 失败
 */

static int psmouse_probe(struct psmouse *psmouse)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[2];

    /*
     * First, we check if it's a mouse. It should send 0x00 or 0x03
     * in case of an IntelliMouse in 4-byte mode or 0x04 for IM Explorer.
     * Sunrex K8561 IR Keyboard/Mouse reports 0xff on second and subsequent
     * ID queries, probably due to a firmware bug.
     */

    param[0] = 0xa5;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_GETID)) {
        return -1;
    }

    if (param[0] != 0x00 && param[0] != 0x03 && param[0] != 0x04 && param[0] != 0xff) {
        return -1;
    }

    /*
     * Then we reset and disable the mouse so that it doesn't generate events.
     */

    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_RESET_DIS)) {
        psmouse_warn(psmouse, "Failed to reset mouse on %s\n", ps2dev->serio->phys);
    }

    return 0;
}

/**
 * @brief 初始化鼠标速率、分辨率与缩放
 *
 * @details 仅当 psmouse_max_proto 不是裸 PS/2 时，才用设备当前的 rate 与
 *          resolution 重新下发 SETRATE/SETRES，并发送 SETSCALE11 选择 1:1
 *          缩放；默认协议下不做任何硬件设置。
 *
 * @param[in] psmouse PS/2 设备
 */

static void psmouse_initialize(struct psmouse *psmouse)
{
    /*
     * We set the mouse report rate, resolution and scaling.
     */

    if (psmouse_max_proto != PSMOUSE_PS2) {
        psmouse->set_rate(psmouse, psmouse->rate);
        psmouse->set_resolution(psmouse, psmouse->resolution);
        ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    }
}

/**
 * @brief 启用鼠标数据上报并切换到激活状态
 *
 * @details 发送 ENABLE，失败时告警并返回 -1；成功后把状态置为
 *          PSMOUSE_ACTIVATED，中断处理开始正常组包。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示命令失败
 */

int psmouse_activate(struct psmouse *psmouse)
{
    if (ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_ENABLE)) {
        psmouse_warn(psmouse, "Failed to enable mouse on %s\n", psmouse->ps2dev.serio->phys);
        return -1;
    }

    psmouse_set_state(psmouse, PSMOUSE_ACTIVATED);
    return 0;
}

/**
 * @brief 禁用鼠标上报并切换到命令模式
 *
 * @details 发送 DISABLE，失败时告警并返回 -1；成功后状态置为
 *          PSMOUSE_CMD_MODE，此后只能通过轮询主动获取数据。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示命令失败
 */

int psmouse_deactivate(struct psmouse *psmouse)
{
    if (ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_DISABLE)) {
        psmouse_warn(psmouse, "Failed to deactivate mouse on %s\n", psmouse->ps2dev.serio->phys);
        return -1;
    }

    psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);
    return 0;
}

/**
 * @brief 重新同步并校验当前协议
 *
 * @details 持有 psmouse_mutex；状态不是 RESYNCING 时直接返回。若本设备是
 *          直通子端口，先停用父设备。递增 num_resyncs，用 ps2_sendbyte 以
 *          20 ms 超时发送 DISABLE（避免在设备正发送数据时长时间等待 ACK）；
 *          前两次失败可容忍，但若此前成功 ACK 过而本次失败则判定失败。随后
 *          调用协议的 poll 读取一包，逐字节喂给 protocol_handler，只有以
 *          FULL_PACKET 结束才算成功；期间状态临时切到 CMD_MODE，结束后回到
 *          RESYNCING。无论轮询结果如何都最多重试 5 次 ENABLE（间隔 200 ms）。
 *          失败则切到 IGNORE 并请求 serio 重连，成功则切回 ACTIVATED；最后
 *          若有父设备则重新激活父设备。
 *
 * @param[in] work 内嵌在 psmouse->resync_work 中的工作项
 */

static void psmouse_resync(struct work_struct *work)
{
    struct psmouse *parent = NULL, *psmouse = container_of(work, struct psmouse, resync_work.work);
    struct serio   *serio  = psmouse->ps2dev.serio;
    psmouse_ret_t   rc     = PSMOUSE_GOOD_DATA;
    bool            failed = false, enabled = false;
    int             i;

    mutex_lock(&psmouse_mutex);

    if (psmouse->state != PSMOUSE_RESYNCING) {
        goto out;
    }

    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);
        psmouse_deactivate(parent);
    }

    /*
     * Some mice don't ACK commands sent while they are in the middle of
     * transmitting motion packet. To avoid delay we use ps2_sendbyte()
     * instead of ps2_command() which would wait for 200ms for an ACK
     * that may never come.
     * As an additional quirk ALPS touchpads may not only forget to ACK
     * disable command but will stop reporting taps, so if we see that
     * mouse at least once ACKs disable we will do full reconnect if ACK
     * is missing.
     */
    psmouse->num_resyncs++;

    if (ps2_sendbyte(&psmouse->ps2dev, PSMOUSE_CMD_DISABLE, 20)) {
        if (psmouse->num_resyncs < 3 || psmouse->acks_disable_command) {
            failed = true;
        }
    } else {
        psmouse->acks_disable_command = true;
    }

    /*
     * Poll the mouse. If it was reset the packet will be shorter than
     * psmouse->pktsize and ps2_command will fail. We do not expect and
     * do not handle scenario when mouse "upgrades" its protocol while
     * disconnected since it would require additional delay. If we ever
     * see a mouse that does it we'll adjust the code.
     */
    if (!failed) {
        if (psmouse->poll(psmouse)) {
            failed = true;
        } else {
            psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);

            for (i = 0; i < psmouse->pktsize; i++) {
                psmouse->pktcnt++;
                rc = psmouse->protocol_handler(psmouse);

                if (rc != PSMOUSE_GOOD_DATA) {
                    break;
                }
            }

            if (rc != PSMOUSE_FULL_PACKET) {
                failed = true;
            }

            psmouse_set_state(psmouse, PSMOUSE_RESYNCING);
        }
    }

    /*
     * Now try to enable mouse. We try to do that even if poll failed and also
     * repeat our attempts 5 times, otherwise we may be left out with disabled
     * mouse.
     */
    for (i = 0; i < 5; i++) {
        if (!ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_ENABLE)) {
            enabled = true;
            break;
        }

        msleep(200);
    }

    if (!enabled) {
        psmouse_warn(psmouse, "failed to re-enable mouse on %s\n", psmouse->ps2dev.serio->phys);
        failed = true;
    }

    if (failed) {
        psmouse_set_state(psmouse, PSMOUSE_IGNORE);
        psmouse_info(psmouse, "resync failed, issuing reconnect request\n");
        serio_reconnect(serio);
    } else {
        psmouse_set_state(psmouse, PSMOUSE_ACTIVATED);
    }

    if (parent) {
        psmouse_activate(parent);
    }

out:
    mutex_unlock(&psmouse_mutex);
}

/**
 * @brief 注销前把鼠标恢复到上电默认状态
 *
 * @details 持有 psmouse_mutex；直通子端口先停用父设备。状态置
 *          INITIALIZING，发送 DISABLE 停止上报；调用协议自带的 cleanup；
 *          再发 RESET_DIS 恢复默认，并发送 ENABLE 以满足部分机型（如
 *          HP nx7400）挂起/关机前的要求。若有父设备，先调用其
 *          pt_deactivate，再重新激活父设备。
 *
 * @param[in] serio 鼠标所在端口
 */

static void psmouse_cleanup(struct serio *serio)
{
    struct psmouse *psmouse = serio_get_drvdata(serio);
    struct psmouse *parent  = NULL;

    mutex_lock(&psmouse_mutex);

    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);
        psmouse_deactivate(parent);
    }

    psmouse_set_state(psmouse, PSMOUSE_INITIALIZING);

    /*
     * Disable stream mode so cleanup routine can proceed undisturbed.
     */
    if (ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_DISABLE)) {
        psmouse_warn(psmouse, "Failed to disable mouse on %s\n", psmouse->ps2dev.serio->phys);
    }

    if (psmouse->cleanup) {
        psmouse->cleanup(psmouse);
    }

    /*
     * Reset the mouse to defaults (bare PS/2 protocol).
     */
    ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_RESET_DIS);

    /*
     * Some boxes, such as HP nx7400, get terribly confused if mouse
     * is not fully enabled before suspending/shutting down.
     */
    ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_ENABLE);

    if (parent) {
        if (parent->pt_deactivate) {
            parent->pt_deactivate(parent);
        }

        psmouse_activate(parent);
    }

    mutex_unlock(&psmouse_mutex);
}

/**
 * @brief 断开 serio 端口并释放 psmouse
 *
 * @details 先把状态置为 CMD_MODE，释放 psmouse_mutex 并 flush
 *          kpsmoused_wq，确保没有 resync 正在运行，再重新加锁。直通子端口
 *          先停用父设备；调用协议 disconnect；调用父设备 pt_deactivate；
 *          状态置 IGNORE；关闭 serio、清空 drvdata、注销输入设备并释放
 *          psmouse；最后重新激活父设备。
 *
 * @param[in] serio 鼠标所在端口
 */

static void psmouse_disconnect(struct serio *serio)
{
    struct psmouse *psmouse, *parent = NULL;

    psmouse = serio_get_drvdata(serio);

#if 0
    sysfs_remove_group(&serio->dev.kobj, &psmouse_attribute_group);
#endif

    mutex_lock(&psmouse_mutex);

    psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);

    /* make sure we don't have a resync in progress */
    mutex_unlock(&psmouse_mutex);
    flush_workqueue(kpsmoused_wq);
    mutex_lock(&psmouse_mutex);

    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);
        psmouse_deactivate(parent);
    }

    if (psmouse->disconnect) {
        psmouse->disconnect(psmouse);
    }

    if (parent && parent->pt_deactivate) {
        parent->pt_deactivate(parent);
    }

    psmouse_set_state(psmouse, PSMOUSE_IGNORE);

    serio_close(serio);
    serio_set_drvdata(serio, NULL);
    input_unregister_device(psmouse->dev);
    kfree(psmouse);

    if (parent) {
        psmouse_activate(parent);
    }

    mutex_unlock(&psmouse_mutex);
}

/**
 * @brief 选择并初始化协议，填充输入设备属性
 *
 * @details 先设置输入设备的父设备。若指定了 proto 且其带 detect/init，则
 *          应用默认设置后依次执行 detect 与 init，任一步失败返回 -1，成功
 *          后记录协议类型；否则调用 psmouse_extensions 自动识别并查表。随后
 *          保存 ignore_parity；pktsize 为 3 时禁用 resync；若配置了
 *          resync_time 且首次 poll 失败也禁用 resync（兼容只回 3 字节的
 *          KVM）。最后生成 "协议 vendor name" 形式的设备名，填充 name/phys
 *          以及 bustype/vendor/product/version。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] proto 指定协议，NULL 表示自动探测
 *
 * @return 0 表示成功，-1 表示指定协议的探测或初始化失败
 */

static int psmouse_switch_protocol(struct psmouse *psmouse, const struct psmouse_protocol *proto)
{
    const struct psmouse_protocol *selected_proto;
    input_device_t                *input_device = psmouse->dev;

    input_device->dev.parent                    = &psmouse->ps2dev.serio->dev;

    if (proto && (proto->detect || proto->init)) {
        psmouse_apply_defaults(psmouse);

        if (proto->detect && proto->detect(psmouse, true) < 0) {
            return -1;
        }

        if (proto->init && proto->init(psmouse) < 0) {
            return -1;
        }

        psmouse->type  = proto->type;
        selected_proto = proto;
    } else {
        psmouse->type  = psmouse_extensions(psmouse, psmouse_max_proto, true);
        selected_proto = psmouse_protocol_by_type(psmouse->type);
    }

    psmouse->ignore_parity = selected_proto->ignore_parity;

    /*
     * If mouse's packet size is 3 there is no point in polling the
     * device in hopes to detect protocol reset - we won't get less
     * than 3 bytes response anyhow.
     */
    if (psmouse->pktsize == 3) {
        psmouse->resync_time = 0;
    }

    /*
     * Some smart KVMs fake response to POLL command returning just
     * 3 bytes and messing up our resync logic, so if initial poll
     * fails we won't try polling the device anymore. Hopefully
     * such KVM will maintain initially selected protocol.
     */
    if (psmouse->resync_time && psmouse->poll(psmouse)) {
        psmouse->resync_time = 0;
    }

    snprintf(psmouse->devname, sizeof(psmouse->devname), "%s %s %s", selected_proto->name, psmouse->vendor, psmouse->name);

    input_device->name       = psmouse->devname;
    input_device->phys       = psmouse->phys;
    input_device->id.bustype = BUS_I8042;
    input_device->id.vendor  = 0x0002;
    input_device->id.product = psmouse->type;
    input_device->id.version = psmouse->model;

    return 0;
}

/**
 * @brief serio 匹配后创建 psmouse、探测协议并注册输入设备
 *
 * @details 持有 psmouse_mutex；直通子端口先停用父设备。分配 psmouse 与输入
 *          设备，初始化 ps2dev 与 resync 工作项，生成 phys 并把状态置为
 *          INITIALIZING，登记 drvdata 后打开 serio。probe 失败返回 -ENODEV。
 *          随后从模块参数复制 rate/resolution/resetafter/smartscroll，直通
 *          端口禁用 resync_time；调用 psmouse_switch_protocol 自动选择协议，
 *          状态置 CMD_MODE 并初始化速率/分辨率后注册输入设备。成功后调用
 *          父设备 pt_activate 并激活自身。失败路径按阶段断开协议、关闭
 *          serio、清空 drvdata、释放输入设备与 psmouse。
 *
 * @param[in] serio 鼠标所在端口
 * @param[in] drv 本驱动
 *
 * @return 0 表示成功，负值表示失败
 */
static int psmouse_connect(struct serio *serio, struct serio_driver *drv)
{
    struct psmouse *psmouse, *parent = NULL;
    input_device_t *input_device;
    int             retval = 0, error = -ENOMEM;

    mutex_lock(&psmouse_mutex);

    /*
     * If this is a pass-through port deactivate parent so the device
     * connected to this port can be successfully identified
     */
    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);
        psmouse_deactivate(parent);
    }

    psmouse      = kzalloc(sizeof(struct psmouse), GFP_KERNEL);
    input_device = input_allocate_device();

    if (!psmouse || !input_device) {
        goto err_free;
    }

    ps2_init(&psmouse->ps2dev, serio);
    INIT_DELAYED_WORK(&psmouse->resync_work, psmouse_resync);
    psmouse->dev = input_device;
    snprintf(psmouse->phys, sizeof(psmouse->phys), "%s/input0", serio->phys);

    psmouse_set_state(psmouse, PSMOUSE_INITIALIZING);

    serio_set_drvdata(serio, psmouse);

    error = serio_open(serio, drv);

    if (error) {
        goto err_clear_drvdata;
    }

    if (psmouse_probe(psmouse) < 0) {
        error = -ENODEV;
        goto err_close_serio;
    }

    psmouse->rate        = psmouse_rate;
    psmouse->resolution  = psmouse_resolution;
    psmouse->resetafter  = psmouse_resetafter;
    psmouse->resync_time = parent ? 0 : psmouse_resync_time;
    psmouse->smartscroll = psmouse_smartscroll;

    psmouse_switch_protocol(psmouse, NULL);

    psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);
    psmouse_initialize(psmouse);

    error = input_register_device(psmouse->dev);

    if (error) {
        goto err_protocol_disconnect;
    }

    if (parent && parent->pt_activate) {
        parent->pt_activate(parent);
    }

#if 0
    error = sysfs_create_group(&serio->dev.kobj, &psmouse_attribute_group);

    if (error)
        goto err_pt_deactivate;

#endif

    psmouse_activate(psmouse);

out:

    /* If this is a pass-through port the parent needs to be re-activated */
    if (parent) {
        psmouse_activate(parent);
    }

    mutex_unlock(&psmouse_mutex);
    return retval;

#if 0
err_pt_deactivate:
#endif

    if (parent && parent->pt_deactivate) {
        parent->pt_deactivate(parent);
    }

    input_unregister_device(psmouse->dev);
    input_device = NULL; /* so we don't try to free it below */
err_protocol_disconnect:

    if (psmouse->disconnect) {
        psmouse->disconnect(psmouse);
    }

    psmouse_set_state(psmouse, PSMOUSE_IGNORE);
err_close_serio:
    serio_close(serio);
err_clear_drvdata:
    serio_set_drvdata(serio, NULL);
err_free:
    input_free_device(input_device);
    kfree(psmouse);

    retval = error;
    goto out;
}

/**
 * @brief 设备重连时校验协议并恢复工作状态
 *
 * @details drv 或 psmouse 为空时记录调试信息并返回 -1。持有 psmouse_mutex；
 *          直通子端口先停用父设备。状态置 INITIALIZING：若协议提供
 *          reconnect 回调则调用它，否则复位、重新 probe，并重新探测扩展
 *          协议，类型与原来不一致时放弃。校验通过后状态置 CMD_MODE、重新
 *          初始化，调用父设备 pt_activate 并激活自身。无论成功失败，退出前
 *          都会重新激活父设备。
 *
 * @param[in] serio 鼠标所在端口
 *
 * @return 0 表示成功，-1 表示失败
 *
 * @note 判空分支中对可能为 NULL 的 psmouse 调用 psmouse_dbg，而该宏会解引用
 *       psmouse 取得 serio 设备，存在空指针风险。属代码现状，本批仅登记不改。
 */

static int psmouse_reconnect(struct serio *serio)
{
    struct psmouse      *psmouse = serio_get_drvdata(serio);
    struct psmouse      *parent  = NULL;
    struct serio_driver *drv     = serio->drv;
    unsigned char        type;
    int                  rc = -1;

    if (!drv || !psmouse) {
        psmouse_dbg(psmouse, "reconnect request, but serio is disconnected, ignoring...\n");
        return -1;
    }

    mutex_lock(&psmouse_mutex);

    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);
        psmouse_deactivate(parent);
    }

    psmouse_set_state(psmouse, PSMOUSE_INITIALIZING);

    if (psmouse->reconnect) {
        if (psmouse->reconnect(psmouse)) {
            goto out;
        }
    } else {
        psmouse_reset(psmouse);

        if (psmouse_probe(psmouse) < 0) {
            goto out;
        }

        type = psmouse_extensions(psmouse, psmouse_max_proto, false);

        if (psmouse->type != type) {
            goto out;
        }
    }

    /*
     * OK, the device type (and capabilities) match the old one,
     * we can continue using it, complete initialization
     */
    psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);

    psmouse_initialize(psmouse);

    if (parent && parent->pt_activate) {
        parent->pt_activate(parent);
    }

    psmouse_activate(psmouse);
    rc = 0;

out:

    /* If this is a pass-through port the parent waits to be activated */
    if (parent) {
        psmouse_activate(parent);
    }

    mutex_unlock(&psmouse_mutex);
    return rc;
}

static struct serio_device_id psmouse_serio_ids[] = {
    {
     .type  = SERIO_8042,
     .proto = SERIO_ANY,
     .id    = SERIO_ANY,
     .extra = SERIO_ANY,
     },
    {
     .type  = SERIO_PS_PSTHRU,
     .proto = SERIO_ANY,
     .id    = SERIO_ANY,
     .extra = SERIO_ANY,
     },
    {0}
};

MODULE_DEVICE_TABLE(serio, psmouse_serio_ids);

static struct serio_driver psmouse_drv = {
#if 0
    .driver     = {
        .name   = "psmouse",
    },
#else
    .name = "psmouse",
#endif
    .description = DRIVER_DESC,
    .id_table    = psmouse_serio_ids,
    .interrupt   = psmouse_interrupt,
    .connect     = psmouse_connect,
    .reconnect   = psmouse_reconnect,
    .disconnect  = psmouse_disconnect,
    .cleanup     = psmouse_cleanup,
};

#if 0
/**
 * @brief sysfs 属性读取封装（未编译）
 *
 * @details 位于 \#if 0 分支。由 device 找到 serio 与 psmouse，调用属性自定义
 *          的 show 回调并返回其结果。
 *
 * @param[in] dev 属性所属设备
 * @param[in] devattr 设备属性描述
 * @param[out] buf 输出缓冲区
 *
 * @return show 回调的返回值
 */

ssize_t psmouse_attr_show_helper(struct device *dev, struct device_attribute *devattr,
                                 char *buf)
{
    struct serio *serio = to_serio_port(dev);
    struct psmouse_attribute *attr = to_psmouse_attr(devattr);
    struct psmouse *psmouse;

    psmouse = serio_get_drvdata(serio);

    return attr->show(psmouse, attr->data, buf);
}

/**
 * @brief sysfs 属性写入封装（未编译）
 *
 * @details 位于 \#if 0 分支。以可中断方式获取 psmouse_mutex；若属性需要
 *          保护，则先检查设备未处于 IGNORE，再停用父设备与自身后执行 set，
 *          结束后重新激活；最后释放锁。
 *
 * @param[in] dev 属性所属设备
 * @param[in] devattr 设备属性描述
 * @param[in] buf 用户输入缓冲区
 * @param[in] count 输入长度
 *
 * @return set 回调的返回值，或获取锁/设备状态检查的错误码
 */

ssize_t psmouse_attr_set_helper(struct device *dev, struct device_attribute *devattr,
                                const char *buf, size_t count)
{
    struct serio *serio = to_serio_port(dev);
    struct psmouse_attribute *attr = to_psmouse_attr(devattr);
    struct psmouse *psmouse, *parent = NULL;
    int retval;

    retval = mutex_lock_interruptible(&psmouse_mutex);

    if (retval)
        goto out;

    psmouse = serio_get_drvdata(serio);

    if (attr->protect) {
        if (psmouse->state == PSMOUSE_IGNORE) {
            retval = -ENODEV;
            goto out_unlock;
        }

        if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
            parent = serio_get_drvdata(serio->parent);
            psmouse_deactivate(parent);
        }

        psmouse_deactivate(psmouse);
    }

    retval = attr->set(psmouse, attr->data, buf, count);

    if (attr->protect) {
        if (retval != -ENODEV)
            psmouse_activate(psmouse);

        if (parent)
            psmouse_activate(parent);
    }

out_unlock:
    mutex_unlock(&psmouse_mutex);
out:
    return retval;
}

/**
 * @brief 按偏移读取 psmouse 中的 uint32_t 属性（未编译）
 *
 * @details 位于 \#if 0 分支。把 offset 换算为 psmouse 内字段地址，按十进制
 *          输出该值。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] offset 字段相对 psmouse 的字节偏移
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t psmouse_show_int_attr(struct psmouse *psmouse, void *offset, char *buf)
{
    uint32_t *field = (uint32_t *)((char *)psmouse + (size_t)offset);

    return sprintf(buf, "%u\n", *field);
}

/**
 * @brief 按偏移写入 psmouse 中的 uint32_t 属性（未编译）
 *
 * @details 位于 \#if 0 分支。解析十进制无符号数并写入 offset 对应的字段。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] offset 字段相对 psmouse 的字节偏移
 * @param[in] buf 用户输入
 * @param[in] count 输入长度
 *
 * @return 成功返回 count，解析失败返回错误码
 */

static ssize_t psmouse_set_int_attr(struct psmouse *psmouse, void *offset, const char *buf, size_t count)
{
    uint32_t *field = (uint32_t *)((char *)psmouse + (size_t)offset);
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    *field = value;

    return count;
}

/**
 * @brief 输出当前协议名称（未编译）
 *
 * @details 位于 \#if 0 分支；按 psmouse->type 查表并输出协议 name。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] data 属性私有数据，未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t psmouse_attr_show_protocol(struct psmouse *psmouse, void *data, char *buf)
{
    return sprintf(buf, "%s\n", psmouse_protocol_by_type(psmouse->type)->name);
}

/**
 * @brief 运行时切换协议并重建输入设备（未编译）
 *
 * @details 位于 \#if 0 分支。按名称查找协议，类型相同直接返回。分配新输入
 *          设备后循环注销 serio 子端口（最多 4 次，超限返回 -EIO；注销后若
 *          驱动已被替换返回 -ENODEV；若其他线程已完成切换则返回 count）。
 *          直通子端口先调用父设备 pt_deactivate。保存旧设备与旧协议，调用
 *          旧协议 disconnect，状态置 IGNORE，替换设备并置 INITIALIZING，
 *          执行 psmouse_switch_protocol；失败时复位并回退到裸 PS/2。随后
 *          初始化并注册；注册失败则断开新协议、恢复旧设备与旧协议并返回
 *          错误。成功后注销旧设备并重新激活父设备。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] data 属性私有数据，未使用
 * @param[in] buf 用户输入（协议名称）
 * @param[in] count 输入长度
 *
 * @return 成功返回 count，失败返回负错误码
 */

static ssize_t psmouse_attr_set_protocol(struct psmouse *psmouse, void *data, const char *buf, size_t count)
{
    struct serio *serio = psmouse->ps2dev.serio;
    struct psmouse *parent = NULL;
    input_device_t *old_dev, *new_dev;
    const struct psmouse_protocol *proto, *old_proto;
    int error;
    int retry = 0;

    proto = psmouse_protocol_by_name(buf, count);

    if (!proto)
        return -EINVAL;

    if (psmouse->type == proto->type)
        return count;

    new_dev = input_allocate_device();

    if (!new_dev)
        return -ENOMEM;

    while (!list_empty(&serio->children)) {
        if (++retry > 3) {
            psmouse_warn(psmouse,
                         "failed to destroy children ports, protocol change aborted.\n");
            input_free_device(new_dev);
            return -EIO;
        }

        mutex_unlock(&psmouse_mutex);
        serio_unregister_child_port(serio);
        mutex_lock(&psmouse_mutex);

        if (serio->drv != &psmouse_drv) {
            input_free_device(new_dev);
            return -ENODEV;
        }

        if (psmouse->type == proto->type) {
            input_free_device(new_dev);
            return count; /* switched by other thread */
        }
    }

    if (serio->parent && serio->id.type == SERIO_PS_PSTHRU) {
        parent = serio_get_drvdata(serio->parent);

        if (parent->pt_deactivate)
            parent->pt_deactivate(parent);
    }

    old_dev = psmouse->dev;
    old_proto = psmouse_protocol_by_type(psmouse->type);

    if (psmouse->disconnect)
        psmouse->disconnect(psmouse);

    psmouse_set_state(psmouse, PSMOUSE_IGNORE);

    psmouse->dev = new_dev;
    psmouse_set_state(psmouse, PSMOUSE_INITIALIZING);

    if (psmouse_switch_protocol(psmouse, proto) < 0) {
        psmouse_reset(psmouse);
        /* default to PSMOUSE_PS2 */
        psmouse_switch_protocol(psmouse, &psmouse_protocols[0]);
    }

    psmouse_initialize(psmouse);
    psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);

    error = input_register_device(psmouse->dev);

    if (error) {
        if (psmouse->disconnect)
            psmouse->disconnect(psmouse);

        psmouse_set_state(psmouse, PSMOUSE_IGNORE);
        input_free_device(new_dev);
        psmouse->dev = old_dev;
        psmouse_set_state(psmouse, PSMOUSE_INITIALIZING);
        psmouse_switch_protocol(psmouse, old_proto);
        psmouse_initialize(psmouse);
        psmouse_set_state(psmouse, PSMOUSE_CMD_MODE);

        return error;
    }

    input_unregister_device(old_dev);

    if (parent && parent->pt_activate)
        parent->pt_activate(parent);

    return count;
}

/**
 * @brief 通过属性设置上报速率（未编译）
 *
 * @details 位于 \#if 0 分支。解析十进制数值后调用 psmouse->set_rate。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] data 属性私有数据，未使用
 * @param[in] buf 用户输入
 * @param[in] count 输入长度
 *
 * @return 成功返回 count，解析失败返回错误码
 */

static ssize_t psmouse_attr_set_rate(struct psmouse *psmouse, void *data, const char *buf, size_t count)
{
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    psmouse->set_rate(psmouse, value);
    return count;
}

/**
 * @brief 通过属性设置分辨率（未编译）
 *
 * @details 位于 \#if 0 分支。解析十进制数值后调用 psmouse->set_resolution。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] data 属性私有数据，未使用
 * @param[in] buf 用户输入
 * @param[in] count 输入长度
 *
 * @return 成功返回 count，解析失败返回错误码
 */

static ssize_t psmouse_attr_set_resolution(struct psmouse *psmouse, void *data, const char *buf, size_t count)
{
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    psmouse->set_resolution(psmouse, value);
    return count;
}

/**
 * @brief 设置允许探测的最高协议（未编译）
 *
 * @details 位于 \#if 0 分支。按名称查协议，要求该协议标记了 maxproto 才
 *          接受，然后把协议类型写入 kp->arg 指向的 uint32_t。
 *
 * @param[in] val 协议名称或别名
 * @param[in] kp 模块参数描述，arg 指向 psmouse_max_proto
 *
 * @return 0 表示成功，-EINVAL 表示名称为空、未找到或不允许作为上限
 */

static int psmouse_set_maxproto(const char *val, const struct kernel_param *kp)
{
    const struct psmouse_protocol *proto;

    if (!val)
        return -EINVAL;

    proto = psmouse_protocol_by_name(val, strlen(val));

    if (!proto || !proto->maxproto)
        return -EINVAL;

    *((uint32_t *)kp->arg) = proto->type;

    return 0;
}

/**
 * @brief 输出当前最高协议名称（未编译）
 *
 * @details 位于 \#if 0 分支。读取 kp->arg 指向的类型并查表输出协议 name。
 *
 * @param[out] buffer 输出缓冲区
 * @param[in] kp 模块参数描述
 *
 * @return 写入的字符数
 */

static int psmouse_get_maxproto(char *buffer, const struct kernel_param *kp)
{
    int type = *((uint32_t *)kp->arg);

    return sprintf(buffer, "%s", psmouse_protocol_by_type(type)->name);
}
#endif

/**
 * @brief 模块初始化：初始化子驱动、创建工作队列并注册 serio 驱动
 *
 * @details 依次调用 lifebook_module_init、synaptics_module_init 与
 *          hgpk_module_init，然后创建单线程工作队列 "kpsmoused"。创建失败
 *          返回 -ENOMEM；注册 psmouse_drv 失败时销毁工作队列。
 *
 * @return 0 表示成功，负值表示失败
 */

static int __init psmouse_init(void)
{
    int err;

    lifebook_module_init();
    synaptics_module_init();
    hgpk_module_init();

    kpsmoused_wq = create_singlethread_workqueue("kpsmoused");

    if (!kpsmoused_wq) {
        pr_err("failed to create kpsmoused workqueue\n");
        return -ENOMEM;
    }

    err = serio_register_driver(&psmouse_drv);

    if (err) {
        destroy_workqueue(kpsmoused_wq);
    }

    return err;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit psmouse_exit(void)
{
    serio_unregister_driver(&psmouse_drv);
    destroy_workqueue(kpsmoused_wq);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
