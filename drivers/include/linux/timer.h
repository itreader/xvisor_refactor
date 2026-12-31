/**
 * @file timer.h
 * @brief Linux 定时器兼容层
 *
 * timer_list 直接别名到 core 的定时器事件对象。四个内联函数覆盖「初始化并绑定回调、
 * 设定到期、取消、取消并同步」这一组用法，时间单位统一按 HZ 为 1000 的节拍换算成纳秒。
 */

#ifndef _LINUX_TIMER_H
#define _LINUX_TIMER_H

#include <vmm_timer.h>

#include <linux/jiffies.h>
#include <linux/list.h>

#define timer_list vmm_timer_event

/**
 * @brief 初始化一个定时器事件并绑定回调与参数
 *
 * 只完成登记，不会启动计时；要生效还需调用 mod_timer()。
 *
 * @param[in] tl      待初始化的定时器
 * @param[in] handler 到期时执行的回调
 * @param[in] data    随定时器保存的上下文，按指针意义传给回调
 */
static inline void setup_timer(struct timer_list *tl, void (*handler)(struct timer_list *), uint64_t data)
{
    INIT_TIMER_EVENT(tl, handler, (void *)data);
}

/**
 * @brief 设定定时器的到期时间
 *
 * Linux 语义里第二个参数是绝对到期节拍，本层把它当作相对延时换算成纳秒后启动，
 * 因此实际含义是「多少拍之后到期」。
 *
 * @param[in] tl    目标定时器
 * @param[in] delay 相对延时，单位为节拍
 *
 * @return 直接透传定时器启动接口的结果
 */
static inline int mod_timer(struct timer_list *tl, uint64_t delay)
{
    uint64_t nsecs = delay;
    nsecs          = nsecs * (1000000000 / HZ);
    return vmm_timer_event_start(tl, nsecs);
}

/**
 * @brief 取消一个定时器
 *
 * @param[in] tl 目标定时器
 *
 * @return 直接透传定时器停止接口的结果
 */
static inline int del_timer(struct timer_list *tl)
{
    return vmm_timer_event_stop(tl);
}

/**
 * @brief 取消一个定时器并等待回调结束
 *
 * Linux 用它保证返回后回调不会再运行；本层与普通取消共用同一实现。
 *
 * @param[in] tl 目标定时器
 *
 * @return 直接透传定时器停止接口的结果
 *
 * @note 与 del_timer() 完全等价，不保证等待正在执行的回调收尾。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int del_timer_sync(struct timer_list *tl)
{
    return vmm_timer_event_stop(tl);
}

#endif
