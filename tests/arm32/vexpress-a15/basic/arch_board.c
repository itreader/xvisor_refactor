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
 * @file arch_board.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief VExpress-A15（Cortex-A15 MPCore）板的 basic 测试镜像板级实现
 *
 * @details 为 ARM vexpress-a15 物理/模型板（Cortex-A15 MPCore，ARMv7）的
 *          最小（basic）测试镜像提供 `arch_board.h` 约定的板级回调：复位
 *          走 V2M 系统寄存器（先清 `V2M_SYS_FLAGSCLR`、再写
 *          `V2M_SYS_CFGCTRL` 触发底板配置通路复位），早期初始化不做任何事；
 *          早期控制台由 PL011 UART（`CA15X4_UART_BASE`，即
 *          `V2M_UART0 = V2M_PA_CS3 + 0x90000`）的收/发/查询接口封装而成；
 *          中断控制器用 Cortex-A15 MPCore 内置 GIC
 *          （`A15_MPCORE_GIC_DIST`/`A15_MPCORE_GIC_CPU`，
 *          基址 `CT_CA15X4_MPIC`）；周期时钟用 ARM 通用定时器
 *          （`generic_timer_*`，中断号硬编码为 27）；RAM 起始地址、容量与
 *          启动延迟从 `V2M_VMINFO_BASE` 指向的 vminfo 共享页读取。
 *          与 virt-v7/virt-v8 版本不同，`arch_board_fdt_fixup()` 不改
 *          `/cpus`、也不修复 frame-buffer，而是在根节点下新建 `/virt`
 *          （`simple-bus`）并挂上四个 `virtio,mmio` 子设备；
 *          `arch_board_iosection_count()` 返回 20，编号 0～3 为
 *          sysregs/GIC/SP804 定时器/vminfo，编号 4～19 是片选 CS0 上每
 *          1MB 一段的 16 个连续段。
 * @note 本文件包含 `libfdt/fdt_support.h` 却未使用其中任何符号，也不像
 *       virt-* 版本那样包含 `display/simple_frame_buffer.h`。属代码现状，
 *       本批仅登记不改。
 */

#include <arch_board.h>
#include <arch_io.h>
#include <arch_types.h>
#include <arm_plat.h>
#include <basic_stdio.h>
#include <basic_string.h>
#include <libfdt/fdt_support.h>
#include <libfdt/libfdt.h>
#include <pic/gic.h>
#include <serial/pl01x.h>
#include <sys/vminfo.h>
#include <timer/generic_timer.h>

/**
 * @brief 复位整个平台（basic 测试镜像的板级复位入口）
 *
 * @details 三步 MMIO 写操作，全部指向 V2M 系统寄存器区
 *          （`V2M_SYSREGS = V2M_PA_CS3 + 0x00010000`）：
 *          1. `V2M_SYS_FLAGSCLR`（偏移 0x034）写 `~0x0`，一次性清掉全部
 *             32 个 `SYS_FLAGS` 标志位；
 *          2. `V2M_SYS_FLAGSSET`（偏移 0x030）写 `0x0`；
 *          3. `V2M_SYS_CFGCTRL`（偏移 0x0a4）写 `0xc0900000`，按
 *             `arm_plat.h` 的位域宏拆解即 `SYS_CFG_START`（bit31）+
 *             `SYS_CFG_WRITE`（bit30）+ `SYS_CFG_REBOOT`（功能号 9，
 *             由 `(9 << 20)` 落在 bit20～bit23），SITE
 *             （`SYS_CFG_SITE_*`，bit16 起）、STACK/POSITION
 *             （`SYS_CFG_STACK()`，bit12 起）与低 8 位参数字段全为 0，
 *             即请求底板 SysConfig 通路执行一次 REBOOT 重启。
 * @note 本板 `arm_plat.h` 另有语义相邻的 `SYS_CFG_RESET`（`(5 << 20)`），
 *       此处选用的是编号 9 的 `SYS_CFG_REBOOT`，两者并非同一功能号。
 * @note 第 2 步向 `SYS_FLAGSSET` 写 0 按“置位掩码”语义不产生任何效果，
 *       属于冗余写。属代码现状，本批仅登记不改。
 * @note 发出 `SYS_CFGCTRL` 后既不轮询 `V2M_SYS_CFGSTAT`（0x0a8）的完成/
 *       错误位，也不检查任何返回值；复位失败时函数直接返回给调用者，
 *       没有回退手段。属代码现状，本批仅登记不改。
 */
void arch_board_reset(void)
{
    arch_writel(~0x0, (void *)(V2M_SYS_FLAGSCLR));
    arch_writel(0x0, (void *)(V2M_SYS_FLAGSSET));
    arch_writel(0xc0900000, (void *)(V2M_SYS_CFGCTRL));
}

/**
 * @brief 板级早期初始化
 *
 * @details 空实现（函数体内只有 `Nothing to do` 注释）：vexpress-a15 的
 *          basic 镜像不需要板级前置动作，串口由 `basic_stdio_init()` 经
 *          `arch_board_serial_init()` 初始化，中断控制器由
 *          `basic_irq_setup()` 经 `arch_board_pic_init()` 初始化，时钟由
 *          `basic_init()` 在调用本函数之前先调 `arch_board_timer_init()`。
 */
void arch_board_init(void)
{
    /* Nothing to do */
}

/**
 * @brief 返回板名
 *
 * @return 指向静态字符串字面量 `"ARM VExpress-A15"` 的指针
 * @note 返回值来自只读的字符串字面量却声明为非 `const char *`，
 *       调用方不得改写。
 */
char *arch_board_name(void)
{
    return "ARM VExpress-A15";
}

/**
 * @brief 取得 guest 可用 RAM 的起始物理地址
 *
 * @details 从 `V2M_VMINFO_BASE` 指向的 vminfo 共享页读取 bank 0 的基址，
 *          因此结果取决于运行时 vminfo 内容而非板上的 DDR 物理布局。
 * @return bank 0 的 RAM 起始地址
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 * @note 外层的 `(physical_addr_t)` 转换是空操作：本架构
 *       `physical_addr_t` 即 `uint32_t`，与被调函数返回类型相同。
 */
physical_addr_t arch_board_ram_start(void)
{
    return (physical_addr_t)vminfo_ram_base(V2M_VMINFO_BASE, 0);
}

/**
 * @brief 取得 guest 可用 RAM 的容量
 *
 * @details 从 `V2M_VMINFO_BASE` 指向的 vminfo 共享页读取 bank 0 的大小。
 * @return bank 0 的 RAM 容量
 * @note 只支持 bank 0，bank 序号以字面量 0 硬编码。
 * @note 外层的 `(physical_size_t)` 转换是空操作：本架构
 *       `physical_size_t` 即 `uint32_t`，与被调函数返回类型相同。
 */
physical_size_t arch_board_ram_size(void)
{
    return (physical_size_t)vminfo_ram_size(V2M_VMINFO_BASE, 0);
}

/**
 * @brief 填充 Linux 内核的默认命令行
 *
 * @param[out] cmdline    输出缓冲区，被写入固定字符串
 *                        `root=/dev/ram rw earlyprintk earlycon=pl011,0x1c090000 console=ttyAMA0`
 * @param[in]  cmdline_sz 缓冲区字节数；未使用
 *
 * @details 用 `basic_strcpy()` 直接拷贝固定串；其中 `0x1c090000` 即
 *          `V2M_UART0`（`V2M_PA_CS3 + 0x90000`）的物理基址，与
 *          `arch_board_serial_init()` 使用的 `CA15X4_UART_BASE` 一致
 *          （此处以字面量书写，未引用宏）。
 * @note `cmdline_sz` 完全被忽略，也没有 `cmdline` 的非空检查：固定串
 *       长度 70 字节（含结尾 NUL 共 71 字节），调用方给出的缓冲区小于该
 *       长度时会发生越界写。属代码现状，本批仅登记不改。
 */
void arch_board_linux_default_cmdline(char *cmdline, uint32_t cmdline_sz)
{
    basic_strcpy(
        cmdline, "root=/dev/ram rw earlyprintk "
                 "earlycon=pl011,0x1c090000 console=ttyAMA0");
}

/**
 * @brief 在 guest 设备树根节点下新建 `/virt` 总线并挂载四个 MMIO virtio 设备
 *
 * @param[in,out] fdt_addr 已解压到内存中的设备树 blob 起始地址；节点与
 *                         属性就地写入该 blob
 *
 * @details 与 virt-v7/virt-v8 版本完全不同：本函数不触碰 `/cpus`，也不做
 *          frame-buffer 修复。流程是先在根节点 `/` 下创建 `virt` 子节点，
 *          写入 `compatible`（`simple-bus`）、`#address-cells`（1）、
 *          `#size-cells`（1）与空的 `ranges` 属性；随后在其下依次创建
 *          `virtio_net`、`virtio_block`、`virtio_console`、`virtio_rpmsg`
 *          四个子节点，每个写入 `compatible`（`virtio,mmio`）、
 *          `reg`（基址 + 长度 0x1000）、`interrupts`（三细胞
 *          `<0 n 4>`：类型 0 即 SPI、SPI 序号 n、触发标志 4 即电平高有效）
 *          与空的 `dma-coherent` 属性。四个设备的地址与 SPI 序号为：
 *          `0x40100000`/18（全局 50）、`0x40200000`/19（全局 51）、
 *          `0x40300000`/20（全局 52）、`0x40400000`/21（全局 53）。
 * @note 建 `virtio_*` 子节点后判错写成 `if (poff < 0)`，检查的是父节点
 *       偏移而不是新建子节点的返回值 `noff`；由于 `poff` 在此之前已确认
 *       非负，该条件恒为假（四处均为死分支），`fdt_add_subnode()` 失败时
 *       负的 `noff` 会被继续传给后续 `fdt_setprop()` 调用。四处出现位置
 *       为本函数的 `virtio_net`、`virtio_block`、`virtio_console`、
 *       `virtio_rpmsg` 段。属代码现状，本批仅登记不改。
 * @note 相比 virt-* 机型少一个 `virtio_input` 节点，而其 `arm_plat.h` 与
 *       `arch_board_iosection_addr()` 也未定义/覆盖该设备。
 * @note `/virt` 及其子节点不写 `interrupt-parent`、`status`，也不校验
 *       `#interrupt-cells`，中断路由完全依赖预先准备的设备树。
 * @note 字符串属性经局部 `str[64]` 中转，长度取 `basic_strlen(str) + 1`
 *       （带结尾 NUL）；`vals[5]` 实际只用到前三个元素。
 * @note 任一步骤失败即 `return`，此前已写入的修改不会回滚，失败时仅打印
 *       日志、不向上返回错误码。属代码现状，本批仅登记不改。
 */
void arch_board_fdt_fixup(void *fdt_addr)
{
    uint32_t vals[5];
    char     str[64];
    int      rc, poff, noff;

    poff = fdt_path_offset(fdt_addr, "/");

    if (poff < 0) {
        basic_printf("%s: failed to find nodeoffset of / node\n", __func__);
        return;
    }

    poff = fdt_add_subnode(fdt_addr, poff, "virt");

    if (poff < 0) {
        basic_printf("%s: failed to add %s subnode in %s node\n", __func__, "virt", "/");
        return;
    }

    basic_strcpy(str, "simple-bus");
    rc = fdt_setprop(fdt_addr, poff, "compatible", str, basic_strlen(str) + 1);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "compatible", "virt");
        return;
    }

    vals[0] = cpu_to_fdt32(1);
    rc      = fdt_setprop(fdt_addr, poff, "#address-cells", vals, sizeof(uint32_t));

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "#address-cells", "virt");
        return;
    }

    vals[0] = cpu_to_fdt32(1);
    rc      = fdt_setprop(fdt_addr, poff, "#size-cells", vals, sizeof(uint32_t));

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "#size-cells", "virt");
        return;
    }

    rc = fdt_setprop(fdt_addr, poff, "ranges", NULL, 0);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "ranges", "virt");
        return;
    }

    noff = fdt_add_subnode(fdt_addr, poff, "virtio_net");

    if (poff < 0) {
        basic_printf("%s: failed to add %s subnode in %s node\n", __func__, "virtio_net", "virt");
        return;
    }

    basic_strcpy(str, "virtio,mmio");
    rc = fdt_setprop(fdt_addr, noff, "compatible", str, basic_strlen(str) + 1);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "compatible", "virtio_net");
        return;
    }

    vals[0] = cpu_to_fdt32(0x40100000);
    vals[1] = cpu_to_fdt32(0x1000);
    rc      = fdt_setprop(fdt_addr, noff, "reg", vals, sizeof(uint32_t) * 2);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "reg", "virtio_net");
        return;
    }

    vals[0] = cpu_to_fdt32(0);
    vals[1] = cpu_to_fdt32(18);
    vals[2] = cpu_to_fdt32(4);
    rc      = fdt_setprop(fdt_addr, noff, "interrupts", vals, sizeof(uint32_t) * 3);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "interrupts", "virtio_net");
        return;
    }

    rc = fdt_setprop(fdt_addr, noff, "dma-coherent", NULL, 0);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "dma-coherent", "virtio_net");
        return;
    }

    noff = fdt_add_subnode(fdt_addr, poff, "virtio_block");

    if (poff < 0) {
        basic_printf("%s: failed to add %s subnode in %s node\n", __func__, "virtio_block", "virt");
        return;
    }

    basic_strcpy(str, "virtio,mmio");
    rc = fdt_setprop(fdt_addr, noff, "compatible", str, basic_strlen(str) + 1);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "compatible", "virtio_block");
        return;
    }

    vals[0] = cpu_to_fdt32(0x40200000);
    vals[1] = cpu_to_fdt32(0x1000);
    rc      = fdt_setprop(fdt_addr, noff, "reg", vals, sizeof(uint32_t) * 2);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "reg", "virtio_block");
        return;
    }

    vals[0] = cpu_to_fdt32(0);
    vals[1] = cpu_to_fdt32(19);
    vals[2] = cpu_to_fdt32(4);
    rc      = fdt_setprop(fdt_addr, noff, "interrupts", vals, sizeof(uint32_t) * 3);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "interrupts", "virtio_block");
        return;
    }

    rc = fdt_setprop(fdt_addr, noff, "dma-coherent", NULL, 0);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "dma-coherent", "virtio_block");
        return;
    }

    noff = fdt_add_subnode(fdt_addr, poff, "virtio_console");

    if (poff < 0) {
        basic_printf("%s: failed to add %s subnode in %s node\n", __func__, "virtio_console", "virt");
        return;
    }

    basic_strcpy(str, "virtio,mmio");
    rc = fdt_setprop(fdt_addr, noff, "compatible", str, basic_strlen(str) + 1);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "compatible", "virtio_console");
        return;
    }

    vals[0] = cpu_to_fdt32(0x40300000);
    vals[1] = cpu_to_fdt32(0x1000);
    rc      = fdt_setprop(fdt_addr, noff, "reg", vals, sizeof(uint32_t) * 2);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "reg", "virtio_console");
        return;
    }

    vals[0] = cpu_to_fdt32(0);
    vals[1] = cpu_to_fdt32(20);
    vals[2] = cpu_to_fdt32(4);
    rc      = fdt_setprop(fdt_addr, noff, "interrupts", vals, sizeof(uint32_t) * 3);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "interrupts", "virtio_console");
        return;
    }

    rc = fdt_setprop(fdt_addr, noff, "dma-coherent", NULL, 0);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "dma-coherent", "virtio_console");
        return;
    }

    noff = fdt_add_subnode(fdt_addr, poff, "virtio_rpmsg");

    if (poff < 0) {
        basic_printf("%s: failed to add %s subnode in %s node\n", __func__, "virtio_rpmsg", "virt");
        return;
    }

    basic_strcpy(str, "virtio,mmio");
    rc = fdt_setprop(fdt_addr, noff, "compatible", str, basic_strlen(str) + 1);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "compatible", "virtio_rpmsg");
        return;
    }

    vals[0] = cpu_to_fdt32(0x40400000);
    vals[1] = cpu_to_fdt32(0x1000);
    rc      = fdt_setprop(fdt_addr, noff, "reg", vals, sizeof(uint32_t) * 2);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "reg", "virtio_rpmsg");
        return;
    }

    vals[0] = cpu_to_fdt32(0);
    vals[1] = cpu_to_fdt32(21);
    vals[2] = cpu_to_fdt32(4);
    rc      = fdt_setprop(fdt_addr, noff, "interrupts", vals, sizeof(uint32_t) * 3);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "interrupts", "virtio_rpmsg");
        return;
    }

    rc = fdt_setprop(fdt_addr, noff, "dma-coherent", NULL, 0);

    if (rc < 0) {
        basic_printf("%s: failed to setprop %s in %s node\n", __func__, "dma-coherent", "virtio_rpmsg");
        return;
    }
}

/**
 * @brief 取得 autoexec 自动运行脚本所在地址
 *
 * @return `V2M_NOR0 + 0xFF000`（表达式带外层括号），即片选 CS0 上 NOR Flash
 *         起始处往后 0xFF000 字节（1MB 扇区结束前 4KB）
 * @note 该偏移假设 NOR Flash 至少可读到此范围，未做容量校验。
 */
physical_addr_t arch_board_autoexec_addr(void)
{
    return (V2M_NOR0 + 0xFF000);
}

/**
 * @brief 取得启动延迟时间
 *
 * @details 从 `V2M_VMINFO_BASE` 指向的 vminfo 共享页的 boot delay 字段
 *          （偏移 0x10）读取。
 * @return  autoboot 倒计时的秒数；调用方 `basic_main()` 把它当作秒处理
 *          （每轮忙等 10 亿纳秒后自减），并在取值恰为 0xffffffff 时
 *          直接打印 "autoboot: disabled" 而不等待
 * @note 本函数不校验 vminfo 页的 magic/vendor，共享页无效时返回的是
 *       未定义内容而非错误码。
 */
uint32_t arch_board_boot_delay(void)
{
    return vminfo_boot_delay(V2M_VMINFO_BASE);
}

/**
 * @brief 取得需要映射的 IO 区间（iosection）个数
 *
 * @return 固定 20（virt-v7/virt-v8 版本为 10），对应
 *         `arch_board_iosection_addr()` 支持的编号 0～19
 */
uint32_t arch_board_iosection_count(void)
{
    return 20;
}

/**
 * @brief 按编号取得某个 IO 区间的物理基址
 *
 * @param[in] num 区间编号：0 为 `V2M_PA_CS3`（系统寄存器/sysctl/UART0～3
 *                等外设所在片选），1 为 `CT_CA15X4_MPIC`（MPCore GIC），
 *                2 为 `V2M_TIMER01`（SP804 定时器 0/1），3 为
 *                `V2M_VMINFO_BASE`（vminfo 页），4～19 为片选 CS0 上
 *                每 1MB 一段的连续 16 段
 *
 * @details 编号 4～19 由 `V2M_NOR0 + (num - 4) * 0x100000` 算出，即
 *          `0x00000000`～`0x0F000000`。调用方（`arch_mmu_v7.c` 等）把
 *          返回值按 1MB 段对齐后建立设备映射。
 * @return 对应区间的物理基址
 * @note 与 virt-* 版本不同，本表未覆盖 `arch_board_fdt_fixup()` 写入 guest
 *       设备树的 virtio MMIO 区（`0x40100000`～`0x40400FFF`）——只有
 *       `0x40000000`（编号 3）所在的那 1MB 段被映射。属代码现状，
 *       本批仅登记不改。
 * @note `num` 越界（含负数）时走 `default` 分支执行
 *       `for (;;) {}` 死循环，早期启动被永久挂死而不返回任何错误；
 *       其后的 `break` 永不可达。属代码现状，本批仅登记不改。
 * @note 编号 1～3 的三个分支没有像 virt-* 版本那样留下说明性注释。
 * @note 编号 0 分支上的源码注释 `sysregs, sysctl, uart` 与实际覆盖面不符：
 *       `arch_mmu_setup()` 对每个编号只建立一条 1MB（
 *       `TTBL_L1TBL_SECTION_PAGE_SIZE`）L1 段表项，故编号 0 仅映射
 *       0x1c000000～0x1c0fffff，而 `V2M_SYSREGS`（0x1c010000）、
 *       `V2M_SYSCTL`（0x1c020000）与 `V2M_UART0`（0x1c090000，即
 *       `CA15X4_UART_BASE`）都在该段之外；执行过 `mmu_setup` 命令后
 *       syscfg 与 PL011 寄存器没有静态映射。属代码现状，本批仅登记不改。
 */
physical_addr_t arch_board_iosection_addr(int num)
{
    physical_addr_t ret = 0;

    switch (num) {
        case 0:
            /* sysregs, sysctl, uart */
            ret = V2M_PA_CS3;
            break;

        case 1:
            ret = CT_CA15X4_MPIC;
            break;

        case 2:
            ret = V2M_TIMER01;
            break;

        case 3:
            ret = V2M_VMINFO_BASE;
            break;

        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 10:
        case 11:
        case 12:
        case 13:
        case 14:
        case 15:
        case 16:
        case 17:
        case 18:
        case 19:
            ret = V2M_NOR0 + (num - 4) * 0x100000;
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
 * @return `NR_IRQS_CA15X4`（128），即 Cortex-A15 MPCore GIC 覆盖的中断号
 *         总数
 * @note 该值同时决定 `basic_irq.c` 的中断表长度
 *       `PIC_NR_IRQS`（`NR_IRQS_CA15X4` 与 `MAX_NR_IRQS`（1024）取小），
 *       因此只有 0～127 号能登记处理函数；它是编译期常量，与
 *       `gic_dist_init()` 运行时从 `GIC_DIST_CTR` 算出的 `max_irq`
 *       之间没有任何一致性校验。属代码现状，本批仅登记不改。
 */
uint32_t arch_board_pic_nr_irqs(void)
{
    return NR_IRQS_CA15X4;
}

/**
 * @brief 初始化板级 Cortex-A15 MPCore GIC 中断控制器
 *
 * @details 依次调用 `gic_dist_init(0, A15_MPCORE_GIC_DIST, IRQ_CA15X4_GIC_START)`
 *          与 `gic_cpu_init(0, A15_MPCORE_GIC_CPU)`，GIC 实例号固定为 0，
 *          任一步失败即中止并返回该错误码；两个基址都是 `CT_CA15X4_MPIC`
 *          加 `0x1000`/`0x2000` 偏移，分别记在被调函数的
 *          `gic_data[0].dist_base` 与 `.cpu_base` 中，后续
 *          `arch_board_pic_*` 系列接口都依赖这两项已被本函数填好。
 *          distributor 一侧：先清 `CTRL` 关闭 distributor，读
 *          `GIC_DIST_CTR` 得到中断上限，把 32 号以后的中断设为电平触发、
 *          目标掩码 0x01010101，从 0 号起给全部中断写优先级 0xa0，
 *          屏蔽全部中断后重新使能 distributor；CPU 接口一侧只写
 *          `PRIMASK` 为 0xf0、`CTRL` 为使能位。
 * @note 被调 `gic_dist_init()` 把中断上限钳到 `max(1020, GIC_NR_IRQS)`，
 *       本板 `GIC_NR_IRQS`（= `NR_IRQS_CA15X4`）为 128，故实际生效的是
 *       架构上限 1020 而非平台上限。该行为位于
 *       `tests/common/basic/pic/gic.c`，本批仅登记不改。
 * @note 第三个参数只被被调函数用于推导中断号偏移
 *       `irq_offset = (irq_start - 1) & ~31`；本板 `IRQ_CA15X4_GIC_START`
 *       为 29，算得偏移 0，即板级中断号与 GIC INTID 一一对应。
 * @return 0 表示两步均成功；否则为 `gic_dist_init()` 或
 *         `gic_cpu_init()` 返回的错误码
 */
int arch_board_pic_init(void)
{
    int rc;

    /*
     * Initialize Generic Interrupt Controller
     */
    rc = gic_dist_init(0, A15_MPCORE_GIC_DIST, IRQ_CA15X4_GIC_START);

    if (rc) {
        return rc;
    }

    rc = gic_cpu_init(0, A15_MPCORE_GIC_CPU);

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
 * @details 薄封装，转发到 `generic_timer_irqcount()`，直接返回驱动里的
 *          静态计数变量 `timer_irq_count`。
 * @return 已处理的定时器节拍中断次数
 * @note 计数变量只在 `generic_timer_irqhndl()` 中自增，
 *       `generic_timer_init()` 并不清零，故统计区间是从镜像装载（BSS 清零）
 *       起而非"自时钟初始化"起；重复初始化时钟会让节拍计数继续累加。
 */
uint64_t arch_board_timer_irqcount(void)
{
    return generic_timer_irqcount();
}

/**
 * @brief 取得时钟节拍的实测平均间隔
 *
 * @details 薄封装，转发到 `generic_timer_irqdelay()`，返回驱动里的静态量
 *          `timer_irq_delay`：`generic_timer_irqhndl()` 每累计 128 次中断
 *          才执行一次 `(本次时间戳 - 上次时间戳) >> 7`，即最近 128 个节拍的
 *          平均间隔。
 * @return 平均每个节拍的耗时，单位纳秒（时间戳由 `CNTVCT` 换算到
 *         1e9 计数得到，调用方 `basic_cmd_timer()` 也按 nsecs 打印）
 * @note 命名 `irqdelay`（延迟/欠账）与实现不符：它既不是相对理想节拍的
 *       偏差累计，也不是"累计"值，而是每 128 拍刷新一次的平均间隔；
 *       不足 128 拍时恒为 0。属代码现状，本批仅登记不改。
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
 * @details 薄封装，转发到 `generic_timer_change_period()`，按当前计数器
 *          频率把周期换算成 ticks 并立即写入 `CNTV_TVAL`。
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
 * @details 薄封装，转发到 `generic_timer_init(usecs, 27)`：频率取自
 *          `CNTFRQ`（为 0 时被调函数退回假定 100MHz），换算周期后在
 *          中断号 27 上注册处理函数并装载 `CNTV_TVAL`，初始化后中断处于
 *          屏蔽态，须由 `arch_board_timer_enable()` 打开。
 * @note 第二个参数是裸字面量 `27`（Cortex-A15 通用定时器虚拟中断的 GIC
 *       INTID），而 `arm_plat.h` 未提供对应宏；virt-v7/virt-v8 版本用
 *       `IRQ_VIRT_Vx_VIRT_TIMER` 表达同一含义。本板
 *       `IRQ_CT_CA15X4_LOCALTIMER`（29）指的是私有看门狗/局部定时器，
 *       与此处的 27 无关。属代码现状，本批仅登记不改。
 * @note `basic_irq_register()` 只在 `irq` 小于 `PIC_NR_IRQS`（本板取
 *       `NR_IRQS_CA15X4` 与 `MAX_NR_IRQS` 的较小值，即 128）时才登记处理
 *       函数，越界时静默丢弃；27 在范围内，且注册成功后会立即调用
 *       `arch_board_pic_unmask(27)` 使能该 PPI。
 * @return 恒为 0：被调 `generic_timer_init()` 只在 `CNTFRQ` 读到 0 时改用
 *         假定的 100MHz 频率，其余路径一律返回 0，故错误码分支不可达。
 */
int arch_board_timer_init(uint32_t usecs)
{
    return generic_timer_init(usecs, 27);
}

/** @name 早期控制台串口（PL011）参数
 *  @{ */
#define CA15X4_UART_BASE  V2M_UART0        /**< 串口基址，即 `V2M_PA_CS3 + 0x90000`（`0x1c090000`） */
#define CA15X4_UART_TYPE  PL01X_TYPE_1     /**< 型号选择：按 PL011 而非 PL010 处理 */
#define CA15X4_UART_INCLK 24000000         /**< 串口输入时钟 24MHz，对应 V2M 的 24MHz 主时钟域 */
#define CA15X4_UART_BAUD  115200           /**< 串口波特率 */
/**@}*/

/**
 * @brief 初始化早期控制台串口
 *
 * @details 调用 pl01x_init(CA15X4_UART_BASE, CA15X4_UART_TYPE,
 *          CA15X4_UART_BAUD, CA15X4_UART_INCLK)，即基址
 *          `V2M_UART0`（`0x1c090000`）、按 PL011 处理、波特率 115200、
 *          输入时钟 24MHz。
 * @note 上述四个宏定义夹在 `arch_board_timer_init()` 与本函数之间，是
 *       全文件唯一的宏定义块，位置与其余板级文件把常量集中在文件头的
 *       做法不同。属代码现状，本批仅登记不改。
 * @return 固定返回 0：`pl01x_init()` 无返回值，串口无法初始化时本接口
 *         也无法向上报告失败。属代码现状，本批仅登记不改。
 */
int arch_board_serial_init(void)
{
    pl01x_init(CA15X4_UART_BASE, CA15X4_UART_TYPE, CA15X4_UART_BAUD, CA15X4_UART_INCLK);

    return 0;
}

/**
 * @brief 向控制台输出一个字符
 *
 * @param[in] ch 待发送字符
 *
 * @details 遇到 `\n` 时先补发一个 `\r`，实现换行到 CRLF 的转换；随后
 *          发送原始字符。基址与型号与 `arch_board_serial_init()` 保持一致
 *          （`CA15X4_UART_BASE`，`CA15X4_UART_TYPE`）。
 * @note 被调 `pl01x_putc()` 只忙等 `FR` 的 TXFF 位后写 `DR`，没有超时或
 *       错误返回；形参 `type` 在其函数体内从未被使用（型号分支只在
 *       `pl01x_init()` 里生效），故此处传 `CA15X4_UART_TYPE` 不影响收发。
 *       属代码现状，本批仅登记不改。
 */
void arch_board_serial_putc(char ch)
{
    if (ch == '\n') {
        pl01x_putc(CA15X4_UART_BASE, CA15X4_UART_TYPE, '\r');
    }

    pl01x_putc(CA15X4_UART_BASE, CA15X4_UART_TYPE, ch);
}

/**
 * @brief 查询控制台是否有字符可读
 *
 * @details 薄封装，转发到
 *          `pl01x_can_getc(CA15X4_UART_BASE, CA15X4_UART_TYPE)`。
 * @return `true` 表示接收 FIFO 非空，`false` 表示暂无输入
 * @note 被调函数只判断 `FR` 的 RXFE 位，形参 `type` 未被使用；它不检查
 *       `FR` 的接收错误位（OE/BE/PE/FE），线路错误时仍会报"可读"。
 *       属代码现状，本批仅登记不改。
 */
bool arch_board_serial_can_getc(void)
{
    return pl01x_can_getc(CA15X4_UART_BASE, CA15X4_UART_TYPE);
}

/**
 * @brief 从控制台阻塞读取一个字符并回显
 *
 * @details 经 `pl01x_getc(CA15X4_UART_BASE, CA15X4_UART_TYPE)` 取字符，
 *          把终端回车 `\r` 统一转换为 `\n`，随后调用
 *          `arch_board_serial_putc()` 回显（因此回车会显示为 CRLF）。
 * @return 规整并回显后的字符；无输入时被调函数会忙等直到数据可读
 * @note 被调 `pl01x_getc()` 在读到 `DR` 高位带错误标志时清 `ECR` 并
 *       `return -1`，而它的返回类型是 `char`：错误值被截断成 0xFF
 *       （有符号 `char` 下即 -1），本函数把它当成普通字符继续做 `\r`
 *       判断、回显并返回，调用方无法区分线路错误与真实输入。属代码现状，
 *       本批仅登记不改。
 * @note 形参 `type` 同样被被调函数忽略；忙等无超时，硬件卡死时本函数
 *       永不返回。
 */
char arch_board_serial_getc(void)
{
    char ch = pl01x_getc(CA15X4_UART_BASE, CA15X4_UART_TYPE);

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
