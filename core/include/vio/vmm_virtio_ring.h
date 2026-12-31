/**
 * Copyright (c) 2013 Pranav Sawargaonkar.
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
 * @file vmm_virtio_ring.h
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief VirtIO 环形队列（vring）数据结构与辅助函数
 *
 * @details 定义描述符表、可用环、已用环的布局和描述符标志，并提供
 *          vring 初始化、大小计算与事件通知判断的内联函数。vring 既
 *          可由主机侧驱动以虚拟地址建立，也可由模拟器仅按客户机
 *          物理地址建立（此时虚拟指针无效）。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * include/uapi/linux/virtio_ring.h
 *
 * Copyright Rusty Russell IBM Corporation 2007.
 *
 * The original code is licensed under the BSD.
 */

#ifndef __VMM_VIRTIO_RING_H__
#define __VMM_VIRTIO_RING_H__

#include <vmm_macros.h>
#include <vmm_types.h>

/** @name 描述符标志（vmm_vring_desc.flags）
 * @{
 */
/** @brief 缓冲区通过 next 字段继续链接下一个描述符 */
#define VMM_VRING_DESC_F_NEXT           1
/** @brief 缓冲区对设备只写（否则为设备只读） */
#define VMM_VRING_DESC_F_WRITE          2
/** @brief 缓冲区内容是一个描述符数组（间接描述符） */
#define VMM_VRING_DESC_F_INDIRECT       4
/** @} */

/** @name 环标志
 * @{
 */
/** @brief 设备在 used->flags 中建议驱动不要 kick（不可靠，仅作优化） */
#define VMM_VRING_USED_F_NO_NOTIFY      1
/** @brief 驱动在 avail->flags 中建议设备不要中断（不可靠，仅作优化） */
#define VMM_VRING_AVAIL_F_NO_INTERRUPT  1
/** @} */

/** @name VirtIO 环形队列特性位
 * @{
 */
/** @brief 支持间接描述符 */
#define VMM_VIRTIO_RING_F_INDIRECT_DESC 28
/** @brief 支持 avail_event/used_event 事件索引机制 */
#define VMM_VIRTIO_RING_F_EVENT_IDX     29
/** @} */

/**
 * @brief VirtIO 环形描述符（16 字节）
 *
 * @details 描述符可通过 next 字段串成链；空闲描述符也使用 next 串联。
 */
struct vmm_vring_desc {
    uint64_t addr; /**< 缓冲区的客户机物理地址 */
    uint32_t len; /**< 缓冲区长度（字节） */
    uint16_t flags; /**< 描述符标志（VMM_VRING_DESC_F_*） */
    uint16_t next; /**< 下一个描述符索引（仅 NEXT 置位时有效） */
};

/**
 * @brief VirtIO 可用环
 *
 * @details 由驱动写入，设备读取。若协商了 VMM_VIRTIO_RING_F_EVENT_IDX，
 *          则在 ring[num] 之后还有一个 16 位的 used_event 字段，设备
 *          据此判断是否需要中断；结构定义中未显式列出该字段。
 */
struct vmm_vring_avail {
    uint16_t flags; /**< 环标志（VMM_VRING_AVAIL_F_NO_INTERRUPT） */
    uint16_t idx;   /**< 驱动已发布到可用环的描述符链数量（16 位自由递增） */
    uint16_t ring[]; /**< 可用描述符链头索引数组，长度为队列大小 */
};

/**
 * @brief VirtIO 已用环元素
 */
struct vmm_vring_used_elem {
    uint32_t id; /**< 已处理描述符链的头索引 */
    uint32_t len; /**< 设备写入该链的字节总数 */
};

/**
 * @brief VirtIO 已用环
 *
 * @details 由设备写入，驱动读取。若协商了 VMM_VIRTIO_RING_F_EVENT_IDX，
 *          则在 ring[num] 之后还有一个 16 位的 avail_event 字段，驱动
 *          据此判断是否需要 kick；结构定义中未显式列出该字段。
 */
struct vmm_vring_used {
    uint16_t                   flags; /**< 环标志（VMM_VRING_USED_F_NO_NOTIFY） */
    uint16_t                   idx;   /**< 设备已完成的描述符链数量（16 位自由递增） */
    struct vmm_vring_used_elem ring[]; /**< 已处理元素数组，长度为队列大小 */
};

/**
 * @brief VirtIO 环形队列的地址与大小信息
 *
 * @details 同一段 vring 用虚拟地址（desc/avail/used）和物理地址
 *          （*_pa）两套指针描述。模拟器建立队列时只使用物理地址，
 *          虚拟地址字段为 NULL 偏移后的无效指针。
 */
struct vmm_vring {
    uint32_t num; /**< 描述符数量（队列大小） */

    struct vmm_vring_desc *desc; /**< 描述符表虚拟地址 */
    physical_addr_t        desc_pa; /**< 描述符表物理地址 */

    struct vmm_vring_avail *avail; /**< 可用环虚拟地址 */
    physical_addr_t         avail_pa; /**< 可用环物理地址 */

    struct vmm_vring_used *used; /**< 已用环虚拟地址 */
    physical_addr_t        used_pa; /**< 已用环物理地址 */
};

/*
 * vring 的标准布局是一段连续内存，结构如下（假设 num 是 2 的幂）：
 *
 * struct vmm_vring_layout {
 *  描述符数组，每个 16 字节
 *  struct vmm_vring_desc desc[num];
 *
 *  带自由递增索引的可用环
 *  uint16_t avail_flags;
 *  uint16_t avail_idx;
 *  uint16_t available[num];
 *
 *  填充到 align 指定的对齐边界
 *  char pad[];
 *
 *  带自由递增索引的已用环
 *  uint16_t used_flags;
 *  uint16_t used_idx;
 *  struct vmm_vring_used_elem used[num];
 * };
 */
/**
 * @brief 初始化 vring 的布局与地址
 *
 * @details 描述符表从 base/base_pa 开始，可用环紧随描述符表；已用环
 *          从 avail->ring[num] 之后按 align 向上对齐。虚拟地址和物理
 *          地址使用相同的布局规则分别计算。base 可以为 NULL，此时
 *          只有 *_pa 字段有效。
 *
 * @param vr 待初始化的 vring
 * @param num 描述符数量
 * @param base vring 起始虚拟地址，可为 NULL
 * @param base_pa vring 起始物理地址（客户机物理地址）
 * @param align 已用环的对齐值（字节），必须为 2 的幂
 */
static inline void vmm_vring_init(struct vmm_vring *vr, uint32_t num, void *base, physical_addr_t base_pa, uint64_t align)
{
    vr->num      = num;

    vr->desc     = base;
    vr->desc_pa  = base_pa;

    vr->avail    = base + num * sizeof(struct vmm_vring_desc);
    vr->avail_pa = base_pa + num * sizeof(struct vmm_vring_desc);

    vr->used     = (void *)&vr->avail->ring[num];
    vr->used     = (void *)(((uint64_t)vr->used + align - 1) & ~(align - 1));
    vr->used_pa  = vr->avail_pa + offsetof(struct vmm_vring_avail, ring[num]);
    vr->used_pa  = (vr->used_pa + align - 1) & ~(align - 1);
}

/**
 * @brief 计算 vring 所需的总字节数
 *
 * @details 总大小为对齐后的“描述符表 + 可用环”部分，加上已用环的
 *          flags、idx 和 num 个 vmm_vring_used_elem。
 *
 * @param num 描述符数量
 * @param align 已用环的对齐值（字节），必须为 2 的幂
 * @return vring 所需的总字节数
 */
static inline unsigned vmm_vring_size(uint32_t num, uint64_t align)
{
    return ((sizeof(struct vmm_vring_desc) * num + sizeof(uint16_t) * (2 + num) + align - 1) & ~(align - 1)) + sizeof(uint16_t) * 2 +
           sizeof(struct vmm_vring_used_elem) * num;
}

/**
 * @brief 判断索引变化是否跨过事件索引，从而需要通知对端
 *
 * @details 按 16 位回绕比较，event_idx 位于 [old, new_idx) 区间时
 *          返回非零值；avail_event/used_event 机制即依赖该判断。
 *
 * @param event_idx 对端发布的事件索引（avail_event 或 used_event）
 * @param new_idx 本次更新后的索引
 * @param old 上一次通知时的索引
 * @return 需要通知时返回非零值，否则返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int vmm_vring_need_event(uint16_t event_idx, uint16_t new_idx, uint16_t old)
{
    return (uint16_t)(new_idx - event_idx - 1) < (uint16_t)(new_idx - old);
}

#endif /* __VMM_VIRTIO_RING_H__ */
