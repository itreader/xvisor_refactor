/**
 * Copyright (C) 2014, 2016 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file imx_anatop.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief i.MX6 ANATOP（模拟电源/收发器模块）模拟器
 * @details 以只读方式向客户机模拟 ANATOP 寄存器空间：多数寄存器返回固定的
 *          复位/默认值，DIGPROG 寄存器在原生 i.MX6 上读取真实硬件值，
 *          否则返回伪造值；所有写操作被忽略。
 */

#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC           "i.MX Anatop Emulator"
#define MODULE_AUTHOR         "Jimmy Durand Wesolowski"
#define MODULE_LICENSE        "GPL"
#define MODULE_IPRIORITY      0
#define MODULE_INIT           imx_anatop_emulator_init
#define MODULE_EXIT           imx_anatop_emulator_exit

/** @name ANADIG 寄存器偏移与伪造值
 * @{ */
#define ANADIG_DIGPROG        0x260
#define ANADIG_DIGPROG_IMX6SL 0x280
#define ANADIG_DIGPROG_FAKE   0x00630002
/** @} */

/**
 * @brief ANATOP 设备私有状态
 */
struct anatop_priv_state {
    struct vmm_guest *guest;         /**< 关联的客户机实例 */
    uint16_t          digprog_offset; /**< DIGPROG 寄存器偏移（按型号区分） */
    uint32_t          digprog;        /**< 缓存的 DIGPROG 寄存器值 */
};

/**
 * @brief ANATOP 寄存器读回调
 * @details 先按 4 字节对齐取寄存器号：若命中 DIGPROG 偏移则返回缓存值，
 *          否则按寄存器号返回硬编码的默认值；未知寄存器打印告警并返回 0。
 *          最后按 offset 的低 2 位右移，模拟字节级读取。
 * @param edev 模拟设备实例指针（in：取其 private 状态）
 * @param offset 寄存器字节偏移（in）
 * @param dst 读取结果输出缓冲区（out）
 * @param size 访问宽度（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_anatop_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    struct anatop_priv_state *private = edev->private;
    uint32_t val                      = 0;
    uint16_t reg                      = offset & ~0x3;

    if (reg == private->digprog_offset) {
        val = private->digprog;
    } else {
        switch (reg) {
            case 0x0:
            case 0x4:
            case 0x8:
            case 0xC:
                val = 0x00013042;
                break;

            case 0x10:
            case 0x14:
            case 0x18:
            case 0x1C:
            case 0x20:
            case 0x24:
            case 0x28:
            case 0x2C:
                val = 0x00012000;
                break;

            case 0x30:
            case 0x34:
            case 0x38:
            case 0x3C:
                val = 0x00013001;
                break;

            case 0x40:
            case 0x50:
            case 0x160:
            case 0x164:
            case 0x168:
            case 0x16C:
                val = 0;
                break;

            case 0x60:
                val = 0x00000012;
                break;

            case 0x70:
            case 0x74:
            case 0x78:
            case 0x7C:
                val = 0x00011006;
                break;

            case 0x80:
            case 0xB0:
                val = 0x05F5E100;
                break;

            case 0x90:
                val = 0x2964619C;
                break;

            case 0xa0:
            case 0xa4:
            case 0xa8:
            case 0xac:
                val = 0x0001100C;
                break;

            case 0xC0:
                val = 0x10A24447;
                break;

            case 0xD0:
            case 0xD4:
            case 0xD8:
            case 0xDC:
                val = 0x00010000;
                break;

            case 0xE0:
            case 0xE4:
            case 0xE8:
            case 0xEC:
                val = 0x00011001;
                break;

            case 0xF0:
            case 0xF4:
            case 0xF8:
            case 0xFC:
                val = 0x1311100C;
                break;

            case 0x100:
            case 0x104:
            case 0x108:
            case 0x10C:
                val = 0x1018101B;
                break;

            case 0x110:
                val = 0x00001073;
                break;

            case 0x120:
                val = 0x00000F74;
                break;

            case 0x130:
                val = 0x00000F74;
                break;

            case 0x140:
                val = 0x00402010;
                break;

            case 0x150:
                val = 0x04000000;
                break;

            case 0x170:
            case 0x174:
            case 0x178:
            case 0x17C:
                val = 0x00272727;
                break;

            default:
                vmm_printf("i.MX Anatop read at unknown register 0x%" PRIPADDR "\n", offset);
        }
    }

    *(uint32_t *)dst = val >> (8 * (offset & 0x3));
    /* vmm_printf("i.MX Anatop read at 0x%08x: 0x%08x\n", offset, *(uint32_t *)dst); */
    return VMM_OK;
}

/**
 * @brief ANATOP 寄存器写回调
 * @details 本模型将 ANATOP 视为只读设备，写操作被静默忽略。
 * @param edev 模拟设备实例指针（未使用）
 * @param offset 寄存器字节偏移（未使用）
 * @param regmask 写掩码（未使用）
 * @param regval 待写入值（未使用）
 * @param size 访问宽度（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_anatop_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size)
{
    /* struct anatop_priv_state *private = arg; */

    /* vmm_printf("i.MX Anatop write 0x%08x at 0x%08x, mask 0x%08x\n", */
    /*     regval, offset, regmask); */

    return VMM_OK;
}

/**
 * @brief ANATOP 复位回调
 * @details 仅打印复位信息，寄存器默认值无需恢复（读逻辑为常量表）。
 * @param edev 模拟设备实例指针（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_anatop_emulator_reset(vmm_emulate_device_t *edev)
{
    vmm_printf("i.MX ANATOP reset\n");
    return VMM_OK;
}

/**
 * @brief 获取（或伪造）ANATOP DIGPROG 寄存器值
 * @details 从设备树根节点判断本机是否为原生 i.MX6：
 *          - 非 i.MX6：直接返回伪造值 ANADIG_DIGPROG_FAKE；
 *          - i.MX6：映射 fsl,imx6q-anatop 节点寄存器空间，按是否兼容
 *            fsl,imx6sl-anatop 选择偏移读取真实 DIGPROG，再解除映射。
 * @note 函数开头对尚未赋值的 node 做判空检查，该分支恒为真，
 *       导致 i.MX6 原生读取路径实际不可达（疑似应为 root）。
 * @return DIGPROG 寄存器值（伪造或真实）
 */
static uint32_t imx_anatop_digprog(void)
{
    virtual_addr_t          anatop;
    uint32_t                val  = ANADIG_DIGPROG_FAKE;
    vmm_device_tree_node_t *root = NULL;
    vmm_device_tree_node_t *node = NULL;

    root                         = vmm_device_tree_getnode("/");

    if (NULL == node) {
        return ANADIG_DIGPROG_FAKE;
    }

    /* Is the native system not an i.MX6? */
    if (FALSE == vmm_device_tree_is_compatible(root, "freescale,imx6")) {
        vmm_linfo(
            NULL, "Anatop: Not native i.MX6 system, emulating"
                  "digprog\n");
        goto out;
    }

    /* Native i.MX6 system: Get the real value */
    node = vmm_device_tree_find_compatible(root, NULL, "fsl,imx6q-anatop");

    if (NULL == node) {
        vmm_lwarning(NULL, "Anatop: Failed to find anatop node\n");
        goto out;
    }

    if (VMM_OK != vmm_device_tree_regmap(node, &anatop, 0)) {
        vmm_lwarning(NULL, "Anatop: Failed to find anatop node\n");
    }

    /* Native test, do not use private->digprog_offset */
    if (NULL == vmm_device_tree_find_compatible(node, NULL, "fsl,imx6sl-anatop")) {
        val = vmm_readl((virtual_addr_t *)(anatop + ANADIG_DIGPROG));
    } else {
        val = vmm_readl((virtual_addr_t *)(anatop + ANADIG_DIGPROG_IMX6SL));
    }

    vmm_device_tree_regunmap(node, anatop, 0);

out:
    vmm_device_tree_dref_node(root);
    vmm_linfo(NULL, "Anatop: Digprog 0x%08x\n", val);
    return val;
}

/**
 * @brief ANATOP 设备探测回调
 * @details 分配私有状态，按设备树兼容性（fsl,imx6sl-anatop 与否）选择
 *          DIGPROG 偏移，并调用 imx_anatop_digprog() 缓存 DIGPROG 值。
 * @param guest 关联的客户机实例（in：写入私有状态的 guest 字段）
 * @param edev 模拟设备实例指针（out：绑定 private）
 * @param eid 匹配的设备树节点 ID（未使用）
 * @return 成功返回 VMM_OK；私有状态分配失败返回 VMM_ERR_NOMEM
 */
static int imx_anatop_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    struct anatop_priv_state *private = NULL;

    private                           = vmm_zalloc(sizeof(struct anatop_priv_state));

    if (NULL == private) {
        vmm_printf("Failed to allocate %s private structure\n", edev->node->name);
        return VMM_ERR_NOMEM;
    }

    private->guest = guest;

    if (vmm_device_tree_is_compatible(edev->node, "fsl,imx6sl-anatop")) {
        private->digprog_offset = ANADIG_DIGPROG_IMX6SL;
    } else {
        private->digprog_offset = ANADIG_DIGPROG;
    }

    private->digprog = imx_anatop_digprog();
    edev->private    = private;

    return VMM_OK;
}

/**
 * @brief ANATOP 设备移除回调
 * @note 未释放 probe 分配的私有状态（疑似资源泄漏），此处仅如实描述行为。
 * @param edev 模拟设备实例指针（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_anatop_emulator_remove(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

static struct vmm_device_tree_nodeid imx_anatop_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "fsl,imx6q-anatop",
     },
    {/* end of list */                   },
};

VMM_DECLARE_EMULATOR_SIMPLE(
    imx_anatop_emulator, "imx_anatop", imx_anatop_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, imx_anatop_emulator_probe,
    imx_anatop_emulator_remove, imx_anatop_emulator_reset, NULL, imx_anatop_emulator_read, imx_anatop_emulator_write);

/**
 * @brief 模块初始化：注册 ANATOP 模拟器
 * @return 返回 vmm_device_emulate_register_emulator() 的结果
 */
static int __init imx_anatop_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&imx_anatop_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit imx_anatop_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&imx_anatop_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
