/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file serio.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Serio 抽象层的传输核心实现
 *
 * @details 本文件实现 Xvisor 里 Linux 风格的 serio（串行 IO）子系统传输层：
 *          向上为 PS/2 一类的键盘、鼠标驱动（i8042、ambakmi、libps2）提供统一的
 *          "端口 + 驱动"模型，向下复用 core 层设备驱动框架的 device/driver/bus
 *          对象完成匹配与绑定。具体承担：
 *          1) serio 总线（serio_bus）的注册与注销，由模块初始化/退出函数
 *             serio_init、serio_exit 调用；
 *          2) 端口生命周期：serio_init_port 准备设备对象，serio_add_port 把端口
 *             链入全局链表、调用 start 回调并注册到设备核心，注册动作经事件队列
 *             异步完成；serio_destroy_port 则完成注销并把端口从系统中移除；
 *          3) 驱动生命周期：__serio_register_driver 先把驱动挂上总线、再按绑定模式
 *             投递 SERIO_ATTACH_DRIVER 事件；serio_unregister_driver 同步遍历
 *             serio_list 解绑所有绑定到该驱动的端口后注销驱动；
 *          4) 匹配与绑定：serio_bus_match 用 id_table 的 type、proto、id、extra
 *             四元组比对端口标识（SERIO_ANY 作通配值），总线的 probe、remove、
 *             shutdown 分别转入驱动的 connect、disconnect、cleanup 回调；
 *          5) 事件队列与派发：五类 serio_event_type 事件在 serio_event_lock 保护的
 *             serio_event_list 上排队，由工作项 serio_event_work 在工作队列上下文中
 *             持 serio_mutex 串行执行 serio_handle_event，并丢弃同一目标的连续
 *             重复事件；
 *          6) 端口树的维护：端口可级联（parent、children、depth 字段），
 *             serio_reconnect_subtree 以前序深度优先重连整棵树，
 *             serio_disconnect_port 自叶向根解绑并销毁子端口，rescan 走
 *             "先断开、再重新查找驱动"的路径。
 *          Linux 专有的 sysfs 属性接口（description、modalias、drvctl、bind_mode
 *          以及 id 属性组）在裸机环境下整体位于 `#if 0` 中，仅作参考代码保留、
 *          不参与编译；同理，模块引用计数相关的 THIS_MODULE、try_module_get、
 *          module_put、__module_get 在本仓库均为空宏或恒真宏，本文件的模块保活
 *          逻辑实际不生效（详见各函数的注意事项注释）。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/serio/serio.c
 *
 *  Copyright (c) 1999-2004 Vojtech Pavlik
 *  Copyright (c) 2004 Dmitry Torokhov
 *  Copyright (c) 2003 Daniele Bellucci
 *
 * The original code is licensed under the GPL.
 */

#include <linux/errno.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

/** @name 模块声明宏（供文件末尾的 VMM_DECLARE_MODULE 使用）
 * @{
 */
#define MODULE_DESC      "Serial IO Framework" /**< 模块描述文本 */
#define MODULE_AUTHOR    "Anup Patel" /**< 模块作者 */
#define MODULE_LICENSE   "GPL" /**< 许可证 */
#define MODULE_IPRIORITY SERIO_IPRIORITY /**< 模块初始化优先级 */
#define MODULE_INIT      serio_init /**< 模块初始化入口 */
#define MODULE_EXIT      serio_exit /**< 模块退出入口 */
/**@}*/

/*
 * serio_mutex 保护整个 serio 子系统：每次注册或注销 serio 端口、serio 驱动，
 * 以及在工作队列上下文中处理事件时都必须持有它。
 */
static DEFINE_MUTEX(serio_mutex);

static LIST_HEAD(serio_list);

static struct bus_type serio_bus;

static void serio_add_port(struct serio *serio);
static int  serio_reconnect_port(struct serio *serio);
static void serio_disconnect_port(struct serio *serio);
static void serio_reconnect_subtree(struct serio *serio);
static void serio_attach_driver(struct serio_driver *drv);

/**
 * @brief 调用驱动的 connect 回调把驱动接到 serio 端口上
 *
 * @details 这是"端口到驱动"三组映射之一（connect、reconnect、disconnect）。
 *          执行流程：持 serio->drv_mutex（用于把 drv->connect 与属性侧的
 *          cleanup 等操作互相串行化），调用 drv->connect(serio, drv)，随后释放锁
 *          并原样返回驱动回调的结果。本函数自身不检查 drv 或 drv->connect 是否为
 *          空指针，调用方必须保证二者有效。
 *
 * @param[in] serio 待绑定的 serio 端口
 * @param[in] drv   待接入的 serio 驱动，其 connect 回调提供实际绑定逻辑
 * @return drv->connect 回调的返回值：0 表示绑定成功，非 0 为驱动侧给出的错误码
 */
static int serio_connect_driver(struct serio *serio, struct serio_driver *drv)
{
    int retval;

    mutex_lock(&serio->drv_mutex);
    retval = drv->connect(serio, drv);
    mutex_unlock(&serio->drv_mutex);

    return retval;
}

/**
 * @brief 请求当前已绑定的驱动重新初始化其挂在端口上的设备
 *
 * @details 持 serio->drv_mutex 后判断：仅当 serio->drv 非空且该驱动提供了
 *          reconnect 回调时才真正调用，并以其返回值作为结果；否则保持初值 -1
 *          返回。调用方 serio_reconnect_port 把"非 0"一律视为重连失败，从而退化为
 *          一次完整的 rescan，因此"没有驱动"与"驱动重连失败"在这里语义相同。
 *
 * @param[in] serio 需要重连的 serio 端口，实际重连逻辑取自 serio->drv
 * @return 驱动 reconnect 回调的返回值；端口未绑定驱动或驱动未实现该回调时返回 -1
 */
static int serio_reconnect_driver(struct serio *serio)
{
    int retval = -1;

    mutex_lock(&serio->drv_mutex);

    if (serio->drv && serio->drv->reconnect) {
        retval = serio->drv->reconnect(serio);
    }

    mutex_unlock(&serio->drv_mutex);

    return retval;
}

/**
 * @brief 调用驱动的 disconnect 回调解除驱动与端口的绑定
 *
 * @details 持 serio->drv_mutex 后，只要 serio->drv 非空就调用 serio->drv->disconnect
 *          并返回（该回调本身无返回值）。与 connect 一样，本函数只检查驱动指针，
 *          不检查 disconnect 回调是否为空。
 *
 * @note 本仓库实现里 disconnect 无判空即被解引用，与 connect、reconnect 的写法
 *       不对称；若注册的 serio 驱动没实现 disconnect，一旦走到这里就会崩溃。
 *       仓库内仅有的两个 serio 驱动 atkbd 与 psmouse 都提供了该回调，故当前
 *       不构成故障。属代码现状，本批仅登记不改。
 *
 * @param[in] serio 待解除驱动绑定的端口，实际解绑逻辑取自其 drv 字段
 */
static void serio_disconnect_driver(struct serio *serio)
{
    mutex_lock(&serio->drv_mutex);

    if (serio->drv) {
        serio->drv->disconnect(serio);
    }

    mutex_unlock(&serio->drv_mutex);
}

/**
 * @brief 用驱动的 id_table 匹配一个 serio 端口的标识
 *
 * @details 逐条扫描 ids 指向的表项，直到遇到 type 与 proto 同时为 0 的终止项为止。
 *          每个表项按 type、proto、extra、id 四个字段依次比对，任一字段等于
 *          SERIO_ANY（0xff）即视为通配、不参与比较；四项全部吻合则立即返回匹配成功。
 *          表走完仍未命中则返回不匹配。注意终止条件只看 type 和 proto，
 *          仅 extra 或 id 为 0 的表项不会被当成表尾。
 *
 * @param[in] ids   驱动的支持设备表首项，以 type、proto 均为 0 的项结尾
 * @param[in] serio 待匹配的 serio 端口，其 id 字段承载端口自报的标识
 * @return 匹配成功返回 1，遍历完 id 表仍无匹配项返回 0
 */
static int serio_match_port(const struct serio_device_id *ids, struct serio *serio)
{
    while (ids->type || ids->proto) {
        if ((ids->type == SERIO_ANY || ids->type == serio->id.type) && (ids->proto == SERIO_ANY || ids->proto == serio->id.proto) &&
            (ids->extra == SERIO_ANY || ids->extra == serio->id.extra) && (ids->id == SERIO_ANY || ids->id == serio->id.id)) {
            return 1;
        }

        ids++;
    }

    return 0;
}

/*
 * Serio 与设备核心之间的基本映射
 */

#if 0
/**
 * @brief 按指定驱动手工绑定一个 serio 端口（本函数位于 `#if 0` 内，未参与编译）
 *
 * @details 上游用于 drvctl 属性写"驱动名"的手工绑定路径：先用 serio_match_port
 *          校验 id_table，匹配则把 dev.driver 指向该驱动并调用 serio_connect_driver
 *          执行 connect；connect 失败则清空 dev.driver 返回 -ENODEV。随后调用
 *          device_bind_driver 完成设备核心的绑定动作，失败时打印告警、
 *          调用 serio_disconnect_driver 回滚、清空 dev.driver 并透传错误码；
 *          全部成功或 id_table 不匹配时返回 0。
 * @note 本函数在 `#if 0` 中被整体屏蔽，仓库内也无其它调用者（drvctl 相关的 sysfs
 *       接口同样被屏蔽）。此外本仓的 device_bind_driver 宏与 device_attach 指向
 *       同一实现 vmm_device_driver_attach_device，并不具备上游"仅建立指针关联"的
 *       语义。属代码现状，本批仅登记不改。
 *
 * @param[in] serio 待手工绑定的 serio 端口
 * @param[in] drv   指定要绑上的 serio 驱动
 * @return 0 表示成功或 id 表不匹配（无需绑定）；-ENODEV 表示 connect 失败；
 *         其它负值为设备绑定环节的返回值
 */
static int serio_bind_driver(struct serio *serio, struct serio_driver *drv)
{
    int error;

    if (serio_match_port(drv->id_table, serio)) {

        serio->dev.driver = &drv->driver;

        if (serio_connect_driver(serio, drv)) {
            serio->dev.driver = NULL;
            return -ENODEV;
        }

        error = device_bind_driver(&serio->dev);

        if (error) {
            dev_warn(&serio->dev,
                     "device_bind_driver() failed for %s (%s) and %s, error: %d\n",
                     serio->phys, serio->name,
                     drv->description, error);
            serio_disconnect_driver(serio);
            serio->dev.driver = NULL;
            return error;
        }
    }

    return 0;
}
#endif

/**
 * @brief 让设备核心为一个 serio 端口重新寻找并绑定合适的驱动
 *
 * @details 直接把端口的设备对象交给 device_attach（本仓实现
 *          vmm_device_driver_attach_device）：它在该端口所属总线上持总线锁，
 *          依次对总线上每个驱动执行总线 match 回调（即 serio_bus_match），
 *          命中则调用总线 probe（serio_driver_probe）完成 connect。
 *          返回值小于 0 时以 dev_warn 打印端口 phys 与 name。
 * @note device_attach 只有在"设备未注册"或"设备无所属总线"时才返回失败，
 *       总线上没有任何驱动匹配也返回 0，因此本函数无法据此判断端口是否真的
 *       绑定到了某个驱动。属代码现状，本批仅登记不改。
 *
 * @param[in] serio 需要重新匹配驱动的端口
 */
static void serio_find_driver(struct serio *serio)
{
    int error;

    error = device_attach(&serio->dev);

    if (error < 0) {
        dev_warn(&serio->dev, "device_attach() failed for %s (%s), error: %d\n", serio->phys, serio->name, error);
    }
}

/*
 * Serio 事件处理。
 */

/** @brief serio 子系统内部投递给工作队列的异步事件类型 */
enum serio_event_type {
    SERIO_RESCAN_PORT,        /**< 重新扫描该端口：先断开再重新查找驱动 */
    SERIO_RECONNECT_PORT,     /**< 重连单个端口 */
    SERIO_RECONNECT_SUBTREE,  /**< 以该端口为根重连整棵端口树 */
    SERIO_REGISTER_PORT,      /**< 完成一个端口的注册（异步注册的唯一途径） */
    SERIO_ATTACH_DRIVER,      /**< 让新注册的驱动去匹配总线上空闲端口 */
};

/** @brief 排在 serio_event_list 上的一次异步事件 */
struct serio_event {
    enum serio_event_type type;   /**< 事件类型，决定 serio_handle_event 的分支 */
    void                 *object; /**< 事件目标：serio 端口或 serio 驱动指针 */
    list_head_t           node;   /**< 链表节点，挂接在 serio_event_list 上 */
};

static DEFINE_SPINLOCK(serio_event_lock); /* 保护 serio_event_list 链表 */
static LIST_HEAD(serio_event_list);

/**
 * @brief 从事件链表头部摘取一个待处理的 serio 事件
 *
 * @details 在 spin_lock_irq_save 保护的临界区里检查 serio_event_list：链表非空时
 *          取第一个表项（最早入队者，因为新事件一律 list_add_tail），用
 *          list_del_init 把它摘下并返回；链表为空则返回 NULL。
 *          摘取动作不释放内存，事件对象的归属权转移给调用者。
 *
 * @return 摘到的事件指针；队列为空时返回 NULL
 */
static struct serio_event *serio_get_event(void)
{
    struct serio_event *event = NULL;
    irq_flags_t         flags;

    spin_lock_irq_save(&serio_event_lock, flags);

    if (!list_empty(&serio_event_list)) {
        event = list_first_entry(&serio_event_list, struct serio_event, node);
        list_del_init(&event->node);
    }

    spin_unlock_irq_restore(&serio_event_lock, flags);
    return event;
}

/**
 * @brief 释放一个已从链表摘下的 serio 事件所占用的内存
 *
 * @details 先调用 module_put 放回投递该事件时取得的模块引用，再 kfree 事件本体。
 *          本仓库的 module_put 是定义在 linux/module.h 里的空宏（宏体为空，
 *          实参不参与展开），因此第一行实际不产生任何代码，只剩下 kfree。
 *
 * @param[in] event 已摘出链表、不再被任何地方引用的事件对象
 * @note 事件结构体 serio_event 并没有 owner 成员，serio_queue_event 里对
 *       event->owner 的赋值也位于 `#if 0` 中，所以"模块引用随事件走"的机制在本实现
 *       里并不存在；本仓库的驱动常驻镜像、不会被卸载，故不构成实际故障。
 *       属代码现状，本批仅登记不改。
 */
static void serio_free_event(struct serio_event *event)
{
    module_put(event->owner);
    kfree(event);
}

/**
 * @brief 清除事件链表上针对同一目标的连续同类型重复事件
 *
 * @details 在 spin_lock_irq_save 临界区里从链表头（最早入队者）向后安全遍历，
 *          对每个 object 相同的表项：
 *          - 类型与 type 不同：立即 break 结束整个遍历，因为只应抑制"紧挨着投递的
 *            同类事件"，类型不同说明中间夹了别的动作，必须保留事件顺序；
 *          - 类型相同：list_del_init 摘除并调用 serio_free_event 释放。
 *          object 不同的表项直接跳过，因此一次调用可能跨越多个目标。
 *          由 serio_handle_event 在处理完一个事件后调用，用于合并驱动连续触发的
 *          相同动作（例如同一端口连续多次 rescan）。
 * @note 与上游不同，本实现自始至终持有 serio_event_lock 且中断关闭，kfree 也在
 *       这段临界区内完成（上游会在释放单个事件前先放开锁）。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] object 需要去重的事件目标（serio 端口或 serio 驱动指针）
 * @param[in] type   只抑制与该类型相同的事件
 */
static void serio_remove_duplicate_events(void *object, enum serio_event_type type)
{
    struct serio_event *e, *next;
    irq_flags_t         flags;

    spin_lock_irq_save(&serio_event_lock, flags);

    list_for_each_entry_safe(e, next, &serio_event_list, node)
    {
        if (object == e->object) {
            /*
             * 若该事件类型不同就不必再往后看：这里只抑制紧挨着投递的
             * 重复事件，不同事件之间必须保持原有的先后顺序。
             */
            if (type != e->type) {
                break;
            }

            list_del_init(&e->node);
            serio_free_event(e);
        }
    }

    spin_unlock_irq_restore(&serio_event_lock, flags);
}

/**
 * @brief 工作队列回调：串行处理所有已排队的 serio 事件
 *
 * @details 由工作项 serio_event_work 在工作队列线程上下文（可睡眠）中执行。
 *          流程：先持 serio_mutex，然后反复调用 serio_get_event 从队首取事件，
 *          直到链表为空；对每个事件按类型分派：
 *          - SERIO_REGISTER_PORT：serio_add_port 完成端口注册的收尾；
 *          - SERIO_RECONNECT_PORT：serio_reconnect_port 重连单端口；
 *          - SERIO_RESCAN_PORT：先 serio_disconnect_port 解绑，再
 *            serio_find_driver 让设备核心重新匹配；
 *          - SERIO_RECONNECT_SUBTREE：serio_reconnect_subtree 重连整棵端口树；
 *          - SERIO_ATTACH_DRIVER：serio_attach_driver 让新驱动去匹配空闲端口；
 *          - 其余类型走 default 分支，什么都不做。
 *          处理完再调用 serio_remove_duplicate_events 抑制同一目标紧随其后的同类
 *          事件，最后 serio_free_event 释放事件。全程只在一把 serio_mutex 下完成，
 *          因此一次调用会把当时排队的所有事件处理干净。
 * @note work 形参在当前实现中未使用（本函数被 DECLARE_WORK 固定签名调用）。
 * @note SERIO_RECONNECT_PORT 分支在本文件内不可达：没有任何地方投递该类型事件，
 *       单端口重连只由 serio_reconnect_subtree 直接调用实现。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] work 触发本次执行的工作项，当前未使用
 */
static void serio_handle_event(vmm_work_t *work)
{
    struct serio_event *event;

    mutex_lock(&serio_mutex);

    while ((event = serio_get_event())) {

        switch (event->type) {

            case SERIO_REGISTER_PORT:
                serio_add_port(event->object);
                break;

            case SERIO_RECONNECT_PORT:
                serio_reconnect_port(event->object);
                break;

            case SERIO_RESCAN_PORT:
                serio_disconnect_port(event->object);
                serio_find_driver(event->object);
                break;

            case SERIO_RECONNECT_SUBTREE:
                serio_reconnect_subtree(event->object);
                break;

            case SERIO_ATTACH_DRIVER:
                serio_attach_driver(event->object);
                break;
            default:
                break;
        }

        serio_remove_duplicate_events(event->object, event->type);
        serio_free_event(event);
    }

    mutex_unlock(&serio_mutex);
}

/* 事件派发工作项：由 queue_work 排入系统工作队列后执行 serio_handle_event */
static DECLARE_WORK(serio_event_work, serio_handle_event);

/**
 * @brief 把一个异步事件排入 serio 事件链表并唤起工作项
 *
 * @details 全程在 spin_lock_irq_save 保护的临界区内完成（因此分配用 GFP_ATOMIC）：
 *          1) 从链表尾（最新投递者）反向扫描，遇到同一 object 的事件时：
 *             类型相同说明该动作已在队列里，直接跳到 out 不重复入队；
 *             类型不同则 break，因为必须保留不同动作的先后顺序，照常入队；
 *          2) kmalloc 分配事件对象，失败时 pr_err 报告并把 retval 置为 -ENOMEM；
 *          3) try_module_get 取得投递方的模块引用（本实现中该宏恒为真，必然成功），
 *             名义上的失败分支会释放事件并把 retval 置为 -EINVAL；
 *          4) 填写 type 与 object 后 list_add_tail 挂到链表尾，
 *             再用 queue_work 唤起 serio_event_work。
 *          queue_work 的返回值不参与本函数的判断：工作项已在排队时
 *          vmm_workqueue_schedule_work 返回 VMM_ERR_ALREADY，但先前那次调度
 *          同样会把新事件取走，故无需重试。
 * @note system_long_wq 在本仓被定义为 NULL，交给 vmm_workqueue_schedule_work 后
 *       落到当前 CPU 的系统工作队列上。
 * @note 本函数签名里没有上游的 owner 形参：try_module_get 被定义为恒返回 1 的
 *       空参宏，实参 owner 在宏展开时被整个丢弃（所以该标识符无需存在），
 *       取引用判断恒不成立，-EINVAL 分支不可达；对 event->owner 的赋值也位于
 *       `#if 0` 中。也就是说本实现的事件不携带任何模块引用。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] object     事件目标：serio 端口指针或 serio 驱动指针
 * @param[in] event_type 事件类型，取值见 enum serio_event_type
 * @return 0 表示事件已在队列中（新入队或原本就有一条同类型事件）；
 *         -ENOMEM 表示事件对象内存分配失败；-EINVAL 仅对应模块引用获取失败，
 *         在当前实现中不可达
 */
static int serio_queue_event(void *object, enum serio_event_type event_type)
{
    uint64_t            flags;
    struct serio_event *event;
    int                 retval = 0;

    spin_lock_irq_save(&serio_event_lock, flags);

    /*
     * 从最新的一条开始反向扫描链表，查找同一 serio 端口的其它事件：
     * 若事件类型相同则无需再新增一条；若类型不同，则仍需投递本事件，
     * 并且不必继续往前看，以保证不同类型事件的先后顺序得以保留。
     */
    list_for_each_entry_reverse(event, &serio_event_list, node)
    {
        if (event->object == object) {
            if (event->type == event_type) {
                goto out;
            }

            break;
        }
    }

    event = kmalloc(sizeof(struct serio_event), GFP_ATOMIC);

    if (!event) {
        pr_err("Not enough memory to queue event %d\n", event_type);
        retval = -ENOMEM;
        goto out;
    }

    if (!try_module_get(owner)) {
        pr_warning("Can't get module reference, dropping event %d\n", event_type);
        kfree(event);
        retval = -EINVAL;
        goto out;
    }

    event->type   = event_type;
    event->object = object;
#if 0
    event->owner = owner;
#endif

    list_add_tail(&event->node, &serio_event_list);
    queue_work(system_long_wq, &serio_event_work);

out:
    spin_unlock_irq_restore(&serio_event_lock, flags);
    return retval;
}

/**
 * @brief 清除某个目标（端口或驱动）已投递但尚未处理的全部事件
 *
 * @details 在 spin_lock_irq_save 临界区内用 list_for_each_entry_safe 正向遍历
 *          serio_event_list，凡 object 字段与目标指针相等者一律 list_del_init 摘除
 *          并 serio_free_event 释放；与目标不同的事件保持原位不动，也不像
 *          serio_remove_duplicate_events 那样在类型不符时提前结束。
 *          用于端口或驱动即将注销时，避免残留事件在对象销毁后被工作队列取用。
 *
 * @param[in] object 需要清除其全部待处理事件的目标指针（serio 端口或 serio 驱动）
 */
static void serio_remove_pending_events(void *object)
{
    struct serio_event *event, *next;
    uint64_t            flags;

    spin_lock_irq_save(&serio_event_lock, flags);

    list_for_each_entry_safe(event, next, &serio_event_list, node)
    {
        if (event->object == object) {
            list_del_init(&event->node);
            serio_free_event(event);
        }
    }

    spin_unlock_irq_restore(&serio_event_lock, flags);
}

/**
 * @brief 找出某个父端口下尚未完成注册的第一个子端口
 *
 * @details 在 spin_lock_irq_save 临界区内正向遍历 serio_event_list，只看类型为
 *          SERIO_REGISTER_PORT 的事件，把其 object 当作待注册端口，
 *          一旦该端口的 parent 指针等于 parent 就记录为 child 并 break；
 *          因此返回的是队列中最早排队的那个待注册子端口。
 *          子端口是由驱动的 connect 回调注册的，故同一父端口下不会同时挂着
 *          "子端口"和"孙端口"两条待注册事件。本函数只查询、不把事件摘出链表。
 *
 * @param[in] parent 父端口指针，其 parent 字段为空的根端口同样适用
 * @return 找到的待注册子端口指针；没有符合条件的事件时返回 NULL
 */
static struct serio *serio_get_pending_child(struct serio *parent)
{
    struct serio_event *event;
    struct serio       *serio, *child = NULL;
    uint64_t            flags;

    spin_lock_irq_save(&serio_event_lock, flags);

    list_for_each_entry(event, &serio_event_list, node)
    {
        if (event->type == SERIO_REGISTER_PORT) {
            serio = event->object;

            if (serio->parent == parent) {
                child = serio;
                break;
            }
        }
    }

    spin_unlock_irq_restore(&serio_event_lock, flags);
    return child;
}

/*
 * Serio 端口操作
 */

#if 0
/**
 * @brief sysfs 只读属性 description 的读回调（位于 `#if 0` 内，未参与编译）
 *
 * @details 由设备指针反推出 serio 端口，把端口的 name 字段写入输出缓冲区并补一个
 *          换行符，返回 sprintf 的写入字节数。attr 形参未使用。
 * @note 本函数连同后续 sysfs 属性表整体位于 `#if 0` 中；裸机环境没有 sysfs，
 *       且本仓头文件未提供 ssize_t、device_attribute、driver_attribute、S_IRUGO、
 *       DEVICE_ATTR 等符号，直接放开会编译失败。属代码现状，本批仅登记不改。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收端口描述文本
 * @return sprintf 返回的已写入字节数（含结尾换行符）
 */
static ssize_t serio_show_description(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%s\n", serio->name);
}

/**
 * @brief sysfs 只读属性 modalias 的读回调（位于 `#if 0` 内，未参与编译）
 *
 * @details 按固定顺序把端口标识四元组拼成紧凑匹配串输出：前缀 serio: 之后依次是
 *          字面 ty 加两位大写十六进制的 type、字面 pr 加两位大写十六进制的 proto、
 *          字面 id 加两位大写十六进制的 id、字面 ex 加两位大写十六进制的 extra，
 *          最后补换行符。
 *          注意输出顺序是 type、proto、id、extra，与结构体成员声明顺序不同。
 *          attr 形参未使用。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收匹配串文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_modalias(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);

    return sprintf(buf, "serio:ty%02Xpr%02Xid%02Xex%02X\n",
                   serio->id.type, serio->id.proto, serio->id.id, serio->id.extra);
}

/**
 * @brief 读取 id 属性组中的 type 字段（位于 `#if 0` 内，未参与编译）
 *
 * @details 输出端口标识的 type 成员，两位小写十六进制加换行符。attr 形参未使用。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收十六进制文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_id_type(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%02x\n", serio->id.type);
}

/**
 * @brief 读取 id 属性组中的 proto 字段（位于 `#if 0` 内，未参与编译）
 *
 * @details 输出端口标识的 proto 成员，两位小写十六进制加换行符。attr 形参未使用。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收十六进制文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_id_proto(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%02x\n", serio->id.proto);
}

/**
 * @brief 读取 id 属性组中的 id 字段（位于 `#if 0` 内，未参与编译）
 *
 * @details 输出端口标识的 id 成员，两位小写十六进制加换行符。attr 形参未使用。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收十六进制文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_id_id(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%02x\n", serio->id.id);
}

/**
 * @brief 读取 id 属性组中的 extra 字段（位于 `#if 0` 内，未参与编译）
 *
 * @details 输出端口标识的 extra 成员，两位小写十六进制加换行符。attr 形参未使用。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收十六进制文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_id_extra(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%02x\n", serio->id.extra);
}

/* 端口的四个标识属性：type、proto、id、extra，均为只读 */
static DEVICE_ATTR(type, S_IRUGO, serio_show_id_type, NULL);
static DEVICE_ATTR(proto, S_IRUGO, serio_show_id_proto, NULL);
static DEVICE_ATTR(id, S_IRUGO, serio_show_id_id, NULL);
static DEVICE_ATTR(extra, S_IRUGO, serio_show_id_extra, NULL);

/* id 属性组包含的四项属性，以 NULL 结尾 */
static struct attribute *serio_device_id_attrs[] = {
    &dev_attr_type.attr,
    &dev_attr_proto.attr,
    &dev_attr_id.attr,
    &dev_attr_extra.attr,
    NULL
};

/* 名为 id 的属性组，把上面四项归到同一个目录 */
static struct attribute_group serio_id_attr_group = {
    .name   = "id",
    .attrs  = serio_device_id_attrs,
};

/* 端口注册时附带的属性组列表，以 NULL 结尾 */
static const struct attribute_group *serio_device_attr_groups[] = {
    &serio_id_attr_group,
    NULL
};

/**
 * @brief sysfs 可写属性 drvctl 的写回调，手工切换端口的绑定状态（位于 `#if 0` 内，未参与编译）
 *
 * @details 先以 mutex_lock_interruptible 获取 serio_mutex（被打断则直接返回该错误码），
 *          再按写入内容分四种情形处理，处理完释放锁：
 *          - 内容为 none：只调用 serio_disconnect_port 把端口连同其子端口解绑销毁；
 *          - 内容为 reconnect：调用 serio_reconnect_subtree 重连整棵树；
 *          - 内容为 rescan：先解绑再 serio_find_driver 重新匹配，最后用
 *            serio_remove_duplicate_events 丢弃此前排队的同类重扫事件；
 *          - 内容能在 serio_bus 上找到同名驱动（driver_find）：解绑后用
 *            serio_bind_driver 手工绑到指定驱动，同样清掉排队中的重扫事件；
 *          - 都不匹配：error 置为 -EINVAL。
 *          strncmp 的比较长度取写入字节数 count，因此必须精确写入相应字符串长度才能命中。
 * @note 本函数依赖的 driver_find、mutex_lock_interruptible 在本仓库没有任何定义，
 *       且它调用的 serio_bind_driver 也位于 `#if 0` 中。属代码现状，本批仅登记不改。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次写入的属性描述，当前未使用
 * @param[in] buf 用户写入的指令字符串（none、reconnect、rescan 或驱动名）
 * @param[in] count 写入字节数，同时作为 strncmp 的比较长度
 * @return error 非 0 时返回该错误码（-EINVAL 表示指令无法识别，其余为绑定环节的错误）；
 *         否则返回写入字节数 count
 */
static ssize_t serio_rebind_driver(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
    struct serio *serio = to_serio_port(dev);
    struct device_driver *drv;
    int error;

    error = mutex_lock_interruptible(&serio_mutex);

    if (error)
        return error;

    if (!strncmp(buf, "none", count)) {
        serio_disconnect_port(serio);
    } else if (!strncmp(buf, "reconnect", count)) {
        serio_reconnect_subtree(serio);
    } else if (!strncmp(buf, "rescan", count)) {
        serio_disconnect_port(serio);
        serio_find_driver(serio);
        serio_remove_duplicate_events(serio, SERIO_RESCAN_PORT);
    } else if ((drv = driver_find(buf, &serio_bus)) != NULL) {
        serio_disconnect_port(serio);
        error = serio_bind_driver(serio, to_serio_driver(drv));
        serio_remove_duplicate_events(serio, SERIO_RESCAN_PORT);
    } else {
        error = -EINVAL;
    }

    mutex_unlock(&serio_mutex);

    return error ? error : count;
}

/**
 * @brief 读取 sysfs 属性 bind_mode，显示端口当前的绑定模式（位于 `#if 0` 内，未参与编译）
 *
 * @details 按 serio->manual_bind 真值输出 manual 或 auto 两个字符串之一并补换行符。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次读取的属性描述，当前未使用
 * @param[out] buf sysfs 输出缓冲区，用于接收模式字符串
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_show_bind_mode(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct serio *serio = to_serio_port(dev);
    return sprintf(buf, "%s\n", serio->manual_bind ? "manual" : "auto");
}

/**
 * @brief 写 sysfs 属性 bind_mode，切换端口的自动或手工绑定模式（位于 `#if 0` 内，未参与编译）
 *
 * @details 先把返回值预置为写入字节数 count，再用 strncmp（长度同为 count）判断写入
 *          内容：manual 置 serio->manual_bind 为真，auto 置为假，两者都不匹配时
 *          返回值改为 -EINVAL。manual_bind 只影响 serio_bus_match 是否允许自动匹配。
 *
 * @param[in] dev 属性所属的 serio 端口设备对象
 * @param[in] attr 触发本次写入的属性描述，当前未使用
 * @param[in] buf 用户写入的模式字符串（manual 或 auto）
 * @param[in] count 写入字节数，同时作为 strncmp 的比较长度
 * @return 成功返回写入字节数 count；内容不是 manual 也不是 auto 时返回 -EINVAL
 */
static ssize_t serio_set_bind_mode(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
    struct serio *serio = to_serio_port(dev);
    int retval;

    retval = count;

    if (!strncmp(buf, "manual", count)) {
        serio->manual_bind = true;
    } else if (!strncmp(buf, "auto", count)) {
        serio->manual_bind = false;
    } else {
        retval = -EINVAL;
    }

    return retval;
}

/* 端口设备的全部 sysfs 属性：描述、匹配串、drvctl 手工绑定、bind_mode，以 __ATTR_NULL 结尾 */
static struct device_attribute serio_device_attrs[] = {
    __ATTR(description, S_IRUGO, serio_show_description, NULL),
    __ATTR(modalias, S_IRUGO, serio_show_modalias, NULL),
    __ATTR(drvctl, S_IWUSR, NULL, serio_rebind_driver),
    __ATTR(bind_mode, S_IWUSR | S_IRUGO, serio_show_bind_mode, serio_set_bind_mode),
    __ATTR_NULL
};
#endif

/**
 * @brief 设备核心释放 serio 端口引用计数至零时的收尾回调
 *
 * @details 由 device->release 触发（在 put_device 把引用计数减到 0 时经
 *          __devdrv_device_free 调用）：从设备对象反推出端口后直接 kfree 释放端口
 *          本体，再调用 module_put 放回 serio_init_port 中 __module_get 取到的模块引用。
 * @note 本仓的 module_put 与 THIS_MODULE 分别是空宏和 NULL，第二行展开后只剩一个
 *       分号；与之对应，serio_init_port 的 __module_get 同样是空宏，
 *       因此端口对象并不持有任何模块引用，仅靠 kfree 回收。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] dev 引用计数已降为 0 的端口设备对象
 */
static void serio_release_port(struct device *dev)
{
    struct serio *serio = to_serio_port(dev);

    kfree(serio);
    module_put(THIS_MODULE);
}

/**
 * @brief 为注册准备一个 serio 端口对象（注册流程的前半段）
 *
 * @details 执行顺序：
 *          1) 用文件内静态原子计数 serio_no 给端口编号，编号从 0 开始，
 *             在 dev_set_name 里以 serio 加十进制编号的形式写入设备名（先自增再减 1）；
 *          2) 初始化端口的三个链表头（node、child_node、children）、
 *             端口自旋锁 lock、驱动互斥锁 drv_mutex，并调用 device_initialize
 *             初始化内嵌的设备对象（含引用计数）；
 *          3) 设置设备的 bus 指向本文件的 serio_bus、release 指向
 *             serio_release_port，供引用计数归零时回收端口；
 *          4) 若 serio->parent 非空，把设备的 parent 指向父端口的设备对象，
 *             并把 depth 设为父端口深度加 1，否则深度置 0。
 *          端口此时仍未挂入 serio_list，也未参与总线匹配——那部分由
 *          SERIO_REGISTER_PORT 事件在 serio_add_port 中异步完成。
 * @note 开头的 __module_get 与尾部的 lockdep_set_subclass、dev.groups 赋值均无实际
 *       效果：前者是空宏（本仓 THIS_MODULE 为 NULL，裸机无模块引用计数），
 *       后两者位于 `#if 0` 中。也就是说上游用来给父子端口锁分级的
 *       lockdep 子类在本实现里不存在。属代码现状，本批仅登记不改。
 *
 * @param[in,out] serio 由驱动分配并已填好 parent、id、回调等字段的端口对象；
 *                      本函数填充其链表头、锁、设备对象、设备名与深度
 */
static void serio_init_port(struct serio *serio)
{
    static atomic_t serio_no = ATOMIC_INIT(0);

    __module_get(THIS_MODULE);

    INIT_LIST_HEAD(&serio->node);
    INIT_LIST_HEAD(&serio->child_node);
    INIT_LIST_HEAD(&serio->children);
    spin_lock_init(&serio->lock);
    mutex_init(&serio->drv_mutex);
    device_initialize(&serio->dev);
    dev_set_name(&serio->dev, "serio%ld", (long)atomic_inc_return(&serio_no) - 1);
    serio->dev.bus     = &serio_bus;
    serio->dev.release = serio_release_port;
#if 0
    serio->dev.groups = serio_device_attr_groups;
#endif

    if (serio->parent) {
        serio->dev.parent = &serio->parent->dev;
        serio->depth      = serio->parent->depth + 1;
    } else {
        serio->depth = 0;
    }

#if 0
    lockdep_set_subclass(&serio->lock, serio->depth);
#endif
}

/**
 * @brief 完成 serio 端口的注册收尾（注册流程的后半段，只在事件处理中调用）
 *
 * @details 执行顺序：
 *          1) 有父端口时，先 serio_pause_rx 关父端口中断（持父端口自旋锁），
 *             把本端口的 child_node 挂到父端口 children 链表尾，再 serio_continue_rx
 *             恢复；
 *          2) 把本端口的 node 挂到全局 serio_list 尾部；
 *          3) 端口提供了 start 回调则调用它启动端口接收；
 *          4) device_add 把内嵌设备注册到 serio 总线：查重（同名同父则报
 *             VMM_ERR_INVALID）、置 is_registered、链入总线设备链表、
 *             通知 ADD_DEVICE 事件，并在同一把总线锁内立即对本设备做一次总线探测，
 *             即依次调用 serio_bus_match 与 serio_driver_probe 尝试自动绑定驱动；
 *             失败时以 dev_err 打印 phys 与 name。
 *          因此端口注册后无需再显式调用 serio_find_driver。
 * @note 本函数只在 serio_handle_event 持有 serio_mutex 时调用；device_add 的错误
 *       只打印不上传，端口在失败后仍留在 serio_list 与父端口 children 链表中，
 *       需靠后续 unregister 清理。start 回调的返回值同样被忽略。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] serio 已经 serio_init_port 准备、由 SERIO_REGISTER_PORT 事件携带的端口
 */
static void serio_add_port(struct serio *serio)
{
    struct serio *parent = serio->parent;
    int           error;

    if (parent) {
        serio_pause_rx(parent);
        list_add_tail(&serio->child_node, &parent->children);
        serio_continue_rx(parent);
    }

    list_add_tail(&serio->node, &serio_list);

    if (serio->start) {
        serio->start(serio);
    }

    error = device_add(&serio->dev);

    if (error) {
        dev_err(&serio->dev, "device_add() failed for %s (%s), error: %d\n", serio->phys, serio->name, error);
    }
}

/**
 * @brief 注销流程的最后一步：把 serio 端口从系统中彻底移除并释放
 *
 * @details 执行顺序：
 *          1) 反复调用 serio_get_pending_child 找出仍排在本端口名下的"待注册子端口"
 *             事件，对每个子端口先 serio_remove_pending_events 清掉它的事件，
 *             再 put_device 释放其设备引用；这些子端口尚未执行过 serio_add_port，
 *             device_initialize 留下的那一个引用被本次 put_device 减到 0，
 *             于是经 serio_release_port 直接 kfree；循环直到没有残留子端口；
 *          2) 端口提供 stop 回调则调用它停止接收；
 *          3) 有父端口时，在父端口的 rx 暂停窗口内 list_del 摘掉本端口的
 *             child_node，恢复接收并把 serio->parent 置空；
 *          4) 仅当设备已注册（device_is_registered 为真）才 device_del；
 *          5) list_del 摘掉全局 serio_list 上的 node、清掉本端口自身的待处理事件，
 *             最后 put_device 把端口自己的引用交还，计数归零时由
 *             serio_release_port 释放内存。
 *          由 serio_handle_event（事件上下文，已持 serio_mutex）与
 *          serio_unregister_port、serio_unregister_child_port（调用方自行持锁）
 *          两类路径调用，故本函数自身不加 serio_mutex。
 * @note 第 5 步的 list_del 不判断 node 是否真的挂在 serio_list 上：若端口刚注册就
 *       被注销（SERIO_REGISTER_PORT 事件在第 1 步之前或本次调用中被清掉，
 *       serio_add_port 从未执行），此处摘的是 serio_init_port 里 INIT_LIST_HEAD
 *       形成的自环节点。属代码现状，本批仅登记不改。
 *
 * @param[in,out] serio 已完成解绑、等待销毁的端口对象；返回后不得再访问
 */
static void serio_destroy_port(struct serio *serio)
{
    struct serio *child;

    while ((child = serio_get_pending_child(serio)) != NULL) {
        serio_remove_pending_events(child);
        put_device(&child->dev);
    }

    if (serio->stop) {
        serio->stop(serio);
    }

    if (serio->parent) {
        serio_pause_rx(serio->parent);
        list_del(&serio->child_node);
        serio_continue_rx(serio->parent);
        serio->parent = NULL;
    }

    if (device_is_registered(&serio->dev)) {
        device_del(&serio->dev);
    }

    list_del(&serio->node);
    serio_remove_pending_events(serio);
    put_device(&serio->dev);
}

/**
 * @brief 重连单个 serio 端口（重新初始化其上已挂接的设备），失败则退化为完整重扫
 *
 * @details 先调 serio_reconnect_driver 让当前绑定的驱动重做设备初始化；
 *          返回值非 0（含"端口上没有驱动"时的 -1）即视为重连失败，
 *          此时按"老设备已不在或根本没有设备"处理：serio_disconnect_port 解绑并
 *          销毁其子端口树，再 serio_find_driver 让设备核心重新匹配一次，
 *          以期找到合适的驱动。无论走哪条分支，返回的都是 serio_reconnect_driver
 *          的原始结果。
 * @note 本函数没有加锁，依赖调用者持有 serio_mutex：事件分支
 *       SERIO_RECONNECT_PORT（当前不可达）与 serio_reconnect_subtree 都已在
 *       serio_mutex 下运行。
 *
 * @param[in] serio 需要重连的端口
 * @return 0 表示驱动重连成功；非 0 为重连失败的错误码，其中 -1 表示端口本来就没有
 *         绑定驱动或驱动未提供 reconnect 回调（此时已顺带做一次完整重扫）
 */
static int serio_reconnect_port(struct serio *serio)
{
    int error = serio_reconnect_driver(serio);

    if (error) {
        serio_disconnect_port(serio);
        serio_find_driver(serio);
    }

    return error;
}

/**
 * @brief 以 root 为起点重连整棵端口树（前序深度优先遍历每个端口）
 *
 * @details 用单个指针 s 在树中手工游走，不递归：
 *          1) 对 s 调用 serio_reconnect_port；
 *          2) 重连成功且 s 有子端口时，把 s 移到第一个子端口（continue 回到第 1 步），
 *             从而实现父先子后的前序访问；
 *          3) 其余情况（s 是叶子，或重连失败——失败时 serio_reconnect_port 内部的
 *             serio_disconnect_port 已把 s 的子端口全部销毁，s 成为叶子）就向上回溯：
 *             只要 s 还不是 root，就取父端口，若 s 不是父端口 children 链表的最后一项，
 *             则移到它的下一个兄弟并停止回溯，否则继续把父端口当作新的 s；
 *          4) 当 s 回到 root 时结束，即 root 的子树已遍历一遍。
 *          遍历过程中不额外加锁，靠调用者（serio_handle_event 或
 *          serio_rebind_driver 的 `#if 0` 代码）持有的 serio_mutex 保证端口树稳定。
 *
 * @param[in] root 重连的起点端口，其所有子孙端口都会被依次尝试重连
 */
static void serio_reconnect_subtree(struct serio *root)
{
    struct serio *s = root;
    int           error;

    do {
        error = serio_reconnect_port(s);

        if (!error) {
            /*
             * 重连成功，接着去处理它的第一个子端口。
             */
            if (!list_empty(&s->children)) {
                s = list_first_entry(&s->children, struct serio, child_node);
                continue;
            }
        }

        /*
         * 到这里要么本来就是叶子节点，要么重连失败后子端口已被销毁、
         * 变成了叶子节点。从父端口的下一个兄弟开始继续重连。
         */
        while (s != root) {
            struct serio *parent = s->parent;

            if (!list_is_last(&s->child_node, &parent->children)) {
                s = list_entry(s->child_node.next, struct serio, child_node);
                break;
            }

            s = parent;
        }
    } while (s != root);
}

/**
 * @brief 把端口从其驱动上解绑，副作用是先自叶向根解绑并销毁全部子端口
 *
 * @details 只要 serio->children 非空就反复做：用指针 s 从当前节点出发，
 *          沿"第一个子端口"一路下钻到叶子；若该叶子不是起始端口本身，
 *          就取出它的父端口，先 device_release_driver 解绑（本仓实现走
 *          bus->remove，即 serio_driver_remove，进而调用驱动 disconnect，
 *          通常由驱动里的 serio_close 把 serio->drv 置空），再 serio_destroy_port
 *          把该子端口从父链表中摘除并释放，最后把 s 回到它的父端口继续下一轮。
 *          由于销毁一个叶子必然让 children 链表少一项，循环必然收敛。
 *          子端口清空后，对本端口自己再做一次 device_release_driver；
 *          此时它的 children 已空，serio_destroy_port 由调用方负责。
 * @note device_release_driver 的返回值（本仓为 VMM_OK 或 VMM_ERR_FAIL）被忽略；
 *       解绑失败时端口仍会被后续 serio_destroy_port 销毁。属代码现状，
 *       本批仅登记不改。
 * @note 尚未完成注册的子端口不在 serio->children 链表里（要等 serio_add_port 才挂上），
 *       本函数看不到它们，由 serio_destroy_port 的待注册子端口清理逻辑兜底。
 *
 * @param[in,out] serio 待与驱动解绑的端口；返回后其所有子孙端口已被销毁
 */
static void serio_disconnect_port(struct serio *serio)
{
    struct serio *s = serio;

    /*
     * 子端口应当先被解绑并销毁：这里按深度优先序遍历端口树。
     */
    while (!list_empty(&serio->children)) {

        /* 定位一个叶子端口 */
        while (!list_empty(&s->children)) {
            s = list_first_entry(&s->children, struct serio, child_node);
        }

        /*
         * 剪掉这个叶子节点，除非它正是我们出发的端口。
         */
        if (s != serio) {
            struct serio *parent = s->parent;

            device_release_driver(&s->dev);
            serio_destroy_port(s);

            s = parent;
        }
    }

    /*
     * 好，子端口已全部清空，现在解绑本端口。
     */
    device_release_driver(&serio->dev);
}

/**
 * @brief 请求重新扫描一个 serio 端口（异步动作，仅投递事件）
 *
 * @details 向事件队列投递 SERIO_RESCAN_PORT 事件后立即返回；真正的工作在工作队列
 *          上下文里由 serio_handle_event 完成：serio_disconnect_port 解绑并销毁
 *          子端口树，再 serio_find_driver 让设备核心重新匹配驱动。
 *          由于只排队不做判断，同一端口连续多次调用会被
 *          serio_remove_duplicate_events 合并为一次。
 * @note serio_queue_event 的返回值在此被忽略：事件对象分配失败时本次重扫被静默丢弃。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] serio 需要重新扫描匹配的端口
 */
void serio_rescan(struct serio *serio)
{
    serio_queue_event(serio, SERIO_RESCAN_PORT);
}

EXPORT_SYMBOL(serio_rescan);

/**
 * @brief 请求重连一个 serio 端口及其全部子端口（异步动作，仅投递事件）
 *
 * @details 向事件队列投递 SERIO_RECONNECT_SUBTREE 事件后立即返回；实际重连由
 *          serio_handle_event 调用 serio_reconnect_subtree 以前序深度优先遍历整棵树
 *          完成。仓库内的 atkbd 与 psmouse 驱动在设备的重连处理流程中调用它。
 * @note serio_queue_event 的返回值在此被忽略，分配失败时本次重连被静默丢弃。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] serio 重连的起点端口，其所有子孙端口一并重连
 */
void serio_reconnect(struct serio *serio)
{
    serio_queue_event(serio, SERIO_RECONNECT_SUBTREE);
}

EXPORT_SYMBOL(serio_reconnect);

/**
 * @brief 注册一个 serio 端口（端口注册始终是异步的）
 *
 * @details 先用 serio_init_port 就地把端口准备好（编号、链表头、锁、设备对象、
 *          父端口与深度），再投递 SERIO_REGISTER_PORT 事件。真正的挂链、
 *          调用 start 回调以及注册到设备核心都发生在工作队列上下文执行
 *          serio_handle_event 之时，因此本函数返回后端口还不一定可用。
 *          通常由底层传输驱动（i8042、ambakmi）probe 时调用，或由上层驱动的
 *          connect 回调注册子端口（如 synaptics 的辅助端口）。
 * @note 上游注释里说的 kseriod 专用线程在本实现中不存在，异步执行者是
 *       serio_event_work 工作项；serio_queue_event 的返回值也被忽略，
 *       分配失败时端口已初始化但永远不会被挂入 serio_list。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in,out] serio 由调用方分配并已填好 name、phys、id、parent 与各回调的端口
 */
void __serio_register_port(struct serio *serio)
{
    serio_init_port(serio);
    serio_queue_event(serio, SERIO_REGISTER_PORT);
}

EXPORT_SYMBOL(__serio_register_port);

/**
 * @brief 同步注销一个 serio 端口
 *
 * @details 与注册的异步方式相反，这里持 serio_mutex 后直接完成两步：
 *          serio_disconnect_port 自叶向根解绑并销毁所有子端口、解绑本端口的驱动，
 *          serio_destroy_port 再做注销收尾（清掉待注册的子端口事件、调用 stop、
 *          摘出父链表与 serio_list、device_del、清事件并最终 put_device 释放内存）。
 *          函数返回时端口对象已被 kfree，调用方不得再引用。
 *          由底层传输驱动（i8042、ambakmi）在 remove 路径调用。
 *
 * @param[in,out] serio 待注销的端口；返回后该指针指向的内存已被释放
 */
void serio_unregister_port(struct serio *serio)
{
    mutex_lock(&serio_mutex);
    serio_disconnect_port(serio);
    serio_destroy_port(serio);
    mutex_unlock(&serio_mutex);
}

EXPORT_SYMBOL(serio_unregister_port);

/**
 * @brief 安全地注销一个端口的全部子端口（若存在）
 *
 * @details 持 serio_mutex 后用 list_for_each_entry_safe 遍历 serio->children，
 *          对每个子端口依次执行 serio_disconnect_port 与 serio_destroy_port。
 *          采用 safe 版本是因为销毁子端口会把它从 children 链表上摘掉；
 *          由于每个子端口的销毁只影响自身及其后代，不会波及尚未遍历到的兄弟节点，
 *          遍历过程是安全的。父端口本身不受影响，仍保持与原驱动的结合关系。
 *          仓库内 psmouse 在切换协议前用它反复销毁残留的透传子端口。
 *
 * @param[in,out] serio 其子端口需要全部注销的父端口
 */
void serio_unregister_child_port(struct serio *serio)
{
    struct serio *s, *next;

    mutex_lock(&serio_mutex);
    list_for_each_entry_safe(s, next, &serio->children, child_node)
    {
        serio_disconnect_port(s);
        serio_destroy_port(s);
    }
    mutex_unlock(&serio_mutex);
}

EXPORT_SYMBOL(serio_unregister_child_port);

/*
 * Serio 驱动操作
 */

#if 0
/**
 * @brief sysfs 只读属性 description 的驱动侧读回调（位于 `#if 0` 内，未参与编译）
 *
 * @details 从 device_driver 反推出 serio_driver，把其 description 写入缓冲区并补
 *          换行符；description 为空时输出字符串 (none)。
 *
 * @param[in] drv 属性所属的驱动对象（设备核心的 device_driver）
 * @param[out] buf sysfs 输出缓冲区，用于接收驱动描述文本
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_driver_show_description(struct device_driver *drv, char *buf)
{
    struct serio_driver *driver = to_serio_driver(drv);
    return sprintf(buf, "%s\n", driver->description ? driver->description : "(none)");
}

/**
 * @brief sysfs 属性 bind_mode 的驱动侧读回调（位于 `#if 0` 内，未参与编译）
 *
 * @details 按 serio_driver 的 manual_bind 真值输出 manual 或 auto 并补换行符。
 *
 * @param[in] drv 属性所属的驱动对象（设备核心的 device_driver）
 * @param[out] buf sysfs 输出缓冲区，用于接收绑定模式字符串
 * @return sprintf 返回的已写入字节数
 */
static ssize_t serio_driver_show_bind_mode(struct device_driver *drv, char *buf)
{
    struct serio_driver *serio_drv = to_serio_driver(drv);
    return sprintf(buf, "%s\n", serio_drv->manual_bind ? "manual" : "auto");
}

/**
 * @brief sysfs 属性 bind_mode 的驱动侧写回调（位于 `#if 0` 内，未参与编译）
 *
 * @details 返回值先预置为写入字节数 count，再用 strncmp（长度同为 count）判断内容：
 *          manual 把 serio_driver 的 manual_bind 置真（禁止自动匹配），
 *          auto 置假（恢复自动匹配），两者都不是则返回值改为 -EINVAL。
 *
 * @param[in] drv 属性所属的驱动对象（设备核心的 device_driver）
 * @param[in] buf 用户写入的模式字符串（manual 或 auto）
 * @param[in] count 写入字节数，同时作为 strncmp 的比较长度
 * @return 成功返回写入字节数 count；内容非法时返回 -EINVAL
 */
static ssize_t serio_driver_set_bind_mode(struct device_driver *drv, const char *buf, size_t count)
{
    struct serio_driver *serio_drv = to_serio_driver(drv);
    int retval;

    retval = count;

    if (!strncmp(buf, "manual", count)) {
        serio_drv->manual_bind = true;
    } else if (!strncmp(buf, "auto", count)) {
        serio_drv->manual_bind = false;
    } else {
        retval = -EINVAL;
    }

    return retval;
}


/* 驱动对象的两个 sysfs 属性：description 与 bind_mode，以 __ATTR_NULL 结尾 */
static struct driver_attribute serio_driver_attrs[] = {
    __ATTR(description, S_IRUGO, serio_driver_show_description, NULL),
    __ATTR(bind_mode, S_IWUSR | S_IRUGO,
           serio_driver_show_bind_mode, serio_driver_set_bind_mode),
    __ATTR_NULL
};
#endif

/**
 * @brief serio 总线的 probe 回调：把匹配上的驱动接到端口上
 *
 * @details 作为 serio_bus.probe 由设备核心在总线探测时调用（此时 dev.driver 已被
 *          核心赋值为待绑定的驱动）。从设备对象反推端口、从 dev.driver 反推
 *          serio 驱动，再交给 serio_connect_driver 持 drv_mutex 调用驱动的 connect
 *          回调。返回值即 connect 的结果：非 0 时核心会把 dev.driver 重新置空并
 *          释放该设备已申请的资源。
 * @note 本函数不检查 dev->driver 是否为空，依赖总线探测流程在调用前完成赋值。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] dev 已通过 serio_bus_match 与某驱动匹配上的端口设备对象
 * @return 0 表示驱动绑定成功；非 0 为驱动 connect 回调返回的错误码
 */
static int serio_driver_probe(struct device *dev)
{
    struct serio        *serio = to_serio_port(dev);
    struct serio_driver *drv   = to_serio_driver(dev->driver);

    return serio_connect_driver(serio, drv);
}

/**
 * @brief serio 总线的 remove 回调：解除驱动与端口的绑定
 *
 * @details 从设备对象反推端口后调用 serio_disconnect_driver，由它持 drv_mutex
 *          执行驱动的 disconnect 回调（驱动内部通常会调用 serio_close，
 *          从而把 serio->drv 置空并关闭端口侧的接收）。
 * @note disconnect 回调没有返回值，解绑过程中的错误无法上报，故本函数恒返回 0。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] dev 需要与当前驱动解绑的端口设备对象
 * @return 恒为 0
 */
static int serio_driver_remove(struct device *dev)
{
    struct serio *serio = to_serio_port(dev);

    serio_disconnect_driver(serio);
    return 0;
}

/**
 * @brief 请求当前绑定的驱动做关机前的最后清理
 *
 * @details 持 serio->drv_mutex（与 connect、disconnect、reconnect 互斥，
 *          防止清理与绑定动作交错），仅当端口已绑定驱动且该驱动实现了 cleanup
 *          回调时才调用它；否则什么都不做。仓库内 atkbd 的 cleanup 会关闭键盘并
 *          下发恢复默认参数的命令，psmouse 的 cleanup 会停用流模式、复位设备并
 *          顺带处理透传父端口。
 *
 * @param[in] serio 需要让驱动清理私有资源的端口
 */
static void serio_cleanup(struct serio *serio)
{
    mutex_lock(&serio->drv_mutex);

    if (serio->drv && serio->drv->cleanup) {
        serio->drv->cleanup(serio);
    }

    mutex_unlock(&serio->drv_mutex);
}

/**
 * @brief serio 总线的 shutdown 回调：在设备被强制下线前让驱动做清理
 *
 * @details 作为 serio_bus.shutdown 注册。本仓的 bus_unregister 会先在总线锁内
 *          遍历该总线的设备链表，对每个设备调用本回调，随后才注销设备。
 *          实现上只是从设备对象反推端口，再交给 serio_cleanup 调用驱动的 cleanup。
 *
 * @param[in] dev 正在随总线一起下线的端口设备对象
 */
static void serio_shutdown(struct device *dev)
{
    struct serio *serio = to_serio_port(dev);

    serio_cleanup(serio);
}

/**
 * @brief 让一个新注册的驱动去匹配总线上所有空闲端口
 *
 * @details 作为 SERIO_ATTACH_DRIVER 事件的处理动作，在工作队列上下文持 serio_mutex
 *          执行。调用 driver_attach（本仓实现 vmm_device_driver_attach_driver）：
 *          它取总线锁后遍历该总线设备链表，对每个尚未绑定驱动的端口依次做
 *          serio_bus_match 与 serio_driver_probe。返回值非 0 时以 pr_warning
 *          打印驱动名与错误码。
 * @note 上游注释称把耗时的探测挪到 kseriod 线程执行，本实现里对应的是系统工作队列
 *       中的 serio_event_work 上下文；由于事件处理一开始就持有 serio_mutex，
 *       所有端口与驱动的注册、绑定动作最终都被这把锁串行化。
 *
 * @param[in] drv 需要与总线上空闲端口尝试匹配的 serio 驱动
 */
static void serio_attach_driver(struct serio_driver *drv)
{
    int error;

    error = driver_attach(&drv->driver);

    if (error) {
        pr_warning("driver_attach() failed for %s with error %d\n", drv->driver.name, error);
    }
}

/**
 * @brief 注册一个 serio 驱动（带名称长度校验的异步绑定版本）
 *
 * @details 流程：
 *          1) 记录调用方原始的 manual_bind 设置，把 drv->driver.bus 指向 serio_bus；
 *          2) 本仓分支（`#else`）用 strlcpy 把 xvisor 专用的 drv->name 拷进
 *             driver.name，源串长度不小于目的数组容量（即被截断）时直接返回
 *             -EOVERFLOW；上游的 owner 与 mod_name 赋值位于 `#if 0` 中；
 *          3) 临时把 drv->manual_bind 置真，使 serio_bus_match 在整个注册期间一律
 *             返回不匹配，从而把耗时的探测推迟到事件里做，然后 driver_register
 *             把驱动挂上总线；失败时 pr_err 报告并直接返回该错误码；
 *          4) 若原始设置是自动绑定，则恢复 manual_bind 为假并投递
 *             SERIO_ATTACH_DRIVER 事件，由工作队列稍后调用 serio_attach_driver
 *             去匹配空闲端口；投递失败时回滚：driver_unregister 摘掉刚注册的驱动
 *             并返回该错误码。
 *          全程未额外加锁，与 serio_unregister_driver、serio_handle_event 之间靠
 *          总线自身的锁以及投递事件时的 serio_event_lock 协调。
 * @note 第 2 步的早退发生在 drv->driver.bus 已被赋值之后，调用方若复用同一
 *       drv 结构再次注册不会有问题；但本仓 drv->name 为空指针时 strlcpy 会解引用
 *       空指针（仓库内 atkbd、psmouse 都提供了名称）。属代码现状，本批仅登记不改。
 *
 * @param[in,out] drv 待注册的 serio 驱动，需已填好 name、id_table 与各回调；
 *                    本函数会写入其 driver.bus、driver.name 并临时修改 manual_bind
 * @return 0 表示注册成功；-EOVERFLOW 表示驱动名过长被截断；
 *         其余负值为 driver_register 或事件投递环节返回的错误码
 *         （如 -ENOMEM 表示事件对象分配失败）
 */
int __serio_register_driver(struct serio_driver *drv)
{
    bool manual_bind = drv->manual_bind;
    int  error;

    drv->driver.bus = &serio_bus;
#if 0
    drv->driver.owner = owner;
    drv->driver.mod_name = mod_name;
#else

    if (strlcpy(drv->driver.name, drv->name, sizeof(drv->driver.name)) >= sizeof(drv->driver.name)) {
        return -EOVERFLOW;
    }

#endif

    /*
     * 临时关闭自动绑定：探测耗时较长，更适合放到工作队列里做
     */
    drv->manual_bind = true;

    error            = driver_register(&drv->driver);

    if (error) {
        pr_err("driver_register() failed for %s, error: %d\n", drv->driver.name, error);
        return error;
    }

    /*
     * 恢复原本的绑定模式，并让工作队列将驱动绑定到空闲端口上
     */
    if (!manual_bind) {
        drv->manual_bind = false;
        error            = serio_queue_event(drv, SERIO_ATTACH_DRIVER);

        if (error) {
            driver_unregister(&drv->driver);
            return error;
        }
    }

    return 0;
}

EXPORT_SYMBOL(__serio_register_driver);

/**
 * @brief 同步注销一个 serio 驱动，并解绑它当前占据的所有端口
 *
 * @details 全程持 serio_mutex：
 *          1) 先把 drv->manual_bind 置真，使 serio_bus_match 从此对该驱动一律返回
 *             不匹配，随后紧跟的 serio_find_driver 也就不会再把它重新绑回去
 *             （原注释说的"让 serio_find_driver 忽略它"即指这一效果）；
 *          2) serio_remove_pending_events 丢弃队列中尚未执行的、以本驱动为目标的
 *             SERIO_ATTACH_DRIVER 事件；
 *          3) 从头遍历全局 serio_list，凡 serio->drv 等于本驱动的端口，
 *             先 serio_disconnect_port 解绑（连带销毁其子端口，
 *             驱动的 disconnect 一般会把 serio->drv 置空），再 serio_find_driver
 *             让别的驱动有机会接手；由于 disconnect 可能删掉链表中的其它端口，
 *             使当前遍历游标失效，故用 goto start_over 从头重新扫描，
 *             直到一整轮都找不到绑定本驱动的端口为止；
 *          4) 最后 driver_unregister 把驱动从 serio 总线的驱动链表摘除，
 *             并由总线再做一次解除绑定。
 * @note 第 3 步的"每次改动即重头扫描"使最坏情况为平方级复杂度；收敛依赖驱动的
 *       disconnect 回调确实调用了 serio_close 把 serio->drv 清空，
 *       否则该端口会被反复命中而陷入死循环。属代码现状，本批仅登记不改。
 *
 * @param[in,out] drv 待注销的 serio 驱动；返回后其 manual_bind 被留在置真状态，
 *                    如需重新注册需由调用方自行恢复
 */
void serio_unregister_driver(struct serio_driver *drv)
{
    struct serio *serio;

    mutex_lock(&serio_mutex);

    drv->manual_bind = true; /* 使随后的自动匹配跳过本驱动 */
    serio_remove_pending_events(drv);

start_over:
    list_for_each_entry(serio, &serio_list, node)
    {
        if (serio->drv == drv) {
            serio_disconnect_port(serio);
            serio_find_driver(serio);
            /* 可能已经删掉了若干端口，重头再扫一遍 */
            goto start_over;
        }
    }

    driver_unregister(&drv->driver);
    mutex_unlock(&serio_mutex);
}

EXPORT_SYMBOL(serio_unregister_driver);

/**
 * @brief 在关中断保护下设置或清空端口当前绑定的驱动指针
 *
 * @details serio_pause_rx 用端口自旋锁挡住该端口的中断处理，写入 serio->drv，
 *          再由 serio_continue_rx 恢复中断。serio->drv 会被中断上下文读取
 *          （见 serio_interrupt），故必须在这把锁的窗口内修改。
 *          drv 传 NULL 即解除绑定。本函数只做指针赋值，不触发任何驱动回调。
 *
 * @param[in,out] serio 待修改绑定关系的端口
 * @param[in] drv 新的绑定驱动，传 NULL 表示清空
 */
static void serio_set_drv(struct serio *serio, struct serio_driver *drv)
{
    serio_pause_rx(serio);
    serio->drv = drv;
    serio_continue_rx(serio);
}

/**
 * @brief serio 总线的匹配回调：判断一个端口是否归某个驱动管
 *
 * @details 由设备核心在总线探测（device_add、driver_register 之后的 attach、
 *          device_attach 等）时调用。先反推出端口与 serio 驱动；
 *          只要端口或驱动任一侧的 manual_bind 为真，就一律判为不匹配，
 *          即"手工绑定模式下禁止自动配对"；否则用驱动的 id_table 调用
 *          serio_match_port 做四元组比对。
 * @note 本仓 linux/serio.h 里两个 manual_bind 成员带有"本实现忽略该字段"的注释，
 *       与本函数的实际用法不符：端口的 manual_bind 由 `#if 0` 中的 bind_mode
 *       属性设置，驱动的 manual_bind 则由 __serio_register_driver 与
 *       serio_unregister_driver 临时置真来抑制自动绑定。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] dev 待匹配的端口设备对象
 * @param[in] drv 待匹配的驱动对象（设备核心的 device_driver）
 * @return 匹配成功返回 1，任一侧为手工绑定模式或 id 表不吻合返回 0
 */
static int serio_bus_match(struct device *dev, struct device_driver *drv)
{
    struct serio        *serio     = to_serio_port(dev);
    struct serio_driver *serio_drv = to_serio_driver(drv);

    if (serio->manual_bind || serio_drv->manual_bind) {
        return 0;
    }

    return serio_match_port(serio_drv->id_table, serio);
}

/**
 * @brief 驱动在 connect 回调里打开一个 serio 端口
 *
 * @details 先调用 serio_set_drv 把 serio->drv 指向本驱动（在端口自旋锁窗口内完成，
 *          中断处理从此可以看到驱动），随后若端口提供了 open 回调就调用它启动
 *          硬件侧接收；open 返回非 0 视为打开失败，此时把 serio->drv 还原为 NULL
 *          并返回错误，让上层 connect 失败、总线解除这次绑定。
 *          由驱动的 connect 方法调用，调用链上一般已持有 serio_mutex。
 *
 * @param[in,out] serio 要打开的端口；成功时其 drv 字段被置为 drv
 * @param[in] drv 申请使用端口的 serio 驱动
 * @return 0 表示端口已打开；-1 表示端口自身的 open 回调失败（绑定已回滚）
 */
int serio_open(struct serio *serio, struct serio_driver *drv)
{
    serio_set_drv(serio, drv);

    if (serio->open && serio->open(serio)) {
        serio_set_drv(serio, NULL);
        return -1;
    }

    return 0;
}

EXPORT_SYMBOL(serio_open);

/**
 * @brief 驱动在 disconnect 回调里关闭一个 serio 端口
 *
 * @details 若端口提供了 close 回调先调用它停止硬件侧接收，再用 serio_set_drv
 *          把 serio->drv 清空，中断处理从此不再向驱动转发数据。
 *          顺序上是"先关端口、后解绑"，故 close 期间驱动仍能访问端口私有数据。
 *          由驱动的 disconnect 方法调用，调用链上一般已持有 serio_mutex。
 *
 * @param[in,out] serio 要关闭的端口；返回时其 drv 字段一定为 NULL
 */
void serio_close(struct serio *serio)
{
    if (serio->close) {
        serio->close(serio);
    }

    serio_set_drv(serio, NULL);
}

EXPORT_SYMBOL(serio_close);

/**
 * @brief 传输层收到一个字节时把数据交给端口上的驱动
 *
 * @details 由底层端口驱动（i8042、ambakmi，以及 synaptics 的透传口）在收到一个
 *          串行数据字节后调用。执行流程：
 *          1) 用 spin_lock_irq_save 持端口自旋锁并关中断，使同一端口的数据处理
 *             不会重入，且能安全读取随时可能被改动的 serio->drv；
 *          2) serio->drv 非空（用 !! 判空后再套 likely）时，把数据与标志位原样
 *             转给驱动的 interrupt 回调，并以它的返回值作为本函数结果；
 *          3) 端口上没有驱动、而 dfl 又为 0（说明这个字节本身没有超时、校验、
 *             帧错误）时，认为可能是刚接上设备，投递 SERIO_RESCAN_PORT 事件
 *             异步重扫并返回 IRQ_HANDLED；
 *          4) 没有驱动且 dfl 非 0 时不做任何处理，落到初值 IRQ_NONE。
 *          解锁后才返回，serio_rescan 只是把事件排入链表，不在中断上下文里做探测。
 * @note 本仓 linux/serio.h 中的声明第三个形参写作 flags，定义处写作 dfl，
 *       两侧名字不一致（属既有代码问题，注释只能与本文件签名逐字对齐）。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] serio 收到数据的端口
 * @param[in] data  端口收到的一字节原始数据
 * @param[in] dfl   数据标志位，为 0 表示数据有效，否则携带 SERIO_TIMEOUT、
 *                  SERIO_PARITY、SERIO_FRAME 之类的错误位
 * @return 已绑定驱动时为驱动 interrupt 回调的返回值；无驱动但数据有效时为
 *         IRQ_HANDLED；无驱动且数据带错误标志时为 IRQ_NONE
 */
irqreturn_t serio_interrupt(struct serio *serio, unsigned char data, uint32_t dfl)
{
    irq_flags_t flags;
    irqreturn_t ret = IRQ_NONE;

    spin_lock_irq_save(&serio->lock, flags);

    if (likely(!!serio->drv)) {
        ret = serio->drv->interrupt(serio, data, dfl);
    } else if (!dfl) {
        serio_rescan(serio);
        ret = IRQ_HANDLED;
    }

    spin_unlock_irq_restore(&serio->lock, flags);

    return ret;
}

EXPORT_SYMBOL(serio_interrupt);

/* serio 总线的回调表：匹配、探测、解绑、关机四个钩子，设备核心据此驱动本文件 */
static struct bus_type serio_bus = {
    .name     = "serio",
    .match    = serio_bus_match,
    .probe    = serio_driver_probe,
    .remove   = serio_driver_remove,
    .shutdown = serio_shutdown,
};

/**
 * @brief serio 模块初始化：向设备驱动框架注册 serio 总线
 *
 * @details 由文件末尾的 VMM_DECLARE_MODULE 通过 MODULE_INIT 挂入模块表，
 *          在驱动模块加载阶段调用。只有一步：bus_register（本仓实现
 *          vmm_device_driver_register_bus）按总线名 serio 查重后把 serio_bus
 *          挂进全局总线链表，并初始化其锁、设备链表、驱动链表与通知链；
 *          失败时 pr_err 打印错误码并把错误码原样返回。
 * @note 事件链表 serio_event_list 与工作项无需初始化，它们在定义时即已就绪。
 *
 * @return 0 表示注册成功；VMM_ERR_FAIL（-1）表示入参为空，
 *         VMM_ERR_INVALID（-5）表示总线上已有同名总线
 */
static int __init serio_init(void)
{
    int error;

    error = bus_register(&serio_bus);

    if (error) {
        pr_err("Failed to register serio bus, error: %d\n", error);
        return error;
    }

    return 0;
}

/**
 * @brief serio 模块退出：注销总线并取消尚未执行的事件工作项
 *
 * @details 由 VMM_DECLARE_MODULE 通过 MODULE_EXIT 挂入模块表。
 *          1) bus_unregister（本仓实现 vmm_device_driver_unregister_bus）按名字找到
 *             已注册的 serio 总线，在总线锁内对其做关机：逐个设备调用
 *             serio_shutdown 让驱动清理，随后把设备从总线链表摘除、清除
 *             is_registered 并做一次 put_device，最后把总线自身从全局链表摘除
 *             （返回值未被检查）；
 *          2) cancel_work_sync（本仓实现 vmm_workqueue_stop_work）取消工作项：
 *             若工作项正在执行则以 udelay 忙等其结束，否则把仍在排队的工作项从
 *             工作队列链表上摘掉并清除状态位。
 *          正常路径此时不应再有未处理的事件，取消工作项只是为了避免遗留的调度标记。
 * @note 总线关机只做了一次 put_device，而端口在 device_add 时取得过额外引用，
 *       故其引用计数只从 2 降到 1，serio_release_port 与 kfree 都不会被触发：
 *       退出后 serio_list、各端口对象以及事件链表都原样残留（模块退出路径上的
 *       内存未回收）。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit serio_exit(void)
{
    bus_unregister(&serio_bus);

    /*
     * 此时不应再有未处理的事件，但工作项可能仍排在队列里，
     * 因此直接取消它即可。
     */
    cancel_work_sync(&serio_event_work);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
