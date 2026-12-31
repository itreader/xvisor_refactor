/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file virtio_console.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief virtio 控制台（emergency write 通道）在 basic 测试固件里的驱动
 *
 * @details 只使用 virtio-mmio 配置空间里的 `emerg_wr` 字段，即
 *          virtio 1.1 为早期调试输出保留的"紧急写"寄存器：设备必须
 *          无条件把写进去的字符输出，不依赖 virtqueue、特性协商或
 *          驱动初始化。因此本文件不做任何标准的 virtio 探测/复位流程：
 *          发送方 `virtio_console_printch()` 先核对 `DEVICE_ID` 是否为
 *          `VIRTIO_ID_CONSOLE`（3）、`HOST_FEATURES` 是否声明了
 *          `VIRTIO_CONSOLE_F_EMERG_WRITE`（bit2），通过后把字符写进
 *          `base + VIRTIO_MMIO_CONFIG`（0x100）处的 `emerg_wr`；
 *          接收方读同一个寄存器并按 bit31 判断"是否有待读的紧急输入"，
 *          低 8 位为字符。这是把 `emerg_wr` 当成双向 32 位信箱的用法，
 *          与 virtio 规范里该寄存器只用于输出、写 0xFFFFFFFF 表示
 *          无数据的约定并不完全一致。
 *          `virtio_console_init()` 是空实现（紧急通道无需初始化）。
 * @note 本文件不在任何板级 `basic/Makefile` 的源文件清单里
 *       （对比 `serial/pl01x.o`、`serial/uart8250.o`），实际不参与构建，
 *       因此其中的编译错误不会被现有构建发现。属代码现状，本批仅登记不改。
 */

#include <arch_io.h>
#include <serial/virtio_console.h>

/**
 * @brief 通过 virtio 紧急写通道输出一个字符
 *
 * @details 三步判定后写一个字节：
 *          1. 读 `VIRTIO_MMIO_DEVICE_ID`（偏移 0x008），非
 *             `VIRTIO_ID_CONSOLE`（3）直接返回——设备不是控制台；
 *          2. 读 `VIRTIO_MMIO_HOST_FEATURES`（偏移 0x010），
 *             未置 `VIRTIO_CONSOLE_F_EMERG_WRITE`（bit2）直接返回——
 *             设备方未声明支持紧急写；
 *          3. 把 `ch` 以 32 位写入配置空间首部的 `emerg_wr`
 *             （`base + VIRTIO_MMIO_CONFIG`，偏移 0x100）。
 *          通过后无需任何队列或中断动作，设备侧应立即把该字符输出。
 * @param[in] base virtio-mmio 寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] ch   待输出的字符
 * @note 特性位取自 `HOST_FEATURES` 而非驱动侧的
 *       `GUEST_FEATURES`/`DRIVER_FEATURES`，且没有先做 virtio 复位与
 *       状态机（`ACKNOWLEDGE`/`DRIVER`/`FEATURES_OK`）即写配置空间；
 *       规范允许紧急写在任何状态下生效，但这一串读取本身依赖设备已
 *       映射寄存器。属代码现状，本批仅登记不改。
 * @note 两处不满足条件时静默返回、不报错也不提示，字符被丢弃；
 *       失败没有返回值可辨。属代码现状，本批仅登记不改。
 * @note 写入用 `arch_writel()` 把 `char` 零扩展为 32 位；按规范
 *       `emerg_wr` 的有效载荷是低 8 位，高 24 位为保留/状态位。
 *       属代码现状，本批仅登记不改。
 */
void virtio_console_printch(virtual_addr_t base, char ch)
{
    uint32_t                      tmp;
    struct virtio_console_config *p = (void *)base + VIRTIO_MMIO_CONFIG;

    tmp                             = arch_readl((void *)(base + VIRTIO_MMIO_DEVICE_ID));

    if (tmp != VIRTIO_ID_CONSOLE) {
        return;
    }

    tmp = arch_readl((void *)(base + VIRTIO_MMIO_HOST_FEATURES));

    if (!(tmp & (1 << VIRTIO_CONSOLE_F_EMERG_WRITE))) {
        return;
    }

    arch_writel(ch, &p->emerg_wr);
}

/**
 * @brief 查询紧急通道上是否有待读的字符
 *
 * @details 读 `base + VIRTIO_MMIO_CONFIG`（0x100）处的 `emerg_wr`
 *          到局部变量 `tmp`，测试 bit31：置 1 视为"有输入数据"返回
 *          `TRUE`，否则返回 `FALSE`。这里的位语义是把 `emerg_wr`
 *          当作双向 32 位信箱使用的私有约定（bit31 = 有效，低 8 位 =
 *          字符），与 virtio 规范中该寄存器只用于输出、写
 *          0xFFFFFFFF 表示"无数据"的约定不同。
 * @param[in] base virtio-mmio 寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @return `TRUE`（1）表示有字符可读，`FALSE`（0）表示没有
 * @note 本函数体内没有声明 `tmp`（`uint32_t tmp;` 只存在于
 *       `virtio_console_printch()` 与 `virtio_console_getch()` 中），
 *       编译会因标识符未定义而失败。由于本文件不在任何板级
 *       `Makefile` 的源文件清单里，该错误不会被现有构建暴露。
 *       属代码现状，本批仅登记不改。
 * @note 读 `emerg_wr` 是否消耗数据取决于设备实现，本函数按"不消耗"
 *       处理（随后 `virtio_console_getch()` 会再读一次）。
 *       属代码现状，本批仅登记不改。
 */
bool virtio_console_can_getch(virtual_addr_t base)
{
    struct virtio_console_config *p = (void *)base + VIRTIO_MMIO_CONFIG;

    return ((tmp = arch_readl(&p->emerg_wr)) & (1 << 31)) ? TRUE : FALSE;
}

/**
 * @brief 阻塞读取紧急通道上的一个字符
 *
 * @details 先做与 `virtio_console_printch()` 相同的两步探测
 *          （`DEVICE_ID` 必须是 `VIRTIO_ID_CONSOLE`，
 *          `HOST_FEATURES` 必须置 `VIRTIO_CONSOLE_F_EMERG_WRITE`），
 *          任一不满足即返回 0；随后忙等 `emerg_wr` 的 bit31
 *          直到为 1，取低 8 位 `(tmp & 0xFFU)` 截成 `char` 返回。
 * @param[in] base virtio-mmio 寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @return 收到的字符；探测失败时返回 0（与收到 NUL 无法区分）
 * @note 忙等没有超时：设备不实现紧急输入通道或 bit31 永不置位时
 *       本函数永久挂死。属代码现状，本批仅登记不改。
 * @note 返回值 0 同时表示"设备类型/特性不匹配"与"收到 NUL 字符"，
 *       调用方（`basic_getc()` 一系）无法区分。属代码现状，本批仅登记不改。
 * @note 读 `emerg_wr` 是否取走数据由设备决定，本实现与
 *       `virtio_console_can_getch()` 各读一次，可能重复消费或丢失。
 *       属代码现状，本批仅登记不改。
 */
char virtio_console_getch(virtual_addr_t base)
{
    uint32_t                      tmp;
    struct virtio_console_config *p = (void *)base + VIRTIO_MMIO_CONFIG;

    tmp                             = arch_readl((void *)(base + VIRTIO_MMIO_DEVICE_ID));

    if (tmp != VIRTIO_ID_CONSOLE) {
        return 0;
    }

    tmp = arch_readl((void *)(base + VIRTIO_MMIO_HOST_FEATURES));

    if (!(tmp & (1 << VIRTIO_CONSOLE_F_EMERG_WRITE))) {
        return 0;
    }

    while (!((tmp = arch_readl(&p->emerg_wr)) & (1 << 31)))
        ;

    return (char)(tmp & 0xFFU);
}

/**
 * @brief 初始化 virtio 控制台（空实现）
 *
 * @details 紧急写通道不需要 virtqueue、中断或特性协商，因此本函数
 *          不做任何事，直接返回 0。它的存在只是为了与其他串口驱动
 *          （`pl01x_init()`、`uart8250_init()`、`imx_init()`）保持
 *          一致的板级调用形状。
 * @param[in] base virtio-mmio 寄存器基址，本函数未使用
 * @return 恒为 0（成功）
 * @note `base` 是未使用的形参，`DEVICE_ID`/`HOST_FEATURES` 的探测被推迟
 *       到每次收发时进行，因此初始化永远不会失败，也无法提前发现
 *       设备不存在。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int virtio_console_init(virtual_addr_t base)
{
    /* Nothing to do here. */
    return 0;
}
