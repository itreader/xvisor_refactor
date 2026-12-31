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
 * @file l2x0.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief L2C-210、L2C-220、L2C-310 二级缓存控制器模拟器
 * @details 本文件以哑设备（dummy）方式实现 ARM L2C-210/L2C-220/L2C-310
 *          缓存控制器：只维护 CACHE_ID、CACHE_TYPE、控制/辅助/锁定、
 *          地址过滤等寄存器的读写，不模拟实际缓存行为。缓存维护操作
 *          区间（0x730~0x7FF）读回 0 表示操作完成，锁寄存器区间
 *          （0x900~0x93F）与 0xF40/0xF60/0xF80 的写均被忽略。
 *
 * The source has been adapted from QEMU hw/arm_l2x0.c
 *
 * ARM dummy L210, L220, PL310 cache controller.
 *
 * Copyright (c) 2010-2012 Calxeda
 *
 * The original code is licensed under the GPL.
 */

#include <libs/stringlib.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "L2X0 Cache Emulator"
#define MODULE_AUTHOR    "Sukanto Ghosh"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      l2x0_cc_emulator_init
#define MODULE_EXIT      l2x0_cc_emulator_exit

/**
 * @brief L2X0 缓存控制器型号标识
 */
enum l2x0_id {
    L2C_210_R0P5_CACHE_ID,  /**< L2C-210 r0p5 型号 */
    L2C_220_R1P7_CACHE_ID,  /**< L2C-220 r1p7 型号 */
    L2C_310_R3P2_CACHE_ID,  /**< L2C-310 r3p2 型号 */
};

/** @brief 各型号对应的 CACHE_ID 寄存器值（下标与 enum l2x0_id 一致） */
static uint32_t l2x0_cacheid[] = {
    0x4100004F, /* L2C-210 r0p5 */
    0x41000086, /* L2C-220 r1p7 */
    0x410000C8, /* L2C-310 r3p2 */
};

/**
 * @brief L2X0 缓存控制器设备状态
 */
struct l2x0_state {
    vmm_spinlock_t lock;         /**< 保护寄存器状态的自旋锁 */
    enum l2x0_id   id;           /**< 控制器型号，探测时取自设备树匹配数据 */

    uint32_t cache_type;         /**< CACHE_TYPE 寄存器基础值（读时叠加辅助控制位） */
    uint32_t ctrl;               /**< 控制寄存器 L2X0_CTRL，仅 bit0 有效 */
    uint32_t aux_ctrl;           /**< 辅助控制寄存器 L2X0_AUX_CTRL */
    uint32_t data_ctrl;          /**< 数据锁定寄存器 L2X0_DATA_CTRL */
    uint32_t tag_ctrl;           /**< 标签锁定寄存器 L2X0_TAG_CTRL */
    uint32_t filter_start;       /**< 地址过滤起始寄存器 L2X0_ADDR_FILTER_START */
    uint32_t filter_end;         /**< 地址过滤结束寄存器 L2X0_ADDR_FILTER_END */
};

/**
 * @brief 读取 L2X0 缓存控制器的一个 32 位寄存器
 * @param s      缓存控制器状态指针
 * @param offset 寄存器字节偏移（内部按 4KB 取模）
 * @param dst    输出参数，返回读到的寄存器值
 * @return 成功返回 VMM_OK；偏移未知（读会出错）返回 VMM_ERR_FAIL；
 *         缓存维护操作区间 0x730~0x7FF 恒返回 0（表示操作已完成）
 *
 * @details 偏移 0 返回型号对应的 CACHE_ID；偏移 4 返回 CACHE_TYPE，
 *          并按辅助控制寄存器的位 19~17 与位 16 合成 cache_data，以或
 *          运算累加到 cache_type 的高位段与低位段（读操作会持久更新该
 *          寄存器）。0x100/0x104/0x108/0x10C 分别返回
 *          ctrl/aux_ctrl/tag_ctrl/data_ctrl，0xC00/0xC04 返回地址过滤
 *          边界，0xF40/0xF60/0xF80 恒返回 0。
 */
static int l2x0_cc_reg_read(struct l2x0_state *s, uint32_t offset, uint32_t *dst)
{
    int      rc = VMM_OK;
    uint32_t cache_data;

    offset &= 0xfff;

    if (offset >= 0x730 && offset < 0x800) {
        *dst = 0; /* cache ops complete */
    } else {
        switch (offset) {
            case 0:
                *dst = l2x0_cacheid[s->id];
                break;

            case 0x4:
                /* aux_ctrl values affect cache_type values */
                cache_data = (s->aux_ctrl & (7 << 17)) >> 15;
                cache_data |= (s->aux_ctrl & (1 << 16)) >> 16;
                *dst = s->cache_type |= (cache_data << 18) | (cache_data << 6);
                break;

            case 0x100:
                *dst = s->ctrl;
                break;

            case 0x104:
                *dst = s->aux_ctrl;
                break;

            case 0x108:
                *dst = s->tag_ctrl;
                break;

            case 0x10C:
                *dst = s->data_ctrl;
                break;

            case 0xC00:
                *dst = s->filter_start;
                break;

            case 0xC04:
                *dst = s->filter_end;
                break;

            case 0xF40:
            case 0xF60:
            case 0xF80:
                *dst = 0;
                break;

            default:
                rc = VMM_ERR_FAIL;
                break;
        }
    }

    return rc;
}

/**
 * @brief 写入 L2X0 缓存控制器的一个寄存器
 * @param s       缓存控制器状态指针
 * @param offset  寄存器字节偏移（内部按 4KB 取模）
 * @param regmask 保留位掩码，本函数未使用（各寄存器按自身规则直接取新值）
 * @param regval  待写入的新值
 * @return 成功或被忽略返回 VMM_OK；偏移未知返回 VMM_ERR_FAIL
 *
 * @details 缓存维护操作区间 0x730~0x7FF 与锁寄存器区间
 *          0x900~0x93F 的写被直接忽略；0x100 仅保留 regval 的位 0 作为
 *          使能位，0x104/0x108/0x10C 与 0xC00/0xC04 分别整值写入
 *          aux_ctrl/tag_ctrl/data_ctrl 及地址过滤边界；
 *          0xF40/0xF60/0xF80 的写为空操作。
 */
static int l2x0_cc_reg_write(struct l2x0_state *s, uint32_t offset, uint32_t regmask, uint32_t regval)
{
    int rc = VMM_OK;

    offset &= 0xfff;

    if (offset >= 0x730 && offset < 0x800) {
        /* ignore */
        return rc;
    }

    if (offset >= 0x900 && offset < (0x900 + 8 * 8)) {
        /* ignore lock down registers */
        return rc;
    }

    switch (offset) {
        case 0x100:
            s->ctrl = regval & 1;
            break;

        case 0x104:
            s->aux_ctrl = regval;
            break;

        case 0x108:
            s->tag_ctrl = regval;
            break;

        case 0x10C:
            s->data_ctrl = regval;
            break;

        case 0xC00:
            s->filter_start = regval;
            break;

        case 0xC04:
            s->filter_end = regval;
            break;

        case 0xF40:
        case 0xF60:
        case 0xF80:
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    return rc;
}

/**
 * @brief 以 8 位宽度读取寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param dst    输出参数，成功时返回寄存器值的低 8 位
 * @return l2x0_cc_reg_read() 的返回值；失败时不写 dst
 */
static int l2x0_cc_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = l2x0_cc_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 以 16 位宽度读取寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param dst    输出参数，成功时返回寄存器值的低 16 位
 * @return l2x0_cc_reg_read() 的返回值；失败时不写 dst
 */
static int l2x0_cc_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = l2x0_cc_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 以 32 位宽度读取寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param dst    输出参数，返回寄存器值
 * @return l2x0_cc_reg_read() 的返回值
 */
static int l2x0_cc_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return l2x0_cc_reg_read(edev->private, offset, dst);
}

/**
 * @brief 以 8 位宽度写入寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param src    待写入的 8 位数据
 * @return l2x0_cc_reg_write() 的返回值
 *
 * @note 传入的保留位掩码为 0xFFFFFF00，但 reg_write 并不使用该掩码。
 */
static int l2x0_cc_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return l2x0_cc_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 以 16 位宽度写入寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param src    待写入的 16 位数据
 * @return l2x0_cc_reg_write() 的返回值
 *
 * @note 传入的保留位掩码为 0xFFFF0000，但 reg_write 并不使用该掩码。
 */
static int l2x0_cc_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return l2x0_cc_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 以 32 位宽度写入寄存器
 * @param edev   仿真设备实例，其 private 指向缓存控制器状态
 * @param offset 寄存器字节偏移
 * @param src    待写入的 32 位数据
 * @return l2x0_cc_reg_write() 的返回值
 */
static int l2x0_cc_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return l2x0_cc_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 复位 L2X0 仿真设备寄存器
 * @param edev 仿真设备实例，其 private 指向缓存控制器状态
 * @return 恒为 VMM_OK
 *
 * @details 控制/标签/数据锁定与地址过滤寄存器清零，辅助控制寄存器置为
 *          默认值 0x02020000；cache_type 与型号 id 保持不变。
 */
static int l2x0_cc_emulator_reset(vmm_emulate_device_t *edev)
{
    struct l2x0_state *s = edev->private;

    s->ctrl              = 0;
    s->aux_ctrl          = 0x02020000;
    s->tag_ctrl          = 0;
    s->data_ctrl         = 0;
    s->filter_start      = 0;
    s->filter_end        = 0;

    return VMM_OK;
}

/**
 * @brief 探测并创建 L2X0 缓存控制器实例
 * @param guest 所属客户机，本函数未使用
 * @param edev  被探测的设备实例，成功后其 private 指向新建状态
 * @param eid   匹配到的设备树节点标识，其 data 字段给出控制器型号
 * @return 成功返回 VMM_OK；内存分配失败返回 VMM_ERR_FAIL
 *
 * @details 分配并清零设备状态，初始化自旋锁，按匹配表项的 data 字段
 *          确定 CACHE_ID 型号。
 */
static int l2x0_cc_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                rc = VMM_OK;
    struct l2x0_state *s;

    s = vmm_zalloc(sizeof(struct l2x0_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto l2x0_probe_done;
    }

    INIT_SPIN_LOCK(&s->lock);
    s->id         = (enum l2x0_id)(eid->data);

    edev->private = s;

l2x0_probe_done:
    return rc;
}

/**
 * @brief 释放 L2X0 仿真设备实例的资源
 * @param edev 被移除的设备实例，其 private 为设备状态指针
 * @return 恒为 VMM_OK
 *
 * @details 仅在 private 非空时释放状态内存，不清空 edev->private。
 */
static int l2x0_cc_emulator_remove(vmm_emulate_device_t *edev)
{
    struct l2x0_state *s = edev->private;

    if (s) {
        vmm_free(s);
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：兼容 corelink,l2c-210/220/310 的缓存节点 */
static struct vmm_device_tree_nodeid l2x0_cc_emuid_table[] = {
    {
     .type       = "cache",
     .compatible = "corelink,l2c-210",
     .data       = (void *)L2C_210_R0P5_CACHE_ID,
     },
    {
     .type       = "cache",
     .compatible = "corelink,l2c-220",
     .data       = (void *)L2C_220_R1P7_CACHE_ID,
     },
    {
     .type       = "cache",
     .compatible = "corelink,l2c-310",
     .data       = (void *)L2C_310_R3P2_CACHE_ID,
     },
    {/* end of list */},
};

/** @brief L2X0 模拟器定义：小端访问，提供 8/16/32 位读写与探测/复位/移除回调 */
static vmm_emulator_t l2x0_cc_emulator = {
    .name        = "l2x0_cc",
    .match_table = l2x0_cc_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = l2x0_cc_emulator_probe,
    .read8       = l2x0_cc_emulator_read8,
    .write8      = l2x0_cc_emulator_write8,
    .read16      = l2x0_cc_emulator_read16,
    .write16     = l2x0_cc_emulator_write16,
    .read32      = l2x0_cc_emulator_read32,
    .write32     = l2x0_cc_emulator_write32,
    .reset       = l2x0_cc_emulator_reset,
    .remove      = l2x0_cc_emulator_remove,
};

/**
 * @brief 模块初始化：向设备仿真框架注册 L2X0 模拟器
 * @return vmm_device_emulate_register_emulator() 的返回值，成功为 VMM_OK
 */
static int __init l2x0_cc_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&l2x0_cc_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit l2x0_cc_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&l2x0_cc_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
