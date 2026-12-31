/**
 * Copyright (C) 2015 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Created by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * from mii-tool.c, v 1.9 2006-09-27 20:59:18
 *   Copyright (C) 2000 David A. Hinds -- dhinds@pcmcia.sourceforge.org
 *
 *   mii-diag is written/copyright 1997-2000 by Donald Becker
 *      <becker@scyld.com>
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
 * @file cmd_mii.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief MII（Media Independent Interface） PHY 调试命令
 *
 * @details 移植自 mii-tool/mii-diag，向管理终端提供 `mii` 命令，用于在 mdio
 *          总线上定位 `struct phy_device` 并直接读写其 32 个 MII 寄存器：
 *          `reset` 复位 PHY，`restart` 重启自动协商，`advertise` 改写广告能力，
 *          `speed` 强制速率/双工，`watch` dump 协商状态与寄存器内容。
 *          寄存器位定义来自 `uapi/linux/mii.h`，PHY 设备与 `mdiobus_read/write()`
 *          来自 `linux/phy.h`；命令入口为 `cmd_mii_exec`，用法输出由
 *          `cmd_mii_usage` 完成。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <linux/phy.h>
#include <linux/sockios.h>
#include <linux/types.h>
#include <uapi/linux/mii.h>

/** @name MII 能力掩码
 *  @{ */
#define ADVERTISE_ABILITY_MASK 0x07e0                   /**< ADVERTISE 中 10/100M 半双工与全双工能力位集合（bit5~bit9） */
/**@}*/

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC  "MII-tool commands"             /**< 模块描述 */
#define MODULE_AUTHOR "Jimmy Durand Wesolowski"      /**< 模块作者 */
#define MODULE_LICENSE "GPL"                         /**< 模块许可证 */
#define MODULE_IPRIORITY 0                           /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_mii_init                /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_mii_exit                /**< 模块退出函数名 */
/**@}*/

#define MAX_ETH                32                       /**< 曾用于限制以太网接口数（本文件当前未引用） */

/**
 * @brief 已知的 MII PHY 型号对照表元素
 *
 * @details `mii_id[]` 用 ID1 寄存器（MII_ID，即 `mii_val[2]`）与 ID2 寄存器的高 12 位
 *          （`mii_val[3] & 0xfff0`）匹配具体型号名称。
 */
static const struct {
    u_short id1, id2;                        /**< 型号 ID1/ID2 寄存器期望值 */
    char   *name;                            /**< 可读的 PHY 型号名称 */
} mii_id[] = {
    {0x0022, 0x5610, "AdHoc AH101LF"       },
    {0x0022, 0x5520, "Altimata AC101LF"    },
    {0x0000, 0x6b90, "AMD 79C901A HomePNA" },
    {0x0000, 0x6b70, "AMD 79C901A 10baseT" },
    {0x0181, 0xb800, "Davicom DM9101"      },
    {0x0043, 0x7411, "Enable EL40-331"     },
    {0x0015, 0xf410, "ICS 1889"            },
    {0x0015, 0xf420, "ICS 1890"            },
    {0x0015, 0xf430, "ICS 1892"            },
    {0x02a8, 0x0150, "Intel 82555"         },
    {0x7810, 0x0000, "Level One LXT970/971"},
    {0x2000, 0x5c00, "National DP83840A"   },
    {0x0181, 0x4410, "Quality QS6612"      },
    {0x0282, 0x1c50, "SMSC 83C180"         },
    {0x0300, 0xe540, "TDK 78Q2120"         },
    {0x0141, 0x0c20, "Yukon 88E1011"       },
    {0x0141, 0x0cc0, "Yukon-EC 88E1111"    },
    {0x0141, 0x0c90, "Yukon-2 88E1112"     },
};

#define NMII (sizeof(mii_id) / sizeof(mii_id[0]))               /**< 型号对照表条目数 */

/**
 * @brief 通过 PHY 所属 MDIO 总线读取一个 MII 寄存器
 *
 * @param[in] phy      目标 PHY 设备，提供 `bus` 与 `addr`
 * @param[in] location MII 寄存器编号（0~31）
 * @return `mdiobus_read()` 的返回值：成功为寄存器值，失败为负错误码
 */
static int mdio_read(struct phy_device *phy, int location)
{
    return mdiobus_read(phy->bus, phy->addr, location);
}

/**
 * @brief 通过 PHY 所属 MDIO 总线写入一个 MII 寄存器
 *
 * @param[in] phy      目标 PHY 设备，提供 `bus` 与 `addr`
 * @param[in] location MII 寄存器编号（0~31）
 * @param[in] value    写入的 16 位寄存器值
 *
 * @note `mdiobus_write()` 的返回值被忽略，写失败对本命令不可见。
 */
static void mdio_write(struct phy_device *phy, int location, int value)
{
    mdiobus_write(phy->bus, phy->addr, location, value);
}

/**
 * @brief 媒体类型名称与 ADVERTISE 位掩码的对照表元素
 *
 * @details `value[0]` 存放 MII_ADVERTISE（寄存器 4）中的位，`value[1]` 存放
 *          MII_CTRL1000（寄存器 9）中的千兆位。表中前 7 项的次序与
 *          ADVERTISE 位 5~9 一一对应，`media_list()` 依赖该次序反解能力位。
 */
const struct {
    char   *name;                             /**< 媒体类型名称，用于命令行匹配 */
    u_short value[2];                         /**< `value[0]`=ADVERTISE 位，`value[1]`=CTRL1000 位 */
} media[] = {
    /* The order through 100baseT4 matches bits in the BMSR */
    {"10baseT-HD",   {ADVERTISE_10HALF}                          },
    {"10baseT-FD",   {ADVERTISE_10FULL}                          },
    {"100baseTx-HD", {ADVERTISE_100HALF}                         },
    {"100baseTx-FD", {ADVERTISE_100FULL}                         },
    {"100baseT4",    {ADVERTISE_100BASE4}                        },
    {"100baseTx",    {ADVERTISE_100FULL | ADVERTISE_100HALF}     },
    {"10baseT",      {ADVERTISE_10FULL | ADVERTISE_10HALF}       },

    {"1000baseT-HD", {0, ADVERTISE_1000HALF}                     },
    {"1000baseT-FD", {0, ADVERTISE_1000FULL}                     },
    {"1000baseT",    {0, ADVERTISE_1000HALF | ADVERTISE_1000FULL}},
};

#define NMEDIA (sizeof(media) / sizeof(media[0]))               /**< 媒体类型表条目数 */

/**
 * @brief 解析媒体类型参数，得到要写入 MII_ADVERTISE 的能力位掩码
 *
 * @details 支持两种写法：
 *          - 纯十六进制数（如 `"1e1"`）：用 `strtoul(arg, &s, 16)` 解析，仅当
 *            解析消耗了整个字符串且结果只落在 `ADVERTISE_ABILITY_MASK`（0x07e0，
 *            即位 5~9）内时才接受；
 *          - 逗号或空格分隔的名称列表（如 `"100baseTx-FD,10baseT-HD"`）：用
 *            `strtok_r` 逐段与 `media[]` 表做大小写不敏感比较，命中则把该项
 *            `value[0]` 累加进掩码。
 *          任一环节失败都会打印 `Invalid media specification` 并返回 -1。
 *
 * @param[in] cdev 用于输出错误信息的字符设备
 * @param[in] arg  媒体类型字符串；会被 `strtok_r` 就地切分（原地修改）
 * @return 能力位掩码（≥0）；参数非法时返回 -1
 *
 * @note 名称列表分支只累加 `value[0]`，因此 `"1000baseT-HD"` 等千兆项得到的是
 *       掩码 0（千兆位位于 `value[1]`，此处被忽略），调用方随后只会写入
 *       `0 | 1`。属代码现状，本批仅登记不改。
 * @note 十六进制分支用 `*s == '\0'` 判定"整体是数字"，因此纯名称（如
 *       `"100baseTx"`，`strtoul` 只吃到前缀 "100"）会落到名称列表分支，
 *       符合预期。
 */
static int parse_media(vmm_char_device_t *cdev, char *arg)
{
    int   mask, i;
    char *s;
    char *save;
    mask = strtoul(arg, &s, 16);

    if ((*arg != '\0') && (*s == '\0')) {
        if ((mask & ADVERTISE_ABILITY_MASK) && !(mask & ~ADVERTISE_ABILITY_MASK)) {
            return mask;
        }

        goto failed;
    }

    mask = 0;
    s    = strtok_r(arg, ", ", &save);

    do {
        for (i = 0; i < NMEDIA; i++) {
            if (s && strcasecmp(media[i].name, s) == 0) {
                break;
            }
        }

        if (i == NMEDIA) {
            goto failed;
        }

        mask |= media[i].value[0];
    } while ((s = strtok_r(NULL, ", ", &save)) != NULL);

    return mask;
failed:
    vmm_cdev_printf(cdev, "Invalid media specification '%s'.\n", arg);
    return -1;
}

/**
 * @brief 打印 `mii` 命令的用法与可选媒体类型列表
 *
 * @param[in] cdev 接收用法输出的字符设备
 */
static void cmd_mii_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   mii restart [interface ...]\n");
    vmm_cdev_printf(cdev, "   mii reset [interface ...]\n");
    vmm_cdev_printf(cdev, "   mii advertise media [interface ...]\n");
    vmm_cdev_printf(cdev, "   mii speed media [interface ...]\n");
    vmm_cdev_printf(cdev, "   mii watch [interface ...]\n");
    vmm_cdev_printf(
        cdev, "media: 1000baseTx-HD, 1000baseTx-FD,\n"
              "       100baseT4, 100baseTx-FD, 100baseTx-HD,\n"
              "       10baseT-FD, 10baseT-HD,\n"
              "       (to advertise both HD and FD) 1000baseTx, "
              "100baseTx, 10baseT\n");
}

struct cmd_mii_list_private;
/**
 * @brief `mii` 子命令的每-PHY 回调原型
 *
 * @param[in] phy      当前遍历到的 PHY 设备
 * @param[in] private  子命令上下文（字符设备、接口号、原始参数等）
 * @return 返回 0 表示继续遍历，非 0 使总线遍历提前中止并向调用者返回该值
 */
typedef int (*cmd_fct)(struct phy_device *phy, struct cmd_mii_list_priv *private);

/**
 * @brief `mii` 子命令的执行上下文
 *
 * @details 由 `cmd_mii_exec` 在栈上构造，作为 `data` 透传给设备遍历/查找回调。
 */
struct cmd_mii_list_priv {
    vmm_char_device_t *cdev;      /**< 输出用的字符设备 */
    int                interface; /**< 目标 PHY 地址；-1 表示遍历全部 PHY */
    cmd_fct            fct;       /**< 针对单个 PHY 执行的子命令回调 */
    int                argc;      /**< 原始参数个数，供子命令再取媒体参数 */
    char             **argv;      /**< 原始参数数组 */
};

/**
 * @brief 复位 PHY（`mii reset`）：向 BMCR 写 `BMCR_RESET`
 *
 * @param[in] phy      目标 PHY 设备
 * @param[in] private  执行上下文，提供输出用的字符设备
 * @return 固定返回 VMM_OK（复位为异步操作，不轮询完成位）
 */
static int cmd_mii_reset(struct phy_device *phy, struct cmd_mii_list_priv *private)
{
    vmm_cdev_printf(private->cdev, "Reseting %s\n", phy->dev.name);

    mdio_write(phy, MII_BMCR, BMCR_RESET);
    return VMM_OK;
}

/**
 * @brief 重启自动协商（`mii restart`）：先清零 BMCR 再置 `ANENABLE|ANRESTART`
 *
 * @param[in] phy      目标 PHY 设备
 * @param[in] private  执行上下文，提供输出用的字符设备
 * @return 固定返回 VMM_OK
 */
static int cmd_mii_restart(struct phy_device *phy, struct cmd_mii_list_priv *private)
{
    vmm_cdev_printf(private->cdev, "Restarting %s\n", phy->dev.name);

    mdio_write(phy, MII_BMCR, 0x0000);
    mdio_write(phy, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);
    return VMM_OK;
}

/**
 * @brief 设置广告能力并重启自动协商（`mii advertise media [interface]`）
 *
 * @details 用 `parse_media()` 把 `argv[2]` 解析成 ADVERTISE 掩码，写入
 *          MII_ADVERTISE（额外或上 1，即 CSMA 选择子字段），随后调用
 *          `cmd_mii_restart()` 触发重新协商。
 *
 * @param[in]     phy      目标 PHY 设备
 * @param[in,out] private  执行上下文；读取 `argc`/`argv` 中的媒体参数
 * @return 固定返回 VMM_OK
 *
 * @note 参数不足的检查写成 `private->argc < 2`，但实际使用的媒体参数位于
 *       `argv[2]`（要求 `argc >= 3`）；打印用法后也没有返回，仍会继续读取
 *       `argv[2]`。命令管理器只填充栈数组 `argv[32]` 的前 `argc` 项，所以
 *       `mii advertise` 不带参数时读到的是未初始化指针。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_mii_advertise(struct phy_device *phy, struct cmd_mii_list_priv *private)
{
    int nway_advertise = 0;

    vmm_cdev_printf(private->cdev, "Advertising %s\n", phy->dev.name);

    if (private->argc < 2) {
        cmd_mii_usage(private->cdev);
    }

    nway_advertise = parse_media(private->cdev, private->argv[2]);
    mdio_write(phy, MII_ADVERTISE, nway_advertise | 1);
    cmd_mii_restart(phy, private);
    return VMM_OK;
}

/**
 * @brief 强制固定速率/双工（`mii speed media [interface]`）：改写 BMCR
 *
 * @details 用 `parse_media()` 解析 `argv[2]`，据此置位 `BMCR_SPEED100`（命中
 *          100M 能力时）与 `BMCR_FULLDPLX`（命中 100M 或 10M 全双工时），
 *          最后写回 MII_BMCR。写入值不含 `BMCR_ANENABLE`，因此 PHY 进入
 *          非自动协商的固定速率模式。
 *
 * @param[in]     phy      目标 PHY 设备
 * @param[in,out] private  执行上下文；读取 `argc`/`argv` 中的媒体参数
 * @return 固定返回 VMM_OK
 *
 * @note 与 `cmd_mii_advertise` 相同：检查条件写成 `private->argc < 2`，但实际
 *       读取的是 `argv[2]`，且打印用法后没有返回。命令管理器只在
 *       `vmm_command_manager_execute_cmdstr()` 的栈数组 `argv[32]` 中填充
 *       `argc` 项，因此 `mii speed` 不带媒体参数时访问的是未初始化指针。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_mii_speed(struct phy_device *phy, struct cmd_mii_list_priv *private)
{
    int bmcr        = 0;
    int fixed_speed = 0;

    vmm_cdev_printf(private->cdev, "Setting %s speed\n", phy->dev.name);

    if (private->argc < 2) {
        cmd_mii_usage(private->cdev);
    }

    fixed_speed = parse_media(private->cdev, private->argv[2]);

    if (fixed_speed & (ADVERTISE_100FULL | ADVERTISE_100HALF)) {
        bmcr |= BMCR_SPEED100;
    }

    if (fixed_speed & (ADVERTISE_100FULL | ADVERTISE_10FULL)) {
        bmcr |= BMCR_FULLDPLX;
    }

    mdio_write(phy, MII_BMCR, bmcr);
    return VMM_OK;
}

/**
 * @brief 把能力位掩码格式化为可读的媒体类型串并打印
 *
 * @details 先处理千兆：`mask` 含 `BMCR_SPEED1000` 时按 `mask2` 的
 *          `ADVERTISE_1000HALF`/`ADVERTISE_1000FULL` 打印 " 1000baseT-HD/FD"；
 *          随后 `mask >>= 5` 把 ADVERTISE 位 5~9 对齐到最低 5 位，自高到低
 *          （i = 4..0，对应 `media[]` 的 100baseT4→10baseT-HD）逐项打印；
 *          最后若 bit5（原 bit10，`ADVERTISE_PAUSE_CAP`）被置位则追加
 *          " flow-control"。
 *          `best` 非 0 时只打印第一个（即最优）命中项后停止。
 *
 * @param[in] cdev  接收输出的字符设备
 * @param[in] mask  基本能力掩码（BMCR/ADVERTISE/BMSR 右移后的位）
 * @param[in] mask2 扩展（千兆 + 流控）能力掩码
 * @param[in] best  非 0 表示只打印最优项；0 表示打印全部命中项
 * @return 无有意义返回值：函数声明为 `const char *`，但唯一的 return 语句返回
 *         `VMM_OK`（即 0/NULL），所有调用方都忽略该值。属代码现状，本批不改。
 *
 * @note `best` 生效时千兆分支用 `goto out` 跳出，会同时跳过 100/10M 的打印
 *       与流控位之外的循环，但 `out:` 标签后的流控判断仍会执行。
 */
static const char *media_list(vmm_char_device_t *cdev, unsigned mask, unsigned mask2, int best)
{
    int i;

    if (mask & BMCR_SPEED1000) {
        if (mask2 & ADVERTISE_1000HALF) {
            vmm_cdev_printf(cdev, " 1000baseT-HD");

            if (best) {
                goto out;
            }
        }

        if (mask2 & ADVERTISE_1000FULL) {
            vmm_cdev_printf(cdev, " 1000baseT-FD");

            if (best) {
                goto out;
            }
        }
    }

    mask >>= 5;

    for (i = 4; i >= 0; i--) {
        if (mask & (1 << i)) {
            vmm_cdev_printf(cdev, " %s", media[i].name);

            if (best) {
                break;
            }
        }
    }

out:

    if (mask & (1 << 5)) {
        vmm_cdev_printf(cdev, " flow-control");
    }

    return VMM_OK;
}

/**
 * @brief 读取并打印 PHY 的完整 MII 寄存器视图（`mii watch` 的实现体）
 *
 * @details 流程：先读一次 MII_BMSR 以清掉锁存位（BMSR 的部分状态位是
 *          read-to-clear，只有第二次读到的才是当前值），然后把寄存器 0~31
 *          全部读入 `mii_val[]`；若 BMCR 读回 0xffff 或 BMSR 读回 0x0000 则判定
 *          "无 MII 收发器"并返回 -1。之后依次输出：协商结果或强制速率/双工、
 *          链路状态、32 个寄存器的原始值（每行 8 个）、按 `mii_id[]` 匹配的型号
 *          名（未命中则打印 IEEE 组织编号/型号/版本）、BMCR 的各控制位、
 *          BMSR 的状态位，以及 capabilities/advertising/link partner 三组
 *          由 `media_list()` 格式化的能力串。
 *
 * @param[in] cdev 接收输出的字符设备
 * @param[in] phy  目标 PHY 设备
 * @return 探测到 PHY 返回 0；`mii_val[MII_BMCR] == 0xffff` 或
 *         `mii_val[MII_BMSR] == 0x0000` 时返回 -1
 *
 * @note capabilities 一行传入 `bmsr >> 6`，配合 `media_list()` 内部的再次右移，
 *       实际测试的是 BMSR 位 11~15，恰好与 `media[0..4]`（10HALF/10FULL/
 *       100HALF/100FULL/100BASE4）一一对应；但流控位需要 bit16，16 位寄存器中
 *       不存在，故该行的 " flow-control" 永远不会打印。
 * @note `mii_val[MII_BMCR] == 0xffff` 或 `mii_val[MII_BMSR] == 0x0000` 时返回 -1，
 *       而调用方 `cmd_mii_watch()` 忽略该返回值并固定返回 VMM_OK。
 */
static int show_basic_mii(vmm_char_device_t *cdev, struct phy_device *phy)
{
    int      i, mii_val[32];
    unsigned bmcr, bmsr, advert, lkpar, bmcr2, lpa2;

    /* Some bits in the BMSR are latched, but we can't rely on being
       the only reader, so only the current values are meaningful */
    mdio_read(phy, MII_BMSR);

    for (i = 0; i < 32; i++) {
        mii_val[i] = mdio_read(phy, i);
    }

    if (mii_val[MII_BMCR] == 0xffff || mii_val[MII_BMSR] == 0x0000) {
        vmm_cdev_printf(cdev, "  No MII transceiver present!.\n");
        return -1;
    }

    /* Descriptive rename. */
    bmcr   = mii_val[MII_BMCR];
    bmsr   = mii_val[MII_BMSR];
    advert = mii_val[MII_ADVERTISE];
    lkpar  = mii_val[MII_LPA];
    bmcr2  = mii_val[MII_CTRL1000];
    lpa2   = mii_val[MII_STAT1000];

    if (bmcr & BMCR_ANENABLE) {
        if (bmsr & BMSR_ANEGCOMPLETE) {
            if (advert & lkpar) {
                vmm_cdev_printf(cdev, (lkpar & ADVERTISE_LPACK) ? "negotiated" : "no autonegotiation,");
                media_list(cdev, advert & lkpar, bmcr2 & lpa2 >> 2, 1);
                vmm_cdev_printf(cdev, ", ");
            } else {
                vmm_cdev_printf(cdev, "autonegotiation failed, ");
            }
        } else if (bmcr & BMCR_ANRESTART) {
            vmm_cdev_printf(cdev, "autonegotiation restarted, ");
        }
    } else {
        vmm_cdev_printf(
            cdev, "%s Mbit, %s duplex, ",
            ((bmcr2 & (ADVERTISE_1000HALF | ADVERTISE_1000FULL)) & lpa2 >> 2) ? "1000"
            : (bmcr & BMCR_SPEED100)                                          ? "100"
                                                                              : "10",
            (bmcr & BMCR_FULLDPLX) ? "full" : "half");
    }

    vmm_cdev_printf(cdev, (bmsr & BMSR_LSTATUS) ? "link ok" : "no link");

    vmm_cdev_printf(cdev, "  registers for MII PHY %d: ", phy->phy_id);

    for (i = 0; i < 32; i++) {
        vmm_cdev_printf(cdev, "%s %04x", ((i % 8) ? "" : "\n   "), mii_val[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    vmm_cdev_printf(cdev, "  product info: ");

    for (i = 0; i < NMII; i++) {
        if ((mii_id[i].id1 == mii_val[2]) && (mii_id[i].id2 == (mii_val[3] & 0xfff0))) {
            break;
        }
    }

    if (i < NMII) {
        vmm_cdev_printf(cdev, "%s rev %d\n", mii_id[i].name, mii_val[3] & 0x0f);
    } else {
        vmm_cdev_printf(
            cdev, "vendor %02x:%02x:%02x, model %d rev %d\n", mii_val[2] >> 10, (mii_val[2] >> 2) & 0xff,
            ((mii_val[2] << 6) | (mii_val[3] >> 10)) & 0xff, (mii_val[3] >> 4) & 0x3f, mii_val[3] & 0x0f);
    }

    vmm_cdev_printf(cdev, "  basic mode:   ");

    if (bmcr & BMCR_RESET) {
        vmm_cdev_printf(cdev, "software reset, ");
    }

    if (bmcr & BMCR_LOOPBACK) {
        vmm_cdev_printf(cdev, "loopback, ");
    }

    if (bmcr & BMCR_ISOLATE) {
        vmm_cdev_printf(cdev, "isolate, ");
    }

    if (bmcr & BMCR_CTST) {
        vmm_cdev_printf(cdev, "collision test, ");
    }

    if (bmcr & BMCR_ANENABLE) {
        vmm_cdev_printf(cdev, "autonegotiation enabled\n");
    } else {
        vmm_cdev_printf(cdev, "%s Mbit, %s duplex\n", (bmcr & BMCR_SPEED100) ? "100" : "10", (bmcr & BMCR_FULLDPLX) ? "full" : "half");
    }

    vmm_cdev_printf(cdev, "  basic status: ");

    if (bmsr & BMSR_ANEGCOMPLETE) {
        vmm_cdev_printf(cdev, "autonegotiation complete, ");
    } else if (bmcr & BMCR_ANRESTART) {
        vmm_cdev_printf(cdev, "autonegotiation restarted, ");
    }

    if (bmsr & BMSR_RFAULT) {
        vmm_cdev_printf(cdev, "remote fault, ");
    }

    vmm_cdev_printf(cdev, (bmsr & BMSR_LSTATUS) ? "link ok" : "no link");
    vmm_cdev_printf(cdev, "\n  capabilities: ");
    media_list(cdev, bmsr >> 6, bmcr2, 0);
    vmm_cdev_printf(cdev, "\n  advertising: ");
    media_list(cdev, advert, lpa2 >> 2, 0);

    if (lkpar & ADVERTISE_ABILITY_MASK) {
        vmm_cdev_printf(cdev, "\n  link partner: ");
        media_list(cdev, lkpar, bmcr2, 0);
    }

    vmm_cdev_printf(cdev, "\n");

    return 0;
}

/**
 * @brief 打印单个 PHY 的 MII 状态（`mii watch [interface]`）
 *
 * @param[in] phy      目标 PHY 设备
 * @param[in] private  执行上下文，提供输出用的字符设备
 * @return 固定返回 VMM_OK（`show_basic_mii()` 的错误码被忽略），使总线遍历
 *         继续到下一个 PHY
 */
static int cmd_mii_watch(struct phy_device *phy, struct cmd_mii_list_priv *private)
{
    vmm_cdev_printf(private->cdev, "Watching %s\n", phy->dev.name);
    show_basic_mii(private->cdev, phy);

    return VMM_OK;
}

/**
 * @brief 设备遍历/查找回调：把 `vmm_device_t` 转成 PHY 设备后执行子命令
 *
 * @details 若上下文指定了接口号（`interface != -1`）且与 `phy->addr` 不同，则
 *          直接返回 VMM_OK 表示"跳过且不中止遍历"；否则调用 `private->fct`。
 *
 * @param[in] dev   总线上的设备，经 `to_phy_device()` 转换
 * @param[in] data  指向 `struct cmd_mii_list_priv` 的上下文
 * @return 子命令回调的返回值；VMM_OK 表示继续遍历
 *
 * @note `cmd_mii_exec()` 在指定接口号时把 `vmm_device_driver_bus_find_device()`
 *       的结果（未找到时为 NULL）不加判空就传入本函数，`to_phy_device(NULL)`
 *       会得到非法指针并解引用 `addr`。属代码现状，本批仅登记不改。
 */
static int cmd_mii_exec_fct(vmm_device_t *dev, void *data)
{
    struct phy_device *phy            = to_phy_device(dev);
    struct cmd_mii_list_priv *private = data;

    if ((-1 != private->interface) && (private->interface != phy->addr)) {
        return VMM_OK;
    }

    return private->fct(phy, private);
}

/**
 * @brief 查找用匹配回调：判断设备的 PHY 地址是否等于目标接口号
 *
 * @param[in] dev   总线上的设备
 * @param[in] data  指向 `struct cmd_mii_list_priv` 的上下文
 * @return 地址相同返回 1，否则返回 0（`vmm_device_driver_bus_find_device()`
 *         以返回值非 0 作为命中条件）
 */
static int cmd_mii_match_if(vmm_device_t *dev, void *data)
{
    struct phy_device *phy            = to_phy_device(dev);
    struct cmd_mii_list_priv *private = data;

    return (private->interface == phy->addr);
}

/**
 * @brief `mii` 命令的分派入口
 *
 * @details 子命令与参数布局（`[]` 内为可选的目标 PHY 地址）：
 *          `help`；`reset [interface]`；`restart [interface]`；
 *          `advertise media [interface]`；`speed media [interface]`；
 *          `watch [interface]`。`args` 记录接口参数应有的下标，
 *          当 `argc == args + 1` 时用 `atoi(argv[args])` 得到目标 PHY 地址，
 *          否则把 `interface` 置为 -1 表示"全部 PHY"。
 *          随后在 mdio 总线上执行：指定接口时用
 *          `vmm_device_driver_bus_find_device(..., cmd_mii_match_if)` 定位设备并
 *          调用一次 `cmd_mii_exec_fct()`；未指定接口时用
 *          `vmm_device_driver_bus_device_iterate(..., cmd_mii_exec_fct)` 遍历，
 *          遍历在回调首次返回非 0 时中止并把该值作为命令返回值。
 *
 * @param[in] cdev  执行命令并接收输出的字符设备
 * @param[in] argc  参数个数
 * @param[in] argv  参数数组，argv[0] 为 "mii"
 * @return 子命令回调或其遍历的返回值；`argc < 2`、子命令未知或 `help` 时
 *         分别返回 VMM_ERR_FAIL、VMM_ERR_FAIL、VMM_OK
 *
 * @note `atoi()` 对非数字串返回 0，而 0 是合法的 PHY 地址，因此写错接口号会被
 *       静默解释为"操作地址 0 的 PHY"。
 * @note 指定接口但未在 mdio 总线上找到设备时，`dev` 为 NULL 仍被传入
 *       `cmd_mii_exec_fct()`；见该函数的说明。属代码现状，本批仅登记不改。
 * @note `watch` 分支里原本用于持续刷新的 `while (VMM_OK == ret)` 循环已被注释掉，
 *       当前行为等价于一次性 dump。
 */
static int cmd_mii_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int ret  = VMM_ERR_FAIL;
    int args = 0;
    struct cmd_mii_list_priv private;
    cmd_fct fct;

    if (argc < 2) {
        cmd_mii_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_mii_usage(cdev);
        return VMM_OK;
    } else if (strcmp(argv[1], "reset") == 0) {
        fct  = cmd_mii_reset;
        args = 2;
    } else if (strcmp(argv[1], "advertise") == 0) {
        fct  = cmd_mii_advertise;
        args = 3;
    } else if (strcmp(argv[1], "restart") == 0) {
        fct  = cmd_mii_restart;
        args = 2;
    } else if (strcmp(argv[1], "speed") == 0) {
        fct  = cmd_mii_speed;
        args = 3;
    } else if (strcmp(argv[1], "watch") == 0) {
        fct  = cmd_mii_watch;
        args = 2;
    } else {
        cmd_mii_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (argc == args + 1) {
        private.interface = atoi(argv[args]);
    } else {
        private.interface = -1;
    }

    private.cdev = cdev;
    private.argc = argc;
    private.argv = argv;
    private.fct  = fct;

    if (-1 != private.interface) {
        vmm_device_t *dev = NULL;

        dev               = vmm_device_driver_bus_find_device(&mdio_bus_type, NULL, &private, cmd_mii_match_if);
        return cmd_mii_exec_fct(dev, &private);
    } else {
        if (cmd_mii_watch == private.fct) {
            ret = VMM_OK;
            /* while (VMM_OK == ret) { */
            ret = vmm_device_driver_bus_device_iterate(&mdio_bus_type, NULL, &private, cmd_mii_exec_fct);
            /* } */
            return ret;
        }

        return vmm_device_driver_bus_device_iterate(&mdio_bus_type, NULL, &private, cmd_mii_exec_fct);
    }
}

/**
 * @brief 注册到命令管理器的 `mii` 命令描述符
 *
 * @details 名称为 "mii"，描述复用 `MODULE_DESC`，用法回调 `cmd_mii_usage`，
 *          执行回调 `cmd_mii_exec`。
 */
static vmm_command_t cmd_mii = {
    .name  = "mii",
    .desc  = MODULE_DESC,
    .usage = cmd_mii_usage,
    .exec  = cmd_mii_exec,
};

/**
 * @brief 模块初始化：把 `mii` 命令注册进命令管理器
 *
 * @return `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_mii_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_mii);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_mii_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_mii);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
