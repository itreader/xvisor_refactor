/**
 * @file tools/openconf/confdata.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file confdata.c
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 配置数据的读入与写回：.config、defconfig 与构建期 autoconf 的生成
 *
 * @details 本文件是配置树（符号/菜单，见 symbol.c、menu.c）与磁盘文件之间的
 *          序列化层，围绕符号的两个用户/自动取值槽 `S_DEF_USER`（.config）、
 *          `S_DEF_AUTO`（auto.conf）工作：
 *          - 读取：`conf_read_simple()` 按行解析 "`NAME=value`" 与
 *            "`# NAME is not set`" 两类语句装入指定槽位（并做 `$符号` 展开、
 *            choice 状态汇总与告警计数），`conf_read()` 在其上叠加用户值的
 *            有效性/取值范围校验并统计未保存项；
 *          - 写出：`conf_write()` 以临时文件加 rename 的原子方式输出完整
 *            .config（旧文件备份为 `.old`），`conf_write_defconfig()` 仅输出
 *            与默认值不同的最小 defconfig；
 *          - 构建期同步：`conf_write_autoconf()` 生成 `<tmpdir>` 下的
 *            autoconf（openconf.conf）、autoheader（openconf.h）以及
 *            `conf_split_config()` 产出的逐符号拆分头文件占位，
 *            .h 中 "`#define NAME 1`"、"`#define NAME_MODULE 1`"、字符串与
 *            数值直接展开为宏。
 *          路径均可由 `OPENCONF_*` 环境变量覆盖（见 openconf_const.h）。
 *          本文件是构建期主机侧代码，不参与 hypervisor 运行期。
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

static void conf_warning(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static const char *conf_filename; /**< 当前正在解析的配置文件名，供告警定位 */
static int         conf_lineno, conf_warnings, conf_unsaved; /**< 分别为当前行号、本轮解析告警数、读入后无法沿用的未保存符号数 */

const char conf_defname[] = "extra/Configs/defconfigs/$ARCH"; /**< 默认 defconfig 的相对路径模板，`$ARCH` 由符号值展开 */

/**
 * @brief 输出一条带 "`文件:行号:warning:`" 前缀的解析警告并累计 `conf_warnings`
 *
 * @details 供 `conf_read_simple()` 解析 .config 片段出错时调用，文件名与行号
 *          取自其维护的模块全局状态；警告写往 stderr。
 *
 * @param[in] fmt `printf` 风格格式串（声明带 `format(printf, 1, 2)` 属性）
 * @param[in] ... 与 `fmt` 匹配的可变参数
 */
static void conf_warning(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d:warning: ", conf_filename, conf_lineno);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    conf_warnings++;
}

/**
 * @brief 返回用户配置文件（.config）的路径名
 *
 * @details 优先取环境变量 `OPENCONF_CONFIG`，未设置时回退默认值
 *          `OPENCONF_CONFIG_DEFAULT`（".config"）。
 *
 * @return 配置文件名，指向环境变量存储或字符串字面量，调用者不得释放
 */
const char *conf_get_configname(void)
{
    char *name = getenv(OPENCONF_CONFIG_ENVNAME);

    return name ? name : OPENCONF_CONFIG_DEFAULT;
}

/**
 * @brief 展开字符串中的 "`$符号名`" 引用，替换为该符号的当前字符串值
 *
 * @details 逐个查找 '$'：'$' 与其后的标识符字符（`isalnum` 或下划线）构成
 *          符号名，经 `sym_lookup()`/`sym_calc_value()` 求值后把
 *          `sym_get_string_value()` 拼接进结果，其余原文照抄。典型用途是把
 *          "extra/Configs/defconfigs/$ARCH" 展开为具体架构的默认配置路径。
 *
 * @param[in] in 待展开的原始字符串，不可为 NULL（直接 `strchr`）
 * @return 指向静态缓冲区 `res_value` 的展开结果；不含 '$' 时即原文拷贝
 *
 * @note 返回值为 static 存储期缓冲区，非可重入，连续两次调用会覆盖前次
 *       结果；符号名拷入局部 `name[SYMBOL_MAXLENGTH]` 时不检查长度，超长
 *       '$' 变量名会溢出栈缓冲；'$' 后不跟标识符字符时该 '$' 被静默吞掉。
 *       属代码现状，本批仅登记不改。
 */
static char *conf_expand_value(const char *in)
{
    struct symbol *sym;
    const char    *src;
    static char    res_value[SYMBOL_MAXLENGTH];
    char          *dst, name[SYMBOL_MAXLENGTH];

    res_value[0] = 0;
    dst          = name;

    while ((src = strchr(in, '$'))) {
        strncat(res_value, in, src - in);
        src++;
        dst = name;

        while (isalnum(*src) || *src == '_') {
            *dst++ = *src++;
        }

        *dst = 0;
        sym  = sym_lookup(name, 0);
        sym_calc_value(sym);
        strcat(res_value, sym_get_string_value(sym));
        in = src;
    }

    strcat(res_value, in);

    return res_value;
}

/**
 * @brief 求默认（出厂）defconfig 的路径，优先使用源码树前缀的绝对路径
 *
 * @details 先 `conf_expand_value()` 展开 `conf_defname`（含 `$ARCH`），再结合
 *          环境变量 `OPENCONF_SRCTREE` 拼出 "`src树/展开名`"，用 `stat()`
 *          探测其存在则返回绝对路径，否则返回展开后的相对名（此时并不检查
 *          文件是否存在）。
 *
 * @return 指向 static 缓冲区 `fullname` 或 `conf_expand_value()` 静态结果的
 *         路径字符串，调用者应尽快拷贝
 *
 * @note 两条返回路径都是静态存储期缓冲区，多次调用互相覆盖。
 *       属代码现状，本批仅登记不改。
 */
char *conf_get_default_confname(void)
{
    struct stat buf;
    static char fullname[PATH_MAX + 1];
    char       *env, *name;

    name = conf_expand_value(conf_defname);
    env  = getenv(OPENCONF_SRCTREE_ENVNAME);

    if (env && (snprintf(fullname, sizeof(fullname), "%s/%s", env, name) < sizeof(fullname))) {
        if (!stat(fullname, &buf)) {
            return fullname;
        }
    }

    return name;
}

/**
 * @brief 把一行 "`NAME=value`" 的值按符号类型写入 `sym->def[def]` 槽位并置上 `def_flags`
 *
 * @details `S_TRISTATE` 接受 'm'，fall through 后 `S_BOOLEAN` 接受 'y'/'n'，
 *          都不匹配则告警；`S_OTHER`（defconfig 中新建、类型未知的符号）若值
 *          不以引号开头，就把类型改写为 `S_STRING` 再走 done 标签；
 *          `S_STRING` 要求值以引号起始，并手工剥去 "`\\`" 转义还原闭合引号；
 *          `S_INT`/`S_HEX`/`S_STRING` 在 done 标签统一经 `sym_string_valid()`
 *          校验后 `strdup()` 存入。
 *
 * @param[in,out] sym 目标符号，类型可能被 `S_OTHER` 分支就地改写
 * @param[in] def 取值槽位索引（`S_DEF_USER` 或 `S_DEF_AUTO`）
 * @param[in] def_flags 对应槽位的 `SYMBOL_DEF_` 位掩码，写入成功时或进 `sym->flags`
 * @param[in] p 等号后的值串，已就地去掉行尾换行符
 * @return 写入成功（或布尔/三态非法值仅告警）返回 0；字符串未闭合或值非法返回 1
 *
 * @note `S_STRING` 的值不以引号开头时直接 break 返回 0：不告警也不写入，
 *       该行被静默丢弃；`strdup()` 返回值未判空。
 *       属代码现状，本批仅登记不改。
 */
static int conf_set_sym_val(struct symbol *sym, int def, int def_flags, char *p)
{
    char *p2;

    switch (sym->type) {
        case S_TRISTATE:
            if (p[0] == 'm') {
                sym->def[def].tri = mod;
                sym->flags |= def_flags;
                break;
            }

        case S_BOOLEAN:
            if (p[0] == 'y') {
                sym->def[def].tri = yes;
                sym->flags |= def_flags;
                break;
            }

            if (p[0] == 'n') {
                sym->def[def].tri = no;
                sym->flags |= def_flags;
                break;
            }

            conf_warning("symbol value '%s' invalid for %s", p, sym->name);
            break;

        case S_OTHER:
            if (*p != '"') {
                for (p2 = p; *p2 && !isspace(*p2); p2++) {
                }

                sym->type = S_STRING;
                goto done;
            }

        case S_STRING:
            if (*p++ != '"') {
                break;
            }

            for (p2 = p; (p2 = strpbrk(p2, "\"\\")); p2++) {
                if (*p2 == '"') {
                    *p2 = 0;
                    break;
                }

                memmove(p2, p2 + 1, strlen(p2));
            }

            if (!p2) {
                conf_warning("invalid string found");
                return 1;
            }

        case S_INT:
        case S_HEX:
        done:
            if (sym_string_valid(sym, p)) {
                sym->def[def].val = strdup(p);
                sym->flags |= def_flags;
            } else {
                conf_warning("symbol value '%s' invalid for %s", p, sym->name);
                return 1;
            }

            break;

        default:;
    }

    return 0;
}

/**
 * @brief 读取一个配置文件（.config/defconfig/auto.conf），把各行装入指定取值槽位
 *
 * @details 文件定位：`name` 为 NULL 时先尝试 `conf_get_configname()` 的
 *          .config；打不开则沿 `sym_defconfig_list` 的 default 属性逐个
 *          `$` 展开候选路径，命中即打印 "# using defaults found in ..."。
 *          装载前 `for_all_symbols()` 清空目标槽位旧值（释放字符串）并打上
 *          `SYMBOL_CHANGED`/清 `SYMBOL_VALID`，choice 符号直接视为已有值。
 *          逐行解析三类语句：
 *          - "# NAME is not set"：仅布尔/三态记为 no；
 *          - 大写字母开头的 "NAME=value"：拆分后交 `conf_set_sym_val()`；
 *          - 空行跳过，其余告警 "unexpected data"。
 *          `S_DEF_USER` 槽位下未注册符号只使 change count 加 1 并放弃该行；
 *          非用户槽位则 `sym_lookup()` 隐式建符号（值行的未知类型猜成
 *          `S_OTHER`，注释行猜成 `S_BOOLEAN`）。每行装载后若符号是 choice
 *          候选，再把其 yes/mod 状态汇总进 choice 容器（`EXPR_OR`），冲突
 *          告警。结束时若有 `modules_sym` 重算其值。
 *
 * @param[in] name 配置文件路径；NULL 表示走 ".config → defconfig 列表" 回退链
 * @param[in] def 目标取值槽位（`S_DEF_USER` 或 `S_DEF_AUTO`）
 * @return 成功读取并解析返回 0；找不到任何可打开的文件返回 1
 *
 * @note 行缓冲固定 1024 字节，超长行会被 `fgets` 拆成两段解析并对残段
 *       告警；非用户槽位读入的符号不与语法文件比对，.config 中的拼写
 *       错误会凭空创建类型被猜测的符号。属代码现状，本批仅登记不改。
 */
int conf_read_simple(const char *name, int def)
{
    FILE          *in = NULL;
    char           line[1024];
    char          *p, *p2;
    struct symbol *sym;
    int            i, def_flags;

    if (name) {
        in = zconf_fopen(name);
    } else {
        struct property *prop;

        name = conf_get_configname();
        in   = zconf_fopen(name);

        if (in) {
            goto load;
        }

        sym_add_change_count(1);

        if (!sym_defconfig_list) {
            return 1;
        }

        for_all_defaults(sym_defconfig_list, prop)
        {
            if (expr_calc_value(prop->visible.expr) == no || prop->expr->type != E_SYMBOL) {
                continue;
            }

            name = conf_expand_value(prop->expr->left.sym->name);
            in   = zconf_fopen(name);

            if (in) {
                printf(
                    _("#\n"
                      "# using defaults found in %s\n"
                      "#\n"),
                    name);
                goto load;
            }
        }
    }

    if (!in) {
        return 1;
    }

load:
    conf_filename = name;
    conf_lineno   = 0;
    conf_warnings = 0;
    conf_unsaved  = 0;

    def_flags     = SYMBOL_DEF << def;
    for_all_symbols(i, sym)
    {
        sym->flags |= SYMBOL_CHANGED;
        sym->flags &= ~(def_flags | SYMBOL_VALID);

        if (sym_is_choice(sym)) {
            sym->flags |= def_flags;
        }

        switch (sym->type) {
            case S_INT:
            case S_HEX:
            case S_STRING:
                if (sym->def[def].val) {
                    free(sym->def[def].val);
                }

            default:
                sym->def[def].val = NULL;
                sym->def[def].tri = no;
        }
    }

    while (fgets(line, sizeof(line), in)) {
        conf_lineno++;
        sym = NULL;

        switch (line[0]) {
            case '#':
                if (line[1] != ' ') {
                    continue;
                }

                p = strchr(line + 2, ' ');

                if (!p) {
                    continue;
                }

                *p++ = 0;

                if (strncmp(p, "is not set", 10)) {
                    continue;
                }

                if (def == S_DEF_USER) {
                    sym = sym_find(line + 2);

                    if (!sym) {
                        sym_add_change_count(1);
                        break;
                    }
                } else {
                    sym = sym_lookup(line + 2, 0);

                    if (sym->type == S_UNKNOWN) {
                        sym->type = S_BOOLEAN;
                    }
                }

                if (sym->flags & def_flags) {
                    conf_warning("override: reassigning to symbol %s", sym->name);
                }

                switch (sym->type) {
                    case S_BOOLEAN:
                    case S_TRISTATE:
                        sym->def[def].tri = no;
                        sym->flags |= def_flags;
                        break;

                    default:;
                }

                break;

            case 'A':
            case 'B':
            case 'C':
            case 'D':
            case 'E':
            case 'F':
            case 'G':
            case 'H':
            case 'I':
            case 'J':
            case 'K':
            case 'L':
            case 'M':
            case 'N':
            case 'O':
            case 'P':
            case 'Q':
            case 'R':
            case 'S':
            case 'T':
            case 'U':
            case 'V':
            case 'W':
            case 'X':
            case 'Y':
            case 'Z':
                p = strchr(line, '=');

                if (!p) {
                    conf_warning("unexpected data '%s'", line);
                    continue;
                }

                *p++ = 0;
                p2   = strchr(p, '\n');

                if (p2) {
                    *p2-- = 0;

                    if (*p2 == '\r') {
                        *p2 = 0;
                    }
                }

                if (def == S_DEF_USER) {
                    sym = sym_find(line);

                    if (!sym) {
                        sym_add_change_count(1);
                        break;
                    }
                } else {
                    sym = sym_lookup(line, 0);

                    if (sym->type == S_UNKNOWN) {
                        sym->type = S_OTHER;
                    }
                }

                if (sym->flags & def_flags) {
                    conf_warning("override: reassigning to symbol %s", sym->name);
                }

                if (conf_set_sym_val(sym, def, def_flags, p)) {
                    continue;
                }

                break;

            case '\r':
            case '\n':
                break;

            default:
                conf_warning("unexpected data");
                continue;
        }

        if (sym && sym_is_choice_value(sym)) {
            struct symbol *cs = prop_get_symbol(sym_get_choice_prop(sym));

            switch (sym->def[def].tri) {
                case no:
                    break;

                case mod:
                    if (cs->def[def].tri == yes) {
                        conf_warning("%s creates inconsistent choice state", sym->name);
                        cs->flags &= ~def_flags;
                    }

                    break;

                case yes:
                    if (cs->def[def].tri != no) {
                        conf_warning("override: %s changes choice state", sym->name);
                    }

                    cs->def[def].val = sym;
                    break;
                default:
                    break;
            }

            cs->def[def].tri = EXPR_OR(cs->def[def].tri, sym->def[def].tri);
        }
    }

    fclose(in);

    if (modules_sym) {
        sym_calc_value(modules_sym);
    }

    return 0;
}

/**
 * @brief 交互式读取完整 .config：装入用户值并校验、统计未保存/越界项
 *
 * @details 先清零 change count，再 `conf_read_simple(name, S_DEF_USER)`。
 *          随后两轮 `for_all_symbols()`：
 *          - 第一轮逐符号 `sym_calc_value()`：非 choice 且非 AUTO 的符号，
 *            比较用户保存值与计算值——一致（或"无值且无需写出"）视为正常，
 *            否则计入 `conf_unsaved`；choice 容器仅当全部可见候选都有用户值
 *            时才保留 `SYMBOL_DEF_USER`，否则重置为"新符号"；
 *          - 第二轮把"不可见且无未保存项"的符号用户值撤销（下次可见时按
 *            NEW 重新提问），并对 `S_STRING`/`S_INT`/`S_HEX` 用
 *            `sym_string_within_range()` 复核 range，越界者清 `SYMBOL_VALID`/
 *            `SYMBOL_DEF_USER` 并计入 `conf_unsaved`。
 *          最后 `sym_add_change_count(conf_warnings || conf_unsaved)`，让
 *          `conf_get_changed()` 反映读取期间发现的问题（促使上层重新写回）。
 *
 * @param[in] name .config 路径，NULL 走默认回退链
 * @return `conf_read_simple()` 失败时返回 1，否则返回 0
 *
 * @note 布尔/三态比较分支 fall through 到 default 后对 `sym->curr.val` 与
 *       `def[S_DEF_USER].val` 直接 `strcmp`，两者皆未判空，类型不符时存在
 *       空指针解引用风险。属代码现状，本批仅登记不改。
 */
int conf_read(const char *name)
{
    struct symbol   *sym, *choice_sym;
    struct property *prop;
    struct expr     *e;
    int              i, flags;

    sym_set_change_count(0);

    if (conf_read_simple(name, S_DEF_USER)) {
        return 1;
    }

    for_all_symbols(i, sym)
    {
        sym_calc_value(sym);

        if (sym_is_choice(sym) || (sym->flags & SYMBOL_AUTO)) {
            goto sym_ok;
        }

        if (sym_has_value(sym) && (sym->flags & SYMBOL_WRITE)) {
            /* check that calculated value agrees with saved value */
            switch (sym->type) {
                case S_BOOLEAN:
                case S_TRISTATE:
                    if (sym->def[S_DEF_USER].tri != sym_get_tristate_value(sym)) {
                        break;
                    }

                    if (!sym_is_choice(sym)) {
                        goto sym_ok;
                    }

                default:
                    if (!strcmp(sym->curr.val, sym->def[S_DEF_USER].val)) {
                        goto sym_ok;
                    }

                    break;
            }
        } else if (!sym_has_value(sym) && !(sym->flags & SYMBOL_WRITE)) {
            /* no previous value and not saved */
            goto sym_ok;
        }

        conf_unsaved++;
        /* maybe print value in verbose mode... */
    sym_ok:

        if (!sym_is_choice(sym)) {
            continue;
        }

        /* The choice symbol only has a set value (and thus is not new)
         * if all its visible childs have values.
         */
        prop  = sym_get_choice_prop(sym);
        flags = sym->flags;

        expr_list_for_each_sym(prop->expr, e, choice_sym) if (choice_sym->visible != no) flags &= choice_sym->flags;

        sym->flags &= flags | ~SYMBOL_DEF_USER;
    }

    for_all_symbols(i, sym)
    {
        if (sym_has_value(sym) && !sym_is_choice_value(sym)) {
            /* Reset values of generates values, so they'll appear
             * as new, if they should become visible, but that
             * doesn't quite work if the openconf and the saved
             * configuration disagree.
             */
            if (sym->visible == no && !conf_unsaved) {
                sym->flags &= ~SYMBOL_DEF_USER;
            }

            switch (sym->type) {
                case S_STRING:
                case S_INT:
                case S_HEX:

                    /* Reset a string value if it's out of range */
                    if (sym_string_within_range(sym, sym->def[S_DEF_USER].val)) {
                        break;
                    }

                    sym->flags &= ~(SYMBOL_VALID | SYMBOL_DEF_USER);
                    conf_unsaved++;
                    break;

                default:
                    break;
            }
        }
    }

    sym_add_change_count(conf_warnings || conf_unsaved);

    return 0;
}

/**
 * @brief 写出最小化 defconfig：跳过所有与默认值相同的冗余项
 *
 * @details 先 `sym_clear_all_valid()` 强制全树重算，再手工深度优先遍历
 *          `rootmenu`（沿 `list`/`next`/`parent` 指针回溯）。对每个非 choice
 *          容器符号要求：可见、带 `SYMBOL_WRITE`（就地消费该标记）、可更改
 *          （`sym_is_changable()`）、字符串值与 `sym_get_string_default()`
 *          不同才输出；`S_TRISTATE` 在 `MODULES` 关闭时降级为布尔输出。
 *          行格式与 `conf_write()` 一致：no 输出 "# NAME is not set"，
 *          布尔/三态输出 "NAME=y" 或 "NAME=m"，字符串加引号并转义引号与
 *          反斜杠，十六进制带 0x 前缀时改走 `S_INT` 分支原样输出。
 *          结束打印 "# configuration written to ..."。
 *
 * @param[in] filename 目标文件路径（`conf -S` 传入的 `defconfig_file`）
 * @return 打开目标失败返回 1，成功返回 0
 *
 * @note 遍历以 `sym->flags &= ~SYMBOL_WRITE` 就地消费写标记，破坏全局符号
 *       状态，依赖下一次 `sym_clear_all_valid()` 重建；写出错误均未检查。
 *       属代码现状，本批仅登记不改。
 */
int conf_write_defconfig(const char *filename)
{
    FILE          *out;
    struct symbol *sym;
    struct menu   *menu;
    int            type, l;
    const char    *str;

    out = fopen(filename, "w");

    if (!out) {
        return 1;
    }

    sym_clear_all_valid();

    menu = rootmenu.list;

    while (menu) {
        sym = menu->sym;

        if (!sym) {
            if (!menu_is_visible(menu)) {
                goto next;
            }
        } else if (!(sym->flags & SYMBOL_CHOICE)) {
            sym_calc_value(sym);

            if (!(sym->flags & SYMBOL_WRITE)) {
                goto next;
            }

            sym->flags &= ~SYMBOL_WRITE;

            /* If we cannot change the symbol - skip */
            if (!sym_is_changable(sym)) {
                goto next;
            }

            /* If symbol equals to default value - skip */
            if (strcmp(sym_get_string_value(sym), sym_get_string_default(sym)) == 0) {
                goto next;
            }

            type = sym->type;

            if (type == S_TRISTATE) {
                sym_calc_value(modules_sym);

                if (modules_sym->curr.tri == no) {
                    type = S_BOOLEAN;
                }
            }

            switch (type) {
                case S_BOOLEAN:
                case S_TRISTATE:
                    switch (sym_get_tristate_value(sym)) {
                        case no:
                            fprintf(out, "# %s is not set\n", sym->name);
                            break;

                        case mod:
                            fprintf(out, "%s=m\n", sym->name);
                            break;

                        case yes:
                            fprintf(out, "%s=y\n", sym->name);
                            break;
                        default:
                            break;
                    }

                    break;

                case S_STRING:
                    str = sym_get_string_value(sym);
                    fprintf(out, "%s=\"", sym->name);

                    for (;;) {
                        l = strcspn(str, "\"\\");

                        if (l) {
                            fwrite(str, l, 1, out);
                            str += l;
                        }

                        if (!*str) {
                            break;
                        }

                        fprintf(out, "\\%c", *str++);
                    }

                    fputs("\"\n", out);
                    break;

                case S_HEX:
                    str = sym_get_string_value(sym);

                    if (str[0] != '0' || (str[1] != 'x' && str[1] != 'X')) {
                        fprintf(out, "%s=%s\n", sym->name, str);
                        break;
                    }

                case S_INT:
                    str = sym_get_string_value(sym);
                    fprintf(out, "%s=%s\n", sym->name, str);
                    break;
                default:
                    break;
            }
        }

    next:

        if (menu->list) {
            menu = menu->list;
            continue;
        }

        if (menu->next) {
            menu = menu->next;
        } else {
            while ((menu = menu->parent)) {
                if (menu->next) {
                    menu = menu->next;
                    break;
                }
            }
        }
    }

    fclose(out);

    printf(
        _("#\n"
          "# configuration written to %s\n"
          "#\n"),
        filename);

    return 0;
}

/**
 * @brief 把当前配置完整写出为 .config 风格文件（临时文件加 rename 原子替换）
 *
 * @details 路径解析：`name` 是目录或以 '/' 结尾时，目录部分加
 *          `conf_get_configname()` 的基名拼接；普通路径则拆出其目录与基名；
 *          NULL/空串直接使用默认 .config 名。默认先写
 *          "`目录.tmpconfig.<pid>`" 再 rename 到目标，环境变量
 *          `OPENCONF_OVERWRITECONFIG` 非空时改为直接写目标；目标已存在则
 *          先改名备份为加 ".old" 后缀的旧文件。头部注释含 Project/Version
 *          环境变量与 `ctime()` 时间戳（`OPENCONF_NOTIMESTAMP` 非空可抑制
 *          时间戳）。随后与 `conf_write_defconfig()` 相同的菜单树遍历，但不
 *          做"等于默认值跳过"：可写符号一律输出，无提示菜单跳过、无符号
 *          可见菜单输出 "# 提示语" 分节注释。末尾打印写入路径并
 *          `sym_set_change_count(0)` 表示已落盘。
 *
 * @param[in] name 输出文件或目录；NULL 或空串表示默认 .config
 * @return 路径拼接溢出、打开或 rename 失败返回 1，成功返回 0
 *
 * @note 中途多个 `return 1` 不清理已创建的临时文件；`ctime()` 返回静态
 *       缓冲区且自带换行，直接拼入注释行；对 `conf_get_changed()` 为假的
 *       场景先 `sym_clear_all_valid()` 重算全树。属代码现状，本批仅登记不改。
 */
int conf_write(const char *name)
{
    FILE          *out;
    struct symbol *sym;
    struct menu   *menu;
    const char    *basename;
    char           dirname[256], tmpname[256], newname[256], *project, *version;
    int            type, l;
    const char    *str;
    time_t         now;
    int            use_timestamp = 1;
    char          *env;

    dirname[0] = 0;

    if (name && name[0]) {
        struct stat st;

        if (!stat(name, &st) && S_ISDIR(st.st_mode)) {

            if (snprintf(dirname, sizeof(dirname), "%s/", name) >= sizeof(dirname)) {
                return 1;
            }

            basename = conf_get_configname();

        } else if (strrchr(name, '/')) {
            char *slash;

            if (snprintf(dirname, sizeof(dirname), "%s", name) >= sizeof(dirname)) {
                return 1;
            }

            slash = strrchr(dirname, '/');

            if (slash[1] == 0) {
                basename = conf_get_configname();
            } else {
                slash[1] = 0;
                basename = strrchr(name, '/');
                basename++;
            }
        } else {
            basename = name;
        }
    } else {
        basename = conf_get_configname();
    }

    if (snprintf(newname, sizeof(newname), "%s%s", dirname, basename) >= sizeof(newname)) {
        return 1;
    }

    env = getenv(OPENCONF_OVERWRITECONFIG_ENVNAME);

    if (!env || !*env) {
        if (snprintf(tmpname, sizeof(tmpname), "%s.tmpconfig.%d", dirname, (int)getpid()) >= sizeof(tmpname)) {
            return 1;
        }

        out = fopen(tmpname, "w");
    } else {
        *tmpname = 0;
        out      = fopen(newname, "w");
    }

    if (!out) {
        return 1;
    }

    project = getenv(OPENCONF_PROJECT_ENVNAME);

    if (!project) {
        project = OPENCONF_PROJECT_DEFAULT;
    }

    version = getenv(OPENCONF_VERSION_ENVNAME);

    if (!version) {
        version = OPENCONF_VERSION_DEFAULT;
    }

    time(&now);
    env = getenv(OPENCONF_NOTIMESTAMP_ENVNAME);

    if (env && *env) {
        use_timestamp = 0;
    }

    fprintf(
        out,
        _("#\n"
          "# Automatically generated make config: don't edit\n"
          "# Project: %s\n"
          "# Version: %s\n"
          "%s%s"
          "#\n"),
        project, version, use_timestamp ? "# " : "", use_timestamp ? ctime(&now) : "");

    if (!conf_get_changed()) {
        sym_clear_all_valid();
    }

    menu = rootmenu.list;

    while (menu) {
        sym = menu->sym;

        if (!sym) {
            if (!menu_is_visible(menu)) {
                goto next;
            }

            str = menu_get_prompt(menu);
            fprintf(
                out,
                "\n"
                "#\n"
                "# %s\n"
                "#\n",
                str);
        } else if (!(sym->flags & SYMBOL_CHOICE)) {
            sym_calc_value(sym);

            if (!(sym->flags & SYMBOL_WRITE)) {
                goto next;
            }

            sym->flags &= ~SYMBOL_WRITE;
            type = sym->type;

            if (type == S_TRISTATE) {
                sym_calc_value(modules_sym);

                if (modules_sym->curr.tri == no) {
                    type = S_BOOLEAN;
                }
            }

            switch (type) {
                case S_BOOLEAN:
                case S_TRISTATE:
                    switch (sym_get_tristate_value(sym)) {
                        case no:
                            fprintf(out, "# %s is not set\n", sym->name);
                            break;

                        case mod:
                            fprintf(out, "%s=m\n", sym->name);
                            break;

                        case yes:
                            fprintf(out, "%s=y\n", sym->name);
                            break;
                        default:
                            break;
                    }

                    break;

                case S_STRING:
                    str = sym_get_string_value(sym);
                    fprintf(out, "%s=\"", sym->name);

                    for (;;) {
                        l = strcspn(str, "\"\\");

                        if (l) {
                            fwrite(str, l, 1, out);
                            str += l;
                        }

                        if (!*str) {
                            break;
                        }

                        fprintf(out, "\\%c", *str++);
                    }

                    fputs("\"\n", out);
                    break;

                case S_HEX:
                    str = sym_get_string_value(sym);

                    if (str[0] != '0' || (str[1] != 'x' && str[1] != 'X')) {
                        fprintf(out, "%s=%s\n", sym->name, str);
                        break;
                    }

                case S_INT:
                    str = sym_get_string_value(sym);
                    fprintf(out, "%s=%s\n", sym->name, str);
                    break;
                default:
                    break;
            }
        }

    next:

        if (menu->list) {
            menu = menu->list;
            continue;
        }

        if (menu->next) {
            menu = menu->next;
        } else {
            while ((menu = menu->parent)) {
                if (menu->next) {
                    menu = menu->next;
                    break;
                }
            }
        }
    }

    fclose(out);

    if (*tmpname) {
        struct stat st;

        if (!stat(newname, &st) && S_ISREG(st.st_mode)) {
            char tmp[256];

            if (snprintf(tmp, sizeof(tmp), "%s%s.old", dirname, basename) >= sizeof(tmp)) {
                return 1;
            }

            if (rename(newname, tmp)) {
                return 1;
            }
        }

        if (rename(tmpname, newname)) {
            return 1;
        }
    }

    printf(
        _("#\n"
          "# configuration written to %s\n"
          "#\n"),
        newname);

    sym_set_change_count(0);

    return 0;
}

/**
 * @brief 为取值发生变化的符号在临时目录中触碰（touch）其拆分头文件
 *
 * @details 先 `conf_read_simple(autoconf 路径, S_DEF_AUTO)` 装入旧值，再
 *          `chdir()` 进入 `OPENCONF_TMPDIR`（默认 "./tmp"）；对每个有名字、
 *          非 AUTO 的 `SYMBOL_WRITE` 符号，将新值与 `def[S_DEF_AUTO]` 比较：
 *          新旧一致、旧值缺失而新值为 no、或两者都无值时跳过，其余视为
 *          变化。变化符号的名字逐字符转小写、'_' 换成 '/' 并追加 ".h" 作为
 *          相对路径，`open()` 触碰之；目录不存在时逐级 `mkdir()` 后重试。
 *          该空文件仅作 make 依赖占位，真正内容由
 *          `conf_write_autoconf()`/构建脚本填充。结束前恢复原工作目录。
 *
 * @return 成功返回 0；路径溢出、chdir/open/mkdir 失败返回 1
 *
 * @note `getcwd(oldpath, PATH_MAX)` 的返回值未检查，失败时后续
 *       `chdir(oldpath)` 将解引用/使用未定义内容；符号名过长时向 `path`
 *       写入也无边界防护。属代码现状，本批仅登记不改。
 */
int conf_split_config(void)
{
    char          *name, path[PATH_MAX], tmppath[PATH_MAX], oldpath[PATH_MAX];
    char          *s, *d, c;
    struct symbol *sym;
    struct stat    sb;
    int            res, i, fd;

    name = getenv(OPENCONF_TMPDIR_ENVNAME);

    if (!name) {
        name = OPENCONF_TMPDIR_DEFAULT;
    }

    if (snprintf(tmppath, sizeof(tmppath), "%s", name) >= sizeof(tmppath)) {
        return 1;
    }

    name = getenv(OPENCONF_AUTOCONFIG_ENVNAME);

    if (!name) {
        name = OPENCONF_AUTOCONFIG_DEFAULT;
    }

    if (snprintf(path, sizeof(path), "%s/%s", tmppath, name) >= sizeof(path)) {
        return 1;
    }

    conf_read_simple(path, S_DEF_AUTO);

    name = getcwd(oldpath, PATH_MAX);

    if (chdir(tmppath)) {
        return 1;
    }

    res = 0;
    for_all_symbols(i, sym)
    {
        sym_calc_value(sym);

        if ((sym->flags & SYMBOL_AUTO) || !sym->name) {
            continue;
        }

        if (sym->flags & SYMBOL_WRITE) {
            if (sym->flags & SYMBOL_DEF_AUTO) {
                /*
                 * symbol has old and new value,
                 * so compare them...
                 */
                switch (sym->type) {
                    case S_BOOLEAN:
                    case S_TRISTATE:
                        if (sym_get_tristate_value(sym) == sym->def[S_DEF_AUTO].tri) {
                            continue;
                        }

                        break;

                    case S_STRING:
                    case S_HEX:
                    case S_INT:
                        if (!strcmp(sym_get_string_value(sym), sym->def[S_DEF_AUTO].val)) {
                            continue;
                        }

                        break;

                    default:
                        break;
                }
            } else {
                /*
                 * If there is no old value, only 'no' (unset)
                 * is allowed as new value.
                 */
                switch (sym->type) {
                    case S_BOOLEAN:
                    case S_TRISTATE:
                        if (sym_get_tristate_value(sym) == no) {
                            continue;
                        }

                        break;

                    default:
                        break;
                }
            }
        } else if (!(sym->flags & SYMBOL_DEF_AUTO)) {
            /* There is neither an old nor a new value. */
            continue;
        }

        /* else
         *  There is an old value, but no new value ('no' (unset)
         *  isn't saved in auto.conf, so the old value is always
         *  different from 'no').
         */

        /* Replace all '_' and append ".h" */
        s = sym->name;
        d = path;

        while ((c = *s++)) {
            c    = tolower(c);
            *d++ = (c == '_') ? '/' : c;
        }

        strcpy(d, ".h");

        /* Assume directory path already exists. */
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

        if (fd == -1) {
            if (errno != ENOENT) {
                res = 1;
                break;
            }

            /*
             * Create directory components,
             * unless they exist already.
             */
            d = path;

            while ((d = strchr(d, '/'))) {
                *d = 0;

                if (stat(path, &sb) && mkdir(path, 0755)) {
                    res = 1;
                    goto out;
                }

                *d++ = '/';
            }

            /* Try it again. */
            fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

            if (fd == -1) {
                res = 1;
                break;
            }
        }

        close(fd);
    }
out:

    if (chdir(oldpath)) {
        return 1;
    }

    return res;
}

/**
 * @brief 生成构建期 autoconf 产物：逐符号拆分文件、auto.conf 与 autoheader 头文件
 *
 * @details 顺序：`file_write_dep()` 写 autoconf 的 .cmd 依赖清单 →
 *          `conf_split_config()` 触碰变化符号的拆分头 → 在当前目录打开固定的
 *          ".tmpconfig" 与 ".tmpconfig.h" 写入 Project/Version/时间戳头注释 →
 *          `for_all_symbols()` 逐个 `sym_calc_value()`，对带 `SYMBOL_WRITE`
 *          且有名字的符号同时输出两个文件：.config 行（"NAME=y"、"NAME=m"、
 *          "`NAME=\\"字符串\\"`"、"NAME=数值"）与 `#define`（yes 为
 *          "`#define NAME 1`"，mod 为 "`#define NAME_MODULE 1`"，no 不产生
 *          宏；`S_HEX` 无 0x 前缀的值在 .h 中补 "0x" 输出）→ 关闭后先把
 *          ".tmpconfig.h" rename 到 "`tmpdir/AUTOHEADER`"，最后把
 *          ".tmpconfig" rename 到 "`tmpdir/AUTOCONFIG`"——后者是构建依赖的
 *          完成标志，必须留在最后一步。
 *
 * @return 任一路径拼接、打开或 rename 失败返回 1，成功返回 0
 *
 * @note `out`/`out_h` 打开之后的多个 `return 1` 早退路径不 `fclose`，句柄
 *       与临时文件残留；头文件已 rename 而 auto.conf rename 前失败时，会留下
 *       autoheader 新、autoconfig 旧的中间态。属代码现状，本批仅登记不改。
 */
int conf_write_autoconf(void)
{
    struct symbol *sym;
    const char    *str;
    char          *name, *version, path[PATH_MAX], tmppath[PATH_MAX];
    FILE          *out, *out_h;
    time_t         now;
    int            i, l;

    name = getenv(OPENCONF_TMPDIR_ENVNAME);

    if (!name) {
        name = OPENCONF_TMPDIR_DEFAULT;
    }

    if (snprintf(tmppath, sizeof(tmppath), "%s", name) >= sizeof(tmppath)) {
        return 1;
    }

    sym_clear_all_valid();

    name = getenv(OPENCONF_AUTOCONFIG_ENVNAME);

    if (!name) {
        name = OPENCONF_AUTOCONFIG_DEFAULT;
    }

    if (snprintf(path, sizeof(path), "%s/%s.cmd", tmppath, name) >= sizeof(path)) {
        return 1;
    }

    file_write_dep(path);

    if (conf_split_config()) {
        return 1;
    }

    out = fopen(".tmpconfig", "w");

    if (!out) {
        return 1;
    }

    out_h = fopen(".tmpconfig.h", "w");

    if (!out_h) {
        fclose(out);
        return 1;
    }

    name = getenv(OPENCONF_PROJECT_ENVNAME);

    if (!name) {
        name = OPENCONF_PROJECT_DEFAULT;
    }

    version = getenv(OPENCONF_VERSION_ENVNAME);

    if (!version) {
        version = OPENCONF_VERSION_DEFAULT;
    }

    time(&now);
    fprintf(
        out,
        "#\n"
        "# Automatically generated make config: don't edit\n"
        "# Project: %s\n"
        "# Version: %s\n"
        "# %s"
        "#\n",
        name, version, ctime(&now));
    fprintf(
        out_h,
        "/*\n"
        " * Automatically generated C config: don't edit\n"
        " * Project: %s\n"
        " * Version: %s\n"
        " * %s"
        " */\n"
        "#define AUTOCONF_INCLUDED\n",
        name, version, ctime(&now));

    for_all_symbols(i, sym)
    {
        sym_calc_value(sym);

        if (!(sym->flags & SYMBOL_WRITE) || !sym->name) {
            continue;
        }

        switch (sym->type) {
            case S_BOOLEAN:
            case S_TRISTATE:
                switch (sym_get_tristate_value(sym)) {
                    case no:
                        break;

                    case mod:
                        fprintf(out, "%s=m\n", sym->name);
                        fprintf(out_h, "#define %s_MODULE 1\n", sym->name);
                        break;

                    case yes:
                        fprintf(out, "%s=y\n", sym->name);
                        fprintf(out_h, "#define %s 1\n", sym->name);
                        break;
                    default:
                        break;
                }

                break;

            case S_STRING:
                str = sym_get_string_value(sym);
                fprintf(out, "%s=\"", sym->name);
                fprintf(out_h, "#define %s \"", sym->name);

                for (;;) {
                    l = strcspn(str, "\"\\");

                    if (l) {
                        fwrite(str, l, 1, out);
                        fwrite(str, l, 1, out_h);
                        str += l;
                    }

                    if (!*str) {
                        break;
                    }

                    fprintf(out, "\\%c", *str);
                    fprintf(out_h, "\\%c", *str);
                    str++;
                }

                fputs("\"\n", out);
                fputs("\"\n", out_h);
                break;

            case S_HEX:
                str = sym_get_string_value(sym);

                if (str[0] != '0' || (str[1] != 'x' && str[1] != 'X')) {
                    fprintf(out, "%s=%s\n", sym->name, str);
                    fprintf(out_h, "#define %s 0x%s\n", sym->name, str);
                    break;
                }

            case S_INT:
                str = sym_get_string_value(sym);
                fprintf(out, "%s=%s\n", sym->name, str);
                fprintf(out_h, "#define %s %s\n", sym->name, str);
                break;

            default:
                break;
        }
    }
    fclose(out);
    fclose(out_h);

    name = getenv(OPENCONF_AUTOHEADER_ENVNAME);

    if (!name) {
        name = OPENCONF_AUTOHEADER_DEFAULT;
    }

    if (snprintf(path, sizeof(path), "%s/%s", tmppath, name) >= sizeof(path)) {
        return 1;
    }

    if (rename(".tmpconfig.h", path)) {
        return 1;
    }

    name = getenv(OPENCONF_AUTOCONFIG_ENVNAME);

    if (!name) {
        name = OPENCONF_AUTOCONFIG_DEFAULT;
    }

    if (snprintf(path, sizeof(path), "%s/%s", tmppath, name) >= sizeof(path)) {
        return 1;
    }

    /*
     * This must be the last step, build will have dependency on AUTOCONFIG file
     * and this marks the successful completion of the previous steps.
     */
    if (rename(".tmpconfig", path)) {
        return 1;
    }

    return 0;
}

static int sym_change_count;                  /**< 全局"配置已改动"计数，非 0 表示需要写回 */
static void (*conf_changed_callback)(void);   /**< 计数在"有/无变更"之间翻转时触发的回调 */

/**
 * @brief 设置全局配置变更计数，并在"有变更/无变更"状态翻转时触发回调
 *
 * @details 各前端（conf/menuconfig 等）用它标记 .config 是否需要写回：
 *          读入告警、未保存项、用户改动都会使其非零，写回成功后清零。
 *          仅当新旧值的真假性发生变化且已注册回调时才调用回调。
 *
 * @param[in] count 新的计数值，非 0 表示配置已改动
 *
 * @note 局部变量 `_sym_change_count` 以下划线加字母开头，落在 C 标准的
 *       保留标识符命名空间。属代码现状，本批仅登记不改。
 */
void sym_set_change_count(int count)
{
    int _sym_change_count = sym_change_count;
    sym_change_count      = count;

    if (conf_changed_callback && (bool)_sym_change_count != (bool)count) {
        conf_changed_callback();
    }
}

/**
 * @brief 向全局配置变更计数累加一个增量
 *
 * @param[in] count 增量（通常是告警数/未保存项数或布尔标志），累加后转交
 *                  `sym_set_change_count()` 处理回调
 */
void sym_add_change_count(int count)
{
    sym_set_change_count(count + sym_change_count);
}

/**
 * @brief 查询配置自上次读取/写回以来是否发生过改动
 *
 * @return `sym_change_count` 非 0 时返回 true，表示需要写回 .config
 */
bool conf_get_changed(void)
{
    return sym_change_count;
}

/**
 * @brief 注册配置变更状态翻转时的无参回调（图形/菜单前端用它刷新界面）
 *
 * @param[in] fn 回调函数指针，可为 NULL 表示取消注册
 */
void conf_set_changed_callback(void (*fn)(void))
{
    conf_changed_callback = fn;
}

/**
 * @brief 按指定模式批量给所有尚无用户值的布尔/三态符号填入 `S_DEF_USER`
 *
 * @details 第一轮 `for_all_symbols()`：无值符号按 `mode` 写 yes/mod/no/随机
 *          三态（`rand()` 取模 3）；choice 容器在随机模式下不置
 *          `SYMBOL_DEF_USER`，留给后面统一选点；`def_default` 模式及非布尔/
 *          三态符号一律跳过，其取值由后续 `sym_calc_value()` 沿 default
 *          属性链自然求出。随后重算 `modules_sym`。随机模式下第二轮为每个
 *          无值 choice 在其可见候选中随机定值：先以 `def = -1` 空跑计数，
 *          候选不少于 2 时取 `def = (rand() % cnt) + 1` 再数一遍选中第 def
 *          项，并给容器置上 `SYMBOL_DEF_USER`。
 *
 * @param[in] mode 批量赋值模式，见 `enum conf_def_mode`
 *
 * @note 随机选点的下标范围是 1 到 `cnt`：首个可见候选永不被选中，取到
 *       `cnt` 时本轮没有任何候选被写入而 choice 值留空；非随机模式下
 *       `S_INT`/`S_HEX`/`S_STRING` 的 NEW 符号也不在此填充默认值。
 *       属代码现状，本批仅登记不改。
 */
void conf_set_all_new_symbols(enum conf_def_mode mode)
{
    struct symbol   *sym, *csym;
    struct property *prop;
    struct expr     *e;
    int              i, cnt, def;

    for_all_symbols(i, sym)
    {
        if (sym_has_value(sym)) {
            continue;
        }

        switch (sym_get_type(sym)) {
            case S_BOOLEAN:
            case S_TRISTATE:
                switch (mode) {
                    case def_yes:
                        sym->def[S_DEF_USER].tri = yes;
                        break;

                    case def_mod:
                        sym->def[S_DEF_USER].tri = mod;
                        break;

                    case def_no:
                        sym->def[S_DEF_USER].tri = no;
                        break;

                    case def_random:
                        sym->def[S_DEF_USER].tri = (tristate)(rand() % 3);
                        break;

                    default:
                        continue;
                }

                if (!sym_is_choice(sym) || mode != def_random) {
                    sym->flags |= SYMBOL_DEF_USER;
                }

                break;

            default:
                break;
        }
    }

    if (modules_sym) {
        sym_calc_value(modules_sym);
    }

    if (mode != def_random) {
        return;
    }

    for_all_symbols(i, csym)
    {
        if (sym_has_value(csym) || !sym_is_choice(csym)) {
            continue;
        }

        sym_calc_value(csym);
        prop = sym_get_choice_prop(csym);
        def  = -1;

        for (;;) {
            cnt = 0;
            expr_list_for_each_sym(prop->expr, e, sym)
            {
                if (sym->visible == no) {
                    continue;
                }

                if (def == cnt++) {
                    csym->def[S_DEF_USER].val = sym;
                    break;
                }
            }

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (def >= 0 || cnt < 2) {
                break;
            }

            def = (rand() % cnt) + 1;
        }

        csym->flags |= SYMBOL_DEF_USER;
    }
}
