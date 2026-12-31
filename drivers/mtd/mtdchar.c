/**
 * @file drivers/mtd/mtdchar.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * @file mtdchar.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief A very simple version of MTD character device part.
 */

#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <vmm_char_device.h>
#include <vmm_stdio.h>
#include "mtdcore.h"

#define MTD_IOCTL_CMD_ERASE 0x1

/**
 * @brief MTD 擦除完成回调，唤醒在 ioctl 中等待的调用者
 *
 * @details erase_info 的 private 字段存放调用者栈上的完成量指针，回调中将其
 *          转换为 vmm_completion_t 并执行 complete。
 *
 * @param[in] info 擦除请求描述，其中 private 必须指向有效的完成量
 */

static void mtd_char_device_erase_cb(__maybe_unused struct erase_info *info)
{
    vmm_completion_t *compl = (vmm_completion_t *)info->private;

    complete(compl );
}

/**
 * @brief MTD 字符设备的 ioctl 处理，当前仅支持擦除一个擦除块
 *
 * @details 对 MTD_IOCTL_CMD_ERASE：把 arg 低 32 位当作擦除地址，擦除长度固定为
 *          一个 mtd->erase_size，回调设为 mtd_char_device_erase_cb，并同步等待
 *          完成量最多 100000 纳秒。其它命令打印错误并返回失败。
 *
 * @param[in] cdev 字符设备，private 指向对应的 struct mtd_info
 * @param[in] cmd ioctl 命令号，仅 MTD_IOCTL_CMD_ERASE 有效
 * @param[in] arg 擦除命令时为擦除起始地址
 *
 * @return VMM_OK 表示擦除请求已提交并等待完成；VMM_ERR_FAIL 表示命令未知或
 *         mtd_erase 提交失败
 *
 * @note 属代码现状，本批仅登记不改：地址经 32 位截断传入；失败日志打印的 off
 *       恒为 0 而非实际地址；等待完成量的返回值未被检查，超时也会返回 VMM_OK。
 */

int mtd_char_device_ioctl(vmm_char_device_t *cdev, int cmd, void *arg)
{
    struct mtd_info  *mtd = cdev->private;
    struct erase_info info;
    size_t            off = 0;
    vmm_completion_t compl ;
    uint64_t timeout = 100000;

    switch (cmd) {
        case MTD_IOCTL_CMD_ERASE:
            INIT_COMPLETION(&compl );
            info.mtd      = mtd;
            info.addr     = (uint32_t)arg;
            info.len      = mtd->erase_size;
            info.callback = mtd_char_device_erase_cb;
            info.private  = (uint64_t) & compl ;

            if (mtd_erase(mtd, &info)) {
                dev_err(&cdev->dev, "Erasing at 0x%08X failed\n", off);
                return VMM_ERR_FAIL;
            }

            vmm_completion_wait_timeout(&compl, &timeout);
            break;

        default:
            dev_err(&cdev->dev, "Unknown command 0x%X\n", cmd);
            return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 从 MTD 设备当前偏移处读取数据
 *
 * @details 调用 mtd_read 读取最多 len 字节到 dest，成功后将 *off 前移实际读到的
 *          字节数 retlen。失败时打印错误日志（文案沿用写路径的 "Writing"）并
 *          返回 VMM_ERR_FAIL。
 *
 * @param[in] cdev 字符设备，private 指向对应的 struct mtd_info
 * @param[out] dest 接收缓冲区，至少 len 字节
 * @param[in] len 请求读取的字节数
 * @param[in,out] off 读写偏移，成功时按实际读取长度前移
 * @param[in] sleep 未被使用，仅为满足字符设备回调原型
 *
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 mtd_read 失败
 *
 * @note 属代码现状，本批仅登记不改：返回值语义与 vmm_char_device_doread 期望的
 *       "本次读取字节数" 不一致，成功时返回 0，阻塞读循环会因此无法推进。
 */

uint32_t mtd_char_device_read(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t *off, bool sleep)
{
    struct mtd_info *mtd    = cdev->private;
    uint32_t         retlen = 0;

    if (mtd_read(mtd, *off, len, &retlen, dest)) {
        dev_err(&cdev->dev, "Writing at 0x%p failed\n", off);
        return VMM_ERR_FAIL;
    }

    *off += retlen;

    return VMM_OK;
}

/**
 * @brief 向 MTD 设备当前偏移处写入数据
 *
 * @details 先按 erase_size_mask 向下取整算出 *off 所在擦除块，用 mtd_block_isbad
 *          检查坏块，坏块则直接失败；否则调用 mtd_write 写入 len 字节，成功后
 *          *off 前移实际写入的 retlen。
 *
 * @param[in] cdev 字符设备，private 指向对应的 struct mtd_info
 * @param[in] src 待写入数据缓冲区
 * @param[in] len 请求写入的字节数
 * @param[in,out] off 读写偏移，成功时按实际写入长度前移
 * @param[in] sleep 未被使用，仅为满足字符设备回调原型
 *
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示所在块为坏块或 mtd_write 失败
 *
 * @note 属代码现状，本批仅登记不改：成功时返回 0 而非实际写入字节数，
 *       与 vmm_char_device_dowrite 的累加语义不匹配。
 */

uint32_t mtd_char_device_write(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t *off, bool sleep)
{
    struct mtd_info *mtd    = cdev->private;
    uint32_t         retlen = 0;
    uint32_t         block  = 0;

    block                   = *off & ~mtd->erase_size_mask;

    if (mtd_block_isbad(mtd, block)) {
        dev_err(&cdev->dev, "Block at %" PRIX32 " failed\n", block);
        return VMM_ERR_FAIL;
    }

    if (mtd_write(mtd, *off, len, &retlen, src)) {
        dev_err(&cdev->dev, "Writing at 0x%p failed\n", off);
        return VMM_ERR_FAIL;
    }

    *off += retlen;

    return VMM_OK;
}

/**
 * @brief 为新增的 MTD 设备创建并注册对应的字符设备
 *
 * @details 分配 struct vmm_char_device，沿用 mtd->name 作为设备名，挂接 ioctl、
 *          read、write 回调并把 private 指向该 mtd，然后注册到字符设备框架；
 *          分配或注册失败时打印错误并释放已分配内存。
 *
 * @param[in] mtd 新加入的 MTD 设备
 *
 * @note 本函数由 MTD notifier 在 mtd_table_mutex 持有期间调用。
 */

void mtdchar_add(struct mtd_info *mtd)
{
    vmm_char_device_t *cdev = NULL;

    if (NULL == (cdev = vmm_zalloc(sizeof(struct vmm_char_device)))) {
        dev_err(
            &mtd->dev, "Failed to allocate MTD character "
                       "device\n");
        return;
    }

    strncpy(cdev->name, mtd->name, sizeof(cdev->name));
    cdev->ioctl   = mtd_char_device_ioctl;
    cdev->read    = mtd_char_device_read;
    cdev->write   = mtd_char_device_write;
    cdev->private = mtd;

    if (VMM_OK != vmm_char_device_register(cdev)) {
        vmm_free(cdev);
        dev_err(&mtd->dev, "Failed to register MTD char device\n");
    }
}

/**
 * @brief 注销已移除 MTD 设备对应的字符设备
 *
 * @details 按 mtd->name 查找字符设备，找不到则直接返回；找到后调用
 *          vmm_char_device_unregister 注销。
 *
 * @param[in] mtd 即将移除的 MTD 设备
 *
 * @note 属代码现状，本批仅登记不改：mtdchar_add 中 vmm_zalloc 出来的
 *       struct vmm_char_device 在此处未被释放，设备反复增删会泄漏内存。
 */

void mtdchar_remove(struct mtd_info *mtd)
{
    vmm_char_device_t *cdev = NULL;

    if (NULL == (cdev = vmm_char_device_find(mtd->name))) {
        return;
    }

    vmm_char_device_unregister(cdev);
}

static struct mtd_notifier mtdchar_notify = {
    .add    = mtdchar_add,
    .remove = mtdchar_remove,
};

/**
 * @brief MTD 字符设备模块初始化
 *
 * @details 注册 mtdchar_notify 通知器；注册过程中会对系统中已存在的每个 MTD
 *          设备立即回调 mtdchar_add，从而补建字符设备。
 *
 * @return 恒为 VMM_OK
 */

int __init init_mtdchar(void)
{
    register_mtd_user(&mtdchar_notify);

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











void __exit cleanup_mtdchar(void)
{
    unregister_mtd_user(&mtdchar_notify);
}
