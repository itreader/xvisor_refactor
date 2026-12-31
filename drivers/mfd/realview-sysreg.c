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
 * @file realview-sysreg.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Realview sysreg driver
 */

#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <linux/realview.h>

#define MODULE_DESC      "Realview Sysreg Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      realview_sysreg_init
#define MODULE_EXIT      realview_sysreg_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

static void *realview_sysreg_base;

/**
 * @brief 读取 Realview 开发板 ID
 *
 * @details 从系统寄存器 ID 寄存器中取出板型字段
 *          （按 REALVIEW_SYS_ID_BOARD_SHIFT 右移并做掩码）。
 *
 * @return 板型编码；sysreg 基址尚未建立时返回 0
 */

uint32_t realview_board_id(void)
{
    void *sys_id;

    if (!realview_sysreg_base) {
        return 0;
    }

    sys_id = realview_sysreg_base + REALVIEW_SYS_ID_OFFSET;

    return (vmm_readl(sys_id) & REALVIEW_SYS_ID_BOARD_MASK) >> REALVIEW_SYS_ID_BOARD_SHIFT;
}

/**
 * @brief 取得 CLCD 面板名称
 *
 * @details 读取 CLCD 寄存器中的面板 ID 字段并映射为名称：
 *          Sanyo TM38QV67A02A、Sanyo QVGA Portrait、Epson L2F50113T00 或 "XVGA"；
 *          未知 ID 时打印提示并回退为 "XVGA"。
 *
 * @return 面板名称字符串；sysreg 基址尚未建立时返回 NULL
 */

const char *realview_clcd_panel_name(void)
{
    uint32_t    val;
    const char *panel_name, *vga_panel_name;
    void       *sys_clcd;

    if (!realview_sysreg_base) {
        return NULL;
    }

    sys_clcd       = realview_sysreg_base + REALVIEW_SYS_CLCD_OFFSET;
    val            = vmm_readl(sys_clcd) & REALVIEW_SYS_CLCD_ID_MASK;

    /* XVGA, 16bpp
     * (Assuming machine is always realview-pb-a8 and not realview-eb)
     */
    vga_panel_name = "XVGA";

    if (val == REALVIEW_SYS_CLCD_ID_SANYO_3_8) {
        panel_name = "Sanyo TM38QV67A02A";
    } else if (val == REALVIEW_SYS_CLCD_ID_SANYO_2_5) {
        panel_name = "Sanyo QVGA Portrait";
    } else if (val == REALVIEW_SYS_CLCD_ID_EPSON_2_2) {
        panel_name = "Epson L2F50113T00";
    } else if (val == REALVIEW_SYS_CLCD_ID_VGA) {
        panel_name = vga_panel_name;
    } else {
        vmm_printf("CLCD: unknown LCD panel ID 0x%08x, using VGA\n", val);
        panel_name = vga_panel_name;
    }

    return panel_name;
}

/**
 * @brief 关闭 CLCD 电源
 *
 * @details 清除 CLCD 寄存器中的 NLCDIOON 与 PWR3V5SWITCH 位；
 *          sysreg 基址未建立时不做任何操作。
 */

void realview_clcd_disable_power(void)
{
    uint32_t val;
    void    *sys_clcd;

    if (!realview_sysreg_base) {
        return;
    }

    sys_clcd = realview_sysreg_base + REALVIEW_SYS_CLCD_OFFSET;

    val      = vmm_readl(sys_clcd);
    val &= ~REALVIEW_SYS_CLCD_NLCDIOON | REALVIEW_SYS_CLCD_PWR3V5SWITCH;
    vmm_writel(val, sys_clcd);
}

/**
 * @brief 打开 CLCD 电源
 *
 * @details 置位 CLCD 寄存器中的 NLCDIOON 与 PWR3V5SWITCH 位；
 *          sysreg 基址未建立时不做任何操作。
 */

void realview_clcd_enable_power(void)
{
    uint32_t val;
    void    *sys_clcd;

    if (!realview_sysreg_base) {
        return;
    }

    sys_clcd = realview_sysreg_base + REALVIEW_SYS_CLCD_OFFSET;

    val      = vmm_readl(sys_clcd);
    val |= REALVIEW_SYS_CLCD_NLCDIOON | REALVIEW_SYS_CLCD_PWR3V5SWITCH;
    vmm_writel(val, sys_clcd);
}

/**
 * @brief 设置系统标志寄存器
 *
 * @details 先向 FLAGSCLR 写全 1 清除全部标志，再向 FLAGSSET 写入 data。
 *
 * @param[in] data 要高亮置位的标志位图
 *
 * @note 属代码现状，本批仅登记不改：本函数未检查 realview_sysreg_base
 *       是否已初始化，若在 early init 之前调用会访问空指针偏移地址。
 */

void realview_flags_set(uint32_t data)
{
    vmm_writel(~0, realview_sysreg_base + REALVIEW_SYS_FLAGSCLR_OFFSET);
    vmm_writel(data, realview_sysreg_base + REALVIEW_SYS_FLAGSSET_OFFSET);
}

/**
 * @brief 触发 Realview 开发板系统复位
 *
 * @details 写入解锁值解锁系统寄存器，按板型（EB 写 0x08、PBA8 写 0x04）
 *          向复位控制寄存器先写 0 再写复位位，最后重新上锁。
 *          其他板型只做解锁与上锁，不触发复位。
 *
 * @return VMM_OK 表示已执行；VMM_ERR_NODEV 表示 sysreg 基址未建立
 */

int realview_system_reset(void)
{
    uint32_t board_id;
    void    *sys_id, *sys_lock, *sys_resetctl;

    if (!realview_sysreg_base) {
        return VMM_ERR_NODEV;
    }

    sys_id       = realview_sysreg_base + REALVIEW_SYS_ID_OFFSET;
    sys_lock     = realview_sysreg_base + REALVIEW_SYS_LOCK_OFFSET;
    sys_resetctl = realview_sysreg_base + REALVIEW_SYS_RESETCTL_OFFSET;
    board_id     = (vmm_readl(sys_id) & REALVIEW_SYS_ID_BOARD_MASK) >> REALVIEW_SYS_ID_BOARD_SHIFT;

    vmm_writel(REALVIEW_SYS_LOCKVAL, sys_lock);

    switch (board_id) {
        case REALVIEW_SYS_ID_EB:
            vmm_writel(0x0, sys_resetctl);
            vmm_writel(0x08, sys_resetctl);
            break;

        case REALVIEW_SYS_ID_PBA8:
            vmm_writel(0x0, sys_resetctl);
            vmm_writel(0x04, sys_resetctl);
            break;

        default:
            break;
    };

    vmm_writel(0, sys_lock);

    return VMM_OK;
}

/**
 * @brief 取得 24MHz 时钟控制寄存器地址
 *
 * @return sysreg 基址加 REALVIEW_SYS_24MHz_OFFSET；基址未建立时结果不可用
 */

void *realview_get_24mhz_clock_base(void)
{
    return realview_sysreg_base + REALVIEW_SYS_24MHz_OFFSET;
}

/**
 * @brief 取得 sysreg 寄存器基址
 *
 * @return sysreg 映射基址，未初始化时为 NULL
 */

void *realview_system_base(void)
{
    return realview_sysreg_base;
}

/**
 * @brief 使用给定地址完成 sysreg 早期初始化
 *
 * @details 直接记录调用者提供的已映射基址，供各访问函数使用。
 *
 * @param[in] base sysreg 寄存器映射基址
 */

void __init realview_sysreg_early_init(void *base)
{
    realview_sysreg_base = base;
}

/**
 * @brief 从设备树完成 sysreg 早期初始化
 *
 * @details 若基址已建立则直接返回；否则查找 compatible 为
 *          "arm,realview-sysreg" 的节点，映射第 0 个寄存器区域并记录基址，
 *          最后释放节点引用。映射失败时仅打印错误。
 *
 * @note 属代码现状，本批仅登记不改：映射失败时未调用
 *       vmm_device_tree_dref_node()，查找得到的节点引用被泄漏。
 */

void __init realview_sysreg_of_early_init(void)
{
    int                     err;
    virtual_addr_t          base_va;
    vmm_device_tree_node_t *node;

    if (realview_sysreg_base) {
        return;
    }

    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,realview-sysreg");

    if (node) {
        err = vmm_device_tree_request_regmap(node, &base_va, 0, "Realview Sysreg");

        if (err) {
            vmm_printf("%s: Faild to map registers (err %d)\n", __func__, err);
            return;
        }

        realview_sysreg_base = (void *)base_va;
        vmm_device_tree_dref_node(node);
    }
}

/**
 * @brief Realview sysreg 驱动探测
 *
 * @details 基址尚未建立时映射设备的第 0 个寄存器区域并记录；
 *          若仍无基址则打印错误。
 *
 * @param[in] dev 匹配 "arm,realview-sysreg" 的设备
 *
 * @return VMM_OK 表示成功，否则为映射错误码或 VMM_ERR_FAULT
 */

static int realview_sysreg_probe(vmm_device_t *dev)
{
    int            err;
    virtual_addr_t base_va;

    if (!realview_sysreg_base) {
        err = vmm_device_tree_request_regmap(dev->of_node, &base_va, 0, "Realview Sysreg");

        if (err) {
            return err;
        }

        realview_sysreg_base = (void *)base_va;
    }

    if (!realview_sysreg_base) {
        vmm_printf("%s: Failed to obtain base address!\n", __func__);
        return VMM_ERR_FAULT;
    }

    return VMM_OK;
}

/**
 * @brief Realview sysreg 驱动移除
 *
 * @details 当前不做任何清理，基址保持有效（供系统其他部分继续访问）。
 *
 * @param[in] dev 待移除的设备（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int realview_sysreg_remove(vmm_device_t *dev)
{
    /* Nothing to do here for now. */
    return VMM_OK;
}

static const struct vmm_device_tree_nodeid realview_sysreg_match[] = {
    {
     .compatible = "arm,realview-sysreg",
     },
    {},
};

static vmm_driver_t realview_sysreg_driver = {
    .name        = "realview_sysreg",
    .match_table = realview_sysreg_match,
    .probe       = realview_sysreg_probe,
    .remove      = realview_sysreg_remove,
};

/**
 * @brief Realview sysreg 驱动模块初始化
 *
 * @details 向设备驱动框架注册 realview_sysreg_driver。
 *          调用前需由板级早期初始化调用 realview_sysreg_of_early_init()
 *          或 realview_sysreg_early_init() 建立基址。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init realview_sysreg_init(void)
{
    /* Note: realview_sysreg_of_early_init() must be called
     * from arch_board_early_init() or arch_cpu_early_init()
     * before we reach here.
     */
    return vmm_device_driver_register_driver(&realview_sysreg_driver);
}

/**
 * @brief Realview sysreg 驱动模块卸载
 *
 * @details 从设备驱动框架注销 realview_sysreg_driver。
 */

static void __exit realview_sysreg_exit(void)
{
    vmm_device_driver_unregister_driver(&realview_sysreg_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
