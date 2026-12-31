/**
 * Copyright (c) 2012 Pranav Sawargaonkar.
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
 * @file smc911x.c
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief Driver for SMSC's LAN911{5,6,7,8} single-chip Ethernet devices.
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/net/smc911x.c
 *
 * Copyright (C) 2005 Sensoria Corp
 *
 * The original code is licensed under the GPL.
 */

#include <smc911x.h>
#include <vmm_modules.h>

#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/printk.h>
#include <linux/skbuff.h>
#include <linux/types.h>

#define MODULE_DESC      "SMC911x Ethernet Driver"
#define MODULE_AUTHOR    "Pranav Sawargaonkar"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT      smc911x_driver_init
#define MODULE_EXIT      smc911x_driver_exit

static const char version[] = "smc911x.c: v1.0 04-16-2005 by Dustin McIntire <dustin@sensoria.com>\n";

/* Debugging options */
#define ENABLE_SMC_DEBUG_RX   0
#define ENABLE_SMC_DEBUG_TX   0
#define ENABLE_SMC_DEBUG_DMA  0
#define ENABLE_SMC_DEBUG_PKTS 0
#define ENABLE_SMC_DEBUG_MISC 0
#define ENABLE_SMC_DEBUG_FUNC 0

#define SMC_DEBUG_RX          ((ENABLE_SMC_DEBUG_RX ? 1 : 0) << 0)
#define SMC_DEBUG_TX          ((ENABLE_SMC_DEBUG_TX ? 1 : 0) << 1)
#define SMC_DEBUG_DMA         ((ENABLE_SMC_DEBUG_DMA ? 1 : 0) << 2)
#define SMC_DEBUG_PKTS        ((ENABLE_SMC_DEBUG_PKTS ? 1 : 0) << 3)
#define SMC_DEBUG_MISC        ((ENABLE_SMC_DEBUG_MISC ? 1 : 0) << 4)
#define SMC_DEBUG_FUNC        ((ENABLE_SMC_DEBUG_FUNC ? 1 : 0) << 5)

#ifndef SMC_DEBUG
#define SMC_DEBUG (SMC_DEBUG_RX | SMC_DEBUG_TX | SMC_DEBUG_DMA | SMC_DEBUG_PKTS | SMC_DEBUG_MISC | SMC_DEBUG_FUNC)
#endif

/*
 * Transmit timeout, default 5 seconds.
 */
static int tx_fifo_kb = 8;

/*
 * The internal workings of the driver.  If you are changing anything
 * here with the SMC stuff, you should have the datasheet and know
 * what you are doing.
 */
#define CARDNAME   "smc911x"

/*
 * Use power-down feature of the chip
 */
#define POWER_DOWN 1

#if SMC_DEBUG > 0
#define DBG(n, args...)                                                                                                                              \
    do {                                                                                                                                             \
        if (SMC_DEBUG & (n))                                                                                                                         \
            printk(args);                                                                                                                            \
    } while (0)

#define PRINTK(args...) printk(args)
#else
#define DBG(n, args...)                                                                                                                              \
    do {                                                                                                                                             \
    } while (0)
#define PRINTK(args...) printk(KERN_DEBUG args)
#endif

#if SMC_DEBUG_PKTS > 0

/**
 * @brief 以十六进制成对打印数据包内容（调试用，未编译）
 *
 * @details 仅在 SMC_DEBUG_PKTS 大于 0 时编译，本文件该宏恒为 0，因此当前
 *          不参与构建。逻辑为：每行 8 对、共 16 字节，先打印 length / 16
 *          个整行，再打印剩余 length % 16 字节按 2 字节成对的内容，每行以
 *          换行结束；剩余奇数字节中最后一个字节不会被打印。
 *
 * @param[in] buf 待打印的数据缓冲区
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
        uint32_t __mask;                                                                                                                             \
        __mask = SMC_GET_INT_EN((lp));                                                                                                               \
        __mask |= (x);                                                                                                                               \
        SMC_SET_INT_EN((lp), __mask);                                                                                                                \
    } while (0)

/* this disables an interrupt from the interrupt mask register */
#define SMC_DISABLE_INT(lp, x)                                                                                                                       \
    do {                                                                                                                                             \
        uint32_t __mask;                                                                                                                             \
        __mask = SMC_GET_INT_EN((lp));                                                                                                               \
        __mask &= ~(x);                                                                                                                              \
        SMC_SET_INT_EN((lp), __mask);                                                                                                                \
    } while (0)


/**
 * @brief 软复位 SMC911x 控制器并恢复默认配置
 *
 * @details 先读 PMT_CTRL，若 READY 位为 0 则写 BYTE_TEST 退出掉电状态，
 *          最多轮询 10 次、每次间隔 10 微秒等待就绪，超时打印并返回。
 *          随后在锁内关闭全部中断，向 HW_CFG 写 HW_CFG_SRST_ 触发软复位，
 *          每次轮询 10 次等待 SRST 自清；若检测到 SRST_TO 则打印并重试
 *          一轮。接着等待 EEPROM 控制器空闲（最多 1000 次、每次 10 微秒），
 *          清中断使能与全部中断状态，重设 TX FIFO 大小、流控暂停时间、
 *          AFC 参数与 GPIO/LED 配置，并配置 IRQ 为边沿触发、推挽输出，
 *          最后按设备树配置决定中断极性。若存在待发送 skb，则释放并累计
 *          发送错误与中止错误。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_reset(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              reg, timeout = 0, resets = 1, irq_cfg;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    /*   Take out of PM setting first */
    if ((SMC_GET_PMT_CTRL(lp) & PMT_CTRL_READY_) == 0) {
        /* Write to the bytetest will take out of powerdown */
        SMC_SET_BYTE_TEST(lp, 0);
        timeout = 10;

        do {
            udelay(10);
            reg = SMC_GET_PMT_CTRL(lp) & PMT_CTRL_READY_;
        } while (--timeout && !reg);

        if (timeout == 0) {
            PRINTK("%s: smc911x_reset timeout waiting for PM restore\n", dev->name);
            return;
        }
    }

    /* Disable all interrupts */
    spin_lock_irq_save(&lp->lock, flags);
    SMC_SET_INT_EN(lp, 0);
    spin_unlock_irq_restore(&lp->lock, flags);

    while (resets--) {
        SMC_SET_HW_CFG(lp, HW_CFG_SRST_);
        timeout = 10;

        do {
            udelay(10);
            reg = SMC_GET_HW_CFG(lp);

            /* If chip indicates reset timeout then try again */
            if (reg & HW_CFG_SRST_TO_) {
                PRINTK("%s: chip reset timeout, retrying...\n", dev->name);
                resets++;
                break;
            }
        } while (--timeout && (reg & HW_CFG_SRST_));
    }

    if (timeout == 0) {
        PRINTK("%s: smc911x_reset timeout waiting for reset\n", dev->name);
        return;
    }

    /* make sure EEPROM has finished loading before setting GPIO_CFG */
    timeout = 1000;

    while (--timeout && (SMC_GET_E2P_CMD(lp) & E2P_CMD_EPC_BUSY_)) {
        udelay(10);
    }

    if (timeout == 0) {
        PRINTK("%s: smc911x_reset timeout waiting for EEPROM busy\n", dev->name);
        return;
    }

    /* Initialize interrupts */
    SMC_SET_INT_EN(lp, 0);
    SMC_ACK_INT(lp, -1);

    /* Reset the FIFO level and flow control settings */
    SMC_SET_HW_CFG(lp, (lp->tx_fifo_kb & 0xF) << 16);
    // TODO: Figure out what appropriate pause time is
    SMC_SET_FLOW(lp, FLOW_FCPT_ | FLOW_FCEN_);
    SMC_SET_AFC_CFG(lp, lp->afc_cfg);

    /* Set to LED outputs */
    SMC_SET_GPIO_CFG(lp, 0x70070000);

    /*
     * Deassert IRQ for 1*10us for edge type interrupts
     * and drive IRQ pin push-pull
     */
    irq_cfg = (1 << 24) | INT_CFG_IRQ_EN_ | INT_CFG_IRQ_TYPE_;
#ifdef SMC_DYNAMIC_BUS_CONFIG

    if (lp->cfg.irq_polarity) {
        irq_cfg |= INT_CFG_IRQ_POL_;
    }

#endif
    SMC_SET_IRQ_CFG(lp, irq_cfg);

    /* clear anything saved */
    if (lp->pending_tx_skb != NULL) {
        dev_kfree_skb(lp->pending_tx_skb);
        lp->pending_tx_skb = NULL;
        dev->stats.tx_errors++;
        dev->stats.tx_aborted_errors++;
    }
}


/**
 * @brief 使能控制器的发送、接收与中断
 *
 * @details 在关中断的自旋锁内先把 dev_addr 写入 MAC 地址寄存器；随后
 *          保留 HW_CFG 中的 TX FIFO 大小并置 SF 位，设置 TX 数据 FIFO
 *          可用阈值 0xFF、状态 FIFO 阈值 64、通用定时器 10000；置 MAC_CR
 *          的 TXEN 与 HBDIS，打开 TX_CFG 的 TX_ON；RX_CFG 设置 2 字节
 *          起始偏移；再置 MAC_CR 的 RXEN（若原本已使能仅打印调试信息），
 *          设置 RX 状态 FIFO 阈值为每包一次中断；最后按芯片修订版本选择
 *          RDFL 或 RDFO 中断，连同 TDFA、TSFL、RSFL、GPT、RXDFH、RXE、
 *          PHY 中断一起使能。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_enable(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    unsigned              mask, cfg, cr;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);

    SMC_SET_MAC_ADDR(lp, dev->dev_addr);

    /* Enable TX */
    cfg = SMC_GET_HW_CFG(lp);
    cfg &= HW_CFG_TX_FIF_SZ_ | 0xFFF;
    cfg |= HW_CFG_SF_;
    SMC_SET_HW_CFG(lp, cfg);
    SMC_SET_FIFO_TDA(lp, 0xFF);
    /* Update TX stats on every 64 packets received or every 1 sec */
    SMC_SET_FIFO_TSL(lp, 64);
    SMC_SET_GPT_CFG(lp, GPT_CFG_TIMER_EN_ | 10000);

    SMC_GET_MAC_CR(lp, cr);
    cr |= MAC_CR_TXEN_ | MAC_CR_HBDIS_;
    SMC_SET_MAC_CR(lp, cr);
    SMC_SET_TX_CFG(lp, TX_CFG_TX_ON_);

    /* Add 2 byte padding to start of packets */
    SMC_SET_RX_CFG(lp, (2 << 8) & RX_CFG_RXDOFF_);

    /* Turn on receiver and enable RX */
    if (cr & MAC_CR_RXEN_) {
        DBG(SMC_DEBUG_RX, "%s: Receiver already enabled\n", dev->name);
    }

    SMC_SET_MAC_CR(lp, cr | MAC_CR_RXEN_);

    /* Interrupt on every received packet */
    SMC_SET_FIFO_RSA(lp, 0x01);
    SMC_SET_FIFO_RSL(lp, 0x00);

    /* now, enable interrupts */
    mask = INT_EN_TDFA_EN_ | INT_EN_TSFL_EN_ | INT_EN_RSFL_EN_ | INT_EN_GPT_INT_EN_ | INT_EN_RXDFH_INT_EN_ | INT_EN_RXE_EN_ | INT_EN_PHY_INT_EN_;

    if (IS_REV_A(lp->revision)) {
        mask |= INT_EN_RDFL_EN_;
    } else {
        mask |= INT_EN_RDFO_EN_;
    }

    SMC_ENABLE_INT(lp, mask);

    spin_unlock_irq_restore(&lp->lock, flags);
}


/**
 * @brief 关闭控制器中断与收发
 *
 * @details 先向 INT_EN 写 0 关闭全部中断，再在关中断的自旋锁内清除
 *          MAC_CR 的 TXEN、RXEN 与 HBDIS 位，并向 TX_CFG 写
 *          TX_CFG_STOP_TX_ 停止发送。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_shutdown(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    unsigned              cr;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", CARDNAME, __func__);

    /* Disable IRQ's */
    SMC_SET_INT_EN(lp, 0);

    /* Turn of Rx and TX */
    spin_lock_irq_save(&lp->lock, flags);
    SMC_GET_MAC_CR(lp, cr);
    cr &= ~(MAC_CR_TXEN_ | MAC_CR_RXEN_ | MAC_CR_HBDIS_);
    SMC_SET_MAC_CR(lp, cr);
    SMC_SET_TX_CFG(lp, TX_CFG_STOP_TX_);
    spin_unlock_irq_restore(&lp->lock, flags);
}


/**
 * @brief 丢弃 RX FIFO 中的坏包
 *
 * @details 读取 RX_FIFO_INF 的低 16 位得到已用空间。若不超过 4 则按该
 *          数值循环读取 RX FIFO 手工清空；否则置 RX_DP_CTRL 的快进位，
 *          最多轮询 50 次、每次间隔 10 微秒等待其自清，超时打印提示。
 *          读取长度与实际的字/字节单位并不一致，属于沿用上游的写法。
 *
 * @param[in] dev 网络设备
 */


static inline void smc911x_drop_pkt(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              fifo_count, timeout, reg;

    DBG(SMC_DEBUG_FUNC | SMC_DEBUG_RX, "%s: --> %s\n", CARDNAME, __func__);
    fifo_count = SMC_GET_RX_FIFO_INF(lp) & 0xFFFF;

    if (fifo_count <= 4) {
        /* Manually dump the packet data */
        while (fifo_count--) {
            SMC_GET_RX_FIFO(lp);
        }
    } else {
        /* Fast forward through the bad packet */
        SMC_SET_RX_DP_CTRL(lp, RX_DP_CTRL_FFWD_BUSY_);
        timeout = 50;

        do {
            udelay(10);
            reg = SMC_GET_RX_DP_CTRL(lp) & RX_DP_CTRL_FFWD_BUSY_;
        } while (--timeout && reg);

        if (timeout == 0) {
            PRINTK("%s: timeout waiting for RX fast forward\n", dev->name);
        }
    }
}


/**
 * @brief 从 RX 状态 FIFO 取出一帧并上交协议栈
 *
 * @details 调用方需已持有 lp->lock。先读 RX 状态字，取 bit16 至 bit29
 *          作为帧长；若 ES 错误位置起，则累加 rx_errors，并按 CRC 错误或
 *          长度错误、组播分别统计，然后调用 smc911x_drop_pkt() 丢弃数据。
 *          否则分配 pkt_len + 32 的 skb，失败时计 rx_dropped、丢包并返回。
 *          成功时记录分配前的数据指针，skb_reserve(2)、skb_put(pkt_len - 4)；
 *          启用 DMA 时下调 RX 状态 FIFO 阈值、把 RX_CFG 设为 16 字节对齐、
 *          记录当前 skb 并置 rxdma_active，再按 16 字节向上取整启动 DMA，
 *          收包工作交由 DMA 中断完成；未启用 DMA 时按 4 字节对齐配置
 *          RX_CFG，直接读取 pkt_len + 2 + 3 字节，打印后调用 netif_rx()
 *          上交并累计 rx_packets 与 rx_bytes。
 *
 * @param[in] dev 网络设备
 */

static inline void smc911x_rcv(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              pkt_len, status;
    struct sk_buff       *skb;
    unsigned char        *data;

    DBG(SMC_DEBUG_FUNC | SMC_DEBUG_RX, "%s: --> %s\n", dev->name, __func__);
    status = SMC_GET_RX_STS_FIFO(lp);
    DBG(SMC_DEBUG_RX, "%s: Rx pkt len %d status 0x%08x \n", dev->name, (status & 0x3fff0000) >> 16, status & 0xc000ffff);
    pkt_len = (status & RX_STS_PKT_LEN_) >> 16;

    if (status & RX_STS_ES_) {
        /* Deal with a bad packet */
        dev->stats.rx_errors++;

        if (status & RX_STS_CRC_ERR_) {
            dev->stats.rx_crc_errors++;
        } else {
            if (status & RX_STS_LEN_ERR_) {
                dev->stats.rx_length_errors++;
            }

            if (status & RX_STS_MCAST_) {
                dev->stats.multicast++;
            }
        }

        /* Remove the bad packet data from the RX FIFO */
        smc911x_drop_pkt(dev);
    } else {
        /* Receive a valid packet */
        /* Alloc a buffer with extra room for DMA alignment */
        skb = dev_alloc_skb(pkt_len + 32);

        if (unlikely(skb == NULL)) {
            PRINTK("%s: Low memory, rcvd packet dropped.\n", dev->name);
            dev->stats.rx_dropped++;
            smc911x_drop_pkt(dev);
            return;
        }

        /* Align IP header to 32 bits
         * Note that the device is configured to add a 2
         * byte padding to the packet start, so we really
         * want to write to the orignal data pointer */
        data = (unsigned char *)skb_data(skb);
        skb_reserve(skb, 2);
        skb_put(skb, pkt_len - 4);
#ifdef SMC_USE_DMA
        {
            uint32_t fifo;
            /* Lower the FIFO threshold if possible */
            fifo = SMC_GET_FIFO_INT(lp);

            if (fifo & 0xFF) {
                fifo--;
            }

            DBG(SMC_DEBUG_RX, "%s: Setting RX stat FIFO threshold to %d\n", dev->name, fifo & 0xff);
            SMC_SET_FIFO_INT(lp, fifo);
            /* Setup RX DMA */
            SMC_SET_RX_CFG(lp, RX_CFG_RX_END_ALGN16_ | ((2 << 8) & RX_CFG_RXDOFF_));
            lp->rxdma_active   = 1;
            lp->current_rx_skb = skb;
            SMC_PULL_DATA(lp, data, (pkt_len + 2 + 15) & ~15);
            /* Packet processing deferred to DMA RX interrupt */
        }
#else
        SMC_SET_RX_CFG(lp, RX_CFG_RX_END_ALGN4_ | ((2 << 8) & RX_CFG_RXDOFF_));
        SMC_PULL_DATA(lp, data, pkt_len + 2 + 3);

        DBG(SMC_DEBUG_PKTS, "%s: Received packet\n", dev->name);
        PRINT_PKT(data, ((pkt_len - 4) <= 64) ? pkt_len - 4 : 64);
        // Fixme: skb->protocol = eth_type_trans(skb, dev);
        netif_rx(skb, dev);
        dev->stats.rx_packets++;
        dev->stats.rx_bytes += pkt_len - 4;
#endif
    }
}


/**
 * @brief 把待发送 skb 写入 TX FIFO
 *
 * @details 断言 pending_tx_skb 非空后取出并清空该指针。根据是否启用 DMA
 *          计算缓冲区起始地址与按 16 字节或 4 字节向上取整的长度，并组装
 *          命令字 A（对齐方式、起始偏移、首段/末段标志与包长）和命令字 B
 *          （高 16 位为包长标签，低 11 位为长度）。两个命令字依次写入
 *          TX FIFO 后，把数据推入 FIFO；DMA 模式下保留 skb 由完成中断释放，
 *          非 DMA 模式立即释放。若未处于限流状态则唤醒发送队列，最后使能
 *          TDFA 与 TSFL 中断。
 *
 * @param[in] dev 网络设备
 *
 * @note 计算 buf 与 len 时把 skb_data() 返回的指针强制转换为 uint32_t 再
 *       掩码，在 64 位地址空间上会截断高位，导致访问错误的缓冲区。属代码
 *       现状，本批仅登记不改。
 */

static void smc911x_hardware_send_pkt(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    struct sk_buff       *skb;
    uint32_t              cmdA, cmdB, len;
    unsigned char        *buf;

    DBG(SMC_DEBUG_FUNC | SMC_DEBUG_TX, "%s: --> %s\n", dev->name, __func__);
    BUG_ON(lp->pending_tx_skb == NULL);

    skb                = lp->pending_tx_skb;
    lp->pending_tx_skb = NULL;

    /* cmdA {25:24] data alignment [20:16] start offset [10:0] buffer length */
    /* cmdB {31:16] pkt tag [10:0] length */
#ifdef SMC_USE_DMA
    /* 16 byte buffer alignment mode */
    buf  = (char *)((uint32_t)(skb_data(skb)) & ~0xF);
    len  = (skb_len(skb) + 0xF + ((uint32_t)skb_data(skb) & 0xF)) & ~0xF;
    cmdA = (1 << 24) | (((uint32_t)skb_data(skb) & 0xF) << 16) | TX_CMD_A_INT_FIRST_SEG_ | TX_CMD_A_INT_LAST_SEG_ | skb_len(skb);

#else
    buf  = (unsigned char *)((uint32_t)skb_data(skb) & ~0x3);
    len  = (skb_len(skb) + 3 + ((uint32_t)skb_data(skb) & 3)) & ~0x3;
    cmdA = (((uint32_t)skb_data(skb) & 0x3) << 16) | TX_CMD_A_INT_FIRST_SEG_ | TX_CMD_A_INT_LAST_SEG_ | skb_len(skb);

#endif
    /* tag is packet length so we can use this in stats update later */
    cmdB = (skb_len(skb) << 16) | (skb_len(skb) & 0x7FF);

    DBG(SMC_DEBUG_TX, "%s: TX PKT LENGTH 0x%04x (%d) BUF 0x%p CMDA 0x%08x CMDB 0x%08x\n", dev->name, len, len, buf, cmdA, cmdB);
    SMC_SET_TX_FIFO(lp, cmdA);
    SMC_SET_TX_FIFO(lp, cmdB);

    DBG(SMC_DEBUG_PKTS, "%s: Transmitted packet\n", dev->name);
    PRINT_PKT(buf, len <= 64 ? len : 64);

    /* Send pkt via PIO or DMA */
#ifdef SMC_USE_DMA
    lp->current_tx_skb = skb;
    SMC_PUSH_DATA(lp, buf, len);
    /* DMA complete IRQ will free buffer and set jiffies */
#else
    SMC_PUSH_DATA(lp, buf, len);

    dev_kfree_skb(skb);
#endif

    if (!lp->tx_throttle) {
        netif_wake_queue(dev);
    }

    SMC_ENABLE_INT(lp, INT_EN_TDFA_EN_ | INT_EN_TSFL_EN_);
}


/**
 * @brief 发送入口，按 TX FIFO 余量决定立即发送、延迟或丢弃
 *
 * @details 在关中断的自旋锁内读取 TX FIFO 空闲空间。空间小于等于低水位
 *          （1536 * 2 字节）时把 TDA 阈值降为低水位除以 64，置 tx_throttle
 *          并停止发送队列。若空闲空间不足以容纳包长加 38 字节开销，则打印
 *          提示、累计 tx_errors 与 tx_dropped、解锁并释放 skb，仍返回
 *          VMM_OK。启用 DMA 且上一次 DMA 尚未结束时，把 skb 存入
 *          pending_tx_skb、停止队列后返回；否则置 txdma_active。最后把 skb
 *          记为待发送并调用 smc911x_hardware_send_pkt()，解锁后返回 VMM_OK。
 *
 * @param[in] skb 待发送的数据包
 * @param[in] dev 网络设备
 *
 * @return 恒返回 VMM_OK（0），丢弃或延迟的包也视为已被驱动接管
 */

static int smc911x_hard_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              free;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC | SMC_DEBUG_TX, "%s: --> %s\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);

    BUG_ON(lp->pending_tx_skb != NULL);

    free = SMC_GET_TX_FIFO_INF(lp) & TX_FIFO_INF_TDFREE_;
    DBG(SMC_DEBUG_TX, "%s: TX free space %d\n", dev->name, free);

    /* Turn off the flow when running out of space in FIFO */
    if (free <= SMC911X_TX_FIFO_LOW_THRESHOLD) {
        DBG(SMC_DEBUG_TX, "%s: Disabling data flow due to low FIFO space (%d)\n", dev->name, free);
        /* Reenable when at least 1 packet of size MTU present */
        SMC_SET_FIFO_TDA(lp, (SMC911X_TX_FIFO_LOW_THRESHOLD) / 64);
        lp->tx_throttle = 1;
        netif_stop_queue(dev);
    }

    /* Drop packets when we run out of space in TX FIFO
     * Account for overhead required for:
     *
     *    Tx command words           8 bytes
     *    Start offset               15 bytes
     *    End padding                15 bytes
     */
    if (unlikely(free < (skb_len(skb) + 8 + 15 + 15))) {
        printk("%s: No Tx free space %d < %d\n", dev->name, free, skb_len(skb));
        lp->pending_tx_skb = NULL;
        dev->stats.tx_errors++;
        dev->stats.tx_dropped++;
        spin_unlock_irq_restore(&lp->lock, flags);
        dev_kfree_skb(skb);
        return VMM_OK;
    }

#ifdef SMC_USE_DMA
    {
        /* If the DMA is already running then defer this packet Tx until
         * the DMA IRQ starts it
         */
        if (lp->txdma_active) {
            DBG(SMC_DEBUG_TX | SMC_DEBUG_DMA, "%s: Tx DMA running, deferring packet\n", dev->name);
            lp->pending_tx_skb = skb;
            netif_stop_queue(dev);
            spin_unlock_irq_restore(&lp->lock, flags);
            return VMM_OK;  // return NETDEV_TX_OK;
        } else {
            DBG(SMC_DEBUG_TX | SMC_DEBUG_DMA, "%s: Activating Tx DMA\n", dev->name);
            lp->txdma_active = 1;
        }
    }
#endif
    lp->pending_tx_skb = skb;
    smc911x_hardware_send_pkt(dev);
    spin_unlock_irq_restore(&lp->lock, flags);

    return VMM_OK;  // return NETDEV_TX_OK;
}


/**
 * @brief 收集 TX 状态 FIFO 中的发送结果并更新统计
 *
 * @details 只要 TX 状态 FIFO 非空就逐个读出状态字：tx_packets 加 1，
 *          tx_bytes 累加状态字高 16 位保存的包长标签。错误位置起时，若并非
 *          全双工下的载波丢失则累加 tx_errors；MANY_COLL 置起时碰撞计数
 *          加 16 并累加中止错误，否则按碰撞计数位累加；半双工下出现
 *          LOC 或 NO_CARR 时累加载波错误；LATE_COLL 置起时碰撞与中止错误
 *          各加 1。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_tx(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              tx_status;

    DBG(SMC_DEBUG_FUNC | SMC_DEBUG_TX, "%s: --> %s\n", dev->name, __func__);

    /* Collect the TX status */
    while (((SMC_GET_TX_FIFO_INF(lp) & TX_FIFO_INF_TSUSED_) >> 16) != 0) {
        DBG(SMC_DEBUG_TX, "%s: Tx stat FIFO used 0x%04x\n", dev->name, (SMC_GET_TX_FIFO_INF(lp) & TX_FIFO_INF_TSUSED_) >> 16);
        tx_status = SMC_GET_TX_STS_FIFO(lp);
        dev->stats.tx_packets++;
        dev->stats.tx_bytes += tx_status >> 16;
        DBG(SMC_DEBUG_TX, "%s: Tx FIFO tag 0x%04x status 0x%04x\n", dev->name, (tx_status & 0xffff0000) >> 16, tx_status & 0x0000ffff);

        /* count Tx errors, but ignore lost carrier errors when in
         * full-duplex mode */
        if ((tx_status & TX_STS_ES_) && !(lp->ctl_rfduplx && !(tx_status & 0x00000306))) {
            dev->stats.tx_errors++;
        }

        if (tx_status & TX_STS_MANY_COLL_) {
            dev->stats.collisions += 16;
            dev->stats.tx_aborted_errors++;
        } else {
            dev->stats.collisions += (tx_status & TX_STS_COLL_CNT_) >> 3;
        }

        /* carrier error only has meaning for half-duplex communication */
        if ((tx_status & (TX_STS_LOC_ | TX_STS_NO_CARR_)) && !lp->ctl_rfduplx) {
            dev->stats.tx_carrier_errors++;
        }

        if (tx_status & TX_STS_LATE_COLL_) {
            dev->stats.collisions++;
            dev->stats.tx_aborted_errors++;
        }
    }
}

/*---PHY CONTROL AND CONFIGURATION-----------------------------------------*/

/**
 * @brief 通过 MII 管理接口读取 PHY 寄存器
 *
 * @details 调用 SMC_GET_MII() 完成忙等待、发起读命令并取回数据，调试
 *          输出地址、寄存器号与读到的值。
 *
 * @param[in] dev 网络设备
 * @param[in] phyaddr PHY 地址
 * @param[in] phyreg PHY 寄存器号
 *
 * @return 读到的 16 位寄存器值（以 int 返回）
 */


static int smc911x_phy_read(struct net_device *dev, int phyaddr, int phyreg)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              phydata;

    SMC_GET_MII(lp, phyreg, phyaddr, phydata);

    DBG(SMC_DEBUG_MISC, "%s: phyaddr=0x%x, phyreg=0x%02x, phydata=0x%04x\n", __func__, phyaddr, phyreg, phydata);
    return phydata;
}


/**
 * @brief 通过 MII 管理接口写入 PHY 寄存器
 *
 * @details 先打印调试信息，再调用 SMC_SET_MII() 写数据寄存器并发出写命令，
 *          内部会等待 MII 忙位清除。
 *
 * @param[in] dev 网络设备
 * @param[in] phyaddr PHY 地址
 * @param[in] phyreg PHY 寄存器号
 * @param[in] phydata 待写入的 16 位值
 */

static void smc911x_phy_write(struct net_device *dev, int phyaddr, int phyreg, int phydata)
{
    struct smc911x_local *lp = netdev_private(dev);

    DBG(SMC_DEBUG_MISC, "%s: phyaddr=0x%x, phyreg=0x%x, phydata=0x%x\n", __func__, phyaddr, phyreg, phydata);

    SMC_SET_MII(lp, phyreg, phyaddr, phydata);
}


/**
 * @brief 探测并记录 PHY 地址与型号
 *
 * @details 先把 phy_type 清 0。对 9115、9117、9215、9217，若 HW_CFG 报告
 *          检测到外部 PHY，则依次关闭 PHY 时钟、使能外部 PHY、切换时钟源
 *          并使能 SMI，然后在地址 1 至 31 中扫描：ID1、ID2 均不是 0x0000、
 *          0xffff、0x8000 即视为有效，保存地址与拼接后的型号并跳出。未找到
 *          外部 PHY 时落入 default 分支，固定使用地址 1 作为内部 PHY 并读取
 *          其 ID。扫描长度依赖 phyaddr 的最终值判断是否找到。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_phy_detect(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   phyaddr;
    uint32_t              cfg, id1, id2;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    lp->phy_type = 0;

    /*
     * Scan all 32 PHY addresses if necessary, starting at
     * PHY#1 to PHY#31, and then PHY#0 last.
     */
    switch (lp->version) {
        case CHIP_9115:
        case CHIP_9117:
        case CHIP_9215:
        case CHIP_9217:
            cfg = SMC_GET_HW_CFG(lp);

            if (cfg & HW_CFG_EXT_PHY_DET_) {
                cfg &= ~HW_CFG_PHY_CLK_SEL_;
                cfg |= HW_CFG_PHY_CLK_SEL_CLK_DIS_;
                SMC_SET_HW_CFG(lp, cfg);
                udelay(10); /* Wait for clocks to stop */

                cfg |= HW_CFG_EXT_PHY_EN_;
                SMC_SET_HW_CFG(lp, cfg);
                udelay(10); /* Wait for clocks to stop */

                cfg &= ~HW_CFG_PHY_CLK_SEL_;
                cfg |= HW_CFG_PHY_CLK_SEL_EXT_PHY_;
                SMC_SET_HW_CFG(lp, cfg);
                udelay(10); /* Wait for clocks to stop */

                cfg |= HW_CFG_SMI_SEL_;
                SMC_SET_HW_CFG(lp, cfg);

                for (phyaddr = 1; phyaddr < 32; ++phyaddr) {

                    /* Read the PHY identifiers */
                    SMC_GET_PHY_ID1(lp, phyaddr & 31, id1);
                    SMC_GET_PHY_ID2(lp, phyaddr & 31, id2);

                    /* Make sure it is a valid identifier */
                    if (id1 != 0x0000 && id1 != 0xffff && id1 != 0x8000 && id2 != 0x0000 && id2 != 0xffff && id2 != 0x8000) {
                        /* Save the PHY's address */
                        lp->mii.phy_id = phyaddr & 31;
                        lp->phy_type   = id1 << 16 | id2;
                        break;
                    }
                }

                if (phyaddr < 32) {
                    /* Found an external PHY */
                    break;
                }
            }

        default:
            /* Internal media only */
            SMC_GET_PHY_ID1(lp, 1, id1);
            SMC_GET_PHY_ID2(lp, 1, id2);
            /* Save the PHY's address */
            lp->mii.phy_id = 1;
            lp->phy_type   = id1 << 16 | id2;
    }

    DBG(SMC_DEBUG_MISC, "%s: phy_id1=0x%x, phy_id2=0x%x phyaddr=0x%d\n", dev->name, id1, id2, lp->mii.phy_id);
}


/**
 * @brief 按用户指定的速率与双工固定配置 PHY
 *
 * @details 读 BMCR 并置 BMCR_PDOWN 使链路进入禁用状态，清除
 *          BMCR_ANENABLE 关闭自协商，按 lp->ctl_rfduplx 与 lp->ctl_rspeed
 *          设置全双工与 100Mbps 位后写回；随后清除 BMCR_PDOWN 再写一次，
 *          使新配置生效。
 *
 * @param[in] dev 网络设备
 *
 * @return 恒返回 1
 */

static int smc911x_phy_fixed(struct net_device *dev)
{
    struct smc911x_local *lp      = netdev_private(dev);
    int                   phyaddr = lp->mii.phy_id;
    int                   bmcr;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    /* Enter Link Disable state */
    SMC_GET_PHY_BMCR(lp, phyaddr, bmcr);
    bmcr |= BMCR_PDOWN;
    SMC_SET_PHY_BMCR(lp, phyaddr, bmcr);

    /*
     * Set our fixed capabilities
     * Disable auto-negotiation
     */
    bmcr &= ~BMCR_ANENABLE;

    if (lp->ctl_rfduplx) {
        bmcr |= BMCR_FULLDPLX;
    }

    if (lp->ctl_rspeed == 100) {
        bmcr |= BMCR_SPEED100;
    }

    /* Write our capabilities to the phy control register */
    SMC_SET_PHY_BMCR(lp, phyaddr, bmcr);

    /* Re-Configure the Receive/Phy Control register */
    bmcr &= ~BMCR_PDOWN;
    SMC_SET_PHY_BMCR(lp, phyaddr, bmcr);

    return 1;
}


/**
 * @brief 复位 PHY 并等待完成
 *
 * @details 在锁内读 PMT_CTRL，清除 0xfffff030 后置 PHY_RST 位写回并解锁。
 *          最多等待两轮，每轮睡眠 50 毫秒后在锁内读取 PMT_CTRL，若 PHY_RST
 *          已自清则再延时 500 微秒并结束。
 *
 * @param[in] dev 网络设备
 * @param[in] phy PHY 地址（本函数实际未使用）
 *
 * @return 返回 PMT_CTRL 中 PHY_RST 位的值，0 表示复位完成，非 0 表示超时
 */

static int smc911x_phy_reset(struct net_device *dev, int phy)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   timeout;
    uint64_t              flags;
    uint32_t              reg;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s()\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);
    reg = SMC_GET_PMT_CTRL(lp);
    reg &= ~0xfffff030;
    reg |= PMT_CTRL_PHY_RST_;
    SMC_SET_PMT_CTRL(lp, reg);
    spin_unlock_irq_restore(&lp->lock, flags);

    for (timeout = 2; timeout; timeout--) {
        msleep(50);
        spin_lock_irq_save(&lp->lock, flags);
        reg = SMC_GET_PMT_CTRL(lp);
        spin_unlock_irq_restore(&lp->lock, flags);

        if (!(reg & PMT_CTRL_PHY_RST_)) {
            /* extra delay required because the phy may
             * not be completed with its reset
             * when PHY_BCR_RESET_ is cleared. 256us
             * should suffice, but use 500us to be safe
             */
            udelay(500);
            break;
        }
    }

    return reg & PMT_CTRL_PHY_RST_;
}


/**
 * @brief 将 PHY 置于掉电状态
 *
 * @details 读取指定 PHY 的 BMCR，置起 BMCR_PDOWN 后写回。
 *
 * @param[in] dev 网络设备
 * @param[in] phy PHY 地址
 */

static void smc911x_phy_powerdown(struct net_device *dev, int phy)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              bmcr;

    /* Enter Link Disable state */
    SMC_GET_PHY_BMCR(lp, phy, bmcr);
    bmcr |= BMCR_PDOWN;
    SMC_SET_PHY_BMCR(lp, phy, bmcr);
}


/**
 * @brief 检查链路状态并在双工变化时同步 PHY 与 MAC
 *
 * @details 调用 mii_check_media()，若返回非 0 表示双工状态发生变化：
 *          读取 BMCR 与 MAC_CR，全双工时置 BMCR_FULLDPLX 与 MAC_CR_RCVOWN，
 *          半双工时清除这两位，然后写回。init 用于区分初始化与运行期检查。
 *
 * @param[in] dev 网络设备
 * @param[in] init 非 0 表示初始化阶段的检查
 */

static void smc911x_phy_check_media(struct net_device *dev, int init)
{
    struct smc911x_local *lp      = netdev_private(dev);
    int                   phyaddr = lp->mii.phy_id;
    uint32_t              bmcr, cr;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    if (mii_check_media(&lp->mii, netif_msg_link(lp), init)) {
        /* duplex state has changed */
        SMC_GET_PHY_BMCR(lp, phyaddr, bmcr);
        SMC_GET_MAC_CR(lp, cr);

        if (lp->mii.full_duplex) {
            DBG(SMC_DEBUG_MISC, "%s: Configuring for full-duplex mode\n", dev->name);
            bmcr |= BMCR_FULLDPLX;
            cr |= MAC_CR_RCVOWN_;
        } else {
            DBG(SMC_DEBUG_MISC, "%s: Configuring for half-duplex mode\n", dev->name);
            bmcr &= ~BMCR_FULLDPLX;
            cr &= ~MAC_CR_RCVOWN_;
        }

        SMC_SET_PHY_BMCR(lp, phyaddr, bmcr);
        SMC_SET_MAC_CR(lp, cr);
    }
}


/**
 * @brief 配置 PHY 的自协商能力或固定参数
 *
 * @details 通过 container_of() 从 work 取回 lp 与 dev。phy_type 为 0 时
 *          直接返回。先复位 PHY，失败则打印并返回；成功后在锁内使能
 *          PHY 的能源检测、自协商完成、远端错误与链路断开中断。若用户要求
 *          固定参数或 PHY 不支持自协商，则调用 smc911x_phy_fixed() 后退出。
 *          否则以 BMSR 反映的能力为基础组装通告值（CSMA、对称/非对称暂停
 *          以及各速率双工能力），再按 ctl_rspeed 与 ctl_rfduplx 裁掉用户
 *          未选择的 100M 与全双工能力，写入通告寄存器并同步
 *          lp->mii.advertising；延时后回读一次，最后写 BMCR 重启自协商并
 *          调用 smc911x_phy_check_media()。所有退出路径都会释放自旋锁。
 *
 * @param[in] work 内嵌于 smc911x_local 的 phy_configure 工作项
 */

static void smc911x_phy_configure(struct work_struct *work)
{
    struct smc911x_local *lp      = container_of(work, struct smc911x_local, phy_configure);
    struct net_device    *dev     = lp->netdev;
    int                   phyaddr = lp->mii.phy_id;
    int                   my_phy_caps; /* My PHY capabilities */
    int                   my_ad_caps;  /* My Advertised capabilities */
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s()\n", dev->name, __func__);

    /*
     * We should not be called if phy_type is zero.
     */
    if (lp->phy_type == 0) {
        return;
    }

    if (smc911x_phy_reset(dev, phyaddr)) {
        printk("%s: PHY reset timed out\n", dev->name);
        return;
    }

    spin_lock_irq_save(&lp->lock, flags);

    /*
     * Enable PHY Interrupts (for register 18)
     * Interrupts listed here are enabled
     */
    SMC_SET_PHY_INT_MASK(lp, phyaddr, PHY_INT_MASK_ENERGY_ON_ | PHY_INT_MASK_ANEG_COMP_ | PHY_INT_MASK_REMOTE_FAULT_ | PHY_INT_MASK_LINK_DOWN_);

    /* If the user requested no auto neg, then go set his request */
    if (lp->mii.force_media) {
        smc911x_phy_fixed(dev);
        goto smc911x_phy_configure_exit;
    }

    /* Copy our capabilities from MII_BMSR to MII_ADVERTISE */
    SMC_GET_PHY_BMSR(lp, phyaddr, my_phy_caps);

    if (!(my_phy_caps & BMSR_ANEGCAPABLE)) {
        printk(KERN_INFO "Auto negotiation NOT supported\n");
        smc911x_phy_fixed(dev);
        goto smc911x_phy_configure_exit;
    }

    /* CSMA capable w/ both pauses */
    my_ad_caps = ADVERTISE_CSMA | ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM;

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
    SMC_SET_PHY_MII_ADV(lp, phyaddr, my_ad_caps);
    lp->mii.advertising = my_ad_caps;

    /*
     * Read the register back.   Without this, it appears that when
     * auto-negotiation is restarted, sometimes it isn't ready and
     * the link does not come up.
     */
    udelay(10);
    SMC_GET_PHY_MII_ADV(lp, phyaddr, my_ad_caps);

    DBG(SMC_DEBUG_MISC, "%s: phy caps=0x%04x\n", dev->name, my_phy_caps);
    DBG(SMC_DEBUG_MISC, "%s: phy advertised caps=0x%04x\n", dev->name, my_ad_caps);

    /* Restart auto-negotiation process in order to advertise my caps */
    SMC_SET_PHY_BMCR(lp, phyaddr, BMCR_ANENABLE | BMCR_ANRESTART);

    smc911x_phy_check_media(dev, 1);

smc911x_phy_configure_exit:
    spin_unlock_irq_restore(&lp->lock, flags);
}


/**
 * @brief 处理 PHY 中断
 *
 * @details phy_type 为 0 时直接返回；否则调用 smc911x_phy_check_media()
 *          更新链路与双工，再读取 PHY_INT_SRC 以清除状态位，并打印中断状态
 *          与 AFC_CFG 调试信息。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_phy_interrupt(struct net_device *dev)
{
    struct smc911x_local *lp      = netdev_private(dev);
    int                   phyaddr = lp->mii.phy_id;
    int                   status;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    if (lp->phy_type == 0) {
        return;
    }

    smc911x_phy_check_media(dev, 0);
    /* read to clear status bits */
    SMC_GET_PHY_INT_SRC(lp, phyaddr, status);
    DBG(SMC_DEBUG_MISC, "%s: PHY interrupt status 0x%04x\n", dev->name, status & 0xffff);
    DBG(SMC_DEBUG_MISC, "%s: AFC_CFG 0x%08x\n", dev->name, SMC_GET_AFC_CFG(lp));

    (void)status;
}

/*--- END PHY CONTROL AND CONFIGURATION-------------------------------------*/


/**
 * @brief SMC911x 主中断处理程序
 *
 * @details 加锁并关中断后，先检查 IRQ_CFG：IRQ_INT 与 IRQ_EN 未同时置起
 *          视为伪中断，解锁并返回 IRQ_NONE。保存当前中断使能掩码并写 0
 *          关闭中断，然后最多循环 8 次处理：读 INT_STS 并与掩码相与，为 0
 *          则跳出；分别处理软件中断、RXE 接收错误、RXDFH（按 RX_DROP 累加
 *          丢包数）、未文档化的 RXDF、RDFL（修订 A 的接收溢出，关闭 RXEN）、
 *          RDFO（非修订 A 的接收溢出）、RSFL 或溢出后的收包（DMA 正在运行
 *          时只调整状态 FIFO 阈值，否则调用 smc911x_rcv()）、TDFA（恢复
 *          TDA 阈值、清除限流并唤醒队列）、TSFL 或 GPT（收集发送状态并重置
 *          定时器）、PHY 中断，每类事件都回写相应状态位清除。循环结束后
 *          恢复中断使能掩码、解锁并返回 IRQ_HANDLED。
 *
 * @param[in] irq_no 中断号
 * @param[in] dev_id 注册中断时传入的网络设备指针
 *
 * @return 处理过中断返回 IRQ_HANDLED，伪中断返回 IRQ_NONE
 */

static vmm_irq_return_t smc911x_interrupt(int irq_no, void *dev_id)

{
    struct net_device    *dev = dev_id;
    struct smc911x_local *lp  = netdev_private(dev);
    uint32_t              status, mask, timeout;
    uint32_t              rx_overrun = 0, cr, pkts;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);

    /* Spurious interrupt check */
    if ((SMC_GET_IRQ_CFG(lp) & (INT_CFG_IRQ_INT_ | INT_CFG_IRQ_EN_)) != (INT_CFG_IRQ_INT_ | INT_CFG_IRQ_EN_)) {
        spin_unlock_irq_restore(&lp->lock, flags);
        return IRQ_NONE;
    }

    mask = SMC_GET_INT_EN(lp);
    SMC_SET_INT_EN(lp, 0);

    /* set a timeout value, so I don't stay here forever */
    timeout = 8;

    do {
        status = SMC_GET_INT(lp);

        DBG(SMC_DEBUG_MISC, "%s: INT 0x%08x MASK 0x%08x OUTSIDE MASK 0x%08x\n", dev->name, status, mask, status & ~mask);

        status &= mask;

        if (!status) {
            break;
        }

        /* Handle SW interrupt condition */
        if (status & INT_STS_SW_INT_) {
            SMC_ACK_INT(lp, INT_STS_SW_INT_);
            mask &= ~INT_EN_SW_INT_EN_;
        }

        /* Handle various error conditions */
        if (status & INT_STS_RXE_) {
            SMC_ACK_INT(lp, INT_STS_RXE_);
            dev->stats.rx_errors++;
        }

        if (status & INT_STS_RXDFH_INT_) {
            SMC_ACK_INT(lp, INT_STS_RXDFH_INT_);
            dev->stats.rx_dropped += SMC_GET_RX_DROP(lp);
        }

        /* Undocumented interrupt-what is the right thing to do here? */
        if (status & INT_STS_RXDF_INT_) {
            SMC_ACK_INT(lp, INT_STS_RXDF_INT_);
        }

        /* Rx Data FIFO exceeds set level */
        if (status & INT_STS_RDFL_) {
            if (IS_REV_A(lp->revision)) {
                rx_overrun = 1;
                SMC_GET_MAC_CR(lp, cr);
                cr &= ~MAC_CR_RXEN_;
                SMC_SET_MAC_CR(lp, cr);
                DBG(SMC_DEBUG_RX, "%s: RX overrun\n", dev->name);
                dev->stats.rx_errors++;
                dev->stats.rx_fifo_errors++;
            }

            SMC_ACK_INT(lp, INT_STS_RDFL_);
        }

        if (status & INT_STS_RDFO_) {
            if (!IS_REV_A(lp->revision)) {
                SMC_GET_MAC_CR(lp, cr);
                cr &= ~MAC_CR_RXEN_;
                SMC_SET_MAC_CR(lp, cr);
                rx_overrun = 1;
                DBG(SMC_DEBUG_RX, "%s: RX overrun\n", dev->name);
                dev->stats.rx_errors++;
                dev->stats.rx_fifo_errors++;
            }

            SMC_ACK_INT(lp, INT_STS_RDFO_);
        }

        /* Handle receive condition */
        if ((status & INT_STS_RSFL_) || rx_overrun) {
            uint32_t fifo;
            DBG(SMC_DEBUG_RX, "%s: RX irq\n", dev->name);
            fifo = SMC_GET_RX_FIFO_INF(lp);
            pkts = (fifo & RX_FIFO_INF_RXSUSED_) >> 16;
            DBG(SMC_DEBUG_RX, "%s: Rx FIFO pkts %d, bytes %d\n", dev->name, pkts, fifo & 0xFFFF);

            if (pkts != 0) {
#ifdef SMC_USE_DMA
                uint32_t fifo;

                if (lp->rxdma_active) {
                    DBG(SMC_DEBUG_RX | SMC_DEBUG_DMA, "%s: RX DMA active\n", dev->name);
                    /* The DMA is already running so up the IRQ threshold */
                    fifo = SMC_GET_FIFO_INT(lp) & ~0xFF;
                    fifo |= pkts & 0xFF;
                    DBG(SMC_DEBUG_RX, "%s: Setting RX stat FIFO threshold to %d\n", dev->name, fifo & 0xff);
                    SMC_SET_FIFO_INT(lp, fifo);
                } else
#endif
                    smc911x_rcv(dev);
            }

            SMC_ACK_INT(lp, INT_STS_RSFL_);
        }

        /* Handle transmit FIFO available */
        if (status & INT_STS_TDFA_) {
            DBG(SMC_DEBUG_TX, "%s: TX data FIFO space available irq\n", dev->name);
            SMC_SET_FIFO_TDA(lp, 0xFF);
            lp->tx_throttle = 0;
#ifdef SMC_USE_DMA

            if (!lp->txdma_active)
#endif
                netif_wake_queue(dev);

            SMC_ACK_INT(lp, INT_STS_TDFA_);
        }

        /* Handle transmit done condition */
#if 1

        if (status & (INT_STS_TSFL_ | INT_STS_GPT_INT_)) {
            DBG(SMC_DEBUG_TX | SMC_DEBUG_MISC, "%s: Tx stat FIFO limit (%d) /GPT irq\n", dev->name, (SMC_GET_FIFO_INT(lp) & 0x00ff0000) >> 16);
            smc911x_tx(dev);
            SMC_SET_GPT_CFG(lp, GPT_CFG_TIMER_EN_ | 10000);
            SMC_ACK_INT(lp, INT_STS_TSFL_);
            SMC_ACK_INT(lp, INT_STS_TSFL_ | INT_STS_GPT_INT_);
        }

#else

        if (status & INT_STS_TSFL_) {
            DBG(SMC_DEBUG_TX, "%s: TX status FIFO limit (%d) irq \n", dev->name, );
            smc911x_tx(dev);
            SMC_ACK_INT(lp, INT_STS_TSFL_);
        }

        if (status & INT_STS_GPT_INT_) {
            DBG(SMC_DEBUG_RX, "%s: IRQ_CFG 0x%08x FIFO_INT 0x%08x RX_CFG 0x%08x\n", dev->name, SMC_GET_IRQ_CFG(lp), SMC_GET_FIFO_INT(lp),
                SMC_GET_RX_CFG(lp));
            DBG(SMC_DEBUG_RX,
                "%s: Rx Stat FIFO Used 0x%02x "
                "Data FIFO Used 0x%04x Stat FIFO 0x%08x\n",
                dev->name, (SMC_GET_RX_FIFO_INF(lp) & 0x00ff0000) >> 16, SMC_GET_RX_FIFO_INF(lp) & 0xffff, SMC_GET_RX_STS_FIFO_PEEK(lp));
            SMC_SET_GPT_CFG(lp, GPT_CFG_TIMER_EN_ | 10000);
            SMC_ACK_INT(lp, INT_STS_GPT_INT_);
        }

#endif

        /* Handle PHY interrupt condition */
        if (status & INT_STS_PHY_INT_) {
            DBG(SMC_DEBUG_MISC, "%s: PHY irq\n", dev->name);
            smc911x_phy_interrupt(dev);
            SMC_ACK_INT(lp, INT_STS_PHY_INT_);
        }
    } while (--timeout);

    /* restore mask state */
    SMC_SET_INT_EN(lp, mask);

    DBG(SMC_DEBUG_MISC, "%s: Interrupt done (%d loops)\n", dev->name, 8 - timeout);

    spin_unlock_irq_restore(&lp->lock, flags);

    return IRQ_HANDLED;
}

#ifdef SMC_USE_DMA

/**
 * @brief 发送 DMA 完成中断（未编译）
 *
 * @details 仅在 SMC_USE_DMA 定义时编译，默认配置不启用。清除 DMA 中断
 *          状态，解除 tx_dmabuf/tx_dmalen 的 DMA_TO_DEVICE 映射，刷新
 *          trans_start，释放 current_tx_skb 并置空。若仍有 pending_tx_skb
 *          则直接调用 smc911x_hardware_send_pkt() 继续发送（此处未持有
 *          lp->lock）；否则在锁内清 txdma_active，并在未限流时唤醒队列。
 *
 * @param[in] dma DMA 通道号
 * @param[in] data 注册 DMA 时传入的网络设备指针
 */


static void smc911x_tx_dma_irq(int dma, void *data)
{
    struct net_device    *dev = (struct net_device *)data;
    struct smc911x_local *lp  = netdev_private(dev);
    struct sk_buff       *skb = lp->current_tx_skb;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    DBG(SMC_DEBUG_TX | SMC_DEBUG_DMA, "%s: TX DMA irq handler\n", dev->name);
    /* Clear the DMA interrupt sources */
    SMC_DMA_ACK_IRQ(dev, dma);
    BUG_ON(skb == NULL);
    dma_unmap_single(NULL, tx_dmabuf, tx_dmalen, DMA_TO_DEVICE);
    dev->trans_start = jiffies;
    dev_kfree_skb_irq(skb);
    lp->current_tx_skb = NULL;

    if (lp->pending_tx_skb != NULL) {
        smc911x_hardware_send_pkt(dev);
    } else {
        DBG(SMC_DEBUG_TX | SMC_DEBUG_DMA, "%s: No pending Tx packets. DMA disabled\n", dev->name);
        spin_lock_irq_save(&lp->lock, flags);
        lp->txdma_active = 0;

        if (!lp->tx_throttle) {
            netif_wake_queue(dev);
        }

        spin_unlock_irq_restore(&lp->lock, flags);
    }

    DBG(SMC_DEBUG_TX | SMC_DEBUG_DMA, "%s: TX DMA irq completed\n", dev->name);
}


/**
 * @brief 接收 DMA 完成中断（未编译）
 *
 * @details 仅在 SMC_USE_DMA 定义时编译，默认配置不启用。清除 DMA 中断
 *          并解除 rx_dmabuf/rx_dmalen 的 DMA_FROM_DEVICE 映射，断言
 *          current_rx_skb 非空后置空，打印数据、设置协议类型、累计统计并
 *          调用 netif_rx() 上交。随后在锁内查询 RX FIFO 中待处理帧数，非 0
 *          则继续调用 smc911x_rcv()，否则清 rxdma_active。
 *
 * @param[in] dma DMA 通道号
 * @param[in] data 注册 DMA 时传入的网络设备指针
 */


static void smc911x_rx_dma_irq(int dma, void *data)
{
    struct net_device    *dev    = (struct net_device *)data;
    uint64_t              ioaddr = dev->base_addr;
    struct smc911x_local *lp     = netdev_private(dev);
    struct sk_buff       *skb    = lp->current_rx_skb;
    uint64_t              flags;
    uint32_t              pkts;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);
    DBG(SMC_DEBUG_RX | SMC_DEBUG_DMA, "%s: RX DMA irq handler\n", dev->name);
    /* Clear the DMA interrupt sources */
    SMC_DMA_ACK_IRQ(dev, dma);
    dma_unmap_single(NULL, rx_dmabuf, rx_dmalen, DMA_FROM_DEVICE);
    BUG_ON(skb == NULL);
    lp->current_rx_skb = NULL;
    PRINT_PKT(skb->data, skb->len);
    skb->protocol = eth_type_trans(skb, dev);
    dev->stats.rx_packets++;
    dev->stats.rx_bytes += skb->len;
    netif_rx(skb);

    spin_lock_irq_save(&lp->lock, flags);
    pkts = (SMC_GET_RX_FIFO_INF(lp) & RX_FIFO_INF_RXSUSED_) >> 16;

    if (pkts != 0) {
        smc911x_rcv(dev);
    } else {
        lp->rxdma_active = 0;
    }

    spin_unlock_irq_restore(&lp->lock, flags);
    DBG(SMC_DEBUG_RX | SMC_DEBUG_DMA, "%s: RX DMA irq completed. DMA RX FIFO PKTS %d\n", dev->name, pkts);
}
#endif /* SMC_USE_DMA */

#ifdef CONFIG_NET_POLL_CONTROLLER

/**
 * @brief 供 netconsole 使用的轮询式收包入口
 *
 * @details 仅在 CONFIG_NET_POLL_CONTROLLER 打开时编译。先后调用
 *          disable_irq()、smc911x_interrupt()、enable_irq()，在关闭该中断
 *          的情况下直接执行一次中断处理。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_poll_controller(struct net_device *dev)
{
    disable_irq(dev->irq);
    smc911x_interrupt(dev->irq, dev);
    enable_irq(dev->irq);
}
#endif

#if 0

/**
 * @brief 发送看门狗超时处理（未编译）
 *
 * @details 位于 \#if 0 块中，不参与编译。逻辑为：在锁内读取中断状态与
 *          中断使能掩码，向 TX_CFG 置 TXS_DUMP 与 TXD_DUMP 转储发送 FIFO；
 *          若存在 PHY 则调度 phy_configure 工作项重新配置 PHY；最后刷新
 *          trans_start 并唤醒发送队列。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_timeout(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    int status, mask;
    uint64_t flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);
    status = SMC_GET_INT(lp);
    mask = SMC_GET_INT_EN(lp);
    spin_unlock_irq_restore(&lp->lock, flags);
    DBG(SMC_DEBUG_MISC, "%s: INT 0x%02x MASK 0x%02x \n",
        dev->name, status, mask);

    /* Dump the current TX FIFO contents and restart */
    mask = SMC_GET_TX_CFG(lp);
    SMC_SET_TX_CFG(lp, mask | TX_CFG_TXS_DUMP_ | TX_CFG_TXD_DUMP_);

    /*
     * Reconfiguring the PHY doesn't seem like a bad idea here, but
     * smc911x_phy_configure() calls msleep() which calls schedule_timeout()
     * which calls schedule().   Hence we use a work queue.
     */
    if (lp->phy_type != 0)
        schedule_work(&lp->phy_configure);

    /* We can accept TX packets again */
    dev->trans_start = jiffies;
    netif_wake_queue(dev);
}


/**
 * @brief 设置组播与混杂接收模式（未编译）
 *
 * @details 位于 \#if 0 块中，不参与编译。逻辑为：读取 MAC_CR；IFF_PROMISC
 *          时置 PRMS；IFF_ALLMULTI 或组播地址超过 16 个时置 MCPAS；否则
 *          当地址表非空时置 HPFILT，按以太网 CRC 的高 6 位把每个组播地址
 *          映射到 64 位哈希表的对应位，并清除 PRMS 与 MCPAS；地址表为空时
 *          清除两种模式并清空哈希表。最后在锁内写回 MAC_CR，必要时更新
 *          HASHL 与 HASHH。
 *
 * @param[in] dev 网络设备
 */

static void smc911x_set_multicast_list(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t multicast_table[2];
    uint32_t mcr, update_multicast = 0;
    uint64_t flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    spin_lock_irq_save(&lp->lock, flags);
    SMC_GET_MAC_CR(lp, mcr);
    spin_unlock_irq_restore(&lp->lock, flags);

    if (dev->flags & IFF_PROMISC) {

        DBG(SMC_DEBUG_MISC, "%s: RCR_PRMS\n", dev->name);
        mcr |= MAC_CR_PRMS_;
    }
    /*
     * Here, I am setting this to accept all multicast packets.
     * I don't need to zero the multicast table, because the flag is
     * checked before the table is
     */
    else if (dev->flags & IFF_ALLMULTI || dev->mc_count > 16) {
        DBG(SMC_DEBUG_MISC, "%s: RCR_ALMUL\n", dev->name);
        mcr |= MAC_CR_MCPAS_;
    }

    /*
     * This sets the internal hardware table to filter out unwanted
     * multicast packets before they take up memory.
     *
     * The SMC chip uses a hash table where the high 6 bits of the CRC of
     * address are the offset into the table.   If that bit is 1, then the
     * multicast packet is accepted.  Otherwise, it's dropped silently.
     *
     * To use the 6 bits as an offset into the table, the high 1 bit is
     * the number of the 32 bit register, while the low 5 bits are the bit
     * within that register.
     */
    else if (dev->mc_count)  {
        int i;
        struct dev_mc_list *cur_addr;

        /* Set the Hash perfec mode */
        mcr |= MAC_CR_HPFILT_;

        /* start with a table of all zeros: reject all */
        memset(multicast_table, 0, sizeof(multicast_table));

        cur_addr = dev->mc_list;

        for (i = 0; i < dev->mc_count; i++, cur_addr = cur_addr->next) {
            uint32_t position;

            /* do we have a pointer here? */
            if (!cur_addr)
                break;

            /* make sure this is a multicast address -
                shouldn't this be a given if we have it here ? */
            if (!(*cur_addr->dmi_addr & 1))
                continue;

            /* upper 6 bits are used as hash index */
            position = ether_crc(ETH_ALEN, cur_addr->dmi_addr)>>26;

            multicast_table[position>>5] |= 1 << (position&0x1f);
        }

        /* be sure I get rid of flags I might have set */
        mcr &= ~(MAC_CR_PRMS_ | MAC_CR_MCPAS_);

        /* now, the table can be loaded into the chipset */
        update_multicast = 1;
    } else   {
        DBG(SMC_DEBUG_MISC, "%s: ~(MAC_CR_PRMS_|MAC_CR_MCPAS_)\n",
            dev->name);
        mcr &= ~(MAC_CR_PRMS_ | MAC_CR_MCPAS_);

        /*
         * since I'm disabling all multicast entirely, I need to
         * clear the multicast list
         */
        memset(multicast_table, 0, sizeof(multicast_table));
        update_multicast = 1;
    }

    spin_lock_irq_save(&lp->lock, flags);
    SMC_SET_MAC_CR(lp, mcr);

    if (update_multicast) {
        DBG(SMC_DEBUG_MISC,
            "%s: update mcast hash table 0x%08x 0x%08x\n",
            dev->name, multicast_table[0], multicast_table[1]);
        SMC_SET_HASHL(lp, multicast_table[0]);
        SMC_SET_HASHH(lp, multicast_table[1]);
    }

    spin_unlock_irq_restore(&lp->lock, flags);
}

#endif


/**
 * @brief 打开网络设备
 *
 * @details 先校验 MAC 地址，无效则返回 VMM_ERR_INVALID。随后软复位硬件，
 *          直接调用 smc911x_phy_configure() 配置 PHY 并初始化链路状态
 *          （probe 中的 INIT_WORK 被 \#if 0 屏蔽，此处只是借用 work 指针
 *          定位私有数据），再使能收发与中断，最后允许发送队列出包。
 *
 * @param[in] dev 网络设备
 *
 * @return 成功返回 0，MAC 地址无效返回 VMM_ERR_INVALID
 */

static int smc911x_open(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    /*
     * Check that the address is valid.  If its not, refuse
     * to bring the device up.   The user must specify an
     * address using ifconfig eth0 hw ether xx:xx:xx:xx:xx:xx
     */
    if (!is_valid_ether_addr(dev->dev_addr)) {
        PRINTK("%s: no valid ethernet hw addr\n", __func__);
        return VMM_ERR_INVALID;
    }

    /* reset the hardware */
    smc911x_reset(dev);

    /* Configure the PHY, initialize the link state */
    smc911x_phy_configure(&lp->phy_configure);

    /* Turn on Tx + Rx */
    smc911x_enable(dev);

    netif_start_queue(dev);

    return 0;
}


/**
 * @brief 关闭网络设备
 *
 * @details 停止发送队列并关闭载波，调用 smc911x_shutdown() 停止收发与
 *          中断。若检测到 PHY 则将其掉电（取消 phy_configure 工作项的调用
 *          被注释掉），最后释放可能残留的 pending_tx_skb。
 *
 * @param[in] dev 网络设备
 *
 * @return 恒返回 0
 */

static int smc911x_close(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    netif_stop_queue(dev);
    netif_carrier_off(dev);

    /* clear everything */
    smc911x_shutdown(dev);

    if (lp->phy_type != 0) {
        /* We need to ensure that no calls to
         * smc911x_phy_configure are pending.
         */
        // Fixme: cancel_work_sync(&lp->phy_configure);
        smc911x_phy_powerdown(dev, lp->mii.phy_id);
    }

    if (lp->pending_tx_skb) {
        dev_kfree_skb(lp->pending_tx_skb);
        lp->pending_tx_skb = NULL;
    }

    return 0;
}


/**
 * @brief 获取链路设置
 *
 * @details 先把 maxtxpkt 与 maxrxpkt 置 1。存在 PHY 时在锁内调用
 *          mii_ethtool_gset()。没有 PHY 时按固定能力填充：支持 10M 半/全
 *          双工、TP 与 AUI，速率取自 ctl_rspeed（10 或 100），关闭自协商，
 *          PHY 地址为 1 时标记为内置收发器、否则为外部收发器，port 置 0，
 *          再读取 PHY_SPECIAL 判断全/半双工。
 *
 * @param[in] dev 网络设备
 * @param[out] cmd 用于返回设置的 ethtool_cmd
 *
 * @return 成功返回 0，底层错误时返回 mii_ethtool_gset() 的错误码
 */

static int smc911x_ethtool_getsettings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   ret, status;
    uint64_t              flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);
    cmd->maxtxpkt = 1;
    cmd->maxrxpkt = 1;

    if (lp->phy_type != 0) {
        spin_lock_irq_save(&lp->lock, flags);
        ret = mii_ethtool_gset(&lp->mii, cmd);
        spin_unlock_irq_restore(&lp->lock, flags);
    } else {
        cmd->supported = SUPPORTED_10baseT_Half | SUPPORTED_10baseT_Full | SUPPORTED_TP | SUPPORTED_AUI;

        if (lp->ctl_rspeed == 10) {
            cmd->speed = SPEED_10;
        } else if (lp->ctl_rspeed == 100) {
            cmd->speed = SPEED_100;
        }

        cmd->autoneg = AUTONEG_DISABLE;

        if (lp->mii.phy_id == 1) {
            cmd->transceiver = XCVR_INTERNAL;
        } else {
            cmd->transceiver = XCVR_EXTERNAL;
        }

        cmd->port = 0;
        SMC_GET_PHY_SPECIAL(lp, lp->mii.phy_id, status);
        cmd->duplex = (status & (PHY_SPECIAL_SPD_10FULL_ | PHY_SPECIAL_SPD_100FULL_)) ? DUPLEX_FULL : DUPLEX_HALF;
        ret         = 0;
    }

    return ret;
}


/**
 * @brief 设置链路参数
 *
 * @details 存在 PHY 时在锁内调用 mii_ethtool_sset()。没有 PHY 时只接受
 *          关闭自协商、10Mbps、半或全双工、端口为 TP 或 AUI 的组合，否则
 *          返回 -EINVAL；合法时按 cmd->duplex 更新 lp->ctl_rfduplx。
 *
 * @param[in] dev 网络设备
 * @param[in] cmd 待应用的 ethtool_cmd
 *
 * @return 成功返回 0，参数不支持返回 -EINVAL，或底层错误码
 */


static int smc911x_ethtool_setsettings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   ret;
    uint64_t              flags;

    if (lp->phy_type != 0) {
        spin_lock_irq_save(&lp->lock, flags);
        ret = mii_ethtool_sset(&lp->mii, cmd);
        spin_unlock_irq_restore(&lp->lock, flags);
    } else {
        if (cmd->autoneg != AUTONEG_DISABLE || cmd->speed != SPEED_10 || (cmd->duplex != DUPLEX_HALF && cmd->duplex != DUPLEX_FULL) ||
            (cmd->port != PORT_TP && cmd->port != PORT_AUI)) {
            return -EINVAL;
        }

        lp->ctl_rfduplx = cmd->duplex == DUPLEX_FULL;

        ret             = 0;
    }

    return ret;
}


/**
 * @brief 填充 ethtool 驱动信息
 *
 * @details driver 字段拷贝 CARDNAME，version 字段拷贝文件内的 version
 *          字符串；bus_info 的填充代码被 \#if 0 屏蔽。
 *
 * @param[in] dev 网络设备
 * @param[out] info 待填充的 ethtool_drvinfo
 */


static void smc911x_ethtool_getdrvinfo(struct net_device *dev, struct ethtool_drvinfo *info)
{
    strlcpy(info->driver, CARDNAME, sizeof(info->driver));
    strlcpy(info->version, version, sizeof(info->version));
#if 0
    strlcpy(info->bus_info, dev_name(dev->dev.parent), sizeof(info->bus_info));
#endif
}


/**
 * @brief 重启自协商
 *
 * @details 存在 PHY 时在锁内调用 mii_nway_restart() 并返回其结果；
 *          没有 PHY 时保持初值 -EINVAL。
 *
 * @param[in] dev 网络设备
 *
 * @return 成功返回 0，无 PHY 或底层失败返回负错误码
 */


static int smc911x_ethtool_nwayreset(struct net_device *dev)
{
    struct smc911x_local *lp  = netdev_private(dev);
    int                   ret = -EINVAL;
    uint64_t              flags;

    if (lp->phy_type != 0) {
        spin_lock_irq_save(&lp->lock, flags);
        ret = mii_nway_restart(&lp->mii);
        spin_unlock_irq_restore(&lp->lock, flags);
    }

    return ret;
}


/**
 * @brief 读取消息级别
 *
 * @details 直接返回 lp->msg_enable，不做任何转换。
 *
 * @param[in] dev 网络设备
 *
 * @return 当前保存的消息级别
 */


static uint32_t smc911x_ethtool_getmsglevel(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    return lp->msg_enable;
}


/**
 * @brief 设置消息级别
 *
 * @details 把 level 原样保存到 lp->msg_enable。
 *
 * @param[in] dev 网络设备
 * @param[in] level 新的消息级别
 */


static void smc911x_ethtool_setmsglevel(struct net_device *dev, uint32_t level)
{
    struct smc911x_local *lp = netdev_private(dev);
    lp->msg_enable           = level;
}


/**
 * @brief 计算寄存器转储缓冲区大小
 *
 * @details 统计系统寄存器（ID_REV 到 E2P_CMD，按 4 字节步进）、MAC 寄存器
 *          （MAC_CR 到 WUCSR）以及 32 个 PHY 寄存器的数量，乘以 4 字节后
 *          返回。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 需要的字节数
 */


static int smc911x_ethtool_getregslen(struct net_device *dev)
{
    /* System regs + MAC regs + PHY regs */
    return (((E2P_CMD - ID_REV) / 4 + 1) + (WUCSR - MAC_CR) + 1 + 32) * sizeof(uint32_t);
}


/**
 * @brief 转储系统、MAC 与 PHY 寄存器
 *
 * @details 把 regs->version 置为芯片型号。按 4 字节步进读取 ID_REV 至
 *          E2P_CMD 的系统寄存器；在锁内逐个读取 MAC_CR 至 WUCSR 的 MAC
 *          寄存器；最后在锁内读取 PHY 寄存器 0 至 31 并只保留低 16 位。
 *          所有值按顺序写入 buf，顺序与 smc911x_ethtool_getregslen() 的
 *          计算一致。
 *
 * @param[in] dev 网络设备
 * @param[out] regs ethtool 寄存器描述，version 字段被写入芯片型号
 * @param[out] buf 接收寄存器值的缓冲区
 */


static void smc911x_ethtool_getregs(struct net_device *dev, struct ethtool_regs *regs, void *buf)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint64_t              flags;
    uint32_t              reg, i, j = 0;
    uint32_t             *data = (uint32_t *)buf;

    regs->version              = lp->version;

    for (i = ID_REV; i <= E2P_CMD; i += 4) {
        data[j++] = SMC_inl(lp, i);
    }

    for (i = MAC_CR; i <= WUCSR; i++) {
        spin_lock_irq_save(&lp->lock, flags);
        SMC_GET_MAC_CSR(lp, i, reg);
        spin_unlock_irq_restore(&lp->lock, flags);
        data[j++] = reg;
    }

    for (i = 0; i <= 31; i++) {
        spin_lock_irq_save(&lp->lock, flags);
        SMC_GET_MII(lp, i, lp->mii.phy_id, reg);
        spin_unlock_irq_restore(&lp->lock, flags);
        data[j++] = reg & 0xFFFF;
    }
}


/**
 * @brief 等待 EEPROM 控制器空闲
 *
 * @details 读取 E2P_CMD，最多循环 10 次：若 BUSY 与 TIMEOUT 同时置起说明
 *          EEPROM 无响应，返回 -EFAULT；否则延时 1 毫秒后重读。忙位始终
 *          未清除导致循环耗尽时返回 -ETIMEDOUT，正常空闲返回 0。
 *
 * @param[in] dev 网络设备
 *
 * @return 就绪返回 0，EEPROM 超时返回 -EFAULT，忙等待超时返回 -ETIMEDOUT
 */


static int smc911x_ethtool_wait_eeprom_ready(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    uint32_t              timeout;
    int                   e2p_cmd;

    e2p_cmd = SMC_GET_E2P_CMD(lp);

    for (timeout = 10; (e2p_cmd & E2P_CMD_EPC_BUSY_) && timeout; timeout--) {
        if (e2p_cmd & E2P_CMD_EPC_TIMEOUT_) {
            PRINTK("%s: %s timeout waiting for EEPROM to respond\n", dev->name, __func__);
            return -EFAULT;
        }

        mdelay(1);
        e2p_cmd = SMC_GET_E2P_CMD(lp);
    }

    if (timeout == 0) {
        PRINTK("%s: %s timeout waiting for EEPROM CMD not busy\n", dev->name, __func__);
        return -ETIMEDOUT;
    }

    return 0;
}


/**
 * @brief 向 EEPROM 控制器写入命令
 *
 * @details 先调用 smc911x_ethtool_wait_eeprom_ready() 等待空闲，然后把
 *          BUSY 位、cmd 的第 28 至 30 位以及 addr 的低 8 位组合写入
 *          E2P_CMD。
 *
 * @param[in] dev 网络设备
 * @param[in] cmd EEPROM 命令码
 * @param[in] addr EEPROM 字节地址
 *
 * @return 成功返回 0，否则返回等待就绪的错误码
 */


static inline int smc911x_ethtool_write_eeprom_cmd(struct net_device *dev, int cmd, int addr)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   ret;

    if ((ret = smc911x_ethtool_wait_eeprom_ready(dev)) != 0) {
        return ret;
    }

    SMC_SET_E2P_CMD(lp, E2P_CMD_EPC_BUSY_ | ((cmd) & (0x7 << 28)) | ((addr) & 0xFF));
    return 0;
}


/**
 * @brief 读取一个 EEPROM 字节
 *
 * @details 等待 EEPROM 控制器空闲后，从 E2P_DATA 读取低 8 位并写入 data。
 *
 * @param[in] dev 网络设备
 * @param[out] data 接收读到的字节
 *
 * @return 成功返回 0，否则返回等待就绪的错误码
 */


static inline int smc911x_ethtool_read_eeprom_byte(struct net_device *dev, uint8_t *data)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   ret;

    if ((ret = smc911x_ethtool_wait_eeprom_ready(dev)) != 0) {
        return ret;
    }

    *data = SMC_GET_E2P_DATA(lp);
    return 0;
}


/**
 * @brief 写入一个 EEPROM 字节
 *
 * @details 等待 EEPROM 控制器空闲后，把 data 写入 E2P_DATA；真正写入
 *          EEPROM 还需随后发出 WRITE 命令。
 *
 * @param[in] dev 网络设备
 * @param[in] data 待写入的字节
 *
 * @return 成功返回 0，否则返回等待就绪的错误码
 */


static inline int smc911x_ethtool_write_eeprom_byte(struct net_device *dev, uint8_t data)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   ret;

    if ((ret = smc911x_ethtool_wait_eeprom_ready(dev)) != 0) {
        return ret;
    }

    SMC_SET_E2P_DATA(lp, data);
    return 0;
}


/**
 * @brief 读取 EEPROM 内容
 *
 * @details 依次对地址 0 至 6 发出 READ 命令并读回 7 个字节，暂存在局部
 *          数组 eebuf 中，然后从 eeprom->offset 处拷贝 eeprom->len 字节到
 *          data。
 *
 * @param[in] dev 网络设备
 * @param[in] eeprom 指定偏移与长度
 * @param[out] data 接收数据的缓冲区
 *
 * @return 成功返回 0，否则返回 EEPROM 操作错误码
 *
 * @note 拷贝前未校验 offset 与 len 之和是否超过 SMC911X_EEPROM_LEN，
 *       越界参数会读到栈上数组之外。属代码现状，本批仅登记不改。
 */


static int smc911x_ethtool_geteeprom(struct net_device *dev, struct ethtool_eeprom *eeprom, uint8_t *data)
{
    uint8_t eebuf[SMC911X_EEPROM_LEN];
    int     i, ret;

    for (i = 0; i < SMC911X_EEPROM_LEN; i++) {
        if ((ret = smc911x_ethtool_write_eeprom_cmd(dev, E2P_CMD_EPC_CMD_READ_, i)) != 0) {
            return ret;
        }

        if ((ret = smc911x_ethtool_read_eeprom_byte(dev, &eebuf[i])) != 0) {
            return ret;
        }
    }

    memcpy(data, eebuf + eeprom->offset, eeprom->len);
    return 0;
}


/**
 * @brief 写入 EEPROM 内容
 *
 * @details 先发 EWEN 命令使能擦写，然后对 offset 至 offset + len - 1 的
 *          每个地址依次发出 ERASE、写入数据、WRITE 命令。
 *
 * @param[in] dev 网络设备
 * @param[in] eeprom 指定偏移与长度
 * @param[in] data 待写入的数据
 *
 * @return 成功返回 0，否则返回 EEPROM 操作错误码
 *
 * @note 循环中只读取 data 的首字节，未随地址递增移动数据指针，多字节
 *       写入会把同一个字节写到所有地址。属代码现状，本批仅登记不改。
 */


static int smc911x_ethtool_seteeprom(struct net_device *dev, struct ethtool_eeprom *eeprom, uint8_t *data)
{
    int i, ret;

    /* Enable erase */
    if ((ret = smc911x_ethtool_write_eeprom_cmd(dev, E2P_CMD_EPC_CMD_EWEN_, 0)) != 0) {
        return ret;
    }

    for (i = eeprom->offset; i < (eeprom->offset + eeprom->len); i++) {
        /* erase byte */
        if ((ret = smc911x_ethtool_write_eeprom_cmd(dev, E2P_CMD_EPC_CMD_ERASE_, i)) != 0) {
            return ret;
        }

        /* write byte */
        if ((ret = smc911x_ethtool_write_eeprom_byte(dev, *data)) != 0) {
            return ret;
        }

        if ((ret = smc911x_ethtool_write_eeprom_cmd(dev, E2P_CMD_EPC_CMD_WRITE_, i)) != 0) {
            return ret;
        }
    }

    return 0;
}


/**
 * @brief 返回 EEPROM 长度
 *
 * @details 固定返回 SMC911X_EEPROM_LEN（7 字节）。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return EEPROM 字节数
 */


static int smc911x_ethtool_geteeprom_len(struct net_device *dev)
{
    return SMC911X_EEPROM_LEN;
}

static const struct ethtool_ops smc911x_ethtool_ops = {
    .get_settings   = smc911x_ethtool_getsettings,
    .set_settings   = smc911x_ethtool_setsettings,
    .get_drvinfo    = smc911x_ethtool_getdrvinfo,
    .get_msglevel   = smc911x_ethtool_getmsglevel,
    .set_msglevel   = smc911x_ethtool_setmsglevel,
    .nway_reset     = smc911x_ethtool_nwayreset,
    .get_link       = ethtool_op_get_link,
    .get_regs_len   = smc911x_ethtool_getregslen,
    .get_regs       = smc911x_ethtool_getregs,
    .get_eeprom_len = smc911x_ethtool_geteeprom_len,
    .get_eeprom     = smc911x_ethtool_geteeprom,
    .set_eeprom     = smc911x_ethtool_seteeprom,
};

#if 0


/**
 * @brief 自动探测设备中断号（未编译）
 *
 * @details 位于 \#if 0 块中，不参与编译。逻辑为：调用 probe_irq_on() 开始
 *          探测，使能软件中断并最多轮询 20 次等待其置起，随后关闭全部
 *          中断，最后用 probe_irq_off() 返回探测到的中断号。
 *
 * @param[in] dev 网络设备
 *
 * @return 探测到的中断号，未探测到时为 0
 */

static int __devinit smc911x_findirq(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    int timeout = 20;
    uint64_t cookie;

    DBG(SMC_DEBUG_FUNC, "--> %s\n", __func__);

    cookie = probe_irq_on();

    /*
     * Force a SW interrupt
     */

    SMC_SET_INT_EN(lp, INT_EN_SW_INT_EN_);

    /*
     * Wait until positive that the interrupt has been generated
     */
    do {
        int int_status;
        udelay(10);
        int_status = SMC_GET_INT_EN(lp);

        if (int_status & INT_EN_SW_INT_EN_)
            break;     /* got the interrupt */
    } while (--timeout);

    /*
     * there is really nothing that I can do here if timeout fails,
     * as autoirq_report will return a 0 anyway, which is what I
     * want in this case.    Plus, the clean up is needed in both
     * cases.
     */

    /* and disable all interrupts again */
    SMC_SET_INT_EN(lp, 0);

    /* and return what I found */
    return probe_irq_off(cookie);
}
#endif

static const struct net_device_ops smc911x_netdev_ops = {
    .ndo_open       = smc911x_open,
    .ndo_stop       = smc911x_close,
    .ndo_start_xmit = smc911x_hard_start_xmit,
#if 0
    .ndo_tx_timeout     = smc911x_timeout,
    .ndo_set_multicast_list = smc911x_set_multicast_list,
    .ndo_change_mtu     = eth_change_mtu,
    .ndo_validate_addr  = eth_validate_addr,
    .ndo_set_mac_address    = eth_mac_addr,
#ifdef CONFIG_NET_POLL_CONTROLLER
    .ndo_poll_controller    = smc911x_poll_controller,
#endif
#endif
};


/**
 * @brief 识别芯片、初始化控制器并注册网络设备
 *
 * @details 先读 BYTE_TEST，若不是 0x87654321 则报错返回 VMM_ERR_NODEV；
 *          读取芯片型号并在 chip_ids 表中查找，未知型号同样返回错误。
 *          校验 tx_fifo_kb 在 2 至 14 之间，据此计算 TX/RX FIFO 大小并从
 *          表中选取对应的 AFC 配置。初始化自旋锁，从芯片读 MAC 地址并
 *          软复位，随后调用 ether_setup()、安装 netdev_ops 与 ethtool_ops，
 *          填好 mii_if_info 的地址/寄存器掩码与读写回调，探测 PHY 并把
 *          速率、双工默认设为 100M 全双工。按总线配置取得中断标志后申请
 *          中断，必要时申请收发 DMA 通道，最后 register_netdev() 并打印
 *          芯片、MAC 与 PHY 信息。
 *
 * @param[in] dev 已分配且私有区已关联的网络设备
 *
 * @return 成功返回 0，识别或注册失败返回负错误码
 *
 * @note 申请的中断在注册失败路径以及整个驱动中都没有释放，remove 时同样
 *       不会 free_irq()。属代码现状，本批仅登记不改。
 */


static int smc911x_probe(struct net_device *dev)
{
    struct smc911x_local *lp = netdev_private(dev);
    int                   i, retval = 0;
    uint32_t              val, chip_id, revision;
    const char           *version_string;
    uint64_t              irq_flags;

    DBG(SMC_DEBUG_FUNC, "%s: --> %s\n", dev->name, __func__);

    /* First, see if the endian word is recognized */
    val = SMC_GET_BYTE_TEST(lp);
    DBG(SMC_DEBUG_MISC, "%s: endian probe returned 0x%04x\n", CARDNAME, val);

    if (val != 0x87654321) {
        printk(KERN_ERR "Invalid chip endian 0x%08x\n", val);
        retval = VMM_ERR_NODEV;
        goto err_out;
    }

    /*
     * check if the revision register is something that I
     * recognize.   These might need to be added to later,
     * as future revisions could be added.
     */
    chip_id = SMC_GET_PN(lp);
    DBG(SMC_DEBUG_MISC, "%s: id probe returned 0x%04x\n", CARDNAME, chip_id);

    for (i = 0; chip_ids[i].id != 0; i++) {
        if (chip_ids[i].id == chip_id) {
            break;
        }
    }

    if (!chip_ids[i].id) {
        printk(KERN_ERR "Unknown chip ID %04x\n", chip_id);
        retval = VMM_ERR_NODEV;
        goto err_out;
    }

    version_string = chip_ids[i].name;

    revision       = SMC_GET_REV(lp);
    DBG(SMC_DEBUG_MISC, "%s: revision = 0x%04x\n", CARDNAME, revision);

    /* At this point I'll assume that the chip is an SMC911x. */
    DBG(SMC_DEBUG_MISC, "%s: Found a %s\n", CARDNAME, chip_ids[i].name);

    /* Validate the TX FIFO size requested */
    if ((tx_fifo_kb < 2) || (tx_fifo_kb > 14)) {
        printk(KERN_ERR "Invalid TX FIFO size requested %d\n", tx_fifo_kb);
        retval = VMM_ERR_INVALID;
        goto err_out;
    }

    /* fill in some of the fields */
    lp->version      = chip_ids[i].id;
    lp->revision     = revision;
    lp->tx_fifo_kb   = tx_fifo_kb;
    /* Reverse calculate the RX FIFO size from the TX */
    lp->tx_fifo_size = (lp->tx_fifo_kb << 10) - 512;
    lp->rx_fifo_size = ((0x4000 - 512 - lp->tx_fifo_size) / 16) * 15;

    /* Set the automatic flow control values */
    switch (lp->tx_fifo_kb) {
        /*
         *   AFC_HI is about ((Rx Data Fifo Size)*2/3)/64
         *   AFC_LO is AFC_HI/2
         *   BACK_DUR is about 5uS*(AFC_LO) rounded down
         */
        case 2: /* 13440 Rx Data Fifo Size */
            lp->afc_cfg = 0x008C46AF;
            break;

        case 3: /* 12480 Rx Data Fifo Size */
            lp->afc_cfg = 0x0082419F;
            break;

        case 4: /* 11520 Rx Data Fifo Size */
            lp->afc_cfg = 0x00783C9F;
            break;

        case 5: /* 10560 Rx Data Fifo Size */
            lp->afc_cfg = 0x006E374F;
            break;

        case 6: /* 9600 Rx Data Fifo Size */
            lp->afc_cfg = 0x0064328F;
            break;

        case 7: /* 8640 Rx Data Fifo Size */
            lp->afc_cfg = 0x005A2D7F;
            break;

        case 8: /* 7680 Rx Data Fifo Size */
            lp->afc_cfg = 0x0050287F;
            break;

        case 9: /* 6720 Rx Data Fifo Size */
            lp->afc_cfg = 0x0046236F;
            break;

        case 10: /* 5760 Rx Data Fifo Size */
            lp->afc_cfg = 0x003C1E6F;
            break;

        case 11: /* 4800 Rx Data Fifo Size */
            lp->afc_cfg = 0x0032195F;
            break;

        /*
         *   AFC_HI is ~1520 bytes less than RX Data Fifo Size
         *   AFC_LO is AFC_HI/2
         *   BACK_DUR is about 5uS*(AFC_LO) rounded down
         */
        case 12: /* 3840 Rx Data Fifo Size */
            lp->afc_cfg = 0x0024124F;
            break;

        case 13: /* 2880 Rx Data Fifo Size */
            lp->afc_cfg = 0x0015073F;
            break;

        case 14: /* 1920 Rx Data Fifo Size */
            lp->afc_cfg = 0x0006032F;
            break;

        default:
            PRINTK("%s: ERROR -- no AFC_CFG setting found", dev->name);
            break;
    }

    DBG(SMC_DEBUG_MISC | SMC_DEBUG_TX | SMC_DEBUG_RX, "%s: tx_fifo %d rx_fifo %d afc_cfg 0x%08x\n", CARDNAME, lp->tx_fifo_size, lp->rx_fifo_size,
        lp->afc_cfg);

    spin_lock_init(&lp->lock);

    /* Get the MAC address */
    SMC_GET_MAC_ADDR(lp, dev->dev_addr);

    /* now, reset the chip, and put it into a known state */
    smc911x_reset(dev);

    /*
     * If dev->irq is 0, then the device has to be banged on to see
     * what the IRQ is.
     *
     * Specifying an IRQ is done with the assumption that the user knows
     * what (s)he is doing.  No checking is done!!!!
     */
#if 0

    if (dev->irq < 1) {
        int trials;

        trials = 3;

        while (trials--) {
            dev->irq = smc911x_findirq(dev);

            if (dev->irq)
                break;

            /* kick the card and try again */
            smc911x_reset(dev);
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

    dev->netdev_ops = &smc911x_netdev_ops;
#if 0
    dev->watchdog_timeo = msecs_to_jiffies(watchdog);
#endif
    dev->ethtool_ops = &smc911x_ethtool_ops;
#if 0
    INIT_WORK(&lp->phy_configure, smc911x_phy_configure);
#endif
    lp->mii.phy_id_mask  = 0x1f;
    lp->mii.reg_num_mask = 0x1f;
    lp->mii.force_media  = 0;
    lp->mii.full_duplex  = 0;
    lp->mii.dev          = dev;
    lp->mii.mdio_read    = smc911x_phy_read;
    lp->mii.mdio_write   = smc911x_phy_write;

    /*
     * Locate the phy, if any.
     */
    smc911x_phy_detect(dev);

    /* Set default parameters */
    // Fixme: lp->msg_enable = NETIF_MSG_LINK;
    lp->ctl_rfduplx = 1;
    lp->ctl_rspeed  = 100;

#ifdef SMC_DYNAMIC_BUS_CONFIG
    irq_flags = lp->cfg.irq_flags;
#else
    irq_flags = IRQF_SHARED | SMC_IRQ_SENSE;
#endif

    /* Grab the IRQ */
    retval = request_irq(dev->irq, &smc911x_interrupt, irq_flags, dev->name, dev);

    if (retval) {
        goto err_out;
    }

#ifdef SMC_USE_DMA
    lp->rxdma        = SMC_DMA_REQUEST(dev, smc911x_rx_dma_irq);
    lp->txdma        = SMC_DMA_REQUEST(dev, smc911x_tx_dma_irq);
    lp->rxdma_active = 0;
    lp->txdma_active = 0;
    dev->dma         = lp->rxdma;
#endif

    retval = register_netdev(dev);

    if (retval == VMM_OK) {
        /* now, print out the card info, in a short format.. */
        printk("%s: %s (rev %d) IRQ %02X", dev->name, version_string, lp->revision, dev->irq);

#ifdef SMC_USE_DMA

        if (lp->rxdma != -1) {
            printk(" RXDMA %d ", lp->rxdma);
        }

        if (lp->txdma != -1) {
            printk("TXDMA %d", lp->txdma);
        }

#endif
        printk("\n");

        if (!is_valid_ether_addr(dev->dev_addr)) {
            printk(
                "%s: Invalid ethernet MAC address. Please "
                "set using ifconfig\n",
                dev->name);
        } else {
            /* Print the Ethernet address */
            printk("%s: Ethernet addr: ", dev->name);

            for (i = 0; i < 5; i++) {
                printk("%02X:", dev->dev_addr[i]);
            }

            printk("%02X\n", dev->dev_addr[5]);
        }

        if (lp->phy_type == 0) {
            PRINTK("%s: No PHY found\n", dev->name);
        } else if ((lp->phy_type & ~0xff) == LAN911X_INTERNAL_PHY_ID) {
            PRINTK("%s: LAN911x Internal PHY\n", dev->name);
        } else {
            PRINTK("%s: External PHY 0x%08x\n", dev->name, lp->phy_type);
        }
    }

err_out:
#ifdef SMC_USE_DMA

    if (retval) {
        if (lp->rxdma != -1) {
            SMC_DMA_FREE(dev, lp->rxdma);
        }

        if (lp->txdma != -1) {
            SMC_DMA_FREE(dev, lp->txdma);
        }
    }

#endif
    return retval;
}


/**
 * @brief 设备树驱动探测入口
 *
 * @details 分配 net_device 与私有区，把 net_device 暂存到 dev->private，
 *          建立 ndev->vmm_dev 反向指针并复制设备名。随后申请寄存器映射，
 *          解析中断号，并根据 "smsc,irq-active-high" 属性确定中断极性，
 *          在动态总线配置下固定使用 32 位访问，最后调用 smc911x_probe()
 *          完成芯片初始化与注册。分配失败、名字溢出、映射失败或中断缺失
 *          时跳转到对应清理标签，释放已申请的资源。
 *
 * @param[in] dev 匹配到的设备树设备
 *
 * @return 成功返回 0，失败返回负错误码
 *
 * @note smc911x_probe() 失败时直接返回其错误码，既不解除寄存器映射也不
 *       释放已申请的中断。属代码现状，本批仅登记不改。
 */


static int smc911x_driver_probe(vmm_device_t *dev)
{
    int                   rc = VMM_OK;
    struct net_device    *ndev;
    virtual_addr_t        addr;
    struct smc911x_local *lp;

    ndev = alloc_etherdev(sizeof(struct smc911x_local));

    if (!ndev) {
        vmm_printf("%s Failed to allocate netdev for %s\n", __func__, dev->name);
        rc = VMM_ERR_FAIL;
        goto exit_probe;
    }

    dev->private  = (void *)ndev;
    ndev->vmm_dev = dev;

    if (strlcpy(ndev->name, dev->name, sizeof(ndev->name)) >= sizeof(ndev->name)) {
        rc = VMM_ERR_OVERFLOW;
        goto free_ndev;
    }

    lp         = netdev_private(ndev);
    lp->netdev = ndev;

    rc         = vmm_device_tree_request_regmap(dev->of_node, &addr, 0, "SMC911x");

    if (rc) {
        vmm_printf("Failed to ioreamp\n");
        goto free_ndev;
    }

    DBG(SMC_DEBUG_MISC, "vmm_device_tree_regmap success at address 0x%02X\n", addr);
    lp->base  = (void *)addr;

    ndev->irq = irq_of_parse_and_map(dev->of_node, 0);

    if (!ndev->irq) {
        rc = VMM_ERR_FAIL;
        goto free_ioreamp_mem;
    }

    DBG(SMC_DEBUG_MISC, "%s IRQ  0x%02X\n", ndev->name, ndev->irq);

    if (vmm_device_tree_getattr(dev->of_node, "smsc,irq-active-high")) {
        lp->cfg.irq_polarity = SMSC911X_IRQ_POLARITY_ACTIVE_HIGH;
        DBG(SMC_DEBUG_MISC, "%s IRQ polarity is high\n", ndev->name);
    } else {
        lp->cfg.irq_polarity = SMSC911X_IRQ_POLARITY_ACTIVE_LOW;
        DBG(SMC_DEBUG_MISC, "%s IRQ polarity is low\n", ndev->name);
    }

#ifdef SMC_DYNAMIC_BUS_CONFIG
    lp->cfg.flags = SMC911X_USE_32BIT;
#endif

    rc = smc911x_probe(ndev);

    return rc;

free_ioreamp_mem:
    vmm_device_tree_regunmap_release(dev->of_node, addr, 0);
free_ndev:

    if (ndev->private) {
        vmm_free(ndev->private);
    }

    vmm_free(ndev);
exit_probe:
    return rc;
}


/**
 * @brief 设备树驱动移除入口
 *
 * @details 从 dev->private 取回 net_device，若非空则调用
 *          netdev_unregister() 注销，释放私有区与 net_device 本身，并把
 *          dev->private 置空。
 *
 * @param[in] dev 设备树设备
 *
 * @return netdev_unregister() 的结果，无设备时返回 VMM_OK
 *
 * @note 移除路径未释放中断，也未解除 probe 阶段建立的寄存器映射。属代码
 *       现状，本批仅登记不改。
 */


static int smc911x_driver_remove(vmm_device_t *dev)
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

static struct vmm_device_tree_nodeid smc911x_devid_table[] = {
    {.compatible = "smc911x"},
    {/* end of list */},
};

static vmm_driver_t smc911x_driver = {
    .name        = "smc911x_driver",
    .match_table = smc911x_devid_table,
    .probe       = smc911x_driver_probe,
    .remove      = smc911x_driver_remove,
};


/**
 * @brief 驱动模块初始化入口
 *
 * @details 向 VMM 设备模型注册 smc911x_driver，其匹配表只包含
 *          "smc911x" 一个 compatible 字符串。
 *
 * @return 注册结果，0 表示成功，负值表示失败
 */


static int __init smc911x_driver_init(void)
{
    return vmm_device_driver_register_driver(&smc911x_driver);
}


/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */












static void __exit smc911x_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&smc911x_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
