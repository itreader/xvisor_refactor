/**
 * @file drivers/clk/rockchip/clk-ddr.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2016 Rockchip Electronics Co. Ltd.
 * Author: Lin Huang <hl@rock-chips.com>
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
 */

/**
 * @file clk-ddr.c
 * @brief Rockchip DDR 时钟，通过固件安全调用或 SCPI 协议改频。
 *
 * DDR 频率不能由本核直接写 CRU，必须请求运行在更高异常级的固件完成：
 * 早期方案用一次 SMC 调用传入目标频率，较新的方案在共享内存页里填写参数结构
 * 后再发起调用。SCPI 方案则由协处理器改频，并需要告知当前显示接口类型。
 * 文件同时提供 mux 父时钟的读取回调，供时钟核心查询当前选中的 PLL。
 */
#include <drm/drmP.h>
#include <drm/drm_modeset_lock.h>
#include <dt-bindings/display/rk_frame_buffer.h>
#include <linux/arm-smccc.h>
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/rockchip/rockchip_sip.h>
#include <linux/slab.h>
#include <soc/rockchip/rockchip_dmc.h>
#include <soc/rockchip/rockchip_sip.h>
#include <soc/rockchip/scpi.h>
#include <uapi/drm/drm_mode.h>
#ifdef CONFIG_ARM
#include <asm/psci.h>
#endif

#include "clk.h"

/**
 * @brief 兆赫换算系数。
 *
 * 取值为一百万，用于在赫兹与兆赫之间换算；宏体带括号，可直接参与乘除运算。
 */
#define MHZ (1000000)

/**
 * @struct rockchip_ddrclk
 * @brief DDR 时钟的私有数据。
 *
 * 成员说明：
 * - hw：内嵌的通用时钟硬件对象。
 * - reg_base：CRU 寄存器组虚拟基地址，仅用于读取 mux 父时钟。
 * - mux_offset：父时钟选择寄存器偏移。
 * - mux_shift：父时钟选择位段起始位。
 * - mux_width：父时钟选择位段宽度。
 * - div_shift：分频位段起始位，当前仅作记录，改频不直接写该位段。
 * - div_width：分频位段宽度，当前仅作记录。
 * - ddr_flag：改频方式标志，取值 ROCKCHIP_DDRCLK_SIP、SCPI 或 SIP_V2。
 */
struct rockchip_ddrclk {
    struct clock_hw hw;
    void __iomem   *reg_base;
    int             mux_offset;
    int             mux_shift;
    int             mux_width;
    int             div_shift;
    int             div_width;
    int             ddr_flag;
};

/**
 * @brief 由通用时钟硬件对象反查 DDR 时钟私有数据。
 *
 * 宏展开为 container_of 调用，返回 rockchip_ddrclk 指针。
 */
#define to_rockchip_ddrclock_hw(hw) container_of(hw, struct rockchip_ddrclk, hw)

/**
 * @brief 探测当前挂有编码器的显示接口类型。
 *
 * 先按名称取得名为 rockchip 的 DRM 设备，再遍历其连接器链表，
 * 取第一个已绑定编码器的连接器的类型作为待映射值；取不到设备或没有连接器时保持 0。
 * 随后把 DRM 连接器类型翻译成固件约定的屏幕类型：DPI 与 LVDS 归为 LVDS，
 * DisplayPort 归为 DP，HDMI 的 A、B 两口归为 HDMI，TV 归为 TVOUT，
 * eDP 归为 EDP，DSI 归为 MIPI，其余一律归为空屏幕。
 * @return 固件使用的屏幕类型常量。
 */
static int rk_drm_get_lcdc_type(void)
{
    struct drm_device *drm;
    uint32_t           lcdc_type = 0;

    drm                          = drm_device_get_by_name("rockchip");

    if (drm) {
        struct drm_connector *conn;

        list_for_each_entry(conn, &drm->mode_config.connector_list, head)
        {
            if (conn->encoder) {
                lcdc_type = conn->connector_type;
                break;
            }
        }
    }

    switch (lcdc_type) {
        case DRM_MODE_CONNECTOR_DPI:
        case DRM_MODE_CONNECTOR_LVDS:
            lcdc_type = SCREEN_LVDS;
            break;

        case DRM_MODE_CONNECTOR_DisplayPort:
            lcdc_type = SCREEN_DP;
            break;

        case DRM_MODE_CONNECTOR_HDMIA:
        case DRM_MODE_CONNECTOR_HDMIB:
            lcdc_type = SCREEN_HDMI;
            break;

        case DRM_MODE_CONNECTOR_TV:
            lcdc_type = SCREEN_TVOUT;
            break;

        case DRM_MODE_CONNECTOR_eDP:
            lcdc_type = SCREEN_EDP;
            break;

        case DRM_MODE_CONNECTOR_DSI:
            lcdc_type = SCREEN_MIPI;
            break;

        default:
            lcdc_type = SCREEN_NULL;
            break;
    }

    return lcdc_type;
}

/**
 * @brief 通过安全监控调用请求固件把 DDR 改到目标频率。
 *
 * 以目标频率作为第一个参数、命令字为设置频率发起一次 SMC 调用，
 * 直接返回调用结果的第一项，由固件约定其含义。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] drate 目标频率，单位赫兹。
 * @param[in] prate 父频率，实现中未使用。
 * @return 固件返回码。
 */
static int rockchip_ddrclock_sip_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct arm_smccc_res res;

    res = sip_smc_dram(drate, 0, ROCKCHIP_SIP_CONFIG_DRAM_SET_RATE);

    return res.a0;
}

/**
 * @brief 通过安全监控调用向固件查询 DDR 当前频率。
 *
 * 以获取频率命令字发起 SMC 调用，把返回的第一项直接作为频率返回。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] parent_rate 父频率，实现中未使用。
 * @return 固件报告的当前频率，单位赫兹。
 */
static uint64_t rockchip_ddrclock_sip_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct arm_smccc_res res;

    res = sip_smc_dram(0, 0, ROCKCHIP_SIP_CONFIG_DRAM_GET_RATE);

    return res.a0;
}

/**
 * @brief 通过安全监控调用让固件给出可接受的频率。
 *
 * 以目标频率为参数、命令字为频率取整发起 SMC 调用，返回固件换算后的频率。
 * 结果以有符号长整型返回，负值可表示错误。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] rate 期望频率，单位赫兹。
 * @param[in] prate 父频率指针，实现中未使用。
 * @return 固件给出的可用频率。
 */
static long rockchip_ddrclock_sip_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct arm_smccc_res res;

    res = sip_smc_dram(rate, 0, ROCKCHIP_SIP_CONFIG_DRAM_ROUND_RATE);

    return res.a0;
}

/**
 * @brief 读取 DDR 时钟当前选中的父时钟下标。
 *
 * 从 mux 寄存器取出按 mux_shift 起始、mux_width 宽的位段，得到父时钟下标。
 * 下标不小于父时钟总数时视为硬件状态异常，返回错误码。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象。
 * @return 父时钟下标，异常时返回错误码。
 * @note 函数返回类型为无符号字节，而异常分支返回的是负的错误码，
 * 调用方看到的是截断后的 234；属代码现状，本批仅登记不改。
 */
static uint8_t rockchip_ddrclock_get_parent(struct clock_hw *hw)
{
    struct rockchip_ddrclk *ddrclk      = to_rockchip_ddrclock_hw(hw);
    int                     num_parents = clock_hw_get_num_parents(hw);
    uint32_t                val;

    val = clock_readl(ddrclk->reg_base + ddrclk->mux_offset) >> ddrclk->mux_shift;
    val &= GENMASK(ddrclk->mux_width - 1, 0);

    if (val >= num_parents) {
        return -EINVAL;
    }

    return val;
}

static const struct clock_ops rockchip_ddrclock_sip_ops = {
    .recalc_rate = rockchip_ddrclock_sip_recalc_rate,
    .set_rate    = rockchip_ddrclock_sip_set_rate,
    .round_rate  = rockchip_ddrclock_sip_round_rate,
    .get_parent  = rockchip_ddrclock_get_parent,
};

/**
 * @brief 最近一次 SCPI 改频结果缓存的频率值。
 *
 * SCPI 设置频率时把非零返回值视为改频后的频率记在这里，
 * 之后反算频率优先使用该缓存，避免频繁跨核查询；值为 0 表示无缓存。
 */
static uint32_t ddr_clock_cached;

/**
 * @brief 通过 SCPI 协议请协处理器修改 DDR 频率。
 *
 * 先探测显示接口类型，再把目标频率换算成兆赫连同屏幕类型交给协处理器。
 * 按本驱动的约定，返回值非 0 表示改频成功且该值就是新频率，于是把它记入缓存
 * 并向时钟核心报告成功；返回 0 表示失败，清空缓存并返回负值。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] drate 目标频率，单位赫兹。
 * @param[in] prate 父频率，实现中未使用。
 * @return 成功返回 0，失败返回负值。
 */
static int rockchip_ddrclock_scpi_set_rate(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    uint32_t ret;
    uint32_t lcdc_type;

    lcdc_type = rk_drm_get_lcdc_type();

    ret       = scpi_ddr_set_clock_rate(drate / MHZ, lcdc_type);

    if (ret) {
        ddr_clock_cached = ret;
        ret              = 0;
    } else {
        ddr_clock_cached = 0;
        ret              = -1;
    }

    return ret;
}

/**
 * @brief 读取 SCPI 方案下 DDR 的当前频率。
 *
 * 有改频缓存时直接以缓存值乘以兆赫换算系数返回，避免再次跨核查询；
 * 没有缓存时才向协处理器查询当前频率并换算成赫兹。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] parent_rate 父频率，实现中未使用。
 * @return 当前频率，单位赫兹。
 */
static uint64_t rockchip_ddrclock_scpi_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    if (ddr_clock_cached) {
        return (MHZ * ddr_clock_cached);
    } else {
        return (MHZ * scpi_ddr_get_clock_rate());
    }
}

/**
 * @brief 把期望频率向下对齐到 SCPI 方案支持的最小步进。
 *
 * 先换算成兆赫，再按 12 兆赫向下取整，最后换回赫兹，
 * 保证结果落在协处理器支持的离散频率点上。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] rate 期望频率，单位赫兹。
 * @param[in] prate 父频率指针，实现中未使用。
 * @return 对齐后的频率，单位赫兹。
 */
static long rockchip_ddrclock_scpi_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    rate = rate / MHZ;
    rate = (rate / 12) * 12;

    return (rate * MHZ);
}

static const struct clock_ops rockchip_ddrclock_scpi_ops = {
    .recalc_rate = rockchip_ddrclock_scpi_recalc_rate,
    .set_rate    = rockchip_ddrclock_scpi_set_rate,
    .round_rate  = rockchip_ddrclock_scpi_round_rate,
    .get_parent  = rockchip_ddrclock_get_parent,
};

/**
 * @struct share_params
 * @brief 与固件共享内存页中的改频参数块。
 *
 * 本核填写参数后发起 SMC 调用，固件在同一页读取并回报状态，
 * 因此字段顺序与含义必须与固件侧严格一致。
 * 成员说明：
 * - hz：请求的目标频率，单位赫兹。
 * - lcdc_type：当前显示接口类型，固件据此校验带宽是否足够。
 * - vop：显示控制器编号，当前实现未填写。
 * - vop_dclock_mode：显示控制器时钟模式，当前实现未填写。
 * - sr_idle_en：自刷新空闲使能，当前实现未填写。
 * - addr_mcu_el3：供固件使用的地址字段，当前实现未填写。
 * - wait_flag1：置 1 表示固件需要等待第一组完成标志。
 * - wait_flag0：置 1 表示固件需要等待第二组完成标志。
 * - complt_hw_irq：硬件完成中断相关标志，当前实现未填写。
 */
struct share_params {
    uint32_t hz;
    uint32_t lcdc_type;
    uint32_t vop;
    uint32_t vop_dclock_mode;
    uint32_t sr_idle_en;
    uint32_t addr_mcu_el3;
    /*
     * 1: need to wait flag1
     * 0: never wait flag1
     */
    uint32_t wait_flag1;
    /*
     * 1: need to wait flag1
     * 0: never wait flag1
     */
    uint32_t wait_flag0;
    uint32_t complt_hw_irq;
    /* if need, add parameter after */
};

/**
 * @struct rockchip_ddrclock_data
 * @brief 共享内存页的本地状态。
 *
 * 成员说明：
 * - inited_flag：非 0 表示共享内存页已成功申请。
 * - share_memory：共享内存页的虚拟地址，申请失败时保持为空。
 */
struct rockchip_ddrclock_data {
    uint32_t      inited_flag;
    void __iomem *share_memory;
};

static struct rockchip_ddrclock_data ddr_data;

/**
 * @brief 向固件申请一页共享内存用于传递改频参数。
 *
 * 以页类型 DDR、数量一页发起共享内存申请，返回的地址字段非空即视为成功，
 * 此时记录页地址并置起已初始化标志；失败时两个字段都保持不变，
 * 由调用方在后续使用时承受空指针风险。
 */
static void rockchip_ddrclock_data_init(void)
{
    struct arm_smccc_res res;

    res = sip_smc_request_share_mem(1, SHARE_PAGE_TYPE_DDR);

    if (!res.a0) {
        ddr_data.share_memory = (void __iomem *)res.a1;
        ddr_data.inited_flag  = 1;
    }
}

/**
 * @brief 第二版改频：在共享内存中填写参数后请求固件改频。
 *
 * 共享内存尚未申请过时先申请。随后把目标频率、显示接口类型写入参数块，
 * 并把两个等待标志置 1，表示固件需要等待完成标志后再返回。
 * 发起 SMC 调用后若返回的状态字段指示超时，则调用 DMC 驱动的等待接口
 * 阻塞到本次改频真正完成，最后返回固件结果码。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] drate 目标频率，单位赫兹。
 * @param[in] prate 父频率，实现中未使用。
 * @return 固件返回码。
 * @note 共享内存申请失败时页地址保持为空，此处仍然直接解引用写入参数，
 * 会触发空指针访问；属代码现状，本批仅登记不改。
 */
static int rockchip_ddrclock_sip_set_rate_v2(struct clock_hw *hw, uint64_t drate, uint64_t prate)
{
    struct share_params *p;
    struct arm_smccc_res res;

    if (!ddr_data.inited_flag) {
        rockchip_ddrclock_data_init();
    }

    p             = (struct share_params *)ddr_data.share_memory;

    p->hz         = drate;
    p->lcdc_type  = rk_drm_get_lcdc_type();
    p->wait_flag1 = 1;
    p->wait_flag0 = 1;

    res           = sip_smc_dram(SHARE_PAGE_TYPE_DDR, 0, ROCKCHIP_SIP_CONFIG_DRAM_SET_RATE);

    if ((int)res.a1 == SIP_RET_SET_RATE_TIMEOUT) {
        rockchip_dmcfreq_wait_complete();
    }

    return res.a0;
}

/**
 * @brief 第二版查询：从共享内存方案取回 DDR 当前频率。
 *
 * 以共享页类型发起查询调用，结果码为 0 时把第二项返回值作为频率，
 * 否则返回 0 表示查询失败。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] parent_rate 父频率，实现中未使用。
 * @return 当前频率，单位赫兹；失败返回 0。
 */
static uint64_t rockchip_ddrclock_sip_recalc_rate_v2(struct clock_hw *hw, uint64_t parent_rate)
{
    struct arm_smccc_res res;

    res = sip_smc_dram(SHARE_PAGE_TYPE_DDR, 0, ROCKCHIP_SIP_CONFIG_DRAM_GET_RATE);

    if (!res.a0) {
        return res.a1;
    } else {
        return 0;
    }
}

/**
 * @brief 第二版取整：把期望频率写进共享内存后由固件换算。
 *
 * 共享内存尚未申请过时先申请，随后只填写目标频率，保持其余参数不动，
 * 再发起取整调用。结果码为 0 时把第二项返回值作为可用频率，否则返回 0。
 * @param[in] hw DDR 时钟对应的通用时钟硬件对象，实现中未使用。
 * @param[in] rate 期望频率，单位赫兹。
 * @param[in] prate 父频率指针，实现中未使用。
 * @return 固件给出的可用频率；失败返回 0。
 */
static long rockchip_ddrclock_sip_round_rate_v2(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct share_params *p;
    struct arm_smccc_res res;

    if (!ddr_data.inited_flag) {
        rockchip_ddrclock_data_init();
    }

    p     = (struct share_params *)ddr_data.share_memory;

    p->hz = rate;

    res   = sip_smc_dram(SHARE_PAGE_TYPE_DDR, 0, ROCKCHIP_SIP_CONFIG_DRAM_ROUND_RATE);

    if (!res.a0) {
        return res.a1;
    } else {
        return 0;
    }
}

static const struct clock_ops rockchip_ddrclock_sip_ops_v2 = {
    .recalc_rate = rockchip_ddrclock_sip_recalc_rate_v2,
    .set_rate    = rockchip_ddrclock_sip_set_rate_v2,
    .round_rate  = rockchip_ddrclock_sip_round_rate_v2,
    .get_parent  = rockchip_ddrclock_get_parent,
};

/**
 * @brief 注册 DDR 时钟，按标志选择改频后端。
 *
 * 若开启 ARM 支持，先确认 PSCI 多核服务可用，不可用说明本核无法与固件通信，
 * 直接返回空指针。分配私有数据后，在栈上的初始化描述里填入名称与父时钟，
 * 固定加上「禁止核心自动改选父时钟」与「不缓存频率」两个标志，
 * 再按改频方式标志挂上对应的操作表：SIP 走一次性 SMC 调用，SCPI 走协处理器协议，
 * SIP_V2 走共享内存参数块。标志不认识时打印错误、释放私有数据并返回无效参数。
 * 最后记录寄存器与位段参数并调用 clock_register 注册；
 * 注册失败时释放私有数据并返回错误指针。
 * @param[in] name 时钟名称。
 * @param[in] flags 时钟标志。
 * @param[in] parent_names 父时钟名字数组。
 * @param[in] num_parents 父时钟个数。
 * @param[in] mux_offset 父时钟选择寄存器偏移。
 * @param[in] mux_shift 父时钟选择位段起始位。
 * @param[in] mux_width 父时钟选择位段宽度。
 * @param[in] div_shift 分频位段起始位，仅作记录。
 * @param[in] div_width 分频位段宽度，仅作记录。
 * @param[in] ddr_flag 改频方式标志。
 * @param[in] reg_base CRU 寄存器组虚拟基地址。
 * @return 成功返回时钟句柄，失败返回空指针或错误指针。
 */
struct clk *__init rockchip_clock_register_ddrclk(
    const char *name, int flags, const char *const *parent_names, uint8_t num_parents, int mux_offset, int mux_shift, int mux_width, int div_shift,
    int div_width, int ddr_flag, void __iomem *reg_base)
{
    struct rockchip_ddrclk *ddrclk;
    struct clock_init_data  init;
    struct clk             *clk;

#ifdef CONFIG_ARM

    if (!psci_smp_available()) {
        return NULL;
    }

#endif

    ddrclk = kzalloc(sizeof(*ddrclk), GFP_KERNEL);

    if (!ddrclk) {
        return ERR_PTR(-ENOMEM);
    }

    init.name         = name;
    init.parent_names = parent_names;
    init.num_parents  = num_parents;

    init.flags        = flags;
    init.flags |= CLK_SET_RATE_NO_REPARENT;
    init.flags |= CLK_GET_RATE_NOCACHE;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (ddr_flag) {
        case ROCKCHIP_DDRCLK_SIP:
            init.ops = &rockchip_ddrclock_sip_ops;
            break;

        case ROCKCHIP_DDRCLK_SCPI:
            init.ops = &rockchip_ddrclock_scpi_ops;
            break;

        case ROCKCHIP_DDRCLK_SIP_V2:
            init.ops = &rockchip_ddrclock_sip_ops_v2;
            break;

        default:
            pr_err("%s: unsupported ddrclk type %d\n", __func__, ddr_flag);
            kfree(ddrclk);
            return ERR_PTR(-EINVAL);
    }

    ddrclk->reg_base   = reg_base;
    ddrclk->hw.init    = &init;
    ddrclk->mux_offset = mux_offset;
    ddrclk->mux_shift  = mux_shift;
    ddrclk->mux_width  = mux_width;
    ddrclk->div_shift  = div_shift;
    ddrclk->div_width  = div_width;
    ddrclk->ddr_flag   = ddr_flag;

    clk                = clock_register(NULL, &ddrclk->hw);

    if (IS_ERR(clk)) {
        kfree(ddrclk);
    }

    return clk;
}
