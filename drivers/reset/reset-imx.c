/**
 * @file drivers/reset/reset-imx.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2011, 2013 Freescale Semiconductor, Inc.
 * Copyright 2011 Linaro Ltd.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file reset-imx.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief iMX reset driver source.
 */

#include <linux/device.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/reset-controller.h>
#include <linux/reset.h>
#include <linux/spinlock.h>

#define MODULE_AUTHOR                "Jimmy Durand Wesolowski"
#define MODULE_LICENSE               "GPL"
#define MODULE_DESC                  "i.MX Reset driver"
#define MODULE_IPRIORITY             (RESET_CONTROLLER_IPRIORITY + 1)
#define MODULE_INIT                  imx_src_init
#define MODULE_EXIT                  imx_src_exit

#define SRC_SCR                      0x000
#define SRC_GPR1                     0x020
#define BP_SRC_SCR_WARM_RESET_ENABLE 0
#define BP_SRC_SCR_SW_GPU_RST        1
#define BP_SRC_SCR_SW_VPU_RST        2
#define BP_SRC_SCR_SW_IPU1_RST       3
#define BP_SRC_SCR_SW_OPEN_VG_RST    4
#define BP_SRC_SCR_SW_IPU2_RST       12
#define BP_SRC_SCR_CORE1_RST         14
#define BP_SRC_SCR_CORE1_ENABLE      22

static void __iomem *src_base;
static DEFINE_SPINLOCK(scr_lock);

static const int sw_reset_bits[5] = {
    BP_SRC_SCR_SW_GPU_RST, BP_SRC_SCR_SW_VPU_RST, BP_SRC_SCR_SW_IPU1_RST, BP_SRC_SCR_SW_OPEN_VG_RST, BP_SRC_SCR_SW_IPU2_RST};

/**
 * @brief 触发 i.MX 片上模块的软件复位
 *
 * @details 在自旋锁保护下把 SRC_SCR 中对应的软件复位位置 1，释放锁后轮询
 *          该位等待硬件自清，超时上限为 1 秒；等待期间执行 cpu_relax()。
 *
 * @param[in] rcdev 复位控制器实例（实现中未使用）
 * @param[in] sw_reset_idx 复位线索引，0 到 4 依次对应 GPU、VPU、IPU1、
 *            OPEN_VG、IPU2 的软件复位位
 *
 * @return 0 表示复位完成；-ENODEV 表示寄存器基址未映射；-EINVAL 表示索引
 *         越界；-ETIME 表示等待自清超时
 */

static int imx_src_reset_module(struct reset_controller_dev *rcdev, uint64_t sw_reset_idx)
{
    uint64_t timeout;
    uint64_t flags;
    int      bit;
    uint32_t val;

    if (!src_base) {
        return -ENODEV;
    }

    if (sw_reset_idx >= ARRAY_SIZE(sw_reset_bits)) {
        return -EINVAL;
    }

    bit = 1 << sw_reset_bits[sw_reset_idx];

    spin_lock_irq_save(&scr_lock, flags);
    val = readl_relaxed(src_base + SRC_SCR);
    val |= bit;
    writel_relaxed(val, src_base + SRC_SCR);
    spin_unlock_irq_restore(&scr_lock, flags);

    timeout = jiffies + msecs_to_jiffies(1000);

    while (readl(src_base + SRC_SCR) & bit) {
        if (time_after(jiffies, timeout)) {
            return -ETIME;
        }

        cpu_relax();
    }

    return 0;
}

static struct reset_control_ops imx_src_ops = {
    .reset = imx_src_reset_module,
};

static struct reset_controller_dev imx_reset_controller = {
    .ops       = &imx_src_ops,
    .nr_resets = ARRAY_SIZE(sw_reset_bits),
};

/**
 * @brief 使能或禁用 i.MX 的辅助 CPU 核
 *
 * @details 在 SRC_SCR 中按 CPU 序号计算 CORE1_ENABLE 位：enable 为真时置
 *          位、为假时清位；同时把对应的 CORE1_RST 位写 1，使该核脱离复位
 *          状态。整个读改写过程持有 scr_lock。
 *
 * @param[in] cpu CPU 序号，辅助核从 1 开始计数
 * @param[in] enable true 表示使能该核，false 表示禁用
 *
 * @note 调用前必须确保 src_base 已完成映射，函数内不做空指针检查。
 */

void imx_enable_cpu(int cpu, bool enable)
{
    uint32_t mask, val;

#if 0
    cpu = cpu_logical_map(cpu);
#endif /* 0 */
    mask = 1 << (BP_SRC_SCR_CORE1_ENABLE + cpu - 1);
    spin_lock(&scr_lock);
    val = readl_relaxed(src_base + SRC_SCR);
    val = enable ? val | mask : val & ~mask;
    val |= 1 << (BP_SRC_SCR_CORE1_RST + cpu - 1);
    writel_relaxed(val, src_base + SRC_SCR);
    spin_unlock(&scr_lock);
}

/**
 * @brief 设置 i.MX 辅助 CPU 的启动入口地址
 *
 * @details 把 jump_addr 从虚拟地址转换为物理地址，写入
 *          SRC_GPR1 + cpu * 8 的低 32 位；辅助核启动时从该寄存器取入口。
 *
 * @param[in] cpu CPU 序号，辅助核从 1 开始计数
 * @param[in] jump_addr 入口地址的虚拟地址
 *
 * @note 地址转换失败时仅打印错误，paddr 未赋值仍被写入寄存器，属代码现状，
 *       本批仅登记不改。
 */

void imx_set_cpu_jump(int cpu, void *jump_addr)
{
    physical_addr_t paddr;

#if 0
    cpu = cpu_logical_map(cpu);
#endif /* 0 */

    if (VMM_OK != vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)jump_addr, &paddr)) {
        vmm_printf("Failed to get cpu jump physical address (0x%p)\n", jump_addr);
    }

    writel_relaxed(paddr, src_base + SRC_GPR1 + cpu * 8);
}

/**
 * @brief 读取 i.MX 辅助 CPU 的启动参数
 *
 * @details 读取 SRC_GPR1 + cpu * 8 的高 32 位，即与入口地址配套存放的参数。
 *
 * @param[in] cpu CPU 序号，辅助核从 1 开始计数
 *
 * @return 该 CPU 当前保存的启动参数
 */

uint32_t imx_get_cpu_arg(int cpu)
{
#if 0
    cpu = cpu_logical_map(cpu);
#endif /* 0 */
    return readl_relaxed(src_base + SRC_GPR1 + cpu * 8 + 4);
}

/**
 * @brief 设置 i.MX 辅助 CPU 的启动参数
 *
 * @details 把 arg 写入 SRC_GPR1 + cpu * 8 的高 32 位，供辅助核启动后读取。
 *
 * @param[in] cpu CPU 序号，辅助核从 1 开始计数
 * @param[in] arg 要保存的启动参数
 */

void imx_set_cpu_arg(int cpu, uint32_t arg)
{
#if 0
    cpu = cpu_logical_map(cpu);
#endif /* 0 */
    writel_relaxed(arg, src_base + SRC_GPR1 + cpu * 8 + 4);
}

/**
 * @brief i.MX SRC（复位控制器）驱动探测
 *
 * @details 申请并映射第 0 个寄存器区间，记录设备树节点；在
 *          CONFIG_RESET_CONTROLLER 打开时注册 imx_reset_controller；最后清除
 *          SRC_SCR 的 WARM_RESET_ENABLE 位，使热复位源产生冷复位以提高重启
 *          可靠性。
 *
 * @param[in] dev 匹配到的设备实例，用于获取寄存器资源与设备树节点
 *
 * @return VMM_OK 表示初始化成功；否则为寄存器映射返回的错误码
 *
 * @note reset_controller_register() 的返回值未检查，注册失败时探测仍返回
 *       成功，属代码现状，本批仅登记不改。
 */

static int imx_src_probe(vmm_device_t *dev)
{
    int                     ret = VMM_OK;
    vmm_device_tree_node_t *np  = dev->of_node;
    uint32_t                val;

    ret = vmm_device_tree_request_regmap(np, (virtual_addr_t *)&src_base, 0, "i.MX Reset Control");

    if (VMM_OK != ret) {
        vmm_printf("Failed to retrive %s register mapping\n", np->name);
        return ret;
    }

    imx_reset_controller.node = np;
#ifdef CONFIG_RESET_CONTROLLER
    reset_controller_register(&imx_reset_controller);
#endif /* CONFIG_RESET_CONTROLLER */

    /*
     * force warm reset sources to generate cold reset
     * for a more reliable restart
     */
    spin_lock(&scr_lock);
    val = readl_relaxed(src_base + SRC_SCR);
    val &= ~(1 << BP_SRC_SCR_WARM_RESET_ENABLE);
    writel_relaxed(val, src_base + SRC_SCR);
    spin_unlock(&scr_lock);

    return 0;
}

/**
 * @brief i.MX SRC 驱动移除
 *
 * @details 在 CONFIG_RESET_CONTROLLER 打开时注销复位控制器，解除寄存器映射
 *          并把 src_base 置空。
 *
 * @param[in] dev 待移除的设备实例
 *
 * @return 恒为 0
 */

static int imx_src_remove(vmm_device_t *dev)
{
#ifdef CONFIG_RESET_CONTROLLER
    reset_controller_unregister(&imx_reset_controller);
#endif /* CONFIG_RESET_CONTROLLER */

    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)src_base, 0);
    src_base = NULL;

    return 0;
}

static const struct vmm_device_tree_nodeid imx_src_device_tree_ids[] = {
    {.compatible = "fsl,imx51-src"}, {.compatible = "fsl,imx6-src"}, {/* sentinel */}};

static vmm_driver_t imx_src_driver = {
    .name        = "i.MX reset driver",
    .match_table = imx_src_device_tree_ids,
    .probe       = imx_src_probe,
    .remove      = imx_src_remove,
};

/**
 * @brief i.MX SRC 驱动模块初始化
 *
 * @details 向设备驱动框架注册 imx_src_driver，匹配 "fsl,imx51-src" 与
 *          "fsl,imx6-src" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init imx_src_init(void)
{
    return vmm_device_driver_register_driver(&imx_src_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit imx_src_exit(void)
{
    vmm_device_driver_unregister_driver(&imx_src_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
