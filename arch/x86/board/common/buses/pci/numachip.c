/**
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file "COPYING" in the main directory of this archive
 * for more details.
 *
 * Numascale NumaConnect-specific PCI code
 *
 * Copyright (C) 2012 Numascale AS. All rights reserved.
 *
 * Send feedback to <support@numascale.com>
 *
 * PCI accessor functions derived from mmconfig_64.c
 *
 * @file numachip.c
 * @brief Numascale NumaConnect（NumaChip）平台的 MMCONFIG 式 PCI 配置空间访问
 *
 * @details 该平台的每个 AMD 北桥都映射出一段 MMCONFIG 区域，访问时需按北桥
 *          序号选择对应区域，因此 pci_dev_base() 在 RCU 读临界区内以
 *          pci_mmconfig_lookup(seg, bus) 定位区域并叠加
 *          PCI_MMCFG_BUS_OFFSET(bus) | (devfn << 12) 偏移得到设备配置空间的
 *          映射地址；pci_mmcfg_read_numachip() 与 pci_mmcfg_write_numachip()
 *          完成 1/2/4 字节读写并返回 PCIBIOS 状态码。
 *          pci_numachip_init() 依据北桥寄存器中的 HyperTransport Fabric 规模
 *          算出总线 0 上可解码的北桥上限 limit，并把 raw_pci_ops 与
 *          raw_pci_ext_ops 一并替换为本文件的 NumaChip 访问器。
 *
 * 本文件为 Linux 内核（arch/x86/pci/numachip.c）的派生作品。
 */

#include <asm/pci_x86.h>
#include <linux/pci.h>

/** @brief 总线 0 上可解码配置访问的最大设备功能号，超出视为无效访问 */
static uint8_t limit __read_mostly;

/**
 * @brief 计算指定 PCI 设备配置空间在 MMCONFIG 映射中的虚拟地址
 *
 * @param seg   PCI 段号
 * @param bus   总线号
 * @param devfn 设备号与功能号组合（PCI_DEVFN 编码）
 *
 * @return 命中已映射的 MMCONFIG 区域时返回该设备配置空间起始的映射地址，
 *         区域不存在或尚未映射返回 NULL
 *
 * @note 区域查找按段号与总线号进行，地址偏移为
 *       PCI_MMCFG_BUS_OFFSET(bus) | (devfn << 12)
 */
static inline char __iomem *pci_dev_base(uint32_t seg, uint32_t bus, uint32_t devfn)
{
    struct pci_mmcfg_region *cfg = pci_mmconfig_lookup(seg, bus);

    if (cfg && cfg->virt) {
        return cfg->virt + (PCI_MMCFG_BUS_OFFSET(bus) | (devfn << 12));
    }

    return NULL;
}

/**
 * @brief NumaChip 平台经 MMCONFIG 读取 PCI 设备配置空间
 *
 * @param[in]  seg   PCI 段号
 * @param[in]  bus   总线号（大于 255 视为非法）
 * @param[in]  devfn 设备号与功能号组合（大于 255 视为非法）
 * @param[in]  reg   配置空间寄存器偏移（大于 4095 视为非法）
 * @param[in]  len   读取字节数，仅 1/2/4 有效，其它值不写入结果
 * @param[out] value 读出结果；出错或被拦截时写入全 1（0xFFFFFFFF）
 *
 * @return 成功或被北桥拦截规则短路返回 0，参数非法或找不到 MMCONFIG
 *         区域返回 -EINVAL
 *
 * @note 在 RCU 读锁保护下定位配置空间地址后按 len 分发到
 *       mmio_config_read{b,w,l}。总线 0 上设备号不小于 limit 的读取
 *       会被拦截，以避免 AMD 北桥误解码其它设备的读请求。
 */
static int pci_mmcfg_read_numachip(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    char __iomem *addr;

    /* Why do we have this when nobody checks it. How about a BUG()!? -AK */
    if (unlikely((bus > 255) || (devfn > 255) || (reg > 4095))) {
    err:
        *value = -1;
        return -EINVAL;
    }

    /* Ensure AMD Northbridges don't decode reads to other devices */
    if (unlikely(bus == 0 && devfn >= limit)) {
        *value = -1;
        return 0;
    }

    rcu_read_lock();
    addr = pci_dev_base(seg, bus, devfn);

    if (!addr) {
        rcu_read_unlock();
        goto err;
    }

    switch (len) {
        case 1:
            *value = mmio_config_readb(addr + reg);
            break;

        case 2:
            *value = mmio_config_readw(addr + reg);
            break;

        case 4:
            *value = mmio_config_readl(addr + reg);
            break;
        default:
            break;
    }

    rcu_read_unlock();

    return 0;
}

/**
 * @brief NumaChip 平台经 MMCONFIG 写入 PCI 设备配置空间
 *
 * @param[in] seg   PCI 段号
 * @param[in] bus   总线号（大于 255 视为非法）
 * @param[in] devfn 设备号与功能号组合（大于 255 视为非法）
 * @param[in] reg   配置空间寄存器偏移（大于 4095 视为非法）
 * @param[in] len   写入字节数，仅 1/2/4 有效，其它值不做任何写入
 * @param[in] value 待写入的值
 *
 * @return 成功或被北桥拦截规则短路返回 0，参数非法或找不到 MMCONFIG
 *         区域返回 -EINVAL
 *
 * @note 在 RCU 读锁保护下定位配置空间地址后按 len 分发到
 *       mmio_config_write{b,w,l}。总线 0 上设备号不小于 limit 的写入
 *       会被拦截，以避免 AMD 北桥误解码其它设备的写请求。
 */
static int pci_mmcfg_write_numachip(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    char __iomem *addr;

    /* Why do we have this when nobody checks it. How about a BUG()!? -AK */
    if (unlikely((bus > 255) || (devfn > 255) || (reg > 4095))) {
        return -EINVAL;
    }

    /* Ensure AMD Northbridges don't decode writes to other devices */
    if (unlikely(bus == 0 && devfn >= limit)) {
        return 0;
    }

    rcu_read_lock();
    addr = pci_dev_base(seg, bus, devfn);

    if (!addr) {
        rcu_read_unlock();
        return -EINVAL;
    }

    switch (len) {
        case 1:
            mmio_config_writeb(addr + reg, value);
            break;

        case 2:
            mmio_config_writew(addr + reg, value);
            break;

        case 4:
            mmio_config_writel(addr + reg, value);
            break;
        default:
            break;
    }

    rcu_read_unlock();

    return 0;
}

/**
 * @brief NumaChip 平台的 PCI 配置空间访问操作表
 *
 * @details 由 pci_numachip_init() 同时赋值给 raw_pci_ops 与 raw_pci_ext_ops，
 *          使常规配置空间与扩展配置空间访问都走各北桥的 MMCONFIG 映射。
 */
static const struct pci_raw_ops pci_mmcfg_numachip = {
    .read  = pci_mmcfg_read_numachip,
    .write = pci_mmcfg_write_numachip,
};

/**
 * @brief 初始化 NumaChip（Numascale NumaConnect）平台的 PCI 访问方式
 *
 * @return 成功返回 0，读取北桥寄存器失败返回 raw_pci_read 的错误码
 *
 * @details 读取总线 0 上第一个 AMD 北桥（设备号 0x18）偏移 0x60 的寄存器，
 *          由 bits 6:4 的 HyperTransport Fabric 规模算出总线 0 上可解码的
 *          北桥设备上限 limit，随后把 raw_pci_ops 与 raw_pci_ext_ops
 *          都替换为 NumaChip 专用 MMCONFIG 访问器。
 */
int __init pci_numachip_init(void)
{
    int      ret = 0;
    uint32_t val;

    /* For remote I/O, restrict bus 0 access to the actual number of AMD
       Northbridges, which starts at device number 0x18 */
    ret = raw_pci_read(0, 0, PCI_DEVFN(0x18, 0), 0x60, sizeof(val), &val);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret) {
        goto out;
    }

    /* HyperTransport fabric size in bits 6:4 */
    limit       = PCI_DEVFN(0x18 + ((val >> 4) & 7) + 1, 0);

    /* Use NumaChip PCI accessors for non-extended and extended access */
    raw_pci_ops = raw_pci_ext_ops = &pci_mmcfg_numachip;
out:
    return ret;
}
