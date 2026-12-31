/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file libfdt.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief 扁平设备树（FDT）解析库实现
 *
 * @details 负责解析设备树二进制块（DTB）的头部、内存保留表与结构块：
 *          先由 libfdt_parse_fileinfo 定位各数据区，再把结构块中的节点与
 *          属性转换成 xvisor 内部的 vmm_device_tree 节点树；另外提供按
 *          路径或匹配回调查找节点、读取节点属性（reg 属性会展开成
 *          地址/长度对）以及枚举内存保留区的辅助接口。所有 FDT 数据按
 *          大端存放，读取时逐字段转换为主机字节序。
 */

#include <libs/libfdt.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>

#define LIBFDT_DATA32(ptr) vmm_be32_to_cpu(*((uint32_t *)ptr))
#define LIBFDT_DATA64(ptr) vmm_be64_to_cpu(*((uint64_t *)ptr))

/**
 * @brief 把 FDT 属性值按属性类型转换成主机字节序并写入目标缓冲
 *
 * @details 分三种情况处理：
 *          - "reg" 属性：按 (address_cells, size_cells) 组成的二元组逐项
 *            解析，把地址写入 physical_addr_t、长度写入 physical_size_t；
 *            每个分量 2 个 cell 时按 64 位解析，否则按 32 位解析。
 *          - 非字面量属性（字符串、字节数组等）：原样 memcpy。
 *          - 字面量属性：按 4 或 8 字节为单位把大端值转换成主机字节序。
 *
 * @param[in]  prop          属性名，"reg" 会触发上述特殊处理
 * @param[out] dst           输出缓冲区，调用者需保证容量足够
 * @param[in]  src           FDT 中的属性值（大端）
 * @param[in]  address_cells reg 中地址分量占用的 cell 数（1 或 2）
 * @param[in]  size_cells    reg 中长度分量占用的 cell 数（1 或 2）
 * @param[in]  len           属性值字节数
 *
 * @note reg 分支直接用 (address_cells + size_cells) 做除数，若二者同时
 *       为 0 会触发除零；且未校验 len 是否为其整数倍，尾部残余 cell 会
 *       被丢弃。属代码现状，本批仅登记不改。
 */
static void libfdt_property_read(const char *prop, void *dst, void *src, uint32_t address_cells, uint32_t size_cells, uint32_t len)
{
    int      tlen;
    uint32_t pos, type, lsz, val32, reg, reg_cells, reg_count;
    uint64_t val64;

    /* Special way of handling 'reg' property */
    if (strcmp(prop, "reg") == 0) {
        reg_cells = len / sizeof(fdt_cell_t);
        reg_count = udiv32(reg_cells, address_cells + size_cells);

        if (umod32(reg_cells, address_cells + size_cells)) {
            reg_count++;
        }

        for (reg = 0; reg < reg_count; reg++) {
            if (address_cells == 2) {
                *((physical_addr_t *)dst) = (physical_addr_t)LIBFDT_DATA64(src);
            } else {
                *((physical_addr_t *)dst) = (physical_addr_t)LIBFDT_DATA32(src);
            }

            dst += sizeof(physical_addr_t);
            src += address_cells * sizeof(fdt_cell_t);

            if (size_cells == 2) {
                *((physical_size_t *)dst) = (physical_size_t)LIBFDT_DATA64(src);
            } else {
                *((physical_size_t *)dst) = (physical_size_t)LIBFDT_DATA32(src);
            }

            dst += sizeof(physical_size_t);
            src += size_cells * sizeof(fdt_cell_t);
        }

        return;
    }

    type = vmm_device_tree_estimate_attrtype(prop);

    /* Special way of handling non-literal property */
    if (!vmm_device_tree_isliteral(type)) {
        memcpy(dst, src, len);
        return;
    }

    /* Special way of handling literal property */
    lsz = vmm_device_tree_literal_size(type);

    if (lsz == 4) {
        pos  = 0;
        tlen = len;

        while (tlen > 0) {
            if (tlen < 4) {
                break;
            }

            val32                  = ((uint32_t *)src)[pos];
            ((uint32_t *)dst)[pos] = LIBFDT_DATA32(&val32);
            pos++;
            tlen -= 4;
        }
    } else if (lsz == 8) {
        pos  = 0;
        tlen = len;

        while (tlen > 0) {
            if (tlen < 4) {
                break;
            } else if (tlen == 4) {
                ((uint64_t *)dst)[pos] = LIBFDT_DATA32(&((uint32_t *)src)[pos * 2]);
                break;
            }

            val64                  = ((uint64_t *)src)[pos];
            ((uint64_t *)dst)[pos] = LIBFDT_DATA64(&val64);
            pos++;
            tlen -= 8;
        }
    }
}

/**
 * @brief 解析 FDT 头部并定位各数据区
 *
 * @details 从 fdt_addr 拷贝头部，逐字段由大端转换为主机字节序，校验
 *          magic 后计算出结构块、字符串块和内存保留表的地址及大小，
 *          最后统计内存保留表项数（遇到 size 为 0 的结束项为止）。
 *
 * @param[in]  fdt_addr FDT 二进制块所在的虚拟地址
 * @param[out] fdt      解析结果，填充 header、data、str、mem_rsvmap 等字段
 *
 * @return 成功返回 VMM_OK；fdt 为 NULL 或 magic 不匹配返回 VMM_ERR_FAIL
 *
 * @note 统计保留表项时没有用 header.totalsize 限制扫描范围，若 FDT 被
 *       截断或损坏，会一直读到 size 恰好为 0 的内存，可能越界访问。
 *       属代码现状，本批仅登记不改。
 */
int libfdt_parse_fileinfo(virtual_addr_t fdt_addr, struct fdt_fileinfo *fdt)
{
    struct fdt_reserve_entry *rsv;

    /* Sanity check */
    if (!fdt) {
        return VMM_ERR_FAIL;
    }

    /* Retrive header */
    memcpy(&fdt->header, (void *)fdt_addr, sizeof(fdt->header));
    fdt->header.magic                    = LIBFDT_DATA32(&fdt->header.magic);
    fdt->header.totalsize                = LIBFDT_DATA32(&fdt->header.totalsize);
    fdt->header.off_device_tree_struct   = LIBFDT_DATA32(&fdt->header.off_device_tree_struct);
    fdt->header.off_device_tree_strings  = LIBFDT_DATA32(&fdt->header.off_device_tree_strings);
    fdt->header.off_mem_rsvmap           = LIBFDT_DATA32(&fdt->header.off_mem_rsvmap);
    fdt->header.version                  = LIBFDT_DATA32(&fdt->header.version);
    fdt->header.last_comp_version        = LIBFDT_DATA32(&fdt->header.last_comp_version);
    fdt->header.boot_cpuid_phys          = LIBFDT_DATA32(&fdt->header.boot_cpuid_phys);
    fdt->header.size_device_tree_strings = LIBFDT_DATA32(&fdt->header.size_device_tree_strings);
    fdt->header.size_device_tree_struct  = LIBFDT_DATA32(&fdt->header.size_device_tree_struct);

    /* Check magic number of header for sainity */
    if (fdt->header.magic != FDT_MAGIC) {
        return VMM_ERR_FAIL;
    }

    /* Compute data location & size */
    fdt->data       = (char *)fdt_addr + fdt->header.off_device_tree_struct;
    fdt->data_size  = fdt->header.size_device_tree_struct;

    /* Compute strings location & size */
    fdt->str        = (char *)fdt_addr + fdt->header.off_device_tree_strings;
    fdt->str_size   = fdt->header.size_device_tree_strings;

    /* Compute location of reserved memory map */
    fdt->mem_rsvmap = (char *)fdt_addr + fdt->header.off_mem_rsvmap;
    fdt->mem_rsvcnt = 0;
    rsv             = (struct fdt_reserve_entry *)fdt->mem_rsvmap;

    while (rsv && rsv->size) {
        fdt->mem_rsvcnt++;
        rsv++;
    }

    return VMM_OK;
}

/**
 * @brief 递归解析 FDT 结构块中的一个节点及其子节点
 *
 * @details 循环读取 4 字节 tag：FDT_PROP 时读出长度、名字偏移，按名字
 *          估计属性类型后调用 vmm_device_tree_setattr 挂到当前节点，并
 *          按 4 字节对齐跳过属性值；FDT_BEGIN_NODE 时先创建子节点，再
 *          递归解析其内容；FDT_NOP 直接跳过；遇到 FDT_END_NODE 结束本层。
 *          每处理完一个节点都会把 data 推进到下一个 tag。
 *
 * @param[in]     fdt  已解析的文件信息，用其中的字符串块解析属性名
 * @param[in,out] node 当前挂接的节点，为 NULL 时直接返回
 * @param[in,out] data 结构块游标，函数返回时指向本节点结束之后的位置
 *
 * @note 未用 fdt->data_size 校验游标、也未用 fdt->str_size 校验属性名
 *       偏移，遇到损坏的 FDT 会越界读取。属代码现状，本批仅登记不改。
 */
static void libfdt_parse_device_tree_recursive(struct fdt_fileinfo *fdt, vmm_device_tree_node_t *node, char **data)
{
    const char             *name;
    uint32_t                type, len;
    vmm_device_tree_node_t *child;

    if (!fdt || !node) {
        return;
    }

    while (LIBFDT_DATA32(*data) != FDT_END_NODE) {
        switch (LIBFDT_DATA32(*data)) {
            case FDT_PROP:
                *data += sizeof(fdt_cell_t);
                len = LIBFDT_DATA32(*data);
                *data += sizeof(fdt_cell_t);
                name = &fdt->str[LIBFDT_DATA32(*data)];
                *data += sizeof(fdt_cell_t);
                type = vmm_device_tree_estimate_attrtype(name);
                vmm_device_tree_setattr(node, name, *data, type, len, TRUE);
                *data += len;

                while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                    (*data)++;
                }

                break;

            case FDT_NOP:
                *data += sizeof(fdt_cell_t);
                break;

            case FDT_BEGIN_NODE:
                *data += sizeof(fdt_cell_t);
                child = vmm_device_tree_addnode(node, *data);
                *data += strlen(*data) + 1;

                while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                    (*data)++;
                }

                libfdt_parse_device_tree_recursive(fdt, child, data);
                break;

            default:
                return;
                break;
        };
    }

    *data += sizeof(fdt_cell_t);

    return;
}

/**
 * @brief 从 FDT 结构块创建并解析整棵设备树
 *
 * @details 先确认结构块首 tag 为 FDT_BEGIN_NODE，跳过根节点名并做 4 字节
 *          对齐，然后以 root_name 在 root_parent 下创建根节点，最后递归
 *          解析全部子节点与属性。
 *
 * @param[in]  fdt         libfdt_parse_fileinfo 得到的文件信息
 * @param[out] root        可选，返回创建出的根节点
 * @param[in]  root_name   根节点在 xvisor 设备树中的名字
 * @param[in]  root_parent 根节点挂接的父节点，可为 NULL 表示顶层
 *
 * @return 成功返回 VMM_OK；fdt 或 root_name 为空、结构块首 tag 不是
 *         FDT_BEGIN_NODE 返回 VMM_ERR_FAIL；节点内存不足返回 VMM_ERR_NOMEM
 */
int libfdt_parse_device_tree(struct fdt_fileinfo *fdt, vmm_device_tree_node_t **root, const char *root_name, vmm_device_tree_node_t *root_parent)
{
    char                   *data;
    vmm_device_tree_node_t *node;

    /* Sanity check */
    if (!fdt || !root_name) {
        return VMM_ERR_FAIL;
    }

    /* Get data pointer */
    data = fdt->data;

    /* Sanity check */
    if (LIBFDT_DATA32(data) != FDT_BEGIN_NODE) {
        return VMM_ERR_FAIL;
    }

    /* Skip root node name */
    data += sizeof(fdt_cell_t);

    /* Create root node */
    node = vmm_device_tree_addnode(root_parent, root_name);

    if (!node) {
        return VMM_ERR_NOMEM;
    }

    /* Update return pointer for root node */
    if (root) {
        *root = node;
    }

    /* Skip root node name */
    data += strlen(data) + 1;

    while ((virtual_addr_t)(data) % sizeof(fdt_cell_t) != 0) {
        (data)++;
    }

    /* Parse FDT recursively */
    libfdt_parse_device_tree_recursive(fdt, node, &data);

    return VMM_OK;
}

/**
 * @brief 递归遍历结构块，返回第一个匹配回调的节点
 *
 * @details 先对当前 FDT_BEGIN_NODE 调用 match（传入层号与私有数据），
 *          命中则直接返回该节点头指针；否则跳过属性并递归进入子节点，
 *          子节点未命中时继续向后扫描同级节点，直到 FDT_END_NODE。
 *          属于深度优先的先序遍历。
 *
 * @param[in,out] data    结构块游标，函数返回时指向已扫描到的位置
 * @param[in]     str     字符串块指针（本实现未使用）
 * @param[in]     level   当前节点深度，根节点为 0
 * @param[in]     match   匹配回调，返回非 0 表示命中
 * @param[in]     private 透传给回调的私有数据
 *
 * @return 命中节点的头指针；遍历完仍未命中或遇到非法 tag 返回 NULL
 */
static struct fdt_node_header *libfdt_find_matching_node_recursive(
    char **data, char *str, int level, int (*match)(struct fdt_node_header *, int, void *), void *private)
{
    uint32_t                len = 0x0;
    struct fdt_node_header *ret = NULL;

    if (LIBFDT_DATA32(*data) != FDT_BEGIN_NODE) {
        return NULL;
    }

    if (match((struct fdt_node_header *)(*data), level, private)) {
        return (struct fdt_node_header *)(*data);
    }

    *data += sizeof(fdt_cell_t);
    len = strlen(*data);

    /* Skip the entire node by looking for matching FDT_END_NODE */
    *data += len + 1;

    while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
        (*data)++;
    }

    while (LIBFDT_DATA32(*data) != FDT_END_NODE) {
        switch (LIBFDT_DATA32(*data)) {
            case FDT_PROP:
                *data += sizeof(fdt_cell_t);
                len = LIBFDT_DATA32(*data);
                *data += sizeof(fdt_cell_t);
                *data += sizeof(fdt_cell_t);
                *data += len;

                while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                    (*data)++;
                }

                break;

            case FDT_NOP:
                *data += sizeof(fdt_cell_t);
                break;

            case FDT_BEGIN_NODE:
                ret = libfdt_find_matching_node_recursive(data, str, level + 1, match, private);

                if (ret) {
                    return ret;
                }

                break;

            default:
                return NULL;
                break;
        };
    }

    *data += sizeof(fdt_cell_t);

    return NULL;
}

/**
 * @brief 在设备树中查找第一个满足匹配条件的节点
 *
 * @details 从结构块起始位置开始，转调 libfdt_find_matching_node_recursive
 *          做深度优先先序遍历。
 *
 * @param[in] fdt     libfdt_parse_fileinfo 得到的文件信息
 * @param[in] match   匹配回调，返回非 0 表示命中
 * @param[in] private 透传给回调的私有数据
 *
 * @return 命中节点的头指针；fdt 或 match 为空、未命中时返回 NULL
 */
struct fdt_node_header *libfdt_find_matching_node(struct fdt_fileinfo *fdt, int (*match)(struct fdt_node_header *, int, void *), void *private)
{
    char *data = NULL;

    /* Sanity checks */
    if (!fdt || !match) {
        return NULL;
    }

    /* Find the FDT node recursively */
    data = fdt->data;
    return libfdt_find_matching_node_recursive(&data, fdt->str, 0, match, private);
}

/**
 * @brief 按路径逐级匹配查找节点
 *
 * @details 先跳过路径前导空白，把当前节点名与路径的下一段逐字符比较：
 *          - 匹配时跳过该段与可选的 '/'，若路径已结束则返回当前节点，
 *            否则跳过属性并递归进入子节点匹配剩余路径；
 *          - 不匹配时用嵌套计数跳过整棵子树。
 *
 * @param[in,out] data      结构块游标，随遍历前进
 * @param[in]     str       字符串块指针（本实现未使用）
 * @param[in]     node_path 待匹配的节点路径，支持以 '/' 分隔的多级路径
 *
 * @return 匹配节点的头指针；不匹配、路径不存在或遇到非法 tag 返回 NULL
 */
static struct fdt_node_header *libfdt_find_node_recursive(char **data, char *str, const char *node_path)
{
    uint32_t                i, valid, len = 0x0;
    struct fdt_node_header *ret = NULL;

    while ((*node_path == ' ') || (*node_path == '\t') || (*node_path == '\r') || (*node_path == '\n')) {
        node_path++;
    }

    if (LIBFDT_DATA32(*data) != FDT_BEGIN_NODE) {
        return NULL;
    }

    *data += sizeof(fdt_cell_t);

    len   = strlen(*data);
    valid = 1;

    for (i = 0; i < len; i++) {
        if (!node_path[i]) {
            valid = 0;
            break;
        }

        if ((*data)[i] != node_path[i]) {
            valid = 0;
            break;
        }
    }

    if (valid) {
        node_path += len;

        if (*node_path == '/') {
            node_path++;
        }

        while ((*node_path == ' ') || (*node_path == '\t') || (*node_path == '\r') || (*node_path == '\n')) {
            node_path++;
        }

        if (*node_path == '\0') {
            *data -= sizeof(fdt_cell_t);
            return (struct fdt_node_header *)(*data);
        }

        *data += len + 1;

        while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
            (*data)++;
        }

        while (LIBFDT_DATA32(*data) != FDT_END_NODE) {
            switch (LIBFDT_DATA32(*data)) {
                case FDT_PROP:
                    *data += sizeof(fdt_cell_t);
                    len = LIBFDT_DATA32(*data);
                    *data += sizeof(fdt_cell_t);
                    *data += sizeof(fdt_cell_t);
                    *data += len;

                    while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                        (*data)++;
                    }

                    break;

                case FDT_NOP:
                    *data += sizeof(fdt_cell_t);
                    break;

                case FDT_BEGIN_NODE:
                    ret = libfdt_find_node_recursive(data, str, node_path);

                    if (ret) {
                        return ret;
                    }

                    break;

                default:
                    return NULL;
                    break;
            };
        }

        *data += sizeof(fdt_cell_t);
    } else {
        /* Skip the entire node by looking for matching FDT_END_NODE */
        *data += len + 1;

        while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
            (*data)++;
        }

        valid = 1;

        while (valid) {
            switch (LIBFDT_DATA32(*data)) {
                case FDT_PROP:
                    *data += sizeof(fdt_cell_t);
                    len = LIBFDT_DATA32(*data);
                    *data += sizeof(fdt_cell_t);
                    *data += sizeof(fdt_cell_t);
                    *data += len;

                    while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                        (*data)++;
                    }

                    break;

                case FDT_NOP:
                    *data += sizeof(fdt_cell_t);
                    break;

                case FDT_BEGIN_NODE:
                    *data += sizeof(fdt_cell_t);
                    len = strlen(*data);
                    *data += len + 1;

                    while ((virtual_addr_t)(*data) % sizeof(fdt_cell_t) != 0) {
                        (*data)++;
                    }

                    valid++;
                    break;

                case FDT_END_NODE:
                    *data += sizeof(fdt_cell_t);
                    valid--;
                    break;

                default:
                    return NULL;
                    break;
            };
        }
    }

    return NULL;
}

/**
 * @brief 按路径查找设备树节点
 *
 * @details 从结构块起始位置开始，转调 libfdt_find_node_recursive 逐级
 *          匹配 node_path。路径以 '/' 或空格分隔时会被正确跳过。
 *
 * @param[in] fdt       libfdt_parse_fileinfo 得到的文件信息
 * @param[in] node_path 节点路径
 *
 * @return 匹配节点的头指针；fdt 或 node_path 为空、路径不存在时返回 NULL
 */
struct fdt_node_header *libfdt_find_node(struct fdt_fileinfo *fdt, const char *node_path)
{
    char *data = NULL;

    /* Sanity checks */
    if (!fdt || !node_path) {
        return NULL;
    }

    /* Find the FDT node recursively */
    data = fdt->data;
    return libfdt_find_node_recursive(&data, fdt->str, node_path);
}

/**
 * @brief 查询 FDT 内存保留表的项数
 *
 * @param[in] fdt libfdt_parse_fileinfo 得到的文件信息
 *
 * @return 保留表项数；fdt 为 NULL 时返回 0
 */
uint32_t libfdt_reserve_count(struct fdt_fileinfo *fdt)
{
    if (!fdt) {
        return 0;
    }

    return fdt->mem_rsvcnt;
}

/**
 * @brief 读取内存保留表中第 index 项保留区的起始地址
 *
 * @param[in]  fdt   libfdt_parse_fileinfo 得到的文件信息
 * @param[in]  index 保留表项下标，从 0 开始
 * @param[out] addr  写入保留区起始物理地址（已转为主机字节序）
 *
 * @return 成功返回 VMM_OK；fdt、保留表或 addr 为空返回 VMM_ERR_FAIL；
 *         index 越界返回 VMM_ERR_NOTAVAIL
 */
int libfdt_reserve_address(struct fdt_fileinfo *fdt, uint32_t index, uint64_t *addr)
{
    struct fdt_reserve_entry *rsv;

    if (!fdt || !fdt->mem_rsvmap || !addr) {
        return VMM_ERR_FAIL;
    }

    if (fdt->mem_rsvcnt <= index) {
        return VMM_ERR_NOTAVAIL;
    }

    rsv   = (struct fdt_reserve_entry *)fdt->mem_rsvmap;
    *addr = LIBFDT_DATA64(&rsv[index].address);

    return VMM_OK;
}

/**
 * @brief 读取内存保留表中第 index 项保留区的长度
 *
 * @param[in]  fdt   libfdt_parse_fileinfo 得到的文件信息
 * @param[in]  index 保留表项下标，从 0 开始
 * @param[out] size  写入保留区字节数（已转为主机字节序）
 *
 * @return 成功返回 VMM_OK；fdt、保留表或 size 为空返回 VMM_ERR_FAIL；
 *         index 越界返回 VMM_ERR_NOTAVAIL
 */
int libfdt_reserve_size(struct fdt_fileinfo *fdt, uint32_t index, uint64_t *size)
{
    struct fdt_reserve_entry *rsv;

    if (!fdt || !fdt->mem_rsvmap || !size) {
        return VMM_ERR_FAIL;
    }

    if (fdt->mem_rsvcnt <= index) {
        return VMM_ERR_NOTAVAIL;
    }

    rsv   = (struct fdt_reserve_entry *)fdt->mem_rsvmap;
    *size = LIBFDT_DATA64(&rsv[index].size);

    return VMM_OK;
}

/**
 * @brief 读取节点指定属性的值并转换为主机格式
 *
 * @details 从节点头的名字之后开始顺序扫描属性，比较属性名偏移对应的
 *          字符串；命中后回退到属性头，取长度并按 property_len 截断，
 *          再交给 libfdt_property_read 完成 reg 特判与字节序转换。
 *          因为只扫描出现在第一个子节点之前的属性，本函数只能取到直接
 *          挂在目标节点上的属性。
 *
 * @param[in]  fdt            libfdt_parse_fileinfo 得到的文件信息
 * @param[in]  fdt_node       目标节点头指针（tag 必须是 FDT_BEGIN_NODE）
 * @param[in]  address_cells  reg 属性中地址分量的 cell 数
 * @param[in]  size_cells     reg 属性中长度分量的 cell 数
 * @param[in]  property       属性名
 * @param[out] property_value 输出缓冲区
 * @param[in]  property_len   输出缓冲区容量，实际拷贝不超过该值
 *
 * @return 成功返回 VMM_OK；任一参数为空、节点 tag 非法或属性不存在
 *         返回 VMM_ERR_FAIL
 */
int libfdt_get_property(
    struct fdt_fileinfo *fdt, struct fdt_node_header *fdt_node, uint32_t address_cells, uint32_t size_cells, const char *property,
    void *property_value, uint32_t property_len)
{
    uint32_t             len  = 0x0;
    struct fdt_property *ret  = NULL;
    char                *data = NULL;

    /* Sanity checks */
    if (!fdt || !fdt_node || !property || !property_value || !property_len) {
        return VMM_ERR_FAIL;
    }

    /* Sanity checks */
    if (LIBFDT_DATA32(&fdt_node->tag) != FDT_BEGIN_NODE) {
        return VMM_ERR_FAIL;
    }

    /* Convert node to character stream */
    data = (char *)fdt_node;
    data += sizeof(fdt_cell_t);

    /* Skip node name */
    len = strlen(data);
    data += len + 1;

    while ((virtual_addr_t)(data) % sizeof(fdt_cell_t) != 0) {
        data++;
    }

    /* Find node property and its value */
    ret = NULL;

    while (LIBFDT_DATA32(data) == FDT_PROP) {
        data += sizeof(fdt_cell_t);
        len = LIBFDT_DATA32(data);
        data += sizeof(fdt_cell_t);

        if (!strcmp(&fdt->str[LIBFDT_DATA32(data)], property)) {
            data -= sizeof(fdt_cell_t) * 2;
            ret = (struct fdt_property *)data;
            break;
        }

        data += sizeof(fdt_cell_t);
        data += len;

        while ((virtual_addr_t)(data) % sizeof(fdt_cell_t) != 0) {
            (data)++;
        }
    }

    if (!ret) {
        return VMM_ERR_FAIL;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (property_len < len) {
        len = property_len;
    }

    libfdt_property_read(property, property_value, &ret->data[0], address_cells, size_cells, len);

    return VMM_OK;
}
