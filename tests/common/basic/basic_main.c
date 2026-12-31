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
 * @file basic_main.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief basic 测试固件的入口与命令分发
 * @details 这是 Xvisor 引导为 guest/测试镜像的裸机固件主体：`basic_init()`
 *          按固定次序拉起堆、中断、串口、定时器与板级环境；`basic_main()`
 *          实现一个交互式命令行（autoboot 倒计时 + REPL），把每一条输入交给
 *          `basic_exec()` 做参数切分，再逐个转发到 `basic_cmd_*()` 处理器，
 *          覆盖 MMU 测试、中断/WFI 测试、定时器观察、Dhrystone 基准、
 *          内存读写与拷贝、设备树（libfdt）查看与改写，以及直接引导
 *          Linux 内核等功能。每个处理器都自己校验参数个数，结果只通过
 *          串口打印，不向调用方返回成功或失败。
 */

#include <arch_board.h>
#include <arch_cache.h>
#include <arch_linux.h>
#include <arch_math.h>
#include <arch_mmu.h>
#include <basic_heap.h>
#include <basic_irq.h>
#include <basic_stdio.h>
#include <basic_string.h>
#include <dhry.h>
#include <libfdt/fdt_support.h>
#include <libfdt/libfdt.h>

static physical_size_t memory_size = 0x0;    /**< 通告给 Linux 的内存大小，由 `basic_init()` 采集、`linux_memory_size` 命令可改写 */

/**
 * @brief 固件早期初始化（在特权模式下执行）
 *
 * @details 固定次序：建堆（`basic_heap_init()`）→ 关中断 → 建中断表并初始化
 *          板级 PIC → 初始化串口控制台 → 以 10000 微秒周期初始化定时器 →
 *          板级初始化 → 采集 RAM 容量存入 `memory_size` → 打开定时器 →
 *          最后开中断。MMU 不在此处开启，需由 `mmu_setup` 命令显式触发。
 *
 * @note 两处返回值被丢弃：`arch_board_timer_init()` 的 `int` 结果与后续
 *       `basic_irq_setup()` 内部对 `arch_board_pic_init()` 的判定；后者失败时
 *       会进入 `for (;;)` 死循环，而此时串口尚未初始化（`basic_stdio_init()`
 *       排在它之后），所以失败表现为完全无输出的挂死。
 *       属代码现状，本批仅登记不改。
 */
void basic_init(void)
{
    basic_heap_init();

    basic_irq_disable();

    basic_irq_setup();

    basic_stdio_init();

    arch_board_timer_init(10000);

    arch_board_init();

    memory_size = arch_board_ram_size();

    arch_board_timer_enable();

    basic_irq_enable();
}

/**
 * @brief 打印全部内置命令的用法清单
 *
 * @details 用一串 `basic_puts()` 固定输出 20 条命令的说明（`help`、`hi`、
 *          `hello`、`wfi_test`、`mmu_setup`、`mmu_state`、`mmu_test`、
 *          `mmu_cleanup`、`timer`、`dhrystone`、`hexdump`、`copy`、
 *          `start_linux_fdt`、`fdt_override_u32`、`fdt_print_tree`、
 *          `linux_cmdline`、`linux_memory_size`、`autoexec`、`go`、`reset`），
 *          与 `basic_exec()` 的分发表一一对应。
 * @param[in] argc 未使用
 * @param[in] argv 未使用
 */
void basic_cmd_help(int argc, char **argv)
{
    basic_puts("help        - List commands and their usage\n");
    basic_puts("\n");
    basic_puts("hi          - Say hi to basic firmware\n");
    basic_puts("\n");
    basic_puts("hello       - Say hello to basic firmware\n");
    basic_puts("\n");
    basic_puts("wfi_test    - Run wait for irq instruction test for basic firmware\n");
    basic_puts("            Usage: wfi_test [<msecs>]\n");
    basic_puts("            <msecs>  = delay in milliseconds to wait for\n");
    basic_puts("\n");
    basic_puts("mmu_setup   - Setup MMU for basic firmware\n");
    basic_puts("\n");
    basic_puts("mmu_state   - MMU is enabled/disabled for basic firmware\n");
    basic_puts("\n");
    basic_puts("mmu_test    - Run MMU test suite for basic firmware\n");
    basic_puts("\n");
    basic_puts("mmu_cleanup - Cleanup MMU for basic firmware\n");
    basic_puts("\n");
    basic_puts("timer       - Display timer information\n");
    basic_puts("\n");
    basic_puts("dhrystone   - Dhrystone 2.1 benchmark\n");
    basic_puts("            Usage: dhrystone [<iterations>]\n");
    basic_puts("\n");
    basic_puts("hexdump     - Dump memory contents in hex format\n");
    basic_puts("            Usage: hexdump <addr> <count>\n");
    basic_puts("            <addr>  = memory address in hex\n");
    basic_puts("            <count> = byte count in hex\n");
    basic_puts("\n");
    basic_puts("copy        - Copy to target memory from source memory\n");
    basic_puts("            Usage: copy <dest> <src> <count>\n");
    basic_puts("            <dest>  = destination address in hex\n");
    basic_puts("            <src>   = source address in hex\n");
    basic_puts("            <count> = byte count in hex\n");
    basic_puts("\n");
    basic_puts("start_linux_fdt - Start linux kernel (device-tree mechanism)\n");
    basic_puts("            Usage: start_linux_fdt <kernel_addr> <fdt_addr> [<initrd_addr>] [<initrd_size>]\n");
    basic_puts("            <kernel_addr>  = kernel load address\n");
    basic_puts("            <fdt_addr>     = fdt blob address\n");
    basic_puts("            <initrd_addr>  = initrd load address (optional)\n");
    basic_puts("            <initrd_size>  = initrd size (optional)\n");
    basic_puts("\n");
    basic_puts("fdt_override_u32 - Overrides an integer property in the device tree\n");
    basic_puts("            Usage: fdt_override_u32 <fdt_addr> </path/to/property> <value>\n");
    basic_puts("\n");
    basic_puts("fdt_print_tree - Print device tree\n");
    basic_puts("            Usage: fdt_print_tree <fdt_addr> </path/to/node>\n");
    basic_puts("\n");
    basic_puts("linux_cmdline - Show/Update linux command line\n");
    basic_puts("            Usage: linux_cmdline [<new_linux_cmdline>]\n");
    basic_puts("            <new_linux_cmdline>  = linux command line\n");
    basic_puts("\n");
    basic_puts("linux_memory_size - Show/Update linux memory size\n");
    basic_puts("            Usage: linux_memory_size [<memory_size>]\n");
    basic_puts("            <memory_size>  = memory size in hex\n");
    basic_puts("\n");
    basic_puts("autoexec    - autoexec command list from flash\n");
    basic_puts("            Usage: autoexec\n");
    basic_puts("\n");
    basic_puts("go          - Jump to a given address\n");
    basic_puts("            Usage: go <addr>\n");
    basic_puts("            <addr>  = jump address in hex\n");
    basic_puts("\n");
    basic_puts("reset       - Reset the system\n");
    basic_puts("\n");
}

/**
 * @brief `hi` 命令：向固件打招呼
 *
 * @details 只接受命令名本身（`argc` 必须为 1），带任何参数时打印
 *          "hi: no parameters required" 并直接返回。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 实际打印的字符串是 "hello"，与命令名（以及 `basic_cmd_hello()` 打印
 *       的 "hi"）互换，属于照抄上游的写法。属代码现状，本批仅登记不改。
 */
void basic_cmd_hi(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("hi: no parameters required\n");
        return;
    }

    basic_puts("hello\n");
}

/**
 * @brief `hello` 命令：向固件打招呼
 *
 * @details 与 `basic_cmd_hi()` 完全同构：`argc` 必须为 1，否则打印
 *          "hello: no parameters required" 后返回。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 实际打印的字符串是 "hi"，与命令名互换（见 `basic_cmd_hi()` 的说明）。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_hello(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("hello: no parameters required\n");
        return;
    }

    basic_puts("hi\n");
}

/**
 * @brief `wfi_test` 命令：验证 WFI 指令能被定时器中断唤醒
 *
 * @details 先按 `delay` 毫秒（换算成微秒）改写定时器周期，记下当前定时器
 *          中断计数后重新使能定时器，然后在 `while` 里反复执行
 *          `basic_irq_wfi()` 并累加次数，直到中断计数发生变化；退出后把计数
 *          复原成 10000 微秒的默认周期，打印 WFI 次数与这次睡眠花费的纳秒数。
 * @param[in]     argc 参数个数，含命令名本身；只接受 1 个可选参数
 * @param[in]     argv argv[1] 为延时毫秒数（十进制），缺省时用默认的 1000
 *
 * @note 没有任何输入校验：`basic_str2int()` 不验证字符与范围，非数字输入会
 *       得到无意义的延时；`delay` 是 int，`delay * 1000` 既可能溢出，也会在
 *       `delay` 为负时作为 `arch_board_timer_change_period()` 的 `uint32_t`
 *       形参变成极大的周期；等待循环没有超时上限，若定时器中断始终不到来
 *       （例如 CPU 级中断被关掉）就永远停在 WFI 里。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_wfi_test(int argc, char **argv)
{
    char     str[256];
    int      delay = 1000;
    uint64_t tstamp, tcount, wcount = 0;

    if (argc > 2) {
        basic_puts("wfi_test: could provide only <delay>\n");
        return;
    } else if (argc == 2) {
        delay = basic_str2int(argv[1]);
    }

    basic_puts("Executing WFI instruction\n");
    arch_board_timer_disable();
    arch_board_timer_change_period(delay * 1000);
    tcount = arch_board_timer_irqcount();
    arch_board_timer_enable();
    tstamp = arch_board_timer_timestamp();

    while (arch_board_timer_irqcount() == tcount) {
        basic_irq_wfi();
        wcount++;
    }

    tstamp = arch_board_timer_timestamp() - tstamp;
    arch_board_timer_disable();
    arch_board_timer_change_period(10000);
    arch_board_timer_enable();
    basic_puts("Resumed from WFI instruction\n");
    basic_puts("Number of WFIs: ");
    basic_ulonglong2str(str, wcount);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("Time spent in WFIs: ");
    basic_ulonglong2str(str, tstamp);
    basic_puts(str);
    basic_puts(" nsecs\n");
}

/**
 * @brief `mmu_setup` 命令：为固件建立 MMU 映射
 *
 * @details `argc` 必须为 1，否则打印错误提示后返回；满足条件时只调用
 *          `arch_mmu_setup()`，之后是否生效由架构实现决定，可用
 *          `mmu_state` 命令复查。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 */
void basic_cmd_mmu_setup(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("mmu_setup: no parameters required\n");
        return;
    }

    arch_mmu_setup();
}

/**
 * @brief `mmu_state` 命令：查询 MMU 当前是否已开启
 *
 * @details `argc` 必须为 1；随后用 `arch_mmu_is_enabled()` 的布尔结果在串口
 *          打印 "MMU Enabled" 或 "MMU Disabled"，不返回任何状态码。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 */
void basic_cmd_mmu_state(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("mmu_state: no parameters required\n");
        return;
    }

    if (arch_mmu_is_enabled()) {
        basic_puts("MMU Enabled\n");
    } else {
        basic_puts("MMU Disabled\n");
    }
}

/**
 * @brief `mmu_test` 命令：依次跑段表与页表两套 MMU 测试
 *
 * @details `argc` 必须为 1。先清零三个统计量并调用
 *          `arch_mmu_section_test()` 取回 total/pass/fail 打印出来，随后用
 *          同样的流程调用 `arch_mmu_page_test()`；数字用 `basic_int2str()`
 *          转成十进制串经 `basic_puts()` 输出。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 判定只体现在串口输出上：本函数是 `void`，即使 fail 不为 0 也不会
 *       向 `basic_exec()` 或 REPL 反馈失败，两套测试的返回值同样被忽略。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_mmu_test(int argc, char **argv)
{
    char     str[32];
    uint32_t total = 0x0, pass = 0x0, fail = 0x0;

    if (argc != 1) {
        basic_puts("mmu_test: no parameters required\n");
        return;
    }

    basic_puts("MMU Section Test Suite ...\n");
    total = 0x0;
    pass  = 0x0;
    fail  = 0x0;
    arch_mmu_section_test(&total, &pass, &fail);
    basic_puts("  Total: ");
    basic_int2str(str, total);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("  Pass : ");
    basic_int2str(str, pass);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("  Fail : ");
    basic_int2str(str, fail);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("MMU Page Test Suite ...\n");
    total = 0x0;
    pass  = 0x0;
    fail  = 0x0;
    arch_mmu_page_test(&total, &pass, &fail);
    basic_puts("  Total: ");
    basic_int2str(str, total);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("  Pass : ");
    basic_int2str(str, pass);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("  Fail : ");
    basic_int2str(str, fail);
    basic_puts(str);
    basic_puts("\n");
}

/**
 * @brief `mmu_cleanup` 命令：撤销固件自己建立的 MMU 映射
 *
 * @details `argc` 必须为 1；满足条件时只调用 `arch_mmu_cleanup()`，用于在
 *          引导 Linux 之前关闭地址翻译，回到 MMU 未启用的状态。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 */
void basic_cmd_mmu_cleanup(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("mmu_cleanup: no parameters required\n");
        return;
    }

    arch_mmu_cleanup();
}

/**
 * @brief `timer` 命令：打印定时器的当前状态
 *
 * @details `argc` 必须为 1。依次取 `arch_board_timer_irqcount()`（累计中断
 *          次数）、`arch_board_timer_irqdelay()`（中断间隔）、
 *          `arch_board_timer_timestamp()`（当前时刻），按"中断次数用十六进制、
 *          间隔用十进制并标注 nsecs、时刻用十六进制"的格式输出；
 *          数值由 `basic_ulonglong2str()`/`basic_ulonglong2hexstr()` 转换，
 *          缓冲 `str[32]` 足够容纳 20 位十进制或 16 位十六进制。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 输出里的 " nsecs" 是对板级返回值单位的手工假设，本层无法校验，
 *       若某块板卡的定时器以其他单位计数则该标注失真。属代码现状，
 *       本批仅登记不改。
 */
void basic_cmd_timer(int argc, char **argv)
{
    char     str[32];
    uint64_t irq_count, irq_delay, tstamp;

    if (argc != 1) {
        basic_puts("timer: no parameters required\n");
        return;
    }

    irq_count = arch_board_timer_irqcount();
    irq_delay = arch_board_timer_irqdelay();
    tstamp    = arch_board_timer_timestamp();
    basic_puts("Timer Information ...\n");
    basic_puts("  IRQ Count:  0x");
    basic_ulonglong2hexstr(str, irq_count);
    basic_puts(str);
    basic_puts("\n");
    basic_puts("  IRQ Delay:  ");
    basic_ulonglong2str(str, irq_delay);
    basic_puts(str);
    basic_puts(" nsecs\n");
    basic_puts("  Time Stamp: 0x");
    basic_ulonglong2hexstr(str, tstamp);
    basic_puts(str);
    basic_puts("\n");
}

/**
 * @brief `dhrystone` 命令：跑一次 Dhrystone 2.1 基准
 *
 * @details 参数个数多于 2 时直接报错返回；恰好 2 个时用
 *          `basic_str2int(argv[1])` 取迭代次数；只有命令名时打印"未给迭代
 *          次数"并采用默认值 1000000。基准执行期间先
 *          `arch_board_timer_disable()` 关掉定时器中断，调用 `dhry_main(iters)`
 *          后再重新使能，成绩由 Dhrystone 自己经 `dhry_prints()` 打印。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv argv[1] 为迭代次数（十进制），可缺省
 *
 * @note `iters` 不做任何范围校验，非数字或负数、0 都会被原样交给
 *       `dhry_main()`；`dhry_main()` 为 `void`，基准是否成功只能靠读输出判断。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_dhrystone(int argc, char **argv)
{
    char str[32];
    int  iters = 1000000;

    if (argc > 2) {
        basic_puts("dhrystone: could provide only <iter_number>\n");
        return;
    } else if (argc == 2) {
        iters = basic_str2int(argv[1]);
    } else {
        basic_puts("dhrystone: number of iterations not provided\n");
        basic_puts("dhrystone: using default ");
        basic_int2str(str, iters);
        basic_puts(str);
        basic_puts(" iterations\n");
    }

    arch_board_timer_disable();
    dhry_main(iters);
    arch_board_timer_enable();
}

/**
 * @brief `hexdump` 命令：以十六进制词形式转储内存
 *
 * @details 必须给满 3 个参数（命令名 + 地址 + 字节数），地址与长度都按
 *          十六进制解析；随后按 `count / 4` 个 `uint32_t` 词循环输出：每 4 个
 *          词（16 字节）行的开头打印一次地址（先补零到 8 位十六进制），
 *          每个词的值同样补零到 8 位，词间用空格分隔、行尾换行，最后再补一个
 *          空行。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv argv[1] 为内存地址（十六进制），argv[2] 为字节数（十六进制）
 *
 * @note 两个入参经 `basic_hexstr2ulonglong()`/`basic_hexstr2uint()` 解析，
 *       二者都不会报告失败，因此非法地址与 `count` 为 0 的情形都只会安静地
 *       什么都不做；`addr` 未与 `memory_size`/MMU 状态做任何比对就被解引用，
 *       读越界会直接触发异常；且 `count` 不是 4 的倍数时尾部不足一个词的
 *       字节不会被显示。属代码现状，本批仅登记不改。
 */
void basic_cmd_hexdump(int argc, char **argv)
{
    char      str[32];
    uint32_t *addr;
    uint32_t  i, count, len;

    if (argc != 3) {
        basic_puts("hexdump: must provide <addr> and <count>\n");
        return;
    }

    addr  = (uint32_t *)(virtual_addr_t)basic_hexstr2ulonglong(argv[1]);
    count = basic_hexstr2uint(argv[2]);

    for (i = 0; i < (count / 4); i++) {
        if (i % 4 == 0) {
            basic_ulonglong2hexstr(str, (virtual_addr_t)&addr[i]);
            len = basic_strlen(str);

            while (len < 8) {
                basic_puts("0");
                len++;
            }

            basic_puts(str);
            basic_puts(": ");
        }

        basic_uint2hexstr(str, addr[i]);
        len = basic_strlen(str);

        while (len < 8) {
            basic_puts("0");
            len++;
        }

        basic_puts(str);

        if (i % 4 == 3) {
            basic_puts("\n");
        } else {
            basic_puts(" ");
        }
    }

    basic_puts("\n");
}

/**
 * @brief `copy` 命令：按最佳宽度复制一段内存并计时
 *
 * @details 必须给满 4 个参数（命令名 + 目的地址 + 源地址 + 字节数），三个
 *          数值都按十六进制解析。先关定时器取起始时刻，再对目的区间做
 *          `arch_clean_invalidate_dcache_mva_range()`（清掉复位后可能残留的
 *          脏行，保证开 MMU 后看到正确内容），然后按对齐程度选择搬运宽度：
 *          两个地址和长度都 8 字节对齐走 `uint64_t`，否则 4 字节对齐走
 *          `uint32_t`，再否则 2 字节对齐走 `uint16_t`，全部不满足时逐字节搬运；
 *          最后用定时器差值除以 1000 得到微秒数并打印耗时。
 * @param[in] argc 参数个数，含命令名本身
 * @param[in] argv argv[1] 目的地址、argv[2] 源地址、argv[3] 字节数，均为十六进制
 *
 * @note 缓存维护只覆盖目的区间 `dest_va` 到 `dest_va + count`，源区间不做
 *       clean/invalidate，读取到的是可能陈旧的 D-Cache 内容；两个地址与长度
 *       都不检查是否落在 RAM 内、也不检查是否重叠；打印耗时时输出的是
 *       `argv[3]` 原始字符串而不是解析后的 `count`；解析函数不会报告失败，
 *       非法输入只会得到一个无意义的地址。属代码现状，本批仅登记不改。
 */
void basic_cmd_copy(int argc, char **argv)
{
    uint64_t       tstamp;
    char           time[256];
    void          *dst, *src;
    virtual_addr_t dest_va;
    uint32_t       i, count;

    /* Determine copy args */
    if (argc != 4) {
        basic_puts("copy: must provide <dest>, <src>, and <count>\n");
        return;
    }

    dst     = (void *)(virtual_addr_t)basic_hexstr2ulonglong(argv[1]);
    dest_va = (virtual_addr_t)dst;
    src     = (void *)(virtual_addr_t)basic_hexstr2ulonglong(argv[2]);
    count   = basic_hexstr2uint(argv[3]);

    /* Disable timer and get start timestamp */
    arch_board_timer_disable();
    tstamp = arch_board_timer_timestamp();

    /* It might happen that we are running Basic firmware
     * after a reboot from Guest Linux in which case both
     * I-Cache and D-Cache will have stale contents. We need
     * to cleanup these stale contents while copying so that
     * we see correct contents of destination even after
     * MMU ON.
     */
    arch_clean_invalidate_dcache_mva_range(dest_va, dest_va + count);

    /* Copy contents */
    if (!((virtual_addr_t)dst & 0x7) && !((virtual_addr_t)src & 0x7) && !(count & 0x7)) {
        for (i = 0; i < (count / sizeof(uint64_t)); i++) {
            ((uint64_t *)dst)[i] = ((uint64_t *)src)[i];
        }
    } else if (!((virtual_addr_t)dst & 0x3) && !((virtual_addr_t)src & 0x3) && !(count & 0x3)) {
        for (i = 0; i < (count / sizeof(uint32_t)); i++) {
            ((uint32_t *)dst)[i] = ((uint32_t *)src)[i];
        }
    } else if (!((virtual_addr_t)dst & 0x1) && !((virtual_addr_t)src & 0x1) && !(count & 0x1)) {
        for (i = 0; i < (count / sizeof(uint16_t)); i++) {
            ((uint16_t *)dst)[i] = ((uint16_t *)src)[i];
        }
    } else {
        for (i = 0; i < (count / sizeof(uint8_t)); i++) {
            ((uint8_t *)dst)[i] = ((uint8_t *)src)[i];
        }
    }

    /* Enable timer and get end timestamp */
    tstamp = arch_board_timer_timestamp() - tstamp;
    tstamp = arch_udiv64(tstamp, 1000);
    arch_board_timer_enable();

    /* Print time taken */
    basic_ulonglong2str(time, tstamp);
    basic_puts("copy took ");
    basic_puts(time);
    basic_puts(" usecs for ");
    basic_puts(argv[3]);
    basic_puts(" bytes\n");
}

/**
 * @brief 前序打印设备树中某个节点及其全部后代（内部辅助）
 *
 * @details 循环用 `fdt_next_node()` 推进 `offset`，并与循环体共享同一个
 *          `depth` 变量：`depth` 既是循环条件（`depth >= 0`）也是缩进层数，
 *          每层缩进 4 个空格。`fdt_next_node()` 会先跳过入参节点自身的属性
 *          与 `FDT_NOP`，再在下一个 `FDT_BEGIN_NODE` 处把 `*depth` 加 1，
 *          因此第一次循环体打印的就是入参 `offset` 指向的节点本身（缩进 0），
 *          其后依次是它的子节点、孙节点……；当游标越过该节点的
 *          `FDT_END_NODE` 时 `depth` 被减成负数，循环条件不再成立，故打印
 *          范围恰好是"本节点 + 其子树"，不含兄弟节点。
 * @param[in] fdt    设备树 blob 起始地址，只读遍历
 * @param[in] offset 起始节点在结构块（struct block）内的偏移，通常由
 *                   `fdt_path_offset()` 求得
 *
 * @note `fdt_get_name()` 在偏移非法时返回 `NULL`，而 `basic_puts()` 会直接
 *       解引用参数，本函数不判空；根节点的名字是空串，所以对应输出行只剩换行。
 *       属代码现状，本批仅登记不改。
 */
static void basic_fdt_print_tree(void *fdt, int offset)
{
    int         i, depth;
    const char *name;

    for (depth = 0; (offset >= 0) && (depth >= 0); offset = fdt_next_node(fdt, offset, &depth)) {

        for (i = 0; i < depth; i++) {
            basic_puts("    ");
        }

        name = fdt_get_name(fdt, offset, NULL);
        basic_puts(name);
        basic_puts("\n");
    }
}

static char linux_cmdline[1024];    /**< 将要写进 `/chosen/bootargs` 的内核命令行；初值来自 `arch_board_linux_default_cmdline()`，可由 `linux_cmdline` 命令改写 */

/**
 * @brief `start_linux_fdt` 命令：修正设备树后直接跳转引导 Linux 内核
 *
 * @details 至少要有命令名 + 内核地址 + blob 地址（`argc >= 3`），
 *          `argc > 3`/`argc > 4` 时再取 initrd 地址与大小，四个数值全部按
 *          十六进制解析。流程为：`arch_start_linux_prep()` 做架构侧预备
 *          → 关定时器、关 CPU 中断、`arch_mmu_cleanup()` 关闭地址翻译
 *          （此后的 blob 访问都在恒等映射下进行）→ 用
 *          `basic_sprintf(cfg_str, " mem=%dM", (uint32_t)(memory_size >> 20))`
 *          把内存容量追加到 `linux_cmdline` 尾部 → `fdt_increase_size()` 就地
 *          把 blob 容量扩大 0x2000 字节 → 以 meminfo[] = { ram_start,
 *          ram_size } 调 `fdt_fixup_memory_banks()` 写 `/memory` 的
 *          `device_type` 与 `reg` → `fdt_chosen(fdt, 1, linux_cmdline)`
 *          在必要时创建 `/chosen` 并因 `force = 1` 无条件覆盖 `bootargs` →
 *          仅当 `initrd_size` 非 0 时调 `fdt_initrd()` 写 initrd 起止并登记
 *          保留内存 → `arch_board_fdt_fixup()` 做板级修正 →
 *          `arch_start_linux_jump()` 跳入内核。三个 fixup 任一失败都打印
 *          `fdt_strerror()` 后返回。
 * @param[in] argc 参数个数，含命令名本身，至少 3
 * @param[in] argv argv[1] 内核地址、argv[2] blob 地址、argv[3] 可选 initrd
 *                 地址、argv[4] 可选 initrd 大小，均为十六进制字符串
 *
 * @note 三处不校验：`fdt_increase_size()` 的返回值被丢弃，扩大失败仍继续
 *       fixup；`basic_strcat()` 向 1024 字节的 `linux_cmdline` 追加时没有长度
 *       检查；地址参数由 `basic_hexstr2ulonglong()` 解析，无法报告失败。
 *       另外 `mem=` 用的是可能被 `linux_memory_size` 改过的 `memory_size`，
 *       而 `/memory` 的 `reg` 用的是实时读取的板级容量，两者可能不一致；
 *       fixup 失败的 `return` 会把固件留在"已关定时器、已关中断、已关 MMU"
 *       的状态回到 REPL。属代码现状，本批仅登记不改。
 */
void basic_cmd_start_linux_fdt(int argc, char **argv)
{
    uint64_t kernel_addr, fdt_addr;
    uint64_t initrd_addr, initrd_size;
    int      err;
    char     cfg_str[16];
    uint64_t meminfo[2];

    if (argc < 3) {
        basic_puts("start_linux_fdt: must provide <kernel_addr> and <fdt_addr>\n");
        basic_puts("start_linux_fdt: <initrd_addr> and <initrd_size> are optional\n");
        return;
    }

    /* Parse the arguments from command line */
    kernel_addr = basic_hexstr2ulonglong(argv[1]);
    fdt_addr    = basic_hexstr2ulonglong(argv[2]);

    if (argc > 3) {
        initrd_addr = basic_hexstr2ulonglong(argv[3]);
    } else {
        initrd_addr = 0;
    }

    if (argc > 4) {
        initrd_size = basic_hexstr2ulonglong(argv[4]);
    } else {
        initrd_size = 0;
    }

    /* Do arch specific Linux prep */
    arch_start_linux_prep(kernel_addr, fdt_addr, initrd_addr, initrd_size);

    /* Disable interrupts, disable timer, and cleanup MMU */
    arch_board_timer_disable();
    basic_irq_disable();
    arch_mmu_cleanup();

    /* Pass memory size via kernel command line */
    basic_sprintf(cfg_str, " mem=%dM", (uint32_t)(memory_size >> 20));
    basic_strcat(linux_cmdline, cfg_str);

    /* Increase fdt blob size by 8KB */
    fdt_increase_size((void *)fdt_addr, 0x2000);

    meminfo[0] = arch_board_ram_start();
    meminfo[1] = arch_board_ram_size();

    /* Fillup/fixup the fdt blob with following:
     *      - initrd start, end
     *      - kernel cmd line
     *      - number of cpus
     */
    if ((err = fdt_fixup_memory_banks((void *)fdt_addr, (&meminfo[0]), (&meminfo[1]), 1))) {
        basic_printf("%s: fdt_fixup_memory_banks() failed: %s\n", __func__, fdt_strerror(err));
        return;
    }

    if ((err = fdt_chosen((void *)fdt_addr, 1, linux_cmdline))) {
        basic_printf("%s: fdt_chosen() failed: %s\n", __func__, fdt_strerror(err));
        return;
    }

    if (initrd_size) {
        if ((err = fdt_initrd((void *)fdt_addr, initrd_addr, initrd_addr + initrd_size, 1))) {
            basic_printf("%s: fdt_initrd() failed: %s\n", __func__, fdt_strerror(err));
            return;
        }
    }

    /* Do board specific fdt fixup */
    arch_board_fdt_fixup((void *)fdt_addr);

    /* Do arch specific jump to Linux */
    basic_puts("Jumping into linux ...\n");
    arch_start_linux_jump(kernel_addr, fdt_addr, initrd_addr, initrd_size);

    /* We should never reach here */
    for (;;) {
    }

    return;
}

/**
 * @brief `fdt_override_u32` 命令：覆盖设备树里某个属性的 32 位值
 *
 * @details 要求 `argc >= 4`。`argv[1]` 是 blob 地址（十六进制），`argv[2]` 是
 *          `</path/to/property>` 形式的完整属性路径，`argv[3]` 是新值——注意它
 *          走 `basic_str2int()`，即**十进制**，与本文件其他参数不同。切分方式
 *          是用 `basic_strrchr(path, '/')` 找到最后一个斜杠，就地把该字符写成
 *          `NUL`：于是 `path` 变成节点路径、`prop` 指向属性名。随后
 *          `fdt_path_offset()` 定位节点（负值即报"路径不存在"）、
 *          `fdt_get_property()` 确认属性存在，最后 `fdt_setprop()` 以 4 字节
 *          写入 `cpu_to_be32()` 转换后的大端值。
 * @param[in]     argc  参数个数，含命令名本身，至少 4
 * @param[in,out] argv  argv[1] blob 地址、argv[2] 属性路径（会被就地截断改写）、
 *                     argv[3] 十进制新值
 *
 * @note 属性值一律按 4 字节写入，原属性若是字符串或 8 字节会被静默换成
 *       4 字节；`basic_strrchr()` 不比较下标 0 处的字符，所以根节点属性
 *       （形如 `/bootargs`）会被判成"解析失败"；`fdt_get_property()` 的返回值
 *       `p` 只用于判空，取回的属性长度从未参与判断；错误信息用的是 `printf`，
 *       它是 `libfdt_env.h` 里 `basic_printf` 的宏别名。`argv[2]` 指向
 *       `basic_main()` 的命令行缓冲，被改写后该行原文不再存在（重复执行同
 *       一行命令时路径已经缺了最后的斜杠）。属代码现状，本批仅登记不改。
 */
void basic_cmd_fdt_override_u32(int argc, char **argv)
{
    const char                *path;
    uint32_t                   val;
    int                        err;
    int                        nodeoffset;
    char                      *prop;
    void                      *fdt;
    const struct fdt_property *p;

    if (argc < 4) {
        basic_puts("fdt_override_u32: must provide <fdt_addr> </path/to/property> and <value>\n");
        return;
    }

    fdt  = (void *)(virtual_addr_t)basic_hexstr2ulonglong(argv[1]);
    path = argv[2];
    val  = cpu_to_be32(basic_str2int(argv[3]));
    prop = basic_strrchr(path, '/');

    if (!prop) {
        basic_puts("*** Failed to parse node\n");
        return;
    }

    *(prop++)  = '\0';

    nodeoffset = fdt_path_offset(fdt, path);

    if (nodeoffset < 0) {
        printf("*** Path \"%s\" does not exist\n", path);
        return;
    }

    p = fdt_get_property(fdt, nodeoffset, prop, NULL);

    if (!p) {
        printf("*** Failed to find property \"%s\" of node \"%s\"\n", prop, path);
        return;
    }

    err = fdt_setprop(fdt, nodeoffset, prop, &val, sizeof(uint32_t));

    if (err) {
        printf(
            "*** Failed to set property \"%s\" of node \"%s\". "
            "Error: %i\n",
            prop, path, err);
        return;
    }
}

/**
 * @brief `fdt_print_tree` 命令：打印设备树中某节点及其子树
 *
 * @details 要求 `argc >= 3`：`argv[1]` 是 blob 地址（十六进制），`argv[2]` 是
 *          节点路径。先用 `fdt_path_offset()` 求偏移，负值时打印
 *          `*** Path "..." does not exist` 并返回，否则把偏移交给
 *          `basic_fdt_print_tree()` 逐层缩进输出。本命令只读，不修改 blob。
 * @param[in] argc 参数个数，含命令名本身，至少 3
 * @param[in] argv argv[1] blob 地址、argv[2] 节点路径，多余参数被忽略
 *
 * @note 只做 `fdt_check_header()` 之外的路径检查：blob 头部非法时
 *       `fdt_path_offset()` 返回负错误码，本函数一律报"路径不存在"，
 *       与真正的路径拼写错误无法区分；遍历不打印属性名与属性值，只打印节点名。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_fdt_print_tree(int argc, char **argv)
{
    const char *path;
    int         nodeoffset;
    void       *fdt;

    if (argc < 3) {
        basic_puts("fdt_print_tree: must provide <fdt_addr> and </path/to/node>\n");
        return;
    }

    fdt        = (void *)(virtual_addr_t)basic_hexstr2ulonglong(argv[1]);
    path       = argv[2];

    nodeoffset = fdt_path_offset(fdt, path);

    if (nodeoffset < 0) {
        printf("*** Path \"%s\" does not exist\n", path);
        return;
    }

    basic_fdt_print_tree(fdt, nodeoffset);
}

/**
 * @brief `linux_cmdline` 命令：显示或改写内核命令行
 *
 * @details `argc >= 2` 时先把 `linux_cmdline[0]` 置 0（相当于清空），再从
 *          `argv[1]` 起把每个参数用 `basic_strcat()` 追加到缓冲区，并在其后
 *          补一个空格——因此词间只有一个空格、结尾总带一个多余空格。
 *          无论是否执行改写，最后都以 `linux_cmdline = "..."` 的形式打印当前
 *          内容；`argc == 1` 就是纯查询。
 * @param[in] argc 参数个数，含命令名本身；大于等于 2 即执行改写
 * @param[in] argv argv[1] 起的每个词按顺序拼成新的命令行
 *
 * @note 拼接过程对 1024 字节的静态缓冲 `linux_cmdline[]` 没有任何长度检查，
 *       输入过长会静默越界写坏相邻内存；多个参数拼成一个命令行时不会去掉
 *       尾随空格，`basic_cmd_start_linux_fdt()` 之后还会再追加 " mem=%dM"。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_linux_cmdline(int argc, char **argv)
{
    if (argc >= 2) {
        int cnt          = 1;
        linux_cmdline[0] = 0;

        while (cnt < argc) {
            basic_strcat(linux_cmdline, argv[cnt]);
            basic_strcat(linux_cmdline, " ");
            cnt++;
        }
    }

    basic_puts("linux_cmdline = \"");
    basic_puts(linux_cmdline);
    basic_puts("\"\n");

    return;
}

/**
 * @brief `linux_memory_size` 命令：显示或改写通告给内核的内存容量
 *
 * @details 只有 `argc` 恰好等于 2 时才用 `basic_hexstr2uint(argv[1])`
 *          （十六进制）覆盖全局 `memory_size`；随后无条件打印
 *          `linux_memory_size = 0x<hex> Bytes`，数值由
 *          `basic_uint2hexstr()` 转成大写十六进制、不带前导零补齐。
 * @param[in] argc 参数个数，含命令名本身；仅等于 2 时执行修改，为 1 只查询，
 *                 大于 2 时多余参数被忽略、原值保持不变
 * @param[in] argv argv[1] 新的容量，按十六进制解析
 *
 * @note 容量被限制在 32 位：写入时显式取 `basic_hexstr2uint()` 的
 *       `uint32_t` 结果（超过 8 个十六进制位按模 2^32 截断），打印时又把
 *       `physical_size_t`（64 位平台上是 64 位）交给形参为 `uint32_t` 的
 *       `basic_uint2hexstr()`，因此 `basic_init()` 采集到的大于 4 GiB 的容量
 *       在这里既写不进也显示不全。属代码现状，本批仅登记不改。
 */
void basic_cmd_linux_memory_size(int argc, char **argv)
{
    char str[32];

    if (argc == 2) {
        memory_size = (uint32_t)basic_hexstr2uint(argv[1]);
    }

    basic_puts("linux_memory_size = 0x");
    basic_uint2hexstr(str, memory_size);
    basic_puts(str);
    basic_puts(" Bytes\n");

    return;
}

void basic_exec(char *line);

/**
 * @brief `autoexec` 命令：读取 flash 里的命令列表并逐条执行
 *
 * @details 要求 `argc == 1`。函数内的静态 `lock` 充当"不可重入"标志：正在
 *          执行 autoexec 时（列表里又写了一条 `autoexec`）只打印提示就返回。
 *          起始地址取 `arch_board_autoexec_addr()`（板级实现一般指向 NOR flash
 *          尾部的一段），用 `basic_isprintable()` 从下标 0 开始累加长度 `len`，
 *          遇到不可打印字节（含 NUL 与 flash 未编程的 0xFF）或达到缓冲上限即
 *          停止；`len` 为 0 报"找不到命令列表"、`len` 等于上限报"列表过长"，
 *          两者都 `goto unlock` 清标志后返回。正常路径把这 `len` 个字节
 *          `basic_memcpy()` 进栈上的 `buffer[]` 并补 NUL，再按 `\r`、`\n` 或
 *          NUL 切分命令，逐条打印 `autoexec(<命令>)` 后交给 `basic_exec()`
 *          执行，直到游标越过列表末尾。
 * @param[in] argc 参数个数，含命令名本身，必须为 1
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 连续换行产生的空命令同样会打印 `autoexec()` 并调用 `basic_exec("")`
 *       （后者因 `argc == 0` 什么都不做）；`lock` 是无原子保护的普通静态整数，
 *       只靠固件单线程前提成立；`buffer[]` 是 4096 字节栈数组，占用可观；
 *       列表中途的命令失败不会中断后续执行。属代码现状，本批仅登记不改。
 */
void basic_cmd_autoexec(int argc, char **argv)
{
#define BASIC_CMD_AUTOEXEC_BUF_SIZE 4096    /**< autoexec 命令列表的读取与切分缓冲上限，单位：字节（同时是栈数组大小与长度扫描的硬上限） */
    static int lock = 0;
    int        len, pos = 0;
    char      *ptr = (char *)(arch_board_autoexec_addr());
    char       buffer[BASIC_CMD_AUTOEXEC_BUF_SIZE];

    if (argc != 1) {
        basic_puts("autoexec: no parameters required\n");
        return;
    }

    /* autoexec is not recursive */
    if (lock) {
        basic_puts("ignoring autoexec calling autoexec\n");
        return;
    }

    lock = 1;

    /* determine length of command list */
    len  = 0;

    while ((len < BASIC_CMD_AUTOEXEC_BUF_SIZE) && basic_isprintable(ptr[len])) {
        len++;
    }

    /* sanity check on command list */
    if (!len) {
        basic_puts("command list not found !!!\n");
        goto unlock;
    }

    if (len >= BASIC_CMD_AUTOEXEC_BUF_SIZE) {
        basic_printf("command list len=%d too big !!!\n", len);
        goto unlock;
    }

    /* copy commands from NOR flash */
    basic_memcpy(buffer, ptr, len);
    buffer[len] = '\0';

    /* now we process them */
    while (pos < len) {
        ptr = &buffer[pos];

        /* We need to separate the commands */
        while ((buffer[pos] != '\r') && (buffer[pos] != '\n') && (buffer[pos] != 0)) {
            pos++;
        }

        buffer[pos] = '\0';
        pos++;

        /* print the command */
        basic_puts("autoexec(");
        basic_puts(ptr);
        basic_puts(")\n");
        /* execute it */
        basic_exec(ptr);
    }

unlock:
    lock = 0;

    return;
}

/**
 * @brief `go` 命令：直接跳转到给定地址当作函数执行
 *
 * @details 要求 `argc == 2`。先 `arch_board_timer_disable()` 关掉周期节拍，把
 *          `basic_hexstr2ulonglong(argv[1])` 的结果（十六进制地址）强转成
 *          `void (*)(void)` 函数指针，用 `basic_ulonglong2hexstr()` 打印目标
 *          地址后直接调用；只有目标自己返回时才会走到
 *          `arch_board_timer_enable()` 重新打开节拍。
 * @param[in] argc 参数个数，含命令名本身，必须为 2
 * @param[in] argv argv[1] 跳转地址，按十六进制解析
 *
 * @note 跳转前既不关 CPU 中断、也不清理 MMU 与定时器状态（与
 *       `basic_cmd_start_linux_fdt()` 不同），目标继承固件的中断与页表环境；
 *       地址不校验有效性、对齐与是否可执行，跳飞后固件不再返回，末尾的
 *       定时器恢复永不执行。属代码现状，本批仅登记不改。
 */
void basic_cmd_go(int argc, char **argv)
{
    char str[32];
    void (*jump)(void);

    if (argc != 2) {
        basic_puts("go: must provide destination address\n");
        return;
    }

    arch_board_timer_disable();

    jump = (void (*)(void))(virtual_addr_t)basic_hexstr2ulonglong(argv[1]);
    basic_ulonglong2hexstr(str, (virtual_addr_t)jump);
    basic_puts("Jumping to location 0x");
    basic_puts(str);
    basic_puts(" ...\n");
    jump();

    arch_board_timer_enable();
}

/**
 * @brief `reset` 命令：复位整个系统
 *
 * @details 要求 `argc == 1`；打印提示后调用 `arch_board_reset()`。由于复位
 *          理论上不返回，函数末尾再用 `for (;;)` 死循环兜住"板级实现真的
 *          返回了"这一情况。
 * @param[in] argc 参数个数，含命令名本身，必须为 1
 * @param[in] argv 参数数组，本命令不读取
 *
 * @note 板级 reset 若不生效（实现为空或返回），命令表现为永久挂死而不是
 *       退回命令行；调用前没有做 cache 回写等善后动作。
 *       属代码现状，本批仅登记不改。
 */
void basic_cmd_reset(int argc, char **argv)
{
    if (argc != 1) {
        basic_puts("reset: no parameters required\n");
        return;
    }

    basic_puts("System reset ...\n\n");

    arch_board_reset();

    for (;;) {
    }
}

#define BASIC_MAX_ARG_SIZE 32    /**< 一条命令行可切分出的参数（词）个数上限，含命令名本身 */

/**
 * @brief 解析一行命令并分派到对应的 `basic_cmd_*()` 处理函数
 *
 * @details 词法切分：从下标 0 扫描 `line`，遇到空格且当前词非空（`cnt > 0`）
 *          时把该空格改成 NUL 结束当前词；遇到非空格且 `cnt == 0`（新词的起始
 *          字符）时把它的地址记入 `argv[argc++]`；遇到 `\r` 或 `\n` 时置 NUL
 *          并结束扫描。`argv[0]` 是命令名，因此各处理函数收到的 `argc`
 *          含命令名本身。随后用一长串 `basic_strcmp()` 的 if/else 链依次匹配
 *          20 个命令名（`help`、`hi`、`hello`、`wfi_test`、四个 `mmu_*`、
 *          `timer`、`dhrystone`、`hexdump`、`copy`、`start_linux_fdt`、
 *          `fdt_override_u32`、`fdt_print_tree`、`linux_cmdline`、
 *          `linux_memory_size`、`autoexec`、`go`、`reset`）并转调对应函数；
 *          都不匹配时打印 "Unknown command"，`argc == 0`（空行或只有空格）时
 *          什么都不做。参数个数的校验不在这里，由各命令处理函数自己完成。
 * @param[in,out] line 待执行的命令行，会被就地改写（分隔空格与行尾被替换成
 *                     NUL），`argv[]` 的各项直接指向其中的字符
 *
 * @note 只认单个空格作分隔符，制表符等其它空白会被当成普通字符留在词内；
 *       词数达到 `BASIC_MAX_ARG_SIZE`（32）后扫描条件不再成立，最后一个参数
 *       会连同其后的整段文本一起保留（直到原始 NUL 才结束）；没有命令表或
 *       哈希，新增命令必须同时改这条分派链和 `basic_cmd_help()` 的手工清单。
 *       属代码现状，本批仅登记不改。
 */
void basic_exec(char *line)
{
    int   argc = 0, pos = 0, cnt = 0;
    char *argv[BASIC_MAX_ARG_SIZE];

    while (line[pos] && (argc < BASIC_MAX_ARG_SIZE)) {
        if ((line[pos] == '\r') || (line[pos] == '\n')) {
            line[pos] = '\0';
            break;
        }

        if (line[pos] == ' ') {
            if (cnt > 0) {
                line[pos] = '\0';
                cnt       = 0;
            }
        } else {
            if (cnt == 0) {
                argv[argc] = &line[pos];
                argc++;
            }

            cnt++;
        }

        pos++;
    }

    if (argc) {
        if (basic_strcmp(argv[0], "help") == 0) {
            basic_cmd_help(argc, argv);
        } else if (basic_strcmp(argv[0], "hi") == 0) {
            basic_cmd_hi(argc, argv);
        } else if (basic_strcmp(argv[0], "hello") == 0) {
            basic_cmd_hello(argc, argv);
        } else if (basic_strcmp(argv[0], "wfi_test") == 0) {
            basic_cmd_wfi_test(argc, argv);
        } else if (basic_strcmp(argv[0], "mmu_setup") == 0) {
            basic_cmd_mmu_setup(argc, argv);
        } else if (basic_strcmp(argv[0], "mmu_state") == 0) {
            basic_cmd_mmu_state(argc, argv);
        } else if (basic_strcmp(argv[0], "mmu_test") == 0) {
            basic_cmd_mmu_test(argc, argv);
        } else if (basic_strcmp(argv[0], "mmu_cleanup") == 0) {
            basic_cmd_mmu_cleanup(argc, argv);
        } else if (basic_strcmp(argv[0], "timer") == 0) {
            basic_cmd_timer(argc, argv);
        } else if (basic_strcmp(argv[0], "dhrystone") == 0) {
            basic_cmd_dhrystone(argc, argv);
        } else if (basic_strcmp(argv[0], "hexdump") == 0) {
            basic_cmd_hexdump(argc, argv);
        } else if (basic_strcmp(argv[0], "copy") == 0) {
            basic_cmd_copy(argc, argv);
        } else if (basic_strcmp(argv[0], "start_linux_fdt") == 0) {
            basic_cmd_start_linux_fdt(argc, argv);
        } else if (basic_strcmp(argv[0], "fdt_override_u32") == 0) {
            basic_cmd_fdt_override_u32(argc, argv);
        } else if (basic_strcmp(argv[0], "fdt_print_tree") == 0) {
            basic_cmd_fdt_print_tree(argc, argv);
        } else if (basic_strcmp(argv[0], "linux_cmdline") == 0) {
            basic_cmd_linux_cmdline(argc, argv);
        } else if (basic_strcmp(argv[0], "linux_memory_size") == 0) {
            basic_cmd_linux_memory_size(argc, argv);
        } else if (basic_strcmp(argv[0], "autoexec") == 0) {
            basic_cmd_autoexec(argc, argv);
        } else if (basic_strcmp(argv[0], "go") == 0) {
            basic_cmd_go(argc, argv);
        } else if (basic_strcmp(argv[0], "reset") == 0) {
            basic_cmd_reset(argc, argv);
        } else {
            basic_puts("Unknown command\n");
        }
    }
}

#define BASIC_MAX_CMD_STR_SIZE 256    /**< REPL 单行命令的缓冲长度，单位：字节（也是传给 `basic_gets()` 的 `maxwidth`） */

/**
 * @brief 测试固件的命令行主循环（在用户模式下执行）
 *
 * @details 先用 `arch_board_linux_default_cmdline()` 把板级缺省命令行填进
 *          1024 字节的静态缓冲 `linux_cmdline`，再打印
 *          `<板名> Basic Firmware` 标题。随后取 `arch_board_boot_delay()`：
 *          等于 `0xffffffff` 表示关闭 autoboot，只打印一行提示；否则进入倒计时，
 *          每轮先把剩余时间用 `basic_int2str()` 打进 `line` 并输出提示，再在
 *          1e9 纳秒（1 秒）窗口内"空转 10000 次 + 轮询 `basic_can_getc()`"，
 *          一旦有键输入就读掉该字符并跳出倒计时；倒计时自然走完
 *          （`boot_delay` 减到 0，含初值本来就是 0 的板子）时自动执行一条
 *          "autoexec"。最后进入 REPL：打印 `basic# ` 提示符 →
 *          `basic_gets(line, BASIC_MAX_CMD_STR_SIZE, '\n')` 取一行 →
 *          `basic_exec(line)` 执行，无限循环且不提供退出途径。
 *
 * @note `boot_delay` 的单位由板级实现决定，本函数固定按"每个单位等满 1e9
 *       纳秒"处理（即当作秒），而各 `arch_board_boot_delay()` 的说明写的是毫秒；
 *       `for (i = 0; i < 10000; i++) {}` 不含 volatile 访问，高优化级别下可能被
 *       整体删除，轮询节奏因此依赖编译选项；倒计时阶段复用了 REPL 的 `line`
 *       缓冲作数字输出；`basic_gets()` 写满 256 个字符后还会在 `line[256]`
 *       补一个 NUL，即越界 1 字节（见 `basic_stdio.c` 中该函数的说明）。
 *       属代码现状，本批仅登记不改。
 */
void basic_main(void)
{
    uint64_t tstamp;
    uint32_t i, key_pressed, boot_delay;
    char     line[BASIC_MAX_CMD_STR_SIZE];

    /* Setup board specific linux default cmdline */
    arch_board_linux_default_cmdline(linux_cmdline, sizeof(linux_cmdline));

    basic_puts(arch_board_name());
    basic_puts(" Basic Firmware\n\n");

    boot_delay = arch_board_boot_delay();

    if (boot_delay == 0xffffffff) {
        basic_puts("autoboot: disabled\n\n");
    } else {
        basic_puts("autoboot: enabled\n");

        while (boot_delay) {
            basic_int2str(line, (int)boot_delay);
            basic_puts("autoboot: waiting for ");
            basic_puts(line);
            basic_puts(" secs (press any key)\n");
            key_pressed = 0;
            tstamp      = arch_board_timer_timestamp();

            while ((arch_board_timer_timestamp() - tstamp) < 1000000000) {
                for (i = 0; i < 10000; i++) {
                }

                if (basic_can_getc()) {
                    basic_getc();
                    key_pressed = 1;
                    break;
                }
            }

            if (key_pressed) {
                break;
            }

            boot_delay--;
        }

        basic_puts("\n");

        if (!boot_delay) {
            basic_strcpy(line, "autoexec\n");
            basic_exec(line);
        }
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (1) {
        basic_puts("basic# ");

        basic_gets(line, BASIC_MAX_CMD_STR_SIZE, '\n');

        basic_exec(line);
    }
}
