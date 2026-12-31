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
 * @file pci_emu_core.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief PCI设备模拟核心接口
 */
#ifndef __PCI_EMU_CORE_H
#define __PCI_EMU_CORE_H

#include <vmm_manager.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @defgroup pci_emu PCI设备模拟核心
 *  @{
 */

/** @brief PCI模拟核心模块优先级 */
#define PCI_EMU_CORE_IPRIORITY              1

/** @brief PCI配置空间头部结束偏移 */
#define PCI_CONFIG_HEADER_END               0x3f

/** @brief PCI多功能设备头部类型标志 */
#define PCI_HEADER_TYPE_MULTI_FUNCTION      0x80

/** @brief 标准PCI配置空间头部大小（64字节） */
#define PCI_CONFIG_HEADER_SIZE              0x40
/** @brief 标准PCI配置空间大小（256字节） */
#define PCI_CONFIG_SPACE_SIZE               0x100
/** @brief 标准PCIe配置空间大小（4KB） */
#define PCIE_CONFIG_SPACE_SIZE              0x1000

/** @brief PCI配置空间厂商ID偏移 */
#define PCI_CONFIG_VENDOR_ID_OFFS           0
/** @brief PCI配置空间设备ID偏移 */
#define PCI_CONFIG_DEVICE_ID_OFFS           2
/** @brief PCI配置空间命令寄存器偏移 */
#define PCI_CONFIG_COMMAND_REG_OFFS         4
/** @brief PCI配置空间状态寄存器偏移 */
#define PCI_CONFIG_STATUS_REG_OFFS          6
/** @brief PCI配置空间修订版本偏移 */
#define PCI_CONFIG_REVISION_ID_OFFS         8
/** @brief PCI配置空间类代码偏移 */
#define PCI_CONFIG_CLASS_CODE_OFFS          9
/** @brief PCI配置空间子类代码偏移 */
#define PCI_CONFIG_SUBCLASS_CODE_OFFS       10
/** @brief PCI配置空间编程接口偏移 */
#define PCI_CONFIG_PROG_IF_OFFS             11
/** @brief PCI配置空间缓存行大小偏移 */
#define PCI_CONFIG_CACHE_LINE_OFFS          12
/** @brief PCI配置空间延迟定时器偏移 */
#define PCI_CONFIG_LATENCY_TMR_OFFS         13
/** @brief PCI配置空间头部类型偏移 */
#define PCI_CONFIG_HEADER_TYPE_OFFS         14
/** @brief PCI配置空间BIST偏移 */
#define PCI_CONFIG_BIST_OFFS                15
/** @brief PCI配置空间BAR0偏移 */
#define PCI_CONFIG_BAR0_OFFS                16
/** @brief PCI配置空间BAR1偏移 */
#define PCI_CONFIG_BAR1_OFFS                20
/** @brief PCI配置空间BAR2偏移 */
#define PCI_CONFIG_BAR2_OFFS                24
/** @brief PCI配置空间BAR3偏移 */
#define PCI_CONFIG_BAR3_OFFS                28
/** @brief PCI配置空间BAR4偏移 */
#define PCI_CONFIG_BAR4_OFFS                32
/** @brief PCI配置空间BAR5偏移 */
#define PCI_CONFIG_BAR5_OFFS                36
/** @brief PCI配置空间CardBus指针偏移 */
#define PCI_CONFIG_CARD_BUS_PTR_OFFS        40
/** @brief PCI配置空间子系统厂商ID偏移 */
#define PCI_CONFIG_SUBSYS_VID               44
/** @brief PCI配置空间子系统设备ID偏移 */
#define PCI_CONFIG_SUBSYS_DID               46
/** @brief PCI配置空间扩展ROM基址偏移 */
#define PCI_CONFIG_EROM_OFFS                48
/** @brief PCI配置空间能力指针偏移 */
#define PCI_CONFIG_CAP_PTR_OFFS             52
/** @brief PCI配置空间中断线偏移 */
#define PCI_CONFIG_INT_LINE_OFFS            60
/** @brief PCI配置空间中断引脚偏移 */
#define PCI_CONFIG_INT_PIN_OFFS             61
/** @brief PCI配置空间最小授权时间偏移 */
#define PCI_CONFIG_MIN_GNT_OFFS             62
/** @brief PCI配置空间最大延迟时间偏移 */
#define PCI_CONFIG_MAX_LAT_OFFS             63

/** @brief 从PCI主机控制器获取pci_class指针 */
#define PCI_CONTROLLER_TO_CLASS(controller) (&(controller)->class)

/** @brief 从PCI设备获取pci_class指针 */
#define PCI_DEVICE_TO_CLASS(pdev)           (&(pdev)->class)

struct pci_device;          /**<  PCI设备结构体前向声明 */
struct pci_bus;             /**<  PCI总线结构体前向声明 */
struct pci_host_controller; /**<  PCI主机控制器结构体前向声明 */
struct pci_conf_header;     /**<  PCI配置头部结构体前向声明 */
struct pci_class;           /**<  PCI类结构体前向声明 */

/** @brief PCI配置空间读取回调函数类型
 */
typedef uint32_t (*pci_config_read_t)(struct pci_class *pci_class, uint16_t reg_offset);

/** @brief PCI配置空间写入回调函数类型 */
typedef int (*pci_config_write_t)(struct pci_class *pci_class, uint16_t reg_offset, uint32_t data);

/**
 * @brief PCI配置空间标准头部结构体
 *
 * 包含PCI设备的标准配置空间字段，包括厂商ID、设备ID、
 * BAR寄存器、中断信息等。
 */
struct pci_conf_header {
    uint16_t vendor_id;           /**<  厂商ID */
    uint16_t device_id;           /**<  设备ID */
    uint16_t command;             /**<  命令寄存器 */
    uint16_t status;              /**<  状态寄存器 */
    uint8_t  revision;            /**<  修订版本 */
    uint8_t  prog_if;             /**<  编程接口 */
    uint8_t  sub_class;           /**<  子类代码 */
    uint8_t class;                /**<  类代码 */
    uint8_t  cache_line_sz;       /**<  缓存行大小 */
    uint8_t  latency_timer;       /**<  延迟定时器 */
    uint8_t  header_type;         /**<  头部类型 */
    uint8_t  bist;                /**<  内置自检 */
    uint32_t bars[6];             /**<  基址寄存器（BAR0~BAR5） */
    uint32_t card_bus_ptr;        /**<  CardBus CIS指针 */
    uint16_t subsystem_vendor_id; /**<  子系统厂商ID */
    uint16_t subsystem_device_id; /**<  子系统设备ID */
    uint32_t expansion_rom_base;  /**<  扩展ROM基地址 */
    uint8_t  cap_pointer;         /**<  能力列表指针 */
    uint8_t  resv1;               /**<  保留字段1 */
    uint16_t resv2;               /**<  保留字段2 */
    uint32_t rev3;                /**<  保留字段3 */
    uint8_t  int_line;            /**<  中断线 */
    uint8_t  int_pin;             /**<  中断引脚 */
    uint8_t  min_gnt;             /**<  最小授权时间 */
    uint8_t  max_lat;             /**<  最大延迟时间 */
} __packed;

/**
 * @brief PCI类结构体，包含配置头部和读写回调
 *
 * 将配置头部与自旋锁、配置空间读写操作结合在一起，
 * 作为所有PCI设备和控制器配置空间的基类。
 */
struct pci_class {
    struct pci_conf_header conf_header;  /**<  配置空间头部 */
    vmm_spinlock_t         lock;         /**<  配置空间访问自旋锁 */
    pci_config_read_t      config_read;  /**<  配置空间读取回调 */
    pci_config_write_t     config_write; /**<  配置空间写入回调 */
};

/**
 * @brief PCI主机控制器结构体
 *
 * 描述一个PCI主机控制器，包含其管理的总线列表、
 * 控制器名称、起始总线号等信息。
 */
struct pci_host_controller {
    struct pci_class class;                        /**<  PCI类基类 */
    uint8_t             name[VMM_FIELD_NAME_SIZE]; /**<  控制器名称 */
    uint32_t            nr_buses;                  /**<  管理的总线数量 */
    uint32_t            bus_start;                 /**<  起始总线号 */
    struct vmm_spinlock lock;                      /**<  控制器自旋锁 */
    double_list_t       attached_buses;            /**<  已挂载的总线链表 */
    double_list_t       head;                      /**<  链表节点 */
    struct vmm_guest   *guest;                     /**<  所属客户机 */
};

/**
 * @brief 模拟PCI总线结构体
 *
 * 描述一条模拟PCI总线，包含总线ID、锁、
 * 关联的主机控制器和挂载的设备列表。
 */
struct pci_bus {
    double_list_t               head;             /**<  链表节点 */
    uint16_t                    bus_id;           /**<  总线编号 */
    struct vmm_spinlock         lock;             /**<  总线自旋锁 */
    struct pci_host_controller *host_controller;  /**<  关联的主机控制器 */
    double_list_t               attached_devices; /**<  挂载的设备链表 */
};

/**
 * @brief 模拟PCI设备结构体
 *
 * 描述一个模拟PCI设备，包含配置信息、总线关联、
 * 设备树节点和私有数据等。
 */
struct pci_device {
    struct pci_class class;            /**<  PCI类基类 */
    uint32_t                device_id; /**<  设备ID，用于BDF响应 */
    double_list_t           head;      /**<  链表节点 */
    struct pci_bus         *pci_bus;   /**<  所属PCI总线 */
    struct vmm_guest       *guest;     /**<  所属客户机 */
    vmm_device_tree_node_t *node;      /**<  设备树节点 */
    struct vmm_spinlock     lock;      /**<  设备自旋锁 */
    void *private;                     /**<  设备私有数据 */
};

/**
 * @brief PCI设备模拟器结构体
 *
 * 描述一个PCI设备模拟器，包含匹配表、探测/复位/移除回调。
 */
struct pci_dev_emulator {
    double_list_t                        head;                      /**<  链表节点 */
    char                                 name[VMM_FIELD_NAME_SIZE]; /**<  模拟器名称 */
    const struct vmm_device_tree_nodeid *match_table;               /**<  设备树匹配表 */
    /** @brief 探测回调：当匹配到设备时调用
 */
    int (*probe)(struct pci_device *pdev, struct vmm_guest *guest, const struct vmm_device_tree_nodeid *nodeid);
    int (*reset)(struct pci_device *pdev);  /**<  复位回调 */
    int (*remove)(struct pci_device *pdev); /**<  移除回调 */
};

/** @brief 注册PCI设备模拟器
 */
int                      pci_emu_register_device(struct pci_dev_emulator *emu);
/** @brief 注销PCI设备模拟器 */
int                      pci_emu_unregister_device(struct pci_dev_emulator *emu);
/** @brief 根据总线ID查找PCI总线 */
struct pci_bus          *pci_find_bus_by_id(struct pci_host_controller *controller, uint32_t bus_id);
/** @brief 根据名称查找PCI设备模拟器 */
struct pci_dev_emulator *pci_emu_find_device(const char *name);
/** @brief 根据总线和设备ID查找PCI设备 */
int                      pci_emu_find_pci_device(struct pci_host_controller *controller, int bus_id, int dev_id, struct pci_device **pdev);
/** @brief 根据地址查找PCI设备 */
struct pci_device       *pci_emu_pci_dev_find_by_addr(struct pci_host_controller *controller, uint32_t addr);
/** @brief 探测PCI设备 */
int                      pci_emu_probe_devices(struct vmm_guest *guest, struct pci_host_controller *controller, vmm_device_tree_node_t *node);
/** @brief 注册PCI主机控制器 */
int                      pci_emu_register_controller(vmm_device_tree_node_t *node, struct vmm_guest *guest, struct pci_host_controller *controller);
/** @brief 创建并挂载新的PCI总线 */
int                      pci_emu_attach_new_pci_bus(struct pci_host_controller *controller, uint32_t bus_id);
/** @brief 分离并删除PCI总线 */
int                      pci_emu_detach_pci_bus(struct pci_host_controller *controller, uint32_t bus_id);
/** @brief 写入PCI配置空间 */
int                      pci_emu_config_space_write(struct pci_class *class, uint32_t reg_offs, uint32_t val);
/** @brief 读取PCI配置空间 */
uint32_t                 pci_emu_config_space_read(struct pci_class *class, uint32_t reg_offs, uint32_t size);
/** @brief PCI设备模拟核心初始化 */
int __init               pci_device_emulate_init(void);

/** @} */

#endif /* __PCI_EMU_CORE_H */
