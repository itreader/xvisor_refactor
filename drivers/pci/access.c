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
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 */

/**
 * @file access.c
 * @brief PCI 配置空间访问与 PCIe 能力寄存器访问
 *
 * 本文件提供三组能力。其一，按字节、字、双字宽度对总线配置空间做对齐
 * 检查、加锁与转发，并把底层返回的 32 位数据截断成目标宽度。其二，用户态
 * 发起的配置访问（仅在 CONFIG_PCI_USER_ACCESS 下编译），以及设备配置访问
 * 阻塞标志与全局完成量之间的等待同步。其三，PCIe 能力寄存器（版本、链路、
 * 插槽、根复合体控制）的实现性判定与读写封装，含读失败时清零、下游端口
 * 插槽状态寄存器特殊处理等分支。
 *
 * 文件后半段还有 VPD 读写转接与 PCI 2.2 VPD 的实现，后者整体位于零恒假
 * 预处理分支中，当前不参与编译。
 */

#include <linux/delay.h>
#include <linux/ioport.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/wait.h>

#include "pci.h"

/*
 * This interrupt-safe spinlock protects all accesses to PCI
 * configuration space.
 */

DEFINE_RAW_SPINLOCK(pci_lock);

/*
 *  Wrappers for all PCI configuration access functions.  They just check
 *  alignment, do locking and call the low-level functions pointed to
 *  by pci_dev->ops.
 */

#define PCI_byte_BAD  0
#define PCI_word_BAD  (pos & 1)
#define PCI_dword_BAD (pos & 3)

/**
 * @brief 生成一组 8/16/32 位配置空间读函数
 *
 * @details 展开后得到 pci_bus_read_config_byte/word/dword：先按访问宽度
 *          检查寄存器号对齐，再在 pci_lock 下调用总线 ops，最后把底层
 *          返回的 32 位数据截断成目标宽度写入结果。
 *
 * - size：访问宽度后缀（byte/word/dword）
 * - type：结果类型（uint8_t/uint16_t/uint32_t）
 * - len：传给总线 ops 的字节数
 */
#define PCI_OP_READ(size, type, len)                                                                                                                 \
    int pci_bus_read_config_##size(struct pci_bus *bus, uint32_t devfn, int pos, type *value)                                                        \
    {                                                                                                                                                \
        int      res;                                                                                                                                \
        uint64_t flags;                                                                                                                              \
        uint32_t data = 0;                                                                                                                           \
        if (PCI_##size##_BAD)                                                                                                                        \
            return PCIBIOS_BAD_REGISTER_NUMBER;                                                                                                      \
        raw_spin_lock_irq_save(&pci_lock, flags);                                                                                                    \
        res    = bus->ops->read(bus, devfn, pos, len, &data);                                                                                        \
        *value = (type)data;                                                                                                                         \
        raw_spin_unlock_irq_restore(&pci_lock, flags);                                                                                               \
        return res;                                                                                                                                  \
    }

/**
 * @brief 生成一组 8/16/32 位配置空间写函数
 *
 * @details 展开后得到 pci_bus_write_config_byte/word/dword：先检查寄存器号
 *          对齐，再在 pci_lock 下把值原样转给总线 ops。
 *
 * - size：访问宽度后缀（byte/word/dword）
 * - type：值类型（uint8_t/uint16_t/uint32_t）
 * - len：传给总线 ops 的字节数
 */
#define PCI_OP_WRITE(size, type, len)                                                                                                                \
    int pci_bus_write_config_##size(struct pci_bus *bus, uint32_t devfn, int pos, type value)                                                        \
    {                                                                                                                                                \
        int      res;                                                                                                                                \
        uint64_t flags;                                                                                                                              \
        if (PCI_##size##_BAD)                                                                                                                        \
            return PCIBIOS_BAD_REGISTER_NUMBER;                                                                                                      \
        raw_spin_lock_irq_save(&pci_lock, flags);                                                                                                    \
        res = bus->ops->write(bus, devfn, pos, len, value);                                                                                          \
        raw_spin_unlock_irq_restore(&pci_lock, flags);                                                                                               \
        return res;                                                                                                                                  \
    }

PCI_OP_READ(byte, uint8_t, 1)
PCI_OP_READ(word, uint16_t, 2)
PCI_OP_READ(dword, uint32_t, 4)
PCI_OP_WRITE(byte, uint8_t, 1)
PCI_OP_WRITE(word, uint16_t, 2)
PCI_OP_WRITE(dword, uint32_t, 4)

EXPORT_SYMBOL(pci_bus_read_config_byte);
EXPORT_SYMBOL(pci_bus_read_config_word);
EXPORT_SYMBOL(pci_bus_read_config_dword);
EXPORT_SYMBOL(pci_bus_write_config_byte);
EXPORT_SYMBOL(pci_bus_write_config_word);
EXPORT_SYMBOL(pci_bus_write_config_dword);

/**
 * @brief 替换总线的底层配置访问操作集
 *
 * @details 在 pci_lock 保护下交换 ops 指针。
 *
 * @param[in] bus 目标总线
 * @param[in] ops 新的操作集
 * @return 替换前的操作集
 */
struct pci_ops *pci_bus_set_ops(struct pci_bus *bus, struct pci_ops *ops)
{
    struct pci_ops *old_ops;
    uint64_t        flags;

    raw_spin_lock_irq_save(&pci_lock, flags);
    old_ops  = bus->ops;
    bus->ops = ops;
    raw_spin_unlock_irq_restore(&pci_lock, flags);
    return old_ops;
}

EXPORT_SYMBOL(pci_bus_set_ops);

/**
 * @brief 从设备的 VPD 空间读取数据
 *
 * @details 设备未挂 VPD 实现时直接返回 -ENODEV，否则转交具体实现的 read。
 *
 * @param[in]  dev   目标设备
 * @param[in]  pos   VPD 内偏移
 * @param[in]  count 要读取的字节数
 * @param[out] buf   接收缓冲区
 * @return 实际读取的字节数；无 VPD 支持时返回 -ENODEV
 */
ssize_t pci_read_vpd(struct pci_dev *dev, loff_t pos, size_t count, void *buf)
{
    if (!dev->vpd || !dev->vpd->ops) {
        return -ENODEV;
    }

    return dev->vpd->ops->read(dev, pos, count, buf);
}

EXPORT_SYMBOL(pci_read_vpd);

/**
 * @brief 向设备的 VPD 空间写入数据
 *
 * @details 设备未挂 VPD 实现时直接返回 -ENODEV，否则转交具体实现的 write。
 *
 * @param[in] dev   目标设备
 * @param[in] pos   VPD 内偏移
 * @param[in] count 要写入的字节数
 * @param[in] buf   待写数据
 * @return 实际写入的字节数；无 VPD 支持时返回 -ENODEV
 */
ssize_t pci_write_vpd(struct pci_dev *dev, loff_t pos, size_t count, const void *buf)
{
    if (!dev->vpd || !dev->vpd->ops) {
        return -ENODEV;
    }

    return dev->vpd->ops->write(dev, pos, count, buf);
}

EXPORT_SYMBOL(pci_write_vpd);

DECLARE_COMPLETION(__pci_cfg_completion);

#ifdef CONFIG_PCI_USER_ACCESS
/**
 * @brief 等待其他持有者解除配置访问锁定
 *
 * @details 在持有 pci_lock 的前提下循环：先释放锁并等待全局完成量，再重新
 *          加锁检查 block_cfg_access，直到该标志被清除。
 *
 * @param[in] dev 目标设备
 *
 * @note 函数在栈上声明并初始化了一个等待队列，但实际等待使用的是全局
 *       完成量，该队列从未被加入或唤醒，属于无效代码。
 *       属代码现状，本批仅登记不改。
 */
static noinline void pci_wait_cfg(struct pci_dev *dev)
{
    DECLARE_WAITQUEUE(wait, current);

    init_waitqueue_head(&wait);

    do {
        raw_spin_unlock_irq(&pci_lock);
        vmm_completion_wait(&__pci_cfg_completion);
        raw_spin_lock_irq(&pci_lock);
    } while (dev->block_cfg_access);
}

/* Returns 0 on success, negative values indicate error. */
/**
 * @brief 生成一组用户态发起的配置空间读函数
 *
 * @details 展开后得到 pci_user_read_config_byte/word/dword：对齐检查后持
 *          pci_lock；若该设备的配置访问正被锁定，先解锁并等待完成量，
 *          再重新加锁执行读取，最后把 PCI 错误码转换为负 errno。
 *
 * - size：访问宽度后缀
 * - type：结果类型
 */
#define PCI_USER_READ_CONFIG(size, type)                                                                                                             \
    int pci_user_read_config_##size(struct pci_dev *dev, int pos, type *val)                                                                         \
    {                                                                                                                                                \
        int      ret  = PCIBIOS_SUCCESSFUL;                                                                                                          \
        uint32_t data = -1;                                                                                                                          \
        if (PCI_##size##_BAD)                                                                                                                        \
            return -EINVAL;                                                                                                                          \
        raw_spin_lock_irq(&pci_lock);                                                                                                                \
        if (unlikely(dev->block_cfg_access))                                                                                                         \
            pci_wait_cfg(dev);                                                                                                                       \
        ret = dev->bus->ops->read(dev->bus, dev->devfn, pos, sizeof(type), &data);                                                                   \
        raw_spin_unlock_irq(&pci_lock);                                                                                                              \
        *val = (type)data;                                                                                                                           \
        return pcibios_err_to_errno(ret);                                                                                                            \
    }                                                                                                                                                \
    EXPORT_SYMBOL_GPL(pci_user_read_config_##size);

/* Returns 0 on success, negative values indicate error. */
/**
 * @brief 生成一组用户态发起的配置空间写函数
 *
 * @details 与读版本对称：等待配置访问解锁后调用总线 ops 写，并把 PCI
 *          错误码转换为负 errno。
 *
 * - size：访问宽度后缀
 * - type：值类型
 */
#define PCI_USER_WRITE_CONFIG(size, type)                                                                                                            \
    int pci_user_write_config_##size(struct pci_dev *dev, int pos, type val)                                                                         \
    {                                                                                                                                                \
        int ret = PCIBIOS_SUCCESSFUL;                                                                                                                \
        if (PCI_##size##_BAD)                                                                                                                        \
            return -EINVAL;                                                                                                                          \
        raw_spin_lock_irq(&pci_lock);                                                                                                                \
        if (unlikely(dev->block_cfg_access))                                                                                                         \
            pci_wait_cfg(dev);                                                                                                                       \
        ret = dev->bus->ops->write(dev->bus, dev->devfn, pos, sizeof(type), val);                                                                    \
        raw_spin_unlock_irq(&pci_lock);                                                                                                              \
        return pcibios_err_to_errno(ret);                                                                                                            \
    }                                                                                                                                                \
    EXPORT_SYMBOL_GPL(pci_user_write_config_##size);

PCI_USER_READ_CONFIG(byte, uint8_t)
PCI_USER_READ_CONFIG(word, uint16_t)
PCI_USER_READ_CONFIG(dword, uint32_t)
PCI_USER_WRITE_CONFIG(byte, uint8_t)
PCI_USER_WRITE_CONFIG(word, uint16_t)
PCI_USER_WRITE_CONFIG(dword, uint32_t)
#endif /* CONFIG_PCI_USER_ACCESS */

/* VPD access through PCI 2.2+ VPD capability */

#define PCI_VPD_PCI22_SIZE (PCI_VPD_ADDR_MASK + 1)

/**
 * @struct pci_vpd_pci22
 * @brief PCI 2.2 VPD 能力的私有状态
 *
 * - base：通用 VPD 接口，必须为首成员
 * - lock：串行化同一设备的 VPD 读写
 * - flag：本次操作期望的完成位取值
 * - busy：是否有操作正在进行
 * - cap：VPD 能力结构在配置空间中的偏移
 */
struct pci_vpd_pci22 {
    struct pci_vpd base;
    struct mutex   lock;
    uint16_t       flag;
    bool           busy;
    uint8_t        cap;
};

#if 0
/**
 * @brief 等待上一次 VPD 操作完成
 *
 * @details 若没有正在进行的操作立即返回；否则轮询地址寄存器的完成位，
 *          直到与本次期望的标志一致。超时时间为 HZ/20 加 2 个 tick，
 *          期间有致命信号则返回 -EINTR，可调度时让出 CPU，否则短延时。
 *          PCI 硬件没有完成中断，只能自旋等待；VPD 常由串行 EEPROM
 *          实现，单次操作可能耗时数毫秒。
 *
 * @param[in] dev 目标设备
 * @return 0 表示完成；读配置失败、超时或被信号打断时返回负错误码
 */
static int pci_vpd_pci22_wait(struct pci_dev *dev)
{
    struct pci_vpd_pci22 *vpd =
        container_of(dev->vpd, struct pci_vpd_pci22, base);
    uint64_t timeout = jiffies + HZ/20 + 2;
    uint16_t status;
    int ret;

    if (!vpd->busy)
        return 0;

    for (;;) {
        ret = pci_user_read_config_word(dev, vpd->cap + PCI_VPD_ADDR,
                                        &status);

        if (ret < 0)
            return ret;

        if ((status & PCI_VPD_ADDR_F) == vpd->flag) {
            vpd->busy = false;
            return 0;
        }

        if (time_after(jiffies, timeout)) {
            dev_printk(KERN_DEBUG, &dev->dev, "vpd r/w failed.  This is likely a firmware bug on this device.  Contact the card vendor for a firmware update\n");
            return -ETIMEDOUT;
        }

        if (fatal_signal_pending(current))
            return -EINTR;

        if (!cond_resched())
            udelay(10);
    }
}

/**
 * @brief 通过 PCI 2.2 VPD 能力读取一段数据
 *
 * @details 先做区间与长度校验，再持互斥锁等待上一次操作完成；随后以 4 字节
 *          为单位循环：把对齐后的地址写入地址寄存器触发读，等待完成后读
 *          数据寄存器，再按起始偏移跳过无关字节拷贝到结果缓冲区。
 *
 * @param[in]  dev   目标设备
 * @param[in]  pos   VPD 内偏移
 * @param[in]  count 要读取的字节数
 * @param[out] arg   接收缓冲区
 * @return 成功返回 count；参数越界返回 -EINVAL；被信号打断返回 -EINTR；
 *         配置访问失败返回对应负错误码
 */
static ssize_t pci_vpd_pci22_read(struct pci_dev *dev, loff_t pos, size_t count,
                                  void *arg)
{
    struct pci_vpd_pci22 *vpd =
        container_of(dev->vpd, struct pci_vpd_pci22, base);
    int ret;
    loff_t end = pos + count;
    uint8_t *buf = arg;

    if (pos < 0 || pos > vpd->base.len || end > vpd->base.len)
        return -EINVAL;

    if (mutex_lock_killable(&vpd->lock))
        return -EINTR;

    ret = pci_vpd_pci22_wait(dev);

    if (ret < 0)
        goto out;

    while (pos < end) {
        uint32_t val;
        uint32_t i, skip;

        ret = pci_user_write_config_word(dev, vpd->cap + PCI_VPD_ADDR,
                                         pos & ~3);

        if (ret < 0)
            break;

        vpd->busy = true;
        vpd->flag = PCI_VPD_ADDR_F;
        ret = pci_vpd_pci22_wait(dev);

        if (ret < 0)
            break;

        ret = pci_user_read_config_dword(dev, vpd->cap + PCI_VPD_DATA, &val);

        if (ret < 0)
            break;

        skip = pos & 3;

        for (i = 0;  i < sizeof(uint32_t); i++) {
            if (i >= skip) {
                *buf++ = val;

                if (++pos == end)
                    break;
            }

            val >>= 8;
        }
    }

out:
    mutex_unlock(&vpd->lock);
    return ret ? ret : count;
}

/**
 * @brief 通过 PCI 2.2 VPD 能力写入一段数据
 *
 * @details 要求偏移与长度都 4 字节对齐；持锁后按 4 字节为单位组装数据字，
 *          先写数据寄存器，再写地址寄存器并置写标志，等待完成后前进。
 *
 * @param[in] dev   目标设备
 * @param[in] pos   VPD 内偏移
 * @param[in] count 要写入的字节数
 * @param[in] arg   待写数据
 * @return 成功返回 count；对齐或越界返回 -EINVAL；配置访问失败返回负错误码
 */
static ssize_t pci_vpd_pci22_write(struct pci_dev *dev, loff_t pos, size_t count,
                                   const void *arg)
{
    struct pci_vpd_pci22 *vpd =
        container_of(dev->vpd, struct pci_vpd_pci22, base);
    const uint8_t *buf = arg;
    loff_t end = pos + count;
    int ret = 0;

    if (pos < 0 || (pos & 3) || (count & 3) || end > vpd->base.len)
        return -EINVAL;

    if (mutex_lock_killable(&vpd->lock))
        return -EINTR;

    ret = pci_vpd_pci22_wait(dev);

    if (ret < 0)
        goto out;

    while (pos < end) {
        uint32_t val;

        val = *buf++;
        val |= *buf++ << 8;
        val |= *buf++ << 16;
        val |= *buf++ << 24;

        ret = pci_user_write_config_dword(dev, vpd->cap + PCI_VPD_DATA, val);

        if (ret < 0)
            break;

        ret = pci_user_write_config_word(dev, vpd->cap + PCI_VPD_ADDR,
                                         pos | PCI_VPD_ADDR_F);

        if (ret < 0)
            break;

        vpd->busy = true;
        vpd->flag = 0;
        ret = pci_vpd_pci22_wait(dev);

        if (ret < 0)
            break;

        pos += sizeof(uint32_t);
    }

out:
    mutex_unlock(&vpd->lock);
    return ret ? ret : count;
}

/**
 * @brief 释放 VPD 私有状态
 *
 * @details 由通用 VPD 的 base 成员反查并释放整个 pci_vpd_pci22。
 *
 * @param[in] dev 目标设备
 */
static void pci_vpd_pci22_release(struct pci_dev *dev)
{
    kfree(container_of(dev->vpd, struct pci_vpd_pci22, base));
}

static const struct pci_vpd_ops pci_vpd_pci22_ops = {
    .read = pci_vpd_pci22_read,
    .write = pci_vpd_pci22_write,
    .release = pci_vpd_pci22_release,
};

/**
 * @brief 为设备初始化 PCI 2.2 VPD 访问
 *
 * @details 查找 VPD 能力，分配并清零私有状态，填写长度、操作集与能力偏移，
 *          然后挂到 dev->vpd 上。长度固定为地址掩码加一，即 32KB。
 *
 * @param[in] dev 目标设备
 * @return 0 表示成功；没有 VPD 能力返回 -ENODEV；内存不足返回 -ENOMEM
 */
int pci_vpd_pci22_init(struct pci_dev *dev)
{
    struct pci_vpd_pci22 *vpd;
    uint8_t cap;

    cap = pci_find_capability(dev, PCI_CAP_ID_VPD);

    if (!cap)
        return -ENODEV;

    vpd = kzalloc(sizeof(*vpd), GFP_ATOMIC);

    if (!vpd)
        return -ENOMEM;

    vpd->base.len = PCI_VPD_PCI22_SIZE;
    vpd->base.ops = &pci_vpd_pci22_ops;
    mutex_init(&vpd->lock);
    vpd->cap = cap;
    vpd->busy = false;
    dev->vpd = &vpd->base;
    return 0;
}
#endif

/**
 * @brief 锁定设备的配置空间访问
 *
 * @details 配置用户态访问时先可能睡眠，再持锁等待已有锁定解除，最后置
 *          block_cfg_access；未启用用户态访问时只做加锁与置位。
 *
 * @param[in] dev 目标设备
 */
void pci_cfg_access_lock(struct pci_dev *dev)
{
#ifdef CONFIG_PCI_USER_ACCESS
    might_sleep();

    raw_spin_lock_irq(&pci_lock);

    if (dev->block_cfg_access) {
        pci_wait_cfg(dev);
    }

    dev->block_cfg_access = 1;
    raw_spin_unlock_irq(&pci_lock);
#else
    raw_spin_lock_irq(&pci_lock);
    dev->block_cfg_access = 1;
    raw_spin_unlock_irq(&pci_lock);
#endif
}

EXPORT_SYMBOL_GPL(pci_cfg_access_lock);

/**
 * @brief 尝试锁定设备的配置空间访问
 *
 * @details 与 pci_cfg_access_lock 相同，但不会等待；可在原子上下文调用。
 *
 * @param[in] dev 目标设备
 * @return 已上锁返回 true；此前已被锁定返回 false
 */
bool pci_cfg_access_trylock(struct pci_dev *dev)
{
    uint64_t flags;
    bool     locked = true;

    raw_spin_lock_irq_save(&pci_lock, flags);

    if (dev->block_cfg_access) {
        locked = false;
    } else {
        dev->block_cfg_access = 1;
    }

    raw_spin_unlock_irq_restore(&pci_lock, flags);

    return locked;
}

EXPORT_SYMBOL_GPL(pci_cfg_access_trylock);

/**
 * @brief 解除设备的配置空间访问锁定
 *
 * @details 清除 block_cfg_access 并唤醒所有等待者；若调用时本就没有上锁，
 *          触发一次 WARN 但继续执行。
 *
 * @param[in] dev 目标设备
 */
void pci_cfg_access_unlock(struct pci_dev *dev)
{
    uint64_t flags;

    raw_spin_lock_irq_save(&pci_lock, flags);

    /* This indicates a problem in the caller, but we don't need
     * to kill them, unlike a double-block above. */
    WARN_ON(!dev->block_cfg_access);

    dev->block_cfg_access = 0;
    vmm_completion_complete(&__pci_cfg_completion);
    raw_spin_unlock_irq_restore(&pci_lock, flags);
}

EXPORT_SYMBOL_GPL(pci_cfg_access_unlock);

/**
 * @brief 读取 PCIe 能力结构的版本号
 *
 * @param[in] dev 目标设备
 * @return 能力寄存器中的版本字段
 */
static inline int pcie_cap_version(const struct pci_dev *dev)
{
    return pcie_caps_reg(dev) & PCI_EXP_FLAGS_VERS;
}

/**
 * @brief 判断设备类型是否实现链路控制寄存器
 *
 * @details 端点、传统端点、根端口、上行/下行端口以及 PCI/PCIe 桥都实现
 *          链路寄存器；根复合体事件收集器等类型不实现。
 *
 * @param[in] dev 目标设备
 * @return 实现时返回 true
 */
bool pcie_cap_has_lnkctl(const struct pci_dev *dev)
{
    int type = pci_pcie_type(dev);

    return type == PCI_EXP_TYPE_ENDPOINT || type == PCI_EXP_TYPE_LEG_END || type == PCI_EXP_TYPE_ROOT_PORT || type == PCI_EXP_TYPE_UPSTREAM ||
           type == PCI_EXP_TYPE_DOWNSTREAM || type == PCI_EXP_TYPE_PCI_BRIDGE || type == PCI_EXP_TYPE_PCIE_BRIDGE;
}

/**
 * @brief 判断设备是否实现插槽控制寄存器
 *
 * @details 只有根端口与下行端口，且能力寄存器声明了插槽时才算实现。
 *
 * @param[in] dev 目标设备
 * @return 实现时返回 true
 */
static inline bool pcie_cap_has_sltctl(const struct pci_dev *dev)
{
    int type = pci_pcie_type(dev);

    return (type == PCI_EXP_TYPE_ROOT_PORT || type == PCI_EXP_TYPE_DOWNSTREAM) && pcie_caps_reg(dev) & PCI_EXP_FLAGS_SLOT;
}

/**
 * @brief 判断设备是否实现根复合体控制寄存器
 *
 * @details 根端口与根复合体事件收集器实现该组寄存器。
 *
 * @param[in] dev 目标设备
 * @return 实现时返回 true
 */
static inline bool pcie_cap_has_rtctl(const struct pci_dev *dev)
{
    int type = pci_pcie_type(dev);

    return type == PCI_EXP_TYPE_ROOT_PORT || type == PCI_EXP_TYPE_RC_EC;
}

/**
 * @brief 判断 PCIe 能力结构中某个寄存器是否实现
 *
 * @details 非 PCIe 设备一律返回 false；标志、设备能力/控制/状态恒实现；
 *          链路、插槽、根复合体各组按设备类型判断；版本 2 及以上才实现
 *          各组的第二版寄存器；其余偏移一律视为未实现。
 *
 * @param[in] dev 目标设备
 * @param[in] pos 相对能力结构起点的寄存器偏移
 * @return 实现时返回 true
 */
static bool pcie_capability_reg_implemented(struct pci_dev *dev, int pos)
{
    if (!pci_is_pcie(dev)) {
        return false;
    }

    switch (pos) {
        case PCI_EXP_FLAGS:
            return true;

        case PCI_EXP_DEVCAP:
        case PCI_EXP_DEVCTL:
        case PCI_EXP_DEVSTA:
            return true;

        case PCI_EXP_LNKCAP:
        case PCI_EXP_LNKCTL:
        case PCI_EXP_LNKSTA:
            return pcie_cap_has_lnkctl(dev);

        case PCI_EXP_SLTCAP:
        case PCI_EXP_SLTCTL:
        case PCI_EXP_SLTSTA:
            return pcie_cap_has_sltctl(dev);

        case PCI_EXP_RTCTL:
        case PCI_EXP_RTCAP:
        case PCI_EXP_RTSTA:
            return pcie_cap_has_rtctl(dev);

        case PCI_EXP_DEVCAP2:
        case PCI_EXP_DEVCTL2:
        case PCI_EXP_LNKCAP2:
        case PCI_EXP_LNKCTL2:
        case PCI_EXP_LNKSTA2:
            return pcie_cap_version(dev) > 1;

        default:
            return false;
    }
}

/**
 * @brief 读取 PCIe 能力结构中的 16 位寄存器
 *
 * @details 仅适用于 PCI Express Capability，不适用于 AER、VC、ACS 等扩展
 *          能力。位置必须 2 字节对齐；能力未实现时返回 0 并把结果写 0，
 *          下游端口的 SLTSTA 例外，按规范硬连线为存在检测位。真实读取
 *          失败时也把结果清 0，避免把 0xFFFF 当成有效值。
 *
 * @param[in]  dev 目标设备
 * @param[in]  pos 相对能力结构起点的寄存器偏移
 * @param[out] val 读到的值
 * @return 0 表示成功（含寄存器未实现的情况）；对齐错误返回 -EINVAL；
 *         其他负值为配置访问错误
 */
int pcie_capability_read_word(struct pci_dev *dev, int pos, uint16_t *val)
{
    int ret;

    *val = 0;

    if (pos & 1) {
        return -EINVAL;
    }

    if (pcie_capability_reg_implemented(dev, pos)) {
        ret = pci_read_config_word(dev, pci_pcie_cap(dev) + pos, val);

        /*
         * Reset *val to 0 if pci_read_config_word() fails, it may
         * have been written as 0xFFFF if hardware error happens
         * during pci_read_config_word().
         */
        if (ret) {
            *val = 0;
        }

        return ret;
    }

    /*
     * For Functions that do not implement the Slot Capabilities,
     * Slot Status, and Slot Control registers, these spaces must
     * be hardwired to 0b, with the exception of the Presence Detect
     * State bit in the Slot Status register of Downstream Ports,
     * which must be hardwired to 1b.  (PCIe Base Spec 3.0, sec 7.8)
     */
    if (pci_is_pcie(dev) && pos == PCI_EXP_SLTSTA && pci_pcie_type(dev) == PCI_EXP_TYPE_DOWNSTREAM) {
        *val = PCI_EXP_SLTSTA_PDS;
    }

    return 0;
}

EXPORT_SYMBOL(pcie_capability_read_word);

/**
 * @brief 读取 PCIe 能力结构中的 32 位寄存器
 *
 * @details 位置必须 4 字节对齐；能力未实现时把结果写 0 并返回成功；真实
 *          读取失败时同样清 0，避免把 0xFFFFFFFF 当成有效值。
 *
 * @param[in]  dev 目标设备
 * @param[in]  pos 相对能力结构起点的寄存器偏移
 * @param[out] val 读到的值
 * @return 0 表示成功（含寄存器未实现的情况）；对齐错误返回 -EINVAL；
 *         其他负值为配置访问错误
 *
 * @note 未实现分支把偏移与 SLTCTL 比较，却写入 SLTSTA 的存在检测位，
 *       寄存器判断与取值来源不一致。属代码现状，本批仅登记不改。
 */
int pcie_capability_read_dword(struct pci_dev *dev, int pos, uint32_t *val)
{
    int ret;

    *val = 0;

    if (pos & 3) {
        return -EINVAL;
    }

    if (pcie_capability_reg_implemented(dev, pos)) {
        ret = pci_read_config_dword(dev, pci_pcie_cap(dev) + pos, val);

        /*
         * Reset *val to 0 if pci_read_config_dword() fails, it may
         * have been written as 0xFFFFFFFF if hardware error happens
         * during pci_read_config_dword().
         */
        if (ret) {
            *val = 0;
        }

        return ret;
    }

    if (pci_is_pcie(dev) && pos == PCI_EXP_SLTCTL && pci_pcie_type(dev) == PCI_EXP_TYPE_DOWNSTREAM) {
        *val = PCI_EXP_SLTSTA_PDS;
    }

    return 0;
}

EXPORT_SYMBOL(pcie_capability_read_dword);

/**
 * @brief 写 PCIe 能力结构中的 16 位寄存器
 *
 * @details 位置必须 2 字节对齐；寄存器未实现时静默返回成功，不触碰硬件。
 *
 * @param[in] dev 目标设备
 * @param[in] pos 相对能力结构起点的寄存器偏移
 * @param[in] val 要写入的值
 * @return 0 表示成功（含寄存器未实现的情况）；对齐错误返回 -EINVAL
 */
int pcie_capability_write_word(struct pci_dev *dev, int pos, uint16_t val)
{
    if (pos & 1) {
        return -EINVAL;
    }

    if (!pcie_capability_reg_implemented(dev, pos)) {
        return 0;
    }

    return pci_write_config_word(dev, pci_pcie_cap(dev) + pos, val);
}

EXPORT_SYMBOL(pcie_capability_write_word);

/**
 * @brief 写 PCIe 能力结构中的 32 位寄存器
 *
 * @details 位置必须 4 字节对齐；寄存器未实现时静默返回成功，不触碰硬件。
 *
 * @param[in] dev 目标设备
 * @param[in] pos 相对能力结构起点的寄存器偏移
 * @param[in] val 要写入的值
 * @return 0 表示成功（含寄存器未实现的情况）；对齐错误返回 -EINVAL
 */
int pcie_capability_write_dword(struct pci_dev *dev, int pos, uint32_t val)
{
    if (pos & 3) {
        return -EINVAL;
    }

    if (!pcie_capability_reg_implemented(dev, pos)) {
        return 0;
    }

    return pci_write_config_dword(dev, pci_pcie_cap(dev) + pos, val);
}

EXPORT_SYMBOL(pcie_capability_write_dword);

/**
 * @brief 原子的读改写 16 位 PCIe 能力寄存器
 *
 * @details 先读回当前值，清掉 clear 指定的位、置上 set 指定的位，再整体
 *          写回；读取失败时不写。
 *
 * @param[in] dev   目标设备
 * @param[in] pos   寄存器偏移
 * @param[in] clear 要清除的位掩码
 * @param[in] set   要置位的掩码
 * @return 0 表示成功；否则为读或写的错误码
 */
int pcie_capability_clear_and_set_word(struct pci_dev *dev, int pos, uint16_t clear, uint16_t set)
{
    int      ret;
    uint16_t val;

    ret = pcie_capability_read_word(dev, pos, &val);

    if (!ret) {
        val &= ~clear;
        val |= set;
        ret = pcie_capability_write_word(dev, pos, val);
    }

    return ret;
}

EXPORT_SYMBOL(pcie_capability_clear_and_set_word);

/**
 * @brief 原子的读改写 32 位 PCIe 能力寄存器
 *
 * @details 先读回当前值，清掉 clear 指定的位、置上 set 指定的位，再整体
 *          写回；读取失败时不写。
 *
 * @param[in] dev   目标设备
 * @param[in] pos   寄存器偏移
 * @param[in] clear 要清除的位掩码
 * @param[in] set   要置位的掩码
 * @return 0 表示成功；否则为读或写的错误码
 */
int pcie_capability_clear_and_set_dword(struct pci_dev *dev, int pos, uint32_t clear, uint32_t set)
{
    int      ret;
    uint32_t val;

    ret = pcie_capability_read_dword(dev, pos, &val);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!ret) {
        val &= ~clear;
        val |= set;
        ret = pcie_capability_write_dword(dev, pos, val);
    }

    return ret;
}

EXPORT_SYMBOL(pcie_capability_clear_and_set_dword);
