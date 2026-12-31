/**
 * @file tools/openconf/expr.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file expr.c
 * @author Roman Zippel (zippel@linux-m68k.org)
 * @brief OpenConf 配置器的表达式构造、优化与三值求值实现
 *
 * @details `struct expr` 是配置语言里依赖（dep）、默认值（default）、可见性
 *          （`depends on`/`select` 条件）等子句的语法树，节点类型见 `enum expr_type`：
 *          `E_SYMBOL` 叶子、`E_NOT` 取反、`E_AND`/`E_OR` 二元连接、
 *          `E_EQUAL`/`E_UNEQUAL` 两符号值比较、`E_LIST` 符号链表、`E_RANGE` 取值区间。
 *          本文件提供三类能力：
 *          - 构造与复制：`expr_alloc_*()`、`expr_copy()`、`expr_free()`；
 *          - 规范化优化：`expr_eliminate_yn()`（吸收常量）、`expr_trans_bool()`、
 *            `expr_transform()`（德摩根/布尔比较归一）、`expr_eliminate_eq()` 与
 *            `expr_eliminate_dups()`（公共因子与重复项消除）、
 *            `expr_extract_eq_*()`、`expr_trans_compare()`；
 *          - 求值与打印：`expr_calc_value()`、`expr_compare_type()`、`expr_print()`
 *            及文件/`gstr` 两个输出封装。
 *          求值采用 **三值格** `no(0) < mod(1) < yes(2)`：`E_AND` 取小、`E_OR` 取大、
 *          `E_NOT` 为 `2 - x`（故 `!'m'` 仍是 `'m'`）。该格上**没有独立的「未知」取值**
 *          ——`S_UNKNOWN` 是符号类型而非三值，未定符号由 `sym_calc_value()` 递归求出
 *          确定值后才参与运算，因此 `expr_calc_value()` 恒返回 `no`/`mod`/`yes`，
 *          且 `E_AND`/`E_OR` **不做短路**：左右子树都会被求值。
 *          优化函数普遍就地改写树并释放被吸收的节点，调用方必须接收返回值
 *          （形如 `e = expr_eliminate_yn(e);`）。
 *          本文件是构建期主机侧代码，只在 openconf/mconf 等配置工具里运行，
 *          不参与 hypervisor 自身运行期。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

#define DEBUG_EXPR 0 /**< 置 1 时打印 `expr_eq()`/`expr_join_*()` 的化简尝试过程 */

/**
 * @brief 分配一个只含单个符号的叶子节点 `E_SYMBOL`
 *
 * @details 构造形态就是裸符号 `sym`：`type = E_SYMBOL`、`left.sym = sym`，
 *          `right` 因 `memset` 清零而未使用。传入 `&symbol_yes`/`&symbol_no`
 *          即得到常量 `y`/`n`，本文件各优化函数都用这一手段写入单位元。
 *          新节点所有权交给调用者，用 `expr_free()` 释放；符号本身仍归符号表所有。
 *
 * @param[in] sym 叶子符号，直接引用符号表中的既有对象，不复制
 * @return 新建的 `E_SYMBOL` 节点
 *
 * @note `malloc` 返回值未判空即 `memset`，内存耗尽时会解引用空指针；
 *       下同的 `expr_alloc_one()`/`expr_alloc_two()`/`expr_alloc_comp()` 一样。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_alloc_symbol(struct symbol *sym)
{
    struct expr *e = malloc(sizeof(*e));
    memset(e, 0, sizeof(*e));
    e->type     = E_SYMBOL;
    e->left.sym = sym;
    return e;
}

/**
 * @brief 分配一个单子节点，右子留空
 *
 * @details 形态为 `type` + `left.expr = ce`、`right.expr = NULL`。两种典型用法：
 *          - `type == E_NOT`：构造取反节点 `!ce`；
 *          - `type == E_LIST`：构造符号链表节点，`ce` 成为本节点的下一链指针
 *            （`expr_list_for_each_sym()` 沿 `left.expr` 前进、取 `right.sym` 为元素），
 *            `right.sym` 由调用者随后填写；`menu.c` 把元素追加到表尾，
 *            `symbol.c` 的 `sym_env_list` 则压到表头。
 *          `ce` 的所有权随本调用转移给新节点。
 *
 * @param[in] type 节点类型，本仓库实际用于 `E_NOT`/`E_LIST`
 * @param[in] ce   左子表达式，允许为 NULL
 * @return 新建的单子节点
 */
struct expr *expr_alloc_one(enum expr_type type, struct expr *ce)
{
    struct expr *e = malloc(sizeof(*e));
    memset(e, 0, sizeof(*e));
    e->type      = type;
    e->left.expr = ce;
    return e;
}

/**
 * @brief 分配一个左右子齐备的二元节点
 *
 * @details 形态为 `type` + `left.expr = e1` + `right.expr = e2`，用于 `E_AND`/`E_OR`
 *          连接（`expr_alloc_and()`/`expr_alloc_or()` 与 `expr_extract_eq()` 都经此
 *          组装）。注意 `E_LIST` 不走本函数：链表的 `right` 槽存的是 `right.sym` 符号，
 *          由 `expr_alloc_one()` 建头后由调用者填写。`e1`、`e2` 的所有权转移给新节点。
 *          本函数不检查 NULL：传 `E_AND`/`E_OR` 而某一子为 NULL 会造出
 *          `expr_eliminate_yn()`/`expr_calc_value()` 无法处理的残缺节点。
 *
 * @param[in] type 节点类型
 * @param[in] e1   左子表达式
 * @param[in] e2   右子表达式
 * @return 新建的二元节点
 */
struct expr *expr_alloc_two(enum expr_type type, struct expr *e1, struct expr *e2)
{
    struct expr *e = malloc(sizeof(*e));
    memset(e, 0, sizeof(*e));
    e->type       = type;
    e->left.expr  = e1;
    e->right.expr = e2;
    return e;
}

/**
 * @brief 分配一个比较/区间节点，两个操作数都是符号
 *
 * @details 形态为 `type` + `left.sym = s1` + `right.sym = s2`，用于
 *          `E_EQUAL`（`s1 = s2`）、`E_UNEQUAL`（`s1 != s2`）与
 *          `E_RANGE`（`zconf.y` 里 `range s1 s2` 构造成 `[s1 s2]`）。
 *          `s2` 通常是带 `SYMBOL_CONST` 标志的常量符号（`y`/`m`/`n`）或字符串/数值符号。
 *          两个符号都只被引用、不被持有。
 *
 * @param[in] type `E_EQUAL`/`E_UNEQUAL`/`E_RANGE`
 * @param[in] s1   左操作数符号
 * @param[in] s2   右操作数符号
 * @return 新建的比较节点
 *
 * @note `malloc` 返回值未判空即 `memset`，内存耗尽时会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_alloc_comp(enum expr_type type, struct symbol *s1, struct symbol *s2)
{
    struct expr *e = malloc(sizeof(*e));
    memset(e, 0, sizeof(*e));
    e->type      = type;
    e->left.sym  = s1;
    e->right.sym = s2;
    return e;
}

/**
 * @brief 用 `E_AND` 连接两个表达式，空操作数按恒真单位元跳过
 *
 * @details 把 `NULL` 视作逻辑真（`&&` 的单位元），从而避免为“无依赖”造出多余的
 *          常量节点：
 *          - `e1 == NULL`：原样返回 `e2`；
 *          - `e1`、`e2` 皆非空：返回 `expr_alloc_two(E_AND, e1, e2)`；
 *          - 仅 `e2 == NULL`：原样返回 `e1`。
 *          因此返回值可能与某个入参是同一指针，调用方不能再对该入参二次释放；
 *          两个入参的子树所有权一并转移给返回的树。
 *          典型用法见 `menu.c` 的依赖合并：
 *          `basedep = expr_alloc_and(expr_copy(parentdep), basedep);`
 *
 * @param[in] e1 左表达式，允许 NULL
 * @param[in] e2 右表达式，允许 NULL
 * @return 连接后的表达式；两个入参都为 NULL 时返回 NULL
 */
struct expr *expr_alloc_and(struct expr *e1, struct expr *e2)
{
    if (!e1) {
        return e2;
    }

    return e2 ? expr_alloc_two(E_AND, e1, e2) : e1;
}

/**
 * @brief 用 `E_OR` 连接两个表达式，空操作数按恒假单位元跳过
 *
 * @details 与 `expr_alloc_and()` 结构完全对称，只是节点类型为 `E_OR`，且把 `NULL`
 *          视作逻辑假（`||` 的单位元，等价于常量 'n'）：
 *          - `e1 == NULL`：原样返回 `e2`；
 *          - `e1`、`e2` 皆非空：返回 `expr_alloc_two(E_OR, e1, e2)`；
 *          - 仅 `e2 == NULL`：原样返回 `e1`。
 *          返回值可能与入参共用指针，调用方据此决定是否 `expr_copy()`；
 *          `expr_calc_value()` 对 `NULL` 返回 `yes`，故本函数配出的 `OR` 树
 *          在“空条件”语义上与 `expr_alloc_and()` 相反，调用处需自行匹配。
 *
 * @param[in] e1 左表达式，允许 NULL
 * @param[in] e2 右表达式，允许 NULL
 * @return 连接后的表达式；两个入参都为 NULL 时返回 NULL
 */
struct expr *expr_alloc_or(struct expr *e1, struct expr *e2)
{
    if (!e1) {
        return e2;
    }

    return e2 ? expr_alloc_two(E_OR, e1, e2) : e1;
}

/**
 * @brief 深拷贝一棵表达式树，符号指针保持共享
 *
 * @details 先 `malloc` 并用 `memcpy` 整体复制表头（`type` 与两个 `union` 成员），
 *          再按节点类型修正子树，使原树与新树互不共享 `struct expr` 节点：
 *          - `E_SYMBOL`：只共享 `left.sym` 指向的符号；
 *          - `E_NOT`：递归复制 `left.expr`；
 *          - `E_EQUAL`/`E_UNEQUAL`：只共享 `left.sym`、`right.sym` 两个符号；
 *          - `E_AND`/`E_OR`/`E_LIST`：递归复制左、右两棵子树；
 *          - 其余类型（`E_NONE`、`E_RANGE`）：打印 `can't copy type %d` 后
 *            释放新节点并返回 NULL。
 *          `expr_eq()`、`menu.c` 的依赖合并都靠它取得可独立改写的副本。
 *
 * @param[in] org 待复制的原树根节点，允许 NULL
 * @return 新树根；`org` 为 NULL 时返回 NULL，类型不可复制时同样返回 NULL
 *
 * @note `E_LIST` 与 `E_AND`/`E_OR` 共用同一组 case，会把 `right.sym`（符号指针）当成
 *       `right.expr`（表达式指针）递归复制；而本仓库的 `E_LIST` 一律由
 *       `expr_alloc_one()` + `right.sym` 构造，复制这类链表会解析错指针。
 *       `E_RANGE` 节点无法复制（落进 `default`，`range` 属性的表达式取副本只会得到
 *       NULL 并在 stdout 打印提示）；递归复制中某一子树失败时，已成功复制的另一子树
 *       不会被释放；`E_RANGE`/`E_LIST` 一类未识别类型也不报错给调用者。
 *       `malloc` 返回值未判空即 `memcpy`。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_copy(struct expr *org)
{
    struct expr *e;

    if (!org) {
        return NULL;
    }

    e = malloc(sizeof(*org));
    memcpy(e, org, sizeof(*org));

    switch (org->type) {
        case E_SYMBOL:
            e->left = org->left;
            break;

        case E_NOT:
            e->left.expr = expr_copy(org->left.expr);
            break;

        case E_EQUAL:
        case E_UNEQUAL:
            e->left.sym  = org->left.sym;
            e->right.sym = org->right.sym;
            break;

        case E_AND:
        case E_OR:
        case E_LIST:
            e->left.expr  = expr_copy(org->left.expr);
            e->right.expr = expr_copy(org->right.expr);
            break;

        default:
            printf("can't copy type %d\n", e->type);
            free(e);
            e = NULL;
            break;
    }

    return e;
}

/**
 * @brief 释放表达式树占用的节点内存（不释放其中的符号）
 *
 * @details 自顶向下按类型递归：
 *          - `NULL`：直接返回；
 *          - `E_SYMBOL`、`E_EQUAL`、`E_UNEQUAL`：只 `free(e)`，符号本体属于
 *            符号表，绝不释放；
 *          - `E_AND`/`E_OR`：先递归释放左右子树，再 `free(e)`；
 *          - `E_NOT`：只递归释放 `left.expr`，随后 **直接 `return`**；
 *          - 其它类型（`E_LIST`、`E_RANGE`、`E_NONE`）：打印
 *            `how to free type %d?` 后仍会 `free(e)`，但其子节点/链表不再回收。
 *
 * @param[in] e 待释放的树根，允许 NULL；调用后不得再使用该指针
 *
 * @note `E_NOT` 分支释放子节点后用 `return` 提前退出，未 `free(e)` 自身，
 *       取反节点因此泄漏；`E_LIST` 走 `default` 分支时其 `left.expr` 链表也不会
 *       被释放。属代码现状，本批仅登记不改。
 */
void expr_free(struct expr *e)
{
    if (!e) {
        return;
    }

    switch (e->type) {
        case E_SYMBOL:
            break;

        case E_NOT:
            expr_free(e->left.expr);
            return;

        case E_EQUAL:
        case E_UNEQUAL:
            break;

        case E_OR:
        case E_AND:
            expr_free(e->left.expr);
            expr_free(e->right.expr);
            break;

        default:
            printf("how to free type %d?\n", e->type);
            break;
    }

    free(e);
}

/** @name 化简过程的共享状态与二级指针别名
 * @{
 */
static int trans_count; /**< 单轮化简成功替换的次数；`expr_eliminate_dups()` 用它判断是否收敛，`expr_eq()` 比较前会暂存并回滚 */

#define e1 (*ep1) /**< 把 `struct expr **ep1` 伪装成普通左操作数指针，便于就地改写调用者持有的子树 */
#define e2 (*ep2) /**< 同上，对应右操作数 `struct expr **ep2`；函数体内可再次 `#define`/`#undef` 同名别名 */
/**@}*/

/**
 * @brief 在两棵同型连接树之间提取公共因子，并就地替换为相应单位元
 *
 * @details `type` 为 `E_OR` 或 `E_AND`，`ep1`/`ep2` 通过文件内的 `e1`/`e2` 宏
 *          直接改写调用者持有的子树指针。算法按连接词自顶向下分配：
 *          - `e1` 本身就是 `type` 节点：把它拆开，让 `e2` 依次与左、右子树比较后返回；
 *          - `e2` 本身就是 `type` 节点：对称地让 `e1` 与 `e2` 的左、右子树比较后返回；
 *          - 两侧都是 `E_SYMBOL` 且指向同一个 `symbol_yes`/`symbol_no`：返回，
 *            常量交给 `expr_eliminate_yn()` 处理；
 *          - `expr_eq(e1, e2)` 成立：说明这两支完全相同，`expr_free()` 释放两者，
 *            左支与右支都替换成该连接词的单位元（`E_OR` 用 `'n'`，`E_AND` 用 `'y'`），
 *            `trans_count` 加一。上层化简再把单位元吸收掉，形如
 *            `(a && b) || (a && c)` 中的 `a` 就被提取为公共因子。
 *          两个 `e1`/`e2` 的原始指针都不许为 NULL，本函数不做判空。
 *
 * @param[in]     type 连接词类型，`E_OR` 或 `E_AND`
 * @param[in,out] ep1  左操作数的树根指针的地址，命中时被改写为单位元叶子
 * @param[in,out] ep2  右操作数的树根指针的地址，命中时被改写为单位元叶子
 *
 * @note `switch (type)` 的 `default` 分支什么都不写入，却已经先释放了 `e1`、`e2`，
 *       若调用方传入 `E_OR`/`E_AND` 之外的类型会留下悬空指针；正确性完全依赖
 *       `expr_eliminate_eq()` 只传这两种类型。属代码现状，本批仅登记不改。
 */
static void __expr_eliminate_eq(enum expr_type type, struct expr **ep1, struct expr **ep2)
{
    if (e1->type == type) {
        __expr_eliminate_eq(type, &e1->left.expr, &e2);
        __expr_eliminate_eq(type, &e1->right.expr, &e2);
        return;
    }

    if (e2->type == type) {
        __expr_eliminate_eq(type, &e1, &e2->left.expr);
        __expr_eliminate_eq(type, &e1, &e2->right.expr);
        return;
    }

    if (e1->type == E_SYMBOL && e2->type == E_SYMBOL && e1->left.sym == e2->left.sym && (e1->left.sym == &symbol_yes || e1->left.sym == &symbol_no)) {
        return;
    }

    if (!expr_eq(e1, e2)) {
        return;
    }

    trans_count++;
    expr_free(e1);
    expr_free(e2);

    switch (type) {
        case E_OR:
            e1 = expr_alloc_symbol(&symbol_no);
            e2 = expr_alloc_symbol(&symbol_no);
            break;

        case E_AND:
            e1 = expr_alloc_symbol(&symbol_yes);
            e2 = expr_alloc_symbol(&symbol_yes);
            break;

        default:;
    }
}

/**
 * @brief 对两棵表达式树提取公共 `E_OR`/`E_AND` 因子并吸收常量
 *
 * @details 先判空：`*ep1` 或 `*ep2` 为 NULL 时立即返回（NULL 表示该侧没有依赖，
 *          谈不上公共因子）。
 *          随后按 `e1` 顶层的连接词调用 `__expr_eliminate_eq()`；注意 `case E_OR:`
 *          与 `case E_AND:` 之后没有 `break`，会落入空的 `default`，属无害穿透。
 *          若两棵树顶层连接词不同，再按 `e2` 的类型补做一轮分配，以覆盖
 *          `(a || b) && a` 这类混型组合。最后把两侧各交给
 *          `expr_eliminate_yn()` 吸收上一步写入的 `'y'`/`'n'` 单位元，
 *          并通过 `e1 =`、`e2 =` 宏把化简结果写回调用者的指针。
 *          本函数只处理一层“顶层连接词”，深层需要调用方继续迭代
 *          （`expr_eliminate_dups()`、`expr_eq()` 就是这么用的）。
 *
 * @param[in,out] ep1 第一棵树的根指针地址；原地被化简
 * @param[in,out] ep2 第二棵树的根指针地址；原地被化简
 *
 * @note 首个 `switch` 的两个 `case` 缺 `break`，靠穿透到空 `default` 结束；
 *       `expr_eliminate_yn()` 若把树根换成别的节点，本函数已通过二级指针正确回写，
 *       但调用方仍必须使用 `*ep1`/`*ep2` 而不是旧指针。属代码现状，本批仅登记不改。
 */
void expr_eliminate_eq(struct expr **ep1, struct expr **ep2)
{
    if (!e1 || !e2) {
        return;
    }

    switch (e1->type) {
        case E_OR:
        case E_AND:
            __expr_eliminate_eq(e1->type, ep1, ep2);

        default:;
    }

    if (e1->type != e2->type) {
        switch (e2->type) {
            case E_OR:
            case E_AND:
                __expr_eliminate_eq(e2->type, ep1, ep2);

            default:;
        }
    }

    e1 = expr_eliminate_yn(e1);
    e2 = expr_eliminate_yn(e2);
}

#undef e1
#undef e2

/**
 * @brief 判断两棵表达式树在布尔/三值语义上是否等价
 *
 * @details 先比较节点类型，不同即不等，再按类型分支：
 *          - `E_EQUAL`/`E_UNEQUAL`：左右两个符号指针都相同才算等；
 *          - `E_SYMBOL`：只看 `left.sym` 指针（同一符号必同名同值）；
 *          - `E_NOT`：递归比较被取反的子树；
 *          - `E_AND`/`E_OR`：把两棵树各自深拷贝出来，记录当前 `trans_count`，
 *            对副本调用 `expr_eliminate_eq()` 提取公共因子，最后检查两边是否都
 *            化简成了同一个常量符号（`'y'` 或 `'n'`）；随后释放两副本并把
 *            `trans_count` 回滚到进入时的值，避免影响外层的收敛判断；
 *          - `E_LIST`/`E_RANGE`/`E_NONE`：源码注释写明应当 panic，实际只是穿透到
 *            `default` 并返回 0（不等）。
 *          因此 `(a && b) || (a && c)` 与 `(a && (b || c))` 会被判为等价，
 *          而 `a = 'y'` 与裸符号 `a` 会被判为不等（类型不同即返回 0），
 *          尽管两者求值结果相同。
 *
 * @param[in] e1 第一棵树，不允许 NULL（本函数直接解引用 `e1->type`）
 * @param[in] e2 第二棵树，不允许 NULL
 * @return 等价返回 1，否则返回 0；`E_LIST`/`E_RANGE`/`E_NONE` 一律返回 0
 *
 * @note 未判空即解引用两个入参，`expr_join_or()`/`expr_join_and()`/
 *       `expr_eliminate_dups1()` 在操作数为 NULL 时会崩溃；`E_AND`/`E_OR` 分支里
 *       `expr_copy()` 若返回 NULL（子树含 `E_RANGE`）同样会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
int expr_eq(struct expr *e1, struct expr *e2)
{
    int res, old_count;

    if (e1->type != e2->type) {
        return 0;
    }

    switch (e1->type) {
        case E_EQUAL:
        case E_UNEQUAL:
            return e1->left.sym == e2->left.sym && e1->right.sym == e2->right.sym;

        case E_SYMBOL:
            return e1->left.sym == e2->left.sym;

        case E_NOT:
            return expr_eq(e1->left.expr, e2->left.expr);

        case E_AND:
        case E_OR:
            e1        = expr_copy(e1);
            e2        = expr_copy(e2);
            old_count = trans_count;
            expr_eliminate_eq(&e1, &e2);
            res = (e1->type == E_SYMBOL && e2->type == E_SYMBOL && e1->left.sym == e2->left.sym);
            expr_free(e1);
            expr_free(e2);
            trans_count = old_count;
            return res;

        case E_LIST:
        case E_RANGE:
        case E_NONE:
            /* panic */
            ;
        default:
            break;
    }

    if (DEBUG_EXPR) {
        expr_fprint(e1, stdout);
        printf(" = ");
        expr_fprint(e2, stdout);
        printf(" ?\n");
    }

    return 0;
}

/**
 * @brief 吸收常量符号：把与 `'y'`/`'n'` 连接的 `E_AND`/`E_OR` 节点就地折叠
 *
 * @details 递归下降，只处理 `E_AND`、`E_OR` 两种连接节点，其余类型原样返回：
 *          - `E_AND`：先化简两棵子树，然后按吸收律
 *            `x && 'n' -> 'n'`（释放左右子树，本节点改写为 `E_SYMBOL`，
 *            `left.sym = &symbol_no`，`right.expr = NULL`）、
 *            `x && 'y' -> x`（浅释放常量节点，把另一侧节点内容整体搬进本节点
 *            `*e = *(e->left.expr)`，再释放搬走的那个空壳）；左右两侧都判；
 *          - `E_OR`：对偶地实现 `x || 'y' -> 'y'` 与 `x || 'n' -> x`；
 *          - `e == NULL`：直接返回 NULL。
 *          搬移用浅 `free()` 而非 `expr_free()`，被搬走的常量节点必是 `E_SYMBOL`
 *          叶子，故不会泄漏其子树（它没有子树）。
 *          因为可能把根节点内容整体换掉，**调用方必须接收返回值**，
 *          形如 `e = expr_eliminate_yn(e);`。
 *
 * @param[in] e 待化简的树，允许 NULL
 * @return 化简后的树根；通常仍是同一个指针，但节点内容可能已被替换
 *
 * @note 不递归进入 `E_NOT`/`E_LIST` 等其它类型，故 `!(a && 'y')` 内部的常量不会被
 *       折叠；`case E_AND`/`case E_OR` 分支直接解引用 `e->left.expr`/`e->right.expr`，
 *       若树里有 `expr_alloc_two()` 造出的单子残缺节点会崩溃。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_eliminate_yn(struct expr *e)
{
    struct expr *tmp;

    if (e) {
        switch (e->type) {
            case E_AND:
                e->left.expr  = expr_eliminate_yn(e->left.expr);
                e->right.expr = expr_eliminate_yn(e->right.expr);

                if (e->left.expr->type == E_SYMBOL) {
                    if (e->left.expr->left.sym == &symbol_no) {
                        expr_free(e->left.expr);
                        expr_free(e->right.expr);
                        e->type       = E_SYMBOL;
                        e->left.sym   = &symbol_no;
                        e->right.expr = NULL;
                        return e;
                    } else if (e->left.expr->left.sym == &symbol_yes) {
                        free(e->left.expr);
                        tmp = e->right.expr;
                        *e  = *(e->right.expr);
                        free(tmp);
                        return e;
                    }
                }

                if (e->right.expr->type == E_SYMBOL) {
                    if (e->right.expr->left.sym == &symbol_no) {
                        expr_free(e->left.expr);
                        expr_free(e->right.expr);
                        e->type       = E_SYMBOL;
                        e->left.sym   = &symbol_no;
                        e->right.expr = NULL;
                        return e;
                    } else if (e->right.expr->left.sym == &symbol_yes) {
                        free(e->right.expr);
                        tmp = e->left.expr;
                        *e  = *(e->left.expr);
                        free(tmp);
                        return e;
                    }
                }

                break;

            case E_OR:
                e->left.expr  = expr_eliminate_yn(e->left.expr);
                e->right.expr = expr_eliminate_yn(e->right.expr);

                if (e->left.expr->type == E_SYMBOL) {
                    if (e->left.expr->left.sym == &symbol_no) {
                        free(e->left.expr);
                        tmp = e->right.expr;
                        *e  = *(e->right.expr);
                        free(tmp);
                        return e;
                    } else if (e->left.expr->left.sym == &symbol_yes) {
                        expr_free(e->left.expr);
                        expr_free(e->right.expr);
                        e->type       = E_SYMBOL;
                        e->left.sym   = &symbol_yes;
                        e->right.expr = NULL;
                        return e;
                    }
                }

                if (e->right.expr->type == E_SYMBOL) {
                    if (e->right.expr->left.sym == &symbol_no) {
                        free(e->right.expr);
                        tmp = e->left.expr;
                        *e  = *(e->left.expr);
                        free(tmp);
                        return e;
                    } else if (e->right.expr->left.sym == &symbol_yes) {
                        expr_free(e->left.expr);
                        expr_free(e->right.expr);
                        e->type       = E_SYMBOL;
                        e->left.sym   = &symbol_yes;
                        e->right.expr = NULL;
                        return e;
                    }
                }

                break;

            default:;
        }
    }

    return e;
}

/**
 * @brief 把三值符号的“非 `'n'`”比较降级为布尔语义的裸符号（`FOO != n => FOO`）
 *
 * @details 递归下降：
 *          - `E_AND`/`E_OR`/`E_NOT`：对左、右子树各调用一次本函数（`E_NOT` 的
 *            `right.expr` 恒为 NULL，递归后立即返回 NULL，无副作用）；
 *          - `E_UNEQUAL`：若 `left.sym` 的类型是 `S_TRISTATE` 且 `right.sym` 就是
 *            `&symbol_no`，把节点改写为 `E_SYMBOL`（`left.sym` 保持不变）、
 *            `right.sym = NULL`，即 `FOO != 'n'` 直接写成 `FOO`；
 *          - 其余类型不动。
 *          `menu.c` 在依赖化简之后，对非 `S_TRISTATE` 的菜单符号调用它，
 *          让打印出来的 `depends on` 条件更简洁。返回值仍是同一个根指针，
 *          但节点内容已被就地改写。
 *
 * @param[in] e 待转换的树，允许 NULL
 * @return 入参本身（`NULL` 时返回 `NULL`）
 *
 * @note 转换条件不对称：`FOO = 'y'` 不会退化成 `FOO`（那是 `expr_transform()` 的
 *       职责）；解引用 `e->left.sym->type` 前未确认 `left.sym` 非空。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_trans_bool(struct expr *e)
{
    if (!e) {
        return NULL;
    }

    switch (e->type) {
        case E_AND:
        case E_OR:
        case E_NOT:
            e->left.expr  = expr_trans_bool(e->left.expr);
            e->right.expr = expr_trans_bool(e->right.expr);
            break;

        case E_UNEQUAL:

            // FOO!=n -> FOO
            if (e->left.sym->type == S_TRISTATE) {
                if (e->right.sym == &symbol_no) {
                    e->type      = E_SYMBOL;
                    e->right.sym = NULL;
                }
            }

            break;

        default:;
    }

    return e;
}

/**
 * @brief 尝试把 `e1 || e2` 合并成更简单的等价表达式
 *
 * @details 只对“同一个布尔/三值符号上的两个原子条件”做真值表合并，
 *          任何不匹配的情况一律返回 NULL 表示“无法合并”。判定顺序：
 *          1. `expr_eq(e1, e2)`：两边语义相同，返回 `expr_copy(e1)`（`x || x -> x`）；
 *          2. 两侧顶层类型必须落在 `E_EQUAL`/`E_UNEQUAL`/`E_SYMBOL`/`E_NOT` 之内；
 *          3. 取出两侧涉及的符号：`E_NOT` 时向下看一层
 *             （`e1` 的取反允许内层是三种原子式，`e2` 的取反只允许内层是
 *             `E_SYMBOL`，两侧宽松程度不同）；
 *          4. `sym1 != sym2`，或符号类型不是 `S_BOOLEAN`/`S_TRISTATE`：不合并；
 *          5. `S_TRISTATE` 的三条互补律：
 *             `(a='y') || (a='m') -> (a!='n')`、
 *             `(a='y') || (a='n') -> (a!='m')`、
 *             `(a='m') || (a='n') -> (a!='y')`；
 *          6. `S_BOOLEAN` 的排中律：`!a || a -> 'y'`；
 *          7. 以上都不成立时，若 `DEBUG_EXPR` 为 1 会打印
 *            `optimize (...) || (...)?` 便于调试，最后返回 NULL。
 *          合并成功时返回**新分配**的节点，`e1`、`e2` 的所有权仍归调用方。
 *
 * @param[in] e1 `OR` 左操作数，不允许 NULL
 * @param[in] e2 `OR` 右操作数，不允许 NULL
 * @return 合并后的新表达式；无法合并时返回 NULL
 *
 * @note 排中律分支的条件写成 `sym1->type == S_BOOLEAN && sym1 == sym2`，其中
 *       `sym1 == sym2` 在第 4 步已经判过，是冗余判断；对 `S_BOOLEAN` 的
 *       `(a='y') || (a='n')` 这类永真式也不会被折叠成 `'y'`。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_join_or(struct expr *e1, struct expr *e2)
{
    struct expr   *tmp;
    struct symbol *sym1, *sym2;

    if (expr_eq(e1, e2)) {
        return expr_copy(e1);
    }

    if (e1->type != E_EQUAL && e1->type != E_UNEQUAL && e1->type != E_SYMBOL && e1->type != E_NOT) {
        return NULL;
    }

    if (e2->type != E_EQUAL && e2->type != E_UNEQUAL && e2->type != E_SYMBOL && e2->type != E_NOT) {
        return NULL;
    }

    if (e1->type == E_NOT) {
        tmp = e1->left.expr;

        if (tmp->type != E_EQUAL && tmp->type != E_UNEQUAL && tmp->type != E_SYMBOL) {
            return NULL;
        }

        sym1 = tmp->left.sym;
    } else {
        sym1 = e1->left.sym;
    }

    if (e2->type == E_NOT) {
        if (e2->left.expr->type != E_SYMBOL) {
            return NULL;
        }

        sym2 = e2->left.expr->left.sym;
    } else {
        sym2 = e2->left.sym;
    }

    if (sym1 != sym2) {
        return NULL;
    }

    if (sym1->type != S_BOOLEAN && sym1->type != S_TRISTATE) {
        return NULL;
    }

    if (sym1->type == S_TRISTATE) {
        if (e1->type == E_EQUAL && e2->type == E_EQUAL &&
            ((e1->right.sym == &symbol_yes && e2->right.sym == &symbol_mod) || (e1->right.sym == &symbol_mod && e2->right.sym == &symbol_yes))) {
            // (a='y') || (a='m') -> (a!='n')
            return expr_alloc_comp(E_UNEQUAL, sym1, &symbol_no);
        }

        if (e1->type == E_EQUAL && e2->type == E_EQUAL &&
            ((e1->right.sym == &symbol_yes && e2->right.sym == &symbol_no) || (e1->right.sym == &symbol_no && e2->right.sym == &symbol_yes))) {
            // (a='y') || (a='n') -> (a!='m')
            return expr_alloc_comp(E_UNEQUAL, sym1, &symbol_mod);
        }

        if (e1->type == E_EQUAL && e2->type == E_EQUAL &&
            ((e1->right.sym == &symbol_mod && e2->right.sym == &symbol_no) || (e1->right.sym == &symbol_no && e2->right.sym == &symbol_mod))) {
            // (a='m') || (a='n') -> (a!='y')
            return expr_alloc_comp(E_UNEQUAL, sym1, &symbol_yes);
        }
    }

    if (sym1->type == S_BOOLEAN && sym1 == sym2) {
        if ((e1->type == E_NOT && e1->left.expr->type == E_SYMBOL && e2->type == E_SYMBOL) ||
            (e2->type == E_NOT && e2->left.expr->type == E_SYMBOL && e1->type == E_SYMBOL)) {
            return expr_alloc_symbol(&symbol_yes);
        }
    }

    if (DEBUG_EXPR) {
        printf("optimize (");
        expr_fprint(e1, stdout);
        printf(") || (");
        expr_fprint(e2, stdout);
        printf(")?\n");
    }

    return NULL;
}

/**
 * @brief 尝试把 `e1 && e2` 合并成更简单的等价表达式
 *
 * @details 结构与 `expr_join_or()` 前半部分相同（先 `expr_eq()` 判同，再限定原子类型、
 *          取符号、要求同一符号且类型为 `S_BOOLEAN`/`S_TRISTATE`），随后按真值表合并：
 *          - 通用三条：`(a) && (a='y') -> (a='y')`、
 *            `(a) && (a!='n') -> (a)`、`(a) && (a!='m') -> (a='y')`；
 *          - `S_TRISTATE` 的等值/不等值组合：`(a='b') && (a!='c')`，当 `b`、`c` 都带
 *            `SYMBOL_CONST` 标志时，`b != c` 取 `(a='b')`，`b == c` 取 `'n'`；
 *          - `S_TRISTATE` 的三条互补律：
 *            `(a!='y') && (a!='n') -> (a='m')`、
 *            `(a!='y') && (a!='m') -> (a='n')`、
 *            `(a!='m') && (a!='n') -> (a='y')`；
 *          - 末段显式列出四种“不可再化简”的组合并返回 NULL。
 *          合并成功时返回**新分配**的节点，`e1`、`e2` 所有权仍归调用方。
 *
 * @param[in] e1 `AND` 左操作数，不允许 NULL
 * @param[in] e2 `AND` 右操作数，不允许 NULL
 * @return 合并后的新表达式；无法合并时返回 NULL
 *
 * @note 本函数与 `expr_join_or()` 都是非静态函数，却没有任何头文件原型，
 *       只能靠本文件内的调用点使用；`(a='b') && (a!='c')` 分支里若只有 `b`、`c`
 *       之一带 `SYMBOL_CONST`，会跳过本条判断继续往下匹配，最终多半返回 NULL；
 *       变量 `sym2` 被复用为右侧常量符号，此后 `sym1 == sym2` 的判断已不代表
 *       第 4 步的结论。属代码现状，本批仅登记不改。
 */
struct expr *expr_join_and(struct expr *e1, struct expr *e2)
{
    struct expr   *tmp;
    struct symbol *sym1, *sym2;

    if (expr_eq(e1, e2)) {
        return expr_copy(e1);
    }

    if (e1->type != E_EQUAL && e1->type != E_UNEQUAL && e1->type != E_SYMBOL && e1->type != E_NOT) {
        return NULL;
    }

    if (e2->type != E_EQUAL && e2->type != E_UNEQUAL && e2->type != E_SYMBOL && e2->type != E_NOT) {
        return NULL;
    }

    if (e1->type == E_NOT) {
        tmp = e1->left.expr;

        if (tmp->type != E_EQUAL && tmp->type != E_UNEQUAL && tmp->type != E_SYMBOL) {
            return NULL;
        }

        sym1 = tmp->left.sym;
    } else {
        sym1 = e1->left.sym;
    }

    if (e2->type == E_NOT) {
        if (e2->left.expr->type != E_SYMBOL) {
            return NULL;
        }

        sym2 = e2->left.expr->left.sym;
    } else {
        sym2 = e2->left.sym;
    }

    if (sym1 != sym2) {
        return NULL;
    }

    if (sym1->type != S_BOOLEAN && sym1->type != S_TRISTATE) {
        return NULL;
    }

    if ((e1->type == E_SYMBOL && e2->type == E_EQUAL && e2->right.sym == &symbol_yes) ||
        (e2->type == E_SYMBOL && e1->type == E_EQUAL && e1->right.sym == &symbol_yes)) {
        // (a) && (a='y') -> (a='y')
        return expr_alloc_comp(E_EQUAL, sym1, &symbol_yes);
    }

    if ((e1->type == E_SYMBOL && e2->type == E_UNEQUAL && e2->right.sym == &symbol_no) ||
        (e2->type == E_SYMBOL && e1->type == E_UNEQUAL && e1->right.sym == &symbol_no)) {
        // (a) && (a!='n') -> (a)
        return expr_alloc_symbol(sym1);
    }

    if ((e1->type == E_SYMBOL && e2->type == E_UNEQUAL && e2->right.sym == &symbol_mod) ||
        (e2->type == E_SYMBOL && e1->type == E_UNEQUAL && e1->right.sym == &symbol_mod)) {
        // (a) && (a!='m') -> (a='y')
        return expr_alloc_comp(E_EQUAL, sym1, &symbol_yes);
    }

    if (sym1->type == S_TRISTATE) {
        if (e1->type == E_EQUAL && e2->type == E_UNEQUAL) {
            // (a='b') && (a!='c') -> 'b'='c' ? 'n' : a='b'
            sym2 = e1->right.sym;

            if ((e2->right.sym->flags & SYMBOL_CONST) && (sym2->flags & SYMBOL_CONST)) {
                return sym2 != e2->right.sym ? expr_alloc_comp(E_EQUAL, sym1, sym2) : expr_alloc_symbol(&symbol_no);
            }
        }

        if (e1->type == E_UNEQUAL && e2->type == E_EQUAL) {
            // (a='b') && (a!='c') -> 'b'='c' ? 'n' : a='b'
            sym2 = e2->right.sym;

            if ((e1->right.sym->flags & SYMBOL_CONST) && (sym2->flags & SYMBOL_CONST)) {
                return sym2 != e1->right.sym ? expr_alloc_comp(E_EQUAL, sym1, sym2) : expr_alloc_symbol(&symbol_no);
            }
        }

        if (e1->type == E_UNEQUAL && e2->type == E_UNEQUAL &&
            ((e1->right.sym == &symbol_yes && e2->right.sym == &symbol_no) || (e1->right.sym == &symbol_no && e2->right.sym == &symbol_yes))) {
            // (a!='y') && (a!='n') -> (a='m')
            return expr_alloc_comp(E_EQUAL, sym1, &symbol_mod);
        }

        if (e1->type == E_UNEQUAL && e2->type == E_UNEQUAL &&
            ((e1->right.sym == &symbol_yes && e2->right.sym == &symbol_mod) || (e1->right.sym == &symbol_mod && e2->right.sym == &symbol_yes))) {
            // (a!='y') && (a!='m') -> (a='n')
            return expr_alloc_comp(E_EQUAL, sym1, &symbol_no);
        }

        if (e1->type == E_UNEQUAL && e2->type == E_UNEQUAL &&
            ((e1->right.sym == &symbol_mod && e2->right.sym == &symbol_no) || (e1->right.sym == &symbol_no && e2->right.sym == &symbol_mod))) {
            // (a!='m') && (a!='n') -> (a='m')
            return expr_alloc_comp(E_EQUAL, sym1, &symbol_yes);
        }

        if ((e1->type == E_SYMBOL && e2->type == E_EQUAL && e2->right.sym == &symbol_mod) ||
            (e2->type == E_SYMBOL && e1->type == E_EQUAL && e1->right.sym == &symbol_mod) ||
            (e1->type == E_SYMBOL && e2->type == E_UNEQUAL && e2->right.sym == &symbol_yes) ||
            (e2->type == E_SYMBOL && e1->type == E_UNEQUAL && e1->right.sym == &symbol_yes)) {
            return NULL;
        }
    }

    if (DEBUG_EXPR) {
        printf("optimize (");
        expr_fprint(e1, stdout);
        printf(") && (");
        expr_fprint(e2, stdout);
        printf(")?\n");
    }

    return NULL;
}

/**
 * @brief 在同一棵树的两个分支间合并重复项（`expr_join_or()`/`expr_join_and()` 的分配器）
 *
 * @details 函数体内重新 `#define e1 (*ep1)`、`#define e2 (*ep2)`，因此所有改写都直接
 *          落到调用者的指针上。流程：
 *          1. `e1` 的顶层就是 `type` 连接词：拆成左、右子树分别与 `e2` 配对处理（自顶
 *             向下分配）后返回；
 *          2. `e2` 的顶层就是 `type`：对称地让 `e1` 与 `e2` 的两棵子树配对后返回；
 *          3. `e1 == e2`（同一指针）：返回，避免把自己和自己合并；
 *          4. 若 `e1` 本身是 `E_OR`/`E_AND` 节点，先递归做一次
 *             `expr_eliminate_dups1(e1->type, &e1, &e1)` 让左操作数自身规范；
 *          5. 最后按 `type` 调用 `expr_join_or()`（配 `'n'`）或 `expr_join_and()`
 *             （配 `'y'`）；合并成功则释放原 `e1`、`e2`，把 `e1` 换成该连接词的单位元、
 *             `e2` 换成合并结果，`trans_count` 加一。单位元随后由外层
 *             `expr_eliminate_yn()` 吸收，效果等同于“重复项被就地删除”。
 *
 * @param[in]     type 连接词类型，`E_OR` 或 `E_AND`
 * @param[in,out] ep1  左操作数树根指针的地址，命中时被改写为单位元
 * @param[in,out] ep2  右操作数树根指针的地址，命中时被改写为合并结果
 *
 * @note 第 4 步的 `switch` 两个 `case` 缺 `break`，靠穿透到空 `default` 结束；
 *       `expr_join_or()`/`expr_join_and()` 返回的 `tmp` 被挂到 `e2` 上，而本函数已
 *       先释放了 `e1`/`e2` 两棵旧树，故要求调用方传入的子树不得与其它指针共享，
 *       否则会双重释放。属代码现状，本批仅登记不改。
 */
static void expr_eliminate_dups1(enum expr_type type, struct expr **ep1, struct expr **ep2)
{
#define e1 (*ep1)
#define e2 (*ep2)
    struct expr *tmp;

    if (e1->type == type) {
        expr_eliminate_dups1(type, &e1->left.expr, &e2);
        expr_eliminate_dups1(type, &e1->right.expr, &e2);
        return;
    }

    if (e2->type == type) {
        expr_eliminate_dups1(type, &e1, &e2->left.expr);
        expr_eliminate_dups1(type, &e1, &e2->right.expr);
        return;
    }

    if (e1 == e2) {
        return;
    }

    switch (e1->type) {
        case E_OR:
        case E_AND:
            expr_eliminate_dups1(e1->type, &e1, &e1);

        default:;
    }

    switch (type) {
        case E_OR:
            tmp = expr_join_or(e1, e2);

            if (tmp) {
                expr_free(e1);
                expr_free(e2);
                e1 = expr_alloc_symbol(&symbol_no);
                e2 = tmp;
                trans_count++;
            }

            break;

        case E_AND:
            tmp = expr_join_and(e1, e2);

            if (tmp) {
                expr_free(e1);
                expr_free(e2);
                e1 = expr_alloc_symbol(&symbol_yes);
                e2 = tmp;
                trans_count++;
            }

            break;

        default:;
    }

#undef e1
#undef e2
}

/**
 * @brief 识别互补子表达式并折叠成常量（`(A||B) && (!A&&!B) -> 'n'` 一类）
 *
 * @details 与 `expr_eliminate_dups1()` 同样先在顶层按 `type` 分配递归，随后用
 *          “取反 + 提取公共因子”的方式检测互补：
 *          - `type == E_OR` 且 `e1` 顶层是 `E_OR`：先规范 `e1` 自身，再构造
 *            `tmp1 = expr_transform(!(复制的 e1))`、`tmp2 = expr_copy(e2)`，
 *            用 `expr_extract_eq_and()` 提取二者公共因子；若 `tmp1` 被耗尽成
 *            `expr_is_yes()`，说明 `e2` 覆盖了 `e1` 的全部取反项，
 *            `(FOO || BAR) && (!FOO && !BAR)` 恒假，`e1` 直接换成 `'n'`；
 *          - `type == E_AND` 且 `e1` 顶层是 `E_AND`：对偶地用 `expr_extract_eq_or()`
 *            与 `expr_is_no()` 判定 `(FOO && BAR) || (!FOO || !BAR)` 恒真，换成 `'y'`；
 *          - 每次判定后都释放 `tmp2`、`tmp1`、`tmp` 三棵临时树，命中时 `trans_count` 加一。
 *          命中后只替换 `e1`（`e2` 保持不动），把常量吸收工作交给调用方的
 *          `expr_eliminate_yn()`。
 *
 * @param[in]     type 连接词类型，`E_OR` 或 `E_AND`
 * @param[in,out] ep1  左操作数树根指针的地址，命中时被改写为常量叶子
 * @param[in,out] ep2  右操作数树根指针的地址；命中互补时本函数只替换 `e1`，
 *                    仅在顶层分配递归中改写 `e2` 的子树指针
 *
 * @note 第 2 步（`e2` 顶层是 `type`）分配递归后**没有 `return`**，与
 *       `expr_eliminate_dups1()` 不一致，会继续对仍是 `type` 节点的 `e1` 再做一次
 *       互补判定；`e1 == e2` 之后的 `switch (e1->type)` 也只覆盖 `E_OR`/`E_AND`
 *       两种，其余类型直接落空。属代码现状，本批仅登记不改。
 */
static void expr_eliminate_dups2(enum expr_type type, struct expr **ep1, struct expr **ep2)
{
#define e1 (*ep1)
#define e2 (*ep2)
    struct expr *tmp, *tmp1, *tmp2;

    if (e1->type == type) {
        expr_eliminate_dups2(type, &e1->left.expr, &e2);
        expr_eliminate_dups2(type, &e1->right.expr, &e2);
        return;
    }

    if (e2->type == type) {
        expr_eliminate_dups2(type, &e1, &e2->left.expr);
        expr_eliminate_dups2(type, &e1, &e2->right.expr);
    }

    if (e1 == e2) {
        return;
    }

    switch (e1->type) {
        case E_OR:
            expr_eliminate_dups2(e1->type, &e1, &e1);
            // (FOO || BAR) && (!FOO && !BAR) -> n
            tmp1 = expr_transform(expr_alloc_one(E_NOT, expr_copy(e1)));
            tmp2 = expr_copy(e2);
            tmp  = expr_extract_eq_and(&tmp1, &tmp2);

            if (expr_is_yes(tmp1)) {
                expr_free(e1);
                e1 = expr_alloc_symbol(&symbol_no);
                trans_count++;
            }

            expr_free(tmp2);
            expr_free(tmp1);
            expr_free(tmp);
            break;

        case E_AND:
            expr_eliminate_dups2(e1->type, &e1, &e1);
            // (FOO && BAR) || (!FOO || !BAR) -> y
            tmp1 = expr_transform(expr_alloc_one(E_NOT, expr_copy(e1)));
            tmp2 = expr_copy(e2);
            tmp  = expr_extract_eq_or(&tmp1, &tmp2);

            if (expr_is_no(tmp1)) {
                expr_free(e1);
                e1 = expr_alloc_symbol(&symbol_yes);
                trans_count++;
            }

            expr_free(tmp2);
            expr_free(tmp1);
            expr_free(tmp);
            break;

        default:;
    }

#undef e1
#undef e2
}

/**
 * @brief 迭代消除整棵树的重复项与互补项，直到不再变化
 *
 * @details 保存并清零 `trans_count` 作为收敛判据，在 `for (;;)` 循环里对顶层
 *          `E_OR`/`E_AND` 节点依次执行 `expr_eliminate_dups1()`（合并同型项）和
 *          `expr_eliminate_dups2()`（识别互补项），二者共用 `&e` 作为左右两个二级
 *          指针，即在同一棵树上自比较；`case` 之后无 `break`，穿透到空 `default`。
 *          一轮里只要有任何替换（`trans_count` 非 0）就先用 `expr_eliminate_yn()`
 *          吸收新出现的 `'y'`/`'n'` 常量，再进入下一轮；没有替换则退出循环并恢复
 *          `trans_count` 原值。
 *          顶层不是 `E_OR`/`E_AND`（例如单个符号或比较）时循环体不做任何事，
 *          第一轮 `trans_count` 为 0 直接退出。
 *          `menu.c` 的 `menu_finalize()` 在合并父子依赖后调用它，
 *          返回的树可能与入参不同，**调用方必须接收返回值**。
 *
 * @param[in] e 待化简的树，允许 NULL
 * @return 化简后的树根；`e` 为 NULL 时原样返回 NULL
 *
 * @note `expr_eliminate_dups2()` 缺少 `return` 导致的重复判定会在这里被放大，
 *       但结果仍是幂等的化简，只是多做无用工作。属代码现状，本批仅登记不改。
 */
struct expr *expr_eliminate_dups(struct expr *e)
{
    int oldcount;

    if (!e) {
        return e;
    }

    oldcount = trans_count;

    for (;;) {
        trans_count = 0;

        switch (e->type) {
            case E_OR:
            case E_AND:
                expr_eliminate_dups1(e->type, &e, &e);
                expr_eliminate_dups2(e->type, &e, &e);

            default:;
        }

        if (!trans_count) {
            break;
        }

        e = expr_eliminate_yn(e);
    }

    trans_count = oldcount;
    return e;
}

/**
 * @brief 规范化表达式：布尔比较转裸符号/取反，并对 `E_NOT` 做德摩根与常量折叠
 *
 * @details 分两个 `switch` 完成，先自顶向下递归，再在本节点上做等价改写：
 *          - 递归阶段：`E_EQUAL`/`E_UNEQUAL`/`E_SYMBOL`/`E_LIST` 是“原子”，不再下钻；
 *            其余类型先把 `left.expr`、`right.expr` 各递归一次；
 *          - `E_EQUAL` 且左侧是 `S_BOOLEAN`：`a='n' -> !a`；`a='m'` 对布尔符号无意义，
 *            打印 `boolean symbol %s tested for 'm'? test forced to 'n'` 并折成 `'n'`；
 *            `a='y' -> a`；
 *          - `E_UNEQUAL` 且左侧是 `S_BOOLEAN`：`a!='n' -> a`；`a!='m'` 打印
 *            `... test forced to 'y'` 并折成 `'y'`；`a!='y' -> !a`；
 *          - `E_NOT` 按其子节点类型化简：
 *            `!!a -> a`（释放两层包装后对 `a` 再递归一次）、
 *            `!a='x' -> a!='x'`（原地翻转 `type`）、
 *            `!(a || b) -> !a && !b`、`!(a && b) -> !a || !b`（复用当前节点作
 *            `!a`，把 `!b` 挂到 `right.expr`，再递归一次）、
 *            `!'y' -> 'n'`、`!'m' -> 'm'`（三值取反仍是 `'m'`）、`!'n' -> 'y'`。
 *          返回的根节点可能不是传入的那个指针（消双层取反、消常量时都换用了子节点），
 *          **调用方必须接收返回值**，`menu.c` 全部写成 `dep = expr_transform(dep);`。
 *
 * @param[in] e 待规范化的树，允许 NULL
 * @return 规范化后的树根；`e` 为 NULL 时返回 NULL
 *
 * @note `E_RANGE`/`E_NONE` 会落入递归阶段的 `default` 分支，把 `left.sym`、`right.sym`
 *       当作 `struct expr *` 继续下钻；本仓库的 `E_RANGE` 只出现在 `P_RANGE` 属性里、
 *       不作为依赖树，故未触发。`printf` 提示直接写标准输出，无法重定向。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_transform(struct expr *e)
{
    struct expr *tmp;

    if (!e) {
        return NULL;
    }

    switch (e->type) {
        case E_EQUAL:
        case E_UNEQUAL:
        case E_SYMBOL:
        case E_LIST:
            break;

        default:
            e->left.expr  = expr_transform(e->left.expr);
            e->right.expr = expr_transform(e->right.expr);
    }

    switch (e->type) {
        case E_EQUAL:
            if (e->left.sym->type != S_BOOLEAN) {
                break;
            }

            if (e->right.sym == &symbol_no) {
                e->type      = E_NOT;
                e->left.expr = expr_alloc_symbol(e->left.sym);
                e->right.sym = NULL;
                break;
            }

            if (e->right.sym == &symbol_mod) {
                printf("boolean symbol %s tested for 'm'? test forced to 'n'\n", e->left.sym->name);
                e->type      = E_SYMBOL;
                e->left.sym  = &symbol_no;
                e->right.sym = NULL;
                break;
            }

            if (e->right.sym == &symbol_yes) {
                e->type      = E_SYMBOL;
                e->right.sym = NULL;
                break;
            }

            break;

        case E_UNEQUAL:
            if (e->left.sym->type != S_BOOLEAN) {
                break;
            }

            if (e->right.sym == &symbol_no) {
                e->type      = E_SYMBOL;
                e->right.sym = NULL;
                break;
            }

            if (e->right.sym == &symbol_mod) {
                printf("boolean symbol %s tested for 'm'? test forced to 'y'\n", e->left.sym->name);
                e->type      = E_SYMBOL;
                e->left.sym  = &symbol_yes;
                e->right.sym = NULL;
                break;
            }

            if (e->right.sym == &symbol_yes) {
                e->type      = E_NOT;
                e->left.expr = expr_alloc_symbol(e->left.sym);
                e->right.sym = NULL;
                break;
            }

            break;

        case E_NOT:
            switch (e->left.expr->type) {
                case E_NOT:
                    // !!a -> a
                    tmp = e->left.expr->left.expr;
                    free(e->left.expr);
                    free(e);
                    e = tmp;
                    e = expr_transform(e);
                    break;

                case E_EQUAL:
                case E_UNEQUAL:
                    // !a='x' -> a!='x'
                    tmp = e->left.expr;
                    free(e);
                    e       = tmp;
                    e->type = e->type == E_EQUAL ? E_UNEQUAL : E_EQUAL;
                    break;

                case E_OR:
                    // !(a || b) -> !a && !b
                    tmp             = e->left.expr;
                    e->type         = E_AND;
                    e->right.expr   = expr_alloc_one(E_NOT, tmp->right.expr);
                    tmp->type       = E_NOT;
                    tmp->right.expr = NULL;
                    e               = expr_transform(e);
                    break;

                case E_AND:
                    // !(a && b) -> !a || !b
                    tmp             = e->left.expr;
                    e->type         = E_OR;
                    e->right.expr   = expr_alloc_one(E_NOT, tmp->right.expr);
                    tmp->type       = E_NOT;
                    tmp->right.expr = NULL;
                    e               = expr_transform(e);
                    break;

                case E_SYMBOL:
                    if (e->left.expr->left.sym == &symbol_yes) {
                        // !'y' -> 'n'
                        tmp = e->left.expr;
                        free(e);
                        e           = tmp;
                        e->type     = E_SYMBOL;
                        e->left.sym = &symbol_no;
                        break;
                    }

                    if (e->left.expr->left.sym == &symbol_mod) {
                        // !'m' -> 'm'
                        tmp = e->left.expr;
                        free(e);
                        e           = tmp;
                        e->type     = E_SYMBOL;
                        e->left.sym = &symbol_mod;
                        break;
                    }

                    if (e->left.expr->left.sym == &symbol_no) {
                        // !'n' -> 'y'
                        tmp = e->left.expr;
                        free(e);
                        e           = tmp;
                        e->type     = E_SYMBOL;
                        e->left.sym = &symbol_yes;
                        break;
                    }

                    break;

                default:;
            }

            break;

        default:;
    }

    return e;
}

/**
 * @brief 递归判断符号是否出现在表达式的任意位置
 *
 * @details 按节点类型遍历整棵树：`E_AND`/`E_OR` 取左右子树的逻辑或，
 *          `E_NOT` 只看 `left.expr`，`E_SYMBOL` 比较 `left.sym`，
 *          `E_EQUAL`/`E_UNEQUAL` 比较左右两个符号指针，
 *          其余类型（`E_LIST`、`E_RANGE`、`E_NONE`）一律返回 0。
 *          比较只认指针，因此符号必须就是符号表里的那个对象。
 *          `symbol.c` 的 `sym_check_deps()` 用它检测 `select`/`depends on` 环。
 *
 * @param[in] dep 待检查的依赖表达式，允许 NULL
 * @param[in] sym 目标符号
 * @return 表达式中出现该符号返回 1，否则返回 0；`dep` 为 NULL 时返回 0
 *
 * @note `E_LIST` 节点（`select`/`range` 之类的符号链表）不被遍历，
 *       因此链表中挂着的符号不会被算作“出现过的符号”。
 *       属代码现状，本批仅登记不改。
 */
int expr_contains_symbol(struct expr *dep, struct symbol *sym)
{
    if (!dep) {
        return 0;
    }

    switch (dep->type) {
        case E_AND:
        case E_OR:
            return expr_contains_symbol(dep->left.expr, sym) || expr_contains_symbol(dep->right.expr, sym);

        case E_SYMBOL:
            return dep->left.sym == sym;

        case E_EQUAL:
        case E_UNEQUAL:
            return dep->left.sym == sym || dep->right.sym == sym;

        case E_NOT:
            return expr_contains_symbol(dep->left.expr, sym);

        default:;
    }

    return 0;
}

/**
 * @brief 判断表达式是否“直接依赖”某个符号（用于 `select` 反向依赖的判环）
 *
 * @details 与 `expr_contains_symbol()` 相比只看正向出现的原子条件：
 *          - `E_AND`：递归左右子树取逻辑或；
 *          - `E_SYMBOL`：`left.sym == sym` 即依赖；
 *          - `E_EQUAL`：仅当 `left.sym == sym` 且右侧是 `symbol_yes` 或 `symbol_mod`
 *            （即 `sym='y'`、`sym='m'` 这种“置位”比较）才算依赖；
 *          - `E_UNEQUAL`：仅当 `left.sym == sym` 且右侧是 `symbol_no`
 *            （即 `sym!='n'`）才算依赖；
 *          - 其它类型（含 `E_NOT`、`E_OR`）落到函数末尾返回 `false`。
 *          也就是说 `depends on !FOO` 与 `FOO || BAR` 不会被认作对 `FOO` 的依赖，
 *          这是有意的保守判定，`symbol.c` 用它构造反向依赖 `rev_dep`。
 *
 * @param[in] dep 待检查的依赖表达式，允许 NULL
 * @param[in] sym 目标符号
 * @return 存在直接依赖返回 `true`，否则返回 `false`；`dep` 为 NULL 时返回 `false`
 *
 * @note `E_OR` 分支缺失（`expr_contains_symbol()` 会递归 `E_OR`，本函数不会），
 *       两者的遍历范围不一致。属代码现状，本批仅登记不改。
 */
bool expr_depends_symbol(struct expr *dep, struct symbol *sym)
{
    if (!dep) {
        return false;
    }

    switch (dep->type) {
        case E_AND:
            return expr_depends_symbol(dep->left.expr, sym) || expr_depends_symbol(dep->right.expr, sym);

        case E_SYMBOL:
            return dep->left.sym == sym;

        case E_EQUAL:
            if (dep->left.sym == sym) {
                if (dep->right.sym == &symbol_yes || dep->right.sym == &symbol_mod) {
                    return true;
                }
            }

            break;

        case E_UNEQUAL:
            if (dep->left.sym == sym) {
                if (dep->right.sym == &symbol_no) {
                    return true;
                }
            }

            break;

        default:;
    }

    return false;
}

/**
 * @brief 提取两棵树在 `E_AND` 语义下的公共因子，并化简余下部分
 *
 * @details 薄封装：先准备 `tmp = NULL`，调用 `expr_extract_eq(E_AND, &tmp, ep1, ep2)`
 *          累积公共合取项；只要提取到东西（`tmp` 非空），就分别对两棵剩余树做一次
 *          `expr_eliminate_yn()` 吸收被换成 `'y'` 的空位，并回写调用者的指针。
 *          `expr_eliminate_dups2()` 用它判断 `!e1` 与 `e2` 是否互补
 *          （`tmp1` 被耗尽成 `'y'` 即为互补）。
 *
 * @param[in,out] ep1 第一棵树的根指针地址；公共因子被摘走后原地化简
 * @param[in,out] ep2 第二棵树的根指针地址；同上
 * @return 由 `E_AND` 节点串起的公共因子；没有公共项时返回 NULL
 *
 * @note 返回的因子树由调用方负责 `expr_free()`，两个入参树的所有权不变。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_extract_eq_and(struct expr **ep1, struct expr **ep2)
{
    struct expr *tmp = NULL;
    expr_extract_eq(E_AND, &tmp, ep1, ep2);

    if (tmp) {
        *ep1 = expr_eliminate_yn(*ep1);
        *ep2 = expr_eliminate_yn(*ep2);
    }

    return tmp;
}

/**
 * @brief 提取两棵树在 `E_OR` 语义下的公共因子，并化简余下部分
 *
 * @details 与 `expr_extract_eq_and()` 完全对称，只是把连接词换成 `E_OR`：
 *          调用 `expr_extract_eq(E_OR, &tmp, ep1, ep2)` 累积公共析取项，
 *          提取成功时两侧剩余树各做一次 `expr_eliminate_yn()`（此时被摘掉的
 *          位置填的是 `'n'`，即 `||` 的单位元）。
 *          `expr_eliminate_dups2()` 在 `E_AND` 分支用它检测
 *          `(A && B) || (!A || !B)` 形式的互补对。
 *
 * @param[in,out] ep1 第一棵树的根指针地址；公共因子被摘走后原地化简
 * @param[in,out] ep2 第二棵树的根指针地址；同上
 * @return 由 `E_OR` 节点串起的公共因子；没有公共项时返回 NULL
 *
 * @note 返回的因子树由调用方负责 `expr_free()`。属代码现状，本批仅登记不改。
 */
struct expr *expr_extract_eq_or(struct expr **ep1, struct expr **ep2)
{
    struct expr *tmp = NULL;
    expr_extract_eq(E_OR, &tmp, ep1, ep2);

    if (tmp) {
        *ep1 = expr_eliminate_yn(*ep1);
        *ep2 = expr_eliminate_yn(*ep2);
    }

    return tmp;
}

/**
 * @brief 递归提取两棵树的公共 `type` 因子，累积进 `*ep`
 *
 * @details 函数体内 `#define e1 (*ep1)`、`#define e2 (*ep2)`，改写直接落到调用者指针上。
 *          1. `e1` 顶层就是 `type`：拆左右子树分别与 `e2` 比较后返回（`e2` 会被复用多次）；
 *          2. `e2` 顶层就是 `type`：让 `e1` 分别与 `e2` 的左右子树比较后返回；
 *          3. 其余情况用 `expr_eq(e1, e2)` 判等：相等时把这一支并入累加器
 *             —— `*ep` 为空则直接指向 `e1`，否则新建 `expr_alloc_two(type, *ep, e1)`；
 *             随后释放 `e2`（与 `e1` 等价，不必保留两份），并把 `e1`、`e2` 都换成
 *             `type` 的单位元叶子（`E_AND` 用 `'y'`，`E_OR` 用 `'n'`），
 *             供调用方的 `expr_eliminate_yn()` 吸收。
 *          一棵树里可多次命中，因此累加器会串成一串 `type` 节点。
 *
 * @param[in]     type 连接词类型，`E_AND` 或 `E_OR`
 * @param[in,out] ep   公共因子的累加输出；本函数只在其非空时才新建节点
 * @param[in,out] ep1  第一棵树的根指针地址，命中时被改写为单位元叶子
 * @param[in,out] ep2  第二棵树的根指针地址，命中时被释放后改写为单位元叶子
 *
 * @note 全程不判空：`e1`/`e2` 为 NULL 时第一行就解引用崩溃；`type` 既非 `E_AND`
 *       也非 `E_OR` 时命中分支不会回填单位元，两侧节点已被 `*ep` 接管/释放，
 *       会留下悬空指针。属代码现状，本批仅登记不改。
 */
void expr_extract_eq(enum expr_type type, struct expr **ep, struct expr **ep1, struct expr **ep2)
{
#define e1 (*ep1)
#define e2 (*ep2)

    if (e1->type == type) {
        expr_extract_eq(type, ep, &e1->left.expr, &e2);
        expr_extract_eq(type, ep, &e1->right.expr, &e2);
        return;
    }

    if (e2->type == type) {
        expr_extract_eq(type, ep, ep1, &e2->left.expr);
        expr_extract_eq(type, ep, ep1, &e2->right.expr);
        return;
    }

    if (expr_eq(e1, e2)) {
        *ep = *ep ? expr_alloc_two(type, *ep, e1) : e1;
        expr_free(e2);

        if (type == E_AND) {
            e1 = expr_alloc_symbol(&symbol_yes);
            e2 = expr_alloc_symbol(&symbol_yes);
        } else if (type == E_OR) {
            e1 = expr_alloc_symbol(&symbol_no);
            e2 = expr_alloc_symbol(&symbol_no);
        }
    }

#undef e1
#undef e2
}

/**
 * @brief 把布尔表达式整体改写成“其取值等于 `sym`”的比较式
 *
 * @details 用于 `menu.c` 把 `if`/`depends on` 的条件整体转成「条件 != 'n'」这类
 *          可参与三值运算的形态，
 *          即递归实现 `type`-比较对逻辑树的分配律：
 *          - `e == NULL`：表示恒真条件，直接返回 `E_SYMBOL(sym)`，
 *            `type == E_UNEQUAL` 时再套一层 `E_NOT`；
 *          - `E_AND`：左右子树各递归成 `E_EQUAL` 比较，`sym` 是 `symbol_yes` 时用
 *            `E_AND` 连接、是 `symbol_no` 时改用 `E_OR`（德摩根），
 *            `type == E_UNEQUAL` 时整体再套 `E_NOT`；
 *          - `E_OR`：与上面对偶，`symbol_yes` 配 `E_OR`、`symbol_no` 配 `E_AND`；
 *          - `E_NOT`：翻转比较类型后对子树递归（`E_EQUAL` 与 `E_UNEQUAL` 互换）；
 *          - `E_EQUAL`/`E_UNEQUAL`：按右侧常量符号查表
 *            （`type == E_EQUAL`：`'y'` 取副本、`'m'` 得 `'n'`、`'n'` 取 `!e`；
 *            `type == E_UNEQUAL`：`'y'` 取 `!e`、`'m'` 得 `'y'`、`'n'` 取副本）；
 *          - `E_SYMBOL`：一步生成比较节点 `expr_alloc_comp(type, e->left.sym, sym)`；
 *          - `E_LIST`/`E_RANGE`/`E_NONE`：源码注释要求 panic，实际落到末尾返回 NULL。
 *          返回的都是**新分配**的树（除 `expr_copy(e)` 分支），入参树不会被改写或释放。
 *
 * @param[in] e    原表达式，允许 NULL
 * @param[in] type 比较类型，`E_EQUAL` 或 `E_UNEQUAL`
 * @param[in] sym  比较右侧的符号，通常是 `symbol_yes`/`symbol_mod`/`symbol_no`
 * @return 新构造的表达式；类型不受支持（`E_LIST`/`E_RANGE`/`E_NONE`）时返回 NULL
 *
 * @note `E_AND`/`E_OR` 分支只在 `sym` 恰为 `symbol_yes` 或 `symbol_no` 时才重绑 `e`，
 *       其它符号下返回的仍是原节点，而递归产生的 `e1`、`e2` 两棵新树被直接丢弃（泄漏），
 *       调用方拿到的还是改写前的树；本仓库唯一调用点传的就是 `&symbol_no`，故未暴露。
 *       属代码现状，本批仅登记不改。
 */
struct expr *expr_trans_compare(struct expr *e, enum expr_type type, struct symbol *sym)
{
    struct expr *e1, *e2;

    if (!e) {
        e = expr_alloc_symbol(sym);

        if (type == E_UNEQUAL) {
            e = expr_alloc_one(E_NOT, e);
        }

        return e;
    }

    switch (e->type) {
        case E_AND:
            e1 = expr_trans_compare(e->left.expr, E_EQUAL, sym);
            e2 = expr_trans_compare(e->right.expr, E_EQUAL, sym);

            if (sym == &symbol_yes) {
                e = expr_alloc_two(E_AND, e1, e2);
            }

            if (sym == &symbol_no) {
                e = expr_alloc_two(E_OR, e1, e2);
            }

            if (type == E_UNEQUAL) {
                e = expr_alloc_one(E_NOT, e);
            }

            return e;

        case E_OR:
            e1 = expr_trans_compare(e->left.expr, E_EQUAL, sym);
            e2 = expr_trans_compare(e->right.expr, E_EQUAL, sym);

            if (sym == &symbol_yes) {
                e = expr_alloc_two(E_OR, e1, e2);
            }

            if (sym == &symbol_no) {
                e = expr_alloc_two(E_AND, e1, e2);
            }

            if (type == E_UNEQUAL) {
                e = expr_alloc_one(E_NOT, e);
            }

            return e;

        case E_NOT:
            return expr_trans_compare(e->left.expr, type == E_EQUAL ? E_UNEQUAL : E_EQUAL, sym);

        case E_UNEQUAL:
        case E_EQUAL:
            if (type == E_EQUAL) {
                if (sym == &symbol_yes) {
                    return expr_copy(e);
                }

                if (sym == &symbol_mod) {
                    return expr_alloc_symbol(&symbol_no);
                }

                if (sym == &symbol_no) {
                    return expr_alloc_one(E_NOT, expr_copy(e));
                }
            } else {
                if (sym == &symbol_yes) {
                    return expr_alloc_one(E_NOT, expr_copy(e));
                }

                if (sym == &symbol_mod) {
                    return expr_alloc_symbol(&symbol_yes);
                }

                if (sym == &symbol_no) {
                    return expr_copy(e);
                }
            }

            break;

        case E_SYMBOL:
            return expr_alloc_comp(type, e->left.sym, sym);

        case E_LIST:
        case E_RANGE:
        case E_NONE:
            /* panic */
            ;
        default:
            break;
    }

    return NULL;
}

/**
 * @brief 在三值格 `no(0) < mod(1) < yes(2)` 上求表达式的值
 *
 * @details 先对子节点求值再合并，`E_AND` 用 `EXPR_AND()` 取小、`E_OR` 用 `EXPR_OR()`
 *          取大、`E_NOT` 用 `EXPR_NOT()` 即 `2 - x`（故 !'m' 仍是 'm'）；
 *          两个连接节点**都不做短路**，左右子树一定各求一次
 *          （`sym_calc_value()` 的递归由此展开）。
 *          - `E_SYMBOL`：调用 `sym_calc_value()` 求值该符号后返回 `left.sym->curr.tri`；
 *          - `E_EQUAL`/`E_UNEQUAL`：两侧符号各自 `sym_calc_value()`，再比较
 *            `sym_get_string_value()` 返回的字符串（`strcmp`），结果只可能是
 *            `yes` 或 `no`，不会出现 `mod`；
 *          - 其它类型（`E_LIST`/`E_RANGE`/`E_NONE`）：打印
 *            `expr_calc_value: %d?` 并返回 `no`。
 *          `e == NULL` 表示“无依赖条件”，按恒真返回 `yes`。
 *          本函数是 `sym_calc_value()` 推导默认值/可见性/反向依赖的核心，
 *          求值过程会顺带把依赖链上的符号一并算出。
 *
 * @param[in] e 待求值的表达式，允许 NULL
 * @return `no`、`mod` 或 `yes`；NULL 返回 `yes`，未知节点类型返回 `no`
 *
 * @note `E_EQUAL`/`E_UNEQUAL` 用字符串比较，两个布尔/三值符号比较 `'y'` 时依赖
 *       `sym_get_string_value()` 把三值转成 `"y"/"m"/"n"`；`printf` 直接写标准输出。
 *       属代码现状，本批仅登记不改。
 */
tristate expr_calc_value(struct expr *e)
{
    tristate    val1, val2;
    const char *str1, *str2;

    if (!e) {
        return yes;
    }

    switch (e->type) {
        case E_SYMBOL:
            sym_calc_value(e->left.sym);
            return e->left.sym->curr.tri;

        case E_AND:
            val1 = expr_calc_value(e->left.expr);
            val2 = expr_calc_value(e->right.expr);
            return EXPR_AND(val1, val2);

        case E_OR:
            val1 = expr_calc_value(e->left.expr);
            val2 = expr_calc_value(e->right.expr);
            return EXPR_OR(val1, val2);

        case E_NOT:
            val1 = expr_calc_value(e->left.expr);
            return EXPR_NOT(val1);

        case E_EQUAL:
            sym_calc_value(e->left.sym);
            sym_calc_value(e->right.sym);
            str1 = sym_get_string_value(e->left.sym);
            str2 = sym_get_string_value(e->right.sym);
            return !strcmp(str1, str2) ? yes : no;

        case E_UNEQUAL:
            sym_calc_value(e->left.sym);
            sym_calc_value(e->right.sym);
            str1 = sym_get_string_value(e->left.sym);
            str2 = sym_get_string_value(e->right.sym);
            return !strcmp(str1, str2) ? no : yes;

        default:
            printf("expr_calc_value: %d?\n", e->type);
            return no;
    }
}

/**
 * @brief 比较两种节点类型的结合紧密程度，供 `expr_print()` 决定是否加括号
 *
 * @details `#if 0` 分支里那句 `return 1` 是历史调试开关，实际编译走 `#else`：
 *          先判 `t1 == t2` 返回 0，随后利用 `switch` 的**有意穿透**逐级比较，
 *          得到由紧到松的优先级链：
 *          `E_EQUAL`/`E_UNEQUAL`（4/5）> `E_NOT`（3）> `E_AND`（2）> `E_OR`（1）
 *          > `E_LIST`（6）> `E_NONE`（0）。
 *          即 `t1` 比 `t2` 结合更紧返回 `1`，更松返回 `-1`，相同返回 `0`；
 *          不在链上的类型（`E_SYMBOL`(7)、`E_RANGE`(8)）由 `default` 返回 `-1`。
 *          注意优先级次序与 `enum expr_type` 的数值大小并不一致，只由这段穿透顺序定义。
 *
 * @param[in] t1 父节点（或前一个 token）的类型
 * @param[in] t2 当前节点的类型
 * @return `t1` 更紧返回 1，更松返回 -1，相等返回 0
 *
 * @note 由于每个 `case` 最终都会落到 `default: return -1`，函数末尾那句
 *       `printf("[%dgt%d?]", t1, t2); return 0;` 是不可达代码。
 *       属代码现状，本批仅登记不改。
 */
int expr_compare_type(enum expr_type t1, enum expr_type t2)
{
#if 0
    return 1;
#else

    if (t1 == t2) {
        return 0;
    }

    switch (t1) {
        case E_EQUAL:
        case E_UNEQUAL:
            if (t2 == E_NOT) {
                return 1;
            }

        case E_NOT:
            if (t2 == E_AND) {
                return 1;
            }

        case E_AND:
            if (t2 == E_OR) {
                return 1;
            }

        case E_OR:
            if (t2 == E_LIST) {
                return 1;
            }

        case E_LIST:
            if (t2 == 0) {
                return 1;
            }

        default:
            return -1;
    }

    printf("[%dgt%d?]", t1, t2);
    return 0;
#endif
}

/**
 * @brief 把表达式按中缀文本逐段输出，并按优先级自动补括号
 *
 * @details 输出完全通过回调 `fn(data, sym, str)` 完成：`str` 是本次要写出的文本片段，
 *          `sym` 是该片段对应的符号（纯运算符片段传 NULL），`mconf`/`qconf` 靠 `sym`
 *          做高亮，`expr_fprint()`/`expr_print_gstr_helper()` 则忽略它。
 *          括号规则：进入节点前先算 `expr_compare_type(prevtoken, e->type)`，
 *          结果 `> 0`（父节点结合得更紧）就在前后各补一对圆括号，
 *          `prevtoken` 由递归传入，取父节点的 `enum expr_type`；
 *          顶层调用传 `E_NONE`（0），因而是优先级链最松的一端，不会多打括号。
 *          各类型的文本形态：
 *          - `NULL`：输出 `y`（空条件按恒真打印）；
 *          - `E_SYMBOL`：符号名；`left.sym->name` 为空时输出 `<choice>`；
 *          - `E_NOT`：`!` 加子表达式，递归时 `prevtoken` 为 `E_NOT`；
 *          - `E_EQUAL`/`E_UNEQUAL`：`左名=`/`左名!=` 加右名，左侧同样可能是 `<choice>`；
 *          - `E_OR`/`E_AND`：`左 || 右`、`左 && 右`，递归时 `prevtoken` 为自身类型；
 *          - `E_LIST`：先输出 `right.sym` 的名字（链表头），其后若有 `left.expr`
 *            再补 ` ^ ` 并递归，故打印顺序是新符号在前；
 *          - `E_RANGE`：`[下界 上界]`，两个边界都取 `sym->name`；
 *          - 其它类型：把 `<unknown type %d>` 写进 32 字节栈缓冲后输出。
 *
 * @param[in] e         待打印的表达式，允许 NULL（按 `y` 打印）
 * @param[in] fn        输出回调，形如 `void fn(void *data, struct symbol *sym, const char *str)`
 * @param[in] data      透传给 `fn` 的上下文（`FILE *` 或 `struct gstr *`）
 * @param[in] prevtoken 父节点的 `enum expr_type`，用于决定是否需要括号；顶层传 `E_NONE`
 *
 * @note `E_EQUAL`/`E_UNEQUAL` 的右侧、`E_LIST`/`E_RANGE` 的两个边界都直接用
 *       `sym->name` 调用 `fn`，未像左侧那样判空，名字为 NULL 时会把空指针交给回调；
 *       未知类型分支用 `sprintf` 写入 `char buf[32]`，无长度上限保护。
 *       属代码现状，本批仅登记不改。
 */
void expr_print(struct expr *e, void (*fn)(void *, struct symbol *, const char *), void *data, int prevtoken)
{
    if (!e) {
        fn(data, NULL, "y");
        return;
    }

    if (expr_compare_type(prevtoken, e->type) > 0) {
        fn(data, NULL, "(");
    }

    switch (e->type) {
        case E_SYMBOL:
            if (e->left.sym->name) {
                fn(data, e->left.sym, e->left.sym->name);
            } else {
                fn(data, NULL, "<choice>");
            }

            break;

        case E_NOT:
            fn(data, NULL, "!");
            expr_print(e->left.expr, fn, data, E_NOT);
            break;

        case E_EQUAL:
            if (e->left.sym->name) {
                fn(data, e->left.sym, e->left.sym->name);
            } else {
                fn(data, NULL, "<choice>");
            }

            fn(data, NULL, "=");
            fn(data, e->right.sym, e->right.sym->name);
            break;

        case E_UNEQUAL:
            if (e->left.sym->name) {
                fn(data, e->left.sym, e->left.sym->name);
            } else {
                fn(data, NULL, "<choice>");
            }

            fn(data, NULL, "!=");
            fn(data, e->right.sym, e->right.sym->name);
            break;

        case E_OR:
            expr_print(e->left.expr, fn, data, E_OR);
            fn(data, NULL, " || ");
            expr_print(e->right.expr, fn, data, E_OR);
            break;

        case E_AND:
            expr_print(e->left.expr, fn, data, E_AND);
            fn(data, NULL, " && ");
            expr_print(e->right.expr, fn, data, E_AND);
            break;

        case E_LIST:
            fn(data, e->right.sym, e->right.sym->name);

            if (e->left.expr) {
                fn(data, NULL, " ^ ");
                expr_print(e->left.expr, fn, data, E_LIST);
            }

            break;

        case E_RANGE:
            fn(data, NULL, "[");
            fn(data, e->left.sym, e->left.sym->name);
            fn(data, NULL, " ");
            fn(data, e->right.sym, e->right.sym->name);
            fn(data, NULL, "]");
            break;

        default:
        {
            char buf[32];
            sprintf(buf, "<unknown type %d>", e->type);
            fn(data, NULL, buf);
            break;
        }
    }

    if (expr_compare_type(prevtoken, e->type) > 0) {
        fn(data, NULL, ")");
    }
}

/**
 * @brief `expr_print()` 的文件输出回调：把文本片段原样写入流
 *
 * @details `data` 被当作 `FILE *` 使用，用 `fwrite(str, strlen(str), 1, data)`
 *          写出片段本身；符号参数只用于 `fn` 的接口一致性，这里不参与输出。
 *          `expr_fprint()` 与 `zconfdump()` 打印依赖时走这条路径。
 *
 * @param[in] data 输出流，即 `FILE *`
 * @param[in] sym  片段关联的符号，当前未使用
 * @param[in] str  待写出的文本片段，不允许 NULL
 */
static void expr_print_file_helper(void *data, struct symbol *sym, const char *str)
{
    fwrite(str, strlen(str), 1, data);
}

/**
 * @brief 把表达式打印到 `FILE`，形如 `A && !B || C='y'`
 *
 * @details 只是 `expr_print()` 的一层封装：回调换成 `expr_print_file_helper()`，
 *          `data` 传 `out`，`prevtoken` 传 `E_NONE`（顶层不加外层括号）。
 *          空表达式会打印成 `y`。
 *
 * @param[in] e   待打印的表达式，允许 NULL
 * @param[in] out 目标输出流，由调用方保证已打开
 */
void expr_fprint(struct expr *e, FILE *out)
{
    expr_print(e, expr_print_file_helper, out, E_NONE);
}

/**
 * @brief `expr_print()` 的可增长字符串输出回调
 *
 * @details 把 `data` 还原成 `struct gstr *` 后调用 `str_append()` 追加文本片段，
 *          由 `str_append()` 负责 `realloc` 扩容；符号参数当前未使用。
 *          与文件回调不同，这里对 NULL 片段是安全的（`str_append()` 内部判空）。
 *
 * @param[in] data 可增长字符串对象，即 `struct gstr *`
 * @param[in] sym  片段关联的符号，当前未使用
 * @param[in] str  待追加的文本片段
 */
static void expr_print_gstr_helper(void *data, struct symbol *sym, const char *str)
{
    str_append((struct gstr *)data, str);
}

/**
 * @brief 把表达式追加到一个可增长字符串里
 *
 * @details 与 `expr_fprint()` 对称：回调换成 `expr_print_gstr_helper()`，
 *          `data` 传 `gs`，`prevtoken` 传 `E_NONE`。调用方通常先 `str_new()`
 *          或 `str_assign()` 取得 `struct gstr`，打印完用 `str_get()` 取文本，
 *          最后 `str_free()` 释放；本函数只追加，不清空 `gs` 原有内容。
 *
 * @param[in]    e  待打印的表达式，允许 NULL（追加得到 `y`）
 * @param[in,out] gs 接收文本的可增长字符串
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void expr_gstr_print(struct expr *e, struct gstr *gs)
{
    expr_print(e, expr_print_gstr_helper, gs, E_NONE);
}
