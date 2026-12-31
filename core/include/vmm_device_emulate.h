/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_device_emulate.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 设备模拟框架接口
 *
 * @details 提供基于设备树的设备模拟器注册与匹配、MMIO/PIO 访问分发、
 *          寄存器字节序转换、仿真设备父子树管理，以及客户机中断的
 *          注册、映射和注入接口。
 */
#ifndef _VMM_DEVICE_EMULATE_H__
#define _VMM_DEVICE_EMULATE_H__

#include <vmm_device_tree.h>
#include <vmm_limits.h>
#include <vmm_manager.h>
#include <vmm_spinlocks.h>

struct vmm_emulate_device;
typedef struct vmm_emulate_device vmm_emulate_device_t;

/**
 * @brief 设备模拟的字节序
 *
 * 描述模拟设备寄存器的字节序，以及客户机访问时使用的字节序。
 */
enum vmm_device_emulate_endianness {
    VMM_DEVICE_EMULATE_UNKNOWN_ENDIAN = 0, /**< 未知字节序，作为无效值 */
    VMM_DEVICE_EMULATE_NATIVE_ENDIAN  = 1, /**< 主机本机字节序 */
    VMM_DEVICE_EMULATE_LITTLE_ENDIAN  = 2, /**< 小端字节序 */
    VMM_DEVICE_EMULATE_BIG_ENDIAN     = 3, /**< 大端字节序 */
    VMM_DEVICE_EMULATE_MAX_ENDIAN     = 4, /**< 上界标记，不是有效字节序 */
};

/**
 * @brief 设备模拟器接口
 *
 * 定义设备树匹配表、寄存器访问回调和生命周期回调。框架按 match_table
 * 匹配设备树节点，probe 成功后调用 reset，移除时调用 remove。
 */
typedef struct vmm_emulator {
    double_list_t                      head; /**< 全局模拟器链表的节点 */
    char                               name[VMM_FIELD_NAME_SIZE]; /**< 模拟器名称，注册时要求唯一 */
    const vmm_device_tree_nodeid_t    *match_table; /**< 设备树匹配表，以空项结束 */
    enum vmm_device_emulate_endianness endian; /**< 模拟设备寄存器的字节序 */
    /**
     * 匹配到设备树节点后调用，用于校验节点并初始化 edev->private。
     * 参数为所属客户机、仿真设备实例和匹配到的设备树节点 ID；
     * 返回 VMM_OK 表示成功，返回错误码会使探测失败并释放 edev。
     */
    int (*probe)(struct vmm_guest *guest, vmm_emulate_device_t *edev, const vmm_device_tree_nodeid_t *nodeid);
    /**
     * 移除仿真设备前调用（子节点已先移除），用于释放 probe 分配的
     * 私有资源。返回 VMM_OK 表示可继续释放 edev；返回错误码会中止
     * 移除流程并保留 edev。
     */
    int (*remove)(vmm_emulate_device_t *edev);
    /**
     * 复位仿真设备。probe 成功后立即调用一次，之后由复位区域/设备
     * 流程调用；返回 VMM_OK 或错误码，错误会向上返回。
     */
    int (*reset)(vmm_emulate_device_t *edev);
    /**
     * 同步仿真设备状态，val 和 v 由调用者定义；返回 VMM_OK 或错误码。
     * 可为 NULL，此时同步操作视为成功。
     */
    int (*sync)(vmm_emulate_device_t *edev, uint64_t val, void *v);
    /**
     * 读取 8 位寄存器。offset 为区域内的字节偏移，结果写入 dst；
     * 返回 VMM_OK 或错误码。
     */
    int (*read8)(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst);
    /**
     * 写入 8 位寄存器。offset 为区域内的字节偏移，src 为待写入值；
     * 返回 VMM_OK 或错误码。
     */
    int (*write8)(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src);
    /**
     * 读取 16 位寄存器，结果写入 dst；返回 VMM_OK 或错误码。
     */
    int (*read16)(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst);
    /**
     * 写入 16 位寄存器，src 为待写入值；返回 VMM_OK 或错误码。
     */
    int (*write16)(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src);
    /**
     * 读取 32 位寄存器，结果写入 dst；返回 VMM_OK 或错误码。
     */
    int (*read32)(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst);
    /**
     * 写入 32 位寄存器，src 为待写入值；返回 VMM_OK 或错误码。
     */
    int (*write32)(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src);
    /**
     * 读取 64 位寄存器，结果写入 dst；返回 VMM_OK 或错误码。
     */
    int (*read64)(vmm_emulate_device_t *edev, physical_addr_t offset, uint64_t *dst);
    /**
     * 写入 64 位寄存器，src 为待写入值；返回 VMM_OK 或错误码。
     */
    int (*write64)(vmm_emulate_device_t *edev, physical_addr_t offset, uint64_t src);
    /**
     * 按访问宽度 size（1、2 或 4 字节）读取 32 位寄存器到 dst；
     * 返回 VMM_OK，或错误码（如访问宽度不支持）。
     */
    int (*read_simple)(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size);
    /**
     * 按访问宽度 size（1、2 或 4 字节）对 32 位寄存器做读改写：
     * regmask 指定保留的当前寄存器位，regval 提供新值位；
     * 返回 VMM_OK，或错误码（如访问宽度不支持）。
     */
    int (*write_simple)(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size);
} vmm_emulator_t;

/**
 * @brief 通过模拟器的 read_simple() 读取 8 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param dst 用于返回低 8 位数据的缓冲区
 * @return read_simple() 的返回值；成功时返回 VMM_OK 并写入 *dst
 */
int vmm_device_emulate_simple_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst);
/**
 * @brief 通过模拟器的 read_simple() 读取 16 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param dst 用于返回低 16 位数据的缓冲区
 * @return read_simple() 的返回值；成功时返回 VMM_OK 并写入 *dst
 */
int vmm_device_emulate_simple_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst);
/**
 * @brief 通过模拟器的 read_simple() 读取 32 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param dst 用于返回 32 位数据的缓冲区
 * @return read_simple() 的返回值
 */
int vmm_device_emulate_simple_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst);
/**
 * @brief 通过模拟器的 write_simple() 写入 8 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param src 待写入的 8 位数据
 * @return write_simple() 的返回值
 *
 * @note 以 regmask=0xFFFFFF00 调用 write_simple()，即保留寄存器高
 *       24 位、替换低 8 位。
 */
int vmm_device_emulate_simple_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src);
/**
 * @brief 通过模拟器的 write_simple() 写入 16 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param src 待写入的 16 位数据
 * @return write_simple() 的返回值
 *
 * @note 以 regmask=0xFFFF0000 调用 write_simple()，即保留寄存器高
 *       16 位、替换低 16 位。
 */
int vmm_device_emulate_simple_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src);
/**
 * @brief 通过模拟器的 write_simple() 写入 32 位寄存器
 *
 * @param edev 仿真设备实例指针
 * @param offset 区域内的字节偏移
 * @param src 待写入的 32 位数据
 * @return write_simple() 的返回值
 *
 * @note 以 regmask=0 调用 write_simple()，即替换全部 32 位。
 */
int vmm_device_emulate_simple_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src);

/**
 * @brief 声明一个基于 simple 读写回调的静态设备模拟器
 *
 * @param EMU 定义的 vmm_emulator_t 变量名
 * @param NAME 模拟器名称字符串，注册时要求唯一
 * @param MATCH 设备树匹配表指针，以空项结束
 * @param ENDIAN 模拟设备寄存器的字节序
 * @param PROBE probe 回调
 * @param REMOVE remove 回调
 * @param RESET reset 回调
 * @param SYNC sync 回调，可为 NULL
 * @param READ read_simple 回调
 * @param WRITE write_simple 回调
 *
 * @note 宏把 read8/write8、read16/write16、read32/write32 设置为对应的
 *       simple 包装函数，把 read64/write64 设置为 NULL；head 字段由
 *       静态初始化零填充。
 */
#define VMM_DECLARE_EMULATOR_SIMPLE(EMU, NAME, MATCH, ENDIAN, PROBE, REMOVE, RESET, SYNC, READ, WRITE)                                               \
    static vmm_emulator_t EMU = {                                                                                                                    \
        .name         = NAME,                                                                                                                        \
        .match_table  = MATCH,                                                                                                                       \
        .endian       = ENDIAN,                                                                                                                      \
        .probe        = PROBE,                                                                                                                       \
        .reset        = RESET,                                                                                                                       \
        .sync         = SYNC,                                                                                                                        \
        .remove       = REMOVE,                                                                                                                      \
        .read8        = vmm_device_emulate_simple_read8,                                                                                             \
        .write8       = vmm_device_emulate_simple_write8,                                                                                            \
        .read16       = vmm_device_emulate_simple_read16,                                                                                            \
        .write16      = vmm_device_emulate_simple_write16,                                                                                           \
        .read32       = vmm_device_emulate_simple_read32,                                                                                            \
        .write32      = vmm_device_emulate_simple_write32,                                                                                           \
        .read64       = NULL,                                                                                                                        \
        .write64      = NULL,                                                                                                                        \
        .read_simple  = READ,                                                                                                                        \
        .write_simple = WRITE,                                                                                                                       \
    }

/**
 * @brief 仿真设备实例
 *
 * 由探测流程分配，绑定设备树节点、模拟器和可选的虚拟区域；支持通过
 * child_list 组成父子设备树。
 */
struct vmm_emulate_device {
    vmm_spinlock_t             lock; /**< 仿真设备自旋锁；框架中仅初始化，
                                         当前未使用 */
    vmm_device_tree_node_t    *node; /**< 关联的设备树节点，持有节点引用 */
    struct vmm_region         *reg; /**< 关联的虚拟区域；子设备为 NULL */
    vmm_emulator_t            *emu; /**< 绑定的模拟器 */
    struct vmm_emulate_device *parent; /**< 父仿真设备；根设备为 NULL */
    double_list_t              head; /**< 兄弟设备链表的节点 */
    vmm_rwlock_t               child_list_lock; /**< 保护 child_list 的读写锁 */
    double_list_t              child_list; /**< 子仿真设备链表 */
    void *private; /**< 模拟器私有数据，通常由 probe 分配、remove 释放 */
#ifdef CONFIG_DEVICE_EMULATE_DEBUG
    uint32_t debug_info; /**< 调试信息标志，来自设备树调试属性 */
#endif
};

/**
 * @brief 设备模拟使用的中断控制器接口
 *
 * 每个回调都接收注册时传入的 opaque 上下文；cpu 为 -1 表示共享中断，
 * 大于等于 0 表示指定 CPU。所有回调均无返回值。
 */
struct vmm_device_emulation_irqchip {
    const char *name; /**< 中断控制器名称 */
    /**
     * 注入单个中断电平。irq 为客户机虚拟中断号，cpu 为 -1（共享）
     * 或目标 CPU，level 为 0/1 电平。
     */
    void (*handle)(uint32_t irq, int cpu, int level, void *opaque);
    /**
     * 一次注入两个中断电平（level0 和 level1）。若为 NULL，
     * 框架会对两个电平分别调用 handle()。
     */
    void (*handle2)(uint32_t irq, int cpu, int level0, int level1, void *opaque);
    /**
     * 把主机中断 host_irq 映射到客户机虚拟中断 irq。
     */
    void (*map_host2guest)(uint32_t irq, uint32_t host_irq, void *opaque);
    /**
     * 取消客户机虚拟中断 irq 的主机中断映射。
     */
    void (*unmap_host2guest)(uint32_t irq, void *opaque);
    /**
     * 通知控制器客户机已使能虚拟中断 irq。控制器可据此解除对
     * 主机中断的屏蔽。
     */
    void (*notify_enabled)(uint32_t irq, int cpu, void *opaque);
    /**
     * 通知控制器客户机已禁用虚拟中断 irq。控制器可据此屏蔽
     * 主机中断。
     */
    void (*notify_disabled)(uint32_t irq, int cpu, void *opaque);
};

typedef struct vmm_device_emulation_irqchip vmm_device_emulation_irqchip_t;

/**
 * @brief 模拟指定 VCPU 对虚拟设备的内存读操作
 *
 * @param vcpu 发起访问的 VCPU
 * @param guest_physical_addr 客户机物理地址
 * @param dst 接收读取数据的缓冲区
 * @param dst_len 读取长度，必须是 1、2、4 或 8 字节
 * @param dst_endian 目标数据的字节序，必须是 NATIVE/LITTLE/BIG
 * @return 成功返回 VMM_OK；VCPU/客户机无效返回 VMM_ERR_FAIL；
 *         地址不在 VIRTUAL|MEMORY 区域内返回 VMM_ERR_NOTAVAIL；
 *         访问长度、字节序或模拟器回调不匹配时返回相应错误码
 *
 * @note 非 VMM_OK 时会打印错误并停止该 VCPU。
 */
int vmm_device_emulate_emulate_read(
    vmm_vcpu_t *vcpu, physical_addr_t guest_physical_addr, void *dst, uint32_t dst_len, enum vmm_device_emulate_endianness dst_endian);

/**
 * @brief 模拟指定 VCPU 对虚拟设备的内存写操作
 *
 * @param vcpu 发起访问的 VCPU
 * @param guest_physical_addr 客户机物理地址
 * @param src 待写入数据的缓冲区
 * @param src_len 写入长度，必须是 1、2、4 或 8 字节
 * @param src_endian 源数据的字节序，必须是 NATIVE/LITTLE/BIG
 * @return 成功返回 VMM_OK；VCPU/客户机无效返回 VMM_ERR_FAIL；
 *         地址不在 VIRTUAL|MEMORY 区域内返回 VMM_ERR_NOTAVAIL；
 *         访问长度、字节序或模拟器回调不匹配时返回相应错误码
 *
 * @note 非 VMM_OK 时会打印错误并停止该 VCPU。
 */
int vmm_device_emulate_emulate_write(
    vmm_vcpu_t *vcpu, physical_addr_t guest_physical_addr, void *src, uint32_t src_len, enum vmm_device_emulate_endianness src_endian);

/**
 * @brief 模拟指定 VCPU 对虚拟设备的 IO 读操作
 *
 * @param vcpu 发起访问的 VCPU
 * @param guest_physical_addr 客户机物理地址
 * @param dst 接收读取数据的缓冲区
 * @param dst_len 读取长度，必须是 1、2、4 或 8 字节
 * @param dst_endian 目标数据的字节序，必须是 NATIVE/LITTLE/BIG
 * @return 成功返回 VMM_OK；VCPU/客户机无效返回 VMM_ERR_FAIL；
 *         地址不在 VIRTUAL|IO 区域内返回 VMM_ERR_NOTAVAIL；
 *         访问长度、字节序或模拟器回调不匹配时返回相应错误码
 *
 * @note 非 VMM_OK 时会打印错误并停止该 VCPU。
 */
int vmm_device_emulate_emulate_ioread(
    vmm_vcpu_t *vcpu, physical_addr_t guest_physical_addr, void *dst, uint32_t dst_len, enum vmm_device_emulate_endianness dst_endian);

/**
 * @brief 模拟指定 VCPU 对虚拟设备的 IO 写操作
 *
 * @param vcpu 发起访问的 VCPU
 * @param guest_physical_addr 客户机物理地址
 * @param src 待写入数据的缓冲区
 * @param src_len 写入长度，必须是 1、2、4 或 8 字节
 * @param src_endian 源数据的字节序，必须是 NATIVE/LITTLE/BIG
 * @return 成功返回 VMM_OK；VCPU/客户机无效返回 VMM_ERR_FAIL；
 *         地址不在 VIRTUAL|IO 区域内返回 VMM_ERR_NOTAVAIL；
 *         访问长度、字节序或模拟器回调不匹配时返回相应错误码
 *
 * @note 非 VMM_OK 时会打印错误并停止该 VCPU。
 */
int vmm_device_emulate_emulate_iowrite(
    vmm_vcpu_t *vcpu, physical_addr_t guest_physical_addr, void *src, uint32_t src_len, enum vmm_device_emulate_endianness src_endian);

/**
 * @brief 注入单个客户机中断电平（内部接口）
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU；-1 表示共享中断
 * @param level 中断电平，0 或 1
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 遍历该 IRQ 上注册的所有中断控制器并调用其 handle 回调；
 *       请使用 vmm_device_emulate_emulate_irq() 等宏，不要直接调用。
 */
extern int __vmm_device_emulate_emulate_irq(struct vmm_guest *guest, uint32_t irq, int cpu, int level);

/**
 * @brief 一次注入两个客户机中断电平（内部接口）
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU；-1 表示共享中断
 * @param level0 第一个中断电平
 * @param level1 第二个中断电平
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 优先调用控制器的 handle2 回调；若未提供则对两个电平分别
 *       调用 handle。请使用 vmm_device_emulate_emulate_irq2() 等宏，
 *       不要直接调用。
 */
extern int __vmm_device_emulate_emulate_irq2(struct vmm_guest *guest, uint32_t irq, int cpu, int level0, int level1);

/**
 * @brief 注入客户机共享中断的单个电平变化
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param level 中断电平，0 或 1
 * @return 底层 __vmm_device_emulate_emulate_irq() 的返回值
 *
 * @note 以 cpu=-1 调用，仅能在客户机创建完成之后使用。
 */
#define vmm_device_emulate_emulate_irq(guest, irq, level)                        __vmm_device_emulate_emulate_irq(guest, irq, -1, level)

/**
 * @brief 注入客户机每 CPU 中断的单个电平变化
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU
 * @param level 中断电平，0 或 1
 * @return 底层 __vmm_device_emulate_emulate_irq() 的返回值
 *
 * @note 仅能在客户机创建完成之后使用。
 */
#define vmm_device_emulate_emulate_per_cpu_irq(guest, irq, cpu, level)           __vmm_device_emulate_emulate_irq(guest, irq, cpu, level)

/**
 * @brief 注入客户机共享中断的两个电平变化
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param level0 第一个中断电平
 * @param level1 第二个中断电平
 * @return 底层 __vmm_device_emulate_emulate_irq2() 的返回值
 *
 * @note 以 cpu=-1 调用，仅能在客户机创建完成之后使用。
 */
#define vmm_device_emulate_emulate_irq2(guest, irq, level0, level1)              __vmm_device_emulate_emulate_irq2(guest, irq, -1, level0, level1)

/**
 * @brief 注入客户机每 CPU 中断的两个电平变化
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU
 * @param level0 第一个中断电平
 * @param level1 第二个中断电平
 * @return 底层 __vmm_device_emulate_emulate_irq2() 的返回值
 *
 * @note 仅能在客户机创建完成之后使用。
 */
#define vmm_device_emulate_emulate_per_cpu_irq2(guest, irq, cpu, level0, level1) __vmm_device_emulate_emulate_irq2(guest, irq, cpu, level0, level1)

/**
 * @brief 将主机中断映射为客户机虚拟中断
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param host_irq 主机中断号
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 对该 IRQ 上注册的所有控制器调用 map_host2guest 回调；
 *       未提供回调的控制器被跳过。
 */
int vmm_device_emulate_map_host2guest_irq(struct vmm_guest *guest, uint32_t irq, uint32_t host_irq);

/**
 * @brief 取消主机中断到客户机虚拟中断的映射
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 对该 IRQ 上注册的所有控制器调用 unmap_host2guest 回调；
 *       未提供回调的控制器被跳过。
 */
int vmm_device_emulate_unmap_host2guest_irq(struct vmm_guest *guest, uint32_t irq);

/**
 * @brief 通知中断控制器客户机已使能某个虚拟中断
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU；-1 表示共享中断
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 对该 IRQ 上注册的所有控制器调用 notify_enabled 回调；
 *       未提供回调的控制器被跳过。
 */
int vmm_device_emulate_notify_irq_enabled(struct vmm_guest *guest, uint32_t irq, int cpu);

/**
 * @brief 通知中断控制器客户机已禁用某个虚拟中断
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param cpu 目标 CPU；-1 表示共享中断
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出 guestirqcnt 范围返回 VMM_ERR_INVALID
 *
 * @note 对该 IRQ 上注册的所有控制器调用 notify_disabled 回调；
 *       未提供回调的控制器被跳过。
 */
int vmm_device_emulate_notify_irq_disabled(struct vmm_guest *guest, uint32_t irq, int cpu);

/**
 * @brief 为指定客户机中断注册一个中断控制器
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param chip 中断控制器接口
 * @param opaque 传给控制器回调的上下文
 * @return 成功返回 VMM_OK；guest 或 chip 为 NULL、内存分配失败返回
 *         VMM_ERR_FAIL/VMM_ERR_NOMEM；irq 超出 guestirqcnt 范围返回
 *         VMM_ERR_INVALID；同一 chip+opaque 已注册返回 VMM_ERR_EXIST
 */
int vmm_device_emulate_register_irqchip(struct vmm_guest *guest, uint32_t irq, struct vmm_device_emulation_irqchip *chip, void *opaque);

/**
 * @brief 注销指定客户机中断上的中断控制器
 *
 * @param guest 目标客户机
 * @param irq 客户机虚拟中断号
 * @param chip 中断控制器接口
 * @param opaque 注册时传入的上下文
 * @return 成功返回 VMM_OK；guest 或 chip 为 NULL 返回 VMM_ERR_FAIL；
 *         irq 超出范围返回 VMM_ERR_INVALID；未找到匹配的
 *         chip+opaque 返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_emulate_unregister_irqchip(struct vmm_guest *guest, uint32_t irq, struct vmm_device_emulation_irqchip *chip, void *opaque);

/**
 * @brief 获取客户机支持的中断数量
 *
 * @param guest 目标客户机
 * @return 设备模拟上下文中的 guestirqcnt；guest 为 NULL 或上下文
 *         未初始化时返回 0
 */
uint32_t vmm_device_emulate_count_irqs(struct vmm_guest *guest);

/**
 * @brief 注册设备模拟器
 *
 * @param emu 模拟器指针
 * @return 成功返回 VMM_OK；emu 为 NULL、probe/remove/reset 缺失或
 *         endian 无效时返回 VMM_ERR_FAIL；存在同名模拟器时返回
 *         VMM_ERR_INVALID
 */
int vmm_device_emulate_register_emulator(vmm_emulator_t *emu);

/**
 * @brief 注销设备模拟器
 *
 * @param emu 模拟器指针
 * @return 成功返回 VMM_OK；emu 为 NULL 或模拟器链表为空返回
 *         VMM_ERR_FAIL；未找到同名模拟器返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_emulate_unregister_emulator(vmm_emulator_t *emu);

/**
 * @brief 按名称查找设备模拟器
 *
 * @param name 模拟器名称
 * @return 找到时返回模拟器指针；name 为 NULL 或未找到返回 NULL
 */
vmm_emulator_t *vmm_device_emulate_find_emulator(const char *name);

/**
 * @brief 按注册顺序获取指定索引的设备模拟器
 *
 * @param index 从 0 开始的索引
 * @return 对应的模拟器指针；index 为负或超出范围时返回 NULL
 */
vmm_emulator_t *vmm_device_emulate_emulator(int index);

/**
 * @brief 获取已注册设备模拟器的数量
 *
 * @return 模拟器数量
 */
uint32_t vmm_device_emulate_emulator_count(void);

/**
 * @brief 同步仿真设备的所有子设备
 *
 * @param guest 目标客户机
 * @param edev 父仿真设备
 * @param val 传给 sync 回调的值
 * @param v 传给 sync 回调的通用指针
 * @return 全部同步成功返回 VMM_OK；guest 或 edev 为 NULL 返回
 *         VMM_ERR_FAIL；任一子设备同步失败时立即返回其错误码
 *
 * @note 模拟器未提供 sync 回调时视为同步成功。
 */
int vmm_device_emulate_sync_children(struct vmm_guest *guest, vmm_emulate_device_t *edev, uint64_t val, void *v);

/**
 * @brief 同步仿真设备的父设备
 *
 * @param guest 目标客户机
 * @param edev 仿真设备
 * @param val 传给 sync 回调的值
 * @param v 传给 sync 回调的通用指针
 * @return 成功返回 VMM_OK；guest 或 edev 为 NULL 返回 VMM_ERR_FAIL；
 *         edev 没有父设备返回 VMM_ERR_INVALID；否则返回父设备
 *         sync 回调的错误码
 */
int vmm_device_emulate_sync_parent(struct vmm_guest *guest, vmm_emulate_device_t *edev, uint64_t val, void *v);

/**
 * @brief 复位设备模拟上下文
 *
 * @param guest 目标客户机
 * @return guest 非 NULL 时返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL
 *
 * @note 当前实现不执行任何实际操作。
 */
int vmm_device_emulate_reset_context(struct vmm_guest *guest);

/**
 * @brief 复位指定区域上的仿真设备及其子设备
 *
 * @param guest 目标客户机，仅用于错误日志
 * @param reg 虚拟区域，其 device_emulate_private 必须指向仿真设备
 * @return 成功返回 VMM_OK；reg 或 device_emulate_private 为 NULL 返回
 *         VMM_ERR_FAIL；区域不是设备区域或是别名返回 VMM_ERR_INVALID；
 *         否则返回 reset 回调的错误码
 *
 * @note 先复位父设备，再依次复位子设备；遇到首个错误立即返回。
 */
int vmm_device_emulate_reset_region(struct vmm_guest *guest, struct vmm_region *reg);

/**
 * @brief 移除指定区域上的仿真设备及其子设备
 *
 * @param guest 目标客户机，仅用于错误日志
 * @param reg 虚拟区域
 * @return 成功返回 VMM_OK；reg 为 NULL 返回 VMM_ERR_FAIL；区域不是
 *         设备区域或是别名返回 VMM_ERR_INVALID；remove 回调失败时
 *         返回其错误码
 *
 * @note 递归移除子设备后调用模拟器的 remove 回调，再释放设备树节点
 *       引用、清除区域的 device_emulate_private 并释放仿真设备。
 * @note 区域未关联仿真设备时直接返回 VMM_OK。
 */
int vmm_device_emulate_remove_region(struct vmm_guest *guest, struct vmm_region *reg);

/**
 * @brief 探测并初始化指定区域上的仿真设备
 *
 * @param guest 目标客户机
 * @param reg 虚拟区域
 * @return 成功返回 VMM_OK；guest/reg 为 NULL 或区域已探测返回
 *         VMM_ERR_FAIL；区域不是设备区域或是别名返回 VMM_ERR_INVALID；
 *         没有匹配的模拟器返回 VMM_ERR_NOTAVAIL；probe/reset 失败或
 *         子设备探测失败时返回相应错误码
 *
 * @note 按模拟器注册顺序匹配设备树节点；probe 成功后立即调用 reset，
 *       然后递归探测子节点，除非设备树指定不探测子节点。子设备
 *       探测失败时会移除已建立的父设备。
 */
int vmm_device_emulate_probe_region(struct vmm_guest *guest, struct vmm_region *reg);

/**
 * @brief 初始化客户机的设备模拟上下文
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK；guest 为 NULL、上下文已初始化或内存分配
 *         失败返回 VMM_ERR_FAIL/VMM_ERR_NOMEM；读取 guestirqcnt 属性
 *         失败时返回该错误码
 *
 * @note 从设备树读取中断数量并分配、初始化每个中断的控制器链表。
 */
int vmm_device_emulate_init_context(struct vmm_guest *guest);

/**
 * @brief 反初始化客户机的设备模拟上下文
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK；guest 为 NULL 返回 VMM_ERR_FAIL
 *
 * @note 释放中断控制器链表数组和上下文，并把 guest 的
 *       device_emulate_private 置为 NULL。
 */
int vmm_device_emulate_deinit_context(struct vmm_guest *guest);

/**
 * @brief 初始化设备模拟框架
 *
 * @return 始终返回 VMM_OK
 *
 * @note 清空全局控制结构，设置主机字节序并初始化模拟器链表和锁。
 */
int vmm_device_emulate_init(void);

#endif
