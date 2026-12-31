/**
 * @file of.h
 * @brief 扁平设备树（Open Firmware）访问接口的 Linux 兼容层头文件。
 *
 * 本头文件把 Linux 的 of_* 设备树 API 映射到 Hypervisor 自身的
 * vmm_device_tree_* 实现：一部分以静态内联函数封装引用计数、父节点遍历、
 * 属性读取等常用操作，另一部分用宏把 of_property_read_*、of_parse_phandle 等
 * 直接改名转发到 vmm 后端。文件不含独立版权横幅，故本文件级注释块置于源码最前。
 */
#ifndef _LINUX_OF_H
#define _LINUX_OF_H

#include <asm/byteorder.h>
#include <asm/errno.h>
#include <linux/bitops.h>
#include <linux/errno.h>
#include <linux/mod_devicetable.h>
#include <linux/spinlock.h>
#include <linux/types.h>

typedef uint32_t phandle;

#define device_node      vmm_device_tree_node
#define property         vmm_device_tree_attr
#define MAX_PHANDLE_ARGS VMM_MAX_PHANDLE_ARGS
#define of_device_id     vmm_device_tree_nodeid
#define of_phandle_args  vmm_device_tree_phandle_args

/**
 * @brief 取回设备树节点的完整名字字符串。
 * @param[in] np 设备树节点指针。
 * @return np 非空时返回其 name 字段；np 为空时返回占位串「无节点」字面量。
 * @note 空节点并不解引用，因此对 NULL 安全；返回串指向节点内部，节点释放后失效。
 */
static inline const char *of_node_full_name(const struct device_node *np)
{
    return np ? np->name : "<no-node>";
}

/**
 * @brief 增加设备树节点的引用计数。
 * @param[in,out] node 目标节点指针，内部转交 vmm_device_tree_ref_node 完成引用登记。
 * @return 原样返回入参 node，便于在表达式中链式使用。
 * @note 引用递增的实际归属由 vmm_device_tree_ref_node 负责；node 为空时由其内部判空兜底。
 */
static inline struct device_node *of_node_get(struct device_node *node)
{
    vmm_device_tree_ref_node(node);
    return node;
}

/**
 * @brief 释放设备树节点的一个引用。
 * @param[in,out] node 目标节点指针，内部转交 vmm_device_tree_dref_node 做引用递减。
 * @note 与 of_node_get 配对使用；引用归零时由底层例程负责回收节点。本函数无返回值。
 */
static inline void of_node_put(struct device_node *node)
{
    vmm_device_tree_dref_node(node);
    return;
}

/**
 * @brief 判断设备树节点是否为根节点。
 * @param[in] node 待判断的节点指针。
 * @return node 非空且其 parent 为空时返回真；node 为空或其有父节点时返回假。
 */
static inline bool of_node_is_root(const struct device_node *node)
{
    return node && (node->parent == NULL);
}

/**
 * @brief 取得设备树节点的父节点并持有其引用。
 * @param[in] node 目标节点指针。
 * @return node 为空时返回 NULL；否则返回已调用 of_node_get 增加引用的父节点指针。
 * @note 调用方使用完毕后须以 of_node_put 释放返回的父节点引用。
 */
static inline struct device_node *of_get_parent(const struct device_node *node)
{
    struct device_node *np;

    if (!node) {
        return NULL;
    }

    np = of_node_get(node->parent);

    return np;
}

/**
 * @brief 移动到父节点，同时释放对当前节点的引用。
 * @param[in,out] node 当前节点指针，其引用会在返回前被释放。
 * @return node 为空时返回 NULL；否则返回已增加引用的父节点指针。
 * @note 典型用于向上遍历：先对 node->parent 取引用，再 put 掉 node，避免中途节点被释放。
 */
static inline struct device_node *of_get_next_parent(struct device_node *node)
{
    struct device_node *parent;

    if (!node) {
        return NULL;
    }

    parent = of_node_get(node->parent);
    of_node_put(node);

    return parent;
}

/**
 * @brief 读取指定节点某条属性的原始值指针。
 * @param[in] np 目标设备树节点指针。
 * @param[in] name 属性名字符串。
 * @param[out] lenp 可选出参，非空时写入该属性的字节长度。
 * @return 返回属性值的只读指针；属性不存在时由底层 vmm_device_tree_attrval 决定（通常为 NULL）。
 * @note 长度取自 vmm_device_tree_attrlen，与属性是否存在相互独立；lenp 为空则跳过长度回填。
 */
static inline const void *of_get_property(const struct device_node *np, const char *name, int *lenp)
{
    if (lenp) {
        *lenp = vmm_device_tree_attrlen(np, name);
    }

    return vmm_device_tree_attrval(np, name);
}

/**
 * @brief 查找节点属性，返回封装后的 property 结构指针。
 * @param[in] np 目标设备树节点指针。
 * @param[in] name 属性名字符串。
 * @param[out] lenp 可选出参，命中时写入 property 的 len 字段。
 * @return 返回 vmm_device_tree_getattr 查得的属性结构指针；未找到返回 NULL。
 * @note 仅在命中且 lenp 非空时回填长度；与 of_get_property 相比返回的是完整属性描述符而非裸值。
 */
static inline struct property *of_find_property(const struct device_node *np, const char *name, int *lenp)
{
    struct vmm_device_tree_attr *pp;

    pp = vmm_device_tree_getattr(np, name);

    if (pp && lenp) {
        *lenp = pp->len;
    }

    return pp;
}

/**
 * @brief 依据节点的 compatible 属性推导 modalias 设备匹配串。
 * @param[in] node 目标设备树节点指针。
 * @param[out] modalias 输出缓冲区，写入推导出的匹配串。
 * @param[in] len modalias 缓冲区容量，按 strlcpy 语义保证结尾零填充且不越界。
 * @return 成功返回 0；compatible 缺失或其在属性长度内未以零结尾时返回 -ENODEV。
 * @note 取 compatible 后以首个英文逗号切分：有逗号则复制逗号之后的部分，否则复制整串，
 *       即 Linux 惯例中「厂商,设备」里取出设备名。
 */
static inline int of_modalias_node(struct device_node *node, char *modalias, int len)
{
    const char *compatible, *p;
    int         cplen;

    compatible = of_get_property(node, "compatible", &cplen);

    if (!compatible || strlen(compatible) > cplen) {
        return -ENODEV;
    }

    p = strchr(compatible, ',');
    strlcpy(modalias, p ? p + 1 : compatible, len);
    return 0;
}

#define of_alias_get_id                              vmm_device_tree_alias_get_id

/* TODO: Eventually we will have of_alias_get_highest_id() */
#define of_alias_get_highest_id(str)                 (-1)

#define of_count_phandle_with_args                   vmm_device_tree_count_phandle_with_args
#define of_parse_phandle                             vmm_device_tree_parse_phandle
#define of_parse_phandle_with_args                   vmm_device_tree_parse_phandle_with_args
#define of_parse_phandle_with_fixed_args             vmm_device_tree_parse_phandle_with_fixed_args

#define of_property_read_u8                          vmm_device_tree_read_u8
#define of_property_read_u16                         vmm_device_tree_read_u16
#define of_property_read_u32                         vmm_device_tree_read_u32

#define of_property_read_u32_index(np, attr, out, i) vmm_device_tree_read_u32_atindex(np, attr, i, out)

#define of_property_read_u8_array                    vmm_device_tree_read_u8_array
#define of_property_read_u16_array                   vmm_device_tree_read_u16_array
#define of_property_read_u32_array                   vmm_device_tree_read_u32_array

#define of_property_count_strings                    vmm_device_tree_count_strings
#define of_property_read_string                      vmm_device_tree_read_string

#define for_each_child_of_node(np, child)            vmm_device_tree_for_each_child(child, np)

#define for_each_available_child_of_node(np, child)  vmm_device_tree_for_each_child(child, np)

#define of_get_child_by_name(np, name)               vmm_device_tree_get_child_by_name(np, name)

#define of_device_is_compatible(device, name)        vmm_device_tree_is_compatible(device, name)

#define of_device_is_available(device)               vmm_device_tree_is_available(device)

/**
 * @brief 统计设备树节点的直接子节点个数。
 * @param[in] np 父节点指针。
 * @return 返回遍历 for_each_child_of_node 过程中累加的计数，无子节点时为 0。
 * @note 仅计数，不获取任何子节点的引用，np 为空时遍历宏自身决定是否安全。
 */
static inline int of_get_child_count(const struct device_node *np)
{
    struct device_node *child;
    int                 num = 0;

    for_each_child_of_node(np, child) num++;

    return num;
}

#define of_match_node                                      vmm_device_tree_match_node

#define of_prop_next_u32                                   vmm_device_tree_next_u32
#define of_prop_next_string                                vmm_device_tree_next_string

#define of_property_for_each_u32(np, propname, prop, p, u) vmm_device_tree_for_each_u32(np, propname, prop, p, u)

#define of_property_for_each_string(np, propname, prop, s) vmm_device_tree_for_each_string(np, propname, prop, s)

#define of_property_match_string                           vmm_device_tree_match_string
#define of_property_read_string_index                      vmm_device_tree_string_index
#define of_find_node_by_phandle                            vmm_device_tree_find_node_by_phandle
#define irq_of_parse_and_map                               vmm_device_tree_irq_parse_map

#endif /* _LINUX_OF_H */
