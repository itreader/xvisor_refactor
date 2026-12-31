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
 * @file gpio-forward.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief GPIO 转发从设备模拟器
 *
 * @details 在宿主 Linux GPIO 描述符与客户机虚拟中断之间建立双向转发通道：
 *          客户机触发 in_irq 时把电平写入对应宿主输出引脚，宿主输入引脚的
 *          电平经同步消息作为 out_irq 注入客户机，并支持两端共用引脚的
 *          双向方向切换同步。
 */

#include <emu/gpio_sync.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)      /**< DEBUG 打开时输出调试打印 */
#else
#define DPRINTF(msg...)                      /**< DEBUG 关闭时调试打印为空操作 */
#endif

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "GPIO Forward Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      gpio_forward_emulator_init
#define MODULE_EXIT      gpio_forward_emulator_exit

/**
 * @brief GPIO 转发模拟器状态
 * @details in_* 组描述"客户机驱动宿主引脚"的通道：客户机触发 in_irq[i] 时，
 *          其电平被转发写入宿主引脚 out_gpio[i]；out_* 组描述"宿主引脚驱动
 *          客户机"的通道：读取宿主引脚 in_gpio[i] 的电平并以 out_irq[i]
 *          注入客户机。in_gpio_bidir[i] 标记 in_gpio[i] 是否与某个 out_gpio
 *          为同一物理引脚（双向引脚）。
 */
struct gpio_forward_state {
    struct vmm_guest *guest;          /**< 所属客户机实例 */

    uint32_t           in_count;      /**< in 通道条目数（in_irq/out_gpio 数组长度） */
    uint32_t          *in_irq;        /**< 客户机触发、由本模拟器承接的虚拟中断号数组 */
    struct gpio_desc **out_gpio;      /**< 与 in_irq 一一对应的宿主输出 GPIO 描述符数组 */

    uint32_t           out_count;     /**< out 通道条目数（out_irq/in_gpio 数组长度） */
    uint32_t          *out_irq;       /**< 向客户机注入的虚拟中断号数组 */
    struct gpio_desc **in_gpio;       /**< 与 out_irq 一一对应的宿主输入 GPIO 描述符数组 */
    bool              *in_gpio_bidir; /**< out 通道各引脚是否为与 in 通道共用的双向引脚 */
};

/**
 * @brief 复位回调：恢复所有转发引脚的默认方向
 * @param edev 模拟设备实例，其 private 指向 GPIO 转发状态
 * @return 恒为 VMM_OK
 * @details 把全部宿主输出引脚 out_gpio 置为输出低电平；非双向的宿主输入
 *          引脚 in_gpio 置回输入方向（双向引脚由同步机制按需切换）。
 */
static int gpio_forward_emulator_reset(vmm_emulate_device_t *edev)
{
    int                        i;
    struct gpio_forward_state *s = edev->private;

    for (i = 0; i < s->in_count; i++) {
        gpiod_direction_output(s->out_gpio[i], 0);
    }

    for (i = 0; i < s->out_count; i++) {
        if (!s->in_gpio_bidir[i]) {
            gpiod_direction_input(s->in_gpio[i]);
        }
    }

    return VMM_OK;
}

/**
 * @brief 客户机侧请求把指定宿主 GPIO 切换为输入方向
 * @param g 发起请求的客户机实例（本实现未使用）
 * @param p 指向 gpio_desc 的不透明指针，即待切换方向的 GPIO 描述符
 */
static void gpio_forward_do_direction_input(struct vmm_guest *g, void *p)
{
    struct gpio_desc *gpio = p;

    if (gpiod_get_direction(gpio) != GPIOF_DIR_IN) {
        DPRINTF("%s: make gpio=%d as input\n", __func__, desc_to_gpio(gpio));
        gpiod_direction_input(gpio);
    }
}

/**
 * @brief 客户机侧请求把指定宿主 GPIO 切换为输出方向
 * @param g 发起请求的客户机实例（本实现未使用）
 * @param p 指向 gpio_desc 的不透明指针，即待切换方向的 GPIO 描述符
 * @details 方向不是输出时调用 gpiod_direction_output 并输出低电平。
 */
static void gpio_forward_do_direction_output(struct vmm_guest *g, void *p)
{
    struct gpio_desc *gpio = p;

    if (gpiod_get_direction(gpio) != GPIOF_DIR_OUT) {
        DPRINTF("%s: make gpio=%d as output\n", __func__, desc_to_gpio(gpio));
        gpiod_direction_output(gpio, 0);
    }
}

/**
 * @brief 同步回调：处理对端发来的 GPIO 方向/电平同步消息
 * @param edev 模拟设备实例，其 private 指向 GPIO 转发状态
 * @param val  同步类型，取 GPIO_EMU_SYNC_DIRECTION_IN、
 *             GPIO_EMU_SYNC_DIRECTION_OUT 或 GPIO_EMU_SYNC_VALUE
 * @param v    指向 struct gpio_emu_sync 的同步负载，携带被同步的 irq 号
 * @return VMM_OK 表示处理成功；VMM_ERR_INVALID 表示 v 为 NULL 或同步类型未知
 * @details 方向同步仅在命中双向引脚时通过客户机操作请求切换宿主引脚方向；
 *          电平同步读取对应宿主引脚 in_gpio 的电平并以 sync->irq 注入客户机。
 */
static int gpio_forward_emulator_sync(vmm_emulate_device_t *edev, uint64_t val, void *v)
{
    bool                       bidir;
    struct gpio_desc          *gpio;
    int                        i, j, level, rc = VMM_OK;
    struct gpio_forward_state *s    = edev->private;
    struct gpio_emu_sync      *sync = v;

    if (!sync) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: type=%d irq=%d\n", __func__, (int)val, (int)sync->irq);

    switch (val) {
        case GPIO_EMU_SYNC_DIRECTION_IN:
            gpio  = NULL;
            bidir = FALSE;

            for (i = 0; i < s->out_count; i++) {
                if (s->out_irq[i] == sync->irq) {
                    gpio  = s->in_gpio[i];
                    bidir = s->in_gpio_bidir[i];
                    break;
                }
            }

            if (gpio && bidir) {
                DPRINTF("%s: bi-direction gpio=%d\n", __func__, desc_to_gpio(gpio));
                vmm_manager_guest_operation_request(s->guest, gpio_forward_do_direction_input, gpio);
            }

            break;

        case GPIO_EMU_SYNC_DIRECTION_OUT:
            gpio  = NULL;
            bidir = FALSE;

            for (i = 0; i < s->in_count; i++) {
                if (s->in_irq[i] == sync->irq) {
                    gpio = s->out_gpio[i];

                    for (j = 0; j < s->out_count; j++) {
                        if (s->in_gpio[j] == gpio) {
                            bidir = s->in_gpio_bidir[j];
                            break;
                        }
                    }

                    break;
                }
            }

            if (gpio && bidir) {
                DPRINTF("%s: bi-direction gpio=%d\n", __func__, desc_to_gpio(gpio));
                vmm_manager_guest_operation_request(s->guest, gpio_forward_do_direction_output, gpio);
            }

            break;

        case GPIO_EMU_SYNC_VALUE:
            gpio = NULL;

            for (i = 0; i < s->out_count; i++) {
                if (s->out_irq[i] == sync->irq) {
                    gpio = s->in_gpio[i];
                    break;
                }
            }

            if (gpio) {
                level = __gpio_get_value(desc_to_gpio(gpio));
                vmm_device_emulate_emulate_irq(s->guest, sync->irq, level);
            }

            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief 虚拟中断处理：把客户机触发的 in_irq 电平转发到宿主输出引脚
 * @param irq    被触发的虚拟中断号，在 in_irq 数组中查找对应通道
 * @param cpu    触发中断的虚拟 CPU 编号（仅在 DEBUG 打印中使用）
 * @param level  中断电平，非零按 1、零按 0 写入宿主引脚
 * @param opaque 注册时传入的 GPIO 转发状态指针
 * @details irq 未命中任何 in_irq 条目时直接忽略；命中后以该通道对应的
 *          out_gpio[line] 引脚号调用 __gpio_set_value 输出电平。
 */
static void gpio_forward_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    int                        i, line;
    struct gpio_forward_state *s = opaque;

    DPRINTF("%s: irq=%d cpu=%d level=%d\n", __func__, irq, cpu, level);

    line = -1;

    for (i = 0; i < s->in_count; i++) {
        if (s->in_irq[i] == irq) {
            line = i;
            break;
        }
    }

    if (line == -1) {
        return;
    }

    __gpio_set_value(desc_to_gpio(s->out_gpio[line]), (level) ? 1 : 0);
}

/** @brief 注册到设备模拟框架的 GPIO 转发虚拟中断控制器描述 */
static struct vmm_device_emulation_irqchip gpio_forward_irqchip = {
    .name   = "GPIO_FORWARD",
    .handle = gpio_forward_irq_handle,
};

/**
 * @brief 探测回调：解析设备树通道表、请求宿主 GPIO 并注册中断转发
 * @param guest 宿主客户机实例，用于注册 irqchip 与命名 GPIO 请求
 * @param edev  模拟设备实例，成功后 edev->private 指向新建的转发状态
 * @param eid   设备树匹配项（本实现未使用）
 * @return VMM_OK 表示探测成功；VMM_ERR_NOMEM 表示状态或数组分配失败；
 *         其它非零值为设备树读取或 gpio_request 透传的错误码
 * @details 从设备树按 uint32_t 数组长度解析 in_irq 与 out_irq 条目数，
 *          in 通道为每个 in_irq 请求配对的 out_gpio 引脚；out 通道为每个
 *          out_irq 取 in_gpio 引脚，若该引脚与某 out_gpio 相同则复用之并
 *          标记 in_gpio_bidir（不再重复请求）。最后为每个 in_irq 注册
 *          gpio_forward_irq_handle 回调。任一步失败按已分配资源逐级回滚。
 */
static int gpio_forward_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                        rc = VMM_OK;
    uint32_t                   i, j, out_gpio, in_gpio;
    struct gpio_forward_state *s;

    s = vmm_zalloc(sizeof(struct gpio_forward_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto gpio_forward_emulator_probe_done;
    }

    s->guest     = guest;

    s->in_count  = vmm_device_tree_attrlen(edev->node, "in_irq");
    s->in_count  = s->in_count / sizeof(uint32_t);

    s->out_count = vmm_device_tree_attrlen(edev->node, "out_irq");
    s->out_count = s->out_count / sizeof(uint32_t);

    if (s->in_count) {
        s->in_irq = vmm_zalloc(s->in_count * sizeof(*s->in_irq));

        if (!s->in_irq) {
            rc = VMM_ERR_NOMEM;
            goto gpio_forward_emulator_probe_freestate;
        }

        s->out_gpio = vmm_zalloc(s->in_count * sizeof(*s->out_gpio));

        if (!s->out_gpio) {
            rc = VMM_ERR_NOMEM;
            goto gpio_forward_emulator_probe_freeinirq;
        }

        rc = vmm_device_tree_read_u32_array(edev->node, "in_irq", s->in_irq, s->in_count);

        if (rc) {
            goto gpio_forward_emulator_probe_freeoutgpio;
        }

        for (i = 0; i < s->in_count; i++) {
            rc = vmm_device_tree_read_u32_atindex(edev->node, "out_gpio", &out_gpio, i);

            if (rc) {
                goto gpio_forward_emulator_probe_reloutgpio;
            }

            rc = gpio_request(out_gpio, guest->name);

            if (rc) {
                goto gpio_forward_emulator_probe_reloutgpio;
            }

            s->out_gpio[i] = gpio_to_desc(out_gpio);
        }
    }

    if (s->out_count) {
        s->out_irq = vmm_zalloc(s->out_count * sizeof(*s->out_irq));

        if (!s->out_irq) {
            rc = VMM_ERR_NOMEM;
            goto gpio_forward_emulator_probe_freeoutgpio;
        }

        s->in_gpio = vmm_zalloc(s->out_count * sizeof(*s->in_gpio));

        if (!s->in_gpio) {
            rc = VMM_ERR_NOMEM;
            goto gpio_forward_emulator_probe_freeoutirq;
        }

        s->in_gpio_bidir = vmm_zalloc(s->out_count * sizeof(*s->in_gpio_bidir));

        if (!s->in_gpio_bidir) {
            rc = VMM_ERR_NOMEM;
            goto gpio_forward_emulator_probe_freeingpio;
        }

        rc = vmm_device_tree_read_u32_array(edev->node, "out_irq", s->out_irq, s->out_count);

        if (rc) {
            goto gpio_forward_emulator_probe_freeingpiob;
        }

        for (i = 0; i < s->out_count; i++) {
            rc = vmm_device_tree_read_u32_atindex(edev->node, "in_gpio", &in_gpio, i);

            if (rc) {
                goto gpio_forward_emulator_probe_relingpio;
            }

            s->in_gpio[i]       = NULL;
            s->in_gpio_bidir[i] = FALSE;

            for (j = 0; j < s->in_count; j++) {
                if (in_gpio == desc_to_gpio(s->out_gpio[j])) {
                    s->in_gpio[i]       = s->out_gpio[j];
                    s->in_gpio_bidir[i] = TRUE;
                    break;
                }
            }

            if (s->in_gpio[i]) {
                continue;
            }

            rc = gpio_request(in_gpio, guest->name);

            if (rc) {
                goto gpio_forward_emulator_probe_relingpio;
            }

            s->in_gpio[i] = gpio_to_desc(in_gpio);
        }
    }

    for (i = 0; i < s->in_count; i++) {
        vmm_device_emulate_register_irqchip(guest, s->in_irq[i], &gpio_forward_irqchip, s);
    }

    edev->private = s;

    goto gpio_forward_emulator_probe_done;

gpio_forward_emulator_probe_relingpio:

    for (i = 0; i < s->out_count; i++) {
        if (s->in_gpio[i] && !s->in_gpio_bidir[i]) {
            gpio_free(desc_to_gpio(s->in_gpio[i]));
            s->in_gpio[i]       = NULL;
            s->in_gpio_bidir[i] = FALSE;
        }
    }

gpio_forward_emulator_probe_freeingpiob:

    if (s->in_gpio_bidir) {
        vmm_free(s->in_gpio_bidir);
    }

gpio_forward_emulator_probe_freeingpio:

    if (s->in_gpio) {
        vmm_free(s->in_gpio);
    }

gpio_forward_emulator_probe_freeoutirq:

    if (s->out_irq) {
        vmm_free(s->out_irq);
    }

gpio_forward_emulator_probe_reloutgpio:

    for (i = 0; i < s->in_count; i++) {
        if (s->out_gpio[i]) {
            gpio_free(desc_to_gpio(s->out_gpio[i]));
            s->out_gpio[i] = NULL;
        }
    }

gpio_forward_emulator_probe_freeoutgpio:

    if (s->out_gpio) {
        vmm_free(s->out_gpio);
    }

gpio_forward_emulator_probe_freeinirq:

    if (s->in_irq) {
        vmm_free(s->in_irq);
    }

gpio_forward_emulator_probe_freestate:
    vmm_free(s);
gpio_forward_emulator_probe_done:
    return rc;
}

/**
 * @brief 移除回调：注销中断转发、释放 GPIO 与状态
 * @param edev 模拟设备实例，移除后其 private 被清空为 NULL
 * @return VMM_OK 表示移除成功；VMM_ERR_FAIL 表示 edev->private 为空
 * @details 逐个注销 in_irq 上的 gpio_forward_irqchip；释放 GPIO 时跳过
 *          双向共用引脚（in_gpio_bidir 为真者由 out_gpio 一侧统一释放），
 *          随后依次释放各数组与状态结构。
 */
static int gpio_forward_emulator_remove(vmm_emulate_device_t *edev)
{
    uint32_t                   i;
    struct gpio_forward_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    for (i = 0; i < s->in_count; i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, s->in_irq[i], &gpio_forward_irqchip, s);
    }

    for (i = 0; i < s->out_count; i++) {
        if (s->in_gpio[i] && !s->in_gpio_bidir[i]) {
            gpio_free(desc_to_gpio(s->in_gpio[i]));
            s->in_gpio[i]       = NULL;
            s->in_gpio_bidir[i] = FALSE;
        }
    }

    if (s->in_gpio_bidir) {
        vmm_free(s->in_gpio_bidir);
    }

    if (s->in_gpio) {
        vmm_free(s->in_gpio);
    }

    if (s->out_irq) {
        vmm_free(s->out_irq);
    }

    for (i = 0; i < s->in_count; i++) {
        if (s->out_gpio[i]) {
            gpio_free(desc_to_gpio(s->out_gpio[i]));
            s->out_gpio[i] = NULL;
        }
    }

    if (s->out_gpio) {
        vmm_free(s->out_gpio);
    }

    if (s->in_irq) {
        vmm_free(s->in_irq);
    }

    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief 设备树匹配表：以 type="gpio-slave" 且 compatible="gpio-forward" 命中本模拟器 */
static struct vmm_device_tree_nodeid gpio_forward_emuid_table[] = {
    {
     .type       = "gpio-slave",
     .compatible = "gpio-forward",
     },
    {/* end of list */                         },
};

/** @brief GPIO 转发模拟器对象：声明名称、匹配表、字节序及探测/复位/同步/移除回调 */
static vmm_emulator_t gpio_forward_emulator = {
    .name        = "gpio-forward",
    .match_table = gpio_forward_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = gpio_forward_emulator_probe,
    .reset       = gpio_forward_emulator_reset,
    .sync        = gpio_forward_emulator_sync,
    .remove      = gpio_forward_emulator_remove,
};

/**
 * @brief 模块初始化：向设备模拟框架注册 GPIO 转发模拟器
 * @return 透传 vmm_device_emulate_register_emulator 的返回码
 */
static int __init gpio_forward_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&gpio_forward_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit gpio_forward_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&gpio_forward_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
