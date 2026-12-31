/**
 * @file tools/openconf/openconf.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file openconf.h
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 配置器总头文件：NLS 接口、直接链接/函数指针切换、语法标志与符号值内联访问器
 *
 * @details conf/mconf/gconf 等各前端与实现模块统一包含本头：
 *          - NLS：未定义 `OPENCONF_NO_NLS` 时使用 libintl 的 gettext 族，
 *            否则退化为恒等返回的空桩；`_()` 为运行时翻译宏，`N_()` 仅
 *            标记静态表中的待翻译串；
 *          - 依赖注入：定义 `OPENCONF_DIRECT_LINK` 时 `P()` 宏把
 *            openconf_proto.h 的每项展开为 extern 直接链接声明，否则展开为
 *            `openconf_defs.h` 中的函数指针，由 openconf_load.c 运行时
 *            dlsym 绑定 libopenconf.so；
 *          - 语法层常量：词法标志 `TF_` 前缀宏、option 令牌 `T_OPT_` 前缀
 *            宏、批量赋值模式 `enum conf_def_mode` 与关键字表项
 *            `struct kconf_id`（供 zconf.gperf 生成的哈希表使用）；
 *          - `struct symbol` 当前计算值的内联访问器：三态取值、choice
 *            选点与 `SYMBOL_` 前缀各标志位的便捷判定。
 *          本文件是构建期主机侧头文件，不参与 hypervisor 运行期。
 *
 * @note 文件尾 `#endif` 的行尾注释仍写作旧宏名 LKC_H，与实际包含宏
 *       OPENCONF_H 不一致。属代码现状，本批仅登记不改。
 */

#ifndef OPENCONF_H
#define OPENCONF_H

#include "expr.h"
#include "openconf_const.h"

#ifndef OPENCONF_NO_NLS
#include <libintl.h>
#else
/**
 * @brief `OPENCONF_NO_NLS` 构建下 gettext 的桩实现：不做翻译原样返回
 *
 * @param[in] txt 待翻译字符串
 * @return 未经翻译的 `txt` 本身
 */
static inline const char *gettext(const char *txt)
{
    return txt;
}

/** @brief `OPENCONF_NO_NLS` 构建下 textdomain 的空桩 */
static inline void textdomain(const char *domainname) {}

/** @brief `OPENCONF_NO_NLS` 构建下 bindtextdomain 的空桩 */
static inline void bindtextdomain(const char *name, const char *dir) {}
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef OPENCONF_DIRECT_LINK
#define P(name, type, arg) extern type name arg /**< 直接链接形态：`P(符号名, 返回类型, 参数表)` 展开为 extern 函数声明 */
#else
#include "openconf_defs.h"
#define P(name, type, arg) extern type(*name##_p) arg /**< 函数指针形态：展开为 `openconf_defs.h` 定义的指针，运行时由 openconf_load.c 用 dlsym 绑定 libopenconf.so */
#endif
#include "openconf_proto.h"
#undef P

#define _(text)    gettext(text) /**< 运行时翻译：转调 gettext（无 NLS 时为恒等桩） */
#define N_(text)   (text) /**< 仅把字符串标记进词条抽取范围，不做翻译，用于静态初始化表 */

/** @name 关键字表项的词法标志（`struct kconf_id` 的 `flags` 字段）
 * @{
 */
#define TF_COMMAND 0x0001 /**< 命令关键字：menu/config/source/help 等 */
#define TF_PARAM   0x0002 /**< 参数关键字：if/on 等子句起始词 */
#define TF_OPTION  0x0004 /**< option 子句令牌：modules_x/defconfig_list/env 等 */
/**@}*/

/** @brief 无值布尔/三态符号的批量赋值模式（`conf_set_all_new_symbols()` 入参） */
enum conf_def_mode {
    def_default, /**< 不批量赋值，由 default 属性链在求值时给出 */
    def_yes,     /**< 一律置 yes（对应 `-y`/allyesconfig） */
    def_mod,     /**< 一律置 mod（对应 `-m`/allmodconfig） */
    def_no,      /**< 一律置 no（对应 `-n`/allnoconfig） */
    def_random   /**< 随机三态并在 choice 中随机选点（对应 `-r`/randconfig） */
};

/** @name `menu_add_option()` 认可的 option 令牌
 * @{
 */
#define T_OPT_MODULES        1 /**< option modules_符号名：指定 MODULES 符号 */
#define T_OPT_DEFCONFIG_LIST 2 /**< option defconfig_list：defconfig 回退文件清单 */
#define T_OPT_ENV            3 /**< option env_变量名：符号与环境变量绑定 */
/**@}*/

/** @brief 配置语法关键字表项，zconf.gperf 生成的哈希表按此布局 */
struct kconf_id {
    int              name;  /**< 关键字在 `kconf_id_strings` 字符串池中的字节偏移，负值表示空槽 */
    int              token; /**< 词法返回的 yacc 令牌（`T_MENU`/`T_TYPE` 等） */
    uint32_t         flags; /**< 词法标志，取 `TF_COMMAND`/`TF_PARAM`/`TF_OPTION` 的按位或 */
    enum symbol_type stype; /**< 关联的符号类型，仅类型关键字（bool/hex 等）有效 */
};

int  zconfparse(void);
void zconfdump(FILE *out);

extern int zconfdebug;
void       zconf_starthelp(void);
FILE      *zconf_fopen(const char *name);
void       zconf_initscan(const char *name);
void       zconf_nextfile(const char *name);
int        zconf_lineno(void);
char      *zconf_curname(void);

/* confdata.c */
/** @brief 取用户配置文件（.config）路径；详见 confdata.c 中的定义 */
const char *conf_get_configname(void);
/** @brief 求默认 defconfig 路径（展开 `$ARCH` 并结合源码树环境变量）；详见 confdata.c */
char       *conf_get_default_confname(void);
/** @brief 设置全局配置变更计数并在翻转时触发回调；详见 confdata.c */
void        sym_set_change_count(int count);
/** @brief 累加全局配置变更计数；详见 confdata.c */
void        sym_add_change_count(int count);
/** @brief 按模式批量给无值布尔/三态符号填入用户默认值；详见 confdata.c */
void        conf_set_all_new_symbols(enum conf_def_mode mode);

/* openconf_load.c */
/** @brief dlopen libopenconf.so 并绑定全部 `P()` 函数指针；详见 openconf_load.c */
void openconf_load(void);

/* menu.c */
void             menu_init(void);
void             menu_warn(struct menu *menu, const char *fmt, ...);
struct menu     *menu_add_menu(void);
void             menu_end_menu(void);
void             menu_add_entry(struct symbol *sym);
void             menu_end_entry(void);
void             menu_add_dep(struct expr *dep);
struct property *menu_add_prop(enum prop_type type, char *prompt, struct expr *expr, struct expr *dep);
struct property *menu_add_prompt(enum prop_type type, char *prompt, struct expr *dep);
void             menu_add_expr(enum prop_type type, struct expr *expr, struct expr *dep);
void             menu_add_symbol(enum prop_type type, struct symbol *sym, struct expr *dep);
void             menu_add_option(int token, char *arg);
void             menu_finalize(struct menu *parent);
void             menu_set_type(int type);

/* util.c */
struct file *file_lookup(const char *name);
int          file_write_dep(const char *name);

/** @brief 动态增长字符串：容量不足时由追加/格式化函数就地 realloc 扩容 */
struct gstr {
    size_t len; /**< 当前缓冲区容量（字节，`str_new()` 初始为 64） */
    char  *s;   /**< 内容缓冲，始终以 '\0' 结尾，所有权归结构本身 */
};
struct gstr str_new(void);
struct gstr str_assign(const char *s);
void        str_free(struct gstr *gs);
void        str_append(struct gstr *gs, const char *s);
void        str_printf(struct gstr *gs, const char *fmt, ...);
const char *str_get(struct gstr *gs);

/* symbol.c */
extern struct expr *sym_env_list;

void             sym_init(void);
void             sym_clear_all_valid(void);
void             sym_set_all_changed(void);
void             sym_set_changed(struct symbol *sym);
struct symbol   *sym_check_deps(struct symbol *sym);
struct property *prop_alloc(enum prop_type type, struct symbol *sym);
struct symbol   *prop_get_symbol(struct property *prop);
struct property *sym_get_env_prop(struct symbol *sym);

/**
 * @brief 读取符号当前的三态计算值
 *
 * @param[in] sym 布尔/三态符号
 * @return `sym->curr.tri`，取值 `no`/`mod`/`yes`
 */
static inline tristate sym_get_tristate_value(struct symbol *sym)
{
    return sym->curr.tri;
}

/**
 * @brief 读取 choice 容器当前选中的候选符号
 *
 * @param[in] sym choice 容器符号（`sym_is_choice()` 为真）
 * @return 候选符号指针（存于 `curr.val`，由 `void *` 还原），无选中项时可能为 NULL
 */
static inline struct symbol *sym_get_choice_value(struct symbol *sym)
{
    return (struct symbol *)sym->curr.val;
}

/**
 * @brief 把 choice 的指定候选置为 yes，使其成为被选中项
 *
 * @param[in] ch choice 容器符号，当前未使用
 * @param[in] chval 要选中的候选符号
 * @return 透传 `sym_set_tristate_value(chval, yes)` 的成败
 */
static inline bool sym_set_choice_value(struct symbol *ch, struct symbol *chval)
{
    return sym_set_tristate_value(chval, yes);
}

/**
 * @brief 判断符号是否为 choice 容器（置有 `SYMBOL_CHOICE` 位）
 *
 * @param[in] sym 目标符号
 * @return 是 choice 容器返回 true
 */
static inline bool sym_is_choice(struct symbol *sym)
{
    return sym->flags & SYMBOL_CHOICE ? true : false;
}

/**
 * @brief 判断符号是否为某 choice 的候选值（置有 `SYMBOL_CHOICEVAL` 位）
 *
 * @param[in] sym 目标符号
 * @return 是 choice 候选返回 true
 */
static inline bool sym_is_choice_value(struct symbol *sym)
{
    return sym->flags & SYMBOL_CHOICEVAL ? true : false;
}

/**
 * @brief 判断符号是否为 optional（置有 `SYMBOL_OPTIONAL` 位，依赖不满足时仍可为 y/m）
 *
 * @param[in] sym 目标符号
 * @return 带 optional 标志返回 true
 */
static inline bool sym_is_optional(struct symbol *sym)
{
    return sym->flags & SYMBOL_OPTIONAL ? true : false;
}

/**
 * @brief 判断符号是否已有用户值（置有 `SYMBOL_DEF_USER` 位，即不属于 NEW）
 *
 * @param[in] sym 目标符号
 * @return 已有 .config 保存值返回 true
 */
static inline bool sym_has_value(struct symbol *sym)
{
    return sym->flags & SYMBOL_DEF_USER ? true : false;
}

#ifdef __cplusplus
}
#endif

#endif /* LKC_H */
