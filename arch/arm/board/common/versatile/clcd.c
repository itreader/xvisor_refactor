/**
 * @file clcd.c
 * @brief Versatile 平台 CLCD 面板预设表与帧缓冲显存管理
 *
 * @details 提供 Versatile/RealView 开发板常用的几组预置显示面板（VGA、XVGA、
 *          两块 Sanyo 小屏、一块 Epson 小屏）的时序参数与 CLCD 寄存器配置，
 *          其中 tim2 字段取 linux/amba/clcd.h 的 TIM2_* 位（TIM2_BCD 为使能
 *          内部位时钟分频，TIM2_IPC 为反转像素时钟，TIM2_IVS/TIM2_IHS 为反转
 *          场/行同步），cntl 字段取 CNTL_* 位（CNTL_LCDTFT 选择 TFT 面板、
 *          CNTL_BGR 交换红蓝通道、CNTL_LCDVCOMP(1) 设置垂直比较中断），
 *          caps 字段为 CLCD_CAP_* 颜色格式集合。
 *          本文件同时实现面板按名称查表、帧缓冲显存分配或映射（DMA 页或设备树
 *          framebuffer 属性指定的物理内存）以及移除时的显存释放，供 amba-clcd
 *          驱动在 Versatile 平台上回调。
 */

#include <libs/stringlib.h>
#include <linux/amba/bus.h>
#include <linux/amba/clcd.h>
#include <versatile/clcd.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>

/**
 * @brief VGA 640x480@60Hz 面板预设
 *
 * @details 像素时钟周期 39721ps（约 25.17MHz），16bpp TFT，支持 RGB5551、
 *          RGB565 与 RGB888 三种接线格式；width/height 置 -1 表示不约束
 *          物理屏幕尺寸。
 */
static struct clcd_panel vga = {
    .mode =
        {
               .name         = "VGA",
               .refresh      = 60,
               .xres         = 640,
               .yres         = 480,
               .pixclock     = 39721,
               .left_margin  = 40,
               .right_margin = 24,
               .upper_margin = 32,
               .lower_margin = 11,
               .hsync_len    = 96,
               .vsync_len    = 2,
               .sync         = 0,
               .vmode        = FB_VMODE_NONINTERLACED,
               },
    .width  = -1,
    .height = -1,
    .tim2   = TIM2_BCD | TIM2_IPC,
    .cntl   = CNTL_LCDTFT | CNTL_BGR | CNTL_LCDVCOMP(1),
    .caps   = CLCD_CAP_5551 | CLCD_CAP_565 | CLCD_CAP_888,
    .bpp    = 16,
};

/**
 * @brief XVGA 1024x768@60Hz 面板预设
 *
 * @details 像素时钟周期 15748ps（约 63.5MHz），16bpp TFT，颜色格式与 VGA
 *          预设相同。
 */
static struct clcd_panel xvga = {
    .mode =
        {
               .name         = "XVGA",
               .refresh      = 60,
               .xres         = 1024,
               .yres         = 768,
               .pixclock     = 15748,
               .left_margin  = 152,
               .right_margin = 48,
               .upper_margin = 23,
               .lower_margin = 3,
               .hsync_len    = 104,
               .vsync_len    = 4,
               .sync         = 0,
               .vmode        = FB_VMODE_NONINTERLACED,
               },
    .width  = -1,
    .height = -1,
    .tim2   = TIM2_BCD | TIM2_IPC,
    .cntl   = CNTL_LCDTFT | CNTL_BGR | CNTL_LCDVCOMP(1),
    .caps   = CLCD_CAP_5551 | CLCD_CAP_565 | CLCD_CAP_888,
    .bpp    = 16,
};

/**
 * @brief Sanyo TM38QV67A02A 3.8 寸 QVGA 320x240 彩色 TFT 面板预设
 *
 * @details 像素时钟周期 100000ps（10MHz），刷新率标称 116Hz，16bpp 但仅支持
 *          RGB5551 格式；tim2 只使能内部位时钟分频，不反转任何同步信号。
 */
/* Sanyo TM38QV67A02A - 3.8 inch QVGA (320x240) Color TFT */
static struct clcd_panel sanyo_tm38qv67a02a = {
    .mode =
        {
               .name         = "Sanyo TM38QV67A02A",
               .refresh      = 116,
               .xres         = 320,
               .yres         = 240,
               .pixclock     = 100000,
               .left_margin  = 6,
               .right_margin = 6,
               .upper_margin = 5,
               .lower_margin = 5,
               .hsync_len    = 6,
               .vsync_len    = 6,
               .sync         = 0,
               .vmode        = FB_VMODE_NONINTERLACED,
               },
    .width  = -1,
    .height = -1,
    .tim2   = TIM2_BCD,
    .cntl   = CNTL_LCDTFT | CNTL_BGR | CNTL_LCDVCOMP(1),
    .caps   = CLCD_CAP_5551,
    .bpp    = 16,
};

/**
 * @brief Sanyo 2.5 寸 QVGA 竖屏 240x320 彩色 TFT 面板预设
 *
 * @details 像素时钟周期 100000ps（10MHz），刷新率标称 116Hz，仅支持 RGB5551；
 *          行/场同步为高有效，故 tim2 用 TIM2_IVS|TIM2_IHS 反转同步极性，并以
 *          TIM2_IPC 反转像素时钟。
 */
static struct clcd_panel sanyo_2_5_in = {
    .mode =
        {
               .name         = "Sanyo QVGA Portrait",
               .refresh      = 116,
               .xres         = 240,
               .yres         = 320,
               .pixclock     = 100000,
               .left_margin  = 20,
               .right_margin = 10,
               .upper_margin = 2,
               .lower_margin = 2,
               .hsync_len    = 10,
               .vsync_len    = 2,
               .sync         = FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT,
               .vmode        = FB_VMODE_NONINTERLACED,
               },
    .width  = -1,
    .height = -1,
    .tim2   = TIM2_IVS | TIM2_IHS | TIM2_IPC,
    .cntl   = CNTL_LCDTFT | CNTL_BGR | CNTL_LCDVCOMP(1),
    .caps   = CLCD_CAP_5551,
    .bpp    = 16,
};

/**
 * @brief Epson L2F50113T00 2.2 寸 176x220 彩色 TFT 面板预设
 *
 * @details 像素时钟周期 62500ps（16MHz），刷新率标称 390Hz，16bpp 且仅支持
 *          RGB5551 格式。
 */
/* Epson L2F50113T00 - 2.2 inch 176x220 Color TFT */
static struct clcd_panel epson_l2f50113t00 = {
    .mode =
        {
               .name         = "Epson L2F50113T00",
               .refresh      = 390,
               .xres         = 176,
               .yres         = 220,
               .pixclock     = 62500,
               .left_margin  = 3,
               .right_margin = 2,
               .upper_margin = 1,
               .lower_margin = 0,
               .hsync_len    = 3,
               .vsync_len    = 2,
               .sync         = 0,
               .vmode        = FB_VMODE_NONINTERLACED,
               },
    .width  = -1,
    .height = -1,
    .tim2   = TIM2_BCD | TIM2_IPC,
    .cntl   = CNTL_LCDTFT | CNTL_BGR | CNTL_LCDVCOMP(1),
    .caps   = CLCD_CAP_5551,
    .bpp    = 16,
};

/** @brief Versatile 平台内置面板预设表，按 mode.name 顺序线性查找 */
static struct clcd_panel *panels[] = {
    &vga, &xvga, &sanyo_tm38qv67a02a, &sanyo_2_5_in, &epson_l2f50113t00,
};

/**
 * @brief 按名称查找 Versatile CLCD 预置面板
 *
 * @param name 面板模式名称（如 "VGA"、"XVGA" 等）
 *
 * @return 找到时返回对应 clcd_panel 结构指针；未找到时打印提示并返回 NULL
 *
 * @details 在内置 panels 表中逐项比较 mode.name，命中即返回该面板。
 */
struct clcd_panel *versatile_clcd_get_panel(const char *name)
{
    int i;

    for (i = 0; i < array_size(panels); i++) {
        if (strcmp(panels[i]->mode.name, name) == 0) {
            break;
        }
    }

    if (i < array_size(panels)) {
        return panels[i];
    }

    vmm_printf("CLCD: couldn't get parameters for panel %s\n", name);

    return NULL;
}

/**
 * @brief 为 CLCD 帧缓冲设置显存（DMA 或设备树指定内存）
 *
 * @param fb 待初始化的 CLCD 帧缓冲设备
 * @param framesize 帧缓冲所需字节数
 *
 * @return 成功返回 0；节点缺少 of_node 时返回 VMM_ERR_INVALID，
 *         显存分配、地址转换或映射失败时返回相应错误码
 *
 * @details 设备树属性 use_dma 非 0 时按 framesize 分配宿主页作为显存；
 *          否则读取 framebuffer 属性（基址与长度两元素），要求长度不小于
 *          framesize，再对这段物理地址做 iomap。最后将屏幕基址、起始
 *          物理地址与长度写回 fb。
 */
int versatile_clcd_setup_dma(struct clcd_fb *fb, uint64_t framesize)
{
    int             rc;
    uint32_t        use_dma, val[2];
    void           *screen_base;
    uint64_t        smem_len;
    physical_addr_t smem_pa;

    if (!fb->dev->of_node) {
        return VMM_ERR_INVALID;
    }

    if (vmm_device_tree_read_u32(fb->dev->of_node, "use_dma", &use_dma)) {
        use_dma = 0;
    }

    if (use_dma) {
        smem_len    = framesize;

        screen_base = (void *)vmm_host_alloc_pages(VMM_SIZE_TO_PAGE(smem_len), VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE);

        if (!screen_base) {
            vmm_printf("CLCD: unable to alloc framebuffer\n");
            return VMM_ERR_NOMEM;
        }

        rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)screen_base, &smem_pa);

        if (rc) {
            return rc;
        }
    } else {
        rc = vmm_device_tree_read_u32_array(fb->dev->of_node, "framebuffer", val, 2);

        if (rc) {
            return rc;
        }

        smem_pa  = val[0];
        smem_len = val[1];

        if (smem_len < framesize) {
            return VMM_ERR_NOMEM;
        }

        screen_base = (void *)vmm_host_iomap(smem_pa, smem_len);

        if (!screen_base) {
            vmm_printf("CLCD: unable to map framebuffer\n");
            return VMM_ERR_NOMEM;
        }
    }

    fb->fb.screen_base    = screen_base;
    fb->fb.fix.smem_start = smem_pa;
    fb->fb.fix.smem_len   = smem_len;

    return 0;
}

/**
 * @brief 移除 CLCD 时释放其帧缓冲占用的页
 *
 * @param fb 待移除的 CLCD 帧缓冲设备
 *
 * @details 按 fix.smem_len 换算页数后释放 screen_base 处的宿主页。
 */
void versatile_clcd_remove(struct clcd_fb *fb)
{
    vmm_host_free_pages((virtual_addr_t)fb->fb.screen_base, VMM_SIZE_TO_PAGE(fb->fb.fix.smem_len));
}
