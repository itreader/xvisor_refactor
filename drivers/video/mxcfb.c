/**
 * Copyright 2004-2013 Freescale Semiconductor, Inc. All Rights Reserved.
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
 * @file mxcfb.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief MXC SDC 帧缓冲驱动
 *
 * @ingroup Framebuffer
 */

/*!
 * @defgroup Framebuffer MXC SDC 与 ADC 帧缓冲驱动。
 */

/*!
 * 包含的头文件
 */
#include <vmm_completion.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_host_address_space.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#include <asm/mxcframe_buffer.h>
#include <linux/clk.h>
#include <linux/gfp.h>
#include <linux/jiffies.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <video/ipu-v3.h>
#include <video/ipu_pixfmt.h>

#include <imx-common.h>
#include <mxc_dispdrv.h>

#define MODULE_AUTHOR    "Jimmy Durand Wesolowski"
#define MODULE_LICENSE   "GPL"
#define MODULE_DESC      "MXC framebuffer driver"
#define MODULE_IPRIORITY (FB_CLASS_IPRIORITY + 1)
#define MODULE_INIT      mxcfb_init
#define MODULE_EXIT      mxcfb_exit

#define __user
#define copy_from_user   memcpy
#define copy_to_user     memcpy
#define get_user(X, PTR) (NULL == memcpy(&X, PTR, sizeof(*PTR)))
#define put_user(PTR, X) (NULL == memcpy(X, &PTR, sizeof(*X)))
#define console_lock()                                                                                                                               \
    do {                                                                                                                                             \
    } while (0)
#define console_unlock()                                                                                                                             \
    do {                                                                                                                                             \
    } while (0)

/**
 * @brief 分配 DMA 内存并把虚拟地址转换为物理地址
 *
 * @details 用 @c vmm_dma_zalloc 按 @p size 分配并清零，再通过宿主地址空间
 *          接口取物理地址写入 @p dma_handle；转换失败时把
 *          @p dma_handle 置 0，但仍返回虚拟地址。@p flags 与 @p attrs 未使用。
 *
 * @param[in] dev 设备（未使用）
 * @param[in] size 分配字节数
 * @param[out] dma_handle 返回物理地址，失败时置 0
 * @param[in] flags 分配标志（未使用）
 * @param[in] attrs 属性（未使用）
 *
 * @return 虚拟地址；内存不足返回 NULL
 */

static void *dma_alloc_attrs(
    vmm_device_t __unused *dev, virtual_size_t size, physical_addr_t *dma_handle, uint32_t __unused flags, uint32_t __unused *attrs)
{
    virtual_addr_t *vma = NULL;

    vma                 = vmm_dma_zalloc(size);

    if (VMM_OK != vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)vma, dma_handle)) {
        *dma_handle = 0;
    }

    return vma;
}

/**
 * @brief 释放由 @c dma_alloc_attrs 分配的 DMA 内存
 *
 * @details 仅把虚拟地址交给 @c vmm_dma_free，@p size、@p dma_handle 与
 *          @p attrs 均被忽略。
 *
 * @param[in] dev 设备（未使用）
 * @param[in] size 长度（未使用）
 * @param[in] cpu_addr 虚拟地址
 * @param[in] dma_handle 物理地址（未使用）
 * @param[in] attrs 属性（未使用）
 */

static void dma_free_attrs(
    vmm_device_t __unused *dev, virtual_size_t __unused size, void *cpu_addr, physical_addr_t __unused dma_handle, uint32_t __unused *attrs)
{
    vmm_dma_free(cpu_addr);
}

#define dma_alloc_coherent(d, s, h, f)     dma_alloc_attrs(d, s, h, f, NULL)
#define dma_alloc_writecombine(d, s, h, f) dma_alloc_attrs(d, s, h, f, NULL)
#define dma_free_coherent(d, s, c, h)      dma_free_attrs(d, s, c, h, NULL)
#define dma_free_writecombine(d, s, c, h)  dma_free_attrs(d, s, c, h, NULL)

/*
 * 驱动名称
 */
#define MXCFB_NAME                         "mxc_sdc_fb"

/* 显示端口数量 */
#define MXCFB_PORT_NUM                     2

/*!
 * MXC 专用帧缓冲信息结构。
 */
struct mxcframe_buffer_info {
    struct ipuv3_fb_platform_data *pdata;

    int           default_bpp;
    int           cur_blank;
    int           next_blank;
    ipu_channel_t ipu_ch;
    int           ipu_id;
    int           ipu_di;
    uint32_t      ipu_di_pix_fmt;
    bool          ipu_int_clock;
    bool          overlay;
    bool          alpha_chan_en;
    bool          late_init;
    bool          first_set_par;
    dma_addr_t    alpha_phy_addr0;
    dma_addr_t    alpha_phy_addr1;
    void         *alpha_virt_addr0;
    void         *alpha_virt_addr1;
    uint32_t      alpha_mem_len;
    uint32_t      ipu_ch_irq;
    uint32_t      ipu_ch_nf_irq;
    uint32_t      ipu_alp_ch_irq;
    uint32_t      cur_ipu_buf;
    uint32_t      cur_ipu_alpha_buf;

    uint32_t pseudo_palette[16];

    bool             mode_found;
    vmm_completion_t flip_complete;
    vmm_completion_t alpha_flip_complete;
    vmm_completion_t vsync_complete;

    void                     *ipu;
    struct frame_buffer_info *ovfbi;

    struct mxc_dispdrv_handle *dispdrv;

    struct frame_buffer_var_screeninfo cur_var;
};

struct mxcfb_pfmt {
    uint32_t                     fb_pix_fmt;
    int                          bpp;
    struct frame_buffer_bitfield red;
    struct frame_buffer_bitfield green;
    struct frame_buffer_bitfield blue;
    struct frame_buffer_bitfield transp;
};

static const struct mxcfb_pfmt mxcfb_pfmts[] = {
    /*     像素格式      位深    红          绿           蓝         透明 */
    {IPU_PIX_FMT_RGB565, 16, {11, 5, 0}, {5, 6, 0},  {0, 5, 0},  {0, 0, 0} },
    {IPU_PIX_FMT_RGB24,  24, {0, 8, 0},  {8, 8, 0},  {16, 8, 0}, {0, 0, 0} },
    {IPU_PIX_FMT_BGR24,  24, {16, 8, 0}, {8, 8, 0},  {0, 8, 0},  {0, 0, 0} },
    {IPU_PIX_FMT_RGB32,  32, {0, 8, 0},  {8, 8, 0},  {16, 8, 0}, {24, 8, 0}},
    {IPU_PIX_FMT_BGR32,  32, {16, 8, 0}, {8, 8, 0},  {0, 8, 0},  {24, 8, 0}},
    {IPU_PIX_FMT_ABGR32, 32, {24, 8, 0}, {16, 8, 0}, {8, 8, 0},  {0, 8, 0} },
};

struct mxcfb_alloc_list {
    list_head_t list;
    dma_addr_t  phy_addr;
    void       *cpu_addr;
    uint32_t    size;
};

enum {
    BOTH_ON,
    SRC_ON,
    TGT_ON,
    BOTH_OFF
};

static bool g_dp_in_use[2];
LIST_HEAD(fb_alloc_list);

/**
 * @brief 按位深选择默认（标准 RGB）像素格式
 *
 * @details 24 位对应 BGR24、32 位对应 BGR32、16 位对应 RGB565；其它位深
 *          返回 0 表示不支持。
 *
 * @param[in] bpp 每像素位数
 *
 * @return 对应的 IPU 像素格式，不支持时返回 0
 */
static uint32_t bpp_to_pixfmt(int bpp)
{
    uint32_t pixfmt = 0;

    switch (bpp) {
        case 24:
            pixfmt = IPU_PIX_FMT_BGR24;
            break;

        case 32:
            pixfmt = IPU_PIX_FMT_BGR32;
            break;

        case 16:
            pixfmt = IPU_PIX_FMT_RGB565;
            break;
        default:
            break;
    }

    return pixfmt;
}

/**
 * @brief 比较两个颜色位域描述是否完全相同
 *
 * @details 按结构体整体做 @c memcmp，因此长度、偏移与 msb_right 均参与比较。
 *
 * @param[in] f1 位域 1（按值传递）
 * @param[in] f2 位域 2（按值传递）
 *
 * @return 非 0 表示相同，0 表示不同
 */

static inline int bitfield_is_equal(struct frame_buffer_bitfield f1, struct frame_buffer_bitfield f2)
{
    return !memcmp(&f1, &f2, sizeof(f1));
}

/**
 * @brief 由 IPU 像素格式查表填写显示变量的位域与位深
 *
 * @details 在 @c mxcfb_pfmts 中查找 @p pixfmt，命中则一次写入红/绿/蓝/透明
 *          四个位域与 @c bits_per_pixel。
 *
 * @param[in] pixfmt IPU 像素格式
 * @param[out] var 待填写的显示变量
 *
 * @return 0 表示找到；-1 表示格式不在表中
 */

static int pixfmt_to_var(uint32_t pixfmt, struct frame_buffer_var_screeninfo *var)
{
    int i, ret = -1;

    for (i = 0; i < ARRAY_SIZE(mxcfb_pfmts); i++) {
        if (pixfmt == mxcfb_pfmts[i].fb_pix_fmt) {
            var->red            = mxcfb_pfmts[i].red;
            var->green          = mxcfb_pfmts[i].green;
            var->blue           = mxcfb_pfmts[i].blue;
            var->transp         = mxcfb_pfmts[i].transp;
            var->bits_per_pixel = mxcfb_pfmts[i].bpp;
            ret                 = 0;
            break;
        }
    }

    return ret;
}

/**
 * @brief 由位深先选像素格式再填写显示变量
 *
 * @details 组合 @c bpp_to_pixfmt 与 @c pixfmt_to_var，用于位域未知时按
 *          位深回退到默认格式。
 *
 * @param[in] bpp 每像素位数
 * @param[out] var 待填写的显示变量
 *
 * @return 0 表示成功；-1 表示位深不受支持
 */

static int bpp_to_var(int bpp, struct frame_buffer_var_screeninfo *var)
{
    uint32_t pixfmt = 0;

    pixfmt          = bpp_to_pixfmt(bpp);

    if (pixfmt) {
        return pixfmt_to_var(pixfmt, var);
    } else {
        return -1;
    }
}

/**
 * @brief 检查显示变量的像素格式是否与支持表完全一致
 *
 * @details 同时比较四个颜色位域与位深，避免仅位域相同但位深不符的组合。
 *
 * @param[in] var 待检查的显示变量
 *
 * @return 0 表示匹配表中某项；-1 表示不匹配
 */

static int check_var_pixfmt(struct frame_buffer_var_screeninfo *var)
{
    int i, ret = -1;

    for (i = 0; i < ARRAY_SIZE(mxcfb_pfmts); i++) {
        if (bitfield_is_equal(var->red, mxcfb_pfmts[i].red) && bitfield_is_equal(var->green, mxcfb_pfmts[i].green) &&
            bitfield_is_equal(var->blue, mxcfb_pfmts[i].blue) && bitfield_is_equal(var->transp, mxcfb_pfmts[i].transp) &&
            var->bits_per_pixel == mxcfb_pfmts[i].bpp) {
            ret = 0;
            break;
        }
    }

    return ret;
}

/**
 * @brief 由帧缓冲变量推导 IPU 输入像素格式
 *
 * @details 变量 @c nonstd 非 0 时直接把它当作像素格式返回（用于 YUV 等
 *          非标准格式）；否则只按颜色位域在表中匹配（不比较位深），
 *          未命中时打印错误并返回 0。
 *
 * @param[in] fbi 帧缓冲设备
 *
 * @return IPU 像素格式；无法识别时返回 0
 */

static uint32_t fbi_to_pixfmt(struct frame_buffer_info *fbi)
{
    int      i;
    uint32_t pixfmt = 0;

    if (fbi->var.nonstd) {
        return fbi->var.nonstd;
    }

    for (i = 0; i < ARRAY_SIZE(mxcfb_pfmts); i++) {
        if (bitfield_is_equal(fbi->var.red, mxcfb_pfmts[i].red) && bitfield_is_equal(fbi->var.green, mxcfb_pfmts[i].green) &&
            bitfield_is_equal(fbi->var.blue, mxcfb_pfmts[i].blue) && bitfield_is_equal(fbi->var.transp, mxcfb_pfmts[i].transp)) {
            pixfmt = mxcfb_pfmts[i].fb_pix_fmt;
            break;
        }
    }

    if (pixfmt == 0) {
        dev_err(&fbi->dev, "cannot get pixel format\n");
    }

    return pixfmt;
}

/**
 * @brief 按 IPU 通道与 IPU 编号查找已注册的帧缓冲
 *
 * @details 遍历当前全部帧缓冲，通过私有区比较 @c ipu_ch 与 @c ipu_id，
 *          用于定位同一 IPU 上的背景层/覆盖层配对设备。
 *
 * @param[in] ipu_ch IPU 通道
 * @param[in] ipu_id IPU 编号
 *
 * @return 命中的帧缓冲；未找到返回 NULL
 */

static struct frame_buffer_info *found_registered_fb(ipu_channel_t ipu_ch, int ipu_id)
{
    int                          i;
    struct mxcframe_buffer_info *mxc_fbi = NULL;
    struct frame_buffer_info    *dev_fbi = NULL;
    struct frame_buffer_info    *fbi     = NULL;

    for (i = 0; i < fb_count(); i++) {
        dev_fbi = fb_get(i);
        mxc_fbi = (struct mxcframe_buffer_info *)dev_fbi->par;

        if ((mxc_fbi->ipu_ch == ipu_ch) && (mxc_fbi->ipu_id == ipu_id)) {
            fbi = dev_fbi;
            break;
        }
    }

    return fbi;
}

static vmm_irq_return_t mxcfb_irq_handler(int irq, void *dev_id);
static vmm_irq_return_t mxcfb_nf_irq_handler(int irq, void *dev_id);
static int              mxcfb_blank(int blank, struct frame_buffer_info *info);
static int              mxcfb_map_video_memory(struct frame_buffer_info *fbi);
static int              mxcfb_unmap_video_memory(struct frame_buffer_info *fbi);

/**
 * @brief 依据显示变量填写固定屏幕信息
 *
 * @details 行跨度取 @c xres_virtual * bpp / 8；类型固定为打包像素、无硬件
 *          加速、真彩色视觉；x/y 平移与 y 回绕步长均置 1。
 *
 * @param[in] info 帧缓冲设备，@c var 需已有效
 *
 * @return 恒为 0
 */
static int mxcfb_set_fix(struct frame_buffer_info *info)
{
    struct frame_buffer_fix_screeninfo *fix = &info->fix;
    struct frame_buffer_var_screeninfo *var = &info->var;

    fix->line_length                        = var->xres_virtual * var->bits_per_pixel / 8;

    fix->type                               = FB_TYPE_PACKED_PIXELS;
    fix->accel                              = FB_ACCEL_NONE;
    fix->visual                             = FB_VISUAL_TRUECOLOR;
    fix->xpanstep                           = 1;
    fix->ywrapstep                          = 1;
    fix->ypanstep                           = 1;

    return 0;
}

/**
 * @brief 初始化 IPU 显示通道的静态参数
 *
 * @details 清零参数结构后按通道类型填两种变体：@c MEM_DC_SYNC 使用
 *          @c mem_dc_sync 分支，其它（DP 背景层）使用 @c mem_dp_bg_sync 分支；
 *          两者都写入 DI 号、隔行标志（来自 @c FB_VMODE_INTERLACED）、
 *          DI 输出格式与帧缓冲输入格式，DP 分支还带上按像素 alpha 使能位。
 *          随后调用 @c ipu_init_channel（返回值被忽略）。
 *
 * @param[in] fbi 帧缓冲设备
 *
 * @return 恒为 0
 */

static int _setup_disp_channel1(struct frame_buffer_info *fbi)
{
    ipu_channel_params_t         params;
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

    memset(&params, 0, sizeof(params));

    if (mxc_fbi->ipu_ch == MEM_DC_SYNC) {
        params.mem_dc_sync.di = mxc_fbi->ipu_di;

        if (fbi->var.vmode & FB_VMODE_INTERLACED) {
            params.mem_dc_sync.interlaced = true;
        }

        params.mem_dc_sync.out_pixel_fmt = mxc_fbi->ipu_di_pix_fmt;
        params.mem_dc_sync.in_pixel_fmt  = fbi_to_pixfmt(fbi);
    } else {
        params.mem_dp_bg_sync.di = mxc_fbi->ipu_di;

        if (fbi->var.vmode & FB_VMODE_INTERLACED) {
            params.mem_dp_bg_sync.interlaced = true;
        }

        params.mem_dp_bg_sync.out_pixel_fmt = mxc_fbi->ipu_di_pix_fmt;
        params.mem_dp_bg_sync.in_pixel_fmt  = fbi_to_pixfmt(fbi);

        if (mxc_fbi->alpha_chan_en) {
            params.mem_dp_bg_sync.alpha_chan_en = true;
        }
    }

    ipu_init_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch, &params);

    return 0;
}

/**
 * @brief 初始化 IPU 通道缓冲区、双缓冲地址与 UV 偏移
 *
 * @details 平面 YUV 格式以 @c xres_virtual 作为行跨度，其余格式使用
 *          @c fix.line_length。未启用 Y 回绕时按 yres 为一屏计算屏幕内偏移
 *          与帧缓冲基址增量；启用 @c FB_VMODE_YWRAP 时偏移即 yoffset、
 *          高度取 @c yres_virtual。基址再加上偏移乘跨度与 x 偏移。
 *          随后把当前缓冲区置 2，重置并立即完成 flip 完成量（首次 pan 不
 *          等 vsync）；alpha 通道使能时同样处理 alpha 缓冲并置 1。
 *          最后调用 @c ipu_init_channel_buffer 设置输入缓冲（按
 *          @c FB_ACCEL_DOUBLE_FLAG 决定是否给出第二缓冲地址）、更新 UV
 *          偏移，并在 alpha 使能时初始化 alpha 输入缓冲。
 *
 * @param[in] fbi 帧缓冲设备
 *
 * @return 0 表示成功；否则为 @c ipu_init_channel_buffer 的错误码
 *
 * @note 属代码现状，本批仅登记不改：非回绕分支的基址增量固定使用
 *       @c fix.line_length，而跨度对 YUV 使用了 @c xres_virtual，两者
 *       多屏切换时可能不一致。
 */

static int _setup_disp_channel2(struct frame_buffer_info *fbi)
{
    int                          retval  = 0;
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;
    int                          fb_stride;
    uint64_t                     base;
    uint32_t                     fr_xoff, fr_yoff, fr_w, fr_h;

    switch (fbi_to_pixfmt(fbi)) {
        case IPU_PIX_FMT_YUV420P2:
        case IPU_PIX_FMT_YVU420P:
        case IPU_PIX_FMT_NV12:
        case IPU_PIX_FMT_YUV422P:
        case IPU_PIX_FMT_YVU422P:
        case IPU_PIX_FMT_YUV420P:
        case IPU_PIX_FMT_YUV444P:
            fb_stride = fbi->var.xres_virtual;
            break;

        default:
            fb_stride = fbi->fix.line_length;
    }

    base    = fbi->fix.smem_start;
    fr_xoff = fbi->var.xoffset;
    fr_w    = fbi->var.xres_virtual;

    if (!(fbi->var.vmode & FB_VMODE_YWRAP)) {
        dev_dbg(&fbi->dev, "Y wrap disabled\n");
        fr_yoff = udiv32(fbi->var.yoffset, fbi->var.yres);
        fr_h    = fbi->var.yres;
        base += fbi->fix.line_length * fbi->var.yres * udiv32(fbi->var.yoffset, fbi->var.yres);
    } else {
        dev_dbg(&fbi->dev, "Y wrap enabled\n");
        fr_yoff = fbi->var.yoffset;
        fr_h    = fbi->var.yres_virtual;
    }

    base += fr_yoff * fb_stride + fr_xoff;

    mxc_fbi->cur_ipu_buf = 2;
    /*
     * FIXME: 这里可能应当先 INIT_COMPLETION 再
     * REINIT_COMPLETION
     */
    INIT_COMPLETION(&mxc_fbi->flip_complete);
    /*
     * 帧缓冲初始化后的第一次 pan display 无需等待 vsync：
     * IPU 会自动切换到新选择的缓冲，因此这里对
     * mxc_fbi->flip_complete 与
     * mxc_fbi->alpha_flip_complete 都调用 complete()。
     */
    vmm_completion_complete(&mxc_fbi->flip_complete);

    if (mxc_fbi->alpha_chan_en) {
        mxc_fbi->cur_ipu_alpha_buf = 1;
        /*
         * FIXME: 这里可能应当先 INIT_COMPLETION 再
         * REINIT_COMPLETION
         */
        INIT_COMPLETION(&mxc_fbi->alpha_flip_complete);
        vmm_completion_complete(&mxc_fbi->alpha_flip_complete);
    }

    retval = ipu_init_channel_buffer(
        mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, fbi_to_pixfmt(fbi), fbi->var.xres, fbi->var.yres, fb_stride, fbi->var.rotate, base, base,
        fbi->var.accel_flags & FB_ACCEL_DOUBLE_FLAG ? 0 : base, 0, 0);

    if (retval) {
        dev_err(&fbi->dev, "ipu_init_channel_buffer error %d\n", retval);
        return retval;
    }

    /* 更新 u/v 偏移 */
    ipu_update_channel_offset(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, fbi_to_pixfmt(fbi), fr_w, fr_h, fr_w, 0, 0, fr_yoff, fr_xoff);

    if (mxc_fbi->alpha_chan_en) {
        retval = ipu_init_channel_buffer(
            mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_ALPHA_IN_BUFFER, IPU_PIX_FMT_GENERIC, fbi->var.xres, fbi->var.yres, fbi->var.xres, fbi->var.rotate,
            mxc_fbi->alpha_phy_addr1, mxc_fbi->alpha_phy_addr0, 0, 0, 0);

        if (retval) {
            dev_err(&fbi->dev, "ipu_init_channel_buffer error %d\n", retval);
            return retval;
        }
    }

    return retval;
}

/**
 * @brief 判断当前变量是否需要重新配置硬件
 *
 * @details 同时带 @c FB_ACTIVATE_FORCE 与 @c FB_ACTIVATE_NOW 时直接返回真。
 *          否则先把缓存的 x/y 偏移同步为当前值（平移由 pan 接口负责，
 *          不应触发重配），再整体比较缓存的 var 与当前 var。
 *
 * @param[in] fbi 帧缓冲设备
 *
 * @return true 表示需要重新设置，false 表示无变化
 */

static bool mxcfb_need_to_set_par(struct frame_buffer_info *fbi)
{
    struct mxcframe_buffer_info *mxc_fbi = fbi->par;

    if ((fbi->var.activate & FB_ACTIVATE_FORCE) && (fbi->var.activate & FB_ACTIVATE_MASK) == FB_ACTIVATE_NOW) {
        return true;
    }

    /*
     * 忽略 xoffset 与 yoffset 的变化，
     * 因为它们由 pan display 处理。
     */
    mxc_fbi->cur_var.xoffset = fbi->var.xoffset;
    mxc_fbi->cur_var.yoffset = fbi->var.yoffset;

    return !!memcmp(&mxc_fbi->cur_var, &fbi->var, sizeof(struct frame_buffer_var_screeninfo));
}

/**
 * @brief 按当前 var 重新配置 IPU 通道、面板时序与显存
 *
 * @details 流程：若存在开启中的覆盖层则记录其窗口位置并关闭其通道；随后
 *          关闭本通道（清中断、禁中断、停通道、反初始化）；首次设置且为
 *          late init 时额外关闭 HSP 时钟；重算 fix；显存缺失或不足时重新
 *          分配；首次设置时按需清屏；alpha 通道使能时确保两块 alpha 缓冲
 *          足够大（不足则先释放再分配）；若目标状态为消隐则到此返回。
 *          接着调用显示驱动的 @c setup 钩子、初始化本通道与覆盖层通道，
 *          非覆盖层时按 var 组装同步极性等信号配置并调用
 *          @c ipu_init_sync_panel 设定像素时钟与全部时序、匹配 video mode、
 *          把窗口位置归零；然后设置通道缓冲，覆盖层恢复原窗口位置并同样
 *          设置缓冲；使能两个通道并调用显示驱动 @c enable。最终缓存 var。
 *
 * @param[in] fbi 帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_NOMEM 表示显存或 alpha 缓冲分配失败；
 *         @c VMM_ERR_INVALID 表示显示驱动 setup/enable 或面板初始化失败；
 *         其余为通道缓冲初始化错误码
 */
static int mxcfb_set_par(struct frame_buffer_info *fbi)
{
    int                          retval = 0;
    uint32_t                     mem_len, alpha_mem_len;
    ipu_di_signal_cfg_t          sig_cfg;
    struct mxcframe_buffer_info *mxc_fbi  = (struct mxcframe_buffer_info *)fbi->par;

    int16_t                      ov_pos_x = 0, ov_pos_y = 0;
    int                          ov_pos_ret   = 0;
    struct mxcframe_buffer_info *mxc_fbi_fg   = NULL;
    bool                         ovfbi_enable = false;

    if (mxc_fbi->ovfbi) {
        mxc_fbi_fg = (struct mxcframe_buffer_info *)mxc_fbi->ovfbi->par;
    }

    if (mxc_fbi->ovfbi && mxc_fbi_fg) {
        if (mxc_fbi_fg->next_blank == FB_BLANK_UNBLANK) {
            ovfbi_enable = true;
        }
    }

    if (!mxcfb_need_to_set_par(fbi)) {
        return 0;
    }

    dev_dbg(&fbi->dev, "Reconfiguring framebuffer\n");

    if (fbi->var.xres == 0 || fbi->var.yres == 0) {
        return 0;
    }

    if (ovfbi_enable) {
        ov_pos_ret = ipu_disp_get_window_pos(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, &ov_pos_x, &ov_pos_y);

        if (ov_pos_ret < 0) {
            dev_err(
                &fbi->dev,
                "Get overlay pos failed, "
                "dispdrv:%s.\n",
                mxc_fbi->dispdrv->drv->name);
        }

        ipu_clear_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_irq);
        ipu_disable_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_irq);
        ipu_clear_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_nf_irq);
        ipu_disable_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_nf_irq);
        ipu_disable_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, true);
        ipu_uninit_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
    }

    ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
    ipu_disable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
    ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
    ipu_disable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
    ipu_disable_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch, true);
    ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);

    /*
     * 若该时钟曾被 ipu 公共驱动额外使能，
     * 则在此关闭 IPU hsp 时钟。
     */
    if (mxc_fbi->first_set_par && mxc_fbi->late_init) {
        ipu_disable_hsp_clock(mxc_fbi->ipu);
    }

    mxcfb_set_fix(fbi);

    mem_len = fbi->var.yres_virtual * fbi->fix.line_length;

    if (!fbi->fix.smem_start || (mem_len > fbi->fix.smem_len)) {
        if (fbi->fix.smem_start) {
            mxcfb_unmap_video_memory(fbi);
        }

        if (mxcfb_map_video_memory(fbi) < 0) {
            return VMM_ERR_NOMEM;
        }
    }

    if (mxc_fbi->first_set_par) {
        /*
         * 清屏，避免 bootloader 与内核帧缓冲的像素格式不一致。
         */
        if (mxc_fbi->late_init) {
            memset((char *)fbi->screen_base, 0, fbi->fix.smem_len);
        }

        mxc_fbi->first_set_par = false;
    }

    if (mxc_fbi->alpha_chan_en) {
        alpha_mem_len = fbi->var.xres * fbi->var.yres;

        if ((!mxc_fbi->alpha_phy_addr0 && !mxc_fbi->alpha_phy_addr1) || (alpha_mem_len > mxc_fbi->alpha_mem_len)) {
            if (mxc_fbi->alpha_phy_addr0) {
                dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr0, mxc_fbi->alpha_phy_addr0);
            }

            if (mxc_fbi->alpha_phy_addr1) {
                dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr1, mxc_fbi->alpha_phy_addr1);
            }

            mxc_fbi->alpha_virt_addr0 = dma_alloc_coherent(&fbi->dev, alpha_mem_len, &mxc_fbi->alpha_phy_addr0, GFP_DMA | GFP_KERNEL);

            mxc_fbi->alpha_virt_addr1 = dma_alloc_coherent(&fbi->dev, alpha_mem_len, &mxc_fbi->alpha_phy_addr1, GFP_DMA | GFP_KERNEL);

            if (mxc_fbi->alpha_virt_addr0 == NULL || mxc_fbi->alpha_virt_addr1 == NULL) {
                dev_err(
                    &fbi->dev, "mxcfb: dma alloc for"
                               " alpha buffer failed.\n");

                if (mxc_fbi->alpha_virt_addr0) {
                    dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr0, mxc_fbi->alpha_phy_addr0);
                }

                if (mxc_fbi->alpha_virt_addr1) {
                    dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr1, mxc_fbi->alpha_phy_addr1);
                }

                return VMM_ERR_NOMEM;
            }

            mxc_fbi->alpha_mem_len = alpha_mem_len;
        }
    }

    if (mxc_fbi->next_blank != FB_BLANK_UNBLANK) {
        return retval;
    }

    if (mxc_fbi->dispdrv && mxc_fbi->dispdrv->drv->setup) {
        retval = mxc_fbi->dispdrv->drv->setup(mxc_fbi->dispdrv, fbi);

        if (retval < 0) {
            dev_err(&fbi->dev, "setup error, dispdrv:%s.\n", mxc_fbi->dispdrv->drv->name);
            return VMM_ERR_INVALID;
        }
    }

    _setup_disp_channel1(fbi);

    if (ovfbi_enable) {
        _setup_disp_channel1(mxc_fbi->ovfbi);
    }

    if (!mxc_fbi->overlay) {
        uint32_t out_pixel_fmt;

        memset(&sig_cfg, 0, sizeof(sig_cfg));

        if (fbi->var.vmode & FB_VMODE_INTERLACED) {
            sig_cfg.interlaced = true;
        }

        out_pixel_fmt = mxc_fbi->ipu_di_pix_fmt;

        if (fbi->var.vmode & FB_VMODE_ODD_FLD_FIRST) { /* PAL 制式 */
            sig_cfg.odd_field_first = true;
        }

        if (mxc_fbi->ipu_int_clock) {
            sig_cfg.int_clock = true;
        }

        if (fbi->var.sync & FB_SYNC_HOR_HIGH_ACT) {
            sig_cfg.Hsync_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_VERT_HIGH_ACT) {
            sig_cfg.Vsync_pol = true;
        }

        if (!(fbi->var.sync & FB_SYNC_CLK_LAT_FALL)) {
            sig_cfg.clock_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_DATA_INVERT) {
            sig_cfg.data_pol = true;
        }

        if (!(fbi->var.sync & FB_SYNC_OE_LOW_ACT)) {
            sig_cfg.enable_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_CLK_IDLE_EN) {
            sig_cfg.clkidle_en = true;
        }

        dev_dbg(&fbi->dev, "pixclock = %u Hz\n", (uint32_t)(PICOS2KHZ(fbi->var.pixclock) * 1000UL));

        if (ipu_init_sync_panel(
                mxc_fbi->ipu, mxc_fbi->ipu_di, (PICOS2KHZ(fbi->var.pixclock)) * 1000UL, fbi->var.xres, fbi->var.yres, out_pixel_fmt,
                fbi->var.left_margin, fbi->var.hsync_len, fbi->var.right_margin, fbi->var.upper_margin, fbi->var.vsync_len, fbi->var.lower_margin, 0,
                sig_cfg) != 0) {
            dev_err(&fbi->dev, "mxcfb: Error initializing panel.\n");
            return VMM_ERR_INVALID;
        }

        fbi->mode = (struct fb_videomode *)fb_match_mode(&fbi->var, &fbi->modelist);

        ipu_disp_set_window_pos(mxc_fbi->ipu, mxc_fbi->ipu_ch, 0, 0);
    }

    retval = _setup_disp_channel2(fbi);

    if (retval) {
        ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);
        return retval;
    }

    if (ovfbi_enable) {
        if (ov_pos_ret >= 0) {
            ipu_disp_set_window_pos(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, ov_pos_x, ov_pos_y);
        }

        retval = _setup_disp_channel2(mxc_fbi->ovfbi);

        if (retval) {
            ipu_uninit_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
            ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);
            return retval;
        }
    }

    ipu_enable_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);

    if (ovfbi_enable) {
        ipu_enable_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
    }

    if (mxc_fbi->dispdrv && mxc_fbi->dispdrv->drv->enable) {
        retval = mxc_fbi->dispdrv->drv->enable(mxc_fbi->dispdrv);

        if (retval < 0) {
            dev_err(&fbi->dev, "enable error, dispdrv:%s.\n", mxc_fbi->dispdrv->drv->name);
            return VMM_ERR_INVALID;
        }
    }

    mxc_fbi->cur_var = fbi->var;

    return retval;
}

/**
 * @brief 切换帧缓冲使用的显存并重新配置显示通道
 *
 * @details 先校验当前虚拟分辨率所需字节数不超过 @p len，超出返回
 *          @c -EINVAL。随后执行与 @c mxcfb_set_par 相同的关闭、alpha 缓冲
 *          重分配、显示驱动 setup、通道初始化、面板时序配置、通道缓冲
 *          设置与使能流程，区别在于显存直接采用调用者给出的
 *          @p start/@p len 而不重新分配，并且不检查当前是否处于消隐状态。
 *
 * @param[in] fbi 帧缓冲设备
 * @param[in] start 新显存物理起始地址
 * @param[in] len 新显存长度（字节）
 *
 * @return 0 表示成功；@c -EINVAL 表示显存不足；@c VMM_ERR_NOMEM 表示
 *         alpha 缓冲分配失败；其余为配置失败的错误码
 */

static int mxcfb_set_smem(struct frame_buffer_info *fbi, uint64_t start, uint32_t len)
{
    int                          retval = 0;
    uint32_t                     alpha_mem_len;
    ipu_di_signal_cfg_t          sig_cfg;
    struct mxcframe_buffer_info *mxc_fbi  = (struct mxcframe_buffer_info *)fbi->par;

    int16_t                      ov_pos_x = 0, ov_pos_y = 0;
    int                          ov_pos_ret   = 0;
    struct mxcframe_buffer_info *mxc_fbi_fg   = NULL;
    bool                         ovfbi_enable = false;

    if (fbi->var.xres_virtual * fbi->var.bits_per_pixel / 8 * fbi->var.yres_virtual > len) {
        return -EINVAL;
    }

    // clcdfb_disable(fb);
    if (mxc_fbi->ovfbi) {
        mxc_fbi_fg = (struct mxcframe_buffer_info *)mxc_fbi->ovfbi->par;
    }

    if (mxc_fbi->ovfbi && mxc_fbi_fg) {
        if (mxc_fbi_fg->next_blank == FB_BLANK_UNBLANK) {
            ovfbi_enable = true;
        }
    }

    if (ovfbi_enable) {
        ov_pos_ret = ipu_disp_get_window_pos(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, &ov_pos_x, &ov_pos_y);

        if (ov_pos_ret < 0) {
            dev_err(
                &fbi->dev,
                "Get overlay pos failed, "
                "dispdrv:%s.\n",
                mxc_fbi->dispdrv->drv->name);
        }

        ipu_clear_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_irq);
        ipu_disable_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_irq);
        ipu_clear_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_nf_irq);
        ipu_disable_irq(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch_nf_irq);
        ipu_disable_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, true);
        ipu_uninit_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
    }

    ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
    ipu_disable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
    ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
    ipu_disable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
    ipu_disable_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch, true);
    ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);

    /*
     * 若该时钟曾被 ipu 公共驱动额外使能，
     * 则在此关闭 IPU hsp 时钟。
     */
    if (mxc_fbi->first_set_par && mxc_fbi->late_init) {
        ipu_disable_hsp_clock(mxc_fbi->ipu);
    }

    fbi->fix.smem_start = start;
    fbi->fix.smem_len   = len;

    // clcdfb_set_start(fb);

    // clcdfb_enable(fb, fb->clcd_cntl);
    if (mxc_fbi->alpha_chan_en) {
        alpha_mem_len = fbi->var.xres * fbi->var.yres;

        if ((!mxc_fbi->alpha_phy_addr0 && !mxc_fbi->alpha_phy_addr1) || (alpha_mem_len > mxc_fbi->alpha_mem_len)) {
            if (mxc_fbi->alpha_phy_addr0) {
                dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr0, mxc_fbi->alpha_phy_addr0);
            }

            if (mxc_fbi->alpha_phy_addr1) {
                dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr1, mxc_fbi->alpha_phy_addr1);
            }

            mxc_fbi->alpha_virt_addr0 = dma_alloc_coherent(&fbi->dev, alpha_mem_len, &mxc_fbi->alpha_phy_addr0, GFP_DMA | GFP_KERNEL);

            mxc_fbi->alpha_virt_addr1 = dma_alloc_coherent(&fbi->dev, alpha_mem_len, &mxc_fbi->alpha_phy_addr1, GFP_DMA | GFP_KERNEL);

            if (mxc_fbi->alpha_virt_addr0 == NULL || mxc_fbi->alpha_virt_addr1 == NULL) {
                dev_err(
                    &fbi->dev, "mxcfb: dma alloc for"
                               " alpha buffer failed.\n");

                if (mxc_fbi->alpha_virt_addr0) {
                    dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr0, mxc_fbi->alpha_phy_addr0);
                }

                if (mxc_fbi->alpha_virt_addr1) {
                    dma_free_coherent(&fbi->dev, mxc_fbi->alpha_mem_len, mxc_fbi->alpha_virt_addr1, mxc_fbi->alpha_phy_addr1);
                }

                return VMM_ERR_NOMEM;
            }

            mxc_fbi->alpha_mem_len = alpha_mem_len;
        }
    }

    //  if (mxc_fbi->next_blank != FB_BLANK_UNBLANK)
    //      return retval;

    if (mxc_fbi->dispdrv && mxc_fbi->dispdrv->drv->setup) {
        retval = mxc_fbi->dispdrv->drv->setup(mxc_fbi->dispdrv, fbi);

        if (retval < 0) {
            dev_err(&fbi->dev, "setup error, dispdrv:%s.\n", mxc_fbi->dispdrv->drv->name);
            return VMM_ERR_INVALID;
        }
    }

    _setup_disp_channel1(fbi);

    if (ovfbi_enable) {
        _setup_disp_channel1(mxc_fbi->ovfbi);
    }

    if (!mxc_fbi->overlay) {
        uint32_t out_pixel_fmt;

        memset(&sig_cfg, 0, sizeof(sig_cfg));

        if (fbi->var.vmode & FB_VMODE_INTERLACED) {
            sig_cfg.interlaced = true;
        }

        out_pixel_fmt = mxc_fbi->ipu_di_pix_fmt;

        if (fbi->var.vmode & FB_VMODE_ODD_FLD_FIRST) { /* PAL 制式 */
            sig_cfg.odd_field_first = true;
        }

        if (mxc_fbi->ipu_int_clock) {
            sig_cfg.int_clock = true;
        }

        if (fbi->var.sync & FB_SYNC_HOR_HIGH_ACT) {
            sig_cfg.Hsync_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_VERT_HIGH_ACT) {
            sig_cfg.Vsync_pol = true;
        }

        if (!(fbi->var.sync & FB_SYNC_CLK_LAT_FALL)) {
            sig_cfg.clock_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_DATA_INVERT) {
            sig_cfg.data_pol = true;
        }

        if (!(fbi->var.sync & FB_SYNC_OE_LOW_ACT)) {
            sig_cfg.enable_pol = true;
        }

        if (fbi->var.sync & FB_SYNC_CLK_IDLE_EN) {
            sig_cfg.clkidle_en = true;
        }

        dev_dbg(&fbi->dev, "pixclock = %u Hz\n", (uint32_t)(PICOS2KHZ(fbi->var.pixclock) * 1000UL));

        if (ipu_init_sync_panel(
                mxc_fbi->ipu, mxc_fbi->ipu_di, (PICOS2KHZ(fbi->var.pixclock)) * 1000UL, fbi->var.xres, fbi->var.yres, out_pixel_fmt,
                fbi->var.left_margin, fbi->var.hsync_len, fbi->var.right_margin, fbi->var.upper_margin, fbi->var.vsync_len, fbi->var.lower_margin, 0,
                sig_cfg) != 0) {
            dev_err(&fbi->dev, "mxcfb: Error initializing panel.\n");
            return VMM_ERR_INVALID;
        }

        fbi->mode = (struct fb_videomode *)fb_match_mode(&fbi->var, &fbi->modelist);

        ipu_disp_set_window_pos(mxc_fbi->ipu, mxc_fbi->ipu_ch, 0, 0);
    }

    retval = _setup_disp_channel2(fbi);

    if (retval) {
        ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);
        return retval;
    }

    if (ovfbi_enable) {
        if (ov_pos_ret >= 0) {
            ipu_disp_set_window_pos(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch, ov_pos_x, ov_pos_y);
        }

        retval = _setup_disp_channel2(mxc_fbi->ovfbi);

        if (retval) {
            ipu_uninit_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
            ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);
            return retval;
        }
    }

    ipu_enable_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);

    if (ovfbi_enable) {
        ipu_enable_channel(mxc_fbi_fg->ipu, mxc_fbi_fg->ipu_ch);
    }

    if (mxc_fbi->dispdrv && mxc_fbi->dispdrv->drv->enable) {
        retval = mxc_fbi->dispdrv->drv->enable(mxc_fbi->dispdrv);

        if (retval < 0) {
            dev_err(&fbi->dev, "enable error, dispdrv:%s.\n", mxc_fbi->dispdrv->drv->name);
            return VMM_ERR_INVALID;
        }
    }

    mxc_fbi->cur_var = fbi->var;

    return retval;

    return 0;
}

/**
 * @brief 在两个帧缓冲之间交换 IPU 通道并重建硬件
 *
 * @details @p both_on 为真时先关闭并反初始化目标通道。随后交换双方的
 *           @c ipu_ch、EOF/NFACK 中断号与覆盖层指针，重建源设备的通道与
 *           缓冲，调用 @c ipu_swap_channel 完成硬件通道互换并反初始化旧
 *           通道；@p both_on 为真时再重建并重新使能目标通道。
 *
 * @param[in,out] fbi_from 源帧缓冲
 * @param[in,out] fbi_to 目标帧缓冲
 * @param[in] both_on 目标通道是否处于开启状态
 *
 * @return 0 表示成功；@c _setup_disp_channel2 的错误码，或 @p both_on 为
 *         假时 @c ipu_swap_channel 的错误码
 *
 * @note 属代码现状，本批仅登记不改：@p both_on 为真时
 *       @c ipu_swap_channel 的返回值会被随后的
 *       @c _setup_disp_channel2 覆盖，交换失败可能被忽略。属代码现状，
 *       本批仅登记不改。
 */
static int _swap_channels(struct frame_buffer_info *fbi_from, struct frame_buffer_info *fbi_to, bool both_on)
{
    int                          retval, tmp;
    ipu_channel_t                old_ch;
    struct frame_buffer_info    *ovfbi;
    struct mxcframe_buffer_info *mxc_fbi_from = (struct mxcframe_buffer_info *)fbi_from->par;
    struct mxcframe_buffer_info *mxc_fbi_to   = (struct mxcframe_buffer_info *)fbi_to->par;

    if (both_on) {
        ipu_disable_channel(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch, true);
        ipu_uninit_channel(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch);
    }

    /* 交换 mxc fbi 参数 */
    old_ch                      = mxc_fbi_from->ipu_ch;
    mxc_fbi_from->ipu_ch        = mxc_fbi_to->ipu_ch;
    mxc_fbi_to->ipu_ch          = old_ch;
    tmp                         = mxc_fbi_from->ipu_ch_irq;
    mxc_fbi_from->ipu_ch_irq    = mxc_fbi_to->ipu_ch_irq;
    mxc_fbi_to->ipu_ch_irq      = tmp;
    tmp                         = mxc_fbi_from->ipu_ch_nf_irq;
    mxc_fbi_from->ipu_ch_nf_irq = mxc_fbi_to->ipu_ch_nf_irq;
    mxc_fbi_to->ipu_ch_nf_irq   = tmp;
    ovfbi                       = mxc_fbi_from->ovfbi;
    mxc_fbi_from->ovfbi         = mxc_fbi_to->ovfbi;
    mxc_fbi_to->ovfbi           = ovfbi;

    _setup_disp_channel1(fbi_from);
    retval = _setup_disp_channel2(fbi_from);

    if (retval) {
        return retval;
    }

    /* 在 dp 与 dc 之间切换：关闭旧 idmac，启用新 idmac */
    retval = ipu_swap_channel(mxc_fbi_from->ipu, old_ch, mxc_fbi_from->ipu_ch);
    ipu_uninit_channel(mxc_fbi_from->ipu, old_ch);

    if (both_on) {
        _setup_disp_channel1(fbi_to);
        retval = _setup_disp_channel2(fbi_to);

        if (retval) {
            return retval;
        }

        ipu_enable_channel(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch);
    }

    return retval;
}

/**
 * @brief 在同一 IPU 的背景层与数据通道之间互换显示通道
 *
 * @details 按源通道确定对端：源为 @c MEM_BG_SYNC 时对端是
 *           @c MEM_DC_SYNC，否则对端是 @c MEM_BG_SYNC；再按 IPU 编号查找
 *           已注册的对端帧缓冲，找不到返回 -1。随后清中断并释放双方的
 *           EOF 与 NFACK 中断，并按双方 @c cur_blank 组合出四种模式：都
 *           开启时走 @c _swap_channels 的完整路径；仅源开启时只重建源；
 *           仅目标开启时以目标为源做单向交换；都关闭时只交换 @c ipu_ch
 *           与两个中断号、不碰硬件。最后重新注册并禁用双方的 EOF 与
 *           NFACK 中断。
 *
 * @param[in] fbi_from 发起交换的帧缓冲
 *
 * @return 0 表示成功；-1 表示找不到对端帧缓冲；@c VMM_ERR_BUSY 表示
 *         中断注册失败
 *
 * @note 属代码现状，本批仅登记不改：任一 @c ipu_request_irq 失败即返回，
 *       先前已注册的中断不会释放；且四种模式下 @c _swap_channels 的
 *       返回值均被丢弃。属代码现状，本批仅登记不改。
 */
int swap_channels(struct frame_buffer_info *fbi_from)
{
    int                          i;
    int                          swap_mode;
    ipu_channel_t                ch_to;
    struct mxcframe_buffer_info *mxc_fbi_from = (struct mxcframe_buffer_info *)fbi_from->par;
    struct frame_buffer_info    *fbi_to       = NULL;
    struct mxcframe_buffer_info *mxc_fbi_to;

    /* 目标通道是哪一个？ */
    if (mxc_fbi_from->ipu_ch == MEM_BG_SYNC) {
        ch_to = MEM_DC_SYNC;
    } else {
        ch_to = MEM_BG_SYNC;
    }

    fbi_to = found_registered_fb(ch_to, mxc_fbi_from->ipu_id);

    if (!fbi_to) {
        return -1;
    }

    mxc_fbi_to = (struct mxcframe_buffer_info *)fbi_to->par;

    ipu_clear_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_irq);
    ipu_clear_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_irq);
    ipu_free_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_irq, fbi_from);
    ipu_free_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_irq, fbi_to);
    ipu_clear_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_nf_irq);
    ipu_clear_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_nf_irq);
    ipu_free_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_nf_irq, fbi_from);
    ipu_free_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_nf_irq, fbi_to);

    if (mxc_fbi_from->cur_blank == FB_BLANK_UNBLANK) {
        if (mxc_fbi_to->cur_blank == FB_BLANK_UNBLANK) {
            swap_mode = BOTH_ON;
        } else {
            swap_mode = SRC_ON;
        }
    } else {
        if (mxc_fbi_to->cur_blank == FB_BLANK_UNBLANK) {
            swap_mode = TGT_ON;
        } else {
            swap_mode = BOTH_OFF;
        }
    }

    switch (swap_mode) {
        case BOTH_ON:
            /* 关闭目标 -> 切换源 -> 重新使能目标 */
            _swap_channels(fbi_from, fbi_to, true);
            break;

        case SRC_ON:
            /* 只切换源 */
            _swap_channels(fbi_from, fbi_to, false);
            break;

        case TGT_ON:
            /* 只切换目标 */
            _swap_channels(fbi_to, fbi_from, false);
            break;

        case BOTH_OFF:
            /* 直接交换通道号，无需操作硬件 */
            mxc_fbi_to->ipu_ch          = mxc_fbi_from->ipu_ch;
            mxc_fbi_from->ipu_ch        = ch_to;
            i                           = mxc_fbi_from->ipu_ch_irq;
            mxc_fbi_from->ipu_ch_irq    = mxc_fbi_to->ipu_ch_irq;
            mxc_fbi_to->ipu_ch_irq      = i;
            i                           = mxc_fbi_from->ipu_ch_nf_irq;
            mxc_fbi_from->ipu_ch_nf_irq = mxc_fbi_to->ipu_ch_nf_irq;
            mxc_fbi_to->ipu_ch_nf_irq   = i;
            break;

        default:
            break;
    }

    if (ipu_request_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_irq, mxcfb_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi_from) != 0) {
        dev_err(&fbi_from->dev, "Error registering irq %d\n", mxc_fbi_from->ipu_ch_irq);
        return VMM_ERR_BUSY;
    }

    ipu_disable_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_irq);

    if (ipu_request_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_irq, mxcfb_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi_to) != 0) {
        dev_err(&fbi_to->dev, "Error registering irq %d\n", mxc_fbi_to->ipu_ch_irq);
        return VMM_ERR_BUSY;
    }

    ipu_disable_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_irq);

    if (ipu_request_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_nf_irq, mxcfb_nf_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi_from) != 0) {
        dev_err(&fbi_from->dev, "Error registering irq %d\n", mxc_fbi_from->ipu_ch_nf_irq);
        return VMM_ERR_BUSY;
    }

    ipu_disable_irq(mxc_fbi_from->ipu, mxc_fbi_from->ipu_ch_nf_irq);

    if (ipu_request_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_nf_irq, mxcfb_nf_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi_to) != 0) {
        dev_err(&fbi_to->dev, "Error registering irq %d\n", mxc_fbi_to->ipu_ch_nf_irq);
        return VMM_ERR_BUSY;
    }

    ipu_disable_irq(mxc_fbi_to->ipu, mxc_fbi_to->ipu_ch_nf_irq);

    return 0;
}

/**
 * @brief 校验并就地修正帧缓冲的可变参数
 *
 * @details 分辨率为 0 时直接返回。覆盖层（@c MEM_FG_SYNC）会读取当前
 *           窗口位置，并把 xres/yres 裁剪到背景层范围内。旋转值超过
 *           @c IPU_ROTATE_VERT_FLIP 时复位为 @c IPU_ROTATE_NONE；
 *           xres_virtual 小于 xres 时取 xres，yres_virtual 小于 yres 时
 *           取 yres 的 3 倍；位深不在 8/12/16/24/32 之内时改为 16；
 *           颜色位域组合不在支持表中时按位深回退到默认格式；pixclock
 *           小于 1000 时按 60Hz 估算；最后把 height/width 置 -1、
 *           grayscale 清 0。
 *
 * @param[in,out] var 待校验并就地修正的可变参数
 * @param[in] info 帧缓冲设备
 *
 * @return 恒为 0
 *
 * @note 属代码现状，本批仅登记不改：@c ipu_disp_get_window_pos 的返回值
 *       被忽略，失败时 @c pos_x/@c pos_y 未初始化即参与裁剪计算。
 *       属代码现状，本批仅登记不改。
 */
static int mxcfb_check_var(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    uint32_t                     vtotal;
    uint32_t                     htotal;
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)info->par;

    if (var->xres == 0 || var->yres == 0) {
        return 0;
    }

    /* 覆盖层不应大于背景层 */
    if (mxc_fbi->ipu_ch == MEM_FG_SYNC) {
        struct frame_buffer_info *fbi_tmp;
        int                       bg_xres = 0, bg_yres = 0;
        int16_t                   pos_x, pos_y;

        bg_xres = var->xres;
        bg_yres = var->yres;

        fbi_tmp = found_registered_fb(MEM_BG_SYNC, mxc_fbi->ipu_id);

        if (fbi_tmp) {
            bg_xres = fbi_tmp->var.xres;
            bg_yres = fbi_tmp->var.yres;
        }

        ipu_disp_get_window_pos(mxc_fbi->ipu, mxc_fbi->ipu_ch, &pos_x, &pos_y);

        if ((var->xres + pos_x) > bg_xres) {
            var->xres = bg_xres - pos_x;
        }

        if ((var->yres + pos_y) > bg_yres) {
            var->yres = bg_yres - pos_y;
        }
    }

    if (var->rotate > IPU_ROTATE_VERT_FLIP) {
        var->rotate = IPU_ROTATE_NONE;
    }

    if (var->xres_virtual < var->xres) {
        var->xres_virtual = var->xres;
    }

    if (var->yres_virtual < var->yres) {
        var->yres_virtual = var->yres * 3;
    }

    if ((var->bits_per_pixel != 32) && (var->bits_per_pixel != 24) && (var->bits_per_pixel != 16) && (var->bits_per_pixel != 12) &&
        (var->bits_per_pixel != 8)) {
        var->bits_per_pixel = 16;
    }

    if (check_var_pixfmt(var)) {
        /* 回退到默认格式 */
        bpp_to_var(var->bits_per_pixel, var);
    }

    if (var->pixclock < 1000) {
        htotal        = var->xres + var->right_margin + var->hsync_len + var->left_margin;
        vtotal        = var->yres + var->lower_margin + var->vsync_len + var->upper_margin;
        var->pixclock = (vtotal * htotal * 6UL) / 100UL;
        var->pixclock = KHZ2PICOS(var->pixclock);
        dev_dbg(&info->dev, "pixclock set for 60Hz refresh = %u ps\n", var->pixclock);
    }

    var->height    = -1;
    var->width     = -1;
    var->grayscale = 0;

    return 0;
}

/**
 * @brief 把 16 位颜色分量压缩并平移到目标位域
 *
 * @details 先只保留 @p chan 的低 16 位，右移 (16 - @c length) 位截取
 *           有效位，再左移 @c offset 位放到位域位置。
 *
 * @param[in] chan 颜色分量，仅低 16 位有效
 * @param[in] bf 目标位域描述
 *
 * @return 已对齐到目标位域的取值
 */
static inline u_int _chan_to_field(u_int chan, struct frame_buffer_bitfield *bf)
{
    chan &= 0xffff;
    chan >>= 16 - bf->length;
    return chan << bf->offset;
}

/**
 * @brief 设置伪调色板表项
 *
 * @details @c var.grayscale 非 0 时先用定点系数把 RGB 折算为灰度。仅当
 *           视觉类型为 @c FB_VISUAL_TRUECOLOR 且 @p regno 小于 16 时，
 *           按 var 的红/绿/蓝位域打包写入 @c pseudo_palette[@p regno] 并
 *           返回 0；伪彩色、静态伪彩色及其它视觉类型不做任何设置而返回 1。
 *
 * @param[in] regno 调色板索引
 * @param[in] red 红色分量
 * @param[in] green 绿色分量
 * @param[in] blue 蓝色分量
 * @param[in] trans 透明分量（未使用）
 * @param[in] fbi 帧缓冲设备
 *
 * @return 0 表示已写入；1 表示未处理
 */
static int mxcfb_setcolreg(u_int regno, u_int red, u_int green, u_int blue, u_int trans, struct frame_buffer_info *fbi)
{
    uint32_t val;
    int      ret = 1;

    /*
     * grayscale 为真时，无论使用哪种视觉类型，
     * 都把 RGB 值折算为灰度。
     */
    if (fbi->var.grayscale) {
        red = green = blue = (19595 * red + 38470 * green + 7471 * blue) >> 16;
    }

    switch (fbi->fix.visual) {
        case FB_VISUAL_TRUECOLOR:

            /*
             * 16 位真彩色：按 RGB 位域信息对颜色值编码。
             */
            if (regno < 16) {
                uint32_t *pal = fbi->pseudo_palette;

                val           = _chan_to_field(red, &fbi->var.red);
                val |= _chan_to_field(green, &fbi->var.green);
                val |= _chan_to_field(blue, &fbi->var.blue);

                pal[regno] = val;
                ret        = 0;
            }

            break;

        case FB_VISUAL_STATIC_PSEUDOCOLOR:
        case FB_VISUAL_PSEUDOCOLOR:
            break;
        default:
            break;
    }

    return ret;
}

/**
 * @brief 处理 MXC 帧缓冲私有 ioctl 命令
 *
 * @details 按 @p cmd 分派：@c MXCFB_SET_GBL_ALPHA 取用户态全局 alpha
 *           参数并下发，使能时关闭本地 alpha 标志；
 *           @c MXCFB_SET_LOC_ALPHA 开关本地 alpha，启用像素内 alpha 时
 *           打开本通道 alpha 并清除兄弟通道的同名标志，随后强制重配
 *           硬件并把两块 alpha 缓冲物理地址回写；@c MXCFB_SET_LOC_ALP_BUF
 *           仅在背景/覆盖层且本地 alpha 使能时切换 alpha 缓冲；
 *           @c MXCFB_SET_CLR_KEY 下发颜色键；@c MXCFB_SET_GAMMA 下发
 *           gamma 参数；@c MXCFB_WAIT_FOR_VSYNC 检查覆盖层与背景层均未
 *           消隐后等待一帧；@c FBIO_ALLOC 与 @c FBIO_FREE 在全局链表中
 *           分配/释放 DMA 缓冲并交换物理地址；@c MXCFB_SET_OVERLAY_POS
 *           仅覆盖层可用，按背景层范围裁剪窗口位置后下发并回写；
 *           @c MXCFB_GET_FB_IPU_CHAN、@c MXCFB_GET_DIFMT、
 *           @c MXCFB_GET_FB_IPU_DI、@c MXCFB_GET_FB_BLANK 与
 *           @c MXCFB_SET_DIFMT 读写通道、DI 格式、DI 号与消隐状态；
 *           @c MXCFB_CSC_UPDATE 下发 CSC 系数。其余命令返回
 *           @c VMM_ERR_INVALID。
 *
 * @param[in] fbi 帧缓冲设备
 * @param[in] cmd ioctl 命令号
 * @param[in] arg 用户态参数地址
 *
 * @return 0 表示成功；@c VMM_ERR_FAULT 表示参数访问失败；
 *         @c VMM_ERR_INVALID、@c VMM_ERR_NOMEM、@c VMM_ERR_NOENT、
 *         @c VMM_ERR_TIMEDOUT、@c VMM_ERR_TIME 表示具体失败原因
 *
 * @note 属代码现状，本批仅登记不改：等待完成量后把返回值 0（即
 *       @c VMM_OK）当作超时处理，且超时参数按 jiffies 传入而接口要求
 *       纳秒，导致该路径的行为与预期相反。属代码现状，本批仅登记不改。
 * @note 属代码现状，本批仅登记不改：@c MXCFB_CSC_UPDATE 分支缺少
 *       @c break，下发成功后继续落入 @c default 返回 @c VMM_ERR_INVALID。
 *       属代码现状，本批仅登记不改。
 * @note 属代码现状，本批仅登记不改：@c get_user/@c put_user 在本文件被
 *       宏定义为定长 @c memcpy，64 位的 @c base/@c offset 只填充低
 *       32 位，高 32 位保持未初始化。属代码现状，本批仅登记不改。
 */
static int mxcfb_ioctl(struct frame_buffer_info *fbi, uint32_t cmd, uint64_t arg)
{
    int                          retval  = 0;
    int __user                  *argp    = (void __user *)arg;
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

    switch (cmd) {
        case MXCFB_SET_GBL_ALPHA:
        {
            struct mxcfb_gbl_alpha ga;

            if (copy_from_user(&ga, (void *)arg, sizeof(ga))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            if (ipu_disp_set_global_alpha(mxc_fbi->ipu, mxc_fbi->ipu_ch, (bool)ga.enable, ga.alpha)) {
                retval = VMM_ERR_INVALID;
                break;
            }

            if (ga.enable) {
                mxc_fbi->alpha_chan_en = false;
            }

            if (ga.enable) {
                dev_dbg(&fbi->dev, "Set global alpha of %s to %d\n", fbi->fix.id, ga.alpha);
            }

            break;
        }

        case MXCFB_SET_LOC_ALPHA:
        {
            struct mxcfb_loc_alpha la;

            if (copy_from_user(&la, (void *)arg, sizeof(la))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            if (ipu_disp_set_global_alpha(mxc_fbi->ipu, mxc_fbi->ipu_ch, !(bool)la.enable, 0)) {
                retval = VMM_ERR_INVALID;
                break;
            }

            if (la.enable && !la.alpha_in_pixel) {
                struct frame_buffer_info *fbi_tmp;
                ipu_channel_t             ipu_ch;

                mxc_fbi->alpha_chan_en = true;

                if (mxc_fbi->ipu_ch == MEM_FG_SYNC) {
                    ipu_ch = MEM_BG_SYNC;
                } else if (mxc_fbi->ipu_ch == MEM_BG_SYNC) {
                    ipu_ch = MEM_FG_SYNC;
                } else {
                    retval = VMM_ERR_INVALID;
                    break;
                }

                fbi_tmp = found_registered_fb(ipu_ch, mxc_fbi->ipu_id);

                if (fbi_tmp) {
                    ((struct mxcframe_buffer_info *)(fbi_tmp->par))->alpha_chan_en = false;
                }
            } else {
                mxc_fbi->alpha_chan_en = false;
            }

            fbi->var.activate = (fbi->var.activate & ~FB_ACTIVATE_MASK) | FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
            mxcfb_set_par(fbi);

            la.alpha_phy_addr0 = mxc_fbi->alpha_phy_addr0;
            la.alpha_phy_addr1 = mxc_fbi->alpha_phy_addr1;

            if (copy_to_user((void *)arg, &la, sizeof(la))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            if (la.enable) {
                dev_dbg(&fbi->dev, "Enable DP local alpha for %s\n", fbi->fix.id);
            }

            break;
        }

        case MXCFB_SET_LOC_ALP_BUF:
        {
            uint64_t base;
            uint32_t ipu_alp_ch_irq;
            uint64_t timeout = HZ / 2;

            if (!(((mxc_fbi->ipu_ch == MEM_FG_SYNC) || (mxc_fbi->ipu_ch == MEM_BG_SYNC)) && (mxc_fbi->alpha_chan_en))) {
                dev_err(
                    &fbi->dev, "Should use background or overlay "
                               "framebuffer to set the alpha buffer "
                               "number\n");
                return VMM_ERR_INVALID;
            }

            if (get_user(base, argp)) {
                return VMM_ERR_FAULT;
            }

            if (base != mxc_fbi->alpha_phy_addr0 && base != mxc_fbi->alpha_phy_addr1) {
                dev_err(
                    &fbi->dev,
                    "Wrong alpha buffer physical address "
                    "%lu\n",
                    base);
                return VMM_ERR_INVALID;
            }

            if (mxc_fbi->ipu_ch == MEM_FG_SYNC) {
                ipu_alp_ch_irq = IPU_IRQ_FG_ALPHA_SYNC_EOF;
            } else {
                ipu_alp_ch_irq = IPU_IRQ_BG_ALPHA_SYNC_EOF;
            }

            retval = vmm_completion_wait_timeout(&mxc_fbi->alpha_flip_complete, &timeout);

            if (retval == 0) {
                dev_err(&fbi->dev, "timeout when waiting for alpha flip irq\n");
                retval = VMM_ERR_TIMEDOUT;
                break;
            }

            mxc_fbi->cur_ipu_alpha_buf = !mxc_fbi->cur_ipu_alpha_buf;

            if (ipu_update_channel_buffer(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_ALPHA_IN_BUFFER, mxc_fbi->cur_ipu_alpha_buf, base) == 0) {
                ipu_select_buffer(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_ALPHA_IN_BUFFER, mxc_fbi->cur_ipu_alpha_buf);
                ipu_clear_irq(mxc_fbi->ipu, ipu_alp_ch_irq);
                ipu_enable_irq(mxc_fbi->ipu, ipu_alp_ch_irq);
            } else {
                dev_err(
                    &fbi->dev,
                    "Error updating %s SDC alpha buf %d "
                    "to address=0x%08lX\n",
                    fbi->fix.id, mxc_fbi->cur_ipu_alpha_buf, base);
            }

            break;
        }

        case MXCFB_SET_CLR_KEY:
        {
            struct mxcfb_color_key key;

            if (copy_from_user(&key, (void *)arg, sizeof(key))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            retval = ipu_disp_set_color_key(mxc_fbi->ipu, mxc_fbi->ipu_ch, key.enable, key.color_key);
            dev_dbg(&fbi->dev, "Set color key to 0x%08X\n", key.color_key);
            break;
        }

        case MXCFB_SET_GAMMA:
        {
            struct mxcfb_gamma gamma;

            if (copy_from_user(&gamma, (void *)arg, sizeof(gamma))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            retval = ipu_disp_set_gamma_correction(mxc_fbi->ipu, mxc_fbi->ipu_ch, gamma.enable, gamma.constk, gamma.slopek);
            break;
        }

        case MXCFB_WAIT_FOR_VSYNC:
        {
            uint64_t timeout = 1 * HZ;

            if (mxc_fbi->ipu_ch == MEM_FG_SYNC) {
                /* 背景层必须已上电 */
                struct mxcframe_buffer_info *bg_mxcfbi = NULL;
                struct frame_buffer_info    *fbi_tmp;

                fbi_tmp = found_registered_fb(MEM_BG_SYNC, mxc_fbi->ipu_id);

                if (fbi_tmp) {
                    bg_mxcfbi = ((struct mxcframe_buffer_info *)(fbi_tmp->par));
                }

                if (!bg_mxcfbi) {
                    retval = VMM_ERR_INVALID;
                    break;
                }

                if (bg_mxcfbi->cur_blank != FB_BLANK_UNBLANK) {
                    retval = VMM_ERR_INVALID;
                    break;
                }
            }

            if (mxc_fbi->cur_blank != FB_BLANK_UNBLANK) {
                retval = VMM_ERR_INVALID;
                break;
            }

            INIT_COMPLETION(&mxc_fbi->vsync_complete);
            ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
            ipu_enable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_nf_irq);
            retval = vmm_completion_wait_timeout(&mxc_fbi->vsync_complete, &timeout);

            if (retval == 0) {
                dev_err(&fbi->dev, "MXCFB_WAIT_FOR_VSYNC: timeout %d\n", retval);
                retval = VMM_ERR_TIME;
            } else if (retval > 0) {
                retval = 0;
            }

            break;
        }

        case FBIO_ALLOC:
        {
            int                      size;
            struct mxcfb_alloc_list *mem;

            mem = vmm_zalloc(sizeof(*mem));

            if (mem == NULL) {
                return VMM_ERR_NOMEM;
            }

            if (get_user(size, argp)) {
                return VMM_ERR_FAULT;
            }

            mem->size     = VMM_PAGE_ALIGN(size);

            mem->cpu_addr = dma_alloc_coherent(&fbi->dev, size, &mem->phy_addr, GFP_KERNEL);

            if (mem->cpu_addr == NULL) {
                vmm_free(mem);
                return VMM_ERR_NOMEM;
            }

            list_add(&mem->list, &fb_alloc_list);

            dev_dbg(&fbi->dev, "allocated %d bytes @ 0x%08X\n", mem->size, mem->phy_addr);

            if (put_user(mem->phy_addr, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case FBIO_FREE:
        {
            uint64_t                 offset;
            struct mxcfb_alloc_list *mem;

            if (get_user(offset, argp)) {
                return VMM_ERR_FAULT;
            }

            retval = VMM_ERR_INVALID;
            list_for_each_entry(mem, &fb_alloc_list, list)
            {
                if (mem->phy_addr == offset) {
                    list_del(&mem->list);
                    dma_free_coherent(&fbi->dev, mem->size, mem->cpu_addr, mem->phy_addr);
                    vmm_free(mem);
                    retval = 0;
                    break;
                }
            }

            break;
        }

        case MXCFB_SET_OVERLAY_POS:
        {
            struct mxcfb_pos          pos;
            struct frame_buffer_info *bg_fbi = NULL;

            if (mxc_fbi->ipu_ch != MEM_FG_SYNC) {
                dev_err(
                    &fbi->dev, "Should use the overlay "
                               "framebuffer to set the position of "
                               "the overlay window\n");
                retval = VMM_ERR_INVALID;
                break;
            }

            if (copy_from_user(&pos, (void *)arg, sizeof(pos))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            bg_fbi = found_registered_fb(MEM_BG_SYNC, mxc_fbi->ipu_id);

            if (bg_fbi == NULL) {
                dev_err(
                    &fbi->dev, "Cannot find the "
                               "background framebuffer\n");
                retval = VMM_ERR_NOENT;
                break;
            }

            /* 未消隐时检查位置是否落在显示区域内 */
            if (mxc_fbi->cur_blank == FB_BLANK_UNBLANK) {
                if (fbi->var.xres + pos.x > bg_fbi->var.xres) {
                    if (bg_fbi->var.xres < fbi->var.xres) {
                        pos.x = 0;
                    } else {
                        pos.x = bg_fbi->var.xres - fbi->var.xres;
                    }
                }

                if (fbi->var.yres + pos.y > bg_fbi->var.yres) {
                    if (bg_fbi->var.yres < fbi->var.yres) {
                        pos.y = 0;
                    } else {
                        pos.y = bg_fbi->var.yres - fbi->var.yres;
                    }
                }
            }

            retval = ipu_disp_set_window_pos(mxc_fbi->ipu, mxc_fbi->ipu_ch, pos.x, pos.y);

            if (copy_to_user((void *)arg, &pos, sizeof(pos))) {
                retval = VMM_ERR_FAULT;
                break;
            }

            break;
        }

        case MXCFB_GET_FB_IPU_CHAN:
        {
            struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

            if (put_user(mxc_fbi->ipu_ch, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case MXCFB_GET_DIFMT:
        {
            struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

            if (put_user(mxc_fbi->ipu_di_pix_fmt, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case MXCFB_GET_FB_IPU_DI:
        {
            struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

            if (put_user(mxc_fbi->ipu_di, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case MXCFB_GET_FB_BLANK:
        {
            struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

            if (put_user(mxc_fbi->cur_blank, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case MXCFB_SET_DIFMT:
        {
            struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

            if (get_user(mxc_fbi->ipu_di_pix_fmt, argp)) {
                return VMM_ERR_FAULT;
            }

            break;
        }

        case MXCFB_CSC_UPDATE:
        {
            struct mxcfb_csc_matrix csc;

            if (copy_from_user(&csc, (void *)arg, sizeof(csc))) {
                return VMM_ERR_FAULT;
            }

            if ((mxc_fbi->ipu_ch != MEM_FG_SYNC) && (mxc_fbi->ipu_ch != MEM_BG_SYNC) && (mxc_fbi->ipu_ch != MEM_BG_ASYNC0)) {
                return VMM_ERR_FAULT;
            }

            ipu_set_csc_coefficients(mxc_fbi->ipu, mxc_fbi->ipu_ch, csc.param);
        }

        default:
            retval = VMM_ERR_INVALID;
    }

    return retval;
}

/**
 * @brief 消隐或恢复显示
 *
 * @details 目标级别与当前级别相同时直接返回。先记录 @c next_blank，再按
 *           @p blank 处理：进入任一消隐级别时调用显示驱动 @c disable、
 *           停通道、DI 号非负时反初始化同步面板并反初始化通道；
 *           @c FB_BLANK_UNBLANK 时把 @c var.activate 置为
 *           @c FB_ACTIVATE_NOW|@c FB_ACTIVATE_FORCE 后调用
 *           @c mxcfb_set_par 重建硬件；其它取值不做动作。仅当处理成功
 *           才把 @p blank 记入 @c cur_blank。
 *
 * @param[in] blank 目标消隐级别
 * @param[in] info 帧缓冲设备
 *
 * @return 0 表示成功；开屏路径下为 @c mxcfb_set_par 的错误码
 */
static int mxcfb_blank(int blank, struct frame_buffer_info *info)
{
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)info->par;
    int                          ret     = 0;

    dev_dbg(&info->dev, "blank = %d\n", blank);

    if (mxc_fbi->cur_blank == blank) {
        return 0;
    }

    mxc_fbi->next_blank = blank;

    switch (blank) {
        case FB_BLANK_POWERDOWN:
        case FB_BLANK_VSYNC_SUSPEND:
        case FB_BLANK_HSYNC_SUSPEND:
        case FB_BLANK_NORMAL:
            if (mxc_fbi->dispdrv && mxc_fbi->dispdrv->drv->disable) {
                mxc_fbi->dispdrv->drv->disable(mxc_fbi->dispdrv);
            }

            ipu_disable_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch, true);

            if (mxc_fbi->ipu_di >= 0) {
                ipu_uninit_sync_panel(mxc_fbi->ipu, mxc_fbi->ipu_di);
            }

            ipu_uninit_channel(mxc_fbi->ipu, mxc_fbi->ipu_ch);
            break;

        case FB_BLANK_UNBLANK:
            info->var.activate = (info->var.activate & ~FB_ACTIVATE_MASK) | FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
            ret                = mxcfb_set_par(info);
            break;
        default:
            break;
    }

    if (!ret) {
        mxc_fbi->cur_blank = blank;
    }

    return ret;
}

/**
 * @brief 平移或回绕显示窗口
 *
 * @details 只使用 @p var 的 xoffset/yoffset 与 @c FB_VMODE_YWRAP 标志。
 *           覆盖层要求背景层已注册且未消隐，自身也必须未消隐；yoffset
 *           大于 yres_virtual 时返回 @c VMM_ERR_INVALID。平面 YUV 格式以
 *           xres_virtual 作行跨度，其余用 @c fix.line_length。未回绕时
 *           按整屏倍数推进基址、屏内偏移取 yoffset 对 yres 取模；回绕时
 *           偏移直接取 yoffset、高度取 yres_virtual。接着在已注册帧缓冲
 *           中查找带本地 alpha 的 "DISP3 BG"/"DISP3 FG"，等待一次 flip
 *           完成，轮换三缓冲索引与 alpha 索引，更新通道缓冲与 UV 偏移、
 *           选中缓冲并清/使能 EOF 中断；更新失败时回退索引并返回
 *           @c VMM_ERR_BUSY。成功时把 yoffset 写回 @c info->var。
 *
 * @param[in] var 调用者给出的可变参数
 * @param[in,out] info 帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID、@c VMM_ERR_BUSY、
 *         @c VMM_ERR_TIMEDOUT 表示对应失败
 *
 * @note 属代码现状，本批仅登记不改：等待 flip 完成量后把返回值 0
 *       （@c VMM_OK）当作超时，且超时按 jiffies 传入而接口要求纳秒，
 *       正常完成时也会返回 @c VMM_ERR_TIMEDOUT。属代码现状，本批仅登记
 *       不改。
 */
static int mxcfb_pan_display(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)info->par, *mxc_graphic_fbi = NULL;
    u_int                        y_bottom;
    uint32_t                     fr_xoff, fr_yoff, fr_w, fr_h;
    uint64_t                     base, active_alpha_phy_addr = 0;
    bool                         loc_alpha_en = false;
    int                          fb_stride;
    int                          i;
    int                          ret;
    uint64_t                     timeout = HZ / 2;

    /* 消隐期间禁止平移显示 */
    if (mxc_fbi->ipu_ch == MEM_FG_SYNC) {
        struct mxcframe_buffer_info *bg_mxcfbi = NULL;
        struct frame_buffer_info    *fbi_tmp;

        fbi_tmp = found_registered_fb(MEM_BG_SYNC, mxc_fbi->ipu_id);

        if (fbi_tmp) {
            bg_mxcfbi = ((struct mxcframe_buffer_info *)(fbi_tmp->par));
        }

        if (!bg_mxcfbi) {
            return VMM_ERR_INVALID;
        }

        if (bg_mxcfbi->cur_blank != FB_BLANK_UNBLANK) {
            return VMM_ERR_INVALID;
        }
    }

    if (mxc_fbi->cur_blank != FB_BLANK_UNBLANK) {
        return VMM_ERR_INVALID;
    }

    y_bottom = var->yoffset;

    if (y_bottom > info->var.yres_virtual) {
        return VMM_ERR_INVALID;
    }

    switch (fbi_to_pixfmt(info)) {
        case IPU_PIX_FMT_YUV420P2:
        case IPU_PIX_FMT_YVU420P:
        case IPU_PIX_FMT_NV12:
        case IPU_PIX_FMT_YUV422P:
        case IPU_PIX_FMT_YVU422P:
        case IPU_PIX_FMT_YUV420P:
        case IPU_PIX_FMT_YUV444P:
            fb_stride = info->var.xres_virtual;
            break;

        default:
            fb_stride = info->fix.line_length;
    }

    base    = info->fix.smem_start;
    fr_xoff = var->xoffset;
    fr_w    = info->var.xres_virtual;

    if (!(var->vmode & FB_VMODE_YWRAP)) {
        dev_dbg(&info->dev, "Y wrap disabled\n");
        fr_yoff = umod32(var->yoffset, info->var.yres);
        fr_h    = info->var.yres;
        base += info->fix.line_length * info->var.yres * udiv32(var->yoffset, info->var.yres);
    } else {
        dev_dbg(&info->dev, "Y wrap enabled\n");
        fr_yoff = var->yoffset;
        fr_h    = info->var.yres_virtual;
    }

    base += fr_yoff * fb_stride + fr_xoff;

    /* 检查 DP 本地 alpha 是否使能，并查找图形层帧缓冲 */
    if (mxc_fbi->ipu_ch == MEM_BG_SYNC || mxc_fbi->ipu_ch == MEM_FG_SYNC) {
        for (i = 0; i < fb_count(); i++) {
            char  bg_id[] = "DISP3 BG";
            char  fg_id[] = "DISP3 FG";
            char *idstr   = fb_get(i)->fix.id;
            bg_id[4] += mxc_fbi->ipu_id;
            fg_id[4] += mxc_fbi->ipu_id;

            if ((strcmp(idstr, bg_id) == 0 || strcmp(idstr, fg_id) == 0) && ((struct mxcframe_buffer_info *)(fb_get(i)->par))->alpha_chan_en) {
                loc_alpha_en          = true;
                mxc_graphic_fbi       = (struct mxcframe_buffer_info *)(fb_get(i)->par);
                active_alpha_phy_addr = mxc_fbi->cur_ipu_alpha_buf ? mxc_graphic_fbi->alpha_phy_addr1 : mxc_graphic_fbi->alpha_phy_addr0;
                dev_dbg(
                    &info->dev,
                    "Updating SDC alpha "
                    "buf %d address=0x%08lX\n",
                    !mxc_fbi->cur_ipu_alpha_buf, active_alpha_phy_addr);
                break;
            }
        }
    }

    ret = vmm_completion_wait_timeout(&mxc_fbi->flip_complete, &timeout);

    if (ret == 0) {
        dev_err(&info->dev, "timeout when waiting for flip irq\n");
        return VMM_ERR_TIMEDOUT;
    }

    ++mxc_fbi->cur_ipu_buf;
    mxc_fbi->cur_ipu_buf %= 3;
    mxc_fbi->cur_ipu_alpha_buf = !mxc_fbi->cur_ipu_alpha_buf;

    dev_dbg(&info->dev, "Updating SDC %s buf %d address=0x%08lX\n", info->fix.id, mxc_fbi->cur_ipu_buf, base);

    if (ipu_update_channel_buffer(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, mxc_fbi->cur_ipu_buf, base) == 0) {
        /* 仅图形层需要更新 DP 本地 alpha 缓冲 */
        if (loc_alpha_en && mxc_graphic_fbi == mxc_fbi &&
            ipu_update_channel_buffer(
                mxc_graphic_fbi->ipu, mxc_graphic_fbi->ipu_ch, IPU_ALPHA_IN_BUFFER, mxc_fbi->cur_ipu_alpha_buf, active_alpha_phy_addr) == 0) {
            ipu_select_buffer(mxc_graphic_fbi->ipu, mxc_graphic_fbi->ipu_ch, IPU_ALPHA_IN_BUFFER, mxc_fbi->cur_ipu_alpha_buf);
        }

        /* 更新 u/v 偏移 */
        ipu_update_channel_offset(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, fbi_to_pixfmt(info), fr_w, fr_h, fr_w, 0, 0, fr_yoff, fr_xoff);

        ipu_select_buffer(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, mxc_fbi->cur_ipu_buf);
        ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
        ipu_enable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
    } else {
        dev_err(
            &info->dev,
            "Error updating SDC buf %d to address=0x%08lX, "
            "current buf %d, buf0 ready %d, buf1 ready %d, "
            "buf2 ready %d\n",
            mxc_fbi->cur_ipu_buf, base, ipu_get_cur_buffer_idx(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER),
            ipu_check_buffer_ready(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, 0),
            ipu_check_buffer_ready(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, 1),
            ipu_check_buffer_ready(mxc_fbi->ipu, mxc_fbi->ipu_ch, IPU_INPUT_BUFFER, 2));
        ++mxc_fbi->cur_ipu_buf;
        mxc_fbi->cur_ipu_buf %= 3;
        ++mxc_fbi->cur_ipu_buf;
        mxc_fbi->cur_ipu_buf %= 3;
        mxc_fbi->cur_ipu_alpha_buf = !mxc_fbi->cur_ipu_alpha_buf;
        ipu_clear_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
        ipu_enable_irq(mxc_fbi->ipu, mxc_fbi->ipu_ch_irq);
        return VMM_ERR_BUSY;
    }

    dev_dbg(&info->dev, "Update complete\n");

    info->var.yoffset = var->yoffset;

    return 0;
}

#if 0
/**
 * @brief 把显存、alpha 缓冲或 FBIO_ALLOC 缓冲映射到用户空间
 *
 * @details 该函数位于 @c #if 0 区域内，当前不参与编译。逻辑上先由
 *           @c vm_pgoff 算出偏移：偏移落在显存内时映射剩余部分并把
 *           @c vm_pgoff 改为对应物理页号；等于 alpha 缓冲物理页号时映射
 *           整个 alpha 缓冲；否则在分配链表中按物理地址查找。请求长度
 *           超过可用长度返回 @c VMM_ERR_INVALID；随后把页属性改为
 *           writecombine、加上 @c VM_IO 标志并调用 @c remap_pfn_range，
 *           失败返回 @c VMM_ERR_NOBUFS。
 *
 * @param[in] fbi 帧缓冲设备
 * @param[in,out] vma 待映射的虚拟内存区域
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 或 @c VMM_ERR_NOBUFS 表示失败
 */
static int mxcfb_mmap(struct frame_buffer_info *fbi, struct vm_area_struct *vma)
{
    bool found = false;
    uint32_t len;
    uint64_t offset = vma->vm_pgoff << PAGE_SHIFT;
    struct mxcfb_alloc_list *mem;
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

    if (offset < fbi->fix.smem_len) {
        /* 映射帧缓冲内存 */
        len = fbi->fix.smem_len - offset;
        vma->vm_pgoff = (fbi->fix.smem_start + offset) >> PAGE_SHIFT;
    } else if ((vma->vm_pgoff ==
                (mxc_fbi->alpha_phy_addr0 >> PAGE_SHIFT)) ||
               (vma->vm_pgoff ==
                (mxc_fbi->alpha_phy_addr1 >> PAGE_SHIFT))) {
        len = mxc_fbi->alpha_mem_len;
    } else {
        list_for_each_entry(mem, &fb_alloc_list, list) {
            if (offset == mem->phy_addr) {
                found = true;
                len = mem->size;
                break;
            }
        }

        if (!found)
            return VMM_ERR_INVALID;
    }

    len = PAGE_ALIGN(len);

    if (vma->vm_end - vma->vm_start > len)
        return VMM_ERR_INVALID;

    /* 把缓冲设置为可写合并 */
    vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);

    vma->vm_flags |= VM_IO;

    if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff,
                        vma->vm_end - vma->vm_start, vma->vm_page_prot)) {
        dev_dbg(&fbi->dev, "mmap remap_pfn_range failed\n");
        return VMM_ERR_NOBUFS;
    }

    return 0;
}
#endif /* 0 */

/*!
 * 该结构保存帧缓冲核心调用的控制函数指针，用于完成位块传送、
 * 矩形填充、区域拷贝与光标定义等操作。
 */
static struct fb_ops mxcfb_ops = {
    .fb_set_par     = mxcfb_set_par,
    .fb_set_smem    = mxcfb_set_smem,
    .fb_check_var   = mxcfb_check_var,
    .fb_setcolreg   = mxcfb_setcolreg,
    .fb_pan_display = mxcfb_pan_display,
    .fb_ioctl       = mxcfb_ioctl,
#if 0
    .fb_mmap = mxcfb_mmap,
#endif /* 0 */
    .frame_buffer_fillrect  = cframe_buffer_fillrect,
    .frame_buffer_copyarea  = cframe_buffer_copyarea,
    .frame_buffer_imageblit = cframe_buffer_imageblit,
    .fb_blank               = mxcfb_blank,
};

/**
 * @brief EOF 中断处理：唤醒等待 flip 完成的线程
 *
 * @details 触发 @c flip_complete 完成量。@p irq 未使用。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 帧缓冲设备
 *
 * @return 恒为 @c VMM_IRQ_HANDLED
 */
static vmm_irq_return_t mxcfb_irq_handler(int irq, void *dev_id)
{
    struct frame_buffer_info    *fbi     = dev_id;
    struct mxcframe_buffer_info *mxc_fbi = fbi->par;

    vmm_completion_complete(&mxc_fbi->flip_complete);
    return VMM_IRQ_HANDLED;
}

/**
 * @brief NFACK 中断处理：唤醒等待垂直同步的线程
 *
 * @details 触发 @c vsync_complete 完成量。@p irq 未使用。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 帧缓冲设备
 *
 * @return 恒为 @c VMM_IRQ_HANDLED
 */
static vmm_irq_return_t mxcfb_nf_irq_handler(int irq, void *dev_id)
{
    struct frame_buffer_info    *fbi     = dev_id;
    struct mxcframe_buffer_info *mxc_fbi = fbi->par;

    vmm_completion_complete(&mxc_fbi->vsync_complete);
    return VMM_IRQ_HANDLED;
}

/**
 * @brief alpha 缓冲 EOF 中断处理：唤醒等待 alpha flip 的线程
 *
 * @details 触发 @c alpha_flip_complete 完成量。@p irq 未使用。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 帧缓冲设备
 *
 * @return 恒为 @c VMM_IRQ_HANDLED
 */
static vmm_irq_return_t mxcfb_alpha_irq_handler(int irq, void *dev_id)
{
    struct frame_buffer_info    *fbi     = dev_id;
    struct mxcframe_buffer_info *mxc_fbi = fbi->par;

    vmm_completion_complete(&mxc_fbi->alpha_flip_complete);
    return VMM_IRQ_HANDLED;
}

#if 0
/**
 * @brief 挂起帧缓冲并关屏
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。存在覆盖层时先锁定控制台、
 *           标记其挂起、记录原消隐级别并强制 @c FB_BLANK_POWERDOWN，再把
 *           @c next_blank 恢复为原值；随后对主帧缓冲做同样处理。
 *           @p state 未使用。
 *
 * @param[in] pdev 平台设备
 * @param[in] state 电源状态（未使用）
 *
 * @return 恒为 0
 */
static int mxcfb_suspend(struct platform_device *pdev, pm_message_t state)
{
    struct frame_buffer_info *fbi = platform_get_drvdata(pdev);
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;
    int saved_blank;
#ifdef CONFIG_FB_MXC_LOW_PWR_DISPLAY
    void *fbmem;
#endif

    if (mxc_fbi->ovfbi) {
        struct mxcframe_buffer_info *mxc_fbi_fg =
            (struct mxcframe_buffer_info *)mxc_fbi->ovfbi->par;

        console_lock();
        fb_set_suspend(mxc_fbi->ovfbi, 1);
        saved_blank = mxc_fbi_fg->cur_blank;
        mxcfb_blank(FB_BLANK_POWERDOWN, mxc_fbi->ovfbi);
        mxc_fbi_fg->next_blank = saved_blank;
        console_unlock();
    }

    console_lock();
    fb_set_suspend(fbi, 1);
    saved_blank = mxc_fbi->cur_blank;
    mxcfb_blank(FB_BLANK_POWERDOWN, fbi);
    mxc_fbi->next_blank = saved_blank;
    console_unlock();

    return 0;
}

/**
 * @brief 恢复帧缓冲并重新开屏
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。先把主帧缓冲恢复到记录的
 *           @c next_blank 并清除挂起标志，再对存在的覆盖层做同样处理。
 *
 * @param[in] pdev 平台设备
 *
 * @return 恒为 0
 */
static int mxcfb_resume(struct platform_device *pdev)
{
    struct frame_buffer_info *fbi = platform_get_drvdata(pdev);
    struct mxcframe_buffer_info *mxc_fbi = (struct mxcframe_buffer_info *)fbi->par;

    console_lock();
    mxcfb_blank(mxc_fbi->next_blank, fbi);
    fb_set_suspend(fbi, 0);
    console_unlock();

    if (mxc_fbi->ovfbi) {
        struct mxcframe_buffer_info *mxc_fbi_fg =
            (struct mxcframe_buffer_info *)mxc_fbi->ovfbi->par;
        console_lock();
        mxcfb_blank(mxc_fbi_fg->next_blank, mxc_fbi->ovfbi);
        fb_set_suspend(mxc_fbi->ovfbi, 0);
        console_unlock();
    }

    return 0;
}
#endif /* 0 */

/*
 * 主要帧缓冲函数
 */

/**
 * @brief 为帧缓冲分配显存并清零
 *
 * @details 显存长度不足以容纳 yres_virtual 行时按 yres_virtual *
 *           line_length 抬高；用 @c dma_alloc_writecombine 分配并记录
 *           虚拟地址、物理地址与 @c screen_size，成功后整块清零。分配
 *           失败时把 @c smem_len 与 @c smem_start 清零并返回
 *           @c VMM_ERR_BUSY。
 *
 * @param[in,out] fbi 帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_BUSY 表示分配失败
 */
static int mxcfb_map_video_memory(struct frame_buffer_info *fbi)
{
    if (fbi->fix.smem_len < fbi->var.yres_virtual * fbi->fix.line_length) {
        fbi->fix.smem_len = fbi->var.yres_virtual * fbi->fix.line_length;
    }

    fbi->screen_base = dma_alloc_writecombine(&fbi->dev, fbi->fix.smem_len, (dma_addr_t *)&fbi->fix.smem_start, GFP_DMA | GFP_KERNEL);

    if (fbi->screen_base == 0) {
        dev_err(&fbi->dev, "Unable to allocate framebuffer memory\n");
        fbi->fix.smem_len   = 0;
        fbi->fix.smem_start = 0;
        return VMM_ERR_BUSY;
    }

    dev_dbg(&fbi->dev, "allocated fb @ paddr=0x%08X, size=%d.\n", (uint32_t)fbi->fix.smem_start, fbi->fix.smem_len);

    fbi->screen_size = fbi->fix.smem_len;

    /* 清屏 */
    memset((char *)fbi->screen_base, 0, fbi->fix.smem_len);

    return 0;
}

/**
 * @brief 释放帧缓冲占用的显存
 *
 * @details 用当前长度、虚拟地址与物理地址调用
 *           @c dma_free_writecombine，再把 @c screen_base、@c smem_start 与
 *           @c smem_len 清零。
 *
 * @param[in,out] fbi 帧缓冲设备
 *
 * @return 恒为 0
 */
static int mxcfb_unmap_video_memory(struct frame_buffer_info *fbi)
{
    dma_free_writecombine(&fbi->dev, fbi->fix.smem_len, fbi->screen_base, fbi->fix.smem_start);
    fbi->screen_base    = 0;
    fbi->fix.smem_start = 0;
    fbi->fix.smem_len   = 0;
    return 0;
}

/**
 * @brief 分配并初始化帧缓冲结构
 *
 * @details 通过 @c fb_alloc 分配本体与私有数据区；设置激活方式为
 *           @c FB_ACTIVATE_NOW、复制设备名、绑定操作表、使用默认标志、
 *           把 @c pseudo_palette 指向私有区中的 16 项调色板，初始化锁与
 *           用户链表，最后申请 16 项颜色表。
 *
 * @param[in] dev 设备
 * @param[in] ops 帧缓冲操作表
 *
 * @return 帧缓冲指针；内存不足返回 NULL
 */
static struct frame_buffer_info *mxcfb_init_fbinfo(vmm_device_t *dev, struct fb_ops *ops)
{
    struct frame_buffer_info    *fbi;
    struct mxcframe_buffer_info *mxcfbi;

    /*
     * 为帧缓冲结构分配足够的内存
     */
    fbi = fb_alloc(sizeof(struct mxcframe_buffer_info), dev);

    if (!fbi) {
        return NULL;
    }

    mxcfbi            = (struct mxcframe_buffer_info *)fbi->par;

    fbi->var.activate = FB_ACTIVATE_NOW;
    strncpy(fbi->dev.name, dev->name, sizeof(fbi->dev.name));
    fbi->fbops          = ops;
    fbi->flags          = FBINFO_FLAG_DEFAULT;
    fbi->pseudo_palette = mxcfbi->pseudo_palette;

    /*
     * 初始化互斥锁与链表，帧缓冲释放时会用到
     */
    INIT_MUTEX(&fbi->lock);
    INIT_LIST_HEAD(&fbi->user_list);

    /*
     * 分配颜色表
     */
    fb_alloc_cmap(&fbi->cmap, 16, 0);

    return fbi;
}

#if 0

/**
 * @brief 读取显示通道类型（sysfs 属性）
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。按私有区的 @c ipu_ch 输出
 *           "2-layer-fb-bg"、"2-layer-fb-fg"、"1-layer-fb" 或错误提示。
 *           @p attr 未使用。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */
static ssize_t show_disp_chan(vmm_device_t *dev,
                              struct device_attribute *attr, char *buf)
{
    struct frame_buffer_info *info = dev_get_drvdata(dev);
    struct mxcframe_buffer_info *mxcfbi = (struct mxcframe_buffer_info *)info->par;

    if (mxcfbi->ipu_ch == MEM_BG_SYNC)
        return sprintf(buf, "2-layer-fb-bg\n");
    else if (mxcfbi->ipu_ch == MEM_FG_SYNC)
        return sprintf(buf, "2-layer-fb-fg\n");
    else if (mxcfbi->ipu_ch == MEM_DC_SYNC)
        return sprintf(buf, "1-layer-fb\n");
    else
        return sprintf(buf, "err: no display chan\n");
}

/**
 * @brief 通过 sysfs 在单层与双层显示通道之间切换
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。锁定控制台后，仅在“当前为
 *           BG 且写入 1-layer-fb”或“当前为 DC 且写入 2-layer-fb-bg”时
 *           尝试切换；找不到覆盖层或覆盖层未消隐则打印错误并放弃，否则
 *           调用 @c swap_channels 并在失败时打印错误。@p attr 未使用。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[in] buf 写入内容
 * @param[in] count 写入长度
 *
 * @return @p count（内容未参与判断）
 */
static ssize_t swap_disp_chan(struct device *dev,
                              struct device_attribute *attr,
                              const char *buf, size_t count)
{
    struct frame_buffer_info *info = dev_get_drvdata(dev);
    struct mxcframe_buffer_info *mxcfbi = (struct mxcframe_buffer_info *)info->par;
    struct mxcframe_buffer_info *fg_mxcfbi = NULL;

    console_lock();

    /* 仅在 DP-BG 与 DC 之间切换，且要求 DP-FG 已关闭 */
    if (((mxcfbi->ipu_ch == MEM_BG_SYNC) &&
            (strstr(buf, "1-layer-fb") != NULL)) ||
            ((mxcfbi->ipu_ch == MEM_DC_SYNC) &&
             (strstr(buf, "2-layer-fb-bg") != NULL))) {
        struct frame_buffer_info *fbi_fg;

        fbi_fg = found_registered_fb(MEM_FG_SYNC, mxcfbi->ipu_id);

        if (fbi_fg)
            fg_mxcfbi = (struct mxcframe_buffer_info *)fbi_fg->par;

        if (!fg_mxcfbi ||
                fg_mxcfbi->cur_blank == FB_BLANK_UNBLANK) {
            dev_err(dev,
                    "Can not switch while fb2(fb-fg) is on.\n");
            console_unlock();
            return count;
        }

        if (swap_channels(info) < 0)
            dev_err(dev, "Swap display channel failed.\n");
    }

    console_unlock();
    return count;
}
static DEVICE_ATTR(fsl_disp_property, 644, show_disp_chan, swap_disp_chan);

/**
 * @brief 读取显示设备名（sysfs 属性）
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。覆盖层输出 "overlay"，
 *           其它情况输出显示驱动名。@p attr 未使用。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */
static ssize_t show_disp_dev(struct device *dev,
                             struct device_attribute *attr, char *buf)
{
    struct frame_buffer_info *info = dev_get_drvdata(dev);
    struct mxcframe_buffer_info *mxcfbi = (struct mxcframe_buffer_info *)info->par;

    if (mxcfbi->ipu_ch == MEM_FG_SYNC)
        return sprintf(buf, "overlay\n");
    else
        return sprintf(buf, "%s\n", mxcfbi->dispdrv->drv->name);
}
static DEVICE_ATTR(fsl_disp_dev_property, S_IRUGO, show_disp_dev, NULL);
#endif /* 0 */

/**
 * @brief 查找并绑定 MXC 显示驱动
 *
 * @details 用平台数据填充 @c mxc_dispdrv_setting（接口格式、模式串、默认
 *           位深与帧缓冲指针），位深为 0 时取 16；设备名为空时用 "lcd"，
 *           否则复制平台数据中的名字。调用 @c mxc_dispdrv_gethandle 获取
 *           句柄，失败或为空时返回其错误码；成功时把接口格式、默认位深、
 *           设备号与显示号回填到私有区的 @c ipu_di_pix_fmt、
 *           @c default_bpp、@c ipu_id 与 @c ipu_di。
 *
 * @param[in] dev 设备
 * @param[in,out] fbi 帧缓冲设备
 *
 * @return 0 表示成功；否则为显示驱动查找失败的错误码
 */
static int mxcfb_dispdrv_init(vmm_device_t *dev, struct frame_buffer_info *fbi)
{
    struct mxcframe_buffer_info   *mxcfbi    = (struct mxcframe_buffer_info *)fbi->par;
    struct ipuv3_fb_platform_data *plat_data = mxcfbi->pdata;
    struct mxc_dispdrv_setting     setting;
    char                           disp_dev[32], *default_dev = "lcd";
    int                            ret = 0;

    setting.if_fmt                     = plat_data->interface_pix_fmt;
    setting.dft_mode_str               = plat_data->mode_str;
    setting.default_bpp                = plat_data->default_bpp;

    if (!setting.default_bpp) {
        setting.default_bpp = 16;
    }

    setting.fbi = fbi;

    if (!strlen(plat_data->disp_dev)) {
        memcpy(disp_dev, default_dev, strlen(default_dev));
        disp_dev[strlen(default_dev)] = '\0';
    } else {
        memcpy(disp_dev, plat_data->disp_dev, strlen(plat_data->disp_dev));
        disp_dev[strlen(plat_data->disp_dev)] = '\0';
    }

    dev_info(dev, "register mxc display driver %s\n", disp_dev);

    mxcfbi->dispdrv = mxc_dispdrv_gethandle(disp_dev, &setting);

    if (VMM_IS_ERR_OR_NULL(mxcfbi->dispdrv)) {
        ret = VMM_PTR_ERR(mxcfbi->dispdrv);
        dev_err(dev, "NO mxc display driver found!\n");
        return ret;
    } else {
        /* 回填修正值 */
        mxcfbi->ipu_di_pix_fmt = setting.if_fmt;
        mxcfbi->default_bpp    = setting.default_bpp;

        /* 设置通道参数 */
        mxcfbi->ipu_id         = setting.dev_id;
        mxcfbi->ipu_di         = setting.disp_id;
        dev_dbg(dev, "di_pixfmt:0x%x, bpp:0x%x, di:%d, ipu:%d\n", setting.if_fmt, setting.default_bpp, setting.disp_id, setting.dev_id);
    }

    return ret;
}

#if 0
/**
 * @brief 解析设备树 options 字符串中的显示配置
 *
 * @details 位于 @c #if 0 区域，当前不参与编译。读取 "options" 属性后按
 *           逗号拆分：dev= 覆盖显示设备名；if= 映射接口像素格式；
 *           fbpix= 映射帧缓冲像素格式并据此填写 var 与默认位深；
 *           int_clock 置内部时钟标志；bpp= 在未指定 fbpix 时设置默认位深
 *           并推导像素格式；其余选项作为模式串。
 *
 * @param[in] dev 设备
 * @param[in,out] fbi 帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_NODEV 表示缺少 options 属性
 *
 * @note 属代码现状，本批仅登记不改：缓冲区按 strlen 分配且只拷贝
 *       strlen 个字节，缺少字符串结束符；模式串指针指向该缓冲区，而
 *       函数返回前缓冲区已被释放，成为悬空指针。属代码现状，本批仅登记
 *       不改。
 */
static int mxcfb_option_setup(vmm_device_t *dev, struct frame_buffer_info *fbi)
{
    char *options_save, *options, *opt, *fb_mode_str = NULL;
    struct mxcframe_buffer_info *mxcfbi = fbi->par;
    struct ipuv3_fb_platform_data *pdata = mxcfbi->pdata;
    const char *of_options;
    uint32_t fb_pix_fmt = 0;

    if (VMM_OK != vmm_device_tree_read_string(dev->of_node, "options", &of_options)) {
        dev_err(dev, "Can't get fb option for %s!\n",
                dev->of_node->name);
        return VMM_ERR_NODEV;
    }

    options_save = vmm_zalloc(strlen(of_options));
    options = strncpy(options_save, of_options, strlen(of_options));

    if (!options || !*options)
        return 0;

    while ((opt = strsep(&options, ",")) != NULL) {
        if (!*opt)
            continue;

        if (!strncmp(opt, "dev=", 4)) {
            memcpy(pdata->disp_dev, opt + 4, strlen(opt) - 4);

            /**
             * @brief 为 dev= 选项补写字符串结束符
             *
             * 上一行按选项长度拷贝设备名后，此处在其末尾写入 0。
             */
            pdata->disp_dev[strlen(opt) - 4] = '\0';
        } else if (!strncmp(opt, "if=", 3)) {
            if (!strncmp(opt+3, "RGB24", 5))
                pdata->interface_pix_fmt = IPU_PIX_FMT_RGB24;
            else if (!strncmp(opt+3, "BGR24", 5))
                pdata->interface_pix_fmt = IPU_PIX_FMT_BGR24;
            else if (!strncmp(opt+3, "GBR24", 5))
                pdata->interface_pix_fmt = IPU_PIX_FMT_GBR24;
            else if (!strncmp(opt+3, "RGB565", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_RGB565;
            else if (!strncmp(opt+3, "RGB666", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_RGB666;
            else if (!strncmp(opt+3, "YUV444", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_YUV444;
            else if (!strncmp(opt+3, "LVDS666", 7))
                pdata->interface_pix_fmt = IPU_PIX_FMT_LVDS666;
            else if (!strncmp(opt+3, "YUYV16", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_YUYV;
            else if (!strncmp(opt+3, "UYVY16", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_UYVY;
            else if (!strncmp(opt+3, "YVYU16", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_YVYU;
            else if (!strncmp(opt+3, "VYUY16", 6))
                pdata->interface_pix_fmt = IPU_PIX_FMT_VYUY;
        } else if (!strncmp(opt, "fbpix=", 6)) {
            if (!strncmp(opt+6, "RGB24", 5))
                fb_pix_fmt = IPU_PIX_FMT_RGB24;
            else if (!strncmp(opt+6, "BGR24", 5))
                fb_pix_fmt = IPU_PIX_FMT_BGR24;
            else if (!strncmp(opt+6, "RGB32", 5))
                fb_pix_fmt = IPU_PIX_FMT_RGB32;
            else if (!strncmp(opt+6, "BGR32", 5))
                fb_pix_fmt = IPU_PIX_FMT_BGR32;
            else if (!strncmp(opt+6, "ABGR32", 6))
                fb_pix_fmt = IPU_PIX_FMT_ABGR32;
            else if (!strncmp(opt+6, "RGB565", 6))
                fb_pix_fmt = IPU_PIX_FMT_RGB565;

            if (fb_pix_fmt) {
                pixfmt_to_var(fb_pix_fmt, &fbi->var);
                pdata->default_bpp =
                    fbi->var.bits_per_pixel;
            }
        } else if (!strncmp(opt, "int_clock", 7)) {
            pdata->int_clock = true;
            continue;
        } else if (!strncmp(opt, "bpp=", 4)) {
            /* bpp 设置不能覆盖 fbpix 设置 */
            if (fb_pix_fmt)
                continue;

            pdata->default_bpp =
                strtoul(opt + 4, NULL, 0);

            fb_pix_fmt = bpp_to_pixfmt(pdata->default_bpp);

            if (fb_pix_fmt)
                pixfmt_to_var(fb_pix_fmt, &fbi->var);
        } else
            fb_mode_str = opt;
    }

    vmm_free(options_save);

    if (fb_mode_str)
        pdata->mode_str = fb_mode_str;

    return 0;
}
#endif /* 0 */

/**
 * @brief 注册帧缓冲：命名、建立模式表、申请中断并按需初始化硬件
 *
 * @details 按 @c ipu_di 生成 fix.id（0 为 "DISP3 BG"，1 为
 *           "DISP3 BG - DI1"，其它视为覆盖层 "DISP3 FG"，其中的数字随
 *           @c ipu_id 递增）。随后校验并修正 var、刷新 fix、把当前模式
 *           加入模式表；依次申请并禁用 EOF、NFACK 中断，alpha 中断号有效
 *           时再申请 alpha 中断。非 late init 时强制 @c fb_set_var，需要
 *           时再 @c fb_blank 开屏；late init 时只重建通道并直接使能。
 *           最后 @c fb_register。任一步失败时从 err5 到 err0 逐级释放已
 *           申请的中断并返回错误码。
 *
 * @param[in,out] fbi 帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_BUSY 表示中断注册失败；其余为
 *         @c fb_set_var、@c fb_blank 或 @c fb_register 的错误码
 */
static int mxcfb_register(struct frame_buffer_info *fbi)
{
    struct mxcframe_buffer_info *mxcfbi = (struct mxcframe_buffer_info *)fbi->par;
    struct fb_videomode          m;
    int                          ret      = 0;
    char                         bg0_id[] = "DISP3 BG";
    char                         bg1_id[] = "DISP3 BG - DI1";
    char                         fg_id[]  = "DISP3 FG";

    if (mxcfbi->ipu_di == 0) {
        bg0_id[4] += mxcfbi->ipu_id;
        strcpy(fbi->fix.id, bg0_id);
    } else if (mxcfbi->ipu_di == 1) {
        bg1_id[4] += mxcfbi->ipu_id;
        strcpy(fbi->fix.id, bg1_id);
    } else { /* 覆盖层 */
        fg_id[4] += mxcfbi->ipu_id;
        strcpy(fbi->fix.id, fg_id);
    }

    mxcfb_check_var(&fbi->var, fbi);

    mxcfb_set_fix(fbi);

    /* 把首个模式加入 fbi 的模式表。 */
    if (!fbi->modelist.next || !fbi->modelist.prev) {
        INIT_LIST_HEAD(&fbi->modelist);
    }

    frame_buffer_var_to_videomode(&m, &fbi->var);
    fb_add_videomode(&m, &fbi->modelist);

    if (ipu_request_irq(mxcfbi->ipu, mxcfbi->ipu_ch_irq, mxcfb_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi) != 0) {
        dev_err(&fbi->dev, "Error registering EOF irq handler.\n");
        ret = VMM_ERR_BUSY;
        goto err0;
    }

    ipu_disable_irq(mxcfbi->ipu, mxcfbi->ipu_ch_irq);

    if (ipu_request_irq(mxcfbi->ipu, mxcfbi->ipu_ch_nf_irq, mxcfb_nf_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi) != 0) {
        dev_err(&fbi->dev, "Error registering NFACK irq handler.\n");
        ret = VMM_ERR_BUSY;
        goto err1;
    }

    ipu_disable_irq(mxcfbi->ipu, mxcfbi->ipu_ch_nf_irq);

    if (mxcfbi->ipu_alp_ch_irq != -1) {
        if (ipu_request_irq(mxcfbi->ipu, mxcfbi->ipu_alp_ch_irq, mxcfb_alpha_irq_handler, IPU_IRQF_ONESHOT, MXCFB_NAME, fbi) != 0) {
            dev_err(
                &fbi->dev, "Error registering alpha irq "
                           "handler.\n");
            ret = VMM_ERR_BUSY;
            goto err2;
        }
    }

    if (!mxcfbi->late_init) {
        fbi->var.activate |= FB_ACTIVATE_FORCE;
        console_lock();
        fbi->flags |= FBINFO_MISC_USEREVENT;
        ret = fb_set_var(fbi, &fbi->var);
        fbi->flags &= ~FBINFO_MISC_USEREVENT;
        console_unlock();

        if (ret < 0) {
            dev_err(&fbi->dev, "Error fb_set_var ret:%d\n", ret);
            goto err3;
        }

        if (mxcfbi->next_blank == FB_BLANK_UNBLANK) {
            console_lock();
            ret = fb_blank(fbi, FB_BLANK_UNBLANK);
            console_unlock();

            if (ret < 0) {
                dev_err(&fbi->dev, "Error fb_blank ret:%d\n", ret);
                goto err4;
            }
        }
    } else {
        /*
         * 即使 bootloader 已完成配置也再设置一次通道，
         * 这样 set_par() 才能干净地停止通道并重新初始化。
         */
        if (mxcfbi->next_blank == FB_BLANK_UNBLANK) {
            console_lock();
            _setup_disp_channel1(fbi);
            ipu_enable_channel(mxcfbi->ipu, mxcfbi->ipu_ch);
            console_unlock();
        }
    }

    ret = fb_register(fbi);

    if (ret < 0) {
        goto err5;
    }

    return ret;
err5:

    if (mxcfbi->next_blank == FB_BLANK_UNBLANK) {
        console_lock();

        if (!mxcfbi->late_init) {
            fb_blank(fbi, FB_BLANK_POWERDOWN);
        } else {
            ipu_disable_channel(mxcfbi->ipu, mxcfbi->ipu_ch, true);
            ipu_uninit_channel(mxcfbi->ipu, mxcfbi->ipu_ch);
        }

        console_unlock();
    }

err4:
err3:

    if (mxcfbi->ipu_alp_ch_irq != -1) {
        ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_alp_ch_irq, fbi);
    }

err2:
    ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_ch_nf_irq, fbi);
err1:
    ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_ch_irq, fbi);
err0:
    return ret;
}

/**
 * @brief 注销帧缓冲并释放其占用的中断
 *
 * @details alpha 中断号有效时释放 alpha 中断，EOF 与 NFACK 中断号非 0 时
 *           分别释放，最后调用 @c fb_unregister。
 *
 * @param[in] fbi 帧缓冲设备
 */
static void mxcfb_unregister(struct frame_buffer_info *fbi)
{
    struct mxcframe_buffer_info *mxcfbi = (struct mxcframe_buffer_info *)fbi->par;

    if (mxcfbi->ipu_alp_ch_irq != -1) {
        ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_alp_ch_irq, fbi);
    }

    if (mxcfbi->ipu_ch_irq) {
        ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_ch_irq, fbi);
    }

    if (mxcfbi->ipu_ch_nf_irq) {
        ipu_free_irq(mxcfbi->ipu, mxcfbi->ipu_ch_nf_irq, fbi);
    }

    fb_unregister(fbi);
}

/**
 * @brief 创建并与背景帧缓冲绑定覆盖层帧缓冲
 *
 * @details 先初始化覆盖层帧缓冲结构，取得与背景层相同的 IPU，填充 FG 的
 *           EOF/NFACK/alpha 中断号、@c MEM_FG_SYNC 通道、-1 的 DI 号，
 *           复制 DI 像素格式并把初始消隐状态置为
 *           @c FB_BLANK_POWERDOWN；用 240x320 作为临时分辨率。若同时给出
 *           @p start 与 @p size，则直接采用该显存并做宿主地址映射。随后
 *           注册覆盖层并把句柄记入背景层私有区。失败时释放帧缓冲结构。
 *
 * @param[in] dev 设备
 * @param[in,out] fbi_bg 背景帧缓冲
 * @param[in] start 预留显存物理起始地址，0 表示不预置
 * @param[in] size 预留显存长度，0 表示不预置
 *
 * @return 0 表示成功；@c VMM_ERR_NOMEM 表示结构分配失败；
 *         @c VMM_ERR_NODEV 表示取 IPU 失败；其余为注册失败的错误码
 */
static int mxcfb_setup_overlay(vmm_device_t *dev, struct frame_buffer_info *fbi_bg, virtual_addr_t start, virtual_size_t size)
{
    struct frame_buffer_info    *ovfbi;
    struct mxcframe_buffer_info *mxcfbi_bg = (struct mxcframe_buffer_info *)fbi_bg->par;
    struct mxcframe_buffer_info *mxcfbi_fg;
    int                          ret = 0;

    ovfbi                            = mxcfb_init_fbinfo(dev, &mxcfb_ops);

    if (!ovfbi) {
        ret = VMM_ERR_NOMEM;
        goto init_ovfbinfo_failed;
    }

    mxcfbi_fg      = (struct mxcframe_buffer_info *)ovfbi->par;

    mxcfbi_fg->ipu = ipu_get_soc(mxcfbi_bg->ipu_id);

    if (VMM_IS_ERR_OR_NULL(mxcfbi_fg->ipu)) {
        ret = VMM_ERR_NODEV;
        goto get_ipu_failed;
    }

    mxcfbi_fg->ipu_id         = mxcfbi_bg->ipu_id;
    mxcfbi_fg->ipu_ch_irq     = IPU_IRQ_FG_SYNC_EOF;
    mxcfbi_fg->ipu_ch_nf_irq  = IPU_IRQ_FG_SYNC_NFACK;
    mxcfbi_fg->ipu_alp_ch_irq = IPU_IRQ_FG_ALPHA_SYNC_EOF;
    mxcfbi_fg->ipu_ch         = MEM_FG_SYNC;
    mxcfbi_fg->ipu_di         = -1;
    mxcfbi_fg->ipu_di_pix_fmt = mxcfbi_bg->ipu_di_pix_fmt;
    mxcfbi_fg->overlay        = true;
    mxcfbi_fg->cur_blank = mxcfbi_fg->next_blank = FB_BLANK_POWERDOWN;

    /* 真实面板配置前先使用临时值 */
    ovfbi->var.xres                              = 240;
    ovfbi->var.yres                              = 320;

    if (start && size) {
        ovfbi->fix.smem_len   = size;
        ovfbi->fix.smem_start = start;
        ovfbi->screen_base    = (char *)vmm_host_iomap(ovfbi->fix.smem_start, ovfbi->fix.smem_len);
    }

    ret = mxcfb_register(ovfbi);

    if (ret < 0) {
        goto register_ov_failed;
    }

    mxcfbi_bg->ovfbi = ovfbi;

    return ret;

register_ov_failed:
get_ipu_failed:
    fb_dealloc_cmap(&ovfbi->cmap);
    framebuffer_release(ovfbi);
init_ovfbinfo_failed:
    return ret;
}

/**
 * @brief 注销并释放覆盖层帧缓冲
 *
 * @details 注销覆盖层、释放其颜色表并释放帧缓冲结构。
 *
 * @param[in] fbi_bg 背景帧缓冲
 */
static void mxcfb_unsetup_overlay(struct frame_buffer_info *fbi_bg)
{
    struct mxcframe_buffer_info *mxcfbi_bg = (struct mxcframe_buffer_info *)fbi_bg->par;
    struct frame_buffer_info    *ovfbi     = mxcfbi_bg->ovfbi;

    mxcfb_unregister(ovfbi);

    if (&ovfbi->cmap) {
        fb_dealloc_cmap(&ovfbi->cmap);
    }

    framebuffer_release(ovfbi);
}

static bool ipu_usage[2][2];

/**
 * @brief 占用指定 IPU 的 DI 资源
 *
 * @details @c ipu_usage[@p ipu][@p di] 已被占用时返回 @c VMM_ERR_BUSY，
 *           否则置为已占用并返回 0。
 *
 * @param[in] ipu IPU 编号
 * @param[in] di DI 号
 *
 * @return 0 表示占用成功；@c VMM_ERR_BUSY 表示已被占用
 *
 * @note 属代码现状，本批仅登记不改：@c ipu_usage 为 2x2 数组，函数未
 *       校验 @p ipu 与 @p di 的范围，越界值会造成数组越界访问。
 *       属代码现状，本批仅登记不改。
 */
static int ipu_test_set_usage(int ipu, int di)
{
    if (ipu_usage[ipu][di]) {
        return VMM_ERR_BUSY;
    } else {
        ipu_usage[ipu][di] = true;
    }

    return 0;
}

/**
 * @brief 释放指定 IPU 的 DI 资源
 *
 * @details 把 @c ipu_usage[@p ipu][@p di] 置为未占用。
 *
 * @param[in] ipu IPU 编号
 * @param[in] di DI 号
 */
static void ipu_clear_usage(int ipu, int di)
{
    ipu_usage[ipu][di] = false;
}

/**
 * @brief 从设备树读取帧缓冲平台数据
 *
 * @details 依次读取字符串属性 "disp_dev"、"mode_str"、
 *           "interface_pix_fmt" 与整数属性 "default_bpp"、"int_clock"、
 *           "late_init"，任一项失败即打印调试信息并返回该错误码。接口
 *           格式字符串映射为 @c IPU_PIX_FMT_* 常量，无法识别时返回
 *           @c VMM_ERR_NOENT；设备名按目标缓冲区长度截断并补 0，模式串
 *           以指针方式保存（不复制内容），其余字段直接赋值。
 *
 * @param[in] dev 设备
 * @param[out] plat_data 待填写的平台数据
 *
 * @return 0 表示成功；负的错误码表示属性读取或格式映射失败
 */
static int mxcfb_get_of_property(vmm_device_t *dev, struct ipuv3_fb_platform_data *plat_data)
{
    vmm_device_tree_node_t *np = dev->of_node;
    const char             *disp_dev;
    const char             *mode_str;
    const char             *pixfmt;
    int                     err;
    int                     len;
    uint32_t                bpp, int_clock;
    uint32_t                late_init;

    err = vmm_device_tree_read_string(np, "disp_dev", &disp_dev);

    if (err < 0) {
        dev_dbg(dev, "get of property disp_dev fail\n");
        return err;
    }

    err = vmm_device_tree_read_string(np, "mode_str", &mode_str);

    if (err < 0) {
        dev_dbg(dev, "get of property mode_str fail\n");
        return err;
    }

    err = vmm_device_tree_read_string(np, "interface_pix_fmt", &pixfmt);

    if (err) {
        dev_dbg(dev, "get of property pix fmt fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "default_bpp", &bpp);

    if (err) {
        dev_dbg(dev, "get of property bpp fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "int_clock", &int_clock);

    if (err) {
        dev_dbg(dev, "get of property int_clock fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "late_init", &late_init);

    if (err) {
        dev_dbg(dev, "get of property late_init fail\n");
        return err;
    }

    if (!strncmp(pixfmt, "RGB24", 5)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_RGB24;
    } else if (!strncmp(pixfmt, "BGR24", 5)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_BGR24;
    } else if (!strncmp(pixfmt, "GBR24", 5)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_GBR24;
    } else if (!strncmp(pixfmt, "RGB565", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_RGB565;
    } else if (!strncmp(pixfmt, "RGB666", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_RGB666;
    } else if (!strncmp(pixfmt, "YUV444", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_YUV444;
    } else if (!strncmp(pixfmt, "LVDS666", 7)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_LVDS666;
    } else if (!strncmp(pixfmt, "YUYV16", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_YUYV;
    } else if (!strncmp(pixfmt, "UYVY16", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_UYVY;
    } else if (!strncmp(pixfmt, "YVYU16", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_YVYU;
    } else if (!strncmp(pixfmt, "VYUY16", 6)) {
        plat_data->interface_pix_fmt = IPU_PIX_FMT_VYUY;
    } else {
        dev_err(dev, "err interface_pix_fmt!\n");
        return VMM_ERR_NOENT;
    }

    len = min(sizeof(plat_data->disp_dev) - 1, strlen(disp_dev));
    memcpy(plat_data->disp_dev, disp_dev, len);
    plat_data->disp_dev[len] = '\0';
    plat_data->mode_str      = (char *)mode_str;
    plat_data->default_bpp   = bpp;
    plat_data->int_clock     = (bool)int_clock;
    plat_data->late_init     = (bool)late_init;
    return err;
}

/**
 * @brief 帧缓冲驱动探测：解析设备树、初始化并注册帧缓冲
 *
 * @details 先分配平台数据并读取设备树；初始化帧缓冲结构，记录内部时钟、
 *           late init 与首次 set_par 标志，绑定显示驱动并占用 IPU/DI
 *           资源，调用显示驱动的 @c post_init。若设备树给出第 0 段寄存器
 *           区域，则直接把它当作显存并做宿主映射，非 late init 时清零。
 *           取得 IPU 后按该 IPU 是否已被占用选择角色：首个使用者使用
 *           @c MEM_BG_SYNC 与 BG 中断（仅当系统只有一个帧缓冲时默认开
 *           屏），注册后设置全局 alpha 与颜色键，再用第 1 段区域建立覆盖
 *           层；后续使用者使用 @c MEM_DC_SYNC 与 DC 中断，初始关屏。
 *           成功后把帧缓冲指针保存到设备私有数据。
 *
 * @param[in] dev 设备
 *
 * @return 0 表示成功；@c VMM_ERR_NOMEM、@c VMM_ERR_NODEV、
 *         @c VMM_ERR_BUSY 及注册失败的错误码表示具体失败原因
 */
static int mxcfb_probe(vmm_device_t *dev)
{
    struct ipuv3_fb_platform_data *plat_data;
    struct frame_buffer_info      *fbi;
    struct mxcframe_buffer_info   *mxcfbi;
    virtual_addr_t                 start = 0;
    virtual_size_t                 size  = 0;
    int                            ret   = 0;

    dev_dbg(dev, "%s enter\n", __func__);
#if 0
    pdev->id = of_alias_get_id(dev->of_node, "mxcfb");

    if (pdev->id < 0) {
        dev_err(&pdev->dev, "can not get alias id\n");
        return pdev->id;
    }

#endif /* 0 */

    plat_data = vmm_devm_zalloc(dev, sizeof(struct ipuv3_fb_platform_data));

    if (!plat_data) {
        return VMM_ERR_NOMEM;
    }

    ret = mxcfb_get_of_property(dev, plat_data);

    if (ret < 0) {
        dev_err(dev, "get mxcfb of property fail\n");
        return ret;
    }

    /* 初始化帧缓冲结构 */
    fbi = mxcfb_init_fbinfo(dev, &mxcfb_ops);

    if (!fbi) {
        ret = VMM_ERR_NOMEM;
        goto init_fbinfo_failed;
    }

#if 0
    ret = mxcfb_option_setup(dev, fbi);

    if (ret)
        goto get_fb_option_failed;

#endif /* 0 */

    mxcfbi                = (struct mxcframe_buffer_info *)fbi->par;
    mxcfbi->pdata         = plat_data;
    mxcfbi->ipu_int_clock = plat_data->int_clock;
    mxcfbi->late_init     = plat_data->late_init;
    mxcfbi->first_set_par = true;
    ret                   = mxcfb_dispdrv_init(dev, fbi);

    if (ret < 0) {
        goto init_dispdrv_failed;
    }

    ret = ipu_test_set_usage(mxcfbi->ipu_id, mxcfbi->ipu_di);

    if (ret < 0) {
        dev_err(dev, "ipu%d-di%d already in use\n", mxcfbi->ipu_id, mxcfbi->ipu_di);
        goto ipu_in_busy;
    }

    if (mxcfbi->dispdrv->drv->post_init) {
        ret = mxcfbi->dispdrv->drv->post_init(mxcfbi->dispdrv, mxcfbi->ipu_id, mxcfbi->ipu_di);

        if (ret < 0) {
            dev_err(dev, "post init failed\n");
            goto post_init_failed;
        }
    }

    if (VMM_OK != vmm_device_tree_regsize(dev->of_node, &size, 0)) {
        size = 0;
    }

    if (VMM_OK != vmm_device_tree_regaddr(dev->of_node, &start, 0)) {
        start = 0;
    }

    if (start && size) {
        fbi->fix.smem_len   = size;
        fbi->fix.smem_start = start;
        fbi->screen_base    = (char *)vmm_host_iomap(fbi->fix.smem_start, fbi->fix.smem_len);

        /* 保留 bootloader 已绘制的内容，不清屏。 */
        if (!mxcfbi->late_init) {
            memset(fbi->screen_base, 0, fbi->fix.smem_len);
        }
    }

    mxcfbi->ipu = ipu_get_soc(mxcfbi->ipu_id);

    if (VMM_IS_ERR_OR_NULL(mxcfbi->ipu)) {
        ret = VMM_ERR_NODEV;
        goto get_ipu_failed;
    }

    /* 首个使用者使用带 alpha 功能的 DP 通道 */
    if (!g_dp_in_use[mxcfbi->ipu_id]) {
        mxcfbi->ipu_ch_irq     = IPU_IRQ_BG_SYNC_EOF;
        mxcfbi->ipu_ch_nf_irq  = IPU_IRQ_BG_SYNC_NFACK;
        mxcfbi->ipu_alp_ch_irq = IPU_IRQ_BG_ALPHA_SYNC_EOF;
        mxcfbi->ipu_ch         = MEM_BG_SYNC;

        /* 默认只让主帧缓冲开屏 */
        if (fb_count() == 1) {
            mxcfbi->cur_blank = mxcfbi->next_blank = FB_BLANK_UNBLANK;
        } else {
            mxcfbi->cur_blank = mxcfbi->next_blank = FB_BLANK_POWERDOWN;
        }

        ret = mxcfb_register(fbi);

        if (ret < 0) {
            goto mxcfb_register_failed;
        }

        ipu_disp_set_global_alpha(mxcfbi->ipu, mxcfbi->ipu_ch, true, 0x80);
        ipu_disp_set_color_key(mxcfbi->ipu, mxcfbi->ipu_ch, false, 0);

        if (VMM_OK != vmm_device_tree_regsize(dev->of_node, &size, 1)) {
            size = 0;
        }

        if (VMM_OK != vmm_device_tree_regaddr(dev->of_node, &start, 1)) {
            start = 0;
        }

        ret = mxcfb_setup_overlay(dev, fbi, start, size);

        if (ret < 0) {
            mxcfb_unregister(fbi);
            goto mxcfb_setupoverlay_failed;
        }

        g_dp_in_use[mxcfbi->ipu_id] = true;

#if 0
        ret = device_create_file(mxcfbi->ovfbi->dev,
                                 &dev_attr_fsl_disp_property);

        if (ret)
            dev_err(mxcfbi->ovfbi->dev, "Error %d on creating "
                    "file for disp property\n",
                    ret);

        ret = device_create_file(mxcfbi->ovfbi->dev,
                                 &dev_attr_fsl_disp_dev_property);

        if (ret)
            dev_err(mxcfbi->ovfbi->dev, "Error %d on creating "
                    "file for disp device "
                    "propety\n", ret);

#endif /* 0 */
    } else {
        mxcfbi->ipu_ch_irq     = IPU_IRQ_DC_SYNC_EOF;
        mxcfbi->ipu_ch_nf_irq  = IPU_IRQ_DC_SYNC_NFACK;
        mxcfbi->ipu_alp_ch_irq = -1;
        mxcfbi->ipu_ch         = MEM_DC_SYNC;
        mxcfbi->cur_blank = mxcfbi->next_blank = FB_BLANK_POWERDOWN;

        ret                                    = mxcfb_register(fbi);

        if (ret < 0) {
            goto mxcfb_register_failed;
        }
    }

    vmm_device_driver_set_data(dev, fbi);

#if 0
    ret = device_create_file(&fbi->dev, &dev_attr_fsl_disp_property);

    if (ret)
        dev_err(dev, "Error %d on creating file for disp "
                "property\n", ret);

    ret = device_create_file(&fbi->dev, &dev_attr_fsl_disp_dev_property);

    if (ret)
        dev_err(dev, "Error %d on creating file for disp "
                " device propety\n", ret);

#endif /* 0 */

    return 0;

mxcfb_setupoverlay_failed:
mxcfb_register_failed:
get_ipu_failed:
post_init_failed:
    ipu_clear_usage(mxcfbi->ipu_id, mxcfbi->ipu_di);
ipu_in_busy:
init_dispdrv_failed:
    fb_dealloc_cmap(&fbi->cmap);
    framebuffer_release(fbi);
#if 0
get_fb_option_failed:
#endif /* 0 */
init_fbinfo_failed:
    return ret;
}

/**
 * @brief 卸载帧缓冲：关屏、注销并释放全部资源
 *
 * @details 先以 @c FB_BLANK_POWERDOWN 关屏、注销帧缓冲并释放显存；存在
 *           覆盖层时同样关屏、注销并释放其显存；随后释放 IPU/DI 占用、
 *           颜色表与帧缓冲结构。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 *
 * @note 属代码现状，本批仅登记不改：@c mxc_fbi 在判空之前就由
 *       @c fbi->par 取得，@p dev 未绑定数据时会对空指针解引用。
 *       属代码现状，本批仅登记不改。
 */
static int mxcfb_remove(vmm_device_t *dev)
{
    struct frame_buffer_info    *fbi     = vmm_device_driver_get_data(dev);
    struct mxcframe_buffer_info *mxc_fbi = fbi->par;

    if (!fbi) {
        return 0;
    }

#if 0
    device_remove_file(&fbi->dev, &dev_attr_fsl_disp_dev_property);
    device_remove_file(&fbi->dev, &dev_attr_fsl_disp_property);
#endif /* 0 */
    mxcfb_blank(FB_BLANK_POWERDOWN, fbi);
    mxcfb_unregister(fbi);
    mxcfb_unmap_video_memory(fbi);

    if (mxc_fbi->ovfbi) {
#if 0
        device_remove_file(mxc_fbi->ovfbi->dev,
                           &dev_attr_fsl_disp_dev_property);
        device_remove_file(mxc_fbi->ovfbi->dev,
                           &dev_attr_fsl_disp_property);
#endif /* 0 */
        mxcfb_blank(FB_BLANK_POWERDOWN, mxc_fbi->ovfbi);
        mxcfb_unsetup_overlay(fbi);
        mxcfb_unmap_video_memory(mxc_fbi->ovfbi);
    }

    ipu_clear_usage(mxc_fbi->ipu_id, mxc_fbi->ipu_di);

    if (&fbi->cmap) {
        fb_dealloc_cmap(&fbi->cmap);
    }

    framebuffer_release(fbi);
    return 0;
}

static const struct vmm_device_tree_nodeid imx_mxcfb_device_tree_ids[] = {{.compatible = "fsl,mxc_sdc_fb"}, {/* 结束标记 */}};

/*!
 * 该结构保存驱动名称、匹配表以及探测与移除回调。
 */
static vmm_driver_t mxcfb_driver                                       = {
                                          .name        = MXCFB_NAME,
                                          .match_table = imx_mxcfb_device_tree_ids,
                                          .probe       = mxcfb_probe,
                                          .remove      = mxcfb_remove,
#if 0
    .suspend = mxcfb_suspend,
    .resume = mxcfb_resume,
#endif /* 0 */
};

/**
 * @brief 模块初始化入口：注册帧缓冲驱动
 *
 * @details 调用 @c vmm_device_driver_register_driver 注册
 *           @c mxcfb_driver。
 *
 * @return 注册结果，0 表示成功
 */
int __init mxcfb_init(void)
{
    return vmm_device_driver_register_driver(&mxcfb_driver);
}

/**
 * @brief 模块退出入口：注销帧缓冲驱动
 *
 * @details 调用 @c vmm_device_driver_unregister_driver 注销
 *           @c mxcfb_driver。
 */
void mxcfb_exit(void)
{
    vmm_device_driver_unregister_driver(&mxcfb_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
