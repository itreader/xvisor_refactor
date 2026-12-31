/**
 * @file tests/common/basic/libfdt/fdt_ro.c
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
 * @file fdt_ro.c
 * @author David Gibson (IBM Corporation)
 * @brief 扁平设备树（FDT）只读查询接口在 basic 测试镜像中的实现
 *
 * @details 本文件是 libfdt 只读访问层的副本，编译进 bare-metal 的 "basic"
 *          客户测试镜像，供引导期解析设备树 blob。约定如下：所有 offset
 *          都是相对结构块起点（`fdt_off_device_tree_struct`）的字节偏移，
 *          长度单位是字节；字符串偏移相对字符串块起点
 *          （`fdt_off_device_tree_strings`）。blob 内的 be32/be64 数据一律经
 *          `fdt32_to_cpu`/`fdt64_to_cpu` 转成本机字节序后再交给调用者，
 *          `struct fdt_property` 的 `len`、`nameoff` 都需如此处理。返回 int
 *          的接口用负数表示错误，其绝对值取自 `FDT_ERR_*`；返回指针的接口
 *          出错时返回 NULL，并把同样的负错误码写入调用者提供的长度输出参数。
 *          节点名与属性名的比较长度（`namelen`）不含终止符。
 */
#include <libfdt/libfdt_env.h>

#include <libfdt/fdt.h>
#include <libfdt/libfdt.h>

#include "libfdt_internal.h"

/**
 * @brief  判断结构块中某节点的名字是否与给定名字相等
 *
 * @details 节点名紧跟在 `offset` 处的 `FDT_TAGSIZE` 字节标签之后。先用
 *          `fdt_offset_ptr` 确认"名字 + 终止符"（`len + 1` 字节）仍在结构块
 *          内，再按 `len` 字节做 `memcmp`。等长且以 '\0' 收尾视为匹配；
 *          若 `s` 中不含 '@' 而节点名在 `len` 之后紧跟 '@'（带 unit-address
 *          的节点名），同样视为匹配，即忽略单元地址。
 *
 * @param[in] fdt    设备树 blob 首地址
 * @param[in] offset 节点在结构块内的字节偏移
 * @param[in] s      待比较的名字字符串
 * @param[in] len    `s` 的有效字节数（不含终止符）
 *
 * @return 1 表示匹配；0 表示不匹配，或因名字越界导致的短匹配
 */
static int _fdt_nodename_eq(const void *fdt, int offset, const char *s, int len)
{
    const char *p = fdt_offset_ptr(fdt, offset + FDT_TAGSIZE, len + 1);

    if (!p) {
        /* short match */
        return 0;
    }

    if (memcmp(p, s, len) != 0) {
        return 0;
    }

    if (p[len] == '\0') {
        return 1;
    } else if (!memchr(s, '@', len) && (p[len] == '@')) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief  取字符串块中指定偏移处的字符串
 *
 * @details 结果指针为 `fdt` 首地址加上 `fdt_off_device_tree_strings`
 *          （be32，经 `fdt32_to_cpu` 转换）再加上 `stroffset`；
 *          `stroffset` 是字符串块内的字节偏移，无对齐要求。
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] stroffset 字符串在字符串块内的字节偏移（本机字节序）
 *
 * @return 指向该字符串的常量指针
 *
 * @note 本副本不做任何边界检查：`stroffset` 为负、超出
 *       `fdt_size_device_tree_strings` 或 `fdt` 并非合法设备树时都会返回
 *       悬空指针，与 libfdt.h 中"越界返回 NULL"的接口约定不符，
 *       属代码现状，本批仅登记不改。
 */
const char *fdt_string(const void *fdt, int stroffset)
{
    return (const char *)fdt + fdt_off_device_tree_strings(fdt) + stroffset;
}

/**
 * @brief  比较字符串块中某条字符串是否恰好是给定的 `len` 字节内容
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] stroffset 字符串在字符串块内的字节偏移（本机字节序）
 * @param[in] s         待比较的字符串
 * @param[in] len       `s` 的字节数（不含终止符）
 *
 * @return 长度相同且内容一致时返回非 0，否则返回 0
 *
 * @note 依赖无边界检查的 `fdt_string`，并对结果再调 `strlen`；字符串块
 *       未以 '\0' 收尾时会越界读，属代码现状，本批仅登记不改。
 */
static int _fdt_string_eq(const void *fdt, int stroffset, const char *s, int len)
{
    const char *p = fdt_string(fdt, stroffset);

    return (strlen(p) == len) && (memcmp(p, s, len) == 0);
}

/**
 * @brief  读取内存保留表第 `n` 项的保留区地址与大小
 *
 * @details 表项是 `struct fdt_reserve_entry`，其 `address`、`size` 均为
 *          be64，经 `fdt64_to_cpu` 转成本机字节序后写出。`n` 是表项下标
 *          （从 0 计），不是字节偏移。
 *
 * @param[in]  fdt     设备树 blob 首地址
 * @param[in]  n       保留表项下标
 * @param[out] address 输出保留区起始地址（本机字节序）
 * @param[out] size    输出保留区大小（字节，本机字节序）
 *
 * @return 成功恒为 0；`FDT_CHECK_HEADER` 失败时返回
 *         -FDT_ERR_BADMAGIC/-FDT_ERR_BADVERSION/-FDT_ERR_BADSTATE
 *
 * @note 表头检查不校验 `n`：下标超出保留表实际长度时仍会解引用 blob
 *       之外的内存并返回 0，调用者无法察觉，属代码现状，本批仅登记不改。
 */
int fdt_get_mem_rsv(const void *fdt, int n, uint64_t *address, uint64_t *size)
{
    FDT_CHECK_HEADER(fdt);
    *address = fdt64_to_cpu(_fdt_mem_rsv(fdt, n)->address);
    *size    = fdt64_to_cpu(_fdt_mem_rsv(fdt, n)->size);
    return 0;
}

/**
 * @brief  统计内存保留表中有效的保留项个数
 *
 * @details 从下标 0 起逐项读取 `size`（be64 转本机字节序），遇到大小为 0
 *          的项即停止计数，因此不计入结尾的 (0,0) 终止项，也不计入其后
 *          为扩容预留的空项。
 *
 * @param[in] fdt 设备树 blob 首地址
 *
 * @return 大小非 0 的保留项数量
 *
 * @note 本函数没有 `FDT_CHECK_HEADER`，也不限制扫描范围是否越出
 *       `fdt_totalsize`；blob 缺少 (0,0) 终止项时会持续越界读，
 *       属代码现状，本批仅登记不改。
 */
int fdt_num_mem_rsv(const void *fdt)
{
    int i = 0;

    while (fdt64_to_cpu(_fdt_mem_rsv(fdt, i)->size) != 0) {
        i++;
    }

    return i;
}

/**
 * @brief  自给定偏移向后查找下一个 `FDT_PROP` 标签的位置
 *
 * @details 反复调用 `fdt_next_tag`，只跳过 `FDT_NOP`；命中 `FDT_PROP` 时
 *          返回该项自身的字节偏移（不是后继偏移），调用者可直接取该属性。
 *          遇到 `FDT_END`：若 `fdt_next_tag` 给出的后继偏移非负说明结构块
 *          反常，返回 -FDT_ERR_BADSTRUCTURE，否则原样返回其负错误码
 *          （如 -FDT_ERR_TRUNCATED）。遇到其它标签（`FDT_BEGIN_NODE`、
 *          `FDT_END_NODE`）立即停止，因此不会跨出当前节点。
 *
 * @param[in] fdt    设备树 blob 首地址
 * @param[in] offset 起始字节偏移（结构块内）
 *
 * @return 找到的属性偏移（非负）；或 -FDT_ERR_NOTFOUND、
 *         -FDT_ERR_BADSTRUCTURE 等负错误码
 */
static int _nextprop(const void *fdt, int offset)
{
    uint32_t tag;
    int      nextoffset;

    do {
        tag = fdt_next_tag(fdt, offset, &nextoffset);

        switch (tag) {
            case FDT_END:
                if (nextoffset >= 0) {
                    return -FDT_ERR_BADSTRUCTURE;
                } else {
                    return nextoffset;
                }

            case FDT_PROP:
                return offset;
            default:
                break;
        }

        offset = nextoffset;
    } while (tag == FDT_NOP);

    return -FDT_ERR_NOTFOUND;
}

/**
 * @brief  在父节点的直接子节点中查找名字匹配的子节点偏移
 *
 * @details 先 `FDT_CHECK_HEADER`，再从 `offset` 起沿 `fdt_next_node` 遍历并
 *          用深度游标区分层级：只有相对 `offset` 深度为 1 的节点（即直接
 *          子节点）参与 `_fdt_nodename_eq` 比较，比较长度为 `namelen` 字节。
 *          深度变负表示已越出父节点子树，判定为未找到。
 *
 * @param[in] fdt     设备树 blob 首地址
 * @param[in] offset  父节点在结构块内的字节偏移
 * @param[in] name    子节点名字（不含 '@' 时也可匹配带单元地址的节点）
 * @param[in] namelen 参与比较的字节数（不含终止符）
 *
 * @return 匹配子节点的字节偏移；未找到返回 -FDT_ERR_NOTFOUND；其余负值
 *         来自 `FDT_CHECK_HEADER` 或 `fdt_next_node`
 */
int fdt_subnode_offset_namelen(const void *fdt, int offset, const char *name, int namelen)
{
    int depth;

    FDT_CHECK_HEADER(fdt);

    for (depth = 0; (offset >= 0) && (depth >= 0); offset = fdt_next_node(fdt, offset, &depth)) {
        if ((depth == 1) && _fdt_nodename_eq(fdt, offset, name, namelen)) {
            return offset;
        }
    }

    if (depth < 0) {
        return -FDT_ERR_NOTFOUND;
    }

    return offset; /* error */
}

/**
 * @brief  按完整名字查找父节点的直接子节点
 *
 * @details 以 `strlen(name)` 作为比较长度转调
 *          `fdt_subnode_offset_namelen`。
 *
 * @param[in] fdt          设备树 blob 首地址
 * @param[in] parentoffset 父节点在结构块内的字节偏移
 * @param[in] name         以 '\0' 结尾的子节点名字
 *
 * @return 子节点的字节偏移，或 -FDT_ERR_NOTFOUND 等负错误码
 */
int fdt_subnode_offset(const void *fdt, int parentoffset, const char *name)
{
    return fdt_subnode_offset_namelen(fdt, parentoffset, name, strlen(name));
}

/**
 * @brief  按路径字符串解析节点的字节偏移
 *
 * @details 路径以 '/' 分段，逐段用 `fdt_subnode_offset_namelen` 从当前节点
 *          下钻。若首字符不是 '/'，先把第一段当作 "/aliases" 节点的属性名，
 *          经 `fdt_get_alias_namelen` 展开为目标路径后递归解析，再继续处理
 *          其后的分段。连续多个 '/' 视为一个分隔符，尾部多余的 '/' 被忽略，
 *          根路径 "/" 返回 0。
 *
 * @param[in] fdt  设备树 blob 首地址
 * @param[in] path 绝对路径，或以别名名开头的路径
 *
 * @return 节点的字节偏移；别名无法解析返回 -FDT_ERR_BADPATH；其余负值
 *         来自 `FDT_CHECK_HEADER` 或 `fdt_subnode_offset_namelen`
 */
int fdt_path_offset(const void *fdt, const char *path)
{
    const char *end    = path + strlen(path);
    const char *p      = path;
    int         offset = 0;

    FDT_CHECK_HEADER(fdt);

    /* see if we have an alias */
    if (*path != '/') {
        const char *q = strchr(path, '/');

        if (!q) {
            q = end;
        }

        p = fdt_get_alias_namelen(fdt, p, q - p);

        if (!p) {
            return -FDT_ERR_BADPATH;
        }

        offset = fdt_path_offset(fdt, p);

        p      = q;
    }

    while (*p) {
        const char *q;

        while (*p == '/') {
            p++;
        }

        if (!*p) {
            return offset;
        }

        q = strchr(p, '/');

        if (!q) {
            q = end;
        }

        offset = fdt_subnode_offset_namelen(fdt, offset, p, q - p);

        if (offset < 0) {
            return offset;
        }

        p = q;
    }

    return offset;
}

/**
 * @brief  获取指定节点的名字（含 unit-address 部分）
 *
 * @details 先 `fdt_check_header`，再用 `_fdt_check_node_offset` 确认
 *          `nodeoffset` 落在 `FDT_BEGIN_NODE` 标签上；随后返回
 *          `struct fdt_node_header` 中紧跟标签的名字串，`len` 输出的是
 *          `strlen` 结果（字节数，不含终止符）。
 *
 * @param[in]  fdt        设备树 blob 首地址
 * @param[in]  nodeoffset 节点在结构块内的字节偏移
 * @param[out] len        可为 NULL；成功时输出名字字节数，失败时输出负错误码
 *
 * @return 指向节点名的常量指针；出错返回 NULL，此时若 `len` 非空则为
 *         -FDT_ERR_BADMAGIC/-FDT_ERR_BADVERSION/-FDT_ERR_BADSTATE/
 *         -FDT_ERR_BADOFFSET 之类负错误码
 */
const char *fdt_get_name(const void *fdt, int nodeoffset, int *len)
{
    const struct fdt_node_header *nh = _fdt_offset_ptr(fdt, nodeoffset);
    int                           err;

    if (((err = fdt_check_header(fdt)) != 0) || ((err = _fdt_check_node_offset(fdt, nodeoffset)) < 0)) {
        goto fail;
    }

    if (len) {
        *len = strlen(nh->name);
    }

    return nh->name;

fail:

    if (len) {
        *len = err;
    }

    return NULL;
}

/**
 * @brief  取节点内第一个属性的字节偏移
 *
 * @details `_fdt_check_node_offset` 确认 `nodeoffset` 指向
 *          `FDT_BEGIN_NODE` 并返回节点名之后的偏移，再由 `_nextprop`
 *          向后查找第一个 `FDT_PROP`。节点不含属性时返回
 *          -FDT_ERR_NOTFOUND。
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return 第一个属性的字节偏移，或 -FDT_ERR_BADOFFSET/
 *         -FDT_ERR_NOTFOUND 等负错误码
 */
int fdt_first_property_offset(const void *fdt, int nodeoffset)
{
    int offset;

    if ((offset = _fdt_check_node_offset(fdt, nodeoffset)) < 0) {
        return offset;
    }

    return _nextprop(fdt, offset);
}

/**
 * @brief  取紧邻当前属性的下一个属性的字节偏移
 *
 * @details `_fdt_check_prop_offset` 确认 `offset` 落在 `FDT_PROP` 标签上，
 *          再由 `_nextprop` 继续向后查找；`_nextprop` 在遇到
 *          `FDT_END_NODE` 时即停止，故不会返回兄弟节点的属性。
 *
 * @param[in] fdt    设备树 blob 首地址
 * @param[in] offset 当前属性（`FDT_PROP` 标签）的字节偏移
 *
 * @return 下一个属性的字节偏移；当前属性已是节点最后一个时返回
 *         -FDT_ERR_NOTFOUND；偏移非法时返回 -FDT_ERR_BADOFFSET
 */
int fdt_next_property_offset(const void *fdt, int offset)
{
    if ((offset = _fdt_check_prop_offset(fdt, offset)) < 0) {
        return offset;
    }

    return _nextprop(fdt, offset);
}

/**
 * @brief  按字节偏移读取属性描述结构
 *
 * @details `_fdt_check_prop_offset` 确认 `offset` 落在 `FDT_PROP` 标签上，
 *          随后返回指向 `struct fdt_property` 的常量指针。`lenp` 非空时
 *          写入 `fdt32_to_cpu(prop->len)`，即属性值的字节长度（可为 0）。
 *          本函数只校验偏移，不校验表头魔数。
 *
 * @param[in]  fdt    设备树 blob 首地址
 * @param[in]  offset 属性（`FDT_PROP` 标签）在结构块内的字节偏移
 * @param[out] lenp   可为 NULL；成功时输出属性值长度（字节），失败时输出
 *                    负错误码
 *
 * @return 指向属性结构的常量指针；偏移非法时返回 NULL
 */
const struct fdt_property *fdt_get_property_by_offset(const void *fdt, int offset, int *lenp)
{
    int                        err;
    const struct fdt_property *prop;

    if ((err = _fdt_check_prop_offset(fdt, offset)) < 0) {
        if (lenp) {
            *lenp = err;
        }

        return NULL;
    }

    prop = _fdt_offset_ptr(fdt, offset);

    if (lenp) {
        *lenp = fdt32_to_cpu(prop->len);
    }

    return prop;
}

/**
 * @brief  在指定节点内按名字的给定长度查找属性
 *
 * @details 从 `fdt_first_property_offset` 起沿 `fdt_next_property_offset`
 *          遍历该节点的属性，把每个 `fdt32_to_cpu(prop->nameoff)` 交给
 *          `_fdt_string_eq` 与 `name` 的前 `namelen` 字节比较，命中即返回
 *          该属性结构。
 *
 * @param[in]  fdt     设备树 blob 首地址
 * @param[in]  offset  节点在结构块内的字节偏移；遍历过程中被复用为游标
 * @param[in]  name    属性名
 * @param[in]  namelen 参与比较的字节数（不含终止符）
 * @param[out] lenp    可为 NULL；成功时输出属性值长度（字节），失败时输出
 *                     负错误码
 *
 * @return 指向属性结构的常量指针；未找到返回 NULL，此时若 `lenp` 非空
 *         则为 -FDT_ERR_NOTFOUND
 *
 * @note 遍历中若 `fdt_get_property_by_offset` 意外返回 NULL，会把游标置为
 *       -FDT_ERR_INTERNAL 并退出，即向 `lenp` 报告 libfdt 自身的内部断言
 *       错误，属代码现状，本批仅登记不改。
 */
const struct fdt_property *fdt_get_property_namelen(const void *fdt, int offset, const char *name, int namelen, int *lenp)
{
    for (offset = fdt_first_property_offset(fdt, offset); (offset >= 0); (offset = fdt_next_property_offset(fdt, offset))) {
        const struct fdt_property *prop;

        if (!(prop = fdt_get_property_by_offset(fdt, offset, lenp))) {
            offset = -FDT_ERR_INTERNAL;
            break;
        }

        if (_fdt_string_eq(fdt, fdt32_to_cpu(prop->nameoff), name, namelen)) {
            return prop;
        }
    }

    if (lenp) {
        *lenp = offset;
    }

    return NULL;
}

/**
 * @brief  在指定节点内按完整属性名查找属性
 *
 * @details 以 `strlen(name)` 作为比较长度转调
 *          `fdt_get_property_namelen`。
 *
 * @param[in]  fdt       设备树 blob 首地址
 * @param[in]  nodeoffset 节点在结构块内的字节偏移
 * @param[in]  name      以 '\0' 结尾的属性名
 * @param[out] lenp      可为 NULL；输出属性值长度（字节）或负错误码
 *
 * @return 指向属性结构的常量指针；未找到或出错返回 NULL
 */
const struct fdt_property *fdt_get_property(const void *fdt, int nodeoffset, const char *name, int *lenp)
{
    return fdt_get_property_namelen(fdt, nodeoffset, name, strlen(name), lenp);
}

/**
 * @brief  按属性名的给定长度取属性值数据区指针
 *
 * @details 只返回 `struct fdt_property` 的 `data`，即指向 blob 内部的原始
 *          字节（字符串以 '\0' 结尾，数值单元为 be32，需调用者用
 *          `fdt32_to_cpu` 转换），不是拷贝。
 *
 * @param[in]  fdt      设备树 blob 首地址
 * @param[in]  nodeoffset 节点在结构块内的字节偏移
 * @param[in]  name     属性名
 * @param[in]  namelen  参与比较的字节数（不含终止符）
 * @param[out] lenp     可为 NULL；输出属性值长度（字节）或负错误码
 *
 * @return 指向属性值的常量指针；未找到返回 NULL
 */
const void *fdt_getprop_namelen(const void *fdt, int nodeoffset, const char *name, int namelen, int *lenp)
{
    const struct fdt_property *prop;

    prop = fdt_get_property_namelen(fdt, nodeoffset, name, namelen, lenp);

    if (!prop) {
        return NULL;
    }

    return prop->data;
}

/**
 * @brief  按属性偏移取属性值与属性名
 *
 * @details `namep` 非空时写入
 *          `fdt_string(fdt, fdt32_to_cpu(prop->nameoff))` 得到的字符串块
 *          中的属性名；`lenp` 由 `fdt_get_property_by_offset` 填充为属性值
 *          的字节长度。
 *
 * @param[in]  fdt    设备树 blob 首地址
 * @param[in]  offset 属性（`FDT_PROP` 标签）在结构块内的字节偏移
 * @param[out] namep  可为 NULL；输出属性名字符串指针
 * @param[out] lenp   可为 NULL；输出属性值长度（字节）或负错误码
 *
 * @return 指向属性值的常量指针；偏移非法时返回 NULL
 */
const void *fdt_getprop_by_offset(const void *fdt, int offset, const char **namep, int *lenp)
{
    const struct fdt_property *prop;

    prop = fdt_get_property_by_offset(fdt, offset, lenp);

    if (!prop) {
        return NULL;
    }

    if (namep) {
        *namep = fdt_string(fdt, fdt32_to_cpu(prop->nameoff));
    }

    return prop->data;
}

/**
 * @brief  按完整属性名取属性值数据区指针
 *
 * @details 以 `strlen(name)` 作为比较长度转调 `fdt_getprop_namelen`。
 *
 * @param[in]  fdt       设备树 blob 首地址
 * @param[in]  nodeoffset 节点在结构块内的字节偏移
 * @param[in]  name      以 '\0' 结尾的属性名
 * @param[out] lenp      可为 NULL；输出属性值长度（字节）或负错误码
 *
 * @return 指向属性值的常量指针；未找到返回 NULL，此时 `lenp`（若非空）
 *         为 -FDT_ERR_NOTFOUND 等负错误码
 */
const void *fdt_getprop(const void *fdt, int nodeoffset, const char *name, int *lenp)
{
    return fdt_getprop_namelen(fdt, nodeoffset, name, strlen(name), lenp);
}

/**
 * @brief  读取节点的 phandle 值
 *
 * @details 先查 "phandle"，未命中再查过时的 "linux,phandle"；两者都必须
 *          恰好占 1 个 cell（`len == sizeof(uint32_t)`，即 4 字节）才被接受，
 *          命中后返回 `fdt32_to_cpu(*php)` 转换的本机整数值。
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return 节点的 phandle（本机字节序）；两个属性都不存在或长度不是 4
 *         字节时返回 0（0 不是合法 phandle，可当作"无"的标记）
 *
 * @note 为兼顾两种属性名，最坏情况下会把该节点的属性扫描两遍，
 *       属代码现状，本批仅登记不改。
 */
uint32_t fdt_get_phandle(const void *fdt, int nodeoffset)
{
    const uint32_t *php;
    int             len;

    /* FIXME: This is a bit sub-optimal, since we potentially scan
     * over all the properties twice. */
    php = fdt_getprop(fdt, nodeoffset, "phandle", &len);

    if (!php || (len != sizeof(*php))) {
        php = fdt_getprop(fdt, nodeoffset, "linux,phandle", &len);

        if (!php || (len != sizeof(*php))) {
            return 0;
        }
    }

    return fdt32_to_cpu(*php);
}

/**
 * @brief  按别名名的给定长度取 "/aliases" 节点中记录的目标路径
 *
 * @details 每次调用都重新解析 "/aliases" 节点，再以
 *          `fdt_getprop_namelen` 读取该节点下同名的字符串属性；属性值就是
 *          目标节点的绝对路径字符串。长度信息不返回（`lenp` 传 NULL）。
 *
 * @param[in] fdt     设备树 blob 首地址
 * @param[in] name    别名名
 * @param[in] namelen 参与比较的字节数（不含终止符）
 *
 * @return 指向别名所存路径字符串的常量指针；不存在 "/aliases" 节点
 *         或没有该别名时返回 NULL
 */
const char *fdt_get_alias_namelen(const void *fdt, const char *name, int namelen)
{
    int aliasoffset;

    aliasoffset = fdt_path_offset(fdt, "/aliases");

    if (aliasoffset < 0) {
        return NULL;
    }

    return fdt_getprop_namelen(fdt, aliasoffset, name, namelen, NULL);
}

/**
 * @brief  按完整别名名取 "/aliases" 节点中记录的目标路径
 *
 * @details 以 `strlen(name)` 作为比较长度转调 `fdt_get_alias_namelen`。
 *
 * @param[in] fdt  设备树 blob 首地址
 * @param[in] name 以 '\0' 结尾的别名名
 *
 * @return 指向别名所存路径字符串的常量指针；别名不存在时返回 NULL
 */
const char *fdt_get_alias(const void *fdt, const char *name)
{
    return fdt_get_alias_namelen(fdt, name, strlen(name));
}

/**
 * @brief  反向构造指定节点的绝对路径字符串
 *
 * @details 从根节点起沿 `fdt_next_node` 顺序扫描，同时把已匹配的路径逐级
 *          写入 `buf`（每级形如 "name/"）。当深度回退时按 '/' 逐个弹出已
 *          写入的层级；扫描到 `nodeoffset` 时截去末尾多余的 '/' 并补 '\0'
 *          后返回，根节点的路径为 "/"。`buflen` 以字节计，至少为 2；
 *          只有当剩余空间足够容纳 "名字 + '/'" 时才写入。
 *
 * @param[in]  fdt       设备树 blob 首地址
 * @param[in]  nodeoffset 节点在结构块内的字节偏移
 * @param[out] buf       输出路径的缓冲区，成功时为 '\0' 结尾
 * @param[in]  buflen    `buf` 的容量（字节）
 *
 * @return 0 表示成功；-FDT_ERR_NOSPACE 表示 `buflen` 不足或路径长度超出
 *         缓冲区；-FDT_ERR_BADOFFSET/-FDT_ERR_BADSTRUCTURE 或
 *         `fdt_next_node`、`fdt_get_name` 的其它负错误码
 *
 * @note 深度回退循环 `do { p--; } while (buf[p - 1] != '/');` 未校验 `p`
 *       的下界：当 `nodeoffset` 不在本 blob 的合法节点序列中时，`p` 可被
 *       减到 0 以下并回读 `buf` 之前的内存，属代码现状，本批仅登记不改。
 */
int fdt_get_path(const void *fdt, int nodeoffset, char *buf, int buflen)
{
    int         pdepth = 0, p = 0;
    int         offset, depth, namelen;
    const char *name;

    FDT_CHECK_HEADER(fdt);

    if (buflen < 2) {
        return -FDT_ERR_NOSPACE;
    }

    for (offset = 0, depth = 0; (offset >= 0) && (offset <= nodeoffset); offset = fdt_next_node(fdt, offset, &depth)) {
        while (pdepth > depth) {
            do {
                p--;
            } while (buf[p - 1] != '/');

            pdepth--;
        }

        if (pdepth >= depth) {
            name = fdt_get_name(fdt, offset, &namelen);

            if (!name) {
                return namelen;
            }

            if ((p + namelen + 1) <= buflen) {
                memcpy(buf + p, name, namelen);
                p += namelen;
                buf[p++] = '/';
                pdepth++;
            }
        }

        if (offset == nodeoffset) {
            if (pdepth < (depth + 1)) {
                return -FDT_ERR_NOSPACE;
            }

            if (p > 1) { /* special case so that root path is "/", not "" */
                p--;
            }

            buf[p] = '\0';
            return 0;
        }
    }

    if ((offset == -FDT_ERR_NOTFOUND) || (offset >= 0)) {
        return -FDT_ERR_BADOFFSET;
    } else if (offset == -FDT_ERR_BADOFFSET) {
        return -FDT_ERR_BADSTRUCTURE;
    }

    return offset; /* error from fdt_next_node() */
}

/**
 * @brief  取目标节点在指定深度上的祖先前驱节点偏移
 *
 * @details 从根节点起沿 `fdt_next_node` 顺序扫描并跟踪深度，把最近一次
 *          出现在 `supernodedepth` 上的节点偏移记为结果；扫描到
 *          `nodeoffset` 时，若 `nodedepth` 非空则输出目标节点的深度，并在
 *          `supernodedepth` 大于该深度（祖先层级不存在）时返回
 *          -FDT_ERR_NOTFOUND，否则返回记录的祖先偏移。深度 0 即根节点，
 *          其偏移恒为 0。
 *
 * @param[in]  fdt            设备树 blob 首地址
 * @param[in]  nodeoffset     目标节点在结构块内的字节偏移
 * @param[in]  supernodedepth 期望的祖先深度（>=0）
 * @param[out] nodedepth      可为 NULL；输出 `nodeoffset` 自身的深度
 *
 * @return 祖先节点的字节偏移；`supernodedepth` 为负或祖先层级不够时返回
 *         -FDT_ERR_NOTFOUND；-FDT_ERR_BADOFFSET/-FDT_ERR_BADSTRUCTURE 或
 *         `fdt_next_node` 的其它负错误码
 */
int fdt_supernode_atdepth_offset(const void *fdt, int nodeoffset, int supernodedepth, int *nodedepth)
{
    int offset, depth;
    int supernodeoffset = -FDT_ERR_INTERNAL;

    FDT_CHECK_HEADER(fdt);

    if (supernodedepth < 0) {
        return -FDT_ERR_NOTFOUND;
    }

    for (offset = 0, depth = 0; (offset >= 0) && (offset <= nodeoffset); offset = fdt_next_node(fdt, offset, &depth)) {
        if (depth == supernodedepth) {
            supernodeoffset = offset;
        }

        if (offset == nodeoffset) {
            if (nodedepth) {
                *nodedepth = depth;
            }

            if (supernodedepth > depth) {
                return -FDT_ERR_NOTFOUND;
            } else {
                return supernodeoffset;
            }
        }
    }

    if ((offset == -FDT_ERR_NOTFOUND) || (offset >= 0)) {
        return -FDT_ERR_BADOFFSET;
    } else if (offset == -FDT_ERR_BADOFFSET) {
        return -FDT_ERR_BADSTRUCTURE;
    }

    return offset; /* error from fdt_next_node() */
}

/**
 * @brief  取节点在设备树中的深度
 *
 * @details 借用 `fdt_supernode_atdepth_offset(fdt, nodeoffset, 0, &nodedepth)`
 *          完成一次全量前序扫描：深度 0 只能是偏移 0 的根节点，故该调用
 *          成功时返回 0，节点深度从 `nodedepth` 输出参数取得。
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return 节点深度（根节点为 0）；负值为透传的错误码，若底层意外返回
 *         正数则归一化为 -FDT_ERR_INTERNAL
 */
int fdt_node_depth(const void *fdt, int nodeoffset)
{
    int nodedepth;
    int err;

    err = fdt_supernode_atdepth_offset(fdt, nodeoffset, 0, &nodedepth);

    if (err) {
        return (err < 0) ? err : -FDT_ERR_INTERNAL;
    }

    return nodedepth;
}

/**
 * @brief  取父节点的字节偏移
 *
 * @details 先用 `fdt_node_depth` 求自身深度，再以
 *          `supernodedepth = 深度 - 1` 请求上一层祖先。根节点深度为 0，
 *          于是以 `supernodedepth = -1` 调用，直接得到 -FDT_ERR_NOTFOUND。
 *
 * @param[in] fdt       设备树 blob 首地址
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return 父节点的字节偏移；根节点或 `nodeoffset` 非法时返回
 *         -FDT_ERR_NOTFOUND 等负错误码
 */
int fdt_parent_offset(const void *fdt, int nodeoffset)
{
    int nodedepth = fdt_node_depth(fdt, nodeoffset);

    if (nodedepth < 0) {
        return nodedepth;
    }

    return fdt_supernode_atdepth_offset(fdt, nodeoffset, nodedepth - 1, NULL);
}

/**
 * @brief  按属性名与属性值查找节点偏移
 *
 * @details 先 `FDT_CHECK_HEADER`，再从 `startoffset` 之后沿 `fdt_next_node`
 *          逐个节点用 `fdt_getprop` 取同名属性，只有长度与 `proplen` 相同
 *          且 `memcmp` 相等才算命中。`startoffset` 传 -1 表示从头开始；
 *          传非负值时必须是合法节点偏移，否则返回 -FDT_ERR_BADOFFSET。
 *
 * @param[in] fdt        设备树 blob 首地址
 * @param[in] startoffset 起始节点偏移（-1 表示从头扫描）
 * @param[in] propname   属性名
 * @param[in] propval    待比较的属性值
 * @param[in] proplen    `propval` 的字节数
 *
 * @return 匹配节点的字节偏移；未找到返回 -FDT_ERR_NOTFOUND，其它负值为
 *         `fdt_next_node` 的错误码
 *
 * @note 比较的是 blob 内的原始字节，因此 `propval` 必须按大端（be32 单元）
 *       形式传入，不能传本机字节序的整数；另外每个节点都要完整扫描一遍
 *       属性，效率较低（源码 FIXME 已标注），均属代码现状，本批仅登记不改。
 */
int fdt_node_offset_by_prop_value(const void *fdt, int startoffset, const char *propname, const void *propval, int proplen)
{
    int         offset;
    const void *val;
    int         len;

    FDT_CHECK_HEADER(fdt);

    /* FIXME: The algorithm here is pretty horrible: we scan each
     * property of a node in fdt_getprop(), then if that didn't
     * find what we want, we scan over them again making our way
     * to the next node.  Still it's the easiest to implement
     * approach; performance can come later. */
    for (offset = fdt_next_node(fdt, startoffset, NULL); offset >= 0; offset = fdt_next_node(fdt, offset, NULL)) {
        val = fdt_getprop(fdt, offset, propname, &len);

        if (val && (len == proplen) && (memcmp(val, propval, len) == 0)) {
            return offset;
        }
    }

    return offset; /* error from fdt_next_node() */
}

/**
 * @brief  按 phandle 值查找节点偏移
 *
 * @details `phandle` 为 0 或全 1（-1）时视为非法值直接拒绝；否则
 *          `FDT_CHECK_HEADER` 后从根节点起逐个调用 `fdt_get_phandle`
 *          （其返回值为 `fdt32_to_cpu` 转换后的本机整数）比较。
 *
 * @param[in] fdt     设备树 blob 首地址
 * @param[in] phandle 待查找的 phandle 值（本机字节序）
 *
 * @return 匹配节点的字节偏移；未找到返回 -FDT_ERR_NOTFOUND；
 *         `phandle` 为 0 或 0xffffffff 时返回 -FDT_ERR_BADPHANDLE
 */
int fdt_node_offset_by_phandle(const void *fdt, uint32_t phandle)
{
    int offset;

    if ((phandle == 0) || (phandle == -1)) {
        return -FDT_ERR_BADPHANDLE;
    }

    FDT_CHECK_HEADER(fdt);

    /* FIXME: The algorithm here is pretty horrible: we
     * potentially scan each property of a node in
     * fdt_get_phandle(), then if that didn't find what
     * we want, we scan over them again making our way to the next
     * node.  Still it's the easiest to implement approach;
     * performance can come later. */
    for (offset = fdt_next_node(fdt, -1, NULL); offset >= 0; offset = fdt_next_node(fdt, offset, NULL)) {
        if (fdt_get_phandle(fdt, offset) == phandle) {
            return offset;
        }
    }

    return offset; /* error from fdt_next_node() */
}

/**
 * @brief  判断以 '\0' 分隔的字符串列表中是否含有给定字符串
 *
 * @details 反复比较 `str` 与 `strlist` 开头（含终止符，共 `strlen(str) + 1`
 *          字节），命中返回 1；未命中则用 `memchr` 找当前串结尾，跳过它并
 *          相应扣减剩余长度 `listlen`。找不到终止符说明列表畸形，返回 0。
 *          `listlen` 以字节计。
 *
 * @param[in] strlist 列表缓冲区
 * @param[in] listlen 列表的字节长度
 * @param[in] str     待查找的字符串
 *
 * @return 1 表示命中；0 表示未命中或列表格式非法
 *
 * @note 循环条件 `listlen >= len` 允许在只剩 `len` 字节时仍去比较
 *       `len + 1` 字节；若属性末尾恰好缺少终止符会越界读 1 字节，
 *       属代码现状，本批仅登记不改。
 */
static int _fdt_stringlist_contains(const char *strlist, int listlen, const char *str)
{
    int         len = strlen(str);
    const char *p;

    while (listlen >= len) {
        if (memcmp(str, strlist, len + 1) == 0) {
            return 1;
        }

        p = memchr(strlist, '\0', listlen);

        if (!p) {
            return 0; /* malformed strlist.. */
        }

        listlen -= (p - strlist) + 1;
        strlist = p + 1;
    }

    return 0;
}

/**
 * @brief  检查节点的 "compatible" 列表是否包含给定字符串
 *
 * @details 用 `fdt_getprop` 取节点 "compatible" 属性（多串以 '\0' 分隔），
 *          再交给 `_fdt_stringlist_contains` 判断。属性读取失败时 `len`
 *          已被写入负错误码，直接原样返回。
 *
 * @param[in] fdt        设备树 blob 首地址
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 * @param[in] compatible 待匹配的 compatible 字符串
 *
 * @return 0 表示匹配；1 表示属性存在但不含该串（注意：这是正数，
 *         不是错误码）；负值表示属性缺失或读取失败（-FDT_ERR_NOTFOUND 等）
 */
int fdt_node_check_compatible(const void *fdt, int nodeoffset, const char *compatible)
{
    const void *prop;
    int         len;

    prop = fdt_getprop(fdt, nodeoffset, "compatible", &len);

    if (!prop) {
        return len;
    }

    if (_fdt_stringlist_contains(prop, len, compatible)) {
        return 0;
    } else {
        return 1;
    }
}

/**
 * @brief  按 compatible 字符串查找节点偏移
 *
 * @details 先 `FDT_CHECK_HEADER`，再从 `startoffset` 之后沿 `fdt_next_node`
 *          逐节点调用 `fdt_node_check_compatible`：返回 0 即命中；
 *          -FDT_ERR_NOTFOUND（节点没有 "compatible" 属性）被忽略继续扫描；
 *          其它负错误码立即透传给调用者。`startoffset` 传 -1 表示从头扫描。
 *
 * @param[in] fdt        设备树 blob 首地址
 * @param[in] startoffset 起始节点偏移（-1 表示从头扫描）
 * @param[in] compatible 待匹配的 compatible 字符串
 *
 * @return 匹配节点的字节偏移；未找到返回 -FDT_ERR_NOTFOUND，其它负值为
 *         `fdt_next_node` 或属性读取的错误码
 */
int fdt_node_offset_by_compatible(const void *fdt, int startoffset, const char *compatible)
{
    int offset, err;

    FDT_CHECK_HEADER(fdt);

    /* FIXME: The algorithm here is pretty horrible: we scan each
     * property of a node in fdt_node_check_compatible(), then if
     * that didn't find what we want, we scan over them again
     * making our way to the next node.  Still it's the easiest to
     * implement approach; performance can come later. */
    for (offset = fdt_next_node(fdt, startoffset, NULL); offset >= 0; offset = fdt_next_node(fdt, offset, NULL)) {
        err = fdt_node_check_compatible(fdt, offset, compatible);

        if ((err < 0) && (err != -FDT_ERR_NOTFOUND)) {
            return err;
        } /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









else if (err == 0) {
            return offset;
        }
    }

    return offset; /* error from fdt_next_node() */
}
