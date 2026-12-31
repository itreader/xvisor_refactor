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
 * @file iso9660fs.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief ISO9660 文件系统驱动实现
 */

#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_wall_clock.h>

#define MODULE_DESC      "ISO Filesystem Driver"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VFS_IPRIORITY + 1)
#define MODULE_INIT      iso9660fs_init
#define MODULE_EXIT      iso9660fs_exit

/* data type encodings */
typedef uint8_t  INT8;
typedef int8_t   SINT8;
typedef uint16_t INT16_LSB;
typedef uint16_t INT16_MSB;

typedef struct {
    uint16_t lsb;
    uint16_t msb;
} INT16_LSB_MSB;

typedef int16_t SINT16_LSB;
typedef int16_t SINT16_MSB;

typedef struct {
    int16_t lsb;
    int16_t msb;
} SINT16_LSB_MSB;

typedef uint32_t INT32_LSB;
typedef uint32_t INT32_MSB;

typedef struct {
    uint32_t lsb;
    uint32_t msb;
} INT32_LSB_MSB;

typedef int32_t SINT32_LSB;
typedef int32_t SINT32_MSB;

typedef struct {
    int32_t lsb;
    int32_t msb;
} SINT32_LSB_MSB;

/* first 16 sectors are for system use */
#define VOL_DESC_START_OFFS (16 * 2048)

/* ASCII encoded date type format used in Primary volume descriptor */
struct dec_datetime {
    uint8_t year[4]; /* from 1 to 9999 */
    uint8_t month[2];
    uint8_t day[2];
    uint8_t hour[2];
    uint8_t minute[2];
    uint8_t second[2];
    uint8_t hsecond[2]; /* hundreths of a second (0-99) */
    /*
     * This alone is non-ascii. It is time zone offset
     * from GMT in 15 minute intervals, starting at
     * interval -48(west) and running up to interval
     * 52(east). So value 0 indicate interval -48 which
     * equals GMT-12hours, and value 100 indicates interval
     * 52 which equals GMT+13 hours.
     */
    uint8_t timezone;
} __packed;

struct dir_entry_datetime {
    INT8 year;
    INT8 month;
    INT8 day;
    INT8 hour;
    INT8 minute;
    INT8 second;
    INT8 timezone;
} __packed;

/* Types of volume descriptors */
enum vol_desc_types {
    VOL_DESC_BOOT,
    VOL_DESC_PRIMARY,
    VOL_DESC_SUPPLEMENTARY,
    VOL_DESC_PART_DESC,
    VOL_DESC_SET_TERMINATOR = 255,
};

/* The primary volume descriptor */
struct primary_vol_desc {
    INT8                type;           /* type: boot, primary etc. */
    INT8                ident[5];       /* string */
    INT8                version;
    INT8                unused1;
    INT8                system_id[32];  /* strA encoded */
    INT8                vol_id[32];     /* strD encoded */
    INT32_LSB_MSB       unused2;
    INT32_LSB_MSB       vol_space_size; /* number of logical blocks */
    INT8                unused3[32];
    INT16_LSB_MSB       vol_set_size;
    INT16_LSB_MSB       vol_seq_no;
    INT16_LSB_MSB       logical_block_size; /* Means blk size can be > 2KiB! */
    INT32_LSB_MSB       path_table_size;    /* in bytes */
    INT32_LSB           typel_path_table_loc;
    INT32_LSB           typel_opt_path_table_loc;
    INT32_MSB           typem_path_table_loc;
    INT32_MSB           typem_opt_path_table_loc;
    INT8                root_dir_entry[34];
    INT8                vol_set_id[128];
    INT8                pub_id[128];
    INT8                data_prep_id[128];
    INT8                app_id[128];
    INT8                copyright_id[38];
    INT8                abstract_id[36];
    INT8                bib_id[37];
    struct dec_datetime vol_creat_date;
    struct dec_datetime vol_mod_date;
    struct dec_datetime vol_exp_date;
    struct dec_datetime vol_eff_date;
    INT8                fstruct_version;
    INT8                unused4;
    INT8                appused[512];
    INT8                resvd[653];
} __packed;

struct dir_entry {
    INT8                      len;  /* length of entry */
    INT8                      ex_attr_len;
    INT32_LSB_MSB             start_lba;
    INT32_LSB_MSB             dlen; /* length of data from start_lba */
    struct dir_entry_datetime datetime;
    INT8                      file_flags;
    INT8                      file_unit_size;
    INT8                      interleave_gap;
    INT16_LSB_MSB             seq_no;
    INT8                      ident_len; /* length of file name, terminates with ';' */
    /* After this the identifier and system use bytes will be there
     * which are variable len */
    INT8                      vdata[223];
} __packed;

/* Rockridge PX data */
struct rrip_px_data {
    uint8_t  signature[2]; /* PX (50,58) */
    uint8_t  len;          /* PX entry len */
    uint8_t  sus_version;
    uint64_t f_mode;       /* POSIX file mode (st_mode) */
    uint64_t f_links;      /* POSIX file links (st_nlink) */
    uint64_t f_user;       /* POSIX user id */
    uint64_t f_grid;       /* POSIX group id */
    uint64_t f_sernum;     /* POSIX file serial number */
} __packed;

struct iso9660_mount_data {
    struct primary_vol_desc vol_desc;
    /* Fixed size entry in volume descriptor */
    struct dir_entry       *root_dir_entry;
    /* list of directory entry pointed by root_dir_entry */
    struct dir_entry       *root_dir;
    uint32_t                root_dir_offset;
    uint32_t                root_dir_len;
    vmm_block_device_t     *mdev;
};

/**
 * @brief 挂载 ISO9660 文件系统
 *
 * @details 按 VFS 的 mount 回调契约实现。先检查设备大小，再从字节偏移
 *          VOL_DESC_START_OFFS（第 16 个 2048 字节扇区）读取主卷描述符，
 *          校验卷类型为 VOL_DESC_PRIMARY 且标识为 "CD001"；随后把卷描述符
 *          内嵌的根目录记录（root_dir_entry）作为起点，按
 *          start_lba * 2048 换算根目录在设备上的字节偏移，按 dlen 读出
 *          整份根目录数据缓存到内存。本文件系统只读，函数强制把
 *          m->m_flags 置为 MOUNT_RDONLY，并把私有数据放到 m->m_data。
 *
 * @param[in] m 挂载点
 * @param[in] dev 块设备名称，不允许为 NULL
 * @param[in] flags 调用者请求的挂载标志，本实现忽略并强制只读
 *
 * @return 成功返回 VMM_OK；dev 为空、卷类型或标识不符返回 VMM_ERR_INVALID；
 *         设备过小或读取长度不符返回 VMM_ERR_FAIL / VMM_ERR_IO；内存不足
 *         返回 VMM_ERR_NOMEM
 *
 * @note 所有偏移换算都把逻辑块大小硬编码为 2048 字节，未使用卷描述符中的
 *       logical_block_size 字段。属代码现状，本批仅登记不改。
 */
static int iso9660fs_mount(struct mount *m, const char *dev, uint32_t flags)
{
    uint64_t                   read_count;
    int                        retval = VMM_OK, rd;
    struct iso9660_mount_data *mdata;

    if (dev == NULL) {
        return VMM_ERR_INVALID;
    }

    if (vmm_block_device_total_size(m->m_device) <= sizeof(struct primary_vol_desc)) {
        return VMM_ERR_FAIL;
    }

    mdata = vmm_zalloc(sizeof(struct iso9660_mount_data));

    if (!mdata) {
        return VMM_ERR_NOMEM;
    }

    mdata->mdev = m->m_device;

    read_count  = vmm_block_device_read(m->m_device, (uint8_t *)(&mdata->vol_desc), VOL_DESC_START_OFFS, sizeof(struct primary_vol_desc));

    if (read_count != sizeof(struct primary_vol_desc)) {
        retval = VMM_ERR_IO;
        goto _fail;
    }

    if (mdata->vol_desc.type != VOL_DESC_PRIMARY) {
        retval = VMM_ERR_INVALID;
        goto _fail;
    }

    if (strncmp((const char *)&mdata->vol_desc.ident[0], "CD001", 5) != 0) {
        retval = VMM_ERR_INVALID;
        goto _fail;
    }

    mdata->root_dir_entry  = (struct dir_entry *)(&mdata->vol_desc.root_dir_entry[0]);
    mdata->root_dir_offset = mdata->root_dir_entry->start_lba.lsb * 2048;
    mdata->root_dir_len    = mdata->root_dir_entry->dlen.lsb;

    mdata->root_dir        = vmm_zalloc(mdata->root_dir_len);

    if (!mdata->root_dir) {
        retval = VMM_ERR_NOMEM;
        goto _fail;
    }

    rd = vmm_block_device_read(m->m_device, (uint8_t *)mdata->root_dir, mdata->root_dir_offset, mdata->root_dir_len);

    if (!rd || rd != mdata->root_dir_len) {
        retval = VMM_ERR_IO;
        goto _fail;
    }

    /* We don't support writing to ISO9660 fs */
    m->m_flags        = MOUNT_RDONLY;
    m->m_root->v_data = NULL;
    m->m_data         = mdata;

    return VMM_OK;

_fail:

    if (mdata) {
        if (mdata->root_dir) {
            vmm_free(mdata->root_dir);
        }

        vmm_free(mdata);
    }

    return retval;
}

/**
 * @brief 卸载 ISO9660 文件系统
 *
 * @details 按 VFS 的 unmount 回调契约实现，只释放挂载时分配的私有数据：
 *          根目录缓存与 iso9660_mount_data 结构，不执行任何 IO。
 *
 * @param[in] m 挂载点
 *
 * @return 始终返回 VMM_OK
 */
static int iso9660fs_unmount(struct mount *m)
{
    struct iso9660_mount_data *mdata = m->m_data;

    if (mdata) {
        if (mdata->root_dir) {
            vmm_free(mdata->root_dir);
        }

        vmm_free(mdata);
    }

    m->m_data = NULL;

    return VMM_OK;
}

/**
 * @brief 同步挂载点元数据
 *
 * @details 按 VFS 的 msync 回调契约实现；文件系统只读，没有需要回写的
 *          元数据，因此为空实现。
 *
 * @param[in] m 挂载点
 *
 * @return 始终返回 VMM_OK
 */
static int iso9660fs_msync(struct mount *m)
{
    /* Not required (read-only filesystem) */
    return VMM_OK;
}

/**
 * @brief 为新 vnode 分配文件系统私有数据
 *
 * @details 按 VFS 的 vget 回调契约实现；ISO9660 不需要额外的 vnode 私有
 *          数据，目录项属性在 lookup() 中直接写入 vnode。
 *
 * @param[in] m 挂载点
 * @param[in] v 新建的 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int iso9660fs_vget(struct mount *m, struct vnode *v)
{
    /* Not required */
    return VMM_OK;
}

/**
 * @brief 释放 vnode 的文件系统私有数据
 *
 * @details 按 VFS 的 vput 回调契约实现；vget() 未分配私有数据，因此无需
 *          释放，也不执行 IO。
 *
 * @param[in] m 挂载点
 * @param[in] v 待销毁的 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int iso9660fs_vput(struct mount *m, struct vnode *v)
{
    /* Not required */
    return VMM_OK;
}

/**
 * @brief 从 ISO9660 普通文件读取数据
 *
 * @details 按 VFS 的 read 回调契约实现。只处理 VREG 类型；先把请求长度
 *          截断到文件剩余长度（v_size - off），再以 v_data 保存的文件
 *          起始字节偏移（start_lba * 2048）加上 off 得到设备字节偏移，
 *          直接调用块设备读取接口。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 文件内字节偏移
 * @param[out] buf 接收缓冲区
 * @param[in] len 请求读取的字节数
 *
 * @return 实际读取的字节数；类型不符、偏移越界时返回 0
 */
static size_t iso9660fs_read(struct vnode *v, loff_t off, void *buf, size_t len)
{
    uint64_t toff;
    size_t   size = 0;

    if (v->v_type != VREG) {
        return 0;
    }

    if (off >= v->v_size) {
        return 0;
    }

    size = len;

    if ((v->v_size - off) < size) {
        size = v->v_size - off;
    }

    toff = (uint64_t)(v->v_data);
    size = vmm_block_device_read(v->v_mount->m_device, (uint8_t *)buf, (toff + off), size);

    return size;
}

/**
 * @brief 写入 ISO9660 文件
 *
 * @details 按 VFS 的 write 回调契约实现；文件系统只读，始终拒绝写入。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 文件内字节偏移
 * @param[in] buf 待写入数据
 * @param[in] len 请求写入的字节数
 *
 * @return 始终返回 0
 */
static size_t iso9660fs_write(struct vnode *v, loff_t off, void *buf, size_t len)
{
    /* Not required (read-only filesystem) */
    return 0;
}

/**
 * @brief 截断 ISO9660 文件
 *
 * @details 按 VFS 的 truncate 回调契约实现；文件系统只读，不支持改变
 *          文件长度。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 目标长度
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_truncate(struct vnode *v, loff_t off)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 同步 ISO9660 文件
 *
 * @details 按 VFS 的 sync 回调契约实现；文件系统只读，没有脏数据。
 *
 * @param[in] v 文件 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int iso9660fs_sync(struct vnode *v)
{
    /* Not required (read-only filesystem) */
    return VMM_OK;
}

/**
 * @brief 在单份目录数据中按名字查找目录项
 *
 * @details 从 pdentry 开始，把缓冲区按 struct dir_entry 逐条解释，利用每条
 *          记录自身的 len 前进。ident_len 为 1 的记录（"." 与 ".."）被跳过；
 *          其余记录取 ident_len 与 VFS_MAX_NAME 的较小值作为名字长度，与
 *          dir_name 做 strncmp 比较。遇到 len 为 0 的记录表示目录结束。
 *
 * @param[in] dir_name 待查找的名字（不含路径分隔符）
 * @param[in] pdentry 目录数据缓冲区起始地址
 *
 * @return 找到时返回指向缓冲区内部目录项记录的指针；未找到返回 NULL
 *
 * @note 名字比较既未剥离 ISO9660 的 ";1" 版本后缀，也只比较目录项名字
 *       长度个字符，因此查询名更长且以其为前缀时也会命中。
 *       属代码现状，本批仅登记不改。
 */
static struct dir_entry *lookup_dentry(const char *dir_name, struct dir_entry *pdentry)
{
    uint8_t          *root_dir;
    struct dir_entry *dentry;
    uint32_t          toffs               = 0, dentry_id_len, nlen;
    char              cname[VFS_MAX_NAME] = {0};

    if (!dir_name || !pdentry) {
        return NULL;
    }

    root_dir = (uint8_t *)pdentry;

    for (;;) {
        dentry = (struct dir_entry *)root_dir;

        if (dentry->len == 0) {
            return NULL;
        }

        if (dentry->ident_len == 1) {
            toffs += dentry->len;
            root_dir += dentry->len;
            continue;
        }

        dentry_id_len = dentry->ident_len;
        nlen          = (dentry_id_len >= VFS_MAX_NAME ? VFS_MAX_NAME : dentry_id_len);
        memset(cname, 0, sizeof(cname));
        strncpy(cname, (const char *)dentry->vdata, nlen);

        if (strncmp(cname, dir_name, nlen)) {
            toffs += dentry->len;
            root_dir += dentry->len;
            continue;
        }

        break;
    }

    return dentry;
}

/**
 * @brief 按路径逐级定位目录项
 *
 * @details 复制 path 并保证末尾带 '/'，跳过前导 '/' 后取出第一个路径分量，
 *          在当前目录缓冲区中查找；命中后按 dlen.lsb 分配缓冲区，并从
 *          start_lba * 2048 处读出子目录数据，递归解析剩余路径。路径为空
 *          或只剩 '/' 时直接返回起始目录项。
 *
 * @param[in] mdev 块设备
 * @param[in] path 相对路径
 * @param[in] pdentry 当前目录的数据缓冲区起点
 *
 * @return 找到时返回指向对应目录项记录的指针；失败返回 NULL
 *
 * @note 局部缓冲区 rpath 只有 VFS_MAX_NAME 字节，却用 strlen(path) 作为
 *       vmm_snprintf() 的长度参数并写 rpath[len]，路径较长时会越界；
 *       每解析一级目录分配的缓冲区在递归返回后不再释放，存在内存泄漏。
 *       属代码现状，本批仅登记不改。
 */
static struct dir_entry *path_to_dentry(vmm_block_device_t *mdev, const char *path, struct dir_entry *pdentry)
{
    char              dirname[VFS_MAX_NAME] = {0};
    struct dir_entry *dentry, *d_root;
    int               i   = 0, rd;
    int               len = 0;
    char              rpath[VFS_MAX_NAME];

    len = strlen(path);

    if (!len) {
        return NULL;
    }

    vmm_snprintf(rpath, len, "%s", path);

    if (rpath[len - 1] != '/') {
        rpath[len]     = '/';
        rpath[len + 1] = 0;
    }

    path = rpath;

    if (*path == '/') {
        path++;

        if (!*path) {
            return pdentry;
        }
    }

    while (*path && *path != '/') {
        dirname[i] = *path;
        path++;
        i++;
    }

    dentry = lookup_dentry(dirname, pdentry);

    if (dentry) {
        d_root = vmm_zalloc(dentry->dlen.lsb);
        rd     = vmm_block_device_read(mdev, (uint8_t *)d_root, (dentry->start_lba.lsb * 2048), dentry->dlen.lsb);

        if (rd != dentry->dlen.lsb) {
            vmm_free(d_root);
            return NULL;
        }

        dentry = path_to_dentry(mdev, path, d_root);
    }

    return dentry;
}

/**
 * @brief 读取一个 ISO9660 目录项
 *
 * @details 按 VFS 的 readdir 回调契约实现。先用 path_to_dentry() 取得
 *          dv->v_path 对应的目录数据，再加上目录内偏移 off 定位当前记录；
 *          逐条扫描并跳过 ident_len 为 1 的记录，把名字中的 ";1" 版本后缀
 *          去掉，再尝试读取紧随名字的 Rock Ridge PX 扩展以获得 POSIX 模式；
 *          最后由模式推导 d_type，填写 d_name、d_off 与 d_reclen（本条记录
 *          结束位置相对本次起点的字节数，供 VFS 推进目录偏移）。
 *
 * @param[in] dv 目录 vnode
 * @param[in] off 目录内字节偏移
 * @param[out] d 输出目录项
 *
 * @return 成功返回 0；目录结束返回 VMM_ERR_NOENT
 *
 * @note path_to_dentry() 的返回值未做 NULL 检查便直接解引用，目录数据损坏
 *       或内存不足时会空指针访问。属代码现状，本批仅登记不改。
 */
static int iso9660fs_readdir(struct vnode *dv, loff_t off, struct dirent *d)
{
    struct iso9660_mount_data *mdata              = dv->v_mount->m_data;
    char                       name[VFS_MAX_NAME] = {0};
    struct dir_entry          *dentry;
    uint8_t                   *root_dir = NULL;
    uint32_t                   dentry_id_len, nlen;
    uint64_t                   mode = 0, toffs = 0;
    struct rrip_px_data       *px_data = NULL;

    BUG_ON(mdata == NULL);
    BUG_ON(mdata->root_dir == NULL);

    root_dir = (uint8_t *)path_to_dentry(mdata->mdev, dv->v_path, mdata->root_dir);

    root_dir += off;

    for (;;) {
        dentry = (struct dir_entry *)root_dir;

        if (dentry->len == 0) {
            return VMM_ERR_NOENT;
        }

        if (dentry->ident_len == 1) {
            toffs += dentry->len;
            root_dir += dentry->len;
            continue;
        }

        dentry_id_len = dentry->ident_len;
        nlen          = (dentry_id_len >= VFS_MAX_NAME ? VFS_MAX_NAME : dentry_id_len);
        memset(name, 0, sizeof(name));
        strncpy(name, (const char *)dentry->vdata, nlen);

        if (name[nlen - 2] == ';') {
            name[nlen - 2] = 0;
            name[nlen - 1] = 0;
        }

        if (dentry_id_len % 2) {
            px_data = (struct rrip_px_data *)(&dentry->vdata[nlen]);
        } else {
            px_data = (struct rrip_px_data *)(&dentry->vdata[nlen + 1]);
        }

        if (px_data->signature[0] == 'P' && px_data->signature[1] == 'X') {
            mode = px_data->f_mode;
        }

        toffs += dentry->len;

        break;
    }

    if ((mode & 00170000) == 0140000) {
        d->d_type = DT_SOCK;
    } else if ((mode & 00170000) == 0120000) {
        d->d_type = DT_LNK;
    } else if ((mode & 00170000) == 0100000) {
        d->d_type = DT_REG;
    } else if ((mode & 00170000) == 0060000) {
        d->d_type = DT_BLK;
    } else if ((mode & 00170000) == 0040000) {
        d->d_type = DT_DIR;
    } else if ((mode & 00170000) == 0020000) {
        d->d_type = DT_CHR;
    } else if ((mode & 00170000) == 0010000) {
        d->d_type = DT_FIFO;
    } else {
        d->d_type = DT_REG;
    }

    memset(d->d_name, 0, sizeof(d->d_name));
    strncpy(d->d_name, name, nlen);

    d->d_off    = toffs;
    d->d_reclen = toffs;

    return 0;
}

/**
 * @brief 把 ISO9660 目录项时间转换为时间戳
 *
 * @details 目录项中的年份是相对 1900 的偏移，这里加上 1900 后连同月、日、
 *          时、分、秒交给 vmm_wall_clock_mktime() 换算为日历时间，并截断为
 *          32 位返回。
 *
 * @param[in] dt 目录项内嵌的时间结构
 *
 * @return 打包后的 32 位时间值
 */
static uint32_t iso9660_pack_timestamp(struct dir_entry_datetime *dt)
{
    uint32_t packed_time;
    packed_time = (uint32_t)vmm_wall_clock_mktime(1900 + dt->year, dt->month, dt->day, dt->hour, dt->minute, dt->second);

    return packed_time;
}

/**
 * @brief 在目录中查找子项并填充 vnode 属性
 *
 * @details 按 VFS 的 lookup 回调契约实现。取得 dv->v_path 对应目录数据后
 *          顺序扫描记录，跳过 "."、".."，比较前剥离 ";1" 后缀；命中后解析
 *          可选 Rock Ridge PX 扩展，把时间戳、v_type、权限位写入 vnode，
 *          v_size 取目录项数据长度 dlen.lsb，v_data 保存文件数据起始字节
 *          偏移（start_lba * 2048）。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] name 子项名字
 * @param[out] v 待填充的子项 vnode
 *
 * @return 成功返回 0；目录结束仍未找到返回 VMM_ERR_NOENT
 *
 * @note 局部变量 mode 未初始化，若目录项没有 PX 扩展，后续将用未初始化的
 *       值决定 v_type 与 v_mode。属代码现状，本批仅登记不改。
 */
static int iso9660fs_lookup(struct vnode *dv, const char *name, struct vnode *v)
{
    struct iso9660_mount_data *mdata = dv->v_mount->m_data;
    uint64_t                   toffs = 0;
    uint8_t                   *root_dir;
    struct dir_entry          *dentry;
    uint32_t                   dentry_id_len, nlen;
    uint64_t                   mode;
    struct rrip_px_data       *px_data             = NULL;
    char                       cname[VFS_MAX_NAME] = {0};

    BUG_ON(mdata == NULL);
    BUG_ON(mdata->root_dir == NULL);

    root_dir = (uint8_t *)path_to_dentry(mdata->mdev, dv->v_path, mdata->root_dir);

    for (;;) {
        dentry = (struct dir_entry *)root_dir;

        if (dentry->len == 0) {
            return VMM_ERR_NOENT;
        }

        if (dentry->ident_len == 1) {
            toffs += dentry->len;
            root_dir += dentry->len;
            continue;
        }

        dentry_id_len = dentry->ident_len;
        nlen          = (dentry_id_len >= VFS_MAX_NAME ? VFS_MAX_NAME : dentry_id_len);
        memset(cname, 0, sizeof(cname));
        strncpy(cname, (const char *)dentry->vdata, nlen);

        if (cname[nlen - 2] == ';') {
            cname[nlen - 2] = 0;
            cname[nlen - 1] = 0;
            nlen -= 2;
        }

        if (strncmp(cname, name, nlen)) {
            toffs += dentry->len;
            root_dir += dentry->len;
            continue;
        }

        if (dentry_id_len % 2) {
            px_data = (struct rrip_px_data *)(&dentry->vdata[nlen]);
        } else {
            px_data = (struct rrip_px_data *)(&dentry->vdata[nlen + 1]);
        }

        if (px_data->signature[0] == 'P' && px_data->signature[1] == 'X') {
            mode = px_data->f_mode;
        }

        toffs += dentry->len;

        break;
    }

    v->v_mtime = v->v_ctime = v->v_atime = iso9660_pack_timestamp(&dentry->datetime);

    v->v_mode                            = 0;

    if ((mode & 00170000) == 0140000) {
        v->v_type = VSOCK;
        v->v_mode |= S_IFSOCK;
    } else if ((mode & 00170000) == 0120000) {
        v->v_type = VLNK;
        v->v_mode |= S_IFLNK;
    } else if ((mode & 00170000) == 0100000) {
        v->v_type = VREG;
        v->v_mode |= S_IFREG;
    } else if ((mode & 00170000) == 0060000) {
        v->v_type = VBLK;
        v->v_mode |= S_IFBLK;
    } else if ((mode & 00170000) == 0040000) {
        v->v_type = VDIR;
        v->v_mode |= S_IFDIR;
    } else if ((mode & 00170000) == 0020000) {
        v->v_type = VCHR;
        v->v_mode |= S_IFCHR;
    } else if ((mode & 00170000) == 0010000) {
        v->v_type = VFIFO;
        v->v_mode |= S_IFIFO;
    } else {
        v->v_type = VREG;
    }

    v->v_mode |= (mode & 00400) ? S_IRUSR : 0;
    v->v_mode |= (mode & 00200) ? S_IWUSR : 0;
    v->v_mode |= (mode & 00100) ? S_IXUSR : 0;
    v->v_mode |= (mode & 00040) ? S_IRGRP : 0;
    v->v_mode |= (mode & 00020) ? S_IWGRP : 0;
    v->v_mode |= (mode & 00010) ? S_IXGRP : 0;
    v->v_mode |= (mode & 00004) ? S_IROTH : 0;
    v->v_mode |= (mode & 00002) ? S_IWOTH : 0;
    v->v_mode |= (mode & 00001) ? S_IXOTH : 0;

    v->v_size = dentry->dlen.lsb;

    v->v_data = (void *)((uint64_t)(dentry->start_lba.lsb * 2048));

    return 0;
}

/**
 * @brief 创建 ISO9660 文件
 *
 * @details 按 VFS 的 create 回调契约实现；文件系统只读，不支持创建。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] filename 新文件名
 * @param[in] mode 文件权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_create(struct vnode *dv, const char *filename, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 删除 ISO9660 文件
 *
 * @details 按 VFS 的 remove 回调契约实现；文件系统只读，不支持删除。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] v 待删除文件 vnode
 * @param[in] name 文件名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_remove(struct vnode *dv, struct vnode *v, const char *name)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 重命名 ISO9660 文件
 *
 * @details 按 VFS 的 rename 回调契约实现；文件系统只读，不支持重命名。
 *
 * @param[in] sv 源父目录 vnode
 * @param[in] sname 源文件名
 * @param[in] v 源文件 vnode
 * @param[in] dv 目标父目录 vnode
 * @param[in] dname 目标文件名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_rename(struct vnode *sv, const char *sname, struct vnode *v, struct vnode *dv, const char *dname)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 创建 ISO9660 目录
 *
 * @details 按 VFS 的 mkdir 回调契约实现；文件系统只读，不支持创建目录。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] name 新目录名
 * @param[in] mode 目录权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_mkdir(struct vnode *dv, const char *name, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 删除 ISO9660 目录
 *
 * @details 按 VFS 的 rmdir 回调契约实现；文件系统只读，不支持删除目录。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] v 待删除目录 vnode
 * @param[in] name 目录名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_rmdir(struct vnode *dv, struct vnode *v, const char *name)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 修改 ISO9660 文件权限
 *
 * @details 按 VFS 的 chmod 回调契约实现；文件系统只读，不支持修改权限。
 *
 * @param[in] v 文件 vnode
 * @param[in] mode 新权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int iso9660fs_chmod(struct vnode *v, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/* iso9660fs filesystem access descriptor */
static struct filesystem iso9660fs = {
    .name     = "iso9660",

    /* Mount point operations */
    .mount    = iso9660fs_mount,
    .unmount  = iso9660fs_unmount,
    .msync    = iso9660fs_msync,
    .vget     = iso9660fs_vget,
    .vput     = iso9660fs_vput,

    /* Vnode operations */
    .read     = iso9660fs_read,
    .write    = iso9660fs_write,
    .truncate = iso9660fs_truncate,
    .sync     = iso9660fs_sync,
    .readdir  = iso9660fs_readdir,
    .lookup   = iso9660fs_lookup,
    .create   = iso9660fs_create,
    .remove   = iso9660fs_remove,
    .rename   = iso9660fs_rename,
    .mkdir    = iso9660fs_mkdir,
    .rmdir    = iso9660fs_rmdir,
    .chmod    = iso9660fs_chmod,
};

/**
 * @brief 注册 ISO9660 文件系统驱动
 *
 * @details 模块初始化入口，把本驱动的 struct filesystem 描述结构注册到
 *          VFS 文件系统链表。
 *
 * @return 注册成功返回 VMM_OK，否则返回 vfs_filesystem_register() 的错误码
 */
static int __init iso9660fs_init(void)
{
    return vfs_filesystem_register(&iso9660fs);
}

/**
 * @brief 注销 ISO9660 文件系统驱动
 *
 * @details 模块退出入口，把本驱动从 VFS 文件系统链表移除。
 */
static void __exit iso9660fs_exit(void)
{
    vfs_filesystem_unregister(&iso9660fs);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
