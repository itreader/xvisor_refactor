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
 * @file cmd_backlight.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief backlight 命令的实现
 *
 * @details 向命令管理器注册 `backlight` 命令，用于查看和调节已注册的背光设备：
 *          `help` 打印用法、`list` 以表格列出全部背光设备的属性、
 *          `brightness <name> [value]` 按名称读取或设置亮度。
 *          背光设备通过全局链表 `backlight_dev_list` 组织，实际写入由驱动提供的
 *          `backlight_ops`（`get_brightness`/`update_status`）完成。
 *          仅在 `CONFIG_FB_BACKLIGHT` 打开时才参与构建。
 */

#include <libs/list.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <linux/backlight.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "Backlight command"    /**< 模块描述 */
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski" /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                  /**< 模块许可证 */
#define MODULE_IPRIORITY 0                      /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_backlight_init     /**< 模块入口函数 */
#define MODULE_EXIT      cmd_backlight_exit     /**< 模块退出函数 */
/** @} */

/**
 * @brief          打印 backlight 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 输出 `list` 与 `brightness <name> [value]` 两行说明。
 *          该函数同时充当 vmm_command_t 的 `usage` 回调，并被各子命令在参数
 *          不合法时调用。
 *
 * @note 用法文本没有列出 `help` 子命令，而 cmd_backlight_exec() 实际支持它。
 *       本批为纯注释批次，未修改该代码。
 */
static void cmd_backlight_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   backlight list - Display backlight device list\n");
    vmm_cdev_printf(
        cdev, "   backlight brightness <name> [value] - Get or set the "
              "backlight 'name' brightness\n");
}

/**
 * @brief          执行 `backlight help` 子命令
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 当前未使用
 * @param[in]      argv 当前未使用
 *
 * @return         恒返回 VMM_OK
 *
 * @details 只转发到 cmd_backlight_usage()。
 */
static int cmd_backlight_help(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    cmd_backlight_usage(cdev);
    return VMM_OK;
}

/**
 * @brief          执行 `backlight list` 子命令，表格化列出全部背光设备
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 当前未使用
 * @param[in]      argv 当前未使用
 *
 * @return         恒返回 0（与 VMM_OK 等值，成功）
 *
 * @details 打印表头后遍历全局链表 `backlight_dev_list`，对每个
 *          `struct backlight_device` 输出设备名（`bd->dev.name`）与
 *          `props` 中的亮度、最大亮度、电源模式（`power`，0 全亮、4 全灭）、
 *          消隐值（`fb_blank`）、类型（`type`）和状态标志（`state`）七列。
 *          链表为空时只输出表头与分隔线。本函数只读，不改变设备状态。
 *
 * @note 形参虽标注 `__unused`，但 `argc`/`argv` 在本函数中确实未被读取。
 * @note 遍历链表时未持有保护该链表的 `backlight_dev_list_mutex`
 *       （注册/注销路径都会加锁）；另外 `state` 是 `uint32_t`，
 *       这里用 `%d` 打印，置位 `BL_CORE_DRIVER1`（即 `1 << 31`）时显示为负数。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_backlight_list(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    struct backlight_device *bd; /**< 当前遍历到的背光设备 */

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, "%-16s %-12s %-16s %-6s %-9s %-9s %-6s\n", "Name", "Brightness", "Max brightness", "Power", "Blanking", "Type", "State");
    list_for_each_entry(bd, &backlight_dev_list, entry)
    {
        vmm_cdev_printf(
            cdev, "%-16s %-12d %-16d %-6d %-9d %-9d %-6d\n", bd->dev.name, bd->props.brightness, bd->props.max_brightness, bd->props.power,
            bd->props.fb_blank, bd->props.type, bd->props.state);
    }
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return 0;
}

/**
 * @brief          执行 `backlight brightness <name> [value]` 子命令，读取或设置亮度
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `backlight`：
 *                      3 表示只查询，4 及以上表示设置
 * @param[in]      argv 参数数组，`argv[2]` 为背光设备名，`argv[3]` 为目标亮度
 *
 * @return         成功返回 VMM_OK；参数不足、按名称未找到设备时打印用法并返回
 *                 VMM_ERR_FAIL
 *
 * @details 先遍历 `backlight_dev_list`，用 strcmp() 按 `dev.name` 精确匹配
 *          `argv[2]` 取出目标设备；未匹配到则打印用法并失败。
 *          - `argc == 3`（查询）：打印
 *            “`name` `brightness: props.brightness (max: ops->get_brightness(bd))`”，
 *            即同时给出软件缓存值和驱动回读值；
 *          - `argc >= 4`（设置）：亮度值用 strtol(..., 10) 解析（只识别十进制，
 *            非数字串解析为 0 而不报错）。超过 `props.max_brightness` 时打印
 *            警告并截断为最大亮度；为负时打印警告并归零；最后写入
 *            `bd->props.brightness` 并调用 `bd->ops->update_status(bd)`
 *            让驱动下发生效，其返回值被忽略。
 *
 * @note 形参标注了 `__unused`，但本函数确实读取并使用 `argc` 与 `argv`
 *       （`__unused` 只是抑制“未使用参数”告警的属性，不改变语义）。
 * @note 完成 `argc <= 2` 与 `argc == 3` 的判断之后，`argc < 4` 恒为假，
 *       其后的 `return VMM_OK` 分支不可达。
 * @note 对 `bd->ops` 与 `bd->ops->get_brightness`/`update_status` 均未判空，
 *       而背光核心在注销设备时会把 `ops` 置为 `NULL`（内核注释明确说明此时
 *       `ops` 无效），驱动核心自身的 sysfs 路径也会先检查
 *       `bd->ops && bd->ops->get_brightness`；此外本函数直接写 `props.brightness`
 *       并调用 `update_status`，没有像核心那样持有 `ops_lock`/`update_lock`，
 *       写入值由 `long` 截断为 `int`。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_backlight_brightness(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    long                     brightness = 0;            /**< 解析并限幅后的目标亮度 */
    struct backlight_device *bd_elt;                    /**< 遍历链表用的临时设备指针 */
    struct backlight_device *bd = NULL;                 /**< 按名称匹配到的目标设备 */

    if (argc <= 2) {
        cmd_backlight_usage(cdev);
        return VMM_ERR_FAIL;
    }

    list_for_each_entry(bd_elt, &backlight_dev_list, entry)
    {
        if (!strcmp(bd_elt->dev.name, argv[2])) {
            bd = bd_elt;
            break;
        }
    }

    if (NULL == bd) {
        cmd_backlight_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (argc == 3) {
        vmm_cdev_printf(cdev, "%s brightness: %d (max: %d)\n", bd->dev.name, bd->props.brightness, bd->ops->get_brightness(bd));
        return VMM_OK;
    }

    if (argc < 4) {
        return VMM_OK;
    }

    brightness = strtol(argv[3], NULL, 10);

    if (brightness > bd->props.max_brightness) {
        vmm_cdev_printf(
            cdev,
            "Warning: Setting \"%s\" to maximum "
            "value (%d)\n",
            bd->dev.name, bd->props.max_brightness);
        brightness = bd->props.max_brightness;
    }

    if (brightness < 0) {
        vmm_cdev_printf(cdev, "Warning: Setting \"%s\" off\n", bd->dev.name);
        brightness = 0;
    }

    bd->props.brightness = brightness;
    bd->ops->update_status(bd);

    return VMM_OK;
}

/**
 * @brief backlight 子命令表
 *
 * @details `name` 为子命令名，`function` 为对应的处理回调；
 *          以 `{NULL, NULL}` 作为表尾供分发循环判断结束。
 *          注意：分发时传给回调的是原始 `argc`/`argv`（未去掉命令名），
 *          因此 `argv[0]` 始终是 `backlight`，`argv[1]` 是子命令名。
 */
static const struct {
    char *name;                                             /**< 子命令名 */
    int (*function)(vmm_char_device_t *, int, char **);     /**< 子命令回调 */
} command[] = {
    {"help",       cmd_backlight_help      },
    {"list",       cmd_backlight_list      },
    {"brightness", cmd_backlight_brightness},
    {NULL,         NULL                    },
};

/**
 * @brief          `backlight` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `backlight`
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名
 *
 * @return         命中子命令时透传该子命令回调的返回值；
 *                 子命令未知时打印用法并返回 VMM_ERR_FAIL
 *
 * @details 顺序扫描 command 表直到表尾 `NULL`，用 strcmp() 比较 `argv[1]`，
 *          命中后以原始参数表（不缩减 `argc`、不后移 `argv`）调用回调。
 *          返回 VMM_ERR_FAIL 时命令管理器还会额外打印一行
 *          “Error: command backlight failed (code -1)”。
 *
 * @note 本函数不检查 `argc`，单独输入 `backlight`（`argc == 1`）时会读取
 *       `argv[1]`；命令解析器 `vmm_command_manager_execute_cmdstr()` 使用的是
 *       未初始化且不以 `NULL` 结尾的局部参数数组，因此这是一次越界读，
 *       可能被 strcmp() 当作字符串解引用。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_backlight_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int index = 0; /**< 当前扫描到的子命令表项下标 */

    while (command[index].name) {
        if (strcmp(argv[1], command[index].name) == 0) {
            return command[index].function(cdev, argc, argv);
        }

        index++;
    }

    cmd_backlight_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief backlight 命令的注册描述表
 *
 * @details `name` 为命令名 `backlight`，`desc` 为 `help` 列表中的说明，
 *          `usage`/`exec` 指向本文件的用法输出与分发入口；
 *          `head` 链表节点由命令管理器注册时初始化。
 */
static vmm_command_t cmd_backlight = {
    .name  = "backlight",
    .desc  = "control commands for backlight devices",
    .usage = cmd_backlight_usage,
    .exec  = cmd_backlight_exec,
};

/**
 * @brief          模块初始化：把 backlight 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_backlight_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_backlight);
}

/**
 * @brief          模块退出：从命令管理器注销 backlight 命令
 *
 * @details 注销返回值被忽略，卸载路径上命令必然处于已注册状态。
 */
static void __exit cmd_backlight_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_backlight);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
