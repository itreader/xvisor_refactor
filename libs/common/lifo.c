/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file lifo.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用后进先出 (LIFO) 队列实现
 */

#include <libs/lifo.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>

/**
 * @brief 创建后进先出 (LIFO) 队列
 *
 * @details 分别分配队列描述符与元素存储区, 清零后初始化自旋锁,
 *          把栈顶位置和已存元素个数置 0。
 *
 * @param[in] element_size 单个元素的字节数
 * @param[in] element_count 队列可容纳的元素个数
 *
 * @return 成功时返回队列指针; 参数为 0 或内存不足时返回 NULL
 *
 * @note element_size * element_count 以 uint32_t 计算, 两个参数都很大时
 *       会溢出, 导致分配到的空间小于实际需要。属代码现状，本批仅登记不改。
 */

struct lifo *lifo_alloc(uint32_t element_size, uint32_t element_count)
{
    struct lifo *l;

    if (!element_size || !element_count) {
        return NULL;
    }

    l = vmm_zalloc(sizeof(struct lifo));

    if (!l) {
        return NULL;
    }

    l->elements = vmm_zalloc(element_size * element_count);

    if (!l->elements) {
        vmm_free(l);
        return NULL;
    }

    l->element_size  = element_size;
    l->element_count = element_count;

    INIT_SPIN_LOCK(&l->lock);
    l->head_pos    = 0;
    l->avail_count = 0;

    return l;
}

/**
 * @brief 销毁 LIFO 队列并释放其占用的内存
 *
 * @param[in] l 待销毁的队列
 *
 * @return 恒返回 VMM_OK
 *
 * @note 未检查 l 是否为 NULL, 传入 NULL 会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */

int lifo_free(struct lifo *l)
{
    vmm_free(l->elements);
    vmm_free(l);

    return VMM_OK;
}

#define __lifo_isempty(l) (((l)->avail_count) ? FALSE : TRUE)

/**
 * @brief 判断 LIFO 队列是否为空
 *
 * @param[in] l 目标队列
 *
 * @return 队列为空或 l 为 NULL 时返回 TRUE, 否则返回 FALSE
 */

bool lifo_isempty(struct lifo *l)
{
    bool        ret;
    irq_flags_t flags;

    if (!l) {
        return TRUE;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);
    ret = __lifo_isempty(l);
    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return ret;
}

#define __lifo_isfull(l) (((l)->avail_count >= (l)->element_count) ? TRUE : FALSE)

/**
 * @brief 判断 LIFO 队列是否已满
 *
 * @param[in] l 目标队列
 *
 * @return 已存元素数达到容量时返回 TRUE; 未满或 l 为 NULL 时返回 FALSE
 */

bool lifo_isfull(struct lifo *l)
{
    bool        ret;
    irq_flags_t flags;

    if (!l) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);
    ret = __lifo_isfull(l);
    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return ret;
}

/**
 * @brief 把元素压入 LIFO 栈顶
 *
 * @details 队列已满且 overwrite 为 true 时先丢弃最旧的元素 (栈底),
 *          然后把 src 复制到栈顶槽位并前移栈顶位置 (到达容量后回绕);
 *          元素大小为 1/2/4/8 字节时使用定长赋值, 其他大小走 memcpy。
 *
 * @param[in,out] l 目标队列
 * @param[in] src 待入队的元素数据
 * @param[in] overwrite 队列已满时是否覆盖最旧的元素
 *
 * @return 入队成功返回 TRUE; 队列已满且不允许覆盖、或参数为空时返回 FALSE
 */

bool lifo_enqueue(struct lifo *l, void *src, bool overwrite)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!l || !src) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);

    if (overwrite && __lifo_isfull(l)) {
        l->avail_count--;
    }

    if (!__lifo_isfull(l)) {
        switch (l->element_size) {
            case 1:
                *((uint8_t *)(l->elements + l->head_pos)) = *((uint8_t *)src);
                break;

            case 2:
                *((uint16_t *)(l->elements + (l->head_pos * 2))) = *((uint16_t *)src);
                break;

            case 4:
                *((uint32_t *)(l->elements + (l->head_pos * 4))) = *((uint32_t *)src);
                break;

            case 8:
                *((uint64_t *)(l->elements + (l->head_pos * 8))) = *((uint64_t *)src);
                break;

            default:
                memcpy(l->elements + (l->head_pos * l->element_size), src, l->element_size);
                break;
        };

        l->head_pos++;

        if (l->element_count <= l->head_pos) {
            l->head_pos = 0;
        }

        l->avail_count++;
        ret = TRUE;
    }

    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return ret;
}

/**
 * @brief 从 LIFO 栈顶弹出一个元素
 *
 * @details 先把栈顶位置回退一格 (为 0 时回绕到 element_count - 1),
 *          再按元素大小把该槽位的内容复制到 dst。
 *
 * @param[in,out] l 目标队列
 * @param[out] dst 接收元素数据的缓冲区
 *
 * @return 出队成功返回 TRUE; 队列为空或参数为空时返回 FALSE
 */

bool lifo_dequeue(struct lifo *l, void *dst)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!l || !dst) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);

    if (!__lifo_isempty(l)) {
        if (l->head_pos == 0) {
            l->head_pos = l->element_count - 1;
        } else {
            l->head_pos--;
        }

        switch (l->element_size) {
            case 1:
                *((uint8_t *)dst) = *((uint8_t *)(l->elements + l->head_pos));
                break;

            case 2:
                *((uint16_t *)dst) = *((uint16_t *)(l->elements + (l->head_pos * 2)));
                break;

            case 4:
                *((uint32_t *)dst) = *((uint32_t *)(l->elements + (l->head_pos * 4)));
                break;

            case 8:
                *((uint64_t *)dst) = *((uint64_t *)(l->elements + (l->head_pos * 8)));
                break;

            default:
                memcpy(dst, l->elements + (l->head_pos * l->element_size), l->element_size);
                break;
        };

        l->avail_count--;

        ret = TRUE;
    }

    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return ret;
}

/**
 * @brief 按逻辑索引读取 LIFO 中的元素
 *
 * @details 索引以最旧的元素为 0 起算: 先用栈顶位置与已存元素数算出
 *          最旧元素的槽位, 再加上 index 得到目标槽位并尝试回绕一轮。
 *
 * @param[in] l 目标队列
 * @param[in] index 逻辑索引, 0 表示最旧的元素
 * @param[out] dst 接收元素数据的缓冲区
 *
 * @return 读取成功返回 TRUE; 参数为空或 index 不小于容量时返回 FALSE
 *
 * @note 回绕判断写成了 element_count <= first_pos, 而此时 first_pos 已
 *       归一化, 条件恒不成立, 故 first_pos + index 越过容量时会越界读取;
 *       另外未校验 index 小于 avail_count, 可能读到未使用的槽位。
 *       属代码现状，本批仅登记不改。
 */

bool lifo_getelement(struct lifo *l, uint32_t index, void *dst)
{
    uint32_t    first_pos;
    irq_flags_t flags;

    if (!l || !dst) {
        return FALSE;
    }

    if (l->element_count <= index) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);

    first_pos = l->head_pos + (l->element_count - l->avail_count);

    if (l->element_count <= first_pos) {
        first_pos -= l->element_count;
    }

    index = first_pos + index;

    if (l->element_count <= first_pos) {
        index -= l->element_count;
    }

    switch (l->element_size) {
        case 1:
            *((uint8_t *)dst) = *((uint8_t *)(l->elements + index));
            break;

        case 2:
            *((uint16_t *)dst) = *((uint16_t *)(l->elements + (index * 2)));
            break;

        case 4:
            *((uint32_t *)dst) = *((uint32_t *)(l->elements + (index * 4)));
            break;

        case 8:
            *((uint64_t *)dst) = *((uint64_t *)(l->elements + (index * 8)));
            break;

        default:
            memcpy(dst, l->elements + (index * l->element_size), l->element_size);
            break;
    };

    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return TRUE;
}

/**
 * @brief 获取 LIFO 队列中已存的元素个数
 *
 * @param[in] l 目标队列
 *
 * @return 已存元素个数; l 为 NULL 时返回 0
 */

uint32_t lifo_avail(struct lifo *l)
{
    uint32_t    ret;
    irq_flags_t flags;

    if (!l) {
        return 0;
    }

    vmm_spin_lock_irq_save(&l->lock, flags);
    ret = l->avail_count;
    vmm_spin_unlock_irq_restore(&l->lock, flags);

    return ret;
}
