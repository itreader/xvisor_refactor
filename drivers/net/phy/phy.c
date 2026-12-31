/*
 * drivers/net/phy/phy.c
 *
 * Framework for configuring and reading PHY devices
 * Based on code in sungem_phy.c and gianfar_phy.c
 *
 * Author: Andy Fleming
 *
 * Copyright (c) 2004 Freescale Semiconductor, Inc.
 * Copyright (c) 2006, 2007  Maciej W. Rozycki
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 *
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/mdio.h>
#include <linux/mii.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/phy.h>
#include <linux/skbuff.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/unistd.h>
#include <linux/workqueue.h>

#include <asm/io.h>
#include <asm/irq.h>
#include <linux/atomic.h>

/**
 * @brief 打印 PHY 当前的链路状态
 *
 * @details 链路已建立时输出速度与全/半双工信息，否则输出 Link is Down；
 *          设备名取自内嵌 device 的 dev_name。
 *
 * @param[in] phydev 目标 PHY 设备
 */
void phy_print_status(struct phy_device *phydev)
{
    if (phydev->link) {
        pr_info("%s - Link is Up - %d/%s\n", dev_name(&phydev->dev), phydev->speed, DUPLEX_FULL == phydev->duplex ? "Full" : "Half");
    } else {
        pr_info("%s - Link is Down\n", dev_name(&phydev->dev));
    }
}

/**
 * @brief 清除 PHY 中断
 *
 * @details 若驱动提供了 ack_interrupt 回调则调用它应答并清除中断，
 *          否则视为成功、不做任何操作。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 回调结果，未提供回调时返回 0
 */
static int phy_clear_interrupt(struct phy_device *phydev)
{
    int err = 0;

    if (phydev->drv->ack_interrupt) {
        err = phydev->drv->ack_interrupt(phydev);
    }

    return err;
}

/**
 * @brief 按请求配置 PHY 中断
 *
 * @details 先记录 @c phydev->interrupts，若驱动实现 config_intr 则调用它
 *          完成硬件配置。
 *
 * @param[in,out] phydev 目标 PHY 设备，interrupts 字段被更新
 * @param[in] interrupts 中断使能标志（PHY_INTERRUPT_ENABLED/DISABLED）
 *
 * @return 回调结果，未提供回调时返回 0
 */
static int phy_config_interrupt(struct phy_device *phydev, uint32_t interrupts)
{
    int err            = 0;

    phydev->interrupts = interrupts;

    if (phydev->drv->config_intr) {
        err = phydev->drv->config_intr(phydev);
    }

    return err;
}

/**
 * @brief 查询自协商是否完成
 *
 * @details 读取 BMSR，读失败时返回负错误码；成功时返回 BMSR 中的
 *          BMSR_ANEGCOMPLETE 位，调用者可据其是否为零判断协商结果。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 读失败返回负错误码，否则返回 BMSR_ANEGCOMPLETE 位（0 或非 0）
 */
static inline int phy_aneg_done(struct phy_device *phydev)
{
    int retval;

    retval = phy_read(phydev, MII_BMSR);

    return (retval < 0) ? retval : (retval & BMSR_ANEGCOMPLETE);
}

/* A structure for mapping a particular speed and duplex
 * combination to a particular SUPPORTED and ADVERTISED value */
struct phy_setting {
    int      speed;
    int      duplex;
    uint32_t setting;
};

/* A mapping of all SUPPORTED settings to speed/duplex */
static const struct phy_setting settings[] = {
    {
     .speed   = 10000,
     .duplex  = DUPLEX_FULL,
     .setting = SUPPORTED_10000baseT_Full,
     },
    {
     .speed   = SPEED_1000,
     .duplex  = DUPLEX_FULL,
     .setting = SUPPORTED_1000baseT_Full,
     },
    {
     .speed   = SPEED_1000,
     .duplex  = DUPLEX_HALF,
     .setting = SUPPORTED_1000baseT_Half,
     },
    {
     .speed   = SPEED_100,
     .duplex  = DUPLEX_FULL,
     .setting = SUPPORTED_100baseT_Full,
     },
    {
     .speed   = SPEED_100,
     .duplex  = DUPLEX_HALF,
     .setting = SUPPORTED_100baseT_Half,
     },
    {
     .speed   = SPEED_10,
     .duplex  = DUPLEX_FULL,
     .setting = SUPPORTED_10baseT_Full,
     },
    {
     .speed   = SPEED_10,
     .duplex  = DUPLEX_HALF,
     .setting = SUPPORTED_10baseT_Half,
     },
};

#define MAX_NUM_SETTINGS ARRAY_SIZE(settings)

/**
 * @brief 在速率/双工表中查找匹配项
 *
 * @details 线性扫描 settings 数组，找到 speed 与 duplex 同时相等的表项即返回
 *          其下标；没有匹配时返回最后一个表项（10M 半双工）的下标。
 *
 * @param[in] speed 目标速率
 * @param[in] duplex 目标双工模式
 *
 * @return 匹配表项下标，无匹配时返回 MAX_NUM_SETTINGS - 1
 */
static inline int phy_find_setting(int speed, int duplex)
{
    int idx = 0;

    while (idx < ARRAY_SIZE(settings) && (settings[idx].speed != speed || settings[idx].duplex != duplex)) {
        idx++;
    }

    return idx < MAX_NUM_SETTINGS ? idx : MAX_NUM_SETTINGS - 1;
}

/**
 * @brief 从指定位置起查找 PHY 能力支持的第一项设置
 *
 * @details settings 表按速率从高到低排列，函数从 @p idx 向后扫描，返回
 *          第一个 setting 位与 @p features 有交集的表项下标；扫描到末尾仍
 *          无交集时返回最后一项下标。
 *
 * @param[in] idx 起始下标
 * @param[in] features PHY 支持的能力位图（通常为 phydev->supported）
 *
 * @return 首个可用表项下标，无可用项时返回 MAX_NUM_SETTINGS - 1
 */
static inline int phy_find_valid(int idx, uint32_t features)
{
    while (idx < MAX_NUM_SETTINGS && !(settings[idx].setting & features)) {
        idx++;
    }

    return idx < MAX_NUM_SETTINGS ? idx : MAX_NUM_SETTINGS - 1;
}

/**
 * @brief 把 PHY 的速率与双工修正到其能力范围内
 *
 * @details 若 supported 中不含 SUPPORTED_Autoneg，则强制关闭自协商；随后
 *          以当前 speed/duplex 定位表项，再向后寻找第一个被 supported 支持
 *          的设置并回写，从而在强制模式下退到可用的最高速率/双工组合。
 *
 * @param[in,out] phydev 目标 PHY 设备，autoneg/speed/duplex 可能被修改
 */
static void phy_sanitize_settings(struct phy_device *phydev)
{
    uint32_t features = phydev->supported;
    int      idx;

    /* Sanitize settings based on PHY capabilities */
    if ((features & SUPPORTED_Autoneg) == 0) {
        phydev->autoneg = AUTONEG_DISABLE;
    }

    idx            = phy_find_valid(phy_find_setting(phydev->speed, phydev->duplex), features);

    phydev->speed  = settings[idx].speed;
    phydev->duplex = settings[idx].duplex;
}

#if 0
/**
 * @brief 按 ethtool 请求设置 PHY 参数（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为：校验 PHY 地址，
 *          用 supported 裁剪 advertising；校验自协商取值，自协商开启时要求
 *          广告掩码非空，关闭时要求速率与双工合法；随后写回 autoneg、speed、
 *          advertising（同步 ADVERTISED_Autoneg 位）与 duplex，并调用
 *          phy_start_aneg 重新启动协商。
 *
 * @param[in,out] phydev 目标 PHY 设备，参数被就地更新
 * @param[in] cmd ethtool 请求
 *
 * @return 成功返回 0，参数非法返回 -EINVAL
 */
int phy_ethtool_sset(struct phy_device *phydev, struct ethtool_cmd *cmd)
{
    uint32_t speed = ethtool_cmd_speed(cmd);

    if (cmd->phy_address != phydev->addr)
        return -EINVAL;

    /* We make sure that we don't pass unsupported
     * values in to the PHY */
    cmd->advertising &= phydev->supported;

    /* Verify the settings we care about. */
    if (cmd->autoneg != AUTONEG_ENABLE && cmd->autoneg != AUTONEG_DISABLE)
        return -EINVAL;

    if (cmd->autoneg == AUTONEG_ENABLE && cmd->advertising == 0)
        return -EINVAL;

    if (cmd->autoneg == AUTONEG_DISABLE &&
            ((speed != SPEED_1000 &&
              speed != SPEED_100 &&
              speed != SPEED_10) ||
             (cmd->duplex != DUPLEX_HALF &&
              cmd->duplex != DUPLEX_FULL)))
        return -EINVAL;

    phydev->autoneg = cmd->autoneg;

    phydev->speed = speed;

    phydev->advertising = cmd->advertising;

    if (AUTONEG_ENABLE == cmd->autoneg)
        phydev->advertising |= ADVERTISED_Autoneg;
    else
        phydev->advertising &= ~ADVERTISED_Autoneg;

    phydev->duplex = cmd->duplex;

    /* Restart the PHY */
    phy_start_aneg(phydev);

    return 0;
}
EXPORT_SYMBOL(phy_ethtool_sset);

/**
 * @brief 读取 PHY 参数填充 ethtool 结构（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为把 supported、
 *          advertising、speed、duplex、autoneg 以及端口类型 PORT_MII、PHY
 *          地址、收发器类型（内部/外部）写入 @p cmd。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[out] cmd 待填充的 ethtool 命令结构
 *
 * @return 恒返回 0
 */

int phy_ethtool_gset(struct phy_device *phydev, struct ethtool_cmd *cmd)
{
    cmd->supported = phydev->supported;

    cmd->advertising = phydev->advertising;

    ethtool_cmd_speed_set(cmd, phydev->speed);
    cmd->duplex = phydev->duplex;
    cmd->port = PORT_MII;
    cmd->phy_address = phydev->addr;
    cmd->transceiver = phy_is_internal(phydev) ?
                       XCVR_INTERNAL : XCVR_EXTERNAL;
    cmd->autoneg = phydev->autoneg;

    return 0;
}
EXPORT_SYMBOL(phy_ethtool_gset);

/**
 * @brief PHY 的通用 MII ioctl 接口（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。SIOCGMIIPHY 回填 PHY
 *          地址后与 SIOCGMIIREG 一起走总线读；SIOCSMIIREG 在目标地址匹配时
 *          根据 BMCR 更新 autoneg/duplex/speed，或缓存 MII_ADVERTISE 的写入
 *          值，然后写寄存器，若写的是带 RESET 的 BMCR 还会重新扫描 fixup 并
 *          调用驱动的 config_init；SIOCSHWTSTAMP 在驱动提供 hwtstamp 时转交，
 *          否则与其他命令一样返回 -EOPNOTSUPP。
 *
 * @param[in,out] phydev 目标 PHY 设备，可能更新 autoneg/speed/duplex/advertising
 * @param[in,out] ifr socket ioctl 请求，携带 mii_ioctl_data
 * @param[in] cmd ioctl 命令
 *
 * @return 成功返回 0，不支持的命令返回 -EOPNOTSUPP
 */
int phy_mii_ioctl(struct phy_device *phydev,
                  struct ifreq *ifr, int cmd)
{
    struct mii_ioctl_data *mii_data = if_mii(ifr);
    uint16_t val = mii_data->val_in;

    switch (cmd) {
    case SIOCGMIIPHY:
        mii_data->phy_id = phydev->addr;

    /* fall through */

    case SIOCGMIIREG:
        mii_data->val_out = mdiobus_read(phydev->bus, mii_data->phy_id,
                                         mii_data->reg_num);
        break;

    case SIOCSMIIREG:
        if (mii_data->phy_id == phydev->addr) {
            switch(mii_data->reg_num) {
            case MII_BMCR:
                if ((val & (BMCR_RESET|BMCR_ANENABLE)) == 0)
                    phydev->autoneg = AUTONEG_DISABLE;
                else
                    phydev->autoneg = AUTONEG_ENABLE;

                if ((!phydev->autoneg) && (val & BMCR_FULLDPLX))
                    phydev->duplex = DUPLEX_FULL;
                else
                    phydev->duplex = DUPLEX_HALF;

                if ((!phydev->autoneg) &&
                        (val & BMCR_SPEED1000))
                    phydev->speed = SPEED_1000;
                else if ((!phydev->autoneg) &&
                         (val & BMCR_SPEED100))
                    phydev->speed = SPEED_100;

                break;

            case MII_ADVERTISE:
                phydev->advertising = val;
                break;

            default:
                /* do nothing */
                break;
            }
        }

        mdiobus_write(phydev->bus, mii_data->phy_id,
                      mii_data->reg_num, val);

        if (mii_data->reg_num == MII_BMCR &&
                val & BMCR_RESET &&
                phydev->drv->config_init) {
            phy_scan_fixups(phydev);
            phydev->drv->config_init(phydev);
        }

        break;

    case SIOCSHWTSTAMP:
        if (phydev->drv->hwtstamp)
            return phydev->drv->hwtstamp(phydev, ifr);

    /* fall through */

    default:
        return -EOPNOTSUPP;
    }

    return 0;
}
EXPORT_SYMBOL(phy_mii_ioctl);
#endif

/**
 * @brief 启动 PHY 自协商或强制模式配置
 *
 * @details 持锁执行：自协商关闭时先调用 phy_sanitize_settings 修正速率与
 *          双工，再调用驱动的 config_aneg；失败直接解锁返回。成功且状态
 *          不是 PHY_HALTED 时，按自协商开关把状态置为 PHY_AN 或 PHY_FORCING，
 *          并设置相应的链路超时。
 *
 * @param[in,out] phydev 目标 PHY 设备
 *
 * @return 驱动 config_aneg 的结果，负值表示失败
 */
int phy_start_aneg(struct phy_device *phydev)
{
    int err;

    mutex_lock(&phydev->lock);

    if (AUTONEG_DISABLE == phydev->autoneg) {
        phy_sanitize_settings(phydev);
    }

    err = phydev->drv->config_aneg(phydev);

    if (err < 0) {
        goto out_unlock;
    }

    if (phydev->state != PHY_HALTED) {
        if (AUTONEG_ENABLE == phydev->autoneg) {
            phydev->state        = PHY_AN;
            phydev->link_timeout = PHY_AN_TIMEOUT;
        } else {
            phydev->state        = PHY_FORCING;
            phydev->link_timeout = PHY_FORCE_TIMEOUT;
        }
    }

out_unlock:
    mutex_unlock(&phydev->lock);
    return err;
}

/**
 * @brief 启动 PHY 状态机
 *
 * @details 记录状态变化回调后，把 state_queue 延迟 1 秒（HZ）投递到系统
 *          工作队列，此后状态机按 PHY_STATE_TIME 周期自行续排。
 *
 * @param[in,out] phydev 目标 PHY 设备
 * @param[in] handler 状态变化通知回调，可为 NULL
 */
void phy_start_machine(struct phy_device *phydev, void (*handler)(struct net_device *))
{
    phydev->adjust_state = handler;

    queue_delayed_work(system_power_efficient_wq, &phydev->state_queue, HZ);
}

/**
 * @brief 停止 PHY 状态机
 *
 * @details 同步取消延迟工作，加锁后把高于 PHY_UP 的状态回退为 PHY_UP，
 *          解锁后清除状态变化回调。必须在 phy_detach 之前调用。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
void phy_stop_machine(struct phy_device *phydev)
{
    cancel_delayed_work_sync(&phydev->state_queue);

    mutex_lock(&phydev->lock);

    if (phydev->state > PHY_UP) {
        phydev->state = PHY_UP;
    }

    mutex_unlock(&phydev->lock);

    phydev->adjust_state = NULL;
}

/**
 * @brief 把 PHY 置为 HALTED 状态
 *
 * @details 在读写出错时调用，持锁把状态改为 PHY_HALTED 后解锁。
 *          不可在中断上下文或已持有 phydev->lock 时调用。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
static void phy_error(struct phy_device *phydev)
{
    mutex_lock(&phydev->lock);
    phydev->state = PHY_HALTED;
    mutex_unlock(&phydev->lock);
}

/**
 * @brief PHY 中断处理函数
 *
 * @details 若 PHY 已处于 HALTED 状态则返回 IRQ_NONE，表示中断不属于本设备；
 *          否则立即禁止该中断线（避免在中断上下文写 MDIO 总线）、累加
 *          irq_disable 计数，并把 phy_queue 工作排入系统工作队列，由
 *          phy_change 完成清除与恢复。
 *
 * @param[in] irq 中断号
 * @param[in] phy_dat 注册中断时传入的 phy_device 指针
 *
 * @return 已处理返回 IRQ_HANDLED，非本设备中断返回 IRQ_NONE
 */
static irqreturn_t phy_interrupt(int irq, void *phy_dat)
{
    struct phy_device *phydev = phy_dat;

    if (PHY_HALTED == phydev->state) {
        return IRQ_NONE; /* It can't be ours.  */
    }

    /* The MDIO bus is not allowed to be written in interrupt
     * context, so we need to disable the irq here.  A work
     * queue will write the PHY to disable and clear the
     * interrupt, and then reenable the irq line. */
    disable_irq_nosync(irq);
    atomic_inc(&phydev->irq_disable);

    queue_work(system_power_efficient_wq, &phydev->phy_queue);

    return IRQ_HANDLED;
}

/**
 * @brief 在 PHY 侧使能中断
 *
 * @details 先清除可能挂起的中断，再以 PHY_INTERRUPT_ENABLED 配置中断；
 *          任一步失败立即返回该错误。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，否则返回负错误码
 */
static int phy_enable_interrupts(struct phy_device *phydev)
{
    int err;

    err = phy_clear_interrupt(phydev);

    if (err < 0) {
        return err;
    }

    err = phy_config_interrupt(phydev, PHY_INTERRUPT_ENABLED);

    return err;
}

/**
 * @brief 在 PHY 侧关闭中断并清除挂起状态
 *
 * @details 先以 PHY_INTERRUPT_DISABLED 配置中断，再清除挂起中断；任一失败
 *          都会把 PHY 置为 HALTED 状态（phy_error）并返回错误码。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，失败返回负错误码
 */
static int phy_disable_interrupts(struct phy_device *phydev)
{
    int err;

    /* Disable PHY interrupts */
    err = phy_config_interrupt(phydev, PHY_INTERRUPT_DISABLED);

    if (err) {
        goto phy_err;
    }

    /* Clear the interrupt */
    err = phy_clear_interrupt(phydev);

    if (err) {
        goto phy_err;
    }

    return 0;

phy_err:
    phy_error(phydev);

    return err;
}

/**
 * @brief 申请并使能 PHY 中断
 *
 * @details 先把 irq_disable 计数清零，再以共享方式申请中断；申请失败时打印
 *          告警并把 phydev->irq 改为 PHY_POLL（退化为轮询）后返回成功。
 *          申请成功则调用 phy_enable_interrupts 使能中断。
 *
 * @param[in,out] phydev 目标 PHY 设备
 *
 * @return 成功或退化为轮询返回 0，使能中断失败返回负错误码
 */
int phy_start_interrupts(struct phy_device *phydev)
{
    int err = 0;

    atomic_set(&phydev->irq_disable, 0);

    if (request_irq(phydev->irq, phy_interrupt, IRQF_SHARED, "phy_interrupt", phydev) < 0) {
        pr_warn("%s: Can't get IRQ %d (PHY)\n", phydev->bus->name, phydev->irq);
        phydev->irq = PHY_POLL;
        return 0;
    }

    err = phy_enable_interrupts(phydev);

    return err;
}

EXPORT_SYMBOL(phy_start_interrupts);

/**
 * @brief 关闭并释放 PHY 中断
 *
 * @details 先关闭 PHY 侧中断，失败时置 PHY 为 HALTED；随后释放中断线，
 *          同步取消可能挂起的 phy_queue 工作，并按 irq_disable 计数逐次
 *          调用 enable_irq，补偿 phy_interrupt 中被禁止但未恢复的中断。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 关闭中断步骤的结果，0 表示成功
 */
int phy_stop_interrupts(struct phy_device *phydev)
{
    int err;

    err = phy_disable_interrupts(phydev);

    if (err) {
        phy_error(phydev);
    }

    free_irq(phydev->irq, phydev);

    /*
     * Cannot call flush_scheduled_work() here as desired because
     * of rtnl_lock(), but we do not really care about what would
     * be done, except from enable_irq(), so cancel any work
     * possibly pending and take care of the matter below.
     */
    cancel_work_sync(&phydev->phy_queue);

    /*
     * If work indeed has been cancelled, disable_irq() will have
     * been left unbalanced from phy_interrupt() and enable_irq()
     * has to be called so that other devices on the line work.
     */
    while (atomic_dec_return(&phydev->irq_disable) >= 0) {
        enable_irq(phydev->irq);
    }

    return err;
}

EXPORT_SYMBOL(phy_stop_interrupts);

/**
 * @brief 处理 PHY 中断后续工作的延迟任务
 *
 * @details 若驱动提供 did_interrupt 且判定中断不来自本 PHY，则仅恢复中断线
 *          后返回；否则先关闭 PHY 中断，把 RUNNING/NOLINK 状态改为
 *          PHY_CHANGELINK，恢复中断线并在未挂起时重新使能中断，最后取消并
 *          立即重排状态机，使其尽快处理链路变化。任一步失败都会把 PHY 置为
 *          HALTED。
 *
 * @param[in] work 内嵌于 phy_device 的 phy_queue 工作项
 */
void phy_change(struct work_struct *work)
{
    int                err;
    struct phy_device *phydev = container_of(work, struct phy_device, phy_queue);

    if (phydev->drv->did_interrupt && !phydev->drv->did_interrupt(phydev)) {
        goto ignore;
    }

    err = phy_disable_interrupts(phydev);

    if (err) {
        goto phy_err;
    }

    mutex_lock(&phydev->lock);

    if ((PHY_RUNNING == phydev->state) || (PHY_NOLINK == phydev->state)) {
        phydev->state = PHY_CHANGELINK;
    }

    mutex_unlock(&phydev->lock);

    atomic_dec(&phydev->irq_disable);
    enable_irq(phydev->irq);

    /* Reenable interrupts */
    if (PHY_HALTED != phydev->state) {
        err = phy_config_interrupt(phydev, PHY_INTERRUPT_ENABLED);
    }

    if (err) {
        goto irq_enable_err;
    }

    /* reschedule state queue work to run as soon as possible */
    cancel_delayed_work_sync(&phydev->state_queue);
    queue_delayed_work(system_power_efficient_wq, &phydev->state_queue, 0);

    return;

ignore:
    atomic_dec(&phydev->irq_disable);
    enable_irq(phydev->irq);
    return;

irq_enable_err:
    disable_irq(phydev->irq);
    atomic_inc(&phydev->irq_disable);
phy_err:
    phy_error(phydev);
}

/**
 * @brief 停止 PHY，关闭链路检查与中断
 *
 * @details 持锁执行：已处于 HALTED 则直接返回；若中断号有效，先关闭 PHY
 *          中断并清除挂起中断；最后把状态置为 PHY_HALTED。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
void phy_stop(struct phy_device *phydev)
{
    mutex_lock(&phydev->lock);

    if (PHY_HALTED == phydev->state) {
        goto out_unlock;
    }

    if (phy_interrupt_is_valid(phydev)) {
        /* Disable PHY Interrupts */
        phy_config_interrupt(phydev, PHY_INTERRUPT_DISABLED);

        /* Clear any pending interrupts */
        phy_clear_interrupt(phydev);
    }

    phydev->state = PHY_HALTED;

out_unlock:
    mutex_unlock(&phydev->lock);

    /*
     * Cannot call flush_scheduled_work() here as desired because
     * of rtnl_lock(), but PHY_HALTED shall guarantee phy_change()
     * will not reenable interrupts.
     */
}

/**
 * @brief 启动或重启 PHY 状态机
 *
 * @details 持锁按当前状态推进：PHY_STARTING 转为 PHY_PENDING，PHY_READY 转为
 *          PHY_UP，PHY_HALTED 转为 PHY_RESUMING，其余状态保持不变。用于设备
 *          启动时以及 phy_stop 之后恢复运行。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
void phy_start(struct phy_device *phydev)
{
    mutex_lock(&phydev->lock);

    switch (phydev->state) {
        case PHY_STARTING:
            phydev->state = PHY_PENDING;
            break;

        case PHY_READY:
            phydev->state = PHY_UP;
            break;

        case PHY_HALTED:
            phydev->state = PHY_RESUMING;

        default:
            break;
    }

    mutex_unlock(&phydev->lock);
}

/**
 * @brief PHY 状态机主体，按当前状态推进链路管理
 *
 * @details 持锁处理各状态：PHY_UP 请求重新自协商并复位超时；PHY_AN 读取链路
 *          与协商结果，链路断开转 PHY_NOLINK，协商完成转 PHY_RUNNING，超时则
 *          再次自协商（带 PHY_HAS_MAGICANEG 时立即退出 switch）；PHY_NOLINK
 *          检测到链路恢复则转 PHY_RUNNING；PHY_FORCING 用 genphy_update_link
 *          检查链路，超时后重新自协商；PHY_RUNNING 在轮询模式下转为
 *          PHY_CHANGELINK 以重读状态；PHY_CHANGELINK 按新链路状态在
 *          PHY_RUNNING/PHY_NOLINK 间切换并重新使能中断；PHY_HALTED 关闭载波；
 *          PHY_RESUMING 重新使能中断并依据协商状态恢复到 AN/RUNNING/NOLINK。
 *          每个分支都会在状态跃迁时同步载波并调用 adjust_link 通知驱动。
 *          解锁后按需调用 phy_start_aneg，出错则进入 HALTED，最后按
 *          PHY_STATE_TIME 重新排队。
 *
 * @param[in] work 内嵌于 phy_device 的 state_queue 延迟工作项
 */
void phy_state_machine(struct work_struct *work)
{
    struct delayed_work *dwork      = to_delayed_work(work);
    struct phy_device   *phydev     = container_of(dwork, struct phy_device, state_queue);
    int                  needs_aneg = 0;
    int                  err        = 0;

    mutex_lock(&phydev->lock);

    if (phydev->adjust_state) {
        phydev->adjust_state(phydev->attached_dev);
    }

    switch (phydev->state) {
        case PHY_DOWN:
        case PHY_STARTING:
        case PHY_READY:
        case PHY_PENDING:
            break;

        case PHY_UP:
            needs_aneg           = 1;

            phydev->link_timeout = PHY_AN_TIMEOUT;

            break;

        case PHY_AN:
            err = phy_read_status(phydev);

            if (err < 0) {
                break;
            }

            /* If the link is down, give up on
             * negotiation for now */
            if (!phydev->link) {
                phydev->state = PHY_NOLINK;
                netif_carrier_off(phydev->attached_dev);
                phydev->adjust_link(phydev->attached_dev);
                break;
            }

            /* Check if negotiation is done.  Break
             * if there's an error */
            err = phy_aneg_done(phydev);

            if (err < 0) {
                break;
            }

            /* If AN is done, we're running */
            if (err > 0) {
                phydev->state = PHY_RUNNING;
                netif_carrier_on(phydev->attached_dev);
                phydev->adjust_link(phydev->attached_dev);

            } else if (0 == phydev->link_timeout--) {
                needs_aneg = 1;

                /* If we have the magic_aneg bit,
                 * we try again */
                if (phydev->drv->flags & PHY_HAS_MAGICANEG) {
                    break;
                }
            }

            break;

        case PHY_NOLINK:
            err = phy_read_status(phydev);

            if (err) {
                break;
            }

            if (phydev->link) {
                phydev->state = PHY_RUNNING;
                netif_carrier_on(phydev->attached_dev);
                phydev->adjust_link(phydev->attached_dev);
            }

            break;

        case PHY_FORCING:
            err = genphy_update_link(phydev);

            if (err) {
                break;
            }

            if (phydev->link) {
                phydev->state = PHY_RUNNING;
                netif_carrier_on(phydev->attached_dev);
            } else {
                if (0 == phydev->link_timeout--) {
                    needs_aneg = 1;
                }
            }

            phydev->adjust_link(phydev->attached_dev);
            break;

        case PHY_RUNNING:

            /* Only register a CHANGE if we are
             * polling or ignoring interrupts
             */
            if (!phy_interrupt_is_valid(phydev)) {
                phydev->state = PHY_CHANGELINK;
            }

            break;

        case PHY_CHANGELINK:
            err = phy_read_status(phydev);

            if (err) {
                break;
            }

            if (phydev->link) {
                phydev->state = PHY_RUNNING;
                netif_carrier_on(phydev->attached_dev);
            } else {
                phydev->state = PHY_NOLINK;
                netif_carrier_off(phydev->attached_dev);
            }

            phydev->adjust_link(phydev->attached_dev);

            if (phy_interrupt_is_valid(phydev)) {
                err = phy_config_interrupt(phydev, PHY_INTERRUPT_ENABLED);
            }

            break;

        case PHY_HALTED:
            if (phydev->link) {
                phydev->link = 0;
                netif_carrier_off(phydev->attached_dev);
                phydev->adjust_link(phydev->attached_dev);
            }

            break;

        case PHY_RESUMING:

            err = phy_clear_interrupt(phydev);

            if (err) {
                break;
            }

            err = phy_config_interrupt(phydev, PHY_INTERRUPT_ENABLED);

            if (err) {
                break;
            }

            if (AUTONEG_ENABLE == phydev->autoneg) {
                err = phy_aneg_done(phydev);

                if (err < 0) {
                    break;
                }

                /* err > 0 if AN is done.
                 * Otherwise, it's 0, and we're
                 * still waiting for AN */
                if (err > 0) {
                    err = phy_read_status(phydev);

                    if (err) {
                        break;
                    }

                    if (phydev->link) {
                        phydev->state = PHY_RUNNING;
                        netif_carrier_on(phydev->attached_dev);
                    } else {
                        phydev->state = PHY_NOLINK;
                    }

                    phydev->adjust_link(phydev->attached_dev);
                } else {
                    phydev->state        = PHY_AN;
                    phydev->link_timeout = PHY_AN_TIMEOUT;
                }
            } else {
                err = phy_read_status(phydev);

                if (err) {
                    break;
                }

                if (phydev->link) {
                    phydev->state = PHY_RUNNING;
                    netif_carrier_on(phydev->attached_dev);
                } else {
                    phydev->state = PHY_NOLINK;
                }

                phydev->adjust_link(phydev->attached_dev);
            }

            break;
        default:
            break;
    }

    mutex_unlock(&phydev->lock);

    if (needs_aneg) {
        err = phy_start_aneg(phydev);
    }

    if (err < 0) {
        phy_error(phydev);
    }

    queue_delayed_work(system_power_efficient_wq, &phydev->state_queue, PHY_STATE_TIME * HZ);
}

/**
 * @brief 由 MAC 通知 PHY 链路状态变化
 *
 * @details 先同步取消可能正在执行的 phy_queue 工作，写入新的链路状态，
 *          再重新调度该工作，使 phy_change 按新状态处理。
 *
 * @param[in,out] phydev 目标 PHY 设备
 * @param[in] new_link 新的链路状态（非零表示已连接）
 */

void phy_mac_interrupt(struct phy_device *phydev, int new_link)
{
    cancel_work_sync(&phydev->phy_queue);
    phydev->link = new_link;
    schedule_work(&phydev->phy_queue);
}

EXPORT_SYMBOL(phy_mac_interrupt);

/**
 * @brief 通过 Clause 22 寄存器间接选中 MMD 的目标寄存器
 *
 * @details 依次向 MII_MMD_CTRL 写 MMD 设备号、向 MII_MMD_DATA 写目标寄存器
 *          地址，最后向 MII_MMD_CTRL 写入 @c devad | MII_MMD_CTRL_NOINCR，
 *          选中“数据访问、地址不自增”功能，为后续读写 MMD 数据寄存器做准备。
 *
 * @param[in] bus MII 总线
 * @param[in] prtad 目标 MMD 寄存器地址
 * @param[in] devad MMD 设备号
 * @param[in] addr PHY 在总线上的地址
 */

static inline void mmd_phy_indirect(struct mii_bus *bus, int prtad, int devad, int addr)
{
    /* Write the desired MMD Devad */
    bus->write(bus, addr, MII_MMD_CTRL, devad);

    /* Write the desired MMD register address */
    bus->write(bus, addr, MII_MMD_DATA, prtad);

    /* Select the Function : DATA with no post increment */
    bus->write(bus, addr, MII_MMD_CTRL, (devad | MII_MMD_CTRL_NOINCR));
}

/**
 * @brief 间接读取 MMD 寄存器
 *
 * @details 驱动提供 read_mmd_indirect 钩子时直接调用（适用于不支持标准
 *          Clause 45 间接访问的 PHY）；否则先用 mmd_phy_indirect 选中目标，
 *          再从 MII_MMD_DATA 读出数据。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] prtad 目标 MMD 寄存器地址
 * @param[in] devad MMD 设备号
 * @param[in] addr PHY 在总线上的地址
 *
 * @return 读到的寄存器值，负值表示失败
 */
static int phy_read_mmd_indirect(struct phy_device *phydev, int prtad, int devad, int addr)
{
    struct phy_driver *phydrv = phydev->drv;
    uint32_t           ret;

    if (phydrv->read_mmd_indirect == NULL) {
        mmd_phy_indirect(phydev->bus, prtad, devad, addr);

        /* Read the content of the MMD's selected register */
        ret = phydev->bus->read(phydev->bus, addr, MII_MMD_DATA);
    } else {
        ret = phydrv->read_mmd_indirect(phydev, prtad, devad, addr);
    }

    return ret;
}

/**
 * @brief 间接写入 MMD 寄存器
 *
 * @details 驱动提供 write_mmd_indirect 钩子时直接调用；否则先用
 *          mmd_phy_indirect 选中目标，再把 @p data 写入 MII_MMD_DATA。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] prtad 目标 MMD 寄存器地址
 * @param[in] devad MMD 设备号
 * @param[in] addr PHY 在总线上的地址
 * @param[in] data 待写入的数据
 */
static void phy_write_mmd_indirect(struct phy_device *phydev, int prtad, int devad, int addr, uint32_t data)
{
    struct phy_driver *phydrv = phydev->drv;

    if (phydrv->write_mmd_indirect == NULL) {
        mmd_phy_indirect(phydev->bus, prtad, devad, addr);

        /* Write the data into MMD's selected register */
        phydev->bus->write(phydev->bus, addr, MII_MMD_DATA, data);
    } else {
        phydrv->write_mmd_indirect(phydev, prtad, devad, addr, data);
    }
}

/**
 * @brief 检查并初始化节能以太网（EEE）功能
 *
 * @details 仅当 PHY 工作在全双工且接口为 MII/GMII/RGMII 时继续：先读链路
 *          状态以取得正确的速率/双工，再读 MMD 3.20 的 EEE 能力，能力为空
 *          则判定不支持；随后读取对端与本端的 EEE 广告，取三者交集判断当前
 *          协商速率是否支持 EEE。若 @p clock_stop_enable 为真，还会在 PCS
 *          CTRL1 中置位时钟停止使能位。接口不满足或能力不匹配时返回
 *          -EPROTONOSUPPORT。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] clock_stop_enable 是否允许 PHY 在 LPI 期间停止 xMII 时钟
 *
 * @return EEE 可用返回 0，不支持返回 -EPROTONOSUPPORT，读写失败返回负错误码
 */
int phy_init_eee(struct phy_device *phydev, bool clock_stop_enable)
{
    int ret = -EPROTONOSUPPORT;

    /* According to 802.3az,the EEE is supported only in full duplex-mode.
     * Also EEE feature is active when core is operating with MII, GMII
     * or RGMII.
     */
    if ((phydev->duplex == DUPLEX_FULL) && ((phydev->interface == PHY_INTERFACE_MODE_MII) || (phydev->interface == PHY_INTERFACE_MODE_GMII) ||
                                            (phydev->interface == PHY_INTERFACE_MODE_RGMII))) {
        int      eee_lp, eee_cap, eee_adv;
        uint32_t lp, cap, adv;
        int      idx, status;

        /* Read phy status to properly get the right settings */
        status = phy_read_status(phydev);

        if (status) {
            return status;
        }

        /* First check if the EEE ability is supported */
        eee_cap = phy_read_mmd_indirect(phydev, MDIO_PCS_EEE_ABLE, MDIO_MMD_PCS, phydev->addr);

        if (eee_cap < 0) {
            return eee_cap;
        }

        cap = mmd_eee_cap_to_ethtool_sup_t(eee_cap);

        if (!cap) {
            goto eee_exit;
        }

        /* Check which link settings negotiated and verify it in
         * the EEE advertising registers.
         */
        eee_lp = phy_read_mmd_indirect(phydev, MDIO_AN_EEE_LPABLE, MDIO_MMD_AN, phydev->addr);

        if (eee_lp < 0) {
            return eee_lp;
        }

        eee_adv = phy_read_mmd_indirect(phydev, MDIO_AN_EEE_ADV, MDIO_MMD_AN, phydev->addr);

        if (eee_adv < 0) {
            return eee_adv;
        }

        adv = mmd_eee_adv_to_ethtool_adv_t(eee_adv);
        lp  = mmd_eee_adv_to_ethtool_adv_t(eee_lp);
        idx = phy_find_setting(phydev->speed, phydev->duplex);

        if (!(lp & adv & settings[idx].setting)) {
            goto eee_exit;
        }

        if (clock_stop_enable) {
            /* Configure the PHY to stop receiving xMII
             * clock while it is signaling LPI.
             */
            int val = phy_read_mmd_indirect(phydev, MDIO_CTRL1, MDIO_MMD_PCS, phydev->addr);

            if (val < 0) {
                return val;
            }

            val |= MDIO_PCS_CTRL1_CLKSTOP_EN;
            phy_write_mmd_indirect(phydev, MDIO_CTRL1, MDIO_MMD_PCS, phydev->addr, val);
        }

        ret = 0; /* EEE supported */
    }

eee_exit:
    return ret;
}

EXPORT_SYMBOL(phy_init_eee);

/**
 * @brief 读取 EEE 唤醒错误计数
 *
 * @details 读取 MMD 3 的 MDIO_PCS_EEE_WK_ERR 寄存器，返回 PHY 未能正常完成
 *          唤醒序列的次数。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 错误计数值，负值表示读取失败
 */
int phy_get_eee_err(struct phy_device *phydev)
{
    return phy_read_mmd_indirect(phydev, MDIO_PCS_EEE_WK_ERR, MDIO_MMD_PCS, phydev->addr);
}

EXPORT_SYMBOL(phy_get_eee_err);

#if 0
/**
 * @brief 读取 EEE 能力与状态（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为依次读取 MMD 3.20
 *          的能力、MMD 7 的本端广告与对端广告，转换为 ethtool 表示后填入
 *          @p data 的 supported/advertised/lp_advertised 字段，任一读取失败
 *          立即返回其错误码。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[out] data 待填充的 ethtool EEE 数据
 *
 * @return 成功返回 0，读取失败返回负错误码
 */
int phy_ethtool_get_eee(struct phy_device *phydev, struct ethtool_eee *data)
{
    int val;

    /* Get Supported EEE */
    val = phy_read_mmd_indirect(phydev, MDIO_PCS_EEE_ABLE,
                                MDIO_MMD_PCS, phydev->addr);

    if (val < 0)
        return val;

    data->supported = mmd_eee_cap_to_ethtool_sup_t(val);

    /* Get advertisement EEE */
    val = phy_read_mmd_indirect(phydev, MDIO_AN_EEE_ADV,
                                MDIO_MMD_AN, phydev->addr);

    if (val < 0)
        return val;

    data->advertised = mmd_eee_adv_to_ethtool_adv_t(val);

    /* Get LP advertisement EEE */
    val = phy_read_mmd_indirect(phydev, MDIO_AN_EEE_LPABLE,
                                MDIO_MMD_AN, phydev->addr);

    if (val < 0)
        return val;

    data->lp_advertised = mmd_eee_adv_to_ethtool_adv_t(val);

    return 0;
}
EXPORT_SYMBOL(phy_ethtool_get_eee);

/**
 * @brief 设置 EEE 广告（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为把 ethtool 的
 *          advertised 掩码转换为 MMD 表示，写入 AN MMD 的 EEE 广告寄存器。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] data 期望的 EEE 设置
 *
 * @return 恒返回 0（未检查写入结果）
 */
int phy_ethtool_set_eee(struct phy_device *phydev, struct ethtool_eee *data)
{
    int val;

    val = ethtool_adv_to_mmd_eee_adv_t(data->advertised);
    phy_write_mmd_indirect(phydev, MDIO_AN_EEE_ADV, MDIO_MMD_AN,
                           phydev->addr, val);

    return 0;
}
EXPORT_SYMBOL(phy_ethtool_set_eee);

/**
 * @brief 设置 PHY 的唤醒（WoL）配置（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译；驱动实现 set_wol 时转交，
 *          否则返回 -EOPNOTSUPP。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] wol 唤醒配置
 *
 * @return 驱动结果，未实现时返回 -EOPNOTSUPP
 */

int phy_ethtool_set_wol(struct phy_device *phydev, struct ethtool_wolinfo *wol)
{
    if (phydev->drv->set_wol)
        return phydev->drv->set_wol(phydev, wol);

    return -EOPNOTSUPP;
}
EXPORT_SYMBOL(phy_ethtool_set_wol);

/**
 * @brief 读取 PHY 的唤醒（WoL）配置（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译；驱动实现 get_wol 时
 *          调用它填充 @p wol，否则不做任何操作。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[out] wol 用于输出唤醒配置
 */

void phy_ethtool_get_wol(struct phy_device *phydev, struct ethtool_wolinfo *wol)
{
    if (phydev->drv->get_wol)
        phydev->drv->get_wol(phydev, wol);
}
EXPORT_SYMBOL(phy_ethtool_get_wol);
#endif
