/**
 * @file drivers/gpu/ipu-v3/ipu_disp.c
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
 * @file ipu_disp.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPU display submodule API functions
 *
 * @ingroup IPU
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <video/ipu-v3.h>

#include <asm/atomic.h>

#include "ipu_param_mem.h"
#include "ipu_regs.h"

struct dp_csc_param_t {
    int   mode;
    void *coeff;
};

#define SYNC_WAVE           0
#define NULL_WAVE           (-1)
#define ASYNC_SER_WAVE      6

/* DC display ID assignments */
#define DC_DISP_ID_SYNC(di) (di)
#define DC_DISP_ID_SERIAL   2
#define DC_DISP_ID_ASYNC    3

int dmfc_type_setup;

/**
 * @brief 按分辨率模式初始化 DMFC 分段与各通道 FIFO 大小
 *
 * @details first 非 0（每个 IPU 的首次初始化）时，若已记录的 dmfc_type_setup 比
 *          本次请求更高则沿用已记录值，否则记录本次类型，并写 DMFC_IC_CTRL=0x2
 *          关闭 DMFC-IC 通道；first 为 0 时，若当前已是高分辨率 DC 模式则直接返回
 *          （不允许降级），否则记录本次类型。
 *          随后按四种模式选择 DMFC_WR_CHAN 与 DMFC_DP_CHAN 的分段取值，并设置
 *          dmfc_size_23/24/27/28/29（对应各 IDMAC 通道可用的 FIFO 大小，单位为
 *          字节，数值形如 128*4）：高分辨率 DC、高分辨率 DP、仅 DP 高分辨率、
 *          普通模式各有一套分段表。最后把两个通道寄存器连同固定的
 *          DMFC_WR_CHAN_DEF、DMFC_DP_CHAN_DEF 水位配置写入硬件。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dmfc_type DMFC 模式（DMFC_NORMAL 或三种高分辨率模式）
 * @param[in] first 是否为本 IPU 的首次初始化
 */

void _ipu_dmfc_init(struct ipu_soc *ipu, int dmfc_type, int first)
{
    uint32_t dmfc_wr_chan, dmfc_dp_chan;

    if (first) {
        if (dmfc_type_setup > dmfc_type) {
            dmfc_type = dmfc_type_setup;
        } else {
            dmfc_type_setup = dmfc_type;
        }

        /* disable DMFC-IC channel*/
        ipu_dmfc_write(ipu, 0x2, DMFC_IC_CTRL);
    } else if (dmfc_type_setup >= DMFC_HIGH_RESOLUTION_DC) {
        dev_dbg(ipu->dev, "DMFC high resolution has set, will not change\n");
        return;
    } else {
        dmfc_type_setup = dmfc_type;
    }

    if (dmfc_type == DMFC_HIGH_RESOLUTION_DC) {
        /* 1 - segment 0~3;
         * 5B - segement 4, 5;
         * 5F - segement 6, 7;
         * 1C, 2C and 6B, 6F unused;
         */
        dev_info(ipu->dev, "IPU DMFC DC HIGH RESOLUTION: 1(0~3), 5B(4,5), 5F(6,7)\n");
        dmfc_wr_chan      = 0x00000088;
        dmfc_dp_chan      = 0x00009694;
        ipu->dmfc_size_28 = 256 * 4;
        ipu->dmfc_size_29 = 0;
        ipu->dmfc_size_24 = 0;
        ipu->dmfc_size_27 = 128 * 4;
        ipu->dmfc_size_23 = 128 * 4;
    } else if (dmfc_type == DMFC_HIGH_RESOLUTION_DP) {
        /* 1 - segment 0, 1;
         * 5B - segement 2~5;
         * 5F - segement 6,7;
         * 1C, 2C and 6B, 6F unused;
         */
        dev_info(ipu->dev, "IPU DMFC DP HIGH RESOLUTION: 1(0,1), 5B(2~5), 5F(6,7)\n");
        dmfc_wr_chan      = 0x00000090;
        dmfc_dp_chan      = 0x0000968a;
        ipu->dmfc_size_28 = 128 * 4;
        ipu->dmfc_size_29 = 0;
        ipu->dmfc_size_24 = 0;
        ipu->dmfc_size_27 = 128 * 4;
        ipu->dmfc_size_23 = 256 * 4;
    } else if (dmfc_type == DMFC_HIGH_RESOLUTION_ONLY_DP) {
        /* 5B - segement 0~3;
         * 5F - segement 4~7;
         * 1, 1C, 2C and 6B, 6F unused;
         */
        dev_info(ipu->dev, "IPU DMFC ONLY-DP HIGH RESOLUTION: 5B(0~3), 5F(4~7)\n");
        dmfc_wr_chan      = 0x00000000;
        dmfc_dp_chan      = 0x00008c88;
        ipu->dmfc_size_28 = 0;
        ipu->dmfc_size_29 = 0;
        ipu->dmfc_size_24 = 0;
        ipu->dmfc_size_27 = 256 * 4;
        ipu->dmfc_size_23 = 256 * 4;
    } else {
        /* 1 - segment 0, 1;
         * 5B - segement 4, 5;
         * 5F - segement 6, 7;
         * 1C, 2C and 6B, 6F unused;
         */
        dev_info(ipu->dev, "IPU DMFC NORMAL mode: 1(0~1), 5B(4,5), 5F(6,7)\n");
        dmfc_wr_chan      = 0x00000090;
        dmfc_dp_chan      = 0x00009694;
        ipu->dmfc_size_28 = 128 * 4;
        ipu->dmfc_size_29 = 0;
        ipu->dmfc_size_24 = 0;
        ipu->dmfc_size_27 = 128 * 4;
        ipu->dmfc_size_23 = 128 * 4;
    }

    ipu_dmfc_write(ipu, dmfc_wr_chan, DMFC_WR_CHAN);
    ipu_dmfc_write(ipu, 0x202020F6, DMFC_WR_CHAN_DEF);
    ipu_dmfc_write(ipu, dmfc_dp_chan, DMFC_DP_CHAN);
    /* Enable chan 5 watermark set at 5 bursts and clear at 7 bursts */
    ipu_dmfc_write(ipu, 0x2020F6F6, DMFC_DP_CHAN_DEF);
}

#if 0
/**
 * @brief 解析 dmfc= 启动参数的初始化钩子
 *
 * @details 函数体与 __setup 注册一起被 @c \#if @c 0 屏蔽，当前构建中不会编译。
 *          启用时它通过 get_option 把参数值写入全局 dmfc_type_setup，并把超过
 *          DMFC_HIGH_RESOLUTION_ONLY_DP 的取值截断到该上限，最后返回 1。
 *
 * @param[in] options 命令行参数字符串
 *
 * @return 恒为 1
 */

static int __init dmfc_setup(char *options)
{
    get_option(&options, &dmfc_type_setup);

    if (dmfc_type_setup > DMFC_HIGH_RESOLUTION_ONLY_DP)
        dmfc_type_setup = DMFC_HIGH_RESOLUTION_ONLY_DP;

    return 1;
}
__setup("dmfc=", dmfc_setup);
#endif /* 0 */

/**
 * @brief 按通道宽度决定是否等待内存写完成（EOT）
 *
 * @details 宽度达到 HIGH_RESOLUTION_WIDTH 时，通道 23、28 会先以非首次方式把 DMFC
 *          切到高分辨率 DP 或 DC 模式，从而刷新各通道 FIFO 大小。随后按通道
 *          23、24、27、28、29 分别用其 FIFO 大小除以宽度，与阈值（大于 3、1、2、2、
 *          1）比较后置位或清除 DMFC_GENERAL1 的 bit20、22、21、16、23；其他通道
 *          不改变任何位。最后把寄存器整体写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dma_chan IDMAC 通道号
 * @param[in] width 当前图像宽度（像素）
 */

void _ipu_dmfc_set_wait4eot(struct ipu_soc *ipu, int dma_chan, int width)
{
    uint32_t dmfc_gen1 = ipu_dmfc_read(ipu, DMFC_GENERAL1);

    if (width >= HIGH_RESOLUTION_WIDTH) {
        if (dma_chan == 23) {
            _ipu_dmfc_init(ipu, DMFC_HIGH_RESOLUTION_DP, 0);
        } else if (dma_chan == 28) {
            _ipu_dmfc_init(ipu, DMFC_HIGH_RESOLUTION_DC, 0);
        }
    }

    if (dma_chan == 23) { /*5B*/
        if (udiv32(ipu->dmfc_size_23, width) > 3) {
            dmfc_gen1 |= 1UL << 20;
        } else {
            dmfc_gen1 &= ~(1UL << 20);
        }
    } else if (dma_chan == 24) { /*6B*/
        if (udiv32(ipu->dmfc_size_24, width) > 1) {
            dmfc_gen1 |= 1UL << 22;
        } else {
            dmfc_gen1 &= ~(1UL << 22);
        }
    } else if (dma_chan == 27) { /*5F*/
        if (udiv32(ipu->dmfc_size_27, width) > 2) {
            dmfc_gen1 |= 1UL << 21;
        } else {
            dmfc_gen1 &= ~(1UL << 21);
        }
    } else if (dma_chan == 28) { /*1*/
        if (udiv32(ipu->dmfc_size_28, width) > 2) {
            dmfc_gen1 |= 1UL << 16;
        } else {
            dmfc_gen1 &= ~(1UL << 16);
        }
    } else if (dma_chan == 29) { /*6F*/
        if (udiv32(ipu->dmfc_size_29, width) > 1) {
            dmfc_gen1 |= 1UL << 23;
        } else {
            dmfc_gen1 &= ~(1UL << 23);
        }
    }

    ipu_dmfc_write(ipu, dmfc_gen1, DMFC_GENERAL1);
}

/**
 * @brief 设置 DMFC 通道的突发长度
 *
 * @details 把突发长度换算成 2 位编码：64 对应 0x40、32 与 20 对应 0x80、16 对应
 *          0xc0，其他取值打印错误后直接返回。随后按通道写入：23（5B）写
 *          DMFC_DP_CHAN 的低 2 位，27（5F）写 DMFC_DP_CHAN 的 bit8 起的 2 位，
 *          28（1）写 DMFC_WR_CHAN 的低 2 位；其他通道只把读到的值原样写回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dma_chan IDMAC 通道号
 * @param[in] burst_size 突发长度（像素），仅支持 64、32、20、16
 */

void _ipu_dmfc_set_burst_size(struct ipu_soc *ipu, int dma_chan, int burst_size)
{
    uint32_t dmfc_wr_chan = ipu_dmfc_read(ipu, DMFC_WR_CHAN);
    uint32_t dmfc_dp_chan = ipu_dmfc_read(ipu, DMFC_DP_CHAN);
    int      dmfc_bs      = 0;

    switch (burst_size) {
        case 64:
            dmfc_bs = 0x40;
            break;

        case 32:
        case 20:
            dmfc_bs = 0x80;
            break;

        case 16:
            dmfc_bs = 0xc0;
            break;

        default:
            dev_err(ipu->dev, "Unsupported burst size %d\n", burst_size);
            return;
    }

    if (dma_chan == 23) {        /*5B*/
        dmfc_dp_chan &= ~(0xc0);
        dmfc_dp_chan |= dmfc_bs;
    } else if (dma_chan == 27) { /*5F*/
        dmfc_dp_chan &= ~(0xc000);
        dmfc_dp_chan |= (dmfc_bs << 8);
    } else if (dma_chan == 28) { /*1*/
        dmfc_wr_chan &= ~(0xc0);
        dmfc_wr_chan |= dmfc_bs;
    }

    ipu_dmfc_write(ipu, dmfc_wr_chan, DMFC_WR_CHAN);
    ipu_dmfc_write(ipu, dmfc_dp_chan, DMFC_DP_CHAN);
}

/**
 * @brief 配置 DI 数据波形的访问长度与分量大小
 *
 * @details 直接用 access_size 与 component_size 组装 DI_DW_GEN(wave_gen) 并整体覆盖
 *          写入，不读取保留原有内容，因此调用前该波形发生器的引脚配置会被清除。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] di 显示接口编号
 * @param[in] wave_gen 波形发生器编号
 * @param[in] access_size 每次访问的数据长度编码
 * @param[in] component_size 单个分量的长度编码
 */

static void _ipu_di_data_wave_config(struct ipu_soc *ipu, int di, int wave_gen, int access_size, int component_size)
{
    uint32_t reg;
    reg = (access_size << DI_DW_GEN_ACCESS_SIZE_OFFSET) | (component_size << DI_DW_GEN_COMPONENT_SIZE_OFFSET);
    ipu_di_write(ipu, di, reg, DI_DW_GEN(wave_gen));
}

/**
 * @brief 配置 DI 数据引脚在某波形发生器下的电平跳变
 *
 * @details 在 DI_DW_GEN(wave_gen) 中先清除该引脚的 2 位字段（每个引脚占 2 位，位置为
 *          di_pin 乘 2），写入 set 选择该引脚使用哪一路 set 编号，再把“上升沿计数 up
 *          与下降沿计数 down”写入 DI_DW_SET(wave_gen, set)：低 16 位为 up、bit16 起
 *          为 down。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] di 显示接口编号
 * @param[in] wave_gen 波形发生器编号
 * @param[in] di_pin 引脚编号
 * @param[in] set 该引脚使用的 set 编号
 * @param[in] up 上升沿所处的计数位置
 * @param[in] down 下降沿所处的计数位置
 */

static void _ipu_di_data_pin_config(struct ipu_soc *ipu, int di, int wave_gen, int di_pin, int set, int up, int down)
{
    uint32_t reg;

    reg = ipu_di_read(ipu, di, DI_DW_GEN(wave_gen));
    reg &= ~(0x3 << (di_pin * 2));
    reg |= set << (di_pin * 2);
    ipu_di_write(ipu, di, reg, DI_DW_GEN(wave_gen));

    ipu_di_write(ipu, di, (down << 16) | up, DI_DW_SET(wave_gen, set));
}

/**
 * @brief 配置一个 DI 同步计数器的运行、偏移与极性参数
 *
 * @details 先做范围检查：run_count、offset_count、repeat_count 必须小于 0x1000，
 *          cnt_up、cnt_down 必须小于 0x200，否则打印错误并放弃配置。
 *          通过检查后写三个寄存器：DI_SW_GEN0 由运行计数、运行源、偏移计数与偏移源
 *          组成；DI_SW_GEN1 由极性生成使能、清除源、触发源、极性清除源以及下降/上升
 *          计数组成，repeat_count 为 0 时额外置自动重载位；DI_STP_REP 按波形发生器
 *          编号的奇偶选择高 16 位或低 16 位写入 repeat_count。
 *          所有同步源参数在写入前都会自增 1，因此调用者传 DI_SYNC_NONE（-1）时
 *          实际写入的是 0，表示不使用该源。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] di 显示接口编号
 * @param[in] wave_gen 波形发生器（计数器）编号
 * @param[in] run_count 运行计数
 * @param[in] run_src 运行计数所依据的同步源
 * @param[in] offset_count 偏移计数
 * @param[in] offset_src 偏移计数所依据的同步源
 * @param[in] repeat_count 重复次数，0 表示启用自动重载
 * @param[in] cnt_clr_src 计数器清除源
 * @param[in] cnt_polarity_gen_en 是否使能极性生成
 * @param[in] cnt_polarity_clr_src 极性清除源
 * @param[in] cnt_polarity_trigger_src 极性触发源
 * @param[in] cnt_up 上升沿计数位置
 * @param[in] cnt_down 下降沿计数位置
 */

static void _ipu_di_sync_config(
    struct ipu_soc *ipu, int di, int wave_gen, int run_count, int run_src, int offset_count, int offset_src, int repeat_count, int cnt_clr_src,
    int cnt_polarity_gen_en, int cnt_polarity_clr_src, int cnt_polarity_trigger_src, int cnt_up, int cnt_down)
{
    uint32_t reg;

    if ((run_count >= 0x1000) || (offset_count >= 0x1000) || (repeat_count >= 0x1000) || (cnt_up >= 0x200) || (cnt_down >= 0x200)) {
        dev_err(ipu->dev, "DI%d counters out of range.\n", di);
        return;
    }

    reg = (run_count << 19) | (++run_src << 16) | (offset_count << 3) | ++offset_src;
    ipu_di_write(ipu, di, reg, DI_SW_GEN0(wave_gen));
    reg = (cnt_polarity_gen_en << 29) | (++cnt_clr_src << 25) | (++cnt_polarity_trigger_src << 12) | (++cnt_polarity_clr_src << 9);
    reg |= (cnt_down << 16) | cnt_up;

    if (repeat_count == 0) {
        /* Enable auto reload */
        reg |= 0x10000000;
    }

    ipu_di_write(ipu, di, reg, DI_SW_GEN1(wave_gen));
    reg = ipu_di_read(ipu, di, DI_STP_REP(wave_gen));
    reg &= ~(0xFFFF << (16 * ((wave_gen - 1) & 0x1)));
    reg |= repeat_count << (16 * ((wave_gen - 1) & 0x1));
    ipu_di_write(ipu, di, reg, DI_STP_REP(wave_gen));
}

/**
 * @brief 让一个 DC 映射整体引用另外三个映射的字节配置
 *
 * @details 把三组“基映射号乘 3 加字节号”得到的指针打包成一个 15 位值（ptr_0 在低
 *          5 位、ptr_1 居中、ptr_2 在高 5 位），写入 DC_MAP_CONF_PTR(current_map)
 *          中对应 current_map 奇偶的 16 位半区。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] current_map 被配置的映射编号
 * @param[in] base_map_0 第 0 个字节引用的基映射编号
 * @param[in] buf_num_0 第 0 个字节在基映射中的字节号
 * @param[in] base_map_1 第 1 个字节引用的基映射编号
 * @param[in] buf_num_1 第 1 个字节在基映射中的字节号
 * @param[in] base_map_2 第 2 个字节引用的基映射编号
 * @param[in] buf_num_2 第 2 个字节在基映射中的字节号
 *
 * @note 写入前只清除了半区内的低 5 位掩码，却随后按位或进 15 位指针；若该半区此前
 *       已有非零内容（例如未先调用 _ipu_dc_map_clear），高 10 位会残留旧值导致指针
 *       出错。属代码现状，本批仅登记不改。
 */

static void _ipu_dc_map_link(
    struct ipu_soc *ipu, int current_map, int base_map_0, int buf_num_0, int base_map_1, int buf_num_1, int base_map_2, int buf_num_2)
{
    int      ptr_0 = base_map_0 * 3 + buf_num_0;
    int      ptr_1 = base_map_1 * 3 + buf_num_1;
    int      ptr_2 = base_map_2 * 3 + buf_num_2;
    int      ptr;
    uint32_t reg;
    ptr = (ptr_2 << 10) + (ptr_1 << 5) + ptr_0;

    reg = ipu_dc_read(ipu, DC_MAP_CONF_PTR(current_map));
    reg &= ~(0x1F << ((16 * (current_map & 0x1))));
    reg |= ptr << ((16 * (current_map & 0x1)));
    ipu_dc_write(ipu, reg, DC_MAP_CONF_PTR(current_map));
}

/**
 * @brief 配置某个 DC 映射中一个字节的取位方式
 *
 * @details 先用 map 与 byte_num 算出该字节对应的指针值，把“偏移左移 8 位或掩码”
 *          写入 DC_MAP_CONF_VAL(ptr) 中按指针奇偶选择的 16 位半区；再把该指针写入
 *          DC_MAP_CONF_PTR(map) 中对应字节的 5 位字段（字节号越大位段越高）。
 *          两处写入都是先清掩码再置值。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] map 映射编号
 * @param[in] byte_num 映射内的字节号（0 至 2）
 * @param[in] offset 该字节在像素数据中的比特偏移
 * @param[in] mask 取位掩码
 */

static void _ipu_dc_map_config(struct ipu_soc *ipu, int map, int byte_num, int offset, int mask)
{
    int      ptr = map * 3 + byte_num;
    uint32_t reg;

    reg = ipu_dc_read(ipu, DC_MAP_CONF_VAL(ptr));
    reg &= ~(0xFFFF << (16 * (ptr & 0x1)));
    reg |= ((offset << 8) | mask) << (16 * (ptr & 0x1));
    ipu_dc_write(ipu, reg, DC_MAP_CONF_VAL(ptr));

    reg = ipu_dc_read(ipu, DC_MAP_CONF_PTR(map));
    reg &= ~(0x1F << ((16 * (map & 0x1)) + (5 * byte_num)));
    reg |= ptr << ((16 * (map & 0x1)) + (5 * byte_num));
    ipu_dc_write(ipu, reg, DC_MAP_CONF_PTR(map));
}

/**
 * @brief 清除某个 DC 映射的字节指针配置
 *
 * @details 读出 DC_MAP_CONF_PTR(map)，把对应 map 奇偶的 16 位半区整体清零后写回，
 *          使该映射的三个字节指针全部失效（后续由 _ipu_dc_map_config 或
 *          _ipu_dc_map_link 重新填充）。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] map 要清除的映射编号
 */

static void _ipu_dc_map_clear(struct ipu_soc *ipu, int map)
{
    uint32_t reg = ipu_dc_read(ipu, DC_MAP_CONF_PTR(map));
    ipu_dc_write(ipu, reg & ~(0xFFFF << (16 * (map & 0x1))), DC_MAP_CONF_PTR(map));
}

/**
 * @brief 写入一条 DC 模板微码指令
 *
 * @details 每条指令占模板内存中的两个字（word 乘 8 处的偏移与紧随其后的 4 字节）。
 *          写操作指令 WROD 与读操作指令 WRG 采用不同编码：两者都把 sync 放在低位、
 *          glue 放在 bit4，并把 wave 自增后写入 bit11 起的字段；WROD 把 map 自增后
 *          写入 bit15、operand 的低 17 位写入 bit15 之后的高位，第二个字存放
 *          operand 右移 12 位后的剩余部分、opcode 与 stop；WRG 则把 operand 低
 *          17 位写入 bit15 起，第二个字存放 operand 右移 17 位后的剩余部分，并把
 *          opcode 放在 bit7、stop 放在 bit9。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] word 模板指令序号，乘 8 得到模板内存偏移
 * @param[in] opcode 指令操作码（WROD 或 WRG）
 * @param[in] operand 指令操作数
 * @param[in] map 数据映射编号，写入前自增
 * @param[in] wave 波形发生器编号，写入前自增
 * @param[in] glue 与前后指令的粘接方式
 * @param[in] sync 同步信号选择
 * @param[in] stop 是否在该指令处停止模板执行
 */

static void _ipu_dc_write_tmpl(struct ipu_soc *ipu, int word, uint32_t opcode, uint32_t operand, int map, int wave, int glue, int sync, int stop)
{
    uint32_t reg;

    if (opcode == WRG) {
        reg = sync;
        reg |= (glue << 4);
        reg |= (++wave << 11);
        reg |= ((operand & 0x1FFFF) << 15);
        ipu_dc_tmpl_write(ipu, reg, word * 8);

        reg = (operand >> 17);
        reg |= opcode << 7;
        reg |= (stop << 9);
        ipu_dc_tmpl_write(ipu, reg, word * 8 + 4);
    } else {
        reg = sync;
        reg |= (glue << 4);
        reg |= (++wave << 11);
        reg |= (++map << 15);
        reg |= (operand << 20) & 0xFFF00000;
        ipu_dc_tmpl_write(ipu, reg, word * 8);

        reg = (operand >> 12);
        reg |= opcode << 4;
        reg |= (stop << 9);
        ipu_dc_tmpl_write(ipu, reg, word * 8 + 4);
    }
}

/**
 * @brief 把 DC 通道的某个事件链接到模板地址
 *
 * @details 事件号小于 DC_EVEN_UGDE0 时属于普通行链接事件：把“地址左移 8 位或优先级”
 *          写入 DC_RL_CH(chan, event) 中按事件号奇偶选择的 16 位半区。事件号不小于
 *          DC_EVEN_UGDE0 时属于用户自定义事件（UGDE）：奇数事件只把地址写入 bit16
 *          起的高半区，并在 priority 非 0 时置 bit24；偶数事件重算通道编码（priority
 *          为 0 时填 0x7），按事件所属组选择地址左移 7 位或 8 位，并把优先级与通道
 *          编码一起写入同一寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] chan DC 通道号
 * @param[in] event 事件号（DC_EVT_xxx 或 UGDE 类事件）
 * @param[in] addr 模板微码地址
 * @param[in] priority 事件优先级
 */

static void _ipu_dc_link_event(struct ipu_soc *ipu, int chan, int event, int addr, int priority)
{
    uint32_t reg;
    uint32_t address_shift;

    if (event < DC_EVEN_UGDE0) {
        reg = ipu_dc_read(ipu, DC_RL_CH(chan, event));
        reg &= ~(0xFFFF << (16 * (event & 0x1)));
        reg |= ((addr << 8) | priority) << (16 * (event & 0x1));
        ipu_dc_write(ipu, reg, DC_RL_CH(chan, event));
    } else {
        reg = ipu_dc_read(ipu, DC_UGDE_0((event - DC_EVEN_UGDE0) / 2));

        if ((event - DC_EVEN_UGDE0) & 0x1) {
            reg &= ~(0x2FF << 16);
            reg |= (addr << 16);
            reg |= priority ? (2 << 24) : 0x0;
        } else {
            reg &= ~0xFC00FFFF;

            if (priority) {
                chan = (chan >> 1) + ((((chan & 0x1) + ((chan & 0x2) >> 1))) | (chan >> 3));
            } else {
                chan = 0x7;
            }

            address_shift = ((event - DC_EVEN_UGDE0) >> 1) ? 7 : 8;
            reg |= (addr << address_shift) | (priority << 3) | chan;
        }

        ipu_dc_write(ipu, reg, DC_UGDE_0((event - DC_EVEN_UGDE0) / 2));
    }
}

/*     Y = R *  1.200 + G *  2.343 + B *  .453 + 0.250;
       U = R * -.672 + G * -1.328 + B *  2.000 + 512.250.;
       V = R *  2.000 + G * -1.672 + B * -.328 + 512.250.;*/
static const int rgb2ycbcr_coeff[5][3] = {
    {0x4D,   0x96,   0x1D  },
    {-0x2B,  -0x55,  0x80  },
    {0x80,   -0x6B,  -0x15 },
    {0x0000, 0x0200, 0x0200}, /* B0, B1, B2 */
    {0x2,    0x2,    0x2   }, /* S0, S1, S2 */
};

/*     R = (1.164 * (Y - 16)) + (1.596 * (Cr - 128));
       G = (1.164 * (Y - 16)) - (0.392 * (Cb - 128)) - (0.813 * (Cr - 128));
       B = (1.164 * (Y - 16)) + (2.017 * (Cb - 128); */
static const int ycbcr2rgb_coeff[5][3] = {
    {0x095,  0x000,  0x0CC },
    {0x095,  0x3CE,  0x398 },
    {0x095,  0x0FF,  0x000 },
    {0x3E42, 0x010A, 0x3DD6}, /*B0,B1,B2 */
    {0x1,    0x1,    0x1   }, /*S0,S1,S2 */
};

#define mask_a(a) ((uint32_t)(a) & 0x3FF)
#define mask_b(b) ((uint32_t)(b) & 0x3FFF)

/**
 * @brief 用 5x3 定点系数把 RGB 单分量换算为 YUV 分量
 *
 * @details 按 n 选择系数行（0 为 Y、1 为 U、2 为 V），把 R/G/B 与 3 个系数相乘求和后
 *          右移量除以 16 做第一级定点化，再加上偏移系数乘 4 与舍入量 8，再次除以 16
 *          得到结果，最后饱和到 0 至 255。系数表刻意把缩放项固定为 0x2，以保证转换后
 *          的色键仍能被 DP 正确比较。
 *
 * @param[in] n 目标分量（0 为 Y、1 为 U、2 为 V）
 * @param[in] red 红色分量（0 至 255）
 * @param[in] green 绿色分量（0 至 255）
 * @param[in] blue 蓝色分量（0 至 255）
 *
 * @return 换算并饱和后的分量值（0 至 255）
 */
static int _rgb_to_yuv(int n, int red, int green, int blue)
{
    int c;
    c = red * rgb2ycbcr_coeff[n][0];
    c += green * rgb2ycbcr_coeff[n][1];
    c += blue * rgb2ycbcr_coeff[n][2];
    c /= 16;
    c += rgb2ycbcr_coeff[3][n] * 4;
    c += 8;
    c /= 16;

    if (c < 0) {
        c = 0;
    }

    if (c > 255) {
        c = 255;
    }

    return c;
}

/*
 * Row is for BG:   RGB2YUV YUV2RGB RGB2RGB YUV2YUV CSC_NONE
 * Column is for FG:    RGB2YUV YUV2RGB RGB2RGB YUV2YUV CSC_NONE
 */
static struct dp_csc_param_t dp_csc_array[CSC_NUM][CSC_NUM] = {
    {{DP_COM_CONF_CSC_DEF_BOTH, (void *)&rgb2ycbcr_coeff},
     {0, 0},
     {0, 0},
     {DP_COM_CONF_CSC_DEF_BG, (void *)&rgb2ycbcr_coeff},
     {DP_COM_CONF_CSC_DEF_BG, (void *)&rgb2ycbcr_coeff}                                                                              },
    {{0, 0},
     {DP_COM_CONF_CSC_DEF_BOTH, (void *)&ycbcr2rgb_coeff},
     {DP_COM_CONF_CSC_DEF_BG, (void *)&ycbcr2rgb_coeff},
     {0, 0},
     {DP_COM_CONF_CSC_DEF_BG, (void *)&ycbcr2rgb_coeff}                                                                              },
    {{0, 0},                                               {DP_COM_CONF_CSC_DEF_FG, (void *)&ycbcr2rgb_coeff}, {0, 0}, {0, 0}, {0, 0}},
    {{DP_COM_CONF_CSC_DEF_FG, (void *)&rgb2ycbcr_coeff},   {0, 0},                                             {0, 0}, {0, 0}, {0, 0}},
    {{DP_COM_CONF_CSC_DEF_FG, (void *)&rgb2ycbcr_coeff},   {DP_COM_CONF_CSC_DEF_FG, (void *)&ycbcr2rgb_coeff}, {0, 0}, {0, 0}, {0, 0}}
};

/**
 * @brief 配置 DP 的色彩空间转换矩阵
 *
 * @details mode 不小于 0 时改写 DP_COM_CONF 的 CSC 定义字段（决定对前景、背景或两者
 *          做转换）；操作集指针非空时，把系数表的前三行分别拆成 9 位定点数写入
 *          DP_CSC_A_0 至 DP_CSC_A_3，第四行（偏移量）截取 14 位、与第五行（缩放）
 *          一起写入 DP_CSC_0 与 DP_CSC_1。srm_mode_update 为 true 时置
 *          IPU_SRM_PRI2 的 bit3，请求在下一帧边界同步更新。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dp DP 通道（DP_SYNC、DP_ASYNC0 或 DP_ASYNC1）
 * @param[in] dp_csc_param CSC 参数，mode 为负表示只更新系数；coeff 为指向 5 行 3 列
 *            系数表的指针，可为空
 * @param[in] srm_mode_update 是否请求同步模式更新
 */

void __ipu_dp_csc_setup(struct ipu_soc *ipu, int dp, struct dp_csc_param_t dp_csc_param, bool srm_mode_update)
{
    uint32_t reg;
    const int(*coeff)[5][3];

    if (dp_csc_param.mode >= 0) {
        reg = ipu_dp_read(ipu, DP_COM_CONF(dp));
        reg &= ~DP_COM_CONF_CSC_DEF_MASK;
        reg |= dp_csc_param.mode;
        ipu_dp_write(ipu, reg, DP_COM_CONF(dp));
    }

    coeff = dp_csc_param.coeff;

    if (coeff) {
        ipu_dp_write(ipu, mask_a((*coeff)[0][0]) | (mask_a((*coeff)[0][1]) << 16), DP_CSC_A_0(dp));
        ipu_dp_write(ipu, mask_a((*coeff)[0][2]) | (mask_a((*coeff)[1][0]) << 16), DP_CSC_A_1(dp));
        ipu_dp_write(ipu, mask_a((*coeff)[1][1]) | (mask_a((*coeff)[1][2]) << 16), DP_CSC_A_2(dp));
        ipu_dp_write(ipu, mask_a((*coeff)[2][0]) | (mask_a((*coeff)[2][1]) << 16), DP_CSC_A_3(dp));
        ipu_dp_write(ipu, mask_a((*coeff)[2][2]) | (mask_b((*coeff)[3][0]) << 16) | ((*coeff)[4][0] << 30), DP_CSC_0(dp));
        ipu_dp_write(ipu, mask_b((*coeff)[3][1]) | ((*coeff)[4][1] << 14) | (mask_b((*coeff)[3][2]) << 16) | ((*coeff)[4][2] << 30), DP_CSC_1(dp));
    }

    if (srm_mode_update) {
        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);
    }
}

/**
 * @brief 初始化 DP 通道的色彩空间转换
 *
 * @details 由 channel 决定操作 DP_SYNC 还是 DP_ASYNC0，并标记是前景（partial）还是
 *          背景；按输入、输出色彩空间把前景或背景的 CSC 类型设为 RGB2YUV、YUV2RGB、
 *          RGB2RGB 或 YUV2YUV。若色键当前是按 RGB 保存、色键比较已使能，且前景与
 *          背景的 CSC 组合会把色键送进 YUV 域，则用 _rgb_to_yuv 把色键就地转换为
 *          YUV 后写回 DP_GRAPH_WIND_CTRL，并清除 color_key_4rgb 标记。最后以
 *          dp_csc_array[背景类型][前景类型] 查表调用 __ipu_dp_csc_setup，并请求同步更新。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 相关通道
 * @param[in] in_pixel_fmt 输入像素格式
 * @param[in] out_pixel_fmt 输出像素格式
 *
 * @return 成功返回 0；通道不是 MEM_FG_SYNC、MEM_BG_SYNC 或 MEM_BG_ASYNC0 时返回 -EINVAL
 */

int _ipu_dp_init(struct ipu_soc *ipu, ipu_channel_t channel, uint32_t in_pixel_fmt, uint32_t out_pixel_fmt)
{
    int      in_fmt, out_fmt;
    int      dp;
    int      partial = false;
    uint32_t reg;

    if (channel == MEM_FG_SYNC) {
        dp      = DP_SYNC;
        partial = true;
    } else if (channel == MEM_BG_SYNC) {
        dp      = DP_SYNC;
        partial = false;
    } else if (channel == MEM_BG_ASYNC0) {
        dp      = DP_ASYNC0;
        partial = false;
    } else {
        return -EINVAL;
    }

    in_fmt  = format_to_colorspace(in_pixel_fmt);
    out_fmt = format_to_colorspace(out_pixel_fmt);

    if (partial) {
        if (in_fmt == RGB) {
            if (out_fmt == RGB) {
                ipu->fg_csc_type = RGB2RGB;
            } else {
                ipu->fg_csc_type = RGB2YUV;
            }
        } else {
            if (out_fmt == RGB) {
                ipu->fg_csc_type = YUV2RGB;
            } else {
                ipu->fg_csc_type = YUV2YUV;
            }
        }
    } else {
        if (in_fmt == RGB) {
            if (out_fmt == RGB) {
                ipu->bg_csc_type = RGB2RGB;
            } else {
                ipu->bg_csc_type = RGB2YUV;
            }
        } else {
            if (out_fmt == RGB) {
                ipu->bg_csc_type = YUV2RGB;
            } else {
                ipu->bg_csc_type = YUV2YUV;
            }
        }
    }

    /* Transform color key from rgb to yuv if CSC is enabled */
    reg = ipu_dp_read(ipu, DP_COM_CONF(dp));

    if (ipu->color_key_4rgb && (reg & DP_COM_CONF_GWCKE) &&
        (((ipu->fg_csc_type == RGB2YUV) && (ipu->bg_csc_type == YUV2YUV)) || ((ipu->fg_csc_type == YUV2YUV) && (ipu->bg_csc_type == RGB2YUV)) ||
         ((ipu->fg_csc_type == YUV2YUV) && (ipu->bg_csc_type == YUV2YUV)) || ((ipu->fg_csc_type == YUV2RGB) && (ipu->bg_csc_type == YUV2RGB)))) {
        int      red, green, blue;
        int      y, u, v;
        uint32_t color_key = ipu_dp_read(ipu, DP_GRAPH_WIND_CTRL(dp)) & 0xFFFFFFL;

        dev_dbg(ipu->dev, "_ipu_dp_init color key 0x%x need change to yuv fmt!\n", color_key);

        red       = (color_key >> 16) & 0xFF;
        green     = (color_key >> 8) & 0xFF;
        blue      = color_key & 0xFF;

        y         = _rgb_to_yuv(0, red, green, blue);
        u         = _rgb_to_yuv(1, red, green, blue);
        v         = _rgb_to_yuv(2, red, green, blue);
        color_key = (y << 16) | (u << 8) | v;

        reg       = ipu_dp_read(ipu, DP_GRAPH_WIND_CTRL(dp)) & 0xFF000000L;
        ipu_dp_write(ipu, reg | color_key, DP_GRAPH_WIND_CTRL(dp));
        ipu->color_key_4rgb = false;

        dev_dbg(ipu->dev, "_ipu_dp_init color key change to yuv fmt 0x%x!\n", color_key);
    }

    __ipu_dp_csc_setup(ipu, dp, dp_csc_array[ipu->bg_csc_type][ipu->fg_csc_type], true);

    return 0;
}

/**
 * @brief 撤销 DP 通道的色彩空间转换
 *
 * @details 按通道定位 DP 与前景/背景属性，把对应的 CSC 类型置为 CSC_NONE，再以
 *          更新后的类型查 dp_csc_array 重新配置矩阵；由于不请求同步更新，配置在
 *          写寄存器后立即生效。通道不合法时直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 相关通道
 */

void _ipu_dp_uninit(struct ipu_soc *ipu, ipu_channel_t channel)
{
    int dp;
    int partial = false;

    if (channel == MEM_FG_SYNC) {
        dp      = DP_SYNC;
        partial = true;
    } else if (channel == MEM_BG_SYNC) {
        dp      = DP_SYNC;
        partial = false;
    } else if (channel == MEM_BG_ASYNC0) {
        dp      = DP_ASYNC0;
        partial = false;
    } else {
        return;
    }

    if (partial) {
        ipu->fg_csc_type = CSC_NONE;
    } else {
        ipu->bg_csc_type = CSC_NONE;
    }

    __ipu_dp_csc_setup(ipu, dp, dp_csc_array[ipu->bg_csc_type][ipu->fg_csc_type], false);
}

/**
 * @brief 初始化一个 DC 写通道的事件链接与工作模式
 *
 * @details 同步通道（1 或 5）：隔行时把 NL、EOL、NEW_DATA 链接到模板地址 0，优先级
 *          依次为 3、2、1；逐行时按 di 选择两组不同地址（di 为 0 用 5、6、12，di 为
 *          1 用 2、3、1），并在像素格式为打包 YUV422（YUYV/UYVY/YVYU/VYUY）时额外
 *          链接奇偶 UGDE 事件以支持两字节像素。随后把 NF、NFIELD、EOF、EOFIELD、
 *          NEW_CHAN、NEW_ADDR 六个事件以优先级 0 链接，组装 DC_WR_CH_CONF：低 2 位
 *          固定写 0x2，bit2 起写入 DI 编号、bit3 起写入同步显示 ID，隔行时再置
 *          场模式位（bit9）。
 *          异步通道（8 或 9）只把 NEW_DATA_W_0/1 链接到模板 0x64，并使用串行显示 ID。
 *          最后写 DC_WR_CH_CONF、把 DC_WR_CH_ADDR 清零，并把 DC_GEN 置为 0x84。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dc_chan DC 通道号（1、5、8 或 9）
 * @param[in] di 显示接口编号
 * @param[in] interlaced 是否为隔行模式
 * @param[in] pixel_fmt 像素格式，用于判断是否需要额外的 UGDE 链接
 */

void _ipu_dc_init(struct ipu_soc *ipu, int dc_chan, int di, bool interlaced, uint32_t pixel_fmt)
{
    uint32_t reg = 0;

    if ((dc_chan == 1) || (dc_chan == 5)) {
        if (interlaced) {
            _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NL, 0, 3);
            _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOL, 0, 2);
            _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA, 0, 1);
        } else {
            if (di) {
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NL, 2, 3);
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOL, 3, 2);
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA, 1, 1);

                if ((pixel_fmt == IPU_PIX_FMT_YUYV) || (pixel_fmt == IPU_PIX_FMT_UYVY) || (pixel_fmt == IPU_PIX_FMT_YVYU) ||
                    (pixel_fmt == IPU_PIX_FMT_VYUY)) {
                    _ipu_dc_link_event(ipu, dc_chan, DC_ODD_UGDE1, 9, 5);
                    _ipu_dc_link_event(ipu, dc_chan, DC_EVEN_UGDE1, 8, 5);
                }
            } else {
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NL, 5, 3);
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOL, 6, 2);
                _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA, 12, 1);

                if ((pixel_fmt == IPU_PIX_FMT_YUYV) || (pixel_fmt == IPU_PIX_FMT_UYVY) || (pixel_fmt == IPU_PIX_FMT_YVYU) ||
                    (pixel_fmt == IPU_PIX_FMT_VYUY)) {
                    _ipu_dc_link_event(ipu, dc_chan, DC_ODD_UGDE0, 10, 5);
                    _ipu_dc_link_event(ipu, dc_chan, DC_EVEN_UGDE0, 11, 5);
                }
            }
        }

        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NF, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NFIELD, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOF, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOFIELD, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR, 0, 0);

        reg = 0x2;
        reg |= DC_DISP_ID_SYNC(di) << DC_WR_CH_CONF_PROG_DISP_ID_OFFSET;
        reg |= di << 2;

        if (interlaced) {
            reg |= DC_WR_CH_CONF_FIELD_MODE;
        }
    } else if ((dc_chan == 8) || (dc_chan == 9)) {
        /* async channels */
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_W_0, 0x64, 1);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_W_1, 0x64, 1);

        reg = 0x3;
        reg |= DC_DISP_ID_SERIAL << DC_WR_CH_CONF_PROG_DISP_ID_OFFSET;
    }

    ipu_dc_write(ipu, reg, DC_WR_CH_CONF(dc_chan));

    ipu_dc_write(ipu, 0x00000000, DC_WR_CH_ADDR(dc_chan));

    ipu_dc_write(ipu, 0x00000084, DC_GEN);
}

/**
 * @brief 解除一个 DC 写通道的模板事件链接
 *
 * @details 同步通道（1 或 5）把 NL、EOL、NEW_DATA、NF、NFIELD、EOF、EOFIELD、
 *          NEW_CHAN、NEW_ADDR 以及四个 UGDE 事件全部重链接为地址 0、优先级 0；
 *          异步通道（8 或 9）把读写各 6 个事件同样清零。其他通道不做任何操作。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] dc_chan DC 通道号
 */

void _ipu_dc_uninit(struct ipu_soc *ipu, int dc_chan)
{
    if ((dc_chan == 1) || (dc_chan == 5)) {
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NL, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOL, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NF, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NFIELD, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOF, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_EOFIELD, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_ODD_UGDE0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVEN_UGDE0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_ODD_UGDE1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVEN_UGDE1, 0, 0);
    } else if ((dc_chan == 8) || (dc_chan == 9)) {
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR_W_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR_W_1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN_W_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN_W_1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_W_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_W_1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR_R_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_ADDR_R_1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN_R_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_CHAN_R_1, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_R_0, 0, 0);
        _ipu_dc_link_event(ipu, dc_chan, DC_EVT_NEW_DATA_R_1, 0, 0);
    }
}

/**
 * @brief 查询显示通道是否工作在隔行模式
 *
 * @details MEM_DC_SYNC 读 DC_WR_CH_CONF_1，MEM_BG_SYNC 与 MEM_FG_SYNC 读
 *          DC_WR_CH_CONF_5，取其中的场模式位并归一化为 0 或 1；其他通道返回 0。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 *
 * @return 隔行返回 1，逐行或通道不支持时返回 0
 */

int _ipu_disp_chan_is_interlaced(struct ipu_soc *ipu, ipu_channel_t channel)
{
    if (channel == MEM_DC_SYNC) {
        return !!(ipu_dc_read(ipu, DC_WR_CH_CONF_1) & DC_WR_CH_CONF_FIELD_MODE);
    } else if ((channel == MEM_BG_SYNC) || (channel == MEM_FG_SYNC)) {
        return !!(ipu_dc_read(ipu, DC_WR_CH_CONF_5) & DC_WR_CH_CONF_FIELD_MODE);
    }

    return 0;
}

/**
 * @brief 使能 DC 同步通道并把像素时钟接到对应 DI
 *
 * @details 只有 MEM_DC_SYNC（DC 通道 1）与 MEM_BG_SYNC（DC 通道 5）会继续执行，
 *          其他通道直接返回。背景同步通道会先置 IPU_SRM_PRI2 的 bit3 请求同步更新。
 *          随后取该 DC 通道已分配的 DI 编号，若另一条同步通道占用同一 DI，则改写
 *          对方通道的 DI ID 字段以让出该 DI；再把本通道 DC_WR_CH_CONF 的程序类型
 *          字段置为 4，最后对相应像素时钟执行 prepare_enable。
 *          文件中的 @c \#if @c 0 块保留了基于 DP 帧结束中断的旧实现，未参与编译。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 *
 * @note 函数开头只处理 MEM_DC_SYNC 与 MEM_BG_SYNC，其余通道（包括 MEM_FG_SYNC）
 *       在 else 分支直接返回；因此后面专门针对 MEM_FG_SYNC 的“使能前景通道”分支
 *       永远不可达，前景平面的 DP_COM_CONF_FG_EN 实际不会被本函数打开。
 *       属代码现状，本批仅登记不改。
 */

void _ipu_dp_dc_enable(struct ipu_soc *ipu, ipu_channel_t channel)
{
    int      di;
    uint32_t reg;
    uint32_t dc_chan;
#if 0
    int irq = 0;
#endif /* 0 */

#if 0

    if (channel == MEM_FG_SYNC)
        irq = IPU_IRQ_DP_SF_END;
    else if (channel == MEM_DC_SYNC)
#endif /* 0 */
    if (channel == MEM_DC_SYNC) {
        dc_chan = 1;
    } else if (channel == MEM_BG_SYNC) {
        dc_chan = 5;
    } else {
        return;
    }

    if (channel == MEM_FG_SYNC) {
        /* Enable FG channel */
        reg = ipu_dp_read(ipu, DP_COM_CONF(DP_SYNC));
        ipu_dp_write(ipu, reg | DP_COM_CONF_FG_EN, DP_COM_CONF(DP_SYNC));

        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);
        return;
    } else if (channel == MEM_BG_SYNC) {
        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);
    }

    di  = ipu->dc_di_assignment[dc_chan];

    /* Make sure other DC sync channel is not assigned same DI */
    reg = ipu_dc_read(ipu, DC_WR_CH_CONF(6 - dc_chan));

    if ((di << 2) == (reg & DC_WR_CH_CONF_PROG_DI_ID)) {
        reg &= ~DC_WR_CH_CONF_PROG_DI_ID;
        reg |= di ? 0 : DC_WR_CH_CONF_PROG_DI_ID;
        ipu_dc_write(ipu, reg, DC_WR_CH_CONF(6 - dc_chan));
    }

    reg = ipu_dc_read(ipu, DC_WR_CH_CONF(dc_chan));
    reg |= 4 << DC_WR_CH_CONF_PROG_TYPE_OFFSET;
    ipu_dc_write(ipu, reg, DC_WR_CH_CONF(dc_chan));

    clock_prepare_enable(ipu->pixel_clock[di]);
}

/**
 * @brief DC 帧结束中断处理函数
 *
 * @details 由中断号区分 DC 通道：IPU_IRQ_DC_FC_1 对应通道 1，其余按通道 5 处理。
 *          若当前不在通道交换流程中（dc_swap 为假），先清除该通道 DC_WR_CH_CONF 的
 *          程序类型字段，再按该通道的 DI 分配清除 IPU_DISP_GEN 中 DI0 或 DI1 的
 *          计数器释放位，从而停止像素计数；无论是否交换，最后都完成 dc_comp 并返回
 *          IRQ_HANDLED。
 *
 * @param[in] irq 中断号
 * @param[in] dev_id 指向 ipu_soc 的上下文指针
 *
 * @return IRQ_HANDLED
 */

static irqreturn_t dc_irq_handler(int irq, void *dev_id)
{
    struct ipu_soc    *ipu  = dev_id;
    struct completion *comp = &ipu->dc_comp;
    uint32_t           reg;
    uint32_t           dc_chan;

    if (irq == IPU_IRQ_DC_FC_1) {
        dc_chan = 1;
    } else {
        dc_chan = 5;
    }

    if (!ipu->dc_swap) {
        reg = ipu_dc_read(ipu, DC_WR_CH_CONF(dc_chan));
        reg &= ~DC_WR_CH_CONF_PROG_TYPE_MASK;
        ipu_dc_write(ipu, reg, DC_WR_CH_CONF(dc_chan));

        reg = ipu_cm_read(ipu, IPU_DISP_GEN);

        if (ipu->dc_di_assignment[dc_chan]) {
            reg &= ~DI1_COUNTER_RELEASE;
        } else {
            reg &= ~DI0_COUNTER_RELEASE;
        }

        ipu_cm_write(ipu, reg, IPU_DISP_GEN);
    }

    complete(comp);
    return IRQ_HANDLED;
}

/**
 * @brief 关闭 DC 同步通道或前景通道
 *
 * @details 先记录 dc_swap 供中断处理与后续交换使用。MEM_DC_SYNC 对应 DC 通道 1 与
 *          中断 IPU_IRQ_DC_FC_1；MEM_BG_SYNC 对应通道 5 与中断 IPU_IRQ_DP_SF_END，
 *          两者都注册中断并最多等待 50ms 让硬件在帧边界完成关闭，随后释放中断；
 *          swap 为真时把当前通道配置搬到 6 减 dc_chan 的另一通道，并清除旧通道的
 *          程序类型、翻转其 DI ID。MEM_FG_SYNC 走单独路径：若 CSC 定义只作用于前景
 *          则清除该定义，清除前景使能并请求同步更新，在背景通道仍忙时先清除 DP 帧
 *          结束中断状态，再以 2ms 为步长轮询最多 50ms 等待该状态置位，然后返回；
 *          其他通道直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 要关闭的显示通道
 * @param[in] swap 是否在关闭后交换两条同步通道的配置
 *
 * @note 调试日志 “DC stop timeout - %d * 10ms” 中的 5 减 ret 把等待函数返回的 jiffies
 *       剩余量当作 10ms 单位换算，数值没有实际含义。属代码现状，本批仅登记不改。
 */

void _ipu_dp_dc_disable(struct ipu_soc *ipu, ipu_channel_t channel, bool swap)
{
    int      ret;
    uint32_t reg;
    uint32_t csc;
    uint32_t dc_chan;
    int      irq     = 0;
    int      timeout = 50;

    ipu->dc_swap     = swap;

    if (channel == MEM_DC_SYNC) {
        dc_chan = 1;
        irq     = IPU_IRQ_DC_FC_1;
    } else if (channel == MEM_BG_SYNC) {
        dc_chan = 5;
        irq     = IPU_IRQ_DP_SF_END;
    } else if (channel == MEM_FG_SYNC) {
        /* Disable FG channel */
        dc_chan = 5;

        reg     = ipu_dp_read(ipu, DP_COM_CONF(DP_SYNC));
        csc     = reg & DP_COM_CONF_CSC_DEF_MASK;

        if (csc == DP_COM_CONF_CSC_DEF_FG) {
            reg &= ~DP_COM_CONF_CSC_DEF_MASK;
        }

        reg &= ~DP_COM_CONF_FG_EN;
        ipu_dp_write(ipu, reg, DP_COM_CONF(DP_SYNC));

        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);

        if (ipu_is_channel_busy(ipu, MEM_BG_SYNC)) {
            ipu_cm_write(ipu, IPUIRQ_2_MASK(IPU_IRQ_DP_SF_END), IPUIRQ_2_STATREG(IPU_IRQ_DP_SF_END));

            while ((ipu_cm_read(ipu, IPUIRQ_2_STATREG(IPU_IRQ_DP_SF_END)) & IPUIRQ_2_MASK(IPU_IRQ_DP_SF_END)) == 0) {
                msleep(2);
                timeout -= 2;

                if (timeout <= 0) {
                    break;
                }
            }
        }

        return;
    } else {
        return;
    }

    init_completion(&ipu->dc_comp);
    ret = ipu_request_irq(ipu, irq, dc_irq_handler, 0, NULL, ipu);

    if (ret < 0) {
        dev_err(ipu->dev, "DC irq %d in use\n", irq);
        return;
    }

    ret = wait_for_completion_timeout(&ipu->dc_comp, msecs_to_jiffies(50));
    ipu_free_irq(ipu, irq, ipu);
    dev_dbg(ipu->dev, "DC stop timeout - %d * 10ms\n", 5 - ret);

    if (ipu->dc_swap) {
        /* Swap DC channel 1 and 5 settings, and disable old dc chan */
        reg = ipu_dc_read(ipu, DC_WR_CH_CONF(dc_chan));
        ipu_dc_write(ipu, reg, DC_WR_CH_CONF(6 - dc_chan));
        reg &= ~DC_WR_CH_CONF_PROG_TYPE_MASK;
        reg ^= DC_WR_CH_CONF_PROG_DI_ID;
        ipu_dc_write(ipu, reg, DC_WR_CH_CONF(dc_chan));
    }
}

/**
 * @brief 建立 DC 的像素格式到数据映射表
 *
 * @details 依次配置映射 0 至 14，每个映射都先清除字节指针，再为 3 个字节分别设置
 *          比特偏移与取位掩码：0 为 RGB24（每字节 8 位）、1 为 RGB666（每通道取高
 *          6 位）、2 为 YUV444、3 为 RGB565、4 为 LVDS666、5 与 6 为 VYUY 的奇偶
 *          两个 16 位字、7 至 12 通过 _ipu_dc_map_link 复用 5/6 的字节配置形成 UYVY、
 *          YUYV、YVYU 的变体、13 用于 GBR24 与 VYU444 的通道重排、14 用于 BGR24。
 *          这些映射编号与 _ipu_pixfmt_to_map 的返回值一一对应。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void _ipu_init_dc_mappings(struct ipu_soc *ipu)
{
    /* IPU_PIX_FMT_RGB24 */
    _ipu_dc_map_clear(ipu, 0);
    _ipu_dc_map_config(ipu, 0, 0, 7, 0xFF);
    _ipu_dc_map_config(ipu, 0, 1, 15, 0xFF);
    _ipu_dc_map_config(ipu, 0, 2, 23, 0xFF);

    /* IPU_PIX_FMT_RGB666 */
    _ipu_dc_map_clear(ipu, 1);
    _ipu_dc_map_config(ipu, 1, 0, 5, 0xFC);
    _ipu_dc_map_config(ipu, 1, 1, 11, 0xFC);
    _ipu_dc_map_config(ipu, 1, 2, 17, 0xFC);

    /* IPU_PIX_FMT_YUV444 */
    _ipu_dc_map_clear(ipu, 2);
    _ipu_dc_map_config(ipu, 2, 0, 15, 0xFF);
    _ipu_dc_map_config(ipu, 2, 1, 23, 0xFF);
    _ipu_dc_map_config(ipu, 2, 2, 7, 0xFF);

    /* IPU_PIX_FMT_RGB565 */
    _ipu_dc_map_clear(ipu, 3);
    _ipu_dc_map_config(ipu, 3, 0, 4, 0xF8);
    _ipu_dc_map_config(ipu, 3, 1, 10, 0xFC);
    _ipu_dc_map_config(ipu, 3, 2, 15, 0xF8);

    /* IPU_PIX_FMT_LVDS666 */
    _ipu_dc_map_clear(ipu, 4);
    _ipu_dc_map_config(ipu, 4, 0, 5, 0xFC);
    _ipu_dc_map_config(ipu, 4, 1, 13, 0xFC);
    _ipu_dc_map_config(ipu, 4, 2, 21, 0xFC);

    /* IPU_PIX_FMT_VYUY 16bit width */
    _ipu_dc_map_clear(ipu, 5);
    _ipu_dc_map_config(ipu, 5, 0, 7, 0xFF);
    _ipu_dc_map_config(ipu, 5, 1, 0, 0x0);
    _ipu_dc_map_config(ipu, 5, 2, 15, 0xFF);
    _ipu_dc_map_clear(ipu, 6);
    _ipu_dc_map_config(ipu, 6, 0, 0, 0x0);
    _ipu_dc_map_config(ipu, 6, 1, 7, 0xFF);
    _ipu_dc_map_config(ipu, 6, 2, 15, 0xFF);

    /* IPU_PIX_FMT_UYUV 16bit width */
    _ipu_dc_map_clear(ipu, 7);
    _ipu_dc_map_link(ipu, 7, 6, 0, 6, 1, 6, 2);
    _ipu_dc_map_clear(ipu, 8);
    _ipu_dc_map_link(ipu, 8, 5, 0, 5, 1, 5, 2);

    /* IPU_PIX_FMT_YUYV 16bit width */
    _ipu_dc_map_clear(ipu, 9);
    _ipu_dc_map_link(ipu, 9, 5, 2, 5, 1, 5, 0);
    _ipu_dc_map_clear(ipu, 10);
    _ipu_dc_map_link(ipu, 10, 5, 1, 5, 2, 5, 0);

    /* IPU_PIX_FMT_YVYU 16bit width */
    _ipu_dc_map_clear(ipu, 11);
    _ipu_dc_map_link(ipu, 11, 5, 1, 5, 2, 5, 0);
    _ipu_dc_map_clear(ipu, 12);
    _ipu_dc_map_link(ipu, 12, 5, 2, 5, 1, 5, 0);

    /* IPU_PIX_FMT_GBR24 */
    /* IPU_PIX_FMT_VYU444 */
    _ipu_dc_map_clear(ipu, 13);
    _ipu_dc_map_link(ipu, 13, 0, 2, 0, 0, 0, 1);

    /* IPU_PIX_FMT_BGR24 */
    _ipu_dc_map_clear(ipu, 14);
    _ipu_dc_map_link(ipu, 14, 0, 2, 0, 1, 0, 0);
}

/**
 * @brief 查询像素格式对应的 DC 数据映射编号
 *
 * @details 映射关系为：GENERIC 与 RGB24 用 0、RGB666 用 1、YUV444 用 2、RGB565 用 3、
 *          LVDS666 用 4、VYUY 用 6、UYVY 用 8、YUYV 用 10、YVYU 用 12、GBR24 与
 *          VYU444 用 13、BGR24 用 14。打包 YUV 格式返回的是 link 映射对中较大的
 *          编号，模板配置时会用“返回值减一”取到与之配对的奇数字节映射。
 *
 * @param[in] fmt 像素格式（IPU_PIX_FMT_xxx）
 *
 * @return 映射编号；不支持的格式返回 -1
 */

int _ipu_pixfmt_to_map(uint32_t fmt)
{
    switch (fmt) {
        case IPU_PIX_FMT_GENERIC:
        case IPU_PIX_FMT_RGB24:
            return 0;

        case IPU_PIX_FMT_RGB666:
            return 1;

        case IPU_PIX_FMT_YUV444:
            return 2;

        case IPU_PIX_FMT_RGB565:
            return 3;

        case IPU_PIX_FMT_LVDS666:
            return 4;

        case IPU_PIX_FMT_VYUY:
            return 6;

        case IPU_PIX_FMT_UYVY:
            return 8;

        case IPU_PIX_FMT_YUYV:
            return 10;

        case IPU_PIX_FMT_YVYU:
            return 12;

        case IPU_PIX_FMT_GBR24:
        case IPU_PIX_FMT_VYU444:
            return 13;

        case IPU_PIX_FMT_BGR24:
            return 14;
        default:
            break;
    }

    return -1;
}

/**
 * @brief 只更新 DP 的 CSC 系数表
 *
 * @details 按通道定位 DP 通道，把 mode 置为 -1（表示不改变 CSC 定义字段），仅以
 *          param 作为系数表调用 __ipu_dp_csc_setup，并请求同步更新。通道不合法时
 *          直接返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 相关通道
 * @param[in] param 系数表，实际按下游 5 行 3 列读取：前 3 行为转换系数，第 4 行为
 *            偏移量，第 5 行为缩放
 *
 * @note param 声明为 int32_t[][3]，但 __ipu_dp_csc_setup 会按 5 行 3 列访问第 3、4 行，
 *       调用者若只提供 3 行会越界读取。属代码现状，本批仅登记不改。
 */
void _ipu_dp_set_csc_coefficients(struct ipu_soc *ipu, ipu_channel_t channel, int32_t param[][3])
{
    int                   dp;
    struct dp_csc_param_t dp_csc_param;

    if (channel == MEM_FG_SYNC) {
        dp = DP_SYNC;
    } else if (channel == MEM_BG_SYNC) {
        dp = DP_SYNC;
    } else if (channel == MEM_BG_ASYNC0) {
        dp = DP_ASYNC0;
    } else {
        return;
    }

    dp_csc_param.mode  = -1;
    dp_csc_param.coeff = param;
    __ipu_dp_csc_setup(ipu, dp, dp_csc_param, true);
}

/**
 * @brief 对外导出的 DP CSC 系数设置接口
 *
 * @details 直接转调 _ipu_dp_set_csc_coefficients，行为与其完全一致：只更新系数表、
 *          不改变 CSC 定义字段，并请求同步更新。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 相关通道
 * @param[in] param 系数表，需要 5 行 3 列（3 行系数、1 行偏移、1 行缩放）
 */

void ipu_set_csc_coefficients(struct ipu_soc *ipu, ipu_channel_t channel, int32_t param[][3])
{
    _ipu_dp_set_csc_coefficients(ipu, channel, param);
}

EXPORT_SYMBOL(ipu_set_csc_coefficients);

/**
 * @brief 按 IPU 限制修正场同步后沿的行数
 *
 * @details IPU 要求垂直后沿至少为 2 行（否则同步信号无效）。当后沿小于 2 时，先尝试
 *          从前沿借出差额，前沿不够再尝试从同步脉宽借；两者都不足时只打印错误日志，
 *          此时后沿仍保持小于 2 的非法值。发生任何修正或失败都会打印一条警告日志。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in,out] v_start_width 垂直前沿行数，需要时被减小
 * @param[in,out] v_sync_width 垂直同步脉宽行数，在前沿不足时被减小
 * @param[in,out] v_end_width 垂直后沿行数，被修正为 2
 */
void adapt_panel_to_ipu_restricitions(struct ipu_soc *ipu, uint16_t *v_start_width, uint16_t *v_sync_width, uint16_t *v_end_width)
{
    if (*v_end_width < 2) {
        uint16_t diff = 2 - *v_end_width;

        if (*v_start_width >= diff) {
            *v_end_width   = 2;
            *v_start_width = *v_start_width - diff;
        } else if (*v_sync_width > diff) {
            *v_end_width  = 2;
            *v_sync_width = *v_sync_width - diff;
        } else {
            dev_err(ipu->dev, "WARNING: try to adapt timming, but failed\n");
        }

        dev_err(ipu->dev, "WARNING: adapt panel end blank lines\n");
    }
}

/**
 * @brief 初始化同步 LCD 面板的 DI 时序与 DC 模板
 *
 * @details 步骤依次为：同步脉宽为 0 时返回 -EINVAL；按 IPU 限制修正垂直后沿；计算
 *          行、场总周期。接着选择像素时钟源：取 DI 时钟的父时钟，若该父时钟是
 *          ldb_di0 或 ldb_di1 则保持特殊父源，直接令像素时钟选择器指向 DI 时钟；
 *          否则先尝试 IPU 内部时钟，在未要求内部时钟且 round 后误差超过千分之五时
 *          改配外部 DI 时钟再切换。然后对像素时钟执行 round 与 set，休眠 5ms，用
 *          父时钟频率除以实际像素频率得到分频值，为 0 时报错返回。
 *          加锁后配置 SYNC_WAVE 的访问/分量长度与 DI_PIN15 的跳变时序，查映射编号
 *          （小于 0 时解锁并返回 -EINVAL），清除 DI_GENERAL 除 bit20/21 以外的内容。
 *          隔行模式下按硬件版本分两套 9 个计数器的时序（新版按半行/半场计数并设置
 *          极性、y_sel 与 SCR 值，旧版用场偏移处理奇偶场首行）；逐行模式下配置
 *          内外部 HSYNC、VSYNC 与有效数据计数器，disp 为 1 时额外配置 VGA 延迟同步，
 *          并清空未使用的计数器。随后按 disp 写入两套模板微码，打包 YUV422 格式还会
 *          写入额外的模板与 UGDE 用户事件。最后设置行场同步极性、YUV 格式的时钟
 *          反相位、固定置位 DISP_CLK 极性，写 DI_SYNC_AS_GEN 选择内部同步源、写
 *          DI_POL 的数据/使能极性，并把面板宽度写入 DC_DISP_CONF2，解锁后返回 0。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] disp 面板所接的显示接口编号
 * @param[in] pixel_clock 期望像素时钟频率（Hz）
 * @param[in] width 面板宽度（像素）
 * @param[in] height 面板高度（像素）
 * @param[in] pixel_fmt 像素格式（IPU_PIX_FMT_xxx）
 * @param[in] h_start_width 行同步脉冲到有效数据之间的像素时钟数
 * @param[in] h_sync_width 行同步脉宽（像素时钟数）
 * @param[in] h_end_width 有效数据结束到下一行行同步之间的像素时钟数
 * @param[in] v_start_width 场同步脉冲到有效数据之间的行数
 * @param[in] v_sync_width 场同步脉宽（行数）
 * @param[in] v_end_width 有效数据结束到下一帧场同步之间的行数
 * @param[in] v_to_h_sync 场同步相对行同步的延迟（内部以像素时钟数换算）
 * @param[in] sig 显示接口信号配置（内部/外部时钟、隔行、奇偶场、各极性等）
 *
 * @return 成功返回 0；同步脉宽为 0、时钟源或频率设置失败、映射编号非法时返回负错误码
 *
 * @note 用 clock_get 取得的 ldb_di0 与 ldb_di1 句柄只在“特殊父源”分支里 clock_put，
 *       走内部时钟分支以及之后任一错误返回路径时都不归还，存在时钟引用泄漏。
 *       属代码现状，本批仅登记不改。
 */
int32_t ipu_init_sync_panel(
    struct ipu_soc *ipu, int disp, uint32_t pixel_clock, uint16_t width, uint16_t height, uint32_t pixel_fmt, uint16_t h_start_width,
    uint16_t h_sync_width, uint16_t h_end_width, uint16_t v_start_width, uint16_t v_sync_width, uint16_t v_end_width, uint32_t v_to_h_sync,
    ipu_di_signal_cfg_t sig)
{
    uint32_t    field0_offset = 0;
    uint32_t    field1_offset;
    uint32_t    reg;
    uint32_t    di_gen, vsync_cnt;
    uint32_t    div, rounded_pixel_clock;
    uint32_t    h_total, v_total;
    int         map;
    int         ret;
    struct clk *ldb_di0_clock, *ldb_di1_clock;
    struct clk *di_parent;

    dev_dbg(ipu->dev, "panel size = %d x %d\n", width, height);

    if ((v_sync_width == 0) || (h_sync_width == 0)) {
        return -EINVAL;
    }

    adapt_panel_to_ipu_restricitions(ipu, &v_start_width, &v_sync_width, &v_end_width);
    h_total = width + h_sync_width + h_start_width + h_end_width;
    v_total = height + v_sync_width + v_start_width + v_end_width;

    /* Init clocking */
    dev_dbg(ipu->dev, "pixel clk = %d\n", pixel_clock);

    di_parent = clock_get_parent(ipu->di_clock_sel[disp]);

    if (!di_parent) {
        dev_err(ipu->dev, "get di clk parent fail\n");
        return -EINVAL;
    }

    ldb_di0_clock = clock_get(ipu->dev, "ldb_di0");

    if (IS_ERR(ldb_di0_clock)) {
        dev_err(ipu->dev, "clock_get di0 failed");
        return PTR_ERR(ldb_di0_clock);
    }

    ldb_di1_clock = clock_get(ipu->dev, "ldb_di1");

    if (IS_ERR(ldb_di1_clock)) {
        dev_err(ipu->dev, "clock_get di1 failed");
        return PTR_ERR(ldb_di1_clock);
    }

    if (ldb_di0_clock == di_parent || ldb_di1_clock == di_parent) {
        /* if di clk parent is tve/ldb, then keep it;*/
        dev_dbg(ipu->dev, "use special clk parent\n");
        ret = clock_set_parent(ipu->pixel_clock_sel[disp], ipu->di_clock[disp]);

        if (ret) {
            dev_err(ipu->dev, "set pixel clk error:%d\n", ret);
            return ret;
        }

        clock_put(ldb_di0_clock);
        clock_put(ldb_di1_clock);
    } else {
        /* try ipu clk first*/
        dev_dbg(ipu->dev, "try ipu internal clk\n");
        ret = clock_set_parent(ipu->pixel_clock_sel[disp], ipu->ipu_clock);

        if (ret) {
            dev_err(ipu->dev, "set pixel clk error:%d\n", ret);
            return ret;
        }

        rounded_pixel_clock = clock_round_rate(ipu->pixel_clock[disp], pixel_clock);
        dev_dbg(ipu->dev, "rounded pix clk:%d\n", rounded_pixel_clock);

        /*
         * we will only use 1/2 fraction for ipu clk,
         * so if the clk rate is not fit, try ext clk.
         */
        if (!sig.int_clock &&
            ((rounded_pixel_clock >= pixel_clock + pixel_clock / 200) || (rounded_pixel_clock <= pixel_clock - pixel_clock / 200))) {
            dev_dbg(ipu->dev, "try ipu ext di clk\n");

            rounded_pixel_clock = clock_round_rate(ipu->di_clock[disp], pixel_clock);
            ret                 = clock_set_rate(ipu->di_clock[disp], rounded_pixel_clock);

            if (ret) {
                dev_err(ipu->dev, "set di clk rate error:%d\n", ret);
                return ret;
            }

            dev_dbg(ipu->dev, "di clk:%d\n", rounded_pixel_clock);
            ret = clock_set_parent(ipu->pixel_clock_sel[disp], ipu->di_clock[disp]);

            if (ret) {
                dev_err(ipu->dev, "set pixel clk parent error:%d\n", ret);
                return ret;
            }
        }
    }

    rounded_pixel_clock = clock_round_rate(ipu->pixel_clock[disp], pixel_clock);
    dev_dbg(ipu->dev, "round pixel clk:%d\n", rounded_pixel_clock);
    ret = clock_set_rate(ipu->pixel_clock[disp], rounded_pixel_clock);

    if (ret) {
        dev_err(ipu->dev, "set pixel clk rate error:%d\n", ret);
        return ret;
    }

    msleep(5);
    /* Get integer portion of divider */
    div = udiv64(clock_get_rate(clock_get_parent(ipu->pixel_clock_sel[disp])), rounded_pixel_clock);
    dev_dbg(ipu->dev, "div:%d\n", div);

    if (!div) {
        dev_err(ipu->dev, "invalid pixel clk div = 0\n");
        return -EINVAL;
    }

    mutex_lock(&ipu->mutex_lock);

    _ipu_di_data_wave_config(ipu, disp, SYNC_WAVE, div - 1, div - 1);
    _ipu_di_data_pin_config(ipu, disp, SYNC_WAVE, DI_PIN15, 3, 0, div * 2);

    map = _ipu_pixfmt_to_map(pixel_fmt);

    if (map < 0) {
        dev_dbg(ipu->dev, "IPU_DISP: No MAP\n");
        mutex_unlock(&ipu->mutex_lock);
        return -EINVAL;
    }

    /*clear DI*/
    di_gen = ipu_di_read(ipu, disp, DI_GENERAL);
    di_gen &= (0x3 << 20);
    ipu_di_write(ipu, disp, di_gen, DI_GENERAL);

    if (sig.interlaced) {
        if (g_ipu_hw_rev >= IPU_V3DEX) {
            /* Setup internal HSYNC waveform */
            _ipu_di_sync_config(
                ipu, disp,       /* display */
                1,               /* counter */
                h_total / 2 - 1, /* run count */
                DI_SYNC_CLK,     /* run_resolution */
                0,               /* offset */
                DI_SYNC_NONE,    /* offset resolution */
                0,               /* repeat count */
                DI_SYNC_NONE,    /* CNT_CLR_SEL */
                0,               /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,    /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,    /* CNT_POLARITY_TRIGGER_SEL */
                0,               /* COUNT UP */
                0                /* COUNT DOWN */
            );

            /* Field 1 VSYNC waveform */
            _ipu_di_sync_config(
                ipu, disp,    /* display */
                2,            /* counter */
                h_total - 1,  /* run count */
                DI_SYNC_CLK,  /* run_resolution */
                0,            /* offset */
                DI_SYNC_NONE, /* offset resolution */
                0,            /* repeat count */
                DI_SYNC_NONE, /* CNT_CLR_SEL */
                0,            /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE, /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE, /* CNT_POLARITY_TRIGGER_SEL */
                0,            /* COUNT UP */
                2 * div       /* COUNT DOWN */
            );

            /* Setup internal HSYNC waveform */
            _ipu_di_sync_config(
                ipu, disp,         /* display */
                3,                 /* counter */
                v_total * 2 - 1,   /* run count */
                DI_SYNC_INT_HSYNC, /* run_resolution */
                1,                 /* offset */
                DI_SYNC_INT_HSYNC, /* offset resolution */
                0,                 /* repeat count */
                DI_SYNC_NONE,      /* CNT_CLR_SEL */
                0,                 /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,      /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,      /* CNT_POLARITY_TRIGGER_SEL */
                0,                 /* COUNT UP */
                2 * div            /* COUNT DOWN */
            );

            /* Active Field ? */
            _ipu_di_sync_config(
                ipu, disp,       /* display */
                4,               /* counter */
                v_total / 2 - 1, /* run count */
                DI_SYNC_HSYNC,   /* run_resolution */
                v_start_width,   /*  offset */
                DI_SYNC_HSYNC,   /* offset resolution */
                2,               /* repeat count */
                DI_SYNC_VSYNC,   /* CNT_CLR_SEL */
                0,               /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,    /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,    /* CNT_POLARITY_TRIGGER_SEL */
                0,               /* COUNT UP */
                0                /* COUNT DOWN */
            );

            /* Active Line */
            _ipu_di_sync_config(
                ipu, disp,     /* display */
                5,             /* counter */
                0,             /* run count */
                DI_SYNC_HSYNC, /* run_resolution */
                0,             /*  offset */
                DI_SYNC_NONE,  /* offset resolution */
                height / 2,    /* repeat count */
                4,             /* CNT_CLR_SEL */
                0,             /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,  /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,  /* CNT_POLARITY_TRIGGER_SEL */
                0,             /* COUNT UP */
                0              /* COUNT DOWN */
            );

            /* Field 0 VSYNC waveform */
            _ipu_di_sync_config(
                ipu, disp,     /* display */
                6,             /* counter */
                v_total - 1,   /* run count */
                DI_SYNC_HSYNC, /* run_resolution */
                0,             /* offset */
                DI_SYNC_NONE,  /* offset resolution */
                0,             /* repeat count */
                DI_SYNC_NONE,  /* CNT_CLR_SEL  */
                0,             /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,  /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,  /* CNT_POLARITY_TRIGGER_SEL */
                0,             /* COUNT UP */
                0              /* COUNT DOWN */
            );

            /* DC VSYNC waveform */
            vsync_cnt = 7;
            _ipu_di_sync_config(
                ipu, disp,       /* display */
                7,               /* counter */
                v_total / 2 - 1, /* run count */
                DI_SYNC_HSYNC,   /* run_resolution  */
                9,               /* offset  */
                DI_SYNC_HSYNC,   /* offset resolution */
                2,               /* repeat count */
                DI_SYNC_VSYNC,   /* CNT_CLR_SEL */
                0,               /* CNT_POLARITY_GEN_EN */
                DI_SYNC_NONE,    /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,    /* CNT_POLARITY_TRIGGER_SEL */
                0,               /* COUNT UP */
                0                /* COUNT DOWN */
            );

            /* active pixel waveform */
            _ipu_di_sync_config(
                ipu, disp,     /* display */
                8,             /* counter */
                0,             /* run count  */
                DI_SYNC_CLK,   /* run_resolution */
                h_start_width, /* offset  */
                DI_SYNC_CLK,   /* offset resolution */
                width,         /* repeat count  */
                5,             /* CNT_CLR_SEL  */
                0,             /* CNT_POLARITY_GEN_EN  */
                DI_SYNC_NONE,  /* CNT_POLARITY_CLR_SEL */
                DI_SYNC_NONE,  /* CNT_POLARITY_TRIGGER_SEL  */
                0,             /* COUNT UP  */
                0              /* COUNT DOWN */
            );

            /* Second VSYNC */
            _ipu_di_sync_config(
                ipu, disp,         /* display */
                9,                 /* counter */
                v_total - 1,       /* run count */
                DI_SYNC_INT_HSYNC, /* run_resolution */
                v_total / 2,       /* offset  */
                DI_SYNC_INT_HSYNC, /* offset resolution  */
                0,                 /* repeat count */
                DI_SYNC_HSYNC,     /* CNT_CLR_SEL */
                0,                 /* CNT_POLARITY_GEN_EN  */
                DI_SYNC_NONE,      /* CNT_POLARITY_CLR_SEL  */
                DI_SYNC_NONE,      /* CNT_POLARITY_TRIGGER_SEL */
                0,                 /* COUNT UP */
                2 * div            /* COUNT DOWN */
            );

            /* set gentime select and tag sel */
            reg = ipu_di_read(ipu, disp, DI_SW_GEN1(9));
            reg &= 0x1FFFFFFF;
            reg |= (3 - 1) << 29 | 0x00008000;
            ipu_di_write(ipu, disp, reg, DI_SW_GEN1(9));

            ipu_di_write(ipu, disp, v_total / 2 - 1, DI_SCR_CONF);

            /* set y_sel = 1 */
            di_gen |= 0x10000000;
            di_gen |= DI_GEN_POLARITY_5;
            di_gen |= DI_GEN_POLARITY_8;
        } else {
            /* Setup internal HSYNC waveform */
            _ipu_di_sync_config(ipu, disp, 1, h_total - 1, DI_SYNC_CLK, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            field1_offset = v_sync_width + v_start_width + height / 2 + v_end_width;

            if (sig.odd_field_first) {
                field0_offset = field1_offset - 1;
                field1_offset = 0;
            }

            v_total += v_start_width + v_end_width;

            /* Field 1 VSYNC waveform */
            _ipu_di_sync_config(
                ipu, disp, 2, v_total - 1, 1, field0_offset, field0_offset ? 1 : DI_SYNC_NONE, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 4);

            /* Setup internal HSYNC waveform */
            _ipu_di_sync_config(ipu, disp, 3, h_total - 1, DI_SYNC_CLK, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 4);

            /* Active Field ? */
            _ipu_di_sync_config(
                ipu, disp, 4, field0_offset ? field0_offset : field1_offset - 2, 1, v_start_width + v_sync_width, 1, 2, 2, 0, DI_SYNC_NONE,
                DI_SYNC_NONE, 0, 0);

            /* Active Line */
            _ipu_di_sync_config(ipu, disp, 5, 0, 1, 0, DI_SYNC_NONE, height / 2, 4, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            /* Field 0 VSYNC waveform */
            _ipu_di_sync_config(ipu, disp, 6, v_total - 1, 1, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            /* DC VSYNC waveform */
            vsync_cnt = 7;
            _ipu_di_sync_config(ipu, disp, 7, 0, 1, field1_offset, field1_offset ? 1 : DI_SYNC_NONE, 1, 2, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            /* active pixel waveform */
            _ipu_di_sync_config(
                ipu, disp, 8, 0, DI_SYNC_CLK, h_sync_width + h_start_width, DI_SYNC_CLK, width, 5, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            /* ??? */
            _ipu_di_sync_config(ipu, disp, 9, v_total - 1, 2, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 6, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

            reg = ipu_di_read(ipu, disp, DI_SW_GEN1(9));
            reg |= 0x8000;
            ipu_di_write(ipu, disp, reg, DI_SW_GEN1(9));

            ipu_di_write(ipu, disp, v_sync_width + v_start_width + v_end_width + height / 2 - 1, DI_SCR_CONF);
        }

        /* Init template microcode */
        _ipu_dc_write_tmpl(ipu, 0, WROD(0), 0, map, SYNC_WAVE, 0, 8, 1);

        if (sig.Hsync_pol) {
            di_gen |= DI_GEN_POLARITY_3;
        }

        if (sig.Vsync_pol) {
            di_gen |= DI_GEN_POLARITY_2;
        }
    } else {
        /* Setup internal HSYNC waveform */
        _ipu_di_sync_config(ipu, disp, 1, h_total - 1, DI_SYNC_CLK, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

        /* Setup external (delayed) HSYNC waveform */
        _ipu_di_sync_config(
            ipu, disp, DI_SYNC_HSYNC, h_total - 1, DI_SYNC_CLK, div * v_to_h_sync, DI_SYNC_CLK, 0, DI_SYNC_NONE, 1, DI_SYNC_NONE, DI_SYNC_CLK, 0,
            h_sync_width * 2);
        /* Setup VSYNC waveform */
        vsync_cnt = DI_SYNC_VSYNC;
        _ipu_di_sync_config(
            ipu, disp, DI_SYNC_VSYNC, v_total - 1, DI_SYNC_INT_HSYNC, 0, DI_SYNC_NONE, 0, DI_SYNC_NONE, 1, DI_SYNC_NONE, DI_SYNC_INT_HSYNC, 0,
            v_sync_width * 2);
        ipu_di_write(ipu, disp, v_total - 1, DI_SCR_CONF);

        /* Setup active data waveform to sync with DC */
        _ipu_di_sync_config(
            ipu, disp, 4, 0, DI_SYNC_HSYNC, v_sync_width + v_start_width, DI_SYNC_HSYNC, height, DI_SYNC_VSYNC, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);
        _ipu_di_sync_config(ipu, disp, 5, 0, DI_SYNC_CLK, h_sync_width + h_start_width, DI_SYNC_CLK, width, 4, 0, DI_SYNC_NONE, DI_SYNC_NONE, 0, 0);

        /* set VGA delayed hsync/vsync no matter VGA enabled */
        if (disp) {
            /* couter 7 for VGA delay HSYNC */
            _ipu_di_sync_config(
                ipu, disp, 7, h_total - 1, DI_SYNC_CLK, 18, DI_SYNC_CLK, 0, DI_SYNC_NONE, 1, DI_SYNC_NONE, DI_SYNC_CLK, 0, h_sync_width * 2);

            /* couter 8 for VGA delay VSYNC */
            _ipu_di_sync_config(
                ipu, disp, 8, v_total - 1, DI_SYNC_INT_HSYNC, 1, DI_SYNC_INT_HSYNC, 0, DI_SYNC_NONE, 1, DI_SYNC_NONE, DI_SYNC_INT_HSYNC, 0,
                v_sync_width * 2);
        }

        /* reset all unused counters */
        ipu_di_write(ipu, disp, 0, DI_SW_GEN0(6));
        ipu_di_write(ipu, disp, 0, DI_SW_GEN1(6));

        if (!disp) {
            ipu_di_write(ipu, disp, 0, DI_SW_GEN0(7));
            ipu_di_write(ipu, disp, 0, DI_SW_GEN1(7));
            ipu_di_write(ipu, disp, 0, DI_STP_REP(7));
            ipu_di_write(ipu, disp, 0, DI_SW_GEN0(8));
            ipu_di_write(ipu, disp, 0, DI_SW_GEN1(8));
            ipu_di_write(ipu, disp, 0, DI_STP_REP(8));
        }

        ipu_di_write(ipu, disp, 0, DI_SW_GEN0(9));
        ipu_di_write(ipu, disp, 0, DI_SW_GEN1(9));
        ipu_di_write(ipu, disp, 0, DI_STP_REP(9));

        reg = ipu_di_read(ipu, disp, DI_STP_REP(6));
        reg &= 0x0000FFFF;
        ipu_di_write(ipu, disp, reg, DI_STP_REP(6));

        /* Init template microcode */
        if (disp) {
            if ((pixel_fmt == IPU_PIX_FMT_YUYV) || (pixel_fmt == IPU_PIX_FMT_UYVY) || (pixel_fmt == IPU_PIX_FMT_YVYU) ||
                (pixel_fmt == IPU_PIX_FMT_VYUY)) {
                _ipu_dc_write_tmpl(ipu, 8, WROD(0), 0, (map - 1), SYNC_WAVE, 0, 5, 1);
                _ipu_dc_write_tmpl(ipu, 9, WROD(0), 0, map, SYNC_WAVE, 0, 5, 1);
                /* configure user events according to DISP NUM */
                ipu_dc_write(ipu, (width - 1), DC_UGDE_3(disp));
            }

            _ipu_dc_write_tmpl(ipu, 2, WROD(0), 0, map, SYNC_WAVE, 8, 5, 1);
            _ipu_dc_write_tmpl(ipu, 3, WROD(0), 0, map, SYNC_WAVE, 4, 5, 0);
            _ipu_dc_write_tmpl(ipu, 4, WRG, 0, map, NULL_WAVE, 0, 0, 1);
            _ipu_dc_write_tmpl(ipu, 1, WROD(0), 0, map, SYNC_WAVE, 0, 5, 1);

        } else {
            if ((pixel_fmt == IPU_PIX_FMT_YUYV) || (pixel_fmt == IPU_PIX_FMT_UYVY) || (pixel_fmt == IPU_PIX_FMT_YVYU) ||
                (pixel_fmt == IPU_PIX_FMT_VYUY)) {
                _ipu_dc_write_tmpl(ipu, 10, WROD(0), 0, (map - 1), SYNC_WAVE, 0, 5, 1);
                _ipu_dc_write_tmpl(ipu, 11, WROD(0), 0, map, SYNC_WAVE, 0, 5, 1);
                /* configure user events according to DISP NUM */
                ipu_dc_write(ipu, width - 1, DC_UGDE_3(disp));
            }

            _ipu_dc_write_tmpl(ipu, 5, WROD(0), 0, map, SYNC_WAVE, 8, 5, 1);
            _ipu_dc_write_tmpl(ipu, 6, WROD(0), 0, map, SYNC_WAVE, 4, 5, 0);
            _ipu_dc_write_tmpl(ipu, 7, WRG, 0, map, NULL_WAVE, 0, 0, 1);
            _ipu_dc_write_tmpl(ipu, 12, WROD(0), 0, map, SYNC_WAVE, 0, 5, 1);
        }

        if (sig.Hsync_pol) {
            di_gen |= DI_GEN_POLARITY_2;

            if (disp) {
                di_gen |= DI_GEN_POLARITY_7;
            }
        }

        if (sig.Vsync_pol) {
            di_gen |= DI_GEN_POLARITY_3;

            if (disp) {
                di_gen |= DI_GEN_POLARITY_8;
            }
        }
    }

    /* changinc DISP_CLK polarity: it can be wrong for some applications */
    if ((pixel_fmt == IPU_PIX_FMT_YUYV) || (pixel_fmt == IPU_PIX_FMT_UYVY) || (pixel_fmt == IPU_PIX_FMT_YVYU) || (pixel_fmt == IPU_PIX_FMT_VYUY)) {
        di_gen |= 0x00020000;
    }

    /* FIXME: Temporary, just for test */
    /* if (!sig.clock_pol) */
    di_gen |= DI_GEN_POLARITY_DISP_CLK;

    ipu_di_write(ipu, disp, di_gen, DI_GENERAL);

    ipu_di_write(ipu, disp, (--vsync_cnt << DI_VSYNC_SEL_OFFSET) | 0x00000002, DI_SYNC_AS_GEN);
    reg = ipu_di_read(ipu, disp, DI_POL);
    reg &= ~(DI_POL_DRDY_DATA_POLARITY | DI_POL_DRDY_POLARITY_15);

    if (sig.enable_pol) {
        reg |= DI_POL_DRDY_POLARITY_15;
    }

    if (sig.data_pol) {
        reg |= DI_POL_DRDY_DATA_POLARITY;
    }

    ipu_di_write(ipu, disp, reg, DI_POL);

    ipu_dc_write(ipu, width, DC_DISP_CONF2(DC_DISP_ID_SYNC(disp)));

    mutex_unlock(&ipu->mutex_lock);

    return 0;
}

EXPORT_SYMBOL(ipu_init_sync_panel);

/**
 * @brief 复位同步面板的 DI 输出（当前实现不会生效）
 *
 * @details 函数本意是给指定 DI 置位 DI_GENERAL 的低 10 位与 DISP_CLK 极性、并把
 *          DI_POL 的低 26 位置位以停止输出，但入口处的判断写成“disp 不等于 0 或
 *          disp 不等于 1”，对任何 disp 取值都为真，函数总是立即返回。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] disp 显示接口编号
 *
 * @note 入口条件应为“disp 不等于 0 且 disp 不等于 1”才表示非法；现状使整个函数
 *       成为死代码，DI 的停止配置永远不会执行。属代码现状，本批仅登记不改。
 */

void ipu_uninit_sync_panel(struct ipu_soc *ipu, int disp)
{
    uint32_t reg;
    uint32_t di_gen;

    if ((disp != 0) || (disp != 1)) {
        return;
    }

    mutex_lock(&ipu->mutex_lock);

    di_gen = ipu_di_read(ipu, disp, DI_GENERAL);
    di_gen |= 0x3ff | DI_GEN_POLARITY_DISP_CLK;
    ipu_di_write(ipu, disp, di_gen, DI_GENERAL);

    reg = ipu_di_read(ipu, disp, DI_POL);
    reg |= 0x3ffffff;
    ipu_di_write(ipu, disp, reg, DI_POL);

    mutex_unlock(&ipu->mutex_lock);
}

EXPORT_SYMBOL(ipu_uninit_sync_panel);

/**
 * @brief 初始化异步（串行）面板的 DI 时序
 *
 * @details 以 IPU 时钟为基准，把周期时间（ns）向上取整到至少一个时钟周期，再用
 *          先除后乘的方式（时钟频率先除 256）换算成分频值以避免中间结果溢出。
 *          查像素格式映射编号，非法时返回 -EINVAL。加锁后，若 type 为串行面板，
 *          则写入串行波形发生器的分频与接口位宽，配置 CS、串行时钟、RS 三个引脚的
 *          跳变时序，写模板 0x64、配置 DC_DISP_CONF1，并按 sig 的时钟、数据、RS、
 *          CS 极性组装 DI_SER_CONF。最后解锁返回 0；非串行类型只做格式检查而不写
 *          任何寄存器。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] disp 显示接口编号
 * @param[in] type 面板类型（IPU_PANEL_SERIAL 或其他）
 * @param[in] cycle_time 一个串行时钟周期的时间（ns）
 * @param[in] pixel_fmt 像素格式（IPU_PIX_FMT_xxx）
 * @param[in] sig 异步面板信号配置（接口位宽与各信号极性）
 *
 * @return 成功返回 0；像素格式不支持时返回 -EINVAL
 */

int ipu_init_async_panel(struct ipu_soc *ipu, int disp, int type, uint32_t cycle_time, uint32_t pixel_fmt, ipu_adc_sig_cfg_t sig)
{
    int      map;
    uint32_t ser_conf = 0;
    uint32_t div;
    uint32_t di_clock = clock_get_rate(ipu->ipu_clock);

    /* round up cycle_time, then calcalate the divider using scaled math */
    cycle_time += udiv64(1000000000UL, di_clock) - 1;
    div = (cycle_time * (di_clock / 256UL)) / (1000000000UL / 256UL);

    map = _ipu_pixfmt_to_map(pixel_fmt);

    if (map < 0) {
        return -EINVAL;
    }

    mutex_lock(&ipu->mutex_lock);

    if (type == IPU_PANEL_SERIAL) {
        ipu_di_write(ipu, disp, (div << 24) | ((sig.ifc_width - 1) << 4), DI_DW_GEN(ASYNC_SER_WAVE));

        _ipu_di_data_pin_config(ipu, disp, ASYNC_SER_WAVE, DI_PIN_CS, 0, 0, (div * 2) + 1);
        _ipu_di_data_pin_config(ipu, disp, ASYNC_SER_WAVE, DI_PIN_SER_CLK, 1, div, div * 2);
        _ipu_di_data_pin_config(ipu, disp, ASYNC_SER_WAVE, DI_PIN_SER_RS, 2, 0, 0);

        _ipu_dc_write_tmpl(ipu, 0x64, WROD(0), 0, map, ASYNC_SER_WAVE, 0, 0, 1);

        /* Configure DC for serial panel */
        ipu_dc_write(ipu, 0x14, DC_DISP_CONF1(DC_DISP_ID_SERIAL));

        if (sig.clock_pol) {
            ser_conf |= DI_SER_CONF_SERIAL_CLK_POL;
        }

        if (sig.data_pol) {
            ser_conf |= DI_SER_CONF_SERIAL_DATA_POL;
        }

        if (sig.rs_pol) {
            ser_conf |= DI_SER_CONF_SERIAL_RS_POL;
        }

        if (sig.cs_pol) {
            ser_conf |= DI_SER_CONF_SERIAL_CS_POL;
        }

        ipu_di_write(ipu, disp, ser_conf, DI_SER_CONF);
    }

    mutex_unlock(&ipu->mutex_lock);
    return 0;
}

EXPORT_SYMBOL(ipu_init_async_panel);

/**
 * @brief 设置前景或背景平面的全局 alpha 混合
 *
 * @details 按通道选出对应 DP 通道并判断是否为背景平面：背景平面清除 DP_COM_CONF 的
 *          全局窗口选择位，前景平面则置位，从而决定全局 alpha 作用于哪个平面。
 *          enable 为真时把 alpha 写入 DP_GRAPH_WIND_CTRL 的最高 8 位并置全局 alpha
 *          混合使能位，为假时只清除该使能位（alpha 值保留）。最后请求同步更新。
 *          整个过程持有 mutex_lock 并由 _ipu_get/_ipu_put 包裹 IPU 时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 通道
 * @param[in] enable 是否启用全局 alpha 混合，禁用时回落到局部混合
 * @param[in] alpha 全局 alpha 值（0 至 255）
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */
int32_t ipu_disp_set_global_alpha(struct ipu_soc *ipu, ipu_channel_t channel, bool enable, uint8_t alpha)
{
    uint32_t reg;
    uint32_t flow;
    bool     bg_chan;

    if (channel == MEM_BG_SYNC || channel == MEM_FG_SYNC) {
        flow = DP_SYNC;
    } else if (channel == MEM_BG_ASYNC0 || channel == MEM_FG_ASYNC0) {
        flow = DP_ASYNC0;
    } else if (channel == MEM_BG_ASYNC1 || channel == MEM_FG_ASYNC1) {
        flow = DP_ASYNC1;
    } else {
        return -EINVAL;
    }

    if (channel == MEM_BG_SYNC || channel == MEM_BG_ASYNC0 || channel == MEM_BG_ASYNC1) {
        bg_chan = true;
    } else {
        bg_chan = false;
    }

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    if (bg_chan) {
        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg & ~DP_COM_CONF_GWSEL, DP_COM_CONF(flow));
    } else {
        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg | DP_COM_CONF_GWSEL, DP_COM_CONF(flow));
    }

    if (enable) {
        reg = ipu_dp_read(ipu, DP_GRAPH_WIND_CTRL(flow)) & 0x00FFFFFFL;
        ipu_dp_write(ipu, reg | ((uint32_t)alpha << 24), DP_GRAPH_WIND_CTRL(flow));

        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg | DP_COM_CONF_GWAM, DP_COM_CONF(flow));
    } else {
        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg & ~DP_COM_CONF_GWAM, DP_COM_CONF(flow));
    }

    reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
    ipu_cm_write(ipu, reg, IPU_SRM_PRI2);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);

    return 0;
}

EXPORT_SYMBOL(ipu_disp_set_global_alpha);

/**
 * @brief 设置前景平面的透明色键
 *
 * @details 按通道选出 DP 通道后，先把 color_key_4rgb 标记置为真。若前景与背景的
 *          CSC 组合会让色键进入 YUV 域（例如 RGB 输入转 YUV 输出），则把 24 位 RGB
 *          色键拆成三分量，经 _rgb_to_yuv 转换为 YUV 后重新打包，并清除该标记。
 *          enable 为真时把色键写入 DP_GRAPH_WIND_CTRL 的低 24 位并置色键比较使能位，
 *          为假时只清除使能位。最后请求同步更新，全过程持有锁并开关 IPU 时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 通道
 * @param[in] enable 是否启用色键透明
 * @param[in] color_key 24 位 RGB 色键值
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */
int32_t ipu_disp_set_color_key(struct ipu_soc *ipu, ipu_channel_t channel, bool enable, uint32_t color_key)
{
    uint32_t reg, flow;
    int      y, u, v;
    int      red, green, blue;

    if (channel == MEM_BG_SYNC || channel == MEM_FG_SYNC) {
        flow = DP_SYNC;
    } else if (channel == MEM_BG_ASYNC0 || channel == MEM_FG_ASYNC0) {
        flow = DP_ASYNC0;
    } else if (channel == MEM_BG_ASYNC1 || channel == MEM_FG_ASYNC1) {
        flow = DP_ASYNC1;
    } else {
        return -EINVAL;
    }

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    ipu->color_key_4rgb = true;

    /* Transform color key from rgb to yuv if CSC is enabled */
    if (((ipu->fg_csc_type == RGB2YUV) && (ipu->bg_csc_type == YUV2YUV)) || ((ipu->fg_csc_type == YUV2YUV) && (ipu->bg_csc_type == RGB2YUV)) ||
        ((ipu->fg_csc_type == YUV2YUV) && (ipu->bg_csc_type == YUV2YUV)) || ((ipu->fg_csc_type == YUV2RGB) && (ipu->bg_csc_type == YUV2RGB))) {

        dev_dbg(ipu->dev, "color key 0x%x need change to yuv fmt\n", color_key);

        red                 = (color_key >> 16) & 0xFF;
        green               = (color_key >> 8) & 0xFF;
        blue                = color_key & 0xFF;

        y                   = _rgb_to_yuv(0, red, green, blue);
        u                   = _rgb_to_yuv(1, red, green, blue);
        v                   = _rgb_to_yuv(2, red, green, blue);
        color_key           = (y << 16) | (u << 8) | v;

        ipu->color_key_4rgb = false;

        dev_dbg(ipu->dev, "color key change to yuv fmt 0x%x\n", color_key);
    }

    if (enable) {
        reg = ipu_dp_read(ipu, DP_GRAPH_WIND_CTRL(flow)) & 0xFF000000L;
        ipu_dp_write(ipu, reg | color_key, DP_GRAPH_WIND_CTRL(flow));

        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg | DP_COM_CONF_GWCKE, DP_COM_CONF(flow));
    } else {
        reg = ipu_dp_read(ipu, DP_COM_CONF(flow));
        ipu_dp_write(ipu, reg & ~DP_COM_CONF_GWCKE, DP_COM_CONF(flow));
    }

    reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
    ipu_cm_write(ipu, reg, IPU_SRM_PRI2);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);

    return 0;
}

EXPORT_SYMBOL(ipu_disp_set_color_key);

/**
 * @brief 配置 DP 输出的伽马校正
 *
 * @details 按通道选出 DP 通道（注意 MEM_BG_SYNC 与 MEM_FG_SYNC 共用 DP_SYNC 的
 *          伽马表）。无论是否启用校正，都会先把 16 个常数按每两个一组打包成 9 位
 *          写入 DP_GAMMA_C 的 8 个寄存器，再把 16 个斜率按每四个一组打包成 8 位
 *          写入 DP_GAMMA_S 的 4 个寄存器。随后根据背景 CSC 类型决定是否置
 *          DP_COM_CONF 的伽马 YUV 使能位（背景输入被转换为 YUV 时需要），最后按
 *          enable 置位或清除伽马使能位，并请求同步更新。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel DP 通道
 * @param[in] enable 是否启用伽马校正
 * @param[in] constk 16 个分段线性近似常数，两两一组对应 8 段
 * @param[in] slopek 16 个分段斜率，四个一组对应 4 个斜率寄存器
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */
int32_t ipu_disp_set_gamma_correction(struct ipu_soc *ipu, ipu_channel_t channel, bool enable, int constk[], int slopek[])
{
    uint32_t reg, flow, i;

    if (channel == MEM_BG_SYNC || channel == MEM_FG_SYNC) {
        flow = DP_SYNC;
    } else if (channel == MEM_BG_ASYNC0 || channel == MEM_FG_ASYNC0) {
        flow = DP_ASYNC0;
    } else if (channel == MEM_BG_ASYNC1 || channel == MEM_FG_ASYNC1) {
        flow = DP_ASYNC1;
    } else {
        return -EINVAL;
    }

    _ipu_get(ipu);

    mutex_lock(&ipu->mutex_lock);

    for (i = 0; i < 8; i++) {
        ipu_dp_write(ipu, (constk[2 * i] & 0x1ff) | ((constk[2 * i + 1] & 0x1ff) << 16), DP_GAMMA_C(flow, i));
    }

    for (i = 0; i < 4; i++) {
        ipu_dp_write(
            ipu, (slopek[4 * i] & 0xff) | ((slopek[4 * i + 1] & 0xff) << 8) | ((slopek[4 * i + 2] & 0xff) << 16) | ((slopek[4 * i + 3] & 0xff) << 24),
            DP_GAMMA_S(flow, i));
    }

    reg = ipu_dp_read(ipu, DP_COM_CONF(flow));

    if (enable) {
        if ((ipu->bg_csc_type == RGB2YUV) || (ipu->bg_csc_type == YUV2YUV)) {
            reg |= DP_COM_CONF_GAMMA_YUV_EN;
        } else {
            reg &= ~DP_COM_CONF_GAMMA_YUV_EN;
        }

        ipu_dp_write(ipu, reg | DP_COM_CONF_GAMMA_EN, DP_COM_CONF(flow));
    } else {
        ipu_dp_write(ipu, reg & ~DP_COM_CONF_GAMMA_EN, DP_COM_CONF(flow));
    }

    reg = ipu_cm_read(ipu, IPU_SRM_PRI2) | 0x8;
    ipu_cm_write(ipu, reg, IPU_SRM_PRI2);

    mutex_unlock(&ipu->mutex_lock);

    _ipu_put(ipu);

    return 0;
}

EXPORT_SYMBOL(ipu_disp_set_gamma_correction);

/**
 * @brief 设置前景窗口位置（不加锁的内部实现）
 *
 * @details 支持 MEM_FG_SYNC 与 MEM_BG_SYNC（共用 DP_SYNC，SRM 优先级位移为 3）、
 *          MEM_FG_ASYNC0（位移 5）、MEM_FG_ASYNC1（位移 7），其他通道返回 -EINVAL。
 *          先把 x、y 拼成 DP_FG_POS 写入。若该通道当前正在输出，则把 IPU_SRM_PRI2
 *          中对应的 2 位设为 1，表示窗口位置由帧同步单元在帧边界更新；否则清零，
 *          表示由软件直接控制。调用者需自行持有 mutex_lock 并打开 IPU 时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 * @param[in] x_pos 窗口左上角横坐标
 * @param[in] y_pos 窗口左上角纵坐标
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */
int32_t _ipu_disp_set_window_pos(struct ipu_soc *ipu, ipu_channel_t channel, int16_t x_pos, int16_t y_pos)
{
    uint32_t reg;
    uint32_t flow = 0;
    uint32_t dp_srm_shift;

    if ((channel == MEM_FG_SYNC) || (channel == MEM_BG_SYNC)) {
        flow         = DP_SYNC;
        dp_srm_shift = 3;
    } else if (channel == MEM_FG_ASYNC0) {
        flow         = DP_ASYNC0;
        dp_srm_shift = 5;
    } else if (channel == MEM_FG_ASYNC1) {
        flow         = DP_ASYNC1;
        dp_srm_shift = 7;
    } else {
        return -EINVAL;
    }

    ipu_dp_write(ipu, (x_pos << 16) | y_pos, DP_FG_POS(flow));

    if (ipu_is_channel_busy(ipu, channel)) {
        /* controled by FSU if channel enabled */
        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) & (~(0x3 << dp_srm_shift));
        reg |= (0x1 << dp_srm_shift);
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);
    } else {
        /* disable auto swap, controled by MCU if channel disabled */
        reg = ipu_cm_read(ipu, IPU_SRM_PRI2) & (~(0x3 << dp_srm_shift));
        ipu_cm_write(ipu, reg, IPU_SRM_PRI2);
    }

    return 0;
}

/**
 * @brief 设置前景窗口位置（对外导出的加锁封装）
 *
 * @details 依次打开 IPU 时钟、持有 mutex_lock，调用 _ipu_disp_set_window_pos 完成
 *          实际配置，然后解锁并关闭时钟，最后返回内部实现的错误码。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 * @param[in] x_pos 窗口左上角横坐标
 * @param[in] y_pos 窗口左上角纵坐标
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */

int32_t ipu_disp_set_window_pos(struct ipu_soc *ipu, ipu_channel_t channel, int16_t x_pos, int16_t y_pos)
{
    int ret;

    _ipu_get(ipu);
    mutex_lock(&ipu->mutex_lock);
    ret = _ipu_disp_set_window_pos(ipu, channel, x_pos, y_pos);
    mutex_unlock(&ipu->mutex_lock);
    _ipu_put(ipu);
    return ret;
}

EXPORT_SYMBOL(ipu_disp_set_window_pos);

/**
 * @brief 读取前景窗口位置（不加锁的内部实现）
 *
 * @details 只支持 MEM_FG_SYNC、MEM_FG_ASYNC0 与 MEM_FG_ASYNC1，其他通道返回 -EINVAL。
 *          读出 DP_FG_POS 后取 bit16 起的 11 位作为横坐标、低 11 位作为纵坐标，
 *          结果直接写入调用者的输出参数。调用者需自行加锁并打开 IPU 时钟。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 * @param[out] x_pos 返回的窗口横坐标
 * @param[out] y_pos 返回的窗口纵坐标
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */

int32_t _ipu_disp_get_window_pos(struct ipu_soc *ipu, ipu_channel_t channel, int16_t *x_pos, int16_t *y_pos)
{
    uint32_t reg;
    uint32_t flow = 0;

    if (channel == MEM_FG_SYNC) {
        flow = DP_SYNC;
    } else if (channel == MEM_FG_ASYNC0) {
        flow = DP_ASYNC0;
    } else if (channel == MEM_FG_ASYNC1) {
        flow = DP_ASYNC1;
    } else {
        return -EINVAL;
    }

    reg    = ipu_dp_read(ipu, DP_FG_POS(flow));

    *x_pos = (reg >> 16) & 0x7FF;
    *y_pos = reg & 0x7FF;

    return 0;
}

/**
 * @brief 读取前景窗口位置（对外导出的加锁封装）
 *
 * @details 依次打开 IPU 时钟、持有 mutex_lock，调用 _ipu_disp_get_window_pos 读出
 *          坐标，然后解锁并关闭时钟，最后返回内部实现的错误码。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 显示通道
 * @param[out] x_pos 返回的窗口横坐标
 * @param[out] y_pos 返回的窗口纵坐标
 *
 * @return 成功返回 0；通道非法时返回 -EINVAL
 */

int32_t ipu_disp_get_window_pos(struct ipu_soc *ipu, ipu_channel_t channel, int16_t *x_pos, int16_t *y_pos)
{
    int ret;

    _ipu_get(ipu);
    mutex_lock(&ipu->mutex_lock);
    ret = _ipu_disp_get_window_pos(ipu, channel, x_pos, y_pos);
    mutex_unlock(&ipu->mutex_lock);
    _ipu_put(ipu);
    return ret;
}

EXPORT_SYMBOL(ipu_disp_get_window_pos);

/**
 * @brief 直接写异步显示面板的寄存器
 *
 * @details DIRECT_ASYNC0 写入 disp_base[0]，DIRECT_ASYNC1 写入 disp_base[1]，偏移
 *          按字节直接相加；其他通道不做任何操作。函数不加锁、不检查目标寄存器状态，
 *          适用于绕过 DP 直接操作面板控制器的场景。
 *
 * @param[in] ipu IPU 控制器上下文
 * @param[in] channel 直通通道（DIRECT_ASYNC0 或 DIRECT_ASYNC1）
 * @param[in] value 待写入的值
 * @param[in] offset 相对面板寄存器基址的字节偏移
 */

void ipu_disp_direct_write(struct ipu_soc *ipu, ipu_channel_t channel, uint32_t value, uint32_t offset)
{
    if (channel == DIRECT_ASYNC0) {
        writel(value, ipu->disp_base[0] + offset);
    } else if (channel == DIRECT_ASYNC1) {
        writel(value, ipu->disp_base[1] + offset);
    }
}

EXPORT_SYMBOL(ipu_disp_direct_write);

/**
 * @brief 复位显示面板
 *
 * @details 固定操作 DI1：置位 DI_GENERAL 的 bit3 拉低复位信号，休眠 10ms（满足
 *          复位脉宽不小于 100us 的要求），再清除该位释放复位，随后休眠 60ms 等待
 *          面板稳定。函数不操作其他 DI，也不检查面板是否已就绪。
 *
 * @param[in] ipu IPU 控制器上下文
 */

void ipu_reset_disp_panel(struct ipu_soc *ipu)
{
    uint32_t tmp;

    tmp = ipu_di_read(ipu, 1, DI_GENERAL);
    ipu_di_write(ipu, 1, tmp | 0x08, DI_GENERAL);
    msleep(10); /* tRES >= 100us */
    tmp = ipu_di_read(ipu, 1, DI_GENERAL);
    ipu_di_write(ipu, 1, tmp & ~0x08, DI_GENERAL);
    msleep(60);

    return;
}

EXPORT_SYMBOL(ipu_reset_disp_panel);

/**
 * @brief 初始化显示子模块的软件状态
 *
 * @details 把前景与背景的 CSC 类型都置为 CSC_NONE，将 color_key_4rgb 重置为真
 *          （表示色键目前按 RGB 保存），随后建立 DC 的全部数据映射，并以
 *          DMFC_NORMAL 模式、首次初始化标志调用 DMFC 初始化。
 *
 * @param[in] ipu IPU 控制器上下文
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void ipu_disp_init(struct ipu_soc *ipu)
{
    ipu->fg_csc_type = ipu->bg_csc_type = CSC_NONE;
    ipu->color_key_4rgb                 = true;
    _ipu_init_dc_mappings(ipu);
    _ipu_dmfc_init(ipu, DMFC_NORMAL, 1);
}
