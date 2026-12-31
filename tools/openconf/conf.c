/**
 * @file tools/openconf/conf.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file conf.c
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 命令行交互式配置前端（`conf`）的问题主循环
 *
 * @details 仿 Linux kconfig 的 `conf` 工具：解析命令行设定的输入模式
 *          （ask_all/ask_new/ask_silent/ask_savedefconf/set_*），读取
 *          openconf 语法文件与既有 .config 后，深度优先遍历菜单树逐项提问：
 *          布尔/三态走 `conf_sym()`（`[Y/n/m/?]`），字符串/整型/十六进制走
 *          `conf_string()`，choice 走 `conf_choice()`（编号列表选点）；
 *          所有用户输入都经 `conf_askvalue()` 落入全局行缓冲 `line`。
 *          静默模式（`-s`，构建期 `silentoldconfig`）不主动提问，改由
 *          `check_conf()` 反复扫描、把依赖变化新暴露出的无值符号拉回
 *          `conf()` 局部重启直到收敛。结束后按模式写回 .config、
 *          defconfig 或 autoconf（见 confdata.c）。
 *          本文件是构建期主机侧工具代码，不参与 hypervisor 运行期。
 */

#include <ctype.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

static void conf(struct menu *menu);
static void check_conf(struct menu *menu);

/**
 * @brief 配置器的输入模式：决定如何对待尚未取值的符号以及最终写回方式
 *
 * @details ask_* 是交互强度不同的询问模式，set_* 是非交互的批量赋值模式，
 *          ask_savedefconf 表示不提问、仅输出精简 defconfig。
 */
enum {
    ask_all,         /**< 逐项交互询问所有可见符号 */
    ask_new,         /**< 只询问无值（NEW）符号，已有值直接回显跳过 */
    ask_silent,      /**< 静默：不提问，事后由 `check_conf()` 补问 NEW 符号 */
    ask_savedefconf, /**< 不提问，把结果写成最小 defconfig（`-S`） */
    set_default,     /**< 未决符号一律取默认值（`-d`/`-D`） */
    set_yes,         /**< 未决符号一律置 yes（`-y`） */
    set_mod,         /**< 未决符号一律置 mod（`-m`） */
    set_no,          /**< 未决符号一律置 no（`-n`） */
    set_random       /**< 未决符号随机取值（`-r`） */
} input_mode = ask_all; /**< 全局当前输入模式，初值 ask_all */

char *defconfig_file; /**< 默认/输出配置文件路径，由 `-S`/`-D` 选项写入 */

/** @name 交互循环的模块内部状态
 * @{
 */
static int          indent      = 1;   /**< 当前提问缩进宽度，进入子菜单时 ±2 */
static int          valid_stdin = 1;   /**< stdin/stdout/stderr 是否均为 tty（当前仅赋值、从未读取） */
static int          sync_openconf;     /**< 是否处于 `-s` 构建期同步（silentoldconfig）模式 */
static int          conf_cnt;          /**< 一轮 `check_conf()` 扫描触发的局部重启计数 */
static char         line[128];         /**< 共享行缓冲：`conf_askvalue()` 的 fgets 输入 */
static struct menu *rootEntry;         /**< 最近一次局部重启时所在菜单子树的根 */
/**@}*/

static char nohelp_text[] = N_("Sorry, no help available for this option yet.\n"); /**< 无帮助文本时的可翻译占位提示 */

/**
 * @brief 取得菜单项的帮助文本（已按当前 locale 翻译）
 *
 * @details 有 help 时返回 `_(menu_get_help(menu))`（`menu_get_help()` 无
 *          help 时返回空串，但此处已被 `menu_has_help()` 挡住）；否则返回
 *          静态提示 `nohelp_text`。
 *
 * @param[in] menu 目标菜单项
 * @return 可直接打印的帮助字符串，可能指向静态缓冲区，调用者不得释放
 */
static const char *get_help(struct menu *menu)
{
    if (menu_has_help(menu)) {
        return _(menu_get_help(menu));
    } else {
        return nohelp_text;
    }
}

/**
 * @brief 就地去除字符串首尾的空白字符（`isspace` 集合）
 *
 * @details 先跳过前导空白并 `memmove` 回写，再把尾部空白逐字节置 NUL；
 *          全空白串最终被清空为空串。输入必须可写且以 NUL 结尾。
 *
 * @param[in,out] str 待裁剪的字符串
 */
static void strip(char *str)
{
    char *p = str;
    int   l;

    while ((isspace(*p))) {
        p++;
    }

    l = strlen(p);

    if (p != str) {
        memmove(str, p, l + 1);
    }

    if (!l) {
        return;
    }

    p = str + l - 1;

    while ((isspace(*p))) {
        *p-- = 0;
    }
}

/**
 * @brief 回显一行提问的默认值并按输入模式决定是否读取用户输入到全局 `line`
 *
 * @details 符号无值时先打印 `(NEW) `；`line` 预置为换行（等价于"直接回车"）。
 *          不可更改的符号仅回显 `def` 并返回 0。`ask_new`/`ask_silent` 下
 *          已有值则回显 `def` 返回 0，否则落到 `ask_all` 分支 `fgets` 读
 *          stdin；其余模式（set_ 前缀各值与 ask_savedefconf）对
 *          `S_INT`/`S_HEX`/`S_STRING`
 *          回显 `def` 后返回 1（不刷新 `line`），布尔/三态则打印当前
 *          `line`（初值 "\n"）并返回 1。
 *
 * @param[in] sym 被询问的符号
 * @param[in] def 当前值的字符串形式，用于回显
 * @return 1 表示 `line` 已就绪、上层需继续解析；0 表示按默认值跳过本轮提问
 *
 * @note `fgets` 的返回值被显式丢弃（把返回值强制转成 void 后丢弃）：stdin 为 EOF/错误时
 *       `line` 保留上一轮的旧内容，上层据此解析可能反复提问成死循环；
 *       属代码现状，本批仅登记不改。
 */
static int conf_askvalue(struct symbol *sym, const char *def)
{
    char            *ret;
    enum symbol_type type = sym_get_type(sym);

    if (!sym_has_value(sym)) {
        printf("(NEW) ");
    }

    line[0] = '\n';
    line[1] = 0;

    if (!sym_is_changable(sym)) {
        printf("%s\n", def);
        line[0] = '\n';
        line[1] = 0;
        return 0;
    }

    switch (input_mode) {
        case ask_new:
        case ask_silent:
            if (sym_has_value(sym)) {
                printf("%s\n", def);
                return 0;
            }

        case ask_all:
            fflush(stdout);
            ret = fgets(line, 128, stdin);
            (void)ret;
            return 1;

        default:
            break;
    }

    switch (type) {
        case S_INT:
        case S_HEX:
        case S_STRING:
            printf("%s\n", def);
            return 1;

        default:;
    }

    printf("%s", line);
    return 1;
}

/**
 * @brief 循环询问字符串/整型/十六进制符号的取值，直到写入成功或按默认值退出
 *
 * @details 每轮打印 "`缩进 提示语 (符号名) [当前值]`"，经 `conf_askvalue()`
 *          读一行：回车沿用旧值；单独 `?` 打印帮助后重新提问；其余内容
 *          去掉行尾换行后交 `sym_set_string_value()`，设置成功返回 0，
 *          失败（值非法/越界）继续循环重新提问。
 *
 * @param[in] menu 承载符号的菜单项，要求 `menu->sym` 与 `menu->prompt` 均存在
 * @return 0 表示取值完成（或符号不可改而跳过），上层继续遍历子菜单
 *
 * @note `if (sym_get_string_value(sym))` 的本意是"有值才显示 `[值]`"，但该
 *       getter 返回 `curr.val` 指针，值算出后通常是非 NULL 字符串（可能为
 *       空串），判空实际失效，空值也打印 `[] `；未算值时又可能返回 NULL，
 *       被后续 `%s` 直接交给 `printf`。属代码现状，本批仅登记不改。
 */
int conf_string(struct menu *menu)
{
    struct symbol *sym = menu->sym;
    const char    *def;

    for (;;) {
        printf("%*s%s ", indent - 1, "", _(menu->prompt->text));
        printf("(%s) ", sym->name);
        def = sym_get_string_value(sym);

        if (sym_get_string_value(sym)) {
            printf("[%s] ", def);
        }

        if (!conf_askvalue(sym, def)) {
            return 0;
        }

        switch (line[0]) {
            case '\n':
                break;

            case '?':

                /* print help */
                if (line[1] == '\n') {
                    printf("\n%s\n", get_help(menu));
                    def = NULL;
                    break;
                }

            default:
                line[strlen(line) - 1] = 0;
                def                    = line;
        }

        if (def && sym_set_string_value(sym, def)) {
            return 0;
        }
    }
}

/**
 * @brief 询问布尔/三态符号，接受 `y/n/m`（含 yes/no 全拼）并在取值范围内写入
 *
 * @details 显示形如 `[Y/n/m/?]` 的选项串：当前值大写显示，其余取值在
 *          `sym_tristate_within_range()` 允许范围内以小写附加，有帮助时
 *          追加 `/?`。输入经 `strip()` 后按首字母取值：`y`/`n` 允许续接
 *          "es"/"o" 全拼，多余字符则整轮重问；回车保持旧值；`?` 打印帮助。
 *          `sym_set_tristate_value()` 成功返回 0，失败继续循环。
 *
 * @param[in] menu 承载布尔/三态符号的菜单项，要求 `menu->prompt` 存在
 * @return 0 表示符号已置值（或因不可改而跳过），上层继续遍历子菜单
 *
 * @note 局部 `type` 取出后立即 `(void)type` 丢弃，属遗留死代码；回显默认值
 *       传的是 `sym_get_string_value()`，对三态符号其字符串形态与提问语义
 *       并无关联。属代码现状，本批仅登记不改。
 */
static int conf_sym(struct menu *menu)
{
    struct symbol *sym = menu->sym;
    int            type;
    tristate       oldval, newval;

    for (;;) {
        printf("%*s%s ", indent - 1, "", _(menu->prompt->text));

        if (sym->name) {
            printf("(%s) ", sym->name);
        }

        type = sym_get_type(sym);
        (void)type;
        putchar('[');
        oldval = sym_get_tristate_value(sym);

        switch (oldval) {
            case no:
                putchar('N');
                break;

            case mod:
                putchar('M');
                break;

            case yes:
                putchar('Y');
                break;
            default:
                break;
        }

        if (oldval != no && sym_tristate_within_range(sym, no)) {
            printf("/n");
        }

        if (oldval != mod && sym_tristate_within_range(sym, mod)) {
            printf("/m");
        }

        if (oldval != yes && sym_tristate_within_range(sym, yes)) {
            printf("/y");
        }

        if (menu_has_help(menu)) {
            printf("/?");
        }

        printf("] ");

        if (!conf_askvalue(sym, sym_get_string_value(sym))) {
            return 0;
        }

        strip(line);

        switch (line[0]) {
            case 'n':
            case 'N':
                newval = no;

                if (!line[1] || !strcmp(&line[1], "o")) {
                    break;
                }

                continue;

            case 'm':
            case 'M':
                newval = mod;

                if (!line[1]) {
                    break;
                }

                continue;

            case 'y':
            case 'Y':
                newval = yes;

                if (!line[1] || !strcmp(&line[1], "es")) {
                    break;
                }

                continue;

            case 0:
                newval = oldval;
                break;

            case '?':
                goto help;

            default:
                continue;
        }

        if (sym_set_tristate_value(sym, newval)) {
            return 0;
        }

    help:
        printf("\n%s\n", get_help(menu));
    }
}

/**
 * @brief 询问 choice 菜单：先确定容器三态，再列出可见候选供按编号选择
 *
 * @details 前半段复用 `conf_sym()` 确定 choice 容器本身（可改时先问再
 *          `sym_calc_value()`）：容器为 no 返回 1（本层结束）、mod 返回 0
 *          （跳过子树提问）。主循环逐行列出可见候选（当前默认项前缀 `>`，
 *          无值项尾标 `(NEW)`，无符号子项以 `*` 说明行显示），打印
 *          `[1-N/?]` 提示读取选择：`?` 打印帮助重问，回车沿用默认项，
 *          数字用 `atoi` 解析。选定候选经 `sym_set_choice_value()` 置 yes，
 *          随后递归 `conf()` 其子菜单并返回 1；编号越界则整轮重来。
 *
 * @param[in] menu choice 菜单项（`sym_is_choice(menu->sym)` 为真）
 * @return 1 表示容器为 yes 且已处理完选中子树；0 表示 mod 子树可略过
 *
 * @note `fgets` 返回值同样未检查；仅 1 个候选（`goto conf_childs`）或静默
 *       模式跳过输入时 `line` 为空串，`line[strlen(line) - 1]` 以 size_t
 *       下溢越界读；`atoi` 不校验上界，仅靠"找不到第 cnt 项"兜底重问。
 *       属代码现状，本批仅登记不改。
 */
static int conf_choice(struct menu *menu)
{
    struct symbol *sym, *def_sym;
    struct menu   *child;
    char          *ret;
    int            type;
    bool           is_new;

    sym  = menu->sym;
    type = sym_get_type(sym);
    (void)type;
    is_new = !sym_has_value(sym);

    if (sym_is_changable(sym)) {
        conf_sym(menu);
        sym_calc_value(sym);

        switch (sym_get_tristate_value(sym)) {
            case no:
                return 1;

            case mod:
                return 0;

            case yes:
                break;
            default:
                break;
        }
    } else {
        switch (sym_get_tristate_value(sym)) {
            case no:
                return 1;

            case mod:
                printf("%*s%s\n", indent - 1, "", _(menu_get_prompt(menu)));
                return 0;

            case yes:
                break;
            default:
                break;
        }
    }

    while (1) {
        int cnt, def;

        printf("%*s%s\n", indent - 1, "", _(menu_get_prompt(menu)));
        def_sym = sym_get_choice_value(sym);
        cnt = def = 0;
        line[0]   = 0;

        for (child = menu->list; child; child = child->next) {
            if (!menu_is_visible(child)) {
                continue;
            }

            if (!child->sym) {
                printf("%*c %s\n", indent, '*', _(menu_get_prompt(child)));
                continue;
            }

            cnt++;

            if (child->sym == def_sym) {
                def = cnt;
                printf("%*c", indent, '>');
            } else {
                printf("%*c", indent, ' ');
            }

            printf(" %d. %s", cnt, _(menu_get_prompt(child)));

            if (child->sym->name) {
                printf(" (%s)", child->sym->name);
            }

            if (!sym_has_value(child->sym)) {
                printf(" (NEW)");
            }

            printf("\n");
        }

        printf(_("%*schoice"), indent - 1, "");

        if (cnt == 1) {
            printf("[1]: 1\n");
            goto conf_childs;
        }

        printf("[1-%d", cnt);

        if (menu_has_help(menu)) {
            printf("?");
        }

        printf("]: ");

        switch (input_mode) {
            case ask_new:
            case ask_silent:
                if (!is_new) {
                    cnt = def;
                    printf("%d\n", cnt);
                    break;
                }

            case ask_all:
                fflush(stdout);
                ret = fgets(line, 128, stdin);
                (void)ret;
                strip(line);

                if (line[0] == '?') {
                    printf("\n%s\n", get_help(menu));
                    continue;
                }

                if (!line[0]) {
                    cnt = def;
                } else if (isdigit(line[0])) {
                    cnt = atoi(line);
                } else {
                    continue;
                }

                break;

            default:
                break;
        }

    conf_childs:

        for (child = menu->list; child; child = child->next) {
            if (!child->sym || !menu_is_visible(child)) {
                continue;
            }

            if (!--cnt) {
                break;
            }
        }

        if (!child) {
            continue;
        }

        if (line[strlen(line) - 1] == '?') {
            printf("\n%s\n", get_help(child));
            continue;
        }

        sym_set_choice_value(sym, child->sym);

        for (child = child->list; child; child = child->next) {
            indent += 2;
            conf(child);
            indent -= 2;
        }

        return 1;
    }
}

/**
 * @brief 深度优先递归询问一个菜单子树：按符号类型分派到三个提问函数
 *
 * @details 不可见菜单直接返回。提示属性分派：`P_MENU` 在 `ask_silent` 且
 *          不是 rootEntry 时整体转交 `check_conf()` 扫描；否则与
 *          `P_COMMENT` 一样打印 "`* 提示语 *`" 分节头（依赖 fall-through）。
 *          有符号时：choice 交 `conf_choice()`，容器为 mod 时仍需下钻子菜单；
 *          `S_INT`/`S_HEX`/`S_STRING` 交 `conf_string()`；其余（布尔/三态）
 *          交 `conf_sym()`。无符号则直接下钻子列表；带符号的层进入子列表
 *          时 `indent` ±2 缩进。
 *
 * @param[in] menu 当前菜单节点（递归入口为 `&rootmenu`）
 */
static void conf(struct menu *menu)
{
    struct symbol   *sym;
    struct property *prop;
    struct menu     *child;

    if (!menu_is_visible(menu)) {
        return;
    }

    sym  = menu->sym;
    prop = menu->prompt;

    if (prop) {
        const char *prompt;

        switch (prop->type) {
            case P_MENU:
                if (input_mode == ask_silent && rootEntry != menu) {
                    check_conf(menu);
                    return;
                }

            case P_COMMENT:
                prompt = menu_get_prompt(menu);

                if (prompt) {
                    printf("%*c\n%*c %s\n%*c\n", indent, '*', indent, '*', _(prompt), indent, '*');
                }

            default:;
        }
    }

    if (!sym) {
        goto conf_childs;
    }

    if (sym_is_choice(sym)) {
        conf_choice(menu);

        if (sym->curr.tri != mod) {
            return;
        }

        goto conf_childs;
    }

    switch (sym->type) {
        case S_INT:
        case S_HEX:
        case S_STRING:
            conf_string(menu);
            break;

        default:
            conf_sym(menu);
            break;
    }

conf_childs:

    if (sym) {
        indent += 2;
    }

    for (child = menu->list; child; child = child->next) {
        conf(child);
    }

    if (sym) {
        indent -= 2;
    }
}

/**
 * @brief 静默模式下递归扫描子树，把仍无值且可改的符号拉回 `conf()` 重新询问
 *
 * @details 命中 "`!sym_has_value()` 且（可改，或 choice 且当前为 yes）" 的
 *          符号时：首轮打印 "* Restart config... *" 分隔头，把该符号所在的
 *          最近 P_MENU 父菜单（`menu_get_parent_menu()`）存入 `rootEntry`
 *          并对其整体跑一遍 `conf()`；`conf_cnt` 计数供 `main()` 的外层
 *          do-while 迭代，直到一轮扫描不再产生新的询问为止。
 *
 * @param[in] menu 当前菜单节点
 */
static void check_conf(struct menu *menu)
{
    struct symbol *sym;
    struct menu   *child;

    if (!menu_is_visible(menu)) {
        return;
    }

    sym = menu->sym;

    if (sym && !sym_has_value(sym)) {
        if (sym_is_changable(sym) || (sym_is_choice(sym) && sym_get_tristate_value(sym) == yes)) {
            if (!conf_cnt++) {
                printf("*\n* Restart config...\n*\n");
            }

            rootEntry = menu_get_parent_menu(menu);
            conf(rootEntry);
        }
    }

    for (child = menu->list; child; child = child->next) {
        check_conf(child);
    }
}

/**
 * @brief `conf` 程序入口：解析命令行、读入配置、按模式取值或交互、最后写回
 *
 * @details 流程：`setlocale`/NLS 初始化 → `getopt` 解析 "`osS:dD:nmyrh`"
 *          设定 `input_mode`（`-s` 同时置 `sync_openconf`，即构建期
 *          silentoldconfig；`-S` 指定输出 defconfig；`-d`/`-D` 以默认配置
 *          为底；`-r` 用 `time(NULL)` 播种随机）→ `conf_parse()` 解析
 *          openconf 语法文件 → 读取底账：set_ 前缀各模式优先用
 *          `OPENCONF_ALLCONFIG` 环境变量指定的文件，否则按
 *          allno/allmod/allyes/allrandom.config、all.config 顺序回退；
 *          ask_ 前缀各模式走 `conf_read(NULL)` → 提问阶段：ask_new/ask_all
 *          从 `&rootmenu` 全量交互后 fall through 进 ask_silent 的
 *          `check_conf()` 收敛循环 → 写回：sync 模式 `conf_write()` 加
 *          `conf_write_autoconf()` 同时更新 .config 与 autoconf；
 *          ask_savedefconf 写 `defconfig_file`；其余仅 `conf_write(NULL)`。
 *
 * @param[in] ac 命令行参数个数
 * @param[in] av 命令行参数数组，`getopt` 后剩余首项为 openconf 输入文件
 * @return 正常结束返回 0；缺输入文件或读写失败直接 `exit(1)`
 *
 * @note `valid_stdin = isatty(0) && isatty(1) && isatty(2)` 赋值后从未被
 *       读取，tty 探测是死逻辑；`case ask_new/ask_all` 末尾有意
 *       fall through 到 `ask_silent`。属代码现状，本批仅登记不改。
 */
int main(int ac, char **av)
{
    int         opt;
    const char *name;
    struct stat tmpstat;

    setlocale(LC_ALL, "");
    bindtextdomain(OPENCONF_PACKAGE, OPENCONF_LOCALEDIR);
    textdomain(OPENCONF_PACKAGE);

    while ((opt = getopt(ac, av, "osS:dD:nmyrh")) != -1) {
        switch (opt) {
            case 'o':
                input_mode = ask_silent;
                break;

            case 's':
                input_mode    = ask_silent;
                sync_openconf = 1;
                break;

            case 'S':
                input_mode     = ask_savedefconf;
                defconfig_file = optarg;
                break;

            case 'd':
                input_mode = set_default;
                break;

            case 'D':
                input_mode     = set_default;
                defconfig_file = optarg;
                break;

            case 'n':
                input_mode = set_no;
                break;

            case 'm':
                input_mode = set_mod;
                break;

            case 'y':
                input_mode = set_yes;
                break;

            case 'r':
                input_mode = set_random;
                srand(time(NULL));
                break;

            case 'h':
                printf("See README for usage info\n");
                exit(0);
                break;

            default:
                fprintf(stderr, "See README for usage info\n");
                exit(1);
        }
    }

    if (ac == optind) {
        printf(_("%s: openconf file missing\n"), av[0]);
        exit(1);
    }

    name = av[optind];
    conf_parse(name);

    // zconfdump(stdout);
    if (sync_openconf) {
        name = getenv(OPENCONF_CONFIG_ENVNAME);

        if (!name || stat(name, &tmpstat)) {
            fprintf(
                stderr, "***\n"
                        "*** You have not yet configured!\n"
                        "*** (missing " OPENCONF_CONFIG_DEFAULT " file)\n"
                        "***\n"
                        "*** Please run some configurator (e.g. \"make oldconfig\" or\n"
                        "*** \"make menuconfig\" or \"make xconfig\").\n"
                        "***\n");
            exit(1);
        }
    }

    switch (input_mode) {
        case set_default:
            if (!defconfig_file) {
                defconfig_file = conf_get_default_confname();
            }

            if (conf_read(defconfig_file)) {
                printf(
                    "***\n"
                    "*** Can't find default configuration \"%s\"!\n"
                    "***\n",
                    defconfig_file);
                exit(1);
            }

            break;

        case ask_savedefconf:
        case ask_silent:
        case ask_all:
        case ask_new:
            conf_read(NULL);
            break;

        case set_no:
        case set_mod:
        case set_yes:
        case set_random:
            name = getenv(OPENCONF_ALLCONFIG_ENVNAME);

            if (name && !stat(name, &tmpstat)) {
                conf_read_simple(name, S_DEF_USER);
                break;
            }

            switch (input_mode) {
                case set_no:
                    name = OPENCONF_ALLCONFIG_ALLNO;
                    break;

                case set_mod:
                    name = OPENCONF_ALLCONFIG_ALLMOD;
                    break;

                case set_yes:
                    name = OPENCONF_ALLCONFIG_ALLYES;
                    break;

                case set_random:
                    name = OPENCONF_ALLCONFIG_ALLRANDOM;
                    break;

                default:
                    break;
            }

            if (!stat(name, &tmpstat)) {
                conf_read_simple(name, S_DEF_USER);
            } else if (!stat(OPENCONF_ALLCONFIG_ALL, &tmpstat)) {
                conf_read_simple(OPENCONF_ALLCONFIG_ALL, S_DEF_USER);
            }

            break;

        default:
            break;
    }

    if (sync_openconf) {
        if (conf_get_changed()) {
            name = getenv(OPENCONF_NOSILENTUPDATE_ENVNAME);

            if (name && *name) {
                fprintf(stderr, "\n*** configuration requires explicit update.\n\n");
                return 1;
            }
        }

        valid_stdin = isatty(0) && isatty(1) && isatty(2);
    }

    switch (input_mode) {
        case set_no:
            conf_set_all_new_symbols(def_no);
            break;

        case set_yes:
            conf_set_all_new_symbols(def_yes);
            break;

        case set_mod:
            conf_set_all_new_symbols(def_mod);
            break;

        case set_random:
            conf_set_all_new_symbols(def_random);
            break;

        case set_default:
            conf_set_all_new_symbols(def_default);
            break;

        case ask_new:
        case ask_all:
            rootEntry = &rootmenu;
            conf(&rootmenu);
            input_mode = ask_silent;

        /* fall through */
        case ask_silent:

            /* Update until a loop caused no more changes */
            do {
                conf_cnt = 0;
                check_conf(&rootmenu);
            } while (conf_cnt);

            break;

        case ask_savedefconf:
            break;
        default:
            break;
    }

    if (sync_openconf) {
        /* silentoldconfig is used during the build so we shall update autoconf.
         * All other commands are only used to generate a config.
         */
        if (conf_get_changed() && conf_write(NULL)) {
            fprintf(stderr, "\n*** Error during writing of the configuration.\n\n");
            exit(1);
        }

        if (conf_write_autoconf()) {
            fprintf(stderr, "\n*** Error during update of the configuration.\n\n");
            return 1;
        }
    } else if (input_mode == ask_savedefconf) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!defconfig_file) {
            fprintf(stderr, "\n*** Error no output defconfig file specified.\n\n");
            exit(1);
        }

        if (conf_write_defconfig(defconfig_file)) {
            fprintf(stderr, "\n*** Error during writing of the configuration.\n\n");
            exit(1);
        }
    } else {
        if (conf_write(NULL)) {
            fprintf(stderr, "\n*** Error during writing of the configuration.\n\n");
            exit(1);
        }
    }

    return 0;
}
