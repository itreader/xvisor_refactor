/**
 * @file tools/openconf/symbol.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file symbol.c
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 配置符号表：符号注册与查找、属性挂载、取值读写与依赖检查
 *
 * @details `struct symbol` 是配置语言里一个 `config`/`choice` 项（或 `y`/`m`/`n` 常量）
 *          的运行时表示：按名字哈希进 `symbol_hash[]`（`sym_lookup()`/`sym_find()`/
 *          `sym_re_search()`），其 `struct property` 链表挂载 `prompt`/`default`/
 *          `select`/`choice`/`range`/`env` 等子句（`prop_alloc()`/`prop_get_symbol()`/
 *          `prop_get_type_name()`）。
 *          求值核心是 `sym_calc_value()`：先 `sym_calc_visibility()` 算出可见性与被
 *          `select` 选中的 `rev_dep`，再按 `sym_get_type()` 取用户值/默认值合成 `curr`，
 *          用 `sym_validate_range()` 夹取 `int`/`hex`，最后比较新旧值决定是否置
 *          `SYMBOL_CHANGED`；对 `choice` 还会递归 `sym_calc_choice()` 选出可见的取值。
 *          取值接口分三组：三值 `sym_tristate_within_range()`/`sym_set_tristate_value()`/
 *          `sym_toggle_tristate_value()`；字符串 `sym_string_valid()`/
 *          `sym_string_within_range()`/`sym_set_string_value()`；读取
 *          `sym_get_string_value()`/`sym_get_string_default()`。
 *          `sym_check_deps()` 及其静态辅助在解析期沿依赖树检测环。
 *          本文件是构建期主机侧代码，只在 openconf/mconf 等配置工具里运行，
 *          不参与 hypervisor 自身运行期。
 */

#include <ctype.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

/** @name 内置常量符号
 * @{
 * `sym_lookup()`/`sym_find()` 在 `name` 为单字符 `y`/`m`/`n` 时直接返回这三个静态对象，
 * 配置表达式里的字面量 `y`/`m`/`n` 也指向它们，因此比较符号身份时可用指针相等判断。
 * 它们都带 `SYMBOL_CONST`，`curr` 已预置为确定值，故 `sym_calc_value()` 不会重算。
 */
struct symbol symbol_yes =
                  {
                      .name  = "y",
                      .curr  = {"y", yes},
                      .flags = SYMBOL_CONST | SYMBOL_VALID,
},
              symbol_mod =
                  {
                      .name  = "m",
                      .curr  = {"m", mod},
                      .flags = SYMBOL_CONST | SYMBOL_VALID,
},
              symbol_no =
                  {
                      .name  = "n",
                      .curr  = {"n", no},
                      .flags = SYMBOL_CONST | SYMBOL_VALID,
},
              symbol_empty = {
                  .name  = "",
                  .curr  = {"", no},
                  .flags = SYMBOL_VALID,
};
/**@}*/

/** @name 符号表全局句柄
 * @{
 */
struct symbol *sym_defconfig_list; /**< `mainmenu`/defconfig 列表所指向的符号，由 `option defconfig_list` 在 `menu.c` 设定；本文件未直接使用 */
struct symbol *modules_sym;        /**< `MODULES`/模块开关对应的符号，由 `zconf.tab.c` 用 `sym_lookup(NULL, 0)` 建立；`sym_clear_all_valid()`/`sym_get_string_default()` 读取其 `curr.tri` */
tristate       modules_val;        /**< 缓存 `modules_sym->curr.tri`；`sym_get_type()`/`sym_calc_visibility()` 据此把 `S_TRISTATE` 退化成 `S_BOOLEAN`（模块关闭时 `m` 等同 `y`） */

struct expr *sym_env_list; /**< 所有带 `P_ENV` 属性的符号串成的 `E_LIST` 链表，`prop_add_env()` 在表头插入新项 */
/**@}*/

/**
 * @brief 为符号追加一条以字符串常量求值的 `P_DEFAULT` 属性
 *
 * @details 经 `prop_alloc(P_DEFAULT, sym)` 建属性并挂到 `sym->prop` 链表尾，
 *          再用 `sym_lookup(def, SYMBOL_CONST)` 把字符串当作常量符号名查出（查不到即
 *          新建），包装成 `E_SYMBOL` 赋给 `prop->expr`。`sym_calc_value()` 求默认值时
 *          即读取这条 `expr`。
 *          调用方持有 `sym`（归符号表所有），`def` 内容被复制为新符号名，可即时释放。
 *
 * @param[in] sym 目标符号，非 NULL（`prop_alloc()` 会解引用它挂链表）
 * @param[in] def 默认值字符串，按常量符号名解释，如 `"y"`/`"0x10"`/其它符号名
 */
void sym_add_default(struct symbol *sym, const char *def)
{
    struct property *prop = prop_alloc(P_DEFAULT, sym);

    prop->expr            = expr_alloc_symbol(sym_lookup(def, SYMBOL_CONST));
}

/**
 * @brief 从宿主环境变量播种内置符号（目前只有 `VERSION`）
 *
 * @details 用文件内 `static bool inited` 保证只执行一次；读取 `getenv("VERSION")`，
 *          若存在则 `sym_lookup("VERSION", 0)` 取/建符号，标成 `S_STRING | SYMBOL_AUTO`
 *          并 `sym_add_default()` 把环境变量值写成默认值。`SYMBOL_AUTO` 让
 *          `sym_calc_value()` 末尾清掉 `SYMBOL_WRITE`，从而该值只在配置文件里按需要写出。
 *          在 `zconfparse()` 之前由 `conf.c`/`mconf.c`/`gconf.c` 调用。
 */
void sym_init(void)
{
    struct symbol *sym;
    char          *p;
    static bool    inited = false;

    if (inited) {
        return;
    }

    inited = true;

    p      = getenv("VERSION");

    if (p) {
        sym       = sym_lookup("VERSION", 0);
        sym->type = S_STRING;
        sym->flags |= SYMBOL_AUTO;
        sym_add_default(sym, p);
    }
}

/**
 * @brief 取符号在 UI/配置文件里实际生效的类型
 *
 * @details 直接返回 `sym->type`，但把 `S_TRISTATE` 在两种情况下降级为 `S_BOOLEAN`：
 *          - 该符号是 choice 取值且完全可见（`visible == yes`）——此时模块态无意义；
 *          - 全局 `modules_val == no`（模块支持被关闭）——`m` 等同 `y`。
 *          其余类型（`S_INT`/`S_HEX`/`S_STRING`/`S_UNKNOWN`/`S_OTHER`）原样返回。
 *          与 `sym->type` 不同，本函数反映求值上下文，调用方（`mconf.c`/`conf.c`/
 *          `gconf.c`）用它决定渲染控件与是否接受 `m`。
 *
 * @param[in] sym 待查询符号，不可为 NULL（直接读 `sym->type`/`sym->visible`）
 * @return 实际生效的 `enum symbol_type`
 */
enum symbol_type sym_get_type(struct symbol *sym)
{
    enum symbol_type type = sym->type;

    if (type == S_TRISTATE) {
        if (sym_is_choice_value(sym) && sym->visible == yes) {
            type = S_BOOLEAN;
        } else if (modules_val == no) {
            type = S_BOOLEAN;
        }
    }

    return type;
}

/**
 * @brief 把符号类型枚举翻译成可读英文名
 *
 * @details `S_BOOLEAN`→`"boolean"`、`S_TRISTATE`→`"tristate"`、`S_INT`→`"integer"`、
 *          `S_HEX`→`"hex"`、`S_STRING`→`"string"`、`S_UNKNOWN`→`"unknown"`；
 *          `S_OTHER`（及任何越界值）落到末尾返回 `"???"`。返回的都是字符串字面量，
 *          调用方（`menu.c` 的类型重定义告警、`qconf.cc` 的过滤打印）不得释放。
 *
 * @param[in] type 符号类型
 * @return 只读的英文类型名
 */
const char *sym_type_name(enum symbol_type type)
{
    switch (type) {
        case S_BOOLEAN:
            return "boolean";

        case S_TRISTATE:
            return "tristate";

        case S_INT:
            return "integer";

        case S_HEX:
            return "hex";

        case S_STRING:
            return "string";

        case S_UNKNOWN:
            return "unknown";

        case S_OTHER:
            break;
        default:
            break;
    }

    return "???";
}

/**
 * @brief 取符号的 choice 属性（`P_CHOICE`）
 *
 * @details 用 `for_all_choices()` 遍历 `sym->prop`，返回第一个 `P_CHOICE` 属性即止。
 *          `menu.c` 在 finalize 阶段给 choice 主符号建且只建一条 `P_CHOICE`，其
 *          `prop->expr` 是 `E_LIST`，串联全部 choice 取值，`prop_get_symbol()` 取回
 *          元素符号。返回值指向符号自己持有的属性，所有权不转移。
 *
 * @param[in] sym 待查询符号
 * @return 首个 `P_CHOICE` 属性；不存在返回 NULL
 */
struct property *sym_get_choice_prop(struct symbol *sym)
{
    struct property *prop;

    for_all_choices(sym, prop) return prop;
    return NULL;
}

/**
 * @brief 取符号的环境变量属性（`P_ENV`）
 *
 * @details 用 `for_all_properties(sym, prop, P_ENV)` 遍历属性链，返回第一个 `P_ENV`。
 *          仅 `option env="NAME"` 声明的符号带此属性，`prop->expr` 是
 *          `expr_alloc_symbol(sym_lookup(NAME, SYMBOL_CONST))`，即用一个常量符号名编码
 *          环境变量名；`confdata.c`/`util.c`/`gconf.c` 据此导出 `CONFIG_*=<env>` 或读取
 *          宿主环境。多条 `P_ENV` 时返回链上首条。返回值归符号所有。
 *
 * @param[in] sym 待查询符号
 * @return 首个 `P_ENV` 属性；符号未声明 `option env` 时返回 NULL
 */
struct property *sym_get_env_prop(struct symbol *sym)
{
    struct property *prop;

    for_all_properties(sym, prop, P_ENV) return prop;
    return NULL;
}

/**
 * @brief 取当前可见的首条默认值属性（`P_DEFAULT`）
 *
 * @details 用 `for_all_defaults()` 按属性链顺序（即 `.conf` 里 `default` 的书写次序）
 *          逐条 `expr_calc_value(prop->visible.expr)` 重算可见性三值，返回第一条
 *          `visible.tri != no` 的 `P_DEFAULT`。`menu.c` 在 finalize 阶段已把 `default`
 *          的 `if` 条件移入 `prop->visible.expr`，故此处可见性即该条件成立与否。
 *          因依赖可能变化，每次调用都会刷新 `prop->visible.tri`，**不是只读**操作。
 *          `sym_calc_value()` 取默认值、`gconf.c` 显示「当前默认」都依赖它；返回值归
 *          符号所有，默认值的符号经 `prop_get_symbol(prop)` 取 `prop->expr->left.sym`。
 *
 * @param[in] sym 待查询符号
 * @return 第一条可见的 `P_DEFAULT`；全部不可见或无默认值时返回 NULL
 */
struct property *sym_get_default_prop(struct symbol *sym)
{
    struct property *prop;

    for_all_defaults(sym, prop)
    {
        prop->visible.tri = expr_calc_value(prop->visible.expr);

        if (prop->visible.tri != no) {
            return prop;
        }
    }
    return NULL;
}

/**
 * @brief 取当前可见的首条取值区间属性（`P_RANGE`）
 *
 * @details 遍历 `sym->prop` 上的 `P_RANGE`，逐条 `expr_calc_value(prop->visible.expr)`
 *          刷新可见性，返回第一条 `visible.tri != no` 者。`menu_add_symbol(P_RANGE, ...)`
 *          把 `range A B` 存成 `E_RANGE` 节点（`expr->left.sym`/`expr->right.sym` 即
 *          区间端点符号），端点值由 `sym_get_range_val()` 求值。仅对 `S_INT`/`S_HEX`
 *          有意义；调用者 `sym_validate_range()`/`sym_string_within_range()` 用后即弃。
 *          与 `sym_get_default_prop()` 一样会改写 `prop->visible.tri`，非只读。
 *
 * @param[in] sym 待查询符号
 * @return 第一条可见的 `P_RANGE`；无区间或全部不可见时返回 NULL
 */
struct property *sym_get_range_prop(struct symbol *sym)
{
    struct property *prop;

    for_all_properties(sym, prop, P_RANGE)
    {
        prop->visible.tri = expr_calc_value(prop->visible.expr);

        if (prop->visible.tri != no) {
            return prop;
        }
    }
    return NULL;
}

/**
 * @brief 把区间端点符号的当前值解析成十进制/十六进制整数
 *
 * @details 先 `sym_calc_value(sym)` 求确定值，再**按端点符号自身类型强制覆盖 `base`**
 *          （`S_INT`→10、`S_HEX`→16、其它类型保留入参），最后
 *          `strtol(sym->curr.val, NULL, base)` 取数值。
 *          `sym_validate_range()`/`sym_string_within_range()` 用本函数读取
 *          `range A B` 两端符号的数值边界。
 *
 * @param[in] sym  端点符号，其值应已 `sym_calc_value()` 且 `curr.val` 为字符串
 * @param[in] base 期望进制；当 `sym` 为 `S_INT`/`S_HEX` 时会被符号类型重新覆盖
 * @return 解析出的整数值；`curr.val` 非合法数字时 `strtol` 返回 0
 *
 * @note 入参 `base` 在 `S_INT`/`S_HEX` 分支被无条件改写，调用方传入的进制实际上
 *       只对「非数值类型端点」生效——属代码现状，本批仅登记不改。
 */
static int sym_get_range_val(struct symbol *sym, int base)
{
    sym_calc_value(sym);

    switch (sym->type) {
        case S_INT:
            base = 10;
            break;

        case S_HEX:
            base = 16;
            break;

        default:
            break;
    }

    return strtol(sym->curr.val, NULL, base);
}

/**
 * @brief 把 `S_INT`/`S_HEX` 符号的当前值夹进 `range` 边界
 *
 * @details 先按类型定进制（`S_INT`→10、`S_HEX`→16、其它类型直接返回），
 *          用 `sym_get_range_prop()` 取可见区间，把 `sym->curr.val` 解析成 `val`，
 *          再依次比较 `prop->expr->left.sym`/`right.sym`（经 `sym_get_range_val()`）：
 *          落在区间内则原值不变；越界时把 `val2` 设为对应边界，用 `sprintf` 写回
 *          `"%d"` 或 `"0x%x"` 格式串，再 `sym->curr.val = strdup(str)` 覆盖。
 *          由 `sym_calc_value()` 在算出 `newval` 后调用，确保写出配置文件的数值合规。
 *
 * @param[in,out] sym 待校验并可能被夹取数值的符号
 *
 * @note 越界分支用 `strdup` 重新分配 `sym->curr.val`，但既不释放旧值也未检查
 *       `strdup` 返回值：内存耗尽时 `curr.val` 变成 NULL 并在后续 `strtol(NULL,...)`
 *       处解引用。属代码现状，本批仅登记不改。
 */
static void sym_validate_range(struct symbol *sym)
{
    struct property *prop;
    int              base, val, val2;
    char             str[64];

    switch (sym->type) {
        case S_INT:
            base = 10;
            break;

        case S_HEX:
            base = 16;
            break;

        default:
            return;
    }

    prop = sym_get_range_prop(sym);

    if (!prop) {
        return;
    }

    val  = strtol(sym->curr.val, NULL, base);
    val2 = sym_get_range_val(prop->expr->left.sym, base);

    if (val >= val2) {
        val2 = sym_get_range_val(prop->expr->right.sym, base);

        if (val <= val2) {
            return;
        }
    }

    if (sym->type == S_INT) {
        sprintf(str, "%d", val2);
    } else {
        sprintf(str, "0x%x", val2);
    }

    sym->curr.val = strdup(str);
}

/**
 * @brief 重算符号的可见性（`visible`）与被反向选择值（`rev_dep.tri`）
 *
 * @details 两阶段：
 *          - 可见性：对所有带提示文本的属性（`for_all_prompts`）逐条
 *            `expr_calc_value(prop->visible.expr)` 并 `EXPR_OR` 合并——任一 prompt 的
 *            `depends on` 条件成立即符号可见；合成为 `mod` 但符号非三态或模块关闭时抬升
 *            为 `yes`。与旧值不同则更新并 `sym_set_changed()`。
 *          - `rev_dep`：choice 取值到此为止不再算 `select`；普通符号取
 *            `sym->rev_dep.expr`（由各 `select` 合并而来）的三值，三态被降为布尔时把
 *            `mod` 抬升为 `yes`，与旧值不同则更新并置 changed。
 *          `sym_calc_value()` 主流程第一步调用本函数。
 *
 * @param[in,out] sym 待重算可见性的符号
 */
static void sym_calc_visibility(struct symbol *sym)
{
    struct property *prop;
    tristate         tri;

    /* any prompt visible? */
    tri = no;
    for_all_prompts(sym, prop)
    {
        prop->visible.tri = expr_calc_value(prop->visible.expr);
        tri               = EXPR_OR(tri, prop->visible.tri);
    }

    if (tri == mod && (sym->type != S_TRISTATE || modules_val == no)) {
        tri = yes;
    }

    if (sym->visible != tri) {
        sym->visible = tri;
        sym_set_changed(sym);
    }

    if (sym_is_choice_value(sym)) {
        return;
    }

    tri = no;

    if (sym->rev_dep.expr) {
        tri = expr_calc_value(sym->rev_dep.expr);
    }

    if (tri == mod && sym_get_type(sym) == S_BOOLEAN) {
        tri = yes;
    }

    if (sym->rev_dep.tri != tri) {
        sym->rev_dep.tri = tri;
        sym_set_changed(sym);
    }
}

/**
 * @brief 为 choice 符号挑选一个实际生效的取值符号
 *
 * @details 按优先级依次尝试，每步都用 `sym_calc_visibility()` 复核候选取值的可见性：
 *          1. 用户已选值 `sym->def[S_DEF_USER].val` 仍可见——直接返回；
 *          2. 某条 `default` 指向的取值可见——返回之（`prop_get_symbol()` 取 `expr->left.sym`）；
 *          3. 沿 `P_CHOICE` 属性里的 `E_LIST`（`expr_list_for_each_sym`）找第一个可见取值；
 *          4. 全无可见取值：把 `sym->curr.tri` 置 `no` 并返回 NULL，表示该 choice 不可见。
 *          `sym_calc_value()` 末尾在 `sym_is_choice(sym) && newval.tri == yes` 时调用本
 *          函数，把返回的取值符号存入 `sym->curr.val`。
 *
 * @param[in] sym choice 主符号（带 `SYMBOL_CHOICE`）
 * @return 选中的取值符号；没有任何可见取值时返回 NULL（同时把 `sym->curr.tri` 置 `no`）
 *
 * @note 第 3 步直接解引用 `sym_get_choice_prop(sym)` 的返回值取 `->expr`：choice 符号
 *       若缺 `P_CHOICE` 属性会空指针解引用。属代码现状，本批仅登记不改。
 */
static struct symbol *sym_calc_choice(struct symbol *sym)
{
    struct symbol   *def_sym;
    struct property *prop;
    struct expr     *e;

    /* is the user choice visible? */
    def_sym = sym->def[S_DEF_USER].val;

    if (def_sym) {
        sym_calc_visibility(def_sym);

        if (def_sym->visible != no) {
            return def_sym;
        }
    }

    /* any of the defaults visible? */
    for_all_defaults(sym, prop)
    {
        prop->visible.tri = expr_calc_value(prop->visible.expr);

        if (prop->visible.tri == no) {
            continue;
        }

        def_sym = prop_get_symbol(prop);
        sym_calc_visibility(def_sym);

        if (def_sym->visible != no) {
            return def_sym;
        }
    }

    /* just get the first visible value */
    prop = sym_get_choice_prop(sym);
    expr_list_for_each_sym(prop->expr, e, def_sym)
    {
        sym_calc_visibility(def_sym);

        if (def_sym->visible != no) {
            return def_sym;
        }
    }

    /* no choice? reset tristate value */
    sym->curr.tri = no;
    return NULL;
}

/**
 * @brief 求值符号的当前确定值并维护 `SYMBOL_VALID`/`SYMBOL_WRITE`/`SYMBOL_CHANGED`
 *
 * @details 幂等：若 `sym` 为 NULL 或已带 `SYMBOL_VALID` 直接返回；否则立刻置
 *          `SYMBOL_VALID` 再计算，避免依赖环上的无限递归（环本身由 `sym_check_deps()`
 *          在解析期报告）。流程：
 *          - 按类型预置 `newval`：`S_INT`/`S_HEX`/`S_STRING`→`symbol_empty.curr`（""），
 *            `S_BOOLEAN`/`S_TRISTATE`→`symbol_no.curr`（'n'），其它（choice/unknown）
 *            把 `curr.val` 设为符号名并直接返回；
 *          - `sym_calc_visibility()` 更新 `visible`/`rev_dep.tri`；
 *          - 布尔/三态：choice 取值取「主 choice 是否选我」，普通符号优先用户值
 *            （`def[S_DEF_USER].tri`）、再 `default`，最后用 `rev_dep.tri` 做 `EXPR_OR`
 *            （被 `select` 强制打开）；三态降布尔时 `mod→yes`；
 *          - 字符串/数值：有用户值用之，否则取 `default` 指向符号的 `curr.val`；
 *          - 提交 `sym->curr = newval`；choice 且为 `yes` 时 `curr.val` 改存选中取值符号；
 *          - `sym_validate_range()` 夹取数值；
 *          - 比较旧值/新值置 `SYMBOL_CHANGED`；若改的是 `modules_sym` 则
 *            `sym_set_all_changed()` 并刷新 `modules_val`；
 *          - choice 把 `CHANGED|WRITE` 标志下传给全部取值；
 *          - `SYMBOL_AUTO` 符号清掉 `SYMBOL_WRITE`，使其不被写出到配置文件。
 *          `SYMBOL_WRITE` 表示「该值应写进 .config」。
 *
 * @param[in,out] sym 待求值符号，求值结果写回其 `curr`/`flags`/`visible`/`rev_dep`
 */
void sym_calc_value(struct symbol *sym)
{
    struct symbol_value newval, oldval;
    struct property    *prop;
    struct expr        *e;

    if (!sym) {
        return;
    }

    if (sym->flags & SYMBOL_VALID) {
        return;
    }

    sym->flags |= SYMBOL_VALID;

    oldval = sym->curr;

    switch (sym->type) {
        case S_INT:
        case S_HEX:
        case S_STRING:
            newval = symbol_empty.curr;
            break;

        case S_BOOLEAN:
        case S_TRISTATE:
            newval = symbol_no.curr;
            break;

        default:
            sym->curr.val = sym->name;
            sym->curr.tri = no;
            return;
    }

    if (!sym_is_choice_value(sym)) {
        sym->flags &= ~SYMBOL_WRITE;
    }

    sym_calc_visibility(sym);

    /* set default if recursively called */
    sym->curr = newval;

    switch (sym_get_type(sym)) {
        case S_BOOLEAN:
        case S_TRISTATE:
            if (sym_is_choice_value(sym) && sym->visible == yes) {
                prop       = sym_get_choice_prop(sym);
                newval.tri = (prop_get_symbol(prop)->curr.val == sym) ? yes : no;
            } else {
                if (sym->visible != no) {
                    /* if the symbol is visible use the user value
                     * if available, otherwise try the default value
                     */
                    sym->flags |= SYMBOL_WRITE;

                    if (sym_has_value(sym)) {
                        newval.tri = EXPR_AND(sym->def[S_DEF_USER].tri, sym->visible);
                        goto calc_newval;
                    }
                }

                if (sym->rev_dep.tri != no) {
                    sym->flags |= SYMBOL_WRITE;
                }

                if (!sym_is_choice(sym)) {
                    prop = sym_get_default_prop(sym);

                    if (prop) {
                        sym->flags |= SYMBOL_WRITE;
                        newval.tri = EXPR_AND(expr_calc_value(prop->expr), prop->visible.tri);
                    }
                }

            calc_newval:
                newval.tri = EXPR_OR(newval.tri, sym->rev_dep.tri);
            }

            if (newval.tri == mod && sym_get_type(sym) == S_BOOLEAN) {
                newval.tri = yes;
            }

            break;

        case S_STRING:
        case S_HEX:
        case S_INT:
            if (sym->visible != no) {
                sym->flags |= SYMBOL_WRITE;

                if (sym_has_value(sym)) {
                    newval.val = sym->def[S_DEF_USER].val;
                    break;
                }
            }

            prop = sym_get_default_prop(sym);

            if (prop) {
                struct symbol *ds = prop_get_symbol(prop);

                if (ds) {
                    sym->flags |= SYMBOL_WRITE;
                    sym_calc_value(ds);
                    newval.val = ds->curr.val;
                }
            }

            break;

        default:;
    }

    sym->curr = newval;

    if (sym_is_choice(sym) && newval.tri == yes) {
        sym->curr.val = sym_calc_choice(sym);
    }

    sym_validate_range(sym);

    if (memcmp(&oldval, &sym->curr, sizeof(oldval))) {
        sym_set_changed(sym);

        if (modules_sym == sym) {
            sym_set_all_changed();
            modules_val = modules_sym->curr.tri;
        }
    }

    if (sym_is_choice(sym)) {
        struct symbol *choice_sym;
        int            flags = sym->flags & (SYMBOL_CHANGED | SYMBOL_WRITE);

        prop                 = sym_get_choice_prop(sym);
        expr_list_for_each_sym(prop->expr, e, choice_sym)
        {
            choice_sym->flags |= flags;

            if (flags & SYMBOL_CHANGED) {
                sym_set_changed(choice_sym);
            }
        }
    }

    if (sym->flags & SYMBOL_AUTO) {
        sym->flags &= ~SYMBOL_WRITE;
    }
}

/**
 * @brief 使全部符号缓存失效，强制后续 `sym_calc_value()` 重算
 *
 * @details 遍历 `symbol_hash[]` 清除所有符号的 `SYMBOL_VALID`，调用
 *          `sym_add_change_count(1)` 递增全局修改计数（`confdata.c` 用其判断
 *          `.config` 是否需要重新写出），最后若有 `modules_sym` 先求值它，使
 *          `modules_val`/`sym_get_type()` 的降级规则立即生效。
 *          任何改变用户值的接口（`sym_set_tristate_value()`/`sym_set_string_value()`）
 *          都会在值变化后调用本函数，故这是「全局重算」的入口。
 */
void sym_clear_all_valid(void)
{
    struct symbol *sym;
    int            i;

    for_all_symbols(i, sym) sym->flags &= ~SYMBOL_VALID;
    sym_add_change_count(1);

    if (modules_sym) {
        sym_calc_value(modules_sym);
    }
}

/**
 * @brief 标记符号及其关联菜单项为已改变
 *
 * @details 给 `sym->flags` 加 `SYMBOL_CHANGED`；再遍历 `sym->prop`，凡带 `prop->menu`
 *          的属性都把所属 `struct menu` 的 `MENU_CHANGED` 置上，使 UI（`mconf`/`gconf`）
 *          知道需要刷新该条目显示。由 `sym_calc_value()`/`sym_calc_visibility()` 在值
 *          变化时调用，亦被 `sym_set_all_changed()`/取值 setter 复用。
 *
 * @param[in,out] sym 待标记符号，不可为 NULL
 */
void sym_set_changed(struct symbol *sym)
{
    struct property *prop;

    sym->flags |= SYMBOL_CHANGED;

    for (prop = sym->prop; prop; prop = prop->next) {
        if (prop->menu) {
            prop->menu->flags |= MENU_CHANGED;
        }
    }
}

/**
 * @brief 把符号表里所有符号都标记为已改变
 *
 * @details 用 `for_all_symbols(i, sym)`（跳过 `S_OTHER`）对每个符号调用
 *          `sym_set_changed()`。`sym_calc_value()` 在检测到 `modules_sym` 的值变化时
 *          调用本函数，因为模块开关影响所有三态符号的 `sym_get_type()`，需要整体重画。
 */
void sym_set_all_changed(void)
{
    struct symbol *sym;
    int            i;

    for_all_symbols(i, sym) sym_set_changed(sym);
}

/**
 * @brief 判断三值 `val` 是否落在符号当前允许的取值范围内
 *
 * @details 用 `sym_get_type()` 取实际类型，依次拒绝：
 *          - `visible == no`（不可见，无取值可言）；
 *          - 类型非 `S_BOOLEAN`/`S_TRISTATE`；
 *          - `S_BOOLEAN` 却传 `mod`（布尔无模块态）；
 *          - `visible <= rev_dep.tri`（被 `select` 强制、用户无法下调）；
 *          choice 取值且 `visible == yes` 时仅 `yes` 合法；其余情况 `val` 须满足
 *          `rev_dep.tri <= val <= visible`。
 *          被 `sym_set_tristate_value()`/`sym_string_within_range()` 用作合法性前置。
 *
 * @param[in] sym 待检查符号
 * @param[in] val 候选三值（`no`/`mod`/`yes`）
 * @return `val` 在允许范围内返回 true，否则 false
 */
bool sym_tristate_within_range(struct symbol *sym, tristate val)
{
    int type = sym_get_type(sym);

    if (sym->visible == no) {
        return false;
    }

    if (type != S_BOOLEAN && type != S_TRISTATE) {
        return false;
    }

    if (type == S_BOOLEAN && val == mod) {
        return false;
    }

    if (sym->visible <= sym->rev_dep.tri) {
        return false;
    }

    if (sym_is_choice_value(sym) && sym->visible == yes) {
        return val == yes;
    }

    return val >= sym->rev_dep.tri && val <= sym->visible;
}

/**
 * @brief 把三值用户选择写入符号（含 choice 联动）
 *
 * @details 先取旧值 `sym_get_tristate_value()`，仅当值确要改变且 `sym_tristate_within_range()`
 *          不允许时才拒绝（同值重复设置总是成功，便于幂等回灌）。
 *          置 `SYMBOL_DEF_USER` 并 `sym_set_changed()` 标记首次出现用户值。
 *          若给 choice 取值置 `yes`：取所属 choice 主符号 `cs`，把 `cs->def[S_DEF_USER].val`
 *          指向本 `sym`，沿 `cs` 的 `P_CHOICE` 表达式链给所有可见取值都打上
 *          `SYMBOL_DEF_USER`——即「选一个就代表整组都有用户决定」。
 *          最后写入 `def[S_DEF_USER].tri`，并在值真正变化时 `sym_clear_all_valid()` 触发重算。
 *
 * @param[in,out] sym 待设置符号；choice 取值会顺带改动其主 choice 与同组取值的 `flags`/`def`
 * @param[in]     val 新的三值用户值
 * @return 设置成功返回 true；符号不可见或 `val` 越界返回 false
 */
bool sym_set_tristate_value(struct symbol *sym, tristate val)
{
    tristate oldval = sym_get_tristate_value(sym);

    if (oldval != val && !sym_tristate_within_range(sym, val)) {
        return false;
    }

    if (!(sym->flags & SYMBOL_DEF_USER)) {
        sym->flags |= SYMBOL_DEF_USER;
        sym_set_changed(sym);
    }

    /*
     * setting a choice value also resets the new flag of the choice
     * symbol and all other choice values.
     */
    if (sym_is_choice_value(sym) && val == yes) {
        struct symbol   *cs = prop_get_symbol(sym_get_choice_prop(sym));
        struct property *prop;
        struct expr     *e;

        cs->def[S_DEF_USER].val = sym;
        cs->flags |= SYMBOL_DEF_USER;
        prop = sym_get_choice_prop(cs);

        for (e = prop->expr; e; e = e->left.expr) {
            if (e->right.sym->visible != no) {
                e->right.sym->flags |= SYMBOL_DEF_USER;
            }
        }
    }

    sym->def[S_DEF_USER].tri = val;

    if (oldval != val) {
        sym_clear_all_valid();
    }

    return true;
}

/**
 * @brief 按 `no → mod → yes → no` 循环翻转三态符号的用户值
 *
 * @details 从当前值起，按上面的顺序逐档尝试 `sym_set_tristate_value()`，第一个被接受的
 *          即返回；若当前档位无法设置（如被 `select` 锁住、布尔无 `mod`），继续试探下一档，
 *          回到起始值仍不成功则返回它。`mconf`/`gconf`/`qconf` 在空格切换选项时调用。
 *          注意本函数操作的是「当前生效值」`sym_get_tristate_value()`，但 `sym_set_tristate_value`
 *          对同值调用恒返回 true，故一旦回到 `oldval` 循环必然结束。
 *
 * @param[in,out] sym 待翻转的三态符号
 * @return 翻转后实际生效的三值（被拒绝档位时可能等于原值）
 */
tristate sym_toggle_tristate_value(struct symbol *sym)
{
    tristate oldval, newval;

    oldval = newval = sym_get_tristate_value(sym);

    do {
        switch (newval) {
            case no:
                newval = mod;
                break;

            case mod:
                newval = yes;
                break;

            case yes:
                newval = no;
                break;
            default:
                break;
        }

        if (sym_set_tristate_value(sym, newval)) {
            break;
        }
    } while (oldval != newval);

    return newval;
}

/**
 * @brief 仅按语法判断字符串是否符合符号类型（不查区间）
 *
 * @details 按 `sym->type` 分支：
 *          - `S_STRING`：恒为合法；
 *          - `S_INT`：可选前导 `-`，其后必须全为十进制数字，且首位 `0` 之后不能再有数字
 *            （拒绝前导零，`"0"` 合法、`"01"` 非法）；
 *          - `S_HEX`：容忍可选 `0x`/`0X` 前缀，其后必须全为十六进制数字，至少一位；
 *          - `S_BOOLEAN`/`S_TRISTATE`：只看首字符是否为 `y/Y/m/M/n/N`；
 *          - 其它类型一律非法。
 *          只做字符级校验，数值是否越界交给 `sym_string_within_range()`。被
 *          `sym_string_within_range()`/`confdata.c` 在读 `.config` 时调用。
 *          本函数不读 `sym->curr`，也不触发 `sym_calc_value()`。
 *
 * @param[in] sym 提供类型的符号
 * @param[in] str 待校验字符串，不可为 NULL
 * @return 语法合法返回 true，否则 false
 *
 * @note 布尔/三态分支仅检查 `str[0]`，因此 `"yes"`/`"maybe"` 也判合法，
 *       后续由 `sym_string_within_range()` 的 `str[0]` 决定取值——属代码现状，本批仅登记不改。
 */
bool sym_string_valid(struct symbol *sym, const char *str)
{
    signed char ch;

    switch (sym->type) {
        case S_STRING:
            return true;

        case S_INT:
            ch = *str++;

            if (ch == '-') {
                ch = *str++;
            }

            if (!isdigit(ch)) {
                return false;
            }

            if (ch == '0' && *str != 0) {
                return false;
            }

            while ((ch = *str++)) {
                if (!isdigit(ch)) {
                    return false;
                }
            }

            return true;

        case S_HEX:
            if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X')) {
                str += 2;
            }

            ch = *str++;

            do {
                if (!isxdigit(ch)) {
                    return false;
                }
            } while ((ch = *str++));

            return true;

        case S_BOOLEAN:
        case S_TRISTATE:
            switch (str[0]) {
                case 'y':
                case 'Y':
                case 'm':
                case 'M':
                case 'n':
                case 'N':
                    return true;
                default:
                    break;
            }

            return false;

        default:
            return false;
    }
}

/**
 * @brief 判断字符串值在类型合法的前提下是否落在 `range` 区间内
 *
 * @details 复用 `sym_string_valid()` 先做语法关；再按类型把 `str` 解析成整数
 *          （`S_INT`→`strtol(...,10)`、`S_HEX`→`strtol(...,16)`，前导 `0x` 由 `strtol`
 *          自行吸收），与 `sym_get_range_prop()` 给出的左右边界比较。无 `range` 属性时
 *          数值类型恒合法。`S_STRING` 没有区间概念，直接退化为 `sym_string_valid()`；
 *          `S_BOOLEAN`/`S_TRISTATE` 把首字符 `y/Y/m/M/n/N` 映射成三值，转交
 *          `sym_tristate_within_range()`。
 *          被 `sym_set_string_value()` 用作写入前的总闸门。
 *
 * @param[in] sym 目标符号
 * @param[in] str 待校验字符串，不可为 NULL
 * @return 在区间内（或类型/无区间视为合法）返回 true，否则 false
 */
bool sym_string_within_range(struct symbol *sym, const char *str)
{
    struct property *prop;
    int              val;

    switch (sym->type) {
        case S_STRING:
            return sym_string_valid(sym, str);

        case S_INT:
            if (!sym_string_valid(sym, str)) {
                return false;
            }

            prop = sym_get_range_prop(sym);

            if (!prop) {
                return true;
            }

            val = strtol(str, NULL, 10);
            return val >= sym_get_range_val(prop->expr->left.sym, 10) && val <= sym_get_range_val(prop->expr->right.sym, 10);

        case S_HEX:
            if (!sym_string_valid(sym, str)) {
                return false;
            }

            prop = sym_get_range_prop(sym);

            if (!prop) {
                return true;
            }

            val = strtol(str, NULL, 16);
            return val >= sym_get_range_val(prop->expr->left.sym, 16) && val <= sym_get_range_val(prop->expr->right.sym, 16);

        case S_BOOLEAN:
        case S_TRISTATE:
            switch (str[0]) {
                case 'y':
                case 'Y':
                    return sym_tristate_within_range(sym, yes);

                case 'm':
                case 'M':
                    return sym_tristate_within_range(sym, mod);

                case 'n':
                case 'N':
                    return sym_tristate_within_range(sym, no);
                default:
                    break;
            }

            return false;

        default:
            return false;
    }
}

/**
 * @brief 用字符串写入符号的用户值（`def[S_DEF_USER]`）
 *
 * @details 按 `sym->type` 分流：
 *          - `S_BOOLEAN`/`S_TRISTATE`：把 `newval[0]` 当 `y/Y/m/M/n/N` 映射成三值，转交
 *            `sym_set_tristate_value()`；
 *          - 其它类型：先经 `sym_string_within_range()` 校验，未置 `SYMBOL_DEF_USER`
 *            时标记并 `sym_set_changed()`。数值/字符串值复制进新堆缓冲：`S_HEX` 在缺少
 *            `0x`/`0X` 前缀时额外分配 2 字节并在串首补上；若旧值与 `newval` 完全相同则
 *            直接返回 true 不重分配。`oldval` 由 `free` 释放——其所有权随本调用归本函数
 *            （首次设置时 `def[S_DEF_USER].val` 为 NULL 故安全）。最后
 *            `sym_clear_all_valid()` 触发全局重算。
 *
 * @param[in,out] sym    目标符号；成功后 `def[S_DEF_USER].val`/`tri` 与本函数持有的堆串更新
 * @param[in]     newval 新值字符串，内容被复制（`S_HEX` 可能补 `0x`），调用方可即时释放
 * @return 写入成功返回 true；类型/语法/区间不合法或字符不匹配布尔三态首字符返回 false
 *
 * @note 两处 `malloc(size)` 均未判空即写入，内存耗尽时会解引用空指针；
 *       `sym->type == S_HEX` 判断里用 `newval[1]` 而允许串长度不足 2——NUL 终止符 落在
 *       `!= 'x'/'X'` 分支上恰好安全，属代码现状，本批仅登记不改。
 */
bool sym_set_string_value(struct symbol *sym, const char *newval)
{
    const char *oldval;
    char       *val;
    int         size;

    switch (sym->type) {
        case S_BOOLEAN:
        case S_TRISTATE:
            switch (newval[0]) {
                case 'y':
                case 'Y':
                    return sym_set_tristate_value(sym, yes);

                case 'm':
                case 'M':
                    return sym_set_tristate_value(sym, mod);

                case 'n':
                case 'N':
                    return sym_set_tristate_value(sym, no);
                default:
                    break;
            }

            return false;

        default:;
    }

    if (!sym_string_within_range(sym, newval)) {
        return false;
    }

    if (!(sym->flags & SYMBOL_DEF_USER)) {
        sym->flags |= SYMBOL_DEF_USER;
        sym_set_changed(sym);
    }

    oldval = sym->def[S_DEF_USER].val;
    size   = strlen(newval) + 1;

    if (sym->type == S_HEX && (newval[0] != '0' || (newval[1] != 'x' && newval[1] != 'X'))) {
        size += 2;
        sym->def[S_DEF_USER].val = val = malloc(size);
        *val++                         = '0';
        *val++                         = 'x';
    } else if (!oldval || strcmp(oldval, newval)) {
        sym->def[S_DEF_USER].val = val = malloc(size);
    } else {
        return true;
    }

    strcpy(val, newval);
    free((void *)oldval);
    sym_clear_all_valid();

    return true;
}

/**
 * @brief 求符号的「默认」字符串值（`conf --*-oldaskconfig` 提示里的回退答案）
 *
 * @details 先 `sym_calc_visibility(sym)` 与 `sym_calc_value(modules_sym)` 更新上下文，
 *          初值取三态 `no`、字符串空串。若 `sym_get_default_prop()` 给出一条可见 `P_DEFAULT`：
 *          - 布尔/三态：用 `expr_calc_value(prop->expr)` 与 `prop->visible.tri` 取 `EXPR_AND`
 *            作三值（可见性可把 `yes` 限制成 `mod`）；
 *          - 其它类型：`prop_get_symbol()` 取默认符号并 `sym_calc_value()`，读其 `curr.val`
 *            作字符串——不处理「默认值超出 range」的情形，与下方 `sym_validate_range()` 不一致。
 *          再并入 `rev_dep.tri`（`select` 链）作 `EXPR_OR`：choice 取值之外，模块关闭时把
 *          `mod` 升为 `yes`；布尔类型的 `mod` 也升为 `yes`。最后按类型把三值输出 `"n"/"m"/"y"`，
 *          数值/字符串直接输出已求得的 `str`，`S_OTHER`/`S_UNKNOWN` 落到末尾返回空串 `""`。
 *          `confdata.c`（`conf_expand_value`/`oldaskconfig` 缺省提示）与 `gconf.c`
 *          （点「恢复默认」时）调用本函数。
 *
 * @param[in] sym 目标符号
 * @return 只读字符串：三态为 `"y"/"m"/"n"`，数值/字符串为默认串，未知类型为 `""`；
 *         对 `S_INT`/`S_HEX`/`S_STRING` 的返回值来自默认符号自己的 `curr.val`，
 *         生命周期与符号表一致，调用方不得修改或释放。
 *
 * @note 代码注释自承「无法处理默认值进一步受 range 限制」的情况——默认值越界时
 *       本函数返回越界串，但 `sym_validate_range()` 只在求当前值时夹取。属代码现状，
 *       本批仅登记不改。
 */
const char *sym_get_string_default(struct symbol *sym)
{
    struct property *prop;
    struct symbol   *ds;
    const char      *str;
    tristate         val;

    sym_calc_visibility(sym);
    sym_calc_value(modules_sym);
    val  = symbol_no.curr.tri;
    str  = symbol_empty.curr.val;

    /* If symbol has a default value look it up */
    prop = sym_get_default_prop(sym);

    if (prop != NULL) {
        switch (sym->type) {
            case S_BOOLEAN:
            case S_TRISTATE:
                /* The visibility may limit the value from yes => mod */
                val = EXPR_AND(expr_calc_value(prop->expr), prop->visible.tri);
                break;

            default:
                /*
                 * The following fails to handle the situation
                 * where a default value is further limited by
                 * the valid range.
                 */
                ds = prop_get_symbol(prop);

                if (ds != NULL) {
                    sym_calc_value(ds);
                    str = (const char *)ds->curr.val;
                }
        }
    }

    /* Handle select statements */
    val = EXPR_OR(val, sym->rev_dep.tri);

    /* transpose mod to yes if modules are not enabled */
    if (val == mod) {
        if (!sym_is_choice_value(sym) && modules_sym->curr.tri == no) {
            val = yes;
        }
    }

    /* transpose mod to yes if type is bool */
    if (sym->type == S_BOOLEAN && val == mod) {
        val = yes;
    }

    switch (sym->type) {
        case S_BOOLEAN:
        case S_TRISTATE:
            switch (val) {
                case no:
                    return "n";

                case mod:
                    return "m";

                case yes:
                    return "y";
                default:
                    break;
            }

        case S_INT:
        case S_HEX:
            return str;

        case S_STRING:
            return str;

        case S_OTHER:
        case S_UNKNOWN:
            break;
        default:
            break;
    }

    return "";
}

/**
 * @brief 把符号当前生效值以字符串形式返回
 *
 * @details 对 `S_BOOLEAN`/`S_TRISTATE`，取 `sym_get_tristate_value()`（即 `sym->curr.tri`）
 *          映射为字面量 `"y"`/`"m"`/`"n"`；其余类型直接返回 `sym->curr.val`。
 *          调用方（`confdata.c` 写 `.config`、`conf.c` 比较新旧、各 UI 显示）需先
 *          `sym_calc_value()` 才得到确定值。返回串只读：三态是静态字面量，数值/字符串
 *          归符号表所有（由 `sym->def[]`/默认符号持有，`sym_set_string_value()` 负责释放旧串）。
 *
 * @param[in] sym 目标符号
 * @return 当前值的字符串表示；choice 的 `curr.val` 实为取值符号指针，需经
 *         `sym_get_choice_value()` 解释，不能当字符串使用
 */
const char *sym_get_string_value(struct symbol *sym)
{
    tristate val;

    switch (sym->type) {
        case S_BOOLEAN:
        case S_TRISTATE:
            val = sym_get_tristate_value(sym);

            switch (val) {
                case no:
                    return "n";

                case mod:
                    return "m";

                case yes:
                    return "y";
                default:
                    break;
            }

            break;

        default:;
    }

    return (const char *)sym->curr.val;
}

/**
 * @brief 判断符号当前是否可被用户编辑
 *
 * @details 当可见性严格大于反向依赖三值（`sym->visible > sym->rev_dep.tri`）时返回 true——
 *          符号至少存在两档可选。被 `select` 强制为 `yes` 的符号（两者相等）与不可见符号
 *          （两者皆 `no`）都返回 false。`conf.c`/`mconf.c`/`gconf.c`/`qconf.cc` 用它决定是否
 *          显示 `(NEW)`、是否可改。本函数读 `visible`/`rev_dep.tri`，须先 `sym_calc_value()`
 *          才反映最新上下文。
 *
 * @param[in] sym 目标符号
 * @return 可改返回 true，被锁定或不可见返回 false
 */
bool sym_is_changable(struct symbol *sym)
{
    return sym->visible > sym->rev_dep.tri;
}

/**
 * @brief 按名查符号，查不到就新建并挂入哈希表（intern）
 *
 * @details 单字符名 `y`/`m`/`n` 直接返回内置常量符号。否则把名逐字符累加取
 *          `& 0xff` 做桶下标，在 `symbol_hash[]` 链上找 `strcmp` 相等的符号：
 *          - `flags != 0`：命中条件还要 `symbol->flags & flags` 非零（按调用方给的标志过滤）；
 *          - `flags == 0`：跳过带 `SYMBOL_CONST`/`SYMBOL_CHOICE` 的命中项——这样普通
 *            查找不会取到常量或 choice 主符号。
 *          未命中则新建：`name` 用 `strdup` 复制、`type = S_UNKNOWN`、`flags |= flags`，
 *          头插进对应桶。传 `name == NULL` 得到匿名符号（`name` 为 NULL），固定在
 *          桶 256（`modules_sym` 即这样建立）。
 *          新符号生命周期与进程相同，调用方（`conf.c`/`confdata.c`/`menu.c`）只持引用、
 *          不负责 `free`。
 *
 * @param[in] name 符号名；NULL 表示建匿名符号，`"y"`/`"m"`/`"n"` 表示取常量符号
 * @param[in] flags 查找过滤标志兼新符号初始标志（如 `SYMBOL_CONST`）；0 表示常规查找
 * @return 命中或新建的符号指针，永不为 NULL
 *
 * @note `strdup`/`malloc` 返回值未判空即 `memset`/写入，内存耗尽时解引用空指针；
 *       `flags == 0` 时故意忽略已存在的 `SYMBOL_CONST`/`SYMBOL_CHOICE` 命中项，同名
 *       常量/choice 符号存在时会再 intern 一个重复普通符号——属代码现状，本批仅登记不改。
 */
struct symbol *sym_lookup(const char *name, int flags)
{
    struct symbol *symbol;
    const char    *ptr;
    char          *new_name;
    int            hash = 0;

    if (name) {
        if (name[0] && !name[1]) {
            switch (name[0]) {
                case 'y':
                    return &symbol_yes;

                case 'm':
                    return &symbol_mod;

                case 'n':
                    return &symbol_no;
                default:
                    break;
            }
        }

        for (ptr = name; *ptr; ptr++) {
            hash += *ptr;
        }

        hash &= 0xff;

        for (symbol = symbol_hash[hash]; symbol; symbol = symbol->next) {
            if (!strcmp(symbol->name, name) && (flags ? symbol->flags & flags : !(symbol->flags & (SYMBOL_CONST | SYMBOL_CHOICE)))) {
                return symbol;
            }
        }

        new_name = strdup(name);
    } else {
        new_name = NULL;
        hash     = 256;
    }

    symbol = malloc(sizeof(*symbol));
    memset(symbol, 0, sizeof(*symbol));
    symbol->name = new_name;
    symbol->type = S_UNKNOWN;
    symbol->flags |= flags;

    symbol->next      = symbol_hash[hash];
    symbol_hash[hash] = symbol;

    return symbol;
}

/**
 * @brief 按名只查符号，不创建
 *
 * @details 与 `sym_lookup()` 同样的哈希与单字符常量短路，但仅返回已存在且**不带
 *          `SYMBOL_CONST`** 的同名符号；`name` 为 NULL 或查不到都返回 NULL。
 *          与 `sym_lookup(0)` 的差别是不排除 `SYMBOL_CHOICE`——choice 主符号也能被 `sym_find`
 *          命中。`confdata.c` 解析 `.config` 行内的符号名（如 `CONFIG_X=` 右侧、
 *          `on`/`if` 引用）时用它，避免读配置时凭空造符号。
 *
 * @param[in] name 待查符号名，NULL 视为查不到
 * @return 命中的非常量符号；不存在返回 NULL
 *
 * @note 哈希桶内同名多项时返回**第一个** `strcmp` 命中项即中止，与 `sym_lookup()`
 *       一致地依赖名字唯一性假设；属代码现状，本批仅登记不改。
 */
struct symbol *sym_find(const char *name)
{
    struct symbol *symbol = NULL;
    const char    *ptr;
    int            hash = 0;

    if (!name) {
        return NULL;
    }

    if (name[0] && !name[1]) {
        switch (name[0]) {
            case 'y':
                return &symbol_yes;

            case 'm':
                return &symbol_mod;

            case 'n':
                return &symbol_no;
            default:
                break;
        }
    }

    for (ptr = name; *ptr; ptr++) {
        hash += *ptr;
    }

    hash &= 0xff;

    for (symbol = symbol_hash[hash]; symbol; symbol = symbol->next) {
        if (!strcmp(symbol->name, name) && !(symbol->flags & SYMBOL_CONST)) {
            break;
        }
    }

    return symbol;
}

/**
 * @brief 用 POSIX 扩展正则（忽略大小写）搜索符号名，返回指针数组
 *
 * @details 先 `regcomp(REG_EXTENDED | REG_NOSUB | REG_ICASE)` 编译 `pattern`，
 *          空模式直接返回 NULL。`for_all_symbols()` 遍历哈希表，跳过 `SYMBOL_CONST`
 *          与匿名符号，`regexec` 命中者追加进动态数组（每次扩 16 个元素，
 *          `realloc` 失败释放旧数组返回 NULL）。末尾补 `NULL` 哨兵。
 *          `regfree` 清理编译态。`mconf.c` 的搜索对话框与 `qconf.cc` 的过滤器用它。
 *
 * @param[in] pattern 正则串，按 `REG_ICASE` 忽略大小写匹配符号名
 * @return 命中符号指针数组（以 NULL 结尾）；无命中/编译失败/`realloc` 失败返回 NULL
 *
 * @note 数组本身由调用方 `free()`，其中的符号指针归符号表所有、不可释放。
 */
struct symbol **sym_re_search(const char *pattern)
{
    struct symbol *sym, **sym_arr = NULL;
    int            i, cnt, size;
    regex_t        re;

    cnt = size = 0;

    /* Skip if empty */
    if (strlen(pattern) == 0) {
        return NULL;
    }

    if (regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB | REG_ICASE)) {
        return NULL;
    }

    for_all_symbols(i, sym)
    {
        if (sym->flags & SYMBOL_CONST || !sym->name) {
            continue;
        }

        if (regexec(&re, sym->name, 0, NULL, 0)) {
            continue;
        }

        if (cnt + 1 >= size) {
            void *tmp = sym_arr;
            size += 16;
            sym_arr = realloc(sym_arr, size * sizeof(struct symbol *));

            if (!sym_arr) {
                free(tmp);
                return NULL;
            }
        }

        sym_arr[cnt++] = sym;
    }

    if (sym_arr) {
        sym_arr[cnt] = NULL;
    }

    regfree(&re);

    return sym_arr;
}

/**
 * @brief 递归检查表达式树里引用到的每个符号的依赖
 *
 * @details 对一棵 `struct expr` 按节点类型分派：
 *          - `E_OR`/`E_AND`：先左后右递归；
 *          - `E_NOT`：递归左子；
 *          - `E_EQUAL`/`E_UNEQUAL`：对左右两个操作数符号调 `sym_check_deps()`；
 *          - `E_SYMBOL`：对 `left.sym` 调 `sym_check_deps()`。
 *          任一子树返回非 NULL（发现环）即短路返回。`E_NONE`/`E_LIST`/`E_RANGE`
 *          等类型落到末尾，往 stdout 打印一行调试文本并返回 NULL。
 *
 * @param[in] e 待检查表达式，允许为 NULL（返回 NULL 表示「无依赖可查」）
 * @return 第一个构成递归依赖的符号；依赖正常（或无可查节点）返回 NULL
 *
 * @note 末尾的「Oops」分支用 `printf` 输出到 stdout，且对 `E_LIST`/`E_RANGE`
 *       这类结构上合法的节点也会触发；与同族函数用 stderr 报告的风格不一致——
 *       属代码现状，本批仅登记不改。
 */
static struct symbol *sym_check_expr_deps(struct expr *e)
{
    struct symbol *sym;

    if (!e) {
        return NULL;
    }

    switch (e->type) {
        case E_OR:
        case E_AND:
            sym = sym_check_expr_deps(e->left.expr);

            if (sym) {
                return sym;
            }

            return sym_check_expr_deps(e->right.expr);

        case E_NOT:
            return sym_check_expr_deps(e->left.expr);

        case E_EQUAL:
        case E_UNEQUAL:
            sym = sym_check_deps(e->left.sym);

            if (sym) {
                return sym;
            }

            return sym_check_deps(e->right.sym);

        case E_SYMBOL:
            return sym_check_deps(e->left.sym);

        default:
            break;
    }

    printf("Oops! How to check %d?\n", e->type);
    return NULL;
}

/**
 * @brief 检查符号的全部属性依赖是否成环
 *
 * @details 先查 `sym->rev_dep.expr`（被 `select` 反向引用），再沿 `sym->prop` 链逐条查
 *          `prop->visible.expr`（`depends on`/`prompt if`），并对非 choice 符号的
 *          `P_DEFAULT` 额外查 `prop->expr`（默认值表达式里的符号引用）。
 *          跳过 `P_CHOICE`/`P_SELECT` 属性。返回第一个造成递归依赖的符号，
 *          依赖全部正常则返回 NULL。
 *
 * @param[in] sym 待检查符号（调用方 `sym_check_deps()` 已置好 `SYMBOL_CHECK` 标志）
 * @return 成环符号；无环返回 NULL
 */
static struct symbol *sym_check_sym_deps(struct symbol *sym)
{
    struct symbol   *sym2;
    struct property *prop;

    sym2 = sym_check_expr_deps(sym->rev_dep.expr);

    if (sym2) {
        return sym2;
    }

    for (prop = sym->prop; prop; prop = prop->next) {
        if (prop->type == P_CHOICE || prop->type == P_SELECT) {
            continue;
        }

        sym2 = sym_check_expr_deps(prop->visible.expr);

        if (sym2) {
            break;
        }

        if (prop->type != P_DEFAULT || sym_is_choice(sym)) {
            continue;
        }

        sym2 = sym_check_expr_deps(prop->expr);

        if (sym2) {
            break;
        }
    }

    return sym2;
}

/**
 * @brief 检查一个 choice 主符号及其全部取值的依赖环
 *
 * @details 先把 choice 主符号与所有取值标记 `SYMBOL_CHECK | SYMBOL_CHECKED`（环检测栈），
 *          然后查 choice 自身的依赖 `sym_check_sym_deps(choice)`；命中即跳到收尾，
 *          否则逐个查取值的依赖，命中时在 stderr 打印 ` -> <取值名>` 提示环上经过的取值。
 *          收尾清除各取值的 `SYMBOL_CHECK`。
 *          若成环符号 `sym2` 恰好是本 choice 的取值且其所属主符号就是 `choice` 自己，
 *          则把报告对象换成 `choice`（避免环上重复出现同一组）。
 *          `expr_list_for_each_sym(prop->expr, e, sym)` 沿 `P_CHOICE` 的 `E_LIST` 迭代取值。
 *
 * @param[in] choice choice 主符号（带 `SYMBOL_CHOICE`）
 * @return 第一个成环符号（已尽量归一到 `choice`）；无环返回 NULL
 */
static struct symbol *sym_check_choice_deps(struct symbol *choice)
{
    struct symbol   *sym, *sym2;
    struct property *prop;
    struct expr     *e;

    prop = sym_get_choice_prop(choice);
    expr_list_for_each_sym(prop->expr, e, sym) sym->flags |= (SYMBOL_CHECK | SYMBOL_CHECKED);

    choice->flags |= (SYMBOL_CHECK | SYMBOL_CHECKED);
    sym2 = sym_check_sym_deps(choice);
    choice->flags &= ~SYMBOL_CHECK;

    if (sym2) {
        goto out;
    }

    expr_list_for_each_sym(prop->expr, e, sym)
    {
        sym2 = sym_check_sym_deps(sym);

        if (sym2) {
            fprintf(stderr, " -> %s", sym->name);
            break;
        }
    }
out:
    expr_list_for_each_sym(prop->expr, e, sym) sym->flags &= ~SYMBOL_CHECK;

    if (sym2 && sym_is_choice_value(sym2) && prop_get_symbol(sym_get_choice_prop(sym2)) == choice) {
        sym2 = choice;
    }

    return sym2;
}

/**
 * @brief 递归依赖环检测的对外入口（DFS 栈标志 + 报错）
 *
 * @details 用 `SYMBOL_CHECK` 标记「当前在递归栈上」、`SYMBOL_CHECKED` 标记「已查过」：
 *          - 命中 `SYMBOL_CHECK` 说明沿 `depends on`/`select`/`default` 走回了自身，
 *            在 stderr 打印 `文件:行:error: found recursive dependency: <名>` 并返回 `sym`；
 *          - 已带 `SYMBOL_CHECKED` 则直接返回 NULL（不重复查）；
 *          - choice 取值把检查转交其主 choice；choice 主符号走 `sym_check_choice_deps()`；
 *            普通符号压栈查 `sym_check_sym_deps()`。
 *          上层 `zconf.y` 对每个 `menu`/`symbol` 调用本函数，发现环即累计 `zconfnerrs`。
 *          返回值语义：非 NULL 表示「环在调用者之上还需继续上溯」；当返回的就是入参
 *          `sym`（自成环）时，本函数补打换行、`zconfnerrs++` 并返回 NULL 终止上溯。
 *
 * @param[in] sym 待检查依赖的符号
 * @return 继续向上传播的成环符号；自成环或无环返回 NULL
 */
struct symbol *sym_check_deps(struct symbol *sym)
{
    struct symbol   *sym2;
    struct property *prop;

    if (sym->flags & SYMBOL_CHECK) {
        fprintf(stderr, "%s:%d:error: found recursive dependency: %s", sym->prop->file->name, sym->prop->lineno, sym->name ? sym->name : "<choice>");
        return sym;
    }

    if (sym->flags & SYMBOL_CHECKED) {
        return NULL;
    }

    if (sym_is_choice_value(sym)) {
        /* for choice groups start the check with main choice symbol */
        prop = sym_get_choice_prop(sym);
        sym2 = sym_check_deps(prop_get_symbol(prop));
    } else if (sym_is_choice(sym)) {
        sym2 = sym_check_choice_deps(sym);
    } else {
        sym->flags |= (SYMBOL_CHECK | SYMBOL_CHECKED);
        sym2 = sym_check_sym_deps(sym);
        sym->flags &= ~SYMBOL_CHECK;
    }

    if (sym2) {
        fprintf(stderr, " -> %s", sym->name ? sym->name : "<choice>");

        if (sym2 == sym) {
            fprintf(stderr, "\n");
            zconfnerrs++;
            sym2 = NULL;
        }
    }

    return sym2;
}

/**
 * @brief 分配一条属性并追加到符号属性链末尾
 *
 * @details `malloc` + `memset` 清零，填入 `type`/`sym`，记录 `file = current_file`
 *          与 `lineno = zconf_lineno()`（供后续 `menu_warn`/`sym_check_deps` 定位报错行）。
 *          `sym` 非空时沿 `sym->prop` 走到尾节点把新属性挂上；`sym` 为 NULL 表示建一个
 *          暂不入链的属性（由调用方稍后自行挂载，如 `menu_add_prop` 处理无符号的
 *          `comment`/`menu` 时）。`expr`/`text`/`menu`/`visible` 留给调用者填。
 *
 * @param[in]     type 属性类型（`P_PROMPT`/`P_DEFAULT`/`P_RANGE`/`P_ENV` 等）
 * @param[in]     sym  归属符号，可为 NULL
 * @return 新建的属性对象，生命周期同符号（本文件不释放）
 *
 * @note `malloc` 返回值未判空即 `memset`，内存耗尽时解引用空指针——属代码现状，
 *       本批仅登记不改。
 */
struct property *prop_alloc(enum prop_type type, struct symbol *sym)
{
    struct property  *prop;
    struct property **propp;

    prop = malloc(sizeof(*prop));
    memset(prop, 0, sizeof(*prop));
    prop->type   = type;
    prop->sym    = sym;
    prop->file   = current_file;
    prop->lineno = zconf_lineno();

    /* append property to the prop list of symbol */
    if (sym) {
        for (propp = &sym->prop; *propp; propp = &(*propp)->next) {
        }

        *propp = prop;
    }

    return prop;
}

/**
 * @brief 取属性表达式所指向的符号
 *
 * @details 仅当 `prop->expr` 存在且类型为 `E_SYMBOL` 或 `E_LIST` 时返回其 `left.sym`：
 *          对 `P_DEFAULT`/`P_ENV` 这类以裸符号承载值的属性即取回该符号；对
 *          `P_CHOICE` 的 `E_LIST` 即取回**第一个** choice 取值。
 *          `sym_calc_value()`、`confdata.c`、`menu.c` 大量用它从属性反查符号。
 *          返回值只是引用，所有权归符号表；调用方不释放。
 *
 * @param[in] prop 属性指针，本函数假定非 NULL（无判空即解引用 `prop->expr`）
 * @return 表达式首符号；类型不符或无表达式返回 NULL
 *
 * @note 入参 `prop` 未判空；对 `E_LIST` 只返回链头 `left.sym`，
 *       需要遍历全部取值仍应配 `expr_list_for_each_sym()`。属代码现状，本批仅登记不改。
 */
struct symbol *prop_get_symbol(struct property *prop)
{
    if (prop->expr && (prop->expr->type == E_SYMBOL || prop->expr->type == E_LIST)) {
        return prop->expr->left.sym;
    }

    return NULL;
}

/**
 * @brief 把属性类型枚举翻译成可读英文名
 *
 * @details `P_PROMPT`→`"prompt"`、`P_ENV`→`"env"`、`P_COMMENT`→`"comment"`、
 *          `P_MENU`→`"menu"`、`P_DEFAULT`→`"default"`、`P_CHOICE`→`"choice"`、
 *          `P_SELECT`→`"select"`、`P_RANGE`→`"range"`；`P_UNKNOWN`（及越界值）返回
 *          `"unknown"`。返回串为字符串字面量，供 `zconfdump`/调试打印使用，调用方不释放。
 *
 * @param[in] type 属性类型
 * @return 只读的英文属性名
 */
const char *prop_get_type_name(enum prop_type type)
{
    switch (type) {
        case P_PROMPT:
            return "prompt";

        case P_ENV:
            return "env";

        case P_COMMENT:
            return "comment";

        case P_MENU:
            return "menu";

        case P_DEFAULT:
            return "default";

        case P_CHOICE:
            return "choice";

        case P_SELECT:
            return "select";

        case P_RANGE:
            return "range";

        case P_UNKNOWN:
            break;
        default:
            break;
    }

    return "unknown";
}

/**
 * @brief 为当前解析条目声明 `option env="NAME"`，绑定宿主环境变量
 *
 * @details 取 `current_entry->sym`（由 `menu.c` 的 `menu_add_option(T_OPT_ENV, arg)`
 *          在解析 `option env=` 时调用），打上 `SYMBOL_AUTO`（不主动写出到 `.config`）。
 *          先 `for_all_properties(..., P_ENV)` 查是否已有 `P_ENV`：有则比对环境变量名，
 *          不同名就用 `menu_warn` 报「重复定义环境变量符号」后返回——即一个符号最多
 *          一条 `P_ENV`。否则 `prop_alloc(P_ENV, sym)` 建属性、`expr_alloc_symbol`
 *          用常量符号编码变量名；把 `sym` 压入全局 `sym_env_list` 的 `E_LIST` 表头；
 *          最后若宿主环境存在该变量就 `sym_add_default(sym, getenv(env))` 播种默认值，
 *          否则 `menu_warn` 提示变量未定义。
 *
 * @param[in] env 环境变量名（字符串，内部按常量符号名 intern，不直接保存本指针）
 *
 * @note 已存在 `P_ENV` 分支里 `sym2 = prop_get_symbol(prop)` 后未判空即 `strcmp`，
 *       属性表达式残缺时会解引用空指针。属代码现状，本批仅登记不改。
 */
void prop_add_env(const char *env)
{
    struct symbol   *sym, *sym2;
    struct property *prop;
    char            *p;

    sym = current_entry->sym;
    sym->flags |= SYMBOL_AUTO;
    for_all_properties(sym, prop, P_ENV)
    {
        sym2 = prop_get_symbol(prop);

        if (strcmp(sym2->name, env)) {
            menu_warn(current_entry, "redefining environment symbol from %s", sym2->name);
        }

        return;
    }

    prop                    = prop_alloc(P_ENV, sym);
    prop->expr              = expr_alloc_symbol(sym_lookup(env, SYMBOL_CONST));

    sym_env_list            = expr_alloc_one(E_LIST, sym_env_list);
    sym_env_list->right.sym = sym;

    p                       = getenv(env);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (p) {
        sym_add_default(sym, p);
    } else {
        menu_warn(current_entry, "environment variable %s undefined", env);
    }
}
