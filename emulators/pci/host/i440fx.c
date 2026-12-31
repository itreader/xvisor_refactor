/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file i440fx.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief i440FX PCI 与内存控制器（PMC）模拟器
 * @details 模拟 Intel 440FX 芯片组中 PCI 主控制器的配置空间（含 PAM 寄存器），
 *          通过 conf_addr/conf_data 寄存器机制把客户机对 0xCF8/0xCFC 的访问
 *          转发为对总线/设备/功能配置空间的读写，并支持挂接多条 PCI 总线。
 */

#include <emu/pci/pci_emu_core.h>
#include <emu/pci/pci_ids.h>
#include <libs/stringlib.h>
#include <vio/vmm_vserial.h>
#include <vmm_compiler.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_notifier.h>
#include <vmm_timer.h>
#include <vmm_types.h>

#define I440FX_EMU_IPRIORITY (PCI_EMU_CORE_IPRIORITY + 1) /**< 在 PCI 模拟核心之后初始化 */

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC          "i440FX Emulator"
#define MODULE_AUTHOR        "Himanshu Chauhan"
#define MODULE_LICENSE       "GPL"
#define MODULE_IPRIORITY     I440FX_EMU_IPRIORITY
#define MODULE_INIT          i440fx_emulator_init
#define MODULE_EXIT          i440fx_emulator_exit

/** @brief i440FX 模拟器日志级别，数值越大输出越详细 */
enum {
    I440FX_LOG_LVL_ERR,     /**< 错误级别 */
    I440FX_LOG_LVL_INFO,    /**< 信息级别 */
    I440FX_LOG_LVL_DEBUG,   /**< 调试级别 */
    I440FX_LOG_LVL_VERBOSE  /**< 最详细的跟踪级别 */
};

/**
 * @brief PMC（PCI 主控制器）配置空间各字节偏移的编号
 * @details 0x00~0x0f 为标准 PCI 配置头字段，0x50~0x58 为芯片组私有
 *          内存配置寄存器，0x59~0x5f 为 PAM 影子内存控制寄存器，
 *          0x90/0x91/0x93 为错误处理与测试相关寄存器。
 */
enum {
    I440FX_PMC_CS_VID0    = 0x0,  /**< 厂商 ID 低字节 */
    I440FX_PMC_CS_VID1    = 0x1,  /**< 厂商 ID 高字节 */
    I440FX_PMC_CS_DID0    = 0x2,  /**< 设备 ID 低字节 */
    I440FX_PMC_CS_DID1    = 0x3,  /**< 设备 ID 高字节 */
    I440FX_PMC_CS_PCICMD0 = 0x4,  /**< PCI 命令寄存器低字节 */
    I440FX_PMC_CS_PCICMD1 = 0x5,  /**< PCI 命令寄存器高字节 */
    I440FX_PMC_CS_PCISTS0 = 0x6,  /**< PCI 状态寄存器低字节 */
    I440FX_PMC_CS_PCISTS1 = 0x7,  /**< PCI 状态寄存器高字节 */
    I440FX_PMC_CS_RID     = 0x8,  /**< 修订 ID */
    I440FX_PMC_CS_CLASSC0 = 0x9,  /**< 类代码字节（编程接口） */
    I440FX_PMC_CS_CLASSC1 = 0xa,  /**< 类代码字节（子类等） */
    I440FX_PMC_CS_CLASSC2 = 0xb,  /**< 类代码字节（基类） */
    I440FX_PMC_CS_RES0    = 0xc,  /**< 保留字节（缓存行大小位置） */
    I440FX_PMC_CS_MLT     = 0xd,  /**< 延迟计时器字节 */
    I440FX_PMC_CS_HEADT   = 0xe,  /**< 报头类型字节 */
    I440FX_PMC_CS_BIST    = 0xf,  /**< 内建自测字节 */
    I440FX_PMC_CS_PMCCFG0 = 0x50, /**< PMC 配置寄存器字节 0 */
    I440FX_PMC_CS_PMCCFG1 = 0x51, /**< PMC 配置寄存器字节 1 */
    I440FX_PMC_CS_DETURBO = 0x52, /**< 去 Turbo 速度控制寄存器 */
    I440FX_PMC_CS_DBC     = 0x53, /**< DRAM 断点控制寄存器 */
    I440FX_PMC_CS_AXC     = 0x54, /**< AT/DRAM 控制寄存器 */
    I440FX_PMC_CS_DRAMR0  = 0x55, /**< DRAM 区域寄存器 0 */
    I440FX_PMC_CS_DRAMR1  = 0x56, /**< DRAM 区域寄存器 1 */
    I440FX_PMC_CS_DRAMC   = 0x57, /**< DRAM 控制寄存器 */
    I440FX_PMC_CS_DRAMT   = 0x58, /**< DRAM 定时寄存器 */
    I440FX_PMC_CS_PAM0    = 0x59, /**< PAM0 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM1    = 0x5a, /**< PAM1 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM2    = 0x5b, /**< PAM2 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM3    = 0x5c, /**< PAM3 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM4    = 0x5d, /**< PAM4 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM5    = 0x5e, /**< PAM5 影子内存控制寄存器 */
    I440FX_PMC_CS_PAM6    = 0x5f, /**< PAM6 影子内存控制寄存器 */
    I440FX_PMC_CS_ERRCMD  = 0x90, /**< 错误命令寄存器 */
    I440FX_PMC_CS_ERRSTS  = 0x91, /**< 错误状态寄存器 */
    I440FX_PMC_CS_TRC     = 0x93  /**< 测试/保留控制寄存器 */
};

/** 默认的 i440FX 日志输出级别 */
static int i440fx_default_log_lvl = I440FX_LOG_LVL_VERBOSE;

/**
 * @brief 按当前日志级别输出 i440FX 调试信息
 *
 * lvl 取 ERR/INFO/DEBUG/VERBOSE 之一，与 i440fx_default_log_lvl 比较后
 * 决定是否打印；输出会自动附带函数名与行号。
 */
#define I440FX_LOG(lvl, fmt, args...)                                                                                                                \
    do {                                                                                                                                             \
        if (I440FX_LOG_##lvl <= i440fx_default_log_lvl) {                                                                                            \
            vmm_printf("(%s:%d) " fmt, __func__, __LINE__, ##args);                                                                                  \
        }                                                                                                                                            \
    } while (0);

/**
 * @brief i440FX 设备寄存器影子结构
 */
typedef struct i440fx_dev_registers {
    uint16_t pmc_cfg;      /**< PMC 配置寄存器（当前模拟逻辑未使用） */
    uint8_t  pam_regs[7];  /**< PAM0~PAM6 影子内存控制寄存器值 */
} i440fx_dev_registers_t;

/**
 * @brief i440FX 模拟器设备状态
 */
struct i440fx_state {
    vmm_mutex_t                 lock; /**< 保护地址空间通知回调的互斥锁 */
    struct vmm_guest           *guest; /**< 所属客户机 */
    vmm_device_tree_node_t     *node; /**< 对应的设备树节点 */
    struct pci_host_controller *controller; /**< PCI 主机控制器（即 PMC） */
    i440fx_dev_registers_t      dev_regs; /**< 设备寄存器影子值 */
    vmm_notifier_block_t        guest_address_space_client; /**< 客户机地址空间事件通知块 */
    uint32_t                    conf_add; /**< 配置地址寄存器（对应 0xCF8） */
    uint32_t                    conf_data; /**< 配置数据寄存器影子（对应 0xCFC，当前未使用） */
};

/**
 * @brief          读取 PMC（PCI 主控制器）配置空间
 *
 * @param[in]      pci_class   PCI 类指针（本驱动中即主机控制器）
 * @param[in]      reg_offset  配置空间字节偏移
 *
 * @return         偏移位于 PAM0~PAM6（0x59~0x5f）时返回对应的 PAM
 *                 寄存器值；其余偏移打印告警并返回 -1（按 uint32_t
 *                 即 0xFFFFFFFF）
 */
static uint32_t i440fx_config_read(struct pci_class *pci_class, uint16_t reg_offset)
{
    struct pci_host_controller *pcntrl = (struct pci_host_controller *)pci_class;
    struct i440fx_state        *s      = container_of(&pcntrl, struct i440fx_state, controller);

    switch (reg_offset) {
        case I440FX_PMC_CS_PAM0 ... I440FX_PMC_CS_PAM6:
            vmm_printf("[%s]: Read from PAM%d\n", __func__, (reg_offset - I440FX_PMC_CS_PAM0));
            return s->dev_regs.pam_regs[reg_offset - I440FX_PMC_CS_PAM0];

        default:
            vmm_printf("[%s]: Read from register %d is not supported\n", __func__, reg_offset);
            return -1;
    }

    return -1;
}

/**
 * @brief          写入 PMC 配置空间
 *
 * @param[in]      pci_class   PCI 类指针（本驱动中即主机控制器）
 * @param[in]      reg_offset  配置空间字节偏移
 * @param[in]      data        待写入的数据
 *
 * @return         始终返回 VMM_OK
 *
 * @note           具体写逻辑当前被 `#if 0` 屏蔽，为待完善的桩函数
 */
static int i440fx_config_write(struct pci_class *pci_class, uint16_t reg_offset, uint32_t data)
{
#if 0 /* FIXME: populate this when i440fx is revisited. */
    struct pci_host_controller *pcntrl = (struct pci_host_controller *)pci_class;
    struct i440fx_state *s = container_of(&pcntrl, struct i440fx_state, controller);

    switch(reg_offset) {
    }

#endif
    return VMM_OK;
}

/**
 * @brief          写配置地址寄存器 conf_add（对应 0xCF8 端口行为）
 *
 * @param[in,out]  s        i440FX 状态结构指针
 * @param[in]      addr     被访问的端口偏移（当前未使用）
 * @param[in]      src_mask 字节保留掩码（当前未使用）
 * @param[in]      val      写入的配置地址值
 *
 * @return         始终返回 VMM_OK
 *
 * @note           不区分写入宽度，val 整体覆盖 s->conf_add
 */
static int i440fx_reg_write(struct i440fx_state *s, uint32_t addr, uint32_t src_mask, uint32_t val)
{
    s->conf_add = val;

    return VMM_OK;
}

/**
 * @brief          读配置数据寄存器（conf_addr/conf_data 机制）
 *
 * @param[in]      s     i440FX 状态结构指针
 * @param[in]      addr  被访问的端口偏移：0 表示直接读 conf_add 本身
 * @param[out]     dst   存放读出数据的指针
 * @param[in]      size  访问宽度（字节数），透传给配置空间读接口
 *
 * @return         始终返回 VMM_OK
 *
 * @details        addr 为 0 时返回 s->conf_add；否则当 conf_add 的 bit31
 *                 （启用位）为 1 时，从中解析出 bus/dev/func/寄存器偏移：
 *                 bus 与 dev 均为 0 的访问落到 PMC 自身（func 非 0 时
 *                 *dst 写 0xFFFFFFFF，因为 PMC 是单功能设备），其余情况
 *                 按 bus/dev 查找 PCI 设备并读取其配置空间，未找到设备
 *                 时 *dst 写 0xffff。
 *
 * @note           conf_add 的 bit31 为 0 时不会写 *dst（保持调用者旧值）
 */
static int i440fx_reg_read(struct i440fx_state *s, uint32_t addr, uint32_t *dst, uint32_t size)
{
    uint16_t           bus, dev, func, reg_offs;
    struct pci_device *pdev;

    /*
     * If guest is reading from command register,
     * then its probing if PCI is supported or not.
     */
    if (!addr) {
        *dst = s->conf_add;
        return VMM_OK;
    }

    if (s->conf_add & 0x80000000) {
        bus      = (s->conf_add >> 16) & 0xff;
        dev      = (s->conf_add >> 11) & 0x1f;
        func     = (s->conf_add >> 8) & 0x7;
        reg_offs = (s->conf_add) & 0xfc;

        /* if bus and dev are 0, its bound to PMC */
        if (bus == 0 && dev == 0) {
            /* PMC is not a multi-function device */
            if (func) {
                *dst = 0xFFFFFFFFUL;
            } else {
                *dst = pci_emu_config_space_read((struct pci_class *)s->controller, reg_offs, size);
            }
        } else {
            if (pci_emu_find_pci_device(s->controller, bus, dev, &pdev) != VMM_OK) {
                *dst = 0xffff;
                return VMM_OK;
            }

            *dst = pci_emu_config_space_read((struct pci_class *)pdev, reg_offs, size);
        }
    }

    return VMM_OK;
}

/**
 * @brief          i440FX 设备复位回调
 *
 * @param[in]      edev  模拟设备指针（当前未使用）
 *
 * @return         始终返回 VMM_OK（空实现）
 */
static int i440fx_emulator_reset(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/**
 * @brief          以 8 位宽度读取 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[out]     dst     读出的寄存器值低 8 位
 *
 * @return         i440fx_reg_read 的返回码；成功时 *dst 被更新，失败时不变
 */
static int i440fx_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = i440fx_reg_read(edev->private, offset, &regval, 1);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          以 16 位宽度读取 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[out]     dst     读出的寄存器值低 16 位
 *
 * @return         i440fx_reg_read 的返回码；成功时 *dst 被更新，失败时不变
 */
static int i440fx_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = i440fx_reg_read(edev->private, offset, &regval, 2);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          以 32 位宽度读取 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[out]     dst     读出的 32 位寄存器值（直接透传）
 *
 * @return         i440fx_reg_read 的返回码
 */
static int i440fx_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return i440fx_reg_read(edev->private, offset, dst, 4);
}

/**
 * @brief          以 8 位宽度写入 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[in]      src     写入的 8 位数据
 *
 * @return         i440fx_reg_write 的返回码
 *
 * @note           传入的字节掩码在 i440fx_reg_write 中未被使用
 */
static int i440fx_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return i440fx_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          以 16 位宽度写入 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[in]      src     写入的 16 位数据
 *
 * @return         i440fx_reg_write 的返回码
 *
 * @note           传入的字节掩码在 i440fx_reg_write 中未被使用
 */
static int i440fx_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return i440fx_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          以 32 位宽度写入 i440FX 配置端口
 *
 * @param[in]      edev    模拟设备指针，其 private 为 i440fx_state
 * @param[in]      offset  端口偏移
 * @param[in]      src     写入的 32 位数据
 *
 * @return         i440fx_reg_write 的返回码
 */
static int i440fx_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return i440fx_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          客户机地址空间事件通知回调
 *
 * @param[in]      nb    通知块指针（内嵌于 i440fx_state）
 * @param[in]      evt   事件类型
 * @param[in]      data  事件附带数据（当前未使用）
 *
 * @return         收到 RESET 事件且 PCI 控制器注册成功时返回 NOTIFY_OK；
 *                 其它事件或注册失败时返回 NOTIFY_DONE
 *
 * @details        在客户机地址空间重置事件中调用
 *                 pci_emu_register_controller() 将 PMC 控制器挂接到
 *                 设备树节点与 guest 上，整个过程持有 s->lock。
 */
static int i440fx_guest_address_space_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    int                  ret = NOTIFY_DONE;
    int                  rc;
    struct i440fx_state *i440fx = container_of(nb, struct i440fx_state, guest_address_space_client);

    vmm_mutex_lock(&i440fx->lock);

    switch (evt) {
        case VMM_GUEST_ADDRESS_SPACE_EVENT_RESET:
            if ((rc = pci_emu_register_controller(i440fx->node, i440fx->guest, i440fx->controller)) != VMM_OK) {
                I440FX_LOG(LVL_ERR, "Failed to attach PCI controller.\n");
                goto _failed;
            }

            ret = NOTIFY_OK;
            break;

        default:
            break;
    }

_failed:
    vmm_mutex_unlock(&i440fx->lock);

    return ret;
}

/**
 * @brief          i440FX 模拟器设备探测与初始化
 *
 * @param[in]      guest  客户机指针
 * @param[in,out]  edev   模拟设备；成功后其 private 指向新建状态
 * @param[in]      eid    设备树匹配项（当前未使用）
 *
 * @return         成功返回 VMM_OK；状态或控制器分配失败、总线挂接失败、
 *                 设备树 nr_buses 读取失败或名称拼接溢出时返回错误码
 *
 * @details        分配 i440fx_state 与 PCI 主机控制器，初始化 PMC 配置
 *                 头（Intel 82441、桥类、修订 2）并挂接 config_read/write
 *                 回调；PAM0/PAM5/PAM6 预置 0x33 使能 BIOS 读写，其余
 *                 PAM 为 0；按设备树 nr_buses 逐一挂接 PCI 总线，最后
 *                 注册客户机地址空间事件通知客户端。
 *
 * @note           可疑点：控制器内存分配失败的分支未修改 rc，仍会以
 *                 VMM_OK 返回，调用方无法感知失败
 */
static int i440fx_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                  rc = VMM_OK, i;
    char                 name[64];
    struct i440fx_state *s;
    struct pci_class *class;

    s = vmm_zalloc(sizeof(struct i440fx_state));

    if (!s) {
        I440FX_LOG(LVL_ERR, "Failed to allocate i440fx's state.\n");
        rc = VMM_ERR_FAIL;
        goto _failed;
    }

    s->node                 = edev->node;
    s->guest                = guest;
    s->dev_regs.pam_regs[0] = 0x33; /* BIOS read/write enable */
    s->dev_regs.pam_regs[1] = 0x0;  /* no read/write */
    s->dev_regs.pam_regs[2] = 0x0;
    s->dev_regs.pam_regs[3] = 0x0;
    s->dev_regs.pam_regs[4] = 0x0;
    s->dev_regs.pam_regs[5] = 0x33;
    s->dev_regs.pam_regs[6] = 0x33; /* read/write enable to BIOS extension */
    s->controller           = vmm_zalloc(sizeof(struct pci_host_controller));

    if (!s->controller) {
        I440FX_LOG(LVL_ERR, "Failed to allocate pci host contoller for i440fx.\n");
        goto _failed;
    }

    INIT_MUTEX(&s->lock);
    INIT_LIST_HEAD(&s->controller->head);
    INIT_LIST_HEAD(&s->controller->attached_buses);

    /* initialize class */
    class = (struct pci_class *)s->controller;
    INIT_SPIN_LOCK(&class->lock);
    class->conf_header.vendor_id = PCI_VENDOR_ID_INTEL;
    class->conf_header.device_id = PCI_DEVICE_ID_INTEL_82441;
    class->conf_header.class     = PCI_BASE_CLASS_BRIDGE;
    class->conf_header.revision  = 2;
    class->config_read           = i440fx_config_read;
    class->config_write          = i440fx_config_write;

    rc                           = vmm_device_tree_read_u32(edev->node, "nr_buses", &s->controller->nr_buses);

    if (rc) {
        I440FX_LOG(LVL_ERR, "Failed to get fifo size in guest DTS.\n");
        goto _failed;
    }

    I440FX_LOG(LVL_VERBOSE, "%s: %d busses on this controller.\n", __func__, s->controller->nr_buses);

    for (i = 0; i < s->controller->nr_buses; i++) {
        if ((rc = pci_emu_attach_new_pci_bus(s->controller, i)) != VMM_OK) {
            I440FX_LOG(LVL_ERR, "Failed to attach PCI bus %d\n", i + 1);
            goto _failed;
        }
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto _failed;
    }

    edev->private                               = s;

    s->guest_address_space_client.notifier_call = &i440fx_guest_address_space_notification;
    s->guest_address_space_client.priority      = 0;

    vmm_guest_address_space_register_client(&s->guest_address_space_client);

    I440FX_LOG(LVL_VERBOSE, "Success.\n");

    goto _done;

_failed:

    if (s && s->controller) {
        vmm_free(s->controller);
    }

    if (s) {
        vmm_free(s);
    }

_done:
    return rc;
}

/**
 * @brief          i440FX 模拟器设备移除回调
 *
 * @param[in]      edev  模拟设备指针（当前未使用）
 *
 * @return         始终返回 VMM_OK
 *
 * @note           空实现：probe 分配的状态与通知客户端不会在此释放
 */
static int i440fx_emulator_remove(vmm_emulate_device_t *edev)
{
    // struct i440fx_state *s = edev->private;

    return VMM_OK;
}

/** @brief 设备树匹配表：type 为 pci-host-controller、compatible 为 i440fx */
static struct vmm_device_tree_nodeid i440fx_emuid_table[] = {
    {
     .type       = "pci-host-controller",
     .compatible = "i440fx",
     },
    {/* end of list */                                  },
};

/** @brief i440FX 模拟器操作表，端口读写按 8/16/32 位宽度分发到 reg_read/reg_write */
static vmm_emulator_t i440fx_emulator = {
    .name        = "i440fx_emulator",
    .match_table = i440fx_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = i440fx_emulator_probe,
    .read8       = i440fx_emulator_read8,
    .write8      = i440fx_emulator_write8,
    .read16      = i440fx_emulator_read16,
    .write16     = i440fx_emulator_write16,
    .read32      = i440fx_emulator_read32,
    .write32     = i440fx_emulator_write32,
    .reset       = i440fx_emulator_reset,
    .remove      = i440fx_emulator_remove,
};

/**
 * @brief          模块初始化：注册 i440FX 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的返回码
 */
static int __init i440fx_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&i440fx_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit i440fx_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&i440fx_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
