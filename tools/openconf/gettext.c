/**
 * @file tools/openconf/gettext.c
 * @brief 中文简要说明
 */
/*
 * Arnaldo Carvalho de Melo <acme@conectiva.com.br>, 2005
 * Released under the terms of the GNU GPL v2.0
 */

/**
 * @file gettext.c
 * @author Arnaldo Carvalho de Melo <acme@conectiva.com.br>
 * @brief 从 openconf 菜单树抽取可翻译词条并输出 xgettext 风格 POT 条目的独立小工具
 *
 * @details 构建期主机侧程序（对应 Makefile 的 po 目标）：`conf_parse()` 解析
 *          配置语法文件后，`menu_build_message_list()` 递归收集所有菜单
 *          提示语与帮助文本，`escape()` 把原始串转义为 C 字面量形态的
 *          msgid，同名消息以单链表 `message__list` 去重并累积其出现位置
 *          （`file_line` 链），最终 `menu__xgettext()` 按
 *          "`文件:行号` 引用注释 + msgid + 空 msgstr" 的 .po 语法打印到
 *          stdout，供外层脚本生成/更新翻译目录。它也是 `OPENCONF_NO_NLS`
 *          构建下 openconf.h 中 gettext 桩函数的对照参考。
 */

#include <stdlib.h>
#include <string.h>

#define OPENCONF_DIRECT_LINK
#include "openconf.h"

/**
 * @brief 把任意文本转义成 gettext 使用的 C 字符串字面量形态
 *
 * @details 先写一个起始双引号。单行文本只需在遇到双引号时前插反斜杠，末尾
 *          再补一个双引号与终止符。文本含换行则按多行拼接：起始双引号后立刻
 *          再写一个双引号、一个真实换行、一个双引号，即以空字面量换行后另起
 *          一行；此后每遇到原文中的一个换行，就写入反斜杠、字母 n、双引号、
 *          真实换行、双引号这 5 个字节，把 C 转义序列与字符串拼接同时完成。
 *          若原文恰以换行结尾，结尾处多写出的一次拼接会由回收 3 个字节抵消，
 *          避免留下空的末行。
 *
 * @param[in] text 原始文本，不可为 NULL
 * @param[out] bf 输出缓冲区，写入以 NUL 结尾的字面量
 * @param[in] len `bf` 的总容量（字节）
 * @return `bf` 本身；文本超出容量时在边界处静默截断
 *
 * @note 容量扣减滞后于写入：换行分支先写 5 字节才做 `len -= 5`，入口仅
 *       保证 `len` 大于 1，剩余容量不足时仍会写出，存在越过 `bf` 尾部的
 *       风险。属代码现状，本批仅登记不改。
 */
static char *escape(const char *text, char *bf, int len)
{
    char *bfp       = bf;
    int   multiline = strchr(text, '\n') != NULL;
    int   eol       = 0;
    int   textlen   = strlen(text);

    if ((textlen > 0) && (text[textlen - 1] == '\n')) {
        eol = 1;
    }

    *bfp++ = '"';
    --len;

    if (multiline) {
        *bfp++ = '"';
        *bfp++ = '\n';
        *bfp++ = '"';
        len -= 3;
    }

    while (*text != '\0' && len > 1) {
        if (*text == '"') {
            *bfp++ = '\\';
        } else if (*text == '\n') {
            *bfp++ = '\\';
            *bfp++ = 'n';
            *bfp++ = '"';
            *bfp++ = '\n';
            *bfp++ = '"';
            len -= 5;
            ++text;
            goto next;
        }

        *bfp++ = *text++;
    next:
        --len;
    }

    if (multiline && eol) {
        bfp -= 3;
    }

    *bfp++ = '"';
    *bfp   = '\0';

    return bf;
}

/** @brief 一条消息在配置语法文件中的一个出现位置（单链表节点） */
struct file_line {
    struct file_line *next; /**< 下一个出现位置，链表尾为 NULL */
    char             *file; /**< 来源文件名，保存调用方指针不复制 */
    int               lineno; /**< 在该文件中的行号 */
};

/**
 * @brief 分配并初始化一个 `file_line` 出现位置节点
 *
 * @param[in] file 文件名指针，直接保存不复制
 * @param[in] lineno 行号
 * @return 新节点；内存分配失败返回 NULL
 */
static struct file_line *file_line__new(char *file, int lineno)
{
    struct file_line *self = malloc(sizeof(*self));

    if (self == NULL) {
        goto out;
    }

    self->file   = file;
    self->lineno = lineno;
    self->next   = NULL;
out:
    return self;
}

/** @brief 一条待翻译消息及其全部出现位置 */
struct message {
    const char       *msg;    /**< 已转义的 msgid（C 字面量形态，`strdup` 拷贝） */
    const char       *option; /**< 关联配置符号名（帮助文本用），可为 NULL */
    struct message   *next;   /**< 全局消息链表后继 */
    struct file_line *files;  /**< 出现位置链表头，头插法累积 */
};

static struct message *message__list; /**< 全局消息链表头，同文消息只保留一条 */

/**
 * @brief 构造一条新消息并挂上首个出现位置
 *
 * @details `msg` 经 `strdup()` 复制所有权归消息本身；`file` 与 `option`
 *          只保存指针，生命周期由调用方（语法文件字符串池）保证。
 *          任一分配失败即逐层回滚（先释放已建的 `files` 节点再释放自身）。
 *
 * @param[in] msg 已转义的消息文本
 * @param[in] option 关联符号名，可为 NULL
 * @param[in] file 来源文件名
 * @param[in] lineno 行号
 * @return 新消息；内存不足返回 NULL
 */
static struct message *message__new(const char *msg, char *option, char *file, int lineno)
{
    struct message *self = malloc(sizeof(*self));

    if (self == NULL) {
        goto out;
    }

    self->files = file_line__new(file, lineno);

    if (self->files == NULL) {
        goto out_fail;
    }

    self->msg = strdup(msg);

    if (self->msg == NULL) {
        goto out_fail_msg;
    }

    self->option = option;
    self->next   = NULL;
out:
    return self;
out_fail_msg:
    free(self->files);
out_fail:
    free(self);
    self = NULL;
    goto out;
}

/**
 * @brief 在全局消息链表中按转义后的 msgid 精确查找消息
 *
 * @param[in] msg 已转义的消息文本，用 `strcmp()` 比对
 * @return 命中的消息；未找到返回 NULL
 *
 * @note 函数名拼写错误，漏了一个字母 s（应为 `message__find`），文件内
 *       一致使用故功能无误。属代码现状，本批仅登记不改。
 */
static struct message *mesage__find(const char *msg)
{
    struct message *m = message__list;

    while (m != NULL) {
        if (strcmp(m->msg, msg) == 0) {
            break;
        }

        m = m->next;
    }

    return m;
}

/**
 * @brief 把一个新的出现位置头插进消息 `self` 的 `files` 链表
 *
 * @param[in,out] self 目标消息
 * @param[in] file 文件名指针，不复制
 * @param[in] lineno 行号
 * @return 成功返回 0；节点分配失败返回 -1
 */
static int message__add_file_line(struct message *self, char *file, int lineno)
{
    int               rc = -1;
    struct file_line *fl = file_line__new(file, lineno);

    if (fl == NULL) {
        goto out;
    }

    fl->next    = self->files;
    self->files = fl;
    rc          = 0;
out:
    return rc;
}

/**
 * @brief 把一条提示/帮助文本转义后并入全局消息表（同文合并位置，异文新建）
 *
 * @details 先用 `escape()` 把 `msg` 转成 C 字面量写入局部 16 KiB 缓冲 `bf`，
 *          再以转义结果 `mesage__find()` 查重：命中则仅 `message__add_file_line()`
 *          追加出现位置，未命中则 `message__new()` 头插进 `message__list`。
 *
 * @param[in] msg 原始消息文本（菜单提示或帮助），不可为 NULL
 * @param[in] option 关联符号名，可为 NULL
 * @param[in] file 来源文件名
 * @param[in] lineno 行号
 * @return 成功返回 0；查重命中但位置节点分配失败，或新消息分配失败，返回 -1
 *
 * @note `msg` 为 NULL 时 `escape()` 直接解引用空指针；`bf` 容量固定 16384，
 *       超长文本被静默截断后再查重，可能把不同的长消息误合同一前缀。
 *       属代码现状，本批仅登记不改。
 */
static int message__add(const char *msg, char *option, char *file, int lineno)
{
    int             rc = 0;
    char            bf[16384];
    char           *escaped = escape(msg, bf, sizeof(bf));
    struct message *m       = mesage__find(escaped);

    if (m != NULL) {
        rc = message__add_file_line(m, file, lineno);
    } else {
        m = message__new(escaped, option, file, lineno);

        if (m != NULL) {
            m->next       = message__list;
            message__list = m;
        } else {
            rc = -1;
        }
    }

    return rc;
}

/**
 * @brief 递归收集以 `menu` 为根的子树中全部可翻译字符串进全局消息表
 *
 * @details 先登记菜单提示 `menu_get_prompt()`（根菜单的文件名以 "Root Menu"
 *          代替）；若该菜单挂有符号且带帮助文本，再登记帮助，`option` 记
 *          符号名，便于 .po 中按选项分组。随后仅对"自身带 prompt 属性"的
 *          子菜单递归。
 *
 * @param[in] menu 待遍历的菜单节点，入口通常是 `menu_get_root_menu(NULL)`
 *
 * @note 根菜单既无 prompt 也无符号，`menu_get_prompt()` 返回 NULL 仍被送进
 *       `message__add()` 转义，存在空指针解引用风险；prompt 属性为空的
 *       中间菜单连同其整个子树都不被遍历，可能漏收词条。
 *       属代码现状，本批仅登记不改。
 */
void menu_build_message_list(struct menu *menu)
{
    struct menu *child;

    message__add(menu_get_prompt(menu), NULL, menu->file == NULL ? "Root Menu" : menu->file->name, menu->lineno);

    if (menu->sym != NULL && menu_has_help(menu)) {
        message__add(menu_get_help(menu), menu->sym->name, menu->file == NULL ? "Root Menu" : menu->file->name, menu->lineno);
    }

    for (child = menu->list; child != NULL; child = child->next) {
        if (child->prompt != NULL) {
            menu_build_message_list(child);
        }
    }
}

/**
 * @brief 按 .po 引用注释格式打印一条消息的全部 "`文件:行号`" 出现位置
 *
 * @details 输出形如：换行、（`option` 非空时）"`# 符号名:00000`" 分组行、
 *          "`#: f1:l1, f2:l2`" 位置行、再换行。00000 是占位行号，供外层
 *          脚本回填真实位置。
 *
 * @param[in] self 待打印的消息，其 `files` 链表至少含一个节点
 *
 * @note 未判空即解引用 `self->files` 首个节点。属代码现状，本批仅登记不改。
 */
static void message__print_file_lineno(struct message *self)
{
    struct file_line *fl = self->files;

    putchar('\n');

    if (self->option != NULL) {
        printf("# %s:00000\n", self->option);
    }

    printf("#: %s:%d", fl->file, fl->lineno);
    fl = fl->next;

    while (fl != NULL) {
        printf(", %s:%d", fl->file, fl->lineno);
        fl = fl->next;
    }

    putchar('\n');
}

/**
 * @brief 打印一条消息的 POT 块：位置引用注释加 "`msgid`/空 `msgstr`" 两行
 *
 * @param[in] self 待打印的消息，`msg` 已是转义后的 C 字面量
 */
static void message__print_gettext_msgid_msgstr(struct message *self)
{
    message__print_file_lineno(self);

    printf(
        "msgid %s\n"
        "msgstr \"\"\n",
        self->msg);
}

/**
 * @brief 把全局消息表整体输出为 xgettext 风格的 POT 条目序列
 *
 * @details 顺序遍历 `message__list`（新消息头插，故输出为收集的逆序），
 *          以 `strlen(m->msg) > sizeof("\"\"")` 过滤空串条目后逐条打印。
 *
 * @note 判据是"长度大于 3"，转义后长度恰为 3 的单字符词条（形如双引号
 *       夹一个字符）也会被当作空串跳过。属代码现状，本批仅登记不改。
 */
void menu__xgettext(void)
{
    struct message *m = message__list;

    while (m != NULL) {
        /* skip empty lines ("") */
        if (strlen(m->msg) > sizeof("\"\"")) {
            message__print_gettext_msgid_msgstr(m);
        }

        m = m->next;
    }
}

/**
 * @brief 词条抽取工具入口：解析 openconf 语法文件并把词条打印到 stdout
 *
 * @details 流程为 `conf_parse(av[1])` 建配置树 → `menu_build_message_list()`
 *          从根菜单收集词条 → `menu__xgettext()` 输出，由外层脚本重定向
 *          进 po 模板。
 *
 * @param[in] ac 命令行参数个数（当前未使用）
 * @param[in] av 命令行参数数组，`av[1]` 为 openconf 语法文件路径
 * @return 恒返回 0
 *
 * @note 不检查 `ac`，缺参数时 `av[1]` 越界；消息表建成后不释放，
 *       `message__list` 全程泄漏（进程即退，登记备查）。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int main(int ac, char **av)
{
    conf_parse(av[1]);

    menu_build_message_list(menu_get_root_menu(NULL));
    menu__xgettext();
    return 0;
}
