/**
 * @file tools/openconf/expr.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file expr.h
 * @author Roman Zippel (zippel@linux-m68k.org)
 * @brief OpenConf 配置器的表达式/符号/菜单数据结构与表达式接口声明
 *
 * @details 定义配置语言载入内存后的三类对象：
 *          - `struct expr`：依赖表达式树。`enum expr_type` 说明节点种类，
 *            `union expr_data` 让左/右两个槽位在「子表达式」与「符号」之间复用：
 *            `E_SYMBOL` 只用 `left.sym`，`E_NOT` 只用 `left.expr`，
 *            `E_AND`/`E_OR` 用 `left.expr`+`right.expr`，
 *            `E_EQUAL`/`E_UNEQUAL`/`E_RANGE` 用 `left.sym`+`right.sym`，
 *            `E_LIST` 用 `left.expr`（下一链指针）+`right.sym`（本元素）；
 *          - `struct symbol`：配置符号。`enum symbol_type` 区分布尔/三值/整数/
 *            十六进制/字符串，`struct symbol_value` 保存当前值与各来源默认值，
 *            `struct property` 串起 prompt、comment、menu、default、choice、
 *            select、range、env 等属性；
 *          - `struct menu`：菜单树节点，`dep` 指向该条目的可见性表达式。
 *          取值用三值格 `enum tristate`（`no(0) < mod(1) < yes(2)`），
 *          `EXPR_OR`/`EXPR_AND`/`EXPR_NOT` 分别是取大、取小与 `2 - x`。
 *          该格上**没有独立的「未知」取值**：`S_UNKNOWN` 只是符号类型（尚未确定
 *          是 bool 还是 tristate/字符串等），未定值一律由 `symbol.c` 的
 *          `sym_calc_value()` 递归求出确定的 `no`/`mod`/`yes` 后才参与运算。
 *          表达式的构造、化简与求值实现在 `expr.c`，本头文件只给出接口。
 *          本文件属于构建期主机侧工具 openconf，不参与 hypervisor 运行期。
 */

#ifndef EXPR_H
#define EXPR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stdint.h>

/**
 * @brief 一个已被解析的输入文件（Kconfig 片段）
 *
 * @details `file_lookup()` 以 `name` 去重登记：同一文件被多次 `source` 也只有一个节点。
 *          `next` 串成全局链表 `file_list`（头插，故链表顺序与解析顺序相反），
 *          `file_write_dep()` 直接按该链表输出 Make 依赖。
 */
struct file {
    struct file *next;   /**< 链表中的下一个文件，表尾为 NULL */
    struct file *parent; /**< `source` 进本文件的父文件，根文件为 NULL */
    char        *name;   /**< 文件路径，由 `strdup` 复制，本节点持有所有权 */
    int          lineno; /**< 该文件当前的解析行号（1 基），用于诊断 */
    int          flags;  /**< `FILE_BUSY`/`FILE_SCANNED` 标志的组合 */
};

/** @name `struct file::flags` 取值
 *  @{ */
#define FILE_BUSY    0x0001 /**< 正在解析该文件，用于检出 `source` 自嵌套 */
#define FILE_SCANNED 0x0002 /**< 该文件已被扫描过，重复 `source` 时跳过 */
/**@}*/

/**
 * @brief 三值逻辑取值，构成 `no < mod < yes` 的分配格
 *
 * @details 枚举顺序即大小关系，故 `EXPR_OR` 取大、`EXPR_AND` 取小、
 *          `EXPR_NOT` 用 `2 - x`（`!'m'` 仍是 `'m'`）。
 *          没有第四个「未知」元素：三值求值恒为确定值，
 *          未定符号由 `sym_calc_value()` 先算出来。
 */
typedef enum tristate {
    no,  /**< 0：关闭（配置里的 `n`） */
    mod, /**< 1：编译为模块（配置里的 `m`） */
    yes  /**< 2：编译进镜像（配置里的 `y`） */
} tristate;

/**
 * @brief 表达式节点类型
 *
 * @details 枚举顺序还隐含优先级，`expr_compare_type()` 就是按
 *          `E_EQUAL`/`E_UNEQUAL` > `E_NOT` > `E_AND` > `E_OR` > `E_LIST` > `E_NONE`
 *          这条链判定是否需要在打印时补括号。
 */
enum expr_type {
    E_NONE,    /**< 空类型，`expr_fprint()`/`expr_gstr_print()` 作为顶层 `prevtoken` 传入 */
    E_OR,      /**< 析取 `left.expr || right.expr` */
    E_AND,     /**< 合取 `left.expr && right.expr` */
    E_NOT,     /**< 取反 `!left.expr`，`right` 未使用 */
    E_EQUAL,   /**< 值比较 `left.sym = right.sym`，三值结果只可能是 `y`/`n` */
    E_UNEQUAL, /**< 值比较 `left.sym != right.sym`，同上 */
    E_LIST,    /**< 符号链表：`right.sym` 是元素，`left.expr` 是下一节点 */
    E_SYMBOL,  /**< 叶子：直接取 `left.sym` 的三值当前值 */
    E_RANGE    /**< 区间 `[left.sym right.sym]`，仅作 `range` 属性的语法载体，不参与求值 */
};

/**
 * @brief 表达式节点的左右槽位
 *
 * @details 具体是子表达式还是符号由外层 `struct expr::type` 决定，二者互斥使用；
 *          读取错误的成员（如把 `E_LIST` 的 `right.sym` 当 `right.expr` 递归）
 *          是未定义行为，见 `expr.c` 中 `expr_copy()` 的 `@note`。
 */
union expr_data {
    struct expr   *expr; /**< 子表达式槽位（`E_OR`/`E_AND`/`E_NOT`/`E_LIST` 的链指针） */
    struct symbol *sym;  /**< 符号槽位（`E_SYMBOL`/`E_EQUAL`/`E_UNEQUAL`/`E_LIST`/`E_RANGE`） */
};

/**
 * @brief 依赖表达式树的一个节点
 *
 * @details 固定 3 个字（类型 + 左右槽位），子节点全部挂在堆上，
 *          由 `expr_alloc_*()` 构造、`expr_free()` 释放、`expr_copy()` 深拷贝。
 */
struct expr {
    enum expr_type  type;           /**< 本节点类型，决定 `left`/`right` 按哪种成员解释 */
    union expr_data left, right;    /**< 左右操作数，`E_NOT`/`E_SYMBOL` 只用 `left` */
};

/** @name 三值格运算
 *  @{ */
#define EXPR_OR(dep1, dep2)             (((dep1) > (dep2)) ? (dep1) : (dep2)) /**< 析取：取两值中的较大者 */
#define EXPR_AND(dep1, dep2)            (((dep1) < (dep2)) ? (dep1) : (dep2)) /**< 合取：取两值中的较小者 */
#define EXPR_NOT(dep)                   (2 - (dep))                           /**< 取反：`y`↔`n`，`m` 保持不变 */
/**@}*/

/**
 * @brief 遍历 `E_LIST` 链表节点，依次取出其中的符号
 *
 * @details `e` 从链表头 `l` 起沿 `left.expr` 前进，每步把 `right.sym` 交给 `s`；
 *          遇到 NULL 或 `right.sym` 为 NULL 即结束。
 *          遍历顺序取决于建链方式：`menu.c` 追加到表尾（正序），
 *          `symbol.c` 的 `sym_env_list` 压到表头（逆序）。
 */
#define expr_list_for_each_sym(l, e, s) for (e = (l); e && (s = e->right.sym); e = e->left.expr)

/**
 * @brief 表达式连同其求值结果：用于「条件 + 强制值」的场合
 *
 * @details `struct symbol::rev_dep` 用它表示反向依赖（被谁 `select`），
 *          `struct property::visible` 用它表示该属性的可见性表达式。
 */
struct expr_value {
    struct expr *expr; /**< 条件表达式，可为 NULL（表示无约束，求值为 `yes`） */
    tristate     tri;  /**< 上次求值/期望的三值结果，`select` 场景即要强制的值 */
};

/**
 * @brief 符号的「值 + 三值」二元组
 *
 * @details 同一份存储按符号类型复用：`S_INT`/`S_HEX`/`S_STRING` 用 `val`
 *          指向的值文本（由 `symbol.c` 转为 `int`/`unsigned` 或直接比较字符串），
 *          `S_BOOLEAN`/`S_TRISTATE` 用 `tri`。
 */
struct symbol_value {
    void    *val;  /**< 字符串/数值形式的值（实际是 `char *`，此处为兼容三值而用 `void *`） */
    tristate tri;  /**< 三值形式的值 */
};

/**
 * @brief 符号类型
 */
enum symbol_type {
    S_UNKNOWN, /**< 尚未由 `menu_set_type()` 确定为其它类型 */
    S_BOOLEAN, /**< 布尔符号，取值只有 `no`/`yes`（`expr_transform()` 的归一化针对它） */
    S_TRISTATE,/**< 三值符号，可取 `no`/`mod`/`yes` */
    S_INT,     /**< 十进制整数符号 */
    S_HEX,     /**< 十六进制整数符号 */
    S_STRING,  /**< 字符串符号，`E_EQUAL`/`E_UNEQUAL` 按字符串比较它 */
    S_OTHER    /**< 伪类型：常量符号、`y`/`m`/`n` 等，`for_all_symbols()` 会跳过 */
};

/**
 * @brief `struct symbol::def[]` 的下标，即默认值的来源
 */
enum {
    S_DEF_USER, /**< 0：用户值，来自 `.config`/命令行交互 */
    S_DEF_AUTO, /**< 1：自动值，来自 autoconfig（`tmp/.openconf.conf`） */
};

/**
 * @brief 一个配置符号（`config`/`menuconfig` 条目，或常量/环境变量符号）
 *
 * @details 符号按名字散列在 `symbol_hash[]` 里，`next` 是冲突链，因此所有符号
 *          都是进程级单例——表达式树只引用它们，绝不复制；对 `curr`/`visible`
 *          的写入即全局生效（`expr_copy()` 的「深拷贝」也因此不是隔离的）。
 */
struct symbol {
    struct symbol      *next;    /**< 同一哈希桶内的下一个符号 */
    char               *name;    /**< 符号名；带 `SYMBOL_CONST` 时存的是字面值文本 */
    enum symbol_type    type;    /**< 符号类型，初值 `S_UNKNOWN`，由 `menu_set_type()` 收口 */
    struct symbol_value curr;    /**< 当前生效值，由 `sym_calc_value()` 回填 */
    struct symbol_value def[4];  /**< 各来源默认值，实际只用 `S_DEF_USER`/`S_DEF_AUTO` 两项 */
    tristate            visible; /**< 可见性三值，`no` 表示条目在当前配置下隐藏 */
    int                 flags;   /**< `SYMBOL_*` 标志位组合 */
    struct property    *prop;    /**< 属性链表头，新属性插在表头 */
    struct expr_value   rev_dep; /**< 反向依赖（被哪些 `select` 命中）及其强制值 */
};

/**
 * @brief 遍历全部符号：外层扫 `symbol_hash[]` 的 257 个桶，跳过 `S_OTHER` 伪类型
 *
 * @details 展开成两层 `for` + 一个 `if`，因此**必须**紧跟一条语句使用
 *          （约定写法：`for_all_symbols(i, sym) { ... }`）。
 */
#define for_all_symbols(i, sym)                                                                                                                      \
    for (i = 0; i < 257; i++)                                                                                                                        \
        for (sym = symbol_hash[i]; sym; sym = sym->next)                                                                                             \
            if (sym->type != S_OTHER)

/** @name `struct symbol::flags` 位定义
 *  @{ */
#define SYMBOL_CONST     0x0001 /**< 字面常量符号（表达式右侧的 `"x"`、`y`、`m`、`n` 等） */
#define SYMBOL_CHECK     0x0008 /**< 正在做依赖递归检查，`sym_check_deps()` 置位 */
#define SYMBOL_CHOICE    0x0010 /**< `choice` 本身 */
#define SYMBOL_CHOICEVAL 0x0020 /**< `choice` 里的一个候选值 */
#define SYMBOL_VALID     0x0080 /**< 本代 `curr` 已算过，值有效（`sym_clear_all_valid()` 清零） */
#define SYMBOL_OPTIONAL  0x0100 /**< `optional`：作为 choice 候选时不必被选中 */
#define SYMBOL_WRITE     0x0200 /**< 需要写进 `.config`/autoconf */
#define SYMBOL_CHANGED   0x0400 /**< 自上次保存后发生过变化 */
#define SYMBOL_AUTO      0x1000 /**< `option auto`/环境符号：值自动派生，不写用户配置 */
#define SYMBOL_CHECKED   0x2000 /**< 依赖检查已完成，避免重复递归 */
#define SYMBOL_WARNED    0x8000 /**< 已就该符号输出过警告 */
#define SYMBOL_DEF       0x10000 /**< 任一来源存在默认值 */
#define SYMBOL_DEF_USER  0x10000 /**< 存在用户默认值（与 `SYMBOL_DEF` 同值，本仓库互换使用） */
#define SYMBOL_DEF_AUTO  0x20000 /**< 存在 autoconf 默认值 */
#define SYMBOL_DEF3      0x40000 /**< 预留：第三来源的默认值标志 */
#define SYMBOL_DEF4      0x80000 /**< 预留：第四来源的默认值标志 */
/**@}*/

/** @name 符号名与散列表常量
 *  @{ */
#define SYMBOL_MAXLENGTH 256   /**< 界面显示用的符号名长度上限（字节） */
#define SYMBOL_HASHSIZE  257   /**< `symbol_hash[]` 桶数，须与 `for_all_symbols()` 的 257 一致 */
#define SYMBOL_HASHMASK  0xff  /**< 散列下标掩码（255）；本仓库无任何地方引用它，实际桶数取 `SYMBOL_HASHSIZE` */
/**@}*/

/**
 * @brief 符号属性类型，对应配置语言里挂在条目上的一句话
 *
 * @details 一个符号可有多条 `struct property`，用 `type` 区分；
 *          `menu_add_prop()` 在建菜单时逐条登记。
 */
enum prop_type {
    P_UNKNOWN, /**< 未知/占位属性 */
    P_PROMPT,  /**< `prompt` 文本（含 `_tr` 多语言提示） */
    P_COMMENT, /**< `comment` 文本 */
    P_MENU,    /**< `menuconfig` 的菜单标题 */
    P_DEFAULT, /**< `default` 默认值，`expr` 是生效条件 */
    P_CHOICE,  /**< `choice` 的候选符号列表（`E_LIST`） */
    P_SELECT,  /**< `select`：本符号生效时把 `expr` 指向的符号置为 `tri` */
    P_RANGE,   /**< `range`：取值区间，`expr` 为 `E_RANGE` 节点 */
    P_ENV      /**< `option env="VAR"`：值取自环境变量 */
};

/**
 * @brief 符号的一条属性
 *
 * @details `visible` 保存该属性的显示条件（如 `depends on` 折叠进来的依赖），
 *          `menu` 指回产生该属性的菜单项，`file`/`lineno` 用于报错定位。
 */
struct property {
    struct property  *next;    /**< 同一符号的下一条属性（新属性头插） */
    struct symbol    *sym;     /**< 属性所属符号 */
    enum prop_type    type;    /**< 属性类型 */
    const char       *text;    /**< 提示/注释文本，`P_PROMPT`/`P_COMMENT`/`P_MENU` 才用 */
    struct expr_value visible; /**< 该属性的可见性表达式与求值结果 */
    struct expr      *expr;    /**< 属性携带的表达式（默认值条件、range、select 目标等） */
    struct menu      *menu;    /**< 产生本属性的菜单项 */
    struct file      *file;    /**< 定义所在的输入文件 */
    int               lineno;  /**< 定义所在行号 */
};

/**
 * @brief 遍历 `sym` 的属性链，只挑出类型等于 `tok` 的那些
 *
 * @details 展开成 `for` + `if`，必须紧跟一条语句；下面三个宏是常用类型的简写。
 */
#define for_all_properties(sym, st, tok)                                                                                                             \
    for (st = sym->prop; st; st = st->next)                                                                                                          \
        if (st->type == (tok))
/** @name `for_all_properties()` 的类型快捷写法
 *  @{ */
#define for_all_defaults(sym, st) for_all_properties(sym, st, P_DEFAULT) /**< 遍历全部 `default` 属性 */
#define for_all_choices(sym, st)  for_all_properties(sym, st, P_CHOICE)  /**< 遍历 `choice` 候选属性 */
/**@}*/
/**
 * @brief 遍历 `sym` 上带文本的属性（即真正的 prompt/comment/menu 标题）
 *
 * @details 与上面两个宏不同，这里判的是 `st->text` 非空而非属性类型，
 *          因为 `P_PROMPT`/`P_MENU`/`P_COMMENT` 都可能带文本。
 */
#define for_all_prompts(sym, st)                                                                                                                     \
    for (st = sym->prop; st; st = st->next)                                                                                                          \
        if (st->text)

/**
 * @brief 菜单树的一个节点
 *
 * @details `menu.c` 在解析时边解析边建链：`next` 是同层后继，`list` 是第一个子节点，
 *          `parent` 是父节点，`rootmenu` 为整棵树的根（带 `MENU_ROOT`）。
 *          `dep` 由 `menu_add_dep()` 累加 `depends on`/`if` 条件，
 *          `menu_finalize()` 再把可见性算进各属性的 `visible`。
 */
struct menu {
    struct menu     *next;    /**< 同层的下一个菜单项 */
    struct menu     *parent;  /**< 父菜单项，根为 NULL */
    struct menu     *list;    /**< 第一个子菜单项 */
    struct symbol   *sym;     /**< 关联符号；纯 `comment`/菜单容器可为 NULL */
    struct property *prompt;  /**< 用作标题的属性（`P_PROMPT`/`P_MENU`/`P_COMMENT`） */
    struct expr     *dep;     /**< 本条目的依赖表达式，NULL 表示无约束 */
    uint32_t         flags;   /**< `MENU_CHANGED`/`MENU_ROOT` 标志组合 */
    char            *help;    /**< `help` 文本（已去掉公共缩进），无帮助时为 NULL */
    struct file     *file;    /**< 定义所在的输入文件 */
    int              lineno;  /**< 定义所在行号 */
    void            *data;    /**< 留给前端界面的私有挂载点，核心代码不使用 */
};

/** @name `struct menu::flags` 取值
 *  @{ */
#define MENU_CHANGED 0x0001 /**< 该菜单项的值自上次刷新后发生变化 */
#define MENU_ROOT    0x0002 /**< 根菜单（`rootmenu`），不对应任何符号 */
/**@}*/

#ifndef SWIG

extern struct file *file_list;     /**< 已解析输入文件的链表头，`file_lookup()` 维护 */
extern struct file *current_file;  /**< 当前正在解析的输入文件 */
/** @brief 按名字取回已登记的 `struct file` 节点（未登记则新建）
 *
 *  @note 本仓库全仓（含 `*.cc`）没有任何定义或调用点，是从上游继承的死声明；
 *        实际使用的同类接口是 `util.c` 的 `file_lookup()`。
 *        属代码现状，本批仅登记不改。 */
struct file        *lookup_file(const char *name);

extern struct symbol  symbol_yes, symbol_no, symbol_mod; /**< 三个三值常量符号，表达式的 `y`/`m`/`n` */
extern struct symbol *modules_sym;                       /**< `MODULES` 符号，决定 `m` 是否可用 */
extern struct symbol *sym_defconfig_list;                /**< `config` 语句 `defconfig_list` 登记的符号集合 */
extern int            cdebug;                            /**< 界面调试输出开关，非 0 时打印额外信息 */
/** @brief 构造叶子节点 `E_SYMBOL`，直接把符号作为唯一操作数 */
struct expr          *expr_alloc_symbol(struct symbol *sym);
/** @brief 构造单子节点 `type(left = ce)`，用于 `E_NOT` 与 `E_LIST` 链表头 */
struct expr          *expr_alloc_one(enum expr_type type, struct expr *ce);
/** @brief 构造双子节点 `type(left = e1, right = e2)`，用于 `E_AND`/`E_OR` */
struct expr          *expr_alloc_two(enum expr_type type, struct expr *e1, struct expr *e2);
/** @brief 构造比较节点 `type(left.sym = s1, right.sym = s2)`，用于 `E_EQUAL`/`E_UNEQUAL`/`E_RANGE` */
struct expr          *expr_alloc_comp(enum expr_type type, struct symbol *s1, struct symbol *s2);
/** @brief 用 `E_AND` 连接两个表达式，任一为空则返回另一个（NULL 视作恒真单位元） */
struct expr          *expr_alloc_and(struct expr *e1, struct expr *e2);
/** @brief 用 `E_OR` 连接两个表达式，任一为空则返回另一个（NULL 视作恒假单位元） */
struct expr          *expr_alloc_or(struct expr *e1, struct expr *e2);
/** @brief 深拷贝整棵表达式树，符号指针与原树共享，不可复制的类型返回 NULL */
struct expr          *expr_copy(struct expr *org);
/** @brief 递归释放表达式节点（不释放其中的符号） */
void                  expr_free(struct expr *e);
/** @brief 判断两个表达式是否等价：`E_AND`/`E_OR` 会先消除公共因子再比较 */
int                   expr_eq(struct expr *e1, struct expr *e2);
/** @brief 就地消除 `*ep1` 与 `*ep2` 的公共子表达式，两侧改写为所在层的单位元 */
void                  expr_eliminate_eq(struct expr **ep1, struct expr **ep2);
/** @brief 按三值格求表达式的值：`E_AND` 取小、`E_OR` 取大、`E_NOT` 取反、比较节点比字符串值 */
tristate              expr_calc_value(struct expr *e);
/** @brief 就地吸收常量 `y`/`n`（`x && y = x`、`x && n = n`、`x || n = x`、`x || y = y`） */
struct expr          *expr_eliminate_yn(struct expr *e);
/** @brief 把三值符号的 `!= 'n'` 比较化简为裸符号引用 */
struct expr          *expr_trans_bool(struct expr *e);
/** @brief 合并同一符号上可代数化简的析取对，如 `(a='y') || (a='m') -> (a!='n')` */
struct expr          *expr_eliminate_dups(struct expr *e);
/** @brief 规范化表达式：布尔比较归一为符号/取反，并做德摩根、双重否定与常量取反 */
struct expr          *expr_transform(struct expr *e);
/** @brief 判断表达式树里是否引用了 `sym` */
int                   expr_contains_symbol(struct expr *dep, struct symbol *sym);
/** @brief 判断 `dep` 是否「以 `sym` 为前提」，即 `sym` 为 `n` 时依赖必不成立 */
bool                  expr_depends_symbol(struct expr *dep, struct symbol *sym);
/** @brief 从两个合取式中抽出公共合取项，剩余部分各自吸收成 `y` */
struct expr          *expr_extract_eq_and(struct expr **ep1, struct expr **ep2);
/** @brief 从两个析取式中抽出公共析取项，剩余部分各自吸收成 `n` */
struct expr          *expr_extract_eq_or(struct expr **ep1, struct expr **ep2);
/** @brief 按 `type` 层的结合律递归抽取 `*ep1`/`*ep2` 的公共项并累积到 `*ep` */
void                  expr_extract_eq(enum expr_type type, struct expr **ep, struct expr **ep1, struct expr **ep2);
/** @brief 生成「`e` 与 `sym` 比较」的等价表达式，即按 `sym` 展开整个子树的特征函数 */
struct expr          *expr_trans_compare(struct expr *e, enum expr_type type, struct symbol *sym);

/** @brief 把表达式按配置语言语法打印到文件流 */
void expr_fprint(struct expr *e, FILE *out);
struct gstr; /* forward */
/** @brief 把表达式按配置语言语法追加到可扩展字符串 */
void expr_gstr_print(struct expr *e, struct gstr *gs);

/**
 * @brief 判断表达式是否等价于恒真（NULL 或裸常量 `y`）
 *
 * @details `NULL` 表示「无约束」，求值为 `yes`，故与 `left.sym == &symbol_yes`
 *          的 `E_SYMBOL` 一并视为恒真；`expr_transform()`/`expr_eliminate_dups2()`
 *          用它判断公共项是否已被抽干。
 *
 * @param[in] e 待判定的表达式，可为 NULL
 * @return 恒真返回 1，否则返回 0
 */
static inline int expr_is_yes(struct expr *e)
{
    return !e || (e->type == E_SYMBOL && e->left.sym == &symbol_yes);
}

/**
 * @brief 判断表达式是否等价于恒假（裸常量 `n`）
 *
 * @details 与 `expr_is_yes()` 不同，NULL 在这里返回 0——空表达式按恒真处理，
 *          因此「无节点」永远不等于 `n`。`expr_eliminate_dups2()` 用它
 *          识别 `(A && B) || (!A || !B)` 这类恒真式。
 *
 * @param[in] e 待判定的表达式，可为 NULL
 * @return 恰为常量 `n` 的叶子返回 1，否则返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int expr_is_no(struct expr *e)
{
    return e && (e->type == E_SYMBOL && e->left.sym == &symbol_no);
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* EXPR_H */
