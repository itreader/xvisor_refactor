/**
 * @file drivers/mfd/mxc_hdmi_core.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2016 Open Wide
 * Copyright (C) 2016 Institut de Recherche Technologique SystemX
 *
 * Copyright (C) 2011-2014 Freescale Semiconductor, Inc.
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
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @file mxc_hdmi_core.c
 * @brief MXC HDMI（i.MX6）控制器核心驱动
 */

#include <linux/clk.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include <linux/platform_device.h>

#include <linux/mfd/mxc-hdmi-core.h>
#include <linux/mod_devicetable.h>
#include <linux/of_device.h>
#include <video/mxc_edid.h>
#include <video/mxc_hdmi.h>
#include "../gpu/ipu-v3/ipu_prv.h"

#define MODULE_DESC      "MXC HDMI Core"
#define MODULE_AUTHOR    "Jean Guyomarc'h"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      mxc_hdmi_core_init
#define MODULE_EXIT      mxc_hdmi_core_exit

struct mxc_hdmi_data {
    vmm_device_t     *dev;
    uint64_t __iomem *reg_base;
};

static void __iomem       *hdmi_base;
static struct clk         *isfr_clock;
static struct clk         *iahb_clock;
static spinlock_t          irq_spinlock;
static spinlock_t          edid_spinlock;
static uint32_t            sample_rate;
static uint64_t            pixel_clock_rate;
static struct clk         *pixel_clock;
static int                 hdmi_ratio;
int                        mxc_hdmi_ipu_id;
int                        mxc_hdmi_disp_id;
static struct mxc_edid_cfg hdmi_core_edid_cfg;
static int                 hdmi_core_init;
static uint32_t            hdmi_dma_running;
static uint32_t            hdmi_cable_state;
static uint32_t            hdmi_blank_state;
static uint32_t            hdmi_abort_state;
static spinlock_t          hdmi_audio_lock, hdmi_blank_state_lock, hdmi_cable_state_lock;

/*
 * FIXME
 * The #if 0 ... #endif here comment out AUDIO.
 * You can safely uncomment when audio is supported.
 */

#if 0
static struct snd_pcm_substream *hdmi_audio_stream_playback;
#endif

/**
 * @brief 设置 HDMI 线缆连接状态（音频重启用）
 *
 * @details 原本应在持锁状态下记录 hdmi_cable_state，并在状态满足时
 *          重启被中止的音频流；当前音频支持被 FIXME 注释掉（逻辑位于
 *          \#if 0 中），因此本函数是空实现，只返回 0，状态不会被更新。
 *
 * @param[in] state 期望记录的线缆状态（当前未使用）
 *
 * @return 恒为 0
 */

uint32_t hdmi_set_cable_state(uint32_t state)
{
#if 0
    uint64_t flags;
    struct snd_pcm_substream *substream = hdmi_audio_stream_playback;

    spin_lock_irq_save(&hdmi_cable_state_lock, flags);
    hdmi_cable_state = state;
    spin_unlock_irq_restore(&hdmi_cable_state_lock, flags);

    if (check_hdmi_state() && substream && hdmi_abort_state) {
        hdmi_abort_state = 0;
        substream->ops->trigger(substream, SNDRV_PCM_TRIGGER_START);
    }

#endif
    return 0;
}

EXPORT_SYMBOL(hdmi_set_cable_state);

/**
 * @brief 设置 HDMI 消隐状态（音频重启用）
 *
 * @details 原本应在持锁状态下记录 hdmi_blank_state，并在状态满足时
 *          重启被中止的音频流；当前音频逻辑位于 \#if 0 中未编译，
 *          因此本函数是空实现，只返回 0，状态不会被更新。
 *
 * @param[in] state 期望记录的消隐状态（当前未使用）
 *
 * @return 恒为 0
 */

uint32_t hdmi_set_blank_state(uint32_t state)
{
#if 0
    uint64_t flags;
    struct snd_pcm_substream *substream = hdmi_audio_stream_playback;

    spin_lock_irq_save(&hdmi_blank_state_lock, flags);
    hdmi_blank_state = state;
    spin_unlock_irq_restore(&hdmi_blank_state_lock, flags);

    if (check_hdmi_state() && substream && hdmi_abort_state) {
        hdmi_abort_state = 0;
        substream->ops->trigger(substream, SNDRV_PCM_TRIGGER_START);
    }

#endif
    return 0;
}

EXPORT_SYMBOL(hdmi_set_blank_state);

#if 0
/**
 * @brief 中止指定的 PCM 音频流
 *
 * @details 该函数整体位于 \#if 0 中，未参与编译。其原始逻辑为：
 *          对 substream 加流锁，若音频流正在运行，则置 hdmi_abort_state
 *          为 1 并调用 substream 的 trigger 回调发送 STOP，最后解锁。
 *
 * @param[in] substream 要中止的 PCM 子流
 */

static void hdmi_audio_abort_stream(struct snd_pcm_substream *substream)
{
    uint64_t flags;

    snd_pcm_stream_lock_irq_save(substream, flags);

    if (snd_pcm_running(substream)) {
        hdmi_abort_state = 1;
        substream->ops->trigger(substream, SNDRV_PCM_TRIGGER_STOP);
    }

    snd_pcm_stream_unlock_irq_restore(substream, flags);
}
#endif

/**
 * @brief 中止 HDMI 播放音频流
 *
 * @details 原本应在 hdmi_audio_lock 保护下对已登记的播放子流调用
 *          hdmi_audio_abort_stream()；当前音频支持位于 \#if 0 中，
 *          函数体为空，只返回 0。
 *
 * @return 恒为 0
 */

int mxc_hdmi_abort_stream(void)
{
#if 0
    uint64_t flags;
    spin_lock_irq_save(&hdmi_audio_lock, flags);

    if (hdmi_audio_stream_playback)
        hdmi_audio_abort_stream(hdmi_audio_stream_playback);

    spin_unlock_irq_restore(&hdmi_audio_lock, flags);
#endif
    return 0;
}

EXPORT_SYMBOL(mxc_hdmi_abort_stream);

/**
 * @brief 查询 HDMI 是否同时处于连接且非消隐状态
 *
 * @details 先取线缆状态锁、再取消隐状态锁（嵌套加锁顺序固定），
 *          返回 hdmi_cable_state && hdmi_blank_state，然后按相反顺序
 *          解锁。
 *
 * @return 两个状态均非 0 时返回 1，否则返回 0
 */

int check_hdmi_state(void)
{
    uint64_t flags1, flags2;
    uint32_t ret;

    spin_lock_irq_save(&hdmi_cable_state_lock, flags1);
    spin_lock_irq_save(&hdmi_blank_state_lock, flags2);

    ret = hdmi_cable_state && hdmi_blank_state;

    spin_unlock_irq_restore(&hdmi_blank_state_lock, flags2);
    spin_unlock_irq_restore(&hdmi_cable_state_lock, flags1);

    return ret;
}

EXPORT_SYMBOL(check_hdmi_state);

#if 0
/**
 * @brief 登记 HDMI 播放音频流
 *
 * @details 该函数整体位于 \#if 0 中，未参与编译。其原始逻辑为：
 *          加流锁后检查 substream 与 HDMI 状态，在 hdmi_audio_lock
 *          保护下确保没有已登记的播放流（若有则返回 -EINVAL），
 *          然后记录 substream、清除 abort 标志；条件不满足时返回 -EINVAL。
 *          成功返回 0。
 *
 * @param[in] substream 要登记的 PCM 子流
 *
 * @return 0 表示登记成功，-EINVAL 表示条件不满足或已有播放流
 */

int mxc_hdmi_register_audio(struct snd_pcm_substream *substream)
{
    uint64_t flags, flags1;
    int ret = 0;

    snd_pcm_stream_lock_irq_save(substream, flags);

    if (substream && check_hdmi_state()) {
        spin_lock_irq_save(&hdmi_audio_lock, flags1);

        if (hdmi_audio_stream_playback) {
            pr_err("%s unconsist hdmi auido stream!\n", __func__);
            ret = -EINVAL;
        }

        hdmi_audio_stream_playback = substream;
        hdmi_abort_state = 0;
        spin_unlock_irq_restore(&hdmi_audio_lock, flags1);
    } else
        ret = -EINVAL;

    snd_pcm_stream_unlock_irq_restore(substream, flags);

    return ret;
}
EXPORT_SYMBOL(mxc_hdmi_register_audio);

/**
 * @brief 注销 HDMI 播放音频流
 *
 * @details 该函数整体位于 \#if 0 中，未参与编译。其原始逻辑为：
 *          在 hdmi_audio_lock 保护下清除已登记的播放流指针与
 *          hdmi_abort_state 标志。
 *
 * @param[in] substream 要注销的 PCM 子流（原始实现未使用）
 */

void mxc_hdmi_unregister_audio(struct snd_pcm_substream *substream)
{
    uint64_t flags;

    spin_lock_irq_save(&hdmi_audio_lock, flags);
    hdmi_audio_stream_playback = NULL;
    hdmi_abort_state = 0;
    spin_unlock_irq_restore(&hdmi_audio_lock, flags);
}
EXPORT_SYMBOL(mxc_hdmi_unregister_audio);
#endif

/**
 * @brief 读取一个 HDMI 寄存器字节
 *
 * @details 使用 __raw_readb() 直接访问 hdmi_base 加偏移处，
 *          不包含字节序转换与内存屏障。
 *
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的字节
 */

uint8_t hdmi_readb(uint32_t reg)
{
    uint8_t value;

    value = __raw_readb(hdmi_base + reg);

    return value;
}

EXPORT_SYMBOL(hdmi_readb);

/**
 * @brief 写入一个 HDMI 寄存器字节
 *
 * @details 使用 __raw_writeb() 直接写 hdmi_base 加偏移处，
 *          不包含字节序转换与内存屏障。
 *
 * @param[in] value 要写入的字节
 * @param[in] reg   寄存器偏移
 */

void hdmi_writeb(uint8_t value, uint32_t reg)
{
    __raw_writeb(value, hdmi_base + reg);
}

EXPORT_SYMBOL(hdmi_writeb);

/**
 * @brief 按掩码改写 HDMI 寄存器中的位域
 *
 * @details 读回寄存器，清除 mask 指定的位，再把 data 左移 shift 位
 *          并与 mask 相与后写入，其余位保持不变。
 *
 * @param[in] data  位域新值（未移位）
 * @param[in] reg   寄存器偏移
 * @param[in] shift 位域起始位号
 * @param[in] mask  位域掩码
 */

void hdmi_mask_writeb(uint8_t data, uint32_t reg, uint8_t shift, uint8_t mask)
{
    uint8_t value = hdmi_readb(reg) & ~mask;
    value |= (data << shift) & mask;
    hdmi_writeb(value, reg);
}

EXPORT_SYMBOL(hdmi_mask_writeb);

/**
 * @brief 从连续 4 个字节寄存器拼装 32 位值
 *
 * @details 按小端顺序组合：reg 为最低字节，reg+3 为最高字节。
 *
 * @param[in] reg 起始寄存器偏移
 *
 * @return 拼装出的 32 位值
 */

uint32_t hdmi_read4(uint32_t reg)
{
    /* read a four byte address from registers */
    return (hdmi_readb(reg + 3) << 24) | (hdmi_readb(reg + 2) << 16) | (hdmi_readb(reg + 1) << 8) | hdmi_readb(reg);
}

EXPORT_SYMBOL(hdmi_read4);

/**
 * @brief 把 32 位值拆分写入连续 4 个字节寄存器
 *
 * @details 按小端顺序写入：value 最低字节写 reg，最高字节写 reg+3。
 *
 * @param[in] value 要写入的 32 位值
 * @param[in] reg   起始寄存器偏移
 */

void hdmi_write4(uint32_t value, uint32_t reg)
{
    /* write a four byte address to hdmi regs */
    hdmi_writeb(value & 0xff, reg);
    hdmi_writeb((value >> 8) & 0xff, reg + 1);
    hdmi_writeb((value >> 16) & 0xff, reg + 2);
    hdmi_writeb((value >> 24) & 0xff, reg + 3);
}

EXPORT_SYMBOL(hdmi_write4);

/**
 * @brief 初始化 HDMI 中断控制器的屏蔽设置
 *
 * @details 实现要点：
 *          - 先置位 IH_MUTE 的 WAKEUP 与 ALL 两个顶级屏蔽位，避免
 *            配置过程中产生中断；
 *          - 把 VP/FC/PHY/AUD/GP/CEC/I2CM 等各模块的中断屏蔽寄存器
 *            全部写 0xff；
 *          - 把 IH_MUTE_* 状态寄存器全部写 0xff；
 *          - 最后清除两个顶级屏蔽位，恢复中断输出。
 *
 * @note 启动默认值为 IH_MUTE=0x03（屏蔽）、IH_MUTE_*=0x00（未屏蔽），
 *       本函数会把所有子中断重新屏蔽。
 */

static void initialize_hdmi_ih_mutes(void)
{
    uint8_t ih_mute;

    /*
     * Boot up defaults are:
     * HDMI_IH_MUTE   = 0x03 (disabled)
     * HDMI_IH_MUTE_* = 0x00 (enabled)
     */

    /* Disable top level interrupt bits in HDMI block */
    ih_mute = hdmi_readb(HDMI_IH_MUTE) | HDMI_IH_MUTE_MUTE_WAKEUP_INTERRUPT | HDMI_IH_MUTE_MUTE_ALL_INTERRUPT;

    hdmi_writeb(ih_mute, HDMI_IH_MUTE);

    /* by default mask all interrupts */
    hdmi_writeb(0xff, HDMI_VP_MASK);
    hdmi_writeb(0xff, HDMI_FC_MASK0);
    hdmi_writeb(0xff, HDMI_FC_MASK1);
    hdmi_writeb(0xff, HDMI_FC_MASK2);
    hdmi_writeb(0xff, HDMI_PHY_MASK0);
    hdmi_writeb(0xff, HDMI_PHY_I2CM_INT_ADDR);
    hdmi_writeb(0xff, HDMI_PHY_I2CM_CTLINT_ADDR);
    hdmi_writeb(0xff, HDMI_AUD_INT);
    hdmi_writeb(0xff, HDMI_AUD_SPDIFINT);
    hdmi_writeb(0xff, HDMI_AUD_HBR_MASK);
    hdmi_writeb(0xff, HDMI_GP_MASK);
    hdmi_writeb(0xff, HDMI_A_APIINTMSK);
    hdmi_writeb(0xff, HDMI_CEC_MASK);
    hdmi_writeb(0xff, HDMI_I2CM_INT);
    hdmi_writeb(0xff, HDMI_I2CM_CTLINT);

    /* Disable interrupts in the IH_MUTE_* registers */
    hdmi_writeb(0xff, HDMI_IH_MUTE_FC_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_FC_STAT1);
    hdmi_writeb(0xff, HDMI_IH_MUTE_FC_STAT2);
    hdmi_writeb(0xff, HDMI_IH_MUTE_AS_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_PHY_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_I2CM_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_CEC_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_VP_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_I2CMPHY_STAT0);
    hdmi_writeb(0xff, HDMI_IH_MUTE_AHBDMAAUD_STAT0);

    /* Enable top level interrupt bits in HDMI block */
    ih_mute &= ~(HDMI_IH_MUTE_MUTE_WAKEUP_INTERRUPT | HDMI_IH_MUTE_MUTE_ALL_INTERRUPT);
    hdmi_writeb(ih_mute, HDMI_IH_MUTE);
}

/**
 * @brief 设置音频时钟再生器的 N 值
 *
 * @details 实现要点：
 *          - 若 DMA 未运行，先把 N1/N2/N3 清零，避免在写入过程中
 *            使用残留值；
 *          - 再把 20 位 N 值分三段写入 AUD_N1（bit7:0）、AUD_N2
 *            （bit15:8）、AUD_N3（bit19:16）；
 *          - 最后清除 AUD_CTS3 中的 N_SHIFT 字段（nshift 因子为 0）。
 *
 * @param[in] value N 值
 */

static void hdmi_set_clock_regenerator_n(uint32_t value)
{
    uint8_t val;

    if (!hdmi_dma_running) {
        hdmi_writeb(value & 0xff, HDMI_AUD_N1);
        hdmi_writeb(0, HDMI_AUD_N2);
        hdmi_writeb(0, HDMI_AUD_N3);
    }

    hdmi_writeb(value & 0xff, HDMI_AUD_N1);
    hdmi_writeb((value >> 8) & 0xff, HDMI_AUD_N2);
    hdmi_writeb((value >> 16) & 0x0f, HDMI_AUD_N3);

    /* nshift factor = 0 */
    val = hdmi_readb(HDMI_AUD_CTS3);
    val &= ~HDMI_AUD_CTS3_N_SHIFT_MASK;
    hdmi_writeb(val, HDMI_AUD_CTS3);
}

/**
 * @brief 设置音频时钟再生器的 CTS 值
 *
 * @details 实现要点：
 *          - 若 DMA 未运行，先把 CTS1/CTS2/CTS3 清零；
 *          - 必须先清除 AUD_CTS3 的 CTS_MANUAL 位，再写 CTS 值；
 *          - 把 19 位 CTS 分三段写入 CTS1、CTS2、CTS3（bit19:16 保留
 *            掩码内），最后连同 CTS_MANUAL 位一起写回 AUD_CTS3。
 *
 * @param[in] cts CTS 值
 */

static void hdmi_set_clock_regenerator_cts(uint32_t cts)
{
    uint8_t val;

    if (!hdmi_dma_running) {
        hdmi_writeb(cts & 0xff, HDMI_AUD_CTS1);
        hdmi_writeb(0, HDMI_AUD_CTS2);
        hdmi_writeb(0, HDMI_AUD_CTS3);
    }

    /* Must be set/cleared first */
    val = hdmi_readb(HDMI_AUD_CTS3);
    val &= ~HDMI_AUD_CTS3_CTS_MANUAL;
    hdmi_writeb(val, HDMI_AUD_CTS3);

    hdmi_writeb(cts & 0xff, HDMI_AUD_CTS1);
    hdmi_writeb((cts >> 8) & 0xff, HDMI_AUD_CTS2);
    hdmi_writeb(((cts >> 16) & HDMI_AUD_CTS3_AUDCTS19_16_MASK) | HDMI_AUD_CTS3_CTS_MANUAL, HDMI_AUD_CTS3);
}

/**
 * @brief 计算音频时钟再生器的 N 值
 *
 * @details 实现要点：
 *          - 基础值为 128 * freq / 1000；
 *          - 对 32k/44.1k/48k 采样率，按像素时钟与 N/CTS 比例
 *            （100 或 150）查表选取更精确的 N 值；
 *          - 88.2k/96k 取对应基频结果乘 2，176.4k/192k 乘 4；
 *          - 其他采样率直接返回基础值。
 *
 * @param[in] freq        音频采样率（Hz）
 * @param[in] pixel_clock 像素时钟（Hz）
 * @param[in] ratio       N/CTS 比例（通常为 100 或 150）
 *
 * @return 计算出的 N 值
 */

static uint32_t hdmi_compute_n(uint32_t freq, uint64_t pixel_clock, uint32_t ratio)
{
    uint32_t n = (128 * freq) / 1000;

    switch (freq) {
        case 32000:
            if (pixel_clock == 25174000) {
                n = (ratio == 150) ? 9152 : 4576;
            } else if (pixel_clock == 27020000) {
                n = (ratio == 150) ? 8192 : 4096;
            } else if (pixel_clock == 74170000 || pixel_clock == 148350000) {
                n = 11648;
            } else if (pixel_clock == 297000000) {
                n = (ratio == 150) ? 6144 : 3072;
            } else {
                n = 4096;
            }

            break;

        case 44100:
            if (pixel_clock == 25174000) {
                n = 7007;
            } else if (pixel_clock == 74170000) {
                n = 17836;
            } else if (pixel_clock == 148350000) {
                n = (ratio == 150) ? 17836 : 8918;
            } else if (pixel_clock == 297000000) {
                n = (ratio == 150) ? 9408 : 4704;
            } else {
                n = 6272;
            }

            break;

        case 48000:
            if (pixel_clock == 25174000) {
                n = (ratio == 150) ? 9152 : 6864;
            } else if (pixel_clock == 27020000) {
                n = (ratio == 150) ? 8192 : 6144;
            } else if (pixel_clock == 74170000) {
                n = 11648;
            } else if (pixel_clock == 148350000) {
                n = (ratio == 150) ? 11648 : 5824;
            } else if (pixel_clock == 297000000) {
                n = (ratio == 150) ? 10240 : 5120;
            } else {
                n = 6144;
            }

            break;

        case 88200:
            n = hdmi_compute_n(44100, pixel_clock, ratio) * 2;
            break;

        case 96000:
            n = hdmi_compute_n(48000, pixel_clock, ratio) * 2;
            break;

        case 176400:
            n = hdmi_compute_n(44100, pixel_clock, ratio) * 4;
            break;

        case 192000:
            n = hdmi_compute_n(48000, pixel_clock, ratio) * 4;
            break;

        default:
            break;
    }

    return n;
}

/**
 * @brief 计算音频时钟再生器的 CTS 值
 *
 * @details 实现要点：
 *          - 32kHz 仅在 297MHz 与 25.174MHz 像素时钟下有专用值，
 *            其余像素时钟故意贯穿到 48k 分支按 pixel_clock/1000 计算；
 *          - 48k/96k/192k 与 44.1k/88.2k/176.4k 分别按像素时钟
 *            查表得到 CTS，未列出的 TMDS 时钟保持 0；
 *          - ratio 为 100 时直接返回 CTS，否则按比例缩放。
 *
 * @param[in] freq        音频采样率（Hz）
 * @param[in] pixel_clock 像素时钟（Hz）
 * @param[in] ratio       N/CTS 比例（通常为 100 或 150）
 *
 * @return 计算出的 CTS 值，0 表示该像素时钟不受支持
 */

static uint32_t hdmi_compute_cts(uint32_t freq, uint64_t pixel_clock, uint32_t ratio)
{
    uint32_t cts = 0;

    switch (freq) {
        case 32000:
            if (pixel_clock == 297000000) {
                cts = 222750;
                break;
            } else if (pixel_clock == 25174000) {
                cts = 28125;
                break;
            }

        case 48000:
        case 96000:
        case 192000:
            switch (pixel_clock) {
                case 25200000:
                case 27000000:
                case 54000000:
                case 74250000:
                case 148500000:
                    cts = pixel_clock / 1000;
                    break;

                case 297000000:
                    cts = 247500;
                    break;

                case 25174000:
                    cts = 28125l;
                    break;

                /*
                 * All other TMDS clocks are not supported by
                 * DWC_hdmi_tx. The TMDS clocks divided or
                 * multiplied by 1,001 coefficients are not
                 * supported.
                 */
                default:
                    break;
            }

            break;

        case 44100:
        case 88200:
        case 176400:
            switch (pixel_clock) {
                case 25200000:
                    cts = 28000;
                    break;

                case 25174000:
                    cts = 31250;
                    break;

                case 27000000:
                    cts = 30000;
                    break;

                case 54000000:
                    cts = 60000;
                    break;

                case 74250000:
                    cts = 82500;
                    break;

                case 148500000:
                    cts = 165000;
                    break;

                case 297000000:
                    cts = 247500;
                    break;

                default:
                    break;
            }

            break;

        default:
            break;
    }

    if (ratio == 100) {
        return cts;
    } else {
        return (cts * ratio) / 100;
    }
}

/**
 * @brief 按当前采样率、像素时钟与比例刷新时钟再生器
 *
 * @details 计算 N 与 CTS；若 CTS 为 0（像素时钟不受支持），打印
 *          调试信息并直接返回，不修改硬件；否则先写 CTS 再写 N。
 */

static void hdmi_set_clock_regenerator(void)
{
    uint32_t clock_n, clock_cts;

    clock_n   = hdmi_compute_n(sample_rate, pixel_clock_rate, hdmi_ratio);
    clock_cts = hdmi_compute_cts(sample_rate, pixel_clock_rate, hdmi_ratio);

    if (clock_cts == 0) {
        pr_debug("%s: pixel clock not supported: %d\n", __func__, (int)pixel_clock_rate);
        return;
    }

    pr_debug(
        "%s: samplerate=%d  ratio=%d  pixelclk=%d  N=%d  cts=%d\n", __func__, sample_rate, hdmi_ratio, (int)pixel_clock_rate, clock_n, clock_cts);

    hdmi_set_clock_regenerator_cts(clock_cts);
    hdmi_set_clock_regenerator_n(clock_n);
}

/**
 * @brief 从设备树读取 HDMI 核心的 IPU/显示通道编号
 *
 * @details 依次读取 "ipu_id" 与 "disp_id" 两个 u32 属性，任一失败
 *          即返回该错误且不改动全局变量；全部成功后才写入
 *          mxc_hdmi_ipu_id 与 mxc_hdmi_disp_id。
 *
 * @param[in] dev 设备，使用其 of_node
 *
 * @return 0 表示成功，否则为属性读取错误码
 */

static int hdmi_core_get_of_property(vmm_device_t *dev)
{
    int      err;
    uint32_t ipu_id, disp_id;

    err = of_property_read_u32(dev->of_node, "ipu_id", &ipu_id);

    if (err) {
        dev_dbg(dev, "get of property ipu_id fail\n");
        return err;
    }

    err = of_property_read_u32(dev->of_node, "disp_id", &disp_id);

    if (err) {
        dev_dbg(dev, "get of property disp_id fail\n");
        return err;
    }

    mxc_hdmi_ipu_id  = (int)ipu_id;
    mxc_hdmi_disp_id = (int)disp_id;

    return err;
}

/**
 * @brief 首次使能 PHY 前初始化音频时钟再生器
 *
 * @details 若像素时钟尚未设置（pixel_clock_rate 为 0），按默认
 *          74.25MHz 记录并编程时钟再生器，以避免 HDMI_IH_FC_STAT2
 *          溢出；已设置过则不做任何操作。
 */
void hdmi_init_clock_regenerator(void)
{
    if (pixel_clock_rate == 0) {
        pixel_clock_rate = 74250000;
        hdmi_set_clock_regenerator();
    }
}

EXPORT_SYMBOL(hdmi_init_clock_regenerator);

/**
 * @brief 更新像素时钟并刷新音频时钟再生器
 *
 * @details 把以皮秒为单位的 pixclock 经 PICOS2KHZ 换算后再乘 1000
 *          得到 Hz，保存到 pixel_clock_rate，随后重新编程 N/CTS。
 *
 * @param[in] pixclock 像素时钟周期（皮秒）
 */

void hdmi_clock_regenerator_update_pixel_clock(uint32_t pixclock)
{

    /* Translate pixel clock in ps (pico seconds) to Hz  */
    pixel_clock_rate = PICOS2KHZ(pixclock) * 1000UL;
    hdmi_set_clock_regenerator();
}

EXPORT_SYMBOL(hdmi_clock_regenerator_update_pixel_clock);

/**
 * @brief 记录音频 DMA 运行状态并刷新时钟再生器
 *
 * @details 保存 dma_running 标志后立即重新编程 N/CTS；该标志决定
 *          写入前是否先把 N/CTS 寄存器清零。
 *
 * @param[in] dma_running 非 0 表示 DMA 正在运行
 */

void hdmi_set_dma_mode(uint32_t dma_running)
{
    hdmi_dma_running = dma_running;
    hdmi_set_clock_regenerator();
}

EXPORT_SYMBOL(hdmi_set_dma_mode);

/**
 * @brief 记录音频采样率
 *
 * @details 仅保存 sample_rate，不会立即改写硬件；需要时钟再生器
 *          重新编程时由调用者触发。
 *
 * @param[in] rate 采样率（Hz）
 */

void hdmi_set_sample_rate(uint32_t rate)
{
    sample_rate = rate;
}

EXPORT_SYMBOL(hdmi_set_sample_rate);

/**
 * @brief 保存 EDID 配置副本
 *
 * @details 在 edid_spinlock 保护下把 cfg 内容复制到全局
 *          hdmi_core_edid_cfg。
 *
 * @param[in] cfg 要保存的 EDID 配置
 */

void hdmi_set_edid_cfg(struct mxc_edid_cfg *cfg)
{
    uint64_t flags;

    spin_lock_irq_save(&edid_spinlock, flags);
    memcpy(&hdmi_core_edid_cfg, cfg, sizeof(struct mxc_edid_cfg));
    spin_unlock_irq_restore(&edid_spinlock, flags);
}

EXPORT_SYMBOL(hdmi_set_edid_cfg);

/**
 * @brief 获取 EDID 配置副本
 *
 * @details 在 edid_spinlock 保护下把全局 hdmi_core_edid_cfg 复制到
 *          调用者提供的缓冲区。
 *
 * @param[out] cfg 输出缓冲区
 */

void hdmi_get_edid_cfg(struct mxc_edid_cfg *cfg)
{
    uint64_t flags;

    spin_lock_irq_save(&edid_spinlock, flags);
    memcpy(cfg, &hdmi_core_edid_cfg, sizeof(struct mxc_edid_cfg));
    spin_unlock_irq_restore(&edid_spinlock, flags);
}

EXPORT_SYMBOL(hdmi_get_edid_cfg);

/**
 * @brief 设置 HDMI 核心驱动已注册标志
 *
 * @param[in] registered 非 0 表示已注册
 */

void hdmi_set_registered(int registered)
{
    hdmi_core_init = registered;
}

EXPORT_SYMBOL(hdmi_set_registered);

/**
 * @brief 查询 HDMI 核心驱动是否已注册
 *
 * @return hdmi_core_init 标志的当前值
 */

int hdmi_get_registered(void)
{
    return hdmi_core_init;
}

EXPORT_SYMBOL(hdmi_get_registered);

/**
 * @brief 探测并初始化 MXC HDMI 核心设备
 *
 * @details 实现要点：
 *          - 清零注册与 DMA 运行标志，映射第 0 个寄存器区域；
 *          - 读取 ipu_id/disp_id 属性，分配并清零私有数据；
 *          - 复位采样率（48kHz）、像素时钟（未设置）、比例（100）
 *            等默认值，初始化 5 把自旋锁并把线缆、消隐、abort 状态清零；
 *          - 取 "hdmi_isfr" 与 "hdmi_iahb" 两个时钟并 prepare+enable，
 *            记录寄存器基址后初始化中断屏蔽；
 *          - 随即 disable_unprepare 两个时钟，等视频/音频子驱动就绪后
 *            再自行使能；
 *          - 最后把私有数据挂到设备上。
 *
 * @param[in] dev 平台设备
 *
 * @return 0 表示成功，否则为映射、属性读取、分配或时钟错误码
 *
 * @note 属代码现状，本批仅登记不改：失败路径没有调用
 *       vmm_device_tree_regunmap_release() 释放已映射的寄存器区域；
 *       且对 vmm_devm_zalloc() 分配的内存直接调用 vmm_free()，
 *       设备资源回收时会再次释放，存在重复释放风险。
 */

static int mxc_hdmi_core_probe(vmm_device_t *dev)
{
    struct mxc_hdmi_data *hdmi_data = NULL;
    uint64_t              flags;
    virtual_addr_t        base_va = 0L;
    int                   ret     = VMM_ERR_FAIL;

    hdmi_core_init                = 0;
    hdmi_dma_running              = 0;

    ret                           = vmm_device_tree_request_regmap(dev->of_node, &base_va, 0, "MXC HDMI Core");

    if (ret) {
        dev_err(dev, "failed to request regmap\n");
        goto fail;
    }

    ret = hdmi_core_get_of_property(dev);

    if (ret < 0) {
        dev_err(dev, "get hdmi of property fail\n");
        goto fail;
    }

    hdmi_data = vmm_devm_zalloc(dev, sizeof(struct mxc_hdmi_data));

    if (!hdmi_data) {
        dev_err(dev, "Couldn't allocate mxc hdmi mfd device\n");
        goto fail;
    }

    hdmi_data->dev   = dev;

    pixel_clock      = NULL;
    sample_rate      = 48000;
    pixel_clock_rate = 0;
    hdmi_ratio       = 100;

    spin_lock_init(&irq_spinlock);
    spin_lock_init(&edid_spinlock);
    spin_lock_init(&hdmi_cable_state_lock);
    spin_lock_init(&hdmi_blank_state_lock);
    spin_lock_init(&hdmi_audio_lock);

    spin_lock_irq_save(&hdmi_cable_state_lock, flags);
    hdmi_cable_state = 0;
    spin_unlock_irq_restore(&hdmi_cable_state_lock, flags);

    spin_lock_irq_save(&hdmi_blank_state_lock, flags);
    hdmi_blank_state = 0;
    spin_unlock_irq_restore(&hdmi_blank_state_lock, flags);

    spin_lock_irq_save(&hdmi_audio_lock, flags);
#if 0
    hdmi_audio_stream_playback = NULL;
#endif
    hdmi_abort_state = 0;
    spin_unlock_irq_restore(&hdmi_audio_lock, flags);

    isfr_clock = devm_clock_get(dev, "hdmi_isfr");

    if (IS_ERR(isfr_clock)) {
        ret = PTR_ERR(isfr_clock);
        dev_err(dev, "Unable to get HDMI isfr clk: %d\n", ret);
        goto fail;
    }

    ret = clock_prepare_enable(isfr_clock);

    if (ret < 0) {
        dev_err(dev, "Cannot enable HDMI clock: %d\n", ret);
        goto eclke;
    }

    pr_debug("%s isfr_clock:%lu\n", __func__, clock_get_rate(isfr_clock));

    iahb_clock = devm_clock_get(dev, "hdmi_iahb");

    if (IS_ERR(iahb_clock)) {
        ret = PTR_ERR(iahb_clock);
        dev_err(dev, "Unable to get HDMI iahb clk: %d\n", ret);
        goto eclkg2;
    }

    ret = clock_prepare_enable(iahb_clock);

    if (ret < 0) {
        dev_err(dev, "Cannot enable HDMI clock: %d\n", ret);
        goto eclke2;
    }

    hdmi_data->reg_base = (void *)base_va;
    hdmi_base           = hdmi_data->reg_base;

    initialize_hdmi_ih_mutes();

    /* Disable HDMI clocks until video/audio sub-drivers are initialized */
    clock_disable_unprepare(isfr_clock);
    clock_disable_unprepare(iahb_clock);

    /* Replace platform data coming in with a local struct */
    vmm_device_driver_set_data(dev, hdmi_data);

    return ret;

eclke2:
    clock_put(iahb_clock);
eclkg2:
    clock_disable_unprepare(isfr_clock);
eclke:
    clock_put(isfr_clock);
fail:

    if (hdmi_data) {
        vmm_free(hdmi_data);
    }

    return ret;
}

/**
 * @brief 移除 MXC HDMI 核心设备
 *
 * @details 当前为空实现，不注销任何资源即返回成功。
 *
 * @param[in] dev 平台设备（未使用）
 *
 * @return VMM_OK
 *
 * @note 属代码现状，本批仅登记不改：probe 中映射的寄存器区域与
 *       获取的时钟在此均未释放。
 */

static int __exit mxc_hdmi_core_remove(vmm_device_t *dev)
{
    return VMM_OK;
}

static const struct of_device_id imx_hdmi_device_tree_ids[] = {
    {
     .compatible = "fsl,imx6q-hdmi-core",
     },
    {
     .compatible = "fsl,imx6dl-hdmi-core",
     },
    {/* sentinel */}
};

static vmm_driver_t mxc_hdmi_core_driver = {
    .name        = "mxc_hdmi_core",
    .match_table = imx_hdmi_device_tree_ids,
    .probe       = mxc_hdmi_core_probe,
    .remove      = mxc_hdmi_core_remove,
};

/**
 * @brief 驱动模块初始化
 *
 * @details 向设备驱动框架注册 mxc_hdmi_core_driver，匹配
 *          "fsl,imx6q-hdmi-core" 与 "fsl,imx6dl-hdmi-core"。
 *
 * @return 注册结果，0 表示成功
 */

static int __init mxc_hdmi_core_init(void)
{
    return vmm_device_driver_register_driver(&mxc_hdmi_core_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit mxc_hdmi_core_exit(void)
{
    vmm_device_driver_unregister_driver(&mxc_hdmi_core_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
