/**
 * @file pci.h
 * @brief PCI核心定义和函数原型
 *
 * @defgroup pci PCI子系统核心接口
 * @{
 */
#ifndef LINUX_PCI_H
#define LINUX_PCI_H

#include <linux/mod_devicetable.h>

#include <linux/atomic.h>
#include <linux/compiler.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/list.h>
#include <linux/types.h>
#include <uapi/linux/pci.h>

#include <linux/pci_ids.h>

/** @brief PCI核心模块优先级 */
#define PCI_CORE_IPRIORITY            (1)
/** @brief PCI主机控制器模块优先级 */
#define PCI_HOST_CONTROLLER_IPRIORITY (PCI_CORE_IPRIORITY + 1)

/*
 * The PCI interface treats multi-function devices as independent
 * devices.  The slot/function address of each device is encoded
 * in a single byte as follows:
 *
 *  7:3 = slot
 *  2:0 = function
 *
 * PCI_DEVFN(), PCI_SLOT(), and PCI_FUNC() are defined in uapi/linux/pci.h.
 * In the interest of not exposing interfaces to user-space unnecessarily,
 * the following kernel-only defines are being added here.
 */
/** @brief 将总线号和设备功能号组合成PCI设备ID
 *  @param bus 总线号
 *  @param devfn 设备功能号
 */
#define PCI_DEVID(bus, devfn)         ((((uint16_t)(bus)) << 8) | (devfn))
/** @brief 从PCI设备ID提取总线号 */
#define PCI_BUS_NUM(x)                (((x) >> 8) & 0xff)

/** @brief 获取64位值的高32位 */
#define upper_32_bits(n)              ((uint32_t)(((n) >> 16) >> 16))

/**
 * @brief 设备DMA参数结构体
 *
 * 底层驱动可以设置这些值告知IOMMU代码关于scatter-gather的限制。
 */
struct device_dma_parameters {
    uint32_t max_segment_size;      /**<  最大段大小 */
    uint64_t segment_boundary_mask; /**<  段边界掩码 */
};

/**
 * @brief PCI物理插槽结构体
 */
struct pci_slot {
    char                 name[256]; /**<  插槽名称 */
    struct pci_bus      *bus;       /**<  插槽所在的总线 */
    list_head_t          list;      /**<  总线上插槽链表节点 */
    struct hotplug_slot *hotplug;   /**<  热插拔信息 */
    unsigned char        number;    /**<  插槽号 PCI_SLOT(pci_dev->devfn) */
};

/**
 * @brief 返回 PCI 物理插槽的名称字符串。
 * @param[in] slot 插槽结构体指针。
 * @return 指向 slot 内部 name 数组首元素的常量字符串指针。
 * @note 纯内联访问器，直接读取 slot->name，不校验 slot 是否为空。
 */
static inline const char *pci_slot_name(const struct pci_slot *slot)
{
    return slot->name;
}

/** @brief PCI mmap状态枚举（用于/proc/bus/pci/X/Y的mmap文件状态） */
enum pci_mmap_state {
    pci_mmap_io, /**<  I/O空间映射 */
    pci_mmap_mem /**<  内存空间映射 */
};

/** @brief PCI DMA方向定义 */
#define PCI_DMA_BIDIRECTIONAL 0 /**<  双向DMA */
#define PCI_DMA_TODEVICE      1 /**<  DMA到设备 */
#define PCI_DMA_FROMDEVICE    2 /**<  DMA从设备 */
#define PCI_DMA_NONE          3 /**<  无DMA */

/** @brief PCI资源区域编号定义 */
enum {
    /** @brief 标准PCI资源（BAR0~BAR5） */
    PCI_STD_RESOURCES,
    PCI_STD_RESOURCE_END = 5,

    /** @brief 扩展ROM资源 */
    PCI_ROM_RESOURCE,

    /* 设备特定资源 */
#ifdef CONFIG_PCI_IOV
    PCI_IOV_RESOURCES,
    PCI_IOV_RESOURCE_END = PCI_IOV_RESOURCES + PCI_SRIOV_NUM_BARS - 1,
#endif

    /** @brief 桥接器后面的总线资源 */
#define PCI_BRIDGE_RESOURCE_NUM 4

    PCI_BRIDGE_RESOURCES,
    PCI_BRIDGE_RESOURCE_END = PCI_BRIDGE_RESOURCES + PCI_BRIDGE_RESOURCE_NUM - 1,

    /** @brief 与PCI设备关联的总资源数 */
    PCI_NUM_RESOURCES,

    /** @brief 保持兼容性 */
    DEVICE_COUNT_RESOURCE = PCI_NUM_RESOURCES,
};

/** @brief PCI电源状态类型 */
typedef int __bitwise pci_power_t;

/** @brief 全功能状态 */
#define PCI_D0          ((pci_power_t __force)0)
/** @brief 低功耗状态D1 */
#define PCI_D1          ((pci_power_t __force)1)
/** @brief 低功耗状态D2 */
#define PCI_D2          ((pci_power_t __force)2)
/** @brief 深度休眠状态D3hot */
#define PCI_D3hot       ((pci_power_t __force)3)
/** @brief 深度休眠状态D3cold */
#define PCI_D3cold      ((pci_power_t __force)4)
/** @brief 未知电源状态 */
#define PCI_UNKNOWN     ((pci_power_t __force)5)
/** @brief 电源状态错误 */
#define PCI_POWER_ERROR ((pci_power_t __force) - 1)

/* Remember to update this when the list above changes! */
extern const char *pci_power_names[];

/**
 * @brief 将 pci_power_t 电源状态转换为对应的名称字符串。
 * @param[in] state 电源状态（PCI_D0 至 PCI_UNKNOWN，或 PCI_POWER_ERROR）。
 * @return 指向 pci_power_names[] 中对应表项的常量字符串指针。
 * @note 实现以 1 加 state 的整数值作下标：数组首项 error 恰好对应 PCI_POWER_ERROR（负一），
 *       其后依次为 D0、D1、D2、D3hot、D3cold、unknown。state 越界会导致数组越界读取。
 */
static inline const char *pci_power_name(pci_power_t state)
{
    return pci_power_names[1 + (int)state];
}

#define PCI_PM_D2_DELAY    200
#define PCI_PM_D3_WAIT     10
#define PCI_PM_D3COLD_WAIT 100
#define PCI_PM_BUS_WAIT    50

/** @brief PCI通道状态类型，描述CPU与PCI设备之间的连接状态 */
typedef uint32_t __bitwise pci_channel_state_t;

/** @brief PCI通道状态枚举 */
enum pci_channel_state {
    pci_channel_io_normal       = (__force pci_channel_state_t)1, /**<  I/O通道正常 */
    pci_channel_io_frozen       = (__force pci_channel_state_t)2, /**<  I/O通道被冻结 */
    pci_channel_io_perm_failure = (__force pci_channel_state_t)3, /**<  PCI设备故障 */
};

/** @brief PCIe复位状态类型 */
typedef uint32_t __bitwise pcie_reset_state_t;

/** @brief PCIe复位状态枚举 */
enum pcie_reset_state {
    pcie_deassert_reset = (__force pcie_reset_state_t)1, /**<  取消复位 */
    pcie_warm_reset     = (__force pcie_reset_state_t)2, /**<  使用#PERST复位 */
    pcie_hot_reset      = (__force pcie_reset_state_t)3  /**<  PCIe热复位 */
};

/** @brief PCI设备标志类型 */
typedef unsigned short __bitwise pci_dev_flags_t;

/** @brief PCI设备标志枚举 */
enum pci_dev_flags {
    /* INTX_DISABLE in PCI_COMMAND register disables MSI
     * generation too.
     */
    PCI_DEVICE_FLAGS_MSI_INTX_DISABLE_BUG = (__force pci_dev_flags_t)(1 << 0),
    /* Device configuration is irrevocably lost if disabled into D3 */
    PCI_DEVICE_FLAGS_NO_D3                = (__force pci_dev_flags_t)(1 << 1),
    /* Provide indication device is assigned by a Virtual Machine Manager */
    PCI_DEVICE_FLAGS_ASSIGNED             = (__force pci_dev_flags_t)(1 << 2),
    /* Flag for quirk use to store if quirk-specific ACS is enabled */
    PCI_DEVICE_FLAGS_ACS_ENABLED_QUIRK    = (__force pci_dev_flags_t)(1 << 3),
    /* Flag to indicate the device uses dma_alias_devfn */
    PCI_DEVICE_FLAGS_DMA_ALIAS_DEVFN      = (__force pci_dev_flags_t)(1 << 4),
    /* Use a PCIe-to-PCI bridge alias even if !pci_is_pcie */
    PCI_DEVICE_FLAG_PCIE_BRIDGE_ALIAS     = (__force pci_dev_flags_t)(1 << 5),
};

enum pci_irq_reroute_variant {
    INTEL_IRQ_REROUTE_VARIANT = 1, /**<  Intel IRQ重路由变体 */
    MAX_IRQ_REROUTE_VARIANTS  = 3  /**<  最大IRQ重路由变体数 */
};

/** @brief PCI总线标志类型 */
typedef unsigned short __bitwise pci_bus_flags_t;

/** @brief PCI总线标志枚举 */
enum pci_bus_flags {
    PCI_BUS_FLAGS_NO_MSI   = (__force pci_bus_flags_t)1,
    PCI_BUS_FLAGS_NO_MMRBC = (__force pci_bus_flags_t)2,
};

/** @brief PCIe链路宽度枚举（来自PCI Express规范） */
enum pcie_link_width {
    PCIE_LNK_WIDTH_RESRV   = 0x00,
    PCIE_LNK_X1            = 0x01,
    PCIE_LNK_X2            = 0x02,
    PCIE_LNK_X4            = 0x04,
    PCIE_LNK_X8            = 0x08,
    PCIE_LNK_X12           = 0x0C,
    PCIE_LNK_X16           = 0x10,
    PCIE_LNK_X32           = 0x20,
    PCIE_LNK_WIDTH_UNKNOWN = 0xFF,
};

/** @brief PCI总线速度枚举（基于PCI热插拔规范） */
enum pci_bus_speed {
    PCI_SPEED_33MHz           = 0x00,
    PCI_SPEED_66MHz           = 0x01,
    PCI_SPEED_66MHz_PCIX      = 0x02,
    PCI_SPEED_100MHz_PCIX     = 0x03,
    PCI_SPEED_133MHz_PCIX     = 0x04,
    PCI_SPEED_66MHz_PCIX_ECC  = 0x05,
    PCI_SPEED_100MHz_PCIX_ECC = 0x06,
    PCI_SPEED_133MHz_PCIX_ECC = 0x07,
    PCI_SPEED_66MHz_PCIX_266  = 0x09,
    PCI_SPEED_100MHz_PCIX_266 = 0x0a,
    PCI_SPEED_133MHz_PCIX_266 = 0x0b,
    AGP_UNKNOWN               = 0x0c,
    AGP_1X                    = 0x0d,
    AGP_2X                    = 0x0e,
    AGP_4X                    = 0x0f,
    AGP_8X                    = 0x10,
    PCI_SPEED_66MHz_PCIX_533  = 0x11,
    PCI_SPEED_100MHz_PCIX_533 = 0x12,
    PCI_SPEED_133MHz_PCIX_533 = 0x13,
    PCIE_SPEED_2_5GT          = 0x14,
    PCIE_SPEED_5_0GT          = 0x15,
    PCIE_SPEED_8_0GT          = 0x16,
    PCIE_SPEED_16GT           = 0x17,
    PCIE_SPEED_32GT           = 0x18,
    PCI_SPEED_UNKNOWN         = 0xff,
};

/**
 * @brief PCI能力保存数据
 */
struct pci_cap_saved_data {
    uint16_t cap_nr;       /**<  能力编号 */
    bool     cap_extended; /**<  是否为扩展能力 */
    uint32_t size;         /**<  数据大小 */
    uint32_t data[0];      /**<  保存的数据（变长） */
};

/**
 * @brief PCI能力保存状态
 */
struct pci_cap_saved_state {
    struct hlist_node         next; /**<  哈希链表节点 */
    struct pci_cap_saved_data cap;  /**<  能力保存数据 */
};

struct pcie_link_state;
struct pci_vpd;
struct pci_sriov;
struct pci_ats;

/**
 * @brief PCI设备结构体
 *
 * 用于描述一个PCI设备，包含总线关联、配置空间信息、
 * 电源管理状态、DMA配置、资源等信息。
 */
struct pci_dev {
    list_head_t     bus_list;    /**<  总线上设备链表节点 */
    struct pci_bus *bus;         /**<  设备所在的总线 */
    struct pci_bus *subordinate; /**<  桥接器指向的下游总线 */

    void            *sysdata;    /**<  系统特定扩展数据钩子 */
    struct pci_slot *slot;       /**<  设备所在的物理插槽 */

    uint32_t       devfn;        /**<  编码的设备和功能索引 */
    unsigned short vendor;
    unsigned short devid;
    unsigned short subsystem_vendor;
    unsigned short subsystem_device;
    uint32_t class;                                  /**<  类代码（3字节：基类、子类、编程接口） */
    uint8_t  revision;                               /**<  PCI修订版本 */
    uint8_t  hdr_type;                               /**<  PCI头部类型（多功能标志已屏蔽） */
    uint8_t  pcie_cap;                               /**<  PCIe能力偏移 */
    uint8_t  msi_cap;                                /**<  MSI能力偏移 */
    uint8_t  msix_cap;                               /**<  MSI-X能力偏移 */
    uint8_t  pcie_mpss : 3;                          /**<  PCIe最大负载大小 */
    uint8_t  rom_base_reg;                           /**<  控制ROM的配置寄存器 */
    uint8_t  pin;                                    /**<  中断引脚 */
    uint16_t pcie_flags_reg;                         /**<  缓存的PCIe能力寄存器 */
    uint8_t  dma_alias_devfn;                        /**<  DMA别名的devfn */

    struct pci_driver *driver;                       /**<  分配此设备的驱动 */
    uint64_t           dma_mask;                     /**<  总线地址掩码 */

    struct device_dma_parameters dma_parms;          /**<  DMA参数 */
    uint64_t                     coherent_dma_mask;  /**<  一致性DMA掩码 */

    pci_power_t             current_state;           /**<  当前电源状态(D0-D3) */
    uint8_t                 pm_cap;                  /**<  电源管理能力偏移 */
    uint32_t                pme_support     : 5;     /**<  支持PME#的状态位掩码 */
    uint32_t                pme_interrupt   : 1;     /**<  PME中断支持 */
    uint32_t                pme_poll        : 1;     /**<  轮询PME状态位 */
    uint32_t                d1_support      : 1;     /**<  支持D1低功耗状态 */
    uint32_t                d2_support      : 1;     /**<  支持D2低功耗状态 */
    uint32_t                no_d1d2         : 1;     /**<  禁止D1和D2 */
    uint32_t                no_d3cold       : 1;     /**<  禁止D3cold */
    uint32_t                d3cold_allowed  : 1;     /**<  用户允许D3cold */
    uint32_t                wakeup_prepared : 1;     /**<  唤醒已准备 */
    uint32_t                runtime_d3cold  : 1;     /**<  是否经过运行时D3cold */
    uint32_t                ignore_hotplug  : 1;     /**<  忽略热插拔事件 */
    uint32_t                d3_delay;                /**<  D3->D0转换时间(ms) */
    uint32_t                d3cold_delay;            /**<  D3cold->D0转换时间(ms) */
    struct pcie_link_state *link_state;              /**<  ASPM链路状态 */

    uint32_t mmio_always_on : 1;                     /* disallow turning off io/mem
                                            decoding during bar sizing */

    pci_channel_state_t error_state;                 /**<  当前连接状态 */
    vmm_device_t        dev;                         /**<  通用设备接口 */

    int cfg_size;                                    /**<  配置空间大小 */

    uint32_t        irq;                             /**<  中断号 */
    struct resource resource[DEVICE_COUNT_RESOURCE]; /**<  I/O和内存区域及扩展ROM */

    bool            match_driver;                    /**<  是否跳过驱动挂载 */
    uint32_t        transparent          : 1;        /**<  减法解码PCI桥 */
    uint32_t        multifunction        : 1;        /**<  多功能设备的一部分 */
    uint32_t        is_added             : 1;        /**<  已添加 */
    uint32_t        is_busmaster         : 1;        /**<  设备是总线主控 */
    uint32_t        no_msi               : 1;        /**<  设备不使用MSI */
    uint32_t        no_64bit_msi         : 1;        /**<  设备只支持32位MSI */
    uint32_t        block_cfg_access     : 1;        /**<  配置空间访问被阻塞 */
    uint32_t        broken_parity_status : 1;        /**<  设备产生假奇偶校验 */
    uint32_t        irq_reroute_variant  : 2;        /**<  设备需要IRQ重路由 */
    uint32_t        msi_enabled          : 1;        /**<  MSI已启用 */
    uint32_t        msix_enabled         : 1;        /**<  MSI-X已启用 */
    uint32_t        ari_enabled          : 1;        /**<  ARI转发已启用 */
    uint32_t        is_managed           : 1;        /**<  设备已管理 */
    uint32_t        needs_freset         : 1;        /**<  设备需要基本复位 */
    uint32_t        state_saved          : 1;        /**<  状态已保存 */
    uint32_t        is_physical_func     : 1;        /**<  是物理功能 */
    uint32_t        is_virtual_func      : 1;        /**<  是虚拟功能 */
    uint32_t        reset_fn             : 1;        /**<  复位功能 */
    uint32_t        is_hotplug_bridge    : 1;        /**<  是热插拔桥 */
    uint32_t        broken_intx_masking  : 1;        /**<  INTx屏蔽损坏 */
    uint32_t        io_window_1k         : 1;        /**<  Intel P2P桥1K I/O窗口 */
    uint32_t        irq_managed          : 1;        /**<  IRQ已管理 */
    pci_dev_flags_t dev_flags;                       /**<  设备标志 */
    atomic_t        enable_cnt;                      /**<  pci_enable_device调用计数 */

    uint32_t          saved_config_space[16];        /**<  挂起时保存的配置空间 */
    struct hlist_head saved_cap_space;               /**<  保存的能力空间 */
    int               rom_attr_enabled;              /**<  ROM属性显示是否已启用 */
#ifdef CONFIG_PCI_MSI
    list_head_t                    msi_list;
    const struct attribute_group **msi_irq_groups;
#endif
    struct pci_vpd *vpd;                 /**<  VPD指针 */
#ifdef CONFIG_PCI_ATS
    union {
        struct pci_sriov *sriov;         /**<  SR-IOV能力相关 */
        struct pci_dev   *physical_func; /**<  关联的物理功能 */
    };
    struct pci_ats *ats;                 /**<  地址转换服务 */
#endif
    phys_addr_t rom;                     /**<  ROM物理地址（非来自BAR时） */
    size_t      romlen;                  /**<  ROM长度（非来自BAR时） */
    char       *driver_override;         /**<  强制匹配的驱动名称 */
};

/**
 * @brief 取回 PCI 功能对应的物理功能（PF）设备。
 * @param[in] dev 待解析的 PCI 设备，可能是 SR-IOV 虚拟功能（VF）。
 * @return 启用 CONFIG_PCI_IOV 且 dev 为 VF 时返回 dev 关联的 physical_func；否则原样返回 dev。
 * @note 未启用 CONFIG_PCI_IOV 时函数体退化为直接返回入参。
 */
static inline struct pci_dev *pci_physical_func(struct pci_dev *dev)
{
#ifdef CONFIG_PCI_IOV

    if (dev->is_virtual_func) {
        dev = dev->physical_func;
    }

#endif
    return dev;
}

struct pci_dev *pci_alloc_dev(struct pci_bus *bus);

#define to_pci_dev(n)       container_of(n, struct pci_dev, dev)
#define for_each_pci_dev(d) while ((d = pci_get_device(PCI_ANY_ID, PCI_ANY_ID, d)) != NULL)

/**
 * @brief 判断设备所在 I/O 通道是否处于离线（非正常）状态。
 * @param[in] pdev PCI 设备指针。
 * @return pdev 的 error_state 不等于 pci_channel_io_normal 时返回非零值，正常时返回 0。
 */
static inline int pci_channel_offline(struct pci_dev *pdev)
{
    return (pdev->error_state != pci_channel_io_normal);
}

/**
 * @brief PCI主机桥窗口结构体
 */
struct pci_host_bridge_window {
    list_head_t      list;   /**<  链表节点 */
    struct resource *res;    /**<  主机桥孔径（CPU地址） */
    resource_size_t  offset; /**<  总线地址 + offset = CPU地址 */
};

/**
 * @brief PCI主机桥结构体
 */
struct pci_host_bridge {
    struct device   dev;                          /**<  设备结构体 */
    struct pci_bus *bus;                          /**<  根总线 */
    list_head_t     windows;                      /**<  窗口链表 */
    void (*release_fn)(struct pci_host_bridge *); /**<  释放回调 */
    void *release_data;                           /**<  释放回调数据 */
};

#define to_pci_host_bridge(n) container_of(n, struct pci_host_bridge, dev)
void pci_set_host_bridge_release(struct pci_host_bridge *bridge, void (*release_fn)(struct pci_host_bridge *), void *release_data);

int pcibios_root_bridge_prepare(struct pci_host_bridge *bridge);

/*
 * The first PCI_BRIDGE_RESOURCE_NUM PCI bus resources (those that correspond
 * to P2P or CardBus bridge windows) go in a table.  Additional ones (for
 * buses below host bridges or subtractive decode bridges) go in the list.
 * Use pci_bus_for_each_resource() to iterate through all the resources.
 */

/*
 * PCI_SUBTRACTIVE_DECODE means the bridge forwards the window implicitly
 * and there's no way to program the bridge with the details of the window.
 * This does not apply to ACPI _CRS windows, even with the _DEC subtractive-
 * decode bit set, because they are explicit and can be programmed with _SRS.
 */
#define PCI_SUBTRACTIVE_DECODE 0x1

/**
 * @brief PCI总线资源结构体
 */
struct pci_bus_resource {
    list_head_t      list;         /**<  链表节点 */
    struct resource *res;          /**<  资源指针 */
    uint32_t         flags;        /**<  资源标志 */
};

#define PCI_REGION_FLAG_MASK 0x0fU /* These bits of resource flags tell us the PCI region flags */

/**
 * @brief PCI总线结构体
 *
 * 描述一条PCI总线，包含父总线、子总线链表、
 * 设备链表、配置访问操作集、资源等。
 */
struct pci_bus {
    list_head_t      node;                              /**<  总线链表节点 */
    struct pci_bus  *parent;                            /**<  父总线 */
    list_head_t      children;                          /**<  子总线链表 */
    list_head_t      devices;                           /**<  总线上的设备链表 */
    struct pci_dev  *self;                              /**<  父总线视角的桥接器设备 */
    list_head_t      slots;                             /**<  总线上的插槽链表 */
    struct resource *resource[PCI_BRIDGE_RESOURCE_NUM]; /**<  桥接器窗口资源 */
    list_head_t      resources;                         /**<  路由到此总线的地址空间链表 */
    struct resource  busn_res;                          /**<  路由到此总线的总线号范围 */

    struct pci_ops *ops;                                /**<  配置空间访问操作集 */
#ifdef CONFIG_PCI_MSI
    struct msi_controller *msi;                         /* MSI controller */
#endif
    void *sysdata;                                      /**<  系统特定扩展数据钩子 */

    unsigned char number;                               /**<  总线号 */
    unsigned char primary;                              /**<  主桥接器号 */
    unsigned char max_bus_speed;                        /**<  最大总线速度(enum pci_bus_speed) */
    unsigned char cur_bus_speed;                        /**<  当前总线速度(enum pci_bus_speed) */
#ifdef CONFIG_PCI_DOMAINS_GENERIC
    int domain_nr;
#endif

    char name[48];                /**<  总线名称 */

    unsigned short  bridge_ctl;   /**<  管理NO_ISA/FBB等行为 */
    pci_bus_flags_t bus_flags;    /**<  总线标志（由子总线继承） */
    vmm_device_t   *bridge;       /**<  桥接器设备指针 */
    vmm_device_t    dev;          /**<  总线设备结构体 */
    uint32_t        is_added : 1; /**<  是否已添加 */
};

#define to_pci_bus(n) container_of(n, struct pci_bus, dev)

/**
 * @brief 判断给定 PCI 总线是否为根总线（位于主桥之后）。
 * @param[in] pbus 待判断的 PCI 总线指针。
 * @return pbus 没有父总线时返回真，否则返回假。
 * @note 判据是 parent 为空而非 self 为空：部分代码误以为 self 为空即根总线，
 *       但 SR-IOV 虚拟总线同样 self 为空却不是根总线。
 */
static inline bool pci_is_root_bus(struct pci_bus *pbus)
{
    return !(pbus->parent);
}

/**
 * @brief 判断 PCI 设备是否为桥设备。
 * @param[in] dev PCI 设备指针。
 * @return 头部类型为桥或 CardBus 时返回真，否则返回假。
 * @note 纯内联比较 hdr_type 字段，不要求设备已经挂接下游总线。
 */
static inline bool pci_is_bridge(struct pci_dev *dev)
{
    return dev->hdr_type == PCI_HEADER_TYPE_BRIDGE || dev->hdr_type == PCI_HEADER_TYPE_CARDBUS;
}

/**
 * @brief 取 PCI 设备的上游桥接器设备。
 * @param[in] dev PCI 设备指针；为 VF 时先解析成物理功能再查找。
 * @return 设备挂在根总线上时返回 NULL，否则返回所在总线的 self 指针（即父总线上的桥设备）。
 */
static inline struct pci_dev *pci_upstream_bridge(struct pci_dev *dev)
{
    dev = pci_physical_func(dev);

    if (pci_is_root_bus(dev->bus)) {
        return NULL;
    }

    return dev->bus->self;
}

#ifdef CONFIG_PCI_MSI
/**
 * @brief 判断设备是否已启用 MSI 或 MSI-X 中断。
 * @param[in] pci_dev PCI 设备指针。
 * @return msi_enabled 或 msix_enabled 位域任一为真时返回真，否则返回假。
 */
static inline bool pci_dev_msi_enabled(struct pci_dev *pci_dev)
{
    return pci_dev->msi_enabled || pci_dev->msix_enabled;
}
#else
/**
 * @brief 判断设备是否已启用 MSI 或 MSI-X 中断（无 MSI 支持时的退化桩）。
 * @param[in] pci_dev PCI 设备指针，未使用。
 * @return 恒返回 false。
 * @note 未启用 CONFIG_PCI_MSI 时的编译兼容空桩，不做任何判断。属代码现状，本批仅登记不改。
 */
static inline bool pci_dev_msi_enabled(struct pci_dev *pci_dev)
{
    return false;
}
#endif

/* PCI BIOS规范错误码 */
#define PCIBIOS_SUCCESSFUL          0x00 /**<  操作成功 */
#define PCIBIOS_FUNC_NOT_SUPPORTED  0x81 /**<  功能不支持 */
#define PCIBIOS_BAD_VENDOR_ID       0x83 /**<  厂商ID无效 */
#define PCIBIOS_DEVICE_NOT_FOUND    0x86 /**<  设备未找到 */
#define PCIBIOS_BAD_REGISTER_NUMBER 0x87 /**<  寄存器号无效 */
#define PCIBIOS_SET_FAILED          0x88 /**<  设置失败 */
#define PCIBIOS_BUFFER_TOO_SMALL    0x89 /**<  缓冲区太小 */

/** @brief 将PCI BIOS错误码转换为通用errno */
/**
 * @brief 将 PCI BIOS 规范错误码转换为通用 errno 值。
 * @param[in] err PCIBIOS 错误码，或已经是 errno 语义的值。
 * @return 小于等于 PCIBIOS_SUCCESSFUL 时原样返回（视为已是 errno）；否则映射为：
 *         功能不支持返回 -ENOENT，厂商 ID 无效与设备未找到返回 -ENODEV，寄存器号无效返回
 *         -EFAULT，设置失败返回 -EIO，缓冲区太小返回 -ENOSPC，其余未知码返回 -ERANGE。
 */
static inline int pcibios_err_to_errno(int err)
{
    if (err <= PCIBIOS_SUCCESSFUL) {
        return err; /* Assume already errno */
    }

    switch (err) {
        case PCIBIOS_FUNC_NOT_SUPPORTED:
            return -ENOENT;

        case PCIBIOS_BAD_VENDOR_ID:
            return -ENODEV;

        case PCIBIOS_DEVICE_NOT_FOUND:
            return -ENODEV;

        case PCIBIOS_BAD_REGISTER_NUMBER:
            return -EFAULT;

        case PCIBIOS_SET_FAILED:
            return -EIO;

        case PCIBIOS_BUFFER_TOO_SMALL:
            return -ENOSPC;
        default:
            break;
    }

    return -ERANGE;
}

/* 底层架构相关操作例程 */

/**
 * @brief PCI配置空间访问操作集
 *
 * 提供配置空间的映射和读写接口，支持ECAM等机制。
 */
struct pci_ops {
    void __iomem *(*map_bus)(struct pci_bus *bus, unsigned int devfn, int where);         /**<  映射配置空间地址 */
    int (*add_bus)(struct pci_bus *bus);                                                  /**<  添加总线回调 */
    void (*remove_bus)(struct pci_bus *bus);                                              /**<  移除总线回调 */
    int (*read)(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t *val); /**<  读取配置空间 */
    int (*write)(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t val); /**<  写入配置空间 */
};

/** @brief 通用PCI配置空间读取（基于map_bus） */
int pci_generic_config_read(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t *val);
/** @brief 通用PCI配置空间写入（基于map_bus） */
int pci_generic_config_write(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t val);

/* ACPI需要在PCI总线扫描之前访问配置空间 */
/** @brief 原始PCI配置空间读取（无需pci_bus结构） */
int raw_pci_read(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *val);
/** @brief 原始PCI配置空间写入（无需pci_bus结构） */
int raw_pci_write(uint32_t domain, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t val);

/**
 * @brief PCI总线区域结构体（DMA地址范围）
 */
struct pci_bus_region {
    dma_addr_t start; /**<  起始地址 */
    dma_addr_t end;   /**<  结束地址 */
};

/**
 * @brief PCI动态ID列表
 */
struct pci_dynids {
    spinlock_t  lock; /**<  保护链表和索引的锁 */
    list_head_t list; /**<  运行时添加的ID链表 */
};

/*
 * PCI Error Recovery System (PCI-ERS).  If a PCI device driver provides
 * a set of callbacks in struct pci_error_handlers, that device driver
 * will be notified of PCI bus errors, and will be driven to recovery
 * when an error occurs.
 */

/** @brief PCI错误恢复结果类型 */
typedef uint32_t __bitwise pci_ers_result_t;

/**
 * @brief PCI错误恢复结果枚举
 */
enum pci_ers_result {
    /* no result/none/not supported in device driver */
    PCI_ERS_RESULT_NONE          = (__force pci_ers_result_t)1,

    /* Device driver can recover without slot reset */
    PCI_ERS_RESULT_CAN_RECOVER   = (__force pci_ers_result_t)2,

    /* Device driver wants slot to be reset. */
    PCI_ERS_RESULT_NEED_RESET    = (__force pci_ers_result_t)3,

    /* Device has completely failed, is unrecoverable */
    PCI_ERS_RESULT_DISCONNECT    = (__force pci_ers_result_t)4,

    /* Device driver is fully recovered and operational */
    PCI_ERS_RESULT_RECOVERED     = (__force pci_ers_result_t)5,

    /* No AER capabilities registered for the driver */
    PCI_ERS_RESULT_NO_AER_DRIVER = (__force pci_ers_result_t)6,
};

/**
 * @brief PCI总线错误事件回调操作集
 *
 * 当PCI设备驱动提供pci_error_handlers回调集时，
 * 会在PCI总线错误发生时被通知并驱动恢复。
 */
struct pci_error_handlers {
    /** @brief PCI总线错误检测回调 */
    pci_ers_result_t (*error_detected)(struct pci_dev *dev, enum pci_channel_state error);
    /** @brief MMIO已重新启用但DMA未启用时的回调 */
    pci_ers_result_t (*mmio_enabled)(struct pci_dev *dev);
    /** @brief PCIe链路复位回调 */
    pci_ers_result_t (*link_reset)(struct pci_dev *dev);
    /** @brief PCI插槽复位回调 */
    pci_ers_result_t (*slot_reset)(struct pci_dev *dev);
    /** @brief PCI功能复位准备/完成回调 */
    void (*reset_notify)(struct pci_dev *dev, bool prepare);
    /** @brief 设备驱动可恢复正常操作的回调 */
    void (*resume)(struct pci_dev *dev);
};

/**
 * @brief PCI驱动结构体
 *
 * 描述一个PCI驱动，包含设备匹配表、探测/移除/
 * 挂起/恢复回调和错误处理等。
 */
struct pci_driver {
    list_head_t                 node;                                  /**<  驱动链表节点 */
    const char                 *name;                                  /**<  驱动名称 */
    const struct pci_device_id *id_table;                              /**<  设备匹配表（必须非NULL） */
    int (*probe)(struct pci_dev *dev, const struct pci_device_id *id); /**<  新设备插入时的探测回调 */
    void (*remove)(struct pci_dev *dev);                               /**<  设备移除回调 */
    int (*suspend)(struct pci_dev *dev, pm_message_t state);           /**<  设备挂起回调 */
    int (*suspend_late)(struct pci_dev *dev, pm_message_t state);      /**<  延迟挂起回调 */
    int (*resume_early)(struct pci_dev *dev);                          /**<  早期恢复回调 */
    int (*resume)(struct pci_dev *dev);                                /**<  设备恢复回调 */
    void (*shutdown)(struct pci_dev *dev);                             /**<  设备关闭回调 */
#ifdef CONFIG_PCI_IOV
    int (*sriov_configure)(struct pci_dev *dev, int num_vfs);          /* PF pdev */
#endif
    const struct pci_error_handlers *err_handler;                      /**<  错误处理回调集 */
    vmm_driver_t                     driver;                           /**<  底层设备驱动 */
    struct pci_dynids                dynids;                           /**<  动态ID列表 */
};

#define to_pci_driver(drv)                         container_of(drv, struct pci_driver, driver)

/**
 * @brief 定义一张 PCI 设备匹配表的宏（已废弃）。
 * - _table：设备表名。
 * @note 展开为 const struct pci_device_id 数组声明；新代码不应使用，直接书写数组类型即可。
 */
#define DEFINE_PCI_DEVICE_TABLE(_table)            const struct pci_device_id _table[]

/**
 * @brief 描述某一具体 PCI 设备的匹配表初始化片段宏。
 * - vend：16 位厂商 ID。
 * - dev：16 位设备 ID。
 * @note 展开为结构体指定初始化片段（不带分号），供花括号内使用；subvendor 与 subdevice
 *       被填为 PCI_ANY_ID。
 */
#define PCI_DEVICE(vend, dev)                      .vendor = (vend), .devid = (dev), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID

/**
 * @brief 描述带子系统信息的具体 PCI 设备的匹配表初始化片段宏。
 * - vend：16 位厂商 ID。
 * - dev：16 位设备 ID。
 * - subvend：16 位子系统厂商 ID。
 * - subdev：16 位子系统设备 ID。
 * @note 展开为结构体指定初始化片段（不带分号），四个 ID 字段全部按实参填写。
 */
#define PCI_DEVICE_SUB(vend, dev, subvend, subdev) .vendor = (vend), .devid = (dev), .subvendor = (subvend), .subdevice = (subdev)

/**
 * @brief 按设备类代码匹配 PCI 设备的初始化片段宏。
 * - dev_class：类三元组（基类、子类、编程接口）。
 * - dev_class_mask：类代码匹配掩码。
 * @note 展开为结构体指定初始化片段（不带分号）；厂商、设备、子系统厂商、子系统设计字段
 *       均被填为 PCI_ANY_ID。
 */
#define PCI_DEVICE_CLASS(dev_class, dev_class_mask)                                                                                                  \
    .class = (dev_class), .class_mask = (dev_class_mask), .vendor = PCI_ANY_ID, .devid = PCI_ANY_ID, .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID

/**
 * @brief 以厂商名简写形式描述具体 PCI 设备的初始化片段宏。
 * - vend：厂商名（不带前缀，展开后拼接成 PCI_VENDOR_ID_ 前缀的宏名）。
 * - dev：16 位设备 ID。
 * @note 展开为结构体指定初始化片段（不带分号）；subvendor、subdevice 填 PCI_ANY_ID，
 *       末尾附加两个 0 用于类代码与驱动私有数据字段，后续字段须以逗号继续书写。
 */

#define PCI_VDEVICE(vend, dev) .vendor = PCI_VENDOR_ID_##vend, .devid = (dev), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID, 0, 0

/* these external functions are only available when PCI support is enabled */
#ifdef CONFIG_PCI

void pcie_bus_configure_settings(struct pci_bus *bus);

enum pcie_bus_config_types {
    PCIE_BUS_TUNE_OFF,
    PCIE_BUS_SAFE,
    PCIE_BUS_PERFORMANCE,
    PCIE_BUS_PEER2PEER,
};

extern enum pcie_bus_config_types pcie_bus_config;

extern struct bus_type pci_bus_type;

/* Do NOT directly access these two variables, unless you are arch-specific PCI
 * code, or PCI core code. */
extern list_head_t pci_root_buses; /* list of all known PCI buses */
/* Some device drivers need know if PCI is initiated */
int                no_pci_devices(void);

/* Weak but can be overriden by arch */
void pci_fixup_cardbus(struct pci_bus *);

/* Generic PCI functions used internally */

void            pcibios_resource_to_bus(struct pci_bus *bus, struct pci_bus_region *region, struct resource *res);
void            pcibios_bus_to_resource(struct pci_bus *bus, struct resource *res, struct pci_bus_region *region);
void            pcibios_scan_specific_bus(int busn);
struct pci_bus *pci_find_bus(int domain, int busnr);
void            pci_bus_add_devices(const struct pci_bus *bus);
struct pci_bus *pci_scan_bus_parented(vmm_device_t *parent, int bus, struct pci_ops *ops, void *sysdata);
struct pci_bus *pci_scan_bus(int bus, struct pci_ops *ops, void *sysdata);
struct pci_bus *pci_create_root_bus(vmm_device_t *parent, int bus, struct pci_ops *ops, void *sysdata, list_head_t *resources);
int             pci_bus_insert_busn_res(struct pci_bus *b, int bus, int busmax);
int             pci_bus_update_busn_res_end(struct pci_bus *b, int busmax);
void            pci_bus_release_busn_res(struct pci_bus *b);
struct pci_bus *pci_scan_root_bus(vmm_device_t *parent, int bus, struct pci_ops *ops, void *sysdata, list_head_t *resources);
struct pci_bus *pci_add_new_bus(struct pci_bus *parent, struct pci_dev *dev, int busnr);
void            pcie_update_link_speed(struct pci_bus *bus, uint16_t link_status);
#ifdef CONFIG_PCI_HOTPLUG
struct pci_slot *pci_create_slot(struct pci_bus *parent, int slot_nr, const char *name, struct hotplug_slot *hotplug);
#endif
void             pci_destroy_slot(struct pci_slot *slot);
int              pci_scan_slot(struct pci_bus *bus, int devfn);
struct pci_dev  *pci_scan_single_device(struct pci_bus *bus, int devfn);
void             pci_device_add(struct pci_dev *dev, struct pci_bus *bus);
uint32_t         pci_scan_child_bus(struct pci_bus *bus);
void             pci_bus_add_device(struct pci_dev *dev);
void             pci_read_bridge_bases(struct pci_bus *child);
struct resource *pci_find_parent_resource(const struct pci_dev *dev, struct resource *res);
uint8_t          pci_swizzle_interrupt_pin(const struct pci_dev *dev, uint8_t pin);
int              pci_get_interrupt_pin(struct pci_dev *dev, struct pci_dev **bridge);
uint8_t          pci_common_swizzle(struct pci_dev *dev, uint8_t *pinp);
struct pci_dev  *pci_dev_get(struct pci_dev *dev);
void             pci_dev_put(struct pci_dev *dev);
void             pci_remove_bus(struct pci_bus *b);
void             pci_stop_and_remove_bus_device(struct pci_dev *dev);
void             pci_stop_and_remove_bus_device_locked(struct pci_dev *dev);
void             pci_stop_root_bus(struct pci_bus *bus);
void             pci_remove_root_bus(struct pci_bus *bus);
void             pci_setup_cardbus(struct pci_bus *bus);
void             pci_sort_breadthfirst(void);
#define dev_is_pci(d) ((d)->bus == &pci_bus_type)
#define dev_is_pf(d)  ((dev_is_pci(d) ? to_pci_dev(d)->is_physical_func : false))
#define dev_num_vf(d) ((dev_is_pci(d) ? pci_num_vf(to_pci_dev(d)) : 0))

/* Generic PCI functions exported to card drivers */

enum pci_lost_interrupt_reason {
    PCI_LOST_IRQ_NO_INFORMATION = 0,
    PCI_LOST_IRQ_DISABLE_MSI,
    PCI_LOST_IRQ_DISABLE_MSIX,
    PCI_LOST_IRQ_DISABLE_ACPI,
};
enum pci_lost_interrupt_reason pci_lost_interrupt(struct pci_dev *dev);
int                            pci_find_capability(struct pci_dev *dev, int cap);
int                            pci_find_next_capability(struct pci_dev *dev, uint8_t pos, int cap);
int                            pci_find_ext_capability(struct pci_dev *dev, int cap);
int                            pci_find_next_ext_capability(struct pci_dev *dev, int pos, int cap);
int                            pci_find_ht_capability(struct pci_dev *dev, int ht_cap);
int                            pci_find_next_ht_capability(struct pci_dev *dev, int pos, int ht_cap);
struct pci_bus                *pci_find_next_bus(const struct pci_bus *from);

struct pci_dev *pci_get_device(uint32_t vendor, uint32_t device, struct pci_dev *from);
struct pci_dev *pci_get_subsys(uint32_t vendor, uint32_t device, uint32_t ss_vendor, uint32_t ss_device, struct pci_dev *from);
struct pci_dev *pci_get_slot(struct pci_bus *bus, uint32_t devfn);
struct pci_dev *pci_get_domain_bus_and_slot(int domain, uint32_t bus, uint32_t devfn);

/**
 * @brief 按总线号与设备功能号查找设备（假定域 0）。
 * @param[in] bus PCI 总线号。
 * @param[in] devfn 编码后的设备与功能号。
 * @return 匹配到的 pci_dev 指针，其引用计数已加一；未找到返回 NULL。
 * @note 转接 pci_get_domain_bus_and_slot，域号固定为 0；调用方用完后须以 pci_dev_put 释放。
 */
static inline struct pci_dev *pci_get_bus_and_slot(uint32_t bus, uint32_t devfn)
{
    return pci_get_domain_bus_and_slot(0, bus, devfn);
}
struct pci_dev *pci_get_class(uint32_t class, struct pci_dev *from);
int             pci_dev_present(const struct pci_device_id *ids);

int             pci_bus_read_config_byte(struct pci_bus *bus, uint32_t devfn, int where, uint8_t *val);
int             pci_bus_read_config_word(struct pci_bus *bus, uint32_t devfn, int where, uint16_t *val);
int             pci_bus_read_config_dword(struct pci_bus *bus, uint32_t devfn, int where, uint32_t *val);
int             pci_bus_write_config_byte(struct pci_bus *bus, uint32_t devfn, int where, uint8_t val);
int             pci_bus_write_config_word(struct pci_bus *bus, uint32_t devfn, int where, uint16_t val);
int             pci_bus_write_config_dword(struct pci_bus *bus, uint32_t devfn, int where, uint32_t val);
struct pci_ops *pci_bus_set_ops(struct pci_bus *bus, struct pci_ops *ops);

/**
 * @brief 读取设备配置空间中的一个字节。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[out] val 读取结果输出指针。
 * @return 直接转接 pci_bus_read_config_byte（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_read_config_byte(const struct pci_dev *dev, int where, uint8_t *val)
{
    return pci_bus_read_config_byte(dev->bus, dev->devfn, where, val);
}

/**
 * @brief 读取设备配置空间中的一个 16 位字。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[out] val 读取结果输出指针。
 * @return 直接转接 pci_bus_read_config_word（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_read_config_word(const struct pci_dev *dev, int where, uint16_t *val)
{
    return pci_bus_read_config_word(dev->bus, dev->devfn, where, val);
}

/**
 * @brief 读取设备配置空间中的一个 32 位双字。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[out] val 读取结果输出指针。
 * @return 直接转接 pci_bus_read_config_dword（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_read_config_dword(const struct pci_dev *dev, int where, uint32_t *val)
{
    return pci_bus_read_config_dword(dev->bus, dev->devfn, where, val);
}

/**
 * @brief 向设备配置空间写入一个字节。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[in] val 待写入的字节值。
 * @return 直接转接 pci_bus_write_config_byte（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_write_config_byte(const struct pci_dev *dev, int where, uint8_t val)
{
    return pci_bus_write_config_byte(dev->bus, dev->devfn, where, val);
}

/**
 * @brief 向设备配置空间写入一个 16 位字。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[in] val 待写入的字值。
 * @return 直接转接 pci_bus_write_config_word（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_write_config_word(const struct pci_dev *dev, int where, uint16_t val)
{
    return pci_bus_write_config_word(dev->bus, dev->devfn, where, val);
}

/**
 * @brief 向设备配置空间写入一个 32 位双字。
 * @param[in] dev PCI 设备指针。
 * @param[in] where 配置空间内偏移。
 * @param[in] val 待写入的双字值。
 * @return 直接转接 pci_bus_write_config_dword（以 dev 的 bus 与 devfn 为参数），返回 PCIBIOS 状态码。
 */
static inline int pci_write_config_dword(const struct pci_dev *dev, int where, uint32_t val)
{
    return pci_bus_write_config_dword(dev->bus, dev->devfn, where, val);
}

/** @brief PCIe能力寄存器读取（16位） */
int pcie_capability_read_word(struct pci_dev *dev, int pos, uint16_t *val);
/** @brief PCIe能力寄存器读取（32位） */
int pcie_capability_read_dword(struct pci_dev *dev, int pos, uint32_t *val);
/** @brief PCIe能力寄存器写入（16位） */
int pcie_capability_write_word(struct pci_dev *dev, int pos, uint16_t val);
/** @brief PCIe能力寄存器写入（32位） */
int pcie_capability_write_dword(struct pci_dev *dev, int pos, uint32_t val);
/** @brief PCIe能力寄存器清除并设置（16位） */
int pcie_capability_clear_and_set_word(struct pci_dev *dev, int pos, uint16_t clear, uint16_t set);
/** @brief PCIe能力寄存器清除并设置（32位） */
int pcie_capability_clear_and_set_dword(struct pci_dev *dev, int pos, uint32_t clear, uint32_t set);

/**
 * @brief 置位 PCIe 能力寄存器中的指定比特。
 * @param[in] dev PCI 设备指针。
 * @param[in] pos PCIe 能力内的寄存器偏移。
 * @param[in] set 需要置位的掩码。
 * @return 转接 pcie_capability_clear_and_set_word(dev, pos, 0, set) 的执行结果。
 */
static inline int pcie_capability_set_word(struct pci_dev *dev, int pos, uint16_t set)
{
    return pcie_capability_clear_and_set_word(dev, pos, 0, set);
}

/**
 * @brief 置位 PCIe 能力寄存器中的指定比特（32 位宽度）。
 * @param[in] dev PCI 设备指针。
 * @param[in] pos PCIe 能力内的寄存器偏移。
 * @param[in] set 需要置位的掩码。
 * @return 转接 pcie_capability_clear_and_set_dword(dev, pos, 0, set) 的执行结果。
 */
static inline int pcie_capability_set_dword(struct pci_dev *dev, int pos, uint32_t set)
{
    return pcie_capability_clear_and_set_dword(dev, pos, 0, set);
}

/**
 * @brief 清除 PCIe 能力寄存器中的指定比特。
 * @param[in] dev PCI 设备指针。
 * @param[in] pos PCIe 能力内的寄存器偏移。
 * @param[in] clear 需要清除的掩码。
 * @return 转接 pcie_capability_clear_and_set_word(dev, pos, clear, 0) 的执行结果。
 */
static inline int pcie_capability_clear_word(struct pci_dev *dev, int pos, uint16_t clear)
{
    return pcie_capability_clear_and_set_word(dev, pos, clear, 0);
}

/**
 * @brief 清除 PCIe 能力寄存器中的指定比特（32 位宽度）。
 * @param[in] dev PCI 设备指针。
 * @param[in] pos PCIe 能力内的寄存器偏移。
 * @param[in] clear 需要清除的掩码。
 * @return 转接 pcie_capability_clear_and_set_dword(dev, pos, clear, 0) 的执行结果。
 */
static inline int pcie_capability_clear_dword(struct pci_dev *dev, int pos, uint32_t clear)
{
    return pcie_capability_clear_and_set_dword(dev, pos, clear, 0);
}

/* user-space driven config access */
int pci_user_read_config_byte(struct pci_dev *dev, int where, uint8_t *val);
int pci_user_read_config_word(struct pci_dev *dev, int where, uint16_t *val);
int pci_user_read_config_dword(struct pci_dev *dev, int where, uint32_t *val);
int pci_user_write_config_byte(struct pci_dev *dev, int where, uint8_t val);
int pci_user_write_config_word(struct pci_dev *dev, int where, uint16_t val);
int pci_user_write_config_dword(struct pci_dev *dev, int where, uint32_t val);

int __must_check pci_enable_device(struct pci_dev *dev);
int __must_check pci_enable_device_io(struct pci_dev *dev);
int __must_check pci_enable_device_mem(struct pci_dev *dev);
int __must_check pci_reenable_device(struct pci_dev *);
int __must_check pcim_enable_device(struct pci_dev *pdev);
void             pcim_pin_device(struct pci_dev *pdev);

/**
 * @brief 判断 PCI 设备当前是否已使能。
 * @param[in] pdev PCI 设备指针。
 * @return enable_cnt 原子计数大于 0 时返回 1，否则返回 0。
 * @note enable_cnt 由 pci_enable_device 系列递增、pci_disable_device 递减。
 */
static inline int pci_is_enabled(struct pci_dev *pdev)
{
    return (atomic_read(&pdev->enable_cnt) > 0);
}

/**
 * @brief 判断 PCI 设备是否为受驱动管理生命周期的 managed 设备。
 * @param[in] pdev PCI 设备指针。
 * @return 返回 pdev 的 is_managed 位域值（0 或 1）。
 */
static inline int pci_is_managed(struct pci_dev *pdev)
{
    return pdev->is_managed;
}

void pci_disable_device(struct pci_dev *dev);

extern uint32_t pcibios_max_latency;
void            pci_set_master(struct pci_dev *dev);
void            pci_clear_master(struct pci_dev *dev);

int pci_set_pcie_reset_state(struct pci_dev *dev, enum pcie_reset_state state);
int pci_set_cacheline_size(struct pci_dev *dev);
#define HAVE_PCI_SET_MWI
int __must_check pci_set_mwi(struct pci_dev *dev);
int              pci_try_set_mwi(struct pci_dev *dev);
void             pci_clear_mwi(struct pci_dev *dev);
void             pci_intx(struct pci_dev *dev, int enable);
bool             pci_intx_mask_supported(struct pci_dev *dev);
bool             pci_check_and_mask_intx(struct pci_dev *dev);
bool             pci_check_and_unmask_intx(struct pci_dev *dev);
void             pci_msi_off(struct pci_dev *dev);
int              pci_set_dma_max_seg_size(struct pci_dev *dev, uint32_t size);
int              pci_set_dma_seg_boundary(struct pci_dev *dev, uint64_t mask);
int              pci_wait_for_pending(struct pci_dev *dev, int pos, uint16_t mask);
int              pci_wait_for_pending_transaction(struct pci_dev *dev);
int              pcix_get_max_mmrbc(struct pci_dev *dev);
int              pcix_get_mmrbc(struct pci_dev *dev);
int              pcix_set_mmrbc(struct pci_dev *dev, int mmrbc);
int              pcie_get_readrq(struct pci_dev *dev);
int              pcie_set_readrq(struct pci_dev *dev, int rq);
int              pcie_get_mps(struct pci_dev *dev);
int              pcie_set_mps(struct pci_dev *dev, int mps);
int              pcie_get_minimum_link(struct pci_dev *dev, enum pci_bus_speed *speed, enum pcie_link_width *width);
int              __pci_reset_function(struct pci_dev *dev);
int              __pci_reset_function_locked(struct pci_dev *dev);
int              pci_reset_function(struct pci_dev *dev);
int              pci_try_reset_function(struct pci_dev *dev);
int              pci_probe_reset_slot(struct pci_slot *slot);
int              pci_reset_slot(struct pci_slot *slot);
int              pci_try_reset_slot(struct pci_slot *slot);
int              pci_probe_reset_bus(struct pci_bus *bus);
int              pci_reset_bus(struct pci_bus *bus);
int              pci_try_reset_bus(struct pci_bus *bus);
void             pci_reset_secondary_bus(struct pci_dev *dev);
void             pcibios_reset_secondary_bus(struct pci_dev *dev);
void             pci_reset_bridge_secondary_bus(struct pci_dev *dev);
void             pci_update_resource(struct pci_dev *dev, int resno);
int __must_check pci_assign_resource(struct pci_dev *dev, int i);
int __must_check pci_reassign_resource(struct pci_dev *dev, int i, resource_size_t add_size, resource_size_t align);
int              pci_select_bars(struct pci_dev *dev, uint64_t flags);
bool             pci_device_is_present(struct pci_dev *pdev);

/* ROM control related routines */
int                        pci_enable_rom(struct pci_dev *pdev);
void                       pci_disable_rom(struct pci_dev *pdev);
void __iomem __must_check *pci_map_rom(struct pci_dev *pdev, size_t *size);
void                       pci_unmap_rom(struct pci_dev *pdev, void __iomem *rom);
size_t                     pci_get_rom_size(struct pci_dev *pdev, void __iomem *rom, size_t size);
void __iomem __must_check *pci_platform_rom(struct pci_dev *pdev, size_t *size);

/* Power management related routines */
#ifdef CONFIG_PCI_PM
int                         pci_save_state(struct pci_dev *dev);
void                        pci_restore_state(struct pci_dev *dev);
struct pci_saved_state     *pci_store_saved_state(struct pci_dev *dev);
int                         pci_load_saved_state(struct pci_dev *dev, struct pci_saved_state *state);
int                         pci_load_and_free_saved_state(struct pci_dev *dev, struct pci_saved_state **state);
struct pci_cap_saved_state *pci_find_saved_cap(struct pci_dev *dev, char cap);
struct pci_cap_saved_state *pci_find_saved_ext_cap(struct pci_dev *dev, uint16_t cap);
int                         pci_add_cap_save_buffer(struct pci_dev *dev, char cap, uint32_t size);
int                         pci_add_ext_cap_save_buffer(struct pci_dev *dev, uint16_t cap, uint32_t size);
int                         __pci_complete_power_transition(struct pci_dev *dev, pci_power_t state);
int                         pci_set_power_state(struct pci_dev *dev, pci_power_t state);
pci_power_t                 pci_choose_state(struct pci_dev *dev, pm_message_t state);
bool                        pci_pme_capable(struct pci_dev *dev, pci_power_t state);
void                        pci_pme_active(struct pci_dev *dev, bool enable);
int                         __pci_enable_wake(struct pci_dev *dev, pci_power_t state, bool runtime, bool enable);
int                         pci_wake_from_d3(struct pci_dev *dev, bool enable);
int                         pci_prepare_to_sleep(struct pci_dev *dev);
int                         pci_back_from_sleep(struct pci_dev *dev);
bool                        pci_dev_run_wake(struct pci_dev *dev);
bool                        pci_check_pme_status(struct pci_dev *dev);
void                        pci_pme_wakeup_bus(struct pci_bus *bus);

/**
 * @brief 标记设备的配置空间访问锁不允许热插拔事件干扰。
 * @param[in,out] dev PCI 设备指针，其 ignore_hotplug 位域被置 1。
 * @note 启用 CONFIG_PCI_PM 分支仍会真实置位该位域，并非空桩。
 */
static inline void pci_ignore_hotplug(struct pci_dev *dev)
{
    dev->ignore_hotplug = 1;
}

/**
 * @brief 使能或关闭设备在指定电源状态下的唤醒能力（便捷封装）。
 * @param[in] dev PCI 设备指针。
 * @param[in] state 目标电源状态。
 * @param[in] enable 非零表示使能唤醒，零表示关闭。
 * @return 转接 __pci_enable_wake（runtime 参数固定为 false）的执行结果。
 */
static inline int pci_enable_wake(struct pci_dev *dev, pci_power_t state, bool enable)
{
    return __pci_enable_wake(dev, state, false, enable);
}
#else
/**
 * @brief 保存设备配置空间状态（无电源管理支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 0。
 * @note 未启用 CONFIG_PCI_PM 时为空桩，不保存任何寄存器。属代码现状，本批仅登记不改。
 */
static inline int pci_save_state(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 恢复设备配置空间状态（无电源管理支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 未启用 CONFIG_PCI_PM 时为空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_restore_state(struct pci_dev *dev) {}

/*static int pci_set_power_state(struct pci_dev *dev, pci_power_t state)
  { return 0; }*/
/**
 * @brief 置位忽略热插拔标记（无电源管理支持分支）。
 * @param[in,out] dev PCI 设备指针，其 ignore_hotplug 位域被置 1。
 * @note 此分支同样真实写入位域，并非空桩。
 */
static inline void pci_ignore_hotplug(struct pci_dev *dev)
{
    dev->ignore_hotplug = 1;
}

/**
 * @brief 使能或关闭指定电源状态下的唤醒（无电源管理支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] state 目标电源状态，未使用。
 * @param[in] enable 是否使能唤醒，未使用。
 * @return 恒返回 0。
 * @note 未启用 CONFIG_PCI_PM 时空桩，唤醒使能请求被静默丢弃。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_wake(struct pci_dev *dev, pci_power_t state, bool enable)
{
    return 0;
}
#endif

/* PCI Virtual Channel */
int  pci_save_vc_state(struct pci_dev *dev);
void pci_restore_vc_state(struct pci_dev *dev);
void pci_allocate_vc_save_buffers(struct pci_dev *dev);

/* For use by arch with custom probe code */
void set_pcie_port_type(struct pci_dev *pdev);
void set_pcie_hotplug_bridge(struct pci_dev *pdev);

/* Functions for PCI Hotplug drivers to use */
int      pci_bus_find_capability(struct pci_bus *bus, uint32_t devfn, int cap);
uint32_t pci_rescan_bus_bridge_resize(struct pci_dev *bridge);
uint32_t pci_rescan_bus(struct pci_bus *bus);
void     pci_lock_rescan_remove(void);
void     pci_unlock_rescan_remove(void);

/* Vital product data routines */
ssize_t pci_read_vpd(struct pci_dev *dev, loff_t pos, size_t count, void *buf);
ssize_t pci_write_vpd(struct pci_dev *dev, loff_t pos, size_t count, const void *buf);

/* Helper functions for low-level code (drivers/pci/setup-[bus,res].c) */
resource_size_t pcibios_retrieve_fw_addr(struct pci_dev *dev, int idx);
void            pci_bus_assign_resources(const struct pci_bus *bus);
void            pci_bus_size_bridges(struct pci_bus *bus);
int             pci_claim_resource(struct pci_dev *, int);
void            pci_assign_unassigned_resources(void);
void            pci_assign_unassigned_bridge_resources(struct pci_dev *bridge);
void            pci_assign_unassigned_bus_resources(struct pci_bus *bus);
void            pci_assign_unassigned_root_bus_resources(struct pci_bus *bus);
void            pdev_enable_device(struct pci_dev *);
int             pci_enable_resources(struct pci_dev *, int mask);
void            pci_fixup_irqs(uint8_t (*)(struct pci_dev *, uint8_t *), int (*)(const struct pci_dev *, uint8_t, uint8_t));
#define HAVE_PCI_REQ_REGIONS 2
int __must_check pci_request_regions(struct pci_dev *, const char *);
int __must_check pci_request_regions_exclusive(struct pci_dev *, const char *);
void             pci_release_regions(struct pci_dev *);
int __must_check pci_request_region(struct pci_dev *, int, const char *);
int __must_check pci_request_region_exclusive(struct pci_dev *, int, const char *);
void             pci_release_region(struct pci_dev *, int);
int              pci_request_selected_regions(struct pci_dev *, int, const char *);
int              pci_request_selected_regions_exclusive(struct pci_dev *, int, const char *);
void             pci_release_selected_regions(struct pci_dev *, int);

/* drivers/pci/bus.c */
struct pci_bus  *pci_bus_get(struct pci_bus *bus);
void             pci_bus_put(struct pci_bus *bus);
void             pci_add_resource(list_head_t *resources, struct resource *res);
void             pci_add_resource_offset(list_head_t *resources, struct resource *res, resource_size_t offset);
void             pci_free_resource_list(list_head_t *resources);
void             pci_bus_add_resource(struct pci_bus *bus, struct resource *res, uint32_t flags);
struct resource *pci_bus_resource_n(const struct pci_bus *bus, int n);
void             pci_bus_remove_resources(struct pci_bus *bus);

#define pci_bus_for_each_resource(bus, res, i) for (i = 0; (res = pci_bus_resource_n(bus, i)) || i < PCI_BRIDGE_RESOURCE_NUM; i++)

int __must_check pci_bus_alloc_resource(
    struct pci_bus *bus, struct resource *res, resource_size_t size, resource_size_t align, resource_size_t min, uint64_t type_mask,
    resource_size_t (*alignf)(void *, const struct resource *, resource_size_t, resource_size_t), void *alignf_data);

int pci_remap_iospace(const struct resource *res, phys_addr_t phys_addr);

/**
 * @brief 获取设备某个 BAR 对应资源在总线地址空间的起始地址。
 * @param[in] pdev PCI 设备指针。
 * @param[in] bar 资源下标（BAR 序号）。
 * @return 换算后总线地址区间 region.start 的值。
 * @note 内部调用 pcibios_resource_to_bus 将 CPU 侧资源区间换算为 PCI 总线侧区间。
 */
static inline dma_addr_t pci_bus_address(struct pci_dev *pdev, int bar)
{
    struct pci_bus_region region;

    pcibios_resource_to_bus(pdev->bus, &region, &pdev->resource[bar]);
    return region.start;
}

/* Proper probing supporting hot-pluggable devices */
int __must_check __pci_register_driver(struct pci_driver *);

/*
 * pci_register_driver must be a macro so that KBUILD_MODNAME can be expanded
 */
#define pci_register_driver(driver) __pci_register_driver(driver)

void pci_unregister_driver(struct pci_driver *dev);

struct pci_driver *pci_dev_driver(const struct pci_dev *dev);
int                pci_add_dynid(
                   struct pci_driver *drv, uint32_t vendor, uint32_t device, uint32_t subvendor, uint32_t subdevice, uint32_t class, uint32_t class_mask,
                   uint64_t driver_data);
const struct pci_device_id *pci_match_id(const struct pci_device_id *ids, struct pci_dev *dev);
int                         pci_scan_bridge(struct pci_bus *bus, struct pci_dev *dev, int max, int pass);

void            pci_walk_bus(struct pci_bus *top, int (*cb)(struct pci_dev *, void *), void *userdata);
int             pci_cfg_space_size(struct pci_dev *dev);
unsigned char   pci_bus_max_busnr(struct pci_bus *bus);
void            pci_setup_bridge(struct pci_bus *bus);
resource_size_t pcibios_window_alignment(struct pci_bus *bus, uint64_t type);

#define PCI_VGA_STATE_CHANGE_BRIDGE  (1 << 0)
#define PCI_VGA_STATE_CHANGE_DECODES (1 << 1)

int pci_set_vga_state(struct pci_dev *pdev, bool decode, uint32_t command_bits, uint32_t flags);

#ifdef CONFIG_PCI_DMAPOOL
/* kmem_cache style wrapper around pci_alloc_consistent() */

#include <linux/dmapool.h>
#include <linux/pci-dma.h>

#define pci_pool                                             dma_pool
#define pci_pool_create(name, pdev, size, align, allocation) dma_pool_create(name, &pdev->dev, size, align, allocation)
#define pci_pool_destroy(pool)                               dma_pool_destroy(pool)
#define pci_pool_alloc(pool, flags, handle)                  dma_pool_alloc(pool, flags, handle)
#define pci_pool_free(pool, vaddr, addr)                     dma_pool_free(pool, vaddr, addr)
#endif

/**
 * @brief PCI DMA突发策略枚举
 */
enum pci_dma_burst_strategy {
    PCI_DMA_BURST_INFINITY, /**<  尽可能大的突发，strategy_parameter不适用 */
    PCI_DMA_BURST_BOUNDARY, /**<  在每个strategy_parameter字节边界断开 */
    PCI_DMA_BURST_MULTIPLE, /**<  在strategy_parameter的倍数字节边界断开 */
};

/**
 * @brief MSI-X表项结构体
 */
struct msix_entry {
    uint32_t vector; /**<  内核写入的中断向量 */
    uint16_t entry;  /**<  驱动指定的表项索引 */
};

#ifdef CONFIG_PCI_MSI
int  pci_msi_vec_count(struct pci_dev *dev);
void pci_msi_shutdown(struct pci_dev *dev);
void pci_disable_msi(struct pci_dev *dev);
int  pci_msix_vec_count(struct pci_dev *dev);
int  pci_enable_msix(struct pci_dev *dev, struct msix_entry *entries, int nvec);
void pci_msix_shutdown(struct pci_dev *dev);
void pci_disable_msix(struct pci_dev *dev);
void pci_restore_msi_state(struct pci_dev *dev);
int  pci_msi_enabled(void);
int  pci_enable_msi_range(struct pci_dev *dev, int minvec, int maxvec);

/**
 * @brief 精确申请 nvec 个 MSI 向量。
 * @param[in,out] dev PCI 设备指针，成功时中断配置被更新。
 * @param[in] nvec 期望的向量个数。
 * @return 成功返回 0；失败返回 pci_enable_msi_range 给出的负 errno。
 * @note 转接 pci_enable_msi_range（上下界同为 nvec），并把正数分配结果归一为 0。
 */
static inline int pci_enable_msi_exact(struct pci_dev *dev, int nvec)
{
    int rc = pci_enable_msi_range(dev, nvec, nvec);

    if (rc < 0) {
        return rc;
    }

    return 0;
}

int pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec);

/**
 * @brief 精确申请 nvec 个 MSI-X 向量并回填表项数组。
 * @param[in,out] dev PCI 设备指针。
 * @param[in,out] entries 表项数组，成功时被内核回填 vector 字段。
 * @param[in] nvec 期望的向量个数。
 * @return 成功返回 0；失败返回 pci_enable_msix_range 给出的负 errno。
 * @note 转接 pci_enable_msix_range（上下界同为 nvec），并把正数分配结果归一为 0。
 */
static inline int pci_enable_msix_exact(struct pci_dev *dev, struct msix_entry *entries, int nvec)
{
    int rc = pci_enable_msix_range(dev, entries, nvec, nvec);

    if (rc < 0) {
        return rc;
    }

    return 0;
}
#else
/**
 * @brief 查询设备 MSI 能力支持的向量个数（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_msi_vec_count(struct pci_dev *dev)
{
    return -ENOSYS;
}

static inline void pci_msi_shutdown(struct pci_dev *dev) {}

static inline void pci_disable_msi(struct pci_dev *dev) {}

/**
 * @brief 查询设备 MSI-X 表的表项个数（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_msix_vec_count(struct pci_dev *dev)
{
    return -ENOSYS;
}

/**
 * @brief 申请一组 MSI-X 向量（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] entries 表项数组，未使用。
 * @param[in] nvec 向量个数，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_msix(struct pci_dev *dev, struct msix_entry *entries, int nvec)
{
    return -ENOSYS;
}

static inline void pci_msix_shutdown(struct pci_dev *dev) {}

static inline void pci_disable_msix(struct pci_dev *dev) {}

static inline void pci_restore_msi_state(struct pci_dev *dev) {}

/**
 * @brief 查询系统是否允许使用 MSI（无 MSI 支持时的退化桩）。
 * @return 恒返回 0，表示 MSI 未启用。
 * @note 未启用 CONFIG_PCI_MSI 时空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_msi_enabled(void)
{
    return 0;
}

/**
 * @brief 在给定区间内为设备分配 MSI 向量（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] minvec 向量个数下界，未使用。
 * @param[in] maxvec 向量个数上界，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_msi_range(struct pci_dev *dev, int minvec, int maxvec)
{
    return -ENOSYS;
}

/**
 * @brief 精确申请 nvec 个 MSI 向量（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] nvec 向量个数，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_msi_exact(struct pci_dev *dev, int nvec)
{
    return -ENOSYS;
}

/**
 * @brief 在给定区间内为设备分配 MSI-X 向量（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] entries 表项数组，未使用。
 * @param[in] minvec 向量个数下界，未使用。
 * @param[in] maxvec 向量个数上界，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec)
{
    return -ENOSYS;
}

/**
 * @brief 精确申请 nvec 个 MSI-X 向量（无 MSI 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] entries 表项数组，未使用。
 * @param[in] nvec 向量个数，未使用。
 * @return 恒返回 -ENOSYS。
 * @note 未启用 CONFIG_PCI_MSI 时空桩，功能不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_msix_exact(struct pci_dev *dev, struct msix_entry *entries, int nvec)
{
    return -ENOSYS;
}
#endif

#ifdef CONFIG_PCIEPORTBUS
extern bool pcie_ports_disabled;
extern bool pcie_ports_auto;
#else
#define pcie_ports_disabled true
#define pcie_ports_auto     false
#endif

#ifdef CONFIG_PCIEASPM
bool pcie_aspm_support_enabled(void);
#else
/**
 * @brief 查询内核是否启用 PCIe ASPM 支持（无 ASPM 时的退化桩）。
 * @return 恒返回 false。
 * @note 未启用 CONFIG_PCIEASPM 时空桩。属代码现状，本批仅登记不改。
 */
static inline bool pcie_aspm_support_enabled(void)
{
    return false;
}
#endif

#ifdef CONFIG_PCIEAER
void pci_no_aer(void);
bool pci_aer_available(void);
#else
static inline void pci_no_aer(void) {}

/**
 * @brief 查询 PCIe AER 错误报告是否可用（无 AER 时的退化桩）。
 * @return 恒返回 false。
 * @note 未启用 CONFIG_PCIEAER 时空桩。属代码现状，本批仅登记不改。
 */
static inline bool pci_aer_available(void)
{
    return false;
}
#endif

#ifdef CONFIG_PCIE_ECRC
void pcie_set_ecrc_checking(struct pci_dev *dev);
void pcie_ecrc_get_policy(char *str);
#else
static inline void pcie_set_ecrc_checking(struct pci_dev *dev) {}

static inline void pcie_ecrc_get_policy(char *str) {}
#endif

#define pci_enable_msi(pdev) pci_enable_msi_exact(pdev, 1)

#ifdef CONFIG_HT_IRQ
/* The functions a driver should call */
int  ht_create_irq(struct pci_dev *dev, int idx);
void ht_destroy_irq(uint32_t irq);
#endif /* CONFIG_HT_IRQ */

void pci_cfg_access_lock(struct pci_dev *dev);
bool pci_cfg_access_trylock(struct pci_dev *dev);
void pci_cfg_access_unlock(struct pci_dev *dev);

/*
 * PCI domain support.  Sometimes called PCI segment (eg by ACPI),
 * a PCI domain is defined to be a set of PCI buses which share
 * configuration space.
 */
#ifdef CONFIG_PCI_DOMAINS
extern int pci_domains_supported;
int        pci_get_new_domain_nr(void);
#else
enum {
    pci_domains_supported = 0
};

/**
 * @brief 获取总线所属 PCI 域号（无 PCI 域支持时的退化桩）。
 * @param[in] bus PCI 总线指针，未使用。
 * @return 恒返回 0，即单域系统。
 * @note 未启用 CONFIG_PCI_DOMAINS 时空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_domain_nr(struct pci_bus *bus)
{
    return 0;
}

/**
 * @brief 判断总线是否需要 /proc 下按域展示（无 PCI 域支持时的退化桩）。
 * @param[in] bus PCI 总线指针，未使用。
 * @return 恒返回 0，表示单域、无需域前缀。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_proc_domain(struct pci_bus *bus)
{
    return 0;
}

/**
 * @brief 分配新的 PCI 域号（无 PCI 域支持时的退化桩）。
 * @return 恒返回 -ENOSYS。
 * @note 空桩，动态域分配不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_get_new_domain_nr(void)
{
    return -ENOSYS;
}
#endif /* CONFIG_PCI_DOMAINS */

/*
 * Generic implementation for PCI domain support. If your
 * architecture does not need custom management of PCI
 * domains then this implementation will be used
 */
#ifdef CONFIG_PCI_DOMAINS_GENERIC
/**
 * @brief 获取总线所属 PCI 域号（泛型域支持分支）。
 * @param[in] bus PCI 总线指针。
 * @return 返回 bus 的 domain_nr 字段，由 pci_bus_assign_domain_nr 预先分配。
 */
static inline int pci_domain_nr(struct pci_bus *bus)
{
    return bus->domain_nr;
}

void pci_bus_assign_domain_nr(struct pci_bus *bus, struct device *parent);
#else
static inline void pci_bus_assign_domain_nr(struct pci_bus *bus, struct device *parent) {}
#endif

/* some architectures require additional setup to direct VGA traffic */
typedef int (*arch_set_vga_state_t)(struct pci_dev *pdev, bool decode, uint32_t command_bits, uint32_t flags);
void pci_register_set_vga_state(arch_set_vga_state_t func);

#else /* CONFIG_PCI is not enabled */

/*
 *  If the system does not have PCI, clearly these return errors.  Define
 *  these as simple inline functions to avoid hair in drivers.
 */

#define _PCI_NOP(o, s, t)                                                                                                                            \
    static inline int pci_##o##_config_##s(struct pci_dev *dev, int where, t val)                                                                    \
    {                                                                                                                                                \
        return PCIBIOS_FUNC_NOT_SUPPORTED;                                                                                                           \
    }

#define _PCI_NOP_ALL(o, x)                                                                                                                           \
    _PCI_NOP(o, byte, uint8_t x)                                                                                                                     \
    _PCI_NOP(o, word, uint16_t x)                                                                                                                    \
    _PCI_NOP(o, dword, uint32_t x)
_PCI_NOP_ALL(read, *)
_PCI_NOP_ALL(write, )

/**
 * @brief 按厂商与设备 ID 遍历查找 PCI 设备（未启用 PCI 时的退化桩）。
 * @param[in] vendor 厂商 ID，未使用。
 * @param[in] device 设备 ID，未使用。
 * @param[in] from 上次命中的设备指针，未使用。
 * @return 恒返回 NULL。
 * @note 未启用 CONFIG_PCI 时空桩，查找永不命中。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_get_device(uint32_t vendor, uint32_t device, struct pci_dev *from)
{
    return NULL;
}

/**
 * @brief 按厂商、设备及子系统 ID 遍历查找（未启用 PCI 时的退化桩）。
 * @param[in] vendor 厂商 ID，未使用。
 * @param[in] device 设备 ID，未使用。
 * @param[in] ss_vendor 子系统厂商 ID，未使用。
 * @param[in] ss_device 子系统设备 ID，未使用。
 * @param[in] from 上次命中的设备指针，未使用。
 * @return 恒返回 NULL。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_get_subsys(uint32_t vendor, uint32_t device, uint32_t ss_vendor, uint32_t ss_device, struct pci_dev *from)
{
    return NULL;
}

/**
 * @brief 按类代码遍历查找 PCI 设备（未启用 PCI 时的退化桩）。
 * @param[in] class 类代码，未使用。
 * @param[in] from 上次命中的设备指针，未使用。
 * @return 恒返回 NULL。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_get_class(uint32_t class, struct pci_dev *from)
{
    return NULL;
}

#define pci_dev_present(ids) (0)
#define no_pci_devices()     (1)
#define pci_dev_put(dev)                                                                                                                             \
    do {                                                                                                                                             \
    } while (0)

/**
 * @brief 使能设备总线主控能力（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_set_master(struct pci_dev *dev) {}

/**
 * @brief 使能 PCI 设备（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩，调用总失败。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_device(struct pci_dev *dev)
{
    return -EIO;
}

/**
 * @brief 关闭 PCI 设备（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_disable_device(struct pci_dev *dev) {}

/**
 * @brief 设置设备流式 DMA 地址掩码（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] mask 地址位掩码，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_set_dma_mask(struct pci_dev *dev, uint64_t mask)
{
    return -EIO;
}

/**
 * @brief 设置设备一致性 DMA 地址掩码（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] mask 地址位掩码，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_set_consistent_dma_mask(struct pci_dev *dev, uint64_t mask)
{
    return -EIO;
}

/**
 * @brief 设置设备 scatter-gather 最大段长（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] size 段长字节数，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_set_dma_max_seg_size(struct pci_dev *dev, uint32_t size)
{
    return -EIO;
}

/**
 * @brief 设置设备 DMA 段边界掩码（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] mask 段边界掩码，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_set_dma_seg_boundary(struct pci_dev *dev, uint64_t mask)
{
    return -EIO;
}

/**
 * @brief 为设备资源项分配地址空间（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] i 资源下标，未使用。
 * @return 恒返回 -EBUSY。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_assign_resource(struct pci_dev *dev, int i)
{
    return -EBUSY;
}

/**
 * @brief 注册 PCI 驱动（未启用 PCI 时的退化桩）。
 * @param[in] drv PCI 驱动结构体指针，未使用。
 * @param[in] owner 所属模块指针，未使用。
 * @return 恒返回 0，伪注册成功。
 * @note 空桩，驱动不会真正挂到任何设备上。属代码现状，本批仅登记不改。
 */
static inline int __pci_register_driver(struct pci_driver *drv, struct module *owner)
{
    return 0;
}

/**
 * @brief 注册 PCI 驱动（未启用 PCI 时的退化桩）。
 * @param[in] drv PCI 驱动结构体指针，未使用。
 * @return 恒返回 0，伪注册成功。
 * @note 与 CONFIG_PCI 分支下的同名宏不同，此处是内联函数。空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_register_driver(struct pci_driver *drv)
{
    return 0;
}

/**
 * @brief 注销 PCI 驱动（未启用 PCI 时的退化桩）。
 * @param[in] drv PCI 驱动结构体指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_unregister_driver(struct pci_driver *drv) {}

/**
 * @brief 查找设备配置空间中的能力偏移（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] cap 能力编号，未使用。
 * @return 恒返回 0，表示未找到。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_find_capability(struct pci_dev *dev, int cap)
{
    return 0;
}

/**
 * @brief 沿能力链表查找下一个能力偏移（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] post 能力链表起始偏移，未使用。
 * @param[in] cap 能力编号，未使用。
 * @return 恒返回 0，表示未找到。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_find_next_capability(struct pci_dev *dev, uint8_t post, int cap)
{
    return 0;
}

/**
 * @brief 查找扩展配置空间能力偏移（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] cap 扩展能力编号，未使用。
 * @return 恒返回 0，表示未找到。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_find_ext_capability(struct pci_dev *dev, int cap)
{
    return 0;
}

/* Power management related routines */
/**
 * @brief 保存设备配置空间状态（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 0。
 * @note 空桩，不做任何保存。属代码现状，本批仅登记不改。
 */
static inline int pci_save_state(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 恢复设备配置空间状态（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_restore_state(struct pci_dev *dev) {}

/**
 * @brief 切换设备电源状态（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] state 目标电源状态，未使用。
 * @return 恒返回 0，伪成功。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_set_power_state(struct pci_dev *dev, pci_power_t state)
{
    return 0;
}

/**
 * @brief 允许或禁止设备从 D3 唤醒（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] enable 是否使能，未使用。
 * @return 恒返回 0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_wake_from_d3(struct pci_dev *dev, bool enable)
{
    return 0;
}

/**
 * @brief 依据挂起消息选择设备目标电源状态（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] state 挂起消息，未使用。
 * @return 恒返回 PCI_D0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline pci_power_t pci_choose_state(struct pci_dev *dev, pm_message_t state)
{
    return PCI_D0;
}

/**
 * @brief 使能指定电源状态下的唤醒（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] state 目标电源状态，未使用。
 * @param[in] enable 是否使能，未使用。
 * @return 恒返回 0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_wake(struct pci_dev *dev, pci_power_t state, int enable)
{
    return 0;
}

/**
 * @brief 占用设备全部标准 BAR 资源区间（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] res_name 资源名称，未使用。
 * @return 恒返回 -EIO。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_request_regions(struct pci_dev *dev, const char *res_name)
{
    return -EIO;
}

/**
 * @brief 释放设备全部标准 BAR 资源区间（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_release_regions(struct pci_dev *dev) {}

#define pci_dma_burst_advice(pdev, strat, strategy_parameter)                                                                                        \
    do {                                                                                                                                             \
    } while (0)

/**
 * @brief 阻塞设备配置空间访问（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_block_cfg_access(struct pci_dev *dev) {}

/**
 * @brief 原子上下文中的配置访问阻塞尝试（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 0，伪成功。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_block_cfg_access_in_atomic(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 解除设备配置空间访问阻塞（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_unblock_cfg_access(struct pci_dev *dev) {}

/**
 * @brief 遍历查找下一条 PCI 总线（未启用 PCI 时的退化桩）。
 * @param[in] from 上次命中的总线指针，未使用。
 * @return 恒返回 NULL。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline struct pci_bus *pci_find_next_bus(const struct pci_bus *from)
{
    return NULL;
}

/**
 * @brief 按总线与设备功能号精确查找设备（未启用 PCI 时的退化桩）。
 * @param[in] bus 目标 PCI 总线，未使用。
 * @param[in] devfn 设备功能号，未使用。
 * @return 恒返回 NULL。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_get_slot(struct pci_bus *bus, uint32_t devfn)
{
    return NULL;
}

/**
 * @brief 按总线与设备功能号查找设备（未启用 PCI 时的退化桩，假定域 0）。
 * @param[in] bus PCI 总线号，未使用。
 * @param[in] devfn 设备功能号，未使用。
 * @return 恒返回 NULL。
 * @note 空桩，与 CONFIG_PCI 分支下转接域查找的版本同名。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_get_bus_and_slot(uint32_t bus, uint32_t devfn)
{
    return NULL;
}

/**
 * @brief 获取总线 PCI 域号（未启用 PCI 时的退化桩）。
 * @param[in] bus PCI 总线指针，未使用。
 * @return 恒返回 0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_domain_nr(struct pci_bus *bus)
{
    return 0;
}

/**
 * @brief 增加设备引用计数（未启用 PCI 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 NULL，引用获取失败。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline struct pci_dev *pci_dev_get(struct pci_dev *dev)
{
    return NULL;
}

/**
 * @brief 分配新的 PCI 域号（未启用 PCI 时的退化桩）。
 * @return 恒返回 -ENOSYS。
 * @note 空桩，动态域分配不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_get_new_domain_nr(void)
{
    return -ENOSYS;
}

#define dev_is_pci(d) (false)
#define dev_is_pf(d)  (false)
#define dev_num_vf(d) (0)
#endif /* CONFIG_PCI */

/* Include architecture-dependent settings and functions */
#include <asm/pci.h>

/* 访问常用PCI BAR信息的辅助宏 */
/** @brief 获取PCI资源的起始地址 */
#define pci_resource_start(dev, bar) ((dev)->resource[(bar)].start)
/** @brief 获取PCI资源的结束地址 */
#define pci_resource_end(dev, bar)   ((dev)->resource[(bar)].end)
/** @brief 获取PCI资源的标志 */
#define pci_resource_flags(dev, bar) ((dev)->resource[(bar)].flags)
/** @brief 获取PCI资源的长度 */
#define pci_resource_len(dev, bar)                                                                                                                   \
    ((pci_resource_start((dev), (bar)) == 0 && pci_resource_end((dev), (bar)) == pci_resource_start((dev), (bar)))                                   \
         ? 0                                                                                                                                         \
         :                                                                                                                                           \
                                                                                                                                                     \
         (pci_resource_end((dev), (bar)) - pci_resource_start((dev), (bar)) + 1))

/* Similar to the helpers above, these manipulate per-pci_dev
 * driver-specific data.  They are really just a wrapper around
 * the generic device structure functions of these calls.
 */
/** @brief 获取PCI设备的驱动私有数据
 *  @param pdev PCI设备指针
 *  @return 私有数据指针
 */
static inline void *pci_get_drvdata(struct pci_dev *pdev)
{
    return dev_get_drvdata(&pdev->dev);
}

/** @brief 设置PCI设备的驱动私有数据
 *  @param pdev PCI设备指针
 *  @param data 私有数据指针
 */
static inline void pci_set_drvdata(struct pci_dev *pdev, void *data)
{
    dev_set_drvdata(&pdev->dev, data);
}

/* If you want to know what to call your pci_dev, ask this function.
 * Again, it's a wrapper around the generic device.
 */
/** @brief 获取PCI设备名称
 *  @param pdev PCI设备指针
 *  @return 设备名称字符串
 */
static inline const char *pci_name(const struct pci_dev *pdev)
{
    return dev_name(&pdev->dev);
}

/* Some archs don't want to expose struct resource to userland as-is
 * in sysfs and /proc
 */
#ifndef HAVE_ARCH_PCI_RESOURCE_TO_USER
/**
 * @brief 将 PCI 设备的 BAR 资源区间以用户态可见形式导出（通用实现）。
 * @param[in] dev PCI 设备指针，通用实现下未使用。
 * @param[in] bar BAR 序号，通用实现下未使用。
 * @param[in] rsrc 指向内核 resource 结构体的常量指针，提供 start 与 end 原始值。
 * @param[out] start 输出参数，写入 rsrc 的 start 拷贝。
 * @param[out] end 输出参数，写入 rsrc 的 end 拷贝。
 * @note 若架构定义了 HAVE_ARCH_PCI_RESOURCE_TO_USER，本内联被架构自有实现替换；
 *       此处仅做原样搬运，不做总线地址到 CPU 地址的换算。
 */
static inline void pci_resource_to_user(const struct pci_dev *dev, int bar, const struct resource *rsrc, resource_size_t *start, resource_size_t *end)
{
    *start = rsrc->start;
    *end   = rsrc->end;
}
#endif /* HAVE_ARCH_PCI_RESOURCE_TO_USER */

/*
 *  The world is not perfect and supplies us with broken PCI devices.
 *  For at least a part of these bugs we need a work-around, so both
 *  generic (drivers/pci/quirks.c) and per-architecture code can define
 *  fixup hooks to be called for particular buggy devices.
 */

/**
 * @brief PCI设备修复结构体
 *
 * 用于注册针对特定厂商/设备/类的修复钩子函数，
 * 在设备探测的不同阶段被调用。
 */
struct pci_fixup {
    uint16_t vendor;                   /**<  厂商ID（可用PCI_ANY_ID） */
    uint16_t device;                   /**<  设备ID（可用PCI_ANY_ID） */
    uint32_t class;                    /**<  类代码（可用PCI_ANY_ID） */
    uint32_t class_shift;              /**<  类代码移位数（应为0、8、16） */
    void (*hook)(struct pci_dev *dev); /**<  修复钩子函数 */
};

/**
 * @brief PCI修复阶段枚举
 */
enum pci_fixup_pass {
    pci_fixup_early,        /**<  在探测BAR之前 */
    pci_fixup_header,       /**<  读取配置头部之后 */
    pci_fixup_final,        /**<  设备修复的最后阶段 */
    pci_fixup_enable,       /**<  pci_enable_device()时 */
    pci_fixup_resume,       /**<  pci_device_resume()时 */
    pci_fixup_suspend,      /**<  pci_device_suspend()时 */
    pci_fixup_resume_early, /**<  pci_device_resume_early()时 */
    pci_fixup_suspend_late, /**<  pci_device_suspend_late()时 */
};

/* Anonymous variables would be nice... */
#define DECLARE_PCI_FIXUP_SECTION(section, name, vendor, device, class, class_shift, hook)                                                           \
    static const struct pci_fixup __PASTE(__pci_fixup_##name, __LINE__) __used                                                                       \
        __attribute__((__section__(#section), aligned((sizeof(void *))))) = {vendor, device, class, class_shift, hook};

#define DECLARE_PCI_FIXUP_CLASS_EARLY(vendor, device, class, class_shift, hook)                                                                      \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_early, hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_HEADER(vendor, device, class, class_shift, hook)                                                                     \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_header, hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_FINAL(vendor, device, class, class_shift, hook)                                                                      \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_final, hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_ENABLE(vendor, device, class, class_shift, hook)                                                                     \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_enable, hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_RESUME(vendor, device, class, class_shift, hook)                                                                     \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_resume, resume##hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_RESUME_EARLY(vendor, device, class, class_shift, hook)                                                               \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_resume_early, resume_early##hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_SUSPEND(vendor, device, class, class_shift, hook)                                                                    \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_suspend, suspend##hook, vendor, device, class, class_shift, hook)
#define DECLARE_PCI_FIXUP_CLASS_SUSPEND_LATE(vendor, device, class, class_shift, hook)                                                               \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_suspend_late, suspend_late##hook, vendor, device, class, class_shift, hook)

#define DECLARE_PCI_FIXUP_EARLY(vendor, device, hook)  DECLARE_PCI_FIXUP_SECTION(.pci_fixup_early, hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_HEADER(vendor, device, hook) DECLARE_PCI_FIXUP_SECTION(.pci_fixup_header, hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_FINAL(vendor, device, hook)  DECLARE_PCI_FIXUP_SECTION(.pci_fixup_final, hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_ENABLE(vendor, device, hook) DECLARE_PCI_FIXUP_SECTION(.pci_fixup_enable, hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_RESUME(vendor, device, hook) DECLARE_PCI_FIXUP_SECTION(.pci_fixup_resume, resume##hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_RESUME_EARLY(vendor, device, hook)                                                                                         \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_resume_early, resume_early##hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_SUSPEND(vendor, device, hook)                                                                                              \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_suspend, suspend##hook, vendor, device, PCI_ANY_ID, 0, hook)
#define DECLARE_PCI_FIXUP_SUSPEND_LATE(vendor, device, hook)                                                                                         \
    DECLARE_PCI_FIXUP_SECTION(.pci_fixup_suspend_late, suspend_late##hook, vendor, device, PCI_ANY_ID, 0, hook)

#ifdef CONFIG_PCI_QUIRKS
void pci_fixup_device(enum pci_fixup_pass pass, struct pci_dev *dev);
int  pci_dev_specific_acs_enabled(struct pci_dev *dev, uint16_t acs_flags);
void pci_dev_specific_enable_acs(struct pci_dev *dev);
#else
/**
 * @brief 在指定阶段对设备执行厂商 quirk 修复（无 quirk 支持时的退化桩）。
 * @param[in] pass 修复阶段枚举值，未使用。
 * @param[in] dev 目标 PCI 设备指针，未使用。
 * @note 空函数体，不遍历任何 fixup 段。属代码现状，本批仅登记不改。
 */
static inline void pci_fixup_device(enum pci_fixup_pass pass, struct pci_dev *dev) {}

/**
 * @brief 查询设备通过厂商私有机制启用的 ACS 能力位（无 quirk 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @param[in] acs_flags 待查询的 ACS 能力位掩码，未使用。
 * @return 恒返回 -ENODEV。
 * @note 未启用 CONFIG_PCI_QUIRKS 时空桩，私有 ACS 查询不可用。属代码现状，本批仅登记不改。
 */
static inline int pci_dev_specific_acs_enabled(struct pci_dev *dev, uint16_t acs_flags)
{
    return -ENODEV;
}

/**
 * @brief 通过厂商私有机制开启设备的 ACS（无 quirk 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_dev_specific_enable_acs(struct pci_dev *dev) {}
#endif

void __iomem        *pcim_iomap(struct pci_dev *pdev, int bar, uint64_t maxlen);
void                 pcim_iounmap(struct pci_dev *pdev, void __iomem *addr);
void __iomem *const *pcim_iomap_table(struct pci_dev *pdev);
int                  pcim_iomap_regions(struct pci_dev *pdev, int mask, const char *name);
int                  pcim_iomap_regions_request_all(struct pci_dev *pdev, int mask, const char *name);
void                 pcim_iounmap_regions(struct pci_dev *pdev, int mask);

/** @brief PCI PCI问题标志（外部） */
extern int pci_pci_problems;
#define PCIPCI_FAIL     1  /**<  不支持PCI到PCI的DMA */
#define PCIPCI_TRITON   2  /**<  Triton芯片组问题 */
#define PCIPCI_NATOMA   4  /**<  Natoma芯片组问题 */
#define PCIPCI_VIAETBF  8  /**<  VIA ETBF问题 */
#define PCIPCI_VSFX     16 /**<  VSFX问题 */
#define PCIPCI_ALIMAGIK 32 /**<  ALI MAGIK需要低延迟设置 */
#define PCIAGP_FAIL     64 /**<  不支持PCI到AGP的DMA */

/** @brief PCI CardBus I/O空间大小 */
extern uint64_t pci_cardbus_io_size;
/** @brief PCI CardBus内存空间大小 */
extern uint64_t pci_cardbus_mem_size;
/** @brief 默认缓存行大小 */
extern uint8_t  pci_dfl_cache_line_size;
/** @brief 当前缓存行大小 */
extern uint8_t  pci_cache_line_size;

/** @brief 热插拔I/O空间大小 */
extern uint64_t pci_hotplug_io_size;
/** @brief 热插拔内存空间大小 */
extern uint64_t pci_hotplug_mem_size;

/* 架构特定版本可覆盖这些（weak） */
/** @brief 禁用PCI设备（架构相关） */
void pcibios_disable_device(struct pci_dev *dev);
/** @brief 设置PCI总线主控（架构相关） */
void pcibios_set_master(struct pci_dev *dev);
/** @brief 设置PCIe复位状态（架构相关） */
int  pcibios_set_pcie_reset_state(struct pci_dev *dev, enum pcie_reset_state state);
/** @brief 添加PCI设备（架构相关） */
int  pcibios_add_device(struct pci_dev *dev);
/** @brief 释放PCI设备（架构相关） */
void pcibios_release_device(struct pci_dev *dev);
/** @brief 标记ISA IRQ惩罚（架构相关） */
void pcibios_penalize_isa_irq(int irq, int active);

#ifdef CONFIG_HIBERNATE_CALLBACKS
extern struct dev_pm_ops pcibios_pm_ops;
#endif

#ifdef CONFIG_PCI_MMCONFIG
void __init pci_mmcfg_early_init(void);
void __init pci_mmcfg_late_init(void);
#else
static inline void pci_mmcfg_early_init(void) {}

static inline void pci_mmcfg_late_init(void) {}
#endif

int pci_ext_cfg_avail(void);

void __iomem *pci_ioremap_bar(struct pci_dev *pdev, int bar);

#ifdef CONFIG_PCI_IOV
int  pci_enable_sriov(struct pci_dev *dev, int nr_virtual_func);
void pci_disable_sriov(struct pci_dev *dev);
int  pci_num_vf(struct pci_dev *dev);
int  pci_vfs_assigned(struct pci_dev *dev);
int  pci_sriov_set_totalvfs(struct pci_dev *dev, uint16_t numvfs);
int  pci_sriov_get_totalvfs(struct pci_dev *dev);
#else
/**
 * @brief 使能物理功能的 SR-IOV 能力并创建指定数量的虚拟功能（无 IOV 时的退化桩）。
 * @param[in] dev PF 设备指针，未使用。
 * @param[in] nr_virtual_func 期望创建的 VF 数量，未使用。
 * @return 恒返回 -ENODEV。
 * @note 未启用 CONFIG_PCI_IOV 时空桩，SR-IOV 使能总失败。属代码现状，本批仅登记不改。
 */
static inline int pci_enable_sriov(struct pci_dev *dev, int nr_virtual_func)
{
    return -ENODEV;
}

/**
 * @brief 关闭物理功能的 SR-IOV 并释放全部虚拟功能（无 IOV 时的退化桩）。
 * @param[in] dev PF 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_disable_sriov(struct pci_dev *dev) {}

/**
 * @brief 查询设备当前已实例化的虚拟功能数量（无 IOV 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_num_vf(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 判断设备的虚拟功能是否已被分配给外部虚拟机（无 IOV 时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @return 恒返回 0，表示无 VF 处于已分配状态。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_vfs_assigned(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 设置物理功能可暴露的 VF 总数上限（无 IOV 时的退化桩）。
 * @param[in] dev PF 设备指针，未使用。
 * @param[in] numvfs 期望的 VF 总数，未使用。
 * @return 恒返回 0，伪成功。
 * @note 空桩，SR-IOV 配置写入被静默丢弃。属代码现状，本批仅登记不改。
 */
static inline int pci_sriov_set_totalvfs(struct pci_dev *dev, uint16_t numvfs)
{
    return 0;
}

/**
 * @brief 查询物理功能硬件允许的最大 VF 总数（无 IOV 时的退化桩）。
 * @param[in] dev PF 设备指针，未使用。
 * @return 恒返回 0。
 * @note 空桩。属代码现状，本批仅登记不改。
 */
static inline int pci_sriov_get_totalvfs(struct pci_dev *dev)
{
    return 0;
}
#endif

#if defined(CONFIG_HOTPLUG_PCI) || defined(CONFIG_HOTPLUG_PCI_MODULE)
void pci_hp_create_module_link(struct pci_slot *pci_slot);
void pci_hp_remove_module_link(struct pci_slot *pci_slot);
#endif

/**
 * @brief 取回 PCI 设备初始化时缓存下来的 PCIe 能力偏移。
 * @param[in] dev PCI 设备指针。
 * @return 返回 dev 的 pcie_cap 字段；非零表示设备具备 PCIe 能力，零表示无 PCIe 能力。
 * @note 相对 pci_find_capability 省去配置空间的能力链表遍历；若需从原始设备实时扫描，请改用后者。
 */
static inline int pci_pcie_cap(struct pci_dev *dev)
{
    return dev->pcie_cap;
}

/**
 * @brief 判断 PCI 设备是否为 PCI Express 兼容设备。
 * @param[in] dev PCI 设备指针。
 * @return 缓存的 PCIe 能力偏移 pci_pcie_cap(dev) 非零时返回真，否则返回假。
 */
static inline bool pci_is_pcie(struct pci_dev *dev)
{
    return pci_pcie_cap(dev);
}

/**
 * @brief 取回设备缓存的 PCIe 能力寄存器 16 位内容。
 * @param[in] dev PCI 设备指针。
 * @return 返回 pcie_flags_reg 字段，即设备初始化时读取到的 PCIe Capabilities Register 值。
 */
static inline uint16_t pcie_caps_reg(const struct pci_dev *dev)
{
    return dev->pcie_flags_reg;
}

/**
 * @brief 取回 PCIe 设备或端口类型编码。
 * @param[in] dev PCI 设备指针。
 * @return 将 pcie_caps_reg(dev) 与 PCI_EXP_FLAGS_TYPE 掩码按位与后右移 4 位得到 4 位类型字段。
 */
static inline int pci_pcie_type(const struct pci_dev *dev)
{
    return (pcie_caps_reg(dev) & PCI_EXP_FLAGS_TYPE) >> 4;
}

void pci_request_acs(void);
bool pci_acs_enabled(struct pci_dev *pdev, uint16_t acs_flags);
bool pci_acs_path_enabled(struct pci_dev *start, struct pci_dev *end, uint16_t acs_flags);

/* VPD（关键产品数据）宏定义 */
#define PCI_VPD_LRDT               0x80                 /**<  大型资源数据类型 */
#define PCI_VPD_LRDT_ID(x)         ((x) | PCI_VPD_LRDT) /**<  生成LRDT标签 */

/* 大型资源数据类型标签项名称 */
#define PCI_VPD_LTIN_ID_STRING     0x02 /**<  标识字符串 */
#define PCI_VPD_LTIN_RO_DATA       0x10 /**<  只读数据 */
#define PCI_VPD_LTIN_RW_DATA       0x11 /**<  读写数据 */

#define PCI_VPD_LRDT_ID_STRING     PCI_VPD_LRDT_ID(PCI_VPD_LTIN_ID_STRING)
#define PCI_VPD_LRDT_RO_DATA       PCI_VPD_LRDT_ID(PCI_VPD_LTIN_RO_DATA)
#define PCI_VPD_LRDT_RW_DATA       PCI_VPD_LRDT_ID(PCI_VPD_LTIN_RW_DATA)

/* 小型资源数据类型标签项名称 */
#define PCI_VPD_STIN_END           0x78 /**<  结束标签 */

#define PCI_VPD_SRDT_END           PCI_VPD_STIN_END

#define PCI_VPD_SRDT_TIN_MASK      0x78
#define PCI_VPD_SRDT_LEN_MASK      0x07

#define PCI_VPD_LRDT_TAG_SIZE      3
#define PCI_VPD_SRDT_TAG_SIZE      1

#define PCI_VPD_INFO_FLD_HDR_SIZE  3

#define PCI_VPD_RO_KEYWORD_PARTNO  "PN"
#define PCI_VPD_RO_KEYWORD_MFR_ID  "MN"
#define PCI_VPD_RO_KEYWORD_VENDOR0 "V0"
#define PCI_VPD_RO_KEYWORD_CHKSUM  "RV"

/**
 * @brief 解析 VPD 大资源数据类型（LRDT）标签中携带的数据段长度。
 * @param[in] lrdt 指向 LRDT 标签首字节的指针；标签字节 1 与字节 2 按小端组合成 16 位长度。
 * @return 返回标签之后紧随的数据字节数。
 * @note 首字节本身是 LRDT 标识，本函数只读取长度字节，不校验首字节。
 */
static inline uint16_t pci_vpd_lrdt_size(const uint8_t *lrdt)
{
    return (uint16_t)lrdt[1] + ((uint16_t)lrdt[2] << 8);
}

/**
 * @brief 解析 VPD 小资源数据类型（SRDT）标签中携带的数据段长度。
 * @param[in] srdt 指向 SRDT 标签首字节的指针；标签低 3 位即本条标签的数据字节数。
 * @return 返回该 SRDT 标签对应的数据字节数（0 至 7）。
 */
static inline uint8_t pci_vpd_srdt_size(const uint8_t *srdt)
{
    return (*srdt) & PCI_VPD_SRDT_LEN_MASK;
}

/**
 * @brief 解析 VPD 信息字段头部中携带的字段数据长度。
 * @param[in] info_field 指向 3 字节信息字段头部起始位置的指针；长度写在偏移 2 处的字节。
 * @return 返回该信息字段紧随其后的数据字节数。
 */
static inline uint8_t pci_vpd_info_field_size(const uint8_t *info_field)
{
    return info_field[2];
}

/**
 * @brief 在 VPD 缓存中定位指定资源数据类型标签（原型声明）。
 * @param[in] buf 指向 VPD 数据缓冲区的指针。
 * @param[in] off 从缓冲区该偏移开始查找。
 * @param[in] len 缓冲区有效长度。
 * @param[in] rdt 目标资源数据类型标签值。
 * @return 命中时返回标签所在索引，否则返回 -ENOENT。
 */
int pci_vpd_find_tag(const uint8_t *buf, uint32_t off, uint32_t len, uint8_t rdt);

/**
 * @brief 在 VPD 缓存中定位指定的信息字段关键字（原型声明）。
 * @param[in] buf 指向 VPD 数据缓冲区的指针。
 * @param[in] off 从缓冲区该偏移开始查找。
 * @param[in] len 相对 off 起算的搜索范围长度。
 * @param[in] kw 目标关键字字符串。
 * @return 命中时返回关键字所在索引，否则返回 -ENOENT。
 */
int pci_vpd_find_info_keyword(const uint8_t *buf, uint32_t off, uint32_t len, const char *kw);

/* PCI与OF绑定的辅助函数 */
#if 0 /* CONFIG_OF */
struct device_node;
void pci_set_of_node(struct pci_dev *dev);
void pci_release_of_node(struct pci_dev *dev);
void pci_set_bus_of_node(struct pci_bus *bus);
void pci_release_bus_of_node(struct pci_bus *bus);

/* Arch may override this (weak) */
struct device_node *pcibios_get_phb_of_node(struct pci_bus *bus);

static inline struct device_node *
/**
 * @brief 取回 PCI 设备关联的设备树节点（OF 绑定启用分支）。
 * @param[in] pdev PCI 设备指针。
 * @return pdev 非空时返回 pdev 内部 dev 的 of_node，否则返回 NULL。
 * @note 本实现位于「零恒假预处理分支」内，即便 CONFIG_OF 打开也不参与最终编译，仅保留作源码示意。
 *       属代码现状，本批仅登记不改。
 */
pci_device_to_OF_node(const struct pci_dev *pdev)
{
    return pdev ? pdev->dev.of_node : NULL;
}

/**
 * @brief 取回 PCI 总线关联的设备树节点（OF 绑定启用分支）。
 * @param[in] bus PCI 总线指针。
 * @return bus 非空时返回 bus 内部 dev 的 of_node，否则返回 NULL。
 * @note 同样位于「零恒假预处理分支」内，仅作源码示意。属代码现状，本批仅登记不改。
 */
static inline struct device_node *pci_bus_to_OF_node(struct pci_bus *bus)
{
    return bus ? bus->dev.of_node : NULL;
}

#else /* CONFIG_OF */
/**
 * @brief 绑定 PCI 设备的设备树节点（无 OF 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_set_of_node(struct pci_dev *dev) {}

/**
 * @brief 释放 PCI 设备绑定的设备树节点（无 OF 支持时的退化桩）。
 * @param[in] dev PCI 设备指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_release_of_node(struct pci_dev *dev) {}

/**
 * @brief 绑定 PCI 总线的设备树节点（无 OF 支持时的退化桩）。
 * @param[in] bus PCI 总线指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_set_bus_of_node(struct pci_bus *bus) {}

/**
 * @brief 释放 PCI 总线绑定的设备树节点（无 OF 支持时的退化桩）。
 * @param[in] bus PCI 总线指针，未使用。
 * @note 空函数体。属代码现状，本批仅登记不改。
 */
static inline void pci_release_bus_of_node(struct pci_bus *bus) {}
#endif /* CONFIG_OF */

#ifdef CONFIG_EEH
/**
 * @brief 取回 PCI 设备关联的 EEH（增强的错误处理）设备对象。
 * @param[in] pdev PCI 设备指针。
 * @return 返回 pdev 内部 dev 的 archdata.edev 字段，未绑定时为 NULL。
 * @note 纯内联访问器，不校验 pdev 是否为空；仅在启用 CONFIG_EEH 时参与编译。
 */
static inline struct eeh_dev *pci_dev_to_eeh_dev(struct pci_dev *pdev)
{
    return pdev->dev.archdata.edev;
}
#endif

int pci_for_each_dma_alias(struct pci_dev *pdev, int (*fn)(struct pci_dev *pdev, uint16_t alias, void *data), void *data);

/* helper functions for operation of device flag */
/** @brief 设置设备已分配标志 */
static inline void pci_set_dev_assigned(struct pci_dev *pdev)
{
    pdev->dev_flags |= PCI_DEVICE_FLAGS_ASSIGNED;
}

/** @brief 清除设备已分配标志 */
static inline void pci_clear_dev_assigned(struct pci_dev *pdev)
{
    pdev->dev_flags &= ~PCI_DEVICE_FLAGS_ASSIGNED;
}

/** @brief 检查设备是否已分配 */
static inline bool pci_is_dev_assigned(struct pci_dev *pdev)
{
    return (pdev->dev_flags & PCI_DEVICE_FLAGS_ASSIGNED) == PCI_DEVICE_FLAGS_ASSIGNED;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










#endif /* LINUX_PCI_H */
