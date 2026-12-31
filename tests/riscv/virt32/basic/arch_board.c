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
 * @file arch_board.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief QEMU riscv32 `virt` 机型的 basic 测试镜像板级实现
 *
 * @details 为 32 位 RISC-V virt 平台的最小（basic）测试镜像提供
 *          `arch_board.h` 约定的板级回调：复位与早期初始化直接走 SBI
 *          （`sbi_reset()`/`sbi_init()`）；早期控制台由 8250 UART
 *          （`VIRT_UART0`）的收/发/查询接口封装而成；中断控制器与时钟
 *          分别转发到 `riscv_intc_*()` 与 `riscv_timer_*()`；RAM 起始地址、
 *          容量与启动延迟从 `VIRT_VMINFO` 指向的 vminfo 共享页读取；
 *          `arch_board_fdt_fixup()` 按 vCPU 数目重建 guest 设备树的
 *          `/cpus` 与各 CPU 的 `interrupt-controller` 子节点，回填 PLIC 的
 *          `interrupts-extended`，并追加 simple-frame-buffer 节点的修复。
 *          本文件的内存映射常量集中在 `VIRT_*` 与 `IRQ_VIRT_*` 两组宏中。
 *          源码与 virt64 版本逐行等价：去掉注释后两份代码只差
 *          `arch_board_name()` 返回的板名（另有一处空行的排版差别）；
 *          guest 的 `mmu-type` 等随编译宏 `__riscv_xlen` 变化，
 *          rv32 构建下取 `riscv,sv32`，本地中断控制器的中断号总数
 *          （`riscv_intc_nr_irqs()`）也随 `__riscv_xlen` 取 32。
 */

#include <arch_board.h>
#include <arch_sbi.h>
#include <arch_types.h>
#include <basic_heap.h>
#include <basic_stdio.h>
#include <basic_string.h>
#include <display/simple_frame_buffer.h>
#include <libfdt/libfdt.h>
#include <pic/riscv_intc.h>
#include <serial/uart8250.h>
#include <sys/vminfo.h>
#include <timer/riscv_timer.h>

/** @name QEMU virt 机型的物理内存映射（guest 视角）
 *  @{ */
#define VIRT_NOR_FLASH           (0x00000000) /**< NOR Flash 基址（片选 0 起点） */
#define VIRT_NOR_FLASH_SIZE      (0x02000000) /**< NOR Flash 容量 32MB（本文件未引用） */
#define VIRT_PLIC                (0x0c000000) /**< PLIC 平台级中断控制器基址 */
#define VIRT_PLIC_SIZE           (0x04000000) /**< PLIC 映射容量 64MB（本文件未引用） */
#define VIRT_UART0               (0x10000000) /**< 8250 UART0 基址，早期控制台所用 */
#define VIRT_VMINFO              (0x10001000) /**< vminfo 共享信息页基址 */
#define VIRT_SIMPLE_FRAME_BUFFER (0x10002000) /**< simple-frame-buffer 显示基址 */
#define VIRT_GOLDFISH_RTC        (0x10003000) /**< Goldfish RTC 基址（本文件未引用） */
#define VIRT_VIRTIO_NET          (0x20000000) /**< virtio-net MMIO 寄存器基址 */
#define VIRT_VIRTIO_NET_SIZE     (0x00001000) /**< virtio-net 映射容量（本文件未引用） */
#define VIRT_VIRTIO_BLK          (0x20001000) /**< virtio-blk MMIO 寄存器基址 */
#define VIRT_VIRTIO_BLK_SIZE     (0x00001000) /**< virtio-blk 映射容量（本文件未引用） */
#define VIRT_VIRTIO_CON          (0x20002000) /**< virtio-console MMIO 寄存器基址 */
#define VIRT_VIRTIO_CON_SIZE     (0x00001000) /**< virtio-console 映射容量（本文件未引用） */
#define VIRT_VIRTIO_RPMSG        (0x20003000) /**< virtio-rpmsg MMIO 寄存器基址 */
#define VIRT_VIRTIO_RPMSG_SIZE   (0x00001000) /**< virtio-rpmsg 映射容量（本文件未引用） */
#define VIRT_VIRTIO_INPUT        (0x20004000) /**< virtio-input MMIO 寄存器基址 */
#define VIRT_VIRTIO_INPUT_SIZE   (0x00001000) /**< virtio-input 映射容量（本文件未引用） */
#define VIRT_PCI                 (0x30000000) /**< PCIe 窗口基址（本文件未引用） */
#define VIRT_PCI_SIZE            (0x20000000) /**< PCIe 窗口容量（本文件未引用） */
#define VIRT_RAM0                (0x80000000) /**< RAM bank0 基址（本文件未引用，实际取 vminfo） */
#define VIRT_RAM0_SIZE           (0x06000000) /**< RAM bank0 容量（本文件未引用，实际取 vminfo） */

/*
 * Interrupts.
 */
#define IRQ_VIRT_UART0           10 /**< UART0 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_GOLDFISH_RTC    11 /**< Goldfish RTC 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_VIRTIO_NET      1  /**< virtio-net 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_VIRTIO_BLK      2  /**< virtio-blk 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_VIRTIO_CON      3  /**< virtio-console 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_VIRTIO_RPMSG    4  /**< virtio-rpmsg 的 PLIC 中断号（本文件未引用） */
#define IRQ_VIRT_VIRTIO_INPUT    5  /**< virtio-input 的 PLIC 中断号（本文件未引用） */

#define VIRT_PLIC_NUM_SOURCES    127 /**< PLIC 中断源总数（本文件未引用） */
#define VIRT_PLIC_NUM_PRIORITIES 7   /**< PLIC 中断优先级级数（本文件未引用） */
/**@}*/

/**
 * @brief 复位整个平台（basic 测试镜像的板级复位入口）
 *
 * @details 直接转发到 `sbi_reset()`：固件支持 SBI SRST 扩展且规范版本
 *          不是 0.1 时，用 `SBI_EXT_SRST_RESET` 请求冷重启
 *          （`SBI_SRST_RESET_TYPE_COLD_REBOOT`）；否则退回
 *          `SBI_EXT_0_1_SHUTDOWN` 调用。
 * @note 回退分支执行的是 SBI 0.1 的 shutdown（关机），与"复位"的语义
 *       并不等价：在不支持 SRST 扩展的固件上，本机只会关机而不会重启。
 *       属代码现状，本批仅登记不改。
 * @note `sbi_reset()` 若因固件不支持而返回，本函数会继续返回给调用者，
 *       不做任何回退处理（例如陷入死循环）；调用方 `basic_cmd_reset()`
 *       自身另有 `for (;;)` 兜底。属代码现状，本批仅登记不改。
 */
void arch_board_reset(void)
{
    sbi_reset();
}

/**
 * @brief 板级早期初始化
 *
 * @details 只做一件事：调用 `sbi_init()`。后者用
 *          `sbi_get_spec_version()` 取回并缓存 SBI 规范版本（返回值不大于
 *          0 时保留默认值），再打印规范版本与非 0.1 版固件的实现 ID/版本；
 *          具体扩展是各调用点通过 `sbi_probe_extension()` 惰性探测的，
 *          此处的 `sbi_init()` 也从不打印失败或返回错误。
 */
void arch_board_init(void)
{
    sbi_init();
}

/**
 * @brief 返回板名
 *
 * @return 指向静态字符串字面量 `"RISC-V Virt32"` 的指针
 * @note 返回值来自只读的字符串字面量却声明为非 `const char *`，调用方不得改写。
 */
char *arch_board_name(void)
{
    return "RISC-V Virt32";
}

/**
 * @brief 取得 guest 可用 RAM 的起始物理地址
 *
 * @details 从 `VIRT_VMINFO` 指向的 vminfo 共享页读取 bank 0 的基址，
 *          因此结果取决于运行时 vminfo 内容而非编译期的 `VIRT_RAM0`。
 * @return bank 0 的 RAM 起始地址（`vminfo_ram_base()` 的返回值）
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 */
physical_addr_t arch_board_ram_start(void)
{
    return vminfo_ram_base(VIRT_VMINFO, 0);
}

/**
 * @brief 取得 guest 可用 RAM 的容量
 *
 * @details 从 `VIRT_VMINFO` 指向的 vminfo 共享页读取 bank 0 的大小，
 *          因此结果取决于运行时 vminfo 内容而非编译期的 `VIRT_RAM0_SIZE`。
 * @return bank 0 的 RAM 容量（`vminfo_ram_size()` 的返回值）
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 */
physical_size_t arch_board_ram_size(void)
{
    return vminfo_ram_size(VIRT_VMINFO, 0);
}

/**
 * @brief 填充 Linux 内核的默认命令行
 *
 * @param[out] cmdline    输出缓冲区，被写入固定字符串
 *                        `root=/dev/ram rw console=ttyS0,115200 earlycon=uart8250,mmio,0x10000000`
 * @param[in]  cmdline_sz 缓冲区字节数；未使用
 *
 * @details 用 `basic_strcpy()` 直接拷贝固定串，其中 `0x10000000` 与
 *          `VIRT_UART0` 的基址一致（此处以字面量书写，未引用宏）。
 * @note `cmdline_sz` 完全被忽略，也没有 `cmdline` 的非空检查：固定串
 *       长度 71 字节（含结尾 NUL 共 72 字节），调用方给出的缓冲区小于该
 *       长度时会发生越界写。属代码现状，本批仅登记不改。
 */
void arch_board_linux_default_cmdline(char *cmdline, uint32_t cmdline_sz)
{
    basic_strcpy(
        cmdline, "root=/dev/ram rw console=ttyS0,115200 "
                 "earlycon=uart8250,mmio,0x10000000");
}

/**
 * @brief 按 vminfo 的 vCPU 数目修复 guest 设备树
 *
 * @param[in,out] fdt_addr 已解压到内存中的设备树 blob 起始地址；节点与
 *                         属性就地写入该 blob
 *
 * @details 处理顺序为：
 *          1. 由 `VIRT_VMINFO` 读出 timebase 频率与 vCPU 数，并按
 *             `sizeof(uint32_t) * 4 * vcpu_count` 用 `basic_malloc()` 申请
 *             fdt 单元缓冲 `vals`；
 *          2. 定位 `/cpus`，写入 `timebase-frequency` 单细胞属性；
 *          3. 逐个 vCPU 创建 `/cpus/cpu@i`，依次写入 `device_type`（cpu）、
 *             `compatible`（riscv）、`reg`（i）、`mmu-type`（由
 *             `__riscv_xlen` 选择：rv32 构建下为 `riscv,sv32`，
 *             rv64 构建下为 `riscv,sv48`）、`riscv,isa`（由
 *             `sbi_xvisor_isa_string()` 现场取得，rv32 下以 `rv32` 开头）
 *             与 `status`（okay）；
 *          4. 在每个 cpu 节点下创建 `interrupt-controller` 子节点，写入
 *             `compatible`（riscv,cpu-intc）、空的 `interrupt-controller`
 *             属性、`#interrupt-cells`（1）以及取值为 `100 + i` 的
 *             `phandle`/`linux,phandle`；
 *          5. 第二轮循环把 `vals` 填成每 vCPU 四单元的对偶
 *             （`100+i`, `0xffffffff`, `100+i`, `9`），作为 PLIC 的
 *             `interrupts-extended`；
 *          6. 用 `fdt_node_offset_by_compatible()` 查找兼容串
 *             `riscv,plic0` 并写入上述属性；
 *          7. 最后调用 `simple_frame_buffer_fdt_fixup()` 修复
 *             `VIRT_SIMPLE_FRAME_BUFFER` 对应的显示节点。
 * @note 任一步骤失败即 `return`，此前已写入的修改不会回滚，最终得到的
 *       是一份半成品设备树。属代码现状，本批仅登记不改。
 * @note `vals` 由 `basic_malloc()` 分配且从未释放：正常返回、`plic_offset`
 *       无效以及所有出错分支都会泄漏这块内存。属代码现状，本批仅登记不改。
 * @note PLIC 节点查找失败（`plic_offset < 0`）时静默返回，既不打印错误也
 *       跳过了第 7 步的 frame-buffer 修复。属代码现状，本批仅登记不改。
 * @note `100 + i` 的 phandle 基址、`0xffffffff` 与中断号 `9`
 *       （RISC-V 外部中断）均为硬编码魔数，假定 guest 设备树不会占用这些
 *       phandle；`fdt_node_offset_by_compatible()` 只返回第一个匹配节点，
 *       存在多个 PLIC 实例时仅修复其一。
 * @note `timebase-frequency` 用 `uint32_t` 承载 `uint64_t` 的
 *       `vminfo_clocksource_freq()` 结果，超过 4GHz 时静默截断；
 *       `sbi_xvisor_isa_string()` 的返回值（写入长度）被忽略，且它在每个
 *       vCPU 循环体内被重复调用一次。
 * @note `vcpu_count` 为 0 时会以 `basic_malloc(0)` 的结果决定是否继续，
 *       后续 `for` 循环体不执行但仍会写入 `timebase-frequency`。
 * @note 节点名由 `basic_sprintf(name, "cpu@%d", i)` 生成，`i` 是
 *       `uint32_t` 却用有符号 `%d` 输出；vCPU 数不超过 2^31 时结果正确，
 *       形式上属格式符与实参类型不符。局部缓冲 `name[64]`/`isa[256]`
 *       也未做长度校验（`sbi_xvisor_isa_string()` 传入的是 `sizeof(isa)`，
 *       而 `basic_sprintf()` 无边界参数）。属代码现状，本批仅登记不改。
 */
void arch_board_fdt_fixup(void *fdt_addr)
{
    uint32_t i, *vals;
    char     name[64], isa[256];
    int      ret, cpus_offset, cpu_offset, intc_offset, plic_offset;
    uint32_t timebase_freq = (uint32_t)vminfo_clocksource_freq(VIRT_VMINFO);
    uint32_t vcpu_count    = vminfo_vcpu_count(VIRT_VMINFO);

    vals                   = basic_malloc(sizeof(uint32_t) * 4 * vcpu_count);

    if (!vals) {
        basic_printf("Failed to allocate cells\n");
        return;
    }

    cpus_offset = fdt_path_offset(fdt_addr, "/cpus");

    if (cpus_offset < 0) {
        basic_printf("Failed to find /cpus DT node\n");
        return;
    }

    vals[0] = cpu_to_fdt32(timebase_freq);
    ret     = fdt_setprop(fdt_addr, cpus_offset, "timebase-frequency", vals, sizeof(uint32_t));

    if (ret < 0) {
        basic_printf(
            "Failed to set %s property of /cpus "
            "DT node\n",
            "timebase-frequency");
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

        ret = fdt_setprop_string(fdt_addr, cpu_offset, "compatible", "riscv");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "compatible", name);
            return;
        }

        vals[0] = cpu_to_fdt32(i);
        ret     = fdt_setprop(fdt_addr, cpu_offset, "reg", vals, sizeof(uint32_t));

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "reg", name);
            return;
        }

        ret = fdt_setprop_string(
            fdt_addr, cpu_offset,
#if __riscv_xlen == 64
            "mmu-type", "riscv,sv48");
#elif __riscv_xlen == 32
            "mmu-type", "riscv,sv32");
#else
#error "Unexpected __riscv_xlen"
#endif

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "mmu-type", name);
            return;
        }

        sbi_xvisor_isa_string(isa, sizeof(isa));
        ret = fdt_setprop_string(fdt_addr, cpu_offset, "riscv,isa", isa);

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "riscv,isa", name);
            return;
        }

        ret = fdt_setprop_string(fdt_addr, cpu_offset, "status", "okay");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of /cpus/%s "
                "DT node\n",
                "status", name);
            return;
        }

        intc_offset = fdt_add_subnode(fdt_addr, cpu_offset, "interrupt-controller");

        if (intc_offset < 0) {
            basic_printf(
                "Failed to add "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                name);
            return;
        }

        ret = fdt_setprop_string(fdt_addr, intc_offset, "compatible", "riscv,cpu-intc");

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                "compatible", name);
            return;
        }

        ret = fdt_setprop(fdt_addr, intc_offset, "interrupt-controller", NULL, 0);

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                "interrupt-controller", name);
            return;
        }

        vals[0] = cpu_to_fdt32(1);
        ret     = fdt_setprop(fdt_addr, intc_offset, "#interrupt-cells", vals, sizeof(uint32_t));

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                "#interrupt-cells", name);
            return;
        }

        vals[0] = cpu_to_fdt32(100 + i);
        ret     = fdt_setprop(fdt_addr, intc_offset, "phandle", vals, sizeof(uint32_t));

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                "phandle", name);
            return;
        }

        vals[0] = cpu_to_fdt32(100 + i);
        ret     = fdt_setprop(fdt_addr, intc_offset, "linux,phandle", vals, sizeof(uint32_t));

        if (ret < 0) {
            basic_printf(
                "Failed to set %s property of "
                "/cpus/%s/interrupt-controller "
                "DT node\n",
                "linux,phandle", name);
            return;
        }
    }

    for (i = 0; i < vcpu_count; i++) {
        vals[i * 4 + 0] = cpu_to_fdt32(100 + i);
        vals[i * 4 + 1] = cpu_to_fdt32(0xffffffff);
        vals[i * 4 + 2] = cpu_to_fdt32(100 + i);
        vals[i * 4 + 3] = cpu_to_fdt32(9);
    }

    plic_offset = fdt_node_offset_by_compatible(fdt_addr, -1, "riscv,plic0");

    if (plic_offset < 0) {
        return;
    }

    ret = fdt_setprop(fdt_addr, plic_offset, "interrupts-extended", vals, sizeof(uint32_t) * 4 * vcpu_count);

    if (ret < 0) {
        basic_printf(
            "Failed to set %s property of PLIC "
            "DT node\n",
            "interrupts-extended");
        return;
    }

    simple_frame_buffer_fdt_fixup(VIRT_SIMPLE_FRAME_BUFFER, fdt_addr);
}

/**
 * @brief 取得 autoexec 自动运行脚本所在地址
 *
 * @return `VIRT_NOR_FLASH + 0xFF000`，即 NOR Flash 起始处往后 0xFF000
 *         字节（1MB 扇区结束前 4KB）
 * @note 该偏移假设 NOR Flash 至少可读到此范围，未做容量校验。
 */
physical_addr_t arch_board_autoexec_addr(void)
{
    return VIRT_NOR_FLASH + 0xFF000;
}

/**
 * @brief 取得启动延迟时间
 *
 * @details 从 `VIRT_VMINFO` 指向的 vminfo 共享页的 boot delay 字段
 *          （偏移 0x10）读取。
 * @return autoboot 倒计时的秒数；调用方 `basic_main()` 每轮忙等 10 亿纳秒
 *         后自减一次，并在取值恰为 0xffffffff 时打印 "autoboot: disabled"
 *         而不等待
 * @note 本函数不校验 vminfo 页的 magic/vendor，共享页无效时返回的是未定义
 *       内容而非错误码。
 */
uint32_t arch_board_boot_delay(void)
{
    return vminfo_boot_delay(VIRT_VMINFO);
}

/**
 * @brief 取得需要映射的 IO 区间（iosection）个数
 *
 * @return 固定 10，对应 `arch_board_iosection_addr()` 支持的编号
 *         0～9（nor-flash、PLIC、uart0、vminfo、frame-buffer 与四个
 *         virtio MMIO 设备）
 */
uint32_t arch_board_iosection_count(void)
{
    return 10;
}

/**
 * @brief 按编号取得某个 IO 区间的物理基址
 *
 * @param[in] num 区间编号，合法范围 0～9：0 为 nor-flash，1 为 PLIC，
 *                2 为 uart0，3 为 vminfo，4 为 simple_frame_buffer，
 *                5～9 依次为 virtio-net/blk/con/rpmsg/input
 *
 * @return 对应区间的物理基址（`VIRT_*` 宏的值）
 * @note `num` 越界（含负数）时走 `default` 分支执行
 *       `for (;;) {}` 死循环，进程/核心被永久挂死而不返回任何错误；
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
            ret = VIRT_NOR_FLASH;
            break;

        case 1:
            /* PLIC */
            ret = VIRT_PLIC;
            break;

        case 2:
            /* uart0 */
            ret = VIRT_UART0;
            break;

        case 3:
            /* vminfo */
            ret = VIRT_VMINFO;
            break;

        case 4:
            /* simple_frame_buffer */
            ret = VIRT_SIMPLE_FRAME_BUFFER;
            break;

        case 5:
            /* virtio-net */
            ret = VIRT_VIRTIO_NET;
            break;

        case 6:
            /* virtio-blk */
            ret = VIRT_VIRTIO_BLK;
            break;

        case 7:
            /* virtio-con */
            ret = VIRT_VIRTIO_CON;
            break;

        case 8:
            /* virtio-rpmsg */
            ret = VIRT_VIRTIO_RPMSG;
            break;

        case 9:
            /* virtio-input */
            ret = VIRT_VIRTIO_INPUT;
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
 * @details 薄封装，转发到 `riscv_intc_nr_irqs()`。RISC-V 本地中断控制器的
 *          中断向量数等于寄存器位宽，故 rv32 构建（`__riscv_xlen` 为 32）
 *          返回 32。
 * @return 中断号总数（等于 `__riscv_xlen`）
 */
uint32_t arch_board_pic_nr_irqs(void)
{
    return riscv_intc_nr_irqs();
}

/**
 * @brief 初始化本板的中断控制器
 *
 * @details 薄封装，转发到 `riscv_intc_init()`：它把 `sie`（中断使能）与
 *          `sip`（中断挂起）两个 CSR 整体写 0，即屏蔽并清空本地中断状态，
 *          不触碰 PLIC 的 MMIO 寄存器。
 * @return 恒为 0：被调函数没有失败路径，也不探测 PLIC
 * @note PLIC（`VIRT_PLIC` = 0x0c000000）在本文件中只出现在 io 段表中，
 *       没有任何使能/优先级/阈值配置代码，平台级中断的屏蔽完全依赖
 *       `sie` 的 SEIE 位与固件默认值。属代码现状，本批仅登记不改。
 */
int arch_board_pic_init(void)
{
    return riscv_intc_init();
}

/**
 * @brief 查询当前生效（挂起且未被屏蔽）的中断号
 *
 * @details 薄封装，转发到 `riscv_intc_active_irq()`，后者从 `scause` CSR
 *          取当前异常原因。
 * @return 当前中断号；`scause` 不是中断（即无中断异常）时被调函数返回
 *         `-1`，经 `uint32_t` 返回类型后调用方看到的是 `0xffffffff`。
 * @note 用无符号返回值承载错误码，调用方需自行识别 `0xffffffff`。
 */
uint32_t arch_board_pic_active_irq(void)
{
    return riscv_intc_active_irq();
}

/**
 * @brief 应答（ack）指定中断
 *
 * @param[in] irq 待应答的中断号，须小于 `__riscv_xlen`
 *
 * @details 薄封装，转发到 `riscv_intc_ack_irq()`。该被调函数只做范围检查、
 *          不触碰任何 CSR，因此 ack 在 RISC-V 本地中断控制器上没有实际动作。
 * @return 中断号合法时 0，越界时为被调函数返回的 `-1`
 */
int arch_board_pic_ack_irq(uint32_t irq)
{
    return riscv_intc_ack_irq(irq);
}

/**
 * @brief 结束指定中断的处理（EOI）
 *
 * @param[in] irq 已完成处理的中断号，须小于 `__riscv_xlen`
 *
 * @details 薄封装，转发到 `riscv_intc_eoi_irq()`，后者清除 `sip` CSR 中
 *          对应位以确认外部事件已被服务。
 * @return 成功返回 0；中断号越界返回被调函数给出的 `-1`
 */
int arch_board_pic_eoi_irq(uint32_t irq)
{
    return riscv_intc_eoi_irq(irq);
}

/**
 * @brief 屏蔽指定中断
 *
 * @param[in] irq 待屏蔽的中断号，须小于 `__riscv_xlen`
 *
 * @details 薄封装，转发到 `riscv_intc_mask()`，后者清除 `sie` CSR 中
 *          对应位。
 * @return 成功返回 0；中断号越界返回被调函数给出的 `-1`
 */
int arch_board_pic_mask(uint32_t irq)
{
    return riscv_intc_mask(irq);
}

/**
 * @brief 解除对指定中断的屏蔽
 *
 * @param[in] irq 待使能的中断号，须小于 `__riscv_xlen`
 *
 * @details 薄封装，转发到 `riscv_intc_unmask()`，后者置位 `sie` CSR 中
 *          对应位。
 * @return 成功返回 0；中断号越界返回被调函数给出的 `-1`
 */
int arch_board_pic_unmask(uint32_t irq)
{
    return riscv_intc_unmask(irq);
}

/**
 * @brief 使能板级周期时钟
 *
 * @details 薄封装，转发到 `riscv_timer_enable()`，后者先置位 `sie` 的
 *          `SIE_STIE`（软件定时器中断使能），再用
 *          `sbi_set_timer(rdtime + timer_period_ticks)` 装载下一次比较值
 *          （即首次装载或恢复节拍）。
 * @note 周期用的是内部变量 `timer_period_ticks`，本函数不读计数器当前值
 *       与上次比较值的差，因此连续调用两次会把下一次中断推到"从现在起
 *       一个周期"，节拍不会因此补偿。
 */
void arch_board_timer_enable(void)
{
    riscv_timer_enable();
}

/**
 * @brief 关闭板级周期时钟
 *
 * @details 薄封装，转发到 `riscv_timer_disable()`，后者清除 SBI 定时器并
 *          清掉 `sie` 中的软件定时器中断使能位。
 */
void arch_board_timer_disable(void)
{
    riscv_timer_disable();
}

/**
 * @brief 取得时钟中断累计次数
 *
 * @details 薄封装，转发到 `riscv_timer_irqcount()`，直接返回驱动里的静态
 *          计数变量 `timer_irq_count`。
 * @return 已处理的定时器节拍中断次数
 * @note 计数只在 `riscv_timer_irqhndl()` 中自增，`riscv_timer_init()`
 *       并不清零，故统计区间是从镜像装载（BSS 清零）起而非"自时钟初始化"
 *       起。属代码现状，本批仅登记不改。
 */
uint64_t arch_board_timer_irqcount(void)
{
    return riscv_timer_irqcount();
}

/**
 * @brief 取得时钟节拍的实测平均间隔
 *
 * @details 薄封装，转发到 `riscv_timer_irqdelay()`，返回驱动里的静态量
 *          `timer_irq_delay`：`riscv_timer_irqhndl()` 每累计 128 次中断才
 *          执行一次 `(本次时间戳 - 上次时间戳) >> 7`，即最近 128 个节拍的
 *          平均间隔。
 * @return 平均每个节拍的耗时，单位纳秒（时间戳由 `rdtime` 换算到 1e9
 *         计数得到，调用方 `basic_cmd_timer()` 也按 nsecs 打印）
 * @note 命名 `irqdelay`（延迟/欠账）与实现不符：它既不是相对理想节拍的
 *       偏差累计，也不是累计值，而是每 128 拍刷新一次的平均间隔；
 *       不足 128 拍时恒为 0。属代码现状，本批仅登记不改。
 */
uint64_t arch_board_timer_irqdelay(void)
{
    return riscv_timer_irqdelay();
}

/**
 * @brief 取得板级时钟的当前时间戳
 *
 * @details 薄封装，转发到 `riscv_timer_timestamp()`，即 `rdtime` 计数经
 *          乘移位换算后的值。
 * @return 以纳秒为单位的时间戳
 */
uint64_t arch_board_timer_timestamp(void)
{
    return riscv_timer_timestamp();
}

/**
 * @brief 修改时钟节拍周期
 *
 * @param[in] usecs 新的节拍周期，单位微秒
 *
 * @details 薄封装，转发到 `riscv_timer_change_period()`，只更新内部
 *          `timer_period_ticks`，需由后续节拍或 `arch_board_timer_enable()`
 *          装载才生效。
 */
void arch_board_timer_change_period(uint32_t usecs)
{
    riscv_timer_change_period(usecs);
}

/**
 * @brief 初始化板级周期时钟
 *
 * @param[in] usecs 期望的节拍周期，单位微秒
 *
 * @details 薄封装，转发到 `riscv_timer_init(usecs, 10000000)`：以固定
 *          10MHz 的频率换算周期 ticks 与时间戳乘移位系数，并注册
 *          `IRQ_S_TIMER` 的中断处理函数。
 * @note 频率 10MHz 为硬编码，与 `arch_board_fdt_fixup()` 写入 guest 设备树的
 *       `timebase-frequency`（取自 `vminfo_clocksource_freq()`）没有任何
 *       一致性保证；源码自身的 `TODO` 注释也承认这一做法。属代码现状，
 *       本批仅登记不改。
 * @note 被调函数的"频率为 0 则假定 10MHz"回退分支在本板不可达：传入的
 *       频率本身就是字面量 10000000。
 * @note `basic_irq_register()` 只在 `IRQ_S_TIMER` 小于 `PIC_NR_IRQS`
 *       （`arch_board_pic_nr_irqs()` 与 `MAX_NR_IRQS` 取小）时才登记处理
 *       函数并调用 `arch_board_pic_unmask()`，越界时静默丢弃且不报错。
 * @return 恒为 0：`riscv_timer_init()` 的三条路径都以 `return 0` 结束，
 *         调用方拿不到任何失败信息。属代码现状，本批仅登记不改。
 */
int arch_board_timer_init(uint32_t usecs)
{
    /*
     * TODO: RISC-V timer frequency should be same
     * as underlying host timer frequency. Instead
     * of hard-coding figure-out a better way.
     */
    return riscv_timer_init(usecs, 10000000);
}

/**
 * @brief 初始化早期控制台串口
 *
 * @details 调用 `uart8250_init(VIRT_UART0, 0, 1, 115200, 500000000)`：
 *          基址取 `VIRT_UART0`，寄存器地址步进 `reg_shift` 为 0、
 *          寄存器宽度 `reg_width` 为 1（即按字节访问的 QEMU virt 16550），
 *          波特率 115200，输入时钟 500MHz。
 * @return 固定返回 0：`uart8250_init()` 无返回值，串口无法初始化时本接口
 *         也无法向上报告失败。属代码现状，本批仅登记不改。
 * @note 波特率与输入时钟都以字面量写死，既不取自 `VIRT_UART0` 所在的
 *       设备树也不取自 vminfo 的 clockchip 频率。被调函数把
 *       `input_clock / (16 * baudrate)` 存进 `uint16_t` 分频量：本板
 *       500000000 / 1843200 = 271，未溢出；但输入时钟超过约
 *       1.18GHz（16 * 115200 * 65535）时分频值会被静默截断。
 */
int arch_board_serial_init(void)
{
    uart8250_init(VIRT_UART0, 0, 1, 115200, 500000000);

    return 0;
}

/**
 * @brief 向控制台输出一个字符
 *
 * @param[in] ch 待发送字符
 *
 * @details 遇到 `\n` 时先补发一个 `\r`，实现换行到 CRLF 的转换；随后
 *          发送原始字符。基址与寄存器参数与 `arch_board_serial_init()`
 *          保持一致（`VIRT_UART0`，`reg_shift` 0，`reg_width` 1）。
 */
void arch_board_serial_putc(char ch)
{
    if (ch == '\n') {
        uart8250_putc(VIRT_UART0, 0, 1, '\r');
    }

    uart8250_putc(VIRT_UART0, 0, 1, ch);
}

/**
 * @brief 查询控制台是否有字符可读
 *
 * @details 薄封装，转发到 `uart8250_can_getc(VIRT_UART0, 0, 1)`。
 * @return `true` 表示接收数据非空，`false` 表示暂无输入
 */
bool arch_board_serial_can_getc(void)
{
    return uart8250_can_getc(VIRT_UART0, 0, 1);
}

/**
 * @brief 从控制台阻塞读取一个字符并回显
 *
 * @details 经 `uart8250_getc(VIRT_UART0, 0, 1)` 取字符，把终端回车 `\r`
 *          统一转换为 `\n`，随后调用 `arch_board_serial_putc()` 回显
 *          （因此回车会显示为 CRLF）。
 * @return 规整并回显后的字符；无输入时被调函数会忙等直到数据可读
 */
char arch_board_serial_getc(void)
{
    char ch = uart8250_getc(VIRT_UART0, 0, 1);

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
