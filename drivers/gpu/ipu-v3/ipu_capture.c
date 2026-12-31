/**
 * @file drivers/gpu/ipu-v3/ipu_capture.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2008-2014 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file ipu_capture.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPU 采集（CSI/SMFC）通路的寄存器配置函数
 *
 * @ingroup IPU
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <video/ipu-v3.h>

#include "ipu_prv.h"
#include "ipu_regs.h"

/**
 * @brief 设置 CSI 传感器主时钟（mclk）分频比
 *
 * @details 用 IPU 时钟频率除以期望像素时钟得到分频比并减一，写入 CSI_SENS_CONF
 *          的 DIVRATIO 字段（先清掩码再写值）。分频比超过 0xFF 时打印调试信息并
 *          返回 -EINVAL，不回写寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] pixel_clock 期望的像素时钟频率（Hz）
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return 成功返回 0；分频比超出 8 位范围返回 -EINVAL
 *
 * @note pixel_clock 为 0 时 udiv32 会因除数为 0 在 do_udiv32 中死循环；另外
 *       div_ratio 是无符号数，判断条件中的 “div_ratio 小于 0” 恒为假，实际只靠
 *       0xFF 上界拦截。属代码现状，本批仅登记不改。
 */
int _ipu_csi_mclock_set(struct ipu_soc *ipu, uint32_t pixel_clock, uint32_t csi)
{
    uint32_t temp;
    uint32_t div_ratio;

    div_ratio = udiv32(clock_get_rate(ipu->ipu_clock), pixel_clock) - 1;

    if (div_ratio > 0xFF || div_ratio < 0) {
        dev_dbg(ipu->dev, "value of pixel_clock extends normal range\n");
        return -EINVAL;
    }

    temp = ipu_csi_read(ipu, csi, CSI_SENS_CONF);
    temp &= ~CSI_SENS_CONF_DIVRATIO_MASK;
    ipu_csi_write(ipu, csi, temp | (div_ratio << CSI_SENS_CONF_DIVRATIO_SHIFT), CSI_SENS_CONF);

    return 0;
}

/**
 * @brief 按像素格式与信号时序初始化 CSI 接口
 *
 * @details 先按 pixel_fmt 推导 SENS_DATA_FORMAT 编码（YUV422、RGB/YUV444、
 *          Bayer、RGB565、RGB555），遇到不支持的格式直接返回 -EINVAL；再把数据位宽、
 *          数据/行场同步/像素时钟极性、外部同步、时钟模式、紧打包、强制 EOF 等
 *          信号参数拼装成 CSI_SENS_CONF 写入。在持有 mutex_lock 并打开 IPU 时钟的
 *          前提下，还按数据位宽写 CSI_CCIR_CODE_3，并按 clock_mode 配置 CCIR 码表：
 *          CCIR656 逐行模式写通用值；CCIR656 隔行模式按 720x525（NTSC）或
 *          720x625（PAL）填两套场消隐/有效区码并打开错误检测，其他分辨率报错并
 *          释放锁、关闭时钟后返回 -EINVAL；CCIR1120 各模式写通用值并打开错误检测；
 *          门控/非门控时钟模式写通用值并关闭错误检测。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] width 传感器宽度（像素）
 * @param[in] height 传感器高度（像素）
 * @param[in] pixel_fmt 传感器输出像素格式
 * @param[in] cfg_param CSI 信号配置，csi 字段指定实例索引；data_fmt 会被本函数覆盖
 *
 * @return 成功返回 0；像素格式不支持或 CCIR656 隔行分辨率不支持时返回 -EINVAL
 */
int32_t ipu_csi_init_interface(struct ipu_soc *ipu, uint16_t width, uint16_t height, uint32_t pixel_fmt, ipu_csi_signal_cfg_t cfg_param)
{
    uint32_t data = 0;
    uint32_t csi  = cfg_param.csi;

    /* Set SENS_DATA_FORMAT bits (8, 9 and 10)
       RGB or YUV444 is 0 which is current value in data so not set
       explicitly
       This is also the default value if attempts are made to set it to
       something invalid. */
    switch (pixel_fmt) {
        case IPU_PIX_FMT_YUYV:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_YUV422_YUYV;
            break;

        case IPU_PIX_FMT_UYVY:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_YUV422_UYVY;
            break;

        case IPU_PIX_FMT_RGB24:
        case IPU_PIX_FMT_BGR24:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_RGB_YUV444;
            break;

        case IPU_PIX_FMT_GENERIC:
        case IPU_PIX_FMT_GENERIC_16:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_BAYER;
            break;

        case IPU_PIX_FMT_RGB565:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_RGB565;
            break;

        case IPU_PIX_FMT_RGB555:
            cfg_param.data_fmt = CSI_SENS_CONF_DATA_FMT_RGB555;
            break;

        default:
            dev_dbg(ipu->dev, "%s:pixel_fmt=%x\n", __func__, pixel_fmt);
            return -EINVAL;
    }

    /* Set the CSI_SENS_CONF register remaining fields */
    data |= cfg_param.data_width << CSI_SENS_CONF_DATA_WIDTH_SHIFT | cfg_param.data_fmt << CSI_SENS_CONF_DATA_FMT_SHIFT |
            cfg_param.data_pol << CSI_SENS_CONF_DATA_POL_SHIFT | cfg_param.Vsync_pol << CSI_SENS_CONF_VSYNC_POL_SHIFT |
            cfg_param.Hsync_pol << CSI_SENS_CONF_HSYNC_POL_SHIFT | cfg_param.pixclock_pol << CSI_SENS_CONF_PIX_CLK_POL_SHIFT |
            cfg_param.ext_vsync << CSI_SENS_CONF_EXT_VSYNC_SHIFT | cfg_param.clock_mode << CSI_SENS_CONF_SENS_PRTCL_SHIFT |
            cfg_param.pack_tight << CSI_SENS_CONF_PACK_TIGHT_SHIFT | cfg_param.force_eof << CSI_SENS_CONF_FORCE_EOF_SHIFT |
            cfg_param.data_en_pol << CSI_SENS_CONF_DATA_EN_POL_SHIFT;

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    ipu_csi_write(ipu, csi, data, CSI_SENS_CONF);

    /* Setup sensor frame size */

    dev_dbg(ipu->dev, "%s: %dx%d\n", __func__, width, height);

    /* Set CCIR registers */
    ipu_csi_write(ipu, csi, (cfg_param.data_width == IPU_CSI_DATA_WIDTH_10) ? 0x03FF00000 : 0x00FF0000, CSI_CCIR_CODE_3);

    if (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR656_PROGRESSIVE) {
        /*
         *      bit 5-3: start of blanking line command
         *      bit 18-16: End of active line command
         *      bit 21-19: start of active line command
         *      10 bit mode of GS2971 interleaves this streams, giving
         *      0x3ff,0x3ff,0x000,0x000,0x000,0x000,xy,xy
         *      so, it cannot be used in 656 mode. It needs 1120 mode.
         */
        ipu_csi_write(ipu, csi, (6 << 3) | (4 << 16), CSI_CCIR_CODE_1);
    } else if (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR656_INTERLACED) {
        if (width == 720 && height <= 525) {
            /* NTSC case */
            /*
             * Field0BlankEnd = 0x7, Field0BlankStart = 0x3,
             * Field0ActiveEnd = 0x5, Field0ActiveStart = 0x1
             */
            ipu_csi_write(ipu, csi, 0xD07DF, CSI_CCIR_CODE_1);
            /*
             * Field1BlankEnd = 0x6, Field1BlankStart = 0x2,
             * Field1ActiveEnd = 0x4, Field1ActiveStart = 0
             */
            ipu_csi_write(ipu, csi, 0x40596, CSI_CCIR_CODE_2);
        } else if (width == 720 && height <= 625) {
            /* PAL case */
            /*
             * Field0BlankEnd = 0x6, Field0BlankStart = 0x2,
             * Field0ActiveEnd = 0x4, Field0ActiveStart = 0
             */
            ipu_csi_write(ipu, csi, 0x40596, CSI_CCIR_CODE_1);
            /*
             * Field1BlankEnd = 0x7, Field1BlankStart = 0x3,
             * Field1ActiveEnd = 0x5, Field1ActiveStart = 0x1
             */
            ipu_csi_write(ipu, csi, 0xD07DF, CSI_CCIR_CODE_2);
        } else {
            dev_err(
                ipu->dev, "Unsupported CCIR656 interlaced "
                          "video mode\n");
            mutex_unlock(&ipu->mutex_lock);
            _ipu_put(ipu);
            return -EINVAL;
        }

        _ipu_csi_ccir_err_detection_enable(ipu, csi);
    } else if (
        (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR1120_PROGRESSIVE_DDR) || (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR1120_PROGRESSIVE_SDR) ||
        (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR1120_INTERLACED_DDR) || (cfg_param.clock_mode == IPU_CSI_CLK_MODE_CCIR1120_INTERLACED_SDR)) {
        ipu_csi_write(ipu, csi, (6 << 3) | (4 << 16), CSI_CCIR_CODE_1);
        _ipu_csi_ccir_err_detection_enable(ipu, csi);
    } else if ((cfg_param.clock_mode == IPU_CSI_CLK_MODE_GATED_CLK) || (cfg_param.clock_mode == IPU_CSI_CLK_MODE_NONGATED_CLK)) {
        ipu_csi_write(ipu, csi, (6 << 3) | (4 << 16), CSI_CCIR_CODE_1);
        _ipu_csi_ccir_err_detection_disable(ipu, csi);
    }

    dev_dbg(ipu->dev, "CSI_SENS_CONF = 0x%08X\n", ipu_csi_read(ipu, csi, CSI_SENS_CONF));
    dev_dbg(ipu->dev, "CSI_ACT_FRM_SIZE = 0x%08X\n", ipu_csi_read(ipu, csi, CSI_ACT_FRM_SIZE));

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);

    return 0;
}

EXPORT_SYMBOL(ipu_csi_init_interface);

/**
 * @brief 读取 CSI 当前使用的传感器接口协议
 *
 * @details 在打开 IPU 时钟的区间内读出 CSI_SENS_CONF 的 SENS_PRTCL 字段（接口
 *          类型编码，如 CCIR656/CCIR1120、门控或非门控时钟），读完后关闭时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return SENS_PRTCL 字段的原始编码值
 */
int32_t ipu_csi_get_sensor_protocol(struct ipu_soc *ipu, uint32_t csi)
{
    int ret;
    _ipu_get(ipu);
    ret = (ipu_csi_read(ipu, csi, CSI_SENS_CONF) & CSI_SENS_CONF_SENS_PRTCL_MASK) >> CSI_SENS_CONF_SENS_PRTCL_SHIFT;
    _ipu_put(ipu);
    return ret;
}

EXPORT_SYMBOL(ipu_csi_get_sensor_protocol);

/**
 * @brief 打开或关闭 CSI 传感器主时钟
 *
 * @details 若该 CSI 未配置 csi_clock 则直接返回；flag 为 true 时使能时钟，并在
 *          wait 为 true 时休眠 10ms 等待时钟稳定（不同于早期注释所述的 100ms），
 *          flag 为 false 时关闭时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 * @param[in] flag true 表示使能 mclk，false 表示关闭
 * @param[in] wait true 表示使能后等待时钟稳定
 *
 * @return 恒为 0
 */
int ipu_csi_enable_mclk(struct ipu_soc *ipu, int csi, bool flag, bool wait)
{
    /* Return immediately if there is no csi_clock to manage */
    if (ipu->csi_clock[csi] == NULL) {
        return 0;
    }

    if (flag) {
        clock_enable(ipu->csi_clock[csi]);

        if (wait == true) {
            msleep(10);
        }
    } else {
        clock_disable(ipu->csi_clock[csi]);
    }

    return 0;
}

EXPORT_SYMBOL(ipu_csi_enable_mclk);

/**
 * @brief 读取 CSI 当前有效窗口尺寸
 *
 * @details 在打开 IPU 时钟并持有 mutex_lock 的情况下读取 CSI_ACT_FRM_SIZE，
 *          低 16 位加一作为宽度、高 16 位加一作为高度（寄存器保存的是减一值）。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[out] width 返回的窗口宽度（像素）
 * @param[out] height 返回的窗口高度（像素）
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void ipu_csi_get_window_size(struct ipu_soc *ipu, uint32_t *width, uint32_t *height, uint32_t csi)
{
    uint32_t reg;

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    reg     = ipu_csi_read(ipu, csi, CSI_ACT_FRM_SIZE);
    *width  = (reg & 0xFFFF) + 1;
    *height = (reg >> 16 & 0xFFFF) + 1;

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);
}

EXPORT_SYMBOL(ipu_csi_get_window_size);

/**
 * @brief 设置 CSI 有效窗口尺寸
 *
 * @details 在打开 IPU 时钟并持有 mutex_lock 的情况下，把宽度减一写入
 *          CSI_ACT_FRM_SIZE 的低 16 位、高度减一写入高 16 位。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] width 窗口宽度（像素）
 * @param[in] height 窗口高度（像素）
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void ipu_csi_set_window_size(struct ipu_soc *ipu, uint32_t width, uint32_t height, uint32_t csi)
{
    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    ipu_csi_write(ipu, csi, (width - 1) | (height - 1) << 16, CSI_ACT_FRM_SIZE);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);
}

EXPORT_SYMBOL(ipu_csi_set_window_size);

/**
 * @brief 设置 CSI 输出窗口的起始位置
 *
 * @details 在打开 IPU 时钟并持有 mutex_lock 的情况下，读出 CSI_OUT_FRM_CTRL，
 *          仅清除水平/垂直偏移字段后填入 left 与 top，其他控制位保持不变。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] left 窗口水平起点（像素）
 * @param[in] top 窗口垂直起点（行）
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void ipu_csi_set_window_pos(struct ipu_soc *ipu, uint32_t left, uint32_t top, uint32_t csi)
{
    uint32_t temp;

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp &= ~(CSI_HSC_MASK | CSI_VSC_MASK);
    temp |= ((top << CSI_VSC_SHIFT) | (left << CSI_HSC_SHIFT));
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);
}

EXPORT_SYMBOL(ipu_csi_set_window_pos);

/**
 * @brief 同时设置 CSI 传感器帧尺寸、有效窗口尺寸与裁剪起点
 *
 * @details 进入时先做范围检查：left 不得达到 2^13、top 不得达到 2^12，越界时打印
 *          错误并把 left/top 清零、把传感器尺寸 swidth/sheight 改为窗口尺寸
 *          width/height，即退化为不裁剪。随后在打开 IPU 时钟并持有 mutex_lock 的
 *          情况下，把传感器尺寸减一写入 CSI_SENS_FRM_SIZE、窗口尺寸减一写入
 *          CSI_ACT_FRM_SIZE，并把 left/top 写入 CSI_OUT_FRM_CTRL 的偏移字段
 *          （其余控制位保留）。调用者需保证 sheight 不小于 top 加 height、
 *          swidth 不小于 left 加 width；隔行时 left 的含义是每场行数。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] swidth 传感器帧宽度（像素）
 * @param[in] sheight 传感器帧高度（行）
 * @param[in] width 有效窗口宽度（像素）
 * @param[in] height 有效窗口高度（行）
 * @param[in] left 窗口水平起点（像素）
 * @param[in] top 窗口垂直起点（行）
 * @param[in] csi CSI 实例索引（0 或 1）
 */

void ipu_csi_window_size_crop(
    struct ipu_soc *ipu, uint32_t swidth, uint32_t sheight, uint32_t width, uint32_t height, uint32_t left, uint32_t top, uint32_t csi)
{
    uint32_t temp;

    if ((left >= (1 << 13)) || (top >= (1 << 12))) {
        pr_err("%s: Error left=%x top=%x\n", __func__, left, top);
        left    = 0;
        top     = 0;
        swidth  = width;
        sheight = height;
    }

    _ipu_get(ipu);

    /*
     * sheight >= top + height
     * swidth >= left + width,  unless interlaced
     * left = # of lines/field if interlaced
     */
    mutex_lock(&ipu->mutex_lock);
    ipu_csi_write(ipu, csi, (swidth - 1) | (sheight - 1) << 16, CSI_SENS_FRM_SIZE);
    ipu_csi_write(ipu, csi, (width - 1) | (height - 1) << 16, CSI_ACT_FRM_SIZE);

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp &= ~(CSI_HSC_MASK | CSI_VSC_MASK);
    temp |= ((top << CSI_VSC_SHIFT) | (left << CSI_HSC_SHIFT));
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);
}

EXPORT_SYMBOL(ipu_csi_window_size_crop);

/**
 * @brief 使能 CSI 水平二分之一抽取（缩小）
 *
 * @details 读出 CSI_OUT_FRM_CTRL，置位 CSI_HORI_DOWNSIZE_EN 后写回，使输出宽度
 *          减半。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_horizontal_downsize_enable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp |= CSI_HORI_DOWNSIZE_EN;
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);
}

/**
 * @brief 关闭 CSI 水平二分之一抽取
 *
 * @details 读出 CSI_OUT_FRM_CTRL，清除 CSI_HORI_DOWNSIZE_EN 后写回，输出恢复原始
 *          宽度。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_horizontal_downsize_disable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp &= ~CSI_HORI_DOWNSIZE_EN;
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);
}

/**
 * @brief 使能 CSI 垂直二分之一抽取（缩小）
 *
 * @details 读出 CSI_OUT_FRM_CTRL，置位 CSI_VERT_DOWNSIZE_EN 后写回，使输出高度
 *          减半。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_vertical_downsize_enable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp |= CSI_VERT_DOWNSIZE_EN;
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);
}

/**
 * @brief 关闭 CSI 垂直二分之一抽取
 *
 * @details 读出 CSI_OUT_FRM_CTRL，清除 CSI_VERT_DOWNSIZE_EN 后写回，输出恢复原始
 *          高度。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_vertical_downsize_disable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_OUT_FRM_CTRL);
    temp &= ~CSI_VERT_DOWNSIZE_EN;
    ipu_csi_write(ipu, csi, temp, CSI_OUT_FRM_CTRL);
}

/**
 * @brief 打开或关闭 CSI 内部测试图案发生器
 *
 * @details active 为 false 时只清除 CSI_TST_CTRL 中的测试模式使能位；为 true 时先
 *          调用 _ipu_csi_mclock_set 按 pix_clock 设置 mclk 分频，再清除 R/G/B 三个
 *          分量字段、使能测试模式，并把偶像素的 RGB 值写入对应字段（三者共用同一
 *          组字段，因此奇像素颜色由硬件固定推导）。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] active true 表示启用测试图案，false 表示关闭
 * @param[in] r_value 测试图案中偶像素的红色分量
 * @param[in] g_value 测试图案中偶像素的绿色分量
 * @param[in] b_value 测试图案中偶像素的蓝色分量
 * @param[in] pix_clock 期望的像素时钟频率（Hz），仅在启用时使用
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @note 启用路径忽略 _ipu_csi_mclock_set 的返回值，分频失败时测试图案仍会被打开。
 *       属代码现状，本批仅登记不改。
 */
void _ipu_csi_set_test_generator(
    struct ipu_soc *ipu, bool active, uint32_t r_value, uint32_t g_value, uint32_t b_value, uint32_t pix_clock, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_TST_CTRL);

    if (active == false) {
        temp &= ~CSI_TEST_GEN_MODE_EN;
        ipu_csi_write(ipu, csi, temp, CSI_TST_CTRL);
    } else {
        /* Set sensb_mclk div_ratio*/
        _ipu_csi_mclock_set(ipu, pix_clock, csi);

        temp &= ~(CSI_TEST_GEN_R_MASK | CSI_TEST_GEN_G_MASK | CSI_TEST_GEN_B_MASK);
        temp |= CSI_TEST_GEN_MODE_EN;
        temp |= (r_value << CSI_TEST_GEN_R_SHIFT) | (g_value << CSI_TEST_GEN_G_SHIFT) | (b_value << CSI_TEST_GEN_B_SHIFT);
        ipu_csi_write(ipu, csi, temp, CSI_TST_CTRL);
    }
}

/**
 * @brief 使能 CCIR 隔行模式的错误检测与纠正
 *
 * @details 读出 CSI_CCIR_CODE_1，置位 CSI_CCIR_ERR_DET_EN 后写回，用于带保护位的
 *          CCIR 隔行视频。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_ccir_err_detection_enable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_CCIR_CODE_1);
    temp |= CSI_CCIR_ERR_DET_EN;
    ipu_csi_write(ipu, csi, temp, CSI_CCIR_CODE_1);
}

/**
 * @brief 关闭 CCIR 隔行模式的错误检测与纠正
 *
 * @details 读出 CSI_CCIR_CODE_1，清除 CSI_CCIR_ERR_DET_EN 后写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_csi_ccir_err_detection_disable(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_csi_read(ipu, csi, CSI_CCIR_CODE_1);
    temp &= ~CSI_CCIR_ERR_DET_EN;
    ipu_csi_write(ipu, csi, temp, CSI_CCIR_CODE_1);
}

/**
 * @brief 设置某路 MIPI 数据标识（DI）
 *
 * @details di_val 超过 0xFF 时直接返回 -EINVAL。否则读出 CSI_MIPI_DI，按 num 选择
 *          DI0 至 DI3 中对应的 8 位字段：先清掩码再写入 di_val，四个字段位于同一
 *          寄存器的不同位段；num 非法时不写寄存器并返回 -EINVAL。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] num MIPI DI 编号（IPU_CSI_MIPI_DI0 至 IPU_CSI_MIPI_DI3）
 * @param[in] di_val 数据标识值，不得超过 0xFF
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return 成功返回 0；di_val 或 num 非法时返回 -EINVAL
 */
int _ipu_csi_set_mipi_di(struct ipu_soc *ipu, uint32_t num, uint32_t di_val, uint32_t csi)
{
    uint32_t temp;
    int      retval = 0;

    if (di_val > 0xFFL) {
        retval = -EINVAL;
        goto err;
    }

    temp = ipu_csi_read(ipu, csi, CSI_MIPI_DI);

    switch (num) {
        case IPU_CSI_MIPI_DI0:
            temp &= ~CSI_MIPI_DI0_MASK;
            temp |= (di_val << CSI_MIPI_DI0_SHIFT);
            ipu_csi_write(ipu, csi, temp, CSI_MIPI_DI);
            break;

        case IPU_CSI_MIPI_DI1:
            temp &= ~CSI_MIPI_DI1_MASK;
            temp |= (di_val << CSI_MIPI_DI1_SHIFT);
            ipu_csi_write(ipu, csi, temp, CSI_MIPI_DI);
            break;

        case IPU_CSI_MIPI_DI2:
            temp &= ~CSI_MIPI_DI2_MASK;
            temp |= (di_val << CSI_MIPI_DI2_SHIFT);
            ipu_csi_write(ipu, csi, temp, CSI_MIPI_DI);
            break;

        case IPU_CSI_MIPI_DI3:
            temp &= ~CSI_MIPI_DI3_MASK;
            temp |= (di_val << CSI_MIPI_DI3_SHIFT);
            ipu_csi_write(ipu, csi, temp, CSI_MIPI_DI);
            break;

        default:
            retval = -EINVAL;
    }

err:
    return retval;
}

/**
 * @brief 配置送往 ISP 的帧跳过规则
 *
 * @details max_ratio 超过 5 时返回 -EINVAL。否则读出 CSI_SKIP，清除最大比率与跳过
 *          掩码后，把 max_ratio 写入最大比率字段、skip 写入跳过使能字段，表示在每个
 *          max_ratio 帧的周期内按 skip 的位图跳过指定帧。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] skip 跳帧位图，置 1 的位表示跳过对应帧
 * @param[in] max_ratio 跳帧周期的帧数，最大为 5
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return 成功返回 0；max_ratio 越界返回 -EINVAL
 */
int _ipu_csi_set_skip_isp(struct ipu_soc *ipu, uint32_t skip, uint32_t max_ratio, uint32_t csi)
{
    uint32_t temp;
    int      retval = 0;

    if (max_ratio > 5) {
        retval = -EINVAL;
        goto err;
    }

    temp = ipu_csi_read(ipu, csi, CSI_SKIP);
    temp &= ~(CSI_MAX_RATIO_SKIP_ISP_MASK | CSI_SKIP_ISP_MASK);
    temp |= (max_ratio << CSI_MAX_RATIO_SKIP_ISP_SHIFT) | (skip << CSI_SKIP_ISP_SHIFT);
    ipu_csi_write(ipu, csi, temp, CSI_SKIP);

err:
    return retval;
}

/**
 * @brief 配置送往 SMFC 的帧跳过规则
 *
 * @details max_ratio 超过 5 或 id 超过 3 时返回 -EINVAL。否则读出 CSI_SKIP，清除
 *          最大比率、ID 与跳过掩码后，分别写入 max_ratio、id 与 skip，含义为在
 *          每个 max_ratio 帧的周期内，把 id 指定的 CSI 通道按 skip 位图跳帧后送往
 *          SMFC。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] skip 跳帧位图，置 1 的位表示跳过对应帧
 * @param[in] max_ratio 跳帧周期的帧数，最大为 5
 * @param[in] id 参与跳帧的 CSI 到 SMFC 通道编号，最大为 3
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return 成功返回 0；max_ratio 或 id 越界返回 -EINVAL
 */
int _ipu_csi_set_skip_smfc(struct ipu_soc *ipu, uint32_t skip, uint32_t max_ratio, uint32_t id, uint32_t csi)
{
    uint32_t temp;
    int      retval = 0;

    if (max_ratio > 5 || id > 3) {
        retval = -EINVAL;
        goto err;
    }

    temp = ipu_csi_read(ipu, csi, CSI_SKIP);
    temp &= ~(CSI_MAX_RATIO_SKIP_SMFC_MASK | CSI_ID_2_SKIP_MASK | CSI_SKIP_SMFC_MASK);
    temp |= (max_ratio << CSI_MAX_RATIO_SKIP_SMFC_SHIFT) | (id << CSI_ID_2_SKIP_SHIFT) | (skip << CSI_SKIP_SMFC_SHIFT);
    ipu_csi_write(ipu, csi, temp, CSI_SKIP);

err:
    return retval;
}

/**
 * @brief 建立 CSI 到 IDMAC 通道的 SMFC 映射
 *
 * @details 读出 SMFC_MAP，按 channel 选中 CH0 至 CH3 之一的字段，先清掩码再写入
 *          “(csi 左移 2 位) 或 mipi_id”，即用 4 位编码表示数据源（CSI 实例与 MIPI
 *          虚拟通道号）与目标 IDMAC 通道的对应关系；channel 不是 CSI_MEM0 至
 *          CSI_MEM3 时不写寄存器直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标 IDMAC 通道（CSI_MEM0 至 CSI_MEM3）
 * @param[in] mipi_id MIPI 虚拟通道号（0 至 3）
 * @param[in] csi CSI 实例索引（0 或 1）
 */
void _ipu_smfc_init(struct ipu_soc *ipu, ipu_channel_t channel, uint32_t mipi_id, uint32_t csi)
{
    uint32_t temp;

    temp = ipu_smfc_read(ipu, SMFC_MAP);

    switch (channel) {
        case CSI_MEM0:
            temp &= ~SMFC_MAP_CH0_MASK;
            temp |= ((csi << 2) | mipi_id) << SMFC_MAP_CH0_SHIFT;
            break;

        case CSI_MEM1:
            temp &= ~SMFC_MAP_CH1_MASK;
            temp |= ((csi << 2) | mipi_id) << SMFC_MAP_CH1_SHIFT;
            break;

        case CSI_MEM2:
            temp &= ~SMFC_MAP_CH2_MASK;
            temp |= ((csi << 2) | mipi_id) << SMFC_MAP_CH2_SHIFT;
            break;

        case CSI_MEM3:
            temp &= ~SMFC_MAP_CH3_MASK;
            temp |= ((csi << 2) | mipi_id) << SMFC_MAP_CH3_SHIFT;
            break;

        default:
            return;
    }

    ipu_smfc_write(ipu, temp, SMFC_MAP);
}

/**
 * @brief 设置 SMFC 指定通道的水位线
 *
 * @details 读出 SMFC_WMC，按 channel 选择通道 0 至 3：set 为 true 时写 SET 水位
 *          字段（FIFO 达到该值触发写请求），为 false 时写 CLR 水位字段，均为先清
 *          掩码再写入 level；channel 非法时不写寄存器直接返回。
 *          硬件对各通道的使能组合与每通道 FIFO 大小有额外约束，调用者需自行保证。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标通道（CSI_MEM0 至 CSI_MEM3）
 * @param[in] set true 表示设置 SET 水位，false 表示设置 CLR 水位
 * @param[in] level 水位值（以 FIFO 相对大小表示）
 */
void _ipu_smfc_set_wmc(struct ipu_soc *ipu, ipu_channel_t channel, bool set, uint32_t level)
{
    uint32_t temp;

    temp = ipu_smfc_read(ipu, SMFC_WMC);

    switch (channel) {
        case CSI_MEM0:
            if (set == true) {
                temp &= ~SMFC_WM0_SET_MASK;
                temp |= level << SMFC_WM0_SET_SHIFT;
            } else {
                temp &= ~SMFC_WM0_CLR_MASK;
                temp |= level << SMFC_WM0_CLR_SHIFT;
            }

            break;

        case CSI_MEM1:
            if (set == true) {
                temp &= ~SMFC_WM1_SET_MASK;
                temp |= level << SMFC_WM1_SET_SHIFT;
            } else {
                temp &= ~SMFC_WM1_CLR_MASK;
                temp |= level << SMFC_WM1_CLR_SHIFT;
            }

            break;

        case CSI_MEM2:
            if (set == true) {
                temp &= ~SMFC_WM2_SET_MASK;
                temp |= level << SMFC_WM2_SET_SHIFT;
            } else {
                temp &= ~SMFC_WM2_CLR_MASK;
                temp |= level << SMFC_WM2_CLR_SHIFT;
            }

            break;

        case CSI_MEM3:
            if (set == true) {
                temp &= ~SMFC_WM3_SET_MASK;
                temp |= level << SMFC_WM3_SET_SHIFT;
            } else {
                temp &= ~SMFC_WM3_CLR_MASK;
                temp |= level << SMFC_WM3_CLR_SHIFT;
            }

            break;

        default:
            return;
    }

    ipu_smfc_write(ipu, temp, SMFC_WMC);
}

/**
 * @brief 设置 SMFC 指定通道的突发长度
 *
 * @details 读出 SMFC_BS，按 channel 选择通道 0 至 3 的突发长度字段，先清掩码再写入
 *          bs（调用者应传入实际突发长度减一）；channel 非法时不写寄存器直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标通道（CSI_MEM0 至 CSI_MEM3）
 * @param[in] bs 突发长度编码，应为实际突发长度减一
 */
void _ipu_smfc_set_burst_size(struct ipu_soc *ipu, ipu_channel_t channel, uint32_t bs)
{
    uint32_t temp;

    temp = ipu_smfc_read(ipu, SMFC_BS);

    switch (channel) {
        case CSI_MEM0:
            temp &= ~SMFC_BS0_MASK;
            temp |= bs << SMFC_BS0_SHIFT;
            break;

        case CSI_MEM1:
            temp &= ~SMFC_BS1_MASK;
            temp |= bs << SMFC_BS1_SHIFT;
            break;

        case CSI_MEM2:
            temp &= ~SMFC_BS2_MASK;
            temp |= bs << SMFC_BS2_SHIFT;
            break;

        case CSI_MEM3:
            temp &= ~SMFC_BS3_MASK;
            temp |= bs << SMFC_BS3_SHIFT;
            break;

        default:
            return;
    }

    ipu_smfc_write(ipu, temp, SMFC_BS);
}

/**
 * @brief 按目标通道配置 CSI 数据流向
 *
 * @details 先读出 CSI_CPD_CTRL 并清除其中的 0x13 位，同时读出 CSI_SENS_CONF 并
 *          清除数据去向字段。通道为 CSI_MEM0 至 CSI_MEM3 时去向置为 IDMAC，并在
 *          传感器数据位宽为 10 位时启用压缩器（置 CPD_CTRL 的 bit4），把
 *          CPD_OFFSET1/2 清零，并写入 16 组压缩范围系数与 4 组斜率系数，使 10 位
 *          数据压缩为 8 位后再入内存；通道为 CSI_PRP_ENC_MEM 或 CSI_PRP_VF_MEM 时
 *          去向置为 IC；其余通道返回 -EINVAL 且不写寄存器。最后把去向字段合入
 *          CSI_SENS_CONF，连同 CPD_CTRL 一起写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标通道
 * @param[in] csi CSI 实例索引（0 或 1）
 *
 * @return 成功返回 0；通道不支持时返回 -EINVAL
 */
int _ipu_csi_init(struct ipu_soc *ipu, ipu_channel_t channel, uint32_t csi)
{
    uint32_t csi_sens_conf, csi_dest;
    int      retval = 0;
    uint32_t ctrl   = ipu_csi_read(ipu, csi, CSI_CPD_CTRL) & ~0x13;

    csi_sens_conf   = ipu_csi_read(ipu, csi, CSI_SENS_CONF);
    csi_sens_conf &= ~CSI_SENS_CONF_DATA_DEST_MASK;

    switch (channel) {
        case CSI_MEM0:
        case CSI_MEM1:
        case CSI_MEM2:
        case CSI_MEM3:
            csi_dest = CSI_DATA_DEST_IDMAC;

            if (((csi_sens_conf >> CSI_SENS_CONF_DATA_WIDTH_SHIFT) & 0x0f) == IPU_CSI_DATA_WIDTH_10) {
                /* Send to compander before memory to reduce to 8 bits */
                /* y = Min[255, (y1[k] + (((x-x1[k])*slope[k])>>6 + 1))>>1] */
                int i;

                ctrl |= (1 << 4);
                ipu_csi_write(ipu, csi, 0, CSI_CPD_OFFSET1);
                ipu_csi_write(ipu, csi, 0, CSI_CPD_OFFSET2);

                for (i = 0; i < 16; i += 2) {
                    uint32_t c = ((i + 1) << (16 + 5)) | (i << (0 + 5));

                    ipu_csi_write(ipu, csi, c, CSI_CPD_RC((i >> 1)));
                    ipu_csi_write(ipu, csi, c, CSI_CPD_GRC((i >> 1)));
                    ipu_csi_write(ipu, csi, c, CSI_CPD_GBC((i >> 1)));
                    ipu_csi_write(ipu, csi, c, CSI_CPD_BC((i >> 1)));
                }

                for (i = 0; i < 16; i += 4) {
                    uint32_t slope = 1 << 5;
                    uint32_t s     = (slope << 24) | (slope << 16) | (slope << 8) | (slope << 0);
                    ipu_csi_write(ipu, csi, s, CSI_CPD_RS((i >> 2)));
                    ipu_csi_write(ipu, csi, s, CSI_CPD_GRS((i >> 2)));
                    ipu_csi_write(ipu, csi, s, CSI_CPD_GBS((i >> 2)));
                    ipu_csi_write(ipu, csi, s, CSI_CPD_BS((i >> 2)));
                }
            }

            break;

        case CSI_PRP_ENC_MEM:
        case CSI_PRP_VF_MEM:
            csi_dest = CSI_DATA_DEST_IC;
            break;

        default:
            retval = -EINVAL;
            goto err;
    }

    csi_sens_conf |= csi_dest << CSI_SENS_CONF_DATA_DEST_SHIFT;

    dev_dbg(ipu->dev, "%s:CSI_SENS_CONF: ipu=%p,csi=%x,data=%x\n", __func__, ipu, csi, csi_sens_conf);
    ipu_csi_write(ipu, csi, ctrl, CSI_CPD_CTRL);
    ipu_csi_write(ipu, csi, csi_sens_conf, CSI_SENS_CONF);
err:
    return retval;
}

/**
 * @brief CSI 帧结束中断处理函数
 *
 * @details 把 dev_id 解释为 ipu_soc，直接完成该 IPU 的 csi_comp 完成量，用于唤醒
 *          _ipu_csi_wait4eof 中的等待；不读取中断状态寄存器，也不做错误区分。
 *
 * @param[in] irq 中断号，本函数未使用
 * @param[in] dev_id 指向 ipu_soc 的上下文指针
 *
 * @return IRQ_HANDLED
 */
static irqreturn_t csi_irq_handler(int irq, void *dev_id)
{
    struct ipu_soc    *ipu  = dev_id;
    struct completion *comp = &ipu->csi_comp;

    complete(comp);
    return IRQ_HANDLED;
}

/**
 * @brief 等待 CSI 输出帧结束
 *
 * @details 按通道映射到对应的 EOF 中断号（CSI_MEM0 至 CSI_MEM3 分别对应 CSI0 至
 *          CSI3 输出 EOF，CSI_PRP_ENC_MEM 与 CSI_PRP_VF_MEM 对应 PRP 编码/取景输出
 *          EOF），不是上述通道时打印错误并返回。随后重新初始化 csi_comp，注册中断
 *          处理函数（失败则打印“irq in use”并返回），最多等待 500ms，最后释放中断。
 *          调试日志中的 “%d * 10ms” 是按 10ms 单位换算的剩余时间，与实际 500ms
 *          超时并不一致。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标 CSI/PRP 输出通道
 */
void _ipu_csi_wait4eof(struct ipu_soc *ipu, ipu_channel_t channel)
{
    int ret;
    int irq = 0;

    if (channel == CSI_MEM0) {
        irq = IPU_IRQ_CSI0_OUT_EOF;
    } else if (channel == CSI_MEM1) {
        irq = IPU_IRQ_CSI1_OUT_EOF;
    } else if (channel == CSI_MEM2) {
        irq = IPU_IRQ_CSI2_OUT_EOF;
    } else if (channel == CSI_MEM3) {
        irq = IPU_IRQ_CSI3_OUT_EOF;
    } else if (channel == CSI_PRP_ENC_MEM) {
        irq = IPU_IRQ_PRP_ENC_OUT_EOF;
    } else if (channel == CSI_PRP_VF_MEM) {
        irq = IPU_IRQ_PRP_VF_OUT_EOF;
    } else {
        dev_err(ipu->dev, "Not a CSI channel\n");
        return;
    }

    init_completion(&ipu->csi_comp);
    ret = ipu_request_irq(ipu, irq, csi_irq_handler, 0, NULL, ipu);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret < 0) {
        dev_err(ipu->dev, "CSI irq %d in use\n", irq);
        return;
    }

    ret = wait_for_completion_timeout(&ipu->csi_comp, msecs_to_jiffies(500));
    ipu_free_irq(ipu, irq, ipu);
    dev_dbg(ipu->dev, "CSI stop timeout - %d * 10ms\n", 5 - ret);
}
