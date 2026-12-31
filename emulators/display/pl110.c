/**
 * Copyright (c) 2013 Anup Patel.
 * All rights reserved.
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
 * @file pl110.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief PrimeCell PL110/PL111（AMBA CLCD）彩色 LCD 控制器模拟器
 * @details 模拟 PL110/PL111 的时序、上/下层基址、中断屏蔽与调色板寄存器，
 *          并把客户机的帧缓冲经 drawfn 转换后刷新到虚拟显示设备。
 *
 * The source has been largely adapted from QEMU sources:
 * hw/display/pl110.c
 *
 * Arm PrimeCell PL110 Color LCD Controller
 *
 * Copyright (c) 2005-2009 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <vio/vmm_pixel_ops.h>
#include <vio/vmm_virtual_display.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>

#include "drawfn.h"

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "PL110 CLCD Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_VDISPLAY_IPRIORITY + 1)
#define MODULE_INIT      pl110_emulator_init
#define MODULE_EXIT      pl110_emulator_exit

/** @name LCDControl 控制寄存器位定义
 *  @{
 */
#define PL110_CR_EN      0x001  /**< 位 0：LCD 控制器逻辑使能 */
#define PL110_CR_BGR     0x100  /**< 位 8：像素颜色分量按 BGR 顺序排列 */
#define PL110_CR_BEBO    0x200  /**< 位 9：大端字节序且大端像素序（BBBP） */
#define PL110_CR_BEPO    0x400  /**< 位 10：大端字节序且小端像素序（BBLP） */
#define PL110_CR_PWR     0x800  /**< 位 11：电源使能 */
/** @} */

/* The Versatile/PB uses a slightly modified PL110 controller. */
/**
 * @brief PL110 控制器版本
 */
enum pl110_version {
    PL110,           /**< 标准 PL110：偏移 0x18 为 LCDIMSC、0x1C 为 LCDControl */
    PL110_VERSATILE, /**< Versatile/PB 板载变体：寄存器布局按非 PL110 处理 */
    PL111            /**< PL111：寄存器布局按非 PL110 处理，且 5551/565 由 bpp 字段直接选择 */
};

/**
 * @brief PL110 设备整体状态
 */
struct pl110_state {
    struct vmm_guest           *guest;      /**< 所属客户机 */
    struct vmm_virtual_display *vdis;       /**< 关联的虚拟显示设备，帧缓冲由此呈现 */
    uint8_t                     id[8];      /**< PrimeCell ID 字节序列，取自匹配配置表的 id0~id7 */
    uint32_t                    version;    /**< 控制器版本，取 enum pl110_version */
    uint32_t                    irq;        /**< 设备树 interrupts 属性中的中断号（当前未用于中断上报） */
    uint32_t                    mux_in;     /**< 外部 16 位格式复用器的输入中断号，UINT_MAX 表示未连接 */

    vmm_spinlock_t      lock;               /**< 保护寄存器、时序与调色板的自旋锁 */
    uint32_t            timing[4];          /**< LCDTiming0~LCDTiming3 时序寄存器 */
    uint32_t            cr;                 /**< LCDControl 控制寄存器 */
    uint32_t            upbase;             /**< 上层帧缓冲基址（客户机物理地址） */
    uint32_t            lpbase;             /**< 下层帧缓冲基址（客户机物理地址） */
    uint32_t            int_status;         /**< 原始中断状态位图（LCDRIS） */
    uint32_t            int_mask;           /**< 中断屏蔽位图（LCDIMSC） */
    uint32_t            cols;               /**< 当前水平像素列数 */
    uint32_t            rows;               /**< 当前垂直像素行数 */
    enum drawfn_bppmode bpp;                /**< 由 LCDControl 的 bpp 字段解出的位宽模式 */
    uint32_t            mux_ctrl;           /**< 复用器输入电平，决定 16 位模式采用 5551 还是 565 */
    uint32_t            palette8[256];      /**< 面向 8 位目标深度的换算调色板 */
    uint32_t            palette15[256];     /**< 面向 15 位目标深度的换算调色板 */
    uint32_t            palette16[256];     /**< 面向 16 位目标深度的换算调色板 */
    uint32_t            palette32[256];     /**< 面向 24/32 位目标深度的换算调色板 */
    uint32_t            raw_palette[128];   /**< 客户机写入的原始调色板，每项打包两个 RGB555 颜色 */
};

/**
 * @brief 判断控制器是否同时处于使能与上电状态
 * @param s PL110 状态指针
 * @return LCDControl 的使能位与电源位均置位时返回非 0，否则返回 0
 * @note 本函数不加锁，调用者必须已持有 s->lock。
 */
static int __pl110_enabled(struct pl110_state *s)
{
    return (s->cr & PL110_CR_EN) && (s->cr & PL110_CR_PWR);
}

/**
 * @brief 加锁判断控制器是否同时处于使能与上电状态
 * @param s PL110 状态指针
 * @return 使能位与电源位均置位时返回非 0，否则返回 0
 */
static int pl110_enabled(struct pl110_state *s)
{
    int ret;

    vmm_spin_lock(&s->lock);
    ret = __pl110_enabled(s);
    vmm_spin_unlock(&s->lock);

    return ret;
}

/**
 * @brief 虚拟显示 invalidate 回调，必要时清空图形表面
 * @param vdis 虚拟显示设备指针，其 private 为 PL110 状态
 * @details 只有控制器处于使能且上电状态时才清空表面，避免关闭状态下擦除已有内容。
 */
static void pl110_display_invalidate(struct vmm_virtual_display *vdis)
{
    struct pl110_state *s = vmm_virtual_display_private(vdis);

    if (pl110_enabled(s)) {
        vmm_virtual_display_surface_gfx_clear(vdis);
    }
}

/**
 * @brief 虚拟显示 pixeldata 回调，导出客户机帧缓冲的像素格式与宿主物理地址
 * @param vdis 虚拟显示设备指针，其 private 为 PL110 状态
 * @param pf 输出像素格式，成功时按 16 或 32 位深度初始化为默认布局
 * @param rows 输出指针，写入当前垂直行数 s->rows
 * @param cols 输出指针，写入当前水平列数 s->cols
 * @param pa 输出指针，写入上层帧缓冲基址 upbase 对应的宿主物理地址
 * @return 成功返回 VMM_OK；控制器未使能返回 VMM_ERR_NOTAVAIL；位宽模式不是 16/16-565/32
 *         或映射区域不是真实内存 RAM、映射长度不足返回 VMM_ERR_INVALID；
 *         物理地址映射失败时返回 vmm_guest_physical_map 的错误码
 * @note 只模拟上层（upper）显示层，索引色等小于 16 位的模式不支持。
 */
static int pl110_display_pixeldata(struct vmm_virtual_display *vdis, struct vmm_pixelformat *pf, uint32_t *rows, uint32_t *cols, physical_addr_t *pa)
{
    uint32_t            flags;
    physical_addr_t     gpa, hpa;
    physical_size_t     gsz, hsz;
    int                 rc, bits_per_pixel, bytes_per_pixel;
    struct pl110_state *s = vmm_virtual_display_private(vdis);

    if (!pl110_enabled(s)) {
        return VMM_ERR_NOTAVAIL;
    }

    switch (s->bpp) {
        case DRAWFN_BPP_16:
        case DRAWFN_BPP_16_565:
            bits_per_pixel  = 16;
            bytes_per_pixel = 2;
            break;

        case DRAWFN_BPP_32:
            bits_per_pixel  = 32;
            bytes_per_pixel = 4;
            break;

        default:
            return VMM_ERR_INVALID;
    };

    gpa = s->upbase;

    gsz = (s->cols * s->rows) * bytes_per_pixel;

    rc  = vmm_guest_physical_map(s->guest, gpa, gsz, &hpa, &hsz, &flags);

    if (rc) {
        return rc;
    }

    if (!(flags & VMM_REGION_REAL) || !(flags & VMM_REGION_MEMORY) || !(flags & VMM_REGION_IS_RAM)) {
        return VMM_ERR_INVALID;
    }

    if (hsz < gsz) {
        return VMM_ERR_INVALID;
    }

    vmm_pixelformat_init_default(pf, bits_per_pixel);
    *rows = s->rows;
    *cols = s->cols;
    *pa   = hpa;

    return VMM_OK;
}

/**
 * @brief 虚拟显示 update 回调，把客户机帧缓冲绘制到图形表面
 * @param vdis 虚拟显示设备指针，其 private 为 PL110 状态
 * @param sf 目标图形表面，其色深决定绘制函数表、目标像素宽度与所用的换算调色板
 * @details 按表面色深选择 8/15/16/24/32 位绘制函数表与对应换算调色板；在锁内从
 *          LCDControl 解析 BGR/RGB 分量顺序与字节序（BEBO 为大端字节加大端像素，
 *          BEPO 为大端字节加小端像素，否则为小端），非 PL111 的 16 位模式再依据
 *          mux_ctrl 归一化为 5551 或 565；随后把列数按位宽模式换算成源每行字节步长，
 *          目标步长为字节宽度乘以列数，最后调用 vmm_surface_update 拷贝并以
 *          vmm_virtual_display_surface_gfx_update 刷新发生变化的行区间。
 * @note 控制器未使能、表面色深为 0 或色深非法（打印错误信息）时不做绘制直接返回。
 */
static void pl110_display_update(struct vmm_virtual_display *vdis, struct vmm_surface *sf)
{
    uint32_t           *palette;
    drawfn             *fntable;
    physical_addr_t     gphys;
    enum drawfn_format  fmt;
    enum drawfn_order   order;
    enum drawfn_bppmode bppmode;
    int                 cols, rows, first, last;
    int                 dest_width, src_width;
    struct pl110_state *s = vmm_virtual_display_private(vdis);

    if (!pl110_enabled(s)) {
        return;
    }

    switch (vmm_surface_bits_per_pixel(sf)) {
        case 0:
            return;

        case 8:
            fntable    = drawfn_surface_fntable_8;
            dest_width = 1;
            palette    = s->palette8;
            break;

        case 15:
            fntable    = drawfn_surface_fntable_15;
            dest_width = 2;
            palette    = s->palette15;
            break;

        case 16:
            fntable    = drawfn_surface_fntable_16;
            dest_width = 2;
            palette    = s->palette16;
            break;

        case 24:
            fntable    = drawfn_surface_fntable_24;
            dest_width = 3;
            palette    = s->palette32;
            break;

        case 32:
            fntable    = drawfn_surface_fntable_32;
            dest_width = 4;
            palette    = s->palette32;
            break;

        default:
            vmm_printf("%s: Bad color depth\n", __func__);
            return;
    };

    vmm_spin_lock(&s->lock);

    if (s->cr & PL110_CR_BGR) {
        fmt = DRAWFN_FORMAT_BGR;
    } else {
        fmt = DRAWFN_FORMAT_RGB;
    }

    if (s->cr & PL110_CR_BEBO) {
        order = DRAWFN_ORDER_BBBP;
    } else if (s->cr & PL110_CR_BEPO) {
        order = DRAWFN_ORDER_BBLP;
    } else {
        order = DRAWFN_ORDER_LBLP;
    }

    bppmode = s->bpp;

    if ((s->version != PL111) && (bppmode == DRAWFN_BPP_16)) {
        /* The PL110's native 16 bit mode is 5551; however
         * most boards with a PL110 implement an external
         * mux which allows bits to be reshuffled to give
         * 565 format. The mux is typically controlled by
         * an external system register.
         * This is controlled by a GPIO input pin
         * so boards can wire it up to their register.
         *
         * The PL111 straightforwardly implements both
         * 5551 and 565 under control of the bpp field
         * in the LCDControl register.
         */
        switch (s->mux_ctrl) {
            case 3: /* 565 BGR */
                bppmode = DRAWFN_BPP_16_565;
                break;

            case 1: /* 5551 */
                break;

            case 0: /* 888; also if we have loaded vmstate from an old version */
            case 2: /* 565 RGB */
            default:
                /* treat as 565 but honour BGR bit */
                bppmode = DRAWFN_BPP_16_565;
                break;
        };
    }

    src_width = s->cols;

    switch (s->bpp) {
        case DRAWFN_BPP_1:
            src_width >>= 3;
            break;

        case DRAWFN_BPP_2:
            src_width >>= 2;
            break;

        case DRAWFN_BPP_4:
            src_width >>= 1;
            break;

        case DRAWFN_BPP_8:
            break;

        case DRAWFN_BPP_16:
        case DRAWFN_BPP_16_565:
        case DRAWFN_BPP_12:
            src_width <<= 1;
            break;

        case DRAWFN_BPP_32:
            src_width <<= 2;
            break;
        default:
            break;
    };

    dest_width *= s->cols;

    gphys = s->upbase;

    cols  = s->cols;

    rows  = s->rows;

    vmm_spin_unlock(&s->lock);

    first = 0;

    vmm_surface_update(
        sf, s->guest, gphys, cols, rows, src_width, dest_width, 0, fntable[DRAWFN_FNTABLE_INDEX(fmt, order, bppmode)], palette, &first, &last);

    if (first >= 0) {
        vmm_virtual_display_surface_gfx_update(vdis, 0, first, cols, last - first + 1);
    }
}

/**
 * @brief 处理经设备模拟框架送来的外部格式复用器输入
 * @param irq 触发的中断号（本实现未使用）
 * @param cpu 触发中断的 vcpu 编号（本实现未使用）
 * @param level 输入电平，直接作为 mux_ctrl 的取值用于选择 16 位像素格式
 * @param opaque 注册中断控制器时传入的 PL110 状态指针
 * @details 在锁保护下把 s->mux_ctrl 更新为当前电平，供绘制时判断 16 位模式按
 *          5551 还是 565 解释。
 */
static void pl110_mux_in_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    struct pl110_state *s = opaque;

    vmm_spin_lock(&s->lock);

    s->mux_ctrl = level;

    vmm_spin_unlock(&s->lock);
}

/**
 * @brief 由原始调色板项刷新指定色深的换算调色板
 * @param s PL110 状态指针
 * @param bpp 目标色深，取 8、15、16、24 或 32；其余值不更新任何表
 * @param n 原始调色板索引，每项打包两个颜色，故更新 palette[2n] 与 palette[2n+1]
 * @details 依次取出 3 段 5 位并左移 3 位扩展为 8 位 R、G、B 分量，每段之后分别右移
 *          5、5、6 位（多移的 1 位即强度 I 位，被忽略），从而把一个 32 位原始项中的
 *          两个 RGB555 颜色写入对应的 paletteX 表。
 * @note 本函数不加锁，调用者必须已持有 s->lock。
 */
static void __pl110_palette_update(struct pl110_state *s, int bpp, int n)
{
    int      i;
    uint32_t raw;
    uint32_t r, g, b;

    raw = s->raw_palette[n];
    n <<= 1;

    for (i = 0; i < 2; i++) {
        r = (raw & 0x1f) << 3;
        raw >>= 5;
        g = (raw & 0x1f) << 3;
        raw >>= 5;
        b = (raw & 0x1f) << 3;
        /* The I bit is ignored.  */
        raw >>= 6;

        switch (bpp) {
            case 8:
                s->palette8[n] = rgb_to_pixel8(r, g, b);
                break;

            case 15:
                s->palette15[n] = rgb_to_pixel15(r, g, b);
                break;

            case 16:
                s->palette16[n] = rgb_to_pixel16(r, g, b);
                break;

            case 24:
            case 32:
                s->palette32[n] = rgb_to_pixel32(r, g, b);
                break;
            default:
                break;
        };

        n++;
    }
}

/**
 * @brief 更新显示分辨率，必要时请求重设虚拟显示表面大小
 * @param s PL110 状态指针
 * @param width 新的水平像素列数
 * @param height 新的垂直像素行数
 * @details 在锁内更新 cols/rows；仅当行列数确实发生变化且控制器处于使能上电状态时，
 *          才在释放锁之后调用 vmm_virtual_display_surface_gfx_resize。
 */
static void pl110_resize(struct pl110_state *s, int width, int height)
{
    bool do_gfx_resize = FALSE;

    vmm_spin_lock(&s->lock);

    if (width != s->cols || height != s->rows) {
        if (__pl110_enabled(s)) {
            do_gfx_resize = TRUE;
        }
    }

    s->cols = width;
    s->rows = height;

    vmm_spin_unlock(&s->lock);

    if (do_gfx_resize) {
        vmm_virtual_display_surface_gfx_resize(s->vdis, width, height);
    }
}

/**
 * @brief 依据中断状态与屏蔽位刷新中断输出
 * @param s PL110 状态指针（空实现中未使用）
 * @details 目前为空实现（TODO）：中断状态、屏蔽与清除寄存器的读写可正常进行，
 *          但不会向客户机模拟输出任何中断。
 */
static void pl110_update(struct pl110_state *s)
{
    /* TODO: Implement interrupts.  */
}

/**
 * @brief 读取 PL110 寄存器
 * @param s PL110 状态指针
 * @param offset 设备内寄存器偏移：0x00~0x0C 为 LCDTiming0~3，0x10/0x14 为上/下层基址，
 *               0x18/0x1C 为 LCDIMSC 与 LCDControl，0x20/0x24 为中断原始/屏蔽状态，
 *               0x2C/0x30 为上/下层当前基址，0x200~0x3FF 为调色板，0xFE0~0xFFF 为 ID 区
 * @param dst 输出指针，成功时写入 32 位寄存器值；未识别偏移时不被修改
 * @return 成功返回 VMM_OK；offset 未对应已实现寄存器时返回 VMM_ERR_FAIL
 * @details ID 区在加锁前直接返回（内容只读），调色板与其余寄存器均在锁保护下访问；
 *          0x2C UPCURR 直接返回 upbase，未实现垂直刷新时的滚动地址。
 * @note 非 PL110 版本（Versatile/PL111）下 0x18 返回 LCDControl、0x1C 返回 LCDIMSC，
 *       与 PL110 分支的取值互换。
 */
static int pl110_reg_read(struct pl110_state *s, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    if (offset >= 0xfe0 && offset < 0x1000) {
        *dst = s->id[(offset - 0xfe0) >> 2];
        return rc;
    }

    vmm_spin_lock(&s->lock);

    if (offset >= 0x200 && offset < 0x400) {
        *dst = s->raw_palette[(offset - 0x200) >> 2];
        vmm_spin_unlock(&s->lock);
        return rc;
    }

    switch (offset >> 2) {
        case 0: /* LCDTiming0 */
            *dst = s->timing[0];
            break;

        case 1: /* LCDTiming1 */
            *dst = s->timing[1];
            break;

        case 2: /* LCDTiming2 */
            *dst = s->timing[2];
            break;

        case 3: /* LCDTiming3 */
            *dst = s->timing[3];
            break;

        case 4: /* LCDUPBASE */
            *dst = s->upbase;
            break;

        case 5: /* LCDLPBASE */
            *dst = s->lpbase;
            break;

        case 6: /* LCDIMSC */
            if (s->version != PL110) {
                *dst = s->cr;
            } else {
                *dst = s->int_mask;
            }

            break;

        case 7: /* LCDControl */
            if (s->version != PL110) {
                *dst = s->int_mask;
            } else {
                *dst = s->cr;
            }

            break;

        case 8: /* LCDRIS */
            *dst = s->int_status;
            break;

        case 9: /* LCDMIS */
            *dst = s->int_status & s->int_mask;
            break;

        case 11: /* LCDUPCURR */
            /* TODO: Implement vertical refresh.  */
            *dst = s->upbase;
            break;

        case 12: /* LCDLPCURR */
            *dst = s->lpbase;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief 写入 PL110 寄存器
 * @param s PL110 状态指针
 * @param offset 设备内寄存器偏移，含义同 pl110_reg_read
 * @param src_mask 旧值保留掩码，置 1 的位保留寄存器原值（用于小于 32 位的写入）
 * @param src 待写入的值，仅取 src_mask 为 0 的那些位
 * @return 成功返回 VMM_OK；offset 未对应已实现寄存器时返回 VMM_ERR_FAIL
 * @details 0x200~0x3FF 更新原始调色板并同步刷新 8/15/16/32 位换算调色板；
 *          LCDTiming0 按 ((timing0 & 0xFC) + 4) * 4 推算新的水平宽度、LCDTiming1 按
 *          (timing1 & 0x3FF) + 1 推算新的垂直行数，两者均触发重设尺寸；LCDControl
 *          更新控制位并重新解析位 3:1 的 bpp 字段，随后以当前宽高请求重设尺寸；
 *          LCDICR（0x28）按写入为 1 的位清除中断状态并触发中断更新。
 * @note 偏移 0x18 与 0x1C 随版本角色互换：非 PL110 版本把 0x18 视作 LCDControl、
 *       0x1C 视作 LCDIMSC，PL110 版本相反。释放锁后总会清空图形表面，即使本次
 *       写入的是未实现偏移。
 */
static int pl110_reg_write(struct pl110_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    uint32_t val, n;
    bool     resize = FALSE, update = FALSE;
    int      resize_w, resize_h, rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    if (offset >= 0x200 && offset < 0x400) {
        /* Palette.  */
        n                                     = (offset - 0x200) >> 2;
        val                                   = s->raw_palette[(offset - 0x200) >> 2];
        val                                   = (val & src_mask) | (src & ~src_mask);
        s->raw_palette[(offset - 0x200) >> 2] = val;
        __pl110_palette_update(s, 8, n);
        __pl110_palette_update(s, 15, n);
        __pl110_palette_update(s, 16, n);
        __pl110_palette_update(s, 32, n);
        goto done;
    }

    switch (offset >> 2) {
        case 0: /* LCDTiming0 */
            s->timing[0] = (s->timing[0] & src_mask) | (src & ~src_mask);
            n            = ((s->timing[0] & 0xfc) + 4) * 4;
            resize       = TRUE;
            resize_w     = n;
            resize_h     = s->rows;
            break;

        case 1: /* LCDTiming1 */
            s->timing[1] = (s->timing[1] & src_mask) | (src & ~src_mask);
            n            = (s->timing[1] & 0x3ff) + 1;
            resize       = TRUE;
            resize_w     = s->cols;
            resize_h     = n;
            break;

        case 2: /* LCDTiming2 */
            s->timing[2] = (s->timing[2] & src_mask) | (src & ~src_mask);
            break;

        case 3: /* LCDTiming3 */
            s->timing[3] = (s->timing[3] & src_mask) | (src & ~src_mask);
            break;

        case 4: /* LCDUPBASE */
            s->upbase = (s->upbase & src_mask) | (src & ~src_mask);
            break;

        case 5: /* LCDLPBASE */
            s->lpbase = (s->lpbase & src_mask) | (src & ~src_mask);
            break;

        case 6: /* LCDIMSC */
            if (s->version != PL110) {
                goto control;
            }

        imsc:
            s->int_mask = (s->int_mask & src_mask) | (src & ~src_mask);
            update      = TRUE;
            break;

        case 7: /* LCDControl */
            if (s->version != PL110) {
                goto imsc;
            }

        control:
            s->cr    = (s->cr & src_mask) | (src & ~src_mask);
            s->bpp   = (s->cr >> 1) & 7;
            resize   = TRUE;
            resize_w = s->cols;
            resize_h = s->rows;
            break;

        case 10: /* LCDICR */
            s->int_status &= ~(src & ~src_mask);
            update = TRUE;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

done:
    vmm_spin_unlock(&s->lock);

    if (update) {
        pl110_update(s);
    }

    if (resize) {
        pl110_resize(s, resize_w, resize_h);
    }

    /* For simplicity clear the surface whenever
     * a control register is written to.
     */
    pl110_display_invalidate(s->vdis);

    return rc;
}

/**
 * @brief 设备模拟器 8 位读回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param dst 输出指针，成功时写入读值的低 8 位
 * @return 底层 pl110_reg_read 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl110_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 16 位读回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param dst 输出指针，成功时写入读值的低 16 位
 * @return 底层 pl110_reg_read 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl110_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 32 位读回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param dst 输出指针，直接交给底层写入完整的 32 位读值
 * @return 底层 pl110_reg_read 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl110_reg_read(edev->private, offset, dst);
}

/**
 * @brief 设备模拟器 8 位写回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param src 待写入的 8 位值，只替换目标寄存器的最低字节
 * @return 底层 pl110_reg_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl110_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 设备模拟器 16 位写回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param src 待写入的 16 位值，只替换目标寄存器的低半字
 * @return 底层 pl110_reg_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl110_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 设备模拟器 32 位写回调
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @param offset 设备基址内的寄存器偏移
 * @param src 待写入的 32 位值，完整覆盖目标寄存器
 * @return 底层 pl110_reg_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int pl110_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl110_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 设备模拟器复位回调，清空控制位、复用器与调色板并擦除表面
 * @param edev 模拟设备实例指针，其 private 为 PL110 状态
 * @return 恒返回 VMM_OK
 * @details 复位只把 LCDControl 与 mux_ctrl 清零并重建全部调色板，时序寄存器、
 *          帧缓冲基址与中断状态保持不变。
 */
static int pl110_emulator_reset(vmm_emulate_device_t *edev)
{
    struct pl110_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->cr       = 0;
    s->mux_ctrl = 0;
    memset(s->raw_palette, 0, sizeof(s->raw_palette));
    memset(s->palette8, 0, sizeof(s->palette8));
    memset(s->palette15, 0, sizeof(s->palette15));
    memset(s->palette16, 0, sizeof(s->palette16));
    memset(s->palette32, 0, sizeof(s->palette32));

    vmm_spin_unlock(&s->lock);

    vmm_virtual_display_surface_gfx_clear(s->vdis);

    return VMM_OK;
}

/** @brief PL110 提供给虚拟显示设备的操作表（失效清空、像素导出与表面刷新） */
static struct vmm_virtual_display_ops pl110_ops = {
    .invalidate    = pl110_display_invalidate,
    .gfx_pixeldata = pl110_display_pixeldata,
    .gfx_update    = pl110_display_update,
};

/** @brief PL110 外部 16 位格式复用器的输入中断控制器，用于接收 mux_in 电平 */
static struct vmm_device_emulation_irqchip pl110_mux_in_irqchip = {
    .name   = "PL110_MUX_IN",
    .handle = pl110_mux_in_irq_handle,
};

/**
 * @brief 设备模拟器探测回调，分配 PL110 状态并创建虚拟显示设备
 * @param guest 客户机指针
 * @param edev 模拟设备实例指针，成功时其 private 指向新分配的状态
 * @param eid 匹配到的设备树节点 ID，其 data 指向 9 个 uint32_t：前 8 个为 ID 字节，
 *            第 9 个为控制器版本（enum pl110_version）
 * @return 成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；显示设备名称超出缓冲区返回
 *         VMM_ERR_OVERFLOW；设备树缺少 interrupts 属性时返回对应的读取错误码
 * @details 显示设备名称由客户机名、'/' 与设备树节点名拼接而成；mux_in 属性存在时
 *          额外注册输入中断控制器，缺失时置为 UINT_MAX 表示不注册。
 * @note 探测过程不初始化时序、基址与宽高寄存器，其初值来自 vmm_zalloc 的清零结果；
 *       创建显示设备失败时状态内存被释放，但此前已读取的中断号无需回滚。
 */
static int pl110_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    char                name[64];
    struct pl110_state *s;

    s = vmm_zalloc(sizeof(struct pl110_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto pl110_emulator_probe_fail;
    }

    s->guest   = guest;
    s->id[0]   = ((uint32_t *)eid->data)[0];
    s->id[1]   = ((uint32_t *)eid->data)[1];
    s->id[2]   = ((uint32_t *)eid->data)[2];
    s->id[3]   = ((uint32_t *)eid->data)[3];
    s->id[4]   = ((uint32_t *)eid->data)[4];
    s->id[5]   = ((uint32_t *)eid->data)[5];
    s->id[6]   = ((uint32_t *)eid->data)[6];
    s->id[7]   = ((uint32_t *)eid->data)[7];
    s->version = ((uint32_t *)eid->data)[8];

    rc         = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        goto pl110_emulator_probe_freestate_fail;
    }

    if (vmm_device_tree_read_u32(edev->node, "mux_in", &s->mux_in)) {
        s->mux_in = UINT_MAX;
    }

    INIT_SPIN_LOCK(&s->lock);

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto pl110_emulator_probe_freestate_fail;
    }

    s->vdis = vmm_virtual_display_create(name, &pl110_ops, s);

    if (!s->vdis) {
        rc = VMM_ERR_NOMEM;
        goto pl110_emulator_probe_freestate_fail;
    }

    if (s->mux_in != UINT_MAX) {
        vmm_device_emulate_register_irqchip(guest, s->mux_in, &pl110_mux_in_irqchip, s);
    }

    edev->private = s;

    return VMM_OK;

pl110_emulator_probe_freestate_fail:
    vmm_free(s);
pl110_emulator_probe_fail:
    return rc;
}

/**
 * @brief 设备模拟器移除回调，注销复用器中断、销毁显示设备并释放状态
 * @param edev 模拟设备实例指针
 * @return 成功返回 VMM_OK；edev->private 为空时返回 VMM_ERR_FAIL
 */
static int pl110_emulator_remove(vmm_emulate_device_t *edev)
{
    int                 rc = VMM_OK;
    struct pl110_state *s  = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    if (s->mux_in != UINT_MAX) {
        vmm_device_emulate_unregister_irqchip(s->guest, s->mux_in, &pl110_mux_in_irqchip, s);
    }

    vmm_virtual_display_destroy(s->vdis);
    vmm_free(s);

    return rc;
}

/**
 * @brief 标准 PL110 的 ID 与版本配置
 * @details 前 8 项为 Timer/PrimeCell ID 字节，第 9 项为控制器版本。
 */
static uint32_t pl110_config[] = {
    /* id0 */ 0x10,
    /* id1 */ 0x11,
    /* id2 */ 0x04,
    /* id3 */ 0x00,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0xb1,
    /* ver */ PL110,
};

/**
 * @brief Versatile/PB 板载 PL110 变体的 ID 与版本配置
 * @details 前 8 项为 Timer/PrimeCell ID 字节，第 9 项为控制器版本。
 * @note ARM 文档（DDI0224C）称 Versatile 板上的 CLCD 使用另一组 ID
 *       （0x93、0x10、0x04、0x00……），但实际硬件与标准 PL110 的 ID 相同，
 *       客户机（尤其是 Linux）也依赖这一点，故此处模拟硬件行为而非文档描述。
 */
static uint32_t pl110_versatile_config[] = {
    /* id0 */ 0x10,
    /* id1 */ 0x11,
    /* id2 */ 0x04,
    /* id3 */ 0x00,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0xb1,
    /* ver */ PL110_VERSATILE,
};

/**
 * @brief PL111 的 ID 与版本配置
 * @details 前 8 项为 Timer/PrimeCell ID 字节，第 9 项为控制器版本。
 */
static uint32_t pl111_config[] = {
    /* id0 */ 0x11,
    /* id1 */ 0x11,
    /* id2 */ 0x24,
    /* id3 */ 0x00,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0xb1,
    /* ver */ PL111,
};

static struct vmm_device_tree_nodeid pl110_emuid_table[] = {
    {
     .type       = "display",
     .compatible = "primecell,pl110",
     .data       = &pl110_config,
     },
    {
     .type       = "display",
     .compatible = "primecell,pl110,versatile",
     .data       = &pl110_versatile_config,
     },
    {
     .type       = "display",
     .compatible = "primecell,pl111",
     .data       = &pl111_config,
     },
    {/* end of list */},
};

static vmm_emulator_t pl110_emulator = {
    .name        = "pl110",
    .match_table = pl110_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl110_emulator_probe,
    .read8       = pl110_emulator_read8,
    .write8      = pl110_emulator_write8,
    .read16      = pl110_emulator_read16,
    .write16     = pl110_emulator_write16,
    .read32      = pl110_emulator_read32,
    .write32     = pl110_emulator_write32,
    .reset       = pl110_emulator_reset,
    .remove      = pl110_emulator_remove,
};

/**
 * @brief          模块入口：注册 PL110 LCD 控制器模拟器
 *
 * @details        由 VMM_DECLARE_MODULE 的 MODULE_INIT 引用。
 *
 * @return         返回 vmm_device_emulate_register_emulator 的执行结果
 */
static int __init pl110_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl110_emulator);
}

/**
 * @brief          模块退出：注销 PL110 LCD 控制器模拟器
 *
 * @details        将 pl110_emulator 从模拟设备_emulator 链表摘除，注销结果未向上传递；
 *                 由 VMM_DECLARE_MODULE 的 MODULE_EXIT 引用。
 */
static void __exit pl110_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl110_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
