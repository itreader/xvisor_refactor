/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_modules.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 可加载模块管理接口
 *
 * @details 模块以 ELF 可重定位目标文件形式加载，通过 .modtbl 节提供
 *          模块元信息、通过 .symtbl 节导出符号；同时支持将内建模块
 *          按初始化优先级注册到统一模块列表。
 */
#ifndef _VMM_MODULES_H__
#define _VMM_MODULES_H__

#include <libs/kallsyms.h>
#include <libs/list.h>
#include <vmm_compiler.h>
#include <vmm_types.h>

/** @brief 模块表项签名魔数 */
#define VMM_MODULE_SIGNATURE 0x564D4F44

/**
 * @brief 模块初始化回调类型
 *
 * 无参数；返回 VMM_OK 表示初始化成功，其它值为错误码。
 */
typedef int (*vmm_module_init_t)(void);

/** @brief 模块退出回调类型（无参数、无返回值） */
typedef void (*vmm_module_exit_t)(void);

/*
 * The following license idents are currently accepted as indicating free
 * software modules
 *
 *  "GPL"               [GNU Public License v2 or later]
 *  "GPL v2"            [GNU Public License v2]
 *  "GPL and additional rights" [GNU Public License v2 rights and more]
 *  "Dual BSD/GPL"          [GNU Public License v2
 *                   or BSD license choice]
 *  "Dual MIT/GPL"          [GNU Public License v2
 *                   or MIT license choice]
 *  "Dual MPL/GPL"          [GNU Public License v2
 *                   or Mozilla license choice]
 *
 * The following other idents are available
 *
 *  "Proprietary"           [Non free products]
 *
 * There are dual licensed components, but when running with Linux it is the
 * GPL that is relevant so this is a non issue. Similarly LGPL linked with GPL
 * is a GPL combined work.
 *
 * This exists for several reasons
 * 1.   So modinfo can show license info for users wanting to vet their setup
 *  is free
 * 2.   So the community can ignore bug reports including proprietary modules
 * 3.   So vendors can do likewise based on their own policies
 */

#include <vmm_limits.h>

/**
 * @brief 可加载模块
 *
 * 保存模块元信息、初始化/退出回调和模块列表节点。
 */
struct vmm_module {
    uint32_t          signature;                       /**< 模块签名，必须为 VMM_MODULE_SIGNATURE */
    char              name[VMM_FIELD_NAME_SIZE];       /**< 模块名称 */
    char              desc[VMM_FIELD_DESC_SIZE];       /**< 模块描述 */
    char              author[VMM_FIELD_AUTHOR_SIZE];   /**< 模块作者 */
    char              license[VMM_FIELD_LICENSE_SIZE]; /**< 许可证标识 */
    uint32_t          ipriority;                       /**< 初始化优先级，数值越小越早初始化 */
    vmm_module_init_t init;                            /**< 初始化回调，可为 NULL */
    vmm_module_exit_t exit;                            /**< 退出回调，可为 NULL */
    double_list_t     head;                            /**< 模块列表节点 */
};

typedef struct vmm_module vmm_module_t;

/**
 * @brief 导出符号的许可/使用类别
 */
enum vmm_symbol_types {
    VMM_SYMBOL_ANY        = 0, /**< 普通导出符号 */
    VMM_SYMBOL_GPL        = 1, /**< GPL 类别符号（内建 kallsyms 符号也标记为此类） */
    VMM_SYMBOL_GPL_FUTURE = 2, /**< 未来 GPL 类别符号 */
    VMM_SYMBOL_UNUSED     = 3, /**< 未使用类别符号的占位值 */
    VMM_SYMBOL_UNUSED_GPL = 4, /**< 未使用的 GPL 类别符号占位值 */
};

/**
 * @brief 模块导出符号
 *
 * 保存符号名称、地址和类别。
 */
struct vmm_symbol {
    char           name[KSYM_NAME_LEN]; /**< 符号名称 */
    virtual_addr_t addr;                /**< 符号虚拟地址 */
    uint32_t       type;                /**< 符号类别，取 enum vmm_symbol_types 的值 */
};

/** @brief 将宏参数转换为字符串字面量 */
#define EXPAND(VAR)         #VAR

/** @brief 将两个记号直接拼接为一个记号（参数不预先展开） */
#define MACRO_CONCAT(X, Y)  X##Y

/** @brief 先展开参数再拼接记号，用于构造唯一变量名 */
#define MACRO_CONCAT2(X, Y) MACRO_CONCAT(X, Y)

#ifdef __VMM_MODULES__

/**
 * @brief 声明一个模块表项（以可加载模块方式编译时）
 *
 * 在 __modtbl 节中定义 vmm_module_t 变量，填入签名、名称、描述、
 * 作者、许可证和初始化优先级等信息，并初始化模块列表节点。
 */
#define __VMM_DECLARE_MODULE(_var, _name, _desc, _author, _license, _ipriority, _init, _exit)                                                        \
    __modtbl vmm_module_t _var = {                                                                                                                   \
        .signature = VMM_MODULE_SIGNATURE,                                                                                                           \
        .name      = stringify(_name),                                                                                                               \
        .desc      = _desc,                                                                                                                          \
        .author    = _author,                                                                                                                        \
        .license   = _license,                                                                                                                       \
        .ipriority = _ipriority,                                                                                                                     \
        .init      = _init,                                                                                                                          \
        .exit      = _exit,                                                                                                                          \
        .head      = LIST_HEAD_INIT(_var.head),                                                                                                      \
    }

/**
 * @brief 导出符号表项（以可加载模块方式编译时）
 *
 * 在 __symtbl 节中定义 vmm_symbol 变量，记录符号名称、地址和类别。
 */
#define __VMM_ERR_XPORT_SYMBOL(sym, _type)                                                                                                           \
    __symtbl struct vmm_symbol __exported_##sym = {                                                                                                  \
        .name = #sym,                                                                                                                                \
        .addr = (virtual_addr_t) & sym,                                                                                                              \
        .type = (_type),                                                                                                                             \
    }

#else

/**
 * @brief 声明一个模块表项（作为内建模块编译时）
 *
 * 与可加载模块方式类似，但许可证固定为 "GPL"，且模块元信息由
 * 内建模块表扫描使用。
 */
#define __VMM_DECLARE_MODULE(_var, _name, _desc, _author, _license, _ipriority, _init, _exit)                                                        \
    __modtbl vmm_module_t _var = {                                                                                                                   \
        .signature = VMM_MODULE_SIGNATURE,                                                                                                           \
        .name      = stringify(_name),                                                                                                               \
        .desc      = _desc,                                                                                                                          \
        .author    = _author,                                                                                                                        \
        .license   = "GPL",                                                                                                                          \
        .ipriority = _ipriority,                                                                                                                     \
        .init      = _init,                                                                                                                          \
        .exit      = _exit,                                                                                                                          \
        .head      = LIST_HEAD_INIT(_var.head),                                                                                                      \
    }

/**
 * @brief 导出符号表项（作为内建模块编译时）
 *
 * 内建模块的符号已存在于内核符号表中，无需额外的符号表项，
 * 因此该宏展开为空。
 */
#define __VMM_ERR_XPORT_SYMBOL(sym, _type)

#endif

/** @brief 由模块名和当前行号构造唯一的模块表项变量名 */
#define MODTBL_VAR(NAME) MACRO_CONCAT2(MACRO_CONCAT(__modtable__, NAME), __LINE__)

/**
 * @brief 以 VMM_MODNAME 作为模块名声明模块
 *
 * 参数依次为描述、作者、许可证、初始化优先级、初始化回调和退出回调。
 */
#define VMM_DECLARE_MODULE(_desc, _author, _license, _ipriority, _init, _exit)                                                                       \
    __VMM_DECLARE_MODULE(MODTBL_VAR(VMM_MODNAME), VMM_MODNAME, _desc, _author, _license, _ipriority, _init, _exit)

/** @brief 以指定名称声明模块，其余参数与 VMM_DECLARE_MODULE 相同 */
#define VMM_DECLARE_MODULE2(_name, _desc, _author, _license, _ipriority, _init, _exit)                                                               \
    __VMM_DECLARE_MODULE(MODTBL_VAR(_name), _name, _desc, _author, _license, _ipriority, _init, _exit)

/** @name 符号导出宏
 *  仅在以可加载模块方式编译时生成导出表项，作为内建模块时展开为空。
 *  @{ */

/** @brief 导出普通符号 */
#define VMM_ERR_XPORT_SYMBOL(sym)            __VMM_ERR_XPORT_SYMBOL(sym, VMM_SYMBOL_ANY)

/** @brief 导出 GPL 类别符号 */
#define VMM_ERR_XPORT_SYMBOL_GPL(sym)        __VMM_ERR_XPORT_SYMBOL(sym, VMM_SYMBOL_GPL)

/** @brief 导出未来 GPL 类别符号 */
#define VMM_ERR_XPORT_SYMBOL_GPL_FUTURE(sym) __VMM_ERR_XPORT_SYMBOL(sym, VMM_SYMBOL_GPL_FUTURE)

/** @brief 导出未使用类别符号 */
#define VMM_ERR_XPORT_SYMBOL_UNUSED(sym)     __VMM_ERR_XPORT_SYMBOL(sym, VMM_SYMBOL_UNUSED)

/** @brief 导出未使用的 GPL 类别符号 */
#define VMM_ERR_XPORT_SYMBOL_UNUSED_GPL(sym) __VMM_ERR_XPORT_SYMBOL(sym, VMM_SYMBOL_UNUSED_GPL)

/** @} */

/**
 * @brief 查找符号地址
 *
 * 先查询内核符号表，未命中时再遍历已加载模块的导出符号；命中
 * 内核符号表时符号类别固定为 VMM_SYMBOL_GPL。
 *
 * @param symname 符号名称
 * @param sym 输出符号信息
 * @return VMM_OK 表示找到；VMM_ERR_FAIL 表示参数无效或未找到；
 *         符号名称过长时返回 VMM_ERR_OVERFLOW
 */
int vmm_modules_find_symbol(const char *symname, struct vmm_symbol *sym);

/**
 * @brief 判断模块是否为内建模块
 *
 * 模块签名必须为 VMM_MODULE_SIGNATURE 且内建标志已置位。
 *
 * @param mod 模块指针
 * @return 是内建模块返回 TRUE，否则返回 FALSE（包括 mod 为 NULL）
 */
bool vmm_modules_isbuiltin(vmm_module_t *mod);

/**
 * @brief 加载模块
 *
 * 校验 ELF 头后依次加载 .modtbl、.symtbl 和所有可分配节，解析符号、
 * 应用重定位，并在模块提供 init 回调时调用它，最后将模块加入模块列表。
 *
 * @param load_addr 模块 ELF 镜像的起始虚拟地址
 * @param load_size 模块 ELF 镜像的大小（字节）
 * @return VMM_OK 表示加载成功，其它负值表示错误；未配置 CONFIG_MODULES
 *         时返回 VMM_ERR_NOTAVAIL
 */
int vmm_modules_load(virtual_addr_t load_addr, virtual_size_t load_size);

/**
 * @brief 卸载模块
 *
 * 拒绝卸载内建模块或签名不匹配的模块；卸载时调用 exit 回调并释放
 * 模块占用的页和描述结构。
 *
 * @param mod 模块指针
 * @return VMM_OK 表示卸载成功；mod 为空、签名不匹配或为内建模块时
 *         返回 VMM_ERR_FAIL；未配置 CONFIG_MODULES 时返回
 *         VMM_ERR_NOTAVAIL
 */
int vmm_modules_unload(vmm_module_t *mod);

/**
 * @brief 按索引获取模块
 * @param index 模块索引，从 0 开始
 * @return 对应模块指针；索引越界时返回 NULL
 */
vmm_module_t *vmm_modules_getmodule(uint32_t index);

/**
 * @brief 获取已注册模块数量
 * @return 模块数量
 */
uint32_t vmm_modules_count(void);

/**
 * @brief 初始化模块子系统
 *
 * 扫描内建模块表，按初始化优先级升序（数值小者先初始化）依次调用
 * 各模块的 init 回调并注册模块；单个模块初始化失败只打印错误，
 * 不影响整体返回值。
 *
 * @return VMM_OK
 */
int vmm_modules_init(void);

#endif
