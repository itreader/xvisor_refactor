/**
 * @file netifapi.c
 * @brief 网络接口顺序 API：把 netif 操作投递到 tcpip 线程执行
 *
 */

/*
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
 */

#include "lwip/opt.h"

#if LWIP_NETIF_API /* don't build if not configured for use in lwipopts.h */

#include "lwip/netifapi.h"
#include "lwip/tcpip.h"

/**
 * @brief 在 tcpip 线程上下文中执行 netif_add()
 *
 * @details 使用消息中携带的地址、状态、init/input 回调完成网卡注册；
 *          netif_add() 失败时把 err 统一置为 ERR_IF，成功则为 ERR_OK，
 *          最后通过 TCPIP_NETIFAPI_ACK 通知等待的调用者。
 *
 * @param[in,out] msg netifapi 消息，入参为 netif_add 参数，出参为 err
 */
void do_netifapi_netif_add(struct netifapi_msg_msg *msg)
{
    if (!netif_add(
            msg->netif, msg->msg.add.ipaddr, msg->msg.add.netmask, msg->msg.add.gw, msg->msg.add.state, msg->msg.add.init, msg->msg.add.input)) {
        msg->err = ERR_IF;
    } else {
        msg->err = ERR_OK;
    }

    TCPIP_NETIFAPI_ACK(msg);
}

/**
 * @brief 在 tcpip 线程上下文中执行 netif_set_addr()
 *
 * @details netif_set_addr() 本身不返回错误，因此固定把 msg->err 置为 ERR_OK，
 *          随后通过 TCPIP_NETIFAPI_ACK 通知等待的调用者。
 *
 * @param[in,out] msg netifapi 消息，入参为地址参数，出参为 err
 */
void do_netifapi_netif_set_addr(struct netifapi_msg_msg *msg)
{
    netif_set_addr(msg->netif, msg->msg.add.ipaddr, msg->msg.add.netmask, msg->msg.add.gw);
    msg->err = ERR_OK;
    TCPIP_NETIFAPI_ACK(msg);
}

/**
 * @brief 在 tcpip 线程上下文中执行仅需 netif 参数的公共操作
 *
 * @details errtfunc 非空时调用它并以返回值作为 msg->err；否则调用 voidfunc
 *          并把 msg->err 置为 ERR_OK。完成后通过 TCPIP_NETIFAPI_ACK 通知调用者。
 *
 * @param[in,out] msg netifapi 消息，含 netif 与待执行回调，出参为 err
 */
void do_netifapi_netif_common(struct netifapi_msg_msg *msg)
{
    if (msg->msg.common.errtfunc != NULL) {
        msg->err = msg->msg.common.errtfunc(msg->netif);
    } else {
        msg->err = ERR_OK;
        msg->msg.common.voidfunc(msg->netif);
    }

    TCPIP_NETIFAPI_ACK(msg);
}

/**
 * @brief 线程安全地执行 netif_add()
 *
 * @details 填充一条 netifapi 消息并交给 TCPIP_NETIFAPI 在 tcpip 线程中执行，
 *          从而避免与协议栈其他操作并发。
 *
 * @param[in] netif 待初始化的网络接口
 * @param[in] ipaddr 接口 IP 地址，可为 NULL
 * @param[in] netmask 子网掩码，可为 NULL
 * @param[in] gw 默认网关，可为 NULL
 * @param[in] state 用户私有状态指针
 * @param[in] init 接口初始化回调
 * @param[in] input 接口输入函数
 *
 * @return ERR_OK 表示注册成功，ERR_IF 表示 netif_add() 失败，
 *         ERR_VAL 表示 tcpip 邮箱尚未初始化
 *
 * @note 消息结构位于调用者栈上，必须等 tcpip 侧 ACK 后才能返回；
 *       在未开启 LWIP_TCPIP_CORE_LOCKING 且邮箱无效时底层直接返回 ERR_VAL。
 */
err_t netifapi_netif_add(
    struct netif *netif, ip_addr_t *ipaddr, ip_addr_t *netmask, ip_addr_t *gw, void *state, netif_init_fn init, netif_input_fn input)
{
    struct netifapi_msg msg;
    msg.function            = do_netifapi_netif_add;
    msg.msg.netif           = netif;
    msg.msg.msg.add.ipaddr  = ipaddr;
    msg.msg.msg.add.netmask = netmask;
    msg.msg.msg.add.gw      = gw;
    msg.msg.msg.add.state   = state;
    msg.msg.msg.add.init    = init;
    msg.msg.msg.add.input   = input;
    TCPIP_NETIFAPI(&msg);
    return msg.msg.err;
}

/**
 * @brief 线程安全地执行 netif_set_addr()
 *
 * @details 把地址参数放入 netifapi 消息，经 TCPIP_NETIFAPI 交给 tcpip 线程执行。
 *
 * @param[in] netif 待修改地址的网络接口
 * @param[in] ipaddr 新的 IP 地址
 * @param[in] netmask 新的子网掩码
 * @param[in] gw 新的默认网关
 *
 * @return 执行结果，正常情况下为 ERR_OK
 *
 * @note 消息结构位于调用者栈上，依赖 TCPIP_NETIFAPI 在 tcpip 线程处理完毕后才返回；
 *       底层在邮箱无效时返回 ERR_VAL。
 */
err_t netifapi_netif_set_addr(struct netif *netif, ip_addr_t *ipaddr, ip_addr_t *netmask, ip_addr_t *gw)
{
    struct netifapi_msg msg;
    msg.function            = do_netifapi_netif_set_addr;
    msg.msg.netif           = netif;
    msg.msg.msg.add.ipaddr  = ipaddr;
    msg.msg.msg.add.netmask = netmask;
    msg.msg.msg.add.gw      = gw;
    TCPIP_NETIFAPI(&msg);
    return msg.msg.err;
}

/**
 * @brief 线程安全地执行仅需 netif 参数的公共操作
 *
 * @details 构造 netifapi 消息并交给 tcpip 线程执行；errtfunc 优先于 voidfunc。
 *
 * @param[in] netif 目标网络接口
 * @param[in] voidfunc 无返回值的操作函数，errtfunc 为空时调用
 * @param[in] errtfunc 返回 err_t 的操作函数，非空时优先调用
 *
 * @return errtfunc 的返回值，或 ERR_OK（仅调用 voidfunc 时）
 *
 * @note 只适用于只有一个 netif 参数的函数；消息位于调用者栈上，
 *       依赖 TCPIP_NETIFAPI 同步等待。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









err_t netifapi_netif_common(struct netif *netif, netifapi_void_fn voidfunc, netifapi_errt_fn errtfunc)
{
    struct netifapi_msg msg;
    msg.function                = do_netifapi_netif_common;
    msg.msg.netif               = netif;
    msg.msg.msg.common.voidfunc = voidfunc;
    msg.msg.msg.common.errtfunc = errtfunc;
    TCPIP_NETIFAPI(&msg);
    return msg.msg.err;
}

#endif /* LWIP_NETIF_API */
