/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file bcd.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 二进制编码十进制 (BCD) 库实现
 *
 * The source has been largely adapted from:
 * linux-xxx/lib/bcd.c
 *
 * The original code is licensed under the GPL.
 */

#include <libs/bcd.h>
#include <libs/mathlib.h>

/**
 * @brief 将 BCD 编码字节转换为二进制数值
 *
 * @details 低半字节为个位、高半字节为十位, 计算式为
 *          (val & 0x0f) + (val >> 4) * 10。
 *
 * @param[in] val BCD 编码值
 *
 * @return 转换后的二进制数值
 */

unsigned bcd2bin(unsigned char val)
{
    return (val & 0x0f) + (val >> 4) * 10;
}

/**
 * @brief 将二进制数值转换为 BCD 编码字节
 *
 * @details 先求 val 除以 10 的商与余数, 商左移 4 位后与余数相加,
 *          即高半字节为十位、低半字节为个位。
 *
 * @param[in] val 待转换的二进制数值
 *
 * @return BCD 编码字节
 *
 * @note 未校验 val 是否大于 99, 超出时高半字节会大于 9 而使结果不再是
 *       合法的 BCD 码。属代码现状，本批仅登记不改。
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
unsigned char bin2bcd(unsigned val)
{
    return (udiv32(val, 10) << 4) + umod32(val, 10);
}
