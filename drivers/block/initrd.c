/**
 * Copyright (c) 2015 Jean-Christophe Dubois.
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
 * @file initrd.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Anup Patel (anup@brainfault.org)
 * @brief initrd block device driver.
 */

#include <drv/initrd.h>
#include <drv/ram_backed_device.h>
#include <vmm_device_driver.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "INITRD Driver"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY INITRD_IPRIORITY
#define MODULE_INIT      initrd_driver_init
#define MODULE_EXIT      initrd_driver_exit

static struct ram_backed_device *initrd_rbd;

/**
 * @brief 销毁 INITRD 对应的 RAM 后备块设备
 *
 * @details 若全局 initrd_rbd 有效则销毁该实例并把指针清零；未创建过实例时
 *          直接返回，可安全重复调用。
 */

void initrd_ram_backed_device_destroy(void)
{
    if (initrd_rbd) {
        ram_backed_device_destroy(initrd_rbd);
        initrd_rbd = NULL;
    }
}

VMM_ERR_XPORT_SYMBOL(initrd_ram_backed_device_destroy);

/**
 * @brief 获取 INITRD 对应的 RAM 后备块设备
 *
 * @return INITRD 驱动已创建实例时返回该实例指针，否则返回 NULL
 */

struct ram_backed_device *initrd_ram_backed_device_get(void)
{
    return initrd_rbd;
}

VMM_ERR_XPORT_SYMBOL(initrd_ram_backed_device_get);

/**
 * @brief 更新设备树 /chosen 节点中 INITRD 的位置
 *
 * @details 先校验 start 小于 end 且当前尚未创建 INITRD 实例；随后取得
 *          /chosen 节点，依次写入 64 位的 initrd-start 与 initrd-end 属性。
 *          写入前两处失败会在释放节点引用后返回对应错误码。
 *
 * @param[in] start INITRD 起始物理地址
 * @param[in] end INITRD 结束物理地址（不含）
 *
 * @return VMM_OK 表示更新成功；VMM_ERR_INVALID 表示区间非法；VMM_ERR_BUSY
 *         表示 INITRD 实例已存在；VMM_ERR_NODEV 表示缺少 /chosen 节点；
 *         其他为设置属性返回的错误码
 *
 * @note 该接口只在 INITRD 驱动初始化前有效，之后再调用会因实例已存在而
 *       返回 VMM_ERR_BUSY。
 */

int initrd_device_tree_update(uint64_t start, uint64_t end)
{
    int                     rc = VMM_OK;
    vmm_device_tree_node_t *node;

    /* Sanity checks */
    if (start >= end) {
        return VMM_ERR_INVALID;
    }

    if (initrd_rbd) {
        return VMM_ERR_BUSY;
    }

    /* There should be a /chosen node */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node) {
        return VMM_ERR_NODEV;
    }

    /* Update start attribute in /chosen node */
    rc = vmm_device_tree_setattr(node, INITRD_START_ATTR2_NAME, &start, VMM_DEVICE_TREE_ATTRTYPE_UINT64, sizeof(start), FALSE);

    if (rc) {
        goto done;
    }

    /* Update end attribute in /chosen node */
    rc = vmm_device_tree_setattr(node, INITRD_END_ATTR2_NAME, &end, VMM_DEVICE_TREE_ATTRTYPE_UINT64, sizeof(end), FALSE);

    if (rc) {
        goto done;
    }

done:
    vmm_device_tree_dref_node(node);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(initrd_device_tree_update);

/**
 * @brief INITRD 驱动初始化
 *
 * @details 从 /chosen 节点读取 initrd 起止地址：优先使用
 *          linux,initrd-start/linux,initrd-end，取不到时回退到
 *          initrd-start/initrd-end；校验 end 大于 start 后，以起止区间创建
 *          名为 initrd 的 RAM 后备块设备（ignore_overlap 为真，只保留其中
 *          空闲的页帧），并打印区间信息。
 *
 * @return 恒为 VMM_OK
 *
 * @note 缺少 /chosen、缺少属性、区间非法或创建设备失败时只打印错误并跳转到
 *       错误标签，模块初始化仍返回成功，属代码现状，本批仅登记不改。
 */

static int __init initrd_driver_init(void)
{
    vmm_device_tree_node_t *node;
    uint64_t                initrd_start, initrd_end;

    /* There should be a /chosen node */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node) {
        vmm_printf("initrd: No chosen node\n");
        return VMM_ERR_NODEV;
    }

    /* Is there a start attribute */
    if (vmm_device_tree_read_u64(node, INITRD_START_ATTR_NAME, &initrd_start) != VMM_OK) {
        if (vmm_device_tree_read_u64(node, INITRD_START_ATTR2_NAME, &initrd_start) != VMM_OK) {
            vmm_printf("initrd: %s/%s attribute not found\n", INITRD_START_ATTR_NAME, INITRD_START_ATTR2_NAME);
            goto error;
        }
    }

    /* If so is there also a end attribte */
    if (vmm_device_tree_read_u64(node, INITRD_END_ATTR_NAME, &initrd_end) != VMM_OK) {
        if (vmm_device_tree_read_u64(node, INITRD_END_ATTR2_NAME, &initrd_end) != VMM_OK) {
            vmm_printf("initrd: %s/%s attribute not found\n", INITRD_END_ATTR_NAME, INITRD_END_ATTR2_NAME);
            goto error;
        }
    }

    /* Let's do a little bit os sanity check */
    if (initrd_end <= initrd_start) {
        vmm_printf("initrd: error: initrd_start > initrd_end\n");
        goto error;
    }

    /* OK, we know where the initrd device is located */
    if ((initrd_rbd = ram_backed_device_create("initrd", (physical_addr_t)initrd_start, (physical_size_t)(initrd_end - initrd_start), true)) ==
        NULL) {
        vmm_printf("initrd: ram_backed_device_create() failed\n");
        goto error;
    }

    vmm_printf("initrd: RBD created at 0x%" PRIx64 " - 0x%" PRIx64 "\n", initrd_start, initrd_end);

error:
    vmm_device_tree_dref_node(node);

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit initrd_driver_exit(void)
{
    initrd_ram_backed_device_destroy();
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
