/**
 * @file pci_iomap.c
 * @brief 默认PCI I/O映射接口实现
 */
#include <linux/io.h>
#include <linux/pci.h>

#include <linux/export.h>

#ifdef CONFIG_PCI
/**
 * @brief 为PCI BAR创建虚拟映射cookie
 * @param dev 拥有BAR的PCI设备
 * @param bar BAR编号
 * @param maxlen 映射的最大长度
 * @return 映射的虚拟地址，失败返回NULL
 *
 * 使用此函数可获得设备的__iomem地址，
 * 然后通过ioread*()和iowrite*()访问。
 * 这些函数会自动处理MMIO或PIO地址空间的区别。
 *
 * @maxlen 指定映射的最大长度，
 * 如果传入0则映射完整的BAR。
 */
void __iomem *pci_iomap(struct pci_dev *dev, int bar, uint64_t maxlen)
{
    resource_size_t start = pci_resource_start(dev, bar);
    resource_size_t len   = pci_resource_len(dev, bar);
    uint64_t        flags = pci_resource_flags(dev, bar);

    if (!len || !start) {
        return NULL;
    }

    if (maxlen && len > maxlen) {
        len = maxlen;
    }

    if (flags & IORESOURCE_IO) {
        return __pci_ioport_map(dev, start, len);
    }

    if (flags & IORESOURCE_MEM) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (flags & IORESOURCE_CACHEABLE) {
            return ioremap(start, len);
        }

        return ioremap_nocache(start, len);
    }

    /* What? */
    return NULL;
}

EXPORT_SYMBOL(pci_iomap);
#endif /* CONFIG_PCI */
