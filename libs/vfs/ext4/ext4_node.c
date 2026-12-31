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
 * @file ext4_node.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief Ext4 节点操作实现（inode、数据块映射与目录项管理）
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>

#include "ext4_control.h"
#include "ext4_node.h"

/**
 * @brief 获取节点对应文件的字节长度
 *
 * @details ext2/ext4 inode 的 i_size 低 32 位存放在 size 字段；当超级块
 *          revision_level 非 0 时，高 32 位复用 dir_acl 字段保存。两段拼合
 *          后得到 64 位文件长度。
 *
 * @param[in] node 目标节点
 *
 * @return 文件长度，单位为字节
 */
uint64_t ext4fs_node_get_size(struct ext4fs_node *node)
{
    uint64_t ret = __le32(node->inode.size);

    if (__le32(node->ctrl->sblock.revision_level) != 0) {
        ret |= ((uint64_t)__le32(node->inode.dir_acl)) << 32;
    }

    return ret;
}

/**
 * @brief 设置节点对应文件的字节长度
 *
 * @details 把 64 位长度拆成低 32 位写入 inode.size；revision_level 非 0 时
 *          把高 32 位写入 inode.dir_acl。同时按 512 字节扇区为单位更新
 *          inode.blockcnt（size >> EXT2_SECTOR_BITS），并把 inode_dirty
 *          置为 TRUE，等待 ext4fs_node_sync() 落盘。
 *
 * @param[in,out] node 目标节点
 * @param[in] size 新的文件长度，单位为字节
 */
void ext4fs_node_set_size(struct ext4fs_node *node, uint64_t size)
{
    node->inode.size = __le32((uint32_t)(size & 0xFFFFFFFFULL));

    if (__le32(node->ctrl->sblock.revision_level) != 0) {
        node->inode.dir_acl = __le32((uint32_t)(size >> 32));
    }

    node->inode.blockcnt = __le32((uint32_t)(size >> EXT2_SECTOR_BITS));
    node->inode_dirty    = TRUE;
}

/**
 * @brief 通过节点的单块缓存读取指定物理块的一部分
 *
 * @details 每个节点最多缓存一个文件数据块（cached_block，按需分配
 *          block_size 字节）。命中判断为 node->cached_blockno == blkno：
 *          未命中时先写回旧的脏缓存块，再按块号整块读入新块并更新
 *          cached_blockno，最后从缓存块的 blkoff 处拷贝 blklen 字节。
 *          块内偏移到设备偏移的换算为 blkno * block_size + blkoff，由
 *          ext4fs_devread() 内部完成。物理块号为 0 表示稀疏空洞，此时
 *          直接清零 buf 而不访问设备。
 *
 * @param[in,out] node 目标节点
 * @param[in] blkno 物理块号
 * @param[in] blkoff 块内字节偏移
 * @param[in] blklen 读取字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 成功返回 VMM_OK；blklen 超过块大小返回 VMM_ERR_INVALID；缓存分配
 *         失败返回 VMM_ERR_NOMEM；读写设备失败返回其错误码
 */
int ext4fs_node_read_block(struct ext4fs_node *node, uint32_t blkno, uint32_t blkoff, uint32_t blklen, char *buf)
{
    int                    rc;
    struct ext4fs_control *ctrl = node->ctrl;

    if (blklen > ctrl->block_size) {
        return VMM_ERR_INVALID;
    }

    /* If the block number is 0 then
     * this block is not stored on disk
     * but is zero filled instead.
     */
    if (!blkno) {
        memset(buf, 0, blklen);
        return VMM_OK;
    }

    if (!node->cached_block) {
        node->cached_block = vmm_zalloc(ctrl->block_size);

        if (!node->cached_block) {
            return VMM_ERR_NOMEM;
        }
    }

    if (node->cached_blockno != blkno) {
        if (node->cached_dirty) {
            rc = ext4fs_devwrite(ctrl, node->cached_blockno, 0, ctrl->block_size, (char *)node->cached_block);

            if (rc) {
                return rc;
            }

            node->cached_dirty = FALSE;
        }

        rc = ext4fs_devread(ctrl, blkno, 0, ctrl->block_size, (char *)node->cached_block);

        if (rc) {
            return rc;
        }

        node->cached_blockno = blkno;
    }

    memcpy(buf, &node->cached_block[blkoff], blklen);

    return VMM_OK;
}

/**
 * @brief 通过节点的单块缓存写入指定物理块的一部分
 *
 * @details 缓存命中判断与 ext4fs_node_read_block() 相同。blkno 为 0 时直接
 *          返回（不写入空洞）。需要切换缓存块时，先写回旧的脏块；若本次
 *          不是整块覆盖（blkoff 非 0 或 blklen 不等于块大小），还需先把
 *          目标块读入缓存以避免丢失块内其他数据。随后把 buf 拷贝到缓存块
 *          的 blkoff 处，并把 cached_dirty 置为 TRUE，等待 sync 落盘。
 *
 * @param[in,out] node 目标节点
 * @param[in] blkno 物理块号
 * @param[in] blkoff 块内字节偏移
 * @param[in] blklen 写入字节数
 * @param[in] buf 待写入数据
 *
 * @return 成功返回 VMM_OK；blklen 超过块大小返回 VMM_ERR_INVALID；缓存分配
 *         失败返回 VMM_ERR_NOMEM；读写设备失败返回其错误码
 *
 * @note 整块覆盖且物理块号变化时，代码不会更新 node->cached_blockno，
 *       缓存中已是新块数据却仍记录旧块号；后续 sync 会把新数据写到旧块，
 *       新块内容丢失。属代码现状，本批仅登记不改。
 */
int ext4fs_node_write_block(struct ext4fs_node *node, uint32_t blkno, uint32_t blkoff, uint32_t blklen, char *buf)
{
    int                    rc;
    struct ext4fs_control *ctrl = node->ctrl;

    if (blklen > ctrl->block_size) {
        return VMM_ERR_INVALID;
    }

    /* We skip writes to block number 0
     * since its expected to be zero filled.
     */
    if (!blkno) {
        return VMM_OK;
    }

    if (!node->cached_block) {
        node->cached_block = vmm_zalloc(ctrl->block_size);

        if (!node->cached_block) {
            return VMM_ERR_NOMEM;
        }
    }

    if (node->cached_blockno != blkno) {
        if (node->cached_dirty) {
            rc = ext4fs_devwrite(ctrl, node->cached_blockno, 0, ctrl->block_size, (char *)node->cached_block);

            if (rc) {
                return rc;
            }

            node->cached_dirty = FALSE;
        }

        if (blkoff != 0 || blklen != ctrl->block_size) {
            rc = ext4fs_devread(ctrl, blkno, 0, ctrl->block_size, (char *)node->cached_block);

            if (rc) {
                return rc;
            }

            node->cached_blockno = blkno;
        }
    }

    memcpy(&node->cached_block[blkoff], buf, blklen);
    node->cached_dirty = TRUE;

    return VMM_OK;
}

/**
 * @brief 把节点的 inode 与所有缓存块写回设备
 *
 * @details 依次检查：inode_dirty 时调用 ext4fs_control_write_inode() 写回
 *          inode；cached_dirty 时写回数据块缓存；indir_dirty、dindir1_dirty、
 *          dindir2_dirty 时分别写回一级间接块、二级间接的一级与二级索引块。
 *          每成功写回一项就清除对应脏标志，遇到错误立即返回。
 *
 * @param[in,out] node 目标节点
 *
 * @return 全部写回成功返回 VMM_OK，否则返回首个失败的写操作错误码
 */
int ext4fs_node_sync(struct ext4fs_node *node)
{
    int                    rc;
    struct ext4fs_control *ctrl = node->ctrl;

    if (node->inode_dirty) {
        rc = ext4fs_control_write_inode(ctrl, node->inode_no, &node->inode);

        if (rc) {
            return rc;
        }

        node->inode_dirty = FALSE;
    }

    if (node->cached_block && node->cached_dirty) {
        rc = ext4fs_devwrite(ctrl, node->cached_blockno, 0, ctrl->block_size, (char *)node->cached_block);

        if (rc) {
            return rc;
        }

        node->cached_dirty = FALSE;
    }

    if (node->indir_block && node->indir_dirty) {
        rc = ext4fs_devwrite(ctrl, node->indir_blockno, 0, ctrl->block_size, (char *)node->indir_block);

        if (rc) {
            return rc;
        }

        node->indir_dirty = FALSE;
    }

    if (node->dindir1_block && node->dindir1_dirty) {
        rc = ext4fs_devwrite(ctrl, node->dindir1_blockno, 0, ctrl->block_size, (char *)node->dindir1_block);

        if (rc) {
            return rc;
        }

        node->dindir1_dirty = FALSE;
    }

    if (node->dindir2_block && node->dindir2_dirty) {
        rc = ext4fs_devwrite(ctrl, node->dindir2_blockno, 0, ctrl->block_size, (char *)node->dindir2_block);

        if (rc) {
            return rc;
        }

        node->dindir2_dirty = FALSE;
    }

    return VMM_OK;
}

/**
 * @brief 把逻辑块位置映射为物理块号
 *
 * @details 按 blkpos 所处的地址空间分段处理：
 *          - blkpos < dir_blocklast：直接块，取 inode.b.blocks.dir_blocks；
 *          - blkpos < indir_blocklast：一级间接，按需分配并读入
 *            indir_block，下标为 blkpos - dir_blocklast；
 *          - blkpos < dindir_blocklast：二级间接，先在 dindir1_block 中取出
 *            二级索引块号，再在块号变化时写回脏的 dindir2_block 并读入新块，
 *            最后取 dindir2_block 中的表项；
 *          - 其余为三级间接，本实现未支持。
 *          block_size / 4 即每个索引块可容纳的 32 位块号个数。
 *
 * @param[in,out] node 目标节点
 * @param[in] blkpos 逻辑块位置
 * @param[out] blkno 返回物理块号，0 表示空洞
 *
 * @return 成功返回 VMM_OK；索引块分配失败返回 VMM_ERR_NOMEM；读写设备失败
 *         返回其错误码；三级间接返回 VMM_ERR_FAIL
 *
 * @note 当二级索引块号为 0 时，dindir2_block 由 vmm_malloc() 分配后既不
 *       读盘也不清零，随后仍从该缓冲区取表项，*blkno 为未初始化值。
 *       属代码现状，本批仅登记不改。
 */
int ext4fs_node_read_blockno(struct ext4fs_node *node, uint32_t blkpos, uint32_t *blkno)
{
    int                    rc;
    uint32_t               dindir2_blockno;
    struct ext2_inode     *inode = &node->inode;
    struct ext4fs_control *ctrl  = node->ctrl;

    if (blkpos < ctrl->dir_blocklast) {
        /* Direct blocks.  */
        *blkno = __le32(inode->b.blocks.dir_blocks[blkpos]);
    } else if (blkpos < ctrl->indir_blocklast) {
        /* Indirect.  */
        uint32_t indir_blockpos = blkpos - ctrl->dir_blocklast;

        if (!node->indir_block) {
            node->indir_block = vmm_malloc(ctrl->block_size);

            if (!node->indir_block) {
                return VMM_ERR_NOMEM;
            }

            rc = ext4fs_devread(ctrl, node->indir_blockno, 0, ctrl->block_size, (char *)node->indir_block);

            if (rc) {
                return rc;
            }
        }

        *blkno = __le32(node->indir_block[indir_blockpos]);
    } else if (blkpos < ctrl->dindir_blocklast) {
        /* Double indirect.  */
        uint32_t t                = blkpos - ctrl->indir_blocklast;
        uint32_t dindir1_blockpos = udiv32(t, ctrl->block_size / 4);
        uint32_t dindir2_blockpos = t - dindir1_blockpos * (ctrl->block_size / 4);

        if (!node->dindir1_block) {
            node->dindir1_block = vmm_malloc(ctrl->block_size);

            if (!node->dindir1_block) {
                return VMM_ERR_NOMEM;
            }

            rc = ext4fs_devread(ctrl, node->dindir1_blockno, 0, ctrl->block_size, (char *)node->dindir1_block);

            if (rc) {
                return rc;
            }
        }

        dindir2_blockno = __le32(node->dindir1_block[dindir1_blockpos]);

        if (!node->dindir2_block) {
            node->dindir2_block = vmm_malloc(ctrl->block_size);

            if (!node->dindir2_block) {
                return VMM_ERR_NOMEM;
            }

            node->dindir2_blockno = 0;
        }

        if (dindir2_blockno != node->dindir2_blockno) {
            if (node->dindir2_dirty) {
                rc = ext4fs_devwrite(ctrl, node->dindir2_blockno, 0, ctrl->block_size, (char *)node->dindir2_block);

                if (rc) {
                    return rc;
                }

                node->dindir2_dirty = FALSE;
            }

            rc = ext4fs_devread(ctrl, dindir2_blockno, 0, ctrl->block_size, (char *)node->dindir2_block);

            if (rc) {
                return rc;
            }

            node->dindir2_blockno = dindir2_blockno;
        }

        *blkno = __le32(node->dindir2_block[dindir2_blockpos]);
    } else {
        /* Tripple indirect.  */
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 建立逻辑块位置到物理块号的映射
 *
 * @details 分段规则与 ext4fs_node_read_blockno() 相同：
 *          - 直接块直接改写 dir_blocks 并置 inode_dirty；
 *          - 一级间接按需读入 indir_block，改写表项并置 indir_dirty；
 *          - 二级间接按需读入 dindir1_block，若二级索引块号变化则先写回脏
 *            缓冲；二级索引块号为 0 时调用 ext4fs_control_alloc_block()
 *            分配一个块并登记到 dindir1_block，最后改写 dindir2_block 表项。
 *          blkno 为 0 时表示清除映射（用于截断释放块）。
 *
 * @param[in,out] node 目标节点
 * @param[in] blkpos 逻辑块位置
 * @param[in] blkno 物理块号，0 表示取消映射
 *
 * @return 成功返回 VMM_OK；索引块分配失败返回 VMM_ERR_NOMEM；读写设备失败
 *         返回其错误码；三级间接返回 VMM_ERR_FAIL
 *
 * @note 一级间接索引块与二级间接的一级索引块都没有通过
 *       ext4fs_control_alloc_block() 分配：inode 中索引块指针为 0 时仍从
 *       物理块 0 读取，sync 时又会把脏索引块写回块 0，可能破坏引导块/
 *       超级块所在区域。属代码现状，本批仅登记不改。
 */
int ext4fs_node_write_blockno(struct ext4fs_node *node, uint32_t blkpos, uint32_t blkno)
{
    int                    rc;
    uint32_t               dindir2_blockno;
    struct ext2_inode     *inode = &node->inode;
    struct ext4fs_control *ctrl  = node->ctrl;

    if (blkpos < ctrl->dir_blocklast) {
        /* Direct blocks.  */
        inode->b.blocks.dir_blocks[blkpos] = __le32(blkno);
        node->inode_dirty                  = TRUE;
    } else if (blkpos < ctrl->indir_blocklast) {
        /* Indirect.  */
        uint32_t indir_blockpos = blkpos - ctrl->dir_blocklast;

        if (!node->indir_block) {
            node->indir_block = vmm_malloc(ctrl->block_size);

            if (!node->indir_block) {
                return VMM_ERR_NOMEM;
            }

            rc = ext4fs_devread(ctrl, node->indir_blockno, 0, ctrl->block_size, (char *)node->indir_block);

            if (rc) {
                return rc;
            }
        }

        node->indir_block[indir_blockpos] = __le32(blkno);
        node->indir_dirty                 = TRUE;
    } else if (blkpos < ctrl->dindir_blocklast) {
        /* Double indirect.  */
        uint32_t t                = blkpos - ctrl->indir_blocklast;
        uint32_t dindir1_blockpos = udiv32(t, ctrl->block_size / 4);
        uint32_t dindir2_blockpos = t - dindir1_blockpos * (ctrl->block_size / 4);

        if (!node->dindir1_block) {
            node->dindir1_block = vmm_malloc(ctrl->block_size);

            if (!node->dindir1_block) {
                return VMM_ERR_NOMEM;
            }

            rc = ext4fs_devread(ctrl, node->dindir1_blockno, 0, ctrl->block_size, (char *)node->dindir1_block);

            if (rc) {
                return rc;
            }
        }

        dindir2_blockno = __le32(node->dindir1_block[dindir1_blockpos]);

        if (!node->dindir2_block) {
            node->dindir2_block = vmm_malloc(ctrl->block_size);

            if (!node->dindir2_block) {
                return VMM_ERR_NOMEM;
            }

            node->dindir2_blockno = 0;
        }

        if (dindir2_blockno != node->dindir2_blockno) {
            if (node->dindir2_dirty) {
                rc = ext4fs_devwrite(ctrl, node->dindir2_blockno, 0, ctrl->block_size, (char *)node->dindir2_block);

                if (rc) {
                    return rc;
                }

                node->dindir2_dirty = FALSE;
            }

            if (!dindir2_blockno) {
                rc = ext4fs_control_alloc_block(ctrl, node->inode_no, &dindir2_blockno);

                if (rc) {
                    return rc;
                }

                node->dindir1_block[dindir1_blockpos] = __le32(dindir2_blockno);
                node->dindir1_dirty                   = TRUE;
                memset(node->dindir2_block, 0, ctrl->block_size);
            } else {
                rc = ext4fs_devread(ctrl, dindir2_blockno, 0, ctrl->block_size, (char *)node->dindir2_block);

                if (rc) {
                    return rc;
                }
            }

            node->dindir2_blockno = dindir2_blockno;
        }

        node->dindir2_block[dindir2_blockpos] = __le32(blkno);
        node->dindir2_dirty                   = TRUE;
    } else {
        /* Tripple indirect.  */
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 读取节点文件的一段数据
 *
 * @details 先把 len 截断到 filesize - pos。以
 *          first_blockpos = pos / block_size、first_blockoff = pos % block_size
 *          定位首块，以 (pos + len) / block_size 与余数定位末块；随后逐块
 *          调用 ext4fs_node_read_blockno() 取物理块号，再用
 *          ext4fs_node_read_block() 读取：首块从 first_blockoff 开始，中间块
 *          整块读取，末块只读到 last_blocklen。块号 0 的空洞由读块函数清零。
 *
 * @param[in,out] node 目标节点
 * @param[in] pos 文件内 64 位字节偏移
 * @param[in] len 请求读取的字节数
 * @param[out] buf 接收缓冲区
 *
 * @return 实际读取的字节数；中途出错时返回出错前已读取的字节数（错误码被
 *         吞掉，调用者只能通过返回值偏小判断）
 */
uint32_t ext4fs_node_read(struct ext4fs_node *node, uint64_t pos, uint32_t len, char *buf)
{
    int                    rc;
    uint64_t               filesize = ext4fs_node_get_size(node);
    uint32_t               i, rlen, blkno, blkoff, blklen;
    uint32_t               last_blockpos, last_blocklen;
    uint32_t               first_blockpos, first_blockoff, first_blocklen;
    struct ext4fs_control *ctrl = node->ctrl;

    if (filesize <= pos) {
        return 0;
    }

    if (filesize < (len + pos)) {
        len = filesize - pos;
    }

    /* Note: div result < 32-bit */
    first_blockpos = udiv64(pos, ctrl->block_size);
    first_blockoff = pos - (first_blockpos * ctrl->block_size);
    first_blocklen = ctrl->block_size - first_blockoff;

    if (len < first_blocklen) {
        first_blocklen = len;
    }

    /* Note: div result < 32-bit */
    last_blockpos = udiv64((len + pos), ctrl->block_size);
    last_blocklen = (len + pos) - (last_blockpos * ctrl->block_size);

    rlen          = len;
    i             = first_blockpos;

    while (rlen) {
        rc = ext4fs_node_read_blockno(node, i, &blkno);

        if (rc) {
            goto done;
        }

        if (i == first_blockpos) {
            /* First block.  */
            blkoff = first_blockoff;
            blklen = first_blocklen;
        } else if (i == last_blockpos) {
            /* Last block.  */
            blkoff = 0;
            blklen = last_blocklen;
        } else {
            /* Middle block. */
            blkoff = 0;
            blklen = ctrl->block_size;
        }

        /* Read cached block */
        rc = ext4fs_node_read_block(node, blkno, blkoff, blklen, buf);

        if (rc) {
            goto done;
        }

        buf += blklen;
        rlen -= blklen;
        i++;
    }

done:
    return len - rlen;
}

/* TODO: */
#if 0
static char *ext4fs_node_read_symlink(struct ext4fs_node *node)
{
    int rc;
    uint32_t rlen
    char *symlink;

    symlink = vmm_malloc(ext4fs_node_get_size(node) + 1);

    if (!symlink) {
        return NULL;
    }

    /* If the filesize of the symlink is bigger than
       60 the symlink is stored in a separate block,
       otherwise it is stored in the inode.  */
    if (ext4fs_node_get_size(node) <= 60) {
        strncpy(symlink, node->inode.b.symlink,
                ext4fs_node_get_size(node));
    } else {
        rlen = ext4fs_node_read(node, 0,
                                ext4fs_node_get_size(node), symlink);

        if (rlen != ext4fs_node_get_size(node)) {
            vmm_free(symlink);
            return NULL;
        }
    }

    symlink[ext4fs_node_get_size(node)] = '\0';

    return (symlink);
}
#endif

/**
 * @brief 向节点文件写入一段数据
 *
 * @details 以 wpos / block_size 与 wpos % block_size 逐块推进：先由
 *          ext4fs_node_read_blockno() 取得物理块号，块号为 0（空洞或新块）
 *          时调用 ext4fs_control_alloc_block() 分配数据块，并用
 *          ext4fs_node_write_blockno() 建立映射，然后写块缓存。若写块失败且
 *          本块是新分配的，会释放该块并清除映射。写入位置超过原文件末尾时
 *          累计 filesize；结束后更新 inode 大小与 mtime。
 *
 * @param[in,out] node 目标节点
 * @param[in] pos 文件内 64 位字节偏移
 * @param[in] len 请求写入的字节数
 * @param[in] buf 待写入数据
 *
 * @return 实际写入的字节数
 *
 * @note ext4fs_node_write_blockno() 失败的分支直接 `return rc`，把负的错误码
 *       当作无符号字节数返回，调用者会看到巨大的“已写入”值。
 *       属代码现状，本批仅登记不改。
 */
uint32_t ext4fs_node_write(struct ext4fs_node *node, uint64_t pos, uint32_t len, char *buf)
{
    int                    rc;
    bool                   update_nodesize = FALSE, alloc_newblock = FALSE;
    uint32_t               wlen, blkpos, blkno, blkoff, blklen;
    uint64_t               wpos, filesize = ext4fs_node_get_size(node);
    struct ext4fs_control *ctrl = node->ctrl;

    wlen                        = len;
    wpos                        = pos;
    update_nodesize             = FALSE;

    while (wlen) {
        /* Note: div result < 32-bit */
        blkpos = udiv64(wpos, ctrl->block_size);
        blkoff = wpos - (blkpos * ctrl->block_size);
        blklen = ctrl->block_size - blkoff;
        blklen = (wlen < blklen) ? wlen : blklen;

        rc     = ext4fs_node_read_blockno(node, blkpos, &blkno);

        if (rc) {
            goto done;
        }

        if (!blkno) {
            rc = ext4fs_control_alloc_block(ctrl, node->inode_no, &blkno);

            if (rc) {
                goto done;
            }

            rc = ext4fs_node_write_blockno(node, blkpos, blkno);

            if (rc) {
                return rc;
            }

            alloc_newblock = TRUE;
        } else {
            alloc_newblock = FALSE;
        }

        rc = ext4fs_node_write_block(node, blkno, blkoff, blklen, buf);

        if (rc) {
            if (alloc_newblock) {
                ext4fs_control_free_block(ctrl, blkno);
                ext4fs_node_write_blockno(node, blkpos, 0);
            }

            goto done;
        }

        if (wpos >= filesize) {
            update_nodesize = TRUE;
        }

        wpos += blklen;
        buf += blklen;
        wlen -= blklen;

        if (update_nodesize) {
            filesize += blklen;
        }
    }

done:

    if (update_nodesize) {
        /* Update node size */
        ext4fs_node_set_size(node, filesize);
    }

    if (len - wlen) {
        /* Update node modify time */
        node->inode.mtime = __le32(ext4fs_current_timestamp());
        node->inode_dirty = TRUE;
    }

    return len - wlen;
}

/**
 * @brief 把节点文件截断到指定长度
 *
 * @details 只处理缩短场景（filesize <= pos 时直接返回）。计算原文件占用的
 *          块数 blkcnt（向上取整），并按 pos 定位首个待释放块的逻辑位置：
 *          若 pos 位于块中间（first_blockoff 非 0），保留该块，从下一块开始
 *          释放；否则从 first_blockpos 开始。逐块调用
 *          ext4fs_control_free_block() 释放物理块，并用
 *          ext4fs_node_write_blockno(..., 0) 清除映射。长度确实变化时更新
 *          mtime 与 inode 大小。
 *
 * @param[in,out] node 目标节点
 * @param[in] pos 目标长度，单位为字节
 *
 * @return 成功返回 VMM_OK；释放块或清除映射失败返回对应错误码
 *
 * @note 空洞块（物理块号为 0）也会被交给 ext4fs_control_free_block()，
 *       1KiB 块大小时会因块号减 first_data_block 下溢而返回错误，4KiB 块
 *       大小时可能误清块 0 的占用位；此外间接索引块本身没有释放（代码中
 *       已有 FIXME）。属代码现状，本批仅登记不改。
 */
int ext4fs_node_truncate(struct ext4fs_node *node, uint64_t pos)
{
    int                    rc;
    uint32_t               blkpos, blkno, blkcnt;
    uint32_t               first_blockpos, first_blockoff;
    uint64_t               filesize = ext4fs_node_get_size(node);
    struct ext4fs_control *ctrl     = node->ctrl;

    if (filesize <= pos) {
        return VMM_OK;
    }

    /* Note: div result < 32-bit */
    first_blockpos = udiv64(pos, ctrl->block_size);
    first_blockoff = pos - (first_blockpos * ctrl->block_size);

    /* Note: div result < 32-bit */
    blkcnt         = udiv64(filesize, ctrl->block_size);

    if (filesize > ((uint64_t)blkcnt * (uint64_t)ctrl->block_size)) {
        blkcnt++;
    }

    /* If first block to truncate will have some data left
     * then do not free first block
     */
    if (first_blockoff) {
        blkpos = first_blockpos + 1;
    } else {
        blkpos = first_blockpos;
    }

    /* Free node blocks */
    while (blkpos < blkcnt) {
        rc = ext4fs_node_read_blockno(node, blkpos, &blkno);

        if (rc) {
            return rc;
        }

        rc = ext4fs_control_free_block(ctrl, blkno);

        if (rc) {
            return rc;
        }

        rc = ext4fs_node_write_blockno(node, blkpos, 0);

        if (rc) {
            return rc;
        }

        blkpos++;
    }

    /* FIXME: Free indirect & double indirect blocks */

    if (pos != filesize) {
        /* Update node mtime */
        node->inode.mtime = __le32(ext4fs_current_timestamp());
        node->inode_dirty = TRUE;
        /* Update node size */
        ext4fs_node_set_size(node, pos);
    }

    return VMM_OK;
}

/**
 * @brief 从磁盘加载指定 inode 到节点
 *
 * @details 记录所属控制结构与 inode 号，调用 ext4fs_control_read_inode()
 *          读入 inode；随后清除 inode_dirty，把数据块缓存、一级间接块、
 *          二级间接的一级与二级索引块的指针置空、脏标志清零，并从 inode
 *          的块指针字段恢复 indir_blockno、dindir1_blockno（dindir2_blockno
 *          置 0，待按需加载）。
 *
 * @param[in] ctrl ext4 控制结构
 * @param[in] inode_no inode 号
 * @param[out] node 待加载的节点
 *
 * @return 成功返回 VMM_OK，否则返回读 inode 的错误码
 */
int ext4fs_node_load(struct ext4fs_control *ctrl, uint32_t inode_no, struct ext4fs_node *node)
{
    int rc;

    node->ctrl     = ctrl;

    node->inode_no = inode_no;
    rc             = ext4fs_control_read_inode(ctrl, node->inode_no, &node->inode);

    if (rc) {
        return rc;
    }

    node->inode_dirty     = FALSE;

    node->cached_block    = NULL;
    node->cached_blockno  = 0;
    node->cached_dirty    = FALSE;

    node->indir_block     = NULL;
    node->indir_blockno   = __le32(node->inode.b.blocks.indir_block);
    node->indir_dirty     = FALSE;

    node->dindir1_block   = NULL;
    node->dindir1_blockno = __le32(node->inode.b.blocks.double_indir_block);
    node->dindir1_dirty   = FALSE;

    node->dindir2_block   = NULL;
    node->dindir2_blockno = 0;
    node->dindir2_dirty   = FALSE;

    return VMM_OK;
}

/**
 * @brief 初始化节点的内存状态
 *
 * @details 把 inode 号、各级缓存指针与脏标志、索引块号全部清零，
 *          lookup_victim 置 0，并清空 4 项目录项查找表的名字，避免节点
 *          复用旧数据。真正的 inode 内容由 ext4fs_node_load() 填充。
 *
 * @param[out] node 待初始化的节点
 *
 * @return 始终返回 VMM_OK
 */
int ext4fs_node_init(struct ext4fs_node *node)
{
    int idx;

    node->inode_no        = 0;
    node->inode_dirty     = FALSE;

    node->cached_block    = NULL;
    node->cached_blockno  = 0;
    node->cached_dirty    = FALSE;

    node->indir_block     = NULL;
    node->indir_blockno   = 0;
    node->indir_dirty     = FALSE;

    node->dindir1_block   = NULL;
    node->dindir1_blockno = 0;
    node->dindir1_dirty   = FALSE;

    node->dindir2_block   = NULL;
    node->dindir2_blockno = 0;
    node->dindir2_dirty   = FALSE;

    node->lookup_victim   = 0;

    for (idx = 0; idx < EXT4_NODE_LOOKUP_SIZE; idx++) {
        node->lookup_name[idx][0] = '\0';
    }

    return VMM_OK;
}

/**
 * @brief 释放节点占用的缓存内存
 *
 * @details 依次释放 cached_block、indir_block、dindir1_block 与
 *          dindir2_block（非空才释放），不释放 node 本身。
 *
 * @param[in,out] node 目标节点
 *
 * @return 始终返回 VMM_OK
 *
 * @note 本函数不写回任何脏缓存，调用者必须先执行 ext4fs_node_sync()，
 *       否则缓存中的 inode 与数据块修改会丢失。属代码现状，本批仅登记不改。
 */
int ext4fs_node_exit(struct ext4fs_node *node)
{
    if (node->cached_block) {
        vmm_free(node->cached_block);
    }

    if (node->indir_block) {
        vmm_free(node->indir_block);
    }

    if (node->dindir1_block) {
        vmm_free(node->dindir1_block);
    }

    if (node->dindir2_block) {
        vmm_free(node->dindir2_block);
    }

    return VMM_OK;
}

/**
 * @brief 在节点的目录项查找表中查找名字
 *
 * @details 遍历 EXT4_NODE_LOOKUP_SIZE（4）个表项，与 lookup_name 做完整
 *          字符串比较；命中后把缓存的目录项拷贝到 dent。空名字直接视为
 *          未命中。
 *
 * @param[in] dnode 目录节点
 * @param[in] name 待查找的名字
 * @param[out] dent 命中时输出目录项
 *
 * @return 命中返回表项下标；未命中返回 -1
 */
static int ext4fs_node_find_lookup_dirent(struct ext4fs_node *dnode, const char *name, struct ext2_dirent *dent)
{
    int idx;

    if (name[0] == '\0') {
        return -1;
    }

    for (idx = 0; idx < EXT4_NODE_LOOKUP_SIZE; idx++) {
        if (!strcmp(dnode->lookup_name[idx], name)) {
            memcpy(dent, &dnode->lookup_dent[idx], sizeof(*dent));
            return idx;
        }
    }

    return -1;
}

/**
 * @brief 把目录项加入节点的查找表
 *
 * @details 先查找同名表项，已存在则不做任何修改；否则使用
 *          lookup_victim 指向的槽位（自增到 EXT4_NODE_LOOKUP_SIZE 后回绕）
 *          做轮转替换，把名字与目录项拷贝进去。空名字直接忽略。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 目录项名字
 * @param[in] dent 待缓存的目录项
 */
static void ext4fs_node_add_lookup_dirent(struct ext4fs_node *dnode, const char *name, struct ext2_dirent *dent)
{
    int  idx;
    bool found = FALSE;

    if (name[0] == '\0') {
        return;
    }

    for (idx = 0; idx < EXT4_NODE_LOOKUP_SIZE; idx++) {
        if (!strcmp(dnode->lookup_name[idx], name)) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        idx = dnode->lookup_victim;
        dnode->lookup_victim++;

        if (dnode->lookup_victim == EXT4_NODE_LOOKUP_SIZE) {
            dnode->lookup_victim = 0;
        }

        strncpy(&dnode->lookup_name[idx][0], name, VFS_MAX_NAME);
        memcpy(&dnode->lookup_dent[idx], dent, sizeof(*dent));
    }
}

/**
 * @brief 从节点的目录项查找表中删除名字
 *
 * @details 找到同名表项后只把 lookup_name 的首字节置 '\0' 使该槽失效，
 *          不清除 lookup_dent 内容。空名字直接返回。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 待删除的名字
 */
static void ext4fs_node_del_lookup_dirent(struct ext4fs_node *dnode, const char *name)
{
    int idx;

    if (name[0] == '\0') {
        return;
    }

    for (idx = 0; idx < EXT4_NODE_LOOKUP_SIZE; idx++) {
        if (!strcmp(dnode->lookup_name[idx], name)) {
            dnode->lookup_name[idx][0] = '\0';
            break;
        }
    }
}

/**
 * @brief 读取目录节点中的一个目录项
 *
 * @details 按 VFS 的 readdir 回调契约实现。off 为目录文件内的字节偏移，
 *          先检查其未越过文件末尾且剩余空间至少容纳一个 ext2_dirent。随后
 *          循环：读取 ext2_dirent 头部与随后的名字（名字长度截断到
 *          VFS_MAX_NAME - 1），把 direntlen 累加到 d_reclen 并推进 fileoff；
 *          遇到 "." 与 ".." 继续向后扫描，其他项即为结果。最后按
 *          filetype 映射 d_type，填写 d_off 为本次起始偏移，并把结果加入
 *          节点的目录项查找表。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] off 目录文件内字节偏移
 * @param[out] d 输出目录项
 *
 * @return 成功返回 VMM_OK；偏移越过文件末尾返回 VMM_ERR_NOENT；头部或名字
 *         读取不完整返回 VMM_ERR_IO
 */
int ext4fs_node_read_dirent(struct ext4fs_node *dnode, loff_t off, struct dirent *d)
{
    uint32_t           readlen;
    struct ext2_dirent dent;
    uint64_t           filesize = ext4fs_node_get_size(dnode);
    uint64_t           fileoff  = off;

    if (filesize <= fileoff) {
        return VMM_ERR_NOENT;
    }

    if (filesize < (sizeof(struct ext2_dirent) + fileoff)) {
        return VMM_ERR_NOENT;
    }

    d->d_reclen = 0;

    do {
        readlen = ext4fs_node_read(dnode, fileoff, sizeof(struct ext2_dirent), (char *)&dent);

        if (readlen != sizeof(struct ext2_dirent)) {
            return VMM_ERR_IO;
        }

        if (dent.namelen > (VFS_MAX_NAME - 1)) {
            dent.namelen = (VFS_MAX_NAME - 1);
        }

        readlen = ext4fs_node_read(dnode, fileoff + sizeof(struct ext2_dirent), dent.namelen, d->d_name);

        if (readlen != dent.namelen) {
            return VMM_ERR_IO;
        }

        d->d_name[dent.namelen] = '\0';

        d->d_reclen += __le16(dent.direntlen);
        fileoff += __le16(dent.direntlen);

        if ((strcmp(d->d_name, ".") == 0) || (strcmp(d->d_name, "..") == 0)) {
            continue;
        } else {
            break;
        }
    } while (1);

    d->d_off = off;

    switch (dent.filetype) {
        case EXT2_FT_REG_FILE:
            d->d_type = DT_REG;
            break;

        case EXT2_FT_DIR:
            d->d_type = DT_DIR;
            break;

        case EXT2_FT_CHRDEV:
            d->d_type = DT_CHR;
            break;

        case EXT2_FT_BLKDEV:
            d->d_type = DT_BLK;
            break;

        case EXT2_FT_FIFO:
            d->d_type = DT_FIFO;
            break;

        case EXT2_FT_SOCK:
            d->d_type = DT_SOCK;
            break;

        case EXT2_FT_SYMLINK:
            d->d_type = DT_LNK;
            break;

        default:
            d->d_type = DT_UNK;
            break;
    };

    /* Add dent to lookup table */
    ext4fs_node_add_lookup_dirent(dnode, d->d_name, &dent);

    return VMM_OK;
}

/**
 * @brief 在目录中查找指定名字的目录项
 *
 * @details 先查 4 项目录项查找表，命中即返回。未命中时从偏移 0 开始顺序
 *          扫描目录文件：每次读取 ext2_dirent 头部与名字，跳过 "." 与
 *          ".."，用完整字符串比较匹配 name；命中后把该目录项加入查找表并
 *          通过 dent 返回。目录项长度按 direntlen 推进。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 待查找的名字
 * @param[out] dent 命中时输出目录项
 *
 * @return 找到返回 VMM_OK；未找到返回 VMM_ERR_NOENT；读取不完整返回
 *         VMM_ERR_IO
 */
int ext4fs_node_find_dirent(struct ext4fs_node *dnode, const char *name, struct ext2_dirent *dent)
{
    bool     found;
    uint32_t rlen;
    char     filename[VFS_MAX_NAME];
    uint64_t off, filesize = ext4fs_node_get_size(dnode);

    /* Try to find in lookup table */
    if (ext4fs_node_find_lookup_dirent(dnode, name, dent) > -1) {
        return VMM_OK;
    }

    /* Find desired directoy entry such that we ignore
     * "." and ".." in search process
     */
    off   = 0;
    found = FALSE;

    while (off < filesize) {
        rlen = ext4fs_node_read(dnode, off, sizeof(struct ext2_dirent), (char *)dent);

        if (rlen != sizeof(struct ext2_dirent)) {
            return VMM_ERR_IO;
        }

        if (dent->namelen > (VFS_MAX_NAME - 1)) {
            dent->namelen = (VFS_MAX_NAME - 1);
        }

        rlen = ext4fs_node_read(dnode, off + sizeof(struct ext2_dirent), dent->namelen, filename);

        if (rlen != dent->namelen) {
            return VMM_ERR_IO;
        }

        filename[dent->namelen] = '\0';

        if ((strcmp(filename, ".") != 0) && (strcmp(filename, "..") != 0)) {
            if (strcmp(filename, name) == 0) {
                found = TRUE;
                break;
            }
        }

        off += __le16(dent->direntlen);
    }

    if (!found) {
        return VMM_ERR_NOENT;
    }

    /* Add dent to lookup table */
    ext4fs_node_add_lookup_dirent(dnode, filename, dent);

    return VMM_OK;
}

/**
 * @brief 向目录中新增一个目录项
 *
 * @details 拒绝 "." 与 ".."。先计算所需长度 sizeof(ext2_dirent) + 名字长度，
 *          顺序扫描目录寻找剩余空间足够容纳新项的已有目录项：找到则把原
 *          目录项缩短、在其尾部剩余空间写入新项；找不到则要求当前偏移等于
 *          文件大小且目录大小按块对齐，然后以 VFS_MAX_NAME 为单位循环写入
 *          0，把目录扩展一个块，并把新项长度设为整块。最后写入目录项头部
 *          与名字，并把目录 inode 的 nlinks 加 1、置 inode_dirty。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 新目录项名字
 * @param[in] inode_no 新目录项指向的 inode 号
 * @param[in] type 文件类型（EXT2_FT_*）
 *
 * @return 成功返回 VMM_OK；名字为 "." 或 ".." 返回 VMM_ERR_INVALID；目录
 *         布局不满足追加条件返回 VMM_ERR_UNKNOWN；读写不完整返回 VMM_ERR_IO
 *
 * @note 计算出的 direntlen 未按 ext2 要求的 4 字节对齐，写出的目录项长度
 *       可能不是 4 的倍数。属代码现状，本批仅登记不改。
 */
int ext4fs_node_add_dirent(struct ext4fs_node *dnode, const char *name, uint32_t inode_no, uint8_t type)
{
    bool                   found;
    uint16_t               direntlen;
    uint32_t               rlen, wlen;
    char                   filename[VFS_MAX_NAME];
    struct ext2_dirent     dent;
    struct ext4fs_control *ctrl = dnode->ctrl;
    uint64_t               off, filesize = ext4fs_node_get_size(dnode);

    /* Sanity check */
    if (!strcmp(name, ".") || !strcmp(name, "..")) {
        return VMM_ERR_INVALID;
    }

    /* Compute size of directory entry required */
    direntlen = sizeof(struct ext2_dirent) + strlen(name);

    /* Find directory entry to split */
    off       = 0;
    found     = FALSE;

    while (off < filesize) {
        rlen = ext4fs_node_read(dnode, off, sizeof(struct ext2_dirent), (char *)&dent);

        if (rlen != sizeof(struct ext2_dirent)) {
            return VMM_ERR_IO;
        }

        if (direntlen < (__le16(dent.direntlen) - dent.namelen - sizeof(struct ext2_dirent))) {
            found = TRUE;
            break;
        }

        off += __le16(dent.direntlen);
    }

    if (!found) {
        /* Add space at end of directory to make space for
         * new directory entry
         */
        if ((off != filesize) || umod64(filesize, ctrl->block_size)) {
            /* Sum of length of all directory enteries
             * should be equal to directory filesize.
             */
            /* Directory filesize should always be
             * multiple of block size.
             */
            return VMM_ERR_UNKNOWN;
        }

        memset(filename, 0, VFS_MAX_NAME);

        for (rlen = 0; rlen < ctrl->block_size; rlen += VFS_MAX_NAME) {
            wlen = ext4fs_node_write(dnode, off + rlen, VFS_MAX_NAME, (char *)filename);

            if (wlen != VFS_MAX_NAME) {
                return VMM_ERR_IO;
            }
        }

        direntlen = ctrl->block_size;
    } else {
        /* Split existing directory entry to make space for
         * new directory entry
         */
        direntlen      = (__le16(dent.direntlen) - dent.namelen - sizeof(struct ext2_dirent));
        dent.direntlen = __le16(__le16(dent.direntlen) - direntlen);

        wlen           = ext4fs_node_write(dnode, off, sizeof(struct ext2_dirent), (char *)&dent);

        if (wlen != sizeof(struct ext2_dirent)) {
            return VMM_ERR_IO;
        }

        off += __le16(dent.direntlen);
    }

    /* Add new entry at given offset and of given length */
    strncpy(filename, name, VFS_MAX_NAME);
    filename[VFS_MAX_NAME - 1] = '\0';

    dent.inode                 = __le32(inode_no);
    dent.direntlen             = __le16(direntlen);
    dent.namelen               = strlen(filename);
    dent.filetype              = type;

    wlen                       = ext4fs_node_write(dnode, off, sizeof(struct ext2_dirent), (char *)&dent);

    if (wlen != sizeof(struct ext2_dirent)) {
        return VMM_ERR_IO;
    }

    off += sizeof(struct ext2_dirent);

    wlen = ext4fs_node_write(dnode, off, strlen(filename), (char *)filename);

    if (wlen != strlen(filename)) {
        return VMM_ERR_IO;
    }

    /* Increment nlinks field of inode */
    dnode->inode.nlinks = __le16(__le16(dnode->inode.nlinks) + 1);
    dnode->inode_dirty  = TRUE;

    return VMM_OK;
}

/**
 * @brief 从目录中删除一个目录项
 *
 * @details 拒绝 "." 与 ".."，并先从目录项查找表中删除该名字。随后顺序扫描
 *          目录，记录前一个目录项及其偏移；找到目标项后，把目标项的
 *          direntlen 加到前一个目录项的 direntlen 上，从而把目标项并入前项
 *          完成删除，最后把目录 inode 的 nlinks 减 1、置 inode_dirty。
 *
 * @param[in,out] dnode 目录节点
 * @param[in] name 待删除的名字
 *
 * @return 成功返回 VMM_OK；名字为 "." 或 ".." 返回 VMM_ERR_INVALID；未找到、
 *         或目标项就是目录第一项（没有前项，poff 为 0）返回 VMM_ERR_NOENT；
 *         读写不完整返回 VMM_ERR_IO
 *
 * @note 目录第一项没有前驱目录项可合并，因而无法删除；代码中另有 TODO
 *       指出 direntlen 相加可能溢出 16 位。属代码现状，本批仅登记不改。
 */
int ext4fs_node_del_dirent(struct ext4fs_node *dnode, const char *name)
{
    bool               found;
    uint32_t           rlen, wlen;
    char               filename[VFS_MAX_NAME];
    struct ext2_dirent pdent, dent;
    uint64_t           poff, off, filesize = ext4fs_node_get_size(dnode);

    /* Sanity check */
    if (!strcmp(name, ".") || !strcmp(name, "..")) {
        return VMM_ERR_INVALID;
    }

    /* Delete dent from lookup table */
    ext4fs_node_del_lookup_dirent(dnode, name);

    /* Initialize perivous entry and previous offset */
    poff = 0;
    memset(&pdent, 0, sizeof(pdent));

    /* Find the directory entry and previous entry */
    off   = 0;
    found = FALSE;

    while (off < filesize) {
        rlen = ext4fs_node_read(dnode, off, sizeof(struct ext2_dirent), (char *)&dent);

        if (rlen != sizeof(struct ext2_dirent)) {
            return VMM_ERR_IO;
        }

        if (dent.namelen > (VFS_MAX_NAME - 1)) {
            dent.namelen = (VFS_MAX_NAME - 1);
        }

        rlen = ext4fs_node_read(dnode, off + sizeof(struct ext2_dirent), dent.namelen, filename);

        if (rlen != dent.namelen) {
            return VMM_ERR_IO;
        }

        filename[dent.namelen] = '\0';

        if ((strcmp(filename, ".") != 0) && (strcmp(filename, "..") != 0)) {
            if (strcmp(filename, name) == 0) {
                found = TRUE;
                break;
            }
        }

        poff = off;
        memcpy(&pdent, &dent, sizeof(pdent));

        off += __le16(dent.direntlen);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!found || !poff) {
        return VMM_ERR_NOENT;
    }

    /* Stretch previous directory entry to delete directory entry */
    /* TODO: Handle overflow in below 16-bit addition. */
    pdent.direntlen = __le16(__le16(pdent.direntlen) + __le16(dent.direntlen));
    wlen            = ext4fs_node_write(dnode, poff, sizeof(struct ext2_dirent), (char *)&pdent);

    if (wlen != sizeof(struct ext2_dirent)) {
        return VMM_ERR_IO;
    }

    /* Decrement nlinks field of inode */
    dnode->inode.nlinks = __le16(__le16(dnode->inode.nlinks) - 1);
    dnode->inode_dirty  = TRUE;

    return VMM_OK;
}
