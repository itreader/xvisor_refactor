/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file lan9118.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief SMSC LAN9118 以太网接口模拟器
 * @details 以设备模拟方式向客户机呈现 SMSC LAN9118 10/100M 网卡：实现 CSR 寄存器组、
 * MAC 寄存器间接访问、PHY(MII) 寄存器、EEPROM 命令、收发 FIFO 与通用定时器(GPT)，
 * 并通过 vmm_netport 挂到网络交换机上收发报文，中断由 IRQ_CFG/INT_STS/INT_EN 计算后
 * 注入客户机。
 *
 * The source has been largely adapted from QEMU hw/lan9118.c
 *
 * SMSC LAN9118 Ethernet interface emulation
 *
 * Copyright (c) 2009 CodeSourcery, LLC.
 * Written by Paul Brook
 *
 * This code is licensed under the GNU GPL v2
 *
 * Contributions after 2012-01-13 are licensed under the terms of the
 * GNU GPL, version 2 or (at your option) any later version.
 */

#include <libs/mathlib.h>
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

#define MODULE_DESC      "SMSC LAN9118 Emulator"
#define MODULE_AUTHOR    "Sukanto Ghosh"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT      lan9118_emulator_init
#define MODULE_EXIT      lan9118_emulator_exit

/**
 * @brief 对 32 位数据做字节序翻转（大端/小端互换）
 * @note 本模型当前不计算接收帧的 CRC，因此该函数只出现在被注释掉的 CRC 计算代码中。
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

#undef DEBUG_LAN9118

#ifdef DEBUG_LAN9118
/* 调试输出宏：开启 DEBUG_LAN9118 时打印，否则 DPRINTF 展开为空操作，BADF 仍会打印错误 */
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
        vmm_printf(fmt, ##__VA_ARGS__);                                                                                                              \
    } while (0)
#define BADF(fmt, ...)                                                                                                                               \
    do {                                                                                                                                             \
        vmm_printf("lan9118: error: " fmt, ##__VA_ARGS__);                                                                                           \
    } while (0)
#else
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
    } while (0)
#define BADF(fmt, ...)                                                                                                                               \
    do {                                                                                                                                             \
        vmm_printf("lan9118: error: " fmt, ##__VA_ARGS__);                                                                                           \
    } while (0)
#endif

/** @name CSR 寄存器偏移（MMIO 基址内的字节偏移）
 * @{
 */
#define CSR_ID_REV               0x50 /**< 芯片 ID 与版本寄存器（只读，固定返回 0x01180001） */
#define CSR_IRQ_CFG              0x54 /**< 中断配置寄存器：使能、极性、类型及当前中断电平 */
#define CSR_INT_STS              0x58 /**< 中断状态寄存器：写 1 清除对应位 */
#define CSR_INT_EN               0x5c /**< 中断使能寄存器：写 SW_INT 位可软件触发中断 */
#define CSR_BYTE_TEST            0x64 /**< 字节序测试寄存器（只读，固定返回 0x87654321） */
#define CSR_FIFO_INT             0x68 /**< FIFO 水位中断阈值寄存器（本模型未实现水位中断） */
#define CSR_RX_CFG               0x6c /**< 接收配置：RX 偏移、对齐模式、RX_DUMP 等 */
#define CSR_TX_CFG               0x70 /**< 发送配置：TX_FLUSH、TX_START_STOP 等 */
#define CSR_HW_CFG               0x74 /**< 硬件配置：字节交换模式、SWRST 软复位位 */
#define CSR_RX_DP_CTRL           0x78 /**< RX 数据通路控制：RXFIFORESET 跳包/丢包 */
#define CSR_RX_FIFO_INF          0x7c /**< RX FIFO 信息：状态 FIFO 已用数与数据 FIFO 已用字节数 */
#define CSR_TX_FIFO_INF          0x80 /**< TX FIFO 信息：状态 FIFO 已用数与数据 FIFO 剩余空间 */
#define CSR_PMT_CTRL             0x84 /**< 电源管理控制：WOL、PHY 复位等 */
#define CSR_GPIO_CFG             0x88 /**< GPIO 配置（本模型仅保存，常用于驱动 LED） */
#define CSR_GPT_CFG              0x8c /**< 通用定时器配置：使能位与 16 位预装载值 */
#define CSR_GPT_CNT              0x90 /**< 通用定时器当前计数值（只读） */
#define CSR_WORD_SWAP            0x98 /**< 字交换寄存器（32 位模式下被忽略） */
#define CSR_FREE_RUN             0x9c /**< 自由运行计数器（只读，40ns 步进） */
#define CSR_RX_DROP              0xa0 /**< 丢弃帧计数寄存器（本模型固定返回 0） */
#define CSR_MAC_CSR_CMD          0xa4 /**< MAC 寄存器间接访问命令：忙位、读/写位、寄存器号 */
#define CSR_MAC_CSR_DATA         0xa8 /**< MAC 寄存器间接访问数据窗口 */
#define CSR_AFC_CFG              0xac /**< 非对称流控（AFC）配置 */
#define CSR_E2P_CMD              0xb0 /**< EEPROM 命令：命令码、地址、加载状态位 */
#define CSR_E2P_DATA             0xb4 /**< EEPROM 数据窗口 */
/** @} */

/** @name IRQ_CFG 寄存器位域
 * @{
 */
#define IRQ_INT                  0x00001000 /**< 当前中断电平镜像位（只读，由 lan9118_update 维护） */
#define IRQ_EN                   0x00000100 /**< 中断输出总使能位 */
#define IRQ_POL                  0x00000010 /**< 极性选择：0=低有效，1=高有效 */
#define IRQ_TYPE                 0x00000001 /**< 输出类型：0=开漏，1=推挽 */
/** @} */

/** @name INT_STS / INT_EN 寄存器位定义（中断源）
 * @{
 */
#define SW_INT                   0x80000000 /**< 软件触发中断 */
#define TXSTOP_INT               0x02000000 /**< 发送已停止 */
#define RXSTOP_INT               0x01000000 /**< 接收已停止 */
#define RXDFH_INT                0x00800000 /**< RX 数据 FIFO 高于水位 */
#define TX_IOC_INT               0x00200000 /**< 发送完成（Interrupt On Completion） */
#define RXD_INT                  0x00100000 /**< 收到报文 */
#define GPT_INT                  0x00080000 /**< 通用定时器到期 */
#define PHY_INT                  0x00040000 /**< PHY 中断（由 phy_int & phy_int_mask 产生） */
#define PME_INT                  0x00020000 /**< 电源管理事件 */
#define TXSO_INT                 0x00010000 /**< 发送单步未完成 */
#define RWT_INT                  0x00008000 /**< 唤醒超时 */
#define RXE_INT                  0x00004000 /**< RX FIFO 下溢（读空） */
#define TXE_INT                  0x00002000 /**< TX FIFO 溢出相关 */
#define TDFU_INT                 0x00000800 /**< TX 数据 FIFO 低于水位 */
#define TDFO_INT                 0x00000400 /**< TX 数据 FIFO 溢出 */
#define TDFA_INT                 0x00000200 /**< TX 数据 FIFO 高于水位 */
#define TSFF_INT                 0x00000100 /**< TX 状态 FIFO 满 */
#define TSFL_INT                 0x00000080 /**< TX 状态 FIFO 低于水位 */
#define RXDF_INT                 0x00000040 /**< RX 描述符 FIFO 相关 */
#define RDFL_INT                 0x00000020 /**< RX 数据 FIFO 低于水位 */
#define RSFF_INT                 0x00000010 /**< RX 状态 FIFO 满 */
#define RSFL_INT                 0x00000008 /**< RX 状态 FIFO 高于水位（收到新状态项） */
#define GPIO2_INT                0x00000004 /**< GPIO2 中断 */
#define GPIO1_INT                0x00000002 /**< GPIO1 中断 */
#define GPIO0_INT                0x00000001 /**< GPIO0 中断 */
#define RESERVED_INT             0x7c001000 /**< INT_EN 中必须保留为 0 的位掩码 */
/** @} */

/** @name MAC 间接访问寄存器编号（写入 MAC_CSR_CMD 的低 4 位）
 * @{
 */
#define MAC_CR                   1 /**< MAC 配置寄存器 */
#define MAC_ADDRH                2 /**< MAC 地址高 2 字节（mac[4]、mac[5]） */
#define MAC_ADDRL                3 /**< MAC 地址低 4 字节（mac[0]..mac[3]） */
#define MAC_HASHH                4 /**< 组播哈希表高 32 位 */
#define MAC_HASHL                5 /**< 组播哈希表低 32 位 */
#define MAC_MII_ACC              6 /**< MII 访问控制：忙位、读写位、PHY 寄存器号 */
#define MAC_MII_DATA             7 /**< MII 读写数据窗口 */
#define MAC_FLOW                 8 /**< 流控（PAUSE）配置 */
#define MAC_VLAN1                9  /* TODO */ /**< VLAN1 标签（本模型未实现） */
#define MAC_VLAN2                10 /* TODO */ /**< VLAN2 标签（本模型未实现） */
#define MAC_WUFF                 11 /* TODO */ /**< 唤醒帧过滤（本模型未实现） */
#define MAC_WUCSR                12 /* TODO */ /**< 唤醒控制状态（本模型未实现） */
/** @} */

/** @name MAC_CR 寄存器位域
 * @{
 */
#define MAC_CR_RXALL             0x80000000 /**< 1=接收所有帧（含被过滤器拒绝的帧） */
#define MAC_CR_RCVOWN            0x00800000 /**< 地址前 3 字节匹配即接收 */
#define MAC_CR_LOOPBK            0x00200000 /**< MAC 内部环回 */
#define MAC_CR_FDPX              0x00100000 /**< 全双工 */
#define MAC_CR_MCPAS             0x00080000 /**< 接收所有组播帧 */
#define MAC_CR_PRMS              0x00040000 /**< 混杂模式 */
#define MAC_CR_INVFILT           0x00020000 /**< 精确地址匹配结果取反 */
#define MAC_CR_PASSBAD           0x00010000 /**< 接收错误帧 */
#define MAC_CR_HO                0x00008000 /**< 1=哈希过滤，0=精确地址过滤 */
#define MAC_CR_HPFILT            0x00002000 /**< 组播哈希过滤使反相 */
#define MAC_CR_LCOLL             0x00001000 /**< 延迟冲突模式 */
#define MAC_CR_BCAST             0x00000800 /**< 1=丢弃广播帧，0=接收广播帧 */
#define MAC_CR_DISRTY            0x00000400 /**< 禁止 CRC */
#define MAC_CR_PADSTR            0x00000100 /**< 自动填充 */
#define MAC_CR_BOLMT             0x000000c0 /**< 后退限制 */
#define MAC_CR_DFCHK             0x00000020 /**< 数据帧长度检查 */
#define MAC_CR_TXEN              0x00000008 /**< 发送使能 */
#define MAC_CR_RXEN              0x00000004 /**< 接收使能 */
#define MAC_CR_RESERVED          0x7f404213 /**< MAC_CR 中必须保持为 0 的保留位掩码 */
/** @} */

/** @name PHY 中断源位定义（MII 寄存器 29，读后清除）
 * @{
 */
#define PHY_INT_ENERGYON         0x80 /**< 链路能量检测成功 */
#define PHY_INT_AUTONEG_COMPLETE 0x40 /**< 自动协商完成 */
#define PHY_INT_FAULT            0x20 /**< 自动协商错误 */
#define PHY_INT_DOWN             0x10 /**< 链路断开 */
#define PHY_INT_AUTONEG_LP       0x08 /**< 自动协商检测到链路伙伴 */
#define PHY_INT_PARFAULT         0x04 /**< 页接收错误 */
#define PHY_INT_AUTONEG_PAGE     0x02 /**< 自动协商下一页接收成功 */
/** @} */

#define GPT_TIMER_EN             0x20000000 /**< GPT_CFG 中的通用定时器使能位 */

/** @name TX FIFO 状态机状态
 * @{
 */
enum tx_state {
    TX_IDLE,  /**< 空闲：等待命令字 A */
    TX_B,     /**< 已收到命令字 A，等待命令字 B */
    TX_DATA   /**< 正在接收报文数据字 */
};
/** @} */

#define LAN9118_MTU 2048 /**< 模拟网卡支持的最大报文（字节），也是发送 mbuf 的缓冲大小 */

/**
 * @brief 发送报文在 TX FIFO 状态机中的暂存上下文
 */
struct LAN9118Packet {
    enum tx_state    state;       /**< 当前状态机状态 */
    uint32_t         cmd_a;       /**< 命令字 A：长度、偏移、首段/发送/完成中断等控制位 */
    uint32_t         cmd_b;       /**< 命令字 B：高 16 位为报文标签（tag） */
    int32_t          buffer_size; /**< 本段剩余待接收的字节数 */
    int32_t          offset;      /**< 首字中需跳过的字节数（数据对齐偏移） */
    int32_t          pad;         /**< 结尾对齐需要丢弃的填充字数 */
    int32_t          fifo_used;   /**< 本报文已占用的 TX FIFO 字数 */
    struct vmm_mbuf *mbuf;        /**< 组包用的发送缓冲区 */
};

/**
 * @brief LAN9118 模拟器的完整设备状态
 */
struct lan9118_state {
    struct vmm_netport *port; /**< 关联的虚拟网口，用于收发与链路状态 */

    vmm_spinlock_t    lock; /**< 保护寄存器、FIFO 与中断注入的自旋锁 */
    struct vmm_guest *guest; /**< 所属客户机，中断注入的目标 */
    uint32_t          irq; /**< 客户机中断号（来自设备树 interrupts 属性） */
    vmm_timer_event_t event; /**< 通用定时器(GPT)到期事件 */
    uint16_t          gpt_count; /**< GPT 预装载的 16 位倒计数值，1 个计数为 100us */
    bool              link_down; /**< 链路是否断开（由网口 flags 同步而来） */

    uint32_t irq_cfg; /**< IRQ_CFG 影子值 */
    uint32_t int_sts; /**< INT_STS 影子值 */
    uint32_t int_en; /**< INT_EN 影子值 */
    uint32_t fifo_int; /**< FIFO_INT 水位阈值影子值（仅低 8 位参与 RSFL 判断） */
    uint32_t rx_cfg; /**< RX_CFG 影子值：RX 偏移、对齐模式、RX_DUMP */
    uint32_t tx_cfg; /**< TX_CFG 影子值 */
    uint32_t hw_cfg; /**< HW_CFG 影子值：反映总线宽度配置 */
    uint32_t pmt_ctrl; /**< PMT_CTRL 影子值 */
    uint32_t gpio_cfg; /**< GPIO_CFG 影子值 */
    uint32_t gpt_cfg; /**< GPT_CFG 影子值（使能位 + 16 位计数值） */
    uint32_t word_swap; /**< WORD_SWAP 影子值（32 位模式下写入后不使用） */
    uint64_t gpt_start_tstamp; /**< GPT 最近一次启动时刻，单位：纳秒 */
    uint64_t free_timer_start_tstamp; /**< 自由运行计数器起点时刻，单位：纳秒 */
    uint32_t mac_cmd; /**< MAC_CSR_CMD 影子值 */
    uint32_t mac_data; /**< MAC_CSR_DATA 影子值 */
    uint32_t afc_cfg; /**< AFC_CFG 影子值 */
    uint32_t e2p_cmd; /**< E2P_CMD 影子值，bit4 表示 EEPROM 加载是否成功 */
    uint32_t e2p_data; /**< E2P_DATA 影子值 */

    uint32_t mac_cr; /**< 间接寄存器 MAC_CR */
    uint32_t mac_hashh; /**< 间接寄存器 MAC_HASHH（组播哈希高 32 位） */
    uint32_t mac_hashl; /**< 间接寄存器 MAC_HASHL（组播哈希低 32 位） */
    uint32_t mac_mii_acc; /**< 间接寄存器 MAC_MII_ACC */
    uint32_t mac_mii_data; /**< 间接寄存器 MAC_MII_DATA */
    uint32_t mac_flow; /**< 间接寄存器 MAC_FLOW */

    uint32_t phy_status; /**< PHY MII 寄存器 1（基本状态） */
    uint32_t phy_control; /**< PHY MII 寄存器 0（基本控制） */
    uint32_t phy_advertise; /**< PHY MII 寄存器 4（自动协商能力通告） */
    uint32_t phy_int; /**< PHY 中断置位集合，读 MII 寄存器 29 后清除 */
    uint32_t phy_int_mask; /**< PHY 中断屏蔽位（MII 寄存器 30） */

    int32_t eeprom_writable; /**< EEPROM 是否已被 EWEN 解锁为可写 */
    uint8_t eeprom[128]; /**< EEPROM 内容，eeprom[0]==0xa5 时其后 6 字节为 MAC 地址 */

    int32_t               tx_fifo_size; /**< TX FIFO 总字数（复位后为 4608） */
    struct LAN9118Packet *txp; /**< 指向 tx_packet 的当前发包上下文指针 */
    struct LAN9118Packet  tx_packet; /**< 当前正在组装的发送报文状态 */

    int32_t  tx_status_fifo_used; /**< TX 状态 FIFO 已用项数（容量 512） */
    int32_t  tx_status_fifo_head; /**< TX 状态 FIFO 读指针 */
    uint32_t tx_status_fifo[512]; /**< TX 状态 FIFO 存储 */

    int32_t  rx_status_fifo_size; /**< RX 状态 FIFO 容量（复位后最终为 176） */
    int32_t  rx_status_fifo_used; /**< RX 状态 FIFO 已用项数 */
    int32_t  rx_status_fifo_head; /**< RX 状态 FIFO 读指针 */
    uint32_t rx_status_fifo[896]; /**< RX 状态 FIFO 存储 */
    int32_t  rx_fifo_size; /**< RX 数据 FIFO 字数容量（复位后为 2640） */
    int32_t  rx_fifo_used; /**< RX 数据 FIFO 已用字数 */
    int32_t  rx_fifo_head; /**< RX 数据 FIFO 读指针 */
    uint32_t rx_fifo[3360]; /**< RX 数据 FIFO 存储 */
    int32_t  rx_packet_size_head; /**< 每包 FIFO 字数环形队列的读位置 */
    int32_t  rx_packet_size_tail; /**< 每包 FIFO 字数环形队列的写位置 */
    int32_t  rx_packet_size[1024]; /**< 每个已接收报文占用的 FIFO 字数 */

    int32_t rxp_offset; /**< 当前 RX 报文尚未跳过的对齐偏移（字） */
    int32_t rxp_size; /**< 当前 RX 报文剩余待读字数 */
    int32_t rxp_pad; /**< 当前 RX 报文末尾尚未消费的填充字数 */

    uint32_t write_word_prev_offset; /**< 上一次合并写操作的起始偏移（字节） */
    uint32_t write_word_n; /**< 本次 16 位合并写已累积的字节数 */
    uint16_t write_word_l; /**< 16 位合并写的低半字暂存 */
    uint16_t write_word_h; /**< 16 位合并写的高半字暂存 */
    uint32_t read_word_prev_offset; /**< 上一次合并读操作的起始偏移（字节） */
    uint32_t read_word_n; /**< 本次 16 位合并读已累积的字节数 */
    uint32_t read_long; /**< 16 位合并读的 32 位暂存值 */

    uint32_t mode_16bit; /**< 是否工作在 16 位总线模式（本模型复位后固定为 0） */
};

#define txp_mbuf(s)     ((s)->txp->mbuf) /**< 取当前发送报文的 mbuf 指针 */
#define txp_mbuf_len(s) ((s)->txp->mbuf->m_len) /**< 取当前发送报文 mbuf 内的有效数据长度（字节） */

/**
 * @brief 依据 INT_STS/INT_EN 与 IRQ_CFG 计算中断电平并输出到客户机
 * @details 只要有任一“已使能且已置位”的中断源就置起 IRQ_INT 位；IRQ_EN 关闭时电平
 * 强制为 0；若不是“高极性 + 推挽”组合则按低有效处理，即电平取反后再注入。
 * @param s 设备状态指针（in/out：更新其 irq_cfg，并使用 guest、irq 字段注入中断）
 */
static void lan9118_update(struct lan9118_state *s)
{
    int level;

    /* TODO: Implement FIFO level IRQs.  */
    level = (s->int_sts & s->int_en) != 0;

    if (level) {
        s->irq_cfg |= IRQ_INT;
    } else {
        s->irq_cfg &= ~IRQ_INT;
    }

    if ((s->irq_cfg & IRQ_EN) == 0) {
        level = 0;
    }

    if ((s->irq_cfg & (IRQ_TYPE | IRQ_POL)) != (IRQ_TYPE | IRQ_POL)) {
        /* Interrupt is active low unless we're configured as
         * active-high polarity, push-pull type.
         */
        level = !level;
    }

    vmm_device_emulate_emulate_irq(s->guest, s->irq, level);
}

/**
 * @brief 装载并重新启动通用定时器(GPT)
 * @details 以当前时间戳为计时起点；预装载值换算成纳秒后（1 个计数 = 100us，即 10KHz）
 * 作为定时器事件的超时时间，重启前会先停止已有的定时事件。
 * @param s 设备状态指针（in/out：更新 gpt_start_tstamp，preload 为假时还会把 gpt_count 重置为 0xffff）
 * @param preload 是否使用现有 gpt_count 作为预装载值（真：沿用当前计数值；假：重装为 0xffff）
 */
static void gpt_reload(struct lan9118_state *s, bool preload)
{
    uint64_t nsecs;

    s->gpt_start_tstamp = vmm_timer_timestamp();

    if (preload) {
        nsecs = (s->gpt_count & 0xffff);
    } else {
        s->gpt_count = nsecs = 0xffff;
    }

    nsecs *= 100000; /* 10KHz */

    vmm_timer_event_stop(&s->event);
    vmm_timer_event_start(&s->event, nsecs);
}

/**
 * @brief 计算通用定时器(GPT)的当前倒计数值
 * @details 定时器未使能时固定返回 0xffff；使能后按“已流逝的 100us 刻度数”对
 * gpt_count 取模，模拟自动重装载模式，返回 gpt_count 与该模值的差。
 * @param s 设备状态指针（in：读取 gpt_cfg、gpt_start_tstamp、gpt_count）
 * @return 16 位倒计数当前值；定时器关闭时为 0xffff
 */
static uint16_t gpt_counter_value(struct lan9118_state *s)
{
    uint16_t ret = 0xffff;

    if (s->gpt_cfg & GPT_TIMER_EN) {
        /* How much nsecs since the timer was started */
        uint64_t cval = vmm_timer_timestamp() - s->gpt_start_tstamp;
        /* LAN9118 GPT has 100us granularity i.e. 10KHz */
        cval          = udiv64(cval, 100000ULL);
        /* Always in auto-reload mode */
        cval          = umod64(cval, (uint64_t)s->gpt_count);
        ret           = s->gpt_count - (uint32_t)cval;
    }

    return ret;
}

/**
 * @brief 通用定时器到期回调
 * @details 先以满量程 0xffff 重新装载并重启定时器（自动重装载），只有当 GPT_INT 已被
 * 使能时才置起 INT_STS 中的 GPT_INT 位，随后刷新中断输出。
 * @param event 到期的定时器事件（in：其 private 指向本设备状态 lan9118_state）
 */
static void gpt_event(vmm_timer_event_t *event)
{
    struct lan9118_state *s = event->private;
    gpt_reload(s, 0);

    if (s->int_en & GPT_INT) {
        s->int_sts |= GPT_INT;
    }

    lan9118_update(s);
}

/**
 * @brief MAC 地址被改动后的通知处理
 * @details 仅在打开 DEBUG_LAN9118 时打印网口名与新 MAC 地址；默认配置下函数体为空，
 * 不产生任何副作用。
 * @param s 设备状态指针（in：调试输出时读取其 port 名与 MAC 地址）
 */
static void lan9118_mac_changed(struct lan9118_state *s)
{
#ifdef DEBUG_LAN9118
    char tname[30];
    DPRINTF("MAC of \"%s\" changed to [%s]\n", s->port->name, ethaddr_to_str(tname, vmm_netport_mac(s->port)));
#endif
}

/**
 * @brief 校验 EEPROM 魔数并把其中的 MAC 地址重载到网口
 * @details eeprom[0] 必须为 0xa5 才算加载成功；成功时把 eeprom[1..6] 拷贝为网口 MAC
 * 地址并置起 E2P_CMD 的加载成功位（bit4），失败时清除该位。
 * @param s 设备状态指针（in/out：读取 eeprom，更新 e2p_cmd 与 port 的 MAC 地址）
 */
static void lan9118_reload_eeprom(struct lan9118_state *s)
{
    int i;

    if (s->eeprom[0] != 0xa5) {
        s->e2p_cmd &= ~0x10;
        DPRINTF("MACADDR load failed\n");
        return;
    }

    for (i = 0; i < 6; i++) {
        vmm_netport_mac(s->port)[i] = s->eeprom[i + 1];
    }

    s->e2p_cmd |= 0x10;
    DPRINTF("MACADDR loaded from eeprom\n");
    lan9118_mac_changed(s);
}

/**
 * @brief 依据 PHY 中断位与屏蔽位的交集刷新 MAC 侧 PHY_INT 中断状态
 * @param s 设备状态指针（in/out：读取 phy_int、phy_int_mask，更新 int_sts 并触发中断输出）
 */
static void phy_update_irq(struct lan9118_state *s)
{
    if (s->phy_int & s->phy_int_mask) {
        s->int_sts |= PHY_INT;
    } else {
        s->int_sts &= ~PHY_INT;
    }

    lan9118_update(s);
}

/**
 * @brief 把链路状态同步到 PHY 状态寄存器与 PHY 中断位
 * @details 自动协商状态与链路状态保持一致：链路断开时清除 phy_status 的 0x0024
 * （bit5 自动协商完成、bit2 链路状态）并置 PHY_INT_DOWN；链路正常时置起 0x0024，
 * 并置能量检测与自动协商完成两个中断位。最后调用 phy_update_irq 刷新中断。
 * @param s 设备状态指针（in/out：读取 link_down，更新 phy_status、phy_int）
 */
static void phy_update_link(struct lan9118_state *s)
{
    /* Autonegotiation status mirrors link status. */
    if (s->link_down) {
        s->phy_status &= ~0x0024;
        s->phy_int |= PHY_INT_DOWN;
    } else {
        s->phy_status |= 0x0024;
        s->phy_int |= PHY_INT_ENERGYON;
        s->phy_int |= PHY_INT_AUTONEG_COMPLETE;
    }

    phy_update_irq(s);
}

/**
 * @brief 网口链路变化回调：把网口 UP/DOWN 标志转换为设备内部的 link_down
 * @param port 发生链路状态变化的虚拟网口（in：读取其 flags 与 private）
 */
static void lan9118_set_link(struct vmm_netport *port)
{
    struct lan9118_state *s = (struct lan9118_state *)port->private;
    s->link_down            = !(port->flags & VMM_NETPORT_LINK_UP);
    phy_update_link(s);
}

/**
 * @brief 复位 PHY，把 MII 寄存器恢复为出厂默认值
 * @details 依次重置状态 0x7809、控制 0x3000、能力通告 0x01e1、中断屏蔽与中断位清零，
 * 再按当前 link_down 重新同步链路相关状态。
 * @param s 设备状态指针（in/out：更新 phy_status、phy_control、phy_advertise、phy_int、phy_int_mask）
 */
static void phy_reset(struct lan9118_state *s)
{
    s->phy_status    = 0x7809;
    s->phy_control   = 0x3000;
    s->phy_advertise = 0x01e1;
    s->phy_int_mask  = 0;
    s->phy_int       = 0;
    phy_update_link(s);
}

/**
 * @brief 复位整个 LAN9118 设备状态（CSR、MAC、PHY、FIFO 与发送上下文）
 * @details 全程持锁操作：保留 IRQ_CFG 的极性/类型位、PMT_CTRL 的 0x45 位；清空中断状态
 * 与使能；FIFO_INT 置为 0x48000000；按 32 位模式设置 HW_CFG 为 0x00050004；释放并重新
 * 申请发送 mbuf；初始化 TX/RX FIFO 容量（TX 4608 字、RX 2640 字、RX 状态 176 项）；
 * MAC_CR 复位为混杂模式；停止通用定时器并置为满量程 0xffff；最后复位 PHY 并从 EEPROM
 * 重载 MAC 地址。
 * @param s 待复位的设备状态指针（in/out：其所有寄存器影子值与 FIFO 索引被重写）
 * @return 恒为 VMM_OK
 */
static int lan9118_state_reset(struct lan9118_state *s)
{
    vmm_spin_lock(&s->lock);
    s->irq_cfg &= (IRQ_TYPE | IRQ_POL);
    s->int_sts    = 0;
    s->int_en     = 0;
    s->fifo_int   = 0x48000000;
    s->rx_cfg     = 0;
    s->tx_cfg     = 0;
    /* TODO: Support 16bit mode - probably by reading DTS */
    s->mode_16bit = 0;
    s->hw_cfg     = s->mode_16bit ? 0x00050000 : 0x00050004;
    s->pmt_ctrl &= 0x45;
    s->gpio_cfg       = 0;
    s->txp->fifo_used = 0;
    s->txp->state     = TX_IDLE;
    s->txp->cmd_a     = 0xffffffffu;
    s->txp->cmd_b     = 0xffffffffu;

    if (txp_mbuf(s)) {
        m_freem(txp_mbuf(s));
        txp_mbuf(s) = NULL;
    }

    MGETHDR(txp_mbuf(s), 0, 0);
    MEXTMALLOC(txp_mbuf(s), LAN9118_MTU, 0);
    s->txp->fifo_used                         = 0;
    s->tx_fifo_size                           = 4608;
    s->tx_status_fifo_used                    = 0;
    s->rx_status_fifo_size                    = 704;
    s->rx_fifo_size                           = 2640;
    s->rx_fifo_used                           = 0;
    s->rx_status_fifo_size                    = 176;
    s->rx_status_fifo_used                    = 0;
    s->rxp_offset                             = 0;
    s->rxp_size                               = 0;
    s->rxp_pad                                = 0;
    s->rx_packet_size_tail                    = s->rx_packet_size_head;
    s->rx_packet_size[s->rx_packet_size_head] = 0;
    s->mac_cmd                                = 0;
    s->mac_data                               = 0;
    s->afc_cfg                                = 0;
    s->e2p_cmd                                = 0;
    s->e2p_data                               = 0;
    s->free_timer_start_tstamp                = vmm_timer_timestamp();

    vmm_timer_event_stop(&s->event);
    s->gpt_count    = 0xffff;
    s->gpt_cfg      = 0xffff;

    s->mac_cr       = MAC_CR_PRMS;
    s->mac_hashh    = 0;
    s->mac_hashl    = 0;
    s->mac_mii_acc  = 0;
    s->mac_mii_data = 0;
    s->mac_flow     = 0;

    s->read_word_n  = 0;
    s->write_word_n = 0;

    phy_reset(s);

    s->eeprom_writable = 0;
    lan9118_reload_eeprom(s);
    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 模拟设备复位入口：转调 lan9118_state_reset
 * @param edev 被复位的模拟设备（in：通过 private 取出设备状态）
 * @return 透传 lan9118_state_reset 的结果，恒为 VMM_OK
 */
static int lan9118_emulator_reset(vmm_emulate_device_t *edev)
{
    struct lan9118_state *s = edev->private;
    return lan9118_state_reset(s);
}

/**
 * @brief 向 RX 数据 FIFO 尾部追加一个 32 位字
 * @details 写入位置为 (head + used) 按容量回绕；只递增已用计数，容量是否够用由调用方
 * （lan9118_receive）提前检查。
 * @param s 设备状态指针（in/out：更新 rx_fifo 内容与 rx_fifo_used）
 * @param val 要写入 RX 数据 FIFO 尾部的 32 位字（in，帧数据每 4 字节组装成一字）
 */
static void rx_fifo_push(struct lan9118_state *s, uint32_t val)
{
    int fifo_pos;
    fifo_pos = s->rx_fifo_head + s->rx_fifo_used;

    if (fifo_pos >= s->rx_fifo_size) {
        fifo_pos -= s->rx_fifo_size;
    }

    s->rx_fifo[fifo_pos] = val;
    s->rx_fifo_used++;
}

/**
 * @brief MAC 地址过滤判断：决定目的地址是否允许被接收
 * @details 判定顺序为：混杂模式直接放行；广播帧取决于 MAC_CR_BCAST（0 表示接收）；
 * 组播帧在 MCPAS 置位时放行；否则按 MAC_CR_HO/HPFILT 选择“精确匹配”或“哈希匹配”：
 * 精确匹配用 memcmp 比较网口 MAC，并按 INVFILT 决定是否取反；哈希匹配以 CRC32 高 6 位
 * 作为 MAC_HASHH/MAC_HASHL 中的位索引。
 * @param s 设备状态指针（in：读取 mac_cr、mac_hashh、mac_hashl 与网口 MAC 地址）
 * @param addr 帧的目的 MAC 地址，长度 6 字节（in，addr[0] 的 bit0 表示组播）
 * @return 非 0 表示报文通过过滤器应被接收，0 表示应被丢弃
 */
static int lan9118_filter(struct lan9118_state *s, const uint8_t *addr)
{
    int      multicast;
    uint32_t hash;

    if (s->mac_cr & MAC_CR_PRMS) {
        return 1;
    }

    if (addr[0] == 0xff && addr[1] == 0xff && addr[2] == 0xff && addr[3] == 0xff && addr[4] == 0xff && addr[5] == 0xff) {
        return (s->mac_cr & MAC_CR_BCAST) == 0;
    }

    multicast = addr[0] & 1;

    if (multicast && s->mac_cr & MAC_CR_MCPAS) {
        return 1;
    }

    if (multicast ? (s->mac_cr & MAC_CR_HPFILT) == 0 : (s->mac_cr & MAC_CR_HO) == 0) {
        /* Exact matching.  */
        hash = memcmp(addr, vmm_netport_mac(s->port), 6);

        if (s->mac_cr & MAC_CR_INVFILT) {
            return hash != 0;
        } else {
            return hash == 0;
        }
    } else {
        /* Hash matching  */
        hash = (crc32(~0, addr, 6) >> 26);

        if (hash & 0x20) {
            return (s->mac_hashh >> (hash & 0x1f)) & 1;
        } else {
            return (s->mac_hashl >> (hash & 0x1f)) & 1;
        }
    }
}

/**
 * @brief 网口“是否可接收”查询：取决于 MAC_CR 的 RXEN 位
 * @param port 查询的虚拟网口（in：通过 private 取出设备状态）
 * @return 接收使能时为非 0（MAC_CR_RXEN 置位），否则为 0
 */
static int lan9118_can_receive(struct vmm_netport *port)
{
    struct lan9118_state *s = port->private;
    return ((s->mac_cr & MAC_CR_RXEN) != 0);
}

/**
 * @brief 把收到的以太网帧搬入 RX 数据 FIFO 并生成一条 RX 状态项
 * @details 流程：检查接收使能、长度合法（14 <= size < 2048）、状态 FIFO 未满、数据 FIFO
 * 空间足够；随后按 RX_CFG 的字节偏移把帧数据按每 4 字节一字（首字节落在高位）压入
 * RX FIFO，尾部用 CRC 字补齐——本模型不计算 CRC，固定补 0。同时把该帧占用的字数记入
 * rx_packet_size 环形队列，并向 rx_status_fifo 写入状态字：长度字段为 (size+4)<<16，
 * 广播帧附加 0x00002000、组播帧附加 0x00000400、未通过过滤器附加 0x40000000。最后按
 * FIFO_INT 低 8 位阈值判断是否置 RSFL_INT 并刷新中断。
 * @note 被过滤器拒绝且 MAC_CR_RXALL 未置位时，帧被静默丢弃但仍按“已消费”返回长度；
 *       不支持分片/链式 mbuf，只读取 m_data 起始的 m_len 字节连续数据。
 * @param s 设备状态指针（in/out：更新 rx_fifo、rx_status_fifo、rx_packet_size、int_sts 等）
 * @param mbuf 收到的报文缓冲（in：其数据必须连续）
 * @return 已消费（或丢弃）的字节数 size；接收未使能、长度非法、FIFO 满或空间不足时返回
 *         (uint32_t)-1 表示本帧未能入队
 */
static uint32_t lan9118_receive(struct lan9118_state *s, struct vmm_mbuf *mbuf)
{
    int      fifo_len;
    int      offset;
    int      src_pos;
    int      n;
    int      filter;
    uint32_t val;
    uint32_t crc;
    uint32_t status;

    /* FIXME: Handle chained/fragmented mbufs */
    uint8_t *buf  = mtod(mbuf, uint8_t *);
    uint32_t size = mbuf->m_len;

    if ((s->mac_cr & MAC_CR_RXEN) == 0) {
        return -1;
    }

    if (size >= 2048 || size < 14) {
        return -1;
    }

    /* TODO: Implement FIFO overflow notification.  */
    if (s->rx_status_fifo_used == s->rx_status_fifo_size) {
        return -1;
    }

    filter = lan9118_filter(s, buf);

    if (!filter && (s->mac_cr & MAC_CR_RXALL) == 0) {
        return size;
    }

    offset   = (s->rx_cfg >> 8) & 0x1f;
    n        = offset & 3;
    fifo_len = (size + n + 3) >> 2;
    /* Add a word for the CRC.  */
    fifo_len++;

    if (s->rx_fifo_size - s->rx_fifo_used < fifo_len) {
        return -1;
    }

    DPRINTF("Got packet len:%d fifo:%d filter:%s\n", (int)size, fifo_len, filter ? "pass" : "fail");
    val = 0;
    /* As a Emulator, we don't need to insert CRC
     * crc = bswap32(crc32(~0, buf, size));
     */
    crc = 0; /* CRC computation skipped !!! */

    for (src_pos = 0; src_pos < size; src_pos++) {
        val = (val >> 8) | ((uint32_t)buf[src_pos] << 24);
        n++;

        if (n == 4) {
            n = 0;
            rx_fifo_push(s, val);
            val = 0;
        }
    }

    if (n) {
        val >>= ((4 - n) * 8);
        val |= crc << (n * 8);
        rx_fifo_push(s, val);
        val = crc >> ((4 - n) * 8);
        rx_fifo_push(s, val);
    } else {
        rx_fifo_push(s, crc);
    }

    n = s->rx_status_fifo_head + s->rx_status_fifo_used;

    if (n >= s->rx_status_fifo_size) {
        n -= s->rx_status_fifo_size;
    }

    s->rx_packet_size[s->rx_packet_size_tail] = fifo_len;
    s->rx_packet_size_tail                    = (s->rx_packet_size_tail + 1023) & 1023;
    s->rx_status_fifo_used++;

    status = (size + 4) << 16;

    if (buf[0] == 0xff && buf[1] == 0xff && buf[2] == 0xff && buf[3] == 0xff && buf[4] == 0xff && buf[5] == 0xff) {
        status |= 0x00002000;
    } else if (buf[0] & 1) {
        status |= 0x00000400;
    }

    if (!filter) {
        status |= 0x40000000;
    }

    s->rx_status_fifo[n] = status;

    if (s->rx_status_fifo_used > (s->fifo_int & 0xff)) {
        s->int_sts |= RSFL_INT;
    }

    lan9118_update(s);

    return size;
}

/**
 * @brief 网络交换机下发报文到本网口的处理入口
 * @details 若报文是分片/链式 mbuf，先线性化：按 min(LAN9118_MTU, m_pktlen) 复制到一个
 * 新分配的连续缓冲，释放原 mbuf 并用 MEXTADD 重新挂接；随后交给 lan9118_receive 入
 * RX FIFO，无论是否成功入队都会 m_freem 释放报文。
 * @note lan9118_receive 的返回值被忽略，被丢弃的报文不会通知发送方。
 * @param port 收包的虚拟网口（in：通过 private 取出设备状态）
 * @param mbuf 交换机投递过来的报文（in：本函数负责释放，函数返回后不得再使用）
 * @return 恒为 VMM_OK
 */
static int lan9118_switch2port_xfer(struct vmm_netport *port, struct vmm_mbuf *mbuf)
{
    int                   rc = VMM_OK;
    struct lan9118_state *s  = port->private;
    char                 *buf;
    int                   len;

    if (mbuf->m_next) {
        /* Cannot avoid a copy in case of fragmented mbuf data */
        len = min(LAN9118_MTU, mbuf->m_pktlen);
        buf = vmm_malloc(len);
        m_copydata(mbuf, 0, len, buf);
        m_freem(mbuf);
        MGETHDR(mbuf, 0, 0);
        MEXTADD(mbuf, buf, len, 0, 0);
    }

    DPRINTF("LAN9118: RX(data: 0x%8X, len: %d)\n", mbuf->m_data, mbuf->m_len);
    lan9118_receive(s, mbuf);
    m_freem(mbuf);

    return rc;
}

/**
 * @brief 从 RX 数据 FIFO 中取出当前报文的下一个 32 位字
 * @details 若当前没有正在读的报文，则从 rx_packet_size 环形队列取本包字数，并按
 * RX_CFG 的“RX 偏移”（bit10..12）与“尾部对齐模式”（bit30..31）计算需跳过的起始字数
 * 和结尾填充字数。随后按优先级输出：偏移阶段返回 0；数据阶段返回 FIFO 字并前移读指针、
 * 递减已用计数；填充阶段返回 0。
 * @param s 设备状态指针（in/out：更新 rxp_offset/rxp_size/rxp_pad、rx_fifo_head/used 与 int_sts）
 * @return 取出的 32 位字；FIFO 空（下溢）时返回 0 并置起 RXE_INT
 */
static uint32_t rx_fifo_pop(struct lan9118_state *s)
{
    int      n;
    uint32_t val;

    if (s->rxp_size == 0 && s->rxp_pad == 0) {
        s->rxp_size                               = s->rx_packet_size[s->rx_packet_size_head];
        s->rx_packet_size[s->rx_packet_size_head] = 0;

        if (s->rxp_size != 0) {
            s->rx_packet_size_head = (s->rx_packet_size_head + 1023) & 1023;
            s->rxp_offset          = (s->rx_cfg >> 10) & 7;
            n                      = s->rxp_offset + s->rxp_size;

            switch (s->rx_cfg >> 30) {
                case 1:
                    n = (-n) & 3;
                    break;

                case 2:
                    n = (-n) & 7;
                    break;

                default:
                    n = 0;
                    break;
            }

            s->rxp_pad = n;
            DPRINTF("Pop packet size:%d offset:%d pad: %d\n", s->rxp_size, s->rxp_offset, s->rxp_pad);
        }
    }

    if (s->rxp_offset > 0) {
        s->rxp_offset--;
        val = 0;
    } else if (s->rxp_size > 0) {
        s->rxp_size--;
        val = s->rx_fifo[s->rx_fifo_head++];

        if (s->rx_fifo_head >= s->rx_fifo_size) {
            s->rx_fifo_head -= s->rx_fifo_size;
        }

        s->rx_fifo_used--;
    } else if (s->rxp_pad > 0) {
        s->rxp_pad--;
        val = 0;
    } else {
        DPRINTF("RX underflow\n");
        s->int_sts |= RXE_INT;
        val = 0;
    }

    lan9118_update(s);
    return val;
}

/**
 * @brief 发送已组装完成的报文，并向 TX 状态 FIFO 追加一条完成状态
 * @details 未检查 MAC_CR_TXEN（FIXME）。若 PHY 控制寄存器置了 0x4000 环回位，则把报文
 * 直接回灌给 lan9118_receive；否则在网口已接入交换机时同步 m_pktlen = m_len 后调用
 * vmm_port2switch_xfer_mbuf 发出，并立即重新申请一块发送 mbuf。发送上下文的 fifo_used
 * 清零后，取命令字 B 的高 16 位（报文标签）作为状态字写入 TX 状态 FIFO；状态 FIFO 已
 * 满 512 项时直接返回不记录状态，写满后则置 TSFF_INT。
 * @note 本函数不触发中断，TX_IOC_INT 由 tx_fifo_push 按命令字 A 的相应位另行置起。
 * @param s 设备状态指针（in/out：使用并重置 txp 上下文，更新 tx_status_fifo 及其计数）
 */
static void do_tx_packet(struct lan9118_state *s)
{
    int      n;
    uint32_t status;
#ifdef DEBUG_LAN9118
    char             tname[30];
    struct vmm_mbuf *mbuf = txp_mbuf(s);

    DPRINTF("LAN9118: %s pkt with srcaddr[%s]", __func__, ethaddr_to_str(tname, ether_srcmac(mtod(mbuf, uint8_t *))));
    DPRINTF(", dstaddr[%s]", ethaddr_to_str(tname, ether_dstmac(mtod(mbuf, uint8_t *))));
    DPRINTF(", ethertype: 0x%04X\n", ether_type(mtod(mbuf, uint8_t *)));
    DPRINTF("LAN9118: %s[mbuf(data: 0x%X, len: %d)] to ", __func__, txp_mbuf(s)->m_data, txp_mbuf(s)->m_len);
#endif

    /* FIXME: Honor TX disable, and allow queueing of packets.  */
    if (s->phy_control & 0x4000) {
        DPRINTF(" - phy-loopback\n");
        lan9118_receive(s, txp_mbuf(s));
    } else {
        if (s->port->nsw) {
            DPRINTF(" - switch\n");
            /* we know the data is contiguous in this mbuf,
             * so we update mbuf->m_pktlen */
            txp_mbuf(s)->m_pktlen = txp_mbuf(s)->m_len;
            vmm_port2switch_xfer_mbuf(s->port, txp_mbuf(s));
            MGETHDR(txp_mbuf(s), 0, 0);
            MEXTMALLOC(txp_mbuf(s), LAN9118_MTU, 0);
        }
    }

    s->txp->fifo_used = 0;

    if (s->tx_status_fifo_used == 512) {
        /* Status FIFO full */
        return;
    }

    /* Add entry to status FIFO.  */
    status = s->txp->cmd_b & 0xffff0000u;
    DPRINTF("Sent packet tag:%04x len %d\n", status >> 16, txp_mbuf_len(s));
    n                    = (s->tx_status_fifo_head + s->tx_status_fifo_used) & 511;
    s->tx_status_fifo[n] = status;
    s->tx_status_fifo_used++;

    if (s->tx_status_fifo_used == 512) {
        s->int_sts |= TSFF_INT;
        /* TODO: Stop transmission.  */
    }
}

/**
 * @brief 弹出 RX 状态 FIFO 的一项
 * @details 先无条件读取 head 位置的旧值，只有 FIFO 非空时才递减已用计数并前移读指针
 * （按 rx_status_fifo_size 回绕）。
 * @note FIFO 为空时返回的是上一项残留值，硬件定义的空 FIFO 返回值未作模拟。
 * @param s 设备状态指针（in/out：读取并推进 rx_status_fifo_head/rx_status_fifo_used）
 * @return 弹出的 32 位 RX 状态字（空 FIFO 时为陈旧值）
 */
static uint32_t rx_status_fifo_pop(struct lan9118_state *s)
{
    uint32_t val;

    val = s->rx_status_fifo[s->rx_status_fifo_head];

    if (s->rx_status_fifo_used != 0) {
        s->rx_status_fifo_used--;
        s->rx_status_fifo_head++;

        if (s->rx_status_fifo_head >= s->rx_status_fifo_size) {
            s->rx_status_fifo_head -= s->rx_status_fifo_size;
        }

        /* ??? What value should be returned when the FIFO is empty?  */
        DPRINTF("RX status pop 0x%08x\n", val);
    }

    return val;
}

/**
 * @brief 弹出 TX 状态 FIFO 的一项
 * @details 与 RX 状态 FIFO 相同：先无条件读取 head 位置的旧值，FIFO 非空时才递减已用
 * 计数并把读指针按 512 回绕前移。
 * @param s 设备状态指针（in/out：读取并推进 tx_status_fifo_head/tx_status_fifo_used）
 * @return 弹出的 32 位 TX 状态字（高 16 位为报文标签；空 FIFO 时为陈旧值）
 */
static uint32_t tx_status_fifo_pop(struct lan9118_state *s)
{
    uint32_t val;

    val = s->tx_status_fifo[s->tx_status_fifo_head];

    if (s->tx_status_fifo_used != 0) {
        s->tx_status_fifo_used--;
        s->tx_status_fifo_head = (s->tx_status_fifo_head + 1) & 511;
        /* ??? What value should be returned when the FIFO is empty?  */
    }

    return val;
}

/**
 * @brief 向 TX 数据 FIFO 写入一个字，并驱动发送组包状态机
 * @details 状态机三态：
 * - TX_IDLE：把该字按 0x831f37ff 掩码保存为命令字 A（bit31 发送完成中断、bit12 触发
 *   发送、bit13 首段、bit0..10 段长度、bit16..20 首字内偏移），转入 TX_B；
 * - TX_B：若命令字 A 的 0x2000（首段）置位，则保存命令字 B（高 16 位为标签）、解析段
 *   长度与首字偏移，清空 mbuf 长度并计算结尾填充字数；随后进入 TX_DATA；
 * - TX_DATA：先按 offset 整字丢弃（offset -= 4），offset 不足 4 时把该字按小端逐字节
 *   追加到发送 mbuf 并递减 buffer_size，数据用完且填充为 0 时结束：命令字 A 的 0x1000
 *   置位则调用 do_tx_packet 发出，bit31 置位则置 TX_IOC_INT，状态回到 TX_IDLE。
 * @note 结尾填充字数由 (buffer_size + offset + 3) >> 2 的高 2 位决定，实现中判断的是
 *       字数的 bit24..25，对合法长度恒为 0，因此 pad 实际总为 0（沿用上游模型行为）。
 * @param s 设备状态指针（in/out：更新 txp 状态机、发送 mbuf 内容、fifo_used 与 int_sts）
 * @param val 写入 TX FIFO 的 32 位字（in）
 */
static void tx_fifo_push(struct lan9118_state *s, uint32_t val)
{
    int n;

    if (s->txp->fifo_used == s->tx_fifo_size) {
        s->int_sts |= TDFO_INT;
        return;
    }

    switch (s->txp->state) {
        case TX_IDLE:
            s->txp->cmd_a = val & 0x831f37ff;
            s->txp->fifo_used++;
            s->txp->state = TX_B;
            break;

        case TX_B:
            if (s->txp->cmd_a & 0x2000) {
                /* First segment */
                s->txp->cmd_b = val;
                s->txp->fifo_used++;
                s->txp->buffer_size = s->txp->cmd_a & 0x7ff;
                s->txp->offset      = (s->txp->cmd_a >> 16) & 0x1f;
                /* End alignment does not include command words.  */
                n                   = (s->txp->buffer_size + s->txp->offset + 3) >> 2;

                switch ((n >> 24) & 3) {
                    case 1:
                        n = (-n) & 3;
                        break;

                    case 2:
                        n = (-n) & 7;
                        break;

                    default:
                        n = 0;
                }

                s->txp->pad     = n;
                txp_mbuf_len(s) = 0;
            }

            DPRINTF("Block len:%d offset:%d pad:%d cmd %08x\n", s->txp->buffer_size, s->txp->offset, s->txp->pad, s->txp->cmd_a);
            s->txp->state = TX_DATA;
            break;

        case TX_DATA:
            if (s->txp->offset >= 4) {
                s->txp->offset -= 4;
                break;
            }

            if (s->txp->buffer_size <= 0 && s->txp->pad != 0) {
                s->txp->pad--;
            } else {
                n = 4;

                while (s->txp->offset) {
                    val >>= 8;
                    n--;
                    s->txp->offset--;
                }

                /* Documentation is somewhat unclear on the ordering of bytes
                   in FIFO words.  Empirical results show it to be little-endian.
                   */
                /* TODO: FIFO overflow checking.  */
                while (n--) {
                    *(mtod(txp_mbuf(s), uint8_t *) + txp_mbuf_len(s)) = val & 0xff;
                    txp_mbuf_len(s)++;
                    val >>= 8;
                    s->txp->buffer_size--;
                }

                s->txp->fifo_used++;
            }

            if (s->txp->buffer_size <= 0 && s->txp->pad == 0) {
                if (s->txp->cmd_a & 0x1000) {
                    do_tx_packet(s);
                }

                if (s->txp->cmd_a & 0x80000000) {
                    s->int_sts |= TX_IOC_INT;
                }

                s->txp->state = TX_IDLE;
            }

            break;
        default:
            break;
    }
}

/**
 * @brief 读取 PHY(MII) 寄存器
 * @details 支持 0 基本控制、1 基本状态、2/3 芯片 ID（固定 0x0007/0xc0d1）、4 自动协商
 * 能力通告、5 链路伙伴能力（固定 0x0f71）、6 自动协商扩展（固定 1）、29 中断源（读后
 * 清除 phy_int 并刷新中断）、30 中断屏蔽；其余寄存器未实现。
 * @param s 设备状态指针（in/out：读 case 29 会清除 phy_int 并更新 int_sts）
 * @param reg MII 寄存器编号（in，0..31）
 * @return 寄存器值；未实现的编号经 BADF 打印后返回 0
 */
static uint32_t do_phy_read(struct lan9118_state *s, int reg)
{
    uint32_t val;

    switch (reg) {
        case 0: /* Basic Control */
            return s->phy_control;

        case 1: /* Basic Status */
            return s->phy_status;

        case 2: /* ID1 */
            return 0x0007;

        case 3: /* ID2 */
            return 0xc0d1;

        case 4: /* Auto-neg advertisement */
            return s->phy_advertise;

        case 5: /* Auto-neg Link Partner Ability */
            return 0x0f71;

        case 6: /* Auto-neg Expansion */
            return 1;

        /* TODO 17, 18, 27, 29, 30, 31 */
        case 29: /* Interrupt source.  */
            val        = s->phy_int;
            s->phy_int = 0;
            phy_update_irq(s);
            return val;

        case 30: /* Interrupt mask */
            return s->phy_int_mask;

        default:
            BADF("PHY read reg %d\n", reg);
            return 0;
    }
}

/**
 * @brief 写入 PHY(MII) 寄存器
 * @details 支持的编号：0 基本控制（bit15 复位位置位时执行 phy_reset 并不再保存其它位；
 * 否则按 0x7980 掩码保存，且若写入值带 bit12 自动协商重启位则立即把 phy_status 的
 * “自动协商完成”位 0x0020 置起）；4 自动协商能力通告（按 0x2d7f 保存并强制 0x80 的
 * 100BASE-TX 全双工位）；30 中断屏蔽（只保留低 8 位，写入后刷新 PHY 中断）。其余编号
 * 不实现，只通过 BADF 打印。
 * @param s 设备状态指针（in/out：更新 phy_control/phy_status/phy_advertise/phy_int_mask，
 *          复位路径会重写全部 PHY 状态）
 * @param reg MII 寄存器编号（in，0..31）
 * @param val 写入值（in，按各寄存器的有效位掩码截取）
 */
static void do_phy_write(struct lan9118_state *s, int reg, uint32_t val)
{
    switch (reg) {
        case 0: /* Basic Control */
            if (val & 0x8000) {
                phy_reset(s);
                break;
            }

            s->phy_control = val & 0x7980;

            /* Complete autonegotiation immediately.  */
            if (val & 0x1000) {
                s->phy_status |= 0x0020;
            }

            break;

        case 4: /* Auto-neg advertisement */
            s->phy_advertise = (val & 0x2d7f) | 0x80;
            break;

        /* TODO 17, 18, 27, 31 */
        case 30: /* Interrupt mask */
            s->phy_int_mask = val & 0xff;
            phy_update_irq(s);
            break;

        default:
            BADF("PHY write reg %d = 0x%04x\n", reg, val);
    }
}

/**
 * @brief 写入 MAC 间接寄存器
 * @details 按寄存器编号分发：
 * - MAC_CR：若 RXEN 由 1 变 0 则置 RXSTOP_INT，再按 ~MAC_CR_RESERVED 掩码保存；
 * - MAC_ADDRH/MAC_ADDRL：分别更新网口 MAC 的 mac[4..5] 与 mac[0..3] 并通知地址变化；
 * - MAC_HASHH/MAC_HASHL：整字保存组播哈希表；
 * - MAC_MII_ACC：按 0xffc2 掩码保存；bit1（写使能）为 1 时用 mac_mii_data 写 PHY 寄存器
 *   ((val>>6)&0x1f)，为 0 时反向读取该 PHY 寄存器并回填 mac_mii_data；
 * - MAC_MII_DATA：只保留低 16 位；
 * - MAC_FLOW：只保留高 16 位；
 * - MAC_VLAN1：忽略（本模型不产生 FrameTooLong 状态）。
 * @note 其余编号（MAC_VLAN2/MAC_WUFF/MAC_WUCSR 等）未实现，只打印告警；告警里显示的
 *       寄存器号取的是 mac_cmd 的低 4 位而非本形参 reg。
 * @param s 设备状态指针（in/out：更新 MAC 影子寄存器、网口 MAC 地址、int_sts、mac_mii_data）
 * @param reg MAC 寄存器编号（in，取值见 MAC_* 定义）
 * @param val 写入值（in，按各寄存器有效位掩码截取）
 */
static void do_mac_write(struct lan9118_state *s, int reg, uint32_t val)
{
    switch (reg) {
        case MAC_CR:
            if ((s->mac_cr & MAC_CR_RXEN) != 0 && (val & MAC_CR_RXEN) == 0) {
                s->int_sts |= RXSTOP_INT;
            }

            s->mac_cr = val & ~MAC_CR_RESERVED;
            DPRINTF("MAC_CR: %08x\n", val);
            break;

        case MAC_ADDRH:
            vmm_netport_mac(s->port)[4] = val & 0xff;
            vmm_netport_mac(s->port)[5] = (val >> 8) & 0xff;
            lan9118_mac_changed(s);
            break;

        case MAC_ADDRL:
            vmm_netport_mac(s->port)[0] = val & 0xff;
            vmm_netport_mac(s->port)[1] = (val >> 8) & 0xff;
            vmm_netport_mac(s->port)[2] = (val >> 16) & 0xff;
            vmm_netport_mac(s->port)[3] = (val >> 24) & 0xff;
            lan9118_mac_changed(s);
            break;

        case MAC_HASHH:
            s->mac_hashh = val;
            break;

        case MAC_HASHL:
            s->mac_hashl = val;
            break;

        case MAC_MII_ACC:
            s->mac_mii_acc = val & 0xffc2;

            if (val & 2) {
                DPRINTF("PHY write %d = 0x%04x\n", (val >> 6) & 0x1f, s->mac_mii_data);
                do_phy_write(s, (val >> 6) & 0x1f, s->mac_mii_data);
            } else {
                s->mac_mii_data = do_phy_read(s, (val >> 6) & 0x1f);
                DPRINTF("PHY read %d = 0x%04x\n", (val >> 6) & 0x1f, s->mac_mii_data);
            }

            break;

        case MAC_MII_DATA:
            s->mac_mii_data = val & 0xffff;
            break;

        case MAC_FLOW:
            s->mac_flow = val & 0xffff0000;
            break;

        case MAC_VLAN1:
            /* Writing to this register changes a condition for
             * FrameTooLong bit in rx_status.  Since we do not set
             * FrameTooLong anyway, just ignore write to this.
             */
            break;

        default:
            vmm_printf("lan9118: Unimplemented MAC register write: %d = 0x%x\n", s->mac_cmd & 0xf, val);
    }
}

/**
 * @brief 读取 MAC 间接寄存器
 * @details MAC_ADDRH/MAC_ADDRL 由网口 MAC 字节现场拼成 32 位值（低字节在前），其余
 * 编号直接返回对应影子寄存器（MAC_CR、MAC_HASHH/L、MAC_MII_ACC、MAC_MII_DATA、
 * MAC_FLOW）。
 * @param s 设备状态指针（in：读取 MAC 影子寄存器与网口 MAC 地址；未实现分支还会读 mac_cmd）
 * @param reg MAC 寄存器编号（in，取值见 MAC_* 定义）
 * @return 寄存器值；未实现的编号（如 MAC_VLAN1/2、MAC_WUFF、MAC_WUCSR）打印告警后返回 0
 */
static uint32_t do_mac_read(struct lan9118_state *s, int reg)
{
    switch (reg) {
        case MAC_CR:
            return s->mac_cr;

        case MAC_ADDRH:
            return vmm_netport_mac(s->port)[4] | (vmm_netport_mac(s->port)[5] << 8);

        case MAC_ADDRL:
            return vmm_netport_mac(s->port)[0] | (vmm_netport_mac(s->port)[1] << 8) | (vmm_netport_mac(s->port)[2] << 16) |
                   (vmm_netport_mac(s->port)[3] << 24);

        case MAC_HASHH:
            return s->mac_hashh;
            break;

        case MAC_HASHL:
            return s->mac_hashl;
            break;

        case MAC_MII_ACC:
            return s->mac_mii_acc;

        case MAC_MII_DATA:
            return s->mac_mii_data;

        case MAC_FLOW:
            return s->mac_flow;

        default:
            vmm_printf("lan9118: Unimplemented MAC register read: %d\n", s->mac_cmd & 0xf);
    }

    return 0;
}

/**
 * @brief 执行 EEPROM 命令并同步更新 E2P_CMD / E2P_DATA
 * @details 先把命令码放入 E2P_CMD 的 bit28..30、地址放入低 8 位，同时保留 bit4 的
 * “加载成功”位，然后按命令码执行：0=读（e2p_data = eeprom[addr]）；1=禁止写；2=EWEN
 * 允许写；3=写（在已解锁时把 e2p_data 与 eeprom[addr] 按位与）；4=WRAL 写全部 128 字节
 * （同样按位与，此分支会复用 addr 作为循环变量）；5=擦除单字节为 0xff；6=ERAL 擦除全部；
 * 7=RELOAD 重新从 EEPROM 加载 MAC 地址。未解锁时写/擦除类命令被忽略。
 * @param s 设备状态指针（in/out：更新 e2p_cmd、e2p_data、eeprom_writable 与 eeprom[]）
 * @param cmd 命令码（in，0..7）
 * @param addr EEPROM 字节地址（in，0..127；WRAL 命令下被内部循环复用）
 */
static void lan9118_eeprom_cmd(struct lan9118_state *s, int cmd, int addr)
{
    s->e2p_cmd = (s->e2p_cmd & 0x10) | (cmd << 28) | addr;

    switch (cmd) {
        case 0:
            s->e2p_data = s->eeprom[addr];
            DPRINTF("EEPROM Read %d = 0x%02x\n", addr, s->e2p_data);
            break;

        case 1:
            s->eeprom_writable = 0;
            DPRINTF("EEPROM Write Disable\n");
            break;

        case 2: /* EWEN */
            s->eeprom_writable = 1;
            DPRINTF("EEPROM Write Enable\n");
            break;

        case 3: /* WRITE */
            if (s->eeprom_writable) {
                s->eeprom[addr] &= s->e2p_data;
                DPRINTF("EEPROM Write %d = 0x%02x\n", addr, s->e2p_data);
            } else {
                DPRINTF("EEPROM Write %d (ignored)\n", addr);
            }

            break;

        case 4: /* WRAL */
            if (s->eeprom_writable) {
                for (addr = 0; addr < 128; addr++) {
                    s->eeprom[addr] &= s->e2p_data;
                }

                DPRINTF("EEPROM Write All 0x%02x\n", s->e2p_data);
            } else {
                DPRINTF("EEPROM Write All (ignored)\n");
            }

            break;

        case 5: /* ERASE */
            if (s->eeprom_writable) {
                s->eeprom[addr] = 0xff;
                DPRINTF("EEPROM Erase %d\n", addr);
            } else {
                DPRINTF("EEPROM Erase %d (ignored)\n", addr);
            }

            break;

        case 6: /* ERAL */
            if (s->eeprom_writable) {
                memset(s->eeprom, 0xff, 128);
                DPRINTF("EEPROM Erase All\n");
            } else {
                DPRINTF("EEPROM Erase All (ignored)\n");
            }

            break;

        case 7: /* RELOAD */
            lan9118_reload_eeprom(s);
            break;
        default:
            break;
    }
}

/**
 * @brief CSR 寄存器（含 TX FIFO 窗口）写操作的统一实现
 * @details 先把 offset 限定在 0..0xff，并用 src &= ~src_mask 丢弃本次写操作无效的字节：
 * - 0x20..0x3f 视为 TX 数据 FIFO 窗口，加锁后直接 tx_fifo_push，不再刷新中断；
 * - 其余偏移在持锁下按 CSR_* 分发：INT_STS 为写 1 清除；INT_EN 屏蔽保留位并把 SW_INT
 *   合并进 INT_STS；RX_CFG 的 0x8000(RX_DUMP) 会清空 RX FIFO/状态计数与包长队列，其余
 *   按 0xcfff1ff0 保存；TX_CFG 的 0x8000 清空 TX 状态 FIFO、0x4000 复位发送状态机；
 *   HW_CFG 的 bit0(SRST) 触发整芯片复位（延后到解锁之后执行），否则按 0x003f300 合并并
 *   保留原有 bit2；RX_DP_CTRL 的 bit31 跳到下一个 RX 报文；PMT_CTRL 的 0x400 复位 PHY，
 *   并按 0x34e 合并；GPT_CFG 的使能位发生翻转时启动/停止定时器；MAC_CSR_CMD 的 bit31
 *   有效时按 bit30 决定用 do_mac_read 回填 mac_data 还是用 mac_data 执行 do_mac_write；
 *   E2P_CMD 按 (src>>28)&7 与低 7 位地址执行 EEPROM 命令；WORD_SWAP 保存但因 32 位模式
 *   而不使用。
 * - 未识别的偏移只打印告警。
 * 处理完成后统一调用 lan9118_update 刷新中断输出。
 * @param s 设备状态指针（in/out：几乎全部影子寄存器与 FIFO 状态都可能被更新）
 * @param offset CSR/TX FIFO 的字节偏移（in，内部按 0xff 取模）
 * @param src_mask 无效字节掩码（in：调用方按访问宽度给出，如写 8 位为 0xFFFFFF00）
 * @param src 写入的原始数据（in，先与 ~src_mask 相与后再使用）
 * @return 恒为 VMM_OK
 */
static int lan9118_reg_write(struct lan9118_state *s, physical_addr_t offset, uint32_t src_mask, uint32_t src)
{
    bool do_reset = FALSE;
    offset &= 0xff;
    src = src & ~src_mask;

    DPRINTF("Write reg 0x%02x = 0x%08x\n", (int)offset, src);

    if (offset >= 0x20 && offset < 0x40) {
        vmm_spin_lock(&s->lock);
        /* TX FIFO */
        tx_fifo_push(s, src);
        vmm_spin_unlock(&s->lock);
        return VMM_OK;
    }

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case CSR_IRQ_CFG:
            /* TODO: Implement interrupt deassertion intervals.  */
            src &= (IRQ_EN | IRQ_POL | IRQ_TYPE);
            s->irq_cfg = (s->irq_cfg & IRQ_INT) | src;
            break;

        case CSR_INT_STS:
            s->int_sts &= ~src;
            break;

        case CSR_INT_EN:
            s->int_en = src & ~RESERVED_INT;
            s->int_sts |= src & SW_INT;
            break;

        case CSR_FIFO_INT:
            DPRINTF("FIFO INT levels %08x\n", src);
            s->fifo_int = src;
            break;

        case CSR_RX_CFG:
            if (src & 0x8000) {
                /* RX_DUMP */
                s->rx_fifo_used                           = 0;
                s->rx_status_fifo_used                    = 0;
                s->rx_packet_size_tail                    = s->rx_packet_size_head;
                s->rx_packet_size[s->rx_packet_size_head] = 0;
            }

            s->rx_cfg = src & 0xcfff1ff0;
            break;

        case CSR_TX_CFG:
            if (src & 0x8000) {
                s->tx_status_fifo_used = 0;
            }

            if (src & 0x4000) {
                s->txp->state     = TX_IDLE;
                s->txp->fifo_used = 0;
                s->txp->cmd_a     = 0xffffffff;
            }

            s->tx_cfg = src & 6;
            break;

        case CSR_HW_CFG:
            if (src & 1) {
                /* SRST */
                do_reset = TRUE;
            } else {
                s->hw_cfg = (src & 0x003f300) | (s->hw_cfg & 0x4);
            }

            break;

        case CSR_RX_DP_CTRL:
            if (src & 0x80000000) {
                /* Skip forward to next packet.  */
                s->rxp_pad    = 0;
                s->rxp_offset = 0;

                if (s->rxp_size == 0) {
                    /* Pop a word to start the next packet.  */
                    rx_fifo_pop(s);
                    s->rxp_pad    = 0;
                    s->rxp_offset = 0;
                }

                s->rx_fifo_head += s->rxp_size;

                if (s->rx_fifo_head >= s->rx_fifo_size) {
                    s->rx_fifo_head -= s->rx_fifo_size;
                }
            }

            break;

        case CSR_PMT_CTRL:
            if (src & 0x400) {
                phy_reset(s);
            }

            s->pmt_ctrl &= ~0x34e;
            s->pmt_ctrl |= (src & 0x34e);
            break;

        case CSR_GPIO_CFG:
            /* Probably just enabling LEDs.  */
            s->gpio_cfg = src & 0x7777071f;
            break;

        case CSR_GPT_CFG:
            if ((s->gpt_cfg ^ src) & GPT_TIMER_EN) {
                if (src & GPT_TIMER_EN) {
                    s->gpt_count = (src & 0xffff);
                    gpt_reload(s, 1);
                } else {
                    vmm_timer_event_stop(&s->event);
                    s->gpt_count = (src & 0xffff);
                }
            }

            s->gpt_cfg = src & (GPT_TIMER_EN | 0xffff);
            break;

        case CSR_WORD_SWAP:
            /* Ignored because we're in 32-bit mode.  */
            s->word_swap = src;
            break;

        case CSR_MAC_CSR_CMD:
            s->mac_cmd = src & 0x4000000f;

            if (src & 0x80000000) {
                if (src & 0x40000000) {
                    s->mac_data = do_mac_read(s, src & 0xf);
                    DPRINTF("MAC read %d = 0x%08x\n", src & 0xf, s->mac_data);
                } else {
                    DPRINTF("MAC write %d = 0x%08x\n", src & 0xf, s->mac_data);
                    do_mac_write(s, src & 0xf, s->mac_data);
                }
            }

            break;

        case CSR_MAC_CSR_DATA:
            s->mac_data = src;
            break;

        case CSR_AFC_CFG:
            s->afc_cfg = src & 0x00ffffff;
            break;

        case CSR_E2P_CMD:
            lan9118_eeprom_cmd(s, (src >> 28) & 7, src & 0x7f);
            break;

        case CSR_E2P_DATA:
            s->e2p_data = src & 0xff;
            break;

        default:
            vmm_printf("lan9118_write: Bad reg 0x%x = %x\n", (int)offset, (int)src);
            break;
    }

    lan9118_update(s);
    vmm_spin_unlock(&s->lock);

    if (do_reset) {
        lan9118_state_reset(s);
    }

    return VMM_OK;
}

/**
 * @brief CSR 寄存器（含 RX FIFO 窗口与状态 FIFO）读操作的统一实现
 * @details 偏移 0x00..0x1f 是 RX 数据 FIFO，直接弹出一个字返回；0x40 弹出 RX 状态 FIFO，
 * 0x44 以不推进指针的方式读一个状态字（注意其下标用的是 tx_status_fifo_head），0x48 弹出
 * TX 状态 FIFO，0x4c 窥视 TX 状态 FIFO 当前项。CSR 只读常量：ID_REV 返回
 * 0x01180001、BYTE_TEST 返回 0x87654321、RX_DP_CTRL 与 RX_DROP 返回 0；RX_FIFO_INF 为
 * “RX 状态 FIFO 已用项数<<16 | RX 数据 FIFO 已用字节数（字数<<2）”，TX_FIFO_INF 为
 * “TX 状态 FIFO 已用项数<<16 | TX 数据 FIFO 剩余字数”；GPT_CNT 取 gpt_counter_value，
 * FREE_RUN 用纳秒时间差除以 40（25MHz 计数）后对 2^32 取模。其余 CSR 返回各自影子值。
 * @note 未识别的偏移会打印告警并返回 VMM_ERR_FAIL，且此时不会释放已持有的自旋锁。
 * @param s 设备状态指针（in/out：读 FIFO/GPT 会推进其读写指针与中断状态）
 * @param offset 字节偏移（in）
 * @param dst 输出参数，存放读到的 32 位寄存器值（out）
 * @return 成功返回 VMM_OK；偏移未实现时返回 VMM_ERR_FAIL
 */
static int lan9118_reg_read(struct lan9118_state *s, physical_addr_t offset, uint32_t *dst)
{
    uint64_t cval;

    if (offset < 0x20) {
        /* RX FIFO */
        *dst = rx_fifo_pop(s);
        return VMM_OK;
    }

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x40:
            *dst = rx_status_fifo_pop(s);
            break;

        case 0x44:
            *dst = s->rx_status_fifo[s->tx_status_fifo_head];
            break;

        case 0x48:
            *dst = tx_status_fifo_pop(s);
            break;

        case 0x4c:
            *dst = s->tx_status_fifo[s->tx_status_fifo_head];
            break;

        case CSR_ID_REV:
            *dst = 0x01180001;
            break;

        case CSR_IRQ_CFG:
            *dst = s->irq_cfg;
            break;

        case CSR_INT_STS:
            *dst = s->int_sts;
            break;

        case CSR_INT_EN:
            *dst = s->int_en;
            break;

        case CSR_BYTE_TEST:
            *dst = 0x87654321;
            break;

        case CSR_FIFO_INT:
            *dst = s->fifo_int;
            break;

        case CSR_RX_CFG:
            *dst = s->rx_cfg;
            break;

        case CSR_TX_CFG:
            *dst = s->tx_cfg;
            break;

        case CSR_HW_CFG:
            *dst = s->hw_cfg;
            break;

        case CSR_RX_DP_CTRL:
            *dst = 0;
            break;

        case CSR_RX_FIFO_INF:
            *dst = (s->rx_status_fifo_used << 16) | (s->rx_fifo_used << 2);
            break;

        case CSR_TX_FIFO_INF:
            *dst = (s->tx_status_fifo_used << 16) | (s->tx_fifo_size - s->txp->fifo_used);
            break;

        case CSR_PMT_CTRL:
            *dst = s->pmt_ctrl;
            break;

        case CSR_GPIO_CFG:
            *dst = s->gpio_cfg;
            break;

        case CSR_GPT_CFG:
            *dst = s->gpt_cfg;
            break;

        case CSR_GPT_CNT:
            *dst = gpt_counter_value(s);
            break;

        case CSR_WORD_SWAP:
            *dst = s->word_swap;
            break;

        case CSR_FREE_RUN:
            cval = udiv64((vmm_timer_timestamp() - s->free_timer_start_tstamp), (uint64_t)40);
            *dst = umod64(cval, 0x100000000ULL);
            break;

        case CSR_RX_DROP:
            /* TODO: Implement dropped frames counter.  */
            *dst = 0;
            break;

        case CSR_MAC_CSR_CMD:
            *dst = s->mac_cmd;
            break;

        case CSR_MAC_CSR_DATA:
            *dst = s->mac_data;
            break;

        case CSR_AFC_CFG:
            *dst = s->afc_cfg;
            break;

        case CSR_E2P_CMD:
            *dst = s->e2p_cmd;
            break;

        case CSR_E2P_DATA:
            *dst = s->e2p_data;
            break;

        default:
            vmm_printf("lan9118_read: Bad reg 0x%x\n", (int)offset);
            return VMM_ERR_FAIL;
    }

    vmm_spin_unlock(&s->lock);
    return VMM_OK;
}

/**
 * @brief 模拟设备 8 位读入口：按 32 位读回后截取低字节
 * @note 读 RX FIFO 窗口（offset < 0x20）时，一次 8 位读同样会消耗一个完整的 32 位字。
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in，透传给 lan9118_reg_read）
 * @param dst 输出参数，保存寄存器值的低 8 位（out，仅在成功时写入）
 * @return 透传 lan9118_reg_read 的结果：VMM_OK 或 VMM_ERR_FAIL
 */
static int lan9118_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = lan9118_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 模拟设备 16 位读入口：按 32 位读回后截取低半字
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in，透传给 lan9118_reg_read）
 * @param dst 输出参数，保存寄存器值的低 16 位（out，仅在成功时写入）
 * @return 透传 lan9118_reg_read 的结果：VMM_OK 或 VMM_ERR_FAIL
 */
static int lan9118_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = lan9118_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 模拟设备 32 位读入口：直接透传到 lan9118_reg_read
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param dst 输出参数，保存读回的 32 位值（out，未识别寄存器时不写入）
 * @return 透传 lan9118_reg_read 的结果：VMM_OK 或 VMM_ERR_FAIL
 */
static int lan9118_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return lan9118_reg_read(edev->private, offset, dst);
}

/**
 * @brief 模拟设备 8 位写入口：以 0xFFFFFF00 屏蔽掉未写入的高 3 字节
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 8 位数据（in，零扩展后进入 32 位写路径）
 * @return 透传 lan9118_reg_write 的结果，恒为 VMM_OK
 */
static int lan9118_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return lan9118_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 模拟设备 16 位写入口：以 0xFFFF0000 屏蔽掉未写入的高 2 字节
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 16 位数据（in，零扩展后进入 32 位写路径）
 * @return 透传 lan9118_reg_write 的结果，恒为 VMM_OK
 */
static int lan9118_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return lan9118_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 模拟设备 32 位写入口：全部字节均视为有效
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 32 位数据（in）
 * @return 透传 lan9118_reg_write 的结果，恒为 VMM_OK
 */
static int lan9118_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return lan9118_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 探测并创建 LAN9118 模拟设备实例
 * @details 流程：分配并清零设备状态；从设备树读取 interrupts 属性得到中断号；把状态挂到
 * edev->private 并记录所属客户机；以“客户机名/节点名”分配虚拟网口，设置 MTU 为
 * LAN9118_MTU、注册链路变化/可接收/交换机下发三个回调后注册网口；若设备树带 "switch"
 * 属性则把网口加入指定网络交换机；用网口当前 MAC 初始化 EEPROM（首字节写入 0xa5 魔数）；
 * 初始化 PMT_CTRL、发送上下文指针、GPT 定时器事件与发送 mbuf。
 * @note 设备树 "switch" 指定的交换机不存在时调用 vmm_panic 终止；MGETHDR/MEXTMALLOC 的
 *       失败未检查。
 * @param guest 拥有该设备的客户机（in，保存到 s->guest 并参与网口命名）
 * @param edev 匹配到的模拟设备（out：成功时其 private 指向新分配的设备状态）
 * @param eid 设备树匹配项（in，本函数未使用，兼容/匹配信息已由框架给出）
 * @return 成功返回 VMM_OK；状态或网口分配失败返回 VMM_ERR_NOMEM；读取中断号失败返回
 *         vmm_device_tree_read_u32_atindex 的错误码；注册网口失败返回其错误码
 */
static int lan9118_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                   i, rc = VMM_OK;
    char                  tname[64];
    const char           *attr;
    struct vmm_netswitch *nsw;
    struct lan9118_state *s = NULL;

    s                       = vmm_zalloc(sizeof(struct lan9118_state));

    if (!s) {
        vmm_printf("%s: state alloc failed\n", __func__);
        rc = VMM_ERR_NOMEM;
        goto lan9118_emulator_probe_done;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        vmm_printf("%s: no interrupts found\n", __func__);
        goto lan9118_emulator_probe_freestate_failed;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);
    edev->private = s;

    vmm_sprintf(tname, "%s/%s", guest->name, edev->node->name);
    s->port = vmm_netport_alloc(tname, VMM_NETPORT_DEF_QUEUE_SIZE);

    if (!s->port) {
        vmm_printf("%s: netport alloc failed\n", __func__);
        rc = VMM_ERR_NOMEM;
        goto lan9118_emulator_probe_freestate_failed;
    }

    s->port->mtu              = LAN9118_MTU;
    s->port->link_changed     = lan9118_set_link;
    s->port->can_receive      = lan9118_can_receive;
    s->port->switch2port_xfer = lan9118_switch2port_xfer;
    s->port->private          = s;

    rc                        = vmm_netport_register(s->port);

    if (rc) {
        vmm_printf("%s: netport register failed\n", __func__);
        goto lan9118_emulator_probe_freeport_failed;
    }

    if (vmm_device_tree_read_string(edev->node, "switch", &attr) == VMM_OK) {
        nsw = vmm_netswitch_find((char *)attr);

        if (!nsw) {
            vmm_panic("%s: Cannot find netswitch \"%s\"\n", __func__, (char *)attr);
        }

        vmm_netswitch_port_add(nsw, s->port);
    }

    s->eeprom[0] = 0xa5;

    for (i = 0; i < 6; i++) {
        s->eeprom[i + 1] = vmm_netport_mac(s->port)[i];
    }

    s->pmt_ctrl = 1;
    s->txp      = &s->tx_packet;

    INIT_TIMER_EVENT(&s->event, &gpt_event, s);

    MGETHDR(txp_mbuf(s), 0, 0);
    MEXTMALLOC(txp_mbuf(s), LAN9118_MTU, 0);

    goto lan9118_emulator_probe_done;

lan9118_emulator_probe_freeport_failed:
    vmm_netport_free(s->port);
lan9118_emulator_probe_freestate_failed:
    vmm_free(s);
lan9118_emulator_probe_done:
    return rc;
}

/**
 * @brief 移除 LAN9118 模拟设备并释放其资源
 * @details 注销并释放虚拟网口，释放尚未归还的发送 mbuf，回收设备状态内存并把
 * edev->private 置空。
 * @note 未显式停止可能仍在排队中的 GPT 定时器事件，也未把网口从网络交换机上摘除。
 * @param edev 待移除的模拟设备（in/out：其 private 被释放并置为 NULL）
 * @return 恒为 VMM_OK
 */
static int lan9118_emulator_remove(vmm_emulate_device_t *edev)
{
    struct lan9118_state *s = edev->private;

    vmm_netport_unregister(s->port);
    vmm_netport_free(s->port);

    if (txp_mbuf(s)) {
        m_freem(txp_mbuf(s));
        txp_mbuf(s) = NULL;
    }

    vmm_free(s);

    edev->private = NULL;

    return VMM_OK;
}

/** @name 设备匹配表与模拟器对象定义
 * @{
 */
static struct vmm_device_tree_nodeid lan9118_emuid_table[] = {
    {
     .type       = "nic",            /**< 设备类型：网卡 */
     .compatible = "smsc,lan9118",   /**< 设备树 compatible 匹配串 */
     .data       = NULL,             /**< 无附加匹配数据 */
     },
    {/* end of list */},
};

static vmm_emulator_t lan9118_emulator = {
    .name        = "lan9118",                        /**< 模拟器名称 */
    .match_table = lan9118_emuid_table,              /**< 设备树匹配表 */
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN, /**< 客户机侧按小端访问 */
    .probe       = lan9118_emulator_probe,           /**< 探测并创建实例 */
    .read8       = lan9118_emulator_read8,           /**< 8 位 MMIO 读 */
    .write8      = lan9118_emulator_write8,          /**< 8 位 MMIO 写 */
    .read16      = lan9118_emulator_read16,          /**< 16 位 MMIO 读 */
    .write16     = lan9118_emulator_write16,         /**< 16 位 MMIO 写 */
    .read32      = lan9118_emulator_read32,          /**< 32 位 MMIO 读 */
    .write32     = lan9118_emulator_write32,         /**< 32 位 MMIO 写 */
    .reset       = lan9118_emulator_reset,           /**< 设备复位 */
    .remove      = lan9118_emulator_remove,          /**< 设备移除 */
};
/** @} */

/**
 * @brief 模块初始化：向设备模拟框架注册 LAN9118 模拟器
 * @return 透传 vmm_device_emulate_register_emulator 的结果，成功为 VMM_OK
 */
static int __init lan9118_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&lan9118_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit lan9118_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&lan9118_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
