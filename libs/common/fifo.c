/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file fifo.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用先进先出 (FIFO) 队列实现
 */

#include <libs/fifo.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>

/**
 * @brief 创建先进先出 (FIFO) 队列
 *
 * @details 分别分配队列描述符与元素存储区, 清零后初始化自旋锁,
 *          把读、写位置和已存元素个数置 0。
 *
 * @param[in] element_size 单个元素的字节数
 * @param[in] element_count 队列可容纳的元素个数
 *
 * @return 成功时返回队列指针; 参数为 0 或内存不足时返回 NULL
 *
 * @note element_size * element_count 以 uint32_t 计算, 两个参数都很大时
 *       会溢出, 导致分配到的空间小于实际需要。属代码现状，本批仅登记不改。
 */

struct fifo *fifo_alloc(uint32_t element_size, uint32_t element_count)
{
    struct fifo *f;

    if (!element_size || !element_count) {
        return NULL;
    }

    f = vmm_zalloc(sizeof(struct fifo));

    if (!f) {
        return NULL;
    }

    f->elements = vmm_zalloc(element_size * element_count);

    if (!f->elements) {
        vmm_free(f);
        return NULL;
    }

    f->element_size  = element_size;
    f->element_count = element_count;

    INIT_SPIN_LOCK(&f->lock);
    f->read_pos    = 0;
    f->write_pos   = 0;
    f->avail_count = 0;

    return f;
}

/**
 * @brief 销毁 FIFO 队列并释放其占用的内存
 *
 * @param[in] f 待销毁的队列
 *
 * @return 恒返回 VMM_OK
 *
 * @note 未检查 f 是否为 NULL, 传入 NULL 会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */

int fifo_free(struct fifo *f)
{
    vmm_free(f->elements);
    vmm_free(f);

    return VMM_OK;
}

#define __fifo_isempty(f) (((f)->avail_count) ? FALSE : TRUE)

/**
 * @brief 判断 FIFO 队列是否为空
 *
 * @param[in] f 目标队列
 *
 * @return 队列为空或 f 为 NULL 时返回 TRUE, 否则返回 FALSE
 */

bool fifo_isempty(struct fifo *f)
{
    bool        ret;
    irq_flags_t flags;

    if (!f) {
        return TRUE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);
    ret = __fifo_isempty(f);
    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return ret;
}

#define __fifo_isfull(f) (((f)->avail_count >= (f)->element_count) ? TRUE : FALSE)

/**
 * @brief 判断 FIFO 队列是否已满
 *
 * @param[in] f 目标队列
 *
 * @return 已存元素数达到容量时返回 TRUE; 未满或 f 为 NULL 时返回 FALSE
 */

bool fifo_isfull(struct fifo *f)
{
    bool        ret;
    irq_flags_t flags;

    if (!f) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);
    ret = __fifo_isfull(f);
    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return ret;
}

/**
 * @brief 把元素追加到 FIFO 队尾
 *
 * @details 队列已满且 overwrite 为 true 时先丢弃队首元素 (读位置前移
 *          并回绕), 然后把 src 复制到写位置并前移写位置;
 *          元素大小为 1/2/4/8 字节时使用定长赋值, 其他大小走 memcpy。
 *
 * @param[in,out] f 目标队列
 * @param[in] src 待入队的元素数据
 * @param[in] overwrite 队列已满时是否覆盖队首元素
 *
 * @return 入队成功返回 TRUE; 队列已满且不允许覆盖、或参数为空时返回 FALSE
 */

bool fifo_enqueue(struct fifo *f, void *src, bool overwrite)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!f || !src) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);

    if (overwrite && __fifo_isfull(f)) {
        f->read_pos++;

        if (f->element_count <= f->read_pos) {
            f->read_pos = 0;
        }

        f->avail_count--;
    }

    if (!__fifo_isfull(f)) {
        switch (f->element_size) {
            case 1:
                *((uint8_t *)(f->elements + f->write_pos)) = *((uint8_t *)src);
                break;

            case 2:
                *((uint16_t *)(f->elements + (f->write_pos * 2))) = *((uint16_t *)src);
                break;

            case 4:
                *((uint32_t *)(f->elements + (f->write_pos * 4))) = *((uint32_t *)src);
                break;

            case 8:
                *((uint64_t *)(f->elements + (f->write_pos * 8))) = *((uint64_t *)src);
                break;

            default:
                memcpy(f->elements + (f->write_pos * f->element_size), src, f->element_size);
                break;
        };

        f->write_pos++;

        if (f->element_count <= f->write_pos) {
            f->write_pos = 0;
        }

        f->avail_count++;
        ret = TRUE;
    }

    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return ret;
}

/**
 * @brief 从 FIFO 队首弹出一个元素
 *
 * @details 按元素大小把读位置处的内容复制到 dst, 再把读位置前移一格
 *          (到达容量后回绕) 并减少已存元素数。
 *
 * @param[in,out] f 目标队列
 * @param[out] dst 接收元素数据的缓冲区
 *
 * @return 出队成功返回 TRUE; 队列为空或参数为空时返回 FALSE
 */

bool fifo_dequeue(struct fifo *f, void *dst)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!f || !dst) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);

    if (!__fifo_isempty(f)) {
        switch (f->element_size) {
            case 1:
                *((uint8_t *)dst) = *((uint8_t *)(f->elements + f->read_pos));
                break;

            case 2:
                *((uint16_t *)dst) = *((uint16_t *)(f->elements + (f->read_pos * 2)));
                break;

            case 4:
                *((uint32_t *)dst) = *((uint32_t *)(f->elements + (f->read_pos * 4)));
                break;

            case 8:
                *((uint64_t *)dst) = *((uint64_t *)(f->elements + (f->read_pos * 8)));
                break;

            default:
                memcpy(dst, f->elements + (f->read_pos * f->element_size), f->element_size);
                break;
        };

        f->read_pos++;

        if (f->element_count <= f->read_pos) {
            f->read_pos = 0;
        }

        f->avail_count--;
        ret = TRUE;
    }

    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return ret;
}

/**
 * @brief 清空 FIFO 队列
 *
 * @details 把读写位置与已存元素个数全部复位为 0, 不擦除已分配的元素区。
 *
 * @param[in,out] f 目标队列
 *
 * @return 清空成功返回 TRUE; f 为 NULL 时返回 FALSE
 */

bool fifo_clear(struct fifo *f)
{
    irq_flags_t flags;

    if (!f) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);

    f->read_pos    = 0;
    f->write_pos   = 0;
    f->avail_count = 0;

    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return TRUE;
}

/**
 * @brief 按逻辑索引读取 FIFO 中的元素
 *
 * @details 索引以队首元素为 0 起算: 读位置加上 index 得到目标槽位,
 *          越过容量时回绕一轮, 再按元素大小复制到 dst。
 *
 * @param[in] f 目标队列
 * @param[in] index 逻辑索引, 0 表示队首元素
 * @param[out] dst 接收元素数据的缓冲区
 *
 * @return 读取成功返回 TRUE; 参数为空或 index 不小于容量时返回 FALSE
 *
 * @note 未校验 index 小于 avail_count, 索引落在未使用槽位时会返回残留数据。
 *       属代码现状，本批仅登记不改。
 */

bool fifo_getelement(struct fifo *f, uint32_t index, void *dst)
{
    irq_flags_t flags;

    if (!f || !dst) {
        return FALSE;
    }

    if (f->element_count <= index) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);

    index = (f->read_pos + index);

    if (f->element_count <= index) {
        index -= f->element_count;
    }

    switch (f->element_size) {
        case 1:
            *((uint8_t *)dst) = *((uint8_t *)(f->elements + index));
            break;

        case 2:
            *((uint16_t *)dst) = *((uint16_t *)(f->elements + (index * 2)));
            break;

        case 4:
            *((uint32_t *)dst) = *((uint32_t *)(f->elements + (index * 4)));
            break;

        case 8:
            *((uint64_t *)dst) = *((uint64_t *)(f->elements + (index * 8)));
            break;

        default:
            memcpy(dst, f->elements + (index * f->element_size), f->element_size);
            break;
    };

    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return TRUE;
}

/**
 * @brief 获取 FIFO 队列中已存的元素个数
 *
 * @param[in] f 目标队列
 *
 * @return 已存元素个数; f 为 NULL 时返回 0
 */

uint32_t fifo_avail(struct fifo *f)
{
    uint32_t    ret;
    irq_flags_t flags;

    if (!f) {
        return 0;
    }

    vmm_spin_lock_irq_save_lite(&f->lock, flags);
    ret = f->avail_count;
    vmm_spin_unlock_irq_restore_lite(&f->lock, flags);

    return ret;
}
