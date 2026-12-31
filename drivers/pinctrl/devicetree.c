/**
 * @file drivers/pinctrl/devicetree.c
 * @brief 中文简要说明
 */
/*
 * Device tree integration for the pin control subsystem
 *
 * Copyright (C) 2012 NVIDIA CORPORATION. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file devicetree.c
 * @brief pin control 子系统的设备树（Device Tree）适配层
 *
 * 本文件把设备树里的 pinctrl 节点翻译成 pin control 内部的映射表（pinctrl_map）：
 * - 遍历设备节点的 pinctrl-N 属性与 pinctrl-names 属性，为每个状态收集映射表片段；
 * - 沿父节点向上查找配置节点真正属于哪个 pin controller，再调用该控制器
 *   pctlops 里的 dt_node_to_map 回调生成具体映射项；
 * - 生成的每个映射表片段都会挂到 struct pinctrl 的 dt_maps 链表上，
 *   出错或释放时统一走 dt_free_map() 与 pinctrl_unregister_map()；
 * - 没有 pctldev 的空状态用 PIN_MAP_TYPE_DUMMY_STATE 占位；
 * - 另提供 pinctrl_count_index_with_args()、pinctrl_parse_index_with_args()
 *   供具体控制器解析带 \#pinctrl-cells 的索引数组。
 *
 * @note Xvisor 移植时把若干 kasprintf() 与除法替换成了固定 64 字节缓冲加
 *       vmm_snprintf()、udiv32()，原始内核分支被 \#if 0 保留；属代码现状，本批仅登记不改。
 */

#include <linux/device.h>
#include <linux/of.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/slab.h>

#include "core.h"
#include "devicetree.h"

/**
 * @struct pinctrl_device_tree_map
 * @brief 从设备树解析出来的一段映射表
 *
 * - node：挂进 struct pinctrl 的 dt_maps 链表的链表节点
 * - pctldev：分配并负责释放这段映射表的 pin controller，dummy 状态时为 NULL
 * - map：映射表条目数组首地址
 * - num_maps：映射表条目数量
 */
struct pinctrl_device_tree_map {
    list_head_t         node;
    pinctrl_device_t   *pctldev;
    struct pinctrl_map *map;
    unsigned            num_maps;
};

/**
 * @brief 释放一段由设备树解析生成的映射表
 *
 * 具体控制器若提供了 dt_free_map 回调就交给它释放（映射表里可能夹带控制器
 * 自己分配的配置数组）；pctldev 为 NULL 时对应的是 PIN_MAP_TYPE_DUMMY_STATE
 * 条目，它没有归属控制器，直接 kfree() 整个表。
 *
 * @param[in] pctldev   分配该映射表的 pin controller，可以为 NULL
 * @param[in] map       待释放的映射表数组
 * @param[in] num_maps  映射表条目数量
 */
static void dt_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    if (pctldev) {
        const struct pinctrl_ops *ops = pctldev->desc->pctlops;

        if (ops->dt_free_map) {
            ops->dt_free_map(pctldev, map, num_maps);
        }
    } else {
        /* There is no pctldev for PIN_MAP_TYPE_DUMMY_STATE */
        kfree(map);
    }
}

/**
 * @brief 丢弃某个 pinctrl 实例的全部设备树映射表
 *
 * 逐个遍历 p 的 dt_maps 链表：先把自己登记进全局映射表的条目注销，
 * 再摘出链表节点、按归属控制器释放映射数组，最后释放 pinctrl_device_tree_map
 * 自身；循环结束后放回设备节点引用计数一次。
 * 解析中途失败与 pinctrl_put() 都走这里，因此允许在残缺状态下调用。
 *
 * @param[in] p 目标 pinctrl 实例
 *
 * @note dt_maps 为空时也会执行一次 of_node_put()，引用计数完全依赖
 *       pinctrl_device_tree_to_map() 成功取得过该引用；属代码现状，本批仅登记不改。
 */
void pinctrl_device_tree_free_maps(struct pinctrl *p)
{
    struct pinctrl_device_tree_map *dt_map, *n1;

    list_for_each_entry_safe(dt_map, n1, &p->dt_maps, node)
    {
        pinctrl_unregister_map(dt_map->map);
        list_del(&dt_map->node);
        dt_free_map(dt_map->pctldev, dt_map->map, dt_map->num_maps);
        kfree(dt_map);
    }

    of_node_put(p->dev->of_node);
}

/**
 * @brief 填好映射表公共字段并登记，登记失败则立即释放
 *
 * 先给每个条目补上设备名、状态名与控制器设备名（这些字符串都借用别人的，
 * 不做复制），随后分配一个 pinctrl_device_tree_map 挂进 p 的 dt_maps 链表，
 * 最后调用 pinctrl_register_map() 把这段表登记进全局映射表。
 * 只有分配链表节点失败时才在本函数内直接 dt_free_map()；登记失败时节点已挂上
 * 链表，映射表留待调用方通过 pinctrl_device_tree_free_maps() 统一回收。
 *
 * @param[in] p         目标 pinctrl 实例
 * @param[in] statename 状态名字符串
 * @param[in] pctldev   生成这段映射表的控制器，dummy 状态传 NULL
 * @param[in] map       映射表数组
 * @param[in] num_maps  映射表条目数量
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM，登记失败返回 pinctrl_register_map() 的错误码
 */
static int dt_remember_or_free_map(struct pinctrl *p, const char *statename, pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    int                             i;
    struct pinctrl_device_tree_map *dt_map;

    /* Initialize common mapping table entry fields */
    for (i = 0; i < num_maps; i++) {
        map[i].dev_name = dev_name(p->dev);
        map[i].name     = statename;

        if (pctldev) {
            map[i].ctrl_dev_name = dev_name(pctldev->dev);
        }
    }

    /* Remember the converted mapping table entries */
    dt_map = kzalloc(sizeof(*dt_map), GFP_KERNEL);

    if (!dt_map) {
        dt_free_map(pctldev, map, num_maps);
        return -ENOMEM;
    }

    dt_map->pctldev  = pctldev;
    dt_map->map      = map;
    dt_map->num_maps = num_maps;
    list_add_tail(&dt_map->node, &p->dt_maps);

    return pinctrl_register_map(map, num_maps, false);
}

/**
 * @brief 按设备节点查找对应的 pin controller
 *
 * 仅是对 get_pinctrl_dev_from_of_node() 的一层薄封装，供驱动与子系统外部使用。
 *
 * @param[in] np 设备树节点
 *
 * @return 找到则返回对应的 pinctrl_device_t 指针，否则返回 NULL
 */
pinctrl_device_t *of_pinctrl_get(struct device_node *np)
{
    return get_pinctrl_dev_from_of_node(np);
}

/**
 * @brief 解析单个 pin 配置节点并生成一段映射表
 *
 * 分两步：
 * 1. 从配置节点开始逐级向上取父节点，用 of_node 反查已注册的 pin controller，
 *    找到即停。hog 场景（配置节点就是控制器自己的节点）直接用传入的 hog_pctldev；
 *    一路找到根仍未匹配时返回 -EPROBE_DEFER，让设备核心稍后重试。
 * 2. 拿到控制器后检查它是否提供 dt_node_to_map 回调，有则调用它把设备树子节点
 *    翻译成映射表，再交给 dt_remember_or_free_map() 登记。
 *
 * @param[in] p            目标 pinctrl 实例
 * @param[in] hog_pctldev  为 hog 生成映射时的控制器，普通状态传 NULL
 * @param[in] statename    写入映射表条目的状态名
 * @param[in] np_config    待解析的 pin 配置节点
 *
 * @return 成功返回 0，控制器未实现解析回调返回 -ENODEV，控制器尚未注册返回
 *         -EPROBE_DEFER，其余为具体错误码
 */
static int dt_to_map_one_config(struct pinctrl *p, pinctrl_device_t *hog_pctldev, const char *statename, struct device_node *np_config)
{
    pinctrl_device_t         *pctldev = NULL;
    struct device_node       *np_pctldev;
    const struct pinctrl_ops *ops;
    int                       ret;
    struct pinctrl_map       *map;
    unsigned                  num_maps;

    /* Find the pin controller containing np_config */
    np_pctldev = of_node_get(np_config);

    for (;;) {
        np_pctldev = of_get_next_parent(np_pctldev);

        if (!np_pctldev || of_node_is_root(np_pctldev)) {
            dev_info(p->dev, "could not find pctldev for node %pOF, deferring probe\n", np_config);
            of_node_put(np_pctldev);
            /* OK let's just assume this will appear later then */
            return -EPROBE_DEFER;
        }

        /* If we're creating a hog we can use the passed pctldev */
        if (hog_pctldev && (np_pctldev == p->dev->of_node)) {
            pctldev = hog_pctldev;
            break;
        }

        pctldev = get_pinctrl_dev_from_of_node(np_pctldev);

        if (pctldev) {
            break;
        }

        /* Do not defer probing of hogs (circular loop) */
        if (np_pctldev == p->dev->of_node) {
            of_node_put(np_pctldev);
            return -ENODEV;
        }
    }

    of_node_put(np_pctldev);

    /*
     * Call pinctrl driver to parse device tree node, and
     * generate mapping table entries
     */
    ops = pctldev->desc->pctlops;

    if (!ops->dt_node_to_map) {
        dev_err(p->dev, "pctldev %s doesn't support DT\n", dev_name(pctldev->dev));
        return -ENODEV;
    }

    ret = ops->dt_node_to_map(pctldev, np_config, &map, &num_maps);

    if (ret < 0) {
        return ret;
    }

    /* Stash the mapping table chunk away for later use */
    return dt_remember_or_free_map(p, statename, pctldev, map, num_maps);
}

/**
 * @brief 为设备树里没有给出任何配置的状态生成一个占位映射条目
 *
 * 分配单个 pinctrl_map，类型置为 PIN_MAP_TYPE_DUMMY_STATE，其余字段由
 * dt_remember_or_free_map() 补齐；这类条目没有归属控制器，所以 pctldev 传 NULL。
 *
 * @param[in] p         目标 pinctrl 实例
 * @param[in] statename 状态名字符串
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */
static int dt_remember_dummy_state(struct pinctrl *p, const char *statename)
{
    struct pinctrl_map *map;

    map = kzalloc(sizeof(*map), GFP_KERNEL);

    if (!map) {
        return -ENOMEM;
    }

    /* There is no pctldev for PIN_MAP_TYPE_DUMMY_STATE */
    map->type = PIN_MAP_TYPE_DUMMY_STATE;

    return dt_remember_or_free_map(p, statename, NULL, map, 1);
}

/**
 * @brief 判断某个 pin controller 的设备节点上是否存在 hog 配置
 *
 * 判据很简单：节点的 pinctrl-0 属性存在即认为有 hog。不读属性长度，
 * 因此一个空值的 pinctrl-0 属性同样会被判为「有 hog」。
 *
 * @param[in] pctldev 待检查的 pin controller
 *
 * @return 存在返回 true，节点缺失或属性不存在返回 false
 *
 * @note size 取得后未被使用；prop 用三元表达式转成布尔。属代码现状，本批仅登记不改。
 */
bool pinctrl_device_tree_has_hogs(pinctrl_device_t *pctldev)
{
    struct device_node *np;
    struct property    *prop;
    int                 size;

    np = pctldev->dev->of_node;

    if (!np) {
        return false;
    }

    prop = of_find_property(np, "pinctrl-0", &size);

    return prop ? true : false;
}

/**
 * @brief 把设备节点的 pinctrl 属性整体转换为映射表
 *
 * 从 state 等于 0 开始递增，逐个查找名为 pinctrl-数字 的属性：
 * - 属性名先由 pinctrl-names 同下标项给出；没有 pinctrl-names 或下标越界时，
 *   直接指向属性名里 pinctrl- 之后的数字部分，省掉一次动态分配；
 * - 属性值是一串大端 phandle，逐个查回配置节点并调用 dt_to_map_one_config() 解析；
 * - 属性长度为 0 时补一个 dummy 状态条目，保证该状态仍然存在。
 * 首个属性就找不到时返回 -ENODEV；中途任何一步失败都先调用
 * pinctrl_device_tree_free_maps() 回滚已登记的全部映射表再返回错误。
 *
 * @param[in] p       目标 pinctrl 实例，其设备必须带 of_node
 * @param[in] pctldev 生成 hog 时使用的控制器，可为 NULL
 *
 * @return 成功返回 0，设备节点无 of_node 返回 0，无 pinctrl-0 属性返回 -ENODEV，
 *         其余为 phandle 无效或解析失败的错误码
 *
 * @note 循环没有上界，靠属性缺失终止；propname 缓冲区固定 64 字节并在分配失败时
 *       直接 BUG()；原始 of_have_populated_dt() 调试打印被 \#if 0 屏蔽。
 *       属代码现状，本批仅登记不改。
 */
int pinctrl_device_tree_to_map(struct pinctrl *p, pinctrl_device_t *pctldev)
{
    struct device_node *np = p->dev->of_node;
    int                 state, ret;
    char               *propname;
    struct property    *prop;
    const char         *statename;
    const __be32       *list;
    int                 size, config;
    phandle             phandle;
    struct device_node *np_config;

    /* CONFIG_OF enabled, p->dev not instantiated from DT */
    if (!np) {
#if 0

        if (of_have_populated_dt())
            dev_dbg(p->dev,
                    "no of_node; not parsing pinctrl DT\n");

#endif
        return 0;
    }

    /* We may store pointers to property names within the node */
    of_node_get(np);

    /* For each defined state ID */
    for (state = 0;; state++) {
        /* Retrieve the pinctrl-* property */
#if 0
        propname = kasprintf(GFP_KERNEL, "pinctrl-%d", state);
#else
        propname = vmm_zalloc(64);

        if (!propname) {
            BUG();
        }

        vmm_snprintf(propname, 64, "pinctrl-%d", state);
#endif
        prop = of_find_property(np, propname, &size);
        kfree(propname);

        if (!prop) {
            if (state == 0) {
                of_node_put(np);
                return -ENODEV;
            }

            break;
        }

        list = prop->value;
        size /= sizeof(*list);

        /* Determine whether pinctrl-names property names the state */
        ret = of_property_read_string_index(np, "pinctrl-names", state, &statename);

        /*
         * If not, statename is just the integer state ID. But rather
         * than dynamically allocate it and have to free it later,
         * just point part way into the property name for the string.
         */
        if (ret < 0) {
            /* strlen("pinctrl-") == 8 */
            statename = prop->name + 8;
        }

        /* For every referenced pin configuration node in it */
        for (config = 0; config < size; config++) {
            phandle   = be32_to_cpup(list++);

            /* Look up the pin configuration node */
            np_config = of_find_node_by_phandle(phandle);

            if (!np_config) {
                dev_err(p->dev, "prop %s index %i invalid phandle\n", prop->name, config);
                ret = -EINVAL;
                goto err;
            }

            /* Parse the node */
            ret = dt_to_map_one_config(p, pctldev, statename, np_config);
            of_node_put(np_config);

            if (ret < 0) {
                goto err;
            }
        }

        /* No entries in DT? Generate a dummy state table entry */
        if (!size) {
            ret = dt_remember_dummy_state(p, statename);

            if (ret < 0) {
                goto err;
            }
        }
    }

    return 0;

err:
    pinctrl_device_tree_free_maps(p);
    return ret;
}

/**
 * @brief 读取 pin controller 的 \#pinctrl-cells 单元数
 *
 * 按 pinctrl 绑定约定，该属性挂在控制器节点上，因此相对配置节点而言通常位于
 * 父节点或祖父节点：先在父节点查，查不到再到祖父节点查，两处都没有则视为失败。
 *
 * @param[in] np 配置节点（其父或祖父上带 \#pinctrl-cells）
 *
 * @return 成功返回单元数，两处都读不到返回 -ENOENT
 *
 * @note 未判 np->parent 与 np->parent->parent 是否为空，顶层节点会让被调方解引用
 *       NULL。属代码现状，本批仅登记不改。
 */
static int pinctrl_find_cells_size(const struct device_node *np)
{
    const char *cells_name = "#pinctrl-cells";
    int         cells_size, error;

#if 0
    error = of_property_read_u32(np->parent, cells_name, &cells_size);
#else
    error = of_property_read_u32(np->parent, cells_name, (uint32_t *)&cells_size);
#endif

    if (error) {
#if 0
        error = of_property_read_u32(np->parent->parent,
                                     cells_name, &cells_size);
#else
        error = of_property_read_u32(np->parent->parent, cells_name, (uint32_t *)&cells_size);
#endif

        if (error) {
            return -ENOENT;
        }
    }

    return cells_size;
}

/**
 * @brief 取出 pinctrl 列表属性并算出每项的单元数与项数
 *
 * np 一般就是单个 pinctrl 条目所在的节点。先按属性名拿到 32 位大端数组，
 * 再取该控制器的 \#pinctrl-cells；每项由「控制器内下标」加 nr_cells 个参数组成，
 * 所以项数等于总字长除以（nr_cells 加 1）。两个出参在进入时先清零。
 *
 * @param[in]  np          带该属性的设备节点
 * @param[in]  list_name   属性名
 * @param[out] list        返回数组首地址
 * @param[out] cells_size  返回每项的参数单元数
 * @param[out] nr_elements 返回项数
 *
 * @return 成功返回 0，属性不存在或单元数不可得返回 -ENOENT
 */
static int pinctrl_get_list_and_count(const struct device_node *np, const char *list_name, const __be32 **list, int *cells_size, int *nr_elements)
{
    int size;

    *cells_size  = 0;
    *nr_elements = 0;

    *list        = of_get_property(np, list_name, &size);

    if (!*list) {
        return -ENOENT;
    }

    *cells_size = pinctrl_find_cells_size(np);

    if (*cells_size < 0) {
        return -ENOENT;
    }

    /* First element is always the index within the pinctrl device */
#if 0
    *nr_elements = (size / sizeof(**list)) / (*cells_size + 1);
#else
    *nr_elements = udiv32(udiv32(size, sizeof(**list)), (*cells_size + 1));
#endif

    return 0;
}

/**
 * @brief 统计一个 pinctrl 条目里的元素个数
 *
 * @param[in] np        带该属性的设备节点
 * @param[in] list_name 属性名
 *
 * @return 成功返回该项数（pinctrl_get_list_and_count() 的 nr_elements），
 *         属性缺失或单元数不可得返回 -ENOENT
 *
 * @note 注意返回的是项数而不是总字长；设备节点始终是父侧的 pin controller 节点。
 */
int pinctrl_count_index_with_args(const struct device_node *np, const char *list_name)
{
    const __be32 *list;
    int           size, nr_cells, error;

    error = pinctrl_get_list_and_count(np, list_name, &list, &nr_cells, &size);

    if (error) {
        return error;
    }

    return size;
}

EXPORT_SYMBOL_GPL(pinctrl_count_index_with_args);

/**
 * @brief 把列表里第 index 项拷贝成 of_phandle_args 结构
 *
 * 先整体清零出参，填入节点指针与参数个数（nr_cells 加 1，其中第 0 个是控制器内下标），
 * 再做越界检查——因此失败时这两个字段仍已被写入；未越界则把该项的每个字按大端转成本地序。
 *
 * @param[in]  np       列表所属的设备节点
 * @param[in]  list     32 位大端数组首地址
 * @param[in]  index    要取哪一项
 * @param[in]  nr_cells 每项的参数单元数
 * @param[in]  nr_elem  列表总项数
 * @param[out] out_args 返回的参数集合
 *
 * @return 成功返回 0，index 不小于 nr_elem 返回 -EINVAL
 */
static int pinctrl_copy_args(const struct device_node *np, const __be32 *list, int index, int nr_cells, int nr_elem, struct of_phandle_args *out_args)
{
    int i;

    memset(out_args, 0, sizeof(*out_args));
    out_args->np         = (struct device_node *)np;
    out_args->args_count = nr_cells + 1;

    if (index >= nr_elem) {
        return -EINVAL;
    }

    list += index * (nr_cells + 1);

    for (i = 0; i < nr_cells + 1; i++) {
        out_args->args[i] = be32_to_cpup(list++);
    }

    return 0;
}

/**
 * @brief 按列表下标取出对应的 pinctrl 参数
 *
 * 先由 pinctrl_get_list_and_count() 拿到数组、单元数与项数，再交给
 * pinctrl_copy_args() 填好出参。注意单元数为 0 时直接当作没有参数返回 0，
 * 出参不会被填写。设备节点始终是父侧的 pin controller 节点。
 *
 * @param[in]  np        带该属性的设备节点
 * @param[in]  list_name 属性名
 * @param[in]  index     要取列表中的哪一项
 * @param[out] out_args  返回该项：控制器内下标加若干参数单元
 *
 * @return 成功或无参数返回 0，属性缺失返回 -ENOENT，下标越界返回 -EINVAL
 */
int pinctrl_parse_index_with_args(const struct device_node *np, const char *list_name, int index, struct of_phandle_args *out_args)
{
    const __be32 *list;
    int           nr_elem, nr_cells, error;

    error = pinctrl_get_list_and_count(np, list_name, &list, &nr_cells, &nr_elem);

    if (error || !nr_cells) {
        return error;
    }

    error = pinctrl_copy_args(np, list, index, nr_cells, nr_elem, out_args);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (error) {
        return error;
    }

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_parse_index_with_args);
