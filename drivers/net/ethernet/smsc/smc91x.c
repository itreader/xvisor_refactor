/**
 * @file drivers/net/ethernet/smsc/smc91x.c
 * @brief 中文简要说明
 */
/*
 * smc91x.c
 * This is a driver for SMSC's 91C9x/91C1xx single-chip Ethernet devices.
 *
 * Copyright (C) 1996 by Erik Stahlman
 * Copyright (C) 2001 Standard Microsystems Corporation
 *  Developed by Simple Network Magic Corporation
 * Copyright (C) 2003 Monta Vista Software, Inc.
 *  Unified SMC91x driver by Nicolas Pitre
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
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 * Arguments:
 *  io  = for the base address
 *  irq = for the IRQ
 *  nowait  = 0 for normal wait states, 1 eliminates additional wait states
 *
 * original author:
 *  Erik Stahlman <erik@vt.edu>
 *
 * hardware multicast code:
 *    Peter Cammaert <pc@denkart.be>
 *
 * contributors:
 *  Daris A Nevil <dnevil@snmc.com>
 *      Nicolas Pitre <nico@fluxnic.net>
 *  Russell King <rmk@arm.linux.org.uk>
 *
 * History:
 *   08/20/00  Arnaldo Melo       fix kfree(skb) in smc_hardware_send_packet
 *   12/15/00  Christian Jullien  fix "Warning: kfree_skb on hard IRQ"
 *   03/16/01  Daris A Nevil      modified smc9194.c for use with LAN91C111
 *   08/22/01  Scott Anderson     merge changes from smc9194 to smc91111
 *   08/21/01  Pramod B Bhardwaj  added support for RevB of LAN91C111
 *   12/20/01  Jeff Sutherland    initial port to Xscale PXA with DMA support
 *   04/07/03  Nicolas Pitre      unified SMC91x driver, killed irq races,
 *                                more bus abstraction, big cleanup, etc.
 *   29/09/03  Russell King       - add driver model support
 *                                - ethtool support
 *                                - convert to use generic MII interface
 *                                - add link up/down notification
 *                                - don't try to handle full negotiation in
 *                                  smc_phy_configure
 *                                - clean up (and fix stack overrun) in PHY
 *                                  MII read/write functions
 *   22/09/04  Nicolas Pitre      big update (see commit log for details)
 */
static const char version[] = "smc91x.c: v1.1, sep 22 2004 by Nicolas Pitre <nico@fluxnic.net>\n";

/* Debugging level */
#ifndef SMC_DEBUG
#define SMC_DEBUG 0
#endif

#include <vmm_modules.h>

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/interrupt.h>
#include <linux/mii.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#include <asm/io.h>
#include <linux/io.h>
#include <linux/jiffies.h>

#include "smc91x.h"

#ifndef SMC_NOWAIT
#define SMC_NOWAIT 0
#endif
static int nowait = SMC_NOWAIT;

/*
 * Transmit timeout, default 5 seconds.
 */
#if 0
static int watchdog = 1000;
#endif

/*
 * The internal workings of the driver.  If you are changing anything
 * here with the SMC stuff, you should have the datasheet and know
 * what you are doing.
 */
#define CARDNAME         "smc91x"

/*
 * Use power-down feature of the chip
 */
#define POWER_DOWN       1

/*
 * Wait time for memory to be free.  This probably shouldn't be
 * tuned that much, as waiting for this means nothing else happens
 * in the system
 */
#define MEMORY_WAIT_TIME 16

/*
 * The maximum number of processing loops allowed for each call to the
 * IRQ handler.
 */
#define MAX_IRQ_LOOPS    8

/*
 * This selects whether TX packets are sent one by one to the SMC91x internal
 * memory and throttled until transmission completes.  This may prevent
 * RX overruns a litle by keeping much of the memory free for RX packets
 * but to the expense of reduced TX throughput and increased IRQ overhead.
 * Note this is not a cure for a too slow data bus or too high IRQ latency.
 */
#define THROTTLE_TX_PKTS 0

/*
 * The MII clock high/low times.  2x this number gives the MII clock period
 * in microseconds. (was 50, but this gives 6.4ms for each MII transaction!)
 */
#define MII_DELAY        1

#if SMC_DEBUG > 0
#define DBG(n, args...)                                                                                                                              \
    do {                                                                                                                                             \
        if (SMC_DEBUG >= (n))                                                                                                                        \
            printk(args);                                                                                                                            \
    } while (0)

#define PRINTK(args...) printk(args)
#else
#define DBG(n, args...)                                                                                                                              \
    do {                                                                                                                                             \
    } while (0)
#define PRINTK(args...) printk(KERN_DEBUG args)
#endif

#if SMC_DEBUG > 3

/**
 * @brief 以十六进制格式打印数据包内容
 *
 * @details 仅在 SMC_DEBUG 大于 3 时参与编译。每行输出 16 字节，按两字节一组
 *          格式化为 %02x%02x，行末换行；不足 16 字节的剩余部分单独输出并换行。
 *          函数只读取缓冲区，不修改其内容。
 *
 * @param[in] buf 待打印的数据缓冲区首地址
 * @param[in] length 数据长度（字节）
 */


static void PRINT_PKT(uint8_t *buf, int length)
{
    int i;
    int remainder;
    int lines;

    lines     = length / 16;
    remainder = length % 16;

    for (i = 0; i < lines; i++) {
        int cur;

        for (cur = 0; cur < 8; cur++) {
            uint8_t a, b;
            a = *buf++;
            b = *buf++;
            printk("%02x%02x ", a, b);
        }

        printk("\n");
    }

    for (i = 0; i < remainder / 2; i++) {
        uint8_t a, b;
        a = *buf++;
        b = *buf++;
        printk("%02x%02x ", a, b);
    }

    printk("\n");
}
#else
#define PRINT_PKT(x...)                                                                                                                              \
    do {                                                                                                                                             \
    } while (0)
#endif

/* this enables an interrupt in the interrupt mask register */
#define SMC_ENABLE_INT(lp, x)                                                                                                                        \
    do {                                                                                                                                             \
        unsigned char mask;                                                                                                                          \
        uint64_t      smc_enable_flags;                                                                                                              \
        spin_lock_irq_save(&lp->lock, smc_enable_flags);                                                                                             \
        mask = SMC_GET_INT_MASK(lp);                                                                                                                 \
        mask |= (x);                                                                                                                                 \
        SMC_SET_INT_MASK(lp, mask);                                                                                                                  \
        spin_unlock_irq_restore(&lp->lock, smc_enable_flags);                                                                                        \
    } while (0)

/* this disables an interrupt from the interrupt mask register */
#define SMC_DISABLE_INT(lp, x)                                                                                                                       \
    do {                                                                                                                                             \
        unsigned char mask;                                                                                                                          \
        uint64_t      smc_disable_flags;                                                                                                             \
        spin_lock_irq_save(&lp->lock, smc_disable_flags);                                                                                            \
        mask = SMC_GET_INT_MASK(lp);                                                                                                                 \
        mask &= ~(x);                                                                                                                                \
        SMC_SET_INT_MASK(lp, mask);                                                                                                                  \
        spin_unlock_irq_restore(&lp->lock, smc_disable_flags);                                                                                       \
    } while (0)

/*
 * Wait while MMU is busy.  This is usually in the order of a few nanosecs
 * if at all, but let's avoid deadlocking the system if the hardware
 * decides to go south.
 */
#define SMC_WAIT_MMU_BUSY(lp)                                                                                                                        \
    do {                                                                                                                                             \
        if (unlikely(SMC_GET_MMU_CMD(lp) & MC_BUSY)) {                                                                                               \
            uint64_t timeout = jiffies + 2;                                                                                                          \
            while (SMC_GET_MMU_CMD(lp) & MC_BUSY) {                                                                                                  \
                if (time_after(jiffies, timeout)) {                                                                                                  \
                    printk("%s: timeout %s line %d\n", dev->name, __FILE__, __LINE__);                                                               \
                    break;                                                                                                                           \
                }                                                                                                                                    \
                cpu_relax();                                                                                                                         \
            }                                                                                                                                        \
        }                                                                                                                                            \
    } while (0)


/**
 * @brief 对 SMC91x 控制器执行软复位并恢复默认配置
 *
 * @details 先在自旋锁保护下关闭全部中断并取出待发送 skb，随后释放该 skb 并
 *          累加发送错误计数。接着在 bank 0 写入 RCR_SOFTRST，重新设置 bank 1
 *          的配置寄存器（保留 NOWAIT 选项并重新使能 EPH 电源），清空 RCR/TCR，
 *          使能链路错误中断和自动释放已发送报文，最后在 bank 2 复位 MMU 并
 *          等待其空闲。
 *
 * @param[in] dev 网络设备，其私有数据保存控制器基地址和当前模式
 */

static void smc_reset(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          ctl, cfg;
    struct sk_buff   *pending_skb;

    DBG(2, "%s: %s\n", dev->name, __func__);

    /* Disable all interrupts, block TX tasklet */
    spin_lock_irq(&lp->lock);
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_INT_MASK(lp, 0);
    pending_skb        = lp->pending_tx_skb;
    lp->pending_tx_skb = NULL;
    spin_unlock_irq(&lp->lock);

    /* free any pending tx skb */
    if (pending_skb) {
        dev_kfree_skb(pending_skb);
        dev->stats.tx_errors++;
        dev->stats.tx_aborted_errors++;
    }

    /*
     * This resets the registers mostly to defaults, but doesn't
     * affect EEPROM.  That seems unnecessary
     */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RCR(lp, RCR_SOFTRST);

    /*
     * Setup the Configuration Register
     * This is necessary because the CONFIG_REG is not affected
     * by a soft reset
     */
    SMC_SELECT_BANK(lp, 1);

    cfg = CONFIG_DEFAULT;

    /*
     * Setup for fast accesses if requested.  If the card/system
     * can't handle it then there will be no recovery except for
     * a hard reset or power cycle
     */
    if (lp->cfg.flags & SMC91X_NOWAIT) {
        cfg |= CONFIG_NO_WAIT;
    }

    /*
     * Release from possible power-down state
     * Configuration register is not affected by Soft Reset
     */
    cfg |= CONFIG_EPH_POWER_EN;

    SMC_SET_CONFIG(lp, cfg);

    /* this should pause enough for the chip to be happy */
    /*
     * elaborate?  What does the chip _need_? --jgarzik
     *
     * This seems to be undocumented, but something the original
     * driver(s) have always done.  Suspect undocumented timing
     * info/determined empirically. --rmk
     */
    udelay(1);

    /* Disable transmit and receive functionality */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RCR(lp, RCR_CLEAR);
    SMC_SET_TCR(lp, TCR_CLEAR);

    SMC_SELECT_BANK(lp, 1);
    ctl = SMC_GET_CTL(lp) | CTL_LE_ENABLE;

    /*
     * Set the control register to automatically release successfully
     * transmitted packets, to make the best use out of our limited
     * memory
     */
    if (!THROTTLE_TX_PKTS) {
        ctl |= CTL_AUTO_RELEASE;
    } else {
        ctl &= ~CTL_AUTO_RELEASE;
    }

    SMC_SET_CTL(lp, ctl);

    /* Reset the MMU */
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_MMU_CMD(lp, MC_RESET);
    SMC_WAIT_MMU_BUSY(lp);
}


/**
 * @brief 使能接收、发送和中断
 *
 * @details 在 bank 0 写入当前 TCR/RCR 模式，在 bank 1 写入 MAC 地址，然后
 *          组装中断掩码：始终包含 EPH、接收溢出和接收中断；芯片版本不低于
 *          91100 时再打开 MDINT。最终把掩码写入 bank 2，并让寄存器组停留在
 *          bank 2，后续访问必须与中断/tasklet 正确互斥。
 *
 * @param[in] dev 网络设备
 */

static void smc_enable(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    int               mask;

    DBG(2, "%s: %s\n", dev->name, __func__);

    /* see the header file for options in TCR/RCR DEFAULT */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_TCR(lp, lp->tcr_cur_mode);
    SMC_SET_RCR(lp, lp->rcr_cur_mode);

    SMC_SELECT_BANK(lp, 1);
    SMC_SET_MAC_ADDR(lp, dev->dev_addr);

    /* now, enable interrupts */
    mask = IM_EPH_INT | IM_RX_OVRN_INT | IM_RCV_INT;

    if (lp->version >= (CHIP_91100 << 4)) {
        mask |= IM_MDINT;
    }

    SMC_SELECT_BANK(lp, 2);
    SMC_SET_INT_MASK(lp, mask);

    /*
     * From this point the register bank must _NOT_ be switched away
     * to something else than bank 2 without proper locking against
     * races with any tasklet or interrupt handlers until smc_shutdown()
     * or smc_reset() is called.
     */
}


/**
 * @brief 关闭中断、停止收发并可选地让芯片进入掉电状态
 *
 * @details 在锁内切到 bank 2、清空中断掩码并摘取 pending_tx_skb，解锁后释放
 *          该 skb；随后清空 RCR/TCR。定义 POWER_DOWN 时再清除配置寄存器中的
 *          CONFIG_EPH_POWER_EN 位，使以太网物理层掉电。
 *
 * @param[in] dev 网络设备
 */

static void smc_shutdown(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    struct sk_buff   *pending_skb;

    DBG(2, "%s: %s\n", CARDNAME, __func__);

    /* no more interrupts for me */
    spin_lock_irq(&lp->lock);
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_INT_MASK(lp, 0);
    pending_skb        = lp->pending_tx_skb;
    lp->pending_tx_skb = NULL;
    spin_unlock_irq(&lp->lock);

    if (pending_skb) {
        dev_kfree_skb(pending_skb);
    }

    /* and tell the card to stay away from that nasty outside world */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RCR(lp, RCR_CLEAR);
    SMC_SET_TCR(lp, TCR_CLEAR);

#ifdef POWER_DOWN
    /* finally, shut the chip down */
    SMC_SELECT_BANK(lp, 1);
    SMC_SET_CONFIG(lp, SMC_GET_CONFIG(lp) & ~CONFIG_EPH_POWER_EN);
#endif
}


/**
 * @brief 从接收 FIFO 取出一帧并交给上层
 *
 * @details 先读取 RXFIFO 状态，空则直接返回；否则按状态字和长度字读取报文头。
 *          对错误帧进行处理：长度不大于 1514+4+6 的超长帧视为 VLAN 帧重新
 *          判定；长度小于 6 的帧标记为过短；随后释放 MMU 中的报文并累计
 *          帧、长度和 CRC 错误。正常帧按需分配 skb、保留 2 字节对齐空间，
 *          对版本 0x90 强制按奇数字节帧处理，计算有效负载长度后一次性拉取
 *          数据并释放报文，最后调用 netif_rx 上交并更新统计。
 *
 * @param[in] dev 网络设备
 */

static inline void smc_rcv(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          packet_number, status, packet_len;

    DBG(3, "%s: %s\n", dev->name, __func__);

    packet_number = SMC_GET_RXFIFO(lp);

    if (unlikely(packet_number & RXFIFO_REMPTY)) {
        PRINTK("%s: smc_rcv with nothing on FIFO.\n", dev->name);
        return;
    }

    /* read from start of packet */
    SMC_SET_PTR(lp, PTR_READ | PTR_RCV | PTR_AUTOINC);

    /* First two words are status and packet length */
    SMC_GET_PKT_HDR(lp, status, packet_len);
    packet_len &= 0x07ff; /* mask off top bits */
    DBG(2, "%s: RX PNR 0x%x STATUS 0x%04x LENGTH 0x%04x (%d)\n", dev->name, packet_number, status, packet_len, packet_len);

back:

    if (unlikely(packet_len < 6 || status & RS_ERRORS)) {
        if (status & RS_TOOLONG && packet_len <= (1514 + 4 + 6)) {
            /* accept VLAN packets */
            status &= ~RS_TOOLONG;
            goto back;
        }

        if (packet_len < 6) {
            /* bloody hardware */
            printk(KERN_ERR "%s: fubar (rxlen %u status %x\n", dev->name, packet_len, status);
            status |= RS_TOOSHORT;
        }

        SMC_WAIT_MMU_BUSY(lp);
        SMC_SET_MMU_CMD(lp, MC_RELEASE);
        dev->stats.rx_errors++;

        if (status & RS_ALGNERR) {
            dev->stats.rx_frame_errors++;
        }

        if (status & (RS_TOOSHORT | RS_TOOLONG)) {
            dev->stats.rx_length_errors++;
        }

        if (status & RS_BADCRC) {
            dev->stats.rx_crc_errors++;
        }
    } else {
        struct sk_buff *skb;
        unsigned char  *data;
        uint32_t        data_len;

        /* set multicast stats */
        if (status & RS_MULTICAST) {
            dev->stats.multicast++;
        }

        /*
         * Actual payload is packet_len - 6 (or 5 if odd byte).
         * We want skb_reserve(2) and the final ctrl word
         * (2 bytes, possibly containing the payload odd byte).
         * Furthermore, we add 2 bytes to allow rounding up to
         * multiple of 4 bytes on 32 bit buses.
         * Hence packet_len - 6 + 2 + 2 + 2.
         */
        skb = dev_alloc_skb(packet_len);

        if (unlikely(skb == NULL)) {
            printk(KERN_NOTICE "%s: Low memory, packet dropped.\n", dev->name);
            SMC_WAIT_MMU_BUSY(lp);
            SMC_SET_MMU_CMD(lp, MC_RELEASE);
            dev->stats.rx_dropped++;
            return;
        }

        /* Align IP header to 32 bits */
        skb_reserve(skb, 2);

        /* BUG: the LAN91C111 rev A never sets this bit. Force it. */
        if (lp->version == 0x90) {
            status |= RS_ODDFRAME;
        }

        /*
         * If odd length: packet_len - 5,
         * otherwise packet_len - 6.
         * With the trailing ctrl byte it's packet_len - 4.
         */
        data_len = packet_len - ((status & RS_ODDFRAME) ? 5 : 6);
        data     = skb_put(skb, data_len);
        SMC_PULL_DATA(lp, data, packet_len - 4);

        SMC_WAIT_MMU_BUSY(lp);
        SMC_SET_MMU_CMD(lp, MC_RELEASE);

        PRINT_PKT(data, packet_len - 4);
#if 0
        skb->protocol = eth_type_trans(skb, dev);
        netif_rx(skb);
#endif
        netif_rx(skb, dev);
        dev->stats.rx_packets++;
        dev->stats.rx_bytes += data_len;
    }
}

#ifdef CONFIG_SMP
/*
 * On SMP we have the following problem:
 *
 *  A = smc_hardware_send_pkt()
 *  B = smc_hard_start_xmit()
 *  C = smc_interrupt()
 *
 * A and B can never be executed simultaneously.  However, at least on UP,
 * it is possible (and even desirable) for C to interrupt execution of
 * A or B in order to have better RX reliability and avoid overruns.
 * C, just like A and B, must have exclusive access to the chip and
 * each of them must lock against any other concurrent access.
 * Unfortunately this is not possible to have C suspend execution of A or
 * B taking place on another CPU. On UP this is no an issue since A and B
 * are run from softirq context and C from hard IRQ context, and there is
 * no other CPU where concurrent access can happen.
 * If ever there is a way to force at least B and C to always be executed
 * on the same CPU then we could use read/write locks to protect against
 * any other concurrent access and C would always interrupt B. But life
 * isn't that easy in a SMP world...
 */
#define smc_special_trylock(lock, flags)                                                                                                             \
    ({                                                                                                                                               \
        int __ret;                                                                                                                                   \
        local_irq_save(flags);                                                                                                                       \
        __ret = spin_trylock(lock);                                                                                                                  \
        if (!__ret)                                                                                                                                  \
            local_irq_restore(flags);                                                                                                                \
        __ret;                                                                                                                                       \
    })
#define smc_special_lock(lock, flags)   spin_lock_irq_save(lock, flags)
#define smc_special_unlock(lock, flags) spin_unlock_irq_restore(lock, flags)
#else
#define smc_special_trylock(lock, flags)                                                                                                             \
    ({                                                                                                                                               \
        (void)(flags);                                                                                                                               \
        1;                                                                                                                                           \
    })
#define smc_special_lock(lock, flags)                                                                                                                \
    do {                                                                                                                                             \
        (void)(flags);                                                                                                                               \
    } while (0)
#define smc_special_unlock(lock, flags)                                                                                                              \
    do {                                                                                                                                             \
        (void)(flags);                                                                                                                               \
    } while (0)
#endif


/**
 * @brief 把待发送 skb 真正写入控制器内存并入队发送
 *
 * @details 参数 data 直接保存 net_device 指针。函数尝试获取特殊锁，失败时
 *          停止发送队列并重新调度 tx_task 后返回；没有待发送 skb 时解锁返回。
 *          随后申请发送内存，失败则累计发送和 FIFO 错误并跳到收尾；成功时
 *          写入报文头（长度加 6）、按 16 位对齐推送数据、把可能的奇数字节
 *          放入控制字，再发出 MC_ENQUEUE。结束后更新发送统计、打开发送完成
 *          中断，并按 THROTTLE_TX_PKTS 配置决定是否唤醒队列，最后释放 skb。
 *
 * @param[in] data 以整数形式传入的 net_device 指针
 */

static void smc_hardware_send_pkt(uint64_t data)
{
    struct net_device *dev    = (struct net_device *)data;
    struct smc_local  *lp     = netdev_private(dev);
    void __iomem      *ioaddr = lp->base;
    struct sk_buff    *skb;
    uint32_t           packet_no, len;
    unsigned char     *buf;
    uint64_t           flags;

    DBG(3, "%s: %s\n", dev->name, __func__);

    if (!smc_special_trylock(&lp->lock, flags)) {
        netif_stop_queue(dev);
        tasklet_schedule(&lp->tx_task);
        return;
    }

    skb = lp->pending_tx_skb;

    if (unlikely(!skb)) {
        smc_special_unlock(&lp->lock, flags);
        return;
    }

    lp->pending_tx_skb = NULL;

    packet_no          = SMC_GET_AR(lp);

    if (unlikely(packet_no & AR_FAILED)) {
        printk("%s: Memory allocation failed.\n", dev->name);
        dev->stats.tx_errors++;
        dev->stats.tx_fifo_errors++;
        smc_special_unlock(&lp->lock, flags);
        goto done;
    }

    /* point to the beginning of the packet */
    SMC_SET_PN(lp, packet_no);
    SMC_SET_PTR(lp, PTR_AUTOINC);

    buf = (unsigned char *)skb_data(skb);
    len = skb_len(skb);
    DBG(2, "%s: TX PNR 0x%x LENGTH 0x%04x (%d) BUF 0x%p\n", dev->name, packet_no, len, len, buf);
    PRINT_PKT(buf, len);

    /*
     * Send the packet length (+6 for status words, length, and ctl.
     * The card will pad to 64 bytes with zeroes if packet is too small.
     */
    SMC_PUT_PKT_HDR(lp, 0, len + 6);

    /* send the actual data */
    SMC_PUSH_DATA(lp, buf, len & ~1);

    /* Send final ctl word with the last byte if there is one */
    SMC_outw(((len & 1) ? (0x2000 | buf[len - 1]) : 0), ioaddr, DATA_REG(lp));

    /*
     * If THROTTLE_TX_PKTS is set, we stop the queue here. This will
     * have the effect of having at most one packet queued for TX
     * in the chip's memory at all time.
     *
     * If THROTTLE_TX_PKTS is not set then the queue is stopped only
     * when memory allocation (MC_ALLOC) does not succeed right away.
     */
    if (THROTTLE_TX_PKTS) {
        netif_stop_queue(dev);
    }

    /* queue the packet for TX */
    SMC_SET_MMU_CMD(lp, MC_ENQUEUE);
    smc_special_unlock(&lp->lock, flags);

#if 0
    dev->trans_start = jiffies;
#endif
    dev->stats.tx_packets++;
    dev->stats.tx_bytes += len;

    SMC_ENABLE_INT(lp, IM_TX_INT | IM_TX_EMPTY_INT);

done:

    if (!THROTTLE_TX_PKTS) {
        netif_wake_queue(dev);
    }

    dev_kfree_skb(skb);
}


/**
 * @brief 网络设备发送入口
 *
 * @details 按 256 字节页计算报文占用的页数，超过 7 页的报文直接丢弃并返回
 *          NETDEV_TX_OK。否则在特殊锁内请求 MMU 分配内存，并在有限次数内
 *          轮询分配完成中断。若内存暂不可用，则保存 skb、停止队列并打开
 *          ALLOC 中断等待后续发送；若分配成功则立即调用 smc_hardware_send_pkt
 *          发送。函数始终返回 NETDEV_TX_OK。
 *
 * @param[in] skb 待发送的套接字缓冲区，所有权移交驱动
 * @param[in] dev 网络设备
 *
 * @return NETDEV_TX_OK，表示驱动已接管该 skb
 */

static int smc_hard_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          numPages, poll_count, status;
    uint64_t          flags;

    DBG(3, "%s: %s\n", dev->name, __func__);

    BUG_ON(lp->pending_tx_skb != NULL);

    /*
     * The MMU wants the number of pages to be the number of 256 bytes
     * 'pages', minus 1 (since a packet can't ever have 0 pages :))
     *
     * The 91C111 ignores the size bits, but earlier models don't.
     *
     * Pkt size for allocating is data length +6 (for additional status
     * words, length and ctl)
     *
     * If odd size then last byte is included in ctl word.
     */
    numPages = ((skb_len(skb) & ~1) + (6 - 1)) >> 8;

    if (unlikely(numPages > 7)) {
        printk("%s: Far too big packet error.\n", dev->name);
        dev->stats.tx_errors++;
        dev->stats.tx_dropped++;
        dev_kfree_skb(skb);
        return NETDEV_TX_OK;
    }

    smc_special_lock(&lp->lock, flags);

    /* now, try to allocate the memory */
    SMC_SET_MMU_CMD(lp, MC_ALLOC | numPages);

    /*
     * Poll the chip for a short amount of time in case the
     * allocation succeeds quickly.
     */
    poll_count = MEMORY_WAIT_TIME;

    do {
        status = SMC_GET_INT(lp);

        if (status & IM_ALLOC_INT) {
            SMC_ACK_INT(lp, IM_ALLOC_INT);
            break;
        }
    } while (--poll_count);

    smc_special_unlock(&lp->lock, flags);

    lp->pending_tx_skb = skb;

    if (!poll_count) {
        /* oh well, wait until the chip finds memory later */
        netif_stop_queue(dev);
        DBG(2, "%s: TX memory allocation deferred.\n", dev->name);
        SMC_ENABLE_INT(lp, IM_ALLOC_INT);
    } else {
        /*
         * Allocation succeeded: push packet to the chip's own memory
         * immediately.
         */
        smc_hardware_send_pkt((uint64_t)dev);
    }

    return NETDEV_TX_OK;
}


/**
 * @brief 处理发送完成或发送错误中断
 *
 * @details 读取 TX FIFO，若为空则打印调试信息并返回。否则保存当前报文号，
 *          切换到待处理报文并读取其状态字，按状态累计发送错误、载波错误和
 *          窗口错误（迟到冲突或 16 次冲突），窗口错误达到 64 的倍数时限速
 *          打印告警。随后等待 MMU 空闲并释放报文，恢复原报文号，最后在
 *          bank 0 重新写入 TCR 以恢复发送。
 *
 * @param[in] dev 网络设备
 */

static void smc_tx(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          saved_packet, packet_no, tx_status, pkt_len;

    DBG(3, "%s: %s\n", dev->name, __func__);

    /* If the TX FIFO is empty then nothing to do */
    packet_no = SMC_GET_TXFIFO(lp);

    if (unlikely(packet_no & TXFIFO_TEMPTY)) {
        PRINTK("%s: smc_tx with nothing on FIFO.\n", dev->name);
        return;
    }

    /* select packet to read from */
    saved_packet = SMC_GET_PN(lp);
    SMC_SET_PN(lp, packet_no);

    /* read the first word (status word) from this packet */
    SMC_SET_PTR(lp, PTR_AUTOINC | PTR_READ);
    SMC_GET_PKT_HDR(lp, tx_status, pkt_len);
    (void)pkt_len; /* suppress compile warning */
    DBG(2, "%s: TX STATUS 0x%04x PNR 0x%02x\n", dev->name, tx_status, packet_no);

    if (!(tx_status & ES_TX_SUC)) {
        dev->stats.tx_errors++;
    }

    if (tx_status & ES_LOSTCARR) {
        dev->stats.tx_carrier_errors++;
    }

    if (tx_status & (ES_LATCOL | ES_16COL)) {
        PRINTK("%s: %s occurred on last xmit\n", dev->name, (tx_status & ES_LATCOL) ? "late collision" : "too many collisions");
        dev->stats.tx_window_errors++;

        if (!(dev->stats.tx_window_errors & 63) && net_ratelimit()) {
            printk(
                KERN_INFO "%s: unexpectedly large number of "
                          "bad collisions. Please check duplex "
                          "setting.\n",
                dev->name);
        }
    }

    /* kill the packet */
    SMC_WAIT_MMU_BUSY(lp);
    SMC_SET_MMU_CMD(lp, MC_FREEPKT);

    /* Don't restore Packet Number Reg until busy bit is cleared */
    SMC_WAIT_MMU_BUSY(lp);
    SMC_SET_PN(lp, saved_packet);

    /* re-enable transmit */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_TCR(lp, lp->tcr_cur_mode);
    SMC_SELECT_BANK(lp, 2);
}


/**
 * @brief 通过 MII 管理接口按位输出数据
 *
 * @details 读取 MII 寄存器并清除 MCLK、MDOE、MDO，先置位 MDOE 使能输出。
 *          从最高有效位开始逐位设置或清除 MDO，每次写入后延时 MII_DELAY，
 *          再拉高 MCLK 并延时，形成软件模拟的 MII 时钟。
 *
 * @param[in] dev 网络设备
 * @param[in] val 待输出的数据，低 bits 位有效
 * @param[in] bits 输出位数
 */


static void smc_mii_out(struct net_device *dev, uint32_t val, int bits)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          mii_reg, mask;

    mii_reg = SMC_GET_MII(lp) & ~(MII_MCLK | MII_MDOE | MII_MDO);
    mii_reg |= MII_MDOE;

    for (mask = 1 << (bits - 1); mask; mask >>= 1) {
        if (val & mask) {
            mii_reg |= MII_MDO;
        } else {
            mii_reg &= ~MII_MDO;
        }

        SMC_SET_MII(lp, mii_reg);
        udelay(MII_DELAY);
        SMC_SET_MII(lp, mii_reg | MII_MCLK);
        udelay(MII_DELAY);
    }
}


/**
 * @brief 通过 MII 管理接口按位读取数据
 *
 * @details 先关闭 MCLK、MDOE 和 MDO 使 MDI 处于输入状态，然后从最高位开始
 *          逐位采样 MII_MDI，并在每位之后产生一次 MCLK 脉冲（包含前后延时）。
 *
 * @param[in] dev 网络设备
 * @param[in] bits 读取位数
 *
 * @return 读取到的数据，按位左对齐到 bits 位宽
 */


static uint32_t smc_mii_in(struct net_device *dev, int bits)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          mii_reg, mask, val;

    mii_reg = SMC_GET_MII(lp) & ~(MII_MCLK | MII_MDOE | MII_MDO);
    SMC_SET_MII(lp, mii_reg);

    for (mask = 1 << (bits - 1), val = 0; mask; mask >>= 1) {
        if (SMC_GET_MII(lp) & MII_MDI) {
            val |= mask;
        }

        SMC_SET_MII(lp, mii_reg);
        udelay(MII_DELAY);
        SMC_SET_MII(lp, mii_reg | MII_MCLK);
        udelay(MII_DELAY);
    }

    return val;
}


/**
 * @brief 读取 PHY 寄存器
 *
 * @details 切换到 bank 3，先输出 32 个 1 作为空闲前导，再输出 14 位的读命令
 *          （起始码、读操作码、PHY 地址和寄存器号），随后读取 18 位（2 位
 *          转向加 16 位数据）。完成后把 MII 引脚恢复到空闲状态并切回 bank 2。
 *
 * @param[in] dev 网络设备
 * @param[in] phyaddr PHY 地址（0 到 31）
 * @param[in] phyreg PHY 寄存器号
 *
 * @return 读到的 16 位寄存器值
 */

static int smc_phy_read(struct net_device *dev, int phyaddr, int phyreg)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          phydata;

    SMC_SELECT_BANK(lp, 3);

    /* Idle - 32 ones */
    smc_mii_out(dev, 0xffffffff, 32);

    /* Start code (01) + read (10) + phyaddr + phyreg */
    smc_mii_out(dev, 6 << 10 | phyaddr << 5 | phyreg, 14);

    /* Turnaround (2bits) + phydata */
    phydata = smc_mii_in(dev, 18);

    /* Return to idle state */
    SMC_SET_MII(lp, SMC_GET_MII(lp) & ~(MII_MCLK | MII_MDOE | MII_MDO));

    DBG(3, "%s: phyaddr=0x%x, phyreg=0x%x, phydata=0x%x\n", __func__, phyaddr, phyreg, phydata);

    SMC_SELECT_BANK(lp, 2);
    return phydata;
}


/**
 * @brief 写入 PHY 寄存器
 *
 * @details 切换到 bank 3，先输出 32 个 1 的空闲前导，再输出 32 位写帧：
 *          起始码、写操作码、PHY 地址、寄存器号、2 位转向和 16 位数据。
 *          完成后恢复 MII 引脚并切回 bank 2。
 *
 * @param[in] dev 网络设备
 * @param[in] phyaddr PHY 地址（0 到 31）
 * @param[in] phyreg PHY 寄存器号
 * @param[in] phydata 待写入的 16 位数据
 */

static void smc_phy_write(struct net_device *dev, int phyaddr, int phyreg, int phydata)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;

    SMC_SELECT_BANK(lp, 3);

    /* Idle - 32 ones */
    smc_mii_out(dev, 0xffffffff, 32);

    /* Start code (01) + write (01) + phyaddr + phyreg + turnaround + phydata */
    smc_mii_out(dev, 5 << 28 | phyaddr << 23 | phyreg << 18 | 2 << 16 | phydata, 32);

    /* Return to idle state */
    SMC_SET_MII(lp, SMC_GET_MII(lp) & ~(MII_MCLK | MII_MDOE | MII_MDO));

    DBG(3, "%s: phyaddr=0x%x, phyreg=0x%x, phydata=0x%x\n", __func__, phyaddr, phyreg, phydata);

    SMC_SELECT_BANK(lp, 2);
}


/**
 * @brief 扫描并记录板上 PHY 的地址和型号
 *
 * @details 先将 phy_type 清 0，然后按 1 到 31、最后 0 的顺序遍历 32 个地址，
 *          读取 PHYSID1 和 PHYSID2。两者都不是 0x0000、0xffff 或 0x8000 时
 *          认为找到有效 PHY，保存地址和拼接后的型号并停止扫描。
 *
 * @param[in] dev 网络设备
 */

static void smc_phy_detect(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    int               phyaddr;

    DBG(2, "%s: %s\n", dev->name, __func__);

    lp->phy_type = 0;

    /*
     * Scan all 32 PHY addresses if necessary, starting at
     * PHY#1 to PHY#31, and then PHY#0 last.
     */
    for (phyaddr = 1; phyaddr < 33; ++phyaddr) {
        uint32_t id1, id2;

        /* Read the PHY identifiers */
        id1 = smc_phy_read(dev, phyaddr & 31, MII_PHYSID1);
        id2 = smc_phy_read(dev, phyaddr & 31, MII_PHYSID2);

        DBG(3, "%s: phy_id1=0x%x, phy_id2=0x%x\n", dev->name, id1, id2);

        /* Make sure it is a valid identifier */
        if (id1 != 0x0000 && id1 != 0xffff && id1 != 0x8000 && id2 != 0x0000 && id2 != 0xffff && id2 != 0x8000) {
            /* Save the PHY's address */
            lp->mii.phy_id = phyaddr & 31;
            lp->phy_type   = id1 << 16 | id2;
            break;
        }
    }
}


/**
 * @brief 按用户指定的速率和双工方式固定配置 PHY
 *
 * @details 先置位 PHY 配置寄存器的链路禁用位，再根据 ctl_rfduplx 和
 *          ctl_rspeed 组装 BMCR（全双工位与 100M 位），关闭自协商并写入。
 *          最后重新写入 RPC 当前模式使接收参数生效。
 *
 * @param[in] dev 网络设备
 *
 * @return 恒返回 1，调用方据此直接结束 PHY 配置流程
 */

static int smc_phy_fixed(struct net_device *dev)
{
    struct smc_local *lp      = netdev_private(dev);
    void __iomem     *ioaddr  = lp->base;
    int               phyaddr = lp->mii.phy_id;
    int               bmcr, cfg1;

    DBG(3, "%s: %s\n", dev->name, __func__);

    /* Enter Link Disable state */
    cfg1 = smc_phy_read(dev, phyaddr, PHY_CFG1_REG);
    cfg1 |= PHY_CFG1_LNKDIS;
    smc_phy_write(dev, phyaddr, PHY_CFG1_REG, cfg1);

    /*
     * Set our fixed capabilities
     * Disable auto-negotiation
     */
    bmcr = 0;

    if (lp->ctl_rfduplx) {
        bmcr |= BMCR_FULLDPLX;
    }

    if (lp->ctl_rspeed == 100) {
        bmcr |= BMCR_SPEED100;
    }

    /* Write our capabilities to the phy control register */
    smc_phy_write(dev, phyaddr, MII_BMCR, bmcr);

    /* Re-Configure the Receive/Phy Control register */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RPC(lp, lp->rpc_cur_mode);
    SMC_SELECT_BANK(lp, 2);

    return 1;
}


/**
 * @brief 复位指定 PHY 并等待复位完成
 *
 * @details 向 BMCR 写入 BMCR_RESET，然后最多等待两次、每次 50 毫秒后回读
 *          BMCR；等待期间会临时释放 lp->lock，以便其他上下文运行。复位位
 *          清除即提前结束。
 *
 * @param[in] dev 网络设备
 * @param[in] phy PHY 地址
 *
 * @return 最后一次读到的 BMCR_RESET 位，0 表示复位完成，非 0 表示超时
 *
 * @note 调用本函数时必须持有 lp->lock，函数内部会临时解锁并重新加锁。
 */

static int smc_phy_reset(struct net_device *dev, int phy)
{
    struct smc_local *lp = netdev_private(dev);
    uint32_t          bmcr;
    int               timeout;

    smc_phy_write(dev, phy, MII_BMCR, BMCR_RESET);

    for (timeout = 2; timeout; timeout--) {
        spin_unlock_irq(&lp->lock);
        msleep(50);
        spin_lock_irq(&lp->lock);

        bmcr = smc_phy_read(dev, phy, MII_BMCR);

        if (!(bmcr & BMCR_RESET)) {
            break;
        }
    }

    return bmcr & BMCR_RESET;
}


/**
 * @brief 让 PHY 进入低功耗状态
 *
 * @details 未检测到 PHY 时直接返回；否则先同步取消可能待执行的
 *          phy_configure 工作，再读取 BMCR 并置位 BMCR_PDOWN 写回。
 *
 * @param[in] dev 网络设备
 */

static void smc_phy_powerdown(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    uint32_t          bmcr;
    int               phy = lp->mii.phy_id;

    if (lp->phy_type == 0) {
        return;
    }

    /* We need to ensure that no calls to smc_phy_configure are
       pending.
    */
    cancel_work_sync(&lp->phy_configure);

    bmcr = smc_phy_read(dev, phy, MII_BMCR);
    smc_phy_write(dev, phy, MII_BMCR, bmcr | BMCR_PDOWN);
}


/**
 * @brief 检查 MII 链路状态并按双工方式更新 TCR
 *
 * @details 调用 mii_check_media 获取当前介质状态；若双工状态发生变化，则按
 *          mii.full_duplex 设置或清除 TCR_SWFDUP，并在 bank 0 写回 TCR。
 *
 * @param[in] dev 网络设备
 * @param[in] init 非 0 表示初始化阶段，强制刷新介质状态
 */

static void smc_phy_check_media(struct net_device *dev, int init)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;

    if (mii_check_media(&lp->mii, netif_msg_link(lp), init)) {
        /* duplex state has changed */
        if (lp->mii.full_duplex) {
            lp->tcr_cur_mode |= TCR_SWFDUP;
        } else {
            lp->tcr_cur_mode &= ~TCR_SWFDUP;
        }

        SMC_SELECT_BANK(lp, 0);
        SMC_SET_TCR(lp, lp->tcr_cur_mode);
    }
}


/**
 * @brief 通过 MII 管理接口配置 PHY 的自协商参数
 *
 * @details 从 work 反查 smc_local 和 net_device 后加锁。若未检测到 PHY 则
 *          直接退出；否则复位 PHY、屏蔽 PHY 第 18 寄存器中的一组中断、写入
 *          RPC。用户强制介质时调用 smc_phy_fixed；PHY 不支持自协商时同样
 *          退化为固定配置。否则读取 BMSR 能力，组装并写入 MII_ADVERTISE，
 *          根据 ctl_rspeed 和 ctl_rfduplx 屏蔽不允许的速率/双工能力，保存
 *          到 mii.advertising，回读一次后重启自协商，并检查介质状态。
 *          退出前统一切回 bank 2 并解锁。
 *
 * @param[in] work 内嵌于 smc_local 的 phy_configure 工作项
 */

static void smc_phy_configure(struct work_struct *work)
{
    struct smc_local  *lp      = container_of(work, struct smc_local, phy_configure);
    struct net_device *dev     = lp->dev;
    void __iomem      *ioaddr  = lp->base;
    int                phyaddr = lp->mii.phy_id;
    int                my_phy_caps; /* My PHY capabilities */
    int                my_ad_caps;  /* My Advertised capabilities */
    int                status;

    DBG(3, "%s:smc_program_phy()\n", dev->name);

    spin_lock_irq(&lp->lock);

    /*
     * We should not be called if phy_type is zero.
     */
    if (lp->phy_type == 0) {
        goto smc_phy_configure_exit;
    }

    if (smc_phy_reset(dev, phyaddr)) {
        printk("%s: PHY reset timed out\n", dev->name);
        goto smc_phy_configure_exit;
    }

    /*
     * Enable PHY Interrupts (for register 18)
     * Interrupts listed here are disabled
     */
    smc_phy_write(
        dev, phyaddr, PHY_MASK_REG,
        PHY_INT_LOSSSYNC | PHY_INT_CWRD | PHY_INT_SSD | PHY_INT_ESD | PHY_INT_RPOL | PHY_INT_JAB | PHY_INT_SPDDET | PHY_INT_DPLXDET);

    /* Configure the Receive/Phy Control register */
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RPC(lp, lp->rpc_cur_mode);

    /* If the user requested no auto neg, then go set his request */
    if (lp->mii.force_media) {
        smc_phy_fixed(dev);
        goto smc_phy_configure_exit;
    }

    /* Copy our capabilities from MII_BMSR to MII_ADVERTISE */
    my_phy_caps = smc_phy_read(dev, phyaddr, MII_BMSR);

    if (!(my_phy_caps & BMSR_ANEGCAPABLE)) {
        printk(KERN_INFO "Auto negotiation NOT supported\n");
        smc_phy_fixed(dev);
        goto smc_phy_configure_exit;
    }

    my_ad_caps = ADVERTISE_CSMA; /* I am CSMA capable */

    if (my_phy_caps & BMSR_100BASE4) {
        my_ad_caps |= ADVERTISE_100BASE4;
    }

    if (my_phy_caps & BMSR_100FULL) {
        my_ad_caps |= ADVERTISE_100FULL;
    }

    if (my_phy_caps & BMSR_100HALF) {
        my_ad_caps |= ADVERTISE_100HALF;
    }

    if (my_phy_caps & BMSR_10FULL) {
        my_ad_caps |= ADVERTISE_10FULL;
    }

    if (my_phy_caps & BMSR_10HALF) {
        my_ad_caps |= ADVERTISE_10HALF;
    }

    /* Disable capabilities not selected by our user */
    if (lp->ctl_rspeed != 100) {
        my_ad_caps &= ~(ADVERTISE_100BASE4 | ADVERTISE_100FULL | ADVERTISE_100HALF);
    }

    if (!lp->ctl_rfduplx) {
        my_ad_caps &= ~(ADVERTISE_100FULL | ADVERTISE_10FULL);
    }

    /* Update our Auto-Neg Advertisement Register */
    smc_phy_write(dev, phyaddr, MII_ADVERTISE, my_ad_caps);
    lp->mii.advertising = my_ad_caps;

    /*
     * Read the register back.  Without this, it appears that when
     * auto-negotiation is restarted, sometimes it isn't ready and
     * the link does not come up.
     */
    status              = smc_phy_read(dev, phyaddr, MII_ADVERTISE);
    (void)status; /* suppress compile warning */

    DBG(2, "%s: phy caps=%x\n", dev->name, my_phy_caps);
    DBG(2, "%s: phy advertised caps=%x\n", dev->name, my_ad_caps);

    /* Restart auto-negotiation process in order to advertise my caps */
    smc_phy_write(dev, phyaddr, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);

    smc_phy_check_media(dev, 1);

smc_phy_configure_exit:
    SMC_SELECT_BANK(lp, 2);
    spin_unlock_irq(&lp->lock);
}


/**
 * @brief 处理 PHY 第 18 寄存器产生的中断
 *
 * @details 未检测到 PHY 时返回；否则循环检查介质状态并读取 PHY_INT_REG，
 *          直到其中的 PHY_INT_INT 位为 0 才退出。函数假定调用方已持有
 *          驱动私有锁。
 *
 * @param[in] dev 网络设备
 */

static void smc_phy_interrupt(struct net_device *dev)
{
    struct smc_local *lp      = netdev_private(dev);
    int               phyaddr = lp->mii.phy_id;
    int               phy18;

    DBG(2, "%s: %s\n", dev->name, __func__);

    if (lp->phy_type == 0) {
        return;
    }

    for (;;) {
        smc_phy_check_media(dev, 0);

        /* Read PHY Register 18, Status Output */
        phy18 = smc_phy_read(dev, phyaddr, PHY_INT_REG);

        if ((phy18 & PHY_INT_INT) == 0) {
            break;
        }
    }
}


/**
 * @brief 检查 10Base-T 链路载波状态
 *
 * @details 读取 EPH_STATUS 的 ES_LINK_OK 位得到新载波状态，与 netif_carrier_ok
 *          记录的状态比较。初始化或状态变化时调用 netif_carrier_on/off，
 *          并按消息级别打印链路通断信息。
 *
 * @param[in] dev 网络设备
 * @param[in] init 非 0 表示初始化，强制更新一次载波状态
 */


static void smc_10bt_check_media(struct net_device *dev, int init)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          old_carrier, new_carrier;

    old_carrier = netif_carrier_ok(dev) ? 1 : 0;

    SMC_SELECT_BANK(lp, 0);
    new_carrier = (SMC_GET_EPH_STATUS(lp) & ES_LINK_OK) ? 1 : 0;
    SMC_SELECT_BANK(lp, 2);

    if (init || (old_carrier != new_carrier)) {
        if (!new_carrier) {
            netif_carrier_off(dev);
        } else {
            netif_carrier_on(dev);
        }

        if (netif_msg_link(lp)) {
            printk(KERN_INFO "%s: link %s\n", dev->name, new_carrier ? "up" : "down");
        }
    }
}


/**
 * @brief 处理以太网物理层中断
 *
 * @details 先检查 10Base-T 链路状态，然后在 bank 1 读取 CTL，先清除再恢复
 *          CTL_LE_ENABLE 位，形成一次脉冲以清除链路错误状态，最后返回 bank 2。
 *
 * @param[in] dev 网络设备
 */


static void smc_eph_interrupt(struct net_device *dev)
{
    struct smc_local *lp     = netdev_private(dev);
    void __iomem     *ioaddr = lp->base;
    uint32_t          ctl;

    smc_10bt_check_media(dev, 0);

    SMC_SELECT_BANK(lp, 1);
    ctl = SMC_GET_CTL(lp);
    SMC_SET_CTL(lp, ctl & ~CTL_LE_ENABLE);
    SMC_SET_CTL(lp, ctl);
    SMC_SELECT_BANK(lp, 2);
}


/**
 * @brief SMC91x 主中断处理程序
 *
 * @details 加锁后保存 PTR 和中断掩码并关闭中断，最多循环 MAX_IRQ_LOOPS 次：
 *          读取中断状态并与掩码相与，依次处理发送完成、接收、内存分配完成、
 *          发送队列空、接收溢出、EPH、PHY 和 ERCV 事件。内存分配中断会调度
 *          高优先级 tasklet，发送队列空中断会累计冲突计数。循环结束后恢复
 *          PTR 和掩码并解锁；非轮询模式下若一次都没有处理则打印伪中断信息。
 *          无论是否处理事件都返回 IRQ_HANDLED。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev_id 注册中断时传入的网络设备指针
 *
 * @return 恒为 IRQ_HANDLED
 */

static vmm_irq_return_t smc_interrupt(int irq_no, void *dev_id)
{
    struct net_device *dev    = dev_id;
    struct smc_local  *lp     = netdev_private(dev);
    void __iomem      *ioaddr = lp->base;
    int                status, mask, timeout, card_stats;
    int                saved_pointer;

    DBG(3, "%s: %s\n", dev->name, __func__);

    spin_lock(&lp->lock);

    /* A preamble may be used when there is a potential race
     * between the interruptible transmit functions and this
     * ISR. */
    SMC_INTERRUPT_PREAMBLE;

    saved_pointer = SMC_GET_PTR(lp);
    mask          = SMC_GET_INT_MASK(lp);
    SMC_SET_INT_MASK(lp, 0);

    /* set a timeout value, so I don't stay here forever */
    timeout = MAX_IRQ_LOOPS;

    do {
        status = SMC_GET_INT(lp);

        DBG(2, "%s: INT 0x%02x MASK 0x%02x MEM 0x%04x FIFO 0x%04x\n", dev->name, status, mask, ({
                int meminfo;
                SMC_SELECT_BANK(lp, 0);
                meminfo = SMC_GET_MIR(lp);
                SMC_SELECT_BANK(lp, 2);
                meminfo;
            }),
            SMC_GET_FIFO(lp));

        status &= mask;

        if (!status) {
            break;
        }

        if (status & IM_TX_INT) {
            /* do this before RX as it will free memory quickly */
            DBG(3, "%s: TX int\n", dev->name);
            smc_tx(dev);
            SMC_ACK_INT(lp, IM_TX_INT);

            if (THROTTLE_TX_PKTS) {
                netif_wake_queue(dev);
            }
        } else if (status & IM_RCV_INT) {
            DBG(3, "%s: RX irq\n", dev->name);
            smc_rcv(dev);
        } else if (status & IM_ALLOC_INT) {
            DBG(3, "%s: Allocation irq\n", dev->name);
            tasklet_hi_schedule(&lp->tx_task);
            mask &= ~IM_ALLOC_INT;
        } else if (status & IM_TX_EMPTY_INT) {
            DBG(3, "%s: TX empty\n", dev->name);
            mask &= ~IM_TX_EMPTY_INT;

            /* update stats */
            SMC_SELECT_BANK(lp, 0);
            card_stats = SMC_GET_COUNTER(lp);
            SMC_SELECT_BANK(lp, 2);

            /* single collisions */
            dev->stats.collisions += card_stats & 0xF;
            card_stats >>= 4;

            /* multiple collisions */
            dev->stats.collisions += card_stats & 0xF;
        } else if (status & IM_RX_OVRN_INT) {
            DBG(1, "%s: RX overrun (EPH_ST 0x%04x)\n", dev->name, ({
                    int eph_st;
                    SMC_SELECT_BANK(lp, 0);
                    eph_st = SMC_GET_EPH_STATUS(lp);
                    SMC_SELECT_BANK(lp, 2);
                    eph_st;
                }));
            SMC_ACK_INT(lp, IM_RX_OVRN_INT);
            dev->stats.rx_errors++;
            dev->stats.rx_fifo_errors++;
        } else if (status & IM_EPH_INT) {
            smc_eph_interrupt(dev);
        } else if (status & IM_MDINT) {
            SMC_ACK_INT(lp, IM_MDINT);
            smc_phy_interrupt(dev);
        } else if (status & IM_ERCV_INT) {
            SMC_ACK_INT(lp, IM_ERCV_INT);
            PRINTK("%s: UNSUPPORTED: ERCV INTERRUPT \n", dev->name);
        }
    } while (--timeout);

    /* restore register states */
    SMC_SET_PTR(lp, saved_pointer);
    SMC_SET_INT_MASK(lp, mask);
    spin_unlock(&lp->lock);

#ifndef CONFIG_NET_POLL_CONTROLLER

    if (timeout == MAX_IRQ_LOOPS) {
        PRINTK("%s: spurious interrupt (mask = 0x%02x)\n", dev->name, mask);
    }

#endif
    DBG(3, "%s: Interrupt done (%d loops)\n", dev->name, MAX_IRQ_LOOPS - timeout);

    /*
     * We return IRQ_HANDLED unconditionally here even if there was
     * nothing to do.  There is a possibility that a packet might
     * get enqueued into the chip right after TX_EMPTY_INT is raised
     * but just before the CPU acknowledges the IRQ.
     * Better take an unneeded IRQ in some occasions than complexifying
     * the code for all cases.
     */
    return IRQ_HANDLED;
}

#ifdef CONFIG_NET_POLL_CONTROLLER

/**
 * @brief 在中断关闭场景下轮询网卡
 *
 * @details 仅在定义 CONFIG_NET_POLL_CONTROLLER 时编译。函数禁用设备 IRQ，
 *          以 dev->irq 和 dev 直接调用 smc_interrupt，随后重新使能 IRQ，
 *          供 netconsole 等诊断路径使用。
 *
 * @param[in] dev 网络设备
 */

static void smc_poll_controller(struct net_device *dev)
{
    disable_irq(dev->irq);
    smc_interrupt(dev->irq, dev);
    enable_irq(dev->irq);
}
#endif

#if 0

/**
 * @brief 发送超时恢复处理
 *
 * @details 本函数位于 \#if 0 代码块中，当前未启用。它读取中断、掩码、FIFO、
 *          EPH 状态和内存信息并打印，然后复位并重新使能控制器，必要时调度
 *          PHY 重配置，最后唤醒发送队列。
 *
 * @param[in] dev 网络设备
 */

static void smc_timeout(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    void __iomem *ioaddr = lp->base;
    int status, mask, eph_st, meminfo, fifo;

    DBG(2, "%s: %s\n", dev->name, __func__);

    spin_lock_irq(&lp->lock);
    status = SMC_GET_INT(lp);
    mask = SMC_GET_INT_MASK(lp);
    fifo = SMC_GET_FIFO(lp);
    SMC_SELECT_BANK(lp, 0);
    eph_st = SMC_GET_EPH_STATUS(lp);
    meminfo = SMC_GET_MIR(lp);
    SMC_SELECT_BANK(lp, 2);
    spin_unlock_irq(&lp->lock);
    PRINTK( "%s: TX timeout (INT 0x%02x INTMASK 0x%02x "
            "MEM 0x%04x FIFO 0x%04x EPH_ST 0x%04x)\n",
            dev->name, status, mask, meminfo, fifo, eph_st );

    smc_reset(dev);
    smc_enable(dev);

    /*
     * Reconfiguring the PHY doesn't seem like a bad idea here, but
     * smc_phy_configure() calls msleep() which calls schedule_timeout()
     * which calls schedule().  Hence we use a work queue.
     */
    if (lp->phy_type != 0)
        schedule_work(&lp->phy_configure);

    /* We can accept TX packets again */
    dev->trans_start = jiffies;
    netif_wake_queue(dev);
}


/**
 * @brief 根据接口标志配置组播和混杂接收模式
 *
 * @details 本函数位于 \#if 0 代码块中，当前未启用。混杂模式置位 RCR_PRMS；
 *          全多播或组播地址超过 16 个时置位 RCR_ALMUL；地址较少时用
 *          crc32_le 计算 6 位散列并借助 invert3 表填入 8 字节组播表；没有
 *          组播地址时清除两种模式并清空组播表。最后在 bank 0 写回 RCR，
 *          需要时在 bank 3 装载组播表。
 *
 * @param[in] dev 网络设备
 *
 * @note 属代码现状，本批仅登记不改：混杂分支只置位 RCR_PRMS 而未清除此前
 *       可能已置位的 RCR_ALMUL，全多播分支也只置位 RCR_ALMUL 而不清
 *       RCR_PRMS，两种模式可能同时保持有效。
 */

static void smc_set_multicast_list(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    void __iomem *ioaddr = lp->base;
    unsigned char multicast_table[8];
    int update_multicast = 0;

    DBG(2, "%s: %s\n", dev->name, __func__);

    if (dev->flags & IFF_PROMISC) {
        DBG(2, "%s: RCR_PRMS\n", dev->name);
        lp->rcr_cur_mode |= RCR_PRMS;
    }

    /* BUG?  I never disable promiscuous mode if multicasting was turned on.
       Now, I turn off promiscuous mode, but I don't do anything to multicasting
       when promiscuous mode is turned on.
    */

    /*
     * Here, I am setting this to accept all multicast packets.
     * I don't need to zero the multicast table, because the flag is
     * checked before the table is
     */
    else if (dev->flags & IFF_ALLMULTI || dev->mc_count > 16) {
        DBG(2, "%s: RCR_ALMUL\n", dev->name);
        lp->rcr_cur_mode |= RCR_ALMUL;
    }

    /*
     * This sets the internal hardware table to filter out unwanted
     * multicast packets before they take up memory.
     *
     * The SMC chip uses a hash table where the high 6 bits of the CRC of
     * address are the offset into the table.  If that bit is 1, then the
     * multicast packet is accepted.  Otherwise, it's dropped silently.
     *
     * To use the 6 bits as an offset into the table, the high 3 bits are
     * the number of the 8 bit register, while the low 3 bits are the bit
     * within that register.
     */
    else if (dev->mc_count)  {
        int i;
        struct dev_mc_list *cur_addr;

        /* table for flipping the order of 3 bits */
        static const unsigned char invert3[] = {0, 4, 2, 6, 1, 5, 3, 7};

        /* start with a table of all zeros: reject all */
        memset(multicast_table, 0, sizeof(multicast_table));

        cur_addr = dev->mc_list;

        for (i = 0; i < dev->mc_count; i++, cur_addr = cur_addr->next) {
            int position;

            /* do we have a pointer here? */
            if (!cur_addr)
                break;

            /* make sure this is a multicast address -
               shouldn't this be a given if we have it here ? */
            if (!(*cur_addr->dmi_addr & 1))
                continue;

            /* only use the low order bits */
            position = crc32_le(~0, cur_addr->dmi_addr, 6) & 0x3f;

            /* do some messy swapping to put the bit in the right spot */
            multicast_table[invert3[position&7]] |=
                (1<<invert3[(position>>3)&7]);
        }

        /* be sure I get rid of flags I might have set */
        lp->rcr_cur_mode &= ~(RCR_PRMS | RCR_ALMUL);

        /* now, the table can be loaded into the chipset */
        update_multicast = 1;
    } else  {
        DBG(2, "%s: ~(RCR_PRMS|RCR_ALMUL)\n", dev->name);
        lp->rcr_cur_mode &= ~(RCR_PRMS | RCR_ALMUL);

        /*
         * since I'm disabling all multicast entirely, I need to
         * clear the multicast list
         */
        memset(multicast_table, 0, sizeof(multicast_table));
        update_multicast = 1;
    }

    spin_lock_irq(&lp->lock);
    SMC_SELECT_BANK(lp, 0);
    SMC_SET_RCR(lp, lp->rcr_cur_mode);

    if (update_multicast) {
        SMC_SELECT_BANK(lp, 3);
        SMC_SET_MCAST(lp, multicast_table);
    }

    SMC_SELECT_BANK(lp, 2);
    spin_unlock_irq(&lp->lock);
}
#endif


/**
 * @brief 打开网络设备并初始化控制器
 *
 * @details 校验 MAC 地址，无效则返回 -EINVAL。随后恢复 TCR/RCR/RPC 默认模式
 *          （RPC 中合入 LED 配置），无 PHY 时置位 TCR_MON_CSN 以监测载波。
 *          调用 smc_reset 和 smc_enable 后，有 PHY 时直接执行自协商配置，
 *          否则在锁内检查一次 10Base-T 链路，最后启动发送队列。
 *
 * @param[in] dev 网络设备
 *
 * @return 成功返回 0，MAC 地址无效返回 -EINVAL
 */

static int smc_open(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);

    DBG(2, "%s: %s\n", dev->name, __func__);

    /*
     * Check that the address is valid.  If its not, refuse
     * to bring the device up.  The user must specify an
     * address using ifconfig eth0 hw ether xx:xx:xx:xx:xx:xx
     */
    if (!is_valid_ether_addr(dev->dev_addr)) {
        PRINTK("%s: no valid ethernet hw addr\n", __func__);
        return -EINVAL;
    }

    /* Setup the default Register Modes */
    lp->tcr_cur_mode = TCR_DEFAULT;
    lp->rcr_cur_mode = RCR_DEFAULT;
    lp->rpc_cur_mode = RPC_DEFAULT | lp->cfg.leda << RPC_LSXA_SHFT | lp->cfg.ledb << RPC_LSXB_SHFT;

    /*
     * If we are not using a MII interface, we need to
     * monitor our own carrier signal to detect faults.
     */
    if (lp->phy_type == 0) {
        lp->tcr_cur_mode |= TCR_MON_CSN;
    }

    /* reset the hardware */
    smc_reset(dev);
    smc_enable(dev);

    /* Configure the PHY, initialize the link state */
    if (lp->phy_type != 0) {
        smc_phy_configure(&lp->phy_configure);
    } else {
        spin_lock_irq(&lp->lock);
        smc_10bt_check_media(dev, 1);
        spin_unlock_irq(&lp->lock);
    }

    netif_start_queue(dev);
    return 0;
}


/**
 * @brief 关闭网络设备并停止控制器
 *
 * @details 停止发送队列、关闭载波标志，然后关闭控制器中断和收发逻辑，
 *          终止发送 tasklet，并让 PHY 掉电。
 *
 * @param[in] dev 网络设备
 *
 * @return 恒返回 0
 */

static int smc_close(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);

    (void)lp; /* suppress compile warning */
    DBG(2, "%s: %s\n", dev->name, __func__);

    netif_stop_queue(dev);
    netif_carrier_off(dev);

    /* clear everything */
    smc_shutdown(dev);
    tasklet_kill(&lp->tx_task);
    smc_phy_powerdown(dev);
    return 0;
}

#if 0



static int
/**
 * @brief 查询链路设置
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。它将
 *          maxtxpkt 和 maxrxpkt 置 1；有 PHY 时在锁内调用 mii_ethtool_gset，
 *          否则填充 10Base-T 半双工/全双工及 TP/AUI 能力，根据 ctl_rspeed
 *          设置速率，关闭自协商并按 TCR_SWFDUP 报告双工方式。
 *
 * @param[in] dev 网络设备
 * @param[out] cmd 由本函数填充的 ethtool 设置
 *
 * @return 底层查询结果，无 PHY 时恒为 0
 */
smc_ethtool_getsettings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct smc_local *lp = netdev_private(dev);
    int ret;

    cmd->maxtxpkt = 1;
    cmd->maxrxpkt = 1;

    if (lp->phy_type != 0) {
        spin_lock_irq(&lp->lock);
        ret = mii_ethtool_gset(&lp->mii, cmd);
        spin_unlock_irq(&lp->lock);
    } else {
        cmd->supported = SUPPORTED_10baseT_Half |
                         SUPPORTED_10baseT_Full |
                         SUPPORTED_TP | SUPPORTED_AUI;

        if (lp->ctl_rspeed == 10)
            cmd->speed = SPEED_10;
        else if (lp->ctl_rspeed == 100)
            cmd->speed = SPEED_100;

        cmd->autoneg = AUTONEG_DISABLE;
        cmd->transceiver = XCVR_INTERNAL;
        cmd->port = 0;
        cmd->duplex = lp->tcr_cur_mode & TCR_SWFDUP ? DUPLEX_FULL : DUPLEX_HALF;

        ret = 0;
    }

    return ret;
}





static int
/**
 * @brief 修改链路设置
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。有 PHY 时
 *          在锁内调用 mii_ethtool_sset；否则仅接受关闭自协商、10M 速率、
 *          半双工或全双工以及 TP/AUI 端口，否则返回 -EINVAL。校验通过后
 *          按请求更新 ctl_rfduplx。
 *
 * @param[in] dev 网络设备
 * @param[in] cmd 请求的设置
 *
 * @return 成功返回 0，参数不支持返回 -EINVAL，或底层设置结果
 */
smc_ethtool_setsettings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct smc_local *lp = netdev_private(dev);
    int ret;

    if (lp->phy_type != 0) {
        spin_lock_irq(&lp->lock);
        ret = mii_ethtool_sset(&lp->mii, cmd);
        spin_unlock_irq(&lp->lock);
    } else {
        if (cmd->autoneg != AUTONEG_DISABLE ||
                cmd->speed != SPEED_10 ||
                (cmd->duplex != DUPLEX_HALF && cmd->duplex != DUPLEX_FULL) ||
                (cmd->port != PORT_TP && cmd->port != PORT_AUI))
            return -EINVAL;

//      lp->port = cmd->port;
        lp->ctl_rfduplx = cmd->duplex == DUPLEX_FULL;

//      if (netif_running(dev))
//          smc_set_port(dev);

        ret = 0;
    }

    return ret;
}





static void
/**
 * @brief 查询驱动信息
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。把驱动名、
 *          版本字符串和父设备名分别复制到 driver、version 和 bus_info 字段。
 *
 * @param[in] dev 网络设备
 * @param[out] info 由本函数填充的驱动信息
 */
smc_ethtool_getdrvinfo(struct net_device *dev, struct ethtool_drvinfo *info)
{
    strncpy(info->driver, CARDNAME, sizeof(info->driver));
    strncpy(info->version, version, sizeof(info->version));
    strncpy(info->bus_info, dev_name(dev->dev.parent), sizeof(info->bus_info));
}


/**
 * @brief 重启 PHY 自协商
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。有 PHY 时
 *          在锁内调用 mii_nway_restart；没有 PHY 时保持初值 -EINVAL。
 *
 * @param[in] dev 网络设备
 *
 * @return 自协商重启结果，无 PHY 时返回 -EINVAL
 */


static int smc_ethtool_nwayreset(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    int ret = -EINVAL;

    if (lp->phy_type != 0) {
        spin_lock_irq(&lp->lock);
        ret = mii_nway_restart(&lp->mii);
        spin_unlock_irq(&lp->lock);
    }

    return ret;
}


/**
 * @brief 查询驱动消息级别
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。
 *
 * @param[in] dev 网络设备
 *
 * @return 私有数据中的 msg_enable 值
 */


static uint32_t smc_ethtool_getmsglevel(struct net_device *dev)
{
    struct smc_local *lp = netdev_private(dev);
    return lp->msg_enable;
}


/**
 * @brief 设置驱动消息级别
 *
 * @details 本函数位于 \#if 0 代码块中，当前未注册为 ethtool 操作。
 *
 * @param[in] dev 网络设备
 * @param[in] level 新的消息级别
 */


static void smc_ethtool_setmsglevel(struct net_device *dev, uint32_t level)
{
    struct smc_local *lp = netdev_private(dev);
    lp->msg_enable = level;
}


/**
 * @brief 向板上 EEPROM 写入一个字
 *
 * @details 本函数位于 \#if 0 代码块中。加锁后把数据写入 bank 1 的通用寄存器，
 *          在 bank 2 设置目标地址，再置位 CTL 的 EEPROM_SELECT 和 STORE 位
 *          启动写入；随后不断延时轮询，直到 STORE 位自行清除，最后恢复 CTL
 *          并切回 bank 2。
 *
 * @param[in] dev 网络设备
 * @param[in] addr EEPROM 字地址
 * @param[in] word 待写入的 16 位数据
 *
 * @return 恒返回 0
 */


static int smc_write_eeprom_word(struct net_device *dev, uint16_t addr, uint16_t word)
{
    uint16_t ctl;
    struct smc_local *lp = netdev_private(dev);
    void __iomem *ioaddr = lp->base;

    spin_lock_irq(&lp->lock);
    /* load word into GP register */
    SMC_SELECT_BANK(lp, 1);
    SMC_SET_GP(lp, word);
    /* set the address to put the data in EEPROM */
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_PTR(lp, addr);
    /* tell it to write */
    SMC_SELECT_BANK(lp, 1);
    ctl = SMC_GET_CTL(lp);
    SMC_SET_CTL(lp, ctl | (CTL_EEPROM_SELECT | CTL_STORE));

    /* wait for it to finish */
    do {
        udelay(1);
    } while (SMC_GET_CTL(lp) & CTL_STORE);

    /* clean up */
    SMC_SET_CTL(lp, ctl);
    SMC_SELECT_BANK(lp, 2);
    spin_unlock_irq(&lp->lock);
    return 0;
}


/**
 * @brief 从板上 EEPROM 读取一个字
 *
 * @details 本函数位于 \#if 0 代码块中。加锁后切到 bank 2，把带 PTR_READ 的
 *          地址写入指针寄存器，再把通用寄存器初始化为 0xffff，并置位
 *          EEPROM_SELECT 和 RELOAD 启动读取；轮询等待 RELOAD 清除后从通用
 *          寄存器取回数据，最后恢复 CTL 并切回 bank 2。
 *
 * @param[in] dev 网络设备
 * @param[in] addr EEPROM 字地址
 * @param[out] word 读出的 16 位数据
 *
 * @return 恒返回 0
 */


static int smc_read_eeprom_word(struct net_device *dev, uint16_t addr, uint16_t *word)
{
    uint16_t ctl;
    struct smc_local *lp = netdev_private(dev);
    void __iomem *ioaddr = lp->base;

    spin_lock_irq(&lp->lock);
    /* set the EEPROM address to get the data from */
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_PTR(lp, addr | PTR_READ);
    /* tell it to load */
    SMC_SELECT_BANK(lp, 1);
    SMC_SET_GP(lp, 0xffff); /* init to known */
    ctl = SMC_GET_CTL(lp);
    SMC_SET_CTL(lp, ctl | (CTL_EEPROM_SELECT | CTL_RELOAD));

    /* wait for it to finish */
    do {
        udelay(1);
    } while (SMC_GET_CTL(lp) & CTL_RELOAD);

    /* read word from GP register */
    *word = SMC_GET_GP(lp);
    /* clean up */
    SMC_SET_CTL(lp, ctl);
    SMC_SELECT_BANK(lp, 2);
    spin_unlock_irq(&lp->lock);
    return 0;
}


/**
 * @brief 返回 EEPROM 可访问长度
 *
 * @details 本函数位于 \#if 0 代码块中，返回 0x23 个字即 70 字节。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return EEPROM 长度（字节）
 */


static int smc_ethtool_geteeprom_len(struct net_device *dev)
{
    return 0x23 * 2;
}


/**
 * @brief 通过 ethtool 读取 EEPROM 内容
 *
 * @details 本函数位于 \#if 0 代码块中。按 2 字节步进遍历请求的 eeprom->len，
 *          计算绝对偏移后逐字读取并按大端顺序写入 data；偏移超过 EEPROM
 *          长度时提前结束。
 *
 * @param[in] dev 网络设备
 * @param[in] eeprom 读取请求，包含偏移和长度
 * @param[out] data 接收数据的缓冲区
 *
 * @return 成功返回 0，底层读失败时返回其错误码
 *
 * @note 属代码现状，本批仅登记不改：循环按 2 字节步进且不校验 eeprom->len
 *       的奇偶性，长度为奇数时会写入 data 的最后一个有效字节之后。
 */


static int smc_ethtool_geteeprom(struct net_device *dev,
                                 struct ethtool_eeprom *eeprom, uint8_t *data)
{
    int i;
    int imax;

    DBG(1, "Reading %d bytes at %d(0x%x)\n",
        eeprom->len, eeprom->offset, eeprom->offset);
    imax = smc_ethtool_geteeprom_len(dev);

    for (i = 0; i < eeprom->len; i += 2) {
        int ret;
        uint16_t wbuf;
        int offset = i + eeprom->offset;

        if (offset > imax)
            break;

        ret = smc_read_eeprom_word(dev, offset >> 1, &wbuf);

        if (ret != 0)
            return ret;

        DBG(2, "Read 0x%x from 0x%x\n", wbuf, offset >> 1);
        data[i] = (wbuf >> 8) & 0xff;
        data[i+1] = wbuf & 0xff;
    }

    return 0;
}


/**
 * @brief 通过 ethtool 写入 EEPROM 内容
 *
 * @details 本函数位于 \#if 0 代码块中。按 2 字节步进遍历请求的 eeprom->len，
 *          把 data 中的两个字节组装成一个 16 位字后按绝对偏移写入 EEPROM；
 *          偏移超过 EEPROM 长度时提前结束。
 *
 * @param[in] dev 网络设备
 * @param[in] eeprom 写入请求，包含偏移和长度
 * @param[in] data 待写入的数据缓冲区
 *
 * @return 成功返回 0，底层写失败时返回其错误码
 *
 * @note 属代码现状，本批仅登记不改：循环不校验 eeprom->len 的奇偶性，
 *       长度为奇数时会读取 data 的最后一个有效字节之后的内容。
 */


static int smc_ethtool_seteeprom(struct net_device *dev,
                                 struct ethtool_eeprom *eeprom, uint8_t *data)
{
    int i;
    int imax;

    DBG(1, "Writing %d bytes to %d(0x%x)\n",
        eeprom->len, eeprom->offset, eeprom->offset);
    imax = smc_ethtool_geteeprom_len(dev);

    for (i = 0; i < eeprom->len; i += 2) {
        int ret;
        uint16_t wbuf;
        int offset = i + eeprom->offset;

        if (offset > imax)
            break;

        wbuf = (data[i] << 8) | data[i + 1];
        DBG(2, "Writing 0x%x to 0x%x\n", wbuf, offset >> 1);
        ret = smc_write_eeprom_word(dev, offset >> 1, wbuf);

        if (ret != 0)
            return ret;
    }

    return 0;
}

static const struct ethtool_ops smc_ethtool_ops = {
    .get_settings   = smc_ethtool_getsettings,
    .set_settings   = smc_ethtool_setsettings,
    .get_drvinfo    = smc_ethtool_getdrvinfo,

    .get_msglevel   = smc_ethtool_getmsglevel,
    .set_msglevel   = smc_ethtool_setmsglevel,
    .nway_reset = smc_ethtool_nwayreset,
    .get_link   = ethtool_op_get_link,
    .get_eeprom_len = smc_ethtool_geteeprom_len,
    .get_eeprom = smc_ethtool_geteeprom,
    .set_eeprom = smc_ethtool_seteeprom,
};
#endif

static const struct net_device_ops smc_netdev_ops = {
    .ndo_open       = smc_open,
    .ndo_stop       = smc_close,
    .ndo_start_xmit = smc_hard_start_xmit,
#if 0
    .ndo_tx_timeout     = smc_timeout,
    .ndo_set_multicast_list = smc_set_multicast_list,
    .ndo_change_mtu     = eth_change_mtu,
    .ndo_validate_addr  = eth_validate_addr,
    .ndo_set_mac_address    = eth_mac_addr,
#ifdef CONFIG_NET_POLL_CONTROLLER
    .ndo_poll_controller    = smc_poll_controller,
#endif
#endif
};

#if 0
/*
 * smc_findirq
 *
 * This routine has a simple purpose -- make the SMC chip generate an
 * interrupt, so an auto-detect routine can detect it, and find the IRQ,
 */

/**
 * @brief 通过触发分配中断自动探测 IRQ 号
 *
 * @details 本函数位于 \#if 0 代码块中。调用 probe_irq_on 开始探测，切到
 *          bank 2 只打开 IM_ALLOC_INT，然后请求分配 1 页内存，并在最多 20 次
 *          延时中等待分配中断出现；之后关闭所有中断并调用 probe_irq_off
 *          取回探测结果。
 *
 * @param[in] lp 驱动私有数据，提供寄存器基地址
 *
 * @return 探测到的 IRQ 号，失败时为 0
 */

static int __devinit smc_findirq(struct smc_local *lp)
{
    void __iomem *ioaddr = lp->base;
    int timeout = 20;
    uint64_t cookie;

    DBG(2, "%s: %s\n", CARDNAME, __func__);

    cookie = probe_irq_on();

    /*
     * What I try to do here is trigger an ALLOC_INT. This is done
     * by allocating a small chunk of memory, which will give an interrupt
     * when done.
     */
    /* enable ALLOCation interrupts ONLY */
    SMC_SELECT_BANK(lp, 2);
    SMC_SET_INT_MASK(lp, IM_ALLOC_INT);

    /*
     * Allocate 512 bytes of memory.  Note that the chip was just
     * reset so all the memory is available
     */
    SMC_SET_MMU_CMD(lp, MC_ALLOC | 1);

    /*
     * Wait until positive that the interrupt has been generated
     */
    do {
        int int_status;
        udelay(10);
        int_status = SMC_GET_INT(lp);

        if (int_status & IM_ALLOC_INT)
            break;      /* got the interrupt */
    } while (--timeout);

    /*
     * there is really nothing that I can do here if timeout fails,
     * as autoirq_report will return a 0 anyway, which is what I
     * want in this case.   Plus, the clean up is needed in both
     * cases.
     */

    /* and disable all interrupts again */
    SMC_SET_INT_MASK(lp, 0);

    /* and return what I found */
    return probe_irq_off(cookie);
}

#endif

/**
 * @brief 探测并初始化一块 SMC91x 控制器
 *
 * @details 依次校验 bank 选择寄存器的高字节是否为 0x3300（选择 bank 0 后
 *          再校验一次）、基地址配置是否匹配（仅告警）、修订寄存器是否可识别。
 *          识别成功后保存基地址和版本号、初始化自旋锁、读取 MAC 地址并软复位。
 *          随后执行 ether_setup、安装 netdev_ops、初始化 PHY 配置工作项和
 *          MII 回调；芯片版本足够时探测 PHY，然后关闭控制器和 PHY、设置默认
 *          消息级别及 10M/100M 默认能力，申请 IRQ，可选申请 PXA DMA，最后
 *          注册网络设备并打印芯片、MAC 和 PHY 信息。
 *
 * @param[in] dev 已分配的网络设备
 * @param[in] ioaddr 映射后的寄存器基地址
 * @param[in] irq_flags 申请 IRQ 时使用的标志
 *
 * @return 成功返回 0，失败返回负错误码
 *
 * @note 属代码现状，本批仅登记不改：request_irq 成功后若 register_netdev
 *       失败，错误路径只释放 PXA DMA，不会释放已申请的 IRQ。
 */

static int __devinit smc_probe(struct net_device *dev, void __iomem *ioaddr, uint64_t irq_flags)
{
    struct smc_local *lp              = netdev_private(dev);
    static int        version_printed = 0;
    int               retval;
    uint32_t          val, revision_register;
    const char       *version_string;

    DBG(2, "%s: %s\n", CARDNAME, __func__);

    /* First, see if the high byte is 0x33 */
    val = SMC_CURRENT_BANK(lp);
    DBG(2, "%s: bank signature probe returned 0x%04x\n", CARDNAME, val);

    if ((val & 0xFF00) != 0x3300) {
        if ((val & 0xFF) == 0x33) {
            printk(
                KERN_WARNING "%s: Detected possible byte-swapped interface"
                             " at IOADDR %p\n",
                CARDNAME, ioaddr);
        }

        retval = -ENODEV;
        goto err_out;
    }

    /*
     * The above MIGHT indicate a device, but I need to write to
     * further test this.
     */
    SMC_SELECT_BANK(lp, 0);
    val = SMC_CURRENT_BANK(lp);

    if ((val & 0xFF00) != 0x3300) {
        retval = -ENODEV;
        goto err_out;
    }

    /*
     * well, we've already written once, so hopefully another
     * time won't hurt.  This time, I need to switch the bank
     * register to bank 1, so I can access the base address
     * register
     */
    SMC_SELECT_BANK(lp, 1);
    val = SMC_GET_BASE(lp);
    val = ((val & 0x1F00) >> 3) << SMC_IO_SHIFT;

    if (((uint64_t)ioaddr & (0x3e0 << SMC_IO_SHIFT)) != val) {
        printk("%s: IOADDR %p doesn't match configuration (%x).\n", CARDNAME, ioaddr, val);
    }

    /*
     * check if the revision register is something that I
     * recognize.  These might need to be added to later,
     * as future revisions could be added.
     */
    SMC_SELECT_BANK(lp, 3);
    revision_register = SMC_GET_REV(lp);
    DBG(2, "%s: revision = 0x%04x\n", CARDNAME, revision_register);
    version_string = chip_ids[(revision_register >> 4) & 0xF];

    if (!version_string || (revision_register & 0xff00) != 0x3300) {
        /* I don't recognize this chip, so... */
        printk(
            "%s: IO %p: Unrecognized revision register 0x%04x"
            ", Contact author.\n",
            CARDNAME, ioaddr, revision_register);

        retval = -ENODEV;
        goto err_out;
    }

    /* At this point I'll assume that the chip is an SMC91x. */
    if (version_printed++ == 0) {
        printk("%s", version);
    }

    /* fill in some of the fields */
    dev->base_addr = (uint64_t)ioaddr;
    lp->base       = ioaddr;
    lp->version    = revision_register & 0xff;
    spin_lock_init(&lp->lock);

    /* Get the MAC address */
    SMC_SELECT_BANK(lp, 1);
    SMC_GET_MAC_ADDR(lp, dev->dev_addr);

    /* now, reset the chip, and put it into a known state */
    smc_reset(dev);

#if 0

    /*
     * If dev->irq is 0, then the device has to be banged on to see
     * what the IRQ is.
     *
     * This banging doesn't always detect the IRQ, for unknown reasons.
     * a workaround is to reset the chip and try again.
     *
     * Interestingly, the DOS packet driver *SETS* the IRQ on the card to
     * be what is requested on the command line.   I don't do that, mostly
     * because the card that I have uses a non-standard method of accessing
     * the IRQs, and because this _should_ work in most configurations.
     *
     * Specifying an IRQ is done with the assumption that the user knows
     * what (s)he is doing.  No checking is done!!!!
     */
    if (dev->irq < 1) {
        int trials;

        trials = 3;

        while (trials--) {
            dev->irq = smc_findirq(lp);

            if (dev->irq)
                break;

            /* kick the card and try again */
            smc_reset(dev);
        }
    }

    if (dev->irq == 0) {
        printk("%s: Couldn't autodetect your IRQ. Use irq=xx.\n",
               dev->name);
        retval = -ENODEV;
        goto err_out;
    }

    dev->irq = irq_canonicalize(dev->irq);
#endif

    /* Fill in the fields of the device structure with ethernet values. */
    ether_setup(dev);

#if 0
    dev->watchdog_timeo = msecs_to_jiffies(watchdog);
#endif
    dev->netdev_ops = &smc_netdev_ops;
#if 0
    dev->ethtool_ops = &smc_ethtool_ops;

    tasklet_init(&lp->tx_task, smc_hardware_send_pkt, (uint64_t)dev);
    INIT_WORK(&lp->phy_configure, smc_phy_configure);
#else
    INIT_WORK(&lp->phy_configure, NULL);
#endif
    lp->dev              = dev;
    lp->mii.phy_id_mask  = 0x1f;
    lp->mii.reg_num_mask = 0x1f;
    lp->mii.force_media  = 0;
    lp->mii.full_duplex  = 0;
    lp->mii.dev          = dev;
    lp->mii.mdio_read    = smc_phy_read;
    lp->mii.mdio_write   = smc_phy_write;

    /*
     * Locate the phy, if any.
     */
    if (lp->version >= (CHIP_91100 << 4)) {
        smc_phy_detect(dev);
    }

    /* then shut everything down to save power */
    smc_shutdown(dev);
    smc_phy_powerdown(dev);

    /* Set default parameters */
    lp->msg_enable  = NETIF_MSG_LINK;
    lp->ctl_rfduplx = 0;
    lp->ctl_rspeed  = 10;

    if (lp->version >= (CHIP_91100 << 4)) {
        lp->ctl_rfduplx = 1;
        lp->ctl_rspeed  = 100;
    }

    /* Grab the IRQ */
    retval = request_irq(dev->irq, &smc_interrupt, irq_flags, dev->name, dev);

    if (retval) {
        goto err_out;
    }

#ifdef CONFIG_ARCH_PXA
#ifdef SMC_USE_PXA_DMA
    lp->cfg.flags |= SMC91X_USE_DMA;
#endif

    if (lp->cfg.flags & SMC91X_USE_DMA) {
        int dma = pxa_request_dma(dev->name, DMA_PRIO_LOW, smc_pxa_dma_irq, NULL);

        if (dma >= 0) {
            dev->dma = dma;
        }
    }

#endif

    retval = register_netdev(dev);

    if (retval == 0) {
        /* now, print out the card info, in a short format.. */
        printk("%s: %s (rev %d) at %p IRQ %d", dev->name, version_string, revision_register & 0x0f, lp->base, dev->irq);

        if (dev->dma != (unsigned char)-1) {
            printk(" DMA %d", dev->dma);
        }

        printk("%s%s\n", lp->cfg.flags & SMC91X_NOWAIT ? " [nowait]" : "", THROTTLE_TX_PKTS ? " [throttle_tx]" : "");

        if (!is_valid_ether_addr(dev->dev_addr)) {
            printk(
                "%s: Invalid ethernet MAC address.  Please "
                "set using ifconfig\n",
                dev->name);
        } else {
            int i;
            /* Print the Ethernet address */
#if 0
            printk("%s: Ethernet addr: %pM\n",
                   dev->name, dev->dev_addr);
#endif
            printk("%s: Ethernet addr: ", dev->name);

            for (i = 0; i < 5; i++) {
                printk("%02X:", dev->dev_addr[i]);
            }

            printk("%02X\n", dev->dev_addr[5]);
        }

        if (lp->phy_type == 0) {
            PRINTK("%s: No PHY found\n", dev->name);
        } else if ((lp->phy_type & 0xfffffff0) == 0x0016f840) {
            PRINTK("%s: PHY LAN83C183 (LAN91C111 Internal)\n", dev->name);
        } else if ((lp->phy_type & 0xfffffff0) == 0x02821c50) {
            PRINTK("%s: PHY LAN83C180\n", dev->name);
        }
    }

err_out:
#ifdef CONFIG_ARCH_PXA

    if (retval && dev->dma != (unsigned char)-1) {
        pxa_free_dma(dev->dma);
    }

#endif
    return retval;
}

#if 0


/**
 * @brief 通过属性寄存器复位并使能平台设备
 *
 * @details 本函数位于 \#if 0 代码块中。查找名为 smc91x-attrib 的资源，不存在
 *          则直接成功；映射属性空间后关中断，先置位再清除 ECOR_RESET 并
 *          延时 100 微秒，随后置位 ECOR_ENABLE，并按总线宽度设置或清除
 *          ECSR_IOIS8，最后恢复中断、解除映射并休眠 1 毫秒等待芯片唤醒。
 *
 * @param[in] pdev 平台设备
 *
 * @return 属性资源不存在时返回 0，映射失败返回 -ENOMEM，否则返回 0
 */


static int smc_enable_device(struct platform_device *pdev)
{
    struct net_device *ndev = platform_get_drvdata(pdev);
    struct smc_local *lp = netdev_private(ndev);
    uint64_t flags;
    unsigned char ecor, ecsr;
    void __iomem *addr;
    struct resource * res;

    res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-attrib");

    if (!res)
        return 0;

    /*
     * Map the attribute space.  This is overkill, but clean.
     */
    addr = ioremap(res->start, ATTRIB_SIZE);

    if (!addr)
        return -ENOMEM;

    /*
     * Reset the device.  We must disable IRQs around this
     * since a reset causes the IRQ line become active.
     */
    local_irq_save(flags);
    ecor = readb(addr + (ECOR << SMC_IO_SHIFT)) & ~ECOR_RESET;
    writeb(ecor | ECOR_RESET, addr + (ECOR << SMC_IO_SHIFT));
    readb(addr + (ECOR << SMC_IO_SHIFT));

    /*
     * Wait 100us for the chip to reset.
     */
    udelay(100);

    /*
     * The device will ignore all writes to the enable bit while
     * reset is asserted, even if the reset bit is cleared in the
     * same write.  Must clear reset first, then enable the device.
     */
    writeb(ecor, addr + (ECOR << SMC_IO_SHIFT));
    writeb(ecor | ECOR_ENABLE, addr + (ECOR << SMC_IO_SHIFT));

    /*
     * Set the appropriate byte/word mode.
     */
    ecsr = readb(addr + (ECSR << SMC_IO_SHIFT)) & ~ECSR_IOIS8;

    if (!SMC_16BIT(lp))
        ecsr |= ECSR_IOIS8;

    writeb(ecsr, addr + (ECSR << SMC_IO_SHIFT));
    local_irq_restore(flags);

    iounmap(addr);

    /*
     * Wait for the chip to wake up.  We could poll the control
     * register in the main register space, but that isn't mapped
     * yet.  We know this is going to take 750us.
     */
    msleep(1);

    return 0;
}


/**
 * @brief 申请 SMC91x 属性寄存器内存区域
 *
 * @details 本函数位于 \#if 0 代码块中。查找 smc91x-attrib 资源，不存在时
 *          直接成功；存在时调用 request_mem_region 申请该区域。
 *
 * @param[in] pdev 平台设备
 * @param[in] ndev 网络设备（未使用）
 *
 * @return 成功或资源不存在返回 0，区域被占用返回 -EBUSY
 */


static int smc_request_attrib(struct platform_device *pdev,
                              struct net_device *ndev)
{
    struct resource * res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-attrib");
    struct smc_local *lp __maybe_unused = netdev_private(ndev);

    if (!res)
        return 0;

    if (!request_mem_region(res->start, ATTRIB_SIZE, CARDNAME))
        return -EBUSY;

    return 0;
}


/**
 * @brief 释放 SMC91x 属性寄存器内存区域
 *
 * @details 本函数位于 \#if 0 代码块中。仅当 smc91x-attrib 资源存在时调用
 *          release_mem_region 释放对应区域。
 *
 * @param[in] pdev 平台设备
 * @param[in] ndev 网络设备（未使用）
 */


static void smc_release_attrib(struct platform_device *pdev,
                               struct net_device *ndev)
{
    struct resource * res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-attrib");
    struct smc_local *lp __maybe_unused = netdev_private(ndev);

    if (res)
        release_mem_region(res->start, ATTRIB_SIZE);
}


/**
 * @brief 申请并映射可选的 32 位数据访问窗口
 *
 * @details 本函数位于 \#if 0 代码块中，且仅在 SMC_CAN_USE_DATACS 为真时生效。
 *          查找 smc91x-data32 资源，成功申请内存区域后把映射地址保存到
 *          私有数据的 datacs 字段；资源缺失或申请失败时直接返回。
 *
 * @param[in] pdev 平台设备
 * @param[in] ndev 网络设备
 */


static inline void smc_request_datacs(struct platform_device *pdev, struct net_device *ndev)
{
    if (SMC_CAN_USE_DATACS) {
        struct resource * res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-data32");
        struct smc_local *lp = netdev_private(ndev);

        if (!res)
            return;

        if(!request_mem_region(res->start, SMC_DATA_EXTENT, CARDNAME)) {
            printk(KERN_INFO "%s: failed to request datacs memory region.\n", CARDNAME);
            return;
        }

        lp->datacs = ioremap(res->start, SMC_DATA_EXTENT);
    }
}


/**
 * @brief 解除 32 位数据访问窗口的映射并释放资源
 *
 * @details 本函数位于 \#if 0 代码块中，且仅在 SMC_CAN_USE_DATACS 为真时生效。
 *          若 datacs 已映射则解除映射并清空指针，随后在资源存在时释放
 *          smc91x-data32 内存区域。
 *
 * @param[in] pdev 平台设备
 * @param[in] ndev 网络设备
 */


static void smc_release_datacs(struct platform_device *pdev, struct net_device *ndev)
{
    if (SMC_CAN_USE_DATACS) {
        struct smc_local *lp = netdev_private(ndev);
        struct resource * res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-data32");

        if (lp->datacs)
            iounmap(lp->datacs);

        lp->datacs = NULL;

        if (res)
            release_mem_region(res->start, SMC_DATA_EXTENT);
    }
}



/**
 * @brief 平台总线版本的 SMC91x 探测函数
 *
 * @details 本函数位于 \#if 0 代码块中，已被下方基于 vmm_device_t 的实现取代。
 *          它分配以太网设备，从平台数据或编译期能力设置总线宽度和 LED 配置，
 *          申请寄存器内存区域和 IRQ，申请属性区域、使能设备并映射寄存器，
 *          然后调用 smc_probe 完成控制器初始化，最后申请可选数据窗口。
 *          任一步失败都按标签逐级回滚。
 *
 * @param[in] pdev 平台设备
 *
 * @return 成功返回 0，失败返回负错误码
 */

static int __devinit smc_drv_probe(struct platform_device *pdev)
{
    struct smc91x_platdata *pd = pdev->dev.platform_data;
    struct smc_local *lp;
    struct net_device *ndev;
    struct resource *res, *ires;
    uint32_t __iomem *addr;
    uint64_t irq_flags = SMC_IRQ_FLAGS;
    int ret;

    ndev = alloc_etherdev(sizeof(struct smc_local));

    if (!ndev) {
        printk("%s: could not allocate device.\n", CARDNAME);
        ret = -ENOMEM;
        goto out;
    }

    SET_NETDEV_DEV(ndev, &pdev->dev);

    /* get configuration from platform data, only allow use of
     * bus width if both SMC_CAN_USE_xxx and SMC91X_USE_xxx are set.
     */

    lp = netdev_private(ndev);

    if (pd) {
        memcpy(&lp->cfg, pd, sizeof(lp->cfg));
        lp->io_shift = SMC91X_IO_SHIFT(lp->cfg.flags);
    } else {
        lp->cfg.flags |= (SMC_CAN_USE_8BIT)  ? SMC91X_USE_8BIT  : 0;
        lp->cfg.flags |= (SMC_CAN_USE_16BIT) ? SMC91X_USE_16BIT : 0;
        lp->cfg.flags |= (SMC_CAN_USE_32BIT) ? SMC91X_USE_32BIT : 0;
        lp->cfg.flags |= (nowait) ? SMC91X_NOWAIT : 0;
    }

    if (!lp->cfg.leda && !lp->cfg.ledb) {
        lp->cfg.leda = RPC_LSA_DEFAULT;
        lp->cfg.ledb = RPC_LSB_DEFAULT;
    }

    ndev->dma = (unsigned char)-1;

    res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-regs");

    if (!res)
        res = platform_get_resource(pdev, IORESOURCE_MEM, 0);

    if (!res) {
        ret = -ENODEV;
        goto out_free_netdev;
    }


    if (!request_mem_region(res->start, SMC_IO_EXTENT, CARDNAME)) {
        ret = -EBUSY;
        goto out_free_netdev;
    }

    ires = platform_get_resource(pdev, IORESOURCE_IRQ, 0);

    if (!ires) {
        ret = -ENODEV;
        goto out_release_io;
    }

    ndev->irq = ires->start;

    if (irq_flags == -1 || ires->flags & IRQF_TRIGGER_MASK)
        irq_flags = ires->flags & IRQF_TRIGGER_MASK;

    ret = smc_request_attrib(pdev, ndev);

    if (ret)
        goto out_release_io;

#if defined(CONFIG_SA1100_ASSABET)
    NCR_0 |= NCR_ENET_OSC_EN;
#endif
    platform_set_drvdata(pdev, ndev);
    ret = smc_enable_device(pdev);

    if (ret)
        goto out_release_attrib;

    addr = ioremap(res->start, SMC_IO_EXTENT);

    if (!addr) {
        ret = -ENOMEM;
        goto out_release_attrib;
    }

#ifdef CONFIG_ARCH_PXA
    {
        struct smc_local *lp = netdev_private(ndev);
        lp->device = &pdev->dev;
        lp->physaddr = res->start;
    }
#endif

    ret = smc_probe(ndev, addr, irq_flags);

    if (ret != 0)
        goto out_iounmap;

    smc_request_datacs(pdev, ndev);

    return 0;

out_iounmap:
    platform_set_drvdata(pdev, NULL);
    iounmap(addr);
out_release_attrib:
    smc_release_attrib(pdev, ndev);
out_release_io:
    release_mem_region(res->start, SMC_IO_EXTENT);
out_free_netdev:
    free_netdev(ndev);
out:
    printk("%s: not found (%d).\n", CARDNAME, ret);

    return ret;
}


/**
 * @brief 平台总线版本的 SMC91x 移除函数
 *
 * @details 本函数位于 \#if 0 代码块中。清除平台驱动数据，注销网络设备并释放
 *          IRQ，可选释放 PXA DMA，解除寄存器映射，释放数据窗口和属性区域，
 *          最后释放寄存器内存区域并释放网络设备。
 *
 * @param[in] pdev 平台设备
 *
 * @return 恒返回 0
 */


static int __devexit smc_drv_remove(struct platform_device *pdev)
{
    struct net_device *ndev = platform_get_drvdata(pdev);
    struct smc_local *lp = netdev_private(ndev);
    struct resource *res;

    platform_set_drvdata(pdev, NULL);

    unregister_netdev(ndev);

    free_irq(ndev->irq, ndev);

#ifdef CONFIG_ARCH_PXA

    if (ndev->dma != (unsigned char)-1)
        pxa_free_dma(ndev->dma);

#endif
    iounmap(lp->base);

    smc_release_datacs(pdev,ndev);
    smc_release_attrib(pdev,ndev);

    res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-regs");

    if (!res)
        res = platform_get_resource(pdev, IORESOURCE_MEM, 0);

    release_mem_region(res->start, SMC_IO_EXTENT);

    free_netdev(ndev);

    return 0;
}


/**
 * @brief 平台设备挂起回调
 *
 * @details 本函数位于 \#if 0 代码块中。设备存在且正在运行时，先调用
 *          netif_device_detach 摘除设备，再关闭控制器并让 PHY 掉电。
 *
 * @param[in] dev 平台设备
 * @param[in] state 电源管理消息（未使用）
 *
 * @return 恒返回 0
 */


static int smc_drv_suspend(struct platform_device *dev, pm_message_t state)
{
    struct net_device *ndev = platform_get_drvdata(dev);

    if (ndev) {
        if (netif_running(ndev)) {
            netif_device_detach(ndev);
            smc_shutdown(ndev);
            smc_phy_powerdown(ndev);
        }
    }

    return 0;
}


/**
 * @brief 平台设备恢复回调
 *
 * @details 本函数位于 \#if 0 代码块中。设备存在时先通过属性寄存器重新使能
 *          硬件；若网络接口处于运行状态，则复位并重新使能控制器、执行 PHY
 *          配置，最后调用 netif_device_attach 重新挂接设备。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒返回 0
 */


static int smc_drv_resume(struct platform_device *dev)
{
    struct net_device *ndev = platform_get_drvdata(dev);

    if (ndev) {
        struct smc_local *lp = netdev_private(ndev);
        smc_enable_device(dev);

        if (netif_running(ndev)) {
            smc_reset(ndev);
            smc_enable(ndev);

            if (lp->phy_type != 0)
                smc_phy_configure(&lp->phy_configure);

            netif_device_attach(ndev);
        }
    }

    return 0;
}

static struct platform_driver smc_driver = {
    .probe      = smc_drv_probe,
    .remove     = __devexit_p(smc_drv_remove),
    .suspend    = smc_drv_suspend,
    .resume     = smc_drv_resume,
    .driver     = {
        .name   = CARDNAME,
        .owner  = THIS_MODULE,
    },
};


/**
 * @brief 注册平台驱动
 *
 * @details 本函数位于 \#if 0 代码块中，调用 platform_driver_register 注册
 *          smc_driver。
 *
 * @return platform_driver_register 的返回值
 */


static int __init smc_init(void)
{
    return platform_driver_register(&smc_driver);
}


/**
 * @brief 注销平台驱动
 *
 * @details 本函数位于 \#if 0 代码块中，调用 platform_driver_unregister 注销
 *          smc_driver。
 */


static void __exit smc_cleanup(void)
{
    platform_driver_unregister(&smc_driver);
}

module_init(smc_init);
module_exit(smc_cleanup);
#endif


/**
 * @brief 基于设备树的 SMC91x 驱动探测函数
 *
 * @details 从 of_node 的 system_data 取出平台数据，分配以太网设备并把设备名
 *          复制到 net_device。随后按平台数据或编译期能力配置总线宽度、LED、
 *          DMA 默认值，解析设备树 IRQ，保存驱动数据，并通过
 *          vmm_device_tree_request_regmap 映射寄存器，最后调用 smc_probe
 *          完成控制器初始化。失败时释放网络设备并打印未找到信息。
 *
 * @param[in] pdev 匹配到的 vmm 设备
 *
 * @return 成功返回 0，失败返回负错误码或 VMM_ERR_OVERFLOW
 *
 * @note 属代码现状，本批仅登记不改：smc_probe 失败时既不会解除 regmap 映射，
 *       也不会释放其内部可能已申请的 IRQ。
 */

static int __devinit smc_drv_probe(vmm_device_t *pdev)
{
    struct smc91x_platdata *pd = pdev->of_node->system_data;
    struct smc_local       *lp;
    struct net_device      *ndev;
    // struct resource *res, *ires;
    uint32_t __iomem       *addr;
    uint64_t                irq_flags = SMC_IRQ_FLAGS;
    int                     ret;
    virtual_addr_t          reg_addr;

    ndev = alloc_etherdev(sizeof(struct smc_local));

    if (!ndev) {
        printk("%s: could not allocate device.\n", CARDNAME);
        ret = -ENOMEM;
        goto out;
    }

    if (strlcpy(ndev->name, pdev->name, sizeof(ndev->name)) >= sizeof(ndev->name)) {
        ret = VMM_ERR_OVERFLOW;
        goto out_free_netdev;
    }

    SET_NETDEV_DEV(ndev, pdev);

    /* get configuration from platform data, only allow use of
     * bus width if both SMC_CAN_USE_xxx and SMC91X_USE_xxx are set.
     */

    lp = netdev_private(ndev);

    if (pd) {
        memcpy(&lp->cfg, pd, sizeof(lp->cfg));
        lp->io_shift = SMC91X_IO_SHIFT(lp->cfg.flags);
    } else {
        lp->cfg.flags |= (SMC_CAN_USE_8BIT) ? SMC91X_USE_8BIT : 0;
        lp->cfg.flags |= (SMC_CAN_USE_16BIT) ? SMC91X_USE_16BIT : 0;
        lp->cfg.flags |= (SMC_CAN_USE_32BIT) ? SMC91X_USE_32BIT : 0;
        lp->cfg.flags |= (nowait) ? SMC91X_NOWAIT : 0;
    }

    if (!lp->cfg.leda && !lp->cfg.ledb) {
        lp->cfg.leda = RPC_LSA_DEFAULT;
        lp->cfg.ledb = RPC_LSB_DEFAULT;
    }

    ndev->dma = (unsigned char)-1;

#if 0
    res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "smc91x-regs");

    if (!res)
        res = platform_get_resource(pdev, IORESOURCE_MEM, 0);

    if (!res) {
        ret = -ENODEV;
        goto out_free_netdev;
    }


    if (!request_mem_region(res->start, SMC_IO_EXTENT, CARDNAME)) {
        ret = -EBUSY;
        goto out_free_netdev;
    }

    ires = platform_get_resource(pdev, IORESOURCE_IRQ, 0);

    if (!ires) {
        ret = -ENODEV;
        goto out_release_io;
    }

#endif

    ndev->irq = irq_of_parse_and_map(pdev->of_node, 0);

    if (!ndev->irq) {
        ret = -ENODEV;
        goto out_release_io;
    }

#if 0

    if (irq_flags == -1 || ires->flags & IRQF_TRIGGER_MASK)
        irq_flags = ires->flags & IRQF_TRIGGER_MASK;

    ret = smc_request_attrib(pdev, ndev);

    if (ret)
        goto out_release_io;

#endif

#if defined(CONFIG_SA1100_ASSABET)
    NCR_0 |= NCR_ENET_OSC_EN;
#endif
    platform_set_drvdata(pdev, ndev);
#if 0
    ret = smc_enable_device(pdev);

    if (ret)
        goto out_release_attrib;

    addr = ioremap(res->start, SMC_IO_EXTENT);

    if (!addr) {
        ret = -ENOMEM;
        goto out_release_attrib;
    }

#endif
    ret = vmm_device_tree_request_regmap(pdev->of_node, &reg_addr, 0, "SMC91x");

    if (ret) {
        vmm_printf("Failed to ioreamp\n");
        goto out_release_attrib;
    }

    addr = (void *)reg_addr;

    DBG(SMC_DEBUG_MISC, "vmm_device_tree_regmap success at address 0x%02X\n", reg_addr);

    DBG(SMC_DEBUG_MISC, "vmm_device_tree_regmap success at address 0x%02X\n", addr);

#ifdef CONFIG_ARCH_PXA
    {
        struct smc_local *lp = netdev_private(ndev);
        lp->device           = &pdev->dev;
        lp->physaddr         = res->start;
    }
#endif

    ret = smc_probe(ndev, addr, irq_flags);

    if (ret != 0) {
        goto out_iounmap;
    }

#if 0
    smc_request_datacs(pdev, ndev);
#endif
    return 0;

out_iounmap:
    platform_set_drvdata(pdev, NULL);
#if 0
    iounmap(addr);
#endif
out_release_attrib:
#if 0
    smc_release_attrib(pdev, ndev);
#endif
out_release_io:
#if 0
    release_mem_region(res->start, SMC_IO_EXTENT);
#endif
out_free_netdev:
    free_netdev(ndev);
out:
    printk("%s: not found (%d).\n", CARDNAME, ret);

    return ret;
}


/**
 * @brief 基于设备树的 SMC91x 驱动移除函数
 *
 * @details 从 dev->private 取回网络设备；存在时注销网络设备，释放私有数据和
 *          网络设备内存，并清空 dev->private。
 *
 * @param[in] dev 要移除的 vmm 设备
 *
 * @return netdev_unregister 的结果，无设备时返回 VMM_OK
 *
 * @note 属代码现状，本批仅登记不改：本路径未调用 free_irq、未关闭控制器、
 *       也未解除 regmap 映射，与 smc_drv_probe 的申请动作不对称。
 */


static int smc_drv_remove(vmm_device_t *dev)
{
    int                rc   = VMM_OK;
    struct net_device *ndev = (struct net_device *)dev->private;

    if (ndev) {
        rc = netdev_unregister(ndev);
        vmm_free(ndev->private);
        vmm_free(ndev);
        dev->private = NULL;
    }

    return rc;
}

static struct vmm_device_tree_nodeid smc_devid_table[] = {
    {.compatible = "smc91x"},
    {/* end of list */},
};

static vmm_driver_t smc_driver = {
    .name        = "smc_driver",
    .match_table = smc_devid_table,
    .probe       = smc_drv_probe,
    .remove      = smc_drv_remove,
};


/**
 * @brief 注册 SMC91x vmm 驱动
 *
 * @details 调用 vmm_device_driver_register_driver 注册 smc_driver，匹配表为
 *          compatible 等于 smc91x 的设备树节点。
 *
 * @return 驱动注册结果
 */


static int __init smc91x_driver_init(void)
{
    return vmm_device_driver_register_driver(&smc_driver);
}


/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */












static void __exit smc91x_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&smc_driver);
}

#define MODULE_DESC      "SMC91x Ethernet Driver"
#define MODULE_AUTHOR    "Pranav Sawargaonkar"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT      smc91x_driver_init
#define MODULE_EXIT      smc91x_driver_exit

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
