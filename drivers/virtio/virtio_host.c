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
 * @file virtio_host.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 主机侧设备驱动框架
 *
 * @details 本文件是 Xvisor 主机侧（host side）VirtIO 驱动框架的核心，
 *          负责以下工作：
 *          1）设备与驱动管理——把总线名为 virtio_host 的虚拟总线接入
 *             Xvisor 设备驱动模型，提供设备注册/注销、驱动注册/注销，
 *             以及总线侧的 match、probe、remove 回调；设备索引由
 *             IDA 分配器统一分配，设备名形如 virtio0、virtio1。
 *          2）特性协商——probe 时读取设备特性、与驱动特性表（含
 *             legacy 特性表）求交集，保留传输层特性位后调用
 *             finalize_features，并按 VirtIO 1.0 要求检查 FEATURES_OK
 *             是否被设备接受。
 *          3）vring 队列管理——创建/销毁队列、维护描述符空闲链、
 *             填写可用环、回收已用环、kick/notify 拆分与
 *             avail_event/used_event 事件索引优化，以及 vring 内存
 *             （DMA 堆或页池）的申请与释放。
 *          4）中断与配置变更通知——virtio_host_queue_interrupt() 供
 *             传输层（如 drivers/virtio/virtio_host_mmio.c）作为 IRQ
 *             处理入口，转调队列 callback；virtio_host_config_changed()
 *             在 config_lock 保护下把配置变更上报驱动，通知未使能时
 *             先挂起为 pending，待 probe 结束后补发。
 *          数据路径的缓冲区地址转换按设备是否声明平台 IOMMU 特性在
 *          DMA API 与主机虚拟/物理地址直接转换之间切换。本文件不含
 *          任何传输层寄存器访问，也不使用队列级自旋锁：同一队列的
 *          入队、出队、kick 必须由调用方串行执行。
 *
 * The source has been largely adapted from Linux
 * drivers/virtio/virtio.c
 * drivers/virtio/virtio_ring.c
 *
 * The original code is licensed under the GPL.
 */

#include <drv/virtio_host.h>
#include <libs/idr.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_page_pool.h>

#undef DEBUG

/* 调试输出宏：DEBUG 打开时经 vmm_printf 打印，否则编译为空 */
#ifdef DEBUG
#define DPRINTF(...) vmm_printf(__VA_ARGS__)
#else
#define DPRINTF(...)
#endif

/**
 * @brief 记录队列协议错误并把队列标记为已损坏
 *
 * @details 以设备名 + 队列名为前缀输出一条错误日志，随后置
 *          `vq->broken` 为 TRUE。此后该队列的入队、出队、notify
 *          路径都会因 broken 检查直接失败，避免继续读写一个
 *          布局已不可信的 vring。
 */
#define BAD_RING(vq, fmt, args...)                                                                                                                   \
    do {                                                                                                                                             \
        vmm_lerror(vq->vdev->dev.name, "%s: " fmt, (vq)->name, ##args);                                                                              \
        (vq)->broken = TRUE;                                                                                                                         \
    } while (0)

/** @name 模块元信息与出入口声明
 * @{
 */
#define MODULE_DESC      "VirtIO Host Framework"       /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"                 /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                        /**< 模块许可证 */
#define MODULE_IPRIORITY VIRTIO_HOST_IPRIORITY         /**< 初始化优先级（须早于使用本框架的驱动） */
#define MODULE_INIT      virtio_host_init              /**< 模块初始化函数 */
#define MODULE_EXIT      virtio_host_exit              /**< 模块退出函数 */
/**@}*/

/** @brief 设备索引分配器，为每个主机侧 VirtIO 设备分配唯一编号 */
static DEFINE_IDA(virtio_index_ida);

/* ========== VirtIO 主机侧队列接口 ========== */

/*
 * VirtIO 的屏障语义很微妙。不支持 SMP 的 VirtIO 客户机不能假定自己
 * 运行在不支持 SMP 的主机上，因此它们必须按真实屏障来使用。不支持
 * SMP 的 VirtIO 主机本可以省略屏障，但有人在关心这一点吗？
 *
 * 对于 SMP 下的 virtio-pci，我们不需要把访问顺序对齐到宽松内存 I/O
 * 窗口之外的 MMIO 访问，所以 virt_mb() 之类的屏障已经足够。
 *
 * 而用 VirtIO 与真实设备（例如异构 CPU）通信时，我们需要真正的屏障。
 * 理论上两种 VirtIO 可能同时存在，因此这是一个运行期决定，而该分支
 * 代价其实很低。
 *
 * 本实现不区分强弱屏障：无论 weak_barriers 取值如何，一律执行架构
 * 全屏障，以保证与真实设备共享内存时的顺序正确性。
 */

/**
 * @brief 执行一次内存全屏障
 *
 * @details 用于保证“向可用环写入的数据”先于“检查事件索引/读取对端
 *          状态”可见，典型调用点是 virtio_host_queue_kick_prepare()。
 *          屏障强度不参与决策，始终调用 arch_mb()。
 *
 * @param weak_barriers 是否允许使用弱屏障；当前未使用
 */
static inline void virtio_mb(bool weak_barriers)
{
    arch_mb();
}

/**
 * @brief 执行一次读内存屏障
 *
 * @details 在读取对端（设备侧）发布的已用环内容之前调用，确保描述符
 *          与已用环表项的读序不会被乱序执行提前。
 *
 * @param weak_barriers 是否允许使用弱屏障；当前未使用
 */
static inline void virtio_rmb(bool weak_barriers)
{
    arch_rmb();
}

/**
 * @brief 执行一次写内存屏障
 *
 * @details 在填完描述符链和可用环表项之后、递增可用环 idx 之前调用，
 *          保证对端只有在 idx 可见时才能看到完整的描述符内容。
 *
 * @param weak_barriers 是否允许使用弱屏障；当前未使用
 */
static inline void virtio_wmb(bool weak_barriers)
{
    arch_wmb();
}

/**
 * @brief 写入一个 16 位值并保证其之前的写先于后续读可见
 *
 * @details 先做 `*p = v` 赋值，再执行 arch_mb()。写入本身是普通赋值，
 *          不具原子性；调用方需保证同一队列的 used_event 只有驱动
 *          一个写者（本框架的调用约定即如此）。
 *          实际使用点是 virtio_host_queue_get_buf() 回填 used_event。
 *
 * @param weak_barriers 是否允许使用弱屏障；当前未使用
 * @param[in,out] p 待写入的 16 位目标（设备字节序）
 * @param[in] v 要写入的值（已转换为设备字节序）
 */
static inline void virtio_store_mb(bool weak_barriers, uint16_t *p, uint16_t v)
{
    *p = v;
    arch_mb();
}

/*
 * 现代 VirtIO 设备用特性位说明它们是否需要一个绕过 IOMMU 的
 * quirk。若没有该特性，就直接使用 DMA API。
 *
 * 若有该特性，VirtIO 与 DMA API 之间的关系就比较混乱。
 *
 * 在大多数带 VirtIO 的系统上，物理地址与总线地址一致，用不用
 * DMA API 差别不大。
 *
 * 在某些系统上（包括 Xen，以及任何通过物理 IOMMU 访问 VirtIO
 * 物理设备的系统），必须使用 DMA API，否则 VirtIO 的 DMA 根本
 * 无法工作。
 *
 * 在另一些系统上（包括 SPARC 与 PPC64），virtio-pci 设备虽然被
 * 枚举成仿佛位于 IOMMU 之后，但 VirtIO 主机会忽略该 IOMMU，因此
 * 我们要么假装 IOMMU 不存在，要么把所有地址映射成恒等映射。
 *
 * 目前保持历史行为并绕过 DMA API。
 *
 * TODO: 安装一份逐设备的 DMA ops 结构，综合考虑上述各种 quirk
 *       做出正确选择，并在数据路径上无条件使用 DMA API。
 */

/**
 * @brief 判断当前设备的数据路径是否应走 DMA API
 *
 * @details 判据是设备是否声明平台 IOMMU 特性：
 *          virtio_host_has_iommu_quirk() 的返回值含义是“特性位
 *          VMM_VIRTIO_F_IOMMU_PLATFORM 未置位”（该特性位为反极性
 *          设计，以兼容旧系统），故本函数等价于设备置位了
 *          IOMMU_PLATFORM 特性时返回 TRUE，其余情况一律返回 FALSE。
 *          返回 TRUE 时缓冲区经 vmm_dma_map()/vmm_dma_unmap() 映射，
 *          队列内存来自主机 DMA 堆；返回 FALSE 时只做主机虚拟地址
 *          到物理地址的直接转换，队列内存来自页池。
 *
 * @param[in] vdev 待判定的主机侧 VirtIO 设备
 * @return TRUE 表示使用 DMA API；FALSE 表示绕过 DMA API 直接做地址转换
 */
static bool virtio_use_dma_api(struct virtio_host_device *vdev)
{
    if (!virtio_host_has_iommu_quirk(vdev)) {
        return TRUE;
    }

    /* Otherwise, we are left to guess. */

    return FALSE;
}

/**
 * @brief 把单个 IO 向量映射成对端可用的物理地址
 *
 * @details 分两条路径：设备不使用 DMA API 时，直接调用
 *          vmm_host_virtualAddr_to_physicalAddr() 做主机虚拟地址到
 *          物理地址的转换，转换失败由 BUG_ON() 死机；使用 DMA API 时，
 *          调用 vmm_dma_map() 按方向同步缓存并返回 DMA 物理地址。
 *          返回地址随后被写入描述符的 addr 字段（设备字节序）。
 *
 * @param[in] vq 队列，仅用于取得父设备并判定是否走 DMA API
 * @param[in] iv 待映射的 IO 向量（缓冲区指针与长度）
 * @param[in] direction 传输方向；输出缓冲区为 DMA_TO_DEVICE，
 *                       输入缓冲区为 DMA_FROM_DEVICE
 * @return 缓冲区的物理（DMA）地址；转换失败不返回错误码而是触发 BUG_ON()
 */
static physical_addr_t virtio_map_one(const struct virtio_host_queue *vq, struct virtio_host_iovec *iv, enum vmm_dma_direction direction)
{
    int             rc;
    physical_addr_t pa;

    if (!virtio_use_dma_api(vq->vdev)) {
        rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)iv->buf, &pa);
        BUG_ON(rc);
        return pa;
    }

    return vmm_dma_map((virtual_addr_t)iv->buf, (virtual_size_t)iv->buf_len, direction);
}

/**
 * @brief 解除单个描述符所占缓冲区的映射
 *
 * @details 设备不使用 DMA API 时直接返回（此时未建立任何映射）。
 *          否则按设备字节序读出描述符的 flags、addr、len，用 WRITE
 *          位反推当初的映射方向：置位表示设备会写该缓冲区，按
 *          DMA_FROM_DEVICE 解除映射；未置位则按 DMA_TO_DEVICE。
 *          调用点为 detach_buf()，逐个描述符回收。
 *
 * @param[in] vq 队列，仅用于取得父设备并判定是否走 DMA API
 * @param[in] desc 待解除映射的描述符（内容仍为设备字节序）
 */
static void virtio_unmap_one(const struct virtio_host_queue *vq, struct vmm_vring_desc *desc)
{
    uint16_t flags;

    if (!virtio_use_dma_api(vq->vdev)) {
        return;
    }

    flags = virtio16_to_cpu(vq->vdev, desc->flags);

    vmm_dma_unmap(
        virtio64_to_cpu(vq->vdev, desc->addr), virtio32_to_cpu(vq->vdev, desc->len),
        (flags & VMM_VRING_DESC_F_WRITE) ? DMA_FROM_DEVICE : DMA_TO_DEVICE);
}

/**
 * @brief 打印队列 vring 的当前状态，用于调试
 *
 * @details 依次输出三段信息：描述符表物理地址；可用环的物理地址、
 *          flags、idx 以及紧跟在 `avail->ring[num]` 之后的那个 16 位
 *          字段（协商 VMM_VIRTIO_RING_F_EVENT_IDX 时即 used_event，
 *          未协商时属于对齐填充区，值无意义）；已用环的物理地址、
 *          flags、idx 以及 `used->ring[num]` 之后的 16 位字段
 *          （对应 avail_event）。所有字段先经 virtio16_to_cpu()
 *          转换为主机字节序。不加锁，也不检查 broken。
 *
 * @param[in] vq 待打印的主机侧 VirtIO 队列
 */
void virtio_host_queue_dump_vring(struct virtio_host_queue *vq)
{
    uint16_t     *last_idx;
    vmm_device_t *dev = &vq->vdev->dev;

    vmm_linfo(dev->name, "desc=0x%" PRIPADDR "\n", vq->vring.desc_pa);
    last_idx = (uint16_t *)&vq->vring.avail->ring[vq->vring.num];
    vmm_linfo(
        dev->name,
        "avail=0x%" PRIPADDR " flags=0x%x "
        "idx=0x%x last_idx=0x%x\n",
        vq->vring.avail_pa, virtio16_to_cpu(vq->vdev, vq->vring.avail->flags), virtio16_to_cpu(vq->vdev, vq->vring.avail->idx),
        virtio16_to_cpu(vq->vdev, *last_idx));
    last_idx = (uint16_t *)&vq->vring.used->ring[vq->vring.num];
    vmm_linfo(
        dev->name,
        "used=0x%" PRIPADDR " flags=0x%x "
        "idx=0x%x last_idx=0x%x\n",
        vq->vring.used_pa, virtio16_to_cpu(vq->vdev, vq->vring.used->flags), virtio16_to_cpu(vq->vdev, vq->vring.used->idx),
        virtio16_to_cpu(vq->vdev, *last_idx));
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_dump_vring);

/**
 * @brief 把一组 IO 向量作为一条描述符链挂进可用环（入队核心）
 *
 * @details 执行流程：
 *          1）BUG_ON() 检查 data 非空；队列已 broken 时直接返回
 *             VMM_ERR_IO；BUG_ON() 检查 total_ivs 落在 1 到
 *             `vring.num` 之间。
 *          2）从 `vq->free_head` 取出空闲描述符链头作为 head，
 *             本次需要消耗 descs_used 等于 total_ivs 个描述符。
 *             空闲描述符不足时返回 VMM_ERR_NOSPC；为兼容历史行为，
 *             只要存在输出缓冲区就仍然先 notify 一次，促使对端尽快
 *             处理环中已有内容。
 *          3）前 out_ivs 个向量按 DMA_TO_DEVICE 映射，写 flags 为
 *             NEXT、addr、len，并沿 next 字段推进到下一个空闲描述符；
 *             紧接着的 in_ivs 个向量按 DMA_FROM_DEVICE 映射，flags
 *             额外置 WRITE 位。
 *          4）清掉链尾描述符的 NEXT 位，扣减 num_free，把 free_head
 *             更新为链尾之后的那个描述符，并把令牌 data 记入
 *             `desc_state[head]`。
 *          5）用 avail_idx_shadow 取模算出可用环写入位置，填入 head；
 *             执行 virtio_wmb() 后才递增影子计数并刷新
 *             `vring.avail->idx`，最后累加 num_added。
 *          6）num_added 累计到 65535（即 2 的 16 次方减 1）时可用环索引
 *             即将回绕，故主动调用 virtio_host_queue_kick() 兜底。
 *
 *          调用方负责与出队、kick 路径互斥（本函数无锁）；入队后必须
 *          再调用 kick，否则对端看不到新表项。
 *
 * @note 已协商的间接描述符特性只记录在 `vq->indirect` 中，本实现从不
 *       构建间接描述符表（函数内保留两处 TODO），因此大缓冲区无法
 *       合并成单个描述符。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vq 目标队列
 * @param[in] ivs 指向 IO 向量指针数组的数组，前 out_ivs 个为可读，
 *                 其后 in_ivs 个为可写
 * @param[in] total_ivs 本次要占用的描述符总数（等于 out_ivs 加 in_ivs）
 * @param[in] out_ivs 对端可读的向量个数
 * @param[in] in_ivs 对端可写的向量个数
 * @param[in] data 标识该缓冲区的令牌，出队时由
 *                  virtio_host_queue_get_buf() 原样取回
 * @return 成功返回 0；队列已损坏返回 VMM_ERR_IO；空闲描述符不足
 *         返回 VMM_ERR_NOSPC
 */
static int virtio_host_queue_add(
    struct virtio_host_queue *vq, struct virtio_host_iovec *ivs[], uint32_t total_ivs, uint32_t out_ivs, uint32_t in_ivs, void *data)
{
    struct virtio_host_iovec *iv;
    struct vmm_vring_desc    *desc;
    uint32_t                  i, n, avail, descs_used, prev = 0;
    int                       head;
    physical_addr_t           addr;

    BUG_ON(data == NULL);

    if (unlikely(vq->broken)) {
        return VMM_ERR_IO;
    }

    BUG_ON(total_ivs > vq->vring.num);
    BUG_ON(total_ivs == 0);

    head       = vq->free_head;

    /* TODO: If the host supports indirect descriptor tables,
     * and we have multiple buffers, then go indirect.
     * TODO: tune the threshold of using indirect descriptor tables
     */
    desc       = vq->vring.desc;
    i          = head;
    descs_used = total_ivs;

    if (vq->num_free < descs_used) {
        DPRINTF("Can't add buf len %i - avail = %i\n", descs_used, vq->num_free);

        /* FIXME: for historical reasons, we force a notify here if
         * there are outgoing parts to the buffer.  Presumably the
         * host should service the ring ASAP. */
        if (out_ivs) {
            vq->notify(vq);
        }

        return VMM_ERR_NOSPC;
    }

    /* Add output buffers to descriptors */
    for (n = 0; n < out_ivs; n++) {
        iv            = ivs[n];
        addr          = virtio_map_one(vq, iv, DMA_TO_DEVICE);
        desc[i].flags = cpu_to_virtio16(vq->vdev, VMM_VRING_DESC_F_NEXT);
        desc[i].addr  = cpu_to_virtio64(vq->vdev, addr);
        desc[i].len   = cpu_to_virtio32(vq->vdev, iv->buf_len);
        prev          = i;
        i             = virtio16_to_cpu(vq->vdev, desc[i].next);
    }

    /* Add input buffers to descriptors */
    for (; n < (out_ivs + in_ivs); n++) {
        iv            = ivs[n];
        addr          = virtio_map_one(vq, iv, DMA_FROM_DEVICE);
        desc[i].flags = cpu_to_virtio16(vq->vdev, VMM_VRING_DESC_F_NEXT | VMM_VRING_DESC_F_WRITE);
        desc[i].addr  = cpu_to_virtio64(vq->vdev, addr);
        desc[i].len   = cpu_to_virtio32(vq->vdev, iv->buf_len);
        prev          = i;
        i             = virtio16_to_cpu(vq->vdev, desc[i].next);
    }

    /* Last one doesn't continue. */
    desc[prev].flags &= cpu_to_virtio16(vq->vdev, ~VMM_VRING_DESC_F_NEXT);

    /* We're using some buffers from the free list. */
    vq->num_free -= descs_used;

    /* Update free pointer */
    vq->free_head                = i;

    /* Store token and indirect buffer state. */
    vq->desc_state[head].data    = data;

    /* Put entry in available array (but don't update avail->idx until they
     * do sync). */
    avail                        = vq->avail_idx_shadow & (vq->vring.num - 1);
    vq->vring.avail->ring[avail] = cpu_to_virtio16(vq->vdev, head);

    /* Descriptors and available array need to be set before we expose the
     * new available array entries. */
    virtio_wmb(vq->weak_barriers);
    vq->avail_idx_shadow++;
    vq->vring.avail->idx = cpu_to_virtio16(vq->vdev, vq->avail_idx_shadow);
    vq->num_added++;

    DPRINTF("Added buffer head %i to %p\n", head, vq);

    /* This is very unlikely, but theoretically possible.  Kick
     * just in case. */
    if (unlikely(vq->num_added == (1 << 16) - 1)) {
        virtio_host_queue_kick(vq);
    }

    return 0;
}

/**
 * @brief 一次提交“可读加可写”混合的 IO 向量组
 *
 * @details 纯转发封装：把 out_ivs 与 in_ivs 相加作为描述符总数，
 *          连同原样的方向划分交给 virtio_host_queue_add()。
 *          ivs 数组必须至少包含 out_ivs 加 in_ivs 个有效指针，
 *          前段全为输出、后段全为输入，不允许交错。
 *
 * @param[in,out] vq 目标队列
 * @param[in] ivs IO 向量指针数组
 * @param[in] out_ivs 对端可读的向量个数
 * @param[in] in_ivs 对端可写的向量个数（排在可读向量之后）
 * @param[in] data 标识该缓冲区的令牌
 * @return 透传 virtio_host_queue_add() 的结果：成功返回 0，
 *         队列已损坏返回 VMM_ERR_IO，描述符不足返回 VMM_ERR_NOSPC
 */
int virtio_host_queue_add_iovecs(struct virtio_host_queue *vq, struct virtio_host_iovec *ivs[], uint32_t out_ivs, uint32_t in_ivs, void *data)
{
    return virtio_host_queue_add(vq, ivs, out_ivs + in_ivs, out_ivs, in_ivs, data);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_add_iovecs);

/**
 * @brief 提交一段对端只读的缓冲区
 *
 * @details 取形参 iv 自身的地址当作 IO 向量指针数组传给
 *          virtio_host_queue_add()，方向划分固定为 1 个可读、0 个可写，
 *          描述符总数则用形参 num。因此只有 num 等于 1 时计数才正确。
 *          本仓库当前没有调用者（主机侧块设备驱动走
 *          virtio_host_queue_add_iovecs()），头文件的
 *          “num 为 iv 中的表项个数”这一描述与本实现不一致。
 *
 * @note num 大于 1 时只会使用 iv 这一个向量，但 num_free 按 num 扣减，
 *       空闲描述符链与剩余计数将出现偏差。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vq 目标队列
 * @param[in] iv 只读缓冲区的 IO 向量描述（缓冲区指针与长度）
 * @param[in] num 传给底层的描述符总数（当前实现只在等于 1 时自洽）
 * @param[in] data 标识该缓冲区的令牌
 * @return 透传 virtio_host_queue_add() 的结果：成功返回 0，
 *         队列已损坏返回 VMM_ERR_IO，描述符不足返回 VMM_ERR_NOSPC
 */
int virtio_host_queue_add_outbuf(struct virtio_host_queue *vq, struct virtio_host_iovec *iv, uint32_t num, void *data)
{
    return virtio_host_queue_add(vq, &iv, num, 1, 0, data);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_add_outbuf);

/**
 * @brief 提交一段对端可写的缓冲区
 *
 * @details 与 virtio_host_queue_add_outbuf() 同样取形参 iv 自身的地址
 *          当作 IO 向量指针数组，方向划分固定为 0 个可读、1 个可写，
 *          描述符总数用形参 num，故只有 num 等于 1 时计数才正确。
 *          缓冲区内容不要求预先清零：出队时读回的写入长度即为实际
 *          有效字节数。本仓库当前没有调用者。
 *
 * @note num 大于 1 时只会使用 iv 这一个向量，但 num_free 按 num 扣减，
 *       空闲描述符链与剩余计数将出现偏差。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vq 目标队列
 * @param[in] iv 可写缓冲区的 IO 向量描述（缓冲区指针与长度）
 * @param[in] num 传给底层的描述符总数（当前实现只在等于 1 时自洽）
 * @param[in] data 标识该缓冲区的令牌
 * @return 透传 virtio_host_queue_add() 的结果：成功返回 0，
 *         队列已损坏返回 VMM_ERR_IO，描述符不足返回 VMM_ERR_NOSPC
 */
int virtio_host_queue_add_inbuf(struct virtio_host_queue *vq, struct virtio_host_iovec *iv, uint32_t num, void *data)
{
    return virtio_host_queue_add(vq, &iv, num, 0, 1, data);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_add_inbuf);

/** @brief 读取已用环尾部的 avail_event 字段
 *
 * @details 该字段位于 `used->ring[num]` 之后，由设备写入，含义是
 *          “驱动把可用环 idx 推进到该值时需要通知设备”。宏以
 *          取地址再解引用的方式读出，值为设备字节序。
 */
#define virtio_avail_event(vr) (*(uint16_t *)&(vr)->used->ring[(vr)->num])

/**
 * @brief 判断本次入队后是否需要 kick 对端（kick 的前半段）
 *
 * @details 先执行 virtio_mb()，保证本线程写入的可用环表项在对端检查
 *          事件索引之前可见；随后由 avail_idx_shadow 与 num_added 反推
 *          本次批量添加前后的索引 old 与 new，并把 num_added 清零。
 *          是否需要通知分两种协商结果：
 *          1）协商了 VMM_VIRTIO_RING_F_EVENT_IDX（`vq->event` 为真）：
 *             用 vmm_vring_need_event() 判断 avail_event 是否落在
 *             old 到 new 的区间内。
 *          2）未协商事件索引：只要已用环 flags 没有置
 *             VMM_VRING_USED_F_NO_NOTIFY 位就都需要通知。
 *          本函数不检查 broken，会无条件清零 num_added，因此必须与
 *          virtio_host_queue_add() 串行调用。
 *
 * @param[in,out] vq 目标队列（更新 num_added）
 * @return 需要通知对端返回 TRUE，否则返回 FALSE
 */
bool virtio_host_queue_kick_prepare(struct virtio_host_queue *vq)
{
    uint16_t new, old;
    bool needs_kick;

    /* We need to expose available array entries before checking avail
     * event. */
    virtio_mb(vq->weak_barriers);

    old           = vq->avail_idx_shadow - vq->num_added;
    new           = vq->avail_idx_shadow;
    vq->num_added = 0;

    if (vq->event) {
        needs_kick = vmm_vring_need_event(virtio16_to_cpu(vq->vdev, virtio_avail_event(&vq->vring)), new, old);
    } else {
        needs_kick = !(vq->vring.used->flags & cpu_to_virtio16(vq->vdev, VMM_VRING_USED_F_NO_NOTIFY));
    }

    return needs_kick;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_kick_prepare);

/**
 * @brief 通知传输层“可用环有新内容”（kick 的后半段）
 *
 * @details 队列已 broken 时直接返回 FALSE，不再触碰对端。否则调用
 *          传输层注册的 `vq->notify()` 回调（例如 MMIO 传输写
 *          QueueNotify 寄存器）。回调返回 FALSE 表示通知失败，
 *          此时把队列标记为 broken 并返回 FALSE。
 *          本函数不需要与入队、出队路径互斥，可与
 *          virtio_host_queue_kick_prepare() 拆开在不同上下文调用。
 *
 * @param[in,out] vq 目标队列（失败时置 broken）
 * @return 通知成功返回 TRUE；队列已损坏或传输层通知失败返回 FALSE
 */
bool virtio_host_queue_notify(struct virtio_host_queue *vq)
{
    if (unlikely(vq->broken)) {
        return FALSE;
    }

    /* Prod other side to tell it about changes. */
    if (!vq->notify(vq)) {
        vq->broken = TRUE;
        return FALSE;
    }

    return TRUE;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_notify);

/**
 * @brief 判断是否需要通知对端并按需完成通知（kick 的完整流程）
 *
 * @details 先调用 virtio_host_queue_kick_prepare() 判断是否需要惊动
 *          对端；不需要时（例如设备已置 NO_NOTIFY 或事件索引未跨过）
 *          直接返回 TRUE，视为成功；需要时才调用
 *          virtio_host_queue_notify() 并透传其结果。
 *
 * @param[in,out] vq 目标队列
 * @return 无需通知或通知成功返回 TRUE；传输层通知失败返回 FALSE
 */
bool virtio_host_queue_kick(struct virtio_host_queue *vq)
{
    if (virtio_host_queue_kick_prepare(vq)) {
        return virtio_host_queue_notify(vq);
    }

    return TRUE;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_kick);

/**
 * @brief 把一条已处理完的描述符链摘除并放回空闲链
 *
 * @details 先把 `desc_state[head].data` 清空（令牌已由调用者取走），
 *          再沿 next 字段遍历整条链：每经过一个仍带 NEXT 位的描述符就
 *          解除其缓冲区映射并使 num_free 加一；循环停在链尾描述符上，
 *          对尾描述符同样解除映射，然后把尾部的 next 指向旧的
 *          `vq->free_head`，再把 free_head 改成 head，即整条链重新
 *          挂到空闲链头部，最后补计尾描述符这一次 num_free。
 *          NEXT 位用设备字节序的 nextflag 直接与描述符内容相与，
 *          因此比较无需先做字节序转换。
 *
 * @note 间接描述符表未实现，故此处保留上游的 TODO：链表若为间接表，
 *       本函数不会解除间接表自身的映射。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vq 目标队列
 * @param[in] head 待摘除的描述符链头索引
 */
static void detach_buf(struct virtio_host_queue *vq, uint32_t head)
{
    uint32_t i;
    uint16_t nextflag         = cpu_to_virtio16(vq->vdev, VMM_VRING_DESC_F_NEXT);

    /* Clear data ptr. */
    vq->desc_state[head].data = NULL;

    /* Put back on free list: unmap first-level descriptors and find end */
    i                         = head;

    while (vq->vring.desc[i].flags & nextflag) {
        virtio_unmap_one(vq, &vq->vring.desc[i]);
        i = virtio16_to_cpu(vq->vdev, vq->vring.desc[i].next);
        vq->num_free++;
    }

    virtio_unmap_one(vq, &vq->vring.desc[i]);
    vq->vring.desc[i].next = cpu_to_virtio16(vq->vdev, vq->free_head);
    vq->free_head          = head;

    /* Plus final descriptor */
    vq->num_free++;

    /* TODO: Free the indirect table, if any, now that it's unmapped. */
}

/**
 * @brief 无屏障地判断已用环是否有本驱动尚未消费的表项
 *
 * @details 只比较本地影子计数 `vq->last_used_idx` 与设备写入的
 *          `used->idx`（经 virtio16_to_cpu() 转换），不含任何内存屏障，
 *          也不检查 broken，因此只能作为“快速探测”使用：可见性由调用方
 *          负责——virtio_host_queue_have_buf() 会先加全屏障，而
 *          virtio_host_queue_interrupt() 与 virtio_host_queue_get_buf()
 *          分别依赖中断上下文的到达顺序和后续的 virtio_rmb()。
 *
 * @param[in] vq 待探测的队列
 * @return 存在未消费的已用表项返回 TRUE，否则返回 FALSE
 */
static inline bool more_used(const struct virtio_host_queue *vq)
{
    return vq->last_used_idx != virtio16_to_cpu(vq->vdev, vq->vring.used->idx);
}

/** @brief 取得可用环尾部的 used_event 字段左值
 *
 * @details 该字段紧跟在 `avail->ring[num]` 之后，由驱动写入，含义是
 *          “设备完成到该已用索引时才需要发中断”。宏返回的是数组元素
 *          本身（设备字节序），可直接作为可写左值传给
 *          virtio_store_mb()。
 */
#define virtio_used_event(vr) ((vr)->avail->ring[(vr)->num])

/**
 * @brief 从已用环取出下一个已完成缓冲区并返回其令牌
 *
 * @details 执行流程：
 *          1）队列已 broken 或 more_used() 判定无已完成表项时直接返回
 *             NULL，此时不写 `*len`，调用方不得使用该值。
 *          2）执行 virtio_rmb() 后才允许读取设备发布的已用环内容。
 *          3）用 `last_used_idx` 对队列长度取模得到已用环下标，读出
 *             表项的 id 与 len；id 经校验后用作 `desc_state[]` 下标，
 *             len 写入 `*len`（表示设备实际写入的字节数）。
 *          4）id 超出描述符范围，或 `desc_state[id].data` 为空（说明
 *             它不是某条链的头），都通过 BAD_RING() 记录错误并把队列
 *             置为 broken，随后返回 NULL。
 *          5）在 detach_buf() 清掉 data 之前先把令牌保存到 ret，
 *             摘链后递增 last_used_idx。
 *          6）若驱动并未设置 VMM_VRING_AVAIL_F_NO_INTERRUPT（检查的是
 *             影子值 avail_flags_shadow），则用 virtio_store_mb() 把
 *             新的 last_used_idx 写入 used_event 并保证写序，供设备
 *             决定下一次中断时机。
 *
 * @param[in,out] vq 目标队列（更新 last_used_idx、空闲链与 used_event）
 * @param[out] len 输出参数，写入设备实际写到该缓冲区里的字节数
 * @return 成功返回入队时提交的令牌 data；无可用缓冲区、队列已损坏
 *         或检测到坏环时返回 NULL
 */
void *virtio_host_queue_get_buf(struct virtio_host_queue *vq, uint32_t *len)
{
    void    *ret;
    uint32_t i;
    uint16_t last_used;

    if (unlikely(vq->broken)) {
        return NULL;
    }

    if (!more_used(vq)) {
        DPRINTF("No more buffers in queue\n");
        return NULL;
    }

    /* Only get used array entries after they have been exposed by host. */
    virtio_rmb(vq->weak_barriers);

    last_used = (vq->last_used_idx & (vq->vring.num - 1));
    i         = virtio32_to_cpu(vq->vdev, vq->vring.used->ring[last_used].id);
    *len      = virtio32_to_cpu(vq->vdev, vq->vring.used->ring[last_used].len);

    if (unlikely(i >= vq->vring.num)) {
        BAD_RING(vq, "id %u out of range\n", i);
        return NULL;
    }

    if (unlikely(!vq->desc_state[i].data)) {
        BAD_RING(vq, "id %u is not a head!\n", i);
        return NULL;
    }

    /* detach_buf clears data, so grab it now. */
    ret = vq->desc_state[i].data;
    detach_buf(vq, i);
    vq->last_used_idx++;

    /* If we expect an interrupt for the next entry, tell host
     * by writing event index and flush out the write before
     * the read in the next get_buf call. */
    if (!(vq->avail_flags_shadow & VMM_VRING_AVAIL_F_NO_INTERRUPT)) {
        virtio_store_mb(vq->weak_barriers, &virtio_used_event(&vq->vring), cpu_to_virtio16(vq->vdev, vq->last_used_idx));
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_get_buf);

/**
 * @brief 查询队列中是否还有待消费的已用缓冲区
 *
 * @details 先执行 virtio_mb() 取得对端写入的最新已用索引，再比较
 *          `last_used_idx` 与 `used->idx`。本函数不修改队列状态，
 *          不需要与入队、出队路径互斥。
 *
 * @param[in] vq 待查询的队列
 * @return 存在待消费的已用缓冲区返回 TRUE，否则返回 FALSE
 */
bool virtio_host_queue_have_buf(struct virtio_host_queue *vq)
{
    virtio_mb(vq->weak_barriers);
    return vq->last_used_idx != virtio16_to_cpu(vq->vdev, vq->vring.used->idx);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_have_buf);

/**
 * @brief VirtIO 队列中断处理入口（供传输层注册调用）
 *
 * @details 执行流程：先用 more_used() 探测已用环，若没有本队列的
 *          工作则打印调试信息并返回 VMM_IRQ_NONE（共享中断线上
 *          其他设备的处理者仍有机会被调用）；随后检查 broken，
 *          队列已损坏时直接返回 VMM_IRQ_HANDLED，避免再触发
 *          任何缓冲区回收；最后若注册了 callback 就调用它，
 *          由驱动在回调中用 virtio_host_queue_get_buf() 收割缓冲区。
 *          注意本函数的探测路径不含内存屏障：more_used() 直接读取
 *          `used->idx`，与上游 Linux 的 vring_interrupt() 行为一致，
 *          缓冲区内容的可见性由后续 virtio_host_queue_get_buf() 内的
 *          virtio_rmb() 保证。
 *          在硬中断上下文执行，且要求各队列的 callback 自行保证
 *          与出队路径的串行性。
 *
 * @param[in] irq 触发本次处理的 IRQ 号；当前未使用
 * @param[in] _vq 队列指针（由传输层作为 IRQ 私有数据传入）
 * @return 无本队列工作返回 VMM_IRQ_NONE；队列已损坏或已执行回调
 *         返回 VMM_IRQ_HANDLED
 */
vmm_irq_return_t virtio_host_queue_interrupt(int irq, void *_vq)
{
    struct virtio_host_queue *vq = _vq;

    if (!more_used(vq)) {
        DPRINTF("virtio_host_queue interrupt with no work for %p\n", vq);
        return VMM_IRQ_NONE;
    }

    if (unlikely(vq->broken)) {
        return VMM_IRQ_HANDLED;
    }

    DPRINTF("virtio_host_queue callback for %p (%p)\n", vq, vq->callback);

    if (vq->callback) {
        vq->callback(vq);
    }

    return VMM_IRQ_HANDLED;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_interrupt);

/**
 * @brief 在已分配好的 vring 内存上构造队列控制块（不申请内存）
 *
 * @details 一次分配 sizeof 控制块加 num 个描述符状态的柔性数组，
 *          分配失败返回 NULL。随后填写队列标识与链表头、拷贝队列名、
 *          绑定父设备与传输层的 notify、callback，并从设备特性位读取
 *          indirect 与 event 两个能力开关；把 broken、free_head、
 *          num_free（等于队列长度）、num_added、last_used_idx、
 *          avail_flags_shadow、avail_idx_shadow、vring_size、
 *          vring_dma_base 等影子状态全部初始化，并整体拷入 vring
 *          结构（按值传递，控制块持有独立副本）。
 *          然后把队列挂到 `vdev->vqs` 链表尾部。
 *          若未提供 callback，则给可用环影子 flags 置
 *          VMM_VRING_AVAIL_F_NO_INTERRUPT，并在未协商事件索引时立刻
 *          写回 avail->flags，告知设备本队列不需要中断。
 *          最后重建描述符空闲链：把 desc[0..num-2] 的 next 依次写成
 *          下一个下标（free_head 复位为 0），并清零 desc_state 数组。
 *
 * @note 队列名用 strncpy() 拷贝：当源串长度不小于目标数组大小时不会写入
 *       NUL 终止符；free_head 被重复赋值两次，末尾对 desc_state 的
 *       memset 与 vmm_zalloc() 的清零亦属重复操作；vdev->vqs 的挂链无锁，
 *       依赖设备级串行调用。属代码现状，本批仅登记不改。
 *
 * @param[in] index 队列在设备内的编号
 * @param[in] vring 已经初始化好的 vring 布局（按值拷入队列）
 * @param[in,out] vdev 队列所属的主机侧 VirtIO 设备
 * @param[in] weak_barriers 是否允许弱屏障；本实现仅记录该标志，
 *                           屏障函数不使用它
 * @param[in] notify 传输层提供的通知回调
 * @param[in] callback 驱动提供的收包回调，可为 NULL
 * @param[in] name 队列名，用于日志与调试
 * @return 成功返回新建队列指针；内存分配失败返回 NULL
 */
static struct virtio_host_queue *__virtio_host_new_queue(
    uint32_t index, struct vmm_vring vring, struct virtio_host_device *vdev, bool weak_barriers, virtio_host_queue_notify_t notify,
    virtio_host_queue_callback_t callback, const char *name)
{
    uint32_t                  i;
    struct virtio_host_queue *vq;

    vq = vmm_zalloc(sizeof(*vq) + vring.num * sizeof(struct virtio_host_desc_state));

    if (!vq) {
        return NULL;
    }

    vq->index = index;
    INIT_LIST_HEAD(&vq->head);
    strncpy(vq->name, name, sizeof(vq->name));
    vq->vdev               = vdev;
    vq->weak_barriers      = weak_barriers;
    vq->indirect           = virtio_host_has_feature(vdev, VMM_VIRTIO_RING_F_INDIRECT_DESC);
    vq->event              = virtio_host_has_feature(vdev, VMM_VIRTIO_RING_F_EVENT_IDX);
    vq->broken             = FALSE;
    vq->free_head          = 0;
    vq->num_free           = vring.num;
    vq->num_added          = 0;
    vq->last_used_idx      = 0;
    vq->avail_flags_shadow = 0;
    vq->avail_idx_shadow   = 0;
    vq->notify             = notify;
    vq->callback           = callback;
    vq->vring_size         = 0;
    vq->vring_dma_base     = 0;
    vq->vring              = vring;

    list_add_tail(&vq->head, &vdev->vqs);

    /* No callback?  Tell other side not to bother us. */
    if (!callback) {
        vq->avail_flags_shadow |= VMM_VRING_AVAIL_F_NO_INTERRUPT;

        if (!vq->event) {
            vq->vring.avail->flags = cpu_to_virtio16(vdev, vq->avail_flags_shadow);
        }
    }

    /* Put everything in free lists. */
    vq->free_head = 0;

    for (i = 0; i < vring.num - 1; i++) {
        vq->vring.desc[i].next = cpu_to_virtio16(vdev, i + 1);
    }

    memset(vq->desc_state, 0, vring.num * sizeof(struct virtio_host_desc_state));

    return vq;
}

/**
 * @brief 分配一块零初始化的 vring 内存并返回其物理地址
 *
 * @details 走 DMA API 时直接调用 vmm_dma_zalloc_phy()，由该接口同时
 *          完成清零与物理地址输出。不走 DMA API 时改用普通页池
 *          （VMM_PAGE_POOL_NORMAL）按 VMM_SIZE_TO_PAGE() 换算的页数
 *          分配，成功后手工 memset 清零，再用
 *          vmm_host_virtualAddr_to_physicalAddr() 取得物理地址写入
 *          `*dma_handle`；若转换失败则把已分配的页释放回页池并返回
 *          NULL。
 *
 * @note 页池分配返回 0（内存不足）时不写 `*dma_handle`，调用方只靠
 *       返回值判失败，故该输出参数在此路径上保持未初始化。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] vdev 申请方设备，用于判定是否走 DMA API
 * @param[in] size 需要的字节数
 * @param[out] dma_handle 输出这块内存对应的主机物理地址
 * @return 成功返回已清零的缓冲区虚拟地址；分配或地址转换失败返回 NULL
 */
static void *virtio_host_alloc_queue(struct virtio_host_device *vdev, size_t size, physical_addr_t *dma_handle)
{
    if (virtio_use_dma_api(vdev)) {
        return vmm_dma_zalloc_phy(size, dma_handle);
    } else {
        virtual_addr_t queue;

        queue = vmm_page_pool_alloc(VMM_PAGE_POOL_NORMAL, VMM_SIZE_TO_PAGE(size));

        if (queue) {
            int             rc;
            physical_addr_t queue_phys_addr;

            memset((void *)queue, 0, size);

            rc = vmm_host_virtualAddr_to_physicalAddr(queue, &queue_phys_addr);

            if (rc) {
                vmm_page_pool_free(VMM_PAGE_POOL_NORMAL, (virtual_addr_t)queue, VMM_SIZE_TO_PAGE(size));
                return NULL;
            }

            *dma_handle = queue_phys_addr;
        }

        return (void *)queue;
    }
}

/**
 * @brief 释放先前由 virtio_host_alloc_queue() 分配的 vring 内存
 *
 * @details 判定依据同样是该设备是否走 DMA API：走 DMA API 时用
 *          vmm_dma_free() 释放 DMA 堆内存；否则用
 *          vmm_page_pool_free() 按 VMM_SIZE_TO_PAGE() 换算的页数把
 *          虚拟地址归还给普通页池。两种路径都只释放内存本身，
 *          不解除队列内缓冲区的映射，也不操作设备寄存器。
 *
 * @param[in] vdev 内存的申请方设备，用于判定是否走 DMA API
 * @param[in] size 当初申请的字节数，用于换算页池归还的页数
 * @param[in] queue 待释放缓冲区虚拟地址（调用方传的是 vring 描述符表
 *                   起始地址，即分配时返回的同一指针）
 * @param[in] dma_handle 当初得到的物理地址；当前未使用
 */
static void virtio_host_free_queue(struct virtio_host_device *vdev, size_t size, void *queue, physical_addr_t dma_handle)
{
    if (virtio_use_dma_api(vdev)) {
        vmm_dma_free(queue);
    } else {
        vmm_page_pool_free(VMM_PAGE_POOL_NORMAL, (virtual_addr_t)queue, VMM_SIZE_TO_PAGE(size));
    }
}

/**
 * @brief 取得队列描述符表的主机物理地址
 *
 * @details 传输层用它把描述符表地址写入设备寄存器（MMIO 传输按页
 *          号或高低 32 位分段写入）。
 *
 * @param[in] vq 目标队列
 * @return 描述符表物理地址（vring.desc_pa）
 */
uint64_t virtio_host_queue_get_desc_addr(struct virtio_host_queue *vq)
{
    return vq->vring.desc_pa;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_get_desc_addr);

/**
 * @brief 取得队列已用环的主机物理地址
 *
 * @param[in] vq 目标队列
 * @return 已用环物理地址（vring.used_pa），供传输层写入设备寄存器
 */
uint64_t virtio_host_queue_get_used_addr(struct virtio_host_queue *vq)
{
    return vq->vring.used_pa;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_get_used_addr);

/**
 * @brief 取得队列可用环的主机物理地址
 *
 * @param[in] vq 目标队列
 * @return 可用环物理地址（vring.avail_pa），供传输层写入设备寄存器
 */
uint64_t virtio_host_queue_get_avail_addr(struct virtio_host_queue *vq)
{
    return vq->vring.avail_pa;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_get_avail_addr);

/**
 * @brief 取得队列的描述符个数（队列长度）
 *
 * @param[in] vq 目标队列
 * @return vring.num，即该队列可用的描述符槽位数量
 */
uint32_t virtio_host_queue_get_vring_size(struct virtio_host_queue *vq)
{
    return vq->vring.num;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_queue_get_vring_size);

/**
 * @brief 创建一个主机侧 VirtIO 队列并分配其 vring 内存
 *
 * @details 执行流程：先用“num 与 num 减一相与为零”判断 num 是否为
 *          2 的幂，不是则打印错误并返回 NULL；再按 vmm_vring_size()
 *          算出所需字节数并调用 virtio_host_alloc_queue() 取得零初始化
 *          内存及其物理地址；接着用 vmm_vring_init() 在同一块内存上
 *          铺出描述符表、可用环和按 vring_align 对齐的已用环；最后交给
 *          __virtio_host_new_queue() 构造控制块，构造失败时把刚分配的
 *          内存归还，成功则回填 vring_size 与 vring_dma_base 供后续
 *          销毁使用。
 *          队列被创建时已挂在 `vdev->vqs` 上，销毁需用
 *          virtio_host_destroy_queue()。
 *
 * @note num 为 0 时同样通过 2 的幂检查，会让 __virtio_host_new_queue()
 *       中的空闲链构造循环以“无符号减一”得到的巨大上界运行；调用方
 *       （MMIO 传输）自行排除了队列长度为 0 的情况。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] index 队列在设备内的编号
 * @param[in] num 队列长度（描述符个数），必须是 2 的幂
 * @param[in] vring_align 已用环的对齐字节数
 * @param[in,out] vdev 队列所属的主机侧 VirtIO 设备
 * @param[in] weak_barriers 是否允许弱屏障（本实现仅记录，不改变行为）
 * @param[in] notify 传输层提供的通知回调
 * @param[in] callback 驱动提供的收包回调，可为 NULL
 * @param[in] name 队列名（仅用于日志与调试）
 * @return 成功返回新建队列指针；队列长度非法、内存不足或控制块分配
 *         失败时返回 NULL
 */
struct virtio_host_queue *virtio_host_create_queue(
    uint32_t index, uint32_t num, uint32_t vring_align, struct virtio_host_device *vdev, bool weak_barriers, virtio_host_queue_notify_t notify,
    virtio_host_queue_callback_t callback, const char *name)
{
    struct virtio_host_queue *vq;
    void                     *queue = NULL;
    physical_addr_t           dma_addr;
    size_t                    queue_size_in_bytes;
    struct vmm_vring          vring;

    /* We assume num is a power of 2. */
    if (num & (num - 1)) {
        vmm_lerror(vdev->dev.name, "Bad virtio host queue length %u\n", num);
        return NULL;
    }

    /* Try to get a single page. You are my only hope! */
    queue = virtio_host_alloc_queue(vdev, vmm_vring_size(num, vring_align), &dma_addr);

    if (!queue) {
        return NULL;
    }

    queue_size_in_bytes = vmm_vring_size(num, vring_align);
    vmm_vring_init(&vring, num, queue, dma_addr, vring_align);

    vq = __virtio_host_new_queue(index, vring, vdev, weak_barriers, notify, callback, name);

    if (!vq) {
        virtio_host_free_queue(vdev, queue_size_in_bytes, queue, dma_addr);
        return NULL;
    }

    vq->vring_size     = queue_size_in_bytes;
    vq->vring_dma_base = dma_addr;

    return vq;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_create_queue);

/**
 * @brief 销毁队列并释放其 vring 内存与控制块
 *
 * @details 依次做三件事：用创建时记录的 vring_size 和描述符表起始
 *          地址调用 virtio_host_free_queue() 归还环内存（物理地址
 *          一并传入但当前实现不使用）；把队列从 `vdev->vqs` 链表摘除；
 *          最后 vmm_free() 释放控制块（含柔性数组 desc_state）。
 *          不解除设备寄存器中的队列配置，也不回收尚未处理的缓冲区，
 *          调用方必须在销毁前完成这些工作。
 *
 * @note 销毁前不检查 more_used()，仍在环中的令牌随控制块一起丢失，
 *       其缓冲区由调用方自行负责。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vq 待销毁的队列，返回后不可再使用
 */
void virtio_host_destroy_queue(struct virtio_host_queue *vq)
{
    virtio_host_free_queue(vq->vdev, vq->vring_size, vq->vring.desc, vq->vring_dma_base);
    list_del(&vq->head);
    vmm_free(vq);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_destroy_queue);

/* ========== VirtIO 主机侧设备驱动接口 ========== */

/**
 * @brief 向设备状态字节追加若干状态位
 *
 * @details 通过传输层的 config ops 先读回当前状态，与 s 按位或后再写回，
 *          即“读改写”而不是置位某个单一位。不加锁，也不校验 s 是否
 *          超出状态字节的位宽（形参是 unsigned，写入时被截断为 uint8_t）。
 *
 * @param[in,out] vdev 目标设备
 * @param[in] s 要追加的状态位（VMM_VIRTIO_CONFIG_S_* 的组合）
 */
static void add_status(struct virtio_host_device *vdev, unsigned s)
{
    vdev->config->set_status(vdev, vdev->config->get_status(vdev) | s);
}

/**
 * @brief 过滤传输层专用特性位（只保留本框架认识的位）
 *
 * @details 原注释意为“操作传输层专用特性位”。实现上遍历
 *          VMM_VIRTIO_TRANSPORT_F_START 到 VMM_VIRTIO_TRANSPORT_F_END
 *          区间（当前为 28 到 33）：间接描述符、事件索引、
 *          VirtIO 1.0、平台 IOMMU 这四位原样保留（对应 switch 分支仅
 *          break 不做处理），其余不认识的位在 `vdev->features` 中清掉，
 *          从而不会把它们交给 finalize_features 去协商。
 *          由传输层在自己的 finalize_features 实现里先调用（MMIO 传输即
 *          如此），随后才把特性写回设备；本文件的 probe 流程不重复过滤。
 *          无锁：特性位读写由调用方串行保证。
 *
 * @param[in,out] vdev 目标设备（features 中的传输层位可能被清除）
 */
void virtio_host_transport_features(struct virtio_host_device *vdev)
{
    uint32_t i;

    for (i = VMM_VIRTIO_TRANSPORT_F_START; i < VMM_VIRTIO_TRANSPORT_F_END; i++) {
        switch (i) {
            case VMM_VIRTIO_RING_F_INDIRECT_DESC:
                break;

            case VMM_VIRTIO_RING_F_EVENT_IDX:
                break;

            case VMM_VIRTIO_F_VERSION_1:
                break;

            case VMM_VIRTIO_F_IOMMU_PLATFORM:
                break;

            default:
                /* We don't understand this bit. */
                __virtio_host_clear_bit(vdev, i);
        }
    }
}

VMM_ERR_XPORT_SYMBOL(virtio_host_transport_features);

/**
 * @brief 配置变更处理的无锁内核（调用者必须已持有 config_lock）
 *
 * @details 由 `vdev->dev.driver` 反查出主机侧驱动。若通知尚未使能
 *          （config_enabled 为 FALSE，典型是 probe 还没走完），只把
 *          config_change_pending 置 TRUE 挂起；否则在驱动实现了
 *          config_changed 回调时立即调用它，回调参数是设备本身。
 *          驱动未实现回调时静默丢弃本次变更。
 *
 * @note 未绑定驱动时 `vdev->dev.driver` 为 NULL，container_of 反查得到
 *       的是非空的非法指针，故 `vdrv` 的非空判断形同虚设。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in,out] vdev 配置发生变化的设备
 */
static void __virtio_host_config_changed(struct virtio_host_device *vdev)
{
    struct virtio_host_driver *vdrv = to_virtio_host_driver(vdev->dev.driver);

    if (!vdev->config_enabled) {
        vdev->config_change_pending = TRUE;
    } else if (vdrv && vdrv->config_changed) {
        vdrv->config_changed(vdev);
    }
}

/**
 * @brief 把主机侧 VirtIO 设备的配置空间变更上报给驱动
 *
 * @details 传输层在中断服务程序里收到配置变更中断后调用（MMIO 传输即
 *          如此）。在 config_lock 上以保存并关闭中断的方式加自旋锁，
 *          调用无锁内核 __virtio_host_config_changed()，随后恢复中断
 *          并释放锁。因此驱动的 config_changed 回调可能在中断上下文
 *          执行，不得睡眠。
 *
 * @param[in,out] vdev 配置发生变化的设备（可能更新 pending 标志）
 */
void virtio_host_config_changed(struct virtio_host_device *vdev)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&vdev->config_lock, flags);
    __virtio_host_config_changed(vdev);
    vmm_spin_unlock_irq_restore(&vdev->config_lock, flags);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_config_changed);

/**
 * @brief 关闭配置变更通知（驱动卸载路径使用）
 *
 * @details 在 config_lock 保护下把 config_enabled 置 FALSE。此后
 *          virtio_host_config_changed() 只把变更记入
 *          config_change_pending，不会再调用驱动的回调，从而保证
 *          驱动 remove 期间不会重入驱动代码。不排队等待在途回调结束。
 *
 * @param[in,out] vdev 待关闭通知的设备
 */
static void virtio_host_config_disable(struct virtio_host_device *vdev)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&vdev->config_lock, flags);
    vdev->config_enabled = FALSE;
    vmm_spin_unlock_irq_restore(&vdev->config_lock, flags);
}

/**
 * @brief 开启配置变更通知并补发期间挂起的变更
 *
 * @details 在 config_lock 保护下把 config_enabled 置 TRUE；若
 *          config_change_pending 为 TRUE（说明关闭期间收到过变更），
 *          就在持锁、中断关闭的状态下调用
 *          __virtio_host_config_changed() 补发一次，然后无条件清除
 *          pending 标志。由 probe 成功路径调用，因此驱动的
 *          config_changed 回调可能在设备注册的调用栈里被同步执行。
 *
 * @param[in,out] vdev 待开启通知的设备（同时更新 pending 标志）
 */
static void virtio_host_config_enable(struct virtio_host_device *vdev)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&vdev->config_lock, flags);
    vdev->config_enabled = TRUE;

    if (vdev->config_change_pending) {
        __virtio_host_config_changed(vdev);
    }

    vdev->config_change_pending = FALSE;
    vmm_spin_unlock_irq_restore(&vdev->config_lock, flags);
}

/**
 * @brief 完成特性协商并要求设备确认
 *
 * @details 先无条件调用传输层的 finalize_features()，其返回非零即
 *          原样返回该错误码（传输层可能在此改写 vdev->features）。
 *          若设备未协商 VMM_VIRTIO_F_VERSION_1，说明是 legacy 设备，
 *          没有 FEATURES_OK 概念，直接返回 0。否则追加
 *          VMM_VIRTIO_CONFIG_S_FEATURES_OK 状态位并立即回读状态：
 *          设备若拒绝了这套特性会清掉该位，此时打印错误日志并返回
 *          VMM_ERR_NODEV。
 *
 * @param[in,out] vdev 待完成特性协商的设备
 * @return 协商并得到设备确认返回 0；传输层 finalize_features 失败
 *         返回其错误码；设备拒绝特性（状态中 FEATURES_OK 未保持）
 *         返回 VMM_ERR_NODEV
 */
static int virtio_host_finalize_features(struct virtio_host_device *vdev)
{
    unsigned status;
    int      ret = vdev->config->finalize_features(vdev);

    if (ret) {
        return ret;
    }

    if (!virtio_host_has_feature(vdev, VMM_VIRTIO_F_VERSION_1)) {
        return 0;
    }

    add_status(vdev, VMM_VIRTIO_CONFIG_S_FEATURES_OK);
    status = vdev->config->get_status(vdev);

    if (!(status & VMM_VIRTIO_CONFIG_S_FEATURES_OK)) {
        vmm_lerror(vdev->dev.name, "virtio: device refuses features: %x\n", status);
        return VMM_ERR_NODEV;
    }

    return 0;
}

/**
 * @brief 在驱动的设备 ID 表中查找与设备匹配的表项
 *
 * @details 以 device 字段为 0 作为表尾哨兵逐项扫描；device 与 vendor
 *          两个字段都支持 VMM_VIRTIO_ID_ANY 通配（值为全 F），任一
 *          字段既不匹配又非通配则继续下一项。找到即返回 1。
 *
 * @note 未对 ids 判空，驱动未提供 id_table（NULL）时会直接解引用空指针；
 *       表尾哨兵只看 device 字段，若表项以 vendor 为 0 结束则不会停止。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] ids 驱动的设备 ID 表（以 device 为 0 的表项结束）
 * @param[in] vdev 待匹配的主机侧 VirtIO 设备
 * @return 匹配成功返回 1，遍历到表尾仍无匹配返回 0
 */
static int virtio_host_match_device(const struct virtio_host_device_id *ids, struct virtio_host_device *vdev)
{
    while (ids->device) {
        if ((ids->device == VMM_VIRTIO_ID_ANY || ids->device == vdev->id.device) &&
            (ids->vendor == VMM_VIRTIO_ID_ANY || ids->vendor == vdev->id.vendor)) {
            return 1;
        }

        ids++;
    }

    return 0;
}

/**
 * @brief virtio_host 总线的 match 回调（设备驱动模型入口）
 *
 * @details 用 container_of 把通用的 vmm_device_t、vmm_driver_t 分别还原成
 *          主机侧 VirtIO 设备与驱动，再把驱动的 id_table 与设备的
 *          device、vendor 交给 virtio_host_match_device() 判定。
 *          由设备驱动核心在注册设备或注册驱动时调用。
 *
 * @param[in] dev 待匹配的通用设备（必须挂在 virtio_host 总线上）
 * @param[in] drv 待匹配的通用驱动（必须挂在 virtio_host 总线上）
 * @return 匹配返回 1，不匹配返回 0
 */
static int virtio_host_bus_match(vmm_device_t *dev, vmm_driver_t *drv)
{
    struct virtio_host_device *vdev = to_virtio_host_device(dev);
    struct virtio_host_driver *vdrv = to_virtio_host_driver(drv);

    return virtio_host_match_device(vdrv->id_table, vdev);
}

/**
 * @brief virtio_host 总线的 probe 回调：协商特性并绑定驱动
 *
 * @details 执行流程：
 *          1）追加 VMM_VIRTIO_CONFIG_S_DRIVER 状态位，表示已找到驱动。
 *          2）通过传输层 get_features() 读取设备特性；把驱动的
 *             feature_table 逐项折算成 64 位掩码（位号大于等于 64 时
 *             由 BUG_ON() 死机），得到 driver_features。
 *          3）驱动另有 legacy 特性表时同样折算出
 *             driver_features_legacy，否则复用 driver_features。
 *          4）按设备是否支持 VMM_VIRTIO_F_VERSION_1 选择用新表还是
 *             legacy 表与设备特性求交，结果写入 `vdev->features`。
 *          5）把设备支持的全部传输层特性位（28 到 33）无条件置回
 *             `vdev->features`，以便 finalize_features 仍能看到它们。
 *          6）调用 virtio_host_finalize_features()，失败则跳到错误出口；
 *             再调用驱动的 probe()，失败同样跳错误出口。
 *          7）若驱动自己没置 DRIVER_OK，则由本函数调用
 *             virtio_host_device_ready() 补上；随后驱动实现了 scan()
 *             就调用它（用于触发一次配置/队列扫描），最后
 *             virtio_host_config_enable() 打开配置变更通知。
 *          错误出口只追加 VMM_VIRTIO_CONFIG_S_FAILED 状态位后返回错误码，
 *          既不注销设备也不复位设备；解绑与资源回收由设备驱动核心
 *          （清空 dev->driver 并释放设备资源）负责。
 *
 * @note 传输层特性位是先求交再无条件覆盖，故第 4 步的求交结果对
 *       传输层位没有约束力；过滤不认识的传输层位由
 *       virtio_host_transport_features() 单独负责，本函数不调用它。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in,out] dev 已由总线匹配到驱动的通用设备（其 driver 字段在
 *                     调用前已由设备驱动核心填好）
 * @return 成功返回 0；特性协商被设备拒绝返回 VMM_ERR_NODEV；
 *         驱动 probe 失败返回其原样错误码
 */
static int virtio_host_driver_probe(vmm_device_t *dev)
{
    int                        err, i;
    struct virtio_host_device *vdev = to_virtio_host_device(dev);
    struct virtio_host_driver *vdrv = to_virtio_host_driver(dev->driver);
    uint64_t                   device_features;
    uint64_t                   driver_features;
    uint64_t                   driver_features_legacy;

    /* We have a driver! */
    add_status(vdev, VMM_VIRTIO_CONFIG_S_DRIVER);

    /* Figure out what features the device supports. */
    device_features = vdev->config->get_features(vdev);

    /* Figure out what features the driver supports. */
    driver_features = 0;

    for (i = 0; i < vdrv->feature_table_size; i++) {
        uint32_t f = vdrv->feature_table[i];
        BUG_ON(f >= 64);
        driver_features |= (1ULL << f);
    }

    /* Some drivers have a separate feature table for virtio v1.0 */
    if (vdrv->feature_table_legacy) {
        driver_features_legacy = 0;

        for (i = 0; i < vdrv->feature_table_size_legacy; i++) {
            uint32_t f = vdrv->feature_table_legacy[i];
            BUG_ON(f >= 64);
            driver_features_legacy |= (1ULL << f);
        }
    } else {
        driver_features_legacy = driver_features;
    }

    if (device_features & (1ULL << VMM_VIRTIO_F_VERSION_1)) {
        vdev->features = driver_features & device_features;
    } else {
        vdev->features = driver_features_legacy & device_features;
    }

    /* Transport features always preserved to pass to finalize_features. */
    for (i = VMM_VIRTIO_TRANSPORT_F_START; i < VMM_VIRTIO_TRANSPORT_F_END; i++) {
        if (device_features & (1ULL << i)) {
            __virtio_host_set_bit(vdev, i);
        }
    }

    err = virtio_host_finalize_features(vdev);

    if (err) {
        goto err;
    }

    err = vdrv->probe(vdev);

    if (err) {
        goto err;
    }

    /* If probe didn't do it, mark device DRIVER_OK ourselves. */
    if (!(vdev->config->get_status(vdev) & VMM_VIRTIO_CONFIG_S_DRIVER_OK)) {
        virtio_host_device_ready(vdev);
    }

    if (vdrv->scan) {
        vdrv->scan(vdev);
    }

    virtio_host_config_enable(vdev);

    return 0;
err:
    add_status(vdev, VMM_VIRTIO_CONFIG_S_FAILED);
    return err;
}

/**
 * @brief virtio_host 总线的 remove 回调：解绑驱动并回到已确认状态
 *
 * @details 先用 virtio_host_config_disable() 关闭配置变更通知（避免
 *          驱动的回调在拆卸过程中被重入），再无条件调用驱动的 remove()
 *          释放队列与中断；随后用 WARN_ON() 检查设备状态字节是否已被
 *          驱动复位（驱动应当自己调用过 reset，状态非 0 时仅告警，
 *          不阻止卸载）；最后重新追加 VMM_VIRTIO_CONFIG_S_ACKNOWLEDGE
 *          位，表示设备仍然存在、只是没有驱动。恒返回 0。
 *
 * @note 未判空 `vdrv->remove`，驱动未提供 remove 回调时直接解引用空函数
 *       指针；本函数也不复位设备、不清空 `vdev->features`，这些均依赖
 *       驱动自觉。属代码现状，本批仅登记不改。
 *
 * @param[in,out] dev 正在解绑驱动的通用设备
 * @return 恒返回 0（表示卸载流程本身不失败）
 */
static int virtio_host_driver_remove(vmm_device_t *dev)
{
    struct virtio_host_device *vdev = to_virtio_host_device(dev);
    struct virtio_host_driver *vdrv = to_virtio_host_driver(dev->driver);

    virtio_host_config_disable(vdev);

    vdrv->remove(vdev);

    /* Driver should have reset device. */
    WARN_ON(vdev->config->get_status(vdev));

    /* Acknowledge the device's existence again. */
    add_status(vdev, VMM_VIRTIO_CONFIG_S_ACKNOWLEDGE);

    return 0;
}

/**
 * @brief VirtIO 主机侧总线对象
 *
 * @details 名称为 virtio_host，match、probe、remove 三个回调即本文件
 *          上述静态函数；设备与驱动通过它互相发现，主机侧 VirtIO
 *          设备结构里的 dev.bus 就指向本对象。
 */
static vmm_bus_t virtio_host_bus = {
    .name   = "virtio_host",
    .match  = virtio_host_bus_match,
    .probe  = virtio_host_driver_probe,
    .remove = virtio_host_driver_remove,
};

/**
 * @brief 把一个主机侧 VirtIO 设备注册进设备驱动模型
 *
 * @details 执行流程：先判空 `vdev` 与 config，任一为空返回 VMM_ERR_INVALID；
 *          用 IDA 分配器取一个未用的索引（分配失败时其负值即错误码）
 *          并存入 `vdev->index`；初始化通用设备字段、把 dev.bus 指向
 *          virtio_host 总线、记录父设备，并按 virtio 加索引组成设备名；
 *          初始化 config_lock 并复位 config_enabled、config_change_pending
 *          （通知默认关闭），保存 config 操作表；随后调用
 *          config->reset() 复位设备（清掉上一任驱动留下的状态），追加
 *          VMM_VIRTIO_CONFIG_S_ACKNOWLEDGE 状态位；初始化 `vdev->vqs`
 *          空链表后调用 vmm_device_driver_register_device() 注册设备——
 *          该调用会同步触发总线的 match 与 probe，因此返回时驱动可能
 *          已经建好队列。任一步失败都会走统一出口追加
 *          VMM_VIRTIO_CONFIG_S_FAILED 状态位。
 *
 * @note ida_simple_get() 失败时跳到 out 出口，此时 `vdev->config` 尚未
 *       赋值，出口处的 add_status() 会解引用未初始化的 config 指针。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in,out] vdev 调用方分配并填好 id、private 等字段的主机侧设备
 * @param[in] config 传输层提供的配置操作表（寄存器访问实现）
 * @param[in] parent 父设备（如 MMIO 平台设备），可为 NULL
 * @return 成功返回 0；`vdev` 或 config 为空返回 VMM_ERR_INVALID；
 *         索引分配失败返回 ida_simple_get() 的负错误码；设备注册失败
 *         返回 vmm_device_driver_register_device() 的错误码
 */
int virtio_host_add_device(struct virtio_host_device *vdev, const struct virtio_host_config_ops *config, vmm_device_t *parent)
{
    int err;

    if (!vdev || !config) {
        return VMM_ERR_INVALID;
    }

    /* Assign a unique device index and hence name. */
    err = ida_simple_get(&virtio_index_ida, 0, 0, 0);

    if (err < 0) {
        goto out;
    }

    vdev->index = err;

    vmm_device_driver_initialize_device(&vdev->dev);
    vdev->dev.bus    = &virtio_host_bus;
    vdev->dev.parent = parent;
    vmm_snprintf(vdev->dev.name, sizeof(vdev->dev.name), "virtio%u", vdev->index);

    INIT_SPIN_LOCK(&vdev->config_lock);
    vdev->config_enabled        = FALSE;
    vdev->config_change_pending = FALSE;
    vdev->config                = config;

    /* We always start by resetting the device, in case a previous
     * driver messed it up.  This also tests that code path a little. */
    vdev->config->reset(vdev);

    /* Acknowledge that we've seen the device. */
    add_status(vdev, VMM_VIRTIO_CONFIG_S_ACKNOWLEDGE);

    INIT_LIST_HEAD(&vdev->vqs);

    err = vmm_device_driver_register_device(&vdev->dev);
out:

    if (err) {
        add_status(vdev, VMM_VIRTIO_CONFIG_S_FAILED);
    }

    return err;
}

VMM_ERR_XPORT_SYMBOL(virtio_host_add_device);

/**
 * @brief 注销主机侧 VirtIO 设备并归还其索引
 *
 * @details 先调用 vmm_device_driver_unregister_device() 把设备从总线摘除
 *          （期间会触发总线的 remove 回调解绑驱动），再用
 *          ida_simple_remove() 归还之前申请的索引，使其可被后续设备复用。
 *
 * @note 函数在判空之前就读取了 `vdev->index`，传入 NULL 会先解引用空
 *       指针，后面的判空形同虚设；注销后 `vdev` 及其队列内存的释放
 *       责任仍在调用方。属代码现状，本批仅登记不改。
 *
 * @param[in,out] vdev 待注销的主机侧 VirtIO 设备
 */
void virtio_host_remove_device(struct virtio_host_device *vdev)
{
    int index = vdev->index;

    if (!vdev) {
        return;
    }

    vmm_device_driver_unregister_device(&vdev->dev);
    ida_simple_remove(&virtio_index_ida, index);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_remove_device);

/**
 * @brief 注册一个主机侧 VirtIO 驱动
 *
 * @details 把通用驱动字段的 bus 指向 virtio_host 总线，再用 strlcpy()
 *          把驱动名拷进 vdrv->drv.name；strlcpy() 的返回值是试图拷贝的
 *          总长度，不小于目标缓冲区大小说明名字被截断，此时返回
 *          VMM_ERR_OVERFLOW 且不注册。最后调用
 *          vmm_device_driver_register_driver() 完成注册——该调用会同步
 *          扫描本总线上的设备并可能立即触发 probe。
 *
 * @param[in,out] vdrv 调用方分配并填好 id_table、feature_table、probe
 *                     等字段的主机侧驱动
 * @return `vdrv` 为空返回 VMM_ERR_INVALID；驱动名被截断返回
 *         VMM_ERR_OVERFLOW；其余情况返回
 *         vmm_device_driver_register_driver() 的结果（成功为 0）
 */
int virtio_host_register_driver(struct virtio_host_driver *vdrv)
{
    if (!vdrv) {
        return VMM_ERR_INVALID;
    }

    vdrv->drv.bus = &virtio_host_bus;

    if (strlcpy(vdrv->drv.name, vdrv->name, sizeof(vdrv->drv.name)) >= sizeof(vdrv->drv.name)) {
        return VMM_ERR_OVERFLOW;
    }

    return vmm_device_driver_register_driver(&vdrv->drv);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_register_driver);

/**
 * @brief 注销主机侧 VirtIO 驱动
 *
 * @details `vdrv` 为空时直接返回；否则调用
 *          vmm_device_driver_unregister_driver()，由设备驱动核心遍历
 *          本总线、对绑定了该驱动的设备逐一执行总线的 remove 回调并
 *          把驱动从总线链表中摘除。注销结果不向上返回。
 *
 * @param[in,out] vdrv 待注销的主机侧驱动
 */
void virtio_host_unregister_driver(struct virtio_host_driver *vdrv)
{
    if (!vdrv) {
        return;
    }

    vmm_device_driver_unregister_driver(&vdrv->drv);
}

VMM_ERR_XPORT_SYMBOL(virtio_host_unregister_driver);

/**
 * @brief 模块初始化：把 virtio_host 总线注册进设备驱动模型
 *
 * @details 由 VMM_DECLARE_MODULE 通过 MODULE_INIT 引用，在
 *          VIRTIO_HOST_IPRIORITY 优先级下执行，必须早于任何主机侧
 *          VirtIO 传输层与驱动模块。
 *
 * @return 透传 vmm_device_driver_register_bus() 的结果：成功返回
 *         VMM_OK；总线为空或名称重复返回相应错误码
 */
static int __init virtio_host_init(void)
{
    return vmm_device_driver_register_bus(&virtio_host_bus);
}

/**
 * @brief 模块退出：把 virtio_host 总线从设备驱动模型注销
 *
 * @details 由 VMM_DECLARE_MODULE 通过 MODULE_EXIT 引用。注销总线不会
 *          主动卸载仍挂在其上的驱动与设备，故调用前需保证上层已
 *          完成清理。
 */
static void __exit virtio_host_exit(void)
{
    vmm_device_driver_unregister_bus(&virtio_host_bus);
}

/* 模块声明：把上面的 MODULE_* 元信息与出入口交给 Xvisor 模块系统 */
VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
