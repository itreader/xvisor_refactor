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
 * @file fat_node.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief FAT 节点操作实现
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_timer.h>

#include "fat_control.h"
#include "fat_node.h"

/**
 * @brief 在节点的目录项查找缓存中按名称查找
 *
 * @details 使用不区分大小写的比较遍历缓存槽位，命中后拷贝目录项及其
 *          在目录中的偏移和长度。
 *
 * @param[in] dnode FAT 节点
 * @param[in] name 待查找的文件名
 * @param[out] dent 命中的目录项
 * @param[out] off 目录项在目录中的起始偏移
 * @param[out] len 目录项（含长文件名项）的总长度
 *
 * @return 命中返回缓存槽位下标，未命中返回 -1
 */

static int fatfs_node_find_lookup_dirent(struct fatfs_node *dnode, const char *name, struct fat_directory_entry *dent, uint32_t *off, uint32_t *len)
{
    int i, idx;

    if (name[0] == '\0') {
        return -1;
    }

    idx = -1;

    for (i = 0; i < FAT_NODE_LOOKUP_SIZE; i++) {
        if (!strncasecmp(dnode->lookup_name[i], name, VFS_MAX_NAME)) {
            memcpy(dent, &dnode->lookup_dent[i], sizeof(*dent));
            *off = dnode->lookup_off[i];
            *len = dnode->lookup_len[i];
            idx  = i;
            break;
        }
    }

    return idx;
}

/**
 * @brief 把目录项加入节点的查找缓存
 *
 * @details 名称为空则直接返回；已存在同名项时不重复添加；否则使用
 *          lookup_victim 轮转选择一个槽位覆盖。名称超出槽位容量时放弃缓存。
 *
 * @param[in,out] dnode FAT 节点
 * @param[in] name 文件名
 * @param[in] dent 目录项内容
 * @param[in] off 目录项在目录中的起始偏移
 * @param[in] len 目录项总长度
 */

static void fatfs_node_add_lookup_dirent(struct fatfs_node *dnode, const char *name, struct fat_directory_entry *dent, uint32_t off, uint32_t len)
{
    int  idx;
    bool found = FALSE;

    if (name[0] == '\0') {
        return;
    }

    for (idx = 0; idx < FAT_NODE_LOOKUP_SIZE; idx++) {
        if (!strncasecmp(dnode->lookup_name[idx], name, VFS_MAX_NAME)) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        idx = dnode->lookup_victim;
        dnode->lookup_victim++;

        if (dnode->lookup_victim == FAT_NODE_LOOKUP_SIZE) {
            dnode->lookup_victim = 0;
        }

        if (strlcpy(&dnode->lookup_name[idx][0], name, sizeof(dnode->lookup_name[idx])) >= sizeof(dnode->lookup_name[idx])) {
            return;
        }

        memcpy(&dnode->lookup_dent[idx], dent, sizeof(*dent));
        dnode->lookup_off[idx] = off;
        dnode->lookup_len[idx] = len;
    }
}

/**
 * @brief 从节点的查找缓存中删除指定名称
 *
 * @details 命中后清空名称、偏移和长度字段。
 *
 * @param[in,out] dnode FAT 节点
 * @param[in] name 待删除的文件名
 */

static void fatfs_node_del_lookup_dirent(struct fatfs_node *dnode, const char *name)
{
    int idx;

    if (name[0] == '\0') {
        return;
    }

    for (idx = 0; idx < FAT_NODE_LOOKUP_SIZE; idx++) {
        if (!strncasecmp(dnode->lookup_name[idx], name, VFS_MAX_NAME)) {
            dnode->lookup_name[idx][0] = '\0';
            dnode->lookup_off[idx]     = 0;
            dnode->lookup_len[idx]     = 0;
            break;
        }
    }
}

/**
 * @brief 把脏的缓存簇写回块设备
 *
 * @details 仅当缓存簇有效且被标记为脏时，按数据区起始位置和簇号计算
 *          偏移，写入整个簇并清除脏标志。
 *
 * @param[in,out] node FAT 节点
 *
 * @return VMM_OK 表示成功；写入长度不符返回 VMM_ERR_IO
 */

static int fatfs_node_sync_cached_cluster(struct fatfs_node *node)
{
    uint64_t         wlen, woff;
    fatfs_control_t *ctrl = node->ctrl;

    if (node->cached_dirty && fatfs_control_valid_cluster(ctrl, node->cached_clust)) {
        woff = (uint64_t)ctrl->first_data_sector * ctrl->bytes_per_sector;
        woff += (uint64_t)(node->cached_clust - 2) * ctrl->bytes_per_cluster;

        wlen = vmm_block_device_write(ctrl->block_device, node->cached_data, woff, ctrl->bytes_per_cluster);

        if (wlen != ctrl->bytes_per_cluster) {
            return VMM_ERR_IO;
        }

        node->cached_dirty = FALSE;
    }

    return VMM_OK;
}

/**
 * @brief 把节点的父目录项写回父节点
 *
 * @details 仅在存在父节点且目录项为脏时，计算目录项在父目录中的位置并
 *          通过 fatfs_node_write 写入，成功后清除脏标志。
 *
 * @param[in,out] node FAT 节点
 *
 * @return VMM_OK 表示成功；偏移下溢返回 VMM_ERR_FAIL；写入长度不符返回
 *         VMM_ERR_IO
 *
 * @note 这里写父节点时未对父节点加锁（源码中已有 FIXME），并发访问父节点
 *       可能产生竞争。属代码现状，本批仅登记不改。
 */

static int fatfs_node_sync_parent_dent(struct fatfs_node *node)
{
    uint32_t woff, wlen;

    if (!node->parent || !node->parent_dent_dirty) {
        return VMM_OK;
    }

    woff = node->parent_dent_off + node->parent_dent_len - sizeof(node->parent_dent);

    if (woff < node->parent_dent_off) {
        return VMM_ERR_FAIL;
    }

    /* FIXME: Someone else may be accessing the parent node.
     * This code does not protect the parent node.
     */

    wlen = fatfs_node_write(node->parent, woff, sizeof(node->parent_dent), (uint8_t *)&node->parent_dent);

    if (wlen != sizeof(node->parent_dent)) {
        return VMM_ERR_IO;
    }

    node->parent_dent_dirty = FALSE;

    return VMM_OK;
}

/**
 * @brief 获取节点对应文件的字节大小
 *
 * @param[in] node FAT 节点
 *
 * @return 文件大小；node 为空时返回 0
 */

uint32_t fatfs_node_get_size(struct fatfs_node *node)
{
    if (!node) {
        return 0;
    }

    return __le32(node->parent_dent.file_size);
}

/**
 * @brief 从节点读取数据
 *
 * @details FAT12/16 的根目录没有父节点，直接从根目录扇区读取并按根区
 *          末尾截断；其他节点按簇链遍历，经由节点缓存簇读取，切换簇前
 *          会先回写脏缓存。
 *
 * @param[in,out] node FAT 节点
 * @param[in] pos 文件内起始偏移
 * @param[in] len 期望读取的字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 实际读取的字节数；出错时返回 0 或已读取的部分长度
 */

uint32_t fatfs_node_read(struct fatfs_node *node, uint32_t pos, uint32_t len, uint8_t *buf)
{
    int              rc;
    uint64_t         rlen, roff;
    uint32_t         r, cl_pos, cl_off, cl_num, cl_len;
    fatfs_control_t *ctrl = node->ctrl;

    if (!node->parent && ctrl->type != FAT_TYPE_32) {
        rlen = (uint64_t)ctrl->bytes_per_sector * ctrl->root_sectors;

        if (pos >= rlen) {
            return 0;
        }

        if ((pos + len) > rlen) {
            rlen = rlen - pos;
        } else {
            rlen = len;
        }

        roff = (uint64_t)ctrl->first_root_sector * ctrl->bytes_per_sector;
        roff += pos;
        return vmm_block_device_read(ctrl->block_device, (uint8_t *)buf, roff, rlen);
    }

    /* Allocate cached cluster memory if not already allocated */
    if (!node->cached_data) {
        node->cached_data = vmm_zalloc(ctrl->bytes_per_cluster);

        if (!node->cached_data) {
            return 0;
        }
    }

    r = 0;

    while (r < len) {
        /* Get the next cluster */
        if (r == 0) {
            cl_pos = udiv32(pos, ctrl->bytes_per_cluster);
            cl_off = pos - cl_pos * ctrl->bytes_per_cluster;
            rc     = fatfs_control_nth_cluster(ctrl, node->first_cluster, cl_pos, &cl_num);

            if (rc) {
                return 0;
            }

            cl_len = ctrl->bytes_per_cluster - cl_off;
            cl_len = (cl_len < len) ? cl_len : len;
        } else {
            cl_pos++;
            cl_off = 0;
            rc     = fatfs_control_nth_cluster(ctrl, cl_num, 1, &cl_num);

            if (rc) {
                return r;
            }

            cl_len = (ctrl->bytes_per_cluster < (len - r)) ? ctrl->bytes_per_cluster : (len - r);
        }

        /* Make sure cached cluster is updated */
        if (node->cached_clust != cl_num) {
            if (fatfs_node_sync_cached_cluster(node)) {
                return 0;
            }

            node->cached_clust = cl_num;

            roff               = (uint64_t)ctrl->first_data_sector * ctrl->bytes_per_sector;
            roff += (uint64_t)(cl_num - 2) * ctrl->bytes_per_cluster;
            rlen = vmm_block_device_read(ctrl->block_device, node->cached_data, roff, ctrl->bytes_per_cluster);

            if (rlen != ctrl->bytes_per_cluster) {
                return r;
            }
        }

        /* Read from cached cluster */
        memcpy(buf, &node->cached_data[cl_off], cl_len);

        /* Update iteration */
        r += cl_len;
        buf += cl_len;
    }

    return r;
}

/**
 * @brief 向节点写入数据
 *
 * @details FAT12/16 根目录直接写入根目录扇区；其他节点必要时分配首个
 *          簇并追加空闲簇，再按簇写入选定数据，最后更新文件大小、修改
 *          时间并把父目录项标记为脏。
 *
 * @param[in,out] node FAT 节点
 * @param[in] pos 文件内起始偏移
 * @param[in] len 期望写入的字节数
 * @param[in] buf 待写入数据
 *
 * @return 实际写入的字节数；分配失败或写入不完整时返回 0 或已写入的部分长度
 *
 * @note 更新修改时间时把分钟值写入了小时字段（lmodify_time_hours = min），
 *       生成的时间戳不正确。属代码现状，本批仅登记不改。
 */

uint32_t fatfs_node_write(struct fatfs_node *node, uint32_t pos, uint32_t len, uint8_t *buf)
{
    int              rc;
    uint64_t         woff, wlen;
    uint32_t         w, wstartcl, wendcl;
    uint32_t         cl_off, cl_num, cl_len;
    uint32_t         year, mon, day, hour, min, sec;
    fatfs_control_t *ctrl = node->ctrl;

    if (!node->parent && ctrl->type != FAT_TYPE_32) {
        wlen = (uint64_t)ctrl->bytes_per_sector * ctrl->root_sectors;

        if (pos >= wlen) {
            return 0;
        }

        if ((pos + len) > wlen) {
            wlen = wlen - pos;
        }

        woff = (uint64_t)ctrl->first_root_sector * ctrl->bytes_per_sector;
        woff += pos;
        return vmm_block_device_write(ctrl->block_device, (uint8_t *)buf, woff, wlen);
    }

    wstartcl = udiv32(pos, ctrl->bytes_per_cluster);
    wendcl   = udiv32(pos + len - 1, ctrl->bytes_per_cluster);

    /* Allocate cached cluster memory if not already allocated */
    if (!node->cached_data) {
        node->cached_data = vmm_zalloc(ctrl->bytes_per_cluster);

        if (!node->cached_data) {
            return 0;
        }
    }

    /* Sync and zero-out cached cluster buffer */
    if (fatfs_control_valid_cluster(ctrl, node->cached_clust)) {
        if (fatfs_node_sync_cached_cluster(node)) {
            return 0;
        }

        node->cached_clust = 0;
        memset(node->cached_data, 0, ctrl->bytes_per_cluster);
    }

    /* If first cluster is zero then allocate first cluster */
    if (node->first_cluster == 0) {
        rc = fatfs_control_alloc_first_cluster(ctrl, &cl_num);

        if (rc) {
            return 0;
        }

        node->first_cluster                = cl_num;

        /* Update the first cluster */
        node->parent_dent.first_cluster_hi = ((node->first_cluster >> 16) & 0xFFFF);
        node->parent_dent.first_cluster_lo = (node->first_cluster & 0xFFFF);
    }

    /* Make room for new data by appending free clusters */
    cl_num = node->first_cluster;

    for (w = 0; w <= (wendcl - wstartcl); w++) {
        if (w == 0) {
            rc = fatfs_control_nth_cluster(ctrl, cl_num, wstartcl, &cl_num);

            if (!rc) {
                continue;
            }
        } else {
            rc = fatfs_control_nth_cluster(ctrl, cl_num, 1, &cl_num);

            if (!rc) {
                continue;
            }
        }

        /* Add new cluster */
        rc = fatfs_control_append_free_cluster(ctrl, cl_num, &cl_num);

        if (rc) {
            break;
        }

        /* Write zeros to new cluster */
        woff = (uint64_t)ctrl->first_data_sector * ctrl->bytes_per_sector;
        woff += (uint64_t)(cl_num - 2) * ctrl->bytes_per_cluster;
        wlen = vmm_block_device_write(ctrl->block_device, node->cached_data, woff, ctrl->bytes_per_cluster);

        if (wlen != ctrl->bytes_per_cluster) {
            break;
        }
    }

    /* Write data to required location */
    w  = 0;
    rc = fatfs_control_nth_cluster(ctrl, node->first_cluster, wstartcl, &cl_num);

    if (rc) {
        goto done;
    }

    while (w < len) {
        /* Current cluster info */
        cl_off = umod64(pos + w, ctrl->bytes_per_cluster);
        cl_len = ctrl->bytes_per_cluster - cl_off;
        cl_len = (len < cl_len) ? len : cl_len;

        /* Write next cluster */
        woff   = (uint64_t)ctrl->first_data_sector * ctrl->bytes_per_sector;
        woff += (uint64_t)(cl_num - 2) * ctrl->bytes_per_cluster;
        woff += cl_off;
        wlen = vmm_block_device_write(ctrl->block_device, buf, woff, cl_len);

        if (wlen != cl_len) {
            break;
        }

        /* Update iteration */
        w += cl_len;
        buf += cl_len;

        /* Go to next cluster */
        rc = fatfs_control_nth_cluster(ctrl, cl_num, 1, &cl_num);

        if (rc) {
            break;
        }
    }

done:

    /* Update node size */
    if (!(node->parent_dent.file_attributes & FAT_DIRENT_SUBDIR)) {
        if (__le32(node->parent_dent.file_size) < (pos + w)) {
            node->parent_dent.file_size = __le32(pos + w);
        }
    }

    /* Update node modify time */
    fatfs_current_timestamp(&year, &mon, &day, &hour, &min, &sec);
    node->parent_dent.lmodify_date_year    = year;
    node->parent_dent.lmodify_date_month   = mon;
    node->parent_dent.lmodify_date_day     = day;
    node->parent_dent.lmodify_time_hours   = min;
    node->parent_dent.lmodify_time_minutes = min;
    node->parent_dent.lmodify_time_seconds = sec;

    /* Mark node directory entry as dirty */
    node->parent_dent_dirty                = TRUE;

    return w;
}

/**
 * @brief 把节点截断到指定长度
 *
 * @details FAT12/16 根目录直接忽略；否则定位截断后最后一个簇，释放其后
 *          的所有簇，并据截断位置清空首簇或把前一簇标记为末簇，随后更新
 *          文件大小、修改时间与父目录项脏标志。
 *
 * @param[in,out] node FAT 节点
 * @param[in] pos 保留的字节数
 *
 * @return VMM_OK 表示成功；其余为簇定位、释放或标记末簇的错误码
 *
 * @note 更新修改时间时把分钟值写入了小时字段（lmodify_time_hours = min），
 *       生成的时间戳不正确。属代码现状，本批仅登记不改。
 *
 * @note 当截断点落在最后一个簇内部时，代码会按“簇数”下标调用
 *       fatfs_control_nth_cluster()，该下标已越过簇链而返回错误，导致截断
 *       失败。属代码现状，本批仅登记不改。
 */

int fatfs_node_truncate(struct fatfs_node *node, uint32_t pos)
{
    int              rc;
    uint32_t         cl_pos, cl_off, cl_num;
    uint32_t         year, mon, day, hour, min, sec;
    fatfs_control_t *ctrl = node->ctrl;

    if (!node->parent && ctrl->type != FAT_TYPE_32) {
        /* For FAT12 and FAT16 ignore root node truncation */
        return VMM_OK;
    }

    /* Determine last cluster after truncation */
    cl_pos = udiv32(pos, ctrl->bytes_per_cluster);
    cl_off = pos - cl_pos * ctrl->bytes_per_cluster;

    if (cl_off) {
        cl_pos += 1;
    }

    rc = fatfs_control_nth_cluster(ctrl, node->first_cluster, cl_pos, &cl_num);

    if (rc) {
        return rc;
    }

    /* Remove all clusters after last cluster */
    rc = fatfs_control_truncate_clusters(ctrl, cl_num);

    if (rc) {
        return rc;
    }

    /* If we are removing first cluster then set it to zero
     * else set previous cluster as last cluster
     */
    if (cl_pos == 0) {
        node->first_cluster = 0;
    } else {
        rc = fatfs_control_nth_cluster(ctrl, node->first_cluster, cl_pos - 1, &cl_num);

        if (rc) {
            return rc;
        }

        rc = fatfs_control_set_last_cluster(ctrl, cl_num);

        if (rc) {
            return rc;
        }
    }

    /* Update node size */
    if (!(node->parent_dent.file_attributes & FAT_DIRENT_SUBDIR)) {
        if (pos < __le32(node->parent_dent.file_size)) {
            node->parent_dent.file_size = __le32(pos);
        }
    }

    /* Update node modify time */
    fatfs_current_timestamp(&year, &mon, &day, &hour, &min, &sec);
    node->parent_dent.lmodify_date_year    = year;
    node->parent_dent.lmodify_date_month   = mon;
    node->parent_dent.lmodify_date_day     = day;
    node->parent_dent.lmodify_time_hours   = min;
    node->parent_dent.lmodify_time_minutes = min;
    node->parent_dent.lmodify_time_seconds = sec;

    /* Mark node directory entry as dirty */
    node->parent_dent_dirty                = TRUE;

    return VMM_OK;
}

/**
 * @brief 同步节点的缓存簇与父目录项
 *
 * @details 先回写脏的缓存簇，再回写脏的父目录项。
 *
 * @param[in,out] node FAT 节点
 *
 * @return VMM_OK 表示成功；否则为对应回写步骤的错误码
 */

int fatfs_node_sync(struct fatfs_node *node)
{
    int rc;

    rc = fatfs_node_sync_cached_cluster(node);

    if (rc) {
        return rc;
    }

    rc = fatfs_node_sync_parent_dent(node);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 初始化 FAT 节点
 *
 * @details 清空父节点、父目录项、首簇、缓存状态与目录项查找表，并绑定
 *          所属的 FAT 控制结构。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[out] node 待初始化的节点
 *
 * @return 始终返回 VMM_OK
 */

int fatfs_node_init(fatfs_control_t *ctrl, struct fatfs_node *node)
{
    int idx;

    node->ctrl            = ctrl;
    node->parent          = NULL;
    node->parent_dent_off = 0;
    node->parent_dent_len = 0;
    memset(&node->parent_dent, 0, sizeof(struct fat_directory_entry));
    node->parent_dent_dirty = FALSE;
    node->first_cluster     = 0;

    node->cached_clust      = 0;
    node->cached_data       = NULL;
    node->cached_dirty      = FALSE;

    node->lookup_victim     = 0;

    for (idx = 0; idx < FAT_NODE_LOOKUP_SIZE; idx++) {
        node->lookup_name[idx][0] = '\0';
        node->lookup_off[idx]     = 0;
        node->lookup_len[idx]     = 0;
    }

    return VMM_OK;
}

/**
 * @brief 释放 FAT 节点占用的缓存
 *
 * @details 若缓存簇内存存在则释放，并复位簇号、指针与脏标志。
 *
 * @param[in,out] node FAT 节点
 *
 * @return 始终返回 VMM_OK
 */

int fatfs_node_exit(struct fatfs_node *node)
{
    if (node->cached_data) {
        vmm_free(node->cached_data);
        node->cached_clust = 0;
        node->cached_data  = NULL;
        node->cached_dirty = FALSE;
    }

    return VMM_OK;
}

/**
 * @brief 计算 11 字节短文件名的长文件名校验和
 *
 * @details 对每个字节执行循环右移一位后累加，用于关联短文件名与长文件名
 *          目录项。
 *
 * @param[in] name 指向 11 字节短文件名（8 字节名 + 3 字节扩展名）
 *
 * @return 8 位校验和
 */

static uint8_t fatfs_node_lfn_checksum(const uint8_t *name)
{
    int     i;
    uint8_t sum = 0;

    for (i = 11; i; i--) {
        sum = ((sum & 1) << 7) + (sum >> 1) + *name++;
    }

    return sum;
}

/**
 * @brief 读取目录中的一个有效目录项
 *
 * @details 从给定偏移开始逐项扫描，跳过已删除项、"."/".." 项和卷标，
 *          组装并校验长文件名，必要时由短文件名生成小写名称，最后填充
 *          dirent 并把目录项加入查找缓存。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] off 目录内偏移，必须按目录项大小对齐
 * @param[out] d 输出的目录项信息
 *
 * @return VMM_OK 表示成功；偏移未对齐返回 VMM_ERR_INVALID；读取不完整
 *         返回 VMM_ERR_IO；到达目录末尾返回 VMM_ERR_NOENT；名称过长返回
 *         VMM_ERR_OVERFLOW
 */

int fatfs_node_read_dirent(struct fatfs_node *dnode, loff_t off, struct dirent *d)
{
    uint32_t                   i, rlen, len;
    uint8_t                    lcsum = 0, dcsum = 0, check[11];
    char                       lname[VFS_MAX_NAME];
    struct fat_directory_entry dent;
    struct fat_longname        lfn;
    uint32_t                   fileoff = (uint32_t)off;

    if (umod32(fileoff, sizeof(struct fat_directory_entry))) {
        return VMM_ERR_INVALID;
    }

    memset(lname, 0, sizeof(lname));
    d->d_off    = off;
    d->d_reclen = 0;

    for (;;) {
        rlen = fatfs_node_read(dnode, fileoff, sizeof(struct fat_directory_entry), (uint8_t *)&dent);

        if (rlen != sizeof(struct fat_directory_entry)) {
            return VMM_ERR_IO;
        }

        if (dent.dos_file_name[0] == 0x0) {
            return VMM_ERR_NOENT;
        }

        d->d_reclen += sizeof(struct fat_directory_entry);
        fileoff += sizeof(struct fat_directory_entry);

        if ((dent.dos_file_name[0] == 0xE5) || (dent.dos_file_name[0] == 0x2E)) {
            continue;
        }

        if (dent.file_attributes == FAT_LONGNAME_ATTRIBUTE) {
            memcpy(&lfn, &dent, sizeof(struct fat_longname));

            if (FAT_LONGNAME_LASTSEQ(lfn.seqno)) {
                memset(lname, 0, sizeof(lname));
                lfn.seqno = FAT_LONGNAME_SEQNO(lfn.seqno);
                lcsum     = lfn.checksum;
            }

            if ((lfn.seqno < FAT_LONGNAME_MINSEQ) || (FAT_LONGNAME_MAXSEQ < lfn.seqno)) {
                continue;
            }

            len             = (lfn.seqno - 1) * 13;
            lname[len + 0]  = (char)__le16(lfn.name_utf16_1[0]);
            lname[len + 1]  = (char)__le16(lfn.name_utf16_1[1]);
            lname[len + 2]  = (char)__le16(lfn.name_utf16_1[2]);
            lname[len + 3]  = (char)__le16(lfn.name_utf16_1[3]);
            lname[len + 4]  = (char)__le16(lfn.name_utf16_1[4]);
            lname[len + 5]  = (char)__le16(lfn.name_utf16_2[0]);
            lname[len + 6]  = (char)__le16(lfn.name_utf16_2[1]);
            lname[len + 7]  = (char)__le16(lfn.name_utf16_2[2]);
            lname[len + 8]  = (char)__le16(lfn.name_utf16_2[3]);
            lname[len + 9]  = (char)__le16(lfn.name_utf16_2[4]);
            lname[len + 10] = (char)__le16(lfn.name_utf16_2[5]);
            lname[len + 11] = (char)__le16(lfn.name_utf16_3[0]);
            lname[len + 12] = (char)__le16(lfn.name_utf16_3[1]);
            continue;
        }

        if (dent.file_attributes & FAT_DIRENT_VOLLABLE) {
            continue;
        }

        memcpy(check, dent.dos_file_name, 8);
        memcpy(&check[8], dent.dos_extension, 3);
        dcsum = fatfs_node_lfn_checksum(check);

        if (!strlen(lname)) {
            i = 8;

            while (i && (dent.dos_file_name[i - 1] == ' ')) {
                dent.dos_file_name[i - 1] = '\0';
                i--;
            }

            i = 3;

            while (i && (dent.dos_extension[i - 1] == ' ')) {
                dent.dos_extension[i - 1] = '\0';
                i--;
            }

            for (i = 0; i < 8 && dent.dos_file_name[i]; i++) {
                lname[i] = tolower(dent.dos_file_name[i]);
            }

            lname[8] = '\0';

            if (dent.dos_extension[0] != '\0') {
                len            = strlen(lname);
                lname[len]     = '.';
                lname[len + 1] = tolower(dent.dos_extension[0]);
                lname[len + 2] = tolower(dent.dos_extension[1]);
                lname[len + 3] = tolower(dent.dos_extension[2]);
                lname[len + 4] = '\0';
            }

            lcsum = dcsum;
        }

        if (lcsum != dcsum) {
            continue;
        }

        if (strlcpy(d->d_name, lname, sizeof(d->d_name)) >= sizeof(d->d_name)) {
            return VMM_ERR_OVERFLOW;
        }

        break;
    }

    if (dent.file_attributes & FAT_DIRENT_SUBDIR) {
        d->d_type = DT_DIR;
    } else {
        d->d_type = DT_REG;
    }

    /* Add dent to lookup table */
    fatfs_node_add_lookup_dirent(dnode, d->d_name, &dent, d->d_off, d->d_reclen);

    return VMM_OK;
}

/**
 * @brief 在目录中按名称查找目录项
 *
 * @details 先查询节点的查找缓存，未命中则从头扫描目录，跳过已删除项、
 *          "."/".." 项和卷标，组装并校验长文件名（无长名时由短名生成
 *          小写名称），命中后输出目录项及其偏移、长度并写入缓存。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 待查找的文件名
 * @param[out] dent 命中的目录项
 * @param[out] dent_off 目录项起始偏移
 * @param[out] dent_len 目录项总长度（含长文件名项）
 *
 * @return VMM_OK 表示找到；否则返回 VMM_ERR_NOENT
 */

int fatfs_node_find_dirent(struct fatfs_node *dnode, const char *name, struct fat_directory_entry *dent, uint32_t *dent_off, uint32_t *dent_len)
{
    uint8_t             lcsum = 0, dcsum = 0, check[11];
    uint32_t            i, off, rlen, len, lfn_off, lfn_len;
    struct fat_longname lfn;
    char                lname[VFS_MAX_NAME];

    /* Try to find in lookup table */
    if (fatfs_node_find_lookup_dirent(dnode, name, dent, dent_off, dent_len) > -1) {
        return VMM_OK;
    }

    lfn_off = 0;
    lfn_len = 0;
    memset(lname, 0, sizeof(lname));

    off = 0;

    for (;;) {
        rlen = fatfs_node_read(dnode, off, sizeof(struct fat_directory_entry), (uint8_t *)dent);

        if (rlen != sizeof(struct fat_directory_entry)) {
            return VMM_ERR_NOENT;
        }

        if (dent->dos_file_name[0] == 0x0) {
            return VMM_ERR_NOENT;
        }

        off += sizeof(struct fat_directory_entry);

        if ((dent->dos_file_name[0] == 0xE5) || (dent->dos_file_name[0] == 0x2E)) {
            continue;
        }

        if (dent->file_attributes == FAT_LONGNAME_ATTRIBUTE) {
            memcpy(&lfn, dent, sizeof(struct fat_longname));

            if (FAT_LONGNAME_LASTSEQ(lfn.seqno)) {
                lfn.seqno = FAT_LONGNAME_SEQNO(lfn.seqno);
                lfn_off   = off - sizeof(struct fat_directory_entry);
                lfn_len   = lfn.seqno * sizeof(struct fat_longname);
                lcsum     = lfn.checksum;
                memset(lname, 0, sizeof(lname));
            }

            if ((lfn.seqno < FAT_LONGNAME_MINSEQ) || (FAT_LONGNAME_MAXSEQ < lfn.seqno)) {
                continue;
            }

            len             = (lfn.seqno - 1) * 13;
            lname[len + 0]  = (char)__le16(lfn.name_utf16_1[0]);
            lname[len + 1]  = (char)__le16(lfn.name_utf16_1[1]);
            lname[len + 2]  = (char)__le16(lfn.name_utf16_1[2]);
            lname[len + 3]  = (char)__le16(lfn.name_utf16_1[3]);
            lname[len + 4]  = (char)__le16(lfn.name_utf16_1[4]);
            lname[len + 5]  = (char)__le16(lfn.name_utf16_2[0]);
            lname[len + 6]  = (char)__le16(lfn.name_utf16_2[1]);
            lname[len + 7]  = (char)__le16(lfn.name_utf16_2[2]);
            lname[len + 8]  = (char)__le16(lfn.name_utf16_2[3]);
            lname[len + 9]  = (char)__le16(lfn.name_utf16_2[4]);
            lname[len + 10] = (char)__le16(lfn.name_utf16_2[5]);
            lname[len + 11] = (char)__le16(lfn.name_utf16_3[0]);
            lname[len + 12] = (char)__le16(lfn.name_utf16_3[1]);
            continue;
        }

        if (dent->file_attributes & FAT_DIRENT_VOLLABLE) {
            continue;
        }

        memcpy(check, dent->dos_file_name, 8);
        memcpy(&check[8], dent->dos_extension, 3);
        dcsum = fatfs_node_lfn_checksum(check);

        if (!strlen(lname)) {
            lfn_off = off - sizeof(struct fat_directory_entry);
            lfn_len = 0;
            i       = 8;

            while (i && (dent->dos_file_name[i - 1] == ' ')) {
                dent->dos_file_name[i - 1] = '\0';
                i--;
            }

            i = 3;

            while (i && (dent->dos_extension[i - 1] == ' ')) {
                dent->dos_extension[i - 1] = '\0';
                i--;
            }

            for (i = 0; i < 8 && dent->dos_file_name[i]; i++) {
                lname[i] = tolower(dent->dos_file_name[i]);
            }

            lname[8] = '\0';

            if (dent->dos_extension[0] != '\0') {
                len            = strlen(lname);
                lname[len + 0] = '.';
                lname[len + 1] = tolower(dent->dos_extension[0]);
                lname[len + 2] = tolower(dent->dos_extension[1]);
                lname[len + 3] = tolower(dent->dos_extension[2]);
                lname[len + 4] = '\0';
            }

            lcsum = dcsum;
        }

        if (!strncmp(lname, name, VFS_MAX_NAME) && (lcsum == dcsum)) {
            *dent_off = lfn_off;
            *dent_len = sizeof(struct fat_directory_entry) + lfn_len;

            /* Add dent to lookup table */
            fatfs_node_add_lookup_dirent(dnode, lname, dent, *dent_off, *dent_len);

            return VMM_OK;
        }

        lfn_off = off;
        lfn_len = 0;
        memset(lname, 0, sizeof(lname));
    }

    return VMM_ERR_NOENT;
}

/**
 * @brief 在目录中新增一个目录项
 *
 * @details 按名称长度计算所需的长文件名项数量，扫描目录寻找足够的连续
 *          空闲项；随后用当前时间戳生成随机短文件名、计算校验和，写入
 *          长文件名项和最终短目录项。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 新文件名
 * @param[in] ndent 待写入的目录项模板
 *
 * @return VMM_OK 表示成功；没有足够空间返回 VMM_ERR_EXIST；写入长度不符
 *         返回 VMM_ERR_IO
 */

int fatfs_node_add_dirent(struct fatfs_node *dnode, const char *name, struct fat_directory_entry *ndent)
{
    bool                       found;
    uint8_t                    dcsum, check[11];
    uint32_t                   i, len, off, cnt, dent_cnt, dent_off;
    struct fat_directory_entry dent;
    struct fat_longname        lfn;

    /* Determine count of long filename enteries required */
    len      = strlen(name) + 1;
    dent_cnt = udiv32(len, 13);

    if ((dent_cnt * 13) < len) {
        dent_cnt++;
    }

    /* Atleast one entry in existing FAT directory entry format */
    dent_cnt += 1;

    /* Determine offset for directory enteries */
    cnt      = 0;
    found    = FALSE;
    dent_off = 0x0;

    for (;;) {
        len = fatfs_node_read(dnode, dent_off, sizeof(struct fat_directory_entry), (uint8_t *)&dent);

        if (len != sizeof(struct fat_directory_entry)) {
            cnt   = 0;
            found = TRUE;
            break;
        }

        if (dent.dos_file_name[0] == 0x0) {
            cnt   = 0;
            found = TRUE;
            break;
        }

        if ((dent.dos_file_name[0] == 0xE5) || (dent.dos_file_name[0] == 0x2E)) {
            cnt++;

            if (cnt == dent_cnt) {
                dent_off -= (cnt - 1) * sizeof(dent);
                found = TRUE;
                break;
            }
        } else {
            cnt = 0;
        }

        dent_off += sizeof(dent);
    }

    if (!found) {
        return VMM_ERR_EXIST;
    }

    /* Prepare final directory entry */
    i = (uint32_t)vmm_timer_timestamp(); /* Use timestamp for random bytes */
    vmm_snprintf((char *)check, sizeof(check), "%08x", i);
    memcpy(&dent, ndent, sizeof(dent));
    dent.dos_file_name[0] = ' ';
    dent.dos_file_name[1] = '\0';
    dent.dos_file_name[2] = check[0]; /* Random byte */
    dent.dos_file_name[3] = check[1]; /* Random byte */
    dent.dos_file_name[4] = check[2]; /* Random byte */
    dent.dos_file_name[5] = check[3]; /* Random byte */
    dent.dos_file_name[6] = check[4]; /* Random byte */
    dent.dos_file_name[7] = check[5]; /* Random byte */
    dent.dos_extension[0] = '/';
    dent.dos_extension[1] = check[6]; /* Random byte */
    dent.dos_extension[2] = check[7]; /* Random byte */

    /* Compute checksum of final directory entry */
    memcpy(check, dent.dos_file_name, 8);
    memcpy(&check[8], dent.dos_extension, 3);
    dcsum = fatfs_node_lfn_checksum(check);

    /* Write long filename enteries */
    for (cnt = 0; cnt < (dent_cnt - 1); cnt++) {
        memset(&lfn, 0xFF, sizeof(lfn));
        lfn.seqno = FAT_LONGNAME_SEQNO((dent_cnt - 1) - cnt);

        if (cnt == 0) {
            lfn.seqno |= FAT_LONGNAME_LASTSEQ_MASK;
        }

        lfn.file_attributes = FAT_LONGNAME_ATTRIBUTE;
        lfn.type            = 0;
        lfn.checksum        = dcsum;
        lfn.first_cluster   = 0;
        off                 = ((dent_cnt - 2) - cnt) * 13;
        len                 = strlen(name) + 1;

        for (i = 0; i < 13; i++) {
            if ((off + i) == len) {
                break;
            }

            if (i < 5) {
                lfn.name_utf16_1[i] = __le16((uint16_t)name[off + i]);
            } else if (i < 11) {
                lfn.name_utf16_2[i - 5] = __le16((uint16_t)name[off + i]);
            } else {
                lfn.name_utf16_3[i - 11] = __le16((uint16_t)name[off + i]);
            }
        }

        off = dent_off + cnt * sizeof(lfn);
        len = fatfs_node_write(dnode, off, sizeof(lfn), (uint8_t *)&lfn);

        if (len != sizeof(lfn)) {
            return VMM_ERR_IO;
        }
    }

    /* Write final directory entry */
    off = dent_off + (dent_cnt - 1) * sizeof(dent);
    len = fatfs_node_write(dnode, off, sizeof(dent), (uint8_t *)&dent);

    if (len != sizeof(dent)) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 删除目录项
 *
 * @details 先从查找缓存移除该名称，再用首字节为 0xE5 的全零目录项覆盖
 *          [dent_off, dent_off + dent_len) 范围内的每个目录项槽位。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 待删除的文件名
 * @param[in] dent_off 目录项起始偏移
 * @param[in] dent_len 目录项总长度（含长文件名项）
 *
 * @return VMM_OK 表示成功；写入长度不符返回 VMM_ERR_IO
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int fatfs_node_del_dirent(struct fatfs_node *dnode, const char *name, uint32_t dent_off, uint32_t dent_len)
{
    uint32_t                   off, len;
    struct fat_directory_entry dent;

    fatfs_node_del_lookup_dirent(dnode, name);

    memset(&dent, 0, sizeof(dent));
    dent.dos_file_name[0] = 0xE5;

    for (off = 0; off < dent_len; off += sizeof(dent)) {
        if ((dent_len - off) < sizeof(dent)) {
            break;
        }

        len = fatfs_node_write(dnode, dent_off + off, sizeof(dent), (uint8_t *)&dent);

        if (len != sizeof(dent)) {
            return VMM_ERR_IO;
        }
    };

    return VMM_OK;
}
