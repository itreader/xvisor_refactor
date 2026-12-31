/**
 * @file tools/openconf/menu.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file menu.c
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 菜单树的构建期装配与依赖收敛：把逐条语法动作落成 `struct menu` 节点并算出各属性的可见性
 *
 * @details 本文件不是独立编译单元：它被 yacc 生成的 zconf.tab.c 在文件末尾
 *          `#include`（见 zconf.y 尾部对 confdata.c/expr.c/symbol.c/menu.c 的
 *          包含），因此可以直接读写解析器序言里的 static 游标
 *          `current_menu`/`current_entry`，以及本文件声明的 `current_file`。
 *          工作分两个阶段：
 *          - 解析期（语法动作逐条调用）：`menu_init()` 复位游标；
 *            `menu_add_entry()`/`menu_end_entry()` 成对追加同层节点；
 *            `menu_add_menu()`/`menu_end_menu()` 下钻与回溯一层；
 *            `menu_add_dep()` 累加 `depends on`/`if` 条件；
 *            `menu_add_prop()` 及其三个包装挂上 prompt、`default`、`select`、
 *            `range` 等属性；`menu_check_dep()` 将裸 `m` 统一改写为
 *            `m && MODULES`；`menu_set_type()` 收口符号类型。
 *          - 收口期（`menu_finalize()` 自根递归一次）：把父节点依赖与子节点
 *            `dep` 相与并化简，再灌进每条属性的 `visible.expr`（非三态符号另
 *            经 `expr_trans_bool()` 化简）；`select` 反向登记到目标符号的
 *            `rev_dep`；choice 候选补 `SYMBOL_CHOICEVAL` 标志、追加 `P_CHOICE`
 *            链，并给「三态 choice 的非三态候选」补上 choice 取 y 的额外依赖；
 *            对无子节点的叶子条目沿 `next` 吞并后续依赖它的兄弟，对无标题文本
 *            的容器把子树上提扁平化；最后对未告警过的符号做 `sym_check_prop()`。
 *          前端只读接口 `menu_is_visible()`/`menu_get_prompt()`/
 *          `menu_get_parent_menu()`/`menu_has_help()`/`menu_get_help()` 供
 *          conf、mconf、gconf、qconf 遍历成品菜单树。
 *          本文件是构建期主机侧工具代码，不参与 hypervisor 运行期。
 *
 * @note `struct menu::flags` 的 `MENU_ROOT` 位在本文件（以及整个解析/收口流程）
 *       从未被置位，`rootmenu.flags` 恒为 0；只有 qconf.cc/gconf.c 在自己的界面
 *       镜像节点上读写该位。属代码现状，本批仅登记不改。
 */

#include <stdlib.h>
#include <string.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

struct menu          rootmenu; /**< 整棵菜单树的唯一根节点：静态零初始化，子节点从 `list` 挂下，`parent` 为 NULL */
static struct menu **last_entry_ptr; /**< 同层追加锚点：始终指向"下一个新节点应写入的指针槽"（某个 `next` 或某个 `list`） */

struct file *file_list;   /**< 已打开输入文件的链表头，由 util.c 的 `file_lookup()` 维护，本文件只定义不写入 */
struct file *current_file; /**< 解析器当前所在输入文件，`menu_add_entry()`/`prop_alloc()` 据此填节点的 `file` 定位信息 */

/**
 * @brief 针对一个菜单项输出带「文件:行号:warning:」前缀的配置告警
 *
 * @details 定位信息取自菜单项自身记录的 `menu->file`/`menu->lineno`（建节点时由
 *          解析器快照），因此告警指向语法文件中该条目的定义行而非当前解析位置；
 *          输出固定写往 stderr，末尾自行补换行，调用方的 `fmt` 不要自带换行。
 *
 * @param[in] menu 出问题的菜单项，必须已由 `menu_add_entry()` 关联到 `current_file`
 * @param[in] fmt  printf 风格的格式串，其后为可变参数
 *
 * @note 未判空即解引用 `menu->file`：由 `menu_init()` 复位得到的 `rootmenu`、以及
 *       任何 `file` 未填的节点一旦进入本函数就会崩溃。属代码现状，本批仅登记不改。
 */
void menu_warn(struct menu *menu, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d:warning: ", menu->file->name, menu->lineno);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

/**
 * @brief 针对一条符号属性输出带「文件:行号:warning:」前缀的配置告警
 *
 * @details 与 `menu_warn()` 唯一的区别是定位信息来源：这里取属性自己的
 *          `prop->file`/`prop->lineno`（由 `prop_alloc()` 在 `menu_add_prop()`
 *          调用时刻记录），用于 `default`/`select`/`range` 等子句自身的写法问题，
 *          而不是所属条目的定义行。
 *
 * @param[in] prop 出问题的属性
 * @param[in] fmt  printf 风格的格式串，其后为可变参数
 *
 * @note 同 `menu_warn()`：`prop->file` 未判空即解引用。属代码现状，本批仅登记不改。
 */
static void prop_warn(struct property *prop, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d:warning: ", prop->file->name, prop->lineno);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

/**
 * @brief 复位菜单树构建游标，把根节点当作当前条目与当前菜单
 *
 * @details 由 zconf.y 的 `conf_parse()` 在每次解析前调用一次：解析器游标
 *          `current_entry`/`current_menu`（定义在 zconf.tab.c 序言）指向
 *          `rootmenu`，同层追加锚点 `last_entry_ptr` 指向 `rootmenu.list`，
 *          于是第一条 `menu_add_entry()` 生成的节点成为根的第一个子节点。
 *          注意本函数不清 `rootmenu` 自身内容，重复调用（同一进程二次解析）
 *          会把上一次的整棵树作为新链的尾部继续挂着。
 */
void menu_init(void)
{
    current_entry = current_menu = &rootmenu;
    last_entry_ptr               = &rootmenu.list;
}

/**
 * @brief 在当前层追加一个新的菜单项节点，并把它设为「当前条目」
 *
 * @details 零分配一个 `struct menu`，记下关联符号、父节点（解析器游标
 *          `current_menu`）、所在文件与行号（`zconf_lineno()`），然后
 *          写入 `last_entry_ptr` 指向的指针槽并把锚点前移到该节点的 `next`，
 *          即 O(1) 尾部插入同层链表；最后把解析器游标 `current_entry` 指向新节点，
 *          后续的 `menu_add_dep()`/`menu_add_prop()` 都作用在它身上。
 *          纯 `comment`/`if` 容器条目以 `sym` 为 NULL 的方式建立。
 *
 * @param[in] sym 该条目关联的符号，可为 NULL（无符号的注释/菜单容器）
 *
 * @note `malloc()` 返回值未判空即 `memset`；节点也从不释放（一次解析、进程退出即回收）。
 *       属代码现状，本批仅登记不改。
 */
void menu_add_entry(struct symbol *sym)
{
    struct menu *menu;

    menu = malloc(sizeof(*menu));
    memset(menu, 0, sizeof(*menu));
    menu->sym       = sym;
    menu->parent    = current_menu;
    menu->file      = current_file;
    menu->lineno    = zconf_lineno();

    *last_entry_ptr = menu;
    last_entry_ptr  = &menu->next;
    current_entry   = menu;
}

/**
 * @brief 标记当前条目结束，本实现为空操作
 *
 * @details 节点已在 `menu_add_entry()` 时挂进同层链表，`last_entry_ptr` 也已前移到
 *          它的 `next`，所以"结束"不需要任何收尾动作；该函数只为语法文件提供
 *          成对的 `entry`/`end_entry` 锚点。`menu_add_menu()` 依赖这一约定：
 *          它先调用本函数，再把锚点改指到 `current_entry->list`。
 */
void menu_end_entry(void) {}

/**
 * @brief 把当前条目降格为容器并下钻一层，返回新的当前菜单
 *
 * @details 先 `menu_end_entry()` 完成同层挂链，再把追加锚点 `last_entry_ptr`
 *          改指到 `current_entry->list`——此后新建的条目都成为它的子节点；
 *          同时把解析器游标 `current_menu` 前移为该条目并返回它，供语法动作
 *          （`menu`/`menuconfig`/`choice` 起始处）保存配对用的指针。
 *          `menu->sym` 为 NULL 的纯 `menu` 容器同样走这条路径。
 *
 * @return 新的当前菜单，即刚下钻进去的 `current_entry`
 */
struct menu *menu_add_menu(void)
{
    menu_end_entry();
    last_entry_ptr      = &current_entry->list;
    return current_menu = current_entry;
}

/**
 * @brief 结束当前菜单层并回溯到父菜单
 *
 * @details 与 `menu_add_menu()` 配对（`endmenu`/`endchoice` 语法动作调用）：
 *          把追加锚点 `last_entry_ptr` 从「父的 `list`」改回「父的 `next`」，
 *          于是后续条目重新作为刚退出那一层的兄弟节点追加；解析器游标
 *          `current_menu` 沿 `parent` 上移一层。
 *          不修改 `current_entry`——它仍指向本层最后一个条目，`menu_set_type()`
 *          等随后的动作正是依赖这一点作用回该条目。
 *          已在根菜单时调用会把游标推到 `parent`（`rootmenu.parent` 为 NULL）。
 */
void menu_end_menu(void)
{
    last_entry_ptr = &current_menu->next;
    current_menu   = current_menu->parent;
}

/**
 * @brief 递归改写依赖表达式：把裸三态常量 `m` 约束成 `m && MODULES`
 *
 * @details 自顶向下遍历表达式树，只对 `E_NOT`（左子）、`E_OR`/`E_AND`（左右子）
 *          递归下钻；命中 `E_SYMBOL` 且符号为 `symbol_mod` 时，返回以原节点为
 *          左子、`MODULES` 符号为右子的新 `E_AND` 节点，从而在模块开关关闭时
 *          让取 `m` 的依赖整体降为 `no`。其它符号叶子与 `E_LESS`/`E_RANGE` 等
 *          类型原样返回，比较节点的左右符号不做检查。
 *          所有比较/常量叶子都不改写，因此化简只发生在依赖语义上。
 *
 * @param[in] e 依赖表达式根，允许为 NULL（表示无约束）
 * @return 改写后的表达式；除 `m` 叶子被包成新 `E_AND` 外，其余节点均为入参本身，
 *         调用方直接把返回值挂到 `menu->dep` 或 `prop->visible.expr` 上
 *
 * @note `modules_sym` 尚无默认符号时（未展开 `conf_parse()` 里的兜底
 *       `P_DEFAULT` 之前），`expr_alloc_symbol(modules_sym)` 会生成
 *       `left.sym` 为 NULL 的叶子，后续求值将解引用空指针。属代码现状，本批仅登记不改。
 */
struct expr *menu_check_dep(struct expr *e)
{
    if (!e) {
        return e;
    }

    switch (e->type) {
        case E_NOT:
            e->left.expr = menu_check_dep(e->left.expr);
            break;

        case E_OR:
        case E_AND:
            e->left.expr  = menu_check_dep(e->left.expr);
            e->right.expr = menu_check_dep(e->right.expr);
            break;

        case E_SYMBOL:

            /* change 'm' into 'm' && CONFIG_MODULES */
            if (e->left.sym == &symbol_mod) {
                return expr_alloc_and(e, expr_alloc_symbol(modules_sym));
            }

            break;

        default:
            break;
    }

    return e;
}

/**
 * @brief 把一条 `depends on`/`if` 条件累加到当前条目的依赖表达式上
 *
 * @details 先经 `menu_check_dep()` 改写裸 `m`，再与已有的 `current_entry->dep`
 *          用 `expr_alloc_and()` 相与（任一为空时返回另一个，NULL 视作恒真单位元），
 *          所以同一条目多次书写 `depends on` 是逻辑与关系。此处只记录本条目自身的
 *          依赖，父层依赖要等 `menu_finalize()` 才折叠进来。
 *
 * @param[in] dep 语法给出的依赖表达式，可为 NULL
 */
void menu_add_dep(struct expr *dep)
{
    current_entry->dep = expr_alloc_and(current_entry->dep, menu_check_dep(dep));
}

/**
 * @brief 确定「当前条目」符号的类型，只允许从 `S_UNKNOWN` 首次落地
 *
 * @details 三种情形：类型与现值相同则静默返回（同一符号重复书写同一类型是合法的）；
 *          现值为 `S_UNKNOWN` 就直接写入；否则视为重定义，用 `menu_warn()` 打印
 *          "type of ... redefined from ... to ..."，保留旧类型不改写。
 *          符号名缺失（choice 符号）时告警文本用 `"<choice>"` 占位，
 *          `sym_type_name()` 把 `S_*` 枚举转成 bool/tristate/int/hex/string 字面词。
 *          `menu_finalize()` 也借用本函数：以 choice 第一个已知类型的候选推断
 *          choice 本身的类型，再把其余候选统一成该类型。
 *
 * @param[in] type 期望的符号类型，取 `enum symbol_type` 值
 *
 * @note 未判空即解引用 `current_entry->sym`：对 `comment`/`menu` 这类无符号条目
 *       调用本函数会崩溃。属代码现状，本批仅登记不改。
 */
void menu_set_type(int type)
{
    struct symbol *sym = current_entry->sym;

    if (sym->type == type) {
        return;
    }

    if (sym->type == S_UNKNOWN) {
        sym->type = type;
        return;
    }

    menu_warn(
        current_entry, "type of '%s' redefined from '%s' to '%s'", sym->name ? sym->name : "<choice>", sym_type_name(sym->type), sym_type_name(type));
}

/**
 * @brief 为「当前条目」的属性表追加一条属性，并在带 prompt 时把它登记为条目标题
 *
 * @details 统一入口：`prop_alloc()` 在 `current_entry->sym` 的属性链尾部挂一个新
 *          `struct property`（符号为 NULL 的条目只建属性、不入链），随后
 *          填 `menu` 回指、`expr` 携带的表达式，`visible.expr` 取
 *          `menu_check_dep(dep)` 的改写结果——即该属性自己的显示条件。
 *          仅当传入 `prompt` 非空（prompt/comment/menu 标题）时才处理文本：
 *          前导空白逐字符跳过并告警 "leading whitespace ignored"；条目已有
 *          `prompt` 时告警 "prompt redefined" 但仍以后者覆盖标题；最后把
 *          `prop->text` 指向（可能已前移过的）prompt 字符串。
 *          `prop->text` 与 `expr`/`visible.expr` 都由本函数写入，调用方只负责
 *          提供语法原文。
 *
 * @param[in] type   属性类型，取 `enum prop_type` 值（`P_PROMPT`/`P_MENU`/`P_COMMENT`/
 *                   `P_DEFAULT`/`P_SELECT`/`P_RANGE`/`P_CHOICE` 等）
 * @param[in] prompt 标题文本，由语法层分配、本函数只保存指针不改写内容；
 *                   传 NULL 表示本属性不作为标题
 * @param[in] expr   属性携带的表达式（默认值条件、`select` 目标、`range` 端点等），可为 NULL
 * @param[in] dep    该属性的显示条件表达式，可为 NULL
 * @return 新建的属性节点
 */
struct property *menu_add_prop(enum prop_type type, char *prompt, struct expr *expr, struct expr *dep)
{
    struct property *prop = prop_alloc(type, current_entry->sym);

    prop->menu            = current_entry;
    prop->expr            = expr;
    prop->visible.expr    = menu_check_dep(dep);

    if (prompt) {
        if (isspace(*prompt)) {
            prop_warn(prop, "leading whitespace ignored");

            while (isspace(*prompt)) {
                prompt++;
            }
        }

        if (current_entry->prompt) {
            prop_warn(prop, "prompt redefined");
        }

        current_entry->prompt = prop;
    }

    prop->text = prompt;

    return prop;
}

/**
 * @brief 追加一条带标题文本的属性（`menu_add_prop()` 的 prompt 专用包装）
 *
 * @details 等价于 `menu_add_prop(type, prompt, NULL, dep)`：不带表达式，
 *          用于 `prompt`/`_tr`、`menu`、`comment` 这类只给标题的子句。
 *
 * @param[in] type   属性类型，通常为 `P_PROMPT`/`P_MENU`/`P_COMMENT`
 * @param[in] prompt 标题文本，所有权交给属性（本文件不改写、不释放）
 * @param[in] dep    标题的显示条件，可为 NULL
 * @return 新建的属性节点
 */
struct property *menu_add_prompt(enum prop_type type, char *prompt, struct expr *dep)
{
    return menu_add_prop(type, prompt, NULL, dep);
}

/**
 * @brief 追加一条携带任意表达式的属性（`menu_add_prop()` 的无标题包装）
 *
 * @details 等价于 `menu_add_prop(type, NULL, expr, dep)`：不设置条目标题，
 *          只把表达式登记进属性。典型调用是 `default` 的取值表达式与
 *          `range` 的 `E_RANGE` 端点表达式。
 *
 * @param[in] type 属性类型，如 `P_DEFAULT`/`P_RANGE`
 * @param[in] expr 属性携带的表达式
 * @param[in] dep  属性显示条件（`default`/`range` 后的 `if` 子句），可为 NULL
 */
void menu_add_expr(enum prop_type type, struct expr *expr, struct expr *dep)
{
    menu_add_prop(type, NULL, expr, dep);
}

/**
 * @brief 追加一条以单个符号为表达式的属性（`menu_add_prop()` 的符号专用包装）
 *
 * @details 内部先 `expr_alloc_symbol(sym)` 造一个 `E_SYMBOL` 叶子再交给
 *          `menu_add_prop()`。用于 `select`/`imply` 的目标符号、`default` 的
 *          裸符号取值，以及 `menu_finalize()` 给 choice 候选补登记的 `P_CHOICE`。
 *          属性显示条件 `dep` 传 NULL，即无条件生效。
 *
 * @param[in] type 属性类型，如 `P_SELECT`/`P_CHOICE`
 * @param[in] sym  作为表达式唯一操作数的符号
 * @param[in] dep  属性显示条件，本包装固定传 NULL
 */
void menu_add_symbol(enum prop_type type, struct symbol *sym, struct expr *dep)
{
    menu_add_prop(type, NULL, expr_alloc_symbol(sym), dep);
}

/**
 * @brief 处理 `option` 子句的三个令牌，把全局副作用登记到符号表/属性表
 *
 * @details 由语法层在 `option` 语句处调用，`token` 取 `T_OPT_` 前缀宏之一：
 *          - `T_OPT_MODULES`：在 `modules_sym` 上挂一条 `P_DEFAULT`，其表达式指向
 *            当前条目的符号，即宣告"该符号就是模块开关"；属性由 `prop_alloc()`
 *            追加，`conf_parse()` 之后若 `modules_sym->prop` 仍为空才会补默认值。
 *          - `T_OPT_DEFCONFIG_LIST`：把当前符号登记为 `sym_defconfig_list`，
 *            供 `conf_get_default_confname()` 展开 `$ARCH` 等回退文件；已有不同符号
 *            时走 `zconf_error()` 报 "trying to redefine defconfig symbol"（计入错误数、
 *            最终 `exit(1)`），同一符号重复声明则静默通过。
 *          - `T_OPT_ENV`：转调 `prop_add_env(arg)`（symbol.c），把符号与环境变量名
 *            绑定并追加 `P_ENV` 属性，`arg` 是不含 `$` 的变量名。
 *          其余 `token` 落入 `default` 分支被忽略。
 *
 * @param[in] token `T_OPT_MODULES`/`T_OPT_DEFCONFIG_LIST`/`T_OPT_ENV` 之一
 * @param[in] arg   语法给出的参数字符串，仅 `T_OPT_ENV` 使用，其余令牌未使用
 *
 * @note `T_OPT_ENV` 之外的分支从不读 `arg`，因此 `option modules`/
 *       `option defconfig_list` 书写 `= "x"` 形式的参数会被静默丢弃；
 *       三个令牌都要求 `current_entry->sym` 非空（`T_OPT_MODULES` 尤其明显），
 *       对 `comment` 条目调用会写入 NULL 关联。属代码现状，本批仅登记不改。
 */
void menu_add_option(int token, char *arg)
{
    struct property *prop;

    switch (token) {
        case T_OPT_MODULES:
            prop       = prop_alloc(P_DEFAULT, modules_sym);
            prop->expr = expr_alloc_symbol(current_entry->sym);
            break;

        case T_OPT_DEFCONFIG_LIST:
            if (!sym_defconfig_list) {
                sym_defconfig_list = current_entry->sym;
            } else if (sym_defconfig_list != current_entry->sym) {
                zconf_error("trying to redefine defconfig symbol");
            }

            break;

        case T_OPT_ENV:
            prop_add_env(arg);
            break;
        default:
            break;
    }
}

/**
 * @brief 判定 `range` 的一个端点符号对该符号而言是否可用
 *
 * @details 端点是已定类型的 `S_INT`/`S_HEX` 时直接通过（与 `sym` 同为数值型才可比）；
 *          端点类型仍是 `S_UNKNOWN`（多为常量字面符号）时，退一步用
 *          `sym_string_valid(sym, sym2->name)` 按 `sym` 的类型校验端点文本本身，
 *          等价于"端点写成字面量"的写法。
 *
 * @param[in] sym  被约束的 `range` 所属符号
 * @param[in] sym2 待判定的端点符号（`prop->expr` 的左或右子）
 * @return 端点合法返回 1（非 0），否则返回 0
 *
 * @note 调用点 `sym_check_prop()` 未校验 `prop->expr->type` 是否为 `E_RANGE`，
 *       直接把 `left.sym`/`right.sym` 交进来；若表达式是 `E_AND`/`E_OR` 等内部节点，
 *       这里读到的是被复用的子表达式指针，判定结果无意义。属代码现状，本批仅登记不改。
 */
static int menu_range_valid_sym(struct symbol *sym, struct symbol *sym2)
{
    return sym2->type == S_INT || sym2->type == S_HEX || (sym2->type == S_UNKNOWN && sym_string_valid(sym, sym2->name));
}

/**
 * @brief 逐条校验一个符号属性链上 `default`/`select`/`range` 三种子句的写法合法性
 *
 * @details 由 `menu_finalize()` 在每个符号首次收口时调用一次（靠
 *          `SYMBOL_WARNED` 标志去重），只做检查与告警、不修改任何属性：
 *          - `P_DEFAULT`：`S_STRING`/`S_INT`/`S_HEX` 符号的默认值必须是
 *            `E_SYMBOL` 叶子（裸符号名），写成复合表达式就告警；
 *          - `P_SELECT`：两侧都查类型——发起方必须是布尔/三态，
 *            目标符号（`prop_get_symbol()` 取 `expr` 指向的符号）只能是
 *            `S_UNKNOWN`/`S_BOOLEAN`/`S_TRISTATE`；
 *          - `P_RANGE`：只允许出现在 `S_INT`/`S_HEX` 符号上，且左右端点
 *            都需通过 `menu_range_valid_sym()`。
 *          其余属性类型落入 `default` 分支忽略。所有告警经 `prop_warn()`
 *          输出到 stderr，不影响错误计数，故不会中止解析。
 *
 * @param[in] sym 待校验的符号，其 `prop` 链已在解析期建好
 *
 * @note `P_DEFAULT` 分支的告警格式串拼接后为
 *       `"default for config symbol '%' must be a single symbol"`，其中的 `%'`
 *       不是有效转换说明，随行的 `sym->name` 实参被丢弃，告警里看不到符号名；
 *       同一分支还先解引用 `prop->expr` 未判空。属代码现状，本批仅登记不改。
 */
void sym_check_prop(struct symbol *sym)
{
    struct property *prop;
    struct symbol   *sym2;

    for (prop = sym->prop; prop; prop = prop->next) {
        switch (prop->type) {
            case P_DEFAULT:
                if ((sym->type == S_STRING || sym->type == S_INT || sym->type == S_HEX) && prop->expr->type != E_SYMBOL) {
                    prop_warn(
                        prop,
                        "default for config symbol '%'"
                        " must be a single symbol",
                        sym->name);
                }

                break;

            case P_SELECT:
                sym2 = prop_get_symbol(prop);

                if (sym->type != S_BOOLEAN && sym->type != S_TRISTATE) {
                    prop_warn(
                        prop,
                        "config symbol '%s' uses select, but is "
                        "not boolean or tristate",
                        sym->name);
                } else if (sym2->type != S_UNKNOWN && sym2->type != S_BOOLEAN && sym2->type != S_TRISTATE) {
                    prop_warn(
                        prop,
                        "'%s' has wrong type. 'select' only "
                        "accept arguments of boolean and "
                        "tristate type",
                        sym2->name);
                }

                break;

            case P_RANGE:
                if (sym->type != S_INT && sym->type != S_HEX) {
                    prop_warn(
                        prop, "range is only allowed "
                              "for int or hex symbols");
                }

                if (!menu_range_valid_sym(sym, prop->expr->left.sym) || !menu_range_valid_sym(sym, prop->expr->right.sym)) {
                    prop_warn(prop, "range is invalid");
                }

                break;

            default:;
        }
    }
}

/**
 * @brief 递归收口以 `parent` 为根的菜单子树：折叠依赖、算出可见性、补反向依赖并整理 choice
 *
 * @details 解析结束后由 `conf_parse()` 从 `&rootmenu` 调用一次，分四段执行。
 *
 *          1. 有子节点时先确定父级依赖 `parentdep`：choice 容器用符号自身
 *             （子项可见性等价于"该 choice 被选中"）；否则优先取条目标题的
 *             `visible.expr`，再退到 `parent->dep`。choice 若类型未知，先扫
 *             第一个已知类型的候选推断类型，再把其余候选补齐——两处都借用
 *             `menu_set_type()`，故临时改写解析器游标 `current_entry`。
 *          2. 逐个子节点做依赖折叠：menu->dep = expr_eliminate_dups(expr_transform(menu->dep)
 *             && parentdep)；随后遍历该子节点符号的属性链（无符号时只处理其标题属性），
 *             把 `prop->visible.expr` 同样折叠成"父依赖 && 自身条件"，非三态符号再过一遍
 *             `expr_trans_bool()` 把 `!= 'n'` 化简为裸符号；`P_SELECT` 属性在此把
 *             "本符号 && 该可见性"或进目标符号的 `rev_dep.expr`，形成反向依赖。
 *             处理完当前层再对每个子节点递归本函数（自顶向下，依赖逐层累积）。
 *          3. 无子节点但有符号时做"兄弟吞并"：以 `parent` 标题的可见性（`!= 'n'`
 *             展开后再变换）为基准 `basedep`，沿 `parent->next` 逐个检查后继——
 *             其依赖不含本符号就停止；依赖已"以本符号为前提"（`expr_depends_symbol()`）
 *             就直接收编；否则把它变换后与 `basedep` 求差，剩余非恒真说明它还依赖
 *             别的东西，也停止。收编的节点被整段挂到 `parent->list` 尾部，
 *             这就是 choice 值/`---help---` 之类"写在外面的后续条目"归位的地方。
 *          4. 收尾整理：对本层每个子节点，若父是 choice 而子节点符号还不是候选值，
 *             就补 `SYMBOL_CHOICEVAL`、要求它必须有标题、禁止自带 `default`、
 *             并检查它的 prompt 是否用在别的 choice 组里；三态 choice 的非三态候选
 *             额外 AND 上"choice == y"，并把这个条件重新传播到它的各属性可见性上，
 *             最后用 `P_CHOICE` 属性（沿 `E_LIST` 左链走到尾部）把候选追加进 choice 列表。
 *             没有标题文本（或文本为空）的容器把整棵子树上提一层，接到 `parent` 名下。
 *          末了对该符号做一次 `sym_check_prop()` 并置 `SYMBOL_WARNED`（无类型、
 *          choice 缺标题都在这里告警一次），非 optional 符号若有标题，则把
 *          "标题可见性 && m"或进它自己的 `rev_dep`——依赖只满足到 `m` 时该符号被强制成模块。
 *
 * @param[in,out] parent 子树根节点；其 `list` 结构、各后代的 `dep`、各属性的
 *                       `visible.expr` 以及相关符号的 `rev_dep`/`flags` 都被就地改写
 *
 * @note 递归深度等于菜单嵌套深度且无环保护；属性链按 `prop->menu == menu` 过滤，
 *       同一符号在多处出现时其属性被最先到达的那处菜单定型。
 *       `expr_copy(parentdep)`/`expr_copy(basedep)` 反复拷贝表达式树但从不释放旧节点，
 *       属一次性的构建期泄漏。第 3 段的 `goto next` 跨过了 `dep2` 分配，
 *       靠标签后的 `menu_finalize()` 继续执行——控制流较难核对。
 *       属代码现状，本批仅登记不改。
 */
void menu_finalize(struct menu *parent)
{
    struct menu     *menu, *last_menu;
    struct symbol   *sym;
    struct property *prop;
    struct expr     *parentdep, *basedep, *dep, *dep2, **ep;

    sym = parent->sym;

    if (parent->list) {
        if (sym && sym_is_choice(sym)) {
            if (sym->type == S_UNKNOWN) {
                /* find the first choice value to find out choice type */
                current_entry = parent;

                for (menu = parent->list; menu; menu = menu->next) {
                    if (menu->sym && menu->sym->type != S_UNKNOWN) {
                        menu_set_type(menu->sym->type);
                        break;
                    }
                }
            }

            /* set the type of the remaining choice values */
            for (menu = parent->list; menu; menu = menu->next) {
                current_entry = menu;

                if (menu->sym && menu->sym->type == S_UNKNOWN) {
                    menu_set_type(sym->type);
                }
            }

            parentdep = expr_alloc_symbol(sym);
        } else if (parent->prompt) {
            parentdep = parent->prompt->visible.expr;
        } else {
            parentdep = parent->dep;
        }

        for (menu = parent->list; menu; menu = menu->next) {
            basedep   = expr_transform(menu->dep);
            basedep   = expr_alloc_and(expr_copy(parentdep), basedep);
            basedep   = expr_eliminate_dups(basedep);
            menu->dep = basedep;

            if (menu->sym) {
                prop = menu->sym->prop;
            } else {
                prop = menu->prompt;
            }

            for (; prop; prop = prop->next) {
                if (prop->menu != menu) {
                    continue;
                }

                dep = expr_transform(prop->visible.expr);
                dep = expr_alloc_and(expr_copy(basedep), dep);
                dep = expr_eliminate_dups(dep);

                if (menu->sym && menu->sym->type != S_TRISTATE) {
                    dep = expr_trans_bool(dep);
                }

                prop->visible.expr = dep;

                if (prop->type == P_SELECT) {
                    struct symbol *es = prop_get_symbol(prop);
                    es->rev_dep.expr  = expr_alloc_or(es->rev_dep.expr, expr_alloc_and(expr_alloc_symbol(menu->sym), expr_copy(dep)));
                }
            }
        }

        for (menu = parent->list; menu; menu = menu->next) {
            menu_finalize(menu);
        }
    } else if (sym) {
        basedep   = parent->prompt ? parent->prompt->visible.expr : NULL;
        basedep   = expr_trans_compare(basedep, E_UNEQUAL, &symbol_no);
        basedep   = expr_eliminate_dups(expr_transform(basedep));
        last_menu = NULL;

        for (menu = parent->next; menu; menu = menu->next) {
            dep = menu->prompt ? menu->prompt->visible.expr : menu->dep;

            if (!expr_contains_symbol(dep, sym)) {
                break;
            }

            if (expr_depends_symbol(dep, sym)) {
                goto next;
            }

            dep  = expr_trans_compare(dep, E_UNEQUAL, &symbol_no);
            dep  = expr_eliminate_dups(expr_transform(dep));
            dep2 = expr_copy(basedep);
            expr_eliminate_eq(&dep, &dep2);
            expr_free(dep);

            if (!expr_is_yes(dep2)) {
                expr_free(dep2);
                break;
            }

            expr_free(dep2);
        next:
            menu_finalize(menu);
            menu->parent = parent;
            last_menu    = menu;
        }

        if (last_menu) {
            parent->list    = parent->next;
            parent->next    = last_menu->next;
            last_menu->next = NULL;
        }
    }

    for (menu = parent->list; menu; menu = menu->next) {
        if (sym && sym_is_choice(sym) && menu->sym && !sym_is_choice_value(menu->sym)) {
            current_entry = menu;
            menu->sym->flags |= SYMBOL_CHOICEVAL;

            if (!menu->prompt) {
                menu_warn(menu, "choice value must have a prompt");
            }

            for (prop = menu->sym->prop; prop; prop = prop->next) {
                if (prop->type == P_DEFAULT) {
                    prop_warn(
                        prop, "defaults for choice "
                              "values not supported");
                }

                if (prop->menu == menu) {
                    continue;
                }

                if (prop->type == P_PROMPT && prop->menu->parent->sym != sym) {
                    prop_warn(prop, "choice value used outside its choice group");
                }
            }

            /* Non-tristate choice values of tristate choices must
             * depend on the choice being set to Y. The choice
             * values' dependencies were propagated to their
             * properties above, so the change here must be re-
             * propagated.
             */
            if (sym->type == S_TRISTATE && menu->sym->type != S_TRISTATE) {
                basedep   = expr_alloc_comp(E_EQUAL, sym, &symbol_yes);
                menu->dep = expr_alloc_and(basedep, menu->dep);

                for (prop = menu->sym->prop; prop; prop = prop->next) {
                    if (prop->menu != menu) {
                        continue;
                    }

                    prop->visible.expr = expr_alloc_and(expr_copy(basedep), prop->visible.expr);
                }
            }

            menu_add_symbol(P_CHOICE, sym, NULL);
            prop = sym_get_choice_prop(sym);

            for (ep = &prop->expr; *ep; ep = &(*ep)->left.expr) {
            }

            *ep              = expr_alloc_one(E_LIST, NULL);
            (*ep)->right.sym = menu->sym;
        }

        if (menu->list && (!menu->prompt || !menu->prompt->text)) {
            for (last_menu = menu->list;; last_menu = last_menu->next) {
                last_menu->parent = parent;

                if (!last_menu->next) {
                    break;
                }
            }

            last_menu->next = menu->next;
            menu->next      = menu->list;
            menu->list      = NULL;
        }
    }

    if (sym && !(sym->flags & SYMBOL_WARNED)) {
        if (sym->type == S_UNKNOWN) {
            menu_warn(parent, "config symbol defined without type");
        }

        if (sym_is_choice(sym) && !parent->prompt) {
            menu_warn(parent, "choice must have a prompt");
        }

        /* Check properties connected to this symbol */
        sym_check_prop(sym);
        sym->flags |= SYMBOL_WARNED;
    }

    if (sym && !sym_is_optional(sym) && parent->prompt) {
        sym->rev_dep.expr = expr_alloc_or(sym->rev_dep.expr, expr_alloc_and(parent->prompt->visible.expr, expr_alloc_symbol(&symbol_mod)));
    }
}

/**
 * @brief 判断菜单项在当前配置下是否需要显示给前端
 *
 * @details 先决条件是条目必须有标题属性（`menu->prompt`），否则永远不可见。
 *          有符号时调 `sym_calc_value()` 触发求值，可见性直接取符号属性链上算好的
 *          `prompt->visible.tri`（不重算表达式）；无符号的纯容器则就地
 *          `expr_calc_value(prompt->visible.expr)` 并回写 `visible.tri`。
 *          可见性非 `no` 即返回 true。否则还有一次"补救"：当自身取值为
 *          `yes`/`mod`（即被 `select` 强制打开）时，只要任一子项可见也算可见——
 *          这保证依赖未满足却仍被选中的符号不会整体消失，前端还能进去看到子项。
 *
 * @param[in] menu 待判定的菜单项
 * @return 需要显示返回 true，否则返回 false
 *
 * @note `menu->prompt` 为空时提前返回，因此无标题的 `comment`/容器条目永远不可见，
 *       其子项要靠前端的 `build_conf()` 递归另行处理；有符号分支依赖
 *       `sym_calc_value()` 恰好把值写进 `menu->prompt->visible.tri`，
 *       若同一符号在别处有另一条 prompt 属性，这里读到的仍是指向本条目的那一条。
 *       属代码现状，本批仅登记不改。
 */
bool menu_is_visible(struct menu *menu)
{
    struct menu   *child;
    struct symbol *sym;
    tristate       visible;

    if (!menu->prompt) {
        return false;
    }

    sym = menu->sym;

    if (sym) {
        sym_calc_value(sym);
        visible = menu->prompt->visible.tri;
    } else {
        visible = menu->prompt->visible.tri = expr_calc_value(menu->prompt->visible.expr);
    }

    if (visible != no) {
        return true;
    }

    if (!sym || sym_get_tristate_value(menu->sym) == no) {
        return false;
    }

    for (child = menu->list; child; child = child->next) {
        if (menu_is_visible(child)) {
            return true;
        }
    }

    return false;
}

/**
 * @brief 取菜单项用于界面显示的标题文本
 *
 * @details 优先返回标题属性自带的文本（`menu->prompt->text`，即语法里的
 *          prompt/menu/comment 字符串，可能已翻译）；没有标题属性但关联了符号时
 *          退回报符号名；两者都没有则返回 NULL。注意符号名的兜底意味着
 *          `menuconfig` 项在没有 prompt 时仍能显示成 `CONFIG_XXX`。
 *
 * @param[in] menu 目标菜单项
 * @return 只读字符串，所有权属于属性或符号，调用方不得释放；无标题且无符号返回 NULL
 */
const char *menu_get_prompt(struct menu *menu)
{
    if (menu->prompt) {
        return menu->prompt->text;
    } else if (menu->sym) {
        return menu->sym->name;
    }

    return NULL;
}

/**
 * @brief 取整棵菜单树的根节点
 *
 * @details 实现直接返回全局 `rootmenu` 的地址，与传入节点在树中的位置无关，
 *          因此前端可用任意菜单项（包括 `NULL` 以外的任何节点）拿到根；
 *          界面侧常借它判断"是否已在顶层"。
 *
 * @param[in] menu 树中任一菜单项，当前未使用
 * @return 恒为 `&rootmenu`
 */
struct menu *menu_get_root_menu(struct menu *menu)
{
    return &rootmenu;
}

/**
 * @brief 沿 `parent` 上溯，找到把该节点作为独立窗口展示的那一层菜单容器
 *
 * @details 从入参节点开始逐级向上，判据是"该节点自身标题属性的类型是
 *          `P_MENU`"（即语法层的 `menu`/`menuconfig`），命中即停；
 *          到达 `rootmenu` 时循环退出，于是返回值要么是某个菜单容器、
 *          要么就是根。标题缺失的节点其类型按 0（`P_UNKNOWN`）处理，
 *          不会被误认成菜单容器。前端用它决定 `<Enter>` 进入哪个菜单，
 *          以及"返回上级"该跳到哪一层。
 *
 * @param[in] menu 起始菜单项，函数内部逐步上移，调用者的指针不受影响
 * @return 最近的父级菜单容器；无容器时为 `&rootmenu`
 *
 * @note 入参本身也可能被返回（它就是 `P_MENU` 容器时），调用方需自行排除自身。
 *       属代码现状，本批仅登记不改。
 */
struct menu *menu_get_parent_menu(struct menu *menu)
{
    enum prop_type type;

    for (; menu != &rootmenu; menu = menu->parent) {
        type = menu->prompt ? menu->prompt->type : 0;

        if (type == P_MENU) {
            break;
        }
    }

    return menu;
}

/**
 * @brief 判断菜单项是否自带 `---help---` 帮助文本
 *
 * @details 判据只有一个：解析期 `help` 语句把去公共缩进后的文本写进了
 *          `menu->help`（zconf.y 的 help 规则），非 NULL 即视为有帮助。
 *          与符号无关，因此纯容器条目只要写了 help 也算有。
 *          前端先调本函数再调 `menu_get_help()`，避免拿到空串。
 *
 * @param[in] menu 目标菜单项
 * @return 有 help 文本返回 true，否则返回 false
 */
bool menu_has_help(struct menu *menu)
{
    return menu->help != NULL;
}

/**
 * @brief 取菜单项的帮助文本，无帮助时返回空串
 *
 * @details 返回 `menu->help`（解析期已去掉公共缩进的原文，未经翻译，
 *          前端若需 NLS 由调用方套 `_()`）；`menu->help` 为 NULL 时返回
 *          字面量空串而非 NULL，使调用方可无条件 `printf`/`str_append`。
 *          与 `menu_has_help()` 配对使用：后者判"有没有"，本函数取"是什么"。
 *
 * @param[in] menu 目标菜单项
 * @return 只读帮助文本，无 help 时为 `""`；指向语法文件分配的缓冲，调用方不得释放
 */
const char *menu_get_help(struct menu *menu)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (menu->help) {
        return menu->help;
    } else {
        return "";
    }
}
