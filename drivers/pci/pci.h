/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file pci.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 子系统内部接口与数据结构声明
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */
#ifndef DRIVERS_PCI_H
#define DRIVERS_PCI_H

#include <arch_pci.h>

/** @defgroup pci_internal PCI驱动内部接口
 *  @{
 */

/** @brief PCI配置空间大小（256字节） */
#define PCI_CFG_SPACE_SIZE     256
/** @brief PCIe扩展配置空间大小（4KB） */
#define PCI_CFG_SPACE_EXP_SIZE 4096

/** @brief PCIe链路速度查询表（外部） */
extern const unsigned char pcie_link_speed[];

/**
 * @brief 检查PCIe设备是否具有链路控制能力
 * @param dev PCI设备指针
 * @return true 具有链路控制能力，否则不具有
 */
bool pcie_cap_has_lnkctl(const struct pci_dev *dev);

#if !defined(CONFIG_DMI) && !defined(CONFIG_ACPI)
/**
 * @brief 创建固件标签文件（无DMI/ACPI时为空操作）
 * @param pdev PCI设备指针
 */
static inline void pci_create_firmware_label_files(struct pci_dev *pdev)
{
    return;
}

/**
 * @brief 删除固件标签文件（无DMI/ACPI时为空操作）
 * @param pdev PCI设备指针
 */
static inline void pci_remove_firmware_label_files(struct pci_dev *pdev)
{
    return;
}
#else
/**
 * @brief 创建固件标签文件
 * @param pdev PCI设备指针
 */
void pci_create_firmware_label_files(struct pci_dev *pdev);
/**
 * @brief 删除固件标签文件
 * @param pdev PCI设备指针
 */
void pci_remove_firmware_label_files(struct pci_dev *pdev);
#endif
/**
 * @brief 清理PCI ROM
 * @param dev PCI设备指针
 */
void pci_cleanup_rom(struct pci_dev *dev);
#ifdef HAVE_PCI_MMAP
/** @brief PCI内存映射接口类型 */
enum pci_mmap_api {
    PCI_MMAP_SYSFS, /**<  通过sysfs的mmap */
    PCI_MMAP_PROCFS /**<  通过procfs的mmap */
};

/**
 * @brief 检查PCI资源是否适合mmap映射
 * @param pdev PCI设备指针
 * @param resno 资源编号
 * @param vmai 虚拟内存区域描述符
 * @param mmap_api mmap接口类型
 * @return 0表示适合，负值表示不适合
 */
int pci_mmap_fits(struct pci_dev *pdev, int resno, struct vm_area_struct *vmai, enum pci_mmap_api mmap_api);
#endif
/**
 * @brief 探测PCI设备是否支持复位
 * @param dev PCI设备指针
 * @return 0表示支持复位，负值表示不支持
 */
int pci_probe_reset_function(struct pci_dev *dev);

/**
 * @brief 固件电源管理回调操作集
 *
 * 如果平台支持PCI设备电源管理，则所有回调函数都是必须的。
 */
struct pci_platform_pm_ops {
    /** @brief 检查设备是否可由平台固件管理电源 */
    bool (*is_manageable)(struct pci_dev *dev);
    /** @brief 调用平台固件设置设备电源状态 */
    int (*set_state)(struct pci_dev *dev, pci_power_t state);
    /** @brief 获取平台偏好的设备电源状态 */
    pci_power_t (*choose_state)(struct pci_dev *dev);
    /** @brief 启用/禁用系统唤醒能力 */
    int (*sleep_wake)(struct pci_dev *dev, bool enable);
    /** @brief 启用/禁用平台运行时唤醒事件 */
    int (*run_wake)(struct pci_dev *dev, bool enable);
};

/** @brief 设置平台电源管理操作集 */
int  pci_set_platform_pm(struct pci_platform_pm_ops *ops);
/** @brief 更新PCI设备当前电源状态 */
void pci_update_current_state(struct pci_dev *dev, pci_power_t state);
/** @brief 将PCI设备上电 */
void pci_power_up(struct pci_dev *dev);
/** @brief 禁用已启用的PCI设备 */
void pci_disable_enabled_device(struct pci_dev *dev);
/** @brief 完成运行时挂起操作 */
int  pci_finish_runtime_suspend(struct pci_dev *dev);
/** @brief PME唤醒回调 */
int  __pci_pme_wakeup(struct pci_dev *dev, void *ign);
/** @brief 配置空间访问时获取运行时PM引用 */
void pci_config_pm_runtime_get(struct pci_dev *dev);
/** @brief 配置空间访问后释放运行时PM引用 */
void pci_config_pm_runtime_put(struct pci_dev *dev);
/** @brief 初始化PCI设备电源管理 */
void pci_pm_init(struct pci_dev *dev);
/** @brief 释放能力保存缓冲区 */
void pci_free_cap_save_buffers(struct pci_dev *dev);
/** @brief 分配能力保存缓冲区 */
void pci_allocate_cap_save_buffers(struct pci_dev *dev);

#ifdef CONFIG_PCI_PM
/**
 * @brief 报告一次唤醒事件并阻止系统立即休眠
 *
 * @details 通知电源管理核心该设备产生了唤醒事件，并在 100 毫秒内不允许
 *          系统进入睡眠状态。
 *
 * @param[in] dev 目标设备
 */
static inline void pci_wakeup_event(struct pci_dev *dev)
{
    /* Wait 100 ms before the system can be put into a sleep state. */
    pm_wakeup_event(&dev->dev, 100);
}
#endif

/**
 * @brief 判断设备是否带有下级总线
 *
 * @details 桥设备会挂接 subordinate 总线，端点设备为 NULL。
 *
 * @param[in] pci_dev 目标设备
 * @return 存在下级总线时返回 true
 */
static inline bool pci_has_subordinate(struct pci_dev *pci_dev)
{
    return !!(pci_dev->subordinate);
}

/**
 * @brief VPD（关键产品数据）操作集
 */
struct pci_vpd_ops {
    ssize_t (*read)(struct pci_dev *dev, loff_t pos, size_t count, void *buf);        /**<  读取VPD */
    ssize_t (*write)(struct pci_dev *dev, loff_t pos, size_t count, const void *buf); /**<  写入VPD */
    void (*release)(struct pci_dev *dev);                                             /**<  释放VPD资源 */
};

/**
 * @brief VPD（关键产品数据）结构体
 */
struct pci_vpd {
    uint32_t                  len;  /**<  VPD数据长度 */
    const struct pci_vpd_ops *ops;  /**<  VPD操作集 */
    struct bin_attribute     *attr; /**<  sysfs VPD属性描述符 */
};

/** @brief 初始化PCI 2.2 VPD */
int pci_vpd_pci22_init(struct pci_dev *dev);

/**
 * @brief 释放设备的 VPD 访问实现
 *
 * @details 设备挂了 VPD 时调用其操作集的 release 回调，由具体实现释放
 *          私有状态；dev->vpd 本身不由本函数清空。
 *
 * @param[in] dev 目标设备
 */
static inline void pci_vpd_release(struct pci_dev *dev)
{
    if (dev->vpd) {
        dev->vpd->ops->release(dev);
    }
}

/* PCI /proc函数 */
#ifdef CONFIG_PROC_FS
/** @brief 将设备附加到proc文件系统 */
/**
 * @brief 在 procfs 中为设备创建条目
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功，负值为错误码
 */
int pci_proc_attach_device(struct pci_dev *dev);
/** @brief 从proc文件系统分离设备 */
/**
 * @brief 移除设备在 procfs 中的条目
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功，负值为错误码
 */
int pci_proc_detach_device(struct pci_dev *dev);
/** @brief 从proc文件系统分离总线 */
/**
 * @brief 移除总线在 procfs 中的条目
 *
 * @param[in] bus 目标总线
 * @return 0 表示成功，负值为错误码
 */
int pci_proc_detach_bus(struct pci_bus *bus);
#else
/**
 * @brief 未启用 procfs 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 * @return 恒返回 0
 */
static inline int pci_proc_attach_device(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 未启用 procfs 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 * @return 恒返回 0
 */
static inline int pci_proc_detach_device(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 未启用 procfs 时的空实现
 *
 * @param[in] bus 目标总线（未使用）
 * @return 恒返回 0
 */
static inline int pci_proc_detach_bus(struct pci_bus *bus)
{
    return 0;
}
#endif

/* PCI热插拔驱动使用的函数 */
/** @brief 添加PCI桥接器（热插拔场景） */
int pci_hp_add_bridge(struct pci_dev *dev);

#ifdef HAVE_PCI_LEGACY
/**
 * @brief 为总线创建传统 procfs 文件
 *
 * @param[in] bus 目标总线
 */
void pci_create_legacy_files(struct pci_bus *bus);
/**
 * @brief 删除总线上的传统 procfs 文件
 *
 * @param[in] bus 目标总线
 */
void pci_remove_legacy_files(struct pci_bus *bus);
#else
/**
 * @brief 未启用传统 PCI 接口时的空实现
 *
 * @param[in] bus 目标总线（未使用）
 */
static inline void pci_create_legacy_files(struct pci_bus *bus)
{
    return;
}

/**
 * @brief 未启用传统 PCI 接口时的空实现
 *
 * @param[in] bus 目标总线（未使用）
 */
static inline void pci_remove_legacy_files(struct pci_bus *bus)
{
    return;
}
#endif

/** @brief PCI总线列表读写信号量 */
extern struct rw_semaphore pci_bus_sem;

/** @brief PCI自旋锁 */
extern raw_spinlock_t pci_lock;

/** @brief PCI电源管理D3延迟时间（微秒） */
extern uint32_t pci_pm_d3_delay;

#ifdef CONFIG_PCI_MSI
/**
 * @brief 全局关闭 MSI 支持
 */
void pci_no_msi(void);
/**
 * @brief 初始化设备的 MSI 状态
 *
 * @param[in] dev 目标设备
 */
void pci_msi_init_pci_dev(struct pci_dev *dev);
#else
/**
 * @brief 未启用 MSI 时的空实现
 */
static inline void pci_no_msi(void) {}

/**
 * @brief 未启用 MSI 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 */
static inline void pci_msi_init_pci_dev(struct pci_dev *dev) {}
#endif

void pci_realloc_get_opt(char *);

#ifdef CONFIG_PCI_PM
/**
 * @brief 判断设备是否禁止使用 D1/D2 电源状态
 *
 * @details 设备自身标记了 no_d1d2，或其父桥标记了 no_d1d2 时返回非 0。
 *
 * @param[in] dev 目标设备
 * @return 禁止 D1/D2 时返回非 0
 */
static inline int pci_no_d1d2(struct pci_dev *dev)
{
    uint32_t parent_dstates = 0;

    if (dev->bus->self) {
        parent_dstates = dev->bus->self->no_d1d2;
    }

    return (dev->no_d1d2 || parent_dstates);
}
#endif

/**
 * @brief 判断一个设备 ID 表项是否匹配设备
 *
 * @details 厂商、设备、子系统厂商、子系统设备四项逐一比较，PCI_ANY_ID
 *          视为通配；类别则按表项给出的掩码比较。
 *
 * @param[in] id  单个设备 ID 表项
 * @param[in] dev 待匹配设备
 * @return 匹配时返回 id，否则返回 NULL
 */
static inline const struct pci_device_id *pci_match_one_device(const struct pci_device_id *id, const struct pci_dev *dev)
{
    if ((id->vendor == PCI_ANY_ID || id->vendor == dev->vendor) && (id->devid == PCI_ANY_ID || id->devid == dev->devid) &&
        (id->subvendor == PCI_ANY_ID || id->subvendor == dev->subsystem_vendor) &&
        (id->subdevice == PCI_ANY_ID || id->subdevice == dev->subsystem_device) && !((id->class ^ dev->class) & id->class_mask)) {
        return id;
    }

    return NULL;
}

#if 0
/* PCI slot sysfs helper code */
#define to_pci_slot(s)      container_of(s, struct pci_slot, kobj)

extern struct kset *pci_slots_kset;

struct pci_slot_attribute {
    struct attribute attr;
    ssize_t (*show)(struct pci_slot *, char *);
    ssize_t (*store)(struct pci_slot *, const char *, size_t);
};
#define to_pci_slot_attr(s) container_of(s, struct pci_slot_attribute, attr)
#endif

/**
 * @brief PCI BAR类型枚举
 */
enum pci_bar_type {
    pci_bar_unknown, /**<  标准PCI BAR探测 */
    pci_bar_io,      /**<  I/O端口 BAR */
    pci_bar_mem32,   /**<  32位内存 BAR */
    pci_bar_mem64,   /**<  64位内存 BAR */
};

bool pci_bus_read_dev_vendor_id(struct pci_bus *bus, int devfn, uint32_t *pl, int crs_timeout);
int  pci_setup_device(struct pci_dev *dev);
int  __pci_read_base(struct pci_dev *dev, enum pci_bar_type type, struct resource *res, uint32_t reg);
int  pci_resource_bar(struct pci_dev *dev, int resno, enum pci_bar_type *type);
void pci_configure_ari(struct pci_dev *dev);
void __pci_bus_size_bridges(struct pci_bus *bus, list_head_t *realloc_head);
void __pci_bus_assign_resources(const struct pci_bus *bus, list_head_t *realloc_head, list_head_t *fail_head);

/**
 * @brief 查询总线的 ARI 转发是否启用
 *
 * @details 根总线没有 self 设备，视为未启用；其余读取桥设备的 ARI 标志。
 *
 * @param[in] bus 目标总线
 * @return 启用返回 1，否则返回 0
 */
static inline int pci_ari_enabled(struct pci_bus *bus)
{
    return bus->self && bus->self->ari_enabled;
}

void pci_reassigndev_resource_alignment(struct pci_dev *dev);
void pci_disable_bridge_window(struct pci_dev *dev);

/* SR-IOV（单根I/O虚拟化） */
/**
 * @brief SR-IOV能力结构体
 *
 * 包含SR-IOV相关的寄存器、VF数量和资源等信息。
 */
struct pci_sriov {
    int             pos;            /**<  能力位置 */
    int             nres;           /**<  资源数量 */
    uint32_t        cap;            /**<  SR-IOV能力寄存器 */
    uint16_t        ctrl;           /**<  SR-IOV控制寄存器 */
    uint16_t        total_VFs;      /**<  关联PF的总VF数 */
    uint16_t        initial_VFs;    /**<  关联PF的初始VF数 */
    uint16_t        num_VFs;        /**<  可用VF数 */
    uint16_t        offset;         /**<  首个VF路由ID偏移 */
    uint16_t        stride;         /**<  后续VF步长 */
    uint32_t        pgsz;           /**<  BAR对齐页大小 */
    uint8_t         link;           /**<  功能依赖链接 */
    uint16_t        driver_max_VFs; /**<  驱动支持的最大VF数 */
    struct pci_dev *dev;            /**<  最低编号PF */
    struct pci_dev *self;           /**<  当前PF */
    struct mutex    lock;           /**<  VF总线锁 */
};

#ifdef CONFIG_PCI_ATS
/**
 * @brief 恢复设备的 ATS 能力状态
 *
 * @param[in] dev 目标设备
 */
void pci_restore_ats_state(struct pci_dev *dev);
#else
/**
 * @brief 未启用 ATS 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 */
static inline void pci_restore_ats_state(struct pci_dev *dev) {}
#endif /* CONFIG_PCI_ATS */

#ifdef CONFIG_PCI_IOV
/**
 * @brief 初始化设备的 SR-IOV 状态
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功，负值为错误码
 */
int             pci_iov_init(struct pci_dev *dev);
/**
 * @brief 释放设备的 SR-IOV 状态
 *
 * @param[in] dev 目标设备
 */
void            pci_iov_release(struct pci_dev *dev);
/**
 * @brief 查询 SR-IOV 资源对应的 BAR 编号
 *
 * @param[in] dev   目标设备
 * @param[in] resno 资源编号
 * @return BAR 编号；无对应 BAR 时返回 0
 */
int             pci_iov_resource_bar(struct pci_dev *dev, int resno);
resource_size_t pci_sriov_resource_alignment(struct pci_dev *dev, int resno);
/**
 * @brief 恢复设备的 SR-IOV 状态
 *
 * @param[in] dev 目标设备
 */
void            pci_restore_iov_state(struct pci_dev *dev);
/**
 * @brief 计算 SR-IOV 所需的总线号范围
 *
 * @param[in] bus 目标总线
 * @return 所需总线号数量；无 SR-IOV 设备时返回 0
 */
int             pci_iov_bus_range(struct pci_bus *bus);

#else
/**
 * @brief 未启用 SR-IOV 时的占位实现
 *
 * @param[in] dev 目标设备（未使用）
 * @return 恒返回 -ENODEV
 */
static inline int pci_iov_init(struct pci_dev *dev)
{
    return -ENODEV;
}

/**
 * @brief 未启用 SR-IOV 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 */
static inline void pci_iov_release(struct pci_dev *dev) {}

/**
 * @brief 未启用 SR-IOV 时的占位实现
 *
 * @param[in] dev   目标设备（未使用）
 * @param[in] resno 资源编号（未使用）
 * @return 恒返回 0
 */
static inline int pci_iov_resource_bar(struct pci_dev *dev, int resno)
{
    return 0;
}

/**
 * @brief 未启用 SR-IOV 时的空实现
 *
 * @param[in] dev 目标设备（未使用）
 */
static inline void pci_restore_iov_state(struct pci_dev *dev) {}

/**
 * @brief 未启用 SR-IOV 时的占位实现
 *
 * @param[in] bus 目标总线（未使用）
 * @return 恒返回 0
 */
static inline int pci_iov_bus_range(struct pci_bus *bus)
{
    return 0;
}

#endif /* CONFIG_PCI_IOV */

uint64_t pci_cardbus_resource_alignment(struct resource *);

/**
 * @brief 计算资源所需的对齐大小
 *
 * @details SR-IOV 资源使用 VF 对齐规则；CardBus 桥使用 CardBus 窗口
 *          对齐规则；其余资源按资源自身标志计算。
 *
 * @param[in] dev 资源所属设备
 * @param[in] res 目标资源
 * @return 对齐大小
 */
static inline resource_size_t pci_resource_alignment(struct pci_dev *dev, struct resource *res)
{
#ifdef CONFIG_PCI_IOV
    int resno = res - dev->resource;

    if (resno >= PCI_IOV_RESOURCES && resno <= PCI_IOV_RESOURCE_END) {
        return pci_sriov_resource_alignment(dev, resno);
    }

#endif

    if (dev->class >> 8 == PCI_CLASS_BRIDGE_CARDBUS) {
        return pci_cardbus_resource_alignment(res);
    }

    return resource_alignment(res);
}

void pci_enable_acs(struct pci_dev *dev);

/**
 * @brief PCI设备复位方法结构体
 *
 * 用于注册特定厂商/设备的自定义复位方法。
 */
struct pci_dev_reset_methods {
    uint16_t vendor; /**<  厂商ID */
    uint16_t device; /**<  设备ID */
    /** @brief 复位回调
     *  @param dev PCI设备
     *  @param probe 仅探测(1)还是执行复位(0)
     */
    int (*reset)(struct pci_dev *dev, int probe);
};

#ifdef CONFIG_PCI_QUIRKS
/**
 * @brief 调用设备专属复位方法
 *
 * @param[in] dev   目标设备
 * @param[in] probe 非 0 表示只探测是否支持，不实际复位
 * @return 0 表示成功；无匹配方法返回 -ENODEV
 */
int pci_dev_specific_reset(struct pci_dev *dev, int probe);
#else
/**
 * @brief 未启用 quirk 时的占位实现
 *
 * @param[in] dev   目标设备（未使用）
 * @param[in] probe 探测标志（未使用）
 * @return 恒返回 -ENODEV
 */
static inline int pci_dev_specific_reset(struct pci_dev *dev, int probe)
{
    return -ENODEV;
}
#endif

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











#endif /* DRIVERS_PCI_H */
