/**
 * @file tcpip.c
 * @brief 顺序 API 主线程：消息邮箱投递与协议栈串行化执行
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
 *
 */

#include "lwip/opt.h"

#if !NO_SYS /* don't build if not configured for use in lwipopts.h */

#include "lwip/init.h"
#include "lwip/mem.h"
#include "lwip/memp.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "lwip/tcpip.h"
#include "netif/etharp.h"
#include "netif/ppp_oe.h"

/* global variables */
static tcpip_init_done_fn tcpip_init_done;
static void              *tcpip_init_done_arg;
static sys_mbox_t         mbox;

#if LWIP_TCPIP_CORE_LOCKING
/** The global semaphore to lock the stack. */
sys_mutex_t lock_tcpip_core;
#endif /* LWIP_TCPIP_CORE_LOCKING */

/**
 * @brief 协议栈主线程：串行处理投递到邮箱的消息
 *
 * @details 启动时先调用注册的初始化完成回调（若有），随后进入主循环：
 *          放开核心锁等待邮箱消息，期间由 sys_timeouts_mbox_fetch() 顺带处理
 *          超时，取到消息后重新加锁并按类型分派（API、输入包、netifapi、
 *          超时增删、回调等）。
 *
 * @param[in] arg 未使用的线程参数
 *
 * @note 所有 lwIP 核心操作都在本线程上下文中执行，从而避免并发访问；
 *       收到非法消息类型时仅触发断言并退出本轮处理。
 */
static void tcpip_thread(void *arg)
{
    struct tcpip_msg *msg;
    LWIP_UNUSED_ARG(arg);

    if (tcpip_init_done != NULL) {
        tcpip_init_done(tcpip_init_done_arg);
    }

    LOCK_TCPIP_CORE();

    for (;;) { /* MAIN Loop */
        UNLOCK_TCPIP_CORE();
        LWIP_TCPIP_THREAD_ALIVE();
        /* wait for a message, timeouts are processed while waiting */
        sys_timeouts_mbox_fetch(&mbox, (void **)&msg);
        LOCK_TCPIP_CORE();

        switch (msg->type) {
#if LWIP_NETCONN

            case TCPIP_MSG_API:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: API message %p\n", (void *)msg));
                msg->msg.apimsg->function(&(msg->msg.apimsg->msg));
                break;
#endif /* LWIP_NETCONN */

#if !LWIP_TCPIP_CORE_LOCKING_INPUT

            case TCPIP_MSG_INPKT:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: PACKET %p\n", (void *)msg));
#if LWIP_ETHERNET

                if (msg->msg.inp.netif->flags & (NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET)) {
                    ethernet_input(msg->msg.inp.p, msg->msg.inp.netif);
                } else
#endif /* LWIP_ETHERNET */
                {
                    ip_input(msg->msg.inp.p, msg->msg.inp.netif);
                }

                memp_free(MEMP_TCPIP_MSG_INPKT, msg);
                break;
#endif /* LWIP_TCPIP_CORE_LOCKING_INPUT */

#if LWIP_NETIF_API

            case TCPIP_MSG_NETIFAPI:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: Netif API message %p\n", (void *)msg));
                msg->msg.netifapimsg->function(&(msg->msg.netifapimsg->msg));
                break;
#endif /* LWIP_NETIF_API */

#if LWIP_TCPIP_TIMEOUT

            case TCPIP_MSG_TIMEOUT:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: TIMEOUT %p\n", (void *)msg));
                sys_timeout(msg->msg.tmo.msecs, msg->msg.tmo.h, msg->msg.tmo.arg);
                memp_free(MEMP_TCPIP_MSG_API, msg);
                break;

            case TCPIP_MSG_UNTIMEOUT:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: UNTIMEOUT %p\n", (void *)msg));
                sys_untimeout(msg->msg.tmo.h, msg->msg.tmo.arg);
                memp_free(MEMP_TCPIP_MSG_API, msg);
                break;
#endif /* LWIP_TCPIP_TIMEOUT */

            case TCPIP_MSG_CALLBACK:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: CALLBACK %p\n", (void *)msg));
                msg->msg.cb.function(msg->msg.cb.ctx);
                memp_free(MEMP_TCPIP_MSG_API, msg);
                break;

            case TCPIP_MSG_CALLBACK_STATIC:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: CALLBACK_STATIC %p\n", (void *)msg));
                msg->msg.cb.function(msg->msg.cb.ctx);
                break;

            default:
                LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_thread: invalid message: %d\n", msg->type));
                LWIP_ASSERT("tcpip_thread: invalid message", 0);
                break;
        }
    }
}

/**
 * @brief 把网卡收到的数据包交给 tcpip 线程处理
 *
 * @details 开启 LWIP_TCPIP_CORE_LOCKING_INPUT 时，当前上下文加核心锁后
 *          直接调用 ethernet_input() 或 ip_input() 并返回其结果；否则分配
 *          TCPIP_MSG_INPKT 消息并尝试投递到邮箱，投递失败则回收消息。
 *
 * @param[in] p 收到的数据包，payload 指向以太网头；若网卡没有
 *              ETHARP/ETHERNET 标志则指向 IP 头
 * @param[in] inp 接收该数据包的网卡
 *
 * @return ERR_OK 表示已处理或已成功投递；ERR_VAL 表示邮箱尚未初始化；
 *         ERR_MEM 表示消息分配失败或邮箱已满
 *
 * @note 非锁定路径使用 trypost 不阻塞，投递失败时数据包 p 仍归调用者所有。
 */
err_t tcpip_input(struct pbuf *p, struct netif *inp)
{
#if LWIP_TCPIP_CORE_LOCKING_INPUT
    err_t ret;
    LWIP_DEBUGF(TCPIP_DEBUG, ("tcpip_input: PACKET %p/%p\n", (void *)p, (void *)inp));
    LOCK_TCPIP_CORE();
#if LWIP_ETHERNET

    if (inp->flags & (NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET)) {
        ret = ethernet_input(p, inp);
    } else
#endif /* LWIP_ETHERNET */
    {
        ret = ip_input(p, inp);
    }

    UNLOCK_TCPIP_CORE();
    return ret;
#else  /* LWIP_TCPIP_CORE_LOCKING_INPUT */
    struct tcpip_msg *msg;

    if (!sys_mbox_valid(&mbox)) {
        return ERR_VAL;
    }

    msg = (struct tcpip_msg *)memp_malloc(MEMP_TCPIP_MSG_INPKT);

    if (msg == NULL) {
        return ERR_MEM;
    }

    msg->type          = TCPIP_MSG_INPKT;
    msg->msg.inp.p     = p;
    msg->msg.inp.netif = inp;

    if (sys_mbox_trypost(&mbox, msg) != ERR_OK) {
        memp_free(MEMP_TCPIP_MSG_INPKT, msg);
        return ERR_MEM;
    }

    return ERR_OK;
#endif /* LWIP_TCPIP_CORE_LOCKING_INPUT */
}

/**
 * @brief 在 tcpip 线程上下文中执行指定函数
 *
 * @details 分配 TCPIP_MSG_CALLBACK 消息后投递到邮箱：block 非零使用阻塞的
 *          sys_mbox_post()，否则使用 sys_mbox_trypost()，后者失败时回收消息。
 *
 * @param[in] function 要在 tcpip 线程中调用的函数
 * @param[in] ctx 传给 function 的参数
 * @param[in] block 非零表示阻塞等待投递，0 表示非阻塞
 *
 * @return ERR_OK 表示投递成功；ERR_MEM 表示内存不足或邮箱已满；
 *         ERR_VAL 表示邮箱尚未初始化
 */
err_t tcpip_callback_with_block(tcpip_callback_fn function, void *ctx, u8_t block)
{
    struct tcpip_msg *msg;

    if (sys_mbox_valid(&mbox)) {
        msg = (struct tcpip_msg *)memp_malloc(MEMP_TCPIP_MSG_API);

        if (msg == NULL) {
            return ERR_MEM;
        }

        msg->type            = TCPIP_MSG_CALLBACK;
        msg->msg.cb.function = function;
        msg->msg.cb.ctx      = ctx;

        if (block) {
            sys_mbox_post(&mbox, msg);
        } else {
            if (sys_mbox_trypost(&mbox, msg) != ERR_OK) {
                memp_free(MEMP_TCPIP_MSG_API, msg);
                return ERR_MEM;
            }
        }

        return ERR_OK;
    }

    return ERR_VAL;
}

#if LWIP_TCPIP_TIMEOUT
/**
 * @brief 在 tcpip 线程上下文中注册一个超时
 *
 * @details 把超时参数封装成 TCPIP_MSG_TIMEOUT 消息投递到邮箱，
 *          由主线程调用 sys_timeout() 完成注册。
 *
 * @param[in] msecs 超时时间，单位毫秒
 * @param[in] h 超时到期时调用的处理函数
 * @param[in] arg 传给 h 的参数
 *
 * @return ERR_OK 表示投递成功；ERR_MEM 表示内存不足；
 *         ERR_VAL 表示邮箱尚未初始化
 */
err_t tcpip_timeout(u32_t msecs, sys_timeout_handler h, void *arg)
{
    struct tcpip_msg *msg;

    if (sys_mbox_valid(&mbox)) {
        msg = (struct tcpip_msg *)memp_malloc(MEMP_TCPIP_MSG_API);

        if (msg == NULL) {
            return ERR_MEM;
        }

        msg->type          = TCPIP_MSG_TIMEOUT;
        msg->msg.tmo.msecs = msecs;
        msg->msg.tmo.h     = h;
        msg->msg.tmo.arg   = arg;
        sys_mbox_post(&mbox, msg);
        return ERR_OK;
    }

    return ERR_VAL;
}

/**
 * @brief 在 tcpip 线程上下文中取消一个已注册的超时
 *
 * @details 把 h/arg 封装成 TCPIP_MSG_UNTIMEOUT 消息投递到邮箱，
 *          由主线程调用 sys_untimeout() 完成注销。
 *
 * @param[in] h 超时处理函数
 * @param[in] arg 传给 h 的参数，二者共同标识要取消的超时
 *
 * @return ERR_OK 表示投递成功；ERR_MEM 表示内存不足；
 *         ERR_VAL 表示邮箱尚未初始化
 */
err_t tcpip_untimeout(sys_timeout_handler h, void *arg)
{
    struct tcpip_msg *msg;

    if (sys_mbox_valid(&mbox)) {
        msg = (struct tcpip_msg *)memp_malloc(MEMP_TCPIP_MSG_API);

        if (msg == NULL) {
            return ERR_MEM;
        }

        msg->type        = TCPIP_MSG_UNTIMEOUT;
        msg->msg.tmo.h   = h;
        msg->msg.tmo.arg = arg;
        sys_mbox_post(&mbox, msg);
        return ERR_OK;
    }

    return ERR_VAL;
}
#endif /* LWIP_TCPIP_TIMEOUT */

#if LWIP_NETCONN
/**
 * @brief 投递 API 消息到 tcpip 线程并等待处理完成
 *
 * @details 调试模式下先把 msg.err 置为 ERR_VAL，以便发现未设置错误的处理函数；
 *          投递 TCPIP_MSG_API 消息后等待 conn->op_completed 信号量，再返回
 *          处理函数写入的错误码。
 *
 * @param[in,out] apimsg 包含待执行函数及其参数的消息，返回时携带结果
 *
 * @return 处理函数写入的错误码；邮箱未初始化时返回 ERR_VAL
 *
 * @note 依赖 apimsg->msg.conn 非空，否则取不到用于等待的信号量；
 *       该阻塞方式不适用于 do_connect/do_close 等需要特殊等待逻辑的接口。
 */
err_t tcpip_apimsg(struct api_msg *apimsg)
{
    struct tcpip_msg msg;
#ifdef LWIP_DEBUG
    /* catch functions that don't set err */
    apimsg->msg.err = ERR_VAL;
#endif

    if (sys_mbox_valid(&mbox)) {
        msg.type       = TCPIP_MSG_API;
        msg.msg.apimsg = apimsg;
        sys_mbox_post(&mbox, &msg);
        sys_arch_sem_wait(&apimsg->msg.conn->op_completed, 0);
        return apimsg->msg.err;
    }

    return ERR_VAL;
}

#if LWIP_TCPIP_CORE_LOCKING
/**
 * @brief 加核心锁后直接执行 API 消息的处理函数
 *
 * @details 适用于开启 LWIP_TCPIP_CORE_LOCKING 的配置：无需邮箱与信号量，
 *          加锁后调用 apimsg->function，完成后解锁。调试模式下先把
 *          msg.err 置为 ERR_VAL 以捕获未设置错误的处理函数。
 *
 * @param[in,out] apimsg 包含待执行函数及其参数的消息，返回时携带结果
 *
 * @return 处理函数写入的错误码
 */
err_t tcpip_apimsg_lock(struct api_msg *apimsg)
{
#ifdef LWIP_DEBUG
    /* catch functions that don't set err */
    apimsg->msg.err = ERR_VAL;
#endif

    LOCK_TCPIP_CORE();
    apimsg->function(&(apimsg->msg));
    UNLOCK_TCPIP_CORE();
    return apimsg->msg.err;
}
#endif /* LWIP_TCPIP_CORE_LOCKING */
#endif /* LWIP_NETCONN */

#if LWIP_NETIF_API
#if !LWIP_TCPIP_CORE_LOCKING
/**
 * @brief 投递 netifapi 消息到 tcpip 线程并等待处理完成
 *
 * @details 先为消息创建一个初始计数为 0 的信号量，投递 TCPIP_MSG_NETIFAPI
 *          消息后等待该信号量，最后释放信号量。
 *
 * @param[in,out] netifapimsg 包含待执行函数及其参数的消息，返回时携带结果
 *
 * @return 处理函数给出的错误码；邮箱未初始化时返回 ERR_VAL；
 *         信号量创建失败时返回该错误码
 *
 * @note 仅在未开启 LWIP_TCPIP_CORE_LOCKING 时编译；消息位于调用者栈上，
 *       必须等待 tcpip 线程 ACK 后才能返回。
 */
err_t tcpip_netifapi(struct netifapi_msg *netifapimsg)
{
    struct tcpip_msg msg;

    if (sys_mbox_valid(&mbox)) {
        err_t err = sys_sem_new(&netifapimsg->msg.sem, 0);

        if (err != ERR_OK) {
            netifapimsg->msg.err = err;
            return err;
        }

        msg.type            = TCPIP_MSG_NETIFAPI;
        msg.msg.netifapimsg = netifapimsg;
        sys_mbox_post(&mbox, &msg);
        sys_sem_wait(&netifapimsg->msg.sem);
        sys_sem_free(&netifapimsg->msg.sem);
        return netifapimsg->msg.err;
    }

    return ERR_VAL;
}
#else  /* !LWIP_TCPIP_CORE_LOCKING */
/**
 * @brief 加核心锁后直接执行 netifapi 消息的处理函数
 *
 * @details 适用于开启 LWIP_TCPIP_CORE_LOCKING 的配置：加锁后调用
 *          netifapimsg->function，完成后解锁，不经过邮箱。
 *
 * @param[in,out] netifapimsg 包含待执行函数及其参数的消息，返回时携带结果
 *
 * @return 处理函数写入的错误码
 */
err_t tcpip_netifapi_lock(struct netifapi_msg *netifapimsg)
{
    LOCK_TCPIP_CORE();
    netifapimsg->function(&(netifapimsg->msg));
    UNLOCK_TCPIP_CORE();
    return netifapimsg->msg.err;
}
#endif /* !LWIP_TCPIP_CORE_LOCKING */
#endif /* LWIP_NETIF_API */

/**
 * @brief 分配并初始化一条静态回调消息
 *
 * @details 从 MEMP_TCPIP_MSG_API 内存池取一条消息，类型设为
 *          TCPIP_MSG_CALLBACK_STATIC 并记录回调函数与参数；该类型消息用于
 *          中断上下文经 tcpip_trycallback() 投递，无需动态分配。
 *
 * @param[in] function 要在 tcpip 线程中调用的函数
 * @param[in] ctx 传给 function 的参数
 *
 * @return 消息指针，内存池耗尽时返回 NULL
 */
struct tcpip_callback_msg *tcpip_callbackmsg_new(tcpip_callback_fn function, void *ctx)
{
    struct tcpip_msg *msg = (struct tcpip_msg *)memp_malloc(MEMP_TCPIP_MSG_API);

    if (msg == NULL) {
        return NULL;
    }

    msg->type            = TCPIP_MSG_CALLBACK_STATIC;
    msg->msg.cb.function = function;
    msg->msg.cb.ctx      = ctx;
    return (struct tcpip_callback_msg *)msg;
}

/**
 * @brief 释放由 tcpip_callbackmsg_new() 分配的回调消息
 *
 * @param[in] msg 待释放的回调消息
 */
void tcpip_callbackmsg_delete(struct tcpip_callback_msg *msg)
{
    memp_free(MEMP_TCPIP_MSG_API, msg);
}

/**
 * @brief 尝试把静态回调消息以非阻塞方式投递到 tcpip 线程邮箱
 *
 * @details 供中断上下文使用，不阻塞、不分配内存。
 *
 * @param[in] msg 由 tcpip_callbackmsg_new() 创建的消息
 *
 * @return sys_mbox_trypost() 的返回值；邮箱未初始化时返回 ERR_VAL
 */
err_t tcpip_trycallback(struct tcpip_callback_msg *msg)
{
    if (!sys_mbox_valid(&mbox)) {
        return ERR_VAL;
    }

    return sys_mbox_trypost(&mbox, msg);
}

/**
 * @brief 初始化 tcpip 模块并启动协议栈主线程
 *
 * @details 依次调用 lwip_init() 初始化各子模块、保存初始化完成回调、
 *          创建邮箱（失败仅触发断言），按配置创建全局核心锁，
 *          最后创建并启动 tcpip_thread。
 *
 * @param[in] initfunc 主线程启动并完成初始化后调用的回调，可为 NULL
 * @param[in] arg 传给 initfunc 的参数
 */
void tcpip_init(tcpip_init_done_fn initfunc, void *arg)
{
    lwip_init();

    tcpip_init_done     = initfunc;
    tcpip_init_done_arg = arg;

    if (sys_mbox_new(&mbox, TCPIP_MBOX_SIZE) != ERR_OK) {
        LWIP_ASSERT("failed to create tcpip_thread mbox", 0);
    }

#if LWIP_TCPIP_CORE_LOCKING

    if (sys_mutex_new(&lock_tcpip_core) != ERR_OK) {
        LWIP_ASSERT("failed to create lock_tcpip_core", 0);
    }

#endif /* LWIP_TCPIP_CORE_LOCKING */

    sys_thread_new(TCPIP_THREAD_NAME, tcpip_thread, NULL, TCPIP_THREAD_STACKSIZE, TCPIP_THREAD_PRIO);
}

/**
 * @brief 适配 tcpip 回调签名的 pbuf 释放包装
 *
 * @details tcpip_callback 的回调只接受 void * 参数，而 pbuf_free() 的签名
 *          不匹配，因此通过本函数做类型转换后调用 pbuf_free()。
 *
 * @param[in] p 待释放的 pbuf 链（以 void * 形式传入）
 */
static void pbuf_free_int(void *p)
{
    struct pbuf *q = (struct pbuf *)p;
    pbuf_free(q);
}

/**
 * @brief 在 tcpip 线程上下文中释放 pbuf
 *
 * @details 以非阻塞方式投递释放请求，供中断上下文安全释放 pbuf。
 *
 * @param[in] p 待释放的 pbuf 链
 *
 * @return ERR_OK 表示请求已入队，其他 err_t 表示入队失败
 */
err_t pbuf_free_callback(struct pbuf *p)
{
    return tcpip_callback_with_block(pbuf_free_int, p, 0);
}

/**
 * @brief 在 tcpip 线程上下文中释放堆内存
 *
 * @details 以非阻塞方式投递 mem_free() 调用，供中断上下文安全释放内存。
 *
 * @param[in] m 待释放的堆内存指针
 *
 * @return ERR_OK 表示请求已入队，其他 err_t 表示入队失败
 */
err_t mem_free_callback(void *m)
{
    return tcpip_callback_with_block(mem_free, m, 0);
}

#endif /* !NO_SYS */
