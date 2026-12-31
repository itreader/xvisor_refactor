/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file basic_heap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件的堆分配器
 * @details 提供一个只有静态游标的 bump 式分配器：把链接脚本给出的
 *          `_heap_start` 作为堆底，每次分配只把游标向上推进，永不回收。
 *          它支撑 `dhry_malloc()` 等测试代码的临时对象分配，没有互斥保护，
 *          因此只能单核、关中断或串行地使用。
 */

#include <basic_heap.h>

static void   *heap_curr;               /**< 分配游标：下一次分配的起始地址 */
extern uint8_t _heap_start;             /**< 链接脚本导出的堆底符号 */

/**
 * @brief 从 bump 式堆中分配一段连续内存
 *
 * @details 直接把当前游标 `heap_curr` 作为结果返回，然后把游标向上推进
 *          取整到 8 字节倍数后的 `size` 字节；没有块头、空闲链表，也没有
 *          与之配套的释放接口，因此已分配的空间在整个测试固件运行期间都不会
 *          被复用。
 * @param[in] size 请求的字节数，非 8 的倍数时向上取整到 8 的倍数
 * @return 分配区域的起始地址（即推进前的 `heap_curr`），始终非 `NULL`
 * @note 只做推进、不检查上界：链接脚本只导出 `_heap_start`，本函数从不读取
 *       堆尾，分配总量超过堆容量时游标会静默走入后续内存；`size` 为 0 时
 *       游标不推进，连续两次调用会返回同一块地址。另外 `heap_curr` 是
 *       `void *`，`heap_curr += size` 依赖 GCC 的 void 指针运算扩展。
 *       属代码现状，本批仅登记不改。
 */
void *basic_malloc(size_t size)
{
    void *retval;

    /* Make size 8B aligned */
    if (size & 0x7) {
        size = ((size / 8) + 1) * 8;
    }

    retval = heap_curr;
    heap_curr += size;
    return retval;
}

/**
 * @brief 初始化堆（把分配游标复位到堆底）
 *
 * @details 将 `heap_curr` 指向链接脚本提供的 `_heap_start`，必须在任何
 *          `basic_malloc()` 调用之前由 `basic_init()` 执行一次；重复调用会把
 *          游标重新拉回堆底，等效于丢弃此前所有分配。
 */
void basic_heap_init(void)
{
    heap_curr = &_heap_start;
}
