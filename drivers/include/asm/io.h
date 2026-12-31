/**
 * @file asm/io.h
 * @brief 内核兼容层的 IO 访问与地址转换入口
 *
 * 把 Linux 的端口读写与 MMIO 访问宏统一映射到 Xvisor 宿主 IO 原语
 * （`vmm_in*`/`vmm_out*`/`vmm_read*`/`vmm_write*`，一律按小端处理），
 * 并在未启用通用 IO 时退回 `asm-generic/iomap.h`；`iounmap()` 是本头
 * 唯一的内联函数，用于释放 `vmm_host_iomap()` 建立的映射。
 */

#ifndef _ASM_IO_H_
#define _ASM_IO_H_

#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>

#define IO_SPACE_LIMIT ARCH_IO_SPACE_LIMIT

/** I/O access functions (Assumed to be Little Endian) */
#define inb            vmm_inb
#define inw            vmm_inw
#define inl            vmm_inl
#define outb           vmm_outb
#define outw           vmm_outw
#define outl           vmm_outl

#define inb_p          vmm_inb_p
#define inw_p          vmm_inw_p
#define inl_p          vmm_inl_p
#define outb_p         vmm_outb_p
#define outw_p         vmm_outw_p
#define outl_p         vmm_outl_p

#define insb           vmm_insb
#define insw           vmm_insw
#define insl           vmm_insl
#define outsb          vmm_outsb
#define outsw          vmm_outsw
#define outsl          vmm_outsl

/** Memory read/write legacy functions (Assumed to be Little Endian) */
#define readb          vmm_readb
#define writeb         vmm_writeb
#define readw          vmm_readw
#define writew         vmm_writew
#define readl          vmm_readl
#define writel         vmm_writel
#define readq          vmm_readq
#define writeq         vmm_writeq

#define readsl         vmm_readsl
#define readsw         vmm_readsw
#define readsb         vmm_readsb
#define writesl        vmm_writesl
#define writesw        vmm_writesw
#define writesb        vmm_writesb

/** Memory read/write relaxed legacy functions (Assumed to be Little Endian) */
#define readb_relaxed  vmm_readb_relaxed
#define writeb_relaxed vmm_writeb_relaxed
#define readw_relaxed  vmm_readw_relaxed
#define writew_relaxed vmm_writew_relaxed
#define readl_relaxed  vmm_readl_relaxed
#define writel_relaxed vmm_writel_relaxed
#define readq_relaxed  vmm_readq_relaxed
#define writeq_relaxed vmm_writeq_relaxed

/** Memory read/write functions */
#define in_8           vmm_in_8
#define out_8          vmm_out_8
#define in_le16        vmm_in_le16
#define out_le16       vmm_out_le16
#define in_be16        vmm_in_be16
#define out_be16       vmm_out_be16
#define in_le32        vmm_in_le32
#define out_le32       vmm_out_le32
#define in_be32        vmm_in_be32
#define out_be32       vmm_out_be32
#define in_le64        vmm_in_le64
#define out_le64       vmm_out_le64
#define in_be64        vmm_in_be64
#define out_be64       vmm_out_be64

#define __iomem

#define __raw_readb  readb
#define __raw_readw  readw
#define __raw_readl  readl
#define __raw_writeb writeb
#define __raw_writew writew
#define __raw_writel writel

#ifndef CONFIG_GENERIC_IO
#define ioread8(addr)                readb(addr)
#define ioread16(addr)               readw(addr)
#define ioread16be(addr)             __be16_to_cpu(__raw_readw(addr))
#define ioread32(addr)               readl(addr)
#define ioread32be(addr)             __be32_to_cpu(__raw_readl(addr))

#define iowrite8(v, addr)            writeb((v), (addr))
#define iowrite16(v, addr)           writew((v), (addr))
#define iowrite16be(v, addr)         __raw_writew(__cpu_to_be16(v), addr)
#define iowrite32(v, addr)           writel((v), (addr))
#define iowrite32be(v, addr)         __raw_writel(__cpu_to_be32(v), addr)

#define ioread8_rep(p, dst, count)   insb((uint64_t)(p), (dst), (count))
#define ioread16_rep(p, dst, count)  insw((uint64_t)(p), (dst), (count))
#define ioread32_rep(p, dst, count)  insl((uint64_t)(p), (dst), (count))

#define iowrite8_rep(p, src, count)  outsb((uint64_t)(p), (src), (count))
#define iowrite16_rep(p, src, count) outsw((uint64_t)(p), (src), (count))
#define iowrite32_rep(p, src, count) outsl((uint64_t)(p), (src), (count))
#else
#include <asm-generic/iomap.h>
#endif /* !CONFIG_GENERIO_IO */

/**
 * @brief 释放此前由 ioremap 建立的宿主设备空间映射
 *
 * 直接把地址转成 `virtual_addr_t` 交给 `vmm_host_iounmap()`，
 * 不做别名表查找，也不保证多次释放同一地址是安全的。
 *
 * @param[in] addr 待解映射的 IO 虚拟地址
 */
static inline void iounmap(void __iomem *addr)
{
    vmm_host_iounmap((virtual_addr_t)addr);
}

#endif /* _ASM_IO_H_ */
