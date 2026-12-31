/**
 * @file drivers/gpu/ipu-v3/ipu_param_mem.h
 * @brief 中文简要说明
 */
/*
 * Copyright 2005-2013 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file ipu_param_mem.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPU IDMAC 通道参数内存（CPMEM）的字段读写辅助宏与内联函数
 */
#ifndef __INCLUDE_IPU_PARAM_MEM_H__
#define __INCLUDE_IPU_PARAM_MEM_H__

#define DEV_DEBUG
#include <linux/printk.h>
#undef DEV_DEBUG
#include <libs/bitrev.h>

#include <linux/types.h>

#include "ipu_prv.h"

extern uint32_t *ipu_cpmem_base;

struct ipu_ch_param_word {
    uint32_t data[5];
    uint32_t res[3];
};

struct ipu_ch_param {
    struct ipu_ch_param_word word[2];
};

#define ipu_ch_param_addr(ipu, ch) (((struct ipu_ch_param *)ipu->cpmem_base) + (ch))

#define _param_word(base, w)       (((struct ipu_ch_param *)(base))->word[(w)].data)

#define ipu_ch_param_set_field(base, w, bit, size, v)                                                                                                \
    {                                                                                                                                                \
        int i   = (bit) / 32;                                                                                                                        \
        int off = (bit) % 32;                                                                                                                        \
        _param_word(base, w)[i] |= (v) << off;                                                                                                       \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            _param_word(base, w)[i + 1] |= (v) >> (off ? (32 - off) : 0);                                                                            \
        }                                                                                                                                            \
    }

#define ipu_ch_param_set_field_io(base, w, bit, size, v)                                                                                             \
    {                                                                                                                                                \
        int      i   = (bit) / 32;                                                                                                                   \
        int      off = (bit) % 32;                                                                                                                   \
        unsigned reg_offset;                                                                                                                         \
        uint32_t temp;                                                                                                                               \
        reg_offset = sizeof(struct ipu_ch_param_word) * w / 4;                                                                                       \
        reg_offset += i;                                                                                                                             \
        temp = readl((uint32_t *)base + reg_offset);                                                                                                 \
        temp |= (v) << off;                                                                                                                          \
        writel(temp, (uint32_t *)base + reg_offset);                                                                                                 \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            reg_offset++;                                                                                                                            \
            temp = readl((uint32_t *)base + reg_offset);                                                                                             \
            temp |= (v) >> (off ? (32 - off) : 0);                                                                                                   \
            writel(temp, (uint32_t *)base + reg_offset);                                                                                             \
        }                                                                                                                                            \
    }

#define ipu_ch_param_mod_field(base, w, bit, size, v)                                                                                                \
    {                                                                                                                                                \
        int      i    = (bit) / 32;                                                                                                                  \
        int      off  = (bit) % 32;                                                                                                                  \
        uint32_t mask = (1UL << size) - 1;                                                                                                           \
        uint32_t temp = _param_word(base, w)[i];                                                                                                     \
        temp &= ~(mask << off);                                                                                                                      \
        _param_word(base, w)[i] = temp | (v) << off;                                                                                                 \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            temp = _param_word(base, w)[i + 1];                                                                                                      \
            temp &= ~(mask >> (32 - off));                                                                                                           \
            _param_word(base, w)[i + 1] = temp | ((v) >> (off ? (32 - off) : 0));                                                                    \
        }                                                                                                                                            \
    }

#define ipu_ch_param_mod_field_io(base, w, bit, size, v)                                                                                             \
    {                                                                                                                                                \
        int      i    = (bit) / 32;                                                                                                                  \
        int      off  = (bit) % 32;                                                                                                                  \
        uint32_t mask = (1UL << size) - 1;                                                                                                           \
        unsigned reg_offset;                                                                                                                         \
        uint32_t temp;                                                                                                                               \
        reg_offset = sizeof(struct ipu_ch_param_word) * w / 4;                                                                                       \
        reg_offset += i;                                                                                                                             \
        temp = readl((uint32_t *)base + reg_offset);                                                                                                 \
        temp &= ~(mask << off);                                                                                                                      \
        temp |= (v) << off;                                                                                                                          \
        writel(temp, (uint32_t *)base + reg_offset);                                                                                                 \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            reg_offset++;                                                                                                                            \
            temp = readl((uint32_t *)base + reg_offset);                                                                                             \
            temp &= ~(mask >> (32 - off));                                                                                                           \
            temp |= ((v) >> (off ? (32 - off) : 0));                                                                                                 \
            writel(temp, (uint32_t *)base + reg_offset);                                                                                             \
        }                                                                                                                                            \
    }

#define ipu_ch_param_read_field(base, w, bit, size)                                                                                                  \
    ({                                                                                                                                               \
        uint32_t temp2;                                                                                                                              \
        int      i     = (bit) / 32;                                                                                                                 \
        int      off   = (bit) % 32;                                                                                                                 \
        uint32_t mask  = (1UL << size) - 1;                                                                                                          \
        uint32_t temp1 = _param_word(base, w)[i];                                                                                                    \
        temp1          = mask & (temp1 >> off);                                                                                                      \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            temp2 = _param_word(base, w)[i + 1];                                                                                                     \
            temp2 &= mask >> (off ? (32 - off) : 0);                                                                                                 \
            temp1 |= temp2 << (off ? (32 - off) : 0);                                                                                                \
        }                                                                                                                                            \
        temp1;                                                                                                                                       \
    })

#define ipu_ch_param_read_field_io(base, w, bit, size)                                                                                               \
    ({                                                                                                                                               \
        uint32_t temp1, temp2;                                                                                                                       \
        int      i    = (bit) / 32;                                                                                                                  \
        int      off  = (bit) % 32;                                                                                                                  \
        uint32_t mask = (1UL << size) - 1;                                                                                                           \
        unsigned reg_offset;                                                                                                                         \
        reg_offset = sizeof(struct ipu_ch_param_word) * w / 4;                                                                                       \
        reg_offset += i;                                                                                                                             \
        temp1 = readl((uint32_t *)base + reg_offset);                                                                                                \
        temp1 = mask & (temp1 >> off);                                                                                                               \
        if (((bit) + (size) - 1) / 32 > i) {                                                                                                         \
            reg_offset++;                                                                                                                            \
            temp2 = readl((uint32_t *)base + reg_offset);                                                                                            \
            temp2 &= mask >> (off ? (32 - off) : 0);                                                                                                 \
            temp1 |= temp2 << (off ? (32 - off) : 0);                                                                                                \
        }                                                                                                                                            \
        temp1;                                                                                                                                       \
    })

/**
 * @brief 查询通道第三块缓冲区对应的 CPMEM 条目号
 *
 * @details IPU 仅为部分通道（8、9、10、13、21、23、27、28）预留了额外的 CPMEM 条目，
 *          用于存放第三帧缓冲区的参数，映射关系依次为 64、65、66、67、68、69、70、71。
 *          其余通道返回 VMM_ERR_INVALID（负值），调用者据此用 @c sub_ch @c <= @c 0
 *          判断“无子条目”并跳过相关寄存器更新。
 *
 * @param[in] ch IDMAC 通道号
 *
 * @return 存在第三缓冲区时返回对应 CPMEM 条目号（64 至 71）；否则返回 VMM_ERR_INVALID
 */

static inline int __ipu_ch_get_third_buf_cpmem_num(int ch)
{
    switch (ch) {
        case 8:
            return 64;

        case 9:
            return 65;

        case 10:
            return 66;

        case 13:
            return 67;

        case 21:
            return 68;

        case 23:
            return 69;

        case 27:
            return 70;

        case 28:
            return 71;

        default:
            return VMM_ERR_INVALID;
    }

    return 0;
}

/**
 * @brief 设置通道参数中的 RGBA 分量位宽与偏移
 *
 * @details 在 CPMEM 的 word 1 中写入四个分量的打包信息：位宽减一后写入 3 位字段
 *          （bit 116/119/122/125），字节内偏移写入 5 位字段（bit 128/133/138/143）。
 *          仅适用于需按分量重排的打包像素格式（如 RGB565、BGR24、32bpp 各变体）。
 *
 * @param[in,out] p 待修改的通道参数结构
 * @param[in] red_width 红色分量位宽
 * @param[in] red_offset 红色分量偏移
 * @param[in] green_width 绿色分量位宽
 * @param[in] green_offset 绿色分量偏移
 * @param[in] blue_width 蓝色分量位宽
 * @param[in] blue_offset 蓝色分量偏移
 * @param[in] alpha_width alpha 分量位宽
 * @param[in] alpha_offset alpha 分量偏移
 */

static inline void _ipu_ch_params_set_packing(
    struct ipu_ch_param *p, int red_width, int red_offset, int green_width, int green_offset, int blue_width, int blue_offset, int alpha_width,
    int alpha_offset)
{
    /* Setup red width and offset */
    ipu_ch_param_set_field(p, 1, 116, 3, red_width - 1);
    ipu_ch_param_set_field(p, 1, 128, 5, red_offset);
    /* Setup green width and offset */
    ipu_ch_param_set_field(p, 1, 119, 3, green_width - 1);
    ipu_ch_param_set_field(p, 1, 133, 5, green_offset);
    /* Setup blue width and offset */
    ipu_ch_param_set_field(p, 1, 122, 3, blue_width - 1);
    ipu_ch_param_set_field(p, 1, 138, 5, blue_offset);
    /* Setup alpha width and offset */
    ipu_ch_param_set_field(p, 1, 125, 3, alpha_width - 1);
    ipu_ch_param_set_field(p, 1, 143, 5, alpha_offset);
}

/**
 * @brief 打印指定通道的 CPMEM 参数内容
 *
 * @details 在调试日志中先输出 word 0 与 word 1 各自的 5 个 32 位数据，再逐个回读并
 *          打印关键字段：像素格式（PFS）、每像素位数（BPP）、每突发像素数（NPB）、
 *          帧宽高（FW/FH）、两个缓冲区基址（EBA0/EBA1）、行跨度（Stride）、扫描顺序、
 *          UV 跨度、U/V 偏移以及四个分量的位宽与偏移。输出通过 dev_dbg 完成，未开启
 *          动态调试时不产生实际打印。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 */

static inline void _ipu_ch_param_dump(struct ipu_soc *ipu, int ch)
{
    struct ipu_ch_param *p = ipu_ch_param_addr(ipu, ch);

    /* Avoid a warning when the debug is disabled */
    p                      = p;

    /* struct ipu_ch_param *p = ipu_ch_param_addr(ipu, ch); */
    dev_dbg(
        ipu->dev, "ch %d word 0 - %08X %08X %08X %08X %08X\n", ch, p->word[0].data[0], p->word[0].data[1], p->word[0].data[2], p->word[0].data[3],
        p->word[0].data[4]);
    dev_dbg(
        ipu->dev, "ch %d word 1 - %08X %08X %08X %08X %08X\n", ch, p->word[1].data[0], p->word[1].data[1], p->word[1].data[2], p->word[1].data[3],
        p->word[1].data[4]);
    dev_dbg(ipu->dev, "PFS 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 85, 4));
    dev_dbg(ipu->dev, "BPP 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 107, 3));
    dev_dbg(ipu->dev, "NPB 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 78, 7));

    dev_dbg(ipu->dev, "FW %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 125, 13));
    dev_dbg(ipu->dev, "FH %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 138, 12));
    dev_dbg(ipu->dev, "EBA0 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 0, 29) << 3);
    dev_dbg(ipu->dev, "EBA1 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 29, 29) << 3);
    dev_dbg(ipu->dev, "Stride %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 102, 14));
    dev_dbg(ipu->dev, "scan_order %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 113, 1));
    dev_dbg(ipu->dev, "uv_stride %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 128, 14));
    dev_dbg(ipu->dev, "u_offset 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 46, 22) << 3);
    dev_dbg(ipu->dev, "v_offset 0x%x\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 68, 22) << 3);

    dev_dbg(ipu->dev, "Width0 %d+1\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 116, 3));
    dev_dbg(ipu->dev, "Width1 %d+1\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 119, 3));
    dev_dbg(ipu->dev, "Width2 %d+1\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 122, 3));
    dev_dbg(ipu->dev, "Width3 %d+1\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 125, 3));
    dev_dbg(ipu->dev, "Offset0 %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 128, 5));
    dev_dbg(ipu->dev, "Offset1 %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 133, 5));
    dev_dbg(ipu->dev, "Offset2 %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 138, 5));
    dev_dbg(ipu->dev, "Offset3 %d\n", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 143, 5));
}

/**
 * @brief 把一份通道参数写入指定 CPMEM 条目
 *
 * @details 每个 CPMEM 条目由 8 个 32 位字组成，其中前 5 个为有效数据、后 3 个保留。
 *          函数按 word 0、word 1 的顺序各写 5 个字，每写完一组跳过 12 字节保留区，
 *          因此写入地址与硬件布局严格对应。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch 目标 CPMEM 条目号（既可以是 IDMAC 通道号，也可以是第三缓冲区条目号）
 * @param[in] params 待写入的通道参数
 */

static inline void fill_cpmem(struct ipu_soc *ipu, int ch, struct ipu_ch_param *params)
{
    int   i, w;
    void *addr = ipu_ch_param_addr(ipu, ch);

    /* 2 words, 5 valid data */
    for (w = 0; w < 2; w++) {
        for (i = 0; i < 5; i++) {
            writel(params->word[w].data[i], addr);
            addr += 4;
        }

        addr += 12;
    }
}

/**
 * @brief 按像素格式生成并写入一条 IDMAC 通道的 CPMEM 参数
 *
 * @details 先在栈上清零一份 ipu_ch_param，随后填充：
 *          1. 帧宽高与行跨度；通道 8、9、10 在未启用 VDOA 时按隔行处理（高度与跨度
 *             均折半），其余情况或启用 VDOA 时使用整帧高度与原始跨度。
 *          2. EBA0/EBA1 取物理地址右移 3 位（8 字节粒度），地址未按 8 字节对齐时
 *             仅打印告警而不修正。
 *          3. 按 pixel_fmt 设置每像素位数、像素格式编码、突发像素数，并在需要时写入
 *             RGBA 分量打包信息或 U/V 平面偏移；YUV420/YVU420 会先把 uv_stride 抬到
 *             至少 stride/2，通道 8、9、10 还会把 uv_stride 翻倍以容纳两场。
 *          4. 若调用者传入非零 u/v（裁剪场景），直接覆盖按格式算出的 U/V 偏移。
 *          5. UBO/VBO 按 22 位、8 字节粒度写入，越界或未对齐只告警；最后调用
 *             fill_cpmem 写入该通道条目。
 *          6. addr2 非零时，把第三缓冲区基址写入该通道的第三缓冲区 CPMEM 条目，
 *             该条目按单缓冲区配置（EBA0 为 addr2、EBA1 清零）；通道没有对应条目时
 *             直接返回。
 *          遇到未实现的像素格式只打印错误日志，仍会用其余已填字段继续写入 CPMEM。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] pixel_fmt 像素格式（IPU_PIX_FMT_xxx）
 * @param[in] width 帧宽（像素）
 * @param[in] height 帧高（像素）
 * @param[in] stride 行跨度（字节）
 * @param[in] u U 平面起始偏移，0 表示由函数按格式推算
 * @param[in] v V 平面起始偏移，0 表示由函数按格式推算
 * @param[in] uv_stride UV 平面行跨度
 * @param[in] addr0 第一缓冲区物理地址
 * @param[in] addr1 第二缓冲区物理地址
 * @param[in] addr2 第三缓冲区物理地址，0 表示不使用第三缓冲区
 */

static inline void _ipu_ch_param_init(
    struct ipu_soc *ipu, int ch, uint32_t pixel_fmt, uint32_t width, uint32_t height, uint32_t stride, uint32_t u, uint32_t v, uint32_t uv_stride,
    dma_addr_t addr0, dma_addr_t addr1, dma_addr_t addr2)
{
    uint32_t            u_offset = 0;
    uint32_t            v_offset = 0;
    int32_t             sub_ch   = 0;
    struct ipu_ch_param params;

    memset(&params, 0, sizeof(params));

    ipu_ch_param_set_field(&params, 0, 125, 13, width - 1);

    if (((ch == 8) || (ch == 9) || (ch == 10)) && !ipu->vdoa_en) {
        ipu_ch_param_set_field(&params, 0, 138, 12, (height / 2) - 1);
        ipu_ch_param_set_field(&params, 1, 102, 14, (stride * 2) - 1);
    } else {
        /* note: for vdoa+vdi- ch8/9/10, always use band mode */
        ipu_ch_param_set_field(&params, 0, 138, 12, height - 1);
        ipu_ch_param_set_field(&params, 1, 102, 14, stride - 1);
    }

    /* EBA is 8-byte aligned */
    ipu_ch_param_set_field(&params, 1, 0, 29, addr0 >> 3);
    ipu_ch_param_set_field(&params, 1, 29, 29, addr1 >> 3);

    if (addr0 % 8) {
        dev_warn(ipu->dev, "IDMAC%d's EBA0 is not 8-byte aligned\n", ch);
    }

    if (addr1 % 8) {
        dev_warn(ipu->dev, "IDMAC%d's EBA1 is not 8-byte aligned\n", ch);
    }

    switch (pixel_fmt) {
        case IPU_PIX_FMT_GENERIC:
            /*Represents 8-bit Generic data */
            ipu_ch_param_set_field(&params, 0, 107, 3, 5); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 6);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 63); /* burst size */

            break;

        case IPU_PIX_FMT_GENERIC_16:
            /* Represents 16-bit generic data */
            ipu_ch_param_set_field(&params, 0, 107, 3, 3); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 6);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */

            break;

        case IPU_PIX_FMT_GENERIC_32:
            /*Represents 32-bit Generic data */
            break;

        case IPU_PIX_FMT_RGB565:
            ipu_ch_param_set_field(&params, 0, 107, 3, 3); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */

            _ipu_ch_params_set_packing(&params, 5, 0, 6, 5, 5, 11, 8, 16);
            break;

        case IPU_PIX_FMT_BGR24:
            ipu_ch_param_set_field(&params, 0, 107, 3, 1); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 19); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 0, 8, 8, 8, 16, 8, 24);
            break;

        case IPU_PIX_FMT_RGB24:
        case IPU_PIX_FMT_YUV444:
            ipu_ch_param_set_field(&params, 0, 107, 3, 1); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 19); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 16, 8, 8, 8, 0, 8, 24);
            break;

        case IPU_PIX_FMT_VYU444:
            ipu_ch_param_set_field(&params, 0, 107, 3, 1); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 19); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 8, 8, 0, 8, 16, 8, 24);
            break;

        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_BGR32:
            ipu_ch_param_set_field(&params, 0, 107, 3, 0); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 8, 8, 16, 8, 24, 8, 0);
            break;

        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_RGB32:
            ipu_ch_param_set_field(&params, 0, 107, 3, 0); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 24, 8, 16, 8, 8, 8, 0);
            break;

        case IPU_PIX_FMT_ABGR32:
            ipu_ch_param_set_field(&params, 0, 107, 3, 0); /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 7);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */

            _ipu_ch_params_set_packing(&params, 8, 0, 8, 8, 8, 16, 8, 24);
            break;

        case IPU_PIX_FMT_UYVY:
            ipu_ch_param_set_field(&params, 0, 107, 3, 3);     /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 0xA);    /* pix format */

            if ((ch == 8) || (ch == 9) || (ch == 10)) {
                ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */
            } else {
                ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            }

            break;

        case IPU_PIX_FMT_YUYV:
            ipu_ch_param_set_field(&params, 0, 107, 3, 3);  /* bits/pixel */
            ipu_ch_param_set_field(&params, 1, 85, 4, 0x8); /* pix format */

            if ((ch == 8) || (ch == 9) || (ch == 10)) {
                if (ipu->vdoa_en) {
                    ipu_ch_param_set_field(&params, 1, 78, 7, 31);
                } else {
                    ipu_ch_param_set_field(&params, 1, 78, 7, 15);
                }
            } else {
                ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            }

            break;

        case IPU_PIX_FMT_YUV420P2:
        case IPU_PIX_FMT_YUV420P:
            ipu_ch_param_set_field(&params, 1, 85, 4, 2); /* pix format */

            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            u_offset = stride * height;
            v_offset = u_offset + (uv_stride * height / 2);

            if ((ch == 8) || (ch == 9) || (ch == 10)) {
                ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */
                uv_stride = uv_stride * 2;
            } else {
                ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            }

            break;

        case IPU_PIX_FMT_YVU420P:
            ipu_ch_param_set_field(&params, 1, 85, 4, 2); /* pix format */

            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            v_offset = stride * height;
            u_offset = v_offset + (uv_stride * height / 2);

            if ((ch == 8) || (ch == 9) || (ch == 10)) {
                ipu_ch_param_set_field(&params, 1, 78, 7, 15); /* burst size */
                uv_stride = uv_stride * 2;
            } else {
                ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            }

            break;

        case IPU_PIX_FMT_YVU422P:
            /* BPP & pixel format */
            ipu_ch_param_set_field(&params, 1, 85, 4, 1);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */

            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            v_offset = (v == 0) ? stride * height : v;
            u_offset = (u == 0) ? v_offset + v_offset / 2 : u;
            break;

        case IPU_PIX_FMT_YUV422P:
            /* BPP & pixel format */
            ipu_ch_param_set_field(&params, 1, 85, 4, 1);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */

            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            u_offset = (u == 0) ? stride * height : u;
            v_offset = (v == 0) ? u_offset + u_offset / 2 : v;
            break;

        case IPU_PIX_FMT_YUV444P:
            /* BPP & pixel format */
            ipu_ch_param_set_field(&params, 1, 85, 4, 0);  /* pix format */
            ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            uv_stride = stride;
            u_offset  = (u == 0) ? stride * height : u;
            v_offset  = (v == 0) ? u_offset * 2 : v;
            break;

        case IPU_PIX_FMT_NV12:
            /* BPP & pixel format */
            ipu_ch_param_set_field(&params, 1, 85, 4, 4); /* pix format */
            uv_stride = stride;
            u_offset  = (u == 0) ? stride * height : u;

            if ((ch == 8) || (ch == 9) || (ch == 10)) {
                if (ipu->vdoa_en) {
                    /* one field buffer, memory width 64bits */
                    ipu_ch_param_set_field(&params, 1, 78, 7, 63);
                } else {
                    ipu_ch_param_set_field(&params, 1, 78, 7, 15);
                    /* top/bottom field in one buffer*/
                    uv_stride = uv_stride * 2;
                }
            } else {
                ipu_ch_param_set_field(&params, 1, 78, 7, 31); /* burst size */
            }

            break;

        default:
            dev_err(ipu->dev, "mxc ipu: unimplemented pixel format\n");
            break;
    }

    /*set burst size to 16*/

    if (uv_stride) {
        ipu_ch_param_set_field(&params, 1, 128, 14, uv_stride - 1);
    }

    /* Get the uv offset from user when need cropping */
    if (u || v) {
        u_offset = u;
        v_offset = v;
    }

    /* UBO and VBO are 22-bit and 8-byte aligned */
    if (u_offset / 8 > 0x3fffff) {
        dev_warn(ipu->dev, "IDMAC%d's U offset exceeds IPU limitation\n", ch);
    }

    if (v_offset / 8 > 0x3fffff) {
        dev_warn(ipu->dev, "IDMAC%d's V offset exceeds IPU limitation\n", ch);
    }

    if (u_offset % 8) {
        dev_warn(ipu->dev, "IDMAC%d's U offset is not 8-byte aligned\n", ch);
    }

    if (v_offset % 8) {
        dev_warn(ipu->dev, "IDMAC%d's V offset is not 8-byte aligned\n", ch);
    }

    ipu_ch_param_set_field(&params, 0, 46, 22, u_offset / 8);
    ipu_ch_param_set_field(&params, 0, 68, 22, v_offset / 8);

    dev_dbg(ipu->dev, "initializing idma ch %d @ %p\n", ch, ipu_ch_param_addr(ipu, ch));
    fill_cpmem(ipu, ch, &params);

    if (addr2) {
        sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

        if (sub_ch <= 0) {
            return;
        }

        ipu_ch_param_set_field(&params, 1, 0, 29, addr2 >> 3);
        ipu_ch_param_set_field(&params, 1, 29, 29, 0);

        if (addr2 % 8) {
            dev_warn(
                ipu->dev,
                "IDMAC%d's sub-CPMEM entry%d EBA0 is not "
                "8-byte aligned\n",
                ch, sub_ch);
        }

        dev_dbg(ipu->dev, "initializing idma ch %d @ %p sub cpmem\n", ch, ipu_ch_param_addr(ipu, sub_ch));
        fill_cpmem(ipu, sub_ch, &params);
    }
};

/**
 * @brief 修改通道的突发长度
 *
 * @details 把 burst_pixels 减一后写入 CPMEM word 1 的 7 位突发长度字段（bit 78）；
 *          若该通道存在第三缓冲区条目，则同步修改该条目中的同一字段。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] burst_pixels 每次突发的像素数，写入硬件时减一
 */

static inline void _ipu_ch_param_set_burst_size(struct ipu_soc *ipu, uint32_t ch, uint16_t burst_pixels)
{
    int32_t sub_ch = 0;

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 78, 7, burst_pixels - 1);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 78, 7, burst_pixels - 1);
};

/**
 * @brief 读取通道的突发长度
 *
 * @details 回读 CPMEM word 1 中 7 位的突发长度字段并加一，还原为像素数；
 *          仅访问主通道条目，不涉及第三缓冲区条目。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 *
 * @return 该通道配置的突发像素数
 */

static inline int _ipu_ch_param_get_burst_size(struct ipu_soc *ipu, uint32_t ch)
{
    return ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 78, 7) + 1;
};

/**
 * @brief 读取通道 CPMEM 中的每像素位数编码
 *
 * @details 回读 CPMEM word 0 中 3 位的 BPP 字段，原样返回 IPU 的编码值而不做换算：
 *          0 表示 32bpp、1 表示 24bpp、3 表示 16bpp、5 表示 8bpp（与
 *          @c _ipu_ch_param_init 中写入的编码一致），因此返回值并非每像素的实际位数。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 *
 * @return BPP 字段的原始编码值
 */

static inline int _ipu_ch_param_get_bpp(struct ipu_soc *ipu, uint32_t ch)
{
    return ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 107, 3);
};

/**
 * @brief 更新通道某个缓冲区的物理基址
 *
 * @details bufNum 为 0 或 1 时，把 phyaddr 右移 3 位后写入 CPMEM word 1 中对应位置
 *          的 29 位缓冲区地址字段（bit 0 或 bit 29）；bufNum 为 2 时改为定位该通道的
 *          第三缓冲区条目，并把目标字段固定为该条目的 EBA0。通道没有第三缓冲区条目
 *          时函数直接返回，不做任何写入。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] bufNum 缓冲区序号（0、1 或 2）
 * @param[in] phyaddr 新缓冲区的物理地址，按 8 字节粒度截断
 */

static inline void _ipu_ch_param_set_buffer(struct ipu_soc *ipu, uint32_t ch, int bufNum, dma_addr_t phyaddr)
{
    if (bufNum == 2) {
        ch = __ipu_ch_get_third_buf_cpmem_num(ch);

        if (ch <= 0) {
            return;
        }

        bufNum = 0;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 29 * bufNum, 29, phyaddr / 8);
};

/**
 * @brief 设置通道的旋转模式
 *
 * @details 由于硬件寄存器中旋转位的排列与枚举顺序相反，先把 rot 做 8 位位反转再右移
 *          5 位得到 3 位编码，写入 CPMEM word 0 的旋转字段（bit 119）；通道存在第三
 *          缓冲区条目时同时写入。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] rot 旋转模式枚举
 */

static inline void _ipu_ch_param_set_rotation(struct ipu_soc *ipu, uint32_t ch, ipu_rotate_mode_t rot)
{
    uint32_t temp_rot = bitrev8(rot) >> 5;
    int32_t  sub_ch   = 0;

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 0, 119, 3, temp_rot);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 119, 3, temp_rot);
};

/**
 * @brief 把通道设置为块模式
 *
 * @details 将 CPMEM word 0 中 2 位的块模式字段（bit 117）置为 1，使 IDMAC 按块而非
 *          按行搬运数据；通道存在第三缓冲区条目时同步设置。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 */

static inline void _ipu_ch_param_set_block_mode(struct ipu_soc *ipu, uint32_t ch)
{
    int32_t sub_ch = 0;

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 0, 117, 2, 1);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 117, 2, 1);
};

/**
 * @brief 配置通道是否使用独立的 alpha 通道
 *
 * @details 按 option 置位或清零 CPMEM word 1 中 1 位的“使用独立 alpha 通道”字段
 *          （bit 89）；通道存在第三缓冲区条目时做相同处理。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] option true 表示 alpha 来自独立通道，false 表示随像素数据携带
 */

static inline void _ipu_ch_param_set_alpha_use_separate_channel(struct ipu_soc *ipu, uint32_t ch, bool option)
{
    int32_t sub_ch = 0;

    if (option) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 89, 1, 1);
    } else {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 89, 1, 0);
    }

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    if (option) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 89, 1, 1);
    } else {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 89, 1, 0);
    }
};

/**
 * @brief 使能通道的 alpha 条件读取
 *
 * @details 将 CPMEM word 1 中 1 位的 alpha 条件读字段（bit 149）置 1，使 IDMAC 在
 *          读取像素时一并读取 alpha 条件；通道存在第三缓冲区条目时同步置位。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 */

static inline void _ipu_ch_param_set_alpha_condition_read(struct ipu_soc *ipu, uint32_t ch)
{
    int32_t sub_ch = 0;

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 149, 1, 1);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 149, 1, 1);
};

/**
 * @brief 设置通道使用哪块本地 alpha 内存
 *
 * @details 按通道角色选择本地 alpha 内存索引：通道 14（PRP graphic）用 0、
 *          15（PP graphic）用 1、27（DP 前景）用 2、23（DP 背景）用 4，写入 CPMEM
 *          word 1 的 3 位字段（bit 90）；通道存在第三缓冲区条目时同步写入。
 *          其他通道视为不支持，打印错误日志后直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 */

static inline void _ipu_ch_param_set_alpha_buffer_memory(struct ipu_soc *ipu, uint32_t ch)
{
    int     alp_mem_idx;
    int32_t sub_ch = 0;

    switch (ch) {
        case 14: /* PRP graphic */
            alp_mem_idx = 0;
            break;

        case 15: /* PP graphic */
            alp_mem_idx = 1;
            break;

        case 23: /* DP BG SYNC graphic */
            alp_mem_idx = 4;
            break;

        case 27: /* DP FG SYNC graphic */
            alp_mem_idx = 2;
            break;

        default:
            dev_err(
                ipu->dev, "unsupported correlative channel of local "
                          "alpha channel\n");
            return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 90, 3, alp_mem_idx);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 90, 3, alp_mem_idx);
};

/**
 * @brief 把通道切换为隔行扫描并设置行间偏移
 *
 * @details 先把 CPMEM word 0 的扫描顺序字段（bit 113）置 1 表示隔行；随后回读行跨度
 *          字段（word 1 bit 102 起 14 位）加一得到实际跨度，检查其 8 字节粒度值是否
 *          超过 20 位上限、是否按 8 字节对齐（仅告警），再把“跨度/8”写入 20 位的行间
 *          偏移字段（word 1 bit 58），最后把跨度翻倍后减一写回跨度字段，表示两场合计
 *          的行跨度。上述写操作在通道存在第三缓冲区条目时同样施加于该条目。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 */

static inline void _ipu_ch_param_set_interlaced_scan(struct ipu_soc *ipu, uint32_t ch)
{
    uint32_t stride;
    int32_t  sub_ch = 0;

    sub_ch          = __ipu_ch_get_third_buf_cpmem_num(ch);

    ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, ch), 0, 113, 1, 1);

    if (sub_ch > 0) {
        ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 113, 1, 1);
    }

    stride = ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 1, 102, 14) + 1;

    /* ILO is 20-bit and 8-byte aligned */
    if (stride / 8 > 0xfffff) {
        dev_warn(ipu->dev, "IDMAC%d's ILO exceeds IPU limitation\n", ch);
    }

    if (stride % 8) {
        dev_warn(ipu->dev, "IDMAC%d's ILO is not 8-byte aligned\n", ch);
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 58, 20, stride / 8);

    if (sub_ch > 0) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 58, 20, stride / 8);
    }

    stride *= 2;
    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 102, 14, stride - 1);

    if (sub_ch > 0) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 102, 14, stride - 1);
    }
};

/**
 * @brief 设置通道的 AXI 总线标识
 *
 * @details 先把 id 对 4 取模（AXI ID 字段只有 2 位），再写入 CPMEM word 1 的
 *          AXI ID 字段（bit 93）；通道存在第三缓冲区条目时同步写入。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] id 期望的 AXI ID，超出 0 至 3 范围时按 4 取模
 */

static inline void _ipu_ch_param_set_axi_id(struct ipu_soc *ipu, uint32_t ch, uint32_t id)
{
    int32_t sub_ch = 0;

    id %= 4;

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 1, 93, 2, id);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 93, 2, id);
};

/* IDMAC U/V offset changing support */
/* U and V input is not affected, */
/* the update is done by new calculation according to */
/**
 * @brief 按裁剪偏移重新计算并更新通道的 U/V 平面偏移
 *
 * @details 用于 IDMAC 的 U/V 偏移动态更新：输入参数 u/v 本身不被修改，函数根据
 *          vertical_offset 与 horizontal_offset 重新推导新的 UBO/VBO。
 *          对平面格式（YUV420P/YVU420P/YVU422P/YUV422P/YUV444P/NV12）先按目标格式
 *          推算裁剪后 U/V 平面起点，再结合调用者给出的 u/v 基准算出修正值 u_fix/v_fix，
 *          取“推算值”和“修正值”中的较大者作为最终偏移；对打包格式（RGB、UYVY、YUYV、
 *          GENERIC 等）不做专门计算。随后按 22 位上限与 8 字节对齐要求检查并告警，
 *          仅当新值与寄存器中现值不同时才回写 UBO/VBO，最后对第三缓冲区条目做同样
 *          的比较与更新（无该条目则提前返回）。
 *          width 参数在本函数中未参与计算。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] pixel_fmt 像素格式（IPU_PIX_FMT_xxx）
 * @param[in] width 帧宽（像素），本函数未使用
 * @param[in] height 帧高（像素）
 * @param[in] stride 行跨度（字节）
 * @param[in] u 原 U 平面偏移，非 0 时作为修正基准
 * @param[in] v 原 V 平面偏移，非 0 时作为修正基准
 * @param[in] uv_stride UV 平面行跨度，小于 stride/2 时按 stride/2 处理
 * @param[in] vertical_offset 垂直方向裁剪起点（行）
 * @param[in] horizontal_offset 水平方向裁剪起点（像素）
 */
static inline void _ipu_ch_offset_update(
    struct ipu_soc *ipu, int ch, uint32_t pixel_fmt, uint32_t width, uint32_t height, uint32_t stride, uint32_t u, uint32_t v, uint32_t uv_stride,
    uint32_t vertical_offset, uint32_t horizontal_offset)
{
    uint32_t u_offset   = 0;
    uint32_t v_offset   = 0;
    uint32_t old_offset = 0;
    uint32_t u_fix      = 0;
    uint32_t v_fix      = 0;
    int32_t  sub_ch     = 0;

    switch (pixel_fmt) {
        case IPU_PIX_FMT_GENERIC:
        case IPU_PIX_FMT_GENERIC_16:
        case IPU_PIX_FMT_GENERIC_32:
        case IPU_PIX_FMT_RGB565:
        case IPU_PIX_FMT_BGR24:
        case IPU_PIX_FMT_RGB24:
        case IPU_PIX_FMT_YUV444:
        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_BGR32:
        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_RGB32:
        case IPU_PIX_FMT_ABGR32:
        case IPU_PIX_FMT_UYVY:
        case IPU_PIX_FMT_YUYV:
            break;

        case IPU_PIX_FMT_YUV420P2:
        case IPU_PIX_FMT_YUV420P:
            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            u_offset =
                stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset / 2) + horizontal_offset / 2;
            v_offset = u_offset + (uv_stride * height / 2);
            u_fix =
                u ? (u + (uv_stride * vertical_offset / 2) + (horizontal_offset / 2) - (stride * vertical_offset) - (horizontal_offset)) : u_offset;
            v_fix =
                v ? (v + (uv_stride * vertical_offset / 2) + (horizontal_offset / 2) - (stride * vertical_offset) - (horizontal_offset)) : v_offset;

            break;

        case IPU_PIX_FMT_YVU420P:
            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            v_offset =
                stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset / 2) + horizontal_offset / 2;
            u_offset = v_offset + (uv_stride * height / 2);
            u_fix =
                u ? (u + (uv_stride * vertical_offset / 2) + (horizontal_offset / 2) - (stride * vertical_offset) - (horizontal_offset)) : u_offset;
            v_fix =
                v ? (v + (uv_stride * vertical_offset / 2) + (horizontal_offset / 2) - (stride * vertical_offset) - (horizontal_offset)) : v_offset;

            break;

        case IPU_PIX_FMT_YVU422P:
            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            v_offset = stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset) + horizontal_offset / 2;
            u_offset = v_offset + uv_stride * height;
            u_fix    = u ? (u + (uv_stride * vertical_offset) + horizontal_offset / 2 - (stride * vertical_offset) - (horizontal_offset)) : u_offset;
            v_fix    = v ? (v + (uv_stride * vertical_offset) + horizontal_offset / 2 - (stride * vertical_offset) - (horizontal_offset)) : v_offset;
            break;

        case IPU_PIX_FMT_YUV422P:
            if (uv_stride < stride / 2) {
                uv_stride = stride / 2;
            }

            u_offset = stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset) + horizontal_offset / 2;
            v_offset = u_offset + uv_stride * height;
            u_fix    = u ? (u + (uv_stride * vertical_offset) + horizontal_offset / 2 - (stride * vertical_offset) - (horizontal_offset)) : u_offset;
            v_fix    = v ? (v + (uv_stride * vertical_offset) + horizontal_offset / 2 - (stride * vertical_offset) - (horizontal_offset)) : v_offset;
            break;

        case IPU_PIX_FMT_YUV444P:
            uv_stride = stride;
            u_offset  = stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset) + horizontal_offset;
            v_offset  = u_offset + uv_stride * height;
            u_fix     = u ? (u + (uv_stride * vertical_offset) + horizontal_offset - (stride * vertical_offset) - (horizontal_offset)) : u_offset;
            v_fix     = v ? (v + (uv_stride * vertical_offset) + horizontal_offset - (stride * vertical_offset) - (horizontal_offset)) : v_offset;
            break;

        case IPU_PIX_FMT_NV12:
            uv_stride = stride;
            u_offset = stride * (height - vertical_offset - 1) + (stride - horizontal_offset) + (uv_stride * vertical_offset / 2) + horizontal_offset;
            u_fix    = u ? (u + (uv_stride * vertical_offset / 2) + horizontal_offset - (stride * vertical_offset) - (horizontal_offset)) : u_offset;

            break;

        default:
            dev_err(ipu->dev, "mxc ipu: unimplemented pixel format\n");
            break;
    }

    if (u_fix > u_offset) {
        u_offset = u_fix;
    }

    if (v_fix > v_offset) {
        v_offset = v_fix;
    }

    /* UBO and VBO are 22-bit and 8-byte aligned */
    if (u_offset / 8 > 0x3fffff) {
        dev_warn(ipu->dev, "IDMAC%d's U offset exceeds IPU limitation\n", ch);
    }

    if (v_offset / 8 > 0x3fffff) {
        dev_warn(ipu->dev, "IDMAC%d's V offset exceeds IPU limitation\n", ch);
    }

    if (u_offset % 8) {
        dev_warn(ipu->dev, "IDMAC%d's U offset is not 8-byte aligned\n", ch);
    }

    if (v_offset % 8) {
        dev_warn(ipu->dev, "IDMAC%d's V offset is not 8-byte aligned\n", ch);
    }

    old_offset = ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 46, 22);

    if (old_offset != u_offset / 8) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 0, 46, 22, u_offset / 8);
    }

    old_offset = ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 68, 22);

    if (old_offset != v_offset / 8) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, ch), 0, 68, 22, v_offset / 8);
    }

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    old_offset = ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 46, 22);

    if (old_offset != u_offset / 8) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 46, 22, u_offset / 8);
    }

    old_offset = ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 68, 22);

    if (old_offset != v_offset / 8) {
        ipu_ch_param_mod_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 68, 22, v_offset / 8);
    }
};

/**
 * @brief 设置通道 alpha 分量的位宽
 *
 * @details 将 alpha_width 减一后写入 CPMEM word 1 中 3 位的 alpha 位宽字段
 *          （bit 125）；通道存在第三缓冲区条目时同步写入。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] alpha_width alpha 分量位宽，写入硬件时减一
 */

static inline void _ipu_ch_params_set_alpha_width(struct ipu_soc *ipu, uint32_t ch, int alpha_width)
{
    int32_t sub_ch = 0;

    ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, ch), 1, 125, 3, alpha_width - 1);

    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, sub_ch), 1, 125, 3, alpha_width - 1);
};

/**
 * @brief 设置通道的条带模式高度
 *
 * @details 把 band_height 减一后写入 CPMEM word 0 中 3 位的条带模式字段（bit 114），
 *          表示每条的像素行数；通道存在第三缓冲区条目时同步写入。函数末尾还会回读
 *          该字段并打印调试日志。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ch IDMAC 通道号
 * @param[in] band_height 每条包含的像素行数，写入硬件时减一
 */

static inline void _ipu_ch_param_set_bandmode(struct ipu_soc *ipu, uint32_t ch, uint32_t band_height)
{
    int32_t sub_ch = 0;

    ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, ch), 0, 114, 3, band_height - 1);
    sub_ch = __ipu_ch_get_third_buf_cpmem_num(ch);

    if (sub_ch <= 0) {
        return;
    }

    ipu_ch_param_set_field_io(ipu_ch_param_addr(ipu, sub_ch), 0, 114, 3, band_height - 1);

    dev_dbg(ipu->dev, "BNDM 0x%x, ", ipu_ch_param_read_field_io(ipu_ch_param_addr(ipu, ch), 0, 114, 3));
}

/**
 * @brief 判断像素格式的 alpha 分量是否位于最高 8 位
 *
 * @details IPUv3 的 IDMAC 从图形平面读取 32bpp 像素时存在硬件缺陷：当 alpha 分量
 *          位于最高 8 位且启用了对应的独立 alpha 通道时，读取结果不正确。本函数据此
 *          识别受影响格式：BGRA32、BGR32、RGBA32、RGB32 返回 true，其余格式返回 false，
 *          调用者可在启用独立 alpha 通道前用其规避该缺陷。
 *
 * @param[in] pixel_fmt 像素格式（IPU_PIX_FMT_xxx）
 *
 * @return alpha 分量位于最高 8 位时返回 true，否则返回 false
 */
static inline bool _ipu_ch_param_bad_alpha_pos(uint32_t pixel_fmt)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (pixel_fmt) {
        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_BGR32:
        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_RGB32:
            return true;
        default:
            break;
    }

    return false;
}
#endif
