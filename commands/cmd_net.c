/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file cmd_net.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief net 命令的实现（网络交换机/端口管理）
 *
 * @details 向命令管理器（command manager）注册 `net` 命令，提供以下子命令：
 *          `help` 打印用法；`policy list` 列出已注册的网络交换策略
 *          （netswitch policy）；`switch list` 列出已创建的交换机
 *          （netswitch）及其策略与挂接的端口；`switch create` 按策略名创建
 *          交换机；`switch destroy` 按名称销毁交换机；`port list` 列出全部
 *          网络端口（netport）及其所属交换机、链路状态、MAC 地址与 MTU。
 *          实现只读取和改动网络子系统状态，核心接口来自
 *          vmm_netswitch_policy_iterate()、vmm_netswitch_iterate()、
 *          vmm_netport_iterate()、vmm_netswitch_policy_create_switch()、
 *          vmm_netswitch_find() 与 vmm_netswitch_policy_destroy_switch()。
 */

#include <libs/stringlib.h>
#include <net/vmm_netport.h>
#include <net/vmm_netswitch.h>
#include <net/vmm_protocol.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command net"       /**< 模块描述 */
#define MODULE_AUTHOR    "Sukanto Ghosh"     /**< 模块作者 */
#define MODULE_LICENSE   "GPL"               /**< 模块许可证 */
#define MODULE_IPRIORITY 0                   /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_net_init        /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_net_exit        /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 向终端打印 `net` 命令的用法说明。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_net_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   net help\n");
    vmm_cdev_printf(cdev, "   net policy list\n");
    vmm_cdev_printf(cdev, "   net switch list\n");
    vmm_cdev_printf(cdev, "   net switch create <policy_name> <switch_name> ...\n");
    vmm_cdev_printf(cdev, "   net switch destroy <switch_name>\n");
    vmm_cdev_printf(cdev, "   net port list\n");
}

/**
 * @brief `net` 命令各 `list` 子命令的遍历私有数据
 *
 * @details 由各 list 函数在栈上构造并以指针形式传给遍历回调，用于在回调之间
 *          累计行号并共享输出终端。
 */
struct cmd_net_list_priv {
    uint32_t           num;    /**< 已打印的数据行数（行号，从 0 开始） */
    vmm_char_device_t *cdev;   /**< 输出用的虚拟字符设备（终端） */
};

/**
 * @brief 策略遍历回调：打印单个网络交换策略的名称。
 *
 * @details 输出格式为 ` %-5d %-33s`，即行号列与策略名列，与
 *          cmd_net_policy_list() 的表头列宽保持一致；打印后行号自增。
 *          回调在 vmm_netswitch_policy_iterate() 持有全局策略链表锁
 *          （policy_list_lock）期间被调用。
 *
 * @param[in]     nsp   当前被遍历到的网络交换策略
 * @param[in,out] data  遍历私有数据，实际类型为 `struct cmd_net_list_priv *`
 *
 * @return 恒为 VMM_OK，使遍历继续处理后续策略
 */
static int cmd_net_policy_list_iter(struct vmm_netswitch_policy *nsp, void *data)
{
    struct cmd_net_list_priv *p = data;

    vmm_cdev_printf(p->cdev, " %-5d %-33s\n", p->num, nsp->name);
    p->num++;

    return VMM_OK;
}

/**
 * @brief 打印已注册网络交换策略列表（`net policy list` 子命令）。
 *
 * @details 先输出由两段 40 字符分隔线夹住的 `Num#`/`Policy` 表头，再调用
 *          vmm_netswitch_policy_iterate() 从链表头部（`start` 为 NULL）遍历
 *          全部策略，每行由 cmd_net_policy_list_iter() 输出，最后补一条
 *          底部分隔线。行号计数器 p 保存在栈上并取地址传给回调，回调在
 *          本函数返回前同步执行完毕，因此无生命周期问题。
 *
 * @param[in] cdev  接收列表文本的虚拟字符设备（输出终端）
 * @param[in] argc  多余的命令行 token 数，当前未使用
 * @param[in] argv  多余命令行 token 数组的起始指针，当前未使用
 *
 * @return 恒为 VMM_OK
 *
 * @note vmm_netswitch_policy_iterate() 的返回值被丢弃，遍历失败时本命令
 *       仍报告成功。属代码现状，本批仅登记不改。
 */
static int cmd_net_policy_list(vmm_char_device_t *cdev, int argc, char **argv)
{
    struct cmd_net_list_priv p = {.num = 0, .cdev = cdev};

    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-5s %-33s\n", "Num#", "Policy");
    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_netswitch_policy_iterate(NULL, &p, cmd_net_policy_list_iter);
    vmm_cdev_printf(cdev, "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 交换机遍历回调：打印单个交换机及其挂接的端口树。
 *
 * @details 首行输出 ` %-5d %-18s %-18s %-35s` 格式的行号、交换机名与策略名，
 *          策略名列固定打印 `-+` 作为树形符号；随后遍历 `nsw->port_list`，
 *          每个端口输出一行、名称前缀为 `+---`；最后打印一条 80 字符的
 *          分隔线。行号在每台交换机之后自增一次。回调在
 *          vmm_netswitch_iterate() 的设备类遍历期间被调用。
 *
 * @param[in]     nsw   当前被遍历到的网络交换机
 * @param[in,out] data  遍历私有数据，实际类型为 `struct cmd_net_list_priv *`
 *
 * @return 恒为 VMM_OK，使遍历继续处理后续交换机
 *
 * @note 遍历 `nsw->port_list` 时未持有 `nsw->port_list_lock`，而内核侧对
 *       该链表的所有增删（vmm_netswitch_port_add() 与端口移除路径）都会取
 *       它的写锁，因此并发挂接/摘除端口可能使本次链表遍历越界；局部变量
 *       `pos` 逐端口自增后从未被读取，是死变量。均属代码现状，本批仅登记不改。
 */
static int cmd_net_switch_list_iter(struct vmm_netswitch *nsw, void *data)
{
    uint32_t                  pos = 0;
    struct vmm_netport       *port;
    struct cmd_net_list_priv *p = data;

    vmm_cdev_printf(p->cdev, " %-5d %-18s %-18s %-35s\n", p->num, nsw->name, nsw->policy->name, "-+");
    list_for_each_entry(port, &nsw->port_list, head)
    {
        vmm_cdev_printf(p->cdev, " %-5s %-18s %-18s  +--- %-29s\n", "", "", "", port->name);
        pos++;
    }
    p->num++;

    vmm_cdev_printf(
        p->cdev, "----------------------------------------"
                 "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief 打印已创建的网络交换机列表（`net switch list` 子命令）。
 *
 * @details 先输出 80 字符宽、由两段分隔线夹住的
 *          `Num#`/`Switch`/`Policy`/`Port List` 表头，再调用
 *          vmm_netswitch_iterate() 从设备类头部（`start` 为 NULL）遍历全部
 *          交换机，每台由 cmd_net_switch_list_iter() 输出其自身行、端口子树
 *          和一条底部分隔线。表头的 Policy 列打印的是创建该交换机时所用的
 *          策略对象名（`nsw->policy->name`），该指针由
 *          vmm_netswitch_alloc() 保证非空。
 *
 * @param[in] cdev  接收列表文本的虚拟字符设备（输出终端）
 * @param[in] argc  多余的命令行 token 数，当前未使用
 * @param[in] argv  多余命令行 token 数组的起始指针，当前未使用
 *
 * @return 恒为 VMM_OK
 *
 * @note 结尾的分隔线只在没有任何交换机（`p.num` 为 0）时才补打：已有
 *       交换机时走 `goto done`，因为其分隔线已由最后一次回调打印。
 *       vmm_netswitch_iterate() 的返回值同样被丢弃。属代码现状，本批仅登记不改。
 */
static int cmd_net_switch_list(vmm_char_device_t *cdev, int argc, char **argv)
{
    struct cmd_net_list_priv p = {.num = 0, .cdev = cdev};

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-5s %-18s %-18s %-35s\n", "Num#", "Switch", "Policy", "Port List");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_netswitch_iterate(NULL, &p, cmd_net_switch_list_iter);

    if (p.num) {
        goto done;
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

done:
    return VMM_OK;
}

/**
 * @brief 按策略名创建交换机（`net switch create <policy> <switch> [...]`）。
 *
 * @details 完全委托 vmm_netswitch_policy_create_switch()：它在全局策略链表
 *          锁保护下按名字匹配策略，命中后调用该策略的 `create` 回调分配
 *          交换机；`argc`/`argv`（即 `<policy>` 与 `<switch>` 之后的剩余
 *          token）原样转发给该回调，内置的 bridge 与 hub 策略并不读取它们。
 *          仅当创建成功时才向 `cdev` 打印确认文本。
 *
 * @param[in] cdev         接收确认文本的虚拟字符设备（输出终端）
 * @param[in] policy_name  策略名，取自 `argv[3]`
 * @param[in] switch_name  新交换机名，取自 `argv[4]`
 * @param[in] argc         附加参数个数（`argc - 5` 的剩余 token 数）
 * @param[in] argv         附加参数数组起始指针（指向 `argv[5]`）
 *
 * @return 创建成功返回 VMM_OK；否则返回 vmm_netswitch_policy_create_switch()
 *         的错误码（策略名为空的参数错误、无同名策略为 VMM_ERR_INVALID，
 *         策略 `create` 回调返回 NULL 为 VMM_ERR_FAIL）
 *
 * @note 创建失败时只把错误码返回给命令管理器，不向 `cdev` 打印任何原因，
 *       因此终端上只会看到用法提示之外的空白输出。属代码现状，本批仅登记不改。
 */
static int cmd_net_switch_create(vmm_char_device_t *cdev, const char *policy_name, const char *switch_name, int argc, char **argv)
{
    int rc;

    rc = vmm_netswitch_policy_create_switch(policy_name, switch_name, argc, argv);

    if (rc) {
        return rc;
    }

    vmm_cdev_printf(cdev, "Created %s switch with %s policy\n", switch_name, policy_name);

    return VMM_OK;
}

/**
 * @brief 按名称销毁交换机（`net switch destroy <switch>`）。
 *
 * @details 先用 vmm_netswitch_find() 在 netswitch 设备类中按名字查找到
 *          交换机对象（未找到时向 `cdev` 打印失败文本），再调用
 *          vmm_netswitch_policy_destroy_switch()；后者在策略链表锁保护下
 *          回调 `nsw->policy->destroy()`（无返回值）完成摘端口与释放，
 *          只要入参合法就恒返回 VMM_OK，随后打印确认文本。
 *
 * @param[in] cdev         接收输出文本的虚拟字符设备（输出终端）
 * @param[in] switch_name  待销毁的交换机名，取自 `argv[3]`
 * @param[in] argc         多余的命令行 token 数，当前未使用
 * @param[in] argv         多余命令行 token 数组的起始指针，当前未使用
 *
 * @return 销毁成功返回 VMM_OK；同名交换机不存在返回 VMM_ERR_INVALID；
 *         其余情况返回 vmm_netswitch_policy_destroy_switch() 的错误码
 *         （仅当 `nsw` 或 `nsw->policy` 为空时为 VMM_ERR_INVALID）
 */
static int cmd_net_switch_destroy(vmm_char_device_t *cdev, const char *switch_name, int argc, char **argv)
{
    int                   rc;
    struct vmm_netswitch *nsw;

    nsw = vmm_netswitch_find(switch_name);

    if (!nsw) {
        vmm_cdev_printf(cdev, "Failed to find %s switch\n", switch_name);
        return VMM_ERR_INVALID;
    }

    rc = vmm_netswitch_policy_destroy_switch(nsw);

    if (rc) {
        return rc;
    }

    vmm_cdev_printf(cdev, "Destroyed %s switch\n", switch_name);

    return VMM_OK;
}

/**
 * @brief 端口遍历回调：打印单个网络端口的名称、所属交换机、链路状态、MAC 与 MTU。
 *
 * @details 依次输出行号与端口名；Switch 列取 `port->nsw->name`，端口尚未挂接
 *          （`port->nsw` 为 NULL）时打印 `--`；Link 列依据 `port->flags` 是否含
 *          VMM_NETPORT_LINK_UP 打印 `UP` 或 `DOWN`；最后用 ethaddr_to_str()
 *          把 6 字节 `port->macaddr` 格式化为 `XX:XX:XX:XX:XX:XX` 连同
 *          `port->mtu` 输出。`hwaddr[20]` 满足该函数至少 18 字节（含结尾
 *          NUL 终止符）的缓冲要求。列宽与 cmd_net_port_list() 的表头一致。
 *
 * @param[in]     port  当前被遍历到的网络端口
 * @param[in,out] data  遍历私有数据，实际类型为 `struct cmd_net_list_priv *`
 *
 * @return 恒为 VMM_OK，使遍历继续处理后续端口
 */
static int cmd_net_port_list_iter(struct vmm_netport *port, void *data)
{
    char                      hwaddr[20];
    struct cmd_net_list_priv *p = data;

    vmm_cdev_printf(p->cdev, " %-5d %-19s", p->num++, port->name);

    if (port->nsw) {
        vmm_cdev_printf(p->cdev, " %-19s", port->nsw->name);
    } else {
        vmm_cdev_printf(p->cdev, " %-19s", "--");
    }

    if (port->flags & VMM_NETPORT_LINK_UP) {
        vmm_cdev_printf(p->cdev, " %-4s", "UP");
    } else {
        vmm_cdev_printf(p->cdev, " %-4s", "DOWN");
    }

    vmm_cdev_printf(p->cdev, " %-22s %-5d\n", ethaddr_to_str(hwaddr, port->macaddr), port->mtu);

    return VMM_OK;
}

/**
 * @brief 打印已注册网络端口列表（`net port list` 子命令）。
 *
 * @details 输出 80 字符宽的表头
 *          `Num#`/`Port`/`Switch`/`Link`/`HW-Address`/`MTU`，调用
 *          vmm_netport_iterate() 从 netport 设备类头部（`start` 为 NULL）
 *          遍历全部端口，每个端口由 cmd_net_port_list_iter() 输出一行，
 *          最后补一条底部分隔线。只读取端口状态，不修改任何配置。
 *
 * @param[in] cdev  接收列表文本的虚拟字符设备（输出终端）
 * @param[in] argc  多余的命令行 token 数，当前未使用
 * @param[in] argv  多余命令行 token 数组的起始指针，当前未使用
 *
 * @return 恒为 VMM_OK
 *
 * @note vmm_netport_iterate() 的返回值被丢弃，遍历失败时仍报告成功。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_net_port_list(vmm_char_device_t *cdev, int argc, char **argv)
{
    struct cmd_net_list_priv p = {.num = 0, .cdev = cdev};

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-5s %-19s %-19s %-4s %-22s %-5s\n", "Num#", "Port", "Switch", "Link", "HW-Address", "MTU");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_netport_iterate(NULL, &p, cmd_net_port_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief `net` 命令入口：解析子命令并分发到对应的处理函数。
 *
 * @details 按 `argv[1]`/`argv[2]`（以及 `switch create`/`switch destroy`
 *          的 `argv[3]`、`argv[4]`）逐段匹配：
 *          `help` 打印用法；`policy list`、`switch list`、`port list` 打印
 *          相应表格；`switch create <policy> <switch>` 创建交换机；
 *          `switch destroy <switch>` 销毁交换机。除 `help` 外的分支都会把
 *          已消费的 token 从参数窗口中剥掉，即以 `argc - N` 和 `&argv[N]`
 *          的形式把剩余 token 传给子函数。每个分支都用 `argc` 下限来保证
 *          被读取的 `argv[k]` 有效（`create` 要求 `argc >= 5`，`destroy`
 *          与三个 `list` 分别要求 `argc >= 4`、`argc >= 3`），因此不会读到
 *          命令管理器未填充的栈槽。
 *
 * @param[in] cdev 接收输出文本的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（`argv[0]` 为 "net"）
 * @param[in] argv 命令行 token 数组
 *
 * @return 子命令执行成功返回 VMM_OK；token 不足或子命令未知时打印用法并
 *         返回 VMM_ERR_FAIL；其余情况透传子命令的错误码
 *
 * @note 命令管理器（vmm_command_manager_execute_cmdstr()）只填充栈上
 *       `char *argv[32]` 的前 `argc` 个槽位且不追加 NULL 哨兵，所以三个
 *       `list` 分支在 `argc` 恰为 3、`create` 分支恰为 5 时传出的
 *       `&argv[3]`、`&argv[5]` 指向未初始化槽位；由于这些接收方（以及
 *       `switch list`/`port list`/`policy list`）从不解引用该指针，仅
 *       vmm_netswitch_policy_create_switch() 在 `argc > 0` 时才检查
 *       `argv` 非空，故当前不会造成越界读。另外首个分支里的
 *       `(argc >= 2)` 在 `argc <= 1` 已提前跳转后恒为真，是冗余判断。
 *       均属代码现状，本批仅登记不改。
 */
static int cmd_net_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc <= 1) {
        goto fail;
    }

    if ((argc >= 2) && (strcmp(argv[1], "help") == 0)) {
        cmd_net_usage(cdev);
        return VMM_OK;
    } else if ((argc >= 3) && (strcmp(argv[1], "policy") == 0) && (strcmp(argv[2], "list") == 0)) {
        return cmd_net_policy_list(cdev, argc - 3, &argv[3]);
    } else if ((argc >= 3) && (strcmp(argv[1], "switch") == 0) && (strcmp(argv[2], "list") == 0)) {
        return cmd_net_switch_list(cdev, argc - 3, &argv[3]);
    } else if ((argc >= 5) && (strcmp(argv[1], "switch") == 0) && (strcmp(argv[2], "create") == 0)) {
        return cmd_net_switch_create(cdev, argv[3], argv[4], argc - 5, &argv[5]);
    } else if ((argc >= 4) && (strcmp(argv[1], "switch") == 0) && (strcmp(argv[2], "destroy") == 0)) {
        return cmd_net_switch_destroy(cdev, argv[3], argc - 4, &argv[4]);
    } else if ((argc >= 3) && (strcmp(argv[1], "port") == 0) && (strcmp(argv[2], "list") == 0)) {
        return cmd_net_port_list(cdev, argc - 3, &argv[3]);
    }

fail:
    cmd_net_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief 注册到命令管理器的 `net` 命令描述符 */
static vmm_command_t cmd_net = {
    .name  = "net",
    .desc  = "network commands",
    .usage = cmd_net_usage,
    .exec  = cmd_net_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `net` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_net_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_net);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_net_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_net);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
