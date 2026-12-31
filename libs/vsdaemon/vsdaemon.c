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
 * @file vsdaemon.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief vserial 守护进程库实现
 */

#include <libs/stringlib.h>
#include <libs/vsdaemon.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>

#define MODULE_DESC      "vserial daemon library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY VSDAEMON_IPRIORITY
#define MODULE_INIT      vsdaemon_init
#define MODULE_EXIT      vsdaemon_exit

struct vsdaemon_control {
    vmm_mutex_t          vsd_list_lock;
    double_list_t        vsd_list;
    double_list_t        vsd_trans_list;
    vmm_notifier_block_t vser_client;
};

static struct vsdaemon_control vsdc;

/**
 * @brief 注册一个 vsdaemon 传输实现
 *
 * @details 在全局传输链表中按名称查重，重复则失败；否则初始化链表节点、
 *          清零引用计数并追加到链表尾部。调用者必须处于调度器孤儿上下文
 *          （函数内部有 BUG_ON 校验）。
 *
 * @param[in] trans 待注册的传输实现，name 字段需已初始化
 *
 * @return VMM_OK 表示成功；trans 为空返回 VMM_ERR_INVALID；同名传输已存在
 *         返回 VMM_ERR_EXIST
 */

int vsdaemon_transport_register(struct vsdaemon_transport *trans)
{
    int                        rc = VMM_OK;
    bool                       found;
    struct vsdaemon_transport *t;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!trans) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    found = FALSE;
    list_for_each_entry(t, &vsdc.vsd_trans_list, head)
    {
        if (!strncmp(t->name, trans->name, sizeof(t->name))) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        rc = VMM_ERR_EXIST;
        goto fail;
    }

    INIT_LIST_HEAD(&trans->head);
    trans->use_count = 0;
    list_add_tail(&trans->head, &vsdc.vsd_trans_list);

fail:
    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_transport_register);

/**
 * @brief 注销一个 vsdaemon 传输实现
 *
 * @details 按指针在全局链表中查找；未找到或仍被守护进程引用时失败，否则
 *          从链表摘除。调用者必须处于调度器孤儿上下文（函数内部有 BUG_ON
 *          校验）。
 *
 * @param[in] trans 待注销的传输实现
 *
 * @return VMM_OK 表示成功；trans 为空返回 VMM_ERR_INVALID；未注册返回
 *         VMM_ERR_NOTAVAIL；引用计数非零返回 VMM_ERR_BUSY
 */

int vsdaemon_transport_unregister(struct vsdaemon_transport *trans)
{
    int                        rc = VMM_OK;
    bool                       found;
    struct vsdaemon_transport *t;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!trans) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    found = FALSE;
    list_for_each_entry(t, &vsdc.vsd_trans_list, head)
    {
        if (t == trans) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        rc = VMM_ERR_NOTAVAIL;
        goto fail;
    }

    if (trans->use_count) {
        rc = VMM_ERR_BUSY;
        goto fail;
    }

    list_del(&trans->head);

fail:
    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_transport_unregister);

/**
 * @brief 按名称查找已注册的传输实现
 *
 * @details 调用者必须持有 vsdc.vsd_list_lock，函数本身不加锁。
 *
 * @param[in] trans 传输名称
 *
 * @return 找到返回传输指针，否则返回 NULL
 */
static struct vsdaemon_transport *__vsdaemon_transport_find(const char *trans)
{
    bool                       found;
    struct vsdaemon_transport *t;

    found = FALSE;
    list_for_each_entry(t, &vsdc.vsd_trans_list, head)
    {
        if (!strncmp(t->name, trans, sizeof(t->name))) {
            found = TRUE;
            break;
        }
    }

    return (found) ? t : NULL;
}

/**
 * @brief 按索引获取已注册的传输实现
 *
 * @details 索引从 0 开始，遍历时逐次递减；调用者必须处于调度器孤儿上下文
 *          （函数内部有 BUG_ON 校验）。返回的指针不计引用计数。
 *
 * @param[in] index 传输索引
 *
 * @return 找到返回传输指针；index 为负或越界返回 NULL
 */

struct vsdaemon_transport *vsdaemon_transport_get(int index)
{
    bool                       found;
    struct vsdaemon_transport *trans;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (index < 0) {
        return NULL;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    trans = NULL;
    found = FALSE;
    list_for_each_entry(trans, &vsdc.vsd_trans_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    if (!found) {
        return NULL;
    }

    return trans;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_transport_get);

/**
 * @brief 统计已注册的传输实现数量
 *
 * @details 在锁保护下遍历全局传输链表。调用者必须处于调度器孤儿上下文
 *          （函数内部有 BUG_ON 校验）。
 *
 * @return 已注册的传输实现数量
 */

uint32_t vsdaemon_transport_count(void)
{
    uint32_t                   retval = 0;
    struct vsdaemon_transport *trans;

    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    list_for_each_entry(trans, &vsdc.vsd_trans_list, head)
    {
        retval++;
    }

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_transport_count);

/**
 * @brief vserial 接收回调，把字符转交给当前传输实现
 *
 * @param[in] vser 虚拟串口（未使用）
 * @param[in] private vsdaemon 实例
 * @param[in] ch 收到的字符
 */

static void vsdaemon_vserial_recv(struct vmm_vserial *vser, void *private, uint8_t ch)
{
    struct vsdaemon *vsd = private;

    vsd->trans->receive_char(vsd, ch);
}

/**
 * @brief vsdaemon 工作线程入口
 *
 * @param[in] data vsdaemon 实例
 *
 * @return 传输实现 main_loop 的返回值
 */

static int vsdaemon_main(void *data)
{
    struct vsdaemon *vsd = data;

    return vsd->trans->main_loop(vsd);
}

/**
 * @brief 创建并启动一个 vsdaemon 实例
 *
 * @details 先按名称查找虚拟串口与传输实现，再检查守护进程名是否重复；
 *          随后分配实例、调用传输的 setup、注册 vserial 接收者并创建工作
 *          线程，最后加入全局链表、增加传输引用计数并启动线程。任一步失败
 *          都会回滚已完成的步骤。调用者必须处于调度器孤儿上下文，且整个
 *          创建过程持有 vsdc.vsd_list_lock。
 *
 * @param[in] transport_name 传输实现名称
 * @param[in] vserial_name 关联的虚拟串口名称
 * @param[in] daemon_name 新守护进程名称
 * @param[in] argc 传给传输 setup 的参数个数
 * @param[in] argv 传给传输 setup 的参数数组
 *
 * @return VMM_OK 表示成功；参数为空、串口或传输不存在时返回
 *         VMM_ERR_INVALID；名称重复返回 VMM_ERR_EXIST；内存不足返回
 *         VMM_ERR_NOMEM；其余为 setup、接收者注册或线程创建的错误码
 */

int vsdaemon_create(const char *transport_name, const char *vserial_name, const char *daemon_name, int argc, char **argv)
{
    int                        rc = VMM_OK;
    bool                       found;
    struct vsdaemon           *vsd;
    struct vsdaemon_transport *trans;
    struct vmm_vserial        *vser;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!transport_name || !vserial_name || !daemon_name) {
        return VMM_ERR_INVALID;
    }

    vser = vmm_vserial_find(vserial_name);

    if (!vser) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    trans = __vsdaemon_transport_find(transport_name);

    if (!trans) {
        rc = VMM_ERR_INVALID;
        goto fail1;
    }

    found = FALSE;
    list_for_each_entry(vsd, &vsdc.vsd_list, head)
    {
        if (!strncmp(vsd->name, daemon_name, sizeof(vsd->name))) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        rc = VMM_ERR_EXIST;
        goto fail1;
    }

    vsd = vmm_zalloc(sizeof(struct vsdaemon));

    if (!vsd) {
        rc = VMM_ERR_NOMEM;
        goto fail1;
    }

    INIT_LIST_HEAD(&vsd->head);
    strlcpy(vsd->name, daemon_name, sizeof(vsd->name) - 1);
    vsd->trans = trans;
    vsd->vser  = vser;

    rc         = vsd->trans->setup(vsd, argc, argv);

    if (rc) {
        goto fail2;
    }

    rc = vmm_vserial_register_receiver(vser, &vsdaemon_vserial_recv, vsd);

    if (rc) {
        goto fail3;
    }

    vsd->thread = vmm_threads_create(vsd->name, &vsdaemon_main, vsd, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!vsd->thread) {
        rc = VMM_ERR_FAIL;
        goto fail4;
    }

    list_add_tail(&vsd->head, &vsdc.vsd_list);
    vsd->trans->use_count++;

    vmm_threads_start(vsd->thread);

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return VMM_OK;

fail4:
    vmm_vserial_unregister_receiver(vser, &vsdaemon_vserial_recv, vsd);
fail3:
    vsd->trans->cleanup(vsd);
fail2:
    vmm_free(vsd);
fail1:
    vmm_mutex_unlock(&vsdc.vsd_list_lock);
    return rc;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_create);

/**
 * @brief 停止并释放一个 vsdaemon 实例
 *
 * @details 调用者必须持有 vsdc.vsd_list_lock。依次停止并销毁工作线程、
 *          减少传输引用计数、从全局链表摘除、注销 vserial 接收者、调用
 *          传输 cleanup 并释放实例。
 *
 * @param[in] vsd 要销毁的实例
 *
 * @return 始终返回 VMM_OK
 */
static int __vsdaemon_destroy(struct vsdaemon *vsd)
{
    vmm_threads_stop(vsd->thread);

    vsd->trans->use_count--;
    list_del(&vsd->head);

    vmm_threads_destroy(vsd->thread);

    vmm_vserial_unregister_receiver(vsd->vser, &vsdaemon_vserial_recv, vsd);

    vsd->trans->cleanup(vsd);

    vmm_free(vsd);

    return VMM_OK;
}

/**
 * @brief 按名称销毁 vsdaemon 实例
 *
 * @param[in] daemon_name 守护进程名称
 *
 * @return VMM_OK 表示成功；名称为空或未找到对应实例时返回 VMM_ERR_INVALID
 */

int vsdaemon_destroy(const char *daemon_name)
{
    int              rc = VMM_OK;
    bool             found;
    struct vsdaemon *vsd;

    if (!daemon_name) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    vsd   = NULL;
    found = FALSE;
    list_for_each_entry(vsd, &vsdc.vsd_list, head)
    {
        if (!strncmp(vsd->name, daemon_name, sizeof(vsd->name))) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        rc = VMM_ERR_INVALID;
        goto done;
    }

    rc = __vsdaemon_destroy(vsd);

done:
    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_destroy);

/**
 * @brief 按索引获取 vsdaemon 实例
 *
 * @details 索引从 0 开始，遍历时逐次递减；调用者必须处于调度器孤儿上下文
 *          （函数内部有 BUG_ON 校验）。返回的指针不计引用计数。
 *
 * @param[in] index 实例索引
 *
 * @return 找到返回实例指针；index 为负或越界返回 NULL
 */

struct vsdaemon *vsdaemon_get(int index)
{
    bool             found;
    struct vsdaemon *vsd;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (index < 0) {
        return NULL;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    vsd   = NULL;
    found = FALSE;
    list_for_each_entry(vsd, &vsdc.vsd_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    if (!found) {
        return NULL;
    }

    return vsd;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_get);

/**
 * @brief 统计当前存活的 vsdaemon 实例数量
 *
 * @details 在锁保护下遍历全局实例链表。调用者必须处于调度器孤儿上下文
 *          （函数内部有 BUG_ON 校验）。
 *
 * @return 实例数量
 */

uint32_t vsdaemon_count(void)
{
    uint32_t         retval = 0;
    struct vsdaemon *vsd;

    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_mutex_lock(&vsdc.vsd_list_lock);

    list_for_each_entry(vsd, &vsdc.vsd_list, head)
    {
        retval++;
    }

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(vsdaemon_count);

/**
 * @brief vserial 事件通知回调，清理绑定的守护进程
 *
 * @details 仅处理 VMM_VSERIAL_EVENT_DESTROY 事件：循环销毁所有绑定到被
 *          销毁虚拟串口的守护进程；其他事件直接忽略。
 *
 * @param[in] nb 通知器块
 * @param[in] evt 事件类型
 * @param[in] data vmm_vserial_event 事件数据
 *
 * @return 未处理或没有匹配实例时返回 NOTIFY_DONE；至少销毁一个实例时
 *         返回 NOTIFY_OK
 */

static int vsdaemon_vserial_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    bool                      found;
    uint32_t                  destroy_count = 0;
    struct vsdaemon          *vsd;
    struct vmm_vserial_event *e = data;

    if (evt != VMM_VSERIAL_EVENT_DESTROY) {
        /* We are only interested in destroy events so,
         * don't care about this event.
         */
        return NOTIFY_DONE;
    }

    vmm_mutex_lock(&vsdc.vsd_list_lock);

again:
    found = FALSE;
    vsd   = NULL;
    list_for_each_entry(vsd, &vsdc.vsd_list, head)
    {
        if (vsd->vser == e->vser) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        __vsdaemon_destroy(vsd);
        destroy_count++;
        goto again;
    }

    vmm_mutex_unlock(&vsdc.vsd_list_lock);

    if (!destroy_count) {
        /* Did not find suitable vsdaemon so,
         * don't care about this event.
         */
        return NOTIFY_DONE;
    }

    return NOTIFY_OK;
}

/**
 * @brief vsdaemon 库初始化
 *
 * @details 清零全局控制块、初始化互斥锁与两条链表，并注册 vserial 客户端。
 *
 * @return VMM_OK 表示成功；否则为通知器注册的错误码
 */

static int __init vsdaemon_init(void)
{
    int rc;

    memset(&vsdc, 0, sizeof(vsdc));

    INIT_MUTEX(&vsdc.vsd_list_lock);
    INIT_LIST_HEAD(&vsdc.vsd_list);
    INIT_LIST_HEAD(&vsdc.vsd_trans_list);

    vsdc.vser_client.notifier_call = &vsdaemon_vserial_notification;
    vsdc.vser_client.priority      = 0;
    rc                             = vmm_vserial_register_client(&vsdc.vser_client);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit vsdaemon_exit(void)
{
    vmm_vserial_unregister_client(&vsdc.vser_client);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
