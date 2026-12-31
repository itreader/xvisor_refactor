/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file vminfo.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 客户机/虚拟机信息（Guest/VM Info）模拟器
 * @details 向客户机暴露一块只读信息区：魔术字、厂商标识、版本、VCPU 数、
 *          时钟频率以及最多四段客户机 RAM 的基址/大小；RAM 信息通过监听
 *          客户机地址空间初始化事件填充。写操作一律拒绝。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#define MODULE_DESC        "Guest/VM Info Emulator"    /**< 模块描述 */
#define MODULE_AUTHOR      "Anup Patel"                /**< 模块作者 */
#define MODULE_LICENSE     "GPL"                       /**< 模块许可证 */
#define MODULE_IPRIORITY   0                           /**< 模块初始化优先级 */
#define MODULE_INIT        vminfo_emulator_init        /**< 模块入口函数 */
#define MODULE_EXIT        vminfo_emulator_exit        /**< 模块出口函数 */

/** @name VMINFO 信息区标识常量
 * @{ */
#define VMINFO_MAGIC       0xa4a297a6 /* virt */
#define VMINFO_VENDOR      0x52535658 /* XVSR */
#define VMINFO_VERSION_0_1 0x00000001
/** @} */

/**
 * @brief vminfo 设备状态，保存对外暴露的信息区字段
 */
struct vminfo_state {
    vmm_emulate_device_t *edev;       /**< 关联的模拟设备实例 */
    struct vmm_guest     *guest;      /**< 关联的客户机实例 */
    vmm_notifier_block_t  nb;         /**< 客户机地址空间事件通知块 */
    vmm_spinlock_t        lock;       /**< 信息区访问自旋锁 */
    uint32_t              magic;      /**< 魔术字（VMINFO_MAGIC） */
    uint32_t              vendor;     /**< 厂商标识（VMINFO_VENDOR） */
    uint32_t              version;    /**< 信息区版本（来自设备树节点 data） */
    uint32_t              vcpu_count; /**< 客户机 VCPU 数量 */
    uint32_t              boot_delay; /**< 启动延时（设备树 boot_delay，缺省 0xffffffff） */
    uint32_t              reserved1;  /**< 保留字段 1 */
    uint32_t              reserved2[6]; /**< 保留字段数组（0x28-0x3c） */
    uint32_t              ram0_base_ms; /**< RAM0 基址高 32 位 */
    uint32_t              ram0_base_ls; /**< RAM0 基址低 32 位 */
    uint32_t              ram0_size_ms; /**< RAM0 大小高 32 位 */
    uint32_t              ram0_size_ls; /**< RAM0 大小低 32 位 */
    uint32_t              ram1_base_ms; /**< RAM1 基址高 32 位 */
    uint32_t              ram1_base_ls; /**< RAM1 基址低 32 位 */
    uint32_t              ram1_size_ms; /**< RAM1 大小高 32 位 */
    uint32_t              ram1_size_ls; /**< RAM1 大小低 32 位 */
    uint32_t              ram2_base_ms; /**< RAM2 基址高 32 位 */
    uint32_t              ram2_base_ls; /**< RAM2 基址低 32 位 */
    uint32_t              ram2_size_ms; /**< RAM2 大小高 32 位 */
    uint32_t              ram2_size_ls; /**< RAM2 大小低 32 位 */
    uint32_t              ram3_base_ms; /**< RAM3 基址高 32 位 */
    uint32_t              ram3_base_ls; /**< RAM3 基址低 32 位 */
    uint32_t              ram3_size_ms; /**< RAM3 大小高 32 位 */
    uint32_t              ram3_size_ls; /**< RAM3 大小低 32 位 */
};

/**
 * @brief vminfo 信息区读回调
 * @details 持锁按字节偏移返回对应字段：0x00-0x14 为魔术字/厂商/版本/VCPU 数/
 *          启动延时，0x18-0x24 为时钟源与时钟芯片频率（高 32 位恒 0），
 *          0x40-0x7c 为四段 RAM 的基址与大小；未知偏移返回失败。
 * @param edev 模拟设备实例指针 [in]，从其 private 取信息区状态
 * @param offset 信息区字节偏移 [in]，须为已知字段且 4 字节对齐
 * @param dst 读取结果输出指针 [out]
 * @param size 访问宽度 [in]，本实现未使用
 * @return 成功返回 VMM_OK；偏移未知返回 VMM_ERR_FAIL
 */
static int vminfo_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    int                  rc = VMM_OK;
    struct vminfo_state *s  = edev->private;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* MAGIC */
            *dst = s->magic;
            break;

        case 0x04: /* VENDOR */
            *dst = s->vendor;
            break;

        case 0x08: /* VERSION */
            *dst = s->version;
            break;

        case 0x0c: /* VCPU_COUNT */
            *dst = s->vcpu_count;
            break;

        case 0x10: /* BOOT_DELAY */
            *dst = s->boot_delay;
            break;

        case 0x14: /* RESERVED */
            *dst = s->reserved1;
            break;

        case 0x18: /* CLOCKSOURCE_FREQ_MS */
            *dst = 0;
            break;

        case 0x1c: /* CLOCKSOURCE_FREQ_LS */
            *dst = vmm_timer_clocksource_frequency();
            break;

        case 0x20: /* CLOCKCHIP_FREQ_MS */
            *dst = 0;
            break;

        case 0x24: /* CLOCKCHIP_FREQ_LS */
            *dst = vmm_timer_clock_chip_frequency();
            break;

        case 0x28: /* RESERVED */
        case 0x2c: /* RESERVED */
        case 0x30: /* RESERVED */
        case 0x34: /* RESERVED */
        case 0x38: /* RESERVED */
        case 0x3c: /* RESERVED */
            *dst = s->reserved2[(offset - 0x28) >> 2];
            break;

        case 0x40: /* RAM0_BASE_MS */
            *dst = s->ram0_base_ms;
            break;

        case 0x44: /* RAM0_BASE_LS */
            *dst = s->ram0_base_ls;
            break;

        case 0x48: /* RAM0_SIZE_MS */
            *dst = s->ram0_size_ms;
            break;

        case 0x4c: /* RAM0_SIZE_LS */
            *dst = s->ram0_size_ls;
            break;

        case 0x50: /* RAM1_BASE_MS */
            *dst = s->ram1_base_ms;
            break;

        case 0x54: /* RAM1_BASE_LS */
            *dst = s->ram1_base_ls;
            break;

        case 0x58: /* RAM1_SIZE_MS */
            *dst = s->ram1_size_ms;
            break;

        case 0x5c: /* RAM1_SIZE_LS */
            *dst = s->ram1_size_ls;
            break;

        case 0x60: /* RAM2_BASE_MS */
            *dst = s->ram2_base_ms;
            break;

        case 0x64: /* RAM2_BASE_LS */
            *dst = s->ram2_base_ls;
            break;

        case 0x68: /* RAM2_SIZE_MS */
            *dst = s->ram2_size_ms;
            break;

        case 0x6c: /* RAM2_SIZE_LS */
            *dst = s->ram2_size_ls;
            break;

        case 0x70: /* RAM3_BASE_MS */
            *dst = s->ram3_base_ms;
            break;

        case 0x74: /* RAM3_BASE_LS */
            *dst = s->ram3_base_ls;
            break;

        case 0x78: /* RAM3_SIZE_MS */
            *dst = s->ram3_size_ms;
            break;

        case 0x7c: /* RAM3_SIZE_LS */
            *dst = s->ram3_size_ls;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief vminfo 信息区写回调
 * @details 信息区为只读，任何写请求一律拒绝，各参数均未使用。
 * @param edev 模拟设备实例指针 [in]，未使用
 * @param offset 写入的字节偏移 [in]，未使用
 * @param regmask 写数据位掩码 [in]，未使用
 * @param regval 待写入的值 [in]，未使用
 * @param size 访问宽度 [in]，未使用
 * @return 固定返回 VMM_ERR_NOTSUPP
 */
static int vminfo_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size)
{
    /* 信息区只读，不允许写入 */
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief vminfo 设备复位回调
 * @details 信息区内容无需复位动作，直接返回成功。
 * @param edev 模拟设备实例指针 [in]，未使用
 * @return 固定返回 VMM_OK
 */
static int vminfo_emulator_reset(vmm_emulate_device_t *edev)
{
    /* 无需任何复位动作 */
    return VMM_OK;
}

/**
 * @brief 客户机地址空间事件通知回调
 * @details 仅响应地址空间初始化（INIT）事件：按设备树 ram0_base~ram3_base
 *          属性查找对应内存区域，将各段基址与大小（高/低 32 位）写入信息区；
 *          设备树无该属性或找不到区域时保持原值不变。
 * @param nb 通知块指针 [in]，经 container_of 反推出 vminfo 状态
 * @param evt 事件类型 [in]，仅 VMM_GUEST_ADDRESS_SPACE_EVENT_INIT 被处理
 * @param data 事件携带数据 [in]，为 vmm_guest_address_space_event 指针
 * @return 非 INIT 事件或非本客户机事件返回 NOTIFY_DONE；处理完成返回 NOTIFY_OK
 */
static int vminfo_guest_address_space_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    physical_addr_t                       paddr;
    physical_size_t                       psize;
    struct vmm_region                    *reg;
    struct vmm_guest_address_space_event *edata = data;
    struct vminfo_state                  *s     = container_of(nb, struct vminfo_state, nb);

    if (evt != VMM_GUEST_ADDRESS_SPACE_EVENT_INIT) {
        /* 仅关心地址空间初始化事件，其余事件直接忽略
         *（原英文注释写作 unregister，与代码判断不符，已按实现更正）
         */
        return NOTIFY_DONE;
    }

    if (s->guest != edata->guest) {
        /* 仅处理本客户机的事件 */
        return NOTIFY_DONE;
    }

    if (!vmm_device_tree_read_physaddr(s->edev->node, "ram0_base", &paddr)) {
        reg = vmm_guest_find_region(s->guest, paddr, VMM_REGION_MEMORY, FALSE);

        if (reg) {
            psize           = VMM_REGION_GPHYS_END(reg) - paddr;
            s->ram0_base_ms = ((uint64_t)paddr >> 32) & 0xffffffff;
            s->ram0_base_ls = paddr & 0xffffffff;
            s->ram0_size_ms = ((uint64_t)psize >> 32) & 0xffffffff;
            s->ram0_size_ls = psize & 0xffffffff;
        }
    }

    if (!vmm_device_tree_read_physaddr(s->edev->node, "ram1_base", &paddr)) {
        reg = vmm_guest_find_region(s->guest, paddr, VMM_REGION_MEMORY, FALSE);

        if (reg) {
            psize           = VMM_REGION_GPHYS_END(reg) - paddr;
            s->ram1_base_ms = ((uint64_t)paddr >> 32) & 0xffffffff;
            s->ram1_base_ls = paddr & 0xffffffff;
            s->ram1_size_ms = ((uint64_t)psize >> 32) & 0xffffffff;
            s->ram1_size_ls = psize & 0xffffffff;
        }
    }

    if (!vmm_device_tree_read_physaddr(s->edev->node, "ram2_base", &paddr)) {
        reg = vmm_guest_find_region(s->guest, paddr, VMM_REGION_MEMORY, FALSE);

        if (reg) {
            psize           = VMM_REGION_GPHYS_END(reg) - paddr;
            s->ram2_base_ms = ((uint64_t)paddr >> 32) & 0xffffffff;
            s->ram2_base_ls = paddr & 0xffffffff;
            s->ram2_size_ms = ((uint64_t)psize >> 32) & 0xffffffff;
            s->ram2_size_ls = psize & 0xffffffff;
        }
    }

    if (!vmm_device_tree_read_physaddr(s->edev->node, "ram3_base", &paddr)) {
        reg = vmm_guest_find_region(s->guest, paddr, VMM_REGION_MEMORY, FALSE);

        if (reg) {
            psize           = VMM_REGION_GPHYS_END(reg) - paddr;
            s->ram3_base_ms = ((uint64_t)paddr >> 32) & 0xffffffff;
            s->ram3_base_ls = paddr & 0xffffffff;
            s->ram3_size_ms = ((uint64_t)psize >> 32) & 0xffffffff;
            s->ram3_size_ls = psize & 0xffffffff;
        }
    }

    return NOTIFY_OK;
}

/**
 * @brief vminfo 设备探测（probe）回调
 * @details 分配并初始化设备状态：填充魔术字、厂商标识、版本（取自匹配表项
 *          data）、VCPU 数，读取设备树 boot_delay（缺省 0xffffffff），随后
 *          注册地址空间事件监听并把状态挂到 edev->private。
 * @param guest 所属客户机实例指针 [in]
 * @param edev 模拟设备实例指针 [in,out]，探测成功后绑定 private
 * @param eid 匹配到的设备树节点标识项 [in]，其 data 携带信息区版本号
 * @return 成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；事件注册失败透传错误码
 */
static int vminfo_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                  rc;
    struct vminfo_state *s;

    s = vmm_zalloc(sizeof(struct vminfo_state));

    if (!s) {
        return VMM_ERR_NOMEM;
    }

    s->edev  = edev;
    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    s->magic      = VMINFO_MAGIC;
    s->vendor     = VMINFO_VENDOR;
    s->version    = (uint32_t)((uint64_t)eid->data);
    s->vcpu_count = guest->vcpu_count;

    if (vmm_device_tree_read_u32(s->edev->node, "boot_delay", &s->boot_delay)) {
        s->boot_delay = 0xffffffff;
    }

    s->nb.notifier_call = &vminfo_guest_address_space_notification;
    s->nb.priority      = 0;
    rc                  = vmm_guest_address_space_register_client(&s->nb);

    if (rc) {
        vmm_free(s);
        return rc;
    }

    edev->private = s;

    return VMM_OK;
}

/**
 * @brief vminfo 设备移除（remove）回调
 * @details 反注册地址空间事件监听并释放设备状态，清空 edev->private；
 *          状态不存在时不做任何操作。
 * @param edev 模拟设备实例指针 [in,out]，其 private 被释放并清空
 * @return 固定返回 VMM_OK
 */
static int vminfo_emulator_remove(vmm_emulate_device_t *edev)
{
    struct vminfo_state *s = edev->private;

    if (s) {
        vmm_guest_address_space_unregister_client(&s->nb);
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：compatible 为 "vminfo-0.1" 的 sys 节点，data 携带信息区版本号 */
static struct vmm_device_tree_nodeid vminfo_emuid_table[] = {
    {
     .type       = "sys",
     .compatible = "vminfo-0.1",
     .data       = (void *)VMINFO_VERSION_0_1,
     },
    {/* end of list */},
};

/** @brief 声明 vminfo 模拟器：小端访问，绑定 probe/remove/reset/read/write 回调 */
VMM_DECLARE_EMULATOR_SIMPLE(
    vminfo_emulator, "vminfo", vminfo_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, vminfo_emulator_probe, vminfo_emulator_remove,
    vminfo_emulator_reset, NULL, vminfo_emulator_read, vminfo_emulator_write);

/**
 * @brief 模块初始化：注册 vminfo 模拟器
 * @return 返回 vmm_device_emulate_register_emulator() 的结果
 */
static int __init vminfo_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&vminfo_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit vminfo_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&vminfo_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
