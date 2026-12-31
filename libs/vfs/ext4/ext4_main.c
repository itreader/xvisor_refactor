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
 * @file ext4_main.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief Ext4 文件系统驱动
 *
 * Ext2、Ext3 与 Ext4 是 Linux、FreeBSD、NetBSD 等类 Unix 系统中广泛使用
 * 的文件系统。
 *
 * Ext4 向下兼容 Ext2 与 Ext3；事实上，关闭相关特性后 Ext2 与 Ext3 可以
 * 直接按 Ext4 挂载。
 */

#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include "ext4_control.h"
#include "ext4_node.h"

#define MODULE_DESC      "Ext4 Filesystem Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VFS_IPRIORITY + 1)
#define MODULE_INIT      ext4fs_init
#define MODULE_EXIT      ext4fs_exit

/**
 * @brief 挂载 Ext4 文件系统
 *
 * @details 分配并初始化控制结构，初始化并加载根节点（inode 2）；随后由
 *          inode 模式映射根 vnode 的类型、权限位、时间戳和大小，并把控制
 *          结构保存到挂载点。
 *
 * @param[in] m 挂载点
 * @param[in] dev 设备名（未使用）
 * @param[in] flags 挂载标志（未使用）
 *
 * @return VMM_OK 表示成功；内存不足返回 VMM_ERR_NOMEM；其余为控制结构或
 *         根节点初始化的错误码
 */

int ext4fs_mount(struct mount *m, const char *dev, uint32_t flags)
{
    int                    rc;
    uint16_t               rootmode;
    struct ext4fs_control *ctrl;
    struct ext4fs_node    *root;

    ctrl = vmm_zalloc(sizeof(struct ext4fs_control));

    if (!ctrl) {
        return VMM_ERR_NOMEM;
    }

    /* Setup control info */
    rc = ext4fs_control_init(ctrl, m->m_device);

    if (rc) {
        goto fail;
    }

    /* Setup root node */
    root = m->m_root->v_data;
    rc   = ext4fs_node_init(root);

    if (rc) {
        goto fail;
    }

    rc = ext4fs_node_load(ctrl, 2, root);

    if (rc) {
        goto fail;
    }

    rootmode          = __le16(root->inode.mode);

    m->m_root->v_mode = 0;

    switch (rootmode & EXT2_S_IFMASK) {
        case EXT2_S_IFSOCK:
            m->m_root->v_type = VSOCK;
            m->m_root->v_mode |= S_IFSOCK;
            break;

        case EXT2_S_IFLNK:
            m->m_root->v_type = VLNK;
            m->m_root->v_mode |= S_IFLNK;
            break;

        case EXT2_S_IFREG:
            m->m_root->v_type = VREG;
            m->m_root->v_mode |= S_IFREG;
            break;

        case EXT2_S_IFBLK:
            m->m_root->v_type = VBLK;
            m->m_root->v_mode |= S_IFBLK;
            break;

        case EXT2_S_IFDIR:
            m->m_root->v_type = VDIR;
            m->m_root->v_mode |= S_IFDIR;
            break;

        case EXT2_S_IFCHR:
            m->m_root->v_type = VCHR;
            m->m_root->v_mode |= S_IFCHR;
            break;

        case EXT2_S_IFIFO:
            m->m_root->v_type = VFIFO;
            m->m_root->v_mode |= S_IFIFO;
            break;

        default:
            m->m_root->v_type = VUNK;
            break;
    };

    m->m_root->v_mode |= (rootmode & EXT2_S_IRUSR) ? S_IRUSR : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IWUSR) ? S_IWUSR : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IXUSR) ? S_IXUSR : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IRGRP) ? S_IRGRP : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IWGRP) ? S_IWGRP : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IXGRP) ? S_IXGRP : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IROTH) ? S_IROTH : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IWOTH) ? S_IWOTH : 0;

    m->m_root->v_mode |= (rootmode & EXT2_S_IXOTH) ? S_IXOTH : 0;

    m->m_root->v_ctime = __le32(root->inode.ctime);

    m->m_root->v_atime = __le32(root->inode.atime);

    m->m_root->v_mtime = __le32(root->inode.mtime);

    m->m_root->v_size  = ext4fs_node_get_size(root);

    /* Save control as mount point data */
    m->m_data          = ctrl;

    return VMM_OK;

fail:
    vmm_free(ctrl);

    return rc;
}

/**
 * @brief 卸载 Ext4 文件系统
 *
 * @details 释放控制结构的位图等资源并释放控制结构本身。
 *
 * @param[in] m 挂载点
 *
 * @return m_data 为空返回 VMM_ERR_FAIL；否则为控制结构退出的返回值
 */

static int ext4fs_unmount(struct mount *m)
{
    int                    rc;
    struct ext4fs_control *ctrl = m->m_data;

    if (!ctrl) {
        return VMM_ERR_FAIL;
    }

    rc = ext4fs_control_exit(ctrl);

    vmm_free(ctrl);

    return rc;
}

/**
 * @brief 同步挂载点的 Ext4 元数据
 *
 * @param[in] m 挂载点
 *
 * @return m_data 为空返回 VMM_ERR_FAIL；否则为控制结构同步的错误码
 */

static int ext4fs_msync(struct mount *m)
{
    struct ext4fs_control *ctrl = m->m_data;

    if (!ctrl) {
        return VMM_ERR_FAIL;
    }

    return ext4fs_control_sync(ctrl);
}

/**
 * @brief 为新 vnode 分配并初始化 Ext4 节点
 *
 * @details 分配节点内存并做基础初始化，然后把节点挂到 v->v_data 上；节点
 *          的 inode 信息在后续 lookup 时加载。
 *
 * @param[in] m 挂载点（未使用）
 * @param[in,out] v 目标 vnode
 *
 * @return VMM_OK 表示成功；内存不足返回 VMM_ERR_NOMEM；否则为节点初始化
 *         的错误码
 */

static int ext4fs_vget(struct mount *m, struct vnode *v)
{
    int                 rc;
    struct ext4fs_node *node;

    node = vmm_zalloc(sizeof(struct ext4fs_node));

    if (!node) {
        return VMM_ERR_NOMEM;
    }

    rc        = ext4fs_node_init(node);

    v->v_data = node;

    return rc;
}

/**
 * @brief 释放 vnode 关联的 Ext4 节点
 *
 * @param[in] m 挂载点（未使用）
 * @param[in,out] v 目标 vnode
 *
 * @return v_data 为空返回 VMM_ERR_FAIL；否则为节点退出的返回值
 */

static int ext4fs_vput(struct mount *m, struct vnode *v)
{
    int                 rc;
    struct ext4fs_node *node = v->v_data;

    if (!node) {
        return VMM_ERR_FAIL;
    }

    rc = ext4fs_node_exit(node);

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

static size_t ext4fs_read(struct vnode *v, loff_t off, void *buf, size_t len)
{
    struct ext4fs_node *node     = v->v_data;
    uint64_t            filesize = ext4fs_node_get_size(node);

    if (filesize <= off) {
        return 0;
    }

    if (filesize < (len + off)) {
        len = filesize - off;
    }

    return ext4fs_node_read(node, off, len, buf);
}

/**
 * @brief 写入文件内容
 *
 * @details 委托节点写入，并根据 inode 刷新 vnode 的大小与修改时间。
 *
 * @param[in,out] v 文件 vnode
 * @param[in] off 文件内偏移
 * @param[in] buf 待写入数据
 * @param[in] len 期望写入的字节数
 *
 * @return 实际写入的字节数
 */

static size_t ext4fs_write(struct vnode *v, loff_t off, void *buf, size_t len)
{
    uint32_t            wlen;
    struct ext4fs_node *node = v->v_data;

    wlen                     = ext4fs_node_write(node, off, len, buf);

    /* Size and mtime might have changed */
    v->v_size                = ext4fs_node_get_size(node);
    v->v_mtime               = __le32(node->inode.mtime);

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
 * @return VMM_OK 表示成功；off 不小于当前大小时返回 VMM_ERR_FAIL；其余为
 *         节点截断的错误码
 */

static int ext4fs_truncate(struct vnode *v, loff_t off)
{
    int                 rc;
    struct ext4fs_node *node     = v->v_data;
    uint64_t            fileoff  = off;
    uint64_t            filesize = ext4fs_node_get_size(node);

    if (filesize <= fileoff) {
        return VMM_ERR_FAIL;
    }

    rc = ext4fs_node_truncate(node, fileoff);

    if (rc) {
        return rc;
    }

    /* Size and mtime might have changed */
    v->v_size  = ext4fs_node_get_size(node);
    v->v_mtime = __le32(node->inode.mtime);

    return VMM_OK;
}

/**
 * @brief 同步 vnode 的 inode 与数据块
 *
 * @param[in,out] v 目标 vnode
 *
 * @return v_data 为空返回 VMM_ERR_FAIL；否则为节点同步的错误码
 */

static int ext4fs_sync(struct vnode *v)
{
    struct ext4fs_node *node = v->v_data;

    if (!node) {
        return VMM_ERR_FAIL;
    }

    return ext4fs_node_sync(node);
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

static int ext4fs_readdir(struct vnode *dv, loff_t off, struct dirent *d)
{
    struct ext4fs_node *dnode = dv->v_data;

    return ext4fs_node_read_dirent(dnode, off, d);
}

/**
 * @brief 在目录中查找名称并加载子 vnode
 *
 * @details 在父目录中定位目录项，按目录项中的 inode 号加载子节点，再根据
 *          inode 模式设置 vnode 的类型、权限位、创建/访问/修改时间与大小。
 *
 * @param[in,out] dv 目录 vnode
 * @param[in] name 待查找的文件名
 * @param[out] v 命中的子 vnode
 *
 * @return VMM_OK 表示成功；其余为目录项查找或 inode 加载的错误码
 */

static int ext4fs_lookup(struct vnode *dv, const char *name, struct vnode *v)
{
    int                 rc;
    uint16_t            filemode;
    struct ext2_dirent  dent;
    struct ext4fs_node *node  = v->v_data;
    struct ext4fs_node *dnode = dv->v_data;

    rc                        = ext4fs_node_find_dirent(dnode, name, &dent);

    if (rc) {
        return rc;
    }

    rc = ext4fs_node_load(dnode->ctrl, __le32(dent.inode), node);

    if (rc) {
        return rc;
    }

    filemode  = __le16(node->inode.mode);

    v->v_mode = 0;

    switch (filemode & EXT2_S_IFMASK) {
        case EXT2_S_IFSOCK:
            v->v_type = VSOCK;
            v->v_mode |= S_IFSOCK;
            break;

        case EXT2_S_IFLNK:
            v->v_type = VLNK;
            v->v_mode |= S_IFLNK;
            break;

        case EXT2_S_IFREG:
            v->v_type = VREG;
            v->v_mode |= S_IFREG;
            break;

        case EXT2_S_IFBLK:
            v->v_type = VBLK;
            v->v_mode |= S_IFBLK;
            break;

        case EXT2_S_IFDIR:
            v->v_type = VDIR;
            v->v_mode |= S_IFDIR;
            break;

        case EXT2_S_IFCHR:
            v->v_type = VCHR;
            v->v_mode |= S_IFCHR;
            break;

        case EXT2_S_IFIFO:
            v->v_type = VFIFO;
            v->v_mode |= S_IFIFO;
            break;

        default:
            v->v_type = VUNK;
            break;
    };

    v->v_mode |= (filemode & EXT2_S_IRUSR) ? S_IRUSR : 0;

    v->v_mode |= (filemode & EXT2_S_IWUSR) ? S_IWUSR : 0;

    v->v_mode |= (filemode & EXT2_S_IXUSR) ? S_IXUSR : 0;

    v->v_mode |= (filemode & EXT2_S_IRGRP) ? S_IRGRP : 0;

    v->v_mode |= (filemode & EXT2_S_IWGRP) ? S_IWGRP : 0;

    v->v_mode |= (filemode & EXT2_S_IXGRP) ? S_IXGRP : 0;

    v->v_mode |= (filemode & EXT2_S_IROTH) ? S_IROTH : 0;

    v->v_mode |= (filemode & EXT2_S_IWOTH) ? S_IWOTH : 0;

    v->v_mode |= (filemode & EXT2_S_IXOTH) ? S_IXOTH : 0;

    v->v_ctime = __le32(node->inode.ctime);

    v->v_atime = __le32(node->inode.atime);

    v->v_mtime = __le32(node->inode.mtime);

    v->v_size  = ext4fs_node_get_size(node);

    return VMM_OK;
}

/**
 * @brief 在目录中创建普通文件
 *
 * @details 先确认名称不存在，再从父 inode 所在块组分配 inode，构造普通
 *          文件 inode（nlinks 为 1、权限取自 mode、时间戳取当前时间）并
 *          写回，最后新增目录项；写 inode 或加目录项失败时释放该 inode。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] name 新文件名
 * @param[in] mode 创建模式
 *
 * @return VMM_OK 表示成功；同名项已存在返回 VMM_ERR_EXIST；其余为 inode
 *         分配、写回或目录项新增的错误码
 */

static int ext4fs_create(struct vnode *dv, const char *name, uint32_t mode)
{
    int                 rc;
    uint16_t            filemode;
    uint32_t            inode_no;
    struct ext2_dirent  dent;
    struct ext2_inode   inode;
    struct ext4fs_node *dnode = dv->v_data;

    rc                        = ext4fs_node_find_dirent(dnode, name, &dent);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    rc = ext4fs_control_alloc_inode(dnode->ctrl, dnode->inode_no, &inode_no);

    if (rc) {
        return rc;
    }

    memset(&inode, 0, sizeof(inode));

    inode.nlinks = __le16(1);

    filemode     = EXT2_S_IFREG;
    filemode |= (mode & S_IRUSR) ? EXT2_S_IRUSR : 0;
    filemode |= (mode & S_IWUSR) ? EXT2_S_IWUSR : 0;
    filemode |= (mode & S_IXUSR) ? EXT2_S_IXUSR : 0;
    filemode |= (mode & S_IRGRP) ? EXT2_S_IRGRP : 0;
    filemode |= (mode & S_IWGRP) ? EXT2_S_IWGRP : 0;
    filemode |= (mode & S_IXGRP) ? EXT2_S_IXGRP : 0;
    filemode |= (mode & S_IROTH) ? EXT2_S_IROTH : 0;
    filemode |= (mode & S_IWOTH) ? EXT2_S_IWOTH : 0;
    filemode |= (mode & S_IXOTH) ? EXT2_S_IXOTH : 0;
    inode.mode  = __le16(filemode);

    inode.mtime = __le32(ext4fs_current_timestamp());
    inode.atime = __le32(ext4fs_current_timestamp());
    inode.ctime = __le32(ext4fs_current_timestamp());

    rc          = ext4fs_control_write_inode(dnode->ctrl, inode_no, &inode);

    if (rc) {
        ext4fs_control_free_inode(dnode->ctrl, inode_no);
        return rc;
    }

    rc = ext4fs_node_add_dirent(dnode, name, inode_no, 0);

    if (rc) {
        ext4fs_control_free_inode(dnode->ctrl, inode_no);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 删除普通文件
 *
 * @details 在父目录中定位目录项，校验 inode 号与 vnode 一致后删除目录项
 *          并释放该 inode。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] v 待删除文件的 vnode
 * @param[in] name 文件名
 *
 * @return VMM_OK 表示成功；inode 号不一致返回 VMM_ERR_INVALID；其余为
 *         查找、删除目录项或释放 inode 的错误码
 */

static int ext4fs_remove(struct vnode *dv, struct vnode *v, const char *name)
{
    int                 rc;
    struct ext2_dirent  dent;
    struct ext4fs_node *dnode = dv->v_data;
    struct ext4fs_node *node  = v->v_data;

    rc                        = ext4fs_node_find_dirent(dnode, name, &dent);

    if (rc) {
        return rc;
    }

    if (__le32(dent.inode) != node->inode_no) {
        return VMM_ERR_INVALID;
    }

    rc = ext4fs_node_del_dirent(dnode, name);

    if (rc) {
        return rc;
    }

    rc = ext4fs_control_free_inode(dnode->ctrl, node->inode_no);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 重命名或移动文件
 *
 * @details 先确认目标名称不存在，再在源目录中定位并删除源目录项，最后把
 *          同一 inode 写入目标目录。
 *
 * @param[in,out] sv 源目录 vnode
 * @param[in] sname 源文件名
 * @param[in] v 源文件 vnode（未使用）
 * @param[in,out] dv 目标目录 vnode
 * @param[in] dname 目标文件名
 *
 * @return VMM_OK 表示成功；目标已存在返回 VMM_ERR_EXIST；其余为查找、
 *         删除或新增目录项的错误码
 *
 * @note 被重命名的对象可能是目录，但代码未更新其 “..” 目录项（源码中已有
 *       FIXME），跨目录移动目录后父目录关系会出错。属代码现状，本批仅登记不改。
 */

static int ext4fs_rename(struct vnode *sv, const char *sname, struct vnode *v, struct vnode *dv, const char *dname)
{
    int                 rc;
    struct ext2_dirent  dent;
    struct ext4fs_node *snode = sv->v_data;
    struct ext4fs_node *dnode = dv->v_data;

    rc                        = ext4fs_node_find_dirent(dnode, dname, &dent);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    rc = ext4fs_node_find_dirent(snode, sname, &dent);

    if (rc) {
        return rc;
    }

    rc = ext4fs_node_del_dirent(snode, sname);

    if (rc) {
        return rc;
    }

    rc = ext4fs_node_add_dirent(dnode, dname, __le32(dent.inode), 0);

    if (rc) {
        return rc;
    }

    /* FIXME: node being renamed might be a directory, so
     * we may need to update ".." entry in directory
     */

    return VMM_OK;
}

/**
 * @brief 在目录中创建子目录
 *
 * @details 先确认名称不存在，再分配 inode 与一个数据块；把数据块清零后写入
 *          “.” 和 “..” 目录项，设置 inode 的块指针、大小与块计数，最后写回
 *          inode 并新增目录项；失败时释放已分配的块与 inode。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] name 新目录名
 * @param[in] mode 创建模式
 *
 * @return VMM_OK 表示成功；同名项已存在返回 VMM_ERR_EXIST；其余为 inode/
 *         块分配、写回或目录项新增的错误码
 */

static int ext4fs_mkdir(struct vnode *dv, const char *name, uint32_t mode)
{
    int                    rc;
    uint16_t               filemode;
    uint32_t               i, inode_no, blkno;
    char                   buf[64];
    struct ext2_dirent     dent;
    struct ext2_inode      inode;
    struct ext4fs_node    *dnode = dv->v_data;
    struct ext4fs_control *ctrl  = dnode->ctrl;

    rc                           = ext4fs_node_find_dirent(dnode, name, &dent);

    if (rc != VMM_ERR_NOENT) {
        if (!rc) {
            return VMM_ERR_EXIST;
        } else {
            return rc;
        }
    }

    rc = ext4fs_control_alloc_inode(ctrl, dnode->inode_no, &inode_no);

    if (rc) {
        return rc;
    }

    memset(&inode, 0, sizeof(inode));

    inode.nlinks = __le16(1);

    filemode     = EXT2_S_IFDIR;
    filemode |= (mode & S_IRUSR) ? EXT2_S_IRUSR : 0;
    filemode |= (mode & S_IWUSR) ? EXT2_S_IWUSR : 0;
    filemode |= (mode & S_IXUSR) ? EXT2_S_IXUSR : 0;
    filemode |= (mode & S_IRGRP) ? EXT2_S_IRGRP : 0;
    filemode |= (mode & S_IWGRP) ? EXT2_S_IWGRP : 0;
    filemode |= (mode & S_IXGRP) ? EXT2_S_IXGRP : 0;
    filemode |= (mode & S_IROTH) ? EXT2_S_IROTH : 0;
    filemode |= (mode & S_IWOTH) ? EXT2_S_IWOTH : 0;
    filemode |= (mode & S_IXOTH) ? EXT2_S_IXOTH : 0;
    inode.mode  = __le16(filemode);

    inode.mtime = __le32(ext4fs_current_timestamp());
    inode.atime = __le32(ext4fs_current_timestamp());
    inode.ctime = __le32(ext4fs_current_timestamp());

    rc          = ext4fs_control_alloc_block(ctrl, dnode->inode_no, &blkno);

    if (rc) {
        goto failed1;
    }

    memset(buf, 0, sizeof(buf));

    for (i = 0; i < ctrl->block_size; i += sizeof(buf)) {
        rc = ext4fs_devwrite(ctrl, blkno, i, sizeof(buf), buf);

        if (rc) {
            goto failed2;
        }
    }

    i              = 0;
    dent.inode     = __le32(inode_no);
    dent.filetype  = 0;
    dent.namelen   = 1;
    dent.direntlen = __le16(sizeof(dent) + 1);
    memcpy(&buf[i], &dent, sizeof(dent));
    i += sizeof(dent);
    memcpy(&buf[i], ".", 1);
    i += 1;
    dent.inode     = __le32(dnode->inode_no);
    dent.filetype  = 0;
    dent.namelen   = 2;
    dent.direntlen = __le16(ctrl->block_size - i);
    memcpy(&buf[i], &dent, sizeof(dent));
    i += sizeof(dent);
    memcpy(&buf[i], "..", 2);
    i += 2;

    rc = ext4fs_devwrite(ctrl, blkno, 0, i, buf);

    if (rc) {
        goto failed2;
    }

    inode.b.blocks.dir_blocks[0] = __le32(blkno);
    inode.size                   = __le32(ctrl->block_size);
    inode.blockcnt               = __le32(ctrl->block_size >> EXT2_SECTOR_BITS);

    rc                           = ext4fs_control_write_inode(ctrl, inode_no, &inode);

    if (rc) {
        goto failed2;
    }

    rc = ext4fs_node_add_dirent(dnode, name, inode_no, 0);

    if (rc) {
        goto failed2;
    }

    return VMM_OK;

failed2:
    ext4fs_control_free_block(ctrl, blkno);
failed1:
    ext4fs_control_free_inode(ctrl, inode_no);
    return rc;
}

/**
 * @brief 删除子目录
 *
 * @details 在父目录中定位目录项，校验 inode 号一致后先释放子目录的数据块，
 *          再删除目录项并释放 inode。
 *
 * @param[in,out] dv 父目录 vnode
 * @param[in] v 待删除目录的 vnode
 * @param[in] name 目录名
 *
 * @return VMM_OK 表示成功；inode 号不一致返回 VMM_ERR_INVALID；其余为
 *         截断、删除目录项或释放 inode 的错误码
 */

static int ext4fs_rmdir(struct vnode *dv, struct vnode *v, const char *name)
{
    int                 rc;
    struct ext2_dirent  dent;
    struct ext4fs_node *dnode = dv->v_data;
    struct ext4fs_node *node  = v->v_data;

    rc                        = ext4fs_node_find_dirent(dnode, name, &dent);

    if (rc) {
        return rc;
    }

    if (__le32(dent.inode) != node->inode_no) {
        return VMM_ERR_INVALID;
    }

    rc = ext4fs_node_truncate(node, 0);

    if (rc) {
        return rc;
    }

    rc = ext4fs_node_del_dirent(dnode, name);

    if (rc) {
        return rc;
    }

    rc = ext4fs_control_free_inode(dnode->ctrl, node->inode_no);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 修改文件或目录的权限
 *
 * @details 按 vnode 类型生成 ext2 文件类型位，与 mode 的权限位组合后写入
 *          inode.mode，同时更新访问时间并标记 inode 为脏，最后刷新 vnode
 *          的权限位。
 *
 * @param[in,out] v 目标 vnode
 * @param[in] mode 新的权限模式
 *
 * @return 始终返回 VMM_OK
 */

static int ext4fs_chmod(struct vnode *v, uint32_t mode)
{
    uint16_t            filemode;
    struct ext4fs_node *node = v->v_data;

    filemode                 = 0;

    switch (v->v_type) {
        case VSOCK:
            filemode = EXT2_S_IFSOCK;
            break;

        case VLNK:
            filemode = EXT2_S_IFLNK;
            break;

        case VREG:
            filemode = EXT2_S_IFREG;
            break;

        case VBLK:
            filemode = EXT2_S_IFBLK;
            break;

        case VDIR:
            filemode = EXT2_S_IFDIR;
            break;

        case VCHR:
            filemode = EXT2_S_IFCHR;
            break;

        case VFIFO:
            filemode = EXT2_S_IFIFO;
            break;

        default:
            filemode = 0;
            break;
    };

    filemode |= (mode & S_IRUSR) ? EXT2_S_IRUSR : 0;

    filemode |= (mode & S_IWUSR) ? EXT2_S_IWUSR : 0;

    filemode |= (mode & S_IXUSR) ? EXT2_S_IXUSR : 0;

    filemode |= (mode & S_IRGRP) ? EXT2_S_IRGRP : 0;

    filemode |= (mode & S_IWGRP) ? EXT2_S_IWGRP : 0;

    filemode |= (mode & S_IXGRP) ? EXT2_S_IXGRP : 0;

    filemode |= (mode & S_IROTH) ? EXT2_S_IROTH : 0;

    filemode |= (mode & S_IWOTH) ? EXT2_S_IWOTH : 0;

    filemode |= (mode & S_IXOTH) ? EXT2_S_IXOTH : 0;

    node->inode.mode  = __le16(filemode);

    node->inode.atime = __le32(ext4fs_current_timestamp());

    node->inode_dirty = TRUE;

    v->v_mode &= ~(S_IRWXU | S_IRWXG | S_IRWXO);

    v->v_mode |= mode;

    return VMM_OK;
}

/* ext4fs filesystem */
static struct filesystem ext4fs = {
    .name     = "ext4",

    /* Mount point operations */
    .mount    = ext4fs_mount,
    .unmount  = ext4fs_unmount,
    .msync    = ext4fs_msync,
    .vget     = ext4fs_vget,
    .vput     = ext4fs_vput,

    /* Vnode operations */
    .read     = ext4fs_read,
    .write    = ext4fs_write,
    .truncate = ext4fs_truncate,
    .sync     = ext4fs_sync,
    .readdir  = ext4fs_readdir,
    .lookup   = ext4fs_lookup,
    .create   = ext4fs_create,
    .remove   = ext4fs_remove,
    .rename   = ext4fs_rename,
    .mkdir    = ext4fs_mkdir,
    .rmdir    = ext4fs_rmdir,
    .chmod    = ext4fs_chmod,
};

/**
 * @brief Ext4 文件系统驱动初始化
 *
 * @return 注册 Ext4 文件系统的返回值
 */

static int __init ext4fs_init(void)
{
    return vfs_filesystem_register(&ext4fs);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit ext4fs_exit(void)
{
    vfs_filesystem_unregister(&ext4fs);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
