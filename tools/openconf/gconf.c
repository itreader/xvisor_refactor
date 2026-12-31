/**
 * @file tools/openconf/gconf.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002-2003 Romain Lievin <roms@tilp.info>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file gconf.c
 * @author Romain Lievin (roms@tilp.info)
 * @brief OpenConf 的 GTK+ 2 图形化配置前端（gconf，历史名 gkc）
 *
 * @details 构建期主机侧工具：`#include` 了 `images.c` 的 XPM 图标数组与 openconf/kconfig
 * 核心（`conf`/`menu`/`symbol`/`expr`），通过 Glade 加载 `gconf.glade` 界面，把当前配置的
 * 菜单/符号树渲染为两份 `GtkTreeStore`：左树 tree1 仅在 SPLIT 视图用于导航，右树 tree2
 * 承载选项编辑。所有界面回调遵循 `on_<控件名>_<信号名>` 命名约定，由
 * `glade_xml_signal_autoconnect()` 在 `init_main_window()` 中统一挂接；`COL_*` 枚举定义
 * 两棵树共用的 15 个模型列索引。用户修改经由 `sym_set_*_value()` 写回 kconfig 数据结构，
 * 再按 SINGLE/SPLIT/FULL 三种视图模式用 `update_tree()`/`display_tree()`/`display_list()`
 * 同步到模型。
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "images.c"
#include "openconf.h"

#include <gdk/gdkkeysyms.h>
#include <glade/glade.h>
#include <glib.h>
#include <gtk/gtk.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// #define DEBUG

enum {
    SINGLE_VIEW,
    SPLIT_VIEW,
    FULL_VIEW
};

static gint     view_mode  = FULL_VIEW;
static gboolean show_name  = TRUE;
static gboolean show_range = TRUE;
static gboolean show_value = TRUE;
static gboolean show_all   = FALSE;
static gboolean show_debug = FALSE;
static gboolean resizeable = FALSE;

GtkWidget *main_wnd        = NULL;
GtkWidget *tree1_w         = NULL;  // left  frame
GtkWidget *tree2_w         = NULL;  // right frame
GtkWidget *text_w          = NULL;
GtkWidget *hpaned          = NULL;
GtkWidget *vpaned          = NULL;
GtkWidget *back_btn        = NULL;
GtkWidget *save_btn        = NULL;
GtkWidget *save_menu_item  = NULL;

GtkTextTag *tag1, *tag2;
GdkColor    color;

GtkTreeStore       *tree1, *tree2, *tree;
GtkTreeModel       *model1, *model2;
static GtkTreeIter *parents[256];
static gint         indent;

static struct menu *current;  // current node for SINGLE view
static struct menu *browsed;  // browsed node for SPLIT view

enum {
    COL_OPTION,
    COL_NAME,
    COL_NO,
    COL_MOD,
    COL_YES,
    COL_VALUE,
    COL_MENU,
    COL_COLOR,
    COL_EDIT,
    COL_PIXBUF,
    COL_PIXVIS,
    COL_BTNVIS,
    COL_BTNACT,
    COL_BTNINC,
    COL_BTNRAD,
    COL_NUMBER
};

static void    display_list(void);
static void    display_tree(struct menu *menu);
static void    display_tree_part(void);
static void    update_tree(struct menu *src, GtkTreeIter *dst);
static void    set_node(GtkTreeIter *node, struct menu *menu, gchar **row);
static gchar **fill_row(struct menu *menu);
static void    conf_changed(void);

/* Helping/Debugging Functions */

/**
 * @brief 将符号类型枚举值转换为调试用字符串
 *
 * @details 依次比对 `enum symbol_type` 取值并映射为文本：`S_UNKNOWN`→"unknown"、
 * `S_BOOLEAN`→"boolean"、`S_TRISTATE`→"tristate"、`S_INT`→"int"、`S_HEX`→"hex"、
 * `S_STRING`→"string"、`S_OTHER`→"other"；定义 `DEBUG` 宏时同时打印到标准输出。
 * 仅在 `display_tree()` 的调试分支中被调用。
 *
 * @param[in] val 符号类型枚举值（取自 `sym->type`）
 * @return 共享静态缓冲区（256 字节）中的字符串；`val` 不匹配任何已知类型时为空串，
 *         非线程安全，且会被下一次调用覆盖
 */
const char *dbg_print_stype(int val)
{
    static char buf[256];

    bzero(buf, 256);

    if (val == S_UNKNOWN) {
        strcpy(buf, "unknown");
    }

    if (val == S_BOOLEAN) {
        strcpy(buf, "boolean");
    }

    if (val == S_TRISTATE) {
        strcpy(buf, "tristate");
    }

    if (val == S_INT) {
        strcpy(buf, "int");
    }

    if (val == S_HEX) {
        strcpy(buf, "hex");
    }

    if (val == S_STRING) {
        strcpy(buf, "string");
    }

    if (val == S_OTHER) {
        strcpy(buf, "other");
    }

#ifdef DEBUG
    printf("%s", buf);
#endif

    return buf;
}

/**
 * @brief 将符号标志位集合转换为以斜杠分隔的调试字符串
 *
 * @details 逐位检测 `SYMBOL_CONST`/`SYMBOL_CHECK`/`SYMBOL_CHOICE`/`SYMBOL_CHOICEVAL`/
 * `SYMBOL_VALID`/`SYMBOL_OPTIONAL`/`SYMBOL_WRITE`/`SYMBOL_CHANGED`/`SYMBOL_AUTO`，
 * 命中的名称以 "/" 分隔追加进缓冲区，最后截去末尾多余的 "/"。
 * 仅在 `display_tree()` 的调试分支中被调用。
 *
 * @param[in] val 符号标志位集合（取自 `sym->flags`）
 * @return 共享静态缓冲区（256 字节）中的字符串；非线程安全，会被下一次调用覆盖
 *
 * @note 当 `val` 为 0（未命中任何已知标志位）时，`buf[strlen(buf) - 1] = '\0'` 会越界
 *       写入 `buf[-1]`，属未定义行为；属代码现状，本批仅登记不改。
 */
const char *dbg_print_flags(int val)
{
    static char buf[256];

    bzero(buf, 256);

    if (val & SYMBOL_CONST) {
        strcat(buf, "const/");
    }

    if (val & SYMBOL_CHECK) {
        strcat(buf, "check/");
    }

    if (val & SYMBOL_CHOICE) {
        strcat(buf, "choice/");
    }

    if (val & SYMBOL_CHOICEVAL) {
        strcat(buf, "choiceval/");
    }

    if (val & SYMBOL_VALID) {
        strcat(buf, "valid/");
    }

    if (val & SYMBOL_OPTIONAL) {
        strcat(buf, "optional/");
    }

    if (val & SYMBOL_WRITE) {
        strcat(buf, "write/");
    }

    if (val & SYMBOL_CHANGED) {
        strcat(buf, "changed/");
    }

    if (val & SYMBOL_AUTO) {
        strcat(buf, "auto/");
    }

    buf[strlen(buf) - 1] = '\0';
#ifdef DEBUG
    printf("%s", buf);
#endif

    return buf;
}

/**
 * @brief 将属性类型枚举值转换为调试用字符串
 *
 * @details 依次比对 `enum prop_type` 取值并映射为文本：`P_UNKNOWN`→"unknown"、
 * `P_PROMPT`→"prompt"、`P_COMMENT`→"comment"、`P_MENU`→"menu"、
 * `P_DEFAULT`→"default"、`P_CHOICE`→"choice"；定义 `DEBUG` 宏时同时打印。
 * 仅在 `display_tree()` 的调试分支中被调用。
 *
 * @param[in] val 属性类型枚举值（取自 `prop->type`）
 * @return 共享静态缓冲区（256 字节）中的字符串；不匹配任何已知类型时为空串，
 *         非线程安全，会被下一次调用覆盖
 */
const char *dbg_print_ptype(int val)
{
    static char buf[256];

    bzero(buf, 256);

    if (val == P_UNKNOWN) {
        strcpy(buf, "unknown");
    }

    if (val == P_PROMPT) {
        strcpy(buf, "prompt");
    }

    if (val == P_COMMENT) {
        strcpy(buf, "comment");
    }

    if (val == P_MENU) {
        strcpy(buf, "menu");
    }

    if (val == P_DEFAULT) {
        strcpy(buf, "default");
    }

    if (val == P_CHOICE) {
        strcpy(buf, "choice");
    }

#ifdef DEBUG
    printf("%s", buf);
#endif

    return buf;
}

/**
 * @brief 用内嵌 XPM 图像替换 glade 工具栏按钮的图标
 *
 * @details 先用 `gdk_pixmap_create_from_xpm_d()` 从 XPM 数据行数组构建位图与掩码
 * （背景色取 `style` 的常规态底色），再包装成 `GtkImage` 并调用
 * `gtk_tool_button_set_icon_widget()` 替换 glade 控件 `btn_name` 的图标部件。
 * 当前由 `init_main_window()` 用于 button4/5/6（单视图/分栏/完整视图切换图标）。
 *
 * @param[in] xml      已加载的 `GladeXML` 界面对象
 * @param[in] window   目标窗口可绘制区，用于 XPM 颜色深度转换
 * @param[in] style    主窗口 `GtkStyle`，提供常规状态背景色
 * @param[in] btn_name glade 文件中工具按钮的控件名（如 "button4"）
 * @param[in] xpm      XPM 数据行数组（来自 `images.c` 的 `xpm_*` 数组）
 */
void replace_button_icon(GladeXML *xml, GdkDrawable *window, GtkStyle *style, gchar *btn_name, gchar **xpm)
{
    GdkPixmap     *pixmap;
    GdkBitmap     *mask;
    GtkToolButton *button;
    GtkWidget     *image;

    pixmap = gdk_pixmap_create_from_xpm_d(window, &mask, &style->bg[GTK_STATE_NORMAL], xpm);

    button = GTK_TOOL_BUTTON(glade_xml_get_widget(xml, btn_name));
    image  = gtk_image_new_from_pixmap(pixmap, mask);
    gtk_widget_show(image);
    gtk_tool_button_set_icon_widget(button, image);
}

/* Main Window Initialization */
/**
 * @brief 加载 glade 界面并缓存全局控件、挂接全部 `on_*` 信号回调
 *
 * @details `glade_xml_new()` 以 "window1" 为主控件加载 `glade_file`；
 * `glade_xml_signal_autoconnect()` 按 `on_<控件名>_<信号名>` 命名约定把本文件中的
 * 菜单/工具栏/树视图回调批量接到 glade 信号上。随后：缓存 main_wnd/hpaned/vpaned/
 * tree1_w/tree2_w/text_w/back_btn/save_btn/save_menu_item 等全局控件；按
 * show_name/show_range/show_value 初始化"显示"菜单勾选项；用
 * `conf_set_changed_callback(conf_changed)` 注册配置变脏回调；替换视图切换按钮图标
 * （`replace_button_icon`）；为底部帮助区 textview3 创建 `tag1`（红色加粗）与 `tag2`；
 * 读取 `OPENCONF_PROJECT`/`OPENCONF_VERSION` 环境变量（缺省用 `openconf_const.h` 的
 * 默认值）拼接窗口标题并显示主窗口。
 *
 * @param[in] glade_file `main()` 中解析出的 gconf.glade 文件绝对路径
 */
void init_main_window(const gchar *glade_file)
{
    GladeXML      *xml;
    GtkWidget     *widget;
    GtkTextBuffer *txtbuf;
    char           title[256], *name, *version;
    GtkStyle      *style;

    xml = glade_xml_new(glade_file, "window1", NULL);

    if (!xml) {
        g_error(_("GUI loading failed !\n"));
    }

    glade_xml_signal_autoconnect(xml);

    main_wnd = glade_xml_get_widget(xml, "window1");
    hpaned   = glade_xml_get_widget(xml, "hpaned1");
    vpaned   = glade_xml_get_widget(xml, "vpaned1");
    tree1_w  = glade_xml_get_widget(xml, "treeview1");
    tree2_w  = glade_xml_get_widget(xml, "treeview2");
    text_w   = glade_xml_get_widget(xml, "textview3");

    back_btn = glade_xml_get_widget(xml, "button1");
    gtk_widget_set_sensitive(back_btn, FALSE);

    widget = glade_xml_get_widget(xml, "show_name1");
    gtk_check_menu_item_set_active((GtkCheckMenuItem *)widget, show_name);

    widget = glade_xml_get_widget(xml, "show_range1");
    gtk_check_menu_item_set_active((GtkCheckMenuItem *)widget, show_range);

    widget = glade_xml_get_widget(xml, "show_data1");
    gtk_check_menu_item_set_active((GtkCheckMenuItem *)widget, show_value);

    save_btn       = glade_xml_get_widget(xml, "button3");
    save_menu_item = glade_xml_get_widget(xml, "save1");
    conf_set_changed_callback(conf_changed);

    style  = gtk_widget_get_style(main_wnd);
    widget = glade_xml_get_widget(xml, "toolbar1");

#if 0 /* Use stock Gtk icons instead */
    replace_button_icon(xml, main_wnd->window, style,
                        "button1", (gchar **) xpm_back);
    replace_button_icon(xml, main_wnd->window, style,
                        "button2", (gchar **) xpm_load);
    replace_button_icon(xml, main_wnd->window, style,
                        "button3", (gchar **) xpm_save);
#endif
    replace_button_icon(xml, main_wnd->window, style, "button4", (gchar **)xpm_single_view);
    replace_button_icon(xml, main_wnd->window, style, "button5", (gchar **)xpm_split_view);
    replace_button_icon(xml, main_wnd->window, style, "button6", (gchar **)xpm_tree_view);

#if 0

    switch (view_mode) {
    case SINGLE_VIEW:
        widget = glade_xml_get_widget(xml, "button4");
        g_signal_emit_by_name(widget, "clicked");
        break;

    case SPLIT_VIEW:
        widget = glade_xml_get_widget(xml, "button5");
        g_signal_emit_by_name(widget, "clicked");
        break;

    case FULL_VIEW:
        widget = glade_xml_get_widget(xml, "button6");
        g_signal_emit_by_name(widget, "clicked");
        break;
    default:
break;
}

#endif
    txtbuf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_w));
    tag1   = gtk_text_buffer_create_tag(txtbuf, "mytag1", "foreground", "red", "weight", PANGO_WEIGHT_BOLD, NULL);
    tag2   = gtk_text_buffer_create_tag(
        txtbuf, "mytag2",
        /*"style", PANGO_STYLE_OBLIQUE, */
        NULL);

    name = getenv(OPENCONF_PROJECT_ENVNAME);

    if (!name) {
        name = OPENCONF_PROJECT_DEFAULT;
    }

    version = getenv(OPENCONF_VERSION_ENVNAME);

    if (!version) {
        version = OPENCONF_VERSION_DEFAULT;
    }

    sprintf(title, _("%s v%s Configuration"), name, version);
    gtk_window_set_title(GTK_WINDOW(main_wnd), title);

    gtk_widget_show(main_wnd);
}

/**
 * @brief 创建左右两棵树的 `GtkTreeStore` 并预分配父节点迭代器栈
 *
 * @details 按 `COL_*` 枚举顺序声明 15 列类型（6 个 `G_TYPE_STRING` 文本列、
 * `COL_MENU` 的 `G_TYPE_POINTER`、`COL_COLOR` 的 `GDK_TYPE_COLOR`、
 * `COL_PIXBUF` 的 `GDK_TYPE_PIXBUF` 及其余 `G_TYPE_BOOLEAN` 可见性/可编辑标志列）
 * 分别构建 tree1 与 tree2；`tree` 全局指针与 `tree2` 绑定为同一存储（初始 FULL 视图
 * 直接绘入右树）。同时为 `display_tree()`/`place_node()` 的递归缩进栈分配
 * `parents[1..255]` 迭代器（`parents[0]` 置 NULL 表示根节点）。
 * 须在 `init_main_window()` 之后、`init_left_tree()`/`init_right_tree()` 之前调用。
 */
void init_tree_model(void)
{
    gint i;

    tree = tree2 = gtk_tree_store_new(
        COL_NUMBER, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_POINTER, GDK_TYPE_COLOR,
        G_TYPE_BOOLEAN, GDK_TYPE_PIXBUF, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    model2 = GTK_TREE_MODEL(tree2);

    for (parents[0] = NULL, i = 1; i < 256; i++) {
        parents[i] = (GtkTreeIter *)g_malloc(sizeof(GtkTreeIter));
    }

    tree1 = gtk_tree_store_new(
        COL_NUMBER, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_POINTER, GDK_TYPE_COLOR,
        G_TYPE_BOOLEAN, GDK_TYPE_PIXBUF, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    model1 = GTK_TREE_MODEL(tree1);
}

/**
 * @brief 配置左框架树视图 treeview1（仅 SPLIT 视图使用）
 *
 * @details 绑定 `model1`，只建一个标题为 "Options" 的列：toggle 渲染器绑定
 * COL_BTNACT/COL_BTNINC/COL_BTNVIS/COL_BTNRAD 四个属性，文本渲染器绑定
 * COL_OPTION 与 COL_COLOR（前景色）。选择模式为单选，最后 `gtk_widget_realize()`
 * 提前 realize 以便后续操作窗口。单击/双击由
 * `on_treeview1_button_press_event()`（glade "button-press-event"）处理。
 */
void init_left_tree(void)
{
    GtkTreeView       *view = GTK_TREE_VIEW(tree1_w);
    GtkCellRenderer   *renderer;
    GtkTreeSelection  *sel;
    GtkTreeViewColumn *column;

    gtk_tree_view_set_model(view, model1);
    gtk_tree_view_set_headers_visible(view, TRUE);
    gtk_tree_view_set_rules_hint(view, FALSE);

    column = gtk_tree_view_column_new();
    gtk_tree_view_append_column(view, column);
    gtk_tree_view_column_set_title(column, _("Options"));

    renderer = gtk_cell_renderer_toggle_new();
    gtk_tree_view_column_pack_start(GTK_TREE_VIEW_COLUMN(column), renderer, FALSE);
    gtk_tree_view_column_set_attributes(
        GTK_TREE_VIEW_COLUMN(column), renderer, "active", COL_BTNACT, "inconsistent", COL_BTNINC, "visible", COL_BTNVIS, "radio", COL_BTNRAD, NULL);
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_column_pack_start(GTK_TREE_VIEW_COLUMN(column), renderer, FALSE);
    gtk_tree_view_column_set_attributes(GTK_TREE_VIEW_COLUMN(column), renderer, "text", COL_OPTION, "foreground-gdk", COL_COLOR, NULL);

    sel = gtk_tree_view_get_selection(view);
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_SINGLE);
    gtk_widget_realize(tree1_w);
}

static void renderer_edited(GtkCellRendererText *cell, const gchar *path_string, const gchar *new_text, gpointer user_data);
static void renderer_toggled(GtkCellRendererToggle *cellrenderertoggle, gchar *arg1, gpointer user_data);

/**
 * @brief 配置右框架树视图 treeview2 的全部编辑列与渲染器
 *
 * @details 绑定 `model2`。第 0 列 "Options" 依次打包 pixbuf 渲染器（COL_PIXBUF/COL_PIXVIS）、
 * toggle 渲染器（COL_BTNACT/COL_BTNINC/COL_BTNVIS/COL_BTNRAD）与文本渲染器
 * （COL_OPTION/COL_COLOR）；随后插入 Name/N/M/Y/Value 列：Value 列以 COL_EDIT 控制
 * 可编辑并连接文本渲染器的 "edited" 信号到 `renderer_edited()`；Name/N/M/Y 列可见性
 * 分别按 show_name/show_range/show_value 初始化；`resizeable` 时前几个列允许用户拉伸。
 * 行选中变化、按键、鼠标点击分别对应 glade 信号 cursor-changed、key-press-event、
 * button-press-event 的 `on_treeview2_*` 回调。
 *
 * @note 源码中 toggle 渲染器的 "toggled" 信号连接被整段注释掉，`renderer_toggled()`
 *       实际从未挂接，三态切换统一改由 `on_treeview2_button_press_event()` 处理；
 *       属代码现状，本批仅登记不改。
 */
void init_right_tree(void)
{
    GtkTreeView       *view = GTK_TREE_VIEW(tree2_w);
    GtkCellRenderer   *renderer;
    GtkTreeSelection  *sel;
    GtkTreeViewColumn *column;
    gint               i;

    gtk_tree_view_set_model(view, model2);
    gtk_tree_view_set_headers_visible(view, TRUE);
    gtk_tree_view_set_rules_hint(view, FALSE);

    column = gtk_tree_view_column_new();
    gtk_tree_view_append_column(view, column);
    gtk_tree_view_column_set_title(column, _("Options"));

    renderer = gtk_cell_renderer_pixbuf_new();
    gtk_tree_view_column_pack_start(GTK_TREE_VIEW_COLUMN(column), renderer, FALSE);
    gtk_tree_view_column_set_attributes(GTK_TREE_VIEW_COLUMN(column), renderer, "pixbuf", COL_PIXBUF, "visible", COL_PIXVIS, NULL);
    renderer = gtk_cell_renderer_toggle_new();
    gtk_tree_view_column_pack_start(GTK_TREE_VIEW_COLUMN(column), renderer, FALSE);
    gtk_tree_view_column_set_attributes(
        GTK_TREE_VIEW_COLUMN(column), renderer, "active", COL_BTNACT, "inconsistent", COL_BTNINC, "visible", COL_BTNVIS, "radio", COL_BTNRAD, NULL);
    /*g_signal_connect(G_OBJECT(renderer), "toggled",
       G_CALLBACK(renderer_toggled), NULL); */
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_column_pack_start(GTK_TREE_VIEW_COLUMN(column), renderer, FALSE);
    gtk_tree_view_column_set_attributes(GTK_TREE_VIEW_COLUMN(column), renderer, "text", COL_OPTION, "foreground-gdk", COL_COLOR, NULL);

    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(view, -1, _("Name"), renderer, "text", COL_NAME, "foreground-gdk", COL_COLOR, NULL);
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(view, -1, "N", renderer, "text", COL_NO, "foreground-gdk", COL_COLOR, NULL);
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(view, -1, "M", renderer, "text", COL_MOD, "foreground-gdk", COL_COLOR, NULL);
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(view, -1, "Y", renderer, "text", COL_YES, "foreground-gdk", COL_COLOR, NULL);
    renderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(
        view, -1, _("Value"), renderer, "text", COL_VALUE, "editable", COL_EDIT, "foreground-gdk", COL_COLOR, NULL);
    g_signal_connect(G_OBJECT(renderer), "edited", G_CALLBACK(renderer_edited), NULL);

    column = gtk_tree_view_get_column(view, COL_NAME);
    gtk_tree_view_column_set_visible(column, show_name);
    column = gtk_tree_view_get_column(view, COL_NO);
    gtk_tree_view_column_set_visible(column, show_range);
    column = gtk_tree_view_get_column(view, COL_MOD);
    gtk_tree_view_column_set_visible(column, show_range);
    column = gtk_tree_view_get_column(view, COL_YES);
    gtk_tree_view_column_set_visible(column, show_range);
    column = gtk_tree_view_get_column(view, COL_VALUE);
    gtk_tree_view_column_set_visible(column, show_value);

    if (resizeable) {
        for (i = 0; i < COL_VALUE; i++) {
            column = gtk_tree_view_get_column(view, i);
            gtk_tree_view_column_set_resizable(column, TRUE);
        }
    }

    sel = gtk_tree_view_get_selection(view);
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_SINGLE);
}

/* Utility Functions */

/**
 * @brief 把选中菜单节点的帮助文本刷新到底部 textview3 帮助区
 *
 * @details 从 `menu` 取翻译后的 prompt、符号名（无 `menu->sym` 时为空串）以及
 * `menu_get_help()` 帮助文本（非空时经 gettext 翻译）；先清空 textview3 全部文本，
 * 再以 `tag1`（红色加粗）写入 prompt 和符号名，空两行后以 `tag2` 写入帮助正文。
 * 由 `on_treeview2_cursor_changed()` 在行选中变化时调用。
 *
 * @param[in] menu 当前选中的菜单节点
 *
 * @note `g_strdup_printf(menu->sym->name)` 把符号名直接当格式化字符串使用，名称中
 *       若含 `%` 会被当作格式说明符引发未定义行为；属代码现状，本批仅登记不改。
 */
static void text_insert_help(struct menu *menu)
{
    GtkTextBuffer *buffer;
    GtkTextIter    start, end;
    const char    *prompt = _(menu_get_prompt(menu));
    gchar         *name;
    const char    *help;

    help = menu_get_help(menu);

    /* Gettextize if the help text not empty */
    if ((help != 0) && (help[0] != 0)) {
        help = _(help);
    }

    if (menu->sym && menu->sym->name) {
        name = g_strdup_printf(menu->sym->name);
    } else {
        name = g_strdup("");
    }

    buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_w));
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text_w), 15);

    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert_with_tags(buffer, &end, prompt, -1, tag1, NULL);
    gtk_text_buffer_insert_at_cursor(buffer, " ", 1);
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert_with_tags(buffer, &end, name, -1, tag1, NULL);
    gtk_text_buffer_insert_at_cursor(buffer, "\n\n", 2);
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert_with_tags(buffer, &end, help, -1, tag2, NULL);
}

/**
 * @brief 在底部帮助区显示一条标题加正文的提示/错误消息
 *
 * @details 清空 textview3 后，`title` 以 `tag1`（红色加粗）写入，空两行后 `message`
 * 以 `tag2` 写入；用于替代 gconf 早期版本的独立消息窗口。
 *
 * @param[in] title   标题文本（如 _("Error")）
 * @param[in] message 正文文本（如加载/保存失败的说明）
 */
static void text_insert_msg(const char *title, const char *message)
{
    GtkTextBuffer *buffer;
    GtkTextIter    start, end;
    const char    *msg = message;

    buffer             = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_w));
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text_w), 15);

    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert_with_tags(buffer, &end, title, -1, tag1, NULL);
    gtk_text_buffer_insert_at_cursor(buffer, "\n\n", 2);
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert_with_tags(buffer, &end, msg, -1, tag2, NULL);
}

/* Main Windows Callbacks */

void on_save_activate(GtkMenuItem *menuitem, gpointer user_data);

/**
 * @brief 主窗口 close 事件：有未保存修改时弹出保存询问对话框
 *
 * @details 对应 glade 信号 "window1 delete-event"。若 `conf_get_changed()` 为假则
 * 直接放行；否则弹模态三键对话框（按钮 "OK"→YES、"NO"→NO、"Cancel"→CANCEL，
 * 默认响应为 Cancel）：YES 时直接调用 `on_save_activate()` 保存后放行；NO 时放弃
 * 修改放行；Cancel/关闭事件时销毁对话框并拦截关闭。
 *
 * @param[in] widget    事件源窗口，当前未使用
 * @param[in] event     触发的事件，当前未使用
 * @param[in] user_data 当前未使用
 * @return FALSE 表示允许继续关闭窗口，TRUE 表示取消关闭
 */
gboolean on_window1_delete_event(GtkWidget *widget, GdkEvent *event, gpointer user_data)
{
    GtkWidget *dialog, *label;
    gint       result;

    if (!conf_get_changed()) {
        return FALSE;
    }

    dialog = gtk_dialog_new_with_buttons(
        _("Warning !"), GTK_WINDOW(main_wnd), (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT), GTK_STOCK_OK, GTK_RESPONSE_YES,
        GTK_STOCK_NO, GTK_RESPONSE_NO, GTK_STOCK_CANCEL, GTK_RESPONSE_CANCEL, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);

    label = gtk_label_new(_("\nSave configuration ?\n"));
    gtk_container_add(GTK_CONTAINER(GTK_DIALOG(dialog)->vbox), label);
    gtk_widget_show(label);

    result = gtk_dialog_run(GTK_DIALOG(dialog));

    switch (result) {
        case GTK_RESPONSE_YES:
            on_save_activate(NULL, NULL);
            return FALSE;

        case GTK_RESPONSE_NO:
            return FALSE;

        case GTK_RESPONSE_CANCEL:
        case GTK_RESPONSE_DELETE_EVENT:
        default:
            gtk_widget_destroy(dialog);
            return TRUE;
    }

    return FALSE;
}

/**
 * @brief 主窗口销毁回调：退出 GTK 主循环
 *
 * @details 对应 glade 信号 "window1 destroy"，调用 `gtk_main()` 使 `main()` 返回。
 *
 * @param[in] object    被销毁的窗口对象，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_window1_destroy(GtkObject *object, gpointer user_data)
{
    gtk_main_quit();
}

/**
 * @brief 窗口尺寸请求回调：按当前高度的 2/3 调整上下分栏位置
 *
 * @details 对应 glade 信号 "window1 size-request"。控件尚未 realize 时取默认尺寸，
 * 否则取实际 GDK 窗口尺寸；与静态变量 `old_h` 比较，仅在高度变化时把垂直分隔条
 * `vpaned` 的手柄设在 2/3 高度处（下方为帮助区 textview3）。
 *
 * @param[in] widget      发出尺寸请求的窗口，直接访问其 `window` 成员
 * @param[in] requisition glade 要求的尺寸，当前未使用（高度取自 GDK 窗口）
 * @param[in] user_data   当前未使用
 */
void on_window1_size_request(GtkWidget *widget, GtkRequisition *requisition, gpointer user_data)
{
    static gint old_h;
    gint        w, h;

    if (widget->window == NULL) {
        gtk_window_get_default_size(GTK_WINDOW(main_wnd), &w, &h);
    } else {
        gdk_window_get_size(widget->window, &w, &h);
    }

    if (h == old_h) {
        return;
    }

    old_h = h;

    gtk_paned_set_position(GTK_PANED(vpaned), 2 * h / 3);
}

/* Menu & Toolbar Callbacks */

/**
 * @brief "载入配置文件"文件选择对话框的确定按钮回调
 *
 * @details 由 `on_load1_activate()` 临时挂接到 `GtkFileSelection` 确定按钮的
 * "clicked" 信号：取对话框中选定的文件名，`conf_read()` 读入；失败时经
 * `text_insert_msg()` 在帮助区报 "Unable to load configuration !"，成功后
 * `display_tree(&rootmenu)` 全量重建右树（tree 此时指向 tree2）。
 *
 * @param[in] file_selector 信号发送者（确定按钮所属对话框），当前未使用
 * @param[in] user_data     `on_load1_activate()` 传入的 `GtkFileSelection` 指针
 */
static void load_filename(GtkFileSelection *file_selector, gpointer user_data)
{
    const gchar *fn;

    fn = gtk_file_selection_get_filename(GTK_FILE_SELECTION(user_data));

    if (conf_read(fn)) {
        text_insert_msg(_("Error"), _("Unable to load configuration !"));
    } else {
        display_tree(&rootmenu);
    }
}

/**
 * @brief 菜单 "载入"：弹出文件选择对话框读取配置文件
 *
 * @details 对应 glade 信号 "load1 activate"（工具栏 "载入" 按钮经
 * `on_load_clicked()` 也转发到这里）。新建 `GtkFileSelection` 后动态挂接三个信号：
 * 确定按钮 "clicked"→`load_filename()`、确定按钮 "clicked"→销毁对话框（swapped）、
 * 取消按钮 "clicked"→销毁对话框（swapped），随后显示对话框。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_load1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkWidget *fs;

    fs = gtk_file_selection_new(_("Load file..."));
    g_signal_connect(GTK_OBJECT(GTK_FILE_SELECTION(fs)->ok_button), "clicked", G_CALLBACK(load_filename), (gpointer)fs);
    g_signal_connect_swapped(GTK_OBJECT(GTK_FILE_SELECTION(fs)->ok_button), "clicked", G_CALLBACK(gtk_widget_destroy), (gpointer)fs);
    g_signal_connect_swapped(GTK_OBJECT(GTK_FILE_SELECTION(fs)->cancel_button), "clicked", G_CALLBACK(gtk_widget_destroy), (gpointer)fs);
    gtk_widget_show(fs);
}

/**
 * @brief 保存当前配置到默认文件名（.config）
 *
 * @details 对应 glade 信号 "save1 activate" 及工具栏保存按钮 button3。
 * `conf_write(NULL)` 以缺省路径写出；失败时经 `text_insert_msg()` 在帮助区报
 * "Unable to save configuration !"。`on_window1_delete_event()` 询问保存时也会以
 * (NULL, NULL) 直接调用本函数。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_save_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    if (conf_write(NULL)) {
        text_insert_msg(_("Error"), _("Unable to save configuration !"));
    }
}

/**
 * @brief "另存为"文件选择对话框的确定按钮回调
 *
 * @details 由 `on_save_as1_activate()` 挂接到确定按钮的 "clicked" 信号：取选定
 * 文件名并 `conf_write(fn)` 写出，失败时在帮助区报错；随后无条件销毁该对话框。
 *
 * @param[in] file_selector 信号发送者，当前未使用
 * @param[in] user_data     对话框 `GtkFileSelection` 指针，用于取文件名并销毁
 */
static void store_filename(GtkFileSelection *file_selector, gpointer user_data)
{
    const gchar *fn;

    fn = gtk_file_selection_get_filename(GTK_FILE_SELECTION(user_data));

    if (conf_write(fn)) {
        text_insert_msg(_("Error"), _("Unable to save configuration !"));
    }

    gtk_widget_destroy(GTK_WIDGET(user_data));
}

/**
 * @brief 菜单 "另存为"：弹出文件选择对话框导出配置
 *
 * @details 对应 glade 信号 "save_as1 activate"。信号挂接方式与
 * `on_load1_activate()` 相同：确定→`store_filename()`+销毁，取消→销毁。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_save_as1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkWidget *fs;

    fs = gtk_file_selection_new(_("Save file as..."));
    g_signal_connect(GTK_OBJECT(GTK_FILE_SELECTION(fs)->ok_button), "clicked", G_CALLBACK(store_filename), (gpointer)fs);
    g_signal_connect_swapped(GTK_OBJECT(GTK_FILE_SELECTION(fs)->ok_button), "clicked", G_CALLBACK(gtk_widget_destroy), (gpointer)fs);
    g_signal_connect_swapped(GTK_OBJECT(GTK_FILE_SELECTION(fs)->cancel_button), "clicked", G_CALLBACK(gtk_widget_destroy), (gpointer)fs);
    gtk_widget_show(fs);
}

/**
 * @brief 菜单 "退出"：复用关闭询问逻辑后销毁主窗口
 *
 * @details 对应 glade 信号 "quit1 activate"。调用
 * `on_window1_delete_event(NULL, NULL, NULL)` 走同一套未保存询问：返回 FALSE
 * （无改动或用户选择保存/放弃）时销毁主窗口，触发 "destroy" → `gtk_main_quit()`；
 * 返回 TRUE（用户取消）则不做任何事。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_quit1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    if (!on_window1_delete_event(NULL, NULL, NULL)) {
        gtk_widget_destroy(GTK_WIDGET(main_wnd));
    }
}

/**
 * @brief "显示符号名"菜单项开关：切换右树 COL_NAME 列可见性
 *
 * @details 对应 glade 信号 "show_name1 activate"。把勾选项的 active 状态存入全局
 * `show_name`，再取 treeview2 的 COL_NAME 列设置其可见性（列可能不存在时跳过）。
 *
 * @param[in] menuitem  被切换的 `GtkCheckMenuItem`
 * @param[in] user_data 当前未使用
 */
void on_show_name1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkTreeViewColumn *col;

    show_name = GTK_CHECK_MENU_ITEM(menuitem)->active;
    col       = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), COL_NAME);

    if (col) {
        gtk_tree_view_column_set_visible(col, show_name);
    }
}

/**
 * @brief "显示候选值"菜单项开关：切换右树 N/M/Y 三列可见性
 *
 * @details 对应 glade 信号 "show_range1 activate"。把 active 存入全局 `show_range`
 * 后，逐一取 COL_NO/COL_MOD/COL_YES 列设置可见性。
 *
 * @param[in] menuitem  被切换的 `GtkCheckMenuItem`
 * @param[in] user_data 当前未使用
 */
void on_show_range1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkTreeViewColumn *col;

    show_range = GTK_CHECK_MENU_ITEM(menuitem)->active;
    col        = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), COL_NO);

    if (col) {
        gtk_tree_view_column_set_visible(col, show_range);
    }

    col = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), COL_MOD);

    if (col) {
        gtk_tree_view_column_set_visible(col, show_range);
    }

    col = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), COL_YES);

    if (col) {
        gtk_tree_view_column_set_visible(col, show_range);
    }
}

/**
 * @brief "显示数据"菜单项开关：切换右树 COL_VALUE 列可见性
 *
 * @details 对应 glade 信号 "show_data1 activate"。把 active 存入全局 `show_value`
 * 后设置 treeview2 的 Value 列可见。
 *
 * @param[in] menuitem  被切换的 `GtkCheckMenuItem`
 * @param[in] user_data 当前未使用
 */
void on_show_data1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkTreeViewColumn *col;

    show_value = GTK_CHECK_MENU_ITEM(menuitem)->active;
    col        = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), COL_VALUE);

    if (col) {
        gtk_tree_view_column_set_visible(col, show_value);
    }
}

/**
 * @brief "显示全部选项"菜单项开关：清空并全量重绘右树
 *
 * @details 对应 glade 信号 "show_all_options1 activate"。把 active 存入全局
 * `show_all`（使 `fill_row()`/`display_tree()`/`update_tree()` 显示并保留灰显的
 * 不可见项，字体色改为 DarkGray），随后 `gtk_tree_store_clear(tree2)` 并直接
 * `display_tree(&rootmenu)` 重建（源码注释说明这样比 `update_tree()` 快）。
 *
 * @param[in] menuitem  被切换的 `GtkCheckMenuItem`
 * @param[in] user_data 当前未使用
 */
void on_show_all_options1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    show_all = GTK_CHECK_MENU_ITEM(menuitem)->active;

    gtk_tree_store_clear(tree2);
    display_tree(&rootmenu);  // instead of update_tree to speed-up
}

/**
 * @brief "显示调试信息"菜单项开关：触发一次右树增量刷新
 *
 * @details 对应 glade 信号 "show_debug_info1 activate"。把 active 存入全局
 * `show_debug` 后调用 `update_tree(&rootmenu, NULL)` 重同步模型。
 *
 * @param[in] menuitem  被切换的 `GtkCheckMenuItem`
 * @param[in] user_data 当前未使用
 *
 * @note `show_debug` 在本文件中只被赋值、从未被读取，因此该菜单项实际不会改变界面
 *       （依赖信息展示功能未实现）；属代码现状，本批仅登记不改。
 */
void on_show_debug_info1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    show_debug = GTK_CHECK_MENU_ITEM(menuitem)->active;
    update_tree(&rootmenu, NULL);
}

/**
 * @brief 菜单 "简介"：弹出 gkc 使用说明信息框
 *
 * @details 对应 glade 信号 "introduction1 activate"。用 `gtk_message_dialog_new()`
 * 显示三态勾选框含义、Show All Options/Show Debug Info 用法等英文引导文本，
 * "response" 信号以 swapped 方式绑定 `gtk_widget_destroy()` 实现点关闭即销毁。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_introduction1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkWidget   *dialog;
    const gchar *intro_text = _("Welcome to gkc, the GTK+ graphical configuration tool.\n"
                                "For each option, a blank box indicates the feature is disabled, a\n"
                                "check indicates it is enabled, and a dot indicates that it is to\n"
                                "be compiled as a module.  Clicking on the box will cycle through the three states.\n"
                                "\n"
                                "If you do not see an option (e.g., a device driver) that you\n"
                                "believe should be present, try turning on Show All Options\n"
                                "under the Options menu.\n"
                                "Although there is no cross reference yet to help you figure out\n"
                                "what other options must be enabled to support the option you\n"
                                "are interested in, you can still view the help of a grayed-out\n"
                                "option.\n"
                                "\n"
                                "Toggling Show Debug Info under the Options menu will show \n"
                                "the dependencies, which you can then match by examining other options.");

    dialog = gtk_message_dialog_new(GTK_WINDOW(main_wnd), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, intro_text);
    g_signal_connect_swapped(GTK_OBJECT(dialog), "response", G_CALLBACK(gtk_widget_destroy), GTK_OBJECT(dialog));
    gtk_widget_show_all(dialog);
}

/**
 * @brief 菜单 "关于"：弹出 gkc 版权信息框
 *
 * @details 对应 glade 信号 "about1 activate"。文本声明 gkc 版权归 Romain Lievin，
 * 源自 Roman Zippel 的代码；关闭方式同简介对话框（response→销毁）。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_about1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkWidget   *dialog;
    const gchar *about_text = _("gkc is copyright (c) 2002 Romain Lievin <roms@lpg.ticalc.org>.\n"
                                "Based on the source code from Roman Zippel.\n");

    dialog = gtk_message_dialog_new(GTK_WINDOW(main_wnd), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, about_text);
    g_signal_connect_swapped(GTK_OBJECT(dialog), "response", G_CALLBACK(gtk_widget_destroy), GTK_OBJECT(dialog));
    gtk_widget_show_all(dialog);
}

/**
 * @brief 菜单 "许可证"：弹出 GNU GPL v2 声明信息框
 *
 * @details 对应 glade 信号 "license1 activate"，关闭方式同简介对话框。
 *
 * @param[in] menuitem  触发信号的菜单项，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_license1_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    GtkWidget   *dialog;
    const gchar *license_text = _("gkc is released under the terms of the GNU GPL v2.\n"
                                  "For more information, please see the source code or\n"
                                  "visit http://www.fsf.org/licenses/licenses.html\n");

    dialog = gtk_message_dialog_new(GTK_WINDOW(main_wnd), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, license_text);
    g_signal_connect_swapped(GTK_OBJECT(dialog), "response", G_CALLBACK(gtk_widget_destroy), GTK_OBJECT(dialog));
    gtk_widget_show_all(dialog);
}

/**
 * @brief 工具栏 "后退" 按钮：在 SINGLE 视图中返回上一级菜单
 *
 * @details 对应 glade 信号 "button1 clicked"（初始化时不敏感，进入子菜单后由
 * `on_treeview2_button_press_event()` 激活）。先把全局 `current` 上移一层；若该层
 * 的 prompt 不是 P_MENU 则再上移一层；随后 `display_tree_part()` 重绘右树；
 * 回到 rootmenu 后重新禁用本按钮。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 *
 * @note 对 `current->parent` 没有判空保护，依赖按钮敏感性与 `current == &rootmenu`
 *       的时序约束；若在 rootmenu 上被再次触发将解引用空指针；
 *       属代码现状，本批仅登记不改。
 */
void on_back_clicked(GtkButton *button, gpointer user_data)
{
    enum prop_type ptype;

    current = current->parent;
    ptype   = current->prompt ? current->prompt->type : P_UNKNOWN;

    if (ptype != P_MENU) {
        current = current->parent;
    }

    display_tree_part();

    if (current == &rootmenu) {
        gtk_widget_set_sensitive(back_btn, FALSE);
    }
}

/**
 * @brief 工具栏 "载入" 按钮（button2）：转发到菜单载入处理
 *
 * @details 对应 glade 信号 "button2 clicked"，直接调用 `on_load1_activate()`
 * 弹出文件选择对话框。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用，仅透传给 `on_load1_activate()`
 */
void on_load_clicked(GtkButton *button, gpointer user_data)
{
    on_load1_activate(NULL, user_data);
}

/**
 * @brief 工具栏 "单视图" 按钮（button4）：切换到 SINGLE_VIEW
 *
 * @details 对应 glade 信号 "button4 clicked"。置全局 `view_mode` 为 SINGLE_VIEW，
 * 把水平分隔条 `hpaned` 手柄归 0 并隐藏左树 tree1_w，仅保留右树逐级下钻：
 * `current` 复位到 rootmenu 后 `display_tree_part()` 重绘。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_single_clicked(GtkButton *button, gpointer user_data)
{
    view_mode = SINGLE_VIEW;
    gtk_paned_set_position(GTK_PANED(hpaned), 0);
    gtk_widget_hide(tree1_w);
    current = &rootmenu;
    display_tree_part();
}

/**
 * @brief 工具栏 "分栏视图" 按钮（button5）：切换到 SPLIT_VIEW
 *
 * @details 对应 glade 信号 "button5 clicked"。置 `view_mode` 为 SPLIT_VIEW，显示
 * 左树并把 `hpaned` 手柄设在窗口宽度一半；清空 tree2 后 `display_list()` 重建
 * 左树列表（左树显示 MENU_ROOT 节点、右树显示其子树），最后禁用 "后退" 按钮。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_split_clicked(GtkButton *button, gpointer user_data)
{
    gint w, h;
    view_mode = SPLIT_VIEW;
    gtk_widget_show(tree1_w);
    gtk_window_get_default_size(GTK_WINDOW(main_wnd), &w, &h);
    gtk_paned_set_position(GTK_PANED(hpaned), w / 2);

    if (tree2) {
        gtk_tree_store_clear(tree2);
    }

    display_list();

    /* Disable back btn, like in full mode. */
    gtk_widget_set_sensitive(back_btn, FALSE);
}

/**
 * @brief 工具栏 "完整视图" 按钮（button6）：切换到 FULL_VIEW
 *
 * @details 对应 glade 信号 "button6 clicked"。置 `view_mode` 为 FULL_VIEW，隐藏
 * 左树（`hpaned` 手柄归 0）、清空 tree2 后 `display_tree(&rootmenu)` 把整棵菜单
 * 树一次性绘入右树，并禁用 "后退" 按钮。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_full_clicked(GtkButton *button, gpointer user_data)
{
    view_mode = FULL_VIEW;
    gtk_paned_set_position(GTK_PANED(hpaned), 0);
    gtk_widget_hide(tree1_w);

    if (tree2) {
        gtk_tree_store_clear(tree2);
    }

    display_tree(&rootmenu);
    gtk_widget_set_sensitive(back_btn, FALSE);
}

/**
 * @brief 工具栏按钮：折叠右树全部节点
 *
 * @details 对应 glade "collapse" 按钮的 "clicked" 信号，对 treeview2 调用
 * `gtk_tree_view_collapse_all()`。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_collapse_clicked(GtkButton *button, gpointer user_data)
{
    gtk_tree_view_collapse_all(GTK_TREE_VIEW(tree2_w));
}

/**
 * @brief 工具栏按钮：展开右树全部节点
 *
 * @details 对应 glade "expand" 按钮的 "clicked" 信号，对 treeview2 调用
 * `gtk_tree_view_expand_all()`。
 *
 * @param[in] button    触发信号的按钮，当前未使用
 * @param[in] user_data 当前未使用
 */
void on_expand_clicked(GtkButton *button, gpointer user_data)
{
    gtk_tree_view_expand_all(GTK_TREE_VIEW(tree2_w));
}

/* CTree Callbacks */

/**
 * @brief Value 列文本渲染器的 "edited" 回调：写回 int/hex/string 符号取值
 *
 * @details 由 `init_right_tree()` 挂接。用 `path_string` 还原 `GtkTreePath` 并在
 * `model2` 中定位迭代器：从 COL_MENU 列取 `menu` 及其 `sym`，读旧 COL_VALUE 字符串
 * （仅读取、未比较），随后 `sym_set_string_value(sym, new_text)` 写入新值，再
 * `update_tree(&rootmenu, NULL)` 增量刷新整棵树并释放路径。
 *
 * @param[in] cell        触发编辑的文本渲染器，当前未使用
 * @param[in] path_string 被编辑行的树路径字符串
 * @param[in] new_text    用户在单元格里提交的新文本值
 * @param[in] user_data   当前未使用
 *
 * @note 从 `COL_VALUE` 读出的 `old_def` 是 `GtkTreeModel` 新分配的字符串，此处既未
 *       使用也未 `g_free()`，每次编辑都泄漏一个字符串；属代码现状，本批仅登记不改。
 */
static void renderer_edited(GtkCellRendererText *cell, const gchar *path_string, const gchar *new_text, gpointer user_data)
{
    GtkTreePath   *path = gtk_tree_path_new_from_string(path_string);
    GtkTreeIter    iter;
    const char    *old_def, *new_def;
    struct menu   *menu;
    struct symbol *sym;

    if (!gtk_tree_model_get_iter(model2, &iter, path)) {
        return;
    }

    gtk_tree_model_get(model2, &iter, COL_MENU, &menu, -1);
    sym = menu->sym;

    gtk_tree_model_get(model2, &iter, COL_VALUE, &old_def, -1);
    new_def = new_text;

    sym_set_string_value(sym, new_def);

    update_tree(&rootmenu, NULL);

    gtk_tree_path_free(path);
}

/**
 * @brief 把符号的三态取值直接设为指定的 N/M/Y 并按当前视图刷新树
 *
 * @details `col` 映射目标值：COL_NO→no、COL_MOD→mod、COL_YES→yes，其余值直接返回
 * （键盘 n/m/y 与 N/M/Y 列点击都汇聚到这里）。仅对 `S_BOOLEAN`/`S_TRISTATE` 生效：
 * 若 `sym_tristate_within_range()` 判定目标值超出依赖范围则回退为 yes；写回后按
 * 视图模式刷新：FULL→`update_tree(&rootmenu, NULL)`；SPLIT→update_tree(browsed,
 * NULL)+`display_list()`；SINGLE→`display_tree_part()`（源码留有 "fixme: keep
 * exp/coll"，即未保存展开状态）。
 *
 * @param[in] menu 被操作的菜单节点
 * @param[in] col  被点击/映射的列索引（COL_NO、COL_MOD 或 COL_YES）
 */
static void change_sym_value(struct menu *menu, gint col)
{
    struct symbol *sym = menu->sym;
    tristate       oldval, newval;

    if (!sym) {
        return;
    }

    if (col == COL_NO) {
        newval = no;
    } else if (col == COL_MOD) {
        newval = mod;
    } else if (col == COL_YES) {
        newval = yes;
    } else {
        return;
    }

    switch (sym_get_type(sym)) {
        case S_BOOLEAN:
        case S_TRISTATE:
            oldval = sym_get_tristate_value(sym);

            if (!sym_tristate_within_range(sym, newval)) {
                newval = yes;
            }

            sym_set_tristate_value(sym, newval);

            if (view_mode == FULL_VIEW) {
                update_tree(&rootmenu, NULL);
            } else if (view_mode == SPLIT_VIEW) {
                update_tree(browsed, NULL);
                display_list();
            } else if (view_mode == SINGLE_VIEW) {
                display_tree_part();  // fixme: keep exp/coll
            }

            break;

        case S_INT:
        case S_HEX:
        case S_STRING:
        default:
            break;
    }
}

/**
 * @brief 循环翻转菜单符号的三态取值并按当前视图刷新树
 *
 * @details 无 `sym` 的纯菜单/注释节点直接返回；否则 `sym_toggle_tristate_value()`
 * 按 no→mod→yes→no 推进，再按 FULL/SPLIT/SINGLE 三种视图分别调用
 * `update_tree()`/`display_list()`/`display_tree_part()` 同步模型（与
 * `change_sym_value()` 的刷新策略一致）。
 *
 * @param[in] menu 被切换取值的菜单节点
 */
static void toggle_sym_value(struct menu *menu)
{
    if (!menu->sym) {
        return;
    }

    sym_toggle_tristate_value(menu->sym);

    if (view_mode == FULL_VIEW) {
        update_tree(&rootmenu, NULL);
    } else if (view_mode == SPLIT_VIEW) {
        update_tree(browsed, NULL);
        display_list();
    } else if (view_mode == SINGLE_VIEW) {
        display_tree_part();  // fixme: keep exp/coll
    }
}

/**
 * @brief toggle 渲染器 "toggled" 回调：仅对当前选中行执行三态切换
 *
 * @details 从 `path_string` 还原路径定位迭代器，再取 treeview2 当前选中行比较：
 * 只有被切换行正是选中行时，才读 COL_MENU 并调用 `toggle_sym_value()`；
 * out2/out1 两个标签分级释放两条树路径。
 *
 * @param[in] cell        触发信号的 toggle 渲染器，当前未使用
 * @param[in] path_string 被切换行的树路径字符串
 * @param[in] user_data   当前未使用
 *
 * @note `init_right_tree()` 中对该渲染器 "toggled" 信号的 `g_signal_connect()` 已被
 *       注释掉，本函数实际从未挂接（死代码）；且其中 `gtk_tree_model_get_iter()`
 *       失败时的提前 `return` 跳过了 `path` 释放会造成泄漏；
 *       属代码现状，本批仅登记不改。
 */
static void renderer_toggled(GtkCellRendererToggle *cell, gchar *path_string, gpointer user_data)
{
    GtkTreePath      *path, *sel_path = NULL;
    GtkTreeIter       iter, sel_iter;
    GtkTreeSelection *sel;
    struct menu      *menu;

    path = gtk_tree_path_new_from_string(path_string);

    if (!gtk_tree_model_get_iter(model2, &iter, path)) {
        return;
    }

    sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree2_w));

    if (gtk_tree_selection_get_selected(sel, NULL, &sel_iter)) {
        sel_path = gtk_tree_model_get_path(model2, &sel_iter);
    }

    if (!sel_path) {
        goto out1;
    }

    if (gtk_tree_path_compare(path, sel_path)) {
        goto out2;
    }

    gtk_tree_model_get(model2, &iter, COL_MENU, &menu, -1);
    toggle_sym_value(menu);

out2:
    gtk_tree_path_free(sel_path);
out1:
    gtk_tree_path_free(path);
}

/**
 * @brief 将 treeview2 的列对象指针反查为 `COL_*` 列索引
 *
 * @details 按索引 0..COL_NUMBER-1 逐一 `gtk_tree_view_get_column()` 与入参指针比较，
 * 相等即返回该索引，遍历完未命中返回 -1。
 *
 * @param[in] column 待识别的 `GtkTreeViewColumn` 指针
 * @return 对应的列索引（COL_NO/COL_MOD/COL_YES/COL_VALUE 等），未找到返回 -1
 */
static gint column2index(GtkTreeViewColumn *column)
{
    gint i;

    for (i = 0; i < COL_NUMBER; i++) {
        GtkTreeViewColumn *col;

        col = gtk_tree_view_get_column(GTK_TREE_VIEW(tree2_w), i);

        if (col == column) {
            return i;
        }
    }

    return -1;
}

/**
 * @brief 右树鼠标按下：进入子菜单或切换/设置符号取值
 *
 * @details 对应 glade 信号 "treeview2 button-press-event"。GTK 2.1.4 及以上用事件
 * 坐标经 `gtk_tree_view_get_path_at_pos()` 求路径与列（旧版本走
 * `gtk_tree_view_get_cursor()`，由 ``#if GTK_CHECK_VERSION`` 二选一）；从路径迭代器
 * 的 COL_MENU 列取 `menu`，用 `column2index()` 识别被点击列。双击：P_MENU 节点在
 * 非 FULL 视图点击 COL_OPTION 列时进入该菜单（`current = menu`、
 * `display_tree_part()` 并激活 "后退" 按钮），否则在 COL_OPTION 列切换三态并展开；
 * 单击：COL_VALUE 列→`toggle_sym_value()`，COL_NO/COL_MOD/COL_YES 列→
 * `change_sym_value()`。始终以 FALSE 结尾让 GTK 继续默认处理（选中/光标）。
 *
 * @param[in] widget    事件源 treeview2
 * @param[in] event     鼠标按下事件（按钮类型与坐标）
 * @param[in] user_data 当前未使用
 * @return 固定 FALSE：事件不吞掉，交由树视图默认处理
 *
 * @note 路径对象获取后直到函数返回均未 `gtk_tree_path_free()`，每次点击泄漏一条
 *       `GtkTreePath`；属代码现状，本批仅登记不改。
 */
gboolean on_treeview2_button_press_event(GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
    GtkTreeView       *view = GTK_TREE_VIEW(widget);
    GtkTreePath       *path;
    GtkTreeViewColumn *column;
    GtkTreeIter        iter;
    struct menu       *menu;
    gint               col;

#if GTK_CHECK_VERSION(2, 1, 4)  // bug in ctree with earlier version of GTK
    gint tx = (gint)event->x;
    gint ty = (gint)event->y;
    gint cx, cy;

    gtk_tree_view_get_path_at_pos(view, tx, ty, &path, &column, &cx, &cy);
#else
    gtk_tree_view_get_cursor(view, &path, &column);
#endif

    if (path == NULL) {
        return FALSE;
    }

    if (!gtk_tree_model_get_iter(model2, &iter, path)) {
        return FALSE;
    }

    gtk_tree_model_get(model2, &iter, COL_MENU, &menu, -1);

    col = column2index(column);

    if (event->type == GDK_2BUTTON_PRESS) {
        enum prop_type ptype;
        ptype = menu->prompt ? menu->prompt->type : P_UNKNOWN;

        if (ptype == P_MENU && view_mode != FULL_VIEW && col == COL_OPTION) {
            // goes down into menu
            current = menu;
            display_tree_part();
            gtk_widget_set_sensitive(back_btn, TRUE);
        } else if ((col == COL_OPTION)) {
            toggle_sym_value(menu);
            gtk_tree_view_expand_row(view, path, TRUE);
        }
    } else {
        if (col == COL_VALUE) {
            toggle_sym_value(menu);
            gtk_tree_view_expand_row(view, path, TRUE);
        } else if (col == COL_NO || col == COL_MOD || col == COL_YES) {
            change_sym_value(menu, col);
            gtk_tree_view_expand_row(view, path, TRUE);
        }
    }

    return FALSE;
}

/**
 * @brief 键盘事件：空格展开/折叠行，n/m/y 键直接设置三态取值
 *
 * @details 对应 glade 信号 "treeview2 key-press-event"（左树共用该处理函数）。
 * `gtk_tree_view_get_cursor()` 取光标行；空格键切换该行展开/折叠并返回 TRUE 消费
 * 事件；左树（`widget == tree1_w`）直接返回 FALSE；否则从 COL_MENU 取 `menu`，按
 * `event->string` 不区分大小写匹配 "n"/"m"/"y" 映射到 COL_NO/COL_MOD/COL_YES 并
 * `change_sym_value()`，其他按键 col 为 -1 时该函数内部直接返回。
 *
 * @param[in] widget    事件源树视图（tree1_w 或 tree2_w）
 * @param[in] event     按键事件（keyval 与字符文本）
 * @param[in] user_data 当前未使用
 * @return 空格键返回 TRUE（已消费），其余情况返回 FALSE
 *
 * @note `if (event->keyval == GDK_KP_Enter)` 是空语句，小键盘回车不做任何处理；
 *       且 `path` 在函数返回前从未释放，每次按键泄漏一条 `GtkTreePath`；
 *       属代码现状，本批仅登记不改。
 */
gboolean on_treeview2_key_press_event(GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
    GtkTreeView       *view = GTK_TREE_VIEW(widget);
    GtkTreePath       *path;
    GtkTreeViewColumn *column;
    GtkTreeIter        iter;
    struct menu       *menu;
    gint               col;

    gtk_tree_view_get_cursor(view, &path, &column);

    if (path == NULL) {
        return FALSE;
    }

    if (event->keyval == GDK_space) {
        if (gtk_tree_view_row_expanded(view, path)) {
            gtk_tree_view_collapse_row(view, path);
        } else {
            gtk_tree_view_expand_row(view, path, FALSE);
        }

        return TRUE;
    }

    if (event->keyval == GDK_KP_Enter) {
    }

    if (widget == tree1_w) {
        return FALSE;
    }

    gtk_tree_model_get_iter(model2, &iter, path);
    gtk_tree_model_get(model2, &iter, COL_MENU, &menu, -1);

    if (!strcasecmp(event->string, "n")) {
        col = COL_NO;
    } else if (!strcasecmp(event->string, "m")) {
        col = COL_MOD;
    } else if (!strcasecmp(event->string, "y")) {
        col = COL_YES;
    } else {
        col = -1;
    }

    change_sym_value(menu, col);

    return FALSE;
}

/**
 * @brief 右树选中行变化：把该行的帮助文本刷到底部帮助区
 *
 * @details 对应 glade 信号 "treeview2 cursor-changed"。取当前选中迭代器（输出参数
 * 形式回读模型 `model2`），从 COL_MENU 列取出 `menu` 后调用
 * `text_insert_help()` 更新 textview3。
 *
 * @param[in] treeview  发出信号的 treeview2
 * @param[in] user_data 当前未使用
 */
void on_treeview2_cursor_changed(GtkTreeView *treeview, gpointer user_data)
{
    GtkTreeSelection *selection;
    GtkTreeIter       iter;
    struct menu      *menu;

    selection = gtk_tree_view_get_selection(treeview);

    if (gtk_tree_selection_get_selected(selection, &model2, &iter)) {
        gtk_tree_model_get(model2, &iter, COL_MENU, &menu, -1);
        text_insert_help(menu);
    }
}

/**
 * @brief 左树鼠标按下：在右框架显示所选节点的子树（SPLIT 视图）
 *
 * @details 对应 glade 信号 "treeview1 button-press-event"。用事件坐标经
 * `gtk_tree_view_get_path_at_pos()` 定位路径，从 `model1` 的 COL_MENU 列取 `menu`：
 * 单击记为 `browsed` 并 `display_tree_part()` 重绘右树；双击额外 `toggle_sym_value()`
 * 切换取值并同步 `current = menu`。最后 realize treeview2、把光标设回该行
 * （start_editing 为假，不进入编辑）并将焦点转到右树。
 *
 * @param[in] widget    事件源 treeview1
 * @param[in] event     鼠标按下事件
 * @param[in] user_data 当前未使用
 * @return 固定 FALSE：事件继续由 GTK 默认处理
 *
 * @note `path` 获取后直到返回均未释放，每次点击泄漏一条 `GtkTreePath`；
 *       属代码现状，本批仅登记不改。
 */
gboolean on_treeview1_button_press_event(GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
    GtkTreeView       *view = GTK_TREE_VIEW(widget);
    GtkTreePath       *path;
    GtkTreeViewColumn *column;
    GtkTreeIter        iter;
    struct menu       *menu;

    gint tx = (gint)event->x;
    gint ty = (gint)event->y;
    gint cx, cy;

    gtk_tree_view_get_path_at_pos(view, tx, ty, &path, &column, &cx, &cy);

    if (path == NULL) {
        return FALSE;
    }

    gtk_tree_model_get_iter(model1, &iter, path);
    gtk_tree_model_get(model1, &iter, COL_MENU, &menu, -1);

    if (event->type == GDK_2BUTTON_PRESS) {
        toggle_sym_value(menu);
        current = menu;
        display_tree_part();
    } else {
        browsed = menu;
        display_tree_part();
    }

    gtk_widget_realize(tree2_w);
    gtk_tree_view_set_cursor(view, path, NULL, FALSE);
    gtk_widget_grab_focus(tree2_w);

    return FALSE;
}

/**
 * @brief 为一个菜单节点生成模型全部 15 列的内容（复用函数内静态行数组）
 *
 * @details 先释放上一行 COL_OPTION..COL_COLOR 的字符串并清零数组，再逐列填充：
 * - COL_OPTION：翻译后的 prompt，若 `sym_has_value()` 追加 "(NEW)" 标记；
 * - COL_COLOR：show_all 且 `menu_is_visible()` 为假时 "DarkGray"，否则 "Black"；
 * - 按 `ptype`：P_MENU→COL_PIXBUF 取 `xpm_menu`（仅 SINGLE 视图显示图标）且隐藏
 *   toggle；P_COMMENT→隐藏图标与 toggle；其余→`xpm_void` 并显示 toggle；
 * - 无 `sym` 的节点到此直接返回；否则 COL_NAME 为符号名，`sym_calc_value()` 求值
 *   并清掉 `SYMBOL_CHANGED`；
 * - choice 符号：隐藏 toggle，遍历子节点找当前选中的子项，其 prompt 写入 COL_VALUE；
 *   `SYMBOL_CHOICEVAL` 置 COL_BTNRAD（radio 样式）；
 * - S_BOOLEAN 非 choice 时落到 S_TRISTATE 分支（有意 fallthrough）：按 no/mod/yes
 *   在 COL_NO/COL_MOD/COL_YES 写当前值字母 "N"/"M"/"Y"、可选其余值写 "_"，
 *   并同步 COL_VALUE、COL_BTNACT（选中）、COL_BTNINC（不一致）；
 * - S_INT/S_HEX/S_STRING：`sym_get_string_value()` 写入 COL_VALUE，置 COL_EDIT
 *   允许双击编辑，隐藏 toggle。
 *
 * @param[in] menu 待填充的菜单节点
 * @return 指向函数内静态数组 `row[COL_NUMBER]` 的指针，仅到下次调用前有效，
 *         调用方（`set_node()`）必须立即取用
 *
 * @note 下次调用仅释放 `COL_OPTION` 至 `COL_COLOR` 区间的旧字符串，其余列
 *       （如 `COL_NAME`、`COL_VALUE`）的 `g_strdup` 结果被覆盖前未释放，存在内存泄漏；
 *       属代码现状，本批仅登记不改。
 */
static gchar **fill_row(struct menu *menu)
{
    static gchar  *row[COL_NUMBER];
    struct symbol *sym = menu->sym;
    const char    *def;
    int            stype;
    tristate       val;
    enum prop_type ptype;
    int            i;

    for (i = COL_OPTION; i <= COL_COLOR; i++) {
        g_free(row[i]);
    }

    bzero(row, sizeof(row));

    row[COL_OPTION] = g_strdup_printf("%s %s", _(menu_get_prompt(menu)), sym && sym_has_value(sym) ? "(NEW)" : "");

    if (show_all && !menu_is_visible(menu)) {
        row[COL_COLOR] = g_strdup("DarkGray");
    } else {
        row[COL_COLOR] = g_strdup("Black");
    }

    ptype = menu->prompt ? menu->prompt->type : P_UNKNOWN;

    switch (ptype) {
        case P_MENU:
            row[COL_PIXBUF] = (gchar *)xpm_menu;

            if (view_mode == SINGLE_VIEW) {
                row[COL_PIXVIS] = GINT_TO_POINTER(TRUE);
            }

            row[COL_BTNVIS] = GINT_TO_POINTER(FALSE);
            break;

        case P_COMMENT:
            row[COL_PIXBUF] = (gchar *)xpm_void;
            row[COL_PIXVIS] = GINT_TO_POINTER(FALSE);
            row[COL_BTNVIS] = GINT_TO_POINTER(FALSE);
            break;

        default:
            row[COL_PIXBUF] = (gchar *)xpm_void;
            row[COL_PIXVIS] = GINT_TO_POINTER(FALSE);
            row[COL_BTNVIS] = GINT_TO_POINTER(TRUE);
            break;
    }

    if (!sym) {
        return row;
    }

    row[COL_NAME] = g_strdup(sym->name);

    sym_calc_value(sym);
    sym->flags &= ~SYMBOL_CHANGED;

    if (sym_is_choice(sym)) {  // parse childs for getting final value
        struct menu   *child;
        struct symbol *def_sym  = sym_get_choice_value(sym);
        struct menu   *def_menu = NULL;

        row[COL_BTNVIS]         = GINT_TO_POINTER(FALSE);

        for (child = menu->list; child; child = child->next) {
            if (menu_is_visible(child) && child->sym == def_sym) {
                def_menu = child;
            }
        }

        if (def_menu) {
            row[COL_VALUE] = g_strdup(_(menu_get_prompt(def_menu)));
        }
    }

    if (sym->flags & SYMBOL_CHOICEVAL) {
        row[COL_BTNRAD] = GINT_TO_POINTER(TRUE);
    }

    stype = sym_get_type(sym);

    switch (stype) {
        case S_BOOLEAN:
            if (GPOINTER_TO_INT(row[COL_PIXVIS]) == FALSE) {
                row[COL_BTNVIS] = GINT_TO_POINTER(TRUE);
            }

            if (sym_is_choice(sym)) {
                break;
            }

        case S_TRISTATE:
            val = sym_get_tristate_value(sym);

            switch (val) {
                case no:
                    row[COL_NO]     = g_strdup("N");
                    row[COL_VALUE]  = g_strdup("N");
                    row[COL_BTNACT] = GINT_TO_POINTER(FALSE);
                    row[COL_BTNINC] = GINT_TO_POINTER(FALSE);
                    break;

                case mod:
                    row[COL_MOD]    = g_strdup("M");
                    row[COL_VALUE]  = g_strdup("M");
                    row[COL_BTNINC] = GINT_TO_POINTER(TRUE);
                    break;

                case yes:
                    row[COL_YES]    = g_strdup("Y");
                    row[COL_VALUE]  = g_strdup("Y");
                    row[COL_BTNACT] = GINT_TO_POINTER(TRUE);
                    row[COL_BTNINC] = GINT_TO_POINTER(FALSE);
                    break;
                default:
                    break;
            }

            if (val != no && sym_tristate_within_range(sym, no)) {
                row[COL_NO] = g_strdup("_");
            }

            if (val != mod && sym_tristate_within_range(sym, mod)) {
                row[COL_MOD] = g_strdup("_");
            }

            if (val != yes && sym_tristate_within_range(sym, yes)) {
                row[COL_YES] = g_strdup("_");
            }

            break;

        case S_INT:
        case S_HEX:
        case S_STRING:
            def             = sym_get_string_value(sym);
            row[COL_VALUE]  = g_strdup(def);
            row[COL_EDIT]   = GINT_TO_POINTER(TRUE);
            row[COL_BTNVIS] = GINT_TO_POINTER(FALSE);
            break;
        default:
            break;
    }

    return row;
}

/**
 * @brief 把 `fill_row()` 生成的字符串行写入全局 `tree` 存储的指定节点
 *
 * @details 将 COL_PIXBUF 的 XPM 行数组转成 `GdkPixbuf`（写入后 `g_object_unref`）、
 * 把 COL_COLOR 颜色名经 `gdk_color_parse()`+系统 colormap 转成 `GdkColor`，然后一次
 * `gtk_tree_store_set()` 逐列写入 tree2/tree1（取决于全局 `tree` 指向）：文本列
 * （OPTION/NAME/NO/MOD/YES/VALUE）、COL_MENU 存 `menu` 指针本身、各布尔列用
 * `GINT_TO_POINTER` 取出可见性/可编辑标志。`gdk_colormap_alloc_colors()` 的返回值
 * 未检查。
 *
 * @param[in,out] node 已挂到树上的目标迭代器
 * @param[in]     menu 该节点对应的 kconfig 菜单节点
 * @param[in]     row  `fill_row()` 返回的 15 列字符串数组
 */
static void set_node(GtkTreeIter *node, struct menu *menu, gchar **row)
{
    GdkColor   color;
    gboolean   success;
    GdkPixbuf *pix;

    pix = gdk_pixbuf_new_from_xpm_data((const char **)row[COL_PIXBUF]);

    gdk_color_parse(row[COL_COLOR], &color);
    gdk_colormap_alloc_colors(gdk_colormap_get_system(), &color, 1, FALSE, FALSE, &success);

    gtk_tree_store_set(
        tree, node, COL_OPTION, row[COL_OPTION], COL_NAME, row[COL_NAME], COL_NO, row[COL_NO], COL_MOD, row[COL_MOD], COL_YES, row[COL_YES],
        COL_VALUE, row[COL_VALUE], COL_MENU, (gpointer)menu, COL_COLOR, &color, COL_EDIT, GPOINTER_TO_INT(row[COL_EDIT]), COL_PIXBUF, pix, COL_PIXVIS,
        GPOINTER_TO_INT(row[COL_PIXVIS]), COL_BTNVIS, GPOINTER_TO_INT(row[COL_BTNVIS]), COL_BTNACT, GPOINTER_TO_INT(row[COL_BTNACT]), COL_BTNINC,
        GPOINTER_TO_INT(row[COL_BTNINC]), COL_BTNRAD, GPOINTER_TO_INT(row[COL_BTNRAD]), -1);

    g_object_unref(pix);
}

/**
 * @brief 在当前缩进的父节点下追加一个新树节点
 *
 * @details 用递归缩进栈取父迭代器 `parents[indent - 1]` 与新节点迭代器
 * `parents[indent]`（`init_tree_model()` 预分配），`gtk_tree_store_append()` 挂到
 * 全局 `tree` 上后调用 `set_node()` 填充内容。由 `display_tree()` 在节点可见或
 * show_all 时调用。
 *
 * @param[in] menu 待加入树的菜单节点
 * @param[in] row  `fill_row()` 生成的字符串行
 */
static void place_node(struct menu *menu, char **row)
{
    GtkTreeIter *parent = parents[indent - 1];
    GtkTreeIter *node   = parents[indent];

    gtk_tree_store_append(tree, node, parent);
    set_node(node, menu, row);
}

/* Find a node in the GTK+ tree */
static GtkTreeIter found;

/**
 * @brief 在 `model2` 中自某父迭代器起深度优先查找指定菜单节点
 *
 * @details 对 `parent` 的每个子行读取第 6 列（即 COL_MENU）的指针，命中 `tofind`
 * 时把迭代器拷贝进全局静态变量 `found` 并返回；否则递归进入该子树继续查找。
 * `update_tree()` 用它判断某个菜单行是否已存在于模型中（决定增/删/改）。
 *
 * @param[in] parent  搜索起点迭代器（NULL 从根开始）
 * @param[in] tofind  待查找的菜单节点指针
 * @return 指向全局静态 `found` 的迭代器指针——调用方必须立即取用（下次查找会覆盖），
 *         未找到返回 NULL
 *
 * @note `gtk_tree_model_get()` 使用硬编码列号 6 而非 `COL_MENU` 符号常量，列序一旦
 *       调整需人工同步；属代码现状，本批仅登记不改。
 */
GtkTreeIter *gtktree_iter_find_node(GtkTreeIter *parent, struct menu *tofind)
{
    GtkTreeIter  iter;
    GtkTreeIter *child = &iter;
    gboolean     valid;
    GtkTreeIter *ret;

    valid = gtk_tree_model_iter_children(model2, child, parent);

    while (valid) {
        struct menu *menu;

        gtk_tree_model_get(model2, child, 6, &menu, -1);

        if (menu == tofind) {
            memcpy(&found, child, sizeof(GtkTreeIter));
            return &found;
        }

        ret = gtktree_iter_find_node(child, tofind);

        if (ret) {
            return ret;
        }

        valid = gtk_tree_model_iter_next(model2, child);
    }

    return NULL;
}

/**
 * @brief 增量同步：把 menu 子树 `src` 的变化写回模型 `model2` 的子树 `dst`
 *
 * @details `src == &rootmenu` 时重置递归缩进 `indent`。以双游标并行遍历：菜单孩子
 * `child1` 与模型兄弟行 `child2`。不可见（`menu_is_visible()` 为假）且未开 show_all
 * 的行删除（先经 `gtktree_iter_find_node()` 确认存在）；`menu1 != menu2` 时若模型
 * 缺少该菜单则 `gtk_tree_store_insert_before()` 插入并 `set_node(fill_row())`，
 * 若内容错位则删当前行后 `goto reparse` 重比；对齐且 `SYMBOL_CHANGED` 置位时仅
 * `set_node()` 刷新本行。随后递归 `update_tree(child1, child2)`（indent 加一）并
 * 前移模型游标。除受影响节点外不动其他行，展开状态得以保留。
 *
 * @param[in] src 菜单树的子树根（通常 `&rootmenu` 或 `browsed`）
 * @param[in] dst 模型中对应的父迭代器（NULL 表示根层级）
 *
 * @note 局部变量 `prop` 赋值自 `child1->prompt` 后从未使用（`ptype` 也未从这里取），
 *       属死代码；属代码现状，本批仅登记不改。
 */
static void update_tree(struct menu *src, GtkTreeIter *dst)
{
    struct menu     *child1;
    GtkTreeIter      iter, tmp;
    GtkTreeIter     *child2 = &iter;
    gboolean         valid;
    GtkTreeIter     *sibling;
    struct symbol   *sym;
    struct property *prop;
    struct menu     *menu1, *menu2;

    if (src == &rootmenu) {
        indent = 1;
    }

    valid = gtk_tree_model_iter_children(model2, child2, dst);

    for (child1 = src->list; child1; child1 = child1->next) {

        prop = child1->prompt;
        sym  = child1->sym;

    reparse:
        menu1 = child1;

        if (valid) {
            gtk_tree_model_get(model2, child2, COL_MENU, &menu2, -1);
        } else {
            menu2 = NULL;  // force adding of a first child
        }

#ifdef DEBUG
        printf("%*c%s | %s\n", indent, ' ', menu1 ? menu_get_prompt(menu1) : "nil", menu2 ? menu_get_prompt(menu2) : "nil");
#endif

        if (!menu_is_visible(child1) && !show_all) {  // remove node
            if (gtktree_iter_find_node(dst, menu1) != NULL) {
                memcpy(&tmp, child2, sizeof(GtkTreeIter));
                valid = gtk_tree_model_iter_next(model2, child2);
                gtk_tree_store_remove(tree2, &tmp);

                if (!valid) {
                    return;        // next parent
                } else {
                    goto reparse;  // next child
                }
            } else {
                continue;
            }
        }

        if (menu1 != menu2) {
            if (gtktree_iter_find_node(dst, menu1) == NULL) {  // add node
                if (!valid && !menu2) {
                    sibling = NULL;
                } else {
                    sibling = child2;
                }

                gtk_tree_store_insert_before(tree2, child2, dst, sibling);
                set_node(child2, menu1, fill_row(menu1));

                if (menu2 == NULL) {
                    valid = TRUE;
                }
            } else {  // remove node
                memcpy(&tmp, child2, sizeof(GtkTreeIter));
                valid = gtk_tree_model_iter_next(model2, child2);
                gtk_tree_store_remove(tree2, &tmp);

                if (!valid) {
                    return;        // next parent
                } else {
                    goto reparse;  // next child
                }
            }
        } else if (sym && (sym->flags & SYMBOL_CHANGED)) {
            set_node(child2, menu1, fill_row(menu1));
        }

        indent++;
        update_tree(child1, child2);
        indent--;

        valid = gtk_tree_model_iter_next(model2, child2);
    }
}

/**
 * @brief 从指定菜单节点起递归重建整棵可见树（单视图/分栏/完整视图）
 *
 * @details 全局 `tree` 决定绘制目标存储（tree1 或 tree2）。`menu == &rootmenu` 时
 * 重置 `indent` 与 `current`。逐个遍历孩子节点：清 `SYMBOL_CHANGED`；SPLIT 视图下
 * 按 `MENU_ROOT` 标志过滤——tree1 只显示根菜单链、tree2 只显示根菜单的子树；
 * 可见或 show_all 的孩子经 `place_node(fill_row())` 入树；非 FULL 视图遇到 P_MENU
 * 且目标是 tree2 时不再下钻（留给进入菜单后重绘）；SINGLE 的根节点、FULL、SPLIT
 * 三种情形 `indent` 加一后递归下钻。
 *
 * @param[in] menu 起点菜单节点（`&rootmenu`、`current` 或 `browsed`）
 */
static void display_tree(struct menu *menu)
{
    struct symbol   *sym;
    struct property *prop;
    struct menu     *child;
    enum prop_type   ptype;

    if (menu == &rootmenu) {
        indent  = 1;
        current = &rootmenu;
    }

    for (child = menu->list; child; child = child->next) {
        prop  = child->prompt;
        sym   = child->sym;
        ptype = prop ? prop->type : P_UNKNOWN;

        if (sym) {
            sym->flags &= ~SYMBOL_CHANGED;
        }

        if ((view_mode == SPLIT_VIEW) && !(child->flags & MENU_ROOT) && (tree == tree1)) {
            continue;
        }

        if ((view_mode == SPLIT_VIEW) && (child->flags & MENU_ROOT) && (tree == tree2)) {
            continue;
        }

        if (menu_is_visible(child) || show_all) {
            place_node(child, fill_row(child));
        }

#ifdef DEBUG
        printf("%*c%s: ", indent, ' ', menu_get_prompt(child));
        printf("%s", child->flags & MENU_ROOT ? "rootmenu | " : "");
        dbg_print_ptype(ptype);
        printf(" | ");

        if (sym) {
            dbg_print_stype(sym->type);
            printf(" | ");
            dbg_print_flags(sym->flags);
            printf("\n");
        } else {
            printf("\n");
        }

#endif

        if ((view_mode != FULL_VIEW) && (ptype == P_MENU) && (tree == tree2)) {
            continue;
        }

        /*
                        if (((menu != &rootmenu) && !(menu->flags & MENU_ROOT))
                    || (view_mode == FULL_VIEW)
                    || (view_mode == SPLIT_VIEW))*/
        if (((view_mode == SINGLE_VIEW) && (menu->flags & MENU_ROOT)) || (view_mode == FULL_VIEW) || (view_mode == SPLIT_VIEW)) {
            indent++;
            display_tree(child);
            indent--;
        }
    }
}

/**
 * @brief 重绘右框架 tree2 上当前浏览位置的子树（单视图/分栏视图）
 *
 * @details 先清空 tree2；SINGLE 视图从全局 `current` 起 `display_tree()`，
 * SPLIT 视图从 `browsed` 起（`tree` 此时应指向 tree2，由 `display_list()` 或
 * `init_tree_model()` 保证），最后展开全部节点。进入/返回菜单、切换显示全部选项
 * 等操作后调用。
 */
static void display_tree_part(void)
{
    if (tree2) {
        gtk_tree_store_clear(tree2);
    }

    if (view_mode == SINGLE_VIEW) {
        display_tree(current);
    } else if (view_mode == SPLIT_VIEW) {
        display_tree(browsed);
    }

    gtk_tree_view_expand_all(GTK_TREE_VIEW(tree2_w));
}

/**
 * @brief 重建左框架 tree1 的菜单列表（SPLIT 视图专用）
 *
 * @details 清空 tree1 后把全局 `tree` 临时切到 tree1，`display_tree(&rootmenu)`
 * 只绘入带 `MENU_ROOT` 的节点（过滤逻辑在 `display_tree()` 内），展开全部，最后把
 * `tree` 切回 tree2 以便后续 `display_tree_part()` 绘制右树。
 */
static void display_list(void)
{
    if (tree1) {
        gtk_tree_store_clear(tree1);
    }

    tree = tree1;
    display_tree(&rootmenu);
    gtk_tree_view_expand_all(GTK_TREE_VIEW(tree1_w));
    tree = tree2;
}

/**
 * @brief 预处理菜单树：给顶层菜单批量打上 `MENU_ROOT` 标记
 *
 * @details `conf_parse()` 之后、首次绘树之前调用一次。递归遍历：进入节点即置
 * `MENU_ROOT`；孩子是 P_MENU 提示时计数 `menu_cnt` 加一并独立作为新根递归（其子树
 * 不再继承本层标记），只有仍处非菜单层（`menu_cnt` 为 0）时才继续向下传播根标记。
 * SPLIT 视图的 `display_tree()` 依赖该标志区分左树（根菜单列表）与右树（子树）。
 *
 * @param[in,out] menu 当前处理的菜单节点（首次传 `&rootmenu`）
 */
void fixup_rootmenu(struct menu *menu)
{
    struct menu *child;
    static int   menu_cnt = 0;

    menu->flags |= MENU_ROOT;

    for (child = menu->list; child; child = child->next) {
        if (child->prompt && child->prompt->type == P_MENU) {
            menu_cnt++;
            fixup_rootmenu(child);
            menu_cnt--;
        } else if (!menu_cnt) {
            fixup_rootmenu(child);
        }
    }
}

/**
 * @brief gconf 入口：初始化界面、解析配置文件并进入 GTK 主循环
 *
 * @details 流程：未定义 `LKC_DIRECT_LINK` 时 `openconf_load()` 装入配置表；
 * 初始化 gettext 域与 UTF-8 编码；`gtk_init()`/`glade_init()`；按优先级确定 glade
 * 界面路径——`OPENCONF_SRCTREE` 环境变量 + "gconf.glade"、以 "/" 开头的 `av[0]`
 * 直接追加 ".glade"、否则当前目录 + `av[0]` + ".glade"；依次
 * `init_main_window()`/`init_tree_model()`/`init_left_tree()`/`init_right_tree()`。
 * 解析命令行：`-h`/`?` 打印用法并退出，随后把配置文件名（`av[1]` 或 `av[2]`）交给
 * `conf_parse()` → `fixup_rootmenu(&rootmenu)` → `conf_read(NULL)`；按初始
 * `view_mode`（默认 FULL_VIEW）绘制树后进入 `gtk_main()`。
 *
 * @param[in]     ac 参数个数
 * @param[in,out] av 参数向量，`av[1]` 为 kconfig 主文件名（可为 `-` 选项开头）
 * @return 固定 0（`-h` 分支经 `exit(0)` 提前退出）
 *
 * @note `case 'a'` 分支为空（showAll 被注释禁用），`-a` 选项实际无效；且 `ac == 1`
 *       无参数时仍读取 `av[1]`（标准保证其为 NULL）传给 `conf_parse()`，将引发
 *       空指针解引用；属代码现状，本批仅登记不改。
 */
int main(int ac, char *av[])
{
    const char *name;
    char       *env;
    gchar      *glade_file;

#ifndef LKC_DIRECT_LINK
    openconf_load();
#endif

    bindtextdomain(PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(PACKAGE, "UTF-8");
    textdomain(PACKAGE);

    /* GTK stuffs */
    gtk_set_locale();
    gtk_init(&ac, &av);
    glade_init();

    // add_pixmap_directory (PACKAGE_DATA_DIR "/" PACKAGE "/pixmaps");
    // add_pixmap_directory (PACKAGE_SOURCE_DIR "/pixmaps");

    /* Determine GUI path */
    env = getenv(OPENCONF_SRCTREE_ENVNAME);

    if (env) {
        glade_file = g_strconcat(env, "gconf.glade", NULL);
    } else if (av[0][0] == '/') {
        glade_file = g_strconcat(av[0], ".glade", NULL);
    } else {
        glade_file = g_strconcat(g_get_current_dir(), "/", av[0], ".glade", NULL);
    }

    /* Load the interface and connect signals */
    init_main_window(glade_file);
    init_tree_model();
    init_left_tree();
    init_right_tree();

    /* Conf stuffs */
    if (ac > 1 && av[1][0] == '-') {
        switch (av[1][1]) {
            case 'a':
                // showAll = 1;
                break;

            case 'h':
            case '?':
                printf("%s <config>\n", av[0]);
                exit(0);
            default:
                break;
        }

        name = av[2];
    } else {
        name = av[1];
    }

    conf_parse(name);
    fixup_rootmenu(&rootmenu);
    conf_read(NULL);

    switch (view_mode) {
        case SINGLE_VIEW:
            display_tree_part();
            break;

        case SPLIT_VIEW:
            display_list();
            break;

        case FULL_VIEW:
            display_tree(&rootmenu);
            break;
        default:
            break;
    }

    gtk_main();

    return 0;
}

/**
 * @brief 配置变脏回调：同步"保存"按钮与"保存"菜单项的敏感度
 *
 * @details 经 `conf_set_changed_callback()` 注册（见 `init_main_window()`），由
 * kconfig 层在配置改动/写回时回调；`conf_get_changed()` 为真时激活工具栏
 * `save_btn`（button3）与菜单 `save_menu_item`（save1），否则禁用。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void conf_changed(void)
{
    bool changed = conf_get_changed();
    gtk_widget_set_sensitive(save_btn, changed);
    gtk_widget_set_sensitive(save_menu_item, changed);
}
