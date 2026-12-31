/**
 * @file drivers/pinctrl/mvebu/pinctrl-mvebu.c
 * @brief 中文简要说明
 */
/*
 * Marvell MVEBU pinctrl core driver
 *
 * Authors: Sebastian Hesselbarth <sebastian.hesselbarth@gmail.com>
 *          Thomas Petazzoni <thomas.petazzoni@free-electrons.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

/**
 * @file pinctrl-mvebu.c
 * @author Sebastian Hesselbarth (sebastian.hesselbarth@gmail.com)
 * @author Thomas Petazzoni (thomas.petazzoni@free-electrons.com)
 * @brief Marvell mvebu 系列 SoC 引脚控制通用框架
 *
 * @details 本文件是与具体 SoC 无关的通用层。SoC 侧驱动只需提供
 *          `mvebu_mpp_ctrl` 控制项表、`mvebu_mpp_mode` 模式表以及可选的
 *          GPIO 范围表，剩下的组装工作由本文件完成，把上述表转成
 *          pin controller 框架所需的功能表与分组表。主要内容包括：
 *
 *          - MPP 控制项抽象：`struct mvebu_pinctrl_group` 把一个 MPP 控制项
 *            对应成一个引脚组，组的读写通过控制项的 `mpp_get` 与 `mpp_set`
 *            回调完成。通用回调有两套：直接 MMIO 读写的
 *            `mvebu_mmio_mpp_ctrl_get()` 与 `mvebu_mmio_mpp_ctrl_set()`，
 *            以及基于 regmap 的 `mvebu_regmap_mpp_ctrl_get()` 与
 *            `mvebu_regmap_mpp_ctrl_set()`；两者用 `struct mvebu_mpp_ctrl_data`
 *            这个联合体区分直址基址与 regmap 映射两种后端。
 *          - 寄存器布局：每个 32 位寄存器容纳 `MVEBU_MPPS_PER_REG`（8）个 MPP
 *            域，每个域宽 `MVEBU_MPP_BITS`（4）位，取值掩码为
 *            `MVEBU_MPP_MASK`。由引脚号 `pid` 推出所在寄存器的字节偏移
 *            `off`（商乘 4）与域内位偏移 `shift`（余数乘 4），再执行读改写。
 *          - 功能与分组建表：`mvebu_pinctrl_build_functions()` 遍历所有组的
 *            设定项，按设定名去重生成函数表，再把组名挂到相应函数名下。
 *          - 设备树解析：`mvebu_pinctrl_device_tree_node_to_map()` 读取
 *            `marvell,function` 与 `marvell,pins` 两个字符串属性，逐组生成
 *            `PIN_MAP_TYPE_MUX_GROUP` 映射。
 *          - 变体匹配：实例的 `variant` 掩码与每条设定项的 `variant` 按位与，
 *            用于把同一 SoC 的多个修订版本合并进一个驱动并裁剪不可用功能。
 *          - 探针入口：`mvebu_pinctrl_probe()` 完成计数、建组、挂模式、建函数
 *            与注册；`mvebu_pinctrl_simple_mmio_probe()` 和
 *            `mvebu_pinctrl_simple_regmap_probe()` 先填好控制项私有数据，
 *            再转调前者。
 *
 * @note 本文件多处把 Linux 原始写法留在零恒假预处理分支里，实际生效分支改用
 *       Xvisor 的 platform_device 指针直接充当设备句柄；另外本文件顶部另定义的
 *       `MPPS_PER_REG`、`MPP_BITS`、`MPP_MASK` 三个宏从未被引用，代码使用的是
 *       头文件里带 MVEBU 前缀的同值宏。属代码现状，本批仅登记不改。
 */

#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#include "pinctrl-mvebu.h"

#define MPPS_PER_REG 8
#define MPP_BITS     4
#define MPP_MASK     0xf

struct mvebu_pinctrl_function {
    const char  *name;
    const char **groups;
    unsigned     num_groups;
};

struct mvebu_pinctrl_group {
    const char                    *name;
    const struct mvebu_mpp_ctrl   *ctrl;
    struct mvebu_mpp_ctrl_data    *data;
    struct mvebu_mpp_ctrl_setting *settings;
    unsigned                       num_settings;
    unsigned                       gid;
    unsigned                      *pins;
    unsigned                       npins;
};

struct mvebu_pinctrl {
    struct device                 *dev;
    pinctrl_device_t              *pctldev;
    struct pinctrl_desc            desc;
    struct mvebu_pinctrl_group    *groups;
    unsigned                       num_groups;
    struct mvebu_pinctrl_function *functions;
    unsigned                       num_functions;
    uint8_t                        variant;
};

/**
 * @brief 以直接 MMIO 方式读取指定引脚的 MPP 域当前取值
 *
 * @details 先按"每个寄存器 8 个 MPP、每个 MPP 占 4 位"的布局算出所在 32 位
 *          寄存器的字节偏移 `off`（`pid` 除以 8 的商再乘 4）与该域在寄存器内的
 *          位偏移 `shift`（`pid` 除以 8 的余数再乘 4），随后用 `readl()` 取出
 *          整个寄存器，右移 `shift` 位并按 `MVEBU_MPP_MASK` 截断，得到 4 位的
 *          MPP 设定值。只适用于直址后端，即私有数据里 `base` 成员有效的情形。
 *
 * @param[in]  data   MPP 控制项私有数据，本函数使用其 `base` 寄存器基址
 * @param[in]  pid    引脚（MPP）编号，用于定位寄存器与位域
 * @param[out] config 存放读回的 MPP 设定值，仅低 4 位有意义
 * @return 恒返回 0
 */
int mvebu_mmio_mpp_ctrl_get(struct mvebu_mpp_ctrl_data *data, uint32_t pid, uint64_t *config)
{
    unsigned off   = (pid / MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = (pid % MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;

    *config        = (readl(data->base + off) >> shift) & MVEBU_MPP_MASK;

    return 0;
}

/**
 * @brief 以直接 MMIO 方式写入指定引脚的 MPP 域（读改写）
 *
 * @details 定位方法与 `mvebu_mmio_mpp_ctrl_get()` 完全一致：由 `pid` 得到寄存器
 *          字节偏移 `off` 与域内位偏移 `shift`。随后 `readl()` 读回原值，用
 *          「掩码左移 `shift` 位后取反」把目标 4 位域清零，再把 `config`
 *          左移 `shift` 位或进去，最后 `writel()` 写回同一个寄存器，
 *          从而保留同一寄存器内其余 MPP 域不变。
 *
 * @param[in] data   MPP 控制项私有数据，本函数使用其 `base` 寄存器基址
 * @param[in] pid    引脚（MPP）编号，用于定位寄存器与位域
 * @param[in] config 要写入的 MPP 设定值，写入前左移到目标位域
 * @return 恒返回 0
 *
 * @note 写入的 `config` 未按 4 位掩码裁剪，调用方若给出超出 0 到 15 的值，
 *       左移后会污染同一寄存器内的相邻 MPP 域；中间变量 `reg` 声明为 64 位
 *       而硬件寄存器只有 32 位，其高 32 位恒为零；这趟读改写全程不加任何锁，
 *       与共享同一寄存器的其它 MPP 写入并发时会互相覆盖。
 *       属代码现状，本批仅登记不改。
 */
int mvebu_mmio_mpp_ctrl_set(struct mvebu_mpp_ctrl_data *data, uint32_t pid, uint64_t config)
{
    unsigned off   = (pid / MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = (pid % MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    uint64_t reg;

    reg = readl(data->base + off) & ~(MVEBU_MPP_MASK << shift);
    writel(reg | (config << shift), data->base + off);

    return 0;
}

/**
 * @brief 按引脚编号查找覆盖该编号的引脚组
 *
 * @details 线性扫描实例的分组表，把每个组看成一段连续引脚号：区间下界是组
 *          `pins` 数组的首元素，上界是首元素加上 `npins`。落在半开区间内的
 *          第一个组即为结果。
 *
 * @param[in] pctl 已经建好分组表的 mvebu pinctrl 实例
 * @param[in] pid  待查找的引脚编号
 * @return 命中时返回该引脚组的指针；没有任何组覆盖该编号时返回空指针
 */
static struct mvebu_pinctrl_group *mvebu_pinctrl_find_group_by_pid(struct mvebu_pinctrl *pctl, unsigned pid)
{
    unsigned n;

    for (n = 0; n < pctl->num_groups; n++) {
        if (pid >= pctl->groups[n].pins[0] && pid < pctl->groups[n].pins[0] + pctl->groups[n].npins) {
            return &pctl->groups[n];
        }
    }

    return NULL;
}

/**
 * @brief 按组名查找引脚组
 *
 * @details 线性扫描分组表，用 `strcmp()` 逐一比较组名，返回首个完全相等的组。
 *          组名在整个实例内唯一：具名控制项用控制项自带的名字，无名控制项在
 *          探测阶段被逐个拆成单引脚组并命名为 `mpp` 加引脚号。
 *
 * @param[in] pctl 已经建好分组表的 mvebu pinctrl 实例
 * @param[in] name 待查找的组名字符串
 * @return 命中时返回该引脚组的指针；未找到时返回空指针
 */
static struct mvebu_pinctrl_group *mvebu_pinctrl_find_group_by_name(struct mvebu_pinctrl *pctl, const char *name)
{
    unsigned n;

    for (n = 0; n < pctl->num_groups; n++) {
        if (strcmp(name, pctl->groups[n].name) == 0) {
            return &pctl->groups[n];
        }
    }

    return NULL;
}

/**
 * @brief 按寄存器取值在组内查找对应的 MPP 设定项
 *
 * @details 遍历该组的全部设定项，比较 `config` 与设定项的 `val` 字段；取值相等
 *          后还要通过变体过滤——实例的变体掩码为 0 表示不做裁剪，直接命中；
 *          否则要求该设定项的 `variant` 与实例变体按位与的结果非零，才认为它在
 *          当前 SoC 修订版本上可用。
 *
 * @param[in] pctl   提供变体掩码的 mvebu pinctrl 实例
 * @param[in] grp    待搜索的引脚组
 * @param[in] config 从硬件读回的 MPP 取值
 * @return 命中时返回该设定项的指针；取值未登记或被变体裁剪掉时返回空指针
 */
static struct mvebu_mpp_ctrl_setting *mvebu_pinctrl_find_setting_by_val(struct mvebu_pinctrl *pctl, struct mvebu_pinctrl_group *grp, uint64_t config)
{
    unsigned n;

    for (n = 0; n < grp->num_settings; n++) {
        if (config == grp->settings[n].val) {
            if (!pctl->variant || (pctl->variant & grp->settings[n].variant)) {
                return &grp->settings[n];
            }
        }
    }

    return NULL;
}

/**
 * @brief 按设定名在组内查找对应的 MPP 设定项
 *
 * @details 遍历该组的全部设定项，用 `strcmp()` 比较设定名；名字相等后套用与
 *          `mvebu_pinctrl_find_setting_by_val()` 相同的变体过滤规则，
 *          即实例变体掩码为 0 时不裁剪，否则要求设定项的变体位与实例相与非零。
 *          设备树里的 `marvell,function` 名字与复用功能名都通过本函数落到
 *          具体设定项上。
 *
 * @param[in] pctl  提供变体掩码的 mvebu pinctrl 实例
 * @param[in] grp   待搜索的引脚组
 * @param[in] name  待查找的设定名，如 uart2、spi0、gpio
 * @return 命中时返回该设定项的指针；名字不存在或被变体裁剪掉时返回空指针
 */
static struct mvebu_mpp_ctrl_setting *mvebu_pinctrl_find_setting_by_name(
    struct mvebu_pinctrl *pctl, struct mvebu_pinctrl_group *grp, const char *name)
{
    unsigned n;

    for (n = 0; n < grp->num_settings; n++) {
        if (strcmp(name, grp->settings[n].name) == 0) {
            if (!pctl->variant || (pctl->variant & grp->settings[n].variant)) {
                return &grp->settings[n];
            }
        }
    }

    return NULL;
}

/**
 * @brief 在组内查找第一条具备 GPIO 能力的 MPP 设定项
 *
 * @details 遍历该组的设定项，凡 `flags` 含 `MVEBU_SETTING_GPO` 或
 *          `MVEBU_SETTING_GPI` 之一者即为候选；这些标志是探测阶段根据设定名
 *          `gpio`、`gpo`、`gpi` 解析后写进设定项的。候选同样要过变体过滤，
 *          函数返回遇到的第一条，因此结果取决于表中各设定项的先后顺序。
 *
 * @param[in] pctl 提供变体掩码的 mvebu pinctrl 实例
 * @param[in] grp  待搜索的引脚组
 * @return 命中时返回该设定项的指针；组内没有 GPIO 设定或全被变体裁剪时返回空指针
 */
static struct mvebu_mpp_ctrl_setting *mvebu_pinctrl_find_gpio_setting(struct mvebu_pinctrl *pctl, struct mvebu_pinctrl_group *grp)
{
    unsigned n;

    for (n = 0; n < grp->num_settings; n++) {
        if (grp->settings[n].flags & (MVEBU_SETTING_GPO | MVEBU_SETTING_GPI)) {
            if (!pctl->variant || (pctl->variant & grp->settings[n].variant)) {
                return &grp->settings[n];
            }
        }
    }

    return NULL;
}

/**
 * @brief 按功能名查找复用功能条目
 *
 * @details 线性扫描实例的功能表，用 `strcmp()` 比较功能名，返回首个完全相等的
 *          条目。功能表由 `mvebu_pinctrl_build_functions()` 按设定名去重生成，
 *          故功能名与设定名同名且互不重复。
 *
 * @param[in] pctl 已经建好功能表的 mvebu pinctrl 实例
 * @param[in] name 待查找的功能名字符串
 * @return 命中时返回该功能条目的指针；未找到时返回空指针
 */
static struct mvebu_pinctrl_function *mvebu_pinctrl_find_function_by_name(struct mvebu_pinctrl *pctl, const char *name)
{
    unsigned n;

    for (n = 0; n < pctl->num_functions; n++) {
        if (strcmp(name, pctl->functions[n].name) == 0) {
            return &pctl->functions[n];
        }
    }

    return NULL;
}

/**
 * @brief pinconf 操作接口：读取一个引脚组首引脚的 MPP 取值
 *
 * @details 从设备的驱动私有数据取回 mvebu pinctrl 实例，直接用 `gid` 索引分组表
 *          （不校验范围）。该组没有控制项时视为参数非法；否则把读取工作交给
 *          控制项的 `mpp_get` 回调，并把该组 `pins` 数组的首元素作为引脚号传入，
 *          回调返回值原样上抛。
 *
 * @param[in]  pctldev pin controller 设备句柄
 * @param[in]  gid     引脚组编号
 * @param[out] config  由回调写回的 MPP 取值
 * @return 组缺少控制项时返回 `-EINVAL`；其余情况返回 `mpp_get` 回调的返回值，
 *         通用实现恒为 0
 */
static int mvebu_pinconf_group_get(pinctrl_device_t *pctldev, unsigned gid, uint64_t *config)
{
    struct mvebu_pinctrl       *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_group *grp  = &pctl->groups[gid];

    if (!grp->ctrl) {
        return -EINVAL;
    }

    return grp->ctrl->mpp_get(grp->data, grp->pins[0], config);
}

/**
 * @brief pinconf 操作接口：把一个或多个配置值写入引脚组的首引脚
 *
 * @details 同样以 `gid` 直接索引分组表，该组没有控制项时返回参数非法错误。
 *          否则按数组顺序逐条调用控制项的 `mpp_set` 回调，把 `configs` 中每个
 *          值都写进同一个 MPP 位域；任一条返回非零就立即中止并把该错误码上抛，
 *          不做回滚。全部成功后返回 0。
 *
 * @param[in] pctldev     pin controller 设备句柄
 * @param[in] gid         引脚组编号
 * @param[in] configs     待写入的配置值数组，由调用方持有
 * @param[in] num_configs 数组中配置值的个数
 * @return 全部写入成功返回 0；组缺少控制项返回 `-EINVAL`；
 *         某条写入失败则返回 `mpp_set` 回调给出的错误码
 *
 * @note 多条配置写入的是同一个位域，后写者覆盖先写者，实际只有最后一条生效；
 *       且分组编号未做上界校验。属代码现状，本批仅登记不改。
 */
static int mvebu_pinconf_group_set(pinctrl_device_t *pctldev, unsigned gid, uint64_t *configs, unsigned num_configs)
{
    struct mvebu_pinctrl       *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_group *grp  = &pctl->groups[gid];
    int                         i, ret;

    if (!grp->ctrl) {
        return -EINVAL;
    }

    for (i = 0; i < num_configs; i++) {
        ret = grp->ctrl->mpp_set(grp->data, grp->pins[0], configs[i]);

        if (ret) {
            return ret;
        }
    } /* for each config */

    return 0;
}

/**
 * @brief pinconf 调试接口：输出一个引脚组的当前功能与全部可选功能
 *
 * @details 先经 `mvebu_pinconf_group_get()` 读回当前 MPP 取值，读取失败时不输出
 *          任何内容直接返回；随后用 `mvebu_pinctrl_find_setting_by_val()` 把取值
 *          翻译成设定项。命中时输出 current 冒号加设定名，设定项带子名时以括号
 *          附注其后，再依据 `flags` 追加圆括号包裹的 i、o 或 io 表示输入与输出
 *          能力；未命中则输出 current UNKNOWN。
 *          当组内设定项多于一条时继续输出 available 列表，跳过当前项以及
 *          被变体裁剪掉的项，每项的子名与方向标注规则与当前项一致，末尾以
 *          右方括号收尾。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] s       调试输出所用的 seq_file 对象
 * @param[in] gid     引脚组编号
 */
static void mvebu_pinconf_group_dbg_show(pinctrl_device_t *pctldev, struct seq_file *s, unsigned gid)
{
    struct mvebu_pinctrl          *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_group    *grp  = &pctl->groups[gid];
    struct mvebu_mpp_ctrl_setting *curr;
    uint64_t                       config;
    unsigned                       n;

    if (mvebu_pinconf_group_get(pctldev, gid, &config)) {
        return;
    }

    curr = mvebu_pinctrl_find_setting_by_val(pctl, grp, config);

    if (curr) {
        seq_printf(s, "current: %s", curr->name);

        if (curr->subname) {
            seq_printf(s, "(%s)", curr->subname);
        }

        if (curr->flags & (MVEBU_SETTING_GPO | MVEBU_SETTING_GPI)) {
            seq_putc(s, '(');

            if (curr->flags & MVEBU_SETTING_GPI) {
                seq_putc(s, 'i');
            }

            if (curr->flags & MVEBU_SETTING_GPO) {
                seq_putc(s, 'o');
            }

            seq_putc(s, ')');
        }
    } else {
        seq_puts(s, "current: UNKNOWN");
    }

    if (grp->num_settings > 1) {
        seq_puts(s, ", available = [");

        for (n = 0; n < grp->num_settings; n++) {
            if (curr == &grp->settings[n]) {
                continue;
            }

            /* skip unsupported settings for this variant */
            if (pctl->variant && !(pctl->variant & grp->settings[n].variant)) {
                continue;
            }

            seq_printf(s, " %s", grp->settings[n].name);

            if (grp->settings[n].subname) {
                seq_printf(s, "(%s)", grp->settings[n].subname);
            }

            if (grp->settings[n].flags & (MVEBU_SETTING_GPO | MVEBU_SETTING_GPI)) {
                seq_putc(s, '(');

                if (grp->settings[n].flags & MVEBU_SETTING_GPI) {
                    seq_putc(s, 'i');
                }

                if (grp->settings[n].flags & MVEBU_SETTING_GPO) {
                    seq_putc(s, 'o');
                }

                seq_putc(s, ')');
            }
        }

        seq_puts(s, " ]");
    }
}

static const struct pinconf_ops mvebu_pinconf_ops = {
    .pin_config_group_get      = mvebu_pinconf_group_get,
    .pin_config_group_set      = mvebu_pinconf_group_set,
    .pin_config_group_dbg_show = mvebu_pinconf_group_dbg_show,
};

/**
 * @brief pinmux 操作接口：返回本控制器可用的复用功能个数
 *
 * @details 直接读出实例的 `num_functions` 字段，该值由
 *          `mvebu_pinctrl_build_functions()` 在探测阶段按去重后的设定项统计得出。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @return 复用功能的总个数
 */
static int mvebu_pinmux_get_funcs_count(pinctrl_device_t *pctldev)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->num_functions;
}

/**
 * @brief pinmux 操作接口：按功能编号返回其名字
 *
 * @details 从驱动私有数据取回实例，直接用 `fid` 索引功能表并返回该条目的 `name`
 *          字符串指针；字符串指向建表时保存的设定名，生命周期与设备一致。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] fid     复用功能编号
 * @return 对应功能的名字字符串
 */
static const char *mvebu_pinmux_get_func_name(pinctrl_device_t *pctldev, unsigned fid)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    return pctl->functions[fid].name;
}

/**
 * @brief pinmux 操作接口：返回某个复用功能所覆盖的分组名列表
 *
 * @details 用 `fid` 索引功能表，把该功能条目的组名数组指针和组个数分别写进
 *          `groups` 与 `num_groups` 两个出参。数组本身由建表阶段分配，
 *          调用方只读不释放。
 *
 * @param[in]     pctldev    pin controller 设备句柄
 * @param[in]     fid        复用功能编号
 * @param[out]    groups     输出指向该功能分组名数组的指针
 * @param[out]    num_groups 输出该功能覆盖的分组个数
 * @return 恒返回 0
 */
static int mvebu_pinmux_get_groups(pinctrl_device_t *pctldev, unsigned fid, const char *const **groups, unsigned *const num_groups)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);

    *groups                    = pctl->functions[fid].groups;
    *num_groups                = pctl->functions[fid].num_groups;
    return 0;
}

/**
 * @brief pinmux 操作接口：把一个引脚组切换到指定复用功能
 *
 * @details 分别用 `fid` 与 `gid` 索引功能表和分组表，再以功能名在该组的设定项中
 *          查找对应条目（`mvebu_pinctrl_find_setting_by_name()` 会顺带做变体
 *          过滤）。找到后取其 `val` 作为 MPP 取值，经
 *          `mvebu_pinconf_group_set()` 写入该组首引脚的位域；任一环节失败都会
 *          打印错误日志并返回错误码。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] fid     目标复用功能编号
 * @param[in] gid     目标引脚组编号
 * @return 切换成功返回 0；组内没有与该功能对应的设定项返回 `-EINVAL`；
 *         写寄存器失败返回 `mpp_set` 回调给出的错误码
 *
 * @note 两处错误日志用 `func` 的组名数组按全局分组编号 `gid` 取值，该数组
 *       只保存本功能自己覆盖的组，编号并不必然是有效下标，越界时日志会读到
 *       错误字符串甚至空指针。属代码现状，本批仅登记不改。
 */
static int mvebu_pinmux_set(pinctrl_device_t *pctldev, unsigned fid, unsigned gid)
{
    struct mvebu_pinctrl          *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_function *func = &pctl->functions[fid];
    struct mvebu_pinctrl_group    *grp  = &pctl->groups[gid];
    struct mvebu_mpp_ctrl_setting *setting;
    int                            ret;
    uint64_t                       config;

    setting = mvebu_pinctrl_find_setting_by_name(pctl, grp, func->name);

    if (!setting) {
        dev_err(pctl->dev, "unable to find setting %s in group %s\n", func->name, func->groups[gid]);
        return -EINVAL;
    }

    config = setting->val;
    ret    = mvebu_pinconf_group_set(pctldev, grp->gid, &config, 1);

    if (ret) {
        dev_err(pctl->dev, "cannot set group %s to %s\n", func->groups[gid], func->name);
        return ret;
    }

    return 0;
}

/**
 * @brief pinmux 操作接口：为某个引脚申请 GPIO 用途并把它切到 GPIO 功能
 *
 * @details 先用 `mvebu_pinctrl_find_group_by_pid()` 按引脚号定位所属组，找不到
 *          即返回参数非法。若该组的控制项提供了专用申请回调 `mpp_gpio_req`，
 *          直接转调它并返回其结果；否则用 `mvebu_pinctrl_find_gpio_setting()`
 *          在组内寻找一条具备 GPIO 能力的设定项，取其 `val` 后经
 *          `mvebu_pinconf_group_set()` 写入该组的 MPP 位域。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] range   GPIO 范围，本函数未使用
 * @param[in] offset  相对于 GPIO 范围起始的引脚偏移，即全局引脚号
 * @return 申请并切换成功返回 0；引脚号不属于任何组返回 `-EINVAL`；
 *         组内没有可用的 GPIO 设定返回 `-ENOTSUPP`；否则透传专用回调
 *         或写寄存器返回的错误码
 *
 * @note 形参 `range` 完全未被使用；且本函数在取 `mpp_gpio_req` 之前没有像
 *       pinconf 接口那样判断控制项指针是否为空。属代码现状，本批仅登记不改。
 */
static int mvebu_pinmux_gpio_request_enable(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset)
{
    struct mvebu_pinctrl          *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_group    *grp;
    struct mvebu_mpp_ctrl_setting *setting;
    uint64_t                       config;

    grp = mvebu_pinctrl_find_group_by_pid(pctl, offset);

    if (!grp) {
        return -EINVAL;
    }

    if (grp->ctrl->mpp_gpio_req) {
        return grp->ctrl->mpp_gpio_req(grp->data, offset);
    }

    setting = mvebu_pinctrl_find_gpio_setting(pctl, grp);

    if (!setting) {
        return -ENOTSUPP;
    }

    config = setting->val;

    return mvebu_pinconf_group_set(pctldev, grp->gid, &config, 1);
}

/**
 * @brief pinmux 操作接口：设置某引脚作为 GPIO 时的输入输出方向
 *
 * @details 先按引脚号定位所属组，找不到即返回参数非法。若控制项提供了专用方向
 *          回调 `mpp_gpio_dir`，把引脚号与方向位转调该回调并返回其结果。
 *          否则在组内取第一条具备 GPIO 能力的设定项，只检查它的 `flags`：
 *          请求输入时要求含 `MVEBU_SETTING_GPI`，请求输出时要求含
 *          `MVEBU_SETTING_GPO`，能力匹配返回 0，不匹配返回不支持。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] range   GPIO 范围，本函数未使用
 * @param[in] offset  相对于 GPIO 范围起始的引脚偏移，即全局引脚号
 * @param[in] input   方向选择，为真表示请求输入，为假表示请求输出
 * @return 方向受支持返回 0；引脚号不属于任何组返回 `-EINVAL`；
 *         组内没有 GPIO 设定或方向不匹配返回 `-ENOTSUPP`；
 *         否则透传专用方向回调的返回值
 *
 * @note 形参 `range` 完全未被使用；在没有专用回调的通用路径上，本函数只做能力
 *       判断而不写任何寄存器，且判定基于组内第一条 GPIO 设定，若该设定同时
 *       具备输入输出能力则两种方向都会被接受。属代码现状，本批仅登记不改。
 */
static int mvebu_pinmux_gpio_set_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset, bool input)
{
    struct mvebu_pinctrl          *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct mvebu_pinctrl_group    *grp;
    struct mvebu_mpp_ctrl_setting *setting;

    grp = mvebu_pinctrl_find_group_by_pid(pctl, offset);

    if (!grp) {
        return -EINVAL;
    }

    if (grp->ctrl->mpp_gpio_dir) {
        return grp->ctrl->mpp_gpio_dir(grp->data, offset, input);
    }

    setting = mvebu_pinctrl_find_gpio_setting(pctl, grp);

    if (!setting) {
        return -ENOTSUPP;
    }

    if ((input && (setting->flags & MVEBU_SETTING_GPI)) || (!input && (setting->flags & MVEBU_SETTING_GPO))) {
        return 0;
    }

    return -ENOTSUPP;
}

static const struct pinmux_ops mvebu_pinmux_ops = {
    .get_functions_count = mvebu_pinmux_get_funcs_count,
    .get_function_name   = mvebu_pinmux_get_func_name,
    .get_function_groups = mvebu_pinmux_get_groups,
    .gpio_request_enable = mvebu_pinmux_gpio_request_enable,
    .gpio_set_direction  = mvebu_pinmux_gpio_set_direction,
    .set_mux             = mvebu_pinmux_set,
};

/**
 * @brief pinctrl 操作接口：返回本控制器管理的引脚组个数
 *
 * @details 直接读出实例的 `num_groups` 字段，该值在探测阶段由所有控制项的
 *          引脚数累加而成（无名控制项按每个引脚一个组计数）。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @return 引脚组的总个数
 */
static int mvebu_pinctrl_get_groups_count(pinctrl_device_t *pctldev)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    return pctl->num_groups;
}

/**
 * @brief pinctrl 操作接口：按编号返回引脚组的名字
 *
 * @details 用 `gid` 索引分组表并返回该组的 `name` 字符串，名字在探测阶段由
 *          控制项自带或按 `mpp` 加引脚号自动生成。
 *
 * @param[in] pctldev pin controller 设备句柄
 * @param[in] gid     引脚组编号
 * @return 对应引脚组的名字字符串
 */
static const char *mvebu_pinctrl_get_group_name(pinctrl_device_t *pctldev, unsigned gid)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    return pctl->groups[gid].name;
}

/**
 * @brief pinctrl 操作接口：返回一个引脚组所含的引脚号列表
 *
 * @details 用 `gid` 索引分组表，把该组的 `pins` 数组指针与 `npins` 个数分别写进
 *          两个出参。数组来自控制项自身，函数不分配也不释放任何内存。
 *
 * @param[in]  pctldev pin controller 设备句柄
 * @param[in]  gid     引脚组编号
 * @param[out] pins    输出指向该组引脚号数组的指针
 * @param[out] num_pins 输出该组所含引脚的个数
 * @return 恒返回 0
 */
static int mvebu_pinctrl_get_group_pins(pinctrl_device_t *pctldev, unsigned gid, const unsigned **pins, unsigned *num_pins)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    *pins                      = pctl->groups[gid].pins;
    *num_pins                  = pctl->groups[gid].npins;
    return 0;
}

/**
 * @brief 设备树接口：把一个 mvebu 状态节点翻译成引脚映射表
 *
 * @details 先把出参清零，随后读取节点的 `marvell,function` 字符串属性取得功能名，
 *          再用 `of_property_count_strings()` 统计 `marvell,pins` 属性的字符串个数
 *          作为映射条数，并按该条数用 `kmalloc_array()` 分配 `pinctrl_map` 数组。
 *          接着遍历 `marvell,pins` 中的每个组名：按组名查组、再确认该组确实支持
 *          目标功能（变体过滤生效），两者都通过才在表尾写入一条
 *          `PIN_MAP_TYPE_MUX_GROUP` 条目，记录组名与功能名。
 *
 * @param[in]  pctldev pin controller 设备句柄
 * @param[in]  np      待解析的设备树节点
 * @param[out] map     输出新分配的引脚映射表首地址
 * @param[out] num_maps 输出映射表的条目数
 * @return 成功返回 0；映射表分配失败返回 `-ENOMEM`
 *
 * @note 存在三处与直觉不符的行为：一是 `marvell,function` 或 `marvell,pins`
 *       缺失时只打印错误并返回 0（当作成功）；二是遍历过程中被跳过的未知组名
 *       与不支持的功能不会写条目，但出参条目数最终写入的是属性里的字符串总数，
 *       于是表尾若干条目停留在 `kmalloc_array()` 未初始化的内容上；三是两条
 *       逐条报错的日志末尾没有换行符，会和后续日志粘连。属代码现状，本批仅登记不改。
 */
static int mvebu_pinctrl_device_tree_node_to_map(pinctrl_device_t *pctldev, struct device_node *np, struct pinctrl_map **map, unsigned *num_maps)
{
    struct mvebu_pinctrl *pctl = pinctrl_dev_get_drvdata(pctldev);
    struct property      *prop;
    const char           *function;
    const char           *group;
    int                   ret, nmaps, n;

    *map      = NULL;
    *num_maps = 0;

    ret       = of_property_read_string(np, "marvell,function", &function);

    if (ret) {
        dev_err(pctl->dev, "missing marvell,function in node %s\n", np->name);
        return 0;
    }

    nmaps = of_property_count_strings(np, "marvell,pins");

    if (nmaps < 0) {
        dev_err(pctl->dev, "missing marvell,pins in node %s\n", np->name);
        return 0;
    }

    *map = kmalloc_array(nmaps, sizeof(**map), GFP_KERNEL);

    if (!*map) {
        return -ENOMEM;
    }

    n = 0;
    of_property_for_each_string(np, "marvell,pins", prop, group)
    {
        struct mvebu_pinctrl_group *grp = mvebu_pinctrl_find_group_by_name(pctl, group);

        if (!grp) {
            dev_err(pctl->dev, "unknown pin %s", group);
            continue;
        }

        if (!mvebu_pinctrl_find_setting_by_name(pctl, grp, function)) {
            dev_err(pctl->dev, "unsupported function %s on pin %s", function, group);
            continue;
        }

        (*map)[n].type              = PIN_MAP_TYPE_MUX_GROUP;
        (*map)[n].data.mux.group    = group;
        (*map)[n].data.mux.function = function;
        n++;
    }

    *num_maps = nmaps;

    return 0;
}

/**
 * @brief 设备树接口：释放由映射表构造函数分配的缓冲区
 *
 * @details mvebu 的条目只保存设备树里已有的字符串指针而不持有独立副本，
 *          因此只需释放表本身即可，这与通用实现要逐条释放配置数组不同。
 *
 * @param[in] pctldev  pin controller 设备句柄，本函数未使用
 * @param[in] map      待释放的映射表首地址，允许为空指针
 * @param[in] num_maps 表中的条目数，本函数未使用
 */
static void mvebu_pinctrl_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    kfree(map);
}

static const struct pinctrl_ops mvebu_pinctrl_ops = {
    .get_groups_count = mvebu_pinctrl_get_groups_count,
    .get_group_name   = mvebu_pinctrl_get_group_name,
    .get_group_pins   = mvebu_pinctrl_get_group_pins,
    .dt_node_to_map   = mvebu_pinctrl_device_tree_node_to_map,
    .dt_free_map      = mvebu_pinctrl_device_tree_free_map,
};

/**
 * @brief 在功能表中登记一个功能名，并累计使用该功能的分组数
 *
 * @details `funcs` 指向功能表首项，表由零填充内存分配而来，尚未使用的槽位其
 *          `num_groups` 为 0，因此本函数以该字段非零作为遍历终点。
 *          先比对已有表项：同名则把该表项的 `num_groups` 自增一次，表示又有一个
 *          分组用到此功能，并报告已存在；走到空槽后才写入新的功能名、把
 *          `num_groups` 置 1，并将剩余容量 `funcsize` 递减。
 *
 * @param[in,out] funcs    指向功能表首项的指针，函数在其内就地读写
 * @param[in,out] funcsize 剩余可写入的新功能名额，成功追加一项后自减 1
 * @param[in]     name     要登记的功能名，直接保存指针而不拷贝字符串
 * @return 新追加一个功能返回 0；功能已在表中返回 `-EEXIST`（此时组数已自增）；
 *         名额已用尽返回 `-EOVERFLOW`
 *
 * @note 名额检查发生在查找同名项之前，故容量耗尽时连"命中已有功能"这一
 *       正常情况也会被 `-EOVERFLOW` 挡掉；本函数也不校验 `funcs` 是否越过
 *       分配边界，完全依赖零填充产生的终止标志。属代码现状，本批仅登记不改。
 */
static int _add_function(struct mvebu_pinctrl_function *funcs, int *funcsize, const char *name)
{
    if (*funcsize <= 0) {
        return -EOVERFLOW;
    }

    while (funcs->num_groups) {
        /* function already there */
        if (strcmp(funcs->name, name) == 0) {
            funcs->num_groups++;
            return -EEXIST;
        }

        funcs++;
    }

    /* append new unique function */
    funcs->name       = name;
    funcs->num_groups = 1;
    (*funcsize)--;

    return 0;
}

/**
 * @brief 由各分组与设定项表构建复用功能表及其分组名列表
 *
 * @details 先按引脚总数 `desc.npins` 作为容量分配功能数组（假设唯一功能数不多于
 *          引脚数），任何一项分配失败即返回内存不足。
 *          第一遍扫描所有分组的设定项，跳过被变体裁剪掉的条目，用
 *          `_add_function()` 去重登记功能名并累计每个功能覆盖的分组数；
 *          只有真正新增的条目才计入功能总数，容量耗尽时打印功能数多于引脚数的
 *          错误后继续扫描。扫描完把数组挂到实例上并记录 `num_functions`。
 *          第二遍再次遍历同样的设定项，按名字找到对应功能条目，首次遇到时为它
 *          分配恰好容纳 `num_groups` 个指针的组名数组，然后在数组中第一个空槽
 *          写入当前分组的组名，从而完成功能到分组的反向关联。
 *
 * @param[in]     pdev 平台设备，用作所有 devm 分配的归属
 * @param[in,out] pctl 待填充功能表与功能计数的 pinctrl 实例
 * @return 构建成功返回 0；功能数组或某个功能的组名数组分配失败返回 `-ENOMEM`
 *
 * @note 第二遍填充组名数组时不再检查是否已写满，若 `_add_function()` 因容量耗尽
 *       少登记了功能，计数与实际写入的组数可能不一致；查找功能名时也未判断
 *       返回的空指针。属代码现状，本批仅登记不改。
 */
static int mvebu_pinctrl_build_functions(struct platform_device *pdev, struct mvebu_pinctrl *pctl)
{
    struct mvebu_pinctrl_function *funcs;
    int                            num = 0, funcsize = pctl->desc.npins;
    int                            n, s;

    /* we allocate functions for number of pins and hope
     * there are fewer unique functions than pins available */
#if 0
    funcs = devm_kcalloc(&pdev->dev,
#else
    funcs = devm_kcalloc(
        pdev,
#endif
        funcsize, sizeof(struct mvebu_pinctrl_function), GFP_KERNEL);

    if (!funcs) {
        return -ENOMEM;
    }

    for (n = 0; n < pctl->num_groups; n++) {
        struct mvebu_pinctrl_group *grp = &pctl->groups[n];

        for (s = 0; s < grp->num_settings; s++) {
            int ret;

            /* skip unsupported settings on this variant */
            if (pctl->variant && !(pctl->variant & grp->settings[s].variant)) {
                continue;
            }

            /* check for unique functions and count groups */
            ret = _add_function(funcs, &funcsize, grp->settings[s].name);

            if (ret == -EOVERFLOW)
#if 0
                dev_err(&pdev->dev,
#else
                dev_err(
                    pdev,
#endif
                    "More functions than pins(%d)\n", pctl->desc.npins);
            if (ret < 0) {
                continue;
            }

            num++;
        }
    }

    pctl->num_functions = num;
    pctl->functions     = funcs;

    for (n = 0; n < pctl->num_groups; n++) {
        struct mvebu_pinctrl_group *grp = &pctl->groups[n];

        for (s = 0; s < grp->num_settings; s++) {
            struct mvebu_pinctrl_function *f;
            const char                   **groups;

            /* skip unsupported settings on this variant */
            if (pctl->variant && !(pctl->variant & grp->settings[s].variant)) {
                continue;
            }

            f = mvebu_pinctrl_find_function_by_name(pctl, grp->settings[s].name);

            /* allocate group name array if not done already */
            if (!f->groups) {
#if 0
                f->groups = devm_kcalloc(&pdev->dev,
#else
                f->groups = devm_kcalloc(
                    pdev,
#endif
                    f->num_groups, sizeof(char *), GFP_KERNEL);

                if (!f->groups) {
                    return -ENOMEM;
                }
            }

            /* find next free group name and assign current name */
            groups = f->groups;

            while (*groups) {
                groups++;
            }

            *groups = grp->name;
        }
    }

    return 0;
}

/**
 * @brief mvebu 通用框架的注册主流程：由 SoC 信息表建组、挂模式、建功能并注册
 *
 * @details 依次完成：
 *          1. 从平台设备的私有数据取 SoC 信息，校验其本身以及 `controls`、
 *             `modes` 三个必需字段，缺失即打印错误并返回 `-EINVAL`。
 *          2. 分配并清零实例，填入 `pinctrl_desc` 的驱动名、模块归属和三组操作
 *             表指针，把 SoC 的变体掩码复制到实例，设置日志设备并把实例登记为
 *             平台设备的私有数据。
 *          3. 累加各控制项的引脚数得到 `desc.npins`，同时将控制项自己的
 *             `pins` 数组填成从 `pid` 开始的连续引脚号；具名控制项算一个组，
 *             无名控制项则按其引脚数各算一个单引脚组，并统计待生成的名字数量。
 *          4. 分配引脚描述数组，只填编号不填名字。
 *          5. 一次性分配"分组结构数组加无名组名字缓冲"这么大一块内存，
 *             前半作为分组表，后半从偏移 `num_groups` 个结构之后开始作为名字区，
 *             每个无名组预留 8 字节。
 *          6. 逐控制项把 `gid`、控制项、私有数据、名字、引脚数组与引脚数写入
 *             分组表；无名控制项拆成连续的单引脚组，每个组用 `mpp` 加引脚号命名，
 *             其引脚指针依次指向控制项 `pins` 数组的对应元素。
 *          7. 遍历模式表：以名字为空的结构体数组哨兵为界统计设定项总数，
 *             同时按变体掩码筛出可用条数，并把设定名 `gpio`、`gpo`、`gpi`
 *             解析成对应的方向能力位写回设定项；整条模式没有可用设定时跳过，
 *             否则按模式的 `pid` 找到分组并挂上设定数组与其条数，找不到则告警跳过。
 *          8. 调 `mvebu_pinctrl_build_functions()` 生成功能表，失败即返回其错误码。
 *          9. 用 devm 接口注册 pin controller，注册失败时把错误指针转成错误码
 *             返回；成功后打印注册信息，并逐个注册 SoC 提供的 GPIO 范围。
 *
 * @param[in] pdev 平台设备，其私有数据必须已挂上 `mvebu_pinctrl_soc_info`
 * @return 注册成功返回 0；参数不合法返回 `-EINVAL`；任一次分配失败返回
 *         `-ENOMEM`；建功能表失败或注册失败返回相应的错误码
 *
 * @note 引脚描述数组只写编号不写名字；分组名缓冲按每组 8 字节的固定预算分配，
 *       与引脚号取值范围绑定而非动态计算；当 SoC 未提供控制项私有数据时分组会
 *       带着空数据指针注册，后续通用读写回调将直接解引用它。
 *       属代码现状，本批仅登记不改。
 */
int mvebu_pinctrl_probe(struct platform_device *pdev)
{
#if 0
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(&pdev->dev);
#else
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(pdev);
#endif
    struct mvebu_pinctrl    *pctl;
    struct pinctrl_pin_desc *pdesc;
    unsigned                 gid, n, k;
    unsigned                 size, noname = 0;
    char                    *noname_buf;
    void                    *p;
    int                      ret;

    if (!soc || !soc->controls || !soc->modes) {
#if 0
        dev_err(&pdev->dev, "wrong pinctrl soc info\n");
#else
        dev_err(pdev, "wrong pinctrl soc info\n");
#endif
        return -EINVAL;
    }

#if 0
    pctl = devm_kzalloc(&pdev->dev, sizeof(struct mvebu_pinctrl),
#else
    pctl = devm_kzalloc(
        pdev, sizeof(struct mvebu_pinctrl),
#endif
        GFP_KERNEL);

    if (!pctl) {
        return -ENOMEM;
    }

#if 0
    pctl->desc.name = dev_name(&pdev->dev);
#else
    pctl->desc.name = dev_name(pdev);
#endif
    pctl->desc.owner   = THIS_MODULE;
    pctl->desc.pctlops = &mvebu_pinctrl_ops;
    pctl->desc.pmxops  = &mvebu_pinmux_ops;
    pctl->desc.confops = &mvebu_pinconf_ops;
    pctl->variant      = soc->variant;
#if 0
    pctl->dev = &pdev->dev;
    platform_set_drvdata(pdev, pctl);
#else
    pctl->dev = pdev;
    platform_set_drvdata(pdev, pctl);
#endif

    /* count controls and create names for mvebu generic
       register controls; also does sanity checks */
    pctl->num_groups = 0;
    pctl->desc.npins = 0;

    for (n = 0; n < soc->ncontrols; n++) {
        const struct mvebu_mpp_ctrl *ctrl = &soc->controls[n];

        pctl->desc.npins += ctrl->npins;

        /* initialize control's pins[] array */
        for (k = 0; k < ctrl->npins; k++) {
            ctrl->pins[k] = ctrl->pid + k;
        }

        /*
         * We allow to pass controls with NULL name that we treat
         * as a range of one-pin groups with generic mvebu register
         * controls.
         */
        if (!ctrl->name) {
            pctl->num_groups += ctrl->npins;
            noname += ctrl->npins;
        } else {
            pctl->num_groups += 1;
        }
    }

#if 0
    pdesc = devm_kcalloc(&pdev->dev,
#else
    pdesc = devm_kcalloc(
        pdev,
#endif
        pctl->desc.npins, sizeof(struct pinctrl_pin_desc), GFP_KERNEL);

    if (!pdesc) {
        return -ENOMEM;
    }

    for (n = 0; n < pctl->desc.npins; n++) {
        pdesc[n].number = n;
    }
    pctl->desc.pins = pdesc;

    /*
     * allocate groups and name buffers for unnamed groups.
     */
    size            = pctl->num_groups * sizeof(*pctl->groups) + noname * 8;
#if 0
    p = devm_kzalloc(&pdev->dev, size, GFP_KERNEL);
#else
    p = devm_kzalloc(pdev, size, GFP_KERNEL);
#endif

    if (!p) {
        return -ENOMEM;
    }

    pctl->groups = p;
    noname_buf   = p + pctl->num_groups * sizeof(*pctl->groups);

    /* assign mpp controls to groups */
    gid          = 0;

    for (n = 0; n < soc->ncontrols; n++) {
        const struct mvebu_mpp_ctrl *ctrl = &soc->controls[n];
        struct mvebu_mpp_ctrl_data  *data = soc->control_data ? &soc->control_data[n] : NULL;

        pctl->groups[gid].gid             = gid;
        pctl->groups[gid].ctrl            = ctrl;
        pctl->groups[gid].data            = data;
        pctl->groups[gid].name            = ctrl->name;
        pctl->groups[gid].pins            = ctrl->pins;
        pctl->groups[gid].npins           = ctrl->npins;

        /*
         * We treat unnamed controls as a range of one-pin groups
         * with generic mvebu register controls. Use one group for
         * each in this range and assign a default group name.
         */
        if (!ctrl->name) {
            pctl->groups[gid].name  = noname_buf;
            pctl->groups[gid].npins = 1;
            sprintf(noname_buf, "mpp%d", ctrl->pid + 0);
            noname_buf += 8;

            for (k = 1; k < ctrl->npins; k++) {
                gid++;
                pctl->groups[gid].gid   = gid;
                pctl->groups[gid].ctrl  = ctrl;
                pctl->groups[gid].data  = data;
                pctl->groups[gid].name  = noname_buf;
                pctl->groups[gid].pins  = &ctrl->pins[k];
                pctl->groups[gid].npins = 1;
                sprintf(noname_buf, "mpp%d", ctrl->pid + k);
                noname_buf += 8;
            }
        }

        gid++;
    }

    /* assign mpp modes to groups */
    for (n = 0; n < soc->nmodes; n++) {
        struct mvebu_mpp_mode         *mode = &soc->modes[n];
        struct mvebu_mpp_ctrl_setting *set  = &mode->settings[0];
        struct mvebu_pinctrl_group    *grp;
        unsigned                       num_settings;
        unsigned                       supp_settings;

        for (num_settings = 0, supp_settings = 0;; set++) {
            if (!set->name) {
                break;
            }

            num_settings++;

            /* skip unsupported settings for this variant */
            if (pctl->variant && !(pctl->variant & set->variant)) {
                continue;
            }

            supp_settings++;

            /* find gpio/gpo/gpi settings */
            if (strcmp(set->name, "gpio") == 0) {
                set->flags = MVEBU_SETTING_GPI | MVEBU_SETTING_GPO;
            } else if (strcmp(set->name, "gpo") == 0) {
                set->flags = MVEBU_SETTING_GPO;
            } else if (strcmp(set->name, "gpi") == 0) {
                set->flags = MVEBU_SETTING_GPI;
            }
        }

        /* skip modes with no settings for this variant */
        if (!supp_settings) {
            continue;
        }

        grp = mvebu_pinctrl_find_group_by_pid(pctl, mode->pid);

        if (!grp) {
#if 0
            dev_warn(&pdev->dev, "unknown pinctrl group %d\n",
#else
            dev_warn(
                pdev, "unknown pinctrl group %d\n",
#endif
                mode->pid);
            continue;
        }

        grp->settings     = mode->settings;
        grp->num_settings = num_settings;
    }

    ret = mvebu_pinctrl_build_functions(pdev, pctl);

    if (ret) {
#if 0
        dev_err(&pdev->dev, "unable to build functions\n");
#else
        dev_err(pdev, "unable to build functions\n");
#endif
        return ret;
    }

#if 0
    pctl->pctldev = devm_pinctrl_register(&pdev->dev, &pctl->desc, pctl);
#else
    pctl->pctldev = devm_pinctrl_register(pdev, &pctl->desc, pctl);
#endif

    if (IS_ERR(pctl->pctldev)) {
#if 0
        dev_err(&pdev->dev, "unable to register pinctrl driver\n");
#else
        dev_err(pdev, "unable to register pinctrl driver\n");
#endif
        return PTR_ERR(pctl->pctldev);
    }

#if 0
    dev_info(&pdev->dev, "registered pinctrl driver\n");
#else
    dev_info(pdev, "registered pinctrl driver\n");
#endif

    /* register gpio ranges */
    for (n = 0; n < soc->ngpioranges; n++) {
        pinctrl_add_gpio_range(pctl->pctldev, &soc->gpioranges[n]);
    }

    return 0;
}

/**
 * @brief 探针一个只用单一基址的直接 MMIO pinctrl 设备
 *
 * @details 从平台设备自带的设备树节点取出寄存器基址对应的虚拟地址，为全部 MPP
 *          控制项分配一份私有数据数组并把同一个基址逐项写入 `base` 成员，
 *          再把数组挂回 SoC 信息的 `control_data`，最后转调
 *          `mvebu_pinctrl_probe()` 完成建组、建功能与注册。
 *          适用于整片控制块地址连续、只需一个基址的简单 MMIO 布局。
 *
 * @param[in] pdev 平台设备，其平台数据必须已经挂好
 * @return 成功返回 0；基址取得失败返回相应错误码；私有数据数组分配失败返回
 *         `-ENOMEM`；其余情况透传 `mvebu_pinctrl_probe()` 的返回值
 *
 * @note 本函数在使用 `soc` 之前没有判断平台数据是否为空，而通用的
 *       `mvebu_pinctrl_probe()` 才做该检查，平台数据缺失时这里会先崩溃；
 *       另外实际取址走设备树映射，返回值不可能为错误指针，故其后的错误判断
 *       在生效分支上是恒假检查。属代码现状，本批仅登记不改。
 */
int mvebu_pinctrl_simple_mmio_probe(struct platform_device *pdev)
{
#if 0
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(&pdev->dev);
#else
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(pdev);
#endif
    struct mvebu_mpp_ctrl_data *mpp_data;
#if 0
    struct resource *res;
#endif
    void __iomem *base;
    int           i;

#if 0
    res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    base = devm_ioremap_resource(&pdev->dev, res);
#else
    virtual_addr_t va;
    vmm_device_tree_regmap(pdev->of_node, &va, 0);
    base = (void *)va;
#endif

    if (IS_ERR(base)) {
        return PTR_ERR(base);
    }

#if 0
    mpp_data = devm_kcalloc(&pdev->dev, soc->ncontrols, sizeof(*mpp_data),
#else
    mpp_data = devm_kcalloc(
        pdev, soc->ncontrols, sizeof(*mpp_data),
#endif
        GFP_KERNEL);

    if (!mpp_data) {
        return -ENOMEM;
    }

    for (i = 0; i < soc->ncontrols; i++) {
        mpp_data[i].base = base;
    }

    soc->control_data = mpp_data;

    return mvebu_pinctrl_probe(pdev);
}

/**
 * @brief 经由 regmap 读取指定引脚的 MPP 域当前取值
 *
 * @details 与直址版本同样的布局推导：用 `udiv32()` 取 `pid` 除以每寄存器 MPP
 *          数的商乘 4 得到寄存器字节偏移 `off`，用 `umod32()` 取余数乘 4
 *          得到位偏移 `shift`（Xvisor 移植以这两个库函数代替除法与取余运算符）。
 *          随后以 `off` 加上私有数据里的 `regmap.offset`
 *          作为寄存器地址调 `regmap_read()`，读失败直接上抛错误码，
 *          成功则把值右移 `shift` 位并按 `MVEBU_MPP_MASK` 截断取出 4 位域。
 *
 * @param[in]  data   MPP 控制项私有数据，本函数使用其 `regmap.map` 与
 *                    `regmap.offset` 两个成员
 * @param[in]  pid    引脚（MPP）编号
 * @param[out] config 存放读回的 MPP 设定值，仅低 4 位有意义
 * @return 读取成功返回 0；`regmap_read()` 失败返回其错误码
 */
int mvebu_regmap_mpp_ctrl_get(struct mvebu_mpp_ctrl_data *data, uint32_t pid, uint64_t *config)
{
#if 0
    unsigned off = (pid / MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = (pid % MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
#else
    unsigned off   = udiv32(pid, MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = umod32(pid, MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
#endif
    uint32_t val;
    int      err;

    err = regmap_read(data->regmap.map, data->regmap.offset + off, &val);

    if (err) {
        return err;
    }

    *config = (val >> shift) & MVEBU_MPP_MASK;

    return 0;
}

/**
 * @brief 经由 regmap 写入指定引脚的 MPP 域（带掩码的读改写）
 *
 * @details 仍用 `udiv32()` 与 `umod32()` 由 `pid` 推出字节偏移 `off` 和位偏移
 *          `shift`，然后调用 `regmap_update_bits()`：寄存器地址取私有数据的
 *          `regmap.offset` 加 `off`，掩码为 `MVEBU_MPP_MASK` 左移 `shift` 位，
 *          新值为 `config` 左移 `shift` 位。读改写与掩码合并都由 regmap 完成，
 *          其内部自旋锁同时保护同一 regmap 上的并发访问。
 *
 * @param[in] data   MPP 控制项私有数据，本函数使用其 `regmap.map` 与
 *                   `regmap.offset` 两个成员
 * @param[in] pid    引脚（MPP）编号
 * @param[in] config 要写入的 MPP 设定值，写入前左移到目标位域
 * @return 返回 `regmap_update_bits()` 的结果，成功为 0
 *
 * @note `config` 未先按 4 位掩码裁剪或与调用方核对，超出取值范围时高位虽被
 *       regmap 的掩码挡住而不会污染相邻 MPP 域（这点与直接 MMIO 版本不同），
 *       但写入结果与请求值不一致且没有任何告警。属代码现状，本批仅登记不改。
 */
int mvebu_regmap_mpp_ctrl_set(struct mvebu_mpp_ctrl_data *data, uint32_t pid, uint64_t config)
{
#if 0
    unsigned off = (pid / MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = (pid % MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
#else
    unsigned off   = udiv32(pid, MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
    unsigned shift = umod32(pid, MVEBU_MPPS_PER_REG) * MVEBU_MPP_BITS;
#endif

    return regmap_update_bits(data->regmap.map, data->regmap.offset + off, MVEBU_MPP_MASK << shift, config << shift);
}

/**
 * @brief 探针一个共用 syscon regmap 的简单 pinctrl 设备
 *
 * @details 先用系统控制块节点的 regmap 换取 regmap 句柄，失败即把错误指针转成
 *          错误码返回；随后按控制项个数分配私有数据数组，把同一个 regmap 句柄
 *          和调用方给定的寄存器起始偏移逐项写入 `regmap.map` 与
 *          `regmap.offset` 两个成员，挂回 SoC 信息的 `control_data`，
 *          最后转调 `mvebu_pinctrl_probe()` 完成建组、建功能与注册。
 *          适用于 MPP 寄存器与其它功能块共用一个 syscon 区域的 SoC，
 *          armada 系列板级驱动即由此入口进入通用框架。
 *
 * @param[in] pdev       平台设备，其平台数据必须已经挂好 `mvebu_pinctrl_soc_info`
 * @param[in] syscon_dev 持有 MPP 寄存器区域的系统控制块父设备
 * @param[in] offset     MPP 寄存器区在该 regmap 中的起始偏移，单位字节
 * @return 成功返回 0；regmap 取得失败返回相应错误码；私有数据数组分配失败返回
 *         `-ENOMEM`；其余情况透传 `mvebu_pinctrl_probe()` 的返回值
 *
 * @note 与 MMIO 版本探针相同，使用 `soc` 与 `syscon_dev` 之前都没有做空指针
 *       校验，平台数据或父设备缺失时会在本函数内先行解引用。
 *       属代码现状，本批仅登记不改。
 */
int mvebu_pinctrl_simple_regmap_probe(struct platform_device *pdev, struct device *syscon_dev, uint32_t offset)
{
#if 0
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(&pdev->dev);
#else
    struct mvebu_pinctrl_soc_info *soc = dev_get_platdata(pdev);
#endif
    struct mvebu_mpp_ctrl_data *mpp_data;
    struct regmap              *regmap;
    int                         i;

    regmap = syscon_node_to_regmap(syscon_dev->of_node);

    if (IS_ERR(regmap)) {
        return PTR_ERR(regmap);
    }

#if 0
    mpp_data = devm_kcalloc(&pdev->dev, soc->ncontrols, sizeof(*mpp_data),
#else
    mpp_data = devm_kcalloc(
        pdev, soc->ncontrols, sizeof(*mpp_data),
#endif
        GFP_KERNEL);

    if (!mpp_data) {
        return -ENOMEM;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < soc->ncontrols; i++) {
        mpp_data[i].regmap.map    = regmap;
        mpp_data[i].regmap.offset = offset;
    }

    soc->control_data = mpp_data;

    return mvebu_pinctrl_probe(pdev);
}
