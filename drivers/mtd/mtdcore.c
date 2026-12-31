/**
 * @file drivers/mtd/mtdcore.c
 * @brief 中文简要说明
 */
/*
 * Core registration and callback routines for MTD
 * drivers and users.
 *
 * Copyright © 1999-2010 David Woodhouse <dwmw2@infradead.org>
 * Copyright © 2006      Red Hat UK Limited
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file mtdcore.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief MTD core source, taken from the drivers/mtd/mtdcore.c Linux 3.13.6
 * kernel.
 */

#include <linux/backing-dev.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/idr.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/kdev_t.h>
#include <linux/kernel.h>
#include <linux/major.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/ptrace.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timer.h>

#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>

#include "mtdcore.h"

#include <libs/log2.h>
#include <libs/radix-tree.h>

#if 0
/*
 * backing device capabilities for non-mappable devices (such as NAND flash)
 * - permits private mappings, copies are taken of the data
 */
static struct backing_dev_info mtd_bdi_unmappable = {
    .capabilities   = BDI_CAP_MAP_COPY,
};

/*
 * backing device capabilities for R/O mappable devices (such as ROM)
 * - permits private mappings, copies are taken of the data
 * - permits non-writable shared mappings
 */
static struct backing_dev_info mtd_bdi_ro_mappable = {
    .capabilities   = (BDI_CAP_MAP_COPY | BDI_CAP_MAP_DIRECT |
                       BDI_CAP_EXEC_MAP | BDI_CAP_READ_MAP),
};

/*
 * backing device capabilities for writable mappable devices (such as RAM)
 * - permits private mappings, copies are taken of the data
 * - permits non-writable shared mappings
 */
static struct backing_dev_info mtd_bdi_rw_mappable = {
    .capabilities   = (BDI_CAP_MAP_COPY | BDI_CAP_MAP_DIRECT |
                       BDI_CAP_EXEC_MAP | BDI_CAP_READ_MAP |
                       BDI_CAP_WRITE_MAP),
};

static int mtd_cls_suspend(struct device *dev, pm_message_t state);
static int mtd_cls_resume(struct device *dev);
#endif

static vmm_class_t mtd_class = {
    .name = "mtd",
#if 0
    .owner = THIS_MODULE,
    .suspend = mtd_cls_suspend,
    .resume = mtd_cls_resume,
#endif
};

static RADIX_TREE(mtd_radix, GFP_ATOMIC);

/* These are exported solely for the purpose of mtd_blockdevs.c. You
   should not use them for _anything_ else */
DEFINE_MUTEX(mtd_table_mutex);
EXPORT_SYMBOL_GPL(mtd_table_mutex);

/**
 * @brief 按索引在 MTD 基数树中查找设备
 *
 * @details 直接调用 radix_tree_lookup() 在全局 mtd_radix 中查找索引 i
 *          对应的 mtd_info。该接口仅供 mtdblock 等内部模块遍历设备表使用，
 *          调用者需自行持有 mtd_table_mutex 以保证查找期间设备不被移除。
 *
 * @param[in] i 设备索引
 *
 * @return 索引对应的 MTD 设备指针；索引空闲时返回 NULL
 */

struct mtd_info *__mtd_next_device(int i)
{
    return radix_tree_lookup(&mtd_radix, i);
}

EXPORT_SYMBOL_GPL(__mtd_next_device);

static LIST_HEAD(mtd_notifiers);

#define MTD_DEVT(index) MKDEV(MTD_CHAR_MAJOR, (index) * 2)

#if 0
/**
 * @brief 设备释放回调，销毁对应的字符设备节点
 *
 * @details 从设备私有数据取出 mtd_info，按 MTD_DEVT() 计算设备号，
 *          当设备号非零时调用 device_destroy() 删除 index+1 的只读节点。
 *          当前实现位于 \#if 0 中，不会被编译。
 *
 * @param[in] dev 待释放的设备
 */
static void mtd_release(struct device *dev)
{
    struct mtd_info __maybe_unused *mtd = dev_get_drvdata(dev);
    dev_t index = MTD_DEVT(mtd->index);

    /* remove /dev/mtdXro node if needed */
    if (index)
        device_destroy(&mtd_class, index + 1);
}

/**
 * @brief MTD 设备类挂起回调
 *
 * @details 取设备的 mtd_info，存在则调用 mtd_suspend() 挂起该设备，
 *          设备未绑定 mtd_info 时直接返回 0。当前实现位于 \#if 0 中。
 *
 * @param[in] dev 设备
 * @param[in] state 电源管理消息（未使用）
 *
 * @return mtd_suspend() 的返回值，或设备为空时的 0
 */

static int mtd_cls_suspend(struct device *dev, pm_message_t state)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return mtd ? mtd_suspend(mtd) : 0;
}

/**
 * @brief MTD 设备类恢复回调
 *
 * @details 取设备的 mtd_info，存在则调用 mtd_resume() 恢复该设备，
 *          始终返回 0。当前实现位于 \#if 0 中。
 *
 * @param[in] dev 设备
 *
 * @return 恒为 0
 */

static int mtd_cls_resume(struct device *dev)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    if (mtd)
        mtd_resume(mtd);

    return 0;
}

/**
 * @brief 读取设备类型并格式化输出
 *
 * @details 将 mtd_info.type 映射为字符串（absent、ram、rom、nor、nand、
 *          dataflash、ubi、mlc-nand），未知类型输出 unknown，并通过
 *          snprintf() 以 PAGE_SIZE 为上限写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_type_show(struct device *dev,
                             struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);
    char *type;

    switch (mtd->type) {
    case MTD_ABSENT:
        type = "absent";
        break;

    case MTD_RAM:
        type = "ram";
        break;

    case MTD_ROM:
        type = "rom";
        break;

    case MTD_NORFLASH:
        type = "nor";
        break;

    case MTD_NANDFLASH:
        type = "nand";
        break;

    case MTD_DATAFLASH:
        type = "dataflash";
        break;

    case MTD_UBIVOLUME:
        type = "ubi";
        break;

    case MTD_MLCNANDFLASH:
        type = "mlc-nand";
        break;

    default:
        type = "unknown";
    }

    return snprintf(buf, PAGE_SIZE, "%s\n", type);
}
static DEVICE_ATTR(type, S_IRUGO, mtd_type_show, NULL);

/**
 * @brief 以十六进制输出设备标志位
 *
 * @details 将 mtd_info.flags 按 0x 前缀的十六进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_flags_show(struct device *dev,
                              struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "0x%lx\n", (uint64_t)mtd->flags);

}
static DEVICE_ATTR(flags, S_IRUGO, mtd_flags_show, NULL);

/**
 * @brief 以十进制输出设备总容量
 *
 * @details 将 mtd_info.size 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_size_show(struct device *dev,
                             struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%llu\n",
                    (uint64_t)mtd->size);

}
static DEVICE_ATTR(size, S_IRUGO, mtd_size_show, NULL);

/**
 * @brief 输出擦除块大小
 *
 * @details 将 mtd_info.erase_size 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_erase_size_show(struct device *dev,
                                   struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%lu\n", (uint64_t)mtd->erase_size);

}
static DEVICE_ATTR(erase_size, S_IRUGO, mtd_erase_size_show, NULL);

/**
 * @brief 输出最小写入单元大小
 *
 * @details 将 mtd_info.write_size 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_write_size_show(struct device *dev,
                                   struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%lu\n", (uint64_t)mtd->write_size);

}
static DEVICE_ATTR(write_size, S_IRUGO, mtd_write_size_show, NULL);

/**
 * @brief 输出子页大小
 *
 * @details 用 write_size 右移 subpage_shift 位得到子页大小，再按无符号
 *          十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_subpagesize_show(struct device *dev,
                                    struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);
    uint32_t subpagesize = mtd->write_size >> mtd->subpage_shift;

    return snprintf(buf, PAGE_SIZE, "%u\n", subpagesize);

}
static DEVICE_ATTR(subpagesize, S_IRUGO, mtd_subpagesize_show, NULL);

/**
 * @brief 输出 OOB 区域大小
 *
 * @details 将 mtd_info.oob_size 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_oob_size_show(struct device *dev,
                                 struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%lu\n", (uint64_t)mtd->oob_size);

}
static DEVICE_ATTR(oob_size, S_IRUGO, mtd_oob_size_show, NULL);

/**
 * @brief 输出擦除区域个数
 *
 * @details 将 mtd_info.num_erase_regions 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_num_erase_regions_show(struct device *dev,
        struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%u\n", mtd->num_erase_regions);

}
static DEVICE_ATTR(num_erase_regions, S_IRUGO, mtd_num_erase_regions_show,
                   NULL);

/**
 * @brief 输出 MTD 设备名称
 *
 * @details 将 mtd_info.name 写入缓冲区并追加换行符。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_name_show(struct device *dev,
                             struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%s\n", mtd->name);

}
static DEVICE_ATTR(name, S_IRUGO, mtd_name_show, NULL);

/**
 * @brief 输出 ECC 纠错能力
 *
 * @details 将 mtd_info.ecc_strength 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_ecc_strength_show(struct device *dev,
                                     struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%u\n", mtd->ecc_strength);
}
static DEVICE_ATTR(ecc_strength, S_IRUGO, mtd_ecc_strength_show, NULL);

/**
 * @brief 输出位翻转告警阈值
 *
 * @details 将 mtd_info.bitflip_threshold 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_bitflip_threshold_show(struct device *dev,
        struct device_attribute *attr,
        char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%u\n", mtd->bitflip_threshold);
}

/**
 * @brief 设置位翻转告警阈值
 *
 * @details 使用 kstrtouint()（自动识别 0x 前缀）解析用户输入，成功后将
 *          结果写回 mtd_info.bitflip_threshold。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[in] buf 用户输入字符串
 * @param[in] count 输入长度
 *
 * @return 成功时返回 count；解析失败时返回 kstrtouint() 的错误码
 */

static ssize_t mtd_bitflip_threshold_store(struct device *dev,
        struct device_attribute *attr,
        const char *buf, size_t count)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);
    uint32_t bitflip_threshold;
    int retval;

    retval = kstrtouint(buf, 0, &bitflip_threshold);

    if (retval)
        return retval;

    mtd->bitflip_threshold = bitflip_threshold;
    return count;
}
static DEVICE_ATTR(bitflip_threshold, S_IRUGO | S_IWUSR,
                   mtd_bitflip_threshold_show,
                   mtd_bitflip_threshold_store);

/**
 * @brief 输出 ECC 步长
 *
 * @details 将 mtd_info.ecc_step_size 按无符号十进制格式写入缓冲区。
 *
 * @param[in] dev 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字节数
 */

static ssize_t mtd_ecc_step_size_show(struct device *dev,
                                      struct device_attribute *attr, char *buf)
{
    struct mtd_info *mtd = dev_get_drvdata(dev);

    return snprintf(buf, PAGE_SIZE, "%u\n", mtd->ecc_step_size);

}
static DEVICE_ATTR(ecc_step_size, S_IRUGO, mtd_ecc_step_size_show, NULL);

static struct attribute *mtd_attrs[] = {
    &dev_attr_type.attr,
    &dev_attr_flags.attr,
    &dev_attr_size.attr,
    &dev_attr_erase_size.attr,
    &dev_attr_write_size.attr,
    &dev_attr_subpagesize.attr,
    &dev_attr_oob_size.attr,
    &dev_attr_num_erase_regions.attr,
    &dev_attr_name.attr,
    &dev_attr_ecc_strength.attr,
    &dev_attr_ecc_step_size.attr,
    &dev_attr_bitflip_threshold.attr,
    NULL,
};

static struct attribute_group mtd_group = {
    .attrs      = mtd_attrs,
};

static const struct attribute_group *mtd_groups[] = {
    &mtd_group,
    NULL,
};

static struct device_type mtd_devtype = {
    .name       = "mtd",
    .groups     = mtd_groups,
    .release    = mtd_release,
};
#endif

/**
 * @brief 向 MTD 核心注册一个设备
 *
 * @details 在 mtd_table_mutex 保护下于 mtd_radix 中寻找空闲索引并插入
 *          mtd_info，随后设置 index 与 usecount；bitflip_threshold 未指定
 *          时默认取 ecc_strength；根据 erase_size 与 write_size 是否为 2
 *          的幂计算对应的 shift 与掩码；对带 MTD_POWERUP_LOCK 的可写设备
 *          调用 mtd_unlock() 解锁（-EOPNOTSUPP 之外失败仅告警）。之后设置
 *          设备名、类与私有数据并调用 device_register()，成功则依次调用
 *          已注册通知者的 add 回调并增加模块引用计数。
 *
 * @param[in] mtd 待注册的 MTD 设备
 *
 * @return 成功返回 0；基数树无空闲索引、插入失败或设备注册失败返回 1
 */

int add_mtd_device(struct mtd_info *mtd)
{
    struct mtd_notifier * not ;
    uint64_t i, error;

#if 0

    if (!mtd->backing_dev_info) {
        switch (mtd->type) {
        case MTD_RAM:
            mtd->backing_dev_info = &mtd_bdi_rw_mappable;
            break;

        case MTD_ROM:
            mtd->backing_dev_info = &mtd_bdi_ro_mappable;
            break;

        default:
            mtd->backing_dev_info = &mtd_bdi_unmappable;
            break;
        }
    }

#endif

    BUG_ON(mtd->write_size == 0);
    mutex_lock(&mtd_table_mutex);

    /* We are protected by the lock, we can search and add in the radix
       tree */
    i = radix_tree_next_hole(&mtd_radix, 0, INT_MAX);

    if (i >= INT_MAX) {
        goto fail_locked;
    }

    if (0 != radix_tree_insert(&mtd_radix, i, mtd)) {
        goto fail_locked;
    }

    mtd->index    = i;
    mtd->usecount = 0;

    /* default value if not set by driver */
    if (mtd->bitflip_threshold == 0) {
        mtd->bitflip_threshold = mtd->ecc_strength;
    }

    if (is_power_of_2(mtd->erase_size)) {
        mtd->erase_size_shift = ffs(mtd->erase_size) - 1;
    } else {
        mtd->erase_size_shift = 0;
    }

    if (is_power_of_2(mtd->write_size)) {
        mtd->write_size_shift = ffs(mtd->write_size) - 1;
    } else {
        mtd->write_size_shift = 0;
    }

    mtd->erase_size_mask = (1 << mtd->erase_size_shift) - 1;
    mtd->write_size_mask = (1 << mtd->write_size_shift) - 1;

    /* Some chips always power up locked. Unlock them now */
    if ((mtd->flags & MTD_WRITEABLE) && (mtd->flags & MTD_POWERUP_LOCK)) {
        error = mtd_unlock(mtd, 0, mtd->size);

        if (error && error != -EOPNOTSUPP) {
            printk(KERN_WARNING "%s: unlock failed, writes may not work\n", mtd->name);
        }
    }

    /* Caller should have set dev.parent to match the
     * physical device.
     */
    /* mtd->dev.type = &mtd_devtype; */
    mtd->dev.class = &mtd_class;
    /* mtd->dev.devt = MTD_DEVT(i); */
    dev_set_name(&mtd->dev, "mtd%lu", i);
    dev_set_drvdata(&mtd->dev, mtd);

    if (device_register(&mtd->dev) != 0) {
        goto fail_added;
    }

    /* if (MTD_DEVT(i)) */
    /*  device_create(mtd->dev); */

    pr_debug("mtd: Giving out device %d to %s\n", i, mtd->name);
    /* No need to get a refcount on the module containing
       the notifier, since we hold the mtd_table_mutex */
    list_for_each_entry(not, &mtd_notifiers, list) not ->add(mtd);

    mutex_unlock(&mtd_table_mutex);
    /* We _know_ we aren't being removed, because
       our caller is still holding us here. So none
       of this try_ nonsense, and no bitching about it
       either. :) */
    __module_get(THIS_MODULE);
    return 0;

fail_added:
    radix_tree_delete(&mtd_radix, i);
fail_locked:
    mutex_unlock(&mtd_table_mutex);
    return 1;
}

/**
 * @brief 从 MTD 核心注销一个设备
 *
 * @details 在 mtd_table_mutex 保护下先确认 mtd_radix 中该索引确实指向
 *          传入设备，否则返回 -ENODEV；随后调用所有通知者的 remove 回调。
 *          若 usecount 非零则打印提示并返回 -EBUSY，设备保持注册；否则
 *          注销设备、删除基数树节点、递减模块引用计数并返回 0。
 *
 * @param[in] mtd 待注销的 MTD 设备
 *
 * @return 成功返回 0；设备索引不匹配返回 -ENODEV；仍被使用返回 -EBUSY
 */

int del_mtd_device(struct mtd_info *mtd)
{
    int ret;
    struct mtd_notifier * not ;

    mutex_lock(&mtd_table_mutex);

    if (radix_tree_lookup(&mtd_radix, mtd->index) != mtd) {
        ret = -ENODEV;
        goto out_error;
    }

    /* No need to get a refcount on the module containing
        the notifier, since we hold the mtd_table_mutex */
    list_for_each_entry(not, &mtd_notifiers, list) not ->remove(mtd);

    if (mtd->usecount) {
        printk(KERN_NOTICE "Removing MTD device #%d (%s) with use count %d\n", mtd->index, mtd->name, mtd->usecount);
        ret = -EBUSY;
    } else {
        device_unregister(&mtd->dev);

        radix_tree_delete(&mtd_radix, mtd->index);

        module_put(THIS_MODULE);
        ret = 0;
    }

out_error:
    mutex_unlock(&mtd_table_mutex);
    return ret;
}

/**
 * @brief 解析分区并注册 MTD 设备
 *
 * @details 先调用 parse_mtd_partitions() 探测分区；若未探测到（返回值
 *          不大于 0）且提供了 parts/nr_parts 回退信息，则用 kmemdup()
 *          复制一份作为分区表。探测或回退得到分区时调用
 *          add_mtd_partitions() 注册分区并释放临时分区表；否则直接调用
 *          add_mtd_device() 注册整个设备，并把其返回的 1 转换为 -ENODEV。
 *
 * @param[in] mtd 待注册的 MTD 设备
 * @param[in] types 分区解析器名称列表，NULL 表示使用默认列表
 * @param[in] parser_data 解析器私有数据
 * @param[in] parts 解析失败时使用的回退分区表
 * @param[in] nr_parts 回退分区表项数，0 表示不回退
 *
 * @return 成功返回 0 或 add_mtd_partitions() 的返回值；失败返回负错误码
 */
int mtd_device_parse_register(
    struct mtd_info *mtd, const char *const *types, struct mtd_part_parser_data *parser_data, const struct mtd_partition *parts, int nr_parts)
{
    int                   err;
    struct mtd_partition *real_parts;

    err = parse_mtd_partitions(mtd, types, &real_parts, parser_data);

    if (err <= 0 && nr_parts && parts) {
        real_parts = kmemdup(parts, sizeof(*parts) * nr_parts, GFP_KERNEL);

        if (!real_parts) {
            err = -ENOMEM;
        } else {
            err = nr_parts;
        }
    }

    if (err > 0) {
        err = add_mtd_partitions(mtd, real_parts, err);
        kfree(real_parts);
    } else if (err == 0) {
        err = add_mtd_device(mtd);

        if (err == 1) {
            err = -ENODEV;
        }
    }

    return err;
}

EXPORT_SYMBOL_GPL(mtd_device_parse_register);

/**
 * @brief 注销 MTD 主设备及其所有分区
 *
 * @details 先调用 del_mtd_partitions() 删除该主设备下的全部分区，失败则
 *          直接返回错误；若主设备尚未注册到设备模型则不重复注销，返回 0；
 *          否则调用 del_mtd_device() 完成主设备注销。
 *
 * @param[in] master 待注销的 MTD 主设备
 *
 * @return 成功返回 0；删除分区或注销主设备失败时返回负错误码
 */
int mtd_device_unregister(struct mtd_info *master)
{
    int err;

    err = del_mtd_partitions(master);

    if (err) {
        return err;
    }

    if (!device_is_registered(&master->dev)) {
        return 0;
    }

    return del_mtd_device(master);
}

EXPORT_SYMBOL_GPL(mtd_device_unregister);

/**
 * @brief 注册 MTD 设备变更通知者
 *
 * @details 在 mtd_table_mutex 保护下把通知者插入 mtd_notifiers 链表头部，
 *          增加模块引用计数，并对当前已存在的每个 MTD 设备立即调用其
 *          add 回调。
 *
 * @param[in] new 待注册的通知者
 */
void register_mtd_user(struct mtd_notifier *new)
{
    struct mtd_info *mtd;

    mutex_lock(&mtd_table_mutex);

    list_add(&new->list, &mtd_notifiers);

    __module_get(THIS_MODULE);

    mtd_for_each_device(mtd) new->add(mtd);

    mutex_unlock(&mtd_table_mutex);
}

EXPORT_SYMBOL_GPL(register_mtd_user);

/**
 * @brief 注销 MTD 设备变更通知者
 *
 * @details 在 mtd_table_mutex 保护下递减模块引用计数，对当前每个 MTD 设备
 *          调用通知者的 remove 回调，然后将其从 mtd_notifiers 链表移除。
 *
 * @param[in] old 待注销的通知者
 *
 * @return 恒为 0
 */
int unregister_mtd_user(struct mtd_notifier *old)
{
    struct mtd_info *mtd;

    mutex_lock(&mtd_table_mutex);

    module_put(THIS_MODULE);

    mtd_for_each_device(mtd) old->remove(mtd);

    list_del(&old->list);
    mutex_unlock(&mtd_table_mutex);
    return 0;
}

EXPORT_SYMBOL_GPL(unregister_mtd_user);

/**
 * @brief 按编号或地址获取并校验 MTD 设备
 *
 * @details num 为 -1 时遍历设备表查找地址等于 mtd 的设备；num 非负时按
 *          索引在基数树中查找，若同时给出 mtd 则要求两者一致，否则视为
 *          未找到。找到后调用 __get_mtd_device() 增加引用计数。
 *
 * @param[in] mtd 已知的设备地址，可为 NULL
 * @param[in] num 设备索引，-1 表示按地址查找
 *
 * @return 成功返回设备指针；未找到或获取失败时返回 ERR_PTR() 错误指针
 */
struct mtd_info *get_mtd_device(struct mtd_info *mtd, int num)
{
    struct mtd_info *ret = NULL, *other;
    int              err = -ENODEV;

    mutex_lock(&mtd_table_mutex);

    if (num == -1) {
        mtd_for_each_device(other)
        {
            if (other == mtd) {
                ret = mtd;
                break;
            }
        }
    } else if (num >= 0) {
        ret = radix_tree_lookup(&mtd_radix, num);

        if (mtd && mtd != ret) {
            ret = NULL;
        }
    }

    if (!ret) {
        ret = ERR_PTR(err);
        goto out;
    }

    err = __get_mtd_device(ret);

    if (err) {
        ret = ERR_PTR(err);
    }

out:
    mutex_unlock(&mtd_table_mutex);
    return ret;
}

EXPORT_SYMBOL_GPL(get_mtd_device);

/**
 * @brief 增加 MTD 设备引用计数
 *
 * @details 先对设备所属模块调用 try_module_get()，失败返回 -ENODEV；若设备
 *          提供 _get_device 回调则调用之，失败时释放模块引用并返回其错误；
 *          全部成功后递增 usecount。调用者需持有 mtd_table_mutex。
 *
 * @param[in] mtd MTD 设备
 *
 * @return 成功返回 0；模块不可用或 _get_device 失败时返回负错误码
 */

int __get_mtd_device(struct mtd_info *mtd)
{
    int err;

    if (!try_module_get(mtd->owner)) {
        return -ENODEV;
    }

    if (mtd->_get_device) {
        err = mtd->_get_device(mtd);

        if (err) {
            module_put(mtd->owner);
            return err;
        }
    }

    mtd->usecount++;
    return 0;
}

EXPORT_SYMBOL_GPL(__get_mtd_device);

/**
 * @brief 按名称获取并校验 MTD 设备
 *
 * @details 在 mtd_table_mutex 保护下遍历设备表，用 strcmp() 匹配设备名，
 *          找到后调用 __get_mtd_device() 增加引用计数。
 *
 * @param[in] name 设备名称
 *
 * @return 成功返回设备指针；未找到或获取失败时返回 ERR_PTR() 错误指针
 */
struct mtd_info *get_mtd_device_nm(const char *name)
{
    int              err = -ENODEV;
    struct mtd_info *mtd = NULL, *other;

    mutex_lock(&mtd_table_mutex);

    mtd_for_each_device(other)
    {
        if (!strcmp(name, other->name)) {
            mtd = other;
            break;
        }
    }

    if (!mtd) {
        goto out_unlock;
    }

    err = __get_mtd_device(mtd);

    if (err) {
        goto out_unlock;
    }

    mutex_unlock(&mtd_table_mutex);
    return mtd;

out_unlock:
    mutex_unlock(&mtd_table_mutex);
    return ERR_PTR(err);
}

EXPORT_SYMBOL_GPL(get_mtd_device_nm);

/**
 * @brief 释放 MTD 设备引用
 *
 * @details 在 mtd_table_mutex 保护下调用 __put_mtd_device() 完成计数递减。
 *
 * @param[in] mtd 待释放的 MTD 设备
 */

void put_mtd_device(struct mtd_info *mtd)
{
    mutex_lock(&mtd_table_mutex);
    __put_mtd_device(mtd);
    mutex_unlock(&mtd_table_mutex);
}

EXPORT_SYMBOL_GPL(put_mtd_device);

/**
 * @brief 递减 MTD 设备引用计数
 *
 * @details 递减 usecount 并在其为负时触发 BUG_ON；若设备提供 _put_device
 *          回调则调用之，最后释放所属模块的引用。调用者需持有
 *          mtd_table_mutex。
 *
 * @param[in] mtd MTD 设备
 */

void __put_mtd_device(struct mtd_info *mtd)
{
    --mtd->usecount;
    BUG_ON(mtd->usecount < 0);

    if (mtd->_put_device) {
        mtd->_put_device(mtd);
    }

    module_put(mtd->owner);
}

EXPORT_SYMBOL_GPL(__put_mtd_device);

/**
 * @brief 启动一次擦除操作
 *
 * @details 校验擦除区间 addr/len 是否位于 [0, size] 内，非可写设备返回
 *          -EROFS；随后把 fail_addr 置为 MTD_FAIL_ADDR_UNKNOWN。长度为 0
 *          时直接把状态置为 MTD_ERASE_DONE 并同步调用回调后返回 0，否则
 *          委托设备驱动的 _erase 回调执行异步擦除。
 *
 * @param[in] mtd MTD 设备
 * @param[in,out] instr 擦除请求，回调与状态由驱动填写
 *
 * @return 成功返回 0；越界返回 -EINVAL；设备只读返回 -EROFS；
 *         否则返回 _erase 的错误码
 */
int mtd_erase(struct mtd_info *mtd, struct erase_info *instr)
{
    if (instr->addr > mtd->size || instr->len > mtd->size - instr->addr) {
        return -EINVAL;
    }

    if (!(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    instr->fail_addr = MTD_FAIL_ADDR_UNKNOWN;

    if (!instr->len) {
        instr->state = MTD_ERASE_DONE;
        mtd_erase_callback(instr);
        return 0;
    }

    return mtd->_erase(mtd, instr);
}

EXPORT_SYMBOL_GPL(mtd_erase);

#if 0
/**
 * @brief 获取设备物理地址的直写映射（XIP）
 *
 * @details 先把 retlen 清零、virt 置 NULL，并在提供 phys 时将其置 0；设备
 *          不支持 _point 时返回 -EOPNOTSUPP，区间越界返回 -EINVAL，长度
 *          为 0 直接返回 0，否则委托 _point 完成映射。当前实现位于
 *          \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 映射长度
 * @param[out] retlen 实际映射长度
 * @param[out] virt 映射后的虚拟地址
 * @param[out] phys 映射后的物理地址，可为 NULL
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL
 */
int mtd_point(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen,
              void **virt, resource_size_t *phys)
{
    *retlen = 0;
    *virt = NULL;

    if (phys)
        *phys = 0;

    if (!mtd->_point)
        return -EOPNOTSUPP;

    if (from < 0 || from > mtd->size || len > mtd->size - from)
        return -EINVAL;

    if (!len)
        return 0;

    return mtd->_point(mtd, from, len, retlen, virt, phys);
}
EXPORT_SYMBOL_GPL(mtd_point);

/**
 * @brief 解除 mtd_point() 建立的映射
 *
 * @details 参数校验后委托设备的 _unpoint 回调解除指定区间的映射；长度为 0
 *          时直接返回 0。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 映射长度
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL
 *
 * @note 属代码现状，本批仅登记不改。能力检查误用了 _point 而非 _unpoint，
 *       当驱动只实现 _point 时会对空的 _unpoint 解引用。
 */
int mtd_unpoint(struct mtd_info *mtd, loff_t from, size_t len)
{
    if (!mtd->_point)
        return -EOPNOTSUPP;

    if (from < 0 || from > mtd->size || len > mtd->size - from)
        return -EINVAL;

    if (!len)
        return 0;

    return mtd->_unpoint(mtd, from, len);
}
EXPORT_SYMBOL_GPL(mtd_unpoint);

/**
 * @brief 为 NOMMU 映射获取设备地址
 *
 * @details 校验 offset/len 未超出设备范围后，委托 _get_unmapped_area 返回
 *          偏移映射到的地址。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] len 映射长度
 * @param[in] offset 设备内偏移
 * @param[in] flags 映射标志
 *
 * @return 映射地址；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL
 */
uint64_t mtd_get_unmapped_area(struct mtd_info *mtd, uint64_t len,
                               uint64_t offset, uint64_t flags)
{
    if (!mtd->_get_unmapped_area)
        return -EOPNOTSUPP;

    if (offset > mtd->size || len > mtd->size - offset)
        return -EINVAL;

    return mtd->_get_unmapped_area(mtd, len, offset, flags);
}
EXPORT_SYMBOL_GPL(mtd_get_unmapped_area);
#endif

/**
 * @brief 从 MTD 设备读取数据
 *
 * @details 先将 retlen 清零并校验读取区间，长度为零直接返回 0；随后调用
 *          设备 _read 回调，驱动在无错误时返回本次读取中单个 ECC 区域
 *          修正的最大位翻转数。设备未配置 ECC 时忽略该值，否则当位翻转
 *          数达到 bitflip_threshold 时返回 -EUCLEAN 提示数据已退化。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 读取长度
 * @param[out] retlen 实际读取长度
 * @param[out] buf 数据缓冲区
 *
 * @return 成功返回 0；越界返回 -EINVAL；位翻转超阈值返回 -EUCLEAN；
 *         否则返回 _read 的错误码
 */

int mtd_read(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, uint8_t *buf)
{
    int ret_code;
    *retlen = 0;

    if (from < 0 || from > mtd->size || len > mtd->size - from) {
        return -EINVAL;
    }

    if (!len) {
        return 0;
    }

    /*
     * In the absence of an error, drivers return a non-negative integer
     * representing the maximum number of bitflips that were corrected on
     * any one ecc region (if applicable; zero otherwise).
     */
    ret_code = mtd->_read(mtd, from, len, retlen, buf);

    if (unlikely(ret_code < 0)) {
        return ret_code;
    }

    if (mtd->ecc_strength == 0) {
        return 0; /* device lacks ecc */
    }

    return ret_code >= mtd->bitflip_threshold ? -EUCLEAN : 0;
}

EXPORT_SYMBOL_GPL(mtd_read);

/**
 * @brief 向 MTD 设备写入数据
 *
 * @details 先将 retlen 清零并校验写入区间；设备无 _write 回调或未设置
 *          MTD_WRITEABLE 时返回 -EROFS；长度为零直接返回 0，否则委托
 *          _write 完成写入。
 *
 * @param[in] mtd MTD 设备
 * @param[in] to 起始偏移
 * @param[in] len 写入长度
 * @param[out] retlen 实际写入长度
 * @param[in] buf 数据缓冲区
 *
 * @return 成功返回 0；越界返回 -EINVAL；只读返回 -EROFS；
 *         否则返回 _write 的错误码
 */

int mtd_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf)
{
    *retlen = 0;

    if (to < 0 || to > mtd->size || len > mtd->size - to) {
        return -EINVAL;
    }

    if (!mtd->_write || !(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    if (!len) {
        return 0;
    }

    return mtd->_write(mtd, to, len, retlen, buf);
}

EXPORT_SYMBOL_GPL(mtd_write);

/**
 * @brief 崩溃前的紧急写入
 *
 * @details 供系统即将 panic、必须完成写入的场景使用。设备未提供
 *          _panic_write 时返回 -EOPNOTSUPP；随后校验区间与
 *          MTD_WRITEABLE 标志，长度为零直接返回 0，否则调用 _panic_write。
 *          该路径允许破坏锁和延时，但不得睡眠。
 *
 * @param[in] mtd MTD 设备
 * @param[in] to 起始偏移
 * @param[in] len 写入长度
 * @param[out] retlen 实际写入长度
 * @param[in] buf 数据缓冲区
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL；
 *         只读返回 -EROFS；否则返回 _panic_write 的错误码
 */
int mtd_panic_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf)
{
    *retlen = 0;

    if (!mtd->_panic_write) {
        return -EOPNOTSUPP;
    }

    if (to < 0 || to > mtd->size || len > mtd->size - to) {
        return -EINVAL;
    }

    if (!(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    if (!len) {
        return 0;
    }

    return mtd->_panic_write(mtd, to, len, retlen, buf);
}

EXPORT_SYMBOL_GPL(mtd_panic_write);

/**
 * @brief 读取数据与带外（OOB）区域
 *
 * @details 先把 ops 的 retlen 与 oob_ret_len 清零；设备无 _read_oob 时返回
 *          -EOPNOTSUPP。调用 _read_oob 后，若返回负值直接透传；设备无 ECC
 *          时忽略位翻转数，否则位翻转数达到 bitflip_threshold 时返回
 *          -EUCLEAN。读取模式与长度由 ops 中的字段描述。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in,out] ops OOB 操作描述，输出实际读写长度
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；位翻转超阈值返回 -EUCLEAN；
 *         否则返回 _read_oob 的错误码
 */

int mtd_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
    int ret_code;
    ops->retlen = ops->oob_ret_len = 0;

    if (!mtd->_read_oob) {
        return -EOPNOTSUPP;
    }

    /*
     * In cases where ops->data_buffer != NULL, mtd->_read_oob() has semantics
     * similar to mtd->_read(), returning a non-negative integer
     * representing max bitflips. In other cases, mtd->_read_oob() may
     * return -EUCLEAN. In all cases, perform similar logic to mtd_read().
     */
    ret_code = mtd->_read_oob(mtd, from, ops);

    if (unlikely(ret_code < 0)) {
        return ret_code;
    }

    if (mtd->ecc_strength == 0) {
        return 0; /* device lacks ecc */
    }

    return ret_code >= mtd->bitflip_threshold ? -EUCLEAN : 0;
}

EXPORT_SYMBOL_GPL(mtd_read_oob);

#if 0
/**
 * @brief 获取出厂保护寄存器信息
 *
 * @details 设备无 _get_fact_prot_info 时返回 -EOPNOTSUPP，len 为 0 时返回
 *          0，否则委托该回调填写 OTP 区域信息。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[out] buf OTP 信息缓冲区
 * @param[in] len 缓冲区长度
 *
 * @return 成功返回写入的条目数；不支持返回 -EOPNOTSUPP
 */
int mtd_get_fact_prot_info(struct mtd_info *mtd, struct otp_info *buf,
                           size_t len)
{
    if (!mtd->_get_fact_prot_info)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_get_fact_prot_info(mtd, buf, len);
}
EXPORT_SYMBOL_GPL(mtd_get_fact_prot_info);

/**
 * @brief 读取出厂保护寄存器内容
 *
 * @details 先将 retlen 清零；设备无 _read_fact_prot_reg 时返回 -EOPNOTSUPP，
 *          len 为 0 时返回 0，否则委托该回调执行只读的一次性可编程区域
 *          读取。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 读取长度
 * @param[out] retlen 实际读取长度
 * @param[out] buf 数据缓冲区
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；否则返回回调错误码
 */

int mtd_read_fact_prot_reg(struct mtd_info *mtd, loff_t from, size_t len,
                           size_t *retlen, uint8_t *buf)
{
    *retlen = 0;

    if (!mtd->_read_fact_prot_reg)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_read_fact_prot_reg(mtd, from, len, retlen, buf);
}
EXPORT_SYMBOL_GPL(mtd_read_fact_prot_reg);

/**
 * @brief 获取用户保护寄存器信息
 *
 * @details 设备无 _get_user_prot_info 时返回 -EOPNOTSUPP，len 为 0 时返回
 *          0，否则委托该回调填写用户 OTP 区域信息。当前实现位于
 *          \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[out] buf OTP 信息缓冲区
 * @param[in] len 缓冲区长度
 *
 * @return 成功返回写入的条目数；不支持返回 -EOPNOTSUPP
 */

int mtd_get_user_prot_info(struct mtd_info *mtd, struct otp_info *buf,
                           size_t len)
{
    if (!mtd->_get_user_prot_info)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_get_user_prot_info(mtd, buf, len);
}
EXPORT_SYMBOL_GPL(mtd_get_user_prot_info);

/**
 * @brief 读取用户保护寄存器内容
 *
 * @details 先将 retlen 清零；设备无 _read_user_prot_reg 时返回
 *          -EOPNOTSUPP，len 为 0 时返回 0，否则委托该回调读取用户 OTP
 *          区域。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 读取长度
 * @param[out] retlen 实际读取长度
 * @param[out] buf 数据缓冲区
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；否则返回回调错误码
 */

int mtd_read_user_prot_reg(struct mtd_info *mtd, loff_t from, size_t len,
                           size_t *retlen, uint8_t *buf)
{
    *retlen = 0;

    if (!mtd->_read_user_prot_reg)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_read_user_prot_reg(mtd, from, len, retlen, buf);
}
EXPORT_SYMBOL_GPL(mtd_read_user_prot_reg);

/**
 * @brief 写入用户保护寄存器内容
 *
 * @details 先将 retlen 清零；设备无 _write_user_prot_reg 时返回
 *          -EOPNOTSUPP，len 为 0 时返回 0，否则委托该回调写入用户 OTP
 *          区域。当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] to 起始偏移
 * @param[in] len 写入长度
 * @param[out] retlen 实际写入长度
 * @param[in] buf 数据缓冲区
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；否则返回回调错误码
 */

int mtd_write_user_prot_reg(struct mtd_info *mtd, loff_t to, size_t len,
                            size_t *retlen, uint8_t *buf)
{
    *retlen = 0;

    if (!mtd->_write_user_prot_reg)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_write_user_prot_reg(mtd, to, len, retlen, buf);
}
EXPORT_SYMBOL_GPL(mtd_write_user_prot_reg);

/**
 * @brief 锁定用户保护寄存器区域
 *
 * @details 设备无 _lock_user_prot_reg 时返回 -EOPNOTSUPP，len 为 0 时返回
 *          0，否则委托该回调永久锁定 [from, from+len) 区间。当前实现位于
 *          \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] from 起始偏移
 * @param[in] len 锁定长度
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；否则返回回调错误码
 */

int mtd_lock_user_prot_reg(struct mtd_info *mtd, loff_t from, size_t len)
{
    if (!mtd->_lock_user_prot_reg)
        return -EOPNOTSUPP;

    if (!len)
        return 0;

    return mtd->_lock_user_prot_reg(mtd, from, len);
}
EXPORT_SYMBOL_GPL(mtd_lock_user_prot_reg);
#endif

/**
 * @brief 锁定芯片上的指定区域
 *
 * @details 设备无 _lock 回调时返回 -EOPNOTSUPP；区间越界返回 -EINVAL；
 *          长度为 0 直接返回 0，否则委托 _lock 执行锁定。
 *
 * @param[in] mtd MTD 设备
 * @param[in] ofs 起始偏移
 * @param[in] len 锁定长度
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL；
 *         否则返回 _lock 的错误码
 */
int mtd_lock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    if (!mtd->_lock) {
        return -EOPNOTSUPP;
    }

    if (ofs < 0 || ofs > mtd->size || len > mtd->size - ofs) {
        return -EINVAL;
    }

    if (!len) {
        return 0;
    }

    return mtd->_lock(mtd, ofs, len);
}

EXPORT_SYMBOL_GPL(mtd_lock);

/**
 * @brief 解锁芯片上的指定区域
 *
 * @details 设备无 _unlock 回调时返回 -EOPNOTSUPP；区间越界返回 -EINVAL；
 *          长度为 0 直接返回 0，否则委托 _unlock 执行解锁。
 *
 * @param[in] mtd MTD 设备
 * @param[in] ofs 起始偏移
 * @param[in] len 解锁长度
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL；
 *         否则返回 _unlock 的错误码
 */

int mtd_unlock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    if (!mtd->_unlock) {
        return -EOPNOTSUPP;
    }

    if (ofs < 0 || ofs > mtd->size || len > mtd->size - ofs) {
        return -EINVAL;
    }

    if (!len) {
        return 0;
    }

    return mtd->_unlock(mtd, ofs, len);
}

EXPORT_SYMBOL_GPL(mtd_unlock);

/**
 * @brief 查询指定区域是否被锁定
 *
 * @details 设备无 _is_locked 回调时返回 -EOPNOTSUPP；区间越界返回
 *          -EINVAL；长度为 0 直接返回 0，否则委托 _is_locked 查询。
 *
 * @param[in] mtd MTD 设备
 * @param[in] ofs 起始偏移
 * @param[in] len 查询长度
 *
 * @return 1 表示已锁定，0 表示未锁定；不支持返回 -EOPNOTSUPP；
 *         越界返回 -EINVAL；否则返回 _is_locked 的错误码
 */

int mtd_is_locked(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    if (!mtd->_is_locked) {
        return -EOPNOTSUPP;
    }

    if (ofs < 0 || ofs > mtd->size || len > mtd->size - ofs) {
        return -EINVAL;
    }

    if (!len) {
        return 0;
    }

    return mtd->_is_locked(mtd, ofs, len);
}

EXPORT_SYMBOL_GPL(mtd_is_locked);

/**
 * @brief 查询指定块是否为坏块
 *
 * @details 设备未实现 _block_isbad 时按无坏块处理直接返回 0；偏移越界
 *          返回 -EINVAL，否则委托 _block_isbad 查询。
 *
 * @param[in] mtd MTD 设备
 * @param[in] ofs 块内任意偏移
 *
 * @return 1 表示坏块，0 表示好块或设备不支持坏块管理；越界返回 -EINVAL；
 *         否则返回 _block_isbad 的错误码
 */

int mtd_block_isbad(struct mtd_info *mtd, loff_t ofs)
{
    if (!mtd->_block_isbad) {
        return 0;
    }

    if (ofs < 0 || ofs > mtd->size) {
        return -EINVAL;
    }

    return mtd->_block_isbad(mtd, ofs);
}

EXPORT_SYMBOL_GPL(mtd_block_isbad);

/**
 * @brief 将指定块标记为坏块
 *
 * @details 设备无 _block_markbad 回调时返回 -EOPNOTSUPP；偏移越界返回
 *          -EINVAL；设备只读返回 -EROFS；否则委托 _block_markbad 写入
 *          坏块标记。
 *
 * @param[in] mtd MTD 设备
 * @param[in] ofs 块内任意偏移
 *
 * @return 成功返回 0；不支持返回 -EOPNOTSUPP；越界返回 -EINVAL；
 *         只读返回 -EROFS；否则返回 _block_markbad 的错误码
 */

int mtd_block_markbad(struct mtd_info *mtd, loff_t ofs)
{
    if (!mtd->_block_markbad) {
        return -EOPNOTSUPP;
    }

    if (ofs < 0 || ofs > mtd->size) {
        return -EINVAL;
    }

    if (!(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    return mtd->_block_markbad(mtd, ofs);
}

EXPORT_SYMBOL_GPL(mtd_block_markbad);

#if 0
/**
 * @brief 默认的分散写入实现
 *
 * @details 按顺序遍历 vecs 中的每个向量，跳过长度为 0 的项，逐段调用
 *          mtd_write() 并在成功后把写偏移前移；累计实际写入长度。遇到
 *          错误或短写立即停止，最后把累计长度写回 retlen。当前实现位于
 *          \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] vecs 待写入向量数组
 * @param[in] count 向量个数
 * @param[in] to 起始偏移
 * @param[out] retlen 累计写入长度
 *
 * @return 成功返回 0；否则返回 mtd_write() 的错误码
 */
static int default_mtd_writev(struct mtd_info *mtd, const struct kvec *vecs,
                              uint64_t count, loff_t to, size_t *retlen)
{
    uint64_t i;
    size_t totlen = 0, thislen;
    int ret = 0;

    for (i = 0; i < count; i++) {
        if (!vecs[i].iov_len)
            continue;

        ret = mtd_write(mtd, to, vecs[i].iov_len, &thislen,
                        vecs[i].iov_base);
        totlen += thislen;

        if (ret || thislen != vecs[i].iov_len)
            break;

        to += vecs[i].iov_len;
    }

    *retlen = totlen;
    return ret;
}

/**
 * @brief 向量方式的 MTD 写入
 *
 * @details 先将 retlen 清零；设备不可写返回 -EROFS。设备未提供 _writev
 *          时退回到 default_mtd_writev() 逐段写入，否则委托 _writev。
 *          当前实现位于 \#if 0 中。
 *
 * @param[in] mtd MTD 设备
 * @param[in] vecs 待写入向量数组
 * @param[in] count 向量个数
 * @param[in] to 起始偏移
 * @param[out] retlen 累计写入长度
 *
 * @return 成功返回 0；只读返回 -EROFS；否则返回具体写入实现的错误码
 */
int mtd_writev(struct mtd_info *mtd, const struct kvec *vecs,
               uint64_t count, loff_t to, size_t *retlen)
{
    *retlen = 0;

    if (!(mtd->flags & MTD_WRITEABLE))
        return -EROFS;

    if (!mtd->_writev)
        return default_mtd_writev(mtd, vecs, count, to, retlen);

    return mtd->_writev(mtd, vecs, count, to, retlen);
}
EXPORT_SYMBOL_GPL(mtd_writev);

/**
 * @brief 申请不超过指定大小的连续内核缓冲区
 *
 * @details 先把请求大小限制到 KMALLOC_MAX_SIZE，并取 write_size 与
 *          PAGE_SIZE 的较大值作为最小分配粒度。当请求大于该粒度时，使用
 *          禁止告警、回收与重试的 GFP 标志反复尝试 kmalloc()，失败就
 *          减半并按 write_size 对齐后重试；循环结束后以 GFP_KERNEL 做
 *          最后一次兜底分配。实际分配大小写回 size。
 *
 * @param[in] mtd MTD 设备，用其 write_size 作为对齐粒度
 * @param[in,out] size 期望大小，返回实际分配大小
 *
 * @return 成功返回缓冲区地址；分配失败返回 NULL
 */
void *mtd_kmalloc_up_to(const struct mtd_info *mtd, size_t *size)
{
    gfp_t flags = __GFP_NOWARN | __GFP_WAIT |
                  __GFP_NORETRY | __GFP_NO_KSWAPD;
    size_t min_alloc = max_t(size_t, mtd->write_size, PAGE_SIZE);
    void *kbuf;

    *size = min_t(size_t, *size, KMALLOC_MAX_SIZE);

    while (*size > min_alloc) {
        kbuf = kmalloc(*size, flags);

        if (kbuf)
            return kbuf;

        *size >>= 1;
        *size = ALIGN(*size, mtd->write_size);
    }

    /*
     * For the last resort allocation allow 'kmalloc()' to do all sorts of
     * things (write-back, dropping caches, etc) by using GFP_KERNEL.
     */
    return kmalloc(*size, GFP_KERNEL);
}
EXPORT_SYMBOL_GPL(mtd_kmalloc_up_to);

/*====================================================================*/
/**
 * @brief 初始化并注册一个 MTD 后备设备信息
 *
 * @details 先调用 bdi_init()，成功后再调用 bdi_register() 以 name 注册；
 *          任一步失败都调用 bdi_destroy() 回收资源。当前实现位于
 *          \#if 0 中。
 *
 * @param[in,out] bdi 待初始化的后备设备信息
 * @param[in] name 注册名称
 *
 * @return 成功返回 0；失败返回相应错误码
 */

static int __init mtd_bdi_init(struct backing_dev_info *bdi, const char *name)
{
    int ret;

    ret = bdi_init(bdi);

    if (!ret)
        ret = bdi_register(bdi, NULL, "%s", name);

    if (ret)
        bdi_destroy(bdi);

    return ret;
}

static struct proc_dir_entry *proc_mtd;
#endif

/**
 * @brief 初始化 MTD 子系统
 *
 * @details 注册 mtd 设备类，失败则直接跳到错误处理；随后初始化 MTD 字符
 *          设备层，失败时注销已注册的设备类。后备设备信息与 proc 节点的
 *          初始化当前位于 \#if 0 中，不会执行。
 *
 * @return 成功返回 0；设备类或字符设备层初始化失败时返回负错误码
 */

int __init init_mtd(void)
{
    int ret;

    ret = class_register(&mtd_class);

    if (ret) {
        goto err_reg;
    }

#if 0
    ret = mtd_bdi_init(&mtd_bdi_unmappable, "mtd-unmap");

    if (ret)
        goto err_bdi1;

    ret = mtd_bdi_init(&mtd_bdi_ro_mappable, "mtd-romap");

    if (ret)
        goto err_bdi2;

    ret = mtd_bdi_init(&mtd_bdi_rw_mappable, "mtd-rwmap");

    if (ret)
        goto err_bdi3;

    proc_mtd = proc_create("mtd", 0, NULL, &mtd_proc_ops);

#endif
    ret = init_mtdchar();

    if (ret) {
        /* goto out_procfs; */
        goto err_bdi1;
    }

    return 0;
#if 0
out_procfs:

    if (proc_mtd)
        remove_proc_entry("mtd", NULL);

err_bdi3:
    bdi_destroy(&mtd_bdi_ro_mappable);
err_bdi2:
    bdi_destroy(&mtd_bdi_unmappable);
#endif
err_bdi1:
    class_unregister(&mtd_class);
err_reg:
    pr_err("Error registering mtd class or bdi: %d\n", ret);
    return ret;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











void __exit cleanup_mtd(void)
{
    cleanup_mtdchar();
#if 0

    if (proc_mtd)
        remove_proc_entry("mtd", NULL);

#endif
    class_unregister(&mtd_class);
#if 0
    bdi_destroy(&mtd_bdi_unmappable);
    bdi_destroy(&mtd_bdi_ro_mappable);
    bdi_destroy(&mtd_bdi_rw_mappable);
#endif
}

VMM_DECLARE_MODULE2(mtd, "MTD Core", "Jimmy Durand Wesolowski", "GPL", MTD_IPRIORITY, init_mtd, cleanup_mtd);

#if 0
module_init(init_mtd);
module_exit(cleanup_mtd);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("David Woodhouse <dwmw2@infradead.org>");
MODULE_DESCRIPTION("Core MTD registration and access routines");
#endif
