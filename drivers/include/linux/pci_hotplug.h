/**
 * @file drivers/include/linux/pci_hotplug.h
 * @brief 中文简要说明
 */
/*
 * PCI HotPlug Core Functions
 *
 * Copyright (C) 1995,2001 Compaq Computer Corporation
 * Copyright (C) 2001 Greg Kroah-Hartman (greg@kroah.com)
 * Copyright (C) 2001 IBM Corp.
 *
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE, GOOD TITLE or
 * NON INFRINGEMENT.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * Send feedback to <kristen.c.accardi@intel.com>
 *
 */
/**
 * @file pci_hotplug.h
 * @brief PCI 热插拔核心接口
 *
 * 定义 PCI 热插拔子系统的核心数据结构和接口，
 * 包括插槽操作回调、插槽状态信息和热插拔参数。
 */

#ifndef _PCI_HOTPLUG_H
#define _PCI_HOTPLUG_H

/**
 * @brief PCI 热插拔插槽操作集
 *
 * 热插拔 PCI 驱动向热插拔核心注册的回调函数表。
 * 当用户希望对特定插槽执行操作时 (查询信息、设置 LED、
 * 启用/禁用电源等)，核心会调用这些回调。
 */
struct hotplug_slot_ops {
    struct module *owner;                                                   /**<  拥有此操作集的模块 */
    const char    *mod_name;                                                /**<  模块名称 (KBUILD_MODNAME) */
    int (*enable_slot)(struct hotplug_slot *slot);                          /**<  启用指定插槽 */
    int (*disable_slot)(struct hotplug_slot *slot);                         /**<  禁用指定插槽 */
    int (*set_attention_status)(struct hotplug_slot *slot, uint8_t value);  /**<  设置注意 LED 状态 */
    int (*hardware_test)(struct hotplug_slot *slot, uint32_t value);        /**<  运行硬件测试 */
    int (*get_power_status)(struct hotplug_slot *slot, uint8_t *value);     /**<  获取当前电源状态 */
    int (*get_attention_status)(struct hotplug_slot *slot, uint8_t *value); /**<  获取当前注意状态 */
    int (*get_latch_status)(struct hotplug_slot *slot, uint8_t *value);     /**<  获取当前锁扣状态 */
    int (*get_adapter_status)(struct hotplug_slot *slot, uint8_t *value);   /**<  获取适配器存在状态 */
    int (*reset_slot)(struct hotplug_slot *slot, int probe);                /**<  重置插槽总线 */
};

/**
 * @brief PCI 热插拔插槽状态信息
 *
 * 用于通知热插拔核心插槽的当前状态。
 */
struct hotplug_slot_info {
    uint8_t power_status;     /**<  电源是否启用 (1=启用/0=禁用) */
    uint8_t attention_status; /**<  注意灯是否点亮 (1=亮/0=灭) */
    uint8_t latch_status;     /**<  锁扣是否关闭 (1=开/0=关) */
    uint8_t adapter_status;   /**<  插槽中是否有适配器 (1=有/0=无) */
};

/**
 * @brief PCI 热插拔插槽结构体
 *
 * 表示一个物理热插拔插槽，通过此结构体向热插拔核心注册。
 */
struct hotplug_slot {
    struct hotplug_slot_ops  *ops;              /**<  插槽操作集指针 */
    struct hotplug_slot_info *info;             /**<  插槽初始状态信息 */
    void (*release)(struct hotplug_slot *slot); /**<  注销时的释放回调 */
    void *private;                              /**<  驱动私有数据 */

    /* 以下变量仅供热插拔核心使用 */
    list_head_t      slot_list; /**<  插槽链表节点 */
    struct pci_slot *pci_slot;  /**<  关联的 PCI 插槽 */
};

/** @brief 获取热插拔插槽名称 */
static inline const char *hotplug_slot_name(const struct hotplug_slot *slot)
{
    return pci_slot_name(slot->pci_slot);
}

/** @brief 注册 PCI 热插拔插槽 (内部接口) */
int __pci_hp_register(struct hotplug_slot *slot, struct pci_bus *pbus, int nr, const char *name, struct module *owner, const char *mod_name);
/** @brief 注销 PCI 热插拔插槽 */
int pci_hp_deregister(struct hotplug_slot *slot);
/** @brief 变更热插拔插槽状态信息 */
int __must_check pci_hp_change_slot_info(struct hotplug_slot *slot, struct hotplug_slot_info *info);

/* use a define to avoid include chaining to get THIS_MODULE & friends */
#define pci_hp_register(slot, pbus, devnr, name) __pci_hp_register(slot, pbus, devnr, name, THIS_MODULE, KBUILD_MODNAME)

/**
 * @brief PCI 设置记录 (Type 0) - 传统 PCI 设备参数
 *
 * 从固件获取的 PCI 设备硬件配置参数。
 */
struct hpp_type0 {
    uint32_t revision;        /**<  记录修订版本 */
    uint8_t  cache_line_size; /**<  缓存行大小 */
    uint8_t  latency_timer;   /**<  延迟定时器值 */
    uint8_t  enable_serr;     /**<  是否启用 SERR# */
    uint8_t  enable_perr;     /**<  是否启用地址奇偶校验 */
};

/**
 * @brief PCI-X 设置记录 (Type 1) - PCI-X 设备参数
 */
struct hpp_type1 {
    uint32_t revision;      /**<  记录修订版本 */
    uint8_t  max_mem_read;  /**<  最大内存读取大小 */
    uint8_t  avg_max_split; /**<  平均最大拆分 */
    uint16_t tot_max_split; /**<  总计最大拆分 */
};

/**
 * @brief PCI Express 设置记录 (Type 2) - PCIe 设备参数
 *
 * 从固件获取的 PCIe 设备高级错误报告 (AER) 和链路控制参数。
 */
struct hpp_type2 {
    uint32_t revision;              /**<  记录修订版本 */
    uint32_t unc_err_mask_and;      /**<  不可纠正错误掩码 AND */
    uint32_t unc_err_mask_or;       /**<  不可纠正错误掩码 OR */
    uint32_t unc_err_sever_and;     /**<  不可纠正错误严重性 AND */
    uint32_t unc_err_sever_or;      /**<  不可纠正错误严重性 OR */
    uint32_t cor_err_mask_and;      /**<  可纠正错误掩码 AND */
    uint32_t cor_err_mask_or;       /**<  可纠正错误掩码 OR */
    uint32_t adv_err_cap_and;       /**<  高级错误能力 AND */
    uint32_t adv_err_cap_or;        /**<  高级错误能力 OR */
    uint16_t pci_exp_devctl_and;    /**<  PCIe 设备控制 AND */
    uint16_t pci_exp_devctl_or;     /**<  PCIe 设备控制 OR */
    uint16_t pci_exp_lnkctl_and;    /**<  PCIe 链路控制 AND */
    uint16_t pci_exp_lnkctl_or;     /**<  PCIe 链路控制 OR */
    uint32_t sec_unc_err_sever_and; /**<  次要不可纠正错误严重性 AND */
    uint32_t sec_unc_err_sever_or;  /**<  次要不可纠正错误严重性 OR */
    uint32_t sec_unc_err_mask_and;  /**<  次要不可纠正错误掩码 AND */
    uint32_t sec_unc_err_mask_or;   /**<  次要不可纠正错误掩码 OR */
};

/**
 * @brief 热插拔参数集合
 *
 * 聚合所有类型的 PCI 硬件配置参数，从固件获取。
 */
struct hotplug_params {
    struct hpp_type0 *t0;         /**<  Type0 参数指针 (不可用时为 NULL) */
    struct hpp_type1 *t1;         /**<  Type1 参数指针 (不可用时为 NULL) */
    struct hpp_type2 *t2;         /**<  Type2 参数指针 (不可用时为 NULL) */
    struct hpp_type0  type0_data; /**<  Type0 数据实例 */
    struct hpp_type1  type1_data; /**<  Type1 数据实例 */
    struct hpp_type2  type2_data; /**<  Type2 数据实例 */
};

#ifdef CONFIG_ACPI
#if 0
#include <linux/acpi.h>
int pci_get_hp_params(struct pci_dev *dev, struct hotplug_params *hpp);
int acpi_get_hp_hw_control_from_firmware(struct pci_dev *dev, uint32_t flags);
int acpi_pci_check_ejectable(struct pci_bus *pbus, acpi_handle handle);
int acpi_pci_detect_ejectable(acpi_handle handle);
#endif
#else
/**
 * @brief 未启用 ACPI 时获取 PCI 热插拔固件参数的实现
 *
 * 启用分支的 ACPI 取参声明整块被零恒假预处理分支屏蔽，因此本仓库中
 * 热插拔参数永远无法从固件取得。
 *
 * @param[in]  dev 目标 PCI 设备（桩内未使用）
 * @param[out] hpp 参数输出结构（桩内未使用）
 * @return 恒为 `-ENODEV`
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int pci_get_hp_params(struct pci_dev *dev, struct hotplug_params *hpp)
{
    return -ENODEV;
}
#endif
#endif
