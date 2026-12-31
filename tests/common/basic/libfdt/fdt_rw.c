/**
 * @file tests/common/basic/libfdt/fdt_rw.c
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
 * @file fdt_rw.c
 * @author David Gibson (david@gibson.dropbear.id.au)
 * @brief libfdt 读写（read-write）接口：就地增删改设备树结构
 *
 * @details 对已完成（版本不低于 0x11、三个数据块顺序合法）的 blob 做原地修改：
 *          预留内存表项的增删（`fdt_add_mem_rsv()`、`fdt_del_mem_rsv()`）、
 *          节点改名（`fdt_set_name()`）、属性写入与删除
 *          （`fdt_setprop()`、`fdt_delprop()`）、子节点创建与整体删除
 *          （`fdt_add_subnode_namelen()`、`fdt_del_node()`）、以及缓冲区
 *          扩容与压实（`fdt_open_into()`、`fdt_pack()`）。
 *          所有尺寸变动都由 `_fdt_splice()` 这一对「搬移 + 改头部偏移」的
 *          原语完成，再按被改动的块分别派生为
 *          `_fdt_splice_mem_rsv()`、`_fdt_splice_struct()`、
 *          `_fdt_splice_string()`。公共入口统一用
 *          `FDT_RW_CHECK_HEADER()` 校验头部并把版本降到 0x11。
 *          多字节字段一律以 `cpu_to_fdt*()`/`fdt32_to_cpu()` 在大端与主机序
 *          之间转换；返回值遵循 libfdt 约定，失败返回 `-FDT_ERR_*`。
 */
#include <libfdt/libfdt_env.h>

#include <libfdt/fdt.h>
#include <libfdt/libfdt.h>

#include "libfdt_internal.h"

/**
 * @brief 判断 blob 的三个数据块是否偏离读写模式要求的布局
 *
 * @details 读写模式要求头部之后依次为：紧接
 *          `FDT_ALIGN(sizeof(struct fdt_header), 8)` 的预留内存表、
 *          表后紧跟结构块、结构块后紧跟字符串表、且字符串表末尾不超过
 *          `fdt_totalsize()`。四个条件中任一被违反即视为布局不合法。
 *          传入的长度由调用者给出，因此也可用于预演「插入一个表项后」
 *          是否仍然合法（`fdt_open_into()` 就是这样用的）。
 *
 * @param[in] fdt         设备树blob起始地址
 * @param[in] mem_rsv_size 预留内存表所占字节数
 * @param[in] struct_size  结构块所占字节数
 * @return 布局不合法返回 1；布局合法返回 0
 */
static int _fdt_blocks_misordered(const void *fdt, int mem_rsv_size, int struct_size)
{
    return (fdt_off_mem_rsvmap(fdt) < FDT_ALIGN(sizeof(struct fdt_header), 8)) ||
           (fdt_off_device_tree_struct(fdt) < (fdt_off_mem_rsvmap(fdt) + mem_rsv_size)) ||
           (fdt_off_device_tree_strings(fdt) < (fdt_off_device_tree_struct(fdt) + struct_size)) ||
           (fdt_totalsize(fdt) < (fdt_off_device_tree_strings(fdt) + fdt_size_device_tree_strings(fdt)));
}

/**
 * @brief 校验 blob 可被读写接口安全修改，并把版本号规整为 0x11
 *
 * @details 依次执行：`FDT_CHECK_HEADER()` 做基本头部检查；
 *          版本低于 0x11 直接拒绝（老版本头部没有 `size_struct` 字段，
 *          无法支撑原地搬移）；用 `_fdt_blocks_misordered()` 检查三块布局，
 *          不合法则拒绝；最后把高于 0x11 的版本**就地改写**为 0x11。
 *
 * @param[in] fdt 设备树blob起始地址（版本号可能被改写）
 * @return 可用返回 0；否则返回 `-FDT_ERR_BADMAGIC`、`-FDT_ERR_BADVERSION`、
 *         `-FDT_ERR_BADSTATE`（来自 `fdt_check_header()`）或
 *         `-FDT_ERR_BADLAYOUT`
 *
 * @note 把 `fdt_version()` 降为 17 会使读者误判该 blob 的原始规范版本，
 *       且 `last_comp_version` 未同步调整；这是上游为让读写路径只面对单一
 *       布局而做的取舍。属代码现状，本批仅登记不改。
 */
static int _fdt_rw_check_header(void *fdt)
{
    FDT_CHECK_HEADER(fdt);

    if (fdt_version(fdt) < 17) {
        return -FDT_ERR_BADVERSION;
    }

    if (_fdt_blocks_misordered(fdt, sizeof(struct fdt_reserve_entry), fdt_size_device_tree_struct(fdt))) {
        return -FDT_ERR_BADLAYOUT;
    }

    if (fdt_version(fdt) > 17) {
        fdt_set_version(fdt, 17);
    }

    return 0;
}

/**
 * @brief 读写接口的头部检查快捷宏：失败时把错误码直接返回给调用者
 *
 * @details 展开为一个语句块，内部声明局部变量 `err`，调用
 *          `_fdt_rw_check_header(fdt)`，非 0 即 `return err`。
 *
 * @note 宏体会在被展开处引入名为 `err` 的新作用域与同名局部变量，
 *       调用者函数内若已有 `err` 会被遮蔽。属代码现状，本批仅登记不改。
 */
#define FDT_RW_CHECK_HEADER(fdt)                                                                                                                     \
    {                                                                                                                                                \
        int err;                                                                                                                                     \
        if ((err = _fdt_rw_check_header(fdt)) != 0)                                                                                                  \
            return err;                                                                                                                              \
    }

/**
 * @brief 求 blob 中「头部 + 预留内存表 + 结构块 + 字符串表」已占用的字节数
 *
 * @details 即字符串表末尾相对 blob 起始的偏移，也就是读写操作允许搬移触及的
 *          数据边界；`fdt_totalsize()` 减去它即为可供插入操作使用的空闲空间。
 *
 * @param[in] fdt 设备树blob起始地址
 * @return 已占用数据的总字节数（等于 `off_strings + size_strings`）
 */
static inline int _fdt_data_size(void *fdt)
{
    return fdt_off_device_tree_strings(fdt) + fdt_size_device_tree_strings(fdt);
}

/**
 * @brief 所有原地尺寸变动的唯一原语：把 `oldlen` 字节区间换成 `newlen` 字节
 *
 * @details 只做搬移，不改头部：先用 `_fdt_data_size()` 求出数据末尾 `end`，
 *          确认 `[splicepoint, splicepoint + oldlen)` 落在数据区内（并防指针
 *          回绕），再确认收缩后的数据加上 `newlen` 不超过
 *          `fdt_totalsize()` 给出的缓冲区上限，最后
 *          memmove(splicepoint + newlen, splicepoint + oldlen,
 *          end - splicepoint - oldlen) 把切点之后的内容整体前移或后移，
 *          腾出（或收回）`newlen` 字节。返回 0 后调用者负责更新头部相应偏移
 *          与长度字段，并填充新增区间。
 *
 * @param[in] fdt          设备树blob起始地址
 * @param[in] splicepoint  切点，即被替换区间的首地址
 * @param[in] oldlen       被替换区间的原字节数
 * @param[in] newlen       替换后的字节数
 * @return 成功返回 0；切点越出数据区或指针回绕返回 `-FDT_ERR_BADOFFSET`；
 *         扩展后超出缓冲区容量返回 `-FDT_ERR_NOSPACE`
 *
 * @note 新增区间不会被清零，内容是搬移留下的残留字节；调用者必须完整写入
 *       `newlen` 字节，否则 blob 中会留下脏数据。属代码现状，本批仅登记不改。
 */
static int _fdt_splice(void *fdt, void *splicepoint, int oldlen, int newlen)
{
    char *p   = splicepoint;
    char *end = (char *)fdt + _fdt_data_size(fdt);

    if (((p + oldlen) < p) || ((p + oldlen) > end)) {
        return -FDT_ERR_BADOFFSET;
    }

    if ((end - oldlen + newlen) > ((char *)fdt + fdt_totalsize(fdt))) {
        return -FDT_ERR_NOSPACE;
    }

    memmove(p + newlen, p + oldlen, end - p - oldlen);
    return 0;
}

/**
 * @brief 在预留内存表中插入/删除表项，并同步后移/前移其后的两块
 *
 * @details 以 `_fdt_splice()` 把 `p` 处 `oldn` 个表项的空间换成 `newn` 个，
 *          成功后按 `delta = (newn - oldn) * sizeof(struct fdt_reserve_entry)`
 *          调整头部的 `off_struct` 与 `off_strings`；结构块与字符串表长度不变，
 *          故 `size_struct`、`size_strings` 与 `totalsize` 均不改。
 *
 * @param[in] fdt 设备树blob起始地址
 * @param[in] p   切点，即插入或删除位置的表项指针
 * @param[in] oldn 该位置原有的表项个数
 * @param[in] newn 该位置变成的表项个数
 * @return 成功返回 0；否则透传 `_fdt_splice()` 的
 *         `-FDT_ERR_BADOFFSET` 或 `-FDT_ERR_NOSPACE`
 */
static int _fdt_splice_mem_rsv(void *fdt, struct fdt_reserve_entry *p, int oldn, int newn)
{
    int delta = (newn - oldn) * sizeof(*p);
    int err;
    err = _fdt_splice(fdt, p, oldn * sizeof(*p), newn * sizeof(*p));

    if (err) {
        return err;
    }

    fdt_set_off_device_tree_struct(fdt, fdt_off_device_tree_struct(fdt) + delta);
    fdt_set_off_device_tree_strings(fdt, fdt_off_device_tree_strings(fdt) + delta);
    return 0;
}

/**
 * @brief 在结构块内做尺寸变动，并同步 `size_struct` 与字符串表偏移
 *
 * @details 以 `_fdt_splice()` 把 `p` 处 `oldlen` 字节换成 `newlen` 字节，
 *          成功后把头部的 `size_device_tree_struct` 加上 `delta`、
 *          `off_device_tree_strings` 同样加上 `delta`；预留内存表在结构块之前，
 *          故 `off_mem_rsvmap` 不变。
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] p      切点，即被替换区间的首地址
 * @param[in] oldlen 被替换区间的原字节数
 * @param[in] newlen 替换后的字节数
 * @return 成功返回 0；否则透传 `_fdt_splice()` 的 `-FDT_ERR_BADOFFSET`
 *         或 `-FDT_ERR_NOSPACE`
 */
static int _fdt_splice_struct(void *fdt, void *p, int oldlen, int newlen)
{
    int delta = newlen - oldlen;
    int err;

    if ((err = _fdt_splice(fdt, p, oldlen, newlen))) {
        return err;
    }

    fdt_set_size_device_tree_struct(fdt, fdt_size_device_tree_struct(fdt) + delta);
    fdt_set_off_device_tree_strings(fdt, fdt_off_device_tree_strings(fdt) + delta);
    return 0;
}

/**
 * @brief 在字符串表末尾追加 `newlen` 字节的空闲空间
 *
 * @details 切点取字符串表末尾（`off_strings + size_strings`），旧长度 0、
 *          新长度 `newlen`，因此只是把其后的空闲区整体后移；
 *          成功后把头部的 `size_device_tree_strings` 增加 `newlen`。
 *          新增字节不会被清零，由调用者立即写入。
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] newlen 需要为字符串表新增的字节数
 * @return 成功返回 0；否则透传 `_fdt_splice()` 的 `-FDT_ERR_BADOFFSET`
 *         或 `-FDT_ERR_NOSPACE`
 */
static int _fdt_splice_string(void *fdt, int newlen)
{
    void *p = (char *)fdt + fdt_off_device_tree_strings(fdt) + fdt_size_device_tree_strings(fdt);
    int   err;

    if ((err = _fdt_splice(fdt, p, 0, newlen))) {
        return err;
    }

    fdt_set_size_device_tree_strings(fdt, fdt_size_device_tree_strings(fdt) + newlen);
    return 0;
}

/**
 * @brief 取字符串在表中的偏移，不存在则追加到表尾
 *
 * @details 先用 `_fdt_find_string()` 在现有字符串表里做子串匹配（含结尾
 *          NUL 终止符）；命中即返回其相对表首的偏移。未命中时把「当前表尾」记入
 *          `new`，调用 `_fdt_splice_string()` 为表扩张 `strlen(s) + 1` 字节，
 *          再把字符串（含终止符）拷入该位置并返回其偏移。
 *
 * @param[in] fdt 设备树blob起始地址（字符串表可能被扩张）
 * @param[in] s   以 NUL 终止符 结尾的字符串（属性名或节点 unit 名不会走到这里，
 *                调用者传入的都是属性名）
 * @return 成功返回字符串相对字符串表首的偏移（非负，可为 0）；
 *         空间不足时返回 `-FDT_ERR_NOSPACE`
 *
 * @note 由于匹配走的是子串查找，返回的偏移可能指向某个更长字符串的中间
 *       （例如请求 `"name"` 可能命中 `"xname"` 的尾部）；这与只读侧
 *       `fdt_string()` 的用法组合时会造成名称混淆。属代码现状，本批仅登记不改。
 */
static int _fdt_find_add_string(void *fdt, const char *s)
{
    char       *strtab = (char *)fdt + fdt_off_device_tree_strings(fdt);
    const char *p;
    char *new;
    int len = strlen(s) + 1;
    int err;

    p = _fdt_find_string(strtab, fdt_size_device_tree_strings(fdt), s);

    if (p) {
        /* found it */
        return (p - strtab);
    }

    new = strtab + fdt_size_device_tree_strings(fdt);
    err = _fdt_splice_string(fdt, len);

    if (err) {
        return err;
    }

    memcpy(new, s, len);
    return (new - strtab);
}

/**
 * @brief 在预留内存表末尾追加一个保留区表项
 *
 * @details 校验头部后，用 `_fdt_mem_rsv_w(fdt, fdt_num_mem_rsv(fdt))` 定位到
 *          当前表尾（即 `(0, 0)` 终止项所在位置），以
 *          `_fdt_splice_mem_rsv(fdt, re, 0, 1)` 在其位置凭空腾出一个表项的
 *          空间（其后所有内容整体后移，`off_struct` 与 `off_strings` 同步
 *          增加 `sizeof(struct fdt_reserve_entry)`），再把 `address`、`size`
 *          以大端 64 位写入。由于新项位于旧终止项之前，表尾的 `(0, 0)` 终止项
 *          依然存在，`fdt_num_mem_rsv()` 的计数随之自然加一。
 *
 * @param[in] fdt     设备树blob起始地址（会被就地修改）
 * @param[in] address 保留区起始地址（主机序，写入时转大端）
 * @param[in] size    保留区字节数（主机序；不能为 0，否则该项不被计数）
 * @return 成功返回 0；头部非法时返回 `FDT_RW_CHECK_HEADER()` 的错误码；
 *         空间不足或切点非法时返回 `_fdt_splice_mem_rsv()` 的错误码
 */
int fdt_add_mem_rsv(void *fdt, uint64_t address, uint64_t size)
{
    struct fdt_reserve_entry *re;
    int                       err;

    FDT_RW_CHECK_HEADER(fdt);

    re  = _fdt_mem_rsv_w(fdt, fdt_num_mem_rsv(fdt));
    err = _fdt_splice_mem_rsv(fdt, re, 0, 1);

    if (err) {
        return err;
    }

    re->address = cpu_to_fdt64(address);
    re->size    = cpu_to_fdt64(size);
    return 0;
}

/**
 * @brief 删除预留内存表中第 `n` 个表项
 *
 * @details 先按 `n` 取出表项指针（`_fdt_mem_rsv_w()` 只做地址运算，不校验
 *          下标），再校验头部与下标合法性；用 _fdt_splice_mem_rsv(fdt, re,
 *          1, 0) 把该表项的 16 字节收回，其后的内容整体前移，
 *          `off_struct` 与 `off_strings` 同步减小，因此 `(0, 0)` 终止项
 *          仍然留在表尾。
 *
 * @param[in] fdt 设备树blob起始地址（会被就地修改）
 * @param[in] n   待删除表项的下标（从 0 开始，不是字节偏移）
 * @return 成功返回 0；头部非法时返回 `FDT_RW_CHECK_HEADER()` 的错误码；
 *         `n` 不小于 `fdt_num_mem_rsv()` 时返回 `-FDT_ERR_NOTFOUND`；
 *         切点非法时返回 `_fdt_splice_mem_rsv()` 的错误码
 *
 * @note 表项指针在检查 `n` 之前就已算出，但 `_fdt_mem_rsv_w()` 不解引用，
 *       故非法下标只产生悬空地址而不会越界读写。属代码现状，本批仅登记不改。
 */
int fdt_del_mem_rsv(void *fdt, int n)
{
    struct fdt_reserve_entry *re = _fdt_mem_rsv_w(fdt, n);
    int                       err;

    FDT_RW_CHECK_HEADER(fdt);

    if (n >= fdt_num_mem_rsv(fdt)) {
        return -FDT_ERR_NOTFOUND;
    }

    err = _fdt_splice_mem_rsv(fdt, re, 1, 0);

    if (err) {
        return err;
    }

    return 0;
}

/**
 * @brief 把已有属性的值区间改成新长度，并把属性头里的长度字段同步更新
 *
 * @details 用 `fdt_get_property_w()` 在节点内按名查找属性，同时取回旧值长度
 *          `oldlen`；找不到时把该函数写入 `oldlen` 的负错误码原样返回。
 *          命中后只对**值部分**动手：以 `_fdt_splice_struct()` 把
 *          `(*prop)->data` 处的 `FDT_TAGALIGN(oldlen)` 字节换成
 *          `FDT_TAGALIGN(len)` 字节（结构块长度与字符串表偏移随之调整），
 *          属性头（标签、名称偏移、长度）本身不被搬移，故 `*prop` 仍然有效；
 *          最后把 `(*prop)->len` 改写为大端的 `len`。值内容不在此写入，
 *          由调用者 `memcpy`。
 *
 * @param[in]  fdt        设备树blob起始地址（会被就地修改）
 * @param[in]  nodeoffset 属性所属节点的 `FDT_BEGIN_NODE` 起始偏移
 * @param[in]  name       属性名
 * @param[in]  len        属性值的新字节数
 * @param[out] prop       输出定位到的属性头指针，供调用者填写值
 * @return 成功返回 0；属性不存在等查找失败返回 `fdt_get_property_w()` 的
 *         负错误码（`fdt_setprop()` 依此判断是否需要新建属性）；
 *         空间不足或切点非法时返回 `_fdt_splice_struct()` 的错误码
 *
 * @note 扩容时新增的填充字节不会被清零，若调用者只写 `len` 字节，
 *       尾部对齐填充里会残留旧内容。属代码现状，本批仅登记不改。
 */
static int _fdt_resize_property(void *fdt, int nodeoffset, const char *name, int len, struct fdt_property **prop)
{
    int oldlen;
    int err;

    *prop = fdt_get_property_w(fdt, nodeoffset, name, &oldlen);

    if (!(*prop)) {
        return oldlen;
    }

    if ((err = _fdt_splice_struct(fdt, (*prop)->data, FDT_TAGALIGN(oldlen), FDT_TAGALIGN(len)))) {
        return err;
    }

    (*prop)->len = cpu_to_fdt32(len);
    return 0;
}

/**
 * @brief 在节点内新建一条属性，并填好属性头（值内容由调用者写入）
 *
 * @details 四步：① `_fdt_check_node_offset()` 确认 `nodeoffset` 处确实是
 *          `FDT_BEGIN_NODE`，并取回其后继偏移 `nextoffset`；②
 *          `_fdt_find_add_string()` 取得（或新建）属性名在字符串表中的偏移；
 *          ③ 把 `nextoffset` 处作为切点，用 _fdt_splice_struct(fdt, *prop,
 *          0, proplen) 腾出 sizeof(struct fdt_property) +
 *          FDT_TAGALIGN(len)（即 12 字节属性头加对齐后的值区）；④ 依次写入
 *          大端的 `FDT_PROP` 标签、名称偏移与值长度。
 *          注意插入点是节点名之后的第一个标签，因此新属性排在节点原有属性与
 *          子节点**之前**，不保证与既有属性相邻。
 *
 * @param[in]  fdt        设备树blob起始地址（字符串表与结构块都可能被扩张）
 * @param[in]  nodeoffset 待添加属性所在节点的 `FDT_BEGIN_NODE` 起始偏移
 * @param[in]  name       属性名（以 NUL 终止符 结尾）
 * @param[in]  len        属性值的字节数（可为 0，表示空值属性）
 * @param[out] prop       输出新属性头指针，调用者需把 `len` 字节值拷入其
 *                        `data` 区
 * @return 成功返回 0；`nodeoffset` 非法返回 `_fdt_check_node_offset()` 的
 *         `-FDT_ERR_BADOFFSET`；名字无法写入返回 `_fdt_find_add_string()` 的
 *         `-FDT_ERR_NOSPACE`；空间不足返回 `_fdt_splice_struct()` 的错误码
 *
 * @note 属性名已写入字符串表之后，若 `_fdt_splice_struct()` 因空间不足失败，
 *       该字符串不会被回收，只是留下一个无人引用的表项。
 *       属代码现状，本批仅登记不改。
 */
static int _fdt_add_property(void *fdt, int nodeoffset, const char *name, int len, struct fdt_property **prop)
{
    int proplen;
    int nextoffset;
    int namestroff;
    int err;

    if ((nextoffset = _fdt_check_node_offset(fdt, nodeoffset)) < 0) {
        return nextoffset;
    }

    namestroff = _fdt_find_add_string(fdt, name);

    if (namestroff < 0) {
        return namestroff;
    }

    *prop   = _fdt_offset_ptr_w(fdt, nextoffset);
    proplen = sizeof(**prop) + FDT_TAGALIGN(len);

    err     = _fdt_splice_struct(fdt, *prop, 0, proplen);

    if (err) {
        return err;
    }

    (*prop)->tag     = cpu_to_fdt32(FDT_PROP);
    (*prop)->nameoff = cpu_to_fdt32(namestroff);
    (*prop)->len     = cpu_to_fdt32(len);
    return 0;
}

/**
 * @brief 修改节点名（结构块内的 `FDT_BEGIN_NODE` 名字字段）
 *
 * @details 先用 `fdt_get_name()` 取到名字首地址与旧长度（失败时该函数把错误码
 *          写进 `oldlen` 并返回空指针，本函数据此返回同一错误码），再把
 *          旧名字区间 `FDT_TAGALIGN(oldlen + 1)` 换成新名字的
 *          `FDT_TAGALIGN(newlen + 1)`；`_fdt_splice_struct()` 会同步调整结构块
 *          长度与字符串表偏移，最后 `memcpy` 写入含终止符的 `newlen + 1` 字节。
 *          由于新旧区间都被补零到 4 字节边界，末尾填充字节属于同一区间，
 *          不会污染后继标签。
 *
 * @param[in] fdt        设备树blob起始地址（会被就地修改）
 * @param[in] nodeoffset 节点 `FDT_BEGIN_NODE` 标签的起始偏移
 * @param[in] name       新的节点名（以 NUL 终止符 结尾；unit 地址按惯例与名字写在
 *                       同一个字符串里，本函数不做拆分或校验）
 * @return 成功返回 0；名字非法时返回 `fdt_get_name()` 写入 `oldlen` 的负错误码
 *         （如 `-FDT_ERR_BADOFFSET`）；空间不足或切点非法时返回
 *         `_fdt_splice_struct()` 的错误码
 *
 * @note 传入 `nodeoffset = 0`（根节点）也能通过校验，而根节点按规范必须是
 *       匿名节点（名字为空串），因此本接口可把根节点改名，令
 *       `fdt_path_offset("/")` 之类的解析失效。属代码现状，本批仅登记不改。
 */
int fdt_set_name(void *fdt, int nodeoffset, const char *name)
{
    char *namep;
    int   oldlen, newlen;
    int   err;

    FDT_RW_CHECK_HEADER(fdt);

    namep = (char *)(uintptr_t)fdt_get_name(fdt, nodeoffset, &oldlen);

    if (!namep) {
        return oldlen;
    }

    newlen = strlen(name);

    err    = _fdt_splice_struct(fdt, namep, FDT_TAGALIGN(oldlen + 1), FDT_TAGALIGN(newlen + 1));

    if (err) {
        return err;
    }

    memcpy(namep, name, newlen + 1);
    return 0;
}

/**
 * @brief 写入属性：已有则按需改长覆盖，没有则新建，最后拷入值
 *
 * @details 先 `_fdt_resize_property()` 尝试就地调整已有属性的值长度；
 *          仅当它返回 `-FDT_ERR_NOTFOUND` 时才退化到 `_fdt_add_property()`
 *          新建属性（其他错误直接返回，不会误建）。两条路径都会通过 `prop`
 *          带回属性头指针，随后 `memcpy(prop->data, val, len)` 写入值本身。
 *          与只读侧的 `fdt_setprop_inplace()` 相比，本接口允许长度变化，
 *          代价是需要搬移结构区并可能耗尽blob后的空闲空间。
 *
 * @param[in] fdt        设备树blob起始地址（会被就地修改）
 * @param[in] nodeoffset 属性所属节点的 `FDT_BEGIN_NODE` 起始偏移
 * @param[in] name       属性名（以 NUL 终止符 结尾；不存在时会被加入字符串表）
 * @param[in] val        属性值缓冲区；`len` 为 0 时不会被读取，可传空指针
 * @param[in] len        属性值字节数（可为 0）
 * @return 成功返回 0；头部非法时返回 `FDT_RW_CHECK_HEADER()` 的错误码；
 *         其余负值来自 `_fdt_resize_property()`/`_fdt_add_property()`
 *         （常见 `-FDT_ERR_BADOFFSET`、`-FDT_ERR_NOSPACE`）
 */
int fdt_setprop(void *fdt, int nodeoffset, const char *name, const void *val, int len)
{
    struct fdt_property *prop;
    int                  err;

    FDT_RW_CHECK_HEADER(fdt);

    err = _fdt_resize_property(fdt, nodeoffset, name, len, &prop);

    if (err == -FDT_ERR_NOTFOUND) {
        err = _fdt_add_property(fdt, nodeoffset, name, len, &prop);
    }

    if (err) {
        return err;
    }

    memcpy(prop->data, val, len);
    return 0;
}

/**
 * @brief 彻底删除一条属性（连标签、名称偏移、长度与值一起移除）
 *
 * @details 用 `fdt_get_property_w()` 定位属性并取回值长度 `len`（找不到时把
 *          该函数写入 `len` 的错误码原样返回）；整条记录长度为
 *          `sizeof(struct fdt_property) + FDT_TAGALIGN(len)`（属性头按本树
 *          的零长度数组定义恰为 12 字节），以 `_fdt_splice_struct()` 从属性头
 *          起始处删除这么多字节，其后内容整体前移。
 *
 * @param[in] fdt        设备树blob起始地址（会被就地修改）
 * @param[in] nodeoffset 属性所属节点的 `FDT_BEGIN_NODE` 起始偏移
 * @param[in] name       待删除的属性名
 * @return 成功返回 0；属性不存在等查找失败返回 `fdt_get_property_w()` 的负
 *         错误码（常见 `-FDT_ERR_NOTFOUND`）；切点非法返回
 *         `-FDT_ERR_BADOFFSET`
 *
 * @note 与 `fdt_nop_property()` 不同，这里会真正收缩结构块，因此之前的节点/
 *       属性偏移全部失效；属性名字符串仍留在字符串表中，不会被回收，
 *       需 `fdt_pack()` 或重写才能清理。属代码现状，本批仅登记不改。
 */
int fdt_delprop(void *fdt, int nodeoffset, const char *name)
{
    struct fdt_property *prop;
    int                  len, proplen;

    FDT_RW_CHECK_HEADER(fdt);

    prop = fdt_get_property_w(fdt, nodeoffset, name, &len);

    if (!prop) {
        return len;
    }

    proplen = sizeof(*prop) + FDT_TAGALIGN(len);
    return _fdt_splice_struct(fdt, prop, proplen, 0);
}

/**
 * @brief 在父节点下新建一个空子节点（限定名字长度版本），返回其偏移
 *
 * @details 流程：① `FDT_RW_CHECK_HEADER()` 校验布局并把版本降到 0x11；
 *          ② `fdt_subnode_offset_namelen()` 查重——同名子节点已存在返回
 *          `-FDT_ERR_EXISTS`，其他负值（父偏移非法等）原样返回；
 *          ③ 定位插入点：先 `fdt_next_tag()` 跨过父节点自身的
 *          `FDT_BEGIN_NODE`，再循环吞掉 `FDT_PROP` 与 `FDT_NOP`，停在第一个
 *          既非属性也非 NOP 的标签（通常是首个子节点的 `FDT_BEGIN_NODE`，
 *          没有子节点时是父节点的 `FDT_END_NODE`），保证新节点排在父节点属性
 *          之后、既有子节点之前，符合设备树「先属性后子节点」的惯例；
 *          ④ `_fdt_splice_struct()` 在该点插入
 *          sizeof(struct fdt_node_header) + FDT_TAGALIGN(namelen + 1) +
 *          FDT_TAGSIZE 字节（头标签 + 名字 + 配对的 `FDT_END_NODE`）；
 *          ⑤ 写入大端的 `FDT_BEGIN_NODE`、清零并把名字拷入 `namelen` 字节、
 *          在区间末尾写入大端 `FDT_END_NODE`。
 *
 * @param[in] fdt         设备树blob起始地址（会被就地修改）
 * @param[in] parentoffset 父节点的 `FDT_BEGIN_NODE` 起始偏移（0 表示根节点）
 * @param[in] name        子节点名（不要求以 NUL 终止符 结尾，长度由 `namelen` 决定）
 * @param[in] namelen     子节点名的字节数（不含终止符）
 * @return 成功返回新节点的 `FDT_BEGIN_NODE` 偏移（非负，供后续
 *         `fdt_setprop()`/`fdt_add_subnode()` 使用）；同名已存在返回
 *         `-FDT_ERR_EXISTS`；头部非法返回 `FDT_RW_CHECK_HEADER()` 的错误码；
 *         其余负值来自 `fdt_subnode_offset_namelen()` 或
 *         `_fdt_splice_struct()`（如 `-FDT_ERR_NOSPACE`）
 *
 * @note 不校验 `name` 中是否含 `"/"` 之类会破坏路径解析的字符，也不校验
 *       `namelen` 是否为负；`namelen` 为负时 `FDT_TAGALIGN(namelen + 1)`
 *       变成负数，会让 `_fdt_splice()` 把切点之前的内存当作搬移目标写入，
 *       破坏blob。属代码现状，本批仅登记不改。
 */
int fdt_add_subnode_namelen(void *fdt, int parentoffset, const char *name, int namelen)
{
    struct fdt_node_header *nh;
    int                     offset, nextoffset;
    int                     nodelen;
    int                     err;
    uint32_t                tag;
    uint32_t               *endtag;

    FDT_RW_CHECK_HEADER(fdt);

    offset = fdt_subnode_offset_namelen(fdt, parentoffset, name, namelen);

    if (offset >= 0) {
        return -FDT_ERR_EXISTS;
    } else if (offset != -FDT_ERR_NOTFOUND) {
        return offset;
    }

    /* Try to place the new node after the parent's properties */
    fdt_next_tag(fdt, parentoffset, &nextoffset); /* skip the BEGIN_NODE */

    do {
        offset = nextoffset;
        tag    = fdt_next_tag(fdt, offset, &nextoffset);
    } while ((tag == FDT_PROP) || (tag == FDT_NOP));

    nh      = _fdt_offset_ptr_w(fdt, offset);
    nodelen = sizeof(*nh) + FDT_TAGALIGN(namelen + 1) + FDT_TAGSIZE;

    err     = _fdt_splice_struct(fdt, nh, 0, nodelen);

    if (err) {
        return err;
    }

    nh->tag = cpu_to_fdt32(FDT_BEGIN_NODE);
    memset(nh->name, 0, FDT_TAGALIGN(namelen + 1));
    memcpy(nh->name, name, namelen);
    endtag  = (uint32_t *)((char *)nh + nodelen - FDT_TAGSIZE);
    *endtag = cpu_to_fdt32(FDT_END_NODE);

    return offset;
}

/**
 * @brief 在父节点下新建一个空子节点（以 NUL 终止符 结尾的名字版本）
 *
 * @details 仅是 `fdt_add_subnode_namelen()` 的包装，用 `strlen(name)` 求出
 *          名字长度后转发；因此同样要求 `name` 必须以 NUL 终止符 结尾。
 *
 * @param[in] fdt          设备树blob起始地址（会被就地修改）
 * @param[in] parentoffset 父节点的 `FDT_BEGIN_NODE` 起始偏移（0 表示根节点）
 * @param[in] name         子节点名（以 NUL 终止符 结尾）
 * @return 成功返回新节点的 `FDT_BEGIN_NODE` 偏移；否则返回
 *         `fdt_add_subnode_namelen()` 的负错误码（如 `-FDT_ERR_EXISTS`、
 *         `-FDT_ERR_NOSPACE`）
 */
int fdt_add_subnode(void *fdt, int parentoffset, const char *name)
{
    return fdt_add_subnode_namelen(fdt, parentoffset, name, strlen(name));
}

/**
 * @brief 删除整个节点子树（含其属性与全部后代节点）
 *
 * @details 先用 `_fdt_node_end_offset()` 求出子树结束标签之后的偏移（失败时
 *          直接返回该错误码），再以 `_fdt_splice_struct()` 从
 *          `_fdt_offset_ptr_w(fdt, nodeoffset)` 起删除
 *          `endoffset - nodeoffset` 字节，结构块长度与字符串表偏移随之收缩。
 *          与 `fdt_nop_node()` 不同，这里真正回收了结构块空间，删除点之后的
 *          所有节点/属性偏移都会失效，必须重新查找。
 *
 * @param[in] fdt        设备树blob起始地址（会被就地修改）
 * @param[in] nodeoffset 待删除节点 `FDT_BEGIN_NODE` 标签的起始偏移
 * @return 成功返回 0；偏移非法或遍历失败时返回 `_fdt_node_end_offset()` 的
 *         负错误码；切点非法返回 `-FDT_ERR_BADOFFSET`
 *
 * @note 对根节点（`nodeoffset = 0`）调用同样能通过校验，会把根节点的
 *       `FDT_BEGIN_NODE` 到 `FDT_END_NODE` 整段删掉，只剩孤立的 `FDT_END`
 *       标签，得到一棵没有根节点、无法再按路径访问的树。
 *       属代码现状，本批仅登记不改。
 */
int fdt_del_node(void *fdt, int nodeoffset)
{
    int endoffset;

    FDT_RW_CHECK_HEADER(fdt);

    endoffset = _fdt_node_end_offset(fdt, nodeoffset);

    if (endoffset < 0) {
        return endoffset;
    }

    return _fdt_splice_struct(fdt, _fdt_offset_ptr_w(fdt, nodeoffset), endoffset - nodeoffset, 0);
}

/**
 * @brief 把三个数据块压实到紧凑布局，并把头部偏移字段改成新值
 *
 * @details 目标布局固定为：头部之后紧跟
 *          `FDT_ALIGN(sizeof(struct fdt_header), 8)` 处的预留内存表（长
 *          `mem_rsv_size`），其后是结构块（长 `struct_size`），最后是字符串表
 *          （长取自 `old` 的 `size_strings`）。三块依次用 `memmove` 搬到
 *          `new` 的对应位置，随后写入 `new` 头部的 `off_mem_rsvmap`、
 *          `off_struct`/`size_struct`、`off_strings`/`size_strings`。
 *          头部本身不在此搬运，由调用者保证 `new` 处已有（或随后补齐）头部；
 *          `old == new` 即为原地压实，`memmove` 能正确处理区间重叠。
 *
 * @param[in]  old         源blob起始地址
 * @param[out] new         目标缓冲区起始地址（须已含或将被填入头部）
 * @param[in]  mem_rsv_size 目标布局下预留内存表的字节数（含 `(0,0)` 终止项）
 * @param[in]  struct_size 结构块字节数
 *
 * @note 不检查 `new` 的容量，也不更新 `totalsize`；容量校验由
 *       `fdt_open_into()` 负责，`fdt_pack()` 则在调用后自行收缩总长。
 *       属代码现状，本批仅登记不改。
 */
static void _fdt_packblocks(const char *old, char *new, int mem_rsv_size, int struct_size)
{
    int mem_rsv_off, struct_off, strings_off;

    mem_rsv_off = FDT_ALIGN(sizeof(struct fdt_header), 8);
    struct_off  = mem_rsv_off + mem_rsv_size;
    strings_off = struct_off + struct_size;

    memmove(new + mem_rsv_off, old + fdt_off_mem_rsvmap(old), mem_rsv_size);
    fdt_set_off_mem_rsvmap(new, mem_rsv_off);

    memmove(new + struct_off, old + fdt_off_device_tree_struct(old), struct_size);
    fdt_set_off_device_tree_struct(new, struct_off);
    fdt_set_size_device_tree_struct(new, struct_size);

    memmove(new + strings_off, old + fdt_off_device_tree_strings(old), fdt_size_device_tree_strings(old));
    fdt_set_off_device_tree_strings(new, strings_off);
    fdt_set_size_device_tree_strings(new, fdt_size_device_tree_strings(old));
}

/**
 * @brief 把blob打开成可读写形态并放进指定缓冲区，必要时重排三块布局
 *
 * @details 步骤：① `FDT_CHECK_HEADER()` 校验幻数与版本；② 按
 *          `(fdt_num_mem_rsv() + 1) * sizeof(struct fdt_reserve_entry)` 预算
 *          压实后的预留表长度（`+1` 是给 `(0, 0)` 终止项留位）；③ 结构块长度
 *          直接取头部的 `size_struct`，版本低于 0x11 的blob没有该字段，改为
 *          从偏移 0 起用 `fdt_next_tag()` 逐标签走到 `FDT_END` 累加得出
 *          （中途得到负偏移即遍历失败，直接返回该错误码）；④ 若按上述尺寸
 *          判断三块布局**已经合法**，就只 `fdt_move()` 拷入 `buf`，再把版本
 *          置 17、写入 `size_struct`、`totalsize` 置为 `bufsize` 后返回；
 *          ⑤ 否则先检查 `bufsize >= newsize`，把转换结果就地建在 `buf` 起始
 *          处；若该区间与原树地址重叠（原树可能正在这块缓冲区里），改为建在
 *          原树之后 `fdtend` 处，再检查是否越出 `buf` 容量；⑥
 *          `_fdt_packblocks()` 生成紧凑布局，`memmove()` 搬回 `buf` 起始，
 *          最后补齐头部：`FDT_MAGIC`、`totalsize = bufsize`、版本 17、
 *          `last_comp_version` 16、并沿用原 `boot_cpuid_phys`。
 *
 * @param[in]  fdt     源设备树blob起始地址（允许与 `buf` 指向同一块内存或重叠）
 * @param[out] buf     目标缓冲区起始地址，打开后的blob从这里开始
 * @param[in]  bufsize 目标缓冲区的字节容量
 * @return 成功返回 0；头部非法返回 `FDT_CHECK_HEADER()` 的错误码；
 *         容量不足返回 `-FDT_ERR_NOSPACE`；版本低于 0x11 且结构块遍历失败时
 *         返回 `fdt_next_tag()` 透传的负偏移
 *
 * @note 布局已合法的那条快速路径不修正 `off_mem_rsvmap`/`off_struct` 等偏移，
 *       也不写 `last_comp_version`，因此原树里偏大的块间距与旧的兼容版本会
 *       被保留；另 `newsize` 由若干 `int` 相加得出，超大blob存在溢出风险。
 *       属代码现状，本批仅登记不改。
 */
int fdt_open_into(const void *fdt, void *buf, int bufsize)
{
    int         err;
    int         mem_rsv_size, struct_size;
    int         newsize;
    const char *fdtstart = fdt;
    const char *fdtend   = fdtstart + fdt_totalsize(fdt);
    char       *tmp;

    FDT_CHECK_HEADER(fdt);

    mem_rsv_size = (fdt_num_mem_rsv(fdt) + 1) * sizeof(struct fdt_reserve_entry);

    if (fdt_version(fdt) >= 17) {
        struct_size = fdt_size_device_tree_struct(fdt);
    } else {
        struct_size = 0;

        while (fdt_next_tag(fdt, struct_size, &struct_size) != FDT_END) {
        }

        if (struct_size < 0) {
            return struct_size;
        }
    }

    if (!_fdt_blocks_misordered(fdt, mem_rsv_size, struct_size)) {
        /* no further work necessary */
        err = fdt_move(fdt, buf, bufsize);

        if (err) {
            return err;
        }

        fdt_set_version(buf, 17);
        fdt_set_size_device_tree_struct(buf, struct_size);
        fdt_set_totalsize(buf, bufsize);
        return 0;
    }

    /* Need to reorder */
    newsize = FDT_ALIGN(sizeof(struct fdt_header), 8) + mem_rsv_size + struct_size + fdt_size_device_tree_strings(fdt);

    if (bufsize < newsize) {
        return -FDT_ERR_NOSPACE;
    }

    /* First attempt to build converted tree at beginning of buffer */
    tmp = buf;

    /* But if that overlaps with the old tree... */
    if (((tmp + newsize) > fdtstart) && (tmp < fdtend)) {
        /* Try right after the old tree instead */
        tmp = (char *)(uintptr_t)fdtend;

        if ((tmp + newsize) > ((char *)buf + bufsize)) {
            return -FDT_ERR_NOSPACE;
        }
    }

    _fdt_packblocks(fdt, tmp, mem_rsv_size, struct_size);
    memmove(buf, tmp, newsize);

    fdt_set_magic(buf, FDT_MAGIC);
    fdt_set_totalsize(buf, bufsize);
    fdt_set_version(buf, 17);
    fdt_set_last_comp_version(buf, 16);
    fdt_set_boot_cpuid_phys(buf, fdt_boot_cpuid_phys(fdt));

    return 0;
}

/**
 * @brief 原地压实blob：去掉尾部空闲空间，把总长收缩到实际数据长度
 *
 * @details 校验读写头部后，按 (fdt_num_mem_rsv() + 1) *
 *          sizeof(struct fdt_reserve_entry) 取预留表长度（`+1` 为 `(0, 0)`
 *          终止项），连同 `size_struct` 与 `size_strings` 交给
 *          `_fdt_packblocks(fdt, fdt, ...)` 原地重排，最后把
 *          `totalsize` 收缩为 `_fdt_data_size(fdt)`。
 *          常用于blob由大缓冲区构建完成之后归还内存，或作为序列化前的收尾。
 *
 * @param[in] fdt 设备树blob起始地址（会被就地重排）
 * @return 成功恒返回 0；头部非法或布局不合法时返回
 *         `FDT_RW_CHECK_HEADER()` 的错误码（`-FDT_ERR_BADMAGIC`、
 *         `-FDT_ERR_BADVERSION`、`-FDT_ERR_BADLAYOUT` 等）
 *
 * @note 压实后 `totalsize` 等于数据长度，空闲空间为 0，继续用
 *       `fdt_setprop()`/`fdt_add_subnode()` 等接口会返回
 *       `-FDT_ERR_NOSPACE`，必须再用 `fdt_open_into()` 扩开空间。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int fdt_pack(void *fdt)
{
    int mem_rsv_size;

    FDT_RW_CHECK_HEADER(fdt);

    mem_rsv_size = (fdt_num_mem_rsv(fdt) + 1) * sizeof(struct fdt_reserve_entry);
    _fdt_packblocks(fdt, fdt, mem_rsv_size, fdt_size_device_tree_struct(fdt));
    fdt_set_totalsize(fdt, _fdt_data_size(fdt));

    return 0;
}
