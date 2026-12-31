/**
 * Copyright (c) 2015 Anup Patel.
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
 * @file vmm_virtual_disk.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟磁盘框架接口
 *
 * @details 虚拟磁盘框架帮助磁盘控制器模拟器以与控制器类型无关的方式
 *          模拟磁盘读写操作，并统一跟踪客户机的各个虚拟磁盘实例。
 *
 *          每个虚拟磁盘可关联一个块设备；关联的块设备被注销时，框架会
 *          清除该关联（但不会调用 detached 回调）。虚拟磁盘上的所有 I/O
 *          均通过 struct vmm_virtual_disk_request 提交，它是对
 *          struct vmm_request 的包装；vmm_virtual_disk_submit_request()
 *          会自动填充该请求的各个字段，模拟器通常无需自行设置。
 */

#ifndef _VMM_VIRTUAL_DISK_H__
#define _VMM_VIRTUAL_DISK_H__

#include <block/vmm_block_device.h>
#include <libs/list.h>
#include <vmm_notifier.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 虚拟磁盘框架初始化优先级（比块设备框架高 1，保证块设备框架先初始化） */
#define VMM_VIRTUAL_DISK_IPRIORITY (VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)

struct vmm_virtual_disk_request;
struct vmm_virtual_disk;

/**
 * @brief 虚拟磁盘请求类型
 */
enum vmm_virtual_disk_request_type {
    VMM_VIRTUAL_DISK_REQUEST_UNKNOWN = 0, /**< 未知请求类型 */
    VMM_VIRTUAL_DISK_REQUEST_READ    = 1, /**< 读请求 */
    VMM_VIRTUAL_DISK_REQUEST_WRITE   = 2  /**< 写请求 */
};

/**
 * @brief 虚拟磁盘 I/O 请求
 *
 * @details 对 struct vmm_request 的包装；提交时由框架填充实际字段。
 */
struct vmm_virtual_disk_request {
    struct vmm_virtual_disk *virtual_disk; /**< 请求所属的虚拟磁盘，提交时由框架填充 */
    vmm_request_t            r;            /**< 底层块设备请求，其字段由框架在提交时填充 */
};

/**
 * @brief 虚拟磁盘
 *
 * @details 维护虚拟磁盘的块大小、关联块设备及 I/O 完成/失败回调。
 */
struct vmm_virtual_disk {
    double_list_t head;                          /**< 全局虚拟磁盘链表节点 */
    char          name[VMM_FIELD_NAME_SIZE];     /**< 虚拟磁盘名称（全局唯一） */
    uint32_t      block_size;                    /**< 虚拟磁盘块大小（字节） */

    void (*attached)(struct vmm_virtual_disk *); /**< 块设备附加成功后的回调，参数为虚拟磁盘，可为 NULL */
    void (*detached)(struct vmm_virtual_disk *); /**< 块设备分离后的回调，参数为虚拟磁盘，可为 NULL */
    void (*completed)(struct vmm_virtual_disk *, struct vmm_virtual_disk_request *); /**< I/O 请求完成回调，参数为虚拟磁盘与请求，创建时必填 */
    void (*failed)(struct vmm_virtual_disk *, struct vmm_virtual_disk_request *); /**< I/O 请求失败回调，参数为虚拟磁盘与请求，创建时必填 */

    vmm_spinlock_t      block_lock;                                               /**< 保护 blk 与 block_factor 的自旋锁 */
    vmm_block_device_t *blk;                                                      /**< 当前关联的块设备；未关联时为 NULL */
    uint32_t            block_factor; /**< 虚拟磁盘块到块设备块的换算因子（block_size / blk->block_size），未关联时为 1 */

    void *private;                    /**< 调用者私有数据 */
};

/** @brief 通知事件：虚拟磁盘已创建 */
#define VMM_VIRTUAL_DISK_EVENT_CREATE  0x01
/** @brief 通知事件：虚拟磁盘已销毁 */
#define VMM_VIRTUAL_DISK_EVENT_DESTROY 0x02

/**
 * @brief 虚拟磁盘事件
 *
 * 作为虚拟磁盘创建/销毁通知的负载数据传递。
 */
struct vmm_virtual_disk_event {
    struct vmm_virtual_disk *virtual_disk; /**< 事件关联的虚拟磁盘 */
    void                    *data;         /**< 事件附加数据（创建/销毁事件当前均置为 NULL） */
};

/**
 * @brief 注册虚拟磁盘客户端
 *
 * @param nb 通知器块指针
 * @return 注册成功返回 VMM_OK，否则返回错误码
 */
int vmm_virtual_disk_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销虚拟磁盘客户端
 *
 * @param nb 通知器块指针
 * @return 注销成功返回 VMM_OK，否则返回错误码
 */
int vmm_virtual_disk_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 设置虚拟磁盘请求所属的虚拟磁盘
 *
 * @param vreq 虚拟磁盘请求指针；为 NULL 时不生效
 * @param virtual_disk 虚拟磁盘指针
 */
static inline void vmm_virtual_disk_set_request_disk(struct vmm_virtual_disk_request *vreq, struct vmm_virtual_disk *virtual_disk)
{
    if (vreq) {
        vreq->virtual_disk = virtual_disk;
    }
}

/**
 * @brief 获取虚拟磁盘请求所属的虚拟磁盘
 *
 * @param vreq 虚拟磁盘请求指针
 * @return 虚拟磁盘指针；vreq 为 NULL 时返回 NULL
 */
static inline struct vmm_virtual_disk *vmm_virtual_disk_get_request_disk(struct vmm_virtual_disk_request *vreq)
{
    return (vreq) ? vreq->virtual_disk : NULL;
}

/**
 * @brief 设置虚拟磁盘请求的类型
 *
 * 未知的 type 会被映射为 VMM_REQUEST_UNKNOWN。
 *
 * @param vreq 虚拟磁盘请求指针；为 NULL 时不生效
 * @param type 请求类型
 */
void vmm_virtual_disk_set_request_type(struct vmm_virtual_disk_request *vreq, enum vmm_virtual_disk_request_type type);

/**
 * @brief 获取虚拟磁盘请求的类型
 *
 * @param vreq 虚拟磁盘请求指针
 * @return 请求类型；vreq 为 NULL 或底层类型未知时返回
 *         VMM_VIRTUAL_DISK_REQUEST_UNKNOWN
 */
enum vmm_virtual_disk_request_type vmm_virtual_disk_get_request_type(struct vmm_virtual_disk_request *vreq);

/**
 * @brief 设置虚拟磁盘请求的逻辑块地址
 *
 * @param vreq 虚拟磁盘请求指针；为 NULL 时不生效
 * @param lba 起始逻辑块地址（以虚拟磁盘块为单位）
 */
static inline void vmm_virtual_disk_set_request_lba(struct vmm_virtual_disk_request *vreq, uint64_t lba)
{
    if (vreq) {
        vreq->r.lba = lba;
    }
}

/**
 * @brief 获取虚拟磁盘请求的逻辑块地址
 *
 * @param vreq 虚拟磁盘请求指针
 * @return 逻辑块地址；vreq 为 NULL 时返回 0
 */
static inline uint64_t vmm_virtual_disk_get_request_lba(struct vmm_virtual_disk_request *vreq)
{
    return (vreq) ? vreq->r.lba : 0;
}

/**
 * @brief 设置虚拟磁盘请求的数据缓冲区
 *
 * @param vreq 虚拟磁盘请求指针；为 NULL 时不生效
 * @param data 数据缓冲区指针
 */
static inline void vmm_virtual_disk_set_request_data(struct vmm_virtual_disk_request *vreq, void *data)
{
    if (vreq) {
        vreq->r.data = data;
    }
}

/**
 * @brief 获取虚拟磁盘请求的数据缓冲区
 *
 * @param vreq 虚拟磁盘请求指针
 * @return 数据缓冲区指针；vreq 为 NULL 时返回 NULL
 */
static inline void *vmm_virtual_disk_get_request_data(struct vmm_virtual_disk_request *vreq)
{
    return (vreq) ? vreq->r.data : NULL;
}

/**
 * @brief 设置虚拟磁盘请求的长度
 *
 * @details 把字节长度换算为底层块数：
 *          bcnt = (data_len / block_size) * block_factor，余数被丢弃。
 *          vreq 或其 virtual_disk 为 NULL 时不生效。
 *
 * @param vreq 虚拟磁盘请求指针
 * @param data_len 请求数据长度（字节）
 */
void vmm_virtual_disk_set_request_len(struct vmm_virtual_disk_request *vreq, uint32_t data_len);

/**
 * @brief 获取虚拟磁盘请求的长度
 *
 * @details 返回 (bcnt / block_factor) * block_size，即字节长度。
 *
 * @param vreq 虚拟磁盘请求指针
 * @return 请求数据长度（字节）；vreq 或其 virtual_disk 为 NULL 时返回 0
 */
uint32_t vmm_virtual_disk_get_request_len(struct vmm_virtual_disk_request *vreq);

/**
 * @brief 获取虚拟磁盘的私有上下文
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 私有数据指针；virtual_disk 为 NULL 时返回 NULL
 */
static inline void *vmm_virtual_disk_private(struct vmm_virtual_disk *virtual_disk)
{
    return (virtual_disk) ? virtual_disk->private : NULL;
}

/**
 * @brief 向虚拟磁盘提交 I/O 请求
 *
 * @details 要求 data_len 不小于虚拟磁盘块大小且类型合法；合法时填充请求
 *          字段后提交给关联块设备，底层 LBA 按
 *          (lba + blk->start_lba) * block_factor 换算。未关联块设备时
 *          直接调用 failed 回调并返回 VMM_ERR_NODEV。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @param vreq 虚拟磁盘请求指针
 * @param type 请求类型
 * @param lba 起始逻辑块地址（以虚拟磁盘块为单位）
 * @param data 数据缓冲区指针
 * @param data_len 请求数据长度（字节）
 * @return VMM_OK 表示请求已提交（完成/失败由回调通知）；参数非法返回
 *         VMM_ERR_INVALID；未关联块设备返回 VMM_ERR_NODEV；其它为块设备
 *         提交请求的错误码
 */
int vmm_virtual_disk_submit_request(
    struct vmm_virtual_disk *virtual_disk, struct vmm_virtual_disk_request *vreq, enum vmm_virtual_disk_request_type type, uint64_t lba, void *data,
    uint32_t data_len);

/**
 * @brief 中止虚拟磁盘的 I/O 请求
 *
 * @details vreq->virtual_disk 必须等于 virtual_disk；未关联块设备时
 *          返回 VMM_ERR_NODEV。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @param vreq 虚拟磁盘请求指针
 * @return 成功返回 VMM_OK，否则返回错误码
 */
int vmm_virtual_disk_abort_request(struct vmm_virtual_disk *virtual_disk, struct vmm_virtual_disk_request *vreq);

/**
 * @brief 刷新虚拟磁盘的请求缓存
 *
 * @details 未关联块设备时返回 VMM_ERR_NODEV，否则调用关联块设备的
 *          vmm_block_device_flush_cache()。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 成功返回 VMM_OK，否则返回错误码
 */
int vmm_virtual_disk_flush_cache(struct vmm_virtual_disk *virtual_disk);

/**
 * @brief 获取虚拟磁盘的名称
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 名称字符串；virtual_disk 为 NULL 时返回 NULL
 */
static inline const char *vmm_virtual_disk_name(struct vmm_virtual_disk *virtual_disk)
{
    return (virtual_disk) ? virtual_disk->name : NULL;
}

/**
 * @brief 获取虚拟磁盘的块大小
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 块大小（字节）；virtual_disk 为 NULL 时返回 0
 */
static inline uint32_t vmm_virtual_disk_block_size(struct vmm_virtual_disk *virtual_disk)
{
    return (virtual_disk) ? virtual_disk->block_size : 0;
}

/**
 * @brief 获取虚拟磁盘容量
 *
 * @details 返回当前关联块设备的总块数（blk->num_blocks，单位为块设备的
 *          block_size）；未关联块设备时返回 0。虚拟磁盘通常使用 512 字节
 *          块，此时返回值即扇区数。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 块设备块数；未关联块设备或 virtual_disk 为 NULL 时返回 0
 */
uint64_t vmm_virtual_disk_capacity(struct vmm_virtual_disk *virtual_disk);

/**
 * @brief 获取虚拟磁盘当前关联的块设备名称
 *
 * @details 使用 strncpy 把块设备名称拷入 buf；若名称长度不小于 buf_len，
 *          则不保证以 '\0' 结尾。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @param buf 用于接收块设备名称的缓冲区
 * @param buf_len 缓冲区长度（字节）
 * @return 成功返回 VMM_OK；未关联块设备返回 VMM_ERR_NODEV；参数非法
 *         返回 VMM_ERR_INVALID
 */
int vmm_virtual_disk_current_block_device(struct vmm_virtual_disk *virtual_disk, char *buf, uint32_t buf_len);

/**
 * @brief 将虚拟磁盘附加到块设备
 *
 * @details 按名称遍历所有块设备，仅当虚拟磁盘尚未关联块设备、块设备的
 *          block_size 不大于虚拟磁盘 block_size 且能整除外，才建立关联并
 *          计算 block_factor，随后调用 attached 回调；第一个匹配的设备生效。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @param bdev_name 块设备名称
 */
void vmm_virtual_disk_attach_block_device(struct vmm_virtual_disk *virtual_disk, const char *bdev_name);

/**
 * @brief 将虚拟磁盘从块设备上分离
 *
 * @details 若已关联块设备，则先刷新其缓存，再清除关联并把 block_factor
 *          复位为 1，最后调用 detached 回调。
 *
 * @param virtual_disk 虚拟磁盘指针
 */
void vmm_virtual_disk_detach_block_device(struct vmm_virtual_disk *virtual_disk);

/**
 * @brief 创建虚拟磁盘
 *
 * @details attached 与 detached 可为 NULL，completed 与 failed 必填；
 *          名称重复或过长时创建失败；block_factor 初始化为 1。创建成功后
 *          广播 VMM_VIRTUAL_DISK_EVENT_CREATE 事件。
 *
 * @param name 虚拟磁盘名称（全局唯一）
 * @param block_size 块大小（字节）
 * @param attached 块设备附加回调
 * @param detached 块设备分离回调
 * @param completed 请求完成回调
 * @param failed 请求失败回调
 * @param private 私有数据指针
 * @return 成功返回虚拟磁盘指针；参数非法、名称重复、名称过长或内存不足
 *         时返回 NULL
 */
struct vmm_virtual_disk *vmm_virtual_disk_create(
    const char *name, uint32_t block_size, void (*attached)(struct vmm_virtual_disk *), void (*detached)(struct vmm_virtual_disk *),
    void (*completed)(struct vmm_virtual_disk *, struct vmm_virtual_disk_request *),
    void (*failed)(struct vmm_virtual_disk *, struct vmm_virtual_disk_request *), void *private);

/**
 * @brief 销毁虚拟磁盘
 *
 * @details 先分离关联的块设备、广播 VMM_VIRTUAL_DISK_EVENT_DESTROY 事件，
 *          再按名称从全局链表移除并释放虚拟磁盘。
 *
 * @param virtual_disk 虚拟磁盘指针
 * @return 成功返回 VMM_OK；virtual_disk 为 NULL 或全局链表为空返回
 *         VMM_ERR_FAIL；链表中找不到该磁盘返回 VMM_ERR_NOTAVAIL
 */
int vmm_virtual_disk_destroy(struct vmm_virtual_disk *virtual_disk);

/**
 * @brief 按名称查找虚拟磁盘
 *
 * @param name 虚拟磁盘名称
 * @return 找到时返回虚拟磁盘指针；name 为 NULL 或未找到时返回 NULL
 */
struct vmm_virtual_disk *vmm_virtual_disk_find(const char *name);

/**
 * @brief 遍历虚拟磁盘
 *
 * @details 对每个虚拟磁盘调用 fn，回调返回非 0 时提前结束。
 *          遍历期间持有全局虚拟磁盘链表互斥锁，回调中不应再调用
 *          会获取该锁的接口（如 vmm_virtual_disk_find/count/create/destroy）。
 *
 * @param start 遍历起始虚拟磁盘（NULL 表示从头开始）
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为虚拟磁盘与用户数据
 * @return 最后一个回调的返回值；fn 为 NULL 时返回 VMM_ERR_INVALID
 */
int vmm_virtual_disk_iterate(struct vmm_virtual_disk *start, void *data, int (*fn)(struct vmm_virtual_disk *virtual_disk, void *data));

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










uint32_t vmm_virtual_disk_count(void);

#endif
