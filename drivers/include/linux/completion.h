/**
 * @file completion.h
 * @brief Linux 等待-完成（completion）兼容层
 *
 * completion 类型直接别名到 core 的 vmm_completion，初始化宏转发到
 * INIT_COMPLETION 与 REINIT_COMPLETION，三个内联函数把 Linux 风格的调用
 * 转接到 vmm_completion_complete()、vmm_completion_wait() 与
 * vmm_completion_wait_timeout()。
 *
 * @note 带超时的等待用节拍作接口、用纳秒做内部计算，转换系数取自 HZ。
 *       属代码现状，本批仅登记不改。
 */

#ifndef __LINUX_COMPLETION_H
#define __LINUX_COMPLETION_H

/*
 * (C) Copyright 2001 Linus Torvalds
 *
 * Atomic wait-for-completion handler data structures.
 * See kernel/sched.c for details.
 */

#include <vmm_completion.h>

#include <linux/jiffies.h>
#include <linux/wait.h>

#define completion              vmm_completion

#define init_completion(cmpl)   INIT_COMPLETION(cmpl)

#define reinit_completion(cmpl) REINIT_COMPLETION(cmpl)

/**
 * @brief 宣告一次完成，唤醒等待者
 *
 * @param[in] x 待宣告的 completion 对象
 */
static inline void complete(struct completion *x)
{
    vmm_completion_complete(x);
}

/**
 * @brief 不可中断地等待一次完成
 *
 * @param[in] x 待等待的 completion 对象
 *
 * @return 直接透传 vmm_completion_wait() 的结果
 */
static inline int wait_for_completion(struct completion *x)
{
    return vmm_completion_wait(x);
}

/**
 * @brief 带超时地等待一次完成
 *
 * 先把以节拍为单位的超时换算成纳秒，交给 vmm_completion_wait_timeout() 就地更新为
 * 剩余纳秒，再把剩余量换算回节拍返回。等待既不可被中断也不响应信号。
 *
 * @param[in] x       待等待的 completion 对象
 * @param[in] timeout 超时值，单位为节拍
 *
 * @return 超时耗尽时返回 0；等到完成时返回正数，即剩余的节拍数
 *
 * @note 换算系数依赖 HZ 为 1000 的假设；被调方要求调用者处于可调度的 vCPU 上下文，
 *       否则触发断言。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline uint64_t wait_for_completion_timeout(struct completion *x, uint64_t timeout)
{
    uint64_t __r = timeout;
    __r          = __r * (1000000000 / HZ);
    vmm_completion_wait_timeout(x, &__r);
    __r = udiv64(__r, (1000000000 / HZ));
    return (uint64_t)__r;
}

#endif
