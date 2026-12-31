/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file pl190.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief ARM PL190 VIC（向量中断控制器）驱动，basic 测试固件的独立实现
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 IRQ 控制器
 *          抽象，直接 MMIO 访问 PL190 VIC 的寄存器组。VIC 只有一级
 *          「控制器」而没有 GIC 那样的 Distributor/CPU 接口分工：
 *          每个 VIC 实例管理 32 个中断源，`VICIRQSTATUS`（偏移 0x00）
 *          给出「已使能且正挂起」的位图，`VICINTSELECT`（0x0C）选择
 *          每个源走 IRQ 还是 FIQ，`VICINTENABLE`（0x10）与
 *          `VICINTENCLEAR`（0x14）分别是使能的置位/清位端口，
 *          `VICSOFTINT`（0x18）与 `VICSOFTINTCLEAR`（0x1C）用于软件
 *          触发/撤销中断。因此本驱动的映射是：mask 写
 *          `INT_ENABLE_CLEAR`、unmask 写 `INT_ENABLE`（两者都是写 1
 *          生效、无需读-改-写），`pl190_active_irq()` 扫描
 *          `IRQ_STATUS` 取最低置位（VIC 无硬件优先级），
 *          `pl190_eoi_irq()` 则以「关-清软件挂起-再开」的序列模拟
 *          EOI（VIC 没有 EOI 寄存器）。
 *          全局中断号与 VIC 位号的差由 `irq_offset = 32 * pl190_nr`
 *          给出，而 `VERSATILE_VIC_MAX_NR` 目前为 1，故实际偏移恒为 0。
 *          向量模式（`VICVECTADDR`/`VICVECTCNTL`/默认向量）所需的
 *          初始化在本文件中被条件编译关闭，VIC 一律运行在非向量模式。
 */

#include <arch_io.h>
#include <pic/pl190.h>

#define VERSATILE_VIC_MAX_NR 1 /**< 本驱动支持的 VIC 实例上限，也是 `pl190_nr` 的合法个数 */

/**
 * @brief 单个 VIC 实例的数据
 *
 * @details VIC 没有独立的「CPU 接口」寄存器组，`cpu_base` 这里存的
 *          其实就是该 VIC 整体的 MMIO 基址，所有寄存器都从它加偏移
 *          访问；`irq_offset` 把 VIC 内的 0～31 位号映射到全局中断号。
 */
struct pl190_chip_data {
    uint32_t       irq_offset; /**< 全局中断号相对 VIC 位号的偏移，等于 `32 * pl190_nr` */
    virtual_addr_t cpu_base;   /**< VIC 寄存器组基址（未初始化时为 0） */
};

static struct pl190_chip_data pl190_data[VERSATILE_VIC_MAX_NR]; /**< 按 `pl190_nr` 索引的实例表（BSS 清零，初值全为 0） */

/**
 * @brief 向 VIC 寄存器写入一个 32 位字
 *
 * @param[in] val 待写入的值
 * @param[in] addr 寄存器的虚拟地址（已含 `cpu_base` 与偏移）
 *
 * @details 只是 `arch_writel()` 的类型转换包装，把 `virtual_addr_t`
 *          强转成 `void *`；不校验基址是否已初始化，也不加内存屏障。
 *          VIC 的 `INT_ENABLE`/`INT_ENABLE_CLEAR`/`INT_SOFT_CLEAR`
 *          都是「写 1 生效」的端口，本函数按字直接写入，不做读-改-写。
 */
static inline void pl190_write(uint32_t val, virtual_addr_t addr)
{
    arch_writel(val, (void *)(addr));
}

/**
 * @brief 从 VIC 寄存器读出一个 32 位字
 *
 * @param[in] addr 寄存器的虚拟地址（已含 `cpu_base` 与偏移）
 *
 * @details 只是 `arch_readl()` 的类型转换包装。
 *
 * @return 读回的 32 位寄存器值；本函数被用于读只读的状态寄存器
 *         `IRQ_STATUS`，读取不改变 VIC 的任何状态（VIC 没有读清除的
 *         应答寄存器）
 */
static inline uint32_t pl190_read(virtual_addr_t addr)
{
    return arch_readl((void *)(addr));
}

/**
 * @brief 取得当前正在处理的中断编号（扫描 VIC 的 IRQ 状态位图）
 *
 * @param[in] pl190_nr VIC 实例编号，合法范围 0 到
 *                     `VERSATILE_VIC_MAX_NR - 1`
 *
 * @details 读该实例的 `PL190_IRQ_STATUS`（`VICIRQSTATUS`，只反映
 *          「已使能且正挂起」的 IRQ 类中断），从 bit 0 起逐位试探，
 *          取第一个置位的位号——VIC 没有硬件优先级与应答寄存器，
 *          选哪个源完全由这段软件扫描决定。位号加上 `irq_offset`
 *          后作为全局中断号返回。读状态寄存器不会清除任何东西，
 *          所以调用方之后仍需 `pl190_eoi_irq()`。
 *
 * @return 全局中断号；`pl190_nr` 越界或状态位图为全 0 时返回 -1
 * @note 多个源同时挂起时只报位号最小者，其余要等下一次进入本函数
 *       才发现；`FIQ_STATUS` 与 `RAW_STATUS` 都不在扫描范围内，
 *       因此被路由成 FIQ、或被屏蔽（mask）的中断在此完全不可见。
 *       属代码现状，本批仅登记不改。
 * @note 位图扫描的上界 32 是字面量，与 VIC 每实例 32 个源这一假设
 *       分散在两处（另一处是 `pl190_cpu_init()` 里的
 *       `32 * pl190_nr`），没有统一的宏定义。
 */
int pl190_active_irq(uint32_t pl190_nr)
{
    uint32_t int_status;

    if (VERSATILE_VIC_MAX_NR <= pl190_nr) {
        return -1;
    }

    int_status = pl190_read(pl190_data[pl190_nr].cpu_base + PL190_IRQ_STATUS);

    if (int_status) {
        int ret;

        for (ret = 0; ret < 32; ret++) {
            if ((int_status >> ret) & 1) {
                break;
            }
        }

        ret += pl190_data[pl190_nr].irq_offset;

        return ret;
    } else {
        return -1;
    }
}

/**
 * @brief 结束一个中断（用「先关、清软件挂起、再开」模拟 VIC 的 EOI）
 *
 * @param[in] pl190_nr VIC 实例编号，合法范围 0 到
 *                     `VERSATILE_VIC_MAX_NR - 1`
 * @param[in] irq 全局中断号，即 `pl190_active_irq()` 返回的值
 *
 * @details VIC 没有 EOI/应答寄存器，`VICIRQSTATUS` 只是
 *          「使能位 AND 挂起位」的实时反映，所以本函数按
 *          `irq - irq_offset` 还原位号并生成 `1 << 位号` 掩码，
 *          依次做三件事：写 `PL190_INT_ENABLE_CLEAR` 暂时关掉该源，
 *          写 `PL190_INT_SOFT_CLEAR` 撤销可能由软件触发的挂起，
 *          再写 `PL190_INT_ENABLE` 把它重新使能。对电平型外设而言，
 *          真正的挂起仍要靠设备自己清中断状态寄存器。
 *
 * @return 0 表示成功；`pl190_nr` 越界或 `irq` 小于 `irq_offset` 时
 *         返回 -1
 * @note 最后无条件写 `PL190_INT_ENABLE` 会使该源重新使能，即使上层
 *       先前已用 `pl190_mask()` 把它屏蔽掉——EOI 与 mask 的状态不闭合。
 *       属代码现状，本批仅登记不改。
 * @note 没有校验还原后的位号是否小于 32：位号为 31 时 `1 << 31` 是
 *       有符号溢出（未定义行为），更大时结果不可预期而写操作照样执行。
 *       属代码现状，本批仅登记不改。
 * @note `irq_offset` 在 `VERSATILE_VIC_MAX_NR` 为 1 时恒等于 0，
 *       因此「`irq` 小于偏移」这条判断对 `uint32_t` 恒不成立，是死分支。
 *       属代码现状，本批仅登记不改。
 */
int pl190_eoi_irq(uint32_t pl190_nr, uint32_t irq)
{
    uint32_t mask;

    if (VERSATILE_VIC_MAX_NR <= pl190_nr) {
        return -1;
    }

    if (irq < pl190_data[pl190_nr].irq_offset) {
        return -1;
    }

    mask = 1 << (irq - pl190_data[pl190_nr].irq_offset);

    pl190_write(mask, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE_CLEAR);

    pl190_write(mask, pl190_data[pl190_nr].cpu_base + PL190_INT_SOFT_CLEAR);

    pl190_write(mask, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE);

    return 0;
}

/**
 * @brief 屏蔽一个中断源（清 VIC 的使能位）
 *
 * @param[in] pl190_nr VIC 实例编号，合法范围 0 到
 *                     `VERSATILE_VIC_MAX_NR - 1`
 * @param[in] irq 全局中断号
 *
 * @details 由 `irq - irq_offset` 得到 VIC 内的位号，生成
 *          `1 << 位号` 掩码后写 `PL190_INT_ENABLE_CLEAR`
 *          （`VICINTENCLEAR`，偏移 0x14）：该端口写 1 即关闭对应源的
 *          使能、写 0 无影响，所以无需读-改-写。关闭后该源不再出现在
 *          `IRQ_STATUS` 里（见 `pl190_active_irq()`），但
 *          `RAW_STATUS` 中的挂起状态与 `INT_SELECT` 的 IRQ/FIQ 路由
 *          都不受影响，也没有撤销设备侧的挂起。
 *
 * @return 0 表示成功；`pl190_nr` 越界或 `irq` 小于 `irq_offset` 时
 *         返回 -1
 * @note 与 `pl190_eoi_irq()` 相同的隐患：位号未做小于 32 的校验，
 *       `1 << 31` 属有符号溢出，且 `irq_offset` 恒为 0 时下界判断永不
 *       命中。属代码现状，本批仅登记不改。
 */
int pl190_mask(uint32_t pl190_nr, uint32_t irq)
{
    uint32_t mask;

    if (VERSATILE_VIC_MAX_NR <= pl190_nr) {
        return -1;
    }

    if (irq < pl190_data[pl190_nr].irq_offset) {
        return -1;
    }

    mask = 1 << (irq - pl190_data[pl190_nr].irq_offset);

    pl190_write(mask, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE_CLEAR);

    return 0;
}

/**
 * @brief 解除屏蔽一个中断源（置 VIC 的使能位）
 *
 * @param[in] pl190_nr VIC 实例编号，合法范围 0 到
 *                     `VERSATILE_VIC_MAX_NR - 1`
 * @param[in] irq 全局中断号
 *
 * @details 与 `pl190_mask()` 相反：由 `irq - irq_offset` 得到位号并
 *          生成掩码，写 `PL190_INT_ENABLE`（`VICINTENABLE`，偏移 0x10）
 *          的对应位——该端口写 1 使能、写 0 无影响，因此同样是单次
 *          写操作。本函数不改 `INT_SELECT`（路由仍是 IRQ），也不主动
 *          触发或清除挂起，若设备侧已经挂起，使能后会立即看到中断。
 *
 * @return 0 表示成功；`pl190_nr` 越界或 `irq` 小于 `irq_offset` 时
 *         返回 -1
 * @note 缺少位号小于 32 的校验，`1 << 31` 属有符号溢出；
 *       `irq_offset` 恒为 0 使得下界判断形同虚设。
 *       属代码现状，本批仅登记不改。
 */
int pl190_unmask(uint32_t pl190_nr, uint32_t irq)
{
    uint32_t mask;

    if (VERSATILE_VIC_MAX_NR <= pl190_nr) {
        return -1;
    }

    if (irq < pl190_data[pl190_nr].irq_offset) {
        return -1;
    }

    mask = 1 << (irq - pl190_data[pl190_nr].irq_offset);

    pl190_write(mask, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE);

    return 0;
}

/**
 * @brief 初始化一个 VIC 实例（非向量模式，全部源先关闭）
 *
 * @param[in] pl190_nr VIC 实例编号，合法范围 0 到
 *                     `VERSATILE_VIC_MAX_NR - 1`
 * @param[in] base 该 VIC 寄存器组的 MMIO 基址，记入
 *                 `pl190_data[pl190_nr].cpu_base`
 *
 * @details 先记录基址并把 `irq_offset` 设为 `32 * pl190_nr`（每实例
 *          32 个源），随后依次写入：
 *          `PL190_INT_SELECT` 写 0——请求所有源都按 IRQ 而非 FIQ 路由；
 *          `PL190_INT_ENABLE` 写 0——意图关闭全部使能；
 *          `PL190_INT_ENABLE_CLEAR` 写 `~0`——真正关闭全部 32 个源；
 *          `PL190_IRQ_STATUS` 写 0；
 *          `PL190_ITCR` 写 0——退出 VIC 自检（test）模式；
 *          `PL190_INT_SOFT_CLEAR` 写 `~0`——撤销所有软件触发的挂起。
 *          向量模式所需的 `VICVECTADDR`/`VICVECTCNTL`/默认向量地址
 *          初始化被 `#if 0` 整段关闭，故本 VIC 运行在非向量模式，
 *          与之配套的局部变量 `i` 也被注释掉以避免未使用告警。
 *
 * @return 0 表示成功；`pl190_nr` 越界时返回 -1 且不访问寄存器
 * @note 两处写入没有硬件效果：`PL190_INT_ENABLE` 是「写 1 使能、
 *       写 0 无影响」的置位端口，关闭动作实际由紧随其后的
 *       `PL190_INT_ENABLE_CLEAR` 完成；`PL190_IRQ_STATUS` 是只读状态
 *       寄存器。属代码现状，本批仅登记不改。
 * @note `INT_SELECT` 的写入早于 `INT_ENABLE_CLEAR`，而手册要求改路由
 *       必须先禁用对应源；若进入本函数时使能位非 0，这次「全部改回
 *       IRQ」可能不生效。属代码现状，本批仅登记不改。
 * @note 被 `#if 0` 关闭的向量模式代码使 `PL190_VECT_ADDR`、
 *       `PL190_DEF_VECT_ADDR`、`PL190_VECT_ADDR0`、`PL190_VECT_CNTL0`、
 *       `PL190_VECT_CNTL_ENABLE`、`PL190_PL192_VECT_ADDR` 这些宏在
 *       有效代码中从未被引用；`PL190_PROTECT`、`PL190_FIQ_STATUS`、
 *       `PL190_RAW_STATUS`、`PL190_INT_SOFT` 同样未被引用。
 *       属代码现状，本批仅登记不改。
 */
int pl190_cpu_init(uint32_t pl190_nr, virtual_addr_t base)
{
    // uint32_t i;

    if (pl190_nr >= VERSATILE_VIC_MAX_NR) {
        return -1;
    }

    pl190_data[pl190_nr].cpu_base   = base;

    /* We have 32 interrupts per PL190 */
    pl190_data[pl190_nr].irq_offset = 32 * pl190_nr;

    pl190_write(0, pl190_data[pl190_nr].cpu_base + PL190_INT_SELECT);
    pl190_write(0, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE);
    pl190_write(~0, pl190_data[pl190_nr].cpu_base + PL190_INT_ENABLE_CLEAR);
    pl190_write(0, pl190_data[pl190_nr].cpu_base + PL190_IRQ_STATUS);
    pl190_write(0, pl190_data[pl190_nr].cpu_base + PL190_ITCR);
    pl190_write(~0, pl190_data[pl190_nr].cpu_base + PL190_INT_SOFT_CLEAR);

#if 0
    pl190_write(0,
                pl190_data[pl190_nr].cpu_base +
                PL190_VECT_ADDR);

    for (i = 0; i < 19; i++) {
        uint32_t value =
            pl190_read(pl190_data[pl190_nr].cpu_base +
                       PL190_VECT_ADDR);
        pl190_write(value,
                    pl190_data[pl190_nr].cpu_base +
                    PL190_VECT_ADDR);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < 16; i++) {
        pl190_write(VIC_VECT_CNTL_ENABLE | i,
                    pl190_data[pl190_nr].cpu_base +
                    PL190_VECT_CNTL0 + (i * 4));
    }

    pl190_write(32,
                pl190_data[pl190_nr].cpu_base +
                PL190_DEF_VECT_ADDR);
#endif

    return 0;
}
