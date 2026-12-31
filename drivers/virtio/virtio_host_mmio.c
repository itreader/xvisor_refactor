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
 * @file virtio_host_mmio.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 主机侧 MMIO 传输驱动。
 *
 * The source has been largely adapted from Linux
 * drivers/virtio/virtio_mmio.c
 *
 * Virtio memory mapped device driver
 *
 * Copyright 2011-2014, ARM Ltd.
 *
 * This module allows virtio devices to be used over a virtual, memory mapped
 * platform device.
 *
 * The original code is licensed under the GPL.
 */

#include <drv/virtio_host.h>
#include <vio/vmm_virtio_mmio.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(dev, msg...) vmm_linfo(dev->name, msg)
#else
#define DPRINTF(dev, msg...)
#endif

#define MODULE_DESC                           "VirtIO Host MMIO Transport Driver"
#define MODULE_AUTHOR                         "Anup Patel"
#define MODULE_LICENSE                        "GPL"
#define MODULE_IPRIORITY                      (0)
#define MODULE_INIT                           virtio_host_mmio_init
#define MODULE_EXIT                           virtio_host_mmio_exit

/* The alignment to use between consumer and producer parts of vring.
 * Currently hardcoded to the page size. */
#define VIRTIO_HOST_MMIO_VRING_ALIGN          VMM_PAGE_SIZE

#define to_virtio_host_mmio_device(_plat_dev) container_of(_plat_dev, struct virtio_host_mmio_device, vdev)

struct virtio_host_mmio_device {
    struct virtio_host_device vdev;
    vmm_device_t             *dev;

    uint32_t irq;
    void    *base;
    uint64_t version;

    /* a list of queues so we can dispatch IRQs */
    vmm_spinlock_t lock;
    double_list_t  vqs;
};

struct virtio_host_mmio_vq_info {
    /* the actual VirtIO host queue */
    struct virtio_host_queue *vq;

    /* the list node for the VirtIO host queue list */
    double_list_t node;
};

/**
 * @brief 读取设备支持的功能位图（64 位）
 *
 * @details VirtIO MMIO 寄存器为 32 位，需分两次读取：先把功能选择器
 *          置 1 读高 32 位，再置 0 读低 32 位，拼成 64 位功能集。
 *
 * @param[in] vdev VirtIO 主机设备
 *
 * @return 设备支持的功能位图
 */

static uint64_t vm_get_features(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);
    uint64_t                        features;

    vmm_writel(1, vm_dev->base + VMM_VIRTIO_MMIO_DEVICE_FEATURES_SEL);
    features = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_DEVICE_FEATURES);
    features <<= 32;

    vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_DEVICE_FEATURES_SEL);
    features |= vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_DEVICE_FEATURES);

    return features;
}

/**
 * @brief 向设备写入驱动最终确定的功能集
 *
 * @details 先让 virtio-ring 处理并裁剪功能位；版本 2 设备必须协商
 *          VIRTIO_F_VERSION_1，否则拒绝并报错。随后分高低 32 位写入
 *          驱动功能寄存器。
 *
 * @param[in] vdev VirtIO 主机设备
 *
 * @return 成功返回 0，版本 2 设备缺少 VIRTIO_F_VERSION_1 返回
 *         @c VMM_ERR_INVALID
 */

static int vm_finalize_features(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    /* Give virtio_ring a chance to accept features. */
    virtio_host_transport_features(vdev);

    /* Make sure there is are no mixed devices */
    if (vm_dev->version == 2 && !__virtio_host_test_bit(vdev, VMM_VIRTIO_F_VERSION_1)) {
        vmm_lerror(
            vdev->dev.name, "New virtio-mmio devices "
                            "(version 2) must provide VIRTIO_F_VERSION_1 feature!\n");
        return VMM_ERR_INVALID;
    }

    vmm_writel(1, vm_dev->base + VMM_VIRTIO_MMIO_DRIVER_FEATURES_SEL);
    vmm_writel((uint32_t)(vdev->features >> 32), vm_dev->base + VMM_VIRTIO_MMIO_DRIVER_FEATURES);

    vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_DRIVER_FEATURES_SEL);
    vmm_writel((uint32_t)vdev->features, vm_dev->base + VMM_VIRTIO_MMIO_DRIVER_FEATURES);

    return 0;
}

/**
 * @brief 从设备配置空间读取数据
 *
 * @details 版本 1 设备逐字节读取；版本 2 设备按 1、2、4、8 字节宽度
 *          访问，宽于 1 字节的读取会先做小端到 CPU 序的转换，其它
 *          长度视为非法并触发 BUG。
 *
 * @param[in] vdev VirtIO 主机设备
 * @param[in] offset 配置空间内偏移
 * @param[out] buf 接收缓冲区
 * @param[in] len 读取长度（版本 2 仅支持 1/2/4/8）
 */

static void vm_get(struct virtio_host_device *vdev, unsigned offset, void *buf, unsigned len)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);
    void                           *base   = vm_dev->base + VMM_VIRTIO_MMIO_CONFIG;
    uint8_t                         b;
    uint16_t                        w;
    uint32_t                        l;

    if (vm_dev->version == 1) {
        uint8_t *ptr = buf;
        int      i;

        for (i = 0; i < len; i++) {
            ptr[i] = vmm_readb(base + offset + i);
        }

        return;
    }

    switch (len) {
        case 1:
            b = vmm_readb(base + offset);
            memcpy(buf, &b, sizeof(b));
            break;

        case 2:
            w = vmm_cpu_to_le16(vmm_readw(base + offset));
            memcpy(buf, &w, sizeof(w));
            break;

        case 4:
            l = vmm_cpu_to_le32(vmm_readl(base + offset));
            memcpy(buf, &l, sizeof(l));
            break;

        case 8:
            l = vmm_cpu_to_le32(vmm_readl(base + offset));
            memcpy(buf, &l, sizeof(l));
            l = vmm_cpu_to_le32(vmm_readl(base + offset + sizeof(l)));
            memcpy(buf + sizeof(l), &l, sizeof(l));
            break;

        default:
            BUG();
    }
}

/**
 * @brief 向设备配置空间写入数据
 *
 * @details 版本 1 设备逐字节写入；版本 2 设备按 1、2、4、8 字节宽度
 *          访问，宽于 1 字节的写入会先做 CPU 序到小端的转换，其它
 *          长度视为非法并触发 BUG。
 *
 * @param[in] vdev VirtIO 主机设备
 * @param[in] offset 配置空间内偏移
 * @param[in] buf 待写入数据
 * @param[in] len 写入长度（版本 2 仅支持 1/2/4/8）
 */

static void vm_set(struct virtio_host_device *vdev, unsigned offset, const void *buf, unsigned len)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);
    void                           *base   = vm_dev->base + VMM_VIRTIO_MMIO_CONFIG;
    uint8_t                         b;
    uint16_t                        w;
    uint32_t                        l;

    if (vm_dev->version == 1) {
        const uint8_t *ptr = buf;
        int            i;

        for (i = 0; i < len; i++) {
            vmm_writeb(ptr[i], base + offset + i);
        }

        return;
    }

    switch (len) {
        case 1:
            memcpy(&b, buf, sizeof(b));
            vmm_writeb(b, base + offset);
            break;

        case 2:
            memcpy(&w, buf, sizeof(w));
            vmm_writew(vmm_le16_to_cpu(w), base + offset);
            break;

        case 4:
            memcpy(&l, buf, sizeof(l));
            vmm_writel(vmm_le32_to_cpu(l), base + offset);
            break;

        case 8:
            memcpy(&l, buf, sizeof(l));
            vmm_writel(vmm_le32_to_cpu(l), base + offset);
            memcpy(&l, buf + sizeof(l), sizeof(l));
            vmm_writel(vmm_le32_to_cpu(l), base + offset + sizeof(l));
            break;

        default:
            BUG();
    }
}

/**
 * @brief 读取设备配置空间的代际号
 *
 * @details 版本 1 设备无该字段，恒返回 0；版本 2 设备读取配置代际
 *          寄存器，用于判断配置内容是否已被设备更新。
 *
 * @param[in] vdev VirtIO 主机设备
 *
 * @return 配置代际号
 */

static uint32_t vm_generation(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    if (vm_dev->version == 1) {
        return 0;
    } else {
        return vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_CONFIG_GENERATION);
    }
}

/**
 * @brief 读取设备状态字节
 *
 * @param[in] vdev VirtIO 主机设备
 *
 * @return 设备状态寄存器低 8 位
 */

static uint8_t vm_get_status(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    return vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_STATUS) & 0xff;
}

/**
 * @brief 写入设备状态字节
 *
 * @details 向状态寄存器写入 0 表示复位，因此状态为 0 在此处属于非法
 *          调用并触发 BUG；复位应走 vm_reset()。
 *
 * @param[in] vdev VirtIO 主机设备
 * @param[in] status 新状态值（不可为 0）
 */

static void vm_set_status(struct virtio_host_device *vdev, uint8_t status)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    /* We should never be setting status to 0. */
    BUG_ON(status == 0);

    vmm_writel(status, vm_dev->base + VMM_VIRTIO_MMIO_STATUS);
}

/**
 * @brief 复位设备
 *
 * @details 向状态寄存器写入 0，按 VirtIO 规范即表示设备复位。
 *
 * @param[in] vdev VirtIO 主机设备
 */

static void vm_reset(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    /* 0 status means a reset. */
    vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_STATUS);
}

/* Transport interface */

/**
 * @brief 通知设备某个 virtqueue 有新请求
 *
 * @details 把队列索引写入通知寄存器，触发设备侧处理。
 *
 * @param[in] vq 待通知的 virtqueue
 *
 * @return 恒返回 @c TRUE
 */
static bool vm_notify(struct virtio_host_queue *vq)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vq->vdev);

    /* We write the queue's selector into the notification register to
     * signal the other end */
    vmm_writel(vq->index, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_NOTIFY);
    return TRUE;
}

/**
 * @brief VirtIO MMIO 设备的中断处理
 *
 * @details 读取并回写中断状态寄存器以应答中断；配置变更中断转交
 *          virtio_host_config_changed()，vring 中断则在自旋锁保护下
 *          遍历该设备的所有队列逐个派发。
 *
 * @param[in] irq 中断号
 * @param[in] opaque 设备私有数据（virtio_host_mmio_device）
 *
 * @return 中断处理结果，无匹配中断源时返回 @c VMM_IRQ_NONE
 */
static vmm_irq_return_t vm_interrupt(int irq, void *opaque)
{
    struct virtio_host_mmio_device  *vm_dev = opaque;
    struct virtio_host_mmio_vq_info *info;
    uint64_t                         status;
    irq_flags_t                      flags;
    vmm_irq_return_t                 ret = VMM_IRQ_NONE;

    /* Read and acknowledge interrupts */
    status                               = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_INTERRUPT_STATUS);
    vmm_writel(status, vm_dev->base + VMM_VIRTIO_MMIO_INTERRUPT_ACK);

    if (unlikely(status & VMM_VIRTIO_MMIO_INT_CONFIG)) {
        virtio_host_config_changed(&vm_dev->vdev);
        ret = VMM_IRQ_HANDLED;
    }

    if (likely(status & VMM_VIRTIO_MMIO_INT_VRING)) {
        vmm_spin_lock_irq_save(&vm_dev->lock, flags);
        list_for_each_entry(info, &vm_dev->vqs, node) ret |= virtio_host_queue_interrupt(irq, info->vq);
        vmm_spin_unlock_irq_restore(&vm_dev->lock, flags);
    }

    return ret;
}

/**
 * @brief 销毁单个 virtqueue
 *
 * @details 先从设备的队列链表中摘除，再按版本选择队列停用方式：
 *          版本 1 清零队列 PFN，版本 2 清除 READY 位并确认已生效；
 *          随后销毁 vring 并释放队列描述信息。
 *
 * @param[in] vq 待销毁的 virtqueue
 */

static void vm_del_vq(struct virtio_host_queue *vq)
{
    struct virtio_host_mmio_device  *vm_dev = to_virtio_host_mmio_device(vq->vdev);
    struct virtio_host_mmio_vq_info *info   = vq->private;
    uint64_t                         flags;
    uint32_t                         index = vq->index;

    vmm_spin_lock_irq_save(&vm_dev->lock, flags);
    list_del(&info->node);
    vmm_spin_unlock_irq_restore(&vm_dev->lock, flags);

    /* Select and deactivate the queue */
    vmm_writel(index, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_SEL);

    if (vm_dev->version == 1) {
        vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_PFN);
    } else {
        vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_READY);
        WARN_ON(vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_READY));
    }

    virtio_host_destroy_queue(vq);

    vmm_free(info);
}

/**
 * @brief 销毁设备的全部 virtqueue
 *
 * @details 遍历设备队列链表并逐个调用 vm_del_vq()。
 *
 * @param[in] vdev VirtIO 主机设备
 */

static void vm_del_vqs(struct virtio_host_device *vdev)
{
    struct virtio_host_queue *vq, *n;

    list_for_each_entry_safe(vq, n, &vdev->vqs, head) vm_del_vq(vq);
}

/**
 * @brief 创建并激活一个 virtqueue
 *
 * @details 选择目标队列，确认其尚未激活，读取设备支持的最大队列长度，
 *          创建 vring 后按版本激活：版本 1 写入对齐值与页帧号，版本 2
 *          写入描述符、可用环、已用环的物理地址并置 READY。成功后把
 *          队列加入设备的队列链表。
 *
 * @param[in] vdev VirtIO 主机设备
 * @param[in] index 队列索引
 * @param[in] callback 队列回调
 * @param[in] name 队列名称，为空时直接失败
 *
 * @return 成功返回队列指针，失败返回经 @c VMM_ERR_RR_PTR 编码的错误指针
 */

static struct virtio_host_queue *vm_setup_vq(struct virtio_host_device *vdev, unsigned index, virtio_host_queue_callback_t callback, const char *name)
{
    struct virtio_host_mmio_device  *vm_dev = to_virtio_host_mmio_device(vdev);
    struct virtio_host_mmio_vq_info *info;
    struct virtio_host_queue        *vq;
    irq_flags_t                      flags;
    uint32_t                         num;
    int                              err;

    if (!name) {
        return NULL;
    }

    /* Select the queue we're interested in */
    vmm_writel(index, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_SEL);

    /* Queue shouldn't already be set up. */
    if (vmm_readl(vm_dev->base + (vm_dev->version == 1 ? VMM_VIRTIO_MMIO_QUEUE_PFN : VMM_VIRTIO_MMIO_QUEUE_READY))) {
        err = VMM_ERR_NOENT;
        goto error_available;
    }

    /* Allocate and fill out our active queue description */
    info = vmm_zalloc(sizeof(*info));

    if (!info) {
        err = VMM_ERR_NOMEM;
        goto error_zalloc;
    }

    num = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_NUM_MAX);

    if (num == 0) {
        err = VMM_ERR_NOENT;
        goto error_new_vq;
    }

    /* Create the vring */
    vq = virtio_host_create_queue(index, num, VIRTIO_HOST_MMIO_VRING_ALIGN, vdev, TRUE, vm_notify, callback, name);

    if (!vq) {
        err = VMM_ERR_NOMEM;
        goto error_new_vq;
    }

    /* Activate the queue */
    vmm_writel(virtio_host_queue_get_vring_size(vq), vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_NUM);

    if (vm_dev->version == 1) {
        vmm_writel(VMM_PAGE_SIZE, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_ALIGN);
        vmm_writel(virtio_host_queue_get_desc_addr(vq) >> VMM_PAGE_SHIFT, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_PFN);
    } else {
        uint64_t addr = virtio_host_queue_get_desc_addr(vq);

        vmm_writel((uint32_t)addr, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_DESC_LOW);
        vmm_writel((uint32_t)(addr >> 32), vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_DESC_HIGH);

        addr = virtio_host_queue_get_avail_addr(vq);
        vmm_writel((uint32_t)addr, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_AVAIL_LOW);
        vmm_writel((uint32_t)(addr >> 32), vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_AVAIL_HIGH);

        addr = virtio_host_queue_get_used_addr(vq);
        vmm_writel((uint32_t)addr, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_USED_LOW);
        vmm_writel((uint32_t)(addr >> 32), vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_USED_HIGH);

        vmm_writel(1, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_READY);
    }

    vq->private = info;
    info->vq    = vq;

    vmm_spin_lock_irq_save(&vm_dev->lock, flags);
    list_add(&info->node, &vm_dev->vqs);
    vmm_spin_unlock_irq_restore(&vm_dev->lock, flags);

    return vq;

error_new_vq:

    if (vm_dev->version == 1) {
        vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_PFN);
    } else {
        vmm_writel(0, vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_READY);
        WARN_ON(vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_QUEUE_READY));
    }

    vmm_free(info);
error_zalloc:
error_available:
    return VMM_ERR_RR_PTR(err);
}

/**
 * @brief 依次创建并激活多个 virtqueue
 *
 * @details 按索引顺序逐个创建队列；任一个失败则销毁此前已创建的全部
 *          队列并返回该错误。
 *
 * @param[in] vdev VirtIO 主机设备
 * @param[in] nvqs 队列数量
 * @param[out] vqs 返回队列指针数组
 * @param[in] callbacks 各队列的回调数组
 * @param[in] names 各队列的名称数组
 *
 * @return 成功返回 0，失败返回首个出错队列的错误码
 */

static int vm_find_vqs(
    struct virtio_host_device *vdev, unsigned nvqs, struct virtio_host_queue **vqs, virtio_host_queue_callback_t *callbacks, char **names)
{
    int i;

    for (i = 0; i < nvqs; ++i) {
        vqs[i] = vm_setup_vq(vdev, i, callbacks[i], names[i]);

        if (VMM_IS_ERR(vqs[i])) {
            vm_del_vqs(vdev);
            return VMM_PTR_ERR(vqs[i]);
        }
    }

    return 0;
}

/**
 * @brief 获取 VirtIO 设备所在总线名称
 *
 * @details 直接返回底层平台设备的名称。
 *
 * @param[in] vdev VirtIO 主机设备
 *
 * @return 平台设备名称字符串
 */

static const char *vm_bus_name(struct virtio_host_device *vdev)
{
    struct virtio_host_mmio_device *vm_dev = to_virtio_host_mmio_device(vdev);

    return vm_dev->dev->name;
}

static const struct virtio_host_config_ops virtio_host_mmio_config_ops = {
    .get               = vm_get,
    .set               = vm_set,
    .generation        = vm_generation,
    .get_status        = vm_get_status,
    .set_status        = vm_set_status,
    .reset             = vm_reset,
    .find_vqs          = vm_find_vqs,
    .del_vqs           = vm_del_vqs,
    .get_features      = vm_get_features,
    .finalize_features = vm_finalize_features,
    .bus_name          = vm_bus_name,
};

/**
 * @brief 探测并初始化 VirtIO MMIO 设备
 *
 * @details 分配并初始化设备私有数据，解析并注册中断，映射寄存器后
 *          校验魔数、版本与设备 ID，版本 1 还需设置来宾页大小，最后
 *          注册到 VirtIO 主机总线。任一阶段失败都会按已完成的步骤
 *          逐级回滚。
 *
 * @param[in] dev 平台设备
 *
 * @return 成功返回 @c VMM_OK，失败返回相应错误码；设备 ID 为 0 的
 *         占位设备返回 @c VMM_ERR_NODEV
 */

static int virtio_host_mmio_probe(vmm_device_t *dev)
{
    int                             ret = 0;
    uint64_t                        magic;
    virtual_addr_t                  base;
    struct virtio_host_mmio_device *vm_dev;

    vm_dev = vmm_devm_zalloc(dev, sizeof(*vm_dev));

    if (vm_dev == NULL) {
        return VMM_ERR_NOMEM;
    }

    vm_dev->dev = dev;
    INIT_SPIN_LOCK(&vm_dev->lock);
    INIT_LIST_HEAD(&vm_dev->vqs);

    vm_dev->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!vm_dev->irq) {
        vmm_lerror(dev->name, "Failed to parse and map IRQ\n");
        ret = VMM_ERR_NODEV;
        goto fail;
    }

    if ((ret = vmm_host_irq_register(vm_dev->irq, dev->name, vm_interrupt, vm_dev))) {
        vmm_lerror(dev->name, "Failed to register IRQ handler: %d\n", ret);
        goto fail;
    }

    ret = vmm_device_tree_request_regmap(dev->of_node, &base, 0, "VIRTIO_HOST_MMIO");

    if (ret) {
        vmm_lerror(dev->name, "Failed to map regs: %d\n", ret);
        goto fail_unreg_irq;
    }

    vm_dev->base = (void *)base;

    /* Check magic value */
    magic        = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_MAGIC_VALUE);

    if (magic != ('v' | 'i' << 8 | 'r' << 16 | 't' << 24)) {
        vmm_lerror(dev->name, "Wrong magic value 0x%08lx!\n", magic);
        ret = VMM_ERR_NODEV;
        goto fail_unreg_base;
    }

    /* Check device version */
    vm_dev->version = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_VERSION);

    if (vm_dev->version < 1 || vm_dev->version > 2) {
        vmm_lerror(dev->name, "Version %ld not supported!\n", vm_dev->version);
        ret = VMM_ERR_NODEV;
        goto fail_unreg_base;
    }

    vm_dev->vdev.id.device = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_DEVICE_ID);

    if (vm_dev->vdev.id.device == 0) {
        /*
         * virtio-mmio device with an ID 0 is a (dummy) placeholder
         * with no function. End probing now with no error reported.
         */
        ret = VMM_ERR_NODEV;
        goto fail_unreg_base;
    }

    vm_dev->vdev.id.vendor = vmm_readl(vm_dev->base + VMM_VIRTIO_MMIO_VENDOR_ID);

    if (vm_dev->version == 1) {
        vmm_writel(VMM_PAGE_SIZE, vm_dev->base + VMM_VIRTIO_MMIO_GUEST_PAGE_SIZE);
    }

    vmm_device_driver_set_data(dev, vm_dev);

    vmm_linfo(dev->name, "VirtIO host MMIO device v%ld\n", vm_dev->version);

    ret = virtio_host_add_device(&vm_dev->vdev, &virtio_host_mmio_config_ops, dev);

    if (ret) {
        vmm_lerror(dev->name, "Failed to register VirtIO host device!\n");
        goto fail_unreg_base;
    }

    return VMM_OK;

fail_unreg_base:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)vm_dev->base, 0);
fail_unreg_irq:
    vmm_host_irq_unregister(vm_dev->irq, vm_dev);
fail:
    return ret;
}

/**
 * @brief 卸载 VirtIO MMIO 设备
 *
 * @details 注销 VirtIO 主机设备，解除寄存器映射并注销中断。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒返回 0
 */

static int virtio_host_mmio_remove(vmm_device_t *dev)
{
    struct virtio_host_mmio_device *vm_dev = vmm_device_driver_get_data(dev);

    virtio_host_remove_device(&vm_dev->vdev);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)vm_dev->base, 0);
    vmm_host_irq_unregister(vm_dev->irq, vm_dev);

    return 0;
}

static struct vmm_device_tree_nodeid virtio_host_mmio_devid_table[] = {
    {.compatible = "virtio,mmio"},
    {/* end of list */},
};

static vmm_driver_t virtio_host_mmio_driver = {
    .name        = "virtio_host_mmio",
    .match_table = virtio_host_mmio_devid_table,
    .probe       = virtio_host_mmio_probe,
    .remove      = virtio_host_mmio_remove,
};

/**
 * @brief 模块初始化：注册 VirtIO MMIO 驱动
 *
 * @return 驱动注册结果
 */

static int __init virtio_host_mmio_init(void)
{
    return vmm_device_driver_register_driver(&virtio_host_mmio_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit virtio_host_mmio_exit(void)
{
    vmm_device_driver_unregister_driver(&virtio_host_mmio_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
