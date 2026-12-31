/**
 * @file libs/include/libs/bitrev.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Code from Linux kernel 3.16, originally from
 * Akinobu Mita <akinobu.mita@gmail.com>.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file bitrev.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief 位序反转函数
 */
#ifndef __BITREV_H__
#define __BITREV_H__

#include <vmm_types.h>

extern uint8_t const byte_rev_table[256];

/**
 * @brief 按位反转一个字节
 *
 * @param[in] byte 待反转的字节
 *
 * @return 反转后的字节（bit0 与 bit7 互换，其余依次类推）
 *
 * @details 直接查表 byte_rev_table，O(1) 完成反转。
 */

static inline uint8_t bitrev8(uint8_t byte)
{
    return byte_rev_table[byte];
}

extern uint16_t bitrev16(uint16_t in);
extern uint32_t bitrev32(uint32_t in);

#endif /* __BITREV_H__ */
