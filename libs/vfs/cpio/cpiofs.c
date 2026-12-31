/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cpiofs.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief CPIO 文件系统驱动实现
 *
 * CPIO is well-known archive format. It is widely used by
 * Linux kernel for setting up contents of its initramfs/initrd.
 *
 * The below code implements a CPIO filesystem driver for read-only
 * purpose since CPIO is an archive format.
 */

#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "CPIO Filesystem Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VFS_IPRIORITY + 1)
#define MODULE_INIT      cpiofs_init
#define MODULE_EXIT      cpiofs_exit

struct cpio_newc_header {
    uint8_t c_magic[6];
    uint8_t c_ino[8];
    uint8_t c_mode[8];
    uint8_t c_uid[8];
    uint8_t c_gid[8];
    uint8_t c_nlink[8];
    uint8_t c_mtime[8];
    uint8_t c_filesize[8];
    uint8_t c_devmajor[8];
    uint8_t c_devminor[8];
    uint8_t c_rdevmajor[8];
    uint8_t c_rdevminor[8];
    uint8_t c_namesize[8];
    uint8_t c_check[8];
} __packed;

/**
 * @brief 从归档路径中取出 prefix 之后的一级名字
 *
 * @details 先跳过 path 与 prefix 可能带有的前导 '/'，要求 path 以 prefix
 *          开头；随后跳过一个 '/'，取出到下一个 '/' 或字符串结尾为止的
 *          名字并复制到 result。若剩余路径中还含有更深的 '/'（即不止一级），
 *          则返回 FALSE，从而只匹配 prefix 的直接子项。
 *
 * @param[in] path 归档中的完整路径
 * @param[in] prefix 当前目录在归档中的路径
 * @param[out] result 输出缓冲区，调用者需保证至少 VFS_MAX_NAME 字节
 *
 * @return 成功取出一级名字返回 TRUE；参数为空、前缀不匹配或剩余层级过多
 *         返回 FALSE
 *
 * @note 复制长度直接取路径分量长度，没有与 result 缓冲区大小比较，超长
 *       文件名会写越界。属代码现状，本批仅登记不改。
 */
static bool get_next_token(const char *path, const char *prefix, char *result)
{
    int         l;
    const char *p, *q;

    if (!path || !prefix || !result) {
        return FALSE;
    }

    if (*path == '/') {
        path++;
    }

    if (*prefix == '/') {
        prefix++;
    }

    l = strlen(prefix);

    if (strncmp(path, prefix, l) != 0) {
        return FALSE;
    }

    p = &path[l];

    if (*p == '\0') {
        return FALSE;
    }

    if (*p == '/') {
        p++;
    }

    if (*p == '\0') {
        return FALSE;
    }

    q = strchr(p, '/');

    if (q) {
        if (*(q + 1) != '\0') {
            return FALSE;
        }

        l = q - p;
    } else {
        l = strlen(p);
    }

    memcpy(result, p, l);
    result[l] = '\0';

    return TRUE;
}

/**
 * @brief 判断归档路径是否为 prefix 目录下的指定名字
 *
 * @details 跳过 path 与 prefix 的前导 '/'，要求 path 以 prefix 开头，再跳过
 *          一个 '/'，最后与 name 做完整字符串比较。
 *
 * @param[in] path 归档中的完整路径
 * @param[in] prefix 当前目录在归档中的路径
 * @param[in] name 待匹配的名字
 *
 * @return 完全匹配返回 TRUE，否则返回 FALSE
 */
static bool check_path(const char *path, const char *prefix, const char *name)
{
    int l;

    if (!path || !prefix || !name) {
        return FALSE;
    }

    if (path[0] == '/') {
        path++;
    }

    if (prefix[0] == '/') {
        prefix++;
    }

    l = strlen(prefix);

    if (l && (strncmp(path, prefix, l) != 0)) {
        return FALSE;
    }

    path += l;

    if (path[0] == '/') {
        path++;
    }

    if (strcmp(path, name) != 0) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 挂载 CPIO（newc 格式）文件系统
 *
 * @details 按 VFS 的 mount 回调契约实现。检查设备大小后从偏移 0 读取
 *          struct cpio_newc_header，校验 6 字节魔数 "070701"。CPIO 是归档
 *          格式，本驱动只读，因此强制 m->m_flags 为 MOUNT_RDONLY，不分配
 *          挂载私有数据（m_data 为 NULL），也不为根 vnode 分配私有数据。
 *
 * @param[in] m 挂载点
 * @param[in] dev 块设备名称，不允许为 NULL
 * @param[in] flags 调用者请求的挂载标志，本实现忽略并强制只读
 *
 * @return 成功返回 VMM_OK；dev 为空或魔数不符返回 VMM_ERR_INVALID；设备
 *         过小返回 VMM_ERR_FAIL；头部读取不完整返回 VMM_ERR_IO
 */
static int cpiofs_mount(struct mount *m, const char *dev, uint32_t flags)
{
    uint64_t                read_count;
    struct cpio_newc_header header;

    if (dev == NULL) {
        return VMM_ERR_INVALID;
    }

    if (vmm_block_device_total_size(m->m_device) <= sizeof(struct cpio_newc_header)) {
        return VMM_ERR_FAIL;
    }

    read_count = vmm_block_device_read(m->m_device, (uint8_t *)(&header), 0, sizeof(struct cpio_newc_header));

    if (read_count != sizeof(struct cpio_newc_header)) {
        return VMM_ERR_IO;
    }

    if (strncmp((const char *)header.c_magic, "070701", 6) != 0) {
        return VMM_ERR_INVALID;
    }

    m->m_flags        = MOUNT_RDONLY; /* We treat CPIO filesystem as read-only */
    m->m_root->v_data = NULL;
    m->m_data         = NULL;

    return VMM_OK;
}

/**
 * @brief 卸载 CPIO 文件系统
 *
 * @details 按 VFS 的 unmount 回调契约实现，只把 m_data 置空，没有需要
 *          释放的私有数据，也不执行 IO。
 *
 * @param[in] m 挂载点
 *
 * @return 始终返回 VMM_OK
 */
static int cpiofs_unmount(struct mount *m)
{
    m->m_data = NULL;

    return VMM_OK;
}

/**
 * @brief 同步 CPIO 挂载点元数据
 *
 * @details 按 VFS 的 msync 回调契约实现；归档只读，没有脏元数据。
 *
 * @param[in] m 挂载点
 *
 * @return 始终返回 VMM_OK
 */
static int cpiofs_msync(struct mount *m)
{
    /* Not required (read-only filesystem) */
    return VMM_OK;
}

/**
 * @brief 为新 vnode 分配文件系统私有数据
 *
 * @details 按 VFS 的 vget 回调契约实现；CPIO 不需要 vnode 私有数据，文件
 *          数据偏移直接存放在 v_data 中。
 *
 * @param[in] m 挂载点
 * @param[in] v 新建的 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int cpiofs_vget(struct mount *m, struct vnode *v)
{
    /* Not required */
    return VMM_OK;
}

/**
 * @brief 释放 vnode 的文件系统私有数据
 *
 * @details 按 VFS 的 vput 回调契约实现；vget() 未分配私有数据，无需释放。
 *
 * @param[in] m 挂载点
 * @param[in] v 待销毁的 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int cpiofs_vput(struct mount *m, struct vnode *v)
{
    /* Not required */
    return VMM_OK;
}

/**
 * @brief 从 CPIO 归档中的普通文件读取数据
 *
 * @details 按 VFS 的 read 回调契约实现。只处理 VREG；把长度截断到
 *          v_size - off，再以 v_data 保存的文件数据在设备上的字节偏移加上
 *          off 作为读取位置，直接调用块设备读取接口。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 文件内字节偏移
 * @param[out] buf 接收缓冲区
 * @param[in] len 请求读取的字节数
 *
 * @return 实际读取的字节数；类型不符或偏移越界时返回 0
 */
static size_t cpiofs_read(struct vnode *v, loff_t off, void *buf, size_t len)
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

    toff = (uint64_t)((uint64_t)(v->v_data));
    size = vmm_block_device_read(v->v_mount->m_device, (uint8_t *)buf, (toff + off), size);

    return size;
}

/**
 * @brief 写入 CPIO 文件
 *
 * @details 按 VFS 的 write 回调契约实现；归档格式只读，始终拒绝写入。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 文件内字节偏移
 * @param[in] buf 待写入数据
 * @param[in] len 请求写入的字节数
 *
 * @return 始终返回 0
 */
static size_t cpiofs_write(struct vnode *v, loff_t off, void *buf, size_t len)
{
    /* Not required (read-only filesystem) */
    return 0;
}

/**
 * @brief 截断 CPIO 文件
 *
 * @details 按 VFS 的 truncate 回调契约实现；归档只读，不支持改变长度。
 *
 * @param[in] v 文件 vnode
 * @param[in] off 目标长度
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_truncate(struct vnode *v, loff_t off)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 同步 CPIO 文件
 *
 * @details 按 VFS 的 sync 回调契约实现；归档只读，没有脏数据。
 *
 * @param[in] v 文件 vnode
 *
 * @return 始终返回 VMM_OK
 */
static int cpiofs_sync(struct vnode *v)
{
    /* Not required (read-only filesystem) */
    return VMM_OK;
}

/**
 * @brief 读取一个 CPIO 目录项
 *
 * @details 按 VFS 的 readdir 回调契约实现。每次调用都从归档偏移 0 开始
 *          顺序扫描：读 newc 头部，按 8 个十六进制字符解析文件长度、
 *          名字长度与模式；名字位于头部之后，数据位于头部加补齐后的名字
 *          之后。下一头部的偏移按 110 字节头 + 名字补齐 + 数据补齐计算；
 *          由于头部长度 110 对 4 取模为 2，公式中对名字长度做了 +1 再按 4
 *          对齐、最后整体再对齐的校正。跳过全路径后由 get_next_token()
 *          判断是否为 dv->v_path 的直接子项，用匹配序号 i 与 off 比较选中
 *          目标项。命中后按模式推导 d_type，d_reclen 固定为 1，VFS 据此把
 *          f_offset 当作子项序号递增。
 *
 * @param[in] dv 目录 vnode
 * @param[in] off 目标子项的序号
 * @param[out] d 输出目录项
 *
 * @return 成功返回 0；遇到 "TRAILER!!!" 或魔数不符表示结束，返回
 *         VMM_ERR_NOENT；读取失败返回 VMM_ERR_IO
 *
 * @note 未校验 c_namesize 是否不超过 VFS_MAX_PATH 就直接读入栈缓冲区；
 *       且 path[0] == '.' 会跳过所有以点开头的文件名而不只是 "." 与 ".."。
 *       属代码现状，本批仅登记不改。
 */
static int cpiofs_readdir(struct vnode *dv, loff_t off, struct dirent *d)
{
    struct cpio_newc_header header;
    char                    path[VFS_MAX_PATH];
    char                    name[VFS_MAX_NAME];
    uint32_t                size, name_size, mode;
    uint64_t                toff = 0, rd;
    char                    buf[9];
    int                     i = 0;

    for (;;) {
        rd = vmm_block_device_read(dv->v_mount->m_device, (uint8_t *)&header, toff, sizeof(struct cpio_newc_header));

        if (!rd) {
            return VMM_ERR_IO;
        }

        if (strncmp((const char *)&header.c_magic, "070701", 6) != 0) {
            return VMM_ERR_NOENT;
        }

        buf[8] = '\0';

        memcpy(buf, &header.c_filesize, 8);
        size = strtoul((const char *)buf, NULL, 16);

        memcpy(buf, &header.c_namesize, 8);
        name_size = strtoul((const char *)buf, NULL, 16);

        memcpy(buf, &header.c_mode, 8);
        mode = strtoul((const char *)buf, NULL, 16);

        rd   = vmm_block_device_read(dv->v_mount->m_device, (uint8_t *)path, toff + sizeof(struct cpio_newc_header), name_size);

        if (!rd) {
            return VMM_ERR_IO;
        }

        if ((size == 0) && (mode == 0) && (name_size == 11) && (strncmp(path, "TRAILER!!!", 10) == 0)) {
            return VMM_ERR_NOENT;
        }

        toff += sizeof(struct cpio_newc_header);
        toff += (((name_size + 1) & ~3) + 2) + size;
        toff = (toff + 3) & ~3;

        if (path[0] == '.') {
            continue;
        }

        if (!get_next_token(path, dv->v_path, name)) {
            continue;
        }

        if (i++ == off) {
            toff = 0;
            break;
        }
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

    strncpy(d->d_name, name, VFS_MAX_NAME - 1);
    d->d_name[VFS_MAX_NAME - 1] = '\0';

    d->d_off                    = off;
    d->d_reclen                 = 1;

    return 0;
}

/**
 * @brief 在 CPIO 归档中查找子项并填充 vnode
 *
 * @details 按 VFS 的 lookup 回调契约实现。从偏移 0 顺序扫描 newc 头部，
 *          解析文件大小、名字长度、模式与 mtime（均为 8 位十六进制）；
 *          跳过 "TRAILER!!!" 之前的所有不匹配项，用 check_path() 判断归档
 *          路径是否为 dv->v_path 下名为 name 的直接子项。命中后把 mtime
 *          同时写入 v_atime、v_mtime、v_ctime，按 POSIX 模式推导 v_type 与
 *          权限位，v_size 取文件大小，v_data 取数据区字节偏移（头部长度 +
 *          名字补齐长度）。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] name 子项名字
 * @param[out] v 待填充的 vnode
 *
 * @return 成功返回 0；归档结束仍未找到返回 VMM_ERR_NOENT；读取失败返回
 *         VMM_ERR_IO
 *
 * @note 与 readdir 相同，c_namesize 未做上界检查即读入 VFS_MAX_PATH 大小
 *       的栈缓冲区。属代码现状，本批仅登记不改。
 */
static int cpiofs_lookup(struct vnode *dv, const char *name, struct vnode *v)
{
    struct cpio_newc_header header;
    char                    path[VFS_MAX_PATH];
    uint32_t                size, name_size, mode, mtime;
    uint64_t                off = 0, rd;
    uint8_t                 buf[9];

    for (;;) {
        rd = vmm_block_device_read(dv->v_mount->m_device, (uint8_t *)&header, off, sizeof(struct cpio_newc_header));

        if (!rd) {
            return VMM_ERR_IO;
        }

        if (strncmp((const char *)header.c_magic, "070701", 6) != 0) {
            return VMM_ERR_NOENT;
        }

        buf[8] = '\0';

        memcpy(buf, &header.c_filesize, 8);
        size = strtoul((const char *)buf, NULL, 16);

        memcpy(buf, &header.c_namesize, 8);
        name_size = strtoul((const char *)buf, NULL, 16);

        memcpy(buf, &header.c_mode, 8);
        mode = strtoul((const char *)buf, NULL, 16);

        memcpy(buf, &header.c_mtime, 8);
        mtime = strtoul((const char *)buf, NULL, 16);

        rd    = vmm_block_device_read(dv->v_mount->m_device, (uint8_t *)path, off + sizeof(struct cpio_newc_header), name_size);

        if (!rd) {
            return VMM_ERR_IO;
        }

        if ((size == 0) && (mode == 0) && (name_size == 11) && (strncmp(path, "TRAILER!!!", 10) == 0)) {
            return VMM_ERR_NOENT;
        }

        if ((path[0] != '.') && check_path(path, dv->v_path, name)) {
            break;
        }

        off += sizeof(struct cpio_newc_header);
        off += (((name_size + 1) & ~3) + 2) + size;
        off = (off + 3) & ~0x3;
    }

    v->v_atime = mtime;
    v->v_mtime = mtime;
    v->v_ctime = mtime;

    v->v_mode  = 0;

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

    v->v_size = size;

    off += sizeof(struct cpio_newc_header);
    off += (((name_size + 1) & ~3) + 2);
    v->v_data = (void *)((uint64_t)off);

    return 0;
}

/**
 * @brief 创建 CPIO 文件
 *
 * @details 按 VFS 的 create 回调契约实现；归档只读，不支持创建。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] filename 新文件名
 * @param[in] mode 文件权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_create(struct vnode *dv, const char *filename, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 删除 CPIO 文件
 *
 * @details 按 VFS 的 remove 回调契约实现；归档只读，不支持删除。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] v 待删除文件 vnode
 * @param[in] name 文件名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_remove(struct vnode *dv, struct vnode *v, const char *name)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 重命名 CPIO 文件
 *
 * @details 按 VFS 的 rename 回调契约实现；归档只读，不支持重命名。
 *
 * @param[in] sv 源父目录 vnode
 * @param[in] sname 源文件名
 * @param[in] v 源文件 vnode
 * @param[in] dv 目标父目录 vnode
 * @param[in] dname 目标文件名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_rename(struct vnode *sv, const char *sname, struct vnode *v, struct vnode *dv, const char *dname)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 创建 CPIO 目录
 *
 * @details 按 VFS 的 mkdir 回调契约实现；归档只读，不支持创建目录。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] name 新目录名
 * @param[in] mode 目录权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_mkdir(struct vnode *dv, const char *name, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 删除 CPIO 目录
 *
 * @details 按 VFS 的 rmdir 回调契约实现；归档只读，不支持删除目录。
 *
 * @param[in] dv 父目录 vnode
 * @param[in] v 待删除目录 vnode
 * @param[in] name 目录名
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_rmdir(struct vnode *dv, struct vnode *v, const char *name)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/**
 * @brief 修改 CPIO 文件权限
 *
 * @details 按 VFS 的 chmod 回调契约实现；归档只读，不支持修改权限。
 *
 * @param[in] v 文件 vnode
 * @param[in] mode 新权限位
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int cpiofs_chmod(struct vnode *v, uint32_t mode)
{
    /* Not allowed (read-only filesystem) */
    return VMM_ERR_FAIL;
}

/* cpiofs filesystem */
static struct filesystem cpiofs = {
    .name     = "cpio",

    /* Mount point operations */
    .mount    = cpiofs_mount,
    .unmount  = cpiofs_unmount,
    .msync    = cpiofs_msync,
    .vget     = cpiofs_vget,
    .vput     = cpiofs_vput,

    /* Vnode operations */
    .read     = cpiofs_read,
    .write    = cpiofs_write,
    .truncate = cpiofs_truncate,
    .sync     = cpiofs_sync,
    .readdir  = cpiofs_readdir,
    .lookup   = cpiofs_lookup,
    .create   = cpiofs_create,
    .remove   = cpiofs_remove,
    .rename   = cpiofs_rename,
    .mkdir    = cpiofs_mkdir,
    .rmdir    = cpiofs_rmdir,
    .chmod    = cpiofs_chmod,
};

/**
 * @brief 注册 CPIO 文件系统驱动
 *
 * @details 模块初始化入口，把本驱动的 struct filesystem 描述结构注册到
 *          VFS 文件系统链表。
 *
 * @return 注册成功返回 VMM_OK，否则返回 vfs_filesystem_register() 的错误码
 */
static int __init cpiofs_init(void)
{
    return vfs_filesystem_register(&cpiofs);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cpiofs_exit(void)
{
    vfs_filesystem_unregister(&cpiofs);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
