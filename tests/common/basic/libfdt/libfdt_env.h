/**
 * @file tests/common/basic/libfdt/libfdt_env.h
 * @brief 中文简要说明
 */
/*
 * libfdt - Flat Device Tree manipulation (build/run environment adaptation)
 * Copyright (C) 2007 Gerald Van Baren, Custom IDEAS, vanbaren@cideas.com
 * Original version written by David Gibson, IBM Corporation.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * as published by the Free Software Foundation; either version 2.1 of
 * the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA
 */

/**
 * @file libfdt_env.h
 * @author Gerald Van Baren (Custom IDEAS) / David Gibson (IBM Corporation)
 * @brief 把上游 libfdt 适配到 basic 测试固件环境的运行期声明与符号改名表。
 *
 * @details libfdt 原本假定量到一个带 libc 的环境：字节序转换宏、`mem*`/`str*`
 * 系列函数以及 `printf` 家族都直接来自 libc。Xvisor 的客户机测试固件是裸机
 * 环境，没有 libc，因此本头文件做两件事：
 *  - 定义 FDT 大端字段与宿主机之间的转换宏，直接复用架构层的
 *    `be32_to_cpu()`/`cpu_to_be32()` 等；
 *  - 用一组 `#define` 把 `memcpy`、`strlen`、`snprintf` 等标准名重定向到
 *    固件自带实现（`basic_memcpy()`、`basic_strlen()`、`basic_snprintf()`），
 *    这样 `fdt.c`、`fdt_ro.c` 等上游源码可以原样编译。
 *
 * 另外声明全局 `working_fdt`：上游较老版本的 libfdt 用它作为“当前正在修改的
 * blob”指针，但本仓库收录的实现改为由调用方逐个传入 blob 地址，
 * 因而这条 `extern` 在本工程里既无定义也无引用。
 *
 * 本文件必须早于任何 libfdt 实现文件被包含，否则重定向不生效；同时它依赖
 * `arch_types.h` 提供定宽类型与各架构的字节序宏。
 *
 * @note 重定向是全局宏，任何包含本头后的代码里 `memcpy` 等名字都不再指向
 *    libc；这正是移植所需的效果，但也意味着本头不可用于主机侧构建。
 *    `working_fdt` 是无定义、无引用的遗留声明。属代码现状，本批仅登记不改。
 */

#ifndef _LIBFDT_ENV_H
#define _LIBFDT_ENV_H

#include <arch_types.h>
#include <basic_stdio.h>
#include <basic_string.h>

extern struct fdt_header *working_fdt; /**< 指向当前操作中的设备树 blob 首地址 */

/**
 * @name FDT 大端字段与宿主机字节序的转换宏
 *  @{
 */
#define fdt32_to_cpu(x) be32_to_cpu(x)   /**< 把 blob 里的 32 位大端字段读成主机值 */
#define cpu_to_fdt32(x) cpu_to_be32(x)   /**< 把主机 32 位值写成 blob 的大端字段 */
#define fdt64_to_cpu(x) be64_to_cpu(x)   /**< 把 blob 里的 64 位大端字段读成主机值 */
#define cpu_to_fdt64(x) cpu_to_be64(x)   /**< 把主机 64 位值写成 blob 的大端字段 */
/**@}*/

/**
 * @name 标准库符号到固件实现的改名表
 *
 * 上游 libfdt 源码里的这些调用被宏替换为 basic 固件自身的实现，
 * 从而在没有 libc 的裸机环境里完成链接；语义差异见各 `basic_*()` 的说明。
 *  @{
 */
#define memmove         basic_memmove    /**< 可能重叠区域的内存拷贝 */
#define memcpy          basic_memcpy
#define memcmp          basic_memcmp
#define memchr          basic_memchr
#define memset          basic_memset
#define strchr          basic_strchr
#define strcpy          basic_strcpy
#define strcmp          basic_strcmp
#define strlen          basic_strlen

#define printf          basic_printf     /**< 格式化输出到固件控制台 */
#define sprintf         basic_sprintf    /**< 格式化写入无长度上限的缓冲区 */
#define snprintf        basic_snprintf   /**< 格式化写入指定长度缓冲区 */
/**@}*/

#endif /* _LIBFDT_ENV_H */
