/*
 * Copyright (C) 2004 Matthew Wilcox <matthew@wil.cx>
 * Copyright (C) 2004 Intel Corp.
 *
 * This code is released under the GNU General Public License version 2.
 */

/**
 * mmconfig.c - Low-level direct PCI config space access via MMCONFIG
 *
 * @file mmconfig_32.c
 * @brief 32 位 x86 下基于固定映射的 MMCONFIG 配置空间访问实现
 *
 * @details 通过 FIX_PCIE_MCFG 固定映射（fix_to_virt）访问 PCI Express
 *          MMCONFIG 扩展配置空间：每次访问先用 pci_mmconfig_lookup() 取得该
 *          段/总线对应的区域物理基地址，再由 pci_exp_set_dev_base() 拼出设备
 *          配置空间基址并刷新固定映射（缓存上次访问的设备基址与 CPU 号，
 *          仅在变化时重设），最后经 mmio_config_read 与 mmio_config_write
 *          系列函数完成 1/2/4 字节
 *          读写。整组操作以 RCU 读锁与 pci_config_lock 自旋锁保护，并向
 *          raw_pci_ext_ops 注册为 pci_mmcfg 操作表。
 *          与 mmconfig_64.c 全量映射的做法不同，本实现一次只映射一个设备，
 *          因此多 CPU 并发访问需要串行化。
 *
 * 本文件为 Linux 内核 PCI 框架（arch/x86/pci/mmconfig_32.c）的派生作品。
 */

#include <asm/e820.h>
#include <asm/pci_x86.h>
#include <linux/init.h>
#include <linux/pci.h>
#include <linux/rcupdate.h>

/* Assume systems with more busses have correct MCFG */
/** @brief FIX_PCIE_MCFG 固定映射对应的 MMCONFIG 虚拟地址，随设备基址切换 */
#define mmcfg_virt_addr ((void __iomem *)fix_to_virt(FIX_PCIE_MCFG))

/* The base address of the last MMCONFIG device accessed */
/** @brief 最近一次经固定映射访问的设备配置空间基址，用于避免重复设置映射 */
static uint32_t mmcfg_last_accessed_device;
/** @brief 最近一次访问 MMCONFIG 的 CPU 号，与设备基址共同构成映射缓存 */
static int      mmcfg_last_accessed_cpu;

/*
 * Functions for accessing PCI configuration space with MMCONFIG accesses
 */
/**
 * @brief 查询指定 PCI 段/总线对应 MMCONFIG 区域的物理基地址
 *
 * @param[in] seg   PCI 段号
 * @param[in] bus   总线号
 * @param[in] devfn 设备与功能号组合（本实现未使用，仅为接口一致保留）
 *
 * @return 找到对应 MMCONFIG 区域时返回其物理基地址，否则返回 0
 *
 * @note 在 RCU 读临界区内调用 pci_mmconfig_lookup 查找全局链表
 */
static uint32_t get_base_addr(uint32_t seg, int bus, unsigned devfn)
{
    struct pci_mmcfg_region *cfg = pci_mmconfig_lookup(seg, bus);

    if (cfg) {
        return cfg->address;
    }

    return 0;
}

/*
 * This is always called under pci_config_lock
 */
/**
 * @brief 将目标设备配置空间基址设置到 FIX_PCIE_MCFG 固定映射
 *
 * @param[in] base   MMCONFIG 区域物理基地址
 * @param[in] bus    总线号
 * @param[in] devfn  设备与功能号组合
 *
 * @note 拼出 dev_base 后与上次访问的设备基址及 CPU 号比较，仅当
 *       其一变化时才刷新固定映射并更新缓存；调用者须持有 pci_config_lock
 */
static void pci_exp_set_dev_base(uint32_t base, int bus, int devfn)
{
    uint32_t dev_base = base | PCI_MMCFG_BUS_OFFSET(bus) | (devfn << 12);
    int      cpu      = smp_processor_id();

    if (dev_base != mmcfg_last_accessed_device || cpu != mmcfg_last_accessed_cpu) {
        mmcfg_last_accessed_device = dev_base;
        mmcfg_last_accessed_cpu    = cpu;
        set_fixmap_nocache(FIX_PCIE_MCFG, dev_base);
    }
}

/**
 * @brief 通过 MMCONFIG 固定映射读取 PCI 扩展配置空间
 *
 * @param[in]  seg   PCI 段号
 * @param[in]  bus   总线号
 * @param[in]  devfn 设备与功能号组合
 * @param[in]  reg   配置空间寄存器偏移（可达 4096 字节）
 * @param[in]  len   访问宽度，仅 1/2/4 字节有效
 * @param[out] value 输出读回的配置数据
 *
 * @return 成功返回 0；bus/devfn/reg 越界或段内无 MMCONFIG 区域时
 *         将 *value 置为 -1 并返回 -EINVAL
 *
 * @note len 为 1/2/4 之外的值时不写入 *value 也返回 0；整个访问在
 *       RCU 读锁与 pci_config_lock 自旋锁保护下进行
 */
static int pci_mmcfg_read(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    uint64_t flags;
    uint32_t base;

    if ((bus > 255) || (devfn > 255) || (reg > 4095)) {
    err:
        *value = -1;
        return -EINVAL;
    }

    rcu_read_lock();
    base = get_base_addr(seg, bus, devfn);

    if (!base) {
        rcu_read_unlock();
        goto err;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    pci_exp_set_dev_base(base, bus, devfn);

    switch (len) {
        case 1:
            *value = mmio_config_readb(mmcfg_virt_addr + reg);
            break;

        case 2:
            *value = mmio_config_readw(mmcfg_virt_addr + reg);
            break;

        case 4:
            *value = mmio_config_readl(mmcfg_virt_addr + reg);
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);
    rcu_read_unlock();

    return 0;
}

/**
 * @brief 通过 MMCONFIG 固定映射写入 PCI 扩展配置空间
 *
 * @param[in] seg   PCI 段号
 * @param[in] bus   总线号
 * @param[in] devfn 设备与功能号组合
 * @param[in] reg   配置空间寄存器偏移（可达 4096 字节）
 * @param[in] len   访问宽度，仅 1/2/4 字节有效
 * @param[in] value 待写入的配置数据
 *
 * @return 成功返回 0；bus/devfn/reg 越界或段内无 MMCONFIG 区域时
 *         返回 -EINVAL
 *
 * @note len 为 1/2/4 之外的值时不执行任何写入也返回 0；整个访问在
 *       RCU 读锁与 pci_config_lock 自旋锁保护下进行
 */
static int pci_mmcfg_write(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    uint64_t flags;
    uint32_t base;

    if ((bus > 255) || (devfn > 255) || (reg > 4095)) {
        return -EINVAL;
    }

    rcu_read_lock();
    base = get_base_addr(seg, bus, devfn);

    if (!base) {
        rcu_read_unlock();
        return -EINVAL;
    }

    raw_spin_lock_irq_save(&pci_config_lock, flags);

    pci_exp_set_dev_base(base, bus, devfn);

    switch (len) {
        case 1:
            mmio_config_writeb(mmcfg_virt_addr + reg, value);
            break;

        case 2:
            mmio_config_writew(mmcfg_virt_addr + reg, value);
            break;

        case 4:
            mmio_config_writel(mmcfg_virt_addr + reg, value);
            break;
        default:
            break;
    }

    raw_spin_unlock_irq_restore(&pci_config_lock, flags);
    rcu_read_unlock();

    return 0;
}

/**
 * @brief 基于固定映射的 MMCONFIG 扩展配置空间访问操作表
 *
 * @details 由 pci_mmcfg_arch_init() 赋值给 raw_pci_ext_ops，供 PCI 核心
 *          以读写配置空间的方式访问 4096 字节扩展配置空间。
 */
const struct pci_raw_ops pci_mmcfg = {
    .read  = pci_mmcfg_read,
    .write = pci_mmcfg_write,
};

/**
 * @brief 初始化架构层 MMCONFIG 扩展配置访问
 *
 * @return 恒返回 1 表示初始化成功
 *
 * @note 打印提示信息后将 raw_pci_ext_ops 指向本文件的 pci_mmcfg 操作表
 */
int __init pci_mmcfg_arch_init(void)
{
    printk(KERN_INFO "PCI: Using MMCONFIG for extended config space\n");
    raw_pci_ext_ops = &pci_mmcfg;
    return 1;
}

/**
 * @brief 释放架构层 MMCONFIG 资源（32 位实现为空操作）
 *
 * @note 本实现经固定映射访问 MMCONFIG，无需释放动态映射资源
 */
void __init pci_mmcfg_arch_free(void) {}

/**
 * @brief 映射指定 MMCONFIG 区域（32 位实现无需显式映射）
 *
 * @param[in] cfg 待映射的 MMCONFIG 区域指针（本实现未使用）
 *
 * @return 恒返回 0 表示成功
 */
int pci_mmcfg_arch_map(struct pci_mmcfg_region *cfg)
{
    return 0;
}

/**
 * @brief 解除指定 MMCONFIG 区域的映射并失效缓存条目
 *
 * @param[in] cfg 待解除映射的 MMCONFIG 区域指针（本实现未使用）
 *
 * @note 持有 pci_config_lock 将 mmcfg_last_accessed_device 清零，
 *       使下次访问强制重建固定映射
 */
void pci_mmcfg_arch_unmap(struct pci_mmcfg_region *cfg)
{
    uint64_t flags;

    /* Invalidate the cached mmcfg map entry. */
    raw_spin_lock_irq_save(&pci_config_lock, flags);
    mmcfg_last_accessed_device = 0;
    raw_spin_unlock_irq_restore(&pci_config_lock, flags);
}
