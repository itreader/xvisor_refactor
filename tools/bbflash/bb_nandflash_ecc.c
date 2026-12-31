/**
 * Copyright (C) 2008 yajin <yajin@vm-kernel.org>
 * Copyright (C) 2010 Sukanto Ghosh.
 * All rights reserved.
 *
 * Modified the qemu bb_nandflash_ecc.c file to remove qemu dependency
 *  - Sukanto
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file bb_nandflash_ecc.c
 * @author yajin <yajin@vm-kernel.org>
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 为 BeagleBoard NAND 镜像数据区计算并回填 1 位纠错 ECC 的主机侧工具
 *
 * @details 用法为 `bb_nandflash_ecc <nand镜像> <起始地址> <长度>`，起始地址与
 *          长度按「不含 OOB 的数据编址」给出。程序把镜像视为每页
 *          `2048 + 64` 字节（数据区 + OOB）的连续布局，对覆盖范围内的每一页，
 *          按 8 个 256 字节子块分别调用 `nand_calculate_ecc()` 计算 TI/OMAP
 *          1 位纠错/2 位检出的 3 字节 ECC，写回该页 OOB 的偏移 `0x28`
 *          处（8 × 3 = 24 字节，恰占满 OOB 第 40..63 字节），再整页回写。
 *          源码由 QEMU 的同名文件去掉 QEMU 依赖改写而来；本工具仅在构建主机
 *          上运行，不参与 hypervisor 自身运行期。
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/**
 * @brief 旧式 `u_int*_t` 到 `uint*_t` 的整型别名（QEMU 时代源码遗留写法）
 *
 * @details 本工具在构建主机上编译，此处手工补齐定宽整型名供后续代码使用。
 */
typedef u_int8_t  uint8_t;
typedef u_int16_t uint16_t;
typedef u_int32_t uint32_t;

/** @name BeagleBoard NAND 镜像几何常量
 *  @{ */
#define BB_NAND_PAGE_SIZE  2048    /**< 每页数据区大小（字节，不含 OOB） */
#define BB_NAND_OOB_SIZE   64      /**< 每页 OOB（备用区）大小（字节） */
#define BB_NAND_SIZE       0x10000000 /**< 整片容量上限（字节，不含 OOB，仅用于起始地址检查） */
#define BB_NAND_ECC_OFFSET 0x28    /**< 页内 OOB 中 ECC 区的起始偏移（40；8 组 × 3 字节占满 OOB 第 40..63 字节） */
/**@}*/

/**
 * @brief 预计算的单字节列校验表（256 项）
 *
 * @details 下标是数据字节的值。表项 `[5:0]` 为该字节 8 个数据位各自贡献的
 *          6 位列校验模式（CP0..CP5），逐字节对 `& 0x3f` 结果做 XOR 即得整块
 *          数据的列校验 `reg1`；表项 `[6]`（`0x40`）表示该字节内 1 的个数为
 *          奇数，据此决定是否把字节下标 XOR 进行地址校验对 `reg3`/`reg2`；
 *          表项 `[7]` 恒为 0，原注释所称「1 byte column parity」只覆盖了
 *          `[5:0]` 部分。
 */
static const uint8_t nand_ecc_precalc_table[] = {
    0x00, 0x55, 0x56, 0x03, 0x59, 0x0c, 0x0f, 0x5a, 0x5a, 0x0f, 0x0c, 0x59, 0x03, 0x56, 0x55, 0x00, 0x65, 0x30, 0x33, 0x66, 0x3c, 0x69, 0x6a, 0x3f,
    0x3f, 0x6a, 0x69, 0x3c, 0x66, 0x33, 0x30, 0x65, 0x66, 0x33, 0x30, 0x65, 0x3f, 0x6a, 0x69, 0x3c, 0x3c, 0x69, 0x6a, 0x3f, 0x65, 0x30, 0x33, 0x66,
    0x03, 0x56, 0x55, 0x00, 0x5a, 0x0f, 0x0c, 0x59, 0x59, 0x0c, 0x0f, 0x5a, 0x00, 0x55, 0x56, 0x03, 0x69, 0x3c, 0x3f, 0x6a, 0x30, 0x65, 0x66, 0x33,
    0x33, 0x66, 0x65, 0x30, 0x6a, 0x3f, 0x3c, 0x69, 0x0c, 0x59, 0x5a, 0x0f, 0x55, 0x00, 0x03, 0x56, 0x56, 0x03, 0x00, 0x55, 0x0f, 0x5a, 0x59, 0x0c,
    0x0f, 0x5a, 0x59, 0x0c, 0x56, 0x03, 0x00, 0x55, 0x55, 0x00, 0x03, 0x56, 0x0c, 0x59, 0x5a, 0x0f, 0x6a, 0x3f, 0x3c, 0x69, 0x33, 0x66, 0x65, 0x30,
    0x30, 0x65, 0x66, 0x33, 0x69, 0x3c, 0x3f, 0x6a, 0x6a, 0x3f, 0x3c, 0x69, 0x33, 0x66, 0x65, 0x30, 0x30, 0x65, 0x66, 0x33, 0x69, 0x3c, 0x3f, 0x6a,
    0x0f, 0x5a, 0x59, 0x0c, 0x56, 0x03, 0x00, 0x55, 0x55, 0x00, 0x03, 0x56, 0x0c, 0x59, 0x5a, 0x0f, 0x0c, 0x59, 0x5a, 0x0f, 0x55, 0x00, 0x03, 0x56,
    0x56, 0x03, 0x00, 0x55, 0x0f, 0x5a, 0x59, 0x0c, 0x69, 0x3c, 0x3f, 0x6a, 0x30, 0x65, 0x66, 0x33, 0x33, 0x66, 0x65, 0x30, 0x6a, 0x3f, 0x3c, 0x69,
    0x03, 0x56, 0x55, 0x00, 0x5a, 0x0f, 0x0c, 0x59, 0x59, 0x0c, 0x0f, 0x5a, 0x00, 0x55, 0x56, 0x03, 0x66, 0x33, 0x30, 0x65, 0x3f, 0x6a, 0x69, 0x3c,
    0x3c, 0x69, 0x6a, 0x3f, 0x65, 0x30, 0x33, 0x66, 0x65, 0x30, 0x33, 0x66, 0x3c, 0x69, 0x6a, 0x3f, 0x3f, 0x6a, 0x69, 0x3c, 0x66, 0x33, 0x30, 0x65,
    0x00, 0x55, 0x56, 0x03, 0x59, 0x0c, 0x0f, 0x5a, 0x5a, 0x0f, 0x0c, 0x59, 0x03, 0x56, 0x55, 0x00};

/**
 * @brief [NAND 接口] 为连续 256 字节数据块计算 TI/OMAP 3 字节 ECC
 *
 * @details 单趟扫描 `dat` 的 256 个字节并累积三组校验量：
 *          - `reg1`：逐字节 XOR 校验表的 `[5:0]`（6 位列校验 CP0..CP5）；
 *          - `reg3`/`reg2`：当校验表位 `[6]` 置起（该字节 1 的个数为奇数）时，
 *            分别累积 `(uint8_t)i` 与 `~((uint8_t)i)`，即 8 位块内字节地址的
 *            「奇数次出现」与「偶数次出现」两组行地址校验（互补对）。
 *          随后把 `reg3`/`reg2` 按位交错成 tmp1/tmp2 并整体取反输出：
 *          - `ecc_code[0] = ~tmp1`：`[7]`=reg3 的 b7，`[6]`=reg2 的 b7，`[5]`=reg3 的 b6，
 *            `[4]`=reg2 的 b6，`[3]`=reg3 的 b5，`[2]`=reg2 的 b5，`[1]`=reg3 的 b4，
 *            `[0]`=reg2 的 b4 —— 地址高 4 位（b7..b4）的奇偶行校验交织；
 *          - `ecc_code[1] = ~tmp2`：`[7]`=reg3 的 b3，`[6]`=reg2 的 b3，`[5]`=reg3 的 b2，
 *            `[4]`=reg2 的 b2，`[3]`=reg3 的 b1，`[2]`=reg2 的 b1，`[1]`=reg3 的 b0，
 *            `[0]`=reg2 的 b0 —— 地址低 4 位（b3..b0）的奇偶行校验交织；
 *          - `ecc_code[2] = (~reg1 << 2) | 0x03`：`[7:2]` 为 CP0..CP5 的反码，
 *            `[1:0]` 恒为 `0b11`。
 *          读回时对同块重算并与存储值比较，二者 XOR 出的组合 syndrome 唯一
 *          定位「字节地址 + 数据位」的单比特翻转，可纠正 1 位；出现 2 位错误
 *          时 syndrome 不自洽，仅能检出。定义了 `CONFIG_MTD_NAND_ECC_SMC` 时
 *          交换前两个输出字节（`ecc_code[0] = ~tmp2`、`ecc_code[1] = ~tmp1`）
 *          以匹配 SMC 硬件的字节顺序。本函数每次只处理 256 字节，更大的页
 *          需分块多次调用（见 `main()` 对 2048 字节页调用 8 次）。
 *
 * @param[in]  dat      指向 256 字节原始数据（函数内以 `dat++` 就地推进遍历）
 * @param[out] ecc_code 3 字节 ECC 输出缓冲，须由调用方保证至少 3 字节空间
 *
 * @return 恒为 0（不报告任何错误；调用方亦未检查）
 *
 * @note 缺陷登记：函数体内部分行内注释与位操作不符，如
 *       `tmp2 |= (reg2 & 0x01) << 0;` 处标注的 `B7 -> B0` 实为 reg2 的 b0
 *       放入 b0，且 `All bit XOR = 1 ?` 的判据是「该字节 1 的个数为奇数」
 *       而非全部数据位。原英文文档块使用非 Doxygen 命令 `@dat`，已随本块重写
 *       修正。均属代码现状，本批仅登记不改（行内注释保持原样）。
 */
int nand_calculate_ecc(const uint8_t *dat, uint8_t *ecc_code)
{
    uint8_t idx, reg1, reg2, reg3, tmp1, tmp2;
    int     i;

    /* Initialize variables */
    reg1 = reg2 = reg3 = 0;

    /* Build up column parity */
    for (i = 0; i < 256; i++) {
        /* Get CP0 - CP5 from table */
        idx = nand_ecc_precalc_table[*dat++];
        reg1 ^= (idx & 0x3f);

        /* All bit XOR = 1 ? */
        if (idx & 0x40) {
            reg3 ^= (uint8_t)i;
            reg2 ^= ~((uint8_t)i);
        }
    }

    /* Create non-inverted ECC code from line parity */
    tmp1 = (reg3 & 0x80) >> 0;  /* B7 -> B7 */
    tmp1 |= (reg2 & 0x80) >> 1; /* B7 -> B6 */
    tmp1 |= (reg3 & 0x40) >> 1; /* B6 -> B5 */
    tmp1 |= (reg2 & 0x40) >> 2; /* B6 -> B4 */
    tmp1 |= (reg3 & 0x20) >> 2; /* B5 -> B3 */
    tmp1 |= (reg2 & 0x20) >> 3; /* B5 -> B2 */
    tmp1 |= (reg3 & 0x10) >> 3; /* B4 -> B1 */
    tmp1 |= (reg2 & 0x10) >> 4; /* B4 -> B0 */

    tmp2 = (reg3 & 0x08) << 4;  /* B3 -> B7 */
    tmp2 |= (reg2 & 0x08) << 3; /* B3 -> B6 */
    tmp2 |= (reg3 & 0x04) << 3; /* B2 -> B5 */
    tmp2 |= (reg2 & 0x04) << 2; /* B2 -> B4 */
    tmp2 |= (reg3 & 0x02) << 2; /* B1 -> B3 */
    tmp2 |= (reg2 & 0x02) << 1; /* B1 -> B2 */
    tmp2 |= (reg3 & 0x01) << 1; /* B0 -> B1 */
    tmp2 |= (reg2 & 0x01) << 0; /* B7 -> B0 */

    /* Calculate final ECC code */
#ifdef CONFIG_MTD_NAND_ECC_SMC
    ecc_code[0] = ~tmp2;
    ecc_code[1] = ~tmp1;
#else
    ecc_code[0] = ~tmp1;
    ecc_code[1] = ~tmp2;
#endif
    ecc_code[2] = ((~reg1) << 2) | 0x03;

    return 0;
}

/**
 * @brief 打印命令行用法
 *
 * @details 输出两行提示：程序名及三个参数（NAND 镜像、起始地址、长度）。
 *          在 `main()` 参数个数不等于 4 时调用，随后进程以失败码退出。
 *
 * @note 缺陷登记：函数名拼写错误，应为 `usage`；且定义写成空参 `()` 而非
 *       `(void)`。均属代码现状，本批仅登记不改。
 */
void useage()
{
    printf("Useage:\n");
    printf("bb_nandflash_ecc nand_img start_address  size\n");
}

/**
 * @brief 对 NAND 镜像指定范围的数据区重算 ECC 并回写到每页 OOB
 *
 * @details `argv[1]` 为镜像路径，`argv[2]`/`argv[3]` 经 `strtol()`（基数 0，
 *          可写 `0x` 前缀）解析为起始地址与长度；二者均按不含 OOB 的数据编址
 *          给出，故实际文件偏移为「数据页号 ×（2048 + 64）」。校验：起始地址
 *          须小于 `BB_NAND_SIZE`、起始地址与长度须页对齐（2048 的倍数）、
 *          长度非 0。主循环逐页：`lseek()` 到页首 → `read()` 整页（数据 +
 *          OOB 共 2112 字节）→ 对页内 8 个 256 字节子块调用
 *          `nand_calculate_ecc()`，把各 3 字节 ECC 依次覆写到 OOB 偏移
 *          `BB_NAND_ECC_OFFSET` 起（第 40..63 字节）→ 再 `lseek()` 回页首、
 *          `write()` 整页回写。任一 `lseek()`/`read()`/`write()` 失败即打印
 *          页号并跳到 `error` 标签收尾。
 *
 * @param[in] argc 参数个数，须恰为 4，否则打印用法并以失败码退出
 * @param[in] argv 参数向量
 *
 * @return 全部页处理成功返回 0；打开失败、参数非法或任一 I/O 失败返回 1
 *
 * @note 缺陷登记：`start_address + size` 超出 `BB_NAND_SIZE` 未做联合校验，
 *       末段可越过镜像尾部依赖 `read()` 失败兜底；`strtol()` 解析失败与合法
 *       的 0 无法区分（0 长度另有显式检查）；ECC 写入假定 OOB 第 40..63 字节
 *       的原内容（如工厂坏块标记）可被安全覆盖。均属代码现状，本批仅登记不改。
 */
int main(int argc, char **argv)
{
    int      retcode = 1;
    uint32_t start_address, size;
    char    *nand_image;

    uint32_t pagenumber, pages;

    int      nand_fd;
    uint32_t i, j;

    uint8_t page_data[BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE];
    uint8_t ecc_data[3];

    if (argc != 4) {
        useage();
        exit(retcode);
    }

    nand_image    = argv[1];

    start_address = strtol(argv[2], NULL, 0);
    size          = strtol(argv[3], NULL, 0);

    nand_fd       = open(nand_image, O_RDWR);

    if (nand_fd < 0) {
        printf("Can not open nand image %s \n", nand_image);
        exit(retcode);
    }

    if (start_address >= BB_NAND_SIZE) {
        printf("start_address can no be more than 0x%x \n", BB_NAND_SIZE);
        goto error;
    }

    if ((start_address % BB_NAND_PAGE_SIZE) != 0) {
        printf("start_address should be aligned to page boundary \n");
        goto error;
    }

    if (size == 0) {
        printf("size can no be zero \n");
        goto error;
    }

    if ((size % BB_NAND_PAGE_SIZE) != 0) {
        printf("size should be aligned to page boundary \n");
        goto error;
    }

    pagenumber = start_address / BB_NAND_PAGE_SIZE;
    pages      = size / BB_NAND_PAGE_SIZE;

    for (i = 0; i < pages; i++) {
        if (lseek(nand_fd, pagenumber * (BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE), SEEK_SET) == -1) {
            printf("failed to seek page %d\n", pagenumber + i);
            goto error;
        }

        if (read(nand_fd, page_data, BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE) != (BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE)) {
            printf("failed to read page %d\n", pagenumber + i);
            goto error;
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (j = 0; j < BB_NAND_PAGE_SIZE / 256; j++) {
            nand_calculate_ecc(page_data + j * 256, ecc_data);
            memcpy(page_data + BB_NAND_PAGE_SIZE + BB_NAND_ECC_OFFSET + j * 3, ecc_data, 3);
        }

        if (lseek(nand_fd, pagenumber * (BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE), SEEK_SET) == -1) {
            printf("failed to seek page %d\n", pagenumber + i);
            goto error;
        }

        if (write(nand_fd, page_data, BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE) != (BB_NAND_PAGE_SIZE + BB_NAND_OOB_SIZE)) {
            printf("failed to write page %d\n", pagenumber + i);
            goto error;
        }

        pagenumber++;
    }

    retcode = 0;
error:
    close(nand_fd);
    return (retcode);
}
