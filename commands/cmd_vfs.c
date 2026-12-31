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
 * @file cmd_vfs.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief vfs 命令的实现
 * @details 向命令管理器注册 `vfs` 命令，让客户机与 hypervisor 能通过虚拟
 *          文件系统（VFS）访问磁盘镜像：列出文件系统与挂载点、挂载/卸载、
 *          目录列举与文件查看（`ls`、`cat`）、脚本执行（`run`）、文件与目录
 *          增删改名、加载模块（`module_load`）、加载设备树（FDT）到设备树
 *          （device tree）中的 `guests` 下、把文件按字节流加载到宿主机或
 *          客户机（guest）物理内存（`host_load`、`guest_load` 及其列表形式）。
 *          子命令解析入口为 `cmd_vfs_exec`，帮助输出由 `cmd_vfs_usage` 完成。
 */

#include <libs/libfdt.h>
#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_command_manager.h>
#include <vmm_delay.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_wall_clock.h>

#if CONFIG_CRYPTO_HASH_MD5
#include <libs/md5.h>
#endif

#if CONFIG_CRYPTO_HASH_SHA256
#include <libs/sha256.h>
#endif

#define MODULE_DESC       "Command vfs"
#define MODULE_AUTHOR     "Anup Patel"
#define MODULE_LICENSE    "GPL"
#define MODULE_IPRIORITY  (VFS_IPRIORITY + 1)
#define MODULE_INIT       cmd_vfs_init
#define MODULE_EXIT       cmd_vfs_exit

/** @name vfs 命令的加载尺寸上限
 * @{
 */
#define VFS_MAX_MODULE_SZ (256 * 1024)        /**< 单个模块文件的最大字节数 */
#define VFS_MAX_FDT_SZ    (32 * 1024)         /**< 单个 FDT 文件的最大字节数 */
#define VFS_LOAD_BUF_SZ   (4 * 1024)          /**< 分块读取文件/列表文件时使用的缓冲区字节数 */
/** @} */

/**
 * @brief 打印 vfs 命令的使用帮助
 * @param[in] cdev 输出目标虚拟字符设备（命令栈绑定的终端（terminal）设备）
 * @details 逐行列出 `vfs` 的全部子命令用法：help、fslist、mplist、mount、
 *          umount、ls、cat、run、mv、rm、mkdir、rmdir、module_load、fdt_load、
 *          guest_fdt_load、host_load、host_load_list、guest_load、
 *          guest_load_list，并在末尾说明别名属性的 `<attr_type>` 取值。
 *          其中 `md5` 与 `sha256` 两行分别只在 `CONFIG_CRYPTO_HASH_MD5`、
 *          `CONFIG_CRYPTO_HASH_SHA256` 打开时输出。
 * @note 作为 `vmm_command_t.usage` 回调注册，参数个数由命令栈决定，本函数
 *       不读取命令行参数。
 */
static void cmd_vfs_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   vfs help\n");
    vmm_cdev_printf(cdev, "   vfs fslist\n");
    vmm_cdev_printf(cdev, "   vfs mplist\n");
    vmm_cdev_printf(
        cdev, "   vfs mount <bdev_name> <path_to_mount> "
              "[wait_sec]\n");
    vmm_cdev_printf(cdev, "   vfs umount <path_to_unmount>\n");
    vmm_cdev_printf(cdev, "   vfs ls <path_to_dir>\n");
    vmm_cdev_printf(cdev, "   vfs cat <path_to_file>\n");
#if CONFIG_CRYPTO_HASH_MD5
    vmm_cdev_printf(cdev, "   vfs md5 <path_to_file>\n");
#endif
#if CONFIG_CRYPTO_HASH_SHA256
    vmm_cdev_printf(cdev, "   vfs sha256 <path_to_file>\n");
#endif
    vmm_cdev_printf(cdev, "   vfs run <path_to_file>\n");
    vmm_cdev_printf(cdev, "   vfs mv <old_path> <new_path>\n");
    vmm_cdev_printf(cdev, "   vfs rm <path_to_file>\n");
    vmm_cdev_printf(cdev, "   vfs mkdir <path_to_dir>\n");
    vmm_cdev_printf(cdev, "   vfs rmdir <path_to_dir>\n");
    vmm_cdev_printf(cdev, "   vfs module_load <path_to_module_file>\n");
    vmm_cdev_printf(
        cdev, "   vfs fdt_load <device_tree_path> "
              "<device_tree_root_name> <path_to_fdt_file> "
              "[<alias0>,<attr_name>,<attr_type>,<value>] "
              "[<alias1>,<attr_name>,<attr_type>,<value>] ...\n");
    vmm_cdev_printf(
        cdev, "   vfs guest_fdt_load <guest_name> "
              "<path_to_fdt_file> <vcpu_count> "
              "[<alias0>,<attr_name>,<attr_type>,<value>] "
              "[<alias1>,<attr_name>,<attr_type>,<value>] ...\n");
    vmm_cdev_printf(
        cdev, "   vfs host_load <host_phys_addr> "
              "<path_to_file> [<file_offset>] [<byte_count>]\n");
    vmm_cdev_printf(cdev, "   vfs host_load_list <path_to_list_file>\n");
    vmm_cdev_printf(
        cdev, "   vfs guest_load <guest_name> <guest_phys_addr> "
              "<path_to_file> [<file_offset>] [<byte_count>]\n");
    vmm_cdev_printf(
        cdev, "   vfs guest_load_list <guest_name> "
              "<path_to_list_file>\n");
    vmm_cdev_printf(cdev, "Note:\n");
    vmm_cdev_printf(
        cdev, "   <attr_type> = unknown|string|bytes|"
              "uint32|uint64|"
              "physaddr|physsize|"
              "virtaddr|virtsize\n");
}

/**
 * @brief 以表格打印已注册的文件系统列表（对应 `vfs fslist`）
 * @param[in] cdev 输出目标虚拟字符设备
 * @return 恒返回 `VMM_OK`（仅遍历打印，不检查 VFS 层错误）
 * @details 调用 `vfs_filesystem_count` 取得数量，再用 `vfs_filesystem_get`
 *          按下标逐个取出 `struct filesystem` 并打印其序号与名称。
 * @note 假定 `vfs_filesystem_get()` 在 `[0, count)` 区间内必定返回非空指针，
 *       直接解引用 `fs->name`，未做判空。
 */
static int cmd_vfs_fslist(vmm_char_device_t *cdev)
{
    int                num, count;
    struct filesystem *fs;

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-9s %-69s\n", "Num", "Name");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = vfs_filesystem_count();

    for (num = 0; num < count; num++) {
        fs = vfs_filesystem_get(num);
        vmm_cdev_printf(cdev, " %-9d %-69s\n", num, fs->name);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 以表格打印当前挂载点列表（对应 `vfs mplist`）
 * @param[in] cdev 输出目标虚拟字符设备
 * @return 恒返回 `VMM_OK`
 * @details 用 `vfs_mount_count` 与 `vfs_mount_get` 遍历每个 `struct mount`，
 *          按 `m_flags & MOUNT_MASK` 把挂载模式翻译为 read-only、read-write
 *          或 unknown，再打印块设备名、文件系统名、模式与挂载路径。
 * @note 直接解引用 `m->m_device->name` 与 `m->m_fs->name`，未判空；`switch`
 *       的 default 分支已覆盖其它标志位组合。
 */
static int cmd_vfs_mplist(vmm_char_device_t *cdev)
{
    int           num, count;
    const char   *mode;
    struct mount *m;

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-15s %-11s %-11s %-39s\n", "BlockDev", "Filesystem", "Mode", "Path");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = vfs_mount_count();

    for (num = 0; num < count; num++) {
        m = vfs_mount_get(num);

        switch (m->m_flags & MOUNT_MASK) {
            case MOUNT_RDONLY:
                mode = "read-only";
                break;

            case MOUNT_RW:
                mode = "read-write";
                break;

            default:
                mode = "unknown";
                break;
        };

        vmm_cdev_printf(cdev, " %-15s %-11s %-11s %-39s\n", m->m_device->name, m->m_fs->name, mode, m->m_path);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 把块设备挂载到指定 VFS 路径（对应 `vfs mount <bdev_name> <path_to_mount> [wait_sec]`）
 * @param[in] cdev  输出目标虚拟字符设备
 * @param[in] dev   块设备名称，交给 `vmm_block_device_find` 查找
 * @param[in] path  挂载点路径；除 `/` 以外必须已存在（用 `vfs_opendir` 验证）
 * @param[in] pwait 可选的等待秒数指针；为 NULL 时按 0 秒（不等待）处理
 * @return 成功返回 `VMM_OK`；找不到块设备返回 `VMM_ERR_NODEV`；挂载点目录
 *         打不开时透传 `vfs_opendir` 的错误码；所有文件系统都挂载失败返回
 *         `VMM_ERR_NOSYS`
 * @details 先在最多 `*pwait` 秒内轮询块设备（每次未命中睡 1 秒），用于等待
 *          慢启动的虚拟磁盘；随后逐个尝试已注册的文件系统名调用
 *          `vfs_mount(path, fs, dev, MOUNT_RW)`，以只写方式挂载，第一个成功
 *          即停止，并打印尝试过的文件系统名与最终挂载结果。
 * @note 成功提示里的 `fs->name` 依赖循环至少执行一次且命中；若文件系统
 *       个数为 0 则走 `found == FALSE` 分支，不会解引用未初始化的 `fs`。
 */
static int cmd_vfs_mount(vmm_char_device_t *cdev, const char *dev, const char *path, long *pwait)
{
    int                 rc;
    bool                found;
    int                 fd, num, count;
    vmm_block_device_t *block_device;
    struct filesystem  *fs;
    long                wait = (pwait) ? *pwait : 0;

    do {
        block_device = vmm_block_device_find(dev);

        if (block_device || (wait <= 0)) {
            break;
        }

        vmm_msleep(1000);
        wait -= 1;
    } while (wait > 0);

    if (!block_device) {
        vmm_cdev_printf(cdev, "Block device %s not found\n", dev);
        return VMM_ERR_NODEV;
    }

    if (strcmp(path, "/") != 0) {
        fd = vfs_opendir(path);

        if (fd < 0) {
            vmm_cdev_printf(cdev, "Directory %s not found\n", path);
            return fd;
        } else {
            vfs_closedir(fd);
        }
    }

    found = FALSE;
    count = vfs_filesystem_count();
    vmm_cdev_printf(cdev, "Trying:");

    for (num = 0; num < count; num++) {
        fs = vfs_filesystem_get(num);
        vmm_cdev_printf(cdev, " %s", fs->name);
        rc = vfs_mount(path, fs->name, dev, MOUNT_RW);

        if (!rc) {
            found = TRUE;
            vmm_cdev_printf(cdev, "\n");
            break;
        }
    }

    if (!found) {
        vmm_cdev_printf(cdev, "\nMount failed\n");
        return VMM_ERR_NOSYS;
    }

    vmm_cdev_printf(cdev, "Mounted %s using %s at %s\n", dev, fs->name, path);

    return VMM_OK;
}

/**
 * @brief 卸载指定路径上的挂载点（对应 `vfs umount <path_to_unmount>`）
 * @param[in] cdev 输出目标虚拟字符设备
 * @param[in] path 待卸载的挂载点路径
 * @return 透传 `vfs_unmount` 的返回值：成功为 `VMM_OK`，失败为其错误码
 * @details 卸载失败打印 "Unmount failed"，成功打印 "Unmount successful"，
 *          错误码原样回传给命令栈。
 */
static int cmd_vfs_umount(vmm_char_device_t *cdev, const char *path)
{
    int rc;

    rc = vfs_unmount(path);

    if (rc) {
        vmm_cdev_printf(cdev, "Unmount failed\n");
    } else {
        vmm_cdev_printf(cdev, "Unmount successful\n");
    }

    return rc;
}

/**
 * @brief 列出目录内容（对应 `vfs ls <path_to_dir>`）
 * @param[in] cdev 输出目标虚拟字符设备
 * @param[in] path 目录路径，交给 `vfs_opendir` 打开
 * @return 成功返回 `VMM_OK`；打开目录失败透传 `vfs_opendir` 错误码；
 *         拼接完整路径超出 `VFS_MAX_PATH` 返回 `VMM_ERR_OVERFLOW`；
 *         某项 `vfs_stat` 失败透传其错误码；正常结束时若 `vfs_closedir`
 *         失败则透传其错误码
 * @details 打开目录后把 `path` 复制进本地缓冲区并确保以 `/` 结尾，随后用
 *          `vfs_readdir` 逐项读取 `struct dirent`，对每项拼出完整路径并
 *          `vfs_stat`。每项打印 10 位类型串（首位 d/c/b/l 表示目录、字符
 *          设备、块设备、符号链接，其余 `rw-` 三组分别对应用户/组/其他
 *          权限位）、大小、由 `vmm_wall_clock_mkinfo` 换算出的修改时间
 *          （英文月份缩写 + 日 + 年 + 时分秒）以及名称（目录名后补 `/`），
 *          最后打印条目总数。
 * @note 类型判断使用 `st_mode & S_IFxxx` 的单比特位（本项目自定义的文件
 *       类型位，非 Linux 的 `S_IFMT` 掩码语义）。错误出口 `closedir_fail`
 *       忽略 `vfs_closedir` 的返回值，只回传导致失败的 `rc`。此外
 *       `path[plen - 1]` 在 `plen` 为 0（空路径）时会读到 `path[-1]`，
 *       依赖 `vfs_opendir` 先失败来避免该情况。
 */
static int cmd_vfs_ls(vmm_char_device_t *cdev, const char *path)
{
    char            type[11];
    char            dpath[VFS_MAX_PATH];
    int             fd, rc, plen, total_ent;
    vmm_time_info_t ti;
    struct stat     st;
    struct dirent   d;

    fd = vfs_opendir(path);

    if (fd < 0) {
        vmm_cdev_printf(cdev, "Failed to opendir %s\n", path);
        return fd;
    }

    if ((plen = strlcpy(dpath, path, sizeof(dpath))) >= sizeof(dpath)) {
        rc = VMM_ERR_OVERFLOW;
        goto closedir_fail;
    }

    if (path[plen - 1] != '/') {
        if ((plen = strlcat(dpath, "/", sizeof(dpath))) >= sizeof(dpath)) {
            rc = VMM_ERR_OVERFLOW;
            goto closedir_fail;
        }
    }

    total_ent = 0;

    while (!vfs_readdir(fd, &d)) {
        dpath[plen] = '\0';

        if (strlcat(dpath, d.d_name, sizeof(dpath)) >= sizeof(dpath)) {
            rc = VMM_ERR_OVERFLOW;
            goto closedir_fail;
        }

        rc = vfs_stat(dpath, &st);

        if (rc) {
            vmm_cdev_printf(cdev, "Failed to get %s stat\n", dpath);
            goto closedir_fail;
        }

        strcpy(type, "----------");

        if (st.st_mode & S_IFDIR) {
            type[0] = 'd';
        } else if (st.st_mode & S_IFCHR) {
            type[0] = 'c';
        } else if (st.st_mode & S_IFBLK) {
            type[0] = 'b';
        } else if (st.st_mode & S_IFLNK) {
            type[0] = 'l';
        }

        if (st.st_mode & S_IRUSR) {
            type[1] = 'r';
        }

        if (st.st_mode & S_IWUSR) {
            type[2] = 'w';
        }

        if (st.st_mode & S_IXUSR) {
            type[3] = 'x';
        }

        if (st.st_mode & S_IRGRP) {
            type[4] = 'r';
        }

        if (st.st_mode & S_IWGRP) {
            type[5] = 'w';
        }

        if (st.st_mode & S_IXGRP) {
            type[6] = 'x';
        }

        if (st.st_mode & S_IROTH) {
            type[7] = 'r';
        }

        if (st.st_mode & S_IWOTH) {
            type[8] = 'w';
        }

        if (st.st_mode & S_IXOTH) {
            type[9] = 'x';
        }

        vmm_cdev_printf(cdev, "%10s ", type);
        vmm_cdev_printf(cdev, "%10lld ", st.st_size);
        vmm_wall_clock_mkinfo(st.st_mtime, 0, &ti);

        switch (ti.tm_month) {
            case 0:
                vmm_cdev_printf(cdev, "%s ", "Jan");
                break;

            case 1:
                vmm_cdev_printf(cdev, "%s ", "Feb");
                break;

            case 2:
                vmm_cdev_printf(cdev, "%s ", "Mar");
                break;

            case 3:
                vmm_cdev_printf(cdev, "%s ", "Apr");
                break;

            case 4:
                vmm_cdev_printf(cdev, "%s ", "May");
                break;

            case 5:
                vmm_cdev_printf(cdev, "%s ", "Jun");
                break;

            case 6:
                vmm_cdev_printf(cdev, "%s ", "Jul");
                break;

            case 7:
                vmm_cdev_printf(cdev, "%s ", "Aug");
                break;

            case 8:
                vmm_cdev_printf(cdev, "%s ", "Sep");
                break;

            case 9:
                vmm_cdev_printf(cdev, "%s ", "Oct");
                break;

            case 10:
                vmm_cdev_printf(cdev, "%s ", "Nov");
                break;

            case 11:
                vmm_cdev_printf(cdev, "%s ", "Dec");
                break;

            default:
                break;
        };

        vmm_cdev_printf(cdev, "%02d %ld %02d:%02d:%02d ", ti.tm_month_of_day, ti.tm_year + 1900, ti.tm_hour, ti.tm_minute, ti.tm_second);

        if (type[0] == 'd') {
            vmm_cdev_printf(cdev, "%s/\n", d.d_name);
        } else {
            vmm_cdev_printf(cdev, "%s\n", d.d_name);
        }

        total_ent++;
    }

    vmm_cdev_printf(cdev, "total %d\n", total_ent);
    rc = vfs_closedir(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to closedir %s\n", path);
        return rc;
    }

    return VMM_OK;

closedir_fail:
    vfs_closedir(fd);
    return rc;
}

/**
 * @brief 取某个普通文件的父目录（供加载列表解析相对路径使用）
 * @param[in]  cdev   输出目标虚拟字符设备（失败时打印原因）
 * @param[in]  path   待查询的文件路径，必须是普通文件
 * @param[out] out    输出缓冲区，返回去掉最后一段名字后的目录路径
 * @param[in]  out_sz `out` 的字节容量
 * @return 成功返回 `VMM_OK`；`vfs_stat` 失败透传其错误码；目标不是普通文件
 *         （缺少 `S_IFREG` 位）返回 `VMM_ERR_INVALID`
 * @details 先 `vfs_stat` 校验目标是普通文件，再把 `path` 拷入 `out`，从尾部
 *          向前找到最后一个 `/` 并就地写成 NUL 终止符，从而截掉文件名部分。
 * @note `out_sz` 小于路径长度时 `strlcpy` 会静默截断；路径中不含 `/` 时
 *       循环把 `out_len` 减到 0，`out` 保持为截断后的整个路径而不报错。
 */
static int cmd_vfs_file_parent_dir(vmm_char_device_t *cdev, const char *path, char *out, size_t out_sz)
{
    size_t      out_len;
    int         rc = VMM_OK;
    struct stat st;

    rc = vfs_stat(path, &st);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to stat %s\n", path);
        return rc;
    }

    if (!(st.st_mode & S_IFREG)) {
        vmm_cdev_printf(cdev, "Cannot read %s\n", path);
        return VMM_ERR_INVALID;
    }

    out_len = strlcpy(out, path, out_sz);

    while (out_len) {
        if (out[out_len - 1] == '/') {
            out[out_len - 1] = '\0';
            break;
        }

        out_len--;
    }

    return VMM_OK;
}

/**
 * @brief 以只读方式打开 VFS 文件并确认它是普通文件，同时回报其长度
 *
 * @details 先跳过 path 前导空格。若 path 形如 `./xxx` 且给出了 `curdir`，
 *          则临时分配 VFS_MAX_PATH*2 的缓冲，把 `curdir` 与去掉 `.` 后的 path
 *          拼接成新路径再打开（缓冲在打开后立即释放）；否则直接按原 path 打开。
 *          打开成功后用 `vfs_fstat()` 取状态，并校验 `S_IFREG`。
 *
 * @param[in]     cdev   输出用到的虚拟字符设备
 * @param[in]     curdir 当前目录；为 NULL 时不做 `./` 相对路径展开
 * @param[in]     path   文件路径（允许带前导空格与 `./` 前缀）
 * @param[out]    fdp    成功时写入打开得到的文件描述符
 * @param[out]    len    成功时写入文件字节数（取自 st_size）
 * @return 成功返回 `VMM_OK`；相对路径缓冲分配失败返回 `VMM_ERR_NOMEM`；
 *         打开失败透传 `vfs_open()` 的负错误码；取状态失败透传 `vfs_fstat()`
 *         的错误码；不是普通文件返回 `VMM_ERR_INVALID`
 *
 * @note 三条失败路径中，只有 fd 已建立的后两条会 `vfs_close(fd)`；
 *       `vfs_open()` 自身失败时无句柄可关，行为正确。
 * @note `fdp`/`len` 未判空即解引用，调用方必须传入有效指针。
 */
static int cmd_vfs_file_open_read(vmm_char_device_t *cdev, const char *curdir, const char *path, int *fdp, uint32_t *len)
{
    int         rc = VMM_OK;
    int         fd = -1;
    struct stat st;
    char       *npath = NULL;

    while (*path == ' ') {
        path++;
    }

    if (*path == '.' && *(path + 1) == '/' && curdir) {
        npath = vmm_zalloc(VFS_MAX_PATH * 2);

        if (!npath) {
            vmm_cdev_printf(cdev, "Failed to alloc new path buffer\n");
            return VMM_ERR_NOMEM;
        }

        path++;
        strlcpy(npath, curdir, VFS_MAX_PATH * 2);
        strlcat(npath, path, VFS_MAX_PATH * 2);
        fd = vfs_open(npath, O_RDONLY, 0);
        vmm_free(npath);
    } else {
        fd = vfs_open(path, O_RDONLY, 0);
    }

    if (fd < 0) {
        vmm_cdev_printf(cdev, "Failed to open %s\n", path);
        return fd;
    }

    rc = vfs_fstat(fd, &st);

    if (rc) {
        vfs_close(fd);
        vmm_cdev_printf(cdev, "Failed to stat %s\n", path);
        return rc;
    }

    if (!(st.st_mode & S_IFREG)) {
        vfs_close(fd);
        vmm_cdev_printf(cdev, "Cannot read %s\n", path);
        return VMM_ERR_INVALID;
    }

    *len = st.st_size;
    *fdp = fd;

    return VMM_OK;
}

/**
 * @brief 从已打开的文件读入一块数据到定长缓冲区
 *
 * @details 先把整块 VFS_LOAD_BUF_SZ 缓冲清零，再把请求长度截断到不超过
 *          VFS_LOAD_BUF_SZ，最后调用 `vfs_read()`。
 *
 * @param[in]  fd   已打开的文件描述符
 * @param[out] buf  接收缓冲区，调用方必须保证其容量为 VFS_LOAD_BUF_SZ
 * @param[in]  len  期望读取的字节数（超过 VFS_LOAD_BUF_SZ 会被截断）
 * @return 透传 `vfs_read()` 的实际读取字节数；出错时为 VFS 的负错误码
 *
 * @note 缓冲区大小写死为 VFS_LOAD_BUF_SZ，与 `len` 无关：调用方若传入更小的
 *       缓冲仍会被 memset 到 VFS_LOAD_BUF_SZ 字节。
 */
static size_t cmd_vfs_file_buf_read(int fd, char buf[], uint32_t len)
{
    memset(buf, 0, VFS_LOAD_BUF_SZ);

    len = (len < VFS_LOAD_BUF_SZ) ? len : VFS_LOAD_BUF_SZ;
    return vfs_read(fd, buf, len);
}

/**
 * @brief 执行 VFS 中的脚本文件（对应 `vfs run <path>`），逐行当作命令串运行
 *
 * @details 用 `cmd_vfs_file_open_read()` 打开并确认是普通文件后分配 VFS_LOAD_BUF_SZ
 *          的读缓冲，然后按行推进：每次读满一块缓冲，找到首个 `\n`/`\r`/`\0`
 *          作为行尾并把该行截断；若该行之后还有剩余内容，用
 *          `vfs_lseek(..., SEEK_SET)` 把文件偏移回退到下一行起点；随后把 `#`
 *          之后的内容视为行内注释截掉，再调用
 *          `vmm_command_manager_execute_cmdstr(cdev, buf, NULL)` 执行整行。
 *          每行成功后推进 buf_off/len 并把行号加一，直到读满或出错。
 *
 * @param[in] cdev  执行命令并接收输出的字符设备
 * @param[in] path  脚本文件路径（不做相对路径展开，curdir 传 NULL）
 * @return 打开/读缓冲分配失败返回对应错误码；某行命令执行失败时打印
 *         `line<N>: failed (error <rc>)` 并跳出循环，最终返回 `VMM_OK`；
 *         文件关闭失败时打印提示并透传 `vfs_close()` 的错误码
 *
 * @note 单行长度超过 VFS_LOAD_BUF_SZ 时打印 "failed to find end-of-line" 并停止执行，
 *       但函数仍返回 `VMM_OK`，调用方无法据此判断脚本是否完整执行。
 * @note 循环条件用的是文件总长度 `len`，每次读取固定 VFS_LOAD_BUF_SZ 字节，
 *       因此短于缓冲的最后一行依赖读返回值的收敛。
 */
static int cmd_vfs_run(vmm_char_device_t *cdev, const char *path)
{
    int      fd, rc;
    uint32_t line, len;
    loff_t   buf_off;
    size_t   end, buf_rd, buf_valid;
    char    *buf = NULL;

    rc           = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        return rc;
    }

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        vfs_close(fd);
        return VMM_ERR_NOMEM;
    }

    line    = 0;
    buf_off = 0;

    while (len) {
        buf_rd = cmd_vfs_file_buf_read(fd, buf, VFS_LOAD_BUF_SZ);

        if (buf_rd < 1) {
            break;
        }

        for (end = 0; end < buf_rd; end++) {
            if (buf[end] == '\n' || buf[end] == '\r' || buf[end] == '\0') {
                break;
            }
        }

        if (end == buf_rd) {
            vmm_cdev_printf(
                cdev,
                "line%d: failed to find end-of-line"
                " (%zd bytes)\n",
                line, buf_rd);
            break;
        }

        buf[end]  = '\0';
        buf_valid = end + 1;

        if (buf_valid < buf_rd) {
            vfs_lseek(fd, buf_off + buf_valid, SEEK_SET);
        }

        for (end = 0; end < buf_valid; end++) {
            if (buf[end] == '#') {
                buf[end] = '\0';
                break;
            }
        }

        rc = vmm_command_manager_execute_cmdstr(cdev, buf, NULL);

        if (rc) {
            vmm_cdev_printf(cdev, "line%d: failed (error %d)\n", line, rc);
            break;
        }

        buf_off += buf_valid;
        len -= buf_valid;
        line++;
    }

    vmm_free(buf);
    rc = vfs_close(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}

#if CONFIG_CRYPTO_HASH_MD5
/**
 * @brief 计算并打印 VFS 文件的 MD5 摘要（对应 `vfs md5 <path>`）
 *
 * @details 打开文件后分配 VFS_LOAD_BUF_SZ 缓冲，按块 `cmd_vfs_file_buf_read()`
 *          读入并喂给 `md5_update()`，直到某次读取返回 0 或出错；
 *          `md5_final()` 得到 16 字节摘要后逐字节打印。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  文件路径（curdir 传 NULL，不做相对路径展开）
 * @return 成功返回 `VMM_OK`；打开失败透传其错误码，缓冲分配失败返回
 *         `VMM_ERR_NOMEM`，文件关闭失败透传 `vfs_close()` 的错误码
 *
 * @note 摘要用 `"%x"` 逐字节输出，不足两位的字节不补零，因此打印结果长度
 *       不固定，不能直接与标准 32 位十六进制 MD5 串比对。
 * @note 读块长度传的是剩余 `len`，由 `cmd_vfs_file_buf_read()` 截断到缓冲容量。
 */
static int cmd_vfs_md5(vmm_char_device_t *cdev, const char *path)
{
    int                fd, rc, i;
    uint32_t           len;
    size_t             buf_rd;
    uint8_t           *buf = NULL;
    struct md5_context md5c;
    uint8_t            digest[16];

    rc = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        return rc;
    }

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        vfs_close(fd);
        return VMM_ERR_NOMEM;
    }

    md5_init(&md5c);

    while (len) {
        buf_rd = cmd_vfs_file_buf_read(fd, (char *)buf, len);

        if (buf_rd < 1) {
            break;
        }

        md5_update(&md5c, buf, buf_rd);
    }

    md5_final(digest, &md5c);

    vmm_cdev_printf(cdev, "MD5 Digest: ");

    for (i = 0; i < 16; i++) {
        vmm_cdev_printf(cdev, "%x", digest[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    vmm_free(buf);
    rc = vfs_close(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}
#endif

#if CONFIG_CRYPTO_HASH_SHA256
/**
 * @brief 计算并打印 VFS 文件的 SHA-256 摘要（对应 `vfs sha256 <path>`）
 *
 * @details 流程与 `cmd_vfs_md5()` 相同，只是把摘要算法换成
 *          `sha256_init()` / `sha256_update()` / `sha256_final()`，
 *          摘要长度为 SHA256_DIGEST_LEN。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  文件路径（curdir 传 NULL，不做相对路径展开）
 * @return 成功返回 `VMM_OK`；打开失败透传其错误码，缓冲分配失败返回
 *         `VMM_ERR_NOMEM`，文件关闭失败透传 `vfs_close()` 的错误码
 *
 * @note 同样以 `"%x"` 逐字节打印，不补零，输出长度不固定。
 */
static int cmd_vfs_sha256(vmm_char_device_t *cdev, const char *path)
{
    int                   fd, rc, i;
    uint32_t              len;
    size_t                buf_rd;
    uint8_t              *buf = NULL;
    struct sha256_context sha256c;
    sha256_digest_t       digest;

    rc = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        return rc;
    }

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        vfs_close(fd);
        return VMM_ERR_NOMEM;
    }

    sha256_init(&sha256c);

    while (len) {
        buf_rd = cmd_vfs_file_buf_read(fd, (char *)buf, len);

        if (buf_rd < 1) {
            break;
        }

        sha256_update(&sha256c, buf, buf_rd);
    }

    sha256_final(digest, &sha256c);

    vmm_cdev_printf(cdev, "SHA-256 Digest: ");

    for (i = 0; i < SHA256_DIGEST_LEN; i++) {
        vmm_cdev_printf(cdev, "%x", digest[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    vmm_free(buf);
    rc = vfs_close(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}
#endif

/**
 * @brief 把 VFS 中的文本文件内容输出到终端（对应 `vfs cat <path>`）
 *
 * @details 打开文件后按块读取，逐字节经 `vmm_is_printable()` 判定：可打印字符用
 *          `vmm_cdev_putc()` 输出，遇到首个不可打印字符立即停止整个输出，
 *          并打印该字符的数值与其在整个文件中的偏移。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  文件路径（curdir 传 NULL，不做相对路径展开）
 * @return 成功或遇到不可打印字符后正常停止都返回 `VMM_OK`；打开失败透传其错误码，
 *         缓冲分配失败返回 `VMM_ERR_NOMEM`，文件关闭失败透传 `vfs_close()` 的错误码
 *
 * @note 本命令面向文本文件：二进制文件只会输出前缀片段，且返回值仍为 `VMM_OK`。
 */
static int cmd_vfs_cat(vmm_char_device_t *cdev, const char *path)
{
    int      fd, rc;
    uint32_t i, off, len;
    bool     found_non_printable;
    size_t   buf_rd;
    char    *buf = NULL;

    rc           = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        return rc;
    }

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        vfs_close(fd);
        return VMM_ERR_NOMEM;
    }

    off = 0;

    while (len) {
        buf_rd = cmd_vfs_file_buf_read(fd, buf, len);

        if (buf_rd < 1) {
            break;
        }

        found_non_printable = FALSE;

        for (i = 0; i < buf_rd; i++) {
            if (!vmm_is_printable(buf[i])) {
                found_non_printable = TRUE;
                break;
            }

            vmm_cdev_putc(cdev, buf[i]);
        }

        if (found_non_printable) {
            vmm_cdev_printf(
                cdev,
                "\nFound non-printable char %d "
                "at offset %d\n",
                buf[i], (off + i));
            break;
        }

        off += buf_rd;
        len -= buf_rd;
    }

    vmm_free(buf);
    rc = vfs_close(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 重命名/移动 VFS 中的路径（对应 `vfs mv <old_path> <new_path>`）
 *
 * @details 先用 `vfs_stat()` 确认源路径存在（状态本身未被使用），
 *          再调用 `vfs_rename()` 完成改名。
 *
 * @param[in] cdev      输出用到的虚拟字符设备
 * @param[in] old_path  源路径
 * @param[in] new_path  目标路径
 * @return 成功返回 `VMM_OK`；源路径不存在时打印提示并透传 `vfs_stat()` 的错误码；
 *         改名失败打印 "Failed to rename." 并透传 `vfs_rename()` 的错误码
 */
static int cmd_vfs_mv(vmm_char_device_t *cdev, const char *old_path, const char *new_path)
{
    int         rc;
    struct stat st;

    rc = vfs_stat(old_path, &st);

    if (rc) {
        vmm_cdev_printf(cdev, "Path %s does not exist.\n", old_path);
        return rc;
    }

    rc = vfs_rename(old_path, new_path);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to rename.\n");
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 删除 VFS 中的普通文件（对应 `vfs rm <path>`）
 *
 * @details 先 `vfs_stat()` 确认路径存在，再确认它是普通文件，最后调用
 *          `vfs_unlink()` 删除。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  待删除的文件路径
 * @return 路径不存在时打印提示并透传 `vfs_stat()` 的错误码；类型不符返回
 *         `VMM_ERR_INVALID`；否则透传 `vfs_unlink()` 的返回值
 *
 * @note 类型判断写成 `st.st_mode & S_IFREG`，严格 C 语义应为
 *       `(st.st_mode & S_IFMT) == S_IFREG`；`cmd_vfs_file_open_read()` 中用的是同一写法。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_vfs_rm(vmm_char_device_t *cdev, const char *path)
{
    int         rc;
    struct stat st;

    rc = vfs_stat(path, &st);

    if (rc) {
        vmm_cdev_printf(cdev, "Path %s does not exist.\n", path);
        return rc;
    }

    if (!(st.st_mode & S_IFREG)) {
        vmm_cdev_printf(cdev, "Path %s should be regular file.\n", path);
        return VMM_ERR_INVALID;
    }

    return vfs_unlink(path);
}

/**
 * @brief 在 VFS 中创建目录（对应 `vfs mkdir <path>`）
 *
 * @details 先用 `vfs_stat()` 检查路径是否已存在，存在则拒绝；否则以
 *          S_IRWXU | S_IRWXG | S_IRWXO（所有属主可读读写执行）调用 `vfs_mkdir()`。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  待创建的目录路径
 * @return 路径已存在打印提示并返回 `VMM_ERR_EXIST`；否则透传 `vfs_mkdir()` 的返回值
 */
static int cmd_vfs_mkdir(vmm_char_device_t *cdev, const char *path)
{
    int         rc;
    struct stat st;

    rc = vfs_stat(path, &st);

    if (!rc) {
        vmm_cdev_printf(cdev, "Path %s already exist.\n", path);
        return VMM_ERR_EXIST;
    }

    return vfs_mkdir(path, S_IRWXU | S_IRWXG | S_IRWXO);
}

/**
 * @brief 删除 VFS 中的目录（对应 `vfs rmdir <path>`）
 *
 * @details 先 `vfs_stat()` 确认路径存在，再确认它是目录，最后调用
 *          `vfs_rmdir()`；目录是否非空由 VFS 层判定。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  待删除的目录路径
 * @return 路径不存在时打印提示并透传 `vfs_stat()` 的错误码；类型不符返回
 *         `VMM_ERR_INVALID`；否则透传 `vfs_rmdir()` 的返回值
 *
 * @note 目录类型判断同样是 `st.st_mode & S_IFDIR` 的位与写法，见 `cmd_vfs_rm()` 的说明。
 */
static int cmd_vfs_rmdir(vmm_char_device_t *cdev, const char *path)
{
    int         rc;
    struct stat st;

    rc = vfs_stat(path, &st);

    if (rc) {
        vmm_cdev_printf(cdev, "Path %s does not exist.\n", path);
        return rc;
    }

    if (!(st.st_mode & S_IFDIR)) {
        vmm_cdev_printf(cdev, "Path %s should be directory.\n", path);
        return VMM_ERR_INVALID;
    }

    return vfs_rmdir(path);
}

/**
 * @brief 从 VFS 读取一个模块镜像并交给模块加载器（对应 `vfs module_load <path>`）
 *
 * @details 用 `cmd_vfs_file_open_read()` 打开文件并取长度，要求长度非零且不超过
 *          VFS_MAX_MODULE_SZ；随后分配 VFS_MAX_MODULE_SZ 的缓冲，一次性
 *          `vfs_read()` 读入（实际读出少于 len 视为 IO 错误），最后调用
 *          `vmm_modules_load()` 加载并打印结果。
 *          错误路径统一经 fail_freedata/fail_closefd 释放缓冲并关闭文件描述符。
 *
 * @param[in] cdev  输出用到的虚拟字符设备
 * @param[in] path  模块文件路径
 * @return 成功返回 `VMM_OK` 并打印 "Loaded module succesfully"；
 *         空文件或超长返回 `VMM_ERR_INVALID`；缓冲分配失败返回 `VMM_ERR_NOMEM`；
 *         读入不足返回 `VMM_ERR_IO`；打不开文件透传其错误码；
 *         加载失败透传 `vmm_modules_load()` 的错误码
 *
 * @note 模块镜像在栈上的本地缓冲之外、由 `vmm_zalloc` 分配，加载完成后即被释放，
 *       由模块加载器自行决定是否需要拷贝。
 */
static int cmd_vfs_module_load(vmm_char_device_t *cdev, const char *path)
{
    int      fd, rc = VMM_OK;
    uint32_t len = 0;
    size_t   module_rd;
    void    *module_data;

    rc = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        goto fail;
    }

    if (!len) {
        vmm_cdev_printf(cdev, "File %s has zero bytes.\n", path);
        rc = VMM_ERR_INVALID;
        goto fail_closefd;
    }

    if (len > VFS_MAX_MODULE_SZ) {
        vmm_cdev_printf(cdev, "File %s has size %" PRId32 " bytes (> %d bytes).\n", path, len, VFS_MAX_MODULE_SZ);
        rc = VMM_ERR_INVALID;
        goto fail_closefd;
    }

    module_data = vmm_zalloc(VFS_MAX_MODULE_SZ);

    if (!module_data) {
        rc = VMM_ERR_NOMEM;
        goto fail_closefd;
    }

    module_rd = vfs_read(fd, module_data, VFS_MAX_MODULE_SZ);

    if (module_rd < len) {
        rc = VMM_ERR_IO;
        goto fail_freedata;
    }

    if ((rc = vmm_modules_load((virtual_addr_t)module_data, (virtual_size_t)len))) {
        goto fail_freedata;
    } else {
        vmm_cdev_printf(cdev, "Loaded module succesfully\n");
    }

fail_freedata:
    vmm_free(module_data);
fail_closefd:
    vfs_close(fd);
fail:
    return rc;
}

/**
 * @brief 从 VFS 读取一份 FDT 设备树并挂载到指定父路径下，可选覆盖别名节点的属性
 *
 * @details 流程：
 *          1. `vmm_device_tree_getnode(device_tree_path)` 取父节点，不存在则报
 *             "Devtree path ... does not exist"；
 *          2. 若父节点下已同名存在 `device_tree_root_name` 子节点则拒绝重复加载；
 *          3. `cmd_vfs_file_open_read()` 打开 FDT 文件，要求长度非零且不超过
 *             VFS_MAX_FDT_SZ，分配 VFS_MAX_FDT_SZ 缓冲一次性读入（读出不足判 `VMM_ERR_IO`）；
 *          4. `libfdt_parse_fileinfo()` + `libfdt_parse_device_tree()` 把 FDT 解析成
 *             以 `device_tree_root_name` 命名、挂在 parent 下的设备树子树；
 *          5. 对每个 alias 描述串 `aname,aattr,atype,avalue`（就地以 ',' 切分，
 *             因此会修改 aliasv 中的字符串）在子树的 aliases 节点里查 aname 对应的
 *             路径 apath，再按 atype 组装值并 `vmm_device_tree_setattr()` 写到该节点的
 *             aattr 属性上。支持的 atype 为 unknown / string / bytes / uint32 / uint64 /
 *             physaddr / physsize / virtaddr / virtsize；其中 unknown 只把 val 置空、
 *             长度置 0，因而后面的 `if (val && val_len > 0)` 不成立，等于**跳过**属性写入。
 *          错误路径统一经 fail_freedata/fail_closefd/fail 释放缓冲、关闭 fd 并 dref 父节点。
 *
 * @param[in] cdev                   输出用到的虚拟字符设备
 * @param[in] device_tree_path       挂载点的设备树路径（如 "/guests"）
 * @param[in] device_tree_root_name  新建子树的根节点名
 * @param[in] path                   FDT 文件路径
 * @param[in] aliasc                 别名覆盖描述串的个数
 * @param[in,out] aliasv             别名覆盖描述串数组，元素会被就地写入 '\0' 分词
 * @return 成功返回 `VMM_OK`；父路径不存在或目标已存在或空文件或超长返回
 *         `VMM_ERR_INVALID`；缓冲分配失败返回 `VMM_ERR_NOMEM`；读入不足返回
 *         `VMM_ERR_IO`；解析失败透传 libfdt 的错误码；打不开文件透传其错误码
 *
 * @note alias 循环里的每一项失败都只是打印后 `continue`/`goto next_iter`，
 *       不影响函数返回码，即部分属性覆盖失败仍返回 `VMM_OK`。
 * @note alias 描述串会被就地写入 '\0' 切分，调用方传入的 argv 内存随后不可原样复用。
 */
static int cmd_vfs_fdt_load(
    vmm_char_device_t *cdev, const char *device_tree_path, const char *device_tree_root_name, const char *path, int aliasc, char **aliasv)
{
    int                     a, fd, rc = VMM_OK;
    uint32_t                len = 0;
    char                   *astr;
    const char             *aname, *apath, *aattr, *atype;
    size_t                  fdt_rd;
    void                   *fdt_data, *val    = NULL;
    uint32_t                val_type, val_len = 0;
    vmm_device_tree_node_t *root, *anode, *node;
    vmm_device_tree_node_t *parent;
    struct fdt_fileinfo     fdt;

    parent = vmm_device_tree_getnode(device_tree_path);

    if (!parent) {
        vmm_cdev_printf(cdev, "Devtree path %s does not exist.\n", device_tree_path);
        return VMM_ERR_INVALID;
    }

    root = vmm_device_tree_getchild(parent, device_tree_root_name);

    if (root) {
        vmm_device_tree_dref_node(root);
        vmm_cdev_printf(cdev, "Devtree path %s/%s already exist.\n", device_tree_path, device_tree_root_name);
        rc = VMM_ERR_INVALID;
        goto fail;
    }

    rc = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        goto fail;
    }

    if (!len) {
        vmm_cdev_printf(cdev, "File %s has zero bytes.\n", path);
        rc = VMM_ERR_INVALID;
        goto fail_closefd;
    }

    if (len > VFS_MAX_FDT_SZ) {
        vmm_cdev_printf(cdev, "File %s has size %" PRId32 " bytes (> %d bytes).\n", path, len, VFS_MAX_FDT_SZ);
        rc = VMM_ERR_INVALID;
        goto fail_closefd;
    }

    fdt_data = vmm_zalloc(VFS_MAX_FDT_SZ);

    if (!fdt_data) {
        rc = VMM_ERR_NOMEM;
        goto fail_closefd;
    }

    fdt_rd = vfs_read(fd, fdt_data, VFS_MAX_FDT_SZ);

    if (fdt_rd < len) {
        rc = VMM_ERR_IO;
        goto fail_freedata;
    }

    rc = libfdt_parse_fileinfo((virtual_addr_t)fdt_data, &fdt);

    if (rc) {
        goto fail_freedata;
    }

    root = NULL;
    rc   = libfdt_parse_device_tree(&fdt, &root, device_tree_root_name, parent);

    if (rc) {
        goto fail_freedata;
    }

    anode = vmm_device_tree_getchild(root, VMM_DEVICE_TREE_ALIASES_NODE_NAME);

    for (a = 0; a < aliasc; a++) {
        if (!anode) {
            vmm_cdev_printf(cdev, "Error: %s node not available\n", VMM_DEVICE_TREE_ALIASES_NODE_NAME);
            continue;
        }

        astr  = aliasv[a];

        aname = astr;

        while (*astr != '\0' && *astr != ',') {
            astr++;
        }

        if (*astr == ',') {
            *astr = '\0';
            astr++;
        }

        if (*astr == '\0') {
            continue;
        }

        aattr = astr;

        while (*astr != '\0' && *astr != ',') {
            astr++;
        }

        if (*astr == ',') {
            *astr = '\0';
            astr++;
        }

        if (*astr == '\0') {
            continue;
        }

        atype = astr;

        while (*astr != '\0' && *astr != ',') {
            astr++;
        }

        if (*astr == ',') {
            *astr = '\0';
            astr++;
        }

        if (*astr == '\0') {
            continue;
        }

        if (vmm_device_tree_read_string(anode, aname, &apath)) {
            vmm_cdev_printf(
                cdev,
                "Error: Failed to read %s attribute "
                "of %s node\n",
                aname, VMM_DEVICE_TREE_ALIASES_NODE_NAME);
            continue;
        }

        node = vmm_device_tree_getchild(root, apath);

        if (!node) {
            vmm_cdev_printf(
                cdev,
                "Error: %s node not found under "
                "%s/%s\n",
                apath, device_tree_path, device_tree_root_name);
            continue;
        }

        if (!strcmp(atype, "unknown")) {
            val      = NULL;
            val_len  = 0;
            val_type = VMM_DEVICE_TREE_MAX_ATTRTYPE;
        } else if (!strcmp(atype, "string")) {
            val_len = strlen(astr) + 1;
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            strcpy(val, astr);
            val_type = VMM_DEVICE_TREE_ATTRTYPE_STRING;
        } else if (!strcmp(atype, "bytes")) {
            val_len = 1;
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((uint8_t *)val) = strtoul(astr, NULL, 0);
            val_type          = VMM_DEVICE_TREE_ATTRTYPE_BYTEARRAY;
        } else if (!strcmp(atype, "uint32")) {
            val_len = 4;
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((uint32_t *)val) = strtoul(astr, NULL, 0);
            val_type           = VMM_DEVICE_TREE_ATTRTYPE_UINT32;
        } else if (!strcmp(atype, "uint64")) {
            val_len = 8;
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((uint64_t *)val) = strtoull(astr, NULL, 0);
            val_type           = VMM_DEVICE_TREE_ATTRTYPE_UINT64;
        } else if (!strcmp(atype, "physaddr")) {
            val_len = sizeof(physical_addr_t);
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((physical_addr_t *)val) = strtoull(astr, NULL, 0);
            val_type                  = VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR;
        } else if (!strcmp(atype, "physsize")) {
            val_len = sizeof(physical_size_t);
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((physical_size_t *)val) = strtoull(astr, NULL, 0);
            val_type                  = VMM_DEVICE_TREE_ATTRTYPE_PHYSSIZE;
        } else if (!strcmp(atype, "virtaddr")) {
            val_len = sizeof(virtual_addr_t);
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((virtual_addr_t *)val) = strtoull(astr, NULL, 0);
            val_type                 = VMM_DEVICE_TREE_ATTRTYPE_VIRTADDR;
        } else if (!strcmp(atype, "virtsize")) {
            val_len = sizeof(virtual_size_t);
            val     = vmm_zalloc(val_len);

            if (!val) {
                vmm_cdev_printf(
                    cdev,
                    "Error: vmm_zalloc(%d) "
                    "failed\n",
                    val_len);
                goto next_iter;
            }

            *((virtual_size_t *)val) = strtoull(astr, NULL, 0);
            val_type                 = VMM_DEVICE_TREE_ATTRTYPE_VIRTSIZE;
        } else {
            vmm_cdev_printf(cdev, "Error: Invalid attribute type %s\n", atype);
            goto next_iter;
        }

        if (val && (val_len > 0)) {
            vmm_device_tree_setattr(node, aattr, val, val_type, val_len, FALSE);
            vmm_free(val);
        }

    next_iter:
        vmm_device_tree_dref_node(node);
    }

    vmm_device_tree_dref_node(anode);

fail_freedata:
    vmm_free(fdt_data);
fail_closefd:
    vfs_close(fd);
fail:
    vmm_device_tree_dref_node(parent);
    return rc;
}

/**
 * @brief 从 VFS 加载一份 guest 的 FDT，并按 vcpu 模板展开 vcpu0..vcpuN-1 节点
 *        （对应 `vfs guest_fdt_load <guest_name> <path> <vcpu_count> [alias,...]`）
 *
 * @details 先拒绝 vcpu_count 为 0；随后调用 `cmd_vfs_fdt_load()` 把 FDT 挂到
 *          `/guests` 下、根节点名为 `guest_name`，并应用别名属性覆盖；
 *          成功后取回新建的 guest 节点，找到其 vcpu 模板节点，新建 vcpus 节点，
 *          循环 vcpu_count 次用 `vmm_device_tree_copynode()` 把模板复制成名为
 *          `vcpu<i>` 的子节点；其中只对 i==0 的首个 vcpu 额外删除
 *          poweroff 属性（即由其余 vcpu 承担关机职责）。
 *
 * @param[in] cdev         输出用到的虚拟字符设备
 * @param[in] guest_name   客户机名，同时作为新建设备树子树的根节点名
 * @param[in] path         guest FDT 文件路径
 * @param[in] vcpu_count   要展开的虚拟 CPU 个数，必须非 0
 * @param[in] aliasc       别名属性覆盖描述串个数
 * @param[in,out] aliasv   别名属性覆盖描述串数组（会被就地切分）
 * @return 成功返回 `VMM_OK`；vcpu_count 为 0 返回 `VMM_ERR_INVALID`；
 *         `/guests` 或新建的 guest 节点或 vcpu 模板节点缺失返回 `VMM_ERR_NOTAVAIL`；
 *         FDT 加载失败透传 `cmd_vfs_fdt_load()` 的错误码；复制 vcpu 节点失败
 *         透传 `vmm_device_tree_copynode()` 的错误码
 *
 * @note vcpus 节点创建失败的分支把 `return VMM_ERR_FAIL;` 写在打印与清理之前，
 *       其后的清理语句不可达（节点引用因此不会被释放）。
 * @note 若干失败分支先 `vmm_device_tree_dref_node(guest_node)` 再
 *       `vmm_device_tree_delnode(guest_node)`，即在放掉自己引用的同时又去删除该节点。
 * @note 上述两点均属代码现状，本批仅登记不改。
 */
static int cmd_vfs_guest_fdt_load(vmm_char_device_t *cdev, const char *guest_name, const char *path, uint32_t vcpu_count, int aliasc, char **aliasv)
{
    int                     rc;
    uint32_t                i;
    char                    name[VMM_FIELD_SHORT_NAME_SIZE];
    vmm_device_tree_node_t *guests_node, *guest_node;
    vmm_device_tree_node_t *vcpu_tmpl_node, *vcpus_node, *vcpu_node;

    if (!vcpu_count) {
        vmm_cdev_printf(cdev, "VCPU count should be non-zero\n");
        return VMM_ERR_INVALID;
    }

    guests_node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_GUESTINFO_NODE_NAME);

    if (!guests_node) {
        vmm_cdev_printf(cdev, "%s DT node not found\n", VMM_DEVICE_TREE_GUESTINFO_NODE_NAME);
        return VMM_ERR_NOTAVAIL;
    }

    rc = cmd_vfs_fdt_load(cdev, VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_GUESTINFO_NODE_NAME, guest_name, path, aliasc, aliasv);

    if (VMM_OK != rc) {
        vmm_cdev_printf(cdev, "Failed to load fdt (error %d)\n", rc);
        vmm_device_tree_dref_node(guests_node);
        return rc;
    }

    guest_node = vmm_device_tree_getchild(guests_node, guest_name);
    vmm_device_tree_dref_node(guests_node);

    if (!guest_node) {
        vmm_cdev_printf(cdev, "Failed to get guest DT node\n");
        return VMM_ERR_NOTAVAIL;
    }

    vcpu_tmpl_node = vmm_device_tree_getchild(guest_node, VMM_DEVICE_TREE_VCPU_TEMPLATE_NODE_NAME);

    if (!vcpu_tmpl_node) {
        vmm_cdev_printf(cdev, "Failed to get vcpu template DT node\n");
        vmm_device_tree_dref_node(guest_node);
        vmm_device_tree_delnode(guest_node);
        return VMM_ERR_NOTAVAIL;
    }

    vcpus_node = vmm_device_tree_addnode(guest_node, VMM_DEVICE_TREE_VCPUS_NODE_NAME);

    if (!vcpus_node) {
        return VMM_ERR_FAIL;
        vmm_cdev_printf(cdev, "Failed to add vcpus DT node\n");
        vmm_device_tree_dref_node(vcpu_tmpl_node);
        vmm_device_tree_dref_node(guest_node);
        vmm_device_tree_delnode(guest_node);
    }

    for (i = 0; i < vcpu_count; i++) {
        vmm_snprintf(name, sizeof(name), "vcpu%d", i);
        rc = vmm_device_tree_copynode(vcpus_node, name, vcpu_tmpl_node);

        if (rc) {
            vmm_cdev_printf(cdev, "Failed to add %s DT node\n", name);
            vmm_device_tree_dref_node(vcpu_tmpl_node);
            vmm_device_tree_dref_node(guest_node);
            vmm_device_tree_delnode(guest_node);
            return rc;
        }

        if (i) {
            continue;
        }

        vcpu_node = vmm_device_tree_getchild(vcpus_node, name);

        if (!vcpu_node) {
            vmm_cdev_printf(cdev, "Failed to find %s DT node\n", name);
            vmm_device_tree_dref_node(vcpu_tmpl_node);
            vmm_device_tree_dref_node(guest_node);
            vmm_device_tree_delnode(guest_node);
            return rc;
        }

        /* Remove "poweroff" DT prop (if present) for first VCPU */
        vmm_device_tree_delattr(vcpu_node, VMM_DEVICE_TREE_VCPU_POWEROFF_ATTR_NAME);
        vmm_device_tree_dref_node(vcpu_node);
    }

    vmm_device_tree_dref_node(vcpu_tmpl_node);
    vmm_device_tree_dref_node(guest_node);

    return VMM_OK;
}

/**
 * @brief 把 VFS 文件按块写入主机物理内存或客户机物理地址空间
 *        （对应 `vfs host_load` / `vfs guest_load`）
 *
 * @details 用 `cmd_vfs_file_open_read()` 打开文件（支持 `./` 相对 `curdir` 的路径），
 *          随后按 VFS_LOAD_BUF_SZ 分块：`vfs_read()` 读一块 → `guest` 非空时用
 *          `vmm_guest_memory_write()`，否则用 `vmm_host_memory_write()` 写到
 *          `wr_pa`（两者最后参数为 FALSE，即不做 guest 侧同步）→ 写入字节数与读出
 *          不一致即报错停止。每轮推进源偏移、目标物理地址与已写字节数，
 *          结束打印 `Loaded 0x<pa> with <n> bytes`。
 *
 * @param[in]     cdev    输出用到的虚拟字符设备
 * @param[in]     guest   目标客户机；为 NULL 表示写入主机物理内存
 * @param[in]     pa      目标物理起始地址（客户机物理地址或主机物理地址）
 * @param[in]     curdir  当前目录，用于展开 `./xxx` 形式的相对路径；可为 NULL
 * @param[in]     path    源文件路径
 * @param[in]     off     期望的源文件读取偏移
 * @param[in,out] len     入参为期望加载长度；实际会被 `cmd_vfs_file_open_read()`
 *                        改写为**文件总大小**，随后按 `文件大小 - off` 计算待加载字节数
 * @return 成功返回 `VMM_OK`；打不开文件透传其错误码；`off >= 文件大小` 返回
 *         `VMM_ERR_INVALID`；缓冲分配失败返回 `VMM_ERR_NOMEM`；
 *         文件关闭失败透传 `vfs_close()` 的错误码。
 *         读或写中途失败只打印错误并跳出循环，函数仍返回 `VMM_OK`。
 *
 * @note 代码只做 `len -= off` 的量调整，并未 `vfs_lseek(fd, off, ...)`，
 *       因此 off 指定的文件偏移实际未被跳过，加载内容从文件头开始。
 *       属代码现状，本批仅登记不改。
 * @note 入参 `len` 的语义被覆盖：调用方传入的加载上限不起作用。
 */
static int cmd_vfs_load(
    vmm_char_device_t *cdev, struct vmm_guest *guest, physical_addr_t pa, const char *curdir, const char *path, uint32_t off, uint32_t len)
{
    int             fd, rc;
    loff_t          rd_off;
    physical_addr_t wr_pa;
    size_t          buf_wr, buf_rd, buf_count, wr_count;
    char           *buf = NULL;

    rc                  = cmd_vfs_file_open_read(cdev, curdir, path, &fd, &len);

    if (VMM_OK != rc) {
        return rc;
    }

    if (off >= len) {
        vfs_close(fd);
        vmm_cdev_printf(cdev, "Offset greater than file size\n");
        return VMM_ERR_INVALID;
    }

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        vfs_close(fd);
        return VMM_ERR_NOMEM;
    }

    len      = ((len - off) < len) ? (len - off) : len;

    rd_off   = 0;
    wr_count = 0;
    wr_pa    = pa;

    while (len) {
        buf_rd    = (len < VFS_LOAD_BUF_SZ) ? len : VFS_LOAD_BUF_SZ;
        buf_count = vfs_read(fd, buf, buf_rd);

        if (buf_count < 1) {
            vmm_cdev_printf(
                cdev,
                "Failed to read "
                "%zu bytes @ 0x%llx from %s\n",
                buf_rd, rd_off, path);
            break;
        }

        rd_off += buf_count;

        if (guest) {
            buf_wr = vmm_guest_memory_write(guest, wr_pa, buf, buf_count, FALSE);
        } else {
            buf_wr = vmm_host_memory_write(wr_pa, buf, buf_count, FALSE);
        }

        if (buf_wr != buf_count) {
            vmm_cdev_printf(
                cdev,
                "Failed to write "
                "%zu bytes @ 0x%" PRIPADDR " (%s)\n",
                buf_count, wr_pa, (guest) ? (guest->name) : "host");
            break;
        }

        len -= buf_wr;
        wr_count += buf_wr;
        wr_pa += buf_wr;
    }

    vmm_cdev_printf(cdev, "%s: Loaded 0x%" PRIPADDR " with %zu bytes\n", (guest) ? (guest->name) : "host", pa, wr_count);

    vmm_free(buf);
    rc = vfs_close(fd);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}

/** @brief 加载清单的分隔符集合：换行、回车与空格 */
static const char cmd_vfs_esclist[] = {'\n', '\r', ' '};

/**
 * @brief 判断字符是否为加载清单的分隔符
 * @param[in] c 待判断的字符
 * @return 属于 `cmd_vfs_esclist` 中某个分隔符返回 1，否则返回 0
 */
static int cmd_vfs_in_esclist(char c)
{
    uint32_t escpos = 0;

    for (escpos = 0; escpos < sizeof(cmd_vfs_esclist); ++escpos) {
        if (cmd_vfs_esclist[escpos] == c) {
            return 1;
        }
    }

    return 0;
}

/**
 * @brief 从缓冲区中切出下一个词法单元（加载清单解析用的分词器）
 *
 * @details 先用 `cmd_vfs_in_esclist()` 跳过前导分隔符，再从当前位置扫到下一个分隔符
 *          或缓冲末尾，其间遇到不可打印字符即判定为解析失败；命中分隔符时把该位置
 *          写成 '\0' 完成截断，并推进游标与剩余长度。
 *
 * @param[in,out] bufp  指向当前解析位置的指针；本函数把它推进到下一 token 起点，
 *                      缓冲耗尽时置为 NULL
 * @param[in,out] len   剩余字节数；随推进递减，缓冲耗尽时置 0
 * @return 成功返回本 token 的起始指针；遇到不可打印字符返回 NULL（此时 *len 已减去
 *         已扫描的偏移，*bufp 保持不变）
 *
 * @note token 起点取的是进入函数时的 buf，因此被跳过的**前导分隔符仍包含在返回串里**
 *       （形如 "  0x80000000"）；strtoull 可容忍前导空格，但作为文件路径使用时会失真。
 *       属代码现状，本批仅登记不改。
 */
static char *cmd_vfs_next_token(char **bufp, uint32_t *len)
{
    uint32_t pos   = 0;
    char    *buf   = *bufp;
    char    *token = NULL;

    while ((pos < *len) && cmd_vfs_in_esclist(buf[pos])) {
        ++pos;
    }

    token = buf;

    while ((pos < *len) && !cmd_vfs_in_esclist(buf[pos])) {
        if (!vmm_is_printable(buf[pos])) {
            *len -= pos;
            return NULL;
        }

        ++pos;
    }

    buf[pos++] = '\0';

    if (pos < *len) {
        *bufp = buf + pos;
        *len -= pos;
    } else {
        *len  = 0;
        *bufp = NULL;
    }

    return token;
}

/**
 * @brief 解析并批量加载"清单文件"（`host_load_list`/`guest_load_list` 的实现）
 *
 * @details 清单文件每行形如 "<宿主/客户机物理地址> <文件路径>"，两列由空白字符分隔。
 *          处理流程：先用 `cmd_vfs_file_parent_dir()` 求出清单文件所在目录，作为后续
 *          相对路径的基准目录；再以只读方式打开清单文件并把内容（上限
 *          VFS_LOAD_BUF_SZ 字节）读入临时缓冲；然后反复调用
 *          `cmd_vfs_next_token()` 取出地址与路径，用 `strtoull(token, NULL, 0)`
 *          解析出物理地址，最后调用 `cmd_vfs_load(cdev, guest, pa, curdir, token,
 *          0, 0xFFFFFFFF)` 从偏移 0 加载整个文件。任一条目失败即中止循环，
 *          但仍会释放缓冲并关闭文件。
 *
 * @param[in] cdev  执行命令并接收输出的字符设备
 * @param[in] guest 目标客户机；为 NULL 表示加载到宿主地址空间
 * @param[in] path  清单文件路径
 * @return 全部条目加载且文件关闭成功返回 VMM_OK；否则返回对应错误码
 *
 * @note 文件长度 `VFS_LOAD_BUF_SZ <= len` 时只打印超限提示，并不会提前返回，
 *       随后 `cmd_vfs_file_buf_read()` 仍会把读取长度截断到缓冲大小。
 * @note `len` 是无符号的 `uint32_t`，`len = cmd_vfs_file_buf_read(...)` 之后
 *       的 `if (len < 0)` 恒不成立，因此读取失败的错误分支实际无法进入；
 *       属代码现状，本批仅登记不改。
 * @note 循环内第二个 `cmd_vfs_next_token()` 的返回值未判空就用于打印与加载，
 *       清单末行为不完整的"只有地址"时存在 NULL 解引用风险。
 */
static int cmd_vfs_load_list(vmm_char_device_t *cdev, struct vmm_guest *guest, const char *path)
{
    uint32_t        len;
    int             fd, rc;
    physical_addr_t pa;
    char           *buf      = NULL;
    char           *buf_save = NULL;
    char           *token    = NULL;
    char           *curdir   = NULL;

    if (NULL == (curdir = vmm_zalloc(VFS_MAX_PATH))) {
        vmm_cdev_printf(cdev, "Failed to alloc current dir buffer\n");
        return VMM_ERR_NOMEM;
    }

    rc = cmd_vfs_file_parent_dir(cdev, path, curdir, VFS_MAX_PATH);

    if (VMM_OK != rc) {
        vmm_free(curdir);
        vmm_cdev_printf(cdev, "Failed to find parent dir of %s\n", path);
        return rc;
    }

    rc = cmd_vfs_file_open_read(cdev, NULL, path, &fd, &len);

    if (VMM_OK != rc) {
        vmm_free(curdir);
        vmm_cdev_printf(cdev, "Failed to open %s\n", path);
        return rc;
    }

    if (VFS_LOAD_BUF_SZ <= len) {
        vmm_cdev_printf(cdev, "List file exceeds limit of %d chars\n", VFS_LOAD_BUF_SZ);
    }

    vmm_cdev_printf(cdev, "%s: Parsing %s\n", (guest) ? (guest->name) : "host", path);

    if (NULL == (buf = vmm_malloc(VFS_LOAD_BUF_SZ))) {
        vfs_close(fd);
        vmm_free(curdir);
        vmm_cdev_printf(cdev, "Failed to allocate buffer\n");
        return VMM_ERR_NOMEM;
    }

    buf_save = buf;

    len      = cmd_vfs_file_buf_read(fd, buf, len);

    if (len < 0) {
        vmm_free(buf_save);
        vfs_close(fd);
        vmm_free(curdir);
        vmm_cdev_printf(cdev, "Failed to read %s, error %d\n", path, len);
        return len;
    }

    while (buf) {
        token = cmd_vfs_next_token(&buf, &len);

        if (!token || !buf) {
            vmm_cdev_printf(cdev, "Failed to read address\n");
            break;
        }

        pa    = (physical_addr_t)strtoull(token, NULL, 0);

        token = cmd_vfs_next_token(&buf, &len);
        vmm_cdev_printf(cdev, "%s: Loading 0x%" PRIPADDR " with file %s\n", (guest) ? (guest->name) : "host", pa, token);

        rc = cmd_vfs_load(cdev, guest, pa, curdir, token, 0, 0xFFFFFFFF);

        if (rc) {
            vmm_cdev_printf(cdev, "error %d\n", rc);
            break;
        }
    }

    vmm_free(buf_save);
    rc = vfs_close(fd);
    vmm_free(curdir);

    if (rc) {
        vmm_cdev_printf(cdev, "Failed to close %s\n", path);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief `vfs` 命令的分派入口，按 argv[1] 选择子命令并校验参数个数
 *
 * @details 支持的子命令（括号内为要求的 argc，含命令名本身）：
 *          `help`（≥2）、`fslist`（2）、`mplist`（2）、`mount`（4 或 5，第 5 个
 *          参数为总线等待时间，用 `strtol` 十进制解析）、`umount`/`ls`/`run`/
 *          `cat`/`rm`/`mkdir`/`rmdir`/`module_load`（3）、`md5`/`sha256`（3，
 *          分别受 `CONFIG_CRYPTO_HASH_MD5`/`CONFIG_CRYPTO_HASH_SHA256` 控制）、
 *          `mv`（4）、`fdt_load`（≥5，argv[5] 起为别名列表）、`guest_fdt_load`
 *          （≥5，argv[4] 为加载偏移）、`host_load`（>3，argv[4]/argv[5] 为可选的
 *          偏移与长度）、`host_load_list`（3）、`guest_load`（>4，argv[2] 为客户机
 *          名，先用 `vmm_manager_guest_find()` 查找）、`guest_load_list`（4）。
 *          地址、偏移与长度均以 `strtoull(..., 0)`/`strtoul(..., 0)` 解析，
 *          长度缺省为 0xFFFFFFFF 表示"整个文件"。
 *
 * @param[in] cdev  执行子命令并接收输出的字符设备
 * @param[in] argc  参数个数
 * @param[in] argv  参数数组，argv[0] 为 "vfs"
 * @return 子命令处理函数的返回值；参数不足、子命令未知或参数个数不匹配时
 *         打印用法并返回 VMM_ERR_FAIL
 *
 * @note 子命令名匹配但参数个数不符时（例如 `vfs mount x` 只有 argc==3），
 *       不会进入任何分支，最终落到统一的用法提示与 VMM_ERR_FAIL。
 * @note `argc < 2` 时已提前返回，因此 argv[1] 的解引用是安全的。
 */
static int cmd_vfs_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    uint32_t          off, len;
    physical_addr_t   pa;
    struct vmm_guest *guest;

    if (argc < 2) {
        cmd_vfs_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_vfs_usage(cdev);
        return VMM_OK;
    } else if ((strcmp(argv[1], "fslist") == 0) && (argc == 2)) {
        return cmd_vfs_fslist(cdev);
    } else if ((strcmp(argv[1], "mplist") == 0) && (argc == 2)) {
        return cmd_vfs_mplist(cdev);
    } else if (strcmp(argv[1], "mount") == 0) {
        if (argc == 4) {
            return cmd_vfs_mount(cdev, argv[2], argv[3], NULL);
        } else if (argc == 5) {
            long wait = strtol(argv[4], NULL, 10);
            return cmd_vfs_mount(cdev, argv[2], argv[3], &wait);
        }
    } else if ((strcmp(argv[1], "umount") == 0) && (argc == 3)) {
        return cmd_vfs_umount(cdev, argv[2]);
    } else if ((strcmp(argv[1], "ls") == 0) && (argc == 3)) {
        return cmd_vfs_ls(cdev, argv[2]);
    } else if ((strcmp(argv[1], "run") == 0) && (argc == 3)) {
        return cmd_vfs_run(cdev, argv[2]);
#if CONFIG_CRYPTO_HASH_MD5
    } else if ((strcmp(argv[1], "md5") == 0) && (argc == 3)) {
        return cmd_vfs_md5(cdev, argv[2]);
#endif
#if CONFIG_CRYPTO_HASH_SHA256
    } else if ((strcmp(argv[1], "sha256") == 0) && (argc == 3)) {
        return cmd_vfs_sha256(cdev, argv[2]);
#endif
    } else if ((strcmp(argv[1], "cat") == 0) && (argc == 3)) {
        return cmd_vfs_cat(cdev, argv[2]);
    } else if ((strcmp(argv[1], "mv") == 0) && (argc == 4)) {
        return cmd_vfs_mv(cdev, argv[2], argv[3]);
    } else if ((strcmp(argv[1], "rm") == 0) && (argc == 3)) {
        return cmd_vfs_rm(cdev, argv[2]);
    } else if ((strcmp(argv[1], "mkdir") == 0) && (argc == 3)) {
        return cmd_vfs_mkdir(cdev, argv[2]);
    } else if ((strcmp(argv[1], "rmdir") == 0) && (argc == 3)) {
        return cmd_vfs_rmdir(cdev, argv[2]);
    } else if ((strcmp(argv[1], "module_load") == 0) && (argc == 3)) {
        return cmd_vfs_module_load(cdev, argv[2]);
    } else if ((strcmp(argv[1], "fdt_load") == 0) && (argc >= 5)) {
        return cmd_vfs_fdt_load(cdev, argv[2], argv[3], argv[4], argc - 5, (argc - 5) ? &argv[5] : NULL);
    } else if ((strcmp(argv[1], "guest_fdt_load") == 0) && (argc >= 5)) {
        off = (argc > 4) ? strtoul(argv[4], NULL, 0) : 0;
        return cmd_vfs_guest_fdt_load(cdev, argv[2], argv[3], off, argc - 5, (argc - 5) ? &argv[5] : NULL);
    } else if ((strcmp(argv[1], "host_load") == 0) && (argc > 3)) {
        pa  = (physical_addr_t)strtoull(argv[2], NULL, 0);
        off = (argc > 4) ? strtoul(argv[4], NULL, 0) : 0;
        len = (argc > 5) ? strtoul(argv[5], NULL, 0) : 0xFFFFFFFF;
        return cmd_vfs_load(cdev, NULL, pa, NULL, argv[3], off, len);
    } else if ((strcmp(argv[1], "host_load_list") == 0) && (argc == 3)) {
        return cmd_vfs_load_list(cdev, NULL, argv[2]);
    } else if ((strcmp(argv[1], "guest_load") == 0) && (argc > 4)) {
        guest = vmm_manager_guest_find(argv[2]);

        if (!guest) {
            vmm_cdev_printf(cdev, "Failed to find guest %s\n", argv[2]);
            return VMM_ERR_NOTAVAIL;
        }

        pa  = (physical_addr_t)strtoull(argv[3], NULL, 0);
        off = (argc > 5) ? strtoul(argv[5], NULL, 0) : 0;
        len = (argc > 6) ? strtoul(argv[6], NULL, 0) : 0xFFFFFFFF;
        return cmd_vfs_load(cdev, guest, pa, NULL, argv[4], off, len);
    } else if ((strcmp(argv[1], "guest_load_list") == 0) && (argc == 4)) {
        guest = vmm_manager_guest_find(argv[2]);

        if (!guest) {
            vmm_cdev_printf(cdev, "Failed to find guest %s\n", argv[2]);
            return VMM_ERR_NOTAVAIL;
        }

        return cmd_vfs_load_list(cdev, guest, argv[3]);
    }

    cmd_vfs_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief 注册到命令管理器的 `vfs` 命令描述符
 *
 * @details 名称为 "vfs"，用法回调 `cmd_vfs_usage`，执行回调 `cmd_vfs_exec`。
 */
static vmm_command_t cmd_vfs = {
    .name  = "vfs",
    .desc  = "vfs related commands",
    .usage = cmd_vfs_usage,
    .exec  = cmd_vfs_exec,
};

/**
 * @brief 模块初始化：把 `vfs` 命令注册进命令管理器
 *
 * @return `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_vfs_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_vfs);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_vfs_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_vfs);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
