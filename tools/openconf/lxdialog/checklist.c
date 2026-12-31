/**
 * @file tools/openconf/lxdialog/checklist.c
 * @brief 中文简要说明
 */
/*
 *  checklist.c -- implements the checklist box
 *  ORIGINAL AUTHOR: Savio Lam (lam836@cs.cuhk.hk)
 *     Stuart Herbert - S.Herbert@sheffield.ac.uk: radiolist extension
 *     Alessandro Rubini - rubini@ipvvis.unipv.it: merged the two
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
 * @file checklist.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器的勾选/单选列表（checklist / radiolist）控件实现
 *
 * @details 仅在构建期（`make menuconfig`）以 ncurses 运行，向 mconf 提供一个每项带 "(X)"/"( )"
 *          复选框、可滚动的条目列表。dialog_checklist() 的尺寸 height/width/list_height 由
 *          调用方固定传入，函数只校验屏幕是否够大；列表条目全部来自 dialog.h 的共享 item 链表
 *          （item_foreach()/item_set()/item_str()/item_is_tag('X')/item_is_selected()）。
 *          print_item() 用静态全局 `list_width`、`check_x`、`item_x` 排版单行并居中复选框，
 *          print_arrows() 画上下滚动箭头，print_buttons() 画底部 Select/Help 按钮。返回
 *          0 表示确认选中、1 表示 Help、KEY_ESC 退出、-ERRDISPLAYTOOSMALL 表示屏幕过小。
 */

#include "dialog.h"

static int list_width, check_x, item_x; /**< 列表区总宽、复选框列、条目文本列；由 dialog_checklist() 布局写入，供 print_item() 读取 */

/**
 * @brief 在列表窗口某行绘制一个可勾选条目
 *
 * @details 先用 `dlg.menubox` 属性把该行前 `list_width` 列补空格清除残留；再在 check_x 处
 *          以 selected 切换 `dlg.check`/`dlg.check_selected` 输出复选框 "(X)" 或 "( ")"
 *          （由 item_is_tag('X') 判选中态）；随后以 `dlg.tag`/`dlg.tag_selected` 打印
 *          item_str()[0] 作为快捷键首字母，余下文本以 `dlg.item`/`dlg.item_selected` 接在其后。
 *          selected 非 0 时把光标移到 (choice, check_x+1) 并 wrefresh。当前条目由 item 链表游标
 *          决定（调用前需 item_set()），并依赖静态全局 `list_width`、`check_x`、`item_x`。
 *
 * @param[in] win      列表子窗口
 * @param[in] choice   绘制行号（窗口内相对坐标）
 * @param[in] selected 非 0 表示当前高亮项
 *
 * @note 直接以 item_str()[0] 取首字符，假定条目串非空；`wrefresh` 返回值未检查——
 *       均属代码现状，本批仅登记不改。
 */
static void print_item(WINDOW *win, int choice, int selected)
{
    int i;

    /* Clear 'residue' of last item */
    wattrset(win, dlg.menubox.atr);
    wmove(win, choice, 0);

    for (i = 0; i < list_width; i++) {
        waddch(win, ' ');
    }

    wmove(win, choice, check_x);
    wattrset(win, selected ? dlg.check_selected.atr : dlg.check.atr);
    wprintw(win, "(%c)", item_is_tag('X') ? 'X' : ' ');

    wattrset(win, selected ? dlg.tag_selected.atr : dlg.tag.atr);
    mvwaddch(win, choice, item_x, item_str()[0]);
    wattrset(win, selected ? dlg.item_selected.atr : dlg.item.atr);
    waddstr(win, (char *)item_str() + 1);

    if (selected) {
        wmove(win, choice, check_x + 1);
        wrefresh(win);
    }
}

/**
 * @brief 绘制列表区上/下方的滚动指示箭头
 *
 * @details 与 menubox 版思路一致，差异在下箭头条件为 `height<item_no` 且
 *          `scroll+choice<item_no-1`（下方仍有未显示条目）：满足则画 `ACS_DARROW` 加 "(+)"，
 *          否则画四段 `ACS_HLINE`；上箭头仍按 `scroll>0` 决定 `ACS_UARROW` 加 "(-)" 或横线。
 *          调用前不保存/还原光标（与 menubox 版不同）。
 *
 * @param[in] win      对话框主窗口
 * @param[in] choice   当前高亮行（用于下箭头可见性判断）
 * @param[in] item_no  条目总数 item_count()
 * @param[in] scroll   当前顶部条目下标
 * @param[in] y        上箭头所在行（列表框顶）
 * @param[in] x        箭头所在列
 * @param[in] height   列表可见高度 list_height
 *
 * @note 所有 `wmove`/`waddch`/`waddstr` 返回值均未检查——属代码现状，本批仅登记不改。
 */
static void print_arrows(WINDOW *win, int choice, int item_no, int scroll, int y, int x, int height)
{
    wmove(win, y, x);

    if (scroll > 0) {
        wattrset(win, dlg.uarrow.atr);
        waddch(win, ACS_UARROW);
        waddstr(win, "(-)");
    } else {
        wattrset(win, dlg.menubox.atr);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
    }

    y = y + height + 1;
    wmove(win, y, x);

    if ((height < item_no) && (scroll + choice < item_no - 1)) {
        wattrset(win, dlg.darrow.atr);
        waddch(win, ACS_DARROW);
        waddstr(win, "(+)");
    } else {
        wattrset(win, dlg.menubox_border.atr);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
        waddch(win, ACS_HLINE);
    }
}

/**
 * @brief 在列表框底部绘制 Select / Help 两个按钮
 *
 * @details 按钮行 y=height-2，起始列 x=width/2-11，两按钮间隔 14 列，分别经 print_button()
 *          输出 "Select" 与 " Help "；selected(0/1) 决定哪个按钮处于激活色，末尾把光标移到
 *          该按钮首列 (y, x+1+14*selected) 并 wrefresh。
 *
 * @param[in] dialog   对话框主窗口
 * @param[in] height   对话框高度
 * @param[in] width    对话框宽度
 * @param[in] selected 当前激活按钮：0 Select、1 Help
 *
 * @note `wmove`/`wrefresh` 返回值未检查——属代码现状，本批仅登记不改。
 */
static void print_buttons(WINDOW *dialog, int height, int width, int selected)
{
    int x = width / 2 - 11;
    int y = height - 2;

    print_button(dialog, gettext("Select"), y, x, selected == 0);
    print_button(dialog, gettext(" Help "), y, x + 14, selected == 1);

    wmove(dialog, y, x + 1 + 14 * selected);
    wrefresh(dialog);
}

/**
 * @brief 弹出单选样式的勾选列表并阻塞等待按键
 *
 * @details 参数 height/width/list_height 由 mconf 固定传入（如 15/70/6），函数仅校验屏幕是否
 *          够大：`getmaxy(stdscr)<height+6` 或 `getmaxx(stdscr)<width+6` 即返回
 *          -ERRDISPLAYTOOSMALL。布局：`max_choice=MIN(list_height, item_count())`，对话框
 *          居中于 (COLS-width)/2、(LINES-height)/2，第 height-3 行画分隔线，列表区为 dialog 的
 *          subwin；`list_width=width-6`，先 item_foreach() 取最长条目（strlen+4）算出
 *          `check_x=(list_width-check_x)/2`、`item_x=check_x+4` 使复选框居中。choice 初值来自
 *          item_foreach()：tag 为 'X' 或 item_is_selected() 的条目行。主循环 wgetch(dialog)：
 *          按首字母 toupper 匹配跳转、上下/-/+ 移动高亮或滚动列表、左右/TAB 在 Select/Help
 *          间循环；正常返回前 delwin 两个窗口。
 *
 * @param[in] title       对话框标题，可为 NULL
 * @param[in] prompt      标题下方的自动换行说明文本
 * @param[in] height      对话框高度（含边框与按钮行）
 * @param[in] width       对话框宽度
 * @param[in] list_height 列表区可见行数
 *
 * @return 0=确认当前高亮项（选中态记入 item 链表，调用方再 item_activate_selected() 取回），
 *         1=Help（'h'/'?' 或焦点 Help 时回车/空格），KEY_ESC=ESC 或 'x'/'X' 退出，
 *         -ERRDISPLAYTOOSMALL=屏幕过小。
 *
 * @note `newwin()`/`subwin()`/`keypad()` 返回值均未判空；'h'/'?' 分支刻意 fall-through 到
 *       'S'/' '/'\n' 分支以复用选中并返回的逻辑——均属代码现状，本批仅登记不改。
 */
int dialog_checklist(const char *title, const char *prompt, int height, int width, int list_height)
{
    int     i, x, y, box_x, box_y;
    int     key = 0, button = 0, choice = 0, scroll = 0, max_choice;
    WINDOW *dialog, *list;

    /* which item to highlight */
    item_foreach()
    {
        if (item_is_tag('X')) {
            choice = item_n();
        }

        if (item_is_selected()) {
            choice = item_n();
            break;
        }
    }

do_resize:

    if (getmaxy(stdscr) < (height + 6)) {
        return -ERRDISPLAYTOOSMALL;
    }

    if (getmaxx(stdscr) < (width + 6)) {
        return -ERRDISPLAYTOOSMALL;
    }

    max_choice = MIN(list_height, item_count());

    /* center dialog box on screen */
    x          = (COLS - width) / 2;
    y          = (LINES - height) / 2;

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

    list_width = width - 6;
    box_y      = height - list_height - 5;
    box_x      = (width - list_width) / 2 - 1;

    /* create new window for the list */
    list       = subwin(dialog, list_height, list_width, y + box_y + 1, x + box_x + 1);

    keypad(list, TRUE);

    /* draw a box around the list items */
    draw_box(dialog, box_y, box_x, list_height + 2, list_width + 2, dlg.menubox_border.atr, dlg.menubox.atr);

    /* Find length of longest item in order to center checklist */
    check_x                = 0;
    item_foreach() check_x = MAX(check_x, strlen(item_str()) + 4);

    check_x                = (list_width - check_x) / 2;
    item_x                 = check_x + 4;

    if (choice >= list_height) {
        scroll = choice - list_height + 1;
        choice -= scroll;
    }

    /* Print the list */
    for (i = 0; i < max_choice; i++) {
        item_set(scroll + i);
        print_item(list, i, i == choice);
    }

    print_arrows(dialog, choice, item_count(), scroll, box_y, box_x + check_x + 5, list_height);

    print_buttons(dialog, height, width, 0);

    wnoutrefresh(dialog);
    wnoutrefresh(list);
    doupdate();

    while (key != KEY_ESC) {
        key = wgetch(dialog);

        for (i = 0; i < max_choice; i++) {
            item_set(i + scroll);

            if (toupper(key) == toupper(item_str()[0])) {
                break;
            }
        }

        if (i < max_choice || key == KEY_UP || key == KEY_DOWN || key == '+' || key == '-') {
            if (key == KEY_UP || key == '-') {
                if (!choice) {
                    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!scroll) {
                        continue;
                    }

                    /* Scroll list down */
                    if (list_height > 1) {
                        /* De-highlight current first item */
                        item_set(scroll);
                        print_item(list, 0, FALSE);
                        scrollok(list, TRUE);
                        wscrl(list, -1);
                        scrollok(list, FALSE);
                    }

                    scroll--;
                    item_set(scroll);
                    print_item(list, 0, TRUE);
                    print_arrows(dialog, choice, item_count(), scroll, box_y, box_x + check_x + 5, list_height);

                    wnoutrefresh(dialog);
                    wrefresh(list);

                    continue; /* wait for another key press */
                } else {
                    i = choice - 1;
                }
            } else if (key == KEY_DOWN || key == '+') {
                if (choice == max_choice - 1) {
                    if (scroll + choice >= item_count() - 1) {
                        continue;
                    }

                    /* Scroll list up */
                    if (list_height > 1) {
                        /* De-highlight current last item before scrolling up */
                        item_set(scroll + max_choice - 1);
                        print_item(list, max_choice - 1, FALSE);
                        scrollok(list, TRUE);
                        wscrl(list, 1);
                        scrollok(list, FALSE);
                    }

                    scroll++;
                    item_set(scroll + max_choice - 1);
                    print_item(list, max_choice - 1, TRUE);

                    print_arrows(dialog, choice, item_count(), scroll, box_y, box_x + check_x + 5, list_height);

                    wnoutrefresh(dialog);
                    wrefresh(list);

                    continue; /* wait for another key press */
                } else {
                    i = choice + 1;
                }
            }

            if (i != choice) {
                /* De-highlight current item */
                item_set(scroll + choice);
                print_item(list, choice, FALSE);
                /* Highlight new item */
                choice = i;
                item_set(scroll + choice);
                print_item(list, choice, TRUE);
                wnoutrefresh(dialog);
                wrefresh(list);
            }

            continue; /* wait for another key press */
        }

        switch (key) {
            case 'H':
            case 'h':
            case '?':
                button = 1;

            /* fall-through */
            case 'S':
            case 's':
            case ' ':
            case '\n':
                item_foreach() item_set_selected(0);
                item_set(scroll + choice);
                item_set_selected(1);
                delwin(list);
                delwin(dialog);
                return button;

            case TAB:
            case KEY_LEFT:
            case KEY_RIGHT:
                button = ((key == KEY_LEFT ? --button : ++button) < 0) ? 1 : (button > 1 ? 0 : button);

                print_buttons(dialog, height, width, button);
                wrefresh(dialog);
                break;

            case 'X':
            case 'x':
                key = KEY_ESC;
                break;

            case KEY_ESC:
                key = on_key_esc(dialog);
                break;

            case KEY_RESIZE:
                delwin(list);
                delwin(dialog);
                on_key_resize();
                goto do_resize;
            default:
                break;
        }

        /* Now, update everything... */
        doupdate();
    }

    delwin(list);
    delwin(dialog);
    return key; /* ESC pressed */
}
