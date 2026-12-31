/**
 * @file err.c
 * @brief lwIP 错误码到可读字符串的转换实现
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

#include "lwip/err.h"

#ifdef LWIP_DEBUG

static const char *err_strerr[] = {
    "Ok.",                    /* ERR_OK          0  */
    "Out of memory error.",   /* ERR_MEM        -1  */
    "Buffer error.",          /* ERR_BUF        -2  */
    "Timeout.",               /* ERR_TIMEOUT    -3  */
    "Routing problem.",       /* ERR_RTE        -4  */
    "Operation in progress.", /* ERR_INPROGRESS -5  */
    "Illegal value.",         /* ERR_VAL        -6  */
    "Operation would block.", /* ERR_WOULDBLOCK -7  */
    "Address in use.",        /* ERR_USE        -8  */
    "Already connected.",     /* ERR_ISCONN     -9  */
    "Connection aborted.",    /* ERR_ABRT       -10 */
    "Connection reset.",      /* ERR_RST        -11 */
    "Connection closed.",     /* ERR_CLSD       -12 */
    "Not connected.",         /* ERR_CONN       -13 */
    "Illegal argument.",      /* ERR_ARG        -14 */
    "Low-level netif error.", /* ERR_IF         -15 */
};

/**
 * @brief 将 lwIP 内部错误码转换为可读字符串
 *
 * @details 直接以 -err 作为下标查静态表 err_strerr，表中依次覆盖
 *          ERR_OK(0) 到 ERR_IF(-15) 共 16 个错误码。
 *
 * @param[in] err lwIP 内部错误码，应位于 ERR_IF..ERR_OK 范围内
 *
 * @return 指向静态只读字符串的指针，描述该错误码的含义
 *
 * @note 未做范围检查：err 为正数或小于 ERR_IF 时 -err 会越界访问 err_strerr，
 *       属代码现状，本批仅登记不改。
 */
const char */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
lwip_strerr(err_t err)
{
    return err_strerr[-err];
}

#endif /* LWIP_DEBUG */
