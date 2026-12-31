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
 * @file virtio_host.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 主机侧设备驱动框架头文件
 *
 * @details 本头文件为 Xvisor 主机侧（host side）VirtIO 驱动框架提供
 *          一套与 Linux 对齐的兼容性接口，供 drivers/virtio 下的框架
 *          实现与各传输层（MMIO 等）驱动共同包含，内容包括：
 *          1）队列抽象——struct virtio_host_queue 描述一条 vring 队列
 *             的影子状态（空闲描述符链、可用环 idx 影子、last_used_idx
 *             等），并声明入队（add_iovecs/outbuf/inbuf）、出队
 *             （get_buf/have_buf）、kick 与 notify 拆分、地址查询、
 *             创建/销毁等外部接口。
 *          2）设备/驱动抽象——struct virtio_host_device_id、
 *             struct virtio_host_config_ops、struct virtio_host_device
 *             与 struct virtio_host_driver，并把设备内嵌到 Xvisor 的
 *             vmm_device_t/vmm_driver_t 模型中，并提供
 *             `to_virtio_host_device()` 与 `to_virtio_host_driver()`
 *             两个 container_of 折算宏。
 *          3）特性位访问——__virtio_host_test_bit()/set_bit()/
 *             clear_bit() 直接读写 vdev->features 的 64 位掩码，
 *             virtio_host_has_feature() 为驱动侧统一入口。
 *          4）字节序转换——以 __virtioNN_to_cpu/__cpu_to_virtioNN 为
 *             底层、virtioNN_to_cpu/cpu_to_virtioNN 为设备相关封装，
 *             并按 VMM_VIRTIO_F_VERSION_1 或 CONFIG_CPU_LE 判定大小端。
 *          5）配置空间访问——virtio_cread8/16/32/64 与 virtio_cwrite…
 *             系列经 config->get/set 逐字段读写，virtio_cread/virtio_cwrite
 *             宏按 sizeof 分派宽度，virtio_cread_feature() 提供带特性
 *             条件的读取。
 *          本头文件中的 static inline 辅助函数全部位于主机侧，不做
 *          任何跨设备内存屏障；除 __virtio_cread_many() 外，配置读写
 *          也不持 config_lock，串行化责任在调用方。
 *
 * The source has been largely adapted from Linux
 * include/linux/virtio.h
 * include/linux/virtio_config.h
 * include/linux/virtio_byteorder.h
 * include/linux/virtio_ring.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __VIRTIO_HOST_H_
#define __VIRTIO_HOST_H_

#include <libs/bitops.h>
#include <libs/list.h>
#include <vio/vmm_virtio_config.h>
#include <vio/vmm_virtio_ids.h>
#include <vio/vmm_virtio_ring.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_macros.h>
#include <vmm_stdio.h>

#define VIRTIO_HOST_IPRIORITY (1)

struct virtio_host_queue;
struct virtio_host_device_id;
struct virtio_host_device;

typedef bool (*virtio_host_queue_notify_t)(struct virtio_host_queue *);
typedef void (*virtio_host_queue_callback_t)(struct virtio_host_queue *);

/**
 * @struct virtio_host_iovec
 * @brief VirtIO 主机侧离散 I/O 向量（scatter/gather 单段描述）
 *
 * @details 对应 Linux 的 struct scatterlist 角色：入队时把若干
 *          `virtio_host_iovec` 组成数组，前 out_num 段视为设备可读、
 *          后 in_num 段视为设备可写。
 *
 * - buf：本段缓冲区起始地址（主机虚拟地址，是否换算为 DMA 地址由
 *   框架按 IOMMU 特性决定）
 * - buf_len：本段缓冲区长度，单位为字节；写入描述符时会转成 32 位
 */
struct virtio_host_iovec {
    void    *buf;
    uint32_t buf_len;
};

/**
 * @brief 初始化一个 VirtIO 主机侧 I/O 向量
 *
 * @details 以 do-while 单轮循环包装两次赋值，使宏在语句位置只接受
 *          一个分号。参数按指针解引用使用，因此 __iovec 必须传入
 *          `struct virtio_host_iovec *`；__buf 与 __buf_len 直接赋值，
 *          不做长度上限校验，也不清零其余字段。
 */
#define VIRTIO_HOST_INIT_IOVEC(__iovec, __buf, __buf_len)                                                                                            \
    do {                                                                                                                                             \
        (__iovec)->buf     = (__buf);                                                                                                                \
        (__iovec)->buf_len = (__buf_len);                                                                                                            \
        while (0)

/**
 * @struct virtio_host_desc_state
 * @brief 单个描述符槽位对应的主机侧私有状态
 *
 * @details 队列按描述符个数分配一个同长度的柔性数组，用来在出队时
 *          找回入队时登记的信息（含入队时传入的 data 令牌）。
 *
 * - data：入队时由驱动提供的令牌指针，出队后原样返回给驱动；
 *   框架自身不解释其内容，也不负责释放
 */
struct virtio_host_desc_state {
    void *data;
};

/**
 * @struct virtio_host_queue
 * @brief VirtIO 主机侧一条 vring 队列的完整状态
 *
 * @details 该结构同时承载队列标识、vring 内存位置、主机侧影子状态
 *          （可用环 idx、已用环游标、空闲描述符链）以及传输层回调。
 *          头文件约定同一队列的入队、出队、kick 必须由调用方串行
 *          执行，结构内部不含队列级锁。
 *
 * - index：队列在所属设备内的编号，创建时确定，之后作为 notify
 *   寄存器选择队列的依据
 * - head：队列挂入设备 vqs 链表所使用的双链表节点
 * - name：队列名字，长度受 VMM_FIELD_NAME_SIZE 限制，仅用于日志
 * - private：传输层驱动自用的不透明指针，框架不解释
 * - vdev：所属的 VirtIO 主机侧设备
 * - weak_barriers：是否允许使用弱内存屏障；本框架的屏障辅助函数
 *   并不据此降级，仍执行全屏障
 * - indirect：是否协商到间接描述符特性，决定入队时能否使用描述符表
 * - event：是否协商到 avail event idx 特性，决定 kick 前是否查询
 *   对端事件索引
 * - broken：环布局被检测为非法时由 BAD_RING 路径置位，之后所有
 *   数据路径操作直接失败
 * - free_head：空闲描述符链的头（指向描述符数组下标）
 * - num_free：当前空闲描述符数量，决定入队是否可继续
 * - num_added：自上次同步可用环 idx 以来新增的表项数
 * - last_used_idx：本地记录的已用环消费游标
 * - avail_flags_shadow：最近一次写入可用环 flags 的影子值，用于
 *   避免重复写
 * - avail_idx_shadow：最近一次写入可用环 idx 的影子值（设备字节序）
 * - notify：传输层提供的通知回调，把可用环更新告知设备
 * - callback：设备中断到达时框架转调的驱动回调，可为空
 * - vring_size：vring 内存区域字节数
 * - vring_dma_base：vring 内存的 DMA（总线）物理地址
 * - vring：底层 vring 描述符表、可用环、已用环的实际布局
 * - desc_state：与描述符个数等长的柔性数组，保存每槽位的私有状态
 */
struct virtio_host_queue {
    uint32_t      index;
    double_list_t head;
    char          name[VMM_FIELD_NAME_SIZE];

    /* Opaque pointer saved by transport driver */
    void *private;

    /* Parent VirtIO host device */
    struct virtio_host_device *vdev;

    /* Can we use weak barriers? */
    bool weak_barriers;

    /* Host publishes indirect descriptor support */
    bool indirect;

    /* Host publishes avail event idx */
    bool event;

    /* Host is broken */
    bool broken;

    /* Head of free buffer list. */
    uint32_t free_head;

    /* Number of free descriptors */
    uint32_t num_free;

    /* Number we've added since last sync. */
    uint32_t num_added;

    /* Last used index we've seen. */
    uint16_t last_used_idx;

    /* Last written value to avail->flags */
    uint16_t avail_flags_shadow;

    /* Last written value to avail->idx in guest byte order */
    uint16_t avail_idx_shadow;

    /* VirtIO host transport notify */
    virtio_host_queue_notify_t notify;

    /* VirtIO host driver callback */
    virtio_host_queue_callback_t callback;

    /* Location and size of VirtIO ring */
    size_t          vring_size;
    physical_addr_t vring_dma_base;

    /* Underlying VirtIO ring */
    struct vmm_vring vring;

    /* VirtIO host descriptor state */
    struct virtio_host_desc_state desc_state[];
};

/**
 * @brief 打印队列 vring 的描述符表、可用环与已用环内容
 *
 * @param[in] vq 待打印的 VirtIO 主机侧队列；为空时行为由实现决定
 */
void virtio_host_queue_dump_vring(struct virtio_host_queue *vq);

/**
 * @brief 把一组可读段与可写段作为一个缓冲区暴露给对端
 *
 * @details 前 out_ivs 个向量按设备可读方向填写，其后 in_ivs 个向量
 *          按设备可写方向填写，并把 data 令牌登记到该缓冲区链的首
 *          描述符槽位。调用方必须保证同一队列上该接口与出队、kick
 *          等操作不并发。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @param[in] ivs I/O 向量数组的数组（每个缓冲区一组），必须完整且
 *                段数足够，接口不会检查越界
 * @param[in] out_ivs 各缓冲区中设备可读段的数量
 * @param[in] in_ivs 各缓冲区中设备可写段的数量
 * @param[in] data 标识该缓冲区的令牌，出队时原样取回
 * @return 零表示成功，负值表示错误（如队列已损坏或描述符不足）
 */
int virtio_host_queue_add_iovecs(struct virtio_host_queue *vq, struct virtio_host_iovec *ivs[], uint32_t out_ivs, uint32_t in_ivs, void *data);

/**
 * @brief 仅暴露输出缓冲区（全部段设备可读）给对端
 *
 * @details 等价于以 in_ivs 为零调用 virtio_host_queue_add_iovecs()，
 *          用于驱动发出请求的场景。同样要求调用方保证队列操作串行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @param[in] iv 输出 I/O 向量数组，内容必须已填好
 * @param[in] num iv 中由对端可读的段数
 * @param[in] data 标识该缓冲区的令牌，出队时原样取回
 * @return 零表示成功，负值表示错误
 */
int virtio_host_queue_add_outbuf(struct virtio_host_queue *vq, struct virtio_host_iovec *iv, uint32_t num, void *data);

/**
 * @brief 仅暴露输入缓冲区（全部段设备可写）给对端
 *
 * @details 等价于以 out_ivs 为零调用 virtio_host_queue_add_iovecs()，
 *          用于驱动预投递接收缓冲区的场景。同样要求调用方保证队列
 *          操作串行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @param[in] iv 输入 I/O 向量数组
 * @param[in] num iv 中由对端可写的段数
 * @param[in] data 标识该缓冲区的令牌，出队时原样取回
 * @return 零表示成功，负值表示错误
 */
int virtio_host_queue_add_inbuf(struct virtio_host_queue *vq, struct virtio_host_iovec *iv, uint32_t num, void *data);

/**
 * @brief 拆分式 kick 的前半段：判断是否需要通知设备
 *
 * @details 与 virtio_host_queue_kick() 相比，本接口只做需要同步的
 *          准备工作（执行内存屏障、必要时更新可用环 flags），把
 *          真正的设备通知留给 virtio_host_queue_notify()。这样可以
 *          只在 prepare 阶段串行化，notify 阶段允许并发，典型用法：
 *
 * @code
 * if (virtio_host_queue_kick_prepare(vq))
 *     virtio_host_queue_notify(vq);
 * @endcode
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return TRUE 表示需要继续调用 notify，FALSE 表示无需通知或队列已损坏
 */
bool virtio_host_queue_kick_prepare(struct virtio_host_queue *vq);

/**
 * @brief 拆分式 kick 的后半段：真正触发设备通知
 *
 * @details 转调队列的 notify 回调，使设备重新读取可用环。本步骤
 *          不需要与其它队列操作串行执行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return 通知失败或队列已损坏时返回 FALSE，否则返回 TRUE
 */
bool virtio_host_queue_notify(struct virtio_host_queue *vq);

/**
 * @brief 一次完成 kick：更新可用环并通知设备
 *
 * @details 在若干次 virtio_host_queue_add_ 系列调用之后使用，把新增
 *          的描述符同步到可用环并通知对端。需要与其它队列操作串行
 *          执行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return kick 失败时返回 FALSE，否则返回 TRUE
 */
bool virtio_host_queue_kick(struct virtio_host_queue *vq);

/**
 * @brief 取回对端已使用的下一个缓冲区并释放其描述符
 *
 * @details 若设备向缓冲区写入过数据，len 会被写成实际写入长度，因此
 *          驱动无需预先清零缓冲区来避免短写导致的数据残留。需要与
 *          其它队列操作串行执行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @param[out] len 输出参数，接收该缓冲区被写入的字节数；无缓冲区时
 *                 不会被写入
 * @return 无已用缓冲区时返回 NULL，否则返回入队时通过 add 系列接口
 *         登记的令牌指针
 */
void *virtio_host_queue_get_buf(struct virtio_host_queue *vq, uint32_t *len);

/**
 * @brief 查询队列中是否还有未取回的已用缓冲区
 *
 * @details 只比较本地 last_used_idx 与已用环 idx，不消费任何缓冲区。
 *          该判断无需与其它队列操作串行执行。
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return 存在待取用的已用缓冲区时返回 TRUE，否则返回 FALSE
 */
bool virtio_host_queue_have_buf(struct virtio_host_queue *vq);

/**
 * @brief 队列中断入口，供传输层驱动在 IRQ 处理中调用
 *
 * @details 从 _vq 恢复队列指针后，若队列存在 callback 则转调之，
 *          由驱动自行继续取用已用缓冲区。
 *
 * @param[in] irq 中断号，本框架未使用
 * @param[in] _vq 以 void 指针形式传入的 VirtIO 主机侧队列
 * @return 中断处理结果（vmm_irq_return_t）
 */
vmm_irq_return_t virtio_host_queue_interrupt(int irq, void *_vq);

/**
 * @brief 取得描述符表的物理地址
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return 描述符表起始物理地址
 */
uint64_t virtio_host_queue_get_desc_addr(struct virtio_host_queue *vq);

/**
 * @brief 取得已用环的物理地址
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return 已用环起始物理地址
 */
uint64_t virtio_host_queue_get_used_addr(struct virtio_host_queue *vq);

/**
 * @brief 取得可用环的物理地址
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return 可用环起始物理地址
 */
uint64_t virtio_host_queue_get_avail_addr(struct virtio_host_queue *vq);

/**
 * @brief 取得队列的描述符个数（vring 大小）
 *
 * @param[in] vq 目标 VirtIO 主机侧队列
 * @return vring 中描述符的总数量
 */
uint32_t virtio_host_queue_get_vring_size(struct virtio_host_queue *vq);

/**
 * @brief 创建一条 VirtIO 主机侧队列并分配其描述符环内存
 *
 * @details 分配队列结构、按 vring_align 对齐申请 vring 内存、初始化
 *          描述符空闲链与可用/已用环，并把队列挂入设备的 vqs 链表。
 *
 * @param[in] index 队列在设备内的编号
 * @param[in] num 描述符个数
 * @param[in] vring_align vring 内存分配的对齐字节数
 * @param[in] vdev 队列所属的 VirtIO 主机侧设备
 * @param[in] weak_barriers 是否允许弱屏障；当前框架的屏障辅助函数
 *                          不据此降级
 * @param[in] notify 传输层通知回调，不可为空
 * @param[in] callback 中断到达时的驱动回调，可为空
 * @param[in] name 队列名字，用于日志，长度受 VMM_FIELD_NAME_SIZE 限制
 * @return 成功返回队列指针，失败返回 NULL
 */
struct virtio_host_queue *virtio_host_create_queue(
    uint32_t index, uint32_t num, uint32_t vring_align, struct virtio_host_device *vdev, bool weak_barriers, virtio_host_queue_notify_t notify,
    virtio_host_queue_callback_t callback, const char *name);

/**
 * @brief 销毁一条 VirtIO 主机侧队列并释放其 vring 内存
 *
 * @param[in] vq 待销毁的队列；为空时不做任何事
 */
void virtio_host_destroy_queue(struct virtio_host_queue *vq);

/**
 * @struct virtio_host_device_id
 * @brief VirtIO 主机侧设备标识（设备编号与厂商编号）
 *
 * @details 驱动通过 id_table 数组声明自己支持的设备，总线匹配时逐项
 *          比较设备的 device 与 vendor 字段。
 *
 * - device：VirtIO 设备编号（对应 VMM_VIRTIO_ID 系列取值），为 0 时
 *   被视为驱动 id_table 的表尾哨兵
 * - vendor：厂商编号，取自传输层寄存器；VMM_VIRTIO_ID_ANY 表示通配
 */
struct virtio_host_device_id {
    uint32_t device;
    uint32_t vendor;
};

/**
 * @struct virtio_host_config_ops
 * @brief VirtIO 主机侧设备配置操作表（由传输层实现）
 *
 * @details 该表把 Linux 的 virtio_config_ops 原样搬到 Xvisor 主机侧，
 *          由具体传输层（如 MMIO）填充，框架与驱动只通过它访问配置
 *          空间、状态字节、特性位与队列。除 get/set 外的成员在
 *          部分传输层可以为空，调用方须先判空。
 *
 * - get：读取配置空间某字段，把 vdev 配置空间中 offset 起 len 字节
 *   写入 buf（不做字节序转换，转换由 virtio_cread 系列完成）
 * - set：写入配置空间某字段，把 buf 的 len 字节写到 vdev 配置空间
 *   的 offset 处
 * - generation：返回配置空间代号计数器，供 __virtio_cread_many()
 *   检测读取期间配置是否被设备改写
 * - get_status：读取设备状态字节
 * - set_status：写入设备状态字节
 * - reset：复位设备；此后状态与特性协商必须重做，且不得在队列或
 *   配置回调中调用，也不得与设备增删并行执行
 * - find_vqs：查找并实例化 nvqs 条队列，成功时把队列指针填入 vqs；
 *   callbacks 与 names 为逐队列数组，不需要回调或不使用的队列对应
 *   位置可填 NULL；返回 0 表示成功
 * - del_vqs：释放 find_vqs 取得的队列
 * - get_features：读取设备特性位（当前仅低 32 位有效）
 * - finalize_features：把协商结果写回设备，可按需修改设备特性位，
 *   返回 0 表示成功
 * - bus_name：返回设备所挂总线的名字字符串，供调用方复制
 * - set_vq_affinity：为指定队列设置中断亲和的 CPU 编号
 */
struct virtio_host_config_ops {
    void (*get)(struct virtio_host_device *vdev, unsigned offset, void *buf, unsigned len);
    void (*set)(struct virtio_host_device *vdev, unsigned offset, const void *buf, unsigned len);
    uint32_t (*generation)(struct virtio_host_device *vdev);
    uint8_t (*get_status)(struct virtio_host_device *vdev);
    void (*set_status)(struct virtio_host_device *vdev, uint8_t status);
    void (*reset)(struct virtio_host_device *vdev);
    int (*find_vqs)(
        struct virtio_host_device *vdev, unsigned nvqs, struct virtio_host_queue **vqs, virtio_host_queue_callback_t *callbacks, char **names);
    void (*del_vqs)(struct virtio_host_device *vdev);
    uint64_t (*get_features)(struct virtio_host_device *vdev);
    int (*finalize_features)(struct virtio_host_device *vdev);
    const char *(*bus_name)(struct virtio_host_device *vdev);
    int (*set_vq_affinity)(struct virtio_host_queue *vq, int cpu);
};

/**
 * @struct virtio_host_device
 * @brief 一个已注册的 VirtIO 主机侧设备实例
 *
 * @details 内嵌 Xvisor 的 vmm_device_t，使设备能被设备模型枚举、
 *          匹配和探针；配置空间访问统一经 config 操作表完成。
 *
 * - index：设备在主机侧的全局编号，由 IDA 分配器分配
 * - dev：内嵌的 Xvisor 设备对象，名称形如 virtio0
 * - id：设备标识（设备编号与厂商编号），由传输层填写
 * - config_lock：保护 config_enabled/config_change_pending 的自旋锁
 * - config_enabled：probe 期间是否允许将配置变更立即上报驱动
 * - config_change_pending：通知未使能期间挂起的配置变更标记，
 *   probe 结束后补发
 * - config：传输层提供的配置操作表；除 get、set 之外的成员可能为空，
 *   调用方需自行判空
 * - vqs：本设备已创建队列的链表头
 * - features：协商后的 64 位设备特性掩码，位操作辅助函数直接读写
 * - private：传输层驱动自用的不透明指针
 */
struct virtio_host_device {
    int          index;
    vmm_device_t dev;

    struct virtio_host_device_id id;

    vmm_spinlock_t                       config_lock;
    bool                                 config_enabled;
    bool                                 config_change_pending;
    const struct virtio_host_config_ops *config;

    double_list_t vqs;
    uint64_t      features;
    void *private;
};

/**
 * @brief 由内嵌的 vmm_device_t 指针折算出外层 VirtIO 主机侧设备
 *
 * @details 纯 container_of 地址运算，不校验指针合法性，调用方必须
 *          确保该 vmm_device_t 确实内嵌在 VirtIO 主机侧设备中。
 */
#define to_virtio_host_device(d) container_of(d, struct virtio_host_device, dev)

/**
 * @struct virtio_host_driver
 * @brief 注册到 VirtIO 主机侧总线的驱动
 *
 * @details 内嵌 Xvisor 的 vmm_driver_t，并携带设备匹配表与两张特性
 *          表（现代与 legacy），供总线在探针前完成特性协商。
 *
 * - drv：内嵌的 Xvisor 驱动对象
 * - name：驱动名字，长度受 VMM_FIELD_NAME_SIZE 限制
 * - id_table：支持的设备标识数组，以 device 字段为 0 的表项结尾
 * - feature_table：现代（VirtIO 1.0 及以上）驱动特性位数组
 * - feature_table_size：feature_table 的数组元素个数
 * - feature_table_legacy：legacy 协商时使用的驱动特性位数组
 * - feature_table_size_legacy：feature_table_legacy 的数组元素个数
 * - probe：设备匹配成功后由总线调用的探针回调
 * - scan：设备扫描完成后回调，可用于预填充接收缓冲区
 * - remove：设备移除时回调，负责释放队列等资源
 * - config_changed：设备配置变更时回调
 */
struct virtio_host_driver {
    vmm_driver_t                        drv;
    char                                name[VMM_FIELD_NAME_SIZE];
    const struct virtio_host_device_id *id_table;
    const uint32_t                     *feature_table;
    uint32_t                            feature_table_size;
    const uint32_t                     *feature_table_legacy;
    uint32_t                            feature_table_size_legacy;
    int (*probe)(struct virtio_host_device *vdev);
    void (*scan)(struct virtio_host_device *vdev);
    void (*remove)(struct virtio_host_device *vdev);
    void (*config_changed)(struct virtio_host_device *vdev);
};

/**
 * @brief 由内嵌的 vmm_driver_t 指针折算出外层 VirtIO 主机侧驱动
 *
 * @details 纯 container_of 地址运算，不做类型与指针合法性校验。
 */
#define to_virtio_host_driver(d) container_of(d, struct virtio_host_driver, drv)

/**
 * @brief 测试设备特性位是否已置位（供传输层使用的内部辅助）
 *
 * @details 直接在 vdev->features 的 64 位掩码上按位与。驱动侧应改用
 *          virtio_host_has_feature()，以便后续加入更多检查。
 *
 * @note 位号仅以 BUG_ON 限定小于 64，越界即触发断言；对 vdev 空指针
 *       未做检查，读取也不带任何内存屏障。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备
 * @param[in] fbit 特性位编号，合法范围 0 至 63
 * @return 该特性位已置位时返回 TRUE，否则返回 FALSE
 */
static inline bool __virtio_host_test_bit(const struct virtio_host_device *vdev, uint32_t fbit)
{
    /* Did you forget to fix assumptions on max features? */
    BUG_ON(fbit >= 64);

    return !!(vdev->features & BIT_ULL(fbit));
}

/**
 * @brief 置位设备特性位（供传输层使用的内部辅助）
 *
 * @details 对 vdev->features 做按位或写入，属于普通赋值，不具原子性，
 *          也不带内存屏障，调用方需自行保证单写者。
 *
 * @note 位号仅以 BUG_ON 限定小于 64，越界即触发断言；未检查 vdev 是否
 *       为空。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vdev 目标设备，其 features 字段被就地修改
 * @param[in] fbit 特性位编号，合法范围 0 至 63
 */
static inline void __virtio_host_set_bit(struct virtio_host_device *vdev, uint32_t fbit)
{
    /* Did you forget to fix assumptions on max features? */
    BUG_ON(fbit >= 64);

    vdev->features |= BIT_ULL(fbit);
}

/**
 * @brief 清零设备特性位（供传输层使用的内部辅助）
 *
 * @details 对 vdev->features 与位号的取反掩码做按位与，同样是普通
 *          赋值，不具原子性也不带内存屏障。
 *
 * @note 位号仅以 BUG_ON 限定小于 64，越界即触发断言；未检查 vdev 是否
 *       为空。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vdev 目标设备，其 features 字段被就地修改
 * @param[in] fbit 待清零的特性位编号，合法范围 0 至 63
 */
static inline void __virtio_host_clear_bit(struct virtio_host_device *vdev, uint32_t fbit)
{
    /* Did you forget to fix assumptions on max features? */
    BUG_ON(fbit >= 64);

    vdev->features &= ~BIT_ULL(fbit);
}

/**
 * @brief 判断设备是否具备某一已协商特性（驱动侧统一入口）
 *
 * @details 直接转发到 __virtio_host_test_bit()，因此同样要求特性位
 *          编号小于 64。
 *
 * @param[in] vdev 目标设备
 * @param[in] fbit 特性位编号
 * @return 具备该特性时返回 TRUE，否则返回 FALSE
 */
static inline bool virtio_host_has_feature(const struct virtio_host_device *vdev, uint32_t fbit)
{
    return __virtio_host_test_bit(vdev, fbit);
}

/**
 * @brief 判断设备是否存在需要绕过 IOMMU 的 legacy 行为
 *
 * @details 该特性位是反向极性：未协商到平台 IOMMU 特性时才返回 TRUE，
 *          表示地址转换需按物理地址直连处理，这是为兼容遗留系统而
 *          故意如此。
 *
 * @param[in] vdev 目标设备
 * @return 设备未声明 VMM_VIRTIO_F_IOMMU_PLATFORM 时返回 TRUE
 */
static inline bool virtio_host_has_iommu_quirk(const struct virtio_host_device *vdev)
{
    /*
     * Note the reverse polarity of the quirk feature (compared to most
     * other features), this is for compatibility with legacy systems.
     */
    return !virtio_host_has_feature(vdev, VMM_VIRTIO_F_IOMMU_PLATFORM);
}

/**
 * @brief 在探针函数中使能队列：置位 DRIVER_OK 状态
 *
 * @details 先读取当前状态字节，断言其尚未包含 DRIVER_OK，再把
 *          DRIVER_OK 位或入后写回。队列在探针返回后会被自动使能，
 *          因此驱动需在探针内主动调用本接口。
 *
 * @note 读写状态之间未持锁也无屏障，存在检查到写入间的竞态；设备
 *       返回的状态若已含 DRIVER_OK 则直接触发断言。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备，其状态字节经配置操作表被更新
 */
static inline void virtio_host_device_ready(struct virtio_host_device *vdev)
{
    unsigned status = vdev->config->get_status(vdev);

    BUG_ON(status & VMM_VIRTIO_CONFIG_S_DRIVER_OK);

    vdev->config->set_status(vdev, status | VMM_VIRTIO_CONFIG_S_DRIVER_OK);
}

/**
 * @brief 复位设备以关闭其队列
 *
 * @details 转调配置操作表的 reset 成员。驱动在移除设备前必须调用，
 *          复位后状态字节与特性协商需要重新进行。
 *
 * @note 未检查 config 或其 reset 成员是否为空，传输层若未实现该
 *       回调会导致空指针调用。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备
 */
static inline void virtio_host_device_reset(struct virtio_host_device *vdev)
{
    vdev->config->reset(vdev);
}

/**
 * @brief 取得设备所挂总线的名字
 *
 * @details 传输层未提供 bus_name 回调时返回固定的默认字符串，
 *          否则把取值委托给该回调。
 *
 * @param[in] vdev 目标设备
 * @return 指向总线名字字符串的常量指针，调用方需自行复制后再长期持有
 */
static inline const char *virtio_host_bus_name(struct virtio_host_device *vdev)
{
    if (!vdev->config->bus_name) {
        return "virtio";
    }

    return vdev->config->bus_name(vdev);
}

/**
 * @brief 为一条队列设置中断处理的 CPU 亲和提示
 *
 * @details 从队列取回所属设备后，若传输层实现了 set_vq_affinity 则
 *          转调之，否则视为成功直接返回零。
 *
 * @note 该提示是尽力而为：受配置支持、中断类型与共享情况影响，
 *       亲和性可能并未真正生效。
 *
 * @param[in] vq 目标队列，同时用于定位所属设备
 * @param[in] cpu 期望承载该队列中断的 CPU 编号
 * @return 成功返回 0，负值表示传输层给出的错误码
 */
static inline int virtio_host_queue_set_affinity(struct virtio_host_queue *vq, int cpu)
{
    struct virtio_host_device *vdev = vq->vdev;

    if (vdev->config->set_vq_affinity) {
        return vdev->config->set_vq_affinity(vq, cpu);
    }

    return 0;
}

/**
 * @brief 判断 legacy（非 VirtIO 1.0）设备是否按小端访问
 *
 * @details 完全由编译期宏决定：定义了 CONFIG_CPU_LE 时返回 TRUE，
 *          否则返回 FALSE，即主机大端时把 legacy 设备也按大端处理。
 *
 * @return legacy 传输按小端字节序时返回 TRUE
 */
static inline bool virtio_host_legacy_is_little_endian(void)
{
#ifdef CONFIG_CPU_LE
    return TRUE;
#else
    return FALSE;
#endif
}

/**
 * @brief 按指定字节序把 16 位设备值转换为主机值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 设备字节序下的 16 位原始值
 * @return 主机字节序下的 16 位值
 */
static inline uint16_t __virtio16_to_cpu(bool little_endian, uint16_t val)
{
    if (little_endian) {
        return vmm_le16_to_cpu(val);
    } else {
        return vmm_be16_to_cpu(val);
    }
}

/**
 * @brief 按指定字节序把 16 位主机值转换为设备值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 主机字节序下的 16 位值
 * @return 设备字节序下的 16 位值
 */
static inline uint16_t __cpu_to_virtio16(bool little_endian, uint16_t val)
{
    if (little_endian) {
        return vmm_cpu_to_le16(val);
    } else {
        return vmm_cpu_to_be16(val);
    }
}

/**
 * @brief 按指定字节序把 32 位设备值转换为主机值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 设备字节序下的 32 位原始值
 * @return 主机字节序下的 32 位值
 */
static inline uint32_t __virtio32_to_cpu(bool little_endian, uint32_t val)
{
    if (little_endian) {
        return vmm_le32_to_cpu(val);
    } else {
        return vmm_be32_to_cpu(val);
    }
}

/**
 * @brief 按指定字节序把 32 位主机值转换为设备值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 主机字节序下的 32 位值
 * @return 设备字节序下的 32 位值
 */
static inline uint32_t __cpu_to_virtio32(bool little_endian, uint32_t val)
{
    if (little_endian) {
        return vmm_cpu_to_le32(val);
    } else {
        return vmm_cpu_to_be32(val);
    }
}

/**
 * @brief 按指定字节序把 64 位设备值转换为主机值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 设备字节序下的 64 位原始值
 * @return 主机字节序下的 64 位值
 */
static inline uint64_t __virtio64_to_cpu(bool little_endian, uint64_t val)
{
    if (little_endian) {
        return vmm_le64_to_cpu(val);
    } else {
        return vmm_be64_to_cpu(val);
    }
}

/**
 * @brief 按指定字节序把 64 位主机值转换为设备值
 *
 * @param[in] little_endian 非零表示设备侧为小端，零表示大端
 * @param[in] val 主机字节序下的 64 位值
 * @return 设备字节序下的 64 位值
 */
static inline uint64_t __cpu_to_virtio64(bool little_endian, uint64_t val)
{
    if (little_endian) {
        return vmm_cpu_to_le64(val);
    } else {
        return vmm_cpu_to_be64(val);
    }
}

/**
 * @brief 判定设备使用的字节序是否为小端
 *
 * @details 只要协商到 VirtIO 1.0 特性即按小端处理（规范要求），
 *          否则退回 legacy 判定结果，也就是跟随主机字节序。
 *
 * @param[in] vdev 目标设备
 * @return 设备侧为小端时返回 TRUE，否则返回 FALSE
 */
static inline bool virtio_host_is_little_endian(struct virtio_host_device *vdev)
{
    return virtio_host_has_feature(vdev, VMM_VIRTIO_F_VERSION_1) || virtio_host_legacy_is_little_endian();
}

/**
 * @brief 把设备的 16 位值按该设备字节序转换为主机值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 设备字节序下的 16 位原始值
 * @return 主机字节序下的 16 位值
 */
static inline uint16_t virtio16_to_cpu(struct virtio_host_device *vdev, uint16_t val)
{
    return __virtio16_to_cpu(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 把 16 位主机值按该设备字节序转换为设备值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 主机字节序下的 16 位值
 * @return 设备字节序下的 16 位值
 */
static inline uint16_t cpu_to_virtio16(struct virtio_host_device *vdev, uint16_t val)
{
    return __cpu_to_virtio16(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 把设备的 32 位值按该设备字节序转换为主机值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 设备字节序下的 32 位原始值
 * @return 主机字节序下的 32 位值
 */
static inline uint32_t virtio32_to_cpu(struct virtio_host_device *vdev, uint32_t val)
{
    return __virtio32_to_cpu(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 把 32 位主机值按该设备字节序转换为设备值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 主机字节序下的 32 位值
 * @return 设备字节序下的 32 位值
 */
static inline uint32_t cpu_to_virtio32(struct virtio_host_device *vdev, uint32_t val)
{
    return __cpu_to_virtio32(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 把设备的 64 位值按该设备字节序转换为主机值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 设备字节序下的 64 位原始值
 * @return 主机字节序下的 64 位值
 */
static inline uint64_t virtio64_to_cpu(struct virtio_host_device *vdev, uint64_t val)
{
    return __virtio64_to_cpu(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 把 64 位主机值按该设备字节序转换为设备值
 *
 * @param[in] vdev 目标设备，用于判定字节序
 * @param[in] val 主机字节序下的 64 位值
 * @return 设备字节序下的 64 位值
 */
static inline uint64_t cpu_to_virtio64(struct virtio_host_device *vdev, uint64_t val)
{
    return __cpu_to_virtio64(virtio_host_is_little_endian(vdev), val);
}

/**
 * @brief 按目标变量宽度读取设备配置空间中的一个字段
 *
 * @details 以 sizeof 取 ptr 所指对象的大小，分派到 virtio_cread8/16/32/64
 *          读取 structname 中 member 的偏移处，再把结果赋回 ptr 所指
 *          对象；宽度不在 1、2、4、8 之内时以 BUG 终止。
 *
 * @note 字段偏移由 offsetof 计算，宏本身不校验该偏移是否越过设备的
 *       实际配置空间长度。属代码现状，本批仅登记不改。
 */
#define virtio_cread(vdev, structname, member, ptr)                                                                                                  \
    do {                                                                                                                                             \
        switch (sizeof(*ptr)) {                                                                                                                      \
            case 1:                                                                                                                                  \
                *(ptr) = virtio_cread8(vdev, offsetof(structname, member));                                                                          \
                break;                                                                                                                               \
            case 2:                                                                                                                                  \
                *(ptr) = virtio_cread16(vdev, offsetof(structname, member));                                                                         \
                break;                                                                                                                               \
            case 4:                                                                                                                                  \
                *(ptr) = virtio_cread32(vdev, offsetof(structname, member));                                                                         \
                break;                                                                                                                               \
            case 8:                                                                                                                                  \
                *(ptr) = virtio_cread64(vdev, offsetof(structname, member));                                                                         \
                break;                                                                                                                               \
            default:                                                                                                                                 \
                BUG();                                                                                                                               \
        }                                                                                                                                            \
    } while (0)

/**
 * @brief 条件性地读取配置字段：仅当设备具备指定特性时才读
 *
 * @details 先用 virtio_host_has_feature() 判断特性位，未具备时把局部
 *          结果置为 VMM_ERR_NOENT 并保持 ptr 不被写入；具备时才展开
 *          virtio_cread 读取。返回语句表达式的值。
 */
#define virtio_cread_feature(vdev, fbit, structname, member, ptr)                                                                                    \
    ({                                                                                                                                               \
        int _r = VMM_OK;                                                                                                                             \
        if (!virtio_host_has_feature(vdev, fbit))                                                                                                    \
            _r = VMM_ERR_NOENT;                                                                                                                      \
        else                                                                                                                                         \
            virtio_cread((vdev), structname, member, ptr);                                                                                           \
        _r;                                                                                                                                          \
    })

/**
 * @brief 按源变量宽度写入设备配置空间中的一个字段
 *
 * @details 以 sizeof 取 ptr 所指对象的大小，分派到 virtio_cwrite8/16/32/64
 *          把该值写到 structname 中 member 的偏移处；宽度不在 1、2、4、
 *          8 之内时以 BUG 终止。
 *
 * @note 与读取宏一样不校验字段偏移是否越过设备实际配置空间长度。
 *       属代码现状，本批仅登记不改。
 */
#define virtio_cwrite(vdev, structname, member, ptr)                                                                                                 \
    do {                                                                                                                                             \
        switch (sizeof(*ptr)) {                                                                                                                      \
            case 1:                                                                                                                                  \
                virtio_cwrite8(vdev, offsetof(structname, member), *(ptr));                                                                          \
                break;                                                                                                                               \
            case 2:                                                                                                                                  \
                virtio_cwrite16(vdev, offsetof(structname, member), *(ptr));                                                                         \
                break;                                                                                                                               \
            case 4:                                                                                                                                  \
                virtio_cwrite32(vdev, offsetof(structname, member), *(ptr));                                                                         \
                break;                                                                                                                               \
            case 8:                                                                                                                                  \
                virtio_cwrite64(vdev, offsetof(structname, member), *(ptr));                                                                         \
                break;                                                                                                                               \
            default:                                                                                                                                 \
                BUG();                                                                                                                               \
        }                                                                                                                                            \
    } while (0)

/**
 * @brief 以配置代号重试的方式连续读取多个字段
 *
 * @details 先取（或伪造）配置代号，然后按 bytes 为步长逐段调用配置
 *          操作表的 get 读满 count 段，再取一次代号；若期间设备改写
 *          了配置（代号变化）则整体重读，从而避免读到新旧混合的值。
 *          传输层未提供 generation 回调时代号恒为 0，等于不做一致性
 *          校验。
 *
 * @note 读取期间未持有 config_lock，也不做总长度校验；若设备持续
 *       改写配置代号，do-while 循环可能反复重读而不退出。循环计数
 *       变量为 int 而与 size_t 的段数比较。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 首个字段的配置空间偏移
 * @param[out] buf 接收数据的缓冲区，容量须不小于 count 乘 bytes
 * @param[in] count 读取的字段个数
 * @param[in] bytes 每个字段的字节数
 */
static inline void __virtio_cread_many(struct virtio_host_device *vdev, uint32_t offset, void *buf, size_t count, size_t bytes)
{
    uint32_t old, gen = vdev->config->generation ? vdev->config->generation(vdev) : 0;
    int      i;

    do {
        old = gen;

        for (i = 0; i < count; i++) {
            vdev->config->get(vdev, offset + bytes * i, buf + i * bytes, bytes);
        }

        gen = vdev->config->generation ? vdev->config->generation(vdev) : 0;
    } while (gen != old);
}

/**
 * @brief 按字节一致性读取配置空间中的一段原始数据
 *
 * @details 以 bytes 为 1 调用 __virtio_cread_many()，把 len 个单字节
 *          字段连续读入 buf，因此不做任何字节序转换。
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 起始配置空间偏移
 * @param[out] buf 接收数据的缓冲区，容量须不小于 len
 * @param[in] len 读取的字节数
 */
static inline void virtio_cread_bytes(struct virtio_host_device *vdev, uint32_t offset, void *buf, size_t len)
{
    __virtio_cread_many(vdev, offset, buf, len, 1);
}

/**
 * @brief 读取一个 8 位配置字段
 *
 * @details 8 位无字节序含义，故直接返回配置操作表读到的原始值，
 *          不经过虚拟设备转换接口。
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @return 读到的 8 位值
 */
static inline uint8_t virtio_cread8(struct virtio_host_device *vdev, uint32_t offset)
{
    uint8_t ret;
    vdev->config->get(vdev, offset, &ret, sizeof(ret));
    return ret;
}

/**
 * @brief 写入一个 8 位配置字段
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @param[in] val 待写入的 8 位值
 */
static inline void virtio_cwrite8(struct virtio_host_device *vdev, uint32_t offset, uint8_t val)
{
    vdev->config->set(vdev, offset, &val, sizeof(val));
}

/**
 * @brief 读取一个 16 位配置字段并转换为主机字节序
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @return 主机字节序下的 16 位值
 */
static inline uint16_t virtio_cread16(struct virtio_host_device *vdev, uint32_t offset)
{
    uint16_t ret;
    vdev->config->get(vdev, offset, &ret, sizeof(ret));
    return virtio16_to_cpu(vdev, ret);
}

/**
 * @brief 按设备字节序写入一个 16 位配置字段
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @param[in] val 主机字节序下的 16 位值，内部先转为设备字节序
 */
static inline void virtio_cwrite16(struct virtio_host_device *vdev, uint32_t offset, uint16_t val)
{
    val = cpu_to_virtio16(vdev, val);
    vdev->config->set(vdev, offset, &val, sizeof(val));
}

/**
 * @brief 读取一个 32 位配置字段并转换为主机字节序
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @return 主机字节序下的 32 位值
 */
static inline uint32_t virtio_cread32(struct virtio_host_device *vdev, uint32_t offset)
{
    uint32_t ret;
    vdev->config->get(vdev, offset, &ret, sizeof(ret));
    return virtio32_to_cpu(vdev, ret);
}

/**
 * @brief 按设备字节序写入一个 32 位配置字段
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @param[in] val 主机字节序下的 32 位值，内部先转为设备字节序
 */
static inline void virtio_cwrite32(struct virtio_host_device *vdev, uint32_t offset, uint32_t val)
{
    val = cpu_to_virtio32(vdev, val);
    vdev->config->set(vdev, offset, &val, sizeof(val));
}

/**
 * @brief 读取一个 64 位配置字段并转换为主机字节序
 *
 * @details 借用 __virtio_cread_many() 的配置代号重试机制读取单段
 *          8 字节数据，以避免在设备改写配置时读到新旧混合的值。
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @return 主机字节序下的 64 位值
 */
static inline uint64_t virtio_cread64(struct virtio_host_device *vdev, uint32_t offset)
{
    uint64_t ret;
    __virtio_cread_many(vdev, offset, &ret, 1, sizeof(ret));
    return virtio64_to_cpu(vdev, ret);
}

/**
 * @brief 按设备字节序写入一个 64 位配置字段
 *
 * @details 与 64 位读取不同，写入直接走配置操作表的 set，没有配置
 *          代号保护，因此 64 位写入是否原子完全取决于传输层实现。
 *
 * @param[in] vdev 目标设备
 * @param[in] offset 配置空间偏移
 * @param[in] val 主机字节序下的 64 位值，内部先转为设备字节序
 */
static inline void virtio_cwrite64(struct virtio_host_device *vdev, uint32_t offset, uint64_t val)
{
    val = cpu_to_virtio64(vdev, val);
    vdev->config->set(vdev, offset, &val, sizeof(val));
}

/**
 * @brief 批量查找并实例化设备的队列
 *
 * @details 对配置操作表 find_vqs 成员的薄封装，参数原样转发，
 *          队列的创建、中断绑定等实际工作由传输层完成。
 *
 * @note 未检查 config 或 find_vqs 是否为空，也未校验 nvqs 与两个
 *       数组的长度匹配关系。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备
 * @param[in] nvqs 需要查找的队列条数
 * @param[out] vqs 容量为 nvqs 的指针数组，成功时填入新建队列
 * @param[in] cbs 逐队列的中断回调数组，不需要回调的位置填 NULL
 * @param[in] names 逐队列的名字数组，仅用于调试输出，可为 NULL 项
 * @return 传输层返回的错误码，0 表示成功
 */
static inline int virtio_host_find_vqs(
    struct virtio_host_device *vdev, unsigned nvqs, struct virtio_host_queue **vqs, virtio_host_queue_callback_t *cbs, char **names)
{
    return vdev->config->find_vqs(vdev, nvqs, vqs, cbs, names);
}

/**
 * @brief 释放设备经查找得到的全部队列
 *
 * @details 对配置操作表 del_vqs 成员的薄封装，用于探针失败回退和
 *          驱动移除路径。
 *
 * @note 未检查 config 或 del_vqs 是否为空。属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 目标设备
 */
static inline void virtio_host_del_vqs(struct virtio_host_device *vdev)
{
    vdev->config->del_vqs(vdev);
}

/**
 * @brief 过滤掉属于传输层实现的特性位
 *
 * @details 在读取设备特性后调用，清除环形队列、事件索引、间接描述符、
 *          单缓冲等由传输层而非驱动消费的特性，避免驱动误协商。
 *
 * @param[in,out] vdev 目标设备，其 features 掩码被就地修改
 */
void virtio_host_transport_features(struct virtio_host_device *vdev);

/**
 * @brief 把设备配置变更通知上报给驱动
 *
 * @details 由传输层的中断或轮询路径调用。若设备当前未使能配置通知，
 *          仅挂起 pending 标记；否则转调驱动注册的 config_changed
 *          回调。
 *
 * @param[in] vdev 发生配置变更的设备
 */
void virtio_host_config_changed(struct virtio_host_device *vdev);

/**
 * @brief 注册并添加一个新的 VirtIO 主机侧设备
 *
 * @details 为设备分配全局编号、绑定配置操作表、初始化配置锁与队列
 *          链表，并把它加入 Xvisor 设备模型，随后由总线尝试匹配驱动。
 *
 * @param[in,out] vdev 待添加的设备对象
 * @param[in] config 传输层提供的配置操作表，其 get、set 必须非空
 * @param[in] parent 设备模型中的父设备，可为 NULL
 * @return 成功返回 VMM_OK，负值表示错误（如编号分配失败）
 */
int virtio_host_add_device(struct virtio_host_device *vdev, const struct virtio_host_config_ops *config, vmm_device_t *parent);

/**
 * @brief 从设备模型中移除一个 VirtIO 主机侧设备
 *
 * @details 先释放设备编号，再把设备与其已匹配驱动解除绑定。调用前
 *          传输层应已完成队列与资源的释放。
 *
 * @param[in] vdev 待移除的设备
 */
void virtio_host_remove_device(struct virtio_host_device *vdev);

/**
 * @brief 注册一个 VirtIO 主机侧驱动
 *
 * @details 把驱动内嵌的 vmm_driver_t 挂到 virtio_host 总线上，并对
 *          当前已存在的设备逐个尝试匹配与探针。
 *
 * @param[in] vdrv 待注册的驱动对象
 * @return 成功返回 VMM_OK，负值表示错误
 */
int virtio_host_register_driver(struct virtio_host_driver *vdrv);

/**
 * @brief 注销一个 VirtIO 主机侧驱动
 *
 * @details 把驱动从总线摘除，并对所有由它持有的设备执行移除回调。
 *
 * @param[in] vdrv 待注销的驱动对象
 */
void virtio_host_unregister_driver(struct virtio_host_driver *vdrv);

#endif /* __VIRTIO_HOST_H_ */
