
/**
 * Copyright (C) 2016 Open Wide
 * Copyright (C) 2016 Institut de Recherche Technologique SystemX
 *
 *
 * Copyright (C) 2011-2014 Freescale Semiconductor, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307 USA
 *
 * Copyright (C) 2010, Guennadi Liakhovetski <g.liakhovetski@gmx.de>
 *
 * SH-Mobile High-Definition Multimedia Interface (HDMI) driver
 * for SLISHDMI13T and SLIPHDMIT IP cores
 *
 *
 * @file mxc_hdmi.c
 * @brief i.MX6 HDMI 显示驱动，配置 HDMI TX 控制器、PHY 与 EDID 模式
 *
 * 基于 Synopsys DesignWare HDMI TX 控制器，负责视频采样与色彩空间转换、
 * 视频 packetizer、AVI InfoFrame、PHY 上电与 PLL 配置、EDID 读取与显示
 * 模式列表构建、热插拔中断与帧缓冲事件处理，并通过 mxc_dispdrv 对外提供
 * 显示通路。
 *
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 */

#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_modules.h>
#include <vmm_notifier.h>

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/frame_buffer.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/of_device.h>
#include <linux/pinctrl/consumer.h>
#include <video/ipu_pixfmt.h>

#include <video/edid.h>
#include <video/mxc_edid.h>
#include <video/mxc_hdmi.h>
#include "mxc_dispdrv.h"

#include <linux/mfd/mxc-hdmi-core.h>

#define MODULE_DESC      "MXC HDMI"
#define MODULE_AUTHOR    "Jean Guyomarc'h"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      mxc_hdmi_init
#define MODULE_EXIT      mxc_hdmi_exit

#define console_lock()                                                                                                                               \
    do {                                                                                                                                             \
    } while (0)
#define console_unlock()                                                                                                                             \
    do {                                                                                                                                             \
    } while (0)

#define DISPDRV_HDMI        "hdmi"
#define HDMI_EDID_LEN       512

/* status codes for reading edid */
#define HDMI_EDID_SUCCESS   0
#define HDMI_EDID_FAIL      -1
#define HDMI_EDID_SAME      -2
#define HDMI_EDID_NO_MODES  -3

#define NUM_CEA_VIDEO_MODES 64
#define DEFAULT_VIDEO_MODE  16 /* 1080P */

#define RGB                 0
#define YCBCR444            1
#define YCBCR422_16BITS     2
#define YCBCR422_8BITS      3
#define XVYCC444            4

static const int only_cea                 = 1;

/*
 * We follow a flowchart which is in the "Synopsys DesignWare Courses
 * HDMI Transmitter Controller User Guide, 1.30a", section 3.1
 * (dwc_hdmi_tx_user.pdf)
 *
 * Below are notes that say "HDMI Initialization Step X"
 * These correspond to the flowchart.
 */

/*
 * We are required to configure VGA mode before reading edid
 * in HDMI Initialization Step B
 */
static const struct fb_videomode vga_mode = {
    /* 640x480 @ 60 Hz, 31.5 kHz hsync */
    NULL, 60, 640, 480, 39721, 48, 16, 33, 10, 96, 2, 0, FB_VMODE_NONINTERLACED | FB_VMODE_ASPECT_4_3, FB_MODE_IS_VESA,
};

enum hdmi_datamap {
    RGB444_8B    = 0x01,
    RGB444_10B   = 0x03,
    RGB444_12B   = 0x05,
    RGB444_16B   = 0x07,
    YCbCr444_8B  = 0x09,
    YCbCr444_10B = 0x0B,
    YCbCr444_12B = 0x0D,
    YCbCr444_16B = 0x0F,
    YCbCr422_8B  = 0x16,
    YCbCr422_10B = 0x14,
    YCbCr422_12B = 0x12,
};

enum hdmi_colorimetry {
    eITU601,
    eITU709,
};

struct hdmi_vmode {
    bool mDVI;
    bool mHSyncPolarity;
    bool mVSyncPolarity;
    bool mInterlaced;
    bool mDataEnablePolarity;

    uint32_t mPixelClock;
    uint32_t mPixelRepetitionInput;
    uint32_t mPixelRepetitionOutput;
};

struct hdmi_data_info {
    uint32_t          enc_in_format;
    uint32_t          enc_out_format;
    uint32_t          enc_color_depth;
    uint32_t          colorimetry;
    uint32_t          pix_repet_factor;
    uint32_t          hdcp_enable;
    uint32_t          rgb_out_enable;
    struct hdmi_vmode video_mode;
};

struct hdmi_phy_reg_config {
    /* HDMI PHY register config for pass HCT */
    uint16_t reg_vlev;
    uint16_t reg_cksymtx;
};

struct mxc_hdmi {
    vmm_device_t              *dev;
    struct mxc_dispdrv_handle *disp_mxc_hdmi;
    struct frame_buffer_info  *fbi;
    struct clk                *hdmi_isfr_clock;
    struct clk                *hdmi_iahb_clock;
    struct delayed_work        hotplug_work;
    struct delayed_work        hdcp_hdp_work;

    struct notifier_block nb;

    struct hdmi_data_info hdmi_data;
    int                   vic;
    struct mxc_edid_cfg   edid_cfg;
    uint8_t               edid[HDMI_EDID_LEN];
    uint8_t              *override_edid;
    int                   override_edid_length;
    bool                  fb_reg;
    bool                  cable_plugin;
    uint8_t               blank;
    bool                  dft_mode_set;
    char                 *dft_mode_str;
    int                   default_bpp;
    int                   irq;
    bool                  irq_enabled;
    spinlock_t            irq_lock;
    bool                  phy_enabled;
    struct fb_videomode   default_mode;
    struct fb_videomode   previous_non_vga_mode;
    bool                  requesting_vga_for_initialization;

    virtual_addr_t             gpr_base;
    void                      *gpr_hdmi_base;
    int                        cpu_type;
    int                        cpu_version;
    struct hdmi_phy_reg_config phy_config;

    struct pinctrl *pinctrl;
};

static bool hdcp_init = false;

extern const struct fb_videomode mxc_cea_mode[64];
extern void                      mxc_hdmi_cec_handle(uint16_t cec_stat);

static void mxc_hdmi_setup(struct mxc_hdmi *hdmi, uint64_t event);
static void hdmi_enable_overflow_interrupts(void);
static void hdmi_disable_overflow_interrupts(void);

static struct platform_device_id imx_hdmi_devtype[] = {
    {
     .name        = "hdmi-imx6DL",
     .driver_data = IMX6DL_HDMI,
     },
    {
     .name        = "hdmi-imx6Q",
     .driver_data = IMX6Q_HDMI,
     },
    {
     /* sentinel */
    }
};

static const struct of_device_id imx_hdmi_device_tree_ids[] = {
    {
     .compatible = "fsl,imx6dl-hdmi-video",
     .data       = &imx_hdmi_devtype[IMX6DL_HDMI],
     },
    {
     .compatible = "fsl,imx6q-hdmi-video",
     .data       = &imx_hdmi_devtype[IMX6Q_HDMI],
     },
    {/* sentinel */ }
};

/**
 * @brief 判断当前控制器是否为 i.MX6DL 的 HDMI 变体
 *
 * 只比较 hdmi->cpu_type 与枚举值 IMX6DL_HDMI，不做其它平台推断。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @return 相等时返回 1，否则返回 0
 */
static inline int cpu_is_imx6dl(struct mxc_hdmi *hdmi)
{
    return hdmi->cpu_type == IMX6DL_HDMI;
}

/**
 * @brief 打印一条 fb_videomode 的全部字段（仅 DEBUG 构建有效）
 *
 * 仅在定义了 DEBUG 宏时通过 pr_debug 输出 refresh、xres、yres、pixclock、
 * 四个边距、hsync_len/vsync_len、sync、vmode、flag；未定义 DEBUG 时
 * 函数体为空，不做任何事。
 *
 * @param[in]  m 待打印的显示模式
 */
static void dump_fb_videomode(struct fb_videomode *m)
{
#ifdef DEBUG
    pr_debug(
        "fb_videomode = %d %d %d %d %d %d %d %d %d %d %d %d %d\n", m->refresh, m->xres, m->yres, m->pixclock, m->left_margin, m->right_margin,
        m->upper_margin, m->lower_margin, m->hsync_len, m->vsync_len, m->sync, m->vmode, m->flag);
#endif
}

#if 0

/**
 * @brief sysfs 属性 fb_name 的读回调（整段被 #if 0 屏蔽，未编译）
 *
 * 把帧缓冲的 fix.id 拷入 buf，再追加一个换行符，返回最终字符串长度。
 *
 * @param[in]  dev  设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr 设备属性描述，未使用
 * @param[out] buf  输出缓冲区，需能容纳 fix.id 加换行符
 * @return 写入 buf 的字符数
 */
static ssize_t mxc_hdmi_show_name(struct device *dev,
                                  struct device_attribute *attr, char *buf)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);

    strcpy(buf, hdmi->fbi->fix.id);
    sprintf(buf+strlen(buf), "\n");

    return strlen(buf);
}

static DEVICE_ATTR(fb_name, S_IRUGO, mxc_hdmi_show_name, NULL);

/**
 * @brief sysfs 属性 cable_state 的读回调（被 #if 0 屏蔽，未编译）
 *
 * 依据 hdmi->cable_plugin 输出 "plugout\n"（未插入）或 "plugin\n"（已插入），
 * 字符串内容与代码保持一致，返回值取 strlen(buf)。
 *
 * @param[in]  dev  设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr 设备属性描述，未使用
 * @param[out] buf  输出缓冲区
 * @return 写入 buf 的字符数
 */
static ssize_t mxc_hdmi_show_state(struct device *dev,
                                   struct device_attribute *attr, char *buf)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);

    if (hdmi->cable_plugin == false)
        strcpy(buf, "plugout\n");
    else
        strcpy(buf, "plugin\n");

    return strlen(buf);
}

static DEVICE_ATTR(cable_state, S_IRUGO, mxc_hdmi_show_state, NULL);

/**
 * @brief sysfs 属性 edid 的读回调（被 #if 0 屏蔽，未编译）
 *
 * 把 512 字节的 hdmi->edid 按每行 16 字节、共 32 行的形式格式化，
 * 每字节写成 "0x%02X "，每行末尾追加换行符，用 sprintf 累加长度。
 *
 * @param[in]  dev  设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr 设备属性描述，未使用
 * @param[out] buf  输出缓冲区，需足够容纳 32 行十六进制文本
 * @return 写入 buf 的总字符数
 */
static ssize_t mxc_hdmi_show_edid(struct device *dev,
                                  struct device_attribute *attr, char *buf)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);
    int i, j, len = 0;

    for (j = 0; j < HDMI_EDID_LEN/16; j++) {
        for (i = 0; i < 16; i++)
            len += sprintf(buf+len, "0x%02X ",
                           hdmi->edid[j*16 + i]);

        len += sprintf(buf+len, "\n");
    }

    return len;
}

static DEVICE_ATTR(edid, S_IRUGO, mxc_hdmi_show_edid, NULL);

/**
 * @brief sysfs 属性 rgb_out_enable 的读回调（被 #if 0 屏蔽，未编译）
 *
 * hdmi_data.rgb_out_enable 为真输出 "RGB out\n"，否则输出 "YCbCr out\n"。
 *
 * @param[in]  dev  设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr 设备属性描述，未使用
 * @param[out] buf  输出缓冲区
 * @return 写入 buf 的字符数
 */
static ssize_t mxc_hdmi_show_rgb_out_enable(struct device *dev,
        struct device_attribute *attr, char *buf)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);

    if (hdmi->hdmi_data.rgb_out_enable == true)
        strcpy(buf, "RGB out\n");
    else
        strcpy(buf, "YCbCr out\n");

    return strlen(buf);
}

/**
 * @brief sysfs 属性 rgb_out_enable 的写回调（被 #if 0 屏蔽，未编译）
 *
 * 以十进制解析 buf 得到 value，直接赋给 hdmi_data.rgb_out_enable（非 0 即真，
 * 不做范围检查），随后调用 mxc_hdmi_setup(hdmi, 0) 按新的输出色彩空间
 * 重新配置 HDMI 通路。
 *
 * @param[in]  dev   设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr  设备属性描述，未使用
 * @param[in]  buf   用户输入的十进制字符串
 * @param[in]  count 输入长度
 * @return 成功返回 count，解析失败返回 strict_strtoul 的错误码
 */
static ssize_t mxc_hdmi_store_rgb_out_enable(struct device *dev,
        struct device_attribute *attr, const char *buf, size_t count)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);
    uint64_t value;
    int ret;

    ret = strict_strtoul(buf, 10, &value);

    if (ret)
        return ret;

    hdmi->hdmi_data.rgb_out_enable = value;

    /* Reconfig HDMI for output color space change */
    mxc_hdmi_setup(hdmi, 0);

    return count;
}

static DEVICE_ATTR(rgb_out_enable, S_IRUGO | S_IWUSR,
                   mxc_hdmi_show_rgb_out_enable,
                   mxc_hdmi_store_rgb_out_enable);

/**
 * @brief sysfs 属性 hdcp_enable 的读回调（被 #if 0 屏蔽，未编译）
 *
 * hdmi_data.hdcp_enable 为假输出 "hdcp disable\n"，否则输出
 * "hdcp enable\n"。
 *
 * @param[in]  dev  设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr 设备属性描述，未使用
 * @param[out] buf  输出缓冲区
 * @return 写入 buf 的字符数
 */
static ssize_t mxc_hdmi_show_hdcp_enable(struct device *dev,
        struct device_attribute *attr, char *buf)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);

    if (hdmi->hdmi_data.hdcp_enable == false)
        strcpy(buf, "hdcp disable\n");
    else
        strcpy(buf, "hdcp enable\n");

    return strlen(buf);

}

/**
 * @brief sysfs 属性 hdcp_enable 的写回调（被 #if 0 屏蔽，未编译）
 *
 * 以十进制解析 buf 得到 value 并写入 hdmi_data.hdcp_enable，调用
 * mxc_hdmi_setup(hdmi, 0) 重新配置 HDMI；随后按新状态向该设备的 kobject
 * 发送 KOBJ_CHANGE 事件，环境变量为 EVENT=hdcpdisable 或 EVENT=hdcpenable。
 *
 * @param[in]  dev   设备对象，其 drvdata 为 struct mxc_hdmi
 * @param[in]  attr  设备属性描述，未使用
 * @param[in]  buf   用户输入的十进制字符串
 * @param[in]  count 输入长度
 * @return 成功返回 count，解析失败返回 strict_strtoul 的错误码
 */
static ssize_t mxc_hdmi_store_hdcp_enable(struct device *dev,
        struct device_attribute *attr, const char *buf, size_t count)
{
    struct mxc_hdmi *hdmi = dev_get_drvdata(dev);
    char event_string[32];
    char *envp[] = { event_string, NULL };
    uint64_t value;
    int ret;

    ret = strict_strtoul(buf, 10, &value);

    if (ret)
        return ret;

    hdmi->hdmi_data.hdcp_enable = value;

    /* Reconfig HDMI for HDCP */
    mxc_hdmi_setup(hdmi, 0);

    if (hdmi->hdmi_data.hdcp_enable == false) {
        sprintf(event_string, "EVENT=hdcpdisable");
        kobject_uevent_env(hdmi->dev.kobj, KOBJ_CHANGE, envp);
    } else {
        sprintf(event_string, "EVENT=hdcpenable");
        kobject_uevent_env(hdmi->dev.kobj, KOBJ_CHANGE, envp);
    }

    return count;

}

static DEVICE_ATTR(hdcp_enable, S_IRUGO | S_IWUSR,
                   mxc_hdmi_show_hdcp_enable, mxc_hdmi_store_hdcp_enable);
#endif

/**
 * @brief 配置 HDMI TX 的输入数据映射与数据填充
 *
 * 依据 hdmi_data.enc_in_format 与 enc_color_depth 查表得到 4bit 的
 * video mapping 编码：RGB 的 8/10/12/16bit 依次为 0x01/0x03/0x05/0x07，
 * YCbCr444 依次为 0x09/0x0B/0x0D/0x0F，YCbCr422 8bit 输入依次为
 * 0x16/0x14/0x12。三种格式中若色深不是 8/10/12/16 之一则直接返回，
 * 不写寄存器；若 enc_in_format 不属于 RGB、YCbCr444、YCbCr422_8BITS
 * （例如 YCBCR422_16BITS 或 XVYCC444），则编码保持初值 0 继续往下执行。
 *
 * 之后写 TX_INVID0：关闭内部 DE 发生器并放入 mapping；再写
 * TX_INSTUFFING 使能 B/R/G 三路 stuffing，并把 TX_GYDATA0/1、
 * TX_RCRDATA0/1、TX_BCBDATA0/1 六个寄存器清 0（DE 无效时输出固定 0）。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_video_sample(struct mxc_hdmi *hdmi)
{
    int     color_format = 0;
    uint8_t val;

    if (hdmi->hdmi_data.enc_in_format == RGB) {
        if (hdmi->hdmi_data.enc_color_depth == 8) {
            color_format = 0x01;
        } else if (hdmi->hdmi_data.enc_color_depth == 10) {
            color_format = 0x03;
        } else if (hdmi->hdmi_data.enc_color_depth == 12) {
            color_format = 0x05;
        } else if (hdmi->hdmi_data.enc_color_depth == 16) {
            color_format = 0x07;
        } else {
            return;
        }
    } else if (hdmi->hdmi_data.enc_in_format == YCBCR444) {
        if (hdmi->hdmi_data.enc_color_depth == 8) {
            color_format = 0x09;
        } else if (hdmi->hdmi_data.enc_color_depth == 10) {
            color_format = 0x0B;
        } else if (hdmi->hdmi_data.enc_color_depth == 12) {
            color_format = 0x0D;
        } else if (hdmi->hdmi_data.enc_color_depth == 16) {
            color_format = 0x0F;
        } else {
            return;
        }
    } else if (hdmi->hdmi_data.enc_in_format == YCBCR422_8BITS) {
        if (hdmi->hdmi_data.enc_color_depth == 8) {
            color_format = 0x16;
        } else if (hdmi->hdmi_data.enc_color_depth == 10) {
            color_format = 0x14;
        } else if (hdmi->hdmi_data.enc_color_depth == 12) {
            color_format = 0x12;
        } else {
            return;
        }
    }

    val = HDMI_TX_INVID0_INTERNAL_DE_GENERATOR_DISABLE | ((color_format << HDMI_TX_INVID0_VIDEO_MAPPING_OFFSET) & HDMI_TX_INVID0_VIDEO_MAPPING_MASK);
    hdmi_writeb(val, HDMI_TX_INVID0);

    /* Enable TX stuffing: When DE is inactive, fix the output data to 0 */
    val = HDMI_TX_INSTUFFING_BDBDATA_STUFFING_ENABLE | HDMI_TX_INSTUFFING_RCRDATA_STUFFING_ENABLE | HDMI_TX_INSTUFFING_GYDATA_STUFFING_ENABLE;
    hdmi_writeb(val, HDMI_TX_INSTUFFING);
    hdmi_writeb(0x0, HDMI_TX_GYDATA0);
    hdmi_writeb(0x0, HDMI_TX_GYDATA1);
    hdmi_writeb(0x0, HDMI_TX_RCRDATA0);
    hdmi_writeb(0x0, HDMI_TX_RCRDATA1);
    hdmi_writeb(0x0, HDMI_TX_BCBDATA0);
    hdmi_writeb(0x0, HDMI_TX_BCBDATA1);
}

/**
 * @brief 判断是否需要进行输入到输出的色彩空间转换
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @return 输入格式与输出格式不同时返回 1，相同返回 0
 */
static int isColorSpaceConversion(struct mxc_hdmi *hdmi)
{
    return (hdmi->hdmi_data.enc_in_format != hdmi->hdmi_data.enc_out_format);
}

/**
 * @brief 判断是否需要进行 YCbCr444 到 YCbCr422 的色度抽头
 *
 * 条件是输出格式为 YCBCR422_8BITS，且输入格式为 RGB 或 YCBCR444。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @return 需要抽头时返回 1，否则返回 0
 */
static int isColorSpaceDecimation(struct mxc_hdmi *hdmi)
{
    return (
        (hdmi->hdmi_data.enc_out_format == YCBCR422_8BITS) && (hdmi->hdmi_data.enc_in_format == RGB || hdmi->hdmi_data.enc_in_format == YCBCR444));
}

/**
 * @brief 判断是否需要进行 YCbCr422 到 YCbCr444 的色度插值
 *
 * 条件是输入格式为 YCBCR422_8BITS，且输出格式为 RGB 或 YCBCR444。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @return 需要插值时返回 1，否则返回 0
 */
static int isColorSpaceInterpolation(struct mxc_hdmi *hdmi)
{
    return (
        (hdmi->hdmi_data.enc_in_format == YCBCR422_8BITS) && (hdmi->hdmi_data.enc_out_format == RGB || hdmi->hdmi_data.enc_out_format == YCBCR444));
}

/**
 * @brief 选择并写入 HDMI CSC 的 3x4 转换系数与缩放值
 *
 * 当输入输出格式不同（需要 CSC）时：若输出为 RGB，取 YUV 到 RGB 的
 * 系数矩阵，色度为 ITU601 时缩放为 1、ITU709 时亦为 1；若输入为 RGB，
 * 取 RGB 到 YUV 的系数矩阵，ITU601/ITU709 两种情况下缩放均为 0。
 * 若没有选中任何矩阵（例如输入输出都不是 RGB 的转换），则填单位矩阵
 * 且 CSC 缩放为 1。
 *
 * 最后把 3x4 系数按 LSB/MSB 顺序依次写入 CSC_COEF_A1..A4、B1..B4、
 * C1..C4，并在 CSC_SCALE 中只更新 CSCSCALE 字段。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void update_csc_coeffs(struct mxc_hdmi *hdmi)
{
    unsigned short csc_coeff[3][4];
    uint32_t       csc_scale = 1;
    uint8_t        val;
    bool           coeff_selected = false;

    if (isColorSpaceConversion(hdmi)) { /* csc needed */
        if (hdmi->hdmi_data.enc_out_format == RGB) {
            if (hdmi->hdmi_data.colorimetry == eITU601) {
                csc_coeff[0][0] = 0x2000;
                csc_coeff[0][1] = 0x6926;
                csc_coeff[0][2] = 0x74fd;
                csc_coeff[0][3] = 0x010e;

                csc_coeff[1][0] = 0x2000;
                csc_coeff[1][1] = 0x2cdd;
                csc_coeff[1][2] = 0x0000;
                csc_coeff[1][3] = 0x7e9a;

                csc_coeff[2][0] = 0x2000;
                csc_coeff[2][1] = 0x0000;
                csc_coeff[2][2] = 0x38b4;
                csc_coeff[2][3] = 0x7e3b;

                csc_scale       = 1;
                coeff_selected  = true;
            } else if (hdmi->hdmi_data.colorimetry == eITU709) {
                csc_coeff[0][0] = 0x2000;
                csc_coeff[0][1] = 0x7106;
                csc_coeff[0][2] = 0x7a02;
                csc_coeff[0][3] = 0x00a7;

                csc_coeff[1][0] = 0x2000;
                csc_coeff[1][1] = 0x3264;
                csc_coeff[1][2] = 0x0000;
                csc_coeff[1][3] = 0x7e6d;

                csc_coeff[2][0] = 0x2000;
                csc_coeff[2][1] = 0x0000;
                csc_coeff[2][2] = 0x3b61;
                csc_coeff[2][3] = 0x7e25;

                csc_scale       = 1;
                coeff_selected  = true;
            }
        } else if (hdmi->hdmi_data.enc_in_format == RGB) {
            if (hdmi->hdmi_data.colorimetry == eITU601) {
                csc_coeff[0][0] = 0x2591;
                csc_coeff[0][1] = 0x1322;
                csc_coeff[0][2] = 0x074b;
                csc_coeff[0][3] = 0x0000;

                csc_coeff[1][0] = 0x6535;
                csc_coeff[1][1] = 0x2000;
                csc_coeff[1][2] = 0x7acc;
                csc_coeff[1][3] = 0x0200;

                csc_coeff[2][0] = 0x6acd;
                csc_coeff[2][1] = 0x7534;
                csc_coeff[2][2] = 0x2000;
                csc_coeff[2][3] = 0x0200;

                csc_scale       = 0;
                coeff_selected  = true;
            } else if (hdmi->hdmi_data.colorimetry == eITU709) {
                csc_coeff[0][0] = 0x2dc5;
                csc_coeff[0][1] = 0x0d9b;
                csc_coeff[0][2] = 0x049e;
                csc_coeff[0][3] = 0x0000;

                csc_coeff[1][0] = 0x62f0;
                csc_coeff[1][1] = 0x2000;
                csc_coeff[1][2] = 0x7d11;
                csc_coeff[1][3] = 0x0200;

                csc_coeff[2][0] = 0x6756;
                csc_coeff[2][1] = 0x78ab;
                csc_coeff[2][2] = 0x2000;
                csc_coeff[2][3] = 0x0200;

                csc_scale       = 0;
                coeff_selected  = true;
            }
        }
    }

    if (!coeff_selected) {
        csc_coeff[0][0] = 0x2000;
        csc_coeff[0][1] = 0x0000;
        csc_coeff[0][2] = 0x0000;
        csc_coeff[0][3] = 0x0000;

        csc_coeff[1][0] = 0x0000;
        csc_coeff[1][1] = 0x2000;
        csc_coeff[1][2] = 0x0000;
        csc_coeff[1][3] = 0x0000;

        csc_coeff[2][0] = 0x0000;
        csc_coeff[2][1] = 0x0000;
        csc_coeff[2][2] = 0x2000;
        csc_coeff[2][3] = 0x0000;

        csc_scale       = 1;
    }

    /* Update CSC parameters in HDMI CSC registers */
    hdmi_writeb((unsigned char)(csc_coeff[0][0] & 0xFF), HDMI_CSC_COEF_A1_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][0] >> 8), HDMI_CSC_COEF_A1_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][1] & 0xFF), HDMI_CSC_COEF_A2_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][1] >> 8), HDMI_CSC_COEF_A2_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][2] & 0xFF), HDMI_CSC_COEF_A3_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][2] >> 8), HDMI_CSC_COEF_A3_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][3] & 0xFF), HDMI_CSC_COEF_A4_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[0][3] >> 8), HDMI_CSC_COEF_A4_MSB);

    hdmi_writeb((unsigned char)(csc_coeff[1][0] & 0xFF), HDMI_CSC_COEF_B1_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][0] >> 8), HDMI_CSC_COEF_B1_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][1] & 0xFF), HDMI_CSC_COEF_B2_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][1] >> 8), HDMI_CSC_COEF_B2_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][2] & 0xFF), HDMI_CSC_COEF_B3_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][2] >> 8), HDMI_CSC_COEF_B3_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][3] & 0xFF), HDMI_CSC_COEF_B4_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[1][3] >> 8), HDMI_CSC_COEF_B4_MSB);

    hdmi_writeb((unsigned char)(csc_coeff[2][0] & 0xFF), HDMI_CSC_COEF_C1_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][0] >> 8), HDMI_CSC_COEF_C1_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][1] & 0xFF), HDMI_CSC_COEF_C2_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][1] >> 8), HDMI_CSC_COEF_C2_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][2] & 0xFF), HDMI_CSC_COEF_C3_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][2] >> 8), HDMI_CSC_COEF_C3_MSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][3] & 0xFF), HDMI_CSC_COEF_C4_LSB);
    hdmi_writeb((unsigned char)(csc_coeff[2][3] >> 8), HDMI_CSC_COEF_C4_MSB);

    val = hdmi_readb(HDMI_CSC_SCALE);
    val &= ~HDMI_CSC_SCALE_CSCSCALE_MASK;
    val |= csc_scale & HDMI_CSC_SCALE_CSCSCALE_MASK;
    hdmi_writeb(val, HDMI_CSC_SCALE);
}

/**
 * @brief 配置 HDMI CSC 模块的插值/抽头模式与色深，并刷新系数
 *
 * 先判断色度处理方式：需要 YCbCr422 到 444 插值时选色度插值公式 1；
 * 需要 444 到 422 抽头时选抽头公式 3；否则两者均为 0（关闭）。
 * 再按 enc_color_depth 把 8/10/12/16bit 映射为 24/30/36/48bpp 写入
 * CSC_SCALE 的色深字段，色深不属于这四种时函数直接返回、不写寄存器。
 * 之后写 CSC_CFG（插值与抽头组合值），并以读改写方式更新 CSC_SCALE，
 * 最后调用 update_csc_coeffs() 写入转换系数。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_video_csc(struct mxc_hdmi *hdmi)
{
    int     color_depth   = 0;
    int     interpolation = HDMI_CSC_CFG_INTMODE_DISABLE;
    int     decimation    = 0;
    uint8_t val;

    /* YCC422 interpolation to 444 mode */
    if (isColorSpaceInterpolation(hdmi)) {
        interpolation = HDMI_CSC_CFG_INTMODE_CHROMA_INT_FORMULA1;
    } else if (isColorSpaceDecimation(hdmi)) {
        decimation = HDMI_CSC_CFG_DECMODE_CHROMA_INT_FORMULA3;
    }

    if (hdmi->hdmi_data.enc_color_depth == 8) {
        color_depth = HDMI_CSC_SCALE_CSC_COLORDE_PTH_24BPP;
    } else if (hdmi->hdmi_data.enc_color_depth == 10) {
        color_depth = HDMI_CSC_SCALE_CSC_COLORDE_PTH_30BPP;
    } else if (hdmi->hdmi_data.enc_color_depth == 12) {
        color_depth = HDMI_CSC_SCALE_CSC_COLORDE_PTH_36BPP;
    } else if (hdmi->hdmi_data.enc_color_depth == 16) {
        color_depth = HDMI_CSC_SCALE_CSC_COLORDE_PTH_48BPP;
    } else {
        return;
    }

    /*configure the CSC registers */
    hdmi_writeb(interpolation | decimation, HDMI_CSC_CFG);
    val = hdmi_readb(HDMI_CSC_SCALE);
    val &= ~HDMI_CSC_SCALE_CSC_COLORDE_PTH_MASK;
    val |= color_depth;
    hdmi_writeb(val, HDMI_CSC_SCALE);

    update_csc_coeffs(hdmi);
}

/**
 * @brief 配置 HDMI 视频 packetizer、像素重复与 YCbCr422 重映射
 *
 * 先按 enc_out_format 选输出选择子：RGB 或 YCbCr444 且色深为 0 时选
 * bypass，色深为 8 时选 bypass（并置 color_depth=4），10/12/16 时分别置
 * color_depth 为 5/6/7 并使用 packetizer；YCbCr422 输出时输出选择子固定
 * 为 YCC422，色深 0/8 对应 16bit、10 对应 20bit、12 对应 24bit 的
 * VP_REMAP 取值。色深或输出格式不受支持时直接返回。
 * 由于 IPU 最大只支持 24bit，函数随后把已算出的 color_depth 强制清 0。
 *
 * 接着写 VP_PR_CD（色深与期望像素重复因子 pix_repet_factor），在
 * VP_STUFF 中打开 PR stuffing；pix_repet_factor 大于 1 时使能像素重复器
 * 作为数据源，否则选择视频 packetizer；再置位 IDEFAULT_PHASE、写
 * VP_REMAP，按 output_select 分别打开 PP、YCC422 或 bypass 通路，
 * 打开 PP 与 YCC422 的 stuffing，最后把 output_select 写入 VP_CONF 的
 * OUTPUT_SELECTOR 字段。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_video_packetize(struct mxc_hdmi *hdmi)
{
    uint32_t               color_depth   = 0;
    uint32_t               remap_size    = HDMI_VP_REMAP_YCC422_16bit;
    uint32_t               output_select = HDMI_VP_CONF_OUTPUT_SELECTOR_PP;
    struct hdmi_data_info *hdmi_data     = &hdmi->hdmi_data;
    uint8_t                val;

    if (hdmi_data->enc_out_format == RGB || hdmi_data->enc_out_format == YCBCR444) {
        if (hdmi_data->enc_color_depth == 0) {
            output_select = HDMI_VP_CONF_OUTPUT_SELECTOR_BYPASS;
        } else if (hdmi_data->enc_color_depth == 8) {
            color_depth   = 4;
            output_select = HDMI_VP_CONF_OUTPUT_SELECTOR_BYPASS;
        } else if (hdmi_data->enc_color_depth == 10) {
            color_depth = 5;
        } else if (hdmi_data->enc_color_depth == 12) {
            color_depth = 6;
        } else if (hdmi_data->enc_color_depth == 16) {
            color_depth = 7;
        } else {
            return;
        }
    } else if (hdmi_data->enc_out_format == YCBCR422_8BITS) {
        if (hdmi_data->enc_color_depth == 0 || hdmi_data->enc_color_depth == 8) {
            remap_size = HDMI_VP_REMAP_YCC422_16bit;
        } else if (hdmi_data->enc_color_depth == 10) {
            remap_size = HDMI_VP_REMAP_YCC422_20bit;
        } else if (hdmi_data->enc_color_depth == 12) {
            remap_size = HDMI_VP_REMAP_YCC422_24bit;
        } else {
            return;
        }

        output_select = HDMI_VP_CONF_OUTPUT_SELECTOR_YCC422;
    } else {
        return;
    }

    /* HDMI not support deep color,
     * because IPU MAX support color depth is 24bit */
    color_depth = 0;

    /* set the packetizer registers */
    val         = ((color_depth << HDMI_VP_PR_CD_COLOR_DEPTH_OFFSET) & HDMI_VP_PR_CD_COLOR_DEPTH_MASK) |
          ((hdmi_data->pix_repet_factor << HDMI_VP_PR_CD_DESIRED_PR_FACTOR_OFFSET) & HDMI_VP_PR_CD_DESIRED_PR_FACTOR_MASK);
    hdmi_writeb(val, HDMI_VP_PR_CD);

    val = hdmi_readb(HDMI_VP_STUFF);
    val &= ~HDMI_VP_STUFF_PR_STUFFING_MASK;
    val |= HDMI_VP_STUFF_PR_STUFFING_STUFFING_MODE;
    hdmi_writeb(val, HDMI_VP_STUFF);

    /* Data from pixel repeater block */
    if (hdmi_data->pix_repet_factor > 1) {
        val = hdmi_readb(HDMI_VP_CONF);
        val &= ~(HDMI_VP_CONF_PR_EN_MASK | HDMI_VP_CONF_BYPASS_SELECT_MASK);
        val |= HDMI_VP_CONF_PR_EN_ENABLE | HDMI_VP_CONF_BYPASS_SELECT_PIX_REPEATER;
        hdmi_writeb(val, HDMI_VP_CONF);
    } else { /* data from packetizer block */
        val = hdmi_readb(HDMI_VP_CONF);
        val &= ~(HDMI_VP_CONF_PR_EN_MASK | HDMI_VP_CONF_BYPASS_SELECT_MASK);
        val |= HDMI_VP_CONF_PR_EN_DISABLE | HDMI_VP_CONF_BYPASS_SELECT_VID_PACKETIZER;
        hdmi_writeb(val, HDMI_VP_CONF);
    }

    val = hdmi_readb(HDMI_VP_STUFF);
    val &= ~HDMI_VP_STUFF_IDEFAULT_PHASE_MASK;
    val |= 1 << HDMI_VP_STUFF_IDEFAULT_PHASE_OFFSET;
    hdmi_writeb(val, HDMI_VP_STUFF);

    hdmi_writeb(remap_size, HDMI_VP_REMAP);

    if (output_select == HDMI_VP_CONF_OUTPUT_SELECTOR_PP) {
        val = hdmi_readb(HDMI_VP_CONF);
        val &= ~(HDMI_VP_CONF_BYPASS_EN_MASK | HDMI_VP_CONF_PP_EN_ENMASK | HDMI_VP_CONF_YCC422_EN_MASK);
        val |= HDMI_VP_CONF_BYPASS_EN_DISABLE | HDMI_VP_CONF_PP_EN_ENABLE | HDMI_VP_CONF_YCC422_EN_DISABLE;
        hdmi_writeb(val, HDMI_VP_CONF);
    } else if (output_select == HDMI_VP_CONF_OUTPUT_SELECTOR_YCC422) {
        val = hdmi_readb(HDMI_VP_CONF);
        val &= ~(HDMI_VP_CONF_BYPASS_EN_MASK | HDMI_VP_CONF_PP_EN_ENMASK | HDMI_VP_CONF_YCC422_EN_MASK);
        val |= HDMI_VP_CONF_BYPASS_EN_DISABLE | HDMI_VP_CONF_PP_EN_DISABLE | HDMI_VP_CONF_YCC422_EN_ENABLE;
        hdmi_writeb(val, HDMI_VP_CONF);
    } else if (output_select == HDMI_VP_CONF_OUTPUT_SELECTOR_BYPASS) {
        val = hdmi_readb(HDMI_VP_CONF);
        val &= ~(HDMI_VP_CONF_BYPASS_EN_MASK | HDMI_VP_CONF_PP_EN_ENMASK | HDMI_VP_CONF_YCC422_EN_MASK);
        val |= HDMI_VP_CONF_BYPASS_EN_ENABLE | HDMI_VP_CONF_PP_EN_DISABLE | HDMI_VP_CONF_YCC422_EN_DISABLE;
        hdmi_writeb(val, HDMI_VP_CONF);
    } else {
        return;
    }

    val = hdmi_readb(HDMI_VP_STUFF);
    val &= ~(HDMI_VP_STUFF_PP_STUFFING_MASK | HDMI_VP_STUFF_YCC422_STUFFING_MASK);
    val |= HDMI_VP_STUFF_PP_STUFFING_STUFFING_MODE | HDMI_VP_STUFF_YCC422_STUFFING_STUFFING_MODE;
    hdmi_writeb(val, HDMI_VP_STUFF);

    val = hdmi_readb(HDMI_VP_CONF);
    val &= ~HDMI_VP_CONF_OUTPUT_SELECTOR_MASK;
    val |= output_select;
    hdmi_writeb(val, HDMI_VP_CONF);
}

/**
 * @brief 设置 HDMI PHY 测试控制寄存器的 TSTCLR 位
 *
 * 读 PHY_TST0，清除 TSTCLR 掩码位，把 bit 按 TSTCLR 偏移写入并写回。
 *
 * @param[in]  hdmi 未使用，仅为保持测试接口统一
 * @param[in]  bit  写入 TSTCLR 字段的位值
 */
static inline void hdmi_phy_test_clear(struct mxc_hdmi *hdmi, unsigned char bit)
{
    uint8_t val = hdmi_readb(HDMI_PHY_TST0);
    val &= ~HDMI_PHY_TST0_TSTCLR_MASK;
    val |= (bit << HDMI_PHY_TST0_TSTCLR_OFFSET) & HDMI_PHY_TST0_TSTCLR_MASK;
    hdmi_writeb(val, HDMI_PHY_TST0);
}

/**
 * @brief 设置 HDMI PHY 测试控制寄存器的 TSTEN 位
 *
 * 读 PHY_TST0，清除 TSTEN 掩码位，把 bit 按 TSTEN 偏移写入并写回。
 *
 * @param[in]  hdmi 未使用，仅为保持测试接口统一
 * @param[in]  bit  写入 TSTEN 字段的位值
 */
static inline void hdmi_phy_test_enable(struct mxc_hdmi *hdmi, unsigned char bit)
{
    uint8_t val = hdmi_readb(HDMI_PHY_TST0);
    val &= ~HDMI_PHY_TST0_TSTEN_MASK;
    val |= (bit << HDMI_PHY_TST0_TSTEN_OFFSET) & HDMI_PHY_TST0_TSTEN_MASK;
    hdmi_writeb(val, HDMI_PHY_TST0);
}

/**
 * @brief 设置 HDMI PHY 测试控制寄存器的 TSTCLK 位
 *
 * 读 PHY_TST0，清除 TSTCLK 掩码位，把 bit 按 TSTCLK 偏移写入并写回。
 *
 * @param[in]  hdmi 未使用，仅为保持测试接口统一
 * @param[in]  bit  写入 TSTCLK 字段的位值
 */
static inline void hdmi_phy_test_clock(struct mxc_hdmi *hdmi, unsigned char bit)
{
    uint8_t val = hdmi_readb(HDMI_PHY_TST0);
    val &= ~HDMI_PHY_TST0_TSTCLK_MASK;
    val |= (bit << HDMI_PHY_TST0_TSTCLK_OFFSET) & HDMI_PHY_TST0_TSTCLK_MASK;
    hdmi_writeb(val, HDMI_PHY_TST0);
}

/**
 * @brief 向 PHY 测试数据输入寄存器 TST1 写入一个字节
 *
 * @param[in]  hdmi 未使用，仅为保持测试接口统一
 * @param[in]  bit  写入 PHY_TST1 的数值
 */
static inline void hdmi_phy_test_din(struct mxc_hdmi *hdmi, unsigned char bit)
{
    hdmi_writeb(bit, HDMI_PHY_TST1);
}

/**
 * @brief 向 PHY 测试数据输出寄存器 TST2 写入一个字节
 *
 * @param[in]  hdmi 未使用，仅为保持测试接口统一
 * @param[in]  bit  写入 PHY_TST2 的数值
 */
static inline void hdmi_phy_test_dout(struct mxc_hdmi *hdmi, unsigned char bit)
{
    hdmi_writeb(bit, HDMI_PHY_TST2);
}

/**
 * @brief 轮询等待 HDMI PHY 内部 I2C 主机操作完成
 *
 * 先读一次 IH_I2CMPHY_STAT0 的低 2 位，为 0 表示尚未完成；循环中每次
 * udelay(1000) 约 1ms、把 msec 递减，计数减到 0 仍未完成则返回 false，
 * 否则重新读取状态位。由于进入循环前已读一次，msec 为 0 时也会轮询一次。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @param[in]  msec 最长等待的毫秒数（作为循环计数使用）
 * @return 状态位非 0 返回 true，超时返回 false
 */
static bool hdmi_phy_wait_i2c_done(struct mxc_hdmi *hdmi, int msec)
{
    unsigned char val = 0;
    val               = hdmi_readb(HDMI_IH_I2CMPHY_STAT0) & 0x3;

    while (val == 0) {
        udelay(1000);

        if (msec-- == 0) {
            return false;
        }

        val = hdmi_readb(HDMI_IH_I2CMPHY_STAT0) & 0x3;
    }

    return true;
}

/**
 * @brief 通过 PHY 内部 I2C 主机向 PHY 寄存器写入 16bit 数据
 *
 * 先向 IH_I2CMPHY_STAT0 写 0xFF 清状态，再写从机地址、数据高字节与低字节，
 * 最后写 OPERATION 触发写操作，并调用 hdmi_phy_wait_i2c_done(hdmi, 1000)
 * 最多等待约 1000ms；等待结果被忽略，失败也会正常返回。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @param[in]  data 待写入的 16bit 数据
 * @param[in]  addr PHY 寄存器地址
 */
static void hdmi_phy_i2c_write(struct mxc_hdmi *hdmi, unsigned short data, unsigned char addr)
{
    hdmi_writeb(0xFF, HDMI_IH_I2CMPHY_STAT0);
    hdmi_writeb(addr, HDMI_PHY_I2CM_ADDRESS_ADDR);
    hdmi_writeb((unsigned char)(data >> 8), HDMI_PHY_I2CM_DATAO_1_ADDR);
    hdmi_writeb((unsigned char)(data >> 0), HDMI_PHY_I2CM_DATAO_0_ADDR);
    hdmi_writeb(HDMI_PHY_I2CM_OPERATION_ADDR_WRITE, HDMI_PHY_I2CM_OPERATION_ADDR);
    hdmi_phy_wait_i2c_done(hdmi, 1000);
}

/**
 * @brief 轮询等待 HDMI EDID（DDC）I2C 主机操作完成
 *
 * 反复读取 IH_I2CM_STAT0 的 bit1（0x2），为 0 表示未完成；每次
 * udelay(1000) 约 1ms 并递减 msec，超时时通过 dev_dbg 输出
 * "HDMI EDID i2c operation time out" 并返回 false。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @param[in]  msec 最长等待的毫秒数（作为循环计数使用）
 * @return 状态位置位返回 true，超时返回 false
 */
static bool hdmi_edid_wait_i2c_done(struct mxc_hdmi *hdmi, int msec)
{
    unsigned char val = 0;
    val               = hdmi_readb(HDMI_IH_I2CM_STAT0) & 0x2;

    while (val == 0) {

        udelay(1000);

        if (msec-- == 0) {
            dev_dbg(hdmi->dev, "HDMI EDID i2c operation time out!!\n");
            return false;
        }

        val = hdmi_readb(HDMI_IH_I2CM_STAT0) & 0x2;
    }

    return true;
}

/**
 * @brief 从 EDID 读取一个字节，支持多段（CEC 扩展块）寻址
 *
 * spointer 取 blockno/2，块内地址取 (blockno%2)*0x80 + addr，从而把
 * 128 字节一块映射到 DDC 的 0x00 或 0x80 偏移。清 IH_I2CM_STAT0 后写
 * I2CM_ADDRESS 与 I2CM_SEGADDR；spointer 为 0 时发普通读操作，
 * 否则发扩展读操作；随后等待最多约 1000ms（结果被忽略），从 I2CM_DATAI
 * 取回数据，再次清状态并返回该字节。
 *
 * @param[in]  hdmi    HDMI 控制器私有数据
 * @param[in]  addr    块内字节偏移（0..127）
 * @param[in]  blockno EDID 块号，用于推导段指针
 * @return 读到的 1 字节 EDID 数据（超时时可能为无效值）
 */
static uint8_t hdmi_edid_i2c_read(struct mxc_hdmi *hdmi, uint8_t addr, uint8_t blockno)
{
    uint8_t spointer    = blockno / 2;
    uint8_t edidaddress = ((blockno % 2) * 0x80) + addr;
    uint8_t data;

    hdmi_writeb(0xFF, HDMI_IH_I2CM_STAT0);
    hdmi_writeb(edidaddress, HDMI_I2CM_ADDRESS);
    hdmi_writeb(spointer, HDMI_I2CM_SEGADDR);

    if (spointer == 0) {
        hdmi_writeb(HDMI_I2CM_OPERATION_READ, HDMI_I2CM_OPERATION);
    } else {
        hdmi_writeb(HDMI_I2CM_OPERATION_READ_EXT, HDMI_I2CM_OPERATION);
    }

    hdmi_edid_wait_i2c_done(hdmi, 1000);
    data = hdmi_readb(HDMI_I2CM_DATAI);
    hdmi_writeb(0xFF, HDMI_IH_I2CM_STAT0);
    return data;
}

static int keepalive = 1;
module_param(keepalive, int, 0644);
MODULE_PARM_DESC(keepalive, "Allow only CEA modes");

/**
 * @brief 控制 HDMI PHY 的掉电使能位 PDZ
 *
 * PHY_CONF0 的 PDZ 为低有效（0 掉电、1 上电），因此 enable 为 1 表示加电。
 * 通过 hdmi_mask_writeb 只修改 PDZ 字段，其它位保持不变。
 *
 * @param[in]  enable 1 上电，0 掉电
 */
static void mxc_hdmi_phy_enable_power(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_PDZ_OFFSET, HDMI_PHY_CONF0_PDZ_MASK);
}

/**
 * @brief 控制 HDMI PHY 的 TMDS 输出使能位 ENTMDS
 *
 * 通过 hdmi_mask_writeb 只修改 PHY_CONF0 的 ENTMDS 字段。
 *
 * @param[in]  enable 1 使能 TMDS，0 关闭
 */
static void mxc_hdmi_phy_enable_tmds(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_ENTMDS_OFFSET, HDMI_PHY_CONF0_ENTMDS_MASK);
}

/**
 * @brief 控制 HDMI PHY gen2 的 PDDQ（掉电）位
 *
 * 通过 hdmi_mask_writeb 只修改 PHY_CONF0 的 GEN2_PDDQ 字段；该位为 1
 * 时 PHY 处于掉电状态。
 *
 * @param[in]  enable 写入 GEN2_PDDQ 字段的值
 */
static void mxc_hdmi_phy_gen2_pddq(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_GEN2_PDDQ_OFFSET, HDMI_PHY_CONF0_GEN2_PDDQ_MASK);
}

/**
 * @brief 控制 HDMI PHY gen2 的发送器上电位 TXPWRON
 *
 * 通过 hdmi_mask_writeb 只修改 PHY_CONF0 的 GEN2_TXPWRON 字段。
 *
 * @param[in]  enable 1 打开 gen2 发送器电源，0 关闭
 */
static void mxc_hdmi_phy_gen2_txpwron(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_GEN2_TXPWRON_OFFSET, HDMI_PHY_CONF0_GEN2_TXPWRON_MASK);
}

#if 0

/**
 * @brief 控制 HDMI PHY gen2 的增强 HPD 接收检测位（被 #if 0 屏蔽）
 *
 * 通过 hdmi_mask_writeb 修改 PHY_CONF0 的 GEN2_ENHPDRXSENSE 字段；
 * 当前整段代码被 #if 0 包裹，未参与编译。
 *
 * @param[in]  enable 写入 GEN2_ENHPDRXSENSE 字段的值
 */
static void mxc_hdmi_phy_gen2_enhpdrxsense(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0,
                     HDMI_PHY_CONF0_GEN2_ENHPDRXSENSE_OFFSET,
                     HDMI_PHY_CONF0_GEN2_ENHPDRXSENSE_MASK);
}
#endif

/**
 * @brief 选择 HDMI PHY 的 DE（数据使能）信号极性
 *
 * 通过 hdmi_mask_writeb 修改 PHY_CONF0 的 SELDATAENPOL 字段。
 *
 * @param[in]  enable 写入 SELDATAENPOL 字段的值
 */
static void mxc_hdmi_phy_sel_data_en_pol(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_SELDATAENPOL_OFFSET, HDMI_PHY_CONF0_SELDATAENPOL_MASK);
}

/**
 * @brief 选择 HDMI PHY 的接口控制方式（SELDIPIF）
 *
 * 通过 hdmi_mask_writeb 修改 PHY_CONF0 的 SELDIPIF 字段；PHY 初始化时
 * 以 0 调用，使 PHY 接收来自 HDMI TX 控制器的并行视频接口信号。
 *
 * @param[in]  enable 写入 SELDIPIF 字段的值
 */
static void mxc_hdmi_phy_sel_interface_control(uint8_t enable)
{
    hdmi_mask_writeb(enable, HDMI_PHY_CONF0, HDMI_PHY_CONF0_SELDIPIF_OFFSET, HDMI_PHY_CONF0_SELDIPIF_MASK);
}

/**
 * @brief 按像素时钟与色深配置 HDMI PHY（PLL、均衡、端接）并等待 PLL 锁定
 *
 * 处理流程：
 * 1. 参数检查：pRep 非 0 直接返回 false；cRes 为 0 视为 8bit；cRes 只允许
 *    8 或 12，其它值（含 10）立即返回 false，因此后面各 switch 的
 *    case 10 分支实际不可达。
 * 2. 按 cscOn 写 MC_FLOWCTRL，选择 CSC 位于通路中还是旁路。
 * 3. 关闭 gen2 发送器、置 PDDQ；对 MC_PHYRSTZ 先 deassert 再 assert 复位
 *    PHY，并 assert MC_HEACPHY_RST；通过 PHY_TST0 的 TSTCLR 读写把
 *    PHY I2CM 从机地址设为 PHY_GEN2。
 * 4. 若 mPixelClock 为负则报错返回 false。
 * 5. 按像素时钟四档（不大于 45.25MHz、92.5MHz、148.5MHz、更大）配合
 *    色深，用 hdmi_phy_i2c_write 写 PHY 寄存器 0x06（PLL/MPLL 配置）与
 *    0x15（GMPCTRL）。
 * 6. 再按像素时钟六档（不超过 54MHz、58.4MHz、72MHz、74.25MHz、
 *    118.8MHz、216MHz，否则报错返回 false）写 0x10（CURRCTRL）。
 * 7. 写固定值：0x13、0x17、0x19（133 欧端接）、0x09（预加重）、
 *    0x0E（电平），若 phy_config 中 reg_cksymtx/reg_vlev 非 0 则以板级值
 *    覆盖 0x09/0x0E；再写 0x05 去掉时钟端接。
 * 8. 像素时钟大于 148.5MHz 时额外写 0x09=0x800b、0x0E=0x0129。
 * 9. PHY 上电：PDZ 置 1，TMDS 使能先 0 后 1 产生跳变，gen2 发送器上电
 *    并清 PDDQ；随后以 4 次约 1ms 的轮询等待 PHY_STAT0 的 TX_PHY_LOCK
 *    置位，超时打印 "PHY PLL not locked" 并返回 false。
 *
 * @param[in]  hdmi  HDMI 控制器私有数据（提供像素时钟与板级 PHY 配置）
 * @param[in]  pRep  像素重复因子，非 0 时配置失败
 * @param[in]  cRes  色深，0 按 8bit 处理，仅 8 与 12 被接受
 * @param[in]  cscOn 非 0 时把 CSC 放在通路中，否则旁路
 * @return 成功时返回 true（1）；参数非法、色深不支持、像素时钟越界或
 *         PLL 未锁定时返回 false（0）
 * @note 三个像素时钟分组中 cRes==12 的 case 缺少 break，会顺序落入
 *       default 分支返回 false，导致 45.25MHz 以上时钟的 12bit 配置恒失败；
 *       属代码现状，本批仅登记不改。
 */
static int hdmi_phy_configure(struct mxc_hdmi *hdmi, unsigned char pRep, unsigned char cRes, int cscOn)
{
    uint8_t val;
    uint8_t msec;

    /* color resolution 0 is 8 bit colour depth */
    if (cRes == 0) {
        cRes = 8;
    }

    if (pRep != 0) {
        return false;
    } else if (cRes != 8 && cRes != 12) {
        return false;
    }

    /* Enable csc path */
    if (cscOn) {
        val = HDMI_MC_FLOWCTRL_FEED_THROUGH_OFF_CSC_IN_PATH;
    } else {
        val = HDMI_MC_FLOWCTRL_FEED_THROUGH_OFF_CSC_BYPASS;
    }

    hdmi_writeb(val, HDMI_MC_FLOWCTRL);

    /* gen2 tx power off */
    mxc_hdmi_phy_gen2_txpwron(0);

    /* gen2 pddq */
    mxc_hdmi_phy_gen2_pddq(1);

    /* PHY reset */
    hdmi_writeb(HDMI_MC_PHYRSTZ_DEASSERT, HDMI_MC_PHYRSTZ);
    hdmi_writeb(HDMI_MC_PHYRSTZ_ASSERT, HDMI_MC_PHYRSTZ);

    hdmi_writeb(HDMI_MC_HEACPHY_RST_ASSERT, HDMI_MC_HEACPHY_RST);

    hdmi_phy_test_clear(hdmi, 1);
    hdmi_writeb(HDMI_PHY_I2CM_SLAVE_ADDR_PHY_GEN2, HDMI_PHY_I2CM_SLAVE_ADDR);
    hdmi_phy_test_clear(hdmi, 0);

    if (hdmi->hdmi_data.video_mode.mPixelClock < 0) {
        dev_dbg(hdmi->dev, "Pixel clock (%d) must be positive\n", hdmi->hdmi_data.video_mode.mPixelClock);
        return false;
    }

    if (hdmi->hdmi_data.video_mode.mPixelClock <= 45250000) {
        switch (cRes) {
            case 8:
                /* PLL/MPLL Cfg */
                hdmi_phy_i2c_write(hdmi, 0x01e0, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0000, 0x15); /* GMPCTRL */
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x21e1, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0000, 0x15);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x41e2, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0000, 0x15);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 92500000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x0140, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0005, 0x15);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x2141, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0005, 0x15);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x4142, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x0005, 0x15);

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 148500000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x00a0, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000a, 0x15);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x20a1, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000a, 0x15);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x40a2, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000a, 0x15);

            default:
                return false;
        }
    } else {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x00a0, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000a, 0x15);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x2001, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000f, 0x15);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x4002, 0x06);
                hdmi_phy_i2c_write(hdmi, 0x000f, 0x15);

            default:
                return false;
        }
    }

    if (hdmi->hdmi_data.video_mode.mPixelClock <= 54000000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10); /* CURRCTRL */
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 58400000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 72000000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 74250000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x0b5c, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 118800000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            default:
                return false;
        }
    } else if (hdmi->hdmi_data.video_mode.mPixelClock <= 216000000) {
        switch (cRes) {
            case 8:
                hdmi_phy_i2c_write(hdmi, 0x06dc, 0x10);
                break;

            case 10:
                hdmi_phy_i2c_write(hdmi, 0x0b5c, 0x10);
                break;

            case 12:
                hdmi_phy_i2c_write(hdmi, 0x091c, 0x10);
                break;

            default:
                return false;
        }
    } else {
        dev_err(hdmi->dev, "Pixel clock %d - unsupported by HDMI\n", hdmi->hdmi_data.video_mode.mPixelClock);
        return false;
    }

    hdmi_phy_i2c_write(hdmi, 0x0000, 0x13); /* PLLPHBYCTRL */
    hdmi_phy_i2c_write(hdmi, 0x0006, 0x17);
    /* RESISTANCE TERM 133Ohm Cfg */
    hdmi_phy_i2c_write(hdmi, 0x0005, 0x19); /* TXTERM */
    /* PREEMP Cgf 0.00 */
    hdmi_phy_i2c_write(hdmi, 0x800d, 0x09); /* CKSYMTXCTRL */
    /* TX/CK LVL 10 */
    hdmi_phy_i2c_write(hdmi, 0x01ad, 0x0E); /* VLEVCTRL */

    /* Board specific setting for PHY register 0x09, 0x0e to pass HCT */
    if (hdmi->phy_config.reg_cksymtx != 0) {
        hdmi_phy_i2c_write(hdmi, hdmi->phy_config.reg_cksymtx, 0x09);
    }

    if (hdmi->phy_config.reg_vlev != 0) {
        hdmi_phy_i2c_write(hdmi, hdmi->phy_config.reg_vlev, 0x0E);
    }

    /* REMOVE CLK TERM */
    hdmi_phy_i2c_write(hdmi, 0x8000, 0x05); /* CKCALCTRL */

    if (hdmi->hdmi_data.video_mode.mPixelClock > 148500000) {
        hdmi_phy_i2c_write(hdmi, 0x800b, 0x09);
        hdmi_phy_i2c_write(hdmi, 0x0129, 0x0E);
    }

    mxc_hdmi_phy_enable_power(1);

    /* toggle TMDS enable */
    mxc_hdmi_phy_enable_tmds(0);
    mxc_hdmi_phy_enable_tmds(1);

    /* gen2 tx power on */
    mxc_hdmi_phy_gen2_txpwron(1);
    mxc_hdmi_phy_gen2_pddq(0);

    /*Wait for PHY PLL lock */
    msec = 4;
    val  = hdmi_readb(HDMI_PHY_STAT0) & HDMI_PHY_TX_PHY_LOCK;

    while (val == 0) {
        udelay(1000);

        if (msec-- == 0) {
            dev_dbg(hdmi->dev, "PHY PLL not locked\n");
            return false;
        }

        val = hdmi_readb(HDMI_PHY_STAT0) & HDMI_PHY_TX_PHY_LOCK;
    }

    return true;
}

/**
 * @brief 初始化 HDMI PHY 并使能溢出中断
 *
 * 若帧缓冲尚未注册（fb_reg 为假）或线缆未插入（cable_plugin 为假）则
 * 直接返回，避免像素时钟被门控时 PHY 产生无法清除的溢出中断。
 * csc 通路只在需要色彩空间转换且非 DVI 模式时打开。
 * 按 PHY 规范把序列执行两遍：选择 DE 极性、选择接口控制、关闭 TMDS、
 * PHY 掉电，然后调用 hdmi_phy_configure(hdmi, 0, 8, cscon)（返回值被忽略）。
 * 结束后置 phy_enabled 为真；HDMI 模式下再调用
 * hdmi_enable_overflow_interrupts() 打开 FC_STAT2 溢出中断。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_phy_init(struct mxc_hdmi *hdmi)
{
    int  i;
    bool cscon = false;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* Never do phy init if pixel clock is gated.
     * Otherwise HDMI PHY will get messed up and generate an overflow
     * interrupt that can't be cleared or detected by accessing the
     * status register. */
    if (!hdmi->fb_reg || !hdmi->cable_plugin) {
        return;
    }

    /*check csc whether needed activated in HDMI mode */
    cscon = (isColorSpaceConversion(hdmi) && !hdmi->hdmi_data.video_mode.mDVI);

    /* HDMI Phy spec says to do the phy initialization sequence twice */
    for (i = 0; i < 2; i++) {
        mxc_hdmi_phy_sel_data_en_pol(1);
        mxc_hdmi_phy_sel_interface_control(0);
        mxc_hdmi_phy_enable_tmds(0);
        mxc_hdmi_phy_enable_power(0);

        /* Enable CSC */
        hdmi_phy_configure(hdmi, 0, 8, cscon);
    }

    hdmi->phy_enabled = true;

    if (!hdmi->hdmi_data.video_mode.mDVI) {
        hdmi_enable_overflow_interrupts();
    }
}

/**
 * @brief 填写 AVI InfoFrame 的各个数据字节
 *
 * 先用 fbi->var 转换出当前模式，再在 fbi->modelist 中找最接近的 EDID 模式，
 * 依据其 FB_VMODE_ASPECT_16_9 标志决定宽高比；modelist 为空时按 4:3 处理。
 *
 * 写入的寄存器依次为：
 * - FC_AVICONF0：像素格式（YCbCr444/YCbCr422/RGB）、下扫描信息、激活格式
 *   信息存在、无条带数据；
 * - FC_AVICONF1：色度（XVYCC 为扩展信息、非 RGB 时按 ITU601 用 SMPTE、
 *   ITU709 用 ITUR、RGB 为无数据）、编码宽高比与激活宽高比；
 * - FC_AVICONF2：IT 内容无数据、扩展色度、RGB 量化默认、无缩放；
 * - FC_AVIVID：当前 vic；
 * - FC_PRCONF：输入像素重复因子加 1 与输出像素重复因子；
 * - FC_AVICONF3：图形内容类型与有限量化范围；
 * - FC_AVIETB0/1、AVISBB0/1、AVIELB0/1、AVISRB0/1 全部清 0。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_config_AVI(struct mxc_hdmi *hdmi)
{
    uint8_t                    val;
    uint8_t                    pix_fmt;
    uint8_t                    under_scan;
    uint8_t                    act_ratio, coded_ratio, colorimetry, ext_colorimetry;
    struct fb_videomode        mode;
    const struct fb_videomode *edid_mode;
    bool                       aspect_16_9;

    dev_dbg(hdmi->dev, "set up AVI frame\n");

    frame_buffer_var_to_videomode(&mode, &hdmi->fbi->var);

    /* Use mode from list extracted from EDID to get aspect ratio */
    if (!list_empty(&hdmi->fbi->modelist)) {
        edid_mode = fb_find_nearest_mode(&mode, &hdmi->fbi->modelist);

        if (edid_mode->vmode & FB_VMODE_ASPECT_16_9) {
            aspect_16_9 = true;
        } else {
            aspect_16_9 = false;
        }
    } else {
        aspect_16_9 = false;
    }

    /********************************************
     * AVI Data Byte 1
     ********************************************/
    if (hdmi->hdmi_data.enc_out_format == YCBCR444) {
        pix_fmt = HDMI_FC_AVICONF0_PIX_FMT_YCBCR444;
    } else if (hdmi->hdmi_data.enc_out_format == YCBCR422_8BITS) {
        pix_fmt = HDMI_FC_AVICONF0_PIX_FMT_YCBCR422;
    } else {
        pix_fmt = HDMI_FC_AVICONF0_PIX_FMT_RGB;
    }

    if (hdmi->edid_cfg.cea_underscan) {
        under_scan = HDMI_FC_AVICONF0_SCAN_INFO_UNDERSCAN;
    } else {
        under_scan = HDMI_FC_AVICONF0_SCAN_INFO_NODATA;
    }

    /*
     * Active format identification data is present in the AVI InfoFrame.
     * Under scan info, no bar data
     */
    val = pix_fmt | under_scan | HDMI_FC_AVICONF0_ACTIVE_FMT_INFO_PRESENT | HDMI_FC_AVICONF0_BAR_DATA_NO_DATA;

    hdmi_writeb(val, HDMI_FC_AVICONF0);

    /********************************************
     * AVI Data Byte 2
     ********************************************/

    /*  Set the Aspect Ratio */
    if (aspect_16_9) {
        act_ratio   = HDMI_FC_AVICONF1_ACTIVE_ASPECT_RATIO_16_9;
        coded_ratio = HDMI_FC_AVICONF1_CODED_ASPECT_RATIO_16_9;
    } else {
        act_ratio   = HDMI_FC_AVICONF1_ACTIVE_ASPECT_RATIO_4_3;
        coded_ratio = HDMI_FC_AVICONF1_CODED_ASPECT_RATIO_4_3;
    }

    /* Set up colorimetry */
    if (hdmi->hdmi_data.enc_out_format == XVYCC444) {
        colorimetry = HDMI_FC_AVICONF1_COLORIMETRY_EXTENDED_INFO;

        if (hdmi->hdmi_data.colorimetry == eITU601) {
            ext_colorimetry = HDMI_FC_AVICONF2_EXT_COLORIMETRY_XVYCC601;
        } else { /* hdmi->hdmi_data.colorimetry == eITU709 */
            ext_colorimetry = HDMI_FC_AVICONF2_EXT_COLORIMETRY_XVYCC709;
        }
    } else if (hdmi->hdmi_data.enc_out_format != RGB) {
        if (hdmi->hdmi_data.colorimetry == eITU601) {
            colorimetry = HDMI_FC_AVICONF1_COLORIMETRY_SMPTE;
        } else { /* hdmi->hdmi_data.colorimetry == eITU709 */
            colorimetry = HDMI_FC_AVICONF1_COLORIMETRY_ITUR;
        }

        ext_colorimetry = HDMI_FC_AVICONF2_EXT_COLORIMETRY_XVYCC601;
    } else { /* Carries no data */
        colorimetry     = HDMI_FC_AVICONF1_COLORIMETRY_NO_DATA;
        ext_colorimetry = HDMI_FC_AVICONF2_EXT_COLORIMETRY_XVYCC601;
    }

    val = colorimetry | coded_ratio | act_ratio;
    hdmi_writeb(val, HDMI_FC_AVICONF1);

    /********************************************
     * AVI Data Byte 3
     ********************************************/

    val = HDMI_FC_AVICONF2_IT_CONTENT_NO_DATA | ext_colorimetry | HDMI_FC_AVICONF2_RGB_QUANT_DEFAULT | HDMI_FC_AVICONF2_SCALING_NONE;
    hdmi_writeb(val, HDMI_FC_AVICONF2);

    /********************************************
     * AVI Data Byte 4
     ********************************************/
    hdmi_writeb(hdmi->vic, HDMI_FC_AVIVID);

    /********************************************
     * AVI Data Byte 5
     ********************************************/

    /* Set up input and output pixel repetition */
    val = (((hdmi->hdmi_data.video_mode.mPixelRepetitionInput + 1) << HDMI_FC_PRCONF_INCOMING_PR_FACTOR_OFFSET) &
           HDMI_FC_PRCONF_INCOMING_PR_FACTOR_MASK) |
          ((hdmi->hdmi_data.video_mode.mPixelRepetitionOutput << HDMI_FC_PRCONF_OUTPUT_PR_FACTOR_OFFSET) & HDMI_FC_PRCONF_OUTPUT_PR_FACTOR_MASK);
    hdmi_writeb(val, HDMI_FC_PRCONF);

    /* IT Content and quantization range = don't care */
    val = HDMI_FC_AVICONF3_IT_CONTENT_TYPE_GRAPHICS | HDMI_FC_AVICONF3_QUANT_RANGE_LIMITED;
    hdmi_writeb(val, HDMI_FC_AVICONF3);

    /********************************************
     * AVI Data Bytes 6-13
     ********************************************/
    hdmi_writeb(0, HDMI_FC_AVIETB0);
    hdmi_writeb(0, HDMI_FC_AVIETB1);
    hdmi_writeb(0, HDMI_FC_AVISBB0);
    hdmi_writeb(0, HDMI_FC_AVISBB1);
    hdmi_writeb(0, HDMI_FC_AVIELB0);
    hdmi_writeb(0, HDMI_FC_AVIELB1);
    hdmi_writeb(0, HDMI_FC_AVISRB0);
    hdmi_writeb(0, HDMI_FC_AVISRB1);
}

/**
 * @brief 配置视频合成器的输入时序参数
 *
 * 由 fbi->var 得到 fb_videomode 后填充 hdmi_data.video_mode：水平/垂直
 * 同步极性取自 sync 的 FB_SYNC_HOR_HIGH_ACT/FB_SYNC_VERT_HIGH_ACT 位，
 * 隔行标志取自 FB_VMODE_INTERLACED，像素时钟由
 * (xres+左右边距+hsync_len) x (yres+上下边距+vsync_len) x refresh 计算
 * （而不是直接使用 var.pixclock）。
 *
 * 随后写 FC_INVIDCONF：VSYNC/HSYNC/DE 极性、R_V_BLANK 极性（vic 为 39
 * 时强制高有效，否则跟随隔行标志）、隔行/逐行、DVI/HDMI 模式；再依次写
 * 水平与垂直有效像素（INHACTV1/0、INVACTV1/0）、水平消隐
 * （左右边距加 hsync_len，INHBLANK1/0）、垂直消隐（上下边距加
 * vsync_len，INVBLANK）、HSYNC 延迟（右边距）、VSYNC 延迟（下边距）、
 * HSYNC 宽度与 VSYNC 宽度。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_av_composer(struct mxc_hdmi *hdmi)
{
    uint8_t                   inv_val;
    struct frame_buffer_info *fbi = hdmi->fbi;
    struct fb_videomode       fb_mode;
    struct hdmi_vmode        *vmode = &hdmi->hdmi_data.video_mode;
    int                       hblank, vblank;

    frame_buffer_var_to_videomode(&fb_mode, &fbi->var);

    vmode->mHSyncPolarity = ((fb_mode.sync & FB_SYNC_HOR_HIGH_ACT) != 0);
    vmode->mVSyncPolarity = ((fb_mode.sync & FB_SYNC_VERT_HIGH_ACT) != 0);
    vmode->mInterlaced    = ((fb_mode.vmode & FB_VMODE_INTERLACED) != 0);
    vmode->mPixelClock    = (fb_mode.xres + fb_mode.left_margin + fb_mode.right_margin + fb_mode.hsync_len) *
                         (fb_mode.yres + fb_mode.upper_margin + fb_mode.lower_margin + fb_mode.vsync_len) * fb_mode.refresh;

    dev_dbg(hdmi->dev, "final pixclk = %d\n", vmode->mPixelClock);

    /* Set up HDMI_FC_INVIDCONF */
    inv_val = (vmode->mVSyncPolarity ? HDMI_FC_INVIDCONF_VSYNC_IN_POLARITY_ACTIVE_HIGH : HDMI_FC_INVIDCONF_VSYNC_IN_POLARITY_ACTIVE_LOW);

    inv_val |= (vmode->mHSyncPolarity ? HDMI_FC_INVIDCONF_HSYNC_IN_POLARITY_ACTIVE_HIGH : HDMI_FC_INVIDCONF_HSYNC_IN_POLARITY_ACTIVE_LOW);

    inv_val |= (vmode->mDataEnablePolarity ? HDMI_FC_INVIDCONF_DE_IN_POLARITY_ACTIVE_HIGH : HDMI_FC_INVIDCONF_DE_IN_POLARITY_ACTIVE_LOW);

    if (hdmi->vic == 39) {
        inv_val |= HDMI_FC_INVIDCONF_R_V_BLANK_IN_OSC_ACTIVE_HIGH;
    } else {
        inv_val |= (vmode->mInterlaced ? HDMI_FC_INVIDCONF_R_V_BLANK_IN_OSC_ACTIVE_HIGH : HDMI_FC_INVIDCONF_R_V_BLANK_IN_OSC_ACTIVE_LOW);
    }

    inv_val |= (vmode->mInterlaced ? HDMI_FC_INVIDCONF_IN_I_P_INTERLACED : HDMI_FC_INVIDCONF_IN_I_P_PROGRESSIVE);

    inv_val |= (vmode->mDVI ? HDMI_FC_INVIDCONF_DVI_MODEZ_DVI_MODE : HDMI_FC_INVIDCONF_DVI_MODEZ_HDMI_MODE);

    hdmi_writeb(inv_val, HDMI_FC_INVIDCONF);

    /* Set up horizontal active pixel region width */
    hdmi_writeb(fb_mode.xres >> 8, HDMI_FC_INHACTV1);
    hdmi_writeb(fb_mode.xres, HDMI_FC_INHACTV0);

    /* Set up vertical blanking pixel region width */
    hdmi_writeb(fb_mode.yres >> 8, HDMI_FC_INVACTV1);
    hdmi_writeb(fb_mode.yres, HDMI_FC_INVACTV0);

    /* Set up horizontal blanking pixel region width */
    hblank = fb_mode.left_margin + fb_mode.right_margin + fb_mode.hsync_len;
    hdmi_writeb(hblank >> 8, HDMI_FC_INHBLANK1);
    hdmi_writeb(hblank, HDMI_FC_INHBLANK0);

    /* Set up vertical blanking pixel region width */
    vblank = fb_mode.upper_margin + fb_mode.lower_margin + fb_mode.vsync_len;
    hdmi_writeb(vblank, HDMI_FC_INVBLANK);

    /* Set up HSYNC active edge delay width (in pixel clks) */
    hdmi_writeb(fb_mode.right_margin >> 8, HDMI_FC_HSYNCINDELAY1);
    hdmi_writeb(fb_mode.right_margin, HDMI_FC_HSYNCINDELAY0);

    /* Set up VSYNC active edge delay (in pixel clks) */
    hdmi_writeb(fb_mode.lower_margin, HDMI_FC_VSYNCINDELAY);

    /* Set up HSYNC active pulse width (in pixel clks) */
    hdmi_writeb(fb_mode.hsync_len >> 8, HDMI_FC_HSYNCINWIDTH1);
    hdmi_writeb(fb_mode.hsync_len, HDMI_FC_HSYNCINWIDTH0);

    /* Set up VSYNC active edge delay (in pixel clks) */
    hdmi_writeb(fb_mode.vsync_len, HDMI_FC_VSYNCINWIDTH);

    dev_dbg(hdmi->dev, "%s exit\n", __func__);
}

/**
 * @brief 用外部提供的 EDID 数据替换并解析显示模式
 *
 * 先校验 hdmi（未直接使用）、edid、cfg、fbi 指针，任一为空返回 -EINVAL；
 * 把 edid 前 4 个 EDID_LENGTH（共 512 字节）与 cfg 清零。
 * 校验 override_length 不小于 128 且前三字节为 00 FF FF，否则输出
 * "EDID head check failed" 并返回 -ENOENT；随后拷贝第一个 128 字节块。
 * 扩展块数取自第一块的 0x7E 字节（值为 255 时按 0 处理），若
 * (extblknum+1)x128 超出 override_length，则改用 (override_length>>7)-1。
 * 若存在扩展块，再拷贝第二块并用 fb_edid_to_monspecs 解析第一块、
 * 用 mxc_edid_parse_ext_block 解析第二块；扩展块数大于 1 时对
 * j=2..extblknum 各解析 override[j*128] 指向的块。
 *
 * @param[in]  hdmi            HDMI 控制器私有数据（仅用于日志）
 * @param[out] edid            输出的 512 字节 EDID 缓冲区
 * @param[out] cfg             输出的 EDID 能力配置
 * @param[in,out] fbi          帧缓冲信息，其 monspecs 被清零并重新填充
 * @param[in]  override        外部 EDID 数据
 * @param[in]  override_length 外部 EDID 数据长度（字节）
 * @return 成功返回 0，参数非法返回 -EINVAL，头部校验或解析失败返回 -ENOENT
 */
static int mxc_edid_override(
    struct mxc_hdmi *hdmi, unsigned char *edid, struct mxc_edid_cfg *cfg, struct frame_buffer_info *fbi, unsigned char *override, int override_length)
{
    int extblknum;
    int j, ret;

    if (!edid || !cfg || !fbi) {
        return -EINVAL;
    }

    /* reset edid data zero */
    memset(edid, 0, EDID_LENGTH * 4);
    memset(cfg, 0, sizeof(struct mxc_edid_cfg));

    /* Check first three byte of EDID head */
    if ((override_length < 128) || (override[0] != 0x00) || (override[1] != 0xFF) || (override[2] != 0xFF)) {
        dev_info(hdmi->dev, "EDID head check failed!");
        return -ENOENT;
    }

    memcpy(edid, override, 128);

    extblknum = edid[0x7E];

    if (extblknum == 255) {
        extblknum = 0;
    }

    if (((extblknum + 1) * 128) > override_length) {
        extblknum = (override_length >> 7) - 1;
    }

    if (extblknum) {
        memcpy(&edid[EDID_LENGTH], &override[128], 128);
    }

    /* edid first block parsing */
    memset(&fbi->monspecs, 0, sizeof(fbi->monspecs));
    fb_edid_to_monspecs(edid, &fbi->monspecs);

    if (extblknum) {
        ret = mxc_edid_parse_ext_block(edid + EDID_LENGTH, cfg, &fbi->monspecs);

        if (ret < 0) {
            return -ENOENT;
        }
    }

    /* need read segment block? */
    if (extblknum > 1) {
        for (j = 2; j <= extblknum; j++) {
            /* edid ext block parsing */
            ret = mxc_edid_parse_ext_block(&override[j * 128], cfg, &fbi->monspecs);

            if (ret < 0) {
                return -ENOENT;
            }
        }
    }

    return 0;
}

/**
 * @brief 通过 HDMI 控制器内置 I2C 主机（DDC）直接读取并解析 EDID
 *
 * 先初始化 I2CM：DIV 清 0，配置慢速/快速 SCL 的高低电平计数，设置从机
 * 地址 0x50 与段地址 0x30，设置 INT 的 DONE 极性以及 CTLINT 的
 * NAC/仲裁极性。随后把 edid 前 4 个 EDID_LENGTH（512 字节）与 cfg 清零。
 * 用 hdmi_edid_i2c_read 读第 0 块的前三字节，若不是 00 FF FF 则输出
 * "EDID head check failed" 并返回 -ENOENT；否则连续读 128 字节第一块。
 * 扩展块数取自 edid[0x7E]，非 0 时再读第 1 块到 edid 的第二个块区。
 * 随后用 fb_edid_to_monspecs 解析第一块，并对 edid+EDID_LENGTH 调用
 * mxc_edid_parse_ext_block（失败返回 -ENOENT）；扩展块数大于 1 时，
 * 对 j=1..extblknum 循环读取并解析。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @param[out] edid 输出的 EDID 缓冲区，至少 4 个 EDID_LENGTH 字节
 * @param[out] cfg  输出的 EDID 能力配置
 * @param[in,out] fbi 帧缓冲信息，其 monspecs 被清零并重新填充
 * @return 成功返回 0，参数为空返回 -EINVAL，头部校验或扩展块解析失败返回 -ENOENT
 * @note 扩展块循环中使用未初始化的 tmpedid 且只写 *(tmpedid+1) 这一个
 *       字节，随后却按 tmpedid+EDID_LENGTH 解析（越过 128 字节数组边界）；
 *       另外 edid[0x7E] 为无符号字节，赋值给 int 后判断 extblknum 小于 0
 *       永远不成立；属代码现状，本批仅登记不改。
 */
static int mxc_edid_read_internal(struct mxc_hdmi *hdmi, unsigned char *edid, struct mxc_edid_cfg *cfg, struct frame_buffer_info *fbi)
{
    int            extblknum;
    int            i, j, ret;
    unsigned char *ediddata = edid;
    unsigned char  tmpedid[EDID_LENGTH];

    dev_info(hdmi->dev, "%s\n", __func__);

    if (!edid || !cfg || !fbi) {
        return -EINVAL;
    }

    /* init HDMI I2CM for read edid*/
    hdmi_writeb(0x0, HDMI_I2CM_DIV);
    hdmi_writeb(0x00, HDMI_I2CM_SS_SCL_HCNT_1_ADDR);
    hdmi_writeb(0x79, HDMI_I2CM_SS_SCL_HCNT_0_ADDR);
    hdmi_writeb(0x00, HDMI_I2CM_SS_SCL_LCNT_1_ADDR);
    hdmi_writeb(0x91, HDMI_I2CM_SS_SCL_LCNT_0_ADDR);

    hdmi_writeb(0x00, HDMI_I2CM_FS_SCL_HCNT_1_ADDR);
    hdmi_writeb(0x0F, HDMI_I2CM_FS_SCL_HCNT_0_ADDR);
    hdmi_writeb(0x00, HDMI_I2CM_FS_SCL_LCNT_1_ADDR);
    hdmi_writeb(0x21, HDMI_I2CM_FS_SCL_LCNT_0_ADDR);

    hdmi_writeb(0x50, HDMI_I2CM_SLAVE);
    hdmi_writeb(0x30, HDMI_I2CM_SEGADDR);

    /* Umask edid interrupt */
    hdmi_writeb(HDMI_I2CM_INT_DONE_POL, HDMI_I2CM_INT);

    hdmi_writeb(HDMI_I2CM_CTLINT_NAC_POL | HDMI_I2CM_CTLINT_ARBITRATION_POL, HDMI_I2CM_CTLINT);

    /* reset edid data zero */
    memset(edid, 0, EDID_LENGTH * 4);
    memset(cfg, 0, sizeof(struct mxc_edid_cfg));

    /* Check first three byte of EDID head */
    if (!(hdmi_edid_i2c_read(hdmi, 0, 0) == 0x00) || !(hdmi_edid_i2c_read(hdmi, 1, 0) == 0xFF) || !(hdmi_edid_i2c_read(hdmi, 2, 0) == 0xFF)) {
        dev_info(hdmi->dev, "EDID head check failed!");
        return -ENOENT;
    }

    for (i = 0; i < 128; i++) {
        *ediddata = hdmi_edid_i2c_read(hdmi, i, 0);
        ediddata++;
    }

    extblknum = edid[0x7E];

    if (extblknum < 0) {
        return extblknum;
    }

    if (extblknum) {
        ediddata = edid + EDID_LENGTH;

        for (i = 0; i < 128; i++) {
            *ediddata = hdmi_edid_i2c_read(hdmi, i, 1);
            ediddata++;
        }
    }

    /* edid first block parsing */
    memset(&fbi->monspecs, 0, sizeof(fbi->monspecs));
    fb_edid_to_monspecs(edid, &fbi->monspecs);

    ret = mxc_edid_parse_ext_block(edid + EDID_LENGTH, cfg, &fbi->monspecs);

    if (ret < 0) {
        return -ENOENT;
    }

    /* need read segment block? */
    if (extblknum > 1) {
        for (j = 1; j <= extblknum; j++) {
            for (i = 0; i < 128; i++) {
                *(tmpedid + 1) = hdmi_edid_i2c_read(hdmi, i, j);
            }

            /* edid ext block parsing */
            ret = mxc_edid_parse_ext_block(tmpedid + EDID_LENGTH, cfg, &fbi->monspecs);

            if (ret < 0) {
                return -ENOENT;
            }
        }
    }

    return 0;
}

/**
 * @brief 读取 EDID 并给出与上一次的差异状态
 *
 * 先把当前 hdmi->edid 备份到 edid_old。若配置了 override_edid，则调用
 * mxc_edid_override 解析外部数据；若其返回 0 则不再走其它通路，否则：
 * hdcp_init 为假时通过 I2C 客户端调用 mxc_edid_read；hdcp_init 为真时
 * 改用控制器内置 DDC（mxc_edid_read_internal），并在 hdcp_enable 为真时
 * 先置 MC_CLKDIS 的 HDCPCLK_DISABLE 关闭 HDCP 时钟，读完后清除该位恢复。
 *
 * 读取失败（ret 小于 0）返回 HDMI_EDID_FAIL；成功后先用
 * hdmi_set_edid_cfg 把能力配置同步给音频驱动；若 512 字节内容与旧值
 * 完全相同返回 HDMI_EDID_SAME；若 monspecs 中没有模式返回
 * HDMI_EDID_NO_MODES；否则返回 HDMI_EDID_SUCCESS。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 * @return HDMI_EDID_SUCCESS、HDMI_EDID_SAME、HDMI_EDID_NO_MODES 或
 *         HDMI_EDID_FAIL
 */
static int mxc_hdmi_read_edid(struct mxc_hdmi *hdmi)
{
    int                      ret = -EINVAL;
    uint8_t                  edid_old[HDMI_EDID_LEN];
    uint8_t                  clkdis;
    struct i2c_client *const hdmi_i2c = mxc_hdmi_get_i2c_client();

    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* save old edid */
    memcpy(edid_old, hdmi->edid, HDMI_EDID_LEN);

    if (hdmi->override_edid) {
        ret = mxc_edid_override(hdmi, hdmi->edid, &hdmi->edid_cfg, hdmi->fbi, hdmi->override_edid, hdmi->override_edid_length);
    }

    if (!ret) {
    } else if (!hdcp_init) {
        ret = mxc_edid_read(hdmi_i2c->adapter, hdmi_i2c->addr, hdmi->edid, &hdmi->edid_cfg, hdmi->fbi);
    } else {
        /* Read EDID via HDMI DDC when HDCP Enable */

        /* Disable HDCP clk */
        if (hdmi->hdmi_data.hdcp_enable) {
            clkdis = hdmi_readb(HDMI_MC_CLKDIS);
            clkdis |= HDMI_MC_CLKDIS_HDCPCLK_DISABLE;
            hdmi_writeb(clkdis, HDMI_MC_CLKDIS);
        }

        ret = mxc_edid_read_internal(hdmi, hdmi->edid, &hdmi->edid_cfg, hdmi->fbi);

        /* Enable HDCP clk */
        if (hdmi->hdmi_data.hdcp_enable) {
            clkdis = hdmi_readb(HDMI_MC_CLKDIS);
            clkdis &= ~HDMI_MC_CLKDIS_HDCPCLK_DISABLE;
            hdmi_writeb(clkdis, HDMI_MC_CLKDIS);
        }
    }

    if (ret < 0) {
        return HDMI_EDID_FAIL;
    }

    /* Save edid cfg for audio driver */
    hdmi_set_edid_cfg(&hdmi->edid_cfg);

    if (!memcmp(edid_old, hdmi->edid, HDMI_EDID_LEN)) {
        dev_info(hdmi->dev, "same edid\n");
        return HDMI_EDID_SAME;
    }

    if (hdmi->fbi->monspecs.modedb_len == 0) {
        dev_info(hdmi->dev, "No modes read from edid\n");
        return HDMI_EDID_NO_MODES;
    }

    return HDMI_EDID_SUCCESS;
}

/**
 * @brief 关闭 HDMI PHY 并关闭溢出中断
 *
 * 若 phy_enabled 为假则直接返回（避免重复下电）。否则先关闭 FC_STAT2
 * 溢出中断，把 MC_PHYRSTZ 置为 deassert（PHY 处于复位状态），再关闭
 * TMDS、PHY 掉电、关闭 gen2 发送器并置 PDDQ，最后把 phy_enabled 清为假。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_phy_disable(struct mxc_hdmi *hdmi)
{
    dev_dbg(hdmi->dev, "%s\n", __func__);

    if (!hdmi->phy_enabled) {
        return;
    }

    hdmi_disable_overflow_interrupts();

    /* Setting PHY to reset status */
    hdmi_writeb(HDMI_MC_PHYRSTZ_DEASSERT, HDMI_MC_PHYRSTZ);

    /* Power down PHY */
    mxc_hdmi_phy_enable_tmds(0);
    mxc_hdmi_phy_enable_power(0);
    mxc_hdmi_phy_gen2_txpwron(0);
    mxc_hdmi_phy_gen2_pddq(1);

    hdmi->phy_enabled = false;
    dev_dbg(hdmi->dev, "%s - exit\n", __func__);
}

/**
 * @brief 使能 HDMI 视频通路所需的时钟与控制周期参数
 *
 * 先写控制周期参数：FC_CTRLDUR 为 12、FC_EXCTRLDUR 为 32、
 * FC_EXCTRLSPAC 为 1；再写三个通道的前导码 FC_CH0PREAM=0x0B、
 * FC_CH1PREAM=0x16、FC_CH2PREAM=0x21。
 * 之后以固定初值 0x7F（而不是读回值）写 MC_CLKDIS，然后依次清除
 * PIXELCLK_DISABLE 与 TMDSCLK_DISABLE 并各写回一次以打开像素时钟与
 * TMDS 时钟；若需要色彩空间转换，再清除 CSCCLK_DISABLE 并写回。
 * 由于初值固定为 0x7F，除上述几位外的时钟（如音频时钟）在本函数中
 * 保持关闭，音频时钟由 hdmi_enable_audio_clock() 单独打开。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_enable_video_path(struct mxc_hdmi *hdmi)
{
    uint8_t clkdis;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* control period minimum duration */
    hdmi_writeb(12, HDMI_FC_CTRLDUR);
    hdmi_writeb(32, HDMI_FC_EXCTRLDUR);
    hdmi_writeb(1, HDMI_FC_EXCTRLSPAC);

    /* Set to fill TMDS data channels */
    hdmi_writeb(0x0B, HDMI_FC_CH0PREAM);
    hdmi_writeb(0x16, HDMI_FC_CH1PREAM);
    hdmi_writeb(0x21, HDMI_FC_CH2PREAM);

    /* Enable pixel clock and tmds data path */
    clkdis = 0x7F;
    clkdis &= ~HDMI_MC_CLKDIS_PIXELCLK_DISABLE;
    hdmi_writeb(clkdis, HDMI_MC_CLKDIS);

    clkdis &= ~HDMI_MC_CLKDIS_TMDSCLK_DISABLE;
    hdmi_writeb(clkdis, HDMI_MC_CLKDIS);

    /* Enable csc path */
    if (isColorSpaceConversion(hdmi)) {
        clkdis &= ~HDMI_MC_CLKDIS_CSCCLK_DISABLE;
        hdmi_writeb(clkdis, HDMI_MC_CLKDIS);
    }
}

/**
 * @brief 打开 HDMI 音频时钟
 *
 * 读 MC_CLKDIS，清除 AUDCLK_DISABLE 位后写回，其余时钟位保持不变。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_enable_audio_clock(struct mxc_hdmi *hdmi)
{
    uint8_t clkdis;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    clkdis = hdmi_readb(HDMI_MC_CLKDIS);
    clkdis &= ~HDMI_MC_CLKDIS_AUDCLK_DISABLE;
    hdmi_writeb(clkdis, HDMI_MC_CLKDIS);
}

/**
 * @brief 清除 FC_STAT2 的包溢出状态
 *
 * 先向 MC_SWRSTZ 写 ~TMDSSWRST_REQ，对 TMDS 做一次软件复位；再读回
 * FC_INVIDCONF：若为 i.MX6DL 则只写回一次并直接返回，其它平台连续
 * 写回 5 次。通过反复回写该寄存器拍打内部状态以清除溢出条件。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_clear_overflow(struct mxc_hdmi *hdmi)
{
    int     count;
    uint8_t val;

    /* TMDS software reset */
    hdmi_writeb((uint8_t)~HDMI_MC_SWRSTZ_TMDSSWRST_REQ, HDMI_MC_SWRSTZ);

    val = hdmi_readb(HDMI_FC_INVIDCONF);

    if (cpu_is_imx6dl(hdmi)) {
        hdmi_writeb(val, HDMI_FC_INVIDCONF);
        return;
    }

    for (count = 0; count < 5; count++) {
        hdmi_writeb(val, HDMI_FC_INVIDCONF);
    }
}

/**
 * @brief 使能 FC_STAT2 溢出中断
 *
 * 向 FC_MASK2 与 IH_MUTE_FC_STAT2 均写 0，解除屏蔽与静音。
 */
static void hdmi_enable_overflow_interrupts(void)
{
    pr_debug("%s\n", __func__);
    hdmi_writeb(0, HDMI_FC_MASK2);
    hdmi_writeb(0, HDMI_IH_MUTE_FC_STAT2);
}

/**
 * @brief 关闭 FC_STAT2 溢出中断
 *
 * 向 IH_MUTE_FC_STAT2 写 OVERFLOW 屏蔽位，向 FC_MASK2 写 0xFF 屏蔽
 * 全部 FC 中断源。
 */
static void hdmi_disable_overflow_interrupts(void)
{
    pr_debug("%s\n", __func__);
    hdmi_writeb(HDMI_IH_MUTE_FC_STAT2_OVERFLOW_MASK, HDMI_IH_MUTE_FC_STAT2);
    hdmi_writeb(0xff, HDMI_FC_MASK2);
}

/**
 * @brief 通知帧缓冲重新应用当前 var，从而触发模式重配置
 *
 * 若帧缓冲尚未注册则通过 WARN_ON 记录告警（但仍继续执行）。先关闭 PHY，
 * 再给 fbi->var.activate 置 FB_ACTIVATE_FORCE，在 console_lock 保护下
 * 置位 FBINFO_MISC_USEREVENT 并调用 fb_set_var，随后清除该标志并解锁。
 * fb_set_var 会同步派发 FB_EVENT_MODE_CHANGE，因此本函数返回前
 * mxc_hdmi_setup() 已完成。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_notify_fb(struct mxc_hdmi *hdmi)
{
    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* Don't notify if we aren't registered yet */
    WARN_ON(!hdmi->fb_reg);

    /* disable the phy before ipu changes mode */
    mxc_hdmi_phy_disable(hdmi);

    /*
     * Note that fb_set_var will block.  During this time,
     * FB_EVENT_MODE_CHANGE callback will happen.
     * So by the end of this function, mxc_hdmi_setup()
     * will be done.
     */
    hdmi->fbi->var.activate |= FB_ACTIVATE_FORCE;
    console_lock();
    hdmi->fbi->flags |= FBINFO_MISC_USEREVENT;
    fb_set_var(hdmi->fbi, &hdmi->fbi->var);
    hdmi->fbi->flags &= ~FBINFO_MISC_USEREVENT;
    console_unlock();

    dev_dbg(hdmi->dev, "%s exit\n", __func__);
}

/**
 * @brief 依据 EDID 解析出的模式重建帧缓冲的模式列表
 *
 * 在 console_lock 保护下销毁旧 modelist，先加入固定的 VGA 模式，再遍历
 * fbi->monspecs.modedb：跳过隔行模式；only_cea 为真时还要求
 * mxc_edid_mode_to_vic 能识别出 CEA 的 vic；满足条件的模式逐个
 * fb_add_videomode 加入列表，并通过 dev_dbg 打印模式参数。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_edid_rebuild_modelist(struct mxc_hdmi *hdmi)
{
    int                  i;
    struct fb_videomode *mode;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    console_lock();

    fb_destroy_modelist(&hdmi->fbi->modelist);
    fb_add_videomode(&vga_mode, &hdmi->fbi->modelist);

    for (i = 0; i < hdmi->fbi->monspecs.modedb_len; i++) {
        /*
         * We might check here if mode is supported by HDMI.
         * We do not currently support interlaced modes.
         * And add CEA modes in the modelist.
         */
        mode = &hdmi->fbi->monspecs.modedb[i];

        if (!(mode->vmode & FB_VMODE_INTERLACED) && (!only_cea || mxc_edid_mode_to_vic(mode))) {

            dev_dbg(hdmi->dev, "Added mode %d:", i);
            dev_dbg(
                hdmi->dev, "xres = %d, yres = %d, freq = %d, vmode = %d, flag = %d\n", hdmi->fbi->monspecs.modedb[i].xres,
                hdmi->fbi->monspecs.modedb[i].yres, hdmi->fbi->monspecs.modedb[i].refresh, hdmi->fbi->monspecs.modedb[i].vmode,
                hdmi->fbi->monspecs.modedb[i].flag);

            fb_add_videomode(mode, &hdmi->fbi->modelist);
        }
    }

    console_unlock();
}

/**
 * @brief 设置 EDID 能力配置的缺省值
 *
 * 仅把 edid_cfg.hdmi_cap 置为 true，表示按 HDMI 模式工作。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_default_edid_cfg(struct mxc_hdmi *hdmi)
{
    /* Default setting HDMI working in HDMI mode */
    hdmi->edid_cfg.hdmi_cap = true;
}

/**
 * @brief 在 EDID 不可用时用内置 CEA 模式表构建模式列表
 *
 * 打印 "No modes read from edid" 与 "create default modelist" 两条提示，
 * 在 console_lock 保护下销毁旧 modelist，然后遍历 mxc_cea_mode 数组，
 * 把非隔行且 xres 非 0 的模式全部加入列表。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_default_modelist(struct mxc_hdmi *hdmi)
{
    uint32_t                   i;
    const struct fb_videomode *mode;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* If not EDID data read, set up default modelist  */
    dev_info(hdmi->dev, "No modes read from edid\n");
    dev_info(hdmi->dev, "create default modelist\n");

    console_lock();

    fb_destroy_modelist(&hdmi->fbi->modelist);

    /*Add all no interlaced CEA mode to default modelist */
    for (i = 0; i < ARRAY_SIZE(mxc_cea_mode); i++) {
        mode = &mxc_cea_mode[i];

        if (!(mode->vmode & FB_VMODE_INTERLACED) && (mode->xres != 0)) {
            fb_add_videomode(mode, &hdmi->fbi->modelist);
        }
    }

    console_unlock();
}

/**
 * @brief 临时把显示模式切换到 VGA（640x480）以完成 HDMI 初始化
 *
 * 先关闭溢出中断，把固定的 vga_mode 转换为 fbi->var，然后置
 * requesting_vga_for_initialization 为真并调用 mxc_hdmi_notify_fb 触发
 * 一次模式设置（mxc_hdmi_setup 会因该标志跳过保存“非 VGA 模式”），
 * 返回后把标志清回假。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_set_mode_to_vga_dvi(struct mxc_hdmi *hdmi)
{
    dev_dbg(hdmi->dev, "%s\n", __func__);

    hdmi_disable_overflow_interrupts();

    fb_videomode_to_var(&hdmi->fbi->var, &vga_mode);

    hdmi->requesting_vga_for_initialization = true;
    mxc_hdmi_notify_fb(hdmi);
    hdmi->requesting_vga_for_initialization = false;
}

/**
 * @brief 选择并应用目标显示模式
 *
 * 首次调用（dft_mode_set 为假）时使用 hdmi->default_mode 并把 dft_mode_set
 * 置真，之后使用 hdmi->previous_non_vga_mode；把选中的模式转成 var，再
 * 转回 fb_videomode 并打印。随后在 fbi->modelist 中查找最接近的模式，
 * 找不到则打印错误并返回。
 *
 * 若找到的模式与 previous_non_vga_mode 相同，只更新 fbi->mode 并调用
 * mxc_hdmi_setup(hdmi, 0) 重新配置（用于 EDID 数据更新后的刷新）；
 * 否则先切换到 VGA 模式完成初始化，再把目标模式写入 fbi->var 并调用
 * mxc_hdmi_notify_fb 触发实际模式切换。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_set_mode(struct mxc_hdmi *hdmi)
{
    const struct fb_videomode         *mode;
    struct fb_videomode                m;
    struct frame_buffer_var_screeninfo var;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* Set the default mode only once. */
    if (!hdmi->dft_mode_set) {
        fb_videomode_to_var(&var, &hdmi->default_mode);
        hdmi->dft_mode_set = true;
    } else {
        fb_videomode_to_var(&var, &hdmi->previous_non_vga_mode);
    }

    frame_buffer_var_to_videomode(&m, &var);
    dump_fb_videomode(&m);

    mode = fb_find_nearest_mode(&m, &hdmi->fbi->modelist);

    if (!mode) {
        pr_err("%s: could not find mode in modelist\n", __func__);
        return;
    }

    /* If video mode same as previous, init HDMI again */
    if (fb_mode_is_equal(&hdmi->previous_non_vga_mode, mode)) {
        dev_dbg(hdmi->dev, "%s: Video mode same as previous\n", __func__);
        /* update fbi mode in case modelist is updated */
        hdmi->fbi->mode = (struct fb_videomode *)mode;
        /* update hdmi setting in case EDID data updated  */
        mxc_hdmi_setup(hdmi, 0);
    } else {
        dev_dbg(hdmi->dev, "%s: New video mode\n", __func__);
        mxc_hdmi_set_mode_to_vga_dvi(hdmi);
        fb_videomode_to_var(&hdmi->fbi->var, mode);
        dump_fb_videomode((struct fb_videomode *)mode);
        mxc_hdmi_notify_fb(hdmi);
    }
}

/**
 * @brief 处理 HDMI 线缆插入事件：读 EDID、建模式表并设置模式
 *
 * 先把 cable_plugin 置为真，然后读 EDID；若结果是
 * HDMI_EDID_NO_MODES 或 HDMI_EDID_FAIL，打印 "Read EDID again" 后重读一次。
 * 之后按最终状态分支：SUCCESS 与 SAME 都重建 EDID 模式列表（SAME 也重建
 * 是为了兼容 only_cea 变化）；FAIL 先把 edid_cfg 置为缺省（hdmi_cap 为真）
 * 后顺序落入 NO_MODES/default，与 NO_MODES 一起使用内置 CEA 模式表。
 * 最后调用 mxc_hdmi_set_mode 应用模式。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_cable_connected(struct mxc_hdmi *hdmi)
{
    int edid_status;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    hdmi->cable_plugin = true;

    /* HDMI Initialization Step C */
    edid_status        = mxc_hdmi_read_edid(hdmi);

    /* Read EDID again if first EDID read failed */
    if (edid_status == HDMI_EDID_NO_MODES || edid_status == HDMI_EDID_FAIL) {
        dev_info(hdmi->dev, "Read EDID again\n");
        edid_status = mxc_hdmi_read_edid(hdmi);
    }

    /* HDMI Initialization Steps D, E, F */
    switch (edid_status) {
        case HDMI_EDID_SUCCESS:
            mxc_hdmi_edid_rebuild_modelist(hdmi);
            break;

        /* Rebuild even if they're the same in case only_cea changed */
        case HDMI_EDID_SAME:
            mxc_hdmi_edid_rebuild_modelist(hdmi);
            break;

        case HDMI_EDID_FAIL:
            mxc_hdmi_default_edid_cfg(hdmi);

        /* No break here  */
        case HDMI_EDID_NO_MODES:
        default:
            mxc_hdmi_default_modelist(hdmi);
            break;
    }

    /* Setting video mode */
    mxc_hdmi_set_mode(hdmi);

    dev_dbg(hdmi->dev, "%s exit\n", __func__);
}

/**
 * @brief dispdrv 的 enable 回调：打开 HDMI 输出
 *
 * 从 disp 句柄取出 mxc_hdmi 数据，打印函数名后调用 mxc_hdmi_phy_init()
 * 初始化 PHY，无条件返回 0。
 *
 * @param[in]  disp dispdrv 句柄
 * @return 恒返回 0
 */
static int mxc_hdmi_power_on(struct mxc_dispdrv_handle *disp)
{
    struct mxc_hdmi *hdmi = mxc_dispdrv_getdata(disp);
    vmm_lnotice(NULL, "%s()\n", __func__);
    mxc_hdmi_phy_init(hdmi);
    return 0;
}

/**
 * @brief dispdrv 的 disable 回调：关闭 HDMI 输出
 *
 * 从 disp 句柄取出 mxc_hdmi 数据后调用 mxc_hdmi_phy_disable()。
 *
 * @param[in]  disp dispdrv 句柄
 */
static void mxc_hdmi_power_off(struct mxc_dispdrv_handle *disp)
{
    struct mxc_hdmi *hdmi = mxc_dispdrv_getdata(disp);
    mxc_hdmi_phy_disable(hdmi);
}

/**
 * @brief 处理 HDMI 线缆拔出事件
 *
 * 向 MC_CLKDIS 写 0xFF 关闭全部 HDMI 时钟，然后关闭 PHY、关闭 FC_STAT2
 * 溢出中断，最后把 cable_plugin 清为假。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_cable_disconnected(struct mxc_hdmi *hdmi)
{
    dev_dbg(hdmi->dev, "%s\n", __func__);

    /* Disable All HDMI clock */
    hdmi_writeb(0xff, HDMI_MC_CLKDIS);

    mxc_hdmi_phy_disable(hdmi);

    hdmi_disable_overflow_interrupts();

    hdmi->cable_plugin = false;
}

/**
 * @brief 热插拔延迟工作：识别插入/拔出并完成相应配置
 *
 * 由 work 反推 delayed_work 与 mxc_hdmi。先读 PHY_STAT0，打印其值与
 * PHY_POL0；把 PHY_POL0 设为 PHY_STAT0 中 DVI 位取反后的值，使下一次
 * 中断对应相反的事件（未插入时高有效捕获插入，已插入时低有效捕获拔出）。
 * 若 PHY_STAT0 的 DVI 位已置位，判定为插入：调用
 * mxc_hdmi_cable_connected 完成 EDID 与模式设置，通知 hdmi_set_cable_state(1)，
 * 若模块参数 keepalive 非 0 再把 PHY_POL0 写回 DVI_STAT（保持高有效），
 * 并置 isalive 为 1；否则在 keepalive 为 0 时按拔出处理：通知
 * hdmi_set_cable_state(0)、调用 mxc_hdmi_abort_stream 终止音频流并调用
 * mxc_hdmi_cable_disconnected。
 * 随后在 irq_lock 保护下，只有当 keepalive 与 isalive 都为 0 时才重新
 * 打开 PHY_MASK0 中的 HPD 中断、解除 IH_MUTE_PHY_STAT0 的静音，并在
 * IH_FC_STAT2 有溢出时调用 mxc_hdmi_clear_overflow 清除。
 *
 * @param[in]  work 延迟工作的 work 结构
 */
static void hotplug_worker(struct work_struct *work)
{
    struct delayed_work *delay_work = to_delayed_work(work);
    struct mxc_hdmi     *hdmi       = container_of(delay_work, struct mxc_hdmi, hotplug_work);
    uint32_t             hdmi_phy_stat0;
    uint32_t             hdmi_phy_mask0;
    uint64_t             flags;
    int                  isalive = 0;

    hdmi_phy_stat0               = hdmi_readb(HDMI_PHY_STAT0);

    dev_dbg(hdmi->dev, "hdmi_phy_stat0=0x%x, hdmi_phy_pol0=0x%x\n", hdmi_phy_stat0, hdmi_readb(HDMI_PHY_POL0));

    /* Make HPD intr active low to capture unplug event or
     * active high to capture plugin event */
    hdmi_writeb((HDMI_DVI_STAT & ~hdmi_phy_stat0), HDMI_PHY_POL0);

    /* check cable status */
    if (hdmi_phy_stat0 & HDMI_DVI_STAT) {
        /* Plugin event */
        mxc_hdmi_cable_connected(hdmi);

        hdmi_set_cable_state(1);

        // #ifdef CONFIG_MXC_HDMI_CEC
        //      mxc_hdmi_cec_handle(0x80);
        // #endif
        if (keepalive) {
            hdmi_writeb(HDMI_DVI_STAT, HDMI_PHY_POL0);
        }

        isalive = 1;
    } else if (!keepalive) {
        /* Plugout event */
        hdmi_set_cable_state(0);
        mxc_hdmi_abort_stream();
        mxc_hdmi_cable_disconnected(hdmi);
        // #ifdef CONFIG_MXC_HDMI_CEC
        //      mxc_hdmi_cec_handle(0x100);
        // #endif
    }

    /* Lock here to ensure full powerdown sequence
     * completed before next interrupt processed */
    spin_lock_irq_save(&hdmi->irq_lock, flags);

    if (!(keepalive || isalive)) {
        /* Re-enable HPD interrupts */
        hdmi_phy_mask0 = hdmi_readb(HDMI_PHY_MASK0);
        hdmi_phy_mask0 &= ~HDMI_DVI_STAT;
        hdmi_writeb(hdmi_phy_mask0, HDMI_PHY_MASK0);

        /* Unmute interrupts */
        hdmi_writeb(~HDMI_DVI_IH_STAT, HDMI_IH_MUTE_PHY_STAT0);

        if (hdmi_readb(HDMI_IH_FC_STAT2) & HDMI_IH_FC_STAT2_OVERFLOW_MASK) {
            mxc_hdmi_clear_overflow(hdmi);
        }
    }

    spin_unlock_irq_restore(&hdmi->irq_lock, flags);
}

/**
 * @brief HDCP 热插拔延迟工作的占位实现
 *
 * 函数体为空，不访问 work 参数；HDCP 相关处理尚未在该工作队列中实现。
 *
 * @param[in]  work 延迟工作的 work 结构，未使用
 */
static void hdcp_hdp_worker(struct work_struct *work) {}

/**
 * @brief HDMI 共享中断处理程序
 *
 * @details 在 irq_lock 保护下依次检查三类事件：
 *          1. FIFO 溢出中断：调用 mxc_hdmi_clear_overflow() 复位，再把溢出位
 *             写回 IH_FC_STAT2 清除挂起；
 *          2. PHY 状态中的热插拔/DVI 中断：先经 IH_MUTE_PHY_STAT0 与 PHY_MASK0
 *             屏蔽，写回清挂起，然后延时 20 ms 调度 hotplug_work；
 *          3. HDCP 已使能且 A_APIINTSTAT 非零时，屏蔽全部 HDCP 中断并延时
 *             50 ms 调度 hdcp_hdp_work。
 *
 * @param[in] irq  中断号，未使用
 * @param[in] data mxc_hdmi 私有数据
 *
 * @return 恒为 IRQ_HANDLED
 */
static vmm_irq_return_t mxc_hdmi_hotplug(int irq, void *data)
{
    struct mxc_hdmi *hdmi = data;
    uint8_t          val;
    uint64_t         flags;

    spin_lock_irq_save(&hdmi->irq_lock, flags);

    /* Check and clean packet overflow interrupt.*/
    if (hdmi_readb(HDMI_IH_FC_STAT2) & HDMI_IH_FC_STAT2_OVERFLOW_MASK) {
        mxc_hdmi_clear_overflow(hdmi);

        dev_dbg(hdmi->dev, "Overflow interrupt received\n");
        /* clear irq status */
        hdmi_writeb(HDMI_IH_FC_STAT2_OVERFLOW_MASK, HDMI_IH_FC_STAT2);
    }

    /*
     * We could not disable the irq.  Probably the audio driver
     * has enabled it. Masking off the HDMI interrupts using
     * HDMI registers.
     */
    /* Capture status - used in hotplug_worker ISR */
    if (hdmi_readb(HDMI_IH_PHY_STAT0) & HDMI_DVI_IH_STAT) {

        dev_dbg(hdmi->dev, "Hotplug interrupt received\n");

        /* Mute interrupts until handled */

        val = hdmi_readb(HDMI_IH_MUTE_PHY_STAT0);
        val |= HDMI_DVI_IH_STAT;
        hdmi_writeb(val, HDMI_IH_MUTE_PHY_STAT0);

        val = hdmi_readb(HDMI_PHY_MASK0);
        val |= HDMI_DVI_STAT;
        hdmi_writeb(val, HDMI_PHY_MASK0);

        /* Clear Hotplug interrupts */
        hdmi_writeb(HDMI_DVI_IH_STAT, HDMI_IH_PHY_STAT0);

        schedule_delayed_work(&(hdmi->hotplug_work), msecs_to_jiffies(20));
    }

    /* Check HDCP  interrupt state */
    if (hdmi->hdmi_data.hdcp_enable) {
        val = hdmi_readb(HDMI_A_APIINTSTAT);

        if (val != 0) {
            /* Mute interrupts until interrupt handled */
            val = 0xFF;
            hdmi_writeb(val, HDMI_A_APIINTMSK);
            schedule_delayed_work(&(hdmi->hdcp_hdp_work), msecs_to_jiffies(50));
        }
    }

    spin_unlock_irq_restore(&hdmi->irq_lock, flags);
    return IRQ_HANDLED;
}

/**
 * @brief 按照当前帧缓冲 var 完整重配 HDMI 视频通路
 *
 * 取 fbi->var 转成 fb_videomode 并打印，清 vic 为 0。若不是为初始化而
 * 临时切到 VGA（requesting_vga_for_initialization 为假），则保存本次模式
 * 到 previous_non_vga_mode；若 modelist 非空，找最接近的 EDID 模式，
 * 更新 fbi->mode 并用 mxc_edid_mode_to_vic 得到 vic。
 * 随后关闭溢出中断，按 edid_cfg.hdmi_cap 决定 mDVI（cap 为假即 DVI 模式）；
 * vic 为 6/7/21/22/2/3/17/18 时色度取 ITU601，否则 ITU709；vic 为
 * 10..15、25..30、35..38 时输出像素重复置 1，否则置 0；输入像素重复、
 * 输入格式固定为 RGB。
 *
 * 输出格式先设为 RGB，仅在 HDMI 模式且 rgb_out_enable 为假时，按
 * edid_cfg.cea_ycbcr444 / cea_ycbcr422 改为 YCbCr444 或 YCbCr422。
 * 色深固定 8bit、pix_repet_factor 为 0、DE 极性为高有效。
 *
 * 然后依次执行：hdmi_av_composer（时序）、mxc_hdmi_phy_init（PHY）、
 * mxc_hdmi_enable_video_path（时钟）；非 DVI 模式时再更新时钟再生器的
 * 像素时钟、打开音频时钟并填写 AVI InfoFrame；最后执行 packetizer、CSC、
 * 数据采样配置并清除溢出状态。
 *
 * @param[in]  hdmi  HDMI 控制器私有数据
 * @param[in]  event 触发本函数的事件码，函数体内未使用
 */
static void mxc_hdmi_setup(struct mxc_hdmi *hdmi, uint64_t event)
{
    struct fb_videomode        m;
    const struct fb_videomode *edid_mode;

    dev_dbg(hdmi->dev, "%s\n", __func__);

    frame_buffer_var_to_videomode(&m, &hdmi->fbi->var);
    dump_fb_videomode(&m);

    dev_dbg(hdmi->dev, "%s - video mode changed\n", __func__);

    hdmi->vic = 0;

    if (!hdmi->requesting_vga_for_initialization) {
        /* Save mode if this isn't the result of requesting
         * vga default. */
        memcpy(&hdmi->previous_non_vga_mode, &m, sizeof(struct fb_videomode));

        if (!list_empty(&hdmi->fbi->modelist)) {
            edid_mode = fb_find_nearest_mode(&m, &hdmi->fbi->modelist);
            pr_debug("edid mode ");
            dump_fb_videomode((struct fb_videomode *)edid_mode);
            /* update fbi mode */
            hdmi->fbi->mode = (struct fb_videomode *)edid_mode;
            hdmi->vic       = mxc_edid_mode_to_vic(edid_mode);
        }
    }

    hdmi_disable_overflow_interrupts();

    dev_dbg(hdmi->dev, "CEA mode used vic=%d\n", hdmi->vic);

    if (hdmi->edid_cfg.hdmi_cap) {
        hdmi->hdmi_data.video_mode.mDVI = false;
    } else {
        dev_dbg(hdmi->dev, "CEA mode vic=%d work in DVI\n", hdmi->vic);
        hdmi->hdmi_data.video_mode.mDVI = true;
    }

    if ((hdmi->vic == 6) || (hdmi->vic == 7) || (hdmi->vic == 21) || (hdmi->vic == 22) || (hdmi->vic == 2) || (hdmi->vic == 3) || (hdmi->vic == 17) ||
        (hdmi->vic == 18)) {
        hdmi->hdmi_data.colorimetry = eITU601;
    } else {
        hdmi->hdmi_data.colorimetry = eITU709;
    }

    if ((hdmi->vic == 10) || (hdmi->vic == 11) || (hdmi->vic == 12) || (hdmi->vic == 13) || (hdmi->vic == 14) || (hdmi->vic == 15) ||
        (hdmi->vic == 25) || (hdmi->vic == 26) || (hdmi->vic == 27) || (hdmi->vic == 28) || (hdmi->vic == 29) || (hdmi->vic == 30) ||
        (hdmi->vic == 35) || (hdmi->vic == 36) || (hdmi->vic == 37) || (hdmi->vic == 38)) {
        hdmi->hdmi_data.video_mode.mPixelRepetitionOutput = 1;
    } else {
        hdmi->hdmi_data.video_mode.mPixelRepetitionOutput = 0;
    }

    hdmi->hdmi_data.video_mode.mPixelRepetitionInput = 0;

    /* TODO: Get input format from IPU (via FB driver iface) */
    hdmi->hdmi_data.enc_in_format                    = RGB;

    hdmi->hdmi_data.enc_out_format                   = RGB;

    /* YCbCr only enabled in HDMI mode */
    if (!hdmi->hdmi_data.video_mode.mDVI && !hdmi->hdmi_data.rgb_out_enable) {
        if (hdmi->edid_cfg.cea_ycbcr444) {
            hdmi->hdmi_data.enc_out_format = YCBCR444;
        } else if (hdmi->edid_cfg.cea_ycbcr422) {
            hdmi->hdmi_data.enc_out_format = YCBCR422_8BITS;
        }
    }

    /* IPU not support depth color output */
    hdmi->hdmi_data.enc_color_depth                = 8;
    hdmi->hdmi_data.pix_repet_factor               = 0;
    hdmi->hdmi_data.video_mode.mDataEnablePolarity = true;

    /* HDMI Initialization Step B.1 */
    hdmi_av_composer(hdmi);

    /* HDMI Initializateion Step B.2 */
    mxc_hdmi_phy_init(hdmi);

    /* HDMI Initialization Step B.3 */
    mxc_hdmi_enable_video_path(hdmi);

    /* not for DVI mode */
    if (hdmi->hdmi_data.video_mode.mDVI) {
        dev_dbg(hdmi->dev, "%s DVI mode\n", __func__);
    } else {
        dev_dbg(hdmi->dev, "%s CEA mode\n", __func__);

        /* HDMI Initialization Step E - Configure audio */
        hdmi_clock_regenerator_update_pixel_clock(hdmi->fbi->var.pixclock);
        hdmi_enable_audio_clock(hdmi);

        /* HDMI Initialization Step F - Configure AVI InfoFrame */
        hdmi_config_AVI(hdmi);
    }

    hdmi_video_packetize(hdmi);
    hdmi_video_csc(hdmi);
    hdmi_video_sample(hdmi);

    mxc_hdmi_clear_overflow(hdmi);

    dev_dbg(hdmi->dev, "%s exit\n\n", __func__);
}

/**
 * @brief 帧缓冲注册后使能热插拔中断（只执行一次）
 *
 * 若 fb_reg 已为真则直接返回。否则在 irq_lock 保护下：设置 PHY I2CM 的
 * DONE 中断极性与 CTLINT 的 NAC/仲裁极性，向 PHY_MASK0 写 ~DVI_STAT
 * 以打开 HPD 中断，向 IH_PHY_STAT0 写 DVI_IH_STAT 清除已有热插拔状态，
 * 再向 IH_MUTE_PHY_STAT0 写 ~DVI_IH_STAT 解除静音，最后置 fb_reg 为真。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void mxc_hdmi_fb_registered(struct mxc_hdmi *hdmi)
{
    uint64_t flags;

    if (hdmi->fb_reg) {
        return;
    }

    spin_lock_irq_save(&hdmi->irq_lock, flags);

    dev_dbg(hdmi->dev, "%s\n", __func__);

    hdmi_writeb(HDMI_PHY_I2CM_INT_ADDR_DONE_POL, HDMI_PHY_I2CM_INT_ADDR);

    hdmi_writeb(HDMI_PHY_I2CM_CTLINT_ADDR_NAC_POL | HDMI_PHY_I2CM_CTLINT_ADDR_ARBITRATION_POL, HDMI_PHY_I2CM_CTLINT_ADDR);

    /* enable cable hot plug irq */
    hdmi_writeb((uint8_t)~HDMI_DVI_STAT, HDMI_PHY_MASK0);

    /* Clear Hotplug interrupts */
    hdmi_writeb(HDMI_DVI_IH_STAT, HDMI_IH_PHY_STAT0);

    /* Unmute interrupts */
    hdmi_writeb(~HDMI_DVI_IH_STAT, HDMI_IH_MUTE_PHY_STAT0);

    hdmi->fb_reg = true;

    spin_unlock_irq_restore(&hdmi->irq_lock, flags);
}

/**
 * @brief 帧缓冲事件通知回调
 *
 * 若事件所属 fb_info 的 fix.id 与 hdmi->fbi->fix.id 不同则直接返回 0，
 * 只处理本控制器对应的帧缓冲。按 val 事件码处理：
 * - FB_EVENT_FB_REGISTERED：使能热插拔中断并调用 hdmi_set_registered(1)；
 * - FB_EVENT_FB_UNREGISTERED：清 fb_reg 并调用 hdmi_set_registered(0)；
 * - FB_EVENT_MODE_CHANGE：fb_reg 为真时调用 mxc_hdmi_setup(hdmi, val)；
 * - FB_EVENT_BLANK：事件数据为 FB_BLANK_UNBLANK 且与记录的 blank 不同
 *   时，记录 blank、在 fb_reg 与 cable_plugin 均真时调用 mxc_hdmi_setup，
 *   并 hdmi_set_blank_state(1)；事件数据与记录值不同（其它消隐级别）时，
 *   通知 hdmi_set_blank_state(0)、调用 mxc_hdmi_abort_stream、
 *   mxc_hdmi_phy_disable 并记录 blank；两者相同则仅打印未变化；
 * - FB_EVENT_SUSPEND：blank 为 FB_BLANK_UNBLANK 时关闭 PHY 并关闭
 *   hdmi_iahb 与 hdmi_isfr 两个时钟；
 * - FB_EVENT_RESUME：blank 为 FB_BLANK_UNBLANK 时重新打开两个时钟并调用
 *   mxc_hdmi_phy_init；
 * - 其它事件忽略。
 *
 * @param[in]  nb  通知块，通过 container_of 反推 struct mxc_hdmi
 * @param[in]  val 帧缓冲事件码
 * @param[in]  v   指向 struct fb_event 的事件数据
 * @return 恒返回 0
 */
static int mxc_hdmi_fb_event(struct notifier_block *nb, uint64_t val, void *v)
{
    struct fb_event *event = v;
    struct mxc_hdmi *hdmi  = container_of(nb, struct mxc_hdmi, nb);

    if (strcmp(event->info->fix.id, hdmi->fbi->fix.id)) {
        return 0;
    }

    switch (val) {
        case FB_EVENT_FB_REGISTERED:
            dev_dbg(hdmi->dev, "event=FB_EVENT_FB_REGISTERED\n");
            mxc_hdmi_fb_registered(hdmi);
            hdmi_set_registered(1);
            break;

        case FB_EVENT_FB_UNREGISTERED:
            dev_dbg(hdmi->dev, "event=FB_EVENT_FB_UNREGISTERED\n");
            hdmi->fb_reg = false;
            hdmi_set_registered(0);
            break;

        case FB_EVENT_MODE_CHANGE:
            dev_dbg(hdmi->dev, "event=FB_EVENT_MODE_CHANGE\n");

            if (hdmi->fb_reg) {
                mxc_hdmi_setup(hdmi, val);
            }

            break;

        case FB_EVENT_BLANK:
            if ((*((int *)event->data) == FB_BLANK_UNBLANK) && (*((int *)event->data) != hdmi->blank)) {
                dev_dbg(hdmi->dev, "event=FB_EVENT_BLANK - UNBLANK\n");

                hdmi->blank = *((int *)event->data);

                if (hdmi->fb_reg && hdmi->cable_plugin) {
                    mxc_hdmi_setup(hdmi, val);
                }

                hdmi_set_blank_state(1);
            } else if (*((int *)event->data) != hdmi->blank) {
                dev_dbg(hdmi->dev, "event=FB_EVENT_BLANK - BLANK\n");
                hdmi_set_blank_state(0);
                mxc_hdmi_abort_stream();

                mxc_hdmi_phy_disable(hdmi);

                hdmi->blank = *((int *)event->data);
            } else {
                dev_dbg(hdmi->dev, "FB BLANK state no changed!\n");
            }

            break;

        case FB_EVENT_SUSPEND:
            dev_dbg(hdmi->dev, "event=FB_EVENT_SUSPEND\n");

            if (hdmi->blank == FB_BLANK_UNBLANK) {
                mxc_hdmi_phy_disable(hdmi);
                clock_disable(hdmi->hdmi_iahb_clock);
                clock_disable(hdmi->hdmi_isfr_clock);
            }

            break;

        case FB_EVENT_RESUME:
            dev_dbg(hdmi->dev, "event=FB_EVENT_RESUME\n");

            if (hdmi->blank == FB_BLANK_UNBLANK) {
                clock_enable(hdmi->hdmi_iahb_clock);
                clock_enable(hdmi->hdmi_isfr_clock);
                vmm_lnotice(NULL, "%s()\n", __func__);
                mxc_hdmi_phy_init(hdmi);
            }

            break;
        default:
            break;
    }

    return 0;
}

/**
 * @brief 配置 IOMUX GPR 中 IPU/DI 到 HDMI 的复用连接
 *
 * 取全局 mxc_hdmi_ipu_id 与 mxc_hdmi_disp_id，超出 0..1 范围时打印错误并
 * 强制置 0。读取 gpr_hdmi_base 指向的寄存器（该地址为 GPR 基址加 3 个
 * 32 位字的偏移，即 GPR3），把复用值 2*ipu_id+disp_id 左移 2 位写入
 * GPR3 的第 2~3 位：先清除掩码 0x0d 再或入移位后的值，最后写回。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_init_route(struct mxc_hdmi *hdmi)
{
    uint32_t hdmi_mux_setting, reg;
    int      ipu_id, disp_id;

    ipu_id  = mxc_hdmi_ipu_id;
    disp_id = mxc_hdmi_disp_id;

    if ((ipu_id > 1) || (ipu_id < 0)) {
        pr_err("Invalid IPU select for HDMI: %d. Set to 0\n", ipu_id);
        ipu_id = 0;
    }

    if ((disp_id > 1) || (disp_id < 0)) {
        pr_err("Invalid DI select for HDMI: %d. Set to 0\n", disp_id);
        disp_id = 0;
    }

    reg              = vmm_readl(hdmi->gpr_hdmi_base);

    /* Configure the connection between IPU1/2 and HDMI */
    hdmi_mux_setting = 2 * ipu_id + disp_id;

    /* GPR3, bits 2-3 = HDMI_MUX_CTL */
    reg &= ~0xd;
    reg |= hdmi_mux_setting << 2;

    vmm_writel(reg, hdmi->gpr_hdmi_base);
}

/**
 * @brief 从设备树读取是否启用 HDCP
 *
 * 以 atindex 0 读取名为 "fsl,hdcp" 的 u8 属性到局部变量 init，
 * 把全局 hdcp_init 置为 init 的非零化结果；读取失败时 init 保持 0，
 * 即视为不启用 HDCP（返回值未检查）。
 *
 * @param[in]  node 设备树节点
 */
static inline void hdmi_hdcp_get_property(const vmm_device_tree_node_t *node)
{
    uint8_t init = 0;

    /* Check hdcp enable by dts */
    vmm_device_tree_read_u8_atindex(node, "fsl,hdcp", &init, 0);
    hdcp_init = !!init;
}

/**
 * @brief 读取板级 HDMI PHY 电气参数（可选属性）
 *
 * 分别以默认值 0 读取 "fsl,phy_reg_vlev" 与 "fsl,phy_reg_cksymtx"，
 * 读取失败时仅打印调试信息；随后把两个值写入 hdmi->phy_config 的
 * reg_vlev 与 reg_cksymtx。值为 0 表示设备树未指定，PHY 配置时不会覆盖
 * 默认的 PHY 寄存器值。
 *
 * @param[in]  hdmi HDMI 控制器私有数据
 */
static void hdmi_get_of_property(struct mxc_hdmi *hdmi)
{
    int      ret;
    uint32_t phy_reg_vlev = 0, phy_reg_cksymtx = 0;

    /* HDMI PHY register vlev and cksymtx preperty is optional.
     * It is for specific board to pass HCT electrical part.
     * Default value will been setting in HDMI PHY config function
     * if it is not define in device tree.
     */
    ret = of_property_read_u32(hdmi->dev->of_node, "fsl,phy_reg_vlev", &phy_reg_vlev);

    if (ret) {
        dev_dbg(hdmi->dev, "No board specific HDMI PHY vlev\n");
    }

    ret = of_property_read_u32(hdmi->dev->of_node, "fsl,phy_reg_cksymtx", &phy_reg_cksymtx);

    if (ret) {
        dev_dbg(hdmi->dev, "No board specific HDMI PHY cksymtx\n");
    }

    /* Specific phy config */
    hdmi->phy_config.reg_cksymtx = phy_reg_cksymtx;
    hdmi->phy_config.reg_vlev    = phy_reg_vlev;
}

/**
 * @brief dispdrv 的 init 回调：完成 HDMI 控制器的初始化（HDMI 初始化步骤 A）
 *
 * 主要流程：
 * 1. 从 disp 取私有数据并读取设备树中的 PHY 电气参数；把 blank 置为
 *    FB_BLANK_POWERDOWN；填写 setting 的 dev_id、disp_id 与
 *    IPU_PIX_FMT_RGB24 接口格式；保存 dft_mode_str/default_bpp 与 fbi；
 *    调用 hdmi_init_route 配置 GPR 复用。
 * 2. 取并使能 hdmi_isfr 与 hdmi_iahb 两个时钟；hdcp_init 为真时再获取
 *    DDC 的 pinctrl；打印控制器 DESIGN/REVISION/PRODUCT ID。
 * 3. 调用 hdmi_init_clock_regenerator，初始化 modelist 链表与 irq_lock，
 *    用 fb_find_mode 得到默认 var。
 * 4. 若配置了 override_edid 则先读 EDID：SUCCESS/SAME 时重建 EDID 模式表，
 *    其它情况在 console_lock 下销毁链表并加入内置 CEA 模式表中的
 *    非隔行模式。
 * 5. 在 modelist 中找最接近的模式，找不到则打印错误并返回 -1；否则写回
 *    fbi->var 与 fbi->mode，记录 default_mode 并清 dft_mode_set。
 * 6. 置 edid_cfg.hdmi_cap 为真；初始化 hotplug_work 与 hdcp_hdp_work；
 *    设置 PHY_POL0 并清除热插拔状态；注册帧缓冲通知客户端；清零
 *    hdmi_data 并把 rgb_out_enable 置真，最后返回 ret。
 *
 * 任一步失败时经 ereqirq/erate2/egetclk2/erate1/egetclk1 标签按相反顺序
 * 释放已获取的时钟资源。
 *
 * @param[in]     disp    dispdrv 句柄
 * @param[in,out] setting 显示驱动设置，读入 fbi/默认模式参数并回填
 *                        dev_id、disp_id、if_fmt
 * @return 成功返回 0（或注册客户端返回的非负值）；找不到可用模式返回 -1；
 *         取时钟或注册通知失败时返回对应错误码
 */
static int mxc_hdmi_disp_init(struct mxc_dispdrv_handle *disp, struct mxc_dispdrv_setting *setting)
{
    int                        ret = 0;
    uint32_t                   i;
    const struct fb_videomode *mode;
    struct fb_videomode        m;
    struct mxc_hdmi           *hdmi;
    int                        edid_status = HDMI_EDID_FAIL;

    hdmi                                   = mxc_dispdrv_getdata(disp);
    hdmi_get_of_property(hdmi);

    /* Setting HDMI default to blank state */
    hdmi->blank        = FB_BLANK_POWERDOWN;

    setting->dev_id    = mxc_hdmi_ipu_id;
    setting->disp_id   = mxc_hdmi_disp_id;
    setting->if_fmt    = IPU_PIX_FMT_RGB24;

    hdmi->dft_mode_str = setting->dft_mode_str;
    hdmi->default_bpp  = setting->default_bpp;
    dev_dbg(hdmi->dev, "%s - default mode %s bpp=%d\n", __func__, hdmi->dft_mode_str, hdmi->default_bpp);

    hdmi->fbi = setting->fbi;

    hdmi_init_route(hdmi);

    hdmi->hdmi_isfr_clock = devm_clock_get(hdmi->dev, "hdmi_isfr");

    if (IS_ERR(hdmi->hdmi_isfr_clock)) {
        ret = PTR_ERR(hdmi->hdmi_isfr_clock);
        dev_err(hdmi->dev, "Unable to get HDMI clk: %d\n", ret);
        goto egetclk1;
    }

    ret = clock_prepare_enable(hdmi->hdmi_isfr_clock);

    if (ret < 0) {
        dev_err(hdmi->dev, "Cannot enable HDMI isfr clock: %d\n", ret);
        goto erate1;
    }

    hdmi->hdmi_iahb_clock = devm_clock_get(hdmi->dev, "hdmi_iahb");

    if (IS_ERR(hdmi->hdmi_iahb_clock)) {
        ret = PTR_ERR(hdmi->hdmi_iahb_clock);
        dev_err(hdmi->dev, "Unable to get HDMI clk: %d\n", ret);
        goto egetclk2;
    }

    ret = clock_prepare_enable(hdmi->hdmi_iahb_clock);

    if (ret < 0) {
        dev_err(hdmi->dev, "Cannot enable HDMI iahb clock: %d\n", ret);
        goto erate2;
    }

    dev_dbg(hdmi->dev, "Enabled HDMI clocks\n");

    /* Init DDC pins for HDCP  */
    if (hdcp_init) {
        hdmi->pinctrl = devm_pinctrl_get_select_default(hdmi->dev);

        if (IS_ERR(hdmi->pinctrl)) {
            dev_err(hdmi->dev, "can't get/select DDC pinctrl\n");
            goto erate2;
        }
    }

    /* Product and revision IDs */
    dev_info(
        hdmi->dev, "Detected HDMI controller 0x%x:0x%x:0x%x:0x%x\n", hdmi_readb(HDMI_DESIGN_ID), hdmi_readb(HDMI_REVISION_ID),
        hdmi_readb(HDMI_PRODUCT_ID0), hdmi_readb(HDMI_PRODUCT_ID1));

    /* To prevent overflows in HDMI_IH_FC_STAT2, set the clk regenerator
     * N and cts values before enabling phy */
    hdmi_init_clock_regenerator();

    INIT_LIST_HEAD(&hdmi->fbi->modelist);

    spin_lock_init(&hdmi->irq_lock);

    /* Set the default mode and modelist when disp init. */
    fb_find_mode(&hdmi->fbi->var, hdmi->fbi, hdmi->dft_mode_str, NULL, 0, NULL, hdmi->default_bpp);

    if (hdmi->override_edid) {
        edid_status = mxc_hdmi_read_edid(hdmi);
    }

    switch (edid_status) {
        case HDMI_EDID_SUCCESS:
        case HDMI_EDID_SAME:
            mxc_hdmi_edid_rebuild_modelist(hdmi);
            break;

        default:
            console_lock();

            fb_destroy_modelist(&hdmi->fbi->modelist);

            /*Add all no interlaced CEA mode to default modelist */
            for (i = 0; i < ARRAY_SIZE(mxc_cea_mode); i++) {
                mode = &mxc_cea_mode[i];

                if (!(mode->vmode & FB_VMODE_INTERLACED) && (mode->xres != 0)) {
                    fb_add_videomode(mode, &hdmi->fbi->modelist);
                }
            }

            console_unlock();
    }

    /* Find a nearest mode in default modelist */
    frame_buffer_var_to_videomode(&m, &hdmi->fbi->var);
    dump_fb_videomode(&m);

    hdmi->dft_mode_set = false;
    /* Save default video mode */
    memcpy(&hdmi->default_mode, &m, sizeof(struct fb_videomode));

    mode = fb_find_nearest_mode(&m, &hdmi->fbi->modelist);

    if (!mode) {
        pr_err("%s: could not find mode in modelist\n", __func__);
        return -1;
    }

    fb_videomode_to_var(&hdmi->fbi->var, mode);

    /* update fbi mode */
    hdmi->fbi->mode         = (struct fb_videomode *)mode;

    /* Default setting HDMI working in HDMI mode*/
    hdmi->edid_cfg.hdmi_cap = true;

    INIT_DELAYED_WORK(&hdmi->hotplug_work, hotplug_worker);
    INIT_DELAYED_WORK(&hdmi->hdcp_hdp_work, hdcp_hdp_worker);

    /* Configure registers related to HDMI interrupt
     * generation before registering IRQ. */
    hdmi_writeb(HDMI_DVI_STAT, HDMI_PHY_POL0);

    /* Clear Hotplug interrupts */
    hdmi_writeb(HDMI_DVI_IH_STAT, HDMI_IH_PHY_STAT0);

    hdmi->nb.notifier_call = mxc_hdmi_fb_event;
    ret                    = fb_register_client(&hdmi->nb);

    if (ret < 0) {
        dev_err(hdmi->dev, "Failed to register client (err %i)\n", ret);
        goto ereqirq;
    }

    memset(&hdmi->hdmi_data, 0, sizeof(struct hdmi_data_info));

    /* Default HDMI working in RGB mode */
    hdmi->hdmi_data.rgb_out_enable = true;

    dev_dbg(hdmi->dev, "%s exit\n", __func__);

    return ret;

ereqirq:
    clock_disable_unprepare(hdmi->hdmi_iahb_clock);
erate2:
    clock_put(hdmi->hdmi_iahb_clock);
egetclk2:
    clock_disable_unprepare(hdmi->hdmi_isfr_clock);
erate1:
    clock_put(hdmi->hdmi_isfr_clock);
egetclk1:
    dev_dbg(hdmi->dev, "%s error exit\n", __func__);

    return ret;
}

/**
 * @brief dispdrv 的 deinit 回调：释放初始化阶段占用的资源
 *
 * 注销帧缓冲通知客户端，对 hdmi_isfr 与 hdmi_iahb 两个时钟分别执行
 * disable_unprepare 与 put，最后调用
 * vmm_device_driver_unregister_device 注销底层设备。
 *
 * @param[in]  disp dispdrv 句柄
 */
static void mxc_hdmi_disp_deinit(struct mxc_dispdrv_handle *disp)
{
    struct mxc_hdmi *hdmi = mxc_dispdrv_getdata(disp);

    dev_dbg(hdmi->dev, "%s\n", __func__);

    fb_unregister_client(&hdmi->nb);

    clock_disable_unprepare(hdmi->hdmi_isfr_clock);
    clock_put(hdmi->hdmi_isfr_clock);
    clock_disable_unprepare(hdmi->hdmi_iahb_clock);
    clock_put(hdmi->hdmi_iahb_clock);

    vmm_device_driver_unregister_device(hdmi->dev);
}

static struct mxc_dispdrv_driver mxc_hdmi_drv = {
    .name    = DISPDRV_HDMI,
    .init    = mxc_hdmi_disp_init,
    .deinit  = mxc_hdmi_disp_deinit,
    .enable  = mxc_hdmi_power_on,
    .disable = mxc_hdmi_power_off,
};

/**
 * @brief 驱动 probe：申请资源、注册中断与显示驱动
 *
 * 先从设备树读取 HDCP 开关；若既没有可用的 HDMI I2C 客户端也没有启用
 * HDCP，则以 -ENODEV 失败。随后 vmm_devm_zalloc 分配私有数据，保存 dev，
 * 用 vmm_device_tree_request_regmap 映射寄存器基址（失败返回
 * VMM_ERR_NOMEM），解析并注册热插拔中断 mxc_hdmi_hotplug（失败返回
 * VMM_ERR_FAIL）。把 gpr_hdmi_base 指向映射基址加 3 个 32 位字的偏移
 * （即 GPR3），注册 mxc_dispdrv；成功注册后把私有数据同时挂到 dispdrv
 * 句柄与设备驱动数据上并返回 0。
 *
 * 失败路径统一打印 "Probe failed with error" 并返回错误码。
 *
 * @param[in]  dev 设备对象
 * @return 成功返回 0，失败返回负的错误码（-ENODEV、-ENOMEM、
 *         VMM_ERR_NOMEM、VMM_ERR_FAIL 或中断注册返回码）
 */
static int mxc_hdmi_probe(vmm_device_t *dev)
{
    struct mxc_hdmi *hdmi;
    int              ret = 0;

    /* Check I2C driver is loaded and available
     * check hdcp function is enable by dts */
    hdmi_hdcp_get_property(dev->of_node);

    if (!mxc_hdmi_get_i2c_client() && !hdcp_init) {
        ret = -ENODEV;
        goto fail;
    }

    hdmi = vmm_devm_zalloc(dev, sizeof(*hdmi));

    if (!hdmi) {
        dev_err(dev, "Cannot allocate device data\n");
        ret = -ENOMEM;
        goto fail;
    }

    hdmi->dev = dev;

    ret       = vmm_device_tree_request_regmap(dev->of_node, &hdmi->gpr_base, 0, "MXC HDMI");

    if (ret) {
        dev_err(dev, "failed to ioremap\n");
        ret = VMM_ERR_NOMEM;
        goto fail;
    }

    hdmi->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!hdmi->irq) {
        dev_err(dev, "Failed to parse IRQ");
        ret = VMM_ERR_FAIL;
        goto fail;
    }

    ret = vmm_host_irq_register(hdmi->irq, dev->name, mxc_hdmi_hotplug, hdmi);

    if (ret) {
        dev_err(dev, "Failed to register ISR for irq %i", hdmi->irq);
        goto fail;
    }

    hdmi->gpr_hdmi_base = (void *)(hdmi->gpr_base + (3 * sizeof(uint32_t)));
    hdmi->disp_mxc_hdmi = mxc_dispdrv_register(&mxc_hdmi_drv);

    if (IS_ERR(hdmi->disp_mxc_hdmi)) {
        dev_err(dev, "Failed to register dispdrv - 0x%p\n", hdmi->disp_mxc_hdmi);
        ret = !!hdmi->disp_mxc_hdmi;
        goto fail;
    }

    mxc_dispdrv_setdata(hdmi->disp_mxc_hdmi, hdmi);
    vmm_device_driver_set_data(dev, hdmi);

    return 0;

fail:
    vmm_lerror("HDMI", "Probe failed with error %i\n", ret);
    return ret;
}

/**
 * @brief 驱动 remove：注销通知、显示驱动、寄存器映射与中断
 *
 * 依次注销帧缓冲通知客户端、释放并注销 dispdrv 句柄、解除寄存器映射、
 * 注销热插拔中断并释放私有数据，最后返回 0。
 *
 * @param[in]  dev 设备对象
 * @return 恒返回 0
 * @note 私有数据由 probe 中的 vmm_devm_zalloc 分配（devres 托管），
 *       此处却用 vmm_free 显式释放，与分配方式不匹配，存在重复释放风险；
 *       属代码现状，本批仅登记不改。
 */
static int mxc_hdmi_remove(vmm_device_t *dev)
{
    struct mxc_hdmi *hdmi = vmm_device_driver_get_data(dev);

    fb_unregister_client(&hdmi->nb);

    mxc_dispdrv_puthandle(hdmi->disp_mxc_hdmi);
    mxc_dispdrv_unregister(hdmi->disp_mxc_hdmi);
    vmm_device_tree_regunmap_release(dev->of_node, hdmi->gpr_base, 0);
    /* No new work will be scheduled, wait for running ISR */
    vmm_host_irq_unregister(hdmi->irq, hdmi);
    vmm_free(hdmi);

    return 0;
}

static vmm_driver_t mxc_hdmi_driver = {
    .name        = "mxc_hdmi",
    .probe       = mxc_hdmi_probe,
    .remove      = mxc_hdmi_remove,
    .match_table = imx_hdmi_device_tree_ids,
};

/**
 * @brief 模块初始化：注册 mxc_hdmi 平台驱动
 *
 * @return vmm_device_driver_register_driver 的返回值，0 表示成功
 */
static int __init mxc_hdmi_init(void)
{
    return vmm_device_driver_register_driver(&mxc_hdmi_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit mxc_hdmi_exit(void)
{
    vmm_device_driver_unregister_driver(&mxc_hdmi_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
