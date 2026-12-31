
/**
 * @file libelf32.c
 * @author 原作者未署名（见仓库 git 历史）
 * @brief cpatch 主机侧工具使用的最小 ELF32 读取与就地改写库
 *
 * @details 以 `Elf32_File` 句柄（定义在配套头文件 `libelf32.h`）封装一个 32 位
 *          ELF 镜像：`fd` 为以 `O_RDWR` 打开的文件描述符，`is_be` 由调用方告知
 *          文件本身是否为大端序，`hdr`/`phdr`/`shdr` 分别指向已换算成主机字节序
 *          的 ELF 文件头、程序头数组与节头数组，`strtbl` 是节名字符串表
 *          （`shstrtab`）的完整内存映像。本文件提供字节序翻转（`Elf32_Bswap32`/
 *          `Elf32_Bswap16`）、主机端序探测（`Elf32_Is_CPU_LE`）、三类头部的就地
 *          端序换算（`Elf32_Ehdr_To_CPU` 等）、打开/关闭（`Elf32_Open`/
 *          `Elf32_Close`）、计数/取项/按名查找（`*_Count`、`*_Get`、
 *          `Elf32_Shdr_Name`、`Elf32_Shdr_Find`），以及按 ELF 虚拟地址在单个节内
 *          读写 16/32 位字的 `Elf32_Shdr_Read32/16` 与 `Elf32_Shdr_Write32/16`。
 *          仅供构建期主机侧的 `cpatch32` 链接使用，不参与 hypervisor 运行期。
 */

#include "libelf32.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sysexits.h>
#include <unistd.h>

/**
 * @brief 将 32 位字的四个字节整体前后颠倒
 *
 * @details 纯位运算实现：最低字节升入最高字节，最高字节降入最低字节，
 *          中间两个字节对调；不依赖编译器内建函数，与主机端序无关。
 *
 * @param[in] data 待翻转的 32 位字
 *
 * @return 字节序翻转后的 32 位字
 */
static uint32_t Elf32_Bswap32(uint32_t data)
{
    return (((data & 0xFF) << 24) | ((data & 0xFF00) << 8) | ((data & 0xFF0000) >> 8) | ((data & 0xFF000000) >> 24));
}

/**
 * @brief 将 16 位半字的两个字节互换
 *
 * @param[in] data 待翻转的 16 位半字
 *
 * @return 字节序翻转后的 16 位半字（结果隐式截回 `uint16_t`）
 */
static uint16_t Elf32_Bswap16(uint16_t data)
{
    return (((data & 0xFF) << 8) | ((data & 0xFF00) >> 8));
}

/**
 * @brief 运行时探测宿主 CPU 是否为小端
 *
 * @details 把值为 1 的 `uint32_t` 取首字节检查：首字节为 1 即小端。结果与各
 *          `Elf32_*_To_CPU()` 里的 `elf->is_be` 组合，决定是否需要翻转字节序。
 *
 * @return 小端返回 1，大端返回 0
 *
 * @note 属内部探测函数：结果不缓存，每次换算都重新执行。属代码现状，本批仅
 *       登记不改。
 */
static int Elf32_Is_CPU_LE(void)
{
    uint32_t tval = 1;

    if (((uint8_t *)&tval)[0] == 1) {
        return 1;
    }

    return 0;
}

/**
 * @brief 按需把 ELF 文件头各字段就地换算为主机字节序
 *
 * @details 仅当「文件端序」与「主机端序」不一致时（即 `(is_cpu_le && is_be)` 或
 *          `(!is_cpu_le && !is_be)` 成立）翻转 `e_type`、`e_machine`、`e_version`、
 *          `e_entry`、`e_phoff`、`e_shoff`、`e_flags`、`e_ehsize`、`e_phentsize`、
 *          `e_phnum`、`e_shentsize`、`e_shnum`、`e_shstrndx` 共 13 个字段；一致时
 *          不做任何改动。`e_ident` 魔数不参与换算，也不做校验。
 *
 * @param[in]     elf 已打开的 ELF 句柄，仅提供 `is_be` 端序标志
 * @param[in,out] hdr 待就地换算的 ELF 文件头
 */
static void Elf32_Ehdr_To_CPU(Elf32_File *elf, Elf32_Ehdr *hdr)
{
    int is_cpu_le = Elf32_Is_CPU_LE();

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        hdr->e_type      = Elf32_Bswap16(hdr->e_type);
        hdr->e_machine   = Elf32_Bswap16(hdr->e_machine);
        hdr->e_version   = Elf32_Bswap32(hdr->e_version);
        hdr->e_entry     = Elf32_Bswap32(hdr->e_entry); /* Entry point */
        hdr->e_phoff     = Elf32_Bswap32(hdr->e_phoff);
        hdr->e_shoff     = Elf32_Bswap32(hdr->e_shoff);
        hdr->e_flags     = Elf32_Bswap32(hdr->e_flags);
        hdr->e_ehsize    = Elf32_Bswap16(hdr->e_ehsize);
        hdr->e_phentsize = Elf32_Bswap16(hdr->e_phentsize);
        hdr->e_phnum     = Elf32_Bswap16(hdr->e_phnum);
        hdr->e_shentsize = Elf32_Bswap16(hdr->e_shentsize);
        hdr->e_shnum     = Elf32_Bswap16(hdr->e_shnum);
        hdr->e_shstrndx  = Elf32_Bswap16(hdr->e_shstrndx);
    }
}

/**
 * @brief 按需把单个程序头（段头）各字段就地换算为主机字节序
 *
 * @details 端序不一致时翻转 `p_type`、`p_offset`、`p_vaddr`、`p_paddr`、
 *          `p_filesz`、`p_memsz`、`p_flags`、`p_align` 全部 8 个字段。
 *
 * @param[in]     elf  已打开的 ELF 句柄，仅提供 `is_be` 端序标志
 * @param[in,out] phdr 待就地换算的程序头
 */
static void Elf32_Phdr_To_CPU(Elf32_File *elf, Elf32_Phdr *phdr)
{
    int is_cpu_le = Elf32_Is_CPU_LE();

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        phdr->p_type   = Elf32_Bswap32(phdr->p_type);
        phdr->p_offset = Elf32_Bswap32(phdr->p_offset);
        phdr->p_vaddr  = Elf32_Bswap32(phdr->p_vaddr);
        phdr->p_paddr  = Elf32_Bswap32(phdr->p_paddr);
        phdr->p_filesz = Elf32_Bswap32(phdr->p_filesz);
        phdr->p_memsz  = Elf32_Bswap32(phdr->p_memsz);
        phdr->p_flags  = Elf32_Bswap32(phdr->p_flags);
        phdr->p_align  = Elf32_Bswap32(phdr->p_align);
    }
}

/**
 * @brief 按需把单个节头各字段就地换算为主机字节序
 *
 * @details 端序不一致时翻转 `sh_name`、`sh_type`、`sh_flags`、`sh_addr`、
 *          `sh_offset`、`sh_size`、`sh_link`、`sh_info`、`sh_addralign`、
 *          `sh_entsize` 全部 10 个字段。
 *
 * @param[in]     elf  已打开的 ELF 句柄，仅提供 `is_be` 端序标志
 * @param[in,out] shdr 待就地换算的节头
 */
static void Elf32_Shdr_To_CPU(Elf32_File *elf, Elf32_Shdr *shdr)
{
    int is_cpu_le = Elf32_Is_CPU_LE();

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        shdr->sh_name      = Elf32_Bswap32(shdr->sh_name);
        shdr->sh_type      = Elf32_Bswap32(shdr->sh_type);
        shdr->sh_flags     = Elf32_Bswap32(shdr->sh_flags);
        shdr->sh_addr      = Elf32_Bswap32(shdr->sh_addr);
        shdr->sh_offset    = Elf32_Bswap32(shdr->sh_offset);
        shdr->sh_size      = Elf32_Bswap32(shdr->sh_size);
        shdr->sh_link      = Elf32_Bswap32(shdr->sh_link);
        shdr->sh_info      = Elf32_Bswap32(shdr->sh_info);
        shdr->sh_addralign = Elf32_Bswap32(shdr->sh_addralign);
        shdr->sh_entsize   = Elf32_Bswap32(shdr->sh_entsize);
    }
}

/**
 * @brief 打开 32 位 ELF 镜像并解析出文件头、程序头表、节头表与节名字符串表
 *
 * @details 流程：以 `O_RDWR` 打开文件 → 读入 `Elf32_Ehdr` 并按 `is_be` 换算端序
 *          → 依 `e_phoff`/`e_phentsize` 逐项读入并换算全部程序头 → 同法读入并
 *          换算全部节头 → 最后把 `e_shstrndx` 所指节（`shstrtab`）整体读入
 *          `strtbl`。成功后句柄内的头/表均已是主机字节序，`fd` 保持打开供
 *          后续按节读写。任一步失败都沿 `goto` 阶梯自 `strtbl` 起逐级释放已
 *          分配的内存（含关闭 `fd`）后返回 `NULL`。
 *
 * @param[in] filename ELF 文件路径
 * @param[in] is_be    文件本身是否为大端序（非 0 为大端），原样存入句柄 `is_be`
 *
 * @return 成功返回新分配的 `Elf32_File` 句柄；失败返回 `NULL`
 *
 * @note 缺陷登记：`e_phnum`/`e_shnum`/`e_phentsize`/`e_shentsize` 直接取自未校验
 *       的文件头，损坏的 ELF 可导致超大 `malloc` 或越界 `lseek`；`e_shstrndx`
 *       未做范围校验即用于索引 `shdr[]`；`open()` 失败仅 `printf` 一条消息，
 *       依赖紧随的 `fd == -1` 判断退出。均属代码现状，本批仅登记不改。
 */
Elf32_File *Elf32_Open(const char *filename, int is_be)
{
    int         fd, ph, sh;
    size_t      bytcnt;
    Elf32_File *elf = NULL;

    if ((fd = open(filename, O_RDWR, 0)) < 0) {
        printf("Error: open  %s  failed ", filename);
    }

    if (fd == -1) {
        goto return_error;
    }

    elf = malloc(sizeof(Elf32_File));

    if (elf == NULL) {
        goto close_fd;
    }

    elf->fd    = fd;
    elf->is_be = is_be;

    if (lseek(fd, 0, SEEK_SET) == -1) {
        goto free_elf;
    }

    elf->hdr = malloc(sizeof(Elf32_Ehdr));

    if (elf->hdr == NULL) {
        goto free_elf;
    }

    bytcnt = read(fd, elf->hdr, sizeof(Elf32_Ehdr));

    if (bytcnt != sizeof(Elf32_Ehdr)) {
        goto free_elf_hdr;
    }

    Elf32_Ehdr_To_CPU(elf, elf->hdr);

    elf->phdr = malloc(sizeof(Elf32_Phdr) * elf->hdr->e_phnum);

    if (elf->phdr == NULL) {
        goto free_elf_hdr;
    }

    for (ph = 0; ph < elf->hdr->e_phnum; ph++) {
        if (lseek(fd, elf->hdr->e_phoff + elf->hdr->e_phentsize * ph, SEEK_SET) == -1) {
            goto free_elf_phdr;
        }

        bytcnt = read(fd, &elf->phdr[ph], sizeof(Elf32_Phdr));

        if (bytcnt != sizeof(Elf32_Phdr)) {
            goto free_elf_phdr;
        }

        Elf32_Phdr_To_CPU(elf, &elf->phdr[ph]);
    }

    elf->shdr = malloc(sizeof(Elf32_Shdr) * elf->hdr->e_shnum);

    if (elf->shdr == NULL) {
        goto free_elf_phdr;
    }

    for (sh = 0; sh < elf->hdr->e_shnum; sh++) {
        if (lseek(fd, elf->hdr->e_shoff + elf->hdr->e_shentsize * sh, SEEK_SET) == -1) {
            goto free_elf_shdr;
        }

        bytcnt = read(fd, &elf->shdr[sh], sizeof(Elf32_Shdr));

        if (bytcnt != sizeof(Elf32_Shdr)) {
            goto free_elf_shdr;
        }

        Elf32_Shdr_To_CPU(elf, &elf->shdr[sh]);
    }

    elf->strtbl = malloc(elf->shdr[elf->hdr->e_shstrndx].sh_size);

    if (elf->strtbl == NULL) {
        goto free_elf_shdr;
    }

    if (lseek(fd, elf->shdr[elf->hdr->e_shstrndx].sh_offset, SEEK_SET) == -1) {
        goto free_elf_strtbl;
    }

    bytcnt = read(fd, elf->strtbl, elf->shdr[elf->hdr->e_shstrndx].sh_size);

    if (bytcnt != elf->shdr[elf->hdr->e_shstrndx].sh_size) {
        goto free_elf_strtbl;
    }

    return elf;

free_elf_strtbl:
    free(elf->strtbl);

free_elf_shdr:
    free(elf->shdr);

free_elf_phdr:
    free(elf->phdr);

free_elf_hdr:
    free(elf->hdr);

free_elf:
    free(elf);

close_fd:
    close(fd);

return_error:
    return NULL;
}

/**
 * @brief 关闭 ELF 句柄并释放其全部内存
 *
 * @details 依次关闭 `fd` 并释放 `strtbl`、`shdr`、`phdr`、`hdr`、句柄本身。
 *          写补丁经由 `write()` 直接落在文件描述符上，此处无需再回写任何
 *          解析缓存。
 *
 * @param[in] elf 待关闭的句柄；函数返回后该指针失效
 *
 * @return 成功返回 0；句柄为 `NULL` 返回 -1
 */
int Elf32_Close(Elf32_File *elf)
{
    if (!elf) {
        return -1;
    }

    close(elf->fd);
    free(elf->strtbl);
    free(elf->shdr);
    free(elf->phdr);
    free(elf->hdr);
    free(elf);
    return 0;
}

/**
 * @brief 取程序头（段头）个数
 *
 * @param[in] elf ELF 句柄
 *
 * @return 文件头中的 `e_phnum`；句柄为 `NULL` 返回 -1
 */
int Elf32_Phdr_Count(Elf32_File *elf)
{
    if (!elf) {
        return -1;
    }

    return elf->hdr->e_phnum;
}

/**
 * @brief 按下标取单个程序头
 *
 * @details 下标须满足 `0 <= phindex < e_phnum`，越界与空句柄统一返回 `NULL`，
 *          调用方无法区分两者。
 *
 * @param[in] elf     ELF 句柄
 * @param[in] phindex 程序头下标
 *
 * @return 指向句柄内部数组 `phdr[phindex]` 的指针（主机字节序）；越界或空句柄返回 `NULL`
 */
Elf32_Phdr *Elf32_Phdr_Get(Elf32_File *elf, int phindex)
{
    if (!elf) {
        return NULL;
    }

    if (phindex < 0 || elf->hdr->e_phnum <= phindex) {
        return NULL;
    }

    return &elf->phdr[phindex];
}

/**
 * @brief 取节头个数
 *
 * @param[in] elf ELF 句柄
 *
 * @return 文件头中的 `e_shnum`；句柄为 `NULL` 返回 -1
 */
int Elf32_Shdr_Count(Elf32_File *elf)
{
    if (!elf) {
        return -1;
    }

    return elf->hdr->e_shnum;
}

/**
 * @brief 按下标取单个节头
 *
 * @details 下标须满足 `0 <= shindex < e_shnum`，越界与空句柄统一返回 `NULL`。
 *
 * @param[in] elf     ELF 句柄
 * @param[in] shindex 节头下标
 *
 * @return 指向句柄内部数组 `shdr[shindex]` 的指针（主机字节序）；越界或空句柄返回 `NULL`
 */
Elf32_Shdr *Elf32_Shdr_Get(Elf32_File *elf, int shindex)
{
    if (!elf) {
        return NULL;
    }

    if (shindex < 0 || elf->hdr->e_shnum <= shindex) {
        return NULL;
    }

    return &elf->shdr[shindex];
}

/**
 * @brief 取第 shindex 个节的名称字符串
 *
 * @details 返回 `strtbl + shdr[shindex].sh_name`，即节头 `sh_name` 字段所指的、
 *          以 NUL 终止符 结尾的节名（如 `.text`）。下标 0 号节（`SHT_NULL`）通常
 *          返回空串。
 *
 * @param[in] elf     ELF 句柄
 * @param[in] shindex 节头下标
 *
 * @return 节名字符串指针；句柄为 `NULL` 或下标越界返回 `NULL`
 *
 * @note 缺陷登记：`sh_name` 未对照 `shstrtab` 的 `sh_size` 做边界校验，损坏的
 *       ELF 可返回指向 `strtbl` 缓冲区之外的指针。属代码现状，本批仅登记不改。
 */
const char *Elf32_Shdr_Name(Elf32_File *elf, int shindex)
{
    if (!elf) {
        return NULL;
    }

    if (shindex < 0 || elf->hdr->e_shnum <= shindex) {
        return NULL;
    }

    return &elf->strtbl[elf->shdr[shindex].sh_name];
}

/**
 * @brief 按节名线性查找节头
 *
 * @details 对 `[0, e_shnum)` 逐个调用 `Elf32_Shdr_Name()` 做 `strcmp()` 全名
 *          精确匹配，命中即返回对应节头指针；不支持通配或前缀匹配。
 *
 * @param[in] elf    ELF 句柄
 * @param[in] shname 目标节名（以 NUL 终止符 结尾）
 *
 * @return 匹配的节头指针（主机字节序）；未找到或参数为空返回 `NULL`
 */
Elf32_Shdr *Elf32_Shdr_Find(Elf32_File *elf, const char *shname)
{
    int s;

    if (!elf || !shname) {
        return NULL;
    }

    for (s = 0; s < elf->hdr->e_shnum; s++) {
        if (strcmp(Elf32_Shdr_Name(elf, s), shname) == 0) {
            return Elf32_Shdr_Get(elf, s);
        }
    }

    return NULL;
}

/**
 * @brief 从指定节内按 ELF 虚拟地址读取一个 32 位字
 *
 * @details `addr` 先清除低 2 位做 4 字节对齐（非对齐地址被静默向下取整，而非
 *          报错），再要求落在半开区间 `[sh_addr, sh_addr + sh_size)` 内；文件
 *          偏移按 `sh_offset + (addr - sh_addr)` 计算并 `lseek()`+`read()` 读出
 *          一个 `Elf32_Word`，若文件端序与主机不一致则翻转字节序。节头须来自
 *          `Elf32_Shdr_Get()`/`Elf32_Shdr_Find()`，读取范围被限制在单个节内，
 *          跨节地址无法一次读取。
 *
 * @param[in]  elf  ELF 句柄（提供 `fd` 与 `is_be`）
 * @param[in]  shdr 目标节头，划定地址窗口与文件偏移基准
 * @param[in]  addr ELF 虚拟地址（低 2 位被静默清除）
 * @param[out] word 读出的 32 位字，主机字节序
 *
 * @return 成功返回 0；参数为空、地址越窗或 `lseek()`/`read()` 短读返回 -1
 */
int Elf32_Shdr_Read32(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Word *word)
{
    int    is_cpu_le = Elf32_Is_CPU_LE();
    size_t bytcnt;

    if (!elf || !shdr || !word) {
        return -1;
    }

    addr &= ~(0x3);

    if (addr < shdr->sh_addr || (shdr->sh_addr + shdr->sh_size) <= addr) {
        return -1;
    }

    if (lseek(elf->fd, shdr->sh_offset + (addr - shdr->sh_addr), SEEK_SET) == -1) {
        return -1;
    }

    bytcnt = read(elf->fd, word, sizeof(Elf32_Word));

    if (bytcnt != sizeof(Elf32_Word)) {
        return -1;
    }

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        *word = Elf32_Bswap32(*word);
    }

    return 0;
}

/**
 * @brief 从指定节内按 ELF 虚拟地址读取一个 16 位半字
 *
 * @details 与 `Elf32_Shdr_Read32()` 同构：`addr` 清除最低位做 2 字节对齐，
 *          校验落在 `[sh_addr, sh_addr + sh_size)` 内后按
 *          `sh_offset + (addr - sh_addr)` 定位并读出一个 `Elf32_Half`，端序
 *          不一致时翻转。
 *
 * @param[in]  elf  ELF 句柄（提供 `fd` 与 `is_be`）
 * @param[in]  shdr 目标节头，划定地址窗口与文件偏移基准
 * @param[in]  addr ELF 虚拟地址（最低位被静默清除）
 * @param[out] half 读出的 16 位半字，主机字节序
 *
 * @return 成功返回 0；参数为空、地址越窗或 `lseek()`/`read()` 短读返回 -1
 */
int Elf32_Shdr_Read16(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Half *half)
{
    int    is_cpu_le = Elf32_Is_CPU_LE();
    size_t bytcnt;

    if (!elf || !shdr || !half) {
        return -1;
    }

    addr &= ~(0x1);

    if (addr < shdr->sh_addr || (shdr->sh_addr + shdr->sh_size) <= addr) {
        return -1;
    }

    if (lseek(elf->fd, shdr->sh_offset + (addr - shdr->sh_addr), SEEK_SET) == -1) {
        return -1;
    }

    bytcnt = read(elf->fd, half, sizeof(Elf32_Half));

    if (bytcnt != sizeof(Elf32_Half)) {
        return -1;
    }

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        *half = Elf32_Bswap16(*half);
    }

    return 0;
}

/**
 * @brief 向指定节内按 ELF 虚拟地址就地写入一个 32 位字
 *
 * @details `addr` 清除低 2 位并校验落在 `[sh_addr, sh_addr + sh_size)` 内；
 *          写入值先按文件端序翻转（主机与文件不一致时），再 `lseek()` 到
 *          `sh_offset + (addr - sh_addr)` 处用 `write()` 直接改写文件内容。
 *          不更新 ELF 头/节头中的任何校验或统计字段。
 *
 * @param[in] elf  ELF 句柄（提供 `fd` 与 `is_be`）
 * @param[in] shdr 目标节头，划定地址窗口与文件偏移基准
 * @param[in] addr ELF 虚拟地址（低 2 位被静默清除）
 * @param[in] word 待写入的 32 位字，主机字节序
 *
 * @return 成功返回 0；参数为空、地址越窗或 `lseek()`/`write()` 短写返回 -1
 *
 * @note 缺陷登记：`word` 形参声明为 `Elf32_Word`（`uint32_t`），但取端序标志
 *       时以主机序假设为前提；`write()` 短写不重试也不区分错误类型。属代码
 *       现状，本批仅登记不改。
 */
int Elf32_Shdr_Write32(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Word word)
{
    int    is_cpu_le = Elf32_Is_CPU_LE();
    size_t bytcnt;

    if (!elf || !shdr) {
        return -1;
    }

    addr &= ~(0x3);

    if (addr < shdr->sh_addr || (shdr->sh_addr + shdr->sh_size) <= addr) {
        return -1;
    }

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        word = Elf32_Bswap32(word);
    }

    if (lseek(elf->fd, shdr->sh_offset + (addr - shdr->sh_addr), SEEK_SET) == -1) {
        return -1;
    }

    bytcnt = write(elf->fd, &word, sizeof(Elf32_Word));

    if (bytcnt != sizeof(Elf32_Word)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 向指定节内按 ELF 虚拟地址就地写入一个 16 位半字
 *
 * @details 与 `Elf32_Shdr_Write32()` 同构：`addr` 清除最低位做 2 字节对齐并
 *          校验地址窗口，`half` 先按文件端序翻转，再 `lseek()`+`write()` 就地
 *          改写。供 `cpatch32` 的 `write16` 命令使用。
 *
 * @param[in] elf  ELF 句柄（提供 `fd` 与 `is_be`）
 * @param[in] shdr 目标节头，划定地址窗口与文件偏移基准
 * @param[in] addr ELF 虚拟地址（最低位被静默清除）
 * @param[in] half 待写入的 16 位半字，主机字节序
 *
 * @return 成功返回 0；参数为空、地址越窗或 `lseek()`/`write()` 短写返回 -1
 */
int Elf32_Shdr_Write16(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Half half)
{
    int    is_cpu_le = Elf32_Is_CPU_LE();
    size_t bytcnt;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!elf || !shdr) {
        return -1;
    }

    addr &= ~(0x1);

    if (addr < shdr->sh_addr || (shdr->sh_addr + shdr->sh_size) <= addr) {
        return -1;
    }

    if ((is_cpu_le && elf->is_be) || (!is_cpu_le && !elf->is_be)) {
        half = Elf32_Bswap16(half);
    }

    if (lseek(elf->fd, shdr->sh_offset + (addr - shdr->sh_addr), SEEK_SET) == -1) {
        return -1;
    }

    bytcnt = write(elf->fd, &half, sizeof(Elf32_Half));

    if (bytcnt != sizeof(Elf32_Half)) {
        return -1;
    }

    return 0;
}
