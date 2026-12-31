/**
 * @file tools/openconf/util.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002-2005 Roman Zippel <zippel@linux-m68k.org>
 * Copyright (C) 2002-2005 Sam Ravnborg <sam@ravnborg.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file util.c
 * @author Roman Zippel (zippel@linux-m68k.org)
 * @author Sam Ravnborg (sam@ravnborg.org)
 * @brief OpenConf 配置器的输入文件登记、Make 依赖片段生成与可扩展字符串工具
 *
 * @details 提供两组构建期主机侧小工具：
 *          - 文件与依赖：`file_lookup()` 按名字在链表 `file_list` 里去重登记
 *            被 `source`/被解析的 Kconfig 文件，`file_write_dep()` 把这张表连同
 *            环境符号（`sym_env_list`）写成一段 GNU Make 片段（默认输出到
 *            `.openconf.d`），供构建系统 `include` 后跟踪「改了哪个 Kconfig
 *            或哪个环境变量就得重新生成配置」；
 *          - 可扩展字符串 `struct gstr`：`str_new()`/`str_assign()` 建串，
 *            `str_append()`/`str_printf()` 追加，`str_get()` 只读取，`str_free()`
 *            释放。菜单/帮助文本（`mconf.c`、`qconf.cc`、`gconf.c`）都用它拼接。
 *          本文件不参与 hypervisor 运行期。
 *
 * @note 只包含 `<string.h>` 与 `"openconf.h"`，`malloc`/`strdup`/`realloc`/`getenv`/
 *       `rename`/`fopen` 之类全靠编译器对内置函数的隐式声明（`-Wall` 会报
 *       `implicit declaration`）；`va_list` 则由 `<stdio.h>` 间接带出。
 *       属代码现状，本批仅登记不改。
 */

#include <string.h>
#include "openconf.h"

/**
 * @brief 按文件名在已解析文件链表里查找，未登记过则新建并挂到表头
 *
 * @details 线性遍历全局 `file_list` 做 `strcmp` 去重；命中时直接返回既有节点，
 *          保证同一个 Kconfig 文件被多次 `source` 也只对应一个 `struct file`。
 *          未命中时 `malloc` + `memset` 清零，`name` 用 `strdup` 复制（故本函数
 *          不持有传入缓冲区的所有权），再**头插**进 `file_list` 成为新表头。
 *          表头插入意味着 `file_write_dep()` 输出的依赖列表与 `source` 顺序相反。
 *          `parent`/`lineno`/`flags` 字段由调用方（`zconf_nextfile()`）后续填写。
 *
 * @param[in] name 文件名（与 `source` 语句里一致的路径串），不会被修改或释放
 * @return 该文件名对应的 `struct file` 节点，进程生命周期内常驻，不释放
 *
 * @note `malloc`/`strdup` 返回值未判空即使用，内存耗尽时会解引用空指针。
 *       去重只用 `strcmp` 比较原始路径串，不做任何规范化，`Kconfig`、`./Kconfig`
 *       与 `sub/Kconfig` 这类指向同一文件的写法会被登记成不同节点，
 *       `file_list` 因此可能重复、`FILE_BUSY` 循环包含检测也会漏判。
 *       属代码现状，本批仅登记不改。
 */
struct file *file_lookup(const char *name)
{
    struct file *file;

    for (file = file_list; file; file = file->next) {
        if (!strcmp(name, file->name)) {
            return file;
        }
    }

    file = malloc(sizeof(*file));
    memset(file, 0, sizeof(*file));
    file->name = strdup(name);
    file->next = file_list;
    file_list  = file;
    return file;
}

/**
 * @brief 生成 GNU Make 的依赖片段，跟踪所有 Kconfig 输入文件与环境变量
 *
 * @details 输出格式（先写当前目录上层的临时文件 `..config.tmp`，成功后 `rename`
 *          到 `name`，避免半成品被 make 读到）：
 *          - `deps_config := \` 起头，随后逐个 `file_list` 项写成制表符缩进的
 *            一行，只有非表尾元素带续行反斜杠；
 *          - 空行后写出「自动配置文件」这一目标：`<tmppath>/<autoconfig>: \\\n\t$(deps_config)`；
 *            其中 `tmppath` 取环境变量 `OPENCONF_TMPDIR`（默认 `./tmp`），
 *            `autoconfig` 取 `OPENCONF_AUTOCONFIG`（默认 `openconf.conf`）；
 *          - 遍历 `sym_env_list`（`option env="VAR"` 登记的符号），经
 *            `sym_get_env_prop()`/`prop_get_symbol()` 取出对应的环境变量符号，
 *            用当前环境值生成 `ifneq "$(VAR)" "值"` / `<目标>: FORCE` / `endif`
 *            三行——环境变量一变即强制重建；无该环境的按空串比较；
 *          - 末尾 `\n$(deps_config): ;\n` 给依赖列表本身一个空规则。
 *          `name` 为 NULL 时固定写 `.openconf.d`；`conf_write_autoconf()` 传入的是
 *          `<tmppath>/<autoconfig>.cmd`。
 *          所有 `snprintf` 都先检查是否溢出到 `PATH_MAX`（本仓库 fallback 为 1024）缓冲区。
 *
 * @param[in] name 依赖文件的落盘路径；NULL 表示默认 `.openconf.d`
 * @return 成功返回 0；任一路径拼接溢出或临时文件打不开返回 1（不打印任何错误信息）
 *
 * @note 三处健壮性问题：临时文件名 `..config.tmp` 是硬编码且与 `name` 不在同一目录，
 *       并发运行会互相覆盖；`rename()` 返回值被忽略，重命名失败仍返回 0；
 *       失败路径不输出诊断。属代码现状，本批仅登记不改。
 */
int file_write_dep(const char *name)
{
    char          *tname, path[PATH_MAX], tmppath[PATH_MAX];
    struct symbol *sym, *env_sym;
    struct expr   *e;
    struct file   *file;
    FILE          *out;

    tname = getenv(OPENCONF_TMPDIR_ENVNAME);

    if (!tname) {
        tname = OPENCONF_TMPDIR_DEFAULT;
    }

    if (snprintf(tmppath, sizeof(tmppath), "%s", tname) >= sizeof(tmppath)) {
        return 1;
    }

    if (!name) {
        name = ".openconf.d";
    }

    tname = getenv(OPENCONF_AUTOCONFIG_ENVNAME);

    if (!tname) {
        tname = OPENCONF_AUTOCONFIG_DEFAULT;
    }

    if (snprintf(path, sizeof(path), "%s/%s", tmppath, tname) >= sizeof(path)) {
        return 1;
    }

    out = fopen("..config.tmp", "w");

    if (!out) {
        return 1;
    }

    fprintf(out, "deps_config := \\\n");

    for (file = file_list; file; file = file->next) {
        if (file->next) {
            fprintf(out, "\t%s \\\n", file->name);
        } else {
            fprintf(out, "\t%s\n", file->name);
        }
    }

    fprintf(
        out,
        "\n%s: \\\n"
        "\t$(deps_config)\n\n",
        path);

    expr_list_for_each_sym(sym_env_list, e, sym)
    {
        struct property *prop;
        const char      *value;

        prop    = sym_get_env_prop(sym);
        env_sym = prop_get_symbol(prop);

        if (!env_sym) {
            continue;
        }

        value = getenv(env_sym->name);

        if (!value) {
            value = "";
        }

        fprintf(out, "ifneq \"$(%s)\" \"%s\"\n", env_sym->name, value);
        fprintf(out, "%s: FORCE\n", path);
        fprintf(out, "endif\n");
    }

    fprintf(out, "\n$(deps_config): ;\n");
    fclose(out);
    rename("..config.tmp", name);
    return 0;
}

/**
 * @brief 新建一个内容为空串的可扩展字符串，预分配 64 字节
 *
 * @details `calloc` 出 64 字节全 0 缓冲，故 `gs->s` 是合法的空 C 串，
 *          `str_append()` 可直接 `strlen`/`strcat`；`len` 记录的是**已分配容量**
 *          而非当前长度。返回值按值传出，缓冲区所有权随之交给调用者，
 *          用完后需 `str_free()`。
 *
 * @return 初始化好的 `struct gstr`（`s` 指向 64 字节零缓冲，`len` 为 64）
 *
 * @note `calloc` 失败时不检查，返回的 `gs.s` 为 NULL，后续 `str_append()` 会崩溃。
 *       属代码现状，本批仅登记不改。
 */
struct gstr str_new(void)
{
    struct gstr gs;
    gs.s   = calloc(1, sizeof(char) * 64);
    gs.len = 64;
    return gs;
}

/**
 * @brief 用给定字符串新建一个可扩展字符串（精确分配，不留增长余量）
 *
 * @details `strdup(s)` 复制内容，`len` 记为 `strlen(s) + 1`（含结尾 NUL 终止符）。
 *          与 `str_new()` 不同，这里没有空闲容量，紧接着 `str_append()` 一定触发一次
 *          `realloc`。缓冲区所有权交给调用者，需 `str_free()` 释放。
 *
 * @param[in] s 初始内容，只读取不持有
 * @return 持有独立副本的 `struct gstr`
 *
 * @note `s` 为 NULL 时 `strlen`/`strdup` 直接崩溃，`strdup` 失败也未检查。
 *       属代码现状，本批仅登记不改。
 */
struct gstr str_assign(const char *s)
{
    struct gstr gs;
    gs.s   = strdup(s);
    gs.len = strlen(s) + 1;
    return gs;
}

/**
 * @brief 释放可扩展字符串的缓冲区并把结构复位成空
 *
 * @details `free(gs->s)` 后把 `s` 置 NULL、`len` 归零，因此重复调用安全
 *          （`free(NULL)` 是空操作）。注意 `gs` 本身通常嵌在调用者的栈帧里，
 *          本函数不负责释放它。
 *
 * @param[in,out] gs 待释放的可扩展字符串；返回后 `s` 为 NULL、`len` 为 0，
 *                   不得再交给 `str_append()`/`str_get()` 使用
 */
void str_free(struct gstr *gs)
{
    if (gs->s) {
        free(gs->s);
    }

    gs->s   = NULL;
    gs->len = 0;
}

/**
 * @brief 向可扩展字符串尾部追加一个 C 串，必要时按精确大小扩容
 *
 * @details 先算 `strlen(gs->s) + strlen(s) + 1`：超过现有容量 `gs->len` 时
 *          `realloc` 到该长度并更新 `len`，最后 `strcat` 拼上 `s`。
 *          不变式是「`gs->s` 始终为合法 NUL 结尾串、`gs->len` 为已分配容量」，
 *          所以 `str_new()` 的 64 字节零缓冲是必须的起点。
 *          由于每次追加都重走一遍 `strlen(gs->s)`，长文本逐段拼接是 O(n^2)。
 *          `s` 为 NULL 时整段跳过，等价于空追加。
 *
 * @param[in,out] gs 目标可扩展字符串；其 `s`/`len` 可能被本函数改写
 * @param[in]     s  待追加的内容，只读取不持有；NULL 表示什么都不做
 *
 * @note 对 `str_free()` 之后（`s == NULL`）的 `gs` 再调用本函数会解引用空指针，
 *       `realloc` 失败也未检查。属代码现状，本批仅登记不改。
 */
void str_append(struct gstr *gs, const char *s)
{
    size_t l;

    if (s) {
        l = strlen(gs->s) + strlen(s) + 1;

        if (l > gs->len) {
            gs->s   = realloc(gs->s, l);
            gs->len = l;
        }

        strcat(gs->s, s);
    }
}

/**
 * @brief 按 `printf` 格式渲染一段文本并追加到可扩展字符串
 *
 * @details 走变参 → `vsnprintf()` 到栈上 10000 字节缓冲 → `str_append()` 三步，
 *          因此扩容与拼接语义完全继承 `str_append()`。
 *          `fmt` 及后续变参的约定同 `printf`；菜单/帮助文本的缩进与多语言提示
 *          （`mconf.c` 里大量 `%*c`、`_( )` 用法）都依赖本函数。
 *
 * @param[in,out] gs  目标可扩展字符串
 * @param[in]     fmt `printf` 风格格式串（本函数自身不消费其所有权）
 * @param[in]     ... 与 `fmt` 一一对应的变参
 *
 * @note 缓冲区固定 10000 字节，`vsnprintf` 超长时静默截断且无人告知调用者；
 *       函数返回 `void`，也无法上报失败。属代码现状，本批仅登记不改。
 */
void str_printf(struct gstr *gs, const char *fmt, ...)
{
    va_list ap;
    char    s[10000]; /* 定长 10000 字节，按“足够大”粗略估计，超出即被截断 */
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    str_append(gs, s);
    va_end(ap);
}

/**
 * @brief 取得可扩展字符串当前的内容（只读视图）
 *
 * @details 直接返回内部缓冲区指针，不做拷贝；返回串的有效期到下一次
 *          `str_append()`/`str_printf()`（可能 `realloc`）或 `str_free()` 为止，
 *          调用方需要长期保留时必须自行复制。
 *
 * @param[in] gs 目标可扩展字符串
 * @return 指向以 NUL 终止符 结尾内容的指针，未经任何写入的 `gs` 返回空串
 */
const char */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









str_get(struct gstr *gs)
{
    return gs->s;
}
