/**
 * Copyright (c) 2016 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file mailbox.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Common code for Mailbox controllers and users.
 *
 * The source has been largely adapted from Linux
 * drivers/mailbox/mailbox.c
 *
 * Mailbox: Common code for Mailbox controllers and users
 *
 * Copyright (C) 2013-2014 Linaro Ltd.
 * Author: Jassi Brar <jassisinghbrar@gmail.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mailbox_client.h>
#include <drv/mailbox_controller.h>
#include <libs/bitops.h>
#include <libs/list.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>

#include "mailbox.h"

#define MODULE_DESC      "Mailbox Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (0)
#define MODULE_INIT      NULL
#define MODULE_EXIT      NULL

static LIST_HEAD(mbox_cons);
static DEFINE_MUTEX(con_mutex);

/**
 * @brief 把待发消息放入通道的环形缓冲区
 *
 * @details 在自旋锁保护下检查 msg_count 是否已达 MBOX_TX_QUEUE_LEN；未满时
 *          把消息存到 msg_free 指向的空位，递增已用计数并前移写指针（到尾部
 *          回绕到 0）。
 *
 * @param[in] chan 目标邮箱通道
 * @param[in] mssg 客户端消息指针，由调用者保证在发送完成前有效
 *
 * @return 成功返回消息所在的缓冲区下标（非负）；队列已满返回 VMM_ERR_NOSPC
 */

static int add_to_rbuf(struct mbox_chan *chan, void *mssg)
{
    int         idx;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&chan->lock, flags);

    /* See if there is any space left */
    if (chan->msg_count == MBOX_TX_QUEUE_LEN) {
        vmm_spin_unlock_irq_restore(&chan->lock, flags);
        return VMM_ERR_NOSPC;
    }

    idx                 = chan->msg_free;
    chan->msg_data[idx] = mssg;
    chan->msg_count++;

    if (idx == MBOX_TX_QUEUE_LEN - 1) {
        chan->msg_free = 0;
    } else {
        chan->msg_free++;
    }

    vmm_spin_unlock_irq_restore(&chan->lock, flags);

    return idx;
}

static void txdone_hrtimer(vmm_timer_event_t *hrtimer);

/**
 * @brief 尝试把环形缓冲区中最老的一条消息交给控制器发送
 *
 * @details 在自旋锁保护下，若队列为空或已有在途请求则直接返回；否则由
 *          msg_free 与 msg_count 反推出最老消息的下标，先调用客户端的
 *          tx_prepare（若有），再调用控制器的 send_data。发送成功后把消息记为
 *          active_req 并减少待发计数。解锁后若发送成功且通道使用轮询方式判断
 *          完成，则立即停表并直接调用一次 txdone_hrtimer() 以尽早开始轮询。
 *
 * @param[in] chan 目标邮箱通道
 */

static void msg_submit(struct mbox_chan *chan)
{
    unsigned    count, idx;
    irq_flags_t flags;
    void       *data;
    int         err = VMM_ERR_BUSY;

    vmm_spin_lock_irq_save(&chan->lock, flags);

    if (!chan->msg_count || chan->active_req) {
        goto exit;
    }

    count = chan->msg_count;
    idx   = chan->msg_free;

    if (idx >= count) {
        idx -= count;
    } else {
        idx += MBOX_TX_QUEUE_LEN - count;
    }

    data = chan->msg_data[idx];

    if (chan->cl->tx_prepare) {
        chan->cl->tx_prepare(chan->cl, data);
    }

    /* Try to submit a message to the MBOX controller */
    err = chan->mbox->ops->send_data(chan, data);

    if (!err) {
        chan->active_req = data;
        chan->msg_count--;
    }

exit:
    vmm_spin_unlock_irq_restore(&chan->lock, flags);

    if (!err && (chan->txdone_method & TXDONE_BY_POLL)) {
        /* kick start the timer immediately to avoid delays */
        vmm_timer_event_stop(&chan->mbox->poll_hrt);
        txdone_hrtimer(&chan->mbox->poll_hrt);
    }
}

/**
 * @brief 推进一次发送状态机
 *
 * @details 在自旋锁保护下取出并清空 active_req，然后提交下一条消息；若之前
 *          确有在途消息且客户端注册了 tx_done，则以状态 r 通知客户端；阻塞
 *          模式下还要触发 tx_complete 唤醒等待者。
 *
 * @param[in] chan 邮箱通道
 * @param[in] r 上一次发送的结果，0 表示成功，负数表示错误
 */

static void tx_tick(struct mbox_chan *chan, int r)
{
    irq_flags_t flags;
    void       *mssg;

    vmm_spin_lock_irq_save(&chan->lock, flags);
    mssg             = chan->active_req;
    chan->active_req = NULL;
    vmm_spin_unlock_irq_restore(&chan->lock, flags);

    /* Submit next message */
    msg_submit(chan);

    /* Notify the client */
    if (mssg && chan->cl->tx_done) {
        chan->cl->tx_done(chan->cl, mssg, r);
    }

    if (chan->cl->tx_block) {
        vmm_completion_complete(&chan->tx_complete);
    }
}

/**
 * @brief 轮询式发送完成检测的定时器回调
 *
 * @details 遍历控制器的所有通道，对存在在途请求且已绑定客户端的通道调用
 *          last_tx_done：已完成则调用 tx_tick() 推进状态机，未完成则记下需要
 *          重排；只要有一个通道未完成，就按 txpoll_period 毫秒重新启动定时器。
 *
 * @param[in] hrtimer 控制器的 poll_hrt 定时器事件，用于反查 mbox_controller
 */

static void txdone_hrtimer(vmm_timer_event_t *hrtimer)
{
    struct mbox_controller *mbox = container_of(hrtimer, struct mbox_controller, poll_hrt);
    bool                    txdone, resched = false;
    int                     i;

    for (i = 0; i < mbox->num_chans; i++) {
        struct mbox_chan *chan = &mbox->chans[i];

        if (chan->active_req && chan->cl) {
            txdone = chan->mbox->ops->last_tx_done(chan);

            if (txdone) {
                tx_tick(chan, 0);
            } else {
                resched = true;
            }
        }
    }

    if (resched) {
        vmm_timer_event_start(hrtimer, (uint64_t)mbox->txpoll_period * 1000000ULL);
    }
}

/**
 * @brief 控制器向框架上报收到的数据
 *
 * @details 框架不做接收缓冲，直接把消息转交给客户端注册的 rx_callback（若
 *          有）；控制器应在该调用返回后才对硬件应答接收。
 *
 * @param[in] chan 收到数据的邮箱通道，必须已绑定客户端
 * @param[in] mssg 控制器给出的消息指针
 *
 * @note 只能在通道 startup 之后、shutdown 之前调用，实现未检查 chan->cl
 *       是否为空。
 */
void mbox_chan_received_data(struct mbox_chan *chan, void *mssg)
{
    /* No buffering the received data */
    if (chan->cl->rx_callback) {
        chan->cl->rx_callback(chan->cl, mssg);
    }
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_chan_received_data);

/**
 * @brief 控制器上报发送完成
 *
 * @details 仅当通道的完成方式包含 TXDONE_BY_IRQ 时才调用 tx_tick() 推进状态
 *          机，否则打印错误并返回。
 *
 * @param[in] chan 完成发送的邮箱通道
 * @param[in] r 发送结果，0 表示成功，负数表示错误
 */
void mbox_chan_txdone(struct mbox_chan *chan, int r)
{
    if (unlikely(!(chan->txdone_method & TXDONE_BY_IRQ))) {
        vmm_lerror(chan->mbox->dev->name, "Controller can't run the TX ticker\n");
        return;
    }

    tx_tick(chan, r);
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_chan_txdone);

/**
 * @brief 客户端上报发送完成
 *
 * @details 供无法感知 TX-Done 的控制器使用：仅当通道的完成方式包含
 *          TXDONE_BY_ACK 时才调用 tx_tick() 推进状态机，否则打印错误并返回。
 *
 * @param[in] chan 客户端使用的邮箱通道
 * @param[in] r 发送结果，0 表示成功，负数表示错误
 */
void mbox_client_txdone(struct mbox_chan *chan, int r)
{
    if (unlikely(!(chan->txdone_method & TXDONE_BY_ACK))) {
        vmm_lerror(chan->mbox->dev->name, "Client can't run the TX ticker\n");
        return;
    }

    tx_tick(chan, r);
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_client_txdone);

/**
 * @brief 客户端主动探测控制器是否还有待上报数据
 *
 * @details 若控制器实现了 peek_data 操作则调用它；数据仍通过
 *          mbox_chan_received_data() 交付。该函数可能在原子上下文调用。
 *
 * @param[in] chan 客户端使用的邮箱通道
 *
 * @return true 表示控制器还有数据将随后推送；false 表示无数据或控制器未实现
 *         该操作
 */
bool mbox_client_peek_data(struct mbox_chan *chan)
{
    if (chan->mbox->ops->peek_data) {
        return chan->mbox->ops->peek_data(chan);
    }

    return FALSE;
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_client_peek_data);

/**
 * @brief 客户端提交一条待发送消息
 *
 * @details 校验通道与客户端后把消息放入环形缓冲区并尝试立即发送。若客户端
 *          处于阻塞模式且已有在途请求，则等待 tx_complete：tx_tout 非 0 时按其
 *          毫秒数等待，为 0 时按约 1 小时等待。
 *
 * @param[in] chan 客户端已申请的邮箱通道
 * @param[in] mssg 消息指针，必须在 tx_done 回调前保持有效
 *
 * @return 非阻塞模式下返回消息入队得到的令牌（缓冲区下标，非负）；参数非法
 *         返回 VMM_ERR_INVALID；队列满返回 VMM_ERR_NOSPC
 *
 * @note 等待结果判断写反了：vmm_completion_wait_timeout() 成功时返回 VMM_OK
 *       （0），超时返回 VMM_ERR_TIMEDOUT，而代码在返回 0 时把结果置为
 *       VMM_ERR_IO 并额外调用一次 tx_tick()，导致阻塞发送成功也报错、超时反而
 *       返回成功；属代码现状，本批仅登记不改。
 */
int mbox_send_message(struct mbox_chan *chan, void *mssg)
{
    int t;

    if (!chan || !chan->cl) {
        return VMM_ERR_INVALID;
    }

    t = add_to_rbuf(chan, mssg);

    if (t < 0) {
        vmm_lerror(chan->mbox->dev->name, "Try increasing MBOX_TX_QUEUE_LEN\n");
        return t;
    }

    msg_submit(chan);

    if (chan->cl->tx_block && chan->active_req) {
        uint64_t wait;
        int      ret;

        if (!chan->cl->tx_tout) { /* wait forever */
            wait = 3600000000000ULL;
        } else {
            wait = (uint64_t)chan->cl->tx_tout * 1000000ULL;
        }

        ret = vmm_completion_wait_timeout(&chan->tx_complete, &wait);

        if (ret == 0) {
            t = VMM_ERR_IO;
            tx_tick(chan, VMM_ERR_IO);
        }
    }

    return t;
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_send_message);

/**
 * @brief 客户端申请一条邮箱通道
 *
 * @details 解析 mboxes 属性的第 index 项，按节点匹配已注册控制器并调用其
 *          of_xlate 取得通道；释放节点引用后检查通道是否已被占用，随后在自旋
 *          锁保护下复位通道的发送队列状态、绑定客户端并初始化完成量；若客户端
 *          声明自己会上报 TX-Done，则给轮询方式补充 ACK 方式；最后调用控制器
 *          startup，失败时释放通道并返回错误。
 *
 * @param[in] cl 申请通道的客户端
 * @param[in] index mboxes 属性中的条目下标
 *
 * @return 成功返回独占使用的通道指针；失败返回 ERR_PTR（VMM_ERR_NODEV 表示
 *         无设备节点或解析失败，VMM_ERR_PROBE_DEFER 表示控制器未就绪，
 *         VMM_ERR_BUSY 表示通道已被占用，其他为 startup 的错误码）
 */
struct mbox_chan *mbox_request_channel(struct mbox_client *cl, int index)
{
    vmm_device_t                       *dev = cl->dev;
    struct mbox_controller             *mbox;
    struct vmm_device_tree_phandle_args spec;
    struct mbox_chan                   *chan;
    irq_flags_t                         flags;
    int                                 ret;

    if (!dev || !dev->of_node) {
        vmm_printf("%s: No owner device node\n", __func__);
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    }

    vmm_mutex_lock(&con_mutex);

    if (vmm_device_tree_parse_phandle_with_args(dev->of_node, "mboxes", "#mbox-cells", index, &spec)) {
        vmm_lerror(dev->name, "%s: can't parse \"mboxes\" property\n", __func__);
        vmm_mutex_unlock(&con_mutex);
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    }

    chan = VMM_ERR_RR_PTR(VMM_ERR_PROBE_DEFER);

    list_for_each_entry(mbox, &mbox_cons, node) if (mbox->dev->of_node == spec.np)
    {
        chan = mbox->of_xlate(mbox, &spec);
        break;
    }

    vmm_device_tree_dref_node(spec.np);

    if (VMM_IS_ERR(chan)) {
        vmm_mutex_unlock(&con_mutex);
        return chan;
    }

    if (chan->cl) {
        vmm_lerror(dev->name, "%s: mailbox not free\n", __func__);
        vmm_mutex_unlock(&con_mutex);
        return VMM_ERR_RR_PTR(VMM_ERR_BUSY);
    }

    vmm_spin_lock_irq_save(&chan->lock, flags);
    chan->msg_free   = 0;
    chan->msg_count  = 0;
    chan->active_req = NULL;
    chan->cl         = cl;
    INIT_COMPLETION(&chan->tx_complete);

    if (chan->txdone_method == TXDONE_BY_POLL && cl->knows_txdone) {
        chan->txdone_method |= TXDONE_BY_ACK;
    }

    vmm_spin_unlock_irq_restore(&chan->lock, flags);

    ret = chan->mbox->ops->startup(chan);

    if (ret) {
        vmm_lerror(dev->name, "Unable to startup the chan (%d)\n", ret);
        mbox_free_channel(chan);
        chan = VMM_ERR_RR_PTR(ret);
    }

    vmm_mutex_unlock(&con_mutex);
    return chan;
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_request_channel);

/**
 * @brief 客户端按名称申请邮箱通道
 *
 * @details 要求设备节点存在 mbox-names 属性，遍历其中字符串，用 name 做前缀
 *          比较得到下标后转调 mbox_request_channel()；名称不存在时下标会越过
 *          末尾，由解析失败路径返回错误。
 *
 * @param[in] cl 申请通道的客户端
 * @param[in] name mbox-names 中的通道名
 *
 * @return 成功返回通道指针；失败返回 ERR_PTR（含义同 mbox_request_channel，
 *         缺少设备节点或 mbox-names 时返回 VMM_ERR_INVALID）
 */

struct mbox_chan *mbox_request_channel_byname(struct mbox_client *cl, const char *name)
{
    vmm_device_tree_node_t      *np = cl->dev->of_node;
    struct vmm_device_tree_attr *attr;
    const char                  *mbox_name;
    int                          index = 0;

    if (!np) {
        vmm_lerror(cl->dev->name, "%s() currently only supports DT\n", __func__);
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    if (!vmm_device_tree_attrval(np, "mbox-names")) {
        vmm_lerror(cl->dev->name, "%s() requires an \"mbox-names\" attribute\n", __func__);
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    vmm_device_tree_for_each_string(np, "mbox-names", attr, mbox_name)
    {
        if (!strncmp(name, mbox_name, strlen(name))) {
            break;
        }

        index++;
    }

    return mbox_request_channel(cl, index);
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_request_channel_byname);

/**
 * @brief 客户端释放邮箱通道
 *
 * @details 调用控制器 shutdown 关闭通道，然后在自旋锁保护下清空客户端绑定与
 *          在途请求；若完成方式因 knows_txdone 被扩展为 POLL|ACK，则回退为
 *          仅 POLL。已排队但未发送的请求被直接丢弃，不回调客户端。
 *
 * @param[in] chan 待释放的通道；为 NULL 或未绑定客户端时直接返回
 */
void mbox_free_channel(struct mbox_chan *chan)
{
    irq_flags_t flags;

    if (!chan || !chan->cl) {
        return;
    }

    chan->mbox->ops->shutdown(chan);

    /* The queued TX requests are simply aborted, no callbacks are made */
    vmm_spin_lock_irq_save(&chan->lock, flags);
    chan->cl         = NULL;
    chan->active_req = NULL;

    if (chan->txdone_method == (TXDONE_BY_POLL | TXDONE_BY_ACK)) {
        chan->txdone_method = TXDONE_BY_POLL;
    }

    vmm_spin_unlock_irq_restore(&chan->lock, flags);
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_free_channel);

/**
 * @brief 默认的设备树通道译码
 *
 * @details 直接把 phandle 的第 0 个参数当作通道下标，越界时返回错误。
 *
 * @param[in] mbox 邮箱控制器
 * @param[in] sp 设备树中解析出的 phandle 参数
 *
 * @return 成功返回对应通道指针；下标不小于通道数时返回 ERR_PTR(VMM_ERR_INVALID)
 */

static struct mbox_chan *of_mbox_index_xlate(struct mbox_controller *mbox, const struct vmm_device_tree_phandle_args *sp)
{
    int ind = sp->args[0];

    if (ind >= mbox->num_chans) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    return &mbox->chans[ind];
}

/**
 * @brief 注册邮箱控制器
 *
 * @details 校验控制器、设备、操作集与通道数；按 txdone_irq、txdone_poll 的
 *          优先级确定通道的发送完成方式，轮询方式下初始化 poll_hrt 定时器；
 *          逐个初始化通道的绑定、所属控制器、完成方式与自旋锁；未提供
 *          of_xlate 时使用默认的 of_mbox_index_xlate；最后在互斥锁保护下把
 *          控制器加入全局链表。
 *
 * @param[in] mbox 控制器，chans 数组须已分配
 *
 * @return 0 表示注册成功；VMM_ERR_INVALID 表示参数不完整
 */
int mbox_controller_register(struct mbox_controller *mbox)
{
    int i, txdone;

    /* Sanity check */
    if (!mbox || !mbox->dev || !mbox->ops || !mbox->num_chans) {
        return VMM_ERR_INVALID;
    }

    if (mbox->txdone_irq) {
        txdone = TXDONE_BY_IRQ;
    } else if (mbox->txdone_poll) {
        txdone = TXDONE_BY_POLL;
    } else { /* It has to be ACK then */
        txdone = TXDONE_BY_ACK;
    }

    if (txdone == TXDONE_BY_POLL) {
        INIT_TIMER_EVENT(&mbox->poll_hrt, txdone_hrtimer, NULL);
    }

    for (i = 0; i < mbox->num_chans; i++) {
        struct mbox_chan *chan = &mbox->chans[i];

        chan->cl               = NULL;
        chan->mbox             = mbox;
        chan->txdone_method    = txdone;
        INIT_SPIN_LOCK(&chan->lock);
    }

    if (!mbox->of_xlate) {
        mbox->of_xlate = of_mbox_index_xlate;
    }

    vmm_mutex_lock(&con_mutex);
    list_add_tail(&mbox->node, &mbox_cons);
    vmm_mutex_unlock(&con_mutex);

    return 0;
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_controller_register);

/**
 * @brief 注销邮箱控制器
 *
 * @details 在互斥锁保护下把控制器从全局链表摘除，释放其所有通道，并在使用
 *          轮询方式时停止 poll_hrt 定时器。
 *
 * @param[in] mbox 待注销的控制器，为 NULL 时直接返回
 */
void mbox_controller_unregister(struct mbox_controller *mbox)
{
    int i;

    if (!mbox) {
        return;
    }

    vmm_mutex_lock(&con_mutex);

    list_del(&mbox->node);

    for (i = 0; i < mbox->num_chans; i++) {
        mbox_free_channel(&mbox->chans[i]);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (mbox->txdone_poll) {
        vmm_timer_event_stop(&mbox->poll_hrt);
    }

    vmm_mutex_unlock(&con_mutex);
}

VMM_ERR_XPORT_SYMBOL_GPL(mbox_controller_unregister);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
