/*
 * Implement the default iomap interfaces
 *
 * (C) Copyright 2004 Linus Torvalds
 */
#include <asm/byteorder.h>
#include <linux/io.h>
#include <linux/pci.h>
#include <linux/swab.h>

#include <linux/export.h>

/*
 * Read/write from/to an (offsettable) iomem cookie. It might be a PIO
 * access or a MMIO access, these functions don't care. The info is
 * encoded in the hardware mapping set up by the mapping functions
 * (or the cookie itself, depending on implementation and hw).
 *
 * The generic routines don't assume any hardware mappings, and just
 * encode the PIO/MMIO as part of the cookie. They coldly assume that
 * the MMIO IO mappings are not in the low address range.
 *
 * Architectures for which this is not true can't use this generic
 * implementation and should do their own copy.
 */

#ifndef HAVE_ARCH_PIO_SIZE
/*
 * We encode the physical PIO addresses (0-0xffff) into the
 * pointer by offsetting them with a constant (0x10000) and
 * assuming that all the low addresses are always PIO. That means
 * we can do some sanity checks on the low bits, and don't
 * need to just take things for granted.
 */
#define PIO_OFFSET   0x10000UL
#define PIO_MASK     0x0ffffUL
#define PIO_RESERVED 0x40000UL
#endif

/**
 * @brief 报告一次非法的 I/O 访问
 *
 * @details 使用静态计数器限制告警次数（最多 10 次），每次递减并通过
 *          WARN 打印端口号与访问类型，避免错误访问刷屏。
 *
 * @param[in] port 被访问的端口值
 * @param[in] access 访问类型字符串（来自 IO_COND 的 \#is_pio 展开）
 */

static void bad_io_access(uint64_t port, const char *access)
{
    static int count = 10;

    if (count) {
        count--;
        WARN(1, KERN_ERR "Bad IO access at port %#lx (%s)\n", port, access);
    }
}

/*
 * Ugly macros are a way of life.
 */
#define IO_COND(addr, is_pio, is_mmio)                                                                                                               \
    do {                                                                                                                                             \
        uint64_t port = (uint64_t __force)addr;                                                                                                      \
        if (port >= PIO_RESERVED) {                                                                                                                  \
            is_mmio;                                                                                                                                 \
        } else if (port > PIO_OFFSET) {                                                                                                              \
            port &= PIO_MASK;                                                                                                                        \
            is_pio;                                                                                                                                  \
        } else                                                                                                                                       \
            bad_io_access(port, #is_pio);                                                                                                            \
    } while (0)

#ifndef pio_read16be
#define pio_read16be(port) swab16(inw(port))
#define pio_read32be(port) swab32(inl(port))
#endif

#ifndef mmio_read16be
#define mmio_read16be(addr) be16_to_cpu(__raw_readw(addr))
#define mmio_read32be(addr) be32_to_cpu(__raw_readl(addr))
#endif

/**
 * @brief 读取 8 位 I/O 值
 *
 * @details 通过 IO_COND 区分类别：地址落在 PIO 区间时执行 inb，属于
 *          MMIO 时执行 readb；两者都不满足则报告非法访问并返回 0xff。
 *
 * @param[in] addr I/O 端口或 MMIO 地址
 *
 * @return 读到的 8 位数据；非法访问时返回 0xff
 */

uint32_t ioread8(void __iomem *addr)
{
    IO_COND(addr, return inb(port), return readb(addr));
    return 0xff;
}

/**
 * @brief 读取 16 位 I/O 值
 *
 * @details PIO 区间用 inw，MMIO 用 readw。
 *
 * @param[in] addr I/O 端口或 MMIO 地址
 *
 * @return 读到的 16 位数据；非法访问时返回 0xffff
 */

uint32_t ioread16(void __iomem *addr)
{
    IO_COND(addr, return inw(port), return readw(addr));
    return 0xffff;
}

/**
 * @brief 以大端语义读取 16 位 I/O 值
 *
 * @details PIO 区间用 pio_read16be（inw 后字节交换），MMIO 用
 *          mmio_read16be（be16_to_cpu(__raw_readw)）。
 *
 * @param[in] addr I/O 端口或 MMIO 地址
 *
 * @return 主机字节序下的 16 位数据；非法访问时返回 0xffff
 */

uint32_t ioread16be(void __iomem *addr)
{
    IO_COND(addr, return pio_read16be(port), return mmio_read16be(addr));
    return 0xffff;
}

/**
 * @brief 读取 32 位 I/O 值
 *
 * @details PIO 区间用 inl，MMIO 用 readl。
 *
 * @param[in] addr I/O 端口或 MMIO 地址
 *
 * @return 读到的 32 位数据；非法访问时返回 0xffffffff
 */

uint32_t ioread32(void __iomem *addr)
{
    IO_COND(addr, return inl(port), return readl(addr));
    return 0xffffffff;
}

/**
 * @brief 以大端语义读取 32 位 I/O 值
 *
 * @details PIO 区间用 pio_read32be（inl 后字节交换），MMIO 用
 *          mmio_read32be。
 *
 * @param[in] addr I/O 端口或 MMIO 地址
 *
 * @return 主机字节序下的 32 位数据；非法访问时返回 0xffffffff
 */

uint32_t ioread32be(void __iomem *addr)
{
    IO_COND(addr, return pio_read32be(port), return mmio_read32be(addr));
    return 0xffffffff;
}

EXPORT_SYMBOL(ioread8);
EXPORT_SYMBOL(ioread16);
EXPORT_SYMBOL(ioread16be);
EXPORT_SYMBOL(ioread32);
EXPORT_SYMBOL(ioread32be);

#ifndef pio_write16be
#define pio_write16be(val, port) outw(swab16(val), port)
#define pio_write32be(val, port) outl(swab32(val), port)
#endif

#ifndef mmio_write16be
#define mmio_write16be(val, port) __raw_writew(be16_to_cpu(val), port)
#define mmio_write32be(val, port) __raw_writel(be32_to_cpu(val), port)
#endif

/**
 * @brief 写入 8 位 I/O 值
 *
 * @details PIO 区间用 outb，MMIO 用 writeb；非法地址只报告不写入。
 *
 * @param[in] val 待写入的值
 * @param[in] addr I/O 端口或 MMIO 地址
 */

void iowrite8(uint8_t val, void __iomem *addr)
{
    IO_COND(addr, outb(val, port), writeb(val, addr));
}

/**
 * @brief 写入 16 位 I/O 值
 *
 * @details PIO 区间用 outw，MMIO 用 writew。
 *
 * @param[in] val 待写入的值
 * @param[in] addr I/O 端口或 MMIO 地址
 */

void iowrite16(uint16_t val, void __iomem *addr)
{
    IO_COND(addr, outw(val, port), writew(val, addr));
}

/**
 * @brief 以大端语义写入 16 位 I/O 值
 *
 * @details PIO 区间用 pio_write16be（outw 前字节交换），MMIO 用
 *          mmio_write16be。
 *
 * @param[in] val 待写入的值（主机字节序）
 * @param[in] addr I/O 端口或 MMIO 地址
 */

void iowrite16be(uint16_t val, void __iomem *addr)
{
    IO_COND(addr, pio_write16be(val, port), mmio_write16be(val, addr));
}

/**
 * @brief 写入 32 位 I/O 值
 *
 * @details PIO 区间用 outl，MMIO 用 writel。
 *
 * @param[in] val 待写入的值
 * @param[in] addr I/O 端口或 MMIO 地址
 */

void iowrite32(uint32_t val, void __iomem *addr)
{
    IO_COND(addr, outl(val, port), writel(val, addr));
}

/**
 * @brief 以大端语义写入 32 位 I/O 值
 *
 * @details PIO 区间用 pio_write32be（outl 前字节交换），MMIO 用
 *          mmio_write32be。
 *
 * @param[in] val 待写入的值（主机字节序）
 * @param[in] addr I/O 端口或 MMIO 地址
 */

void iowrite32be(uint32_t val, void __iomem *addr)
{
    IO_COND(addr, pio_write32be(val, port), mmio_write32be(val, addr));
}

EXPORT_SYMBOL(iowrite8);
EXPORT_SYMBOL(iowrite16);
EXPORT_SYMBOL(iowrite16be);
EXPORT_SYMBOL(iowrite32);
EXPORT_SYMBOL(iowrite32be);

/*
 * These are the "repeat MMIO read/write" functions.
 * Note the "__raw" accesses, since we don't want to
 * convert to CPU byte order. We write in "IO byte
 * order" (we also don't have IO barriers).
 */
#ifndef mmio_insb
/**
 * @brief 从 MMIO 地址连续读取字节到内存
 *
 * @details 使用 __raw_readb 逐字节读取，不做字节序转换，也不插入 I/O
 *          屏障；共搬运 count 个元素。
 *
 * @param[in] addr MMIO 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_insb(void __iomem *addr, uint8_t *dst, int count)
{
    while (--count >= 0) {
        uint8_t data = __raw_readb(addr);
        *dst         = data;
        dst++;
    }
}

/**
 * @brief 从 MMIO 地址连续读取半字到内存
 *
 * @details 使用 __raw_readw 逐半字搬运，地址不自动递增（每次读同一地址，
 *          依赖调用者语义）；共 count 个元素。
 *
 * @param[in] addr MMIO 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_insw(void __iomem *addr, uint16_t *dst, int count)
{
    while (--count >= 0) {
        uint16_t data = __raw_readw(addr);
        *dst          = data;
        dst++;
    }
}

/**
 * @brief 从 MMIO 地址连续读取字到内存
 *
 * @details 使用 __raw_readl 逐字搬运，不做字节序转换；共 count 个元素。
 *
 * @param[in] addr MMIO 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_insl(void __iomem *addr, uint32_t *dst, int count)
{
    while (--count >= 0) {
        uint32_t data = __raw_readl(addr);
        *dst          = data;
        dst++;
    }
}
#endif

#ifndef mmio_outsb
/**
 * @brief 把内存中的字节连续写到 MMIO 地址
 *
 * @details 使用 __raw_writeb 逐字节写出，不做字节序转换；共 count 个元素。
 *
 * @param[in] addr MMIO 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_outsb(void __iomem *addr, const uint8_t *src, int count)
{
    while (--count >= 0) {
        __raw_writeb(*src, addr);
        src++;
    }
}

/**
 * @brief 把内存中的半字连续写到 MMIO 地址
 *
 * @details 使用 __raw_writew 逐半字写出，不做字节序转换；共 count 个元素。
 *
 * @param[in] addr MMIO 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_outsw(void __iomem *addr, const uint16_t *src, int count)
{
    while (--count >= 0) {
        __raw_writew(*src, addr);
        src++;
    }
}

/**
 * @brief 把内存中的字连续写到 MMIO 地址
 *
 * @details 使用 __raw_writel 逐字写出，不做字节序转换；共 count 个元素。
 *
 * @param[in] addr MMIO 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 元素个数
 */

static inline void mmio_outsl(void __iomem *addr, const uint32_t *src, int count)
{
    while (--count >= 0) {
        __raw_writel(*src, addr);
        src++;
    }
}
#endif

/**
 * @brief 连续读取 count 个字节
 *
 * @details PIO 区间调用 insb，MMIO 区间调用 mmio_insb。
 *
 * @param[in] addr I/O 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 字节数
 */

void ioread8_rep(void __iomem *addr, void *dst, uint64_t count)
{
    IO_COND(addr, insb(port, dst, count), mmio_insb(addr, dst, count));
}

/**
 * @brief 连续读取 count 个半字
 *
 * @details PIO 区间调用 insw，MMIO 区间调用 mmio_insw。
 *
 * @param[in] addr I/O 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 半字个数
 */

void ioread16_rep(void __iomem *addr, void *dst, uint64_t count)
{
    IO_COND(addr, insw(port, dst, count), mmio_insw(addr, dst, count));
}

/**
 * @brief 连续读取 count 个字
 *
 * @details PIO 区间调用 insl，MMIO 区间调用 mmio_insl。
 *
 * @param[in] addr I/O 源地址
 * @param[out] dst 目标缓冲区
 * @param[in] count 字个数
 */

void ioread32_rep(void __iomem *addr, void *dst, uint64_t count)
{
    IO_COND(addr, insl(port, dst, count), mmio_insl(addr, dst, count));
}

EXPORT_SYMBOL(ioread8_rep);
EXPORT_SYMBOL(ioread16_rep);
EXPORT_SYMBOL(ioread32_rep);

/**
 * @brief 连续写入 count 个字节
 *
 * @details PIO 区间调用 outsb，MMIO 区间调用 mmio_outsb。
 *
 * @param[in] addr I/O 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 字节数
 */

void iowrite8_rep(void __iomem *addr, const void *src, uint64_t count)
{
    IO_COND(addr, outsb(port, src, count), mmio_outsb(addr, src, count));
}

/**
 * @brief 连续写入 count 个半字
 *
 * @details PIO 区间调用 outsw，MMIO 区间调用 mmio_outsw。
 *
 * @param[in] addr I/O 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 半字个数
 */

void iowrite16_rep(void __iomem *addr, const void *src, uint64_t count)
{
    IO_COND(addr, outsw(port, src, count), mmio_outsw(addr, src, count));
}

/**
 * @brief 连续写入 count 个字
 *
 * @details PIO 区间调用 outsl，MMIO 区间调用 mmio_outsl。
 *
 * @param[in] addr I/O 目标地址
 * @param[in] src 源缓冲区
 * @param[in] count 字个数
 */

void iowrite32_rep(void __iomem *addr, const void *src, uint64_t count)
{
    IO_COND(addr, outsl(port, src, count), mmio_outsl(addr, src, count));
}

EXPORT_SYMBOL(iowrite8_rep);
EXPORT_SYMBOL(iowrite16_rep);
EXPORT_SYMBOL(iowrite32_rep);

#ifdef CONFIG_HAS_IOPORT_MAP
/**
 * @brief 为 I/O 端口区间创建虚拟映射 cookie
 *
 * @details 本实现不做真正的地址映射，只用 PIO_OFFSET 偏移把端口号编码成
 *          指针 cookie，使 ioread/iowrite 能据此区分 PIO 与 MMIO。
 *
 * @param[in] port 起始端口号
 * @param[in] nr 端口数量（本实现未使用）
 *
 * @return 编码后的 cookie；port 超过 PIO_MASK 时返回 NULL
 */
void __iomem *ioport_map(uint64_t port, uint32_t nr)
{
    if (port > PIO_MASK) {
        return NULL;
    }

    return (void __iomem *)(uint64_t)(port + PIO_OFFSET);
}

/**
 * @brief 释放 ioport_map 创建的 cookie
 *
 * @details 由于映射只是地址编码，无需任何操作。
 *
 * @param[in] addr ioport_map 返回的 cookie
 */

void ioport_unmap(void __iomem *addr)
{
    /* Nothing to do */
}

EXPORT_SYMBOL(ioport_map);
EXPORT_SYMBOL(ioport_unmap);
#endif /* CONFIG_HAS_IOPORT_MAP */

#ifdef CONFIG_PCI
/**
 * @brief 释放 PCI 设备的 I/O 映射
 *
 * @details 通过 IO_COND 判断地址类别：PIO 区间无需处理，MMIO 区间调用
 *          iounmap 解除映射。
 *
 * @param[in] dev PCI 设备（本实现未使用）
 * @param[in] addr 待释放的地址
 */
void pci_iounmap(struct pci_dev *dev, void __iomem *addr)
{
    IO_COND(addr, /* nothing */, iounmap(addr));
}

EXPORT_SYMBOL(pci_iounmap);
#endif /* CONFIG_PCI */
