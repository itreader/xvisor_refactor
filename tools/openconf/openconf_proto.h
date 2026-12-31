/**
 * @file openconf_proto.h
 * @author Roman Zippel (zippel@linux-m68k.org)
 * @brief 以 `P()` 宏集中声明 OpenConf 各模块对外接口的清单，可被重复包含展开。
 *
 * @details 本文件刻意不带包含保护：它由别处在定义好 `P()` 宏之后包含，
 * 每次包含都以不同方式展开同一份清单，用完立即 `#undef P`。三个消费点：
 *  - `openconf.h`：定义 `P(name, type, arg)` 后包含。若构建时指定
 *    `OPENCONF_DIRECT_LINK`，展开为 `extern type name arg` 的普通声明；
 *    否则展开为 `extern type(*name_p) arg` 的函数指针声明，
 *    指针本体由 Makefile 从本文件生成的 `openconf_defs.h` 提供；
 *  - `openconf_load.c`：两次包含同一文件，第二次用 `P()` 拼接符号名调用
 *    `dlsym()`，把运行期加载的 `libopenconf.so` 里的实现逐个绑到上述指针上；
 *  - Makefile：把本文件作为输入生成 `openconf_defs.h`。
 *
 * 清单按实现文件分组，即配置器的模块边界：
 *  - confdata.c：配置的解析、读取与三种写出（.config、openconf.conf、
 *    openconf.h），外加“已修改”标志与其回调；
 *  - `menu.c`：菜单树可见性、提示文本、根/父菜单回溯与帮助文本查询，
 *    `rootmenu` 是全局根菜单对象；
 *  - `symbol.c`：符号哈希表、按名/按模式查找、求值、三态与字符串赋值、
 *    属性（choice/default）获取；
 *  - `expr.c`：表达式类型排序比较与带回调的表达式打印。
 *
 * 前端只通过这些接口操作符号与菜单，不直接访问内部数据结构，
 * 因此动态链接形态下前端可以完全不含实现代码。
 *
 * @note `P(rootmenu, struct menu, )` 的第三个实参为空，展开后是变量声明
 *    （`extern struct menu rootmenu;`）而非函数原型；`P(symbol_hash, ...)` 同理，
 *    其第三参数写成 `[SYMBOL_HASHSIZE]` 形式以声明数组。清单里混放函数与全局变量，
 *    依赖 `P()` 宏对两种形态同样可用。属代码现状，本批仅登记不改。
 */

/* confdata.c */
P(conf_parse, void, (const char *name));
P(conf_read, int, (const char *name));
P(conf_read_simple, int, (const char *name, int));
P(conf_write_defconfig, int, (const char *name));
P(conf_write, int, (const char *name));
P(conf_write_autoconf, int, (void));
P(conf_get_changed, bool, (void));
P(conf_set_changed_callback, void, (void (*fn)(void)));

/* menu.c */
P(rootmenu, struct menu, );

P(menu_is_visible, bool, (struct menu * menu));
P(menu_get_prompt, const char *, (struct menu * menu));
P(menu_get_root_menu, struct menu *, (struct menu * menu));
P(menu_get_parent_menu, struct menu *, (struct menu * menu));
P(menu_has_help, bool, (struct menu * menu));
P(menu_get_help, const char *, (struct menu * menu));

/* symbol.c */
P(symbol_hash, struct symbol *, [SYMBOL_HASHSIZE]);

P(sym_lookup, struct symbol *, (const char *name, int flags));
P(sym_find, struct symbol *, (const char *name));
P(sym_re_search, struct symbol **, (const char *pattern));
P(sym_type_name, const char *, (enum symbol_type type));
P(sym_calc_value, void, (struct symbol * sym));
P(sym_get_type, enum symbol_type, (struct symbol * sym));
P(sym_tristate_within_range, bool, (struct symbol * sym, tristate tri));
P(sym_set_tristate_value, bool, (struct symbol * sym, tristate tri));
P(sym_toggle_tristate_value, tristate, (struct symbol * sym));
P(sym_string_valid, bool, (struct symbol * sym, const char *newval));
P(sym_string_within_range, bool, (struct symbol * sym, const char *str));
P(sym_set_string_value, bool, (struct symbol * sym, const char *newval));
P(sym_is_changable, bool, (struct symbol * sym));
P(sym_get_choice_prop, struct property *, (struct symbol * sym));
P(sym_get_default_prop, struct property *, (struct symbol * sym));
P(sym_get_string_default, const char *, (struct symbol * sym));
P(sym_get_string_value, const char *, (struct symbol * sym));

P(prop_get_type_name, const char *, (enum prop_type type));

/* expr.c */
P(expr_compare_type, int, (enum expr_type t1, enum expr_type t2));
P(expr_print, void, (struct expr * e, void (*fn)(void *, struct symbol *, const char *), void *data, int prevtoken));
