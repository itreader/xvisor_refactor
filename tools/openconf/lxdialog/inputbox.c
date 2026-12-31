/**
 * @file tools/openconf/lxdialog/inputbox.c
 * @brief 中文简要说明
 */
/*
 *  inputbox.c -- implements the input box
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
 * @file inputbox.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器的单行文本输入框（input box）控件实现
 *
 * @details 仅在构建期（`make menuconfig`）以 ncurses 运行，向 mconf 提供一个可编辑字符串、
 *          带 Ok/Help 按钮的单行输入框。dialog_inputbox() 直接就地读写全局缓冲
 *          `dialog_input_result`（长度 `MAX_LEN+1`）：init 为空时清空、否则以 strcpy 拷入初始值，
 *          之后所有按键（退格/可打印字符）在该缓冲上增删并用 `input_x`、`scroll` 维护光标与
 *          水平滚动；调用方在返回 0 后读取 `dialog_input_result` 取回结果串。返回 0 表示确认
 *          输入、1 表示 Help、KEY_ESC 退出、-ERRDISPLAYTOOSMALL 表示屏幕过小。
 */

#include "dialog.h"

char dialog_input_result[MAX_LEN + 1]; /**< 输入框结果缓冲区，全局可见；dialog_inputbox() 就地读写，供 mconf 在 OK 后取值 */

/**
 * @brief 在输入框底部绘制 Ok / Help 两个按钮
 *
 * @details 按钮行 y=height-2，起始列 x=width/2-11，两按钮间隔 14 列，分别经 print_button()
 *          输出 "  Ok  " 与 " Help "；selected(0/1) 决定哪个按钮处于激活色，末尾把光标移到
 *          该按钮首列 (y, x+1+14*selected) 并 wrefresh。
 *
 * @param[in] dialog   对话框主窗口
 * @param[in] height   对话框高度
 * @param[in] width    对话框宽度
 * @param[in] selected 当前激活按钮：0 Ok、1 Help
 *
 * @note `wmove`/`wrefresh` 返回值未检查——属代码现状，本批仅登记不改。
 */
static void print_buttons(WINDOW *dialog, int height, int width, int selected)
{
    int x = width / 2 - 11;
    int y = height - 2;

    print_button(dialog, gettext("  Ok  "), y, x, selected == 0);
    print_button(dialog, gettext(" Help "), y, x + 14, selected == 1);

    wmove(dialog, y, x + 1 + 14 * selected);
    wrefresh(dialog);
}

/**
 * @brief 弹出单行文本输入框并阻塞编辑，结果就地写入全局 `dialog_input_result`
 *
 * @details `instr` 直接指向全局 `dialog_input_result`：init 为空时把 instr[0] 置 '\0'、
 *          否则 strcpy 拷入初始值，之后所有按键在缓冲上就地增删（调用方在返回 0 后读取）。
 *          `do_resize:` 处校验尺寸：`getmaxy(stdscr)<=height-2` 或 `getmaxx(stdscr)<=width-2`
 *          即返回 -ERRDISPLAYTOOSMALL；随后画边框、标题、prompt，输入框宽 `box_width=width-6`，
 *          经 getyx() 取当前行后令 box_y=当前行+2、box_x 居中，并 draw_box() 画一个 3 行高的小框。
 *          显示用 `input_x`（光标在框内列）与 `scroll`（文本首部偏移）配合：初值长度 `>=` box_width
 *          时右对齐（scroll 置尾部、仅显示末 box_width-1 字符），编辑时 KEY_BACKSPACE/127 删除并按
 *          需回滚、可打印字符追加，写满 `scroll+input_x>=MAX_LEN` 时调用 flash() 报警。焦点模型：
 *          `button=-1` 表示焦点在输入框，左右/TAB/上下在 输入框(-1)→Ok(0)→Help(1) 间循环；
 *          'o'/'O' 直接返回 0、'h'/'H' 直接返回 1、空格或回车返回当前 button。
 *
 * @param[in] title  对话框标题，可为 NULL
 * @param[in] prompt 标题下方的自动换行说明文本
 * @param[in] height 对话框高度
 * @param[in] width  对话框宽度
 * @param[in] init   初始文本，NULL 表示从空串开始
 *
 * @return 0=确认输入（'o'/'O'，或焦点在输入框/Ok 时回车、空格），1=Help（'h'/'H' 或焦点 Help 时确认），
 *         KEY_ESC=ESC 或 'x'/'X' 退出，-ERRDISPLAYTOOSMALL=屏幕过小。
 *
 * @note `strcpy(instr, init)` 未限制 init 长度，理论上可越过 `MAX_LEN` 边界；显示宽度固定为
 *       `box_width`，超长内容按 `scroll` 截断只露出可见窗口段；`newwin()`/`keypad()` 返回值未判空——
 *       均属代码现状，本批仅登记不改。
 */
int dialog_inputbox(const char *title, const char *prompt, int height, int width, const char *init)
{
    int     i, x, y, box_y, box_x, box_width;
    int     input_x = 0, scroll = 0, key = 0, button = -1;
    char   *instr = dialog_input_result;
    WINDOW *dialog;

    if (!init) {
        instr[0] = '\0';
    } else {
        strcpy(instr, init);
    }

do_resize:

    if (getmaxy(stdscr) <= (height - 2)) {
        return -ERRDISPLAYTOOSMALL;
    }

    if (getmaxx(stdscr) <= (width - 2)) {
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

    /* Draw the input field box */
    box_width = width - 6;
    getyx(dialog, y, x);
    box_y = y + 2;
    box_x = (width - box_width) / 2;
    draw_box(dialog, y + 1, box_x - 1, 3, box_width + 2, dlg.dialog.atr, dlg.border.atr);

    print_buttons(dialog, height, width, 0);

    /* Set up the initial value */
    wmove(dialog, box_y, box_x);
    wattrset(dialog, dlg.inputbox.atr);

    input_x = strlen(instr);

    if (input_x >= box_width) {
        scroll  = input_x - box_width + 1;
        input_x = box_width - 1;

        for (i = 0; i < box_width - 1; i++) {
            waddch(dialog, instr[scroll + i]);
        }
    } else {
        waddstr(dialog, instr);
    }

    wmove(dialog, box_y, box_x + input_x);

    wrefresh(dialog);

    while (key != KEY_ESC) {
        key = wgetch(dialog);

        if (button == -1) { /* Input box selected */
            switch (key) {
                case TAB:
                case KEY_UP:
                case KEY_DOWN:
                    break;

                case KEY_LEFT:
                    continue;

                case KEY_RIGHT:
                    continue;

                case KEY_BACKSPACE:
                case 127:
                    if (input_x || scroll) {
                        wattrset(dialog, dlg.inputbox.atr);

                        if (!input_x) {
                            scroll = scroll < box_width - 1 ? 0 : scroll - (box_width - 1);
                            wmove(dialog, box_y, box_x);

                            for (i = 0; i < box_width; i++) {
                                waddch(dialog, instr[scroll + input_x + i] ? instr[scroll + input_x + i] : ' ');
                            }

                            input_x = strlen(instr) - scroll;
                        } else {
                            input_x--;
                        }

                        instr[scroll + input_x] = '\0';
                        mvwaddch(dialog, box_y, input_x + box_x, ' ');
                        wmove(dialog, box_y, input_x + box_x);
                        wrefresh(dialog);
                    }

                    continue;

                default:
                    if (key < 0x100 && isprint(key)) {
                        if (scroll + input_x < MAX_LEN) {
                            wattrset(dialog, dlg.inputbox.atr);
                            instr[scroll + input_x]     = key;
                            instr[scroll + input_x + 1] = '\0';

                            if (input_x == box_width - 1) {
                                scroll++;
                                wmove(dialog, box_y, box_x);

                                for (i = 0; i < box_width - 1; i++) {
                                    waddch(dialog, instr[scroll + i]);
                                }
                            } else {
                                wmove(dialog, box_y, input_x++ + box_x);
                                waddch(dialog, key);
                            }

                            wrefresh(dialog);
                        } else {
                            flash(); /* Alarm user about overflow */
                        }

                        continue;
                    }
            }
        }

        switch (key) {
            case 'O':
            case 'o':
                delwin(dialog);
                return 0;

            case 'H':
            case 'h':
                delwin(dialog);
                return 1;

            case KEY_UP:
            case KEY_LEFT:
                switch (button) {
                    case -1:
                        button = 1; /* Indicates "Cancel" button is selected */
                        print_buttons(dialog, height, width, 1);
                        break;

                    case 0:
                        button = -1; /* Indicates input box is selected */
                        print_buttons(dialog, height, width, 0);
                        wmove(dialog, box_y, box_x + input_x);
                        wrefresh(dialog);
                        break;

                    case 1:
                        button = 0; /* Indicates "OK" button is selected */
                        print_buttons(dialog, height, width, 0);
                        break;
                    default:
                        break;
                }

                break;

            case TAB:
            case KEY_DOWN:
            case KEY_RIGHT:
                /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (button) {
                    case -1:
                        button = 0; /* Indicates "OK" button is selected */
                        print_buttons(dialog, height, width, 0);
                        break;

                    case 0:
                        button = 1; /* Indicates "Cancel" button is selected */
                        print_buttons(dialog, height, width, 1);
                        break;

                    case 1:
                        button = -1; /* Indicates input box is selected */
                        print_buttons(dialog, height, width, 0);
                        wmove(dialog, box_y, box_x + input_x);
                        wrefresh(dialog);
                        break;
                    default:
                        break;
                }

                break;

            case ' ':
            case '\n':
                delwin(dialog);
                return (button == -1 ? 0 : button);

            case 'X':
            case 'x':
                key = KEY_ESC;
                break;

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
    return KEY_ESC; /* ESC pressed */
}
