/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file arch_board.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARMv7 `virt` 机型的 basic 测试镜像板级实现
 *
 * @details 为 32 位 ARM（ARMv7-A）virt 机型的最小（basic）测试镜像提供
 *          `arch_board.h` 约定的板级回调：复位用 SMC 指令（带
 *          `.arch_extension sec`）发起 PSCI v0.2 `SYSTEM_RESET`
 *          （功能号 `0x84000009`），早期初始化不做任何事；早期控制台由
 *          PL011 UART（`VIRT_V7_UART0`，`PL01X_TYPE_1`）的收/发/查询接口
 *          封装而成；中断控制器直接按 GICv2 寄存器布局驱动
 *          （`gic_dist_init()` + `gic_cpu_init()`，distributor 在
 *          `VIRT_V7_GIC_DIST`、CPU 接口在 `VIRT_V7_GIC_CPU`，`irq_start`
 *          形参取 `IRQ_VIRT_V7_GIC_START`）；周期时钟用 ARM 通用定时器
 *          （`generic_timer_*`，虚拟定时器中断 `IRQ_VIRT_V7_VIRT_TIMER`）；
 *          RAM 起始地址、容量与启动延迟从 `VIRT_V7_VMINFO` 指向的 vminfo
 *          共享页读取；`arch_board_fdt_fixup()` 按 vminfo 的 vCPU 数目创建
 *          `/cpus/cpu@i` 节点并追加 simple-frame-buffer 节点的修复。
 *          平台基址与中断号一律来自 `arm_plat.h`，本文件不含宏定义；
 *          IO 区间表由 `arch_board_iosection_*` 提供，供早期 MMU 建立
 *          1MB 设备段映射。代码与 arm64 的 virt-v8 版本几乎一致，差异在
 *          复位指令（SMC 对 HVC）、`compatible` 为 `arm,arm-v7`、cpu `reg`
 *          用单细胞，以及 RAM 两接口多了一层强转（本架构
 *          `physical_addr_t`、`physical_size_t`、`virtual_addr_t` 都是
 *          `uint32_t`，见 `arch_types.h`，故该强转是空操作）。
 */

#include <arch_board.h>
#include <arch_types.h>
#include <arm_plat.h>
#include <basic_stdio.h>
#include <basic_string.h>
#include <display/simple_frame_buffer.h>
#include <libfdt/libfdt.h>
#include <pic/gic.h>
#include <serial/pl01x.h>
#include <sys/vminfo.h>
#include <timer/generic_timer.h>

/**
 * @brief 复位整个平台（basic 测试镜像的板级复位入口）
 *
 * @details 用内联汇编（先以 `.arch_extension sec` 打开安全扩展）发起 SMC
 *          陷入，执行 PSCI v0.2 的 `SYSTEM_RESET`：`r0` = 功能号
 *          `0x84000009`（bit31 置位表示快速调用，编号属 PSCI 32 位函数
 *          空间），`r1` = 复位状态，`r2`/`r3` = 0（该功能号并不使用，只是
 *          按调用约定占位），返回值取回 `r0`。`func`、`arg0`、`arg1`、
 *          `arg2` 只是为汇编准备的局部变量。
 * @note 只有返回值非 0（PSCI 失败）时打印一条日志，随后函数直接返回，
 *       没有任何回退复位手段（例如陷入死循环），复位失败后代码会继续
 *       往下执行。属代码现状，本批仅登记不改。
 * @note 内联汇编把 `r0`～`r3` 同时列入 clobber 列表又作为输入寄存器使用
 *       （GCC 不允许 clobber 与操作数重叠）。属代码现状，本批仅登记不改。
 * @note `ret` 声明为 `long`（AArch32 下 32 位），而 `func` 等四个实参声明
 *       为 `uint64_t` 却只能被放进 32 位通用寄存器；当前五个取值都能用
 *       32 位表示，故宽度不一致并未暴露实际问题。
 */
void arch_board_reset(void)
{
    long     ret;
    uint64_t func, arg0, arg1, arg2;

    /* SMC-based (not HVC) PSCI v0.2 SYSTEM_RESET call */
    func = 0x84000009;
    arg0 = 0;
    arg1 = 0;
    arg2 = 0;
    asm volatile(".arch_extension sec\n\t"
                 "mov	r0, %1\n\t"
                 "mov	r1, %2\n\t"
                 "mov	r2, %3\n\t"
                 "mov	r3, %4\n\t"
                 "smc	#0    \n\t"
                 "mov	%0, r0\n\t"
                 : "=r"(ret)
                 : "r"(func), "r"(arg0), "r"(arg1), "r"(arg2)
                 : "r0", "r1", "r2", "r3", "cc", "memory");

    if (ret) {
        basic_printf("%s: PSCI SYSTEM_RESET returned %d\n", __func__, (int)ret);
    }
}

/**
 * @brief 板级早期初始化
 *
 * @details 空实现：virt-v7 平台上电后即可直接使用 GIC、通用定时器与
 *          PL011，无需额外的板级准备动作。
 */
void arch_board_init(void)
{
    /* Nothing to do */
}

/**
 * @brief 返回板名
 *
 * @return 指向静态字符串字面量 `"ARM Virt-v7"` 的指针
 * @note 返回值来自只读的字符串字面量却声明为非 `char *`，调用方不得改写。
 */
char *arch_board_name(void)
{
    return "ARM Virt-v7";
}

/**
 * @brief 取得 guest 可用 RAM 的起始物理地址
 *
 * @details 从 `VIRT_V7_VMINFO` 指向的 vminfo 共享页读取 bank 0 的基址，
 *          因此结果取决于运行时 vminfo 内容而非 `arm_plat.h` 中的
 *          `VIRT_V7_RAM0`。
 * @return bank 0 的 RAM 起始地址
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 * @note 外层的 `(physical_addr_t)` 转换是空操作：本架构
 *       `physical_addr_t` 为 `uint64_t`，与被调函数返回类型完全相同，
 *       既不会截断也不改变表达式类型。
 */
physical_addr_t arch_board_ram_start(void)
{
    return (physical_addr_t)vminfo_ram_base(VIRT_V7_VMINFO, 0);
}

/**
 * @brief 取得 guest 可用 RAM 的容量
 *
 * @details 从 `VIRT_V7_VMINFO` 指向的 vminfo 共享页读取 bank 0 的大小。
 * @return bank 0 的 RAM 容量
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 * @note 外层的 `(physical_size_t)` 转换是空操作：本架构
 *       `physical_size_t` 为 `uint64_t`，与被调函数返回类型完全相同，
 *       既不会截断也不改变表达式类型。
 */
physical_size_t arch_board_ram_size(void)
{
    return (physical_size_t)vminfo_ram_size(VIRT_V7_VMINFO, 0);
}

/**
 * @brief 填充 Linux 内核的默认命令行
 *
 * @param[out] cmdline    输出缓冲区，被写入固定字符串
 *                        `root=/dev/ram rw earlyprintk earlycon=pl011,0x09000000 console=ttyAMA0`
 * @param[in]  cmdline_sz 缓冲区字节数；未使用
 *
 * @details 用 `basic_strcpy()` 直接拷贝固定串；相比 virt-v8 版本额外带上
 *          `earlyprintk`，其中 `0x09000000` 与 `VIRT_V7_UART0` 的基址一致
 *          （此处以字面量书写，未引用宏）。
 * @note `cmdline_sz` 完全被忽略，也没有 `cmdline` 的非空检查：固定串
 *       长度 70 字节（含结尾 NUL 共 71 字节），调用方给出的缓冲区小于该
 *       长度时会发生越界写。属代码现状，本批仅登记不改。
 */
void arch_board_linux_default_cmdline(char *cmdline, uint32_t cmdline_sz)
{
    basic_strcpy(
        cmdline, "root=/dev/ram rw earlyprintk "
                 "earlycon=pl011,0x09000000 console=ttyAMA0");
}

/**
 * @brief 按 vminfo 的 vCPU 数目修复 guest 设备树
 *
 * @param[in,out] fdt_addr 已解压到内存中的设备树 blob 起始地址；节点与
 *                         属性就地写入该 blob
 *
 * @details 定位 `/cpus` 后，为每个 vCPU `i` 创建 `/cpus/cpu@i` 子节点并写入
 *          `device_type`（cpu）、`compatible`（`arm,arm-v7`）、
 *          `reg`（单细胞，取 `sizeof(vals)` 即 4 字节的 `i`）与
 *          `enable-method`（`psci`，即由 PSCI 唤醒从核）；最后调用
 *          `simple_frame_buffer_fdt_fixup()` 修复
 *          `VIRT_V7_SIMPLE_FRAME_BUFFER` 对应的显示节点。
 * @note 任一步骤失败即 `return`，此前已写入的修改不会回滚；cpu 节点的
 *       `clock-frequency`、GIC 的 `interrupt-parent`/`phandle` 关联等属性
 *       也不由本函数补齐，完全依赖预先准备的设备树。
 *       属代码现状，本批仅登记不改。
 * @note 本函数不修改 `/cpus` 的 `#address-cells`/`#size-cells`，`reg` 的
 *       单细胞写法要求设备树中 `#address-cells` 为 1；若沿用的是 2/1 布局
 *       的 dts（如 virt-v8 版本），写出的 `reg` 长度与规范不符。
 * @note `basic_sprintf(name, "cpu@%d", i)` 用 `%d` 打印 `uint32_t` 的
 *       `i`，vCPU 数超过 `INT_MAX` 时显示为负数（实际不可能达到）。
 * @note `/cpus` 缺失与 `cpu@i` 创建失败都会打印日志后放弃，但
 *       `simple_frame_buffer_fdt_fixup()` 因此在这些路径上不会被执行。
 */
void arch_board_fdt_fixup(void *fdt_addr)
{
    char     name[64];
    uint32_t vals[1];
    int      ret, cpus_offset, cpu_offset;
    uint32_t i, vcpu_count = vminfo_vcpu_count(VIRT_V7_VMINFO);

    cpus_offset = fdt_path_offset(fdt_addr, "/cpus");

    if (cpus_offset < 0) {
        basic_printf("Failed to find /cpus DT node\n");
        return;
    }

    for (i = 0; i < vcpu_count; i++) {
        basic_sprintf(name, "cpu@%d", i);

        cpu_offset = fdt_add_subnode(fdt_addr, cpus_offset, name);

        if (cpu_offset < 0) {
            basic_printf("Failed to add /cpus/%s DT node\n", name);
            return;
        }

        ret = fdt_setprop_string(fdt_addr, cpu_offset, "device_type", "cpu");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "device_type", name);
            return;
        }

        ret = fdt_setprop_string(fdt_addr, cpu_offset, "compatible", "arm,arm-v7");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "compatible", name);
            return;
        }

        vals[0] = cpu_to_fdt32(i);
        ret     = fdt_setprop(fdt_addr, cpu_offset, "reg", vals, sizeof(vals));

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "reg", name);
            return;
        }

        ret = fdt_setprop_string(fdt_addr, cpu_offset, "enable-method", "psci");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "enable-method", name);
            return;
        }
    }

    simple_frame_buffer_fdt_fixup(VIRT_V7_SIMPLE_FRAME_BUFFER, fdt_addr);
}

/**
 * @brief 取得 autoexec 自动运行脚本所在地址
 *
 * @return `VIRT_V7_NOR_FLASH + 0xFF000`（表达式带外层括号），即 NOR Flash
 *         起始处往后 0xFF000 字节（1MB 扇区结束前 4KB）
 * @note 该偏移假设 NOR Flash 至少可读到此范围，未做容量校验。
 */
physical_addr_t arch_board_autoexec_addr(void)
{
    return (VIRT_V7_NOR_FLASH + 0xFF000);
}

/**
 * @brief 取得启动延迟时间
 *
 * @details 从 `VIRT_V7_VMINFO` 指向的 vminfo 共享页读取 boot delay。
 * @return 启动前等待的毫秒数
 */
uint32_t arch_board_boot_delay(void)
{
    return vminfo_boot_delay(VIRT_V7_VMINFO);
}

/**
 * @brief 取得需要映射的 IO 区间（iosection）个数
 *
 * @return 固定 10，对应 `arch_board_iosection_addr()` 支持的编号
 *         0～9（nor-flash、GIC、uart0、vminfo、frame-buffer 与四个
 *         virtio MMIO 设备）
 */
uint32_t arch_board_iosection_count(void)
{
    return 10;
}

/**
 * @brief 按编号取得某个 IO 区间的物理基址
 *
 * @param[in] num 区间编号，合法范围 0～9：0 为 nor-flash，1 为 GIC，
 *                2 为 uart0，3 为 vminfo，4 为 simple_frame_buffer，
 *                5～9 依次为 virtio-net/blk/con/rpmsg/input
 *
 * @details 编号 1 给出的是 GIC 整体基址 `VIRT_V7_GIC`，distributor 与
 *          CPU 接口都落在同一 1MB 段内。调用方
 *          （`arch_mmu_v7.c` 等）会把返回值按 1MB 段对齐后建立设备映射。
 * @return 对应区间的物理基址（`VIRT_V7_*` 宏的值）
 * @note `num` 越界（含负数）时走 `default` 分支执行
 *       `for (;;) {}` 死循环，早期启动被永久挂死而不返回任何错误；
 *       其后的 `break` 永不可达。属代码现状，本批仅登记不改。
 * @note 编号与 `arch_board_iosection_count()` 的返回值 10 需人工保持一致，
 *       两处无编译期或运行期校验。
 */
physical_addr_t arch_board_iosection_addr(int num)
{
    physical_addr_t ret = 0;

    switch (num) {
        case 0:
            /* nor-flash */
            ret = VIRT_V7_NOR_FLASH;
            break;

        case 1:
            /* gic */
            ret = VIRT_V7_GIC;
            break;

        case 2:
            /* uart0 */
            ret = VIRT_V7_UART0;
            break;

        case 3:
            /* vminfo */
            ret = VIRT_V7_VMINFO;
            break;

        case 4:
            /* simple_frame_buffer */
            ret = VIRT_V7_SIMPLE_FRAME_BUFFER;
            break;

        case 5:
            /* virtio-net */
            ret = VIRT_V7_VIRTIO_NET;
            break;

        case 6:
            /* virtio-blk */
            ret = VIRT_V7_VIRTIO_BLK;
            break;

        case 7:
            /* virtio-con */
            ret = VIRT_V7_VIRTIO_CON;
            break;

        case 8:
            /* virtio-rpmsg */
            ret = VIRT_V7_VIRTIO_RPMSG;
            break;

        case 9:
            /* virtio-input */
            ret = VIRT_V7_VIRTIO_INPUT;
            break;

        default:
            for (;;) {
            }

            break;
    }

    return ret;
}

/**
 * @brief 取得本板中断控制器支持的中断源总数
 *
 * @details 直接返回 `arm_plat.h` 里的编译期常量，不访问任何 GIC 寄存器。
 * @return `NR_IRQS_VIRT_V7`（128），即本板约定的中断号总数
 * @note 既未按 `GIC_DIST_CTR` 探测硬件实际支持的中断源数，也未区分
 *       SGI/PPI（0～31）与 SPI；distributor 实现的中断源多于 128 时，
 *       调用方看到的上限仍然是 128。属代码现状，本批仅登记不改。
 */
uint32_t arch_board_pic_nr_irqs(void)
{
    return NR_IRQS_VIRT_V7;
}

/**
 * @brief 初始化板级 GIC 中断控制器
 *
 * @details 依次调用 `gic_dist_init(0, VIRT_V7_GIC_DIST, IRQ_VIRT_V7_GIC_START)`
 *          与 `gic_cpu_init(0, VIRT_V7_GIC_CPU)`，GIC 实例号固定为 0，
 *          任一步失败即中止并返回该错误码；两个基址分别记在被调函数的
 *          `gic_data[0].dist_base` 与 `.cpu_base` 中，后续
 *          `arch_board_pic_*` 系列接口都依赖这两项已被本函数填好。
 *          distributor 一侧：先清 `CTRL` 关闭 distributor，读
 *          `GIC_DIST_CTR` 得到中断上限，把 32 号以后的中断设为电平触发、
 *          目标掩码 0x01010101，从 0 号起给全部中断写优先级 0xa0，
 *          屏蔽全部中断后重新使能 distributor；CPU 接口一侧：
 *          写 `PRIMASK` 为 0xf0、`CTRL` 为使能位。
 * @note 被调 `gic_dist_init()` 把中断上限钳到 `max(1020, GIC_NR_IRQS)`，
 *       本板 `GIC_NR_IRQS`（= `NR_IRQS_VIRT_V7`）为 128，故实际生效的是
 *       架构上限 1020 而非平台上限。该行为位于
 *       `tests/common/basic/pic/gic.c`，本批仅登记不改。
 * @note 第三个参数只被被调函数用于推导中断号偏移
 *       `irq_offset = (irq_start - 1) & ~31`；本板
 *       `IRQ_VIRT_V7_GIC_START` 为 16，算得偏移 0，即板级中断号与 GIC
 *       INTID 一一对应。
 * @return 0 表示两步均成功；否则为 `gic_dist_init()` 或
 *         `gic_cpu_init()` 返回的错误码
 */
int arch_board_pic_init(void)
{
    int rc;

    /*
     * Initialize Generic Interrupt Controller
     */
    rc = gic_dist_init(0, VIRT_V7_GIC_DIST, IRQ_VIRT_V7_GIC_START);

    if (rc) {
        return rc;
    }

    rc = gic_cpu_init(0, VIRT_V7_GIC_CPU);

    if (rc) {
        return rc;
    }

    return 0;
}

/**
 * @brief 查询当前生效（挂起且未被屏蔽）的中断号
 *
 * @details 薄封装，转发到 `gic_active_irq(0)`，后者读取 GIC CPU 接口的
 *          `INTACK` 寄存器（该读取本身即完成硬件应答）并叠加
 *          `gic_dist_init()` 记下的中断号偏移；本板该偏移为 0，故返回值
 *          就是 GIC INTID。
 * @return 当前中断号；GIC 实例号非法时被调函数返回 `-1`，经 `uint32_t`
 *         返回类型后调用方看到的是 `0xffffffff`。
 * @note 用无符号返回值承载错误码，调用方需自行识别 `0xffffffff`。本文件
 *       固定传入实例号 0，实践中不会走到该分支。
 */
uint32_t arch_board_pic_active_irq(void)
{
    return gic_active_irq(0);
}

/**
 * @brief 应答（ack）指定中断
 *
 * @param[in] irq 待应答的中断号；未使用
 *
 * @details GIC 没有独立的 ack 阶段——读取 `INTACK`（见
 *          `arch_board_pic_active_irq()`）就已完成应答，因此本函数是空操作。
 * @return 固定返回 0
 */
int arch_board_pic_ack_irq(uint32_t irq)
{
    return 0;
}

/**
 * @brief 结束指定中断的处理（EOI）
 *
 * @param[in] irq 已完成处理的中断号（本板全局中断号）
 *
 * @details 薄封装，转发到 `gic_eoi_irq(0, irq)`，由其写 CPU 接口的
 *          `CPU_EOI` 寄存器，并写入 `irq - irq_offset`（本板偏移为 0，
 *          即直接写中断号）。
 * @return 成功返回 0；GIC 实例号非法、或 `irq` 小于记下的中断号偏移时
 *         返回被调函数给出的 `-1`（本板偏移为 0，故后一条件永不成立）
 */
int arch_board_pic_eoi_irq(uint32_t irq)
{
    return gic_eoi_irq(0, irq);
}

/**
 * @brief 屏蔽指定中断
 *
 * @param[in] irq 待屏蔽的中断号（本板全局中断号）
 *
 * @details 薄封装，转发到 `gic_mask(0, irq)`，由其写 distributor 的
 *          `ENABLE_CLEAR` 寄存器，位图为 `1 << (irq % 32)`、寄存器下标为
 *          `(irq - irq_offset) / 32`。
 * @return 成功返回 0；GIC 实例号非法、或 `irq` 小于记下的中断号偏移时
 *         返回被调函数给出的 `-1`（本板偏移为 0，故后一条件永不成立）
 * @note 被调 `gic_mask()` 算位图用带偏移的 `irq`、算寄存器下标用减去偏移
 *       后的 `gic_irq`；本板 `irq_offset` 为 0 因而两者一致、行为正确，
 *       一旦某平台给出偏移非 0 的 `irq_start`，屏蔽位就会落到错误中断上。
 *       隐患位于 `tests/common/basic/pic/gic.c`，本批仅登记不改。
 */
int arch_board_pic_mask(uint32_t irq)
{
    return gic_mask(0, irq);
}

/**
 * @brief 解除对指定中断的屏蔽
 *
 * @param[in] irq 待使能的中断号（本板全局中断号）
 *
 * @details 薄封装，转发到 `gic_unmask(0, irq)`，由其写 distributor 的
 *          `ENABLE_SET` 寄存器。
 * @return 成功返回 0；GIC 实例号非法、或 `irq` 小于记下的中断号偏移时
 *         返回被调函数给出的 `-1`（本板偏移为 0，故后一条件永不成立）
 * @note 位图与寄存器下标的算法与 `gic_mask()` 存在同样的偏移不一致隐患
 *       （见 `arch_board_pic_mask()` 的说明），隐患位于
 *       `tests/common/basic/pic/gic.c`，本批仅登记不改。
 */
int arch_board_pic_unmask(uint32_t irq)
{
    return gic_unmask(0, irq);
}

/**
 * @brief 使能板级周期时钟
 *
 * @details 薄封装，转发到 `generic_timer_enable()`，其置位虚拟定时器控制
 *          寄存器的使能位并清掉中断屏蔽位（`CNTV_CTL`）。
 */
void arch_board_timer_enable(void)
{
    return generic_timer_enable();
}

/**
 * @brief 关闭板级周期时钟
 *
 * @details 薄封装，转发到 `generic_timer_disable()`，清掉虚拟定时器控制
 *          寄存器的使能位。
 */
void arch_board_timer_disable(void)
{
    return generic_timer_disable();
}

/**
 * @brief 取得时钟中断累计次数
 *
 * @details 薄封装，转发到 `generic_timer_irqcount()`。
 * @return 自时钟初始化以来已处理节拍数
 */
uint64_t arch_board_timer_irqcount(void)
{
    return generic_timer_irqcount();
}

/**
 * @brief 取得时钟节拍的实测平均间隔
 *
 * @details 薄封装，转发到 `generic_timer_irqdelay()`：被调驱动的中断处理
 *          函数每累计 128 次节拍，就用 `(本次时间戳 - 窗口起点时间戳) >> 7`
 *          刷新一次该值，也就是最近 128 个节拍的算术平均间隔，可用来观察
 *          节拍是否漂移。
 * @return 最近 128 次节拍的间隔均值，单位与 `arch_board_timer_timestamp()`
 *         一致（纳秒）；尚未跑满第一个 128 次窗口时为 0
 * @note 该值并不是"相对理想节拍的欠账"：被调函数既没减去初始装载的 `usecs`
 *       周期，也没累计误差，只是平均周期。名称与语义不符，缺陷位于
 *       `tests/common/basic/timer/generic_timer.c`，本批仅登记不改。
 */
uint64_t arch_board_timer_irqdelay(void)
{
    return generic_timer_irqdelay();
}

/**
 * @brief 取得板级时钟的当前时间戳
 *
 * @details 薄封装，转发到 `generic_timer_timestamp()`，即虚拟计数器
 *          `CNTVCT` 经乘移位换算后的值。
 * @return 以纳秒为单位的时间戳
 */
uint64_t arch_board_timer_timestamp(void)
{
    return generic_timer_timestamp();
}

/**
 * @brief 修改时钟节拍周期
 *
 * @param[in] usecs 新的节拍周期，单位微秒
 *
 * @details 薄封装，转发到 `generic_timer_change_period()`：用
 *          `timer_freq / 1000000` 乘以 `usecs` 得到新的周期 ticks，并立即
 *          写入 `CNTV_TVAL`，因此改周期会当场重置当前倒计时而不是等下一拍
 *          才生效。
 * @note 频率先做整数除法再乘 `usecs`，`timer_freq` 不是 1000000 的整数倍时
 *       会截断（例如 62.5MHz 记作 62），换算出的节拍随之偏离标称值。
 *       属代码现状，本批仅登记不改。
 */
void arch_board_timer_change_period(uint32_t usecs)
{
    return generic_timer_change_period(usecs);
}

/**
 * @brief 初始化板级周期时钟
 *
 * @param[in] usecs 期望的节拍周期，单位微秒
 *
 * @details 薄封装，转发到
 *          `generic_timer_init(usecs, IRQ_VIRT_V7_VIRT_TIMER)`：频率取自
 *          `CNTFRQ`（为 0 时被调函数退回假定 100MHz），换算周期后注册
 *          虚拟定时器中断（`IRQ_VIRT_V7_VIRT_TIMER`，即 27）的处理函数并
 *          装载 `CNTV_TVAL`，初始化后中断处于屏蔽态，须由
 *          `arch_board_timer_enable()` 打开。
 * @return 恒为 0：被调 `generic_timer_init()` 没有失败路径，其内部
 *         `basic_irq_register()` 又无返回值，因此定时器频率或中断注册出现
 *         问题时本接口也无法向上层报错。属代码现状，本批仅登记不改。
 */
int arch_board_timer_init(uint32_t usecs)
{
    return generic_timer_init(usecs, IRQ_VIRT_V7_VIRT_TIMER);
}

/**
 * @brief 初始化早期控制台串口
 *
 * @details 调用 `pl01x_init(VIRT_V7_UART0, PL01X_TYPE_1, 115200, 24000000)`：
 *          基址取 `VIRT_V7_UART0`（`0x09000000`），型号按 PL011
 *          （`PL01X_TYPE_1`）处理，波特率 115200，输入时钟 24MHz。
 * @return 固定返回 0：`pl01x_init()` 无返回值，串口无法初始化时本接口
 *         也无法向上报告失败。属代码现状，本批仅登记不改。
 */
int arch_board_serial_init(void)
{
    pl01x_init(VIRT_V7_UART0, PL01X_TYPE_1, 115200, 24000000);

    return 0;
}

/**
 * @brief 向控制台输出一个字符
 *
 * @param[in] ch 待发送字符
 *
 * @details 遇到 `\n` 时先补发一个 `\r`，实现换行到 CRLF 的转换；随后
 *          发送原始字符。基址与型号与 `arch_board_serial_init()` 保持一致
 *          （`VIRT_V7_UART0`，`PL01X_TYPE_1`）。
 */
void arch_board_serial_putc(char ch)
{
    if (ch == '\n') {
        pl01x_putc(VIRT_V7_UART0, PL01X_TYPE_1, '\r');
    }

    pl01x_putc(VIRT_V7_UART0, PL01X_TYPE_1, ch);
}

/**
 * @brief 查询控制台是否有字符可读
 *
 * @details 薄封装，转发到 `pl01x_can_getc(VIRT_V7_UART0, PL01X_TYPE_1)`。
 * @return `true` 表示接收 FIFO 非空，`false` 表示暂无输入
 */
bool arch_board_serial_can_getc(void)
{
    return pl01x_can_getc(VIRT_V7_UART0, PL01X_TYPE_1);
}

/**
 * @brief 从控制台阻塞读取一个字符并回显
 *
 * @details 经 `pl01x_getc(VIRT_V7_UART0, PL01X_TYPE_1)` 取字符，把终端
 *          回车 `\r` 统一转换为 `\n`，随后调用 `arch_board_serial_putc()`
 *          回显（因此回车会显示为 CRLF）。
 * @return 规整并回显后的字符；无输入时被调函数会忙等直到数据可读
 * @note 被调 `pl01x_getc()` 用同一个 `char` 同时承载数据与错误：读到帧错误
 *       等硬件错误时它返回 `-1`，落到 `char` 后成为 `0xFF`，本函数识别不了
 *       这种错误，仍会把它当普通字符回显并返回。缺陷位于
 *       `tests/common/basic/serial/pl01x.c`，本批仅登记不改。
 * @note `pl01x_getc()`、`pl01x_putc()`、`pl01x_can_getc()` 三个被调函数都
 *       完全不使用 `type` 形参（PL010 与 PL011 的 `DR`/`FR` 偏移相同），
 *       故此处传 `PL01X_TYPE_1` 只影响 `pl01x_init()` 的分支选择。
 */
char arch_board_serial_getc(void)
{
    char ch = pl01x_getc(VIRT_V7_UART0, PL01X_TYPE_1);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ch == '\r') {
        ch = '\n';
    }

    arch_board_serial_putc(ch);
    return ch;
}
