/**
 * @file tools/openconf/lxdialog/util.c
 * @brief 中文简要说明
 */
/*
 *  util.c
 *  ORIGINAL AUTHOR: Savio Lam (lam836@cs.cuhk.hk)
 *  MODIFIED FOR LINUX KERNEL CONFIG BY: William Roadcap (roadcap@cfw.com)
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
 * @file util.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器 ncurses 界面的公共绘制层与对话框基础设施
 *
 * @details 本文件只在构建期（`make menuconfig`）运行，提供四类能力：
 *          - 主题与颜色：set_mono_theme()/set_classic_theme()/set_blackbg_theme()/
 *            set_bluetitle_theme() 填充全局对象 `dlg`（`struct dialog_info`）的
 *            fg/bg/hl，init_dialog_colors() 再把每个元素换算成 curses 颜色对 `atr`；
 *          - 对话框生命周期：init_dialog() 初始化 curses 并检查最小尺寸，
 *            dialog_clear() 重刷背景，end_dialog() 归还终端；
 *          - 绘制原语：attr_clear()、draw_box()、draw_shadow()、print_title()、
 *            print_button()、print_autowrap()，坐标一律是**目标窗口的内部相对坐标**
 *            （newwin 起的窗口从 (0,0) 算，subwin 同样相对自身而非父窗口）；
 *          - 按键与条目：on_key_esc()/on_key_resize() 处理 ESC 与 SIGWINCH 后的
 *            重绘，item_*() 维护 `struct dialog_list` 链表供 menubox/checklist
 *            按 `item_foreach()` 游标读取。
 *          返回值约定见 dialog.h：错误用负数（`-ERRDISPLAYTOOSMALL`），
 *          按键透传 curses 键值（`KEY_ESC`、`KEY_RESIZE`、`M_EVENT` 基准）。
 */

#include "dialog.h"
#include "openconf_const.h"

struct dialog_info dlg; /**< 全局主题状态：每个界面元素的颜色属性 `atr` 与 fg/bg/hl 三元组 */

/**
 * @brief 装载单色（mono）主题：只给 `dlg` 的每个元素填写显示属性
 *
 * @details 当终端不支持颜色（`has_colors()` 为假）或环境变量
 *          `OPENCONF_MENUCONFIG_COLOR` 取值为 `mono` 时由 color_setup() 调用。
 *          写入的是 curses 属性位（A_NORMAL/A_BOLD/A_REVERSE/A_DIM），
 *          fg/bg 保持全局零初始化的 0，因此后续 init_one_color() 不会再被调用，
 *          `atr` 即为各绘制函数最终取用的属性。
 */
static void set_mono_theme(void)
{
    dlg.screen.atr                = A_NORMAL;
    dlg.shadow.atr                = A_NORMAL;
    dlg.dialog.atr                = A_NORMAL;
    dlg.title.atr                 = A_BOLD;
    dlg.border.atr                = A_NORMAL;
    dlg.button_active.atr         = A_REVERSE;
    dlg.button_inactive.atr       = A_DIM;
    dlg.button_key_active.atr     = A_REVERSE;
    dlg.button_key_inactive.atr   = A_BOLD;
    dlg.button_label_active.atr   = A_REVERSE;
    dlg.button_label_inactive.atr = A_NORMAL;
    dlg.inputbox.atr              = A_NORMAL;
    dlg.inputbox_border.atr       = A_NORMAL;
    dlg.searchbox.atr             = A_NORMAL;
    dlg.searchbox_title.atr       = A_BOLD;
    dlg.searchbox_border.atr      = A_NORMAL;
    dlg.position_indicator.atr    = A_BOLD;
    dlg.menubox.atr               = A_NORMAL;
    dlg.menubox_border.atr        = A_NORMAL;
    dlg.item.atr                  = A_NORMAL;
    dlg.item_selected.atr         = A_REVERSE;
    dlg.tag.atr                   = A_BOLD;
    dlg.tag_selected.atr          = A_REVERSE;
    dlg.tag_key.atr               = A_BOLD;
    dlg.tag_key_selected.atr      = A_REVERSE;
    dlg.check.atr                 = A_BOLD;
    dlg.check_selected.atr        = A_REVERSE;
    dlg.uarrow.atr                = A_BOLD;
    dlg.darrow.atr                = A_BOLD;
}

/**
 * @brief 为单个 `dlg` 元素写入前景色、背景色与是否高亮
 *
 * @param[in] dialog `dlg` 中的元素名（如 screen、title、item_selected）
 * @param[in] f      前景色（`COLOR_*` 常量）
 * @param[in] b      背景色（`COLOR_*` 常量）
 * @param[in] h      非 0 表示该元素需高亮，init_one_color() 会叠加 A_BOLD
 *
 * @details 展开为 `do { ... } while (0)`，使宏在 `if`/`else` 语句里仍表现为单条语句；
 *          三个成员分别落到 `struct dialog_color` 的 fg/bg/hl。
 */
#define DLG_COLOR(dialog, f, b, h)                                                                                                                   \
    do {                                                                                                                                             \
        dlg.dialog.fg = (f);                                                                                                                         \
        dlg.dialog.bg = (b);                                                                                                                         \
        dlg.dialog.hl = (h);                                                                                                                         \
    } while (0)

/**
 * @brief 装载 classic 主题：白底黑字的经典 menuconfig 配色
 *
 * @details 用 DLG_COLOR() 依次为 `dlg` 的全部 29 个元素填 fg/bg/hl：屏幕底色
 *          为青/蓝，对话框、输入框、菜单项为黑/白，选中项与激活按钮为白/蓝并高亮。
 *          此处只写颜色三元组，`atr` 要等 init_dialog_colors() 分配色对后才生效；
 *          hl 为 0 的元素（dialog、item、inputbox 等）不会叠加 A_BOLD。
 */
static void set_classic_theme(void)
{
    DLG_COLOR(screen, COLOR_CYAN, COLOR_BLUE, true);
    DLG_COLOR(shadow, COLOR_BLACK, COLOR_BLACK, true);
    DLG_COLOR(dialog, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(title, COLOR_YELLOW, COLOR_WHITE, true);
    DLG_COLOR(border, COLOR_WHITE, COLOR_WHITE, true);
    DLG_COLOR(button_active, COLOR_WHITE, COLOR_BLUE, true);
    DLG_COLOR(button_inactive, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(button_key_active, COLOR_WHITE, COLOR_BLUE, true);
    DLG_COLOR(button_key_inactive, COLOR_RED, COLOR_WHITE, false);
    DLG_COLOR(button_label_active, COLOR_YELLOW, COLOR_BLUE, true);
    DLG_COLOR(button_label_inactive, COLOR_BLACK, COLOR_WHITE, true);
    DLG_COLOR(inputbox, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(inputbox_border, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(searchbox, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(searchbox_title, COLOR_YELLOW, COLOR_WHITE, true);
    DLG_COLOR(searchbox_border, COLOR_WHITE, COLOR_WHITE, true);
    DLG_COLOR(position_indicator, COLOR_YELLOW, COLOR_WHITE, true);
    DLG_COLOR(menubox, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(menubox_border, COLOR_WHITE, COLOR_WHITE, true);
    DLG_COLOR(item, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(item_selected, COLOR_WHITE, COLOR_BLUE, true);
    DLG_COLOR(tag, COLOR_YELLOW, COLOR_WHITE, true);
    DLG_COLOR(tag_selected, COLOR_YELLOW, COLOR_BLUE, true);
    DLG_COLOR(tag_key, COLOR_YELLOW, COLOR_WHITE, true);
    DLG_COLOR(tag_key_selected, COLOR_YELLOW, COLOR_BLUE, true);
    DLG_COLOR(check, COLOR_BLACK, COLOR_WHITE, false);
    DLG_COLOR(check_selected, COLOR_WHITE, COLOR_BLUE, true);
    DLG_COLOR(uarrow, COLOR_GREEN, COLOR_WHITE, true);
    DLG_COLOR(darrow, COLOR_GREEN, COLOR_WHITE, true);
}

/**
 * @brief 装载 blackbg 主题：黑底、红/黄为主的暗色配色
 *
 * @details 与 set_classic_theme() 覆盖面完全一致（`dlg` 的 30 个元素逐一赋值），
 *          差别只在颜色选择：屏幕、标题、位置指示符用红字黑底，正文与输入框用
 *          黄字黑底，选中项用黄字红底；shadow 的 hl 为 0，因此阴影不加粗。
 */
static void set_blackbg_theme(void)
{
    DLG_COLOR(screen, COLOR_RED, COLOR_BLACK, true);
    DLG_COLOR(shadow, COLOR_BLACK, COLOR_BLACK, false);
    DLG_COLOR(dialog, COLOR_WHITE, COLOR_BLACK, false);
    DLG_COLOR(title, COLOR_RED, COLOR_BLACK, false);
    DLG_COLOR(border, COLOR_BLACK, COLOR_BLACK, true);

    DLG_COLOR(button_active, COLOR_YELLOW, COLOR_RED, false);
    DLG_COLOR(button_inactive, COLOR_YELLOW, COLOR_BLACK, false);
    DLG_COLOR(button_key_active, COLOR_YELLOW, COLOR_RED, true);
    DLG_COLOR(button_key_inactive, COLOR_RED, COLOR_BLACK, false);
    DLG_COLOR(button_label_active, COLOR_WHITE, COLOR_RED, false);
    DLG_COLOR(button_label_inactive, COLOR_BLACK, COLOR_BLACK, true);

    DLG_COLOR(inputbox, COLOR_YELLOW, COLOR_BLACK, false);
    DLG_COLOR(inputbox_border, COLOR_YELLOW, COLOR_BLACK, false);

    DLG_COLOR(searchbox, COLOR_YELLOW, COLOR_BLACK, false);
    DLG_COLOR(searchbox_title, COLOR_YELLOW, COLOR_BLACK, true);
    DLG_COLOR(searchbox_border, COLOR_BLACK, COLOR_BLACK, true);

    DLG_COLOR(position_indicator, COLOR_RED, COLOR_BLACK, false);

    DLG_COLOR(menubox, COLOR_YELLOW, COLOR_BLACK, false);
    DLG_COLOR(menubox_border, COLOR_BLACK, COLOR_BLACK, true);

    DLG_COLOR(item, COLOR_WHITE, COLOR_BLACK, false);
    DLG_COLOR(item_selected, COLOR_WHITE, COLOR_RED, false);

    DLG_COLOR(tag, COLOR_RED, COLOR_BLACK, false);
    DLG_COLOR(tag_selected, COLOR_YELLOW, COLOR_RED, true);
    DLG_COLOR(tag_key, COLOR_RED, COLOR_BLACK, false);
    DLG_COLOR(tag_key_selected, COLOR_YELLOW, COLOR_RED, true);

    DLG_COLOR(check, COLOR_YELLOW, COLOR_BLACK, false);
    DLG_COLOR(check_selected, COLOR_YELLOW, COLOR_RED, true);

    DLG_COLOR(uarrow, COLOR_RED, COLOR_BLACK, false);
    DLG_COLOR(darrow, COLOR_RED, COLOR_BLACK, false);
}

/**
 * @brief 装载 bluetitle 主题（默认主题）：classic 配色 + 蓝色标题类元素
 *
 * @details 先整体调用 set_classic_theme() 铺好全部元素，再只覆盖 7 个与"提示/标签"
 *          相关的元素（title、searchbox_title、position_indicator、tag、tag_key、
 *          button_key_active、button_label_active），把它们的前景色改成 COLOR_BLUE。
 */
static void set_bluetitle_theme(void)
{
    set_classic_theme();
    DLG_COLOR(title, COLOR_BLUE, COLOR_WHITE, true);
    DLG_COLOR(button_key_active, COLOR_YELLOW, COLOR_BLUE, true);
    DLG_COLOR(button_label_active, COLOR_WHITE, COLOR_BLUE, true);
    DLG_COLOR(searchbox_title, COLOR_BLUE, COLOR_WHITE, true);
    DLG_COLOR(position_indicator, COLOR_BLUE, COLOR_WHITE, true);
    DLG_COLOR(tag, COLOR_BLUE, COLOR_WHITE, true);
    DLG_COLOR(tag_key, COLOR_BLUE, COLOR_WHITE, true);
}

/**
 * @brief 按主题名选择配色方案并告知是否使用颜色
 *
 * @param[in] theme 主题名字符串，可为 NULL（等价于 `bluetitle`）；
 *                  识别 `classic`、`bluetitle`、`blackbg`、`mono` 四种，
 *                  比较使用 strcmp()，区分大小写
 * @return 除 `mono` 返回 0 外，其余情况均返回 1（表示请求启用颜色）
 *
 * @note 未匹配任何分支的陌生主题名既不设置任何配色，也不清零 use_color：
 *       返回 1 后 init_dialog_colors() 会给全零的 `dlg` 元素分配色对，
 *       最终所有 `atr` 只含 COLOR_PAIR() 而无前景/背景色。属代码现状，本批仅登记不改。
 */
static int set_theme(const char *theme)
{
    int use_color = 1;

    if (!theme) {
        set_bluetitle_theme();
    } else if (strcmp(theme, "classic") == 0) {
        set_classic_theme();
    } else if (strcmp(theme, "bluetitle") == 0) {
        set_bluetitle_theme();
    } else if (strcmp(theme, "blackbg") == 0) {
        set_blackbg_theme();
    } else if (strcmp(theme, "mono") == 0) {
        use_color = 0;
    }

    return use_color;
}

/**
 * @brief 为一个 `dlg` 元素申请 curses 颜色对并回写其显示属性
 *
 * @param[in,out] color 指向待初始化的 `struct dialog_color`（fg/bg/hl 已由主题函数填好）
 *
 * @details 用函数内 `static int pair` 从 0 开始每次自增后调用 init_pair()，
 *          因此第一个可用色对编号是 1（色对 0 是 curses 保留的终端默认色）；
 *          随后把 `color->atr` 改写为 `COLOR_PAIR(pair)`，hl 为真时再叠加 A_BOLD。
 *          pair 是纯自增的分配器，与调用顺序一一对应。
 *
 * @note static pair 只增不减：同一进程内第二次调用 init_dialog_colors() 会申请一批
 *       新色对，可能超出终端的 COLOR_PAIRS 上限；init_pair() 的返回值未被检查，
 *       申请失败时 `atr` 仍会指向无效色对。属代码现状，本批仅登记不改。
 */
static void init_one_color(struct dialog_color *color)
{
    static int pair = 0;

    pair++;
    init_pair(pair, color->fg, color->bg);

    if (color->hl) {
        color->atr = A_BOLD | COLOR_PAIR(pair);
    } else {
        color->atr = COLOR_PAIR(pair);
    }
}

/**
 * @brief 为主题的全部 29 个界面元素依次分配颜色对
 *
 * @details 调用顺序固定（screen、shadow、dialog、title、border、按钮四件套、
 *          inputbox、searchbox、position_indicator、menubox、item、tag、check、
 *          uarrow、darrow），因而每个元素拿到的色对编号由该顺序决定；
 *          单色主题下不调用本函数。
 */
static void init_dialog_colors(void)
{
    init_one_color(&dlg.screen);
    init_one_color(&dlg.shadow);
    init_one_color(&dlg.dialog);
    init_one_color(&dlg.title);
    init_one_color(&dlg.border);
    init_one_color(&dlg.button_active);
    init_one_color(&dlg.button_inactive);
    init_one_color(&dlg.button_key_active);
    init_one_color(&dlg.button_key_inactive);
    init_one_color(&dlg.button_label_active);
    init_one_color(&dlg.button_label_inactive);
    init_one_color(&dlg.inputbox);
    init_one_color(&dlg.inputbox_border);
    init_one_color(&dlg.searchbox);
    init_one_color(&dlg.searchbox_title);
    init_one_color(&dlg.searchbox_border);
    init_one_color(&dlg.position_indicator);
    init_one_color(&dlg.menubox);
    init_one_color(&dlg.menubox_border);
    init_one_color(&dlg.item);
    init_one_color(&dlg.item_selected);
    init_one_color(&dlg.tag);
    init_one_color(&dlg.tag_selected);
    init_one_color(&dlg.tag_key);
    init_one_color(&dlg.tag_key_selected);
    init_one_color(&dlg.check);
    init_one_color(&dlg.check_selected);
    init_one_color(&dlg.uarrow);
    init_one_color(&dlg.darrow);
}

/**
 * @brief 依据主题名建立颜色：先选主题，再在终端支持颜色时分配色对
 *
 * @details 调用 set_theme() 取得 use_color；当 use_color 为真且 `has_colors()`
 *          成立时执行 start_color() 并用 init_dialog_colors() 为全部界面元素申请
 *          颜色对；否则退化为 set_mono_theme() 的单色属性方案（只写 A_* 位）。
 *
 * @param[in] theme 由 `getenv()` 取到的主题名字符串，可为 NULL（走 bluetitle 默认）
 *
 * @note start_color() 的返回值未被检查，初始化失败时后续 init_pair() 仍会被调用。
 *       属代码现状，本批仅登记不改。
 */
static void color_setup(const char *theme)
{
    int use_color;

    use_color = set_theme(theme);

    if (use_color && has_colors()) {
        start_color();
        init_dialog_colors();
    } else {
        set_mono_theme();
    }
}

/**
 * @brief 用指定属性把目标窗口整片填成空格，等效于按底色清屏
 *
 * @details 对 `win` 逐行执行 wmove() 后写入 width 个空格，全部套用传入的 `attr`；
 *          结束后调用 touchwin() 标记窗口已被改动，使下次刷新时整窗重绘。
 *          height/width 为窗口内部尺寸（自 (0,0) 起算，非父窗绝对坐标）。
 *
 * @param[in] win    待清除的 ncurses 窗口
 * @param[in] height 清除的行数（通常等于窗口高）
 * @param[in] width  清除的列数（通常等于窗口宽）
 * @param[in] attr   填充空格时套用的显示属性（多为 `dlg.*.atr` 颜色对）
 */
void attr_clear(WINDOW *win, int height, int width, chtype attr)
{
    int i, j;

    wattrset(win, attr);

    for (i = 0; i < height; i++) {
        wmove(win, i, 0);

        for (j = 0; j < width; j++) {
            waddch(win, ' ');
        }
    }

    touchwin(win);
}

/**
 * @brief 重绘全屏背景：按屏幕底色清除 stdscr 并可选绘制顶部 backtitle
 *
 * @details 先用 attr_clear() 以 `dlg.screen.atr` 把整个 stdscr（尺寸为全局
 *          LINES/COLS）填成空格；若 `dlg.backtitle` 非空，则第 0 行第 1 列写出
 *          backtitle，并在第 1 行用 ACS_HLINE 画一条贯穿的横线；最后 wnoutrefresh()
 *          把 stdscr 推入虚拟屏幕等待统一刷新。
 */
void dialog_clear(void)
{
    attr_clear(stdscr, LINES, COLS, dlg.screen.atr);

    /* Display background title if it exists ... - SLH */
    if (dlg.backtitle != NULL) {
        int i;

        wattrset(stdscr, dlg.screen.atr);
        mvwaddstr(stdscr, 0, 1, (char *)dlg.backtitle);
        wmove(stdscr, 1, 1);

        for (i = 1; i < COLS - 1; i++) {
            waddch(stdscr, ACS_HLINE);
        }
    }

    wnoutrefresh(stdscr);
}

/**
 * @brief 初始化 ncurses 屏幕并进入对话框所需的输入模式
 *
 * @details 调用 `initscr()` 建立 stdscr，读取终端尺寸并校验最小可视区域
 *          （高至少 19、宽至少 80），不足则 `endwin()` 后返回错误码；通过后把
 *          backtitle 记入全局 `dlg`，以环境变量 `OPENCONF_MENUCONFIG_COLOR_ENVNAME`
 *          的值调用 color_setup()，再开启 keypad、cbreak、noecho 并 dialog_clear() 刷背景。
 *
 * @param[in] backtitle 屏幕顶部的背景标题字符串（可为 NULL）
 * @return 成功返回 0；终端尺寸小于 19x80 时返回 `-ERRDISPLAYTOOSMALL`
 *
 * @note `initscr()` 的返回值与 getmaxyx() 取得的尺寸均未做失败检查，
 *       终端无法初始化时的行为完全依赖 curses 内部处理。属代码现状，本批仅登记不改。
 */
int init_dialog(const char *backtitle)
{
    int height, width;

    initscr(); /* Init curses */
    getmaxyx(stdscr, height, width);

    if (height < 19 || width < 80) {
        endwin();
        return -ERRDISPLAYTOOSMALL;
    }

    dlg.backtitle = backtitle;
    color_setup(getenv(OPENCONF_MENUCONFIG_COLOR_ENVNAME));

    keypad(stdscr, TRUE);
    cbreak();
    noecho();
    dialog_clear();

    return 0;
}

/**
 * @brief 更新全局 `dlg` 中的背景标题指针
 *
 * @details 仅把 `dlg.backtitle` 指向传入字符串，不立即重绘；新的标题会在下一次
 *          dialog_clear() 被调用时输出到 stdscr 顶部。
 *
 * @param[in] backtitle 背景标题字符串（可为 NULL，表示不绘制标题）
 */
void set_dialog_backtitle(const char *backtitle)
{
    dlg.backtitle = backtitle;
}

/**
 * @brief 结束对话框：把光标移回进入前的位置并交还终端
 *
 * @details 调用 move() 将 stdscr 光标复位到 (y, x)，refresh() 生效后再 endwin()
 *          退出 curses 图形模式，恢复 shell 的 normal 屏幕。
 *
 * @param[in] x 进入 init_dialog() 前保存的光标列
 * @param[in] y 进入 init_dialog() 前保存的光标行
 */
void end_dialog(int x, int y)
{
    /* move cursor back to original position */
    move(y, x);
    refresh();
    endwin();
}

/**
 * @brief 在对话框顶部居中打印标题，超宽则截断
 *
 * @details 取 `title` 与 (width - 2) 的较小者作为实际长度，套用 `dlg.title.atr` 后
 *          在第 0 行按 (width - tlen)/2 居中：先补一个空格、写出至多 tlen 个字符、
 *          再尾随一个空格。title 为 NULL 时不做任何绘制。
 *
 * @param[in] dialog 目标对话框窗口
 * @param[in] title  标题字符串（可为 NULL）
 * @param[in] width  对话框宽度，用于居中计算与截断上限
 */
void print_title(WINDOW *dialog, const char *title, int width)
{
    if (title) {
        int tlen = MIN(width - 2, strlen(title));
        wattrset(dialog, dlg.title.atr);
        mvwaddch(dialog, 0, (width - tlen) / 2 - 1, ' ');
        mvwaddnstr(dialog, 0, (width - tlen) / 2, title, tlen);
        waddch(dialog, ' ');
    }
}

/**
 * @brief 在窗口内按词自动折行打印一段文本
 *
 * @details 先把 prompt 复制进临时缓冲并把换行符 换行符 替换为空格；若整段长度
 *          不超过 (width - x*2) 则单行居中输出，否则逐词处理：当前词放不下、或
 *          句首短词与次词合计放不下时换到下一行 (cur_y++, cur_x=x)，输出后用 getyx()
 *          取回光标位置；遇到双空格视为新句首（newl=1）以便对短句做额外预留。
 *
 * @param[in] win    绘制目标窗口
 * @param[in] prompt 待显示的文本（函数内部复制并原地修改副本）
 * @param[in] width  每行可用的最大宽度
 * @param[in] y      起始行（窗口内相对坐标）
 * @param[in] x      左右缩进列数（窗口内相对坐标）
 *
 * @note 临时缓冲 tempstr 固定为 `MAX_LEN + 1` 字节，却用无长度限制的 strcpy() 复制
 *       prompt；当 prompt 长于 MAX_LEN 时会发生缓冲区溢出。属代码现状，本批仅登记不改。
 */
void print_autowrap(WINDOW *win, const char *prompt, int width, int y, int x)
{
    int  newl, cur_x, cur_y;
    int  i, prompt_len, room, wlen;
    char tempstr[MAX_LEN + 1], *word, *sp, *sp2;

    strcpy(tempstr, prompt);

    prompt_len = strlen(tempstr);

    /*
     * Remove newlines
     */
    for (i = 0; i < prompt_len; i++) {
        if (tempstr[i] == '\n') {
            tempstr[i] = ' ';
        }
    }

    if (prompt_len <= width - x * 2) { /* If prompt is short */
        wmove(win, y, (width - prompt_len) / 2);
        waddstr(win, tempstr);
    } else {
        cur_x = x;
        cur_y = y;
        newl  = 1;
        word  = tempstr;

        while (word && *word) {
            sp = strchr(word, ' ');

            if (sp) {
                *sp++ = 0;
            }

            /* Wrap to next line if either the word does not fit,
               or it is the first word of a new sentence, and it is
               short, and the next word does not fit. */
            room = width - cur_x;
            wlen = strlen(word);

            if (wlen > room ||
                (newl && wlen < 4 && sp && wlen + 1 + strlen(sp) > room && (!(sp2 = strchr(sp, ' ')) || wlen + 1 + (sp2 - sp) > room))) {
                cur_y++;
                cur_x = x;
            }

            wmove(win, cur_y, cur_x);
            waddstr(win, word);
            getyx(win, cur_y, cur_x);
            cur_x++;

            if (sp && *sp == ' ') {
                cur_x++; /* double space */

                while (*++sp == ' ') {
                }

                newl = 1;
            } else {
                newl = 0;
            }

            word = sp;
        }
    }
}

/**
 * @brief 在窗口指定位置绘制一个尖括号按钮 `<Label>`
 *
 * @details 依据 selected 在激活态（button_active/key_active/label_active）与
 *          非激活态（*_inactive）间切换属性；先用 label 开头的空格数 temp 做左内边距，
 *          再把 label 首字符按按键色高亮、其余字符按标签色输出，最后 wmove() 回到
 *          (y, x+temp+1) 供调用方继续排版。
 *
 * @param[in] win      目标窗口
 * @param[in] label    按钮文本，首字符作为快捷键高亮，前导空格作为内边距
 * @param[in] y        按钮所在行（窗口内相对坐标）
 * @param[in] x        按钮起始列（窗口内相对坐标）
 * @param[in] selected 非 0 表示当前激活（焦点）按钮
 */
void print_button(WINDOW *win, const char *label, int y, int x, int selected)
{
    int i, temp;

    wmove(win, y, x);
    wattrset(win, selected ? dlg.button_active.atr : dlg.button_inactive.atr);
    waddstr(win, "<");
    temp = strspn(label, " ");
    label += temp;
    wattrset(win, selected ? dlg.button_label_active.atr : dlg.button_label_inactive.atr);

    for (i = 0; i < temp; i++) {
        waddch(win, ' ');
    }

    wattrset(win, selected ? dlg.button_key_active.atr : dlg.button_key_inactive.atr);
    waddch(win, label[0]);
    wattrset(win, selected ? dlg.button_label_active.atr : dlg.button_label_inactive.atr);
    waddstr(win, (char *)label + 1);
    wattrset(win, selected ? dlg.button_active.atr : dlg.button_inactive.atr);
    waddstr(win, ">");
    wmove(win, y, x + temp + 1);
}

/**
 * @brief 用制表线字符在窗口内绘制一个矩形边框
 *
 * @details 逐格判断四角与四边：左上/左下用 `border | ACS_*LCORNER`，右上/右下用
 *          `box | ACS_*RCORNER`，上下边分别取 border/box 叠加 ACS_HLINE，左右边分别
 *          取 border/box 叠加 ACS_VLINE，内部填充 `box | ' '`；绘制前 wattrset(win, 0)
 *          清空属性，使 box/border 参数自带颜色。坐标 (y, x) 为左上角在窗口内的相对位置。
 *
 * @param[in] win    目标窗口
 * @param[in] y      矩形左上角行
 * @param[in] x      矩形左上角列
 * @param[in] height 矩形高度（行数）
 * @param[in] width  矩形宽度（列数）
 * @param[in] box    内部及右/下边使用的属性
 * @param[in] border 左边/上边使用的属性
 */
void draw_box(WINDOW *win, int y, int x, int height, int width, chtype box, chtype border)
{
    int i, j;

    wattrset(win, 0);

    for (i = 0; i < height; i++) {
        wmove(win, y + i, x);

        for (j = 0; j < width; j++) {
            if (!i && !j) {
                waddch(win, border | ACS_ULCORNER);
            } else if (i == height - 1 && !j) {
                waddch(win, border | ACS_LLCORNER);
            } else if (!i && j == width - 1) {
                waddch(win, box | ACS_URCORNER);
            } else if (i == height - 1 && j == width - 1) {
                waddch(win, box | ACS_LRCORNER);
            } else if (!i) {
                waddch(win, border | ACS_HLINE);
            } else if (i == height - 1) {
                waddch(win, box | ACS_HLINE);
            } else if (!j) {
                waddch(win, border | ACS_VLINE);
            } else if (j == width - 1) {
                waddch(win, box | ACS_VLINE);
            } else {
                waddch(win, box | ' ');
            }
        }
    }
}

/**
 * @brief 在矩形右边与下边绘制阴影，营造立体（3D）效果
 *
 * @details 仅当 `has_colors()` 为真时执行：套用 `dlg.shadow.atr`，在底边
 *          (y+height, x+2) 起横向复制现有字符（winch() 取低 8 位字形），再沿右边界
 *          逐行纵向复制，从而把窗口内容"投影"成阴影；最后 wnoutrefresh() 局部刷新。
 *
 * @param[in] win    目标窗口
 * @param[in] y      对应矩形左上角行
 * @param[in] x      对应矩形左上角列
 * @param[in] height 对应矩形高度
 * @param[in] width  对应矩形宽度
 */
void draw_shadow(WINDOW *win, int y, int x, int height, int width)
{
    int i;

    if (has_colors()) { /* Whether terminal supports color? */
        wattrset(win, dlg.shadow.atr);
        wmove(win, y + height, x + 2);

        for (i = 0; i < width; i++) {
            waddch(win, winch(win) & A_CHARTEXT);
        }

        for (i = y + 1; i < y + height + 1; i++) {
            wmove(win, i, x + width);
            waddch(win, winch(win) & A_CHARTEXT);
            waddch(win, winch(win) & A_CHARTEXT);
        }

        wnoutrefresh(win);
    }
}

/**
 * @brief 返回字符串中首个可用作快捷键的字母位置
 *
 * @details 逐字符转小写扫描，用 in_paren 计数跟踪是否处于 `<`、`[`、`(` 之内，
 *          括号内的字母被跳过；命中一个不在括号内、是字母且不在 exempt 豁免集中的
 *          字符即返回其下标，供 menubox/checklist 挑选默认快捷键。
 *
 * @param[in] string 待扫描的显示文本
 * @param[in] exempt 需要排除的字符集合（这些字母不作快捷键）
 * @return 找到时返回该字母在 string 中的下标；未找到返回 0
 */
int first_alpha(const char *string, const char *exempt)
{
    int i, in_paren = 0, c;

    for (i = 0; i < strlen(string); i++) {
        c = tolower(string[i]);

        if (strchr("<[(", c)) {
            ++in_paren;
        }

        if (strchr(">])", c) && in_paren > 0) {
            --in_paren;
        }

        if ((!in_paren) && isalpha(c) && strchr(exempt, c) == 0) {
            return i;
        }
    }

    return 0;
}

/**
 * @brief 处理 ESC 键：吞掉 ncurses 转义序列残留，判定是否真正的退出
 *
 * @details ncurses 用 ESC 前缀识别转义序列，会在真正交付前引入短暂超时；界面约定
 *          按两次 ESC，故需丢弃第二个 ESC 以免多退一层菜单。函数先 nodelay(TRUE)、
 *          keypad(FALSE) 关闭转义支持，连续读取直到 wgetch() 返回 ERR 以滤净残余序列，
 *          再恢复 nodelay(FALSE)/keypad(TRUE)。若首个键是 KEY_ESC 且其后无键则判定为
 *          退出；否则把非 ERR、非 ESC 的首键 ungetch() 回缓冲，交回正常按键流程。
 *
 * @param[in] win 读取按键的窗口
 * @return 确认为退出返回 KEY_ESC，否则返回 -1
 */
int on_key_esc(WINDOW *win)
{
    int key;
    int key2;
    int key3;

    nodelay(win, TRUE);
    keypad(win, FALSE);
    key  = wgetch(win);
    key2 = wgetch(win);

    do {
        key3 = wgetch(win);
    } while (key3 != ERR);

    nodelay(win, FALSE);
    keypad(win, TRUE);

    if (key == KEY_ESC && key2 == ERR) {
        return KEY_ESC;
    } else if (key != ERR && key != KEY_ESC && key2 == ERR) {
        ungetch(key);
    }

    return -1;
}

/**
 * @brief 响应终端尺寸变化：按新尺寸重绘背景
 *
 * @details SIGWINCH 后 curses 会把下一次按键置为 KEY_RESIZE，调用本函数用新的
 *          LINES/COLS 触发 dialog_clear() 重铺全屏背景，并回传 KEY_RESIZE 让调用方
 *          据此重建对话框窗口。
 *
 * @return 恒返回 KEY_RESIZE，供上层按键分发循环识别
 */
int on_key_resize(void)
{
    dialog_clear();
    return KEY_RESIZE;
}

/** @name 条目链表（供 menubox/checklist 使用）的全局游标与头尾指针
 *  @{
 */
struct dialog_list *item_cur;  /**< 当前条目游标：item_make()/item_foreach() 沿此推进 */
struct dialog_list  item_nil;  /**< 链表尾哨兵节点：item_cur 指向它表示遍历到达末尾 */
struct dialog_list *item_head; /**< 链表首节点：为 NULL 表示尚未构造任何条目 */
/**@}*/

/**
 * @brief 释放全部条目并把链表复位到空状态
 *
 * @details 从 item_head 起逐个 free() 链表节点，随后把 item_head 置 NULL、
 *          item_cur 指向哨兵 item_nil，为下一轮 item_make() 重建列表做准备。
 */
void item_reset(void)
{
    struct dialog_list *p, *next;

    for (p = item_head; p; p = next) {
        next = p->next;
        free(p);
    }

    item_head = NULL;
    item_cur  = &item_nil;
}

/**
 * @brief 新建一个条目节点并按格式串设置其显示文本
 *
 * @details malloc() 一个 `struct dialog_list`：若已有 item_head 则接到 item_cur->next
 *          之后，否则作为新链头 item_head；随后把 item_cur 指向新节点并 memset 清零，
 *          再用 vsnprintf() 按 fmt 写入定长 node.str。
 *
 * @param[in] fmt printf 风格的格式串，其后紧跟可变参数
 *
 * @note malloc() 返回值未判空即被 memset()/vsnprintf() 解引用，内存耗尽时会崩溃；
 *       文本长度受 node.str（MAXITEMSTR）固定上限截断。属代码现状，本批仅登记不改。
 */
void item_make(const char *fmt, ...)
{
    va_list             ap;
    struct dialog_list *p = malloc(sizeof(*p));

    if (item_head) {
        item_cur->next = p;
    } else {
        item_head = p;
    }

    item_cur = p;
    memset(p, 0, sizeof(*p));

    va_start(ap, fmt);
    vsnprintf(item_cur->node.str, sizeof(item_cur->node.str), fmt, ap);
    va_end(ap);
}

/**
 * @brief 向当前条目的显示文本末尾追加格式化内容
 *
 * @details 以 sizeof(node.str) 减去已有长度得到剩余空间 avail，再用 vsnprintf()
 *          从字符串末尾续写，最后强制在 node.str 的最后一个字节写入 NUL 终止符 防止未终止。
 *
 * @param[in] fmt printf 风格的格式串，其后紧跟可变参数
 */
void item_add_str(const char *fmt, ...)
{
    va_list ap;
    size_t  avail;

    avail = sizeof(item_cur->node.str) - strlen(item_cur->node.str);

    va_start(ap, fmt);
    vsnprintf(item_cur->node.str + strlen(item_cur->node.str), avail, fmt, ap);
    item_cur->node.str[sizeof(item_cur->node.str) - 1] = '\0';
    va_end(ap);
}

/**
 * @brief 为当前条目设置分类标签字符
 *
 * @param[in] tag 写入 item_cur->node.tag 的单字符标签
 */
void item_set_tag(char tag)
{
    item_cur->node.tag = tag;
}

/**
 * @brief 为当前条目挂接用户数据指针
 *
 * @param[in] ptr 存入 item_cur->node.data 的指针，供 menubox/checklist 取回
 */
void item_set_data(void *ptr)
{
    item_cur->node.data = ptr;
}

/**
 * @brief 设置当前条目的选中标志
 *
 * @param[in] val 写入 item_cur->node.selected 的值，非 0 表示选中
 */
void item_set_selected(int val)
{
    item_cur->node.selected = val;
}

/**
 * @brief 把游标移动到当前选中的条目上
 *
 * @details 通过 item_foreach() 从头遍历链表，遇到 item_is_selected() 为真时游标已停在
 *          该节点并返回 1；无任何选中项时遍历自然结束、游标停在哨兵，返回 0。
 *
 * @return 找到选中条目返回 1，否则返回 0
 */
int item_activate_selected(void)
{

    item_foreach() if (item_is_selected()) return 1;

    return 0;
}

/**
 * @brief 取回当前条目挂接的用户数据指针
 *
 * @return item_cur->node.data
 */
void *item_data(void)
{
    return item_cur->node.data;
}

/**
 * @brief 取回当前条目的分类标签字符
 *
 * @return item_cur->node.tag
 */
char item_tag(void)
{
    return item_cur->node.tag;
}

/**
 * @brief 统计链表中的条目总数
 *
 * @return 从 item_head 到链表末尾的节点个数
 */
int item_count(void)
{
    int                 n = 0;
    struct dialog_list *p;

    for (p = item_head; p; p = p->next) {
        n++;
    }

    return n;
}

/**
 * @brief 把游标定位到第 n 个条目（从 0 计）
 *
 * @details 借助 item_foreach() 逐节点自增计数 i，当 i 等于 n 时游标恰停在该节点并返回。
 *
 * @param[in] n 目标条目下标；越界时游标停在哨兵 item_nil
 */
void item_set(int n)
{
    int i = 0;

    item_foreach() if (i++ == n) return;
}

/**
 * @brief 返回当前游标所在条目的下标
 *
 * @details 从 item_head 起累加计数 n，遇到 item_cur 时返回其序号。
 *
 * @return 游标节点的序号；游标不在链表中（如指向哨兵）时返回 0
 */
int item_n(void)
{
    int                 n = 0;
    struct dialog_list *p;

    for (p = item_head; p; p = p->next) {
        if (p == item_cur) {
            return n;
        }

        n++;
    }

    return 0;
}

/**
 * @brief 取回当前条目的显示文本
 *
 * @return 指向 item_cur->node.str 的常量字符串指针
 */
const char *item_str(void)
{
    return item_cur->node.str;
}

/**
 * @brief 判断当前条目是否处于选中状态
 *
 * @return item_cur->node.selected 非 0 时返回 1，否则返回 0
 */
int item_is_selected(void)
{
    return (item_cur->node.selected != 0);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










int item_is_tag(char tag)
{
    return (item_cur->node.tag == tag);
}
