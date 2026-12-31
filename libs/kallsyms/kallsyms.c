/**
 * Copyright (c) 2002 Rusty Russell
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
 * @file kallsyms.c
 * @author Rusty Russell (rusty@rustcorp.com.au) IBM Corporation
 * @brief 内核符号表（kallsyms）压缩展开与符号查找的实现
 *
 * Changelog:
 * (25/Aug/2004) Paulo Marques (pmarques@grupopie.com)
 *  Changed the compression method from stem compression to "table lookup"
 *  compression.
 * (25/Nov/2011) Jean-Christophe Dubois (jcd@tribudubois.net)
 *  Adapted the file to xvisor
 */

#include <libs/kallsyms.h>
#include <libs/stringlib.h>
#include <vmm_stdio.h>

extern unsigned char _code_end;

/**
 * @brief 展开压缩流中的一个符号名
 *
 * @details kallsyms_names[] 中每个符号的格式为 [len][len 个 token 下标]：
 *          首字节给出压缩长度，随后 len 个字节分别索引
 *          kallsyms_token_index[]，再由 kallsyms_token_table[] 取出对应的
 *          子串。每个子串的第一个字符是符号类型（如 't'、'T'），会被跳过，
 *          其余字符顺序拼接到 result 并以 '\0' 结尾。
 *
 * @param[in] off 该符号在压缩流 kallsyms_names[] 中的偏移
 * @param[out] result 存放展开后符号名的缓冲区，长度应不小于 KSYM_NAME_LEN
 *
 * @return 下一个符号在压缩流中的偏移（off + len + 1）
 */
__notrace uint32_t kallsyms_expand_symbol(uint32_t off, char *result)
{
    int                  len, skipped_first = 0;
    const unsigned char *tptr, *data;

    /* Get the compressed symbol length from the first symbol byte. */
    data = &kallsyms_names[off];
    len  = *data;
    data++;

    /*
     * Update the offset to return the offset for the next symbol on
     * the compressed stream.
     */
    off += len + 1;

    /*
     * For every byte on the compressed symbol data, copy the table
     * entry for that byte.
     */
    while (len) {
        tptr = &kallsyms_token_table[kallsyms_token_index[*data]];
        data++;
        len--;

        while (*tptr) {
            if (skipped_first) {
                *result = *tptr;
                result++;
            } else {
                skipped_first = 1;
            }

            tptr++;
        }
    }

    *result = '\0';

    /* Return to offset to the next symbol. */
    return off;
}

/**
 * @brief 查找地址所属的符号及其大小、偏移
 *
 * @details 先 BUG_ON 断言 kallsyms_addresses[] 存在，然后在升序地址表上做
 *          二分查找，得到最后一个地址不大于 addr 的下标；再向前回退到第一个
 *          别名符号（地址相同的符号视为同一函数），并向后寻找第一个地址更大
 *          的符号作为符号结束地址，若没有则使用 _code_end。
 *
 * @param[in] addr 待查询的地址
 * @param[out] symbolsize 输出符号长度（结束地址 - 起始地址），可为 NULL
 * @param[out] offset 输出 addr 相对符号起始地址的偏移，可为 NULL
 *
 * @return 该地址所属符号在 kallsyms_addresses[] 中的下标
 */
__notrace uint64_t kallsyms_get_symbol_pos(uint64_t addr, uint64_t *symbolsize, uint64_t *offset)
{
    uint64_t symbol_start = 0, symbol_end = 0;
    uint64_t i, low, high, mid;

    /* This kernel should never had been booted. */
    BUG_ON(!kallsyms_addresses);

    /* Do a binary search on the sorted kallsyms_addresses array. */
    low  = 0;
    high = kallsyms_num_syms;

    while (high - low > 1) {
        mid = low + (high - low) / 2;

        if (kallsyms_addresses[mid] <= addr) {
            low = mid;
        } else {
            high = mid;
        }
    }

    /*
     * Search for the first aliased symbol. Aliased
     * symbols are symbols with the same address.
     */
    while (low && kallsyms_addresses[low - 1] == kallsyms_addresses[low]) {
        --low;
    }

    symbol_start = kallsyms_addresses[low];

    /* Search for next non-aliased symbol. */
    for (i = low + 1; i < kallsyms_num_syms; i++) {
        if (kallsyms_addresses[i] > symbol_start) {
            symbol_end = kallsyms_addresses[i];
            break;
        }
    }

    /* If we found no next symbol, we use the end of the section. */
    if (!symbol_end) {
        symbol_end = (uint64_t)_code_end;
    }

    if (symbolsize) {
        *symbolsize = symbol_end - symbol_start;
    }

    if (offset) {
        *offset = addr - symbol_start;
    }

    return low;
}

/**
 * @brief 由符号下标求出其在压缩流中的字节偏移
 *
 * @details kallsyms_markers[] 每 256 个符号记录一个起始偏移，因此先用
 *          pos >> 8 定位到最近的 marker，再顺序跳过 pos & 0xFF 个符号；
 *          由于每个符号按 [len][len 字节] 存储，跳过时只需累加 *name + 1。
 *
 * @param[in] pos 符号在 kallsyms_addresses[] 中的下标
 *
 * @return 该符号在 kallsyms_names[] 中的字节偏移
 */
__notrace uint32_t kallsyms_get_symbol_offset(uint64_t pos)
{
    const unsigned char *name;
    int                  i;

    /*
     * Use the closest marker we have. We have markers every 256 positions,
     * so that should be close enough.
     */
    name = &kallsyms_names[kallsyms_markers[pos >> 8]];

    /*
     * Sequentially scan all the symbols up to the point we're searching
     * for. Every symbol is stored in a [<len>][<len> bytes of data] format,
     * so we just need to add the len to the current pointer for every
     * symbol we wish to skip.
     */
    for (i = 0; i < (pos & 0xFF); i++) {
        name = name + (*name) + 1;
    }

    return name - kallsyms_names;
}

/**
 * @brief 查询地址对应的符号名，并输出大小与偏移
 *
 * @details 先把 namebuf 的首字节与末字节置 0，再通过
 *          kallsyms_get_symbol_pos() 取得符号下标、通过
 *          kallsyms_get_symbol_offset() 与 kallsyms_expand_symbol() 展开符号名。
 *
 * @param[in] addr 待查询的地址
 * @param[out] symbolsize 输出符号长度，可为 NULL
 * @param[out] offset 输出地址相对符号起始地址的偏移，可为 NULL
 * @param[out] namebuf 输出符号名，长度应不小于 KSYM_NAME_LEN
 *
 * @return 恒返回 namebuf 本身
 */
const __notrace char *kallsyms_lookup(uint64_t addr, uint64_t *symbolsize, uint64_t *offset, char *namebuf)
{
    uint64_t pos;

    namebuf[KSYM_NAME_LEN - 1] = 0;
    namebuf[0]                 = 0;

    pos                        = kallsyms_get_symbol_pos(addr, symbolsize, offset);
    /* Grab name */
    kallsyms_expand_symbol(kallsyms_get_symbol_offset(pos), namebuf);

    return namebuf;
}

/**
 * @brief 由符号名反查符号地址
 *
 * @details 从压缩流起始处逐个展开符号名并与 name 做 strcmp 比较，命中即
 *          返回对应地址；由于是线性扫描，符号数量很大时开销较高。
 *
 * @param[in] name 待查询的符号名
 *
 * @return 找到则返回符号地址，未找到返回 0
 */
__notrace uint64_t kallsyms_lookup_name(const char *name)
{
    char     namebuf[KSYM_NAME_LEN];
    uint64_t i;
    uint32_t off;

    for (i = 0, off = 0; i < kallsyms_num_syms; i++) {
        off = kallsyms_expand_symbol(off, namebuf);

        if (strcmp(namebuf, name) == 0) {
            return kallsyms_addresses[i];
        }
    }

    return 0;
}

/**
 * @brief 遍历所有符号并逐个回调
 *
 * @details 按压缩流顺序展开每个符号名，调用 fn(data, namebuf, address)；
 *          一旦回调返回非 0 立即返回该值，从而实现提前终止。
 *
 * @param[in] fn 回调函数，参数依次为 data、符号名、符号地址
 * @param[in] data 传给回调的私有数据
 *
 * @return 全部遍历完成返回 0，否则返回导致提前退出的回调返回值
 */
__notrace int kallsyms_on_each_symbol(int (*fn)(void *, const char *, uint64_t), void *data)
{
    char     namebuf[KSYM_NAME_LEN];
    uint64_t i;
    uint32_t off;
    int      ret;

    for (i = 0, off = 0; i < kallsyms_num_syms; i++) {
        off = kallsyms_expand_symbol(off, namebuf);
        ret = fn(data, namebuf, kallsyms_addresses[i]);

        if (ret != 0) {
            return ret;
        }
    }

    return 0;
}

/**
 * @brief 只求地址对应符号的大小与偏移，不展开符号名
 *
 * @details 直接复用 kallsyms_get_symbol_pos() 的二分查找结果，避免展开
 *          符号名带来的额外开销。
 *
 * @param[in] addr 待查询的地址
 * @param[out] symbolsize 输出符号长度，可为 NULL
 * @param[out] offset 输出地址相对符号起始地址的偏移，可为 NULL
 *
 * @return 符号下标非 0 时返回 1，否则返回 0
 *
 * @note 返回值由符号下标取两次逻辑非得到，当地址恰好落在表中第一个符号
 *       （下标为 0）时同样返回 0，与「未找到」无法区分。
 *       属代码现状，本批仅登记不改。
 */
__notrace int kallsyms_lookup_size_offset(uint64_t addr, uint64_t *symbolsize, uint64_t *offset)
{
    return !!kallsyms_get_symbol_pos(addr, symbolsize, offset);
}

/**
 * @brief 查符号并格式化为「name+offset/size」写入文本缓冲区
 *
 * @details 先把 address 加上 symbol_offset 再查符号（回溯场景传入 -1，
 *          相当于用 address - 1 查询），把符号名写入 buffer 后追加
 *          "+偏移/大小"；由于 kallsyms_lookup() 不会返回 NULL，正常路径下
 *          不会走到 "0x%lx" 的兜底分支。
 *
 * @param[out] buffer 输出文本缓冲区
 * @param[in] address 待查询的地址
 * @param[in] symbol_offset 查询前叠加到地址上的偏移量（0 表示不减，-1 表示减 1）
 *
 * @return 写入 buffer 的字符数
 */
static __notrace int __sprint_symbol(char *buffer, uint64_t address, int symbol_offset)
{
    const char *name;
    uint64_t    offset, size;
    int         len;

    address += symbol_offset;
    name = kallsyms_lookup(address, &size, &offset, buffer);

    if (!name) {
        return vmm_sprintf(buffer, "0x%lx", address);
    }

    if (name != buffer) {
        strcpy(buffer, name);
    }

    len = strlen(buffer);
    buffer += len;
    offset -= symbol_offset;

    len += vmm_sprintf(buffer, "+%#lx/%#lx", offset, size);

    return len;
}

/**
 * @brief 把符号名、偏移与大小格式化到文本缓冲区
 *
 * @details 以 symbol_offset = 0 转调 __sprint_symbol()，输出形如
 *          "函数名+0x4/0x40" 的字符串；未找到符号时退化为 "0x地址"。
 *
 * @param[out] buffer 输出文本缓冲区
 * @param[in] address 待查询的地址
 *
 * @return 写入 buffer 的字符数
 */
__notrace int kallsyms_sprint_symbol(char *buffer, uint64_t address)
{
    return __sprint_symbol(buffer, address, 0);
}

/**
 * @brief 回溯场景下查符号并格式化到文本缓冲区
 *
 * @details 与 kallsyms_sprint_symbol() 基本相同，但以 symbol_offset = -1
 *          转调 __sprint_symbol()，即用 address - 1 去查符号：当编译器对
 *          「noreturn」函数做尾调用优化时，栈上保存的返回地址可能指向调用者
 *          之外的位置，减 1 后再查可保证定位到真正的调用者。
 *
 * @param[out] buffer 输出文本缓冲区
 * @param[in] address 待查询的回溯地址
 *
 * @return 写入 buffer 的字符数
 */
__notrace int kallsyms_sprint_backtrace(char *buffer, uint64_t address)
{
    return __sprint_symbol(buffer, address, -1);
}

/**
 * @brief 只查询地址对应的符号名
 *
 * @details 先把 symname 首字节与末字节置 0，再定位符号下标并展开符号名，
 *          不计算符号大小与偏移。
 *
 * @param[in] addr 待查询的地址
 * @param[out] symname 输出符号名，长度应不小于 KSYM_NAME_LEN
 *
 * @return 恒为 0（不反映是否真的找到符号）
 */
__notrace int kallsyms_lookup_symbol_name(uint64_t addr, char *symname)
{
    uint64_t pos;
    symname[0]                 = '\0';
    symname[KSYM_NAME_LEN - 1] = '\0';

    pos                        = kallsyms_get_symbol_pos(addr, NULL, NULL);
    /* Grab name */
    kallsyms_expand_symbol(kallsyms_get_symbol_offset(pos), symname);
    return 0;
}

/**
 * @brief 同时查询地址对应符号的名字、大小与偏移
 *
 * @details 先把 name 首字节与末字节置 0，再通过 kallsyms_get_symbol_pos()
 *          得到符号下标、长度与偏移，并展开符号名写入 name。
 *
 * @param[in] addr 待查询的地址
 * @param[out] size 输出符号长度，可为 NULL
 * @param[out] offset 输出地址相对符号起始地址的偏移，可为 NULL
 * @param[out] name 输出符号名，长度应不小于 KSYM_NAME_LEN
 *
 * @return 恒为 0（不反映是否真的找到符号）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









__notrace int kallsyms_lookup_symbol_attrs(uint64_t addr, uint64_t *size, uint64_t *offset, char *name)
{
    uint64_t pos;
    name[0]                 = '\0';
    name[KSYM_NAME_LEN - 1] = '\0';

    pos                     = kallsyms_get_symbol_pos(addr, size, offset);
    /* Grab name */
    kallsyms_expand_symbol(kallsyms_get_symbol_offset(pos), name);
    return 0;
}
