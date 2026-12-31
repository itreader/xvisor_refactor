/**
 * @file drivers/video/mxcldb.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2012-2013 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.

 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.

 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 * @file mxcldb.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief This file contains the LDB driver device interface and fops
 * functions.
 */

#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_modules.h>
#include <vmm_notifier.h>
#include <vmm_platform.h>

#include <linux/clk.h>
#include <linux/frame_buffer.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/printk.h>
#include <linux/types.h>
#include <video/ipu_pixfmt.h>

#include <imx-common.h>
#include <mxc_dispdrv.h>

#define MODULE_AUTHOR           "Jimmy Durand Wesolowski"
#define MODULE_DESC             "MXC LDB driver"
#define MODULE_LICENSE          "GPL"
#define MODULE_IPRIORITY        1
#define MODULE_INIT             ldb_init
#define MODULE_EXIT             ldb_uninit

#define readl                   vmm_readl
#define writel                  vmm_writel

#define DISPDRV_LDB             "ldb"

#define LDB_BGREF_RMODE_MASK    0x00008000
#define LDB_BGREF_RMODE_INT     0x00008000
#define LDB_BGREF_RMODE_EXT     0x0

#define LDB_DI1_VS_POL_MASK     0x00000400
#define LDB_DI1_VS_POL_ACT_LOW  0x00000400
#define LDB_DI1_VS_POL_ACT_HIGH 0x0
#define LDB_DI0_VS_POL_MASK     0x00000200
#define LDB_DI0_VS_POL_ACT_LOW  0x00000200
#define LDB_DI0_VS_POL_ACT_HIGH 0x0

#define LDB_BIT_MAP_CH1_MASK    0x00000100
#define LDB_BIT_MAP_CH1_JEIDA   0x00000100
#define LDB_BIT_MAP_CH1_SPWG    0x0
#define LDB_BIT_MAP_CH0_MASK    0x00000040
#define LDB_BIT_MAP_CH0_JEIDA   0x00000040
#define LDB_BIT_MAP_CH0_SPWG    0x0

#define LDB_DATA_WIDTH_CH1_MASK 0x00000080
#define LDB_DATA_WIDTH_CH1_24   0x00000080
#define LDB_DATA_WIDTH_CH1_18   0x0
#define LDB_DATA_WIDTH_CH0_MASK 0x00000020
#define LDB_DATA_WIDTH_CH0_24   0x00000020
#define LDB_DATA_WIDTH_CH0_18   0x0

#define LDB_CH1_MODE_MASK       0x0000000C
#define LDB_CH1_MODE_EN_TO_DI1  0x0000000C
#define LDB_CH1_MODE_EN_TO_DI0  0x00000004
#define LDB_CH1_MODE_DISABLE    0x0
#define LDB_CH0_MODE_MASK       0x00000003
#define LDB_CH0_MODE_EN_TO_DI1  0x00000003
#define LDB_CH0_MODE_EN_TO_DI0  0x00000001
#define LDB_CH0_MODE_DISABLE    0x0

#define LDB_SPLIT_MODE_EN       0x00000010

#define LDB_CH0_MASKS           LDB_CH0_MODE_MASK | LDB_DATA_WIDTH_CH0_MASK | LDB_BIT_MAP_CH0_MASK
#define LDB_CH1_MASKS           LDB_CH1_MODE_MASK | LDB_DATA_WIDTH_CH1_MASK | LDB_BIT_MAP_CH1_MASK

enum {
    IMX6_LDB,
};

enum {
    LDB_IMX6 = 1,
};

struct fsl_mxc_ldb_platform_data {
    int      devtype;
    uint32_t ext_ref;
#define LDB_SPL_DI0 1
#define LDB_SPL_DI1 2
#define LDB_DUL_DI0 3
#define LDB_DUL_DI1 4
#define LDB_SIN0    5
#define LDB_SIN1    6
#define LDB_SEP0    7
#define LDB_SEP1    8
    int mode;
    int ipu_id;
    int disp_id;

    /*only work for separate mode*/
    int sec_ipu_id;
    int sec_disp_id;
};

struct ldb_data {
    vmm_device_t                     *dev;
    struct fsl_mxc_ldb_platform_data *plat_data;
    struct mxc_dispdrv_handle        *disp_ldb;
    uint32_t                         *reg;
    uint32_t                         *control_reg;
    uint32_t                         *gpr3_reg;
    uint32_t                          control_reg_data;
    struct regulator                 *lvds_bg_reg;
    int                               mode;
    bool                              inited;

    struct ldb_setting {
        struct clk *di_clock;
        struct clk *ldb_di_clock;
        struct clk *div_3_5_clock;
        struct clk *div_sel_clock;
        bool        active;
        bool        clock_en;
        int         ipu;
        int         di;
        uint32_t    ch_mask;
        uint32_t    ch_val;
    } setting[2];

    vmm_notifier_block_t nb;
};

static int g_ldb_mode;

static struct fb_videomode ldb_modedb[] = {
    {
     "LDB-WXGA",             60,
     1280,      800,
     14065,         40,
     40,    10,
     3,    80,
     10, 0,
     FB_VMODE_NONINTERLACED, FB_MODE_IS_DETAILED,
     },
    {
     "LDB-XGA",                      60,
     1024, 768,
     15385,          220,
     40, 21,
     7,   60,
     10,  0,
     FB_VMODE_NONINTERLACED,                     FB_MODE_IS_DETAILED,
     },
    {
     "LDB-1080P60", 60,
     1920,         1080,
     7692, 100,
     40,  30,
     3, 10,
     2, 0,
     FB_VMODE_NONINTERLACED,                      FB_MODE_IS_DETAILED,
     },
};

static int ldb_modedb_sz = ARRAY_SIZE(ldb_modedb);

/**
 * @brief 判断平台数据是否描述 i.MX6 的 LDB 变体
 *
 * @details 仅比较 @c devtype 与枚举值 @c LDB_IMX6（数值 1），不区分
 *          i.MX6Q/DL 等具体型号。
 *
 * @param[in] plat_data LDB 平台数据
 *
 * @return 非 0 表示为 i.MX6 LDB，0 表示其它变体
 */

static inline int is_imx6_ldb(struct fsl_mxc_ldb_platform_data *plat_data)
{
    return (plat_data->devtype == LDB_IMX6);
}

/**
 * @brief 由 IPU 像素格式得到每种颜色的位宽
 *
 * @details RGB/BGR888 返回 24；RGB/BGR666 与 LVDS666 返回 18（每通道 6 位）；
 *          其它格式返回 0。该值用于决定 LDB 通道按 24 位还是 18 位接收数据。
 *
 * @param[in] pixel_fmt IPU 像素格式（@c IPU_PIX_FMT_xxx）
 *
 * @return 24、18 或 0（不支持的格式）
 */

static int bits_per_pixel(int pixel_fmt)
{
    switch (pixel_fmt) {
        case IPU_PIX_FMT_BGR24:
        case IPU_PIX_FMT_RGB24:
            return 24;
            break;

        case IPU_PIX_FMT_BGR666:
        case IPU_PIX_FMT_RGB666:
        case IPU_PIX_FMT_LVDS666:
            return 18;
            break;

        default:
            break;
    }

    return 0;
}

/**
 * @brief 判断像素格式是否为 LDB 可接受的输入格式
 *
 * @details 接受 RGB24、BGR24、LVDS666、RGB666、BGR666 共五种格式，
 *          与 @c ldb_disp_init 的默认回退格式保持一致。
 *
 * @param[in] pixel_fmt IPU 像素格式
 *
 * @return 非 0 表示有效，0 表示无效
 */

static int valid_mode(int pixel_fmt)
{
    return (
        (pixel_fmt == IPU_PIX_FMT_RGB24) || (pixel_fmt == IPU_PIX_FMT_BGR24) || (pixel_fmt == IPU_PIX_FMT_LVDS666) ||
        (pixel_fmt == IPU_PIX_FMT_RGB666) || (pixel_fmt == IPU_PIX_FMT_BGR666));
}

/**
 * @brief 把设备树中的模式字符串解析为内部模式编号
 *
 * @details 映射关系：spl0/spl1（split 模式，经 DI0/DI1 输出到两个 LVDS
 *          通道）、dul0/dul1（dual 模式，两通道内容相同）、sin0/sin1
 *          （single 模式，仅单通道）、sep0/sep1（separate 模式，两路独立
 *          显示）。字符串比较区分大小写，未知字符串返回 @c -EINVAL。
 *
 * @param[in] mode 模式字符串
 *
 * @return 对应的 @c LDB_xxx 模式编号，或 @c -EINVAL
 */

static int parse_ldb_mode(char *mode)
{
    int ldb_mode;

    if (!strcmp(mode, "spl0")) {
        ldb_mode = LDB_SPL_DI0;
    } else if (!strcmp(mode, "spl1")) {
        ldb_mode = LDB_SPL_DI1;
    } else if (!strcmp(mode, "dul0")) {
        ldb_mode = LDB_DUL_DI0;
    } else if (!strcmp(mode, "dul1")) {
        ldb_mode = LDB_DUL_DI1;
    } else if (!strcmp(mode, "sin0")) {
        ldb_mode = LDB_SIN0;
    } else if (!strcmp(mode, "sin1")) {
        ldb_mode = LDB_SIN1;
    } else if (!strcmp(mode, "sep0")) {
        ldb_mode = LDB_SEP0;
    } else if (!strcmp(mode, "sep1")) {
        ldb_mode = LDB_SEP1;
    } else {
        ldb_mode = -EINVAL;
    }

    return ldb_mode;
}

#if 0
#ifndef MODULE
/**
 * @brief 解析内核命令行 “ldb=” 参数并写入全局模式
 *
 * @details 该函数整体位于 @c “#if 0” 块内，当前构建不会编译，仅保留
 *          历史的内核命令行配置方式；运行时模式统一来自设备树。若解析
 *          成功则返回 1（表示参数已被消费），解析失败返回 0。
 *
 * @param[in] options “ldb=” 之后的参数字符串
 *
 * @return 解析成功返回 1，失败返回 0
 */
static int __init ldb_setup(char *options)
{
    g_ldb_mode = parse_ldb_mode(options);
    return (g_ldb_mode < 0) ? 0 : 1;
}
__setup("ldb=", ldb_setup);
#endif
#endif /* 0 */

/**
 * @brief 从设备树读取 LDB 的全部配置属性
 *
 * @details 依次读取必需属性 mode（字符串）、ext_ref、ipu_id、disp_id、
 *          sec_ipu_id、sec_disp_id；任一缺失立即返回该次读取的错误码。
 *          全部存在时把数值写入平台数据，并用 @c parse_ldb_mode 解析
 *          mode 字符串。注意解析结果即使为 @c -EINVAL 也会被直接写入
 *          @c plat_data->mode，本函数不校验其合法性。
 *
 * @param[in] dev LDB 设备，提供设备树节点
 * @param[out] plat_data 待填充的平台数据
 *
 * @return 0 表示全部属性读取成功；否则为设备树读取的错误码
 */

static int ldb_get_of_property(vmm_device_t *dev, struct fsl_mxc_ldb_platform_data *plat_data)
{
    vmm_device_tree_node_t *np = dev->of_node;
    int                     err;
    uint32_t                ipu_id, disp_id;
    uint32_t                sec_ipu_id, sec_disp_id;
    char                   *mode;
    uint32_t                ext_ref;

    err = vmm_device_tree_read_string(np, "mode", (const char **)&mode);

    if (err) {
        dev_dbg(dev, "get of property mode fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "ext_ref", &ext_ref);

    if (err) {
        dev_dbg(dev, "get of property ext_ref fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "ipu_id", &ipu_id);

    if (err) {
        dev_dbg(dev, "get of property ipu_id fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "disp_id", &disp_id);

    if (err) {
        dev_dbg(dev, "get of property disp_id fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "sec_ipu_id", &sec_ipu_id);

    if (err) {
        dev_dbg(dev, "get of property sec_ipu_id fail\n");
        return err;
    }

    err = vmm_device_tree_read_u32(np, "sec_disp_id", &sec_disp_id);

    if (err) {
        dev_dbg(dev, "get of property sec_disp_id fail\n");
        return err;
    }

    plat_data->mode        = parse_ldb_mode(mode);
    plat_data->ext_ref     = ext_ref;
    plat_data->ipu_id      = ipu_id;
    plat_data->disp_id     = disp_id;
    plat_data->sec_ipu_id  = sec_ipu_id;
    plat_data->sec_disp_id = sec_disp_id;

    return err;
}

/**
 * @brief 按帧缓冲 fix.id 查找对应的 LDB 通道配置槽
 *
 * @details 遍历两个 setting 槽，跳过未激活者；对激活槽以 “DISP3 BG” 或
 *          “DISP3 BG - DI1” 为模板，把第 5 个字符（数字位）加上该槽的
 *          IPU 号，再与 @p fbi 的 @c fix.id 逐字节比较，命中即返回槽号。
 *
 * @param[in] ldb LDB 私有数据
 * @param[in] fbi 帧缓冲设备，其 @c fix.id 由 IPU 驱动按 “DISPx BG” 规则生成
 *
 * @return 命中的槽号（0 或 1）；未命中返回 @c -EINVAL
 */

static int find_ldb_setting(struct ldb_data *ldb, struct frame_buffer_info *fbi)
{
    char *id_di[] = {
        "DISP3 BG",
        "DISP3 BG - DI1",
    };
    char id[16];
    int  i;

    for (i = 0; i < 2; i++) {
        if (ldb->setting[i].active) {
            memset(id, 0, 16);
            memcpy(id, id_di[ldb->setting[i].di], strlen(id_di[ldb->setting[i].di]));
            id[4] += ldb->setting[i].ipu;

            if (!strcmp(id, fbi->fix.id)) {
                return i;
            }
        }
    }

    return -EINVAL;
}

/**
 * @brief 在模式设定后配置 LDB 通道、同步极性与像素时钟
 *
 * @details 先找到匹配的通道槽，把该槽保存的通道模式位写回控制寄存器；
 *          再按 @c FB_SYNC_VERT_HIGH_ACT 设置对应 DI 的场同步极性。随后
 *          若时钟此前已开启则先关闭，按 @c PICOS2KHZ(pixclock)*1000 换算
 *          像素时钟，并把 DI 父时钟设为像素时钟的 7/2 倍（split 模式）
 *          或 7 倍（其它模式）；接着对 @c ldb_di_clock 取整、设频并使能，
 *          成功后置 @c clock_en。
 *
 * @param[in] disp 显示驱动句柄
 * @param[in] fbi 已设定模式的帧缓冲设备
 *
 * @return 0 表示成功；@c -EINVAL 表示找不到匹配槽；其余负值为时钟操作失败
 */

static int ldb_disp_setup(struct mxc_dispdrv_handle *disp, struct frame_buffer_info *fbi)
{
    uint32_t         reg, val;
    uint32_t         pixel_clock, rounded_pixel_clock;
    struct clk      *ldb_clock_parent;
    struct ldb_data *ldb = mxc_dispdrv_getdata(disp);
    int              setting_idx, di;
    int              ret;

    setting_idx = find_ldb_setting(ldb, fbi);

    if (setting_idx < 0) {
        return setting_idx;
    }

    di  = ldb->setting[setting_idx].di;

    /* restore channel mode setting */
    val = readl(ldb->control_reg);
    val |= ldb->setting[setting_idx].ch_val;
    writel(val, ldb->control_reg);
    dev_dbg(ldb->dev, "LDB setup, control reg:0x%x\n", readl(ldb->control_reg));

    /* vsync setup */
    reg = readl(ldb->control_reg);

    if (fbi->var.sync & FB_SYNC_VERT_HIGH_ACT) {
        if (di == 0) {
            reg = (reg & ~LDB_DI0_VS_POL_MASK) | LDB_DI0_VS_POL_ACT_HIGH;
        } else {
            reg = (reg & ~LDB_DI1_VS_POL_MASK) | LDB_DI1_VS_POL_ACT_HIGH;
        }
    } else {
        if (di == 0) {
            reg = (reg & ~LDB_DI0_VS_POL_MASK) | LDB_DI0_VS_POL_ACT_LOW;
        } else {
            reg = (reg & ~LDB_DI1_VS_POL_MASK) | LDB_DI1_VS_POL_ACT_LOW;
        }
    }

    writel(reg, ldb->control_reg);

    /* clk setup */
    if (ldb->setting[setting_idx].clock_en) {
        clock_disable_unprepare(ldb->setting[setting_idx].ldb_di_clock);
    }

    pixel_clock      = (PICOS2KHZ(fbi->var.pixclock)) * 1000UL;

    ldb_clock_parent = clock_get_parent(ldb->setting[setting_idx].div_3_5_clock);

    if (VMM_IS_ERR_OR_NULL(ldb_clock_parent)) {
        dev_err(ldb->dev, "get ldb di parent clk fail\n");
        return VMM_PTR_ERR(ldb_clock_parent);
    }

    if ((ldb->mode == LDB_SPL_DI0) || (ldb->mode == LDB_SPL_DI1)) {
        ret = clock_set_rate(ldb_clock_parent, pixel_clock * 7 / 2);
    } else {
        ret = clock_set_rate(ldb_clock_parent, pixel_clock * 7);
    }

    if (ret < 0) {
        dev_err(ldb->dev, "set ldb di parent clk rate fail:%d\n", ret);
        return ret;
    }

    rounded_pixel_clock = clock_round_rate(ldb->setting[setting_idx].ldb_di_clock, pixel_clock);
    dev_dbg(ldb->dev, "pixel_clock:%d, rounded_pixel_clock:%d\n", pixel_clock, rounded_pixel_clock);
    ret = clock_set_rate(ldb->setting[setting_idx].ldb_di_clock, rounded_pixel_clock);

    if (ret < 0) {
        dev_err(ldb->dev, "set ldb di clk fail:%d\n", ret);
        return ret;
    }

    ret = clock_prepare_enable(ldb->setting[setting_idx].ldb_di_clock);

    if (ret < 0) {
        dev_err(ldb->dev, "enable ldb di clk fail:%d\n", ret);
        return ret;
    }

    if (!ldb->setting[setting_idx].clock_en) {
        ldb->setting[setting_idx].clock_en = true;
    }

    return 0;
}

/**
 * @brief 帧缓冲事件通知回调：按事件开关 LDB 通道时钟
 *
 * @details 由 notifier 机制调用，@p nb 通过 @c container_of 反推 LDB 私有
 *          数据。先按事件中的 fbi 找到通道槽，未命中直接返回 0。随后在
 *          模式列表中匹配当前 var 并写回 @c fbi->mode；匹配不到时若时钟
 *          开启则关闭时钟并清除该通道模式位。对 @c FB_EVENT_BLANK：
 *          @c FB_BLANK_UNBLANK 时补开时钟，其它消隐值则关时钟并清除通道
 *          位；对 @c FB_EVENT_SUSPEND 仅关时钟、保留通道位，以便恢复时
 *          无需重新配置通道。
 *
 * @param[in] nb 通知块，内嵌于 @c struct ldb_data
 * @param[in] val 事件类型（@c FB_EVENT_xxx）
 * @param[in] v 指向 @c struct fb_event 的事件数据
 *
 * @return 恒为 0（不拦截事件）
 */

int ldb_fb_event(vmm_notifier_block_t *nb, uint64_t val, void *v)
{
    struct ldb_data          *ldb   = container_of(nb, struct ldb_data, nb);
    struct fb_event          *event = v;
    struct frame_buffer_info *fbi   = event->info;
    int                       index;
    uint32_t                  data;

    index = find_ldb_setting(ldb, fbi);

    if (index < 0) {
        return 0;
    }

    fbi->mode = (struct fb_videomode *)fb_match_mode(&fbi->var, &fbi->modelist);

    if (!fbi->mode) {
        dev_warn(ldb->dev, "LDB: can not find mode for xres=%d, yres=%d\n", fbi->var.xres, fbi->var.yres);

        if (ldb->setting[index].clock_en) {
            clock_disable(ldb->setting[index].ldb_di_clock);
            ldb->setting[index].clock_en = false;
            data                         = readl(ldb->control_reg);
            data &= ~ldb->setting[index].ch_mask;
            writel(data, ldb->control_reg);
        }

        return 0;
    }

    switch (val) {
        case FB_EVENT_BLANK:
        {
            if (*((int *)event->data) == FB_BLANK_UNBLANK) {
                if (!ldb->setting[index].clock_en) {
                    clock_enable(ldb->setting[index].ldb_di_clock);
                    ldb->setting[index].clock_en = true;
                }
            } else {
                if (ldb->setting[index].clock_en) {
                    clock_disable(ldb->setting[index].ldb_di_clock);
                    ldb->setting[index].clock_en = false;
                    data                         = readl(ldb->control_reg);
                    data &= ~ldb->setting[index].ch_mask;
                    writel(data, ldb->control_reg);
                    dev_dbg(ldb->dev, "LDB blank, control reg:0x%x\n", readl(ldb->control_reg));
                }
            }

            break;
        }

        case FB_EVENT_SUSPEND:
            if (ldb->setting[index].clock_en) {
                clock_disable(ldb->setting[index].ldb_di_clock);
                ldb->setting[index].clock_en = false;
            }

            break;

        default:
            break;
    }

    return 0;
}

#define LVDS_MUX_CTL_WIDTH    2
#define LVDS_MUX_CTL_MASK     3
#define LVDS0_MUX_CTL_OFFS    6
#define LVDS1_MUX_CTL_OFFS    8
#define LVDS0_MUX_CTL_MASK    (LVDS_MUX_CTL_MASK << 6)
#define LVDS1_MUX_CTL_MASK    (LVDS_MUX_CTL_MASK << 8)
#define ROUTE_IPU_DI(ipu, di) (((ipu << 1) | di) & LVDS_MUX_CTL_MASK)

/**
 * @brief 在 IOMUX GPR3 中配置 IPU/DI 到 LVDS 通道的布线
 *
 * @details 每路 LVDS 的布线字段宽 2 位，取值为 (ipu<<1)|di。dual/split
 *          模式（模式号小于 @c LDB_SIN0）把 LVDS0 与 LVDS1 同时指向同一
 *          IPU/DI；其余模式只改 @p channel 对应的字段，保留另一路。读-改-
 *          写 GPR3 后回写。
 *
 * @param[in] ipu IPU 编号
 * @param[in] di 显示接口编号
 * @param[in] ldb LDB 私有数据，提供 GPR3 映射地址与当前模式
 * @param[in] channel LVDS 通道号（0 或 1）
 *
 * @return 恒为 0
 */

static int ldb_ipu_ldb_route(int ipu, int di, struct ldb_data *ldb, int channel)
{
    uint32_t reg;
    int      shift;
    int      mode = ldb->mode;

    reg           = readl(ldb->gpr3_reg);

    if (mode < LDB_SIN0) {
        reg &= ~(LVDS0_MUX_CTL_MASK | LVDS1_MUX_CTL_MASK);
        reg |= (ROUTE_IPU_DI(ipu, di) << LVDS0_MUX_CTL_OFFS) | (ROUTE_IPU_DI(ipu, di) << LVDS1_MUX_CTL_OFFS);
        dev_dbg(ldb->dev, "Dual/Split mode both channels route to IPU%d-DI%d\n", ipu, di);
    } else {
        shift = LVDS0_MUX_CTL_OFFS + channel * LVDS_MUX_CTL_WIDTH;
        reg &= ~(LVDS_MUX_CTL_MASK << shift);
        reg |= ROUTE_IPU_DI(ipu, di) << shift;
        dev_dbg(ldb->dev, "channel %d route to IPU%d-DI%d\n", channel, ipu, di);
    }

    writel(reg, ldb->gpr3_reg);
    return 0;
}

const static unsigned char lvds_enables[] = {
    [LDB_SPL_DI0]  = LDB_SPLIT_MODE_EN | LDB_CH0_MODE_EN_TO_DI0 | LDB_CH1_MODE_EN_TO_DI0,
    [LDB_SPL_DI1]  = LDB_SPLIT_MODE_EN | LDB_CH0_MODE_EN_TO_DI1 | LDB_CH1_MODE_EN_TO_DI1,
    [LDB_DUL_DI0]  = LDB_CH0_MODE_EN_TO_DI0 | LDB_CH1_MODE_EN_TO_DI0,
    [LDB_DUL_DI1]  = LDB_CH0_MODE_EN_TO_DI1 | LDB_CH1_MODE_EN_TO_DI1,
    [LDB_SIN0]     = LDB_CH0_MODE_EN_TO_DI0,
    [LDB_SIN0 + 1] = LDB_CH0_MODE_EN_TO_DI1,
    [LDB_SIN0 + 2] = LDB_CH1_MODE_EN_TO_DI0,
    [LDB_SIN0 + 3] = LDB_CH1_MODE_EN_TO_DI1};

/**
 * @brief 初始化 LDB：映射寄存器、配置通道并使能时钟
 *
 * @details 首次调用（@c inited 为假）建立寄存器映射（GPR3 位于基址 +3），
 *          配置参考电阻内外选择、24/18 位数据宽度以及 split/dual 通道
 *          使能位；第二次调用（separate 模式）复用已有映射与通道设置，
 *          并按 i.MX6 的 sec_ipu_id/sec_disp_id（或旧平台的取反 disp_id）
 *          计算第二路 IPU/DI，同时拒绝与第一路完全相同的组合。single/
 *          separate 模式额外只配置所选通道。之后按通道号拼接时钟名
 *          （ldb_di0/1、di0_div_3_5、di0_div_sel、ipuX_diY_sel）逐一
 *          @c clock_get，任一失败在首次初始化时解除寄存器映射并返回；
 *          保存通道掩码与当前值，i.MX6 上调用布线函数。最后用内建
 *          @c ldb_modedb 通过 @c fb_find_mode 选定模式（失败则退回第一项），
 *          并重建仅含非当前模式的 modelist，记录本槽的 IPU/DI。
 *
 * @param[in] disp 显示驱动句柄
 * @param[in,out] setting 显示设置，输入请求的格式/位深，输出 dev_id、
 *                disp_id、if_fmt 与选定的 fbi 变量
 *
 * @return @c fb_find_mode 的结果（1 表示从模式库命中，0 表示使用缺省值）；
 *         参数或时钟错误时返回负错误码，寄存器映射失败返回 @c VMM_ERR_NOMEM
 *
 * @note 属代码现状，本批仅登记不改：设备树 mode 字符串非法时
 *       @c plat_data->mode 为负值，此处直接用作 @c lvds_enables 下标，
 *       存在越界读。
 */

static int ldb_disp_init(struct mxc_dispdrv_handle *disp, struct mxc_dispdrv_setting *setting)
{
    int                               ret       = 0, i;
    struct ldb_data                  *ldb       = mxc_dispdrv_getdata(disp);
    struct fsl_mxc_ldb_platform_data *plat_data = ldb->plat_data;
    uint32_t                          reg;
    uint32_t                          setting_idx = ldb->inited ? 1 : 0;
    uint32_t                          ch_mask     = 0;
    uint32_t                          reg_set = 0, reg_clear = 0;
    int                               lvds_channel = ldb->inited ? 1 : 0;
    int                               mode;
    char                              di_clock[]      = "ipu1_di0_sel";
    char                              ldb_clock[]     = "ldb_di0";
    char                              div_3_5_clock[] = "di0_div_3_5";
    char                              div_sel_clock[] = "di0_div_sel";

    mode                                              = (g_ldb_mode >= LDB_SPL_DI0) ? g_ldb_mode : plat_data->mode;
    ldb->mode                                         = mode;

    if ((mode == LDB_SIN1) || (mode == LDB_SEP1) || (mode == LDB_SPL_DI1)) {
        lvds_channel ^= 1;
    }

    setting->dev_id  = plat_data->ipu_id;
    setting->disp_id = lvds_channel;

    /* if input format not valid, make RGB666 as default*/
    if (!valid_mode(setting->if_fmt)) {
        dev_warn(
            ldb->dev, "Input pixel format not valid"
                      " use default RGB666\n");
        setting->if_fmt = IPU_PIX_FMT_RGB666;
    }

    if (!ldb->inited) {
        ret = vmm_device_tree_request_regmap(ldb->dev->of_node, (virtual_addr_t *)&ldb->reg, 0, "MXC LDB");

        if (VMM_OK != ret) {
            dev_err(ldb->dev, "get register mapping fail.\n");
            return VMM_ERR_NOMEM;
        }

        ldb->control_reg = ldb->reg + 2;
        ldb->gpr3_reg    = ldb->reg + 3;

        /* reference resistor select */
        reg_clear |= LDB_BGREF_RMODE_MASK;

        if (!plat_data->ext_ref) {
            reg_set |= LDB_BGREF_RMODE_EXT;
        }

        if (ldb->mode < LDB_SIN0) {
            reg_clear |= LDB_CH0_MASKS | LDB_CH1_MASKS | LDB_SPLIT_MODE_EN;

            if (bits_per_pixel(setting->if_fmt) == 24) {
                reg_set |= LDB_DATA_WIDTH_CH0_24 | LDB_DATA_WIDTH_CH1_24;
            }

            reg_set |= lvds_enables[ldb->mode];
            ch_mask = LDB_CH0_MODE_MASK | LDB_CH1_MODE_MASK;
        } else {
            setting->disp_id = plat_data->disp_id;
        }
    } else {
        /* second time for separate mode */
        if ((ldb->mode != LDB_SEP0) && (ldb->mode != LDB_SEP1)) {
            dev_err(
                ldb->dev, "for second ldb disp"
                          "ldb mode should in separate mode\n");
            return -EINVAL;
        }

        if (is_imx6_ldb(plat_data)) {
            setting->dev_id  = plat_data->sec_ipu_id;
            setting->disp_id = plat_data->sec_disp_id;
        } else {
            setting->dev_id  = plat_data->ipu_id;
            setting->disp_id = !plat_data->disp_id;
        }

        if ((setting->disp_id == ldb->setting[0].di) && (setting->dev_id == ldb->setting[0].ipu)) {
            dev_err(
                ldb->dev, "Err: for second ldb disp in"
                          "separate mode, IPU/DI should be different!\n");
            return -EINVAL;
        }
    }

    if (ldb->mode >= LDB_SIN0) {
        int lvds_ch_disp = (is_imx6_ldb(plat_data)) ? lvds_channel : setting->disp_id;

        reg_clear |= ((lvds_channel ? LDB_CH1_MASKS : LDB_CH0_MASKS) | LDB_SPLIT_MODE_EN);
        reg_set |= lvds_enables[LDB_SIN0 + ((lvds_channel << 1) | lvds_ch_disp)];

        if (bits_per_pixel(setting->if_fmt) == 24) {
            reg_set |= (lvds_channel ? LDB_DATA_WIDTH_CH1_24 : LDB_DATA_WIDTH_CH0_24);
        }

        ch_mask = lvds_channel ? LDB_CH1_MODE_MASK : LDB_CH0_MODE_MASK;
    }

    reg = readl(ldb->control_reg);
    reg &= ~reg_clear;
    reg |= reg_set;
    writel(reg, ldb->control_reg);

    /* clock setting */
    ldb_clock[6]                           = '0' + lvds_channel;
    div_3_5_clock[2]                       = '0' + lvds_channel;
    div_sel_clock[2]                       = '0' + lvds_channel;
    ldb->setting[setting_idx].ldb_di_clock = clock_get(ldb->dev, ldb_clock);

    if (VMM_IS_ERR_OR_NULL(ldb->setting[setting_idx].ldb_di_clock)) {
        dev_err(ldb->dev, "get ldb clk failed\n");

        if (!ldb->inited) {
            iounmap(ldb->reg);
        }

        return VMM_PTR_ERR(ldb->setting[setting_idx].ldb_di_clock);
    }

    di_clock[3]                        = '1' + setting->dev_id;
    di_clock[7]                        = '0' + setting->disp_id;
    ldb->setting[setting_idx].di_clock = clock_get(ldb->dev, di_clock);

    if (VMM_IS_ERR_OR_NULL(ldb->setting[setting_idx].di_clock)) {
        dev_err(ldb->dev, "get di clk0 failed\n");

        if (!ldb->inited) {
            iounmap(ldb->reg);
        }

        return VMM_PTR_ERR(ldb->setting[setting_idx].di_clock);
    }

    dev_dbg(ldb->dev, "ldb_clock to di clk: %s -> %s\n", ldb_clock, di_clock);

    ldb->setting[setting_idx].div_3_5_clock = clock_get(ldb->dev, div_3_5_clock);

    if (VMM_IS_ERR_OR_NULL(ldb->setting[setting_idx].div_3_5_clock)) {
        dev_err(ldb->dev, "get div 3.5 clk failed\n");

        if (!ldb->inited) {
            iounmap(ldb->reg);
        }

        return VMM_PTR_ERR(ldb->setting[setting_idx].div_3_5_clock);
    }

    ldb->setting[setting_idx].div_sel_clock = clock_get(ldb->dev, div_sel_clock);

    if (VMM_IS_ERR_OR_NULL(ldb->setting[setting_idx].div_sel_clock)) {
        dev_err(ldb->dev, "get div sel clk failed\n");

        if (!ldb->inited) {
            iounmap(ldb->reg);
        }

        return VMM_PTR_ERR(ldb->setting[setting_idx].div_sel_clock);
    }

    ldb->setting[setting_idx].ch_mask = ch_mask;
    ldb->setting[setting_idx].ch_val  = reg & ch_mask;

    if (is_imx6_ldb(plat_data)) {
        ldb_ipu_ldb_route(setting->dev_id, setting->disp_id, ldb, lvds_channel);
    }

    /* must use spec video mode defined by driver */
    ret = fb_find_mode(&setting->fbi->var, setting->fbi, setting->dft_mode_str, ldb_modedb, ldb_modedb_sz, NULL, setting->default_bpp);

    if (ret != 1) {
        fb_videomode_to_var(&setting->fbi->var, &ldb_modedb[0]);
    }

    INIT_LIST_HEAD(&setting->fbi->modelist);
    {
        struct fb_videomode m;

        frame_buffer_var_to_videomode(&m, &setting->fbi->var);

        if (0) {
            pr_info("%s: ret=%d, %dx%d\n", __func__, ret, m.xres, m.yres);
        }

        if (0) {
            pr_info(
                "%s:r=%d, x=%d, y=%d, p=%d, l=%d, r=%d, upper=%d, lower=%d, h=%d, v=%d\n", __func__, m.refresh, m.xres, m.yres, m.pixclock,
                m.left_margin, m.right_margin, m.upper_margin, m.lower_margin, m.hsync_len, m.vsync_len);
        }

        for (i = 0; i < ldb_modedb_sz; i++) {
            if (!fb_mode_is_equal(&m, &ldb_modedb[i])) {
                if (0) {
                    pr_info("%s: %dx%d\n", __func__, ldb_modedb[i].xres, ldb_modedb[i].yres);
                }

                fb_add_videomode(&ldb_modedb[i], &setting->fbi->modelist);
            }
        }
    }

    ldb->setting[setting_idx].ipu = setting->dev_id;
    ldb->setting[setting_idx].di  = setting->disp_id;

    return ret;
}

/**
 * @brief 显示初始化后置处理：注册通知并建立时钟父子关系
 *
 * @details 仅在首次初始化时把 @c ldb_fb_event 注册为帧缓冲通知回调；
 *          随后把 @c ldb_di_clock 设为 DI 时钟的父时钟，使能 LDB 时钟域
 *          即可驱动 DI。成功后把该槽标记为 active 并把 @c inited 置真，
 *          供后续 @c ldb_fb_event 匹配与第二次初始化使用。
 *
 * @param[in] disp 显示驱动句柄
 * @param[in] ipu_id IPU 编号（本实现未使用，实际取自已保存的 setting）
 * @param[in] disp_id DI 编号（本实现未使用）
 *
 * @return 0 表示成功；否则为设置父时钟失败的错误码
 */

static int ldb_post_disp_init(struct mxc_dispdrv_handle *disp, int ipu_id, int disp_id)
{
    struct ldb_data *ldb         = mxc_dispdrv_getdata(disp);
    int              setting_idx = ldb->inited ? 1 : 0;
    int              ret         = 0;

    if (!ldb->inited) {
        ldb->nb.notifier_call = ldb_fb_event;
        fb_register_client(&ldb->nb);
    }

    ret = clock_set_parent(ldb->setting[setting_idx].di_clock, ldb->setting[setting_idx].ldb_di_clock);

    if (ret) {
        dev_err(
            ldb->dev, "fail to set ldb_di clk as "
                      "the parent of ipu_di clk\n");
        return ret;
    }

    /* save active ldb setting for fb notifier */
    ldb->setting[setting_idx].active = true;

    ldb->inited                      = true;
    return ret;
}

/**
 * @brief 反初始化 LDB：关闭通道、释放时钟并注销通知
 *
 * @details 先清零控制寄存器关闭两路通道，再对两个 setting 槽分别关闭
 *          @c ldb_di_clock 并释放 @c ldb_di_clock、@c div_3_5_clock、
 *          @c div_sel_clock 三个时钟引用，最后注销帧缓冲通知。函数不检查
 *          时钟指针是否为空，也不对该槽的 @c di_clock 调用 @c clock_put。
 *
 * @param[in] disp 显示驱动句柄
 */

static void ldb_disp_deinit(struct mxc_dispdrv_handle *disp)
{
    struct ldb_data *ldb = mxc_dispdrv_getdata(disp);
    int              i;

    writel(0, ldb->control_reg);

    for (i = 0; i < 2; i++) {
        clock_disable(ldb->setting[i].ldb_di_clock);
        clock_put(ldb->setting[i].ldb_di_clock);
        clock_put(ldb->setting[i].div_3_5_clock);
        clock_put(ldb->setting[i].div_sel_clock);
    }

    fb_unregister_client(&ldb->nb);
}

static struct mxc_dispdrv_driver ldb_drv = {
    .name      = DISPDRV_LDB,
    .init      = ldb_disp_init,
    .post_init = ldb_post_disp_init,
    .deinit    = ldb_disp_deinit,
    .setup     = ldb_disp_setup,
};

#if 0
/**
 * @brief 挂起时保存控制寄存器并关闭 LDB 通道
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译，驱动的
 *          @c suspend 钩子亦被注释。逻辑为：未初始化则直接返回；否则保存
 *          控制寄存器值并清除两路通道模式位。恢复由 @c ldb_resume 完成。
 *
 * @param[in] pdev 平台设备
 * @param[in] state 电源管理消息（未使用）
 *
 * @return 恒为 0
 */

static int ldb_suspend(struct platform_device *pdev, pm_message_t state)
{
    struct ldb_data *ldb = dev_get_drvdata(&pdev->dev);
    uint32_t    data;

    if (!ldb->inited)
        return 0;

    data = readl(ldb->control_reg);
    ldb->control_reg_data = data;
    data &= ~(LDB_CH0_MODE_MASK | LDB_CH1_MODE_MASK);
    writel(data, ldb->control_reg);

    return 0;
}

/**
 * @brief 恢复时回写挂起前保存的控制寄存器
 *
 * @details 该函数位于 @c “#if 0” 块内，当前构建不编译。未初始化时直接
 *          返回，否则把 @c ldb_suspend 保存的 @c control_reg_data 写回
 *          控制寄存器，重新使能挂起时关闭的通道。
 *
 * @param[in] pdev 平台设备
 *
 * @return 恒为 0
 */

static int ldb_resume(struct platform_device *pdev)
{
    struct ldb_data *ldb = dev_get_drvdata(&pdev->dev);

    if (!ldb->inited)
        return 0;

    writel(ldb->control_reg_data, ldb->control_reg);

    return 0;
}
#endif /* 0 */

static struct platform_device_id imx_ldb_devtype[] = {
    {
     .name        = "ldb-imx6",
     .driver_data = LDB_IMX6,
     },
    {
     /* sentinel */
    }
};

static const struct of_device_id imx_ldb_device_tree_ids[] = {
    {
     .compatible = "fsl,imx6q-ldb",
     .data       = &imx_ldb_devtype[IMX6_LDB],
     },
    {/* sentinel */                            }
};

/**
 * @brief LDB 驱动探测：分配私有数据并注册显示驱动
 *
 * @details 先由平台匹配表取得 nodeid 及其 driver_data，作为 @c devtype；
 *          用 devm 接口分配 LDB 私有数据与平台数据，读取设备树属性，
 *          然后注册 @c ldb_drv 显示驱动、把私有数据挂到句柄上，最后把
 *          私有数据保存到设备驱动数据中供 @c ldb_remove 取回。
 *          分配与属性失败时返回对应错误码，devm 分配由设备框架回收。
 *
 * @param[in] dev 匹配到的虚拟化设备
 *
 * @return 0 表示成功；@c VMM_ERR_NODEV 表示无匹配 nodeid；
 *         @c VMM_ERR_NOMEM 表示内存不足；其余为设备树读取错误
 */
static int ldb_probe(vmm_device_t *dev)
{
    int                                  ret = 0;
    struct ldb_data                     *ldb;
    struct fsl_mxc_ldb_platform_data    *plat_data;
    const struct vmm_device_tree_nodeid *nodeid;
    const struct platform_device_id     *data;

    nodeid = vmm_platform_match_nodeid(dev);

    if (!nodeid) {
        return VMM_ERR_NODEV;
    }

    data = nodeid->data;

    dev_dbg(dev, "%s enter\n", __func__);
    ldb = vmm_devm_zalloc(dev, sizeof(struct ldb_data));

    if (!ldb) {
        return VMM_ERR_NOMEM;
    }

    plat_data = vmm_devm_zalloc(dev, sizeof(struct fsl_mxc_ldb_platform_data));

    if (!plat_data) {
        return VMM_ERR_NOMEM;
    }

    plat_data->devtype = data->driver_data;

    ret                = ldb_get_of_property(dev, plat_data);

    if (ret < 0) {
        dev_err(dev, "get ldb of property fail\n");
        return ret;
    }

    ldb->dev       = dev;
    ldb->plat_data = plat_data;
    ldb->disp_ldb  = mxc_dispdrv_register(&ldb_drv);
    mxc_dispdrv_setdata(ldb->disp_ldb, ldb);

    vmm_device_driver_set_data(dev, ldb);

    dev_dbg(dev, "%s exit\n", __func__);
    return ret;
}

/**
 * @brief LDB 驱动移除：注销显示驱动句柄
 *
 * @details 取出设备私有数据；若显示尚未完成初始化（@c inited 为假）则
 *          直接返回 0，不释放 probe 阶段注册的显示驱动句柄；已初始化时
 *          先 @c mxc_dispdrv_puthandle 归还句柄再注销驱动。
 *
 * @param[in] dev 要移除的虚拟化设备
 *
 * @return 恒为 0
 *
 * @note 属代码现状，本批仅登记不改：未初始化分支提前返回，会漏掉
 *       probe 中注册的显示驱动句柄的注销。
 */

static int ldb_remove(vmm_device_t *dev)
{
    struct ldb_data *ldb = vmm_device_driver_get_data(dev);

    if (!ldb->inited) {
        return 0;
    }

    mxc_dispdrv_puthandle(ldb->disp_ldb);
    mxc_dispdrv_unregister(ldb->disp_ldb);
    return 0;
}

static vmm_driver_t mxcldb_driver = {
    .name        = "mxc_ldb",
    .match_table = imx_ldb_device_tree_ids,
    .probe       = ldb_probe,
    .remove      = ldb_remove,
#if 0
    .suspend = ldb_suspend,
    .resume = ldb_resume,
#endif /* 0 */
};

/**
 * @brief 模块初始化入口：向 VMM 注册 LDB 平台驱动
 *
 * @return 0 表示注册成功；否则为驱动注册失败的错误码
 */

static int __init ldb_init(void)
{
    return vmm_device_driver_register_driver(&mxcldb_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit ldb_uninit(void)
{
    vmm_device_driver_unregister_driver(&mxcldb_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
