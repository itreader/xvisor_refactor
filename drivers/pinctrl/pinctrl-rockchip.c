/**
 * @file drivers/pinctrl/pinctrl-rockchip.c
 * @brief 中文简要说明
 */
/*
 * Pinctrl driver for Rockchip SoCs
 *
 * Copyright (c) 2013 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * With some ideas taken from pinctrl-samsung:
 * Copyright (c) 2012 Samsung Electronics Co., Ltd.
 *      http://www.samsung.com
 * Copyright (c) 2012 Linaro Ltd
 *      http://www.linaro.org
 *
 * and pinctrl-at91:
 * Copyright (C) 2011-2012 Jean-Christophe PLAGNIOL-VILLARD <plagnioj@jcrosoft.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file pinctrl-rockchip.c
 * @author Heiko Stuebner (heiko@sntech.de)
 * @brief Rockchip 系列 SoC 引脚控制与 GPIO 复用驱动
 *
 * @details 本文件把一个 Rockchip SoC 的全部引脚描述为若干 GPIO bank，并在
 *          每个 bank 上提供 mux（功能复用）、drive strength（驱动强度）、
 *          pull（上下拉）、schmitt（施密特触发）、slew rate（转换速率）五类
 *          引脚属性的读写。主要结构与流程如下：
 *
 *          - 代际划分：`enum rockchip_pinctrl_type` 列出 PX30、RV1108、RK1808、
 *            RK2928、RK3066B、RK3128、RK3188、RK3288、RK3308、RK3366、RK3368、
 *            RK3399 十二种寄存器布局代际，每种代际的 bank 表在文件末尾以
 *            `struct rockchip_pin_bank` 数组给出，再由 `struct rockchip_pin_ctrl`
 *            汇总为一份 SoC 描述。
 *          - IOMUX 布局：每个 bank 有 4 组 iomux 寄存器源，`struct rockchip_iomux`
 *            用 type 位域（`IOMUX_GPIO_ONLY` 等）描述该组宽度与是否取自 PMU，
 *            offset 为负表示由 `rockchip_set_mux()` 按前面已定的 bank 自动累加。
 *            位域宽度有 2 位、3 位、4 位三种，且每寄存器容纳的引脚数可能是 8
 *            或 10，故偏移量计算分代际进行。
 *          - 驱动强度与上下拉：`struct rockchip_drv` 与 bank 的 pull_type 数组
 *            描述源选择，各代际另有一组 `*_calc_pull_reg_and_bit()` 与
 *            `*_calc_drv_reg_and_bit()` 回调算出 regmap、寄存器偏移与位偏移；
 *            实际档位由 `rockchip_perpin_drv_list` 与 `rockchip_pull_list` 两张
 *            索引表换算，写入的是表中下标而非物理量。
 *          - 重映射与路由：rv1108、rk3308、rk3328 等型号的 bank0 引脚复用域被
 *            拆散重排，由 `rockchip_get_recalced_mux()` 查 recalced 表；rk1808、
 *            px30、rk3328、rk3399 等型号部分功能需额外写一个路由寄存器，由
 *            `rockchip_get_mux_route()` 查 route 表并配合 route_mask 判定。
 *          - 设备树解析：`rockchip_pinctrl_parse_groups()` 与
 *            `rockchip_pinctrl_parse_functions()` 读取 rockchip,pins 属性，
 *            该属性是"bank 号、引脚号、功能号、可选配置 phandle"的四元组序列；
 *            第四个元素是配置节点的 phandle，由
 *            `pinconf_generic_parse_device_tree_config()` 就地解析成属性数组，
 *            之后 `rockchip_device_tree_node_to_map()` 再按节点名找回分组并
 *            生成一条复用映射加每引脚一条属性映射。
 *          - 双侧回调：pin control 侧提供 `rockchip_pctrl_ops`（分组与映射）、
 *            `rockchip_pmx_ops`（功能与 mux 设置）、`rockchip_pinconf_ops`
 *            （属性读写）；GPIO 侧提供 `rockchip_gpiolib_chip`，其方向与电平
 *            回调直接操作 bank 的 SWPORT 寄存器，并在设置方向时反向调用
 *            `pinctrl_gpio_direction_input()` 与
 *            `pinctrl_gpio_direction_output()` 复用 mux 路径。
 *          - 中断：bank 可携带 irq 与 EINT 映射，`rockchip_irq_demux()` 读取
 *            INT_STATUS 后按位展开为行内中断，`rockchip_irq_set_type()` 按
 *            边沿/电平与极性写 INTTYPE_LEVEL 与 INT_POLARITY，
 *            `rockchip_interrupts_register()` 为每个有 irq 的 bank 建立
 *            线性 irq_domain。
 *          - 注册：`rockchip_pinctrl_probe()` 依次取得 SoC 描述、解析设备树、
 *            注册 pin control 描述符、注册 GPIO 库与中断，`rockchip_get_bank_data()`
 *            负责单个 bank 的地址、时钟与中断号获取。
 *
 * @note 本文件保留了大量上游原始实现，它们被关在零恒假预处理分支内，实际生效
 *       分支改用 Xvisor 的设备模型与 regmap 接口；另有若干注释与原实现不符，
 *       例如把 recalced 表的三个寄存器语义字段说成"最小引脚/最大引脚"。
 *       属代码现状，本批仅登记不改。
 */

#include <linux/bitops.h>
#include <linux/clk.h>
#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/irqchip/chained_irq.h>
#include <linux/mfd/syscon.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
// #include <linux/rockchip/cpu.h>
#include <dt-bindings/pinctrl/rockchip.h>

#include "core.h"
#include "pinconf.h"

// undef DEBUG to suppress debug output
/*#define DEBUG*/
#undef DEBUG

#ifdef DEBUG
#define DPRINTF(fmt, ...) vmm_printf("\t[%s] " fmt, __PRETTY_FUNCTION__, ##__VA_ARGS__)
#else
#define DPRINTF(fmt, ...)
#endif

#define MODULE_DESC             "Rockchip pinctrl driver"
#define MODULE_AUTHOR           "Andy Dean"
#define MODULE_LICENSE          "GPL"
#define MODULE_IPRIORITY        (2)
#define MODULE_INIT             rockchip_pinctrl_drv_register
#define MODULE_EXIT             NULL

/* Required for some functions, avoid modifying those functions */
#define gpiochip_get_data(chip) container_of(chip, struct rockchip_pin_bank, gpio_chip);

/* GPIO control registers */
#define GPIO_SWPORT_DR          0x00
#define GPIO_SWPORT_DDR         0x04
#define GPIO_INTEN              0x30
#define GPIO_INTMASK            0x34
#define GPIO_INTTYPE_LEVEL      0x38
#define GPIO_INT_POLARITY       0x3c
#define GPIO_INT_STATUS         0x40
#define GPIO_INT_RAWSTATUS      0x44
#define GPIO_DEBOUNCE           0x48
#define GPIO_PORTS_EOI          0x4c
#define GPIO_EXT_PORT           0x50
#define GPIO_LS_SYNC            0x60

/**
 * @brief 引脚寄存器布局的代际标识
 *
 * @details 存于 `struct rockchip_pin_ctrl` 的 type 成员。mux 与驱动强度的差异已
 *          由 bank 表里的 iomux 标志位和各 cal_reg 回调表达，本枚举主要在
 *          `rockchip_get_pull()`、`rockchip_set_pull()` 与
 *          `rockchip_pinconf_pull_valid()` 里划分上下拉的寄存器语义，另有个别
 *          型号在休眠保存与尺寸检查时按它分支。
 *
 * - PX30：上下拉为 2 位域，mux 带 PMU 源与 4 位宽域
 * - RV1108：上下拉为 2 位域，bank1 引脚的重排由专用表给出
 * - RK1808：上下拉为 2 位域，mux 域宽 3 位且每寄存器 10 个引脚
 * - RK2928：上下拉只有"使用默认偏置"一个比特，rk3036 与 rk3066a 亦复用之
 * - RK3066B：完全不支持偏置，读写上下拉一律按禁用或报错处理
 * - RK3128：上下拉同 RK2928，另带重排表
 * - RK3188：上下拉为 2 位域，按 bank 分布跨多个寄存器
 * - RK3288：上下拉为 2 位域，另有少量路由表项；rk3228 与 rk3328 亦复用之
 * - RK3308：上下拉为 2 位域，bank0 与 bank1 引脚需重排
 * - RK3366：上下拉为 2 位域，驱动强度另有一组加强位
 * - RK3368：上下拉为 2 位域，寄存器按每 8 引脚两个分布
 * - RK3399：上下拉为 2 位域，GRF 与 PMU 分列，另有 8 引脚共享 2 位域的 bank
 */
enum rockchip_pinctrl_type {
    PX30,
    RV1108,
    RK1808,
    RK2928,
    RK3066B,
    RK3128,
    RK3188,
    RK3288,
    RK3308,
    RK3366,
    RK3368,
    RK3399,
};

/**
 * @brief IOMUX 寄存器变体编码
 *
 * @details 以下位标量被写入 `struct rockchip_iomux` 的 type 成员，用于把不同
 *          代际的复用寄存器差异压进一个整数：仅有 GPIO 功能、域宽 4 位、取自
 *          PMU 而非 GRF、该组无路由、域宽 3 位、8 个引脚共用 2 位域、寄存器须
 *          按 32 位写回。
 */
#define IOMUX_GPIO_ONLY      BIT(0)
#define IOMUX_WIDTH_4BIT     BIT(1)
#define IOMUX_SOURCE_PMU     BIT(2)
#define IOMUX_UNROUTED       BIT(3)
#define IOMUX_WIDTH_3BIT     BIT(4)
#define IOMUX_8WIDTH_2BIT    BIT(5)
#define IOMUX_WRITABLE_32BIT BIT(6)

/**
 * @struct rockchip_iomux
 * @brief 一个 bank 中某一路 iomux 寄存器源的描述
 *
 * - type：iomux 变体编码，取值为若干 IOMUX_ 前缀宏的按位或，0 表示未使用
 * - offset：该路寄存器相对本代际 mux 基址的字节偏移；初值为 -1 时由
 *            `rockchip_set_mux()` 依据前一个已定偏移的 bank 自动累加，
 *            显式给出初值则等于为后续 bank 的自动累加重设基准
 */
struct rockchip_iomux {
    int type;
    int offset;
};

/**
 * @brief 驱动强度寄存器变体
 *
 * @details 本枚举的下标即 `rockchip_perpin_drv_list` 第一维的索引，元素值是该
 *          档位在毫安表中的行号；`*_calc_drv_reg_and_bit()` 回调的返回值也取自
 *          本枚举，用于告诉上层应去电流表的哪一行取档位。
 *
 * - DRV_TYPE_IO_DEFAULT：默认域，档位为 2、4、8、12
 * - DRV_TYPE_IO_1V8_OR_3V0：1.8V 与 3.0V 共用同一域的引脚，档位为 3、6、9、12
 * - DRV_TYPE_IO_1V8_ONLY：仅 1.8V 域的引脚，档位为 5、10、15、20
 * - DRV_TYPE_IO_1V8_3V0_AUTO：1.8V 与 3.0V 自动识别的引脚，8 档从 4 到 18
 * - DRV_TYPE_IO_3V3_ONLY：仅 3.3V 域的引脚，8 档从 4 到 26
 * - DRV_TYPE_IO_WIDE_LEVEL：宽档距域，档位为 0、6、12、18，首档为零电流
 * - DRV_TYPE_IO_NARROW_LEVEL：窄档距域，档位为 4、8、12、16
 * - DRV_TYPE_MAX：本枚举元素个数，用作数组长度与合法性上界
 */
enum rockchip_pin_drv_type {
    DRV_TYPE_IO_DEFAULT = 0,
    DRV_TYPE_IO_1V8_OR_3V0,
    DRV_TYPE_IO_1V8_ONLY,
    DRV_TYPE_IO_1V8_3V0_AUTO,
    DRV_TYPE_IO_3V3_ONLY,
    DRV_TYPE_IO_WIDE_LEVEL,
    DRV_TYPE_IO_NARROW_LEVEL,
    DRV_TYPE_MAX
};

/**
 * @brief 上下拉寄存器变体
 *
 * @details 本枚举的下标即 `rockchip_pull_list` 第一维的索引，元素值是四种
 *          pin config 偏置常量在该代际 2 位域中的排列次序。
 *
 * - PULL_TYPE_IO_DEFAULT：依次为禁用、上拉、下拉、保持
 * - PULL_TYPE_IO_1V8_ONLY：1.8V 域次序不同，依次为禁用、下拉、禁用、上拉
 * - PULL_TYPE_MAX：本枚举元素个数
 */
enum rockchip_pin_pull_type {
    PULL_TYPE_IO_DEFAULT = 0,
    PULL_TYPE_IO_1V8_ONLY,
    PULL_TYPE_MAX
};

/**
 * @brief 扩展驱动强度寄存器的排布方式
 *
 * @details rk3366 在每个 bank 上另有一组扩展驱动位，
 *          `rk3366_calc_drv_extra_reg_and_bit()` 的返回值取自本枚举，
 *          上层据此决定扩展位的偏移与位宽如何计算。
 *
 * - DRV_TYPE_EXTRA_DEFAULT：该 bank 没有扩展驱动位
 * - DRV_TYPE_EXTRA_SAME_OFFSET：加强位与上拉驱动位共处同一寄存器，靠位偏移相差
 *                                两个比特来区分
 * - DRV_TYPE_EXTRA_SAME_BITS：加强位与上拉驱动位分处相邻的两个寄存器，但两者
 *                             在各自寄存器内的位偏移相同
 */
enum rockchip_pin_extra_drv_type {
    DRV_TYPE_EXTRA_DEFAULT = 0,
    DRV_TYPE_EXTRA_SAME_OFFSET,
    DRV_TYPE_EXTRA_SAME_BITS
};

/**
 * @struct rockchip_drv
 * @brief 一个 bank 中某一路驱动强度寄存器源的描述
 *
 * - drv_type：驱动强度变体，取值见 `enum rockchip_pin_drv_type`，决定去
 *             `rockchip_perpin_drv_list` 的哪一行取毫安档位
 * - offset：该路寄存器相对本代际驱动基址的字节偏移；初值为 -1 时由上层自动
 *           累加，显式给出初值则重设后续 bank 的累加基准；若该型号自带
 *           cal_drv 回调来算寄存器偏移，本成员可以忽略
 */
struct rockchip_drv {
    enum rockchip_pin_drv_type drv_type;
    int                        offset;
};

/**
 * @struct rockchip_pin_bank
 * @brief 一个 GPIO bank 的运行期实例，贯穿引脚控制与 GPIO 库两侧
 *
 * - reg_base：该 bank 的 GPIO 控制器寄存器基址，方向与电平访问直接走它
 * - regmap_pull：可选的独立 regmap，用于访问与主 GRF 分离的 PMU 上下拉寄存器
 * - clk：该 bank 的总线时钟，读写寄存器前需保持使能
 * - irq：该 bank 级联到中断控制器的父中断号，0 表示不支持中断
 * - saved_masks：休眠时保存的 GPIO_INTEN 原值，唤醒后原样写回
 * - pin_base：该 bank 第一个引脚的全局编号，由 pin_to_bank() 累加得出
 * - nr_pins：该 bank 的引脚个数，Rockchip 通常为 8 的倍数，也有 6 或 2 的 bank
 * - name：bank 名，如 gpio0、gpio1，与设备树子节点名一致
 * - bank_num：bank 序号，用于表达 SoC 上缺失的 bank 造成的空洞
 * - iomux：4 路 iomux 寄存器源描述，对应本 bank 内每 8 个引脚一组
 * - drv：4 路驱动强度寄存器源描述，对应本 bank 内每 8 个引脚一组
 * - pull_type：4 路上下拉的变体，对应本 bank 内每 8 个引脚一组
 * - valid：必要信息是否齐全，取得寄存器基址后置真，注册 GPIO 时据此跳过
 * - of_node：该 bank 的设备树节点
 * - drvdata：回指所属的 `struct rockchip_pinctrl` 全局描述
 * - domain：该 bank 的 irq_domain，用于把 bank 内引脚号映射为 Linux 中断号
 * - gpio_chip：注册进 GPIO 库的芯片实例，本结构是它的容器
 * - grange：该 bank 在 pin control 与 GPIO 库之间的引脚号范围换算
 * - slock：保护该 bank 寄存器读改写的裸自旋锁
 * - toggle_edge_mode：双沿触发模式下记录的当前电平，用于第二次边沿的判定
 * - recalced_mask：位掩码，标记本 bank 中哪些引脚的 mux 域需要查 recalced 表
 * - route_mask：位掩码，标记本 bank 中哪些引脚的某些功能需要额外写路由寄存器
 */
struct rockchip_pin_bank {
    void __iomem               *reg_base;
    struct regmap              *regmap_pull;
    struct clk                 *clk;
    int                         irq;
    uint32_t                    saved_masks;
    uint32_t                    pin_base;
    uint8_t                     nr_pins;
    char                       *name;
    uint8_t                     bank_num;
    struct rockchip_iomux       iomux[4];
    struct rockchip_drv         drv[4];
    enum rockchip_pin_pull_type pull_type[4];
    bool                        valid;
    struct device_node         *of_node;
    struct rockchip_pinctrl    *drvdata;
    struct irq_domain          *domain;
    struct gpio_chip            gpio_chip;
    struct pinctrl_gpio_range   grange;
    raw_spinlock_t              slock;
    uint32_t                    toggle_edge_mode;
    uint32_t                    recalced_mask;
    uint32_t                    route_mask;
};

#define PIN_BANK(id, pins, label)                                                                                                                    \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux = {                                                                                                                                   \
            {.offset = -1},                                                                                                                          \
            {.offset = -1},                                                                                                                          \
            {.offset = -1},                                                                                                                          \
            {.offset = -1},                                                                                                                          \
        },                                                                                                                                           \
    }

#define PIN_BANK_IOMUX_FLAGS(id, pins, label, iom0, iom1, iom2, iom3)                                                                                \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux = {                                                                                                                                   \
            {.type = iom0, .offset = -1},                                                                                                            \
            {.type = iom1, .offset = -1},                                                                                                            \
            {.type = iom2, .offset = -1},                                                                                                            \
            {.type = iom3, .offset = -1},                                                                                                            \
        },                                                                                                                                           \
    }

#define PIN_BANK_DRV_FLAGS(id, pins, label, type0, type1, type2, type3)                                                                              \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
        },                                                                                                                                       \
        .drv = {                                                                                                                                     \
            {.drv_type = type0, .offset = -1},                                                                                                       \
            {.drv_type = type1, .offset = -1},                                                                                                       \
            {.drv_type = type2, .offset = -1},                                                                                                       \
            {.drv_type = type3, .offset = -1},                                                                                                       \
        },                                                                                                                                           \
    }

#define PIN_BANK_DRV_FLAGS_PULL_FLAGS(id, pins, label, drv0, drv1, drv2, drv3, pull0, pull1, pull2, pull3)                                           \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
                {.offset = -1},                                                                                                                      \
        },                                                                                                                                       \
        .drv =                                                                                                                                       \
            {                                                                                                                                        \
                {.drv_type = drv0, .offset = -1},                                                                                                    \
                {.drv_type = drv1, .offset = -1},                                                                                                    \
                {.drv_type = drv2, .offset = -1},                                                                                                    \
                {.drv_type = drv3, .offset = -1},                                                                                                    \
            },                                                                                                                                       \
        .pull_type[0] = pull0, .pull_type[1] = pull1, .pull_type[2] = pull2, .pull_type[3] = pull3,                                                  \
    }

#define PIN_BANK_IOMUX_DRV_FLAGS(id, pins, label, iom0, iom1, iom2, iom3, drv0, drv1, drv2, drv3)                                                    \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.type = iom0, .offset = -1},                                                                                                        \
                {.type = iom1, .offset = -1},                                                                                                        \
                {.type = iom2, .offset = -1},                                                                                                        \
                {.type = iom3, .offset = -1},                                                                                                        \
        },                                                                                                                                       \
        .drv = {                                                                                                                                     \
            {.drv_type = drv0, .offset = -1},                                                                                                        \
            {.drv_type = drv1, .offset = -1},                                                                                                        \
            {.drv_type = drv2, .offset = -1},                                                                                                        \
            {.drv_type = drv3, .offset = -1},                                                                                                        \
        },                                                                                                                                           \
    }

#define PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(id, pins, label, iom0, iom1, iom2, iom3, offset0, offset1, offset2, offset3, drv0, drv1, drv2, drv3)   \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.type = iom0, .offset = offset0},                                                                                                   \
                {.type = iom1, .offset = offset1},                                                                                                   \
                {.type = iom2, .offset = offset2},                                                                                                   \
                {.type = iom3, .offset = offset3},                                                                                                   \
        },                                                                                                                                       \
        .drv = {                                                                                                                                     \
            {.drv_type = drv0, .offset = -1},                                                                                                        \
            {.drv_type = drv1, .offset = -1},                                                                                                        \
            {.drv_type = drv2, .offset = -1},                                                                                                        \
            {.drv_type = drv3, .offset = -1},                                                                                                        \
        },                                                                                                                                           \
    }

#define PIN_BANK_IOMUX_FLAGS_DRV_FLAGS_OFFSET(id, pins, label, iom0, iom1, iom2, iom3, drv0, drv1, drv2, drv3, offset0, offset1, offset2, offset3)   \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.type = iom0, .offset = -1},                                                                                                        \
                {.type = iom1, .offset = -1},                                                                                                        \
                {.type = iom2, .offset = -1},                                                                                                        \
                {.type = iom3, .offset = -1},                                                                                                        \
        },                                                                                                                                       \
        .drv = {                                                                                                                                     \
            {.drv_type = drv0, .offset = offset0},                                                                                                   \
            {.drv_type = drv1, .offset = offset1},                                                                                                   \
            {.drv_type = drv2, .offset = offset2},                                                                                                   \
            {.drv_type = drv3, .offset = offset3},                                                                                                   \
        },                                                                                                                                           \
    }

#define PIN_BANK_IOMUX_FLAGS_DRV_FLAGS_OFFSET_PULL_FLAGS(                                                                                            \
    id, pins, label, iom0, iom1, iom2, iom3, drv0, drv1, drv2, drv3, offset0, offset1, offset2, offset3, pull0, pull1, pull2, pull3)                 \
    {                                                                                                                                                \
        .bank_num = id, .nr_pins = pins, .name = label,                                                                                              \
        .iomux =                                                                                                                                     \
            {                                                                                                                                        \
                {.type = iom0, .offset = -1},                                                                                                        \
                {.type = iom1, .offset = -1},                                                                                                        \
                {.type = iom2, .offset = -1},                                                                                                        \
                {.type = iom3, .offset = -1},                                                                                                        \
        },                                                                                                                                       \
        .drv =                                                                                                                                       \
            {                                                                                                                                        \
                {.drv_type = drv0, .offset = offset0},                                                                                               \
                {.drv_type = drv1, .offset = offset1},                                                                                               \
                {.drv_type = drv2, .offset = offset2},                                                                                               \
                {.drv_type = drv3, .offset = offset3},                                                                                               \
            },                                                                                                                                       \
        .pull_type[0] = pull0, .pull_type[1] = pull1, .pull_type[2] = pull2, .pull_type[3] = pull3,                                                  \
    }

/**
 * @struct rockchip_mux_recalced_data
 * @brief 重排引脚的 iomux 域位置，用于 bank 内引脚与寄存器位域不对齐的型号
 *
 * @details rv1108、rk3128、rk3308、rk3328 等型号的 bank1（或 bank0）里，引脚
 *          不再按每 8 个一组顺序排布，而是 16 个引脚挤进同一个 32 位寄存器，
 *          有的还落在 GRF 之外的独立偏移上。`rockchip_get_recalced_mux()` 会
 *          线性查本表命中后直接返回其中记录的寄存器与位偏移。
 *
 * - num：bank 序号，对应 `rockchip_pin_bank` 的 bank_num
 * - pin：该 bank 内的引脚序号
 * - reg：该引脚 mux 域的寄存器字节偏移
 * - bit：mux 域在寄存器内的起始位
 * - mask：mux 域的取值掩码，右移 bit 位后按它截断
 */
struct rockchip_mux_recalced_data {
    uint8_t  num;
    uint8_t  pin;
    uint32_t reg;
    uint8_t  bit;
    uint8_t  mask;
};

/**
 * @struct rockchip_mux_route_data
 * @brief 需要额外写一个功能选择寄存器的引脚功能项
 *
 * @details rk1808、px30、rk3128、rk3228、rk3308、rk3288、rk3328、rk3399 上，
 *          某些引脚的某些功能（多为串口、I2C、PWM 的 m0/m1/m2 变体）不能只靠
 *          bank 的 mux 域选中，还要在 GRF 或 PMU 的另一处寄存器里置上对应位。
 *          `rockchip_get_mux_route()` 以 bank 号、引脚号、功能号三元组线性查表，
 *          命中后把 route_offset 与 route_val 交给调用者直接写入。
 *
 * - bank_num：bank 序号，对应 `rockchip_pin_bank` 的 bank_num
 * - pin：该 bank 内的引脚序号，部分型号用它参与组内序号的换算
 * - func：mux 功能号，即写入 bank mux 域的那个值
 * - route_offset：功能选择寄存器的字节偏移，偏移的解释基准与本次写选用的
 *                  regmap 一致，即 GRF 或 PMU 各自独立编号
 * - route_val：按 regmap_write 原样写入该寄存器的完整值，遵循 Rockchip 高 16 位
 *              作写使能、低 16 位作选择值的惯例，因此表项多为位号加 16 后再取位的写法
 */
struct rockchip_mux_route_data {
    uint8_t  bank_num;
    uint8_t  pin;
    uint8_t  func;
    uint32_t route_offset;
    uint32_t route_val;
};

/**
 * @struct rockchip_pin_ctrl
 * @brief 一款 SoC 的引脚控制静态描述，含 bank 表、基址与代际专属回调
 *
 * @details 文件末尾每个型号都定义一份本结构。`rockchip_pinctrl_get_soc_data()`
 *          在探针时取出它，先跑 ctrl_data_re_init 补表，再按 grf 与 pmu 两套
 *          基址遍历 bank 与每 bank 的 4 组源，把 offset 仍为负的项填成实际字节
 *          偏移，同时累加出全局引脚编号。
 *
 * - pin_banks：该型号的 bank 描述数组
 * - nr_banks：bank 数量
 * - nr_pins：引脚总数，初始化时从 0 起由各 bank 的 nr_pins 逐个累加得出
 * - label：型号标签，用于在多个兼容串指向同一 ctrl 时区分具体修订
 * - type：寄存器布局代际，取值见 `enum rockchip_pinctrl_type`，决定上下拉、
 *         驱动强度等走哪条通用算法
 * - grf_mux_offset：GRF 侧 mux 自动累加的起始偏移
 * - pmu_mux_offset：PMU 侧 mux 自动累加的起始偏移
 * - grf_drv_offset：GRF 侧驱动强度自动累加的起始偏移
 * - pmu_drv_offset：PMU 侧驱动强度自动累加的起始偏移
 * - iomux_recalced：重排引脚表，可为空
 * - niomux_recalced：重排表的条目数
 * - iomux_routes：需额外写功能选择寄存器的路由表，可为空
 * - niomux_routes：路由表的条目数
 * - ctrl_data_re_init：按运行期识别出的修订版本重填上述两张表的回调
 * - soc_data_init：该型号特有的初始化钩子，在注册前调用一次
 * - pull_calc_reg：算出上下拉的 regmap、寄存器偏移与位偏移的回调
 * - drv_calc_reg：算出驱动强度的 regmap、寄存器偏移与位偏移，并返回档位行号
 * - drv_calc_extra_reg：算出 rk3366 一类型号扩展驱动位的回调
 * - schmitt_calc_reg：算出施密特触发使能位的回调
 * - slew_rate_calc_reg：算出转换速率选择位的回调
 */
struct rockchip_pin_ctrl {
    struct rockchip_pin_bank          *pin_banks;
    uint32_t                           nr_banks;
    uint32_t                           nr_pins;
    char                              *label;
    enum rockchip_pinctrl_type         type;
    int                                grf_mux_offset;
    int                                pmu_mux_offset;
    int                                grf_drv_offset;
    int                                pmu_drv_offset;
    struct rockchip_mux_recalced_data *iomux_recalced;
    uint32_t                           niomux_recalced;
    struct rockchip_mux_route_data    *iomux_routes;
    uint32_t                           niomux_routes;

    int (*ctrl_data_re_init)(struct rockchip_pin_ctrl *ctrl);

    int (*soc_data_init)(struct rockchip_pinctrl *info);

    void (*pull_calc_reg)(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit);
    enum rockchip_pin_drv_type (*drv_calc_reg)(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit);
    enum rockchip_pin_extra_drv_type (*drv_calc_extra_reg)(
        struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit);
    int (*schmitt_calc_reg)(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit);
    int (*slew_rate_calc_reg)(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit);
};

/**
 * @struct rockchip_pin_config
 * @brief 单个引脚在某个引脚组里附带的 pin config 设定
 *
 * - func：该引脚在此组中要使用的 mux 功能号
 * - configs：pin config 值数组，元素为 PIN_CONFIG_ 前缀的编码常量
 * - nconfigs：configs 的元素个数，为 0 时本项只描述功能不带属性
 */
struct rockchip_pin_config {
    uint32_t  func;
    uint64_t *configs;
    uint32_t  nconfigs;
};

/**
 * @struct rockchip_pin_group
 * @brief 设备树里一个引脚子节点展开成的引脚组
 *
 * @details 由 `rockchip_pinctrl_parse_groups()` 逐节点填充，名字直接取设备树
 *          子节点名，因此 `pinctrl_name_to_group()` 与
 *          `rockchip_device_tree_node_to_map()` 都以节点名作为查找键。
 *
 * - name：组名，用于按名查找该组
 * - npins：组内引脚个数，等于设备树 rockchip,pins 属性的四元组条目数
 * - pins：组内引脚的全局编号数组，编号由各 bank 的 pin_base 累加而来
 * - data：与 pins 一一对应的配置数组，每项含该引脚的功能号与可选的 pin config
 */
struct rockchip_pin_group {
    const char                 *name;
    uint32_t                    npins;
    uint32_t                   *pins;
    struct rockchip_pin_config *data;
};

/**
 * @struct rockchip_pmx_func
 * @brief 注册给 pin multiplexer 的一个复用功能
 *
 * @details `rockchip_pinctrl_parse_functions()` 用函数名在设备树根节点的子节点
 *          里检索同名分组，把匹配到的分组名逐个挂进 groups。
 *
 * - name：功能名，例如 uart0、i2c1，用作选择功能时的查找键
 * - groups：提供该功能的引脚组名字数组，是指向各分组 name 成员的指针而非副本
 * - ngroups：groups 的元素个数
 */
struct rockchip_pmx_func {
    const char  *name;
    const char **groups;
    uint8_t      ngroups;
};

/**
 * @struct rockchip_pinctrl
 * @brief 一个引脚控制器实例的运行期状态，是所有回调取数据的根
 *
 * @details 探针时分配并填好，之后作为 pinctrl 设备的 drvdata 由
 *          `pinctrl_dev_get_drvdata()` 取回，本文件几乎所有回调的第一条
 *          可执行语句都是这次取回。
 *
 * - regmap_base：主系统控制器（GRF 或 SOC 全局寄存器）的 regmap，mux、驱动
 *                强度、施密特与转换速率的写操作默认走它
 * - reg_size：主 regmap 覆盖的寄存器字节长度，由设备树 reg 属性得出
 * - regmap_pull：上下拉专用 regmap，仅个别型号与 regmap_base 不同
 * - regmap_pmu：电源管理域 regmap，iomux 源带 PMU 标志时改走它
 * - dev：本实例对应的设备对象，用于打印与错误返回
 * - ctrl：指向本型号的 `struct rockchip_pin_ctrl` 静态描述，bank 表即由它持有
 * - pctl：注册到 pin control 框架的描述符，含引脚总数与三组回调指针
 * - pctl_dev：框架注册后返回的句柄，GPIO 与中断侧反向调用时使用
 * - groups：设备树解析出的引脚组数组
 * - ngroups：groups 的元素个数
 * - functions：设备树解析出的复用功能数组
 * - nfunctions：functions 的元素个数
 */
struct rockchip_pinctrl {
    struct regmap             *regmap_base;
    int                        reg_size;
    struct regmap             *regmap_pull;
    struct regmap             *regmap_pmu;
    struct device             *dev;
    struct rockchip_pin_ctrl  *ctrl;
    struct pinctrl_desc        pctl;
    pinctrl_device_t          *pctl_dev;
    struct rockchip_pin_group *groups;
    uint32_t                   ngroups;
    struct rockchip_pmx_func  *functions;
    uint32_t                   nfunctions;
};

#if 0
static struct regmap_config rockchip_regmap_config = {
    .reg_bits = 32,
    .val_bits = 32,
    .reg_stride = 4,
};
#endif

/**
 * @brief 按组名在已解析的分组表里线性查找分组
 *
 * @details 分组名直接来自设备树子节点名，所以调用方传的都是节点名。匹配用
 *          `strcmp()` 逐项比较 `info->groups` 中每一项的 name，命中即返回该项
 *          地址，未命中返回空指针。
 *
 * @param[in] info 引脚控制器实例，使用其 groups 与 ngroups
 * @param[in] name 待查找的分组名
 * @return 命中时返回该分组的常量指针；未命中返回空指针
 */
static inline const struct rockchip_pin_group *pinctrl_name_to_group(const struct rockchip_pinctrl *info, const char *name)
{
    int i;

    for (i = 0; i < info->ngroups; i++) {
        if (!strcmp(info->groups[i].name, name)) {
            return &info->groups[i];
        }
    }

    return NULL;
}

/**
 * @brief 由全局引脚号定位所属的 GPIO bank
 *
 * @details 各 bank 的 pin_base 在 SoC 数据初始化时按 nr_pins 连续累加，因此
 *          引脚号落在哪个 bank 只需从表头起逐个比较"pin_base 加 nr_pins"这个
 *          上界，直到 pin 小于该上界为止。
 *
 * @param[in] info 引脚控制器实例，使用其 ctrl 指向的 bank 表
 * @param[in] pin  全局引脚号，须小于引脚总数
 * @return 该引脚所属 bank 的指针
 *
 * @note 循环没有对 nr_banks 做上界检查，传入不小于引脚总数的引脚号会越过数组
 *       末尾继续读取；调用方 `rockchip_pmx_set()` 只保证 pin 来自已解析的分组
 *       表，未再校验。属代码现状，本批仅登记不改。
 */
static struct rockchip_pin_bank *pin_to_bank(struct rockchip_pinctrl *info, unsigned pin)
{
    struct rockchip_pin_bank *b = info->ctrl->pin_banks;

    while (pin >= (b->pin_base + b->nr_pins)) {
        b++;
    }

    return b;
}

/**
 * @brief 由 bank 序号定位对应的 bank 实例
 *
 * @details bank_num 是 SoC 手册上的编号，允许存在空洞，所以不能直接当数组下标
 *          用；本函数遍历 ctrl->pin_banks 比较每一项的 bank_num 成员。
 *
 * @param[in] info 引脚控制器实例，使用其 ctrl 指向的 bank 表与 nr_banks
 * @param[in] num  待查找的 bank 序号
 * @return 命中时返回该 bank 的指针；未命中返回带 -EINVAL 的错误指针，
 *         调用方须用 `IS_ERR()` 判定
 */
static struct rockchip_pin_bank *bank_num_to_bank(struct rockchip_pinctrl *info, unsigned num)
{
    struct rockchip_pin_bank *b = info->ctrl->pin_banks;
    int                       i;

    for (i = 0; i < info->ctrl->nr_banks; i++, b++) {
        if (b->bank_num == num) {
            return b;
        }
    }

    return ERR_PTR(-EINVAL);
}

/*
 * Pinctrl_ops handling
 */

/**
 * @brief 报告本控制器已注册的引脚组个数
 *
 * @details 分组由设备树解析阶段一次性建好，本回调只把解析结果计数转交给
 *          pin control 框架，作为后续按序号枚举分组的上界。
 *
 * @param[in] pctldev 框架侧的 pin control 设备句柄，从中取回本驱动的实例数据
 * @return 已注册的分组个数，即 `rockchip_pinctrl` 的 ngroups 成员
 */
static int rockchip_get_groups_count(pinctrl_device_t *pctldev)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    return info->ngroups;
}

/**
 * @brief 按分组序号返回该分组的名称
 *
 * @param[in] pctldev  框架侧的 pin control 设备句柄
 * @param[in] selector 分组序号，取值由 `rockchip_get_groups_count()` 给出
 * @return 分组名字符串，指向 `rockchip_pin_group` 的 name 成员，即设备树子节点名
 *
 * @note 本函数不校验 selector 是否越过 ngroups，直接以它作数组下标；框架约定
 *       序号来自上一次计数回调，故未额外检查。属代码现状，本批仅登记不改。
 */
static const char *rockchip_get_group_name(pinctrl_device_t *pctldev, unsigned selector)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    return info->groups[selector].name;
}

/**
 * @brief 按分组序号取出该组的引脚号表
 *
 * @details 先比较 selector 与 ngroups 做上界检查，再把分组里的 pins 数组首地址
 *          与 npins 计数原样交给调用者，返回的是驱动内部存储的指针而非副本，
 *          因此调用方不得修改也不得释放。
 *
 * @param[in]  pctldev  框架侧的 pin control 设备句柄
 * @param[in]  selector 分组序号
 * @param[out] pins     接收该组全局引脚编号数组首地址
 * @param[out] npins    接收该组引脚个数
 * @return 成功返回 0；序号越界返回 -EINVAL
 */
static int rockchip_get_group_pins(pinctrl_device_t *pctldev, unsigned selector, const unsigned **pins, unsigned *npins)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    if (selector >= info->ngroups) {
        return -EINVAL;
    }

    *pins  = info->groups[selector].pins;
    *npins = info->groups[selector].npins;

    return 0;
}

/**
 * @brief 把一个设备树引脚子节点展开成 pin control 状态映射表
 *
 * @details 子节点名即分组名、父节点名即功能名，所以本函数先以节点名调
 *          `pinctrl_name_to_group()` 找回分组，找不到直接报 -EINVAL。随后一次
 *          分配"1 个复用映射加分组内每引脚一个属性映射"共 map_num 项：
 *          第 0 项写成 PIN_MAP_TYPE_MUX_GROUP，功能名取父节点名、分组名取本
 *          节点名，取到父节点后立即释放其引用；其后各项从第 1 项起写成
 *          PIN_MAP_TYPE_CONFIGS_PIN，引脚名由 `pin_get_name()` 按全局编号换算，
 *          属性值与条数分别复制分组数据项里的 configs 与 nconfigs。
 *
 * @param[in]  pctldev  框架侧的 pin control 设备句柄，同时用作委托分配的宿主设备
 * @param[in]  np       描述单个引脚组的设备树子节点
 * @param[out] map      接收新分配的映射表首地址
 * @param[out] num_maps 接收映射表条目数
 * @return 成功返回 0；分组未找到或父节点缺失返回 -EINVAL；内存不足返回 -ENOMEM
 *
 * @note 映射表用委托分配，但取父节点失败时函数自行释放并已写回 map 与
 *       num_maps 两个出参，框架若按已公布的表再次释放会二次释放；另外分组内
 *       属性条数为 0 的引脚仍会占去一个属性映射项。属代码现状，本批仅登记不改。
 */
static int rockchip_device_tree_node_to_map(pinctrl_device_t *pctldev, struct device_node *np, struct pinctrl_map **map, unsigned *num_maps)
{
    struct rockchip_pinctrl         *info = pinctrl_dev_get_drvdata(pctldev);
    const struct rockchip_pin_group *grp;
    struct pinctrl_map              *new_map;
    struct device_node              *parent;
    int                              map_num = 1;
    int                              i;

    /*
     * first find the group of this node and check if we need to create
     * config maps for pins
     */
    grp = pinctrl_name_to_group(info, np->name);

    if (!grp) {
        dev_err(info->dev, "unable to find group for node %s\n", np->name);
        return -EINVAL;
    }

    map_num += grp->npins;
    new_map = devm_kzalloc(pctldev->dev, sizeof(*new_map) * map_num, GFP_KERNEL);

    if (!new_map) {
        return -ENOMEM;
    }

    *map      = new_map;
    *num_maps = map_num;

    /* create mux map */
    parent    = of_get_parent(np);

    if (!parent) {
        devm_kfree(pctldev->dev, new_map);
        return -EINVAL;
    }

    new_map[0].type              = PIN_MAP_TYPE_MUX_GROUP;
    new_map[0].data.mux.function = parent->name;
    new_map[0].data.mux.group    = np->name;
    of_node_put(parent);

    /* create config map */
    new_map++;

    for (i = 0; i < grp->npins; i++) {
        new_map[i].type                      = PIN_MAP_TYPE_CONFIGS_PIN;
        new_map[i].data.configs.group_or_pin = pin_get_name(pctldev, grp->pins[i]);
        new_map[i].data.configs.configs      = grp->data[i].configs;
        new_map[i].data.configs.num_configs  = grp->data[i].nconfigs;
    }

    dev_dbg(pctldev->dev, "maps: function %s group %s num %d\n", (*map)->data.mux.function, (*map)->data.mux.group, map_num);

    return 0;
}

/**
 * @brief 释放由节点展开出的映射表，本驱动实现为空函数
 *
 * @details 映射表用委托分配挂在 pin control 设备上，随设备生命周期自动回收，
 *          因此这里什么都不做，只保留框架要求的回调形状。
 *
 * @param[in] pctldev  框架侧的 pin control 设备句柄，本函数未使用
 * @param[in] map      待释放的映射表首地址，本函数未使用
 * @param[in] num_maps 映射表条目数，本函数未使用
 */
static void rockchip_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps) {}

static const struct pinctrl_ops rockchip_pctrl_ops = {
    .get_groups_count = rockchip_get_groups_count,
    .get_group_name   = rockchip_get_group_name,
    .get_group_pins   = rockchip_get_group_pins,
    .dt_node_to_map   = rockchip_device_tree_node_to_map,
    .dt_free_map      = rockchip_device_tree_free_map,
};

/*
 * Hardware access
 */

static struct rockchip_mux_recalced_data rv1108_mux_recalced_data[] = {
    {.num = 1, .pin = 0, .reg = 0x418, .bit = 0,  .mask = 0x3},
    {.num = 1, .pin = 1, .reg = 0x418, .bit = 2,  .mask = 0x3},
    {.num = 1, .pin = 2, .reg = 0x418, .bit = 4,  .mask = 0x3},
    {.num = 1, .pin = 3, .reg = 0x418, .bit = 6,  .mask = 0x3},
    {.num = 1, .pin = 4, .reg = 0x418, .bit = 8,  .mask = 0x3},
    {.num = 1, .pin = 5, .reg = 0x418, .bit = 10, .mask = 0x3},
    {.num = 1, .pin = 6, .reg = 0x418, .bit = 12, .mask = 0x3},
    {.num = 1, .pin = 7, .reg = 0x418, .bit = 14, .mask = 0x3},
    {.num = 1, .pin = 8, .reg = 0x41c, .bit = 0,  .mask = 0x3},
    {.num = 1, .pin = 9, .reg = 0x41c, .bit = 2,  .mask = 0x3},
};

static struct rockchip_mux_recalced_data rk3128_mux_recalced_data[] = {
    {.num = 2, .pin = 20, .reg = 0xe8, .bit = 0,  .mask = 0x7},
    {.num = 2, .pin = 21, .reg = 0xe8, .bit = 4,  .mask = 0x7},
    {.num = 2, .pin = 22, .reg = 0xe8, .bit = 8,  .mask = 0x7},
    {.num = 2, .pin = 23, .reg = 0xe8, .bit = 12, .mask = 0x7},
    {.num = 2, .pin = 24, .reg = 0xd4, .bit = 12, .mask = 0x7},
};

static struct rockchip_mux_recalced_data rk3308_mux_recalced_data[] = {
    {.num = 1, .pin = 14, .reg = 0x28, .bit = 12, .mask = 0xf},
    {.num = 1, .pin = 15, .reg = 0x2c, .bit = 0,  .mask = 0x3},
    {.num = 1, .pin = 18, .reg = 0x30, .bit = 4,  .mask = 0xf},
    {.num = 1, .pin = 19, .reg = 0x30, .bit = 8,  .mask = 0xf},
    {.num = 1, .pin = 20, .reg = 0x30, .bit = 12, .mask = 0xf},
    {.num = 1, .pin = 21, .reg = 0x34, .bit = 0,  .mask = 0xf},
    {.num = 1, .pin = 22, .reg = 0x34, .bit = 4,  .mask = 0xf},
    {.num = 1, .pin = 23, .reg = 0x34, .bit = 8,  .mask = 0xf},
    {.num = 3, .pin = 12, .reg = 0x68, .bit = 8,  .mask = 0xf},
    {.num = 3, .pin = 13, .reg = 0x68, .bit = 12, .mask = 0xf},
};

#if 0
static struct rockchip_mux_recalced_data rk3308b_mux_recalced_data[] = {
    {
        .num = 1,
        .pin = 14,
        .reg = 0x28,
        .bit = 12,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 15,
        .reg = 0x2c,
        .bit = 0,
        .mask = 0x3
    }, {
        .num = 1,
        .pin = 18,
        .reg = 0x30,
        .bit = 4,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 19,
        .reg = 0x30,
        .bit = 8,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 20,
        .reg = 0x30,
        .bit = 12,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 21,
        .reg = 0x34,
        .bit = 0,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 22,
        .reg = 0x34,
        .bit = 4,
        .mask = 0xf
    }, {
        .num = 1,
        .pin = 23,
        .reg = 0x34,
        .bit = 8,
        .mask = 0xf
    }, {
        .num = 3,
        .pin = 12,
        .reg = 0x68,
        .bit = 8,
        .mask = 0xf
    }, {
        .num = 3,
        .pin = 13,
        .reg = 0x68,
        .bit = 12,
        .mask = 0xf
    }, {
        .num = 2,
        .pin = 2,
        .reg = 0x608,
        .bit = 0,
        .mask = 0x7
    }, {
        .num = 2,
        .pin = 3,
        .reg = 0x608,
        .bit = 4,
        .mask = 0x7
    }, {
        .num = 2,
        .pin = 16,
        .reg = 0x610,
        .bit = 8,
        .mask = 0x7
    }, {
        .num = 3,
        .pin = 10,
        .reg = 0x610,
        .bit = 0,
        .mask = 0x7
    }, {
        .num = 3,
        .pin = 11,
        .reg = 0x610,
        .bit = 4,
        .mask = 0x7
    },
};
#endif

static struct rockchip_mux_recalced_data rk3328_mux_recalced_data[] = {
    {.num = 2, .pin = 12, .reg = 0x24, .bit = 8,  .mask = 0x3},
    {.num = 2, .pin = 15, .reg = 0x28, .bit = 0,  .mask = 0x7},
    {.num = 2, .pin = 23, .reg = 0x30, .bit = 14, .mask = 0x3},
};

/**
 * @brief 用重排表覆盖某引脚 mux 域的寄存器偏移、位偏移与掩码
 *
 * @details 只有 bank 的 recalced_mask 置了对应引脚位时才被调用。函数以 bank 号
 *          与引脚号为二元组线性扫描 ctrl 的 iomux_recalced 表，命中后把表项的
 *          寄存器偏移、掩码与位偏移写回三个出参，从而替掉调用者按通用布局算出
 *          的那组值。
 *
 * @param[in]  bank 引脚所属 bank，提供 bank_num 与 nr_pins 上下文
 * @param[in]  pin  bank 内引脚序号
 * @param[out] reg  命中的 mux 寄存器字节偏移
 * @param[out] bit  命中的 mux 域起始位
 * @param[out] mask 命中的 mux 域取值掩码
 *
 * @note 表中查不到时函数直接返回，三个出参保留调用者原先按通用布局算出的值，
 *       于是重排引脚会被当成普通引脚写错寄存器位；recalced_mask 由 SoC 初始化
 *       代码按表逐项置位，故正常路径不会走到这一支。属代码现状，本批仅登记不改。
 */
static void rockchip_get_recalced_mux(struct rockchip_pin_bank *bank, int pin, int *reg, uint8_t *bit, int *mask)
{
    struct rockchip_pinctrl           *info = bank->drvdata;
    struct rockchip_pin_ctrl          *ctrl = info->ctrl;
    struct rockchip_mux_recalced_data *data;
    int                                i;

    for (i = 0; i < ctrl->niomux_recalced; i++) {
        data = &ctrl->iomux_recalced[i];

        if (data->num == bank->bank_num && data->pin == pin) {
            break;
        }
    }

    if (i >= ctrl->niomux_recalced) {
        return;
    }

    *reg  = data->reg;
    *mask = data->mask;
    *bit  = data->bit;
}

static struct rockchip_mux_route_data rk1808_mux_route_data[] = {
    {
     /* i2c2m0_sda */
        .bank_num     = 3,
     .pin          = 12,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 3),
     },
    {
     /* i2c2m1_sda */
        .bank_num     = 1,
     .pin          = 13,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 3) | BIT(3),
     },
    {
     /* spi2m0_miso */
        .bank_num     = 1,
     .pin          = 6,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 4),
     },
    {
     /* spi2m1_miso */
        .bank_num     = 2,
     .pin          = 4,
     .func         = 3,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 4) | BIT(4),
     },
    {
     /* spi1m0_miso */
        .bank_num     = 4,
     .pin          = 15,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 5),
     },
    {
     /* spi1m1_miso */
        .bank_num     = 3,
     .pin          = 26,
     .func         = 3,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 5) | BIT(5),
     },
    {
     /* uart1_rxm0 */
        .bank_num     = 4,
     .pin          = 8,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 13),
     },
    {
     /* uart1_rxm1 */
        .bank_num     = 1,
     .pin          = 12,
     .func         = 3,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 13) | BIT(13),
     },
    {
     /* uart2_rxm0 */
        .bank_num     = 4,
     .pin          = 3,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 14) | BIT(16 + 15),
     },
    {
     /* uart2_rxm1 */
        .bank_num     = 2,
     .pin          = 25,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 14) | BIT(16 + 15) | BIT(14),
     },
    {
     /* uart2_rxm2 */
        .bank_num     = 3,
     .pin          = 4,
     .func         = 2,
     .route_offset = 0x190,
     .route_val    = BIT(16 + 14) | BIT(16 + 15) | BIT(15),
     },
};

static struct rockchip_mux_route_data px30_mux_route_data[] = {
    {
     /* cif-d2m0 */
        .bank_num     = 2,
     .pin          = 0,
     .func         = 1,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 7),
     },
    {
     /* cif-d2m1 */
        .bank_num     = 3,
     .pin          = 3,
     .func         = 3,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 7) | BIT(7),
     },
    {
     /* pdm-m0 */
        .bank_num     = 3,
     .pin          = 22,
     .func         = 2,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 8),
     },
    {
     /* pdm-m1 */
        .bank_num     = 2,
     .pin          = 22,
     .func         = 1,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 8) | BIT(8),
     },
    {
     /* uart2-rxm0 */
        .bank_num     = 1,
     .pin          = 27,
     .func         = 2,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 10),
     },
    {
     /* uart2-rxm1 */
        .bank_num     = 2,
     .pin          = 14,
     .func         = 2,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 10) | BIT(10),
     },
    {
     /* uart3-rxm0 */
        .bank_num     = 0,
     .pin          = 17,
     .func         = 2,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 9),
     },
    {
     /* uart3-rxm1 */
        .bank_num     = 1,
     .pin          = 15,
     .func         = 2,
     .route_offset = 0x184,
     .route_val    = BIT(16 + 9) | BIT(9),
     },
};

static struct rockchip_mux_route_data rk3128_mux_route_data[] = {
    {
     /* spi-0 */
        .bank_num     = 1,
     .pin          = 10,
     .func         = 1,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 3) | BIT(16 + 4),
     },
    {
     /* spi-1 */
        .bank_num     = 1,
     .pin          = 27,
     .func         = 3,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 3) | BIT(16 + 4) | BIT(3),
     },
    {
     /* spi-2 */
        .bank_num     = 0,
     .pin          = 13,
     .func         = 2,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 3) | BIT(16 + 4) | BIT(4),
     },
    {
     /* i2s-0 */
        .bank_num     = 1,
     .pin          = 5,
     .func         = 1,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 5),
     },
    {
     /* i2s-1 */
        .bank_num     = 0,
     .pin          = 14,
     .func         = 1,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 5) | BIT(5),
     },
    {
     /* emmc-0 */
        .bank_num     = 1,
     .pin          = 22,
     .func         = 2,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 6),
     },
    {
     /* emmc-1 */
        .bank_num     = 2,
     .pin          = 4,
     .func         = 2,
     .route_offset = 0x144,
     .route_val    = BIT(16 + 6) | BIT(6),
     },
};

static struct rockchip_mux_route_data rk3228_mux_route_data[] = {
    {
     /* pwm0-0 */
        .bank_num     = 0,
     .pin          = 26,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16),
     },
    {
     /* pwm0-1 */
        .bank_num     = 3,
     .pin          = 21,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16) | BIT(0),
     },
    {
     /* pwm1-0 */
        .bank_num     = 0,
     .pin          = 27,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 1),
     },
    {
     /* pwm1-1 */
        .bank_num     = 0,
     .pin          = 30,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 1) | BIT(1),
     },
    {
     /* pwm2-0 */
        .bank_num     = 0,
     .pin          = 28,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 2),
     },
    {
     /* pwm2-1 */
        .bank_num     = 1,
     .pin          = 12,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 2) | BIT(2),
     },
    {
     /* pwm3-0 */
        .bank_num     = 3,
     .pin          = 26,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 3),
     },
    {
     /* pwm3-1 */
        .bank_num     = 1,
     .pin          = 11,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 3) | BIT(3),
     },
    {
     /* sdio-0_d0 */
        .bank_num     = 1,
     .pin          = 1,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 4),
     },
    {
     /* sdio-1_d0 */
        .bank_num     = 3,
     .pin          = 2,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 4) | BIT(4),
     },
    {
     /* spi-0_rx */
        .bank_num     = 0,
     .pin          = 13,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 5),
     },
    {
     /* spi-1_rx */
        .bank_num     = 2,
     .pin          = 0,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 5) | BIT(5),
     },
    {
     /* emmc-0_cmd */
        .bank_num     = 1,
     .pin          = 22,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 7),
     },
    {
     /* emmc-1_cmd */
        .bank_num     = 2,
     .pin          = 4,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 7) | BIT(7),
     },
    {
     /* uart2-0_rx */
        .bank_num     = 1,
     .pin          = 19,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 8),
     },
    {
     /* uart2-1_rx */
        .bank_num     = 1,
     .pin          = 10,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 8) | BIT(8),
     },
    {
     /* uart1-0_rx */
        .bank_num     = 1,
     .pin          = 10,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 11),
     },
    {
     /* uart1-1_rx */
        .bank_num     = 3,
     .pin          = 13,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 11) | BIT(11),
     },
};

static struct rockchip_mux_route_data rk3308_mux_route_data[] = {
    {
     /* rtc_clock */
        .bank_num     = 0,
     .pin          = 19,
     .func         = 1,
     .route_offset = 0x314,
     .route_val    = BIT(16 + 0) | BIT(0),
     },
    {
     /* uart2_rxm0 */
        .bank_num     = 1,
     .pin          = 22,
     .func         = 2,
     .route_offset = 0x314,
     .route_val    = BIT(16 + 2) | BIT(16 + 3),
     },
    {
     /* uart2_rxm1 */
        .bank_num     = 4,
     .pin          = 26,
     .func         = 2,
     .route_offset = 0x314,
     .route_val    = BIT(16 + 2) | BIT(16 + 3) | BIT(2),
     },
    {
     /* i2c3_sdam0 */
        .bank_num     = 0,
     .pin          = 23,
     .func         = 2,
     .route_offset = 0x314,
     .route_val    = BIT(16 + 4),
     },
    {
     /* i2c3_sdam1 */
        .bank_num     = 3,
     .pin          = 12,
     .func         = 2,
     .route_offset = 0x314,
     .route_val    = BIT(16 + 4) | BIT(4),
     },
    {
     /* i2s-8ch-1-sclktxm0 */
        .bank_num     = 1,
     .pin          = 3,
     .func         = 2,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 3),
     },
    {
     /* i2s-8ch-1-sclkrxm0 */
        .bank_num     = 1,
     .pin          = 4,
     .func         = 2,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 3),
     },
    {
     /* i2s-8ch-1-sclktxm1 */
        .bank_num     = 1,
     .pin          = 13,
     .func         = 2,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 3) | BIT(3),
     },
    {
     /* i2s-8ch-1-sclkrxm1 */
        .bank_num     = 1,
     .pin          = 14,
     .func         = 2,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 3) | BIT(3),
     },
    {
     /* pdm-clkm0 */
        .bank_num     = 1,
     .pin          = 4,
     .func         = 3,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 12) | BIT(16 + 13),
     },
    {
     /* pdm-clkm1 */
        .bank_num     = 1,
     .pin          = 14,
     .func         = 4,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 12) | BIT(16 + 13) | BIT(12),
     },
    {
     /* pdm-clkm2 */
        .bank_num     = 2,
     .pin          = 6,
     .func         = 2,
     .route_offset = 0x308,
     .route_val    = BIT(16 + 12) | BIT(16 + 13) | BIT(13),
     },
    {
     /* pdm-clkm-m2 */
        .bank_num     = 2,
     .pin          = 4,
     .func         = 3,
     .route_offset = 0x600,
     .route_val    = BIT(16 + 2) | BIT(2),
     },
};
#if 0
static struct rockchip_mux_route_data rk3308b_mux_route_data[] = {
    {
        /* rtc_clock */
        .bank_num = 0,
        .pin = 19,
        .func = 1,
        .route_offset = 0x314,
        .route_val = BIT(16 + 0) | BIT(0),
    }, {
        /* uart2_rxm0 */
        .bank_num = 1,
        .pin = 22,
        .func = 2,
        .route_offset = 0x314,
        .route_val = BIT(16 + 2) | BIT(16 + 3),
    }, {
        /* uart2_rxm1 */
        .bank_num = 4,
        .pin = 26,
        .func = 2,
        .route_offset = 0x314,
        .route_val = BIT(16 + 2) | BIT(16 + 3) | BIT(2),
    }, {
        /* i2c3_sdam0 */
        .bank_num = 0,
        .pin = 15,
        .func = 2,
        .route_offset = 0x608,
        .route_val = BIT(16 + 8) | BIT(16 + 9),
    }, {
        /* i2c3_sdam1 */
        .bank_num = 3,
        .pin = 12,
        .func = 2,
        .route_offset = 0x608,
        .route_val = BIT(16 + 8) | BIT(16 + 9) | BIT(8),
    }, {
        /* i2c3_sdam2 */
        .bank_num = 2,
        .pin = 0,
        .func = 3,
        .route_offset = 0x608,
        .route_val = BIT(16 + 8) | BIT(16 + 9) | BIT(9),
    }, {
        /* i2s-8ch-1-sclktxm0 */
        .bank_num = 1,
        .pin = 3,
        .func = 2,
        .route_offset = 0x308,
        .route_val = BIT(16 + 3),
    }, {
        /* i2s-8ch-1-sclkrxm0 */
        .bank_num = 1,
        .pin = 4,
        .func = 2,
        .route_offset = 0x308,
        .route_val = BIT(16 + 3),
    }, {
        /* i2s-8ch-1-sclktxm1 */
        .bank_num = 1,
        .pin = 13,
        .func = 2,
        .route_offset = 0x308,
        .route_val = BIT(16 + 3) | BIT(3),
    }, {
        /* i2s-8ch-1-sclkrxm1 */
        .bank_num = 1,
        .pin = 14,
        .func = 2,
        .route_offset = 0x308,
        .route_val = BIT(16 + 3) | BIT(3),
    }, {
        /* pdm-clkm0 */
        .bank_num = 1,
        .pin = 4,
        .func = 3,
        .route_offset = 0x308,
        .route_val =  BIT(16 + 12) | BIT(16 + 13),
    }, {
        /* pdm-clkm1 */
        .bank_num = 1,
        .pin = 14,
        .func = 4,
        .route_offset = 0x308,
        .route_val = BIT(16 + 12) | BIT(16 + 13) | BIT(12),
    }, {
        /* pdm-clkm2 */
        .bank_num = 2,
        .pin = 6,
        .func = 2,
        .route_offset = 0x308,
        .route_val = BIT(16 + 12) | BIT(16 + 13) | BIT(13),
    }, {
        /* pdm-clkm-m2 */
        .bank_num = 2,
        .pin = 4,
        .func = 3,
        .route_offset = 0x600,
        .route_val = BIT(16 + 2) | BIT(2),
    }, {
        /* spi1_miso */
        .bank_num = 3,
        .pin = 10,
        .func = 3,
        .route_offset = 0x314,
        .route_val = BIT(16 + 9),
    }, {
        /* spi1_miso_m1 */
        .bank_num = 2,
        .pin = 4,
        .func = 2,
        .route_offset = 0x314,
        .route_val = BIT(16 + 9) | BIT(9),
    }, {
        /* owire_m0 */
        .bank_num = 0,
        .pin = 11,
        .func = 3,
        .route_offset = 0x314,
        .route_val = BIT(16 + 10) | BIT(16 + 11),
    }, {
        /* owire_m1 */
        .bank_num = 1,
        .pin = 22,
        .func = 7,
        .route_offset = 0x314,
        .route_val = BIT(16 + 10) | BIT(16 + 11) | BIT(10),
    }, {
        /* owire_m2 */
        .bank_num = 2,
        .pin = 2,
        .func = 5,
        .route_offset = 0x314,
        .route_val = BIT(16 + 10) | BIT(16 + 11) | BIT(11),
    }, {
        /* can_rxd_m0 */
        .bank_num = 0,
        .pin = 11,
        .func = 2,
        .route_offset = 0x314,
        .route_val = BIT(16 + 12) | BIT(16 + 13),
    }, {
        /* can_rxd_m1 */
        .bank_num = 1,
        .pin = 22,
        .func = 5,
        .route_offset = 0x314,
        .route_val = BIT(16 + 12) | BIT(16 + 13) | BIT(12),
    }, {
        /* can_rxd_m2 */
        .bank_num = 2,
        .pin = 2,
        .func = 4,
        .route_offset = 0x314,
        .route_val = BIT(16 + 12) | BIT(16 + 13) | BIT(13),
    }, {
        /* mac_rxd0_m0 */
        .bank_num = 1,
        .pin = 20,
        .func = 3,
        .route_offset = 0x314,
        .route_val = BIT(16 + 14),
    }, {
        /* mac_rxd0_m1 */
        .bank_num = 4,
        .pin = 2,
        .func = 2,
        .route_offset = 0x314,
        .route_val = BIT(16 + 14) | BIT(14),
    }, {
        /* uart3_rx */
        .bank_num = 3,
        .pin = 12,
        .func = 4,
        .route_offset = 0x314,
        .route_val = BIT(16 + 15),
    }, {
        /* uart3_rx_m1 */
        .bank_num = 0,
        .pin = 17,
        .func = 3,
        .route_offset = 0x314,
        .route_val = BIT(16 + 15) | BIT(15),
    },
};
#endif
static struct rockchip_mux_route_data rk3288_mux_route_data[] = {
    {
     /* edphdmi_cecinoutt1 */
        .bank_num     = 7,
     .pin          = 16,
     .func         = 2,
     .route_offset = 0x264,
     .route_val    = BIT(16 + 12) | BIT(12),
     },
    {
     /* edphdmi_cecinout */
        .bank_num     = 7,
     .pin          = 23,
     .func         = 4,
     .route_offset = 0x264,
     .route_val    = BIT(16 + 12),
     },
};

static struct rockchip_mux_route_data rk3328_mux_route_data[] = {
    {
     /* uart2dbg_rxm0 */
        .bank_num     = 1,
     .pin          = 1,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16) | BIT(16 + 1),
     },
    {
     /* uart2dbg_rxm1 */
        .bank_num     = 2,
     .pin          = 1,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16) | BIT(16 + 1) | BIT(0),
     },
    {
     /* gmac-m1_rxd0 */
        .bank_num     = 1,
     .pin          = 11,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 2) | BIT(2),
     },
    {
     /* gmac-m1-optimized_rxd3 */
        .bank_num     = 1,
     .pin          = 14,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 10) | BIT(10),
     },
    {
     /* pdm_sdi0m0 */
        .bank_num     = 2,
     .pin          = 19,
     .func         = 2,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 3),
     },
    {
     /* pdm_sdi0m1 */
        .bank_num     = 1,
     .pin          = 23,
     .func         = 3,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 3) | BIT(3),
     },
    {
     /* spi_rxdm2 */
        .bank_num     = 3,
     .pin          = 2,
     .func         = 4,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 4) | BIT(16 + 5) | BIT(5),
     },
    {
     /* i2s2_sdim0 */
        .bank_num     = 1,
     .pin          = 24,
     .func         = 1,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 6),
     },
    {
     /* i2s2_sdim1 */
        .bank_num     = 3,
     .pin          = 2,
     .func         = 6,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 6) | BIT(6),
     },
    {
     /* card_iom1 */
        .bank_num     = 2,
     .pin          = 22,
     .func         = 3,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 7) | BIT(7),
     },
    {
     /* tsp_d5m1 */
        .bank_num     = 2,
     .pin          = 16,
     .func         = 3,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 8) | BIT(8),
     },
    {
     /* cif_data5m1 */
        .bank_num     = 2,
     .pin          = 16,
     .func         = 4,
     .route_offset = 0x50,
     .route_val    = BIT(16 + 9) | BIT(9),
     },
};

static struct rockchip_mux_route_data rk3399_mux_route_data[] = {
    {
     /* uart2dbga_rx */
        .bank_num     = 4,
     .pin          = 8,
     .func         = 2,
     .route_offset = 0xe21c,
     .route_val    = BIT(16 + 10) | BIT(16 + 11),
     },
    {
     /* uart2dbgb_rx */
        .bank_num     = 4,
     .pin          = 16,
     .func         = 2,
     .route_offset = 0xe21c,
     .route_val    = BIT(16 + 10) | BIT(16 + 11) | BIT(10),
     },
    {
     /* uart2dbgc_rx */
        .bank_num     = 4,
     .pin          = 19,
     .func         = 1,
     .route_offset = 0xe21c,
     .route_val    = BIT(16 + 10) | BIT(16 + 11) | BIT(11),
     },
    {
     /* pcie_clockreqn */
        .bank_num     = 2,
     .pin          = 26,
     .func         = 2,
     .route_offset = 0xe21c,
     .route_val    = BIT(16 + 14),
     },
    {
     /* pcie_clockreqnb */
        .bank_num     = 4,
     .pin          = 24,
     .func         = 1,
     .route_offset = 0xe21c,
     .route_val    = BIT(16 + 14) | BIT(14),
     },
};

/**
 * @brief 查路由表取出该引脚该功能需要额外写入的寄存器与值
 *
 * @details 以 bank 号、bank 内引脚号、mux 功能号三元组线性扫描 ctrl 的
 *          iomux_routes 表，命中即把表项的 route_offset 与 route_val 写入两个
 *          出参。表项按"引脚加功能"两级键组织，所以同一引脚的不同功能可能一条
 *          也查不到，表示该功能不需要额外路由。
 *
 * @param[in]  bank  引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin   bank 内引脚序号
 * @param[in]  mux   期望的 mux 功能号
 * @param[out] reg   接收功能选择寄存器的字节偏移
 * @param[out] value 接收要写入该寄存器的完整值
 * @return 命中返回真；遍历到表尾仍未命中返回假，此时两个出参未被写入
 */
static bool rockchip_get_mux_route(struct rockchip_pin_bank *bank, int pin, int mux, uint32_t *reg, uint32_t *value)
{
    struct rockchip_pinctrl        *info = bank->drvdata;
    struct rockchip_pin_ctrl       *ctrl = info->ctrl;
    struct rockchip_mux_route_data *data;
    int                             i;

    for (i = 0; i < ctrl->niomux_routes; i++) {
        data = &ctrl->iomux_routes[i];

        if ((data->bank_num == bank->bank_num) && (data->pin == pin) && (data->func == mux)) {
            break;
        }
    }

    if (i >= ctrl->niomux_routes) {
        return false;
    }

    *reg   = data->route_offset;
    *value = data->route_val;

    return true;
}

/**
 * @brief 读回某个引脚当前生效的 mux 功能号
 *
 * @details 先按"每 8 个引脚一路源"取 iomux_num，越界或该路带 IOMUX_UNROUTED
 *          标志都返回 -EINVAL，带 IOMUX_GPIO_ONLY 则直接返回 RK_FUNC_GPIO 而不
 *          碰硬件。随后按该路源的 PMU 标志在 GRF 与 PMU 两个 regmap 之间选择，
 *          以已自动累加好的 offset 为基址算出寄存器与位域：
 *          4 位宽的域内前 4 个引脚用低寄存器、后 4 个加 4 字节，位偏移取
 *          引脚号模 4 再乘 4，掩码为 15；3 位宽的域每寄存器放 10 个引脚中的
 *          前 5 个，第 6 个起寄存器加 4，位偏移按引脚号模 8 再模 5 乘 3，
 *          掩码为 7；其余按最普通的 2 位域处理，位偏移为引脚号模 8 乘 2，
 *          掩码为 3。若该引脚在 recalced_mask 里置位，则整套算法结果被
 *          `rockchip_get_recalced_mux()` 查表覆盖。最后读寄存器并右移截断。
 *
 * @param[in] bank 引脚所属 bank，提供 iomux 源描述与全局实例反查
 * @param[in] pin  bank 内引脚序号
 * @return 成功返回读到的 mux 值；iomux 路数越界或该路未路由返回 -EINVAL；
 *         regmap 读失败返回其错误码
 */
static int rockchip_get_mux(struct rockchip_pin_bank *bank, int pin)
{
    struct rockchip_pinctrl *info      = bank->drvdata;
    int                      iomux_num = (pin / 8);
    struct regmap           *regmap;
    uint32_t                 val;
    int                      reg, ret, mask, mux_type;
    uint8_t                  bit;

    if (iomux_num > 3) {
        return -EINVAL;
    }

    if (bank->iomux[iomux_num].type & IOMUX_UNROUTED) {
        dev_err(info->dev, "pin %d is unrouted\n", pin);
        return -EINVAL;
    }

    if (bank->iomux[iomux_num].type & IOMUX_GPIO_ONLY) {
        return RK_FUNC_GPIO;
    }

    regmap   = (bank->iomux[iomux_num].type & IOMUX_SOURCE_PMU) ? info->regmap_pmu : info->regmap_base;

    /* get basic quadrupel of mux registers and the correct reg inside */
    mux_type = bank->iomux[iomux_num].type;
    reg      = bank->iomux[iomux_num].offset;

    if (mux_type & IOMUX_WIDTH_4BIT) {
        if ((pin % 8) >= 4) {
            reg += 0x4;
        }

        bit  = (pin % 4) * 4;
        mask = 0xf;
    } else if (mux_type & IOMUX_WIDTH_3BIT) {
        if ((pin % 8) >= 5) {
            reg += 0x4;
        }

        bit  = (pin % 8 % 5) * 3;
        mask = 0x7;
    } else {
        bit  = (pin % 8) * 2;
        mask = 0x3;
    }

    if (bank->recalced_mask & BIT(pin)) {
        rockchip_get_recalced_mux(bank, pin, &reg, &bit, &mask);
    }

    ret = regmap_read(regmap, reg, &val);

    if (ret) {
        return ret;
    }

    return ((val >> bit) & mask);
}

/**
 * @brief 在写硬件之前校验该引脚是否支持期望的 mux 功能
 *
 * @details 三道检查：引脚号除以 8 得到的 iomux 路数超过 3 说明该 bank 没有
 *          这么宽，返回 -EINVAL；该路源带 IOMUX_UNROUTED 标志说明本型号的这路
 *          复用寄存器不存在，打印后返回 -EINVAL；该路源带 IOMUX_GPIO_ONLY 标志
 *          时只有 RK_FUNC_GPIO 被接受，否则打印并返回 -ENOTSUPP。
 *
 * @param[in] bank 引脚所属 bank，提供 iomux 源的变体标志
 * @param[in] pin  bank 内引脚序号
 * @param[in] mux  期望写入的 mux 功能号
 * @return 允许设置返回 0；路数越界或未路由返回 -EINVAL；仅支持 GPIO 却要求
 *         其他功能返回 -ENOTSUPP
 *
 * @note 本函数只做与位宽无关的三项检查，功能号是否超出该路位域的表达范围要到
 *       `rockchip_set_mux()` 算出掩码（且可能被重排表改写）之后才比较，故一次
 *       设置合法性检查被拆在两处。属代码现状，本批仅登记不改。
 */
static int rockchip_verify_mux(struct rockchip_pin_bank *bank, int pin, int mux)
{
    struct rockchip_pinctrl *info      = bank->drvdata;
    int                      iomux_num = (pin / 8);

    if (iomux_num > 3) {
        return -EINVAL;
    }

    if (bank->iomux[iomux_num].type & IOMUX_UNROUTED) {
        dev_err(info->dev, "pin %d is unrouted\n", pin);
        return -EINVAL;
    }

    if (bank->iomux[iomux_num].type & IOMUX_GPIO_ONLY) {
        if (mux != RK_FUNC_GPIO) {
            dev_err(info->dev, "pin %d only supports a gpio mux\n", pin);
            return -ENOTSUPP;
        }
    }

    return 0;
}

/*
 * Set a new mux function for a pin.
 *
 * The register is divided into the upper and lower 16 bit. When changing
 * a value, the previous register value is not read and changed. Instead
 * it seems the changed bits are marked in the upper 16 bit, while the
 * changed value gets set in the same offset in the lower 16 bit.
 * All pin settings seem to be 2 bit wide in both the upper and lower
 * parts.
 * @bank: pin bank to change
 * @pin: pin to change
 * @mux: new mux function to set
 */
/**
 * @brief 把某个引脚的功能号写进它的 mux 位域
 *
 * @details 步骤如下：先由 `rockchip_verify_mux()` 做合法性检查，失败即返回其
 *          错误码；该路源带 IOMUX_GPIO_ONLY 时认为无需写任何寄存器，直接返回 0。
 *          随后按该路源的 PMU 标志选 regmap，以自动累加好的 offset 为基址套用
 *          与 `rockchip_get_mux()` 相同的宽度算法算出寄存器偏移、位偏移与掩码：
 *          4 位宽时每寄存器 4 个引脚、偏移取引脚号模 4 乘 4；3 位宽时每寄存器
 *          5 个引脚、偏移取引脚号模 8 再模 5 乘 3；否则 2 位宽、偏移取引脚号
 *          模 8 乘 2。命中 recalced_mask 的引脚改由查表覆盖这三个值。功能号
 *          大于掩码说明超出该域表达范围，返回 -EINVAL。
 *          命中 route_mask 且路由表里有对应项时，先用 regmap_write 把路由值写入
 *          功能选择寄存器，失败即返回。最后写 mux 域：带 IOMUX_WRITABLE_32BIT
 *          的型号先读回整寄存器、清掉该域再或上左移后的功能号，按 32 位整体
 *          写回；其余型号按 Rockchip 高 16 位写使能惯例，把掩码左移 16 位作为
 *          写使能位、再与右移回来的自身或成变更掩码，或上功能号后经
 *          regmap_update_bits 提交。
 *
 * @param[in] bank 引脚所属 bank，提供 iomux 源、两张掩码与全局实例反查
 * @param[in] pin  bank 内引脚序号
 * @param[in] mux  要写入的 mux 功能号
 * @return 成功返回底层 regmap 操作的返回值；合法性检查失败、功能号超出域宽
 *         或任一寄存器读写失败返回对应负错误码
 *
 * @note 越界检查写作"功能号大于掩码即拒绝"，传入负的功能号时该比较不成立，
 *       于是负值会绕过检查、被按位与截成域内的某个正数写进寄存器；高 16 位写使能
 *       那一支又是先读后写，读回的只写半部恒为零，故每次提交只带本域的那一个使能位。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_set_mux(struct rockchip_pin_bank *bank, int pin, int mux)
{
    struct rockchip_pinctrl *info      = bank->drvdata;
    int                      iomux_num = (pin / 8);
    struct regmap           *regmap;
    int                      reg, ret, mask, mux_type;
    uint8_t                  bit;
    uint32_t                 data, rmask, route_reg, route_val;

    ret = rockchip_verify_mux(bank, pin, mux);

    if (ret < 0) {
        return ret;
    }

    if (bank->iomux[iomux_num].type & IOMUX_GPIO_ONLY) {
        return 0;
    }

    dev_dbg(info->dev, "setting mux of GPIO%d-%d to %d\n", bank->bank_num, pin, mux);

    regmap   = (bank->iomux[iomux_num].type & IOMUX_SOURCE_PMU) ? info->regmap_pmu : info->regmap_base;

    /* get basic quadrupel of mux registers and the correct reg inside */
    mux_type = bank->iomux[iomux_num].type;
    reg      = bank->iomux[iomux_num].offset;

    if (mux_type & IOMUX_WIDTH_4BIT) {
        if ((pin % 8) >= 4) {
            reg += 0x4;
        }

        bit  = (pin % 4) * 4;
        mask = 0xf;
    } else if (mux_type & IOMUX_WIDTH_3BIT) {
        if ((pin % 8) >= 5) {
            reg += 0x4;
        }

        bit  = (pin % 8 % 5) * 3;
        mask = 0x7;
    } else {
        bit  = (pin % 8) * 2;
        mask = 0x3;
    }

    if (bank->recalced_mask & BIT(pin)) {
        rockchip_get_recalced_mux(bank, pin, &reg, &bit, &mask);
    }

    if (mux > mask) {
        return -EINVAL;
    }

    if (bank->route_mask & BIT(pin)) {
        if (rockchip_get_mux_route(bank, pin, mux, &route_reg, &route_val)) {
            ret = regmap_write(regmap, route_reg, route_val);

            if (ret) {
                return ret;
            }
        }
    }

    if (mux_type & IOMUX_WRITABLE_32BIT) {
        ret = regmap_read(regmap, reg, &data);

        if (ret) {
            return ret;
        }

        data &= ~(mask << bit);
        data |= (mux & mask) << bit;
        ret = regmap_write(regmap, reg, data);
    } else {
        data  = (mask << (bit + 16));
        rmask = data | (data >> 16);
        data |= (mux & mask) << bit;
        ret = regmap_update_bits(regmap, reg, rmask, data);
    }

    return ret;
}

#define PX30_PULL_PMU_OFFSET   0x10
#define PX30_PULL_GRF_OFFSET   0x60
#define PX30_PULL_BITS_PER_PIN 2
#define PX30_PULL_PINS_PER_REG 8
#define PX30_PULL_BANK_STRIDE  16

/**
 * @brief 算出 px30 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 该型号把第一个 bank 的偏置位放在 PMU 域、其余 bank 放在 GRF 域。
 *          bank 号为 0 时选 regmap_pmu 并取基址 0x10；否则选 regmap_base 取基址
 *          0x60，先把基址减去 0x10、再加上 bank 号乘以 16 的跨 bank 步进，等效
 *          于把第二个 bank 对齐到 0x60（因表从 bank1 起排）。此后按每寄存器
 *          8 个引脚、每引脚 2 位换算：寄存器偏移加上"引脚号除以 8 的商乘 4"，
 *          位偏移取"引脚号模 8 的余数乘 2"。
 *
 * @param[in]  bank   引脚所属 bank，提供 bank_num 与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap 接收该偏置位所在 regmap 的指针地址
 * @param[out] reg    接收寄存器字节偏移
 * @param[out] bit    接收该引脚 2 位域的起始位
 */
static void px30_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 32 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = PX30_PULL_PMU_OFFSET;
    } else {
        *regmap = info->regmap_base;
        *reg    = PX30_PULL_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * PX30_PULL_BANK_STRIDE;
    }

    *reg += ((pin_num / PX30_PULL_PINS_PER_REG) * 4);
    *bit = (pin_num % PX30_PULL_PINS_PER_REG);
    *bit *= PX30_PULL_BITS_PER_PIN;
}

#define PX30_DRV_PMU_OFFSET   0x20
#define PX30_DRV_GRF_OFFSET   0xf0
#define PX30_DRV_BITS_PER_PIN 2
#define PX30_DRV_PINS_PER_REG 8
#define PX30_DRV_BANK_STRIDE  16

/**
 * @brief 算出 px30 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 分支与偏置算法同 `px30_calc_pull_reg_and_bit()`，只是基址换成 PMU
 *          0x20 与 GRF 0xf0，跨 bank 步进仍是 16，每寄存器 8 个引脚、每引脚
 *          2 位。px30 所有引脚的驱动档位都在同一行电流表里，故返回值固定为
 *          DRV_TYPE_IO_DEFAULT，告诉上层去 `rockchip_perpin_drv_list` 的默认行
 *          取值。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即毫安档位表中的行号 0
 */
static enum rockchip_pin_drv_type px30_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 32 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = PX30_DRV_PMU_OFFSET;
    } else {
        *regmap = info->regmap_base;
        *reg    = PX30_DRV_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * PX30_DRV_BANK_STRIDE;
    }

    *reg += ((pin_num / PX30_DRV_PINS_PER_REG) * 4);
    *bit = (pin_num % PX30_DRV_PINS_PER_REG);
    *bit *= PX30_DRV_BITS_PER_PIN;

    return DRV_TYPE_IO_DEFAULT;
}

#define RV1108_PULL_PMU_OFFSET   0x10
#define RV1108_PULL_OFFSET       0x110
#define RV1108_PULL_PINS_PER_REG 8
#define RV1108_PULL_BITS_PER_PIN 2
#define RV1108_PULL_BANK_STRIDE  16

/**
 * @brief 算出 rv1108 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 第一个 bank 的偏置位在 PMU 域、基址 0x10 且不加 bank 步进；其余
 *          bank 在 GRF 域，从基址 0x110 先减 0x10、再加 bank 号乘 16 的步进，
 *          于是 bank1 落在 0x110。之后按每寄存器 8 个引脚、每引脚 2 位换算出
 *          寄存器内的第几号寄存器与域起始位。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rv1108_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 24 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RV1108_PULL_PMU_OFFSET;
    } else {
        *reg    = RV1108_PULL_OFFSET;
        *regmap = info->regmap_base;
        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RV1108_PULL_BANK_STRIDE;
    }

    *reg += ((pin_num / RV1108_PULL_PINS_PER_REG) * 4);
    *bit = (pin_num % RV1108_PULL_PINS_PER_REG);
    *bit *= RV1108_PULL_BITS_PER_PIN;
}

#define RV1108_DRV_PMU_OFFSET   0x20
#define RV1108_DRV_GRF_OFFSET   0x210
#define RV1108_DRV_BITS_PER_PIN 2
#define RV1108_DRV_PINS_PER_REG 8
#define RV1108_DRV_BANK_STRIDE  16

/**
 * @brief 算出 rv1108 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 布局与偏置位完全同构，只是基址换成 PMU 0x20 与 GRF 0x210，跨 bank
 *          步进 16，每寄存器 8 个引脚、每引脚 2 位；返回固定档位行号，说明本
 *          型号所有引脚共用默认那一行毫安表。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即毫安档位表中的行号 0
 */
static enum rockchip_pin_drv_type rv1108_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 24 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RV1108_DRV_PMU_OFFSET;
    } else {
        *regmap = info->regmap_base;
        *reg    = RV1108_DRV_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RV1108_DRV_BANK_STRIDE;
    }

    *reg += ((pin_num / RV1108_DRV_PINS_PER_REG) * 4);
    *bit = pin_num % RV1108_DRV_PINS_PER_REG;
    *bit *= RV1108_DRV_BITS_PER_PIN;

    return DRV_TYPE_IO_DEFAULT;
}

#define RV1108_SCHMITT_PMU_OFFSET       0x30
#define RV1108_SCHMITT_GRF_OFFSET       0x388
#define RV1108_SCHMITT_BANK_STRIDE      8
#define RV1108_SCHMITT_PINS_PER_GRF_REG 16
#define RV1108_SCHMITT_PINS_PER_PMU_REG 8


/**
 * @brief 算出 rv1108 某引脚施密特触发位的 regmap、寄存器偏移与位偏移
 *
 * @details 与上下拉、驱动强度两支回调的分域方式不同：本型号第一个 bank 的
 *          施密特位在 PMU 域、基址 0x30 且不加跨 bank 步进，其余 bank 在主
 *          GRF 域、基址 0x388 再按"bank 号减 1 乘 8"排布，故 bank1 正好落在
 *          0x388、bank2 落在 0x390。每寄存器容纳的引脚数也随域不同：PMU 侧
 *          8 个、GRF 侧 16 个，代码把它存进局部变量后统一按"引脚号除以该密度
 *          乘 4"推进寄存器、按"引脚号模该密度"定位起始位，即每个引脚只占 1 位，
 *          不像偏置位那样要乘 2。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收施密特位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚施密特位的位号
 * @return 恒为 0，本型号的引脚总能算出一个施密特位
 */
static int rv1108_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;
    int                      pins_per_reg;

    if (bank->bank_num == 0) {
        *regmap      = info->regmap_pmu;
        *reg         = RV1108_SCHMITT_PMU_OFFSET;
        pins_per_reg = RV1108_SCHMITT_PINS_PER_PMU_REG;
    } else {
        *regmap      = info->regmap_base;
        *reg         = RV1108_SCHMITT_GRF_OFFSET;
        pins_per_reg = RV1108_SCHMITT_PINS_PER_GRF_REG;
        *reg += (bank->bank_num - 1) * RV1108_SCHMITT_BANK_STRIDE;
    }

    *reg += ((pin_num / pins_per_reg) * 4);
    *bit = pin_num % pins_per_reg;

    return 0;
}

#define RK1808_PULL_PMU_OFFSET   0x10
#define RK1808_PULL_GRF_OFFSET   0x80
#define RK1808_PULL_PINS_PER_REG 8
#define RK1808_PULL_BITS_PER_PIN 2
#define RK1808_PULL_BANK_STRIDE  16


/**
 * @brief 算出 rk1808 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details bank0 的偏置位在 PMU 域、基址 0x10 且不加步进；bank1 起全在主 GRF
 *          域，从基址 0x80 起按"bank 号减 1 乘 16"排布，于是 bank1 正好落在
 *          0x80。这里用的是"减一再乘步进"的写法，而不是 px30 与 rv1108 那种
 *          "基址先减 0x10 再加 bank 号乘步进"的等效写法，对本型号列出的 bank
 *          两者结果一致。此后按每寄存器 8 个引脚、每引脚 2 位换算寄存器号与
 *          域起始位，与其它 2 位域型号相同。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk1808_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK1808_PULL_PMU_OFFSET;
    } else {
        *reg    = RK1808_PULL_GRF_OFFSET;
        *regmap = info->regmap_base;
        *reg += (bank->bank_num - 1) * RK1808_PULL_BANK_STRIDE;
    }

    *reg += ((pin_num / RK1808_PULL_PINS_PER_REG) * 4);
    *bit = (pin_num % RK1808_PULL_PINS_PER_REG);
    *bit *= RK1808_PULL_BITS_PER_PIN;
}

#define RK1808_DRV_PMU_OFFSET   0x20
#define RK1808_DRV_GRF_OFFSET   0x140
#define RK1808_DRV_BITS_PER_PIN 2
#define RK1808_DRV_PINS_PER_REG 8
#define RK1808_DRV_BANK_STRIDE  16


/**
 * @brief 算出 rk1808 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 分域与步进同 `rk1808_calc_pull_reg_and_bit()`：bank0 走 PMU 基址
 *          0x20，其余 bank 走主 GRF 基址 0x140 并加"bank 号减 1 乘 16"，之后
 *          同样按每寄存器 8 个引脚、每引脚 2 位换算。
 *          返回值是枚举首值 0，而 `rockchip_get_drive_perpin()` 与
 *          `rockchip_set_drive_perpin()` 把 0 当作"回调未指定"处理，转而取
 *          bank 表里该路源的 drv_type；rk1808 的 bank 表只带 iomux 标志，
 *          驱动项全为默认，故实际档位行仍是默认那一行毫安表。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk1808_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK1808_DRV_PMU_OFFSET;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK1808_DRV_GRF_OFFSET;
        *reg += (bank->bank_num - 1) * RK1808_DRV_BANK_STRIDE;
    }

    *reg += ((pin_num / RK1808_DRV_PINS_PER_REG) * 4);
    *bit = pin_num % RK1808_DRV_PINS_PER_REG;
    *bit *= RK1808_DRV_BITS_PER_PIN;

    return DRV_TYPE_IO_DEFAULT;
}

#define RK1808_SCHMITT_PMU_OFFSET   0x0040
#define RK1808_SCHMITT_GRF_OFFSET   0x0100
#define RK1808_SCHMITT_BANK_STRIDE  16
#define RK1808_SCHMITT_PINS_PER_REG 8


/**
 * @brief 算出 rk1808 某引脚施密特触发位的 regmap、寄存器偏移与位偏移
 *
 * @details bank0 在 PMU 域取基址 0x40，其余 bank 在主 GRF 域取基址 0x100 并加
 *          "bank 号减 1 乘 16"的步进，于是 bank1 落在 0x100。两支密度相同：
 *          每寄存器 8 个引脚，寄存器偏移加上"引脚号除以 8 的商乘 4"，位偏移
 *          直接取"引脚号模 8"，即每引脚 1 位，不再像偏置与驱动那样乘位宽。
 *          与 rv1108 的同类回调相比省去密度变量，因为本型号两个域的密度一致。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收施密特位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚施密特位的位号
 * @return 恒为 0，本型号的引脚总能算出一个施密特位
 */
static int rk1808_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK1808_SCHMITT_PMU_OFFSET;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK1808_SCHMITT_GRF_OFFSET;
        *reg += (bank->bank_num - 1) * RK1808_SCHMITT_BANK_STRIDE;
    }

    *reg += ((pin_num / RK1808_SCHMITT_PINS_PER_REG) * 4);
    *bit = pin_num % RK1808_SCHMITT_PINS_PER_REG;

    return 0;
}

#define RK2928_PULL_OFFSET       0x118
#define RK2928_PULL_PINS_PER_REG 16
#define RK2928_PULL_BANK_STRIDE  8


/**
 * @brief 算出 rk2928 某引脚上下拉控制位的 regmap、寄存器偏移与位偏移
 *
 * @details 本代际没有 PMU 与 GRF 的分域，一律用主 regmap。寄存器从基址 0x118
 *          起按"bank 号乘 8"排布，密度是每寄存器 16 个引脚、每引脚 1 位，
 *          所以寄存器偏移加上"引脚号除以 16 的商乘 4"，位偏移取"引脚号模 16"。
 *          这一位不是上下拉的选择值，而是"是否使用芯片默认偏置"的开关：置位
 *          表示禁用默认偏置，故 `rockchip_get_pull()` 与 `rockchip_set_pull()`
 *          对这一代际只做单位的读与写使能，不查 2 位域的档位表。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚控制位的位号
 *
 * @note 函数定义的右括号后多写了一个分号，展开成文件级的空调语句，不产生指令
 *       也不改变符号。属代码现状，本批仅登记不改。
 */
static void rk2928_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK2928_PULL_OFFSET;
    *reg += bank->bank_num * RK2928_PULL_BANK_STRIDE;
    *reg += (pin_num / RK2928_PULL_PINS_PER_REG) * 4;

    *bit = pin_num % RK2928_PULL_PINS_PER_REG;
};

#define RK3128_PULL_OFFSET 0x118


/**
 * @brief 算出 rk3128 某引脚上下拉控制位的 regmap、寄存器偏移与位偏移
 *
 * @details 算法与 `rk2928_calc_pull_reg_and_bit()` 逐句同构：同样只走主 regmap，
 *          同样每寄存器 16 个引脚、每引脚 1 位、跨 bank 步进 8 字节，只是把
 *          基址宏换成本型号的 RK3128_PULL_OFFSET（当前取值与 rk2928 的 0x118
 *          相同），而每寄存器引脚数与跨 bank 步进两个宏仍直接引用 RK2928 前缀
 *          的定义。因此本函数的独立存在只为让两个型号各自换基址，不必把两个
 *          型号绑在同一个基址上。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚控制位的位号
 */
static void rk3128_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3128_PULL_OFFSET;
    *reg += bank->bank_num * RK2928_PULL_BANK_STRIDE;
    *reg += ((pin_num / RK2928_PULL_PINS_PER_REG) * 4);

    *bit = pin_num % RK2928_PULL_PINS_PER_REG;
}

#define RK3188_PULL_OFFSET       0x164
#define RK3188_PULL_BITS_PER_PIN 2
#define RK3188_PULL_PINS_PER_REG 8
#define RK3188_PULL_BANK_STRIDE  16
#define RK3188_PULL_PMU_OFFSET   0x64


/**
 * @brief 算出 rk3188 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号的偏置寄存器可能来自三个不同的系统控制域，所以两支都先做
 *          regmap 回退选择：
 *          - 第一 bank 的前 12 个引脚：regmap 优先取 regmap_pmu，没有则取该
 *            bank 自己的 regmap_pull；寄存器基址在 PMU 情形为 0x64，在 bank
 *            独立 regmap 情形为 0，也就是该 regmap 的起点。位序正常，按每
 *            寄存器 8 个引脚、每引脚 2 位换算。
 *          - 其余 bank 以及第一 bank 的 12 号之后：regmap 优先取全局
 *            regmap_pull，没有则取主 regmap；基址在使用 regmap_pull 时为 0、
 *            否则为 0x164，随后统一先减 4（0x164 已是该 bank 的第 2 个偏置
 *            寄存器）、再加"bank 号乘 16"与"引脚号除以 8 的商乘 4"。
 *            这一支的位序与引脚号相反：组内最低引脚在 15:14 位、最高引脚在
 *            1:0 位，故位偏移取"7 减去引脚号模 8 的差再乘 2"。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num、独立偏置 regmap 与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移，基准随所选 regmap 变化
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3188_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 12 pins of the first bank are located elsewhere */
    if (bank->bank_num == 0 && pin_num < 12) {
        *regmap = info->regmap_pmu ? info->regmap_pmu : bank->regmap_pull;
        *reg    = info->regmap_pmu ? RK3188_PULL_PMU_OFFSET : 0;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
        *bit = pin_num % RK3188_PULL_PINS_PER_REG;
        *bit *= RK3188_PULL_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_pull ? info->regmap_pull : info->regmap_base;
        *reg    = info->regmap_pull ? 0 : RK3188_PULL_OFFSET;

        /* correct the offset, as it is the 2nd pull register */
        *reg -= 4;
        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

        /*
         * The bits in these registers have an inverse ordering
         * with the lowest pin being in bits 15:14 and the highest
         * pin in bits 1:0
         */
        *bit = 7 - (pin_num % RK3188_PULL_PINS_PER_REG);
        *bit *= RK3188_PULL_BITS_PER_PIN;
    }
}

#define RK3288_PULL_OFFSET 0x140


/**
 * @brief 算出 rk3288 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 只有 bank 号这一个分支，没有 rk3188 的独立偏置 regmap 回退，也没有
 *          反向位序：bank0 落在 PMU 域，直接复用 rk3188 的基址宏 0x64、每
 *          寄存器 8 引脚与每引脚 2 位三个宏，不加跨 bank 步进；其余 bank 落在
 *          主 GRF 域，基址 0x140 先减 0x10 再加"bank 号乘 16"（步进宏同样
 *          引用 RK3188 的定义），于是表里第一个 GRF bank 正好落在 0x140，
 *          之后同样按每寄存器 8 个引脚、每引脚 2 位换算，位序正常。
 *          rk3228 与 rk3328 的型号描述把 type 标为 RK3288，但偏置回调另有
 *          自己的实现，本函数只服务真正的 rk3288 表。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3288_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 24 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK3188_PULL_PMU_OFFSET;

        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
        *bit = pin_num % RK3188_PULL_PINS_PER_REG;
        *bit *= RK3188_PULL_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3288_PULL_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
        *bit *= RK3188_PULL_BITS_PER_PIN;
    }
}

#define RK3288_DRV_PMU_OFFSET   0x70
#define RK3288_DRV_GRF_OFFSET   0x1c0
#define RK3288_DRV_BITS_PER_PIN 2
#define RK3288_DRV_PINS_PER_REG 8
#define RK3288_DRV_BANK_STRIDE  16


/**
 * @brief 算出 rk3288 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 分域与偏置回调一样只看 bank 号：bank0 走 PMU 基址 0x70、不加步进，
 *          其余 bank 走主 GRF 基址 0x1c0、先减 0x10 再加"bank 号乘 16"，两支
 *          都按每寄存器 8 个引脚、每引脚 2 位换算，位序正常。与
 *          `rk3288_calc_pull_reg_and_bit()` 的区别仅是三个基址宏换成 DRV 一组。
 *          返回值固定为枚举首值 0，故上层按"回调未指定"处理，改用 bank 表里
 *          该路源的 drv_type 去毫安表取行；rk3288 的 bank 表未填驱动项，
 *          实际取默认行。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk3288_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 24 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK3288_DRV_PMU_OFFSET;

        *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);
        *bit = pin_num % RK3288_DRV_PINS_PER_REG;
        *bit *= RK3288_DRV_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3288_DRV_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
        *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3288_DRV_PINS_PER_REG);
        *bit *= RK3288_DRV_BITS_PER_PIN;
    }

    return DRV_TYPE_IO_DEFAULT;
}

#define RK3228_PULL_OFFSET 0x100


/**
 * @brief 算出 rk3228 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号没有 PMU 侧偏置寄存器，所以只有一条路径：恒用主 regmap，
 *          基址 0x100 直接加"bank 号乘 16"与"引脚号除以 8 的商乘 4"，位偏移
 *          取"引脚号模 8 的余数乘 2"。跨 bank 步进、每寄存器引脚数与每引脚
 *          位数三个宏全部借用 RK3188 的定义，只是基址不再需要像 rk3288 那样
 *          先减 0x10，因为表里的 bank 从 0 号起连续排列。
 *          rk3328 的型号描述也挂本函数，其 bank 表同样是 4 个连续 bank，
 *          故该基址对两个型号的第一个 bank 都成立。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3228_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3228_PULL_OFFSET;
    *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
    *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

    *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
    *bit *= RK3188_PULL_BITS_PER_PIN;
}

#define RK3228_DRV_GRF_OFFSET 0x200


/**
 * @brief 算出 rk3228 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 与同型号的偏置回调一样只有主 regmap 一条路径，差别在于基址换成
 *          0x200，且跨 bank 步进借用 RK3288 的步进宏（当前与 RK3188 的取值
 *          同为 16），每寄存器 8 个引脚、每引脚 2 位也借用 RK3288 的一组宏，
 *          换算式为"基址加 bank 号乘 16 加引脚号除以 8 的商乘 4"，位偏移为
 *          "引脚号模 8 的余数乘 2"。
 *          返回枚举首值 0，故毫安档位行由 bank 表里该路源的 drv_type 决定；
 *          rk3228 与 rk3328 的 bank 表都未填驱动项，实际取默认行。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk3228_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3228_DRV_GRF_OFFSET;
    *reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
    *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

    *bit = (pin_num % RK3288_DRV_PINS_PER_REG);
    *bit *= RK3288_DRV_BITS_PER_PIN;

    return DRV_TYPE_IO_DEFAULT;
}

#define RK3308_PULL_OFFSET 0xa0


/**
 * @brief 算出 rk3308 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号的偏置全在主 GRF 域，没有 PMU 分支：基址 0xa0 起按"bank 号
 *          乘 16"排布，每寄存器 8 个引脚、每引脚 2 位（步进与密度宏都引用
 *          RK3188 的定义），位序正常。注意这一公式对 bank 号从 0 起算，
 *          而同一型号的 mux 域里 bank0 的引脚要靠重排表处理，偏置位不受
 *          重排影响，故这里不做任何例外。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3308_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3308_PULL_OFFSET;
    *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
    *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

    *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
    *bit *= RK3188_PULL_BITS_PER_PIN;
}

#define RK3308_DRV_GRF_OFFSET 0x100


/**
 * @brief 算出 rk3308 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 同样只走主 regmap，基址 0x100，跨 bank 步进借用 RK3288 的步进宏、
 *          每寄存器 8 个引脚与每引脚 2 位借用 RK3288 的一组宏，换算为
 *          "基址加 bank 号乘 16 加引脚号除以 8 的商乘 4"，位偏移为
 *          "引脚号模 8 的余数乘 2"，与偏置回调的差别只有基址。
 *          返回枚举首值 0，档位行由上层回落到 bank 表；rk3308 的 bank 表只带
 *          iomux 标志，故取默认行。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk3308_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3308_DRV_GRF_OFFSET;
    *reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
    *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

    *bit = (pin_num % RK3288_DRV_PINS_PER_REG);
    *bit *= RK3288_DRV_BITS_PER_PIN;

    return DRV_TYPE_IO_DEFAULT;
}

#define RK3366_PULL_GRF_OFFSET 0x110
#define RK3366_PULL_PMU_OFFSET 0x10


/**
 * @brief 算出 rk3366 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号把 bank0 的 32 个引脚与 bank1 的 16 个引脚的偏置位都放在
 *          PMU 域，故按 bank 号是否小于 2 分支，PMU 支的基址是 0x10 再加
 *          "bank 号乘 0x30"，即 bank1 整段往后挪 48 字节，与其它型号"每 bank
 *          16 字节"的步进明显不同。其余 bank 落在主 GRF 域，基址 0x110 先减
 *          0x20 再加"bank 号乘 16"，于是表里第一个 GRF bank（bank2）正好
 *          回到 0x110。两支的密度与位序相同：每寄存器 8 个引脚、每引脚 2 位，
 *          宏全部引用 RK3188 的定义。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移，基准随 PMU 或 GRF 而变
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3366_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The bank0:32 and bank1:16 pins are located in PMU */
    if ((bank->bank_num == 0) || (bank->bank_num == 1)) {
        *regmap = info->regmap_pmu;
        *reg    = RK3366_PULL_PMU_OFFSET + bank->bank_num * 0x30;

        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
        *bit = pin_num % RK3188_PULL_PINS_PER_REG;
        *bit *= RK3188_PULL_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3366_PULL_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x20;
        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
        *bit *= RK3188_PULL_BITS_PER_PIN;
    }
}

#define RK3366_DRV_PMU_OFFSET     0x20
#define RK3366_DRV_GRF_OFFSET     0x210

#define RK3366_DRV_GPIO2B3_OFFSET 0x378
#define RK3366_DRV_GPIO2B3_BITS   4

#define RK3366_DRV_GPIO3A4_OFFSET 0x37c
#define RK3366_DRV_GPIO3A4_BITS   4


/**
 * @brief 算出 rk3366 某引脚驱动强度位的 regmap、偏移、位偏移与档位行号
 *
 * @details 本型号的驱动强度分四类引脚处理，返回的档位行号因此不固定：
 *          - bank0 与 bank1 全段在 PMU 域，基址 0x20 加"bank 号乘 0x30"，
 *            每寄存器 8 个引脚、每引脚 2 位，返回默认行。
 *          - bank2 的 11 号引脚（GPIO2B3）与 bank3 的 4 号引脚（GPIO3A4）
 *            各占一个独立寄存器（0x378 与 0x37c），位偏移固定为 4，
 *            返回宽档距行，即毫安表里 0、6、12、18 那一行。
 *          - 其余引脚在主 GRF 域，基址 0x210 先减 0x20 再加"bank 号乘 16"
 *            与"引脚号除以 8 的商乘 4"，每引脚 2 位；算完偏移后再按引脚号
 *            改档位行：bank2 的 14 号与 24 到 26 号返回宽档距行，bank2 的
 *            16 号返回窄档距行，其余返回默认行。
 *          宽档距的引脚还要配 `rk3366_calc_drv_extra_reg_and_bit()` 给出的
 *          扩展位才能表达 18 以上的目标电流。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚驱动域的起始位
 * @return 该引脚在毫安档位表中的行号，视引脚而定，可能是默认行、宽档距行
 *         或窄档距行
 */
static enum rockchip_pin_drv_type rk3366_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The bank0:32 and bank1:16 pins are located in PMU */
    if ((bank->bank_num == 0) || (bank->bank_num == 1)) {
        *regmap = info->regmap_pmu;
        *reg    = RK3366_DRV_PMU_OFFSET + bank->bank_num * 0x30;

        *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);
        *bit = pin_num % RK3288_DRV_PINS_PER_REG;
        *bit *= RK3288_DRV_BITS_PER_PIN;

        return DRV_TYPE_IO_DEFAULT;
    } else if ((bank->bank_num == 2) && (pin_num == 11)) {
        /* GPIO2B3 is a special case in bank2 */
        *regmap = info->regmap_base;
        *reg    = RK3366_DRV_GPIO2B3_OFFSET;
        *bit    = RK3366_DRV_GPIO2B3_BITS;

        return DRV_TYPE_IO_WIDE_LEVEL;
    } else if ((bank->bank_num == 3) && (pin_num == 4)) {
        /* GPIO3A4 is a special case in bank3 */
        *regmap = info->regmap_base;
        *reg    = RK3366_DRV_GPIO3A4_OFFSET;
        *bit    = RK3366_DRV_GPIO3A4_BITS;

        return DRV_TYPE_IO_WIDE_LEVEL;
    }

    *regmap = info->regmap_base;
    *reg    = RK3366_DRV_GRF_OFFSET;

    /* correct the offset, as we're starting with the 2nd bank */
    *reg -= 0x20;
    *reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
    *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

    *bit = (pin_num % RK3288_DRV_PINS_PER_REG);
    *bit *= RK3288_DRV_BITS_PER_PIN;

    /* special cases need special handle */
    if ((bank->bank_num == 2) && (pin_num == 14)) {
        return DRV_TYPE_IO_WIDE_LEVEL;
    } else if ((bank->bank_num == 2) && (pin_num == 16)) {
        return DRV_TYPE_IO_NARROW_LEVEL;
    } else if ((bank->bank_num == 2) && (pin_num >= 24) && (pin_num <= 26)) {
        return DRV_TYPE_IO_WIDE_LEVEL;
    }

    return DRV_TYPE_IO_DEFAULT;
}

#define RK3366_DRV_GPIO2A_EN_OFFSET 0x360
#define RK3366_DRV_GPIO2A_EP_OFFSET 0x364

#define RK3366_DRV_GPIO2C_EN_OFFSET 0x368
#define RK3366_DRV_GPIO2C_EP_OFFSET 0x36C

#define RK3366_DRV_GPIO2D_EN_OFFSET 0x370
#define RK3366_DRV_GPIO2D_EP_OFFSET 0x374

#define RK3366_DRV_GPIO2B3_E_OFFSET 0x378
#define RK3366_DRV_GPIO2B3_EN_BIT   0
#define RK3366_DRV_GPIO2B3_EP_BIT   2

#define RK3366_DRV_GPIO3A4_E_OFFSET 0x37c
#define RK3366_DRV_GPIO3A4_EN_BIT   0
#define RK3366_DRV_GPIO3A4_EP_BIT   2

#define RK3366_DRV_GPIO2B6_E_OFFSET 0x404
#define RK3366_DRV_GPIO2B6_EN_BIT   12
#define RK3366_DRV_GPIO2B6_EP_BIT   14


/**
 * @brief 算出 rk3366 某引脚扩展驱动位（N 通道与 P 通道加强位）的寄存器与位偏移
 *
 * @details 只有主 regmap，按 bank 分两条完全不同的路径：
 *          - bank2 按"引脚号除以 8"选组：A 组用 0x360、C 组用 0x368、
 *            D 组用 0x370，三者都只给寄存器偏移，位偏移留到组外用通用的
 *            "引脚号模 8 乘 2"算出，与主驱动域的位位置相同，返回
 *            DRV_TYPE_EXTRA_SAME_BITS（上层据此把寄存器再加 4 去写另一通道）。
 *            B 组不给整组地址，而是只认两个特例：11 号引脚用 0x378 的 0 位、
 *            14 号引脚用 0x404 的 12 位，两者位偏移在此直接给定并返回
 *            DRV_TYPE_EXTRA_SAME_OFFSET（上层据此在同一寄存器内把位号加 2
 *            去写另一通道）；B 组内其它引脚返回 -1 表示本引脚没有扩展位。
 *            除以 8 大于 3 的引脚号同样返回 -1。
 *          - 其它 bank 只服务 GPIO3A4 一个特例：命中后寄存器为 0x37c、
 *            位偏移为 0，返回 DRV_TYPE_EXTRA_SAME_OFFSET。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收扩展位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收扩展位所在寄存器字节偏移
 * @param[out] bit     接收该引脚扩展 N 通道的起始位
 * @return 扩展位的排布方式；该引脚没有扩展位时返回 -1
 *
 * @note 返回 -1 落在 `enum rockchip_pin_extra_drv_type` 的取值范围之外，
 *       上层 `rockchip_set_drive_perpin()` 把它与两种合法排布比较后落入
 *       兜底分支返回 -EINVAL，因而不会误用偏移，但这个返回值本身不是枚举值。
 *       另外判断 GPIO3A4 特例的条件写作"引脚号不等于 4 且 bank 号不等于 3"，
 *       于是任意 bank 里引脚号恰为 4 的引脚也会命中并返回 GRF 的 0x37c，
 *       其中 bank0 与 bank1 的 4 号引脚本应只由 PMU 域驱动。属代码现状，
 *       本批仅登记不改。
 */
static enum rockchip_pin_extra_drv_type rk3366_calc_drv_extra_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;

    if (bank->bank_num == 2) {
        switch (pin_num / 8) {
            case 0:
                *reg = RK3366_DRV_GPIO2A_EN_OFFSET;
                break;

            case 1:

                /* special cases need special handle */
                if (pin_num == 11) {
                    *reg = RK3366_DRV_GPIO2B3_E_OFFSET;
                    *bit = RK3366_DRV_GPIO2B3_EN_BIT;
                } else if (pin_num == 14) {
                    *reg = RK3366_DRV_GPIO2B6_E_OFFSET;
                    *bit = RK3366_DRV_GPIO2B6_EN_BIT;
                } else {
                    return -1;
                }

                return DRV_TYPE_EXTRA_SAME_OFFSET;

            case 2:
                *reg = RK3366_DRV_GPIO2C_EN_OFFSET;
                break;

            case 3:
                *reg = RK3366_DRV_GPIO2D_EN_OFFSET;
                break;

            default:
                return -1;
        }

        *bit = pin_num % RK3288_DRV_PINS_PER_REG;
        *bit *= RK3288_DRV_BITS_PER_PIN;

        return DRV_TYPE_EXTRA_SAME_BITS;
    }

    /* GPIO3A4 is a special case */
    if ((pin_num != 4) && (bank->bank_num != 3)) {
        return -1;
    }

    *reg = RK3366_DRV_GPIO3A4_E_OFFSET;
    *bit = RK3366_DRV_GPIO3A4_EN_BIT;

    return DRV_TYPE_EXTRA_SAME_OFFSET;
}

#define RK3368_PULL_GRF_OFFSET 0x100
#define RK3368_PULL_PMU_OFFSET 0x10


/**
 * @brief 算出 rk3368 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details 只有 bank0 的偏置位在 PMU 域（基址 0x10，不加步进），其余 bank
 *          全在主 GRF 域，基址 0x100 先减 0x10 再加"bank 号乘 16"，于是
 *          表里第一个 GRF bank（bank1）落在 0x100。两支密度与位序相同：
 *          每寄存器 8 个引脚、每引脚 2 位，宏全部引用 RK3188 的定义。
 *          与 rk3366 的区别是 PMU 支不再按 bank 号加 0x30 的段偏移，
 *          因为本型号只有 bank0 在 PMU。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3368_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 32 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK3368_PULL_PMU_OFFSET;

        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
        *bit = pin_num % RK3188_PULL_PINS_PER_REG;
        *bit *= RK3188_PULL_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3368_PULL_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
        *bit *= RK3188_PULL_BITS_PER_PIN;
    }
}

#define RK3368_DRV_PMU_OFFSET 0x20
#define RK3368_DRV_GRF_OFFSET 0x200


/**
 * @brief 算出 rk3368 某引脚驱动强度位的 regmap、寄存器偏移与位偏移
 *
 * @details 布局与同型号的偏置回调同构，只有基址不同：bank0 走 PMU 的 0x20，
 *          其余 bank 走主 GRF 的 0x200 并先减 0x10、再加"bank 号乘 16"。
 *          每寄存器 8 个引脚与每引脚 2 位这组宏本函数引用的是 RK3288 的定义
 *          （取值与 RK3188 的相同），而偏置回调引用 RK3188 的一组，读代码时
 *          要注意两支配对引用的宏名不同。返回枚举首值 0，档位行交由上层
 *          回落到 bank 表，本型号 bank 表未填驱动项，故取默认行。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk3368_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The first 32 pins of the first bank are located in PMU */
    if (bank->bank_num == 0) {
        *regmap = info->regmap_pmu;
        *reg    = RK3368_DRV_PMU_OFFSET;

        *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);
        *bit = pin_num % RK3288_DRV_PINS_PER_REG;
        *bit *= RK3288_DRV_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3368_DRV_GRF_OFFSET;

        /* correct the offset, as we're starting with the 2nd bank */
        *reg -= 0x10;
        *reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
        *reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3288_DRV_PINS_PER_REG);
        *bit *= RK3288_DRV_BITS_PER_PIN;
    }

    return DRV_TYPE_IO_DEFAULT;
}

#define RK3399_PULL_GRF_OFFSET   0xe040
#define RK3399_PULL_PMU_OFFSET   0x40
#define RK3399_DRV_3BITS_PER_PIN 3


/**
 * @brief 算出 rk3399 某引脚上下拉位的 regmap、寄存器偏移与位偏移
 *
 * @details bank0 的 16 个引脚与 bank1 的 32 个引脚在 PMU 域，基址 0x40 再加
 *          "bank 号乘 16"，于是 bank0 落在 0x40、bank1 落在 0x50，这一段不做
 *          基址修正。其余 bank 在主 GRF 域，基址 0xe040 先减 0x20 再加
 *          "bank 号乘 16"，由于本型号表里第一个 GRF bank 是 bank2，减 0x20
 *          后正好回到 0xe040。两支都按每寄存器 8 个引脚、每引脚 2 位换算，
 *          步进与密度宏全部引用 RK3188 的定义，位序正常。
 *          每引脚究竟是 2 位还是别的宽度由 `rk3399_calc_drv_reg_and_bit()`
 *          管驱动域，本函数只管偏置域。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收偏置位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚 2 位域的起始位
 */
static void rk3399_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    /* The bank0:16 and bank1:32 pins are located in PMU */
    if ((bank->bank_num == 0) || (bank->bank_num == 1)) {
        *regmap = info->regmap_pmu;
        *reg    = RK3399_PULL_PMU_OFFSET;

        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;

        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
        *bit = pin_num % RK3188_PULL_PINS_PER_REG;
        *bit *= RK3188_PULL_BITS_PER_PIN;
    } else {
        *regmap = info->regmap_base;
        *reg    = RK3399_PULL_GRF_OFFSET;

        /* correct the offset, as we're starting with the 3rd bank */
        *reg -= 0x20;
        *reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
        *reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

        *bit = (pin_num % RK3188_PULL_PINS_PER_REG);
        *bit *= RK3188_PULL_BITS_PER_PIN;
    }
}


/**
 * @brief 算出 rk3399 某引脚驱动强度域的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号不再用"基址加步进"的方式算驱动寄存器，而是直接取 bank 表里
 *          该路驱动源已经填好的偏移：`rockchip_pinctrl_get_soc_data()` 早先
 *          已按 PMU 或 GRF 分别把 grf_drv_offset 与 pmu_drv_offset 逐组累加，
 *          累加宽度取决于该路 drv_type 是否为 8 档变体（是则占 8 字节），
 *          因此这里只需取 `bank->drv[pin_num 除以 8].offset`。
 *          regmap 由 bank 号决定：bank0 与 bank1 取 PMU 域，其余取主 GRF。
 *          位宽同样看该路 drv_type：1.8V 与 3.0V 自动识别、以及仅 3.3V 两种
 *          变体有 8 档，每引脚占 3 位，其余每引脚 2 位，故位偏移为
 *          "引脚号模 8 分别乘 3 或乘 2"。
 *          返回值固定为枚举首值 0，档位行由上层回落到同一个
 *          `bank->drv[drv_num].drv_type`，即真正决定毫安表行号的是 bank 表。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num、四路驱动源描述与全局实例
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收驱动强度域所在 regmap 的指针地址
 * @param[out] reg     接收该路驱动源的寄存器字节偏移，取自 bank 表
 * @param[out] bit     接收该引脚驱动域的起始位，位宽随驱动变体而定
 * @return 恒为 DRV_TYPE_IO_DEFAULT，即由调用方回落到 bank 表的驱动变体
 */
static enum rockchip_pin_drv_type rk3399_calc_drv_reg_and_bit(
    struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info    = bank->drvdata;
    int                      drv_num = (pin_num / 8);

    /*  The bank0:16 and bank1:32 pins are located in PMU */
    if ((bank->bank_num == 0) || (bank->bank_num == 1)) {
        *regmap = info->regmap_pmu;
    } else {
        *regmap = info->regmap_base;
    }

    *reg = bank->drv[drv_num].offset;

    if ((bank->drv[drv_num].drv_type == DRV_TYPE_IO_1V8_3V0_AUTO) || (bank->drv[drv_num].drv_type == DRV_TYPE_IO_3V3_ONLY)) {
        *bit = (pin_num % 8) * 3;
    } else {
        *bit = (pin_num % 8) * 2;
    }

    return DRV_TYPE_IO_DEFAULT;
}

static int rockchip_perpin_drv_list[DRV_TYPE_MAX][8] = {
    {2, 4,  8,  12, -1, -1, -1, -1},
    {3, 6,  9,  12, -1, -1, -1, -1},
    {5, 10, 15, 20, -1, -1, -1, -1},
    {4, 6,  8,  10, 12, 14, 16, 18},
    {4, 7,  10, 13, 16, 19, 22, 26},
    {0, 6,  12, 18, -1, -1, -1, -1},
    {4, 8,  12, 16, -1, -1, -1, -1}
};


/**
 * @brief 读回某引脚当前驱动强度档位对应的毫安数
 *
 * @details 先由 ctrl 的驱动回调给出 regmap、寄存器偏移、位偏移与档位行号；
 *          回调返回 0 时视为"未指定"，改用 bank 表里该路驱动源的 drv_type，
 *          因此大多数型号的行号实际来自 bank 表。随后按变体分四条路径：
 *          - 1.8V 与 3.0V 自动识别、仅 3.3V 两种变体每引脚占 3 位。位偏移在
 *            0 到 12 之间是常规情形；恰为 15 时该 3 位域跨两个寄存器，于是
 *            先读本寄存器取 15 位当作最低位、再读后一个寄存器取低 2 位当作
 *            高 2 位，拼成下标后直接查表返回，不再走公共路径；18 到 21 时
 *            整个域落在后一个寄存器内，把寄存器加 4、位偏移减 16 后走公共
 *            路径；其余位偏移属非法，打印后返回 -EINVAL。
 *          - 宽档距变体额外要求 ctrl 带扩展驱动回调，否则返回 -EINVAL。先按
 *            2 位读出主域下标，再调扩展回调取 N 通道位并读出 2 位，最终值为
 *            表中毫安数加上该值的两倍，即扩展位每档补 2 毫安。
 *          - 默认、1.8V 或 3.0V 共用、仅 1.8V、窄档距四种变体都按 2 位读。
 *          - 其它行号打印后返回 -EINVAL。
 *          公共路径为读寄存器、右移位偏移、按位宽截断，最后用下标去
 *          `rockchip_perpin_drv_list` 取毫安数。
 *
 * @param[in] bank    引脚所属 bank，提供驱动源描述与全局实例反查
 * @param[in] pin_num bank 内引脚序号
 * @return 成功返回该档位的毫安数；档位行号或位偏移非法返回 -EINVAL；
 *         任一寄存器读失败返回底层错误码
 *
 * @note 返回值既是毫安数又是错误码载体，调用方只能按负值判错；宽档距一支
 *       把扩展回调的排布返回值丢弃不用，只取它的寄存器与位偏移。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_get_drive_perpin(struct rockchip_pin_bank *bank, int pin_num)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap, *extra_regmap;
    int                       reg, ret, extra_reg;
    uint32_t                  data, temp, rmask_bits;
    uint8_t                   bit, extra_bit;
    int                       drv_type;

    drv_type = ctrl->drv_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (!drv_type) {
        drv_type = bank->drv[pin_num / 8].drv_type;
    }

    switch (drv_type) {
        case DRV_TYPE_IO_1V8_3V0_AUTO:
        case DRV_TYPE_IO_3V3_ONLY:
            rmask_bits = RK3399_DRV_3BITS_PER_PIN;

            switch (bit) {
                case 0 ... 12:
                    /* regular case, nothing to do */
                    break;

                case 15:
                    /*
                     * drive-strength offset is special, as it is
                     * spread over 2 registers
                     */
                    ret = regmap_read(regmap, reg, &data);

                    if (ret) {
                        return ret;
                    }

                    ret = regmap_read(regmap, reg + 0x4, &temp);

                    if (ret) {
                        return ret;
                    }

                    /*
                     * the bit data[15] contains bit 0 of the value
                     * while temp[1:0] contains bits 2 and 1
                     */
                    data >>= 15;
                    temp &= 0x3;
                    temp <<= 1;
                    data |= temp;

                    return rockchip_perpin_drv_list[drv_type][data];

                case 18 ... 21:
                    /* setting fully enclosed in the second register */
                    reg += 4;
                    bit -= 16;
                    break;

                default:
                    dev_err(info->dev, "unsupported bit: %d for pinctrl drive type: %d\n", bit, drv_type);
                    return -EINVAL;
            }

            break;

        case DRV_TYPE_IO_WIDE_LEVEL:
            if (!ctrl->drv_calc_extra_reg) {
                return -EINVAL;
            }

            rmask_bits = RK3288_DRV_BITS_PER_PIN;
            /* enable the write to the equivalent lower bits */
            ret        = regmap_read(regmap, reg, &data);

            if (ret) {
                return ret;
            }

            data >>= bit;
            data &= (1 << rmask_bits) - 1;

            /*
             * assume the drive strength of N channel and
             * P channel are the same.
             */
            ctrl->drv_calc_extra_reg(bank, pin_num, &extra_regmap, &extra_reg, &extra_bit);

            /*
             * It is enough to read one channel drive strength,
             * this is N channel.
             */
            ret = regmap_read(extra_regmap, extra_reg, &temp);

            if (ret) {
                return ret;
            }

            temp >>= extra_bit;
            temp &= (1 << rmask_bits) - 1;

            return (rockchip_perpin_drv_list[drv_type][data]) + (temp * 2);

        case DRV_TYPE_IO_DEFAULT:
        case DRV_TYPE_IO_1V8_OR_3V0:
        case DRV_TYPE_IO_1V8_ONLY:
        case DRV_TYPE_IO_NARROW_LEVEL:
            rmask_bits = RK3288_DRV_BITS_PER_PIN;
            break;

        default:
            dev_err(info->dev, "unsupported pinctrl drive type: %d\n", drv_type);
            return -EINVAL;
    }

    ret = regmap_read(regmap, reg, &data);

    if (ret) {
        return ret;
    }

    data >>= bit;
    data &= (1 << rmask_bits) - 1;

    return rockchip_perpin_drv_list[drv_type][data];
}


/**
 * @brief 把目标毫安数换算成档位下标并写入某引脚的驱动强度域
 *
 * @details 前半段做档位查找：驱动回调给出的行号为 0 时改用 bank 表里的
 *          drv_type；宽档距变体不接受奇数也不接受大于 24 的目标值，命中时
 *          下标取"目标值与 18 的较小者除以 6"，即超过 18 的部分要靠扩展位
 *          表达；其余变体在该行 8 个档位里线性找与目标值相等的项，遇到表内
 *          负数占位就把该负数当错误码返回。找不到即 ret 仍为初值 -EINVAL，
 *          打印后返回，寄存器不会被碰。
 *          后半段按变体写硬件：
 *          - 3 位宽的两种变体：位偏移恰为 15 时拆成两次写，先在本寄存器用
 *            BIT(15) 加高 16 位的 BIT(31) 作写使能写入下标的最低位，再在后一
 *            个寄存器用低 2 位加对应写使能写入下标右移 1 位剩下的两位，随后
 *            直接返回；位偏移 18 到 21 时把寄存器加 4、位偏移减 16 后并入
 *            公共路径；其它位偏移打印后返回 -EINVAL。
 *          - 宽档距变体：扩展值为"目标毫安减去表内档位再右移 1 位"，先调
 *            扩展回调拿到 N 通道位并写之，再按排布推 P 通道位（同偏移型把
 *            位号加 2、同位型把寄存器加 4，其它情形返回 -EINVAL）并写之；
 *            两次写失败都固定返回 -EINVAL，不回传底层错误码。之后并入公共
 *            路径写主域。
 *          - 2 位宽的四种变体直接走公共路径；未知变体返回 -EINVAL。
 *          公共路径按 Rockchip 高 16 位写使能惯例，把位宽掩码左移"位偏移加
 *          16"作使能、再与右移回来的自身或成写掩码，或上下标左移后的值，
 *          交给 regmap_update_bits 提交，其返回值即本函数返回值。
 *
 * @param[in] bank     引脚所属 bank，提供驱动源描述与全局实例反查
 * @param[in] pin_num  bank 内引脚序号
 * @param[in] strength 目标驱动电流，单位为毫安
 * @return 成功返回底层 regmap 操作的返回值；目标档位非法、位偏移非法或
 *         排布方式未知返回对应负错误码
 */
static int rockchip_set_drive_perpin(struct rockchip_pin_bank *bank, int pin_num, int strength)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap, *extra_regmap;
    int                       reg, ret, i;
    uint32_t                  data, temp, rmask, rmask_bits;
    uint8_t                   bit, extra_bit;
    int                       drv_type, extra_drv_type = 0;
    int                       extra_value, extra_reg;

    dev_dbg(info->dev, "setting drive of GPIO%d-%d to %d\n", bank->bank_num, pin_num, strength);

    drv_type = ctrl->drv_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (!drv_type) {
        drv_type = bank->drv[pin_num / 8].drv_type;
    }

    ret = -EINVAL;

    if (drv_type == DRV_TYPE_IO_WIDE_LEVEL) {
        if ((strength % 2 == 0) && (strength <= 24)) {
            ret = ((strength > 18) ? 18 : strength) / 6;
        }
    } else {
        for (i = 0; i < ARRAY_SIZE(rockchip_perpin_drv_list[drv_type]); i++) {
            if (rockchip_perpin_drv_list[drv_type][i] < 0) {
                ret = rockchip_perpin_drv_list[drv_type][i];
                break;
            } else if (rockchip_perpin_drv_list[drv_type][i] == strength) {
                ret = i;
                break;
            }
        }
    }

    if (ret < 0) {
        dev_err(info->dev, "unsupported driver strength %d\n", strength);
        return ret;
    }

    switch (drv_type) {
        case DRV_TYPE_IO_1V8_3V0_AUTO:
        case DRV_TYPE_IO_3V3_ONLY:
            rmask_bits = RK3399_DRV_3BITS_PER_PIN;

            switch (bit) {
                case 0 ... 12:
                    /* regular case, nothing to do */
                    break;

                case 15:
                    /*
                     * drive-strength offset is special, as it is spread
                     * over 2 registers, the bit data[15] contains bit 0
                     * of the value while temp[1:0] contains bits 2 and 1
                     */
                    data  = (ret & 0x1) << 15;
                    temp  = (ret >> 0x1) & 0x3;

                    rmask = BIT(15) | BIT(31);
                    data |= BIT(31);
                    ret = regmap_update_bits(regmap, reg, rmask, data);

                    if (ret) {
                        return ret;
                    }

                    rmask = 0x3 | (0x3 << 16);
                    temp |= (0x3 << 16);
                    reg += 0x4;
                    ret = regmap_update_bits(regmap, reg, rmask, temp);

                    return ret;

                case 18 ... 21:
                    /* setting fully enclosed in the second register */
                    reg += 4;
                    bit -= 16;
                    break;

                default:
                    dev_err(info->dev, "unsupported bit: %d for pinctrl drive type: %d\n", bit, drv_type);
                    return -EINVAL;
            }

            break;

        case DRV_TYPE_IO_WIDE_LEVEL:
            if (!ctrl->drv_calc_extra_reg) {
                return -EINVAL;
            }

            extra_value    = ((strength - rockchip_perpin_drv_list[drv_type][ret])) >> 1;
            rmask_bits     = RK3288_DRV_BITS_PER_PIN;

            /*
             * assume the drive strength of N channel and
             * P channel are the same.
             */
            extra_drv_type = ctrl->drv_calc_extra_reg(bank, pin_num, &extra_regmap, &extra_reg, &extra_bit);

            /* enable the write to the equivalent lower bits */
            data           = ((1 << rmask_bits) - 1) << (extra_bit + 16);
            rmask          = data | (data >> 16);
            data |= (extra_value << extra_bit);

            /* write drive strength of N channel */
            if (regmap_update_bits(extra_regmap, extra_reg, rmask, data)) {
                return -EINVAL;
            }

            if (extra_drv_type == DRV_TYPE_EXTRA_SAME_OFFSET) {
                extra_bit += 2;
            } else if (extra_drv_type == DRV_TYPE_EXTRA_SAME_BITS) {
                extra_reg += 0x4;
            } else {
                return -EINVAL;
            }

            /* enable the write to the equivalent lower bits */
            data  = ((1 << rmask_bits) - 1) << (extra_bit + 16);
            rmask = data | (data >> 16);
            data |= (extra_value << extra_bit);

            /* write drive strength of P channel */
            if (regmap_update_bits(extra_regmap, extra_reg, rmask, data)) {
                return -EINVAL;
            }

            break;

        case DRV_TYPE_IO_DEFAULT:
        case DRV_TYPE_IO_1V8_OR_3V0:
        case DRV_TYPE_IO_1V8_ONLY:
        case DRV_TYPE_IO_NARROW_LEVEL:
            rmask_bits = RK3288_DRV_BITS_PER_PIN;
            break;

        default:
            dev_err(info->dev, "unsupported pinctrl drive type: %d\n", drv_type);
            return -EINVAL;
    }

    /* enable the write to the equivalent lower bits */
    data  = ((1 << rmask_bits) - 1) << (bit + 16);
    rmask = data | (data >> 16);
    data |= (ret << bit);

    ret = regmap_update_bits(regmap, reg, rmask, data);

    return ret;
}

static int rockchip_pull_list[PULL_TYPE_MAX][4] = {
    {PIN_CONFIG_BIAS_DISABLE, PIN_CONFIG_BIAS_PULL_UP,   PIN_CONFIG_BIAS_PULL_DOWN, PIN_CONFIG_BIAS_BUS_HOLD},
    {PIN_CONFIG_BIAS_DISABLE, PIN_CONFIG_BIAS_PULL_DOWN, PIN_CONFIG_BIAS_DISABLE,   PIN_CONFIG_BIAS_PULL_UP },
};


/**
 * @brief 读回某引脚当前的上下拉配置常量
 *
 * @details rk3066b 没有任何偏置寄存器，直接报告为禁用，连回调都不调用。
 *          其余型号先由偏置回调算出 regmap、寄存器偏移与位偏移，紧接着读
 *          该寄存器（读失败即把错误码原样返回），再按代际解释读回值：
 *          - rk2928 与 rk3128 每引脚只有 1 位，该位为 0 表示沿用芯片默认
 *            偏置，为 1 表示已放弃默认偏置，故只可能返回这两个常量之一。
 *          - 其余代际每引脚 2 位：以 bank 表里该路源的 pull_type 作行号，
 *            把读回值右移位偏移、按 2 位截断后作列号，取
 *            `rockchip_pull_list` 中的 pin config 常量返回，因此 1.8V 专用
 *            那一行的禁用与保持语义与该表一致。
 *          - 未知代际打印后返回 -EINVAL。
 *
 * @param[in] bank    引脚所属 bank，提供 pull_type 数组与全局实例反查
 * @param[in] pin_num bank 内引脚序号
 * @return 成功返回 PIN_CONFIG_BIAS_ 前缀的某个配置常量；代际未知返回 -EINVAL；
 *         寄存器读失败返回底层错误码
 */
static int rockchip_get_pull(struct rockchip_pin_bank *bank, int pin_num)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret, pull_type;
    uint8_t                   bit;
    uint32_t                  data;

    /* rk3066b does support any pulls */
    if (ctrl->type == RK3066B) {
        return PIN_CONFIG_BIAS_DISABLE;
    }

    ctrl->pull_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    ret = regmap_read(regmap, reg, &data);

    if (ret) {
        return ret;
    }

    switch (ctrl->type) {
        case RK2928:
        case RK3128:
            return !(data & BIT(bit)) ? PIN_CONFIG_BIAS_PULL_PIN_DEFAULT : PIN_CONFIG_BIAS_DISABLE;

        case PX30:
        case RV1108:
        case RK1808:
        case RK3188:
        case RK3288:
        case RK3308:
        case RK3366:
        case RK3368:
        case RK3399:
            pull_type = bank->pull_type[pin_num / 8];
            data >>= bit;
            data &= (1 << RK3188_PULL_BITS_PER_PIN) - 1;

            return rockchip_pull_list[pull_type][data];

        default:
            dev_err(info->dev, "unsupported pinctrl type\n");
            return -EINVAL;
    };
}


/**
 * @brief 设置某引脚的上下拉，把 pin config 常量翻成寄存器域值写回
 *
 * @details rk3066b 没有偏置寄存器：要求禁用视为成功返回 0，要求其它偏置
 *          返回 -EINVAL。其余型号先由偏置回调算出寄存器，再按代际分两条路：
 *          - rk2928 与 rk3128：每引脚 1 位，写的是"放弃默认偏置"的开关。
 *            构造的值总带位偏移加 16 的写使能位，只有在要求禁用偏置时才把
 *            该位本身也置上，然后用 regmap_write 整字写入，不走读改写。
 *          - 其余代际：以该路源的 pull_type 作行号，在 `rockchip_pull_list`
 *            的那一行里线性找与入参常量相等的列号；找不到时列号保持初值
 *            -EINVAL，打印后返回，寄存器不会被碰。命中后按每引脚 2 位的
 *            高 16 位写使能惯例构造掩码与数据，用 regmap_update_bits 写入
 *            列号。注意上拉与下拉在 1.8V 专用那一行里分别落在列 3 与列 1，
 *            禁用则可能对应两个列，写入的是首次匹配到的列号。
 *          - 未知代际打印后返回 -EINVAL。
 *
 * @param[in] bank    引脚所属 bank，提供 pull_type 数组与全局实例反查
 * @param[in] pin_num bank 内引脚序号
 * @param[in] pull    目标偏置，取 PIN_CONFIG_BIAS_ 前缀的配置常量
 * @return 成功返回底层 regmap 操作的返回值；偏置常量不被该行支持或代际未知
 *         返回 -EINVAL
 */
static int rockchip_set_pull(struct rockchip_pin_bank *bank, int pin_num, int pull)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret, i, pull_type;
    uint8_t                   bit;
    uint32_t                  data, rmask;

    dev_dbg(info->dev, "setting pull of GPIO%d-%d to %d\n", bank->bank_num, pin_num, pull);

    /* rk3066b does support any pulls */
    if (ctrl->type == RK3066B) {
        return pull ? -EINVAL : 0;
    }

    ctrl->pull_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    switch (ctrl->type) {
        case RK2928:
        case RK3128:
            data = BIT(bit + 16);

            if (pull == PIN_CONFIG_BIAS_DISABLE) {
                data |= BIT(bit);
            }

            ret = regmap_write(regmap, reg, data);
            break;

        case PX30:
        case RV1108:
        case RK1808:
        case RK3188:
        case RK3288:
        case RK3308:
        case RK3366:
        case RK3368:
        case RK3399:
            pull_type = bank->pull_type[pin_num / 8];
            ret       = -EINVAL;

            for (i = 0; i < ARRAY_SIZE(rockchip_pull_list[pull_type]); i++) {
                if (rockchip_pull_list[pull_type][i] == pull) {
                    ret = i;
                    break;
                }
            }

            if (ret < 0) {
                dev_err(info->dev, "unknown pull setting %d\n", pull);
                return ret;
            }

            /* enable the write to the equivalent lower bits */
            data  = ((1 << RK3188_PULL_BITS_PER_PIN) - 1) << (bit + 16);
            rmask = data | (data >> 16);
            data |= (ret << bit);

            ret = regmap_update_bits(regmap, reg, rmask, data);
            break;

        default:
            dev_err(info->dev, "unsupported pinctrl type\n");
            return -EINVAL;
    }

    return ret;
}

#define PX30_SCHMITT_PMU_OFFSET       0x38
#define PX30_SCHMITT_GRF_OFFSET       0xc0
#define PX30_SCHMITT_PINS_PER_PMU_REG 16
#define PX30_SCHMITT_BANK_STRIDE      16
#define PX30_SCHMITT_PINS_PER_GRF_REG 8


/**
 * @brief 算出 px30 某引脚施密特触发位的 regmap、寄存器偏移与位偏移
 *
 * @details bank0 在 PMU 域，基址 0x38 且不加跨 bank 步进，每寄存器容纳 16 个
 *          引脚；其余 bank 在主 GRF 域，基址 0xc0 加"bank 号减 1 乘 16"，
 *          每寄存器只容纳 8 个引脚。两个域的密度正好与 rv1108 的同类回调相反，
 *          所以每寄存器引脚数存进局部变量后统一换算：寄存器偏移加上"引脚号
 *          除以密度的商乘 4"，位偏移取"引脚号模密度"，每引脚 1 位。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收施密特位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚施密特位的位号
 * @return 恒为 0，本型号的引脚总能算出一个施密特位
 */
static int px30_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;
    int                      pins_per_reg;

    if (bank->bank_num == 0) {
        *regmap      = info->regmap_pmu;
        *reg         = PX30_SCHMITT_PMU_OFFSET;
        pins_per_reg = PX30_SCHMITT_PINS_PER_PMU_REG;
    } else {
        *regmap      = info->regmap_base;
        *reg         = PX30_SCHMITT_GRF_OFFSET;
        pins_per_reg = PX30_SCHMITT_PINS_PER_GRF_REG;
        *reg += (bank->bank_num - 1) * PX30_SCHMITT_BANK_STRIDE;
    }

    *reg += ((pin_num / pins_per_reg) * 4);
    *bit = pin_num % pins_per_reg;

    return 0;
}

#define RK3308_SCHMITT_PINS_PER_REG 8
#define RK3308_SCHMITT_BANK_STRIDE  16
#define RK3308_SCHMITT_GRF_OFFSET   0x1a0


/**
 * @brief 算出 rk3308 某引脚施密特触发位的 regmap、寄存器偏移与位偏移
 *
 * @details 本型号的施密特位全部在主 GRF 域，没有 PMU 分支，因而 regmap 恒取
 *          实例的主 regmap。基址 0x1a0 起按"bank 号乘 16"排布，每寄存器 8 个
 *          引脚、每引脚 1 位，故寄存器偏移再加上"引脚号除以 8 的商乘 4"，
 *          位偏移取"引脚号模 8"。与 rk3328 的同类回调相比，本型号的跨 bank
 *          步进是 16 而非 8、每寄存器引脚数是 8 而非 16。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收施密特位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚施密特位的位号
 * @return 恒为 0，本型号的引脚总能算出一个施密特位
 */
static int rk3308_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3308_SCHMITT_GRF_OFFSET;

    *reg += bank->bank_num * RK3308_SCHMITT_BANK_STRIDE;
    *reg += ((pin_num / RK3308_SCHMITT_PINS_PER_REG) * 4);
    *bit = pin_num % RK3308_SCHMITT_PINS_PER_REG;

    return 0;
}

#define RK3328_SCHMITT_BITS_PER_PIN 1
#define RK3328_SCHMITT_PINS_PER_REG 16
#define RK3328_SCHMITT_BANK_STRIDE  8
#define RK3328_SCHMITT_GRF_OFFSET   0x380


/**
 * @brief 算出 rk3328 某引脚施密特触发位的 regmap、寄存器偏移与位偏移
 *
 * @details 与 rk3308 版同样只用主 regmap，但排布更密：基址 0x380 起按
 *          "bank 号乘 8"排布，每寄存器容纳 16 个引脚，故寄存器偏移加上
 *          "引脚号除以 16 的商乘 4"，位偏移取"引脚号模 16"，每引脚 1 位。
 *          本型号把 bank 号乘 8 与每寄存器 16 引脚这两处写成自己的宏，
 *          不再借用 rk3188 或 rk3288 的定义。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收施密特位所在 regmap 的指针地址，恒为主 regmap
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚施密特位的位号
 * @return 恒为 0，本型号的引脚总能算出一个施密特位
 *
 * @note 随本函数定义的每引脚位数宏在函数体内未被引用，位偏移本就是按
 *       "每引脚 1 位"直接取模得到的。属代码现状，本批仅登记不改。
 */
static int rk3328_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;

    *regmap                       = info->regmap_base;
    *reg                          = RK3328_SCHMITT_GRF_OFFSET;

    *reg += bank->bank_num * RK3328_SCHMITT_BANK_STRIDE;
    *reg += ((pin_num / RK3328_SCHMITT_PINS_PER_REG) * 4);
    *bit = pin_num % RK3328_SCHMITT_PINS_PER_REG;

    return 0;
}


/**
 * @brief 读回某引脚施密特触发整形的使能状态
 *
 * @details 使能位落在 GRF 还是 PMU、寄存器与位号全部由型号自带的施密特回调
 *          决定，本函数只负责该回调返回非 0 时把错误码传出，随后读一次寄存器
 *          并取该位。整条路径没有读改写，只有一次 regmap_read，故不需要自旋锁，
 *          也不动 bank 的时钟。
 *
 * @param[in] bank    引脚所属 bank，提供全局实例与回调入口
 * @param[in] pin_num bank 内引脚序号
 * @return 成功返回该位的值，0 表示未启用、1 表示已启用；回调判定无施密特位或
 *         寄存器读失败时返回对应负错误码
 */
static int rockchip_get_schmitt(struct rockchip_pin_bank *bank, int pin_num)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret;
    uint8_t                   bit;
    uint32_t                  data;

    ret = ctrl->schmitt_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (ret) {
        return ret;
    }

    ret = regmap_read(regmap, reg, &data);

    if (ret) {
        return ret;
    }

    data >>= bit;
    return data & 0x1;
}


/**
 * @brief 设置某引脚施密特触发整形的使能位
 *
 * @details 先由施密特回调定出 regmap、寄存器与位号，非 0 即返回其错误码。
 *          写值时按 Rockchip 高 16 位写使能惯例只动这一位：数据是位偏移加 16
 *          处的使能位或上"使能值左移位偏移"，掩码是同样的使能位或上该位本身，
 *          交给 regmap_update_bits 提交，因此相邻引脚的位保持不变；入参大于 1
 *          时也会被掩码截成该位上的值。
 *
 * @param[in] bank    引脚所属 bank，提供全局实例与回调入口
 * @param[in] pin_num bank 内引脚序号
 * @param[in] enable  非 0 表示启用施密特输入整形，0 表示关闭
 * @return 成功返回底层 regmap_update_bits 的返回值；无施密特位或位偏移非法
 *         返回其错误码
 */
static int rockchip_set_schmitt(struct rockchip_pin_bank *bank, int pin_num, int enable)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret;
    uint8_t                   bit;
    uint32_t                  data, rmask;

    dev_dbg(info->dev, "setting input schmitt of GPIO%d-%d to %d\n", bank->bank_num, pin_num, enable);

    ret = ctrl->schmitt_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (ret) {
        return ret;
    }

    /* enable the write to the equivalent lower bits */
    data  = BIT(bit + 16) | (enable << bit);
    rmask = BIT(bit + 16) | BIT(bit);

    return regmap_update_bits(regmap, reg, rmask, data);
}

#define PX30_SLEW_RATE_PMU_OFFSET       0x30
#define PX30_SLEW_RATE_GRF_OFFSET       0x90
#define PX30_SLEW_RATE_PINS_PER_PMU_REG 16
#define PX30_SLEW_RATE_BANK_STRIDE      16
#define PX30_SLEW_RATE_PINS_PER_GRF_REG 8


/**
 * @brief 算出 px30 某引脚转换速率选择位的 regmap、寄存器偏移与位偏移
 *
 * @details 结构与本型号的施密特回调同形，只是基址换成 PMU 的 0x30 与 GRF 的
 *          0x90，跨 bank 步进仍为 16，PMU 支每寄存器 16 个引脚、GRF 支每
 *          寄存器 8 个引脚，每引脚 1 位。密度同样存在局部变量里统一换算：
 *          寄存器偏移加上"引脚号除以密度的商乘 4"，位偏移取"引脚号模密度"。
 *          转换速率位与施密特位在 PMU 域里只差 8 字节（0x30 与 0x38），
 *          在 GRF 域里相差 0x30（0x90 与 0xc0）。
 *
 * @param[in]  bank    引脚所属 bank，提供 bank_num 与全局实例反查
 * @param[in]  pin_num bank 内引脚序号
 * @param[out] regmap  接收转换速率位所在 regmap 的指针地址
 * @param[out] reg     接收寄存器字节偏移
 * @param[out] bit     接收该引脚转换速率位的位号
 * @return 恒为 0，本型号的引脚总能算出一个转换速率位
 */
static int px30_calc_slew_rate_reg_and_bit(struct rockchip_pin_bank *bank, int pin_num, struct regmap **regmap, int *reg, uint8_t *bit)
{
    struct rockchip_pinctrl *info = bank->drvdata;
    int                      pins_per_reg;

    if (bank->bank_num == 0) {
        *regmap      = info->regmap_pmu;
        *reg         = PX30_SLEW_RATE_PMU_OFFSET;
        pins_per_reg = PX30_SLEW_RATE_PINS_PER_PMU_REG;
    } else {
        *regmap      = info->regmap_base;
        *reg         = PX30_SLEW_RATE_GRF_OFFSET;
        pins_per_reg = PX30_SLEW_RATE_PINS_PER_GRF_REG;
        *reg += (bank->bank_num - 1) * PX30_SLEW_RATE_BANK_STRIDE;
    }

    *reg += ((pin_num / pins_per_reg) * 4);
    *bit = pin_num % pins_per_reg;

    return 0;
}


/**
 * @brief 读回某引脚转换速率选择位的当前值
 *
 * @details 与施密特读取路径同构：型号自带的转换速率回调定出 regmap 与位号，
 *          本函数只做一次 regmap_read 并取该位，不加锁也不使能时钟。
 *          该位只存在于带 slew_rate_calc_reg 回调的型号（当前只有 px30），
 *          回调指针为空时不会走到这里，上层 `rockchip_pinconf_get()` 先做了
 *          判空。
 *
 * @param[in] bank    引脚所属 bank，提供全局实例与回调入口
 * @param[in] pin_num bank 内引脚序号
 * @return 成功返回该位的值，0 与 1 分别对应两种速率档；回调返回非 0 或
 *         寄存器读失败时返回对应负错误码
 */
static int rockchip_get_slew_rate(struct rockchip_pin_bank *bank, int pin_num)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret;
    uint8_t                   bit;
    uint32_t                  data;

    ret = ctrl->slew_rate_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (ret) {
        return ret;
    }

    ret = regmap_read(regmap, reg, &data);

    if (ret) {
        return ret;
    }

    data >>= bit;
    return data & 0x1;
}


/**
 * @brief 设置某引脚的转换速率选择位
 *
 * @details 先由转换速率回调定出 regmap、寄存器与位号，非 0 即返回其错误码。
 *          写入只动这一位：数据为位偏移加 16 处的写使能位或上"速率值左移
 *          位偏移"，掩码为该使能位或上该位本身，经 regmap_update_bits 提交，
 *          因此同一寄存器内相邻引脚的速率位不受影响；入参大于 1 时同样被
 *          掩码截成一位。
 *
 * @param[in] bank    引脚所属 bank，提供全局实例与回调入口
 * @param[in] pin_num bank 内引脚序号
 * @param[in] speed   速率档，非 0 通常表示高速档，0 表示低速档
 * @return 成功返回底层 regmap_update_bits 的返回值；回调判定无速率位或
 *         寄存器读写失败返回对应负错误码
 */
static int rockchip_set_slew_rate(struct rockchip_pin_bank *bank, int pin_num, int speed)
{
    struct rockchip_pinctrl  *info = bank->drvdata;
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct regmap            *regmap;
    int                       reg, ret;
    uint8_t                   bit;
    uint32_t                  data, rmask;

    dev_dbg(info->dev, "setting slew rate of GPIO%d-%d to %d\n", bank->bank_num, pin_num, speed);

    ret = ctrl->slew_rate_calc_reg(bank, pin_num, &regmap, &reg, &bit);

    if (ret) {
        return ret;
    }

    /* enable the write to the equivalent lower bits */
    data  = BIT(bit + 16) | (speed << bit);
    rmask = BIT(bit + 16) | BIT(bit);

    return regmap_update_bits(regmap, reg, rmask, data);
}

/*
 * Pinmux_ops handling
 */


/**
 * @brief 报告本控制器已注册的复用功能个数
 *
 * @details 功能表由设备树解析阶段一次性建好，本回调只把解析出的计数交给
 *          pin multiplexer 框架，作为按序号枚举功能的上界。
 *
 * @param[in] pctldev 框架侧的 pin control 设备句柄，从中取回本驱动实例
 * @return 已注册的功能个数，即 `rockchip_pinctrl` 的 nfunctions 成员
 */
static int rockchip_pmx_get_funcs_count(pinctrl_device_t *pctldev)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    return info->nfunctions;
}


/**
 * @brief 按功能序号返回该功能的名称
 *
 * @details 功能名直接取自设备树里功能子节点的名字，返回的是驱动内部存储的
 *          指针而非副本，调用方不得修改也不得释放。
 *
 * @param[in] pctldev  框架侧的 pin control 设备句柄
 * @param[in] selector 功能序号，取值由 `rockchip_pmx_get_funcs_count()` 给出
 * @return 功能名字符串，指向 `rockchip_pmx_func` 的 name 成员
 *
 * @note 本函数不校验序号是否越过 nfunctions，直接以它作数组下标。
 *       属代码现状，本批仅登记不改。
 */
static const char *rockchip_pmx_get_func_name(pinctrl_device_t *pctldev, unsigned selector)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    return info->functions[selector].name;
}


/**
 * @brief 按功能序号取出该功能关联的引脚组名表
 *
 * @details 把功能项里的组名指针数组首地址与组数原样写入两个出参。数组元素
 *          本身是指向各分组 name 成员的指针，不是名称副本，因此这些字符串的
 *          生命周期与分组表一致。形参里"指向常量指针的指针"与"常量指针指向的
 *          计数"只约束本函数内不得改写这两个指针自身，不影响出参内容。
 *          本回调不做任何检查，也永不失败。
 *
 * @param[in]  pctldev  框架侧的 pin control 设备句柄
 * @param[in]  selector 功能序号
 * @param[out] groups   接收该功能的引脚组名指针数组首地址
 * @param[out] num_groups 接收该功能关联的组数
 * @return 恒为 0
 *
 * @note 不校验序号是否越过 nfunctions，也不判断该功能是否解析出过组（组数为 0
 *       时 groups 为空指针）。属代码现状，本批仅登记不改。
 */
static int rockchip_pmx_get_groups(pinctrl_device_t *pctldev, unsigned selector, const char *const **groups, unsigned *const num_groups)
{
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);

    *groups                       = info->functions[selector].groups;
    *num_groups                   = info->functions[selector].ngroups;

    return 0;
}


/**
 * @brief 把某个引脚组里全部引脚的复用功能号一次写入硬件
 *
 * @details 先打印功能名与组名（selector 只用于这次打印，不作合法性检查），
 *          然后遍历该组的引脚表：用全局编号经 `pin_to_bank()` 找到所属 bank，
 *          减去该 bank 的 pin_base 得到 bank 内序号，连同分组数据项里的功能号
 *          交给 `rockchip_set_mux()`。任一引脚失败立即跳出循环。
 *          跳出后进入回滚：从失败项的前一项起倒序把每个引脚的功能号写成 0，
 *          然后返回首个错误码；全部成功则返回 0。
 *
 * @param[in] pctldev  框架侧的 pin control 设备句柄
 * @param[in] selector 功能序号，仅用于调试打印
 * @param[in] group    引脚组序号，用于取该组的引脚表与功能号表
 * @return 全部写入成功返回 0；否则返回首个失败的错误码
 *
 * @note 回滚循环复用跳出时残留的 bank 变量，对更早属于其它 bank 的引脚会用错
 *       bank，且写回的是功能 0 而不是设置前的原值；若第一个引脚就失败，
 *       计数自减后为负，回滚一步都不执行。属代码现状，本批仅登记不改。
 */
static int rockchip_pmx_set(pinctrl_device_t *pctldev, unsigned selector, unsigned group)
{
    struct rockchip_pinctrl          *info = pinctrl_dev_get_drvdata(pctldev);
    const uint32_t                   *pins = info->groups[group].pins;
    const struct rockchip_pin_config *data = info->groups[group].data;
    struct rockchip_pin_bank         *bank;
    int                               cnt, ret = 0;

    dev_dbg(info->dev, "enable function %s group %s\n", info->functions[selector].name, info->groups[group].name);

    /*
     * for each pin in the pin group selected, program the corresponding
     * pin function number in the config register.
     */
    for (cnt = 0; cnt < info->groups[group].npins; cnt++) {
        bank = pin_to_bank(info, pins[cnt]);
        ret  = rockchip_set_mux(bank, pins[cnt] - bank->pin_base, data[cnt].func);

        if (ret) {
            break;
        }
    }

    if (ret) {
        /* revert the already done pin settings */
        for (cnt--; cnt >= 0; cnt--) {
            rockchip_set_mux(bank, pins[cnt] - bank->pin_base, 0);
        }

        return ret;
    }

    return 0;
}


/**
 * @brief 报告某 GPIO 引脚当前是输入还是输出
 *
 * @details 先用本文件自带的容器宏从 gpio_chip 反查出 bank（该宏展开末尾自带
 *          一个分号，故调用点的分号会成对出现，是合法空语句）。随后使能该
 *          bank 的总线时钟，失败即打印并返回错误码；成功则用 relaxed 读取出
 *          GPIO_SWPORT_DDR 方向寄存器、立刻关闭时钟，再按该引脚位判定：
 *          方向位为 1 是输出，本函数返回 0；为 0 是输入，返回 1，与框架约定
 *          的"输入为真"正好一致，故这里对测试结果取反。
 *
 * @param[in] chip   GPIO 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @return 输入返回 1，输出返回 0；时钟使能失败返回其负错误码
 */
static int rockchip_gpio_get_direction(struct gpio_chip *chip, unsigned offset)
{
    struct rockchip_pin_bank *bank = gpiochip_get_data(chip);
    uint32_t                  data;
    int                       ret;

    ret = clock_enable(bank->clk);

    if (ret < 0) {
        dev_err(bank->drvdata->dev, "failed to enable clock for bank %s\n", bank->name);
        return ret;
    }

    data = readl_relaxed(bank->reg_base + GPIO_SWPORT_DDR);
    clock_disable(bank->clk);

    return !(data & BIT(offset));
}

/**
 * @brief 把某引脚切到 GPIO 功能并按要求设成输入或输出
 *
 * @details GPIO 库的 direction_input 与 direction_output 回调经
 *          `pinctrl_gpio_direction_input()` 与 `pinctrl_gpio_direction_output()`
 *          绕回 pin control 侧，最终落到本函数，因此这里是"设方向"与"设复用"
 *          的唯一汇合点。步骤为：先用本文件自带的容器宏从 gpio_chip 反查
 *          bank；再调 `rockchip_set_mux()` 把该引脚的 mux 写成 RK_FUNC_GPIO，
 *          该调用对只支持 GPIO 的 bank 会直接返回 0 而不碰寄存器，失败则立即
 *          返回其错误码，寄存器不被改写。随后使能时钟，在裸自旋锁与关中断
 *          保护的临界区里读改写 GPIO_SWPORT_DDR：输出把该引脚位置 1、输入
 *          清 0，用 relaxed 写回；退出临界区后关闭时钟。函数恒返回 0，
 *          因为寄存器写没有错误通道。
 *
 * @param[in] chip  GPIO 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] pin   bank 内引脚序号
 * @param[in] input 真表示设为输入，假表示设为输出
 * @return 恒为 0；仅在前置的复用设置失败时返回其负错误码
 *
 * @note 时钟使能的返回值在此被丢弃，即使使能失败也会继续读改写方向寄存器。
 *       属代码现状，本批仅登记不改。
 */
static int _rockchip_pmx_gpio_set_direction(struct gpio_chip *chip, int pin, bool input)
{
    struct rockchip_pin_bank *bank;
    int                       ret;
    uint64_t                  flags;
    uint32_t                  data;

    bank = gpiochip_get_data(chip);

    ret  = rockchip_set_mux(bank, pin, RK_FUNC_GPIO);

    if (ret < 0) {
        return ret;
    }

    clock_enable(bank->clk);
    raw_spin_lock_irq_save(&bank->slock, flags);

    data = readl_relaxed(bank->reg_base + GPIO_SWPORT_DDR);

    /* set bit to 1 for output, 0 for input */
    if (!input) {
        data |= BIT(pin);
    } else {
        data &= ~BIT(pin);
    }

    writel_relaxed(data, bank->reg_base + GPIO_SWPORT_DDR);

    raw_spin_unlock_irq_restore(&bank->slock, flags);
    clock_disable(bank->clk);

    return 0;
}


/**
 * @brief 供 GPIO 库反向调用的方向设置入口，把全局 GPIO 号换算成 bank 内序号
 *
 * @details 从范围描述里取回本 bank 的 gpio_chip，用"入参偏移减去芯片基号"得到
 *          bank 内序号后转调 `_rockchip_pmx_gpio_set_direction()`，由后者完成
 *          切复用与写方向寄存器。调试打印用到的实例指针与引脚号两个局部变量
 *          只在 DEV_DEBUG 宏定义时声明，因为该宏未定义时 dev_dbg 展开为空，
 *          否则这两个变量会被判为未使用。
 *
 * @param[in] pctldev 框架侧的 pin control 设备句柄，仅调试打印时使用
 * @param[in] range   该 GPIO 芯片在 pin control 与 GPIO 库之间的编号范围
 * @param[in] offset  全局 GPIO 编号
 * @param[in] input   真表示设为输入，假表示设为输出
 * @return 转调函数的返回值：成功 0，切复用失败为对应负错误码
 */
static int rockchip_pmx_gpio_set_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset, bool input)
{
#if defined(DEV_DEBUG)
    struct rockchip_pinctrl *info = pinctrl_dev_get_drvdata(pctldev);
#endif
    struct gpio_chip *chip;
#if defined(DEV_DEBUG)
    int pin;
#endif

    chip = range->gc;
#if defined(DEV_DEBUG)
    pin = offset - chip->base;
#endif
    dev_dbg(info->dev, "gpio_direction for pin %u as %s-%d to %s\n", offset, range->name, pin, input ? "input" : "output");

    return _rockchip_pmx_gpio_set_direction(chip, offset - chip->base, input);
}

static const struct pinmux_ops rockchip_pmx_ops = {
    .get_functions_count = rockchip_pmx_get_funcs_count,
    .get_function_name   = rockchip_pmx_get_func_name,
    .get_function_groups = rockchip_pmx_get_groups,
    .set_mux             = rockchip_pmx_set,
    .gpio_set_direction  = rockchip_pmx_gpio_set_direction,
};

/*
 * Pinconf_ops handling
 */


/**
 * @brief 判定某代际的寄存器布局是否支持给定的偏置配置常量
 *
 * @details 纯查表式的判定，不碰硬件，被 `rockchip_pinconf_set()` 与
 *          `rockchip_pinconf_get()` 在进入偏置分支前调用：
 *          - rk2928 与 rk3128 每引脚只有"是否使用默认偏置"一位，故只接受
 *            默认偏置与禁用两个常量。
 *          - rk3066b 完全没有偏置寄存器，按"常量值为 0 才允许"处理，即只接受
 *            枚举首项 PIN_CONFIG_BIAS_DISABLE。
 *          - 其余代际每引脚 2 位，能表达禁用、上拉、下拉与保持，唯独不能表达
 *            "使用默认偏置"，故除该常量外都放行。
 *          - 未列出的代际落到函数末尾返回假。
 *
 * @param[in] ctrl 本型号的引脚控制描述，使用其 type 成员
 * @param[in] pull 待判定的 pin config 偏置常量
 * @return 该代际能设置该偏置时返回真，否则返回假
 */
static bool rockchip_pinconf_pull_valid(struct rockchip_pin_ctrl *ctrl, enum pin_config_param pull)
{
    switch (ctrl->type) {
        case RK2928:
        case RK3128:
            return (pull == PIN_CONFIG_BIAS_PULL_PIN_DEFAULT || pull == PIN_CONFIG_BIAS_DISABLE);

        case RK3066B:
            return pull ? false : true;

        case PX30:
        case RV1108:
        case RK1808:
        case RK3188:
        case RK3288:
        case RK3308:
        case RK3366:
        case RK3368:
        case RK3399:
            return (pull != PIN_CONFIG_BIAS_PULL_PIN_DEFAULT);
        default:
            break;
    }

    return false;
}


static void rockchip_gpio_set(struct gpio_chip *gc, unsigned offset, int value);

/**
 * @brief 读取某 GPIO 引脚当前电平的前置声明
 *
 * @details 实现在本文件后面的 GPIO 回调一节，因 `rockchip_pinconf_get()` 要
 *          先于实现调用它而在此声明。形参依次为：gpio_chip 实例、bank 内
 *          引脚序号；返回读到的电平值。
 */
static int  rockchip_gpio_get(struct gpio_chip *gc, unsigned offset);

/**
 * @brief 逐条应用一组 pin config 属性到指定引脚
 *
 * @details 先用全局引脚号经 `pin_to_bank()` 定位 bank，之后每条属性都用
 *          pinconf 的拆包宏分成"配置常量"与"16 位参数"两部分，再按常量分派，
 *          任一条失败立即返回，此前已写入硬件的属性不回滚：
 *          - 禁用偏置：不查型号支持性，直接把该常量交给 `rockchip_set_pull()`，
 *            该常量值为 0，在各代际里都对应"写 0"或"置默认偏置开关位"。
 *          - 上拉、下拉、默认偏置、总线保持：先由
 *            `rockchip_pinconf_pull_valid()` 判定该代际是否支持，不支持返回
 *            -ENOTSUPP；参数为 0 视为无效请求返回 -EINVAL；然后调
 *            `rockchip_set_pull()` 并把其错误码原样传出。
 *          - 输出：先经 `rockchip_gpio_set()` 把参数当作电平写进输出锁存寄存器
 *            （该函数无返回值），再经 `_rockchip_pmx_gpio_set_direction()` 把
 *            方向设为输出，失败返回其错误码。
 *          - 驱动强度：型号没有 per-pin 驱动回调时返回 -ENOTSUPP，否则把参数
 *            当毫安数交给 `rockchip_set_drive_perpin()`，负值即返回。
 *          - 施密特使能与转换速率：同样先判回调是否存在，再分别交给
 *            `rockchip_set_schmitt()` 与 `rockchip_set_slew_rate()`，负值即返回。
 *          - 其余常量一律 -ENOTSUPP。
 *
 * @param[in] pctldev     框架侧的 pin control 设备句柄
 * @param[in] pin         全局引脚号
 * @param[in] configs     已打包的 pin config 值数组
 * @param[in] num_configs 数组元素个数
 * @return 全部应用成功返回 0；某条不支持或写硬件失败返回对应负错误码
 */
static int rockchip_pinconf_set(pinctrl_device_t *pctldev, uint32_t pin, uint64_t *configs, unsigned num_configs)
{
    struct rockchip_pinctrl  *info = pinctrl_dev_get_drvdata(pctldev);
    struct rockchip_pin_bank *bank = pin_to_bank(info, pin);
    enum pin_config_param     param;
    uint16_t                  arg;
    int                       i;
    int                       rc;

    for (i = 0; i < num_configs; i++) {
        param = pinconf_to_config_param(configs[i]);
        arg   = pinconf_to_config_argument(configs[i]);

        switch (param) {
            case PIN_CONFIG_BIAS_DISABLE:
                rc = rockchip_set_pull(bank, pin - bank->pin_base, param);

                if (rc) {
                    return rc;
                }

                break;

            case PIN_CONFIG_BIAS_PULL_UP:
            case PIN_CONFIG_BIAS_PULL_DOWN:
            case PIN_CONFIG_BIAS_PULL_PIN_DEFAULT:
            case PIN_CONFIG_BIAS_BUS_HOLD:
                if (!rockchip_pinconf_pull_valid(info->ctrl, param)) {
                    return -ENOTSUPP;
                }

                if (!arg) {
                    return -EINVAL;
                }

                rc = rockchip_set_pull(bank, pin - bank->pin_base, param);

                if (rc) {
                    return rc;
                }

                break;

            case PIN_CONFIG_OUTPUT:
                rockchip_gpio_set(&bank->gpio_chip, pin - bank->pin_base, arg);
                rc = _rockchip_pmx_gpio_set_direction(&bank->gpio_chip, pin - bank->pin_base, false);

                if (rc) {
                    return rc;
                }

                break;

            case PIN_CONFIG_DRIVE_STRENGTH:

                /* rk3288 is the first with per-pin drive-strength */
                if (!info->ctrl->drv_calc_reg) {
                    return -ENOTSUPP;
                }

                rc = rockchip_set_drive_perpin(bank, pin - bank->pin_base, arg);

                if (rc < 0) {
                    return rc;
                }

                break;

            case PIN_CONFIG_INPUT_SCHMITT_ENABLE:
                if (!info->ctrl->schmitt_calc_reg) {
                    return -ENOTSUPP;
                }

                rc = rockchip_set_schmitt(bank, pin - bank->pin_base, arg);

                if (rc < 0) {
                    return rc;
                }

                break;

            case PIN_CONFIG_SLEW_RATE:
                if (!info->ctrl->slew_rate_calc_reg) {
                    return -ENOTSUPP;
                }

                rc = rockchip_set_slew_rate(bank, pin - bank->pin_base, arg);

                if (rc < 0) {
                    return rc;
                }

                break;

            default:
                return -ENOTSUPP;
                break;
        }
    } /* for each config */

    return 0;
}

/**
 * @brief 读回指定引脚上某一条 pin config 属性的当前值
 *
 * @details 入参 config 里已打包好要询问的配置常量，本函数先拆出常量、据全局
 *          引脚号定位 bank，然后按常量分派，把读到的值放进 16 位参数里重新
 *          打包写回出参：
 *          - 禁用偏置：调 `rockchip_get_pull()`，返回值与该常量不相等就表示
 *            当前其实带着某种偏置，返回 -EINVAL；相等时参数写 0。
 *          - 上拉、下拉、默认偏置、总线保持：先由
 *            `rockchip_pinconf_pull_valid()` 判支持性，不支持返回 -ENOTSUPP；
 *            再比较实际读回值，不符返回 -EINVAL；相符时参数写 1，表示该偏置
 *            当前生效。
 *          - 输出：先用 `rockchip_get_mux()` 确认该引脚复用为 RK_FUNC_GPIO，
 *            否则返回 -EINVAL；再用 `rockchip_gpio_get()` 读电平，负值原样
 *            返回，电平作为参数值。
 *          - 驱动强度、施密特使能、转换速率：三者都先判型号有无对应回调，
 *            没有则 -ENOTSUPP；有则分别调 `rockchip_get_drive_perpin()`、
 *            `rockchip_get_schmitt()`、`rockchip_get_slew_rate()`，负值原样
 *            返回，读到的毫安数或位值作为参数值。
 *          - 其余常量一律 -ENOTSUPP。
 *          末尾用 pinconf 的打包宏把常量与参数合成一个值写回出参，因此调用方
 *          传入的常量必须与返回的常量一致。
 *
 * @param[in]     pctldev 框架侧的 pin control 设备句柄
 * @param[in]     pin     全局引脚号
 * @param[in,out] config  传入时要询问的配置常量，返回时被替换成常量加参数的打包值
 * @return 读取成功返回 0；当前状态与所问属性不符返回 -EINVAL；该代际不支持
 *         该属性返回 -ENOTSUPP；硬件读失败返回其负错误码
 */
static int rockchip_pinconf_get(pinctrl_device_t *pctldev, uint32_t pin, uint64_t *config)
{
    struct rockchip_pinctrl  *info  = pinctrl_dev_get_drvdata(pctldev);
    struct rockchip_pin_bank *bank  = pin_to_bank(info, pin);
    enum pin_config_param     param = pinconf_to_config_param(*config);
    uint16_t                  arg;
    int                       rc;

    switch (param) {
        case PIN_CONFIG_BIAS_DISABLE:
            if (rockchip_get_pull(bank, pin - bank->pin_base) != param) {
                return -EINVAL;
            }

            arg = 0;
            break;

        case PIN_CONFIG_BIAS_PULL_UP:
        case PIN_CONFIG_BIAS_PULL_DOWN:
        case PIN_CONFIG_BIAS_PULL_PIN_DEFAULT:
        case PIN_CONFIG_BIAS_BUS_HOLD:
            if (!rockchip_pinconf_pull_valid(info->ctrl, param)) {
                return -ENOTSUPP;
            }

            if (rockchip_get_pull(bank, pin - bank->pin_base) != param) {
                return -EINVAL;
            }

            arg = 1;
            break;

        case PIN_CONFIG_OUTPUT:
            rc = rockchip_get_mux(bank, pin - bank->pin_base);

            if (rc != RK_FUNC_GPIO) {
                return -EINVAL;
            }

            rc = rockchip_gpio_get(&bank->gpio_chip, pin - bank->pin_base);

            if (rc < 0) {
                return rc;
            }

            arg = rc ? 1 : 0;
            break;

        case PIN_CONFIG_DRIVE_STRENGTH:

            /* rk3288 is the first with per-pin drive-strength */
            if (!info->ctrl->drv_calc_reg) {
                return -ENOTSUPP;
            }

            rc = rockchip_get_drive_perpin(bank, pin - bank->pin_base);

            if (rc < 0) {
                return rc;
            }

            arg = rc;
            break;

        case PIN_CONFIG_INPUT_SCHMITT_ENABLE:
            if (!info->ctrl->schmitt_calc_reg) {
                return -ENOTSUPP;
            }

            rc = rockchip_get_schmitt(bank, pin - bank->pin_base);

            if (rc < 0) {
                return rc;
            }

            arg = rc;
            break;

        case PIN_CONFIG_SLEW_RATE:
            if (!info->ctrl->slew_rate_calc_reg) {
                return -ENOTSUPP;
            }

            rc = rockchip_get_slew_rate(bank, pin - bank->pin_base);

            if (rc < 0) {
                return rc;
            }

            arg = rc;
            break;

        default:
            return -ENOTSUPP;
            break;
    }

    *config = pinconf_to_config_packed(param, arg);

    return 0;
}

static const struct pinconf_ops rockchip_pinconf_ops = {
    .pin_config_get = rockchip_pinconf_get,
    .pin_config_set = rockchip_pinconf_set,
    .is_generic     = true,
};

static const struct of_device_id rockchip_bank_match[] = {
    {.compatible = "rockchip,gpio-bank"},
    {.compatible = "rockchip,rk3188-gpio-bank0"},
    {},
};


/**
 * @brief 统计设备树里的功能节点数与其下引脚组总数，供后续一次性分配
 *
 * @details 遍历控制器节点的直接子节点：凡 compatible 命中 bank 匹配表的都是
 *          GPIO bank 子节点，与本表无关，直接跳过；其余每个子节点是一个复用
 *          功能，功能计数加 1，同时把该功能节点自己的子节点个数（即引脚组数）
 *          累加进分组计数。本函数只数数，不分配内存，也不取出任何子节点引用。
 *          两个计数写进实例的 nfunctions 与 ngroups，稍后由
 *          `rockchip_pinctrl_parse_dt()` 按它们分配数组。
 *
 * @param[out] info 引脚控制器实例，写入 nfunctions 与 ngroups 两个计数
 * @param[in]  np   控制器节点，其子节点即功能节点
 */
static void rockchip_pinctrl_child_count(struct rockchip_pinctrl *info, struct device_node *np)
{
    struct device_node *child;

    for_each_child_of_node(np, child)
    {
        if (of_match_node(rockchip_bank_match, child)) {
            continue;
        }

        info->nfunctions++;
        info->ngroups += of_get_child_count(child);
    }
}


/**
 * @brief 把一个功能子节点展开成引脚组，逐引脚同时解析附带的属性
 *
 * @details 组名直接取子节点名，因此后面的按名查找都以它作键。属性
 *          rockchip,pins 是"bank 号、引脚号、功能号、可选配置 phandle"四元组
 *          的序列：先按字节数换算出单元数，单元数为 0 或不能被 4 整除都判为
 *          绑定写错，打印后返回 -EINVAL；四元组个数即组内引脚数。随后按该数
 *          分别委托分配全局引脚号数组与每项含功能号、属性数组的配置数组，
 *          任一为空返回 -ENOMEM（已分配的那块由委托机制在设备释放时回收）。
 *          对每个四元组：第一个单元是 bank 号，交给 `bank_num_to_bank()`
 *          换实例，错误指针转成错误码返回；第二个单元是 bank 内引脚号，加上
 *          该 bank 的 pin_base 得到全局编号存进引脚数组；第三个单元存作该
 *          引脚的功能号；第四个单元当作配置节点的 phandle，查不到节点或
 *          `pinconf_generic_parse_device_tree_config()` 解析失败都立即返回。
 *          形参 index 只用于调试打印，组槽位由调用方给指针。
 *
 * @param[in]  np    描述单个引脚组的设备树子节点
 * @param[out] grp   待填充的引脚组项
 * @param[in]  info  引脚控制器实例，提供 bank 表与打印用的设备对象
 * @param[in]  index 该组在本次解析中的序号，仅用于调试打印
 * @return 成功返回 0；属性缺失或长度非法、配置解析失败返回负错误码；
 *         内存不足返回 -ENOMEM
 *
 * @note 四元组第四项取地址后的判空恒不成立，起不到校验作用；而本树的通用属性
 *       解析器对空节点返回 -EINVAL，故绑定里用 0 表示"该引脚不带附加配置"的
 *       常规写法会让整次设备树解析失败。属代码现状，本批仅登记不改。
 */
static int rockchip_pinctrl_parse_groups(struct device_node *np, struct rockchip_pin_group *grp, struct rockchip_pinctrl *info, uint32_t index)
{
    struct rockchip_pin_bank *bank;
    int                       size;
    const __be32             *list;
    int                       num;
    int                       i, j;
    int                       ret;

    dev_dbg(info->dev, "group(%d): %s\n", index, np->name);

    /* Initialise group */
    grp->name = np->name;

    /*
     * the binding format is rockchip,pins = <bank pin mux CONFIG>,
     * do sanity check and calculate pins number
     */
    list      = of_get_property(np, "rockchip,pins", &size);
    /* we do not check return since it's safe node passed down */
    size /= sizeof(*list);

    if (!size || size % 4) {
        dev_err(info->dev, "wrong pins number or pins and configs should be by 4\n");
        return -EINVAL;
    }

    grp->npins = size / 4;

    grp->pins  = devm_kzalloc(info->dev, grp->npins * sizeof(uint32_t), GFP_KERNEL);
    grp->data  = devm_kzalloc(info->dev, grp->npins * sizeof(struct rockchip_pin_config), GFP_KERNEL);

    if (!grp->pins || !grp->data) {
        return -ENOMEM;
    }

    for (i = 0, j = 0; i < size; i += 4, j++) {
        const __be32       *phandle;
        struct device_node *np_config;

        num  = be32_to_cpu(*list++);
        bank = bank_num_to_bank(info, num);

        if (IS_ERR(bank)) {
            return PTR_ERR(bank);
        }

        grp->pins[j]      = bank->pin_base + be32_to_cpu(*list++);
        grp->data[j].func = be32_to_cpu(*list++);

        phandle           = list++;

        if (!phandle) {
            return -EINVAL;
        }

        np_config = of_find_node_by_phandle(be32_to_cpup(phandle));
        ret       = pinconf_generic_parse_device_tree_config(np_config, NULL, &grp->data[j].configs, &grp->data[j].nconfigs);

        if (ret) {
            return ret;
        }
    }

    return 0;
}


/**
 * @brief 解析一个功能节点，登记其名字并逐个解析它名下的引脚组
 *
 * @details 功能名取节点名，组数取该节点的直接子节点个数：为 0 时认为本功能
 *          没有引脚组，直接返回 0，不占用分组槽。否则按组数委托分配一个组名
 *          指针数组（元素是 char 指针宽度），失败返回 -ENOMEM。随后遍历子节点，
 *          把子节点名存进组名数组，再从实例的分组表里按静态局部的下一个槽位
 *          取出分组项，交 `rockchip_pinctrl_parse_groups()` 填充；任一子节点
 *          解析失败就先释放该子节点引用再返回错误码。传给分组解析函数的序号
 *          是本功能内的循环计数，只用于调试打印。
 *
 * @param[in]  np    功能节点，其子节点即该功能名下的引脚组
 * @param[out] info  引脚控制器实例，使用其 functions 与 groups 两张数组
 * @param[in]  index 功能在 functions 数组中的下标
 * @return 成功返回 0；组数为 0 也返回 0；内存不足返回 -ENOMEM；
 *         某个引脚组解析失败返回其负错误码
 *
 * @note 分组槽位由函数内的静态局部变量推进，跨调用累计，因而设备树只能被
 *       解析一次；同一实例上重复调用会越过 groups 数组的分配长度。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_pinctrl_parse_functions(struct device_node *np, struct rockchip_pinctrl *info, uint32_t index)
{
    struct device_node        *child;
    struct rockchip_pmx_func  *func;
    struct rockchip_pin_group *grp;
    int                        ret;
    static uint32_t            grp_index;
    uint32_t                   i = 0;

    dev_dbg(info->dev, "parse function(%d): %s\n", index, np->name);

    func          = &info->functions[index];

    /* Initialise function */
    func->name    = np->name;
    func->ngroups = of_get_child_count(np);

    if (func->ngroups <= 0) {
        return 0;
    }

    func->groups = devm_kzalloc(info->dev, func->ngroups * sizeof(char *), GFP_KERNEL);

    if (!func->groups) {
        return -ENOMEM;
    }

    for_each_child_of_node(np, child)
    {
        func->groups[i] = child->name;
        grp             = &info->groups[grp_index++];
        ret             = rockchip_pinctrl_parse_groups(child, grp, info, i++);

        if (ret) {
            of_node_put(child);
            return ret;
        }
    }

    return 0;
}


/**
 * @brief 从设备树建立功能表与引脚组表两张数组
 *
 * @details 控制器节点取自平台设备的 of_node（将设备再取 dev 的上游写法留在
 *          零恒假预处理分支里）。流程是先调 `rockchip_pinctrl_child_count()`
 *          得到功能数与分组总数并打印，再按两者分别委托分配功能数组与分组
 *          数组——任一分配失败都返回 -EINVAL，而不是 -ENOMEM。随后第二次遍历
 *          子节点，跳过 compatible 命中 bank 匹配表的 GPIO bank 节点，其余
 *          逐个交给 `rockchip_pinctrl_parse_functions()` 填充，失败时打印、
 *          释放该子节点引用并返回错误码。两次遍历之间不持引用，靠设备树静态
 *          不变来保证槽位数正好够用。
 *
 * @param[in]  pdev 平台设备，提供设备树节点与委托分配的宿主设备
 * @param[out] info 引脚控制器实例，写入 functions、nfunctions、groups、ngroups
 * @return 成功返回 0；数组分配失败返回 -EINVAL；某个功能解析失败返回其错误码
 */
static int rockchip_pinctrl_parse_dt(struct platform_device *pdev, struct rockchip_pinctrl *info)
{
#if 0
    struct device *dev = &pdev->dev;
    struct device_node *np = dev->of_node;
#else
    struct device_node *np = pdev->of_node;
#endif
    struct device_node *child;
    int                 ret;
    int                 i;

    rockchip_pinctrl_child_count(info, np);

    dev_dbg(pdev, "nfunctions = %d\n", info->nfunctions);
    dev_dbg(pdev, "ngroups = %d\n", info->ngroups);

    info->functions = devm_kzalloc(pdev, info->nfunctions * sizeof(struct rockchip_pmx_func), GFP_KERNEL);

    if (!info->functions) {
        return -EINVAL;
    }

    info->groups = devm_kzalloc(pdev, info->ngroups * sizeof(struct rockchip_pin_group), GFP_KERNEL);

    if (!info->groups) {
        return -EINVAL;
    }

    i = 0;

    for_each_child_of_node(np, child)
    {
        if (of_match_node(rockchip_bank_match, child)) {
            continue;
        }

        ret = rockchip_pinctrl_parse_functions(child, info, i++);

        if (ret) {
            dev_err(pdev, "failed to parse function\n");
            of_node_put(child);
            return ret;
        }
    }

    return 0;
}


/**
 * @brief 组装引脚描述符表、解析设备树并把控制器注册进 pin control 框架
 *
 * @details 分五步：
 *          1. 填控制描述符：名字、模块属主，以及分组与映射、复用、属性三组
 *             回调表的地址。
 *          2. 按型号描述里的引脚总数委托分配引脚描述符数组，为空返回 -ENOMEM；
 *             再按 bank 表逐 bank 逐引脚顺序编号，并为每个引脚委托分配一段
 *             "bank 名加横杠加 bank 内序号"的名字（长度按名字长度留 16 字节
 *             余量，上游的格式化分配写法留在零恒假分支里）。
 *          3. 调 `rockchip_pinctrl_parse_dt()` 建立功能表与分组表，失败返回。
 *          4. 用委托注册接口把描述符交给框架，句柄为错误指针时打印并回传
 *             其中的错误码。
 *          5. 最后逐 bank 填好它在 pin control 与 GPIO 库之间的编号范围
 *             （名字、序号、全局引脚基号、GPIO 基号、引脚数与芯片实例指针）
 *             并登记进框架。第 4 步的 GPIO 基号取自各 bank 的 gpio_chip，
 *             因此 probe 里必须先注册 GPIO 库再调本函数，否则范围表的基号为 0。
 *
 * @param[in]     pdev 平台设备，用于委托分配与注册宿主
 * @param[in,out] info 引脚控制器实例，写入 pctl 描述符、两张表与框架句柄
 * @return 成功返回 0；内存不足返回 -ENOMEM；设备树解析或框架注册失败
 *         返回对应负错误码
 */
static int rockchip_pinctrl_register(struct platform_device *pdev, struct rockchip_pinctrl *info)
{
    struct pinctrl_desc      *ctrldesc = &info->pctl;
    struct pinctrl_pin_desc  *pindesc, *pdesc;
    struct rockchip_pin_bank *pin_bank;
    int                       pin, bank, ret;
    int                       k;

    ctrldesc->name    = "rockchip-pinctrl";
    ctrldesc->owner   = THIS_MODULE;
    ctrldesc->pctlops = &rockchip_pctrl_ops;
    ctrldesc->pmxops  = &rockchip_pmx_ops;
    ctrldesc->confops = &rockchip_pinconf_ops;

    pindesc           = devm_kzalloc(pdev, sizeof(*pindesc) * info->ctrl->nr_pins, GFP_KERNEL);

    if (!pindesc) {
        return -ENOMEM;
    }

    ctrldesc->pins  = pindesc;
    ctrldesc->npins = info->ctrl->nr_pins;

    pdesc           = pindesc;

    for (bank = 0, k = 0; bank < info->ctrl->nr_banks; bank++) {
        pin_bank = &info->ctrl->pin_banks[bank];

        for (pin = 0; pin < pin_bank->nr_pins; pin++, k++) {
            size_t len;

            pdesc->number = k;
#if 0
            pdesc->name = kasprintf(GFP_KERNEL, "%s-%d",
                                    pin_bank->name, pin);
#else
            len         = strlen(pin_bank->name) + 16;
            pdesc->name = devm_kzalloc(pdev, len, GFP_KERNEL);
            vmm_snprintf((char *)pdesc->name, len, "%s-%d", pin_bank->name, pin);
#endif
            pdesc++;
        }
    }

    ret = rockchip_pinctrl_parse_dt(pdev, info);

    if (ret) {
        return ret;
    }

#if 0
    info->pctl_dev = devm_pinctrl_register(&pdev->dev, ctrldesc, info);
#else
    info->pctl_dev = devm_pinctrl_register(pdev, ctrldesc, info);
#endif

    if (IS_ERR(info->pctl_dev)) {
#if 0
        dev_err(&pdev->dev, "could not register pinctrl driver\n");
#else
        dev_err(pdev, "could not register pinctrl driver\n");
#endif
        return PTR_ERR(info->pctl_dev);
    }

    for (bank = 0; bank < info->ctrl->nr_banks; ++bank) {
        pin_bank                  = &info->ctrl->pin_banks[bank];
        pin_bank->grange.name     = pin_bank->name;
        pin_bank->grange.id       = bank;
        pin_bank->grange.pin_base = pin_bank->pin_base;
        pin_bank->grange.base     = pin_bank->gpio_chip.base;
        pin_bank->grange.npins    = pin_bank->gpio_chip.ngpio;
        pin_bank->grange.gc       = &pin_bank->gpio_chip;
        pinctrl_add_gpio_range(info->pctl_dev, &pin_bank->grange);
    }

    return 0;
}

/*
 * GPIO handling
 */

/**
 * @brief 设置指定 GPIO 引脚的输出电平
 *
 * @details bank 由 gpio_chip 反查得到（本文件的容器宏展开后自带分号，调用点的
 *          分号会成对出现）。先使能该 bank 的总线时钟，在 bank->slock 自旋锁
 *          保护下整字读出 GPIO_SWPORT_DR，只改 offset 对应的那一位再写回，最后
 *          关闭时钟；整字回写由锁串行化，避免与其他引脚的并发写互相覆盖。
 *
 * @param[in] gc     gpio 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @param[in] value  非 0 输出高电平，0 输出低电平
 *
 * @note clock_enable 的返回值未检查，使能失败时仍会直接访问寄存器。
 *       属代码现状，本批仅登记不改。
 */
static void rockchip_gpio_set(struct gpio_chip *gc, unsigned offset, int value)
{
    struct rockchip_pin_bank *bank = gpiochip_get_data(gc);
    void __iomem             *reg  = bank->reg_base + GPIO_SWPORT_DR;
    uint64_t                  flags;
    uint32_t                  data;

    clock_enable(bank->clk);
    raw_spin_lock_irq_save(&bank->slock, flags);

    data = readl(reg);
    data &= ~BIT(offset);

    if (value) {
        data |= BIT(offset);
    }

    writel(data, reg);

    raw_spin_unlock_irq_restore(&bank->slock, flags);
    clock_disable(bank->clk);
}

/**
 * @brief 读取 GPIO 引脚当前的电平或输出设定
 *
 * @details 使能 bank 时钟后读 GPIO_EXT_PORT：引脚为输入方向时得到引脚上的实际
 *          电平，为输出方向时得到 GPIO_SWPORT_DR 里设定的输出值。读回数据右移
 *          offset 位后取最低位返回，随后关闭时钟。
 *
 * @param[in] gc     gpio 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @return 0 或 1
 *
 * @note 这里的 clock_enable 同样不检查返回值。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_gpio_get(struct gpio_chip *gc, unsigned offset)
{
    struct rockchip_pin_bank *bank = gpiochip_get_data(gc);
    uint32_t                  data;

    clock_enable(bank->clk);
    data = readl(bank->reg_base + GPIO_EXT_PORT);
    clock_disable(bank->clk);
    data >>= offset;
    data &= 1;
    return data;
}

/**
 * @brief 把 GPIO 引脚配置为输入
 *
 * @details 引脚在该 bank 内的序号先换算成全局引脚号，再交给 pinctrl 子系统；
 *          把 mux 切到 GPIO 功能并设置方向的实际动作都由 pinctrl 完成，gpiolib
 *          侧不直接改寄存器。
 *
 * @param[in] gc     gpio 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @return pinctrl_gpio_direction_input 的返回值，0 表示成功
 */
static int rockchip_gpio_direction_input(struct gpio_chip *gc, unsigned offset)
{
    return pinctrl_gpio_direction_input(gc->base + offset);
}

/**
 * @brief 把 GPIO 引脚配置为输出并预置电平
 *
 * @details 先把 GPIO_SWPORT_DR 里该位设成目标电平，再请求 pinctrl 把引脚切到
 *          输出方向；先摆电平后切方向可以避免切换瞬间输出旧值造成的毛刺。
 *
 * @param[in] gc     gpio 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @param[in] value  非 0 输出高电平，0 输出低电平
 * @return pinctrl_gpio_direction_output 的返回值，0 表示成功
 */
static int rockchip_gpio_direction_output(struct gpio_chip *gc, unsigned offset, int value)
{
    rockchip_gpio_set(gc, offset, value);
    return pinctrl_gpio_direction_output(gc->base + offset);
}

/**
 * @brief 把 bank 内的 GPIO 引脚映射为虚拟中断号
 *
 * @details bank->domain 为空时直接返回 -ENXIO；否则以 offset 作为硬件中断号
 *          在 bank 的线性中断域上建立映射，映射结果为 0 也按 -ENXIO 处理。
 *
 * @param[in] gc     gpio 库侧的芯片实例，是本驱动 bank 的容器
 * @param[in] offset bank 内引脚序号
 * @return 虚拟中断号；没有中断域或映射失败时返回 -ENXIO
 *
 * @note 本移植把 GPIO 中断注册整段屏蔽在 `\#if 0` 内，bank->domain 永远不会
 *       被赋值，因此当前实现总是返回 -ENXIO，GPIO 中断实际不可用。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_gpio_to_irq(struct gpio_chip *gc, unsigned offset)
{
    struct rockchip_pin_bank *bank = gpiochip_get_data(gc);
    uint32_t                  virq;

    if (!bank->domain) {
        return -ENXIO;
    }

    virq = irq_create_mapping(bank->domain, offset);

    return (virq) ?: -ENXIO;
}

static const struct gpio_chip rockchip_gpiolib_chip = {
    .request          = gpiochip_generic_request,
    .free             = gpiochip_generic_free,
    .set              = rockchip_gpio_set,
    .get              = rockchip_gpio_get,
    .get_direction    = rockchip_gpio_get_direction,
    .direction_input  = rockchip_gpio_direction_input,
    .direction_output = rockchip_gpio_direction_output,
    .to_irq           = rockchip_gpio_to_irq,
    .owner            = THIS_MODULE,
};

#if 0
/*
 * Interrupt handling
 */

/**
 * @brief bank 共享中断的解复用入口
 *
 * @details 读出 GPIO_INT_STATUS，逐位取出现有待处理标志的引脚并清掉该位，再用
 *          irq_linear_revmap 换回虚拟中断号后 generic_handle_irq。未映射的引脚
 *          打印错误后跳过；对双边沿触发（bank->toggle_edge_mode 置位）的引脚，
 *          还要在锁内翻转 GPIO_INT_POLARITY 并轮询 GPIO_EXT_PORT 直到电平稳定，
 *          以补齐硬件不会自动翻转的第二个边沿。
 *
 * @param[in] desc 链式中断描述符，其 handler_data 是本驱动的 bank
 *
 * @note 位于 `\#if 0` 块内，当前不参与编译。
 */
static void rockchip_irq_demux(struct irq_desc *desc)
{
    struct irq_chip *chip = irq_desc_get_chip(desc);
    struct rockchip_pin_bank *bank = irq_desc_get_handler_data(desc);
    uint32_t pend;

    dev_dbg(bank->drvdata->dev, "got irq for bank %s\n", bank->name);

    chained_irq_enter(chip, desc);

    pend = readl_relaxed(bank->reg_base + GPIO_INT_STATUS);

    while (pend) {
        uint32_t irq, virq;

        irq = __ffs(pend);
        pend &= ~BIT(irq);
        virq = irq_linear_revmap(bank->domain, irq);

        if (!virq) {
            dev_err(bank->drvdata->dev, "unmapped irq %d\n", irq);
            continue;
        }

        dev_dbg(bank->drvdata->dev, "handling irq %d\n", irq);

        /*
         * Triggering IRQ on both rising and falling edge
         * needs manual intervention.
         */
        if (bank->toggle_edge_mode & BIT(irq)) {
            uint32_t data, data_old, polarity;
            uint64_t flags;

            data = readl_relaxed(bank->reg_base + GPIO_EXT_PORT);

            do {
                raw_spin_lock_irq_save(&bank->slock, flags);

                polarity = readl_relaxed(bank->reg_base +
                                         GPIO_INT_POLARITY);

                if (data & BIT(irq))
                    polarity &= ~BIT(irq);
                else
                    polarity |= BIT(irq);

                writel(polarity,
                       bank->reg_base + GPIO_INT_POLARITY);

                raw_spin_unlock_irq_restore(&bank->slock, flags);

                data_old = data;
                data = readl_relaxed(bank->reg_base +
                                     GPIO_EXT_PORT);
            } while ((data & BIT(irq)) != (data_old & BIT(irq)));
        }

        generic_handle_irq(virq);
    }

    chained_irq_exit(chip, desc);
}

/**
 * @brief 设置 GPIO 中断的触发类型
 *
 * @details 先把引脚 mux 强制切到 GPIO 功能并清掉 DDR 位设为输入；再按类型选择
 *          边沿或电平处理函数（双边沿用 handle_edge_irq）。随后在 bank 自旋锁与
 *          irq_gc 锁内改写 GPIO_INTTYPE_LEVEL 与 GPIO_INT_POLARITY：双边沿会记入
 *          bank->toggle_edge_mode，并按引脚当前电平决定下一次触发沿。按手册要求，
 *          先清 GPIO_INTEN，写完电平与极性后再把 INTEN 置回。类型非法时释放锁与
 *          时钟并返回 -EINVAL。
 *
 * @param[in] d    中断数据，hw_irq_num 即 bank 内引脚序号
 * @param[in] type IRQ_TYPE_* 触发类型
 * @return 成功返回 0，类型非法返回 -EINVAL，切 mux 失败返回其负错误码
 *
 * @note 时钟使能返回值未检查；位于 `\#if 0` 块内，当前不参与编译。
 */
static int rockchip_irq_set_type(struct irq_data *d, uint32_t type)
{
    struct irq_chip_generic *gc = irq_data_get_irq_chip_data(d);
    struct rockchip_pin_bank *bank = gc->private;
    uint32_t mask = BIT(d->hw_irq_num);
    uint32_t polarity;
    uint32_t level;
    uint32_t data;
    uint32_t inten;
    uint64_t flags;
    int ret;

    /* make sure the pin is configured as gpio input */
    ret = rockchip_set_mux(bank, d->hw_irq_num, RK_FUNC_GPIO);

    if (ret < 0)
        return ret;

    clock_enable(bank->clk);
    raw_spin_lock_irq_save(&bank->slock, flags);

    data = readl_relaxed(bank->reg_base + GPIO_SWPORT_DDR);
    data &= ~mask;
    writel_relaxed(data, bank->reg_base + GPIO_SWPORT_DDR);

    raw_spin_unlock_irq_restore(&bank->slock, flags);

    if (type & IRQ_TYPE_EDGE_BOTH)
        irq_set_handler_locked(d, handle_edge_irq);
    else
        irq_set_handler_locked(d, handle_level_irq);

    raw_spin_lock_irq_save(&bank->slock, flags);
    irq_gc_lock(gc);

    level = readl_relaxed(gc->reg_base + GPIO_INTTYPE_LEVEL);
    polarity = readl_relaxed(gc->reg_base + GPIO_INT_POLARITY);

    switch (type) {
    case IRQ_TYPE_EDGE_BOTH:
        bank->toggle_edge_mode |= mask;
        level |= mask;

        /*
         * Determine gpio state. If 1 next interrupt should be falling
         * otherwise rising.
         */
        data = readl(bank->reg_base + GPIO_EXT_PORT);

        if (data & mask)
            polarity &= ~mask;
        else
            polarity |= mask;

        break;

    case IRQ_TYPE_EDGE_RISING:
        bank->toggle_edge_mode &= ~mask;
        level |= mask;
        polarity |= mask;
        break;

    case IRQ_TYPE_EDGE_FALLING:
        bank->toggle_edge_mode &= ~mask;
        level |= mask;
        polarity &= ~mask;
        break;

    case IRQ_TYPE_LEVEL_HIGH:
        bank->toggle_edge_mode &= ~mask;
        level &= ~mask;
        polarity |= mask;
        break;

    case IRQ_TYPE_LEVEL_LOW:
        bank->toggle_edge_mode &= ~mask;
        level &= ~mask;
        polarity &= ~mask;
        break;

    default:
        irq_gc_unlock(gc);
        raw_spin_unlock_irq_restore(&bank->slock, flags);
        clock_disable(bank->clk);
        return -EINVAL;
    }

    /*
     * According to the steps of gpio interrupt, write GPIO_INTEN[x] as
     * 1 to enable GPIO's interrupt should be done after the level and
     * polarity configured.
     */

    inten = readl_relaxed(gc->reg_base + GPIO_INTEN);
    inten &= ~mask;
    writel_relaxed(inten, gc->reg_base + GPIO_INTEN);
    writel_relaxed(level, gc->reg_base + GPIO_INTTYPE_LEVEL);
    writel_relaxed(polarity, gc->reg_base + GPIO_INT_POLARITY);
    inten |= mask;
    writel_relaxed(inten, gc->reg_base + GPIO_INTEN);

    irq_gc_unlock(gc);
    raw_spin_unlock_irq_restore(&bank->slock, flags);
    clock_disable(bank->clk);

    return 0;
}

/**
 * @brief 休眠时保存并收紧 GPIO 中断屏蔽寄存器
 *
 * @details 把 GPIO_INTMASK 的当前值存进 bank->saved_masks，再把除
 *          gc->wake_active 标记为唤醒源的位以外的所有引脚全部屏蔽。
 *
 * @param[in] d 中断数据，其 chip_data 是本驱动的 irq_gc
 *
 * @note 位于 `\#if 0` 块内，当前不参与编译。
 */
static void rockchip_irq_suspend(struct irq_data *d)
{
    struct irq_chip_generic *gc = irq_data_get_irq_chip_data(d);
    struct rockchip_pin_bank *bank = gc->private;

    clock_enable(bank->clk);
    bank->saved_masks = irq_reg_readl(gc, GPIO_INTMASK);
    irq_reg_writel(gc, ~gc->wake_active, GPIO_INTMASK);
    clock_disable(bank->clk);
}

/**
 * @brief 唤醒时恢复 GPIO 中断屏蔽寄存器
 *
 * @details 把 rockchip_irq_suspend 保存的 bank->saved_masks 写回 GPIO_INTMASK。
 *
 * @param[in] d 中断数据，其 chip_data 是本驱动的 irq_gc
 *
 * @note 位于 `\#if 0` 块内，当前不参与编译。
 */
static void rockchip_irq_resume(struct irq_data *d)
{
    struct irq_chip_generic *gc = irq_data_get_irq_chip_data(d);
    struct rockchip_pin_bank *bank = gc->private;

    clock_enable(bank->clk);
    irq_reg_writel(gc, bank->saved_masks, GPIO_INTMASK);
    clock_disable(bank->clk);
}

/**
 * @brief 使能单条 GPIO 中断
 *
 * @details 先使能 bank 时钟，再调用 irq_gc_mask_clr_bit 清掉屏蔽位。
 *
 * @param[in] d 中断数据，其 chip_data 是本驱动的 irq_gc
 *
 * @note 位于 `\#if 0` 块内，当前不参与编译。
 */
static void rockchip_irq_enable(struct irq_data *d)
{
    struct irq_chip_generic *gc = irq_data_get_irq_chip_data(d);
    struct rockchip_pin_bank *bank = gc->private;

    clock_enable(bank->clk);
    irq_gc_mask_clr_bit(d);
}

/**
 * @brief 关闭单条 GPIO 中断
 *
 * @details 先调用 irq_gc_mask_set_bit 置上屏蔽位，再关闭 bank 时钟。
 *
 * @param[in] d 中断数据，其 chip_data 是本驱动的 irq_gc
 *
 * @note 位于 `\#if 0` 块内，当前不参与编译。
 */
static void rockchip_irq_disable(struct irq_data *d)
{
    struct irq_chip_generic *gc = irq_data_get_irq_chip_data(d);
    struct rockchip_pin_bank *bank = gc->private;

    irq_gc_mask_set_bit(d);
    clock_disable(bank->clk);
}
#endif
/**
 * @brief 为每个有效 bank 注册 GPIO 中断域与链式处理
 *
 * @details 原逻辑是逐个 bank 跳过无效项、使能时钟、建立 32 路线性中断域并分配
 *          generic chip，把 INTMASK/INTEN 全置 1 表示"全屏蔽但保持使能"，绑定本
 *          驱动的 mask/unmask/ack/set_type/suspend/resume 回调与
 *          rockchip_irq_demux 链式处理，并预先创建 32 个映射；任一步失败则回滚
 *          该 bank 的中断域与时钟后继续下一个。
 *
 * @param[in] pdev 平台设备
 * @param[in] info 全局驱动实例，其 ctrl 提供 bank 表
 * @return 恒为 0
 *
 * @note 函数体整段位于 `\#if 0` 内，当前只剩 `return 0`：既未建立中断域，也未
 *       注册链式处理，于是 bank->domain 始终为空、rockchip_gpio_to_irq() 始终
 *       失败，GPIO 中断完全不可用。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_interrupts_register(struct platform_device *pdev, struct rockchip_pinctrl *info)
{
#if 0
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct rockchip_pin_bank *bank = ctrl->pin_banks;
    uint32_t clr = IRQ_NOREQUEST | IRQ_NOPROBE | IRQ_NOAUTOEN;
    struct irq_chip_generic *gc;
    int ret;
    int i, j;

    for (i = 0; i < ctrl->nr_banks; ++i, ++bank) {
        if (!bank->valid) {
            dev_warn(pdev, "bank %s is not valid\n",
                     bank->name);
            continue;
        }

        ret = clock_enable(bank->clk);

        if (ret) {
            dev_err(pdev, "failed to enable clock for bank %s\n",
                    bank->name);
            continue;
        }

        bank->domain = irq_domain_add_linear(bank->of_node, 32,
                                             &irq_generic_chip_ops, NULL);

        if (!bank->domain) {
            dev_warn(pdev, "could not initialize irq domain for bank %s\n",
                     bank->name);
            clock_disable(bank->clk);
            continue;
        }

        ret = irq_alloc_domain_generic_chips(bank->domain, 32, 1,
                                             bank->name, handle_level_irq,
                                             clr, 0, IRQ_GC_INIT_MASK_CACHE);

        if (ret) {
            dev_err(pdev, "could not alloc generic chips for bank %s\n",
                    bank->name);
            irq_domain_remove(bank->domain);
            clock_disable(bank->clk);
            continue;
        }

        /*
         * Linux assumes that all interrupts start out disabled/masked.
         * Our driver only uses the concept of masked and always keeps
         * things enabled, so for us that's all masked and all enabled.
         */
        writel_relaxed(0xffffffff, bank->reg_base + GPIO_INTMASK);
        writel_relaxed(0xffffffff, bank->reg_base + GPIO_INTEN);

        gc = irq_get_domain_generic_chip(bank->domain, 0);
        gc->reg_base = bank->reg_base;
        gc->private = bank;
        gc->chip_types[0].regs.mask = GPIO_INTMASK;
        gc->chip_types[0].regs.ack = GPIO_PORTS_EOI;
        gc->chip_types[0].chip.irq_ack = irq_gc_ack_set_bit;
        gc->chip_types[0].chip.irq_mask = irq_gc_mask_set_bit;
        gc->chip_types[0].chip.irq_unmask = irq_gc_mask_clr_bit;
        gc->chip_types[0].chip.irq_enable = rockchip_irq_enable;
        gc->chip_types[0].chip.irq_disable = rockchip_irq_disable;
        gc->chip_types[0].chip.irq_set_wake = irq_gc_set_wake;
        gc->chip_types[0].chip.irq_suspend = rockchip_irq_suspend;
        gc->chip_types[0].chip.irq_resume = rockchip_irq_resume;
        gc->chip_types[0].chip.irq_set_type = rockchip_irq_set_type;
        gc->wake_enabled = IRQ_MSK(bank->nr_pins);

        irq_set_chained_handler_and_data(bank->irq,
                                         rockchip_irq_demux, bank);

        /* map the gpio irqs here, when the clock is still running */
        for (j = 0 ; j < 32 ; j++)
            irq_create_mapping(bank->domain, j);

        clock_disable(bank->clk);
    }

#endif
    return 0;
}

/**
 * @brief 为所有有效 bank 注册 gpio_chip
 *
 * @details 跳过无效 bank；以 rockchip_gpiolib_chip 为模板整体拷到 bank，填好
 *          base（全局引脚基号）、ngpio、parent、of_node 与 label 后调用
 *          gpiochip_add。任一 bank 注册失败就逆序移除此前已注册成功的 chip 并
 *          返回该错误码；全部成功后调用 rockchip_interrupts_register（当前为
 *          空实现）。
 *
 * @param[in] pdev 平台设备
 * @param[in] info 全局驱动实例，其 ctrl 提供 bank 表
 * @return 成功返回 0；失败返回 gpiochip_add 的错误码
 */
static int rockchip_gpiolib_register(struct platform_device *pdev, struct rockchip_pinctrl *info)
{
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct rockchip_pin_bank *bank = ctrl->pin_banks;
    struct gpio_chip         *gc;
    int                       ret;
    int                       i;

    for (i = 0; i < ctrl->nr_banks; ++i, ++bank) {
        if (!bank->valid) {
#if 0
            dev_warn(&pdev->dev, "bank %s is not valid\n",
                     bank->name);
#else
            dev_warn(pdev, "bank %s is not valid\n", bank->name);
#endif
            continue;
        }

        bank->gpio_chip = rockchip_gpiolib_chip;

        gc              = &bank->gpio_chip;
        gc->base        = bank->pin_base;
        gc->ngpio       = bank->nr_pins;
#if 0
        gc->parent = &pdev->dev;
#else
        gc->parent = pdev;
#endif
        gc->of_node = bank->of_node;
        gc->label   = bank->name;

#if 0
        ret = gpiochip_add_data(gc, bank);
#else
        ret = gpiochip_add(gc);
#endif

        if (ret) {
#if 0
            dev_err(&pdev->dev, "failed to register gpio_chip %s, error code: %d\n",
                    gc->label, ret);
#else
            dev_err(pdev, "failed to register gpio_chip %s, error code: %d\n", gc->label, ret);
#endif
            goto fail;
        }
    }

    rockchip_interrupts_register(pdev, info);

    return 0;

fail:

    for (--i, --bank; i >= 0; --i, --bank) {
        if (!bank->valid) {
            continue;
        }

        gpiochip_remove(&bank->gpio_chip);
    }

    return ret;
}

/**
 * @brief 注销所有有效 bank 的 gpio_chip
 *
 * @details 逐个 bank 跳过无效项，对有效项调用 gpiochip_remove。
 *
 * @param[in] pdev 平台设备，本实现未使用
 * @param[in] info 全局驱动实例，其 ctrl 提供 bank 表
 * @return 恒为 0
 *
 * @note gpiochip_remove 的返回值被忽略，注销失败不会被报告。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_gpiolib_unregister(struct platform_device *pdev, struct rockchip_pinctrl *info)
{
    struct rockchip_pin_ctrl *ctrl = info->ctrl;
    struct rockchip_pin_bank *bank = ctrl->pin_banks;
    int                       i;

    for (i = 0; i < ctrl->nr_banks; ++i, ++bank) {
        if (!bank->valid) {
            continue;
        }

        gpiochip_remove(&bank->gpio_chip);
    }

    return 0;
}

/**
 * @brief 取得单个 bank 的寄存器映射、中断号与时钟
 *
 * @details 用 vmm_device_tree_request_regmap 把节点第 0 个寄存器区映射到
 *          bank->reg_base；随后解析中断与 clocks 属性：irq_of_parse_and_map 得到
 *          bank->irq，of_clock_get 得到 bank->clk，取不到时钟直接返回其错误码，
 *          最后 clock_prepare 并返回其结果。
 *
 * @param[out] bank 待填充的 bank
 * @param[in]  info 全局驱动实例，仅用于日志
 * @return 成功返回 clock_prepare 的结果（0）；寄存器映射或取时钟失败返回对应
 *         负错误码
 *
 * @note bank->irq 未做校验，设备树里解析不到时为 0；Linux 原版为 RK3188 bank0
 *       单独映射 PMU 中那段 pull 寄存器的分支被整段屏蔽在 `\#if 0` 内，因此
 *       bank->regmap_pull 在本移植中不会为旧绑定初始化。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_get_bank_data(struct rockchip_pin_bank *bank, struct rockchip_pinctrl *info)
{
#if 0
    struct resource res;
    void __iomem *base;
#endif
    int err;

#if 0

    if (of_address_to_resource(bank->of_node, 0, &res)) {
        dev_err(info->dev, "cannot find IO resource for bank\n");
        return -ENOENT;
    }

    bank->reg_base = devm_ioremap_resource(info->dev, &res);

    if (IS_ERR(bank->reg_base))
        return PTR_ERR(bank->reg_base);

#else
    err = vmm_device_tree_request_regmap(bank->of_node, (virtual_addr_t *)&bank->reg_base, 0, "Rockchip Pinctrl");

    if (err) {
        return err;
    }

#endif

    /*
     * special case, where parts of the pull setting-registers are
     * part of the PMU register space
     */
#if 0

    if (of_device_is_compatible(bank->of_node,
                                "rockchip,rk3188-gpio-bank0")) {
        struct device_node *node;

        node = of_parse_phandle(bank->of_node->parent,
                                "rockchip,pmu", 0);

        if (!node) {
            if (of_address_to_resource(bank->of_node, 1, &res)) {
                dev_err(info->dev, "cannot find IO resource for bank\n");
                return -ENOENT;
            }

            base = devm_ioremap_resource(info->dev, &res);

            if (IS_ERR(base))
                return PTR_ERR(base);

            rockchip_regmap_config.max_register =
                resource_size(&res) - 4;
            rockchip_regmap_config.name =
                "rockchip,rk3188-gpio-bank0-pull";
            bank->regmap_pull = devm_regmap_init_mmio(info->dev,
                                base,
                                &rockchip_regmap_config);
        }
    }

#endif
    bank->irq = irq_of_parse_and_map(bank->of_node, 0);

    bank->clk = of_clock_get(bank->of_node, 0);

    if (IS_ERR(bank->clk)) {
        return PTR_ERR(bank->clk);
    }

    return clock_prepare(bank->clk);
}

static const struct of_device_id rockchip_pinctrl_device_tree_match[];

/* Ctrl data specially handle */
/**
 * @brief RK3308B 的 SoC 数据二次初始化
 *
 * @details 原意是在检测到 RK3308B 时，把 ctrl->iomux_recalced 与
 *          ctrl->iomux_routes 换成 rk3308b 专用表并同步数组长度。
 *
 * @param[in,out] ctrl SoC 控制数据
 * @return 恒为 0
 *
 * @note 判断分支整段位于 `\#if 0` 内，两张表仍指向基型号的数据，RK3308B 上
 *       依赖这些重排/路由表的引脚会按基型号的布局处理。
 *       属代码现状，本批仅登记不改。
 */
static int rk3308b_ctrl_data_re_init(struct rockchip_pin_ctrl *ctrl)
{
    /*
     * Special for rk3308b, where we need to replace the recalced
     * and routed arrays.
     */
#if 0
    if (soc_is_rk3308b()) {
        ctrl->iomux_recalced = rk3308b_mux_recalced_data;
        ctrl->niomux_recalced = ARRAY_SIZE(rk3308b_mux_recalced_data);
        ctrl->iomux_routes = rk3308b_mux_route_data;
        ctrl->niomux_routes = ARRAY_SIZE(rk3308b_mux_route_data);

    }

#endif
    return 0;
}

/* retrieve the soc specific data */
/**
 * @brief 按设备树匹配结果初始化 SoC 相关数据
 *
 * @details 先用 of_match_node 在驱动匹配表里找到条目并取其 data 作为
 *          rockchip_pin_ctrl；再遍历带 gpio-controller 属性的子节点，按名字找到
 *          对应 bank，调用 rockchip_get_bank_data 成功则置 valid。之后执行可选的
 *          ctrl_data_re_init；再逐个 bank 初始化自旋锁、以累计引脚数设置 pin_base
 *          并累加 nr_pins、按 IOMUX 源与位宽推算 iomux/drv 寄存器偏移（4 位宽域
 *          按 8 字节步进），最后据重排表与路由表算出每个 bank 的 recalced_mask
 *          与 route_mask。
 *
 * @param[in] d    全局驱动实例，回填给各 bank 的 drvdata
 * @param[in] pdev 平台设备，提供设备树节点
 * @return 初始化完成的 pin_ctrl；ctrl_data_re_init 失败时返回 NULL
 *
 * @note 匹配 bank 用的是 `strncmp(bank->name, np->name, strlen(bank->name))`
 *       前缀比较，因此名为 `gpio1x` 的子节点也会命中 `gpio1` bank（Linux 原版
 *       为全等比较）。
 *       属代码现状，本批仅登记不改。
 */
static struct rockchip_pin_ctrl *rockchip_pinctrl_get_soc_data(struct rockchip_pinctrl *d, struct platform_device *pdev)
{
    const struct of_device_id *match;
#if 0
    struct device_node *node = pdev->dev.of_node;
#else
    struct device_node *node = pdev->of_node;
#endif
    struct device_node       *np;
    struct rockchip_pin_ctrl *ctrl;
    struct rockchip_pin_bank *bank;
    int                       grf_offs, pmu_offs, drv_grf_offs, drv_pmu_offs, i, j;

    match = of_match_node(rockchip_pinctrl_device_tree_match, node);
    ctrl  = (struct rockchip_pin_ctrl *)match->data;

    for_each_child_of_node(node, np)
    {
        if (!of_find_property(np, "gpio-controller", NULL)) {
            continue;
        }

        bank = ctrl->pin_banks;

        for (i = 0; i < ctrl->nr_banks; ++i, ++bank) {
#if 0

            if (!strcmp(bank->name, np->name)) {
#else

            if (!strncmp(bank->name, np->name, strlen(bank->name))) {
#endif
                bank->of_node = np;

                if (!rockchip_get_bank_data(bank, d)) {
                    bank->valid = true;
                }

                break;
            }
        }
    }

    /* Ctrl data re-initialize for some Socs */
    if (ctrl->ctrl_data_re_init) {
        if (ctrl->ctrl_data_re_init(ctrl)) {
            return NULL;
        }
    }

    grf_offs     = ctrl->grf_mux_offset;
    pmu_offs     = ctrl->pmu_mux_offset;
    drv_pmu_offs = ctrl->pmu_drv_offset;
    drv_grf_offs = ctrl->grf_drv_offset;
    bank         = ctrl->pin_banks;

    for (i = 0; i < ctrl->nr_banks; ++i, ++bank) {
        int bank_pins = 0;

#if 0
        raw_spin_lock_init(&bank->slock);
#else
        INIT_SPIN_LOCK(&bank->slock);
#endif
        bank->drvdata  = d;
        bank->pin_base = ctrl->nr_pins;
        ctrl->nr_pins += bank->nr_pins;

        /* calculate iomux and drv offsets */
        for (j = 0; j < 4; j++) {
            struct rockchip_iomux *iom = &bank->iomux[j];
            struct rockchip_drv   *drv = &bank->drv[j];
            int                    inc;

            if (bank_pins >= bank->nr_pins) {
                break;
            }

            /* preset iomux offset value, set new start value */
            if (iom->offset >= 0) {
                if (iom->type & IOMUX_SOURCE_PMU) {
                    pmu_offs = iom->offset;
                } else {
                    grf_offs = iom->offset;
                }
            } else { /* set current iomux offset */
                iom->offset = (iom->type & IOMUX_SOURCE_PMU) ? pmu_offs : grf_offs;
            }

            /* preset drv offset value, set new start value */
            if (drv->offset >= 0) {
                if (iom->type & IOMUX_SOURCE_PMU) {
                    drv_pmu_offs = drv->offset;
                } else {
                    drv_grf_offs = drv->offset;
                }
            } else { /* set current drv offset */
                drv->offset = (iom->type & IOMUX_SOURCE_PMU) ? drv_pmu_offs : drv_grf_offs;
            }

            dev_dbg(d->dev, "bank %d, iomux %d has iom_offset 0x%x drv_offset 0x%x\n", i, j, iom->offset, drv->offset);

            /*
             * Increase offset according to iomux width.
             * 4bit iomux'es are spread over two registers.
             */
            inc = (iom->type & (IOMUX_WIDTH_4BIT | IOMUX_WIDTH_3BIT | IOMUX_8WIDTH_2BIT)) ? 8 : 4;

            if (iom->type & IOMUX_SOURCE_PMU) {
                pmu_offs += inc;
            } else {
                grf_offs += inc;
            }

            /*
             * Increase offset according to drv width.
             * 3bit drive-strenth'es are spread over two registers.
             */
            if ((drv->drv_type == DRV_TYPE_IO_1V8_3V0_AUTO) || (drv->drv_type == DRV_TYPE_IO_3V3_ONLY)) {
                inc = 8;
            } else {
                inc = 4;
            }

            if (iom->type & IOMUX_SOURCE_PMU) {
                drv_pmu_offs += inc;
            } else {
                drv_grf_offs += inc;
            }

            bank_pins += 8;
        }

        /* calculate the per-bank recalced_mask */
        for (j = 0; j < ctrl->niomux_recalced; j++) {
            int pin = 0;

            if (ctrl->iomux_recalced[j].num == bank->bank_num) {
                pin = ctrl->iomux_recalced[j].pin;
                bank->recalced_mask |= BIT(pin);
            }
        }

        /* calculate the per-bank route_mask */
        for (j = 0; j < ctrl->niomux_routes; j++) {
            int pin = 0;

            if (ctrl->iomux_routes[j].bank_num == bank->bank_num) {
                pin = ctrl->iomux_routes[j].pin;
                bank->route_mask |= BIT(pin);
            }
        }
    }

    return ctrl;
}

#define RK3288_GRF_GPIO6C_IOMUX  0x64
#define GPIO6C6_SEL_WRITE_ENABLE BIT(28)

static uint32_t rk3288_grf_gpio6c_iomux;

/**
 * @brief 休眠前冻结 pinctrl 状态并保存 RK3288 的特殊 mux
 *
 * @details 先调用 pinctrl_force_sleep 把引脚切到休眠态；RK3288 上 Maskrom 在
 *          唤醒时会改写 GPIO6_C6 的 mux，所以把 GRF 0x64 寄存器的值存进全局
 *          变量留待唤醒后恢复，读取失败则先恢复默认状态再返回错误。
 *
 * @param[in] dev 设备，其 drvdata 是本驱动的全局实例
 * @return 成功返回 0，失败返回 pinctrl 或 regmap 的负错误码
 *
 * @note 设备 PM 操作表整段屏蔽在 `\#if 0` 内，本函数当前不会被调用（故声明为
 *       __maybe_unused）。
 *       属代码现状，本批仅登记不改。
 */
static int __maybe_unused rockchip_pinctrl_suspend(struct device *dev)
{
    struct rockchip_pinctrl *info = dev_get_drvdata(dev);
    int                      ret  = pinctrl_force_sleep(info->pctl_dev);

    if (ret) {
        return ret;
    }

    /*
     * RK3288 GPIO6_C6 mux would be modified by Maskrom when resume, so save
     * the setting here, and restore it at resume.
     */
    if (info->ctrl->type == RK3288) {
        ret = regmap_read(info->regmap_base, RK3288_GRF_GPIO6C_IOMUX, &rk3288_grf_gpio6c_iomux);

        if (ret) {
            pinctrl_force_default(info->pctl_dev);
            return ret;
        }
    }

    return 0;
}

/**
 * @brief 唤醒后恢复特殊 mux 并让 pinctrl 回到默认状态
 *
 * @details 把休眠时保存的 GPIO6_C6 mux 值连同写使能位写回 GRF 0x64，再调用
 *          pinctrl_force_default 恢复各引脚的默认配置。
 *
 * @param[in] dev 设备，其 drvdata 是本驱动的全局实例
 * @return 成功返回 0，失败返回 regmap 或 pinctrl 的负错误码
 *
 * @note 写 0x64 这一步没有像休眠路径那样先判断是否为 RK3288，在其他 SoC 上会
 *       写到不相干的寄存器；另外 PM 操作表被屏蔽，当前不会被调用。
 *       属代码现状，本批仅登记不改。
 */
static int __maybe_unused rockchip_pinctrl_resume(struct device *dev)
{
    struct rockchip_pinctrl *info = dev_get_drvdata(dev);
    int                      ret  = regmap_write(info->regmap_base, RK3288_GRF_GPIO6C_IOMUX, rk3288_grf_gpio6c_iomux | GPIO6C6_SEL_WRITE_ENABLE);

    if (ret) {
        return ret;
    }

    return pinctrl_force_default(info->pctl_dev);
}

#if 0
static SIMPLE_DEVICE_PM_OPS(rockchip_pinctrl_dev_pm_ops, rockchip_pinctrl_suspend,
                            rockchip_pinctrl_resume);
#endif

/* SoC data specially handle */

/* rk3308b SoC data initialize */
#define RK3308B_GRF_SOC_CON13            0x608
#define RK3308B_GRF_SOC_CON15            0x610

/* RK3308B_GRF_SOC_CON13 */
#define RK3308B_GRF_I2C3_IOFUNC_SRC_CTRL (BIT(16 + 10) | BIT(10))
#define RK3308B_GRF_GPIO2A3_SEL_SRC_CTRL (BIT(16 + 7) | BIT(7))
#define RK3308B_GRF_GPIO2A2_SEL_SRC_CTRL (BIT(16 + 3) | BIT(3))

/* RK3308B_GRF_SOC_CON15 */
#define RK3308B_GRF_GPIO2C0_SEL_SRC_CTRL (BIT(16 + 11) | BIT(11))
#define RK3308B_GRF_GPIO3B3_SEL_SRC_CTRL (BIT(16 + 7) | BIT(7))
#define RK3308B_GRF_GPIO3B2_SEL_SRC_CTRL (BIT(16 + 3) | BIT(3))

/**
 * @brief RK3308B 的 SoC 级寄存器初始化
 *
 * @details 原意是在 RK3308B 上写 GRF 的 SOC_CON13 与 SOC_CON15，打开 I2C3、
 *          GPIO2A2/2A3、GPIO2C0、GPIO3B2/3B3 等信号源的特殊选通控制。
 *
 * @param[in] info 全局驱动实例，提供 regmap_base
 * @return 恒为 0
 *
 * @note 写入分支整段位于 `\#if 0` 内，这些选通位不会被配置。
 *       属代码现状，本批仅登记不改。
 */
static int rk3308b_soc_data_init(struct rockchip_pinctrl *info)
{
#if 0
    int ret;

    /*
     * Enable the special ctrl of selected sources.
     */
    if (soc_is_rk3308b()) {
        ret = regmap_write(info->regmap_base, RK3308B_GRF_SOC_CON13,
                           RK3308B_GRF_I2C3_IOFUNC_SRC_CTRL |
                           RK3308B_GRF_GPIO2A3_SEL_SRC_CTRL |
                           RK3308B_GRF_GPIO2A2_SEL_SRC_CTRL);

        if (ret)
            return ret;

        ret = regmap_write(info->regmap_base, RK3308B_GRF_SOC_CON15,
                           RK3308B_GRF_GPIO2C0_SEL_SRC_CTRL |
                           RK3308B_GRF_GPIO3B3_SEL_SRC_CTRL |
                           RK3308B_GRF_GPIO3B2_SEL_SRC_CTRL);

        if (ret)
            return ret;
    }

#endif
    return 0;
}

/**
 * @brief pinctrl-rockchip 驱动的探测入口
 *
 * @details 要求平台设备带设备树节点；分配全局实例后取 SoC 数据；解析必须的
 *          rockchip,grf 句柄得到 regmap_base（Linux 直接映射 MMIO 的兜底分支已被
 *          屏蔽）；再解析可选的 rockchip,pmu；随后调用 SoC 专属初始化、注册
 *          gpio_chip、注册 pinctrl 控制器（失败则回滚已注册的 gpio_chip），最后
 *          把实例挂到平台设备上。
 *
 * @param[in] pdev 平台设备
 * @return 成功返回 0，失败返回对应负错误码
 *
 * @note 设备树里缺少 rockchip,grf 时，else 分支因兜底代码被屏蔽而什么都不做，
 *       info->regmap_base 保持 NULL 但探测仍继续并返回成功，之后任何通过它访问
 *       GRF 的操作都会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
static int rockchip_pinctrl_probe(struct platform_device *pdev)
{
    struct rockchip_pinctrl *info;
#if 0
    struct device *dev = &pdev->dev;
#else
    struct device *dev = pdev;
#endif
    struct rockchip_pin_ctrl *ctrl;
#if 0
    struct device_node *np = pdev->dev.of_node, *node;
#else
    struct device_node *np = pdev->of_node, *node;
#endif
#if 0
    struct resource *res;
    void __iomem *base;
#endif
    int ret;

    if (!dev->of_node) {
        dev_err(dev, "device tree node not found\n");
        return -ENODEV;
    }

    info = devm_kzalloc(dev, sizeof(*info), GFP_KERNEL);

    if (!info) {
        return -ENOMEM;
    }

    info->dev = dev;

    ctrl      = rockchip_pinctrl_get_soc_data(info, pdev);

    if (!ctrl) {
        dev_err(dev, "driver data not available\n");
        return -EINVAL;
    }

    info->ctrl = ctrl;

    node       = of_parse_phandle(np, "rockchip,grf", 0);

    if (node) {
        info->regmap_base = syscon_node_to_regmap(node);

        if (IS_ERR(info->regmap_base)) {
            return PTR_ERR(info->regmap_base);
        }
    } else {
#if 0
        res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
        base = devm_ioremap_resource(&pdev->dev, res);

        if (IS_ERR(base))
            return PTR_ERR(base);

        rockchip_regmap_config.max_register = resource_size(res) - 4;
        rockchip_regmap_config.name = "rockchip,pinctrl";
        info->regmap_base = devm_regmap_init_mmio(&pdev->dev, base,
                            &rockchip_regmap_config);

        /* to check for the old dt-bindings */
        info->reg_size = resource_size(res);

        /* Honor the old binding, with pull registers as 2nd resource */
        if (ctrl->type == RK3188 && info->reg_size < 0x200) {
            res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
            base = devm_ioremap_resource(&pdev->dev, res);

            if (IS_ERR(base))
                return PTR_ERR(base);

            rockchip_regmap_config.max_register =
                resource_size(res) - 4;
            rockchip_regmap_config.name = "rockchip,pinctrl-pull";
            info->regmap_pull = devm_regmap_init_mmio(&pdev->dev,
                                base,
                                &rockchip_regmap_config);
        }

#endif
    }

    /* try to find the optional reference to the pmu syscon */
    node = of_parse_phandle(np, "rockchip,pmu", 0);

    if (node) {
        info->regmap_pmu = syscon_node_to_regmap(node);

        if (IS_ERR(info->regmap_pmu)) {
            return PTR_ERR(info->regmap_pmu);
        }
    }

    /* Special handle for some Socs */
    if (ctrl->soc_data_init) {
        ret = ctrl->soc_data_init(info);

        if (ret) {
            return ret;
        }
    }

    ret = rockchip_gpiolib_register(pdev, info);

    if (ret) {
        return ret;
    }

    ret = rockchip_pinctrl_register(pdev, info);

    if (ret) {
        rockchip_gpiolib_unregister(pdev, info);
        return ret;
    }

    platform_set_drvdata(pdev, info);

    return 0;
}

static struct rockchip_pin_bank px30_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
};

static struct rockchip_pin_ctrl px30_pin_ctrl = {
    .pin_banks          = px30_pin_banks,
    .nr_banks           = ARRAY_SIZE(px30_pin_banks),
    .label              = "PX30-GPIO",
    .type               = PX30,
    .grf_mux_offset     = 0x0,
    .pmu_mux_offset     = 0x0,
    .iomux_routes       = px30_mux_route_data,
    .niomux_routes      = ARRAY_SIZE(px30_mux_route_data),
    .pull_calc_reg      = px30_calc_pull_reg_and_bit,
    .drv_calc_reg       = px30_calc_drv_reg_and_bit,
    .schmitt_calc_reg   = px30_calc_schmitt_reg_and_bit,
    .slew_rate_calc_reg = px30_calc_slew_rate_reg_and_bit,
};

static struct rockchip_pin_bank rv1108_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", 0, 0, 0, 0),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", 0, 0, 0, 0),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", 0, 0, 0, 0),
};

static struct rockchip_pin_ctrl rv1108_pin_ctrl = {
    .pin_banks        = rv1108_pin_banks,
    .nr_banks         = ARRAY_SIZE(rv1108_pin_banks),
    .label            = "RV1108-GPIO",
    .type             = RV1108,
    .grf_mux_offset   = 0x10,
    .pmu_mux_offset   = 0x0,
    .iomux_recalced   = rv1108_mux_recalced_data,
    .niomux_recalced  = ARRAY_SIZE(rv1108_mux_recalced_data),
    .pull_calc_reg    = rv1108_calc_pull_reg_and_bit,
    .drv_calc_reg     = rv1108_calc_drv_reg_and_bit,
    .schmitt_calc_reg = rv1108_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk1808_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(4, 32, "gpio4", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT),
};

static struct rockchip_pin_ctrl rk1808_pin_ctrl = {
    .pin_banks        = rk1808_pin_banks,
    .nr_banks         = ARRAY_SIZE(rk1808_pin_banks),
    .label            = "RK1808-GPIO",
    .type             = RK1808,
    .iomux_routes     = rk1808_mux_route_data,
    .niomux_routes    = ARRAY_SIZE(rk1808_mux_route_data),
    .grf_mux_offset   = 0x0,
    .pmu_mux_offset   = 0x0,
    .pull_calc_reg    = rk1808_calc_pull_reg_and_bit,
    .drv_calc_reg     = rk1808_calc_drv_reg_and_bit,
    .schmitt_calc_reg = rk1808_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk2928_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk2928_pin_ctrl = {
    .pin_banks      = rk2928_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk2928_pin_banks),
    .label          = "RK2928-GPIO",
    .type           = RK2928,
    .grf_mux_offset = 0xa8,
    .pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3036_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
};

static struct rockchip_pin_ctrl rk3036_pin_ctrl = {
    .pin_banks      = rk3036_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3036_pin_banks),
    .label          = "RK3036-GPIO",
    .type           = RK2928,
    .grf_mux_offset = 0xa8,
    .pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3066a_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"), PIN_BANK(1, 32, "gpio1"), PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"), PIN_BANK(4, 32, "gpio4"), PIN_BANK(6, 16, "gpio6"),
};

static struct rockchip_pin_ctrl rk3066a_pin_ctrl = {
    .pin_banks      = rk3066a_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3066a_pin_banks),
    .label          = "RK3066a-GPIO",
    .type           = RK2928,
    .grf_mux_offset = 0xa8,
    .pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3066b_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3066b_pin_ctrl = {
    .pin_banks      = rk3066b_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3066b_pin_banks),
    .label          = "RK3066b-GPIO",
    .type           = RK3066B,
    .grf_mux_offset = 0x60,
};

static struct rockchip_pin_bank rk3128_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3128_pin_ctrl = {
    .pin_banks       = rk3128_pin_banks,
    .nr_banks        = ARRAY_SIZE(rk3128_pin_banks),
    .label           = "RK3128-GPIO",
    .type            = RK3128,
    .grf_mux_offset  = 0xa8,
    .iomux_recalced  = rk3128_mux_recalced_data,
    .niomux_recalced = ARRAY_SIZE(rk3128_mux_recalced_data),
    .iomux_routes    = rk3128_mux_route_data,
    .niomux_routes   = ARRAY_SIZE(rk3128_mux_route_data),
    .pull_calc_reg   = rk3128_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3188_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_GPIO_ONLY, 0, 0, 0),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3188_pin_ctrl = {
    .pin_banks      = rk3188_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3188_pin_banks),
    .label          = "RK3188-GPIO",
    .type           = RK3188,
    .grf_mux_offset = 0x60,
    .pull_calc_reg  = rk3188_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3228_pin_banks[] = {
    PIN_BANK(0, 32, "gpio0"),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3228_pin_ctrl = {
    .pin_banks      = rk3228_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3228_pin_banks),
    .label          = "RK3228-GPIO",
    .type           = RK3288,
    .grf_mux_offset = 0x0,
    .iomux_routes   = rk3228_mux_route_data,
    .niomux_routes  = ARRAY_SIZE(rk3228_mux_route_data),
    .pull_calc_reg  = rk3228_calc_pull_reg_and_bit,
    .drv_calc_reg   = rk3228_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3288_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(
        0, 24, "gpio0", IOMUX_SOURCE_PMU | IOMUX_WRITABLE_32BIT, IOMUX_SOURCE_PMU | IOMUX_WRITABLE_32BIT, IOMUX_SOURCE_PMU | IOMUX_WRITABLE_32BIT,
        IOMUX_UNROUTED),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", IOMUX_UNROUTED, IOMUX_UNROUTED, IOMUX_UNROUTED, 0),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", 0, 0, 0, IOMUX_UNROUTED),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", 0, 0, 0, IOMUX_WIDTH_4BIT),
    PIN_BANK_IOMUX_FLAGS(4, 32, "gpio4", IOMUX_WIDTH_4BIT, IOMUX_WIDTH_4BIT, 0, 0),
    PIN_BANK_IOMUX_FLAGS(5, 32, "gpio5", IOMUX_UNROUTED, 0, 0, IOMUX_UNROUTED),
    PIN_BANK_IOMUX_FLAGS(6, 32, "gpio6", 0, 0, 0, IOMUX_UNROUTED),
    PIN_BANK_IOMUX_FLAGS(7, 32, "gpio7", 0, 0, IOMUX_WIDTH_4BIT, IOMUX_UNROUTED),
    PIN_BANK(8, 16, "gpio8"),
};

static struct rockchip_pin_ctrl rk3288_pin_ctrl = {
    .pin_banks      = rk3288_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3288_pin_banks),
    .label          = "RK3288-GPIO",
    .type           = RK3288,
    .grf_mux_offset = 0x0,
    .pmu_mux_offset = 0x84,
    .iomux_routes   = rk3288_mux_route_data,
    .niomux_routes  = ARRAY_SIZE(rk3288_mux_route_data),
    .pull_calc_reg  = rk3288_calc_pull_reg_and_bit,
    .drv_calc_reg   = rk3288_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3308_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT),
    PIN_BANK_IOMUX_FLAGS(4, 32, "gpio4", IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT, IOMUX_8WIDTH_2BIT),
};

static struct rockchip_pin_ctrl rk3308_pin_ctrl = {
    .pin_banks         = rk3308_pin_banks,
    .nr_banks          = ARRAY_SIZE(rk3308_pin_banks),
    .label             = "RK3308-GPIO",
    .type              = RK3308,
    .grf_mux_offset    = 0x0,
    .iomux_recalced    = rk3308_mux_recalced_data,
    .niomux_recalced   = ARRAY_SIZE(rk3308_mux_recalced_data),
    .iomux_routes      = rk3308_mux_route_data,
    .niomux_routes     = ARRAY_SIZE(rk3308_mux_route_data),
    .ctrl_data_re_init = rk3308b_ctrl_data_re_init,
    .soc_data_init     = rk3308b_soc_data_init,
    .pull_calc_reg     = rk3308_calc_pull_reg_and_bit,
    .drv_calc_reg      = rk3308_calc_drv_reg_and_bit,
    .schmitt_calc_reg  = rk3308_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3328_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", 0, 0, 0, 0),
    PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", 0, 0, 0, 0),
    PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", 0, IOMUX_WIDTH_3BIT, IOMUX_WIDTH_3BIT, 0),
    PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", IOMUX_WIDTH_3BIT, IOMUX_WIDTH_3BIT, 0, 0),
};

static struct rockchip_pin_ctrl rk3328_pin_ctrl = {
    .pin_banks        = rk3328_pin_banks,
    .nr_banks         = ARRAY_SIZE(rk3328_pin_banks),
    .label            = "RK3328-GPIO",
    .type             = RK3288,
    .grf_mux_offset   = 0x0,
    .iomux_recalced   = rk3328_mux_recalced_data,
    .niomux_recalced  = ARRAY_SIZE(rk3328_mux_recalced_data),
    .iomux_routes     = rk3328_mux_route_data,
    .niomux_routes    = ARRAY_SIZE(rk3328_mux_route_data),
    .pull_calc_reg    = rk3228_calc_pull_reg_and_bit,
    .drv_calc_reg     = rk3228_calc_drv_reg_and_bit,
    .schmitt_calc_reg = rk3328_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3366_pin_banks[] = {
    PIN_BANK_IOMUX_DRV_FLAGS(
        0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL,
        DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
    PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
        1, 32, "gpio1", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, 0x30, 0x34, 0x38, 0x3c, DRV_TYPE_IO_NARROW_LEVEL,
        DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
    PIN_BANK_DRV_FLAGS(2, 32, "gpio2", DRV_TYPE_IO_WIDE_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_WIDE_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
    PIN_BANK_DRV_FLAGS(3, 32, "gpio3", DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
    PIN_BANK_DRV_FLAGS(4, 32, "gpio4", DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
    PIN_BANK_DRV_FLAGS(5, 32, "gpio5", DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL, DRV_TYPE_IO_NARROW_LEVEL),
};

static struct rockchip_pin_ctrl rk3366_pin_ctrl = {
    .pin_banks          = rk3366_pin_banks,
    .nr_banks           = ARRAY_SIZE(rk3366_pin_banks),
    .label              = "RK3366-GPIO",
    .type               = RK3366,
    .grf_mux_offset     = 0x10,
    .pmu_mux_offset     = 0x0,
    .pull_calc_reg      = rk3366_calc_pull_reg_and_bit,
    .drv_calc_reg       = rk3366_calc_drv_reg_and_bit,
    .drv_calc_extra_reg = rk3366_calc_drv_extra_reg_and_bit,
};

static struct rockchip_pin_bank rk3368_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU),
    PIN_BANK(1, 32, "gpio1"),
    PIN_BANK(2, 32, "gpio2"),
    PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3368_pin_ctrl = {
    .pin_banks      = rk3368_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3368_pin_banks),
    .label          = "RK3368-GPIO",
    .type           = RK3368,
    .grf_mux_offset = 0x0,
    .pmu_mux_offset = 0x0,
    .pull_calc_reg  = rk3368_calc_pull_reg_and_bit,
    .drv_calc_reg   = rk3368_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3399_pin_banks[] = {
    PIN_BANK_IOMUX_FLAGS_DRV_FLAGS_OFFSET_PULL_FLAGS(
        0, 32, "gpio0", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, DRV_TYPE_IO_1V8_ONLY, DRV_TYPE_IO_1V8_ONLY,
        DRV_TYPE_IO_DEFAULT, DRV_TYPE_IO_DEFAULT, 0x80, 0x88, -1, -1, PULL_TYPE_IO_1V8_ONLY, PULL_TYPE_IO_1V8_ONLY, PULL_TYPE_IO_DEFAULT,
        PULL_TYPE_IO_DEFAULT),
    PIN_BANK_IOMUX_FLAGS_DRV_FLAGS_OFFSET(
        1, 32, "gpio1", IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, IOMUX_SOURCE_PMU, DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_OR_3V0,
        DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_OR_3V0, 0xa0, 0xa8, 0xb0, 0xb8),
    PIN_BANK_DRV_FLAGS_PULL_FLAGS(
        2, 32, "gpio2", DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_ONLY, DRV_TYPE_IO_1V8_ONLY, PULL_TYPE_IO_DEFAULT,
        PULL_TYPE_IO_DEFAULT, PULL_TYPE_IO_1V8_ONLY, PULL_TYPE_IO_1V8_ONLY),
    PIN_BANK_DRV_FLAGS(3, 32, "gpio3", DRV_TYPE_IO_3V3_ONLY, DRV_TYPE_IO_3V3_ONLY, DRV_TYPE_IO_3V3_ONLY, DRV_TYPE_IO_1V8_OR_3V0),
    PIN_BANK_DRV_FLAGS(4, 32, "gpio4", DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_3V0_AUTO, DRV_TYPE_IO_1V8_OR_3V0, DRV_TYPE_IO_1V8_OR_3V0),
};

static struct rockchip_pin_ctrl rk3399_pin_ctrl = {
    .pin_banks      = rk3399_pin_banks,
    .nr_banks       = ARRAY_SIZE(rk3399_pin_banks),
    .label          = "RK3399-GPIO",
    .type           = RK3399,
    .grf_mux_offset = 0xe000,
    .pmu_mux_offset = 0x0,
    .grf_drv_offset = 0xe100,
    .pmu_drv_offset = 0x80,
    .iomux_routes   = rk3399_mux_route_data,
    .niomux_routes  = ARRAY_SIZE(rk3399_mux_route_data),
    .pull_calc_reg  = rk3399_calc_pull_reg_and_bit,
    .drv_calc_reg   = rk3399_calc_drv_reg_and_bit,
};

static const struct of_device_id rockchip_pinctrl_device_tree_match[] = {
    {.compatible = "rockchip,px30-pinctrl", .data = &px30_pin_ctrl},
    {.compatible = "rockchip,rv1108-pinctrl", .data = &rv1108_pin_ctrl},
    {.compatible = "rockchip,rk1808-pinctrl", .data = &rk1808_pin_ctrl},
    {.compatible = "rockchip,rk2928-pinctrl", .data = &rk2928_pin_ctrl},
    {.compatible = "rockchip,rk3036-pinctrl", .data = &rk3036_pin_ctrl},
    {.compatible = "rockchip,rk3066a-pinctrl", .data = &rk3066a_pin_ctrl},
    {.compatible = "rockchip,rk3066b-pinctrl", .data = &rk3066b_pin_ctrl},
    {.compatible = "rockchip,rk3128-pinctrl", .data = &rk3128_pin_ctrl},
    {.compatible = "rockchip,rk3188-pinctrl", .data = &rk3188_pin_ctrl},
    {.compatible = "rockchip,rk3228-pinctrl", .data = &rk3228_pin_ctrl},
    {.compatible = "rockchip,rk3288-pinctrl", .data = &rk3288_pin_ctrl},
    {.compatible = "rockchip,rk3308-pinctrl", .data = &rk3308_pin_ctrl},
    {.compatible = "rockchip,rk3328-pinctrl", .data = &rk3328_pin_ctrl},
    {.compatible = "rockchip,rk3366-pinctrl", .data = &rk3366_pin_ctrl},
    {.compatible = "rockchip,rk3368-pinctrl", .data = &rk3368_pin_ctrl},
    {.compatible = "rockchip,rk3399-pinctrl", .data = &rk3399_pin_ctrl},
    {},
};

#if 0
static struct platform_driver rockchip_pinctrl_driver = {
    .probe      = rockchip_pinctrl_probe,
    .driver = {
        .name   = "rockchip-pinctrl",
        .pm = &rockchip_pinctrl_dev_pm_ops,
        .of_match_table = rockchip_pinctrl_device_tree_match,
    },
};
#else
static vmm_driver_t rockchip_pinctrl_driver = {
    .probe       = rockchip_pinctrl_probe,
    .name        = "rockchip-pinctrl",
    .match_table = rockchip_pinctrl_device_tree_match,
};
#endif

/**
 * @brief 模块初始化时注册 Rockchip pinctrl 驱动
 *
 * @details 转发到 vmm_device_driver_register_driver；Linux 的
 *          platform_driver_register 写法被屏蔽在 `\#if 0` 内。
 *
 * @return 注册结果，0 表示成功
 *
 * @note 模块退出回调（MODULE_EXIT）为空，驱动没有注销路径。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init rockchip_pinctrl_drv_register(void)
{
#if 0
    return platform_driver_register(&rockchip_pinctrl_driver);
#else
    return vmm_device_driver_register_driver(&rockchip_pinctrl_driver);
#endif
}
#if 0
postcore_initcall(rockchip_pinctrl_drv_register);
#endif

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
