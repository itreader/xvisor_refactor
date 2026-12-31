/**
 * mmconfig.c - Low-level direct PCI config space access via MMCONFIG
 *
 * This is an 64bit optimized version that always keeps the full mmconfig
 * space mapped. This allows lockless config space operation.
 *
 * @file mmconfig_64.c
 * @brief 64 位 x86 下常驻映射整段 MMCONFIG 的配置空间访问实现
 *
 * @details 与 mmconfig_32.c 逐设备切换固定映射的做法不同，本实现在
 *          pci_mmcfg_arch_init() 阶段为 pci_mmcfg_list 中的每个 MMCONFIG 区域
 *          调用 mcfg_ioremap() 做非缓存 ioremap 并常驻映射（映射地址回退
 *          start_bus 偏移，使其可按绝对总线号直接索引），因此读写配置空间
 *          只需在 RCU 读临界区内定位区域并叠加 PCI_MMCFG_BUS_OFFSET(bus) 与
 *          devfn << 12 偏移，无需自旋锁串行化。
 *          本文件的 pci_mmcfg 操作表由 pci_mmcfg_arch_init() 注册到
 *          raw_pci_ext_ops；区域的建立与丢弃由 mmconfig-shared.c 负责。
 *
 * 本文件为 Linux 内核 PCI 框架（arch/x86/pci/mmconfig_64.c）的派生作品。
 */

#include <asm/e820.h>
#include <asm/pci_x86.h>
#include <linux/acpi.h>
#include <linux/bitmap.h>
#include <linux/init.h>
#include <linux/pci.h>
#include <linux/rcupdate.h>

/** @brief 打印 MMCONFIG 相关信息时统一使用的日志前缀 */
#define PREFIX "PCI: "

/**
 * @brief 在 MMCONFIG 区域中查找设备配置空间的虚拟基地址
 *
 * @param[in] seg PCI 段号
 * @param[in] bus 总线号
 * @param[in] devfn 设备与功能号合成值（device << 3 | function）
 *
 * @return 成功返回该设备配置空间的映射虚拟地址；对应段/总线的 MMCONFIG
 *         区域不存在或尚未映射时返回 NULL
 *
 * @note 地址由区域虚拟基址 cfg->virt 叠加 PCI_MMCFG_BUS_OFFSET(bus) 与
 *       devfn << 12 得到；调用者应处于 RCU 读临界区内
 */
static char __iomem *pci_dev_base(uint32_t seg, uint32_t bus, uint32_t devfn)
{
    struct pci_mmcfg_region *cfg = pci_mmconfig_lookup(seg, bus);

    if (cfg && cfg->virt) {
        return cfg->virt + (PCI_MMCFG_BUS_OFFSET(bus) | (devfn << 12));
    }

    return NULL;
}

/**
 * @brief 通过 MMCONFIG 读取 PCI 设备配置空间
 *
 * @param[in] seg PCI 段号
 * @param[in] bus 总线号（上限 255）
 * @param[in] devfn 设备与功能号合成值（上限 255）
 * @param[in] reg 配置空间寄存器偏移（上限 4095，扩展配置空间）
 * @param[in] len 访问宽度（字节），支持 1、2、4
 * @param[out] value 读取结果缓冲区指针
 *
 * @return 成功返回 0；参数越界或设备基地址不可用时返回 -EINVAL
 *         并在 *value 中写入 -1
 *
 * @note len 为其它值时不执行访问但仍返回 0；整个过程在 RCU 读临界区内完成
 */
static int pci_mmcfg_read(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t *value)
{
    char __iomem *addr;

    /* Why do we have this when nobody checks it. How about a BUG()!? -AK */
    if (unlikely((bus > 255) || (devfn > 255) || (reg > 4095))) {
    err:
        *value = -1;
        return -EINVAL;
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
 * @brief 通过 MMCONFIG 写入 PCI 设备配置空间
 *
 * @param[in] seg PCI 段号
 * @param[in] bus 总线号（上限 255）
 * @param[in] devfn 设备与功能号合成值（上限 255）
 * @param[in] reg 配置空间寄存器偏移（上限 4095，扩展配置空间）
 * @param[in] len 访问宽度（字节），支持 1、2、4
 * @param[in] value 待写入的配置值
 *
 * @return 成功返回 0；参数越界或设备基地址不可用时返回 -EINVAL
 *
 * @note len 为其它值时不执行写入但仍返回 0；整个过程在 RCU 读临界区内完成
 */
static int pci_mmcfg_write(uint32_t seg, uint32_t bus, uint32_t devfn, int reg, int len, uint32_t value)
{
    char __iomem *addr;

    /* Why do we have this when nobody checks it. How about a BUG()!? -AK */
    if (unlikely((bus > 255) || (devfn > 255) || (reg > 4095))) {
        return -EINVAL;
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
 * @brief 基于常驻映射的 MMCONFIG 扩展配置空间访问操作表
 *
 * @details 由 pci_mmcfg_arch_init() 赋值给 raw_pci_ext_ops；读写均直接
 *          访问已映射的区域虚拟地址，仅依赖 RCU 读锁保护区域生命周期。
 */
const struct pci_raw_ops pci_mmcfg = {
    .read  = pci_mmcfg_read,
    .write = pci_mmcfg_write,
};

/**
 * @brief 映射单个 MMCONFIG 区域所占的物理地址范围
 *
 * @param[in] cfg MMCONFIG 区域描述结构指针
 *
 * @return 成功返回调整后的虚拟地址（已回退 start_bus 对应的偏移，使其可直接
 *         按绝对总线号索引整个区域）；ioremap_nocache 失败时返回 NULL
 *
 * @note 仅映射 cfg->start_bus 至 cfg->end_bus 覆盖的总线区间，采用非缓存映射
 */
static void __iomem *mcfg_ioremap(struct pci_mmcfg_region *cfg)
{
    void __iomem *addr;
    uint64_t      start, size;
    int           num_buses;

    start     = cfg->address + PCI_MMCFG_BUS_OFFSET(cfg->start_bus);
    num_buses = cfg->end_bus - cfg->start_bus + 1;
    size      = PCI_MMCFG_BUS_OFFSET(num_buses);
    addr      = ioremap_nocache(start, size);

    if (addr) {
        addr -= PCI_MMCFG_BUS_OFFSET(cfg->start_bus);
    }

    return addr;
}

/**
 * @brief 初始化架构层 MMCONFIG 映射（64 位常驻映射版本）
 *
 * @return 成功返回 1；任一 MMCONFIG 区域映射失败时回退全部映射并返回 0
 *
 * @note 成功时将 raw_pci_ext_ops 切换为 pci_mmcfg，使扩展配置空间访问
 *       走 MMCONFIG 通道
 */
int __init pci_mmcfg_arch_init(void)
{
    struct pci_mmcfg_region *cfg;

    list_for_each_entry(cfg, &pci_mmcfg_list, list) if (pci_mmcfg_arch_map(cfg))
    {
        pci_mmcfg_arch_free();
        return 0;
    }

    raw_pci_ext_ops = &pci_mmcfg;

    return 1;
}

/**
 * @brief 释放架构层 MMCONFIG 映射（64 位常驻映射版本）
 *
 * @note 遍历 pci_mmcfg_list 对每个区域调用 pci_mmcfg_arch_unmap()
 *       解除 ioremap 映射并清空其 virt 成员，通常由 mmconfig-shared.c 的
 *       free_all_mmcfg() 在丢弃全部区域前调用
 */
void __init pci_mmcfg_arch_free(void)
{
    struct pci_mmcfg_region *cfg;

    list_for_each_entry(cfg, &pci_mmcfg_list, list) pci_mmcfg_arch_unmap(cfg);
}

/**
 * @brief 为单个 MMCONFIG 区域建立映射
 *
 * @param[in] cfg MMCONFIG 区域描述结构指针，成功时其 virt 成员被填充
 *
 * @return 成功返回 0；映射失败时打印错误并返回 -ENOMEM
 */
int pci_mmcfg_arch_map(struct pci_mmcfg_region *cfg)
{
    cfg->virt = mcfg_ioremap(cfg);

    if (!cfg->virt) {
        pr_err(PREFIX "can't map MMCONFIG at %pR\n", &cfg->res);
        return -ENOMEM;
    }

    return 0;
}

/**
 * @brief 解除单个 MMCONFIG 区域的映射
 *
 * @param[in] cfg MMCONFIG 区域描述结构指针；为 NULL 或其 virt 未建立时直接忽略
 *
 * @note iounmap 的地址需叠加 PCI_MMCFG_BUS_OFFSET(start_bus) 还原 mcfg_ioremap
 *       回退前的真实映射起点，随后清空 cfg->virt
 */
void pci_mmcfg_arch_unmap(struct pci_mmcfg_region *cfg)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cfg && cfg->virt) {
        iounmap(cfg->virt + PCI_MMCFG_BUS_OFFSET(cfg->start_bus));
        cfg->virt = NULL;
    }
}
