/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file ns16550.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief NS16550 类 16550A UART 串口模拟器
 * @details 以软件方式模拟 16550A UART 的寄存器组、收发 FIFO 与中断行为，
 *          并通过虚拟串口（vserial）后端对接宿主控制台。
 *
 * This source has been largely adapted from KVMTOOL hw/serial.c
 *
 * The original source is licensed under GPLv2.
 */

#include <libs/fifo.h>
#include <libs/stringlib.h>
#include <vio/vmm_vserial.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC            "NS16550 Class UART Emulator"
#define MODULE_AUTHOR          "Himanshu Chauhan"
#define MODULE_LICENSE         "GPL"
#define MODULE_IPRIORITY       (VMM_VSERIAL_IPRIORITY + 1)
#define MODULE_INIT            ns16550_emulator_init
#define MODULE_EXIT            ns16550_emulator_exit

/**
 * @note 本模型伪装为 U6_16550A 芯片。FIFO 长度必须为 64，
 *       因为内核自动探测串口类型时期望得到该数值。
 */
#define FIFO_LEN               64 /**< 接收/发送 FIFO 深度 */
#define FIFO_MASK              (FIFO_LEN - 1) /**< FIFO 环形下标回绕掩码 */

#define UART_IIR_TYPE_BITS     0xc0 /**< IIR 读出值中固定置 1 的类型位 */

/** @name DLAB=0 时的寄存器偏移与位定义
 * @{
 */
#define UART_RX                0    /**< 输入：接收缓冲寄存器 */
#define UART_TX                0    /**< 输出：发送缓冲寄存器 */

#define UART_IER               1    /**< 输出：中断使能寄存器 */
#define UART_IER_MSI           0x08 /**< 使能调制解调器状态中断 */
#define UART_IER_RLSI          0x04 /**< 使能接收线路状态中断 */
#define UART_IER_THRI          0x02 /**< 使能发送保持寄存器空中断 */
#define UART_IER_RDI           0x01 /**< 使能接收数据中断 */
/*
 * ST16650 与 TI16750 的睡眠模式位。
 * ST16650 需要 EFR[4]=1 才能生效。
 */
#define UART_IERX_SLEEP        0x10 /**< 使能睡眠模式 */

#define UART_IIR               2    /**< 输入：中断标识寄存器 */
#define UART_IIR_NO_INT        0x01 /**< 无挂起中断 */
#define UART_IIR_ID            0x0e /**< 中断标识位掩码 */
#define UART_IIR_MSI           0x00 /**< 调制解调器状态中断 */
#define UART_IIR_THRI          0x02 /**< 发送保持寄存器空中断 */
#define UART_IIR_RDI           0x04 /**< 接收数据中断 */
#define UART_IIR_RLSI          0x06 /**< 接收线路状态中断 */

#define UART_IIR_BUSY          0x07 /**< DesignWare APB 忙检测 */

#define UART_IIR_RX_TIMEOUT    0x0c /**< OMAP 接收超时中断 */
#define UART_IIR_XOFF          0x10 /**< OMAP XOFF/特殊字符中断 */
#define UART_IIR_CTS_RTS_DSR   0x20 /**< OMAP CTS/RTS/DSR 变化中断 */

#define UART_FCR               2    /**< 输出：FIFO 控制寄存器 */
#define UART_FCR_ENABLE_FIFO   0x01 /**< 使能 FIFO */
#define UART_FCR_CLEAR_RCVR    0x02 /**< 清空接收 FIFO */
#define UART_FCR_CLEAR_XMIT    0x04 /**< 清空发送 FIFO */
#define UART_FCR_DMA_SELECT    0x08 /**< 选择 DMA 方式 */
/*
 * 注意：FIFO 触发水位与芯片型号相关，下表列出各芯片在
 * 接收触发位 RX[7:6]=00 01 10 11、发送触发位 TX[5:4]=00 01 10 11
 * 编码下的实际水位（xx 表示不支持）：
 *  RX:76 = 00  01  10  11  TX:54 = 00  01  10  11
 * PC16550D:     1   4   8  14      xx  xx  xx  xx
 * TI16C550A:    1   4   8  14          xx  xx  xx  xx
 * TI16C550C:    1   4   8  14          xx  xx  xx  xx
 * ST16C550:     1   4   8  14      xx  xx  xx  xx
 * ST16C650:     8  16  24  28      16   8  24  30  PORT_16650V2
 * NS16C552:     1   4   8  14      xx  xx  xx  xx
 * ST16C654:     8  16  56  60       8  16  32  56  PORT_16654
 * TI16C750:     1  16  32  56      xx  xx  xx  xx  PORT_16750
 * TI16C752:     8  16  56  60       8  16  32  56
 * Tegra:    1   4   8  14      16   8   4   1  PORT_TEGRA
 */
#define UART_FCR_R_TRIG_00     0x00 /**< 接收触发水位编码 00 */
#define UART_FCR_R_TRIG_01     0x40 /**< 接收触发水位编码 01 */
#define UART_FCR_R_TRIG_10     0x80 /**< 接收触发水位编码 10 */
#define UART_FCR_R_TRIG_11     0xc0 /**< 接收触发水位编码 11 */
#define UART_FCR_T_TRIG_00     0x00 /**< 发送触发水位编码 00 */
#define UART_FCR_T_TRIG_01     0x10 /**< 发送触发水位编码 01 */
#define UART_FCR_T_TRIG_10     0x20 /**< 发送触发水位编码 10 */
#define UART_FCR_T_TRIG_11     0x30 /**< 发送触发水位编码 11 */

#define UART_FCR_TRIGGER_MASK  0xC0 /**< FIFO 触发水位字段掩码 */
#define UART_FCR_TRIGGER_1     0x00 /**< 触发水位设为 1 */
#define UART_FCR_TRIGGER_4     0x40 /**< 触发水位设为 4 */
#define UART_FCR_TRIGGER_8     0x80 /**< 触发水位设为 8 */
#define UART_FCR_TRIGGER_14    0xC0 /**< 触发水位设为 14 */
/* 16650 定义 */
#define UART_FCR6_R_TRIGGER_8  0x00 /**< 16650 接收触发水位 8 */
#define UART_FCR6_R_TRIGGER_16 0x40 /**< 16650 接收触发水位 16 */
#define UART_FCR6_R_TRIGGER_24 0x80 /**< 16650 接收触发水位 24 */
#define UART_FCR6_R_TRIGGER_28 0xC0 /**< 16650 接收触发水位 28 */
#define UART_FCR6_T_TRIGGER_16 0x00 /**< 16650 发送触发水位 16 */
#define UART_FCR6_T_TRIGGER_8  0x10 /**< 16650 发送触发水位 8 */
#define UART_FCR6_T_TRIGGER_24 0x20 /**< 16650 发送触发水位 24 */
#define UART_FCR6_T_TRIGGER_30 0x30 /**< 16650 发送触发水位 30 */
#define UART_FCR7_64BYTE                                                                                                                             \
    0x20                            /**< 进入 64 字节 FIFO 模式
                                     *（TI16C750 及部分 Freescale UART） */

#define UART_FCR_R_TRIG_SHIFT     6 /**< 接收触发水位字段起始位 */
#define UART_FCR_R_TRIG_BITS(x)   (((x) & UART_FCR_TRIGGER_MASK) >> UART_FCR_R_TRIG_SHIFT) /**< 提取接收触发水位编码 */
#define UART_FCR_R_TRIG_MAX_STATE 4 /**< 接收触发水位编码状态数 */

#define UART_LCR                  3 /**< 输出：线路控制寄存器 */
/*
 * 注意：当字长为 5 位（UART_LCR_WLEN5）时，置位 UART_LCR_STOP
 * 表示 1.5 个停止位而不是 2 个停止位。
 */
#define UART_LCR_DLAB             0x80 /**< 分频锁存访问位 */
#define UART_LCR_SBC              0x40 /**< 置位 Break 控制 */
#define UART_LCR_SPAR             0x20 /**< 固定奇偶位 */
#define UART_LCR_EPAR             0x10 /**< 偶校验选择 */
#define UART_LCR_PARITY           0x08 /**< 使能校验 */
#define UART_LCR_STOP             0x04 /**< 停止位：0=1 位，1=2 位 */
#define UART_LCR_WLEN5            0x00 /**< 字长：5 位 */
#define UART_LCR_WLEN6            0x01 /**< 字长：6 位 */
#define UART_LCR_WLEN7            0x02 /**< 字长：7 位 */
#define UART_LCR_WLEN8            0x03 /**< 字长：8 位 */

/*
 * 部分寄存器的访问取决于当前寄存器访问/配置模式。
 */
#define UART_LCR_CONF_MODE_A      UART_LCR_DLAB /**< 配置模式 A（DLAB=1） */
#define UART_LCR_CONF_MODE_B      0xBF          /**< 配置模式 B（LCR=0xBF） */

#define UART_MCR                  4             /**< 输出：调制解调器控制寄存器 */
#define UART_MCR_CLKSEL           0x80          /**< 时钟 4 分频（TI16C752，EFR[4]=1） */
#define UART_MCR_TCRTLR           0x40          /**< 访问 TCR/TLR（TI16C752，EFR[4]=1） */
#define UART_MCR_XONANY           0x20          /**< 使能 Xon Any（TI16C752，EFR[4]=1） */
#define UART_MCR_AFE              0x20          /**< 使能自动 RTS/CTS（TI16C550C/TI16C750） */
#define UART_MCR_LOOP             0x10          /**< 使能环回测试模式 */
#define UART_MCR_OUT2             0x08          /**< OUT2 反相输出 */
#define UART_MCR_OUT1             0x04          /**< OUT1 反相输出 */
#define UART_MCR_RTS              0x02          /**< RTS 反相输出 */
#define UART_MCR_DTR              0x01          /**< DTR 反相输出 */

#define UART_LSR                  5             /**< 输入：线路状态寄存器 */
#define UART_LSR_FIFOE            0x80          /**< FIFO 错误 */
#define UART_LSR_TEMT             0x40          /**< 发送器完全空闲 */
#define UART_LSR_THRE             0x20          /**< 发送保持寄存器空 */
#define UART_LSR_BI               0x10          /**< Break 中断指示 */
#define UART_LSR_FE               0x08          /**< 帧错误指示 */
#define UART_LSR_PE               0x04          /**< 校验错误指示 */
#define UART_LSR_OE               0x02          /**< 溢出错误指示 */
#define UART_LSR_DR               0x01          /**< 接收数据就绪 */
#define UART_LSR_BRK_ERROR_BITS   0x1E          /**< BI、FE、PE、OE 错误位集合 */

#define UART_MSR                  6             /**< 输入：调制解调器状态寄存器 */
#define UART_MSR_DCD              0x80          /**< 数据载波检测 */
#define UART_MSR_RI               0x40          /**< 振铃指示 */
#define UART_MSR_DSR              0x20          /**< 数据设备就绪 */
#define UART_MSR_CTS              0x10          /**< 允许发送 */
#define UART_MSR_DDCD             0x08          /**< DCD 变化 */
#define UART_MSR_TERI             0x04          /**< 振铃下降沿 */
#define UART_MSR_DDSR             0x02          /**< DSR 变化 */
#define UART_MSR_DCTS             0x01          /**< CTS 变化 */
#define UART_MSR_ANY_DELTA        0x0F          /**< 任一状态变化位集合 */

#define UART_SCR                  7             /**< 输入/输出：暂存寄存器 */
/** @} */

/** @name DLAB=1 时的寄存器偏移（波特率分频锁存）
 * @{
 */
#define UART_DLL                  0      /**< 输出：分频锁存低字节 */
#define UART_DLM                  1      /**< 输出：分频锁存高字节 */
#define UART_DIV_MAX              0xFFFF /**< 分频值上限 */
/** @} */

/** @name LCR=0xBF（或 16C660 的 DLAB=1）扩展特性寄存器
 * @{
 */
#define UART_EFR                  2    /**< 输入/输出：扩展特性寄存器 */
#define UART_XR_EFR               9    /**< 输入/输出：扩展特性寄存器（XR17D15x） */
#define UART_EFR_CTS              0x80 /**< CTS 流控 */
#define UART_EFR_RTS              0x40 /**< RTS 流控 */
#define UART_EFR_SCD              0x20 /**< 特殊字符检测 */
#define UART_EFR_ECB              0x10 /**< 增强控制位 */
/*
 * 低 4 位控制软件流控。
 */
/** @} */

/** @name LCR=0xBF 下的软件流控字符寄存器（TI16C752/ST16650/ST16650A/ST16654）
 * @{
 */
#define UART_XON1                 4 /**< 输入/输出：Xon 字符 1 */
#define UART_XON2                 5 /**< 输入/输出：Xon 字符 2 */
#define UART_XOFF1                6 /**< 输入/输出：Xoff 字符 1 */
#define UART_XOFF2                7 /**< 输入/输出：Xoff 字符 2 */
/** @} */

/** @name TI16C752 触发控制寄存器（EFR[4]=1 且 MCR[6]=1）
 * @{
 */
#define UART_TI752_TCR            6 /**< 输入/输出：发送控制寄存器 */
#define UART_TI752_TLR            7 /**< 输入/输出：触发水位寄存器 */
/** @} */

/** @name LCR=0xBF 下 XR16C85x 可编程触发寄存器
 * @{
 */
#define UART_TRG                                                                                                                                     \
    0 /**< FCTR 第 7 位选择接收或发送：
       * 输入时为 FIFO 计数；
       * 输出时为自定义 FIFO 触发水位 */
/*
 * 可编程触发寄存器取值
 */
#define UART_TRG_1            0x01  /**< 触发水位 1 */
#define UART_TRG_4            0x04  /**< 触发水位 4 */
#define UART_TRG_8            0x08  /**< 触发水位 8 */
#define UART_TRG_16           0x10  /**< 触发水位 16 */
#define UART_TRG_32           0x20  /**< 触发水位 32 */
#define UART_TRG_64           0x40  /**< 触发水位 64 */
#define UART_TRG_96           0x60  /**< 触发水位 96 */
#define UART_TRG_120          0x78  /**< 触发水位 120 */
#define UART_TRG_128          0x80  /**< 触发水位 128 */

#define UART_FCTR             1    /**< 特性控制寄存器 */
#define UART_FCTR_RTS_NODELAY 0x00 /**< RTS 流控无延迟 */
#define UART_FCTR_RTS_4DELAY  0x01 /**< RTS 流控延迟 4 */
#define UART_FCTR_RTS_6DELAY  0x02 /**< RTS 流控延迟 6 */
#define UART_FCTR_RTS_8DELAY  0x03 /**< RTS 流控延迟 8 */
#define UART_FCTR_IRDA        0x04 /**< IrDa 数据编码选择 */
#define UART_FCTR_TX_INT      0x08 /**< 发送中断类型选择 */
#define UART_FCTR_TRGA        0x00 /**< 550 收发触发表选择 */
#define UART_FCTR_TRGB        0x10 /**< 650 收发触发表选择 */
#define UART_FCTR_TRGC        0x20 /**< 654 收发触发表选择 */
#define UART_FCTR_TRGD        0x30 /**< 850 可编程触发选择 */
#define UART_FCTR_SCR_SWAP    0x40 /**< 暂存寄存器交换 */
#define UART_FCTR_RX          0x00 /**< 可编程触发模式：接收 */
#define UART_FCTR_TX          0x80 /**< 可编程触发模式：发送 */
/** @} */

/** @name LCR=0xBF 且 FCTR[6]=1 时的扩展模式选择寄存器
 * @{
 */
#define UART_EMSR             7    /**< 扩展模式选择寄存器 */
#define UART_EMSR_FIFO_COUNT  0x01 /**< 接收/发送选择 */
#define UART_EMSR_ALT_COUNT   0x02 /**< 交替计数选择 */
/** @} */

/** @name Intel XScale 片上 UART 附加位定义
 * @{
 */
#define UART_IER_DMAE         0x80 /**< 使能 DMA 请求 */
#define UART_IER_UUE          0x40 /**< 使能 UART 单元 */
#define UART_IER_NRZE         0x20 /**< 使能 NRZ 编码 */
#define UART_IER_RTOIE        0x10 /**< 使能接收超时中断 */
/** @} */

#define UART_IIR_TOD          0x08 /**< 检测到字符超时指示 */

/** @name PXA 接收 FIFO 阈值编码
 * @{
 */
#define UART_FCR_PXAR1        0x00 /**< 接收 FIFO 阈值 = 1 */
#define UART_FCR_PXAR8        0x40 /**< 接收 FIFO 阈值 = 8 */
#define UART_FCR_PXAR16       0x80 /**< 接收 FIFO 阈值 = 16 */
#define UART_FCR_PXAR32       0xc0 /**< 接收 FIFO 阈值 = 32 */
/** @} */

/**
 * @brief NS16550 UART 模拟器内部状态
 */
struct ns16550_state {
    struct vmm_guest   *guest;      /**< 所属客户机 */
    struct vmm_vserial *vser;       /**< 关联的虚拟串口实例 */
    vmm_spinlock_t      lock;       /**< 保护寄存器与 FIFO 状态的自旋锁 */

    uint32_t irq;                   /**< 注入客户机的中断号 */
    uint32_t reg_shift;             /**< 寄存器地址移位量 */
    uint32_t reg_io_width;          /**< 寄存器访问总线宽度（字节数） */

    uint8_t dll;                    /**< 分频锁存低字节影子值 */
    uint8_t dlm;                    /**< 分频锁存高字节影子值 */
    uint8_t iir;                    /**< 中断标识寄存器影子值 */
    uint8_t ier;                    /**< 中断使能寄存器影子值 */
    uint8_t fcr;                    /**< FIFO 控制寄存器影子值 */
    uint8_t lcr;                    /**< 线路控制寄存器影子值 */
    uint8_t mcr;                    /**< 调制解调器控制寄存器影子值 */
    uint8_t lsr;                    /**< 线路状态寄存器影子值 */
    uint8_t msr;                    /**< 调制解调器状态寄存器影子值 */
    uint8_t scr;                    /**< 暂存寄存器影子值 */
    uint8_t irq_state;              /**< 中断线当前状态（0 表示未拉高） */

    struct fifo *recv_fifo;         /**< 接收数据 FIFO */
    struct fifo *xmit_fifo;         /**< 发送数据 FIFO */
};

/**
 * @brief 拉高 UART 的客户机中断线
 * @param s UART 模拟器状态指针
 */
static void __ns16550_irq_raise(struct ns16550_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, 1);
}

/**
 * @brief 拉低 UART 的客户机中断线
 * @param s UART 模拟器状态指针
 */
static void __ns16550_irq_lower(struct ns16550_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, 0);
}

/**
 * @brief 排空发送 FIFO，将全部待发字节递交给虚拟串口
 * @param s UART 模拟器状态指针
 * @details 排空过程中置位 LSR 的 TEMT/THRE（发送器空闲）标志；
 *          实际数据经由 vmm_vserial_receive() 送入后端。
 */
static void __ns16550_flush_tx(struct ns16550_state *s)
{
    uint8_t data;

    s->lsr |= UART_LSR_TEMT | UART_LSR_THRE;

    while (!fifo_isempty(s->xmit_fifo)) {
        fifo_dequeue(s->xmit_fifo, &data);
        vmm_vserial_receive(s->vser, &data, 1);
    }
}

/**
 * @brief 重新计算中断标识并同步中断线状态
 * @param s UART 模拟器状态指针（调用前必须已持有 s->lock）
 * @details 依次处理 FIFO 清空请求（注意：清空位取自 FCR 编码但本实现
 *          检查的是 LCR 影子值）、接收/发送中断条件，按需更新 IIR 影子、
 *          拉高或拉低中断线；若发送中断已关闭则顺带排空发送 FIFO。
 * @note 本函数须与寄存器读写在同一把锁内调用。
 */
static void __ns16550_update_irq(struct ns16550_state *s)
{
    uint8_t iir = 0;

    /* Handle clear rx */
    if (s->lcr & UART_FCR_CLEAR_RCVR) {
        s->lcr &= ~UART_FCR_CLEAR_RCVR;
        fifo_clear(s->recv_fifo);
        s->lsr &= ~UART_LSR_DR;
    }

    /* Handle clear tx */
    if (s->lcr & UART_FCR_CLEAR_XMIT) {
        s->lcr &= ~UART_FCR_CLEAR_XMIT;
        fifo_clear(s->xmit_fifo);
        s->lsr |= UART_LSR_TEMT | UART_LSR_THRE;
    }

    /* Data ready and rcv interrupt enabled ? */
    if ((s->ier & UART_IER_RDI) && (s->lsr & UART_LSR_DR)) {
        iir |= UART_IIR_RDI;
    }

    /* Transmitter empty and interrupt enabled ? */
    if ((s->ier & UART_IER_THRI) && (s->lsr & UART_LSR_TEMT)) {
        iir |= UART_IIR_THRI;
    }

    /* Now update the irq line, if necessary */
    if (!iir) {
        s->iir = UART_IIR_NO_INT;

        if (s->irq_state) {
            __ns16550_irq_lower(s);
        }
    } else {
        s->iir = iir;

        if (!s->irq_state) {
            __ns16550_irq_raise(s);
        }
    }

    s->irq_state = iir;

    /*
     * If the kernel disabled the tx interrupt, we know that there
     * is nothing more to transmit, so we can reset our tx logic
     * here.
     */
    if (!(s->ier & UART_IER_THRI)) {
        __ns16550_flush_tx(s);
    }
}

/**
 * @brief 处理客户机对 UART 寄存器的写访问
 * @param s        UART 模拟器状态指针
 * @param addr     客户机访问的寄存器字节偏移（按 reg_shift 移位后取低 3 位）
 * @param src_mask 写入源数据掩码（当前实现未使用）
 * @param val      客户机写入的寄存器值
 * @param io_width 本次访问的总线宽度（字节数），须与 reg_io_width 一致
 * @return 访问成功返回 VMM_OK，宽度不匹配或偏移非法返回 VMM_ERR_INVALID
 * @details 依据 DLAB 与环回位区分发送缓冲/分频锁存等复用偏移的语义，
 *          写 IER/FCR/LCR/MCR 后会重新计算中断状态。
 */
static int ns16550_reg_write(struct ns16550_state *s, uint32_t addr, uint32_t src_mask, uint32_t val, uint32_t io_width)
{
    uint8_t data8;
    int     ret        = VMM_OK;
    bool    update_irq = FALSE;

    if (s->reg_io_width != io_width) {
        return VMM_ERR_INVALID;
    }

    addr >>= s->reg_shift;
    addr &= 7;

    vmm_spin_lock(&s->lock);

    switch (addr) {
        case UART_TX:
            update_irq = TRUE;

            if (s->lcr & UART_LCR_DLAB) {
                s->dll = val;
                break;
            }

            /* Loopback mode */
            if (s->mcr & UART_MCR_LOOP) {
                if (!fifo_isfull(s->recv_fifo)) {
                    data8 = val;
                    fifo_enqueue(s->recv_fifo, &data8, FALSE);
                    s->lsr |= UART_LSR_DR;
                }

                break;
            }

            if (!fifo_isfull(s->xmit_fifo)) {
                data8 = val;
                fifo_enqueue(s->xmit_fifo, &data8, FALSE);
                s->lsr &= ~UART_LSR_TEMT;

                if (fifo_avail(s->xmit_fifo) == FIFO_LEN / 2) {
                    s->lsr &= ~UART_LSR_THRE;
                }

                __ns16550_flush_tx(s);
            } else {
                /* Should never happpen */
                s->lsr &= ~(UART_LSR_TEMT | UART_LSR_THRE);
            }

            break;

        case UART_IER:
            if (!(s->lcr & UART_LCR_DLAB)) {
                s->ier = val & 0x0f;
            } else {
                s->dlm = val;
            }

            update_irq = TRUE;
            break;

        case UART_FCR:
            s->fcr     = val;
            update_irq = TRUE;
            break;

        case UART_LCR:
            s->lcr     = val;
            update_irq = TRUE;
            break;

        case UART_MCR:
            s->mcr     = val;
            update_irq = TRUE;
            break;

        case UART_LSR:
            /* Factory test */
            break;

        case UART_MSR:
            /* Not used */
            break;

        case UART_SCR:
            s->scr = val;
            break;

        default:
            ret = VMM_ERR_INVALID;
            break;
    }

    if (update_irq) {
        __ns16550_update_irq(s);
    }

    vmm_spin_unlock(&s->lock);

    return ret;
}

/**
 * @brief 从接收 FIFO 取出一个字节作为接收缓冲读值
 * @param s   UART 模拟器状态指针（调用前必须已持有 s->lock）
 * @param dst 输出参数：写入读出的字节；FIFO 为空或处于 Break 状态时写入 0
 * @details FIFO 取空后清除 LSR 的 DR（数据就绪）位；若 Break 指示位
 *          置位则仅消耗 Break 状态而不返回数据。
 */
static void __ns16550_recv(struct ns16550_state *s, uint32_t *dst)
{
    uint8_t data8 = 0;

    *dst          = 0;

    if (fifo_isempty(s->recv_fifo)) {
        s->lsr &= ~UART_LSR_DR;
        return;
    }

    /* Break issued ? */
    if (s->lsr & UART_LSR_BI) {
        s->lsr &= ~UART_LSR_BI;
        return;
    }

    fifo_dequeue(s->recv_fifo, &data8);
    *dst = data8;

    if (fifo_isempty(s->recv_fifo)) {
        s->lsr &= ~UART_LSR_DR;
    }
}

/**
 * @brief 处理客户机对 UART 寄存器的读访问
 * @param s        UART 模拟器状态指针
 * @param addr     客户机访问的寄存器字节偏移（按 reg_shift 移位后取低 3 位）
 * @param dst      输出参数：写入读出的寄存器值
 * @param io_width 本次访问的总线宽度（字节数），须与 reg_io_width 一致
 * @return 访问成功返回 VMM_OK，宽度不匹配或偏移非法返回 VMM_ERR_INVALID
 * @details 依据 DLAB 区分接收缓冲/分频锁存低字节、中断使能/分频锁存
 *          高字节等复用偏移的语义；IIR 读出时附加固定类型位；
 *          读接收缓冲后重新计算中断状态。
 */
static int ns16550_reg_read(struct ns16550_state *s, uint32_t addr, uint32_t *dst, uint32_t io_width)
{
    int  ret        = VMM_OK;
    bool update_irq = FALSE;

    if (s->reg_io_width != io_width) {
        return VMM_ERR_INVALID;
    }

    addr >>= s->reg_shift;
    addr &= 7;

    vmm_spin_lock(&s->lock);

    switch (addr) {
        case UART_RX:
            if (s->lcr & UART_LCR_DLAB) {
                *dst = s->dll;
            } else {
                __ns16550_recv(s, dst);
            }

            update_irq = TRUE;
            break;

        case UART_IER:
            if (s->lcr & UART_LCR_DLAB) {
                *dst = s->dlm;
            } else {
                *dst = s->ier;
            }

            break;

        case UART_IIR:
            *dst = s->iir | UART_IIR_TYPE_BITS;
            break;

        case UART_LCR:
            *dst = s->lcr;
            break;

        case UART_MCR:
            *dst = s->mcr;
            break;

        case UART_LSR:
            *dst = s->lsr;
            break;

        case UART_MSR:
            *dst = s->msr;
            break;

        case UART_SCR:
            *dst = s->scr;
            break;

        default:
            ret = VMM_ERR_INVALID;
            break;
    }

    if (update_irq) {
        __ns16550_update_irq(s);
    }

    vmm_spin_unlock(&s->lock);

    return ret;
}

/**
 * @brief 虚拟串口后端查询 UART 是否可接收发送来的数据
 * @param vser 虚拟串口实例指针
 * @return 可接收返回 TRUE；处于环回模式或接收 FIFO 已满返回 FALSE
 */
static bool ns16550_can_send(struct vmm_vserial *vser)
{
    bool                  ret;
    struct ns16550_state *s = vmm_vserial_private(vser);

    vmm_spin_lock(&s->lock);

    if (s->mcr & UART_MCR_LOOP) {
        ret = FALSE;
    } else {
        ret = fifo_isfull(s->recv_fifo) ? FALSE : TRUE;
    }

    vmm_spin_unlock(&s->lock);

    return ret;
}

/**
 * @brief 虚拟串口后端向 UART 接收 FIFO 投递一个字节
 * @param vser 虚拟串口实例指针
 * @param data 待投递的字节数据
 * @return 恒返回 VMM_OK；环回模式下数据被直接丢弃
 * @details 入队后置位 LSR 的 DR 位并重新计算中断状态。
 */
static int ns16550_send(struct vmm_vserial *vser, uint8_t data)
{
    struct ns16550_state *s = vmm_vserial_private(vser);

    vmm_spin_lock(&s->lock);

    if (s->mcr & UART_MCR_LOOP) {
        vmm_spin_unlock(&s->lock);
        return VMM_OK;
    }

    fifo_enqueue(s->recv_fifo, &data, FALSE);

    s->lsr |= UART_LSR_DR;

    __ns16550_update_irq(s);

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 复位 UART 模拟设备到初始寄存器状态
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK
 * @details 清空收发 FIFO、拉低中断线，并按 16550A 上电默认值
 *          恢复 IER/IIR/LCR/LSR/MSR/DLL/MCR/SCR 等影子寄存器。
 */
static int ns16550_emulator_reset(vmm_emulate_device_t *edev)
{
    struct ns16550_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->ier       = 0;
    s->iir       = UART_IIR_NO_INT;
    s->lcr       = 0;
    s->lsr       = UART_LSR_TEMT | UART_LSR_THRE;
    s->msr       = UART_MSR_DCD | UART_MSR_DSR | UART_MSR_CTS;
    s->dll       = 0x0C;
    s->mcr       = UART_MCR_OUT2;
    s->scr       = 0;
    s->irq_state = 0;

    fifo_clear(s->recv_fifo);
    fifo_clear(s->xmit_fifo);

    __ns16550_irq_lower(s);

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 按 8 位宽度读取 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入寄存器低 8 位
 * @return 读取成功返回 VMM_OK，否则返回 ns16550_reg_read() 的错误码
 */
static int ns16550_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = ns16550_reg_read(edev->private, offset, &regval, 1);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 按 16 位宽度读取 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入寄存器低 16 位
 * @return 读取成功返回 VMM_OK，否则返回 ns16550_reg_read() 的错误码
 */
static int ns16550_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = ns16550_reg_read(edev->private, offset, &regval, 2);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 按 32 位宽度读取 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入寄存器读出值
 * @return 读取成功返回 VMM_OK，否则返回 ns16550_reg_read() 的错误码
 */
static int ns16550_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return ns16550_reg_read(edev->private, offset, dst, 4);
}

/**
 * @brief 按 8 位宽度写入 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 8 位数据
 * @return 写入成功返回 VMM_OK，否则返回 ns16550_reg_write() 的错误码
 */
static int ns16550_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return ns16550_reg_write(edev->private, offset, 0xFFFFFF00, src, 1);
}

/**
 * @brief 按 16 位宽度写入 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 16 位数据
 * @return 写入成功返回 VMM_OK，否则返回 ns16550_reg_write() 的错误码
 */
static int ns16550_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return ns16550_reg_write(edev->private, offset, 0xFFFF0000, src, 2);
}

/**
 * @brief 按 32 位宽度写入 UART 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 32 位数据
 * @return 写入成功返回 VMM_OK，否则返回 ns16550_reg_write() 的错误码
 */
static int ns16550_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return ns16550_reg_write(edev->private, offset, 0x00000000, src, 4);
}

/**
 * @brief 探测并初始化匹配 DTS 节点的 NS16550 UART 实例
 * @param guest 所属客户机指针
 * @param edev  模拟设备实例指针，成功后其 private 指向新分配的状态
 * @param eid   设备树匹配表项指针（本函数未直接使用，节点信息取自 edev->node）
 * @return 探测成功返回 VMM_OK；内存分配或 FIFO/vserial 创建失败返回
 *         VMM_ERR_FAIL，名称拼接溢出返回 VMM_ERR_OVERFLOW，
 *         读取中断号失败返回设备树接口的错误码
 * @details 从设备树读取中断号及可选的 reg_shift、reg_io_width 属性，
 *          分配收发 FIFO 并创建以 "guest名/节点名" 命名的虚拟串口实例。
 */
static int ns16550_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                   rc = VMM_OK;
    char                  name[64];
    struct ns16550_state *s;

    s = vmm_zalloc(sizeof(struct ns16550_state));

    if (!s) {
        vmm_lerror(edev->node->name, "Failed to allocate serial emulator's state.\n");
        rc = VMM_ERR_FAIL;
        goto uart16550a_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        vmm_lerror(edev->node->name, "Failed to get serial IRQ entry in guest DTS.\n");
        goto uart16550a_emulator_probe_freestate_fail;
    }

    if (vmm_device_tree_read_u32(edev->node, "reg_shift", &s->reg_shift)) {
        s->reg_shift = 0;
    }

    if (vmm_device_tree_read_u32(edev->node, "reg_io_width", &s->reg_io_width)) {
        s->reg_io_width = 1;
    }

    s->recv_fifo = fifo_alloc(1, FIFO_LEN);

    if (!s->recv_fifo) {
        vmm_lerror(edev->node->name, "Failed to allocate uart receive fifo.\n");
        rc = VMM_ERR_FAIL;
        goto uart16550a_emulator_probe_freestate_fail;
    }

    s->xmit_fifo = fifo_alloc(1, FIFO_LEN);

    if (!s->xmit_fifo) {
        vmm_lerror(edev->node->name, "Failed to allocate uart transmit fifo.\n");
        rc = VMM_ERR_FAIL;
        goto uart16550a_emulator_probe_freestate_fail;
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto uart16550a_emulator_probe_freerbuf_fail;
    }

    s->vser = vmm_vserial_create(name, &ns16550_can_send, &ns16550_send, 2048, s);

    if (!(s->vser)) {
        vmm_lerror(edev->node->name, "Failed to create vserial instance.\n");
        goto uart16550a_emulator_probe_freerbuf_fail;
    }

    edev->private = s;

    goto uart16550a_emulator_probe_done;

uart16550a_emulator_probe_freerbuf_fail:

    if (s->recv_fifo) {
        fifo_free(s->recv_fifo);
    }

    if (s->xmit_fifo) {
        fifo_free(s->xmit_fifo);
    }

uart16550a_emulator_probe_freestate_fail:
    vmm_free(s);
uart16550a_emulator_probe_done:
    return rc;
}

/**
 * @brief 移除 UART 模拟设备并释放其全部资源
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK（状态不存在时亦直接返回成功）
 */
static int ns16550_emulator_remove(vmm_emulate_device_t *edev)
{
    struct ns16550_state *s = edev->private;

    if (s) {
        vmm_vserial_destroy(s->vser);
        fifo_free(s->recv_fifo);
        fifo_free(s->xmit_fifo);
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：兼容 ns16550a/ns16550d/8250 串口节点 */
static struct vmm_device_tree_nodeid ns16550_emuid_table[] = {
    {
     .type       = "serial",
     .compatible = "ns16550a",
     },
    {
     .type       = "serial",
     .compatible = "ns16550d",
     },
    {
     .type       = "serial",
     .compatible = "8250",
     },
    {/* end of list */                     },
};

/** @brief NS16550 模拟器操作表（小端访问，注册到设备模拟框架） */
static vmm_emulator_t ns16550_emulator = {
    .name        = "ns16550_emulator",
    .match_table = ns16550_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = ns16550_emulator_probe,
    .read8       = ns16550_emulator_read8,
    .write8      = ns16550_emulator_write8,
    .read16      = ns16550_emulator_read16,
    .write16     = ns16550_emulator_write16,
    .read32      = ns16550_emulator_read32,
    .write32     = ns16550_emulator_write32,
    .reset       = ns16550_emulator_reset,
    .remove      = ns16550_emulator_remove,
};

/**
 * @brief 模块初始化：注册 NS16550 模拟器
 * @return 注册成功返回 VMM_OK，否则返回 vmm_device_emulate_register_emulator() 的错误码
 */
static int __init ns16550_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&ns16550_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit ns16550_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&ns16550_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
