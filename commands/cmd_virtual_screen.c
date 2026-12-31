/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cmd_virtual_screen.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief `virtual_screen` 命令（把客户机显示输出到宿主机帧缓冲）的实现
 *
 * @details 向命令管理器注册 `virtual_screen` 命令，子命令为 `help`、
 * `device_list <guest_name>`、`hard_bind <guest_name> [<fb_name>]
 * [<virtual_display_name>] [<vkeyboard_name>] [<vmouse_name>]`、
 * `soft_bind <guest_name> [<refresh_rate>] [<fb_name>]
 * [<virtual_display_name>] [<vkeyboard_name>] [<vmouse_name>]`、
 * `unbind [<fb_name>]`。
 * 绑定动作由 `libs/virtual_screen.h` 的 `virtual_screen_hard_bind()`/
 * `virtual_screen_soft_bind()`（均转发到 `virtual_screen_bind()`）完成，
 * 解绑走 `virtual_screen_unbind()`；设备枚举使用
 * `vmm_virtual_display_iterate()`、`vmm_vkeyboard_iterate()`、
 * `vmm_vmouse_iterate()` 与 `vmm_virtual_display_find()`、
 * `vmm_vkeyboard_find()`、`vmm_vmouse_find()`，帧缓冲由 `fb_find()` 按名查找，
 * 客户机由 `vmm_manager_guest_find()` 查找。未显式给出设备名时，按"设备名前缀
 * 与客户机名相同"的命名约定自动挑选该客户机的第一个虚拟显示/键盘/鼠标。
 */

#include <libs/stringlib.h>
#include <libs/virtual_screen.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command virtual_screen"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_virtual_screen_init
#define MODULE_EXIT      cmd_virtual_screen_exit

/**
 * @brief 输出 `virtual_screen` 命令的用法帮助
 *
 * @details 打印 5 条用法示例：`help`、`device_list <guest_name>`、
 * `hard_bind <guest_name> [<fb_name>] [<virtual_display_name>]
 * [<vkeyboard_name>] [<vmouse_name>]`、`soft_bind <guest_name>
 * [<refresh_rate>] [<fb_name>] [<virtual_display_name>] [<vkeyboard_name>]
 * [<vmouse_name>]`、`unbind [<fb_name>]`。注意 `soft_bind` 的第 4 个参数是
 * 刷新率，而 `hard_bind` 同一位置是帧缓冲名（硬绑不使用刷新率）。该函数同时
 * 被 `cmd_virtual_screen_exec()` 在参数不符时复用，并作为命令描述符的
 * `usage` 回调。
 *
 * @param[in] cdev 接收帮助文本的字符设备（终端）
 */
static void cmd_virtual_screen_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   virtual_screen help\n");
    vmm_cdev_printf(cdev, "   virtual_screen device_list <guest_name>\n");
    vmm_cdev_printf(
        cdev, "   virtual_screen hard_bind <guest_name> "
              "[<fb_name>] [<virtual_display_name>] "
              "[<vkeyboard_name>] [<vmouse_name>]\n");
    vmm_cdev_printf(
        cdev, "   virtual_screen soft_bind <guest_name> "
              "[<refresh_rate>] [<fb_name>] [<virtual_display_name>] "
              "[<vkeyboard_name>] [<vmouse_name>]\n");
    vmm_cdev_printf(cdev, "   virtual_screen unbind [<fb_name>]\n");
}

/** @brief 虚拟屏幕设备枚举/挑选的共享遍历上下文 */
struct virtual_screen_iter {
    bool                        found;  /**< 是否已匹配到至少一个属于该客户机的设备 */
    bool                        print;  /**< 是否打印设备名（TRUE 为列表输出，FALSE 为静默挑选） */
    vmm_char_device_t          *cdev;   /**< 打印输出到的虚拟字符设备 */
    struct vmm_guest           *guest;  /**< 目标客户机，其名称用作设备名前缀匹配 */
    struct vmm_virtual_display *vdis;   /**< 匹配到的第一个虚拟显示（供自动挑选绑定） */
    struct vmm_vkeyboard       *vkbd;   /**< 匹配到的第一个虚拟键盘 */
    struct vmm_vmouse          *vmou;   /**< 匹配到的第一个虚拟鼠标 */
};

/**
 * @brief 虚拟显示遍历回调：打印或挑选属于某客户机的虚拟显示
 *
 * @details 用 `strncmp(vdis->name, iter->guest->name,
 * strlen(iter->guest->name))` 做前缀匹配，即设备名以客户机名开头才算属于该
 * 客户机。`iter->print` 为真时按列表输出：第一条匹配项前缀打印
 * ` (default)`，其余打印等宽空格，随后输出设备名；`iter->vdis` 为空时记录当前
 * 设备（即保留最先匹配到的一个，供未指定设备名时的自动绑定使用），并把
 * `iter->found` 置真。
 *
 * @param[in] vdis 当前被遍历的虚拟显示
 * @param[in] data 指向 `struct virtual_screen_iter` 的遍历上下文
 * @return 恒返回 VMM_OK，即使已找到匹配项也继续遍历完整链表
 *
 * @note 回调执行期间 `vmm_virtual_display_iterate()` 持有
 * `vdctrl.vdis_list_lock` 互斥锁且不取引用，故只能打印或记录指针，不得阻塞
 * 或销毁设备。
 */
static int cmd_virtual_screen_virtual_display_iter(struct vmm_virtual_display *vdis, void *data)
{
    struct virtual_screen_iter *iter = data;

    if (!strncmp(vdis->name, iter->guest->name, strlen(iter->guest->name))) {
        if (iter->print) {
            if (!iter->found) {
                vmm_cdev_printf(iter->cdev, " (default)");
            } else {
                vmm_cdev_printf(iter->cdev, "          ");
            }

            vmm_cdev_printf(iter->cdev, " %s\n", vdis->name);
        }

        if (!iter->vdis) {
            iter->vdis = vdis;
        }

        iter->found = TRUE;
    }

    return VMM_OK;
}

/**
 * @brief 虚拟键盘遍历回调：打印或挑选属于某客户机的虚拟键盘
 *
 * @details 与 `cmd_virtual_screen_virtual_display_iter()` 同样的处理方式：
 * 设备名以客户机名为前缀才算匹配；`iter->print` 为真时输出设备名，首条匹配项
 * 额外带 ` (default)` 标记；`iter->vkbd` 为空时记录当前键盘（保留最先匹配的
 * 一个），并置 `iter->found`。
 *
 * @param[in] vkbd 当前被遍历的虚拟键盘
 * @param[in] data 指向 `struct virtual_screen_iter` 的遍历上下文
 * @return 恒返回 VMM_OK，不中断遍历
 *
 * @note 回调执行期间 `vmm_vkeyboard_iterate()` 持有 `victrl.vkbd_list_lock`
 * 互斥锁且不取引用，故只能打印或记录指针。
 */
static int cmd_virtual_screen_vkeyboard_iter(struct vmm_vkeyboard *vkbd, void *data)
{
    struct virtual_screen_iter *iter = data;

    if (!strncmp(vkbd->name, iter->guest->name, strlen(iter->guest->name))) {
        if (iter->print) {
            if (!iter->found) {
                vmm_cdev_printf(iter->cdev, " (default)");
            } else {
                vmm_cdev_printf(iter->cdev, "          ");
            }

            vmm_cdev_printf(iter->cdev, " %s\n", vkbd->name);
        }

        if (!iter->vkbd) {
            iter->vkbd = vkbd;
        }

        iter->found = TRUE;
    }

    return VMM_OK;
}

/**
 * @brief 虚拟鼠标遍历回调：打印或挑选属于某客户机的虚拟鼠标
 *
 * @details 与 `cmd_virtual_screen_virtual_display_iter()` 同样的处理方式：
 * 设备名以客户机名为前缀才算匹配；`iter->print` 为真时输出设备名，首条匹配项
 * 额外带 ` (default)` 标记；`iter->vmou` 为空时记录当前鼠标（保留最先匹配的
 * 一个），并置 `iter->found`。
 *
 * @param[in] vmou 当前被遍历的虚拟鼠标
 * @param[in] data 指向 `struct virtual_screen_iter` 的遍历上下文
 * @return 恒返回 VMM_OK，不中断遍历
 *
 * @note 回调执行期间 `vmm_vmouse_iterate()` 持有 `victrl.vmou_list_lock`
 * 互斥锁且不取引用，故只能打印或记录指针。
 */
static int cmd_virtual_screen_vmouse_iter(struct vmm_vmouse *vmou, void *data)
{
    struct virtual_screen_iter *iter = data;

    if (!strncmp(vmou->name, iter->guest->name, strlen(iter->guest->name))) {
        if (iter->print) {
            if (!iter->found) {
                vmm_cdev_printf(iter->cdev, " (default)");
            } else {
                vmm_cdev_printf(iter->cdev, "          ");
            }

            vmm_cdev_printf(iter->cdev, " %s\n", vmou->name);
        }

        if (!iter->vmou) {
            iter->vmou = vmou;
        }

        iter->found = TRUE;
    }

    return VMM_OK;
}

/**
 * @brief 列出指定客户机可用的虚拟显示、虚拟键盘与虚拟鼠标
 *
 * @details 对应 `virtual_screen device_list <guest_name>`。先用
 * `vmm_manager_guest_find()` 在客户机数组中按名查找（跳过空闲槽位，返回静态
 * 数组中的指针，不持锁也不取引用），找不到打印错误并失败。随后分三段输出，每段
 * 都把 `iter` 重新置为 `print = TRUE`、`found = FALSE`、三个设备指针清空，再
 * 分别调用 `vmm_virtual_display_iterate()`、`vmm_vkeyboard_iterate()`、
 * `vmm_vmouse_iterate()`（`start` 均为 NULL，即全量遍历），由对应回调按"设备名
 * 前缀等于客户机名"筛选打印，段末补一个空行。三个 iterate 的返回值均未检查。
 *
 * @param[in] cdev       接收列表输出的字符设备（终端）
 * @param[in] guest_name 客户机名称
 * @return 成功返回 VMM_OK；客户机不存在打印错误并返回 VMM_ERR_NOTAVAIL
 */
static int cmd_virtual_screen_device_list(vmm_char_device_t *cdev, const char *guest_name)
{
    struct vmm_guest          *guest = NULL;
    struct virtual_screen_iter iter;

    guest = vmm_manager_guest_find(guest_name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest %s\n", guest_name);
        return VMM_ERR_NOTAVAIL;
    }

    vmm_cdev_printf(cdev, "Virtual Display List\n");
    iter.found = FALSE;
    iter.print = TRUE;
    iter.cdev  = cdev;
    iter.guest = guest;
    iter.vdis  = NULL;
    iter.vkbd  = NULL;
    iter.vmou  = NULL;
    vmm_virtual_display_iterate(NULL, &iter, cmd_virtual_screen_virtual_display_iter);
    vmm_cdev_printf(cdev, "\n");

    vmm_cdev_printf(cdev, "Virtual Keyboard List\n");
    iter.found = FALSE;
    iter.print = TRUE;
    iter.cdev  = cdev;
    iter.guest = guest;
    iter.vdis  = NULL;
    iter.vkbd  = NULL;
    iter.vmou  = NULL;
    vmm_vkeyboard_iterate(NULL, &iter, cmd_virtual_screen_vkeyboard_iter);
    vmm_cdev_printf(cdev, "\n");

    vmm_cdev_printf(cdev, "Virtual Mouse List\n");
    iter.found = FALSE;
    iter.print = TRUE;
    iter.cdev  = cdev;
    iter.guest = guest;
    iter.vdis  = NULL;
    iter.vkbd  = NULL;
    iter.vmou  = NULL;
    vmm_vmouse_iterate(NULL, &iter, cmd_virtual_screen_vmouse_iter);
    vmm_cdev_printf(cdev, "\n");

    return VMM_OK;
}

/**
 * @brief 把某客户机的虚拟屏幕绑定到宿主机帧缓冲
 *
 * @details 供 `hard_bind`（`is_hard` 为真）与 `soft_bind`（`is_hard` 为假）
 * 两个子命令共用，各设备名参数均可为 NULL 表示按默认规则挑选：
 * - `vmm_manager_guest_find()` 查客户机，失败返回 VMM_ERR_NOTAVAIL；
 * - 刷新率：`refresh_rate` 非空时用 `strtoul(..., NULL, 10)` 按十进制解析并
 *   截断为 `uint32_t`，为空时取 `VSCREEN_REFRESH_RATE_GOOD`（25）；随后要求
 *   落在 [`VSCREEN_REFRESH_RATE_MIN`(10), `VSCREEN_REFRESH_RATE_MAX`(100)]
 *   闭区间内，否则打印范围提示并返回 VMM_ERR_INVALID；
 * - 帧缓冲：`fb_name` 非空按名 `fb_find()`，为空则固定取 `fb0`；找不到返回
 *   VMM_ERR_NOTAVAIL；
 * - 虚拟显示：给了 `virtual_display_name` 用 `vmm_virtual_display_find()`
 *   精确查找，否则以 `print = FALSE` 静默遍历，取第一个"名以客户机名为前缀"
 *   的虚拟显示；两者都拿不到时返回 VMM_ERR_NOTAVAIL（错误文本会区分是否显式
 *   指定了名称）；
 * - 虚拟键盘/虚拟鼠标：同上，但只有在**显式给出名称**却查不到时才报错，未给
 *   名称且遍历不到时以 NULL 继续（后续打印 `---`，绑定时不注入该类输入）；
 * - 退出组合键固定为 `ekey[] = {KEY_ESC, KEY_X, KEY_Q}`（Linux 输入事件键码），
 *   三个键同时按下即解除绑定；
 * - 打印绑定摘要（客户机名、软绑时打印刷新率、`ESC+X+Q`、帧缓冲/虚拟显示/键盘
 *   /鼠标名），最后调用 `virtual_screen_hard_bind()`（内部固定使用
 *   `VSCREEN_REFRESH_RATE_MIN`）或 `virtual_screen_soft_bind()`。
 *
 * 两者都转发到 `virtual_screen_bind()`：该接口要求在孤儿/线程上下文调用，校验
 * 帧缓冲视觉必须是 `FB_VISUAL_TRUECOLOR`，若该帧缓冲已被绑定返回
 * `VMM_ERR_ALREADY`，成功则为该帧缓冲创建并启动名为
 * `virtual_screen/<fb 名>` 的刷屏线程。
 *
 * @param[in] cdev                   接收输出文本的字符设备（终端）
 * @param[in] is_hard                为真时执行硬件辅助绑定，为假时执行软件模拟绑定
 * @param[in] guest_name             客户机名称
 * @param[in] refresh_rate           刷新率字符串（仅软绑使用，硬绑由调用方传 NULL）
 * @param[in] fb_name                帧缓冲名称，NULL 表示默认取 `fb0`
 * @param[in] virtual_display_name   虚拟显示名称，NULL 表示按客户机名自动挑选
 * @param[in] vkeyboard_name         虚拟键盘名称，NULL 表示自动挑选（可为空）
 * @param[in] vmouse_name            虚拟鼠标名称，NULL 表示自动挑选（可为空）
 * @return 成功返回 VMM_OK；各步失败返回 VMM_ERR_NOTAVAIL（设备/客户机缺失）、
 *         VMM_ERR_INVALID（刷新率越界）或 `virtual_screen_bind()` 透传的错误码
 *
 * @note 查找帧缓冲失败时错误文本用 `%s` 打印 `fb_name`；未显式指定名称时
 * `fb_name` 为 NULL，`core/vmm_stdio.c` 会把 `%s` 的空指针显示为 `(null)`，
 * 因此提示不会显示实际尝试的默认名 `fb0`。属代码现状，本批为纯注释批次，
 * 未修改该代码。
 * @note `vmm_manager_guest_find()`、`fb_find()`、`vmm_virtual_display_find()`、
 * `vmm_vkeyboard_find()`、`vmm_vmouse_find()` 都只在各自锁内做一次匹配，返回
 * 时既不持锁也不取引用；绑定成功后由 `virtual_screen` 上下文通过其注册的
 * 虚拟显示/虚拟输入通知回调处理这些设备被销毁的情况。
 */
static int cmd_virtual_screen_bind(
    vmm_char_device_t *cdev, bool is_hard, const char *guest_name, const char *refresh_rate, const char *fb_name, const char *virtual_display_name,
    const char *vkeyboard_name, const char *vmouse_name)
{
    int                         rc;
    uint32_t                    rate, ekey[3];
    struct frame_buffer_info   *info;
    struct vmm_guest           *guest = NULL;
    struct vmm_virtual_display *vdis  = NULL;
    struct vmm_vkeyboard       *vkbd  = NULL;
    struct vmm_vmouse          *vmou  = NULL;
    struct virtual_screen_iter  iter;

    guest = vmm_manager_guest_find(guest_name);

    if (!guest) {
        vmm_cdev_printf(cdev, "Failed to find guest %s\n", guest_name);
        return VMM_ERR_NOTAVAIL;
    }

    if (refresh_rate) {
        rate = (uint32_t)strtoul(refresh_rate, NULL, 10);
    } else {
        rate = VSCREEN_REFRESH_RATE_GOOD;
    }

    if ((rate < VSCREEN_REFRESH_RATE_MIN) || (VSCREEN_REFRESH_RATE_MAX < rate)) {
        vmm_cdev_printf(cdev, "Invalid refresh rate %d\n", rate);
        vmm_cdev_printf(
            cdev,
            "Refresh rate should be "
            "between %d and %d\n",
            VSCREEN_REFRESH_RATE_MIN, VSCREEN_REFRESH_RATE_MAX);
        return VMM_ERR_INVALID;
    }

    if (fb_name) {
        info = fb_find(fb_name);
    } else {
        info = fb_find("fb0");
    }

    if (!info) {
        vmm_cdev_printf(cdev, "Failed to find frame_buffer_info %s\n", fb_name);
        return VMM_ERR_NOTAVAIL;
    }

    if (virtual_display_name) {
        vdis = vmm_virtual_display_find(virtual_display_name);
    } else {
        iter.found = FALSE;
        iter.print = FALSE;
        iter.cdev  = cdev;
        iter.guest = guest;
        iter.vdis  = NULL;
        iter.vkbd  = NULL;
        iter.vmou  = NULL;
        vmm_virtual_display_iterate(NULL, &iter, cmd_virtual_screen_virtual_display_iter);
        vdis = (iter.found) ? iter.vdis : NULL;
    }

    if (!vdis) {
        vmm_cdev_printf(
            cdev, "Failed to find virtual display%s %s\n", (virtual_display_name) ? "" : " for guest",
            (virtual_display_name) ? virtual_display_name : guest->name);
        return VMM_ERR_NOTAVAIL;
    }

    if (vkeyboard_name) {
        vkbd = vmm_vkeyboard_find(vkeyboard_name);
    } else {
        iter.found = FALSE;
        iter.print = FALSE;
        iter.cdev  = cdev;
        iter.guest = guest;
        iter.vdis  = NULL;
        iter.vkbd  = NULL;
        iter.vmou  = NULL;
        vmm_vkeyboard_iterate(NULL, &iter, cmd_virtual_screen_vkeyboard_iter);
        vkbd = (iter.found) ? iter.vkbd : NULL;
    }

    if (!vkbd && vkeyboard_name) {
        vmm_cdev_printf(cdev, "Failed to find virtual keyboard %s\n", vkeyboard_name);
        return VMM_ERR_NOTAVAIL;
    }

    if (vmouse_name) {
        vmou = vmm_vmouse_find(vmouse_name);
    } else {
        iter.found = FALSE;
        iter.print = FALSE;
        iter.cdev  = cdev;
        iter.guest = guest;
        iter.vdis  = NULL;
        iter.vkbd  = NULL;
        iter.vmou  = NULL;
        vmm_vmouse_iterate(NULL, &iter, cmd_virtual_screen_vmouse_iter);
        vmou = (iter.found) ? iter.vmou : NULL;
    }

    if (!vmou && vmouse_name) {
        vmm_cdev_printf(cdev, "Failed to find virtual mouse %s\n", vmouse_name);
        return VMM_ERR_NOTAVAIL;
    }

    ekey[0] = KEY_ESC;
    ekey[1] = KEY_X;
    ekey[2] = KEY_Q;

    vmm_cdev_printf(cdev, "Guest name      : %s\n", guest->name);

    if (!is_hard) {
        vmm_cdev_printf(cdev, "Refresh rate    : %d per-second\n", rate);
    }

    vmm_cdev_printf(cdev, "Escape Keys     : ESC+X+Q\n");
    vmm_cdev_printf(cdev, "Frame buffer    : %s\n", info->name);
    vmm_cdev_printf(cdev, "Virtual display : %s\n", vdis->name);
    vmm_cdev_printf(cdev, "Virtual keyboard: %s\n", (vkbd) ? vkbd->name : "---");
    vmm_cdev_printf(cdev, "Virtual mouse   : %s\n", (vmou) ? vmou->name : "---");

    if (is_hard) {
        rc = virtual_screen_hard_bind(ekey[0], ekey[1], ekey[2], info, vdis, vkbd, vmou);
    } else {
        rc = virtual_screen_soft_bind(rate, ekey[0], ekey[1], ekey[2], info, vdis, vkbd, vmou);
    }

    return rc;
}

/**
 * @brief 解除帧缓冲上的虚拟屏幕绑定
 *
 * @details 对应 `virtual_screen unbind [<fb_name>]`。`fb_name` 为空时固定取
 * `fb0`，用 `fb_find()` 查找帧缓冲，找不到时打印
 * `Failed to find frame_buffer_info`（不带名称）并返回 VMM_ERR_NODEV。随后调用
 * `virtual_screen_unbind(info)`：在虚拟屏幕上下文链表中查找该帧缓冲，未绑定过
 * 则返回 VMM_ERR_NOTAVAIL，否则向虚拟屏幕线程投递 `VSCREEN_WORK_EXIT` 工作并
 * 返回 VMM_OK。
 *
 * @param[in] cdev    接收错误文本的字符设备（终端）
 * @param[in] fb_name 帧缓冲名称，NULL 表示默认取 `fb0`
 * @return 成功返回 VMM_OK；帧缓冲不存在返回 VMM_ERR_NODEV；该帧缓冲上没有
 *         虚拟屏幕绑定返回 VMM_ERR_NOTAVAIL
 *
 * @note 解除绑定是异步的：命令返回 VMM_OK 只表示退出工作已入队，刷屏线程
 * 尚未真正释放帧缓冲。
 */
static int cmd_virtual_screen_unbind(vmm_char_device_t *cdev, const char *fb_name)
{
    struct frame_buffer_info *info;

    if (fb_name) {
        info = fb_find(fb_name);
    } else {
        info = fb_find("fb0");
    }

    if (!info) {
        vmm_cdev_printf(cdev, "Failed to find frame_buffer_info\n");
        return VMM_ERR_NODEV;
    }

    return virtual_screen_unbind(info);
}

/**
 * @brief `virtual_screen` 命令的分发入口
 *
 * @details `argv[0]` 是命令名 `virtual_screen`，`argv[1]` 是子命令。分发规则
 * （`argc < 2` 直接跳到末尾的用法打印并失败）：
 * - `help`：打印用法，返回 VMM_OK；
 * - `device_list <guest_name>`：要求 `argc == 3`，否则不匹配；
 * - `soft_bind <guest_name> [<refresh_rate>] [<fb_name>]
 *   [<virtual_display_name>] [<vkeyboard_name>] [<vmouse_name>]`：要求
 *   `argc > 2`，`argv[2]` 为客户机名，`argv[3]`..`argv[7]` 依次作为刷新率、
 *   帧缓冲名、虚拟显示名、虚拟键盘名、虚拟鼠标名，超出实际参数个数的位置传
 *   NULL 表示用默认值/自动挑选；
 * - `hard_bind <guest_name> [<fb_name>] [<virtual_display_name>]
 *   [<vkeyboard_name>] [<vmouse_name>]`：要求 `argc > 2`，刷新率参数固定传
 *   NULL，`argv[3]`..`argv[6]` 依次是帧缓冲名、虚拟显示名、虚拟键盘名、
 *   虚拟鼠标名；
 * - `unbind [<fb_name>]`：要求 `argc <= 3`，仅在 `argc == 3` 时取 `argv[2]`
 *   作帧缓冲名，否则传 NULL（默认 `fb0`）；`unbind <fb> <多余参数>` 不匹配；
 * - 其余情况落到 `cmd_virtual_screen_fail` 标签：打印用法并失败。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 透传各子命令处理函数的返回值；用法不符返回 VMM_ERR_FAIL
 */
static int cmd_virtual_screen_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc < 2) {
        goto cmd_virtual_screen_fail;
    }

    if (strcmp(argv[1], "help") == 0) {
        cmd_virtual_screen_usage(cdev);
        return VMM_OK;
    } else if ((strcmp(argv[1], "device_list") == 0) && (argc == 3)) {
        return cmd_virtual_screen_device_list(cdev, argv[2]);
    } else if ((strcmp(argv[1], "soft_bind") == 0) && (argc > 2)) {
        return cmd_virtual_screen_bind(
            cdev, FALSE, argv[2], (argc > 3) ? argv[3] : NULL, (argc > 4) ? argv[4] : NULL, (argc > 5) ? argv[5] : NULL, (argc > 6) ? argv[6] : NULL,
            (argc > 7) ? argv[7] : NULL);
    } else if ((strcmp(argv[1], "hard_bind") == 0) && (argc > 2)) {
        return cmd_virtual_screen_bind(
            cdev, TRUE, argv[2], NULL, (argc > 3) ? argv[3] : NULL, (argc > 4) ? argv[4] : NULL, (argc > 5) ? argv[5] : NULL,
            (argc > 6) ? argv[6] : NULL);
    } else if ((strcmp(argv[1], "unbind") == 0) && (argc <= 3)) {
        return cmd_virtual_screen_unbind(cdev, (argc == 3) ? argv[2] : NULL);
    }

cmd_virtual_screen_fail:
    cmd_virtual_screen_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `virtual_screen` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_virtual_screen = {
    .name  = "virtual_screen",                     /**< 命令名称 */
    .desc  = "virtual screen commands",            /**< 命令描述：虚拟屏幕命令 */
    .usage = cmd_virtual_screen_usage,             /**< 用法输出回调 */
    .exec  = cmd_virtual_screen_exec,              /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `virtual_screen` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_virtual_screen_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_virtual_screen);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_virtual_screen_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_virtual_screen);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
