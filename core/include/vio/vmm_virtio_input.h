/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file vmm_virtio_input.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 输入设备协议定义
 *
 * @details 定义输入配置选择器、绝对轴信息、设备 ID、配置空间和输入
 *          事件结构。配置空间通过 select/subsel 选择返回的内容，事件
 *          通过事件队列以 vmm_virtio_input_event 形式发送给客户机。
 *
 * This header has been derived from linux kernel source:
 * <linux_source>/include/uapi/linux/virtio_input.h
 *
 * The original header is BSD licensed.
 */

/* This header is BSD licensed so anyone can use the definitions to implement
 * compatible drivers/servers.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of IBM nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL IBM OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#ifndef __VMM_VIRTIO_INPUT_H__
#define __VMM_VIRTIO_INPUT_H__

#include <vmm_types.h>

/**
 * @brief VirtIO 输入配置选择器
 *
 * @details 由驱动写入配置空间的 select 字段，用于选择要读取的子配置。
 *          Xvisor 输入模拟器实现了 ID_NAME、ID_SERIAL 和 EV_BITS 三种
 *          选择，ID_DEVIDS、PROP_BITS 和 ABS_INFO 返回的 size 为 0。
 */
enum vmm_virtio_input_config_select {
    VMM_VIRTIO_INPUT_CFG_UNSET     = 0x00, /**< 未选择任何子配置 */
    VMM_VIRTIO_INPUT_CFG_ID_NAME   = 0x01, /**< 设备名称字符串（u.string） */
    VMM_VIRTIO_INPUT_CFG_ID_SERIAL = 0x02, /**< 设备序列号字符串（u.string） */
    VMM_VIRTIO_INPUT_CFG_ID_DEVIDS = 0x03, /**< 设备 ID（u.ids） */
    VMM_VIRTIO_INPUT_CFG_PROP_BITS = 0x10, /**< 设备属性位图（u.bitmap） */
    VMM_VIRTIO_INPUT_CFG_EV_BITS   = 0x11, /**< 指定事件类型的支持位图（u.bitmap，
                                                subsel 为事件类型） */
    VMM_VIRTIO_INPUT_CFG_ABS_INFO  = 0x12, /**< 绝对轴信息（u.abs，subsel 为轴编号） */
};

/**
 * @brief VirtIO 输入绝对轴信息
 *
 * @details 描述一个绝对轴的取值范围和容差。与 Linux input_absinfo 的
 *          有符号字段不同，本结构的字段均为无符号 32 位，且在配置空间
 *          中按小端序存放。
 */
struct vmm_virtio_input_absinfo {
    uint32_t min;  /**< 轴的最小值 */
    uint32_t max;  /**< 轴的最大值 */
    uint32_t fuzz; /**< 模糊容差：小于该范围的抖动可被忽略 */
    uint32_t flat; /**< 平坦容差：小于该范围的变动可被忽略 */
    uint32_t res;  /**< 轴的分辨率 */
};

/**
 * @brief VirtIO 输入设备 ID
 *
 * 通过 VMM_VIRTIO_INPUT_CFG_ID_DEVIDS 选择读取，字段含义与 Linux
 * input_id 一致。
 */
struct vmm_virtio_input_deviceids {
    uint16_t bustype; /**< 总线类型（BUS_*，如 BUS_PCI、BUS_VIRTUAL） */
    uint16_t vendor;  /**< 厂商 ID */
    uint16_t product; /**< 产品 ID */
    uint16_t version; /**< 版本号 */
};

/**
 * @brief VirtIO 输入设备配置空间
 *
 * @details select 和 subsel 由驱动写入，用于选择子配置及其条目；size
 *          由设备填写为本次返回数据的有效字节数，数据放在 u 联合体中。
 *          客户机读取 u 时应按小端序解释多字节字段。
 */
struct vmm_virtio_input_config {
    uint8_t select;        /**< 配置选择器（VMM_VIRTIO_INPUT_CFG_*） */
    uint8_t subsel;        /**< 子选择器：EV_BITS 时为事件类型，ABS_INFO 时为轴编号 */
    uint8_t size;          /**< 本次返回数据的有效字节数 */
    uint8_t reserved[5];   /**< 保留字段 */

    union {
        char                              string[128]; /**< 名称/序列号字符串 */
        uint8_t                           bitmap[128]; /**< 属性或事件支持位图 */
        struct vmm_virtio_input_absinfo   abs; /**< 绝对轴信息 */
        struct vmm_virtio_input_deviceids ids; /**< 设备 ID */
    } u; /**< 配置数据联合体，按 select 选择有效成员 */
} __attribute__((packed));

/**
 * @brief VirtIO 输入事件
 *
 * @details 事件字段的编码与 Linux input_event 一致；在事件队列中 type、
 *          code 为小端序 16 位字段，value 为小端序 32 位字段。
 */
struct vmm_virtio_input_event {
    uint16_t type;  /**< 事件类型（EV_KEY、EV_REL、EV_LED、EV_SYN 等） */
    uint16_t code;  /**< 事件代码（按键码、轴编号等） */
    uint32_t value; /**< 事件值（按键按下/释放、相对位移等） */
} __attribute__((packed));

#endif              /* __VMM_VIRTIO_INPUT_H__ */
