/**
 * @file drivers/gpu/ipu-v3/ipu_common.c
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
 * @file ipu_common.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPUv3 驱动公共层：探测与时钟、通道/缓冲区管理、中断与帧同步
 *
 * @ingroup IPU
 */

#include <asm/sizes.h>
#include <drv/frame_buffer.h> /* For FB_CLASS_IPRIORITY */
#include <drv/reset.h>
#include <libs/stack_trace.h>
#include <linux/clk-provider.h>
#include <linux/mod_devicetable.h>
#include <linux/types.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>

#include "ipu_param_mem.h"
#include "ipu_regs.h"

#define MODULE_NAME                   ipu_v3
#define MODULE_AUTHOR                 "Jimmy Durand Wesolowski"
#define MODULE_LICENSE                "GPL"
#define MODULE_DESC                   "MXC IPU driver common API"
#define MODULE_IPRIORITY              FB_CLASS_IPRIORITY
#define MODULE_INIT                   ipu_gen_init
#define MODULE_EXIT                   ipu_gen_uninit

#define devm_ioremap(dev, addr, size) (void *)vmm_host_iomap(addr, size)

static struct ipu_soc ipu_array[MXC_IPU_MAX_NUM];
int                   g_ipu_hw_rev;

#if 0
/* Static functions */
static vmm_irq_return_t ipu_sync_irq_handler(int irq, void *desc);
static vmm_irq_return_t ipu_err_irq_handler(int irq, void *desc);
#endif /* 0 */

/**
 * @brief 从逻辑通道编码中取出指定缓冲类型对应的 IDMAC 通道号
 *
 * @details 逻辑通道号按缓冲类型分段，每段 6 位：把通道号右移
 *          6 乘以缓冲类型的位数后屏蔽低 6 位即得物理 DMA 通道号。
 *
 * @param[in] ch 逻辑通道编码
 * @param[in] type 缓冲类型（输入、输出、图形输入、alpha 输入等）
 *
 * @return 6 位 IDMAC 通道号，无对应通道时为 NO_DMA
 */

static inline uint32_t channel_2_dma(ipu_channel_t ch, ipu_buffer_t type)
{
    return ((uint32_t)ch >> (6 * type)) & 0x3F;
};

/**
 * @brief 判断 DMA 通道是否为 IC 处理通道
 *
 * @details IC 通道号为 11 到 22，其中 17、18 保留不用。
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 是 IC 通道返回 1，否则返回 0
 */

static inline int _ipu_is_ic_chan(uint32_t dma_chan)
{
    return (((dma_chan >= 11) && (dma_chan <= 22) && (dma_chan != 17) && (dma_chan != 18)));
}

/**
 * @brief 判断 DMA 通道是否为 VDI 输出通道
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 5（VDI 输出）返回 1，否则返回 0
 */

static inline int _ipu_is_vdi_out_chan(uint32_t dma_chan)
{
    return (dma_chan == 5);
}

/**
 * @brief 判断 DMA 通道是否为 IC 图形（叠加）输入通道
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 14 或 15 返回 1，否则返回 0
 */

static inline int _ipu_is_ic_graphic_chan(uint32_t dma_chan)
{
    return (dma_chan == 14 || dma_chan == 15);
}

/**
 * @brief 判断 DMA 通道是否为 DP 图形窗口通道
 *
 * @details DP 的背景层与前景层都可以作为图形窗口，分别对应通道 23 与 27。
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 23 或 27 返回 1，否则返回 0
 */
static inline int _ipu_is_dp_graphic_chan(uint32_t dma_chan)
{
    return (dma_chan == 23 || dma_chan == 27);
}

/**
 * @brief 判断 DMA 通道是否为 IC 旋转（IRT）通道
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 45 到 50 返回 1，否则返回 0
 */

static inline int _ipu_is_irt_chan(uint32_t dma_chan)
{
    return ((dma_chan >= 45) && (dma_chan <= 50));
}

/**
 * @brief 判断 DMA 通道是否由 DMFC 服务
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 23 到 29 返回 1，否则返回 0
 */

static inline int _ipu_is_dmfc_chan(uint32_t dma_chan)
{
    return ((dma_chan >= 23) && (dma_chan <= 29));
}

/**
 * @brief 判断 DMA 通道是否由 SMFC 服务（CSI 到内存通路）
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 通道 0 到 3 返回 1，否则返回 0
 */

static inline int _ipu_is_smfc_chan(uint32_t dma_chan)
{
    return ((dma_chan >= 0) && (dma_chan <= 3));
}

/**
 * @brief 判断 DMA 通道是否支持三缓冲模式
 *
 * @details 只有通道 8、9、10、13、21、23、27、28 支持，且要求 IPU 硬件版本
 *          不低于 IPU_V3DEX（读取全局变量 g_ipu_hw_rev）。
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 支持三缓冲返回 1，否则返回 0
 */

static inline int _ipu_is_trb_chan(uint32_t dma_chan)
{
    return (
        ((dma_chan == 8) || (dma_chan == 9) || (dma_chan == 10) || (dma_chan == 13) || (dma_chan == 21) || (dma_chan == 23) || (dma_chan == 27) ||
         (dma_chan == 28)) &&
        (g_ipu_hw_rev >= IPU_V3DEX));
}

/**
 * @brief 判断 DMA 通道是否为主显示通道
 *
 * @details 主显示通道为 23、24、28、41；通道 27 依赖通道 23，属于非主显示。
 *
 * @param[in] dma_chan IDMAC 通道号
 *
 * @return 是主显示通道返回 1，否则返回 0
 */
static inline int _ipu_is_primary_disp_chan(uint32_t dma_chan)
{
    return ((dma_chan == 23) || (dma_chan == 24) || (dma_chan == 28) || (dma_chan == 41));
}

/**
 * @brief 判断中断号属于同步（帧结束）中断还是错误中断
 *
 * @details 中断状态寄存器每组 32 个中断，寄存器序号为 irq/32 + 1。
 *          序号 1 到 4、7、8、11 到 15 为同步中断寄存器；5、6、9、10
 *          为错误中断寄存器。
 *
 * @param[in] irq IPU 内部中断号
 *
 * @return 同步中断返回 1，错误中断返回 0
 */

static inline int _ipu_is_sync_irq(uint32_t irq)
{
    /* sync interrupt register number */
    int reg_num = irq / 32 + 1;

    return (
        (reg_num == 1) || (reg_num == 2) || (reg_num == 3) || (reg_num == 4) || (reg_num == 7) || (reg_num == 8) || (reg_num == 11) ||
        (reg_num == 12) || (reg_num == 13) || (reg_num == 14) || (reg_num == 15));
}

#define idma_is_valid(ch)          (ch != NO_DMA)
#define idma_mask(ch)              (idma_is_valid(ch) ? (1UL << (ch & 0x1F)) : 0)
#define idma_is_set(ipu, reg, dma) (ipu_idmac_read(ipu, reg(dma)) & idma_mask(dma))
#define tri_cur_buf_mask(ch)       (idma_mask(ch * 2) * 3)
#define tri_cur_buf_shift(ch)      (ffs(idma_mask(ch * 2)) - 1)

static const char *const pixel_clock_0[]           = {"ipu1_pclock_0", "ipu2_pclock_0"};
static const char *const pixel_clock_1[]           = {"ipu1_pclock_1", "ipu2_pclock_1"};
static const char *const pixel_clock_0_sel[]       = {"ipu1_pclk0_sel", "ipu2_pclk0_sel"};
static const char *const pixel_clock_1_sel[]       = {"ipu1_pclk1_sel", "ipu2_pclk1_sel"};
static const char *const pixel_clock_0_div[]       = {"ipu1_pclk0_div", "ipu2_pclk0_div"};
static const char *const pixel_clock_1_div[]       = {"ipu1_pclk1_div", "ipu2_pclk1_div"};
static const char *const ipu_pixel_clock_sel[2][3] = {
    {"ipu1", "ipu1_di0", "ipu1_di1"},
    {"ipu2", "ipu2_di0", "ipu2_di1"}
};

/**
 * @brief 建立并启用 IPU 的 DI 像素时钟树
 *
 * @details 依次注册 DI0/DI1 的像素时钟选择器（mux）、分频器（div）与门控
 *          （gate），把两个选择器的父时钟设为 IPU 总线时钟，再取得
 *          di0/di1 与 di0_sel/di1_sel 四个时钟句柄。寄存器名按 pdata->id
 *          在 ipu1/ipu2 前缀之间选择。任一步失败都打印错误并返回相应错误码。
 *
 * @param[in] ipu IPU 实例，注册得到的时钟句柄写入其中
 * @param[in] pdata 平台数据，id 决定时钟命名前缀
 *
 * @return 成功返回 0，否则返回负错误码
 *
 * @note 中途失败时已注册的时钟不会回滚。属代码现状，本批仅登记不改。
 */

static int ipu_clock_setup_enable(struct ipu_soc *ipu, struct ipu_pltfm_data *pdata)
{
    struct clk *clk;
    int         ret;

    dev_dbg(ipu->dev, "ipu_clock = %lu\n", clock_get_rate(ipu->ipu_clock));

    clk = clock_register_mux_pix_clock(
        ipu->dev, pixel_clock_0_sel[pdata->id], (const char **)ipu_pixel_clock_sel[pdata->id], ARRAY_SIZE(ipu_pixel_clock_sel[pdata->id]), 0,
        pdata->id, 0, 0);

    if (VMM_IS_ERR_OR_NULL(clk)) {
        dev_err(ipu->dev, "clock_register mux di0 failed");
        return VMM_PTR_ERR(clk);
    }

    ipu->pixel_clock_sel[0] = clk;
    clk                     = clock_register_mux_pix_clock(
        ipu->dev, pixel_clock_1_sel[pdata->id], (const char **)ipu_pixel_clock_sel[pdata->id], ARRAY_SIZE(ipu_pixel_clock_sel[pdata->id]), 0,
        pdata->id, 1, 0);

    if (VMM_IS_ERR_OR_NULL(clk)) {
        dev_err(ipu->dev, "clock_register mux di1 failed");
        return VMM_PTR_ERR(clk);
    }

    ipu->pixel_clock_sel[1] = clk;

    clk                     = clock_register_div_pix_clock(ipu->dev, pixel_clock_0_div[pdata->id], pixel_clock_0_sel[pdata->id], 0, pdata->id, 0, 0);

    if (VMM_IS_ERR_OR_NULL(clk)) {
        dev_err(ipu->dev, "clk register di0 div failed");
        return VMM_PTR_ERR(clk);
    }

    clk = clock_register_div_pix_clock(ipu->dev, pixel_clock_1_div[pdata->id], pixel_clock_1_sel[pdata->id], CLK_SET_RATE_PARENT, pdata->id, 1, 0);

    if (VMM_IS_ERR_OR_NULL(clk)) {
        dev_err(ipu->dev, "clk register di1 div failed");
        return VMM_PTR_ERR(clk);
    }

    ipu->pixel_clock[0] =
        clock_register_gate_pix_clock(ipu->dev, pixel_clock_0[pdata->id], pixel_clock_0_div[pdata->id], CLK_SET_RATE_PARENT, pdata->id, 0, 0);

    if (VMM_IS_ERR_OR_NULL(ipu->pixel_clock[0])) {
        dev_err(ipu->dev, "clk register di0 gate failed");
        return VMM_PTR_ERR(ipu->pixel_clock[0]);
    }

    ipu->pixel_clock[1] =
        clock_register_gate_pix_clock(ipu->dev, pixel_clock_1[pdata->id], pixel_clock_1_div[pdata->id], CLK_SET_RATE_PARENT, pdata->id, 1, 0);

    if (VMM_IS_ERR_OR_NULL(ipu->pixel_clock[1])) {
        dev_err(ipu->dev, "clk register di1 gate failed");
        return VMM_PTR_ERR(ipu->pixel_clock[1]);
    }

    ret = clock_set_parent(ipu->pixel_clock_sel[0], ipu->ipu_clock);

    if (ret) {
        dev_err(ipu->dev, "clk set parent failed");
        return ret;
    }

    ret = clock_set_parent(ipu->pixel_clock_sel[1], ipu->ipu_clock);

    if (ret) {
        dev_err(ipu->dev, "clk set parent failed");
        return ret;
    }

    ipu->di_clock[0] = devm_clock_get(ipu->dev, "di0");

    if (VMM_IS_ERR_OR_NULL(ipu->di_clock[0])) {
        dev_err(ipu->dev, "clock_get di0 failed");
        return VMM_PTR_ERR(ipu->di_clock[0]);
    }

    ipu->di_clock[1] = devm_clock_get(ipu->dev, "di1");

    if (VMM_IS_ERR_OR_NULL(ipu->di_clock[1])) {
        dev_err(ipu->dev, "clock_get di1 failed");
        return VMM_PTR_ERR(ipu->di_clock[1]);
    }

    ipu->di_clock_sel[0] = devm_clock_get(ipu->dev, "di0_sel");

    if (VMM_IS_ERR_OR_NULL(ipu->di_clock_sel[0])) {
        dev_err(ipu->dev, "clock_get di0_sel failed");
        return VMM_PTR_ERR(ipu->di_clock_sel[0]);
    }

    ipu->di_clock_sel[1] = devm_clock_get(ipu->dev, "di1_sel");

    if (VMM_IS_ERR_OR_NULL(ipu->di_clock_sel[1])) {
        dev_err(ipu->dev, "clock_get di1_sel failed");
        return VMM_PTR_ERR(ipu->di_clock_sel[1]);
    }

    return 0;
}

/**
 * @brief 触发 IPU 内存接口软复位并等待完成
 *
 * @details 向 IPU_MEM_RST 写入 0x807FFFFF（置位复位并保留相关配置位），
 *          随后轮询 bit31 直到硬件清零，每次间隔 1 毫秒，最多 1000 次；
 *          超时返回 VMM_ERR_TIME。
 *
 * @param[in] ipu IPU 实例
 *
 * @return 复位完成返回 0，超时返回 VMM_ERR_TIME
 */

static int ipu_mem_reset(struct ipu_soc *ipu)
{
    int timeout = 1000;

    ipu_cm_write(ipu, 0x807FFFFF, IPU_MEM_RST);

    while (ipu_cm_read(ipu, IPU_MEM_RST) & 0x80000000) {
        if (!timeout--) {
            return VMM_ERR_TIME;
        }

        vmm_msleep(1);
    }

    return 0;
}

/**
 * @brief 按编号取得在线的 IPU 实例
 *
 * @details 编号越界或对应实例尚未上线时返回错误指针，调用者需用
 *          IS_ERR()/VMM_IS_ERR() 判断。
 *
 * @param[in] id IPU 编号
 *
 * @return 成功返回实例指针，否则返回携带 VMM_ERR_NODEV 的错误指针
 */

struct ipu_soc *ipu_get_soc(int id)
{
    if (id >= MXC_IPU_MAX_NUM) {
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    } else if (!ipu_array[id].online) {
        return VMM_ERR_RR_PTR(VMM_ERR_NODEV);
    } else {
        return &(ipu_array[id]);
    }
}

VMM_ERR_XPORT_SYMBOL_GPL(ipu_get_soc);

/**
 * @brief 增加 IPU 总线时钟引用并使其保持开启
 *
 * @details 调用 clock_enable() 打开 IPU 总线时钟；由于该时钟在探测阶段已
 *          预先 enable，此处失败被视为不可恢复错误，直接 BUG()。
 *
 * @param[in] ipu IPU 实例
 */

void _ipu_get(struct ipu_soc *ipu)
{
    int ret;

    ret = clock_enable(ipu->ipu_clock);

    if (ret < 0) {
        BUG();
    }
}

/**
 * @brief 释放一次 IPU 总线时钟引用
 *
 * @details 与 _ipu_get() 配对，调用 clock_disable()。由于时钟在探测阶段
 *          已预先 enable，计数归零时只是回落到该基础引用，不会真正断电。
 *
 * @param[in] ipu IPU 实例
 */

void _ipu_put(struct ipu_soc *ipu)
{
    clock_disable(ipu->ipu_clock);
}

/**
 * @brief 关闭 HSP 使用的 IPU 时钟
 *
 * @details 实际就是 _ipu_put()，用于 HSP 协处理器一侧释放对 IPU 时钟的引用。
 *
 * @param[in] ipu IPU 实例
 */

void ipu_disable_hsp_clock(struct ipu_soc *ipu)
{
    _ipu_put(ipu);
}

VMM_ERR_XPORT_SYMBOL(ipu_disable_hsp_clock);

static struct platform_device_id imx_ipu_type[] = {
    {
     .name        = "ipu-imx6q",
     .driver_data = IPU_V3H,
     },
    {
     /* sentinel */
    }
};
MODULE_DEVICE_TABLE(platform, imx_ipu_type);

static const struct vmm_device_tree_nodeid imx_ipuv3_device_tree_ids[] = {
    {
     .compatible = "fsl,imx6q-ipu",
     .data       = &imx_ipu_type[IMX6Q_IPU],
     },
    {/* sentinel */                            }
};
MODULE_DEVICE_TABLE(of, imx_ipuv3_device_tree_ids);

/**
 * @brief IPU 设备探测与初始化
 *
 * @details 由设备驱动框架在匹配到 fsl,imx6q-ipu 时调用：
 *          - 分配平台数据，读取设备树属性 bypass_reset，并分配实例编号；
 *          - 按设备类型（IPUv3H/V3M/其它）修正寄存器基址，映射 CM、IC、
 *            IDMAC、DP、DC、DMFC、DI0/1、SMFC、CSI0/1、CPMEM、TPMEM、
 *            DC 模板、VDI 与显示区寄存器，任一映射失败返回 VMM_ERR_NOMEM；
 *          - 解析同步与错误两个中断号；
 *          - 取得并使能总线时钟，标记实例上线并记录到设备私有数据；
 *          - 未指定 bypass_reset 时复位设备、复位 IPU 内存、初始化显示通路
 *            并把 MCU 访问窗口一分为二；
 *          - 建立 DI 像素时钟树，设置同步通道与 CSI 通道为高优先级，
 *            并使能四组错误中断；
 *          - 最后注册设备接口。
 *          时钟树建立失败时会把实例重新标记为离线。
 *
 * @param[in] dev 设备框架传入的设备
 *
 * @return 成功返回 0，否则返回负错误码
 */
static int ipu_probe(vmm_device_t *dev)
{
    struct ipu_soc                      *ipu          = NULL;
    virtual_addr_t                       ipu_base     = 0;
    struct ipu_pltfm_data               *pltfm_data   = NULL;
    const struct platform_device_id     *pdid         = NULL;
    int                                  ret          = 0;
    uint32_t                             bypass_reset = 0;
    static uint32_t                      id           = 0;
    const struct vmm_device_tree_nodeid *nodeid;

    nodeid = vmm_platform_match_nodeid(dev);

    if (!nodeid) {
        return VMM_ERR_NODEV;
    }

    dev_dbg(dev, "<%s>\n", __func__);

    pltfm_data = vmm_devm_zalloc(dev, sizeof(struct ipu_pltfm_data));

    if (!pltfm_data) {
        return VMM_ERR_NOMEM;
    }

    ret = vmm_device_tree_read_u32(dev->of_node, "bypass_reset", &bypass_reset);

    if (ret < 0) {
        dev_dbg(dev, "can not get bypass_reset\n");
        return ret;
    }

    pltfm_data->bypass_reset = (bool)bypass_reset;

    /* Aliases are not yet implemented, use a dirty static int */
    if (id >= MXC_IPU_MAX_NUM) {
        dev_err(dev, "id overflow (%" PRIu32 ")\n", id);
        return VMM_ERR_OVERFLOW;
    }

    pltfm_data->id = id;
    ++id;

    pdid                = nodeid->data;
    pltfm_data->devtype = pdid->driver_data;
    g_ipu_hw_rev        = pltfm_data->devtype;

    ipu                 = &ipu_array[pltfm_data->id];
    memset(ipu, 0, sizeof(struct ipu_soc));
    ipu->dev   = dev;
    ipu->pdata = pltfm_data;
    dev_dbg(ipu->dev, "IPU rev:%d\n", g_ipu_hw_rev);
    spin_lock_init(&ipu->int_reg_spin_lock);
    spin_lock_init(&ipu->rdy_reg_spin_lock);
    mutex_init(&ipu->mutex_lock);

    ipu->irq_sync = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!ipu->irq_sync) {
        dev_err(ipu->dev, "request SYNC interrupt failed\n");
        return VMM_ERR_NODEV;
    }

    ipu->irq_err = vmm_device_tree_irq_parse_map(dev->of_node, 1);

    if (!ipu->irq_err) {
        dev_err(ipu->dev, "request ERR interrupt failed\n");
        return VMM_ERR_NODEV;
    }

    ret = vmm_device_tree_regaddr(dev->of_node, &ipu_base, 0);

    if (ret) {
        dev_err(dev, "can't get device resources\n");
        return ret;
    }

    /* base fixup */
    if (g_ipu_hw_rev == IPU_V3H) {        /* IPUv3H */
        ipu_base += IPUV3H_REG_BASE;
    } else if (g_ipu_hw_rev == IPU_V3M) { /* IPUv3M */
        ipu_base += IPUV3M_REG_BASE;
    } else {                              /* IPUv3D, v3E, v3EX */
        ipu_base += IPUV3DEX_REG_BASE;
    }

    ipu->cm_reg       = devm_ioremap(dev, ipu_base + IPU_CM_REG_BASE, VMM_PAGE_SIZE);
    ipu->ic_reg       = devm_ioremap(dev, ipu_base + IPU_IC_REG_BASE, VMM_PAGE_SIZE);
    ipu->idmac_reg    = devm_ioremap(dev, ipu_base + IPU_IDMAC_REG_BASE, VMM_PAGE_SIZE);
    /* DP Registers are accessed thru the SRM */
    ipu->dp_reg       = devm_ioremap(dev, ipu_base + IPU_SRM_REG_BASE, VMM_PAGE_SIZE);
    ipu->dc_reg       = devm_ioremap(dev, ipu_base + IPU_DC_REG_BASE, VMM_PAGE_SIZE);
    ipu->dmfc_reg     = devm_ioremap(dev, ipu_base + IPU_DMFC_REG_BASE, VMM_PAGE_SIZE);
    ipu->di_reg[0]    = devm_ioremap(dev, ipu_base + IPU_DI0_REG_BASE, VMM_PAGE_SIZE);
    ipu->di_reg[1]    = devm_ioremap(dev, ipu_base + IPU_DI1_REG_BASE, VMM_PAGE_SIZE);
    ipu->smfc_reg     = devm_ioremap(dev, ipu_base + IPU_SMFC_REG_BASE, VMM_PAGE_SIZE);
    ipu->csi_reg[0]   = devm_ioremap(dev, ipu_base + IPU_CSI0_REG_BASE, VMM_PAGE_SIZE);
    ipu->csi_reg[1]   = devm_ioremap(dev, ipu_base + IPU_CSI1_REG_BASE, VMM_PAGE_SIZE);
    ipu->cpmem_base   = devm_ioremap(dev, ipu_base + IPU_CPMEM_REG_BASE, SZ_128K);
    ipu->tpmem_base   = devm_ioremap(dev, ipu_base + IPU_TPM_REG_BASE, SZ_64K);
    ipu->dc_tmpl_reg  = devm_ioremap(dev, ipu_base + IPU_DC_TMPL_REG_BASE, SZ_128K);
    ipu->vdi_reg      = devm_ioremap(dev, ipu_base + IPU_VDI_REG_BASE, VMM_PAGE_SIZE);
    ipu->disp_base[1] = devm_ioremap(dev, ipu_base + IPU_DISP1_BASE, SZ_4K);

    if (!ipu->cm_reg || !ipu->ic_reg || !ipu->idmac_reg || !ipu->dp_reg || !ipu->dc_reg || !ipu->dmfc_reg || !ipu->di_reg[0] || !ipu->di_reg[1] ||
        !ipu->smfc_reg || !ipu->csi_reg[0] || !ipu->csi_reg[1] || !ipu->cpmem_base || !ipu->tpmem_base || !ipu->dc_tmpl_reg || !ipu->disp_base[1] ||
        !ipu->vdi_reg) {
        return VMM_ERR_NOMEM;
    }

    dev_dbg(ipu->dev, "IPU CM Regs = %p\n", ipu->cm_reg);
    dev_dbg(ipu->dev, "IPU IC Regs = %p\n", ipu->ic_reg);
    dev_dbg(ipu->dev, "IPU IDMAC Regs = %p\n", ipu->idmac_reg);
    dev_dbg(ipu->dev, "IPU DP Regs = %p\n", ipu->dp_reg);
    dev_dbg(ipu->dev, "IPU DC Regs = %p\n", ipu->dc_reg);
    dev_dbg(ipu->dev, "IPU DMFC Regs = %p\n", ipu->dmfc_reg);
    dev_dbg(ipu->dev, "IPU DI0 Regs = %p\n", ipu->di_reg[0]);
    dev_dbg(ipu->dev, "IPU DI1 Regs = %p\n", ipu->di_reg[1]);
    dev_dbg(ipu->dev, "IPU SMFC Regs = %p\n", ipu->smfc_reg);
    dev_dbg(ipu->dev, "IPU CSI0 Regs = %p\n", ipu->csi_reg[0]);
    dev_dbg(ipu->dev, "IPU CSI1 Regs = %p\n", ipu->csi_reg[1]);
    dev_dbg(ipu->dev, "IPU CPMem = %p\n", ipu->cpmem_base);
    dev_dbg(ipu->dev, "IPU TPMem = %p\n", ipu->tpmem_base);
    dev_dbg(ipu->dev, "IPU DC Template Mem = %p\n", ipu->dc_tmpl_reg);
    dev_dbg(ipu->dev, "IPU Display Region 1 Mem = %p\n", ipu->disp_base[1]);
    dev_dbg(ipu->dev, "IPU VDI Regs = %p\n", ipu->vdi_reg);

    ipu->ipu_clock = devm_clock_get(ipu->dev, "bus");

    if (VMM_IS_ERR_OR_NULL(ipu->ipu_clock)) {
        dev_err(ipu->dev, "clock_get ipu failed");
        return VMM_PTR_ERR(ipu->ipu_clock);
    }

    /* ipu_clock is always prepared */
    ret = clock_prepare_enable(ipu->ipu_clock);

    if (ret < 0) {
        dev_err(ipu->dev, "ipu clk enable failed\n");
        return ret;
    }

    ipu->online = true;

    vmm_device_driver_set_data(dev, ipu);

    if (!pltfm_data->bypass_reset) {
        ret = device_reset(dev);

        if (ret) {
            dev_err(dev, "failed to reset: %d\n", ret);
            return ret;
        }

        ipu_mem_reset(ipu);

        ipu_disp_init(ipu);

        /* Set MCU_T to divide MCU access window into 2 */
        ipu_cm_write(ipu, 0x00400000L | (IPU_MCU_T_DEFAULT << 18), IPU_DISP_GEN);
    }

    /* setup ipu clk tree after ipu reset  */
    ret = ipu_clock_setup_enable(ipu, pltfm_data);

    if (ret < 0) {
        dev_err(ipu->dev, "ipu clk setup failed\n");
        ipu->online = false;
        return ret;
    }

    /* Set sync refresh channels and CSI->mem channel as high priority */
    ipu_idmac_write(ipu, 0x18800001L, IDMAC_CHA_PRI(0));

    /* Enable error interrupts by default */
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(5));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(6));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(9));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(10));

#if 0

    if (!pltfm_data->bypass_reset)
        clock_disable(ipu->ipu_clock);

#endif /* 0 */

    register_ipu_device(ipu, ipu->pdata->id);

#if 0
    pm_runtime_enable(dev);
#endif /* 0 */

    return ret;
}

/**
 * @brief IPU 设备移除
 *
 * @details 注销设备接口并释放探测阶段取得的 IPU 总线时钟引用。
 *
 * @param[in] dev 设备框架传入的设备
 *
 * @return 恒为 0
 */

int ipu_remove(vmm_device_t *dev)
{
    struct ipu_soc *ipu = vmm_device_driver_get_data(dev);

    unregister_ipu_device(ipu, ipu->pdata->id);

    clock_put(ipu->ipu_clock);

    return 0;
}

/**
 * @brief 打印 IPU 关键寄存器快照用于调试
 *
 * @details 通过 dev_dbg 依次输出 IPU_CONF、IDMAC 配置/通道使能/优先级/条带
 *          使能、双缓冲与三缓冲选择、DMFC 各通道配置、各处理与显示流选择、
 *          VDI 尺寸与配置以及 IC_CONF。三缓冲模式选择寄存器仅在 IPU 版本
 *          不低于 IPU_V3DEX 时输出。该函数也用于关通道超时时的现场取证。
 *
 * @param[in] ipu IPU 实例
 */

void ipu_dump_registers(struct ipu_soc *ipu)
{
    dev_dbg(ipu->dev, "IPU_CONF = \t0x%08X\n", ipu_cm_read(ipu, IPU_CONF));
    dev_dbg(ipu->dev, "IDMAC_CONF = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_CONF));
    dev_dbg(ipu->dev, "IDMAC_CHA_EN1 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_CHA_EN(0)));
    dev_dbg(ipu->dev, "IDMAC_CHA_EN2 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_CHA_EN(32)));
    dev_dbg(ipu->dev, "IDMAC_CHA_PRI1 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_CHA_PRI(0)));
    dev_dbg(ipu->dev, "IDMAC_CHA_PRI2 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_CHA_PRI(32)));
    dev_dbg(ipu->dev, "IDMAC_BAND_EN1 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_BAND_EN(0)));
    dev_dbg(ipu->dev, "IDMAC_BAND_EN2 = \t0x%08X\n", ipu_idmac_read(ipu, IDMAC_BAND_EN(32)));
    dev_dbg(ipu->dev, "IPU_CHA_DB_MODE_SEL0 = \t0x%08X\n", ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(0)));
    dev_dbg(ipu->dev, "IPU_CHA_DB_MODE_SEL1 = \t0x%08X\n", ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(32)));

    if (g_ipu_hw_rev >= IPU_V3DEX) {
        dev_dbg(ipu->dev, "IPU_CHA_TRB_MODE_SEL0 = \t0x%08X\n", ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(0)));
        dev_dbg(ipu->dev, "IPU_CHA_TRB_MODE_SEL1 = \t0x%08X\n", ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(32)));
    }

    dev_dbg(ipu->dev, "DMFC_WR_CHAN = \t0x%08X\n", ipu_dmfc_read(ipu, DMFC_WR_CHAN));
    dev_dbg(ipu->dev, "DMFC_WR_CHAN_DEF = \t0x%08X\n", ipu_dmfc_read(ipu, DMFC_WR_CHAN_DEF));
    dev_dbg(ipu->dev, "DMFC_DP_CHAN = \t0x%08X\n", ipu_dmfc_read(ipu, DMFC_DP_CHAN));
    dev_dbg(ipu->dev, "DMFC_DP_CHAN_DEF = \t0x%08X\n", ipu_dmfc_read(ipu, DMFC_DP_CHAN_DEF));
    dev_dbg(ipu->dev, "DMFC_IC_CTRL = \t0x%08X\n", ipu_dmfc_read(ipu, DMFC_IC_CTRL));
    dev_dbg(ipu->dev, "IPU_FS_PROC_FLOW1 = \t0x%08X\n", ipu_cm_read(ipu, IPU_FS_PROC_FLOW1));
    dev_dbg(ipu->dev, "IPU_FS_PROC_FLOW2 = \t0x%08X\n", ipu_cm_read(ipu, IPU_FS_PROC_FLOW2));
    dev_dbg(ipu->dev, "IPU_FS_PROC_FLOW3 = \t0x%08X\n", ipu_cm_read(ipu, IPU_FS_PROC_FLOW3));
    dev_dbg(ipu->dev, "IPU_FS_DISP_FLOW1 = \t0x%08X\n", ipu_cm_read(ipu, IPU_FS_DISP_FLOW1));
    dev_dbg(ipu->dev, "IPU_VDIC_VDI_FSIZE = \t0x%08X\n", ipu_vdi_read(ipu, VDI_FSIZE));
    dev_dbg(ipu->dev, "IPU_VDIC_VDI_C = \t0x%08X\n", ipu_vdi_read(ipu, VDI_C));
    dev_dbg(ipu->dev, "IPU_IC_CONF = \t0x%08X\n", ipu_ic_read(ipu, IC_CONF));
}

/**
 * @brief 初始化一个逻辑 IPU 通道
 *
 * @details 先取用总线时钟并加锁，重新使能四组错误中断；若通道已初始化则仅
 *          告警。之后按通道类型完成硬件配置：
 *          - CSI_MEM0..3：校验 CSI 编号，记录隔行属性，增加 SMFC 计数，
 *            按 MIPI 使能情况配置数据源、SMFC 与 MIPI 数据标识，再初始化 CSI；
 *          - CSI_PRP_ENC_MEM / CSI_PRP_VF_MEM：校验 CSI 编号与 IC 直通通道
 *            冲突，设置 IC 输入源、清除对应的“跳过缓冲区”位，初始化 CSI 与
 *            IC 的编码/预览通路；
 *          - MEM_PRP_VF_MEM / MEM_PP_MEM：图形合成时校验叠加格式的 alpha
 *            位置，需要独立 alpha 通道时置第三通道标记，置第二通道标记，
 *            并初始化 IC 预览或后处理；
 *          - MEM_VDI_PRP_VF_MEM / MEM_VDI_MEM：校验与 IC 直通通道冲突，
 *            设置 VDI 源，初始化 IC 与 VDI；P/N 场通道只做 VDI 初始化；
 *          - 各旋转通道、MEM_PRP_ENC_MEM：初始化对应的 IC 旋转/编码通路；
 *          - MEM_DC_SYNC / MEM_BG_SYNC / MEM_FG_SYNC / DIRECT_ASYNC0/1：
 *            记录 DI 归属，初始化 DP 与 DC，并累加 DI/DC/DP/DMFC 使用计数。
 *          结束后置位通道初始化标记并把累积的 IPU_CONF 写回；参数非法时
 *          跳转到 err 仅解锁返回，不写 IPU_CONF。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] params 通道参数联合体，按通道类型取对应成员
 *
 * @return 成功返回 0，参数非法返回 VMM_ERR_INVALID
 */
int32_t ipu_init_channel(struct ipu_soc *ipu, ipu_channel_t channel, ipu_channel_params_t *params)
{
    int      ret = 0;
    bool     bad_pixfmt;
    uint32_t ipu_conf, reg, in_g_pixel_fmt, sec_dma;

    dev_dbg(ipu->dev, "init channel = %d\n", IPU_CHAN_ID(channel));

#if 0
    ret = pm_runtime_get_sync(ipu->dev);

    if (ret < 0) {
        dev_err(ipu->dev, "ch = %d, pm_runtime_get failed:%d!\n",
                IPU_CHAN_ID(channel), ret);
        dump_stack();
        return ret;
    }

#endif /* 0 */
    /*
     * Here, ret could be 1 if the device's runtime PM status was
     * already 'active', so clear it to be 0.
     */
    ret = 0;

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    /* Re-enable error interrupts every time a channel is initialized */
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(5));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(6));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(9));
    ipu_cm_write(ipu, 0xFFFFFFFF, IPU_INT_CTRL(10));

    if (ipu->channel_init_mask & (1L << IPU_CHAN_ID(channel))) {
        dev_warn(ipu->dev, "Warning: channel already initialized %d\n", IPU_CHAN_ID(channel));
    }

    ipu_conf = ipu_cm_read(ipu, IPU_CONF);

    switch (channel) {
        case CSI_MEM0:
        case CSI_MEM1:
        case CSI_MEM2:
        case CSI_MEM3:
            if (params->csi_mem.csi > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            if (params->csi_mem.interlaced) {
                ipu->chan_is_interlaced[channel_2_dma(channel, IPU_OUTPUT_BUFFER)] = true;
            } else {
                ipu->chan_is_interlaced[channel_2_dma(channel, IPU_OUTPUT_BUFFER)] = false;
            }

            ipu->smfc_use_count++;
            ipu->csi_channel[params->csi_mem.csi] = channel;

            /*SMFC setting*/
            if (params->csi_mem.mipi.en) {
                ipu_conf |= (1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_mem.csi));
                _ipu_smfc_init(ipu, channel, params->csi_mem.mipi.vc, params->csi_mem.csi);
                _ipu_csi_set_mipi_di(ipu, params->csi_mem.mipi.vc, params->csi_mem.mipi.id, params->csi_mem.csi);
            } else {
                ipu_conf &= ~(1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_mem.csi));
                _ipu_smfc_init(ipu, channel, 0, params->csi_mem.csi);
            }

            /*CSI data (include compander) dest*/
            _ipu_csi_init(ipu, channel, params->csi_mem.csi);
            break;

        case CSI_PRP_ENC_MEM:
            if (params->csi_prp_enc_mem.csi > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            if ((ipu->using_ic_dirct_ch == MEM_VDI_PRP_VF_MEM) || (ipu->using_ic_dirct_ch == MEM_VDI_MEM)) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->using_ic_dirct_ch = CSI_PRP_ENC_MEM;

            ipu->ic_use_count++;
            ipu->csi_channel[params->csi_prp_enc_mem.csi] = channel;

            if (params->csi_prp_enc_mem.mipi.en) {
                ipu_conf |= (1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_prp_enc_mem.csi));
                _ipu_csi_set_mipi_di(ipu, params->csi_prp_enc_mem.mipi.vc, params->csi_prp_enc_mem.mipi.id, params->csi_prp_enc_mem.csi);
            } else {
                ipu_conf &= ~(1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_prp_enc_mem.csi));
            }

            /*CSI0/1 feed into IC*/
            ipu_conf &= ~IPU_CONF_IC_INPUT;

            if (params->csi_prp_enc_mem.csi) {
                ipu_conf |= IPU_CONF_CSI_SEL;
            } else {
                ipu_conf &= ~IPU_CONF_CSI_SEL;
            }

            /*PRP skip buffer in memory, only valid when RWS_EN is true*/
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg & ~FS_ENC_IN_VALID, IPU_FS_PROC_FLOW1);

            /*CSI data (include compander) dest*/
            _ipu_csi_init(ipu, channel, params->csi_prp_enc_mem.csi);
            _ipu_ic_init_prpenc(ipu, params, true);
            break;

        case CSI_PRP_VF_MEM:
            if (params->csi_prp_vf_mem.csi > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            if ((ipu->using_ic_dirct_ch == MEM_VDI_PRP_VF_MEM) || (ipu->using_ic_dirct_ch == MEM_VDI_MEM)) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->using_ic_dirct_ch = CSI_PRP_VF_MEM;

            ipu->ic_use_count++;
            ipu->csi_channel[params->csi_prp_vf_mem.csi] = channel;

            if (params->csi_prp_vf_mem.mipi.en) {
                ipu_conf |= (1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_prp_vf_mem.csi));
                _ipu_csi_set_mipi_di(ipu, params->csi_prp_vf_mem.mipi.vc, params->csi_prp_vf_mem.mipi.id, params->csi_prp_vf_mem.csi);
            } else {
                ipu_conf &= ~(1 << (IPU_CONF_CSI0_DATA_SOURCE_OFFSET + params->csi_prp_vf_mem.csi));
            }

            /*CSI0/1 feed into IC*/
            ipu_conf &= ~IPU_CONF_IC_INPUT;

            if (params->csi_prp_vf_mem.csi) {
                ipu_conf |= IPU_CONF_CSI_SEL;
            } else {
                ipu_conf &= ~IPU_CONF_CSI_SEL;
            }

            /*PRP skip buffer in memory, only valid when RWS_EN is true*/
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg & ~FS_VF_IN_VALID, IPU_FS_PROC_FLOW1);

            /*CSI data (include compander) dest*/
            _ipu_csi_init(ipu, channel, params->csi_prp_vf_mem.csi);
            _ipu_ic_init_prpvf(ipu, params, true);
            break;

        case MEM_PRP_VF_MEM:
            if (params->mem_prp_vf_mem.graphics_combine_en) {
                sec_dma        = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
                in_g_pixel_fmt = params->mem_prp_vf_mem.in_g_pixel_fmt;
                bad_pixfmt     = _ipu_ch_param_bad_alpha_pos(in_g_pixel_fmt);

                if (params->mem_prp_vf_mem.alpha_chan_en) {
                    if (bad_pixfmt) {
                        dev_err(
                            ipu->dev,
                            "bad pixel format "
                            "for graphics plane from "
                            "ch%d\n",
                            sec_dma);
                        ret = VMM_ERR_INVALID;
                        goto err;
                    }

                    ipu->thrd_chan_en[IPU_CHAN_ID(channel)] = true;
                }

                ipu->sec_chan_en[IPU_CHAN_ID(channel)] = true;
            }

            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg | FS_VF_IN_VALID, IPU_FS_PROC_FLOW1);

            _ipu_ic_init_prpvf(ipu, params, false);
            ipu->ic_use_count++;
            break;

        case MEM_VDI_PRP_VF_MEM:
            if ((ipu->using_ic_dirct_ch == CSI_PRP_VF_MEM) || (ipu->using_ic_dirct_ch == MEM_VDI_MEM) ||
                (ipu->using_ic_dirct_ch == CSI_PRP_ENC_MEM)) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->using_ic_dirct_ch = MEM_VDI_PRP_VF_MEM;
            ipu->ic_use_count++;
            ipu->vdi_use_count++;
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            reg &= ~FS_VDI_SRC_SEL_MASK;
            ipu_cm_write(ipu, reg, IPU_FS_PROC_FLOW1);

            if (params->mem_prp_vf_mem.graphics_combine_en) {
                ipu->sec_chan_en[IPU_CHAN_ID(channel)] = true;
            }

            _ipu_ic_init_prpvf(ipu, params, false);
            _ipu_vdi_init(ipu, channel, params);
            break;

        case MEM_VDI_PRP_VF_MEM_P:
        case MEM_VDI_PRP_VF_MEM_N:
        case MEM_VDI_MEM_P:
        case MEM_VDI_MEM_N:
            _ipu_vdi_init(ipu, channel, params);
            break;

        case MEM_VDI_MEM:
            if ((ipu->using_ic_dirct_ch == CSI_PRP_VF_MEM) || (ipu->using_ic_dirct_ch == MEM_VDI_PRP_VF_MEM) ||
                (ipu->using_ic_dirct_ch == CSI_PRP_ENC_MEM)) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->using_ic_dirct_ch = MEM_VDI_MEM;
            ipu->ic_use_count++;
            ipu->vdi_use_count++;
            _ipu_vdi_init(ipu, channel, params);
            break;

        case MEM_ROT_VF_MEM:
            ipu->ic_use_count++;
            ipu->rot_use_count++;
            _ipu_ic_init_rotate_vf(ipu, params);
            break;

        case MEM_PRP_ENC_MEM:
            ipu->ic_use_count++;
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg | FS_ENC_IN_VALID, IPU_FS_PROC_FLOW1);
            _ipu_ic_init_prpenc(ipu, params, false);
            break;

        case MEM_ROT_ENC_MEM:
            ipu->ic_use_count++;
            ipu->rot_use_count++;
            _ipu_ic_init_rotate_enc(ipu, params);
            break;

        case MEM_PP_MEM:
            if (params->mem_pp_mem.graphics_combine_en) {
                sec_dma        = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
                in_g_pixel_fmt = params->mem_pp_mem.in_g_pixel_fmt;
                bad_pixfmt     = _ipu_ch_param_bad_alpha_pos(in_g_pixel_fmt);

                if (params->mem_pp_mem.alpha_chan_en) {
                    if (bad_pixfmt) {
                        dev_err(
                            ipu->dev,
                            "bad pixel format "
                            "for graphics plane from "
                            "ch%d\n",
                            sec_dma);
                        ret = VMM_ERR_INVALID;
                        goto err;
                    }

                    ipu->thrd_chan_en[IPU_CHAN_ID(channel)] = true;
                }

                ipu->sec_chan_en[IPU_CHAN_ID(channel)] = true;
            }

            _ipu_ic_init_pp(ipu, params);
            ipu->ic_use_count++;
            break;

        case MEM_ROT_PP_MEM:
            _ipu_ic_init_rotate_pp(ipu, params);
            ipu->ic_use_count++;
            ipu->rot_use_count++;
            break;

        case MEM_DC_SYNC:
            if (params->mem_dc_sync.di > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->dc_di_assignment[1] = params->mem_dc_sync.di;
            _ipu_dc_init(ipu, 1, params->mem_dc_sync.di, params->mem_dc_sync.interlaced, params->mem_dc_sync.out_pixel_fmt);
            ipu->di_use_count[params->mem_dc_sync.di]++;
            ipu->dc_use_count++;
            ipu->dmfc_use_count++;
            break;

        case MEM_BG_SYNC:
            if (params->mem_dp_bg_sync.di > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            if (params->mem_dp_bg_sync.alpha_chan_en) {
                ipu->thrd_chan_en[IPU_CHAN_ID(channel)] = true;
            }

            ipu->dc_di_assignment[5] = params->mem_dp_bg_sync.di;
            _ipu_dp_init(ipu, channel, params->mem_dp_bg_sync.in_pixel_fmt, params->mem_dp_bg_sync.out_pixel_fmt);
            _ipu_dc_init(ipu, 5, params->mem_dp_bg_sync.di, params->mem_dp_bg_sync.interlaced, params->mem_dp_bg_sync.out_pixel_fmt);
            ipu->di_use_count[params->mem_dp_bg_sync.di]++;
            ipu->dc_use_count++;
            ipu->dp_use_count++;
            ipu->dmfc_use_count++;
            break;

        case MEM_FG_SYNC:
            _ipu_dp_init(ipu, channel, params->mem_dp_fg_sync.in_pixel_fmt, params->mem_dp_fg_sync.out_pixel_fmt);

            if (params->mem_dp_fg_sync.alpha_chan_en) {
                ipu->thrd_chan_en[IPU_CHAN_ID(channel)] = true;
            }

            ipu->dc_use_count++;
            ipu->dp_use_count++;
            ipu->dmfc_use_count++;
            break;

        case DIRECT_ASYNC0:
            if (params->direct_async.di > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->dc_di_assignment[8] = params->direct_async.di;
            _ipu_dc_init(ipu, 8, params->direct_async.di, false, IPU_PIX_FMT_GENERIC);
            ipu->di_use_count[params->direct_async.di]++;
            ipu->dc_use_count++;
            break;

        case DIRECT_ASYNC1:
            if (params->direct_async.di > 1) {
                ret = VMM_ERR_INVALID;
                goto err;
            }

            ipu->dc_di_assignment[9] = params->direct_async.di;
            _ipu_dc_init(ipu, 9, params->direct_async.di, false, IPU_PIX_FMT_GENERIC);
            ipu->di_use_count[params->direct_async.di]++;
            ipu->dc_use_count++;
            break;

        default:
            dev_err(ipu->dev, "Missing channel initialization\n");
            break;
    }

    ipu->channel_init_mask |= 1L << IPU_CHAN_ID(channel);

    ipu_cm_write(ipu, ipu_conf, IPU_CONF);

err:
    mutex_unlock(&ipu->mutex_lock);
    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_init_channel);

/**
 * @brief 申请一个逻辑通道并返回其句柄
 *
 * @details 先把输出句柄置空，检查通道号是否超出 ipu->chan 数组范围（超出返回
 *          VMM_ERR_NODEV）；若该槽位已被另一个持有者占用则返回 VMM_ERR_BUSY。
 *          登记持有者、IPU 与通道号后调用 ipu_init_channel() 完成硬件初始化，
 *          失败时清除持有者标记，成功时把槽位地址回写给调用者。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] params 通道参数
 * @param[out] p_ipu_chan 成功时指向通道槽位，同时作为持有者标识
 *
 * @return 成功返回 0，否则返回 VMM_ERR_NODEV、VMM_ERR_BUSY 或初始化错误码
 */

int32_t ipu_channel_request(struct ipu_soc *ipu, ipu_channel_t channel, ipu_channel_params_t *params, struct ipu_chan **p_ipu_chan)
{
    struct ipu_chan *ipu_chan;
    unsigned         channel_id = IPU_CHAN_ID(channel);
    int32_t          ret;

    dev_dbg(ipu->dev, "init channel = %d\n", channel_id);
    *p_ipu_chan = NULL;

    if (channel_id >= ARRAY_SIZE(ipu->chan)) {
        dev_err(ipu->dev, "%s: ch = %d is too big!\n", __func__, channel_id);
        return VMM_ERR_NODEV;
    }

    ipu_chan = &ipu->chan[channel_id];

    if (ipu_chan->p_ipu_chan && (ipu_chan->p_ipu_chan != p_ipu_chan)) {
        dev_err(ipu->dev, "%s: ch = %d is busy!\n", __func__, channel_id);
        return VMM_ERR_BUSY;
    }

    ipu_chan->p_ipu_chan = p_ipu_chan;
    ipu_chan->ipu        = ipu;
    ipu_chan->channel    = channel;
    ret                  = ipu_init_channel(ipu, channel, params);

    if (ret) {
        ipu_chan->p_ipu_chan = NULL;
    } else {
        *p_ipu_chan = ipu_chan;
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_channel_request);

/**
 * @brief 反初始化一个逻辑 IPU 通道
 *
 * @details 未初始化过的通道（初始化标记未置位）直接返回；若输入或输出 DMA
 *          仍在使能状态则拒绝执行并提示先关通道。随后清除双缓冲与三缓冲
 *          模式位，对 IC/DP 图形通道清除第二、第三通道标记，再按通道类型
 *          递减相应的使用计数并反初始化 IC、VDI、DC、DP 等子模块。
 *          根据各类计数是否归零重新计算 IPU_CONF 中各功能使能位并写回，
 *          清除通道初始化标记；主显示通道还会计时关闭对应像素时钟。
 *          最后释放一次总线时钟引用，并对各计数做负值断言。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 */
void ipu_uninit_channel(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t reg;
    uint32_t in_dma, out_dma = 0;
    uint32_t ipu_conf;
    uint32_t dc_chan = 0;
    /* int ret; */

    mutex_lock(&ipu->mutex_lock);

    if ((ipu->channel_init_mask & (1L << IPU_CHAN_ID(channel))) == 0) {
        dev_dbg(ipu->dev, "Channel already uninitialized %d\n", IPU_CHAN_ID(channel));
        mutex_unlock(&ipu->mutex_lock);
        return;
    }

    /* Make sure channel is disabled */
    /* Get input and output dma channels */
    in_dma  = channel_2_dma(channel, IPU_VIDEO_IN_BUFFER);
    out_dma = channel_2_dma(channel, IPU_OUTPUT_BUFFER);

    if (idma_is_set(ipu, IDMAC_CHA_EN, in_dma) || idma_is_set(ipu, IDMAC_CHA_EN, out_dma)) {
        dev_err(ipu->dev, "Channel %d is not disabled, disable first\n", IPU_CHAN_ID(channel));
        mutex_unlock(&ipu->mutex_lock);
        return;
    }

    ipu_conf = ipu_cm_read(ipu, IPU_CONF);

    /* Reset the double buffer */
    reg      = ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(in_dma));
    ipu_cm_write(ipu, reg & ~idma_mask(in_dma), IPU_CHA_DB_MODE_SEL(in_dma));
    reg = ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(out_dma));
    ipu_cm_write(ipu, reg & ~idma_mask(out_dma), IPU_CHA_DB_MODE_SEL(out_dma));

    /* Reset the triple buffer */
    reg = ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(in_dma));
    ipu_cm_write(ipu, reg & ~idma_mask(in_dma), IPU_CHA_TRB_MODE_SEL(in_dma));
    reg = ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(out_dma));
    ipu_cm_write(ipu, reg & ~idma_mask(out_dma), IPU_CHA_TRB_MODE_SEL(out_dma));

    if (_ipu_is_ic_chan(in_dma) || _ipu_is_dp_graphic_chan(in_dma)) {
        ipu->sec_chan_en[IPU_CHAN_ID(channel)]  = false;
        ipu->thrd_chan_en[IPU_CHAN_ID(channel)] = false;
    }

    switch (channel) {
        case CSI_MEM0:
        case CSI_MEM1:
        case CSI_MEM2:
        case CSI_MEM3:
            ipu->smfc_use_count--;

            if (ipu->csi_channel[0] == channel) {
                ipu->csi_channel[0] = CHAN_NONE;
            } else if (ipu->csi_channel[1] == channel) {
                ipu->csi_channel[1] = CHAN_NONE;
            }

            break;

        case CSI_PRP_ENC_MEM:
            ipu->ic_use_count--;

            if (ipu->using_ic_dirct_ch == CSI_PRP_ENC_MEM) {
                ipu->using_ic_dirct_ch = 0;
            }

            _ipu_ic_uninit_prpenc(ipu);

            if (ipu->csi_channel[0] == channel) {
                ipu->csi_channel[0] = CHAN_NONE;
            } else if (ipu->csi_channel[1] == channel) {
                ipu->csi_channel[1] = CHAN_NONE;
            }

            break;

        case CSI_PRP_VF_MEM:
            ipu->ic_use_count--;

            if (ipu->using_ic_dirct_ch == CSI_PRP_VF_MEM) {
                ipu->using_ic_dirct_ch = 0;
            }

            _ipu_ic_uninit_prpvf(ipu);

            if (ipu->csi_channel[0] == channel) {
                ipu->csi_channel[0] = CHAN_NONE;
            } else if (ipu->csi_channel[1] == channel) {
                ipu->csi_channel[1] = CHAN_NONE;
            }

            break;

        case MEM_PRP_VF_MEM:
            ipu->ic_use_count--;
            _ipu_ic_uninit_prpvf(ipu);
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg & ~FS_VF_IN_VALID, IPU_FS_PROC_FLOW1);
            break;

        case MEM_VDI_PRP_VF_MEM:
            ipu->ic_use_count--;
            ipu->vdi_use_count--;

            if (ipu->using_ic_dirct_ch == MEM_VDI_PRP_VF_MEM) {
                ipu->using_ic_dirct_ch = 0;
            }

            _ipu_ic_uninit_prpvf(ipu);
            _ipu_vdi_uninit(ipu);
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg & ~FS_VF_IN_VALID, IPU_FS_PROC_FLOW1);
            break;

        case MEM_VDI_MEM:
            ipu->ic_use_count--;
            ipu->vdi_use_count--;

            if (ipu->using_ic_dirct_ch == MEM_VDI_MEM) {
                ipu->using_ic_dirct_ch = 0;
            }

            _ipu_vdi_uninit(ipu);
            break;

        case MEM_VDI_PRP_VF_MEM_P:
        case MEM_VDI_PRP_VF_MEM_N:
        case MEM_VDI_MEM_P:
        case MEM_VDI_MEM_N:
            break;

        case MEM_ROT_VF_MEM:
            ipu->rot_use_count--;
            ipu->ic_use_count--;
            _ipu_ic_uninit_rotate_vf(ipu);
            break;

        case MEM_PRP_ENC_MEM:
            ipu->ic_use_count--;
            _ipu_ic_uninit_prpenc(ipu);
            reg = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
            ipu_cm_write(ipu, reg & ~FS_ENC_IN_VALID, IPU_FS_PROC_FLOW1);
            break;

        case MEM_ROT_ENC_MEM:
            ipu->rot_use_count--;
            ipu->ic_use_count--;
            _ipu_ic_uninit_rotate_enc(ipu);
            break;

        case MEM_PP_MEM:
            ipu->ic_use_count--;
            _ipu_ic_uninit_pp(ipu);
            break;

        case MEM_ROT_PP_MEM:
            ipu->rot_use_count--;
            ipu->ic_use_count--;
            _ipu_ic_uninit_rotate_pp(ipu);
            break;

        case MEM_DC_SYNC:
            dc_chan = 1;
            _ipu_dc_uninit(ipu, 1);
            ipu->di_use_count[ipu->dc_di_assignment[1]]--;
            ipu->dc_use_count--;
            ipu->dmfc_use_count--;
            break;

        case MEM_BG_SYNC:
            dc_chan = 5;
            _ipu_dp_uninit(ipu, channel);
            _ipu_dc_uninit(ipu, 5);
            ipu->di_use_count[ipu->dc_di_assignment[5]]--;
            ipu->dc_use_count--;
            ipu->dp_use_count--;
            ipu->dmfc_use_count--;
            break;

        case MEM_FG_SYNC:
            _ipu_dp_uninit(ipu, channel);
            ipu->dc_use_count--;
            ipu->dp_use_count--;
            ipu->dmfc_use_count--;
            break;

        case DIRECT_ASYNC0:
            dc_chan = 8;
            _ipu_dc_uninit(ipu, 8);
            ipu->di_use_count[ipu->dc_di_assignment[8]]--;
            ipu->dc_use_count--;
            break;

        case DIRECT_ASYNC1:
            dc_chan = 9;
            _ipu_dc_uninit(ipu, 9);
            ipu->di_use_count[ipu->dc_di_assignment[9]]--;
            ipu->dc_use_count--;
            break;

        default:
            break;
    }

    if (ipu->ic_use_count == 0) {
        ipu_conf &= ~IPU_CONF_IC_EN;
    }

    if (ipu->vdi_use_count == 0) {
        ipu_conf &= ~IPU_CONF_ISP_EN;
        ipu_conf &= ~IPU_CONF_VDI_EN;
        ipu_conf &= ~IPU_CONF_IC_INPUT;
    }

    if (ipu->rot_use_count == 0) {
        ipu_conf &= ~IPU_CONF_ROT_EN;
    }

    if (ipu->dc_use_count == 0) {
        ipu_conf &= ~IPU_CONF_DC_EN;
    }

    if (ipu->dp_use_count == 0) {
        ipu_conf &= ~IPU_CONF_DP_EN;
    }

    if (ipu->dmfc_use_count == 0) {
        ipu_conf &= ~IPU_CONF_DMFC_EN;
    }

    if (ipu->di_use_count[0] == 0) {
        ipu_conf &= ~IPU_CONF_DI0_EN;
    }

    if (ipu->di_use_count[1] == 0) {
        ipu_conf &= ~IPU_CONF_DI1_EN;
    }

    if (ipu->smfc_use_count == 0) {
        ipu_conf &= ~IPU_CONF_SMFC_EN;
    }

    ipu_cm_write(ipu, ipu_conf, IPU_CONF);

    ipu->channel_init_mask &= ~(1L << IPU_CHAN_ID(channel));

    /*
     * Disable pixel clk and its parent clock(if the parent clock
     * usecount is 1) after clearing DC/DP/DI bits in IPU_CONF
     * register to prevent LVDS display channel starvation.
     */
    if (_ipu_is_primary_disp_chan(in_dma)) {
        clock_disable_unprepare(ipu->pixel_clock[ipu->dc_di_assignment[dc_chan]]);
    }

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);

#if 0
    ret = pm_runtime_put_sync_suspend(ipu->dev);

    if (ret < 0) {
        dev_err(ipu->dev, "ch = %d, pm_runtime_put failed:%d!\n",
                IPU_CHAN_ID(channel), ret);
        dump_stack_trace();
    }

#endif /* 0 */

    WARN_ON(ipu->ic_use_count < 0);
    WARN_ON(ipu->vdi_use_count < 0);
    WARN_ON(ipu->rot_use_count < 0);
    WARN_ON(ipu->dc_use_count < 0);
    WARN_ON(ipu->dp_use_count < 0);
    WARN_ON(ipu->dmfc_use_count < 0);
    WARN_ON(ipu->smfc_use_count < 0);
}

VMM_ERR_XPORT_SYMBOL(ipu_uninit_channel);

/**
 * @brief 释放 ipu_channel_request() 申请的通道
 *
 * @details 先清空调用者的句柄，再清除槽位的持有者标记并反初始化通道；
 *          句柄为空时什么也不做。
 *
 * @param[in,out] p_ipu_chan 通道句柄指针的地址
 */

void ipu_channel_free(struct ipu_chan **p_ipu_chan)
{
    struct ipu_chan *ipu_chan = *p_ipu_chan;

    *p_ipu_chan               = NULL;

    if (ipu_chan) {
        ipu_chan->p_ipu_chan = NULL;
        ipu_uninit_channel(ipu_chan->ipu, ipu_chan->channel);
    }
}

VMM_ERR_XPORT_SYMBOL(ipu_channel_free);

/**
 * @brief 初始化逻辑通道某个缓冲区的参数内存（CPMEM）与 DMA 属性
 *
 * @details 先由通道与缓冲类型取得 DMA 通道，无效则返回 VMM_ERR_INVALID；
 *          跨度小于“宽度乘每像素字节数”时自动放大，且必须 4 字节对齐；
 *          IC 与 IRT 通道宽度须为 8 的倍数；VDI 输出通道要求宽不小于 16、
 *          高不小于 16、宽为偶数、高为 4 的倍数；三缓冲只允许在支持的通道上
 *          使用，且给出第二缓冲地址时才能给出第三缓冲地址。
 *          加锁后写入 CPMEM，并按通道类别补充配置：图形通道启用独立 alpha
 *          通道时设置 alpha 内存与条件读、固定 alpha 宽度 8、突发长度 16，
 *          IC 图形通道且像素格式自带 alpha 时关闭独立 alpha 通道；设置旋转；
 *          IC/VDI 通道按宽度是否 16 对齐选择 16 或 8 像素突发，IRT 通道固定 8
 *          并置块模式，DMFC 通道设置 wait4eot 与突发长度；隔行通道设置隔行
 *          扫描；IC/IRT/VDI 再初始化 IDMA，SMFC 按像素格式右移得到突发长度。
 *          随后按 IDMAC 优先级配置 AXI-id（IPUv3H 还写通道锁使能寄存器），
 *          转储 CPMEM，并根据是否使用第三缓冲设置三缓冲或双缓冲模式，
 *          把当前缓冲指针复位到 0。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] pixel_fmt 像素格式
 * @param[in] width 缓冲区宽度（像素）
 * @param[in] height 缓冲区高度（像素）
 * @param[in] stride 行跨度（字节）
 * @param[in] rot_mode 旋转模式，0 表示不旋转
 * @param[in] phyaddr_0 缓冲 0 物理地址
 * @param[in] phyaddr_1 缓冲 1 物理地址，非 0 表示启用双缓冲
 * @param[in] phyaddr_2 缓冲 2 物理地址，非 0 表示启用三缓冲
 * @param[in] u U 分量偏移
 * @param[in] v V 分量偏移
 *
 * @return 成功返回 0，参数不满足约束时返回 VMM_ERR_INVALID
 */
int32_t ipu_init_channel_buffer(
    struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t pixel_fmt, uint16_t width, uint16_t height, uint32_t stride,
    ipu_rotate_mode_t rot_mode, dma_addr_t phyaddr_0, dma_addr_t phyaddr_1, dma_addr_t phyaddr_2, uint32_t u, uint32_t v)
{
    uint32_t reg;
    uint32_t dma_chan;
    uint32_t burst_size;

    dma_chan = channel_2_dma(channel, type);

    if (!idma_is_valid(dma_chan)) {
        return VMM_ERR_INVALID;
    }

    if (stride < width * bytes_per_pixel(pixel_fmt)) {
        stride = width * bytes_per_pixel(pixel_fmt);
    }

    if (stride % 4) {
        dev_err(ipu->dev, "Stride not 32-bit aligned, stride = %d\n", stride);
        return VMM_ERR_INVALID;
    }

    /* IC & IRT channels' width must be multiple of 8 pixels */
    if ((_ipu_is_ic_chan(dma_chan) || _ipu_is_irt_chan(dma_chan)) && (width % 8)) {
        dev_err(ipu->dev, "Width must be 8 pixel multiple\n");
        return VMM_ERR_INVALID;
    }

    if (_ipu_is_vdi_out_chan(dma_chan) && ((width < 16) || (height < 16) || (width % 2) || (height % 4))) {
        dev_err(ipu->dev, "vdi width/height limited err\n");
        return VMM_ERR_INVALID;
    }

    /* IPUv3EX and IPUv3M support triple buffer */
    if ((!_ipu_is_trb_chan(dma_chan)) && phyaddr_2) {
        dev_err(
            ipu->dev,
            "Chan%d doesn't support triple buffer "
            "mode\n",
            dma_chan);
        return VMM_ERR_INVALID;
    }

    if (!phyaddr_1 && phyaddr_2) {
        dev_err(
            ipu->dev,
            "Chan%d's buf1 physical addr is NULL for "
            "triple buffer mode\n",
            dma_chan);
        return VMM_ERR_INVALID;
    }

    mutex_lock(&ipu->mutex_lock);

    /* Build parameter memory data for DMA channel */
    _ipu_ch_param_init(ipu, dma_chan, pixel_fmt, width, height, stride, u, v, 0, phyaddr_0, phyaddr_1, phyaddr_2);

    /* Set correlative channel parameter of local alpha channel */
    if ((_ipu_is_ic_graphic_chan(dma_chan) || _ipu_is_dp_graphic_chan(dma_chan)) && (ipu->thrd_chan_en[IPU_CHAN_ID(channel)] == true)) {
        _ipu_ch_param_set_alpha_use_separate_channel(ipu, dma_chan, true);
        _ipu_ch_param_set_alpha_buffer_memory(ipu, dma_chan);
        _ipu_ch_param_set_alpha_condition_read(ipu, dma_chan);
        /* fix alpha width as 8 and burst size as 16*/
        _ipu_ch_params_set_alpha_width(ipu, dma_chan, 8);
        _ipu_ch_param_set_burst_size(ipu, dma_chan, 16);
    } else if (_ipu_is_ic_graphic_chan(dma_chan) && ipu_pixel_format_has_alpha(pixel_fmt)) {
        _ipu_ch_param_set_alpha_use_separate_channel(ipu, dma_chan, false);
    }

    if (rot_mode) {
        _ipu_ch_param_set_rotation(ipu, dma_chan, rot_mode);
    }

    /* IC and ROT channels have restriction of 8 or 16 pix burst length */
    if (_ipu_is_ic_chan(dma_chan) || _ipu_is_vdi_out_chan(dma_chan)) {
        if ((width % 16) == 0) {
            _ipu_ch_param_set_burst_size(ipu, dma_chan, 16);
        } else {
            _ipu_ch_param_set_burst_size(ipu, dma_chan, 8);
        }
    } else if (_ipu_is_irt_chan(dma_chan)) {
        _ipu_ch_param_set_burst_size(ipu, dma_chan, 8);
        _ipu_ch_param_set_block_mode(ipu, dma_chan);
    } else if (_ipu_is_dmfc_chan(dma_chan)) {
        burst_size = _ipu_ch_param_get_burst_size(ipu, dma_chan);
        _ipu_dmfc_set_wait4eot(ipu, dma_chan, width);
        _ipu_dmfc_set_burst_size(ipu, dma_chan, burst_size);
    }

    if (_ipu_disp_chan_is_interlaced(ipu, channel) || ipu->chan_is_interlaced[dma_chan]) {
        _ipu_ch_param_set_interlaced_scan(ipu, dma_chan);
    }

    if (_ipu_is_ic_chan(dma_chan) || _ipu_is_irt_chan(dma_chan) || _ipu_is_vdi_out_chan(dma_chan)) {
        burst_size = _ipu_ch_param_get_burst_size(ipu, dma_chan);
        _ipu_ic_idma_init(ipu, dma_chan, width, height, burst_size, rot_mode);
    } else if (_ipu_is_smfc_chan(dma_chan)) {
        burst_size = _ipu_ch_param_get_burst_size(ipu, dma_chan);

        /*
         * This is different from IPUv3 spec, but it is confirmed
         * in IPUforum that SMFC burst size should be NPB[6:3]
         * when IDMAC works in 16-bit generic data mode.
         */
        if (pixel_fmt == IPU_PIX_FMT_GENERIC) {
            /* 8 bits per pixel */
            burst_size = burst_size >> 4;
        } else if (pixel_fmt == IPU_PIX_FMT_GENERIC_16) {
            /* 16 bits per pixel */
            burst_size = burst_size >> 3;
        } else {
            burst_size = burst_size >> 2;
        }

        _ipu_smfc_set_burst_size(ipu, channel, burst_size - 1);
    }

    /* AXI-id */
    if (idma_is_set(ipu, IDMAC_CHA_PRI, dma_chan)) {
        unsigned reg   = IDMAC_CH_LOCK_EN_1;
        uint32_t value = 0;

        if (ipu->pdata->devtype == IPU_V3H) {
            _ipu_ch_param_set_axi_id(ipu, dma_chan, 0);

            switch (dma_chan) {
                case 5:
                    value = 0x3;
                    break;

                case 11:
                    value = 0x3 << 2;
                    break;

                case 12:
                    value = 0x3 << 4;
                    break;

                case 14:
                    value = 0x3 << 6;
                    break;

                case 15:
                    value = 0x3 << 8;
                    break;

                case 20:
                    value = 0x3 << 10;
                    break;

                case 21:
                    value = 0x3 << 12;
                    break;

                case 22:
                    value = 0x3 << 14;
                    break;

                case 23:
                    value = 0x3 << 16;
                    break;

                case 27:
                    value = 0x3 << 18;
                    break;

                case 28:
                    value = 0x3 << 20;
                    break;

                case 45:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 0;
                    break;

                case 46:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 2;
                    break;

                case 47:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 4;
                    break;

                case 48:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 6;
                    break;

                case 49:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 8;
                    break;

                case 50:
                    reg   = IDMAC_CH_LOCK_EN_2;
                    value = 0x3 << 10;
                    break;

                default:
                    break;
            }

            value |= ipu_idmac_read(ipu, reg);
            ipu_idmac_write(ipu, value, reg);
        } else {
            _ipu_ch_param_set_axi_id(ipu, dma_chan, 1);
        }
    } else {
        if (ipu->pdata->devtype == IPU_V3H) {
            _ipu_ch_param_set_axi_id(ipu, dma_chan, 1);
        }
    }

    _ipu_ch_param_dump(ipu, dma_chan);

    if (phyaddr_2 && g_ipu_hw_rev >= IPU_V3DEX) {
        reg = ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(dma_chan));
        reg &= ~idma_mask(dma_chan);
        ipu_cm_write(ipu, reg, IPU_CHA_DB_MODE_SEL(dma_chan));

        reg = ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(dma_chan));
        reg |= idma_mask(dma_chan);
        ipu_cm_write(ipu, reg, IPU_CHA_TRB_MODE_SEL(dma_chan));

        /* Set IDMAC third buffer's cpmem number */
        /* See __ipu_ch_get_third_buf_cpmem_num() for mapping */
        ipu_idmac_write(ipu, 0x00444047L, IDMAC_SUB_ADDR_4);
        ipu_idmac_write(ipu, 0x46004241L, IDMAC_SUB_ADDR_3);
        ipu_idmac_write(ipu, 0x00000045L, IDMAC_SUB_ADDR_1);

        /* Reset to buffer 0 */
        ipu_cm_write(ipu, tri_cur_buf_mask(dma_chan), IPU_CHA_TRIPLE_CUR_BUF(dma_chan));
    } else {
        reg = ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(dma_chan));
        reg &= ~idma_mask(dma_chan);
        ipu_cm_write(ipu, reg, IPU_CHA_TRB_MODE_SEL(dma_chan));

        reg = ipu_cm_read(ipu, IPU_CHA_DB_MODE_SEL(dma_chan));

        if (phyaddr_1) {
            reg |= idma_mask(dma_chan);
        } else {
            reg &= ~idma_mask(dma_chan);
        }

        ipu_cm_write(ipu, reg, IPU_CHA_DB_MODE_SEL(dma_chan));

        /* Reset to buffer 0 */
        ipu_cm_write(ipu, idma_mask(dma_chan), IPU_CHA_CUR_BUF(dma_chan));
    }

    mutex_unlock(&ipu->mutex_lock);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_init_channel_buffer);

/**
 * @brief 更新逻辑通道某个缓冲区的物理地址
 *
 * @details 在就绪寄存器自旋锁保护下读取目标缓冲的 ready 位：未就绪才把新
 *          地址写入 CPMEM，已就绪则返回 VMM_ERR_ACCESS，避免改写正在被
 *          硬件使用的缓冲区。bufNum 为 0、1 分别对应前两个缓冲，其他值
 *          一律按缓冲 2 处理。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] bufNum 缓冲编号
 * @param[in] phyaddr 新的物理地址
 *
 * @return 成功返回 0，无对应 DMA 通道或缓冲已就绪时返回负错误码
 */
int32_t ipu_update_channel_buffer(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t bufNum, dma_addr_t phyaddr)
{
    uint32_t reg;
    int      ret      = 0;
    uint32_t dma_chan = channel_2_dma(channel, type);
    uint64_t lock_flags;

    if (dma_chan == IDMA_CHAN_INVALID) {
        return VMM_ERR_INVALID;
    }

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    if (bufNum == 0) {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF0_RDY(dma_chan));
    } else if (bufNum == 1) {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF1_RDY(dma_chan));
    } else {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF2_RDY(dma_chan));
    }

    if ((reg & idma_mask(dma_chan)) == 0) {
        _ipu_ch_param_set_buffer(ipu, dma_chan, bufNum, phyaddr);
    } else {
        ret = VMM_ERR_ACCESS;
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_update_channel_buffer);

/**
 * @brief 为逻辑通道启用条带（band）模式
 *
 * @details band_height 是条带行数的以 2 为底的对数，合法范围为 2 到 8
 *          （即 4 到 256 行）。加锁后在 IDMAC_BAND_EN 中置位该通道，并把
 *          对数写入 CPMEM 的条带模式字段。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] band_height 条带行数的对数值（2 到 8）
 *
 * @return 成功返回 0，参数越界返回 VMM_ERR_INVALID
 */
int32_t ipu_set_channel_bandmode(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t band_height)
{
    uint32_t reg;
    int      ret      = 0;
    uint32_t dma_chan = channel_2_dma(channel, type);

    if ((2 > band_height) || (8 < band_height)) {
        return VMM_ERR_INVALID;
    }

    mutex_lock(&ipu->mutex_lock);

    reg = ipu_idmac_read(ipu, IDMAC_BAND_EN(dma_chan));
    reg |= 1 << (dma_chan % 32);
    ipu_idmac_write(ipu, reg, IDMAC_BAND_EN(dma_chan));

    _ipu_ch_param_set_bandmode(ipu, dma_chan, band_height);
    dev_dbg(ipu->dev, "dma_chan:%d, band_height:%d.\n\n", dma_chan, 1 << band_height);
    mutex_unlock(&ipu->mutex_lock);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_set_channel_bandmode);

/**
 * @brief 更新逻辑通道缓冲区的偏移参数
 *
 * @details 在就绪寄存器自旋锁保护下检查各缓冲：只要缓冲 0 或缓冲 1 已就绪，
 *          或缓冲 2 已就绪且该通道处于三缓冲模式，就返回 VMM_ERR_ACCESS；
 *          否则调用 _ipu_ch_offset_update() 写入格式、尺寸、跨度、U/V 偏移
 *          以及垂直/水平偏移。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] pixel_fmt 像素格式
 * @param[in] width 宽度（像素）
 * @param[in] height 高度（像素）
 * @param[in] stride 行跨度（字节）
 * @param[in] u U 分量偏移
 * @param[in] v V 分量偏移
 * @param[in] vertical_offset 帧内垂直偏移
 * @param[in] horizontal_offset 帧内水平偏移
 *
 * @return 成功返回 0，无对应 DMA 通道或缓冲已就绪时返回负错误码
 */

int32_t ipu_update_channel_offset(
    struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t pixel_fmt, uint16_t width, uint16_t height, uint32_t stride, uint32_t u,
    uint32_t v, uint32_t vertical_offset, uint32_t horizontal_offset)
{
    int      ret      = 0;
    uint32_t dma_chan = channel_2_dma(channel, type);
    uint64_t lock_flags;

    if (dma_chan == IDMA_CHAN_INVALID) {
        return VMM_ERR_INVALID;
    }

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    if ((ipu_cm_read(ipu, IPU_CHA_BUF0_RDY(dma_chan)) & idma_mask(dma_chan)) ||
        (ipu_cm_read(ipu, IPU_CHA_BUF1_RDY(dma_chan)) & idma_mask(dma_chan)) ||
        ((ipu_cm_read(ipu, IPU_CHA_BUF2_RDY(dma_chan)) & idma_mask(dma_chan)) &&
         (ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(dma_chan)) & idma_mask(dma_chan)) && _ipu_is_trb_chan(dma_chan))) {
        ret = VMM_ERR_ACCESS;
    } else {
        _ipu_ch_offset_update(ipu, dma_chan, pixel_fmt, width, height, stride, u, v, 0, vertical_offset, horizontal_offset);
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_update_channel_offset);

/**
 * @brief 把通道的指定缓冲区标记为就绪
 *
 * @details 就绪即表示该缓冲已填好数据可供硬件读取（输入）或可供写入（输出）。
 *          在就绪寄存器自旋锁保护下向对应 BUFx_RDY 寄存器写通道掩码；
 *          bufNum 为 0、1 分别对应缓冲 0、1，其他值按缓冲 2 处理。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] bufNum 缓冲编号
 *
 * @return 成功返回 0，无对应 DMA 通道返回 VMM_ERR_INVALID
 */
int32_t ipu_select_buffer(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t bufNum)
{
    uint32_t dma_chan = channel_2_dma(channel, type);
    uint64_t lock_flags;

    if (dma_chan == IDMA_CHAN_INVALID) {
        return VMM_ERR_INVALID;
    }

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    /* Mark buffer to be ready. */
    if (bufNum == 0) {
        ipu_cm_write(ipu, idma_mask(dma_chan), IPU_CHA_BUF0_RDY(dma_chan));
    } else if (bufNum == 1) {
        ipu_cm_write(ipu, idma_mask(dma_chan), IPU_CHA_BUF1_RDY(dma_chan));
    } else {
        ipu_cm_write(ipu, idma_mask(dma_chan), IPU_CHA_BUF2_RDY(dma_chan));
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_select_buffer);

/**
 * @brief 一次性把 VDI 当前场与前后场三个输入缓冲都标记为就绪
 *
 * @details 三场去隔行需要同时就绪三个输入通道，这里以 MEM_VDI_PRP_VF_MEM
 *          输入通道的 BUFx_RDY 寄存器为基址，写入当前场、前一场、后一场
 *          三个通道掩码的并集。bufNum 为 0 用缓冲 0，非 0 用缓冲 1。
 *
 * @param[in] ipu IPU 实例
 * @param[in] bufNum 缓冲编号
 *
 * @return 恒为 0
 */
int32_t ipu_select_multi_vdi_buffer(struct ipu_soc *ipu, uint32_t bufNum)
{

    uint32_t dma_chan = channel_2_dma(MEM_VDI_PRP_VF_MEM, IPU_INPUT_BUFFER);
    uint32_t mask_bit = idma_mask(channel_2_dma(MEM_VDI_PRP_VF_MEM_P, IPU_INPUT_BUFFER)) | idma_mask(dma_chan) |
                        idma_mask(channel_2_dma(MEM_VDI_PRP_VF_MEM_N, IPU_INPUT_BUFFER));
    uint64_t lock_flags;

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    /* Mark buffers to be ready. */
    if (bufNum == 0) {
        ipu_cm_write(ipu, mask_bit, IPU_CHA_BUF0_RDY(dma_chan));
    } else {
        ipu_cm_write(ipu, mask_bit, IPU_CHA_BUF1_RDY(dma_chan));
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_select_multi_vdi_buffer);

#define NA -1
static int proc_dest_sel[] = {0, 1, 1, 3, 5, 5, 4, 7, 8, 9, 10, 11, 12, 14, 15, 16, 0, 1, 1, 5, 5, 5, 5, 5, 7, 8, 9, 10, 11, 12, 14, 31};
static int proc_src_sel[]  = {0, 6, 7, 6, 7, 8, 5, NA, NA, NA, NA, NA, NA, NA, NA, 1, 2, 3, 4, 7, 8, NA, 8, NA};
static int disp_src_sel[]  = {0, 6, 7, 8, 3, 4, 5, NA, NA, NA, NA, NA, NA, NA, NA, 1, NA, 2, NA, 3, 4, 4, 4, 4};

/**
 * @brief 把两个逻辑通道链接起来实现自动帧同步
 *
 * @details 加锁读取四个流选择寄存器后，按源通道类型在
 *          IPU_FS_PROC_FLOW1/2/3 的对应目的选择字段写入 proc_dest_sel[]
 *          查表值；按目的通道类型在 IPU_FS_PROC_FLOW1/FS_DISP_FLOW1 的
 *          源选择字段写入 proc_src_sel[] 或 disp_src_sel[] 查表值。
 *          VDOA 作为源时只能连到 VDI 或 PP，作为目的时只能由 VDOA 驱动。
 *          查表得不到合法组合（值为 NA 或通道不在表中）时返回
 *          VMM_ERR_INVALID，并且不写任何寄存器。
 *
 * @param[in] ipu IPU 实例
 * @param[in] src_ch 源通道
 * @param[in] dest_ch 目的通道
 *
 * @return 成功返回 0，组合非法返回 VMM_ERR_INVALID
 */
int32_t ipu_link_channels(struct ipu_soc *ipu, ipu_channel_t src_ch, ipu_channel_t dest_ch)
{
    int      retval = 0;
    uint32_t fs_proc_flow1;
    uint32_t fs_proc_flow2;
    uint32_t fs_proc_flow3;
    uint32_t fs_disp_flow1;

    mutex_lock(&ipu->mutex_lock);

    fs_proc_flow1 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
    fs_proc_flow2 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW2);
    fs_proc_flow3 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW3);
    fs_disp_flow1 = ipu_cm_read(ipu, IPU_FS_DISP_FLOW1);

    switch (src_ch) {
        case CSI_MEM0:
            fs_proc_flow3 &= ~FS_SMFC0_DEST_SEL_MASK;
            fs_proc_flow3 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_SMFC0_DEST_SEL_OFFSET;
            break;

        case CSI_MEM1:
            fs_proc_flow3 &= ~FS_SMFC1_DEST_SEL_MASK;
            fs_proc_flow3 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_SMFC1_DEST_SEL_OFFSET;
            break;

        case CSI_MEM2:
            fs_proc_flow3 &= ~FS_SMFC2_DEST_SEL_MASK;
            fs_proc_flow3 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_SMFC2_DEST_SEL_OFFSET;
            break;

        case CSI_MEM3:
            fs_proc_flow3 &= ~FS_SMFC3_DEST_SEL_MASK;
            fs_proc_flow3 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_SMFC3_DEST_SEL_OFFSET;
            break;

        case CSI_PRP_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPENC_DEST_SEL_OFFSET;
            break;

        case CSI_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPVF_DEST_SEL_OFFSET;
            break;

        case MEM_PP_MEM:
            fs_proc_flow2 &= ~FS_PP_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PP_DEST_SEL_OFFSET;
            break;

        case MEM_ROT_PP_MEM:
            fs_proc_flow2 &= ~FS_PP_ROT_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PP_ROT_DEST_SEL_OFFSET;
            break;

        case MEM_PRP_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPENC_DEST_SEL_OFFSET;
            break;

        case MEM_ROT_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_ROT_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPENC_ROT_DEST_SEL_OFFSET;
            break;

        case MEM_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPVF_DEST_SEL_OFFSET;
            break;

        case MEM_VDI_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPVF_DEST_SEL_OFFSET;
            break;

        case MEM_ROT_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_ROT_DEST_SEL_MASK;
            fs_proc_flow2 |= proc_dest_sel[IPU_CHAN_ID(dest_ch)] << FS_PRPVF_ROT_DEST_SEL_OFFSET;
            break;

        case MEM_VDOA_MEM:
            fs_proc_flow3 &= ~FS_VDOA_DEST_SEL_MASK;

            if (MEM_VDI_MEM == dest_ch) {
                fs_proc_flow3 |= FS_VDOA_DEST_SEL_VDI;
            } else if (MEM_PP_MEM == dest_ch) {
                fs_proc_flow3 |= FS_VDOA_DEST_SEL_IC;
            } else {
                retval = VMM_ERR_INVALID;
                goto err;
            }

            break;

        default:
            retval = VMM_ERR_INVALID;
            goto err;
    }

    switch (dest_ch) {
        case MEM_PP_MEM:
            fs_proc_flow1 &= ~FS_PP_SRC_SEL_MASK;

            if (MEM_VDOA_MEM == src_ch) {
                fs_proc_flow1 |= FS_PP_SRC_SEL_VDOA;
            } else {
                fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PP_SRC_SEL_OFFSET;
            }

            break;

        case MEM_ROT_PP_MEM:
            fs_proc_flow1 &= ~FS_PP_ROT_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PP_ROT_SRC_SEL_OFFSET;
            break;

        case MEM_PRP_ENC_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PRP_SRC_SEL_OFFSET;
            break;

        case MEM_ROT_ENC_MEM:
            fs_proc_flow1 &= ~FS_PRPENC_ROT_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PRPENC_ROT_SRC_SEL_OFFSET;
            break;

        case MEM_PRP_VF_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PRP_SRC_SEL_OFFSET;
            break;

        case MEM_VDI_PRP_VF_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PRP_SRC_SEL_OFFSET;
            break;

        case MEM_ROT_VF_MEM:
            fs_proc_flow1 &= ~FS_PRPVF_ROT_SRC_SEL_MASK;
            fs_proc_flow1 |= proc_src_sel[IPU_CHAN_ID(src_ch)] << FS_PRPVF_ROT_SRC_SEL_OFFSET;
            break;

        case MEM_DC_SYNC:
            fs_disp_flow1 &= ~FS_DC1_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DC1_SRC_SEL_OFFSET;
            break;

        case MEM_BG_SYNC:
            fs_disp_flow1 &= ~FS_DP_SYNC0_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DP_SYNC0_SRC_SEL_OFFSET;
            break;

        case MEM_FG_SYNC:
            fs_disp_flow1 &= ~FS_DP_SYNC1_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DP_SYNC1_SRC_SEL_OFFSET;
            break;

        case MEM_DC_ASYNC:
            fs_disp_flow1 &= ~FS_DC2_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DC2_SRC_SEL_OFFSET;
            break;

        case MEM_BG_ASYNC0:
            fs_disp_flow1 &= ~FS_DP_ASYNC0_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DP_ASYNC0_SRC_SEL_OFFSET;
            break;

        case MEM_FG_ASYNC0:
            fs_disp_flow1 &= ~FS_DP_ASYNC1_SRC_SEL_MASK;
            fs_disp_flow1 |= disp_src_sel[IPU_CHAN_ID(src_ch)] << FS_DP_ASYNC1_SRC_SEL_OFFSET;
            break;

        case MEM_VDI_MEM:
            fs_proc_flow1 &= ~FS_VDI_SRC_SEL_MASK;

            if (MEM_VDOA_MEM == src_ch) {
                fs_proc_flow1 |= FS_VDI_SRC_SEL_VDOA;
            } else {
                retval = VMM_ERR_INVALID;
                goto err;
            }

            break;

        default:
            retval = VMM_ERR_INVALID;
            goto err;
    }

    ipu_cm_write(ipu, fs_proc_flow1, IPU_FS_PROC_FLOW1);
    ipu_cm_write(ipu, fs_proc_flow2, IPU_FS_PROC_FLOW2);
    ipu_cm_write(ipu, fs_proc_flow3, IPU_FS_PROC_FLOW3);
    ipu_cm_write(ipu, fs_disp_flow1, IPU_FS_DISP_FLOW1);

err:
    mutex_unlock(&ipu->mutex_lock);
    return retval;
}

VMM_ERR_XPORT_SYMBOL(ipu_link_channels);

/**
 * @brief 解除两个逻辑通道之间的帧同步链接
 *
 * @details 与 ipu_link_channels() 对应，按源通道清掉 IPU_FS_PROC_FLOW2/3 中
 *          的目的选择字段，按目的通道清掉 IPU_FS_PROC_FLOW1 或
 *          IPU_FS_DISP_FLOW1 中的源选择字段，然后把四个寄存器写回。
 *          任一通道不在支持的组合内时返回 VMM_ERR_INVALID 且不写寄存器。
 *
 * @param[in] ipu IPU 实例
 * @param[in] src_ch 源通道
 * @param[in] dest_ch 目的通道
 *
 * @return 成功返回 0，组合非法返回 VMM_ERR_INVALID
 */
int32_t ipu_unlink_channels(struct ipu_soc *ipu, ipu_channel_t src_ch, ipu_channel_t dest_ch)
{
    int      retval = 0;
    uint32_t fs_proc_flow1;
    uint32_t fs_proc_flow2;
    uint32_t fs_proc_flow3;
    uint32_t fs_disp_flow1;

    mutex_lock(&ipu->mutex_lock);

    fs_proc_flow1 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW1);
    fs_proc_flow2 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW2);
    fs_proc_flow3 = ipu_cm_read(ipu, IPU_FS_PROC_FLOW3);
    fs_disp_flow1 = ipu_cm_read(ipu, IPU_FS_DISP_FLOW1);

    switch (src_ch) {
        case CSI_MEM0:
            fs_proc_flow3 &= ~FS_SMFC0_DEST_SEL_MASK;
            break;

        case CSI_MEM1:
            fs_proc_flow3 &= ~FS_SMFC1_DEST_SEL_MASK;
            break;

        case CSI_MEM2:
            fs_proc_flow3 &= ~FS_SMFC2_DEST_SEL_MASK;
            break;

        case CSI_MEM3:
            fs_proc_flow3 &= ~FS_SMFC3_DEST_SEL_MASK;
            break;

        case CSI_PRP_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_DEST_SEL_MASK;
            break;

        case CSI_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            break;

        case MEM_PP_MEM:
            fs_proc_flow2 &= ~FS_PP_DEST_SEL_MASK;
            break;

        case MEM_ROT_PP_MEM:
            fs_proc_flow2 &= ~FS_PP_ROT_DEST_SEL_MASK;
            break;

        case MEM_PRP_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_DEST_SEL_MASK;
            break;

        case MEM_ROT_ENC_MEM:
            fs_proc_flow2 &= ~FS_PRPENC_ROT_DEST_SEL_MASK;
            break;

        case MEM_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            break;

        case MEM_VDI_PRP_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_DEST_SEL_MASK;
            break;

        case MEM_ROT_VF_MEM:
            fs_proc_flow2 &= ~FS_PRPVF_ROT_DEST_SEL_MASK;
            break;

        case MEM_VDOA_MEM:
            fs_proc_flow3 &= ~FS_VDOA_DEST_SEL_MASK;
            break;

        default:
            retval = VMM_ERR_INVALID;
            goto err;
    }

    switch (dest_ch) {
        case MEM_PP_MEM:
            fs_proc_flow1 &= ~FS_PP_SRC_SEL_MASK;
            break;

        case MEM_ROT_PP_MEM:
            fs_proc_flow1 &= ~FS_PP_ROT_SRC_SEL_MASK;
            break;

        case MEM_PRP_ENC_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            break;

        case MEM_ROT_ENC_MEM:
            fs_proc_flow1 &= ~FS_PRPENC_ROT_SRC_SEL_MASK;
            break;

        case MEM_PRP_VF_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            break;

        case MEM_VDI_PRP_VF_MEM:
            fs_proc_flow1 &= ~FS_PRP_SRC_SEL_MASK;
            break;

        case MEM_ROT_VF_MEM:
            fs_proc_flow1 &= ~FS_PRPVF_ROT_SRC_SEL_MASK;
            break;

        case MEM_DC_SYNC:
            fs_disp_flow1 &= ~FS_DC1_SRC_SEL_MASK;
            break;

        case MEM_BG_SYNC:
            fs_disp_flow1 &= ~FS_DP_SYNC0_SRC_SEL_MASK;
            break;

        case MEM_FG_SYNC:
            fs_disp_flow1 &= ~FS_DP_SYNC1_SRC_SEL_MASK;
            break;

        case MEM_DC_ASYNC:
            fs_disp_flow1 &= ~FS_DC2_SRC_SEL_MASK;
            break;

        case MEM_BG_ASYNC0:
            fs_disp_flow1 &= ~FS_DP_ASYNC0_SRC_SEL_MASK;
            break;

        case MEM_FG_ASYNC0:
            fs_disp_flow1 &= ~FS_DP_ASYNC1_SRC_SEL_MASK;
            break;

        case MEM_VDI_MEM:
            fs_proc_flow1 &= ~FS_VDI_SRC_SEL_MASK;
            break;

        default:
            retval = VMM_ERR_INVALID;
            goto err;
    }

    ipu_cm_write(ipu, fs_proc_flow1, IPU_FS_PROC_FLOW1);
    ipu_cm_write(ipu, fs_proc_flow2, IPU_FS_PROC_FLOW2);
    ipu_cm_write(ipu, fs_proc_flow3, IPU_FS_PROC_FLOW3);
    ipu_cm_write(ipu, fs_disp_flow1, IPU_FS_DISP_FLOW1);

err:
    mutex_unlock(&ipu->mutex_lock);
    return retval;
}

VMM_ERR_XPORT_SYMBOL(ipu_unlink_channels);

/**
 * @brief 查询逻辑通道的 DMA 是否处于使能状态
 *
 * @details 分别读取输入与输出 DMA 通道在 IDMAC_CHA_EN 中的掩码位，
 *          任一置位即认为通道忙。注意这里判断的是“已使能”，而不是
 *          IDMAC_CHA_BUSY 中的实时忙状态。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 *
 * @return 使能返回 1，未使能返回 0
 */
int32_t ipu_is_channel_busy(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t reg;
    uint32_t in_dma;
    uint32_t out_dma;

    out_dma = channel_2_dma(channel, IPU_OUTPUT_BUFFER);
    in_dma  = channel_2_dma(channel, IPU_VIDEO_IN_BUFFER);

    reg     = ipu_idmac_read(ipu, IDMAC_CHA_EN(in_dma));

    if (reg & idma_mask(in_dma)) {
        return 1;
    }

    reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(out_dma));

    if (reg & idma_mask(out_dma)) {
        return 1;
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_is_channel_busy);

/**
 * @brief 使能一个已初始化的逻辑通道
 *
 * @details 通道已在使能集合中时打印警告并返回 VMM_ERR_ACCESS。随后根据
 *          DI、DP、DC、DMFC、IC、VDI、ROT、SMFC 的使用计数重新置位
 *          IPU_CONF 中的相应使能位并写回；使能输入、输出 DMA 通道；
 *          图形合成通道按第二通道标记使能图形输入 DMA；需要独立 alpha 时
 *          使能 alpha 输入 DMA 并置 IDMAC_SEP_ALPHA（PP/PRP VF 用图形通道
 *          位，BG/FG 用输入通道位）；同步显示通道再使能水印并调用
 *          _ipu_dp_dc_enable() 启动 DP/DC；IC/IRT/VDI 相关通道调用
 *          _ipu_ic_enable_task() 启动 IC 任务；最后置位通道使能标记。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 *
 * @return 成功返回 0，重复使能返回 VMM_ERR_ACCESS
 */
int32_t ipu_enable_channel(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t reg;
    uint32_t ipu_conf;
    uint32_t in_dma;
    uint32_t out_dma;
    uint32_t sec_dma;
    uint32_t thrd_dma;

    mutex_lock(&ipu->mutex_lock);

    if (ipu->channel_enable_mask & (1L << IPU_CHAN_ID(channel))) {
        dev_err(ipu->dev, "Warning: channel already enabled %d\n", IPU_CHAN_ID(channel));
        mutex_unlock(&ipu->mutex_lock);
        return VMM_ERR_ACCESS;
    }

    /* Get input and output dma channels */
    out_dma  = channel_2_dma(channel, IPU_OUTPUT_BUFFER);
    in_dma   = channel_2_dma(channel, IPU_VIDEO_IN_BUFFER);

    ipu_conf = ipu_cm_read(ipu, IPU_CONF);

    if (ipu->di_use_count[0] > 0) {
        ipu_conf |= IPU_CONF_DI0_EN;
    }

    if (ipu->di_use_count[1] > 0) {
        ipu_conf |= IPU_CONF_DI1_EN;
    }

    if (ipu->dp_use_count > 0) {
        ipu_conf |= IPU_CONF_DP_EN;
    }

    if (ipu->dc_use_count > 0) {
        ipu_conf |= IPU_CONF_DC_EN;
    }

    if (ipu->dmfc_use_count > 0) {
        ipu_conf |= IPU_CONF_DMFC_EN;
    }

    if (ipu->ic_use_count > 0) {
        ipu_conf |= IPU_CONF_IC_EN;
    }

    if (ipu->vdi_use_count > 0) {
        ipu_conf |= IPU_CONF_ISP_EN;
        ipu_conf |= IPU_CONF_VDI_EN;
        ipu_conf |= IPU_CONF_IC_INPUT;
    }

    if (ipu->rot_use_count > 0) {
        ipu_conf |= IPU_CONF_ROT_EN;
    }

    if (ipu->smfc_use_count > 0) {
        ipu_conf |= IPU_CONF_SMFC_EN;
    }

    ipu_cm_write(ipu, ipu_conf, IPU_CONF);

    if (idma_is_valid(in_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(in_dma));
        ipu_idmac_write(ipu, reg | idma_mask(in_dma), IDMAC_CHA_EN(in_dma));
    }

    if (idma_is_valid(out_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(out_dma));
        ipu_idmac_write(ipu, reg | idma_mask(out_dma), IDMAC_CHA_EN(out_dma));
    }

    if ((ipu->sec_chan_en[IPU_CHAN_ID(channel)]) && ((channel == MEM_PP_MEM) || (channel == MEM_PRP_VF_MEM) || (channel == MEM_VDI_PRP_VF_MEM))) {
        sec_dma = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
        reg     = ipu_idmac_read(ipu, IDMAC_CHA_EN(sec_dma));
        ipu_idmac_write(ipu, reg | idma_mask(sec_dma), IDMAC_CHA_EN(sec_dma));
    }

    if ((ipu->thrd_chan_en[IPU_CHAN_ID(channel)]) && ((channel == MEM_PP_MEM) || (channel == MEM_PRP_VF_MEM))) {
        thrd_dma = channel_2_dma(channel, IPU_ALPHA_IN_BUFFER);
        reg      = ipu_idmac_read(ipu, IDMAC_CHA_EN(thrd_dma));
        ipu_idmac_write(ipu, reg | idma_mask(thrd_dma), IDMAC_CHA_EN(thrd_dma));

        sec_dma = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
        reg     = ipu_idmac_read(ipu, IDMAC_SEP_ALPHA);
        ipu_idmac_write(ipu, reg | idma_mask(sec_dma), IDMAC_SEP_ALPHA);
    } else if ((ipu->thrd_chan_en[IPU_CHAN_ID(channel)]) && ((channel == MEM_BG_SYNC) || (channel == MEM_FG_SYNC))) {
        thrd_dma = channel_2_dma(channel, IPU_ALPHA_IN_BUFFER);
        reg      = ipu_idmac_read(ipu, IDMAC_CHA_EN(thrd_dma));
        ipu_idmac_write(ipu, reg | idma_mask(thrd_dma), IDMAC_CHA_EN(thrd_dma));
        reg = ipu_idmac_read(ipu, IDMAC_SEP_ALPHA);
        ipu_idmac_write(ipu, reg | idma_mask(in_dma), IDMAC_SEP_ALPHA);
    }

    if ((channel == MEM_DC_SYNC) || (channel == MEM_BG_SYNC) || (channel == MEM_FG_SYNC)) {
        reg = ipu_idmac_read(ipu, IDMAC_WM_EN(in_dma));
        ipu_idmac_write(ipu, reg | idma_mask(in_dma), IDMAC_WM_EN(in_dma));

        _ipu_dp_dc_enable(ipu, channel);
    }

    if (_ipu_is_ic_chan(in_dma) || _ipu_is_ic_chan(out_dma) || _ipu_is_irt_chan(in_dma) || _ipu_is_irt_chan(out_dma) ||
        _ipu_is_vdi_out_chan(out_dma)) {
        _ipu_ic_enable_task(ipu, channel);
    }

    ipu->channel_enable_mask |= 1L << IPU_CHAN_ID(channel);

    mutex_unlock(&ipu->mutex_lock);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_enable_channel);

/**
 * @brief 查询通道指定缓冲区是否已就绪
 *
 * @details 在就绪寄存器自旋锁保护下读取对应 BUFx_RDY 寄存器的通道掩码位。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] bufNum 缓冲编号
 *
 * @return 已就绪返回 1，未就绪返回 0，无对应 DMA 通道返回 VMM_ERR_INVALID
 */
int32_t ipu_check_buffer_ready(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t bufNum)
{
    uint32_t dma_chan = channel_2_dma(channel, type);
    uint32_t reg;
    uint64_t lock_flags;

    if (dma_chan == IDMA_CHAN_INVALID) {
        return VMM_ERR_INVALID;
    }

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    if (bufNum == 0) {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF0_RDY(dma_chan));
    } else if (bufNum == 1) {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF1_RDY(dma_chan));
    } else {
        reg = ipu_cm_read(ipu, IPU_CHA_BUF2_RDY(dma_chan));
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    if (reg & idma_mask(dma_chan)) {
        return 1;
    } else {
        return 0;
    }
}

VMM_ERR_XPORT_SYMBOL(ipu_check_buffer_ready);

/**
 * @brief 清除通道指定缓冲区的就绪位（不加锁版本）
 *
 * @details 该寄存器为写 1 清零：先向 IPU_GPR 写入 0xF0300000 打开清除通路，
 *          再向对应 BUFx_RDY 寄存器写通道掩码，最后把 IPU_GPR 清 0 关闭通路。
 *          调用者需自行持有就绪寄存器锁。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] bufNum 缓冲编号
 */
void _ipu_clear_buffer_ready(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t bufNum)
{
    uint32_t dma_ch = channel_2_dma(channel, type);

    if (!idma_is_valid(dma_ch)) {
        return;
    }

    ipu_cm_write(ipu, 0xF0300000, IPU_GPR); /* write one to clear */

    if (bufNum == 0) {
        ipu_cm_write(ipu, idma_mask(dma_ch), IPU_CHA_BUF0_RDY(dma_ch));
    } else if (bufNum == 1) {
        ipu_cm_write(ipu, idma_mask(dma_ch), IPU_CHA_BUF1_RDY(dma_ch));
    } else {
        ipu_cm_write(ipu, idma_mask(dma_ch), IPU_CHA_BUF2_RDY(dma_ch));
    }

    ipu_cm_write(ipu, 0x0, IPU_GPR); /* write one to set */
}

/**
 * @brief 清除通道指定缓冲区的就绪位
 *
 * @details 在 ipu->rdy_reg_spin_lock 保护下调用 _ipu_clear_buffer_ready()，
 *          适用于中断上下文或其他不能加互斥锁的场合。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 * @param[in] bufNum 缓冲编号
 */

void ipu_clear_buffer_ready(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type, uint32_t bufNum)
{
    uint64_t lock_flags;

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);
    _ipu_clear_buffer_ready(ipu, channel, type, bufNum);
    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);
}

VMM_ERR_XPORT_SYMBOL(ipu_clear_buffer_ready);

/**
 * @brief 停止并关闭一个逻辑通道
 *
 * @details 通道未使能时返回 VMM_ERR_ACCESS；输入与输出 DMA 都已关闭时返回
 *          VMM_ERR_INVALID。确定第二、第三（图形/alpha）通道后分两种情况：
 *          - DC/DP 同步通道：FG 先保存窗口位置并挪到 (0,0)，调用
 *            _ipu_dp_dc_disable() 关 DP/DC；FG 还要等 BG 的帧结束中断，
 *            最多 50 毫秒，避免出现 NFB4EOF 错误；
 *          - 其他通道：wait_for_stop 为真、且不是 SMFC 或 CSI 到 IC 通道时，
 *            轮询 IDMAC_CHA_BUSY，选中正在忙的通道后等其状态位，单次最长
 *            50000 微秒，超时打印寄存器快照并强行继续。
 *          随后清除同步通道的水印使能、停止 IC 任务、关闭输入/输出/第二/
 *          第三 DMA 通道并复位各自当前缓冲指针、按通道类型清除
 *          IDMAC_SEP_ALPHA、恢复 FG 窗口位置、在自旋锁内清除各缓冲就绪位，
 *          最后清除通道使能标记。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] wait_for_stop 是否等待当前帧结束再关闭
 *
 * @return 成功返回 0，未使能返回 VMM_ERR_ACCESS，DMA 已关闭返回 VMM_ERR_INVALID
 */
int32_t ipu_disable_channel(struct ipu_soc *ipu, ipu_channel_t channel, bool wait_for_stop)
{
    uint32_t reg;
    uint32_t in_dma;
    uint32_t out_dma;
    uint32_t sec_dma  = NO_DMA;
    uint32_t thrd_dma = NO_DMA;
    int16_t  fg_pos_x, fg_pos_y;
    uint64_t lock_flags;

    mutex_lock(&ipu->mutex_lock);

    if ((ipu->channel_enable_mask & (1L << IPU_CHAN_ID(channel))) == 0) {
        dev_dbg(ipu->dev, "Channel already disabled %d\n", IPU_CHAN_ID(channel));
        mutex_unlock(&ipu->mutex_lock);
        return VMM_ERR_ACCESS;
    }

    /* Get input and output dma channels */
    out_dma = channel_2_dma(channel, IPU_OUTPUT_BUFFER);
    in_dma  = channel_2_dma(channel, IPU_VIDEO_IN_BUFFER);

    if ((idma_is_valid(in_dma) && !idma_is_set(ipu, IDMAC_CHA_EN, in_dma)) && (idma_is_valid(out_dma) && !idma_is_set(ipu, IDMAC_CHA_EN, out_dma))) {
        mutex_unlock(&ipu->mutex_lock);
        return VMM_ERR_INVALID;
    }

    if (ipu->sec_chan_en[IPU_CHAN_ID(channel)]) {
        sec_dma = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
    }

    if (ipu->thrd_chan_en[IPU_CHAN_ID(channel)]) {
        sec_dma  = channel_2_dma(channel, IPU_GRAPH_IN_BUFFER);
        thrd_dma = channel_2_dma(channel, IPU_ALPHA_IN_BUFFER);
    }

    if ((channel == MEM_BG_SYNC) || (channel == MEM_FG_SYNC) || (channel == MEM_DC_SYNC)) {
        if (channel == MEM_FG_SYNC) {
            _ipu_disp_get_window_pos(ipu, channel, &fg_pos_x, &fg_pos_y);
            _ipu_disp_set_window_pos(ipu, channel, 0, 0);
        }

        _ipu_dp_dc_disable(ipu, channel, false);

        /*
         * wait for BG channel EOF then disable FG-IDMAC,
         * it avoid FG NFB4EOF error.
         */
        if ((channel == MEM_FG_SYNC) && (ipu_is_channel_busy(ipu, MEM_BG_SYNC))) {
            int timeout = 50;

            ipu_cm_write(ipu, IPUIRQ_2_MASK(IPU_IRQ_BG_SYNC_EOF), IPUIRQ_2_STATREG(IPU_IRQ_BG_SYNC_EOF));

            while ((ipu_cm_read(ipu, IPUIRQ_2_STATREG(IPU_IRQ_BG_SYNC_EOF)) & IPUIRQ_2_MASK(IPU_IRQ_BG_SYNC_EOF)) == 0) {
                vmm_msleep(10);
                timeout -= 10;

                if (timeout <= 0) {
                    dev_err(ipu->dev, "warning: wait for bg sync eof timeout\n");
                    break;
                }
            }
        }
    } else if (wait_for_stop && !_ipu_is_smfc_chan(out_dma) && channel != CSI_PRP_VF_MEM && channel != CSI_PRP_ENC_MEM) {
        while (idma_is_set(ipu, IDMAC_CHA_BUSY, in_dma) || idma_is_set(ipu, IDMAC_CHA_BUSY, out_dma) ||
               (ipu->sec_chan_en[IPU_CHAN_ID(channel)] && idma_is_set(ipu, IDMAC_CHA_BUSY, sec_dma)) ||
               (ipu->thrd_chan_en[IPU_CHAN_ID(channel)] && idma_is_set(ipu, IDMAC_CHA_BUSY, thrd_dma))) {
            uint32_t irq     = 0xffffffff;
            int      timeout = 50000;

            if (idma_is_set(ipu, IDMAC_CHA_BUSY, out_dma)) {
                irq = out_dma;
            }

            if (ipu->sec_chan_en[IPU_CHAN_ID(channel)] && idma_is_set(ipu, IDMAC_CHA_BUSY, sec_dma)) {
                irq = sec_dma;
            }

            if (ipu->thrd_chan_en[IPU_CHAN_ID(channel)] && idma_is_set(ipu, IDMAC_CHA_BUSY, thrd_dma)) {
                irq = thrd_dma;
            }

            if (idma_is_set(ipu, IDMAC_CHA_BUSY, in_dma)) {
                irq = in_dma;
            }

            if (irq == 0xffffffff) {
                dev_dbg(ipu->dev, "warning: no channel busy, break\n");
                break;
            }

            ipu_cm_write(ipu, IPUIRQ_2_MASK(irq), IPUIRQ_2_STATREG(irq));

            dev_dbg(ipu->dev, "warning: channel %d busy, need wait\n", irq);

            while (((ipu_cm_read(ipu, IPUIRQ_2_STATREG(irq)) & IPUIRQ_2_MASK(irq)) == 0) && (idma_is_set(ipu, IDMAC_CHA_BUSY, irq))) {
                vmm_udelay(10);
                timeout -= 10;

                if (timeout <= 0) {
                    ipu_dump_registers(ipu);
                    dev_err(ipu->dev, "warning: disable ipu dma channel %d during its busy state\n", irq);
                    break;
                }
            }

            dev_dbg(ipu->dev, "wait_time:%d\n", 50000 - timeout);
        }
    }

    if ((channel == MEM_BG_SYNC) || (channel == MEM_FG_SYNC) || (channel == MEM_DC_SYNC)) {
        reg = ipu_idmac_read(ipu, IDMAC_WM_EN(in_dma));
        ipu_idmac_write(ipu, reg & ~idma_mask(in_dma), IDMAC_WM_EN(in_dma));
    }

    /* Disable IC task */
    if (_ipu_is_ic_chan(in_dma) || _ipu_is_ic_chan(out_dma) || _ipu_is_irt_chan(in_dma) || _ipu_is_irt_chan(out_dma) ||
        _ipu_is_vdi_out_chan(out_dma)) {
        _ipu_ic_disable_task(ipu, channel);
    }

    /* Disable DMA channel(s) */
    if (idma_is_valid(in_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(in_dma));
        ipu_idmac_write(ipu, reg & ~idma_mask(in_dma), IDMAC_CHA_EN(in_dma));
        ipu_cm_write(ipu, idma_mask(in_dma), IPU_CHA_CUR_BUF(in_dma));
        ipu_cm_write(ipu, tri_cur_buf_mask(in_dma), IPU_CHA_TRIPLE_CUR_BUF(in_dma));
    }

    if (idma_is_valid(out_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(out_dma));
        ipu_idmac_write(ipu, reg & ~idma_mask(out_dma), IDMAC_CHA_EN(out_dma));
        ipu_cm_write(ipu, idma_mask(out_dma), IPU_CHA_CUR_BUF(out_dma));
        ipu_cm_write(ipu, tri_cur_buf_mask(out_dma), IPU_CHA_TRIPLE_CUR_BUF(out_dma));
    }

    if (ipu->sec_chan_en[IPU_CHAN_ID(channel)] && idma_is_valid(sec_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(sec_dma));
        ipu_idmac_write(ipu, reg & ~idma_mask(sec_dma), IDMAC_CHA_EN(sec_dma));
        ipu_cm_write(ipu, idma_mask(sec_dma), IPU_CHA_CUR_BUF(sec_dma));
    }

    if (ipu->thrd_chan_en[IPU_CHAN_ID(channel)] && idma_is_valid(thrd_dma)) {
        reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(thrd_dma));
        ipu_idmac_write(ipu, reg & ~idma_mask(thrd_dma), IDMAC_CHA_EN(thrd_dma));

        if (channel == MEM_BG_SYNC || channel == MEM_FG_SYNC) {
            reg = ipu_idmac_read(ipu, IDMAC_SEP_ALPHA);
            ipu_idmac_write(ipu, reg & ~idma_mask(in_dma), IDMAC_SEP_ALPHA);
        } else {
            reg = ipu_idmac_read(ipu, IDMAC_SEP_ALPHA);
            ipu_idmac_write(ipu, reg & ~idma_mask(sec_dma), IDMAC_SEP_ALPHA);
        }

        ipu_cm_write(ipu, idma_mask(thrd_dma), IPU_CHA_CUR_BUF(thrd_dma));
    }

    if (channel == MEM_FG_SYNC) {
        _ipu_disp_set_window_pos(ipu, channel, fg_pos_x, fg_pos_y);
    }

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);

    /* Set channel buffers NOT to be ready */
    if (idma_is_valid(in_dma)) {
        _ipu_clear_buffer_ready(ipu, channel, IPU_VIDEO_IN_BUFFER, 0);
        _ipu_clear_buffer_ready(ipu, channel, IPU_VIDEO_IN_BUFFER, 1);
        _ipu_clear_buffer_ready(ipu, channel, IPU_VIDEO_IN_BUFFER, 2);
    }

    if (idma_is_valid(out_dma)) {
        _ipu_clear_buffer_ready(ipu, channel, IPU_OUTPUT_BUFFER, 0);
        _ipu_clear_buffer_ready(ipu, channel, IPU_OUTPUT_BUFFER, 1);
    }

    if (ipu->sec_chan_en[IPU_CHAN_ID(channel)] && idma_is_valid(sec_dma)) {
        _ipu_clear_buffer_ready(ipu, channel, IPU_GRAPH_IN_BUFFER, 0);
        _ipu_clear_buffer_ready(ipu, channel, IPU_GRAPH_IN_BUFFER, 1);
    }

    if (ipu->thrd_chan_en[IPU_CHAN_ID(channel)] && idma_is_valid(thrd_dma)) {
        _ipu_clear_buffer_ready(ipu, channel, IPU_ALPHA_IN_BUFFER, 0);
        _ipu_clear_buffer_ready(ipu, channel, IPU_ALPHA_IN_BUFFER, 1);
    }

    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    ipu->channel_enable_mask &= ~(1L << IPU_CHAN_ID(channel));

    mutex_unlock(&ipu->mutex_lock);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_disable_channel);

/**
 * @brief 通过通道句柄关闭通道
 *
 * @details 句柄为空或为错误指针时直接返回 0，否则转调
 *          ipu_disable_channel()。
 *
 * @param[in] ipu_chan 通道句柄
 * @param[in] wait_for_stop 是否等待当前帧结束再关闭
 *
 * @return 关闭结果，句柄无效时返回 0
 */

int32_t ipu_channel_disable(struct ipu_chan *ipu_chan, bool wait_for_stop)
{
    if (ipu_chan) {
        if (!VMM_IS_ERR_OR_NULL(ipu_chan)) {
            return ipu_disable_channel(ipu_chan->ipu, ipu_chan->channel, wait_for_stop);
        }
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_channel_disable);

/**
 * @brief 使能 CSI 接口
 *
 * @details CSI 编号大于 1 时报错。取用总线时钟并在锁内递增该 CSI 的使用
 *          计数，计数从 0 变 1 时置位 IPU_CONF 中对应的 CSI0/CSI1 使能位，
 *          最后释放时钟引用。
 *
 * @param[in] ipu IPU 实例
 * @param[in] csi CSI 编号（0 或 1）
 *
 * @return 成功返回 0，编号非法返回 VMM_ERR_INVALID
 */
int32_t ipu_enable_csi(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t reg;

    if (csi > 1) {
        dev_err(ipu->dev, "Wrong csi num_%d\n", csi);
        return VMM_ERR_INVALID;
    }

    _ipu_get(ipu);
    mutex_lock(&ipu->mutex_lock);
    ipu->csi_use_count[csi]++;

    if (ipu->csi_use_count[csi] == 1) {
        reg = ipu_cm_read(ipu, IPU_CONF);

        if (csi == 0) {
            ipu_cm_write(ipu, reg | IPU_CONF_CSI0_EN, IPU_CONF);
        } else {
            ipu_cm_write(ipu, reg | IPU_CONF_CSI1_EN, IPU_CONF);
        }
    }

    mutex_unlock(&ipu->mutex_lock);
    _ipu_put(ipu);
    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_enable_csi);

/**
 * @brief 关闭 CSI 接口
 *
 * @details CSI 编号大于 1 时报错。取用总线时钟并在锁内递减该 CSI 的使用
 *          计数，计数归零时先等待该 CSI 对应的通道帧结束，再清除 IPU_CONF
 *          中的使能位，最后释放时钟引用。
 *
 * @param[in] ipu IPU 实例
 * @param[in] csi CSI 编号（0 或 1）
 *
 * @return 成功返回 0，编号非法返回 VMM_ERR_INVALID
 */
int32_t ipu_disable_csi(struct ipu_soc *ipu, uint32_t csi)
{
    uint32_t reg;

    if (csi > 1) {
        dev_err(ipu->dev, "Wrong csi num_%d\n", csi);
        return VMM_ERR_INVALID;
    }

    _ipu_get(ipu);
    mutex_lock(&ipu->mutex_lock);
    ipu->csi_use_count[csi]--;

    if (ipu->csi_use_count[csi] == 0) {
        _ipu_csi_wait4eof(ipu, ipu->csi_channel[csi]);
        reg = ipu_cm_read(ipu, IPU_CONF);

        if (csi == 0) {
            ipu_cm_write(ipu, reg & ~IPU_CONF_CSI0_EN, IPU_CONF);
        } else {
            ipu_cm_write(ipu, reg & ~IPU_CONF_CSI1_EN, IPU_CONF);
        }
    }

    mutex_unlock(&ipu->mutex_lock);
    _ipu_put(ipu);
    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_disable_csi);

#if 0
/**
 * @brief IPU 同步（帧结束）中断总处理函数
 *
 * @details 依次读取同步中断寄存器组（1 到 4、7、8、11 到 15）的状态与使能，
 *          相与后写回状态寄存器应答。对每个置位的中断位换算成全局中断号，
 *          调用注册在 irq_list 中的处理函数并汇总返回值；若该中断登记了
 *          IPU_IRQF_ONESHOT 标志，则同时清除其使能位。整个处理过程由
 *          int_reg_spin_lock 保护并关闭中断。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] desc IPU 实例
 *
 * @return 各子处理函数返回值的按位或；无处理函数认领时可能为 IRQ_NONE
 */

static vmm_irq_return_t ipu_sync_irq_handler(int irq, void *desc)
{
    struct ipu_soc *ipu = desc;
    int i;
    uint32_t line, bit, int_stat, int_ctrl;
    vmm_irq_return_t result = IRQ_NONE;
    const int int_reg[] = { 1, 2, 3, 4, 11, 12, 13, 14, 15, 0 };

    spin_lock(&ipu->int_reg_spin_lock);

    for (i = 0; int_reg[i] != 0; i++) {
        int_stat = ipu_cm_read(ipu, IPU_INT_STAT(int_reg[i]));
        int_ctrl = ipu_cm_read(ipu, IPU_INT_CTRL(int_reg[i]));
        int_stat &= int_ctrl;
        ipu_cm_write(ipu, int_stat, IPU_INT_STAT(int_reg[i]));

        while ((line = ffs(int_stat)) != 0) {
            bit = --line;
            int_stat &= ~(1UL << line);
            line += (int_reg[i] - 1) * 32;
            result |=
                ipu->irq_list[line].handler(line,
                                            ipu->irq_list[line].
                                            dev_id);

            if (ipu->irq_list[line].flags & IPU_IRQF_ONESHOT) {
                int_ctrl &= ~(1UL << bit);
                ipu_cm_write(ipu, int_ctrl,
                             IPU_INT_CTRL(int_reg[i]));
            }
        }
    }

    spin_unlock(&ipu->int_reg_spin_lock);

    return result;
}

/**
 * @brief IPU 错误中断总处理函数
 *
 * @details 依次读取错误中断寄存器组（5、6、9、10）的状态与使能并相与，
 *          有置位时写回状态寄存器应答、打印寄存器值与组号，并清除对应的
 *          使能位，使同一错误只上报一次。整个过程由 int_reg_spin_lock 保护。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] desc IPU 实例
 *
 * @return IRQ_HANDLED
 */

static vmm_irq_return_t ipu_err_irq_handler(int irq, void *desc)
{
    struct ipu_soc *ipu = desc;
    int i;
    uint32_t int_stat;
    const int err_reg[] = { 5, 6, 9, 10, 0 };

    spin_lock(&ipu->int_reg_spin_lock);

    for (i = 0; err_reg[i] != 0; i++) {
        int_stat = ipu_cm_read(ipu, IPU_INT_STAT(err_reg[i]));
        int_stat &= ipu_cm_read(ipu, IPU_INT_CTRL(err_reg[i]));

        if (int_stat) {
            ipu_cm_write(ipu, int_stat, IPU_INT_STAT(err_reg[i]));
            dev_warn(ipu->dev,
                     "IPU Warning - IPU_INT_STAT_%d = 0x%08X\n",
                     err_reg[i], int_stat);
            /* Disable interrupts so we only get error once */
            int_stat = ipu_cm_read(ipu, IPU_INT_CTRL(err_reg[i])) &
                       ~int_stat;
            ipu_cm_write(ipu, int_stat, IPU_INT_CTRL(err_reg[i]));
        }
    }

    spin_unlock(&ipu->int_reg_spin_lock);

    return IRQ_HANDLED;
}
#endif /* 0 */

/**
 * @brief 使能 IPU 内部的一条中断线
 *
 * @details 取用总线时钟后在 int_reg_spin_lock 保护下操作中断控制寄存器。
 *          若该中断属于同步中断组而尚无处理函数注册，则报错并返回
 *          VMM_ERR_ACCESS；错误中断不检查处理函数，因为错误中断只做打印。
 *          检查通过后置位对应控制掩码，最后释放时钟引用。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 *
 * @return 成功返回 0，同步中断缺少处理函数返回 VMM_ERR_ACCESS
 */
int ipu_enable_irq(struct ipu_soc *ipu, uint32_t irq)
{
    uint32_t reg;
    uint64_t lock_flags;
    int      ret = 0;

    _ipu_get(ipu);

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);

    /*
     * Check sync interrupt handler only, since we do nothing for
     * error interrupts but than print out register values in the
     * error interrupt source handler.
     */
    if (_ipu_is_sync_irq(irq) && (ipu->irq_list[irq].handler == NULL)) {
        dev_err(
            ipu->dev,
            "handler hasn't been registered on sync "
            "irq %d\n",
            irq);
        ret = VMM_ERR_ACCESS;
        goto out;
    }

    reg = ipu_cm_read(ipu, IPUIRQ_2_CTRLREG(irq));
    reg |= IPUIRQ_2_MASK(irq);
    ipu_cm_write(ipu, reg, IPUIRQ_2_CTRLREG(irq));
out:
    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_enable_irq);

/**
 * @brief 关闭 IPU 内部的一条中断线
 *
 * @details 取用总线时钟后在 int_reg_spin_lock 保护下清除该中断的控制掩码，
 *          最后释放时钟引用。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 */
void ipu_disable_irq(struct ipu_soc *ipu, uint32_t irq)
{
    uint32_t reg;
    uint64_t lock_flags;

    _ipu_get(ipu);

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);

    reg = ipu_cm_read(ipu, IPUIRQ_2_CTRLREG(irq));
    reg &= ~IPUIRQ_2_MASK(irq);
    ipu_cm_write(ipu, reg, IPUIRQ_2_CTRLREG(irq));

    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);
}

VMM_ERR_XPORT_SYMBOL(ipu_disable_irq);

/**
 * @brief 清除 IPU 内部中断线的挂起状态
 *
 * @details 该状态寄存器为写 1 清零：向状态寄存器写入该中断对应的掩码，
 *          操作在 int_reg_spin_lock 保护下完成。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 */
void ipu_clear_irq(struct ipu_soc *ipu, uint32_t irq)
{
    uint64_t lock_flags;

    _ipu_get(ipu);

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);

    ipu_cm_write(ipu, IPUIRQ_2_MASK(irq), IPUIRQ_2_STATREG(irq));

    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);
}

VMM_ERR_XPORT_SYMBOL(ipu_clear_irq);

/**
 * @brief 查询 IPU 内部中断线是否处于挂起状态
 *
 * @details 在 int_reg_spin_lock 保护下读取状态寄存器，判断该中断的掩码位。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 *
 * @return 挂起返回 true，未挂起返回 false
 */
bool ipu_get_irq_status(struct ipu_soc *ipu, uint32_t irq)
{
    uint32_t reg;
    uint64_t lock_flags;

    _ipu_get(ipu);

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);
    reg = ipu_cm_read(ipu, IPUIRQ_2_STATREG(irq));
    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);

    if (reg & IPUIRQ_2_MASK(irq)) {
        return true;
    } else {
        return false;
    }
}

VMM_ERR_XPORT_SYMBOL(ipu_get_irq_status);

/**
 * @brief 为 IPU 内部中断线注册处理函数并使能该中断
 *
 * @details 中断号必须小于 IPU_IRQ_COUNT（否则 BUG_ON）。取用总线时钟后在
 *          int_reg_spin_lock 保护下检查：该中断已注册处理函数时返回
 *          VMM_ERR_INVALID；属于同步中断组但处理函数为空时同样返回
 *          VMM_ERR_INVALID。登记处理函数、标志、私有数据与名称后，
 *          先清除一次历史挂起状态，再置位控制掩码使能中断。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 * @param[in] handler 中断处理函数
 * @param[in] irq_flags 中断标志（当前仅保存，用于 ONESHOT 判断）
 * @param[in] devname 注册者名称
 * @param[in] dev_id 传给处理函数的私有数据
 *
 * @return 成功返回 0，重复注册或缺少处理函数返回 VMM_ERR_INVALID
 */
int ipu_request_irq(
    struct ipu_soc *ipu, uint32_t irq, vmm_irq_return_t (*handler)(int, void *), uint32_t irq_flags, const char *devname, void *dev_id)
{
    uint32_t reg;
    uint64_t lock_flags;
    int      ret = 0;

    BUG_ON(irq >= IPU_IRQ_COUNT);

    _ipu_get(ipu);

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);

    if (ipu->irq_list[irq].handler != NULL) {
        dev_err(ipu->dev, "handler already installed on irq %d\n", irq);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    /*
     * Check sync interrupt handler only, since we do nothing for
     * error interrupts but than print out register values in the
     * error interrupt source handler.
     */
    if (_ipu_is_sync_irq(irq) && (handler == NULL)) {
        dev_err(ipu->dev, "handler is NULL for sync irq %d\n", irq);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    ipu->irq_list[irq].handler = handler;
    ipu->irq_list[irq].flags   = irq_flags;
    ipu->irq_list[irq].dev_id  = dev_id;
    ipu->irq_list[irq].name    = devname;

    /* clear irq stat for previous use */
    ipu_cm_write(ipu, IPUIRQ_2_MASK(irq), IPUIRQ_2_STATREG(irq));
    /* enable the interrupt */
    reg = ipu_cm_read(ipu, IPUIRQ_2_CTRLREG(irq));
    reg |= IPUIRQ_2_MASK(irq);
    ipu_cm_write(ipu, reg, IPUIRQ_2_CTRLREG(irq));
out:
    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(ipu_request_irq);

/**
 * @brief 注销 IPU 内部中断线的处理函数
 *
 * @details 先取用总线时钟，校验登记时的私有数据与 dev_id 一致；一致时在
 *          int_reg_spin_lock 保护下清除控制掩码、清空该中断的登记项，
 *          最后释放时钟引用。
 *
 * @param[in] ipu IPU 实例
 * @param[in] irq IPU 内部中断号
 * @param[in] dev_id 注册时传入的私有数据，必须与登记值一致
 *
 * @note dev_id 不匹配时函数直接返回，跳过了末尾的 _ipu_put()，
 *       会泄漏一次总线时钟引用。属代码现状，本批仅登记不改。
 */
void ipu_free_irq(struct ipu_soc *ipu, uint32_t irq, void *dev_id)
{
    uint32_t reg;
    uint64_t lock_flags;

    _ipu_get(ipu);

    if (ipu->irq_list[irq].dev_id != dev_id) {
        return;
    }

    spin_lock_irq_save(&ipu->int_reg_spin_lock, lock_flags);

    /* disable the interrupt */
    reg = ipu_cm_read(ipu, IPUIRQ_2_CTRLREG(irq));
    reg &= ~IPUIRQ_2_MASK(irq);
    ipu_cm_write(ipu, reg, IPUIRQ_2_CTRLREG(irq));
    memset(&ipu->irq_list[irq], 0, sizeof(ipu->irq_list[irq]));

    spin_unlock_irq_restore(&ipu->int_reg_spin_lock, lock_flags);

    _ipu_put(ipu);
}

VMM_ERR_XPORT_SYMBOL(ipu_free_irq);

/**
 * @brief 查询通道当前正在使用的缓冲区编号
 *
 * @details 三缓冲模式下读取 IPU_CHA_TRIPLE_CUR_BUF，取出该通道对应的 2 位
 *          字段得到 0 到 2 的编号；双缓冲或单缓冲模式下读取
 *          IPU_CHA_CUR_BUF，掩码置位为 1、清零为 0。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 * @param[in] type 缓冲类型
 *
 * @return 当前缓冲编号，无对应 DMA 通道时返回 VMM_ERR_INVALID
 */

uint32_t ipu_get_cur_buffer_idx(struct ipu_soc *ipu, ipu_channel_t channel, ipu_buffer_t type)
{
    uint32_t reg, dma_chan;

    dma_chan = channel_2_dma(channel, type);

    if (!idma_is_valid(dma_chan)) {
        return VMM_ERR_INVALID;
    }

    reg = ipu_cm_read(ipu, IPU_CHA_TRB_MODE_SEL(dma_chan));

    if ((reg & idma_mask(dma_chan)) && _ipu_is_trb_chan(dma_chan)) {
        reg = ipu_cm_read(ipu, IPU_CHA_TRIPLE_CUR_BUF(dma_chan));
        return (reg & tri_cur_buf_mask(dma_chan)) >> tri_cur_buf_shift(dma_chan);
    } else {
        reg = ipu_cm_read(ipu, IPU_CHA_CUR_BUF(dma_chan));

        if (reg & idma_mask(dma_chan)) {
            return 1;
        } else {
            return 0;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(ipu_get_cur_buffer_idx);

/**
 * @brief 从处理任务状态寄存器中取出通道的任务状态
 *
 * @details 读取 IPU_PROC_TASK_STAT，按通道类型选择对应的状态字段
 *          （VF、VF 旋转、编码、编码旋转、PP、PP 旋转）并右移到最低位；
 *          不在此表中的通道一律返回 TASK_STAT_IDLE。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 *
 * @return 状态字段值（TASK_STAT_IDLE 等）
 */

uint32_t _ipu_channel_status(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t stat          = 0;
    uint32_t task_stat_reg = ipu_cm_read(ipu, IPU_PROC_TASK_STAT);

    switch (channel) {
        case MEM_PRP_VF_MEM:
            stat = (task_stat_reg & TSTAT_VF_MASK) >> TSTAT_VF_OFFSET;
            break;

        case MEM_VDI_PRP_VF_MEM:
            stat = (task_stat_reg & TSTAT_VF_MASK) >> TSTAT_VF_OFFSET;
            break;

        case MEM_ROT_VF_MEM:
            stat = (task_stat_reg & TSTAT_VF_ROT_MASK) >> TSTAT_VF_ROT_OFFSET;
            break;

        case MEM_PRP_ENC_MEM:
            stat = (task_stat_reg & TSTAT_ENC_MASK) >> TSTAT_ENC_OFFSET;
            break;

        case MEM_ROT_ENC_MEM:
            stat = (task_stat_reg & TSTAT_ENC_ROT_MASK) >> TSTAT_ENC_ROT_OFFSET;
            break;

        case MEM_PP_MEM:
            stat = (task_stat_reg & TSTAT_PP_MASK) >> TSTAT_PP_OFFSET;
            break;

        case MEM_ROT_PP_MEM:
            stat = (task_stat_reg & TSTAT_PP_ROT_MASK) >> TSTAT_PP_ROT_OFFSET;
            break;

        default:
            stat = TASK_STAT_IDLE;
            break;
    }

    return stat;
}

/**
 * @brief 查询逻辑通道是否正在工作
 *
 * @details 取用总线时钟，在 ipu->mutex_lock 保护下调用 ipu_is_channel_busy()
 *          读取 DMA 使能状态，随后释放锁与时钟，并打印调试信息。
 *
 * @param[in] ipu IPU 实例
 * @param[in] channel 逻辑通道号
 *
 * @return 1 表示忙，0 表示空闲
 */
uint32_t ipu_channel_status(struct ipu_soc *ipu, ipu_channel_t channel)
{
    uint32_t dma_status;

    _ipu_get(ipu);
    mutex_lock(&ipu->mutex_lock);
    dma_status = ipu_is_channel_busy(ipu, channel);
    mutex_unlock(&ipu->mutex_lock);
    _ipu_put(ipu);

    dev_dbg(ipu->dev, "%s, dma_status:%d.\n", __func__, dma_status);

    return dma_status;
}

VMM_ERR_XPORT_SYMBOL(ipu_channel_status);

/**
 * @brief 把显示输出从源通道切换到目的通道
 *
 * @details 在 ipu->mutex_lock 保护下先使能目的通道的输入 DMA 并置位其通道
 *          使能标记；再以等待方式关闭源通道的 DP/DC；随后关闭源通道输入
 *          DMA、复位其当前缓冲与三缓冲指针、清除使能标记，并在就绪寄存器
 *          锁内清除源通道三个输入缓冲的就绪位。注释说明该流程用于 DP/DC
 *          的无缝切换。
 *
 * @param[in] ipu IPU 实例
 * @param[in] from_ch 源逻辑通道
 * @param[in] to_ch 目的逻辑通道
 *
 * @return 恒为 0
 */

int32_t ipu_swap_channel(struct ipu_soc *ipu, ipu_channel_t from_ch, ipu_channel_t to_ch)
{
    uint32_t reg;
    uint64_t lock_flags;
    int      from_dma = channel_2_dma(from_ch, IPU_INPUT_BUFFER);
    int      to_dma   = channel_2_dma(to_ch, IPU_INPUT_BUFFER);

    mutex_lock(&ipu->mutex_lock);

    /* enable target channel */
    reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(to_dma));
    ipu_idmac_write(ipu, reg | idma_mask(to_dma), IDMAC_CHA_EN(to_dma));

    ipu->channel_enable_mask |= 1L << IPU_CHAN_ID(to_ch);

    /* switch dp dc */
    _ipu_dp_dc_disable(ipu, from_ch, true);

    /* disable source channel */
    reg = ipu_idmac_read(ipu, IDMAC_CHA_EN(from_dma));
    ipu_idmac_write(ipu, reg & ~idma_mask(from_dma), IDMAC_CHA_EN(from_dma));
    ipu_cm_write(ipu, idma_mask(from_dma), IPU_CHA_CUR_BUF(from_dma));
    ipu_cm_write(ipu, tri_cur_buf_mask(from_dma), IPU_CHA_TRIPLE_CUR_BUF(from_dma));

    ipu->channel_enable_mask &= ~(1L << IPU_CHAN_ID(from_ch));

    spin_lock_irq_save(&ipu->rdy_reg_spin_lock, lock_flags);
    _ipu_clear_buffer_ready(ipu, from_ch, IPU_VIDEO_IN_BUFFER, 0);
    _ipu_clear_buffer_ready(ipu, from_ch, IPU_VIDEO_IN_BUFFER, 1);
    _ipu_clear_buffer_ready(ipu, from_ch, IPU_VIDEO_IN_BUFFER, 2);
    spin_unlock_irq_restore(&ipu->rdy_reg_spin_lock, lock_flags);

    mutex_unlock(&ipu->mutex_lock);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(ipu_swap_channel);

/**
 * @brief 查询像素格式的每像素字节数
 *
 * @details 1 字节：GENERIC、RGB332、YUV420P/YVU420P/YUV422P/YUV444P 等
 *          分平面格式（按单分量计算）；2 字节：GENERIC_16、RGB565、
 *          YUYV、UYVY；3 字节：BGR24、RGB24、YUV444；4 字节：GENERIC_32
 *          与各 32 位 RGBA/BGRA/ABGR 格式。未列出的格式按 1 字节处理。
 *
 * @param[in] fmt 像素格式
 *
 * @return 每像素字节数
 */

uint32_t bytes_per_pixel(uint32_t fmt)
{
    switch (fmt) {
        case IPU_PIX_FMT_GENERIC: /*generic data */
        case IPU_PIX_FMT_RGB332:
        case IPU_PIX_FMT_YUV420P:
        case IPU_PIX_FMT_YVU420P:
        case IPU_PIX_FMT_YUV422P:
        case IPU_PIX_FMT_YUV444P:
            return 1;
            break;

        case IPU_PIX_FMT_GENERIC_16: /* generic data */
        case IPU_PIX_FMT_RGB565:
        case IPU_PIX_FMT_YUYV:
        case IPU_PIX_FMT_UYVY:
            return 2;
            break;

        case IPU_PIX_FMT_BGR24:
        case IPU_PIX_FMT_RGB24:
        case IPU_PIX_FMT_YUV444:
            return 3;
            break;

        case IPU_PIX_FMT_GENERIC_32: /*generic data */
        case IPU_PIX_FMT_BGR32:
        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_RGB32:
        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_ABGR32:
            return 4;
            break;

        default:
            return 1;
            break;
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(bytes_per_pixel);

/**
 * @brief 判断像素格式属于 RGB 还是 YCbCr 色彩空间
 *
 * @details RGB666、RGB565、BGR24、RGB24、GBR24、各 32 位 RGB 格式以及
 *          LVDS666/LVDS888 归为 RGB；其余（包括所有 YUV 格式与未知格式）
 *          归为 YCbCr。
 *
 * @param[in] fmt 像素格式
 *
 * @return RGB 或 YCbCr
 *
 * @note 未知格式被默认为 YCbCr 而非报错。属代码现状，本批仅登记不改。
 */

ipu_color_space_t format_to_colorspace(uint32_t fmt)
{
    switch (fmt) {
        case IPU_PIX_FMT_RGB666:
        case IPU_PIX_FMT_RGB565:
        case IPU_PIX_FMT_BGR24:
        case IPU_PIX_FMT_RGB24:
        case IPU_PIX_FMT_GBR24:
        case IPU_PIX_FMT_BGR32:
        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_RGB32:
        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_ABGR32:
        case IPU_PIX_FMT_LVDS666:
        case IPU_PIX_FMT_LVDS888:
            return RGB;
            break;

        default:
            return YCbCr;
            break;
    }

    return RGB;
}

/**
 * @brief 判断像素格式是否自带 alpha 分量
 *
 * @details 仅 RGBA32、BGRA32、ABGR32 三种格式返回 true。
 *
 * @param[in] fmt 像素格式
 *
 * @return 带 alpha 返回 true，否则返回 false
 */

bool ipu_pixel_format_has_alpha(uint32_t fmt)
{
    switch (fmt) {
        case IPU_PIX_FMT_RGBA32:
        case IPU_PIX_FMT_BGRA32:
        case IPU_PIX_FMT_ABGR32:
            return true;
            break;

        default:
            return false;
            break;
    }

    return false;
}

/**
 * @brief 判断像素格式的 alpha 位置是否不受 CPMEM 支持
 *
 * @details 直接转调 CPMEM 辅助函数 _ipu_ch_param_bad_alpha_pos()，供本文件
 *          之外的通道初始化代码复用。某些格式的 alpha 不在硬件期望的字节
 *          位置上，此时不能使用独立 alpha 通道。
 *
 * @param[in] pixel_fmt 像素格式
 *
 * @return alpha 位置非法返回 true，否则返回 false
 */

bool ipu_ch_param_bad_alpha_pos(uint32_t pixel_fmt)
{
    return _ipu_ch_param_bad_alpha_pos(pixel_fmt);
}

VMM_ERR_XPORT_SYMBOL(ipu_ch_param_bad_alpha_pos);

#ifdef CONFIG_PM
/**
 * @brief IPU 系统挂起回调
 *
 * @details 平台数据提供了电源门控回调 pg 时调用 pg(1) 关闭 IPU 电源；
 *          注释要求调用前所有 IDMAC 通道与 IPU 时钟均已关闭。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 */

static int ipu_suspend(struct device *dev)
{
    struct ipu_soc *ipu = dev_get_drvdata(dev);

    /* All IDMAC channel and IPU clock should be disabled.*/
    if (ipu->pdata->pg) {
        ipu->pdata->pg(1);
    }

    dev_dbg(dev, "ipu suspend.\n");
    return 0;
}

/**
 * @brief IPU 系统恢复回调
 *
 * @details 平台数据提供了电源门控回调 pg 时先调用 pg(0) 上电，再取用总线
 *          时钟重新初始化 DMFC、把同步刷新通道设为高优先级，最后释放时钟。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 */

static int ipu_resume(struct device *dev)
{
    struct ipu_soc *ipu = dev_get_drvdata(dev);

    if (ipu->pdata->pg) {
        ipu->pdata->pg(0);

        _ipu_get(ipu);
        _ipu_dmfc_init(ipu, dmfc_type_setup, 1);
        /* Set sync refresh channels as high priority */
        ipu_idmac_write(ipu, 0x18800001L, IDMAC_CHA_PRI(0));
        _ipu_put(ipu);
    }

    dev_dbg(dev, "ipu resume.\n");
    return 0;
}

/**
 * @brief IPU 运行时挂起回调
 *
 * @details 释放对高总线频率的请求，允许系统降频。
 *
 * @param[in] dev 设备（未使用）
 *
 * @return 恒为 0
 */

int ipu_runtime_suspend(struct device *dev)
{
    release_bus_freq(BUS_FREQ_HIGH);
    dev_dbg(dev, "ipu busfreq high release.\n");

    return 0;
}

/**
 * @brief IPU 运行时恢复回调
 *
 * @details 重新请求高总线频率，保证 IPU 带宽。
 *
 * @param[in] dev 设备（未使用）
 *
 * @return 恒为 0
 */

int ipu_runtime_resume(struct device *dev)
{
    request_bus_freq(BUS_FREQ_HIGH);
    dev_dbg(dev, "ipu busfreq high requst.\n");

    return 0;
}

static const struct dev_pm_ops ipu_pm_ops = {SET_RUNTIME_PM_OPS(ipu_runtime_suspend, ipu_runtime_resume, NULL)
                                                 SET_SYSTEM_SLEEP_PM_OPS(ipu_suspend, ipu_resume)};
#endif

/**
 * @brief IPUv3 平台驱动描述
 *
 * @details 注册名为 "imx-ipuv3"，通过设备树 compatible 表匹配设备，
 *          probe/remove 分别为 ipu_probe() 与 ipu_remove()；开启
 *          CONFIG_PM 时还挂接系统睡眠与运行时电源管理回调。
 */
static vmm_driver_t mxcipu_driver = {
    .name        = "imx-ipuv3",
    .match_table = imx_ipuv3_device_tree_ids,
#ifdef CONFIG_PM
    .pm = &ipu_pm_ops,
#endif
    .probe  = ipu_probe,
    .remove = ipu_remove,
};

/**
 * @brief 驱动模块初始化入口
 *
 * @details 向设备驱动框架注册 imx-ipuv3 驱动，匹配表为设备树 compatible
 *          fsl,imx6q-ipu。
 *
 * @return 注册结果，成功为 0，否则为负错误码
 */

static int __init ipu_gen_init(void)
{
    return vmm_device_driver_register_driver(&mxcipu_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit ipu_gen_uninit(void)
{
    vmm_device_driver_unregister_driver(&mxcipu_driver);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
