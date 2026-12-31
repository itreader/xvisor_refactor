/**
 * @file tools/openconf/lxdialog/dialog.h
 * @brief 中文简要说明
 */
/*
 *  dialog.h -- common declarations for all dialog modules
 *  AUTHOR: Savio Lam (lam836@cs.cuhk.hk)
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License
 *  as published by the Free Software Foundation; either version 2
 *  of the License, or (at your option) any later version.
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

/**
 * @file dialog.h
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief lxdialog 对话框库的公共声明：配色表、条目链表与全部对话框接口。
 *
 * @details 本头文件被 `tools/openconf/lxdialog` 下的 `util.c`、`menubox.c`、
 * `checklist.c`、`textbox.c`、`inputbox.c`、`yesno.c` 共同包含，也由
 * `mconf.c` 包含，是文本配置界面的唯一对外契约。内容分四块：
 *  - 构建期适配：`CURSES_LOC` 由 Makefile 以 `-DCURSES_LOC="<curses.h>"`
 *    之类形式传入，因此这里写的是 `#include CURSES_LOC` 而非固定头名；
 *    `OPENCONF_NO_NLS` 时把 `gettext()` 退化成恒等宏；`OLD_NCURSES` 用于兼容
 *    ncurses 1.9.9e 的前/背景色编码方式（该版本把两者按位或而非分别掩码）；
 *  - 配色模型：`struct dialog_color` 保存一个界面元素所需的 curses 属性与
 *    前景/背景/是否高亮三个整数，`struct dialog_info` 按屏幕、对话框、边框、
 *    按钮、输入框、搜索框、菜单项、标签、快捷键、勾选框、滚动箭头等归类，
 *    运行期通过全局对象 `dlg` 供所有绘制函数读取；
 *  - 条目链表：`struct dialog_item` 是一个可选项（显示文本、单字符标签、
 *    任意 `data` 指针、是否被选中），`struct dialog_list` 把它串成单向链表，
 *    配合 `item_*()` 一组函数构成 `dialog_menu()` 与 `dialog_checklist()`
 *    共享的数据源；
 *  - 接口清单：初始化/结束（`init_dialog()`、`end_dialog()`）、绘制原语
 *    （`draw_box()`、`draw_shadow()`、`print_autowrap()` 等）与六种对话框
 *    （yesno、msgbox、textbox、menu、checklist、inputbox）。
 *
 * 调用约定上，所有 `dialog_*()` 都以“标题 + 提示文本 + 高度 + 宽度”开头，
 * 尺寸传 0 表示按屏幕自适应；返回值 either 是按键码、按钮序号，或用于
 * 表示“窗口放不下”的 `ERRDISPLAYTOOSMALL`。
 *
 * @note 本文件没有包含保护宏，重复包含会重复定义 `struct` 与宏；
 *    上游如此，各编译单元只包含一次。属代码现状，本批仅登记不改。
 * @note `dialog_input_result[]` 在本文件前部与接口清单里各声明一次，
 *    后者是上游遗留的重复声明。属代码现状，本批仅登记不改。
 */

#include <ctype.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef OPENCONF_NO_NLS
#include <libintl.h>
#else
#define gettext(Msgid) ((const char *)(Msgid))
#endif

#ifdef __sun__
#define CURS_MACROS
#endif
#include CURSES_LOC

/**
 * @name 旧版 ncurses 兼容开关
 *
 * 注释所述：ncurses 1.9.9e 把前景色与背景色按位或在一起，无法分别掩码，
 * 因此该版本下必须屏蔽 `wbkgdset()`。
 *  @{
 */
/*
 * Colors in ncurses 1.9.9e do not work properly since foreground and
 * background colors are OR'd rather than separately masked.  This version
 * of dialog was hacked to work with ncurses 1.9.9e, making it incompatible
 * with standard curses.  The simplest fix (to make this work with standard
 * curses) uses the wbkgdset() function, not used in the original hack.
 * Turn it off if we're building with 1.9.9e, since it just confuses things.
 */
#if defined(NCURSES_VERSION) && defined(_NEED_WRAP) && !defined(GCC_PRINTFLIKE)
#define OLD_NCURSES 1
#undef wbkgdset
#define wbkgdset(w, p) /*nothing */
#else
#define OLD_NCURSES 0 /**< 标准 curses 环境，`wbkgdset()` 可用 */
#endif
/**@}*/

/**
 * @name 追踪与通用工具宏
 *  @{
 */
#define TR(params) _tracef params /**< 仅在 ncurses 调试构建下输出追踪信息，正式构建中由库丢弃 */

#define KEY_ESC    27             /**< 转义键码，用于把“取消”操作与真实按键区分开 */
#define TAB        9              /**< 制表符键码，在对话框里用于在控件间切换焦点 */
#define MAX_LEN    2048           /**< 单行文本处理的最大长度 */
#define BUF_SIZE   (10 * 1024)    /**< 文本框/搜索框使用的读取缓冲区大小 */
#define MIN(x, y)  (x < y ? x : y) /**< 取较小值；实参会被展开两次，带副作用时不安全 */
#define MAX(x, y)  (x > y ? x : y) /**< 取较大值；同样存在实参重复展开问题 */
/**@}*/

/**
 * @name 线字符兜底定义
 *
 * curses 若无 ACS 线字符（例如终端能力表缺失或用了简化库），
 * 就退回用 ASCII 字符画边框，各对话框的绘制代码不必再判分支。
 *  @{
 */
#ifndef ACS_ULCORNER
#define ACS_ULCORNER '+' /**< 左上角；无 ACS 时用加号 */
#endif
#ifndef ACS_LLCORNER
#define ACS_LLCORNER '+'          /**< 左下角；无 ACS 时用加号 */
#endif
#ifndef ACS_URCORNER
#define ACS_URCORNER '+'          /**< 右上角；无 ACS 时用加号 */
#endif
#ifndef ACS_LRCORNER
#define ACS_LRCORNER '+'          /**< 右下角；无 ACS 时用加号 */
#endif
#ifndef ACS_HLINE
#define ACS_HLINE '-'             /**< 水平线；无 ACS 时用减号 */
#endif
#ifndef ACS_VLINE
#define ACS_VLINE '|'             /**< 垂直线；无 ACS 时用竖线 */
#endif
#ifndef ACS_LTEE
#define ACS_LTEE '+'              /**< 左向 T 形连接；无 ACS 时用加号 */
#endif
#ifndef ACS_RTEE
#define ACS_RTEE '+'              /**< 右向 T 形连接；无 ACS 时用加号 */
#endif
#ifndef ACS_UARROW
#define ACS_UARROW '^'            /**< 向上箭头；无 ACS 时用脱字符 */
#endif
#ifndef ACS_DARROW
#define ACS_DARROW 'v'            /**< 向下箭头；无 ACS 时用小写 v */
#endif
/**@}*/

/**
 * @name 对话框返回码与鼠标键基址
 *  @{
 */
/* error return codes */
#define ERRDISPLAYTOOSMALL (KEY_MAX + 1) /**< 伪键码：请求的对话框尺寸放不下提示文本 */
/**@}*/

/*
 *   Color definitions
 */
/**
 * @brief 单个界面元素的颜色描述：一个 curses 属性加前景色、背景色与是否高亮。
 *
 * @details `atr` 由 `COLOR_PAIR()` 或加粗等属性组合而成，`fg`/`bg` 是
 * `init_pair()` 用到的颜色号，`hl` 决定绘制时是否再叠加 `A_BOLD`。
 * 所有元素的颜色都作为 `struct dialog_info` 的成员集中存放。
 */
struct dialog_color {
    chtype atr; /**< 颜色对与属性组合，直接用于 `wattrset()` */
    int    fg;  /**< 前景色号 */
    int    bg;  /**< 背景色号 */
    int    hl;  /**< 是否以高亮（加粗）方式绘制该元素 */
};

/**
 * @brief 整个对话框库的配色表，逐项覆盖屏幕上所有可着色的元素。
 *
 * @details 全局唯一实例 `dlg` 在 `init_dialog()` 里按 `OPENCONF_MENUCONFIG_COLOR`
 * 选中的方案填充（默认方案由 `util.c` 的颜色表给出），之后所有绘制函数只读它。
 * 命名规律：`xxx` 是常规态、`xxx_selected` 是当前项、`xxx_key` 是快捷键字符、
 * `xxx_border` 是配套边框。
 */
struct dialog_info {
    const char         *backtitle; /**< 屏幕顶部的环境标题文本，可为空 */
    struct dialog_color screen;              /**< 整个屏幕底色 */
    struct dialog_color shadow;              /**< 对话框右下阴影 */
    struct dialog_color dialog;              /**< 对话框正文区域 */
    struct dialog_color title;               /**< 对话框标题行 */
    struct dialog_color border;              /**< 对话框边框线 */
    struct dialog_color button_active;       /**< 当前选中按钮的底色 */
    struct dialog_color button_inactive;     /**< 未选中按钮的底色 */
    struct dialog_color button_key_active;   /**< 选中按钮上的快捷键字符 */
    struct dialog_color button_key_inactive; /**< 未选中按钮上的快捷键字符 */
    struct dialog_color button_label_active; /**< 选中按钮的标签文字 */
    struct dialog_color button_label_inactive; /**< 未选中按钮的标签文字 */
    struct dialog_color inputbox;            /**< 输入框文本区 */
    struct dialog_color inputbox_border;     /**< 输入框边框 */
    struct dialog_color searchbox;           /**< 搜索框文本区 */
    struct dialog_color searchbox_title;     /**< 搜索框标题行 */
    struct dialog_color searchbox_border;    /**< 搜索框边框 */
    struct dialog_color position_indicator;  /**< 文本框右侧的位置指示条 */
    struct dialog_color menubox;             /**< 菜单项文本区 */
    struct dialog_color menubox_border;      /**< 菜单框边框 */
    struct dialog_color item;                /**< 普通菜单条目 */
    struct dialog_color item_selected;       /**< 当前高亮的菜单条目 */
    struct dialog_color tag;                 /**< 勾选框/条目的标签字符（常规态） */
    struct dialog_color tag_selected;        /**< 当前条目上的标签字符 */
    struct dialog_color tag_key;             /**< 条目标签的快捷键字符（常规态） */
    struct dialog_color tag_key_selected;    /**< 当前条目的快捷键字符 */
    struct dialog_color check;               /**< 勾选状态标记（`*` 或空格） */
    struct dialog_color check_selected;      /**< 当前条目的勾选标记 */
    struct dialog_color uarrow;              /**< 上滚箭头 */
    struct dialog_color darrow;              /**< 下滚箭头 */
};

/**
 * @name 全局共享状态
 *  @{
 */
/*
 * Global variables
 */
extern struct dialog_info dlg; /**< 配色表实例，定义在 `util.c`，由 `init_dialog()` 填充 */
extern char               dialog_input_result[]; /**< `dialog_inputbox()` 的结果缓冲区，定义在 `inputbox.c` */
/**@}*/

/*
 * Function prototypes
 */

/* item list as used by checklist and menubox */
/** @brief 清空条目链表并把游标复位（实现见 `util.c`）。 */
void  item_reset(void);
/**
 * @brief 新建一个条目，用 `vsnprintf()` 写入格式化显示串，并接在当前节点之后（实现见 `util.c`）。
 * @note `malloc()` 结果未判空即写入；显示串超过 `MAXITEMSTR` 时静默截断。
 *    属代码现状，本批仅登记不改。
 */
void  item_make(const char *fmt, ...);
/** @brief 把格式化文本追加到当前条目的显示串后面（实现见 `util.c`）。 */
void  item_add_str(const char *fmt, ...);
/** @brief 给当前条目打上一个单字符标签，用于快捷键匹配（实现见 `util.c`）。 */
void  item_set_tag(char tag);
/** @brief 把任意指针挂到当前条目上，供 `dialog_menu()` 回传给调用方（实现见 `util.c`）。 */
void  item_set_data(void *p);
/** @brief 设置当前条目的选中标志（实现见 `util.c`）。 */
void  item_set_selected(int val);
/** @brief 把游标移到链表中首个被选中的条目，返回是否找到（实现见 `util.c`）。 */
int   item_activate_selected(void);
/** @brief 取回当前条目挂载的数据指针（实现见 `util.c`）。 */
void *item_data(void);
/** @brief 取回当前条目的标签字符（实现见 `util.c`）。 */
char  item_tag(void);

/* item list manipulation for lxdialog use */
#define MAXITEMSTR 200 /**< 单个条目显示文本的最大长度，超出部分由 `item_make()` 截断 */

/**
 * @brief 对话框里的一个可选项。
 *
 * @details `str` 是显示文本（`item_make()`/`item_add_str()` 以 `snprintf`/`strcat`
 * 方式填充，超过 `MAXITEMSTR` 会被丢弃）；`tag` 用于快捷键与 `item_is_tag()` 匹配；
 * `data` 是调用方自定义指针，`dialog_menu()` 用它把被选中项映射回宿主数据结构；
 * `selected` 由 `dialog_*()` 在用户确认后写 1。
 */
struct dialog_item {
    char  str[MAXITEMSTR]; /**< 显示文本 */
    char  tag;             /**< 单字符标签，用于快捷键匹配 */
    void *data;            /**< 指向宿主数据，`menubox` 与 `checklist` 使用 */
    int   selected;        /**< 非 0 表示该条目被选中 */
};

/* list of lialog_items */
/**
 * @brief 条目链表节点：内嵌一个 `dialog_item` 并指向下一个节点。
 *
 * @details 链表以 `item_head` 为头、`item_cur` 为游标；每个新节点由
 * `item_make()` 先 `memset` 清零，故表尾的 `next` 为空，遍历靠
 * `item_cur && item_cur != &item_nil` 终止。`item_reset()` 会把游标复位到
 * `item_nil`，因此空表下游标仍是一个合法节点。
 */
struct dialog_list {
    struct dialog_item  node; /**< 本节点承载的条目内容 */
    struct dialog_list *next; /**< 指向下一节点，表尾指向 `item_nil` */
};

/**
 * @name 条目链表的全局游标与哨兵
 *  @{
 */
extern struct dialog_list *item_cur;  /**< 游标，`item_set()`/`item_activate_selected()` 移动它 */
extern struct dialog_list  item_nil;  /**< 零初始化的哨兵节点，`item_reset()` 后游标指向它 */
extern struct dialog_list *item_head; /**< 链表头，`item_reset()` 后置空 */
/**@}*/

/** @brief 返回链表中的条目总数（实现见 `util.c`）。 */
int         item_count(void);
/** @brief 把游标定位到下标 `n` 的条目（实现见 `util.c`）。 */
void        item_set(int n);
/** @brief 返回游标当前的下标（实现见 `util.c`）。 */
int         item_n(void);
/** @brief 返回游标当前条目的显示文本（实现见 `util.c`）。 */
const char *item_str(void);
/** @brief 判断游标当前条目是否被选中（实现见 `util.c`）。 */
int         item_is_selected(void);
/** @brief 判断游标当前条目的标签是否等于给定字符（实现见 `util.c`）。 */
int         item_is_tag(char tag);
/**
 * @brief 以宏形式给出的遍历头，必须紧接一个循环体使用。
 *
 * @details 展开成 `for`，用全局 `item_cur` 作循环变量，从 `item_head` 走到
 * `item_nil` 为止；因为复用了全局游标，循环结束后游标位置已被改写，
 * 调用方需要自行 `item_set()` 复位。
 */
#define item_foreach() for (item_cur = item_head ? item_head : item_cur; item_cur && (item_cur != &item_nil); item_cur = item_cur->next)

/* generic key handlers */
/** @brief 判定一次真实按键是否为单独的 ESC，是则返回 `KEY_ESC`，否则把按键退回输入缓冲（实现见 `util.c`）。 */
int on_key_esc(WINDOW *win);
/** @brief 处理终端尺寸变化：丢弃缓冲中的残留键并请求重绘（实现见 `util.c`）。 */
int on_key_resize(void);

/** @brief 初始化 curses 与配色表，并在屏幕顶部画出环境标题（实现见 `util.c`）。 */
int  init_dialog(const char *backtitle);
/** @brief 运行期替换环境标题文本（实现见 `util.c`）。 */
void set_dialog_backtitle(const char *backtitle);
/** @brief 把光标移回 `(x, y)` 并退出 curses 会话（实现见 `util.c`）。 */
void end_dialog(int x, int y);
/** @brief 用指定属性填充整块矩形区域，相当于带属性的清屏（实现见 `util.c`）。 */
void attr_clear(WINDOW *win, int height, int width, chtype attr);
/** @brief 清空屏幕并按当前配色重画背景（实现见 `util.c`）。 */
void dialog_clear(void);
/** @brief 在窗口内按宽度自动换行地打印提示文本（实现见 `util.c`）。 */
void print_autowrap(WINDOW *win, const char *prompt, int width, int y, int x);
/** @brief 绘制单个按钮，`selected` 决定使用选中态还是普通态配色（实现见 `util.c`）。 */
void print_button(WINDOW *win, const char *label, int y, int x, int selected);
/** @brief 在对话框顶部居中绘制标题（实现见 `util.c`）。 */
void print_title(WINDOW *dialog, const char *title, int width);
/** @brief 绘制带边框的矩形区域，`box` 与 `border` 分别指定内部填充与边框属性（实现见 `util.c`）。 */
void draw_box(WINDOW *win, int y, int x, int height, int width, chtype box, chtype border);
/** @brief 在矩形右下侧画阴影，营造立体感（实现见 `util.c`）。 */
void draw_shadow(WINDOW *win, int y, int x, int height, int width);

/**
 * @brief 返回字符串中第一个可用作快捷键的字母下标：跳过尖括号/方括号/圆括号内的字符，
 *        以及 `exempt` 里列出的字符（实现见 `util.c`）。
 * @note 找不到可用字母时返回 0，与“第一个字符就是快捷键”返回值相同，调用方无法区分；
 *    另外 `exempt` 传 `NULL` 会直接解引用。属代码现状，本批仅登记不改。
 */
int         first_alpha(const char *string, const char *exempt);
/** @brief 是/否对话框，返回用户选择的按钮对应键码（实现见 `yesno.c`）。 */
int         dialog_yesno(const char *title, const char *prompt, int height, int width);
/**
 * @brief 消息框：显示提示文本，`pause` 非 0 时等待按键后关闭。
 * @note 上游 lxdialog 的 `msgbox.c` 未随本工程收录，全仓只有此声明、没有任何定义或调用，
 *    帮助文本实际由 `dialog_textbox()` 显示。属代码现状，本批仅登记不改。
 */
int         dialog_msgbox(const char *title, const char *prompt, int height, int width, int pause);
/** @brief 文件浏览框，逐行读取 `file` 并支持滚动与搜索（实现见 `textbox.c`）。 */
int         dialog_textbox(const char *title, const char *file, int height, int width);
/** @brief 菜单框，遍历 `item_*()` 链表显示条目，返回被选中项并通过 `s_scroll` 回传滚动位置（实现见 `menubox.c`）。 */
int         dialog_menu(const char *title, const char *prompt, const void *selected, int *s_scroll);
/** @brief 多选勾选框，`list_height` 为可见行数，返回退出键码（实现见 `checklist.c`）。 */
int         dialog_checklist(const char *title, const char *prompt, int height, int width, int list_height);
extern char dialog_input_result[];
/** @brief 单行输入框，初值取 `init`，结果写入全局 `dialog_input_result`（实现见 `inputbox.c`）。 */
int         dialog_inputbox(const char *title, const char *prompt, int height, int width, const char *init);

/*
 * This is the base for fictitious keys, which activate
 * the buttons.
 * Mouse-generated keys are the following:
 *   -- the first 32 are used as numbers, in addition to '0'-'9'
 *   -- the lowercase are used to signal mouse-enter events (M_EVENT + 'o')
 *   -- uppercase chars are used to invoke the button (M_EVENT + 'O')
 */
/**
 * @brief 伪键基址：鼠标事件被换算成从这里开始的键码。
 *
 * @details 原注释约定基址之上前 32 个值用作扩展数字，小写字母表示“进入”
 * 事件（`M_EVENT + 'o'`），大写字母表示“按下按钮”事件（`M_EVENT + 'O'`）。
 * `dialog_msgbox()` 与滚动逻辑据此区分真实按键与鼠标产生的伪键。
 */
#define M_EVENT (KEY_MAX + 1)
