/**
 * @file emulators/include/emu/apic_common.h
 * @brief 中文简要说明
 */
/*
 * Copyright (c) Himanshu Chauhan
 *
 *  APIC support - Common Interfaces
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>
 */

/**
 * @file           apic_common.h
 * @brief          APIC 模拟的公共接口与中断编码宏
 * @details        提供 8259 从片级联中断字（level）与 APIC 投递字段
 *                 （目标、目的模式、投递模式、向量、触发模式）之间的打包与
 *                 解包宏，供 lapic 等 APIC 相关模拟器共用。
 * @author         Himanshu Chauhan
 */
#ifndef _APIC_COMMON_H_
#define _APIC_COMMON_H_

#include <vmm_types.h>

/**
 * @brief          把 APIC 投递字段打包为从片级联 IRQ 的 level 值
 *
 * @details        位域布局：del_mode 占 bit[8:10]、dest_mode 占 bit9、
 *                 trigger_mode 占 bit10、vector 占 bit[11:18]、dest 占 bit[19:26]；
 *                 各字段均先按自身宽度掩码后再移位。
 *
 * @param          __dest        目标 APIC ID（取低 8 位）
 * @param          __dest_mode   目的模式（取低 1 位）
 * @param          __del_mode    投递模式（取低 3 位）
 * @param          __vector      中断向量号（取低 8 位）
 * @param          __trigger_mode 触发模式（取低 1 位）
 *
 * @return         打包后的 32 位 level 值
 */
#define SLAVE_IRQ_ENCODE(__dest, __dest_mode, __del_mode, __vector, __trigger_mode)                                                                  \
    ({                                                                                                                                               \
        uint32_t val;                                                                                                                                \
        val =                                                                                                                                        \
            (((__del_mode & 0x7) << 8) | ((__dest_mode & 0x1) << 9) | ((__trigger_mode & 1) << 10) | ((__vector & 0xff) << 11) |                     \
             ((__dest & 0xff) << 19));                                                                                                               \
        val;                                                                                                                                         \
    })

/**
 * @brief          把从片级联 IRQ 的 level 值解包回 APIC 投递字段
 *
 * @details        与 SLAVE_IRQ_ENCODE() 位域布局互为逆运算，依次取出
 *                 dest（bit[19:26]）、vector（bit[11:18]）、tmode（bit10）、
 *                 dest_mode（bit9）、del_mode（bit[8:10]）；
 *                 除 __level 外全部形参作为输出使用。宏末尾的 `while (0);`
 *                 带有分号，调用点若再接分号会形成空语句。
 *
 * @param[in]      __level     待解码的级联 IRQ level 值
 * @param[out]     __dest      解码出的目标 APIC ID
 * @param[out]     __dest_mode 解码出的目的模式
 * @param[out]     __del_mode  解码出的投递模式
 * @param[out]     __vector    解码出的中断向量号
 * @param[out]     __tmode     解码出的触发模式
 */
#define SLAVE_IRQ_DECODE(__level, __dest, __dest_mode, __del_mode, __vector, __tmode)                                                                \
    do {                                                                                                                                             \
        __dest      = (((uint32_t)__level >> 19) & 0xff);                                                                                            \
        __vector    = (((uint32_t)__level >> 11) & 0xff);                                                                                            \
        __tmode     = (((uint32_t)__level >> 10) & 0x1);                                                                                             \
        __dest_mode = (((uint32_t)__level >> 9) & 0x1);                                                                                              \
        __del_mode  = (((uint32_t)__level >> 8) & 0x7);                                                                                              \
    } while (0);

#endif /* _APIC_COMMON_H_ */
