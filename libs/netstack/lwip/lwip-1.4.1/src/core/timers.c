/**
 * @file timers.c
 * @brief lwIP 协议栈内部定时器的实现。
 *
 * Stack-internal timers implementation.
 * This file includes timer callbacks for stack-internal timers as well as
 * functions to set up or stop timers and check for expired timers.
 *
 */

/*
 * Copyright (c) 2001-2004 Swedish Institute of Computer Science.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
 * OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 *
 * This file is part of the lwIP TCP/IP stack.
 *
 * Author: Adam Dunkels <adam@sics.se>
 *         Simon Goldschmidt
 *
 */

#include "lwip/opt.h"

#include "lwip/tcp_impl.h"
#include "lwip/timers.h"

#if LWIP_TIMERS

#include "lwip/def.h"
#include "lwip/memp.h"
#include "lwip/tcpip.h"

#include "lwip/autoip.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/igmp.h"
#include "lwip/ip_frag.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "netif/etharp.h"

/** The one and only timeout list */
static struct sys_timeo *next_timeout;
#if NO_SYS
static u32_t timeouts_last_time;
#endif /* NO_SYS */

#if LWIP_TCP
/** global variable that shows if the tcp timer is currently scheduled or not */
static int tcpip_tcp_timer_active;

/**
 * @brief TCP 定时器回调：驱动 TCP 状态机并在需要时重新挂载自身。
 *
 * @details 调用 tcp_tmr() 处理一次 TCP 定时事件；若仍存在 active 或
 *          time-wait 状态的 PCB，则以 TCP_TMR_INTERVAL 重新挂载本回调，否则
 *          把 tcpip_tcp_timer_active 清零以停止定时器。
 *
 * @param[in] arg 未使用
 */
static void tcpip_tcp_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);

    /* call TCP timer handler */
    tcp_tmr();

    /* timer still needed? */
    if (tcp_active_pcbs || tcp_tw_pcbs) {
        /* restart timer */
        sys_timeout(TCP_TMR_INTERVAL, tcpip_tcp_timer, NULL);
    } else {
        /* disable timer */
        tcpip_tcp_timer_active = 0;
    }
}

/**
 * @brief 在注册新 PCB 时按需启动 TCP 定时器。
 *
 * @details 只有在定时器当前未激活且存在 active/time-wait PCB 时，才把
 *          tcpip_tcp_timer_active 置 1 并以 TCP_TMR_INTERVAL 挂载
 *          tcpip_tcp_timer()，从而避免无 TCP 连接时定时器空转。
 */
void tcp_timer_needed(void)
{
    /* timer is off but needed again? */
    if (!tcpip_tcp_timer_active && (tcp_active_pcbs || tcp_tw_pcbs)) {
        /* enable and start timer */
        tcpip_tcp_timer_active = 1;
        sys_timeout(TCP_TMR_INTERVAL, tcpip_tcp_timer, NULL);
    }
}
#endif /* LWIP_TCP */

#if IP_REASSEMBLY
/**
 * @brief IP 分片重组定时器回调。
 *
 * @details 调用 ip_reass_tmr() 清理超时的重组分片，然后以 IP_TMR_INTERVAL
 *          重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void ip_reass_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: ip_reass_tmr()\n"));
    ip_reass_tmr();
    sys_timeout(IP_TMR_INTERVAL, ip_reass_timer, NULL);
}
#endif /* IP_REASSEMBLY */

#if LWIP_ARP
/**
 * @brief ARP 定时器回调。
 *
 * @details 调用 etharp_tmr() 推进 ARP 表项老化，然后以 ARP_TMR_INTERVAL
 *          重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void arp_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: etharp_tmr()\n"));
    etharp_tmr();
    sys_timeout(ARP_TMR_INTERVAL, arp_timer, NULL);
}
#endif /* LWIP_ARP */

#if LWIP_DHCP
/**
 * @brief DHCP 粗粒度定时器回调。
 *
 * @details 调用 dhcp_coarse_tmr() 处理租约续约、过期等以秒计的事件，然后以
 *          DHCP_COARSE_TIMER_MSECS 重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void dhcp_timer_coarse(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: dhcp_coarse_tmr()\n"));
    dhcp_coarse_tmr();
    sys_timeout(DHCP_COARSE_TIMER_MSECS, dhcp_timer_coarse, NULL);
}

/**
 * @brief DHCP 细粒度定时器回调。
 *
 * @details 调用 dhcp_fine_tmr() 处理重传等以 500ms 计的事件，然后以
 *          DHCP_FINE_TIMER_MSECS 重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void dhcp_timer_fine(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: dhcp_fine_tmr()\n"));
    dhcp_fine_tmr();
    sys_timeout(DHCP_FINE_TIMER_MSECS, dhcp_timer_fine, NULL);
}
#endif /* LWIP_DHCP */

#if LWIP_AUTOIP
/**
 * @brief AutoIP 定时器回调。
 *
 * @details 调用 autoip_tmr() 推进地址探测/防御状态机，然后以
 *          AUTOIP_TMR_INTERVAL 重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void autoip_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: autoip_tmr()\n"));
    autoip_tmr();
    sys_timeout(AUTOIP_TMR_INTERVAL, autoip_timer, NULL);
}
#endif /* LWIP_AUTOIP */

#if LWIP_IGMP
/**
 * @brief IGMP 定时器回调。
 *
 * @details 调用 igmp_tmr() 处理组成员关系的老化与查询响应，然后以
 *          IGMP_TMR_INTERVAL 重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void igmp_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: igmp_tmr()\n"));
    igmp_tmr();
    sys_timeout(IGMP_TMR_INTERVAL, igmp_timer, NULL);
}
#endif /* LWIP_IGMP */

#if LWIP_DNS
/**
 * @brief DNS 定时器回调。
 *
 * @details 调用 dns_tmr() 处理 DNS 请求超时与重传，然后以 DNS_TMR_INTERVAL
 *          重新挂载自身。
 *
 * @param[in] arg 未使用
 */
static void dns_timer(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_DEBUGF(TIMERS_DEBUG, ("tcpip: dns_tmr()\n"));
    dns_tmr();
    sys_timeout(DNS_TMR_INTERVAL, dns_timer, NULL);
}
#endif /* LWIP_DNS */

/**
 * @brief 初始化协议栈内部定时器。
 *
 * @details 按编译开关依次为 IP 重组、ARP、DHCP（粗/细两个）、AutoIP、IGMP、DNS
 *          挂载各自的周期定时器；NO_SYS 模式下还把 timeouts_last_time 初始化为
 *          当前时间，作为 sys_check_timeouts() 的计时基准。
 */
void sys_timeouts_init(void)
{
#if IP_REASSEMBLY
    sys_timeout(IP_TMR_INTERVAL, ip_reass_timer, NULL);
#endif /* IP_REASSEMBLY */
#if LWIP_ARP
    sys_timeout(ARP_TMR_INTERVAL, arp_timer, NULL);
#endif /* LWIP_ARP */
#if LWIP_DHCP
    sys_timeout(DHCP_COARSE_TIMER_MSECS, dhcp_timer_coarse, NULL);
    sys_timeout(DHCP_FINE_TIMER_MSECS, dhcp_timer_fine, NULL);
#endif /* LWIP_DHCP */
#if LWIP_AUTOIP
    sys_timeout(AUTOIP_TMR_INTERVAL, autoip_timer, NULL);
#endif /* LWIP_AUTOIP */
#if LWIP_IGMP
    sys_timeout(IGMP_TMR_INTERVAL, igmp_timer, NULL);
#endif /* LWIP_IGMP */
#if LWIP_DNS
    sys_timeout(DNS_TMR_INTERVAL, dns_timer, NULL);
#endif /* LWIP_DNS */

#if NO_SYS
    /* Initialise timestamp for sys_check_timeouts */
    timeouts_last_time = sys_now();
#endif
}

/**
 * Create a one-shot timer (aka timeout). Timeouts are processed in the
 * following cases:
 * - while waiting for a message using sys_timeouts_mbox_fetch()
 * - by calling sys_check_timeouts() (NO_SYS==1 only)
 *
 * @param msecs time in milliseconds after that the timer should expire
 * @param handler callback function to call when msecs have elapsed
 * @param arg argument to pass to the callback function
 */
#if LWIP_DEBUG_TIMERNAMES

/**
 * @brief 创建一个一次性超时（定时器）并插入按到期时间排序的链表。
 *
 * @details 从 MEMP_SYS_TIMEOUT 池分配 sys_timeo 节点，记录回调、参数与超时
 *          毫秒数。链表按“距下次到期的相对时间”组织：若新定时器比表头更早
 *          到期，则表头时间减去新定时器的时长后把新节点插到表头；否则沿链表
 *          逐项扣减相对时间，找到插入位置后修正后继节点的相对时间。分配失败时
 *          断言并直接返回。超时可在 sys_timeouts_mbox_fetch() 等待消息期间或
 *          （NO_SYS 模式）sys_check_timeouts() 中被处理。
 *
 * @param[in] msecs        超时时间（毫秒）
 * @param[in] handler      到期时调用的回调函数
 * @param[in] arg          传给回调的参数
 * @param[in] handler_name 回调名称，仅 LWIP_DEBUG_TIMERNAMES 时用于调试输出
 */
void sys_timeout_debug(u32_t msecs, sys_timeout_handler handler, void *arg, const char *handler_name)
#else  /* LWIP_DEBUG_TIMERNAMES */

/**
 * @brief 创建一个一次性超时（定时器）并插入按到期时间排序的链表。
 *
 * @details 从 MEMP_SYS_TIMEOUT 池分配 sys_timeo 节点，记录回调、参数与超时
 *          毫秒数。链表按“距下次到期的相对时间”组织：若新定时器比表头更早
 *          到期，则表头时间减去新定时器的时长后把新节点插到表头；否则沿链表
 *          逐项扣减相对时间，找到插入位置后修正后继节点的相对时间。分配失败时
 *          断言并直接返回。
 *
 * @param[in] msecs   超时时间（毫秒）
 * @param[in] handler 到期时调用的回调函数
 * @param[in] arg     传给回调的参数
 */
void sys_timeout(u32_t msecs, sys_timeout_handler handler, void *arg)
#endif /* LWIP_DEBUG_TIMERNAMES */
{
    struct sys_timeo *timeout, *t;

    timeout = (struct sys_timeo *)memp_malloc(MEMP_SYS_TIMEOUT);

    if (timeout == NULL) {
        LWIP_ASSERT("sys_timeout: timeout != NULL, pool MEMP_SYS_TIMEOUT is empty", timeout != NULL);
        return;
    }

    timeout->next = NULL;
    timeout->h    = handler;
    timeout->arg  = arg;
    timeout->time = msecs;
#if LWIP_DEBUG_TIMERNAMES
    timeout->handler_name = handler_name;
    LWIP_DEBUGF(TIMERS_DEBUG, ("sys_timeout: %p msecs=%" U32_F " handler=%s arg=%p\n", (void *)timeout, msecs, handler_name, (void *)arg));
#endif /* LWIP_DEBUG_TIMERNAMES */

    if (next_timeout == NULL) {
        next_timeout = timeout;
        return;
    }

    if (next_timeout->time > msecs) {
        next_timeout->time -= msecs;
        timeout->next = next_timeout;
        next_timeout  = timeout;
    } else {
        for (t = next_timeout; t != NULL; t = t->next) {
            timeout->time -= t->time;

            if (t->next == NULL || t->next->time > timeout->time) {
                if (t->next != NULL) {
                    t->next->time -= timeout->time;
                }

                timeout->next = t->next;
                t->next       = timeout;
                break;
            }
        }
    }
}

/**
 * @brief 从超时链表中删除第一个匹配的回调，即使尚未到期。
 *
 * @details 遍历链表比较回调函数指针与参数，找到后从链表摘除，并把该节点的
 *          相对时间加回到后继节点上以保持后续定时器到期时刻不变，最后把节点
 *          归还 MEMP_SYS_TIMEOUT 池。未找到时直接返回。
 *
 * @param[in] handler 要取消的回调函数
 * @param[in] arg     该回调对应的参数
 *
 * @note 只有当链表中仅有一个使用该 handler 的超时时结果才符合预期。
 */
void sys_untimeout(sys_timeout_handler handler, void *arg)
{
    struct sys_timeo *prev_t, *t;

    if (next_timeout == NULL) {
        return;
    }

    for (t = next_timeout, prev_t = NULL; t != NULL; prev_t = t, t = t->next) {
        if ((t->h == handler) && (t->arg == arg)) {
            /* We have a match */
            /* Unlink from previous in list */
            if (prev_t == NULL) {
                next_timeout = t->next;
            } else {
                prev_t->next = t->next;
            }

            /* If not the last one, add time of this one back to next */
            if (t->next != NULL) {
                t->next->time += t->time;
            }

            memp_free(MEMP_SYS_TIMEOUT, t);
            return;
        }
    }

    return;
}

#if NO_SYS

/**
 * @brief NO_SYS 模式下检查并执行所有已到期的超时。
 *
 * @details 用 sys_now() 取当前时间，与 timeouts_last_time 相减得到经过的毫秒
 *          数（利用无符号回绕天然处理计时器溢出）。循环取出表头节点，若其相对
 *          时间不大于已过时间则视为到期：更新基准时间、扣减已用时间、摘除节点、
 *          释放节点并调用回调（回调可能重新挂载定时器），如此重复直到没有新的
 *          到期节点。需由用户主循环周期性调用。
 */
void sys_check_timeouts(void)
{
    if (next_timeout) {
        struct sys_timeo   *tmptimeout;
        u32_t               diff;
        sys_timeout_handler handler;
        void               *arg;
        u8_t                had_one;
        u32_t               now;

        now  = sys_now();
        /* this cares for wraparounds */
        diff = now - timeouts_last_time;

        do {
#if PBUF_POOL_FREE_OOSEQ
            PBUF_CHECK_FREE_OOSEQ();
#endif /* PBUF_POOL_FREE_OOSEQ */
            had_one    = 0;
            tmptimeout = next_timeout;

            if (tmptimeout && (tmptimeout->time <= diff)) {
                /* timeout has expired */
                had_one            = 1;
                timeouts_last_time = now;
                diff -= tmptimeout->time;
                next_timeout = tmptimeout->next;
                handler      = tmptimeout->h;
                arg          = tmptimeout->arg;
#if LWIP_DEBUG_TIMERNAMES

                if (handler != NULL) {
                    LWIP_DEBUGF(TIMERS_DEBUG, ("sct calling h=%s arg=%p\n", tmptimeout->handler_name, arg));
                }

#endif /* LWIP_DEBUG_TIMERNAMES */
                memp_free(MEMP_SYS_TIMEOUT, tmptimeout);

                if (handler != NULL) {
                    handler(arg);
                }
            }

            /* repeat until all expired timers have been called */
        } while (had_one);
    }
}

/**
 * @brief 重置超时计时基准为当前时间。
 *
 * @details 把 timeouts_last_time 设为 sys_now()。若 sys_check_timeouts() 长时间
 *          未被调用（例如系统休眠节能），调用本函数可避免恢复后一次性触发该
 *          期间累积的所有定时器。
 */
void sys_restart_timeouts(void)
{
    timeouts_last_time = sys_now();
}

#else  /* NO_SYS */

/**
 * @brief 阻塞等待邮箱消息，等待期间处理超时。
 *
 * @details 无定时器时无限期等待消息；否则以表头的相对时间作为超时等待邮箱。
 *          若等待因超时返回（SYS_ARCH_TIMEOUT），则摘除并释放表头定时器，在
 *          LOCK_TCPIP_CORE() 保护下调用其回调，然后跳回开头重新等待消息；若在
 *          超时前收到消息，则从表头相对时间中扣除实际等待的毫秒数（不足时置 0）。
 *
 * @param[in]  mbox 要取消息的邮箱
 * @param[out] msg  存放取出消息指针的位置
 */
void sys_timeouts_mbox_fetch(sys_mbox_t *mbox, void **msg)
{
    u32_t               time_needed;
    struct sys_timeo   *tmptimeout;
    sys_timeout_handler handler;
    void               *arg;

again:

    if (!next_timeout) {
        time_needed = sys_arch_mbox_fetch(mbox, msg, 0);
    } else {
        if (next_timeout->time > 0) {
            time_needed = sys_arch_mbox_fetch(mbox, msg, next_timeout->time);
        } else {
            time_needed = SYS_ARCH_TIMEOUT;
        }

        if (time_needed == SYS_ARCH_TIMEOUT) {
            /* If time == SYS_ARCH_TIMEOUT, a timeout occured before a message
               could be fetched. We should now call the timeout handler and
               deallocate the memory allocated for the timeout. */
            tmptimeout   = next_timeout;
            next_timeout = tmptimeout->next;
            handler      = tmptimeout->h;
            arg          = tmptimeout->arg;
#if LWIP_DEBUG_TIMERNAMES

            if (handler != NULL) {
                LWIP_DEBUGF(TIMERS_DEBUG, ("stmf calling h=%s arg=%p\n", tmptimeout->handler_name, arg));
            }

#endif /* LWIP_DEBUG_TIMERNAMES */
            memp_free(MEMP_SYS_TIMEOUT, tmptimeout);

            if (handler != NULL) {
                /* For LWIP_TCPIP_CORE_LOCKING, lock the core before calling the
                   timeout handler function. */
                LOCK_TCPIP_CORE();
                handler(arg);
                UNLOCK_TCPIP_CORE();
            }

            LWIP_TCPIP_THREAD_ALIVE();

            /* We try again to fetch a message from the mbox. */
            goto again;
        } else {
            /* If time != SYS_ARCH_TIMEOUT, a message was received before the timeout
               occured. The time variable is set to the number of
               milliseconds we waited for the message. */
            if (time_needed < next_timeout->time) {
                next_timeout->time -= time_needed;
            } else {
                next_timeout->time = 0;
            }
        }
    }
}

#endif /* NO_SYS */

#else  /* LWIP_TIMERS */
/**
 * @brief LWIP_TIMERS 关闭时提供的空实现。
 *
 * @details 未启用定时器模块时，TCP 代码仍会调用本函数；此处定义为空函数以
 *          满足链接需求，不做任何处理。
 */
void tcp_timer_needed(void) {}
#endif /* LWIP_TIMERS */
