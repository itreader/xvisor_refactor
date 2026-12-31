/**
 * @file linux/of_device.h
 * @brief 设备树驱动匹配辅助
 *
 * 提供 `of_driver_match_device()`，用驱动的设备树匹配表对设备节点做一次
 * `vmm_device_tree_match_node()` 查询，作为 Linux platform 驱动匹配流程的
 * 最小替身。
 */

#ifndef _LINUX_OF_DEVICE_H
#define _LINUX_OF_DEVICE_H

#include <linux/of.h>
#include <linux/platform_device.h>

/**
 * @brief 按设备树 compatible 判断驱动能否接管设备
 *
 * 以驱动的 `match_table` 对设备的 `of_node` 做一次匹配查询，四元组
 * （dev、dev->of_node、drv、drv->match_table）任一为空即判为不匹配。
 *
 * @param[in] dev 待匹配设备
 * @param[in] drv 待匹配驱动
 * @return 匹配返回 1，否则返回 0（不返回负错误码）
 */
static inline int of_driver_match_device(struct device *dev, struct device_driver *drv)
{
    const struct vmm_device_tree_nodeid *match;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!dev || !dev->of_node || !drv || !drv->match_table) {
        return 0;
    }

    match = vmm_device_tree_match_node(drv->match_table, dev->of_node);

    return (match) ? 1 : 0;
}

#endif
