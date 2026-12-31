/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation
 * 51 Franklin Street, Fifth Floor
 * Boston, MA  02110-1301, USA.
 *
 * The I2C detection and functionality parts are an Xvisor adaptation of the
 * userland i2cdetect tool
 *  Copyright (C) 1999-2004  Frodo Looijaard <frodol@dds.nl>, and
 *                           Mark D. Studebaker <mdsxyz123@yahoo.com>
 *  Copyright (C) 2004-2012  Jean Delvare <jdelvare@suse.de>
 *
 * @file cmd_i2c.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief i2c 命令的实现（I2C 总线与客户端设备管理）
 *
 * @details 向命令管理器（command manager）注册 `i2c` 命令，提供四个子命令：
 *          `help` 打印用法；`list` 遍历 I2C 总线上的全部设备并区分
 *          adapter（总线）与 client（客户端）两类；`detect` 携带总线号与
 *          可选的 `quick`/`read` 模式，在指定总线上仿照用户态 i2cdetect
 *          工具扫描 0x03~0x77 地址区间；`funcs` 携带总线号，打印指定总线
 *          的 SMBus 能力位。
 *          依赖的驱动侧接口为 i2c_for_each_dev()、i2c_verify_adapter()、
 *          i2c_get_adapter()/i2c_put_adapter()、i2c_get_functionality()
 *          与 i2c_smbus_xfer()。
 */

#include <linux/i2c.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "I2C command"               /**< 模块描述 */
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski"   /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                       /**< 模块许可证 */
#define MODULE_IPRIORITY 0                           /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_i2c_init                /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_i2c_exit                /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 向终端打印 `i2c` 命令的用法说明。
 *
 * @details 列出 `list`、`detect <id> [quick|read]`、`funcs <id>` 三种形式；
 *          `help` 子命令本身未在文本中列出，但由 cmd_i2c_exec() 支持。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_i2c_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   i2c list - Display i2c device list\n");
    vmm_cdev_printf(
        cdev, "   i2c detect <id> [quick|read] - Detect i2c "
              "client devices on I2C bus \"id\"\n");
    vmm_cdev_printf(
        cdev, "   i2c funcs <id> - Get i2c bus \"id\" "
              "functionalities\n");
}

/**
 * @brief 打印 `i2c` 命令用法（`i2c help` 子命令）。
 *
 * @param[in] cdev  接收用法文本的虚拟字符设备（输出终端）
 * @param[in] argc  命令行 token 数，未使用
 * @param[in] argv  命令行 token 数组，未使用
 *
 * @return 恒为 VMM_OK
 */
static int cmd_i2c_help(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    cmd_i2c_usage(cdev);
    return VMM_OK;
}

/**
 * @brief I2C 设备遍历回调：打印单个设备的编号、名称、类型与父设备。
 *
 * @details 用 i2c_verify_adapter()（内部比较 `dev->type` 是否为
 *          `i2c_adapter_type`）区分设备类别：是 adapter 时打印总线编号
 *          `adap->nr`、设备名和类型串 `adapter`；否则 ID 列留空、类型串为
 *          `client`。Parent 列取 `dev->parent->name`，无父设备时打印
 *          `----------------`。两类前缀宽度同为 4 个字符，因此 Name 列对齐；
 *          cmd_i2c_list() 表头的 `%-2s` 只占 3 个字符，故表头比数据行左移一列。
 *
 * @param[in] dev   当前被遍历到的 I2C 设备（adapter 或 client）
 * @param[in] data  遍历私有数据，实际类型为 `vmm_char_device_t *`，即输出终端
 *
 * @return 恒为 0，使 bus_for_each_dev() 继续遍历后续设备
 */
static int i2c_print_dev(struct device *dev, void *data)
{
    vmm_char_device_t  *cdev = data;
    struct i2c_adapter *adap = NULL;

    if (NULL != (adap = i2c_verify_adapter(dev))) {
        vmm_cdev_printf(cdev, " %2d %-16s %-16s", adap->nr, dev->name, "adapter");
    } else {
        vmm_cdev_printf(cdev, "    %-16s %-16s", dev->name, "client");
    }

    if (dev->parent) {
        vmm_cdev_printf(cdev, " %-16s\n", dev->parent->name);
    } else {
        vmm_cdev_printf(cdev, " ----------------\n");
    }

    return 0;
}

/**
 * @brief 打印 I2C 总线与客户端设备列表（`i2c list` 子命令）。
 *
 * @details 输出 `ID`/`Name`/`Type`/`Parent` 表头后调用 i2c_for_each_dev()，
 *          它同时持有 I2C 核心锁（core_lock）与总线设备链表锁，逐个调用
 *          i2c_print_dev() 输出设备；最后补一条底部分隔线。
 *
 * @param[in] cdev  接收列表文本的虚拟字符设备（输出终端）
 * @param[in] argc  命令行 token 数，未使用
 * @param[in] argv  命令行 token 数组，未使用
 *
 * @return 恒为 0（与 VMM_OK 同值）
 *
 * @note i2c_for_each_dev() 的返回值被丢弃，遍历失败时仍报告成功。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_i2c_list(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, "%-2s %-16s %-16s %-16s\n", "ID", "Name", "Type", "Parent");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    i2c_for_each_dev(cdev, i2c_print_dev);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return 0;
}

/**
 * @brief `detect` 与 `funcs` 子命令的公共前置处理：解析总线号并取得 adapter。
 *
 * @details 要求命令行至少三个 token（`i2c <子命令> <id>`），用 `atoi()` 把
 *          `argv[2]` 解析为总线号，负数视为非法；随后用 i2c_get_adapter()
 *          按号查找总线（内部持 core_lock 做 idr 查找并 try_module_get()
 *          增加模块引用），成功后用 i2c_get_functionality()（即
 *          `adap->algo->functionality(adap)` 回调）取能力掩码写入 `funcs`。
 *
 * @param[in]  cdev  输出用法或错误文本的虚拟字符设备（输出终端）
 * @param[in]  argc  命令行 token 数（`argv[0]` 为 "i2c"）
 * @param[in]  argv  命令行 token 数组，`argv[2]` 为总线号文本
 * @param[out] adap  成功时写入已加引用的 adapter 指针，失败时写入 NULL
 * @param[out] funcs 成功时写入该总线的能力掩码；失败时不被写回
 *
 * @return 成功返回 VMM_OK；token 不足、总线号解析为负数返回 VMM_ERR_FAIL；
 *         总线索找不到返回 VMM_ERR_NODEV
 *
 * @note 成功取得 adapter 后调用方必须配对调用 i2c_put_adapter() 释放模块
 *       引用，cmd_i2c_detect() 做到了，但 cmd_i2c_funcs() 没有。另外
 *       `atoi()` 对非数字串返回 0，所以 `i2c detect abc` 会被静默当作
 *       0 号总线；局部变量 `id` 的初值 -1 在 `argc >= 3` 判断之后必然被
 *       覆盖，是死初始化。均属代码现状，本批仅登记不改。
 */
static int cmd_i2c_common(vmm_char_device_t *cdev, int argc, char **argv, struct i2c_adapter **adap, uint32_t *funcs)
{
    int id = -1;

    if (argc < 3) {
        cmd_i2c_usage(cdev);
        return VMM_ERR_FAIL;
    }

    id = atoi(argv[2]);

    if (id < 0) {
        cmd_i2c_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (NULL == (*adap = i2c_get_adapter(id))) {
        vmm_cdev_printf(cdev, "Failed to get adapter %d\n", id);
        return VMM_ERR_NODEV;
    }

    *funcs = i2c_get_functionality(*adap);
    return VMM_OK;
}

/** @name 总线探测模式
 *  @{ */
#define MODE_AUTO  0    /**< 自动模式：按地址区间在 quick 与 read 之间选择 */
#define MODE_QUICK 1    /**< SMBus Quick Command（写事务，靠 ACK 判断有无设备） */
#define MODE_READ  2    /**< SMBus Receive Byte（读事务） */
/**@}*/

/**
 * @brief 在指定总线上扫描 0x00~0x7f 全部 7 位地址并打印探测矩阵。
 *
 * @details 先打印总线名与 `0..f` 列表头，再按 8 行 16 列遍历地址：
 *          MODE_AUTO 时按区间为每个地址选定实际命令——`0x30~0x37` 与
 *          `0x50~0x5f` 用 MODE_READ，其余用 MODE_QUICK；地址落在
 *          [`first`, `last`] 之外、或所选命令不被 `funcs` 支持时被跳过并打印
 *          三个空格。实际探测通过 i2c_smbus_xfer() 完成：MODE_READ 走
 *          `I2C_SMBUS_READ` + `I2C_SMBUS_BYTE`（读到的字节写入 `data` 但从不
 *          被使用），MODE_QUICK 走 `I2C_SMBUS_WRITE` + `I2C_SMBUS_QUICK`
 *          且 `data` 传 NULL；返回值为负（无 ACK 或出错）打印 `--`，
 *          否则打印该地址的十六进制值，表示检测到一个应答的客户端。
 *          注释保留了上游 i2cdetect 的告警：Receive Byte 会使部分只写芯片
 *          （主要是时钟芯片）锁死总线，Quick 写会破坏 Atmel AT24RF08 EEPROM。
 *
 * @param[in] cdev  接收探测矩阵的虚拟字符设备（输出终端）
 * @param[in] adap  待探测的 I2C 总线（adapter）
 * @param[in] mode  探测模式，取 MODE_AUTO、MODE_QUICK 或 MODE_READ
 * @param[in] funcs 总线能力掩码，用于过滤不被支持的命令
 * @param[in] first 探测区间起始地址（含）
 * @param[in] last  探测区间结束地址（含）
 *
 * @return 恒为 VMM_OK
 *
 * @note 逐地址的 i2c_smbus_xfer() 错误码只用于打印 `--`，既不累计也不返回，
 *       因此即使整个总线不可访问本函数仍报告成功。属代码现状，本批仅登记不改。
 */
static int i2c_scan_bus(vmm_char_device_t *cdev, struct i2c_adapter *adap, int mode, uint32_t funcs, int first, int last)
{
    int                  i   = 0;
    int                  j   = 0;
    int                  cmd = 0;
    int                  res = 0;
    union i2c_smbus_data data;

    vmm_cdev_printf(cdev, "I2C detect on %s\n", adap->name);
    vmm_cdev_printf(
        cdev, "     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  "
              "f\n");

    for (i = 0; i < 128; i += 16) {
        vmm_cdev_printf(cdev, "%02x: ", i);

        for (j = 0; j < 16; j++) {
            cmd = mode;

            /* Select detection command for this address */
            if (MODE_AUTO == mode) {
                if ((i + j >= 0x30 && i + j <= 0x37) || (i + j >= 0x50 && i + j <= 0x5F)) {
                    cmd = MODE_READ;
                } else {
                    cmd = MODE_QUICK;
                }
            }

            /* Skip unwanted addresses */
            if (i + j < first || i + j > last || (cmd == MODE_READ && !(funcs & I2C_FUNC_SMBUS_READ_BYTE)) ||
                (cmd == MODE_QUICK && !(funcs & I2C_FUNC_SMBUS_QUICK))) {
                vmm_cdev_printf(cdev, "   ");
                continue;
            }

            if (MODE_READ == cmd) {
                /* This is known to lock SMBus on various
                   write-only chips (mainly clock chips) */
                res = i2c_smbus_xfer(adap, i + j, 0, I2C_SMBUS_READ, 0, I2C_SMBUS_BYTE, &data);
            } else {
                /* MODE_QUICK */
                /* This is known to corrupt the Atmel AT24RF08
                   EEPROM */
                res = i2c_smbus_xfer(adap, i + j, 0, I2C_SMBUS_WRITE, 0, I2C_SMBUS_QUICK, NULL);
            }

            if (res < 0) {
                vmm_cdev_printf(cdev, "-- ");
            } else {
                vmm_cdev_printf(cdev, "%02x ", i + j);
            }
        }

        vmm_cdev_printf(cdev, "\n");
    }

    return VMM_OK;
}

/**
 * @brief 交互式探测指定总线上的 I2C 客户端（`i2c detect <id> [quick|read]`）。
 *
 * @details 流程：cmd_i2c_common() 取得 adapter 与能力掩码 → 若存在
 *          `argv[3]` 则把模式切到 MODE_READ（`read`）或 MODE_QUICK
 *          （`quick`），否则保持 MODE_AUTO → 校验总线至少支持
 *          I2C_FUNC_SMBUS_QUICK 与 I2C_FUNC_SMBUS_READ_BYTE 之一，两者都不
 *          支持时直接退出；MODE_AUTO 下缺少任一能力时打印“将跳过部分地址”
 *          的警告 → 打印危险操作警告、总线名、所选命令与固定区间
 *          0x03~0x77，并要求用户确认 → 用 vmm_cgetc(cdev, 0)（不回显）读取
 *          一个字符，回车、`y`、`Y` 才继续，其它字符视为放弃 → 调用
 *          i2c_scan_bus() 打印探测矩阵。所有走过 cmd_i2c_common() 成功的
 *          分支都在 `out` 标签处用 i2c_put_adapter() 释放 adapter 引用。
 *
 * @param[in] cdev  接收交互文本与探测结果的虚拟字符设备（输出终端）
 * @param[in] argc  命令行 token 数（`argv[0]` 为 "i2c"）
 * @param[in] argv  命令行 token 数组，`argv[2]` 为总线号，`argv[3]` 为可选模式串
 *
 * @return 成功完成扫描返回 i2c_scan_bus() 的结果（恒 VMM_OK）；总线不支持
 *         任何探测命令返回 VMM_ERR_FAIL；参数或 adapter 错误透传
 *         cmd_i2c_common() 的 VMM_ERR_FAIL/VMM_ERR_NODEV；用户放弃探测
 *         返回 VMM_OK
 *
 * @note 两处与直觉不符：一是第 4 个 token 既不是 `read` 也不是 `quick` 时，
 *       打印的是 `Unknown mode 0x%x` 且实参为尚未改变的 `mode`（恒 0），
 *       既没报告用户真正输入的字符串，也没中止执行，探测仍以 MODE_AUTO
 *       继续；二是探测区间 0x03~0x77 写死在局部变量里，命令行无法像
 *       i2cdetect 那样指定地址范围。均属代码现状，本批仅登记不改。
 */
static int cmd_i2c_detect(vmm_char_device_t *cdev, int argc, char **argv)
{
    char                ans   = 0;
    int                 err   = VMM_OK;
    int                 mode  = MODE_AUTO;
    int                 first = 0x03;
    int                 last  = 0x77;
    uint32_t            funcs = 0;
    struct i2c_adapter *adap  = NULL;

    err                       = cmd_i2c_common(cdev, argc, argv, &adap, &funcs);

    if (VMM_OK != err) {
        return err;
    }

    if (argc >= 4) {
        if (!strcmp(argv[3], "read")) {
            mode = MODE_READ;
        } else if (!strcmp(argv[3], "quick")) {
            mode = MODE_QUICK;
        } else {
            vmm_cdev_printf(cdev, "Unknown mode 0x%x\n", mode);
        }
    }

    if (!(funcs & (I2C_FUNC_SMBUS_QUICK | I2C_FUNC_SMBUS_READ_BYTE))) {
        vmm_cdev_printf(
            cdev, "Error: Bus doesn't support detection "
                  "commands\n");
        err = VMM_ERR_FAIL;
        goto out;
    }

    if (mode == MODE_AUTO) {
        if (!(funcs & I2C_FUNC_SMBUS_QUICK)) {
            vmm_cdev_printf(
                cdev, "Warning: Can't use SMBus Quick "
                      "Write command, will skip some "
                      "addresses\n");
        }

        if (!(funcs & I2C_FUNC_SMBUS_READ_BYTE)) {
            vmm_cdev_printf(
                cdev, "Warning: Can't use SMBus Receive "
                      "Byte command, will skip some "
                      "addresses\n");
        }
    }

    vmm_cdev_printf(
        cdev, "WARNING! This program can confuse your I2C "
              "bus, cause data loss and worse!\n");
    vmm_cdev_printf(cdev, "Probing %s", adap->name);

    if (MODE_QUICK == mode) {
        vmm_cdev_printf(cdev, " using quick write commands\n");
    } else if (MODE_READ == mode) {
        vmm_cdev_printf(cdev, " using receive byte commands\n");
    } else {
        vmm_cdev_printf(cdev, " (auto)\n");
    }

    vmm_cdev_printf(cdev, "  address range 0x%02x-0x%02x.\n", first, last);
    vmm_cdev_printf(cdev, "Continue? [Y/n] ");

    ans = vmm_cgetc(cdev, 0);

    if ('\n' != ans && 'y' != ans && 'Y' != ans) {
        vmm_cdev_printf(cdev, "Aborting on user request.\n");
        goto out;
    }

    err = i2c_scan_bus(cdev, adap, mode, funcs, first, last);
out:
    i2c_put_adapter(adap);

    return err;
}

/**
 * @brief I2C 能力位与其可读名称的一对映射
 *
 * @details 供 all_func[] 表使用，`value` 为单个 I2C_FUNC_* 掩码，
 *          表尾以 `value` 为 0 的条目作哨兵。
 */
struct func {
    long        value;    /**< 能力位掩码（单个 I2C_FUNC_* 取值） */
    const char *name;     /**< 供终端显示的能力名称 */
};

/** @brief I2C/SMBus 能力名表：cmd_i2c_funcs() 按位逐个打印，末项 `value` 为 0 作哨兵 */
static const struct func all_func[] = {
    {.value = I2C_FUNC_I2C,                    .name = "I2C"                     },
    {.value = I2C_FUNC_SMBUS_QUICK,            .name = "SMBus Quick Command"     },
    {.value = I2C_FUNC_SMBUS_WRITE_BYTE,       .name = "SMBus Send Byte"         },
    {.value = I2C_FUNC_SMBUS_READ_BYTE,        .name = "SMBus Receive Byte"      },
    {.value = I2C_FUNC_SMBUS_WRITE_BYTE_DATA,  .name = "SMBus Write Byte"        },
    {.value = I2C_FUNC_SMBUS_READ_BYTE_DATA,   .name = "SMBus Read Byte"         },
    {.value = I2C_FUNC_SMBUS_WRITE_WORD_DATA,  .name = "SMBus Write Word"        },
    {.value = I2C_FUNC_SMBUS_READ_WORD_DATA,   .name = "SMBus Read Word"         },
    {.value = I2C_FUNC_SMBUS_PROC_CALL,        .name = "SMBus Process Call"      },
    {.value = I2C_FUNC_SMBUS_WRITE_BLOCK_DATA, .name = "SMBus Block Write"       },
    {.value = I2C_FUNC_SMBUS_READ_BLOCK_DATA,  .name = "SMBus Block Read"        },
    {.value = I2C_FUNC_SMBUS_BLOCK_PROC_CALL,  .name = "SMBus Block Process Call"},
    {.value = I2C_FUNC_SMBUS_PEC,              .name = "SMBus PEC"               },
    {.value = I2C_FUNC_SMBUS_WRITE_I2C_BLOCK,  .name = "I2C Block Write"         },
    {.value = I2C_FUNC_SMBUS_READ_I2C_BLOCK,   .name = "I2C Block Read"          },
    {.value = 0,                               .name = ""                        }
};

/**
 * @brief 打印指定总线支持的功能列表（`i2c funcs <id>`）。
 *
 * @details cmd_i2c_common() 取得能力掩码后，遍历 all_func[] 表直到
 *          `value` 为 0 的哨兵项，对每个能力位打印名称与 `yes`/`no`
 *          （`funcs & all_func[i].value` 非零即 `yes`）。
 *
 * @param[in] cdev  接收功能列表的虚拟字符设备（输出终端）
 * @param[in] argc  命令行 token 数（`argv[0]` 为 "i2c"）
 * @param[in] argv  命令行 token 数组，`argv[2]` 为总线号
 *
 * @return 成功返回 VMM_OK；参数或 adapter 错误透传 cmd_i2c_common() 的
 *         VMM_ERR_FAIL/VMM_ERR_NODEV
 *
 * @note 本函数从未调用 i2c_put_adapter()，而 cmd_i2c_common() 经
 *       i2c_get_adapter() 里的 try_module_get() 取得了 adapter 所属模块的
 *       引用，因此每次 `i2c funcs` 都会泄漏一次模块引用计数；局部变量 `i`
 *       的初值写成 VMM_OK（即 0）且随即被 for 语句覆盖，属笔误但无副作用。
 *       均属代码现状，本批仅登记不改。
 */
static int cmd_i2c_funcs(vmm_char_device_t *cdev, int argc, char **argv)
{
    int                 i     = VMM_OK;
    int                 err   = VMM_OK;
    uint32_t            funcs = 0;
    struct i2c_adapter *adap  = NULL;

    err                       = cmd_i2c_common(cdev, argc, argv, &adap, &funcs);

    if (VMM_OK != err) {
        return err;
    }

    for (i = 0; all_func[i].value; i++) {
        vmm_cdev_printf(cdev, "%-32s %s\n", all_func[i].name, (funcs & all_func[i].value) ? "yes" : "no");
    }

    return VMM_OK;
}

/**
 * @brief `i2c` 子命令分发表（匿名结构体数组）
 *
 * @details 每项把子命令名映射到处理函数；cmd_i2c_exec() 线性比对
 *          `argv[1]` 命中后即以**未剥掉前缀 token 的原始** `argc`/`argv`
 *          调用之（因此处理函数自行按 `argv[2]`、`argv[3]` 取参）。
 *          末项两项均为 NULL，作为遍历终止哨兵。
 */
static const struct {
    char *name;                                                  /**< 子命令名，NULL 表示表尾 */
    int (*function)(vmm_char_device_t *, int, char **);           /**< 对应的子命令处理函数 */
} command[] = {
    {"help",   cmd_i2c_help  },
    {"list",   cmd_i2c_list  },
    {"detect", cmd_i2c_detect},
    {"funcs",  cmd_i2c_funcs },
    {NULL,     NULL          },
};

/**
 * @brief `i2c` 命令入口：在子命令表中查找并执行匹配的处理函数。
 *
 * @details token 少于 2 个（裸 `i2c`）时直接跳到失败分支打印用法；否则用
 *          strcmp() 顺序扫描 command[] 直到名字为 NULL 的哨兵项，命中项以
 *          原始 `argc`/`argv` 调用并返回其结果。表中依次为 `help`、`list`、
 *          `detect`、`funcs`。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（`argv[0]` 为 "i2c"）
 * @param[in] argv 命令行 token 数组，`argv[1]` 为子命令名
 *
 * @return 命中子命令时透传其返回值；token 不足或子命令未知时打印用法并返回
 *         VMM_ERR_FAIL
 *
 * @note 读取 `argv[1]` 之前已确认 `argc >= 2`，因此不会读到命令管理器
 *       未填充的栈上 argv 槽位。
 */
static int cmd_i2c_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int index = 0;

    if (argc < 2) {
        goto fail;
    }

    while (command[index].name) {
        if (strcmp(argv[1], command[index].name) == 0) {
            return command[index].function(cdev, argc, argv);
        }

        index++;
    }

fail:
    cmd_i2c_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief 注册到命令管理器的 `i2c` 命令描述符 */
static vmm_command_t cmd_i2c = {
    .name  = "i2c",
    .desc  = "control commands for i2c devices",
    .usage = cmd_i2c_usage,
    .exec  = cmd_i2c_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `i2c` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_i2c_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_i2c);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_i2c_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_i2c);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
