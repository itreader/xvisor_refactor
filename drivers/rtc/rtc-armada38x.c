/**
 * Copyright (c) 2018 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file rtc-armada38x.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RTC driver for the Armada 38x Marvell SoCs
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/rtc/rtc-armada38x.c
 *
 * Copyright (C) 2015 Marvell
 *
 * Gregory Clement <gregory.clement@free-electrons.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/rtc.h>
#include <libs/bitops.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_platform.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#define MODULE_DESC               "ARMADA 38x RTC Driver"
#define MODULE_AUTHOR             "Anup Patel"
#define MODULE_LICENSE            "GPL"
#define MODULE_IPRIORITY          (RTC_DEVICE_CLASS_IPRIORITY + 1)
#define MODULE_INIT               armada38x_rtc_init
#define MODULE_EXIT               armada38x_rtc_exit

#define RTC_STATUS                0x0
#define RTC_STATUS_ALARM1         BIT(0)
#define RTC_STATUS_ALARM2         BIT(1)
#define RTC_IRQ1_CONF             0x4
#define RTC_IRQ2_CONF             0x8
#define RTC_IRQ_AL_EN             BIT(0)
#define RTC_IRQ_FREQ_EN           BIT(1)
#define RTC_IRQ_FREQ_1HZ          BIT(2)
#define RTC_CCR                   0x18
#define RTC_CCR_MODE              BIT(15)

#define RTC_TIME                  0xC
#define RTC_ALARM1                0x10
#define RTC_ALARM2                0x14

/* Armada38x SoC registers  */
#define RTC_38X_BRIDGE_TIMING_CTL 0x0
#define RTC_38X_PERIOD_OFFS       0
#define RTC_38X_PERIOD_MASK       (0x3FF << RTC_38X_PERIOD_OFFS)
#define RTC_38X_READ_DELAY_OFFS   26
#define RTC_38X_READ_DELAY_MASK   (0x1F << RTC_38X_READ_DELAY_OFFS)

/* Armada 7K/8K registers  */
#define RTC_8K_BRIDGE_TIMING_CTL0 0x0
#define RTC_8K_WRCLK_PERIOD_OFFS  0
#define RTC_8K_WRCLK_PERIOD_MASK  (0xFFFF << RTC_8K_WRCLK_PERIOD_OFFS)
#define RTC_8K_WRCLK_SETUP_OFFS   16
#define RTC_8K_WRCLK_SETUP_MASK   (0xFFFF << RTC_8K_WRCLK_SETUP_OFFS)
#define RTC_8K_BRIDGE_TIMING_CTL1 0x4
#define RTC_8K_READ_DELAY_OFFS    0
#define RTC_8K_READ_DELAY_MASK    (0xFFFF << RTC_8K_READ_DELAY_OFFS)

#define RTC_8K_ISR                0x10
#define RTC_8K_IMR                0x14
#define RTC_8K_ALARM2             BIT(0)

#define SOC_RTC_INTERRUPT         0x8
#define SOC_RTC_ALARM1            BIT(0)
#define SOC_RTC_ALARM2            BIT(1)
#define SOC_RTC_ALARM1_MASK       BIT(2)
#define SOC_RTC_ALARM2_MASK       BIT(3)

#define SAMPLE_NR                 100

struct value_to_freq {
    uint32_t value;
    uint8_t  freq;
};

struct armada38x_rtc {
    struct rtc_device         *rtc_dev;
    void                      *regs;
    void                      *regs_soc;
    vmm_spinlock_t             lock;
    int                        irq;
    struct value_to_freq      *val_to_freq;
    struct armada38x_rtc_data *data;
};

#define ALARM1                 0
#define ALARM2                 1

#define ALARM_REG(base, alarm) ((base) + (alarm) * sizeof(uint32_t))

struct armada38x_rtc_data {
    /* Initialize the RTC-MBUS bridge timing */
    void (*update_mbus_timing)(struct armada38x_rtc *rtc);
    uint32_t (*read_rtc_reg)(struct armada38x_rtc *rtc, uint8_t rtc_reg);
    void (*clear_isr)(struct armada38x_rtc *rtc);
    void (*unmask_interrupt)(struct armada38x_rtc *rtc);
    uint32_t alarm;
};

/**
 * @brief 带延迟的 RTC 寄存器写入
 *
 * @details 实现要点：
 *          - 按 errata RES-3124064，先向 RTC_STATUS 连续写两次 0，
 *            规避“写任意 RTC 寄存器可能失败”的硬件缺陷；
 *          - 再向 regs 基址加 offset 处写入 val；
 *          - 最后延时 5 微秒，等待硬宏完成内部更新，避免长时间占用系统总线。
 *
 * @param[in] val    要写入的值
 * @param[in] rtc    RTC 私有数据结构
 * @param[in] offset 目标寄存器相对 rtc->regs 的字节偏移
 */

static void rtc_delayed_write(uint32_t val, struct armada38x_rtc *rtc, int offset)
{
    vmm_writel(0, rtc->regs + RTC_STATUS);
    vmm_writel(0, rtc->regs + RTC_STATUS);
    vmm_writel(val, rtc->regs + offset);
    vmm_udelay(5);
}

/**
 * @brief 配置 Armada 38x 的 RTC-MBUS 桥时序参数
 *
 * @details 读取 RTC_38X_BRIDGE_TIMING_CTL，把周期字段（bit9:0）与读延迟
 *          字段（bit30:26）都设为最大值（0x3FF / 0x1F），以获得最保守的
 *          桥接时序，然后写回。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */
static void rtc_update_38x_mbus_timing_params(struct armada38x_rtc *rtc)
{
    uint32_t reg;

    reg = vmm_readl(rtc->regs_soc + RTC_38X_BRIDGE_TIMING_CTL);
    reg &= ~RTC_38X_PERIOD_MASK;
    reg |= 0x3FF << RTC_38X_PERIOD_OFFS;    /* Maximum value */
    reg &= ~RTC_38X_READ_DELAY_MASK;
    reg |= 0x1F << RTC_38X_READ_DELAY_OFFS; /* Maximum value */
    vmm_writel(reg, rtc->regs_soc + RTC_38X_BRIDGE_TIMING_CTL);
}

/**
 * @brief 配置 Armada 7K/8K 的 RTC-MBUS 桥时序参数
 *
 * @details 实现要点：
 *          - BRIDGE_TIMING_CTL0：写时钟周期 0x3FF（bit15:0）与
 *            建立时间 0x29（bit31:16）；
 *          - BRIDGE_TIMING_CTL1：写读延迟 0x3F（bit15:0）。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */

static void rtc_update_8k_mbus_timing_params(struct armada38x_rtc *rtc)
{
    uint32_t reg;

    reg = vmm_readl(rtc->regs_soc + RTC_8K_BRIDGE_TIMING_CTL0);
    reg &= ~RTC_8K_WRCLK_PERIOD_MASK;
    reg |= 0x3FF << RTC_8K_WRCLK_PERIOD_OFFS;
    reg &= ~RTC_8K_WRCLK_SETUP_MASK;
    reg |= 0x29 << RTC_8K_WRCLK_SETUP_OFFS;
    vmm_writel(reg, rtc->regs_soc + RTC_8K_BRIDGE_TIMING_CTL0);

    reg = vmm_readl(rtc->regs_soc + RTC_8K_BRIDGE_TIMING_CTL1);
    reg &= ~RTC_8K_READ_DELAY_MASK;
    reg |= 0x3F << RTC_8K_READ_DELAY_OFFS;
    vmm_writel(reg, rtc->regs_soc + RTC_8K_BRIDGE_TIMING_CTL1);
}

/**
 * @brief 直接读取一个 RTC 寄存器
 *
 * @details 用于 Armada 7K/8K，这些 SoC 不需要 38x 的采样纠错流程，
 *          直接返回 rtc->regs 加偏移处的 32 位值。
 *
 * @param[in] rtc     RTC 私有数据结构
 * @param[in] rtc_reg 寄存器相对 rtc->regs 的字节偏移
 *
 * @return 寄存器当前值
 */

static uint32_t read_rtc_register(struct armada38x_rtc *rtc, uint8_t rtc_reg)
{
    return vmm_readl(rtc->regs + rtc_reg);
}

/**
 * @brief 带 errata 规避的 Armada 38x RTC 寄存器读取
 *
 * @details 实现要点：
 *          - 连续采样 SAMPLE_NR（100）次，把结果暂存到
 *            rtc->val_to_freq[]；
 *          - 用该数组做简易直方图：freq 为 0 表示空槽，否则为出现次数；
 *          - 选出出现次数最多的值返回，以过滤总线或硬宏导致的偶发错误值；
 *          - 一旦某值的出现次数超过样本总数一半，即可提前结束统计。
 *
 * @param[in] rtc     RTC 私有数据结构，val_to_freq 必须已分配
 * @param[in] rtc_reg 寄存器相对 rtc->regs 的字节偏移
 *
 * @return 采样中出现最频繁的寄存器值
 */

static uint32_t read_rtc_register_38x_wa(struct armada38x_rtc *rtc, uint8_t rtc_reg)
{
    int i, index_max = 0, max = 0;

    for (i = 0; i < SAMPLE_NR; i++) {
        rtc->val_to_freq[i].value = vmm_readl(rtc->regs + rtc_reg);
        rtc->val_to_freq[i].freq  = 0;
    }

    for (i = 0; i < SAMPLE_NR; i++) {
        int      j     = 0;
        uint32_t value = rtc->val_to_freq[i].value;

        while (rtc->val_to_freq[j].freq) {
            if (rtc->val_to_freq[j].value == value) {
                rtc->val_to_freq[j].freq++;
                break;
            }

            j++;
        }

        if (!rtc->val_to_freq[j].freq) {
            rtc->val_to_freq[j].value = value;
            rtc->val_to_freq[j].freq  = 1;
        }

        if (rtc->val_to_freq[j].freq > max) {
            index_max = j;
            max       = rtc->val_to_freq[j].freq;
        }

        /*
         * If a value already has half of the sample this is the most
         * frequent one and we can stop the research right now
         */
        if (max > SAMPLE_NR / 2) {
            break;
        }
    }

    return rtc->val_to_freq[index_max].value;
}

/**
 * @brief 清除 Armada 38x 的 ALARM1 中断状态
 *
 * @details 读改写 SOC_RTC_INTERRUPT，仅清除 SOC_RTC_ALARM1 位，
 *          不影响 ALARM2 及两个中断屏蔽位。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */

static void armada38x_clear_isr(struct armada38x_rtc *rtc)
{
    uint32_t val = vmm_readl(rtc->regs_soc + SOC_RTC_INTERRUPT);

    vmm_writel(val & ~SOC_RTC_ALARM1, rtc->regs_soc + SOC_RTC_INTERRUPT);
}

/**
 * @brief 解除 Armada 38x 的 ALARM1 中断屏蔽
 *
 * @details 读改写 SOC_RTC_INTERRUPT，置位 SOC_RTC_ALARM1_MASK，
 *          使告警 1 事件能够送达 GIC。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */

static void armada38x_unmask_interrupt(struct armada38x_rtc *rtc)
{
    uint32_t val = vmm_readl(rtc->regs_soc + SOC_RTC_INTERRUPT);

    vmm_writel(val | SOC_RTC_ALARM1_MASK, rtc->regs_soc + SOC_RTC_INTERRUPT);
}

/**
 * @brief 清除 Armada 7K/8K 的告警中断状态
 *
 * @details 向 RTC_8K_ISR 写入 RTC_8K_ALARM2（bit0），
 *          该寄存器为写 1 清零语义。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */

static void armada8k_clear_isr(struct armada38x_rtc *rtc)
{
    vmm_writel(RTC_8K_ALARM2, rtc->regs_soc + RTC_8K_ISR);
}

/**
 * @brief 解除 Armada 7K/8K 的告警中断屏蔽
 *
 * @details 向 RTC_8K_IMR 写入 RTC_8K_ALARM2（bit0），
 *          使告警 2 事件能够送达中断控制器。
 *
 * @param[in] rtc RTC 私有数据结构，使用 rtc->regs_soc
 */

static void armada8k_unmask_interrupt(struct armada38x_rtc *rtc)
{
    vmm_writel(RTC_8K_ALARM2, rtc->regs_soc + RTC_8K_IMR);
}

/**
 * @brief 读取 RTC 当前时间
 *
 * @details 在自旋锁保护下通过 data->read_rtc_reg() 读取 RTC_TIME
 *          （38x 会走采样纠错路径），解锁后把秒计数转换为
 *          struct rtc_time。
 *
 * @param[in]  dev RTC 设备，dev->private 指向 armada38x_rtc
 * @param[out] tm  输出的日历时间
 *
 * @return 恒为 0
 */

static int armada38x_rtc_read_time(struct rtc_device *dev, struct rtc_time *tm)
{
    struct armada38x_rtc *rtc = dev->private;
    uint64_t              time;
    irq_flags_t           flags;

    vmm_spin_lock_irq_save(&rtc->lock, flags);
    time = rtc->data->read_rtc_reg(rtc, RTC_TIME);
    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

    rtc_time_to_tm(time, tm);

    return 0;
}

/**
 * @brief 设置 RTC 当前时间
 *
 * @details 实现要点：
 *          - 先把 struct rtc_time 转换为秒计数，失败则直接返回错误，
 *            不触碰硬件；
 *          - 成功后在自旋锁保护下用 rtc_delayed_write() 写入 RTC_TIME，
 *            以包含 errata 规避与 5us 等待。
 *
 * @param[in] dev RTC 设备，dev->private 指向 armada38x_rtc
 * @param[in] tm  要设置的日历时间
 *
 * @return 0 表示成功，否则为 rtc_tm_to_time() 的校验错误码
 */

static int armada38x_rtc_set_time(struct rtc_device *dev, struct rtc_time *tm)
{
    struct armada38x_rtc *rtc = dev->private;
    int                   ret = 0;
    uint64_t              time;
    irq_flags_t           flags;

    ret = rtc_tm_to_time(tm, &time);

    if (ret) {
        goto out;
    }

    vmm_spin_lock_irq_save(&rtc->lock, flags);
    rtc_delayed_write(time, rtc, RTC_TIME);
    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

out:
    return ret;
}

/**
 * @brief 读取告警时间与使能状态
 *
 * @details 实现要点：
 *          - 依据 data->alarm（38x 为 ALARM1，8K 为 ALARM2）计算告警
 *            时间寄存器与中断配置寄存器的偏移；
 *          - 加锁读取时间值与 RTC_IRQ_AL_EN 位，解锁后填充 alrm；
 *          - alrm->enabled 仅反映硬宏本地中断使能位，不读取 SoC 级屏蔽状态。
 *
 * @param[in]  dev  RTC 设备，dev->private 指向 armada38x_rtc
 * @param[out] alrm 输出的告警时间与使能标志
 *
 * @return 恒为 0
 */

static int armada38x_rtc_read_alarm(struct rtc_device *dev, struct rtc_wkalrm *alrm)
{
    struct armada38x_rtc *rtc = dev->private;
    irq_flags_t           flags;
    uint64_t              time;
    uint32_t              reg     = ALARM_REG(RTC_ALARM1, rtc->data->alarm);
    uint32_t              reg_irq = ALARM_REG(RTC_IRQ1_CONF, rtc->data->alarm);
    uint32_t              val;

    vmm_spin_lock_irq_save(&rtc->lock, flags);

    time = rtc->data->read_rtc_reg(rtc, reg);
    val  = rtc->data->read_rtc_reg(rtc, reg_irq) & RTC_IRQ_AL_EN;

    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

    alrm->enabled = val ? 1 : 0;
    rtc_time_to_tm(time, &alrm->time);

    return 0;
}

/**
 * @brief 设置告警时间并按需使能中断
 *
 * @details 实现要点：
 *          - 先把 alrm->time 转换为秒计数，失败则直接返回；
 *          - 在锁内写入告警时间寄存器；
 *          - 若 alrm->enabled 非零，再写 RTC_IRQ_AL_EN 使能硬宏告警中断，
 *            并调用 data->unmask_interrupt() 解除 SoC 级屏蔽。
 *
 * @param[in] dev  RTC 设备，dev->private 指向 armada38x_rtc
 * @param[in] alrm 要设置的告警时间与使能标志
 *
 * @return 0 表示成功，否则为 rtc_tm_to_time() 的校验错误码
 */

static int armada38x_rtc_set_alarm(struct rtc_device *dev, struct rtc_wkalrm *alrm)
{
    struct armada38x_rtc *rtc     = dev->private;
    uint32_t              reg     = ALARM_REG(RTC_ALARM1, rtc->data->alarm);
    uint32_t              reg_irq = ALARM_REG(RTC_IRQ1_CONF, rtc->data->alarm);
    irq_flags_t           flags;
    uint64_t              time;
    int                   ret = 0;

    ret                       = rtc_tm_to_time(&alrm->time, &time);

    if (ret) {
        goto out;
    }

    vmm_spin_lock_irq_save(&rtc->lock, flags);

    rtc_delayed_write(time, rtc, reg);

    if (alrm->enabled) {
        rtc_delayed_write(RTC_IRQ_AL_EN, rtc, reg_irq);
        rtc->data->unmask_interrupt(rtc);
    }

    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

out:
    return ret;
}

/**
 * @brief 使能或关闭告警中断
 *
 * @details 在锁内根据 enabled 向告警对应的中断配置寄存器写入
 *          RTC_IRQ_AL_EN 或 0。
 *
 * @param[in] dev     RTC 设备，dev->private 指向 armada38x_rtc
 * @param[in] enabled 非 0 表示使能，0 表示关闭
 *
 * @return 恒为 0
 *
 * @note 本函数只改硬宏本地使能位，不会像 set_alarm() 那样调用
 *       unmask_interrupt() 解除 SoC 级屏蔽。
 */

static int armada38x_rtc_alarm_irq_enable(struct rtc_device *dev, uint32_t enabled)
{
    struct armada38x_rtc *rtc     = dev->private;
    uint32_t              reg_irq = ALARM_REG(RTC_IRQ1_CONF, rtc->data->alarm);
    irq_flags_t           flags;

    vmm_spin_lock_irq_save(&rtc->lock, flags);

    if (enabled) {
        rtc_delayed_write(RTC_IRQ_AL_EN, rtc, reg_irq);
    } else {
        rtc_delayed_write(0, rtc, reg_irq);
    }

    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

    return 0;
}

/**
 * @brief 告警中断处理函数
 *
 * @details 实现要点：
 *          - 在自旋锁内依次：清 SoC 中断状态、读取中断配置寄存器、
 *            写 0 关闭该告警的全部中断、向 RTC_STATUS 写
 *            (1 << alarm) 应答事件；
 *          - 解锁后根据读到的 RTC_IRQ_FREQ_EN/RTC_IRQ_FREQ_1HZ 位，
 *            在事件字中追加 RTC_UF（1Hz 更新）或 RTC_PF（周期）标志；
 *          - 以事件字 RTC_IRQF | RTC_AF 调用 rtc_update_irq() 上报。
 *
 * @param[in] irq  中断号（未使用）
 * @param[in] data 注册时传入的 armada38x_rtc 指针
 *
 * @return VMM_IRQ_HANDLED
 */

static vmm_irq_return_t armada38x_rtc_alarm_irq(int irq, void *data)
{
    struct armada38x_rtc *rtc = data;
    uint32_t              val;
    int                   event   = RTC_IRQF | RTC_AF;
    uint32_t              reg_irq = ALARM_REG(RTC_IRQ1_CONF, rtc->data->alarm);

    vmm_spin_lock(&rtc->lock);

    rtc->data->clear_isr(rtc);
    val = rtc->data->read_rtc_reg(rtc, reg_irq);
    /* disable all the interrupts for alarm*/
    rtc_delayed_write(0, rtc, reg_irq);
    /* Ack the event */
    rtc_delayed_write(1 << rtc->data->alarm, rtc, RTC_STATUS);

    vmm_spin_unlock(&rtc->lock);

    if (val & RTC_IRQ_FREQ_EN) {
        if (val & RTC_IRQ_FREQ_1HZ) {
            event |= RTC_UF;
        } else {
            event |= RTC_PF;
        }
    }

    rtc_update_irq(rtc->rtc_dev, 1, event);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 在 ppb 偏差与硬件补偿值之间做双向换算
 *
 * @details 依据数据手册推导出的统一变换
 *          f(x) = 1e18 / (x + 1e9) - 1e9，
 *          该函数对 38x 与 8K 的两种分辨率都适用，调用者负责乘除分辨率。
 *          分母加入 div/2 实现四舍五入的整数除法。
 *
 * @param[in] ppb 待换算的偏差值（ppb 或硬件补偿量）
 *
 * @return 换算结果；当 ppb 为 -1e9 时无定义（调用者需保证不会发生）
 */
static long armada38x_ppb_convert(long ppb)
{
    long div = ppb + 1000000000L;

    return sdiv64(1000000000000000000LL + div / 2, div) - 1000000000L;
}

/**
 * @brief 读取 RTC 频率偏差补偿
 *
 * @details 加锁读取 RTC_CCR，解锁后按最高位 RTC_CCR_MODE 选择
 *          粗调（3815 ppb）或细调（954 ppb）分辨率，乘以低 8 位的
 *          有符号补偿量得到 ppb_cor，再由 armada38x_ppb_convert()
 *          转换为用户可见的 ppb 偏差。
 *
 * @param[in]  dev    RTC 设备，dev->private 指向 armada38x_rtc
 * @param[out] offset 输出的 ppb 偏差
 *
 * @return 恒为 0
 */

static int armada38x_rtc_read_offset(struct rtc_device *dev, long *offset)
{
    struct armada38x_rtc *rtc = dev->private;
    uint64_t              ccr, flags;
    long                  ppb_cor;

    vmm_spin_lock_irq_save(&rtc->lock, flags);
    ccr = rtc->data->read_rtc_reg(rtc, RTC_CCR);
    vmm_spin_unlock_irq_restore(&rtc->lock, flags);

    ppb_cor = (ccr & RTC_CCR_MODE ? 3815 : 954) * (int8_t)ccr;
    /* ppb_cor + 1000000000L can never be zero */
    *offset = armada38x_ppb_convert(ppb_cor);

    return 0;
}

/**
 * @brief 设置 RTC 频率偏差补偿
 *
 * @details 实现要点：
 *          - 先把输入钳位到 -484270..488558，既保证补偿量落在
 *            8 位有符号范围，也避免换算时除零；
 *          - 换算为 ppb_cor 后优先按细调分辨率 954 取整；
 *          - 若结果超出 -128..127，则改用粗调模式（置 RTC_CCR_MODE）
 *            并按 3815 重新取整；
 *          - 最后按“符号位决定 bit14..8 位型”的要求编码，经
 *            rtc_delayed_write() 写入 RTC_CCR。
 *
 * @param[in] dev    RTC 设备，dev->private 指向 armada38x_rtc
 * @param[in] offset 期望的 ppb 偏差
 *
 * @return 恒为 0
 */

static int armada38x_rtc_set_offset(struct rtc_device *dev, long offset)
{
    struct armada38x_rtc *rtc = dev->private;
    uint64_t              ccr = 0;
    long                  ppb_cor, off;

    /*
     * The maximum ppb_cor is -128 * 3815 .. 127 * 3815, but we
     * need to clamp the input.  This equates to -484270 .. 488558.
     * Not only is this to stop out of range "off" but also to
     * avoid the division by zero in armada38x_ppb_convert().
     */
    offset  = clamp(offset, -484270L, 488558L);

    ppb_cor = armada38x_ppb_convert(offset);

    /*
     * Use low update mode where possible, which gives a better
     * resolution of correction.
     */
    off     = DIV_ROUND_CLOSEST(ppb_cor, 954);

    if (off > 127 || off < -128) {
        ccr = RTC_CCR_MODE;
        off = DIV_ROUND_CLOSEST(ppb_cor, 3815);
    }

    /*
     * Armada 388 requires a bit pattern in bits 14..8 depending on
     * the sign bit: { 0, ~S, S, S, S, S, S }
     */
    ccr |= (off & 0x3fff) ^ 0x2000;
    rtc_delayed_write(ccr, rtc, RTC_CCR);

    return 0;
}

static const struct rtc_class_ops armada38x_rtc_ops = {
    .read_time        = armada38x_rtc_read_time,
    .set_time         = armada38x_rtc_set_time,
    .read_alarm       = armada38x_rtc_read_alarm,
    .set_alarm        = armada38x_rtc_set_alarm,
    .alarm_irq_enable = armada38x_rtc_alarm_irq_enable,
    .read_offset      = armada38x_rtc_read_offset,
    .set_offset       = armada38x_rtc_set_offset,
};

static const struct rtc_class_ops armada38x_rtc_ops_noirq = {
    .read_time   = armada38x_rtc_read_time,
    .set_time    = armada38x_rtc_set_time,
    .read_alarm  = armada38x_rtc_read_alarm,
    .read_offset = armada38x_rtc_read_offset,
    .set_offset  = armada38x_rtc_set_offset,
};

static const struct armada38x_rtc_data armada38x_data = {
    .update_mbus_timing = rtc_update_38x_mbus_timing_params,
    .read_rtc_reg       = read_rtc_register_38x_wa,
    .clear_isr          = armada38x_clear_isr,
    .unmask_interrupt   = armada38x_unmask_interrupt,
    .alarm              = ALARM1,
};

static const struct armada38x_rtc_data armada8k_data = {
    .update_mbus_timing = rtc_update_8k_mbus_timing_params,
    .read_rtc_reg       = read_rtc_register,
    .clear_isr          = armada8k_clear_isr,
    .unmask_interrupt   = armada8k_unmask_interrupt,
    .alarm              = ALARM2,
};

static struct vmm_device_tree_nodeid armada38x_rtc_devid_table[] = {
    {
     .compatible = "marvell,armada-380-rtc",
     .data       = &armada38x_data,
     },
    {
     .compatible = "marvell,armada-8k-rtc",
     .data       = &armada8k_data,
     },
    {/* end of list */ },
};

/**
 * @brief 探测并注册 Armada 38x/8K RTC 设备
 *
 * @details 实现要点：
 *          - 用 vmm_platform_match_nodeid() 取得匹配项，据此确定
 *            38x 或 8K 的操作集与寄存器访问方式；
 *          - 分配私有结构与 100 项采样数组，初始化自旋锁；
 *          - 依次映射 "rtc" 与 "rtc-soc" 两个寄存器区域，前者失败
 *            直接返回，后者失败时回滚 "rtc" 映射；
 *          - 解析第 0 个中断，若中断号非 0 则注册告警处理函数，
 *            注册失败时回滚两个映射；
 *          - 更新 RTC-MBUS 桥时序，最后注册 rtc_device，失败时
 *            注销中断并回滚映射。
 *
 * @param[in] dev 平台设备
 *
 * @return 0 表示成功，否则为 VMM_ERR_NODEV/NOMEM 或映射、中断、
 *         RTC 注册错误码
 *
 * @note 属代码现状，本批仅登记不改：操作集选择条件写反——中断号
 *       非 0（有中断）时反而选择不支持告警的 armada38x_rtc_ops_noirq，
 *       导致可用中断时告警功能仍不可用。
 */

static int armada38x_rtc_probe(vmm_device_t *dev)
{
    const struct rtc_class_ops          *ops;
    struct armada38x_rtc                *rtc;
    const struct vmm_device_tree_nodeid *match;
    virtual_addr_t                       va;
    int                                  ret;

    match = vmm_platform_match_nodeid(dev);

    if (!match) {
        return VMM_ERR_NODEV;
    }

    rtc = vmm_devm_zalloc(dev, sizeof(struct armada38x_rtc));

    if (!rtc) {
        return VMM_ERR_NOMEM;
    }

    rtc->val_to_freq = vmm_devm_calloc(dev, SAMPLE_NR, sizeof(struct value_to_freq));

    if (!rtc->val_to_freq) {
        return VMM_ERR_NOMEM;
    }

    INIT_SPIN_LOCK(&rtc->lock);

    ret = vmm_device_tree_regmap_byname(dev->of_node, &va, "rtc");

    if (ret) {
        vmm_lerror(dev->name, "Failed to map regs error %d\n", ret);
        return ret;
    }

    rtc->regs = (void *)va;
    ret       = vmm_device_tree_regmap_byname(dev->of_node, &va, "rtc-soc");

    if (ret) {
        vmm_lerror(dev->name, "Failed to map SOC regs error %d\n", ret);
        vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs, "rtc");
        return ret;
    }

    rtc->regs_soc = (void *)va;

    rtc->irq      = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (rtc->irq) {
        ret = vmm_host_irq_register(rtc->irq, dev->name, armada38x_rtc_alarm_irq, rtc);

        if (ret) {
            vmm_lerror(dev->name, "Failed to register IRQ error %d\n", ret);
            vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs_soc, "rtc-soc");
            vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs, "rtc");
            return ret;
        }
    }

    vmm_device_driver_set_data(dev, rtc);

    if (!rtc->irq) {
        ops = &armada38x_rtc_ops;
    } else {
        /*
         * If there is no interrupt available then we can't
         * use the alarm
         */
        ops = &armada38x_rtc_ops_noirq;
    }

    rtc->data = (struct armada38x_rtc_data *)match->data;

    /* Update RTC-MBUS bridge timing parameters */
    rtc->data->update_mbus_timing(rtc);

    rtc->rtc_dev = rtc_device_register(dev, dev->name, ops, rtc);

    if (VMM_IS_ERR(rtc->rtc_dev)) {
        ret = VMM_PTR_ERR(rtc->rtc_dev);
        vmm_lerror(dev->name, "Failed to register RTC error %d\n", ret);

        if (rtc->irq) {
            vmm_host_irq_unregister(rtc->irq, rtc);
        }

        vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs_soc, "rtc-soc");
        vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs, "rtc");
        return ret;
    }

    vmm_linfo(dev->name, "registered RTC device\n");

    return 0;
}

/**
 * @brief 注销 Armada RTC 设备
 *
 * @details 从设备私有数据取回 rtc 结构，注销 rtc_device；若注册过
 *          中断则注销中断处理函数；最后按与 probe 相反的顺序释放
 *          "rtc-soc" 与 "rtc" 两个寄存器映射。
 *
 * @param[in] dev 平台设备
 *
 * @return VMM_OK
 */

static int armada38x_rtc_remove(vmm_device_t *dev)
{
    struct armada38x_rtc *rtc = vmm_device_driver_get_data(dev);

    rtc_device_unregister(rtc->rtc_dev);

    if (rtc->irq) {
        vmm_host_irq_unregister(rtc->irq, rtc);
    }

    vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs_soc, "rtc-soc");
    vmm_device_tree_regunmap_byname(dev->of_node, (virtual_addr_t)rtc->regs, "rtc");

    return VMM_OK;
}

static vmm_driver_t armada38x_rtc_driver = {
    .name        = "armada38x_rtc",
    .match_table = armada38x_rtc_devid_table,
    .probe       = armada38x_rtc_probe,
    .remove      = armada38x_rtc_remove,
};

/**
 * @brief 驱动模块初始化
 *
 * @details 向设备驱动框架注册 armada38x_rtc_driver，匹配表包含
 *          "marvell,armada-380-rtc" 与 "marvell,armada-8k-rtc"。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init armada38x_rtc_init(void)
{
    return vmm_device_driver_register_driver(&armada38x_rtc_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit armada38x_rtc_exit(void)
{
    vmm_device_driver_unregister_driver(&armada38x_rtc_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
