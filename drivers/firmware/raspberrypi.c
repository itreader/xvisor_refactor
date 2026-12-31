/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file raspberrypi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RaspberryPi BCM2835 固件属性通道接口实现。
 *
 * The source has been largely adapted from Linux
 * drivers/firmware/raspberrypi.c
 *
 * Defines interfaces for interacting wtih the Raspberry Pi firmware's
 * property channel.
 *
 * Copyright (c) 2015 Broadcom
 *
 * The original code is licensed under the GPL.
 */

#include <arch_barrier.h>
#include <drv/mailbox_client.h>
#include <drv/soc/bcm2835/raspberrypi-firmware.h>
#include <libs/stringlib.h>
#include <vmm_completion.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_platform.h>
#include <vmm_stdio.h>
#include <vmm_wall_clock.h>

#define MODULE_DESC            "RaspberryPi Firmware Driver"
#define MODULE_AUTHOR          "Anup Patel"
#define MODULE_LICENSE         "GPL"
#define MODULE_IPRIORITY       RPI_FIRMWARE_IPRIORITY
#define MODULE_INIT            rpi_firmware_init
#define MODULE_EXIT            rpi_firmware_exit

#define MBOX_MSG(chan, data28) (((data28) & ~0xf) | ((chan) & 0xf))
#define MBOX_CHAN(msg)         ((msg) & 0xf)
#define MBOX_DATA28(msg)       ((msg) & ~0xf)
#define MBOX_CHAN_PROPERTY     8

struct rpi_firmware {
    struct mbox_client cl;
    struct mbox_chan  *chan; /* The property channel. */
    vmm_completion_t   c;
    uint32_t           enabled;
};

static DEFINE_MUTEX(transaction_lock);

/**
 * @brief 邮箱接收回调：完成固件事务的同步等待
 *
 * @details 固件应答到达时唤醒在 rpi_firmware_transaction() 中等待的
 *          调用者。
 *
 * @param[in] cl 邮箱客户端
 * @param[in] msg 收到的消息（未使用）
 */

static void response_callback(struct mbox_client *cl, void *msg)
{
    struct rpi_firmware *fw = container_of(cl, struct rpi_firmware, cl);
    vmm_completion_complete(&fw->c);
}

/**
 * @brief 通过邮箱向固件发送请求并同步等待应答
 *
 * @details 把通道号与数据打包成邮箱消息，在全局事务锁保护下重初始化
 *          完成量并发送；发送成功后阻塞等待回调完成。
 *
 * @param[in] fw 固件实例
 * @param[in] chan 邮箱通道号
 * @param[in] data 消息数据，低 4 位必须为 0
 *
 * @return 成功返回 0，邮箱发送失败返回该错误码
 *
 * @note 等待应答没有超时机制，固件不应答时调用者会一直阻塞。
 *       属代码现状，本批仅登记不改。
 */
static int rpi_firmware_transaction(struct rpi_firmware *fw, uint32_t chan, uint32_t data)
{
    uint32_t message = MBOX_MSG(chan, data);
    int      ret;

    WARN_ON(data & 0xf);

    vmm_mutex_lock(&transaction_lock);
    REINIT_COMPLETION(&fw->c);
    ret = mbox_send_message(fw->chan, &message);

    if (ret >= 0) {
        vmm_completion_wait(&fw->c);
        ret = 0;
    } else {
        vmm_lerror(fw->cl.dev->name, "mbox_send_message returned %d\n", ret);
    }

    vmm_mutex_unlock(&transaction_lock);

    return ret;
}

/**
 * @brief 提交一组固件属性标签
 *
 * @details 在不可缓存的主机内存中构造报文：头部写入总长度与请求状态，
 *          随后拷贝调用者的标签数据，尾部追加结束标签，经邮箱属性通道
 *          交给 VPU 固件处理，返回后把结果拷回调用者缓冲区。
 *
 * @param[in] fw 固件实例
 * @param[in,out] data 标签缓冲区，返回时内容被固件结果覆盖
 * @param[in] tag_size 标签缓冲区大小（字节）
 *
 * @return 成功返回 0，参数未按双字对齐或长度非法返回 @c VMM_ERR_INVALID，
 *         内存分配或地址转换失败返回相应错误码，固件返回非成功状态
 *         同样返回 @c VMM_ERR_INVALID
 */
int rpi_firmware_property_list(struct rpi_firmware *fw, void *data, size_t tag_size)
{
    size_t          size = tag_size + 12;
    uint32_t       *buf;
    virtual_addr_t  buf_va;
    physical_addr_t buf_pa;
    int             i, ret;

    /* Packets are processed a dword at a time. */
    if (((virtual_addr_t)data & 3) || (size & 3)) {
        return VMM_ERR_INVALID;
    }

    buf_va = vmm_host_alloc_pages(VMM_SIZE_TO_PAGE(size), VMM_MEMORY_FLAGS_NORMAL_NOCACHE);

    if (!buf_va) {
        return VMM_ERR_NOMEM;
    }

    buf = (uint32_t *)buf_va;

    ret = vmm_host_virtualAddr_to_physicalAddr(buf_va, &buf_pa);

    if (ret) {
        vmm_host_free_pages(buf_va, VMM_SIZE_TO_PAGE(size));
        return ret;
    }

    /* The firmware will error out without parsing in this case. */
    WARN_ON(size >= 1024 * 1024);

    buf[0] = size;
    buf[1] = RPI_FIRMWARE_STATUS_REQUEST;

    for (i = 0; i < (tag_size / 4); i++) {
        buf[2 + i] = ((uint32_t *)data)[i];
    }

    buf[size / 4 - 1] = RPI_FIRMWARE_PROPERTY_END;
    arch_smp_wmb();

    ret = rpi_firmware_transaction(fw, MBOX_CHAN_PROPERTY, (uint32_t)buf_pa);

    arch_smp_rmb();

    for (i = 0; i < (tag_size / 4); i++) {
        ((uint32_t *)data)[i] = buf[2 + i];
    }

    if (ret == 0 && buf[1] != RPI_FIRMWARE_STATUS_SUCCESS) {
        /*
         * The tag name here might not be the one causing the
         * error, if there were multiple tags in the request.
         * But single-tag is the most common, so go with it.
         */
        vmm_lerror(fw->cl.dev->name, "Request 0x%08x returned status 0x%08x\n", buf[2], buf[1]);
        ret = VMM_ERR_INVALID;
    }

    vmm_host_free_pages(buf_va, VMM_SIZE_TO_PAGE(size));

    return ret;
}

VMM_ERR_XPORT_SYMBOL_GPL(rpi_firmware_property_list);

/**
 * @brief 提交单个固件属性
 *
 * @details 在栈上拼出“标签头 + 数据”后转交 rpi_firmware_property_list()，
 *          返回时把结果数据拷回调用者缓冲区。
 *
 * @param[in] fw 固件实例
 * @param[in] tag 属性标签编号
 * @param[in,out] tag_data 属性数据缓冲区，返回时被固件结果覆盖
 * @param[in] buf_size 数据缓冲区大小（字节）
 *
 * @return 成功返回 0，失败返回 rpi_firmware_property_list() 的错误码
 *
 * @note 缓冲区长度由调用者运行时决定，这里按变长数组分配到内核栈上，
 *       尺寸较大时存在栈溢出风险。属代码现状，本批仅登记不改。
 */
int rpi_firmware_property(struct rpi_firmware *fw, uint32_t tag, void *tag_data, size_t buf_size)
{
    /* Single tags are very small (generally 8 bytes), so the
     * stack should be safe.
     */
    uint8_t                                  data[buf_size + sizeof(struct rpi_firmware_property_tag_header)];
    struct rpi_firmware_property_tag_header *header = (struct rpi_firmware_property_tag_header *)data;
    int                                      ret;

    header->tag           = tag;
    header->buf_size      = buf_size;
    header->req_resp_size = 0;
    memcpy(data + sizeof(struct rpi_firmware_property_tag_header), tag_data, buf_size);

    ret = rpi_firmware_property_list(fw, &data, sizeof(data));
    memcpy(tag_data, data + sizeof(struct rpi_firmware_property_tag_header), buf_size);

    return ret;
}

VMM_ERR_XPORT_SYMBOL_GPL(rpi_firmware_property);

/**
 * @brief 查询并打印固件版本时间戳
 *
 * @details 读取固件版本号（编码为时间戳），换算成本地时间信息后以
 *          年月日时分格式输出；查询失败时静默跳过。
 *
 * @param[in] fw 固件实例
 */

static void rpi_firmware_print_firmware_revision(struct rpi_firmware *fw)
{
    uint32_t packet;
    int      ret = rpi_firmware_property(fw, RPI_FIRMWARE_GET_FIRMWARE_REVISION, &packet, sizeof(packet));

    if (ret == 0) {
        vmm_time_info_t tm;

        vmm_wall_clock_mkinfo(packet, 0, &tm);

        vmm_linfo(
            fw->cl.dev->name, "Attached to firmware from %04ld-%02d-%02d %02d:%02d\n", tm.tm_year + 1900, tm.tm_month + 1, tm.tm_month_of_day,
            tm.tm_hour, tm.tm_minute);
    }
}

/**
 * @brief 探测并初始化 RaspberryPi 固件设备
 *
 * @details 分配固件实例，配置邮箱客户端并请求属性通道，初始化完成量
 *          后保存为设备私有数据，最后打印固件版本。
 *
 * @param[in] dev 平台设备
 *
 * @return 成功返回 0，内存不足返回 @c VMM_ERR_NOMEM，邮箱通道申请失败
 *         返回其错误码（含 @c VMM_ERR_PROBE_DEFER）
 */

static int rpi_firmware_probe(vmm_device_t *dev)
{
    struct rpi_firmware *fw;

    fw = vmm_devm_zalloc(dev, sizeof(*fw));

    if (!fw) {
        return VMM_ERR_NOMEM;
    }

    fw->cl.dev         = dev;
    fw->cl.rx_callback = response_callback;
    fw->cl.tx_block    = true;

    fw->chan           = mbox_request_channel(&fw->cl, 0);

    if (VMM_IS_ERR(fw->chan)) {
        int ret = VMM_PTR_ERR(fw->chan);

        if (ret != VMM_ERR_PROBE_DEFER) {
            vmm_lerror(dev->name, "Failed to get mbox channel: %d\n", ret);
        }

        return ret;
    }

    INIT_COMPLETION(&fw->c);

    vmm_device_driver_set_data(dev, fw);

    rpi_firmware_print_firmware_revision(fw);

    return 0;
}

/**
 * @brief 卸载 RaspberryPi 固件设备
 *
 * @details 释放探测阶段申请的邮箱通道。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒返回 0
 */

static int rpi_firmware_remove(vmm_device_t *dev)
{
    struct rpi_firmware *fw = vmm_device_driver_get_data(dev);

    mbox_free_channel(fw->chan);

    return 0;
}

/**
 * @brief 按设备树节点获取固件实例
 *
 * @param[in] firmware_node 固件设备树节点
 *
 * @return 固件实例指针，设备不存在或尚未探测完成时返回 NULL
 */
struct rpi_firmware *rpi_firmware_get(vmm_device_tree_node_t *firmware_node)
{
    vmm_device_t *dev = vmm_platform_find_device_by_node(firmware_node);

    if (!dev) {
        return NULL;
    }

    return vmm_device_driver_get_data(dev);
}

VMM_ERR_XPORT_SYMBOL_GPL(rpi_firmware_get);

static struct vmm_device_tree_nodeid rpi_firmware_devid_table[] = {
    {.compatible = "raspberrypi,bcm2835-firmware"},
    {/* end of list */},
};

static vmm_driver_t rpi_firmware_driver = {
    .name        = "raspberrypi-firmware",
    .match_table = rpi_firmware_devid_table,
    .probe       = rpi_firmware_probe,
    .remove      = rpi_firmware_remove,
};

/**
 * @brief 模块初始化：注册 RaspberryPi 固件驱动
 *
 * @return 驱动注册结果
 */

static int __init rpi_firmware_init(void)
{
    return vmm_device_driver_register_driver(&rpi_firmware_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit rpi_firmware_exit(void)
{
    vmm_device_driver_unregister_driver(&rpi_firmware_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
