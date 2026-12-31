/**
 * Copyright (C) 2015 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file sp805.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief SP805 看门狗定时器模拟器
 * @details 以软件方式模拟 ARM SP805 看门狗的控制寄存器、装载/计数寄存器、
 *          中断原始与掩码状态以及锁定机制，计数到期通过定时器事件向
 *          客户机注入中断，二次到期未清除时请求客户机重启。
 *
 * The source has been largely adapted from sp805 emulator.
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC      "Sp805 Device Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      sp805_emulator_init
#define MODULE_EXIT      sp805_emulator_exit

/** @name SP805 寄存器偏移与位定义
 * @{
 */
#define WDT_LOAD         0x000 /**< 装载寄存器：计数周期初值（毫秒） */
#define WDT_VALUE        0x004 /**< 当前计数值寄存器（只读） */
#define WDT_CTRL         0x008 /**< 控制寄存器：中断与复位使能 */
#define WDT_CTRL_INTEN   (1 << 0) /**< 看门狗中断使能位 */
#define WDT_CTRL_RESEN   (1 << 1) /**< 看门狗复位使能位 */
#define WDT_CTRL_MASK    (WDT_CTRL_INTEN | WDT_CTRL_RESEN) /**< 控制寄存器有效位掩码 */

#define WDT_IT_CLR       0x00C /**< 中断清除寄存器（只写） */
#define WDT_IT_RIS       0x010 /**< 中断原始状态寄存器（只读） */
#define WDT_IT_MIS       0x014 /**< 中断掩码状态寄存器（只读） */
#define WDT_LOCK         0xC00 /**< 锁定寄存器：控制其余寄存器可否写入 */
#define WDT_LOCK_ACCESS  0x1ACCE551 /**< 解锁口令字 */
/** @} */

#define EMU_NAME(emudev) ((emudev)->node->name) /**< 取模拟设备对应 DTS 节点名作为日志前缀 */

#undef DEBUG

/** @brief SP805 日志输出宏：以设备节点名为前缀调用 vmm_lprintf */
#define sp805_msg(LEVEL, SP805, FORMAT...)                                                                                                           \
    do {                                                                                                                                             \
        vmm_lprintf(LEVEL, EMU_NAME(sp805->edev), FORMAT);                                                                                           \
    } while (0)

#ifdef DEBUG

/** @name 调试开启：三类日志均以 ERROR 级别输出
 * @{
 */
#define sp805_error(SP805, ...)   sp805_msg(VMM_LOGLEVEL_ERROR, SP805, "Error - " __VA_ARGS__)

#define sp805_warning(SP805, ...) sp805_msg(VMM_LOGLEVEL_ERROR, SP805, "Warning - " __VA_ARGS__)

#define sp805_debug(SP805, ...)   sp805_msg(VMM_LOGLEVEL_ERROR, SP805, __VA_ARGS__)
/** @} */

#else /* !DEBUG */

/** @name 调试关闭：warning/debug 按正常级别输出或展开为空操作
 * @{
 */
#define sp805_error(SP805, ...)   sp805_msg(VMM_LOGLEVEL_ERROR, SP805, "Error - " __VA_ARGS__)

#define sp805_warning(SP805, ...) sp805_msg(VMM_LOGLEVEL_WARNING, SP805, "Warning - " __VA_ARGS__)

#define sp805_debug(SP805, ...)
/** @} */

#endif /* DEBUG */

/**
 * @brief SP805 看门狗模拟器内部状态
 */
struct sp805_state {
    vmm_emulate_device_t *edev;          /**< 所属模拟设备实例 */
    const char           *id;            /**< 指向设备 ID 字节序列（匹配表 data 项） */
    uint32_t              irq;           /**< 注入客户机的中断号 */
    int                   irq_level;     /**< 中断线当前电平（0 表示未挂起） */
    uint32_t              ris;           /**< 中断原始状态寄存器影子值 */
    uint32_t              ctrl;          /**< 控制寄存器影子值 */
    uint32_t              load;          /**< 装载寄存器影子值（毫秒） */
    uint32_t              freezed_value; /**< 计数器停止时冻结的计数值 */
    uint32_t              locked;        /**< 寄存器锁定标志（非 0 表示写保护） */
    uint64_t              timestamp;     /**< 计数器启动时刻的宿主时间戳 */
    struct vmm_guest     *guest;         /**< 所属客户机 */
    struct vmm_spinlock   lock;          /**< 保护状态字段的自旋锁 */
    vmm_timer_event_t     event;         /**< 计数到期对应的宿主定时器事件 */
};

/**
 * @brief 判断看门狗中断计数是否处于使能状态
 * @param sp805 看门狗状态指针
 * @return 已使能返回非 0（INTEN 位），否则返回 0
 * @note 调用前必须持有 sp805->lock
 */
static int _sp805_enabled(struct sp805_state *sp805)
{
    return sp805->ctrl & WDT_CTRL_INTEN;
}

/**
 * @brief 按装载值重新启动看门狗计数器
 * @param sp805 看门狗状态指针
 * @return 定时器事件启动结果；计数未使能时不启动并返回 VMM_OK
 * @details 超时时长为 (load + 1) * 1000 微秒（即 load + 1 毫秒），
 *          启动前记录宿主时间戳并先停止旧事件。
 * @note 调用前必须持有 sp805->lock
 */
static int _sp805_counter_reload(struct sp805_state *sp805)
{
    int      rc     = VMM_OK;
    uint64_t reload = (sp805->load + 1) * 1000;

    if (!_sp805_enabled(sp805)) {
        sp805_debug(sp805, "Disabled, event not started.\n");
        return VMM_OK;
    }

    sp805->timestamp = vmm_timer_timestamp();
    vmm_timer_event_stop(&sp805->event);
    rc = vmm_timer_event_start(&sp805->event, reload);
    sp805_debug(sp805, "Counter started: IRQ in %d ms (%d)\n", udiv32(sp805->load + 1, 1000), rc);

    return rc;
}

/**
 * @brief 计算当前计数值寄存器 WDTVALUE 的读出值
 * @param sp805 看门狗状态指针
 * @return 计数使能时返回自计数器启动以来经过的毫秒数；
 *         未使能时返回停止瞬间冻结的计数值
 * @note 调用前必须持有 sp805->lock
 */
static uint32_t _sp805_reg_value(struct sp805_state *sp805)
{
    uint64_t load = vmm_timer_timestamp();

    if (!_sp805_enabled(sp805)) {
        /* Interrupt disabled: counter is disabled */
        return sp805->freezed_value;
    }

    if (likely(load > sp805->timestamp)) {
        load = load - sp805->timestamp;
    } else {
        load = sp805->timestamp + ~load + 1;
    }

    return udiv64(load, 1000);
}

/**
 * @brief 停止看门狗计数器并冻结当前计数值
 * @param sp805 看门狗状态指针
 * @return 宿主定时器事件停止的结果
 * @note 调用前必须持有 sp805->lock
 */
static int _sp805_counter_stop(struct sp805_state *sp805)
{
    int rc               = VMM_OK;

    rc                   = vmm_timer_event_stop(&sp805->event);
    sp805->freezed_value = _sp805_reg_value(sp805);
    sp805_debug(sp805, "Counter stopped at 0x%08x(%d)\n", sp805->freezed_value, rc);

    return rc;
}

/**
 * @brief 按 32 位宽度读取 SP805 寄存器
 * @param sp805 看门狗状态指针
 * @param offset 寄存器字节偏移（自动按 4 字节对齐；0xFE0~0xFFF 为设备 ID 区）
 * @param dst    输出参数：写入读出的寄存器值或设备 ID 字节
 * @return 读取成功返回 VMM_OK，偏移非法返回 VMM_ERR_INVALID
 * @details 设备 ID 区（含看门狗 ID 与 PrimeCell ID）无需加锁直接读取；
 *          WDT_IT_CLR 为只写寄存器，读出固定为 0；MIS 为 RIS 与 CTRL 的按位与。
 */
static int sp805_reg_read(struct sp805_state *sp805, physical_addr_t offset, uint32_t *dst)
{
    int ret = VMM_OK;

    offset &= ~0x3;

    if (offset >= 0xfe0 && offset < 0x1000) {
        *dst = sp805->id[(offset - 0xfe0) >> 2];
        return ret;
    }

    vmm_spin_lock(&sp805->lock);

    switch (offset) {
        case WDT_LOAD:
            *dst = sp805->load;
            sp805_debug(sp805, "Read WDTLOAD: 0x%08x\n", *dst);
            break;

        case WDT_VALUE:
            *dst = _sp805_reg_value(sp805);
            sp805_debug(sp805, "Read WDTVALUE: 0x%08x\n", *dst);
            break;

        case WDT_CTRL:
            *dst = sp805->ctrl;
            sp805_debug(sp805, "Read WDTCTRL: 0x%08x\n", *dst);
            break;

        case WDT_IT_CLR: /* WDT_IT_CLR: Write only */
            *dst = 0x0;
            break;

        case WDT_IT_RIS:
            *dst = sp805->ris;
            sp805_debug(sp805, "Read WDTRIS: 0x%08x\n", *dst);
            break;

        case WDT_IT_MIS:
            *dst = sp805->ris & sp805->ctrl;
            sp805_debug(sp805, "Read WDTMIS: 0x%08x\n", *dst);
            break;

        case WDT_LOCK:
            *dst = sp805->locked;
            sp805_debug(sp805, "Read WDTLOCK: 0x%08x\n", *dst);
            break;

        default:
            ret = VMM_ERR_INVALID;
            break;
    };

    vmm_spin_unlock(&sp805->lock);

    return ret;
}

/**
 * @brief 按 8 位宽度读取 SP805 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入对应字节（偏移低 2 位决定取哪一字节）
 * @return 读取成功返回 VMM_OK，否则返回 sp805_reg_read() 的错误码
 */
static int sp805_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    uint32_t val   = 0;
    int      ret   = VMM_OK;
    int      shift = (offset & 0x3) * 8;

    ret            = sp805_reg_read(edev->private, offset, &val);

    if (VMM_OK == ret) {
        *dst = (val >> shift) & 0xFF;
    }

    return ret;
}

/**
 * @brief 按 16 位宽度读取 SP805 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入对应半字
 * @return 读取成功返回 VMM_OK，否则返回 sp805_reg_read() 的错误码
 */
static int sp805_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    uint32_t val   = 0;
    int      ret   = VMM_OK;
    int      shift = (offset & 0x1) * 16;

    ret            = sp805_reg_read(edev->private, offset, &val);

    if (VMM_OK == ret) {
        *dst = (val >> shift) & 0xFFFF;
    }

    return ret;
}

/**
 * @brief 按 32 位宽度读取 SP805 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param dst    输出参数：成功时写入完整 32 位寄存器值
 * @return 读取成功返回 VMM_OK，否则返回 sp805_reg_read() 的错误码
 */
static int sp805_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    uint32_t val = 0;
    int      ret = VMM_OK;

    ret          = sp805_reg_read(edev->private, offset, &val);

    if (VMM_OK == ret) {
        *dst = val;
    }

    return ret;
}

/**
 * @brief 按 32 位宽度写入 SP805 寄存器
 * @param sp805 看门狗状态指针
 * @param offset 寄存器字节偏移（自动按 4 字节对齐）
 * @param val    客户机写入的 32 位数据
 * @return 写入成功或寄存器处于锁定状态返回 VMM_OK（锁定仅打印警告），
 *         偏移非法返回 VMM_ERR_INVALID
 * @details 写 WDT_LOAD 重启计数器；写 WDT_CTRL 依据 INTEN 位启停计数器，
 *          关闭中断时若中断线仍挂起则先行拉低；写 WDT_IT_CLR 清除中断并
 *          重启计数器；WDT_VALUE/WDT_IT_RIS/WDT_IT_MIS 只读，忽略写入。
 */
static int sp805_reg_write(struct sp805_state *sp805, physical_addr_t offset, uint32_t val)
{
    int ret = VMM_OK;

    offset &= ~0x3;

    if (sp805->locked) {
        sp805_warning(sp805, "Registers are locked\n");
        return VMM_OK;
    }

    vmm_spin_lock(&sp805->lock);

    switch (offset) {
        case WDT_LOAD:
            sp805->load = val;
            _sp805_counter_reload(sp805);
            break;

        case WDT_VALUE:
            /* WDT_VALUE: Read only */
            break;

        case WDT_CTRL:
            if (likely(val & WDT_CTRL_INTEN)) {
                /* Enabling IRQ */
                if (!(sp805->ctrl & WDT_CTRL_INTEN)) {
                    /* The interrupt was disabled. Enabled now */
                    _sp805_counter_reload(sp805);
                }
            } else {
                _sp805_counter_stop(sp805);

                /* Disabling IRQ */
                if (unlikely(sp805->irq_level)) {
                    /* The interrupts is disabled */
                    vmm_device_emulate_emulate_irq(sp805->guest, sp805->irq, 0);
                }
            }

            sp805->ctrl = val & WDT_CTRL_MASK;
            break;

        case WDT_IT_CLR:
            if (likely(sp805->irq_level)) {
                vmm_device_emulate_emulate_irq(sp805->guest, sp805->irq, 0);
                sp805->irq_level = 0;
                _sp805_counter_reload(sp805);
            }

            break;

        case WDT_IT_RIS:
            /* WDT_IT_RIS: Read only */
            break;

        case WDT_IT_MIS:
            /* WDT_IT_MIS: Read only */
            break;

        case WDT_LOCK:
            /* WDT_LOCK: Special 32-bit write case */
            break;

        default:
            ret = VMM_ERR_INVALID;
            break;
    };

    vmm_spin_unlock(&sp805->lock);

    return ret;
}

/**
 * @brief 按 8 位宽度写入 SP805 寄存器（读-改-写）
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 8 位数据
 * @return 写入成功返回 VMM_OK，读回原值失败时返回 sp805_reg_read() 的错误码
 */
static int sp805_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    uint32_t            val  = 0;
    uint32_t            mask = 0xFF;
    int                 rc, shift = (offset & 3) * 8;
    struct sp805_state *sp805 = edev->private;

    sp805_debug(sp805, "%s: Write 0x%02x at 0x%08x\n", src, offset);
    rc = sp805_reg_read(sp805, offset, &val);

    if (rc != VMM_OK) {
        return rc;
    }

    val &= mask;

    mask <<= shift;
    val = (src << shift) | (val & ~mask);

    return sp805_reg_write(sp805, offset, val);
}

/**
 * @brief 按 16 位宽度写入 SP805 寄存器（读-改-写）
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 16 位数据
 * @return 写入成功返回 VMM_OK，读回原值失败时返回 sp805_reg_read() 的错误码
 */
static int sp805_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    uint32_t            val  = 0;
    uint32_t            mask = 0xFFFF;
    int                 rc, shift = (offset & 1) * 16;
    struct sp805_state *sp805 = edev->private;

    sp805_debug(sp805, "%s: Write 0x%04x at 0x%08x\n", src, offset);
    rc = sp805_reg_read(sp805, offset, &val);

    if (rc != VMM_OK) {
        return rc;
    }

    val &= mask;

    mask <<= shift;
    val = (src << shift) | (val & ~mask);

    return sp805_reg_write(sp805, offset, val);
}

/**
 * @brief 按 32 位宽度写入 SP805 寄存器
 * @param edev   模拟设备实例指针
 * @param offset 设备 MMIO 区域内的字节偏移
 * @param src    客户机写入的 32 位数据
 * @return 写入成功返回 VMM_OK，否则返回 sp805_reg_write() 的错误码
 * @details 写 WDT_LOCK 时特殊处理：数据等于解锁口令 0x1ACCE551 则解除
 *          寄存器锁定，否则置为锁定；其余偏移走通用寄存器写路径。
 */
static int sp805_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    int                 ret   = VMM_OK;
    struct sp805_state *sp805 = edev->private;

    sp805_debug(sp805, "Write 0x%08x at 0x%08x\n", src, offset);

    if (WDT_LOCK == offset) {
        vmm_spin_lock(&sp805->lock);

        if (WDT_LOCK_ACCESS == src) {
            sp805->locked = 0;
            sp805_debug(sp805, "Unlocked\n");
        } else {
            sp805->locked = 1;
            sp805_debug(sp805, "Locked\n");
        }

        vmm_spin_unlock(&sp805->lock);
    } else {
        ret = sp805_reg_write(sp805, offset, src);
    }

    return ret;
}

/**
 * @brief 复位 SP805 寄存器影子状态到默认值
 * @param sp805 看门狗状态指针
 * @details 装载值与冻结计数值恢复为 0xFFFFFFFF，解除寄存器锁定，
 *          并刷新时间戳。
 */
static void sp805_reg_reset(struct sp805_state *sp805)
{
    vmm_spin_lock(&sp805->lock);

    sp805->load          = 0xFFFFFFFF;
    sp805->freezed_value = 0xFFFFFFFF;
    sp805->locked        = 0;
    sp805->timestamp     = vmm_timer_timestamp();

    vmm_spin_unlock(&sp805->lock);
}

/**
 * @brief 复位 SP805 模拟设备
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK
 */
static int sp805_emulator_reset(vmm_emulate_device_t *edev)
{
    struct sp805_state *sp805 = edev->private;

    sp805_debug(sp805, "Reset\n");
    sp805_reg_reset(sp805);

    return VMM_OK;
}

/**
 * @brief 看门狗计数到期的宿主定时器回调
 * @param evt 到期的定时器事件，其 private 指向看门狗状态
 * @details 中断使能时：若中断线已挂起（客户机未及时清除），视为超时
 *          失效并请求客户机重启；否则拉高中断线。随后重新启动计数器。
 */
static void sp805_emulator_event(vmm_timer_event_t *evt)
{
    struct sp805_state *sp805 = evt->private;

    sp805_debug(sp805, "Event\n");

    if (sp805->ctrl & WDT_CTRL_INTEN) {
        if (unlikely(sp805->irq_level)) {
            sp805_debug(sp805, "Request guest reboot\n");
            vmm_manager_guest_reboot_request(sp805->guest);
            return;
        } else {
            vmm_spin_lock(&sp805->lock);
            sp805->irq_level = 1;
            vmm_device_emulate_emulate_irq(sp805->guest, sp805->irq, 1);
            vmm_spin_unlock(&sp805->lock);
            sp805_debug(sp805, "IRQ triggered\n");
        }
    }

    vmm_spin_lock(&sp805->lock);
    _sp805_counter_reload(sp805);
    vmm_spin_unlock(&sp805->lock);
}

/**
 * @brief 探测并初始化匹配 DTS 节点的 SP805 看门狗实例
 * @param guest 所属客户机指针
 * @param edev  模拟设备实例指针，成功后其 private 指向新分配的状态
 * @param eid   设备树匹配表项指针，其 data 提供设备 ID 字节序列
 * @return 探测成功返回 VMM_OK；状态分配失败返回 VMM_ERR_FAIL，
 *         读取中断号失败返回设备树接口的错误码
 */
static int sp805_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc;
    struct sp805_state *sp805 = NULL;

    sp805                     = vmm_zalloc(sizeof(struct sp805_state));

    if (!sp805) {
        return VMM_ERR_FAIL;
    }

    sp805->edev  = edev;
    sp805->id    = eid->data;
    sp805->guest = guest;
    INIT_SPIN_LOCK(&sp805->lock);
    INIT_TIMER_EVENT(&sp805->event, sp805_emulator_event, sp805);

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &sp805->irq, 0);

    if (rc) {
        vmm_free(sp805);
        return rc;
    }

    edev->private = sp805;

    sp805_debug(sp805, "Probed\n");

    return VMM_OK;
}

/**
 * @brief 移除 SP805 模拟设备并释放其状态
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK
 */
static int sp805_emulator_remove(vmm_emulate_device_t *edev)
{
    struct sp805_state *sp805 = edev->private;

    sp805_debug(sp805, "Removed\n");
    vmm_timer_event_stop(&sp805->event);
    vmm_free(sp805);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief SP805 设备 ID 序列：0xFE0~0xFFC 偏移处读出的看门狗 ID 与 PrimeCell ID */
static const uint8_t sp805_ids[] = {
    /* Watchdog ID */
    0x05, 0x18, 0x14, 0x00,
    /* PrimeCell ID */
    0xd, 0xf0, 0x05, 0xb1};

/** @brief 设备树匹配表：兼容 primecell,sp805 看门狗节点 */
static struct vmm_device_tree_nodeid sp805_emuid_table[] = {
    {
     .type       = "watchdog",
     .compatible = "primecell,sp805",
     .data       = &sp805_ids,
     },
    {/* end of list */},
};

/** @brief SP805 模拟器操作表（本地字节序，注册到设备模拟框架） */
static vmm_emulator_t sp805_emulator = {
    .name        = "sp805",
    .match_table = sp805_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = sp805_emulator_probe,
    .read8       = sp805_emulator_read8,
    .write8      = sp805_emulator_write8,
    .read16      = sp805_emulator_read16,
    .write16     = sp805_emulator_write16,
    .read32      = sp805_emulator_read32,
    .write32     = sp805_emulator_write32,
    .reset       = sp805_emulator_reset,
    .remove      = sp805_emulator_remove,
};

/**
 * @brief 模块初始化：注册 SP805 模拟器
 * @return 注册成功返回 VMM_OK，否则返回 vmm_device_emulate_register_emulator() 的错误码
 */
static int __init sp805_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&sp805_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sp805_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&sp805_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
