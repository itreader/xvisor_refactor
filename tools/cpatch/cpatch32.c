
/**
 * @file cpatch32.c
 * @author 原作者未署名（见仓库 git 历史）
 * @brief 主机侧脚本化 32 位 ELF 就地补丁工具（cpatch32）
 *
 * @details 用法为「cpatch32 elf文件 是否大端 [补丁脚本]」，脚本缺省从标准
 *          输入读取。程序经 `libelf32` 以读写方式打开 ELF，把脚本逐行解析成以
 *          逗号分隔的 token：section 加节名选定当前补丁节并打印其地址/
 *          偏移/大小；随后 write32 与 write16 命令（后跟 16 进制地址和 16
 *          进制值）在当前节的虚拟地址窗口内先读旧值、
 *          再就地写新值，并按 0x%08x 冒号 0x%08x 箭头 0x%08x 的格式打印每处改动。
 *          以 `'#'` 开头的行是注释；未先执行 `section` 或 token 数不足的行被
 *          静默跳过。示例见 `arm-example.cpatch` 与 `ppc-example.cpatch`。
 *          本工具仅在构建主机上运行，不参与 hypervisor 自身运行期。
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libelf32.h"

/** @name 补丁脚本解析常量
 *  @{ */
#define CPATCH32_SEPARATOR       ','  /**< 行内 token 分隔符 */
#define CPATCH32_MAX_LINE_SIZE   256  /**< `fgets()` 单行读取上限（字节，含结尾 `'\0'`） */
#define CPATCH32_MAX_TOKEN_SIZE  64   /**< 单个 token 缓冲的字节数（含结尾 `'\0'`） */
#define CPATCH32_MAX_TOKEN_COUNT 64   /**< 每行最多切分的 token 个数 */
/**@}*/

/**
 * @brief 就地去除字符串首尾的空白字符
 *
 * @details 先从串头跳过连续 `isspace()` 字节定位首个非空白处，再从串尾回退
 *          跳过尾部空白（回退时保证不超过 `frontp`）；若存在前导空白，用
 *          `memmove()` 把有效段搬回原缓冲首，最后按新长度写入结尾 NUL 终止符。
 *          `NULL` 与空串直接返回。全空白的行会被修剪成空串（空串行随后被
 *          `strsplit()` 切出 0 个 token 而跳过）。
 *
 * @param[in,out] str 待修剪的字符串缓冲
 *
 * @note 缺陷登记：`frontp` 以 `str - 1` 初始化后依赖先自增再解引用；构造数组
 *       首元素之前的指针严格说是未定义行为。属代码现状，本批仅登记不改。
 */
void strtrim(char *str)
{
    size_t len;
    char  *frontp;
    char  *endp;

    /* Sanity check */
    if (str == NULL) {
        return;
    }

    /* handle empty string special case */
    if (str[0] == '\0') {
        return;
    }

    len    = strlen(str);
    frontp = str - 1;
    endp   = str + len;

    /*
     * Move the front and back pointers to address the first
     * non-whitespace characters from each end.
     */
    while (isspace(*(++frontp))) {
    }

    while ((endp > frontp) && isspace(*(--endp))) {
    }

    if (frontp != str) {
        /* Move the string to the original ptr */
        memmove(str, frontp, endp - frontp + 1);
    }

    /* end the string */
    *(str + (endp - frontp + 1)) = '\0';
}

/**
 * @brief 以单字符 sep 为分隔符，把一行就地切分进调用方预分配的 token 缓冲
 *
 * @details 借 `strtok()` 逐段切分（分隔符被写成 NUL 终止符，`str` 原文被破坏），
 *          每段 `strncpy()` 拷入 `tok[cnt]` 并在 `maxtoksz - 1` 处强制封口，
 *          最多产出 `maxtok` 个 token。
 *
 * @param[in]  str      待切分的行缓冲（原地被 `strtok()` 改写）
 * @param[in]  sep      分隔符字符（当前为 `CPATCH32_SEPARATOR`）
 * @param[out] tok      调用方预分配的 `maxtok` 个 `char *` 缓冲指针数组
 * @param[in]  maxtok   `tok` 数组可容纳的 token 个数上限
 * @param[in]  maxtoksz 单个 token 缓冲的字节数（含结尾 NUL 终止符）
 *
 * @return 实际切出的 token 个数
 *
 * @note 缺陷登记：返回值之后的 `tok[]` 槽位仍残留上一次切分长行时的旧 token
 *       （早前 token 泄漏），调用方只能信任前 `cnt` 项；`tok[]` 元素若为
 *       `NULL`、或 `maxtoksz` 过短导致静默截断，均不会被察觉。属代码现状，
 *       本批仅登记不改。
 */
uint32_t strsplit(char *str, char sep, char *tok[], uint32_t maxtok, uint32_t maxtoksz)
{
    char     delim[2] = {sep, '\0'};
    char    *token;
    uint32_t cnt = 0;

    while ((cnt < maxtok) && (token = strtok(str, delim))) {
        str = NULL;
        strncpy(tok[cnt], token, maxtoksz);
        tok[cnt][maxtoksz - 1] = '\0';
        cnt++;
    }

    return cnt;
}

/**
 * @brief 把十六进制数字串转换为 `uint32_t`
 *
 * @details 对 `strtol(str, NULL, 16)` 的窄化封装，供 `write32`/`write16` 命令
 *          解析地址与数值 token。
 *
 * @param[in] str 十六进制数字串（可带 `0x`/`0X` 前缀）
 *
 * @return 转换结果；串非法时返回 0，超出 32 位的值被截断
 *
 * @note 缺陷登记：`endptr` 传 `NULL`，无法区分「非法串返回 0」与「合法的 0」，
 *       溢出也无从察觉。属代码现状，本批仅登记不改。
 */
uint32_t xtoi(char *str)
{
    return (uint32_t)strtol(str, NULL, 16);
}

/**
 * @brief 读取补丁脚本，对目标 32 位 ELF 逐行执行就地写补丁
 *
 * @details 命令行：`argv[1]` 为 ELF 路径，`argv[2]` 为「文件是否大端」标志
 *          （`atoi()` 解析，非 0 表示大端），`argv[3]` 可选、为脚本路径，缺省
 *          从标准输入读取。先为 `CPATCH32_MAX_TOKEN_COUNT` 个 token 各
 *          `malloc()` 一个 `CPATCH32_MAX_TOKEN_SIZE` 字节缓冲，再 `Elf32_Open()`
 *          打开 ELF。主循环：`fgets()` 读一行 → `strtrim()` → 跳过 `'#'` 注释
 *          行 → `strsplit()` 按 `','` 切 token 并逐个 `strtrim()`；首 token 为
 *          `section` 时用 `Elf32_Shdr_Find()` 选定当前节并打印其
 *          地址/偏移/大小，为 `write32`/`write16` 且已选定节时，用 `xtoi()`
 *          解析地址与数值，先 `Elf32_Shdr_Read32/16()` 读旧值再
 *          `Elf32_Shdr_Write32/16()` 写新值并打印每处改动。退出时经
 *          `err_noscript`/`err_noelf`/`err_return` 标签阶梯释放资源。
 *
 * @param[in] argc 参数个数（不足 3 时打印用法并失败）
 * @param[in] argv 参数向量
 *
 * @return 正常执行完脚本返回 0；参数不足或 ELF 打不开返回 -1
 *
 * @note 缺陷登记：`toks[]` 的 `malloc()` 返回值未检查即写入；脚本读完标准输入
 *       时末尾仍无条件 `fclose(script)`，会把 `stdin` 一并关闭；`atoi(argv[2])`
 *       非法输入静默按 0（小端）处理，写错端序标志会破坏 ELF。均属代码现状，
 *       本批仅登记不改。
 */
int main(int argc, char **argv)
{
    Elf32_File *elf;
    Elf32_Shdr *cursh = NULL;
    char        line[CPATCH32_MAX_LINE_SIZE];
    char       *toks[CPATCH32_MAX_TOKEN_COUNT];
    FILE       *script;
    int         ret = 0;
    uint32_t    tok, tokcnt;

    if (argc < 3) {
        printf(
            " Usage: %s <elf_file> <elf_is_be> "
            "[<elf_patch_script>]\n",
            argv[0]);
        ret = -1;
        goto err_return;
    }

    for (tok = 0; tok < CPATCH32_MAX_TOKEN_COUNT; tok++) {
        toks[tok] = malloc(CPATCH32_MAX_TOKEN_SIZE);
    }

    elf = Elf32_Open(argv[1], atoi(argv[2]));

    if (!elf) {
        printf("Error: %s ELF cannot be opened\n", argv[1]);
        ret = -1;
        goto err_noelf;
    }

    if (argc >= 4) {
        script = fopen(argv[3], "r");
    } else {
        script = stdin;
    }

    if (!script) {
        printf("Error: %s script cannot be opened\n", argv[3]);
        ret = -1;
        goto err_noscript;
    }

    while (fgets(line, sizeof(line), script) != NULL) { /* read a line */

        strtrim(line);

        /* If line is a comment then skip to next line */
        if (line[0] == '#') {
            continue;
        }

        /* Split the line based on seperator */
        tokcnt = strsplit(line, CPATCH32_SEPARATOR, toks, CPATCH32_MAX_TOKEN_COUNT, CPATCH32_MAX_TOKEN_SIZE);

        if (tokcnt == 0) {
            continue;
        }

        /* Trim the tokens of a line */
        for (tok = 0; tok < tokcnt; tok++) {
            strtrim(toks[tok]);
        }

        if (strcmp(toks[0], "section") == 0 && 1 < tokcnt) {
            cursh = Elf32_Shdr_Find(elf, toks[1]);

            if (cursh) {
                printf("Patching %s ", toks[1]);
                printf("(Address: 0x%08x, ", cursh->sh_addr);
                printf("Offset: 0x%08x, ", cursh->sh_offset);
                printf("Size: 0x%x)\n", cursh->sh_size);
            }
        } else if (cursh && strcmp(toks[0], "write32") == 0 && 2 < tokcnt) {
            Elf32_Word old_word, new_word;
            Elf32_Addr addr = xtoi(toks[1]);

            if (Elf32_Shdr_Read32(elf, cursh, addr, &old_word)) {
                printf("    0x%08x: Failed to read\n", addr);
                continue;
            }

            new_word = xtoi(toks[2]);

            if (Elf32_Shdr_Write32(elf, cursh, addr, new_word)) {
                printf("    0x%08x: Failed to write\n", addr);
                continue;
            }

            printf("    0x%08x: 0x%08x -> 0x%08x\n", addr, old_word, new_word);
        } else if (cursh && strcmp(toks[0], "write16") == 0 && 2 < tokcnt) {
            Elf32_Half old_half, new_half;
            Elf32_Addr addr = xtoi(toks[1]);

            if (Elf32_Shdr_Read16(elf, cursh, addr, &old_half)) {
                printf("    0x%08x: Failed to read\n", addr);
                continue;
            }

            new_half = xtoi(toks[2]);

            if (Elf32_Shdr_Write16(elf, cursh, addr, new_half)) {
                printf("    0x%08x: Failed to write\n", addr);
                continue;
            }

            printf("    0x%08x: 0x%04x -> 0x%04x\n", addr, old_half, new_half);
        }
    }

    fclose(script);
err_noscript:
    Elf32_Close(elf);
err_noelf:

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (tok = 0; tok < CPATCH32_MAX_TOKEN_COUNT; tok++) {
        free(toks[tok]);
    }

err_return:
    return ret;
}
