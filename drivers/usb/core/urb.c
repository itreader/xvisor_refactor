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
 * @file urb.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Implementation of urb management APIs
 */

#include <arch_atomic.h>
#include <drv/usb.h>
#include <drv/usb/hcd.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/**
 * @brief 就地初始化一个 URB 结构
 *
 * @details 清零整个结构体，把引用计数置为 1，并初始化 urb_list 链表头。
 *      不设置 release 回调，因此用它初始化的栈上 URB 不能再交给
 *      usb_free_urb() 释放（需自行管理生命周期）。
 *
 * @param[in,out] urb 待初始化的 URB；为 NULL 时直接返回。
 */

void usb_init_urb(struct urb *urb)
{
    if (!urb) {
        return;
    }

    memset(urb, 0, sizeof(*urb));
    arch_atomic_write(&urb->refcnt, 1);
    INIT_LIST_HEAD(&urb->urb_list);
}

VMM_ERR_XPORT_SYMBOL(usb_init_urb);

/**
 * @brief URB 的默认释放回调
 *
 * @details 作为 usb_alloc_urb() 分配的 URB 的 urb->release，在引用计数降为 0
 *      时由 usb_free_urb() 调用，把 URB 内存归还给 VMM 堆。
 *
 * @param[in] urb 待释放的 URB，由 usb_alloc_urb() 分配。
 */

static void usb_release_urb(struct urb *urb)
{
    vmm_free(urb);
}

/**
 * @brief 从堆上分配并初始化一个 URB
 *
 * @details 通过 vmm_malloc() 分配 struct urb，随后 usb_init_urb() 清零并把
 *      引用计数置 1，最后挂上默认释放回调 usb_release_urb，因此可安全地用
 *      usb_free_urb() 释放。
 *
 * @return 成功返回引用计数为 1 的 URB；分配失败打印错误并返回 NULL。
 */

struct urb *usb_alloc_urb(void)
{
    struct urb *urb;

    urb = vmm_malloc(sizeof(struct urb));

    if (!urb) {
        vmm_printf("%s: vmm_malloc() failed\n", __func__);
        return NULL;
    }

    usb_init_urb(urb);
    urb->release = usb_release_urb;

    return urb;
}

VMM_ERR_XPORT_SYMBOL(usb_alloc_urb);

/**
 * @brief 增加 URB 的引用计数
 *
 * @details 原子加一，用于在异步传输期间让多个使用者共享同一 URB；
 *      每次 usb_ref_urb() 都必须配对一次 usb_free_urb()。
 *
 * @param[in,out] urb 目标 URB；为 NULL 时静默返回。
 */

void usb_ref_urb(struct urb *urb)
{
    if (urb) {
        arch_atomic_add(&urb->refcnt, 1);
    }
}

VMM_ERR_XPORT_SYMBOL(usb_ref_urb);

/**
 * @brief 减少 URB 的引用计数并在归零时释放
 *
 * @details 原子减一，仅当计数降为 0 时调用 urb->release（通常是
 *      usb_release_urb）真正释放内存；没有 release 回调时什么也不做，
 *      便于栈上 URB 复用同一套计数逻辑。
 *
 * @param[in,out] urb 目标 URB；为 NULL 时静默返回。
 */

void usb_free_urb(struct urb *urb)
{
    if (!urb) {
        return;
    }

    if (arch_atomic_sub_return(&urb->refcnt, 1)) {
        return;
    }

    if (urb->release) {
        urb->release(urb);
    }
}

VMM_ERR_XPORT_SYMBOL(usb_free_urb);

/**
 * @brief 把 URB 提交给所属主机控制器
 *
 * @details 提交前做参数校验并重置状态：urb->status 置为 VMM_ERR_BUSY、
 *      actual_length 清零，然后转交 usb_hcd_submit_urb() 排队。若
 *      urb->hcprivate 非空，说明该 URB 仍在队列中（或已被 HCD 接管），
 *      拒绝重复提交。
 *
 * @param[in,out] urb 待提交的 URB，须已设置 dev、pipe 与传输缓冲区。
 *
 * @return VMM_OK 表示已被 HCD 接受；urb 为 NULL 或仍被占用时返回
 *      VMM_ERR_INVALID；其余为 HCD 返回的错误码。
 */

int usb_submit_urb(struct urb *urb)
{
    if (!urb || urb->hcprivate) {
        return VMM_ERR_INVALID;
    }

    urb->status        = VMM_ERR_BUSY;
    urb->actual_length = 0;

    return usb_hcd_submit_urb(urb);
}

VMM_ERR_XPORT_SYMBOL(usb_submit_urb);

/**
 * @brief 请求取消一个已提交的 URB
 *
 * @details 先校验 URB 及其所属设备，再调用 usb_hcd_unlink_urb() 让 HCD 从
 *      队列中摘除该 URB。取消是异步的，函数返回时 URB 可能仍未真正完成，
 *      完成回调稍后才会被调用。
 *
 * @param[in] urb 要取消的 URB。
 * @param[in] status 调用者期望的取消原因，本实现不使用。
 *
 * @return VMM_OK 表示取消请求已受理；urb 为 NULL 返回 VMM_ERR_INVALID；
 *      urb->dev 为空返回 VMM_ERR_NODEV；其余为 HCD 返回的错误码。
 *
 * @note 属代码现状，本批仅登记不改：参数 status 被完全忽略，HCD 一律收到
 *      硬编码的 VMM_ERR_FAIL 作为取消状态。
 */

int usb_unlink_urb(struct urb *urb, int status)
{
    if (!urb) {
        return VMM_ERR_INVALID;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!urb->dev) {
        return VMM_ERR_NODEV;
    }

    return usb_hcd_unlink_urb(urb, VMM_ERR_FAIL);
}

VMM_ERR_XPORT_SYMBOL(usb_unlink_urb);
