/**
 * @file libelf32.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief `cpatch` 工具使用的极简 ELF32 只读/改写接口声明。
 *
 * @details 本头文件属于构建期主机工具 `tools/cpatch`，不是 hypervisor 运行期代码。
 * 它刻意不依赖 libelf：只把整个 ELF 文件一次性读入内存（见 `libelf32.c` 的
 * `Elf32_Open()`），然后暴露按节（section）定位、按地址读写 16/32 位字的最小接口，
 * 供 `cpatch32.c` 往已编译镜像里打补丁。
 *
 * 文件先包含主机的 `inttypes.h`，再补齐 `libs/elf.h` 所要求的定宽整型别名，
 * 最后包含工程内的 ELF 结构定义。这样同一份 `libs/elf.h` 既能被目标侧源码
 * 使用，也能被主机侧工具直接编译。
 *
 * @note `typedef uint16_t uint16_t;` 这类写法是把 `inttypes.h` 里的类型名再
 *    别名一次给自己，形式上合法但毫无必要，只是为了满足 `libs/elf.h` 的
 *    前置类型要求。属代码现状，本批仅登记不改。
 */

#ifndef __LIBELF32_H_
#define __LIBELF32_H_

#include <inttypes.h>

/* Types required by elf.h */
typedef uint16_t uint16_t;                         /**< 把 `inttypes.h` 的类型名重新别名，供 `libs/elf.h` 使用 */
typedef int16_t  int16_t;                          /**< 同上（有符号 16 位） */
typedef uint32_t uint32_t;                         /**< 同上（无符号 32 位） */
typedef int32_t  int32_t;                          /**< 同上（有符号 32 位） */
typedef uint64_t uint64_t;                         /**< 同上（无符号 64 位） */
typedef int64_t  int64_t;                          /**< 同上（有符号 64 位） */

#include <libs/elf.h>

/**
 * @brief 已加载到内存中的 ELF32 镜像句柄。
 *
 * @details `hdr`、`phdr`、`shdr` 都直接指向同一次 `malloc()` 得到的文件镜像内部，
 * 因此三者的生命周期一致，`Elf32_Close()` 释放整块内存后即全部失效。
 * 需要按对方字节序取值时由 `is_be` 决定，各读写接口据此做字节交换。
 */
typedef struct elf32_file {
    int         fd;                                /**< 打开的宿主文件描述符，`Elf32_Close()` 用它关闭文件 */
    int         is_be;                             /**< 非零表示镜像为大端字节序，读写接口据此换算 */
    Elf32_Ehdr *hdr;                               /**< 指向 ELF 文件头 */
    Elf32_Phdr *phdr;                              /**< 指向程序头表首项 */
    Elf32_Shdr *shdr;                              /**< 指向节头表首项 */
    char       *strtbl;                            /**< 指向节名字符串表（由 `shdr[strtab]` 定位） */
} Elf32_File;

/** @brief 打开并整体读入一个 ELF32 镜像，返回句柄；失败返回空（实现见 `libelf32.c`）。 */
Elf32_File *Elf32_Open(const char *filename, int is_be);
/** @brief 关闭句柄并释放镜像内存与文件描述符，返回 0（实现见 `libelf32.c`）。 */
int         Elf32_Close(Elf32_File *elf);

/** @brief 返回程序头表中的表项个数（实现见 `libelf32.c`）。 */
int         Elf32_Phdr_Count(Elf32_File *elf);
/** @brief 按下标取程序头表项指针，越界时返回空（实现见 `libelf32.c`）。 */
Elf32_Phdr *Elf32_Phdr_Get(Elf32_File *elf, int phindex);

/** @brief 返回节头表中的表项个数（实现见 `libelf32.c`）。 */
int         Elf32_Shdr_Count(Elf32_File *elf);
/** @brief 按下标取节头表项指针，越界时返回空（实现见 `libelf32.c`）。 */
Elf32_Shdr *Elf32_Shdr_Get(Elf32_File *elf, int shindex);
/** @brief 取指定节的名称字符串，借助节名字符串表解析（实现见 `libelf32.c`）。 */
const char *Elf32_Shdr_Name(Elf32_File *elf, int shindex);
/** @brief 按名称查找节头表项，未找到时返回空（实现见 `libelf32.c`）。 */
Elf32_Shdr *Elf32_Shdr_Find(Elf32_File *elf, const char *shname);
/** @brief 读取某节内指定地址上的 32 位字，按 `is_be` 换算字节序（实现见 `libelf32.c`）。 */
int         Elf32_Shdr_Read32(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Word *word);
/** @brief 读取某节内指定地址上的 16 位半字，按 `is_be` 换算字节序（实现见 `libelf32.c`）。 */
int         Elf32_Shdr_Read16(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Half *half);
/** @brief 向某节内指定地址写入 32 位字，按 `is_be` 换算字节序（实现见 `libelf32.c`）。 */
int         Elf32_Shdr_Write32(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Word word);
/** @brief 向某节内指定地址写入 16 位半字，按 `is_be` 换算字节序（实现见 `libelf32.c`）。 */
int         Elf32_Shdr_Write16(Elf32_File *elf, Elf32_Shdr *shdr, Elf32_Addr addr, Elf32_Half half);

#endif
