/**
 * @file tools/openconf/mconf.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 * Introduced single menu mode (show all sub-menus in one large tree).
 * 2002-11-06 Petr Baudis <pasky@ucw.cz>
 * i18n, 2005, Arnaldo Carvalho de Melo <acme@conectiva.com.br>
 */

/**
 * @file mconf.c
 * @author Roman Zippel <zippel@linux-m68k.org>
 * @brief OpenConf 基于 ncurses/lxdialog 的文本界面配置器（`make menuconfig`）主程序
 *
 * @details 顶层 Makefile 的 `menuconfig` 规则先编译本程序，再以
 *          `./tools/openconf/mconf $(OPENCONF_INPUT)` 调用（语法文件默认
 *          `openconf.cfg`）。`main()` 的流程是：`conf_parse()` 解析语法并由
 *          `menu_finalize()` 收口菜单树 → `conf_read(NULL)` 按 `OPENCONF_CONFIG`
 *          （默认 `.config`）回填用户值 → 读 `OPENCONF_MENUCONFIG_MODE` 决定是否
 *          进入单菜单模式 → `init_dialog()` 起 curses → `set_config_filename()`
 *          生成窗底标题并缓存当前配置文件名 → `conf(&rootmenu)` 主循环 →
 *          退出时按 `dialog_yesno()` 的答复决定是否 `conf_write()` 保存，
 *          最后恒调 `conf_write_autoconf()` 写出 `tmp/openconf.conf` 供后续构建取自动值。
 *          Petr Baudis 引入的单菜单模式（`single_menu_mode`）把所有子菜单展开成
 *          一棵大树的条目，用 `menu->data` 记录某容器是否已展开；
 *          Arnaldo Carvalho de Melo 的 i18n 体现为静态文本表全部包在 `N_()` 里、
 *          运行处再套 `_()`（见 `openconf.h`）。
 *          界面数据完全来自 menu.c 产出的成品菜单树：`build_conf()` 深度优先把可见
 *          条目转成 lxdialog 的 item 链表（tag `'m'` 菜单、`'t'` 布尔/三态、
 *          `'s'` 字符串/整型/十六进制、`':'` 不可操作项），`conf()` 再把
 *          `dialog_menu()` 返回的动作码派发给 `conf_choice()`/`conf_string()`/
 *          `conf_load()`/`conf_save()`/`search_conf()`。搜索与帮助窗口用
 *          `get_prompt_str()`/`get_symbol_str()` 把 `depends on`/`select` 的表达式经
 *          `expr_gstr_print()` 打成 `Depends on:`/`Selects:`/`Selected by:` 文本。
 *          与上游 kconfig 的 mconf 不同，本文件只有 lxdialog 交互这一条路径：
 *          没有 `--build`/`--savedef`/`-c` 之类的命令行模式，也不解析 `av[1]` 之外的参数
 *          （命令行非交互模式在 conf.c）。
 *          本文件是构建期主机侧工具代码，不参与 hypervisor 运行期。
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define OPENCONF_DIRECT_LINK
#include "lxdialog/dialog.h"
#include "openconf.h"

/** @brief lxdialog 界面用到的全部静态可翻译文本（同一 `static const char` 声明串里逐个初始化）
 *
 * @details 均用 `N_()` 标记供词条抽取、运行时在显示处套 `_()`：
 *          `mconf_readme` 是主菜单 Help 按钮输出的总说明（含 `[]`/`<>`/`{}`/`--`
 *          图例、按键说明、`OPENCONF_MENUCONFIG_MODE`/`OPENCONF_MENUCONFIG_COLOR`
 *          两个环境变量的用法）；`menu_instructions` 是菜单窗口顶部的操作提示；
 *          `radiolist_instructions` 用于 choice 单选列表；三个
 *          `inputbox_instructions_*` 按 `S_INT`/`S_HEX`/`S_STRING` 选作输入框标题行；
 *          `setmod_text` 在"`y` 因依赖只到 `m` 而改判 `m`"失败时提示；
 *          `nohelp_text` 是条目无 `---help---` 时的兜底；
 *          `load_config_text`/`load_config_help` 与 `save_config_text`/`save_config_help`
 *          成对用于"载入/保存备用配置文件"；`search_help` 说明搜索结果的字段含义。
 *          这些串都是只读静态数据，直接交给 dialog_* 打印。
 */
static const char mconf_readme[] =
    N_("Overview\n"
       "--------\n"
       "Some features may be built directly into a software.  Some features\n"
       "may be completely removed altogether.  There are also certain\n"
       "parameters which are not really features, but must be\n"
       "entered in as decimal or hexadecimal numbers or possibly text.\n"
       "\n"
       "Menu items beginning with following braces represent features that\n"
       "  [ ] can be built in or removed\n"
       "  < > can be built in, modularized or removed\n"
       "  { } can be built in or modularized (selected by other feature)\n"
       "  - - are selected by other feature,\n"
       "while *, M or whitespace inside braces means to build in, build as\n"
       "a module or to exclude the feature respectively.\n"
       "\n"
       "To change any of these features, highlight it with the cursor\n"
       "keys and press <Y> to build it in, <M> to make it a module or\n"
       "<N> to removed it.  You may also press the <Space Bar> to cycle\n"
       "through the available options (ie. Y->N->M->Y).\n"
       "\n"
       "Some additional keyboard hints:\n"
       "\n"
       "Menus\n"
       "----------\n"
       "o  Use the Up/Down arrow keys (cursor keys) to highlight the item\n"
       "   you wish to change or submenu wish to select and press <Enter>.\n"
       "   Submenus are designated by \"--->\".\n"
       "\n"
       "   Shortcut: Press the option's highlighted letter (hotkey).\n"
       "             Pressing a hotkey more than once will sequence\n"
       "             through all visible items which use that hotkey.\n"
       "\n"
       "   You may also use the <PAGE UP> and <PAGE DOWN> keys to scroll\n"
       "   unseen options into view.\n"
       "\n"
       "o  To exit a menu use the cursor keys to highlight the <Exit> button\n"
       "   and press <ENTER>.\n"
       "\n"
       "   Shortcut: Press <ESC><ESC> or <E> or <X> if there is no hotkey\n"
       "             using those letters.  You may press a single <ESC>, but\n"
       "             there is a delayed response which you may find annoying.\n"
       "\n"
       "   Also, the <TAB> and cursor keys will cycle between <Select>,\n"
       "   <Exit> and <Help>\n"
       "\n"
       "o  To get help with an item, use the cursor keys to highlight <Help>\n"
       "   and Press <ENTER>.\n"
       "\n"
       "   Shortcut: Press <H> or <?>.\n"
       "\n"
       "\n"
       "Radiolists  (Choice lists)\n"
       "-----------\n"
       "o  Use the cursor keys to select the option you wish to set and press\n"
       "   <S> or the <SPACE BAR>.\n"
       "\n"
       "   Shortcut: Press the first letter of the option you wish to set then\n"
       "             press <S> or <SPACE BAR>.\n"
       "\n"
       "o  To see available help for the item, use the cursor keys to highlight\n"
       "   <Help> and Press <ENTER>.\n"
       "\n"
       "   Shortcut: Press <H> or <?>.\n"
       "\n"
       "   Also, the <TAB> and cursor keys will cycle between <Select> and\n"
       "   <Help>\n"
       "\n"
       "\n"
       "Data Entry\n"
       "-----------\n"
       "o  Enter the requested information and press <ENTER>\n"
       "   If you are entering hexadecimal values, it is not necessary to\n"
       "   add the '0x' prefix to the entry.\n"
       "\n"
       "o  For help, use the <TAB> or cursor keys to highlight the help option\n"
       "   and press <ENTER>.  You can try <TAB><H> as well.\n"
       "\n"
       "\n"
       "Text Box    (Help Window)\n"
       "--------\n"
       "o  Use the cursor keys to scroll up/down/left/right.  The VI editor\n"
       "   keys h,j,k,l function here as do <SPACE BAR> and <B> for those\n"
       "   who are familiar with less and lynx.\n"
       "\n"
       "o  Press <E>, <X>, <Enter> or <Esc><Esc> to exit.\n"
       "\n"
       "\n"
       "Alternate Configuration Files\n"
       "-----------------------------\n"
       "Menuconfig supports the use of alternate configuration files for\n"
       "those who, for various reasons, find it necessary to switch\n"
       "between different configurations.\n"
       "\n"
       "At the end of the main menu you will find two options.  One is\n"
       "for saving the current configuration to a file of your choosing.\n"
       "The other option is for loading a previously saved alternate\n"
       "configuration.\n"
       "\n"
       "Even if you don't use alternate configuration files, but you\n"
       "find during a Menuconfig session that you have completely messed\n"
       "up your settings, you may use the \"Load Alternate...\" option to\n"
       "restore your previously saved settings from \".config\" without\n"
       "restarting Menuconfig.\n"
       "\n"
       "Other information\n"
       "-----------------\n"
       "If you use Menuconfig in an XTERM window make sure you have your\n"
       "$TERM variable set to point to a xterm definition which supports color.\n"
       "Otherwise, Menuconfig will look rather bad.  Menuconfig will not\n"
       "display correctly in a RXVT window because rxvt displays only one\n"
       "intensity of color, bright.\n"
       "\n"
       "Menuconfig will display larger menus on screens or xterms which are\n"
       "set to display more than the standard 25 row by 80 column geometry.\n"
       "In order for this to work, the \"stty size\" command must be able to\n"
       "display the screen's current row and column geometry.  I STRONGLY\n"
       "RECOMMEND that you make sure you do NOT have the shell variables\n"
       "LINES and COLUMNS exported into your environment.  Some distributions\n"
       "export those variables via /etc/profile.  Some ncurses programs can\n"
       "become confused when those variables (LINES & COLUMNS) don't reflect\n"
       "the true screen size.\n"
       "\n"
       "Optional personality available\n"
       "------------------------------\n"
       "If you prefer to have all of the options listed in a single\n"
       "menu, rather than the default multimenu hierarchy, run the menuconfig\n"
       "with " OPENCONF_MENUCONFIG_MODE_ENVNAME " environment variable set to single_menu. Example:\n"
       "\n"
       "make " OPENCONF_MENUCONFIG_MODE_ENVNAME "=single_menu menuconfig\n"
       "\n"
       "<Enter> will then unroll the appropriate category, or enfold it if it\n"
       "is already unrolled.\n"
       "\n"
       "Note that this mode can eventually be a little more CPU expensive\n"
       "(especially with a larger number of unrolled categories) than the\n"
       "default mode.\n"
       "\n"
       "Different color themes available\n"
       "--------------------------------\n"
       "It is possible to select different color themes using the variable\n" OPENCONF_MENUCONFIG_COLOR_ENVNAME ". To select a theme use:\n"
       "\n"
       "make " OPENCONF_MENUCONFIG_COLOR_ENVNAME "=<theme> menuconfig\n"
       "\n"
       "Available themes are\n"
       " mono       => selects colors suitable for monochrome displays\n"
       " blackbg    => selects a color scheme with black background\n"
       " classic    => theme with blue background. The classic look\n"
       " bluetitle  => a LCD friendly version of classic. (default)\n"
       "\n"),
                  menu_instructions[]            = N_("Arrow keys navigate the menu.  "
                                                                 "<Enter> selects submenus --->.  "
                                                                 "Highlighted letters are hotkeys.  "
                                                                 "Pressing <Y> selectes a feature, while <N> will exclude a feature.  "
                                                                 "Press <Esc><Esc> to exit, <?> for Help, </> for Search.  "
                                                                 "Legend: [*] feature is selected  [ ] feature is excluded"),
                  radiolist_instructions[]       = N_("Use the arrow keys to navigate this window or "
                                                            "press the hotkey of the item you wish to select "
                                                            "followed by the <SPACE BAR>. "
                                                            "Press <?> for additional information about this option."),
                  inputbox_instructions_int[]    = N_("Please enter a decimal value. "
                                                         "Fractions will not be accepted.  "
                                                         "Use the <TAB> key to move from the input field to the buttons below it."),
                  inputbox_instructions_hex[]    = N_("Please enter a hexadecimal value. "
                                                         "Use the <TAB> key to move from the input field to the buttons below it."),
                  inputbox_instructions_string[] = N_("Please enter a string value. "
                                                      "Use the <TAB> key to move from the input field to the buttons below it."),
                  setmod_text[]                  = N_("This feature depends on another which has been configured as a module.\n"
                                                                       "As a result, this feature will be built as a module."),
                  nohelp_text[]                  = N_("There is no help available for this option.\n"),
                  load_config_text[]             = N_("Enter the name of the configuration file you wish to load.  "
                                                                  "Accept the name shown to restore the configuration you "
                                                                  "last retrieved.  Leave blank to abort."),
                  load_config_help[]             = N_("\n"
                                                                  "For various reasons, one may wish to keep several different\n"
                                                                  "configurations available on a single machine.\n"
                                                                  "\n"
                                                                  "If you have saved a previous configuration in a file other than the\n"
                                                                  "default, entering the name of the file here will allow you\n"
                                                                  "to modify that configuration.\n"
                                                                  "\n"
                                                                  "If you are uncertain, then you have probably never used alternate\n"
                                                                  "configuration files.  You should therefor leave this blank to abort.\n"),
                  save_config_text[]             = N_("Enter a filename to which this configuration should be saved "
                                                                  "as an alternate.  Leave blank to abort."),
                  save_config_help[]             = N_("\n"
                                                                  "For various reasons, one may wish to keep different\n"
                                                                  "configurations available on a single machine.\n"
                                                                  "\n"
                                                                  "Entering a file name here will allow you to later retrieve, modify\n"
                                                                  "and use the current configuration as an alternate to whatever\n"
                                                                  "configuration options you have selected at that time.\n"
                                                                  "\n"
                                                                  "If you are uncertain what all this means then you should probably\n"
                                                                  "leave this blank.\n"),
                  search_help[]                  = N_("\n"
                                                                       "Search for symbols and display their relations.\n"
                                                                       "Regular expressions are allowed.\n"
                                                                       "Example: search for \"^FOO\"\n"
                                                                       "Result:\n"
                                                                       "-----------------------------------------------------------------\n"
                                                                       "Symbol: FOO [=m]\n"
                                                                       "Prompt: Foo bus is used to drive the bar HW\n"
                                                                       "Defined at drivers/pci/openconf.cfg:47\n"
                                                                       "Depends on: X86_LOCAL_APIC && X86_IO_APIC || IA64\n"
                                                                       "Location:\n"
                                                                       "  -> Bus options (PCI, PCMCIA, EISA, MCA, ISA)\n"
                                                                       "    -> PCI support (PCI [=y])\n"
                                                                       "      -> PCI access mode (<choice> [=y])\n"
                                                                       "Selects: LIBCRC32\n"
                                                                       "Selected by: BAR\n"
                                                                       "-----------------------------------------------------------------\n"
                                                                       "o The line 'Prompt:' shows the text used in the menu structure for\n"
                                                                       "  this symbol\n"
                                                                       "o The 'Defined at' line tell at what file / line number the symbol\n"
                                                                       "  is defined\n"
                                                                       "o The 'Depends on:' line tell what symbols needs to be defined for\n"
                                                                       "  this symbol to be visible in the menu (selectable)\n"
                                                                       "o The 'Location:' lines tell where in the menu structure this symbol\n"
                                                                       "  is located\n"
                                                                       "    A location followed by a [=y] indicate that this is a selectable\n"
                                                                       "    menu item - and current value is displayed inside brackets.\n"
                                                                       "o The 'Selects:' line tell what symbol will be automatically\n"
                                                                       "  selected if this symbol is selected (y or m)\n"
                                                                       "o The 'Selected by' line tell what symbol has selected this symbol\n"
                                                                       "\n"
                                                                       "Only relevant lines are shown.\n"
                                                                       "\n\n"
                                                                       "Search examples:\n"
                                                                       "Examples: USB	=> find all symbols containing USB\n"
                                                                       "          ^USB => find all symbols starting with USB\n"
                                                                       "          USB$ => find all symbols ending with USB\n"
                                                                       "\n");

/** @name lxdialog 渲染菜单树的模块内部状态
 * @{
 */
static int          indent;            /**< 当前条目文本的缩进列数，`build_conf()` 递归进子层时按 `doint`（通常 2）加减 */
static struct menu *current_menu;      /**< 正在渲染的菜单子树根；注意与 menu.c 解析期同名游标无关，本份是 mconf 私有静态 */
static int          child_count;       /**< 累计 `build_conf()` 生成的条目数，`conf()` 用 `!child_count` 判断菜单是否为空（全文件只自增、无清零） */
static int          single_menu_mode;  /**< 由 `OPENCONF_MENUCONFIG_MODE=single_menu` 置 1：所有子菜单在同一页展开/折叠 */
/**@}*/

static void conf(struct menu *menu);
static void conf_choice(struct menu *menu);
static void conf_string(struct menu *menu);
static void conf_load(void);
static void conf_save(void);
static void show_textbox(const char *title, const char *text, int r, int c);
static void show_helptext(const char *title, const char *text);
static void show_help(struct menu *menu);

/**
 * @brief 把一条属性的定位信息、显示条件与在菜单树中的路径追加到结果字符串
 *
 * @details 输出格式（搜索/帮助窗口逐行显示，见 `search_help` 的字段说明）：
 *          - `Prompt: 标题文本`：属性文本经 `_()` 翻译；
 *          - `  Defined at 文件:行号`：取属性回指的菜单项 `prop->menu` 记录的
 *            语法位置，即该 prompt 书写处；
 *          - `  Depends on: 表达式`：仅当 `expr_is_yes()` 判定显示条件非恒真时输出，
 *            内容由 `expr_gstr_print()` 按配置语言语法打印（这是 `menu_finalize()`
 *            折叠了所有父层依赖之后的结果）；
 *          - `  Location:` 加逐级缩进的 `-> 各级父菜单标题`：先把 `prop->menu->parent`
 *            往上到 `rootmenu`（不含）的祖先收进局部数组，再倒序打印，缩进从 4 列
 *            起每层加 2；父菜单带符号时追加 ` (符号名 [=当前值])`，符号名缺失
 *            （choice）用 `_("<choice>")` 占位，值由 `sym_get_string_value()` 给出。
 *          路径最多取 8 级祖先，更深的嵌套被截断。
 *
 * @param[in,out] r   结果字符串，由调用方（`get_symbol_str()`）持有并继续追加
 * @param[in]     prop 带标题文本的属性，即某条 prompt/comment/menu
 *
 * @note 未判 `prop->text`/`prop->menu`/`prop->menu->file` 是否为 NULL，
 *       调用方 `get_symbol_str()` 用 `for_all_prompts` 只保证文本非空；
 *       超过 8 级的菜单路径在此被静默截断。属代码现状，本批仅登记不改。
 */
static void get_prompt_str(struct gstr *r, struct property *prop)
{
    int          i, j;
    struct menu *submenu[8], *menu;

    str_printf(r, _("Prompt: %s\n"), _(prop->text));
    str_printf(r, _("  Defined at %s:%d\n"), prop->menu->file->name, prop->menu->lineno);

    if (!expr_is_yes(prop->visible.expr)) {
        str_append(r, _("  Depends on: "));
        expr_gstr_print(prop->visible.expr, r);
        str_append(r, "\n");
    }

    menu = prop->menu->parent;

    for (i = 0; menu != &rootmenu && i < 8; menu = menu->parent) {
        submenu[i++] = menu;
    }

    if (i > 0) {
        str_printf(r, _("  Location:\n"));

        for (j = 4; --i >= 0; j += 2) {
            menu = submenu[i];
            str_printf(r, "%*c-> %s", j, ' ', _(menu_get_prompt(menu)));

            if (menu->sym) {
                str_printf(r, " (%s [=%s])", menu->sym->name ? menu->sym->name : _("<choice>"), sym_get_string_value(menu->sym));
            }

            str_append(r, "\n");
        }
    }
}

/**
 * @brief 汇总一个符号的全部对外可见信息，作为搜索结果与帮助页尾部的关系清单
 *
 * @details 依次追加：
 *          - `Symbol: 名字 [=当前值]`：名字缺失（choice/常量符号）时整行省略，
 *            当前值取 `sym_get_string_value()`（choice 显示的是选中的候选值）；
 *          - 每条 prompt 的详情：`for_all_prompts` 只挑属性链上 `text` 非空的属性
 *            （即真正的 prompt/comment/menu 标题），逐条转 `get_prompt_str()` 输出
 *            其 Defined at/Depends on/Location；同一符号在多处出现时会有多段；
 *          - `Selects:` 后面用 ` && ` 连接全部 `P_SELECT` 属性的表达式（即本符号
 *            被选中时会连带打开的符号），一条都没有则整行省略；
 *          - `Selected by:` 输出 `sym->rev_dep.expr`，即 `menu_finalize()` 反向登记
 *            进本符号的所有"被谁 select"的合取式，无反向依赖则省略；
 *          - 结尾固定两个空行，便于搜索结果分页。
 *
 * @param[in,out] r   结果字符串，由调用方持有
 * @param[in]     sym 目标符号
 *
 * @note 开头对 `sym` 做了判空、后续 `sym->rev_dep.expr` 却无条件解引用，
 *       传入 NULL 会崩溃；`Selects:` 用 ` && ` 连接但 `expr_gstr_print()` 打印的
 *       是各自完整表达式，多项时读起来像合取而非并列。属代码现状，本批仅登记不改。
 */
static void get_symbol_str(struct gstr *r, struct symbol *sym)
{
    bool             hit;
    struct property *prop;

    if (sym && sym->name) {
        str_printf(r, "Symbol: %s [=%s]\n", sym->name, sym_get_string_value(sym));
    }

    for_all_prompts(sym, prop) get_prompt_str(r, prop);
    hit = false;
    for_all_properties(sym, prop, P_SELECT)
    {
        if (!hit) {
            str_append(r, "  Selects: ");
            hit = true;
        } else {
            str_printf(r, " && ");
        }

        expr_gstr_print(prop->expr, r);
    }

    if (hit) {
        str_append(r, "\n");
    }

    if (sym->rev_dep.expr) {
        str_append(r, _("  Selected by: "));
        expr_gstr_print(sym->rev_dep.expr, r);
        str_append(r, "\n");
    }

    str_append(r, "\n\n");
}

/**
 * @brief 把搜索命中的符号数组逐个渲染成关系说明文本，无命中时给出提示
 *
 * @details `sym_re_search()` 返回以 NULL 结尾的符号指针数组，这里顺序遍历并
 *          对每个符号调 `get_symbol_str()`；用一个计数判断是否一个都没命中，
 *          此时追加 `No matches found.`，保证文本框不会空白。
 *          返回的 `struct gstr` 按值传递（其 `s` 指向堆上缓冲），所有权交给调用方，
 *          由 `search_conf()` 在 `show_textbox()` 显示完后 `str_free()` 释放。
 *
 * @param[in] sym_arr 符号指针数组，可为 NULL（表示搜索本身没拿到结果）
 * @return 渲染好的动态字符串，调用方负责 `str_free()`
 */
static struct gstr get_relations_str(struct symbol **sym_arr)
{
    struct symbol *sym;
    struct gstr    res = str_new();
    int            i;

    for (i = 0; sym_arr && (sym = sym_arr[i]); i++) {
        get_symbol_str(&res, sym);
    }

    if (!i) {
        str_append(&res, _("No matches found.\n"));
    }

    return res;
}

static char filename[PATH_MAX + 1]; /**< 当前配置文件路径缓存：`main()` 用 `conf_get_configname()` 初始化，载入/保存备用配置后由 `set_config_filename()` 更新 */

/**
 * @brief 记住当前配置文件名，并同步刷新对话框底部的「工程 版本 Configuration」标题
 *
 * @details 两段输出各自 snprintf 到有界限长缓冲：
 *          - 底部标题格式为 `配置文件 - 工程名 v版本 Configuration`，工程名与版本
 *            优先取环境变量 `OPENCONF_PROJECT`/`OPENCONF_VERSION`，未设置时用
 *            `OPENCONF_PROJECT_DEFAULT`（`Sample Project`）与 `OPENCONF_VERSION_DEFAULT`
 *            （`1.0`），随后交 `set_dialog_backtitle()` 供每个 dialog 绘制；
 *          - 全局 `filename` 保存配置文件路径，作为 `conf_load()`/`conf_save()`
 *            输入框的初始文本，以及 `main()` 退出时 `conf_write()` 的目标。
 *
 * @param[in] config_filename 当前配置文件路径，来自 `conf_get_configname()`
 *                            或用户在"载入/保存备用配置"里输入的路径
 *
 * @note 两处截断判断（`size >= sizeof(buf)` 后再写末尾 NUL 终止符）是冗余的：
 *       C99 的 `snprintf` 本就以 `\0` 收尾，且被写的正是最后一个已有字节。
 *       属代码现状，本批仅登记不改。
 */
static void set_config_filename(const char *config_filename)
{
    static char menu_backtitle[PATH_MAX + 128];
    int         size;
    char       *name, *version;

    name = getenv(OPENCONF_PROJECT_ENVNAME);

    if (!name) {
        name = OPENCONF_PROJECT_DEFAULT;
    }

    version = getenv(OPENCONF_VERSION_ENVNAME);

    if (!version) {
        version = OPENCONF_VERSION_DEFAULT;
    }

    size = snprintf(menu_backtitle, sizeof(menu_backtitle), _("%s - %s v%s Configuration"), config_filename, name, version);

    if (size >= sizeof(menu_backtitle)) {
        menu_backtitle[sizeof(menu_backtitle) - 1] = '\0';
    }

    set_dialog_backtitle(menu_backtitle);

    size = snprintf(filename, sizeof(filename), "%s", config_filename);

    if (size >= sizeof(filename)) {
        filename[sizeof(filename) - 1] = '\0';
    }
}

/**
 * @brief 按符号名子串搜索配置符号，把命中结果的关系说明显示在文本框里
 *
 * @details 对应主菜单的 `/`（搜索）动作，是一个"输入 → 显示 → 可重输"的循环：
 *          1. `dialog_clear()` 后弹 10x75 输入框，初始文本为空；
 *          2. 返回值 0 表示确认，继续搜索；返回 1（Help）则先用 `search_help`
 *             讲清结果各字段（Prompt/Defined at/Depends on/Location/Selects/
 *             Selected by）的含义并 `goto again` 重新提问；其余（`KEY_ESC` 等）
 *             直接返回主菜单；
 *          3. 取全局 `dialog_input_result`，若以 `CONFIG_` 开头（`strncasecmp`
 *             不区分大小写）就跳过这 7 个字符，使输入 `CONFIG_FOO` 与 `FOO` 等价；
 *          4. `sym_re_search()` 在符号表里按正则/子串匹配（symbol.c），命中数组交给
 *             `get_relations_str()` 渲染，`free()` 掉数组本身，再
 *             `show_textbox()` 以自适应尺寸显示（`r`/`c` 传 0 表示按终端大小），
 *             最后 `str_free()` 释放文本缓冲并返回主菜单。
 *          搜索只读符号表与菜单树，不修改任何取值。
 */
static void search_conf(void)
{
    struct symbol **sym_arr;
    struct gstr     res;
    char           *dialog_input;
    int             dres;
again:
    dialog_clear();
    dres = dialog_inputbox(
        _("Search Configuration Parameter"),
        _("Enter (sub)string to search for "
          "(with or without \"CONFIG\")"),
        10, 75, "");

    switch (dres) {
        case 0:
            break;

        case 1:
            show_helptext(_("Search Configuration"), search_help);
            goto again;

        default:
            return;
    }

    /* strip CONFIG_ if necessary */
    dialog_input = dialog_input_result;

    if (strncasecmp(dialog_input_result, "CONFIG_", 7) == 0) {
        dialog_input += 7;
    }

    sym_arr = sym_re_search(dialog_input);
    res     = get_relations_str(sym_arr);
    free(sym_arr);
    show_textbox(_("Search Results"), str_get(&res), 0, 0);
    str_free(&res);
}

/**
 * @brief 深度优先把一个菜单子树渲染成 lxdialog 的 item 链表（菜单页的每一项及其动作标签）
 *
 * @details 入口先用 `menu_is_visible()` 过滤隐藏条目。随后按"有无符号 + 属性类型"
 *          分四类生成条目，`item_make()` 写标签/括号部分、`item_add_str()` 追加
 *          缩进后的标题文本，`item_set_tag()` 决定 `conf()` 如何响应，
 *          `item_set_data(menu)` 把菜单项挂回条目供回跳：
 *          - 无符号（`comment`/`menu` 容器）：`P_MENU` 记 `'m'`，文本为
 *            单菜单模式下 `-->`/`++>`（`menu->data` 非 0 表示已展开）加缩进标题，
 *            否则 `标题  --->`；`P_COMMENT` 记 `':'`，文本为 `*** 标题 ***`；
 *            其它带文本的记 `':'` 并以 `---` 前缀显示。仅当 `prop` 存在且
 *            `menu != current_menu` 时才如此处理，否则（递归根自身）设 `doint = 0`
 *            不额外缩进，直接下钻子节点。
 *          - choice 容器（`sym_is_choice()`）：先在本层可见子项里找出当前选中项
 *            `def_menu`；符号可改时按类型给方括号 `[*]`/`[ ]`（布尔）或
 *            尖括号三种形态（三态取 `*`/`M`/空格，即"打入/模块/排除"）并记 `'t'`，
 *            不可改时给三个空格占位、
 *            记 `'t'`（有选中项，仍可进子菜单）或 `':'`。取值为 `yes` 时把选中项
 *            标题以 ` (候选标题)  --->` 附在后面，并只对 `def_menu` 一层下钻
 *            （`indent` 临时 +2），不再遍历其余兄弟。
 *          - 普通符号：布尔用方括号 `[*]`/`[ ]`，不可改时用 `-*-`/`- -`；三态用
 *            尖括号三种形态（取 `*`/`M`/空格），被反向依赖强制成 `mod`
 *            （`sym->rev_dep.tri == mod`）时改用花括号 `{}`（表示"由别处选中"），
 *            不可改时仍用 `-*-`/`- -`；
 *            数值/字符串型先 `item_make("(%s)", 当前值)`，再按剩余宽度
 *            `indent - tmp + 4`（不小于 0）计算缩进，记 `'s'` 并直接下钻子节点。
 *            三种情形都在文本尾部按 `sym_has_value()`/`sym_is_changable()`
 *            追加 `(NEW)` 标记未取值的新符号。
 *          最后统一走 `conf_childs:`：`indent += doint` 后遍历 `menu->list` 递归，
 *          还原缩进。每生成一个可见条目 `child_count++`。
 *
 * @param[in] menu 待渲染的菜单项；渲染时借用其 `data` 字段记录单菜单模式的展开状态
 *
 * @note `child_count` 只在此累加、全文件没有清零点（`conf()` 的 `!child_count`
 *       因此只对进程内第一次调用有效）；`S_STRING`/`S_INT`/`S_HEX` 分支里
 *       `tmp` 先算 `2 + strlen(值)` 再被 `indent - tmp + 4` 直接覆盖，
 *       注释 `() = 2` 记录的常量实际未参与最终缩进。属代码现状，本批仅登记不改。
 */
static void build_conf(struct menu *menu)
{
    struct symbol   *sym;
    struct property *prop;
    struct menu     *child;
    int              type, tmp, doint = 2;
    tristate         val;
    char             ch;

    if (!menu_is_visible(menu)) {
        return;
    }

    sym  = menu->sym;
    prop = menu->prompt;

    if (!sym) {
        if (prop && menu != current_menu) {
            const char *prompt = menu_get_prompt(menu);

            switch (prop->type) {
                case P_MENU:
                    child_count++;
                    prompt = _(prompt);

                    if (single_menu_mode) {
                        item_make("%s%*c%s", menu->data ? "-->" : "++>", indent + 1, ' ', prompt);
                    } else {
                        item_make("   %*c%s  --->", indent + 1, ' ', prompt);
                    }

                    item_set_tag('m');
                    item_set_data(menu);

                    if (single_menu_mode && menu->data) {
                        goto conf_childs;
                    }

                    return;

                case P_COMMENT:
                    if (prompt) {
                        child_count++;
                        item_make("   %*c*** %s ***", indent + 1, ' ', _(prompt));
                        item_set_tag(':');
                        item_set_data(menu);
                    }

                    break;

                default:
                    if (prompt) {
                        child_count++;
                        item_make("---%*c%s", indent + 1, ' ', _(prompt));
                        item_set_tag(':');
                        item_set_data(menu);
                    }
            }
        } else {
            doint = 0;
        }

        goto conf_childs;
    }

    type = sym_get_type(sym);

    if (sym_is_choice(sym)) {
        struct symbol *def_sym  = sym_get_choice_value(sym);
        struct menu   *def_menu = NULL;

        child_count++;

        for (child = menu->list; child; child = child->next) {
            if (menu_is_visible(child) && child->sym == def_sym) {
                def_menu = child;
            }
        }

        val = sym_get_tristate_value(sym);

        if (sym_is_changable(sym)) {
            switch (type) {
                case S_BOOLEAN:
                    item_make("[%c]", val == no ? ' ' : '*');
                    break;

                case S_TRISTATE:
                    switch (val) {
                        case yes:
                            ch = '*';
                            break;

                        case mod:
                            ch = 'M';
                            break;

                        default:
                            ch = ' ';
                            break;
                    }

                    item_make("<%c>", ch);
                    break;
                default:
                    break;
            }

            item_set_tag('t');
            item_set_data(menu);
        } else {
            item_make("   ");
            item_set_tag(def_menu ? 't' : ':');
            item_set_data(menu);
        }

        item_add_str("%*c%s", indent + 1, ' ', _(menu_get_prompt(menu)));

        if (val == yes) {
            if (def_menu) {
                item_add_str(" (%s)", _(menu_get_prompt(def_menu)));
                item_add_str("  --->");

                if (def_menu->list) {
                    indent += 2;
                    build_conf(def_menu);
                    indent -= 2;
                }
            }

            return;
        }
    } else {
        if (menu == current_menu) {
            item_make("---%*c%s", indent + 1, ' ', _(menu_get_prompt(menu)));
            item_set_tag(':');
            item_set_data(menu);
            goto conf_childs;
        }

        child_count++;
        val = sym_get_tristate_value(sym);

        if (sym_is_choice_value(sym) && val == yes) {
            item_make("   ");
            item_set_tag(':');
            item_set_data(menu);
        } else {
            switch (type) {
                case S_BOOLEAN:
                    if (sym_is_changable(sym)) {
                        item_make("[%c]", val == no ? ' ' : '*');
                    } else {
                        item_make("-%c-", val == no ? ' ' : '*');
                    }

                    item_set_tag('t');
                    item_set_data(menu);
                    break;

                case S_TRISTATE:
                    switch (val) {
                        case yes:
                            ch = '*';
                            break;

                        case mod:
                            ch = 'M';
                            break;

                        default:
                            ch = ' ';
                            break;
                    }

                    if (sym_is_changable(sym)) {
                        if (sym->rev_dep.tri == mod) {
                            item_make("{%c}", ch);
                        } else {
                            item_make("<%c>", ch);
                        }
                    } else {
                        item_make("-%c-", ch);
                    }

                    item_set_tag('t');
                    item_set_data(menu);
                    break;

                default:
                    tmp = 2 + strlen(sym_get_string_value(sym)); /* () = 2 */
                    item_make("(%s)", sym_get_string_value(sym));
                    tmp = indent - tmp + 4;

                    if (tmp < 0) {
                        tmp = 0;
                    }

                    item_add_str("%*c%s%s", tmp, ' ', _(menu_get_prompt(menu)), (sym_has_value(sym) || !sym_is_changable(sym)) ? "" : _(" (NEW)"));
                    item_set_tag('s');
                    item_set_data(menu);
                    goto conf_childs;
            }
        }

        item_add_str("%*c%s%s", indent + 1, ' ', _(menu_get_prompt(menu)), (sym_has_value(sym) || !sym_is_changable(sym)) ? "" : _(" (NEW)"));

        if (menu->prompt->type == P_MENU) {
            item_add_str("  --->");
            return;
        }
    }

conf_childs:
    indent += doint;

    for (child = menu->list; child; child = child->next) {
        build_conf(child);
    }

    indent -= doint;
}

/**
 * @brief 一个菜单页的交互主循环：渲染条目、取用户动作并派发给各子流程
 *
 * @details 每轮先 `item_reset()` 清空条目链、把 `current_menu` 置为本层，再
 *          `build_conf(menu)` 重建可见条目（`menu_finalize()` 的可见性结果
 *          在这里被重新求值，所以一次按键引发的依赖变化会在下一轮立刻反映）。
 *          菜单为空（`!child_count`）就退出本层。根菜单额外追加两个不带符号的
 *          条目：`'L'` 载入备用配置、`'S'` 保存备用配置。
 *          `dialog_menu()` 的返回值即动作码：1（Exit 按钮）、`KEY_ESC` 或
 *          `-ERRDISPLAYTOOSMALL` 退出本层；0 表示确认当前高亮条目，按其标签分派——
 *          `'m'` 在单菜单模式下翻转 `menu->data`（就地展开/折叠），否则递归
 *          `conf(submenu)`；`'t'` 是 choice 且已取 `yes` 时进 `conf_choice()`，
 *          标题为 `P_MENU` 时进 `conf()`；`'s'` 进 `conf_string()`；
 *          `'L'`/`'S'` 分别进 `conf_load()`/`conf_save()`。
 *          2（Help）时按条目是否有符号显示 `show_help()` 或 `mconf_readme`；
 *          3 置 `yes`（失败再尝试 `mod`，若最终落到 `mod` 就用 `setmod_text`
 *          说明"依赖被配成模块，故本项也按模块构建"）；4 置 `no`；5 置 `mod`；
 *          6（空格）在 `'t'` 标签上循环三态、在 `'m'` 标签上进入子菜单；
 *          7 触发 `search_conf()`。`active_menu` 与 `s_scroll` 回传给
 *          `dialog_menu()`，用于跨轮保持高亮行与滚动位置。
 *
 * @param[in] menu 本层菜单，递归入口为 `&rootmenu`
 *
 * @note `'t'` 分支读 `submenu->prompt->type` 未判空；动作码 3/4/5/6 假定
 *       `item_data()` 一定带符号，依赖 `item_is_tag('t')` 兜住。
 *       属代码现状，本批仅登记不改。
 */
static void conf(struct menu *menu)
{
    struct menu   *submenu;
    const char    *prompt = menu_get_prompt(menu);
    struct symbol *sym;
    struct menu   *active_menu = NULL;
    int            res;
    int            s_scroll = 0;

    for (;;) {
        item_reset();
        current_menu = menu;
        build_conf(menu);

        if (!child_count) {
            break;
        }

        if (menu == &rootmenu) {
            item_make("--- ");
            item_set_tag(':');
            item_make(_("    Load an Alternate Configuration File"));
            item_set_tag('L');
            item_make(_("    Save an Alternate Configuration File"));
            item_set_tag('S');
        }

        dialog_clear();
        res = dialog_menu(prompt ? _(prompt) : _("Main Menu"), _(menu_instructions), active_menu, &s_scroll);

        if (res == 1 || res == KEY_ESC || res == -ERRDISPLAYTOOSMALL) {
            break;
        }

        if (!item_activate_selected()) {
            continue;
        }

        if (!item_tag()) {
            continue;
        }

        submenu     = item_data();
        active_menu = item_data();

        if (submenu) {
            sym = submenu->sym;
        } else {
            sym = NULL;
        }

        switch (res) {
            case 0:
                switch (item_tag()) {
                    case 'm':
                        if (single_menu_mode) {
                            submenu->data = (void *)(long)!submenu->data;
                        } else {
                            conf(submenu);
                        }

                        break;

                    case 't':
                        if (sym_is_choice(sym) && sym_get_tristate_value(sym) == yes) {
                            conf_choice(submenu);
                        } else if (submenu->prompt->type == P_MENU) {
                            conf(submenu);
                        }

                        break;

                    case 's':
                        conf_string(submenu);
                        break;

                    case 'L':
                        conf_load();
                        break;

                    case 'S':
                        conf_save();
                        break;
                    default:
                        break;
                }

                break;

            case 2:
                if (sym) {
                    show_help(submenu);
                } else {
                    show_helptext(_("README"), _(mconf_readme));
                }

                break;

            case 3:
                if (item_is_tag('t')) {
                    if (sym_set_tristate_value(sym, yes)) {
                        break;
                    }

                    if (sym_set_tristate_value(sym, mod)) {
                        show_textbox(NULL, setmod_text, 6, 74);
                    }
                }

                break;

            case 4:
                if (item_is_tag('t')) {
                    sym_set_tristate_value(sym, no);
                }

                break;

            case 5:
                if (item_is_tag('t')) {
                    sym_set_tristate_value(sym, mod);
                }

                break;

            case 6:
                if (item_is_tag('t')) {
                    sym_toggle_tristate_value(sym);
                } else if (item_is_tag('m')) {
                    conf(submenu);
                }

                break;

            case 7:
                search_conf();
                break;
            default:
                break;
        }
    }
}

/**
 * @brief 在可滚动的文本框里显示一段内存中的文本
 *
 * @details 先 `dialog_clear()` 清屏，再把 `text` 交 `dialog_textbox()` 绘制
 *          （该参数在 dialog.h 里名为 `file`，但实现按内存缓冲区处理，
 *          不打开文件）。`r`/`c` 为期望的高/宽，传 0 表示按终端尺寸自适应；
 *          尺寸不足（高或宽小于 8 行/列）时 `dialog_textbox()` 返回
 *          `-ERRDISPLAYTOOSMALL`，本函数忽略返回值直接返回，调用方无感知。
 *          文本所有权仍在调用方：`search_conf()` 显示后才 `str_free()`。
 *
 * @param[in] title 对话框标题，可为 NULL（错误提示一类的短文本）
 * @param[in] text  待显示的文本，需以 `\0` 结尾并在调用期间保持有效
 * @param[in] r     对话框高度（行数），0 表示自适应
 * @param[in] c     对话框宽度（列数），0 表示自适应
 */
static void show_textbox(const char *title, const char *text, int r, int c)
{
    dialog_clear();
    dialog_textbox(title, text, r, c);
}

/**
 * @brief 以自适应尺寸显示一段帮助/说明文本
 *
 * @details 固定是 `show_textbox(title, text, 0, 0)` 的简写，供 README、搜索说明、
 *          载入/保存配置的说明等长文本使用：宽高传 0 让 lxdialog 按当前终端
 *          行数列数取满屏。
 *
 * @param[in] title 文本框标题
 * @param[in] text  已翻译或未翻译的静态/动态文本，调用期间须有效
 */
static void show_helptext(const char *title, const char *text)
{
    show_textbox(title, text, 0, 0);
}

/**
 * @brief 组装并显示一个菜单项的帮助页：`---help---` 正文加上符号关系清单
 *
 * @details 文本按三段拼装进动态字符串 `help`：
 *          1. 本条目自带 help（`menu_has_help()`）时，符号有名就先以
 *             "符号名:" 起头，再追加 `_()` 翻译过的 `menu_get_help()` 正文与换行；
 *          2. 否则若父菜单有 help，就继承父菜单的帮助文本——这是给 choice 候选
 *             一类"帮助写在上一层"的条目兜底；
 *          3. 都没有时用静态 `nohelp_text` 提示该项无帮助。
 *          结尾固定调 `get_symbol_str()` 附上符号关系（当前值、各 prompt 的
 *          Defined at/Depends on/Location、Selects、Selected by），标题取条目自身的
 *          prompt，最后 `str_free()` 释放缓冲。
 *
 * @param[in] menu 要显示帮助的菜单项，其 `sym` 必须存在（由 `conf()` 的 Help 分支保证）
 *
 * @note 继承父帮助那一路径直接解引用 `sym->prop->menu->parent`：`sym` 为
 *       `NULL`（无符号条目）、符号属性链为空（`sym->prop` 为 `NULL`）或
 *       `prop->menu` 异常时都会崩溃，且 `menu_has_help()` 的判据与本路径的
 *       假定并不等价。属代码现状，本批仅登记不改。
 */
static void show_help(struct menu *menu)
{
    struct gstr    help = str_new();
    struct symbol *sym  = menu->sym;

    if (menu_has_help(menu)) {
        if (sym->name) {
            str_printf(&help, "%s:\n\n", sym->name);
        }

        str_append(&help, _(menu_get_help(menu)));
        str_append(&help, "\n");
    } else if (menu_has_help(sym->prop->menu->parent)) {
        str_append(&help, _(menu_get_help(sym->prop->menu->parent)));
        str_append(&help, "\n");
    } else {
        str_append(&help, nohelp_text);
    }

    get_symbol_str(&help, sym);
    show_helptext(_(menu_get_prompt(menu)), str_get(&help));
    str_free(&help);
}

/**
 * @brief choice 容器的单选列表（radiolist）交互，把一个候选设为 `yes`
 *
 * @details 每轮先 `item_reset()` 并设 `current_menu`，再遍历 `menu->list`：
 *          用 `menu_is_visible()` 过滤隐藏候选（依赖不满足的候选直接不出现）；
 *          条目文本取候选的 prompt（无 prompt 时 `menu_get_prompt()` 退回报符号名），
 *          `item_set_data(child)` 挂回菜单项；`item_set_selected(1)` 把光标停在
 *          本地 `active`（进入时的选中项）上，而 `item_set_tag('X')` 标给
 *          "当前求值后的选中项"——checklist 控件用 `'X'` 标签定位初始高亮行，
 *          所以每次重画都跟最新的 `sym_get_choice_value()` 走。
 *          `dialog_checklist()` 的返回值 0 表示确认：把高亮候选
 *          `sym_set_tristate_value(child->sym, yes)`，从而在符号层完成"选点"
 *          （choice 求值会把它余候选降为 `no`），随后返回主菜单；
 *          1（Help）在有高亮项时显示该候选的帮助并把 `active` 移到它，否则显示
 *          choice 自身的帮助；`KEY_ESC` 与 `-ERRDISPLAYTOOSMALL` 直接返回不改值。
 *
 * @param[in] menu choice 容器对应的菜单项（`sym_is_choice(menu->sym)` 为真）
 *
 * @note `prompt` 已套过 `_()`，传给 `dialog_checklist()` 时又套一次 `_()`，
 *       对 gettext 而言是对已翻译串再查一次表；空列表（全部候选不可见）时
 *       对话框只剩按钮。属代码现状，本批仅登记不改。
 */
static void conf_choice(struct menu *menu)
{
    const char    *prompt = _(menu_get_prompt(menu));
    struct menu   *child;
    struct symbol *active;

    active = sym_get_choice_value(menu->sym);

    for (;;) {
        int res;
        int selected;
        item_reset();

        current_menu = menu;

        for (child = menu->list; child; child = child->next) {
            if (!menu_is_visible(child)) {
                continue;
            }

            item_make("%s", _(menu_get_prompt(child)));
            item_set_data(child);

            if (child->sym == active) {
                item_set_selected(1);
            }

            if (child->sym == sym_get_choice_value(menu->sym)) {
                item_set_tag('X');
            }
        }

        dialog_clear();
        res      = dialog_checklist(prompt ? _(prompt) : _("Main Menu"), _(radiolist_instructions), 15, 70, 6);
        selected = item_activate_selected();

        switch (res) {
            case 0:
                if (selected) {
                    child = item_data();
                    sym_set_tristate_value(child->sym, yes);
                }

                return;

            case 1:
                if (selected) {
                    child = item_data();
                    show_help(child);
                    active = child->sym;
                } else {
                    show_help(menu);
                }

                break;

            case KEY_ESC:
                return;

            case -ERRDISPLAYTOOSMALL:
                return;
            default:
                break;
        }
    }
}

/**
 * @brief 字符串/整型/十六进制符号的单行输入框交互，直到写入成功或被取消
 *
 * @details 每轮按 `sym_get_type(menu->sym)` 选提示语：`S_INT`/`S_HEX`/`S_STRING`
 *          分别用 `inputbox_instructions_int`/`_hex`/`_string`（都提醒用 `TAB`
 *          在输入框与按钮间切换，整型不接受小数、十六进制可不写 `0x` 前缀），
 *          其它类型说明流程走错分支、给出 `Internal mconf error!`。
 *          `dialog_inputbox()` 的初始文本取 `sym_get_string_value()`，故直接回车
 *          即沿用旧值；确认后由 `sym_set_string_value()` 做类型/`range` 校验：
 *          成功立即返回（符号求值会连带刷新依赖它的条目），失败就在 5x43 的
 *          文本框里提示 `You have made an invalid entry.` 并重新提问；
 *          Help 走 `show_help()`，`KEY_ESC` 放弃修改直接返回。
 *
 * @param[in] menu 关联了数值/字符串符号的菜单项（`conf()` 里标签为 `'s'` 的条目）
 */
static void conf_string(struct menu *menu)
{
    const char *prompt = menu_get_prompt(menu);

    for (;;) {
        int         res;
        const char *heading;

        switch (sym_get_type(menu->sym)) {
            case S_INT:
                heading = _(inputbox_instructions_int);
                break;

            case S_HEX:
                heading = _(inputbox_instructions_hex);
                break;

            case S_STRING:
                heading = _(inputbox_instructions_string);
                break;

            default:
                heading = _("Internal mconf error!");
        }

        dialog_clear();
        res = dialog_inputbox(prompt ? _(prompt) : _("Main Menu"), heading, 10, 75, sym_get_string_value(menu->sym));

        switch (res) {
            case 0:
                if (sym_set_string_value(menu->sym, dialog_input_result)) {
                    return;
                }

                show_textbox(NULL, _("You have made an invalid entry."), 5, 43);
                break;

            case 1:
                show_help(menu);
                break;

            case KEY_ESC:
                return;
            default:
                break;
        }
    }
}

/**
 * @brief 从用户指定的路径载入备用配置文件并覆盖内存中的符号值
 *
 * @details 主菜单根层的 `'L'` 条目触发。每轮用全局 `filename` 作初始文本弹
 *          11x55 输入框（因此直接回车就是重新读当前配置文件，可用来丢弃本次
 *          会话改动、回到 `.config` 已保存的状态，见 `load_config_help`）；
 *          确认后按 `dialog_input_result` 调 `conf_read()`。输入为空串时视为放弃，
 *          返回主菜单且不改任何值；`conf_read()` 返回 0（成功）时先
 *          `set_config_filename()` 把后续保存目标与窗底标题都改成新文件，
 *          再 `sym_set_change_count(1)` 强制置起全局变更计数，使
 *          `conf_get_changed()` 为真——构建脚本据此认定配置已变、需要重新
 *          `silentoldconfig`；读取失败则在 5x38 文本框提示 `File does not exist!`
 *          并重新提问。Help 显示 `load_config_help`，`KEY_ESC` 放弃返回。
 *          载入后 `conf()` 下一轮重画菜单，新配置带来的可见性/取值变化立刻生效。
 *
 * @note 这里调用的是 `sym_set_change_count(1)`（置成绝对值 1）而非
 *       `sym_add_change_count()`，若上层已累加过更大的计数会被压小。
 *       属代码现状，本批仅登记不改。
 */
static void conf_load(void)
{

    for (;;) {
        int res;
        dialog_clear();
        res = dialog_inputbox(NULL, load_config_text, 11, 55, filename);

        switch (res) {
            case 0:
                if (!dialog_input_result[0]) {
                    return;
                }

                if (!conf_read(dialog_input_result)) {
                    set_config_filename(dialog_input_result);
                    sym_set_change_count(1);
                    return;
                }

                show_textbox(NULL, _("File does not exist!"), 5, 38);
                break;

            case 1:
                show_helptext(_("Load Alternate Configuration"), load_config_help);
                break;

            case KEY_ESC:
                return;
            default:
                break;
        }
    }
}

/**
 * @brief 把当前配置另存到用户指定的备用文件，并把保存目标切到该文件
 *
 * @details 主菜单根层的 `'S'` 条目触发。每轮以全局 `filename` 为初始文本弹
 *          11x55 输入框，确认后按 `dialog_input_result` 调 `conf_write()`
 *          写出与 `.config` 同格式的符号清单。输入为空串时视为放弃，返回主菜单
 *          不写文件；`conf_write()` 返回 0（成功）时 `set_config_filename()`
 *          把窗底标题与全局 `filename` 都更新为新路径，于是 `main()` 退出时
 *          询问的"是否保存新配置"也会写到同一文件，随后返回主菜单；写入失败
 *          则在 5x60 文本框提示"无法创建文件，多半是目标目录不存在"并重新提问。
 *          Help 显示 `save_config_help`，`KEY_ESC` 放弃返回。
 *          与 `conf_load()` 相对：本函数只写文件，不改内存中符号值，也不动变更计数。
 *
 * @note 成功路径没有 `sym_set_change_count()`/`sym_add_change_count()`，
 *       因此"已保存到备用文件"这件事不会反馈给构建脚本，退出时仍可能再次询问保存。
 *       属代码现状，本批仅登记不改。
 */
static void conf_save(void)
{
    for (;;) {
        int res;
        dialog_clear();
        res = dialog_inputbox(NULL, save_config_text, 11, 55, filename);

        switch (res) {
            case 0:
                if (!dialog_input_result[0]) {
                    return;
                }

                if (!conf_write(dialog_input_result)) {
                    set_config_filename(dialog_input_result);
                    return;
                }

                show_textbox(NULL, _("Can't create file!  Probably a nonexistent directory."), 5, 60);
                break;

            case 1:
                show_helptext(_("Save Alternate Configuration"), save_config_help);
                break;

            case KEY_ESC:
                return;
            default:
                break;
        }
    }
}

/**
 * @brief `make menuconfig` 的入口：解析语法、进入 lxdialog 交互、按答复写回配置并生成 autoconf
 *
 * @details 顺序为：
 *          1. `setlocale(LC_ALL, "")` 加 `bindtextdomain`/`textdomain`，消息域取
 *             `OPENCONF_PACKAGE`（`openconf`）、目录取 `OPENCONF_LOCALEDIR`，
 *             之后静态文本都在显示处套 `_()`；
 *          2. `conf_parse(av[1])` 读语法文件（顶层 Makefile 传入 `OPENCONF_INPUT`，
 *             默认 `openconf.cfg`），内部完成符号表初始化、菜单树装配与
 *             `menu_finalize()` 收口，语法错误直接 `exit(1)`；
 *             `conf_read(NULL)` 再按 `OPENCONF_CONFIG`（默认 `.config`）回填用户值，
 *             文件不存在时全部符号按 NEW 走默认值；
 *          3. `OPENCONF_MENUCONFIG_MODE` 环境变量值为 `single_menu`（不区分大小写）时
 *             置 `single_menu_mode`，菜单条目改用 `-->`/`++>` 就地展开折叠；
 *          4. `getyx()` 保存光标位置后 `init_dialog(NULL)` 起 curses（配色由
 *             `OPENCONF_MENUCONFIG_COLOR` 在 lxdialog 内部读取），终端小于
 *             19 行 80 列时打印错误并返回 1；
 *          5. `set_config_filename(conf_get_configname())` 定下窗底标题与保存路径，
 *             然后 `conf(&rootmenu)` 进入主菜单；
 *          6. 主菜单退出后 `do/while` 判断：`conf_get_changed()` 为真时用
 *             `dialog_yesno()` 询问"是否保存新配置"，答复 `KEY_ESC` 表示
 *             "重新编辑"，于是回到第 5 步再次 `conf(&rootmenu)`；未改动则
 *             `res = -1` 跳过询问；
 *          7. `end_dialog(saved_x, saved_y)` 归还光标，再按 `res` 收尾：
 *             0（Yes）先 `conf_write(filename)` 写 `.config`，失败打印错误并返回 1、
 *             成功则继续走下面的结束提示；-1（未改动/No 之外）打印
 *             `*** End of configuration. *** Execute 'make' to build...`；
 *             其它（No）打印"改动未保存"。
 *          最后无论哪条路径都 `return conf_write_autoconf()`，把自动值写进
 *          `tmp/openconf.conf`（`OPENCONF_AUTOCONFIG`）供后续 `silentoldconfig`
 *          与 `openconf.h` 生成使用，其返回值即进程退出码。
 *
 * @param[in] ac 命令行参数个数，本实现未使用
 * @param[in] av 参数数组，仅 `av[1]`（语法文件路径）被使用，其余参数被忽略
 * @return `conf_write_autoconf()` 的结果；显示尺寸不足或配置文件写入失败返回 1
 *
 * @note 未检查 `ac` 就取 `av[1]`：直接 `./mconf` 无参调用时 `av[1]` 为 `NULL`，
 *       一路传到 `zconf_fopen()` 的 `fopen(NULL, "r")` 属未定义行为。
 *       `getyx(stdscr, ...)` 出现在 `init_dialog()` 之前，此时 curses 尚未
 *       `initscr()`，读到的是未初始化屏幕的游标；`case 0` 保存成功后无 `break`
 *       隐式贯穿到 `case -1` 打印结束信息（依赖该行为但语法上未显式声明）。
 *       两处 `fprintf(stderr, N_(...))` 用了 `N_()`，提示文本不会被翻译。
 *       属代码现状，本批仅登记不改。
 */
int main(int ac, char **av)
{
    int   saved_x, saved_y;
    char *mode;
    int   res;

    setlocale(LC_ALL, "");
    bindtextdomain(OPENCONF_PACKAGE, OPENCONF_LOCALEDIR);
    textdomain(OPENCONF_PACKAGE);

    conf_parse(av[1]);
    conf_read(NULL);

    mode = getenv(OPENCONF_MENUCONFIG_MODE_ENVNAME);

    if (mode) {
        if (!strcasecmp(mode, "single_menu")) {
            single_menu_mode = 1;
        }
    }

    getyx(stdscr, saved_y, saved_x);

    if (init_dialog(NULL)) {
        fprintf(stderr, N_("Your display is too small to run Menuconfig!\n"));
        fprintf(stderr, N_("It must be at least 19 lines by 80 columns.\n"));
        return 1;
    }

    set_config_filename(conf_get_configname());

    do {
        conf(&rootmenu);
        dialog_clear();

        if (conf_get_changed()) {
            res = dialog_yesno(
                NULL,
                _("Do you wish to save your "
                  "new configuration?\n"
                  "<ESC><ESC> to continue."),
                6, 60);
        } else {
            res = -1;
        }
    } while (res == KEY_ESC);

    end_dialog(saved_x, saved_y);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (res) {
        case 0:
            if (conf_write(filename)) {
                fprintf(
                    stderr, _("\n\n"
                              "Error during writing of the configuration.\n"
                              "Your configuration changes were NOT saved."
                              "\n\n"));
                return 1;
            }

        case -1:
            printf(_("\n\n"
                     "*** End of configuration.\n"
                     "*** Execute 'make' to build or try 'make help'."
                     "\n\n"));
            break;

        default:
            fprintf(
                stderr, _("\n\n"
                          "Your configuration changes were NOT saved."
                          "\n\n"));
    }

    return conf_write_autoconf();
}
