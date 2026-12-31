/**
 * @file tools/openconf/lxdialog/textbox.c
 * @brief 中文简要说明
 */
/*
 *  textbox.c -- implements the text box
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
 * @file textbox.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器的可滚动文本框对话框（dialog_textbox）
 *
 * @details 只在构建期（`make menuconfig` 查看帮助/Kconfig 文本）运行的 lxdialog 部件。
 *          以文件级 static 全局量维护滚动状态——buf/page 分别指向整段文本与当前页首、
 *          begin_reached/end_reached 标记是否到达首/末页、page_length 记录当前页行数、
 *          hscroll 为水平滚动列偏移；dialog_textbox() 建立 dialog 外框与内层 box subwin
 *          后进入按键循环，refresh_text_box()/print_page()/print_line()/get_line() 负责
 *          按行取文与绘制，print_position() 在右下角显示阅读百分比，back_lines() 向上回退
 *          若干行以修正页游标。返回值契约：ESC 与回车退出按键循环并透传 `KEY_ESC`、换行符，
 *          快捷键 e/E/x/X 直接返回 0，尺寸变化经 do_resize 标签释放窗口后重建。
 */

#include "dialog.h"

static void  back_lines(int n);
static void  print_page(WINDOW *win, int height, int width);
static void  print_line(WINDOW *win, int row, int width);
static char *get_line(void);
static void  print_position(WINDOW *win);

static int         hscroll;
static int         begin_reached, end_reached, page_length;
static const char *buf;
static const char *page;

/**
 * @brief 重绘文本框正文并刷新外框位置指示与光标
 *
 * @details 依次调用 print_page() 把当前页刷进内层 box 窗口、print_position() 在外层
 *          dialog 右下角更新百分比、wmove() 把 dialog 光标恢复到 (cur_y, cur_x)，
 *          最后 wrefresh() 输出整个对话框。boxh/boxw 为内层 box 的内部尺寸。
 *
 * @param[in] dialog 外层对话框窗口（承载标题、边框与位置指示）
 * @param[in] box    内层 subwin 文本区窗口（承载滚动正文）
 * @param[in] boxh   文本区高度（行数）
 * @param[in] boxw   文本区宽度（列数）
 * @param[in] cur_y  需恢复的光标行
 * @param[in] cur_x  需恢复的光标列
 */
static void refresh_text_box(WINDOW *dialog, WINDOW *box, int boxh, int boxw, int cur_y, int cur_x)
{
    print_page(box, boxh, boxw);
    print_position(dialog);
    wmove(dialog, cur_y, cur_x); /* Restore cursor position */
    wrefresh(dialog);
}

/**
 * @brief 在对话框中以可滚动文本区显示 tbuf，并进入按键处理循环
 *
 * @details 先初始化全局滚动状态（begin_reached=1、end_reached=0、page_length=0、hscroll=0，
 *          buf=tbuf、page=buf），再从 do_resize 标签起计算尺寸并居中：draw_shadow() 投影、
 *          newwin() 建 dialog、subwin() 建内层 box（高 height-4、宽 width-2）、draw_box() 画
 *          边框、print_title() 打印标题、print_button() 画 Exit 按钮，随后刷新首页并循环
 *          wgetch() 分发按键：g/Home 回首页、G/End 到末页、k/Up、b/PgUp、j/Down、空格/NPage
 *          上下翻页，h/Left、l/Right 与 '0' 控制水平滚动，Esc 经 on_key_esc() 判定，
 *          KEY_RESIZE 释放窗口后 goto do_resize 重建。
 *
 * @param[in] title          对话框标题
 * @param[in] tbuf           指向待显示文本的缓冲区（由调用方持有并保证生命周期）
 * @param[in] initial_height 期望高度，为 0 时按终端高度自适应（减 4）
 * @param[in] initial_width  期望宽度，为 0 时按终端宽度自适应（减 5）
 * @return 快捷键 e/E/x/X 退出返回 0；ESC 退出透传 `KEY_ESC`；回车退出返回 换行符；
 *         终端尺寸不足（高<8 或宽<8）返回 `-ERRDISPLAYTOOSMALL`
 *
 * @note newwin()/subwin() 的返回值未判空即用于 keypad()/wattrset()；begin_reached、
 *       end_reached、page_length、hscroll、buf、page 均为文件级 static，跨调用共享，
 *       dialog_textbox() 非可重入。属代码现状，本批仅登记不改。
 */
int dialog_textbox(const char *title, const char *tbuf, int initial_height, int initial_width)
{
    int     i, x, y, cur_x, cur_y, key = 0;
    int     height, width, boxh, boxw;
    int     passed_end;
    WINDOW *dialog, *box;

    begin_reached = 1;
    end_reached   = 0;
    page_length   = 0;
    hscroll       = 0;
    buf           = tbuf;
    page          = buf; /* page is pointer to start of page to be displayed */

do_resize:
    getmaxyx(stdscr, height, width);

    if (height < 8 || width < 8) {
        return -ERRDISPLAYTOOSMALL;
    }

    if (initial_height != 0) {
        height = initial_height;
    } else if (height > 4) {
        height -= 4;
    } else {
        height = 0;
    }

    if (initial_width != 0) {
        width = initial_width;
    } else if (width > 5) {
        width -= 5;
    } else {
        width = 0;
    }

    /* center dialog box on screen */
    x = (COLS - width) / 2;
    y = (LINES - height) / 2;

    draw_shadow(stdscr, y, x, height, width);

    dialog = newwin(height, width, y, x);
    keypad(dialog, TRUE);

    /* Create window for box region, used for scrolling text */
    boxh = height - 4;
    boxw = width - 2;
    box  = subwin(dialog, boxh, boxw, y + 1, x + 1);
    wattrset(box, dlg.dialog.atr);
    wbkgdset(box, dlg.dialog.atr & A_COLOR);

    keypad(box, TRUE);

    /* register the new window, along with its borders */
    draw_box(dialog, 0, 0, height, width, dlg.dialog.atr, dlg.border.atr);

    wattrset(dialog, dlg.border.atr);
    mvwaddch(dialog, height - 3, 0, ACS_LTEE);

    for (i = 0; i < width - 2; i++) {
        waddch(dialog, ACS_HLINE);
    }

    wattrset(dialog, dlg.dialog.atr);
    wbkgdset(dialog, dlg.dialog.atr & A_COLOR);
    waddch(dialog, ACS_RTEE);

    print_title(dialog, title, width);

    print_button(dialog, gettext(" Exit "), height - 2, width / 2 - 4, TRUE);
    wnoutrefresh(dialog);
    getyx(dialog, cur_y, cur_x); /* Save cursor position */

    /* Print first page of text */
    attr_clear(box, boxh, boxw, dlg.dialog.atr);
    refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);

    while ((key != KEY_ESC) && (key != '\n')) {
        key = wgetch(dialog);

        switch (key) {
            case 'E': /* Exit */
            case 'e':
            case 'X':
            case 'x':
                delwin(box);
                delwin(dialog);
                return 0;

            case 'g': /* First page */
            case KEY_HOME:
                if (!begin_reached) {
                    begin_reached = 1;
                    page          = buf;
                    refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                }

                break;

            case 'G': /* Last page */
            case KEY_END:

                end_reached = 1;
                /* point to last char in buf */
                page        = buf + strlen(buf);
                back_lines(boxh);
                refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                break;

            case 'K': /* Previous line */
            case 'k':
            case KEY_UP:
                if (!begin_reached) {
                    back_lines(page_length + 1);

                    /* We don't call print_page() here but use
                     * scrolling to ensure faster screen update.
                     * However, 'end_reached' and 'page_length'
                     * should still be updated, and 'page' should
                     * point to start of next page. This is done
                     * by calling get_line() in the following
                     * 'for' loop. */
                    scrollok(box, TRUE);
                    wscrl(box, -1); /* Scroll box region down one line */
                    scrollok(box, FALSE);
                    page_length = 0;
                    passed_end  = 0;

                    for (i = 0; i < boxh; i++) {
                        if (!i) {
                            /* print first line of page */
                            print_line(box, 0, boxw);
                            wnoutrefresh(box);
                        } else {
                            /* Called to update 'end_reached' and 'page' */
                            get_line();
                        }

                        if (!passed_end) {
                            page_length++;
                        }

                        if (end_reached && !passed_end) {
                            passed_end = 1;
                        }
                    }

                    print_position(dialog);
                    wmove(dialog, cur_y, cur_x); /* Restore cursor position */
                    wrefresh(dialog);
                }

                break;

            case 'B': /* Previous page */
            case 'b':
            case KEY_PPAGE:
                if (begin_reached) {
                    break;
                }

                back_lines(page_length + boxh);
                refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                break;

            case 'J': /* Next line */
            case 'j':
            case KEY_DOWN:
                if (!end_reached) {
                    begin_reached = 0;
                    scrollok(box, TRUE);
                    scroll(box); /* Scroll box region up one line */
                    scrollok(box, FALSE);
                    print_line(box, boxh - 1, boxw);
                    wnoutrefresh(box);
                    print_position(dialog);
                    wmove(dialog, cur_y, cur_x); /* Restore cursor position */
                    wrefresh(dialog);
                }

                break;

            case KEY_NPAGE: /* Next page */
            case ' ':
                if (end_reached) {
                    break;
                }

                begin_reached = 0;
                refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                break;

            case '0': /* Beginning of line */
            case 'H': /* Scroll left */
            case 'h':
            case KEY_LEFT:
                if (hscroll <= 0) {
                    break;
                }

                if (key == '0') {
                    hscroll = 0;
                } else {
                    hscroll--;
                }

                /* Reprint current page to scroll horizontally */
                back_lines(page_length);
                refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                break;

            case 'L': /* Scroll right */
            case 'l':
            case KEY_RIGHT:
                if (hscroll >= MAX_LEN) {
                    break;
                }

                hscroll++;
                /* Reprint current page to scroll horizontally */
                back_lines(page_length);
                refresh_text_box(dialog, box, boxh, boxw, cur_y, cur_x);
                break;

            case KEY_ESC:
                key = on_key_esc(dialog);
                break;

            case KEY_RESIZE:
                back_lines(height);
                delwin(box);
                delwin(dialog);
                on_key_resize();
                goto do_resize;
            default:
                break;
        }
    }

    delwin(box);
    delwin(dialog);
    return key; /* ESC pressed */
}

/**
 * @brief 把页游标 page 向前回退 n 行
 *
 * @details 循环 n 次：每次把 page 逐字符后退到某个换行符之后的行首，实现上移一行；
 *          一旦 page 到达 buf 起点即置 begin_reached=1 并提前返回。函数会清 begin_reached，
 *          并在越过文本结尾（*page 为 NUL 终止符）时复位 end_reached，供上翻/上一页按键修正
 *          可见起始行。
 *
 * @param[in] n 需要回退的行数，由调用方以 page_length、boxh 等推算传入
 *
 * @note 回退行数由调用方以 page_length + 1、page_length + boxh 等经验值传入，与 box
 *       实际可视行数未必精确对应，存在滚动一行的偏差；游标完全依赖跨调用维护的 static 状态。
 *       属代码现状，本批仅登记不改。
 */
static void back_lines(int n)
{
    int i;

    begin_reached = 0;

    /* Go back 'n' lines */
    for (i = 0; i < n; i++) {
        if (*page == '\0') {
            if (end_reached) {
                end_reached = 0;
                continue;
            }
        }

        if (page == buf) {
            begin_reached = 1;
            return;
        }

        page--;

        do {
            if (page == buf) {
                begin_reached = 1;
                return;
            }

            page--;
        } while (*page != '\n');

        page++;
    }
}

/**
 * @brief 从 page 起打印一整页文本并更新 page_length
 *
 * @details 复位 page_length 后逐行调用 print_line() 绘制 height 行；print_line() 内部经
 *          get_line() 推进 page 游标并置 end_reached。到达末尾后的空行不再计入 page_length，
 *          使百分比与"是否末页"的判断保持一致，最后 wnoutrefresh() 刷新文本区。
 *
 * @param[in] win    文本区窗口（dialog_textbox 的 box）
 * @param[in] height 本页行数（box 高度）
 * @param[in] width  每行绘制宽度（box 宽度）
 */
static void print_page(WINDOW *win, int height, int width)
{
    int i, passed_end = 0;

    page_length = 0;

    for (i = 0; i < height; i++) {
        print_line(win, i, width);

        if (!passed_end) {
            page_length++;
        }

        if (end_reached && !passed_end) {
            passed_end = 1;
        }
    }

    wnoutrefresh(win);
}

/**
 * @brief 打印当前游标对应的一行文本，并做水平滚动与行尾清理
 *
 * @details 先 get_line() 取出本行并把 page 前移到下一行；把 line 指针加上
 *          `MIN(strlen(line), hscroll)` 实现水平左移，随后在 (row, 0) 起先写一个前导空格、
 *          再 waddnstr() 输出至多 width-2 列；旧 ncurses（`#if OLD_NCURSES` 分支）用空格
 *          逐列清除残留，否则以 wclrtoeol() 清到行尾。getyx() 取回的 x/y 在非旧版分支未使用。
 *
 * @param[in] win   文本区窗口
 * @param[in] row   绘制目标行（窗口内相对坐标）
 * @param[in] width 行可用宽度（含左右各 1 列留白）
 */
static void print_line(WINDOW *win, int row, int width)
{
    int   y, x;
    char *line;

    line = get_line();
    line += MIN(strlen(line), hscroll); /* Scroll horizontally */
    wmove(win, row, 0);                 /* move cursor to correct line */
    waddch(win, ' ');
    waddnstr(win, line, MIN(strlen(line), width - 2));

    getyx(win, y, x);
    (void)x;
    (void)y;
    /* Clear 'residue' of previous line */
#if OLD_NCURSES
    {
        int i;

        for (i = 0; i < width - x; i++) {
            waddch(win, ' ');
        }
    }
#else
    wclrtoeol(win);
#endif
}

/**
 * @brief 取出 page 指向的当前行文本，并把 page 推进到下一行行首
 *
 * @details 从 page 逐字符复制进函数内 `static char line[MAX_LEN + 1]`，遇换行停止、
 *          遇 NUL 终止符 置 end_reached 并停止；单行长度超过 MAX_LEN 时截断（补终止符）后跳过
 *          余下字符。返回前若未到末尾则把 page 前移越过换行符。约定调用前 page 指向本行行首、
 *          调用后指向下一行行首。
 *
 * @return 指向内部静态缓冲 line 的指针（下次调用会覆盖其内容）
 *
 * @note 目标缓冲固定为 `MAX_LEN + 1`：超长行虽被截断不会越界写，但返回的静态缓冲区
 *       非线程安全、且在下一次 get_line() 后即失效。属代码现状，本批仅登记不改。
 */
static char *get_line(void)
{
    int         i = 0;
    static char line[MAX_LEN + 1];

    end_reached = 0;

    while (*page != '\n') {
        if (*page == '\0') {
            if (!end_reached) {
                end_reached = 1;
                break;
            }
        } else if (i < MAX_LEN) {
            line[i++] = *(page++);
        } else {
            /* Truncate lines longer than MAX_LEN characters */
            if (i == MAX_LEN) {
                line[i++] = '\0';
            }

            page++;
        }
    }

    if (i <= MAX_LEN) {
        line[i] = '\0';
    }

    if (!end_reached) {
        page++; /* move pass '\n' */
    }

    return line;
}

/**
 * @brief 在对话框右下角显示当前阅读位置的百分比
 *
 * @details 套用 `dlg.position_indicator.atr` 并把游标移到窗口内 (getmaxy(win)-3,
 *          getmaxx(win)-9) 处，用 wprintw() 打印形如 `( 42%)` 的三位百分比，其值按
 *          (page - buf) * 100 / strlen(buf) 计算，反映当前页首在整段文本中的相对位置。
 *
 * @param[in] win 外层对话框窗口（dialog_textbox 的 dialog）
 *
 * @note 分母 strlen(buf) 未判零：当传入文本为空串时会发生整数除零崩溃。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void print_position(WINDOW *win)
{
    int percent;

    wattrset(win, dlg.position_indicator.atr);
    wbkgdset(win, dlg.position_indicator.atr & A_COLOR);
    percent = (page - buf) * 100 / strlen(buf);
    wmove(win, getmaxy(win) - 3, getmaxx(win) - 9);
    wprintw(win, "(%3d%%)", percent);
}
