/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file virtio_pci.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief VirtIO PCI传输层模拟器
 */

#include <emu/pci/pci_emu_core.h>
#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_pci.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @brief VirtIO最大设备ID */
#define VIRTIO_MAX_DEVICE_ID          10
/** @brief VirtIO最小设备ID */
#define VIRTIO_MIN_DEVICE_ID          1

/** @brief VirtIO PCI厂商ID */
#define VIRTIO_PCI_VENDOR_ID          0x1af4
/** @brief VirtIO PCI设备ID基址 */
#define VIRTIO_PCI_DEVICE_ID_BASE     0x1000

/** @brief 根据设备ID计算VirtIO PCI设备ID */
#define GET_VIRTIO_PCI_DEVICE_ID(did) (VIRTIO_PCI_DEVICE_ID_BASE + did)

/** @brief VirtIO PCI模拟器优先级 */
#define VIRTIO_PCI_EMU_IPRIORITY      (PCI_EMU_CORE_IPRIORITY + VMM_VIRTIO_IPRIORITY + 1)

#define MODULE_DESC                   "Virtio PCI Transport Layer"
#define MODULE_AUTHOR                 "Himanshu Chauhan"
#define MODULE_LICENSE                "GPL"
#define MODULE_IPRIORITY              VIRTIO_PCI_EMU_IPRIORITY
#define MODULE_INIT                   virtio_pci_emulator_init
#define MODULE_EXIT                   virtio_pci_emulator_exit

/**
 * @brief VirtIO PCI设备结构体
 *
 * 包含客户机指针、VirtIO设备、PCI配置空间和中断号。
 */
struct virtio_pci_dev {
    struct vmm_guest            *guest;  /**<  所属客户机 */
    struct vmm_virtio_device     dev;    /**<  VirtIO设备实例 */
    struct vmm_virtio_pci_config config; /**<  VirtIO PCI配置空间 */
    uint32_t                     irq;    /**<  中断号 */
};

/**
 * @brief VirtIO PCI虚拟队列通知回调
 * @param dev VirtIO设备指针
 * @param vq 虚拟队列编号
 * @return VMM_OK 成功
 */
static int virtio_pci_notify(struct vmm_virtio_device *dev, uint32_t vq)
{
    struct virtio_pci_dev *m = dev->tra_data;

    m->config.interrupt_state |= VMM_VIRTIO_PCI_INT_VRING;

    vmm_device_emulate_emulate_irq(m->guest, m->irq, 1);

    return VMM_OK;
}

/**
 * @brief 读取VirtIO PCI配置空间寄存器
 * @param m VirtIO PCI设备指针
 * @param offset 寄存器偏移
 * @param dst 输出缓冲区
 * @param dst_len 读取长度
 * @return VMM_OK 成功，VMM_ERR_INVALID 无效偏移
 */
int virtio_pci_config_read(struct virtio_pci_dev *m, uint32_t offset, void *dst, uint32_t dst_len)
{
    int rc = VMM_OK;

    switch (offset) {
        case VMM_VIRTIO_PCI_HOST_FEATURES:
            *(uint32_t *)dst = (uint32_t)m->dev.emu->get_host_features(&m->dev);
            break;

        case VMM_VIRTIO_PCI_QUEUE_PFN:
            *(uint32_t *)dst = m->dev.emu->get_pfn_vq(&m->dev, m->config.queue_sel);
            break;

        case VMM_VIRTIO_PCI_QUEUE_NUM:
            *(uint32_t *)dst = m->dev.emu->get_size_vq(&m->dev, m->config.queue_sel);
            break;

        case VMM_VIRTIO_PCI_STATUS:
            *(uint32_t *)dst = m->config.status;
            break;

        case VMM_VIRTIO_PCI_ISR:
            /* reading from the ISR also clears it. */
            *(uint32_t *)dst          = m->config.interrupt_state;
            m->config.interrupt_state = 0;
            vmm_device_emulate_emulate_irq(m->guest, m->irq, 0);
            break;

        default:
            vmm_printf("%s: guest=%s invalid offset=0x%x\n", __func__, m->guest->name, offset);
            rc = VMM_ERR_INVALID;
            break;
    }

    return rc;
}

/**
 * @brief 读取VirtIO PCI I/O空间
 * @param m VirtIO PCI设备指针
 * @param offset I/O偏移
 * @param dst 输出值
 * @param dst_len 读取长度
 * @return VMM_OK 成功，其他值表示失败
 *
 * 如果偏移在配置空间范围内，则转发给VirtIO配置读取；
 * 否则读取标准VirtIO PCI寄存器。
 */
static int virtio_pci_read(struct virtio_pci_dev *m, uint32_t offset, uint32_t *dst, uint32_t dst_len)
{
    /* Device specific config write */
    if (offset >= VMM_VIRTIO_PCI_CONFIG) {
        offset -= VMM_VIRTIO_PCI_CONFIG;
        return vmm_virtio_config_read(&m->dev, offset, dst, dst_len);
    }

    return virtio_pci_config_read(m, offset, dst, dst_len);
}

/**
 * @brief 写入VirtIO PCI配置空间寄存器
 * @param m VirtIO PCI设备指针
 * @param offset 寄存器偏移
 * @param src 输入数据
 * @param src_len 写入长度
 * @return VMM_OK 成功，VMM_ERR_INVALID 无效偏移
 */
static int virtio_pci_config_write(struct virtio_pci_dev *m, uint32_t offset, void *src, uint32_t src_len)
{
    int      rc  = VMM_OK;
    uint32_t val = *(uint32_t *)(src);

    switch (offset) {
        case VMM_VIRTIO_PCI_GUEST_FEATURES:
            m->dev.emu->set_guest_features(&m->dev, 0, val);
            break;

        case VMM_VIRTIO_PCI_QUEUE_PFN:
            m->dev.emu->init_vq(&m->dev, m->config.queue_sel, VMM_VIRTIO_PCI_PAGE_SIZE, VMM_VIRTIO_PCI_PAGE_SIZE, val);
            break;

        case VMM_VIRTIO_PCI_QUEUE_SEL:
            if (val < VMM_VIRTIO_PCI_QUEUE_MAX) {
                m->config.queue_sel = (uint16_t)val;
            }

            break;

        case VMM_VIRTIO_PCI_QUEUE_NOTIFY:
            if (val < VMM_VIRTIO_PCI_QUEUE_MAX) {
                m->dev.emu->notify_vq(&m->dev, val);
            }

            break;

        case VMM_VIRTIO_PCI_STATUS:
            if ((uint8_t)val != m->config.status) {
                m->dev.emu->status_changed(&m->dev, val);
            }

            m->config.status = (uint8_t)val;
            break;

        default:
            vmm_printf("%s: guest=%s invalid offset=0x%x\n", __func__, m->guest->name, offset);
            rc = VMM_ERR_INVALID;
            break;
    }

    return rc;
}

/**
 * @brief 写入VirtIO PCI I/O空间
 * @param m VirtIO PCI设备指针
 * @param offset I/O偏移
 * @param src_mask 写入掩码
 * @param src 写入数据
 * @param src_len 写入长度
 * @return VMM_OK 成功，其他值表示失败
 */
static int virtio_pci_write(struct virtio_pci_dev *m, uint32_t offset, uint32_t src_mask, uint32_t src, uint32_t src_len)
{
    src = src & ~src_mask;

    /* Device specific config write */
    if (offset >= VMM_VIRTIO_PCI_CONFIG) {
        offset -= VMM_VIRTIO_PCI_CONFIG;
        return vmm_virtio_config_write(&m->dev, offset, &src, src_len);
    }

    return virtio_pci_config_write(m, offset, &src, src_len);
}

/** @brief VirtIO PCI传输层操作集 */
static struct vmm_virtio_transport pci_tra = {
    .name   = "virtio_pci",
    .notify = virtio_pci_notify,
};

/**
 * @brief VirtIO PCI设备复位
 * @param pdev PCI设备指针
 * @return VMM_OK 成功
 */
static int virtio_pci_emulator_reset(struct pci_device *pdev)
{
    return VMM_OK;
}

/**
 * @brief VirtIO PCI设备探测
 * @param pdev PCI设备指针
 * @param guest 客户机指针
 * @param eid 设备树匹配节点ID
 * @return VMM_OK 成功，VMM_ERR_FAIL 设备ID无效
 *
 * 设置VirtIO设备的厂商ID和设备ID。
 */
static int virtio_pci_emulator_probe(struct pci_device *pdev, struct vmm_guest *guest, const struct vmm_device_tree_nodeid *eid)
{
    struct pci_class *class = PCI_DEVICE_TO_CLASS(pdev);

    /* sanitize device ID */
    if ((pdev->device_id > VIRTIO_MAX_DEVICE_ID) || (pdev->device_id < VIRTIO_MIN_DEVICE_ID)) {
        return VMM_ERR_FAIL;
    }

    /* Virtio device */
    class->conf_header.vendor_id = VIRTIO_PCI_VENDOR_ID;
    /* Block Device */
    class->conf_header.device_id = GET_VIRTIO_PCI_DEVICE_ID(pdev->device_id);

    pdev->private                = NULL;

    return VMM_OK;
}

/**
 * @brief VirtIO PCI设备移除
 * @param pdev PCI设备指针
 * @return VMM_OK 成功
 */
static int virtio_pci_emulator_remove(struct pci_device *pdev)
{
    return VMM_OK;
}

/**
 * @brief VirtIO PCI BAR 8位读取
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param dst 输出值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = virtio_pci_read(edev->private, offset, &regval, 1);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief VirtIO PCI BAR 16位读取
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param dst 输出值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = virtio_pci_read(edev->private, offset, &regval, 2);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief VirtIO PCI BAR 32位读取
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param dst 输出值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return virtio_pci_read(edev->private, offset, dst, 4);
}

/**
 * @brief VirtIO PCI BAR 8位写入
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param src 写入值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return virtio_pci_write(edev->private, offset, 0xFFFFFF00, src, 1);
}

/**
 * @brief VirtIO PCI BAR 16位写入
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param src 写入值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return virtio_pci_write(edev->private, offset, 0xFFFF0000, src, 2);
}

/**
 * @brief VirtIO PCI BAR 32位写入
 * @param edev 模拟设备指针
 * @param offset BAR内偏移
 * @param src 写入值
 * @return VMM_OK 成功
 */
static int virtio_pci_bar_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return virtio_pci_write(edev->private, offset, 0x00000000, src, 4);
}

/**
 * @brief VirtIO PCI BAR复位
 * @param edev 模拟设备指针
 * @return VMM_OK 成功
 *
 * 重置VirtIO PCI配置空间和中断状态。
 */
static int virtio_pci_bar_reset(vmm_emulate_device_t *edev)
{
    struct virtio_pci_dev *m  = edev->private;

    m->config.queue_sel       = 0x0;
    m->config.interrupt_state = 0x0;
    m->config.status          = 0x0;
    vmm_device_emulate_emulate_irq(m->guest, m->irq, 0);

    return vmm_virtio_reset(&m->dev);
}

/**
 * @brief VirtIO PCI BAR移除
 * @param edev 模拟设备指针
 * @return VMM_OK 成功
 *
 * 注销VirtIO设备并释放内存。
 */
static int virtio_pci_bar_remove(vmm_emulate_device_t *edev)
{
    struct virtio_pci_dev *vdev = edev->private;

    if (vdev) {
        vmm_virtio_unregister_device(&vdev->dev);
        vmm_free(vdev);
        edev->private = NULL;
    }

    return VMM_OK;
}

/**
 * @brief VirtIO PCI BAR设备探测
 * @param guest 客户机指针
 * @param edev 模拟设备指针
 * @param eid 设备树匹配节点ID
 * @return VMM_OK 成功，其他值表示失败
 *
 * 分配VirtIO PCI设备结构体，读取设备树配置，
 * 并注册VirtIO设备。
 */
static int virtio_pci_bar_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                    rc = VMM_OK;
    struct virtio_pci_dev *vdev;

    vdev = vmm_zalloc(sizeof(struct virtio_pci_dev));

    if (!vdev) {
        rc = VMM_ERR_NOMEM;
        goto virtio_pci_probe_done;
    }

    vdev->guest = guest;

    vmm_snprintf(vdev->dev.name, VMM_VIRTIO_DEVICE_MAX_NAME_LEN, "%s/%s", guest->name, edev->node->name);
    vdev->dev.edev     = edev;
    vdev->dev.tra      = &pci_tra;
    vdev->dev.tra_data = vdev;
    vdev->dev.guest    = guest;

    vdev->config       = (struct vmm_virtio_pci_config){
              .queue_num = 256,
    };

    rc = vmm_device_tree_read_u32(edev->node, "virtio_type", &vdev->dev.id.type);

    if (rc) {
        goto virtio_pci_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &vdev->irq, 0);

    if (rc) {
        goto virtio_pci_probe_freestate_fail;
    }

    if ((rc = vmm_virtio_register_device(&vdev->dev))) {
        goto virtio_pci_probe_freestate_fail;
    }

    edev->private = vdev;

    goto virtio_pci_probe_done;

virtio_pci_probe_freestate_fail:
    vmm_free(vdev);
virtio_pci_probe_done:
    return rc;
}

/** @brief VirtIO PCI模拟器设备树匹配表 */
static struct vmm_device_tree_nodeid virtio_pci_emuid_table[] = {
    {
     .type       = "virtio",
     .compatible = "virtio,pci",
     },
    {/* end of list */                     },
};

/** @brief VirtIO PCI设备模拟器实例 */
static struct pci_dev_emulator virtio_pci_emulator = {
    .name        = "virtio-pci",
    .match_table = virtio_pci_emuid_table,
    .probe       = virtio_pci_emulator_probe,
    .reset       = virtio_pci_emulator_reset,
    .remove      = virtio_pci_emulator_remove,
};

/** @brief VirtIO PCI BAR模拟器设备树匹配表 */
static struct vmm_device_tree_nodeid virtio_pci_bar_emulator_emuid_table[] = {
    {
     .type       = "virtio",
     .compatible = "virtio,pci,bar",
     },
    {/* end of list */                     },
};

/** @brief VirtIO PCI BAR模拟器实例 */
static vmm_emulator_t virtio_bar_emulator = {
    .name        = "virtio-pci-bar",
    .match_table = virtio_pci_bar_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = virtio_pci_bar_probe,
    .read8       = virtio_pci_bar_read8,
    .write8      = virtio_pci_bar_write8,
    .read16      = virtio_pci_bar_read16,
    .write16     = virtio_pci_bar_write16,
    .read32      = virtio_pci_bar_read32,
    .write32     = virtio_pci_bar_write32,
    .reset       = virtio_pci_bar_reset,
    .remove      = virtio_pci_bar_remove,
};

/**
 * @brief VirtIO PCI模拟器模块初始化
 * @return VMM_OK 成功，其他值表示失败
 *
 * 注册VirtIO PCI设备模拟器和BAR模拟器。
 */
static int __init virtio_pci_emulator_init(void)
{
    int rc;

    if ((rc = pci_emu_register_device(&virtio_pci_emulator)) != VMM_OK) {
        return rc;
    }

    return vmm_device_emulate_register_emulator(&virtio_bar_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit virtio_pci_emulator_exit(void)
{
    pci_emu_unregister_device(&virtio_pci_emulator);
    vmm_device_emulate_unregister_emulator(&virtio_bar_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
