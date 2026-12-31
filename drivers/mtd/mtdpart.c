/*
 * Simple MTD partitioning layer
 *
 * Copyright © 2000 Nicolas Pitre <nico@fluxnic.net>
 * Copyright © 2002 Thomas Gleixner <gleixner@linutronix.de>
 * Copyright © 2000-2010 David Woodhouse <dwmw2@infradead.org>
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
 * @file mtdpart.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Simple MTD partitioning layer, taken from the
 * drivers/mtd/mtdpart.c Linux 3.13.6 kernel.
 */

#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/kmod.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/slab.h>
#include <linux/types.h>

#include <linux/string.h>

#include "mtdcore.h"

/* Our partition linked list */
static LIST_HEAD(mtd_partitions);
static DEFINE_MUTEX(mtd_partitions_mutex);

/* Our partition node structure */
struct mtd_part {
    struct mtd_info  mtd;
    struct mtd_info *master;
    uint64_t         offset;
    list_head_t      list;
};

/*
 * Given a pointer to the MTD object in the mtd_part structure, we can retrieve
 * the pointer to that structure with this macro.
 */
#define PART(x) ((struct mtd_part *)(x))

/**
 * @brief 分区读回调：把偏移平移后转发给主设备
 *
 * @details 记录主设备读之前的 ECC 统计，直接调用主设备的 _read（绕过 mtd_read
 *          包装），随后按返回码类型把主设备 ECC 统计的增量累加到分区统计：
 *          不可纠正错误累加 failed，其余情况累加 corrected。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 分区内读取偏移
 * @param[in] len 读取字节数
 * @param[out] retlen 实际读取字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 主设备 _read 的返回值，负值表示失败，非负值表示纠正的位翻转数
 */

static int part_read(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, uint8_t *buf)
{
    struct mtd_part      *part = PART(mtd);
    struct mtd_ecc_status stats;
    int                   res;

    stats = part->master->ecc_status;
    res   = part->master->_read(part->master, from + part->offset, len, retlen, buf);

    if (unlikely(mtd_is_eccerr(res))) {
        mtd->ecc_status.failed += part->master->ecc_status.failed - stats.failed;
    } else {
        mtd->ecc_status.corrected += part->master->ecc_status.corrected - stats.corrected;
    }

    return res;
}

/**
 * @brief 分区 point 回调：把偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] from 分区内起始偏移
 * @param[in] len 映射长度
 * @param[out] retlen 实际映射的字节数
 * @param[out] virt 映射得到的虚拟地址
 * @param[out] phys 映射得到的物理地址，可为 NULL
 *
 * @return 主设备 _point 的返回值
 */

static int part_point(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, void **virt, resource_size_t *phys)
{
    struct mtd_part *part = PART(mtd);

    return part->master->_point(part->master, from + part->offset, len, retlen, virt, phys);
}

/**
 * @brief 分区 unpoint 回调：把偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] from 分区内起始偏移
 * @param[in] len 解除映射的长度
 *
 * @return 主设备 _unpoint 的返回值
 */

static int part_unpoint(struct mtd_info *mtd, loff_t from, size_t len)
{
    struct mtd_part *part = PART(mtd);

    return part->master->_unpoint(part->master, from + part->offset, len);
}

#if 0
/**
 * @brief 分区未映射区域查询（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：把分区偏移加到 offset 上后转发给主设备的
 *          _get_unmapped_area。
 *
 * @param[in] mtd 分区设备
 * @param[in] len 映射长度
 * @param[in] offset 分区内偏移
 * @param[in] flags 映射标志
 *
 * @return 主设备返回的地址
 */

static uint64_t part_get_unmapped_area(struct mtd_info *mtd,
                                       uint64_t len,
                                       uint64_t offset,
                                       uint64_t flags)
{
    struct mtd_part *part = PART(mtd);

    offset += part->offset;
    return part->master->_get_unmapped_area(part->master, len, offset,
                                            flags);
}
#endif

/**
 * @brief 分区 OOB 读回调
 *
 * @details 先做边界校验：起始偏移不得越过分区末尾；若带数据缓冲区，数据读取
 *          范围必须落在分区内；若带 OOB 缓冲区，按 AUTO_OOB 模式取 oob_avail、
 *          否则取 oob_size 作为每页 OOB 长度，用剩余页数乘以该长度校验
 *          oob_offset + oob_len 不越界。校验通过后平移偏移转发给主设备，并按
 *          返回码更新分区的位翻转/ECC 失败计数。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 分区内起始偏移
 * @param[in,out] ops OOB 操作参数，返回时 retlen 与 oob_ret_len 被填写
 *
 * @return 0 或位翻转错误码表示成功读取；-EINVAL 表示越界；其余为主设备错误码
 */

static int part_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
    struct mtd_part *part = PART(mtd);
    int              res;

    if (from >= mtd->size) {
        return -EINVAL;
    }

    if (ops->data_buffer && from + ops->len > mtd->size) {
        return -EINVAL;
    }

    /*
     * If OOB is also requested, make sure that we do not read past the end
     * of this partition.
     */
    if (ops->oob_buffer) {
        size_t len, pages;

        if (ops->mode == MTD_OPS_AUTO_OOB) {
            len = mtd->oob_avail;
        } else {
            len = mtd->oob_size;
        }

        pages = mtd_div_by_ws(mtd->size, mtd);
        pages -= mtd_div_by_ws(from, mtd);

        if (ops->oob_offset + ops->oob_len > pages * len) {
            return -EINVAL;
        }
    }

    res = part->master->_read_oob(part->master, from + part->offset, ops);

    if (unlikely(res)) {
        if (mtd_is_bitflip(res)) {
            mtd->ecc_status.corrected++;
        }

        if (mtd_is_eccerr(res)) {
            mtd->ecc_status.failed++;
        }
    }

    return res;
}

#if 0
/**
 * @brief 读取用户保护区（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _read_user_prot_reg，
 *          注意未对 from 做分区偏移平移。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 读取偏移
 * @param[in] len 读取字节数
 * @param[out] retlen 实际读取字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 主设备回调的返回值
 */

static int part_read_user_prot_reg(struct mtd_info *mtd, loff_t from,
                                   size_t len, size_t *retlen, uint8_t *buf)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_read_user_prot_reg(part->master, from, len,
            retlen, buf);
}

/**
 * @brief 获取用户保护区信息（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _get_user_prot_info。
 *
 * @param[in] mtd 分区设备
 * @param[out] buf 接收 otp_info 的缓冲区
 * @param[in] len 缓冲区长度
 *
 * @return 主设备回调的返回值
 */

static int part_get_user_prot_info(struct mtd_info *mtd,
                                   struct otp_info *buf, size_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_get_user_prot_info(part->master, buf, len);
}

/**
 * @brief 读取出厂保护区（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _read_fact_prot_reg，
 *          未做分区偏移平移。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 读取偏移
 * @param[in] len 读取字节数
 * @param[out] retlen 实际读取字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 主设备回调的返回值
 */

static int part_read_fact_prot_reg(struct mtd_info *mtd, loff_t from,
                                   size_t len, size_t *retlen, uint8_t *buf)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_read_fact_prot_reg(part->master, from, len,
            retlen, buf);
}

/**
 * @brief 获取出厂保护区信息（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _get_fact_prot_info。
 *
 * @param[in] mtd 分区设备
 * @param[out] buf 接收 otp_info 的缓冲区
 * @param[in] len 缓冲区长度
 *
 * @return 主设备回调的返回值
 */

static int part_get_fact_prot_info(struct mtd_info *mtd, struct otp_info *buf,
                                   size_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_get_fact_prot_info(part->master, buf, len);
}
#endif

/**
 * @brief 分区写回调：把偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] to 分区内写入偏移
 * @param[in] len 写入字节数
 * @param[out] retlen 实际写入字节数
 * @param[in] buf 待写入数据
 *
 * @return 主设备 _write 的返回值
 */

static int part_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_write(part->master, to + part->offset, len, retlen, buf);
}

/**
 * @brief 分区紧急写回调：把偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] to 分区内写入偏移
 * @param[in] len 写入字节数
 * @param[out] retlen 实际写入字节数
 * @param[in] buf 待写入数据
 *
 * @return 主设备 _panic_write 的返回值
 */

static int part_panic_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_panic_write(part->master, to + part->offset, len, retlen, buf);
}

/**
 * @brief 分区 OOB 写回调
 *
 * @details 校验起始偏移不越过分区末尾，且带数据缓冲区时写入范围落在分区内，
 *          然后平移偏移转发给主设备的 _write_oob。
 *
 * @param[in] mtd 分区设备
 * @param[in] to 分区内起始偏移
 * @param[in,out] ops OOB 操作参数
 *
 * @return 0 表示成功；-EINVAL 表示越界；其余为主设备错误码
 */

static int part_write_oob(struct mtd_info *mtd, loff_t to, struct mtd_oob_ops *ops)
{
    struct mtd_part *part = PART(mtd);

    if (to >= mtd->size) {
        return -EINVAL;
    }

    if (ops->data_buffer && to + ops->len > mtd->size) {
        return -EINVAL;
    }

    return part->master->_write_oob(part->master, to + part->offset, ops);
}

#if 0
/**
 * @brief 写用户保护区（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _write_user_prot_reg。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 写入偏移
 * @param[in] len 写入字节数
 * @param[out] retlen 实际写入字节数
 * @param[in] buf 待写入数据
 *
 * @return 主设备回调的返回值
 */

static int part_write_user_prot_reg(struct mtd_info *mtd, loff_t from,
                                    size_t len, size_t *retlen, uint8_t *buf)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_write_user_prot_reg(part->master, from, len,
            retlen, buf);
}

/**
 * @brief 锁定用户保护区（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：直接转发主设备的 _lock_user_prot_reg。
 *
 * @param[in] mtd 分区设备
 * @param[in] from 锁定起始偏移
 * @param[in] len 锁定长度
 *
 * @return 主设备回调的返回值
 */

static int part_lock_user_prot_reg(struct mtd_info *mtd, loff_t from,
                                   size_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_lock_user_prot_reg(part->master, from, len);
}

/**
 * @brief 分区向量写回调（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：把偏移平移后转发主设备的 _writev。
 *
 * @param[in] mtd 分区设备
 * @param[in] vecs iovec 数组
 * @param[in] count iovec 个数
 * @param[in] to 分区内写入偏移
 * @param[out] retlen 实际写入字节数
 *
 * @return 主设备回调的返回值
 */

static int part_writev(struct mtd_info *mtd, const struct kvec *vecs,
                       uint64_t count, loff_t to, size_t *retlen)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_writev(part->master, vecs, count,
                                 to + part->offset, retlen);
}
#endif

/**
 * @brief 分区擦除回调：把地址平移后转发给主设备
 *
 * @details 先把 instr->addr 加上分区偏移再调用主设备 _erase；失败时把
 *          fail_addr 与 addr 都减去分区偏移，恢复为分区内地址。成功时 addr
 *          保持主设备内地址，由 mtd_erase_callback 在回调前再减去分区偏移。
 *
 * @param[in] mtd 分区设备
 * @param[in,out] instr 擦除请求，addr 被临时平移
 *
 * @return 主设备 _erase 的返回值，负值表示失败
 */

static int part_erase(struct mtd_info *mtd, struct erase_info *instr)
{
    struct mtd_part *part = PART(mtd);
    int              ret;

    instr->addr += part->offset;
    ret = part->master->_erase(part->master, instr);

    if (ret) {
        if (instr->fail_addr != MTD_FAIL_ADDR_UNKNOWN) {
            instr->fail_addr -= part->offset;
        }

        instr->addr -= part->offset;
    }

    return ret;
}

/**
 * @brief 擦除完成后统一回调入口，必要时把地址换回分区内地址
 *
 * @details 若发起擦除的是分区设备（instr->mtd 的 _erase 为 part_erase），先把
 *          fail_addr 与 addr 减去分区偏移；随后若调用者提供了回调则调用它。
 *
 * @param[in,out] instr 擦除请求
 */

void mtd_erase_callback(struct erase_info *instr)
{
    if (instr->mtd->_erase == part_erase) {
        struct mtd_part *part = PART(instr->mtd);

        if (instr->fail_addr != MTD_FAIL_ADDR_UNKNOWN) {
            instr->fail_addr -= part->offset;
        }

        instr->addr -= part->offset;
    }

    if (instr->callback) {
        instr->callback(instr);
    }
}

EXPORT_SYMBOL_GPL(mtd_erase_callback);

/**
 * @brief 分区加锁回调：偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] ofs 分区内起始偏移
 * @param[in] len 加锁长度
 *
 * @return 主设备 _lock 的返回值
 */

static int part_lock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_lock(part->master, ofs + part->offset, len);
}

/**
 * @brief 分区解锁回调：偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] ofs 分区内起始偏移
 * @param[in] len 解锁长度
 *
 * @return 主设备 _unlock 的返回值
 */

static int part_unlock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_unlock(part->master, ofs + part->offset, len);
}

/**
 * @brief 分区锁定状态查询：偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] ofs 分区内起始偏移
 * @param[in] len 查询长度
 *
 * @return 主设备 _is_locked 的返回值，非 0 表示已锁定
 */

static int part_is_locked(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_is_locked(part->master, ofs + part->offset, len);
}

/**
 * @brief 分区同步回调，转发给主设备的 _sync
 *
 * @param[in] mtd 分区设备
 */

static void part_sync(struct mtd_info *mtd)
{
    struct mtd_part *part = PART(mtd);
    part->master->_sync(part->master);
}

/**
 * @brief 分区挂起回调，转发给主设备的 _suspend
 *
 * @param[in] mtd 分区设备
 *
 * @return 主设备 _suspend 的返回值
 */

static int part_suspend(struct mtd_info *mtd)
{
    struct mtd_part *part = PART(mtd);
    return part->master->_suspend(part->master);
}

/**
 * @brief 分区恢复回调，转发给主设备的 _resume
 *
 * @param[in] mtd 分区设备
 */

static void part_resume(struct mtd_info *mtd)
{
    struct mtd_part *part = PART(mtd);
    part->master->_resume(part->master);
}

/**
 * @brief 分区坏块查询：偏移平移后转发给主设备
 *
 * @param[in] mtd 分区设备
 * @param[in] ofs 分区内偏移
 *
 * @return 非 0 表示坏块；0 表示好块
 */

static int part_block_isbad(struct mtd_info *mtd, loff_t ofs)
{
    struct mtd_part *part = PART(mtd);
    ofs += part->offset;
    return part->master->_block_isbad(part->master, ofs);
}

/**
 * @brief 分区坏块标记：偏移平移后转发给主设备
 *
 * @details 调用主设备 _block_markbad，成功时把分区的坏块计数加一。
 *
 * @param[in] mtd 分区设备
 * @param[in] ofs 分区内偏移
 *
 * @return 0 表示成功；其余为主设备错误码
 */

static int part_block_markbad(struct mtd_info *mtd, loff_t ofs)
{
    struct mtd_part *part = PART(mtd);
    int              res;

    ofs += part->offset;
    res = part->master->_block_markbad(part->master, ofs);

    if (!res) {
        mtd->ecc_status.badblocks++;
    }

    return res;
}

/**
 * @brief 释放分区名与分区结构
 *
 * @param[in] p 待释放的分区，其 mtd.name 必须由 kstrdup 分配
 */

static inline void free_partition(struct mtd_part *p)
{
    kfree(p->mtd.name);
    kfree(p);
}

/**
 * @brief 注销并销毁挂在指定主设备上的全部分区
 *
 * @details 持分区链表锁遍历，对主设备匹配的分区调用 del_mtd_device；成功则从
 *          链表摘除并释放，失败则记录错误码并保留该分区继续处理其它分区。
 *
 * @param[in] master 主设备
 *
 * @return 0 表示全部分区处理成功；否则为最后一次失败的 del_mtd_device 错误码
 */

int del_mtd_partitions(struct mtd_info *master)
{
    struct mtd_part *slave, *next;
    int              ret, err = 0;

    mutex_lock(&mtd_partitions_mutex);

    list_for_each_entry_safe(slave, next, &mtd_partitions, list) if (slave->master == master)
    {
        ret = del_mtd_device(&slave->mtd);

        if (ret < 0) {
            err = ret;
            continue;
        }

        list_del(&slave->list);
        free_partition(slave);
    }

    mutex_unlock(&mtd_partitions_mutex);

    return err;
}

/**
 * @brief 依据分区描述构造一个分区 MTD 对象（不注册）
 *
 * @details 分配分区结构与分区名副本，从主设备继承类型、标志（按 mask_flags 掩
 *          掉）、写粒度、OOB 与 ECC 信息，并按主设备具备的回调挂接读、写、擦除、
 *          OOB、锁、坏块等转发函数。随后解析 offset 中的特殊值：APPEND 接在
 *          cur_offset 之后；NXTBLK 向上对齐到下一个擦除块；RETAIN 从设备末尾
 *          倒推大小（空间不足则告警并按零长度保留占位）。SIZ_FULL 取剩余全部
 *          空间。最后做越界与截断检查，按主设备的擦除区信息为分区选出擦除大小，
 *          未按擦除块对齐的读写分区会被强制改为只读，并统计分区内坏块数量。
 *
 * @param[in] master 主设备
 * @param[in] part 分区描述
 * @param[in] partno 分区序号，-1 表示动态添加的分区
 * @param[in] cur_offset 当前已分配到的偏移，供 APPEND/NXTBLK/RETAIN 使用
 *
 * @return 成功返回初始化好的分区结构；内存不足返回 ERR_PTR(-ENOMEM)
 */

static struct mtd_part *allocate_partition(struct mtd_info *master, const struct mtd_partition *part, int partno, uint64_t cur_offset)
{
    struct mtd_part *slave;
    char            *name;

    /* allocate the partition structure */
    slave = kzalloc(sizeof(*slave), GFP_KERNEL);
    name  = kstrdup(part->name, GFP_KERNEL);

    if (!name || !slave) {
        printk(KERN_ERR "memory allocation error while creating partitions for \"%s\"\n", master->name);
        kfree(name);
        kfree(slave);
        return ERR_PTR(-ENOMEM);
    }

    /* set up the MTD object for this partition */
    slave->mtd.type              = master->type;
    slave->mtd.flags             = master->flags & ~part->mask_flags;
    slave->mtd.size              = part->size;
    slave->mtd.write_size        = master->write_size;
    slave->mtd.write_buffer_size = master->write_buffer_size;
    slave->mtd.oob_size          = master->oob_size;
    slave->mtd.oob_avail         = master->oob_avail;
    slave->mtd.subpage_shift     = master->subpage_shift;

    slave->mtd.name              = name;
    slave->mtd.owner             = master->owner;
    /* slave->mtd.backing_dev_info = master->backing_dev_info; */

    /* NOTE:  we don't arrange MTDs as a tree; it'd be error-prone
     * to have the same data be in two different partitions.
     */
    slave->mtd.dev.parent        = master->dev.parent;

    slave->mtd._read             = part_read;
    slave->mtd._write            = part_write;

    if (master->_panic_write) {
        slave->mtd._panic_write = part_panic_write;
    }

    if (master->_point && master->_unpoint) {
        slave->mtd._point   = part_point;
        slave->mtd._unpoint = part_unpoint;
    }

    /* if (master->_get_unmapped_area) */
    /*  slave->mtd._get_unmapped_area = part_get_unmapped_area; */
    if (master->_read_oob) {
        slave->mtd._read_oob = part_read_oob;
    }

    if (master->_write_oob) {
        slave->mtd._write_oob = part_write_oob;
    }

#if 0

    if (master->_read_user_prot_reg)
        slave->mtd._read_user_prot_reg = part_read_user_prot_reg;

    if (master->_read_fact_prot_reg)
        slave->mtd._read_fact_prot_reg = part_read_fact_prot_reg;

    if (master->_write_user_prot_reg)
        slave->mtd._write_user_prot_reg = part_write_user_prot_reg;

    if (master->_lock_user_prot_reg)
        slave->mtd._lock_user_prot_reg = part_lock_user_prot_reg;

    if (master->_get_user_prot_info)
        slave->mtd._get_user_prot_info = part_get_user_prot_info;

    if (master->_get_fact_prot_info)
        slave->mtd._get_fact_prot_info = part_get_fact_prot_info;

#endif

    if (master->_sync) {
        slave->mtd._sync = part_sync;
    }

    if (!partno && !master->dev.class && master->_suspend && master->_resume) {
        slave->mtd._suspend = part_suspend;
        slave->mtd._resume  = part_resume;
    }

#if 0

    if (master->_writev)
        slave->mtd._writev = part_writev;

#endif

    if (master->_lock) {
        slave->mtd._lock = part_lock;
    }

    if (master->_unlock) {
        slave->mtd._unlock = part_unlock;
    }

    if (master->_is_locked) {
        slave->mtd._is_locked = part_is_locked;
    }

    if (master->_block_isbad) {
        slave->mtd._block_isbad = part_block_isbad;
    }

    if (master->_block_markbad) {
        slave->mtd._block_markbad = part_block_markbad;
    }

    slave->mtd._erase = part_erase;
    slave->master     = master;
    slave->offset     = part->offset;

    if (slave->offset == MTDPART_OFS_APPEND) {
        slave->offset = cur_offset;
    }

    if (slave->offset == MTDPART_OFS_NXTBLK) {
        slave->offset = cur_offset;

        if (mtd_mod_by_eb(cur_offset, master) != 0) {
            /* Round up to next erase_size */
            slave->offset = (mtd_div_by_eb(cur_offset, master) + 1) * master->erase_size;
            printk(
                KERN_NOTICE "Moving partition %d: "
                            "0x%012llx -> 0x%012llx\n",
                partno, (uint64_t)cur_offset, (uint64_t)slave->offset);
        }
    }

    if (slave->offset == MTDPART_OFS_RETAIN) {
        slave->offset = cur_offset;

        if (master->size - slave->offset >= slave->mtd.size) {
            slave->mtd.size = master->size - slave->offset - slave->mtd.size;
        } else {
            printk(
                KERN_ERR "mtd partition \"%s\" doesn't have enough space: %#llx < %#llx, disabled\n", part->name, master->size - slave->offset,
                slave->mtd.size);
            /* register to preserve ordering */
            goto out_register;
        }
    }

    if (slave->mtd.size == MTDPART_SIZ_FULL) {
        slave->mtd.size = master->size - slave->offset;
    }

    printk(KERN_NOTICE "0x%012llx-0x%012llx : \"%s\"\n", (uint64_t)slave->offset, (uint64_t)(slave->offset + slave->mtd.size), slave->mtd.name);

    /* let's do some sanity checks */
    if (slave->offset >= master->size) {
        /* let's register it anyway to preserve ordering */
        slave->offset   = 0;
        slave->mtd.size = 0;
        printk(KERN_ERR "mtd: partition \"%s\" is out of reach -- disabled\n", part->name);
        goto out_register;
    }

    if (slave->offset + slave->mtd.size > master->size) {
        slave->mtd.size = master->size - slave->offset;
        printk(
            KERN_WARNING "mtd: partition \"%s\" extends beyond the end of device \"%s\" -- size truncated to %#llx\n", part->name, master->name,
            (uint64_t)slave->mtd.size);
    }

    if (master->num_erase_regions > 1) {
        /* Deal with variable erase size stuff */
        int                           i, max = master->num_erase_regions;
        uint64_t                      end     = slave->offset + slave->mtd.size;
        struct mtd_erase_region_info *regions = master->erase_regions;

        /* Find the first erase regions which is part of this
         * partition. */
        for (i = 0; i < max && regions[i].offset <= slave->offset; i++) {
        }

        /* The loop searched for the region _behind_ the first one */
        if (i > 0) {
            i--;
        }

        /* Pick biggest erase_size */
        for (; i < max && regions[i].offset < end; i++) {
            if (slave->mtd.erase_size < regions[i].erase_size) {
                slave->mtd.erase_size = regions[i].erase_size;
            }
        }

        BUG_ON(slave->mtd.erase_size == 0);
    } else {
        /* Single erase size */
        slave->mtd.erase_size = master->erase_size;
    }

    if ((slave->mtd.flags & MTD_WRITEABLE) && mtd_mod_by_eb(slave->offset, &slave->mtd)) {
        /* Doesn't start on a boundary of major erase size */
        /* FIXME: Let it be writable if it is on a boundary of
         * _minor_ erase size though */
        slave->mtd.flags &= ~MTD_WRITEABLE;
        printk(KERN_WARNING "mtd: partition \"%s\" doesn't start on an erase block boundary -- force read-only\n", part->name);
    }

    if ((slave->mtd.flags & MTD_WRITEABLE) && mtd_mod_by_eb(slave->mtd.size, &slave->mtd)) {
        slave->mtd.flags &= ~MTD_WRITEABLE;
        printk(KERN_WARNING "mtd: partition \"%s\" doesn't end on an erase block -- force read-only\n", part->name);
    }

    slave->mtd.ecc_layout        = master->ecc_layout;
    slave->mtd.ecc_step_size     = master->ecc_step_size;
    slave->mtd.ecc_strength      = master->ecc_strength;
    slave->mtd.bitflip_threshold = master->bitflip_threshold;

    if (master->_block_isbad) {
        uint64_t offs = 0;

        while (offs < slave->mtd.size) {
            if (mtd_block_isbad(master, offs + slave->offset)) {
                slave->mtd.ecc_status.badblocks++;
            }

            offs += slave->mtd.erase_size;
        }
    }

out_register:
    return slave;
}

/**
 * @brief 动态添加一个分区并注册为 MTD 设备
 *
 * @details 仅接受直接偏移（拒绝 APPEND/NXTBLK），length 为 SIZ_FULL 时取剩余
 *          空间，长度非正则拒绝；构造分区描述并调用 allocate_partition，然后在
 *          分区链表锁内检查新分区是否与同一主设备上已有分区的起点或终点重叠，
 *          重叠则释放并返回 -EINVAL；否则挂入链表并调用 add_mtd_device 注册。
 *
 * @param[in] master 主设备
 * @param[in] name 分区名，会被复制
 * @param[in] offset 分区起始偏移
 * @param[in] length 分区长度，或 MTDPART_SIZ_FULL
 *
 * @return 0 表示成功；-EINVAL 表示参数非法或与已有分区重叠；其余为分配或注册
 *         错误码
 */

int mtd_add_partition(struct mtd_info *master, char *name, long long offset, long long length)
{
    struct mtd_partition part;
    struct mtd_part     *p, *new;
    uint64_t             start, end;
    int                  ret = 0;

    /* the direct offset is expected */
    if (offset == MTDPART_OFS_APPEND || offset == MTDPART_OFS_NXTBLK) {
        return -EINVAL;
    }

    if (length == MTDPART_SIZ_FULL) {
        length = master->size - offset;
    }

    if (length <= 0) {
        return -EINVAL;
    }

    part.name       = name;
    part.size       = length;
    part.offset     = offset;
    part.mask_flags = 0;
    part.ecc_layout = NULL;

    new             = allocate_partition(master, &part, -1, offset);

    if (IS_ERR(new)) {
        return PTR_ERR(new);
    }

    start = offset;
    end   = offset + length;

    mutex_lock(&mtd_partitions_mutex);

    list_for_each_entry(p, &mtd_partitions, list) if (p->master == master)
    {
        if ((start >= p->offset) && (start < (p->offset + p->mtd.size))) {
            goto err_inv;
        }

        if ((end >= p->offset) && (end < (p->offset + p->mtd.size))) {
            goto err_inv;
        }
    }

    list_add(&new->list, &mtd_partitions);
    mutex_unlock(&mtd_partitions_mutex);

    add_mtd_device(&new->mtd);

    return ret;
err_inv:
    mutex_unlock(&mtd_partitions_mutex);
    free_partition(new);
    return -EINVAL;
}

EXPORT_SYMBOL_GPL(mtd_add_partition);

/**
 * @brief 删除指定主设备上编号为 partno 的分区
 *
 * @details 持分区链表锁查找同时匹配主设备与 mtd.index 的分区，找到后调用
 *          del_mtd_device，成功则从链表摘除并释放；失败则保留分区并返回错误。
 *
 * @param[in] master 主设备
 * @param[in] partno 分区编号（即该分区 MTD 的 index）
 *
 * @return 0 表示成功；-EINVAL 表示未找到或删除失败
 */

int mtd_del_partition(struct mtd_info *master, int partno)
{
    struct mtd_part *slave, *next;
    int              ret = -EINVAL;

    mutex_lock(&mtd_partitions_mutex);

    list_for_each_entry_safe(slave, next, &mtd_partitions, list) if ((slave->master == master) && (slave->mtd.index == partno))
    {
        ret = del_mtd_device(&slave->mtd);

        if (ret < 0) {
            break;
        }

        list_del(&slave->list);
        free_partition(slave);
        break;
    }

    mutex_unlock(&mtd_partitions_mutex);

    return ret;
}

EXPORT_SYMBOL_GPL(mtd_del_partition);

/**
 * @brief 按分区表批量创建并注册分区
 *
 * @details 依次为每个描述调用 allocate_partition，成功后挂入全局分区链表并
 *          调用 add_mtd_device 注册，同时把 cur_offset 推进到该分区末尾，供
 *          后续 APPEND/NXTBLK/RETAIN 使用。
 *
 * @param[in] master 主设备
 * @param[in] parts 分区描述数组
 * @param[in] nbparts 分区个数
 *
 * @return 0 表示成功；否则为 allocate_partition 返回的错误码
 */

int add_mtd_partitions(struct mtd_info *master, const struct mtd_partition *parts, int nbparts)
{
    struct mtd_part *slave;
    uint64_t         cur_offset = 0;
    int              i;

    printk(KERN_NOTICE "Creating %d MTD partitions on \"%s\":\n", nbparts, master->name);

    for (i = 0; i < nbparts; i++) {
        slave = allocate_partition(master, parts + i, i, cur_offset);

        if (IS_ERR(slave)) {
            return PTR_ERR(slave);
        }

        mutex_lock(&mtd_partitions_mutex);
        list_add(&slave->list, &mtd_partitions);
        mutex_unlock(&mtd_partitions_mutex);

        add_mtd_device(&slave->mtd);

        cur_offset = slave->offset + slave->mtd.size;
    }

    return 0;
}

static DEFINE_SPINLOCK(part_parser_lock);
static LIST_HEAD(part_parsers);

/**
 * @brief 按名称查找分区解析器并增加其模块引用
 *
 * @details 在解析器链表锁内遍历，找到名字相同且 try_module_get 成功的解析器后
 *          返回；调用者用完后需通过 put_partition_parser 释放引用。
 *
 * @param[in] name 解析器名称
 *
 * @return 找到返回解析器指针；否则返回 NULL
 */

static struct mtd_part_parser *get_partition_parser(const char *name)
{
    struct mtd_part_parser *p, *ret = NULL;

    spin_lock(&part_parser_lock);

    list_for_each_entry(p, &part_parsers, list) if (!strcmp(p->name, name) && try_module_get(p->owner))
    {
        ret = p;
        break;
    }

    spin_unlock(&part_parser_lock);

    return ret;
}

#define put_partition_parser(p)                                                                                                                      \
    do {                                                                                                                                             \
        module_put((p)->owner);                                                                                                                      \
    } while (0)

/**
 * @brief 注册一个分区解析器
 *
 * @details 在解析器链表锁内把解析器加入全局链表。
 *
 * @param[in] p 待注册的解析器
 *
 * @return 恒为 0
 */

int register_mtd_parser(struct mtd_part_parser *p)
{
    spin_lock(&part_parser_lock);
    list_add(&p->list, &part_parsers);
    spin_unlock(&part_parser_lock);

    return 0;
}

EXPORT_SYMBOL_GPL(register_mtd_parser);

/**
 * @brief 注销一个分区解析器
 *
 * @details 在解析器链表锁内把解析器从全局链表摘除。
 *
 * @param[in] p 待注销的解析器
 *
 * @return 恒为 0
 */

int deregister_mtd_parser(struct mtd_part_parser *p)
{
    spin_lock(&part_parser_lock);
    list_del(&p->list);
    spin_unlock(&part_parser_lock);
    return 0;
}

EXPORT_SYMBOL_GPL(deregister_mtd_parser);

/*
 * Do not forget to update 'parse_mtd_partitions()' kerneldoc comment if you
 * are changing this array!
 */
static const char *const default_mtd_part_types[] = {"cmdlinepart", "ofpart", NULL};

/**
 * @brief 依次尝试各分区解析器，解析主设备上的分区
 *
 * @details types 为 NULL 时使用默认列表（cmdlinepart、ofpart）。按顺序取用
 *          解析器并调用其 parse_fn，直到某个解析器返回正数（找到分区）为止；
 *          解析器不可用时跳过。找到分区后打印数量并停止尝试。
 *
 * @param[in] master 主设备
 * @param[in] types 解析器名称数组，以 NULL 结尾，可为 NULL
 * @param[out] pparts 找到的分区描述数组
 * @param[in] data 传给解析器的附加数据
 *
 * @return 找到的分区数（正数）；0 表示没有找到；负值为错误码
 */
int parse_mtd_partitions(struct mtd_info *master, const char *const *types, struct mtd_partition **pparts, struct mtd_part_parser_data *data)
{
    struct mtd_part_parser *parser;
    int                     ret = 0;

    if (!types) {
        types = default_mtd_part_types;
    }

    for (; ret <= 0 && *types; types++) {
        parser = get_partition_parser(*types);

        /* if (!parser && !request_module("%s", *types)) */
        /*  parser = get_partition_parser(*types); */
        if (!parser) {
            continue;
        }

        ret = (*parser->parse_fn)(master, pparts, data);
        put_partition_parser(parser);

        if (ret > 0) {
            printk(KERN_NOTICE "%d %s partitions found on MTD device %s\n", ret, parser->name, master->name);
            break;
        }
    }

    return ret;
}

/**
 * @brief 判断给定 MTD 设备是否为分区
 *
 * @details 在分区链表锁内遍历，比较 mtd 指针是否等于某个分区的内嵌 mtd。
 *
 * @param[in] mtd 待判断的 MTD 设备
 *
 * @return 1 表示是分区，0 表示不是
 */

int mtd_is_partition(const struct mtd_info *mtd)
{
    struct mtd_part *part;
    int              ispart = 0;

    mutex_lock(&mtd_partitions_mutex);

    list_for_each_entry(part, &mtd_partitions, list) if (&part->mtd == mtd)
    {
        ispart = 1;
        break;
    }

    mutex_unlock(&mtd_partitions_mutex);

    return ispart;
}

EXPORT_SYMBOL_GPL(mtd_is_partition);

/**
 * @brief 取得设备所在的整片 flash 容量
 *
 * @details 非分区设备直接返回自身大小；分区设备返回其主设备的容量。
 *
 * @param[in] mtd MTD 设备（分区或主设备）
 *
 * @return 整片 flash 的字节数
 */
uint64_t mtd_get_device_size(const struct mtd_info *mtd)
{
    if (!mtd_is_partition(mtd)) {
        return mtd->size;
    }

    return PART(mtd)->master->size;
}

EXPORT_SYMBOL_GPL(mtd_get_device_size);
