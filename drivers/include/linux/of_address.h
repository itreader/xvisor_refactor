/**
 * @file linux/of_address.h
 * @brief 设备树地址资源解析的占位实现
 *
 * 本仓库未移植 `of_address` 子系统，只保留 `of_iomap()` 一个内联封装，
 * 直接借 `vmm_device_tree_regmap()` 取回按索引的寄存器映射地址。
 */

#ifndef __OF_ADDRESS_H
#define __OF_ADDRESS_H

#include <linux/of.h>

/* This is just a placeholder */

/**
 * @brief 映射设备树节点的指定 reg 资源
 *
 * 用 `vmm_device_tree_regmap()` 按索引取回该节点的寄存器映射地址并直接返回，
 * 相当于"取得已映射地址"而非自行 ioremap。
 *
 * @param[in] device 目标设备树节点
 * @param[in] index  reg 元组索引
 * @return 成功返回映射后的 IO 地址，失败返回 NULL
 */
static inline void __iomem */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
of_iomap(struct device_node *device, int index)
{
    virtual_addr_t reg_addr;
    int            ret = 0;

    if ((ret = vmm_device_tree_regmap(device, &reg_addr, index))) {
        return NULL;
    }

    return (void *)reg_addr;
}

#endif
