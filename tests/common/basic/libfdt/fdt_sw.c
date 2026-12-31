/**
 * @file tests/common/basic/libfdt/fdt_sw.c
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
 * @file fdt_sw.c
 * @author David Gibson (david@gibson.dropbear.id.au)
 * @brief libfdt 顺序写入（sequential write）接口：从零构建设备树blob
 *
 * @details 面向「一次成型、只往后追加」的构建场景：`fdt_create()` 在缓冲区
 *          头部写入 `FDT_SW_MAGIC` 的空blob，预留内存表与结构块从前往后生长
 *          （`fdt_add_reservemap_entry()`、`fdt_begin_node()`、
 *          `fdt_property()`、`fdt_end_node()`），字符串表从缓冲区尾部往前
 *          生长（`_fdt_find_add_string()` 返回的是相对表尾的负偏移）；
 *          `fdt_finish()` 补上 `FDT_END` 终止标签，把字符串表搬移到结构块
 *          之后、按新基址修正各属性的 `nameoff`，收缩 `totalsize` 并把幻数
 *          改回 `FDT_MAGIC`，从此blob转为可被只读/读写接口使用的完成形态。
 *          写入期间的所有长度约束都以 `fdt_totalsize()` 为唯一上限，不搬移
 *          已写入内容，因此构建过程不会破坏尚未闭合的结构。
 */
#include <libfdt/libfdt_env.h>

#include <libfdt/fdt.h>
#include <libfdt/libfdt.h>

#include "libfdt_internal.h"

/**
 * @brief 校验缓冲区处于顺序写入状态
 *
 * @details 只比较 `fdt_magic(fdt)` 是否等于 `FDT_SW_MAGIC`（即 `FDT_MAGIC`
 *          按位取反），不做版本、偏移一致性或块布局检查。
 *
 * @param[in] fdt 顺序写入中的blob起始地址
 * @return 处于写入状态返回 0；幻数不匹配返回 `-FDT_ERR_BADMAGIC`
 *
 * @note 源码中原有的 `FIXME` 已明确指出应当检查更多头部状态：当前写法下，
 *       任何幻数恰为 `FDT_SW_MAGIC` 的内存都可被当作可写blob继续追加，
 *       偏移字段非法时 `_fdt_grab_space()` 仍会返回看似有效的指针。
 *       属代码现状，本批仅登记不改。
 */
static int _fdt_sw_check_header(void *fdt)
{
    if (fdt_magic(fdt) != FDT_SW_MAGIC) {
        return -FDT_ERR_BADMAGIC;
    }

    /* FIXME: should check more details about the header state */
    return 0;
}

/**
 * @brief 顺序写入接口的头部检查快捷宏：失败时把错误码直接返回给调用者
 *
 * @details 展开为一个语句块，内部声明局部变量 `err`，调用
 *          `_fdt_sw_check_header(fdt)`，非 0 即 `return err`。
 *
 * @note 宏体会在被展开处引入名为 `err` 的新作用域与同名局部变量，
 *       调用者函数内若已有 `err` 会被遮蔽。属代码现状，本批仅登记不改。
 */
#define FDT_SW_CHECK_HEADER(fdt)                                                                                                                     \
    {                                                                                                                                                \
        int err;                                                                                                                                     \
        if ((err = _fdt_sw_check_header(fdt)) != 0)                                                                                                  \
            return err;                                                                                                                              \
    }

/**
 * @brief 从结构块的空闲端点领取 `len` 字节，并把写入前沿前移
 *
 * @details 顺序写入期间结构块只用头部两个字段描述：写入前沿相对
 *          `off_device_tree_struct` 的位置就是 `size_device_tree_struct`。
 *          可用空间为 `totalsize - off_struct - size_strings`（减去字符串表
 *          已从缓冲区尾部占用的部分），越界或 `offset + len` 回绕时返回空指针
 *          且不改动任何状态；成功后把 `size_struct` 更新为 `offset + len`，
 *          返回 `_fdt_offset_ptr_w(fdt, offset)`（相对 `off_struct` 换算的地址）。
 *          领取到的区间内容不会被清零，由调用者负责写满有效字段。
 *
 * @param[in] fdt 顺序写入中的blob起始地址
 * @param[in] len 需要领取的字节数（已按标签对齐后的长度）
 * @return 成功返回指向新分配区间的可写指针；空间不足或长度回绕返回 NULL
 *
 * @note `len` 是 `size_t`，`offset + len` 在无符号域计算，因而
 *       `offset + len > spaceleft` 这一比较会把有符号的 `spaceleft` 提升为
 *       无符号；当字符串表已把空间吃光、`spaceleft` 为负时，该式反而成立与否
 *       取决于无符号大数，越界检查可能失效。
 *       属代码现状，本批仅登记不改。
 */
static void *_fdt_grab_space(void *fdt, size_t len)
{
    int offset = fdt_size_device_tree_struct(fdt);
    int spaceleft;

    spaceleft = fdt_totalsize(fdt) - fdt_off_device_tree_struct(fdt) - fdt_size_device_tree_strings(fdt);

    if ((offset + len < offset) || (offset + len > spaceleft)) {
        return NULL;
    }

    fdt_set_size_device_tree_struct(fdt, offset + len);
    return _fdt_offset_ptr_w(fdt, offset);
}

/**
 * @brief 在指定缓冲区里初始化一个空的顺序写入blob
 *
 * @details 要求 `bufsize` 至少容得下 `struct fdt_header`，随后把整块缓冲区
 *          清零，再写入头部：幻数取 `FDT_SW_MAGIC` 表示「尚未完成」，版本取
 *          `FDT_LAST_SUPPORTED_VERSION`、`last_comp_version` 取
 *          `FDT_FIRST_SUPPORTED_VERSION`、`totalsize` 记为整个缓冲区容量；
 *          `off_mem_rsvmap` 对齐到 `sizeof(struct fdt_reserve_entry)`（16）
 *          边界，`off_device_tree_struct` 暂等于 `off_mem_rsvmap`（随预留表
 *          项的追加而后移），`off_device_tree_strings` 置为 `bufsize`，即
 *          字符串表从缓冲区末尾向前生长。其余头部字段（`boot_cpuid_phys` 等）
 *          保持清零结果。
 *
 * @param[out] buf     用于承载blob的缓冲区起始地址
 * @param[in]  bufsize 缓冲区字节容量
 * @return 成功返回 0；容量小于头部大小返回 `-FDT_ERR_NOSPACE`
 *
 * @note `bufsize` 与 `sizeof(struct fdt_header)` 比较时会被提升为无符号数，
 *       因此传入负值不会被 `-FDT_ERR_NOSPACE` 拦下，反而作为极大的长度交给
 *       `memset(buf, 0, bufsize)`，直接越界写。
 *       属代码现状，本批仅登记不改。
 */
int fdt_create(void *buf, int bufsize)
{
    void *fdt = buf;

    if (bufsize < sizeof(struct fdt_header)) {
        return -FDT_ERR_NOSPACE;
    }

    memset(buf, 0, bufsize);

    fdt_set_magic(fdt, FDT_SW_MAGIC);
    fdt_set_version(fdt, FDT_LAST_SUPPORTED_VERSION);
    fdt_set_last_comp_version(fdt, FDT_FIRST_SUPPORTED_VERSION);
    fdt_set_totalsize(fdt, bufsize);

    fdt_set_off_mem_rsvmap(fdt, FDT_ALIGN(sizeof(struct fdt_header), sizeof(struct fdt_reserve_entry)));
    fdt_set_off_device_tree_struct(fdt, fdt_off_mem_rsvmap(fdt));
    fdt_set_off_device_tree_strings(fdt, bufsize);

    return 0;
}

/**
 * @brief 向顺序写入中的blob追加一条预留内存表项
 *
 * @details 只允许在结构块尚无任何内容时调用（`size_device_tree_struct` 必须为
 *          0），否则返回 `-FDT_ERR_BADSTATE`；写入位置是当前结构块前沿
 *          `off_device_tree_struct`，检查该位置加上一个表项不超过
 *          `totalsize`，随后以大端 64 位写入 `address` 与 `size`，并把
 *          `off_device_tree_struct` 前移 `sizeof(struct fdt_reserve_entry)`，
 *          使表项之间紧密相连、结构块从其之后开始。
 *
 * @param[in] fdt  顺序写入中的blob起始地址
 * @param[in] addr 保留区起始地址（主机序，写入时转大端）
 * @param[in] size 保留区字节数（主机序；`fdt_finish_reservemap()` 用 (0, 0)
 *                 作为终止项，故此处不应传 0 大小的真实保留区）
 * @return 成功返回 0；头部幻数不符返回 `-FDT_ERR_BADMAGIC`；已开始写结构块
 *         返回 `-FDT_ERR_BADSTATE`；缓冲区不足返回 `-FDT_ERR_NOSPACE`
 */
int fdt_add_reservemap_entry(void *fdt, uint64_t addr, uint64_t size)
{
    struct fdt_reserve_entry *re;
    int                       offset;

    FDT_SW_CHECK_HEADER(fdt);

    if (fdt_size_device_tree_struct(fdt)) {
        return -FDT_ERR_BADSTATE;
    }

    offset = fdt_off_device_tree_struct(fdt);

    if ((offset + sizeof(*re)) > fdt_totalsize(fdt)) {
        return -FDT_ERR_NOSPACE;
    }

    re          = (struct fdt_reserve_entry *)((char *)fdt + offset);
    re->address = cpu_to_fdt64(addr);
    re->size    = cpu_to_fdt64(size);

    fdt_set_off_device_tree_struct(fdt, offset + sizeof(*re));

    return 0;
}

/**
 * @brief 结束预留内存表：追加 `(0, 0)` 终止项
 *
 * @details 直接复用 `fdt_add_reservemap_entry(fdt, 0, 0)`，因此同样要求结构块
 *          尚未开始写入，也会同样推进 `off_device_tree_struct`。
 *
 * @param[in] fdt 顺序写入中的blob起始地址
 * @return 成功返回 0；否则透传 `fdt_add_reservemap_entry()` 的
 *         `-FDT_ERR_BADMAGIC`、`-FDT_ERR_BADSTATE` 或 `-FDT_ERR_NOSPACE`
 */
int fdt_finish_reservemap(void *fdt)
{
    return fdt_add_reservemap_entry(fdt, 0, 0);
}

/**
 * @brief 开启一个节点：追加 `FDT_BEGIN_NODE` 标签与（对齐后的）节点名
 *
 * @details 名字长度取 `namelen = strlen(name) + 1`（含终止符），用
 *          `_fdt_grab_space()` 领取 `sizeof(struct fdt_node_header)`（本树
 *          `name` 是零长度数组，故恰为 4 字节标签）加 `FDT_TAGALIGN(namelen)`
 *          的区间，写入大端的 `FDT_BEGIN_NODE` 标签后把含终止符的名字整体
 *          拷入 `nh->name`。节点之间靠调用者自行嵌套，本函数不记录层级。
 *
 * @param[in] fdt  顺序写入中的blob起始地址
 * @param[in] name 节点名（以 NUL 终止符 结尾；根节点按惯例传空串 `""`）
 * @return 成功返回 0；幻数不符返回 `-FDT_ERR_BADMAGIC`；空间不足返回
 *         `-FDT_ERR_NOSPACE`
 *
 * @note 不维护节点层级，连续两次 `fdt_begin_node()` 而不配对
 *       `fdt_end_node()` 也会照常写入；名字末尾到 4 字节对齐边界之间的填充
 *       字节不会被显式清零，只是依赖 `fdt_create()` 对整个缓冲区的预清零。
 *       属代码现状，本批仅登记不改。
 */
int fdt_begin_node(void *fdt, const char *name)
{
    struct fdt_node_header *nh;
    int                     namelen = strlen(name) + 1;

    FDT_SW_CHECK_HEADER(fdt);

    nh = _fdt_grab_space(fdt, sizeof(*nh) + FDT_TAGALIGN(namelen));

    if (!nh) {
        return -FDT_ERR_NOSPACE;
    }

    nh->tag = cpu_to_fdt32(FDT_BEGIN_NODE);
    memcpy(nh->name, name, namelen);
    return 0;
}

/**
 * @brief 关闭当前节点：追加一个 `FDT_END_NODE` 标签
 *
 * @details 用 `_fdt_grab_space(fdt, FDT_TAGSIZE)` 领取 4 字节，写入大端的
 *          `FDT_END_NODE`；该标签没有负载，因此无需对齐填充。
 *
 * @param[in] fdt 顺序写入中的blob起始地址
 * @return 成功返回 0；幻数不符返回 `-FDT_ERR_BADMAGIC`；空间不足返回
 *         `-FDT_ERR_NOSPACE`
 *
 * @note 不检查是否存在尚未关闭的节点，多余调用只会留下一个空的
 *       `FDT_END_NODE`，使树提前回到上一层甚至越过根节点。
 *       属代码现状，本批仅登记不改。
 */
int fdt_end_node(void *fdt)
{
    uint32_t *en;

    FDT_SW_CHECK_HEADER(fdt);

    en = _fdt_grab_space(fdt, FDT_TAGSIZE);

    if (!en) {
        return -FDT_ERR_NOSPACE;
    }

    *en = cpu_to_fdt32(FDT_END_NODE);
    return 0;
}

/**
 * @brief 取字符串在（倒序生长的）字符串表中的偏移，不存在则向表头方向追加
 *
 * @details 顺序写入阶段字符串表贴着缓冲区末尾向前生长：表尾基址是
 *          `(char *)fdt + fdt_totalsize(fdt)`，已用长度为
 *          `size_device_tree_strings`，故表的实际起点是 `strtab - strtabsize`。
 *          先用 `_fdt_find_string()` 在其中做含终止符的子串匹配，命中则返回
 *          `p - strtab`，即相对表尾基址的**负**偏移。未命中时按
 *          `offset = -strtabsize - (strlen(s) + 1)` 算出新字符串相对表尾基址
 *          的位置，检查 `totalsize + offset` 不小于结构块末尾
 *          `off_struct + size_struct`（否则会撞上已写入的结构），满足条件
 *          才把字符串（含 NUL 终止符）拷入，并把 `size_strings` 增加其长度。
 *          `fdt_finish()` 搬移字符串表后，正是给这些负偏移统一加上
 *          `size_strings` 把它们换算成相对新表首的正偏移。
 *
 * @param[in] fdt 顺序写入中的blob起始地址
 * @param[in] s   以 NUL 终止符 结尾的属性名
 * @return 成功返回相对缓冲区末尾的负偏移（必为负数）；字符串表与结构块之间
 *         已无空隙时返回 0 作为「放不下」的哨兵值
 *
 * @note 用 0 同时充当失败标记，意味着任何合法偏移都不可能是 0，这在负偏移
 *       约定下成立；但子串匹配可能命中更长字符串的中间，返回的偏移会指向
 *       与请求名不同的名字。属代码现状，本批仅登记不改。
 */
static int _fdt_find_add_string(void *fdt, const char *s)
{
    char       *strtab = (char *)fdt + fdt_totalsize(fdt);
    const char *p;
    int         strtabsize = fdt_size_device_tree_strings(fdt);
    int         len        = strlen(s) + 1;
    int         struct_top, offset;

    p = _fdt_find_string(strtab - strtabsize, strtabsize, s);

    if (p) {
        return p - strtab;
    }

    /* Add it */
    offset     = -strtabsize - len;
    struct_top = fdt_off_device_tree_struct(fdt) + fdt_size_device_tree_struct(fdt);

    if (fdt_totalsize(fdt) + offset < struct_top) {
        return 0; /* no more room :( */
    }

    memcpy(strtab + offset, s, len);
    fdt_set_size_device_tree_strings(fdt, strtabsize + len);
    return offset;
}

/**
 * @brief 追加一条属性：标签、名称偏移、长度与（对齐后的）值
 *
 * @details 先 `_fdt_find_add_string()` 取得属性名的负偏移，返回 0 表示字符串
 *          表已无处可放，直接以 `-FDT_ERR_NOSPACE` 失败；再用
 *          `_fdt_grab_space()` 领取 `sizeof(struct fdt_property)`（本树以零长度
 *          数组结尾，恰为 12 字节）加 `FDT_TAGALIGN(len)` 的区间，依次写入
 *          大端的 `FDT_PROP` 标签、名称偏移与值长度，最后 `memcpy` 拷入
 *          `len` 字节值。属性必须写在某个已打开的节点内，即位于
 *          `fdt_begin_node()` 与对应 `fdt_end_node()` 之间。
 *
 * @param[in] fdt  顺序写入中的blob起始地址
 * @param[in] name 属性名（以 NUL 终止符 结尾）
 * @param[in] val  属性值缓冲区；`len` 为 0 时不会被读取，可传空指针
 * @param[in] len  属性值字节数（可为 0）
 * @return 成功返回 0；幻数不符返回 `-FDT_ERR_BADMAGIC`；名字无法写入或结构区
 *         无空隙返回 `-FDT_ERR_NOSPACE`
 *
 * @note 只检查写入空间，不校验 `len` 是否为负：负值经 `FDT_TAGALIGN()` 变成
 *       极大的 `size_t`，被 `_fdt_grab_space()` 的回绕检查拦下，最终只表现为
 *       `-FDT_ERR_NOSPACE`，与真正的空间不足无法区分。
 *       属代码现状，本批仅登记不改。
 */
int fdt_property(void *fdt, const char *name, const void *val, int len)
{
    struct fdt_property *prop;
    int                  nameoff;

    FDT_SW_CHECK_HEADER(fdt);

    nameoff = _fdt_find_add_string(fdt, name);

    if (nameoff == 0) {
        return -FDT_ERR_NOSPACE;
    }

    prop = _fdt_grab_space(fdt, sizeof(*prop) + FDT_TAGALIGN(len));

    if (!prop) {
        return -FDT_ERR_NOSPACE;
    }

    prop->tag     = cpu_to_fdt32(FDT_PROP);
    prop->nameoff = cpu_to_fdt32(nameoff);
    prop->len     = cpu_to_fdt32(len);
    memcpy(prop->data, val, len);
    return 0;
}

/**
 * @brief 收尾：补 `FDT_END`、把字符串表搬到结构块之后并修正属性名偏移
 *
 * @details 四步：① 用 `_fdt_grab_space(fdt, FDT_TAGSIZE)` 在结构块末尾写入
 *          大端 `FDT_END`；② 算出旧表首 `totalsize - size_strings` 与新表首
 *          `off_struct + size_struct`，`memmove` 把整张字符串表搬到结构块
 *          紧随其后的位置，并把头部 `off_device_tree_strings` 改为新表首
 *          （`size_strings` 不变）；③ 从偏移 0 起用 `fdt_next_tag()` 遍历
 *          结构块，对每个 `FDT_PROP` 把 `nameoff` 加上 `size_strings`——
 *          构建期存的是相对缓冲区尾的负偏移，加上表长后恰好变成相对新表首的
 *          正偏移；遍历结束后若 `nextoffset` 为负说明结构被截断，把它作为
 *          错误码返回；④ 把 `totalsize` 收缩为 `newstroffset + size_strings`
 *          （即实际数据长度），并把幻数从 `FDT_SW_MAGIC` 改回 `FDT_MAGIC`，
 *          blob 从此进入可被只读与读写接口使用的完成状态。
 *
 * @param[in] fdt 顺序写入中的blob起始地址（完成后变为正式blob）
 * @return 成功返回 0；幻数不符返回 `-FDT_ERR_BADMAGIC`；结构块末尾放不下
 *         `FDT_END` 返回 `-FDT_ERR_NOSPACE`；结构遍历中断返回
 *         `fdt_next_tag()` 透传的负偏移
 *
 * @note 调用即不可逆：一旦成功，同一缓冲区不能再继续用
 *       `fdt_begin_node()`/`fdt_property()` 追加，需要改用 `fdt_open_into()`
 *       以读写模式打开；本函数也不会检查 begin/end 节点是否配平，配平错误
 *       只会在后续只读遍历时暴露。属代码现状，本批仅登记不改。
 */
int fdt_finish(void *fdt)
{
    char     *p = (char *)fdt;
    uint32_t *end;
    int       oldstroffset, newstroffset;
    uint32_t  tag;
    int       offset, nextoffset;

    FDT_SW_CHECK_HEADER(fdt);

    /* Add terminator */
    end = _fdt_grab_space(fdt, sizeof(*end));

    if (!end) {
        return -FDT_ERR_NOSPACE;
    }

    *end         = cpu_to_fdt32(FDT_END);

    /* Relocate the string table */
    oldstroffset = fdt_totalsize(fdt) - fdt_size_device_tree_strings(fdt);
    newstroffset = fdt_off_device_tree_struct(fdt) + fdt_size_device_tree_struct(fdt);
    memmove(p + newstroffset, p + oldstroffset, fdt_size_device_tree_strings(fdt));
    fdt_set_off_device_tree_strings(fdt, newstroffset);

    /* Walk the structure, correcting string offsets */
    offset = 0;

    while ((tag = fdt_next_tag(fdt, offset, &nextoffset)) != FDT_END) {
        if (tag == FDT_PROP) {
            struct fdt_property *prop = _fdt_offset_ptr_w(fdt, offset);
            int                  nameoff;

            nameoff = fdt32_to_cpu(prop->nameoff);
            nameoff += fdt_size_device_tree_strings(fdt);
            prop->nameoff = cpu_to_fdt32(nameoff);
        }

        offset = nextoffset;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (nextoffset < 0) {
        return nextoffset;
    }

    /* Finally, adjust the header */
    fdt_set_totalsize(fdt, newstroffset + fdt_size_device_tree_strings(fdt));
    fdt_set_magic(fdt, FDT_MAGIC);
    return 0;
}
