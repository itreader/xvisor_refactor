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
 * @file hpet.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief HPET access and configuration.
 */

#include <acpi.h>
#include <cpu_apic.h>
#include <timers/hpet.h>
#include <timers/timer.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <vmm_wall_clock.h>

#undef DEBUG

#if defined(DEBUG)
#define debug_print(fmt, args...) vmm_printf(fmt, ##args);
#else
#define debug_print(fmt, args...)                                                                                                                    \
    {                                                                                                                                                \
    }
#endif

struct hpet_devices hpet_devices;

/*****************************************************
 *             HPET READ/WRITE FUNCTIONS             *
 *****************************************************/
/**
 * @brief          向 HPET 寄存器写入 64 位值
 *
 * @param[in]      vbase      HPET 块（block）的虚拟基地址
 * @param[in]      reg_offset 寄存器相对虚拟基地址的偏移
 * @param[in]      val        待写入的 64 位值
 */
static inline void hpet_write(virtual_addr_t vbase, uint32_t reg_offset, uint64_t val)
{
    vmm_out_le64((uint64_t *)(vbase + reg_offset), val);
}

/**
 * @brief          读取 HPET 寄存器的 64 位值
 *
 * @param[in]      vbase      HPET 块（block）的虚拟基地址
 * @param[in]      reg_offset 寄存器相对虚拟基地址的偏移
 *
 * @return         寄存器中读回的 64 位值
 */
static inline uint64_t hpet_read(virtual_addr_t vbase, uint32_t reg_offset)
{
    return vmm_in_le64((uint64_t *)(vbase + reg_offset));
}

/*****************************************************
 *                  FEATURE READ/WRITE               *
 *****************************************************/
/**
 * @brief          判断 HPET 是否工作在 legacy（PC 兼容）模式
 *
 * @param[in]      timer 目标定时器，用于定位其所属 HPET 块
 *
 * @return         处于 legacy 模式返回 1，否则返回 0
 */
static int hpet_in_legacy_mode(struct hpet_timer *timer)
{
    uint64_t _v = hpet_read(timer->parent->vbase, HPET_GEN_CONF_BASE);
    return (_v & (0x01 << 1) ? 1 : 0);
}

/**
 * @brief          获取定时器配置寄存器中记录的中断路由信息
 *
 * @param[in]      timer 目标定时器
 *
 * @details        定时器配置寄存器的高 32 位保存该定时器可路由到的
 *                 IOAPIC 引脚位图。
 *
 * @return         配置寄存器高 32 位的中断路由位图
 */
static uint32_t hpet_timer_get_int_route(struct hpet_timer *timer)
{
    uint64_t _v = hpet_read(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id));
    debug_print("%s: int route: %x\n", __func__, (uint32_t)(_v >> 32));
    return (uint32_t)(_v >> 32);
}

/**
 * @brief          使能 HPET 主计数器（置全局配置寄存器 bit0）
 *
 * @param[in]      timer 目标定时器，用于定位其所属 HPET 块
 */
static void hpet_enable_main_counter(struct hpet_timer *timer)
{
    uint64_t _v = hpet_read(timer->parent->vbase, HPET_GEN_CONF_BASE);
    _v |= 0x01;
    hpet_write(timer->parent->vbase, HPET_GEN_CONF_BASE, _v);
}

/**
 * @brief          关闭 HPET 主计数器（清全局配置寄存器 bit0）
 *
 * @param[in]      timer 目标定时器，用于定位其所属 HPET 块
 */
static void hpet_disable_main_counter(struct hpet_timer *timer)
{
    uint64_t _v = hpet_read(timer->parent->vbase, HPET_GEN_CONF_BASE);
    _v &= ~0x01;
    hpet_write(timer->parent->vbase, HPET_GEN_CONF_BASE, _v);
}

/**
 * @brief          读取 HPET 主计数器的当前值
 *
 * @param[in]      timer 目标定时器，用于定位其所属 HPET 块
 *
 * @return         主计数器当前值（以定时器周期为单位）
 */
static uint64_t hpet_read_main_counter(struct hpet_timer *timer)
{
    return hpet_read(timer->parent->vbase, HPET_GEN_MAIN_CNTR_BASE);
}

/**
 * @brief          设置 HPET 主计数器的值
 *
 * @param[in]      timer 目标定时器，用于定位其所属 HPET 块
 * @param[in]      val   写入主计数器的值
 */
static void hpet_write_main_counter(struct hpet_timer *timer, uint64_t val)
{
    hpet_write(timer->parent->vbase, HPET_GEN_MAIN_CNTR_BASE, val);
}

/**
 * @brief          装载（arm）定时器：置定时器配置寄存器 bit2 使其可产生中断
 *
 * @param[in]      data 指向 struct hpet_timer 的不透明指针（定时器实例）
 */
static void hpet_arm_timer(void *data)
{
    struct hpet_timer *timer = (struct hpet_timer *)data;
    uint64_t           _v    = hpet_read(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id));
    _v |= (0x01UL << 2);
    hpet_write(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id), _v);
    debug_print("%s: timer %d armed\n", __func__, timer->timer_id);
}

#if 0
static void hpet_disarm_timer(void *data)
{
    struct hpet_timer *timer = (struct hpet_timer *)data;
    uint64_t _v = hpet_read(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id));
    _v &= ~(0x01UL << 2);
    hpet_write(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id), _v);
    debug_print("%s: timer %d disarmed\n", __func__, timer->timer_id);
}
#endif

/**
 * @brief          按给定中断目标与标志初始化定时器配置寄存器
 *
 * @param[in]      timer    待初始化的定时器
 * @param[in]      dest_int 中断目标引脚号（写入配置寄存器 bit9 起；FSB 投递时该值不写入）
 * @param[in]      flags    HPET_TIMER_* 标志组合（FSB 投递、强制 32 位、周期模式、边沿触发）
 *
 * @details        经 IOAPIC 路由时，0 号定时器在 legacy 模式下可直接使用 dest_int，
 *                 否则要求该引脚出现在定时器的中断路由位图中；选择 FSB 投递时要求
 *                 定时器配置寄存器 bit15 表明支持 FSB，随后置 bit14 使能 FSB 投递。
 *                 其余标志分别置强制 32 位（bit8）、周期模式（bit6 与 bit8），
 *                 未指定边沿触发时置 bit1（电平/周期触发选择位）。
 *
 * @return         配置成功并写入时返回 VMM_OK；中断无法路由到 IOAPIC 或 FSB 时返回 VMM_ERR_FAIL
 */
static int hpet_initialize_timer(struct hpet_timer *timer, uint8_t dest_int, uint32_t flags)
{
    uint64_t tmr = 0;
    uint64_t _v  = hpet_read(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id));

    if (dest_int && !(flags & HPET_TIMER_INT_TO_FSB)) {
        if (hpet_in_legacy_mode(timer) && (timer->timer_id == 0)) {
            tmr |= (((uint64_t)dest_int) << 9);
        } else if ((_v >> 32) & (0x01UL << dest_int)) {
            tmr |= (((uint64_t)dest_int) << 9);
        } else {
            vmm_printf("Timer %d interrupt can't be routed to %d on IOAPIC.\n", timer->timer_id, dest_int);
            return VMM_ERR_FAIL;
        }
    } else if ((flags & HPET_TIMER_INT_TO_FSB)) {
        if (_v & (0x01UL << 15)) {
            tmr |= (0x01UL << 14);
        } else {
            vmm_printf("Timer %d interrupt can't be delievered to FSB.\n", timer->timer_id);
            return VMM_ERR_FAIL;
        }
    }

    if (flags & HPET_TIMER_FORCE_32BIT) {
        tmr |= (0x01UL << 8);
    }

    if (flags & HPET_TIMER_PERIODIC) {
        if (_v & (0x01UL << 4)) {
            tmr |= (0x01UL << 8);
            tmr |= (0x01UL << 6);
        }
    }

    if (!(flags & HPET_TIMER_INT_EDGE)) {
        tmr |= (0x01UL << 1);
    }

    debug_print("%s: Writing %x to configuration register\n", __func__, tmr);
    hpet_write(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(timer->timer_id), tmr);

    return VMM_OK;
}

/**
 * @brief          由编码后的定时器 ID 查找对应的定时器实例
 *
 * @param[in]      timer_id 由芯片号、块号、定时器号三段编码而成的定时器 ID
 *
 * @details        依次在芯片链表、块链表和定时器链表中匹配拆出的三级编号。
 *
 * @return         匹配到的定时器指针；未找到时返回 NULL
 */
static struct hpet_timer *get_timer_from_id(timer_id_t timer_id)
{
    int                chip_no  = HPET_TIMER_CHIP(timer_id);
    int                block_no = HPET_TIMER_BLOCK(timer_id);
    int                timer_no = HPET_TIMER(timer_id);
    struct hpet_chip  *chip;
    struct hpet_block *block;
    struct hpet_timer *timer;

    list_for_each_entry(chip, &hpet_devices.chip_list, head)
    {
        if (chip->chip_id != chip_no) {
            continue;
        }

        list_for_each_entry(block, &chip->block_list, head)
        {
            if (block->block_id != block_no) {
                continue;
            }

            list_for_each_entry(timer, &block->timer_list, head)
            {
                if (timer->timer_id != timer_no) {
                    continue;
                }

                return timer;
            }
        }
    }

    return NULL;
}

/*****************************/
/* System Timer Registration */
/*****************************/
/**
 * @brief          以默认系统定时器注册 HPET 时钟芯片
 *
 * @return         直接返回 hpet_clock_chip_init() 对 DEFAULT_HPET_SYS_TIMER 的执行结果
 */
int hpet_system_clock_chip_init(void)
{
    return hpet_clock_chip_init(DEFAULT_HPET_SYS_TIMER, "hpet_clock_chip", 0);
}

/**
 * @brief          以默认系统定时器注册 HPET 时钟源
 *
 * @return         直接返回 hpet_clocksource_init() 对 DEFAULT_HPET_SYS_TIMER 的执行结果
 */
int hpet_system_clocksource_init(void)
{
    return hpet_clocksource_init(DEFAULT_HPET_SYS_TIMER, "hpet_clock_src");
}

struct x86_system_timer_ops hpet_sys_timer_ops;

/**
 * @brief          从设备树枚举 HPET 芯片、块与定时器并注册系统定时器操作
 *
 * @details        期望的完整流程是读取 HPET 芯片数量、映射各块基地址、
 *                 解析能力寄存器与定时器周期并挂入链表，最后注册
 *                 hpet_sys_timer_ops。
 *
 * @note           当前实现在函数开头直接返回失败，其后枚举设备树、映射寄存器
 *                 以及注册定时器操作的代码全部不可达
 *
 * @return         恒为 VMM_ERR_FAIL（提前返回，未完成任何枚举与注册）
 */
int __init hpet_init(void)
{
    int                     rc, i, j, k;
    uint32_t                nr_hpet_chips = 0;
    struct hpet_chip       *chip;
    struct hpet_block      *block;
    struct hpet_timer      *timer;
    vmm_device_tree_node_t *node;
    char                    hpet_nm[512];

    return VMM_ERR_FAIL;

    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_MOTHERBOARD_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
                                   "HPET");

    BUG_ON(node == NULL);
    rc = vmm_device_tree_read_u32(node, VMM_DEVICE_TREE_NR_HPET_ATTR_NAME, &nr_hpet_chips);
    vmm_device_tree_dref_node(node);
    BUG_ON(rc != VMM_OK);

    /* Need at least one HPET as system timer */
    BUG_ON(nr_hpet_chips == 0);

    /* Initialize the hpet list */
    INIT_LIST_HEAD(&hpet_devices.chip_list);

    for (i = 0; i < nr_hpet_chips; i++) {
        chip            = (struct hpet_chip *)vmm_malloc(sizeof(struct hpet_chip));
        chip->chip_id   = i;
        /* Fold blocks on chip. 1 chip == 1 block. */
        chip->nr_blocks = 1;
        INIT_LIST_HEAD(&chip->block_list);
        list_add(&chip->head, &hpet_devices.chip_list);

        for (j = 0; j < chip->nr_blocks; j++) {
            block = (struct hpet_block *)vmm_malloc(sizeof(struct hpet_block));
            BUG_ON(block == NULL);

            /* FIXME: read from device_tree */
            block->nr_timers = 32;

            vmm_sprintf(
                hpet_nm,
                VMM_DEVICE_TREE_PATH_SEPARATOR_STRING        VMM_DEVICE_TREE_MOTHERBOARD_NODE_NAME VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
                "HPET" VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_HPET_NODE_FMT,
                j);

            node = vmm_device_tree_getnode(hpet_nm);
            BUG_ON(node == NULL);

            rc = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_HPET_PADDR_ATTR_NAME, &block->pbase);
            vmm_device_tree_dref_node(node);
            BUG_ON(rc != VMM_OK);
            BUG_ON(block->pbase == 0);

            /* Make the block and its timer accessible to us. */
            block->vbase = vmm_host_iomap(block->pbase, VMM_PAGE_SIZE);
            BUG_ON(block->vbase == 0);

            block->block_id     = j;
            block->parent       = chip;
            block->capabilities = hpet_read(block->vbase, HPET_GEN_CAP_ID_BASE);
            block->nr_timers    = HPET_BLOCK_NR_TIMERS(block->capabilities);
            INIT_LIST_HEAD(&block->timer_list);

            list_add(&block->head, &chip->block_list);

            for (k = 0; k < block->nr_timers; k++) {
                timer = (struct hpet_timer *)vmm_malloc(sizeof(struct hpet_timer));
                BUG_ON(timer == NULL);
                /* TODO FIXME: Block is only a software concept, the timer id will
                 * go from 0 to 31 for hardware. timer_id should be per block. */
                timer->timer_id    = k;
                timer->is_busy     = 0;
                timer->parent      = block;
                timer->conf_cap    = hpet_read(timer->parent->vbase, HPET_GEN_CAP_ID_BASE);
                timer->hpet_period = HPET_BLOCK_CLK_PERIOD(timer->conf_cap);
                BUG_ON(timer->hpet_period == 0);
                timer->hpet_freq = udiv64(FSEC_PER_SEC, timer->hpet_period);
                list_add(&timer->head, &block->timer_list);
            }
        }
    }

    hpet_sys_timer_ops.sys_cc_init = &hpet_system_clock_chip_init;
    hpet_sys_timer_ops.sys_cs_init = &hpet_system_clocksource_init;

    x86_register_system_timer_ops(&hpet_sys_timer_ops);

    return VMM_OK;
}

/**
 * @brief          HPET 时钟芯片的定时器中断处理入口
 *
 * @param[in]      irq_no 触发的中断号（未使用）
 * @param[in]      dev    注册中断时传入的定时器实例（struct hpet_timer *）
 *
 * @return         时钟芯片未设置事件处理函数时返回 VMM_IRQ_NONE，否则返回 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t hpet_clock_chip_irq_handler(int irq_no, void *dev)
{
    struct hpet_timer *timer = (struct hpet_timer *)dev;

    if (unlikely(!timer->clock_chip.event_handler)) {
        return VMM_IRQ_NONE;
    }

    /* call the event handler */
    timer->clock_chip.event_handler(&timer->clock_chip);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief          设置 HPET 时钟芯片的工作模式
 *
 * @param[in]      mode 目标模式，当前仅处理一次性（one-shot）模式
 * @param[in]      cc   待配置的时钟芯片（由其反查所属定时器）
 *
 * @details        一次性模式清除定时器配置寄存器 bit3（中断触发类型位），
 *                 使比较器中断按边沿触发；周期模式、关闭模式及未知模式
 *                 都会通过 BUG_ON 终止。
 *
 * @note           寄存器偏移此处硬编码为 0 号定时器，未按 timer->timer_id 计算
 */
static void hpet_clock_chip_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{

    BUG_ON(cc == NULL);

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            /* Not supported currently */
            BUG_ON(0);
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
            debug_print("%s: Configuring timer in one-shot mode.\n", __func__);
            struct hpet_timer *timer = container_of(cc, struct hpet_timer, clock_chip);
            BUG_ON(timer == NULL);
            /* FIXME: N_CONF_BASE should be passed a timer id */
            uint64_t _v = hpet_read(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(0));
            _v &= ~(0x01ULL << 3);
            hpet_write(timer->parent->vbase, HPET_TIMER_N_CONF_BASE(0), _v);
            break;

        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        default:
            /* See later */
            BUG_ON(0);
            break;
    }
}

/**
 * @brief          编程时钟芯片比较器的下一次到期事件
 *
 * @param[in]      next 相对主计数器当前值的超时周期数
 * @param[in]      cc   待编程的时钟芯片（由其反查所属定时器）
 *
 * @details        首次编程时装载（arm）定时器；将「主计数器 + next」写入比较器后
 *                 回读主计数器，若主计数器已超过比较值说明事件已错过，则重试。
 *
 * @note           重试上限 5 次，用尽后由 BUG_ON 终止；比较器偏移同样硬编码为 0 号定时器
 *
 * @return         固定返回 0（成功）
 */
static int hpet_clock_chip_set_next_event(uint64_t next, vmm_clock_chip_t *cc)
{
    struct hpet_timer *timer = container_of(cc, struct hpet_timer, clock_chip);
    BUG_ON(timer == NULL);
    uint64_t res;
    uint32_t nr_tries = 5;

    if (unlikely(!timer->armed)) {
        timer->armed = 1;
        hpet_arm_timer((void *)timer);
    }

_tryagain:
    res = hpet_read_main_counter(timer);
    res += next;
    hpet_write(timer->parent->vbase, HPET_TIMER_N_COMP_BASE(0), res);
    next = hpet_read_main_counter(timer);

    if (next > res) {
        BUG_ON(!nr_tries);
        nr_tries--;
        goto _tryagain;
    }

    return 0;
}

/**
 * @brief          初始化并注册 HPET 定时器对应的时钟芯片
 *
 * @param[in]      timer_id   定时器 ID（编码了芯片、块与定时器号）
 * @param[in]      chip_name  时钟芯片名称，同时用于中断注册与链表匹配
 * @param[in]      target_cpu 处理该定时器中断的目标 CPU 编号（SMP 配置下使用）
 *
 * @details        先停止并清零主计数器，再按 legacy 模式或中断路由位图确定中断引脚，
 *                 初始化定时器配置后填充时钟芯片的名称、评级、频率、mult/shift、
 *                 最小与最大超时（ns）以及 set_mode / set_next_event 操作，
 *                 最后注册时钟芯片并绑定中断处理函数。
 *
 * @return         定时器不存在时返回 VMM_ERR_NODEV；SMP 配置下中断亲和性设置失败时
 *                 透传其错误码；成功返回 VMM_OK（注册中断失败时由 BUG_ON 终止）
 */
int __cpuinit hpet_clock_chip_init(timer_id_t timer_id, const char *chip_name, uint32_t target_cpu)
{
    int                rc;
    uint32_t           int_dest;
    struct hpet_timer *timer = get_timer_from_id(timer_id);

    if (unlikely(timer == NULL)) {
        return VMM_ERR_NODEV;
    }

    /* first disable the free running counter */
    hpet_disable_main_counter(timer);
    hpet_write_main_counter(timer, 0);

    if (hpet_in_legacy_mode(timer)) {
        /* legacy mode hpet overrides PIT interrupt at pin 2 of IOAPIC */
        int_dest = 2;
    } else {
        int_dest = hpet_timer_get_int_route(timer);

        for (rc = 0; rc < 32; rc++) {
            if (int_dest & (0x01UL << rc)) {
                debug_print("%s: interrupt pin to route: %d\n", __func__, rc);
                int_dest = rc;
                break;
            }
        }

        BUG_ON(rc == 32);
    }

    rc = hpet_initialize_timer(timer, int_dest, HPET_TIMER_INT_EDGE);
    BUG_ON(rc != VMM_OK);

    timer->clock_chip.name   = chip_name;
    timer->clock_chip.hirq   = int_dest;
    timer->clock_chip.rating = 250;
#ifdef CONFIG_SMP
    timer->clkcip.cpumask = vmm_cpumask_of(target_cpu);
#else
    timer->clock_chip.cpumask = cpu_all_mask;
#endif
    debug_print("%s: Hpet Freq: %l Period: %l\n", __func__, timer->hpet_freq, timer->hpet_period);
    timer->clock_chip.features = VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT;
    timer->clock_chip.freq     = timer->hpet_freq;
    vmm_clocks_calc_mult_shift(&timer->clock_chip.mult, &timer->clock_chip.shift, NSEC_PER_SEC, timer->hpet_freq, 5);
    timer->clock_chip.min_delta_ns = 100000;
    debug_print("%s: Min Delts NS: %d\n", __func__, timer->clock_chip.min_delta_ns);
    debug_print("%s: mult: %l shift: %l\n", __func__, timer->clock_chip.mult, timer->clock_chip.shift);
    timer->clock_chip.max_delta_ns = vmm_clock_chip_delta2ns(0x7FFFFFFFFFFFFFFFULL, &timer->clock_chip);
    debug_print("%s: Max delta ns: %l\n", __func__, timer->clock_chip.max_delta_ns);
    timer->clock_chip.set_mode       = &hpet_clock_chip_set_mode;
    timer->clock_chip.set_next_event = &hpet_clock_chip_set_next_event;
    timer->clock_chip.private        = (void *)timer;

#ifdef CONFIG_SMP

    /* Set host irq affinity to target cpu */
    if ((rc = vmm_host_irq_set_affinity(irqno, vmm_cpumask_of(target_cpu), TRUE))) {
        return rc;
    }

#endif

    vmm_clock_chip_register(&timer->clock_chip);
    timer->armed = 0;
    rc           = vmm_host_irq_register(int_dest, chip_name, hpet_clock_chip_irq_handler, timer);
    BUG_ON(rc != VMM_OK);

    return VMM_OK;
}

/*****************************************
 *          HPET CLOCK SOURCE            *
 *****************************************/
/**
 * @brief          读取 HPET 时钟源的当前计数值
 *
 * @param[in]      cs 时钟源实例（内嵌于对应 HPET 定时器中，由其反查定时器）
 *
 * @return         HPET 主计数器当前值（以定时器周期为单位）
 */
static uint64_t hpet_clocksource_read(vmm_clocksource_t *cs)
{
    struct hpet_timer *timer = container_of(cs, struct hpet_timer, clock_src);
    BUG_ON(timer == NULL);

    debug_print("%s\n", __func__);
    return hpet_read_main_counter(timer);
}

/**
 * @brief          使能 HPET 时钟源（启动主计数器）
 *
 * @param[in]      cs 时钟源实例（内嵌于对应 HPET 定时器中，由其反查定时器）
 *
 * @return         固定返回 VMM_OK
 */
static int hpet_clocksource_enable(vmm_clocksource_t *cs)
{
    struct hpet_timer *timer = container_of(cs, struct hpet_timer, clock_src);
    BUG_ON(timer == NULL);
    debug_print("Enabling clocksource.\n");
    hpet_enable_main_counter(timer);

    return VMM_OK;
}

/**
 * @brief          关闭 HPET 时钟源（停止主计数器）
 *
 * @param[in]      cs 时钟源实例（内嵌于对应 HPET 定时器中，由其反查定时器）
 */
static void hpet_clocksource_disable(vmm_clocksource_t *cs)
{
    struct hpet_timer *timer = container_of(cs, struct hpet_timer, clock_src);
    BUG_ON(timer == NULL);
    hpet_disable_main_counter(timer);
}

/**
 * @brief          初始化并注册基于 HPET 主计数器的时钟源
 *
 * @param[in]      timer_id  定时器 ID（未使用，实际固定取 DEFAULT_HPET_SYS_TIMER）
 * @param[in]      chip_name 时钟源名称
 *
 * @details        填充时钟源的名称、评级、计数位宽掩码、频率与 mult/shift，
 *                 以及 read / enable / disable 操作；随后置全局配置寄存器的
 *                 legacy 路由位（bit1），启动主计数器并连续读取两次确认计数器
 *                 确实在递增（否则 vmm_panic），最后停止计数器、清零并注册时钟源。
 *
 * @return         定时器不存在时返回 VMM_ERR_NODEV，否则返回 vmm_clocksource_register() 的结果
 */
int __init hpet_clocksource_init(timer_id_t timer_id, const char *chip_name)
{
    uint64_t           t1, t2;
    struct hpet_timer *timer = get_timer_from_id(DEFAULT_HPET_SYS_TIMER);

    if (unlikely(timer == NULL)) {
        return VMM_ERR_NODEV;
    }

    debug_print("Initializing HPET main counter.\n");

    timer->clock_src.name   = chip_name;
    timer->clock_src.rating = 300;
    timer->clock_src.mask   = 0xFFFFFFFFULL;
    timer->clock_src.freq   = timer->hpet_freq;
    vmm_clocks_calc_mult_shift(&timer->clock_src.mult, &timer->clock_src.shift, timer->hpet_freq, NSEC_PER_SEC, 5);
    debug_print("%s: Mult 0x%x shift: 0x%x\n", __func__, timer->clock_src.mult, timer->clock_src.shift);
    timer->clock_src.read    = &hpet_clocksource_read;
    timer->clock_src.disable = &hpet_clocksource_disable;
    timer->clock_src.enable  = &hpet_clocksource_enable;
    timer->clock_src.private = (void *)timer;

    uint64_t _v              = hpet_read(timer->parent->vbase, HPET_GEN_CONF_BASE);
    _v |= (0x01ULL << 1);
    hpet_write(timer->parent->vbase, HPET_GEN_CONF_BASE, _v);

    vmm_printf("Verifying if the HPET main counter can count... ");
    hpet_enable_main_counter(timer);

    t1 = hpet_clocksource_read(&timer->clock_src);
    t2 = hpet_clocksource_read(&timer->clock_src);

    hpet_disable_main_counter(timer);

    hpet_write_main_counter(timer, 0);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (t1 != t2 && t2 > t1) {
        vmm_printf("Yes.\n");
    } else {
        vmm_panic("No.\n");
    }

    return vmm_clocksource_register(&timer->clock_src);
}
