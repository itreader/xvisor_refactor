/**
 * @file tests/common/basic/libfdt/fdt_strerror.c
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
 * @file fdt_strerror.c
 * @author David Gibson (david@gibson.dropbear.id.au)
 * @brief libfdt 错误码转字符串
 *
 * @details 维护一张以负错误码绝对值为下标的静态表 `fdt_errtable`，
 *          由 `fdt_strerror()` 把 libfdt 返回的 `-FDT_ERR_*` 值还原成宏名文本；
 *          本文件是 libfdt 上游代码在 basic 测试固件中的副本。
 */
#include <libfdt/libfdt_env.h>

#include <libfdt/fdt.h>
#include <libfdt/libfdt.h>

#include "libfdt_internal.h"

/** @brief 错误码表项 */
struct fdt_errtabent {
    const char *str; /**< 错误码对应的宏名字符串，未登记时为 NULL */
};

/** @brief 以 C 指定初始化语法把错误码宏名登记到表中对应下标 */
#define FDT_ERRTABENT(val)                                                                                                                           \
    [(val)] = {                                                                                                                                      \
        .str = #val,                                                                                                                                 \
    }

/**
 * @brief 错误码到名称的静态查找表
 *
 * @details 用 `FDT_ERRTABENT()` 按错误码数值作下标指定初始化，
 *          未被选中的下标自动补零，因此表中的空洞对应 `str == NULL`。
 */
static struct fdt_errtabent fdt_errtable[] = {
    FDT_ERRTABENT(FDT_ERR_NOTFOUND),     FDT_ERRTABENT(FDT_ERR_EXISTS),    FDT_ERRTABENT(FDT_ERR_NOSPACE),

    FDT_ERRTABENT(FDT_ERR_BADOFFSET),    FDT_ERRTABENT(FDT_ERR_BADPATH),   FDT_ERRTABENT(FDT_ERR_BADSTATE),

    FDT_ERRTABENT(FDT_ERR_TRUNCATED),    FDT_ERRTABENT(FDT_ERR_BADMAGIC),  FDT_ERRTABENT(FDT_ERR_BADVERSION),
    FDT_ERRTABENT(FDT_ERR_BADSTRUCTURE), FDT_ERRTABENT(FDT_ERR_BADLAYOUT),
};
/** @brief 错误码表的项数，用于判断 `-errval` 是否落在表范围内 */
#define FDT_ERRTABSIZE (sizeof(fdt_errtable) / sizeof(fdt_errtable[0]))

/**
 * @brief 把 libfdt 的返回值转换为可读字符串
 *
 * @details `errval > 0` 表示 libfdt 成功时返回的偏移或长度，`errval == 0`
 *          表示无错误；负值取其相反数作为 `fdt_errtable` 的下标查表，
 *          落在表范围内且该下标已登记时返回宏名文本，否则返回未知错误提示。
 *
 * @param[in] errval libfdt 接口的返回值（偏移/长度、0 或 `-FDT_ERR_*`）
 * @return 指向静态字符串常量的指针，永远不会返回 NULL
 *
 * @note 表只登记了 11 个错误码，缺少 `FDT_ERR_BADPHANDLE`（6）与
 *       `FDT_ERR_INTERNAL`（13）：前者的下标为空，命中后 `str` 为 NULL；
 *       后者的绝对值不小于 `FDT_ERRTABSIZE`，直接越出查表范围。
 *       两种情况都只能得到 `<unknown error>`。属代码现状，本批仅登记不改。
 */
const char *fdt_strerror(int errval)
{
    if (errval > 0) {
        return "<valid offset/length>";
    } else if (errval == 0) {
        return "<no error>";
    } else if (errval > -FDT_ERRTABSIZE) {
        const char *s = fdt_errtable[-errval].str;

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (s) {
            return s;
        }
    }

    return "<unknown error>";
}
