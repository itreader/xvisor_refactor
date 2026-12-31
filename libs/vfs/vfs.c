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
 * @file vfs.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief 轻量级虚拟文件系统（VFS）核心实现
 */

#include <arch_atomic.h>
#include <libs/bitmap.h>
#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Light-weight VFS Library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY VFS_IPRIORITY
#define MODULE_INIT      vfs_init
#define MODULE_EXIT      vfs_exit

/** file descriptor structure */
struct file {
    vmm_mutex_t   f_lock;   /* file lock */
    uint32_t      f_flags;  /* open flag */
    loff_t        f_offset; /* current position in file */
    struct vnode *f_vnode;  /* vnode */
};

/* size of vnode hash table, must power 2 */
#define VFS_VNODE_HASH_SIZE (32)

typedef struct vfs_control {
    vmm_mutex_t          fs_list_lock;
    double_list_t        fs_list;
    vmm_mutex_t          mount_list_lock;
    double_list_t        mnt_list;
    vmm_mutex_t          vnode_list_lock[VFS_VNODE_HASH_SIZE];
    list_head_t          vnode_list[VFS_VNODE_HASH_SIZE];
    vmm_mutex_t          fd_bmap_lock;
    uint64_t            *fd_bmap;
    struct file          fd[VFS_MAX_FD];
    vmm_notifier_block_t bdev_client;
} vfs_control_t;

static vfs_control_t m_vfs_control;

/**
 * @brief 计算路径与挂载点根路径的匹配长度
 *
 * @details 逐字符比较 path 与 mount_root，直到任一方结束或字符不同。
 *          只有 mount_root 被完整匹配才算命中；命中长度为 1 时仅接受
 *          根路径 "/"，否则要求 path 剩余部分为空或以 '/' 开始，避免把
 *          "/foobar" 误判为挂载点 "/foo" 之下的路径。
 *
 * @param[in] path 待匹配的绝对路径
 * @param[in] mount_root 挂载点在父文件系统中的路径
 *
 * @return 匹配的字符数；不匹配返回 0；挂载点为根目录时返回 1
 */
static int count_match(const char *path, char *mount_root)
{
    int len = 0;

    while (*path && *mount_root) {
        if ((*path++) != (*mount_root++)) {
            break;
        }

        len++;
    }

    if (*mount_root != '\0') {
        return 0;
    }

    if ((len == 1) && (*(path - 1) == '/')) {
        return 1;
    }

    if ((*path == '\0') || (*path == '/')) {
        return len;
    }

    return 0;
}

/**
 * @brief 查找 path 所属的挂载点并定位挂载点内的相对路径
 *
 * @details 持 mount_list_lock 遍历 mnt_list，用 count_match() 选出匹配
 *          长度最大的挂载点，实现“最近挂载点优先”。随后把 *root 指向
 *          path 中挂载点路径之后的部分，并跳过连续的前导 '/'。
 *
 * @param[in] path 绝对路径
 * @param[out] mp 返回匹配到的挂载点
 * @param[out] root 返回 path 内指向挂载点内相对路径的指针，不复制字符串
 *
 * @return 找到挂载点返回 VMM_OK；参数为空或没有挂载点匹配时返回 VMM_ERR_FAIL
 *
 * @note 返回的挂载点未增加 m_refcnt，且 mount_list_lock 在返回前已释放，
 *       调用者随后使用该指针时若另一 CPU 正在卸载，存在竞态。
 *       属代码现状，本批仅登记不改。
 */
static int vfs_findroot(const char *path, struct mount **mp, char **root)
{
    struct mount *m, *tmp;
    int           len, max_len = 0;

    if (!path || !mp || !root) {
        return VMM_ERR_FAIL;
    }

    /* find mount point from nearest path */
    m = NULL;

    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    list_for_each_entry(tmp, &m_vfs_control.mnt_list, m_link)
    {
        len = count_match(path, tmp->m_path);

        if (len > max_len) {
            max_len = len;
            m       = tmp;
        }
    }

    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    if (m == NULL) {
        return VMM_ERR_FAIL;
    }

    *root = (char *)(path + max_len);

    while (**root == '/') {
        (*root)++;
    }

    *mp = m;

    return VMM_OK;
}

/**
 * @brief 从全局文件描述符位图中分配一个空闲 fd
 *
 * @details 在 fd_bmap_lock 保护下线性扫描 fd_bmap，把第一个未置位的
 *          下标置位后返回。fd 表项内容由调用者填写，由 vfs_fd_free()
 *          负责清空。
 *
 * @return 分配到的 fd，取值范围 [0, VFS_MAX_FD)；没有空闲 fd 时返回 -1
 */
static int vfs_fd_alloc(void)
{
    int i, ret = -1;

    vmm_mutex_lock(&m_vfs_control.fd_bmap_lock);

    for (i = 0; i < VFS_MAX_FD; i++) {
        if (!bitmap_isset(m_vfs_control.fd_bmap, i)) {
            bitmap_setbit(m_vfs_control.fd_bmap, i);
            ret = i;
            break;
        }
    }

    vmm_mutex_unlock(&m_vfs_control.fd_bmap_lock);

    return ret;
}

/**
 * @brief 释放文件描述符并清空对应的 file 结构
 *
 * @details fd 越界或位图未置位时直接返回。否则在 fd_bmap_lock 保护下，
 *          再持该 fd 的 f_lock 清空 f_flags、f_offset 与 f_vnode，最后
 *          清除位图位。此处不对 f_vnode 做 vput，由 vfs_close() 负责。
 *
 * @param[in] fd 待释放的文件描述符
 */
static void vfs_fd_free(int fd)
{
    if (-1 < fd && fd < VFS_MAX_FD) {
        vmm_mutex_lock(&m_vfs_control.fd_bmap_lock);

        if (bitmap_isset(m_vfs_control.fd_bmap, fd)) {
            vmm_mutex_lock(&m_vfs_control.fd[fd].f_lock);
            m_vfs_control.fd[fd].f_flags  = 0;
            m_vfs_control.fd[fd].f_offset = 0;
            m_vfs_control.fd[fd].f_vnode  = NULL;
            vmm_mutex_unlock(&m_vfs_control.fd[fd].f_lock);
            bitmap_clearbit(m_vfs_control.fd_bmap, fd);
        }

        vmm_mutex_unlock(&m_vfs_control.fd_bmap_lock);
    }
}

/**
 * @brief 把文件描述符转换为 file 结构指针
 *
 * @param[in] fd 文件描述符
 *
 * @return fd 合法时返回全局 fd 表中对应表项的地址；越界返回 NULL
 */
static struct file *vfs_fd_to_file(int fd)
{
    return (-1 < fd && fd < VFS_MAX_FD) ? &m_vfs_control.fd[fd] : NULL;
}

/**
 * @brief 由挂载点与路径计算 vnode 哈希桶下标
 *
 * @details 对 path 做 val = val * 33 + 字符 的滚动哈希，再与挂载点指针值
 *          异或，最后按位与 VFS_VNODE_HASH_SIZE - 1 得到桶下标。同一路径
 *          必须落在同一桶，因此挂载点与路径字符串共同参与哈希。
 *
 * @param[in] m 挂载点
 * @param[in] path 挂载点内的路径，可为 NULL
 *
 * @return 取值范围 [0, VFS_VNODE_HASH_SIZE) 的桶下标
 */
static uint32_t vfs_vnode_hash(struct mount *m, const char *path)
{
    uint32_t val = 0;

    if (path) {
        while (*path) {
            val = ((val << 5) + val) + *path++;
        }
    }

    return (val ^ (uint32_t)(uint64_t)m) & (VFS_VNODE_HASH_SIZE - 1);
}

/**
 * @brief 分配并初始化一个新的 vnode，并挂入 vnode 哈希表
 *
 * @details 依次完成：分配清零的 vnode、初始化链表节点与 v_lock、记录所属
 *          挂载点、把 v_refcnt 置为 1、复制路径；然后在 m_lock 保护下调用
 *          文件系统的 vget() 回调分配文件系统私有数据；成功后把挂载点
 *          m_refcnt 加 1，并在对应桶锁保护下把 vnode 加入哈希链表。
 *          新 vnode 携带 1 个引用返回给调用者，且每个 vnode 占有一个挂载点
 *          引用（m_refcnt），直到 vput 释放。
 *
 * @param[in] m vnode 所属挂载点
 * @param[in] path 挂载点内的路径
 *
 * @return 成功返回引用计数为 1 的新 vnode；路径过长、内存不足或文件系统
 *         vget() 失败时返回 NULL（失败路径不留下挂载点引用）
 */
static struct vnode *vfs_vnode_vget(struct mount *m, const char *path)
{
    int           err;
    uint32_t      hash;
    struct vnode *v;

    v    = NULL;
    hash = vfs_vnode_hash(m, path);

    if (!(v = vmm_zalloc(sizeof(struct vnode)))) {
        return NULL;
    }

    INIT_LIST_HEAD(&v->v_link);
    INIT_MUTEX(&v->v_lock);
    v->v_mount = m;
    arch_atomic_write(&v->v_refcnt, 1);

    if (strlcpy(v->v_path, path, sizeof(v->v_path)) >= sizeof(v->v_path)) {
        vmm_free(v);
        return NULL;
    }

    /* request to allocate fs specific data for vnode. */
    vmm_mutex_lock(&m->m_lock);
    err = m->m_fs->vget(m, v);
    vmm_mutex_unlock(&m->m_lock);

    if (err) {
        vmm_free(v);
        return NULL;
    }

    arch_atomic_add(&m->m_refcnt, 1);

    vmm_mutex_lock(&m_vfs_control.vnode_list_lock[hash]);
    list_add(&v->v_link, &m_vfs_control.vnode_list[hash]);
    vmm_mutex_unlock(&m_vfs_control.vnode_list_lock[hash]);

    return v;
}

/**
 * @brief 在 vnode 哈希表中查找指定挂载点下的路径
 *
 * @details 按 vfs_vnode_hash() 定位桶，在桶锁保护下比较 v_mount 与完整
 *          v_path（最多比较 VFS_MAX_PATH 字节），命中后在同一临界区内把
 *          v_refcnt 加 1，保证返回的 vnode 不会被并发 vput 释放。
 *
 * @param[in] m 挂载点
 * @param[in] path 挂载点内的路径
 *
 * @return 命中时返回引用计数已加 1 的 vnode；未命中返回 NULL
 */
static struct vnode *vfs_vnode_lookup(struct mount *m, const char *path)
{
    uint32_t      hash;
    bool          found = FALSE;
    struct vnode *v     = NULL;

    hash                = vfs_vnode_hash(m, path);

    vmm_mutex_lock(&m_vfs_control.vnode_list_lock[hash]);

    list_for_each_entry(v, &m_vfs_control.vnode_list[hash], v_link)
    {
        if ((v->v_mount == m) && (!strncmp(v->v_path, path, VFS_MAX_PATH))) {
            found = TRUE;
            break;
        }
    }

    vmm_mutex_unlock(&m_vfs_control.vnode_list_lock[hash]);

    if (!found) {
        return NULL;
    }

    arch_atomic_add(&v->v_refcnt, 1);

    return v;
}

/**
 * @brief 增加 vnode 的引用计数
 *
 * @details 使用原子加操作，可在任意上下文调用；只增加引用，不涉及锁与
 *          哈希表操作。
 *
 * @param[in] v 目标 vnode
 */
static void vfs_vnode_vref(struct vnode *v)
{
    arch_atomic_add(&v->v_refcnt, 1);
}

/**
 * @brief 减少 vnode 引用计数，计数归零时销毁 vnode
 *
 * @details 原子减 1 后若仍非零则直接返回。归零时先按 v_mount 与 v_path
 *          定位哈希桶并在桶锁保护下从链表摘除，再在挂载点 m_lock 保护下
 *          调用文件系统 vput() 释放私有数据，随后把挂载点 m_refcnt 减 1
 *          并释放 vnode 内存。每个 vnode 的销毁恰好释放一个挂载点引用。
 *
 * @param[in] v 目标 vnode
 */
static void vfs_vnode_vput(struct vnode *v)
{
    uint32_t hash;

    if (arch_atomic_sub_return(&v->v_refcnt, 1)) {
        return;
    }

    hash = vfs_vnode_hash(v->v_mount, v->v_path);

    vmm_mutex_lock(&m_vfs_control.vnode_list_lock[hash]);
    list_del(&v->v_link);
    vmm_mutex_unlock(&m_vfs_control.vnode_list_lock[hash]);

    /* deallocate fs specific data from this vnode */
    vmm_mutex_lock(&v->v_mount->m_lock);
    v->v_mount->m_fs->vput(v->v_mount, v);
    vmm_mutex_unlock(&v->v_mount->m_lock);

    arch_atomic_sub(&v->v_mount->m_refcnt, 1);

    vmm_free(v);
}

/**
 * @brief 把 vnode 属性填充到 stat 结构
 *
 * @details 先把 st 清零，st_ino 直接使用 vnode 指针值；在 v_lock 保护下
 *          读取文件长度、权限位与三个时间戳；随后按 v_type 补充
 *          S_IFREG/S_IFDIR 等类型位。字符设备与块设备把 v_data 作为
 *          st_dev 返回，uid/gid 固定为 0。
 *
 * @param[in] v 目标 vnode
 * @param[out] st 输出属性结构
 *
 * @return 成功返回 0；v_type 不属于任何已支持类型时返回 VMM_ERR_FAIL
 */
static int vfs_vnode_stat(struct vnode *v, struct stat *st)
{
    uint32_t mode;

    memset(st, 0, sizeof(struct stat));

    st->st_ino = (uint64_t)(uint64_t)v;
    vmm_mutex_lock(&v->v_lock);
    st->st_size  = v->v_size;
    mode         = v->v_mode & (S_IRWXU | S_IRWXG | S_IRWXO);
    st->st_ctime = v->v_ctime;
    st->st_atime = v->v_atime;
    st->st_mtime = v->v_mtime;
    vmm_mutex_unlock(&v->v_lock);

    switch (v->v_type) {
        case VREG:
            mode |= S_IFREG;
            break;

        case VDIR:
            mode |= S_IFDIR;
            break;

        case VBLK:
            mode |= S_IFBLK;
            break;

        case VCHR:
            mode |= S_IFCHR;
            break;

        case VLNK:
            mode |= S_IFLNK;
            break;

        case VSOCK:
            mode |= S_IFSOCK;
            break;

        case VFIFO:
            mode |= S_IFIFO;
            break;

        default:
            return VMM_ERR_FAIL;
    };

    st->st_mode = mode;

    if (v->v_type == VCHR || v->v_type == VBLK) {
        st->st_dev = (uint64_t)(uint64_t)v->v_data;
    }

    st->st_uid = 0;
    st->st_gid = 0;

    return 0;
}

/**
 * @brief 检查 vnode 是否允许指定的访问模式
 *
 * @details 在 v_lock 保护下取出 v_mode。R_OK、X_OK 分别要求任一读、执行
 *          权限位；W_OK 还要求挂载点未设置 MOUNT_RDONLY，并要求任一写权限位。
 *
 * @param[in] v 目标 vnode
 * @param[in] mode 访问模式，R_OK、W_OK、X_OK 的按位或
 *
 * @return 允许访问返回 0；否则返回 VMM_ERR_ACCESS
 */
static int vfs_vnode_access(struct vnode *v, uint32_t mode)
{
    uint32_t vmode;

    vmm_mutex_lock(&v->v_lock);
    vmode = v->v_mode;
    vmm_mutex_unlock(&v->v_lock);

    if ((mode & R_OK) && !(vmode & (S_IRUSR | S_IRGRP | S_IROTH))) {
        return VMM_ERR_ACCESS;
    }

    if (mode & W_OK) {
        if (v->v_mount->m_flags & MOUNT_RDONLY) {
            return VMM_ERR_ACCESS;
        }

        if (!(vmode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
            return VMM_ERR_ACCESS;
        }
    }

    if ((mode & X_OK) && !(vmode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
        return VMM_ERR_ACCESS;
    }

    return 0;
}

/**
 * @brief 释放一次 vfs_vnode_acquire() 取得的 vnode 及其祖先引用
 *
 * @details vfs_vnode_acquire() 在逐级解析路径时，为挂载点根和每个中间
 *          目录各保留 1 个引用，为目标 vnode 保留 1 个引用。本函数先复制
 *          v_path 并 vput 目标 vnode，然后反复截断路径、lookup 父目录，
 *          对每个父目录执行两次 vput：一次抵消本次 lookup 新增的引用，
 *          一次释放 acquire 阶段为该父目录保留的引用；最后释放挂载点根
 *          vnode 的引用。目标就是挂载点根时只做一次 vput。
 *
 * @param[in] v 待释放的 vnode，可为 NULL
 */
static void vfs_vnode_release(struct vnode *v)
{
    char         *p;
    char          path[VFS_MAX_PATH];
    struct mount *m;

    if (!v) {
        return;
    }

    m = v->v_mount;

    if (m->m_root == v) {
        vfs_vnode_vput(v);
        return;
    }

    if (strlcpy(path, v->v_path, sizeof(path)) >= sizeof(path)) {
        return;
    }

    vfs_vnode_vput(v);

    for (;;) {
        p = strrchr(path, '/');

        if (!p) {
            break;
        }

        *p = '\0';

        if (path[0] == '\0') {
            break;
        }

        v = vfs_vnode_lookup(m, path);

        if (!v) {
            continue;
        }

        /* vput for previous lookup */
        vfs_vnode_vput(v);

        /* vput for previous acquire */
        vfs_vnode_vput(v);
    }

    /* vput for mount point root */
    vfs_vnode_vput(m->m_root);
}

/**
 * @brief 按绝对路径逐级解析并取得目标 vnode
 *
 * @details 先用 vfs_findroot() 定位挂载点及挂载点内路径，再从挂载点根
 *          vnode 开始逐级处理路径分量：对每个分量先查 vnode 哈希表，
 *          未命中则 vfs_vnode_vget() 新建并在双方 v_lock 保护下调用文件
 *          系统的 lookup() 回调填充类型、权限、大小等属性。解析过程中
 *          每个祖先目录和最终目标各持有一个引用，需由 vfs_vnode_release()
 *          统一释放。
 *
 * @param[in] path 绝对路径
 * @param[out] vp 成功时返回目标 vnode，携带 1 个引用
 *
 * @return 成功返回 VMM_OK；路径不属于任何挂载点返回 VMM_ERR_NOTAVAIL；
 *         挂载点无根 vnode 返回 VMM_ERR_NOSYS；分配或文件系统 lookup 失败
 *         返回 VMM_ERR_NOMEM 或对应错误码
 *
 * @note 当路径中间分量不是目录时，代码先释放 vnode 再 `return err`，此时
 *       err 为 0，函数会以 VMM_OK 返回却没有给 *vp 赋值。
 *       属代码现状，本批仅登记不改。
 */
static int vfs_vnode_acquire(const char *path, struct vnode **vp)
{
    char         *p;
    char          node[VFS_MAX_PATH];
    struct mount *m;
    struct vnode *dv, *v;
    int           err, i, j;

    /* convert a full path name to its mount point and
     * the local node in the file system.
     */
    if (vfs_findroot(path, &m, &p)) {
        return VMM_ERR_NOTAVAIL;
    }

    /* find target vnode, started from root directory.
     * this is done to attach the fs specific data to
     * the target vnode.
     */
    if (!m->m_root) {
        return VMM_ERR_NOSYS;
    }

    dv = v = m->m_root;
    vfs_vnode_vref(dv);

    i = 0;

    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }

        if (*p == '\0') {
            break;
        }

        node[i] = '/';
        i++;
        j = i;

        while (*p != '\0' && *p != '/') {
            node[i] = *p;
            p++;
            i++;
        }

        node[i] = '\0';

        /* get a vnode for the target. */
        v       = vfs_vnode_lookup(m, node);

        if (v == NULL) {
            v = vfs_vnode_vget(m, node);

            if (v == NULL) {
                vfs_vnode_vput(dv);
                return VMM_ERR_NOMEM;
            }

            /* find a vnode in this directory. */
            vmm_mutex_lock(&v->v_lock);
            vmm_mutex_lock(&dv->v_lock);
            err = dv->v_mount->m_fs->lookup(dv, &node[j], v);
            vmm_mutex_unlock(&dv->v_lock);
            vmm_mutex_unlock(&v->v_lock);

            if (err || (*p == '/' && v->v_type != VDIR)) {
                /* not found */
                vfs_vnode_release(v);
                return err;
            }
        }

        dv = v;
    }

    *vp = v;

    return VMM_OK;
}

/**
 * @brief 强制卸载挂载点及其上覆盖的所有挂载点
 *
 * @details 用于块设备被突然移除的场景。递归处理所有 m_covered 指向本
 *          挂载点 vnode 的上层挂载点；随后把挂载点从全局链表摘除，清空
 *          所有指向本挂载点 vnode 的 fd，遍历全部哈希桶直接摘除并释放
 *          本挂载点的 vnode（调用文件系统 vput()），最后调用文件系统
 *          unmount()、释放被覆盖的 vnode 并释放 mount 结构。
 *
 * @param[in] m 待强制卸载的挂载点
 *
 * @note 调用者必须持有 mount_list_lock；本函数直接释放 vnode，不检查
 *       v_refcnt，与正常卸载路径的引用计数语义不同。
 *       属代码现状，本批仅登记不改。
 */
static void vfs_force_unmount(struct mount *m)
{
    int           i;
    bool          found;
    struct vnode *v;
    struct mount *tm;

    /* First flush mount points having
     * covered node under this mount point
     */
    for (;;) {
        /* Find temp mount point */
        found = FALSE;
        list_for_each_entry(tm, &m_vfs_control.mnt_list, m_link)
        {
            if (tm->m_covered && tm->m_covered->v_mount == m) {
                found = TRUE;
                break;
            }
        }

        if (!found) {
            break;
        }

        /* Flush temp mount point */
        vfs_force_unmount(tm);
    }

    /* Remove mount point from mount point list */
    list_del(&m->m_link);

    /* Flush all file descriptors using vnode from this mount point */
    vmm_mutex_lock(&m_vfs_control.fd_bmap_lock);

    for (i = 0; i < VFS_MAX_FD; i++) {
        if (bitmap_isset(m_vfs_control.fd_bmap, i) && (m_vfs_control.fd[i].f_vnode->v_mount == m)) {
            vmm_mutex_lock(&m_vfs_control.fd[i].f_lock);
            m_vfs_control.fd[i].f_flags  = 0;
            m_vfs_control.fd[i].f_offset = 0;
            m_vfs_control.fd[i].f_vnode  = NULL;
            vmm_mutex_unlock(&m_vfs_control.fd[i].f_lock);
            bitmap_clear(m_vfs_control.fd_bmap, i, 1);
        }
    }

    vmm_mutex_unlock(&m_vfs_control.fd_bmap_lock);

    /* Flush all vnodes from this mount point */
    for (i = 0; i < VFS_VNODE_HASH_SIZE; i++) {
        vmm_mutex_lock(&m_vfs_control.vnode_list_lock[i]);

        for (;;) {
            found = FALSE;
            list_for_each_entry(v, &m_vfs_control.vnode_list[i], v_link)
            {
                if (v->v_mount == m) {
                    found = TRUE;
                    break;
                }
            }

            if (!found) {
                break;
            }

            /* Remove vnode from hash list */
            list_del(&v->v_link);

            /* Deallocate fs specific data from this vnode */
            vmm_mutex_lock(&v->v_mount->m_lock);
            v->v_mount->m_fs->vput(v->v_mount, v);
            vmm_mutex_unlock(&v->v_mount->m_lock);

            /* Free vnode */
            vmm_free(v);
        }

        vmm_mutex_unlock(&m_vfs_control.vnode_list_lock[i]);
    }

    /* Call filesytem unmount */
    vmm_mutex_lock(&m->m_lock);
    m->m_fs->unmount(m);
    vmm_mutex_unlock(&m->m_lock);

    /* Release covering filesystem vnode */
    if (m->m_covered) {
        vfs_vnode_release(m->m_covered);
    }

    /* Free mount point */
    vmm_free(m);
}

/**
 * @brief 块设备事件通知回调，处理设备注销事件
 *
 * @details 只关心 VMM_BLOCK_DEVICE_EVENT_UNREGISTER 事件。持
 *          mount_list_lock 在挂载点链表中查找使用该块设备的挂载点，
 *          找到后调用 vfs_force_unmount() 递归强制卸载。
 *
 * @param[in] nb 通知块
 * @param[in] evt 事件编号
 * @param[in] data 事件数据，注销事件时为 struct vmm_block_device_event
 *
 * @return 处理了注销事件返回 NOTIFY_OK；其他事件或未找到挂载点返回 NOTIFY_DONE
 */
static int vfs_block_device_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    bool                           found;
    struct mount                  *m;
    struct vmm_block_device_event *e = data;

    if (evt != VMM_BLOCK_DEVICE_EVENT_UNREGISTER) {
        /* We are only interested in unregister events so,
         * don't care about this event.
         */
        return NOTIFY_DONE;
    }

    /* Lock mount point list */
    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    /* Find mount point using block device */
    found = FALSE;
    list_for_each_entry(m, &m_vfs_control.mnt_list, m_link)
    {
        if (m->m_device == e->block_device) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        /* Did not find suitable mount point so,
         * don't care about this event.
         */
        vmm_mutex_unlock(&m_vfs_control.mount_list_lock);
        return NOTIFY_DONE;
    }

    /* Force unmount */
    vfs_force_unmount(m);

    /* Unlock mount point list */
    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    return NOTIFY_OK;
}

/**
 * @brief 在指定目录挂载文件系统
 *
 * @details 处理流程：校验参数并查找文件系统；要求 dev 非空且能找到块设备；
 *          块设备为只读时强制改为 MOUNT_RDONLY；分配 mount 并复制挂载路径；
 *          若挂载点不是全局根目录，则取得被覆盖目录的 vnode 并确认其为目录；
 *          创建路径为 "/" 的根 vnode 并标记 VROOT；在 m_lock 保护下调用
 *          文件系统 mount() 回调；只读挂载时清除根 vnode 的写权限位；最后
 *          在 mount_list_lock 保护下检查同路径或同设备的重复挂载，无冲突
 *          才加入全局挂载点链表。
 *
 * @param[in] dir 挂载目录的绝对路径
 * @param[in] fsname 文件系统名称
 * @param[in] dev 块设备名称，不允许为 NULL
 * @param[in] flags 挂载标志，MOUNT_RDONLY 或 MOUNT_RW
 *
 * @return 成功返回 VMM_OK；参数非法、文件系统或设备不存在返回
 *         VMM_ERR_INVALID；内存不足返回 VMM_ERR_NOMEM；路径过长返回
 *         VMM_ERR_OVERFLOW；挂载目录不存在返回 VMM_ERR_NOENT；挂载点不是
 *         目录返回 VMM_ERR_INVALID；重复挂载返回 VMM_ERR_BUSY；其余为
 *         文件系统 mount() 回调的错误码
 */
int vfs_mount(const char *dir, const char *fsname, const char *dev, uint32_t flags)
{
    int                 err;
    vmm_block_device_t *block_device;
    struct filesystem  *fs;
    struct mount       *m, *tm;
    struct vnode       *v, *v_covered;

    BUG_ON(!vmm_scheduler_orphan_context());

    /* sanity check */
    if (!dir || *dir == '\0' || !(flags & MOUNT_MASK)) {
        return VMM_ERR_INVALID;
    }

    /* find a file system. */
    if (!(fs = vfs_filesystem_find(fsname))) {
        return VMM_ERR_INVALID;
    }

    /* NULL cannot be specified as a dev. */
    if (dev != NULL) {
        if (!(block_device = vmm_block_device_find(dev))) {
            return VMM_ERR_INVALID;
        }
    } else {
        return VMM_ERR_INVALID;
    }

    /* For read-only devices mount as read-only */
    if (block_device->flags & VMM_BLOCK_DEVICE_RDONLY) {
        flags &= ~MOUNT_RW;
        flags |= MOUNT_RDONLY;
    }

    /* create vfs mount entry. */
    if (!(m = vmm_zalloc(sizeof(struct mount)))) {
        return VMM_ERR_NOMEM;
    }

    INIT_LIST_HEAD(&m->m_link);
    INIT_MUTEX(&m->m_lock);
    m->m_fs    = fs;
    m->m_flags = flags & MOUNT_MASK;
    arch_atomic_write(&m->m_refcnt, 0);

    if (strlcpy(m->m_path, dir, sizeof(m->m_path)) >= sizeof(m->m_path)) {
        vmm_free(m);
        return VMM_ERR_OVERFLOW;
    }

    m->m_device = block_device;

    /* get vnode to be covered in the upper file system. */
    if (*dir == '/' && *(dir + 1) == '\0') {
        /* ignore if it mounts to global root directory. */
        v_covered = NULL;
    } else {
        if (vfs_vnode_acquire(dir, &v_covered) != 0) {
            vmm_free(m);
            return VMM_ERR_NOENT;
        }

        if (v_covered->v_type != VDIR) {
            vfs_vnode_release(v_covered);
            vmm_free(m);
            return VMM_ERR_INVALID;
        }
    }

    m->m_covered = v_covered;

    /* create a root vnode for this file system. */
    if (!(v = vfs_vnode_vget(m, "/"))) {
        if (m->m_covered) {
            vfs_vnode_release(m->m_covered);
        }

        vmm_free(m);
        return VMM_ERR_NOMEM;
    }

    v->v_type  = VDIR;
    v->v_flags = VROOT;
    v->v_mode  = S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO;
    m->m_root  = v;

    /* call a file system specific routine. */
    vmm_mutex_lock(&m->m_lock);
    err = m->m_fs->mount(m, dev, flags);
    vmm_mutex_unlock(&m->m_lock);

    if (err != 0) {
        vfs_vnode_release(m->m_root);

        if (m->m_covered) {
            vfs_vnode_release(m->m_covered);
        }

        vmm_free(m);
        return err;
    }

    if (m->m_flags & MOUNT_RDONLY) {
        m->m_root->v_mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
    }

    /* add to mount list */
    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    list_for_each_entry(tm, &m_vfs_control.mnt_list, m_link)
    {
        if (!strcmp(tm->m_path, dir) || ((dev != NULL) && (tm->m_device == block_device))) {
            vmm_mutex_unlock(&m_vfs_control.mount_list_lock);
            vmm_mutex_lock(&m->m_lock);
            m->m_fs->unmount(m);
            vmm_mutex_unlock(&m->m_lock);
            vfs_vnode_release(m->m_root);

            if (m->m_covered) {
                vfs_vnode_release(m->m_covered);
            }

            vmm_free(m);
            return VMM_ERR_BUSY;
        }
    }

    list_add(&m->m_link, &m_vfs_control.mnt_list);

    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(vfs_mount);

/**
 * @brief 卸载指定路径上的文件系统
 *
 * @details 持 mount_list_lock 按 m_path 查找挂载点；若挂载点引用计数大于 1
 *          说明仍有 vnode 存活，返回 VMM_ERR_BUSY；否则从链表摘除、释放锁，
 *          再在 m_lock 保护下调用文件系统 msync() 与 unmount()，随后释放
 *          根 vnode 与被覆盖 vnode、刷新底层块设备缓存并释放 mount。
 *
 * @param[in] path 挂载点路径
 *
 * @return 未找到挂载点返回 VMM_ERR_INVALID；忙返回 VMM_ERR_BUSY；否则返回
 *         msync() 回调的结果
 *
 * @note 文件系统 unmount() 回调的返回值被忽略，函数最终只返回 msync() 的
 *       结果。属代码现状，本批仅登记不改。
 */
int vfs_unmount(const char *path)
{
    int           err;
    bool          found;
    struct mount *m;

    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    found = FALSE;
    list_for_each_entry(m, &m_vfs_control.mnt_list, m_link)
    {
        if (!strcmp(path, m->m_path)) {
            found = TRUE;
            break;
        }
    }

    /* 未找到该路径对应的挂载点，直接返回错误。 */
    if (!found) {
        vmm_mutex_unlock(&m_vfs_control.mount_list_lock);
        return VMM_ERR_INVALID;
    }

    /* mount point reference count should be 1
     * otherwise it is busy.
     */
    if (arch_atomic_read(&m->m_refcnt) > 1) {
        vmm_mutex_unlock(&m_vfs_control.mount_list_lock);
        return VMM_ERR_BUSY;
    }

    /* remove mount point and break */
    list_del(&m->m_link);

    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    /* call filesytem msync & filesystem unmount */
    vmm_mutex_lock(&m->m_lock);
    err = m->m_fs->msync(m);
    m->m_fs->unmount(m);
    vmm_mutex_unlock(&m->m_lock);

    /* releae mount point root */
    vfs_vnode_release(m->m_root);

    /* release covering filesystem vnode */
    if (m->m_covered) {
        vfs_vnode_release(m->m_covered);
    }

    /* flush underlying block_device */
    if (m->m_device) {
        vmm_block_device_flush_cache(m->m_device);
    }

    vmm_free(m);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_unmount);

/**
 * @brief 按序号获取挂载点
 *
 * @details 在 mount_list_lock 保护下遍历挂载点链表，index 递减到 0 时返回
 *          当前节点。遍历期间不增加 m_refcnt，返回的指针仅在调用者与卸载
 *          操作不并发时有效。
 *
 * @param[in] index 挂载点序号，从 0 开始
 *
 * @return 找到返回挂载点指针；index 为负或超出范围返回 NULL
 */
struct mount *vfs_mount_get(int index)
{
    bool          found;
    struct mount *m;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (index < 0) {
        return NULL;
    }

    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    m     = NULL;
    found = FALSE;

    list_for_each_entry(m, &m_vfs_control.mnt_list, m_link)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    if (!found) {
        return NULL;
    }

    return m;
}

VMM_ERR_XPORT_SYMBOL(vfs_mount_get);

/**
 * @brief 统计当前挂载点数量
 *
 * @details 在 mount_list_lock 保护下遍历 mnt_list 计数。
 *
 * @return 挂载点个数
 */
uint32_t vfs_mount_count(void)
{
    uint32_t      retval = 0;
    struct mount *m;

    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_mutex_lock(&m_vfs_control.mount_list_lock);

    list_for_each_entry(m, &m_vfs_control.mnt_list, m_link)
    {
        retval++;
    }

    vmm_mutex_unlock(&m_vfs_control.mount_list_lock);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(vfs_mount_count);

/**
 * @brief 拆分路径为父目录 vnode 与最后一级名字
 *
 * @details 把 path 复制到局部缓冲区，用最后一个 '/' 切分：若 '/' 位于
 *          首字符则父目录为 "/"，否则截断缓冲区得到父目录路径。取得父目录
 *          vnode 后确认其类型为 VDIR。*name 指向调用者 path 中最后一个 '/'
 *          之后的名字，不复制字符串。
 *
 * @param[in] path 文件或目录路径
 * @param[out] vp 成功时返回父目录 vnode，携带 1 个引用
 * @param[out] name 返回指向 path 中最后一级名字的指针
 *
 * @return 成功返回 0；路径过长返回 VMM_ERR_OVERFLOW；路径不含 '/' 或父路径
 *         为空、父 vnode 不是目录返回 VMM_ERR_INVALID；其余为
 *         vfs_vnode_acquire() 的错误码
 */
static int vfs_lookup_dir(const char *path, struct vnode **vp, char **name)
{
    int           err;
    char          buf[VFS_MAX_PATH];
    char         *file, *dir;
    struct vnode *v;

    /* get the path for directory. */
    if (strlcpy(buf, path, sizeof(buf)) >= sizeof(buf)) {
        return VMM_ERR_OVERFLOW;
    }

    file = strrchr(buf, '/');

    if (!file) {
        return VMM_ERR_INVALID;
    }

    if (!buf[0]) {
        return VMM_ERR_INVALID;
    }

    if (file == buf) {
        dir = "/";
    } else {
        *file = '\0';
        dir   = buf;
    }

    /* get the vnode for directory */
    if ((err = vfs_vnode_acquire(dir, &v))) {
        return err;
    }

    if (v->v_type != VDIR) {
        vfs_vnode_release(v);
        return VMM_ERR_INVALID;
    }

    *vp   = v;

    /* get the file name */
    *name = strrchr(path, '/');

    if (*name == NULL) {
        return VMM_ERR_FAIL;
    }

    *name += 1;

    return 0;
}

/**
 * @brief 打开或创建文件并返回文件描述符
 *
 * @details 带 O_CREAT 时先尝试按路径取得 vnode：不存在则拆分出父目录，
 *          检查写权限后在父目录 v_lock 保护下调用文件系统 create() 回调，
 *          再重新 acquire；已存在且带 O_EXCL 时返回 VMM_ERR_NOTAVAIL，
 *          否则清除 O_CREAT 位。不带 O_CREAT 时直接 acquire，并在写打开或
 *          截断时检查 W_OK 且拒绝目录。带 O_TRUNC 时要求同时带 O_WRONLY
 *          且不是目录，在 v_lock 保护下调用 truncate(v, 0)。最后分配 fd、
 *          在 f_lock 保护下填写 f_vnode、f_flags 与 f_offset（从 0 开始）。
 *          成功时 vnode 的引用转交给 fd 表项，由 vfs_close() 释放。
 *
 * @param[in] path 文件路径
 * @param[in] flags 打开标志，至少包含 O_RDONLY/O_WRONLY/O_RDWR 之一
 * @param[in] mode 新建文件的权限位
 *
 * @return 成功返回非负 fd；参数非法返回 VMM_ERR_INVALID；O_EXCL 且文件已
 *         存在返回 VMM_ERR_NOTAVAIL；权限不足返回 VMM_ERR_ACCESS；无空闲
 *         fd 返回 VMM_ERR_NOMEM；其余为文件系统回调错误码
 */
int vfs_open(const char *path, uint32_t flags, uint32_t mode)
{
    int           err, fd;
    char         *filename;
    struct vnode *v, *dv;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path || !(flags & O_ACCMODE)) {
        return VMM_ERR_INVALID;
    }

    if (flags & O_CREAT) {
        err = vfs_vnode_acquire(path, &v);

        if (err) {
            /* create new file. */
            if ((err = vfs_lookup_dir(path, &dv, &filename))) {
                return err;
            }

            if ((err = vfs_vnode_access(dv, W_OK))) {
                vfs_vnode_release(dv);
                return err;
            }

            mode &= ~S_IFMT;
            mode |= S_IFREG;
            vmm_mutex_lock(&dv->v_lock);
            err = dv->v_mount->m_fs->create(dv, filename, mode);
            vmm_mutex_unlock(&dv->v_lock);
            vfs_vnode_release(dv);

            if (err) {
                return err;
            }

            if ((err = vfs_vnode_acquire(path, &v))) {
                return err;
            }

            flags &= ~O_TRUNC;
        } else {
            /* file already exits */
            if (flags & O_EXCL) {
                vfs_vnode_release(v);
                return VMM_ERR_NOTAVAIL;
            }

            flags &= ~O_CREAT;
        }
    } else {
        if ((err = vfs_vnode_acquire(path, &v))) {
            return err;
        }

        if ((flags & O_WRONLY) || (flags & O_TRUNC)) {
            if ((err = vfs_vnode_access(v, W_OK))) {
                vfs_vnode_release(v);
                return err;
            }

            if (v->v_type == VDIR) {
                /* open directory with writable. */
                vfs_vnode_release(v);
                return VMM_ERR_INVALID;
            }
        }
    }

    /* process truncate request */
    if (flags & O_TRUNC) {
        if (!(flags & O_WRONLY) || (v->v_type == VDIR)) {
            vfs_vnode_release(v);
            return VMM_ERR_INVALID;
        }

        vmm_mutex_lock(&v->v_lock);
        err = v->v_mount->m_fs->truncate(v, 0);
        vmm_mutex_unlock(&v->v_lock);

        if (err) {
            vfs_vnode_release(v);
            return err;
        }
    }

    /* setup file descriptor */
    fd = vfs_fd_alloc();

    if (fd < 0) {
        vfs_vnode_release(v);
        return VMM_ERR_NOMEM;
    }

    f = vfs_fd_to_file(fd);

    vmm_mutex_lock(&f->f_lock);

    /* setup file descriptor contents */
    f->f_vnode  = v;
    f->f_flags  = flags;
    f->f_offset = 0;

    vmm_mutex_unlock(&f->f_lock);

    return fd;
}

VMM_ERR_XPORT_SYMBOL(vfs_open);

/**
 * @brief 关闭文件描述符
 *
 * @details 在 f_lock 保护下取出 vnode，调用文件系统 sync() 回调，成功后
 *          通过 vfs_vnode_release() 释放打开阶段取得的 vnode 引用，再释放
 *          fd 位图并清空表项。
 *
 * @param[in] fd 文件描述符
 *
 * @return 成功返回 VMM_OK；fd 或 f_vnode 无效返回 VMM_ERR_INVALID；sync()
 *         失败返回其错误码，此时 fd 保持打开
 */
int vfs_close(int fd)
{
    int           err;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&v->v_lock);
    err = v->v_mount->m_fs->sync(v);
    vmm_mutex_unlock(&v->v_lock);

    if (err) {
        vmm_mutex_unlock(&f->f_lock);
        return err;
    }

    vfs_vnode_release(v);

    vmm_mutex_unlock(&f->f_lock);

    vfs_fd_free(fd);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(vfs_close);

/**
 * @brief 从当前偏移读取普通文件
 *
 * @details 只接受 VREG 类型且打开标志包含 O_RDONLY（O_RDWR 亦满足）的 fd。
 *          在 f_lock 与 v_lock 保护下调用文件系统 read() 回调，读取成功后
 *          f_offset 前进实际读取的字节数。
 *
 * @param[in] fd 文件描述符
 * @param[out] buf 接收缓冲区
 * @param[in] len 请求读取的最大字节数
 *
 * @return 实际读取的字节数；fd 无效、类型不符、权限不符或参数为空时返回 0
 */
size_t vfs_read(int fd, void *buf, size_t len)
{
    size_t        ret;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!buf || !len) {
        return 0;
    }

    f = vfs_fd_to_file(fd);

    if (!f) {
        return 0;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    if (v->v_type != VREG) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    if (!(f->f_flags & O_RDONLY)) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    vmm_mutex_lock(&v->v_lock);
    ret = v->v_mount->m_fs->read(v, f->f_offset, buf, len);
    vmm_mutex_unlock(&v->v_lock);

    f->f_offset += ret;

    vmm_mutex_unlock(&f->f_lock);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(vfs_read);

/**
 * @brief 从当前偏移写入普通文件
 *
 * @details 只接受 VREG 类型且打开标志包含 O_WRONLY（O_RDWR 亦满足）的 fd。
 *          在 f_lock 与 v_lock 保护下调用文件系统 write() 回调，成功写入后
 *          f_offset 前进实际写入的字节数。
 *
 * @param[in] fd 文件描述符
 * @param[in] buf 待写入数据
 * @param[in] len 请求写入的最大字节数
 *
 * @return 实际写入的字节数；fd 无效、类型不符、权限不符或参数为空时返回 0
 */
size_t vfs_write(int fd, void *buf, size_t len)
{
    size_t        ret;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!buf || !len) {
        return 0;
    }

    f = vfs_fd_to_file(fd);

    if (!f) {
        return 0;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    if (v->v_type != VREG) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    if (!(f->f_flags & O_WRONLY)) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    vmm_mutex_lock(&v->v_lock);
    ret = v->v_mount->m_fs->write(v, f->f_offset, buf, len);
    vmm_mutex_unlock(&v->v_lock);

    f->f_offset += ret;

    vmm_mutex_unlock(&f->f_lock);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(vfs_write);

/**
 * @brief 调整文件当前读写偏移
 *
 * @details 在 f_lock 与 v_lock 保护下按 whence 计算新偏移：SEEK_SET 把 off
 *          截断到 [0, v_size]；SEEK_CUR 在 f_offset 基础上偏移并截断到
 *          [0, v_size]；SEEK_END 以 v_size 为基准，正偏移被直接截断为
 *          v_size（不扩展文件），负偏移截断到 0。计算结果不超过文件大小时
 *          才写回 f_offset。
 *
 * @param[in] fd 文件描述符
 * @param[in] off 偏移量
 * @param[in] whence SEEK_SET、SEEK_CUR 或 SEEK_END
 *
 * @return 调整后的当前偏移；fd 或 vnode 无效、whence 未知时返回 f_offset
 *         的当前值（fd 无效时为 0）
 */
loff_t vfs_lseek(int fd, loff_t off, int whence)
{
    loff_t        ret;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return 0;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return 0;
    }

    vmm_mutex_lock(&v->v_lock);

    switch (whence) {
        case SEEK_SET:
            if (off < 0) {
                off = 0;
            } else if (off > (loff_t)v->v_size) {
                off = v->v_size;
            }

            break;

        case SEEK_CUR:
            if ((f->f_offset + off) > (loff_t)v->v_size) {
                off = v->v_size;
            } else if ((f->f_offset + off) < 0) {
                off = 0;
            } else {
                off = f->f_offset + off;
            }

            break;

        case SEEK_END:
            if (off > 0) {
                off = v->v_size;
            } else if ((v->v_size + off) < 0) {
                off = 0;
            } else {
                off = v->v_size + off;
            }

            break;

        default:
            vmm_mutex_unlock(&v->v_lock);
            ret = f->f_offset;
            vmm_mutex_unlock(&f->f_lock);
            return ret;
    }

    if (off <= (loff_t)(v->v_size)) {
        f->f_offset = off;
    }

    vmm_mutex_unlock(&v->v_lock);

    ret = f->f_offset;

    vmm_mutex_unlock(&f->f_lock);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(vfs_lseek);

/**
 * @brief 把文件的脏数据同步到块设备
 *
 * @details 要求 fd 有效、vnode 存在且以 O_WRONLY（含 O_RDWR）打开，然后在
 *          v_lock 保护下调用文件系统 sync() 回调；只读打开的 fd 直接返回
 *          VMM_ERR_INVALID。
 *
 * @param[in] fd 文件描述符
 *
 * @return 成功返回 VMM_OK；fd 无效、vnode 为空或只读打开返回
 *         VMM_ERR_INVALID；否则返回 sync() 的错误码
 */
int vfs_fsync(int fd)
{
    int           err;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    if (!(f->f_flags & O_WRONLY)) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&v->v_lock);
    err = v->v_mount->m_fs->sync(v);
    vmm_mutex_unlock(&v->v_lock);

    vmm_mutex_unlock(&f->f_lock);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_fsync);

/**
 * @brief 修改已打开文件的权限位
 *
 * @details 先把 mode 限制在 S_IRWXU、S_IRWXG、S_IRWXO 范围内，再在 v_lock
 *          保护下调用文件系统 chmod() 回调。
 *
 * @param[in] fd 文件描述符
 * @param[in] mode 新的权限位
 *
 * @return 成功返回 0；fd 或 vnode 无效返回 VMM_ERR_INVALID；否则返回
 *         chmod() 的错误码
 */
int vfs_fchmod(int fd, uint32_t mode)
{
    int           err;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    mode &= (S_IRWXU | S_IRWXG | S_IRWXO);

    vmm_mutex_lock(&v->v_lock);
    err = v->v_mount->m_fs->chmod(v, mode);
    vmm_mutex_unlock(&v->v_lock);

    vmm_mutex_unlock(&f->f_lock);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_fchmod);

/**
 * @brief 按文件描述符获取文件属性
 *
 * @details 在 f_lock 保护下取出 vnode，复用 vfs_vnode_stat() 填充 stat。
 *
 * @param[in] fd 文件描述符
 * @param[out] st 输出属性结构
 *
 * @return 成功返回 0；st 为空、fd 或 vnode 无效返回 VMM_ERR_INVALID；
 *         否则为 vfs_vnode_stat() 的错误码
 */
int vfs_fstat(int fd, struct stat *st)
{
    int           err;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!st) {
        return VMM_ERR_INVALID;
    }

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    err = vfs_vnode_stat(v, st);

    vmm_mutex_unlock(&f->f_lock);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_fstat);

/**
 * @brief 打开目录并返回文件描述符
 *
 * @details 以 O_RDONLY 调用 vfs_open()，随后在 f_lock 保护下确认 vnode 类型
 *          为 VDIR；不是目录时关闭 fd 并返回 VMM_ERR_INVALID。
 *
 * @param[in] name 目录路径
 *
 * @return 成功返回非负 fd；name 为空、fd 无效、不是目录或打开失败时返回
 *         对应的 VMM_ERR_* 错误码
 */
int vfs_opendir(const char *name)
{
    int           fd;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!name) {
        return VMM_ERR_INVALID;
    }

    if ((fd = vfs_open(name, O_RDONLY, 0)) < 0) {
        return fd;
    }

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    if (v->v_type != VDIR) {
        vmm_mutex_unlock(&f->f_lock);
        vfs_close(fd);
        return VMM_ERR_INVALID;
    }

    vmm_mutex_unlock(&f->f_lock);

    return fd;
}

VMM_ERR_XPORT_SYMBOL(vfs_opendir);

/**
 * @brief 关闭目录文件描述符
 *
 * @details 在 f_lock 保护下确认 vnode 类型为 VDIR，然后复用 vfs_close()
 *          完成 sync、vnode 释放与 fd 回收。
 *
 * @param[in] fd 目录文件描述符
 *
 * @return 成功返回 VMM_OK；fd 无效、vnode 为空或不是目录返回
 *         VMM_ERR_INVALID；否则为 vfs_close() 的错误码
 */
int vfs_closedir(int fd)
{
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    if (v->v_type != VDIR) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    vmm_mutex_unlock(&f->f_lock);

    return vfs_close(fd);
}

VMM_ERR_XPORT_SYMBOL(vfs_closedir);

/**
 * @brief 读取一个目录项
 *
 * @details 要求 fd 对应 VDIR 类型。在 f_lock 保护下以 f_offset 为目录内
 *          偏移调用文件系统 readdir() 回调；成功后把 f_offset 前进
 *          d_reclen，从而支持逐项遍历。
 *
 * @param[in] fd 目录文件描述符
 * @param[out] dir 输出目录项
 *
 * @return 成功返回 0；参数、fd、vnode 无效或不是目录返回 VMM_ERR_INVALID；
 *         目录结束返回 VMM_ERR_NOENT；其余为 readdir() 的错误码
 */
int vfs_readdir(int fd, struct dirent *dir)
{
    int           err;
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!dir) {
        return VMM_ERR_INVALID;
    }

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    if (v->v_type != VDIR) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&v->v_lock);
    err = v->v_mount->m_fs->readdir(v, f->f_offset, dir);
    vmm_mutex_unlock(&v->v_lock);

    if (!err) {
        f->f_offset += dir->d_reclen;
    }

    vmm_mutex_unlock(&f->f_lock);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_readdir);

/**
 * @brief 把目录读取偏移重置为 0
 *
 * @details 在 f_lock 保护下校验 vnode 为 VDIR，然后把 f_offset 清零，
 *          使下一次 readdir() 从目录开头重新读取。
 *
 * @param[in] fd 目录文件描述符
 *
 * @return 成功返回 VMM_OK；fd 无效、vnode 为空或不是目录返回 VMM_ERR_INVALID
 */
int vfs_rewinddir(int fd)
{
    struct vnode *v;
    struct file  *f;

    BUG_ON(!vmm_scheduler_orphan_context());

    f = vfs_fd_to_file(fd);

    if (!f) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&f->f_lock);

    v = f->f_vnode;

    if (!v) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    if (v->v_type != VDIR) {
        vmm_mutex_unlock(&f->f_lock);
        return VMM_ERR_INVALID;
    }

    f->f_offset = 0;

    vmm_mutex_unlock(&f->f_lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(vfs_rewinddir);

/**
 * @brief 创建目录
 *
 * @details 先 acquire 目标路径，若已存在则返回 VMM_ERR_INVALID；随后拆分出
 *          父目录与名字，检查父目录写权限，把 mode 规范化为 S_IFDIR 类型，
 *          在 dv->v_lock 保护下调用文件系统 mkdir() 回调，成功后继续调用
 *          sync() 把父目录变更落盘。
 *
 * @param[in] path 新目录路径
 * @param[in] mode 目录权限位
 *
 * @return 成功返回 0；路径已存在、参数为空返回 VMM_ERR_INVALID；权限不足
 *         返回 VMM_ERR_ACCESS；其余为 acquire、mkdir 或 sync 的错误码
 */
int vfs_mkdir(const char *path, uint32_t mode)
{
    int           err;
    char         *name;
    struct vnode *v, *dv;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if (!(err = vfs_vnode_acquire(path, &v))) {
        vfs_vnode_release(v);
        return VMM_ERR_INVALID;
    }

    /* notice: vp is invalid here */
    if ((err = vfs_lookup_dir(path, &dv, &name))) {
        /* directory already exists */
        return err;
    }

    if ((err = vfs_vnode_access(dv, W_OK))) {
        vfs_vnode_release(dv);
        return err;
    }

    mode &= ~S_IFMT;
    mode |= S_IFDIR;

    vmm_mutex_lock(&dv->v_lock);

    err = dv->v_mount->m_fs->mkdir(dv, name, mode);

    if (err) {
        goto fail;
    }

    err = dv->v_mount->m_fs->sync(dv);

fail:
    vmm_mutex_unlock(&dv->v_lock);

    vfs_vnode_release(dv);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_mkdir);

/**
 * @brief 检查目录是否为空
 *
 * @details 打开目录后循环 readdir()，忽略 "." 与 ".."，一旦发现其他目录项
 *          立即停止并判定非空；无论结果如何都会关闭目录 fd。
 *
 * @param[in] path 目录路径
 *
 * @return 目录为空返回 VMM_OK；非空或 vfs_opendir() 失败返回对应错误码
 */
static int vfs_check_dir_empty(const char *path)
{
    int           err, fd, count;
    struct dirent dir;

    if ((fd = vfs_opendir(path)) < 0) {
        return fd;
    }

    count = 0;

    do {
        err = vfs_readdir(fd, &dir);

        if (err) {
            break;
        }

        if ((strcmp(dir.d_name, ".") != 0) && (strcmp(dir.d_name, "..") != 0)) {
            count++;
        }

        if (count) {
            break;
        }
    } while (1);

    vfs_closedir(fd);

    if (count) {
        return VMM_ERR_INVALID;
    }

    return VMM_OK;
}

/**
 * @brief 删除空目录
 *
 * @details 先检查目录为空；取得目标 vnode 后拒绝删除挂载点根（VROOT）以及
 *          引用计数大于等于 2（仍有其他使用者）的目录；检查写权限并拆分出
 *          父目录。随后先锁父目录 v_lock 再锁目标 v_lock，调用文件系统
 *          rmdir() 回调，成功后依次 sync 目标与父目录。
 *
 * @param[in] path 待删除目录路径
 *
 * @return 成功返回 0；目录非空、路径非法返回 VMM_ERR_INVALID；目录仍被
 *         引用或为挂载点根返回 VMM_ERR_BUSY；权限不足返回 VMM_ERR_ACCESS；
 *         其余为 acquire、rmdir 或 sync 的错误码
 */
int vfs_rmdir(const char *path)
{
    int           err;
    char         *name;
    struct vnode *v, *dv;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if ((err = vfs_check_dir_empty(path))) {
        return err;
    }

    if ((err = vfs_vnode_acquire(path, &v))) {
        return err;
    }

    if ((v->v_flags == VROOT) || (arch_atomic_read(&v->v_refcnt) >= 2)) {
        vfs_vnode_release(v);
        return VMM_ERR_BUSY;
    }

    if ((err = vfs_vnode_access(v, W_OK))) {
        vfs_vnode_release(v);
        return err;
    }

    if ((err = vfs_lookup_dir(path, &dv, &name))) {
        vfs_vnode_release(v);
        return err;
    }

    vmm_mutex_lock(&dv->v_lock);
    vmm_mutex_lock(&v->v_lock);

    err = dv->v_mount->m_fs->rmdir(dv, v, name);

    if (err) {
        goto fail;
    }

    err = v->v_mount->m_fs->sync(v);

    if (err) {
        goto fail;
    }

    err = dv->v_mount->m_fs->sync(dv);

fail:
    vmm_mutex_unlock(&v->v_lock);
    vmm_mutex_unlock(&dv->v_lock);

    vfs_vnode_release(v);
    vfs_vnode_release(dv);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_rmdir);

/**
 * @brief 重命名文件或目录
 *
 * @details 先拒绝三种非法情形：源与目标相同、源为根目录、目标是源的子路径。
 *          取得源 vnode 后检查写权限与引用计数（大于等于 2 视为忙），拆分
 *          源父目录；若目标已存在返回 VMM_ERR_EXIST；再拆分目标父目录，并
 *          要求两个父目录属于同一挂载点。随后按源 vnode、源父目录、目标父
 *          目录（不同时）的顺序加 v_lock，调用文件系统 rename() 回调，成功
 *          后 sync 源父目录及目标父目录。
 *
 * @param[in] src 源路径
 * @param[in] dest 目标路径
 *
 * @return 成功返回 0；路径相同、源为根、目标在源之内、目标已存在或跨文件
 *         系统分别返回 VMM_ERR_INVALID、VMM_ERR_EXIST、VMM_ERR_IO；源忙返回
 *         VMM_ERR_BUSY；其余为 acquire、rename 或 sync 的错误码
 */
int vfs_rename(const char *src, const char *dest)
{
    int           err, len;
    char         *sname, *dname;
    struct vnode *v1, *v2, *sv, *dv;

    BUG_ON(!vmm_scheduler_orphan_context());

    /* if source and dest are the same, do nothing */
    if (!strncmp(src, dest, VFS_MAX_PATH)) {
        return VMM_ERR_INVALID;
    }

    /* if source is root directory then, do nothing */
    if (!strcmp(src, "/")) {
        return VMM_ERR_INVALID;
    }

    /* if dest is a directory of source then, do nothing */
    len = strlen(src);

    if ((len < strlen(dest)) && !strncmp(src, dest, len) && (dest[len] == '/')) {
        return VMM_ERR_INVALID;
    }

    /* get source v1 */
    if ((err = vfs_vnode_acquire(src, &v1))) {
        return err;
    }

    /* check source permission */
    if ((err = vfs_vnode_access(v1, W_OK))) {
        goto fail1;
    }

    /* check if source is busy ? */
    if (arch_atomic_read(&v1->v_refcnt) >= 2) {
        err = VMM_ERR_BUSY;
        goto fail1;
    }

    /* get sv and sname */
    if ((err = vfs_lookup_dir(src, &sv, &sname))) {
        goto fail1;
    }

    /* check if dest exists */
    err = vfs_vnode_acquire(dest, &v2);

    if (!err) {
        vfs_vnode_release(v2);
        err = VMM_ERR_EXIST;
        goto fail2;
    }

    /* get dv and dname */
    if ((err = vfs_lookup_dir(dest, &dv, &dname))) {
        goto fail2;
    }

    /* the sv and dv must be on same file system */
    if (sv->v_mount != dv->v_mount) {
        err = VMM_ERR_IO;
        goto fail3;
    }

    vmm_mutex_lock(&v1->v_lock);

    vmm_mutex_lock(&sv->v_lock);

    if (dv != sv) {
        vmm_mutex_lock(&dv->v_lock);
    }

    err = sv->v_mount->m_fs->rename(sv, sname, v1, dv, dname);

    if (err) {
        goto fail4;
    }

    err = sv->v_mount->m_fs->sync(sv);

    if (err) {
        goto fail4;
    }

    if (dv != sv) {
        err = dv->v_mount->m_fs->sync(dv);
    }

fail4:

    if (dv != sv) {
        vmm_mutex_unlock(&dv->v_lock);
    }

    vmm_mutex_unlock(&sv->v_lock);

    vmm_mutex_unlock(&v1->v_lock);

fail3:
    vfs_vnode_release(dv);
fail2:
    vfs_vnode_release(sv);
fail1:
    vfs_vnode_release(v1);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_rename);

/**
 * @brief 删除普通文件
 *
 * @details 取得目标 vnode 后拒绝目录、挂载点根（VROOT）与引用计数大于等于
 *          2 的文件，并检查写权限；拆分父目录后，在目标 v_lock 保护下先
 *          truncate(v, 0) 并 sync 释放数据块，再在父目录 v_lock 保护下调用
 *          文件系统 remove() 回调并 sync 父目录。
 *
 * @param[in] path 待删除文件路径
 *
 * @return 成功返回 0；路径非法或目标是目录返回 VMM_ERR_INVALID；文件仍被
 *         引用或为挂载点根返回 VMM_ERR_BUSY；权限不足返回 VMM_ERR_ACCESS；
 *         其余为 acquire、truncate、sync 或 remove 的错误码
 */
int vfs_unlink(const char *path)
{
    int           err;
    char         *name;
    struct vnode *v, *dv;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if ((err = vfs_vnode_acquire(path, &v))) {
        return err;
    }

    if (v->v_type == VDIR) {
        vfs_vnode_release(v);
        return VMM_ERR_INVALID;
    }

    if ((v->v_flags == VROOT) || (arch_atomic_read(&v->v_refcnt) >= 2)) {
        vfs_vnode_release(v);
        return VMM_ERR_BUSY;
    }

    if ((err = vfs_vnode_access(v, W_OK))) {
        vfs_vnode_release(v);
        return err;
    }

    if ((err = vfs_lookup_dir(path, &dv, &name))) {
        vfs_vnode_release(v);
        return err;
    }

    vmm_mutex_lock(&v->v_lock);

    err = v->v_mount->m_fs->truncate(v, 0);

    if (err) {
        goto fail1;
    }

    err = v->v_mount->m_fs->sync(v);

    if (err) {
        goto fail1;
    }

    vmm_mutex_lock(&dv->v_lock);

    err = dv->v_mount->m_fs->remove(dv, v, name);

    if (err) {
        goto fail2;
    }

    err = dv->v_mount->m_fs->sync(dv);

fail2:
    vmm_mutex_unlock(&dv->v_lock);

fail1:
    vmm_mutex_unlock(&v->v_lock);

    vfs_vnode_release(dv);
    vfs_vnode_release(v);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_unlink);

/**
 * @brief 检查路径是否允许指定访问模式
 *
 * @details 取得目标 vnode 后调用 vfs_vnode_access() 判断，随后立即释放
 *          acquire 得到的引用。
 *
 * @param[in] path 路径
 * @param[in] mode 访问模式，R_OK、W_OK、X_OK 的按位或
 *
 * @return 允许访问返回 0；路径为空返回 VMM_ERR_INVALID；权限不足返回
 *         VMM_ERR_ACCESS；其余为 acquire 的错误码
 */
int vfs_access(const char *path, uint32_t mode)
{
    int           err;
    struct vnode *v;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if ((err = vfs_vnode_acquire(path, &v))) {
        return err;
    }

    err = vfs_vnode_access(v, mode);

    vfs_vnode_release(v);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_access);

/**
 * @brief 修改路径对应文件的权限位
 *
 * @details 取得 vnode 后把 mode 限制在 S_IRWXU、S_IRWXG、S_IRWXO 范围内，
 *          在 v_lock 保护下调用文件系统 chmod() 回调，成功后调用 sync()
 *          把元数据落盘，最后释放 vnode 引用。
 *
 * @param[in] path 文件路径
 * @param[in] mode 新的权限位
 *
 * @return 成功返回 0；路径为空返回 VMM_ERR_INVALID；其余为 acquire、chmod
 *         或 sync 的错误码
 */
int vfs_chmod(const char *path, uint32_t mode)
{
    int           err;
    struct vnode *v;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if ((err = vfs_vnode_acquire(path, &v))) {
        return err;
    }

    mode &= (S_IRWXU | S_IRWXG | S_IRWXO);

    vmm_mutex_lock(&v->v_lock);

    err = v->v_mount->m_fs->chmod(v, mode);

    if (err) {
        goto fail;
    }

    err = v->v_mount->m_fs->sync(v);

fail:
    vmm_mutex_unlock(&v->v_lock);

    vfs_vnode_release(v);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_chmod);

/**
 * @brief 按路径获取文件属性
 *
 * @details 取得目标 vnode 后调用 vfs_vnode_stat() 填充 stat，随后释放
 *          acquire 得到的引用。
 *
 * @param[in] path 路径
 * @param[out] st 输出属性结构
 *
 * @return 成功返回 0；path 或 st 为空返回 VMM_ERR_INVALID；其余为 acquire
 *         或 vfs_vnode_stat() 的错误码
 */
int vfs_stat(const char *path, struct stat *st)
{
    int           err;
    struct vnode *v;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!path || !st) {
        return VMM_ERR_INVALID;
    }

    if ((err = vfs_vnode_acquire(path, &v))) {
        return err;
    }

    err = vfs_vnode_stat(v, st);

    vfs_vnode_release(v);

    return err;
}

VMM_ERR_XPORT_SYMBOL(vfs_stat);

/**
 * @brief 向 VFS 注册文件系统
 *
 * @details 在 fs_list_lock 保护下按名称检查重复，未重复时初始化 fs->head
 *          并追加到全局文件系统链表尾部。
 *
 * @param[in] fs 文件系统描述结构，name 必须非空
 *
 * @return 成功返回 VMM_OK；fs 或 name 为空、名称已注册返回 VMM_ERR_FAIL
 */
int vfs_filesystem_register(struct filesystem *fs)
{
    bool               found;
    struct filesystem *fst;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!fs || !fs->name) {
        return VMM_ERR_FAIL;
    }

    fst   = NULL;
    found = FALSE;

    vmm_mutex_lock(&m_vfs_control.fs_list_lock);

    list_for_each_entry(fst, &m_vfs_control.fs_list, head)
    {
        if (strcmp(fst->name, fs->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_mutex_unlock(&m_vfs_control.fs_list_lock);
        return VMM_ERR_FAIL;
    }

    INIT_LIST_HEAD(&fs->head);
    list_add_tail(&fs->head, &m_vfs_control.fs_list);

    vmm_mutex_unlock(&m_vfs_control.fs_list_lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(vfs_filesystem_register);

/**
 * @brief 从 VFS 注销文件系统
 *
 * @details 在 fs_list_lock 保护下查找同名文件系统并从链表摘除。本函数只
 *          处理全局链表，不检查该文件系统是否仍有挂载点。
 *
 * @param[in] fs 文件系统描述结构，name 必须非空
 *
 * @return 成功返回 VMM_OK；参数为空或链表为空返回 VMM_ERR_FAIL；未找到
 *         同名文件系统返回 VMM_ERR_NOTAVAIL
 */
int vfs_filesystem_unregister(struct filesystem *fs)
{
    bool               found;
    struct filesystem *fst;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!fs || !fs->name) {
        return VMM_ERR_FAIL;
    }

    vmm_mutex_lock(&m_vfs_control.fs_list_lock);

    if (list_empty(&m_vfs_control.fs_list)) {
        vmm_mutex_unlock(&m_vfs_control.fs_list_lock);
        return VMM_ERR_FAIL;
    }

    fst   = NULL;
    found = FALSE;
    list_for_each_entry(fst, &m_vfs_control.fs_list, head)
    {
        if (strcmp(fst->name, fs->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_mutex_unlock(&m_vfs_control.fs_list_lock);
        return VMM_ERR_NOTAVAIL;
    }

    list_del(&fs->head);

    vmm_mutex_unlock(&m_vfs_control.fs_list_lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(vfs_filesystem_unregister);

/**
 * @brief 按名称查找已注册的文件系统
 *
 * @details 在 fs_list_lock 保护下遍历 fs_list 比较 name。
 *
 * @param[in] name 文件系统名称
 *
 * @return 找到返回文件系统指针；name 为空或未找到返回 NULL
 */
struct filesystem *vfs_filesystem_find(const char *name)
{
    bool               found;
    struct filesystem *fst;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (!name) {
        return NULL;
    }

    vmm_mutex_lock(&m_vfs_control.fs_list_lock);

    fst   = NULL;
    found = FALSE;

    list_for_each_entry(fst, &m_vfs_control.fs_list, head)
    {
        if (strcmp(name, fst->name) == 0) {
            found = TRUE;
            break;
        }
    }

    vmm_mutex_unlock(&m_vfs_control.fs_list_lock);

    if (!found) {
        return NULL;
    }

    return fst;
}

VMM_ERR_XPORT_SYMBOL(vfs_filesystem_find);

/**
 * @brief 按序号获取已注册的文件系统
 *
 * @details 在 fs_list_lock 保护下遍历 fs_list，index 递减到 0 时返回当前
 *          节点。
 *
 * @param[in] index 文件系统序号，从 0 开始
 *
 * @return 找到返回文件系统指针；index 为负或超出范围返回 NULL
 */
struct filesystem *vfs_filesystem_get(int index)
{
    bool               found;
    struct filesystem *fst;

    BUG_ON(!vmm_scheduler_orphan_context());

    if (index < 0) {
        return NULL;
    }

    vmm_mutex_lock(&m_vfs_control.fs_list_lock);

    fst   = NULL;
    found = FALSE;

    list_for_each_entry(fst, &m_vfs_control.fs_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_mutex_unlock(&m_vfs_control.fs_list_lock);

    if (!found) {
        return NULL;
    }

    return fst;
}

VMM_ERR_XPORT_SYMBOL(vfs_filesystem_get);

/**
 * @brief 统计已注册文件系统数量
 *
 * @details 在 fs_list_lock 保护下遍历 fs_list 计数。
 *
 * @return 文件系统个数
 */
uint32_t vfs_filesystem_count(void)
{
    uint32_t           retval = 0;
    struct filesystem *fst;

    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_mutex_lock(&m_vfs_control.fs_list_lock);

    list_for_each_entry(fst, &m_vfs_control.fs_list, head)
    {
        retval++;
    }

    vmm_mutex_unlock(&m_vfs_control.fs_list_lock);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(vfs_filesystem_count);

/**
 * @brief 初始化 VFS 模块
 *
 * @details 清零全局控制结构，初始化文件系统链表锁、挂载点链表锁、全部
 *          vnode 哈希桶锁与链表、fd 位图锁；分配并清零 fd 位图，初始化
 *          VFS_MAX_FD 个 file 的 f_lock；最后注册块设备事件通知客户端，
 *          用于处理块设备突然拔出时的强制卸载。
 *
 * @return 成功返回 VMM_OK；fd 位图分配失败返回 VMM_ERR_NOMEM
 */
static int __init vfs_init(void)
{
    int i;

    memset(&m_vfs_control, 0, sizeof(vfs_control_t));

    INIT_MUTEX(&m_vfs_control.fs_list_lock);
    INIT_LIST_HEAD(&m_vfs_control.fs_list);

    INIT_MUTEX(&m_vfs_control.mount_list_lock);
    INIT_LIST_HEAD(&m_vfs_control.mnt_list);

    for (i = 0; i < VFS_VNODE_HASH_SIZE; i++) {
        INIT_MUTEX(&m_vfs_control.vnode_list_lock[i]);
        INIT_LIST_HEAD(&m_vfs_control.vnode_list[i]);
    };

    INIT_MUTEX(&m_vfs_control.fd_bmap_lock);

    m_vfs_control.fd_bmap = vmm_zalloc(bitmap_estimate_size(VFS_MAX_FD));

    if (!m_vfs_control.fd_bmap) {
        return VMM_ERR_NOMEM;
    }

    bitmap_zero(m_vfs_control.fd_bmap, VFS_MAX_FD);
    memset(&m_vfs_control.fd, 0, sizeof(m_vfs_control.fd));

    for (i = 0; i < VFS_MAX_FD; i++) {
        INIT_MUTEX(&m_vfs_control.fd[i].f_lock);
    }

    m_vfs_control.bdev_client.notifier_call = &vfs_block_device_notification;
    m_vfs_control.bdev_client.priority      = 0;
    vmm_block_device_register_client(&m_vfs_control.bdev_client);

    return VMM_OK;
}

/**
 * @brief 退出 VFS 模块
 *
 * @details 注销块设备事件通知客户端并释放 fd 位图。不负责释放仍存在的
 *          挂载点与 vnode。
 */
static void __exit vfs_exit(void)
{
    vmm_block_device_unregister_client(&m_vfs_control.bdev_client);
    vmm_free(m_vfs_control.fd_bmap);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
