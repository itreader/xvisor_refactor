/**
 * Copyright (c) 2015 Pranavkumar Sawargaonkar.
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
 * @file gpex.c
 * @author Pranavkumar Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief 通用 PCIe 主机控制器模拟器
 *
 * @details 本文件实现符合 ACPI 规范的 pci-host-generic（ECAM）主机控制器模型：
 *          guest 以 MMIO 方式访问配置空间，写入时高位编码总线号与 devfn、
 *          低 PCI_CONFIG_SPACE_SIZE 字节编码配置寄存器偏移；模拟器据此定位
 *          pci_emu_core 挂载的 PCI 设备，并把访问转发到该设备的配置空间读写
 *          回调。控制器自身的类型码为 Red Hat PCIe Host Bridge。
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

/** 本模块初始化优先级：必须晚于 pci_emu_core 注册完成 */
#define GPEX_EMU_IPRIORITY (PCI_EMU_CORE_IPRIORITY + 1)

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC        "Generic PCIe Host Emulator"
#define MODULE_AUTHOR      "Pranavkumar Sawargaonkar"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   GPEX_EMU_IPRIORITY
#define MODULE_INIT        gpex_emulator_init
#define MODULE_EXIT        gpex_emulator_exit

/** @name 日志级别（取值由低到高，数值越大输出越详细）
 *  @{
 */
enum {
    GPEX_LOG_LVL_ERR,     /**<  仅输出错误 */
    GPEX_LOG_LVL_INFO,    /**<  输出信息及以上 */
    GPEX_LOG_LVL_DEBUG,   /**<  输出调试及以上 */
    GPEX_LOG_LVL_VERBOSE  /**<  输出全部细节 */
};
/** @} */

/** 当前生效的日志级别阈值，GPEX_LOG 只在条目级别不大于该值时输出 */
static int gpex_default_log_lvl = GPEX_LOG_LVL_VERBOSE;

/**
 * @brief 按级别输出 gpex 调试信息，自动附带函数名与行号
 *
 * @details lvl 为 ERR/INFO/DEBUG/VERBOSE 之一，与 GPEX_LOG_LVL_* 拼接后同
 *          gpex_default_log_lvl 比较；不满足阈值时整条打印被跳过。
 * @note    宏展开本身已含结尾分号，调用处再加分号会产生一条空语句。
 */
#define GPEX_LOG(lvl, fmt, args...)                                                                                                                  \
    do {                                                                                                                                             \
        if (GPEX_LOG_##lvl <= gpex_default_log_lvl) {                                                                                                \
            vmm_printf("(%s:%d) " fmt, __func__, __LINE__, ##args);                                                                                  \
        }                                                                                                                                            \
    } while (0);

/**
 * @brief 通用 PCIe 主机控制器模拟器的实例状态
 */
struct gpex_state {
    vmm_mutex_t                 lock;        /**<  保护控制器注册/注销过程的互斥锁 */
    struct vmm_guest           *guest;       /**<  所属客户机 */
    vmm_device_tree_node_t     *node;        /**<  本设备对应的设备树节点 */
    struct pci_host_controller *controller;  /**<  被模拟的 PCI 主机控制器对象 */
};

/**
 * @brief          主机控制器自身的配置空间读取回调
 *
 * @param[in]      pci_class  PCI 类指针（主机控制器内嵌的 class），当前未使用
 * @param[in]      reg_offset 配置寄存器偏移，当前未使用
 *
 * @return         固定返回 0，即控制器配置空间读出的内容为 0
 *
 * @note           MSI/MSI-X 相关能力尚未实现（源码中标记为 TBD）。
 */
static uint32_t gpex_config_read(struct pci_class *pci_class, uint16_t reg_offset)
{
    /* TBD: Handle MSI/MSI-X */
    return 0;
}

/**
 * @brief          主机控制器自身的配置空间写入回调
 *
 * @param[in]      pci_class  PCI 类指针（主机控制器内嵌的 class），当前未使用
 * @param[in]      reg_offset 配置寄存器偏移，当前未使用
 * @param[in]      data       待写入的配置数据，当前未使用
 *
 * @return         固定返回 VMM_OK，写入总被接受且不产生任何效果
 */
static int gpex_config_write(struct pci_class *pci_class, uint16_t reg_offset, uint32_t data)
{
    return VMM_OK;
}

/**
 * @brief          把一次 ECAM 配置写请求转发给目标 PCI 设备
 *
 * @param[in]      s         gpex 状态指针，提供其管理的主机控制器
 * @param[in]      addr      配置访问地址：bit23-16 为总线号、bit15-8 为 devfn、
 *                           低 8 位为配置空间偏移
 * @param[in]      src_mask  保留位掩码，本函数未使用（不做位域合并）
 * @param[in]      val       待写入配置空间的 32 位数据
 *
 * @return         VMM_OK 表示已写入设备配置空间；VMM_ERR_FAIL 表示按地址
 *                 未找到 PCI 设备或设备回调返回失败
 */
static int gpex_reg_write(struct gpex_state *s, uint32_t addr, uint32_t src_mask, uint32_t val)
{
    struct pci_device *pdev;
    uint32_t           config_addr;
    int                ret = VMM_OK;

    pdev                   = pci_emu_pci_dev_find_by_addr(s->controller, addr);

    if (!pdev) {
        ret = VMM_ERR_FAIL;
        goto exit;
    }

    config_addr = addr & (PCI_CONFIG_SPACE_SIZE - 1);

    ret         = pci_emu_config_space_write(PCI_DEVICE_TO_CLASS(pdev), config_addr, val);

exit:
    return ret;
}

/**
 * @brief          把一次 ECAM 配置读请求转发给目标 PCI 设备
 *
 * @param[in]      s    gpex 状态指针，提供其管理的主机控制器
 * @param[in]      addr 配置访问地址：bit23-16 为总线号、bit15-8 为 devfn、
 *                       低 8 位为配置空间偏移
 * @param[out]     dst  读出结果；未找到设备时被填为 0xFFFF 且返回失败
 * @param[in]      size 读取宽度（字节数），透传给设备配置空间读取回调
 *
 * @return         VMM_OK 表示读取成功；VMM_ERR_FAIL 表示按地址未找到 PCI 设备
 *
 * @note           与写路径不同，本函数在未命中设备时不会调用设备的读取回调。
 */
static int gpex_reg_read(struct gpex_state *s, uint32_t addr, uint32_t *dst, uint32_t size)
{
    struct pci_device *pdev;
    uint32_t           config_addr;
    int                ret = VMM_OK;

    pdev                   = pci_emu_pci_dev_find_by_addr(s->controller, addr);

    if (!pdev) {
        *dst = 0xFFFF;
        ret  = VMM_ERR_FAIL;
        goto exit;
    }

    config_addr = addr & (PCI_CONFIG_SPACE_SIZE - 1);
    *dst        = pci_emu_config_space_read(PCI_DEVICE_TO_CLASS(pdev), config_addr, size);

exit:
    return ret;
}

/**
 * @brief          模拟器复位回调
 *
 * @param[in]      edev 被复位的模拟设备，本函数未使用
 *
 * @return         固定返回 VMM_OK；控制器与已挂载设备的状态实际均不做清理
 */
static int gpex_emulator_reset(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/**
 * @brief          以 8 位宽度读取 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_read 的 addr）
 * @param[out]     dst    读取结果，仅低 8 位有效；读取失败时不被修改
 *
 * @return         VMM_OK 表示成功，否则为 gpex_reg_read() 返回的错误码
 */
static int gpex_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = gpex_reg_read(edev->private, offset, &regval, 1);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          以 16 位宽度读取 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_read 的 addr）
 * @param[out]     dst    读取结果，仅低 16 位有效；读取失败时不被修改
 *
 * @return         VMM_OK 表示成功，否则为 gpex_reg_read() 返回的错误码
 */
static int gpex_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = gpex_reg_read(edev->private, offset, &regval, 2);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          以 32 位宽度读取 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_read 的 addr）
 * @param[out]     dst    读取结果，直接由 gpex_reg_read() 填充；失败时为 0xFFFF
 *
 * @return         VMM_OK 表示成功，VMM_ERR_FAIL 表示未找到目标 PCI 设备
 */
static int gpex_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return gpex_reg_read(edev->private, offset, dst, 4);
}

/**
 * @brief          以 8 位宽度写 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_write 的 addr）
 * @param[in]      src    写入的字节，作为 val 的低 8 位传给 gpex_reg_write()
 *
 * @return         VMM_OK 表示成功，否则为 gpex_reg_write() 返回的错误码
 *
 * @note           此处传入的 0xFFFFFF00 屏蔽掩码在下游未被使用，故实际为整值写入。
 */
static int gpex_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return gpex_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          以 16 位宽度写 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_write 的 addr）
 * @param[in]      src    写入的半字，作为 val 的低 16 位传给 gpex_reg_write()
 *
 * @return         VMM_OK 表示成功，否则为 gpex_reg_write() 返回的错误码
 *
 * @note           此处传入的 0xFFFF0000 屏蔽掩码在下游未被使用，故实际为整值写入。
 */
static int gpex_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return gpex_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          以 32 位宽度写 PCI 配置空间
 *
 * @param[in]      edev   模拟设备，其 private 指向 gpex 状态
 * @param[in]      offset ECAM 配置访问地址（含义同 gpex_reg_write 的 addr）
 * @param[in]      src    写入的完整 32 位配置数据
 *
 * @return         VMM_OK 表示成功，VMM_ERR_FAIL 表示未找到目标 PCI 设备
 */
static int gpex_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return gpex_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          探测设备树节点并实例化一个通用 PCIe 主机控制器
 *
 * @param[in]      guest 拥有该模拟设备的客户机
 * @param[in,out]  edev  模拟设备；成功时其 private 指向新建的 gpex 状态
 * @param[in]      eid   命中的设备树匹配表项，本函数未直接使用（节点取自 edev）
 *
 * @return         VMM_OK 表示控制器注册成功；VMM_ERR_FAIL 表示内存分配或
 *                 总线挂载、控制器注册失败；VMM_ERR_OVERFLOW 表示拼接的
 *                 控制器名称超过 64 字节
 *
 * @details        依次完成：分配 gpex_state 与 pci_host_controller、初始化
 *                 锁与链表、把控制器 class 填成 Red Hat PCIe Host Bridge 并
 *                 挂上 gpex_config_read()/gpex_config_write() 回调、从设备树
 *                 读取 nr_buses 并逐条挂载 PCI 总线，最后在 s->lock 保护下
 *                 向 pci_emu_core 注册控制器。
 *
 * @note           失败路径统一汇入 _failed：此时 edev->private 尚未设置，
 *                 由本函数释放已分配的 controller 与 state。
 */
static int gpex_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                rc = VMM_OK, i;
    char               name[64];
    struct gpex_state *s;
    struct pci_class *class;

    s = vmm_zalloc(sizeof(struct gpex_state));

    if (!s) {
        GPEX_LOG(LVL_ERR, "Failed to allocate gpex state.\n");
        rc = VMM_ERR_FAIL;
        goto _failed;
    }

    s->node       = edev->node;
    s->guest      = guest;
    s->controller = vmm_zalloc(sizeof(struct pci_host_controller));

    if (!s->controller) {
        GPEX_LOG(
            LVL_ERR, "Failed to allocate pci host contoller"
                     "for gpex.\n");
        goto _failed;
    }

    INIT_MUTEX(&s->lock);
    INIT_LIST_HEAD(&s->controller->head);
    INIT_LIST_HEAD(&s->controller->attached_buses);
    INIT_SPIN_LOCK(&s->controller->lock);

    /* initialize class */
    class = PCI_CONTROLLER_TO_CLASS(s->controller);

    INIT_SPIN_LOCK(&class->lock);
    class->conf_header.vendor_id = PCI_VENDOR_ID_REDHAT;
    class->conf_header.device_id = PCI_DEVICE_ID_REDHAT_PCIE_HOST;
    class->config_read           = gpex_config_read;
    class->config_write          = gpex_config_write;

    rc                           = vmm_device_tree_read_u32(edev->node, "nr_buses", &s->controller->nr_buses);

    if (rc) {
        GPEX_LOG(LVL_ERR, "Failed to get fifo size in guest DTS.\n");
        goto _failed;
    }

    GPEX_LOG(LVL_VERBOSE, "%s: %d busses on this controller.\n", __func__, s->controller->nr_buses);

    for (i = 0; i < s->controller->nr_buses; i++) {
        if ((rc = pci_emu_attach_new_pci_bus(s->controller, i)) != VMM_OK) {
            GPEX_LOG(LVL_ERR, "Failed to attach PCI bus %d\n", i + 1);
            goto _failed;
        }
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto _failed;
    }

    edev->private = s;

    vmm_mutex_lock(&s->lock);

    if ((rc = pci_emu_register_controller(s->node, s->guest, s->controller)) != VMM_OK) {
        GPEX_LOG(LVL_ERR, "Failed to attach PCI controller.\n");
        goto _controller_failed;
    }

    vmm_mutex_unlock(&s->lock);

    GPEX_LOG(LVL_VERBOSE, "Success.\n");

    goto _done;

_controller_failed:
    vmm_mutex_unlock(&s->lock);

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
 * @brief          移除（卸载）gpex 主机控制器模拟设备
 *
 * @param[in]      edev 待移除的模拟设备，本函数未使用
 *
 * @return         固定返回 VMM_OK
 *
 * @note           probe 时分配的 gpex_state、pci_host_controller 以及已注册的
 *                 控制器在此均未释放或注销，属于实现缺口。
 */
static int gpex_emulator_remove(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/** gpex 匹配的设备树节点：通用（cam/ecam）PCI 主机控制器兼容串 */
static struct vmm_device_tree_nodeid gpex_emuid_table[] = {
    {
     .type       = "pci-host-controller",
     .compatible = "pci-host-cam-generic",
     },
    {.type = "pci-host-controller", .compatible = "pci-host-ecam-generic"},
    {/* end of list */},
};

/** gpex 向设备模拟框架注册的模拟器描述符（ECAM 访问入口） */
static vmm_emulator_t gpex_emulator = {
    .name        = "pci-host-generic",
    .match_table = gpex_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,  // ??
    .probe       = gpex_emulator_probe,
    .read8       = gpex_emulator_read8,
    .write8      = gpex_emulator_write8,
    .read16      = gpex_emulator_read16,
    .write16     = gpex_emulator_write16,
    .read32      = gpex_emulator_read32,
    .write32     = gpex_emulator_write32,
    .reset       = gpex_emulator_reset,
    .remove      = gpex_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 gpex 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的结果，VMM_OK 表示注册成功
 */
static int __init gpex_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&gpex_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit gpex_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&gpex_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
