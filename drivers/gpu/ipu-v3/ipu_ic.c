/**
 * @file drivers/gpu/ipu-v3/ipu_ic.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2005-2013 Freescale Semiconductor, Inc. All Rights Reserved.
 */

/*
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 */

/*
 * @file ipu_ic.c
 *
 * @brief IPU IC functions
 *
 * @ingroup IPU
 */
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/videodev2.h>
#include <video/ipu-v3.h>

#include "ipu_param_mem.h"
#include "ipu_regs.h"

enum {
    IC_TASK_VIEWFINDER,
    IC_TASK_ENCODER,
    IC_TASK_POST_PROCESSOR
};

static void _init_csc(struct ipu_soc *ipu, uint8_t ic_task, ipu_color_space_t in_format, ipu_color_space_t out_format, int csc_index);

static int _calc_resize_coeffs(struct ipu_soc *ipu, uint32_t inSize, uint32_t outSize, uint32_t *resizeCoeff, uint32_t *downsizeCoeff);

/**
 * @brief 手动指定 VDI 处理的顶场
 *
 * @details 读出 VDI_C 寄存器，top_field_0 为 true 时清除 VDI_C_TOP_FIELD_MAN_1
 *          （以第 0 场为顶场），否则置位（以第 1 场为顶场），然后写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] top_field_0 true 表示顶场为第 0 场
 */

void _ipu_vdi_set_top_field_man(struct ipu_soc *ipu, bool top_field_0)
{
    uint32_t reg;

    reg = ipu_vdi_read(ipu, VDI_C);

    if (top_field_0) {
        reg &= ~VDI_C_TOP_FIELD_MAN_1;
    } else {
        reg |= VDI_C_TOP_FIELD_MAN_1;
    }

    ipu_vdi_write(ipu, reg, VDI_C);
}

/**
 * @brief 设置 VDI 的运动检测级别
 *
 * @details 先清除 VDI_C 中三个运动选择位（FULL/MED/LOW），再按 motion_sel 置位：
 *          HIGH_MOTION 用 FULL 位，MED_MOTION 用 MED 位，其余取值一律按 LOW 处理，
 *          最后写回寄存器并打印调试日志。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] motion_sel 运动检测级别（HIGH_MOTION、MED_MOTION 或其余低运动档）
 */

void _ipu_vdi_set_motion(struct ipu_soc *ipu, ipu_motion_sel motion_sel)
{
    uint32_t reg;

    reg = ipu_vdi_read(ipu, VDI_C);
    reg &= ~(VDI_C_MOT_SEL_FULL | VDI_C_MOT_SEL_MED | VDI_C_MOT_SEL_LOW);

    if (motion_sel == HIGH_MOTION) {
        reg |= VDI_C_MOT_SEL_FULL;
    } else if (motion_sel == MED_MOTION) {
        reg |= VDI_C_MOT_SEL_MED;
    } else {
        reg |= VDI_C_MOT_SEL_LOW;
    }

    ipu_vdi_write(ipu, reg, VDI_C);
    dev_dbg(ipu->dev, "VDI_C = \t0x%08X\n", reg);
}

/**
 * @brief 打印 IC 主要寄存器快照
 *
 * @details 依次读取并打印 IC_CONF、IC_PRP_ENC_RSC、IC_PRP_VF_RSC、IC_PP_RSC 以及
 *          IC_IDMAC_1 至 IC_IDMAC_3，输出到内核日志的 KERN_DEBUG 级别，用于调试
 *          缩放与 IDMAC 配置。函数只读寄存器，不改变任何状态。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void ic_dump_register(struct ipu_soc *ipu)
{
    printk(KERN_DEBUG "IC_CONF = \t0x%08X\n", ipu_ic_read(ipu, IC_CONF));
    printk(KERN_DEBUG "IC_PRP_ENC_RSC = \t0x%08X\n", ipu_ic_read(ipu, IC_PRP_ENC_RSC));
    printk(KERN_DEBUG "IC_PRP_VF_RSC = \t0x%08X\n", ipu_ic_read(ipu, IC_PRP_VF_RSC));
    printk(KERN_DEBUG "IC_PP_RSC = \t0x%08X\n", ipu_ic_read(ipu, IC_PP_RSC));
    printk(KERN_DEBUG "IC_IDMAC_1 = \t0x%08X\n", ipu_ic_read(ipu, IC_IDMAC_1));
    printk(KERN_DEBUG "IC_IDMAC_2 = \t0x%08X\n", ipu_ic_read(ipu, IC_IDMAC_2));
    printk(KERN_DEBUG "IC_IDMAC_3 = \t0x%08X\n", ipu_ic_read(ipu, IC_IDMAC_3));
}

/**
 * @brief 按通道使能对应的 IC 处理任务
 *
 * @details 读出 IC_CONF 后按通道置位：
 *          取景/PRP-VF 通路置 PRPVF_EN，VDI 输出置 PRPVF_EN 与 RWS_EN，
 *          旋转取景置 PRPVF_ROT_EN，编码通路置 PRPENC_EN，编码旋转置
 *          PRPENC_ROT_EN，后处理置 PP_EN，后处理旋转置 PP_ROT_EN；
 *          未列出的通道不做修改。寄存器值由读改写方式写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标通道
 */

void _ipu_ic_enable_task(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t ic_conf;

    ic_conf = ipu_ic_read(ipu, IC_CONF);

    switch (channel) {
        case CSI_PRP_VF_MEM:
        case MEM_PRP_VF_MEM:
            ic_conf |= IC_CONF_PRPVF_EN;
            break;

        case MEM_VDI_PRP_VF_MEM:
            ic_conf |= IC_CONF_PRPVF_EN;
            break;

        case MEM_VDI_MEM:
            ic_conf |= IC_CONF_PRPVF_EN | IC_CONF_RWS_EN;
            break;

        case MEM_ROT_VF_MEM:
            ic_conf |= IC_CONF_PRPVF_ROT_EN;
            break;

        case CSI_PRP_ENC_MEM:
        case MEM_PRP_ENC_MEM:
            ic_conf |= IC_CONF_PRPENC_EN;
            break;

        case MEM_ROT_ENC_MEM:
            ic_conf |= IC_CONF_PRPENC_ROT_EN;
            break;

        case MEM_PP_MEM:
            ic_conf |= IC_CONF_PP_EN;
            break;

        case MEM_ROT_PP_MEM:
            ic_conf |= IC_CONF_PP_ROT_EN;
            break;

        default:
            break;
    }

    ipu_ic_write(ipu, ic_conf, IC_CONF);
}

/**
 * @brief 按通道关闭对应的 IC 处理任务
 *
 * @details 与 @c _ipu_ic_enable_task 逐项对应，读出 IC_CONF 后清除该通道对应的
 *          使能位（VDI 输出同时清除 PRPVF_EN 与 RWS_EN），未列出的通道不做修改，
 *          最后写回寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 目标通道
 */

void _ipu_ic_disable_task(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t ic_conf;

    ic_conf = ipu_ic_read(ipu, IC_CONF);

    switch (channel) {
        case CSI_PRP_VF_MEM:
        case MEM_PRP_VF_MEM:
            ic_conf &= ~IC_CONF_PRPVF_EN;
            break;

        case MEM_VDI_PRP_VF_MEM:
            ic_conf &= ~IC_CONF_PRPVF_EN;
            break;

        case MEM_VDI_MEM:
            ic_conf &= ~(IC_CONF_PRPVF_EN | IC_CONF_RWS_EN);
            break;

        case MEM_ROT_VF_MEM:
            ic_conf &= ~IC_CONF_PRPVF_ROT_EN;
            break;

        case CSI_PRP_ENC_MEM:
        case MEM_PRP_ENC_MEM:
            ic_conf &= ~IC_CONF_PRPENC_EN;
            break;

        case MEM_ROT_ENC_MEM:
            ic_conf &= ~IC_CONF_PRPENC_ROT_EN;
            break;

        case MEM_PP_MEM:
            ic_conf &= ~IC_CONF_PP_EN;
            break;

        case MEM_ROT_PP_MEM:
            ic_conf &= ~IC_CONF_PP_ROT_EN;
            break;

        default:
            break;
    }

    ipu_ic_write(ipu, ic_conf, IC_CONF);
}

/**
 * @brief 初始化 VDI（反隔行）单元
 *
 * @details 从参数联合体的 mem_prp_vf_mem 成员取出输入宽高，写入 VDI_FSIZE；
 *          按输入像素格式决定通道模式与突发长度（UYVY/YUYV 用 422 模式、每突发
 *          32 像素，其余按 420 模式、每突发 64 像素），以按位或方式写入 VDI_C；
 *          再按通道选择突发长度字段与垂直窗口模式位（MEM_VDI_MEM 系列还会按
 *          pix_per_burst 计算 4 位突发字段）；随后按 field_fmt 指定顶场、写入运动
 *          检测级别，最后从 IC_CONF 中清除 RWS_EN（VDI 输入不经过实时写通路）。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel VDI 相关通道
 * @param[in] params 通道参数，按 mem_prp_vf_mem 成员解读
 */

void _ipu_vdi_init(struct ipu_soc *ipu, ipu_channel_t channel, ipu_channel_params_t *params)
{
    uint32_t reg;
    uint32_t pixel_fmt;
    uint32_t pix_per_burst;

    reg = ((params->mem_prp_vf_mem.in_height - 1) << 16) | (params->mem_prp_vf_mem.in_width - 1);
    ipu_vdi_write(ipu, reg, VDI_FSIZE);

    /* Full motion, only vertical filter is used
       Burst size is 4 accesses */
    if (params->mem_prp_vf_mem.in_pixel_fmt == IPU_PIX_FMT_UYVY || params->mem_prp_vf_mem.in_pixel_fmt == IPU_PIX_FMT_YUYV) {
        pixel_fmt     = VDI_C_CH_422;
        pix_per_burst = 32;
    } else {
        pixel_fmt     = VDI_C_CH_420;
        pix_per_burst = 64;
    }

    reg = ipu_vdi_read(ipu, VDI_C);
    reg |= pixel_fmt;

    switch (channel) {
        case MEM_VDI_PRP_VF_MEM:
            reg |= VDI_C_BURST_SIZE2_4;
            break;

        case MEM_VDI_PRP_VF_MEM_P:
            reg |= VDI_C_BURST_SIZE1_4 | VDI_C_VWM1_SET_1 | VDI_C_VWM1_CLR_2;
            break;

        case MEM_VDI_PRP_VF_MEM_N:
            reg |= VDI_C_BURST_SIZE3_4 | VDI_C_VWM3_SET_1 | VDI_C_VWM3_CLR_2;
            break;

        case MEM_VDI_MEM:
            reg |= (((pix_per_burst >> 2) - 1) & VDI_C_BURST_SIZE_MASK) << VDI_C_BURST_SIZE2_OFFSET;
            break;

        case MEM_VDI_MEM_P:
            reg |= (((pix_per_burst >> 2) - 1) & VDI_C_BURST_SIZE_MASK) << VDI_C_BURST_SIZE1_OFFSET;
            reg |= VDI_C_VWM1_SET_2 | VDI_C_VWM1_CLR_2;
            break;

        case MEM_VDI_MEM_N:
            reg |= (((pix_per_burst >> 2) - 1) & VDI_C_BURST_SIZE_MASK) << VDI_C_BURST_SIZE3_OFFSET;
            reg |= VDI_C_VWM3_SET_2 | VDI_C_VWM3_CLR_2;
            break;

        default:
            break;
    }

    ipu_vdi_write(ipu, reg, VDI_C);

    if (params->mem_prp_vf_mem.field_fmt == IPU_DEINTERLACE_FIELD_TOP) {
        _ipu_vdi_set_top_field_man(ipu, true);
    } else if (params->mem_prp_vf_mem.field_fmt == IPU_DEINTERLACE_FIELD_BOTTOM) {
        _ipu_vdi_set_top_field_man(ipu, false);
    }

    _ipu_vdi_set_motion(ipu, params->mem_prp_vf_mem.motion_sel);

    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~IC_CONF_RWS_EN;
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 复位 VDI 寄存器
 *
 * @details 把 VDI_FSIZE 与 VDI_C 全部写 0，清除帧尺寸、通道模式、突发长度、
 *          顶场与运动检测等全部配置。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_vdi_uninit(struct ipu_soc *ipu)
{
    ipu_vdi_write(ipu, 0, VDI_FSIZE);
    ipu_vdi_write(ipu, 0, VDI_C);
}

/**
 * @brief 配置 IC 的取景（PRP-VF）通路
 *
 * @details 先在 IC_PRP_VF_RSC 中设置垂直与水平缩放：调用者对某一方向给出了
 *          outv/outh_resize_ratio 时直接使用该值，否则调用 _calc_resize_coeffs
 *          计算缩小系数与放大系数（垂直写入 bit30 起与 bit16 起，水平写入 bit14 起
 *          与 bit0 起），任一方向计算失败都立即返回错误码且不再继续配置。
 *          随后按输入/输出色彩空间使能 CSC1（RGB 与 YCbCr/YUV 互转）；若开启图层
 *          合成则同时使能 CMB，必要时补一个 RGB 到 RGB 的透明 CSC1，并按合成层
 *          格式使能 CSC2；再根据 global_alpha_en 与 key_color_en 分别配置
 *          IC_CMBP_1 低 8 位全局 alpha 与 IC_CMBP_2 色键；最后按 src_is_csi 决定
 *          RWS_EN 的置位（源为 CSI 时清除）。所有 IC_CONF 修改集中在末尾一次写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，按 mem_prp_vf_mem 成员解读
 * @param[in] src_is_csi 输入是否直接来自 CSI
 *
 * @return 成功返回 0；缩放系数计算失败返回负错误码
 */

int _ipu_ic_init_prpvf(struct ipu_soc *ipu, ipu_channel_params_t *params, bool src_is_csi)
{
    uint32_t          reg, ic_conf;
    uint32_t          downsizeCoeff, resizeCoeff;
    ipu_color_space_t in_fmt, out_fmt;
    int               ret = 0;

    /* Setup vertical resizing */
    if (!params->mem_prp_vf_mem.outv_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_prp_vf_mem.in_height, params->mem_prp_vf_mem.out_height, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate prpvf height "
                          "scaling coefficients\n");
            return ret;
        }

        reg = (downsizeCoeff << 30) | (resizeCoeff << 16);
    } else {
        reg = (params->mem_prp_vf_mem.outv_resize_ratio) << 16;
    }

    /* Setup horizontal resizing */
    if (!params->mem_prp_vf_mem.outh_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_prp_vf_mem.in_width, params->mem_prp_vf_mem.out_width, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate prpvf width "
                          "scaling coefficients\n");
            return ret;
        }

        reg |= (downsizeCoeff << 14) | resizeCoeff;
    } else {
        reg |= params->mem_prp_vf_mem.outh_resize_ratio;
    }

    ipu_ic_write(ipu, reg, IC_PRP_VF_RSC);

    ic_conf = ipu_ic_read(ipu, IC_CONF);

    /* Setup color space conversion */
    in_fmt  = format_to_colorspace(params->mem_prp_vf_mem.in_pixel_fmt);
    out_fmt = format_to_colorspace(params->mem_prp_vf_mem.out_pixel_fmt);

    if (in_fmt == RGB) {
        if ((out_fmt == YCbCr) || (out_fmt == YUV)) {
            /* Enable RGB->YCBCR CSC1 */
            _init_csc(ipu, IC_TASK_VIEWFINDER, RGB, out_fmt, 1);
            ic_conf |= IC_CONF_PRPVF_CSC1;
        }
    }

    if ((in_fmt == YCbCr) || (in_fmt == YUV)) {
        if (out_fmt == RGB) {
            /* Enable YCBCR->RGB CSC1 */
            _init_csc(ipu, IC_TASK_VIEWFINDER, YCbCr, RGB, 1);
            ic_conf |= IC_CONF_PRPVF_CSC1;
        } else {
            /* TODO: Support YUV<->YCbCr conversion? */
        }
    }

    if (params->mem_prp_vf_mem.graphics_combine_en) {
        ic_conf |= IC_CONF_PRPVF_CMB;

        if (!(ic_conf & IC_CONF_PRPVF_CSC1)) {
            /* need transparent CSC1 conversion */
            _init_csc(ipu, IC_TASK_VIEWFINDER, RGB, RGB, 1);
            ic_conf |= IC_CONF_PRPVF_CSC1; /* Enable RGB->RGB CSC */
        }

        in_fmt  = format_to_colorspace(params->mem_prp_vf_mem.in_g_pixel_fmt);
        out_fmt = format_to_colorspace(params->mem_prp_vf_mem.out_pixel_fmt);

        if (in_fmt == RGB) {
            if ((out_fmt == YCbCr) || (out_fmt == YUV)) {
                /* Enable RGB->YCBCR CSC2 */
                _init_csc(ipu, IC_TASK_VIEWFINDER, RGB, out_fmt, 2);
                ic_conf |= IC_CONF_PRPVF_CSC2;
            }
        }

        if ((in_fmt == YCbCr) || (in_fmt == YUV)) {
            if (out_fmt == RGB) {
                /* Enable YCBCR->RGB CSC2 */
                _init_csc(ipu, IC_TASK_VIEWFINDER, YCbCr, RGB, 2);
                ic_conf |= IC_CONF_PRPVF_CSC2;
            } else {
                /* TODO: Support YUV<->YCbCr conversion? */
            }
        }

        if (params->mem_prp_vf_mem.global_alpha_en) {
            ic_conf |= IC_CONF_IC_GLB_LOC_A;
            reg = ipu_ic_read(ipu, IC_CMBP_1);
            reg &= ~(0xff);
            reg |= params->mem_prp_vf_mem.alpha;
            ipu_ic_write(ipu, reg, IC_CMBP_1);
        } else {
            ic_conf &= ~IC_CONF_IC_GLB_LOC_A;
        }

        if (params->mem_prp_vf_mem.key_color_en) {
            ic_conf |= IC_CONF_KEY_COLOR_EN;
            ipu_ic_write(ipu, params->mem_prp_vf_mem.key_color, IC_CMBP_2);
        } else {
            ic_conf &= ~IC_CONF_KEY_COLOR_EN;
        }
    } else {
        ic_conf &= ~IC_CONF_PRPVF_CMB;
    }

    if (src_is_csi) {
        ic_conf &= ~IC_CONF_RWS_EN;
    } else {
        ic_conf |= IC_CONF_RWS_EN;
    }

    ipu_ic_write(ipu, ic_conf, IC_CONF);

    return ret;
}

/**
 * @brief 关闭 IC 的取景（PRP-VF）通路
 *
 * @details 从 IC_CONF 中清除 PRPVF_EN、PRPVF_CMB、PRPVF_CSC2 与 PRPVF_CSC1，
 *          即停止取景任务并撤销图层合成与两路色彩空间转换，其他任务配置不受影响。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_prpvf(struct ipu_soc *ipu)
{
    uint32_t reg;

    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~(IC_CONF_PRPVF_EN | IC_CONF_PRPVF_CMB | IC_CONF_PRPVF_CSC2 | IC_CONF_PRPVF_CSC1);
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 取景通路旋转初始化的空实现
 *
 * @details 函数体为空：取景通路的旋转参数实际由 _ipu_ic_idma_init 依据 IDMAC 通道
 *          写入 IC_IDMAC_1，此处仅保留与上层调用约定一致的接口。两个参数均未使用。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，未使用
 */

void _ipu_ic_init_rotate_vf(struct ipu_soc *ipu, ipu_channel_params_t *params) {}

/**
 * @brief 关闭取景通路的旋转任务
 *
 * @details 从 IC_CONF 中清除 IC_CONF_PRPVF_ROT_EN，停止取景旋转通路。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_rotate_vf(struct ipu_soc *ipu)
{
    uint32_t reg;
    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~IC_CONF_PRPVF_ROT_EN;
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 配置 IC 的编码（PRP-ENC）通路
 *
 * @details 先在 IC_PRP_ENC_RSC 中设置缩放：调用者给出 outv/outh_resize_ratio 时
 *          直接使用，否则调用 _calc_resize_coeffs 计算并按位域写入，计算失败立即
 *          返回错误码。随后按输入/输出色彩空间使能 CSC1（RGB 与 YCbCr/YUV 互转），
 *          最后按 src_is_csi 置位或清除 RWS_EN，并一次写回 IC_CONF。
 *          编码通路不支持图层合成，因此不涉及 CMB 与 CSC2。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，按 mem_prp_enc_mem 成员解读
 * @param[in] src_is_csi 输入是否直接来自 CSI
 *
 * @return 成功返回 0；缩放系数计算失败返回负错误码
 */

int _ipu_ic_init_prpenc(struct ipu_soc *ipu, ipu_channel_params_t *params, bool src_is_csi)
{
    uint32_t          reg, ic_conf;
    uint32_t          downsizeCoeff, resizeCoeff;
    ipu_color_space_t in_fmt, out_fmt;
    int               ret = 0;

    /* Setup vertical resizing */
    if (!params->mem_prp_enc_mem.outv_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_prp_enc_mem.in_height, params->mem_prp_enc_mem.out_height, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate prpenc height "
                          "scaling coefficients\n");
            return ret;
        }

        reg = (downsizeCoeff << 30) | (resizeCoeff << 16);
    } else {
        reg = (params->mem_prp_enc_mem.outv_resize_ratio) << 16;
    }

    /* Setup horizontal resizing */
    if (!params->mem_prp_enc_mem.outh_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_prp_enc_mem.in_width, params->mem_prp_enc_mem.out_width, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate prpenc width "
                          "scaling coefficients\n");
            return ret;
        }

        reg |= (downsizeCoeff << 14) | resizeCoeff;
    } else {
        reg |= params->mem_prp_enc_mem.outh_resize_ratio;
    }

    ipu_ic_write(ipu, reg, IC_PRP_ENC_RSC);

    ic_conf = ipu_ic_read(ipu, IC_CONF);

    /* Setup color space conversion */
    in_fmt  = format_to_colorspace(params->mem_prp_enc_mem.in_pixel_fmt);
    out_fmt = format_to_colorspace(params->mem_prp_enc_mem.out_pixel_fmt);

    if (in_fmt == RGB) {
        if ((out_fmt == YCbCr) || (out_fmt == YUV)) {
            /* Enable RGB->YCBCR CSC1 */
            _init_csc(ipu, IC_TASK_ENCODER, RGB, out_fmt, 1);
            ic_conf |= IC_CONF_PRPENC_CSC1;
        }
    }

    if ((in_fmt == YCbCr) || (in_fmt == YUV)) {
        if (out_fmt == RGB) {
            /* Enable YCBCR->RGB CSC1 */
            _init_csc(ipu, IC_TASK_ENCODER, YCbCr, RGB, 1);
            ic_conf |= IC_CONF_PRPENC_CSC1;
        } else {
            /* TODO: Support YUV<->YCbCr conversion? */
        }
    }

    if (src_is_csi) {
        ic_conf &= ~IC_CONF_RWS_EN;
    } else {
        ic_conf |= IC_CONF_RWS_EN;
    }

    ipu_ic_write(ipu, ic_conf, IC_CONF);

    return ret;
}

/**
 * @brief 关闭 IC 的编码（PRP-ENC）通路
 *
 * @details 从 IC_CONF 中清除 PRPENC_EN 与 PRPENC_CSC1，停止编码任务及其色彩空间
 *          转换。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_prpenc(struct ipu_soc *ipu)
{
    uint32_t reg;

    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~(IC_CONF_PRPENC_EN | IC_CONF_PRPENC_CSC1);
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 编码通路旋转初始化的空实现
 *
 * @details 函数体为空：编码旋转参数由 _ipu_ic_idma_init 依据 IDMAC 通道 45 写入
 *          IC_IDMAC_1，此处仅保留统一接口。两个参数均未使用。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，未使用
 */

void _ipu_ic_init_rotate_enc(struct ipu_soc *ipu, ipu_channel_params_t *params) {}

/**
 * @brief 关闭编码通路的旋转任务
 *
 * @details 从 IC_CONF 中清除 IC_CONF_PRPENC_ROT_EN，停止编码旋转通路。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_rotate_enc(struct ipu_soc *ipu)
{
    uint32_t reg;

    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~(IC_CONF_PRPENC_ROT_EN);
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 配置 IC 的后处理（PP）通路
 *
 * @details 先在 IC_PP_RSC 中设置缩放：调用者给出 outv/outh_resize_ratio 时直接
 *          使用，否则调用 _calc_resize_coeffs 计算后写入，失败立即返回错误码。
 *          随后按输入/输出色彩空间使能 CSC1；开启图层合成时使能 CMB，必要时补
 *          RGB 到 RGB 的透明 CSC1 并按合成层格式使能 CSC2；全局 alpha 写入
 *          IC_CMBP_1 的 bit8 起 8 位（与取景通路的低 8 位区分），色键写入
 *          IC_CMBP_2，最后一次性写回 IC_CONF。与其他通路不同，本函数不修改
 *          RWS_EN。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，按 mem_pp_mem 成员解读
 *
 * @return 成功返回 0；缩放系数计算失败返回负错误码
 */

int _ipu_ic_init_pp(struct ipu_soc *ipu, ipu_channel_params_t *params)
{
    uint32_t          reg, ic_conf;
    uint32_t          downsizeCoeff, resizeCoeff;
    ipu_color_space_t in_fmt, out_fmt;
    int               ret = 0;

    /* Setup vertical resizing */
    if (!params->mem_pp_mem.outv_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_pp_mem.in_height, params->mem_pp_mem.out_height, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate pp height "
                          "scaling coefficients\n");
            return ret;
        }

        reg = (downsizeCoeff << 30) | (resizeCoeff << 16);
    } else {
        reg = (params->mem_pp_mem.outv_resize_ratio) << 16;
    }

    /* Setup horizontal resizing */
    if (!params->mem_pp_mem.outh_resize_ratio) {
        ret = _calc_resize_coeffs(ipu, params->mem_pp_mem.in_width, params->mem_pp_mem.out_width, &resizeCoeff, &downsizeCoeff);

        if (ret < 0) {
            dev_err(
                ipu->dev, "failed to calculate pp width "
                          "scaling coefficients\n");
            return ret;
        }

        reg |= (downsizeCoeff << 14) | resizeCoeff;
    } else {
        reg |= params->mem_pp_mem.outh_resize_ratio;
    }

    ipu_ic_write(ipu, reg, IC_PP_RSC);

    ic_conf = ipu_ic_read(ipu, IC_CONF);

    /* Setup color space conversion */
    in_fmt  = format_to_colorspace(params->mem_pp_mem.in_pixel_fmt);
    out_fmt = format_to_colorspace(params->mem_pp_mem.out_pixel_fmt);

    if (in_fmt == RGB) {
        if ((out_fmt == YCbCr) || (out_fmt == YUV)) {
            /* Enable RGB->YCBCR CSC1 */
            _init_csc(ipu, IC_TASK_POST_PROCESSOR, RGB, out_fmt, 1);
            ic_conf |= IC_CONF_PP_CSC1;
        }
    }

    if ((in_fmt == YCbCr) || (in_fmt == YUV)) {
        if (out_fmt == RGB) {
            /* Enable YCBCR->RGB CSC1 */
            _init_csc(ipu, IC_TASK_POST_PROCESSOR, YCbCr, RGB, 1);
            ic_conf |= IC_CONF_PP_CSC1;
        } else {
            /* TODO: Support YUV<->YCbCr conversion? */
        }
    }

    if (params->mem_pp_mem.graphics_combine_en) {
        ic_conf |= IC_CONF_PP_CMB;

        if (!(ic_conf & IC_CONF_PP_CSC1)) {
            /* need transparent CSC1 conversion */
            _init_csc(ipu, IC_TASK_POST_PROCESSOR, RGB, RGB, 1);
            ic_conf |= IC_CONF_PP_CSC1; /* Enable RGB->RGB CSC */
        }

        in_fmt  = format_to_colorspace(params->mem_pp_mem.in_g_pixel_fmt);
        out_fmt = format_to_colorspace(params->mem_pp_mem.out_pixel_fmt);

        if (in_fmt == RGB) {
            if ((out_fmt == YCbCr) || (out_fmt == YUV)) {
                /* Enable RGB->YCBCR CSC2 */
                _init_csc(ipu, IC_TASK_POST_PROCESSOR, RGB, out_fmt, 2);
                ic_conf |= IC_CONF_PP_CSC2;
            }
        }

        if ((in_fmt == YCbCr) || (in_fmt == YUV)) {
            if (out_fmt == RGB) {
                /* Enable YCBCR->RGB CSC2 */
                _init_csc(ipu, IC_TASK_POST_PROCESSOR, YCbCr, RGB, 2);
                ic_conf |= IC_CONF_PP_CSC2;
            } else {
                /* TODO: Support YUV<->YCbCr conversion? */
            }
        }

        if (params->mem_pp_mem.global_alpha_en) {
            ic_conf |= IC_CONF_IC_GLB_LOC_A;
            reg = ipu_ic_read(ipu, IC_CMBP_1);
            reg &= ~(0xff00);
            reg |= (params->mem_pp_mem.alpha << 8);
            ipu_ic_write(ipu, reg, IC_CMBP_1);
        } else {
            ic_conf &= ~IC_CONF_IC_GLB_LOC_A;
        }

        if (params->mem_pp_mem.key_color_en) {
            ic_conf |= IC_CONF_KEY_COLOR_EN;
            ipu_ic_write(ipu, params->mem_pp_mem.key_color, IC_CMBP_2);
        } else {
            ic_conf &= ~IC_CONF_KEY_COLOR_EN;
        }
    } else {
        ic_conf &= ~IC_CONF_PP_CMB;
    }

    ipu_ic_write(ipu, ic_conf, IC_CONF);

    return ret;
}

/**
 * @brief 关闭 IC 的后处理（PP）通路
 *
 * @details 从 IC_CONF 中清除 PP_EN、PP_CSC1、PP_CSC2 与 PP_CMB，停止后处理任务、
 *          两路色彩空间转换与图层合成。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_pp(struct ipu_soc *ipu)
{
    uint32_t reg;

    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~(IC_CONF_PP_EN | IC_CONF_PP_CSC1 | IC_CONF_PP_CSC2 | IC_CONF_PP_CMB);
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 后处理通路旋转初始化的空实现
 *
 * @details 函数体为空：后处理旋转参数由 _ipu_ic_idma_init 依据 IDMAC 通道 47 写入
 *          IC_IDMAC_1，此处仅保留统一接口。两个参数均未使用。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] params 通道参数，未使用
 */

void _ipu_ic_init_rotate_pp(struct ipu_soc *ipu, ipu_channel_params_t *params) {}

/**
 * @brief 关闭后处理通路的旋转任务
 *
 * @details 从 IC_CONF 中清除 IC_CONF_PP_ROT_EN，停止后处理旋转通路。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_ic_uninit_rotate_pp(struct ipu_soc *ipu)
{
    uint32_t reg;
    reg = ipu_ic_read(ipu, IC_CONF);
    reg &= ~IC_CONF_PP_ROT_EN;
    ipu_ic_write(ipu, reg, IC_CONF);
}

/**
 * @brief 按 IDMAC 通道配置 IC 的突发长度、尺寸与旋转
 *
 * @details 先校验 burst_size 只能为 8 或 16，否则返回 -EINVAL；把宽高各减一以
 *          适配寄存器编码，并把旋转枚举位反转后取 3 位作为硬件编码，其中 bit1
 *          表示需要水平翻转。随后读出 IC_IDMAC_1/2/3，按 dma_chan 分派：
 *          通道 22（PP 输出）、20（PRP-ENC 输出）、21（PRP-VF 输出）分别设置
 *          对应输出缓冲区的突发长度、水平翻转位以及 IC_IDMAC_2/3 中的场高与行宽；
 *          通道 47/45/46（各通路的旋转输入）写入旋转编码；通道 11（PP 输入）、
 *          12（PRP 输入）、14/15（合成输入）、5（VDIC 输出）只设置各自的突发长度位。
 *          未匹配的通道仅把原值原样写回。最后统一写回三个寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dma_chan IDMAC 通道号
 * @param[in] width 图像宽度（像素）
 * @param[in] height 图像高度（像素）
 * @param[in] burst_size 每突发访问次数，只允许 8 或 16
 * @param[in] rot 旋转模式
 *
 * @return 成功返回 0；burst_size 非法时返回 -EINVAL
 */

int _ipu_ic_idma_init(struct ipu_soc *ipu, int dma_chan, uint16_t width, uint16_t height, int burst_size, ipu_rotate_mode_t rot)
{
    uint32_t ic_idmac_1, ic_idmac_2, ic_idmac_3;
    uint32_t temp_rot      = bitrev8(rot) >> 5;
    bool     need_hor_flip = false;

    if ((burst_size != 8) && (burst_size != 16)) {
        dev_dbg(ipu->dev, "Illegal burst length for IC\n");
        return -EINVAL;
    }

    width--;
    height--;

    if (temp_rot & 0x2) { /* Need horizontal flip */
        need_hor_flip = true;
    }

    ic_idmac_1 = ipu_ic_read(ipu, IC_IDMAC_1);
    ic_idmac_2 = ipu_ic_read(ipu, IC_IDMAC_2);
    ic_idmac_3 = ipu_ic_read(ipu, IC_IDMAC_3);

    if (dma_chan == 22) { /* PP output - CB2 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB2_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB2_BURST_16;
        }

        if (need_hor_flip) {
            ic_idmac_1 |= IC_IDMAC_1_PP_FLIP_RS;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_PP_FLIP_RS;
        }

        ic_idmac_2 &= ~IC_IDMAC_2_PP_HEIGHT_MASK;
        ic_idmac_2 |= height << IC_IDMAC_2_PP_HEIGHT_OFFSET;

        ic_idmac_3 &= ~IC_IDMAC_3_PP_WIDTH_MASK;
        ic_idmac_3 |= width << IC_IDMAC_3_PP_WIDTH_OFFSET;
    } else if (dma_chan == 11) { /* PP Input - CB5 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB5_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB5_BURST_16;
        }
    } else if (dma_chan == 47) { /* PP Rot input */
        ic_idmac_1 &= ~IC_IDMAC_1_PP_ROT_MASK;
        ic_idmac_1 |= temp_rot << IC_IDMAC_1_PP_ROT_OFFSET;
    }

    if (dma_chan == 12) { /* PRP Input - CB6 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB6_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB6_BURST_16;
        }
    }

    if (dma_chan == 20) { /* PRP ENC output - CB0 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB0_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB0_BURST_16;
        }

        if (need_hor_flip) {
            ic_idmac_1 |= IC_IDMAC_1_PRPENC_FLIP_RS;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_PRPENC_FLIP_RS;
        }

        ic_idmac_2 &= ~IC_IDMAC_2_PRPENC_HEIGHT_MASK;
        ic_idmac_2 |= height << IC_IDMAC_2_PRPENC_HEIGHT_OFFSET;

        ic_idmac_3 &= ~IC_IDMAC_3_PRPENC_WIDTH_MASK;
        ic_idmac_3 |= width << IC_IDMAC_3_PRPENC_WIDTH_OFFSET;

    } else if (dma_chan == 45) { /* PRP ENC Rot input */
        ic_idmac_1 &= ~IC_IDMAC_1_PRPENC_ROT_MASK;
        ic_idmac_1 |= temp_rot << IC_IDMAC_1_PRPENC_ROT_OFFSET;
    }

    if (dma_chan == 21) { /* PRP VF output - CB1 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB1_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB1_BURST_16;
        }

        if (need_hor_flip) {
            ic_idmac_1 |= IC_IDMAC_1_PRPVF_FLIP_RS;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_PRPVF_FLIP_RS;
        }

        ic_idmac_2 &= ~IC_IDMAC_2_PRPVF_HEIGHT_MASK;
        ic_idmac_2 |= height << IC_IDMAC_2_PRPVF_HEIGHT_OFFSET;

        ic_idmac_3 &= ~IC_IDMAC_3_PRPVF_WIDTH_MASK;
        ic_idmac_3 |= width << IC_IDMAC_3_PRPVF_WIDTH_OFFSET;

    } else if (dma_chan == 46) { /* PRP VF Rot input */
        ic_idmac_1 &= ~IC_IDMAC_1_PRPVF_ROT_MASK;
        ic_idmac_1 |= temp_rot << IC_IDMAC_1_PRPVF_ROT_OFFSET;
    }

    if (dma_chan == 14) { /* PRP VF graphics combining input - CB3 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB3_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB3_BURST_16;
        }
    } else if (dma_chan == 15) { /* PP graphics combining input - CB4 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB4_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB4_BURST_16;
        }
    } else if (dma_chan == 5) { /* VDIC OUTPUT - CB7 */
        if (burst_size == 16) {
            ic_idmac_1 |= IC_IDMAC_1_CB7_BURST_16;
        } else {
            ic_idmac_1 &= ~IC_IDMAC_1_CB7_BURST_16;
        }
    }

    ipu_ic_write(ipu, ic_idmac_1, IC_IDMAC_1);
    ipu_ic_write(ipu, ic_idmac_2, IC_IDMAC_2);
    ipu_ic_write(ipu, ic_idmac_3, IC_IDMAC_3);
    return 0;
}

/**
 * @brief 向模板内存写入一组色彩空间转换矩阵
 *
 * @details 依据 ic_task 与 csc_index 定位模板内存（tpmem_base）中的 CSC 参数区：
 *          编码通路固定用 0x2008，取景通路 CSC1 用 0x4028、CSC2 用 0x4040，
 *          后处理通路 CSC1 用 0x6060、CSC2 用 0x6078；ic_task 非法时触发 BUG()。
 *          然后按转换方向选择系数表：YCbCr 转 RGB、RGB 转 YCbCr、RGB 转 RGB
 *          （合成用的透明矩阵），每个分量写两个 32 位字：第一个打包三个 9 位系数
 *          与 A 系数高位，第二个存放 A 系数低位以及缩放/饱和配置。其他组合只打印
 *          错误日志，不写任何寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] ic_task 目标 IC 任务（IC_TASK_VIEWFINDER、IC_TASK_ENCODER 或
 *            IC_TASK_POST_PROCESSOR）
 * @param[in] in_format 输入色彩空间
 * @param[in] out_format 输出色彩空间
 * @param[in] csc_index CSC 序号（1 或 2）
 */

static void _init_csc(struct ipu_soc *ipu, uint8_t ic_task, ipu_color_space_t in_format, ipu_color_space_t out_format, int csc_index)
{
    /*
     * Y =  0.257 * R + 0.504 * G + 0.098 * B +  16;
     * U = -0.148 * R - 0.291 * G + 0.439 * B + 128;
     * V =  0.439 * R - 0.368 * G - 0.071 * B + 128;
     */
    static const uint32_t rgb2ycbcr_coeff[4][3] = {
        {0x0042, 0x0081, 0x0019},
        {0x01DA, 0x01B6, 0x0070},
        {0x0070, 0x01A2, 0x01EE},
        {0x0040, 0x0200, 0x0200}, /* A0, A1, A2 */
    };

    /* transparent RGB->RGB matrix for combining
     */
    static const uint32_t rgb2rgb_coeff[4][3] = {
        {0x0080, 0x0000, 0x0000},
        {0x0000, 0x0080, 0x0000},
        {0x0000, 0x0000, 0x0080},
        {0x0000, 0x0000, 0x0000}, /* A0, A1, A2 */
    };

    /*     R = (1.164 * (Y - 16)) + (1.596 * (Cr - 128));
           G = (1.164 * (Y - 16)) - (0.392 * (Cb - 128)) - (0.813 * (Cr - 128));
           B = (1.164 * (Y - 16)) + (2.017 * (Cb - 128); */
    static const uint32_t ycbcr2rgb_coeff[4][3] = {
        {149,        0,   204       },
        {149,        462, 408       },
        {149,        255, 0         },
        {8192 - 446, 266, 8192 - 554}, /* A0, A1, A2 */
    };

    uint32_t  param;
    uint32_t *base = NULL;

    if (ic_task == IC_TASK_ENCODER) {
        base = (uint32_t *)ipu->tpmem_base + 0x2008 / 4;
    } else if (ic_task == IC_TASK_VIEWFINDER) {
        if (csc_index == 1) {
            base = (uint32_t *)ipu->tpmem_base + 0x4028 / 4;
        } else {
            base = (uint32_t *)ipu->tpmem_base + 0x4040 / 4;
        }
    } else if (ic_task == IC_TASK_POST_PROCESSOR) {
        if (csc_index == 1) {
            base = (uint32_t *)ipu->tpmem_base + 0x6060 / 4;
        } else {
            base = (uint32_t *)ipu->tpmem_base + 0x6078 / 4;
        }
    } else {
        BUG();
    }

    if ((in_format == YCbCr) && (out_format == RGB)) {
        /* Init CSC (YCbCr->RGB) */
        param = (ycbcr2rgb_coeff[3][0] << 27) | (ycbcr2rgb_coeff[0][0] << 18) | (ycbcr2rgb_coeff[1][1] << 9) | ycbcr2rgb_coeff[2][2];
        writel(param, base++);
        /* scale = 2, sat = 0 */
        param = (ycbcr2rgb_coeff[3][0] >> 5) | (2L << (40 - 32));
        writel(param, base++);

        param = (ycbcr2rgb_coeff[3][1] << 27) | (ycbcr2rgb_coeff[0][1] << 18) | (ycbcr2rgb_coeff[1][0] << 9) | ycbcr2rgb_coeff[2][0];
        writel(param, base++);
        param = (ycbcr2rgb_coeff[3][1] >> 5);
        writel(param, base++);

        param = (ycbcr2rgb_coeff[3][2] << 27) | (ycbcr2rgb_coeff[0][2] << 18) | (ycbcr2rgb_coeff[1][2] << 9) | ycbcr2rgb_coeff[2][1];
        writel(param, base++);
        param = (ycbcr2rgb_coeff[3][2] >> 5);
        writel(param, base++);
    } else if ((in_format == RGB) && (out_format == YCbCr)) {
        /* Init CSC (RGB->YCbCr) */
        param = (rgb2ycbcr_coeff[3][0] << 27) | (rgb2ycbcr_coeff[0][0] << 18) | (rgb2ycbcr_coeff[1][1] << 9) | rgb2ycbcr_coeff[2][2];
        writel(param, base++);
        /* scale = 1, sat = 0 */
        param = (rgb2ycbcr_coeff[3][0] >> 5) | (1UL << 8);
        writel(param, base++);

        param = (rgb2ycbcr_coeff[3][1] << 27) | (rgb2ycbcr_coeff[0][1] << 18) | (rgb2ycbcr_coeff[1][0] << 9) | rgb2ycbcr_coeff[2][0];
        writel(param, base++);
        param = (rgb2ycbcr_coeff[3][1] >> 5);
        writel(param, base++);

        param = (rgb2ycbcr_coeff[3][2] << 27) | (rgb2ycbcr_coeff[0][2] << 18) | (rgb2ycbcr_coeff[1][2] << 9) | rgb2ycbcr_coeff[2][1];
        writel(param, base++);
        param = (rgb2ycbcr_coeff[3][2] >> 5);
        writel(param, base++);
    } else if ((in_format == RGB) && (out_format == RGB)) {
        /* Init CSC */
        param = (rgb2rgb_coeff[3][0] << 27) | (rgb2rgb_coeff[0][0] << 18) | (rgb2rgb_coeff[1][1] << 9) | rgb2rgb_coeff[2][2];
        writel(param, base++);
        /* scale = 2, sat = 0 */
        param = (rgb2rgb_coeff[3][0] >> 5) | (2UL << 8);
        writel(param, base++);

        param = (rgb2rgb_coeff[3][1] << 27) | (rgb2rgb_coeff[0][1] << 18) | (rgb2rgb_coeff[1][0] << 9) | rgb2rgb_coeff[2][0];
        writel(param, base++);
        param = (rgb2rgb_coeff[3][1] >> 5);
        writel(param, base++);

        param = (rgb2rgb_coeff[3][2] << 27) | (rgb2rgb_coeff[0][2] << 18) | (rgb2rgb_coeff[1][2] << 9) | rgb2rgb_coeff[2][1];
        writel(param, base++);
        param = (rgb2rgb_coeff[3][2] >> 5);
        writel(param, base++);
    } else {
        dev_err(ipu->dev, "Unsupported color space conversion\n");
    }
}

/**
 * @brief 计算 IC 缩放所需的缩小系数与放大系数
 *
 * @details 先做边界校验：输入尺寸不得超过 4096，输出尺寸不得超过 1024，缩小比例
 *          不得超过 8:1，任一条不满足即打印错误并返回 -EINVAL。随后从 0 开始
 *          逐步把输入尺寸右移一位（每次 downsizeCoeff 加一，最多加两次），直到
 *          其结果不超过 1024 且小于输出尺寸的两倍；最后按
 *          resizeCoeff = 2^13 * (SI - 1) / (SO - 1) 计算放大系数，若结果不小于
 *          16384 则判定溢出并返回 -EINVAL。成功时两个输出参数被写入，并打印调试
 *          日志说明缩放前后的像素数与系数。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] inSize 输入方向的像素数
 * @param[in] outSize 输出方向的像素数
 * @param[out] resizeCoeff 放大系数（13 位定点，1.0 对应 8192）
 * @param[out] downsizeCoeff 缩小系数（0 至 2，表示右移位数）
 *
 * @return 成功返回 0；尺寸越界、比例超限或系数溢出时返回 -EINVAL
 *
 * @note outSize 为 1 时 (outSize - 1) 为 0，随后的 udiv32 会因除数为 0 在
 *       do_udiv32 中死循环，函数未对输出尺寸为 1 的边界做拦截。
 *       属代码现状，本批仅登记不改。
 */

static int _calc_resize_coeffs(struct ipu_soc *ipu, uint32_t inSize, uint32_t outSize, uint32_t *resizeCoeff, uint32_t *downsizeCoeff)
{
    uint32_t tempSize;
    uint32_t tempDownsize;

    if (inSize > 4096) {
        dev_err(ipu->dev, "IC input size(%d) cannot exceed 4096\n", inSize);
        return -EINVAL;
    }

    if (outSize > 1024) {
        dev_err(ipu->dev, "IC output size(%d) cannot exceed 1024\n", outSize);
        return -EINVAL;
    }

    if ((outSize << 3) < inSize) {
        dev_err(ipu->dev, "IC cannot downsize more than 8:1\n");
        return -EINVAL;
    }

    /* Compute downsizing coefficient */
    /* Output of downsizing unit cannot be more than 1024 */
    tempDownsize = 0;
    tempSize     = inSize;

    while (((tempSize > 1024) || (tempSize >= outSize * 2)) && (tempDownsize < 2)) {
        tempSize >>= 1;
        tempDownsize++;
    }

    *downsizeCoeff = tempDownsize;

    /* compute resizing coefficient using the following equation:
       resizeCoeff = M*(SI -1)/(SO - 1)
       where M = 2^13, SI - input size, SO - output size    */
    *resizeCoeff   = udiv32(8192L * (tempSize - 1), outSize - 1);

    if (*resizeCoeff >= 16384L) {
        dev_err(ipu->dev, "Overflow on IC resize coefficient.\n");
        return -EINVAL;
    }

    dev_dbg(
        ipu->dev,
        "resizing from %u -> %u pixels, "
        "downsize=%u, resize=%u.%lu (reg=%u)\n",
        inSize, outSize, *downsizeCoeff, (*resizeCoeff >= 8192L) ? 1 : 0, ((*resizeCoeff & 0x1FFF) * 10000L) / 8192L, *resizeCoeff);

    return 0;
}

/**
 * @brief 翻转 VDI 手动指定的顶场
 *
 * @details 读出 VDI_C，若 VDI_C_TOP_FIELD_MAN_1 已置位则清除，否则置位，然后写回，
 *          用于在逐帧处理时交替顶场。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_vdi_toggle_top_field_man(struct ipu_soc *ipu)
{
    uint32_t reg;
    uint32_t mask_reg;

    reg      = ipu_vdi_read(ipu, VDI_C);
    mask_reg = reg & VDI_C_TOP_FIELD_MAN_1;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (mask_reg == VDI_C_TOP_FIELD_MAN_1) {
        reg &= ~VDI_C_TOP_FIELD_MAN_1;
    } else {
        reg |= VDI_C_TOP_FIELD_MAN_1;
    }

    ipu_vdi_write(ipu, reg, VDI_C);
}
