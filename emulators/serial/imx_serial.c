/**
 * Copyright (C) 2014-2016 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file imx_serial.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief Motorola/Freescale i.MX 串口模拟器
 * @details 以设备模拟方式向客户机呈现 i.MX 系列 UART：解码 URXD0/URTX0、UCR1-4、UFCR、
 * USR1/USR2、UTS 等寄存器，用影子数组与接收 FIFO 维护状态，客户机写出的字符经 vmm_vserial
 * 送往主机，主机侧字符入接收 FIFO 后按触发级别置状态位并驱动接收/发送中断。
 *
 * The source has been largely adapted from PL011 emulator.
 */

#include <libs/fifo.h>
#include <libs/stringlib.h>
#include <vio/vmm_vserial.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC          "IMX Serial Emulator"
#define MODULE_AUTHOR        "Jimmy Durand Wesolowski"
#define MODULE_LICENSE       "GPL"
#define MODULE_IPRIORITY     (VMM_VSERIAL_IPRIORITY + 1)
#define MODULE_INIT          imx_emulator_init
#define MODULE_EXIT          imx_emulator_exit

/** @name 寄存器字节偏移（相对设备 MMIO 基址）
 * @{
 */
#define URXD0                0x0  /**< 接收数据寄存器 0（读：取出接收 FIFO 中的字符） */
#define URTX0                0x40 /* 发送数据寄存器 0（写：把字符送入发送路径） */
#define UCR1                 0x80 /* 控制寄存器 1 */
#define UCR2                 0x84 /* 控制寄存器 2 */
#define UCR3                 0x88 /* 控制寄存器 3 */
#define UCR4                 0x8c /* 控制寄存器 4 */
#define UFCR                 0x90 /* FIFO 控制寄存器 */
#define USR1                 0x94 /* 状态寄存器 1 */
#define USR2                 0x98 /* 状态寄存器 2 */
#define UESC                 0x9c /* 转义字符寄存器 */
#define UTIM                 0xa0 /* 转义定时器寄存器 */
#define UBIR                 0xa4 /* BRM 增量寄存器 */
#define UBMR                 0xa8 /* BRM 调制器寄存器 */
#define UBRC                 0xac /* 波特率计数寄存器 */
#define IMX21_ONEMS          0xb0 /* 1 毫秒计数器寄存器 */
/** @} */

/** @brief 接收 FIFO（rd_fifo）的容量（字符数） */
#define IMX_FIFO_SIZE        32

/** @name UART 测试寄存器（UTS）在不同 i.MX 系列上的偏移
 * @{
 */
#define IMX1_UTS             0xd0 /**< i.MX1 上的 UART 测试寄存器偏移 */
#define IMX21_UTS            0xb4 /**< 除 i.MX1 外其他 i.MX 上的 UART 测试寄存器偏移 */
/** @} */

/** @name URXD0 接收寄存器位域
 * @{
 */
#define URXD_DUMMY_READ      (1 << 16)         /* 占位读位（模型未使用） */
#define URXD_CHARRDY         (1 << 15)         /* 字符就绪标志 */
#define URXD_ERR             (1 << 14)         /* 接收错误标志 */
#define URXD_OVRRUN          (1 << 13)         /* 接收溢出 */
#define URXD_FRMERR          (1 << 12)         /* 帧错误 */
#define URXD_BRK             (1 << 11)         /* 检测到中断（break）条件 */
#define URXD_PRERR           (1 << 10)         /* 奇偶校验错误 */
#define URXD_RX_DATA         (0xFF << 0)       /* 接收到的数据字节（低 8 位） */
/** @} */

/** @name UCR1 控制寄存器 1 位域
 * @{
 */
#define UCR1_ADEN            (1 << 15)         /* 自动波特率检测中断使能 */
#define UCR1_ADBR            (1 << 14)         /* 自动波特率检测使能 */
#define UCR1_TRDYEN          (1 << 13)         /* 发送就绪中断使能 */
#define UCR1_IDEN            (1 << 12)         /* 空闲状态中断使能 */
#define UCR1_ICD_REG(x)      (((x) & 3) << 10) /* 空闲状态检测（写入 UCR1 bit10..11） */
#define UCR1_RRDYEN          (1 << 9)          /* 接收就绪中断使能 */
#define UCR1_RDMAEN          (1 << 8)          /* 接收就绪 DMA 使能 */
#define UCR1_IREN            (1 << 7)          /* 红外接口使能 */
#define UCR1_TXMPTYEN        (1 << 6)          /* 发送 FIFO 空中断使能 */
#define UCR1_RTSDEN          (1 << 5)          /* RTS 电平变化中断使能 */
#define UCR1_SNDBRK          (1 << 4)          /* 发送 break */
#define UCR1_TDMAEN          (1 << 3)          /* 发送就绪 DMA 使能 */
#define IMX1_UCR1_UARTCLKEN  (1 << 2)          /* UART 时钟使能（仅 i.MX1） */
#define UCR1_ATDMAEN         (1 << 2)          /* 老化（aging）DMA 定时器使能 */
#define UCR1_DOZE            (1 << 1)          /* Doze 低功耗模式 */
#define UCR1_UARTEN          (1 << 0)          /* UART 总使能 */
/** @} */

/** @name UCR2 控制寄存器 2 位域
 * @{
 */
#define UCR2_ESCI            (1 << 15)         /* 转义序列中断使能 */
#define UCR2_IRTS            (1 << 14)         /* 忽略 RTS 引脚 */
#define UCR2_CTSC            (1 << 13)         /* CTS 引脚控制使能 */
#define UCR2_CTS             (1 << 12)         /* 清除发送（Clear To Send） */
#define UCR2_ESCEN           (1 << 11)         /* 转义功能使能 */
#define UCR2_PREN            (1 << 8)          /* 奇偶校验使能 */
#define UCR2_PROE            (1 << 7)          /* 奇偶校验奇/偶选择 */
#define UCR2_STPB            (1 << 6)          /* 停止位数量 */
#define UCR2_WS              (1 << 5)          /* 数据字长 */
#define UCR2_RTSEN           (1 << 4)          /* 请求发送（RTS）中断使能 */
#define UCR2_ATEN            (1 << 3)          /* 老化定时器使能 */
#define UCR2_TXEN            (1 << 2)          /* 发送器使能 */
#define UCR2_RXEN            (1 << 1)          /* 接收器使能 */
#define UCR2_SRST            (1 << 0)          /* 软件复位位 */
/** @} */

/** @name UCR3 控制寄存器 3 位域
 * @{
 */
#define UCR3_DTREN           (1 << 13)         /* DTR 中断使能 */
#define UCR3_PARERREN        (1 << 12)         /* 奇偶校验错误中断使能 */
#define UCR3_FRAERREN        (1 << 11)         /* 帧错误中断使能 */
#define UCR3_DSR             (1 << 10)         /* 数据设备就绪（DSR） */
#define UCR3_DCD             (1 << 9)          /* 数据载波检测（DCD） */
#define UCR3_RI              (1 << 8)          /* 振铃指示（RI） */
#define UCR3_ADNIMP          (1 << 7)          /* 自动波特率检测非改进模式 */
#define UCR3_RXDSEN          (1 << 6)          /* 接收状态中断使能 */
#define UCR3_AIRINTEN        (1 << 5)          /* 异步红外唤醒中断使能 */
#define UCR3_AWAKEN          (1 << 4)          /* 异步唤醒中断使能 */
#define IMX21_UCR3_RXDMUXSEL (1 << 2)          /* RXD 复用输入选择 */
#define UCR3_INVT            (1 << 1)          /* 红外发送电平反相 */
#define UCR3_BPEN            (1 << 0)          /* 预置寄存器使能 */
/** @} */

/** @name UCR4 控制寄存器 4 位域
 * @{
 */
#define UCR4_CTSTL_SHF       10                /* CTS 触发电平字段左移位数 */
#define UCR4_CTSTL_MASK      0x3F              /* CTS 触发电平字段宽 6 位 */
#define UCR4_INVR            (1 << 9)          /* 红外接收电平反相 */
#define UCR4_ENIRI           (1 << 8)          /* 串行红外中断使能 */
#define UCR4_WKEN            (1 << 7)          /* 唤醒中断使能 */
#define UCR4_REF16           (1 << 6)          /* 参考频率 16 MHz（与下行宏位值重叠） */
#define UCR4_IDDMAEN         (1 << 6)          /* 空闲状态 DMA 请求使能（与上行宏位值重叠） */
#define UCR4_IRSC            (1 << 5)          /* 红外特殊情形 */
#define UCR4_TCEN            (1 << 3)          /* 发送完成中断使能 */
#define UCR4_BKEN            (1 << 2)          /* break 条件中断使能 */
#define UCR4_OREN            (1 << 1)          /* 接收溢出中断使能 */
#define UCR4_DREN            (1 << 0)          /* 接收数据就绪中断使能 */
/** @} */

/** @name UFCR FIFO 控制寄存器位域与移位
 * @{
 */
#define UFCR_RXTL_SHF        0                 /* 接收触发级别字段左移位数 */
#define UFCR_DCEDTE          (1 << 6)          /* DCE/DTE 模式选择 */
#define UFCR_RFDIV           (7 << 7)          /* 参考频率分频字段掩码 */
#define UFCR_RFDIV_REG(x)    (((x) < 7 ? 6 - (x) : 6) << 7) /* 由分频值生成 UFCR bit7..9 域 */
#define UFCR_TXTL_SHF        10                /* 发送触发级别字段左移位数 */
/** @} */

/** @name USR1 状态寄存器 1 位域
 * @{
 */
#define USR1_PARITYERR       (1 << 15)         /* 奇偶校验错误中断标志 */
#define USR1_RTSS            (1 << 14)         /* RTS 引脚状态 */
#define USR1_TRDY            (1 << 13)         /* 发送就绪中断/DMA 标志 */
#define USR1_RTSD            (1 << 12)         /* RTS 电平变化标志 */
#define USR1_ESCF            (1 << 11)         /* 转义序列中断标志 */
#define USR1_FRAMERR         (1 << 10)         /* 帧错误中断标志 */
#define USR1_RRDY            (1 << 9)          /* 接收就绪中断/DMA 标志 */
#define USR1_AGTIM           (1 << 8)          /* 老化定时器中断标志 */
#define USR1_TIMEOUT         (1 << 7)          /* 接收超时中断状态 */
#define USR1_RXDS            (1 << 6)          /* 接收器空闲中断标志 */
#define USR1_AIRINT          (1 << 5)          /* 异步红外唤醒中断标志 */
#define USR1_AWAKE           (1 << 4)          /* 异步唤醒中断标志 */
/** @} */

/** @name USR2 状态寄存器 2 位域
 * @{
 */
#define USR2_ADET            (1 << 15)         /* 自动波特率检测完成 */
#define USR2_TXFE            (1 << 14)         /* 发送 FIFO 空 */
#define USR2_DTRF            (1 << 13)         /* DTR 边沿中断标志 */
#define USR2_IDLE            (1 << 12)         /* 空闲状态 */
#define USR2_IRINT           (1 << 8)          /* 串行红外中断标志 */
#define USR2_WAKE            (1 << 7)          /* 唤醒标志 */
#define USR2_RTSF            (1 << 4)          /* RTS 边沿中断标志 */
#define USR2_TXDC            (1 << 3)          /* 发送完成 */
#define USR2_BRCD            (1 << 2)          /* break 条件 */
#define USR2_ORE             (1 << 1)          /* 溢出错误 */
#define USR2_RDR             (1 << 0)          /* 接收数据就绪 */
/** @} */

/** @name UTS UART 测试寄存器位域
 * @{
 */
#define UTS_FRCPERR          (1 << 13)         /* 强制产生奇偶校验错误 */
#define UTS_LOOP             (1 << 12)         /* 发送与接收环回 */
#define UTS_TXEMPTY          (1 << 6)          /* 发送 FIFO 空 */
#define UTS_RXEMPTY          (1 << 5)          /* 接收 FIFO 空 */
#define UTS_TXFULL           (1 << 4)          /* 发送 FIFO 满 */
#define UTS_RXFULL           (1 << 3)          /* 接收 FIFO 满 */
#define UTS_SOFTRST          (1 << 0)          /* 软件复位 */
/** @} */

/** @name 写 1 清除（ACK）掩码：USR1/USR2/UTS 中可由软件写入清除的位集合
 * @{
 */
#define USR1_WR_MASK         (USR1_PARITYERR | USR1_RTSD | USR1_ESCF | USR1_FRAMERR | USR1_AGTIM | USR1_TIMEOUT | USR1_AIRINT | USR1_AWAKE)
#define USR2_WR_MASK                                                                                                                                 \
    (USR2_ADET | USR2_DTRF | USR2_IDLE | (1 << 11) | (1 << 10) | USR2_IRINT | USR2_WAKE | (1 << 6) | USR2_RTSF | USR2_BRCD | USR2_ORE)
#define UTS_WR_MASK   (UTS_FRCPERR | UTS_LOOP | (7 << 9) | UTS_TXEMPTY | UTS_RXEMPTY | UTS_TXFULL | UTS_RXFULL | UTS_SOFTRST)
/** @} */

/** @brief 数组元素个数计算宏 */
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

/**
 * @brief i.MX 串口模拟器的设备状态
 */
struct imx_state {
    struct vmm_guest           *guest; /**< 所属客户机，中断注入的目标 */
    struct vmm_vserial         *vser; /**< 关联的虚拟串口，用于向外发送客户机写出的字符 */
    vmm_spinlock_t              lock; /**< 保护寄存器与接收 FIFO 的自旋锁 */
    const struct imx_uart_data *data; /**< 指向本型号 UART 的差异化描述（UTS 偏移等） */
    uint32_t                    txirq; /**< 发送侧中断号（设备树 interrupts 第 2 项，缺省同 rdirq） */
    uint32_t                    rdirq; /**< 接收侧中断号（设备树 interrupts 第 1 项） */
    struct fifo                *rd_fifo; /**< 接收数据 FIFO，存放等待被客户机读走的字符 */
    uint16_t                    regs[(IMX21_ONEMS - UCR1) / 4 + 1]; /**< 从 UCR1 到 IMX21_ONEMS 的寄存器影子值数组 */
    uint16_t                    uts; /**< UART 测试寄存器（UTS）影子值，含 TX/RX FIFO 满空标志 */
    uint8_t                     tx; /**< 最近一次写入 URTX0 的发送字符（供回读） */
};

/** @brief i.MX UART 型号类型（i.MX21 型适用于除 i.MX1/i.MX6Q 外的所有系列） */
/* i.MX21 type uart runs on all i.mx except i.MX1 and i.MX6q */
enum imx_uart_type {
    IMX1_UART,   /**< i.MX1 系列 UART */
    IMX21_UART,  /**< i.MX21（及多数其他 i.MX）系列 UART */
    IMX6Q_UART,  /**< i.MX6Q 系列 UART */
};

/**
 * @brief 不同 i.MX UART 型号之间的差异化描述
 */
/* device type dependent stuff */
struct imx_uart_data {
    unsigned           uts_reg; /**< 该型号的 UTS 寄存器偏移（IMX1_UTS 或 IMX21_UTS） */
    enum imx_uart_type devtype; /**< 该描述对应的型号类型 */
};

/**
 * @brief 把寄存器字节偏移换算为 regs[] 影子数组的下标
 * @details 以 UCR1 为数组起点、按 4 字节步长换算，即 (reg - UCR1) / 4。
 * @note reg 小于 UCR1（如 URXD0、URTX0）时结果会发生无符号回绕，调用方需自行先判断。
 * @param reg 寄存器字节偏移（in）
 * @return 对应的 regs[] 数组下标（未做边界校验）
 */
static inline uint32_t _reg_offset_get(uint32_t reg)
{
    return (reg - UCR1) / 4;
}

/**
 * @brief 读取 regs[] 影子数组中某个 16 位寄存器的值
 * @param s 设备状态指针（in：读取其 regs 数组）
 * @param reg 寄存器字节偏移（in，先换算成数组下标）
 * @return 该寄存器的 16 位影子值；下标越界时通过 BUG_ON 触发断言
 */
static uint16_t _reg_read(const struct imx_state *s, uint32_t reg)
{
    const uint32_t offset = _reg_offset_get(reg);

    BUG_ON(offset >= ARRAY_SIZE(s->regs));
    return s->regs[offset];
}

/**
 * @brief 向 regs[] 影子数组中某个 16 位寄存器写入值
 * @param s 设备状态指针（out：更新其 regs 数组）
 * @param reg 寄存器字节偏移（in，先换算成数组下标）
 * @param val 要写入的 16 位值（in）
 */
static void _reg_write(struct imx_state *s, uint32_t reg, uint16_t val)
{
    const uint32_t offset = _reg_offset_get(reg);

    BUG_ON(offset >= ARRAY_SIZE(s->regs));
    s->regs[offset] = val;
}

/**
 * @brief 判断“发送 FIFO 空”中断是否已使能
 * @details 仅检查 UCR1 的 UCR1_TXMPTYEN 位；真正的硬件语义还应叠加 USR2_TXFE 条件，
 * 但本模型不模拟硬件队列，故省略该判断（见函数内 NOTE）。
 * @param s 设备状态指针（in：读取 UCR1 影子值）
 * @return 发送 FIFO 空中断使能时为真，否则为假
 */
static bool _txfe_irq_enabled(const struct imx_state *s)
{
    /* NOTE: we should also check for USR2_TXFE to be 1.
     * If we want to emulate the hardware queues (which are not
     * handled at the moment), we should add the following test:
     *  _reg_read(s, USR2) & USR2_TXFE
     */
    return (_reg_read(s, UCR1) & UCR1_TXMPTYEN);
}

/**
 * @brief 对某个寄存器影子值按位或置位掩码
 * @param s 设备状态指针（in/out：更新其 regs 数组）
 * @param reg 寄存器字节偏移（in，先换算成数组下标）
 * @param mask 要置位的比特掩码（in）
 */
static void _reg_set_mask(struct imx_state *s, uint32_t reg, uint16_t mask)
{
    const uint32_t offset = _reg_offset_get(reg);

    BUG_ON(offset >= ARRAY_SIZE(s->regs));
    s->regs[offset] |= mask;
}

/**
 * @brief 对某个寄存器影子值按位清除掩码
 * @param s 设备状态指针（in/out：更新其 regs 数组）
 * @param reg 寄存器字节偏移（in，先换算成数组下标）
 * @param mask 要清除的比特掩码（in）
 */
static void _reg_clear_mask(struct imx_state *s, uint32_t reg, uint16_t mask)
{
    const uint32_t offset = _reg_offset_get(reg);

    BUG_ON(offset >= ARRAY_SIZE(s->regs));
    s->regs[offset] &= ~mask;
}

/**
 * @brief 写 1 清除（ACK）：清除寄存器中掩码命中的、当前已置位的标志
 * @details 先取 tmp = 影子值 & mask，再把影子值中 tmp 这些位清零，即只清除被写 1 的位。
 * @param s 设备状态指针（in/out：更新其 regs 数组）
 * @param reg 寄存器字节偏移（in，先换算成数组下标）
 * @param mask 本次请求清除的比特掩码（in）
 */
static void _reg_ack(struct imx_state *s, uint32_t reg, uint16_t mask)
{
    uint16_t       tmp    = 0;
    const uint32_t offset = _reg_offset_get(reg);

    BUG_ON(offset >= ARRAY_SIZE(s->regs));
    tmp = s->regs[offset] & mask;
    s->regs[offset] &= ~tmp;
}

/**
 * @brief 设置（驱动）接收侧中断的输出电平
 * @param s 设备状态指针（in：使用其 guest 与 rdirq 注入中断）
 * @param level 中断电平（in，非 0 置起、0 拉低）
 */
static void imx_set_rdirq(struct imx_state *s, int level)
{
    vmm_device_emulate_emulate_irq(s->guest, s->rdirq, level);
}

/**
 * @brief 处理对 URXD0 接收寄存器的读取：从接收 FIFO 弹出至多 nb 个字符
 * @details 若 UART/接收器未使能则把 *dst 置 0 并返回 0；否则按 nb 与 FIFO 现有数据量取
 * 较小值逐个出队，每弹出一个字符就左移 8 位拼接到 *dst。读完若 FIFO 已空则清除 USR2_RDR
 * 并置 UTS 的 RXEMPTY 相关位；剩余量低于 UFCR 接收触发级别（低 6 位）时清除 USR1_RRDY；
 * 最后清除 UTS_RXFULL。
 * @note UART 使能判断使用了 `| UCR1_UARTEN`（按位或），该表达式恒为非 0，因此守卫实际永不
 *       成立，疑似应为 `& UCR1_UARTEN`；此处按现状描述，不修改代码。
 * @param s 设备状态指针（in/out：出队 rd_fifo，更新 USR1/USR2/uts 标志）
 * @param dst 输出参数，保存拼接出的接收数据（in/out：先以调用方的既有值左移再填入字符）
 * @param nb 本次期望读取的字符个数（in，会被下调到 FIFO 实际可用量）
 * @return 需要触发接收就绪中断时返回 1；否则返回 0
 */
static int _imx_reg_urxd0(struct imx_state *s, uint32_t *dst, int nb)
{
    int      i          = 0;
    uint32_t read_count = 0x0;
    uint8_t  val;

    if (!(_reg_read(s, UCR1) | UCR1_UARTEN) || !(_reg_read(s, UCR2) & UCR2_RXEN)) {
        *dst = 0;
        return 0;
    }

    read_count = fifo_avail(s->rd_fifo);

    if (nb > read_count) {
        nb = read_count;
    }

    for (i = 0; i < nb; ++i) {
        fifo_dequeue(s->rd_fifo, &val);
        *dst = *dst << 8 | val;
    }

    read_count -= nb;

    if (read_count == 0) {
        _reg_clear_mask(s, USR2, USR2_RDR);
        s->uts &= ~UTS_RXEMPTY;
    }

    if (read_count < (_reg_read(s, UFCR) & 0x3f)) {
        _reg_clear_mask(s, USR1, USR1_RRDY);
    }

    s->uts &= ~UTS_RXFULL;

    /* Receiver ready fifo or DMA interrupt set and enabled */
    if ((_reg_read(s, USR1) & USR1_RRDY) && (_reg_read(s, UCR1) & (UCR1_RRDYEN | UCR1_RDMAEN))) {
        return 1;
    }

    return 0;
}

/**
 * @brief 寄存器统一读入口：按偏移分派到 URXD0、URTX0、影子数组或 UTS
 * @details 加锁后分派：读 URXD0 走 _imx_reg_urxd0 并在解锁后按其返回值驱动接收中断；读
 * URTX0 返回最近发送字符 s->tx；落在影子数组范围内的偏移返回 regs[]；等于本型号 uts_reg
 * 偏移时返回 s->uts；其余偏移打印“unmanaged read”且不写 *dst。
 * @param s 设备状态指针（in/out：读取寄存器，读 URXD0 时更新 FIFO/状态标志）
 * @param offset 寄存器字节偏移（in）
 * @param dst 输出参数，保存读回的 32 位值（out；未识别偏移时不写入）
 * @param nb 本次读取的字节数（in，仅在 URXD0 路径用于决定出队字符数）
 * @return 恒为 VMM_OK
 */
static int imx_reg_read(struct imx_state *s, uint32_t offset, uint32_t *dst, int nb)
{
    int            rc      = VMM_OK;
    const uint32_t reg     = _reg_offset_get(offset);
    int            level   = 0;
    bool           set_irq = FALSE;

    vmm_spin_lock(&s->lock);

    if (URXD0 == offset) {
        level   = _imx_reg_urxd0(s, dst, nb);
        set_irq = TRUE;
    } else if (URTX0 == offset) {
        *dst = s->tx;
    } else if (reg < ARRAY_SIZE(s->regs)) {
        *dst = s->regs[reg];
    } else if (s->data->uts_reg == offset) {
        *dst = s->uts;
    } else {
        vmm_printf("i.MX UART unmanaged read at 0x%x\n", offset);
    }

    vmm_spin_unlock(&s->lock);

    if (set_irq) {
        imx_set_rdirq(s, level);
    }

    return rc;
}

/**
 * @brief 设置（驱动）发送侧中断的输出电平
 * @param s 设备状态指针（in：使用其 guest 与 txirq 注入中断）
 * @param level 中断电平（in，非 0 置起、0 拉低）
 */
static void imx_set_txirq(struct imx_state *s, int level)
{
    vmm_device_emulate_emulate_irq(s->guest, s->txirq, level);
}

/**
 * @brief 寄存器统一写入口：按偏移分派到 URTX0、状态寄存器 ACK、影子数组或 UTS
 * @details val = src & ~src_mask，即只保留本次访问真正写入的字节。分派：写 URXD0 忽略；
 * 写 URTX0 记录发送字符并置 recv_char；写 USR1/USR2 依据对应 WR_MASK 做写 1 清除并标记
 * ack；否则落在影子数组范围内的偏移写入 regs[]（写 UCR2 时清除 SRST 位），等于 uts_reg 时
 * 更新 uts，其余打印未受管日志。解锁后：若 recv_char，则按 src_mask 判定写入字节数
 * （0xFFFFFF00→1、0xFFFF0000→2、其余→4）并经 vmm_vserial_receive 送出；最后按
 * USR1_TRDY+UCR1_TRDYEN / 发送 FIFO 空中断 / UCR1_RTSDEN 依次决定是否拉高或拉低发送中断。
 * @note 使能判断同样使用了 `| UCR1_UARTEN`、`| UCR2_TXEN`（按位或），表达式恒为非 0，
 *       因此 VMM_ERR_NOTAVAIL 分支实际不可达，疑似应为 `&`；此处按现状描述，不修改代码。
 * @param s 设备状态指针（in/out：更新 tx、regs/uts、FIFO 及中断标志）
 * @param offset 寄存器字节偏移（in）
 * @param src_mask 未写入字节对应的掩码（in，高字节屏蔽，用于还原写入宽度与部分更新）
 * @param src 写入的原始数据（in，按 src_mask 取反截取出有效部分）
 * @return 成功返回 VMM_OK；UART/发送器未使能时返回 VMM_ERR_NOTAVAIL（受上述宏写法影响，
 *         实际当前几乎不会返回该错误）
 */
static int imx_reg_write(struct imx_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    const uint32_t reg       = _reg_offset_get(offset);
    uint16_t       ack       = 0;
    uint16_t       usr1      = 0;
    uint16_t       usr2      = 0;
    bool           recv_char = FALSE;
    uint16_t       val       = (uint16_t)(src & ~src_mask);

    vmm_spin_lock(&s->lock);

    usr1 = _reg_read(s, USR1);
    usr2 = _reg_read(s, USR2);

    if (URXD0 == offset) {
        /* Do nothing */
    } else if (URTX0 == offset) {
        s->tx     = (uint8_t)src;
        recv_char = TRUE;
    } else if (USR1 == offset) {
        _reg_ack(s, USR1, val & USR1_WR_MASK);
        ack = 1;
    } else if (USR2 == offset) {
        _reg_ack(s, USR2, val & USR2_WR_MASK);
        ack = 1;
    } else {
        if (reg < ARRAY_SIZE(s->regs)) {
            s->regs[reg] = val;

            if (UCR2 == offset) {
                _reg_clear_mask(s, UCR2, UCR2_SRST);
            }
        } else if (s->data->uts_reg == offset) {
            s->uts = (s->uts & src_mask) | (val & UTS_WR_MASK);
        } else {
            vmm_printf("i.MX UART unmanaged read at 0x%x\n", offset);
        }
    }

    if (ack && ((usr1 != _reg_read(s, USR1)) || (usr2 != _reg_read(s, USR2)))) {
        imx_set_txirq(s, 0);
    }

    vmm_spin_unlock(&s->lock);

    if (!(_reg_read(s, UCR1) | UCR1_UARTEN) || !(_reg_read(s, UCR2) | UCR2_TXEN)) {
        return VMM_ERR_NOTAVAIL;
    }

    if (recv_char) {
        uint8_t *val = (uint8_t *)&src;
        uint32_t len = 0;

        if (0xFFFFFF00 == src_mask) {
            len = 1;
        } else if (0xFFFF0000 == src_mask) {
            len = 2;
        } else {
            len = 4;
        }

        /*
         * TODO: Create a thread for transfering characters which would
         * disable correctly set USR1_TRDY, USR2_TXDC, USR2_TXDC, and
         * UTS_TX[FULL|EMPTY].
         */
        vmm_vserial_receive(s->vser, val, len);
    }

    /* Is TX ready interrupt enabled? */
    if ((_reg_read(s, USR1) & USR1_TRDY) && (_reg_read(s, UCR1) & UCR1_TRDYEN)) {
        /*
         * As we do not manage the vserial overflow, we are always have
         * the TX ready interrupt.
         */
        imx_set_txirq(s, 1);
    } else if (_txfe_irq_enabled(s)) {
        imx_set_txirq(s, 1);
    } else if (_reg_read(s, UCR1) & UCR1_RTSDEN) {
        imx_set_txirq(s, 0);
    }

    return VMM_OK;
}

/**
 * @brief 虚拟串口回调：判断是否还能向客户机送入字符（接收 FIFO 未满）
 * @param vser 关联的虚拟串口（in：通过 private 取出设备状态）
 * @return 接收 FIFO 尚有空间时返回真，已满时返回假
 */
static bool imx_vserial_can_send(struct vmm_vserial *vser)
{
    struct imx_state *s = vmm_vserial_private(vser);
    return !fifo_isfull(s->rd_fifo);
}

/**
 * @brief 虚拟串口回调：把主机侧送来的一个字符压入客户机接收 FIFO 并按需触发接收中断
 * @details 先检查 UART 与接收器使能（此处为正确的按位与），未使能或接收 FIFO 已满时返回
 * VMM_ERR_NOTAVAIL；否则出队前把字符入队 rd_fifo、清除 UTS_RXEMPTY、满 IMX_FIFO_SIZE 时置
 * UTS_RXFULL、置起 USR2_RDR；当 FIFO 现有量达到 UFCR 接收触发级别时置 USR1_RRDY，并在
 * UCR1_RRDYEN 使能时拉高接收中断。
 * @param vser 关联的虚拟串口（in：通过 private 取出设备状态）
 * @param data 要送入客户机接收 FIFO 的字符（in）
 * @return 成功入队返回 VMM_OK；UART/接收器未使能或 FIFO 已满返回 VMM_ERR_NOTAVAIL
 */
static int imx_vserial_send(struct vmm_vserial *vser, uint8_t data)
{
    bool              set_irq = FALSE;
    uint32_t          rd_count;
    struct imx_state *s = vmm_vserial_private(vser);

    if (!(_reg_read(s, UCR1) & UCR1_UARTEN) || !(_reg_read(s, UCR2) & UCR2_RXEN)) {
        return VMM_ERR_NOTAVAIL;
    }

    vmm_spin_lock(&s->lock);

    if (fifo_isfull(s->rd_fifo)) {
        vmm_spin_unlock(&s->lock);
        return VMM_ERR_NOTAVAIL;
    }

    fifo_enqueue(s->rd_fifo, &data, TRUE);
    rd_count = fifo_avail(s->rd_fifo);

    s->uts &= ~UTS_RXEMPTY;

    if (IMX_FIFO_SIZE == rd_count) {
        s->uts |= UTS_RXFULL;
    }

    _reg_set_mask(s, USR2, USR2_RDR);

    if (rd_count >= (_reg_read(s, UFCR) & 0x003f)) {
        _reg_set_mask(s, USR1, USR1_RRDY);

        if (_reg_read(s, UCR1) & UCR1_RRDYEN) {
            set_irq = TRUE;
        }
    }

    vmm_spin_unlock(&s->lock);

    if (set_irq) {
        imx_set_rdirq(s, 1);
    }

    return VMM_OK;
}

/**
 * @brief 模拟设备 8 位读入口：按 1 字节读寄存器并截取低 8 位
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in，透传给 imx_reg_read）
 * @param dst 输出参数，保存寄存器值的低 8 位（out，仅在 imx_reg_read 成功时写入）
 * @return 透传 imx_reg_read 的结果，当前恒为 VMM_OK
 */
static int imx_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = imx_reg_read(edev->private, offset, &regval, 1);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 模拟设备 16 位读入口：按 2 字节读寄存器并截取低 16 位
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in，透传给 imx_reg_read）
 * @param dst 输出参数，保存寄存器值的低 16 位（out，仅在 imx_reg_read 成功时写入）
 * @return 透传 imx_reg_read 的结果，当前恒为 VMM_OK
 */
static int imx_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = imx_reg_read(edev->private, offset, &regval, 2);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 模拟设备 32 位读入口：按 4 字节透传到 imx_reg_read
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param dst 输出参数，保存读回的 32 位值（out，未识别寄存器时不写入）
 * @return 透传 imx_reg_read 的结果，当前恒为 VMM_OK
 */
static int imx_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return imx_reg_read(edev->private, offset, dst, 4);
}

/**
 * @brief 模拟设备 8 位写入口：以 0xFFFFFF00 屏蔽未写入的高 3 字节
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 8 位数据（in，零扩展后进入寄存器写路径）
 * @return 透传 imx_reg_write 的结果（VMM_OK；UART/发送器未使能时为 VMM_ERR_NOTAVAIL）
 */
static int imx_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return imx_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 模拟设备 16 位写入口：以 0xFFFF0000 屏蔽未写入的高 2 字节
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 16 位数据（in，零扩展后进入寄存器写路径）
 * @return 透传 imx_reg_write 的结果（VMM_OK 或 VMM_ERR_NOTAVAIL）
 */
static int imx_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return imx_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 模拟设备 32 位写入口：掩码为 0，全部字节均视为有效
 * @param edev 被访问的模拟设备（in：通过 private 取出设备状态）
 * @param offset 字节偏移（in）
 * @param src 写入的 32 位数据（in）
 * @return 透传 imx_reg_write 的结果（VMM_OK 或 VMM_ERR_NOTAVAIL）
 */
static int imx_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return imx_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 模拟设备复位入口：把各控制/状态寄存器写入硬件默认值
 * @details 加锁后依次写 UCR1..UBRC 及 UTS 的上电默认值并解锁。
 * @param edev 被复位的模拟设备（in：通过 private 取出设备状态）
 * @return 恒为 VMM_OK
 */
static int imx_emulator_reset(vmm_emulate_device_t *edev)
{
    struct imx_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    _reg_write(s, UCR1, 0x00002000);
    _reg_write(s, UCR2, 0x00000001);
    _reg_write(s, UCR3, 0x00000700);
    _reg_write(s, UCR4, 0x00008000);
    _reg_write(s, UFCR, 0x00000801);
    _reg_write(s, USR1, 0x00002040);
    _reg_write(s, USR2, 0x00004028);
    _reg_write(s, UESC, 0x0000002B);
    _reg_write(s, UBRC, 0x00000004);
    s->uts = 0x00000060;

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 探测并创建 i.MX 串口模拟设备实例
 * @details 流程：分配并清零设备状态；记录所属客户机、初始化自旋锁并从匹配项取出型号
 * data；从设备树 interrupts 第 0 项读取接收中断号 rdirq；再尝试读第 1 项作为发送中断号
 * txirq，读不到则回退为 rdirq 并清除错误码；分配 IMX_FIFO_SIZE 大小的接收 FIFO；以
 * “客户机名/节点名”拼出串口名（超长则报错）并创建虚拟串口，注册 can_send/send 回调；
 * 把状态挂到 edev->private 并执行一次复位。
 * @param guest 拥有该设备的客户机（in，保存到 s->guest 并参与串口命名）
 * @param edev 匹配到的模拟设备（out：成功时其 private 指向新分配的设备状态）
 * @param eid 设备树匹配项（in：其 data 提供本型号的 imx_uart_data 描述）
 * @return 成功返回 VMM_OK；状态或 FIFO 分配失败返回 VMM_ERR_FAIL；串口名超长返回
 *         VMM_ERR_OVERFLOW；读取接收中断号失败返回其错误码；创建虚拟串口失败返回其错误码
 */
static int imx_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int               rc = VMM_OK;
    char              name[64];
    struct imx_state *s;

    s = vmm_zalloc(sizeof(struct imx_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto imx_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);
    s->data = eid->data;

    rc      = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->rdirq, 0);

    if (rc) {
        goto imx_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->txirq, 1);

    if (rc) {
        rc       = VMM_OK;
        s->txirq = s->rdirq;
    }

    s->rd_fifo = fifo_alloc(1, IMX_FIFO_SIZE);

    if (!s->rd_fifo) {
        rc = VMM_ERR_FAIL;
        goto imx_emulator_probe_freestate_fail;
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto imx_emulator_probe_freerbuf_fail;
    }

    s->vser = vmm_vserial_create(name, &imx_vserial_can_send, &imx_vserial_send, IMX_FIFO_SIZE, s);

    if (!(s->vser)) {
        goto imx_emulator_probe_freerbuf_fail;
    }

    edev->private = s;
    imx_emulator_reset(edev);

    goto imx_emulator_probe_done;

imx_emulator_probe_freerbuf_fail:
    fifo_free(s->rd_fifo);
imx_emulator_probe_freestate_fail:
    vmm_free(s);
imx_emulator_probe_done:
    return rc;
}

/**
 * @brief 移除 i.MX 串口模拟设备并释放其资源
 * @details 当设备状态存在时销毁虚拟串口、释放接收 FIFO、回收状态内存并把 edev->private 置空。
 * @param edev 待移除的模拟设备（in/out：其 private 被释放并置为 NULL）
 * @return 恒为 VMM_OK
 */
static int imx_emulator_remove(vmm_emulate_device_t *edev)
{
    struct imx_state *s = edev->private;

    if (s) {
        vmm_vserial_destroy(s->vser);
        fifo_free(s->rd_fifo);
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @name 型号差异化数据表、设备匹配表与模拟器对象定义
 * @{
 */
static struct imx_uart_data imx_uart_devdata[] = {
    [IMX1_UART] =
        {
                     .uts_reg = IMX1_UTS,          /**< i.MX1 的 UTS 偏移 */
                     .devtype = IMX1_UART,         /**< 型号：i.MX1 */
                     },
    [IMX21_UART] =
        {
                     .uts_reg = IMX21_UTS,         /**< i.MX21 的 UTS 偏移 */
                     .devtype = IMX21_UART,        /**< 型号：i.MX21 */
                     },
    [IMX6Q_UART] =
        {
                     .uts_reg = IMX21_UTS,         /**< i.MX6Q 复用 i.MX21 的 UTS 偏移 */
                     .devtype = IMX6Q_UART,        /**< 型号：i.MX6Q */
                     },
};

static struct vmm_device_tree_nodeid imx_emuid_table[] = {
    {.type = "serial", .compatible = "fsl,imx1-uart", .data = &imx_uart_devdata[IMX1_UART]},
    {
     .type       = "serial",                          /**< 设备类型：串口 */
     .compatible = "fsl,imx21-uart",                  /**< 设备树 compatible 匹配串 */
     .data       = &imx_uart_devdata[IMX21_UART],     /**< 关联型号差异化数据 */
     },
    {
     .type       = "serial",                          /**< 设备类型：串口 */
     .compatible = "fsl,imx6q-uart",                  /**< 设备树 compatible 匹配串 */
     .data       = &imx_uart_devdata[IMX6Q_UART],     /**< 关联型号差异化数据 */
     },
    {/* end of list */},
};

static vmm_emulator_t imx_emulator = {
    .name        = "imx",                            /**< 模拟器名称 */
    .match_table = imx_emuid_table,                  /**< 设备树匹配表 */
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN, /**< 客户机侧按小端访问 */
    .probe       = imx_emulator_probe,               /**< 探测并创建实例 */
    .read8       = imx_emulator_read8,               /**< 8 位 MMIO 读 */
    .write8      = imx_emulator_write8,              /**< 8 位 MMIO 写 */
    .read16      = imx_emulator_read16,              /**< 16 位 MMIO 读 */
    .write16     = imx_emulator_write16,             /**< 16 位 MMIO 写 */
    .read32      = imx_emulator_read32,              /**< 32 位 MMIO 读 */
    .write32     = imx_emulator_write32,             /**< 32 位 MMIO 写 */
    .reset       = imx_emulator_reset,               /**< 设备复位 */
    .remove      = imx_emulator_remove,              /**< 设备移除 */
};
/** @} */

/**
 * @brief 模块初始化：向设备模拟框架注册 i.MX 串口模拟器
 * @return 透传 vmm_device_emulate_register_emulator 的结果，成功为 VMM_OK
 */
static int __init imx_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&imx_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit imx_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&imx_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
