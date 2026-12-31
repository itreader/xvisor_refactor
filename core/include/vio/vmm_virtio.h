/**
 * Copyright (c) 2013 Pranav Sawargaonkar.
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
 * @file vmm_virtio.h
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief VirtIO 核心框架接口
 *
 * @details 提供 VirtIO 设备、模拟器与传输层的注册框架，以及虚拟队列
 *          （vring）建立、可用环弹出、IO 向量转换和设备配置空间访问
 *          等公共操作。设备按 id_table 与模拟器匹配，传输层负责 MMIO
 *          或 PCI 寄存器访问及中断注入。
 */
#ifndef __VMM_VIRTIO_H__
#define __VMM_VIRTIO_H__

#include <libs/list.h>
#include <vio/vmm_virtio_config.h>
#include <vio/vmm_virtio_ids.h>
#include <vio/vmm_virtio_ring.h>
#include <vmm_types.h>

/**
 * @brief VirtIO 核心模块的初始化优先级
 *
 * 传输层与模拟器模块的优先级通常在此值基础上递增。
 */
#define VMM_VIRTIO_IPRIORITY           1

/** @brief VirtIO 设备名称缓冲区的最大长度（含结尾 '\0'） */
#define VMM_VIRTIO_DEVICE_MAX_NAME_LEN 64

/**
 * @brief VirtIO 低优先级中断号
 *
 * @note 当前代码树中没有引用该宏。
 */
#define VMM_VIRTIO_IRQ_LOW             0
/**
 * @brief VirtIO 高优先级中断号
 *
 * @note 当前代码树中没有引用该宏。
 */
#define VMM_VIRTIO_IRQ_HIGH            1

struct vmm_guest;
struct vmm_virtio_device;
struct vmm_emulate_device;
typedef struct vmm_emulate_device vmm_emulate_device_t;

/**
 * @brief VirtIO IO 向量，描述客户机内存中的一段缓冲区
 *
 * 由 vmm_virtio_queue_get_head_iovec() 从 vring 描述符链转换而来。
 */
struct vmm_virtio_iovec {
    /* Address (guest-physical). */
    uint64_t addr; /**< 缓冲区的客户机物理地址 */
    /* Length. */
    uint32_t len; /**< 缓冲区的字节长度 */
    /* The flags as indicated above. */
    uint16_t flags; /**< 访问方向：1 表示设备写入（描述符带
                         VMM_VRING_DESC_F_WRITE，客户机读取），
                         0 表示设备读取 */
};

/**
 * @brief VirtIO 虚拟队列，保存 vring 映射信息和运行时索引
 */
struct vmm_virtio_queue {
    /* The last_avail_idx field is an index to ->ring of struct vring_avail.
       It's where we assume the next request index is at.  */
    uint16_t last_avail_idx;           /**< 下一个待消费的可用环槽位索引，由
                                            vmm_virtio_queue_pop() 按 desc_count
                                            取模递增 */
    uint16_t last_used_signalled;      /**< 上一次发出已用环通知时读到的
                                            used->idx */

    struct vmm_vring vring;            /**< vring 布局；其中 desc/avail/used 指针
                                            为 NULL，实际通过客户机内存访问 */

    struct vmm_guest *guest;           /**< 队列所属客户机；非 NULL 表示队列已建立 */
    uint32_t          desc_count;      /**< 描述符数量（队列大小） */
    uint32_t          align;           /**< 已用环的对齐值（字节） */
    physical_addr_t   guest_pfn;       /**< vring 的客户机页帧号 */
    physical_size_t   guest_page_size; /**< 客户机页大小（字节） */
    physical_addr_t   guest_addr;      /**< vring 的客户机物理起始地址 */
    physical_addr_t   host_addr;       /**< vring 映射后的主机物理地址 */
    physical_size_t   total_size;      /**< vring 映射区域的总大小（字节） */
};

/**
 * @brief VirtIO 设备 ID，标识设备类型
 */
struct vmm_virtio_device_id {
    uint32_t type; /**< VirtIO 设备类型（VMM_VIRTIO_ID_*）；0 表示
                        id_table 结束 */
};

/**
 * @brief VirtIO 设备实例
 *
 * 由传输层（MMIO/PCI）创建并注册，注册时根据 id 匹配模拟器。
 */
struct vmm_virtio_device {
    char                  name[VMM_VIRTIO_DEVICE_MAX_NAME_LEN]; /**< 设备名称 */
    vmm_emulate_device_t *edev;                                 /**< 关联的仿真设备，用于 MMIO/PIO 访问
                                                                     和中断注入 */

    struct vmm_virtio_device_id id;                             /**< 设备类型 */

    struct vmm_virtio_transport *tra;                           /**< 传输层操作；注册设备时必须非 NULL */
    void                        *tra_data;                      /**< 传输层私有数据 */

    struct vmm_virtio_emulator *emu;                            /**< 匹配到的模拟器；注册时初始为
                                                                     NULL，匹配成功后设置 */
    void                       *emu_data;                       /**< 模拟器私有数据，由
                                                                     connect() 分配、disconnect()
                                                                     释放 */

    double_list_t     node;                                     /**< 全局 VirtIO 设备链表的节点 */
    struct vmm_guest *guest;                                    /**< 设备所属客户机 */
};

/**
 * @brief VirtIO 传输层接口
 *
 * 描述 MMIO/PCI 传输层向模拟器提供的队列通知操作。
 */
struct vmm_virtio_transport {
    const char *name; /**< 传输层名称 */

    /**
     * 模拟器用于通知客户机某个队列已有新的已用元素。
     * 参数为设备指针和队列索引；实现应更新中断状态并向客户机
     * 注入中断，返回 VMM_OK 或传输层错误码。
     */
    int (*notify)(struct vmm_virtio_device *, uint32_t vq);
};

/**
 * @brief VirtIO 模拟器接口
 *
 * 设备与模拟器通过 id_table 匹配；匹配成功后调用 connect() 建立
 * 模拟器私有数据，之后由传输层根据客户机寄存器访问调用各回调。
 */
struct vmm_virtio_emulator {
    const char                        *name;     /**< 模拟器名称，注册时要求唯一 */
    const struct vmm_virtio_device_id *id_table; /**< 支持的设备类型数组，
                                                      以 type 为 0 的元素结束 */

    /* VirtIO operations */
    /**
     * 客户机读取 HostFeatures 寄存器（select 为 0 或 1）时调用。
     * 返回 64 位主机特性位图，由传输层选择低/高 32 位返回给客户机。
     */
    uint64_t (*get_host_features)(struct vmm_virtio_device *dev);
    /**
     * 客户机写 GuestFeatures 寄存器时调用。
     * select 为 0 表示 features 是特性低 32 位，为 1 表示高 32 位；
     * 无返回值，错误无法上报。
     */
    void (*set_guest_features)(struct vmm_virtio_device *dev, uint32_t select, uint32_t features);
    /**
     * 客户机写 QueuePFN（MMIO）或队列地址（PCI）时调用。
     * 模拟器应使用 vmm_virtio_queue_setup() 建立队列；返回 VMM_OK
     * 或错误码，当前传输层忽略该返回值。
     */
    int (*init_vq)(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn);
    /**
     * 客户机读取 QueuePFN 寄存器时调用。
     * 返回队列的客户机页帧号；队列未建立时通常返回 0，队列索引
     * 无效时返回负错误码（具体由模拟器实现决定）。
     */
    int (*get_pfn_vq)(struct vmm_virtio_device *dev, uint32_t vq);
    /**
     * 客户机读取 QueueNumMax 寄存器时调用。
     * 返回该队列支持的最大描述符数量；无效队列返回 0。
     */
    int (*get_size_vq)(struct vmm_virtio_device *dev, uint32_t vq);
    /**
     * 客户机写 QueueNum 寄存器时调用。
     * size 为请求的队列大小；返回模拟器实际接受的队列大小，
     * 当前传输层忽略该返回值。
     */
    int (*set_size_vq)(struct vmm_virtio_device *dev, uint32_t vq, int size);
    /**
     * 客户机写 QueueNotify 寄存器时调用。
     * vq 为被通知的队列索引；模拟器应消费可用环并返回 VMM_OK
     * 或错误码，当前传输层忽略该返回值。
     */
    int (*notify_vq)(struct vmm_virtio_device *dev, uint32_t vq);
    /**
     * 客户机写 Status 寄存器且值发生变化时调用。
     * new_status 为完整的状态字；无返回值。
     */
    void (*status_changed)(struct vmm_virtio_device *dev, uint32_t new_status);

    /* Emulator operations */
    /**
     * 客户机读取设备特定配置空间时调用。
     * 从配置的 offset 处复制 dst_len 字节到 dst，返回 VMM_OK 或错误码。
     */
    int (*read_config)(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len);
    /**
     * 客户机写入设备特定配置空间时调用。
     * 把 src 中的 src_len 字节写入配置的 offset 处，返回 VMM_OK 或错误码。
     */
    int (*write_config)(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len);
    /**
     * 复位设备时调用（vmm_virtio_reset() 或传输层复位流程）。
     * 返回 VMM_OK 或错误码。
     */
    int (*reset)(struct vmm_virtio_device *dev);
    /**
     * 设备与模拟器匹配成功时调用，用于分配 dev->emu_data 并初始化
     * 模拟器状态。返回 VMM_OK 表示绑定成功；返回错误码时绑定失败，
     * dev->emu 会被清空。
     */
    int (*connect)(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu);
    /**
     * 设备注销或模拟器注销时调用，用于释放 connect() 分配的
     * dev->emu_data；无返回值。
     */
    void (*disconnect)(struct vmm_virtio_device *dev);

    double_list_t node; /**< 全局 VirtIO 模拟器链表的节点 */
};

/**
 * @brief 获取 VirtIO 队列所属的客户机
 *
 * @param vq VirtIO 队列指针
 * @return 客户机指针；vq 为 NULL 时返回 NULL
 *
 * @note guest 非 NULL 表示队列已经建立。
 */
struct vmm_guest *vmm_virtio_queue_guest(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的描述符数量
 *
 * @param vq VirtIO 队列指针
 * @return 描述符数量；vq 为 NULL 时返回 0
 */
uint32_t vmm_virtio_queue_desc_count(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的已用环对齐值
 *
 * @param vq VirtIO 队列指针
 * @return 对齐值（字节）；vq 为 NULL 时返回 0
 */
uint32_t vmm_virtio_queue_align(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的客户机页帧号
 *
 * @param vq VirtIO 队列指针
 * @return 客户机页帧号；vq 为 NULL 时返回 0
 */
physical_addr_t vmm_virtio_queue_guest_pfn(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的客户机页大小
 *
 * @param vq VirtIO 队列指针
 * @return 客户机页大小（字节）；vq 为 NULL 时返回 0
 */
physical_size_t vmm_virtio_queue_guest_page_size(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的客户机物理地址
 *
 * @param vq VirtIO 队列指针
 * @return vring 的客户机物理起始地址；vq 为 NULL 时返回 0
 */
physical_addr_t vmm_virtio_queue_guest_addr(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的主机物理地址
 *
 * @param vq VirtIO 队列指针
 * @return vring 映射后的主机物理地址；vq 为 NULL 时返回 0
 */
physical_addr_t vmm_virtio_queue_host_addr(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列的 vring 映射总大小
 *
 * @param vq VirtIO 队列指针
 * @return vring 映射区域的总大小（字节）；vq 为 NULL 时返回 0
 *
 * @note 该声明名缺少 vmm_ 前缀，与 vmm_virtio.c 中的定义名
 *       vmm_virtio_queue_total_size() 不一致。
 */
physical_size_t virtio_queue_total_size(struct vmm_virtio_queue *vq);

/**
 * @brief 获取 VirtIO 队列支持的最大描述符数量
 *
 * @param vq VirtIO 队列指针
 * @return 队列已建立时返回 desc_count；vq 为 NULL 或队列未建立时返回 0
 */
uint32_t vmm_virtio_queue_max_desc(struct vmm_virtio_queue *vq);

/**
 * @brief 读取指定索引的 vring 描述符
 *
 * @param vq VirtIO 队列指针
 * @param indx 描述符索引，调用者需保证其小于 desc_count
 * @param desc 用于返回描述符内容的缓冲区
 * @return 成功返回 VMM_OK；参数无效返回 VMM_ERR_INVALID；
 *         客户机内存读取不完整返回 VMM_ERR_IO
 */
int vmm_virtio_queue_get_desc(struct vmm_virtio_queue *vq, uint16_t indx, struct vmm_vring_desc *desc);

/**
 * @brief 从 VirtIO 可用环中弹出一个描述符链头索引
 *
 * @param vq VirtIO 队列指针
 * @return 可用环中取出的描述符链头索引；vq 为 NULL、队列未建立
 *         或读取失败时返回 0
 *
 * @note 返回前会先按 desc_count 取模递增 last_avail_idx；由于 0 也
 *       可能是合法的链头索引，调用者应结合 vmm_virtio_queue_available()
 *       判断是否真的有可用描述符。
 */
uint16_t vmm_virtio_queue_pop(struct vmm_virtio_queue *vq);

/**
 * @brief 检查 VirtIO 可用环中是否有待处理的描述符
 *
 * @param vq VirtIO 队列指针
 * @return 可用环 idx 与 last_avail_idx 不同时返回 TRUE；
 *         vq 为 NULL、队列未建立或读取失败时返回 FALSE
 */
bool vmm_virtio_queue_available(struct vmm_virtio_queue *vq);

/**
 * @brief 判断是否需要向客户机发送已用环通知
 *
 * @param vq VirtIO 队列指针
 * @return 根据客户机的 avail_event 索引判断需要通知时返回 TRUE，
 *         并更新 last_used_signalled；否则返回 FALSE
 *
 * @note vq 为 NULL、队列未建立或客户机内存读取失败时返回 FALSE。
 * @note 总是按 EVENT_IDX 语义读取 `used` 环之后的 avail_event，
 *       并调用 vmm_vring_need_event()，不检查该特性是否已协商。
 */
bool vmm_virtio_queue_should_signal(struct vmm_virtio_queue *vq);

/**
 * @brief 在已用环末尾写入当前的可用事件索引
 *
 * @param vq VirtIO 队列指针
 *
 * @note 写入值为 last_avail_idx，写入位置为 used 环之后的
 *       avail_event 槽位；vq 无效或写入失败时直接返回/打印错误。
 */
void vmm_virtio_queue_set_avail_event(struct vmm_virtio_queue *vq);

/**
 * @brief 向已用环添加一个已处理元素并推进 used->idx
 *
 * @param vq VirtIO 队列指针
 * @param head 已处理描述符链的头索引
 * @param len 该描述符链写入的总长度
 *
 * @note 元素写入 `used->idx % vring.num` 槽位，随后 used->idx 加一；
 *       vq 无效时直接返回，客户机内存访问失败时打印错误。
 */
void vmm_virtio_queue_set_used_elem(struct vmm_virtio_queue *vq, uint32_t head, uint32_t len);

/**
 * @brief 检查 VirtIO 队列是否已经建立
 *
 * @param vq VirtIO 队列指针
 * @return vq 非 NULL 且 guest 非 NULL 时返回 TRUE，否则返回 FALSE
 */
bool vmm_virtio_queue_setup_done(struct vmm_virtio_queue *vq);

/**
 * @brief 清除 VirtIO 队列的建立状态和运行时索引
 *
 * @param vq VirtIO 队列指针
 * @return 始终返回 VMM_OK
 *
 * @note 仅在 vq 非 NULL 且队列已建立时清零 guest、描述符数量、对齐、
 *       页帧号、页大小、地址和总大小等字段；不清空 vring 结构体内容。
 */
int vmm_virtio_queue_cleanup(struct vmm_virtio_queue *vq);

/**
 * @brief 建立 VirtIO 队列，若已建立则先清理
 *
 * @param vq VirtIO 队列指针
 * @param guest 客户机指针
 * @param guest_pfn vring 的客户机页帧号
 * @param guest_page_size 客户机页大小（字节）
 * @param desc_count 描述符数量
 * @param align 已用环对齐值（字节）
 * @return 成功返回 VMM_OK；vq 或 guest 为 NULL、客户机内存映射失败
 *         返回 VMM_ERR_FAIL；映射区域不是 RAM 或可用长度不足返回
 *         VMM_ERR_INVALID
 *
 * @note 客户机物理地址按 guest_pfn * guest_page_size 计算；成功后
 *       vring 通过 vmm_vring_init() 以客户机物理地址初始化，其
 *       desc/avail/used 虚拟指针为 NULL。
 */
int vmm_virtio_queue_setup(
    struct vmm_virtio_queue *vq, struct vmm_guest *guest, physical_addr_t guest_pfn, physical_size_t guest_page_size, uint32_t desc_count,
    uint32_t align);

/**
 * @brief 解析指定链头的描述符链并转换为 IO 向量
 *
 * @param vq VirtIO 队列指针
 * @param head 描述符链头索引
 * @param iov 用于返回 IO 向量的数组，容量至少为 desc_count 项
 * @param ret_iov_cnt 用于返回 IO 向量数量，可为 NULL
 * @param ret_total_len 用于返回所有向量长度之和，可为 NULL
 * @param ret_head 用于返回描述符链头索引，可为 NULL
 * @return 成功返回 VMM_OK；描述符读取失败返回 VMM_ERR_INVALID 或
 *         VMM_ERR_IO；遇到间接描述符返回 VMM_ERR_NOTSUPP
 *
 * @note 每个向量按描述符的 VMM_VRING_DESC_F_WRITE 标志填写
 *       flags（1 表示设备写入，0 表示设备读取）。
 * @note 成功时会调用 vmm_virtio_queue_set_avail_event() 更新可用事件。
 * @note 失败时 ret_iov_cnt 和 ret_total_len 被置 0，ret_head 被置 0
 *       （参数校验失败的分支除外）。
 * @note 当前实现在 vq、vq->guest 或 iov 为 NULL 时也返回 VMM_OK，
 *       且不会初始化 ret_head，调用者必须先自行校验参数。
 */
int vmm_virtio_queue_get_head_iovec(
    struct vmm_virtio_queue *vq, uint16_t head, struct vmm_virtio_iovec *iov, uint32_t *ret_iov_cnt, uint32_t *ret_total_len, uint16_t *ret_head);

/**
 * @brief 从可用环弹出一个链头并解析为 IO 向量
 *
 * @param vq VirtIO 队列指针
 * @param iov 用于返回 IO 向量的数组，容量至少为 desc_count 项
 * @param ret_iov_cnt 用于返回 IO 向量数量，可为 NULL
 * @param ret_total_len 用于返回所有向量长度之和，可为 NULL
 * @param ret_head 用于返回描述符链头索引，可为 NULL
 * @return 与 vmm_virtio_queue_get_head_iovec() 相同
 *
 * @note 先调用 vmm_virtio_queue_pop() 获取链头，再解析该链；本函数
 *       不检查队列是否可用，弹出失败返回 0 时会继续解析描述符 0，
 *       调用者应先确认 vmm_virtio_queue_available()。
 */
int vmm_virtio_queue_get_iovec(
    struct vmm_virtio_queue *vq, struct vmm_virtio_iovec *iov, uint32_t *ret_iov_cnt, uint32_t *ret_total_len, uint16_t *ret_head);

/**
 * @brief 按 IO 向量顺序从客户机内存读取数据到缓冲区
 *
 * @param dev VirtIO 设备指针，使用其 guest 访问客户机内存
 * @param iov IO 向量数组
 * @param iov_cnt IO 向量数量
 * @param buf 目标缓冲区
 * @param buf_len 目标缓冲区容量（字节）
 * @return 实际复制到 buf 的字节数
 *
 * @note 不检查 iov 的 flags，按数组顺序读取；某个向量只读到部分
 *       数据时不会重试剩余部分，客户机读取返回 0 时立即停止。
 */
uint32_t vmm_virtio_iovec_to_buf_read(struct vmm_virtio_device *dev, struct vmm_virtio_iovec *iov, uint32_t iov_cnt, void *buf, uint32_t buf_len);

/**
 * @brief 按 IO 向量顺序把缓冲区数据写入客户机内存
 *
 * @param dev VirtIO 设备指针，使用其 guest 访问客户机内存
 * @param iov IO 向量数组
 * @param iov_cnt IO 向量数量
 * @param buf 源缓冲区
 * @param buf_len 待写入的字节数
 * @return 实际写入客户机内存的字节数
 *
 * @note 不检查 iov 的 flags，按数组顺序写入；某个向量只写入部分
 *       数据时不会重试剩余部分，客户机写入返回 0 时立即停止。
 */
uint32_t vmm_virtio_buf_to_iovec_write(struct vmm_virtio_device *dev, struct vmm_virtio_iovec *iov, uint32_t iov_cnt, void *buf, uint32_t buf_len);

/**
 * @brief 将 IO 向量对应的客户机内存清零
 *
 * @param dev VirtIO 设备指针，使用其 guest 访问客户机内存
 * @param iov IO 向量数组
 * @param iov_cnt IO 向量数量
 *
 * @note 每次向客户机内存写入最多 16 字节的零；不检查 iov 的 flags；
 *       某次写入返回 0 时立即停止。
 */
void vmm_virtio_iovec_fill_zeros(struct vmm_virtio_device *dev, struct vmm_virtio_iovec *iov, uint32_t iov_cnt);

/**
 * @brief 读取 VirtIO 设备的设备特定配置空间
 *
 * @param dev VirtIO 设备指针
 * @param offset 配置空间内偏移（字节）
 * @param dst 目标缓冲区
 * @param dst_len 读取长度（字节）
 * @return 模拟器 read_config() 的返回值；无模拟器或未提供该回调时
 *         返回 VMM_OK，且不修改 dst
 */
int vmm_virtio_config_read(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len);

/**
 * @brief 写入 VirtIO 设备的设备特定配置空间
 *
 * @param dev VirtIO 设备指针
 * @param offset 配置空间内偏移（字节）
 * @param src 源缓冲区
 * @param src_len 写入长度（字节）
 * @return 模拟器 write_config() 的返回值；无模拟器或未提供该回调时
 *         返回 VMM_OK，且不读取 src
 */
int vmm_virtio_config_write(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len);

/**
 * @brief 复位 VirtIO 设备
 *
 * @param dev VirtIO 设备指针
 * @return 模拟器 reset() 的返回值；无模拟器或未提供该回调时返回 VMM_OK
 */
int vmm_virtio_reset(struct vmm_virtio_device *dev);

/**
 * @brief 注册 VirtIO 设备并尝试匹配模拟器
 *
 * @param dev VirtIO 设备指针
 * @return 匹配并绑定模拟器成功返回 VMM_OK；dev 或 dev->tra 为 NULL，
 *         或没有模拟器匹配该设备时返回 VMM_ERR_FAIL
 *
 * @note 注册时把 emu 和 emu_data 置为 NULL、初始化链表节点并把设备
 *       加入全局链表，然后在已注册模拟器中按 id_table 查找。
 * @note 即使没有匹配到模拟器（返回 VMM_ERR_FAIL），设备仍留在全局
 *       链表中，之后注册的模拟器可以再与其绑定。
 */
int vmm_virtio_register_device(struct vmm_virtio_device *dev);

/**
 * @brief 注销 VirtIO 设备
 *
 * @param dev VirtIO 设备指针；为 NULL 时直接返回
 *
 * @note 在全局锁保护下调用模拟器的 disconnect() 并从全局链表删除；
 *       不会清空 dev->emu 和 dev->emu_data 字段。
 */
void vmm_virtio_unregister_device(struct vmm_virtio_device *dev);

/**
 * @brief 注册 VirtIO 模拟器并绑定已有设备
 *
 * @param emu 模拟器指针
 * @return 成功返回 VMM_OK；emu 为 NULL 或已存在同名模拟器时返回
 *         VMM_ERR_FAIL
 *
 * @note 模拟器加入全局链表后，会遍历所有尚未绑定模拟器的设备并
 *       尝试按 id_table 匹配。
 */
int vmm_virtio_register_emulator(struct vmm_virtio_emulator *emu);

/**
 * @brief 注销 VirtIO 模拟器并重新绑定受影响设备
 *
 * @param emu 模拟器指针
 *
 * @note 从全局链表删除 emu，并对每个绑定到它的设备先调用
 *       disconnect()，再尝试匹配其它已注册模拟器。
 * @note 实现不检查 emu 是否为 NULL，也不检查其是否已注册。
 */
void vmm_virtio_unregister_emulator(struct vmm_virtio_emulator *emu);

#endif /* __VMM_VIRTIO_H__ */
