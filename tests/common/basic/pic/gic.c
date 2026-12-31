/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file gic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM GICv1/v2 中断控制器驱动，basic 测试固件的独立实现
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 IRQ 控制器
 *          抽象，直接以 MMIO 访问 GIC 的两级结构：Distributor
 *          （`dist_base`，负责中断的使能/屏蔽、优先级、目标 CPU 与
 *          触发方式）和 CPU interface（`cpu_base`，负责应答 ACK、
 *          结束中断 EOI 与优先级阈值）。控制器的实例表
 *          `gic_data[GIC_MAX_NR]` 把「全局中断号」与「GIC 内部中断号」
 *          通过 `irq_offset` 关联：`gic_dist_init()` 记录基址时按
 *          `(irq_start - 1) & ~31` 求出偏移，其余例程一律先做
 *          `gic_irq = irq - irq_offset` 再访问寄存器。
 *          mask 落在 Distributor 的 `ICDICER`（使能清除）、unmask 落在
 *          `ICDISER`（使能设置）位带上（写 1 生效、无需读-改-写），
 *          eoi 落在 CPU 接口的
 *          `ICCEOIR`，active 则读 `ICCIAR`（读操作本身就完成应答）。
 *          `GIC_MAX_NR`、`GIC_NR_IRQS` 由平台头 `gic_config.h` 提供。
 *          本文件不支持 GICv3 的 Redistributor/ICC 系统寄存器接口。
 */

#include <arch_io.h>
#include <gic_config.h>
#include <pic/gic.h>

#define max(a, b) ((a) < (b) ? (b) : (a)) /**< 取两者中的较大值；两个参数各被求值两次，不能传入有副作用的表达式 */

/**
 * @brief 单个 GIC 控制器的实例数据
 *
 * @details 记录一个 GIC 的两级寄存器基址以及全局中断号到 GIC 内部
 *          中断号的换算偏移；`gic_irq = irq - irq_offset` 是本文件
 *          所有寄存器访问的公共前缀。
 */
struct gic_chip_data {
    uint32_t       irq_offset; /**< 全局中断号与 GIC 内部中断号的差值，由 `gic_dist_init()` 按 32 对齐算出 */
    virtual_addr_t dist_base;  /**< Distributor（ICD 寄存器组）基址，未初始化时为 0 */
    virtual_addr_t cpu_base;   /**< 本 CPU 可见的 CPU interface（ICC 寄存器组）基址，由 `gic_cpu_init()` 记录 */
};

static struct gic_chip_data gic_data[GIC_MAX_NR]; /**< 按 `gic_nr` 索引的控制器实例表（BSS 清零，故初值全为 0） */

/**
 * @brief 向 GIC 寄存器写入一个 32 位字
 *
 * @param[in] val 待写入的值
 * @param[in] addr 寄存器的虚拟地址（已含 `dist_base`/`cpu_base` 与偏移）
 *
 * @details 只是 `arch_writel()` 的类型转换包装，把 `virtual_addr_t`
 *          强转成 `void *`；不校验地址是否已初始化，也不附加内存屏障。
 */
static inline void gic_write(uint32_t val, virtual_addr_t addr)
{
    arch_writel(val, (void *)(addr));
}

/**
 * @brief 从 GIC 寄存器读出一个 32 位字
 *
 * @param[in] addr 寄存器的虚拟地址（已含 `dist_base`/`cpu_base` 与偏移）
 *
 * @details 只是 `arch_readl()` 的类型转换包装。
 * @note 某些 ICC 寄存器带硬件副作用：读 `ICCIAR` 即完成一次应答，
 *       把最高优先级挂起中断置为 active 状态，调用方需自行确认
 *       （见 `gic_active_irq()`）。
 */
static inline uint32_t gic_read(virtual_addr_t addr)
{
    return arch_readl((void *)(addr));
}

/**
 * @brief 应答并取得当前活动的中断号（CPU 接口层）
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 *
 * @details 读 CPU 接口的 `GIC_CPU_INTACK`（`ICCIAR`）——该读操作就把
 *          最高优先级的挂起中断置为 active 状态，因此调用方之后必须
 *          用同一个号调用 `gic_eoi_irq()` 结束它。取回值的低 10 位
 *          （`& 0x3FF`）是 GIC 内部中断号，加上 `irq_offset` 后换算成
 *          全局中断号返回。本函数不访问 Distributor。
 *
 * @return 全局中断号；`gic_nr` 越界时返回 -1
 * @note 没有过滤规范保留的伪中断号 1023（`0x3FF`）：无真实中断被应答时
 *       本函数仍会把它当作有效结果返回，调用方若不判断就会去 EOI 一个
 *       不存在的中断。属代码现状，本批仅登记不改。
 * @note `ret` 的初值 -1 在进入分支后立即被覆盖，属于无效初始化；
 *       `gic_nr` 合法但 `gic_dist_init()`/`gic_cpu_init()` 未执行时，
 *       `cpu_base` 为 0，会读地址 0 而不报错。
 *       属代码现状，本批仅登记不改。
 */
int gic_active_irq(uint32_t gic_nr)
{
    int ret = -1;

    if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    ret = gic_read(gic_data[gic_nr].cpu_base + GIC_CPU_INTACK) & 0x3FF;
    ret += gic_data[gic_nr].irq_offset;

    return ret;
}

/**
 * @brief 结束一个中断（CPU 接口层的 EOI）
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 * @param[in] irq 全局中断号，即 `gic_active_irq()` 返回的值
 *
 * @details 先把全局中断号减去 `irq_offset` 还原为 GIC 内部中断号，
 *          再把它写入 CPU 接口的 `GIC_CPU_EOI`（`ICCEOIR`）；写操作把
 *          该中断从 active 状态退出（对电平中断还允许再次挂起）。
 *          本函数只动 CPU 接口，不改 Distributor 的使能位。
 *
 * @return 0 表示成功；`gic_nr` 越界或 `irq` 小于该实例的
 *         `irq_offset`（即不属于本控制器区间）时返回 -1
 * @note 只检查了下界，未校验还原后的中断号是否落在 0～1020 内，
 *       过大的 `irq` 会被原样写进 `ICCEOIR`。属代码现状，本批仅登记不改。
 * @note `irq_offset` 为 0 时（`gic_dist_init()` 传 `irq_start` 32 的
 *       典型情形）`irq < irq_offset` 这一判断对 `uint32_t` 恒不成立，
 *       起不到归属校验的作用。属代码现状，本批仅登记不改。
 */
int gic_eoi_irq(uint32_t gic_nr, uint32_t irq)
{
    uint32_t gic_irq;

    if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    if (irq < gic_data[gic_nr].irq_offset) {
        return -1;
    }

    gic_irq = irq - gic_data[gic_nr].irq_offset;
    gic_write(gic_irq, gic_data[gic_nr].cpu_base + GIC_CPU_EOI);

    return 0;
}

/**
 * @brief 屏蔽一个中断（清 Distributor 的使能位）
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 * @param[in] irq 全局中断号
 *
 * @details 计算位掩码 `1 << (irq % 32)`，把 `irq - irq_offset` 还原为
 *          GIC 内部中断号后，向 Distributor 的
 *          `GIC_DIST_ENABLE_CLEAR`（`ICDICER`，偏移 0x180）对应字带
 *          写该位：`(gic_irq / 32) * 4` 选出每 32 个中断一字的寄存器，
 *          写 1 即禁止该中断源向 CPU 接口分发。`ICDICER` 是只写位带，
 *          因此无需读-改-写。本函数不碰优先级、目标 CPU 与触发方式，
 *          也不清 `GIC_DIST_PENDING_CLEAR`（`ICDICPR`，本文件未使用），
 *          已挂起的电平中断仍保持挂起。
 * @note `mask` 用的是全局 `irq % 32` 而不是 `gic_irq % 32`，两者只在
 *       `irq_offset` 为 32 的倍数时等价——该前提由 `gic_dist_init()`
 *       的 `(irq_start - 1) & ~31` 保证，属于隐式耦合。
 * @note `1 << (irq % 32)` 的左端是 `int`，当余数为 31 时是有符号溢出
 *       （未定义行为），应写作 `1U`/`1u`；同样缺少 `irq` 上界与
 *       `dist_base` 是否已初始化的校验。属代码现状，本批仅登记不改。
 *
 * @return 0 表示成功；`gic_nr` 越界或 `irq` 小于 `irq_offset` 时返回 -1
 */
int gic_mask(uint32_t gic_nr, uint32_t irq)
{
    uint32_t mask = 1 << (irq % 32);
    uint32_t gic_irq;

    if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    if (irq < gic_data[gic_nr].irq_offset) {
        return -1;
    }

    gic_irq = irq - gic_data[gic_nr].irq_offset;

    gic_write(mask, gic_data[gic_nr].dist_base + GIC_DIST_ENABLE_CLEAR + (gic_irq / 32) * 4);

    return 0;
}

/**
 * @brief 解除屏蔽一个中断（设置 Distributor 的使能位）
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 * @param[in] irq 全局中断号
 *
 * @details 与 `gic_mask()` 完全对称：位掩码同样是 `1 << (irq % 32)`，
 *          内部中断号由 `irq - irq_offset` 得到，目标寄存器换成
 *          `GIC_DIST_ENABLE_SET`（`ICDISER`，偏移 0x100）的第
 *          `gic_irq / 32` 个字带，写 1 即允许该中断源分发到 CPU 接口。
 *          `ICDISER` 亦为只写位带，不做读-改-写；本函数不改优先级，
 *          也不主动触发挂起状态。
 *
 * @return 0 表示成功；`gic_nr` 越界或 `irq` 小于 `irq_offset` 时返回 -1
 * @note 与 `gic_mask()` 相同的两处隐患：掩码基于全局 `irq` 取模（依赖
 *       `irq_offset` 已按 32 对齐），且 `1 << 31` 属有符号溢出。
 *       属代码现状，本批仅登记不改。
 */
int gic_unmask(uint32_t gic_nr, uint32_t irq)
{
    uint32_t mask = 1 << (irq % 32);
    uint32_t gic_irq;

    if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    if (irq < gic_data[gic_nr].irq_offset) {
        return -1;
    }

    gic_irq = irq - gic_data[gic_nr].irq_offset;

    gic_write(mask, gic_data[gic_nr].dist_base + GIC_DIST_ENABLE_SET + (gic_irq / 32) * 4);

    return 0;
}

/**
 * @brief 初始化 GIC 的 Distributor 层
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 * @param[in] base Distributor（ICD 寄存器组）的 MMIO 基址，记入
 *                 `gic_data[gic_nr].dist_base`
 * @param[in] irq_start 该实例占用的全局中断起始编号，据此算出
 *                       `irq_offset = (irq_start - 1) & ~31`（向下对齐到 32）
 *
 * @details 仅配置 Distributor，一步都不碰 CPU 接口（后者由
 *          `gic_cpu_init()` 负责）。流程为：
 *          1. 校验 `gic_nr`，把 `1 << 0` 逐次左移 8/16 位或成
 *             `0x01010101` 作为目标 CPU 掩码（即固定指向 CPU0，
 *             原代码以注释标明未使用 `smp_processor_id()`）；
 *          2. 记录 `dist_base` 与 `irq_offset`；
 *          3. 向 `GIC_DIST_CTRL`（`ICDCTR`）写 0 关闭 Distributor，
 *             以便安全地批量改写配置；
 *          4. 读 `GIC_DIST_CTR`（`ICD_TYPER`）低 5 位，按
 *             `(N + 1) * 32` 得到实现支持的中断线数 `max_irq`，
 *             再按 `max(1020, GIC_NR_IRQS)` 裁剪上限；
 *          5. 从 32 起每 16 个中断一字，向 `GIC_DIST_CONFIG`
 *             （`ICD_ICFGR`）写 0，把外部中断设为电平触发、低有效；
 *          6. 从 32 起每 4 个中断一字，向 `GIC_DIST_TARGET`
 *             （`ICD_ITARGETSR`）写 `0x01010101`，把目标 CPU 全设为 0；
 *          7. 从 0 起每 4 个中断一字，向 `GIC_DIST_PRI`
 *             （`ICD_IPRIORITYR`）写 `0xa0a0a0a0`，即每个中断优先级 0xa0；
 *          8. 从 0 起每 32 个中断一字，向 `GIC_DIST_ENABLE_CLEAR`
 *             （`ICDICER`）写 `0xffffffff`，屏蔽全部中断；
 *          9. 最后向 `ICDCTR` 写 1 重新使能 Distributor。
 *
 * @return 0 表示成功；`gic_nr` 越界时返回 -1 且不做任何寄存器访问
 * @note 第 4 步的注释声称「限制到体系结构上限或平台上限」，但代码用的是
 *       `max()`：当 `GIC_NR_IRQS` 大于 1020 时取的是更大的平台值，
 *       体系结构的 1020 上限并未生效，按语义应为 `min()`。
 *       属代码现状，本批仅登记不改。
 * @note `irq_start` 为 0 时 `irq_start - 1` 在 `uint32_t` 下回绕成
 *       `0xFFFFFFFF`，对齐后得到 `0xFFFFFFF0` 这样荒谬的偏移，入参没有
 *       任何校验。属代码现状，本批仅登记不改。
 * @note 目标 CPU 掩码硬编码为 CPU0，多核下不会把中断路由到调用者所在核；
 *       优先级循环覆盖 0～15 的 SGI 区，而该区的使能/优先级字段按规范
 *       多为写忽略或读零，写入不保证有效。属代码现状，本批仅登记不改。
 * @note `0xa0a0a0a0`、`0x01010101`、`0xffffffff` 等配置值都是字面量，
 *       没有对应的具名宏；本函数也不设置 `cpu_base`。
 */
int gic_dist_init(uint32_t gic_nr, virtual_addr_t base, uint32_t irq_start)
{
    uint32_t max_irq, i;
    uint32_t cpumask = 1 << 0; /*smp_processor_id(); */

    if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    cpumask |= cpumask << 8;
    cpumask |= cpumask << 16;

    gic_data[gic_nr].dist_base  = base;
    gic_data[gic_nr].irq_offset = (irq_start - 1) & ~31;

    gic_write(0, base + GIC_DIST_CTRL);

    /*
     * Find out how many interrupts are supported.
     */
    max_irq = gic_read(base + GIC_DIST_CTR) & 0x1f;
    max_irq = (max_irq + 1) * 32;

    /*
     * GIC 架构最多支持 1020 个中断源，但下面取的是 1020 与平台值
     * GIC_NR_IRQS 中的较大者：平台值超过 1020 时并不会被架构上限
     * 约束住（按原意应取较小者）。
     */
    if (max_irq > max(1020, GIC_NR_IRQS)) {
        max_irq = max(1020, GIC_NR_IRQS);
    }

    /*
     * Set all global interrupts to be level triggered, active low.
     */
    for (i = 32; i < max_irq; i += 16) {
        gic_write(0, base + GIC_DIST_CONFIG + i * 4 / 16);
    }

    /*
     * Set all global interrupts to this CPU only.
     */
    for (i = 32; i < max_irq; i += 4) {
        gic_write(cpumask, base + GIC_DIST_TARGET + i * 4 / 4);
    }

    /*
     * Set priority on all interrupts.
     */
    for (i = 0; i < max_irq; i += 4) {
        gic_write(0xa0a0a0a0, base + GIC_DIST_PRI + i * 4 / 4);
    }

    /*
     * Disable all interrupts.
     */
    for (i = 0; i < max_irq; i += 32) {
        gic_write(0xffffffff, base + GIC_DIST_ENABLE_CLEAR + i * 4 / 32);
    }

    gic_write(1, base + GIC_DIST_CTRL);

    return 0;
}

/**
 * @brief 初始化 GIC 的 CPU 接口层
 *
 * @param[in] gic_nr GIC 实例编号，合法范围 0 到 `GIC_MAX_NR - 1`
 * @param[in] base 当前 CPU 可见的 CPU 接口（ICC 寄存器组）MMIO 基址，
 *                 记入 `gic_data[gic_nr].cpu_base`
 *
 * @details 只配置 CPU 接口，不改 Distributor 的任何寄存器：
 *          向 `GIC_CPU_PRIMASK`（`ICC_PMR`）写 `0xf0` 设定优先级阈值，
 *          只有优先级数值小于 `0xf0`（即优先级更高）的中断才能送达，
 *          与 `gic_dist_init()` 给所有中断设置的 `0xa0` 相配合；
 *          随后向 `GIC_CPU_CTRL`（`ICC_CTLR`）写 1 使能该接口
 *          （GICv2 下即 EnableGrp0）。`GIC_CPU_BINPOINT` 未被编程，
 *          二进制点保持复位值。
 *
 * @return 0 表示成功；`gic_nr` 越界时返回 -1 且不访问寄存器
 * @note 对 `ICC_CTLR`/`ICC_PMR` 都是直接赋值而非读-改-写，接口中
 *       除阈值与使能位外的其他位（如 FIQ Bypass）一律被写 0。
 *       属代码现状，本批仅登记不改。
 * @note CPU 接口本是每核视图，却按控制器编号存进全局表 `gic_data[]`：
 *       若各核使用不同的映射地址，后一次调用会覆盖前一次记录的
 *       `cpu_base`，其他核后续的 EOI/ACK 就会打到错误的基址。
 *       属代码现状，本批仅登记不改。
 * @note 不配置中断分组与安全状态（`GIC_DIST_*` 里没有 `IGROUPR` 相关
 *       偏移），全部中断都按 Group 0 处理。
 */
int gic_cpu_init(uint32_t gic_nr, virtual_addr_t base)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (GIC_MAX_NR <= gic_nr) {
        return -1;
    }

    gic_data[gic_nr].cpu_base = base;

    gic_write(0xf0, base + GIC_CPU_PRIMASK);
    gic_write(1, base + GIC_CPU_CTRL);

    return 0;
}
