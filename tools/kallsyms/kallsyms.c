/**
 * @file tools/kallsyms/kallsyms.c
 * @brief 中文简要说明
 */
/* Generate assembler source containing symbol information
 *
 * Copyright 2002       by Kai Germaschewski
 *
 * This software may be used and distributed according to the terms
 * of the GNU General Public License, incorporated herein by reference.
 *
 * Usage: nm -n vmlinux | scripts/kallsyms [--all-symbols] > symbols.S
 *
 *      Table compression uses all the unused char codes on the symbols and
 *  maps these to the most used substrings (tokens). For instance, it might
 *  map char code 0xF7 to represent "write_" and then in every symbol where
 *  "write_" appears it can be replaced by 0xF7, saving 5 bytes.
 *      The used codes themselves are also placed in the table so that the
 *  decompresion can work without "special cases".
 *      Applied to kernel symbols, this usually produces a compression ratio
 *  of about 50%.
 *
 */

/**
 * @file kallsyms.c
 * @author Kai Germaschewski (kai.germaschewski@gmx.de)
 * @brief 构建期主机侧工具：把 nm 输出压缩并生成 kallsyms 汇编源
 *
 * @details 用法为 `nm -n vmlinux | kallsyms [--all-symbols] > symbols.S`。
 *          程序从标准输入逐行读入「地址 类型 符号名」，先记录 `_stext`/
 *          `_etext`、`_sinittext`/`_einittext` 等文本区间，再按地址排序并做
 *          两字符子串（token）压缩：`insert_real_symbols_in_table()` 先把
 *          实际用过的字符码各占一个表槽，`optimize_result()` 从 255 往下为
 *          空闲字符码挑选收益最大的双字符 token，`compress_symbols()` 在所有
 *          符号里就地替换并更新 `token_profit[]` 计数。最后 `write_src()`
 *          输出 `kallsyms_addresses`、`kallsyms_num_syms`、`kallsyms_names`、
 *          `kallsyms_markers`、`kallsyms_token_table`、`kallsyms_token_index`
 *          六张表的内联汇编，供内核在运行时按 `kallsyms_expand_symbol()`
 *          还原符号名。压缩率约 50%。
 *          本工具仅在构建主机上运行，不参与 hypervisor 自身运行期。
 */

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @name 通用常量
 *  @{ */
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof(arr[0])) /**< 数组元素个数 */
#endif

#define KSYM_NAME_LEN 128 /**< 展开后写入 `.asciz` 的符号名缓冲区上限（字节） */
/**@}*/

/**
 * @brief 一条符号表项：地址、压缩后长度、原始次序与符号名缓冲
 *
 * @details `sym` 的第 0 字节保存 nm 的类型字符（如 `T`/`t`/`A`），其后才是
 *          名字本身；`len` 记录含类型字符在内的有效字节数（不含结尾 NUL 终止符），
 *          分配时额外多留 1 字节存放终止符。
 */
struct sym_entry {
    uint64_t       addr;      /**< 符号地址（主机序） */
    uint32_t       len;       /**< `sym` 中有效字节数（类型字符 + 名字长度） */
    uint32_t       start_pos; /**< 读入时的原始下标，用作排序的稳定次序 */
    unsigned char *sym;       /**< `malloc` 出的名字缓冲，`sym[0]` 为类型字符 */
};

/**
 * @brief 一段文本区间的名字与解析结果
 *
 * @details `stext`/`etext` 是区间起止的符号名（如 `"_stext"`、`"_etext"`），
 *          `start`/`end` 由 `read_symbol_tr()` 在读表时回填；从未在 nm 输出中
 *          出现的区间保持全 0。
 */
struct text_range {
    const char *stext, *etext; /**< 区间起始/结束符号名 */
    uint64_t    start, end;    /**< 解析出的起始/结束地址，未解析时为 0 */
};

/** @name 全局构建状态
 *  @{ */
static uint64_t          _text         = 0; /**< `_text` 符号地址，用作相对换算基准 */
static struct text_range text_ranges[] = {
    {"_stext",     "_etext"    }, /**< 内核正文段 */
    {"_sinittext", "_einittext"}, /**< 初始化代码段 */
    {"_stext_l1",  "_etext_l1" }, /* Blackfin on-chip L1 inst SRAM */
    {"_stext_l2",  "_etext_l2" }, /* Blackfin on-chip L2 SRAM */
};
#define text_range_text     (&text_ranges[0]) /**< 正文区间的快捷别名 */
#define text_range_inittext (&text_ranges[1]) /**< inittext 区间的快捷别名 */

static struct sym_entry *table;       /**< 符号表项数组，由 `read_map()` 逐步 `realloc` */
static uint32_t          table_size,  /**< `table` 已分配的容量（项数） */
                         table_cnt;   /**< `table` 中有效项数 */
static int               all_symbols        = 0; /**< `--all-symbols`：不做文本区间过滤 */
static char              symbol_prefix_char = '\0'; /**< `--symbol-prefix=`：C 编译器加在符号前的字符 */

int token_profit[0x10000]; /**< 每个双字符 token（低字节+高字节<<8）的收益计数 */

/* the table that holds the result of the compression */
unsigned char best_table[256][2];   /**< 压缩结果：字符码 → 1 或 2 字节 token */
unsigned char best_table_len[256];  /**< 每个字符码在 `best_table` 中的展开长度 */
/**@}*/

/**
 * @brief 打印用法并退出
 *
 * @details 向 `stderr` 输出命令行格式说明后调用 `exit(1)`，不会返回。
 */
static void usage(void)
{
    fprintf(stderr, "Usage: kallsyms [--all-symbols] [--symbol-prefix=<prefix char>] < in.map > out.S\n");
    exit(1);
}

/*
 * This ignores the intensely annoying "mapping symbols" found
 * in ARM ELF files: $a, $t and $d.
 */
/**
 * @brief 判断是否为 ARM ELF 里的映射符号（`$a`/`$t`/`$d`）
 *
 * @details 首字符为 `'$'`、第二个字符属于 `"atd"`，且第三个字符是终止符或
 *          `'.'`（形如 `$d.0`）时判为映射符号。
 *
 * @param[in] str 符号名字符串（非空，至少 1 字节）
 * @return 是映射符号返回非 0；否则返回 0
 */
static inline int is_arm_mapping_symbol(const char *str)
{
    return str[0] == '$' && strchr("atd", str[1]) && (str[2] == '\0' || str[2] == '.');
}

/**
 * @brief 若符号是某个文本区间的边界符号，则回填该区间地址
 *
 * @details 遍历 `text_ranges[]`，与 `stext` 同名则写 `tr->start`，与 `etext`
 *          同名则写 `tr->end`，两者都视为「已消费」。
 *
 * @param[in] sym  去掉前缀字符后的符号名
 * @param[in] addr 该符号的地址
 * @return 命中某个区间边界返回 0；与任何区间都无关返回 1
 */
static int read_symbol_tr(const char *sym, uint64_t addr)
{
    size_t             i;
    struct text_range *tr;

    for (i = 0; i < ARRAY_SIZE(text_ranges); ++i) {
        tr = &text_ranges[i];

        if (strcmp(sym, tr->stext) == 0) {
            tr->start = addr;
            return 0;
        } else if (strcmp(sym, tr->etext) == 0) {
            tr->end = addr;
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 从 nm 风格的输入流读取一条符号并按规则决定收或弃
 *
 * @details 用 `fscanf(in, "%llx %c %499s\n", &s->addr, &stype, str)` 取「地址
 *          类型 名字」；读不满 3 项时（非 EOF 还会 `fgets` 丢弃该行残余）返回
 *          -1。名字若以 `symbol_prefix_char` 开头则跳过该前缀再判断：等于
 *          `"_text"` 时记录基准地址 `_text`；命中 `read_symbol_tr()` 的区间
 *          边界时只登记区间；类型为 `A`（绝对符号）时仅保留
 *          `__kernel_syscall_via_break`、`__kernel_syscall_via_epc`、
 *          `__kernel_sigtramp`、`__gp` 这几个有用的，其余丢弃；类型 `U`
 *          （未定义）与 ARM 映射符号丢弃；以 `'$'` 开头的 MIPS 局部符号
 *          （`$L123`）丢弃；类型 `N`（调试符号）丢弃。
 *          最终 `len = strlen(str) + 1`（用**含前缀**的原串长度），分配
 *          `len + 1` 字节，把类型字符放在 `sym[0]`、名字（仍含前缀字符）从
 *          `sym[1]` 起拷入，以便类型字符一起参与压缩。
 *
 * @param[in]  in 已打开的输入流（通常为标准输入）
 * @param[out] s  输出填充的符号表项；`s->sym` 由本函数 `malloc`，不释放
 * @return 成功读取并接受返回 0；该行读不出或按上述规则被丢弃返回 -1
 *
 * @note 内存不足时直接 `exit(EXIT_FAILURE)`；`%llx` 期望 `unsigned long long`
 *       而 `s->addr` 是 `uint64_t`，在两者宽度不同的平台上属未定义行为。
 *       属代码现状，本批仅登记不改。
 */
static int read_symbol(FILE *in, struct sym_entry *s)
{
    char  str[500];
    char *sym, stype;
    int   rc;

    rc = fscanf(in, "%llx %c %499s\n", &s->addr, &stype, str);

    if (rc != 3) {
        if (rc != EOF && fgets(str, 500, in) == NULL) {
            fprintf(stderr, "Read error or end of file.\n");
        }

        return -1;
    }

    sym = str;

    /* skip prefix char */
    if (symbol_prefix_char && str[0] == symbol_prefix_char) {
        sym++;
    }

    /* Ignore most absolute/undefined (?) symbols. */
    if (strcmp(sym, "_text") == 0) {
        _text = s->addr;
    } else if (read_symbol_tr(sym, s->addr) == 0)
        /* nothing to do */;
    else if (toupper(stype) == 'A') {
        /* Keep these useful absolute symbols */
        if (strcmp(sym, "__kernel_syscall_via_break") && strcmp(sym, "__kernel_syscall_via_epc") && strcmp(sym, "__kernel_sigtramp") &&
            strcmp(sym, "__gp")) {
            return -1;
        }
    } else if (toupper(stype) == 'U' || is_arm_mapping_symbol(sym)) {
        return -1;
    }
    /* exclude also MIPS ELF local symbols ($L123 instead of .L123) */
    else if (str[0] == '$') {
        return -1;
    }
    /* exclude debugging symbols */
    else if (stype == 'N') {
        return -1;
    }

    /* include the type field in the symbol name, so that it gets
     * compressed together */
    s->len = strlen(str) + 1;
    s->sym = malloc(s->len + 1);

    if (!s->sym) {
        fprintf(
            stderr, "kallsyms failure: "
                    "unable to allocate required amount of memory\n");
        exit(EXIT_FAILURE);
    }

    strcpy((char *)s->sym + 1, str);
    s->sym[0] = stype;

    return 0;
}

/**
 * @brief 判断符号地址是否落在任一已登记的文本区间内
 *
 * @details 对 `text_ranges[]` 逐项做闭区间判断 `start <= addr <= end`。
 *          从未在输入中出现过的区间两端都是 0，因此只会命中地址恰为 0 的符号。
 *
 * @param[in] s 待判定的符号表项
 * @return 落在任一区间内返回 1；都不落在返回 0
 */
static int symbol_valid_tr(struct sym_entry *s)
{
    size_t             i;
    struct text_range *tr;

    for (i = 0; i < ARRAY_SIZE(text_ranges); ++i) {
        tr = &text_ranges[i];

        if (s->addr >= tr->start && s->addr <= tr->end) {
            return 1;
        }
    }

    return 0;
}

/**
 * @brief 判断符号是否应进入最终符号表（两轮通过必须给出完全一致的列表）
 *
 * @details 名字起点 `offset` 默认 1（跳过 `sym[0]` 的类型字符），若开启了
 *          `--symbol-prefix=` 且名字确实带该前缀则再跳过 1 字节。未指定
 *          `--all-symbols` 时先用 `symbol_valid_tr()` 丢弃区间外的符号，并
 *          额外丢弃「地址恰等于 `_etext`/`_einittext` 但名字不是该边界符号」
 *          的项——这类同值符号会在两轮之间因 kallsyms 数据插入而移动，
 *          导致第二轮丢项、破坏两轮一致性。随后统一丢弃名字中含
 *          `"_compiled."` 的项，以及 `special_symbols[]` 列出的本工具自身
 *          产物符号与 ppC 链接器生成的 `_SDA_BASE_`/`_SDA2_BASE_`。
 *
 * @param[in] s 待判定的符号表项
 * @return 应保留返回 1；应丢弃返回 0
 */
static int symbol_valid(struct sym_entry *s)
{
    /* Symbols which vary between passes.  Passes 1 and 2 must have
     * identical symbol lists.  The kallsyms_* symbols below are only added
     * after pass 1, they would be included in pass 2 when --all-symbols is
     * specified so exclude them to get a stable symbol list.
     */
    static char *special_symbols[] = {
        "kallsyms_addresses", "kallsyms_num_syms", "kallsyms_names", "kallsyms_markers", "kallsyms_token_table", "kallsyms_token_index",

        /* Exclude linker generated symbols which vary between passes */
        "_SDA_BASE_",  /* ppc */
        "_SDA2_BASE_", /* ppc */
        NULL};
    int i;
    int offset = 1;

    /* skip prefix char */
    if (symbol_prefix_char && *(s->sym + 1) == symbol_prefix_char) {
        offset++;
    }

    /* if --all-symbols is not specified, then symbols outside the text
     * and inittext sections are discarded */
    if (!all_symbols) {
        if (symbol_valid_tr(s) == 0) {
            return 0;
        }

        /* Corner case.  Discard any symbols with the same value as
         * _etext _einittext; they can move between pass 1 and 2 when
         * the kallsyms data are added.  If these symbols move then
         * they may get dropped in pass 2, which breaks the kallsyms
         * rules.
         */
        if ((s->addr == text_range_text->end && strcmp((char *)s->sym + offset, text_range_text->etext)) ||
            (s->addr == text_range_inittext->end && strcmp((char *)s->sym + offset, text_range_inittext->etext))) {
            return 0;
        }
    }

    /* Exclude symbols which vary between passes. */
    if (strstr((char *)s->sym + offset, "_compiled.")) {
        return 0;
    }

    for (i = 0; special_symbols[i]; i++) {
        if (strcmp((char *)s->sym + offset, special_symbols[i]) == 0) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 循环读取整份符号清单，按需成倍扩容表数组
 *
 * @details 每轮先检查 `table_cnt >= table_size`，不足则 `table_size += 10000`
 *          并 `realloc`（失败即 `exit(1)`）；再调用 `read_symbol()`，被接受的
 *          项记录 `start_pos`（读入次序，供排序稳定化）并计数。
 *          以 `feof(in)` 作为唯一结束条件。
 *
 * @param[in] in 已打开的输入流（通常为标准输入）
 */
static void read_map(FILE *in)
{
    while (!feof(in)) {
        if (table_cnt >= table_size) {
            table_size += 10000;
            table = realloc(table, sizeof(*table) * table_size);

            if (!table) {
                fprintf(stderr, "out of memory\n");
                exit(1);
            }
        }

        if (read_symbol(in, &table[table_cnt]) == 0) {
            table[table_cnt].start_pos = table_cnt;
            table_cnt++;
        }
    }
}

/**
 * @brief 输出一个全局标号：先 `.globl`，再对齐伪指令，最后是标号本身
 *
 * @details 若设置了 `--symbol-prefix=`，标号前的 `.globl` 与定义行都加上该前缀
 *          字符；对齐伪指令写成 `ALGN` 宏，由 `write_src()` 输出的头部按
 *          `CONFIG_64BIT` 展开成 `.align 8` 或 `.align 4`。
 *
 * @param[in] label 标号名（不含前缀字符）
 */
static void output_label(char *label)
{
    if (symbol_prefix_char) {
        printf(".globl %c%s\n", symbol_prefix_char, label);
    } else {
        printf(".globl %s\n", label);
    }

    printf("\tALGN\n");

    if (symbol_prefix_char) {
        printf("%c%s:\n", symbol_prefix_char, label);
    } else {
        printf("%s:\n", label);
    }
}

/* uncompress a compressed symbol. When this function is called, the best table
 * might still be compressed itself, so the function needs to be recursive */
/**
 * @brief 递归展开一个压缩后的符号串
 *
 * @details 逐字节读 `data`：若 `best_table` 中该字符码对应「长度 1 且就是自己」
 *          （即 `insert_real_symbols_in_table()` 登记的真实字符），直接输出该
 *          字符；否则以 `best_table[c]`/`best_table_len[c]` 递归展开并把返回
 *          长度累加、写指针前移。循环结束后在 `result` 处补 NUL 终止符。
 *          由于 token 表本身也可能处于被压缩的状态（某个字符码对应的两字节里
 *          还含 token 码），必须递归而非单遍查表。
 *
 * @param[in]  data   压缩符号的起始字节
 * @param[in]  len    待展开的字节数
 * @param[out] result 展开结果缓冲区，调用者保证足够大；本函数负责写终止符
 * @return 展开后的字符数（不含终止符）
 */
static int expand_symbol(unsigned char *data, int len, char *result)
{
    int c, rlen, total = 0;

    while (len) {
        c = *data;

        /* if the table holds a single char that is the same as the one
         * we are looking for, then end the search */
        if (best_table[c][0] == c && best_table_len[c] == 1) {
            *result++ = c;
            total++;
        } else {
            /* if not, recurse and expand */
            rlen = expand_symbol(best_table[c], best_table_len[c], result);
            total += rlen;
            result += rlen;
        }

        data++;
        len--;
    }

    *result = 0;

    return total;
}

/**
 * @brief 把排序并压缩后的符号表输出为内联汇编源（stdout）
 *
 * @details 先输出 `PTR`/`ALGN` 两个宏（按 `CONFIG_64BIT` 在 `.quad`/`.align 8`
 *          与 `.long`/`.align 4` 之间切换）并把数据放入
 *          `.section .rodata, "a"`，随后依次输出六张表：
 *          ① `kallsyms_addresses`——每个符号一行 `PTR`，写的是绝对地址
 *          （原先按 `_text` 相对值输出的写法被 `#if 0` 关闭）；
 *          ② `kallsyms_num_syms`——符号个数 `table_cnt`；
 *          ③ `kallsyms_names`——每符号一行 `.byte 长度, 各字节`，长度为压缩后
 *          的 `len`，字节即 `sym[0..len-1]`（含类型字符），同时累计
 *          `off += len + 1`；
 *          ④ `kallsyms_markers`——每 256 个符号记录其在名字流中的起始偏移，
 *          供运行时定位第 n 个符号时先跳块再线性扫描；该数组按
 *          `(table_cnt + 255) / 256` 项 `malloc`，输出后 `free`；
 *          ⑤ `kallsyms_token_table`——对 256 个字符码逐一 `expand_symbol()`
 *          展开成可读字符串后用 `.asciz` 输出，并记录其字节偏移；
 *          ⑥ `kallsyms_token_index`——用 `.short` 输出各 token 在
 *          token 表中的偏移。
 *
 * @note `kallsyms_names` 的长度用 `.byte 0x%02x` 打印，`len` 超过 255 会被
 *       静默截断；`kallsyms_token_table` 直接把展开结果塞进 `.asciz "%s"`，
 *       既不转义双引号与反斜杠，也不过滤不可打印字符；两处展开都写入固定
 *       `KSYM_NAME_LEN`（128）字节的栈缓冲 `buf`，未做长度检查。
 *       属代码现状，本批仅登记不改。
 */
static void write_src(void)
{
    uint32_t  i, k, off;
    uint32_t  best_idx[256];
    uint32_t *markers;
    char      buf[KSYM_NAME_LEN];

    printf("#ifdef CONFIG_64BIT\n");
    printf("#define PTR .quad\n");
    printf("#define ALGN .align 8\n");
    printf("#else\n");
    printf("#define PTR .long\n");
    printf("#define ALGN .align 4\n");
    printf("#endif\n");

    printf("\t.section .rodata, \"a\"\n");

    /* Provide proper symbols relocatability by their '_text'
     * relativeness.  The symbol names cannot be used to construct
     * normal symbol references as the list of symbols contains
     * symbols that are declared static and are private to their
     * .o files.  This prevents .tmp_kallsyms.o or any other
     * object from referencing them.
     */
    output_label("kallsyms_addresses");

    for (i = 0; i < table_cnt; i++) {
#if 0

        if (toupper(table[i].sym[0]) != 'A') {
            if (_text <= table[i].addr)
                printf("\tPTR\t_text + %#llx\n",
                       table[i].addr - _text);
            else
                printf("\tPTR\t_text - %#llx\n",
                       _text - table[i].addr);
        } else {
            printf("\tPTR\t%#llx\n", table[i].addr);
        }

#else
        printf("\tPTR\t%#llx\n", table[i].addr);
#endif
    }

    printf("\n");

    output_label("kallsyms_num_syms");
    printf("\tPTR\t%d\n", table_cnt);
    printf("\n");

    /* table of offset markers, that give the offset in the compressed stream
     * every 256 symbols */
    markers = malloc(sizeof(uint32_t) * ((table_cnt + 255) / 256));

    if (!markers) {
        fprintf(
            stderr, "kallsyms failure: "
                    "unable to allocate required memory\n");
        exit(EXIT_FAILURE);
    }

    output_label("kallsyms_names");
    off = 0;

    for (i = 0; i < table_cnt; i++) {
        if ((i & 0xFF) == 0) {
            markers[i >> 8] = off;
        }

        printf("\t.byte 0x%02x", table[i].len);

        for (k = 0; k < table[i].len; k++) {
            printf(", 0x%02x", table[i].sym[k]);
        }

        printf("\n");

        off += table[i].len + 1;
    }

    printf("\n");

    output_label("kallsyms_markers");

    for (i = 0; i < ((table_cnt + 255) >> 8); i++) {
        printf("\tPTR\t%d\n", markers[i]);
    }

    printf("\n");

    free(markers);

    output_label("kallsyms_token_table");
    off = 0;

    for (i = 0; i < 256; i++) {
        best_idx[i] = off;
        expand_symbol(best_table[i], best_table_len[i], buf);
        printf("\t.asciz\t\"%s\"\n", buf);
        off += strlen(buf) + 1;
    }

    printf("\n");

    output_label("kallsyms_token_index");

    for (i = 0; i < 256; i++) {
        printf("\t.short\t%d\n", best_idx[i]);
    }

    printf("\n");
}

/* table lookup compression functions */

/**
 * @brief 统计一个符号里出现的全部相邻双字符 token 的收益（计数加一）
 *
 * @details 对 `i = 0 .. len-2` 累加
 *          `token_profit[symbol[i] + (symbol[i + 1] << 8)]`，即以低字节为低位、
 *          高字节为高位组成 16 位索引；重叠的 token（如 `"aaa"` 中的 `"aa"` 与
 *          `"aa"`）会被分别计数。
 *
 * @param[in] symbol 符号字节串（`sym[0]` 为类型字符，一并参与统计）
 * @param[in] len    字节数
 */
static void learn_symbol(unsigned char *symbol, int len)
{
    int i;

    for (i = 0; i < len - 1; i++) {
        token_profit[symbol[i] + (symbol[i + 1] << 8)]++;
    }
}

/**
 * @brief 撤销一个符号的全部 token 计数（与 `learn_symbol()` 配对）
 *
 * @details 遍历方式与 `learn_symbol()` 完全一致，只是把
 *          `token_profit[...]` 逐项减一；在符号被就地改写前后各调用一次，
 *          即可让收益统计始终反映当前表中的符号集合。
 *
 * @param[in] symbol 将被移除贡献的符号字节串
 * @param[in] len    改写前的字节数
 */
static void forget_symbol(unsigned char *symbol, int len)
{
    int i;

    for (i = 0; i < len - 1; i++) {
        token_profit[symbol[i] + (symbol[i + 1] << 8)]--;
    }
}

/* remove all the invalid symbols from the table and do the initial token count */
/**
 * @brief 剔除无效符号、原地压实表数组，并建立初始 token 收益统计
 *
 * @details 用双下标扫描（`i` 读、`pos` 写），只把 `symbol_valid()` 认可的项
 *          保留到 `table[pos]`，边保留边 `learn_symbol()` 累计 token 收益，
 *          最后把 `table_cnt` 收缩为 `pos`，使后续压缩只看有效符号。
 *
 * @note 被剔除项此前由 `read_symbol()` 分配的 `sym` 缓冲区不会被释放，
 *       工具退出时整体丢失；作为一次性构建工具不影响正确性，但存在泄漏。
 *       属代码现状，本批仅登记不改。
 */
static void build_initial_tok_table(void)
{
    uint32_t i, pos;

    pos = 0;

    for (i = 0; i < table_cnt; i++) {
        if (symbol_valid(&table[i])) {
            if (pos != i) {
                table[pos] = table[i];
            }

            learn_symbol(table[pos].sym, table[pos].len);
            pos++;
        }
    }

    table_cnt = pos;
}

/**
 * @brief 在字节串里查找一个双字符 token 的首次出现位置
 *
 * @details 扫描 `i = 0 .. len-2`，比较 `str[i]`/`str[i + 1]` 与 `token[0]`/
 *          `token[1]`；只做两字节匹配，因此返回的是**重叠**位置中最早的一个。
 *
 * @param[in] str   待搜索的符号字节串
 * @param[in] len   有效字节数
 * @param[in] token 两字符 token（`token[0]` 在前）
 * @return 命中返回指向该 token 首字符的指针；未命中返回 NULL
 */
static void *find_token(unsigned char *str, int len, unsigned char *token)
{
    int i;

    for (i = 0; i < len - 1; i++) {
        if (str[i] == token[0] && str[i + 1] == token[1]) {
            return &str[i];
        }
    }

    return NULL;
}

/**
 * @brief 用一个 token 码替换所有有效符号中该 token 的全部出现，并刷新收益计数
 *
 * @details 对表内每个符号：先用 `find_token()` 找第一次出现，找不到就跳过；
 *          找到则先 `forget_symbol()` 撤销该符号旧字节串的 token 贡献，随后进入
 *          替换循环——把命中位置写成单字节 `idx`（`best_table` 的槽号），
 *          `memmove` 把其后内容整体前移一字节以抹掉 token 的第二个字符，
 *          `len` 相应减一；接着从该位置继续 `find_token()`，直到剩余长度不足
 *          2 或不再出现。循环结束后写回 `table[i].len` 并用 `learn_symbol()`
 *          重新登记新字节串的 token 贡献，于是 `token_profit[]` 始终反映当前
 *          压缩状态，下一轮 `find_best_token()` 才能选出仍然划算的 token。
 *
 * @param[in]     str 待替换的双字符 token（2 字节）
 * @param[in]     idx 用来替换该 token 的表槽号（写入符号的单字节值）
 *
 * @note 形参 `str` 实际指向 `best_table[idx]`，替换过程中若符号里本就含有
 *       `idx` 这个字节值，会与真正的字符码混淆；算法依靠
 *       `insert_real_symbols_in_table()` 只占用「出现过的字符码」槽位来避免
 *       冲突，本身不做额外校验。属代码现状，本批仅登记不改。
 */
static void compress_symbols(unsigned char *str, int idx)
{
    uint32_t       i, len, size;
    unsigned char *p1, *p2;

    for (i = 0; i < table_cnt; i++) {

        len = table[i].len;
        p1  = table[i].sym;

        /* find the token on the symbol */
        p2  = find_token(p1, len, str);

        if (!p2) {
            continue;
        }

        /* decrease the counts for this symbol's tokens */
        forget_symbol(table[i].sym, len);

        size = len;

        do {
            *p2 = idx;
            p2++;
            size -= (p2 - p1);
            memmove(p2, p2 + 1, size);
            p1 = p2;
            len--;

            if (size < 2) {
                break;
            }

            /* find the token on the symbol */
            p2 = find_token(p1, size, str);

        } while (p2);

        table[i].len = len;

        /* increase the counts for this symbol's new tokens */
        learn_symbol(table[i].sym, len);
    }
}

/**
 * @brief 选出当前收益最大的双字符 token
 *
 * @details 线性扫描 `token_profit[0 .. 0xFFFF]`，取严格大于当前最优者；
 *          种子 `bestprofit = -10000` 保证即便全部计数为 0 也会返回一个下标
 *          （通常是 0），由调用者再用 `token_profit[best] == 0` 判断「已无
 *          可赚的 token」。
 *
 * @return 收益最大的 token 索引（低字节 + 高字节<<8，范围 0 .. 0xFFFF）
 */
static int find_best_token(void)
{
    int i, best, bestprofit;

    bestprofit = -10000;
    best       = 0;

    for (i = 0; i < 0x10000; i++) {
        if (token_profit[i] > bestprofit) {
            best       = i;
            bestprofit = token_profit[i];
        }
    }

    return best;
}

/* this is the core of the algorithm: calculate the "best" table */
/**
 * @brief 压缩算法核心：自高向低为空闲表槽挑选收益最大的 token
 *
 * @details 从槽号 255 递减到 0（把 NUL 终止符 所在的 0 号槽留到最后，使
 *          `compress_symbols()` 可以照常使用以 NUL 终止符 结尾的字符串处理习惯）。
 *          只处理 `best_table_len[i] == 0` 的空闲槽——已被真实字符码占用的槽
 *          保持「长度 1、内容就是自己」不动。每轮用 `find_best_token()` 选出
 *          收益最大的 token，一旦其收益为 0 说明再无划算的替换，立即结束；
 *          否则把该 token 的两个字符写入槽 `i`、长度置 2，并调用
 *          `compress_symbols(best_table[i], i)` 在所有符号里完成替换与计数刷新。
 *
 * @note 槽号即写入符号的单字节编码，故最多只能建立 256 个 token；表槽用尽或
 *       收益归零即停止，不保证全局最优（贪心）。属代码现状，本批仅登记不改。
 */
static void optimize_result(void)
{
    int i, best;

    /* using the '\0' symbol last allows compress_symbols to use standard
     * fast string functions */
    for (i = 255; i >= 0; i--) {

        /* if this table slot is empty (it is not used by an actual
         * original char code */
        if (!best_table_len[i]) {

            /* find the token with the breates profit value */
            best = find_best_token();

            if (token_profit[best] == 0) {
                break;
            }

            /* place it in the "best" table */
            best_table_len[i] = 2;
            best_table[i][0]  = best & 0xFF;
            best_table[i][1]  = (best >> 8) & 0xFF;

            /* replace this token in all the valid symbols */
            compress_symbols(best_table[i], i);
        }
    }
}

/* start by placing the symbols that are actually used on the table */
/**
 * @brief 重置 token 表，并让每个实际出现过的字符码各占一个「长度 1」槽位
 *
 * @details 先把 `best_table` 与 `best_table_len` 整体清零，再扫描表中所有符号
 *          的每个字节 `c`，令 `best_table[c][0] = c`、`best_table_len[c] = 1`。
 *          这样做的意义有二：解压时这些槽「自指」，`expand_symbol()` 靠
 *          「长度 1 且内容等于槽号」的判据直接输出字符而不会递归；同时这些槽
 *          不再被 `optimize_result()` 当作空闲槽用于存放新 token。
 *
 * @note 只登记「压缩前就出现在符号里的字符」，因此压缩后 token 槽号必须避开
 *       这些字符码；本函数在 `build_initial_tok_table()` 之后调用，统计范围
 *       是有效符号集合。属代码现状，本批仅登记不改。
 */
static void insert_real_symbols_in_table(void)
{
    uint32_t i, j, c;

    memset(best_table, 0, sizeof(best_table));
    memset(best_table_len, 0, sizeof(best_table_len));

    for (i = 0; i < table_cnt; i++) {
        for (j = 0; j < table[i].len; j++) {
            c                 = table[i].sym[j];
            best_table[c][0]  = c;
            best_table_len[c] = 1;
        }
    }
}

/**
 * @brief 压缩流程总入口：建表、登记真实字符、贪心选 token
 *
 * @details 依次调用 `build_initial_tok_table()`（剔除无效符号并统计 token
 *          收益）、`insert_real_symbols_in_table()`（占用出现过的字符码槽位），
 *          随后若 `table_cnt` 为 0 说明输入里没有任何可用符号，向 `stderr`
 *          报 `No valid symbol.` 并 `exit(1)`；最后由 `optimize_result()`
 *          完成贪心压缩。
 *
 * @note 有效性过滤发生在本阶段而非 `read_map()`，所以被丢弃符号占用的内存
 *       此时已经分配完毕。属代码现状，本批仅登记不改。
 */
static void optimize_token_table(void)
{
    build_initial_tok_table();

    insert_real_symbols_in_table();

    /* When valid symbol is not registered, exit to error */
    if (!table_cnt) {
        fprintf(stderr, "No valid symbol.\n");
        exit(1);
    }

    optimize_result();
}

/* guess for "linker script provide" symbol */
/**
 * @brief 猜测符号是否为链接脚本 `PROVIDE()` 生成的段边界符号
 *
 * @details 名字（跳过 `sym[0]` 的类型字符）长度须不小于 8 且以 `"__"` 开头，
 *          随后只要满足下列任一式即判定为是：`__start_XXXXX`、`__stop_XXXXX`、
 *          `__end_XXXXX`、`__XXXXX_start`、`__XXXXX_end`。这类符号是段的首尾
 *          指针，同地址时应排在真实符号之后。
 *
 * @param[in] se 待判定的符号表项
 * @return 形如链接脚本提供符号返回 1；否则返回 0
 *
 * @note 这里固定用 `se->sym + 1` 取名字，不像 `symbol_valid()` 那样考虑
 *       `--symbol-prefix=` 的前缀字符；启用前缀时（如 PPC 的 `'.'`）判定会
 *       因首两字符不是 `"__"` 而恒为 0。属代码现状，本批仅登记不改。
 */
static int may_be_linker_script_provide_symbol(const struct sym_entry *se)
{
    const char *symbol = (char *)se->sym + 1;
    int         len    = se->len - 1;

    if (len < 8) {
        return 0;
    }

    if (symbol[0] != '_' || symbol[1] != '_') {
        return 0;
    }

    /* __start_XXXXX */
    if (!memcmp(symbol + 2, "start_", 6)) {
        return 1;
    }

    /* __stop_XXXXX */
    if (!memcmp(symbol + 2, "stop_", 5)) {
        return 1;
    }

    /* __end_XXXXX */
    if (!memcmp(symbol + 2, "end_", 4)) {
        return 1;
    }

    /* __XXXXX_start */
    if (!memcmp(symbol + len - 6, "_start", 6)) {
        return 1;
    }

    /* __XXXXX_end */
    if (!memcmp(symbol + len - 4, "_end", 4)) {
        return 1;
    }

    return 0;
}

/**
 * @brief 统计符号名开头的下划线个数，用作排序的次要关键字
 *
 * @details 从首字符起数连续的 `'_'`，返回其个数（可为 0）。
 *
 * @param[in] str 符号名（不含 `sym[0]` 的类型字符）
 * @return 前导下划线的个数
 */
static int prefix_underscores_count(const char *str)
{
    const char *tail = str;

    while (*tail == '_') {
        tail++;
    }

    return tail - str;
}

/**
 * @brief `qsort` 比较函数：按地址、弱符号、链接脚本符号、下划线数、原始次序排序
 *
 * @details 依次比较：① `addr` 升序；② 是否弱符号（类型字符 `w`/`W`）——
 *          同地址时非弱（0）排在弱（1）之前；③ `may_be_linker_script_provide_symbol()`
 *          的结果，同地址时真实符号排在 `PROVIDE()` 符号之前；④ 前导下划线个数
 *          升序；⑤ 都相同时返回 `start_pos` 之差，保证稳定且不扰动其它符号次序。
 *
 * @param[in] a 指向待比较 `struct sym_entry` 的指针（由 qsort 传入）
 * @param[in] b 指向另一待比较 `struct sym_entry` 的指针
 * @return `a` 应排在 `b` 前返回负值，之后返回正值，等价返回 0
 */
static int compare_symbols(const void *a, const void *b)
{
    const struct sym_entry *sa;
    const struct sym_entry *sb;
    int                     wa, wb;

    sa = a;
    sb = b;

    /* sort by address first */
    if (sa->addr > sb->addr) {
        return 1;
    }

    if (sa->addr < sb->addr) {
        return -1;
    }

    /* sort by "weakness" type */
    wa = (sa->sym[0] == 'w') || (sa->sym[0] == 'W');
    wb = (sb->sym[0] == 'w') || (sb->sym[0] == 'W');

    if (wa != wb) {
        return wa - wb;
    }

    /* sort by "linker script provide" type */
    wa = may_be_linker_script_provide_symbol(sa);
    wb = may_be_linker_script_provide_symbol(sb);

    if (wa != wb) {
        return wa - wb;
    }

    /* sort by the number of prefix underscores */
    wa = prefix_underscores_count((const char *)sa->sym + 1);
    wb = prefix_underscores_count((const char *)sb->sym + 1);

    if (wa != wb) {
        return wa - wb;
    }

    /* sort by initial order, so that other symbols are left undisturbed */
    return sa->start_pos - sb->start_pos;
}

/**
 * @brief 按地址升序对整个符号表做原地排序
 *
 * @details 直接以 `compare_symbols()` 为比较函数调用 qsort(table, table_cnt,
 *          sizeof(struct sym_entry), ...)；排序必须在压缩之前完成，因为
 *          `kallsyms_addresses` 与 `kallsyms_names` 按下标一一对应。
 */
static void sort_symbols(void)
{
    qsort(table, table_cnt, sizeof(struct sym_entry), compare_symbols);
}

/**
 * @brief 工具入口：解析选项后依次读表、排序、压缩、输出汇编
 *
 * @details 有参数时逐个匹配：`"--all-symbols"` 置位全局 `all_symbols`，
 *          `"--symbol-prefix=<c>"` 取等号后的字符作为前缀（允许写成
 *          `"'x'"` 或 `"\"x\""` 的带引号形式，检测到首尾引号则跳过首引号）；
 *          其它参数一律 `usage()` 退出。无参数（`argc == 1`）直接继续。
 *          主流程为 `read_map(stdin)` → `sort_symbols()` →
 *          `optimize_token_table()` → `write_src()`，结果打印到标准输出。
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @return 恒返回 0（出错路径经 `usage()`/`exit()` 结束进程）
 *
 * @note `argc` 在正常 C 运行时下不可能小于 1，故 `else if (argc != 1)`
 *       的 `usage()` 分支实际不可达。属代码现状，本批仅登记不改。
 */
int main(int argc, char **argv)
{
    if (argc >= 2) {
        int i;

        for (i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--all-symbols") == 0) {
                all_symbols = 1;
            } else if (strncmp(argv[i], "--symbol-prefix=", 16) == 0) {
                char *p = &argv[i][16];

                /* skip quote */
                if ((*p == '"' && *(p + 2) == '"') || (*p == '\'' && *(p + 2) == '\'')) {
                    p++;
                }

                symbol_prefix_char = *p;
            } else {
                usage();
            }
        }
    } /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









else if (argc != 1) {
        usage();
    }

    read_map(stdin);
    sort_symbols();
    optimize_token_table();
    write_src();

    return 0;
}
