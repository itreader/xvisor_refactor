/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file vexpress-config.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Versatile Express config bridge implementation
 *
 * Adapted from linux/drivers/mfd/vexpres-config.c
 *
 * Copyright (C) 2012 ARM Limited
 *
 * The original source is licensed under GPL.
 */

#include <arch_barrier.h>
#include <libs/bitmap.h>
#include <libs/list.h>
#include <libs/stringlib.h>
#include <vmm_completion.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#include <linux/vexpress.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define VEXPRESS_CONFIG_MAX_BRIDGES 2

struct vexpress_config_bridge {
    vmm_device_tree_node_t             *node;
    struct vexpress_config_bridge_info *info;
    list_head_t                         transactions;
    vmm_spinlock_t                      transactions_lock;
} vexpress_config_bridges[VEXPRESS_CONFIG_MAX_BRIDGES];

static DECLARE_BITMAP(vexpress_config_bridges_map, array_size(vexpress_config_bridges));
static DEFINE_SPINLOCK(vexpress_config_bridges_lock);

/**
 * @brief 注册一个 Versatile Express 配置桥
 *
 * @details 实现要点：
 *          - 在 vexpress_config_bridges_lock 保护下，从桥位图
 *            vexpress_config_bridges_map 中取第一个空闲槽位；
 *          - 槽位已满（共 VEXPRESS_CONFIG_MAX_BRIDGES 个）时打印错误并返回 NULL；
 *          - 占用槽位、增加设备树节点引用计数，记录节点与操作集 info，
 *            初始化事务链表与事务自旋锁。
 *
 * @param[in] node 配置桥对应的设备树节点
 * @param[in] info 桥操作集（name、func_get/func_put/func_exec 等）
 *
 * @return 成功返回桥描述符指针，失败（槽位耗尽）返回 NULL
 */

struct vexpress_config_bridge *vexpress_config_bridge_register(vmm_device_tree_node_t *node, struct vexpress_config_bridge_info *info)
{
    struct vexpress_config_bridge *bridge;
    int                            i;

    DPRINTF("Registering bridge '%s'\n", info->name);

    vmm_spin_lock(&vexpress_config_bridges_lock);
    i = find_first_zero_bit(vexpress_config_bridges_map, array_size(vexpress_config_bridges));

    if (i >= array_size(vexpress_config_bridges)) {
        vmm_printf("Can't register more bridges!\n");
        vmm_spin_unlock(&vexpress_config_bridges_lock);
        return NULL;
    }

    __set_bit(i, vexpress_config_bridges_map);
    bridge = &vexpress_config_bridges[i];

    vmm_device_tree_ref_node(node);
    bridge->node = node;
    bridge->info = info;
    INIT_LIST_HEAD(&bridge->transactions);
    INIT_SPIN_LOCK(&bridge->transactions_lock);

    vmm_spin_unlock(&vexpress_config_bridges_lock);

    return bridge;
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_bridge_register);

/**
 * @brief 注销一个 Versatile Express 配置桥
 *
 * @details 先在 vexpress_config_bridges_lock 保护下清除桥位图中对应位，
 *          然后检查并等待未完成事务结束，最后释放设备树节点引用。
 *
 * @param[in] bridge 待注销的桥描述符
 *
 * @note 属代码现状，本批仅登记不改：函数把桥结构整体拷贝到局部变量
 *       __bridge，随后用 list_empty() 判断“链表为空”并空转等待。
 *       由于拷贝后的链表头地址与原链表头不同，list_empty() 恒为假，
 *       只要执行到这里就会无限自旋（空链表同样如此），存在挂死风险。
 */

void vexpress_config_bridge_unregister(struct vexpress_config_bridge *bridge)
{
    struct vexpress_config_bridge __bridge = *bridge;
    int i;

    vmm_spin_lock(&vexpress_config_bridges_lock);

    for (i = 0; i < array_size(vexpress_config_bridges); i++) {
        if (&vexpress_config_bridges[i] == bridge) {
            __clear_bit(i, vexpress_config_bridges_map);
        }
    }

    vmm_spin_unlock(&vexpress_config_bridges_lock);

    WARN_ON(!list_empty(&__bridge.transactions));

    while (!list_empty(&__bridge.transactions)) {
        arch_smp_mb(); /* FIXME: cpu_relax(); */
    }

    vmm_device_tree_dref_node(__bridge.node);
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_bridge_unregister);

struct vexpress_config_func {
    struct vexpress_config_bridge *bridge;
    void                          *func;
};

/**
 * @brief 获取访问某个配置寄存器的函数句柄
 *
 * @details 实现要点：
 *          - 若同时给出 dev 与 node，要求 dev->of_node == node；
 *            只给出 dev 时使用 dev->of_node；
 *          - 从 node 起沿父节点向上查找 "arm,vexpress,config-bridge" 属性，
 *            找到后把该属性解析为 phandle 对应的节点作为桥节点；
 *          - 在桥锁保护下，在已注册且位图置位的桥中查找节点匹配者，
 *            调用其 info->func_get(dev, node) 取得底层句柄；
 *          - 未找到桥或句柄时释放内存并返回 NULL。
 *
 * @param[in] dev 设备指针，可为 NULL
 * @param[in] node 设备树节点，可为 NULL（此时取 dev->of_node）
 *
 * @return 成功返回函数句柄（需用 vexpress_config_func_put 释放），失败返回 NULL
 */

struct vexpress_config_func *__vexpress_config_func_get(vmm_device_t *dev, vmm_device_tree_node_t *node)
{
    vmm_device_tree_node_t      *bridge_node;
    struct vexpress_config_func *func;
    int                          i;

    if (WARN_ON(dev && node && dev->of_node != node)) {
        return NULL;
    }

    if (dev && !node) {
        node = dev->of_node;
    }

    func = vmm_zalloc(sizeof(*func));

    if (!func) {
        return NULL;
    }

    bridge_node = node;

    while (bridge_node) {
        uint32_t prop;

        if (vmm_device_tree_read_u32(bridge_node, "arm,vexpress,config-bridge", &prop) == VMM_OK) {
            bridge_node = vmm_device_tree_find_node_by_phandle(prop);
            vmm_device_tree_dref_node(bridge_node);
            break;
        }

        bridge_node = bridge_node->parent;
    }

    vmm_spin_lock(&vexpress_config_bridges_lock);

    for (i = 0; i < array_size(vexpress_config_bridges); i++) {
        struct vexpress_config_bridge *bridge = &vexpress_config_bridges[i];

        if (test_bit(i, vexpress_config_bridges_map) && bridge->node == bridge_node) {
            func->bridge = bridge;
            func->func   = bridge->info->func_get(dev, node);
            break;
        }
    }

    vmm_spin_unlock(&vexpress_config_bridges_lock);

    if (!func->func) {
        vmm_free(func);
        return NULL;
    }

    return func;
}

VMM_ERR_XPORT_SYMBOL(__vexpress_config_func_get);

/**
 * @brief 释放配置函数句柄
 *
 * @details 先调用所属桥的 info->func_put() 释放底层句柄，再释放本层包装结构。
 *
 * @param[in] func 由 __vexpress_config_func_get() 返回的句柄
 */

void vexpress_config_func_put(struct vexpress_config_func *func)
{
    func->bridge->info->func_put(func->func);
    vmm_free(func);
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_func_put);

struct vexpress_config_trans {
    struct vexpress_config_func *func;
    int                          offset;
    bool                         write;
    uint32_t                    *data;
    int                          status;
    vmm_completion_t             completion;
    list_head_t                  list;
};

/**
 * @brief 打印一条配置事务的调试信息
 *
 * @details 输出动作描述、读/写类型、事务地址、底层句柄、偏移、数据与状态。
 *          仅在定义 DEBUG 时通过 DPRINTF 输出，否则为空操作。
 *
 * @param[in] what 动作描述（如 "Executing"、"Queuing"）
 * @param[in] trans 待打印的事务
 */

static void vexpress_config_dump_trans(const char *what, struct vexpress_config_trans *trans)
{
    DPRINTF(
        "%s %s trans %p func 0x%p offset %d data 0x%x status %d\n", what, trans->write ? "write" : "read", trans, trans->func->func, trans->offset,
        trans->data ? *trans->data : 0, trans->status);
}

/**
 * @brief 调度一条配置事务
 *
 * @details 实现要点：
 *          - 初始化事务完成量，状态预置为 VMM_ERR_FAULT；
 *          - 在桥的事务锁（关中断）保护下判断链表是否为空：
 *            为空则立即调用 info->func_exec() 执行，否则把事务挂到链表尾部；
 *          - func_exec 返回 VEXPRESS_CONFIG_STATUS_DONE 时记录状态，
 *            返回 VEXPRESS_CONFIG_STATUS_WAIT 时排队等待，其余状态直接返回；
 *          - 释放锁后把 func_exec 的原始返回值交给调用者。
 *
 * @param[in,out] trans 事务描述符，status 与链表节点会被修改
 *
 * @return 底层执行返回的状态码（DONE、WAIT 或错误码）
 */

static int vexpress_config_schedule(struct vexpress_config_trans *trans)
{
    int                            status;
    struct vexpress_config_bridge *bridge = trans->func->bridge;
    irq_flags_t                    flags;

    INIT_COMPLETION(&trans->completion);
    trans->status = VMM_ERR_FAULT;

    vmm_spin_lock_irq_save(&bridge->transactions_lock, flags);

    if (list_empty(&bridge->transactions)) {
        vexpress_config_dump_trans("Executing", trans);
        status = bridge->info->func_exec(trans->func->func, trans->offset, trans->write, trans->data);
    } else {
        vexpress_config_dump_trans("Queuing", trans);
        status = VEXPRESS_CONFIG_STATUS_WAIT;
    }

    switch (status) {
        case VEXPRESS_CONFIG_STATUS_DONE:
            vexpress_config_dump_trans("Finished", trans);
            trans->status = status;
            break;

        case VEXPRESS_CONFIG_STATUS_WAIT:
            list_add_tail(&trans->list, &bridge->transactions);
            break;
        default:
            break;
    }

    vmm_spin_unlock_irq_restore(&bridge->transactions_lock, flags);

    return status;
}

/**
 * @brief 通知配置桥当前事务已完成
 *
 * @details 在事务锁保护下取出链首事务，写入完成状态并唤醒等待者；
 *          随后继续取出排队事务执行，若立即完成（DONE）则同样唤醒，
 *          直到队列为空或遇到需要等待的事务为止。
 *
 * @param[in] bridge 配置桥
 * @param[in] status 链首事务的完成状态
 *
 * @note 属代码现状，本批仅登记不改：函数未检查事务链表是否为空，
 *       若在没有未完成事务时被调用，list_first_entry() 会返回非法的
 *       链表头地址并写入其 status 字段。
 */

void vexpress_config_complete(struct vexpress_config_bridge *bridge, int status)
{
    struct vexpress_config_trans *trans;
    irq_flags_t                   flags;
    const char                   *message = "Completed";

    vmm_spin_lock_irq_save(&bridge->transactions_lock, flags);

    trans         = list_first_entry(&bridge->transactions, struct vexpress_config_trans, list);
    trans->status = status;

    do {
        vexpress_config_dump_trans(message, trans);
        list_del(&trans->list);
        vmm_completion_complete(&trans->completion);

        if (list_empty(&bridge->transactions)) {
            break;
        }

        trans = list_first_entry(&bridge->transactions, struct vexpress_config_trans, list);
        vexpress_config_dump_trans("Executing pending", trans);
        trans->status = bridge->info->func_exec(trans->func->func, trans->offset, trans->write, trans->data);
        message       = "Finished pending";
    } while (trans->status == VEXPRESS_CONFIG_STATUS_DONE);

    vmm_spin_unlock_irq_restore(&bridge->transactions_lock, flags);
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_complete);

/**
 * @brief 等待配置事务完成
 *
 * @details 阻塞在事务的完成量上，被唤醒后返回事务记录的最终状态。
 *
 * @param[in] trans 已排队的事务
 *
 * @return 事务完成状态；VMM_ERR_FAULT 表示未被正常完成
 */

int vexpress_config_wait(struct vexpress_config_trans *trans)
{
    vmm_completion_wait(&trans->completion);

    return trans->status;
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_wait);

/**
 * @brief 读取配置寄存器
 *
 * @details 在栈上构造一个读事务（write = false，data 指向调用者的缓冲区）
 *          并交给 vexpress_config_schedule()；若返回 WAIT 则等待完成量，
 *          底层实现会把读到的值写回 data。
 *
 * @param[in] func 配置函数句柄
 * @param[in] offset 寄存器偏移
 * @param[out] data 读出的数据
 *
 * @return VEXPRESS_CONFIG_STATUS_DONE 表示成功，否则为错误码
 */

int vexpress_config_read(struct vexpress_config_func *func, int offset, uint32_t *data)
{
    struct vexpress_config_trans trans = {
        .func   = func,
        .offset = offset,
        .write  = false,
        .data   = data,
        .status = 0,
    };
    int status = vexpress_config_schedule(&trans);

    if (status == VEXPRESS_CONFIG_STATUS_WAIT) {
        status = vexpress_config_wait(&trans);
    }

    return status;
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_read);

/**
 * @brief 写入配置寄存器
 *
 * @details 在栈上构造一个写事务（write = true，data 指向形参副本）
 *          并交给 vexpress_config_schedule()；若返回 WAIT 则等待完成量。
 *
 * @param[in] func 配置函数句柄
 * @param[in] offset 寄存器偏移
 * @param[in] data 待写入的值
 *
 * @return VEXPRESS_CONFIG_STATUS_DONE 表示成功，否则为错误码
 */

int vexpress_config_write(struct vexpress_config_func *func, int offset, uint32_t data)
{
    struct vexpress_config_trans trans = {
        .func   = func,
        .offset = offset,
        .write  = true,
        .data   = &data,
        .status = 0,
    };
    int status = vexpress_config_schedule(&trans);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (status == VEXPRESS_CONFIG_STATUS_WAIT) {
        status = vexpress_config_wait(&trans);
    }

    return status;
}

VMM_ERR_XPORT_SYMBOL(vexpress_config_write);
