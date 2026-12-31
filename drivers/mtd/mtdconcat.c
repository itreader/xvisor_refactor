/**
 * @file drivers/mtd/mtdconcat.c
 * @brief 中文简要说明
 */
/*
 * MTD device concatenation layer
 *
 * Copyright © 2002 Robert Kaiser <rkaiser@sysgo.de>
 * Copyright © 2002-2010 David Woodhouse <dwmw2@infradead.org>
 *
 * NAND support by Christian Gan <cgan@iders.ca>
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
 */

#include <linux/backing-dev.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/types.h>

#include <linux/mtd/concat.h>
#include <linux/mtd/mtd.h>

#include <asm/div64.h>

/*
 * Our storage structure:
 * Subdev points to an array of pointers to struct mtd_info objects
 * which is allocated along with this structure
 *
 */
struct mtd_concat {
    struct mtd_info   mtd;
    int               num_subdev;
    struct mtd_info **subdev;
};

/*
 * how to calculate the size required for the above structure,
 * including the pointer array subdev points to:
 */
#define SIZEOF_STRUCT_MTD_CONCAT(num_subdev) ((sizeof(struct mtd_concat) + (num_subdev) * sizeof(struct mtd_info *)))

/*
 * Given a pointer to the MTD object in the mtd_concat structure,
 * we can retrieve the pointer to that structure with this macro.
 */
#define CONCAT(x)                            ((struct mtd_concat *)(x))

/**
 * @brief 拼接设备的读回调：跨子设备分段读取
 *
 * @details 按顺序遍历子设备，把全局偏移 from 换算成各子设备内偏移；单次读取
 *          长度取 len 与子设备剩余空间的较小值，读满后推进 buf 并把 from 归零。
 *          对子设备返回的错误区分处理：不可纠正 ECC 错误累加 failed 并保留错误
 *          码，可纠正位翻转累加 corrected 但只在尚无错误时记录，其它错误立即
 *          返回。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] from 全局读取偏移
 * @param[in] len 读取字节数
 * @param[out] retlen 各子设备实际读取字节数之和
 * @param[out] buf 接收缓冲区
 *
 * @return 0 或位翻转错误码表示完成；子设备的其它错误原样返回；
 *         请求范围超出设备总容量时返回 -EINVAL
 */

static int concat_read(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, uint8_t *buf)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                ret    = 0, err;
    int                i;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        size_t           size, retsize;

        if (from >= subdev->size) {
            /* Not destined for this subdev */
            size = 0;
            from -= subdev->size;
            continue;
        }

        if (from + len > subdev->size) {
            /* First part goes into this subdev */
            size = subdev->size - from;
        } else {
            /* Entire transaction goes into this subdev */
            size = len;
        }

        err = mtd_read(subdev, from, size, &retsize, buf);

        /* Save information about bitflips! */
        if (unlikely(err)) {
            if (mtd_is_eccerr(err)) {
                mtd->ecc_status.failed++;
                ret = err;
            } else if (mtd_is_bitflip(err)) {
                mtd->ecc_status.corrected++;

                /* Do not overwrite -EBADMSG !! */
                if (!ret) {
                    ret = err;
                }
            } else {
                return err;
            }
        }

        *retlen += retsize;
        len -= size;

        if (len == 0) {
            return ret;
        }

        buf += size;
        from = 0;
    }

    return -EINVAL;
}

/**
 * @brief 拼接设备的写回调：跨子设备分段写入
 *
 * @details 逐个定位包含当前偏移的子设备，按子设备剩余空间切分长度后调用
 *          mtd_write；任一子设备出错立即中断并返回该错误，全部写完后返回 0。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] to 全局写入偏移
 * @param[in] len 写入字节数
 * @param[out] retlen 实际写入字节数之和
 * @param[in] buf 待写入数据
 *
 * @return 0 表示全部写完；子设备错误码表示失败；-EINVAL 表示范围越界
 */

static int concat_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                err    = -EINVAL;
    int                i;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        size_t           size, retsize;

        if (to >= subdev->size) {
            size = 0;
            to -= subdev->size;
            continue;
        }

        if (to + len > subdev->size) {
            size = subdev->size - to;
        } else {
            size = len;
        }

        err = mtd_write(subdev, to, size, &retsize, buf);

        if (err) {
            break;
        }

        *retlen += retsize;
        len -= size;

        if (len == 0) {
            break;
        }

        err = -EINVAL;
        buf += size;
        to = 0;
    }

    return err;
}

#if 0
static int
/**
 * @brief 拼接设备的分段向量写回调（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中，仅作为参考实现保留：先统计所有 iovec 的
 *          总长度并按 write_size 校验对齐，再复制 iovec 数组，按子设备边界
 *          截断当前 iovec 后调用 mtd_writev，最后修正剩余 iovec 的基址与长度。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] vecs 待写入的 iovec 数组
 * @param[in] count iovec 个数
 * @param[in] to 全局写入偏移
 * @param[out] retlen 实际写入字节数
 *
 * @return 0 表示成功；-EINVAL 表示对齐或范围非法；-ENOMEM 表示复制失败
 */
concat_writev(struct mtd_info *mtd, const struct kvec *vecs,
              uint64_t count, loff_t to, size_t * retlen)
{
    struct mtd_concat *concat = CONCAT(mtd);
    struct kvec *vecs_copy;
    uint64_t entry_low, entry_high;
    size_t total_len = 0;
    int i;
    int err = -EINVAL;

    /* Calculate total length of data */
    for (i = 0; i < count; i++)
        total_len += vecs[i].iov_len;

    /* Check alignment */
    if (mtd->write_size > 1) {
        uint64_t __to = to;

        if (do_div(__to, mtd->write_size) || (total_len % mtd->write_size))
            return -EINVAL;
    }

    /* make a copy of vecs */
    vecs_copy = kmemdup(vecs, sizeof(struct kvec) * count, GFP_KERNEL);

    if (!vecs_copy)
        return -ENOMEM;

    entry_low = 0;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        size_t size, wsize, retsize, old_iov_len;

        if (to >= subdev->size) {
            to -= subdev->size;
            continue;
        }

        size = min_t(uint64_t, total_len, subdev->size - to);
        wsize = size; /* store for future use */

        entry_high = entry_low;

        while (entry_high < count) {
            if (size <= vecs_copy[entry_high].iov_len)
                break;

            size -= vecs_copy[entry_high++].iov_len;
        }

        old_iov_len = vecs_copy[entry_high].iov_len;
        vecs_copy[entry_high].iov_len = size;

        err = mtd_writev(subdev, &vecs_copy[entry_low],
                         entry_high - entry_low + 1, to, &retsize);

        vecs_copy[entry_high].iov_len = old_iov_len - size;
        vecs_copy[entry_high].iov_base += size;

        entry_low = entry_high;

        if (err)
            break;

        *retlen += retsize;
        total_len -= wsize;

        if (total_len == 0)
            break;

        err = -EINVAL;
        to = 0;
    }

    kfree(vecs_copy);
    return err;
}
#endif

/**
 * @brief 拼接设备的 OOB 读回调
 *
 * @details 复制一份 mtd_oob_ops 逐子设备推进：按子设备剩余空间截断数据长度，
 *          调用 mtd_read_oob 后累加数据与 OOB 的实际长度，并按 ECC 错误类型
 *          更新统计；随后按剩余数据/OOB 长度调整下一次的缓冲区指针。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] from 全局读取偏移
 * @param[in,out] ops OOB 操作参数，返回时更新 retlen 与 oob_ret_len
 *
 * @return 0 或位翻转错误码表示完成；其它子设备错误原样返回；越界返回 -EINVAL
 *
 * @note 属代码现状，本批仅登记不改：推进 oob_buffer 时用的是累计值
 *       ops->oob_ret_len 而非本次的 devops.oob_ret_len，多子设备时会越界推进。
 */

static int concat_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
    struct mtd_concat *concat = CONCAT(mtd);
    struct mtd_oob_ops devops = *ops;
    int                i, err, ret = 0;

    ops->retlen = ops->oob_ret_len = 0;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if (from >= subdev->size) {
            from -= subdev->size;
            continue;
        }

        /* partial read ? */
        if (from + devops.len > subdev->size) {
            devops.len = subdev->size - from;
        }

        err = mtd_read_oob(subdev, from, &devops);
        ops->retlen += devops.retlen;
        ops->oob_ret_len += devops.oob_ret_len;

        /* Save information about bitflips! */
        if (unlikely(err)) {
            if (mtd_is_eccerr(err)) {
                mtd->ecc_status.failed++;
                ret = err;
            } else if (mtd_is_bitflip(err)) {
                mtd->ecc_status.corrected++;

                /* Do not overwrite -EBADMSG !! */
                if (!ret) {
                    ret = err;
                }
            } else {
                return err;
            }
        }

        if (devops.data_buffer) {
            devops.len = ops->len - ops->retlen;

            if (!devops.len) {
                return ret;
            }

            devops.data_buffer += devops.retlen;
        }

        if (devops.oob_buffer) {
            devops.oob_len = ops->oob_len - ops->oob_ret_len;

            if (!devops.oob_len) {
                return ret;
            }

            devops.oob_buffer += ops->oob_ret_len;
        }

        from = 0;
    }

    return -EINVAL;
}

/**
 * @brief 拼接设备的 OOB 写回调
 *
 * @details 先检查超级设备是否可写，再复制一份 mtd_oob_ops 逐子设备推进，按
 *          子设备剩余空间截断长度后调用 mtd_write_oob，出错立即返回；成功后
 *          更新累计长度并调整缓冲区指针。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] to 全局写入偏移
 * @param[in,out] ops OOB 操作参数，返回时更新 retlen 与 oob_ret_len
 *
 * @return 0 表示写完；-EROFS 表示设备不可写；子设备错误原样返回；
 *         越界返回 -EINVAL
 *
 * @note 属代码现状，本批仅登记不改：累加数据长度时误用了 devops.oob_ret_len，
 *       导致 ops->retlen 始终无法反映已写数据量。
 */

static int concat_write_oob(struct mtd_info *mtd, loff_t to, struct mtd_oob_ops *ops)
{
    struct mtd_concat *concat = CONCAT(mtd);
    struct mtd_oob_ops devops = *ops;
    int                i, err;

    if (!(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    ops->retlen = ops->oob_ret_len = 0;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if (to >= subdev->size) {
            to -= subdev->size;
            continue;
        }

        /* partial write ? */
        if (to + devops.len > subdev->size) {
            devops.len = subdev->size - to;
        }

        err = mtd_write_oob(subdev, to, &devops);
        ops->retlen += devops.oob_ret_len;

        if (err) {
            return err;
        }

        if (devops.data_buffer) {
            devops.len = ops->len - ops->retlen;

            if (!devops.len) {
                return 0;
            }

            devops.data_buffer += devops.retlen;
        }

        if (devops.oob_buffer) {
            devops.oob_len = ops->oob_len - ops->oob_ret_len;

            if (!devops.oob_len) {
                return 0;
            }

            devops.oob_buffer += devops.oob_ret_len;
        }

        to = 0;
    }

    return -EINVAL;
}

/**
 * @brief 擦除完成回调，唤醒等待中的执行上下文
 *
 * @details 直接唤醒当前 vcpu 的等待队列。erase_info 的 private 字段虽在
 *          concat_dev_erase 中被填为栈上等待队列，但这里并未使用它。
 *
 * @param[in] instr 擦除请求，未被使用
 */

static void concat_erase_callback(struct erase_info *instr)
{
    /* wake_up((wait_queue_head_t *) instr->private); */
    vmm_waitqueue_wake(vmm_scheduler_current_vcpu());
}

/**
 * @brief 在单个子设备上执行一次同步擦除
 *
 * @details 在栈上初始化等待队列，把回调设为 concat_erase_callback、private 设为
 *          该等待队列；调用 mtd_erase 后若擦除尚未达 DONE/FAILED 状态则睡眠等待
 *          回调唤醒，最后把 FAILED 转换成 -EIO。
 *
 * @param[in] mtd 目标子设备
 * @param[in,out] erase 擦除请求，addr/len 由调用者填好，state/fail_addr 被写回
 *
 * @return 0 表示擦除成功；-EIO 表示擦除失败；mtd_erase 的错误原样返回
 */

static int concat_dev_erase(struct mtd_info *mtd, struct erase_info *erase)
{
    int               err;
    wait_queue_head_t waitq;
    DECLARE_WAITQUEUE(wait, vmm_scheduler_current_vcpu());

    /*
     * This code was stol^H^H^H^Hinspired by mtdchar.c
     */
    init_waitqueue_head(&waitq);

    erase->mtd      = mtd;
    erase->callback = concat_erase_callback;
    erase->private  = (uint64_t)&waitq;

    /*
     * FIXME: Allow INTERRUPTIBLE. Which means
     * not having the wait_queue head on the stack.
     */
    err             = mtd_erase(mtd, erase);

    if (!err) {
#if 0
        set_current_state(TASK_UNINTERRUPTIBLE);
        add_wait_queue(&waitq, &wait);
#endif

        if (erase->state != MTD_ERASE_DONE && erase->state != MTD_ERASE_FAILED)
#if 0
            schedule();

#else
            vmm_waitqueue_sleep(&wait);
#endif
#if 0
        remove_wait_queue(&waitq, &wait);
        set_current_state(TASK_RUNNING);
#endif

        err = (erase->state == MTD_ERASE_FAILED) ? -EIO : 0;
    }

    return err;
}

/**
 * @brief 拼接设备的擦除回调：跨子设备分段擦除
 *
 * @details 先做对齐检查：擦除块大小统一时按 erase_size 检查 addr 与 len；存在
 *          可变擦除区时，分别定位起始和结束地址所在的擦除区并检查各自的对齐。
 *          检查通过后复制一份 erase_info，定位起始子设备并换算偏移，逐子设备
 *          截断长度调用 concat_dev_erase；失败时把子设备内的 fail_addr 加上累计
 *          偏移回填给调用者。最后把状态写回 instr 并在成功时调用其回调。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in,out] instr 擦除请求，state/fail_addr 会被更新
 *
 * @return 0 表示成功；-EINVAL 表示未按擦除块对齐；-ENOMEM 表示复制请求失败；
 *         其余为子设备擦除错误
 */

static int concat_erase(struct mtd_info *mtd, struct erase_info *instr)
{
    struct mtd_concat *concat = CONCAT(mtd);
    struct mtd_info   *subdev;
    int                i, err;
    uint64_t           length, offset = 0;
    struct erase_info *erase;

    /*
     * Check for proper erase block alignment of the to-be-erased area.
     * It is easier to do this based on the super device's erase
     * region info rather than looking at each particular sub-device
     * in turn.
     */
    if (!concat->mtd.num_erase_regions) {
        /* the easy case: device has uniform erase block size */
        if (instr->addr & (concat->mtd.erase_size - 1)) {
            return -EINVAL;
        }

        if (instr->len & (concat->mtd.erase_size - 1)) {
            return -EINVAL;
        }
    } else {
        /* device has variable erase size */
        struct mtd_erase_region_info *erase_regions = concat->mtd.erase_regions;

        /*
         * Find the erase region where the to-be-erased area begins:
         */
        for (i = 0; i < concat->mtd.num_erase_regions && instr->addr >= erase_regions[i].offset; i++) {
        }

        --i;

        /*
         * Now erase_regions[i] is the region in which the
         * to-be-erased area begins. Verify that the starting
         * offset is aligned to this region's erase size:
         */
        if (i < 0 || instr->addr & (erase_regions[i].erase_size - 1)) {
            return -EINVAL;
        }

        /*
         * now find the erase region where the to-be-erased area ends:
         */
        for (; i < concat->mtd.num_erase_regions && (instr->addr + instr->len) >= erase_regions[i].offset; ++i) {
        }

        --i;

        /*
         * check if the ending offset is aligned to this region's erase size
         */
        if (i < 0 || ((instr->addr + instr->len) & (erase_regions[i].erase_size - 1))) {
            return -EINVAL;
        }
    }

    /* make a local copy of instr to avoid modifying the caller's struct */
    erase = kmalloc(sizeof(struct erase_info), GFP_KERNEL);

    if (!erase) {
        return -ENOMEM;
    }

    *erase = *instr;
    length = instr->len;

    /*
     * find the subdevice where the to-be-erased area begins, adjust
     * starting offset to be relative to the subdevice start
     */
    for (i = 0; i < concat->num_subdev; i++) {
        subdev = concat->subdev[i];

        if (subdev->size <= erase->addr) {
            erase->addr -= subdev->size;
            offset += subdev->size;
        } else {
            break;
        }
    }

    /* must never happen since size limit has been verified above */
    BUG_ON(i >= concat->num_subdev);

    /* now do the erase: */
    err = 0;

    for (; length > 0; i++) {
        /* loop for all subdevices affected by this request */
        subdev = concat->subdev[i]; /* get current subdevice */

        /* limit length to subdevice's size: */
        if (erase->addr + length > subdev->size) {
            erase->len = subdev->size - erase->addr;
        } else {
            erase->len = length;
        }

        length -= erase->len;

        if ((err = concat_dev_erase(subdev, erase))) {
            /* sanity check: should never happen since
             * block alignment has been checked above */
            BUG_ON(err == -EINVAL);

            if (erase->fail_addr != MTD_FAIL_ADDR_UNKNOWN) {
                instr->fail_addr = erase->fail_addr + offset;
            }

            break;
        }

        /*
         * erase->addr specifies the offset of the area to be
         * erased *within the current subdevice*. It can be
         * non-zero only the first time through this loop, i.e.
         * for the first subdevice where blocks need to be erased.
         * All the following erases must begin at the start of the
         * current subdevice, i.e. at offset zero.
         */
        erase->addr = 0;
        offset += subdev->size;
    }

    instr->state = erase->state;
    kfree(erase);

    if (err) {
        return err;
    }

    if (instr->callback) {
        instr->callback(instr);
    }

    return 0;
}

/**
 * @brief 拼接设备的加锁回调：按子设备分段加锁
 *
 * @details 逐个定位包含当前偏移的子设备，按剩余空间切分长度后调用 mtd_lock，
 *          出错即中断。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] ofs 加锁区域起始偏移
 * @param[in] len 加锁区域长度
 *
 * @return 0 表示成功；子设备错误码表示失败；-EINVAL 表示范围越界
 */

static int concat_lock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i, err = -EINVAL;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        uint64_t         size;

        if (ofs >= subdev->size) {
            size = 0;
            ofs -= subdev->size;
            continue;
        }

        if (ofs + len > subdev->size) {
            size = subdev->size - ofs;
        } else {
            size = len;
        }

        err = mtd_lock(subdev, ofs, size);

        if (err) {
            break;
        }

        len -= size;

        if (len == 0) {
            break;
        }

        err = -EINVAL;
        ofs = 0;
    }

    return err;
}

/**
 * @brief 拼接设备的解锁回调：按子设备分段解锁
 *
 * @details 与 concat_lock 对称，逐子设备切分范围后调用 mtd_unlock。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] ofs 解锁区域起始偏移
 * @param[in] len 解锁区域长度
 *
 * @return 0 表示成功；子设备错误码表示失败；-EINVAL 表示范围越界
 */

static int concat_unlock(struct mtd_info *mtd, loff_t ofs, uint64_t len)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i, err = 0;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        uint64_t         size;

        if (ofs >= subdev->size) {
            size = 0;
            ofs -= subdev->size;
            continue;
        }

        if (ofs + len > subdev->size) {
            size = subdev->size - ofs;
        } else {
            size = len;
        }

        err = mtd_unlock(subdev, ofs, size);

        if (err) {
            break;
        }

        len -= size;

        if (len == 0) {
            break;
        }

        err = -EINVAL;
        ofs = 0;
    }

    return err;
}

/**
 * @brief 对拼接设备的所有子设备执行 sync
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 */

static void concat_sync(struct mtd_info *mtd)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        mtd_sync(subdev);
    }
}

/**
 * @brief 依次挂起所有子设备
 *
 * @details 按顺序调用 mtd_suspend，遇到第一个失败即停止并返回该错误码。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 *
 * @return 0 表示全部挂起成功；否则为第一个失败子设备的错误码
 */

static int concat_suspend(struct mtd_info *mtd)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i, rc = 0;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if ((rc = mtd_suspend(subdev)) < 0) {
            return rc;
        }
    }

    return rc;
}

/**
 * @brief 依次恢复所有子设备
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 */

static void concat_resume(struct mtd_info *mtd)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];
        mtd_resume(subdev);
    }
}

/**
 * @brief 判断拼接设备上指定偏移是否位于坏块
 *
 * @details 若第一个子设备不支持坏块，直接返回 0；否则定位包含 ofs 的子设备，
 *          把偏移换算为其内部偏移后调用 mtd_block_isbad。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] ofs 全局偏移
 *
 * @return 非 0 表示坏块；0 表示好块或设备不支持坏块
 */

static int concat_block_isbad(struct mtd_info *mtd, loff_t ofs)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i, res = 0;

    if (!mtd_can_have_bb(concat->subdev[0])) {
        return res;
    }

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if (ofs >= subdev->size) {
            ofs -= subdev->size;
            continue;
        }

        res = mtd_block_isbad(subdev, ofs);
        break;
    }

    return res;
}

/**
 * @brief 把拼接设备上指定偏移所在块标记为坏块
 *
 * @details 定位包含 ofs 的子设备并换算偏移，调用 mtd_block_markbad；成功后把
 *          超级设备的 ecc_status.badblocks 计数加一。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] ofs 全局偏移
 *
 * @return 0 表示标记成功；-EINVAL 表示偏移越界；其余为子设备错误码
 */

static int concat_block_markbad(struct mtd_info *mtd, loff_t ofs)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int                i, err = -EINVAL;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if (ofs >= subdev->size) {
            ofs -= subdev->size;
            continue;
        }

        err = mtd_block_markbad(subdev, ofs);

        if (!err) {
            mtd->ecc_status.badblocks++;
        }

        break;
    }

    return err;
}

#if 0
/**
 * @brief 拼接设备的未映射区域查询（当前未编译）
 *
 * @details 该函数位于 \#if 0 块中：定位包含 offset 的子设备后转发
 *          mtd_get_unmapped_area，不支持跨子设备映射。
 *
 * @param[in] mtd 拼接后的虚拟 MTD 设备
 * @param[in] len 映射长度
 * @param[in] offset 全局偏移
 * @param[in] flags 映射标志
 *
 * @return 子设备返回的地址；找不到对应子设备时返回 -ENOSYS
 */
static uint64_t concat_get_unmapped_area(struct mtd_info *mtd,
        uint64_t len,
        uint64_t offset,
        uint64_t flags)
{
    struct mtd_concat *concat = CONCAT(mtd);
    int i;

    for (i = 0; i < concat->num_subdev; i++) {
        struct mtd_info *subdev = concat->subdev[i];

        if (offset >= subdev->size) {
            offset -= subdev->size;
            continue;
        }

        return mtd_get_unmapped_area(subdev, len, offset, flags);
    }

    return (uint64_t) -ENOSYS;
}
#endif

/**
 * @brief 把多个 MTD 设备拼接成一个虚拟 MTD 设备
 *
 * @details 一次性分配 mtd_concat 结构与子设备指针数组，继承第一个子设备的
 *          类型、标志、擦除与写粒度、OOB 布局，并把可写属性对所有子设备取并；
 *          逐个校验类型、标志（仅 MTD_WRITEABLE 可不同）、写粒度、子页位移、
 *          OOB 大小与 OOB 回调是否一致，累计总容量与坏块计数。随后挂接读、写、
 *          擦除、锁、同步、挂起等转发回调，并统计各子设备擦除块大小的变化点：
 *          全部一致时使用统一擦除大小，否则分配并填写可变擦除区描述表。
 *
 * @param[in] subdev 待拼接的子设备数组
 * @param[in] num_devs 子设备个数，必须大于 0
 * @param[in] name 新设备名称，仅保存指针，调用者需保证其生命周期
 *
 * @return 成功返回新建的 mtd_info 指针；内存分配失败或子设备不兼容时返回 NULL
 *
 * @note 本函数只构造设备，不负责注册；失败时不会释放各子设备。
 */
struct mtd_info *mtd_concat_create(
    struct mtd_info *subdev[], /* subdevices to concatenate */
    int              num_devs, /* number of subdevices      */
    char            *name)                /* name for the new device   */
{
    int                i;
    size_t             size;
    struct mtd_concat *concat;
    uint32_t           max_erase_size, curr_erase_size;
    int                num_erase_region;
    int                max_write_buffer_size = 0;

    printk(KERN_NOTICE "Concatenating MTD devices:\n");

    for (i = 0; i < num_devs; i++) {
        printk(KERN_NOTICE "(%d): \"%s\"\n", i, subdev[i]->name);
    }

    printk(KERN_NOTICE "into device \"%s\"\n", name);

    /* allocate the device structure */
    size   = SIZEOF_STRUCT_MTD_CONCAT(num_devs);
    concat = kzalloc(size, GFP_KERNEL);

    if (!concat) {
        printk("memory allocation error while creating concatenated device \"%s\"\n", name);
        return NULL;
    }

    concat->subdev         = (struct mtd_info **)(concat + 1);

    /*
     * Set up the new "super" device's MTD object structure, check for
     * incompatibilities between the subdevices.
     */
    concat->mtd.type       = subdev[0]->type;
    concat->mtd.flags      = subdev[0]->flags;
    concat->mtd.size       = subdev[0]->size;
    concat->mtd.erase_size = subdev[0]->erase_size;
    concat->mtd.write_size = subdev[0]->write_size;

    for (i = 0; i < num_devs; i++) {
        if (max_write_buffer_size < subdev[i]->write_buffer_size) {
            max_write_buffer_size = subdev[i]->write_buffer_size;
        }
    }

    concat->mtd.write_buffer_size = max_write_buffer_size;

    concat->mtd.subpage_shift     = subdev[0]->subpage_shift;
    concat->mtd.oob_size          = subdev[0]->oob_size;
    concat->mtd.oob_avail         = subdev[0]->oob_avail;
#if 0

    if (subdev[0]->_writev)
        concat->mtd._writev = concat_writev;

#endif

    if (subdev[0]->_read_oob) {
        concat->mtd._read_oob = concat_read_oob;
    }

    if (subdev[0]->_write_oob) {
        concat->mtd._write_oob = concat_write_oob;
    }

    if (subdev[0]->_block_isbad) {
        concat->mtd._block_isbad = concat_block_isbad;
    }

    if (subdev[0]->_block_markbad) {
        concat->mtd._block_markbad = concat_block_markbad;
    }

    concat->mtd.ecc_status.badblocks = subdev[0]->ecc_status.badblocks;

#if 0
    concat->mtd.backing_dev_info = subdev[0]->backing_dev_info;
#endif

    concat->subdev[0] = subdev[0];

    for (i = 1; i < num_devs; i++) {
        if (concat->mtd.type != subdev[i]->type) {
            kfree(concat);
            printk("Incompatible device type on \"%s\"\n", subdev[i]->name);
            return NULL;
        }

        if (concat->mtd.flags != subdev[i]->flags) {
            /*
             * Expect all flags except MTD_WRITEABLE to be
             * equal on all subdevices.
             */
            if ((concat->mtd.flags ^ subdev[i]->flags) & ~MTD_WRITEABLE) {
                kfree(concat);
                printk("Incompatible device flags on \"%s\"\n", subdev[i]->name);
                return NULL;
            } else {
                /* if writeable attribute differs,
                   make super device writeable */
                concat->mtd.flags |= subdev[i]->flags & MTD_WRITEABLE;
            }
        }

#if 0

        /* only permit direct mapping if the BDIs are all the same
         * - copy-mapping is still permitted
         */
        if (concat->mtd.backing_dev_info !=
                subdev[i]->backing_dev_info)
            concat->mtd.backing_dev_info =
                &default_backing_dev_info;

#endif

        concat->mtd.size += subdev[i]->size;
        concat->mtd.ecc_status.badblocks += subdev[i]->ecc_status.badblocks;

        if (concat->mtd.write_size != subdev[i]->write_size || concat->mtd.subpage_shift != subdev[i]->subpage_shift ||
            concat->mtd.oob_size != subdev[i]->oob_size || !concat->mtd._read_oob != !subdev[i]->_read_oob ||
            !concat->mtd._write_oob != !subdev[i]->_write_oob) {
            kfree(concat);
            printk("Incompatible OOB or ECC data on \"%s\"\n", subdev[i]->name);
            return NULL;
        }

        concat->subdev[i] = subdev[i];
    }

    concat->mtd.ecc_layout = subdev[0]->ecc_layout;

    concat->num_subdev     = num_devs;
    concat->mtd.name       = name;

    concat->mtd._erase     = concat_erase;
    concat->mtd._read      = concat_read;
    concat->mtd._write     = concat_write;
    concat->mtd._sync      = concat_sync;
    concat->mtd._lock      = concat_lock;
    concat->mtd._unlock    = concat_unlock;
    concat->mtd._suspend   = concat_suspend;
    concat->mtd._resume    = concat_resume;
#if 0
    concat->mtd._get_unmapped_area = concat_get_unmapped_area;
#endif

    /*
     * Combine the erase block size info of the subdevices:
     *
     * first, walk the map of the new device and see how
     * many changes in erase size we have
     */
    max_erase_size = curr_erase_size = subdev[0]->erase_size;
    num_erase_region                 = 1;

    for (i = 0; i < num_devs; i++) {
        if (subdev[i]->num_erase_regions == 0) {
            /* current subdevice has uniform erase size */
            if (subdev[i]->erase_size != curr_erase_size) {
                /* if it differs from the last subdevice's erase size, count it */
                ++num_erase_region;
                curr_erase_size = subdev[i]->erase_size;

                if (curr_erase_size > max_erase_size) {
                    max_erase_size = curr_erase_size;
                }
            }
        } else {
            /* current subdevice has variable erase size */
            int j;

            for (j = 0; j < subdev[i]->num_erase_regions; j++) {

                /* walk the list of erase regions, count any changes */
                if (subdev[i]->erase_regions[j].erase_size != curr_erase_size) {
                    ++num_erase_region;
                    curr_erase_size = subdev[i]->erase_regions[j].erase_size;

                    if (curr_erase_size > max_erase_size) {
                        max_erase_size = curr_erase_size;
                    }
                }
            }
        }
    }

    if (num_erase_region == 1) {
        /*
         * All subdevices have the same uniform erase size.
         * This is easy:
         */
        concat->mtd.erase_size        = curr_erase_size;
        concat->mtd.num_erase_regions = 0;
    } else {
        uint64_t tmp64;

        /*
         * erase block size varies across the subdevices: allocate
         * space to store the data describing the variable erase regions
         */
        struct mtd_erase_region_info *erase_region_p;
        uint64_t                      begin, position;

        concat->mtd.erase_size        = max_erase_size;
        concat->mtd.num_erase_regions = num_erase_region;
        concat->mtd.erase_regions = erase_region_p = kmalloc(num_erase_region * sizeof(struct mtd_erase_region_info), GFP_KERNEL);

        if (!erase_region_p) {
            kfree(concat);
            printk(
                "memory allocation error while creating erase region list"
                " for device \"%s\"\n",
                name);
            return NULL;
        }

        /*
         * walk the map of the new device once more and fill in
         * in erase region info:
         */
        curr_erase_size = subdev[0]->erase_size;
        begin = position = 0;

        for (i = 0; i < num_devs; i++) {
            if (subdev[i]->num_erase_regions == 0) {
                /* current subdevice has uniform erase size */
                if (subdev[i]->erase_size != curr_erase_size) {
                    /*
                     *  fill in an mtd_erase_region_info structure for the area
                     *  we have walked so far:
                     */
                    erase_region_p->offset     = begin;
                    erase_region_p->erase_size = curr_erase_size;
                    tmp64                      = position - begin;
                    do_div(tmp64, curr_erase_size);
                    erase_region_p->num_blocks = tmp64;
                    begin                      = position;

                    curr_erase_size            = subdev[i]->erase_size;
                    ++erase_region_p;
                }

                position += subdev[i]->size;
            } else {
                /* current subdevice has variable erase size */
                int j;

                for (j = 0; j < subdev[i]->num_erase_regions; j++) {
                    /* walk the list of erase regions, count any changes */
                    if (subdev[i]->erase_regions[j].erase_size != curr_erase_size) {
                        erase_region_p->offset     = begin;
                        erase_region_p->erase_size = curr_erase_size;
                        tmp64                      = position - begin;
                        do_div(tmp64, curr_erase_size);
                        erase_region_p->num_blocks = tmp64;
                        begin                      = position;

                        curr_erase_size            = subdev[i]->erase_regions[j].erase_size;
                        ++erase_region_p;
                    }

                    position += subdev[i]->erase_regions[j].num_blocks * (uint64_t)curr_erase_size;
                }
            }
        }

        /* Now write the final entry */
        erase_region_p->offset     = begin;
        erase_region_p->erase_size = curr_erase_size;
        tmp64                      = position - begin;
        do_div(tmp64, curr_erase_size);
        erase_region_p->num_blocks = tmp64;
    }

    return &concat->mtd;
}

/**
 * @brief 销毁由 mtd_concat_create 创建的拼接设备
 *
 * @details 存在可变擦除区时先释放 erase_regions 表，再释放 mtd_concat 结构；
 *          不触碰各子设备。
 *
 * @param[in] mtd 拼接设备的 mtd_info，由 mtd_concat_create 返回
 */

void mtd_concat_destroy(struct mtd_info *mtd)
{
    struct mtd_concat *concat = CONCAT(mtd);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (concat->mtd.num_erase_regions) {
        kfree(concat->mtd.erase_regions);
    }

    kfree(concat);
}

EXPORT_SYMBOL(mtd_concat_create);
EXPORT_SYMBOL(mtd_concat_destroy);
