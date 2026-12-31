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
 * @file vmm_vspi.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟 SPI 框架接口
 *
 * @details 定义虚拟 SPI 主机与从设备对象。主机对应一个仿真设备，持有
 *          片选数量和从设备数组，并运行一个工作线程处理传输调度请求；
 *          从设备对应主机仿真设备的子设备，提供单字传输回调。
 */
#ifndef _VMM_VSPI_H__
#define _VMM_VSPI_H__

#include <libs/list.h>
#include <vmm_completion.h>
#include <vmm_mutex.h>
#include <vmm_types.h>

/** @brief 虚拟 SPI 框架模块初始化优先级 */
#define VMM_VSPI_IPRIORITY 0

struct vmm_thread;
struct vmm_emulate_device;
typedef struct vmm_emulate_device vmm_emulate_device_t;
struct vmm_virtual_spi_host;
struct vmm_virtual_spi_slave;

typedef struct vmm_thread            vmm_thread_t;
typedef struct vmm_virtual_spi_host  vmm_virtual_spi_host_t;
typedef struct vmm_virtual_spi_slave vmm_virtual_spi_slave_t;

/**
 * @brief 虚拟 SPI 从设备
 *
 * 由从设备仿真器创建，挂在其父仿真设备所属 SPI 主机的片选槽位上，
 * 通过 xfer 回调完成一次单字传输。
 */
struct vmm_virtual_spi_slave {
    vmm_emulate_device_t   *edev;                      /**< 从设备对应的仿真设备，其 parent 必须是 SPI 主机 */
    vmm_virtual_spi_host_t *vsh;                       /**< 所属虚拟 SPI 主机 */
    char                    name[VMM_FIELD_NAME_SIZE]; /**< 名称，格式为“<主机名>/<edev 节点名>” */
    uint32_t                chip_select;               /**< 片选编号，即从设备在主机 slaves 数组中的下标 */
    /**
     * @brief 单字传输回调
     *
     * 参数依次为从设备、待发送的数据字和创建时传入的私有数据；
     * 返回从设备响应的数据字。该回调由 vmm_vspihost_xfer_data() 在持有
     * 主机 slaves_lock 期间调用，回调内不应再次获取该锁或销毁从设备。
     */
    uint32_t (*xfer)(struct vmm_virtual_spi_slave *vss, uint32_t data, void *private);
    void *private; /**< 私有数据，原样传给 xfer 回调 */
};

/**
 * @brief 虚拟 SPI 主机
 *
 * 对应一个 SPI 主控制器仿真设备，维护从设备数组和传输工作线程。
 */
struct vmm_virtual_spi_host {
    double_list_t         head;                      /**< 挂入全局 SPI 主机链表的节点 */
    vmm_emulate_device_t *edev;                      /**< 主机对应的仿真设备，同时作为查找键 */
    char                  name[VMM_FIELD_NAME_SIZE]; /**< 名称，格式为“<name_prefix>/<edev 节点名>” */

    /**
     * @brief 传输调度回调
     *
     * 参数依次为所属虚拟 SPI 主机和创建时传入的私有数据。工作线程在
     * xfer_avail 完成量被触发后调用本回调，用于处理挂起的传输请求；
     * 回调在主机工作线程上下文中执行。
     */
    void (*xfer)(struct vmm_virtual_spi_host *vsh, void *private);
    vmm_completion_t xfer_avail;           /**< 传输调度完成量，由 vmm_vspihost_schedule_xfer() 触发 */
    vmm_thread_t    *xfer_worker;          /**< 等待 xfer_avail 并调用 xfer 回调的工作线程 */

    uint32_t chip_select_count;            /**< 片选数量，即 slaves 数组长度 */

    vmm_mutex_t               slaves_lock; /**< 保护 slaves 数组的互斥锁 */
    vmm_virtual_spi_slave_t **slaves;      /**< 从设备指针数组，按片选编号索引，空槽为 NULL */

    void *private;                         /**< 私有数据，原样传给 xfer 回调 */
};

/**
 * @brief 获取 SPI 从设备的主机
 *
 * @param vss 虚拟 SPI 从设备指针
 * @return 所属虚拟 SPI 主机指针；vss 为 NULL 时返回 NULL
 */
vmm_virtual_spi_host_t *vmm_vspislave_get_host(vmm_virtual_spi_slave_t *vss);

/**
 * @brief 获取 SPI 从设备的名称
 *
 * @param vss 虚拟 SPI 从设备指针
 * @return 名称字符串指针；vss 为 NULL 时返回 NULL
 */
const char *vmm_vspislave_get_name(vmm_virtual_spi_slave_t *vss);

/**
 * @brief 获取 SPI 从设备的片选编号
 *
 * @param vss 虚拟 SPI 从设备指针
 * @return 片选编号；vss 为 NULL 时返回 U32_MAX
 */
uint32_t vmm_vspislave_get_chip_select(vmm_virtual_spi_slave_t *vss);

/**
 * @brief 创建虚拟 SPI 从设备
 *
 * 通过 edev->parent 查找所属 SPI 主机；片选编号必须小于主机的
 * chip_select_count 且对应槽位为空。名称由主机名称和 edev 节点名拼接
 * 而成。创建成功后从设备被放入主机的片选槽位。
 *
 * @param edev 从设备仿真设备指针，其父设备必须已注册为 SPI 主机
 * @param chip_select 片选编号
 * @param xfer 单字传输回调
 * @param private 私有数据，原样传给 xfer 回调
 * @return 成功返回从设备指针；参数为 NULL、找不到主机、片选越界或已被
 *         占用、内存不足、名称过长时返回 NULL
 */
vmm_virtual_spi_slave_t *vmm_vspislave_create(
    vmm_emulate_device_t *edev, uint32_t chip_select, uint32_t (*xfer)(vmm_virtual_spi_slave_t *, uint32_t, void *), void *private);

/**
 * @brief 销毁虚拟 SPI 从设备
 *
 * 清空主机 slaves 数组中对应的槽位并释放从设备对象。
 *
 * @param vss 虚拟 SPI 从设备指针
 * @return 成功返回 VMM_OK；vss 为 NULL 或其 vsh 为 NULL 时返回
 *         VMM_ERR_INVALID
 */
int vmm_vspislave_destroy(vmm_virtual_spi_slave_t *vss);

/**
 * @brief 通过虚拟 SPI 主机执行一次数据传输
 *
 * 在 slaves_lock 保护下取出对应片选的从设备并调用其 xfer 回调。
 *
 * @param vsh 虚拟 SPI 主机指针
 * @param chip_select 片选编号
 * @param data 待发送的数据字
 * @return 从设备 xfer 回调的返回值；vsh 为 NULL、片选越界、槽位为空或
 *         从设备未提供 xfer 回调时返回 0
 */
uint32_t vmm_vspihost_xfer_data(vmm_virtual_spi_host_t *vsh, uint32_t chip_select, uint32_t data);

/**
 * @brief 调度虚拟 SPI 主机的传输请求
 *
 * 触发主机的 xfer_avail 完成量，唤醒工作线程调用主机的 xfer 回调。
 *
 * @param vsh 虚拟 SPI 主机指针；为 NULL 时忽略
 */
void vmm_vspihost_schedule_xfer(vmm_virtual_spi_host_t *vsh);

/**
 * @brief 获取 SPI 主机的名称
 *
 * @param vsh 虚拟 SPI 主机指针
 * @return 名称字符串指针；vsh 为 NULL 时返回 NULL
 */
const char *vmm_vspihost_get_name(vmm_virtual_spi_host_t *vsh);

/**
 * @brief 获取 SPI 主机的片选数量
 *
 * @param vsh 虚拟 SPI 主机指针
 * @return 片选数量；vsh 为 NULL 时返回 0
 */
uint32_t vmm_vspihost_get_chip_select_count(vmm_virtual_spi_host_t *vsh);

/**
 * @brief 遍历虚拟 SPI 主机的所有片选槽位
 *
 * 对 0 到 chip_select_count-1 的每个槽位调用 fn，空槽位以 NULL 从设备
 * 传入；回调返回值被忽略。回调在持有主机 slaves_lock 期间调用。
 *
 * @param vsh 虚拟 SPI 主机指针
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为主机、从设备（可能为 NULL）与用户数据
 * @return 成功返回 VMM_OK；vsh 或 fn 为 NULL 返回 VMM_ERR_INVALID
 */
int vmm_vspihost_iterate_slaves(vmm_virtual_spi_host_t *vsh, void *data, int (*fn)(vmm_virtual_spi_host_t *, vmm_virtual_spi_slave_t *, void *));

/**
 * @brief 创建虚拟 SPI 主机
 *
 * 每个仿真设备最多对应一个主机。创建时分配从设备指针数组，创建并启动
 * 传输工作线程，成功后把主机加入全局链表。
 *
 * @param name_prefix 主机名称前缀，最终名称为“<name_prefix>/<edev 节点名>”
 * @param edev 主机对应的仿真设备指针
 * @param xfer 传输调度回调
 * @param chip_select_count 片选数量，必须非 0
 * @param private 私有数据，原样传给 xfer 回调
 * @return 成功返回虚拟 SPI 主机指针；参数非法、该 edev 已创建主机、
 *         内存分配失败、名称过长或线程创建/启动失败时返回 NULL
 */
vmm_virtual_spi_host_t *vmm_vspihost_create(
    const char *name_prefix, vmm_emulate_device_t *edev, void (*xfer)(vmm_virtual_spi_host_t *, void *), uint32_t chip_select_count, void *private);

/**
 * @brief 销毁虚拟 SPI 主机
 *
 * 按 edev 找到主机后从全局链表摘除，停止并销毁工作线程，释放从设备
 * 数组和主机对象。
 *
 * @param vsh 虚拟 SPI 主机指针
 * @return 成功返回 VMM_OK；vsh 为 NULL 或全局主机链表为空返回
 *         VMM_ERR_FAIL；未找到匹配主机返回 VMM_ERR_NOTAVAIL；线程停止
 *         或销毁失败时返回对应错误码（停止错误优先）
 */
int vmm_vspihost_destroy(vmm_virtual_spi_host_t *vsh);

/**
 * @brief 按仿真设备查找虚拟 SPI 主机
 *
 * @param edev 主机对应的仿真设备指针
 * @return 成功返回匹配的主机指针；edev 为 NULL 或未找到返回 NULL
 */
vmm_virtual_spi_host_t *vmm_vspihost_find(vmm_emulate_device_t *edev);

/**
 * @brief 遍历虚拟 SPI 主机
 *
 * 从 start 开始（含 start）依次调用 fn，回调返回非 0 时提前结束遍历。
 * 回调在持有全局主机链表互斥锁期间调用，不得再调用会获取该锁的接口。
 *
 * @param start 遍历起始主机，NULL 表示从链表头开始
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为主机与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL
 *         返回 VMM_ERR_INVALID
 */
int vmm_vspihost_iterate(vmm_virtual_spi_host_t *start, void *data, int (*fn)(vmm_virtual_spi_host_t *, void *));

/**
 * @brief 获取虚拟 SPI 主机的数量
 *
 * @return 全局主机链表中的主机数量
 */
uint32_t vmm_vspihost_count(void);

#endif
