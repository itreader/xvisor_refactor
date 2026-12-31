/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file uart8250.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief UART 8250/16550 串口，basic 测试固件的独立驱动
 *
 * @details 在裸机运行的 basic 测试镜像里替代 hypervisor 自身的
 *          `drivers/serial/8250-uart.c`：没有中断、没有 FIFO 队列管理，
 *          只做寄存器级轮询收发。寄存器一律按「编号 × 2^`reg_shift` 的
 *          字节偏移 + `reg_width` 访问宽度」寻址，由 `get_reg()`/
 *          `set_reg()` 两把薄封装完成，因此同一份代码既能驱动 QEMU virt
 *          上 1 字节步进的 16550（`reg_shift` 0、`reg_width` 1），也能
 *          驱动寄存器间距被地址总线放大的 SoC UART。
 *          发送路径等 `LSR.THRE`（发送保持寄存器空）后写 `THR`；
 *          接收路径等 `LSR.DR`（接收数据就绪）后读 `RBR`；`uart8250_init()`
 *          按 16550 的标准序列写 `IER`/`LCR`/`DLL`/`DLM`/`FCR`/`MCR`，
 *          其中 `DLL`/`DLM` 与 `IER`/`DLM` 复用同一偏移，靠 `LCR` 的
 *          DLAB 位（bit7）选择，故必须先开 DLAB 再写分频值、写完再清
 *          DLAB 回到 8N1 线形。
 */

#include <arch_io.h>
#include <arch_math.h>
#include <serial/uart8250.h>

/** @name 8250 寄存器编号（`编号 << reg_shift` 才是字节偏移）
 *  @{ */
#define UART_RBR_OFFSET         0    /**< RBR：只读的接收缓冲区，读它取走一个收到的字节（DLAB=0） */
#define UART_THR_OFFSET         0    /**< THR：只写的发送保持寄存器，写它递交一个待发的字节（DLAB=0） */
#define UART_DLL_OFFSET         0    /**< DLL：波特率分频值低 8 位，仅 DLAB=1 时可写 */
#define UART_IER_OFFSET         1    /**< IER：中断使能寄存器，bit0 数据就绪 / bit1 发送空 / bit2 线状态 / bit3 调制解调器状态（DLAB=0） */
#define UART_DLM_OFFSET         1    /**< DLM：波特率分频值高 8 位，仅 DLAB=1 时可写 */
#define UART_FCR_OFFSET         2    /**< FCR：只写的 FIFO 控制寄存器，bit0 使能 FIFO，bit1/2 复位 RX/TX FIFO（DLAB=0） */
#define UART_IIR_OFFSET         2    /**< IIR：只读的中断标识寄存器，读它可判断中断源（本文件未引用） */
#define UART_LCR_OFFSET         3    /**< LCR：线控制寄存器，bit[2:0] 字长/停止位、bit3 校验使能、bit7 DLAB */
#define UART_MCR_OFFSET         4    /**< MCR：调制解调器控制寄存器，bit0 DTR、bit1 RTS、bit2 OUT1、bit3 OUT2、bit4 回环 */
#define UART_LSR_OFFSET         5    /**< LSR：只读的线状态寄存器，收发的忙等条件都取自它 */
#define UART_MSR_OFFSET         6    /**< MSR：只读的调制解调器状态寄存器（本文件未引用） */
#define UART_SCR_OFFSET         7    /**< SCR：暂存寄存器，可用于探测通路是否可达 */
#define UART_MDR1_OFFSET        8    /**< MDR1：TI 系列 SoC 的工作模式寄存器，非标准 16550 寄存器（本文件未引用） */
/**@}*/

/** @name LSR 线状态位掩码（本文件仅用到 `DR` 与 `THRE`）
 *  @{ */
#define UART_LSR_FIFOE          0x80 /**< FIFOE：接收 FIFO 出错，需靠 FCR 复位 FIFO 才能恢复 */
#define UART_LSR_TEMT           0x40 /**< TEMT：发送器完全空闲，移位寄存器也已发完 */
#define UART_LSR_THRE           0x20 /**< THRE：发送保持寄存器空，可以写入下一个字节 */
#define UART_LSR_BI             0x10 /**< BI：最后一个收到的字节检测到 break（线路长时间为低） */
#define UART_LSR_FE             0x08 /**< FE：最后一个收到的字节存在帧错误 */
#define UART_LSR_PE             0x04 /**< PE：最后一个收到的字节存在校验错误 */
#define UART_LSR_OE             0x02 /**< OE：最后一个收到的字节存在溢出错误 */
#define UART_LSR_DR             0x01 /**< DR：接收缓冲区已有数据可读 */
#define UART_LSR_BRK_ERROR_BITS 0x1E /**< BI|FE|PE|OE 四个错误位的合掩码（本文件未用于错误处理） */
/**@}*/

/**
 * @brief 按配置的步宽读取一个 8250 寄存器
 *
 * @details 偏移按 `num << reg_shift` 计算——`num` 是寄存器编号，
 *          `reg_shift` 描述每个寄存器占用多少个字节槽位（0 表示紧密排列，
 *          2 表示每隔 4 字节一个寄存器）。访问宽度由 `reg_width` 选择：
 *          1 走 `arch_readb()`，2 走 `arch_readw()`，其余一律走
 *          `arch_readl()`，与 hypervisor 侧 `uart_8250_in()`（4→长字、
 *          2→半字、其它→字节）的映射等价，差别在于这里把 3 以外的非 1/2
 *          取值都当 4 字节处理。读回值统一扩展为 32 位返回。
 * @param[in] base      UART 寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] reg_shift 寄存器编号到字节偏移的左移位数
 * @param[in] reg_width 单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @param[in] num       寄存器编号（`UART_*_OFFSET` 之一）
 * @return 寄存器内容；字节/半字访问时高位为 0
 */
static uint32_t get_reg(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, uint32_t num)
{
    uint32_t offset = num << reg_shift;

    if (reg_width == 1) {
        return arch_readb((void *)(base + offset));
    } else if (reg_width == 2) {
        return arch_readw((void *)(base + offset));
    } else {
        return arch_readl((void *)(base + offset));
    }
}

/**
 * @brief 按配置的步宽写入一个 8250 寄存器
 *
 * @details 偏移与宽度的解释和 `get_reg()` 完全一致
 *          （`num << reg_shift`；`reg_width` 1/2/其它 →
 *          `arch_writeb()`/`arch_writew()`/`arch_writel()`），
 *          收发路径与 `uart8250_init()` 的所有写操作都经它下发。
 *          宽度大于目标寄存器时会把 `val` 的低位截断成实际总线宽度，
 *          因此调用方只需保证低 8/16 位是想要的值。
 * @param[in] base      UART 寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] reg_shift 寄存器编号到字节偏移的左移位数
 * @param[in] reg_width 单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @param[in] num       寄存器编号（`UART_*_OFFSET` 之一）
 * @param[in] val       待写入的值，高位按访问宽度被截断
 */
static void set_reg(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, uint32_t num, uint32_t val)
{
    uint32_t offset = num << reg_shift;

    if (reg_width == 1) {
        arch_writeb(val, (void *)(base + offset));
    } else if (reg_width == 2) {
        arch_writew(val, (void *)(base + offset));
    } else {
        arch_writel(val, (void *)(base + offset));
    }
}

/**
 * @brief 查询 8250 接收缓冲区是否已有数据
 *
 * @details 只读一次 `LSR`（偏移 5）并测试 `UART_LSR_DR`（bit0）：
 *          置位表示接收缓冲区有字节可取。不检查 `OE`/`PE`/`FE`/`BI`
 *          等错误位，也不做任何错误清除。
 * @note 只测 `DR`，完全忽略同一寄存器里的 `OE`/`PE`/`FE`/`BI` 错误位，
 *       因此带校验或帧错误的字节也会被当作正常输入放行；内核侧
 *       `uart_8250_clear_errors()` 的错误清理逻辑在此不存在。
 *       属代码现状，本批仅登记不改。
 * @param[in] base      UART 寄存器基址
 * @param[in] reg_shift 寄存器编号到字节偏移的左移位数
 * @param[in] reg_width 单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @return `TRUE` 表示有数据可读，`FALSE` 表示接收缓冲区为空
 */
bool uart8250_can_getc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width)
{
    if (!(get_reg(base, reg_shift, reg_width, UART_LSR_OFFSET) & UART_LSR_DR)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞式地从 8250 读取一个字符
 *
 * @details 先循环读 `LSR` 直到 `UART_LSR_DR`（bit0）置位，再读 `RBR`
 *          （偏移 0）取走该字节；读 `RBR` 同时会让硬件清掉 `DR`，
 *          并把 `LSR` 里的错误锁存位重新采样。
 * @note 忙等没有超时上限：只要接收侧一直没有数据（例如控制台无人按键、
 *       或基址/步宽配错导致读到恒为 0 的总线值），本函数就永不返回，
 *       客户机表现为整机卡死而不报错。属代码现状，本批仅登记不改。
 * @note 与内核侧 `uart_8250_lowlevel_getc()` 不同（后者先查 `DR`，
 *       无数据时返回 0），这里采取「无数据就等」的阻塞语义。
 * @param[in] base      UART 寄存器基址
 * @param[in] reg_shift 寄存器编号到字节偏移的左移位数
 * @param[in] reg_width 单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @return 读到的字节被截断为 `char`；未做错误检测，出错字节按原值返回
 */
char uart8250_getc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width)
{
    while (!(get_reg(base, reg_shift, reg_width, UART_LSR_OFFSET) & UART_LSR_DR)) {
    }

    return get_reg(base, reg_shift, reg_width, UART_RBR_OFFSET);
}

/**
 * @brief 阻塞式地向 8250 发送一个字符
 *
 * @details 先循环读 `LSR` 直到 `UART_LSR_THRE`（bit5，发送保持寄存器空）
 *          置位，再把 `ch` 写入 `THR`（偏移 0）。写 `THR` 会清掉 `THRE`，
 *          下一次调用因此会等到硬件把该字节搬进移位寄存器。
 * @note 只等 `THRE`，不等 `UART_LSR_TEMT`，故返回时最后一个字节可能仍在
 *       移位寄存器里；掉电或复位前不会保证真正上线。属代码现状，本批仅
 *       登记不改。
 * @note 忙等同样没有超时：`THRE` 永不置位（发送被硬件禁用或基址配错）时
 *       调用方会被永久挂起。属代码现状，本批仅登记不改。
 * @param[in] base      UART 寄存器基址
 * @param[in] reg_shift 寄存器编号到字节偏移的左移位数
 * @param[in] reg_width 单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @param[in] ch        待发送字符；作为 `set_reg()` 的 `uint32_t val`
 *                      传入时会被符号扩展，`reg_width` 为 1/2 时高位被
 *                      截掉，只有按 4 字节访问且 `reg_shift` 为 0 时这些
 *                      全 1 高位才会随 `THR` 一起写进编号 1/2/3 的寄存器
 */
void uart8250_putc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, char ch)
{
    while ((get_reg(base, reg_shift, reg_width, UART_LSR_OFFSET) & UART_LSR_THRE) == 0) {
    }

    set_reg(base, reg_shift, reg_width, UART_THR_OFFSET, ch);
}

/**
 * @brief 初始化 8250/16550：设置波特率与 8N1 线形并清空收发状态
 *
 * @details 分频值 `bdiv = input_clock / (16 * baudrate)`（16550 的波特率
 *          发生器先把参考时钟 16 分频，再按 `DLM:DLL` 组成的 16 位分频数
 *          分频），拆成低/高字节后按 DLAB 时序下发。完整序列：
 *          1. `IER = 0x00`：屏蔽全部中断（本驱动纯轮询）；
 *          2. `LCR = 0x80`：置 DLAB，使编号 0/1 从 `RBR`/`THR`、`IER`
 *             切换到 `DLL`/`DLM`；
 *          3. `DLL = bdiv_l`、`DLM = bdiv_u`：写入分频数；
 *          4. `LCR = 0x03`：清 DLAB 并选定 8 数据位、无校验、1 停止位；
 *          5. `FCR = 0x01`：使能 FIFO（触发水位位 `FCR[7:6]` 保持 0，
 *             即 1 字节触发，等同几乎不用 FIFO）；
 *          6. `MCR = 0x00`：不拉起 DTR/RTS，也不进回环模式；
 *          7. 读一次 `LSR`、再读一次 `RBR`：丢弃复位前残留的状态与
 *             字节（`RBR` 的读同时清 `DR`）；
 *          8. `SCR = 0x00`：清暂存寄存器。
 * @note `bdiv` 用整数除法向下截断而非四舍五入，波特率因此系统性偏低。
 *       以 RISC-V virt 板调用参数 `115200, 500000000` 为例，
 *       `500000000 / (16 * 115200)` 截断为 271（理论 271.26），
 *       实际波特率约 115702，偏差 +0.43%；调用者无法察觉。
 *       属代码现状，本批仅登记不改。
 * @note 无入参合法性检查：`baudrate` 为 0 时 `16 * baudrate` 除零会触发
 *       硬件异常，`input_clock` 为 0 或过小使 `bdiv` 截断为 0 时，
 *       `DLM:DLL = 0` 的波特率发生器行为未定义；商超过 `0xFFFF` 时
 *       `bdiv` 为 `uint16_t`，高位被静默丢弃。
 * @note 第 1 步写 `IER` 时 DLAB 尚未由本函数清零——若上一次固件把
 *       `LCR.DLAB` 留在 1，这次写实际落在 `DLM` 上，中断也就没被屏蔽
 *       （后续 `DLM` 写入会覆盖该值，波特率不受影响）。内核侧
 *       `uart_8250_lowlevel_init()` 是先置 DLAB、最后才写 `IER`，
 *       避开了这一依赖。属代码现状，本批仅登记不改。
 * @note 全程只写不读回校验，也没有超时；写 FIFO/寄存器时硬件未就绪不会
 *       有任何反馈。函数原型为 `void`，第 7 步两次 `get_reg()` 的返回值
 *       被直接丢弃（仅作清除用途），失败也无法向
 *       `arch_board_serial_init()` 上报。属代码现状，本批仅登记不改。
 * @param[in] base        UART 寄存器基址
 * @param[in] reg_shift   寄存器编号到字节偏移的左移位数
 * @param[in] reg_width   单次访问宽度：1 字节 / 2 字节 / 其它按 4 字节
 * @param[in] baudrate    期望波特率，单位 bps，须非 0
 * @param[in] input_clock UART 参考时钟频率，单位 Hz，须非 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void uart8250_init(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, uint32_t baudrate, uint32_t input_clock)
{
    uint16_t bdiv   = input_clock / (16 * baudrate);
    uint8_t  bdiv_l = bdiv & 0xff;
    uint8_t  bdiv_u = (bdiv >> 8) & 0xff;

    /* 屏蔽全部中断：本驱动只做轮询 */
    set_reg(base, reg_shift, reg_width, UART_IER_OFFSET, 0x00);
    /* 置 LCR.DLAB，让编号 0/1 变成 DLL/DLM */
    set_reg(base, reg_shift, reg_width, UART_LCR_OFFSET, 0x80);
    /* 写入分频数低 8 位 */
    set_reg(base, reg_shift, reg_width, UART_DLL_OFFSET, bdiv_l);
    /* 写入分频数高 8 位 */
    set_reg(base, reg_shift, reg_width, UART_DLM_OFFSET, bdiv_u);
    /* 清 DLAB，并选定 8 数据位、无校验、1 停止位 */
    set_reg(base, reg_shift, reg_width, UART_LCR_OFFSET, 0x03);
    /* 使能 FIFO，触发水位保持 1 字节 */
    set_reg(base, reg_shift, reg_width, UART_FCR_OFFSET, 0x01);
    /* 不拉起 DTR/RTS，也不进回环模式 */
    set_reg(base, reg_shift, reg_width, UART_MCR_OFFSET, 0x00);
    /* 读 LSR 丢弃残留的线状态（返回值按设计被忽略） */
    get_reg(base, reg_shift, reg_width, UART_LSR_OFFSET);
    /* 读 RBR 丢弃残留的接收字节，同时清 DR */
    get_reg(base, reg_shift, reg_width, UART_RBR_OFFSET);
    /* 清暂存寄存器 */
    set_reg(base, reg_shift, reg_width, UART_SCR_OFFSET, 0x00);
}
