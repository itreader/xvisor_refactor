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
 * @file cmd_virtual_input.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief `virtual_input` 命令（虚拟输入设备）的实现
 *
 * @details 向命令管理器注册 `virtual_input` 命令，用于查看客户机（guest）的
 * 虚拟键盘/虚拟鼠标并向其注入事件，子命令包括 `help`、`keyboards`、
 * `mouses`、`keyboard_event <vkeyboard_name> <keycode>...`、
 * `mouse_event <vmouse_name> <dx> <dy> <dz> <left|right|middle|none>`。
 * 设备枚举与事件注入走 `core/vio/vmm_virtual_input.c` 提供的虚函数接口
 * `vmm_vkeyboard_find()`/`vmm_vkeyboard_iterate()`/`vmm_vkeyboard_event()`
 * 与 `vmm_vmouse_find()`/`vmm_vmouse_iterate()`/`vmm_vmouse_event()`；
 * 键码位定义与 `vmm_vkeycode2vkey()` 来自 `vio/vmm_keymaps.h`。
 */

#include <libs/stringlib.h>
#include <vio/vmm_keymaps.h>
#include <vio/vmm_virtual_input.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command virtual_input"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_virtual_input_init
#define MODULE_EXIT      cmd_virtual_input_exit

/**
 * @brief 输出 `virtual_input` 命令的用法帮助
 *
 * @details 打印 5 条用法示例：`help`、`keyboards`、
 * `keyboard_event <vkeyboard_name> <keycode>`、`mouses`、
 * `mouse_event <vmouse_name> <dx> <dy> <dz> <left|right|middle|none>`。
 * 该函数同时被 `cmd_virtual_input_exec()` 在参数不符时复用，并作为命令
 * 描述符的 `usage` 回调。
 *
 * @param[in] cdev 接收帮助文本的字符设备（终端）
 */
static void cmd_virtual_input_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   virtual_input help\n");
    vmm_cdev_printf(cdev, "   virtual_input keyboards\n");
    vmm_cdev_printf(
        cdev, "   virtual_input keyboard_event <vkeyboard_name> "
              "<keycode>\n");
    vmm_cdev_printf(cdev, "   virtual_input mouses\n");
    vmm_cdev_printf(
        cdev, "   virtual_input mouse_event <vmouse_name> "
              "<dx> <dy> <dz> <left|right|middle|none>\n");
}

/**
 * @brief 虚拟键盘列表遍历的行回调
 *
 * @details 供 `vmm_vkeyboard_iterate()` 使用，把 `data` 还原为输出字符设备。
 * 先调用 `vmm_vkeyboard_get_ledstate()`（在 `ledstate_lock` 自旋锁保护下读取
 * `vk->ledstate`）取指示灯位图，再按位判断 `VMM_NUM_LOCK_LED`（bit1）、
 * `VMM_CAPS_LOCK_LED`（bit2）、`VMM_SCROLL_LOCK_LED`（bit0）并映射成
 * `ON`/`OFF` 文本，最后按 "名称 / NumLock / CapsLock / ScrollLock" 打印一行。
 *
 * @param[in] vk   当前被迭代的虚拟键盘
 * @param[in] data 调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK，即不中断迭代
 *
 * @note 回调执行期间 `vmm_vkeyboard_iterate()` 持有
 * `victrl.vkbd_list_lock` 互斥锁，且不取键盘引用，故回调只能做打印，不得
 * 阻塞或销毁键盘设备。
 */
static int cmd_virtual_input_keyboards_iter(struct vmm_vkeyboard *vk, void *data)
{
    int                ledstate;
    const char        *num_lock, *caps_lock, *scroll_lock;
    vmm_char_device_t *cdev = data;

    ledstate                = vmm_vkeyboard_get_ledstate(vk);

    if (ledstate & VMM_NUM_LOCK_LED) {
        num_lock = "ON";
    } else {
        num_lock = "OFF";
    }

    if (ledstate & VMM_CAPS_LOCK_LED) {
        caps_lock = "ON";
    } else {
        caps_lock = "OFF";
    }

    if (ledstate & VMM_SCROLL_LOCK_LED) {
        scroll_lock = "ON";
    } else {
        scroll_lock = "OFF";
    }

    vmm_cdev_printf(cdev, " %-45s %-10s %-10s %-10s\n", vk->name, num_lock, caps_lock, scroll_lock);

    return VMM_OK;
}

/**
 * @brief 打印全部虚拟键盘及其指示灯状态表格
 *
 * @details 对应 `virtual_input keyboards`。先输出表头分隔线、表头
 * （Name / NumLock / CapsLock / ScrollLock）与分隔线，再以 `start` 为 NULL
 * 调用 `vmm_vkeyboard_iterate()` 遍历核心层虚拟键盘链表，逐行交给
 * `cmd_virtual_input_keyboards_iter()` 打印，最后输出表尾分隔线。
 * `vmm_vkeyboard_iterate()` 的返回值未检查。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 * @return 恒返回 VMM_OK
 */
static int cmd_virtual_input_keyboards(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-45s %-10s %-10s %-10s\n", "Name", "NumLock", "CapsLock", "ScrollLock");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_vkeyboard_iterate(NULL, cdev, cmd_virtual_input_keyboards_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    return VMM_OK;
}

/**
 * @brief 向虚拟键盘注入一次按键事件（可多个键码组成组合键）
 *
 * @details 对应 `virtual_input keyboard_event <vkeyboard_name> <keycode>...`，
 * 此处 `keyv[0]`..`keyv[keyc - 1]` 是键码字符串。先用 `vmm_vkeyboard_find()`
 * 按名查找（在 `victrl.vkbd_list_lock` 互斥锁内比对名字，返回时不持锁也不取
 * 引用），找不到即失败。随后：
 * - 按下阶段按 `keyv` 正序遍历：每个键码用 `strtoul(keyv[k], NULL, 0)` 解析
 *   （基数 0，即自动识别 `0x` 前缀十六进制、前导 0 八进制、其余十进制，非法
 *   字符与溢出均不检查）；若置有 `SCANCODE_GREY`（bit7，扩展键）则先单独发送
 *   `SCANCODE_EMUL0`（0xE0）前缀事件（第三参数传 -1），再发送
 *   `vmm_vkeyboard_event(vk, keycode & SCANCODE_KEYCODEMASK,
 *   vmm_vkeycode2vkey(keycode))`，bit7 被掩掉表示"按下"；
 * - 释放阶段按 `keyv` 逆序遍历（后按的先松），同样按需发送 0xE0 前缀，然后以
 *   `keycode | SCANCODE_UP` 发送"释放"事件（`SCANCODE_UP` 与
 *   `SCANCODE_GREY` 共用 bit7，接收方据此判定抬起）。
 *
 * 事件最终由键盘创建时注册的 `kbd_event` 回调送入客户机（如 PS/2 扫描码队列
 * 或 virtio-input 事件队列）。
 *
 * @param[in] cdev            接收错误文本的字符设备（终端）
 * @param[in] vkeyboard_name  虚拟键盘名称
 * @param[in] keyc            键码参数个数（调用方保证 ≥ 1）
 * @param[in] keyv            键码字符串数组
 * @return 成功返回 VMM_OK；键盘不存在打印错误并返回 VMM_ERR_NODEV
 *
 * @note `vmm_vkeyboard_event()` 的返回值被忽略：若该虚拟键盘创建时未注册
 * `kbd_event` 回调，核心层返回 `VMM_ERR_INVALID` 而命令仍返回 VMM_OK，注入的
 * 事件被静默丢弃。属代码现状，本批为纯注释批次，未修改该代码。
 * @note 键码未在 `vmm_vkey_defs[]` 中命中时 `vmm_vkeycode2vkey()` 返回
 * `VMM_VKEY_MAX`，仍会原样传给回调；当前 PS/2 模拟与 virtio-input 两个消费者
 * 都只使用扫描码而不使用 VKEY 索引。
 */
static int cmd_virtual_input_keyboard_event(vmm_char_device_t *cdev, const char *vkeyboard_name, int keyc, char **keyv)
{
    int                   k;
    uint64_t              keycode;
    struct vmm_vkeyboard *vk = vmm_vkeyboard_find(vkeyboard_name);

    if (!vk) {
        vmm_cdev_printf(cdev, "Error: virtual keyboard %s not found\n", vkeyboard_name);
        return VMM_ERR_NODEV;
    }

    /* Press the Keys (or Key Down) */
    for (k = 0; k < keyc; k++) {
        keycode = strtoul(keyv[k], NULL, 0);

        if (keycode & SCANCODE_GREY) {
            vmm_vkeyboard_event(vk, SCANCODE_EMUL0, -1);
        }

        vmm_vkeyboard_event(vk, keycode & SCANCODE_KEYCODEMASK, vmm_vkeycode2vkey(keycode));
    }

    /* Release the Keys (or Key Up) */
    for (k = keyc - 1; 0 <= k; k--) {
        keycode = strtoul(keyv[k], NULL, 0);

        if (keycode & SCANCODE_GREY) {
            vmm_vkeyboard_event(vk, SCANCODE_EMUL0, -1);
        }

        vmm_vkeyboard_event(vk, keycode | SCANCODE_UP, vmm_vkeycode2vkey(keycode));
    }

    return VMM_OK;
}

/**
 * @brief 向虚拟鼠标注入一次移动/按键事件
 *
 * @details 对应 `virtual_input mouse_event <vmouse_name> <dx> <dy> <dz>
 * <left|right|middle|none>`。先用 `vmm_vmouse_find()` 按名查找虚拟鼠标，
 * 找不到即失败。三个位移参数用 `atoi()` 按十进制解析（可带负号，非数字串返回
 * 0，无法区分"0"与非法输入）；`button` 只识别 `left`、`middle`、`right` 三种
 * 字面量并置位 `VMM_MOUSE_LBUTTON`（0x01）、`VMM_MOUSE_MBUTTON`（0x04）、
 * `VMM_MOUSE_RBUTTON`（0x02），`none` 或其它拼写都得到按键位图 0（即全部松开），
 * 且一次只能表达一个键按下。最后调用 `vmm_vmouse_event()`：绝对模式下把
 * `abs_x`/`abs_y`/`abs_z` 直接写为 dx/dy/dz（参考范围取 0x7fff），相对模式则
 * 把位移累加到 `abs_*` 上并以 `graphics_width - 1`、`graphics_height - 1`
 * 为参考范围，再按 `graphics_rotation`（0/90/180/270）对坐标做旋转后交给
 * 鼠标创建时注册的 `mouse_event` 回调送入客户机。
 *
 * @param[in] cdev        接收错误文本的字符设备（终端）
 * @param[in] vmouse_name 虚拟鼠标名称
 * @param[in] dxstr       X 位移或 X 绝对坐标的字符串
 * @param[in] dystr       Y 位移或 Y 绝对坐标的字符串
 * @param[in] dzstr       Z（滚轮）位移或 Z 值的字符串
 * @param[in] button      按键名称：`left`、`middle`、`right` 或 `none`
 * @return 成功返回 VMM_OK；鼠标不存在打印错误并返回 VMM_ERR_NODEV
 *
 * @note 鼠标未注册 `mouse_event` 回调时 `vmm_vmouse_event()` 直接返回
 * VMM_OK，事件被静默丢弃，命令同样报告成功。
 */
static int cmd_virtual_input_mouse_event(
    vmm_char_device_t *cdev, const char *vmouse_name, const char *dxstr, const char *dystr, const char *dzstr, const char *button)
{
    int                dx, dy, dz, buttons_state;
    struct vmm_vmouse *vm = vmm_vmouse_find(vmouse_name);

    if (!vm) {
        vmm_cdev_printf(cdev, "Error: virtual mouse %s not found\n", vmouse_name);
        return VMM_ERR_NODEV;
    }

    /* Determine mouse displacement */
    dx            = atoi(dxstr);
    dy            = atoi(dystr);
    dz            = atoi(dzstr);

    /* Determine button state */
    buttons_state = 0;

    if (strcmp(button, "left") == 0) {
        buttons_state |= VMM_MOUSE_LBUTTON;
    } else if (strcmp(button, "middle") == 0) {
        buttons_state |= VMM_MOUSE_MBUTTON;
    } else if (strcmp(button, "right") == 0) {
        buttons_state |= VMM_MOUSE_RBUTTON;
    }

    /* Trigger mouse event */
    vmm_vmouse_event(vm, dx, dy, dz, buttons_state);

    return VMM_OK;
}

/**
 * @brief 虚拟鼠标列表遍历的行回调
 *
 * @details 供 `vmm_vmouse_iterate()` 使用，把 `data` 还原为输出字符设备。
 * 用 `vmm_vmouse_is_absolute()` 判断该鼠标是否输出绝对坐标（"Yes"/"No"），
 * 再用 `vmm_vmouse_get_graphics_width()`、`vmm_vmouse_get_graphics_height()`、
 * `vmm_vmouse_get_graphics_rotation()` 取相对模式下的坐标参考宽高与旋转角度，
 * 按 "名称 / Absolute / Width / Height / Rotation" 打印一行。三个取值均为
 * `uint32_t`，此处以 `%d` 打印。
 *
 * @param[in] vm   当前被迭代的虚拟鼠标
 * @param[in] data 调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK，即不中断迭代
 *
 * @note 回调执行期间 `vmm_vmouse_iterate()` 持有 `victrl.vmou_list_lock`
 * 互斥锁，且不取鼠标引用，故回调只能做打印，不得阻塞或销毁鼠标设备。
 */
static int cmd_virtual_input_mouses_iter(struct vmm_vmouse *vm, void *data)
{
    uint32_t           gw, gh, gr;
    const char        *is_abs;
    vmm_char_device_t *cdev = data;

    if (vmm_vmouse_is_absolute(vm)) {
        is_abs = "Yes";
    } else {
        is_abs = "No";
    }

    gw = vmm_vmouse_get_graphics_width(vm);
    gh = vmm_vmouse_get_graphics_height(vm);
    gr = vmm_vmouse_get_graphics_rotation(vm);
    vmm_cdev_printf(cdev, " %-45s %-8s %-6d %-7d %-8d\n", vm->name, is_abs, gw, gh, gr);

    return VMM_OK;
}

/**
 * @brief 打印全部虚拟鼠标及其坐标模式表格
 *
 * @details 对应 `virtual_input mouses`。先输出表头分隔线、表头（Name /
 * Absolute / Width / Height / Rotation）与分隔线，再以 `start` 为 NULL 调用
 * `vmm_vmouse_iterate()` 遍历核心层虚拟鼠标链表，逐行交给
 * `cmd_virtual_input_mouses_iter()` 打印，最后输出表尾分隔线。
 * `vmm_vmouse_iterate()` 的返回值未检查。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 * @return 恒返回 VMM_OK
 */
static int cmd_virtual_input_mouses(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-45s %-8s %-6s %-7s %-8s\n", "Name", "Absolute", "Width", "Height", "Rotation");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_vmouse_iterate(NULL, cdev, cmd_virtual_input_mouses_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");

    return VMM_OK;
}

/**
 * @brief `virtual_input` 命令的分发入口
 *
 * @details `argv[0]` 是命令名 `virtual_input`，`argv[1]` 是子命令。分发规则：
 * - `argc == 2` 时接受 `help`（打印用法）、`keyboards`（键盘列表）、
 *   `mouses`（鼠标列表），`help` 直接返回 VMM_OK，后两者透传列表函数的返回值
 *   （当前实现恒为 VMM_OK）；
 * - `argc > 3` 且子命令为 `keyboard_event` 时，以 `argv[2]` 为键盘名、
 *   `argc - 3` 与 `&argv[3]` 为键码数组注入按键（允许多个键码）；只有
 *   `virtual_input keyboard_event <name>`（`argc == 3`，缺键码）时不匹配，
 *   落到用法打印；
 * - `argc > 6` 且子命令为 `mouse_event` 时，取 `argv[2]` 为鼠标名、
 *   `argv[3]`..`argv[6]` 依次为 dx、dy、dz、按键名，多余参数被忽略；
 * - 其它情况（含只输入 `virtual_input`）打印用法并返回 VMM_ERR_FAIL。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 透传各子命令处理函数的返回值；用法不符返回 VMM_ERR_FAIL
 */
static int cmd_virtual_input_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_virtual_input_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "keyboards") == 0) {
            return cmd_virtual_input_keyboards(cdev);
        } else if (strcmp(argv[1], "mouses") == 0) {
            return cmd_virtual_input_mouses(cdev);
        }
    } else if (argc > 2) {
        if ((argc > 3) && strcmp(argv[1], "keyboard_event") == 0) {
            return cmd_virtual_input_keyboard_event(cdev, argv[2], argc - 3, &argv[3]);
        } else if ((argc > 6) && strcmp(argv[1], "mouse_event") == 0) {
            return cmd_virtual_input_mouse_event(cdev, argv[2], argv[3], argv[4], argv[5], argv[6]);
        }
    }

    cmd_virtual_input_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `virtual_input` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_virtual_input = {
    .name  = "virtual_input",                     /**< 命令名称 */
    .desc  = "virtual input device commands",     /**< 命令描述：虚拟输入设备命令 */
    .usage = cmd_virtual_input_usage,             /**< 用法输出回调 */
    .exec  = cmd_virtual_input_exec,              /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `virtual_input` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_virtual_input_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_virtual_input);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_virtual_input_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_virtual_input);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
