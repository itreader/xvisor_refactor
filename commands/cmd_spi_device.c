/**
 * Copyright (c) 2016 Chaitanya Dhere.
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
 * @file cmd_spi_device.c
 * @author Chaitanya Dhere (chaitanyadhere1@gmail.com)
 * @brief spi_device 命令的实现
 *
 * @details 向命令管理器注册 `spi_device` 命令，用于操作 SPI_DEV 通用驱动层的设备：
 *          `help` 打印用法、`list` 列出全部 SPI_DEV 实例、
 *          `xfer` 向指定实例提交一段数据并打印回读内容。
 *          实例的枚举与传输分别通过 `spi_device_count()`、`spi_device_get()`、
 *          `spi_device_name()`、`spi_device_xfer()` 完成。
 *          仅在 `CONFIG_SPI_SPI_DEV` 打开时才参与构建。
 */

#include <drv/spi/spi_device.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "SPI_DEV command"  /**< 模块描述 */
#define MODULE_AUTHOR    "Chaitanya Dhere"  /**< 模块作者 */
#define MODULE_LICENSE   "GPL"              /**< 模块许可证 */
#define MODULE_IPRIORITY 0                  /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_spi_device_init /**< 模块入口函数 */
#define MODULE_EXIT      cmd_spi_device_exit /**< 模块退出函数 */
/** @} */

#define MAX_BUFLEN       256 /**< 传输数据收发缓冲区大小（字节） */

/**
 * @brief          打印 spi_device 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 列出 `list` 与 `xfer` 两种形式（`xfer` 依次接受 `mode`、
 *          `out_frequency`、`bits_per_word`、`id_num`、`data_to_transfer`
 *          五个参数），并附带模式说明与两个示例。
 *          该函数同时充当 vmm_command_t 的 `usage` 回调，并在参数错误时由
 *          cmd_spi_device_exec() 与各子命令调用。
 *
 * @note 用法首行列出的 `xfer` 形式带 5 个参数（加命令名与子命令名共 7 个），
 *       但示例 2 “`spi_device xfer 0 500000 8`” 只有 5 个参数，会被
 *       cmd_spi_device_xfer() 的 `argc > 4 && argc != 7` 判为无效；
 *       示例 1 “`spi_device xfer 0 0x12`” 则落在简写形式里，`0` 被当成实例下标、
 *       `0x12` 被当成待发送的字符串（并非按字节解析的数值）。
 *       本批为纯注释批次，未修改该代码。
 */
static void cmd_spi_device_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   spi_device list - Display SPI device list \n");
    vmm_cdev_printf(
        cdev, "   spi_device xfer <mode> <output_frequency> "
              "<bits_per_word> <id_num> <data_to_transfer> \n");
    vmm_cdev_printf(
        cdev, "Available modes - 0,1,2,3 \n Read supported "
              "frequencies from SoC datasheet / manual,\n"
              "Mode0 can be used for normal/loopback operations\n"
              "Example command:\n"
              "1. spi_device xfer 0 0x12 (Uses the default mode, "
              "frequency and bits per word)\n"
              "2. spi_device xfer 0 500000 8 "
              "(Uses user defined values)\n"
              "NOTE: Please use user defined options in the same "
              "order and format as mentioned in Example2\n");
}

/**
 * @brief          执行 `spi_device help` 子命令
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 当前未使用
 * @param[in]      argv 当前未使用
 *
 * @return         恒返回 VMM_OK
 *
 * @details 只转发到 cmd_spi_device_usage()。
 */
static int cmd_spi_device_help(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    cmd_spi_device_usage(cdev);
    return VMM_OK;
}

/**
 * @brief          执行 `spi_device list` 子命令，列出全部 SPI_DEV 实例
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数（`argv[0]` 为命令名 `spi_device`，`argv[1]` 为 `list`）
 * @param[in]      argv 参数数组
 *
 * @return         恒返回 VMM_OK（本命令形式下失败分支不可达）
 *
 * @details 先取 spi_device_count() 得到实例总数并打印
 *          “Total `num` spi_device instances found” 一行，再按下标 0..num-1 逐个调用
 *          spi_device_get() 取得实例，用 spi_device_name() 输出其底层设备名
 *          （`dev_name(&spi_device->spi->dev)`）。
 *
 * @note `argc < 1` 的判断恒为假（命令名总占一个参数），因此用法打印分支不可达；
 *       `atoi(argv[1])` 解析的其实是子命令名字面量 `list`，结果恒为 0，
 *       所以 `id < 0` 分支同样不可达，且 `id` 之后并未参与过滤。
 *       本批为纯注释批次，未修改该代码。
 * @note 循环内未对 spi_device_get() 的返回值判空：若在取总数与按下标取项之间有实例
 *       被注销，spi_device_get() 返回 `NULL`，spi_device_name() 也随之返回 `NULL`
 *       并被 `%s` 打印。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_spi_device_list(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    int                id = 0, num, i; /**< id：解析自 argv[1] 的下标（实际未使用）；num：实例总数 */
    struct spi_device *spi_device;      /**< 当前下标对应的 SPI_DEV 实例 */

    if (argc < 1) {
        cmd_spi_device_usage(cdev);
        return VMM_ERR_FAIL;
    }

    id = atoi(argv[1]);

    if (id < 0) {
        cmd_spi_device_usage(cdev);
        return VMM_ERR_FAIL;
    }

    num = spi_device_count();
    vmm_cdev_printf(cdev, "Total %d spi_device instances found : \n", num);

    for (i = 0; i < num; i++) {
        spi_device = spi_device_get(i);
        vmm_cdev_printf(cdev, "\n id = %d and spi_device instance = %s\n", i, spi_device_name(spi_device));
    }

    return VMM_OK;
}

/**
 * @brief          执行 `spi_device xfer` 子命令，向指定实例提交数据并打印回复
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数（`argv[0]` 为命令名 `spi_device`，`argv[1]` 为 `xfer`）：
 *                      4 表示简写形式，7 表示完整形式，其余取值一律判为无效
 * @param[in]      argv 参数数组。简写形式为 `xfer` 后跟 `id`、`data`
 *                      两个参数（`argv[2]` 是实例下标、`argv[3]` 是数据）；
 *                      完整形式为 `xfer` 后跟 `mode`、`out_frequency`、
 *                      `bits_per_word`、`id`、`data` 五个参数
 *                      （依次占用 `argv[2]`~`argv[6]`）
 *
 * @return         成功返回 VMM_OK；参数个数非法、模式/频率/位宽或下标非法、
 *                 取不到实例等情况返回 VMM_ERR_INVALID；收发缓冲区分配失败返回
 *                 VMM_ERR_NOMEM；底层传输失败时透传其负值错误码。
 *                 前三类失败都会额外打印用法
 *
 * @details 数值参数全部用 atoi() 解析，即只识别十进制：非数字串得到 0，
 *          `0x12` 之类的写法只会得到 0，且十六进制频率/位宽无法表达。
 *          完整形式下校验 `mode` 必须落在 0~3、`out_frequency` 与 `bits_per_word`
 *          不得为负；简写形式只把 `xfer.mode` 保持为 -1。
 *          随后用 vmm_zalloc() 分配 MAX_BUFLEN（256）字节的 `tx_buf` 与 `rx_buf`
 *          （后者分配失败时会先释放前者），把 `argv[index + 1]` 作为 C 字符串拷入
 *          `tx_buf`，长度取 strlen() + 1（含结尾空字符），
 *          打印提交内容后调用 spi_device_xfer()：该接口在 `mode == -1` 时改用
 *          SPI_MODE_0、500000 Hz、8 位/字的默认值，否则按 `mode` 选 SPI_MODE_0~3
 *          并写入给定位宽与频率；传输成功时打印 `rx_buf` 内容，
 *          两条正常路径都会释放收发缓冲区。
 *
 * @note 简写形式下 `xfer.out_frequency` 与 `xfer.bits_per_word` 未被赋值（栈上
 *       随机值），仅因被调方在 `mode == -1` 分支不读取它们才无影响。
 * @note 数据用 strcpy() 拷入固定 256 字节缓冲区且长度未做校验，命令行参数超过
 *       255 字符会越界写入（代码中原有的 TODO 注释亦承认应改为按字节解析）。
 *       本批为纯注释批次，未修改该代码。
 * @note 下标校验写作 `id > num`，而合法下标是 0..num-1，故 `id == num` 会落到
 *       后面的 spi_device_get() 判空分支，只是错误提示不同。
 *       本批为纯注释批次，未修改该代码。
 * @note spi_device_xfer() 成功时返回传输字节数（正值），本函数只用 `ret < 0`
 *       判断失败，因此该返回值被丢弃并统一返回 VMM_OK；失败分支直接返回，
 *       不打印用法。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_spi_device_xfer(vmm_char_device_t *cdev, int argc, char **argv)
{
    int                         id = 0, ret = 0, index = 0, num = 0; /**< 实例下标、返回值、首个数据参数下标、实例总数 */
    struct spi_device_xfer_data xfer;                               /**< 传给 SPI_DEV 层的传输描述 */
    struct spi_device          *spi_device;                         /**< 目标 SPI_DEV 实例 */

    xfer.mode = -1;

    if (argc < 4) {
        ret = VMM_ERR_INVALID;
        goto fail;
    } else if (argc > 4 && argc != 7) {
        ret = VMM_ERR_INVALID;
        goto fail;
    }

    if (argc > 4) {
        index     = 5;
        xfer.mode = atoi(argv[2]);

        if (xfer.mode < 0 || xfer.mode > 3) {
            ret = VMM_ERR_INVALID;
            goto fail;
        }

        xfer.out_frequency = atoi(argv[3]);

        if (xfer.out_frequency < 0) {
            ret = VMM_ERR_INVALID;
            goto fail;
        }

        xfer.bits_per_word = atoi(argv[4]);

        if (xfer.bits_per_word < 0) {
            ret = VMM_ERR_INVALID;
            goto fail;
        }
    } else {
        index = 2;
    }

    num = spi_device_count();
    id  = atoi(argv[index]);

    if (id < 0) {
        ret = VMM_ERR_INVALID;
        goto fail;
    } else if (id > num) {
        vmm_cdev_printf(
            cdev, "Please enter a valid ID using: "
                  "spi_device list command\n");
        ret = VMM_ERR_INVALID;
        goto fail;
    }

    spi_device = spi_device_get(id);

    if (!spi_device) {
        vmm_cdev_printf(cdev, "Failed to get spi_device from ID %d\n", id);
        ret = VMM_ERR_INVALID;
        goto fail;
    }

    xfer.tx_buf = vmm_zalloc(MAX_BUFLEN);

    if (xfer.tx_buf == NULL) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer for Tx data \n");
        ret = VMM_ERR_NOMEM;
        goto fail;
    }

    xfer.rx_buf = vmm_zalloc(MAX_BUFLEN);

    if (xfer.rx_buf == NULL) {
        vmm_cdev_printf(cdev, "Failed to allocate buffer for Rx data \n");
        vmm_free(xfer.tx_buf);
        ret = VMM_ERR_NOMEM;
        goto fail;
    }

    /* TODO: We should parse bytes instead of strcpy */
    strcpy((char *)xfer.tx_buf, argv[index + 1]);
    xfer.len = strlen((const char *)xfer.tx_buf) + 1;

    vmm_cdev_printf(cdev, "Submitting: %s to SPI device \n", xfer.tx_buf);
    ret = spi_device_xfer(spi_device, &xfer);

    if (ret < 0) {
        vmm_cdev_printf(cdev, "Failed submit data to the SPI_DEV\n");
        vmm_free(xfer.rx_buf);
        vmm_free(xfer.tx_buf);
        return ret;
    }

    vmm_cdev_printf(cdev, "Received: %s as a reply from device \n", xfer.rx_buf);

    vmm_free(xfer.rx_buf);
    vmm_free(xfer.tx_buf);

    return VMM_OK;

fail:
    cmd_spi_device_usage(cdev);
    return ret;
}

/**
 * @brief spi_device 子命令表
 *
 * @details `name` 为子命令名，`function` 为对应回调，以 `{NULL, NULL}` 结尾；
 *          分发时把原始 `argc`/`argv` 原样传给回调（不剔除命令名）。
 */
static const struct {
    char *name;                                         /**< 子命令名 */
    int (*function)(vmm_char_device_t *, int, char **); /**< 子命令回调 */
} const command[] = {
    {"help", cmd_spi_device_help},
    {"list", cmd_spi_device_list},
    {"xfer", cmd_spi_device_xfer},
    {NULL,   NULL               },
};

/**
 * @brief          `spi_device` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `spi_device`
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名
 *
 * @return         命中子命令时透传该子命令回调的返回值；
 *                 不带子命令（`argc < 2`）或子命令未知时打印用法并返回
 *                 VMM_ERR_FAIL
 *
 * @details 先做参数个数检查，避免单独输入 `spi_device` 时读取 `argv[1]` 越界；
 *          随后顺序扫描 command 表匹配子命令名，命中后以原始参数表调用回调。
 *          返回 VMM_ERR_FAIL 时命令管理器还会额外打印一行
 *          “Error: command spi_device failed (code -1)”。
 */
static int cmd_spi_device_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int index = 0; /**< 当前扫描到的子命令表项下标 */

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
    cmd_spi_device_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief spi_device 命令的注册描述表
 *
 * @details `name` 为命令名 `spi_device`，`desc` 为 `help` 列表中的说明，
 *          `usage`/`exec` 指向本文件的用法输出与分发入口；
 *          `head` 链表节点由命令管理器注册时初始化。
 */
static vmm_command_t cmd_spi_device = {
    .name  = "spi_device",
    .desc  = "control commands for SPI_DEV devices",
    .usage = cmd_spi_device_usage,
    .exec  = cmd_spi_device_exec,
};

/**
 * @brief          模块初始化：把 spi_device 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_spi_device_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_spi_device);
}

/**
 * @brief          模块退出：从命令管理器注销 spi_device 命令
 *
 * @details 注销返回值被忽略，卸载路径上命令必然处于已注册状态。
 */
static void __exit cmd_spi_device_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_spi_device);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
