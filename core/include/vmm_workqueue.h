/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file vmm_workqueue.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 工作队列（特殊工作线程）接口
 *
 * @details 提供工作项、延迟工作项和工作队列的定义与操作接口；
 *          每个工作队列由一个内核线程负责取出并执行其中的工作项。
 */

#ifndef __VMM_WORKQUEUE_H__
#define __VMM_WORKQUEUE_H__

#include <libs/list.h>
#include <vmm_completion.h>
#include <vmm_spinlocks.h>
#include <vmm_threads.h>
#include <vmm_timer.h>

/** @brief 工作项状态标志，使用 VMM_WORK_STATE_* 组合 */
enum {
    VMM_WORK_STATE_CREATED    = 0x1, /**< 工作项已初始化但尚未调度 */
    VMM_WORK_STATE_SCHEDULED  = 0x2, /**< 工作项已调度，等待执行 */
    VMM_WORK_STATE_INPROGRESS = 0x4, /**< 工作项正在执行中 */
};

struct vmm_work;
typedef struct vmm_work vmm_work_t;

/**
 * @brief 工作项处理函数类型
 *
 * 参数为指向待处理工作项的指针。
 */
typedef void (*vmm_work_func_t)(vmm_work_t *work);

/**
 * @brief 工作队列结构，管理待执行的异步工作项
 */
struct vmm_workqueue {
    vmm_spinlock_t   lock;       /**< 保护本工作队列的自旋锁 */
    double_list_t    head;       /**< 全局工作队列链表节点（链接到 wqctrl.wq_list） */
    double_list_t    work_list;  /**< 待处理工作项链表 */
    vmm_completion_t work_avail; /**< 有新工作项时唤醒工作线程的完成量 */
    vmm_thread_t    *thread;     /**< 工作队列处理线程 */
};

/**
 * @brief 工作队列子系统控制结构
 */
struct vmm_workqueue_ctrl {
    vmm_spinlock_t        lock;                               /**< 保护控制结构的自旋锁 */
    double_list_t         wq_list;                            /**< 已创建工作队列的全局链表 */
    uint32_t              wq_count;                           /**< 已创建的工作队列数量 */
    struct vmm_workqueue *system_workqueue[CONFIG_CPU_COUNT]; /**< 每个 CPU 的系统工作队列（CPU 上线时创建） */
};

/**
 * @brief 工作项结构，封装一次异步执行及其回调
 */
struct vmm_work {
    vmm_spinlock_t        lock;       /**< 保护工作项状态的自旋锁 */
    double_list_t         head;       /**< 链表节点，用于挂载到工作队列的待处理链表 */
    uint32_t              flags;      /**< 工作项状态标志，使用 VMM_WORK_STATE_* */
    struct vmm_workqueue *wait_queue; /**< 工作项的目标工作队列，调度时设置 */
    vmm_work_func_t       func;       /**< 工作项处理函数 */
};

/**
 * @brief 延迟工作项结构，在指定延迟后执行的工作项
 */
struct vmm_delayed_work {
    vmm_work_t        work;  /**< 内嵌的基础工作项 */
    vmm_timer_event_t event; /**< 延迟调度用的定时器事件，private 指向所属延迟工作项 */
};

/**
 * @brief 初始化工作项
 *
 * @param w 工作项指针
 * @param _f 工作项处理函数
 */
#define INIT_WORK(w, _f)                                                                                                                             \
    do {                                                                                                                                             \
        INIT_SPIN_LOCK(&(w)->lock);                                                                                                                  \
        INIT_LIST_HEAD(&(w)->head);                                                                                                                  \
        (w)->flags      = VMM_WORK_STATE_CREATED;                                                                                                    \
        (w)->wait_queue = NULL;                                                                                                                      \
        (w)->func       = _f;                                                                                                                        \
    } while (0)

/**
 * @brief 初始化延迟工作项
 *
 * @param w 延迟工作项指针
 * @param _f 工作项处理函数
 */
#define INIT_DELAYED_WORK(w, _f)                                                                                                                     \
    do {                                                                                                                                             \
        INIT_WORK(&(w)->work, _f);                                                                                                                   \
        INIT_TIMER_EVENT(&(w)->event, NULL, NULL);                                                                                                   \
    } while (0)

/**
 * @brief 工作项的静态初始化表达式
 *
 * @param n 工作项变量
 * @param f 工作项处理函数
 *
 * @note 仅供 DECLARE_WORK 等初始化宏内部使用
 */
#define __WORK_INITIALIZER(n, f)                                                                                                                     \
    {                                                                                                                                                \
        .lock = __SPINLOCK_INITIALIZER((n).lock), .flags = VMM_WORK_STATE_CREATED, .head = {&(n).head, &(n).head}, .wait_queue = NULL, .func = (f),  \
    }

/**
 * @brief 延迟工作项的静态初始化表达式
 *
 * @param n 延迟工作项变量
 * @param f 工作项处理函数
 *
 * @note 仅供 DECLARE_DELAYED_WORK 等初始化宏内部使用
 */
#define __DELAYED_WORK_INITIALIZER(n, f)                                                                                                             \
    {                                                                                                                                                \
        .work = __WORK_INITIALIZER((n).work, f), .event = __TIMER_EVENT_INITIALIZER((n).event, NULL, NULL),                                          \
    }

/**
 * @brief 声明并初始化工作项
 *
 * @param n 工作项变量名
 * @param f 工作项处理函数
 */
#define DECLARE_WORK(n, f)         vmm_work_t n = __WORK_INITIALIZER(n, f)

/**
 * @brief 声明并初始化延迟工作项
 *
 * @param n 延迟工作项变量名
 * @param f 工作项处理函数
 */
#define DECLARE_DELAYED_WORK(n, f) struct vmm_delayed_work n = __DELAYED_WORK_INITIALIZER(n, f)

/**
 * @brief 设置工作项的处理函数
 *
 * @param _work 工作项指针
 * @param _func 新的工作项处理函数
 */
#define PREPARE_WORK(_work, _func)                                                                                                                   \
    do {                                                                                                                                             \
        (_work)->func = (_func);                                                                                                                     \
    } while (0)

/**
 * @brief 检查工作项是否为新建状态
 *
 * @param work 工作项指针
 * @return 工作项处于新建（已初始化但未调度）状态返回 TRUE；
 *         work 为 NULL 或非新建状态返回 FALSE
 */
bool vmm_workqueue_work_isnew(vmm_work_t *work);

/**
 * @brief 检查工作项是否处于已调度等待执行状态
 *
 * @param work 工作项指针
 * @return 工作项已调度但尚未开始执行返回 TRUE，否则返回 FALSE
 *
 * @note 当前代码树中未找到该接口的实现，上述行为无法通过实现验证
 */
bool vmm_workqueue_work_pending(vmm_work_t *work);

/**
 * @brief 检查工作项是否正在执行中
 *
 * @param work 工作项指针
 * @return 工作项正在执行返回 TRUE；work 为 NULL 或非执行状态
 *         返回 FALSE
 */
bool vmm_workqueue_work_inprogress(vmm_work_t *work);

/**
 * @brief 检查工作项是否已完成
 *
 * @param work 工作项指针
 * @return 工作项既非新建也非已调度/执行中返回 TRUE；
 *         work 为 NULL 时返回 FALSE
 */
bool vmm_workqueue_work_completed(vmm_work_t *work);

/**
 * @brief 调度工作项到指定的工作队列
 *
 * @param wait_queue 目标工作队列指针；为 NULL 时使用当前主机 CPU 的
 *                   系统工作队列
 * @param work 要调度的工作项指针
 * @return 成功返回 VMM_OK；work 为 NULL 返回 VMM_ERR_FAIL；
 *         工作项已处于调度状态返回 VMM_ERR_ALREADY
 */
int vmm_workqueue_schedule_work(struct vmm_workqueue *wait_queue, vmm_work_t *work);

/**
 * @brief 调度延迟工作项到指定的工作队列
 *
 * @param wait_queue 目标工作队列指针；为 NULL 时使用当前主机 CPU 的
 *                   系统工作队列
 * @param work 要调度的延迟工作项指针
 * @param nsecs 延迟时间（纳秒）；为 0 时立即调度
 * @return 成功返回 VMM_OK；work 为 NULL 返回 VMM_ERR_FAIL；
 *         其余为定时器事件启动错误码
 */
int vmm_workqueue_schedule_delayed_work(struct vmm_workqueue *wait_queue, struct vmm_delayed_work *work, uint64_t nsecs);

/**
 * @brief 停止已调度或正在执行的工作项
 *
 * 若工作项正在执行则等待其执行结束，随后清除全部状态位并从
 * 工作队列中摘除。
 *
 * @param work 要停止的工作项指针
 * @return 成功返回 VMM_OK；work 为 NULL 返回 VMM_ERR_FAIL
 */
int vmm_workqueue_stop_work(vmm_work_t *work);

/**
 * @brief 停止已调度或正在执行的延迟工作项
 *
 * 先停止延迟工作的定时器事件，再停止其内嵌的工作项。
 *
 * @param work 要停止的延迟工作项指针
 * @return 成功返回 VMM_OK；work 为 NULL 返回 VMM_ERR_FAIL；
 *         否则返回定时器事件停止的错误码
 */
int vmm_workqueue_stop_delayed_work(struct vmm_delayed_work *work);

/**
 * @brief 刷新工作队列，等待待处理工作项全部被取出
 *
 * @param wait_queue 要刷新的工作队列指针
 * @return 成功返回 VMM_OK；wait_queue 为 NULL 返回 VMM_ERR_FAIL
 *
 * @note 循环唤醒工作线程并让出处理器，直至 work_list 为空；
 *       不等待已经开始执行的工作项结束
 */
int vmm_workqueue_flush(struct vmm_workqueue *wait_queue);

/**
 * @brief 获取工作队列的处理线程
 *
 * @param wait_queue 工作队列指针
 * @return 工作队列的处理线程指针；wait_queue 为 NULL 时返回 NULL
 */
vmm_thread_t *vmm_workqueue_get_thread(struct vmm_workqueue *wait_queue);

/**
 * @brief 根据索引获取工作队列
 *
 * @param index 工作队列索引（从 0 开始）
 * @return 对应索引的工作队列指针；索引非法或不存在返回 NULL
 */
struct vmm_workqueue *vmm_workqueue_index2workqueue(int index);

/**
 * @brief 获取已创建的工作队列数量
 *
 * @return 工作队列数量
 */
uint32_t vmm_workqueue_count(void);

/**
 * @brief 销毁工作队列
 *
 * 先刷新队列并停止后台线程，再从全局链表摘除并释放内存。
 *
 * @param wait_queue 要销毁的工作队列指针
 * @return 成功返回 VMM_OK；wait_queue 为 NULL 返回 VMM_ERR_FAIL；
 *         否则返回刷新或线程停止的错误码
 */
int vmm_workqueue_destroy(struct vmm_workqueue *wait_queue);

/**
 * @brief 创建并启动一个新的工作队列
 *
 * @param name 工作队列（及后台线程）名称
 * @param priority 后台线程优先级
 * @return 成功返回新工作队列指针；名称为 NULL 或内存分配、
 *         线程创建/启动失败时返回 NULL
 */
struct vmm_workqueue *vmm_workqueue_create(const char *name, uint8_t priority);

/**
 * @brief 初始化工作队列子系统
 *
 * 注册 CPU 热插拔通知，由通知回调在各 CPU 上线时创建系统工作队列。
 *
 * @return 成功返回 VMM_OK，失败返回 CPU 热插拔注册错误码
 */
int vmm_workqueue_init(void);

#endif /* __VMM_WORKQUEUE_H__ */
