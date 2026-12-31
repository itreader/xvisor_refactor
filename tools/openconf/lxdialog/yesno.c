/**
 * @file tools/openconf/lxdialog/yesno.c
 * @brief 中文简要说明
 */
/*
 *  yesno.c -- implements the yes/no box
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
 * @file yesno.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器的 Yes/No 二选一确认框控件实现
 *
 * @details 仅在构建期（`make menuconfig`）以 ncurses 运行，向 mconf 提供一个 prompt 加
 *          Yes/No 两按钮的确认框（如保存配置时的询问）。dialog_yesno() 的尺寸 height/width 由
 *          调用方固定传入，函数只校验屏幕是否够大，随后画边框、第 height-3 行的分隔线、标题与
 *          print_autowrap() 的 prompt，再 print_buttons() 画底部按钮；按键循环返回 0=Yes、
 *          1=No、KEY_ESC 退出、-ERRDISPLAYTOOSMALL 屏幕过小。
 */

#include "dialog.h"

/**
 * @brief 在确认框底部绘制 Yes / No 两个按钮
 *
 * @details 按钮行 y=height-2，起始列 x=width/2-10，两按钮间隔 13 列，分别经 print_button()
 *          输出 " Yes " 与 "  No  "；selected(0/1) 决定哪个按钮处于激活色，末尾把光标移到
 *          该按钮首列 (y, x+1+13*selected) 并 wrefresh。
 *
 * @param[in] dialog   对话框主窗口
 * @param[in] height   对话框高度
 * @param[in] width    对话框宽度
 * @param[in] selected 当前激活按钮：0 Yes、1 No
 *
 * @note `wmove`/`wrefresh` 返回值未检查——属代码现状，本批仅登记不改。
 */
static void print_buttons(WINDOW *dialog, int height, int width, int selected)
{
    int x = width / 2 - 10;
    int y = height - 2;

    print_button(dialog, gettext(" Yes "), y, x, selected == 0);
    print_button(dialog, gettext("  No  "), y, x + 13, selected == 1);

    wmove(dialog, y, x + 1 + 13 * selected);
    wrefresh(dialog);
}

/**
 * @brief 弹出 Yes/No 二选一确认框并阻塞等待按键
 *
 * @details `do_resize:` 处先用 `getmaxy(stdscr)<height+4` 与 `getmaxx(stdscr)<width+4` 校验
 *          最小尺寸，不满足返回 -ERRDISPLAYTOOSMALL；随后把 height×width 的对话框居中于
 *          (COLS-width)/2、(LINES-height)/2，draw_box() 画边框、在第 height-3 行画分隔线、
 *          print_title() 写标题、print_autowrap() 折行输出 prompt，再 print_buttons() 画 Yes/No。
 *          主循环 wgetch(dialog)：'y'/'Y' 立即返回 0，'n'/'N' 立即返回 1，TAB/左右在两个按钮间
 *          循环并刷高亮，空格或回车返回当前 button，KEY_ESC 经 on_key_esc() 处理后退出循环，
 *          KEY_RESIZE 释放窗口后 goto do_resize 重画；各出口返回前均 delwin(dialog)。
 *
 * @param[in] title  对话框标题，可为 NULL
 * @param[in] prompt 标题下方的自动换行确认文本
 * @param[in] height 对话框高度（由调用方传入，例如 6）
 * @param[in] width  对话框宽度（例如 60）
 *
 * @return 0=Yes（'y'/'Y' 或焦点 Yes 时确认/回车/空格），1=No（'n'/'N' 或焦点 No 时确认），
 *         KEY_ESC=ESC 退出，-ERRDISPLAYTOOSMALL=屏幕过小。
 *
 * @note `dialog = newwin(...)` 与 `keypad()` 返回值均未判空即直接使用；各界面尺寸完全依赖调用方
 *       传入的 height/width，未据屏幕自适应（除 KEY_RESIZE 外）——均属代码现状，本批仅登记不改。
 */
int dialog_yesno(const char *title, const char *prompt, int height, int width)
{
    int     i, x, y, key = 0, button = 0;
    WINDOW *dialog;

do_resize:

    if (getmaxy(stdscr) < (height + 4)) {
        return -ERRDISPLAYTOOSMALL;
    }

    if (getmaxx(stdscr) < (width + 4)) {
        return -ERRDISPLAYTOOSMALL;
    }

    /* center dialog box on screen */
    x = (COLS - width) / 2;
    y = (LINES - height) / 2;

    draw_shadow(stdscr, y, x, height, width);

    dialog = newwin(height, width, y, x);
    keypad(dialog, TRUE);

    draw_box(dialog, 0, 0, height, width, dlg.dialog.atr, dlg.border.atr);
    wattrset(dialog, dlg.border.atr);
    mvwaddch(dialog, height - 3, 0, ACS_LTEE);

    for (i = 0; i < width - 2; i++) {
        waddch(dialog, ACS_HLINE);
    }

    wattrset(dialog, dlg.dialog.atr);
    waddch(dialog, ACS_RTEE);

    print_title(dialog, title, width);

    wattrset(dialog, dlg.dialog.atr);
    print_autowrap(dialog, prompt, width - 2, 1, 3);

    print_buttons(dialog, height, width, 0);

    while (key != KEY_ESC) {
        key = wgetch(dialog);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (key) {
            case 'Y':
            case 'y':
                delwin(dialog);
                return 0;

            case 'N':
            case 'n':
                delwin(dialog);
                return 1;

            case TAB:
            case KEY_LEFT:
            case KEY_RIGHT:
                button = ((key == KEY_LEFT ? --button : ++button) < 0) ? 1 : (button > 1 ? 0 : button);

                print_buttons(dialog, height, width, button);
                wrefresh(dialog);
                break;

            case ' ':
            case '\n':
                delwin(dialog);
                return button;

            case KEY_ESC:
                key = on_key_esc(dialog);
                break;

            case KEY_RESIZE:
                delwin(dialog);
                on_key_resize();
                goto do_resize;
            default:
                break;
        }
    }

    delwin(dialog);
    return key; /* ESC pressed */
}
