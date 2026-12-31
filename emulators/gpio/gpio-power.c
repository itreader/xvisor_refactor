/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file gpio-power.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief GPIO 电源从设备模拟器
 *
 * @details 通过两个输入 GPIO 线模拟电源按键：line 0 触发客户机重启，
 *          line 1 触发客户机关机，边沿采样类型由设备树 sample_type 指定。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define MODULE_DESC      "GPIO Power Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      gpio_power_emulator_init
#define MODULE_EXIT      gpio_power_emulator_exit

/**
 * @brief GPIO 电源输入线的边沿采样类型
 */
enum gpio_power_sample_type {
    GPIO_POWER_SAMPLE_EDGE_FALLING = 0,   /**< 下降沿触发 */
    GPIO_POWER_SAMPLE_EDGE_RISING  = 1,   /**< 上升沿触发 */
};

/**
 * @brief GPIO 电源模拟器私有状态
 */
struct gpio_power_state {
    struct vmm_guest           *guest;        /**< 所属客户机指针 */
    vmm_spinlock_t              lock;         /**< 保护 in_data 的自旋锁 */
    enum gpio_power_sample_type sample_type;  /**< 输入线边沿采样类型 */

    uint32_t in_data;                         /**< 两条输入线的当前电平位图 */
    uint32_t in_irq[2];                       /**< 两条输入线对应的 IRQ 号，[0] 重启、[1] 关机 */
};

/**
 * @brief          重置 GPIO 电源模拟器状态
 *
 * @param[in,out]  edev 模拟设备指针，其 private 指向模拟器私有状态
 *
 * @return         恒为 VMM_OK
 */
static int gpio_power_emulator_reset(vmm_emulate_device_t *edev)
{
    struct gpio_power_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->in_data = 0;

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief          处理设备仿真框架分发的 GPIO 输入 IRQ
 *
 * @param[in]      irq    触发的中断号
 * @param[in]      cpu    触发中断的 CPU 编号（本处理未使用）
 * @param[in]      level  当前中断电平：1 表示有效，0 表示无效
 * @param[in]      opaque 注册时传入的模拟器私有状态指针
 *
 * @details        先在 in_irq[] 中匹配中断号得到输入线序号，未命中则忽略；
 *                 按采样类型判断是否出现有效边沿（下降沿：原为高且现变低；
 *                 上升沿：原为低且现变高），更新 in_data 电平位图后，
 *                 若边沿有效则 line 0 发起客户机重启请求、
 *                 line 1 发起客户机关机请求
 */
static void gpio_power_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    uint32_t                 mask;
    int                      i, line;
    bool                     trigger = FALSE;
    struct gpio_power_state *s       = opaque;

    DPRINTF("%s: irq=%d cpu=%d level=%d\n", __func__, irq, cpu, level);

    line = -1;

    for (i = 0; i < 2; i++) {
        if (s->in_irq[i] == irq) {
            line = i;
            break;
        }
    }

    if (line == -1) {
        return;
    }

    mask = 1 << line;

    vmm_spin_lock(&s->lock);

    switch (s->sample_type) {
        case GPIO_POWER_SAMPLE_EDGE_FALLING:
            if ((s->in_data & mask) && !level) {
                trigger = TRUE;
            }

            break;

        case GPIO_POWER_SAMPLE_EDGE_RISING:
            if (!(s->in_data & mask) && level) {
                trigger = TRUE;
            }

            break;

        default:
            break;
    };

    s->in_data &= ~mask;

    s->in_data |= (level) ? mask : 0x0;

    vmm_spin_unlock(&s->lock);

    if (trigger) {
        switch (line) {
            case 0:
                vmm_manager_guest_reboot_request(s->guest);
                break;

            case 1:
                vmm_manager_guest_shutdown_request(s->guest);
                break;

            default:
                break;
        };
    }
}

static struct vmm_device_emulation_irqchip gpio_power_irqchip = {
    .name   = "GPIO_POWER",
    .handle = gpio_power_irq_handle,
};

/**
 * @brief          探测并初始化 GPIO 电源模拟器设备实例
 *
 * @param[in]      guest 模拟设备所属客户机指针
 * @param[in,out]  edev  模拟设备指针，成功时填充其 private 字段
 * @param[in]      eid    匹配到的设备树节点标识（本实现未使用）
 *
 * @return         VMM_OK 表示探测成功；VMM_ERR_FAIL 表示内存分配失败
 *                 或设备树读取失败；VMM_ERR_INVALID 表示 sample_type
 *                 取值非法
 *
 * @note           从设备树读取 in_irq 数组与 sample_type 字符串
 *                 （"edge-falling"/"edge-rising"），成功后为两条输入线
 *                 分别注册 IRQ chip 处理句柄
 */
static int gpio_power_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                      rc = VMM_OK;
    const char              *str;
    struct gpio_power_state *s;

    s = vmm_zalloc(sizeof(struct gpio_power_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto gpio_power_emulator_probe_done;
    }

    rc = vmm_device_tree_read_u32_array(edev->node, "in_irq", s->in_irq, array_size(s->in_irq));

    if (rc) {
        goto gpio_power_emulator_probe_freestate_failed;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    rc = vmm_device_tree_read_string(edev->node, "sample_type", &str);

    if (rc) {
        goto gpio_power_emulator_probe_freestate_failed;
    }

    if (!strcmp(str, "edge-falling")) {
        s->sample_type = GPIO_POWER_SAMPLE_EDGE_FALLING;
    } else if (!strcmp(str, "edge-rising")) {
        s->sample_type = GPIO_POWER_SAMPLE_EDGE_RISING;
    } else {
        rc = VMM_ERR_INVALID;
        goto gpio_power_emulator_probe_freestate_failed;
    }

    vmm_device_emulate_register_irqchip(guest, s->in_irq[0], &gpio_power_irqchip, s);
    vmm_device_emulate_register_irqchip(guest, s->in_irq[1], &gpio_power_irqchip, s);

    edev->private = s;

    goto gpio_power_emulator_probe_done;

gpio_power_emulator_probe_freestate_failed:
    vmm_free(s);
gpio_power_emulator_probe_done:
    return rc;
}

/**
 * @brief          移除 GPIO 电源模拟器设备实例
 *
 * @param[in,out]  edev 模拟设备指针，移除后其 private 字段被置空
 *
 * @return         VMM_OK 表示移除成功；VMM_ERR_FAIL 表示状态指针为空
 */
static int gpio_power_emulator_remove(vmm_emulate_device_t *edev)
{
    struct gpio_power_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_device_emulate_unregister_irqchip(s->guest, s->in_irq[0], &gpio_power_irqchip, s);
    vmm_device_emulate_unregister_irqchip(s->guest, s->in_irq[1], &gpio_power_irqchip, s);
    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid gpio_power_emuid_table[] = {
    {
     .type       = "gpio-slave",
     .compatible = "gpio-power",
     },
    {/* end of list */                         },
};

static vmm_emulator_t gpio_power_emulator = {
    .name        = "gpio-power",
    .match_table = gpio_power_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = gpio_power_emulator_probe,
    .reset       = gpio_power_emulator_reset,
    .remove      = gpio_power_emulator_remove,
};

/**
 * @brief          模块初始化入口：注册 GPIO 电源模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的返回值，
 *                 VMM_OK 表示注册成功，其它为错误码
 */
static int __init gpio_power_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&gpio_power_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit gpio_power_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&gpio_power_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
