/**
 * @file workqueue.h
 * @brief Linux workqueue 兼容层
 *
 * 三种类型全部别名到 core 的工作队列对象；三个 system 队列宏统一取 NULL，
 * 表示交给默认队列。队列投递、取消、创建销毁与冲刷都由宏直接转发到
 * vmm_workqueue 系列函数，只有需要把节拍换算成纳秒的延迟投递写成内联函数：
 * 一个固定用默认队列，一个允许指定队列，还有一个从工作对象指针还原出外层延迟工作。
 *
 * @note destroy_workqueue() 宏展开后自带分号，不能用在条件语句分支中间；
 *       flush_scheduled_work() 展开为空，调用它不会产生任何冲刷效果；
 *       取消重排延迟工作与普通取消共用同一实现。
 *       属代码现状，本批仅登记不改。
 */

#ifndef _LINUX_WORKQUEUE_H_
#define _LINUX_WORKQUEUE_H_

#include <vmm_macros.h>
#include <vmm_workqueue.h>

#include <linux/jiffies.h>
#include <linux/timer.h>

#define work_struct                         vmm_work
#define delayed_work                        vmm_delayed_work
#define workqueue_struct                    vmm_workqueue

#define system_wq                           NULL
#define system_long_wq                      NULL
#define system_power_efficient_wq           NULL

#define queue_work(a, b)                    vmm_workqueue_schedule_work(a, b)
#define schedule_work(a)                    vmm_workqueue_schedule_work(system_wq, a)
#define cancel_work_sync(a)                 vmm_workqueue_stop_work(a)
#define cancel_delayed_work_sync(a)         vmm_workqueue_stop_delayed_work(a)
#define cancel_rearming_delayed_work(a)     vmm_workqueue_stop_delayed_work(a)

#define create_singlethread_workqueue(name) vmm_workqueue_create(name, VMM_THREAD_DEF_PRIORITY)
#define destroy_workqueue(wait_queue)       vmm_workqueue_destroy(wait_queue);
#define flush_workqueue(wait_queue)         vmm_workqueue_flush(wait_queue)
#define flush_scheduled_work(wk)

/**
 * @brief 把延迟工作投递到默认队列
 *
 * 节拍延迟先换算成纳秒再交给 core 的延迟投递接口，队列参数固定传 NULL。
 *
 * @param[in] work  待延迟执行的工作
 * @param[in] delay 延迟时长，单位为节拍
 *
 * @return 直接透传被调方的结果
 */
static inline int schedule_delayed_work(struct delayed_work *work, uint64_t delay)
{
    uint64_t nsecs = delay;
    nsecs          = nsecs * (1000000000 / HZ);
    return vmm_workqueue_schedule_delayed_work(NULL, work, nsecs);
}

/**
 * @brief 把延迟工作投递到指定队列
 *
 * 与 schedule_delayed_work() 的换算方式一致，只是队列由调用方给出。
 *
 * @param[in] wait_queue 目标工作队列，NULL 表示默认队列
 * @param[in] work       待延迟执行的工作
 * @param[in] delay      延迟时长，单位为节拍
 *
 * @return 直接透传被调方的结果
 */
static inline int queue_delayed_work(struct workqueue_struct *wait_queue, struct delayed_work *work, uint64_t delay)
{
    uint64_t nsecs = delay;
    nsecs          = nsecs * (1000000000 / HZ);
    return vmm_workqueue_schedule_delayed_work(wait_queue, work, nsecs);
}

/**
 * @brief 由内层 work_struct 指针还原外层 delayed_work
 *
 * @param[in] work 工作对象指针，必须是某个 delayed_work 的 work 成员地址
 *
 * @return 对应的延迟工作指针
 */
static inline struct delayed_work *to_delayed_work(struct work_struct *work)
{
    return container_of(work, struct delayed_work, work);
}

#endif /* _LINUX_WORKQUEUE_H_ */
