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
 * @file cmd_device_tree.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 设备树查看与修改命令
 *
 * @details 向管理终端提供 `device_tree` 命令，按 Unix 风格路径（如
 *          `/host/cpus`）定位 `vmm_device_tree_node_t`，支持属性
 *          `show`/`set`/`get`/`del` 与节点 `show`/`dump`/`add`/`copy`/`del`。
 *          属性的打印格式模仿 dts 源码：字符串输出为 `"a","b"`，整数类输出为
 *          `<0x... ...>`（大端转换后按 32 位单元），其它类型输出为
 *          `[0x... ...]` 字节数组。节点用 `vmm_device_tree_getnode()` 取得引用、
 *          用完后 `vmm_device_tree_dref_node()` 释放。
 *          子命令解析入口为 `cmd_device_tree_exec`，帮助输出由
 *          `cmd_device_tree_usage` 完成。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command device_tree"     /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"              /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                     /**< 模块许可证 */
#define MODULE_IPRIORITY 0                         /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_device_tree_init      /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_device_tree_exit      /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 打印 `device_tree` 命令的用法说明
 *
 * @param[in] cdev 接收用法输出的字符设备
 */
static void cmd_device_tree_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   device_tree help\n");
    vmm_cdev_printf(cdev, "   device_tree attr show <node_path>\n");
    vmm_cdev_printf(
        cdev, "   device_tree attr set  <node_path> <attr_name> "
              "<attr_type> <attr_val0> "
              "<attr_val1> ...\n");
    vmm_cdev_printf(cdev, "   device_tree attr get  <node_path> <attr_name>\n");
    vmm_cdev_printf(cdev, "   device_tree attr del  <node_path> <attr_name>\n");
    vmm_cdev_printf(cdev, "   device_tree node show <node_path>\n");
    vmm_cdev_printf(cdev, "   device_tree node dump <node_path>\n");
    vmm_cdev_printf(cdev, "   device_tree node add  <node_path> <node_name>\n");
    vmm_cdev_printf(
        cdev, "   device_tree node copy <node_path> <node_name> "
              "<src_node_path>\n");
    vmm_cdev_printf(cdev, "   device_tree node del  <node_path>\n");
    vmm_cdev_printf(cdev, "Note:\n");
    vmm_cdev_printf(
        cdev, "   <node_path> = unix like path of node "
              "(e.g. / or /host/cpus or /guests/guest0)\n");
    vmm_cdev_printf(
        cdev, "   <attr_type> = unknown|string|bytes|"
              "uint32|uint64|"
              "physaddr|physsize|"
              "virtaddr|virtsize\n");
}

/**
 * @brief 以 dts 风格打印单个设备树属性
 *
 * @details 先输出 `indent` 个制表符作为缩进，然后按 `attr->type` 分支：
 *          - `value` 为空或 `len` 为 0：只打印 `名字;`（等价于空属性）；
 *          - STRING：把 `value` 视作以 NUL 终止符 分隔的多段字符串，按
 *            `strlen(str) + 1` 前进，逐段打印为 `"a","b"`；
 *          - UINT32/UINT64/PHYSADDR/PHYSSIZE/VIRTADDR/VIRTSIZE：按 32 位单元
 *            遍历，每单元做 `vmm_be32_to_cpu()` 后打印为 `<0x... 0x...>`，
 *            因此 64 位与地址/大小类属性会显示成两个单元；
 *          - 其它类型（含 BYTEARRAY、unknown）：逐字节打印为 `[0x... 0x...]`。
 *
 * @param[in] cdev   接收输出的字符设备
 * @param[in] attr   待打印的属性（只读，不会被修改）
 * @param[in] indent 缩进层级，每级输出一个制表符
 *
 * @note 每个分支的格式串本身又带一个前置制表符，因此实际缩进比 `indent`
 *       多一个制表符。属代码现状，本批仅登记不改。
 */
static void cmd_device_tree_print_attribute(vmm_char_device_t *cdev, struct vmm_device_tree_attr *attr, int indent)
{
    int   i;
    char *str;

    for (i = 0; i < indent; i++) {
        vmm_cdev_printf(cdev, "\t");
    }

    if (!attr->value || !attr->len) {
        vmm_cdev_printf(cdev, "\t%s;\n", attr->name);
        return;
    }

    if (attr->type == VMM_DEVICE_TREE_ATTRTYPE_STRING) {
        i   = 0;
        str = attr->value;
        vmm_cdev_printf(cdev, "\t%s = ", attr->name);

        while (i < attr->len) {
            if (i) {
                vmm_cdev_printf(cdev, ",");
            }

            vmm_cdev_printf(cdev, "\"%s\"", str);
            i += strlen(str) + 1;
            str += strlen(str) + 1;
        }

        vmm_cdev_printf(cdev, ";\n");
    } else if (
        (attr->type == VMM_DEVICE_TREE_ATTRTYPE_UINT32) || (attr->type == VMM_DEVICE_TREE_ATTRTYPE_UINT64) ||
        (attr->type == VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR) || (attr->type == VMM_DEVICE_TREE_ATTRTYPE_PHYSSIZE) ||
        (attr->type == VMM_DEVICE_TREE_ATTRTYPE_VIRTADDR) || (attr->type == VMM_DEVICE_TREE_ATTRTYPE_VIRTSIZE)) {
        vmm_cdev_printf(cdev, "\t%s = <", attr->name);

        for (i = 0; i < attr->len; i += sizeof(uint32_t)) {
            if (i > 0) {
                vmm_cdev_printf(cdev, " ");
            }

            vmm_cdev_printf(cdev, "0x%x", vmm_be32_to_cpu(((uint32_t *)attr->value)[i >> 2]));
        }

        vmm_cdev_printf(cdev, ">;\n");
    } else {
        vmm_cdev_printf(cdev, "\t%s = [", attr->name);

        for (i = 0; i < attr->len; i += sizeof(uint8_t)) {
            if (i > 0) {
                vmm_cdev_printf(cdev, " ");
            }

            vmm_cdev_printf(cdev, "0x%x", ((uint8_t *)attr->value)[i]);
        }

        vmm_cdev_printf(cdev, "];\n");
    }
}

/**
 * @brief 递归打印节点（可选是否展开属性），输出 dts 风格的节点体
 *
 * @details 先按 `indent` 输出制表符，再输出节点名；根节点（名为空串）在
 *          `indent == 0` 时输出路径分隔符。`showattr` 为 TRUE 时逐个打印本节点
 *          属性，并且"有子节点或有属性"才打开 `{`；为 FALSE 时仅在"有子节点"时
 *          打开 `{`。随后用 `vmm_device_tree_for_each_child()` 递归打印每个子节点
 *          （`indent + 1`），最后按需补一个缩进 + `}`，并以 `;\n` 收尾。
 *
 * @param[in] cdev     接收输出的字符设备
 * @param[in] node     待打印的节点（调用方需持有其引用）
 * @param[in] showattr TRUE 表示同时打印本节点的属性；FALSE 表示只打印子节点结构
 * @param[in] indent   缩进层级，每层输出一个制表符
 *
 * @note `vmm_device_tree_for_each_child()` 交给循环体的每个子节点都带一次引用，
 *       循环推进时自动释放，因此递归调用期间该引用仍然有效。
 */
static void cmd_device_tree_print_node(vmm_char_device_t *cdev, vmm_device_tree_node_t *node, bool showattr, int indent)
{
    int                          i;
    bool                         braceopen;
    struct vmm_device_tree_attr *attr;
    vmm_device_tree_node_t      *child;

    for (i = 0; i < indent; i++) {
        vmm_cdev_printf(cdev, "\t");
    }

    if (node->name[0] == '\0' && indent == 0) {
        vmm_cdev_printf(cdev, "%c", VMM_DEVICE_TREE_PATH_SEPARATOR);
    } else {
        vmm_cdev_printf(cdev, "%s", node->name);
    }

    braceopen = FALSE;

    if (showattr) {
        if (vmm_device_tree_have_child(node) || vmm_device_tree_have_attr(node)) {
            vmm_cdev_printf(cdev, " {\n");
            braceopen = TRUE;
        }

        vmm_device_tree_for_each_attr(attr, node)
        {
            cmd_device_tree_print_attribute(cdev, attr, indent);
        }
    } else {
        if (vmm_device_tree_have_child(node)) {
            vmm_cdev_printf(cdev, " {\n");
            braceopen = TRUE;
        }
    }

    vmm_device_tree_for_each_child(child, node)
    {
        cmd_device_tree_print_node(cdev, child, showattr, indent + 1);
    }

    if (braceopen) {
        for (i = 0; i < indent; i++) {
            vmm_cdev_printf(cdev, "\t");
        }

        vmm_cdev_printf(cdev, "}");
    }

    vmm_cdev_printf(cdev, ";\n");
}

/**
 * @brief 打印指定路径节点的全部属性（`device_tree attr show <node_path>`）
 *
 * @param[in] cdev 接收输出的字符设备
 * @param[in] path 节点的 Unix 风格路径（会被 `vmm_device_tree_getnode` 解析）
 * @return 成功返回 VMM_OK；节点不存在时返回 VMM_ERR_FAIL
 *
 * @note `vmm_device_tree_getnode()` 会为返回的节点增加一次引用，本函数在遍历
 *       结束后用 `vmm_device_tree_dref_node()` 释放。
 */
static int cmd_device_tree_attr_show(vmm_char_device_t *cdev, char *path)
{
    struct vmm_device_tree_attr *attr;
    vmm_device_tree_node_t      *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    vmm_device_tree_for_each_attr(attr, node)
    {
        cmd_device_tree_print_attribute(cdev, attr, 0);
    }

    vmm_device_tree_dref_node(node);

    return VMM_OK;
}

/**
 * @brief 按类型解析值参数并写入节点属性（`device_tree attr set`）
 *
 * @details 先用 `vmm_device_tree_getnode()` 定位节点，再按 `type` 字符串把
 *          `valv[0..valc-1]` 组装成属性值缓冲：
 *          `unknown` 不分配值（跳过 setattr）；`string` 用空格把所有参数拼成
 *          一个 C 串；`bytes`/`uint32` 用 `strtoul(..., 0)`，`uint64`/`physaddr`/
 *          `physsize`/`virtaddr`/`virtsize` 用 `strtoull(..., 0)`，分别按
 *          1/4/8/`sizeof(physical_addr_t)` 等单元宽度写入缓冲。
 *          最后当 `val` 非空且 `val_len > 0` 时调用
 *          `vmm_device_tree_setattr(node, name, val, val_type, val_len, FALSE)`
 *          （`value_is_be` 传 FALSE，即按大端转换主机字面量），并释放 `val`。
 *
 * @param[in] cdev  接收错误输出的字符设备
 * @param[in] path  节点路径
 * @param[in] name  属性名
 * @param[in] type  类型串：unknown|string|bytes|uint32|uint64|physaddr|physsize|
 *                  virtaddr|virtsize
 * @param[in] valc  值参数个数（由 `argc - 6` 得到）
 * @param[in] valv  值参数数组首地址（指向 `argv[6]`）
 * @return 成功返回 VMM_OK；节点不存在或类型非法返回 VMM_ERR_FAIL；
 *         否则返回 `vmm_device_tree_setattr()` 的错误码
 *
 * @note `unknown` 类型让 `val` 保持 NULL、`val_len` 为 0，因此不会调用 setattr，
 *       命令返回成功却什么都没写。属代码现状，本批仅登记不改。
 * @note `string` 分支按 "各参数长度之和 + 参数个数" 分配缓冲，拼接结果本身放得下，
 *       但随后的 `((char *)val)[val_len] = '\0'` 写下标 `val_len`，越界一个字节。
 *       属代码现状，本批仅登记不改。
 * @note `bytes`/`uint32` 等分支未检查 `vmm_malloc()` 是否返回 NULL 就直接写入，
 *       内存不足时会解引用空指针。属代码现状，本批仅登记不改。
 */
static int cmd_device_tree_attr_set(vmm_char_device_t *cdev, char *path, char *name, char *type, int valc, char **valv)
{
    int                     i, rc             = VMM_OK;
    uint32_t                val_type, val_len = 0;
    void                   *val  = NULL;
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    if (!strcmp(type, "unknown")) {
        val      = NULL;
        val_len  = 0;
        val_type = VMM_DEVICE_TREE_MAX_ATTRTYPE;
    } else if (!strcmp(type, "string")) {
        for (i = 0; i < valc; i++) {
            val_len += strlen(valv[i]);
            val_len += 1;
        }

        val = vmm_zalloc(val_len);
        strcat(val, valv[0]);

        for (i = 1; i < valc; i++) {
            strcat(val, " ");
            strcat(val, valv[i]);
        }

        ((char *)val)[val_len] = '\0';
        val_len                = strlen(val) + 1;
        val_type               = VMM_DEVICE_TREE_ATTRTYPE_STRING;
    } else if (!strcmp(type, "bytes")) {
        val_len = valc * sizeof(uint8_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((uint8_t *)val)[i] = strtoul(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_BYTEARRAY;
    } else if (!strcmp(type, "uint32")) {
        val_len = valc * sizeof(uint32_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((uint32_t *)val)[i] = strtoul(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_UINT32;
    } else if (!strcmp(type, "uint64")) {
        val_len = valc * sizeof(uint64_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((uint64_t *)val)[i] = strtoull(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_UINT64;
    } else if (!strcmp(type, "physaddr")) {
        val_len = valc * sizeof(physical_addr_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((physical_addr_t *)val)[i] = (physical_addr_t)strtoull(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR;
    } else if (!strcmp(type, "physsize")) {
        val_len = valc * sizeof(physical_size_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((physical_size_t *)val)[i] = (physical_size_t)strtoull(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_PHYSSIZE;
    } else if (!strcmp(type, "virtaddr")) {
        val_len = valc * sizeof(virtual_addr_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((virtual_addr_t *)val)[i] = (virtual_addr_t)strtoull(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_VIRTADDR;
    } else if (!strcmp(type, "virtsize")) {
        val_len = valc * sizeof(virtual_size_t);
        val     = vmm_malloc(val_len);

        for (i = 0; i < valc; i++) {
            ((virtual_size_t *)val)[i] = (virtual_size_t)strtoull(valv[i], NULL, 0);
        }

        val_type = VMM_DEVICE_TREE_ATTRTYPE_VIRTSIZE;
    } else {
        vmm_cdev_printf(cdev, "Error: Invalid attribute type %s\n", type);
        rc = VMM_ERR_FAIL;
        goto done;
    }

    if (val && (val_len > 0)) {
        rc = vmm_device_tree_setattr(node, name, val, val_type, val_len, FALSE);
        vmm_free(val);
    }

done:
    vmm_device_tree_dref_node(node);
    return rc;
}

/**
 * @brief 打印指定节点下某个属性的值（`device_tree attr get <node_path> <attr_name>`）
 *
 * @param[in] cdev 接收输出的字符设备
 * @param[in] path 节点路径
 * @param[in] name 属性名（区分大小写，`vmm_device_tree_getattr()` 用 `strcmp` 比较）
 * @return 成功返回 VMM_OK；节点或属性不存在时返回 VMM_ERR_FAIL
 *
 * @note `vmm_device_tree_dref_node()` 在打印属性之前就释放了本次 `getnode()`
 *       取得的引用；`attr` 本身没有引用计数，其有效性依赖"树中每个节点始终保留
 *       创建时的 1 次引用"这一不变式（`node del` 才会抵消那次引用）。
 */
static int cmd_device_tree_attr_get(vmm_char_device_t *cdev, char *path, char *name)
{
    struct vmm_device_tree_attr *attr;
    vmm_device_tree_node_t      *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    attr = vmm_device_tree_getattr(node, name);
    vmm_device_tree_dref_node(node);

    if (!attr) {
        vmm_cdev_printf(cdev, "Error: Unable to find attr %s\n", name);
        return VMM_ERR_FAIL;
    }

    cmd_device_tree_print_attribute(cdev, attr, 0);

    return VMM_OK;
}

/**
 * @brief 删除节点的指定属性（`device_tree attr del <node_path> <attr_name>`）
 *
 * @param[in] cdev 接收错误输出的字符设备
 * @param[in] path 节点路径
 * @param[in] name 待删除的属性名
 * @return 成功返回 VMM_OK；节点不存在返回 VMM_ERR_FAIL；
 *         否则返回 `vmm_device_tree_delattr()` 的错误码
 */
static int cmd_device_tree_attr_del(vmm_char_device_t *cdev, char *path, char *name)
{
    int                     rc;
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_delattr(node, name);
    vmm_device_tree_dref_node(node);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: Unable to delete attr %s\n", name);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 打印节点及其子节点结构，不展开属性
 *
 * @param[in] cdev 接收输出的字符设备
 * @param[in] path 节点路径
 * @return 成功返回 VMM_OK；节点不存在时返回 VMM_ERR_FAIL
 *
 * @details 对应 `device_tree node show <node_path>`，内部调用
 *          `cmd_device_tree_print_node(cdev, node, FALSE, 0)`。
 */
static int cmd_device_tree_node_show(vmm_char_device_t *cdev, char *path)
{
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    cmd_device_tree_print_node(cdev, node, FALSE, 0);
    vmm_device_tree_dref_node(node);

    return VMM_OK;
}

/**
 * @brief 完整 dump 节点（含所有层的属性）
 *
 * @details 对应 `device_tree node dump <node_path>`，与 `node show` 的差别仅在于
 *          传给 `cmd_device_tree_print_node()` 的 `showattr` 为 TRUE。
 *
 * @param[in] cdev 接收输出的字符设备
 * @param[in] path 节点路径
 * @return 成功返回 VMM_OK；节点不存在时返回 VMM_ERR_FAIL
 */
static int cmd_device_tree_node_dump(vmm_char_device_t *cdev, char *path)
{
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    cmd_device_tree_print_node(cdev, node, TRUE, 0);
    vmm_device_tree_dref_node(node);

    return VMM_OK;
}

/**
 * @brief 在指定父节点下新建子节点（`device_tree node add <node_path> <node_name>`）
 *
 * @param[in] cdev 接收错误输出的字符设备
 * @param[in] path 父节点路径
 * @param[in] name 新节点名
 * @return 成功返回 VMM_OK；父节点不存在或新节点名与已有子节点冲突时返回 VMM_ERR_FAIL
 *
 * @note `vmm_device_tree_addnode()` 用 `xref_init()` 把新节点的引用计数置为 1 后
 *       返回，该引用代表"节点挂在父节点 child_list 中"这一事实，只有
 *       `vmm_device_tree_delnode()` 才会抵消它，因此本命令不释放该引用是符合
 *       设计的。
 */
static int cmd_device_tree_node_add(vmm_char_device_t *cdev, char *path, char *name)
{
    vmm_device_tree_node_t *parent = vmm_device_tree_getnode(path);
    vmm_device_tree_node_t *node   = NULL;

    if (!parent) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    node = vmm_device_tree_addnode(parent, name);
    vmm_device_tree_dref_node(parent);

    if (!node) {
        vmm_cdev_printf(
            cdev,
            "Error: Unable to add node %s. "
            "Probably node already exist\n",
            name);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 把源节点整体拷贝为目标节点的子节点
 *        （`device_tree node copy <node_path> <node_name> <src_node_path>`）
 *
 * @param[in] cdev     接收错误输出的字符设备
 * @param[in] path     作为父节点的目标路径
 * @param[in] name     新建子节点的名字
 * @param[in] src_path 被拷贝的源节点路径
 * @return 成功返回 VMM_OK；任一路径不存在返回 VMM_ERR_FAIL；
 *         否则返回 `vmm_device_tree_copynode()` 的错误码
 *
 * @details 两个节点各持有 `getnode()` 的一次引用，`copynode` 完成后依次
 *          `dref_node()` 释放（先源节点后目标节点）。
 */
static int cmd_device_tree_node_copy(vmm_char_device_t *cdev, char *path, char *name, char *src_path)
{
    int                     rc;
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);
    vmm_device_tree_node_t *src  = vmm_device_tree_getnode(src_path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    if (!src) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", src_path);
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_copynode(node, name, src);
    vmm_device_tree_dref_node(src);
    vmm_device_tree_dref_node(node);

    return rc;
}

/**
 * @brief 递归删除节点及其所有子节点（`device_tree node del <node_path>`）
 *
 * @param[in] cdev 接收错误输出的字符设备
 * @param[in] path 待删除节点的路径
 * @return 成功返回 VMM_OK；节点不存在返回 VMM_ERR_FAIL；
 *         某个子节点删除失败时返回 `vmm_device_tree_delnode()` 的错误码
 *
 * @details `vmm_device_tree_delnode()` 会先递归删除子节点并抵消本节点"创建于
 *          树中"的那次引用，随后本函数再抵消 `getnode()` 取得的引用，两次释放
 *          恰好对应两次持有，节点因此被真正回收并从父节点的 child_list 摘除。
 */
static int cmd_device_tree_node_del(vmm_char_device_t *cdev, char *path)
{
    int                     rc;
    vmm_device_tree_node_t *node = vmm_device_tree_getnode(path);

    if (!node) {
        vmm_cdev_printf(cdev, "Error: Unable to find node at %s\n", path);
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_delnode(node);
    vmm_device_tree_dref_node(node);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: Unable to delete node at %s\n", path);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief `device_tree` 命令的分派入口
 *
 * @details 参数个数要求（含命令名本身）：`help` 为 2；`attr show`/`node show`/
 *          `node dump`/`node del` 至少 4（多余参数被忽略）；`attr get`/`attr del`/
 *          `node add` 恰好 5；`node copy` 恰好 6；`attr set` 必须大于 6，
 *          其中 argv[3]=路径、argv[4]=属性名、argv[5]=类型、argv[6] 之后为值参数
 *          （`valc = argc - 6`）。argv[1] 只接受 "attr" 与 "node" 两类，
 *          argv[2] 为对应动作；任何不匹配的组合都会打印用法并失败。
 *
 * @param[in] cdev 执行子命令并接收输出的字符设备
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组，argv[0] 为 "device_tree"
 * @return 子命令处理函数的返回值；参数不足、未知动作或 `help` 之外的用法错误
 *         返回 VMM_ERR_FAIL（`help` 返回 VMM_OK）
 */
static int cmd_device_tree_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc < 2) {
        cmd_device_tree_usage(cdev);
        return VMM_ERR_FAIL;
    } else {
        if (argc == 2) {
            if (strcmp(argv[1], "help") == 0) {
                cmd_device_tree_usage(cdev);
                return VMM_OK;
            } else {
                cmd_device_tree_usage(cdev);
                return VMM_ERR_FAIL;
            }
        } else if (argc < 4) {
            cmd_device_tree_usage(cdev);
            return VMM_ERR_FAIL;
        }
    }

    if (strcmp(argv[1], "attr") == 0) {
        if (strcmp(argv[2], "show") == 0) {
            return cmd_device_tree_attr_show(cdev, argv[3]);
        } else if ((strcmp(argv[2], "set") == 0) && (argc > 6)) {
            return cmd_device_tree_attr_set(cdev, argv[3], argv[4], argv[5], argc - 6, &argv[6]);
        } else if ((strcmp(argv[2], "get") == 0) && (argc == 5)) {
            return cmd_device_tree_attr_get(cdev, argv[3], argv[4]);
        } else if ((strcmp(argv[2], "del") == 0) && (argc == 5)) {
            return cmd_device_tree_attr_del(cdev, argv[3], argv[4]);
        }
    } else if (strcmp(argv[1], "node") == 0) {
        if (strcmp(argv[2], "show") == 0) {
            return cmd_device_tree_node_show(cdev, argv[3]);
        } else if (strcmp(argv[2], "dump") == 0) {
            return cmd_device_tree_node_dump(cdev, argv[3]);
        } else if ((strcmp(argv[2], "add") == 0) && (argc == 5)) {
            return cmd_device_tree_node_add(cdev, argv[3], argv[4]);
        } else if ((strcmp(argv[2], "copy") == 0) && (argc == 6)) {
            return cmd_device_tree_node_copy(cdev, argv[3], argv[4], argv[5]);
        } else if (strcmp(argv[2], "del") == 0) {
            return cmd_device_tree_node_del(cdev, argv[3]);
        }
    }

    cmd_device_tree_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief 注册到命令管理器的 `device_tree` 命令描述符
 *
 * @details 名称为 "device_tree"，用法回调 `cmd_device_tree_usage`，
 *          执行回调 `cmd_device_tree_exec`。
 */
static vmm_command_t cmd_device_tree = {
    .name  = "device_tree",
    .desc  = "traverse the device tree",
    .usage = cmd_device_tree_usage,
    .exec  = cmd_device_tree_exec,
};

/**
 * @brief 模块初始化：把 `device_tree` 命令注册进命令管理器
 *
 * @return `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_device_tree_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_device_tree);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_device_tree_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_device_tree);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
