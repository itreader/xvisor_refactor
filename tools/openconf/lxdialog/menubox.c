/**
 * @file tools/openconf/lxdialog/menubox.c
 * @brief 中文简要说明
 */
/*
 *  menubox.c -- implements the menu box
 *  ORIGINAL AUTHOR: Savio Lam (lam836@cs.cuhk.hk)
 *  MODIFIED FOR LINUX KERNEL CONFIG BY: William Roadcap (roadcapw@cfw.com)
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

/*
 *  Changes by Clifford Wolf (god@clifford.at)
 *  [ 1998-06-13 ]
 *    *)  A bugfix for the Page-Down problem
 *    *)  Formerly when I used Page Down and Page Up, the cursor would be set
 *        to the first position in the menu box.  Now lxdialog is a bit
 *        smarter and works more like other menu systems (just have a look at
 *        it).
 *    *)  Formerly if I selected something my scrolling would be broken because
 *        lxdialog is re-invoked by the Menuconfig shell script, can't
 *        remember the last scrolling position, and just sets it so that the
 *        cursor is at the bottom of the box.  Now it writes the temporary file
 *        lxdialog.scrltmp which contains this information. The file is
 *        deleted by lxdialog if the user leaves a submenu or enters a new
 *        one, but it would be nice if Menuconfig could make another "rm -f"
 *        just to be sure.  Just try it out - you will recognise a difference!
 *  [ 1998-06-14 ]
 *    *)  Now lxdialog is crash-safe against broken "lxdialog.scrltmp" files
 *        and menus change their size on the fly.
 *    *)  If for some reason the last scrolling position is not saved by
 *        lxdialog, it sets the scrolling so that the selected item is in the
 *        middle of the menu box, not at the bottom.
 * 02 January 1999, Michael Elizabeth Chastain (mec@shout.net)
 * Reset 'scroll' to 0 if the value from lxdialog.scrltmp is bogus.
 * This fixes a bug in Menuconfig where using ' ' to descend into menus
 * would leave mis-synchronized lxdialog.scrltmp files lying around,
 * fscanf would read in 'scroll', and eventually that value would get used.
 */

/**
 * @file menubox.c
 * @author Savio Lam (lam836@cs.cuhk.hk)
 * @brief openconf 配置器的菜单框（menu box）控件实现
 *
 * @details 仅在构建期（`make menuconfig`）以 ncurses 运行，向 mconf 提供一个可滚动、
 *          带 Select/Exit/Help 三按钮的选项菜单。dialog_menu() 依据 `getmaxy(stdscr)` /
 *          `getmaxx(stdscr)` 计算整屏尺寸，再扣除 `height-4`、`width-5`、
 *          `menu_height=height-10` 等边距，并把分隔线画在第 `height-3` 行；列表条目全部
 *          来自 dialog.h 的共享 item 链表（item_count()/item_set()/item_str()/item_data()/
 *          item_is_tag()）。do_print_item() 用静态全局 `menu_width`、`item_x` 排版单行，
 *          print_arrows() 画上下滚动箭头，print_buttons() 画底部按钮。返回值为 mconf
 *          解释的动作码：0 进入、1 Exit、2 Help、3/4/5 置 yes/no/module、6 空格切换、
 *          7 搜索，KEY_ESC 退出，-ERRDISPLAYTOOSMALL 表示屏幕过小。
 */

#include "dialog.h"

static int menu_width, item_x; /**< 菜单区总宽与首列偏移；由 dialog_menu() 布局写入，供 do_print_item() 读取 */

/**
 * @brief 在菜单窗口的指定行绘制一个条目
 *
 * @details 先把 item 文本截断复制到本地缓冲 `menu_item`（长度 `menu_width - item_x`），
 *          用 first_alpha() 在排除 "YyNnMmHh" 后定位快捷键字符列 j；随后按 selected 在
 *          `dlg.item` 与 `dlg.item_selected` 间切换属性输出整行，hotkey 非 0 时再单独高亮
 *          第 j 列的快捷键字符，选中时把光标移到 (line_y, item_x+1)。行首用 wclrtoeol()
 *          （非 OLD_NCURSES）或逐格补空格清除上一个条目的残留。`menu_width`、`item_x` 取自
 *          本文件静态全局，须在 dialog_menu() 布局后才有意义。
 *
 * @param[in] win      目标菜单子窗口
 * @param[in] item     待显示的条目文本
 * @param[in] line_y   绘制行号（窗口内相对坐标）
 * @param[in] selected 非 0 表示该行为当前高亮项
 * @param[in] hotkey   非 0 表示高亮快捷键首字母
 *
 * @note 依赖静态全局 `menu_width`、`item_x`，strncpy 会在超宽处截断；`malloc` 返回值未判空，
 *       `wrefresh` 返回值被忽略——均属代码现状，本批仅登记不改。
 */
static void do_print_item(WINDOW *win, const char *item, int line_y, int selected, int hotkey)
{
    int   j;
    char *menu_item = malloc(menu_width + 1);

    strncpy(menu_item, item, menu_width - item_x);
    menu_item[menu_width - item_x] = '\0';
    j                              = first_alpha(menu_item, "YyNnMmHh");

    /* Clear 'residue' of last item */
    wattrset(win, dlg.menubox.atr);
    wmove(win, line_y, 0);
#if OLD_NCURSES
    {
        int i;

        for (i = 0; i < menu_width; i++) {
            waddch(win, ' ');
        }
    }
#else
    wclrtoeol(win);
#endif
    wattrset(win, selected ? dlg.item_selected.atr : dlg.item.atr);
    mvwaddstr(win, line_y, item_x, menu_item);

    if (hotkey) {
        wattrset(win, selected ? dlg.tag_key_selected.atr : dlg.tag_key.atr);
        mvwaddch(win, line_y, item_x + j, menu_item[j]);
    }

    if (selected) {
        wmove(win, line_y, item_x + 1);
    }

    free(menu_item);
    wrefresh(win);
}

#define print_item(index, choice, selected)                                                                                                          \
    do {                                                                                                                                             \
        item_set(index);                                                                                                                             \
        do_print_item(menu, item_str(), choice, selected, !item_is_tag(':'));                                                                        \
    } while (0)

/**
 * @brief 绘制菜单区上/下方的滚动指示箭头
 *
 * @details 在 (y, x) 处输出上箭头：`scroll>0` 时画 `ACS_UARROW` 加 "(-)"，否则画四段
 *          `ACS_HLINE`；再移到 (y+height+1) 处输出下箭头：当 `height<item_no` 且
 *          `scroll+height<item_no`（下方仍有未显示条目）时画 `ACS_DARROW` 加 "(+)"，
 *          否则画 `ACS_HLINE`。进入前用 getyx() 记录、结束时 wmove() 还原光标，并两次
 *          wrefresh 刷新。
 *
 * @param[in] win     对话框主窗口（非菜单子窗口）
 * @param[in] item_no 条目总数 item_count()
 * @param[in] scroll  当前列表顶部对应的条目下标
 * @param[in] y       上箭头所在行（列表框顶）
 * @param[in] x       箭头所在列
 * @param[in] height  列表可见高度 menu_height
 *
 * @note `wmove`/`wrefresh` 返回值均未检查——属代码现状，本批仅登记不改。
 */
static void print_arrows(WINDOW *win, int item_no, int scroll, int y, int x, int height)
{
    int cur_y, cur_x;

    getyx(win, cur_y, cur_x);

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
    wrefresh(win);

    if ((height < item_no) && (scroll + height < item_no)) {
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

    wmove(win, cur_y, cur_x);
    wrefresh(win);
}

/**
 * @brief 在菜单框底部绘制 Select / Exit / Help 三个按钮
 *
 * @details 按钮行 y=height-2，起始列 x=width/2-16，三按钮间隔 12 列，分别经 print_button()
 *          输出 "Select"、" Exit "、" Help "；selected(0/1/2) 决定哪个按钮处于激活色，
 *          最后把光标移到该按钮首列 (y, x+1+12*selected) 并 wrefresh。
 *
 * @param[in] win      对话框主窗口
 * @param[in] height   对话框高度
 * @param[in] width    对话框宽度
 * @param[in] selected 当前激活按钮：0 Select、1 Exit、2 Help
 *
 * @note `wmove`/`wrefresh` 返回值未检查——属代码现状，本批仅登记不改。
 */
static void print_buttons(WINDOW *win, int height, int width, int selected)
{
    int x = width / 2 - 16;
    int y = height - 2;

    print_button(win, gettext("Select"), y, x, selected == 0);
    print_button(win, gettext(" Exit "), y, x + 12, selected == 1);
    print_button(win, gettext(" Help "), y, x + 24, selected == 2);

    wmove(win, y, x + 1 + 12 * selected);
    wrefresh(win);
}

/**
 * @brief 让菜单窗口滚动 n 行并同步滚动计数
 *
 * @details 临时打开 scrollok 后用 wscrl(win, n) 滚动（n 可为负表示向下回滚），再把
 *          `*scroll` 增加 n 并 wrefresh；scrollok 在前后成对开关，避免影响后续绘制。
 *
 * @param[in]     win    菜单子窗口
 * @param[in,out] scroll 指向当前顶部条目下标的指针，滚动后按其更新
 * @param[in]     n      滚动行数，正数上移、负数下移
 *
 * @note `scrollok`/`wscrl`/`wrefresh` 返回值均未检查——属代码现状，本批仅登记不改。
 */
static void do_scroll(WINDOW *win, int *scroll, int n)
{
    /* Scroll menu up */
    scrollok(win, TRUE);
    wscrl(win, n);
    scrollok(win, FALSE);
    *scroll = *scroll + n;
    wrefresh(win);
}

/**
 * @brief 弹出可滚动的选项菜单并阻塞等待用户按键
 *
 * @details 流程：
 *          - `do_resize:` 标签在每次进入或 KEY_RESIZE 后重算布局：height=getmaxy(stdscr)、
 *            width=getmaxx(stdscr)，小于 15 行 × 65 列直接返回 -ERRDISPLAYTOOSMALL；随后
 *          `height-=4`、`width-=5`、`menu_height=height-10`，`max_choice` 取 `MIN(menu_height, item_count())`；
 *          对话框居中于 (COLS-width)/2、(LINES-height)/2，第 height-3 行画分隔线。
 *          - 菜单区为 dialog 的 subwin，`menu_width=width-6`；`item_x` 在 `menu_width>=80` 时取
 *            (menu_width-70)/2 否则 4；先经 item_foreach() 用 `selected`（条目的 data 指针，与
 *            item_data() 比较）定位默认 choice，再据 `*s_scroll` 恢复上次滚动位置并把 choice
 *            折算到可见区。
 *          - 主循环 wgetch(menu)：可打印字母按 first_alpha() 在各可见条目里匹配快捷键跳转；
 *            上下/-/+ 与 PageUp/PageDown 移动高亮并 do_scroll；左右/TAB 在 Select/Exit/Help
 *            三按钮间循环；'h'/'?' 置 button=2 后 fall-through 到回车分支返回。
 *          - 每次正常退出前把最终 scroll 写回 `*s_scroll`，并 item_set_selected(1) 标记选中项，
 *            供 mconf 下次进入同一菜单时恢复。
 *
 * @param[in]     title    对话框标题，可为 NULL
 * @param[in]     prompt   标题下方的自动换行说明文本
 * @param[in]     selected 当前条目对应的 data 指针，用于高亮默认项（与 item_data() 比较）
 * @param[in,out] s_scroll 读写上次滚动位置：进入时读取、返回时写回
 *
 * @return mconf 解释的动作码：0=进入/确认选中项，1=Exit，2=Help（'h'/'?' 或焦点 Help 时回车），
 *         3='y'/'s' 置 yes、4='n' 置 no、5='m' 置 module、6=空格切换/进入、7='/' 搜索，
 *         KEY_ESC=ESC 或 'e'/'x' 退出，-ERRDISPLAYTOOSMALL=屏幕过小。
 *
 * @note `newwin()`/`subwin()`/`keypad()` 返回值均未判空；`do_resize:` 由 KEY_RESIZE 经 goto
 *       复用，跳转后局部变量未全部重置；'h'/'?' 分支刻意 fall-through 复用回车返回逻辑——
 *       均属代码现状，本批仅登记不改。
 */
int dialog_menu(const char *title, const char *prompt, const void *selected, int *s_scroll)
{
    int     i, j, x, y, box_x, box_y;
    int     height, width, menu_height;
    int     key = 0, button = 0, scroll = 0, choice = 0;
    int     first_item = 0, max_choice;
    WINDOW *dialog, *menu;

do_resize:
    height = getmaxy(stdscr);
    width  = getmaxx(stdscr);

    if (height < 15 || width < 65) {
        return -ERRDISPLAYTOOSMALL;
    }

    height -= 4;
    width -= 5;
    menu_height = height - 10;

    max_choice  = MIN(menu_height, item_count());

    /* center dialog box on screen */
    x           = (COLS - width) / 2;
    y           = (LINES - height) / 2;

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
    wbkgdset(dialog, dlg.dialog.atr & A_COLOR);
    waddch(dialog, ACS_RTEE);

    print_title(dialog, title, width);

    wattrset(dialog, dlg.dialog.atr);
    print_autowrap(dialog, prompt, width - 2, 1, 3);

    menu_width = width - 6;
    box_y      = height - menu_height - 5;
    box_x      = (width - menu_width) / 2 - 1;

    /* create new window for the menu */
    menu       = subwin(dialog, menu_height, menu_width, y + box_y + 1, x + box_x + 1);
    keypad(menu, TRUE);

    /* draw a box around the menu items */
    draw_box(dialog, box_y, box_x, menu_height + 2, menu_width + 2, dlg.menubox_border.atr, dlg.menubox.atr);

    if (menu_width >= 80) {
        item_x = (menu_width - 70) / 2;
    } else {
        item_x = 4;
    }

    /* Set choice to default item */

    item_foreach() if (selected && (selected == item_data())) choice = item_n();

    /* get the saved scroll info */
    scroll                                                           = *s_scroll;

    if ((scroll <= choice) && (scroll + max_choice > choice) && (scroll >= 0) && (scroll + max_choice <= item_count())) {
        first_item = scroll;
        choice     = choice - scroll;
    } else {
        scroll = 0;
    }

    if ((choice >= max_choice)) {
        if (choice >= item_count() - max_choice / 2) {
            scroll = first_item = item_count() - max_choice;
        } else {
            scroll = first_item = choice - max_choice / 2;
        }

        choice = choice - scroll;
    }

    /* Print the menu */
    for (i = 0; i < max_choice; i++) {
        print_item(first_item + i, i, i == choice);
    }

    wnoutrefresh(menu);

    print_arrows(dialog, item_count(), scroll, box_y, box_x + item_x + 1, menu_height);

    print_buttons(dialog, height, width, 0);
    wmove(menu, choice, item_x + 1);
    wrefresh(menu);

    while (key != KEY_ESC) {
        key = wgetch(menu);

        if (key < 256 && isalpha(key)) {
            key = tolower(key);
        }

        if (strchr("ynmh", key)) {
            i = max_choice;
        } else {
            for (i = choice + 1; i < max_choice; i++) {
                item_set(scroll + i);
                j = first_alpha(item_str(), "YyNnMmHh");

                if (key == tolower(item_str()[j])) {
                    break;
                }
            }

            if (i == max_choice) {
                for (i = 0; i < max_choice; i++) {
                    item_set(scroll + i);
                    j = first_alpha(item_str(), "YyNnMmHh");

                    if (key == tolower(item_str()[j])) {
                        break;
                    }
                }
            }
        }

        if (i < max_choice || key == KEY_UP || key == KEY_DOWN || key == '-' || key == '+' || key == KEY_PPAGE || key == KEY_NPAGE) {
            /* Remove highligt of current item */
            print_item(scroll + choice, choice, FALSE);

            if (key == KEY_UP || key == '-') {
                if (choice < 2 && scroll) {
                    /* Scroll menu down */
                    do_scroll(menu, &scroll, -1);

                    print_item(scroll, 0, FALSE);
                } else {
                    choice = MAX(choice - 1, 0);
                }

            } else if (key == KEY_DOWN || key == '+') {
                print_item(scroll + choice, choice, FALSE);

                if ((choice > max_choice - 3) && (scroll + max_choice < item_count())) {
                    /* Scroll menu up */
                    do_scroll(menu, &scroll, 1);

                    print_item(scroll + max_choice - 1, max_choice - 1, FALSE);
                } else {
                    choice = MIN(choice + 1, max_choice - 1);
                }

            } else if (key == KEY_PPAGE) {
                scrollok(menu, TRUE);

                for (i = 0; (i < max_choice); i++) {
                    if (scroll > 0) {
                        do_scroll(menu, &scroll, -1);
                        print_item(scroll, 0, FALSE);
                    } else {
                        if (choice > 0) {
                            choice--;
                        }
                    }
                }

            } else if (key == KEY_NPAGE) {
                for (i = 0; (i < max_choice); i++) {
                    if (scroll + max_choice < item_count()) {
                        do_scroll(menu, &scroll, 1);
                        print_item(scroll + max_choice - 1, max_choice - 1, FALSE);
                    } else {
                        if (choice + 1 < max_choice) {
                            choice++;
                        }
                    }
                }
            } else {
                choice = i;
            }

            print_item(scroll + choice, choice, TRUE);

            print_arrows(dialog, item_count(), scroll, box_y, box_x + item_x + 1, menu_height);

            wnoutrefresh(dialog);
            wrefresh(menu);

            continue; /* wait for another key press */
        }

        switch (key) {
            case KEY_LEFT:
            case TAB:
            case KEY_RIGHT:
                button = ((key == KEY_LEFT ? --button : ++button) < 0) ? 2 : (button > 2 ? 0 : button);

                print_buttons(dialog, height, width, button);
                wrefresh(menu);
                break;

            case ' ':
            case 's':
            case 'y':
            case 'n':
            case 'm':
            case '/':
                /* save scroll info */
                *s_scroll = scroll;
                delwin(menu);
                delwin(dialog);
                item_set(scroll + choice);
                item_set_selected(1);

                /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (key) {
                    case 's':
                        return 3;

                    case 'y':
                        return 3;

                    case 'n':
                        return 4;

                    case 'm':
                        return 5;

                    case ' ':
                        return 6;

                    case '/':
                        return 7;
                    default:
                        break;
                }

                return 0;

            case 'h':
            case '?':
                button = 2;

            case '\n':
                *s_scroll = scroll;
                delwin(menu);
                delwin(dialog);
                item_set(scroll + choice);
                item_set_selected(1);
                return button;

            case 'e':
            case 'x':
                key = KEY_ESC;
                break;

            case KEY_ESC:
                key = on_key_esc(menu);
                break;

            case KEY_RESIZE:
                on_key_resize();
                delwin(menu);
                delwin(dialog);
                goto do_resize;
            default:
                break;
        }
    }

    delwin(menu);
    delwin(dialog);
    return key; /* ESC pressed */
}
