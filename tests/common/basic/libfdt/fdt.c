/**
 * @file tests/common/basic/libfdt/fdt.c
 * @brief 中文简要说明
 */
/*
 * libfdt - Flat Device Tree manipulation
 * Copyright (C) 2006 David Gibson, IBM Corporation.
 *
 * libfdt is dual licensed: you can use it either under the terms of
 * the GPL, or the BSD license, at your option.
 *
 *  a) This library is free software; you can redistribute it and/or
 *     modify it under the terms of the GNU General Public License as
 *     published by the Free Software Foundation; either version 2 of the
 *     License, or (at your option) any later version.
 *
 *     This library is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU General Public License for more details.
 *
 *     You should have received a copy of the GNU General Public
 *     License along with this library; if not, write to the Free
 *     Software Foundation, Inc., 51 Franklin St, Fifth Floor, Boston,
 *     MA 02110-1301 USA
 *
 * Alternatively,
 *
 *  b) Redistribution and use in source and binary forms, with or
 *     without modification, are permitted provided that the following
 *     conditions are met:
 *
 *     1. Redistributions of source code must retain the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer.
 *     2. Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials
 *        provided with the distribution.
 *
 *     THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
 *     CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 *     INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 *     MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 *     DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 *     CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 *     SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 *     NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *     LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *     HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *     CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *     OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
 *     EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/**
 * @file fdt.c
 * @author David Gibson (david@gibson.dropbear.id.au)
 * @brief libfdt 结构块遍历基础接口
 *
 * @details 提供设备树blob的最底层解析原语：头部合法性检查
 *          （`fdt_check_header()`）、偏移换算与越界判断
 *          （`fdt_offset_ptr()`）、单个标签的推进（`fdt_next_tag()`）、
 *          节点/属性偏移校验（`_fdt_check_node_offset()` 与
 *          `_fdt_check_prop_offset()`）、下一个节点的定位
 *          （`fdt_next_node()`）、字符串表查找（`_fdt_find_string()`）与
 *          blob 整体搬移（`fdt_move()`）。多字节字段一律用
 *          `fdt32_to_cpu()` 从大端转为主机序；返回值遵循 libfdt 约定，
 *          成功返回 0 或非负偏移，失败返回 `-FDT_ERR_*`。
 */
#include <libfdt/libfdt_env.h>

#include <libfdt/fdt.h>
#include <libfdt/libfdt.h>

#include "libfdt_internal.h"

/**
 * @brief 检查设备树头部（magic 与版本状态）是否可接受
 *
 * @details 完整blob要求 `fdt_magic()` 等于 `FDT_MAGIC`，且版本号不小于
 *          `FDT_FIRST_SUPPORTED_VERSION`、`last_comp_version` 不大于
 *          `FDT_LAST_SUPPORTED_VERSION`；处于顺序写入（sequential write）
 *          中间状态的blob其 magic 为 `FDT_SW_MAGIC`，此时只要头部记录的
 *          结构块大小已非 0 就视为可用；两种 magic 都不匹配则判定为坏magic。
 *
 * @param[in] fdt 设备树blob起始地址（调用者保证其可读）
 * @return 头部可接受返回 0；否则可能返回 `-FDT_ERR_BADVERSION`、
 *         `-FDT_ERR_BADSTATE` 或 `-FDT_ERR_BADMAGIC`
 */
int fdt_check_header(const void *fdt)
{
    if (fdt_magic(fdt) == FDT_MAGIC) {
        /* Complete tree */
        if (fdt_version(fdt) < FDT_FIRST_SUPPORTED_VERSION) {
            return -FDT_ERR_BADVERSION;
        }

        if (fdt_last_comp_version(fdt) > FDT_LAST_SUPPORTED_VERSION) {
            return -FDT_ERR_BADVERSION;
        }
    } else if (fdt_magic(fdt) == FDT_SW_MAGIC) {
        /* Unfinished sequential-write blob */
        if (fdt_size_device_tree_struct(fdt) == 0) {
            return -FDT_ERR_BADSTATE;
        }
    } else {
        return -FDT_ERR_BADMAGIC;
    }

    return 0;
}

/**
 * @brief 把结构块内的偏移连同长度换算成指针，并检查是否越出结构块
 *
 * @details 版本不低于 0x11 的blob先做算术检查：`offset + len` 回绕小于
 *          `offset`，或结果大于头部记录的结构块大小
 *          `fdt_size_device_tree_struct()` 时判定越界；随后换算指针，
 *          再检查 `p + len` 是否因地址回绕而小于 `p`。
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] offset 相对结构块起始处的字节偏移
 * @param[in] len    期望访问的字节数
 * @return 可访问时返回指向该偏移的只读指针；越界或回绕返回 NULL
 *
 * @note 版本低于 0x11 的blob跳过结构块上界检查，只剩指针回绕检查，
 *       因此可能返回指向结构块之外的指针。属代码现状，本批仅登记不改。
 */
const void *fdt_offset_ptr(const void *fdt, int offset, uint32_t len)
{
    const char *p;

    if (fdt_version(fdt) >= 0x11) {
        if (((offset + len) < offset) || ((offset + len) > fdt_size_device_tree_struct(fdt))) {
            return NULL;
        }
    }

    p = _fdt_offset_ptr(fdt, offset);

    if (p + len < p) {
        return NULL;
    }

    return p;
}

/**
 * @brief 读取一个 FDT 标签，并算出下一个标签的起始偏移
 *
 * @details 从 `startoffset` 读出标签（大端转主机序）后按类型跳过其负载：
 *          `FDT_BEGIN_NODE` 逐字节跳过节点名直到遇到终止符；`FDT_PROP` 先取
 *          4 字节长度，再跳过 `sizeof(struct fdt_property) - FDT_TAGSIZE`
 *          加上该长度；`FDT_END_NODE`、`FDT_NOP`、`FDT_END` 无需跳过；
 *          未知标签当作提前结束。最后用 `fdt_offset_ptr()` 复核整段跨度，
 *          并把 `*nextoffset` 写成 `FDT_TAGALIGN(offset)`（4 字节向上对齐）。
 *
 * @param[in]     fdt         设备树blob起始地址
 * @param[in]     startoffset 当前标签的起始偏移（相对结构块）
 * @param[out]    nextoffset  输出下一个标签的偏移；过程中会被临时写入
 *                            `-FDT_ERR_TRUNCATED` 或 `-FDT_ERR_BADSTRUCTURE`
 * @return 成功返回标签本身（`FDT_BEGIN_NODE`/`FDT_PROP`/`FDT_END_NODE`/
 *         `FDT_NOP`/`FDT_END`）；越界或遇到未知标签时同样返回 `FDT_END`
 *
 * @note 失败信息只存在于 `*nextoffset` 里，而 `FDT_END` 本身也是合法标签，
 *       因此调用者无法仅凭返回值区分"正常遍历到树尾"与"结构被截断或损坏"。
 *       属代码现状，本批仅登记不改。
 */
uint32_t fdt_next_tag(const void *fdt, int startoffset, int *nextoffset)
{
    const uint32_t *tagp, *lenp;
    uint32_t        tag;
    int             offset = startoffset;
    const char     *p;

    *nextoffset = -FDT_ERR_TRUNCATED;
    tagp        = fdt_offset_ptr(fdt, offset, FDT_TAGSIZE);

    if (!tagp) {
        return FDT_END; /* premature end */
    }

    tag = fdt32_to_cpu(*tagp);
    offset += FDT_TAGSIZE;

    *nextoffset = -FDT_ERR_BADSTRUCTURE;

    switch (tag) {
        case FDT_BEGIN_NODE:

            /* skip name */
            do {
                p = fdt_offset_ptr(fdt, offset++, 1);
            } while (p && (*p != '\0'));

            if (!p) {
                return FDT_END; /* premature end */
            }

            break;

        case FDT_PROP:
            lenp = fdt_offset_ptr(fdt, offset, sizeof(*lenp));

            if (!lenp) {
                return FDT_END; /* premature end */
            }

            /* skip-name offset, length and value */
            offset += sizeof(struct fdt_property) - FDT_TAGSIZE + fdt32_to_cpu(*lenp);
            break;

        case FDT_END:
        case FDT_END_NODE:
        case FDT_NOP:
            break;

        default:
            return FDT_END;
    }

    if (!fdt_offset_ptr(fdt, startoffset, offset - startoffset)) {
        return FDT_END; /* premature end */
    }

    *nextoffset = FDT_TAGALIGN(offset);
    return tag;
}

/**
 * @brief 校验偏移处确实是一个节点起始标签
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] offset 待检查的偏移（相对结构块），须非负且按标签对齐
 * @return 通过校验返回下一个标签的偏移；偏移为负、未对齐或该处不是
 *         `FDT_BEGIN_NODE` 时返回 `-FDT_ERR_BADOFFSET`
 */
int _fdt_check_node_offset(const void *fdt, int offset)
{
    if ((offset < 0) || (offset % FDT_TAGSIZE) || (fdt_next_tag(fdt, offset, &offset) != FDT_BEGIN_NODE)) {
        return -FDT_ERR_BADOFFSET;
    }

    return offset;
}

/**
 * @brief 校验偏移处确实是一个属性标签
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] offset 待检查的偏移（相对结构块），须非负且按标签对齐
 * @return 通过校验返回下一个标签的偏移；偏移为负、未对齐或该处不是
 *         `FDT_PROP` 时返回 `-FDT_ERR_BADOFFSET`
 */
int _fdt_check_prop_offset(const void *fdt, int offset)
{
    if ((offset < 0) || (offset % FDT_TAGSIZE) || (fdt_next_tag(fdt, offset, &offset) != FDT_PROP)) {
        return -FDT_ERR_BADOFFSET;
    }

    return offset;
}

/**
 * @brief 定位下一个节点（先进入子节点，再回到兄弟与父节点的后继）
 *
 * @details `offset >= 0` 时先用 `_fdt_check_node_offset()` 确认入参指向节点起始
 *          标签，并把 `nextoffset` 初始化为它的返回值；随后循环用
 *          `fdt_next_tag()` 推进：`FDT_PROP` 与 `FDT_NOP` 只前进不改深度；
 *          `FDT_BEGIN_NODE` 使 `*depth` 加 1 后因循环条件立即退出并返回该偏移；
 *          `FDT_END_NODE` 使 `*depth` 减 1，减成负数说明已越过根节点，直接返回
 *          `nextoffset`；`FDT_END` 表示到达结构块尾部，按 `nextoffset` 的正负
 *          返回 `-FDT_ERR_NOTFOUND` 或该错误码本身。
 *
 * @param[in]     fdt   设备树blob起始地址
 * @param[in]     offset 当前节点的起始偏移：传 0 从根节点开始，传上一次的
 *                       返回值可继续遍历；传负数则跳过入参校验，
 *                       直接从结构块起点开始
 * @param[in,out] depth 当前深度：进入节点加 1、离开节点减 1；允许为 NULL，
 *                      此时不维护深度，也不会在越过根节点时提前返回
 * @return 成功返回下一个节点的起始偏移；失败返回 `-FDT_ERR_BADOFFSET`、
 *         `-FDT_ERR_NOTFOUND` 或 `fdt_next_tag()` 留下的错误码
 */
int fdt_next_node(const void *fdt, int offset, int *depth)
{
    int      nextoffset = 0;
    uint32_t tag;

    if (offset >= 0) {
        if ((nextoffset = _fdt_check_node_offset(fdt, offset)) < 0) {
            return nextoffset;
        }
    }

    do {
        offset = nextoffset;
        tag    = fdt_next_tag(fdt, offset, &nextoffset);

        switch (tag) {
            case FDT_PROP:
            case FDT_NOP:
                break;

            case FDT_BEGIN_NODE:
                if (depth) {
                    (*depth)++;
                }

                break;

            case FDT_END_NODE:
                if (depth && ((--(*depth)) < 0)) {
                    return nextoffset;
                }

                break;

            case FDT_END:
                if ((nextoffset >= 0) || ((nextoffset == -FDT_ERR_TRUNCATED) && !depth)) {
                    return -FDT_ERR_NOTFOUND;
                } else {
                    return nextoffset;
                }
            default:
                break;
        }
    } while (tag != FDT_BEGIN_NODE);

    return offset;
}

/**
 * @brief 在字符串表中查找一个以终止符结尾的完整名称
 *
 * @details 待匹配长度取 `strlen(s) + 1`（含终止符），扫描上界为
 *          `strtab + tabsize - len`，对每个字节位置用 `memcmp()` 比较；
 *          因为把终止符一起比较，只有表中完整出现该名称时才命中。
 *
 * @param[in] strtab  字符串表起始地址
 * @param[in] tabsize 字符串表的字节长度
 * @param[in] s       待查找的名称
 * @return 找到返回表中该名称的起始地址；未找到返回 NULL
 *
 * @note `tabsize` 小于 `strlen(s) + 1` 时上界退到表首之前，循环一次都不执行，
 *       等价于直接返回 NULL，因此不会越界读；但也没有校验 `tabsize` 是否为负。
 *       属代码现状，本批仅登记不改。
 */
const char *_fdt_find_string(const char *strtab, int tabsize, const char *s)
{
    int         len  = strlen(s) + 1;
    const char *last = strtab + tabsize - len;
    const char *p;

    for (p = strtab; p <= last; p++) {
        if (memcmp(p, s, len) == 0) {
            return p;
        }
    }

    return NULL;
}

/**
 * @brief 把整个设备树blob搬移到调用者提供的缓冲区
 *
 * @details 先用 `FDT_CHECK_HEADER()` 校验头部（该宏在失败时直接返回错误码），
 *          再要求 `fdt_totalsize()` 不超过 `bufsize`，最后用 `memmove()`
 *          复制总长度——选用 `memmove` 而不是 `memcpy`，允许源与目标重叠。
 *
 * @param[in]  fdt     源设备树blob起始地址
 * @param[out] buf     目标缓冲区，容量至少 `bufsize` 字节
 * @param[in]  bufsize 目标缓冲区的字节容量
 * @return 成功返回 0；头部非法返回 `fdt_check_header()` 的错误码；
 *         空间不足返回 `-FDT_ERR_NOSPACE`
 *
 * @note 比较两侧类型不同：`fdt_totalsize()` 为无符号而 `bufsize` 为有符号，
 *       负数 `bufsize` 会被转换成极大的无符号值从而通过检查，随后
 *       `memmove()` 按 `fdt_totalsize()` 写入，可能溢出调用者的缓冲区。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int fdt_move(const void *fdt, void *buf, int bufsize)
{
    FDT_CHECK_HEADER(fdt);

    if (fdt_totalsize(fdt) > bufsize) {
        return -FDT_ERR_NOSPACE;
    }

    memmove(buf, fdt, fdt_totalsize(fdt));
    return 0;
}
