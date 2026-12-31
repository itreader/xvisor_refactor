/**
 * Copyright (c) 2012 Pranavkumar Sawargaonkar.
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
 * You should have received a copy of the GNU General Public
 * License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file smc91c111.c
 * @author Pranavkumar Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief SMSC 91C111 以太网接口模拟器
 * @details 以设备模拟方式向客户机呈现 SMSC 91C111 网卡：按 bank（寄存器组）解码
 * 8/16/32 位 MMIO 读写，维护收发控制寄存器（TCR/RCR/CTR）、分配/释放报文槽位、
 * TX/RX 与 TX 完成 FIFO，并通过 vmm_netport 挂到网络交换机上收发报文；中断电平由
 * int_level 与 int_mask 相与后注入客户机。
 *
 * The source has been largely adapted from QEMU hw/smc91c111.c
 *
 * SMSC 91C111 Ethernet interface emulation
 *
 * Copyright (c) 2005 CodeSourcery, LLC.
 * Written by Paul Brook
 *
 * This code is licensed under the GPL
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <net/vmm_mbuf.h>
#include <net/vmm_net.h>
#include <net/vmm_netport.h>
#include <net/vmm_netswitch.h>
#include <net/vmm_protocol.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC      "SMSC91C111 Emulator"
#define MODULE_AUTHOR    "Pranavkumar Sawargaonkar"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT      smc91c111_emulator_init
#define MODULE_EXIT      smc91c111_emulator_exit

/** @brief 模拟网卡支持的最大报文（字节），也是发送 mbuf 的缓冲大小 */
#define SMC91C111_MTU    2048

/** @name 调试输出宏：未定义 DEBUG_LAN9118 时 DPRINTF 展开为空操作
 * @{
 */
#ifdef DEBUG_LAN9118
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
        vmm_printf(fmt, ##__VA_ARGS__);                                                                                                              \
    } while (0)
#else
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
    } while (0)
#endif
/** @} */

/**
 * @brief 对 32 位数据做字节序翻转（大端/小端互换）
 * @note 本模型当前未参与实际的报文 CRC 计算，该函数在本文件中未被引用。
 * @param data 待翻转的 32 位原始数据（in）
 * @return 翻转后的 32 位数据，即最低字节移到最高字节位置
 */
static inline uint32_t bswap32(uint32_t data)
{
    return (((data & 0xFF) << 24) | ((data & 0xFF00) << 8) | ((data & 0xFF0000) >> 8) | ((data & 0xFF000000) >> 24));
}

/** @brief crc32() 是 crc32_le() 的封装宏，自动把数据指针转成字节指针 */
#define crc32(seed, data, length) crc32_le(seed, (unsigned char const *)(data), length)

/**
 * @brief 按 CRC-32 反射算法（多项式 0xEDB88320）逐字节累计校验值
 * @details 只做“增量累计”，既不预取反也不做最后取反，调用方需自行传入初始值
 * （通常传 ~0）并在需要时自行完成最终变换。
 * @param crc 当前的 CRC 累计初值（in/out 语义：作为本次累计的起点）
 * @param p 待计算数据的首字节指针（in）
 * @param len 待计算的字节长度（单位：字节）
 * @return 累计 len 个字节之后的 CRC 值
 */
static uint32_t crc32_le(uint32_t crc, unsigned char const *p, uint32_t len)
{
    int i;

    while (len--) {
        crc ^= *p++;

        for (i = 0; i < 8; i++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
        }
    }

    return crc;
}

/** @brief 可供分配的 2KB 报文内存页数（即报文槽位总数） */
/* Number of 2k memory pages available.  */
#define NUM_PACKETS 4

/**
 * @brief SMSC 91C111 模拟器的完整设备状态
 */
struct smc91c111_state_info {
    struct vmm_netport *port; /**< 关联的虚拟网口，用于收发与链路状态 */
    vmm_spinlock_t      lock; /**< 设备自旋锁（本文件内未实际加锁） */
    struct vmm_guest   *guest; /**< 所属客户机，中断注入的目标 */
    uint32_t            irq; /**< 客户机中断号（来自设备树 interrupts 属性） */
    bool                link_down; /**< 链路是否断开（由网口 flags 同步而来，仅作记录） */

    uint16_t tcr; /**< 发送控制寄存器（TCR）影子值 */
    uint16_t rcr; /**< 接收控制寄存器（RCR）影子值 */
    uint16_t cr; /**< 配置寄存器（CONFIG）影子值 */
    uint16_t ctr; /**< 控制寄存器（CTR）影子值：自动释放、重载、存储等 */
    uint16_t gpr; /**< 通用目的寄存器（GPR）影子值 */
    uint16_t ptr; /**< 数据指针寄存器（PTR）影子值：含自动递增/页选择等控制位 */
    uint16_t ercv; /**< 早期接收（Early Receive）阈值寄存器影子值 */
    int      bank; /**< 当前寄存器组（bank），取值 0..3 */
    int      packet_num; /**< MMU 报文编号寄存器，指定当前操作的报文槽位 */
    int      tx_alloc; /**< 最近一次 TX 分配的结果槽位；0x80 表示分配失败/待分配 */
    /* Bitmask of allocated packets.  */
    int      allocated; /**< 已分配报文槽位的位掩码，bit i 对应槽位 i */
    int      tx_fifo_len; /**< TX FIFO 当前长度（待发送的报文数） */
    int      tx_fifo[NUM_PACKETS]; /**< TX FIFO，存放待发送报文槽位编号 */
    int      rx_fifo_len; /**< RX FIFO 当前长度（已接收的报文数） */
    int      rx_fifo[NUM_PACKETS]; /**< RX FIFO，存放已接收报文槽位编号 */
    int      tx_fifo_done_len; /**< TX 完成 FIFO 当前长度 */
    int      tx_fifo_done[NUM_PACKETS]; /**< TX 完成 FIFO，存放已发送完成报文槽位编号 */
    /* Packet buffer memory.  */
    uint8_t  data[NUM_PACKETS][2048]; /**< 报文缓冲内存，每个槽位 2KB */
    uint8_t  int_level; /**< 当前已置位的中断源集合 */
    uint8_t  int_mask; /**< 中断屏蔽集合，与 int_level 相与后决定中断电平 */
    uint8_t  mac[6]; /**< 网卡 MAC 地址 */
};

/** @brief smc91c111_state_info 的别名，便于在函数中引用设备状态 */
typedef struct smc91c111_state_info smc91c111_state;

/** @name RCR（接收控制寄存器）位定义
 * @{
 */
#define RCR_SOFT_RST     0x8000 /**< 软件复位位：置位时设备处于复位状态，丢弃收到的报文 */
#define RCR_STRIP_CRC    0x0200 /**< 1=接收时剥离帧尾 CRC */
#define RCR_RXEN         0x0100 /**< 接收使能位 */
/** @} */

/** @name TCR（发送控制寄存器）位定义
 * @{
 */
#define TCR_EPH_LOOP     0x2000 /**< EPH 内部环回 */
#define TCR_NOCRC        0x0100 /**< 1=不追加 CRC */
#define TCR_PAD_EN       0x0080 /**< 1=对不足 64 字节的帧自动补零填充 */
#define TCR_FORCOL       0x0004 /**< 强制冲突 */
#define TCR_LOOP         0x0002 /**< 发送环回 */
#define TCR_TXEN         0x0001 /**< 发送使能位 */
/** @} */

/** @name 中断源位定义（int_level / int_mask 的各位）
 * @{
 */
#define INT_MD           0x80 /**< 内存管理（MD）中断 */
#define INT_ERCV         0x40 /**< 早期接收中断 */
#define INT_EPH          0x20 /**< EPH 中断 */
#define INT_RX_OVRN      0x10 /**< 接收溢出中断 */
#define INT_ALLOC        0x08 /**< 报文分配完成中断 */
#define INT_TX_EMPTY     0x04 /**< TX FIFO 空中断 */
#define INT_TX           0x02 /**< 发送完成中断 */
#define INT_RCV          0x01 /**< 接收完成中断 */
/** @} */

/** @name CTR（控制寄存器）位定义
 * @{
 */
#define CTR_AUTO_RELEASE 0x0800 /**< 1=发送后自动释放报文槽位 */
#define CTR_RELOAD       0x0002 /**< 重载 EEPROM（本模型未实现） */
#define CTR_STORE        0x0001 /**< 存储到 EEPROM（本模型未实现） */
/** @} */

/** @name 接收状态字（RS_）位定义，写入 RX 报文头部的状态字段
 * @{
 */
#define RS_ALGNERR       0x8000 /**< 对齐错误 */
#define RS_BRODCAST      0x4000 /**< 广播帧 */
#define RS_BADCRC        0x2000 /**< CRC 校验错误 */
#define RS_ODDFRAME      0x1000 /**< 奇数字节长度的帧 */
#define RS_TOOLONG       0x0800 /**< 帧过长（> 1518 字节） */
#define RS_TOOSHORT      0x0400 /**< 帧过短 */
#define RS_MULTICAST     0x0001 /**< 组播帧 */
/** @} */

/**
 * @brief 依据 int_level 与 int_mask 计算中断电平并注入客户机
 * @details 先按 FIFO 状态补位置位：TX FIFO 空时置 INT_TX_EMPTY，TX 完成 FIFO 非空时置
 * INT_TX；中断电平取 (int_level & int_mask) != 0，再调用中断注入接口输出到 guest 的 irq。
 * @param s 设备状态指针（in/out：读写 int_level，并使用 guest、irq 注入中断）
 */
static void smc91c111_update(smc91c111_state *s)
{
    int level;

    if (s->tx_fifo_len == 0) {
        s->int_level |= INT_TX_EMPTY;
    }

    if (s->tx_fifo_done_len != 0) {
        s->int_level |= INT_TX;
    }

    level = (s->int_level & s->int_mask) != 0;

    vmm_device_emulate_emulate_irq(s->guest, s->irq, level);
}

/**
 * @brief 尝试分配一个空闲报文槽位
 * @details 若所有槽位（NUM_PACKETS 个）都已分配则失败；否则从低位开始找到第一个空闲
 * 槽位并置位其分配掩码。
 * @param s 设备状态指针（in/out：读取并更新 allocated 位掩码）
 * @return 成功时返回分配到的槽位编号（0..NUM_PACKETS-1）；无空闲槽位时返回 0x80
 */
static int smc91c111_allocate_packet(smc91c111_state *s)
{
    int i;

    if (s->allocated == (1 << NUM_PACKETS) - 1) {
        return 0x80;
    }

    for (i = 0; i < NUM_PACKETS; i++) {
        if ((s->allocated & (1 << i)) == 0) {
            break;
        }
    }

    s->allocated |= 1 << i;
    return i;
}

/**
 * @brief 处理一次待定的 TX 报文分配
 * @details 调用分配函数得到槽位并记入 tx_alloc；若分配失败（0x80）则直接返回不产生中断，
 * 否则置 INT_ALLOC 位并刷新中断输出。
 * @param s 设备状态指针（in/out：更新 tx_alloc、int_level）
 */
static void smc91c111_tx_alloc(smc91c111_state *s)
{
    s->tx_alloc = smc91c111_allocate_packet(s);

    if (s->tx_alloc == 0x80) {
        return;
    }

    s->int_level |= INT_ALLOC;
    smc91c111_update(s);
}

/**
 * @brief 从 RX FIFO 头部取出一个报文槽位
 * @details 先将 rx_fifo_len 减一并把后续项前移；仍有剩余报文时置 INT_RCV（还有数据可读），
 * 否则清除 INT_RCV，最后刷新中断输出。
 * @param s 设备状态指针（in/out：更新 rx_fifo、rx_fifo_len、int_level）
 */
static void smc91c111_pop_rx_fifo(smc91c111_state *s)
{
    int i;

    s->rx_fifo_len--;

    if (s->rx_fifo_len) {
        for (i = 0; i < s->rx_fifo_len; i++) {
            s->rx_fifo[i] = s->rx_fifo[i + 1];
        }

        s->int_level |= INT_RCV;
    } else {
        s->int_level &= ~INT_RCV;
    }

    smc91c111_update(s);
}

/**
 * @brief 从 TX 完成 FIFO 头部取出一个已发送完成的报文槽位
 * @details FIFO 为空时直接返回；否则将长度减一并把后续项前移。本函数不刷新中断状态。
 * @param s 设备状态指针（in/out：更新 tx_fifo_done、tx_fifo_done_len）
 */
static void smc91c111_pop_tx_fifo_done(smc91c111_state *s)
{
    int i;

    if (s->tx_fifo_done_len == 0) {
        return;
    }

    s->tx_fifo_done_len--;

    for (i = 0; i < s->tx_fifo_done_len; i++) {
        s->tx_fifo_done[i] = s->tx_fifo_done[i + 1];
    }
}

/**
 * @brief 释放某个报文槽位所占用的内存
 * @details 清除该槽位的分配位；若此前有挂起的 TX 分配请求（tx_alloc==0x80），则趁机完成
 * 一次分配。
 * @param s 设备状态指针（in/out：更新 allocated，可能触发 tx_alloc）
 * @param packet 要释放的报文槽位编号（in）
 */
static void smc91c111_release_packet(smc91c111_state *s, int packet)
{
    s->allocated &= ~(1 << packet);

    if (s->tx_alloc == 0x80) {
        smc91c111_tx_alloc(s);
    }
}

/**
 * @brief 冲刷 TX FIFO，把已排队的报文逐个发送出去
 * @details 仅当 TCR 的发送使能位（TCR_TXEN）置位且 TX FIFO 非空时才处理。对每个报文：
 * 在缓冲头部写入状态字 0x0140，读取 2 字节长度（小端）并减去 6 字节头尾开销得到净荷
 * 长度，按控制字节 bit5 决定是否再补 1 字节；若长度不足 64 且开启 TCR_PAD_EN 则补零到
 * 64。随后依 CTR_AUTO_RELEASE 决定立即释放槽位还是把槽位号压入 TX 完成 FIFO，最后分配
 * 一个 SMC91C111_MTU 大小的 mbuf、拷贝净荷并经 vmm_port2switch_xfer_mbuf 发出。处理完
 * 清空 tx_fifo_len 并刷新中断。
 * @note 追加 CRC 的代码被 `#if 0` 关闭，本模型不计算帧尾 CRC。
 * @param s 设备状态指针（in/out：读写 tcr/ctr、各 FIFO、data 缓冲与 allocated）
 */
static void smc91c111_do_tx(smc91c111_state *s)
{
    int              i;
    int              len;
    int              control;
    int              packetnum;
    uint8_t         *p;
    struct vmm_mbuf *mbuf;
    uint8_t         *buf;

    if ((s->tcr & TCR_TXEN) == 0) {
        return;
    }

    if (s->tx_fifo_len == 0) {
        return;
    }

    for (i = 0; i < s->tx_fifo_len; i++) {
        packetnum = s->tx_fifo[i];
        p         = &s->data[packetnum][0];
        /* Set status word.  */
        *(p++)    = 0x01;
        *(p++)    = 0x40;
        len       = *(p++);
        len |= ((int)*(p++)) << 8;
        len -= 6;
        control = p[len + 1];

        if (control & 0x20) {
            len++;
        }

        /* ??? This overwrites the data following the buffer.
           Don't know what real hardware does.  */
        if (len < 64 && (s->tcr & TCR_PAD_EN)) {
            memset(p + len, 0, 64 - len);
            len = 64;
        }

#if 0
        {
            int add_crc;

            /* The card is supposed to append the CRC to the frame.
               However none of the other network traffic has the CRC
               appended.  Suspect this is low level ethernet detail we
               don't need to worry about.  */
            add_crc = (control & 0x10) || (s->tcr & TCR_NOCRC) == 0;

            if (add_crc) {
                uint32_t crc;

                crc = crc32(~0, p, len);
                memcpy(p + len, &crc, 4);
                len += 4;
            }
        }
#endif

        if (s->ctr & CTR_AUTO_RELEASE) {
            /* Race?  */
            smc91c111_release_packet(s, packetnum);
        } else if (s->tx_fifo_done_len < NUM_PACKETS) {
            s->tx_fifo_done[s->tx_fifo_done_len++] = packetnum;
        }

        MGETHDR(mbuf, 0, 0);
        MEXTMALLOC(mbuf, SMC91C111_MTU, 0);
        mbuf->m_len = len;
        buf         = mtod(mbuf, uint8_t *);
        memcpy(buf, p, len);

        vmm_port2switch_xfer_mbuf(s->port, mbuf);
    }

    s->tx_fifo_len = 0;
    smc91c111_update(s);
}

/**
 * @brief 把一个报文槽位追加到 TX FIFO 并立即尝试发送
 * @details TX FIFO 已满（NUM_PACKETS）时直接返回；否则入队后调用 smc91c111_do_tx 冲刷。
 * @param s 设备状态指针（in/out：更新 tx_fifo、tx_fifo_len）
 * @param packet 要加入发送队列的报文槽位编号（in）
 */
static void smc91c111_queue_tx(smc91c111_state *s, int packet)
{
    if (s->tx_fifo_len == NUM_PACKETS) {
        return;
    }

    s->tx_fifo[s->tx_fifo_len++] = packet;
    smc91c111_do_tx(s);
}

/**
 * @brief 网口“是否可接收”查询：取决于接收是否使能以及是否还有空闲报文槽位
 * @details 接收被关闭（RCR_RXEN 未置位）或处于软件复位（RCR_SOFT_RST）时返回 1，让上层
 * 继续投递以便被 smc91c111_receive 丢弃；否则当所有槽位都已占用时返回 0 以施加背压。
 * @param port 查询的虚拟网口（in：通过 private 取出设备状态）
 * @return 可接收（或应丢弃）时返回 1；槽位耗尽需背压时返回 0
 */
static int smc91c111_can_receive(struct vmm_netport *port)
{
    smc91c111_state *s = port->private;

    if ((s->rcr & RCR_RXEN) == 0 || (s->rcr & RCR_SOFT_RST)) {
        return 1;
    }

    if (s->allocated == (1 << NUM_PACKETS) - 1) {
        return 0;
    }

    return 1;
}

// static ssize_t smc91c111_receive(VLANClientState *nc, const uint8_t *buf, size_t size)
/**
 * @brief 把交换机收到的以太网帧写入某个 RX 报文槽位并产生接收中断
 * @details 先取 mbuf 首字节与 m_len 作为帧数据与长度（FIXME：未处理链式/分片 mbuf）。
 * 接收被关闭或处于软件复位、组装后的 packetsize 超过 2048、或无空闲槽位时均返回 -1 丢弃。
 * 短于 64 字节的帧按补零处理，packetsize 会取偶并加上 6 字节头尾（以及可选 CRC 4 字节）。
 * 随后写入状态字（>1518 置 RS_TOOLONG、奇数长度置 RS_ODDFRAME）、拷贝帧数据、补零、按需
 * 追加 CRC 并写尾部对齐字节，最后置 INT_RCV 并刷新中断。
 * @param s 设备状态指针（in/out：读写 rcr、rx_fifo、allocated、data、int_level）
 * @param mbuf 交换机投递过来的接收报文（in：仅取首段连续数据，不在此释放）
 * @return 成功时返回帧字节长度（size）；接收未使能/复位、超长或无空闲槽位时返回 -1
 */
static int smc91c111_receive(smc91c111_state *s, struct vmm_mbuf *mbuf)
{
    int      status;
    int      packetsize;
    uint32_t crc;
    int      packetnum;
    uint8_t *p;

    /* FIXME: Handle chained/fragmented mbufs */
    uint8_t *buf  = mtod(mbuf, uint8_t *);
    uint32_t size = mbuf->m_len;

    if ((s->rcr & RCR_RXEN) == 0 || (s->rcr & RCR_SOFT_RST)) {
        return -1;
    }

    /* Short packets are padded with zeros.  Receiving a packet
       < 64 bytes long is considered an error condition.  */
    if (size < 64) {
        packetsize = 64;
    } else {
        packetsize = (size & ~1);
    }

    packetsize += 6;
    crc = (s->rcr & RCR_STRIP_CRC) == 0;

    if (crc) {
        packetsize += 4;
    }

    /* TODO: Flag overrun and receive errors.  */
    if (packetsize > 2048) {
        return -1;
    }

    packetnum = smc91c111_allocate_packet(s);

    if (packetnum == 0x80) {
        return -1;
    }

    s->rx_fifo[s->rx_fifo_len++] = packetnum;

    p                            = &s->data[packetnum][0];
    /* ??? Multicast packets?  */
    status                       = 0;

    if (size > 1518) {
        status |= RS_TOOLONG;
    }

    if (size & 1) {
        status |= RS_ODDFRAME;
    }

    *(p++) = status & 0xff;
    *(p++) = status >> 8;
    *(p++) = packetsize & 0xff;
    *(p++) = packetsize >> 8;
    memcpy(p, buf, size & ~1);
    p += (size & ~1);

    /* Pad short packets.  */
    if (size < 64) {
        int pad;

        if (size & 1) {
            *(p++) = buf[size - 1];
        }

        pad = 64 - size;
        memset(p, 0, pad);
        p += pad;
        size = 64;
    }

    /* It's not clear if the CRC should go before or after the last byte in
       odd sized packets.  Linux disables the CRC, so that's no help.
       The pictures in the documentation show the CRC aligned on a 16-bit
       boundary before the last odd byte, so that's what we do.  */
    if (crc) {
        crc    = crc32(~0, buf, size);
        *(p++) = crc & 0xff;
        crc >>= 8;
        *(p++) = crc & 0xff;
        crc >>= 8;
        *(p++) = crc & 0xff;
        crc >>= 8;
        *(p++) = crc & 0xff;
    }

    if (size & 1) {
        *(p++) = buf[size - 1];
        *p     = 0x60;
    } else {
        *(p++) = 0;
        *p     = 0x40;
    }

    /* TODO: Raise early RX interrupt?  */
    s->int_level |= INT_RCV;
    smc91c111_update(s);

    return size;
}

/**
 * @brief 网口链路变化回调：把网口 UP/DOWN 标志转换为设备内部的 link_down
 * @param port 发生链路状态变化的虚拟网口（in：读取其 flags 与 private）
 */
static void smc91c111_set_link(struct vmm_netport *port)
{
    smc91c111_state *s = (smc91c111_state *)port->private;

    s->link_down       = !(port->flags & VMM_NETPORT_LINK_UP);
}

/**
 * @brief 网络交换机下发报文到本网口的处理入口
 * @details 若报文是分片/链式 mbuf，先线性化：按 min(SMC91C111_MTU, m_pktlen) 复制到一个
 * 新分配的连续缓冲，释放原 mbuf 并用 MEXTADD 重新挂接；随后交给 smc91c111_receive 写入
 * RX 槽位，无论是否成功入队都会 m_freem 释放报文。
 * @note smc91c111_receive 的返回值被忽略，被丢弃的报文不会通知发送方。
 * @param port 收包的虚拟网口（in：通过 private 取出设备状态）
 * @param mbuf 交换机投递过来的报文（in：本函数负责释放，函数返回后不得再使用）
 * @return 恒为 VMM_OK
 */
static int smc91c111_switch2port_xfer(struct vmm_netport *port, struct vmm_mbuf *mbuf)
{
    int              rc = VMM_OK;
    smc91c111_state *s  = port->private;
    char            *buf;
    int              len;

    if (mbuf->m_next) {
        /* Cannot avoid a copy in case of fragmented mbuf data */
        len = min(SMC91C111_MTU, mbuf->m_pktlen);
        buf = vmm_malloc(len);
        m_copydata(mbuf, 0, len, buf);
        m_freem(mbuf);
        MGETHDR(mbuf, 0, 0);
        MEXTADD(mbuf, buf, len, 0, 0);
    }

    DPRINTF("SMC91C111: RX(data: 0x%8X, len: %d)\n", mbuf->m_data, mbuf->m_len);
    smc91c111_receive(s, mbuf);
    m_freem(mbuf);

    return rc;
}

/**
 * @brief 复位设备，把各寄存器与 FIFO 恢复到上电默认值
 * @details 清空 bank、各 FIFO 长度与分配掩码，恢复 TCR/RCR/CR/CTR/PTR/ERCV 等影子值，
 * int_level 置为 INT_TX_EMPTY、int_mask 清零，最后刷新中断输出。
 * @param s 设备状态指针（in/out：重置其全部寄存器与 FIFO 状态字段）
 * @return 恒为 VMM_OK
 */
static int smc91c111_reset(smc91c111_state *s)
{
    s->bank             = 0;
    s->tx_fifo_len      = 0;
    s->tx_fifo_done_len = 0;
    s->rx_fifo_len      = 0;
    s->allocated        = 0;
    s->packet_num       = 0;
    s->tx_alloc         = 0;
    s->tcr              = 0;
    s->rcr              = 0;
    s->cr               = 0xa0b1;
    s->ctr              = 0x1210;
    s->ptr              = 0;
    s->ercv             = 0x1f;
    s->int_level        = INT_TX_EMPTY;
    s->int_mask         = 0;
    smc91c111_update(s);

    return VMM_OK;
}

/**
 * @brief 模拟设备 8 位读入口：按当前 bank 解码寄存器并输出一字节
 * @details 偏移取低 4 位；offset 14 返回当前 bank，offset 15 返回固定 0x33。其余按
 * bank 0..3 分别读取 TCR/RCR/EPH 状态/内存容量/空闲槽位数、CONFIG/IA/GPR/CTR、
 * MMU 结果（Packet Number、Allocation Result、TX/RX FIFO 头、PTR、Data 窗口、中断状态与
 * 屏蔽）、多播表/管理接口/版本/ERCV 等。未识别的寄存器返回错误并打印日志。
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in：取低 4 位后与当前 bank 组合定位寄存器）
 * @param dst 输出参数，保存读回的低 8 位（out，仅在识别到寄存器时写入）
 * @return 成功返回 VMM_OK；访问未定义寄存器返回 VMM_ERR_INVALID
 */
static int smc91c111_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int              rc = VMM_OK;
    smc91c111_state *s  = (smc91c111_state *)edev->private;

    offset              = offset & 0xf;

    if (offset == 14) {
        *dst = s->bank;
        return rc;
    }

    if (offset == 15) {
        *dst = 0x33;
        return rc;
    }

    switch (s->bank) {
        case 0:
            switch (offset) {
                case 0: /* TCR */
                    *dst = s->tcr & 0xff;
                    break;

                case 1:
                    *dst = s->tcr >> 8;
                    break;

                case 2: /* EPH Status */
                    *dst = 0;
                    break;

                case 3:
                    *dst = 0x40;
                    break;

                case 4: /* RCR */
                    *dst = s->rcr & 0xff;
                    break;

                case 5:
                    *dst = s->rcr >> 8;
                    break;

                case 6: /* Counter */
                case 7:
                    /* Not implemented.  */
                    *dst = 0;
                    break;

                case 8: /* Memory size.  */
                    *dst = NUM_PACKETS;
                    break;

                case 9: /* Free memory available.  */
                {
                    int i, n;
                    n = 0;

                    for (i = 0; i < NUM_PACKETS; i++) {
                        if (s->allocated & (1 << i)) {
                            n++;
                        }
                    }

                    *dst = n;
                    break;
                }

                case 10:
                case 11: /* RPCR */
                    /* Not implemented.  */
                    *dst = 0;
                    break;

                case 12:
                case 13: /* Reserved */
                    *dst = 0;
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 1:
            switch (offset) {
                case 0: /* CONFIG */
                    *dst = s->cr & 0xff;
                    break;

                case 1:
                    *dst = s->cr >> 8;
                    break;

                case 2:
                case 3: /* BASE */
                    /* Not implemented.  */
                    *dst = 0;
                    break;

                case 4:
                case 5:
                case 6:
                case 7:
                case 8:
                case 9: /* IA */
                    *dst = s->mac[offset - 4];
                    break;

                case 10: /* General Purpose */
                    *dst = s->gpr & 0xff;
                    break;

                case 11:
                    *dst = s->gpr >> 8;
                    break;

                case 12: /* Control */
                    *dst = s->ctr & 0xff;
                    break;

                case 13:
                    *dst = s->ctr >> 8;
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 2:
            switch (offset) {
                case 0:
                case 1: /* MMUCR Busy bit.  */
                    *dst = 0;
                    break;

                case 2: /* Packet Number.  */
                    *dst = s->packet_num;
                    break;

                case 3: /* Allocation Result.  */
                    *dst = s->tx_alloc;
                    break;

                case 4: /* TX FIFO */
                    if (s->tx_fifo_done_len == 0) {
                        *dst = 0x80;
                    } else {
                        *dst = s->tx_fifo_done[0];
                    }

                    break;

                case 5: /* RX FIFO */
                    if (s->rx_fifo_len == 0) {
                        *dst = 0x80;
                    } else {
                        *dst = s->rx_fifo[0];
                    }

                    break;

                case 6: /* Pointer */
                    *dst = s->ptr & 0xff;
                    break;

                case 7:
                    *dst = (s->ptr >> 8) & 0xf7;
                    break;

                case 8:
                case 9:
                case 10:
                case 11: /* Data */
                {
                    int p, n;

                    if (s->ptr & 0x8000) {
                        n = s->rx_fifo[0];
                    } else {
                        n = s->packet_num;
                    }

                    p = s->ptr & 0x07ff;

                    if (s->ptr & 0x4000) {
                        s->ptr = (s->ptr & 0xf800) | ((s->ptr + 1) & 0x07ff);
                    } else {
                        p += (offset & 3);
                    }

                    *dst = s->data[n][p];
                    break;
                }

                case 12: /* Interrupt status.  */
                    *dst = s->int_level;
                    break;

                case 13: /* Interrupt mask.  */
                    *dst = s->int_mask;
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 3:
            switch (offset) {
                case 0:
                case 1:
                case 2:
                case 3:
                case 4:
                case 5:
                case 6:
                case 7:
                    /* Multicast table.  */
                    /* Not implemented.  */
                    *dst = 0;
                    break;

                case 8: /* Management Interface.  */
                    /* Not implemented.  */
                    *dst = 0x30;
                    break;

                case 9:
                    *dst = 0x33;
                    break;

                case 10: /* Revision.  */
                    *dst = 0x91;
                    break;

                case 11:
                    *dst = 0x33;
                    break;

                case 12:
                    *dst = s->ercv;
                    break;

                case 13:
                    *dst = 0;
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            }

            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    if (rc == VMM_ERR_INVALID) {
        vmm_printf("%s: Bad reg %d:%x\n", __func__, s->bank, (int)offset);
    }

    return rc;
}

/**
 * @brief 模拟设备 16 位读入口：按小端组合两次 8 位读
 * @details 先读 offset 得到低字节，再读 offset+1 得到高字节；任一次读失败即透传其错误码。
 * @param edev 被访问的模拟设备（in：透传给 smc91c111_emulator_read8）
 * @param offset 字节偏移（in，指向 16 位寄存器的低字节地址）
 * @param dst 输出参数，保存组合后的 16 位值（out，仅在两次读均成功时写入）
 * @return 成功返回 VMM_OK；任一 8 位读失败时透传其错误码（VMM_ERR_INVALID）
 */
static int smc91c111_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int     rc;
    uint8_t val;

    rc = smc91c111_emulator_read8(edev, offset, &val);

    if (rc) {
        return rc;
    }

    *dst = val;

    rc   = smc91c111_emulator_read8(edev, offset + 1, &val);

    if (rc) {
        return rc;
    }

    *dst |= ((uint16_t)val << 8);

    return VMM_OK;
}

/**
 * @brief 模拟设备 32 位读入口：按小端组合两次 16 位读
 * @details 先读 offset 得到低半字，再读 offset+2 得到高半字；任一次读失败即透传其错误码。
 * @param edev 被访问的模拟设备（in：透传给 smc91c111_emulator_read16）
 * @param offset 字节偏移（in，指向 32 位寄存器的低半字地址）
 * @param dst 输出参数，保存组合后的 32 位值（out，仅在两次读均成功时写入）
 * @return 成功返回 VMM_OK；任一 16 位读失败时透传其错误码
 */
static int smc91c111_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    int      rc;
    uint16_t val;

    rc = smc91c111_emulator_read16(edev, offset, &val);

    if (rc) {
        return rc;
    }

    *dst = val;

    rc   = smc91c111_emulator_read16(edev, offset + 2, &val);

    if (rc) {
        return rc;
    }

    *dst |= ((uint32_t)val << 16);

    return VMM_OK;
}

/** @name 16 位寄存器拆半写入宏：分别更新指名字段的低/高字节
 * @{
 */
#define SET_LOW(name, val)  s->name = (s->name & 0xff00) | val
#define SET_HIGH(name, val) s->name = (s->name & 0xff) | (val << 8)
/** @} */

/**
 * @brief 模拟设备 8 位写入口：按当前 bank 解码寄存器并写入一字节
 * @details 偏移取低 4 位；offset 14 选择 bank，offset 15 忽略。其余按 bank 0..3 分别：
 * bank0 写 TCR/RCR（RCR 高字节含 RCR_SOFT_RST 时触发复位）、RPCR/保留位忽略；bank1 写
 * CONFIG/GPR/CTR（CTR 低位为 1/2 时打印 EEPROM 存储/重载未实现）与 BASE/IA 忽略；bank2
 * 依据 MMU 命令高 3 位执行分配/复位 MMU/弹出或释放 RX FIFO/释放/入队 TX/复位 TX FIFO 等
 * 操作，并处理 Packet Number、PTR、Data 窗口写、中断 ACK（写 1 清除 int_level 的 0xd6 位，
 * 含 INT_TX 时弹出 TX 完成 FIFO）与中断屏蔽；bank3 的多播表/管理接口未实现、ERCV 取低 5 位。
 * @note bank3 case 12 写入 s->ercv 后缺少 break，会贯穿（fall-through）到 case 13。
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in：取低 4 位后与当前 bank 组合定位寄存器）
 * @param value 要写入的 8 位数据（in）
 * @return 成功返回 VMM_OK；访问未定义寄存器返回 VMM_ERR_INVALID
 */
static int smc91c111_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t value)
{
    int              rc = VMM_OK;
    smc91c111_state *s  = (smc91c111_state *)edev->private;

    offset              = offset & 0xf;

    if (offset == 14) {
        s->bank = value;
        return rc;
    }

    if (offset == 15) {
        /* Igonre it. */
        return rc;
    }

    switch (s->bank) {
        case 0:
            switch (offset) {
                case 0: /* TCR */
                    SET_LOW(tcr, value);
                    break;

                case 1:
                    SET_HIGH(tcr, value);
                    break;

                case 4: /* RCR */
                    SET_LOW(rcr, value);
                    break;

                case 5:
                    SET_HIGH(rcr, value);

                    if (s->rcr & RCR_SOFT_RST) {
                        smc91c111_reset(s);
                    }

                    break;

                case 10:
                case 11: /* RPCR */
                    /* Ignored */
                    break;

                case 12:
                case 13: /* Reserved */
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 1:
            switch (offset) {
                case 0: /* CONFIG */
                    SET_LOW(cr, value);
                    break;

                case 1:
                    SET_HIGH(cr, value);
                    break;

                case 2:
                case 3: /* BASE */
                case 4:
                case 5:
                case 6:
                case 7:
                case 8:
                case 9: /* IA */
                    /* Not implemented.  */
                    break;

                case 10: /* Genral Purpose */
                    SET_LOW(gpr, value);
                    break;

                case 11:
                    SET_HIGH(gpr, value);
                    break;

                case 12: /* Control */
                    if (value & 1) {
                        vmm_printf("smc91c111:EEPROM store "
                                   "not implemented\n");
                    }

                    if (value & 2) {
                        vmm_printf("smc91c111:EEPROM reload "
                                   "not implemented\n");
                    }

                    value &= ~3;
                    SET_LOW(ctr, value);
                    break;

                case 13:
                    SET_HIGH(ctr, value);
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 2:
            switch (offset) {
                case 0:         /* MMU Command */
                    switch (value >> 5) {
                        case 0: /* no-op */
                            break;

                        case 1: /* Allocate for TX.  */
                            s->tx_alloc = 0x80;
                            s->int_level &= ~INT_ALLOC;
                            smc91c111_update(s);
                            smc91c111_tx_alloc(s);
                            break;

                        case 2: /* Reset MMU.  */
                            s->allocated        = 0;
                            s->tx_fifo_len      = 0;
                            s->tx_fifo_done_len = 0;
                            s->rx_fifo_len      = 0;
                            s->tx_alloc         = 0;
                            break;

                        case 3: /* Remove from RX FIFO.  */
                            smc91c111_pop_rx_fifo(s);
                            break;

                        case 4: /* Remove from RX FIFO and release.  */
                            if (s->rx_fifo_len > 0) {
                                smc91c111_release_packet(s, s->rx_fifo[0]);
                            }

                            smc91c111_pop_rx_fifo(s);
                            break;

                        case 5: /* Release.  */
                            smc91c111_release_packet(s, s->packet_num);
                            break;

                        case 6: /* Add to TX FIFO.  */
                            smc91c111_queue_tx(s, s->packet_num);
                            break;

                        case 7: /* Reset TX FIFO.  */
                            s->tx_fifo_len      = 0;
                            s->tx_fifo_done_len = 0;
                            break;

                        default:
                            rc = VMM_ERR_INVALID;
                            break;
                    }

                    break;

                case 1:
                    /* Ignore.  */
                    break;

                case 2: /* Packet Number Register */
                    s->packet_num = value;
                    break;

                case 3:
                case 4:
                case 5:
                    /* Should be readonly, but linux writes to them anyway.
                     * Ignore it.
                     */
                    break;

                case 6: /* Pointer */
                    SET_LOW(ptr, value);
                    break;

                case 7:
                    SET_HIGH(ptr, value);
                    break;

                case 8:
                case 9:
                case 10:
                case 11: /* Data */
                {
                    int p, n;

                    if (s->ptr & 0x8000) {
                        n = s->rx_fifo[0];
                    } else {
                        n = s->packet_num;
                    }

                    p = s->ptr & 0x07ff;

                    if (s->ptr & 0x4000) {
                        s->ptr = (s->ptr & 0xf800) | ((s->ptr + 1) & 0x7ff);
                    } else {
                        p += (offset & 3);
                    }

                    s->data[n][p] = value;
                } break;

                case 12: /* Interrupt ACK.  */
                    s->int_level &= ~(value & 0xd6);

                    if (value & INT_TX) {
                        smc91c111_pop_tx_fifo_done(s);
                    }

                    smc91c111_update(s);
                    break;

                case 13: /* Interrupt mask.  */
                    s->int_mask = value;
                    smc91c111_update(s);
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        case 3:
            switch (offset) {
                case 0:
                case 1:
                case 2:
                case 3:
                case 4:
                case 5:
                case 6:
                case 7:
                    /* Multicast table.  */
                    /* Not implemented.  */
                    break;

                case 8:
                case 9: /* Management Interface.  */
                    /* Not implemented.  */
                    break;

                case 12: /* Early receive.  */
                    s->ercv = value & 0x1f;

                case 13:
                    /* Ignore.  */
                    break;

                default:
                    rc = VMM_ERR_INVALID;
                    break;
            };

            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    if (rc == VMM_ERR_INVALID) {
        vmm_printf("%s: Bad reg %d:%x\n", __func__, s->bank, (int)offset);
    }

    return rc;
}

/**
 * @brief 模拟设备 16 位写入口：按小端拆成两次 8 位写
 * @details 先写低字节到 offset，再写高字节到 offset+1；任一次写失败即透传其错误码。
 * @param edev 被访问的模拟设备（in：透传给 smc91c111_emulator_write8）
 * @param offset 字节偏移（in，指向 16 位寄存器的低字节地址）
 * @param value 要写入的 16 位数据（in）
 * @return 成功返回 VMM_OK；任一 8 位写失败时透传其错误码
 */
static int smc91c111_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t value)
{
    int rc;

    rc = smc91c111_emulator_write8(edev, offset, value & 0xff);

    if (rc) {
        return rc;
    }

    rc = smc91c111_emulator_write8(edev, offset + 1, value >> 8);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 模拟设备 32 位写入口：按小端拆成两次 16 位写
 * @details 对 offset 0xc 的特殊处理：向其做 32 位写时高半字实际落在 bank 选择寄存器
 * （offset 0xe），因此跳过低半字、只把高 16 位写到 offset+2；其余地址正常先写低 16 位、
 * 再写高 16 位。任一 16 位写失败即透传其错误码。
 * @param edev 被访问的模拟设备（in：透传给 smc91c111_emulator_write16）
 * @param offset 字节偏移（in，指向 32 位访问的起始地址）
 * @param value 要写入的 32 位数据（in）
 * @return 成功返回 VMM_OK；任一 16 位写失败时透传其错误码
 */
static int smc91c111_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t value)
{
    int rc;

    /* 32-bit writes to offset 0xc only actually
     * write to the bank select register (offset 0xe)
     */
    if (offset != 0xc) {
        rc = smc91c111_emulator_write16(edev, offset, value & 0xffff);

        if (rc) {
            return rc;
        }
    }

    rc = smc91c111_emulator_write16(edev, offset + 2, value >> 16);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 模拟设备复位入口：取出设备状态后调用 smc91c111_reset
 * @param edev 被复位的模拟设备（in：通过 private 取出设备状态）
 * @return 透传 smc91c111_reset 的结果，恒为 VMM_OK
 */
static int smc91c111_emulator_reset(vmm_emulate_device_t *edev)
{
    smc91c111_state *s = edev->private;

    return smc91c111_reset(s);
}

/**
 * @brief 探测并创建 SMSC 91C111 模拟设备实例
 * @details 流程：分配并清零设备状态；从设备树 interrupts 属性读取中断号；记录所属客户机、
 * 初始化自旋锁并把状态挂到 edev->private；以“客户机名+路径分隔+节点名”分配虚拟网口，设置
 * MTU 为 SMC91C111_MTU 并注册链路变化/可接收/交换机下发三个回调后注册网口；若设备树带
 * "switch" 属性则把网口加入指定网络交换机；最后用网口当前 MAC 初始化 mac 数组。
 * @note 设备树 "switch" 指定的交换机不存在时调用 vmm_panic 终止。
 * @param guest 拥有该设备的客户机（in，保存到 s->guest 并参与网口命名）
 * @param edev 匹配到的模拟设备（out：成功时其 private 指向新分配的设备状态）
 * @param eid 设备树匹配项（in，本函数未使用，匹配信息已由框架给出）
 * @return 成功返回 VMM_OK；状态分配失败返回 VMM_ERR_NOMEM；读取中断号失败返回其错误码；
 *         网口分配失败返回 VMM_ERR_FAIL；注册网口失败返回其错误码
 */
static int smc91c111_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                   rc = VMM_OK, i = 0;
    char                  tname[64];
    const char           *attr;
    struct vmm_netswitch *nsw;
    smc91c111_state      *s = NULL;

    s                       = vmm_zalloc(sizeof(smc91c111_state));

    if (!s) {
        vmm_printf("%s: state alloc failed\n", __func__);
        rc = VMM_ERR_NOMEM;
        goto smc91c111_probe_done;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        vmm_printf("%s: no interrupts found\n", __func__);
        goto smc91c111_probe_failed;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);
    edev->private = s;

    vmm_sprintf(tname, "%s%s%s", guest->name, VMM_DEVICE_TREE_PATH_SEPARATOR_STRING, edev->node->name);
    s->port = vmm_netport_alloc(tname, VMM_NETPORT_DEF_QUEUE_SIZE);

    if (!s->port) {
        vmm_printf("%s: netport alloc failed\n", __func__);
        rc = VMM_ERR_FAIL;
        goto smc91c111_probe_failed;
    }

    s->port->mtu              = SMC91C111_MTU;
    s->port->link_changed     = smc91c111_set_link;
    s->port->can_receive      = smc91c111_can_receive;
    s->port->switch2port_xfer = smc91c111_switch2port_xfer;
    s->port->private          = s;

    rc                        = vmm_netport_register(s->port);

    if (rc) {
        goto smc91c111_probe_netport_failed;
    }

    if (vmm_device_tree_read_string(edev->node, "switch", &attr) == VMM_OK) {
        nsw = vmm_netswitch_find(attr);

        if (!nsw) {
            vmm_panic("smc91c111: Cannot find netswitch \"%s\"\n", attr);
        }

        vmm_netswitch_port_add(nsw, s->port);
    }

    for (i = 0; i < 6; i++) {
        s->mac[i] = vmm_netport_mac(s->port)[i];
    }

    goto smc91c111_probe_done;

smc91c111_probe_netport_failed:
    vmm_netport_free(s->port);
smc91c111_probe_failed:
    vmm_free(s);
smc91c111_probe_done:
    return rc;
}

/**
 * @brief 移除 SMSC 91C111 模拟设备并释放其资源
 * @details 注销并释放虚拟网口，回收设备状态内存并把 edev->private 置空。
 * @note 未把网口从网络交换机上显式摘除。
 * @param edev 待移除的模拟设备（in/out：其 private 被释放并置为 NULL）
 * @return 恒为 VMM_OK
 */
static int smc91c111_emulator_remove(vmm_emulate_device_t *edev)
{
    int              rc = VMM_OK;
    smc91c111_state *s  = edev->private;

    vmm_netport_unregister(s->port);
    vmm_netport_free(s->port);
    vmm_free(s);
    edev->private = NULL;

    return rc;
}

/** @name 设备匹配表与模拟器对象定义
 * @{
 */
static struct vmm_device_tree_nodeid smc91c111_emuid_table[] = {
    {
     .type       = "nic",             /**< 设备类型：网卡 */
     .compatible = "smsc,smc91c111",  /**< 设备树 compatible 匹配串 */
     .data       = NULL,              /**< 无附加匹配数据 */
     },
    {/* end of list */},
};

static vmm_emulator_t smc91c111_emulator = {
    .name        = "smc91c111",                     /**< 模拟器名称 */
    .match_table = smc91c111_emuid_table,           /**< 设备树匹配表 */
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN, /**< 客户机侧按小端访问 */
    .probe       = smc91c111_emulator_probe,        /**< 探测并创建实例 */
    .read8       = smc91c111_emulator_read8,        /**< 8 位 MMIO 读 */
    .write8      = smc91c111_emulator_write8,       /**< 8 位 MMIO 写 */
    .read16      = smc91c111_emulator_read16,       /**< 16 位 MMIO 读 */
    .write16     = smc91c111_emulator_write16,      /**< 16 位 MMIO 写 */
    .read32      = smc91c111_emulator_read32,       /**< 32 位 MMIO 读 */
    .write32     = smc91c111_emulator_write32,      /**< 32 位 MMIO 写 */
    .reset       = smc91c111_emulator_reset,        /**< 设备复位 */
    .remove      = smc91c111_emulator_remove,       /**< 设备移除 */
};
/** @} */

/**
 * @brief 模块初始化：向设备模拟框架注册 SMSC 91C111 模拟器
 * @return 透传 vmm_device_emulate_register_emulator 的结果，成功为 VMM_OK
 */
static int __init smc91c111_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&smc91c111_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit smc91c111_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&smc91c111_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
