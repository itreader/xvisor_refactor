/**
 * @file drivers/include/linux/mtd/mtd.h
 * @brief 中文简要说明
 */
/*
 * Copyright © 1999-2010 David Woodhouse <dwmw2@infradead.org> et al.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 *
 * Modified by Jimmy Durand Wesolowski for Xvisor.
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

/**
 * @file mtd.h
 * @brief MTD（Memory Technology Device）核心对象与内联操作助手。定义擦除信息、
 *        OOB 操作参数、NAND ECC 布局及 mtd_info 设备描述结构，并提供 mtd_*() 内联
 *        包装、擦除块与写单元的移位/掩码对齐计算，以及 ECC 错误码判定等辅助函数。
 */

#ifndef __MTD_MTD_H__
#define __MTD_MTD_H__

#include <asm/div64.h>
#include <linux/device.h>
#include <linux/notifier.h>
#include <linux/types.h>
#include <linux/uio.h>
#include <uapi/mtd/mtd-abi.h>

/* Xvisor module init priority level */
#define MTD_IPRIORITY         1

#define MTD_ERASE_PENDING     0x01
#define MTD_ERASING           0x02
#define MTD_ERASE_SUSPEND     0x04
#define MTD_ERASE_DONE        0x08
#define MTD_ERASE_FAILED      0x10

#define MTD_FAIL_ADDR_UNKNOWN -1LL

/*
 * If the erase fails, fail_addr might indicate exactly which block failed. If
 * fail_addr = MTD_FAIL_ADDR_UNKNOWN, the failure was not at the device level
 * or was not specific to any particular block.
 */
struct erase_info {
    struct mtd_info *mtd;
    uint64_t         addr;
    uint64_t         len;
    uint64_t         fail_addr;
    uint64_t         time;
    uint64_t         retries;
    uint32_t         dev;
    uint32_t         cell;
    void (*callback)(struct erase_info *self);
    uint64_t private;
    uint8_t            state;
    struct erase_info *next;
};

struct mtd_erase_region_info {
    uint64_t  offset;     /* At which this region starts, from the beginning of the MTD */
    uint32_t  erase_size; /* For this region */
    uint32_t  num_blocks; /* Number of blocks of erase_size in this region */
    uint64_t *lock_map;   /* If keeping bitmap of locks */
};

/**
 * @struct mtd_oob_ops
 * @brief 一次 OOB（带外）读写操作的参数集合。
 * - mode：操作模式，取 MTD_OPS_* 之一
 * - len：要读/写的数据字节数
 * - retlen：实际读/写的数据字节数（输出）
 * - oob_len：要读/写的 OOB 字节数
 * - oob_ret_len：实际读/写的 OOB 字节数（输出）
 * - oob_offset：OOB 数据在 OOB 区内的偏移，仅当 mode 为 MTD_OPS_PLACE_OOB 或 MTD_OPS_RAW 时有意义
 * - data_buffer：数据缓冲区，为 NULL 时仅读写 OOB 数据
 * - oob_buffer：OOB 数据缓冲区
 *
 * 允许一次读取多个 OOB 区，但不允许一次写多个；接口假定每次 OOB 写只编程一页的 OOB 区。
 */
struct mtd_oob_ops {
    uint32_t mode;
    size_t   len;
    size_t   retlen;
    size_t   oob_len;
    size_t   oob_ret_len;
    uint32_t oob_offset;
    uint8_t *data_buffer;
    uint8_t *oob_buffer;
};

#define MTD_MAX_OOBFREE_ENTRIES_LARGE 32
#define MTD_MAX_ECCPOS_ENTRIES_LARGE  640

/*
 * Internal ECC layout control structure. For historical reasons, there is a
 * similar, smaller struct nand_ecc_layout_user (in mtd-abi.h) that is retained
 * for export to user-space via the ECCGETLAYOUT ioctl.
 * nand_ecc_layout should be expandable in the future simply by the above macros.
 */
struct nand_ecc_layout {
    uint32_t             ecc_bytes;
    uint32_t             ecc_pos[MTD_MAX_ECCPOS_ENTRIES_LARGE];
    uint32_t             oob_avail;
    struct nand_oob_free oob_free[MTD_MAX_OOBFREE_ENTRIES_LARGE];
};

struct module; /* only needed for owner field in mtd_info */

struct mtd_info {
    uint8_t  type;
    uint32_t flags;
    uint64_t size;  // Total size of the MTD

    /* "Major" erase size for the device. Naïve users may take this
     * to be the only erase size available, or may use the more detailed
     * information below if they desire
     */
    uint32_t erase_size;
    /* Minimal writable flash unit size. In case of NOR flash it is 1 (even
     * though individual bits can be cleared), in case of NAND flash it is
     * one NAND page (or half, or one-fourths of it), in case of ECC-ed NOR
     * it is of ECC block size, etc. It is illegal to have write_size = 0.
     * Any driver registering a struct mtd_info must ensure a write_size of
     * 1 or larger.
     */
    uint32_t write_size;

    /*
     * Size of the write buffer used by the MTD. MTD devices having a write
     * buffer can write multiple write_size chunks at a time. E.g. while
     * writing 4 * write_size bytes to a device with 2 * write_size bytes
     * buffer the MTD driver can (but doesn't have to) do 2 write_size
     * operations, but not 4. Currently, all NANDs have write_buffer_size
     * equivalent to write_size (NAND page size). Some NOR flashes do have
     * write_buffer_size greater than write_size.
     */
    uint32_t write_buffer_size;

    uint32_t oob_size;   // Amount of OOB data per block (e.g. 16)
    uint32_t oob_avail;  // Available OOB bytes per block

    /*
     * If erase_size is a power of 2 then the shift is stored in
     * erase_size_shift otherwise erase_size_shift is zero. Ditto write_size.
     */
    uint32_t erase_size_shift;
    uint32_t write_size_shift;
    /* Masks based on erase_size_shift and write_size_shift */
    uint32_t erase_size_mask;
    uint32_t write_size_mask;

    /*
     * read ops return -EUCLEAN if max number of bitflips corrected on any
     * one region comprising an ecc step equals or exceeds this value.
     * Settable by driver, else defaults to ecc_strength.  User can override
     * in sysfs.  N.B. The meaning of the -EUCLEAN return code has changed;
     * see Documentation/ABI/testing/sysfs-class-mtd for more detail.
     */
    uint32_t bitflip_threshold;

    // Kernel-only stuff starts here.
    char *name;
    int   index;

    /* ECC layout structure pointer - read only! */
    struct nand_ecc_layout *ecc_layout;

    /* the ecc step size. */
    uint32_t ecc_step_size;

    /* max number of correctible bit errors per ecc step */
    uint32_t ecc_strength;

    /* Data for variable erase regions. If num_erase_regions is zero,
     * it means that the whole device has erase_size as given above.
     */
    int                           num_erase_regions;
    struct mtd_erase_region_info *erase_regions;

    /*
     * Do not call via these pointers, use corresponding mtd_*()
     * wrappers instead.
     */
    int (*_erase)(struct mtd_info *mtd, struct erase_info *instr);
    int (*_point)(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, void **virt, resource_size_t *phys);
    int (*_unpoint)(struct mtd_info *mtd, loff_t from, size_t len);
#if 0
    uint64_t (*_get_unmapped_area) (struct mtd_info *mtd,
                                    uint64_t len,
                                    uint64_t offset,
                                    uint64_t flags);
#endif
    int (*_read)(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, uint8_t *buf);
    int (*_write)(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf);
    int (*_panic_write)(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf);
    int (*_read_oob)(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops);
    int (*_write_oob)(struct mtd_info *mtd, loff_t to, struct mtd_oob_ops *ops);
#if 0
    int (*_get_fact_prot_info) (struct mtd_info *mtd, struct otp_info *buf,
                                size_t len);
    int (*_read_fact_prot_reg) (struct mtd_info *mtd, loff_t from,
                                size_t len, size_t *retlen, uint8_t *buf);
    int (*_get_user_prot_info) (struct mtd_info *mtd, struct otp_info *buf,
                                size_t len);
    int (*_read_user_prot_reg) (struct mtd_info *mtd, loff_t from,
                                size_t len, size_t *retlen, uint8_t *buf);
    int (*_write_user_prot_reg) (struct mtd_info *mtd, loff_t to,
                                 size_t len, size_t *retlen, uint8_t *buf);
    int (*_lock_user_prot_reg) (struct mtd_info *mtd, loff_t from,
                                size_t len);
    int (*_writev) (struct mtd_info *mtd, const struct kvec *vecs,
                    uint64_t count, loff_t to, size_t *retlen);
#endif
    void (*_sync)(struct mtd_info *mtd);
    int (*_lock)(struct mtd_info *mtd, loff_t ofs, uint64_t len);
    int (*_unlock)(struct mtd_info *mtd, loff_t ofs, uint64_t len);
    int (*_is_locked)(struct mtd_info *mtd, loff_t ofs, uint64_t len);
    int (*_block_isbad)(struct mtd_info *mtd, loff_t ofs);
    int (*_block_markbad)(struct mtd_info *mtd, loff_t ofs);
    int (*_suspend)(struct mtd_info *mtd);
    void (*_resume)(struct mtd_info *mtd);
    /*
     * If the driver is something smart, like UBI, it may need to maintain
     * its own reference counting. The below functions are only for driver.
     */
    int (*_get_device)(struct mtd_info *mtd);
    void (*_put_device)(struct mtd_info *mtd);

#if 0
    /* Backing device capabilities for this device
     * - provides mmap capabilities
     */
    struct backing_dev_info *backing_dev_info;
#endif

#if 0
    struct notifier_block reboot_notifier;  /* default mode before reboot */
#endif

    /* ECC status information */
    struct mtd_ecc_status ecc_status;
    /* Subpage shift (NAND) */
    int                   subpage_shift;

    void *private;

    struct module *owner;
    struct device  dev;
    int            usecount;
};

int mtd_erase(struct mtd_info *mtd, struct erase_info *instr);
#if 0
int mtd_point(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen,
              void **virt, resource_size_t *phys);
int mtd_unpoint(struct mtd_info *mtd, loff_t from, size_t len);
uint64_t mtd_get_unmapped_area(struct mtd_info *mtd, uint64_t len,
                               uint64_t offset, uint64_t flags);
#endif
int mtd_read(struct mtd_info *mtd, loff_t from, size_t len, size_t *retlen, uint8_t *buf);
int mtd_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf);
int mtd_panic_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const uint8_t *buf);

int mtd_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops);

/**
 * @brief 向 MTD 设备写入 OOB（带外）数据。
 * @param[in]     mtd 目标 MTD 设备
 * @param[in]     to  写入的起始偏移（字节）
 * @param[in,out] ops 读写操作参数：进入时描述要写的数据与 OOB，返回时回填实际字节数
 * @return 成功时返回底层 _write_oob 回调的结果；设备不支持 OOB 写返回 -EOPNOTSUPP；
 *         设备只读（未置 MTD_WRITEABLE 标志）返回 -EROFS
 *
 * 先把 ops 的 retlen 与 oob_ret_len 归零，再依次检查回调是否存在与设备可写标志，
 * 全部通过后转调 mtd 的 _write_oob。
 */
static inline int mtd_write_oob(struct mtd_info *mtd, loff_t to, struct mtd_oob_ops *ops)
{
    ops->retlen = ops->oob_ret_len = 0;

    if (!mtd->_write_oob) {
        return -EOPNOTSUPP;
    }

    if (!(mtd->flags & MTD_WRITEABLE)) {
        return -EROFS;
    }

    return mtd->_write_oob(mtd, to, ops);
}

#if 0
int mtd_get_fact_prot_info(struct mtd_info *mtd, struct otp_info *buf,
                           size_t len);
int mtd_read_fact_prot_reg(struct mtd_info *mtd, loff_t from, size_t len,
                           size_t *retlen, uint8_t *buf);
int mtd_get_user_prot_info(struct mtd_info *mtd, struct otp_info *buf,
                           size_t len);
int mtd_read_user_prot_reg(struct mtd_info *mtd, loff_t from, size_t len,
                           size_t *retlen, uint8_t *buf);
int mtd_write_user_prot_reg(struct mtd_info *mtd, loff_t to, size_t len,
                            size_t *retlen, uint8_t *buf);
int mtd_lock_user_prot_reg(struct mtd_info *mtd, loff_t from, size_t len);
#endif

int mtd_writev(struct mtd_info *mtd, const struct kvec *vecs, uint64_t count, loff_t to, size_t *retlen);

/**
 * @brief 同步设备，把挂起的写操作落盘。
 * @param[in] mtd 目标 MTD 设备
 *
 * 仅当驱动提供了 _sync 回调时才转调它，否则什么都不做。
 */
static inline void mtd_sync(struct mtd_info *mtd)
{
    if (mtd->_sync) {
        mtd->_sync(mtd);
    }
}

int mtd_lock(struct mtd_info *mtd, loff_t ofs, uint64_t len);
int mtd_unlock(struct mtd_info *mtd, loff_t ofs, uint64_t len);
int mtd_is_locked(struct mtd_info *mtd, loff_t ofs, uint64_t len);
int mtd_block_isbad(struct mtd_info *mtd, loff_t ofs);
int mtd_block_markbad(struct mtd_info *mtd, loff_t ofs);

/**
 * @brief 挂起（暂停）MTD 设备。
 * @param[in] mtd 目标 MTD 设备
 * @return 若驱动提供 _suspend 回调则返回其结果，否则返回 0 表示挂起成功
 */
static inline int mtd_suspend(struct mtd_info *mtd)
{
    return mtd->_suspend ? mtd->_suspend(mtd) : 0;
}

/**
 * @brief 恢复先前被挂起的 MTD 设备。
 * @param[in] mtd 目标 MTD 设备
 *
 * 仅当驱动提供 _resume 回调时才转调它。
 */
static inline void mtd_resume(struct mtd_info *mtd)
{
    if (mtd->_resume) {
        mtd->_resume(mtd);
    }
}

/**
 * @brief 以擦除块为单位整除字节数，得到擦除块个数。
 * @param[in] size 待换算的字节数
 * @param[in] mtd  提供 erase_size 及其移位/掩码的 MTD 设备
 * @return 换算后的擦除块数量（截断为 uint32_t）
 *
 * 当 erase_size 是 2 的幂（erase_size_shift 非零）时用右移 size 移位 erase_size_shift；
 * 否则用 do_div 以 erase_size 为除数取其商。
 */
static inline uint32_t mtd_div_by_eb(uint64_t size, struct mtd_info *mtd)
{
    if (mtd->erase_size_shift) {
        return size >> mtd->erase_size_shift;
    }

    do_div(size, mtd->erase_size);
    return size;
}

/**
 * @brief 求字节数对擦除块大小取模后的余量（块内偏移）。
 * @param[in] size 待取模的字节数
 * @param[in] mtd  提供 erase_size 及其移位/掩码的 MTD 设备
 * @return size 对 erase_size 取模后的余量（截断为 uint32_t）
 *
 * 当 erase_size_shift 非零时用 size 按位与 erase_size_mask（即 erase_size 减一的掩码）
 * 掩掉整块位；否则 do_div 以 erase_size 为除数取其余数。
 */
static inline uint32_t mtd_mod_by_eb(uint64_t size, struct mtd_info *mtd)
{
    if (mtd->erase_size_shift) {
        return size & mtd->erase_size_mask;
    }

    return do_div(size, mtd->erase_size);
}

/**
 * @brief 以最小写单元（write_size）为单位整除字节数。
 * @param[in] size 待换算的字节数
 * @param[in] mtd  提供 write_size 及其移位/掩码的 MTD 设备
 * @return 换算后的写单元数量（截断为 uint32_t）
 *
 * 当 write_size_shift 非零时用右移 size 移位 write_size_shift，否则 do_div 以
 * write_size 为除数取商。
 */
static inline uint32_t mtd_div_by_ws(uint64_t size, struct mtd_info *mtd)
{
    if (mtd->write_size_shift) {
        return size >> mtd->write_size_shift;
    }

    do_div(size, mtd->write_size);
    return size;
}

#if 0
/**
 * @brief 求字节数对最小写单元大小取模后的余量。
 * @param[in] size 待取模的字节数
 * @param[in] mtd  提供 write_size 及其移位/掩码的 MTD 设备
 * @return size 对 write_size 取模后的余量（截断为 uint32_t）
 *
 * 当 write_size_shift 非零时用 size 按位与 write_size_mask 掩掉整单元位，
 * 否则 do_div 以 write_size 为除数取其余数。
 */
static inline uint32_t mtd_mod_by_ws(uint64_t size, struct mtd_info *mtd)
{
    if (mtd->write_size_shift)
        return size & mtd->write_size_mask;

    return do_div(size, mtd->write_size);
}
#endif

/**
 * @brief 判断设备是否同时具备 OOB 读与 OOB 写能力。
 * @param[in] mtd 待检查的 MTD 设备
 * @return 当 _read_oob 与 _write_oob 两个回调都存在时返回非零，否则返回 0
 */
static inline int mtd_has_oob(const struct mtd_info *mtd)
{
    return mtd->_read_oob && mtd->_write_oob;
}

/**
 * @brief 判断设备类型是否为 NAND。
 * @param[in] mtd 待检查的 MTD 设备
 * @return type 为 MTD_NANDFLASH 或 MTD_MLCNANDFLASH 时返回非零，否则返回 0
 */
static inline int mtd_type_is_nand(const struct mtd_info *mtd)
{
    return mtd->type == MTD_NANDFLASH || mtd->type == MTD_MLCNANDFLASH;
}

/**
 * @brief 判断设备是否可能拥有坏块。
 * @param[in] mtd 待检查的 MTD 设备
 * @return 提供 _block_isbad 回调时返回 1，否则返回 0
 */
static inline int mtd_can_have_bb(const struct mtd_info *mtd)
{
    return !!mtd->_block_isbad;
}

/* Kernel-side ioctl definitions */

struct mtd_partition;
struct mtd_part_parser_data;

extern int mtd_device_parse_register(
    struct mtd_info *mtd, const char *const *part_probe_types, struct mtd_part_parser_data *parser_data, const struct mtd_partition *defparts,
    int defnr_parts);
#define mtd_device_register(master, parts, nr_parts) mtd_device_parse_register(master, NULL, NULL, parts, nr_parts)
extern int              mtd_device_unregister(struct mtd_info *master);
extern struct mtd_info *get_mtd_device(struct mtd_info *mtd, int num);
extern int              __get_mtd_device(struct mtd_info *mtd);
extern void             __put_mtd_device(struct mtd_info *mtd);
extern struct mtd_info *get_mtd_device_nm(const char *name);
extern void             put_mtd_device(struct mtd_info *mtd);

struct mtd_notifier {
    void (*add)(struct mtd_info *mtd);
    void (*remove)(struct mtd_info *mtd);
    list_head_t list;
};

extern void register_mtd_user(struct mtd_notifier *new);
extern int  unregister_mtd_user(struct mtd_notifier *old);
void       *mtd_kmalloc_up_to(const struct mtd_info *mtd, size_t *size);

void mtd_erase_callback(struct erase_info *instr);

/**
 * @brief 判断错误码是否表示已纠正的位翻转（可恢复）。
 * @param[in] err 待判断的错误码
 * @return err 等于 -EUCLEAN 时返回非零，否则返回 0
 */
static inline int mtd_is_bitflip(int err)
{
    return err == -EUCLEAN;
}

/**
 * @brief 判断错误码是否表示 ECC 无法纠正的错误。
 * @param[in] err 待判断的错误码
 * @return err 等于 -EBADMSG 时返回非零，否则返回 0
 */
static inline int mtd_is_eccerr(int err)
{
    return err == -EBADMSG;
}

extern struct mtd_info *__mtd_next_device(int i);

/**
 * @brief 按索引取得某个 MTD 设备对象。
 * @param[in] i 设备索引
 * @return 对应索引的 mtd_info 指针，找不到时由底层返回 NULL
 *
 * 直接转调 __mtd_next_device(i)。
 */
static inline struct mtd_info *mtd_get_device(int i)
{
    return __mtd_next_device(i);
}

#if 0
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int mtd_is_bitflip_or_eccerr(int err) {
    return mtd_is_bitflip(err) || mtd_is_eccerr(err);
}
#endif

#endif /* __MTD_MTD_H__ */
