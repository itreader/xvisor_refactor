/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file fat_main.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief FAT 文件系统驱动
 *
 * FAT（File Allocation Table，文件分配表）是一种广为人知的文件系统，
 * 广泛用于 U 盘、MMC/SD 卡等可插拔存储设备。
 *
 * 更多信息参见 http://en.wikipedia.org/wiki/File_Allocation_Table
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#include "fat_control.h"
#include "fat_node.h"

#define MODULE_DESC      "FAT Filesystem Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VFS_IPRIORITY + 1)
#define MODULE_INIT      fatfs_init
#define MODULE_EXIT      fatfs_exit

/**
 * @brief 挂载 FAT 文件系统
 *
 * @details 分配控制结构并初始化 FAT 元数据；随后初始化根节点并手工填充
 *          根目录项（FAT32 使用 first_root_cluster，FAT12/16 使用固定根
 *          区），设置根 vnode 的类型、权限、时间与大小，最后保存控制结构。
 *
 * @param[in] m 挂载点
 * @param[in] dev 设备名（未使用）
 * @param[in] flags 挂载标志（未使用）
 *
 * @return VMM_OK 表示成功；内存不足返回 VMM_ERR_NOMEM；其余为 FAT 控制
 *         结构或根节点初始化的错误码
 */

static int fatfs_mount(struct mount *m, const char *dev, uint32_t flags)
{
    int                rc;
    fatfs_control_t   *ctrl;
    struct fatfs_node *root;

    ctrl = vmm_zalloc(sizeof(fatfs_control_t));

    if (!ctrl) {
        return VMM_ERR_NOMEM;
    }

    /* Setup control info */
    rc = fatfs_control_init(ctrl, m->m_device);

    if (rc) {
        goto fail;
    }

    /* Get the root fatfs node */
    root = m->m_root->v_data;
    rc   = fatfs_node_init(ctrl, root);

    if (rc) {
        goto fail;
    }

    /* Handcraft the root fatfs node */
    root->parent          = NULL;
    root->parent_dent_off = 0;
    root->parent_dent_len = sizeof(struct fat_directory_entry);
    memset(&root->parent_dent, 0, sizeof(struct fat_directory_entry));
    root->parent_dent.file_attributes = FAT_DIRENT_SUBDIR;

    if (ctrl->type == FAT_TYPE_32) {
        root->first_cluster                = ctrl->first_root_cluster;
        root->parent_dent.first_cluster_hi = __le16((root->first_cluster >> 16) & 0xFFFF);
        root->parent_dent.first_cluster_lo = __le16(root->first_cluster & 0xFFFF);
        root->parent_dent.file_size        = 0x0;
    } else {
        root->first_cluster                = 0x0;
        root->parent_dent.first_cluster_hi = 0x0;
        root->parent_dent.file_size        = 0x0;
    }

    root->parent_dent_dirty = FALSE;

    /* Handcraft the root vfs node */
    m->m_root->v_type       = VDIR;
    m->m_root->v_mode       = S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO;
    m->m_root->v_ctime      = 0;
    m->m_root->v_atime      = 0;
    m->m_root->v_mtime      = 0;
    m->m_root->v_size       = fatfs_node_get_size(root);

    /* Save control as mount point data */
    m->m_data               = ctrl;

    return VMM_OK;

fail:
    vmm_free(ctrl);
    return rc;
}

/**
 * @brief 卸载 FAT 文件系统
 *
 * @details 释放 FAT 控制结构的位图等资源并释放控制结构本身。
 *
 * @param[in] m 挂载点
 *
 * @return m_data 为空返回 VMM_ERR_FAIL；否则为控制结构退出的返回值
 */

static int fatfs_unmount(struct mount *m)
{
    int              rc;
    fatfs_control_t *ctrl = m->m_data;

    if (!ctrl) {
        return VMM_ERR_FAIL;
    }

    rc = fatfs_control_exit(ctrl);

    vmm_free(ctrl);

    return rc;
}

/**
 * @brief 同步挂载点的 FAT 元数据
 *
 * @param[in] m 挂载点
 *
 * @return m_data 为空返回 VMM_ERR_FAIL；否则为 FAT 控制结构同步的错误码
 */

static int fatfs_msync(struct mount *m)
{
    fatfs_control_t *ctrl = m->m_data;

    if (!ctrl) {
        return VMM_ERR_FAIL;
    }

    return fatfs_control_sync(ctrl);
}

/**
 * @brief 为新 vnode 分配并初始化 FAT 节点
 *
 * @details 分配节点内存并以挂载点的控制结构初始化，然后把节点挂到
 *          v->v_data 上。
 *
 * @param[in] m 挂载点
 * @param[in,out] v 目标 vnode
 *
 * @return VMM_OK 表示成功；内存不足返回 VMM_ERR_NOMEM；否则为节点初始化
 *         的错误码
 */

static int fatfs_vget(struct mount *m, struct vnode *v)
{
    int                rc;
    struct fatfs_node *node;
    fatfs_control_t   *ctrl = m->m_data;

    node                    = vmm_zalloc(sizeof(struct fatfs_node));

    if (!node) {
        return VMM_ERR_NOMEM;
    }

    rc        = fatfs_node_init(ctrl, node);

    v->v_data = node;

    return rc;
}

/**
 * @brief 释放 vnode 关联的 FAT 节点
 *
 * @param[in] m 挂载点（未使用）
 * @param[in,out] v 目标 vnode
 *
 * @return v_data 为空返回 VMM_ERR_FAIL；否则为节点退出的返回值
 */

static int fatfs_vput(struct mount *m, struct vnode *v)
{
    int                rc;
    struct fatfs_node *node = v->v_data;

    if (!node) {
        return VMM_ERR_FAIL;
    }

    rc = fatfs_node_exit(node);

    vmm_free(node);

    return rc;
}

/**
 * @brief 读取文件内容
 *
 * @details 按文件大小把读取范围截断到文件末尾，再委托节点读取。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 文件内偏移
 * @param[out] buf 接收缓冲区
 * @param[in] len 期望读取的字节数
 *
 * @return 实际读取的字节数；偏移超出文件末尾时返回 0
 */

static size_t fatfs_read(struct vnode *v, loff_t off, void *buf, size_t len)
{
    struct fatfs_node *node     = v->v_data;
    uint32_t           filesize = fatfs_node_get_size(node);

    if (filesize <= (uint32_t)off) {
        return 0;
    }

    if (filesize < (uint32_t)(len + off)) {
        len = filesize - off;
    }

    return fatfs_node_read(node, (uint32_t)off, len, buf);
}

/**
 * @brief 写入文件内容
 *
 * @details 委托节点写入，并根据节点的目录项刷新 vnode 的大小与修改时间。
 *
 * @param[in,out] v 文件 vnode
 * @param[in] off 文件内偏移
 * @param[in] buf 待写入数据
 * @param[in] len 期望写入的字节数
 *
 * @return 实际写入的字节数
 */

static size_t fatfs_write(struct vnode *v, loff_t off, void *buf, size_t len)
{
    uint32_t           wlen;
    struct fatfs_node *node = v->v_data;

    wlen                    = fatfs_node_write(node, (uint32_t)off, len, buf);

    /* Size and mtime might have changed */
    v->v_size               = fatfs_node_get_size(node);
    v->v_mtime              = fatfs_pack_timestamp(
        node->parent_dent.lmodify_date_year, node->parent_dent.lmodify_date_month, node->parent_dent.lmodify_date_day,
        node->parent_dent.lmodify_time_hours, node->parent_dent.lmodify_time_minutes, node->parent_dent.lmodify_time_seconds);

    return wlen;
}

/**
 * @brief 截断文件到指定长度
 *
 * @details 仅允许把文件缩小到 off；完成后刷新 vnode 的大小与修改时间。
 *
 * @param[in,out] v 文件 vnode
 * @param[in] off 保留的字节数，必须小于当前文件大小
 *
 * @return VMM_OK 表示成功；off 不小于当前大小时返回 VMM_ERR_INVALID；
 *         其余为节点截断的错误码
 */

static int fatfs_truncate(struct vnode *v, loff_t off)
{
    int                rc;
    struct fatfs_node *node = v->v_data;

    if ((uint32_t)off <= fatfs_node_get_size(node)) {
        return VMM_ERR_INVALID;
    }

    rc = fatfs_node_truncate(node, (uint32_t)off);

    if (rc) {
        return rc;
    }

    /* Size and mtime might have changed */
    v->v_size  = fatfs_node_get_size(node);
    v->v_mtime = fatfs_pack_timestamp(
        node->parent_dent.lmodify_date_year, node->parent_dent.lmodify_date_month, node->parent_dent.lmodify_date_day,
        node->parent_dent.lmodify_time_hours, node->parent_dent.lmodify_time_minutes, node->parent_dent.lmodify_time_seconds);

    return VMM_OK;
}

/**
 * @brief 同步 vnode 的缓存数据与目录项
 *
 * @param[in,out] v 目标 vnode
 *
 * @return v_data 为空返回 VMM_ERR_FAIL；否则为节点同步的错误码
 */

static int fatfs_sync(struct vnode *v)
{
    struct fatfs_node *node = v->v_data;

    if (!node) {
        return VMM_ERR_FAIL;
    }

    return fatfs_node_sync(node);
}

/**
 * @brief 读取目录项
 *
 * @param[in,out] dv 目录 vnode
 * @param[in] off 目录内偏移
 * @param[out] d 输出的目录项
 *
 * @return VMM_OK 表示成功；其余为节点读取目录项的错误码
 */

static int fatfs_readdir(struct vnode *dv, loff_t off, struct dirent *d)
{
    struct fatfs_node *dnode = dv->v_data;

    return fatfs_node_read_dirent(dnode, off, d);
}

/**
 * @brief 在目录中查找名称并填充子 vnode
 *
 * @details 在父目录中定位目录项，保存目录项及其位置到子节点，计算首簇
 *          号，然后根据目录项属性设置 vnode 的类型、权限（只读项去掉写
 *          权限）、创建/访问/修改时间和文件大小。
 *
 * @param[in,out] dv 目录 vnode
 * @param[in] name 待查找的文件名
 * @param[out] v 命中的子 vnode
 *
 * @return VMM_OK 表示成功；否则为目录项查找的错误码
 */

static int fatfs_lookup(struct vnode *dv, const char *name, struct vnode *v)
{
    int                        rc;
    uint32_t                   off, len;
    struct fat_directory_entry dent;
    struct fatfs_node         *node  = v->v_data;
    struct fatfs_node         *dnode = dv->v_data;

    rc                               = fatfs_node_find_dirent(dnode, name, &dent, &off, &len);

    if (rc) {
        return rc;
    }

    node->ctrl            = dnode->ctrl;
    node->parent          = dnode;
    node->parent_dent_off = off;
    node->parent_dent_len = len;
    memcpy(&node->parent_dent, &dent, sizeof(struct fat_directory_entry));

    if (dnode->ctrl->type == FAT_TYPE_32) {
        node->first_cluster = __le16(dent.first_cluster_hi);
        node->first_cluster = node->first_cluster << 16;
    } else {
        node->first_cluster = 0;
    }

    node->first_cluster |= __le16(dent.first_cluster_lo);

    v->v_mode = 0;

    if (dent.file_attributes & FAT_DIRENT_SUBDIR) {
        v->v_type = VDIR;
        v->v_mode |= S_IFDIR;
    } else {
        v->v_type = VREG;
        v->v_mode |= S_IFREG;
    }

    v->v_mode |= (S_IRWXU | S_IRWXG | S_IRWXO);

    if (dent.file_attributes & FAT_DIRENT_READONLY) {
        v->v_mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
    }

    v->v_ctime = fatfs_pack_timestamp(
        dent.create_date_year, dent.create_date_month, dent.create_date_day, dent.create_time_hours, dent.create_time_minutes,
        dent.create_time_seconds);
    v->v_atime = fatfs_pack_timestamp(dent.laccess_date_year, dent.laccess_date_month, dent.laccess_date_day, 0, 0, 0);
    v->v_mtime = fatfs_pack_timestamp(
        dent.lmodify_date_year, dent.lmodify_date_month, dent.lmodify_date_day, dent.lmodify_time_hours, dent.lmodify_time_minutes,
        dent.lmodify_time_seconds);

    v->v_size = fatfs_node_get_size(node);

    return VMM_OK;
}

/**
 * @brief 在目录中创建普通文件
 *
 * @details 先确认名称不存在，再按当前时间与权限构造目录项（无写权限时
 *          置只读属性），最后写入目录。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] name 新文件名
 * @param[in] mode 创建模式
 *
 * @return VMM_OK 表示成功；同名项已存在返回 VMM_ERR_EXIST；其余为查找或
 *         写入目录项的错误码
 */

static int fatfs_create(struct vnode *dv, const char *name, uint32_t mode)
{
    int                        rc;
    uint8_t                    fileattr;
    uint32_t                   off, len;
    uint32_t                   year, mon, day, hour, min, sec;
    struct fat_directory_entry dent;
    struct fatfs_node         *dnode = dv->v_data;

    rc                               = fatfs_node_find_dirent(dnode, name, &dent, &off, &len);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    fatfs_current_timestamp(&year, &mon, &day, &hour, &min, &sec);

    fileattr = 0;

    if (!(mode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
        fileattr |= FAT_DIRENT_READONLY;
    }

    memset(&dent, 0, sizeof(dent));
    dent.file_attributes       = fileattr;
    dent.create_time_millisecs = 0;
    dent.create_time_seconds   = sec;
    dent.create_time_minutes   = min;
    dent.create_time_hours     = hour;
    dent.create_date_day       = day;
    dent.create_date_month     = mon;
    dent.create_date_year      = year;
    dent.laccess_date_day      = day;
    dent.laccess_date_month    = mon;
    dent.laccess_date_year     = year;
    dent.first_cluster_hi      = 0;
    dent.lmodify_time_seconds  = sec;
    dent.lmodify_time_minutes  = min;
    dent.lmodify_time_hours    = hour;
    dent.lmodify_date_day      = day;
    dent.lmodify_date_month    = mon;
    dent.lmodify_date_year     = year;
    dent.first_cluster_lo      = 0;
    dent.file_size             = 0;

    rc                         = fatfs_node_add_dirent(dnode, name, &dent);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 删除普通文件
 *
 * @details 在父目录中定位目录项，校验其首簇与 vnode 记录一致后删除目录项。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] v 待删除文件的 vnode
 * @param[in] name 文件名
 *
 * @return VMM_OK 表示成功；查找失败或首簇不一致返回错误码；其余为删除
 *         目录项的错误码
 *
 * @note 删除时只移除目录项，未释放文件占用的簇链，会造成磁盘空间泄漏。
 *       属代码现状，本批仅登记不改。
 */

static int fatfs_remove(struct vnode *dv, struct vnode *v, const char *name)
{
    int                        rc;
    uint32_t                   off, len, clust;
    struct fat_directory_entry dent;
    struct fatfs_node         *dnode = dv->v_data;
    struct fatfs_node         *node  = v->v_data;

    rc                               = fatfs_node_find_dirent(dnode, name, &dent, &off, &len);

    if (rc) {
        return rc;
    }

    if (dnode->ctrl->type == FAT_TYPE_32) {
        clust = __le16(dent.first_cluster_hi);
        clust = clust << 16;
    } else {
        clust = 0;
    }

    clust |= __le16(dent.first_cluster_lo);

    if (node->first_cluster != clust) {
        return VMM_ERR_INVALID;
    }

    rc = fatfs_node_del_dirent(dnode, name, off, len);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 重命名或移动文件
 *
 * @details 先确认目标名称不存在，再在源目录中定位并删除源目录项，最后把
 *          该目录项写入目标目录。
 *
 * @param[in,out] sv 源目录 vnode
 * @param[in] sname 源文件名
 * @param[in] v 源文件 vnode（未使用）
 * @param[in,out] dv 目标目录 vnode
 * @param[in] dname 目标文件名
 *
 * @return VMM_OK 表示成功；目标已存在返回 VMM_ERR_EXIST；其余为查找、
 *         删除或新增目录项的错误码
 */

static int fatfs_rename(struct vnode *sv, const char *sname, struct vnode *v, struct vnode *dv, const char *dname)
{
    int                        rc;
    uint32_t                   off, len;
    struct fat_directory_entry dent;
    struct fatfs_node         *snode = sv->v_data;
    struct fatfs_node         *dnode = dv->v_data;

    rc                               = fatfs_node_find_dirent(dnode, dname, &dent, &off, &len);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    rc = fatfs_node_find_dirent(snode, sname, &dent, &off, &len);

    if (rc) {
        return rc;
    }

    rc = fatfs_node_del_dirent(snode, sname, off, len);

    if (rc) {
        return rc;
    }

    rc = fatfs_node_add_dirent(dnode, dname, &dent);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 在目录中创建子目录
 *
 * @details 先确认名称不存在，再按当前时间与权限构造带子目录属性的目录项，
 *          最后写入目录。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] name 新目录名
 * @param[in] mode 创建模式
 *
 * @return VMM_OK 表示成功；同名项已存在返回 VMM_ERR_EXIST；其余为查找或
 *         写入目录项的错误码
 */

static int fatfs_mkdir(struct vnode *dv, const char *name, uint32_t mode)
{
    int                        rc;
    uint8_t                    fileattr;
    uint32_t                   off, len;
    uint32_t                   year, mon, day, hour, min, sec;
    struct fat_directory_entry dent;
    struct fatfs_node         *dnode = dv->v_data;

    rc                               = fatfs_node_find_dirent(dnode, name, &dent, &off, &len);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    fatfs_current_timestamp(&year, &mon, &day, &hour, &min, &sec);

    fileattr = FAT_DIRENT_SUBDIR;

    if (!(mode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
        fileattr |= FAT_DIRENT_READONLY;
    }

    memset(&dent, 0, sizeof(dent));
    dent.file_attributes       = fileattr;
    dent.create_time_millisecs = 0;
    dent.create_time_seconds   = sec;
    dent.create_time_minutes   = min;
    dent.create_time_hours     = hour;
    dent.create_date_day       = day;
    dent.create_date_month     = mon;
    dent.create_date_year      = year;
    dent.laccess_date_day      = day;
    dent.laccess_date_month    = mon;
    dent.laccess_date_year     = year;
    dent.first_cluster_hi      = 0;
    dent.lmodify_time_seconds  = sec;
    dent.lmodify_time_minutes  = min;
    dent.lmodify_time_hours    = hour;
    dent.lmodify_date_day      = day;
    dent.lmodify_date_month    = mon;
    dent.lmodify_date_year     = year;
    dent.first_cluster_lo      = 0;
    dent.file_size             = 0;

    rc                         = fatfs_node_add_dirent(dnode, name, &dent);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 删除子目录
 *
 * @details 在父目录中定位目录项，校验首簇一致后先释放该目录的簇链，再
 *          删除目录项。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] v 待删除目录的 vnode
 * @param[in] name 目录名
 *
 * @return VMM_OK 表示成功；查找失败或首簇不一致返回错误码；其余为释放
 *         簇链或删除目录项的错误码
 */

static int fatfs_rmdir(struct vnode *dv, struct vnode *v, const char *name)
{
    int                        rc;
    uint32_t                   off, len, clust;
    struct fat_directory_entry dent;
    struct fatfs_node         *dnode = dv->v_data;
    struct fatfs_node         *node  = v->v_data;

    rc                               = fatfs_node_find_dirent(dnode, name, &dent, &off, &len);

    if (rc) {
        return rc;
    }

    if (dnode->ctrl->type == FAT_TYPE_32) {
        clust = __le16(dent.first_cluster_hi);
        clust = clust << 16;
    } else {
        clust = 0;
    }

    clust |= __le16(dent.first_cluster_lo);

    if (node->first_cluster != clust) {
        return VMM_ERR_INVALID;
    }

    rc = fatfs_control_truncate_clusters(node->ctrl, clust);

    if (rc) {
        return rc;
    }

    rc = fatfs_node_del_dirent(dnode, name, off, len);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 修改文件或目录的权限
 *
 * @details 依据 vnode 类型与 mode 的写权限位重新生成目录项属性，更新访问
 *          日期并把父目录项标记为脏，同时刷新 vnode 的权限位。
 *
 * @param[in,out] v 目标 vnode
 * @param[in] mode 新的权限模式
 *
 * @return 始终返回 VMM_OK
 *
 * @note 更新访问日期时把“日”同时写入了月份和年份字段
 *       （laccess_date_month/year = day）。属代码现状，本批仅登记不改。
 */

static int fatfs_chmod(struct vnode *v, uint32_t mode)
{
    uint8_t            fileattr;
    uint32_t           year, mon, day;
    struct fatfs_node *node = v->v_data;

    fatfs_current_timestamp(&year, &mon, &day, NULL, NULL, NULL);

    fileattr = 0;

    switch (v->v_type) {
        case VDIR:
            fileattr |= FAT_DIRENT_SUBDIR;
            break;

        default:
            break;
    };

    if (!(mode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
        fileattr |= FAT_DIRENT_READONLY;
    }

    node->parent_dent.file_attributes    = fileattr;
    node->parent_dent.laccess_date_day   = day;
    node->parent_dent.laccess_date_month = day;
    node->parent_dent.laccess_date_year  = day;
    node->parent_dent_dirty              = TRUE;

    v->v_mode &= ~(S_IRWXU | S_IRWXG | S_IRWXO);
    v->v_mode |= mode;

    return VMM_OK;
}

/* fatfs filesystem */
static struct filesystem fatfs = {
    .name     = "fat",

    /* Mount point operations */
    .mount    = fatfs_mount,
    .unmount  = fatfs_unmount,
    .msync    = fatfs_msync,
    .vget     = fatfs_vget,
    .vput     = fatfs_vput,

    /* Vnode operations */
    .read     = fatfs_read,
    .write    = fatfs_write,
    .truncate = fatfs_truncate,
    .sync     = fatfs_sync,
    .readdir  = fatfs_readdir,
    .lookup   = fatfs_lookup,
    .create   = fatfs_create,
    .remove   = fatfs_remove,
    .rename   = fatfs_rename,
    .mkdir    = fatfs_mkdir,
    .rmdir    = fatfs_rmdir,
    .chmod    = fatfs_chmod,
};

/**
 * @brief FAT 文件系统驱动初始化
 *
 * @return 注册 FAT 文件系统的返回值
 */

static int __init fatfs_init(void)
{
    return vfs_filesystem_register(&fatfs);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit fatfs_exit(void)
{
    vfs_filesystem_unregister(&fatfs);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
