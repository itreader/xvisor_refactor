/**
 * Copyright (c) 2012 Himanshu Chauhan.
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
 * @file cpu_apic.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Local APIC programming.
 */

#include <acpi.h>
#include <arch_barrier.h>
#include <arch_cpu.h>
#include <arch_io.h>
#include <cpu_apic.h>
#include <cpu_features.h>
#include <cpu_interrupts.h>
#include <cpu_mmu.h>
#include <libs/stringlib.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <vmm_wall_clock.h>

#include <timers/timer.h>
#include <tsc.h>

#define ENABLE_TIMER_TRACE 1

#undef DEBUG_IOAPIC

#ifdef DEBUG_IOAPIC
#define debug_print(fmt, args...) vmm_printf("ioapic: " fmt, ##args);
#else
#define debug_print(fmnt, args...)                                                                                                                   \
    {                                                                                                                                                \
    }
#endif

#if ENABLE_TIMER_TRACE
#define MAX_TRACE_ELEMENTS 2048

typedef struct timer_irq_trace_element {
    uint64_t tsc_val;
    uint64_t init_val;
    uint64_t cc_val;
    uint64_t res;
} timer_irq_te_t;

typedef struct timer_trace_element {
    uint64_t timer_val;
    uint64_t tsc_val;
    uint64_t cc_val;
    uint64_t esr_val;
    uint64_t lvt_val;
} timer_te_t;

typedef struct timer_trace {
    uint32_t       trace_index;
    uint32_t       trace_irq_index;
    uint32_t       wraps;
    uint32_t       irq_wraps;
    uint32_t       irqs;
    timer_te_t     trace_buf[MAX_TRACE_ELEMENTS];
    timer_irq_te_t trace_irq_buf[MAX_TRACE_ELEMENTS];
} timer_trace_t;

static timer_trace_t timer_trace;

/**
 * @brief 初始化 LAPIC 定时器追踪环形缓冲区
 *
 * @details 全零清空 timer_trace（含编程追踪与中断追踪两个环形缓冲及计数字段），
 *          启用 ENABLE_TIMER_TRACE 时由 trace_timer/trace_timer_irq 使用。
 */
void init_trace_timer(void)
{
    memset(&timer_trace, 0, sizeof(timer_trace));
}

/**
 * @brief 记录一次定时器编程（arm）过程的追踪信息
 *
 * @param next 下一次定时事件设置的倒计数初值
 * @param tsc 记录时刻的 TSC 值
 * @param cc LAPIC 定时器当前计数值（CCR）
 * @param esr LAPIC 错误状态寄存器值（ESR）
 * @param lvt LAPIC 定时器本地向量表寄存器值（LVTTR）
 *
 * @details 追踪信息写入环形缓冲区 trace_buf，缓冲区写满后
 *          回绕并递增 wraps 计数。
 */
void trace_timer(uint64_t next, uint64_t tsc, uint64_t cc, uint64_t esr, uint64_t lvt)
{
    timer_te_t *te = &timer_trace.trace_buf[timer_trace.trace_index];

    te->timer_val  = next;
    te->tsc_val    = tsc;
    te->cc_val     = cc;
    te->esr_val    = esr;
    te->lvt_val    = lvt;

    timer_trace.trace_index++;
    timer_trace.trace_index %= MAX_TRACE_ELEMENTS;

    if (timer_trace.trace_index == 0) {
        timer_trace.wraps++;
    }
}

/**
 * @brief 记录一次 LAPIC 定时器中断进入时的追踪信息
 *
 * @param tsc 中断进入时刻的 TSC 值
 * @param cc 中断进入时 LAPIC 定时器当前计数值（CCR）
 * @param init 中断进入时 LAPIC 定时器初始计数值（ICR）
 *
 * @details 追踪信息写入环形缓冲区 trace_irq_buf，缓冲区写满后
 *          回绕并递增 irq_wraps 计数，同时累加 irqs 总计数。
 */
void trace_timer_irq(uint64_t tsc, uint64_t cc, uint64_t init)
{
    timer_irq_te_t *tie = &timer_trace.trace_irq_buf[timer_trace.trace_irq_index];

    tie->tsc_val        = tsc;
    tie->cc_val         = cc;
    tie->init_val       = init;

    timer_trace.irqs++;
    timer_trace.trace_irq_index++;
    timer_trace.trace_irq_index %= MAX_TRACE_ELEMENTS;

    if (timer_trace.trace_irq_index == 0) {
        timer_trace.irq_wraps++;
    }
}

#else
/**
 * @brief 初始化 LAPIC 定时器追踪环形缓冲区（关闭 ENABLE_TIMER_TRACE 时的空实现）
 *
 * @details 未启用追踪时无需清理 timer_trace，函数体为空。
 */
void init_trace_timer(void) {}

/**
 * @brief 定时器编程追踪（关闭 ENABLE_TIMER_TRACE 时的空实现）
 *
 * @param next 下一次定时事件设置的倒计数初值
 * @param tsc 记录时刻的 TSC 值
 * @param cc LAPIC 定时器当前计数值（CCR）
 * @param esr LAPIC 错误状态寄存器值（ESR）
 * @param lvt LAPIC 定时器本地向量表寄存器值（LVTTR）
 */
void trace_timer(uint64_t next, uint64_t tsc, uint64_t cc, uint64_t esr, uint64_t lvt) {}

/**
 * @brief 定时器中断追踪（关闭 ENABLE_TIMER_TRACE 时的空实现）
 *
 * @param tsc 中断进入时刻的 TSC 值
 * @param cc 中断进入时 LAPIC 定时器当前计数值（CCR）
 * @param init 中断进入时 LAPIC 定时器初始计数值（ICR）
 */
void trace_timer_irq(uint64_t tsc, uint64_t cc, uint64_t init) {}
#endif /* ENABLE_TIMER_TRACE */

/* FIXME we should spread the irqs across as many priority levels as possible
 * due to buggy hw */
#define LAPIC_VECTOR(irq)       (IRQ0_VECTOR + (irq))

#define IOAPIC_IRQ_STATE_MASKED 0x1

/* currently only 2 interrupt priority levels are used */
#define SPL0                    0x0
#define SPLHI                   0xF

#define IOAPIC_IOREGSEL         0x0
#define IOAPIC_IOWIN            0x10
#define NR_IOAPIC               8
#define NR_IOAPIC_IRQ           24

/* FIXME: SMP */
DEFINE_PER_CPU(struct cpu_lapic, lapic);
struct cpu_ioapic io_apic[NR_IOAPIC];
uint32_t          nioapics;
static int        apic_setup_done = 0;

/**
 * @brief 屏蔽传统 8259A 中断控制器
 *
 * @details 向主片与从片的 OCW1（中断屏蔽寄存器，端口 INT_CTLMASK/INT2_CTLMASK）
 *          写入 0xFF 屏蔽全部 IRQ，并对主片屏蔽寄存器回读一次以确保写入生效。
 */
void i8259_disable(void)
{
    vmm_outb(0xFF, INT2_CTLMASK);
    vmm_outb(0xFF, INT_CTLMASK);
    vmm_inb(INT_CTLMASK);
}

/**
 * @brief 通过 CPUID 判断本地 APIC 是否存在
 *
 * @return CPUID 基础特性叶 EDX 中的 APIC 存在标志位（非 0 表示存在）
 */
static uint32_t is_lapic_present(void)
{
    uint32_t a, b, c, d;

    cpuid(CPUID_BASE_FEATURES, &a, &b, &c, &d);

    return (d & CPUID_BASE_FEAT_BIT(FEATURES, EDX, APIC));
}

/**
 * @brief 读取 LAPIC 寄存器
 *
 * @param base LAPIC 寄存器的虚拟地址
 * @return 该 32 位寄存器的值
 */
static inline uint32_t lapic_read(virtual_addr_t base)
{
    return vmm_readl((void *)base);
}

/**
 * @brief 写入 LAPIC 寄存器
 *
 * @param base LAPIC 寄存器的虚拟地址
 * @param val 要写入的 32 位值
 */
static inline void lapic_write(virtual_addr_t base, uint32_t val)
{
    vmm_writel(val, (void *)base);
}

/**
 * @brief 读取 IOAPIC 寄存器
 *
 * @param ioa_base IOAPIC MMIO 基地址（虚拟地址）
 * @param reg 寄存器偏移（仅低 8 位有效），先写入 IOREGSEL 再从 IOWIN 读出
 * @return IOWIN 窗口返回的 32 位寄存器值
 */
static uint32_t ioapic_read(virtual_addr_t ioa_base, uint32_t reg)
{
    vmm_writel((reg & 0xff), (void *)(ioa_base + IOAPIC_IOREGSEL));
    return vmm_readl((void *)(ioa_base + IOAPIC_IOWIN));
}

/**
 * @brief 写入 IOAPIC 寄存器
 *
 * @param ioa_base IOAPIC MMIO 基地址（虚拟地址）
 * @param reg 寄存器偏移，写入 IOREGSEL 选择寄存器
 * @param val 要写入 IOWIN 窗口的 32 位值
 */
static void ioapic_write(virtual_addr_t ioa_base, uint8_t reg, uint32_t val)
{
    vmm_writel(reg, (void *)(ioa_base + IOAPIC_IOREGSEL));
    vmm_writel(val, (void *)(ioa_base + IOAPIC_IOWIN));
}

/**
 * @brief 使能 IOAPIC 的指定引脚（清除重定向表项掩码位）
 *
 * @param ioapic_addr IOAPIC MMIO 基地址（虚拟地址）
 * @param pin 引脚（重定向表项）编号
 */
static void ioapic_enable_pin(virtual_addr_t ioapic_addr, int pin)
{
    uint32_t lo = ioapic_read(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2);

    lo &= ~APIC_ICR_INT_MASK;
    ioapic_write(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2, lo);
}

/**
 * @brief 屏蔽 IOAPIC 的指定引脚（置位重定向表项掩码位）
 *
 * @param ioapic_addr IOAPIC MMIO 基地址（虚拟地址）
 * @param pin 引脚（重定向表项）编号
 */
static void ioapic_disable_pin(virtual_addr_t ioapic_addr, int pin)
{
    uint32_t lo = ioapic_read(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2);

    lo |= APIC_ICR_INT_MASK;
    ioapic_write(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2, lo);
}

/**
 * @brief IOAPIC 中断掩码回调（IRQ chip 的 irq_mask 操作）
 *
 * @param irq 宿主中断描述结构，其 chip_data 指向所属的 cpu_ioapic
 *
 * @details 通过屏蔽该中断对应 IOAPIC 引脚的重定向表项实现掩码。
 */
static void ioapic_irq_mask(vmm_host_irq_t *irq)
{
    struct cpu_ioapic *ioapic = irq->chip_data;

    ioapic_disable_pin(ioapic->vaddr, irq->num);
}

/**
 * @brief IOAPIC 中断解除掩码回调（IRQ chip 的 irq_unmask 操作）
 *
 * @param irq 宿主中断描述结构，其 chip_data 指向所属的 cpu_ioapic
 *
 * @details 通过使能该中断对应 IOAPIC 引脚的重定向表项解除掩码。
 */
static void ioapic_irq_unmask(vmm_host_irq_t *irq)
{
    struct cpu_ioapic *ioapic = irq->chip_data;

    ioapic_enable_pin(ioapic->vaddr, irq->num);
}

/**
 * @brief 向本地 APIC 发送中断结束命令（EOI）
 *
 * @param irq 宿主中断描述结构（当前未使用）
 *
 * @details LAPIC 的 EOI 与具体中断号无关，直接对当前 CPU 的
 *         LAPIC EOI 寄存器写 0 即可。
 */
static void lapic_irq_eoi(vmm_host_irq_t *irq)
{
    lapic_write(LAPIC_EOI(this_cpu(lapic).vbase), 0);
}

#ifdef DEBUG_IOAPIC

/**
 * @brief 读取 IOAPIC 重定向表的 64 位表项（仅调试构建）
 *
 * @details 按 IOAPIC_REDIR_TABLE + pin*2 计算低/高 32 位寄存器索引，分别通过
 *          IOREGSEL/IOWIN 间接读取出后拼成 64 位表项。
 *
 * @param[in] ioapic_addr IOAPIC MMIO 基地址（虚拟地址）
 * @param[in] pin 引脚（重定向表项）编号
 *
 * @return 该引脚的重定向表项值
 */
static uint64_t ioapic_read_irt_entry(virtual_addr_t ioapic_addr, int pin)
{
    uint8_t  hia = IOAPIC_REDIR_TABLE + pin * 2;
    uint8_t  loa = hia++;
    uint64_t val;

    uint32_t hi = ioapic_read(ioapic_addr, hia);
    uint32_t lo = ioapic_read(ioapic_addr, loa);

    val         = (uint64_t)(((uint64_t)hi) << 32 | (lo & 0xFFFFFFFFUL));

    return val;
}
#endif

/**
 * @brief 写入 IOAPIC 重定向表项（64 位）
 *
 * @param ioapic_addr IOAPIC MMIO 基地址（虚拟地址）
 * @param pin 引脚（重定向表项）编号
 * @param entry 要写入的 64 位重定向表项值，按先低 32 位后高 32 位写入
 * @return 恒返回 VMM_OK
 */
static int ioapic_write_irt_entry(virtual_addr_t ioapic_addr, int pin, uint64_t entry)
{
    uint8_t  hia = IOAPIC_REDIR_TABLE + pin * 2;
    uint8_t  loa = hia++;
    uint32_t lo  = (uint32_t)(entry & 0xFFFFFFFFUL);
    uint32_t hi  = (uint32_t)((entry >> 32) & 0xFFFFFFFFUL);

    ioapic_write(ioapic_addr, loa, lo);
    ioapic_write(ioapic_addr, hia, hi);

    return VMM_OK;
}

#ifdef DEBUG_IOAPIC

/**
 * @brief 打印 IOAPIC 全部重定向表项（仅调试构建）
 *
 * @details 逐引脚读取 64 位重定向表项，按 "PIN/高 32 位/低 32 位" 的格式输出，
 *          用于排查中断路由问题。
 *
 * @param[in] ioapic_addr IOAPIC MMIO 基地址（虚拟地址）
 */
static void ioapic_dump_redirect_table(virtual_addr_t ioapic_addr)
{
    int      pin;
    uint64_t val;

    vmm_printf("Dumping IOAPIC redirection table:\n");
    vmm_printf("    PIN                VALUE\n");
    vmm_printf("============================\n");

    for (pin = 0; pin < NR_IOAPIC_PINS; pin++) {
        val = ioapic_read_irt_entry(ioapic_addr, pin);
        vmm_printf("PIN: %d HI: %x LO: %x\n", pin, (val >> 32), (val & 0xFFFFFFFFUL));
    }
}
#endif

/**
 * @brief 将指定 IOAPIC 中断路由到给定的 CPU 中断向量
 *
 * @param ioapic 目标 IOAPIC 结构
 * @param irq IOAPIC 引脚/中断号
 * @param vector 路由目标的中断向量号
 * @return 成功返回 VMM_OK；irq 或 vector 越界、写表项失败时返回 VMM_ERR_FAIL
 *
 * @details 写入的表项为边沿触发、物理目标模式、初始处于掩码状态。
 */
static int ioapic_route_irq_to_vector(struct cpu_ioapic *ioapic, uint32_t irq, uint32_t vector)
{
    union ioapic_irt_entry entry;

    entry.val          = 0;
    entry.bits.intvec  = vector;
    entry.bits.delmod  = 0;
    entry.bits.destmod = 0;
    entry.bits.trigger = 0;
    entry.bits.mask    = 1;
    entry.bits.dest    = 0;

    if (irq >= NR_IOAPIC_IRQ || vector >= CONFIG_HOST_IRQ_COUNT) {
        return VMM_ERR_FAIL;
    }

    if (ioapic_write_irt_entry(ioapic->vaddr, irq, entry.val) != VMM_OK) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 设置 IOAPIC 的 ID
 *
 * @param addr IOAPIC MMIO 基地址（虚拟地址）
 * @param id IOAPIC 编号，左移 24 位后写入 IOAPIC_ID 寄存器
 */
void ioapic_set_id(uint32_t addr, uint32_t id)
{
    ioapic_write(addr, IOAPIC_ID, id << 24);
}

/**
 * @brief 启用 IOAPIC 并断开传统 8259 中断通路
 *
 * @details 先调用 i8259_disable() 屏蔽 8259 全部中断，再通过 IMCR（端口 0x22
 *          选寄存器 0x70、端口 0x23 写 0x01）把中断投递从 8259 切换到 APIC。
 */
void ioapic_enable(void)
{
    i8259_disable();

    /* Select IMCR and disconnect 8259s. */
    vmm_outb(0x70, 0x22);
    vmm_outb(0x01, 0x23);
}

/**
 * @brief 从设备树探测 IOAPIC 并初始化其基地址、ID 与引脚数
 *
 * @param nr_ioapics 输出参数，返回探测到的 IOAPIC 数量
 *                   （非 SMP 配置下强制置为 1；SMP 配置下指针可为 NULL）
 * @return 成功返回 VMM_OK；找不到 APIC 节点返回 VMM_ERR_NODEV；
 *         设备树读取失败时返回对应错误码
 */
int detect_ioapics(uint32_t *nr_ioapics)
{
    uint32_t                val;
    int                     ret = VMM_OK;
    vmm_device_tree_node_t *node;
    char                    apic_nm[512];
    uint32_t                n = 0;

    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_MOTHERBOARD_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
                                   "APIC");

    if (!node) {
        return VMM_ERR_NODEV;
    }

    ret = vmm_device_tree_read_u32(node, VMM_DEVICE_TREE_NR_IOAPIC_ATTR_NAME, &val);
    vmm_device_tree_dref_node(node);

    if (ret) {
        return ret;
    }

#if !defined(CONFIG_SMP)
    *nr_ioapics = 1;
#else

    if (nr_ioapics) {
        *nr_ioapics = val;
    }

#endif

    while (n < val) {
        vmm_sprintf(
            apic_nm,
            VMM_DEVICE_TREE_PATH_SEPARATOR_STRING        VMM_DEVICE_TREE_MOTHERBOARD_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
            "APIC" VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_IOAPIC_NODE_FMT,
            n);

        node = vmm_device_tree_getnode(apic_nm);
        BUG_ON(node == NULL);

        ret = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_IOAPIC_PADDR_ATTR_NAME, &io_apic[n].paddr);
        vmm_device_tree_dref_node(node);

        if (ret) {
            return ret;
        }

        vmm_snprintf((char *)&io_apic[n].name, APIC_NAME_LEN, "IOAPIC-%d", n);
        io_apic[n].id    = n;
        io_apic[n].vaddr = vmm_host_iomap(io_apic[n].paddr, PAGE_SIZE);
        io_apic[n].pins  = ((ioapic_read(io_apic[n].vaddr, IOAPIC_VERSION) & 0xff0000) >> 16) + 1;
        ioapic_set_id(io_apic[n].vaddr, n);
        n++;
    }

    return ret;
}

/**
 * @brief 为某个 IOAPIC 引脚建立到 CPU 向量的路由并注册宿主中断芯片
 *
 * @param ioapic 目标 IOAPIC 结构
 * @param irq IOAPIC 引脚/中断号
 * @param vector 路由目标的中断向量号
 * @return 恒返回 VMM_OK
 */
static int setup_ioapic_irq_route(struct cpu_ioapic *ioapic, uint32_t irq, uint32_t vector)
{
    /* route the IOAPIC pins to vectors on CPU */
    ioapic_route_irq_to_vector(ioapic, irq, vector);

    /* Host IRQ setup. */
    ioapic->irq_chip[irq].name       = &ioapic->name[0];
    ioapic->irq_chip[irq].irq_mask   = &ioapic_irq_mask;
    ioapic->irq_chip[irq].irq_unmask = &ioapic_irq_unmask;
    ioapic->irq_chip[irq].irq_eoi    = &lapic_irq_eoi;

    /* register this IOAPIC with host IRQ */
    vmm_host_irq_set_chip(irq, &ioapic->irq_chip[irq]);
    vmm_host_irq_set_chip_data(irq, ioapic);
    vmm_host_irq_set_handler(irq, vmm_handle_fast_eoi);

    return VMM_OK;
}

#define IOAPIC_IRQ_TO_VECTOR(_ioapic_id, _irq) ((IOAPIC_IRQ_BASE * (_ioapic_id + 1)) + _irq)

/**
 * @brief 探测并初始化所有 IOAPIC，完成中断路由后启用 IOAPIC
 *
 * @return 恒返回 VMM_OK（探测失败时由 BUG_ON 断言）
 */
static int setup_ioapic(void)
{
    int i, nr;

    /* Read from device tree about presence of IOAPICs
     * Can't live without? IOAPIC? Shame!! */
    BUG_ON(detect_ioapics(&nioapics));

    for (nr = 0; nr < nioapics; nr++) {
        for (i = 0; i < NR_IOAPIC_IRQ; i++) {
            setup_ioapic_irq_route(&io_apic[nr], i, IOAPIC_IRQ_TO_VECTOR(nr, i));
        }
    }

#ifdef DEBUG_IOPIC
    ioapic_dump_redirect_table(io_apic[0].vaddr);
#endif

    ioapic_enable();

    return VMM_OK;
}

/**
 * @brief 使能当前 CPU 的本地 APIC 并完成寄存器初始配置
 *
 * @param cpu CPU 编号，写入逻辑目的寄存器（LDR）的高字节
 * @return 恒返回 1，表示使能完成
 *
 * @details 依次配置任务优先级、使能 APIC 并设置伪中断向量、逻辑目的、
 *          目的格式、错误向量，按版本掩码定时器/性能计数器/热传感器
 *          等 LVT 条目，最后发送一次 EOI。
 */
int lapic_enable(unsigned cpu)
{
    uint32_t val, nlvt;

    /* set the highest priority for ever */
    lapic_write(LAPIC_TPR(this_cpu(lapic).vbase), 0x0);

    /* clear error state register. */
    // val = lapic_errstatus();

    /* Enable Local APIC and set the spurious vector to 0xff. */
    val = lapic_read(LAPIC_SIVR(this_cpu(lapic).vbase));
    val |= APIC_ENABLE | APIC_SPURIOUS_INT_VECTOR;
    val &= ~APIC_FOCUS_DISABLED;
    lapic_write(LAPIC_SIVR(this_cpu(lapic).vbase), val);
    (void)lapic_read(LAPIC_SIVR(this_cpu(lapic).vbase));

    /* Program Logical Destination Register. */
    val = lapic_read(LAPIC_LDR(this_cpu(lapic).vbase)) & ~0xFF000000;
    val |= (cpu & 0xFF) << 24;
    lapic_write(LAPIC_LDR(this_cpu(lapic).vbase), val);

    /* Program Destination Format Register for Flat mode. */
    val = lapic_read(LAPIC_DFR(this_cpu(lapic).vbase)) | 0xF0000000;
    lapic_write(LAPIC_DFR(this_cpu(lapic).vbase), val);

    val = lapic_read(LAPIC_LVTER(this_cpu(lapic).vbase)) & 0xFFFFFF00;
    lapic_write(LAPIC_LVTER(this_cpu(lapic).vbase), val);

    nlvt = (lapic_read(LAPIC_VERSION(this_cpu(lapic).vbase)) >> 16) & 0xFF;

    if (nlvt >= 4) {
        val = lapic_read(LAPIC_LVTTMR(this_cpu(lapic).vbase));
        lapic_write(LAPIC_LVTTMR(this_cpu(lapic).vbase), val | APIC_ICR_INT_MASK);
    }

    if (nlvt >= 5) {
        val = lapic_read(LAPIC_LVTPCR(this_cpu(lapic).vbase));
        lapic_write(LAPIC_LVTPCR(this_cpu(lapic).vbase), val | APIC_ICR_INT_MASK);
    }

    /* setup TPR to allow all interrupts. */
    val = lapic_read(LAPIC_TPR(this_cpu(lapic).vbase));
    /* accept all interrupts */
    lapic_write(LAPIC_TPR(this_cpu(lapic).vbase), val & ~0xFF);

    (void)lapic_read(LAPIC_SIVR(this_cpu(lapic).vbase));

    lapic_write(LAPIC_EOI(this_cpu(lapic).vbase), 0);

    return 1;
}

/**
 * @brief 初始化当前 CPU 的本地 APIC（映射基地址并读取版本信息）
 *
 * @param cpu CPU 编号，透传给 lapic_enable()
 * @return 恒返回 VMM_OK（APIC 不存在或映射失败时由 BUG_ON 断言）
 */
static int setup_lapic(int cpu)
{
    /* Configuration says that  support APIC but its not present! */
    BUG_ON(!is_lapic_present());

    this_cpu(lapic).msr = cpu_read_msr(MSR_IA32_APICBASE);

    init_trace_timer();

    if (!APIC_ENABLED(this_cpu(lapic).msr)) {
        this_cpu(lapic).msr |= (0x1UL << 11);
        cpu_write_msr(MSR_IA32_APICBASE, this_cpu(lapic).msr);
    }

    INIT_SPIN_LOCK(&this_cpu(lapic).lock);

    this_cpu(lapic).pbase = (APIC_BASE(this_cpu(lapic).msr) << 12);

    /* remap base */
    this_cpu(lapic).vbase = vmm_host_iomap(this_cpu(lapic).pbase, PAGE_SIZE);

    BUG_ON(unlikely(this_cpu(lapic).vbase == 0));

    this_cpu(lapic).version    = lapic_read(LAPIC_VERSION(this_cpu(lapic).vbase));

    this_cpu(lapic).integrated = IS_INTEGRATED_APIC(this_cpu(lapic).version);
    this_cpu(lapic).nr_lvt     = NR_LVT_ENTRIES(this_cpu(lapic).version);

    lapic_enable(cpu);

    return VMM_OK;
}

/**
 * @brief 初始化本地 APIC 与 IO APIC（仅 BSP 调用 IOAPIC 部分）
 *
 * @return 恒返回 VMM_OK
 */
int apic_init(void)
{
    setup_lapic(0);
    setup_ioapic(); /* in SMP only BSP should do it */

    apic_setup_done = 1;

    return VMM_OK;
}

/******************************/
/* LAPIC TIMER INITIALIZATION */
/******************************/
static void lapic_set_timer_count(uint32_t count, int periodic);
static void lapic_stop_timer(void);

struct lapic_timer {
    uint8_t             timer_name[APIC_NAME_LEN];
    uint32_t            timer_cpu;
    uint32_t            freq_khz;
    uint32_t            armed;
    struct cpu_lapic   *lapic;
    vmm_host_irq_chip_t irq_chip;
    vmm_clock_chip_t    clock_chip;
    vmm_clocksource_t   clock_src;
} lapic_sys_timer = {0};

#ifdef CONFIG_USE_DEADLINE_TSC

/**
 * @brief 查询 CPU 是否支持 TSC deadline 定时器
 *
 * @details 执行 CPUID 基础特性叶（叶 1），检查 ECX 中的 TSC deadline 特性位。
 *
 * @return 特性位置位返回非 0，否则返回 0
 */
int is_tsc_deadline_supported(void)
{
    uint32_t a, b, c, d;

    cpuid(CPUID_BASE_FEATURES, &a, &b, &c, &d);

    return (c & CPUID_FEAT_ECS_TSCDL);
}
#endif

/**
 * @brief LAPIC 定时器中断处理函数
 *
 * @param irq_no 触发本次处理的中断号（当前未使用）
 * @param dev 指向 struct lapic_timer 的私有数据指针
 * @return 已注册事件处理器时返回 VMM_IRQ_HANDLED，否则返回 VMM_IRQ_NONE
 */
static vmm_irq_return_t lapic_clock_chip_irq_handler(int irq_no, void *dev)
{
    struct lapic_timer *timer = (struct lapic_timer *)dev;
    uint64_t            cc, init;

    cc   = lapic_read(LAPIC_TIMER_CCR(this_cpu(lapic).vbase));
    init = lapic_read(LAPIC_TIMER_ICR(this_cpu(lapic).vbase));
    trace_timer_irq(get_tsc_serialized(), cc, init);

#ifndef CONFIG_USE_DEADLINE_TSC

    /* when using incremental count mode, just set the count
     * to zero and set the mask */
    if (!this_cpu(lapic).deadline_supported) {
        lapic_stop_timer();
    }

#endif

    if (unlikely(!timer->clock_chip.event_handler)) {
        return VMM_IRQ_NONE;
    }

    /* call the event handler */
    timer->clock_chip.event_handler(&timer->clock_chip);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 设置 LAPIC 时钟芯片的工作模式
 *
 * @param mode 目标时钟芯片模式；周期模式与未使用/关闭/默认模式均触发断言，
 *             单次触发（ONESHOT）模式无需额外操作直接返回
 * @param cc 时钟芯片结构指针（为空时断言）
 */
static void lapic_clock_chip_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{
    BUG_ON(cc == NULL);

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            /* Not supported currently */
            BUG_ON(0);
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
            /* Nothing to be done for being one shot */
            return;

        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        default:
            /* See later */
            BUG_ON(0);
            break;
    }
}

/**
 * @brief 装载（arm）LAPIC 定时器：清除 LVT 定时器条目的掩码位
 *
 * @param timer LAPIC 定时器结构，置其 armed 标志为 1
 * @return 恒返回 VMM_OK
 */
static int lapic_arm_timer(struct lapic_timer *timer)
{
    uint32_t lvt;
    uint32_t flags;

    vmm_spin_lock_irq_save(&this_cpu(lapic).lock, flags);

    lvt = lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase));
    lvt &= ~APIC_LVT_MASKED;
    lapic_write(LAPIC_LVTTR(this_cpu(lapic).vbase), lvt);
    timer->armed = 1;
    vmm_spin_unlock_irq_restore(&this_cpu(lapic).lock, flags);

    return VMM_OK;
}

/**
 * @brief 卸载（disarm）LAPIC 定时器：置位 LVT 定时器条目的掩码位
 *
 * @param timer LAPIC 定时器结构，置其 armed 标志为 0
 * @return 恒返回 VMM_OK
 */
static __unused int lapic_disarm_timer(struct lapic_timer *timer)
{
    uint32_t lvt;
    uint32_t flags;

    vmm_spin_lock_irq_save(&this_cpu(lapic).lock, flags);

    lvt = lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase));
    lvt |= APIC_LVT_MASKED;
    lapic_write(LAPIC_LVTTR(this_cpu(lapic).vbase), lvt);
    timer->armed = 0;
    vmm_spin_unlock_irq_restore(&this_cpu(lapic).lock, flags);

    return VMM_OK;
}

#ifdef CONFIG_USE_DEADLINE_TSC

/**
 * @brief 以 TSC deadline 方式设置 LAPIC 定时器到期时刻
 *
 * @details 取当前 TSC 加上相对延时 next 写入 MSR_IA32_TSC_DEADLINE；由于写入
 *          前可能已被中断打断导致目标时刻过期（硬件会忽略过期值），写完再次
 *          读取 TSC 校验，若 TSC 已超过目标值则重算重试，最多 5 次，仍未成功
 *          则 BUG_ON 断言。
 *
 * @param[in] next 相对当前时刻的延时（TSC 周期数）
 *
 * @return 恒返回 VMM_OK
 */
static int lapic_set_deadline(uint64_t next)
{
    uint64_t res;
    uint32_t nr_tries = 5;

    /* This can be racey. So try for 5 times */
_tryagain:
    res = get_tsc_serialized();
    res += next;
    cpu_write_msr(MSR_IA32_TSC_DEADLINE, res);
    next = get_tsc_serialized();

    if (next > res) {
        BUG_ON(!nr_tries);
        nr_tries--;
        goto _tryagain;
    }

    return VMM_OK;
}
#endif

/**
 * @brief 以单次触发（one-shot）模式设置 LAPIC 定时器初始计数
 *
 * @param next 倒计数初值，写入定时器初始计数寄存器（ICR）
 * @return 恒返回 VMM_OK
 */
static int lapic_set_icr(uint64_t next)
{
    /* set the timer in one-shot mode. */
    /* xvisor doesn't use periodic mode. */
    lapic_set_timer_count(next, 0);

    return VMM_OK;
}

/**
 * @brief 时钟芯片接口：设置下一次定时器事件
 *
 * @param next 距下次事件的倒计数值（周期数）
 * @param cc 时钟芯片结构指针（由 container_of 还原出 lapic_timer）
 * @return 非 Deadline 路径返回 lapic_set_icr() 的结果（VMM_OK）；
 *         Deadline 路径返回 lapic_set_deadline() 的结果
 *
 * @note 定时器未装载时先调用 lapic_arm_timer() 装载；操作前后
 *       以当前 CPU 的 lapic 自旋锁保护（Deadline 提前返回路径
 *       未释放该锁，见代码疑点报告）。
 */
static int lapic_clock_chip_set_next_event(uint64_t next, vmm_clock_chip_t *cc)
{
    struct lapic_timer *timer = container_of(cc, struct lapic_timer, clock_chip);
    uint32_t            flags;
    int                 rc;

    BUG_ON(timer == NULL);

    vmm_spin_lock_irq_save(&this_cpu(lapic).lock, flags);

    if (unlikely(!timer->armed)) {
        lapic_arm_timer(timer);
        timer->armed = 1;
    }

    trace_timer(
        next, get_tsc_serialized(), lapic_read(LAPIC_TIMER_CCR(this_cpu(lapic).vbase)), lapic_read(LAPIC_ESR(this_cpu(lapic).vbase)),
        lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase)));

#ifdef CONFIG_USE_DEADLINE_TSC

    if (this_cpu(lapic).deadline_supported) {
        return lapic_set_deadline(next);
    }

#endif

    rc = lapic_set_icr(next);
    vmm_spin_unlock_irq_restore(&this_cpu(lapic).lock, flags);

    return rc;
}

/**
 * @brief LAPIC 定时器中断掩码回调（IRQ chip 的 irq_mask 操作）
 *
 * @param irq 宿主中断描述结构，其 chip_data 指向对应的 lapic_timer；
 *            置位其 LAPIC LVT 定时器条目的掩码位以关闭定时器中断
 */
static void lapic_timer_irq_mask(vmm_host_irq_t *irq)
{
    struct lapic_timer *timer = (struct lapic_timer *)irq->chip_data;
    uint32_t            lvt, flags;

    vmm_spin_lock_irq_save(&this_cpu(lapic).lock, flags);

    /* Disable the local APIC timer */
    lvt = lapic_read(LAPIC_LVTTR(timer->lapic->vbase));
    lvt |= APIC_LVT_MASKED;
    lapic_write(LAPIC_LVTTR(timer->lapic->vbase), lvt);
    vmm_spin_unlock_irq_restore(&this_cpu(lapic).lock, flags);
}

/**
 * @brief LAPIC 定时器中断解除掩码回调（IRQ chip 的 irq_unmask 操作）
 *
 * @param irq 宿主中断描述结构，其 chip_data 指向对应的 lapic_timer；
 *            清除其 LAPIC LVT 定时器条目的掩码位以使能定时器中断
 */
static void lapic_timer_irq_unmask(vmm_host_irq_t *irq)
{
    struct lapic_timer *timer = (struct lapic_timer *)irq->chip_data;
    uint32_t            lvt, flags;

    vmm_spin_lock_irq_save(&this_cpu(lapic).lock, flags);

    /* Enable the local APIC timer */
    lvt = lapic_read(LAPIC_LVTTR(timer->lapic->vbase));
    lvt &= ~APIC_LVT_MASKED;
    lapic_write(LAPIC_LVTTR(timer->lapic->vbase), lvt);

    vmm_spin_unlock_irq_restore(&this_cpu(lapic).lock, flags);
}

/**
 * @brief 初始化并注册 LAPIC 时钟芯片（clock chip）及其定时器中断
 *
 * @return 恒返回 VMM_OK（定时器中断注册失败时由 BUG_ON 断言）
 *
 * @details 填充时钟芯片回调（set_mode、set_next_event）、注册 IRQ
 *          chip 的掩码/解掩码/EOI 操作，并按校准频率计算 mult/shift
 *          与最大间隔。
 */
int __cpuinit lapic_clock_chip_init(void)
{
    int      rc, irq;
    uint32_t lvt;

    lapic_sys_timer.clock_chip.name     = "lapic_clock_chip";
    lapic_sys_timer.clock_chip.hirq     = IRQ_VECTOR_TO_IRQ(LAPIC_TIMER_IRQ_VECTOR);
    lapic_sys_timer.clock_chip.rating   = 350;
    lapic_sys_timer.clock_chip.cpumask  = cpu_all_mask;
    lapic_sys_timer.clock_chip.features = (VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT);

    /* Since LAPIC timer is internal to LAPIC change mask/unmask function and name */
    irq                                 = IRQ_VECTOR_TO_IRQ(LAPIC_TIMER_IRQ_VECTOR);
    lapic_sys_timer.irq_chip.name       = "lapic";
    lapic_sys_timer.irq_chip.irq_mask   = &lapic_timer_irq_mask;
    lapic_sys_timer.irq_chip.irq_unmask = &lapic_timer_irq_unmask;
    lapic_sys_timer.irq_chip.irq_eoi    = &lapic_irq_eoi;
    vmm_host_irq_set_chip(irq, &lapic_sys_timer.irq_chip);
    vmm_host_irq_set_chip_data(irq, &lapic_sys_timer);
    vmm_host_irq_set_handler(irq, vmm_handle_fast_eoi);

    lvt = lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase));

#ifdef CONFIG_USE_DEADLINE_TSC

    /* AMD doesn't support deadline mode */
    if (this_cpu(lapic).deadline_supported) {
        /* Set the LAPIC timer in Deadline mode */
        lvt &= ~(0x3 << 17);
        lvt |= APIC_LVT_TIMER_TSCDL;
    }

#endif

    /* set the LAPIC timer interrupt vector */
    lvt |= (LAPIC_TIMER_IRQ_VECTOR & 0xFF);

    lapic_write(LAPIC_LVTTR(this_cpu(lapic).vbase), lvt);
    lapic_sys_timer.armed = 0;

    vmm_clocks_calc_mult_shift(
        &lapic_sys_timer.clock_chip.mult, &lapic_sys_timer.clock_chip.shift, NSEC_PER_SEC, (lapic_sys_timer.freq_khz * 1000), 5);
    lapic_sys_timer.clock_chip.min_delta_ns = 10000000;
    lapic_sys_timer.clock_chip.max_delta_ns = vmm_clock_chip_delta2ns(0x7FFFFFFFUL, &lapic_sys_timer.clock_chip);

    vmm_printf("%s: LAPIC Freq: %ukhz Max Delta NS: %lu\n", __func__, lapic_sys_timer.freq_khz, lapic_sys_timer.clock_chip.max_delta_ns);

    lapic_sys_timer.clock_chip.set_mode       = &lapic_clock_chip_set_mode;
    lapic_sys_timer.clock_chip.set_next_event = &lapic_clock_chip_set_next_event;
    lapic_sys_timer.clock_chip.private        = (void *)&lapic_sys_timer;

    vmm_clock_chip_register(&lapic_sys_timer.clock_chip);

    rc = vmm_host_irq_register(IRQ_VECTOR_TO_IRQ(LAPIC_TIMER_IRQ_VECTOR), "lapic_clock_chip", lapic_clock_chip_irq_handler, &lapic_sys_timer);
    BUG_ON(rc != VMM_OK);

    return VMM_OK;
}

/**
 * @brief 时钟源接口：读取当前计数值
 *
 * @param cs 时钟源结构指针（当前未使用）
 * @return 串行化读取的 TSC 值
 */
static uint64_t lapic_clocksource_read(vmm_clocksource_t *cs)
{
    return get_tsc_serialized();
}

/*
 * 时钟源即 CPU 的 TSC（TSC Deadline 模式），无法被启用或关闭。
 */
/**
 * @brief 时钟源接口：启用时钟源
 *
 * @param cs 时钟源结构指针（当前未使用）
 * @return 恒返回 VMM_OK
 */
static int lapic_clocksource_enable(vmm_clocksource_t *cs)
{
    return VMM_OK;
}

/**
 * @brief 时钟源接口：关闭时钟源
 *
 * @param cs 时钟源结构指针（当前未使用；TSC 无法关闭，空操作）
 */
static void lapic_clocksource_disable(vmm_clocksource_t *cs)
{
    return;
}

/**
 * @brief 初始化并注册 LAPIC 时钟源（基于 TSC 计数）
 *
 * @return 返回 vmm_clocksource_register() 的执行结果
 */
int __cpuinit lapic_clocksource_init(void)
{
    int rc;

    lapic_sys_timer.clock_src.name   = "lapic_clock_src";
    lapic_sys_timer.clock_src.rating = 400;
    lapic_sys_timer.clock_src.mask   = 0xFFFFFFFFUL;

    vmm_clocks_calc_mult_shift(&lapic_sys_timer.clock_src.mult, &lapic_sys_timer.clock_src.shift, (lapic_sys_timer.freq_khz * 1000), NSEC_PER_SEC, 5);

    lapic_sys_timer.clock_src.read    = &lapic_clocksource_read;
    lapic_sys_timer.clock_src.disable = &lapic_clocksource_disable;
    lapic_sys_timer.clock_src.enable  = &lapic_clocksource_enable;
    lapic_sys_timer.clock_src.private = (void *)(&lapic_sys_timer);

    rc                                = vmm_clocksource_register(&lapic_sys_timer.clock_src);

    return rc;
}

/**
 * @brief 利用 PIT 通道 2 门控信号校准 TSC 频率
 *
 * @return TSC 频率估计值，单位 kHz（PIT 计时约 50ms 期间 TSC 增量除以 50）
 */
static uint32_t __init pit_calibrate_tsc(void)
{
    cycles_t start, end;
    uint64_t pit_tick_rate = 1193182UL; /* 1.193182 Mhz */

    vmm_outb((vmm_inb(0x61) & ~0x02) | 0x1, 0x61);

    vmm_outb(0xb0, 0x43);
    vmm_outb((pit_tick_rate / (1000 / 50)) & 0xff, 0x42);
    vmm_outb((pit_tick_rate / (1000 / 50)) >> 8, 0x42);
    start = get_tsc_serialized();

    while ((vmm_inb(0x61) & 0x20) == 0) {
    }

    end = get_tsc_serialized();

    return (end - start) / 50;
}

/* NOTE: lapic lock should be held before calling this */
/**
 * @brief 设置 LAPIC 定时器计数并按周期/单次模式启动
 *
 * @param count 写入初始计数寄存器（ICR）的倒计数初值
 * @param periodic 非 0 表示周期模式，0 表示单次触发模式
 *
 * @note 调用前必须持有 lapic 自旋锁。分频寄存器固定为 1（直接使用总线频率）。
 */
static void lapic_set_timer_count(uint32_t count, int periodic)
{
    uint32_t lvt;

    /* Setup Divide Count Register to use the bus frequency directl. */
    lapic_write(LAPIC_TIMER_DCR(this_cpu(lapic).vbase), LAPIC_TDR_DIV_1);

    /* Enable the local APIC timer */
    lvt = lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase));
    lvt &= ~APIC_LVT_MASKED;

    if (periodic) {
        lvt |= APIC_LVT_TIMER_PERIODIC;
    } else {
        lvt &= ~APIC_LVT_TIMER_PERIODIC;
    }

    lapic_write(LAPIC_LVTTR(this_cpu(lapic).vbase), lvt);

    arch_wmb();

    /* Program the initial count register */
    lapic_write(LAPIC_TIMER_ICR(this_cpu(lapic).vbase), count);
}

/**
 * @brief 停止 LAPIC 定时器
 *
 * @details 先把初始计数寄存器 ICR 写 0 停止计数；启用 TSC deadline 且当前为
 *          deadline 模式时，把 MSR_IA32_TSC_DEADLINE 清零以关闭定时器；最后
 *          置位 LVT 定时器条目的屏蔽位。
 */
static void lapic_stop_timer(void)
{
    uint32_t lvt;

    /* set initial count to 0 */
    lapic_write(LAPIC_TIMER_ICR(this_cpu(lapic).vbase), 0);

    /* Disable the local APIC timer */
    lvt = lapic_read(LAPIC_LVTTR(this_cpu(lapic).vbase));

#ifdef CONFIG_USE_DEADLINE_TSC

    if (this_cpu(lapic).deadline_supported) {
        /*
         * If operating in Deadline mode MSR needs to be zeroed to
         * disable timer.
         */
        if ((lvt & (0x3 << 17)) == APIC_LVT_TIMER_TSCDL) {
            cpu_write_msr(MSR_IA32_TSC_DEADLINE, 0);
        }
    }

#endif

    lvt |= APIC_LVT_MASKED;
    lapic_write(LAPIC_LVTTR(this_cpu(lapic).vbase), lvt);
}

/**
 * @brief 以 TSC 为基准校准 LAPIC 定时器计数频率
 *
 * @return LAPIC 定时器频率，单位 kHz（周期模式下计数差值按
 *         tsc_khz 折算后除以 1000）
 *
 * @details 启动周期模式定时器，在 TSC 或计数差达到 1 亿个 tick
 *          后停止并计算频率。
 */
uint32_t __init lapic_calibrate_timer(void)
{
    const uint32_t tick_count = 100000000;
    cycles_t       tsc_start, tsc_now;
    uint32_t       apic_start, apic_now;
    uint32_t       apic_Hz;

    /* Start the APIC counter running for calibration */
    lapic_set_timer_count(400000000, 1);

    apic_start = lapic_read(LAPIC_TIMER_CCR(this_cpu(lapic).vbase));
    tsc_start  = get_tsc_serialized();

    /* Spin until enough ticks */
    do {
        apic_now = lapic_read(LAPIC_TIMER_CCR(this_cpu(lapic).vbase));
        tsc_now  = get_tsc_serialized();
    } while (((tsc_now - tsc_start) < tick_count) && ((apic_start - apic_now) < tick_count));

    apic_Hz = (apic_start - apic_now) * 1000L * cpu_info.tsc_khz / (tsc_now - tsc_start);

    lapic_stop_timer();

    return (apic_Hz / 1000);
}

/**
 * @brief 初始化 LAPIC 系统定时器：校准频率并注册 x86 系统定时器操作
 *
 * @return APIC 尚未完成初始化时返回 VMM_ERR_FAIL，否则返回 VMM_OK
 *
 * @details 根据 CPUID 结果选择 TSC Deadline 或 LAPIC 内部计数模式，
 *          依次用 PIT 校准 TSC 频率、校准 LAPIC 频率，并以 TSC 频率
 *          作为高精度定时器频率。
 */
int __init lapic_timer_init(void)
{
    struct x86_system_timer_ops lapic_sys_timer_ops;
    struct cpu_lapic           *lapic = NULL;

    lapic_sys_timer_ops.sys_cc_init   = &lapic_clock_chip_init;
    lapic_sys_timer_ops.sys_cs_init   = &lapic_clocksource_init;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!apic_setup_done) {
        vmm_printf("%s: LAPIC setup is not done yet!\n", __func__);
        return VMM_ERR_FAIL;
    }

    lapic = &this_cpu(lapic);

#ifdef CONFIG_USE_DEADLINE_TSC

    if (is_tsc_deadline_supported()) {
        vmm_printf("%s: Using TSC deadline mode.\n", __func__);
        lapic->deadline_supported = 1;
    } else
#endif
    {
        vmm_printf("%s: Using LAPIC's internal counter as comparator.\n", __func__);
        lapic->deadline_supported = 0;
    }

    /* save the calibrated CPU frequency */
    cpu_info.tsc_khz          = pit_calibrate_tsc();
    cpu_info.lapic_khz        = lapic_calibrate_timer();

    /*
     * We are going to USE TSC_DEADLINE mode which will use
     * TSC frequency to count. Hence High Resolution timer
     * needs to be programmed with same frequency.
     */
    lapic_sys_timer.freq_khz  = cpu_info.tsc_khz;
    lapic_sys_timer.lapic     = lapic;
    lapic_sys_timer.timer_cpu = vmm_smp_processor_id();
    vmm_snprintf((char *)&lapic_sys_timer.timer_name[0], APIC_NAME_LEN, "LAPIC-%d", vmm_smp_processor_id());
    vmm_printf("TSC Freq: %d kHZ LAPIC Freq: %d kHZ\n", cpu_info.tsc_khz, cpu_info.lapic_khz);

    x86_register_system_timer_ops(&lapic_sys_timer_ops);

    return VMM_OK;
}
