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
 * @file pci.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 总线服务核心：配置空间访问、能力遍历、电源管理与状态保存恢复
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  PCI Bus Services, see include/linux/pci.h for further explanation.
 *
 *  Copyright 1993 -- 1997 Drew Eckhardt, Frederic Potter,
 *  David Mosberger-Tang
 *
 *  Copyright 1997 -- 2000 Martin Mares <mj@ucw.cz>
 */
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/log2.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/pm.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#ifdef CONFIG_PCIEASPM
#include <linux/pci-aspm.h>
#endif
#include <linux/device.h>
#include <linux/interrupt.h>
#ifdef CONFIG_PCI_PM
#include <linux/pm_runtime.h>
#include <linux/pm_wakeup.h>
#endif
#include <asm-generic/pci-bridge.h>
#include <asm/setup.h>
#include <linux/dma-mapping.h>
#include <linux/pci_hotplug.h>
#include "pci.h"

#ifdef CONFIG_PCI_PM
const char *pci_power_names[] = {
    "error", "D0", "D1", "D2", "D3hot", "D3cold", "unknown",
};
EXPORT_SYMBOL_GPL(pci_power_names);

int isa_dma_bridge_buggy;
EXPORT_SYMBOL(isa_dma_bridge_buggy);

int pci_pci_problems;
EXPORT_SYMBOL(pci_pci_problems);

uint32_t pci_pm_d3_delay;

static void pci_pme_list_scan(struct work_struct *work);

static LIST_HEAD(pci_pme_list);
static DEFINE_MUTEX(pci_pme_list_mutex);
static DECLARE_DELAYED_WORK(pci_pme_work, pci_pme_list_scan);

struct pci_pme_device {
    list_head_t     list;
    struct pci_dev *dev;
};

#define PME_TIMEOUT 1000 /* How long between PME checks */

/**
 * @brief 进入 D3 状态前按需延时
 *
 * @details 取设备自身 d3_delay 与全局 pci_pm_d3_delay 的较大值，
 *          睡眠相应毫秒数，满足 PCI PM 规范对 D3 转换的延时要求。
 *
 * @param[in] dev 待处理的 PCI 设备
 */

static void pci_dev_d3_sleep(struct pci_dev *dev)
{
    uint32_t delay = dev->d3_delay;

    if (delay < pci_pm_d3_delay) {
        delay = pci_pm_d3_delay;
    }

    msleep(delay);
}
#endif /* CONFIG_PCI_PM */

#ifdef CONFIG_PCI_DOMAINS
int pci_domains_supported = 1;
#endif

#define DEFAULT_CARDBUS_IO_SIZE  (256)
#define DEFAULT_CARDBUS_MEM_SIZE (64 * 1024 * 1024)
/* pci=cbmemsize=nnM,cbiosize=nn can override this */
uint64_t pci_cardbus_io_size  = DEFAULT_CARDBUS_IO_SIZE;
uint64_t pci_cardbus_mem_size = DEFAULT_CARDBUS_MEM_SIZE;

#define DEFAULT_HOTPLUG_IO_SIZE  (256)
#define DEFAULT_HOTPLUG_MEM_SIZE (2 * 1024 * 1024)
/* pci=hpmemsize=nnM,hpiosize=nn can override this */
uint64_t pci_hotplug_io_size               = DEFAULT_HOTPLUG_IO_SIZE;
uint64_t pci_hotplug_mem_size              = DEFAULT_HOTPLUG_MEM_SIZE;

enum pcie_bus_config_types pcie_bus_config = PCIE_BUS_TUNE_OFF;

/*
 * The default CLS is used if arch didn't set CLS explicitly and not
 * all pci devices agree on the same value.  Arch can override either
 * the dfl or actual value as it sees fit.  Don't forget this is
 * measured in 32-bit words, not bytes.
 */
uint8_t pci_dfl_cache_line_size            = L1_CACHE_BYTES >> 2;
uint8_t pci_cache_line_size;

/*
 * If we set up a device for bus mastering, we need to check the latency
 * timer as certain BIOSes forget to set it properly.
 */
uint32_t pcibios_max_latency = 255;

#ifdef CONFIG_PCIEASPM
/* If set, the PCIe ARI capability will not be used. */
static bool pcie_ari_disabled;
#endif

#ifndef CONFIG_PCI_PM
/**
 * @brief 未启用 PCI 电源管理时的空实现
 *
 * @details 当前构建未定义 CONFIG_PCI_PM，电源状态切换被忽略。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 请求的电源状态
 *
 * @return 始终返回 0
 */

int pci_set_power_state(struct pci_dev *dev, pci_power_t state)
{
    return 0;
}
#endif

/**
 * @brief 求总线及其子总线中的最大总线号
 *
 * @details 以总线自身的 busn_res.end 为初值，递归遍历子总线取最大值。
 *
 * @param[in] bus 待搜索的 PCI 总线
 *
 * @return 总线子树中的最大总线号
 */
unsigned char pci_bus_max_busnr(struct pci_bus *bus)
{
    struct pci_bus *tmp;
    unsigned char   max, n;

    max = bus->busn_res.end;
    list_for_each_entry(tmp, &bus->children, node)
    {
        n = pci_bus_max_busnr(tmp);

        if (n > max) {
            max = n;
        }
    }
    return max;
}

EXPORT_SYMBOL_GPL(pci_bus_max_busnr);

#ifdef CONFIG_HAS_IOMEM
/**
 * @brief 将设备的 BAR 映射到内核虚拟地址空间
 *
 * @details 仅接受内存类型资源；若 BAR 不是内存资源则触发告警并返回
 *          NULL，否则按 BAR 起始地址与长度建立非缓存映射。
 *
 * @param[in] pdev 待处理的 PCI 设备
 * @param[in] bar BAR 索引
 *
 * @return 映射后的虚拟地址，失败或资源类型不符时返回 NULL
 */

void __iomem *pci_ioremap_bar(struct pci_dev *pdev, int bar)
{
    /*
     * Make sure the BAR is actually a memory resource, not an IO resource
     */
    if (!(pci_resource_flags(pdev, bar) & IORESOURCE_MEM)) {
        WARN_ON(1);
        return NULL;
    }

    return ioremap_nocache(pci_resource_start(pdev, bar), pci_resource_len(pdev, bar));
}

EXPORT_SYMBOL_GPL(pci_ioremap_bar);
#endif

#define PCI_FIND_CAP_TTL 48

/**
 * @brief 带剩余步数限制地遍历能力链表
 *
 * @details 从 pos 开始沿 PCI 能力链表查找指定能力 ID；每步同时递减
 *          ttl，遇到非法偏移或链表结束则停止，防止损坏设备造成死循环。
 *
 * @param[in] bus 目标设备所在总线
 * @param[in] devfn 目标设备的设备/功能号
 * @param[in] pos 起始配置空间偏移
 * @param[in] cap 待查找的能力 ID
 * @param[in,out] ttl 剩余可遍历步数，随遍历递减
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */

static int __pci_find_next_cap_ttl(struct pci_bus *bus, uint32_t devfn, uint8_t pos, int cap, int *ttl)
{
    uint8_t id;

    while ((*ttl)--) {
        pci_bus_read_config_byte(bus, devfn, pos, &pos);

        if (pos < 0x40) {
            break;
        }

        pos &= ~3;
        pci_bus_read_config_byte(bus, devfn, pos + PCI_CAP_LIST_ID, &id);

        if (id == 0xff) {
            break;
        }

        if (id == cap) {
            return pos;
        }

        pos += PCI_CAP_LIST_NEXT;
    }

    return 0;
}

/**
 * @brief 以默认步数上限遍历能力链表
 *
 * @details 使用 PCI_FIND_CAP_TTL 作为剩余步数调用
 *          __pci_find_next_cap_ttl()。
 *
 * @param[in] bus 目标设备所在总线
 * @param[in] devfn 目标设备的设备/功能号
 * @param[in] pos 起始配置空间偏移
 * @param[in] cap 待查找的能力 ID
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */

static int __pci_find_next_cap(struct pci_bus *bus, uint32_t devfn, uint8_t pos, int cap)
{
    int ttl = PCI_FIND_CAP_TTL;

    return __pci_find_next_cap_ttl(bus, devfn, pos, cap, &ttl);
}

/**
 * @brief 从指定位置继续查找下一处能力结构
 *
 * @details 在 pos 所指能力之后继续遍历能力链表，用于查找重复出现的
 *          同类能力（如厂商自定义能力）。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] pos 上一次找到的能力偏移
 * @param[in] cap 待查找的能力 ID
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */

int pci_find_next_capability(struct pci_dev *dev, uint8_t pos, int cap)
{
    return __pci_find_next_cap(dev->bus, dev->devfn, pos + PCI_CAP_LIST_NEXT, cap);
}

EXPORT_SYMBOL_GPL(pci_find_next_capability);

/**
 * @brief 求能力链表的起始偏移
 *
 * @details 读取状态寄存器确认能力链表存在，再按头类型选择普通/桥
 *          设备的 0x34 或 CardBus 设备的对应偏移。
 *
 * @param[in] bus 目标设备所在总线
 * @param[in] devfn 目标设备的设备/功能号
 * @param[in] hdr_type 配置空间头类型
 *
 * @return 能力链表起始偏移，无能力链表时返回 0
 */

static int __pci_bus_find_cap_start(struct pci_bus *bus, uint32_t devfn, uint8_t hdr_type)
{
    uint16_t status;

    pci_bus_read_config_word(bus, devfn, PCI_STATUS, &status);

    if (!(status & PCI_STATUS_CAP_LIST)) {
        return 0;
    }

    switch (hdr_type) {
        case PCI_HEADER_TYPE_NORMAL:
        case PCI_HEADER_TYPE_BRIDGE:
            return PCI_CAPABILITY_LIST;

        case PCI_HEADER_TYPE_CARDBUS:
            return PCI_CB_CAPABILITY_LIST;

        default:
            return 0;
    }

    return 0;
}

/**
 * @brief 查询设备是否支持指定 PCI 能力
 *
 * @details 先定位能力链表起点，再在链表中查找目标能力 ID。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] cap 能力 ID（如 PCI_CAP_ID_PM、PCI_CAP_ID_EXP 等）
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */
int pci_find_capability(struct pci_dev *dev, int cap)
{
    int pos;

    pos = __pci_bus_find_cap_start(dev->bus, dev->devfn, dev->hdr_type);

    if (pos) {
        pos = __pci_find_next_cap(dev->bus, dev->devfn, pos, cap);
    }

    return pos;
}

EXPORT_SYMBOL(pci_find_capability);

/**
 * @brief 查询尚未建立 pci_dev 的设备的 PCI 能力
 *
 * @details 直接通过总线与设备号访问配置空间，先读取头类型，
 *          再定位并遍历能力链表。
 *
 * @param[in] bus 目标设备所在总线
 * @param[in] devfn 目标设备的设备/功能号
 * @param[in] cap 能力 ID
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */
int pci_bus_find_capability(struct pci_bus *bus, uint32_t devfn, int cap)
{
    int     pos;
    uint8_t hdr_type;

    pci_bus_read_config_byte(bus, devfn, PCI_HEADER_TYPE, &hdr_type);

    pos = __pci_bus_find_cap_start(bus, devfn, hdr_type & 0x7f);

    if (pos) {
        pos = __pci_find_next_cap(bus, devfn, pos, cap);
    }

    return pos;
}

EXPORT_SYMBOL(pci_bus_find_capability);

/**
 * @brief 从指定位置继续查找下一处扩展能力
 *
 * @details 扩展能力位于 0x100 之后的配置空间，每个表项至少 8 字节；
 *          函数按表项中的 next 指针遍历，并以剩余表项数限制循环。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] start 起始偏移，0 表示从扩展能力区起点开始
 * @param[in] cap 扩展能力 ID
 *
 * @return 找到时返回扩展能力结构偏移，否则返回 0
 */
int pci_find_next_ext_capability(struct pci_dev *dev, int start, int cap)
{
    uint32_t header;
    int      ttl;
    int      pos = PCI_CFG_SPACE_SIZE;

    /* minimum 8 bytes per capability */
    ttl          = (PCI_CFG_SPACE_EXP_SIZE - PCI_CFG_SPACE_SIZE) / 8;

    if (dev->cfg_size <= PCI_CFG_SPACE_SIZE) {
        return 0;
    }

    if (start) {
        pos = start;
    }

    if (pci_read_config_dword(dev, pos, &header) != PCIBIOS_SUCCESSFUL) {
        return 0;
    }

    /*
     * If we have no capabilities, this is indicated by cap ID,
     * cap version and next pointer all being 0.
     */
    if (header == 0) {
        return 0;
    }

    while (ttl-- > 0) {
        if (PCI_EXT_CAP_ID(header) == cap && pos != start) {
            return pos;
        }

        pos = PCI_EXT_CAP_NEXT(header);

        if (pos < PCI_CFG_SPACE_SIZE) {
            break;
        }

        if (pci_read_config_dword(dev, pos, &header) != PCIBIOS_SUCCESSFUL) {
            break;
        }
    }

    return 0;
}

EXPORT_SYMBOL_GPL(pci_find_next_ext_capability);

/**
 * @brief 查询设备是否支持指定扩展能力
 *
 * @details 从扩展能力区起点开始调用 pci_find_next_ext_capability()。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] cap 扩展能力 ID
 *
 * @return 找到时返回扩展能力结构偏移，否则返回 0
 */
int pci_find_ext_capability(struct pci_dev *dev, int cap)
{
    return pci_find_next_ext_capability(dev, 0, cap);
}

EXPORT_SYMBOL_GPL(pci_find_ext_capability);

/**
 * @brief 在 HyperTransport 能力中查找指定子类型
 *
 * @details 先按 PCI_CAP_ID_HT 遍历能力链，再读取能力偏移 3 处的
 *          HT 子类型字段；从桥与主桥类型使用 3 位掩码，其余使用
 *          5 位掩码进行比较。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] pos 起始配置空间偏移
 * @param[in] ht_cap HT 能力子类型
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */

static int __pci_find_next_ht_cap(struct pci_dev *dev, int pos, int ht_cap)
{
    int     rc, ttl = PCI_FIND_CAP_TTL;
    uint8_t cap, mask;

    if (ht_cap == HT_CAPTYPE_SLAVE || ht_cap == HT_CAPTYPE_HOST) {
        mask = HT_3BIT_CAP_MASK;
    } else {
        mask = HT_5BIT_CAP_MASK;
    }

    pos = __pci_find_next_cap_ttl(dev->bus, dev->devfn, pos, PCI_CAP_ID_HT, &ttl);

    while (pos) {
        rc = pci_read_config_byte(dev, pos + 3, &cap);

        if (rc != PCIBIOS_SUCCESSFUL) {
            return 0;
        }

        if ((cap & mask) == ht_cap) {
            return pos;
        }

        pos = __pci_find_next_cap_ttl(dev->bus, dev->devfn, pos + PCI_CAP_LIST_NEXT, PCI_CAP_ID_HT, &ttl);
    }

    return 0;
}

/**
 * @brief 从指定位置继续查找 HyperTransport 能力
 *
 * @details 从 pos 之后开始调用 __pci_find_next_ht_cap()，
 *          用于枚举同一设备的多个 HT 能力。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] pos 上一次找到的能力偏移
 * @param[in] ht_cap HT 能力子类型
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */
int pci_find_next_ht_capability(struct pci_dev *dev, int pos, int ht_cap)
{
    return __pci_find_next_ht_cap(dev, pos + PCI_CAP_LIST_NEXT, ht_cap);
}

EXPORT_SYMBOL_GPL(pci_find_next_ht_capability);

/**
 * @brief 查询设备的 HyperTransport 能力
 *
 * @details 先定位能力链表起点，再查找指定子类型的 HT 能力。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] ht_cap HT 能力子类型
 *
 * @return 找到时返回能力结构偏移，否则返回 0
 */
int pci_find_ht_capability(struct pci_dev *dev, int ht_cap)
{
    int pos;

    pos = __pci_bus_find_cap_start(dev->bus, dev->devfn, dev->hdr_type);

    if (pos) {
        pos = __pci_find_next_ht_cap(dev, pos, ht_cap);
    }

    return pos;
}

EXPORT_SYMBOL_GPL(pci_find_ht_capability);

/**
 * @brief 查找能够容纳指定资源的父总线资源窗口
 *
 * @details 遍历设备所在总线的资源窗口，返回包含 res 的窗口；
 *          若窗口可预取而 BAR 不可预取，说明分配有误而返回 NULL。
 *          透明桥下可能同时存在正向与减式译码窗口，优先返回正向窗口。
 *
 * @param[in] dev 资源所属的 PCI 设备
 * @param[in] res 待查找父窗口的子资源
 *
 * @return 匹配的父资源指针，未找到时返回 NULL
 */
struct resource *pci_find_parent_resource(const struct pci_dev *dev, struct resource *res)
{
    const struct pci_bus *bus = dev->bus;
    struct resource      *r;
    int                   i;

    pci_bus_for_each_resource(bus, r, i)
    {
        if (!r) {
            continue;
        }

        if (res->start && resource_contains(r, res)) {

            /*
             * If the window is prefetchable but the BAR is
             * not, the allocator made a mistake.
             */
            if (r->flags & IORESOURCE_PREFETCH && !(res->flags & IORESOURCE_PREFETCH)) {
                return NULL;
            }

            /*
             * If we're below a transparent bridge, there may
             * be both a positively-decoded aperture and a
             * subtractively-decoded region that contain the BAR.
             * We want the positively-decoded one, so this depends
             * on pci_bus_for_each_resource() giving us those
             * first.
             */
            return r;
        }
    }
    return NULL;
}

EXPORT_SYMBOL(pci_find_parent_resource);

/**
 * @brief 等待状态寄存器中的挂起位清零
 *
 * @details 最多轮询 4 次，每次之间按 100ms、200ms、400ms 递增延时，
 *          读取 pos 处的状态字并检查 mask 位。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] pos 状态字所在的配置空间偏移
 * @param[in] mask 关注的挂起位掩码
 *
 * @return 挂起位已清零返回 1，超时仍置位返回 0
 */
int pci_wait_for_pending(struct pci_dev *dev, int pos, uint16_t mask)
{
    int i;

    /* Wait for Transaction Pending bit clean */
    for (i = 0; i < 4; i++) {
        uint16_t status;

        if (i) {
            msleep((1 << (i - 1)) * 100);
        }

        pci_read_config_word(dev, pos, &status);

        if (!(status & mask)) {
            return 1;
        }
    }

    return 0;
}

#ifdef CONFIG_PCI_PM
/**
 * @brief 恢复设备的全部 BAR
 *
 * @details 对 0 至 PCI_BRIDGE_RESOURCES-1 的每个标准资源调用
 *          pci_update_resource()，使设备重新可被驱动访问。
 *
 * @param[in] dev 待恢复的 PCI 设备
 */
static void pci_restore_bars(struct pci_dev *dev)
{
    int i;

    for (i = 0; i < PCI_BRIDGE_RESOURCES; i++) {
        pci_update_resource(dev, i);
    }
}

static struct pci_platform_pm_ops *pci_platform_pm;

/**
 * @brief 注册平台电源管理操作集
 *
 * @details 校验操作集是否实现了必需的回调，然后保存为全局平台
 *          电源管理实现。
 *
 * @param[in] ops 平台电源管理操作集
 *
 * @return 成功返回 0，操作集不完整返回 -EINVAL
 */

int pci_set_platform_pm(struct pci_platform_pm_ops *ops)
{
    if (!ops->is_manageable || !ops->set_state || !ops->choose_state || !ops->sleep_wake) {
        return -EINVAL;
    }

    pci_platform_pm = ops;
    return 0;
}

/**
 * @brief 判断平台能否管理该设备的电源
 *
 * @details 未注册平台操作集时返回 false，否则调用其 is_manageable 回调。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 平台可管理返回 true，否则返回 false
 */

static inline bool platform_pci_power_manageable(struct pci_dev *dev)
{
    return pci_platform_pm ? pci_platform_pm->is_manageable(dev) : false;
}

/**
 * @brief 请求平台设置设备电源状态
 *
 * @details 未注册平台操作集时返回 -ENOSYS，否则调用其 set_state 回调。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] t 目标电源状态
 *
 * @return 平台回调的返回值
 */

static inline int platform_pci_set_power_state(struct pci_dev *dev, pci_power_t t)
{
    return pci_platform_pm ? pci_platform_pm->set_state(dev, t) : -ENOSYS;
}

/**
 * @brief 由平台选择设备应进入的电源状态
 *
 * @details 未注册平台操作集时返回 PCI_POWER_ERROR，
 *          否则调用其 choose_state 回调。
 *
 * @param[in] dev 待处理的 PCI 设备
 *
 * @return 平台选择的电源状态，无平台支持时返回 PCI_POWER_ERROR
 */

static inline pci_power_t platform_pci_choose_state(struct pci_dev *dev)
{
    return pci_platform_pm ? pci_platform_pm->choose_state(dev) : PCI_POWER_ERROR;
}

/**
 * @brief 请求平台配置设备的睡眠唤醒能力
 *
 * @details 未注册平台操作集时返回 -ENODEV，否则调用其 sleep_wake 回调。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] enable 非零表示使能唤醒
 *
 * @return 平台回调的返回值
 */

static inline int platform_pci_sleep_wake(struct pci_dev *dev, bool enable)
{
    return pci_platform_pm ? pci_platform_pm->sleep_wake(dev, enable) : -ENODEV;
}

/**
 * @brief 请求平台配置设备的运行时唤醒能力
 *
 * @details 未注册平台操作集时返回 -ENODEV，否则调用其 run_wake 回调。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] enable 非零表示使能运行时唤醒
 *
 * @return 平台回调的返回值
 */

static inline int platform_pci_run_wake(struct pci_dev *dev, bool enable)
{
    return pci_platform_pm ? pci_platform_pm->run_wake(dev, enable) : -ENODEV;
}

/**
 * @brief 通过 PCI PM 寄存器切换设备电源状态
 *
 * @details 校验目标状态与当前状态、设备能力后改写 PMCSR 的 PowerState
 *          字段，并执行规范要求的转换延时；若从 D3hot 返回 D0 且设备
 *          可能发生内部复位，则恢复 BAR。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 目标电源状态（D0、D1、D2、D3hot）
 *
 * @return 成功返回 0，状态非法返回 -EINVAL，不支持 PM 或目标状态返回 -EIO
 */
static int pci_raw_set_power_state(struct pci_dev *dev, pci_power_t state)
{
    uint16_t pmcsr;
    bool     need_restore = false;

    /* Check if we're already there */
    if (dev->current_state == state) {
        return 0;
    }

    if (!dev->pm_cap) {
        return -EIO;
    }

    if (state < PCI_D0 || state > PCI_D3hot) {
        return -EINVAL;
    }

    /* Validate current state:
     * Can enter D0 from any state, but if we can only go deeper
     * to sleep if we're already in a low power state
     */
    if (state != PCI_D0 && dev->current_state <= PCI_D3cold && dev->current_state > state) {
        dev_err(&dev->dev, "invalid power transition (from state %d to %d)\n", dev->current_state, state);
        return -EINVAL;
    }

    /* check if this device supports the desired state */
    if ((state == PCI_D1 && !dev->d1_support) || (state == PCI_D2 && !dev->d2_support)) {
        return -EIO;
    }

    pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);

    /* If we're (effectively) in D3, force entire word to 0.
     * This doesn't affect PME_Status, disables PME_En, and
     * sets PowerState to 0.
     */
    switch (dev->current_state) {
        case PCI_D0:
        case PCI_D1:
        case PCI_D2:
            pmcsr &= ~PCI_PM_CTRL_STATE_MASK;
            pmcsr |= state;
            break;

        case PCI_D3hot:
        case PCI_D3cold:
        case PCI_UNKNOWN: /* Boot-up */
            if ((pmcsr & PCI_PM_CTRL_STATE_MASK) == PCI_D3hot && !(pmcsr & PCI_PM_CTRL_NO_SOFT_RESET)) {
                need_restore = true;
            }

        /* Fall-through: force to D0 */
        default:
            pmcsr = 0;
            break;
    }

    /* enter specified state */
    pci_write_config_word(dev, dev->pm_cap + PCI_PM_CTRL, pmcsr);

    /* Mandatory power management transition delays */
    /* see PCI PM 1.1 5.6.1 table 18 */
    if (state == PCI_D3hot || dev->current_state == PCI_D3hot) {
        pci_dev_d3_sleep(dev);
    } else if (state == PCI_D2 || dev->current_state == PCI_D2) {
        udelay(PCI_PM_D2_DELAY);
    }

    pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);
    dev->current_state = (pmcsr & PCI_PM_CTRL_STATE_MASK);

    if (dev->current_state != state && printk_ratelimit()) {
        dev_info(&dev->dev, "Refused to change power state, currently in D%d\n", dev->current_state);
    }

    /*
     * According to section 5.4.1 of the "PCI BUS POWER MANAGEMENT
     * INTERFACE SPECIFICATION, REV. 1.2", a device transitioning
     * from D3hot to D0 _may_ perform an internal reset, thereby
     * going to "D0 Uninitialized" rather than "D0 Initialized".
     * For example, at least some versions of the 3c905B and the
     * 3c556B exhibit this behaviour.
     *
     * At least some laptop BIOSen (e.g. the Thinkpad T21) leave
     * devices in a D3hot state at boot.  Consequently, we need to
     * restore at least the BARs so that the device will be
     * accessible to its driver.
     */
    if (need_restore) {
        pci_restore_bars(dev);
    }

    if (dev->bus->self) {
        pcie_aspm_pm_state_change(dev->bus->self);
    }

    return 0;
}

/**
 * @brief 读取并缓存设备的当前电源状态
 *
 * @details 有 PM 能力时从 PMCSR 读取；设备处于 D3cold 时配置空间不可
 *          访问，直接保持或设为 D3cold。无 PM 能力时采用传入状态。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 无 PM 能力时用于缓存的状态
 */
void pci_update_current_state(struct pci_dev *dev, pci_power_t state)
{
    if (dev->pm_cap) {
        uint16_t pmcsr;

        /*
         * Configuration space is not accessible for device in
         * D3cold, so just keep or set D3cold for safety
         */
        if (dev->current_state == PCI_D3cold) {
            return;
        }

        if (state == PCI_D3cold) {
            dev->current_state = PCI_D3cold;
            return;
        }

        pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);
        dev->current_state = (pmcsr & PCI_PM_CTRL_STATE_MASK);
    } else {
        dev->current_state = state;
    }
}

/**
 * @brief 强制将设备置于 D0 状态
 *
 * @details 平台可管理时先请求平台切换到 D0，再通过 PM 寄存器切换，
 *          最后同步缓存状态。
 *
 * @param[in] dev 待上电的 PCI 设备
 */
void pci_power_up(struct pci_dev *dev)
{
    if (platform_pci_power_manageable(dev)) {
        platform_pci_set_power_state(dev, PCI_D0);
    }

    pci_raw_set_power_state(dev, PCI_D0);
    pci_update_current_state(dev, PCI_D0);
}

/**
 * @brief 通过平台操作切换设备电源状态
 *
 * @details 平台可管理时调用平台回调并在成功后更新缓存状态；
 *          无平台支持且设备无 PM 能力时回退为 D0。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 目标电源状态
 *
 * @return 成功返回 0，无平台支持返回 -ENODEV
 */
static int pci_platform_power_transition(struct pci_dev *dev, pci_power_t state)
{
    int error;

    if (platform_pci_power_manageable(dev)) {
        error = platform_pci_set_power_state(dev, state);

        if (!error) {
            pci_update_current_state(dev, state);
        }
    } else {
        error = -ENODEV;
    }

    if (error && !dev->pm_cap) { /* Fall back to PCI_D0 */
        dev->current_state = PCI_D0;
    }

    return error;
}

/**
 * @brief 唤醒单个 PCI 设备
 *
 * @details 产生唤醒事件并请求运行时恢复，作为 pci_walk_bus() 的回调使用。
 *
 * @param[in] pci_dev 待唤醒的 PCI 设备
 * @param[in] ign 未使用的回调参数
 *
 * @return 始终返回 0
 */
static int pci_wakeup(struct pci_dev *pci_dev, void *ign)
{
    pci_wakeup_event(pci_dev);
    pm_request_resume(&pci_dev->dev);
    return 0;
}

/**
 * @brief 唤醒总线子树上的所有设备
 *
 * @details 对给定总线及其子总线逐设备调用 pci_wakeup()。
 *
 * @param[in] bus 待遍历的总线，可为 NULL
 */
static void pci_wakeup_bus(struct pci_bus *bus)
{
    if (bus) {
        pci_walk_bus(bus, pci_wakeup, NULL);
    }
}

/**
 * @brief 启动电源状态转换的平台侧预处理
 *
 * @details 仅在目标为 D0 时动作：先请求平台切换；若设备从 D3cold 恢复，
 *          按 d3cold_delay 延时并唤醒下级总线，使整条层次重新进入可挂起
 *          状态。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 目标电源状态
 */
static void __pci_start_power_transition(struct pci_dev *dev, pci_power_t state)
{
    if (state == PCI_D0) {
        pci_platform_power_transition(dev, PCI_D0);

        /*
         * Mandatory power management transition delays, see
         * PCI Express Base Specification Revision 2.0 Section
         * 6.6.1: Conventional Reset.  Do not delay for
         * devices powered on/off by corresponding bridge,
         * because have already delayed for the bridge.
         */
        if (dev->runtime_d3cold) {
            msleep(dev->d3cold_delay);
            /*
             * When powering on a bridge from D3cold, the
             * whole hierarchy may be powered on into
             * D0uninitialized state, resume them to give
             * them a chance to suspend again
             */
            pci_wakeup_bus(dev->subordinate);
        }
    }
}

/**
 * @brief 设置单个设备的当前电源状态缓存
 *
 * @details 从 data 取出状态值写入设备，作为 pci_walk_bus() 的回调使用。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] data 指向 pci_power_t 状态值的指针
 *
 * @return 始终返回 0
 */
static int __pci_dev_set_current_state(struct pci_dev *dev, void *data)
{
    pci_power_t state  = *(pci_power_t *)data;

    dev->current_state = state;
    return 0;
}

/**
 * @brief 设置总线子树上所有设备的当前电源状态
 *
 * @details 以 __pci_dev_set_current_state() 为回调遍历总线。
 *
 * @param[in] bus 待遍历的总线，可为 NULL
 * @param[in] state 要写入的电源状态
 */
static void __pci_bus_set_current_state(struct pci_bus *bus, pci_power_t state)
{
    if (bus) {
        pci_walk_bus(bus, __pci_dev_set_current_state, &state);
    }
}

/**
 * @brief 完成设备电源状态转换的平台侧处理
 *
 * @details 目标状态必须高于 D0；请求平台切换成功后，若进入 D3cold，
 *          则将下级总线上的设备状态一并标记为 D3cold。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 目标电源状态
 *
 * @return 成功返回 0，状态不大于 D0 返回 -EINVAL
 */
int __pci_complete_power_transition(struct pci_dev *dev, pci_power_t state)
{
    int ret;

    if (state <= PCI_D0) {
        return -EINVAL;
    }

    ret = pci_platform_power_transition(dev, state);

    /* Power off the bridge may power off the whole hierarchy */
    if (!ret && state == PCI_D3cold) {
        __pci_bus_set_current_state(dev->subordinate, PCI_D3cold);
    }

    return ret;
}

EXPORT_SYMBOL_GPL(__pci_complete_power_transition);

/**
 * @brief 设置 PCI 设备的电源状态
 *
 * @details 将请求状态限制在 D0..D3cold 范围内；对不支持 D1/D2 的设备
 *          忽略相关请求，带 NO_D3 标记的设备不进入 D3；D3cold 先以
 *          原生方式进入 D3hot 再由平台完成转换。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] state 目标电源状态
 *
 * @return 成功返回 0，状态非法返回 -EINVAL，设备不支持时返回 -EIO
 */
int pci_set_power_state(struct pci_dev *dev, pci_power_t state)
{
    int error;

    /* bound the state we're entering */
    if (state > PCI_D3cold) {
        state = PCI_D3cold;
    } else if (state < PCI_D0) {
        state = PCI_D0;
    } else if ((state == PCI_D1 || state == PCI_D2) && pci_no_d1d2(dev)) {
        /*
         * If the device or the parent bridge do not support PCI PM,
         * ignore the request if we're doing anything other than putting
         * it into D0 (which would only happen on boot).
         */
        return 0;
    }

    /* Check if we're already there */
    if (dev->current_state == state) {
        return 0;
    }

    __pci_start_power_transition(dev, state);

    /* This device is quirked not to be put into D3, so
       don't put it in D3 */
    if (state >= PCI_D3hot && (dev->dev_flags & PCI_DEVICE_FLAGS_NO_D3)) {
        return 0;
    }

    /*
     * To put device in D3cold, we put device into D3hot in native
     * way, then put device into D3cold with platform ops
     */
    error = pci_raw_set_power_state(dev, state > PCI_D3hot ? PCI_D3hot : state);

    if (!__pci_complete_power_transition(dev, state)) {
        error = 0;
    }

    return error;
}

EXPORT_SYMBOL(pci_set_power_state);

/**
 * @brief 为挂起操作选择设备应进入的电源状态
 *
 * @details 无 PM 能力的设备保持 D0；否则优先采用平台选择结果，
 *          再按系统挂起事件映射：开机事件为 D0，冻结/挂起/休眠为 D3hot。
 *
 * @param[in] dev 待挂起的 PCI 设备
 * @param[in] state 系统挂起事件
 *
 * @return 适合该设备与事件的 PCI 电源状态
 */

pci_power_t pci_choose_state(struct pci_dev *dev, pm_message_t state)
{
    pci_power_t ret;

    if (!dev->pm_cap) {
        return PCI_D0;
    }

    ret = platform_pci_choose_state(dev);

    if (ret != PCI_POWER_ERROR) {
        return ret;
    }

    switch (state.event) {
        case PM_EVENT_ON:
            return PCI_D0;

        case PM_EVENT_FREEZE:
        case PM_EVENT_PRETHAW:

        /* REVISIT both freeze and pre-thaw "should" use D0 */
        case PM_EVENT_SUSPEND:
        case PM_EVENT_HIBERNATE:
            return PCI_D3hot;

        default:
            dev_info(&dev->dev, "unrecognized suspend event %d\n", state.event);
            BUG();
    }

    return PCI_D0;
}

EXPORT_SYMBOL(pci_choose_state);

#define PCI_EXP_SAVE_REGS 7

/**
 * @brief 在已保存能力链表中查找指定能力
 *
 * @details 按能力编号与是否为扩展能力匹配已保存的能力状态。
 *
 * @param[in] pci_dev 待查询的 PCI 设备
 * @param[in] cap 能力编号
 * @param[in] extended 非零表示扩展能力
 *
 * @return 匹配的保存状态节点，未找到时返回 NULL
 */

static struct pci_cap_saved_state *_pci_find_saved_cap(struct pci_dev *pci_dev, uint16_t cap, bool extended)
{
    struct pci_cap_saved_state *tmp;

    hlist_for_each_entry(tmp, &pci_dev->saved_cap_space, next)
    {
        if (tmp->cap.cap_extended == extended && tmp->cap.cap_nr == cap) {
            return tmp;
        }
    }
    return NULL;
}

/**
 * @brief 查找已保存的普通 PCI 能力状态
 *
 * @details 以 extended=false 调用 _pci_find_saved_cap()。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] cap 能力编号
 *
 * @return 匹配的保存状态节点，未找到时返回 NULL
 */

struct pci_cap_saved_state *pci_find_saved_cap(struct pci_dev *dev, char cap)
{
    return _pci_find_saved_cap(dev, cap, false);
}

/**
 * @brief 查找已保存的扩展能力状态
 *
 * @details 以 extended=true 调用 _pci_find_saved_cap()。
 *
 * @param[in] dev 待查询的 PCI 设备
 * @param[in] cap 扩展能力编号
 *
 * @return 匹配的保存状态节点，未找到时返回 NULL
 */

struct pci_cap_saved_state *pci_find_saved_ext_cap(struct pci_dev *dev, uint16_t cap)
{
    return _pci_find_saved_cap(dev, cap, true);
}

/**
 * @brief 保存 PCIe 能力中的 7 个控制寄存器
 *
 * @details 仅对 PCIe 设备生效；保存 DEVCTL、LNKCTL、SLTCTL、RTCTL、
 *          DEVCTL2、LNKCTL2 与 SLTCTL2。未预先分配保存缓冲区时报错。
 *
 * @param[in] dev 待保存的 PCI 设备
 *
 * @return 成功返回 0，缺少保存缓冲区返回 -ENOMEM
 */

static int pci_save_pcie_state(struct pci_dev *dev)
{
    int                         i = 0;
    struct pci_cap_saved_state *save_state;
    uint16_t                   *cap;

    if (!pci_is_pcie(dev)) {
        return 0;
    }

    save_state = pci_find_saved_cap(dev, PCI_CAP_ID_EXP);

    if (!save_state) {
        dev_err(&dev->dev, "buffer not found in %s\n", __func__);
        return -ENOMEM;
    }

    cap = (uint16_t *)&save_state->cap.data[0];
    pcie_capability_read_word(dev, PCI_EXP_DEVCTL, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_LNKCTL, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_SLTCTL, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_RTCTL, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_DEVCTL2, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_LNKCTL2, &cap[i++]);
    pcie_capability_read_word(dev, PCI_EXP_SLTCTL2, &cap[i++]);

    return 0;
}

/**
 * @brief 恢复 PCIe 能力中的 7 个控制寄存器
 *
 * @details 从保存缓冲区按保存顺序写回各寄存器；无保存数据时直接返回。
 *
 * @param[in] dev 待恢复的 PCI 设备
 */

static void pci_restore_pcie_state(struct pci_dev *dev)
{
    int                         i = 0;
    struct pci_cap_saved_state *save_state;
    uint16_t                   *cap;

    save_state = pci_find_saved_cap(dev, PCI_CAP_ID_EXP);

    if (!save_state) {
        return;
    }

    cap = (uint16_t *)&save_state->cap.data[0];
    pcie_capability_write_word(dev, PCI_EXP_DEVCTL, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_LNKCTL, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_SLTCTL, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_RTCTL, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_DEVCTL2, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_LNKCTL2, cap[i++]);
    pcie_capability_write_word(dev, PCI_EXP_SLTCTL2, cap[i++]);
}

/**
 * @brief 保存 PCI-X 命令寄存器
 *
 * @details 仅对带 PCI-X 能力的设备生效，将 PCI_X_CMD 写入保存缓冲区；
 *          未预先分配缓冲区时报错。
 *
 * @param[in] dev 待保存的 PCI 设备
 *
 * @return 成功返回 0，缺少保存缓冲区返回 -ENOMEM
 */

static int pci_save_pcix_state(struct pci_dev *dev)
{
    int                         pos;
    struct pci_cap_saved_state *save_state;

    pos = pci_find_capability(dev, PCI_CAP_ID_PCIX);

    if (pos <= 0) {
        return 0;
    }

    save_state = pci_find_saved_cap(dev, PCI_CAP_ID_PCIX);

    if (!save_state) {
        dev_err(&dev->dev, "buffer not found in %s\n", __func__);
        return -ENOMEM;
    }

    pci_read_config_word(dev, pos + PCI_X_CMD, (uint16_t *)save_state->cap.data);

    return 0;
}

/**
 * @brief 恢复 PCI-X 命令寄存器
 *
 * @details 若设备同时存在 PCI-X 能力与保存数据，则将保存值写回
 *          PCI_X_CMD。
 *
 * @param[in] dev 待恢复的 PCI 设备
 */

static void pci_restore_pcix_state(struct pci_dev *dev)
{
    int                         i = 0, pos;
    struct pci_cap_saved_state *save_state;
    uint16_t                   *cap;

    save_state = pci_find_saved_cap(dev, PCI_CAP_ID_PCIX);
    pos        = pci_find_capability(dev, PCI_CAP_ID_PCIX);

    if (!save_state || pos <= 0) {
        return;
    }

    cap = (uint16_t *)&save_state->cap.data[0];

    pci_write_config_word(dev, pos + PCI_X_CMD, cap[i++]);
}

/**
 * @brief 保存设备配置空间及各类能力状态
 *
 * @details 读取配置空间前 16 个双字，再依次保存 PCIe、PCI-X 与
 *          虚拟通道状态；任一保存失败即返回错误。
 *
 * @param[in] dev 待保存的 PCI 设备
 *
 * @return 成功返回 0，能力状态保存失败时返回对应错误码
 */
int pci_save_state(struct pci_dev *dev)
{
    int i;

    /* XXX: 100% dword access ok here? */
    for (i = 0; i < 16; i++) {
        pci_read_config_dword(dev, i * 4, &dev->saved_config_space[i]);
    }

    dev->state_saved = true;

    i                = pci_save_pcie_state(dev);

    if (i != 0) {
        return i;
    }

    i = pci_save_pcix_state(dev);

    if (i != 0) {
        return i;
    }

    return pci_save_vc_state(dev);
}

EXPORT_SYMBOL(pci_save_state);

/**
 * @brief 恢复配置空间中的一个双字
 *
 * @details 若当前值与保存值不同则写回；retry 大于 0 时写后回读校验，
 *          仍不一致则延时 1ms 重试，直至重试次数耗尽。
 *
 * @param[in] pdev 待恢复的 PCI 设备
 * @param[in] offset 配置空间偏移
 * @param[in] saved_val 保存的原始值
 * @param[in] retry 回读校验的重试次数
 */

static void pci_restore_config_dword(struct pci_dev *pdev, int offset, uint32_t saved_val, int retry)
{
    uint32_t val;

    pci_read_config_dword(pdev, offset, &val);

    if (val == saved_val) {
        return;
    }

    for (;;) {
        dev_dbg(&pdev->dev, "restoring config space at offset %#x (was %#x, writing %#x)\n", offset, val, saved_val);
        pci_write_config_dword(pdev, offset, saved_val);

        if (retry-- <= 0) {
            return;
        }

        pci_read_config_dword(pdev, offset, &val);

        if (val == saved_val) {
            return;
        }

        mdelay(1);
    }
}

/**
 * @brief 恢复配置空间中指定范围的双字
 *
 * @details 从 end 到 start 逆序逐个调用 pci_restore_config_dword()，
 *          使 BAR 先于命令寄存器恢复。
 *
 * @param[in] pdev 待恢复的 PCI 设备
 * @param[in] start 起始双字索引
 * @param[in] end 结束双字索引（含）
 * @param[in] retry 回读校验的重试次数
 */

static void pci_restore_config_space_range(struct pci_dev *pdev, int start, int end, int retry)
{
    int index;

    for (index = end; index >= start; index--) {
        pci_restore_config_dword(pdev, 4 * index, pdev->saved_config_space[index], retry);
    }
}

/**
 * @brief 按设备头类型恢复配置空间
 *
 * @details 普通设备先恢复 0x28..0x3c，再以重试方式恢复 BAR（0x10..0x24），
 *          最后恢复 0x00..0x0c；其他头类型整体恢复前 16 个双字。
 *
 * @param[in] pdev 待恢复的 PCI 设备
 */

static void pci_restore_config_space(struct pci_dev *pdev)
{
    if (pdev->hdr_type == PCI_HEADER_TYPE_NORMAL) {
        pci_restore_config_space_range(pdev, 10, 15, 0);
        /* Restore BARs before the command register. */
        pci_restore_config_space_range(pdev, 4, 9, 10);
        pci_restore_config_space_range(pdev, 0, 3, 0);
    } else {
        pci_restore_config_space_range(pdev, 0, 15, 0);
    }
}

/**
 * @brief 恢复设备此前保存的状态
 *
 * @details 无保存状态时直接返回；否则先恢复 PCIe、ATS 与虚拟通道能力，
 *          再恢复配置空间，最后恢复 PCI-X、MSI 与 SR-IOV 状态。
 *
 * @param[in] dev 待恢复的 PCI 设备
 */
void pci_restore_state(struct pci_dev *dev)
{
    if (!dev->state_saved) {
        return;
    }

    /* PCI Express register must be restored first */
    pci_restore_pcie_state(dev);
    pci_restore_ats_state(dev);
    pci_restore_vc_state(dev);

    pci_restore_config_space(dev);

    pci_restore_pcix_state(dev);
    pci_restore_msi_state(dev);
    pci_restore_iov_state(dev);

    dev->state_saved = false;
}

EXPORT_SYMBOL(pci_restore_state);

struct pci_saved_state {
    uint32_t                  config_space[16];
    struct pci_cap_saved_data cap[0];
};

/**
 * @brief 将已保存状态复制到可独立保存的内存块
 *
 * @details 按配置空间与各能力保存数据的实际大小一次性分配内存，
 *          复制配置空间和能力链表内容，供后续恢复或迁移使用。
 *
 * @param[in] dev 待处理的 PCI 设备
 *
 * @return 成功返回保存状态块指针，无保存状态或内存不足时返回 NULL
 */
struct pci_saved_state *pci_store_saved_state(struct pci_dev *dev)
{
    struct pci_saved_state     *state;
    struct pci_cap_saved_state *tmp;
    struct pci_cap_saved_data  *cap;
    size_t                      size;

    if (!dev->state_saved) {
        return NULL;
    }

    size = sizeof(*state) + sizeof(struct pci_cap_saved_data);

    hlist_for_each_entry(tmp, &dev->saved_cap_space, next) size += sizeof(struct pci_cap_saved_data) + tmp->cap.size;

    state = kzalloc(size, GFP_KERNEL);

    if (!state) {
        return NULL;
    }

    memcpy(state->config_space, dev->saved_config_space, sizeof(state->config_space));

    cap = state->cap;
    hlist_for_each_entry(tmp, &dev->saved_cap_space, next)
    {
        size_t len = sizeof(struct pci_cap_saved_data) + tmp->cap.size;
        memcpy(cap, &tmp->cap, len);
        cap = (struct pci_cap_saved_data *)((uint8_t *)cap + len);
    }
    /* Empty cap_save terminates list */

    return state;
}

EXPORT_SYMBOL_GPL(pci_store_saved_state);

/**
 * @brief 将外部保存状态载入设备
 *
 * @details 复制配置空间，并逐项把能力保存数据写回设备上已分配的
 *          对应缓冲区；能力编号、类型或大小不匹配则报错。
 *
 * @param[in] dev 待恢复的 PCI 设备
 * @param[in] state pci_store_saved_state() 返回的状态块，可为 NULL
 *
 * @return 成功返回 0，状态块与设备能力不匹配返回 -EINVAL
 */
int pci_load_saved_state(struct pci_dev *dev, struct pci_saved_state *state)
{
    struct pci_cap_saved_data *cap;

    dev->state_saved = false;

    if (!state) {
        return 0;
    }

    memcpy(dev->saved_config_space, state->config_space, sizeof(state->config_space));

    cap = state->cap;

    while (cap->size) {
        struct pci_cap_saved_state *tmp;

        tmp = _pci_find_saved_cap(dev, cap->cap_nr, cap->cap_extended);

        if (!tmp || tmp->cap.size != cap->size) {
            return -EINVAL;
        }

        memcpy(tmp->cap.data, cap->data, tmp->cap.size);
        cap = (struct pci_cap_saved_data *)((uint8_t *)cap + sizeof(struct pci_cap_saved_data) + cap->size);
    }

    dev->state_saved = true;
    return 0;
}

EXPORT_SYMBOL_GPL(pci_load_saved_state);

/**
 * @brief 载入保存状态并释放状态块
 *
 * @details 调用 pci_load_saved_state() 后释放 *state 并将其置为 NULL。
 *
 * @param[in] dev 待恢复的 PCI 设备
 * @param[in,out] state 指向保存状态块指针的指针
 *
 * @return pci_load_saved_state() 的返回值
 */
int pci_load_and_free_saved_state(struct pci_dev *dev, struct pci_saved_state **state)
{
    int ret = pci_load_saved_state(dev, *state);
    kfree(*state);
    *state = NULL;
    return ret;
}

EXPORT_SYMBOL_GPL(pci_load_and_free_saved_state);
#endif /* CONFIG_PCI_PM */

/**
 * @brief 体系结构相关的设备使能默认实现
 *
 * @details 默认直接启用设备指定的资源条，平台可提供强符号覆盖。
 *
 * @param[in] dev 待使能的 PCI 设备
 * @param[in] bars 需要启用的资源位图
 *
 * @return 成功返回 0，失败返回负错误码
 */

int __weak pcibios_enable_device(struct pci_dev *dev, int bars)
{
    return pci_enable_resources(dev, bars);
}

/**
 * @brief 执行设备使能的核心流程
 *
 * @details 先将设备置为 D0，必要时配置上游桥的 ASPM；随后调用
 *          pcibios_enable_device() 启用资源、执行 enable 阶段修正，
 *          并在未使用 MSI/MSI-X 时解除 INTx 屏蔽。
 *
 * @param[in] dev 待使能的 PCI 设备
 * @param[in] bars 需要启用的资源位图
 *
 * @return 成功返回 0，失败返回负错误码
 */

static int do_pci_enable_device(struct pci_dev *dev, int bars)
{
    int err;

#ifdef CONFIG_PCIEASPM
    struct pci_dev *bridge;
#endif

    uint16_t cmd;
    uint8_t  pin;

    err = pci_set_power_state(dev, PCI_D0);

    if (err < 0 && err != -EIO) {
        return err;
    }

#ifdef CONFIG_PCIEASPM
    bridge = pci_upstream_bridge(dev);

    if (bridge) {
        pcie_aspm_powersave_config_link(bridge);
    }

#endif

    err = pcibios_enable_device(dev, bars);

    if (err < 0) {
        return err;
    }

    pci_fixup_device(pci_fixup_enable, dev);

    if (dev->msi_enabled || dev->msix_enabled) {
        return 0;
    }

    pci_read_config_byte(dev, PCI_INTERRUPT_PIN, &pin);

    if (pin) {
        pci_read_config_word(dev, PCI_COMMAND, &cmd);

        if (cmd & PCI_COMMAND_INTX_DISABLE) {
            pci_write_config_word(dev, PCI_COMMAND, cmd & ~PCI_COMMAND_INTX_DISABLE);
        }
    }

    return 0;
}

/**
 * @brief 重新使能此前被禁用的设备
 *
 * @details 仅当设备的使能计数非零时按全部资源重新执行使能流程；
 *          本函数是默认恢复流程的后端，普通代码不应直接调用。
 *
 * @param[in] dev 待重新使能的 PCI 设备
 *
 * @return 成功返回 0，失败返回负错误码
 */
int pci_reenable_device(struct pci_dev *dev)
{
    if (pci_is_enabled(dev)) {
        return do_pci_enable_device(dev, (1 << PCI_NUM_RESOURCES) - 1);
    }

    return 0;
}

EXPORT_SYMBOL(pci_reenable_device);

/**
 * @brief 递归使能设备的上游桥
 *
 * @details 先使能更上游的桥，再使能本桥并确保其总线主控开启；
 *          使能失败仅告警并继续。
 *
 * @param[in] dev 待使能的桥设备
 */

static void pci_enable_bridge(struct pci_dev *dev)
{
    struct pci_dev *bridge;
    int             retval;

    bridge = pci_upstream_bridge(dev);

    if (bridge) {
        pci_enable_bridge(bridge);
    }

    if (pci_is_enabled(dev)) {
        if (!dev->is_busmaster) {
            pci_set_master(dev);
        }

        return;
    }

    retval = pci_enable_device(dev);

    if (retval) {
        dev_err(&dev->dev, "Error enabling bridge (%d), continuing\n", retval);
    }

    pci_set_master(dev);
}

/**
 * @brief 按资源类型标志使能设备
 *
 * @details 先同步设备当前电源状态；使能计数递增后若为首次使能，
 *          则使能上游桥、按标志汇总需要启用的 BAR 位图并执行使能流程。
 *
 * @param[in] dev 待使能的 PCI 设备
 * @param[in] flags 需要启用的资源类型（IORESOURCE_IO/MEM）
 *
 * @return 成功返回 0，失败返回负错误码
 */

static int pci_enable_device_flags(struct pci_dev *dev, uint64_t flags)
{
    struct pci_dev *bridge;
    int             err;
    int             i, bars = 0;

#ifdef CONFIG_PCI_PM

    /*
     * Power state could be unknown at this point, either due to a fresh
     * boot or a device removal call.  So get the current power state
     * so that things like MSI message writing will behave as expected
     * (e.g. if the device really is in D0 at enable time).
     */
    if (dev->pm_cap) {
        uint16_t pmcsr;
        pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);
        dev->current_state = (pmcsr & PCI_PM_CTRL_STATE_MASK);
    }

#endif

    if (atomic_inc_return(&dev->enable_cnt) > 1) {
        return 0; /* already enabled */
    }

    bridge = pci_upstream_bridge(dev);

    if (bridge) {
        pci_enable_bridge(bridge);
    }

    /* only skip sriov related */
    for (i = 0; i <= PCI_ROM_RESOURCE; i++) {
        if (dev->resource[i].flags & flags) {
            bars |= (1 << i);
        }
    }

    for (i = PCI_BRIDGE_RESOURCES; i < DEVICE_COUNT_RESOURCE; i++) {
        if (dev->resource[i].flags & flags) {
            bars |= (1 << i);
        }
    }

    err = do_pci_enable_device(dev, bars);

    if (err < 0) {
        atomic_dec(&dev->enable_cnt);
    }

    return err;
}

/**
 * @brief 使能设备并启用其 I/O 资源
 *
 * @details 以 IORESOURCE_IO 调用 pci_enable_device_flags()。
 *
 * @param[in] dev 待使能的 PCI 设备
 *
 * @return 成功返回 0，失败返回负错误码
 */
int pci_enable_device_io(struct pci_dev *dev)
{
    return pci_enable_device_flags(dev, IORESOURCE_IO);
}

EXPORT_SYMBOL(pci_enable_device_io);

/**
 * @brief 使能设备并启用其内存资源
 *
 * @details 以 IORESOURCE_MEM 调用 pci_enable_device_flags()。
 *
 * @param[in] dev 待使能的 PCI 设备
 *
 * @return 成功返回 0，失败返回负错误码
 */
int pci_enable_device_mem(struct pci_dev *dev)
{
    return pci_enable_device_flags(dev, IORESOURCE_MEM);
}

EXPORT_SYMBOL(pci_enable_device_mem);

/**
 * @brief 使能设备并启用其 I/O 与内存资源
 *
 * @details 以 IORESOURCE_MEM | IORESOURCE_IO 调用
 *          pci_enable_device_flags()；重复调用只增加使能计数。
 *
 * @param[in] dev 待使能的 PCI 设备
 *
 * @return 成功返回 0，失败返回负错误码
 */
int pci_enable_device(struct pci_dev *dev)
{
    return pci_enable_device_flags(dev, IORESOURCE_MEM | IORESOURCE_IO);
}

EXPORT_SYMBOL(pci_enable_device);

/*
 * Managed PCI resources.  This manages device on/off, intx/msi/msix
 * on/off and BAR regions.  pci_dev itself records msi/msix status, so
 * there's no need to track it separately.  pci_device_resource is initialized
 * when a device is enabled using managed PCI device enable interface.
 */
struct pci_device_resource {
    uint32_t enabled      : 1;
    uint32_t pinned       : 1;
    uint32_t orig_intx    : 1;
    uint32_t restore_intx : 1;
    uint32_t region_mask;
};

/**
 * @brief 托管式设备资源的释放回调
 *
 * @details 驱动解绑时调用：关闭 MSI/MSI-X，释放此前请求的资源条，
 *          按需恢复 INTx 屏蔽状态，并在设备已使能且未被钉住时禁用设备。
 *
 * @param[in] gendev 关联的通用设备对象
 * @param[in] res 托管资源记录
 */

static void pcim_release(vmm_device_t *gendev, void *res)
{
    struct pci_dev *dev              = container_of(gendev, struct pci_dev, dev);
    struct pci_device_resource *this = res;
    int i;

    if (dev->msi_enabled) {
        pci_disable_msi(dev);
    }

    if (dev->msix_enabled) {
        pci_disable_msix(dev);
    }

    for (i = 0; i < DEVICE_COUNT_RESOURCE; i++) {
        if (this->region_mask & (1 << i)) {
            pci_release_region(dev, i);
        }
    }

    if (this->restore_intx) {
        pci_intx(dev, this->orig_intx);
    }

    if (this->enabled && !this->pinned) {
        pci_disable_device(dev);
    }
}

/**
 * @brief 获取或新建托管资源记录
 *
 * @details 先查找设备上已有的记录；不存在时分配并注册到设备资源框架，
 *          注册后记录会随设备释放自动清理。
 *
 * @param[in] pdev 待处理的 PCI 设备
 *
 * @return 托管资源记录指针，分配失败时返回 NULL
 */

static struct pci_device_resource *get_pci_dr(struct pci_dev *pdev)
{
    struct pci_device_resource *dr, *new_dr;

    dr = device_resource_find(&pdev->dev, pcim_release, NULL, NULL);

    if (dr) {
        return dr;
    }

    new_dr = device_resource_alloc(pcim_release, sizeof(*new_dr), GFP_KERNEL);

    if (!new_dr) {
        return NULL;
    }

    return device_resource_get(&pdev->dev, new_dr, NULL, NULL);
}

/**
 * @brief 查找已存在的托管资源记录
 *
 * @details 仅对托管设备查找记录，非托管设备直接返回 NULL。
 *
 * @param[in] pdev 待处理的 PCI 设备
 *
 * @return 托管资源记录指针，无记录时返回 NULL
 */

static struct pci_device_resource *find_pci_dr(struct pci_dev *pdev)
{
    if (pci_is_managed(pdev)) {
        return device_resource_find(&pdev->dev, pcim_release, NULL, NULL);
    }

    return NULL;
}

/**
 * @brief 托管式使能 PCI 设备
 *
 * @details 获取托管资源记录后使能设备，成功则标记设备为托管并记录
 *          已使能状态；驱动解绑时由 pcim_release() 自动撤销。
 *
 * @param[in] pdev 待使能的 PCI 设备
 *
 * @return 成功返回 0，资源记录分配失败返回 -ENOMEM
 */
int pcim_enable_device(struct pci_dev *pdev)
{
    struct pci_device_resource *dr;
    int                         rc;

    dr = get_pci_dr(pdev);

    if (unlikely(!dr)) {
        return -ENOMEM;
    }

    if (dr->enabled) {
        return 0;
    }

    rc = pci_enable_device(pdev);

    if (!rc) {
        pdev->is_managed = 1;
        dr->enabled      = 1;
    }

    return rc;
}

EXPORT_SYMBOL(pcim_enable_device);

/**
 * @brief 钉住托管设备，使其在驱动解绑时不被禁用
 *
 * @details 要求设备此前通过 pcim_enable_device() 使能；条件不满足
 *          时触发告警。
 *
 * @param[in,out] pdev 待钉住的 PCI 设备
 */
void pcim_pin_device(struct pci_dev *pdev)
{
    struct pci_device_resource *dr;

    dr = find_pci_dr(pdev);
    WARN_ON(!dr || !dr->enabled);

    if (dr) {
        dr->pinned = 1;
    }
}

EXPORT_SYMBOL(pcim_pin_device);

/**
 * @brief 添加设备时的体系结构钩子默认实现
 *
 * @details 平台可提供强符号实现以完成体系结构相关的初始化；
 *          默认实现不做任何处理。
 *
 * @param[in] dev 正在添加的 PCI 设备
 *
 * @return 始终返回 0
 */
int __weak pcibios_add_device(struct pci_dev *dev)
{
    return 0;
}

/**
 * @brief 释放设备时的体系结构钩子默认实现
 *
 * @details 平台可提供强符号实现以清理体系结构相关资源；
 *          默认实现不做任何处理。
 *
 * @param[in] dev 正在释放的 PCI 设备
 */
void __weak pcibios_release_device(struct pci_dev *dev) {}

/**
 * @brief 禁用设备时的体系结构钩子默认实现
 *
 * @details 平台可提供强符号实现以关闭体系结构相关的 PCI 资源；
 *          默认实现不做任何处理。
 *
 * @param[in] dev 正在禁用的 PCI 设备
 */
void __weak pcibios_disable_device(struct pci_dev *dev) {}

/**
 * @brief 惩罚 ISA 中断的体系结构钩子默认实现
 *
 * @details 平台可提供强符号实现以降低被 ISA 设备占用中断的优先级；
 *          默认实现不做任何处理。
 *
 * @param[in] irq 待惩罚的 ISA 中断号
 * @param[in] active 中断是否处于活动状态
 */
void __weak pcibios_penalize_isa_irq(int irq, int active) {}

/**
 * @brief 执行设备禁用的核心流程
 *
 * @details 若总线主控使能位仍置位则清除，随后调用平台钩子禁用
 *          体系结构相关的 PCI 资源。
 *
 * @param[in] dev 待禁用的 PCI 设备
 */

static void do_pci_disable_device(struct pci_dev *dev)
{
    uint16_t pci_command;

    pci_read_config_word(dev, PCI_COMMAND, &pci_command);

    if (pci_command & PCI_COMMAND_MASTER) {
        pci_command &= ~PCI_COMMAND_MASTER;
        pci_write_config_word(dev, PCI_COMMAND, pci_command);
    }

    pcibios_disable_device(dev);
}

/**
 * @brief 禁用设备但不修改使能计数
 *
 * @details 仅在设备当前处于使能状态时执行禁用流程；本函数是电源管理
 *          流程的后端，驱动不应直接调用。
 *
 * @param[in] dev 待禁用的 PCI 设备
 */
void pci_disable_enabled_device(struct pci_dev *dev)
{
    if (pci_is_enabled(dev)) {
        do_pci_disable_device(dev);
    }
}

/**
 * @brief 释放设备使用并使能计数递减
 *
 * @details 清除托管记录的使能标志，使能计数减至 0 时关闭总线主控并
 *          调用平台禁用钩子；计数非 0 时仅返回。
 *
 * @param[in,out] dev 待禁用的 PCI 设备
 */
void pci_disable_device(struct pci_dev *dev)
{
    struct pci_device_resource *dr;

    dr = find_pci_dr(dev);

    if (dr) {
        dr->enabled = 0;
    }

    dev_WARN_ONCE(&dev->dev, atomic_read(&dev->enable_cnt) <= 0, "disabling already-disabled device");

    if (atomic_dec_return(&dev->enable_cnt) != 0) {
        return;
    }

    do_pci_disable_device(dev);

    dev->is_busmaster = 0;
}

EXPORT_SYMBOL(pci_disable_device);

#ifdef CONFIG_PCIEASPM
/**
 * @brief 设置 PCIe 复位状态的体系结构钩子默认实现
 *
 * @details 平台可提供强符号实现以执行实际的复位控制；
 *          默认实现返回 -EINVAL。
 *
 * @param[in] dev 待复位的 PCIe 设备
 * @param[in] state 目标复位状态
 *
 * @return 默认返回 -EINVAL
 */
int __weak pcibios_set_pcie_reset_state(struct pci_dev *dev, enum pcie_reset_state state)
{
    return -EINVAL;
}

/**
 * @brief 设置 PCIe 设备的复位状态
 *
 * @details 直接转发到平台钩子 pcibios_set_pcie_reset_state()。
 *
 * @param[in] dev 待复位的 PCIe 设备
 * @param[in] state 目标复位状态
 *
 * @return 平台钩子的返回值
 */
int pci_set_pcie_reset_state(struct pci_dev *dev, enum pcie_reset_state state)
{
    return pcibios_set_pcie_reset_state(dev, state);
}

EXPORT_SYMBOL_GPL(pci_set_pcie_reset_state);
#endif /* CONFIG_PCIEASPM */

#ifdef CONFIG_PCI_PM
/**
 * @brief 检查并清除设备的 PME 状态
 *
 * @details 无 PM 能力或 PME 状态未置位时返回 false；否则清除 PME 状态，
 *          若 PME 使能位原来置位则同时关闭以避免中断风暴。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return PME 状态与使能位原本均已置位返回 true，否则返回 false
 */
bool pci_check_pme_status(struct pci_dev *dev)
{
    int      pmcsr_pos;
    uint16_t pmcsr;
    bool     ret = false;

    if (!dev->pm_cap) {
        return false;
    }

    pmcsr_pos = dev->pm_cap + PCI_PM_CTRL;
    pci_read_config_word(dev, pmcsr_pos, &pmcsr);

    if (!(pmcsr & PCI_PM_CTRL_PME_STATUS)) {
        return false;
    }

    /* Clear PME status. */
    pmcsr |= PCI_PM_CTRL_PME_STATUS;

    if (pmcsr & PCI_PM_CTRL_PME_ENABLE) {
        /* Disable PME to avoid interrupt flood. */
        pmcsr &= ~PCI_PM_CTRL_PME_ENABLE;
        ret = true;
    }

    pci_write_config_word(dev, pmcsr_pos, pmcsr);

    return ret;
}

/**
 * @brief 按 PME 状态唤醒单个设备
 *
 * @details 需要时先清除设备的 pme_poll 标志；若检测到 PME 则产生
 *          唤醒事件并请求运行时恢复。作为 pci_walk_bus() 的回调使用。
 *
 * @param[in] dev 待处理的 PCI 设备
 * @param[in] pme_poll_reset 非 NULL 表示需要清除 pme_poll 标志
 *
 * @return 始终返回 0
 */
static int pci_pme_wakeup(struct pci_dev *dev, void *pme_poll_reset)
{
    if (pme_poll_reset && dev->pme_poll) {
        dev->pme_poll = false;
    }

    if (pci_check_pme_status(dev)) {
        pci_wakeup_event(dev);
        pm_request_resume(&dev->dev);
    }

    return 0;
}

/**
 * @brief 遍历总线并按 PME 状态唤醒设备
 *
 * @details 以 pci_pme_wakeup() 为回调遍历总线子树，同时清除各设备
 *          的 pme_poll 标志。
 *
 * @param[in] bus 待遍历的总线，可为 NULL
 */
void pci_pme_wakeup_bus(struct pci_bus *bus)
{
    if (bus) {
        pci_walk_bus(bus, pci_pme_wakeup, (void *)true);
    }
}

/**
 * @brief 判断设备能否从指定状态产生 PME
 *
 * @details 无 PM 能力时返回 false，否则检查 pme_support 中对应状态位。
 *
 * @param[in] dev 待检查的 PCI 设备
 * @param[in] state 设备将要进入的电源状态
 *
 * @return 支持从该状态产生 PME 返回 true，否则返回 false
 */
bool pci_pme_capable(struct pci_dev *dev, pci_power_t state)
{
    if (!dev->pm_cap) {
        return false;
    }

    return !!(dev->pme_support & (1 << state));
}

EXPORT_SYMBOL(pci_pme_capable);

/**
 * @brief 周期性扫描挂起设备的 PME 状态
 *
 * @details 遍历 PME 轮询链表：对仍在轮询且上游桥处于 D0 的设备检查
 *          PME；已停止轮询的节点从链表移除并释放。链表非空时重新
 *          调度延时工作，避免依赖可能丢失的 PME 中断。
 *
 * @param[in] work 触发本次扫描的工作项
 */

static void pci_pme_list_scan(struct work_struct *work)
{
    struct pci_pme_device *pme_dev, *n;

    mutex_lock(&pci_pme_list_mutex);
    list_for_each_entry_safe(pme_dev, n, &pci_pme_list, list)
    {
        if (pme_dev->dev->pme_poll) {
            struct pci_dev *bridge;

            bridge = pme_dev->dev->bus->self;

            /*
             * If bridge is in low power state, the
             * configuration space of subordinate devices
             * may be not accessible
             */
            if (bridge && bridge->current_state != PCI_D0) {
                continue;
            }

            pci_pme_wakeup(pme_dev->dev, NULL);
        } else {
            list_del(&pme_dev->list);
            kfree(pme_dev);
        }
    }

    if (!list_empty(&pci_pme_list)) {
        schedule_delayed_work(&pci_pme_work, msecs_to_jiffies(PME_TIMEOUT));
    }

    mutex_unlock(&pci_pme_list_mutex);
}

/**
 * @brief 使能或禁止设备的 PME 功能
 *
 * @details 更新 PMCSR 的 PME_Status/PME_Enable 位；对需要轮询的设备，
 *          在使能时加入 PME 轮询链表并启动延时扫描，禁止时从链表移除。
 *
 * @param[in,out] dev 待处理的 PCI 设备
 * @param[in] enable 非零表示使能 PME
 */
void pci_pme_active(struct pci_dev *dev, bool enable)
{
    uint16_t pmcsr;

    if (!dev->pme_support) {
        return;
    }

    pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &pmcsr);
    /* Clear PME_Status by writing 1 to it and enable PME# */
    pmcsr |= PCI_PM_CTRL_PME_STATUS | PCI_PM_CTRL_PME_ENABLE;

    if (!enable) {
        pmcsr &= ~PCI_PM_CTRL_PME_ENABLE;
    }

    pci_write_config_word(dev, dev->pm_cap + PCI_PM_CTRL, pmcsr);

    /*
     * PCI (as opposed to PCIe) PME requires that the device have
     * its PME# line hooked up correctly. Not all hardware vendors
     * do this, so the PME never gets delivered and the device
     * remains asleep. The easiest way around this is to
     * periodically walk the list of suspended devices and check
     * whether any have their PME flag set. The assumption is that
     * we'll wake up often enough anyway that this won't be a huge
     * hit, and the power savings from the devices will still be a
     * win.
     *
     * Although PCIe uses in-band PME message instead of PME# line
     * to report PME, PME does not work for some PCIe devices in
     * reality.  For example, there are devices that set their PME
     * status bits, but don't really bother to send a PME message;
     * there are PCI Express Root Ports that don't bother to
     * trigger interrupts when they receive PME messages from the
     * devices below.  So PME poll is used for PCIe devices too.
     */

    if (dev->pme_poll) {
        struct pci_pme_device *pme_dev;

        if (enable) {
            pme_dev = kmalloc(sizeof(struct pci_pme_device), GFP_KERNEL);

            if (!pme_dev) {
                dev_warn(&dev->dev, "can't enable PME#\n");
                return;
            }

            pme_dev->dev = dev;
            mutex_lock(&pci_pme_list_mutex);
            list_add(&pme_dev->list, &pci_pme_list);

            if (list_is_singular(&pci_pme_list)) {
                schedule_delayed_work(&pci_pme_work, msecs_to_jiffies(PME_TIMEOUT));
            }

            mutex_unlock(&pci_pme_list_mutex);
        } else {
            mutex_lock(&pci_pme_list_mutex);
            list_for_each_entry(pme_dev, &pci_pme_list, list)
            {
                if (pme_dev->dev == dev) {
                    list_del(&pme_dev->list);
                    kfree(pme_dev);
                    break;
                }
            }
            mutex_unlock(&pci_pme_list_mutex);
        }
    }

    dev_dbg(&dev->dev, "PME# %s\n", enable ? "enabled" : "disabled");
}

EXPORT_SYMBOL(pci_pme_active);

/**
 * @brief 使能或禁止设备作为唤醒事件源
 *
 * @details 使能时先按设备是否支持 PME 配置 PME#，再调用平台运行时或
 *          睡眠唤醒钩子；禁止时按相反顺序撤销。重复请求同一状态时
 *          直接返回。
 *
 * @param[in,out] dev 待处理的 PCI 设备
 * @param[in] state 设备产生唤醒事件时所处的电源状态
 * @param[in] runtime 非零表示运行时唤醒，零表示系统睡眠唤醒
 * @param[in] enable 非零表示使能唤醒
 *
 * @return 成功返回 0，设备不允许唤醒返回 -EINVAL，平台失败返回其错误码
 */
int __pci_enable_wake(struct pci_dev *dev, pci_power_t state, bool runtime, bool enable)
{
    int ret = 0;

    if (enable && !runtime && !device_may_wakeup(&dev->dev)) {
        return -EINVAL;
    }

    /* Don't do the same thing twice in a row for one device. */
    if (!!enable == !!dev->wakeup_prepared) {
        return 0;
    }

    /*
     * According to "PCI System Architecture" 4th ed. by Tom Shanley & Don
     * Anderson we should be doing PME# wake enable followed by ACPI wake
     * enable.  To disable wake-up we call the platform first, for symmetry.
     */

    if (enable) {
        int error;

        if (pci_pme_capable(dev, state)) {
            pci_pme_active(dev, true);
        } else {
            ret = 1;
        }

        error = runtime ? platform_pci_run_wake(dev, true) : platform_pci_sleep_wake(dev, true);

        if (ret) {
            ret = error;
        }

        if (!ret) {
            dev->wakeup_prepared = true;
        }
    } else {
        if (runtime) {
            platform_pci_run_wake(dev, false);
        } else {
            platform_pci_sleep_wake(dev, false);
        }

        pci_pme_active(dev, false);
        dev->wakeup_prepared = false;
    }

    return ret;
}

EXPORT_SYMBOL(__pci_enable_wake);

/**
 * @brief 配置设备从 D3 状态唤醒系统
 *
 * @details 优先按 D3cold 配置唤醒，设备不支持时退化为 D3hot。
 *
 * @param[in,out] dev 待配置的 PCI 设备
 * @param[in] enable 非零表示使能唤醒
 *
 * @return pci_enable_wake() 的返回值
 */
int pci_wake_from_d3(struct pci_dev *dev, bool enable)
{
    return pci_pme_capable(dev, PCI_D3cold) ? pci_enable_wake(dev, PCI_D3cold, enable) : pci_enable_wake(dev, PCI_D3hot, enable);
}

EXPORT_SYMBOL(pci_wake_from_d3);

/**
 * @brief 为设备选择合适的目标低功耗状态
 *
 * @details 平台可管理时采用平台选择结果并过滤不支持的 D1/D2；
 *          无 PM 能力时保持 D0；否则在允许唤醒时选取能产生 PME 的
 *          最深状态。
 *
 * @param[in] dev 待处理的 PCI 设备
 *
 * @return 选择的目标电源状态
 */
static pci_power_t pci_target_state(struct pci_dev *dev)
{
    pci_power_t target_state = PCI_D3hot;

    if (platform_pci_power_manageable(dev)) {
        /*
         * Call the platform to choose the target state of the device
         * and enable wake-up from this state if supported.
         */
        pci_power_t state = platform_pci_choose_state(dev);

        switch (state) {
            case PCI_POWER_ERROR:
            case PCI_UNKNOWN:
                break;

            case PCI_D1:
            case PCI_D2:
                if (pci_no_d1d2(dev)) {
                    break;
                }

            default:
                target_state = state;
        }
    } else if (!dev->pm_cap) {
        target_state = PCI_D0;
    } else if (device_may_wakeup(&dev->dev)) {
        /*
         * Find the deepest state from which the device can generate
         * wake-up events, make it the target state and enable device
         * to generate PME#.
         */
        if (dev->pme_support) {
            while (target_state && !(dev->pme_support & (1 << target_state))) {
                target_state--;
            }
        }
    }

    return target_state;
}

/**
 * @brief 为系统睡眠准备 PCI 设备
 *
 * @details 计算目标状态并按需使能唤醒，然后切换电源状态；
 *          切换失败时撤销唤醒配置。
 *
 * @param[in,out] dev 待处理的 PCI 设备
 *
 * @return 成功返回 0，无法确定目标状态返回 -EIO
 */
int pci_prepare_to_sleep(struct pci_dev *dev)
{
    pci_power_t target_state = pci_target_state(dev);
    int         error;

    if (target_state == PCI_POWER_ERROR) {
        return -EIO;
    }

    pci_enable_wake(dev, target_state, device_may_wakeup(&dev->dev));

    error = pci_set_power_state(dev, target_state);

    if (error) {
        pci_enable_wake(dev, target_state, false);
    }

    return error;
}

EXPORT_SYMBOL(pci_prepare_to_sleep);

/**
 * @brief 系统唤醒后恢复 PCI 设备
 *
 * @details 关闭设备的系统唤醒能力并将其置于 D0。
 *
 * @param[in,out] dev 待恢复的 PCI 设备
 *
 * @return pci_set_power_state() 的返回值
 */
int pci_back_from_sleep(struct pci_dev *dev)
{
    pci_enable_wake(dev, PCI_D0, false);
    return pci_set_power_state(dev, PCI_D0);
}

EXPORT_SYMBOL(pci_back_from_sleep);

/**
 * @brief 完成设备运行时挂起
 *
 * @details 选择目标状态并按需使能运行时唤醒，记录是否进入 D3cold，
 *          随后切换电源状态；失败时撤销唤醒配置并清除 D3cold 标记。
 *
 * @param[in,out] dev 待挂起的 PCI 设备
 *
 * @return 成功返回 0，无法确定目标状态返回 -EIO
 */
int pci_finish_runtime_suspend(struct pci_dev *dev)
{
    pci_power_t target_state = pci_target_state(dev);
    int         error;

    if (target_state == PCI_POWER_ERROR) {
        return -EIO;
    }

    dev->runtime_d3cold = target_state == PCI_D3cold;

    __pci_enable_wake(dev, target_state, true, pci_dev_run_wake(dev));

    error = pci_set_power_state(dev, target_state);

    if (error) {
        __pci_enable_wake(dev, target_state, true, false);
        dev->runtime_d3cold = false;
    }

    return error;
}

/**
 * @brief 判断设备能否产生运行时唤醒事件
 *
 * @details 设备自身支持运行时唤醒时返回 true；否则若设备支持 PME，
 *          沿总线向上检查各级桥（直至根桥）是否具备运行时唤醒能力。
 *
 * @param[in] dev 待检查的 PCI 设备
 *
 * @return 可产生运行时唤醒事件返回 true，否则返回 false
 */
bool pci_dev_run_wake(struct pci_dev *dev)
{
    struct pci_bus *bus = dev->bus;

    if (device_run_wake(&dev->dev)) {
        return true;
    }

    if (!dev->pme_support) {
        return false;
    }

    while (bus->parent) {
        struct pci_dev *bridge = bus->self;

        if (device_run_wake(&bridge->dev)) {
            return true;
        }

        bus = bus->parent;
    }

    /* We have reached the root bus. */
    if (bus->bridge) {
        return device_run_wake(bus->bridge);
    }

    return false;
}

EXPORT_SYMBOL_GPL(pci_dev_run_wake);

/**
 * @brief 访问配置空间前获取运行时电源管理引用
 *
 * @details 先同步恢复父设备并增加自身运行时引用，等待挂起流程结束；
 *          若设备处于 D3cold 则主动恢复，保证配置寄存器可访问。
 *
 * @param[in] pdev 待访问配置空间的 PCI 设备
 */

void pci_config_pm_runtime_get(struct pci_dev *pdev)
{
    struct device *dev    = &pdev->dev;
    struct device *parent = dev->parent;

    if (parent) {
        pm_runtime_get_sync(parent);
    }

    pm_runtime_get_noresume(dev);
    /*
     * pdev->current_state is set to PCI_D3cold during suspending,
     * so wait until suspending completes
     */
    pm_runtime_barrier(dev);

    /*
     * Only need to resume devices in D3cold, because config
     * registers are still accessible for devices suspended but
     * not in D3cold.
     */
    if (pdev->current_state == PCI_D3cold) {
        pm_runtime_resume(dev);
    }
}

/**
 * @brief 访问配置空间后释放运行时电源管理引用
 *
 * @details 释放设备自身引用，并同步释放父设备的引用。
 *
 * @param[in] pdev 已访问配置空间的 PCI 设备
 */

void pci_config_pm_runtime_put(struct pci_dev *pdev)
{
    struct device *dev    = &pdev->dev;
    struct device *parent = dev->parent;

    pm_runtime_put(dev);

    if (parent) {
        pm_runtime_put_sync(parent);
    }
}

/**
 * @brief 初始化设备的电源管理能力
 *
 * @details 启用运行时 PM 与异步挂起；查找 PM 能力并校验版本，记录
 *          D3 延时、D3cold 支持以及 D1/D2 能力，供后续状态转换使用。
 *
 * @param[in,out] dev 待初始化的 PCI 设备
 */
void pci_pm_init(struct pci_dev *dev)
{
    int      pm;
    uint16_t pmc;

    pm_runtime_forbid(&dev->dev);
    pm_runtime_set_active(&dev->dev);
    pm_runtime_enable(&dev->dev);
    device_enable_async_suspend(&dev->dev);
    dev->wakeup_prepared = false;

    dev->pm_cap          = 0;
    dev->pme_support     = 0;

    /* find PCI PM capability in list */
    pm                   = pci_find_capability(dev, PCI_CAP_ID_PM);

    if (!pm) {
        return;
    }

    /* Check device's ability to generate PME# */
    pci_read_config_word(dev, pm + PCI_PM_PMC, &pmc);

    if ((pmc & PCI_PM_CAP_VER_MASK) > 3) {
        dev_err(&dev->dev, "unsupported PM cap regs version (%u)\n", pmc & PCI_PM_CAP_VER_MASK);
        return;
    }

    dev->pm_cap         = pm;
    dev->d3_delay       = PCI_PM_D3_WAIT;
    dev->d3cold_delay   = PCI_PM_D3COLD_WAIT;
    dev->d3cold_allowed = true;

    dev->d1_support     = false;
    dev->d2_support     = false;

    if (!pci_no_d1d2(dev)) {
        if (pmc & PCI_PM_CAP_D1) {
            dev->d1_support = true;
        }

        if (pmc & PCI_PM_CAP_D2) {
            dev->d2_support = true;
        }

        if (dev->d1_support || dev->d2_support) {
            dev_printk(KERN_DEBUG, &dev->dev, "supports%s%s\n", dev->d1_support ? " D1" : "", dev->d2_support ? " D2" : "");
        }
    }

    pmc &= PCI_PM_CAP_PME_MASK;

    if (pmc) {
        dev_printk(
            KERN_DEBUG, &dev->dev, "PME# supported from%s%s%s%s%s\n", (pmc & PCI_PM_CAP_PME_D0) ? " D0" : "", (pmc & PCI_PM_CAP_PME_D1) ? " D1" : "",
            (pmc & PCI_PM_CAP_PME_D2) ? " D2" : "", (pmc & PCI_PM_CAP_PME_D3) ? " D3hot" : "", (pmc & PCI_PM_CAP_PME_D3cold) ? " D3cold" : "");
        dev->pme_support = pmc >> PCI_PM_CAP_PME_SHIFT;
        dev->pme_poll    = true;
        /*
         * Make device's PM flags reflect the wake-up capability, but
         * let the user space enable it to wake up the system as needed.
         */
        device_set_wakeup_capable(&dev->dev, true);
        /* Disable the PME# generation functionality */
        pci_pme_active(dev, false);
    }
}

/**
 * @brief 把能力保存状态挂入设备的保存链表
 *
 * @details 采用头插法加入 @c saved_cap_space 哈希链表，链表元素在
 *          pci_free_cap_save_buffers() 中统一释放。
 *
 * @param[in] pci_dev 目标 PCI 设备
 * @param[in] new_cap 待挂入的保存状态
 */

static void pci_add_saved_cap(struct pci_dev *pci_dev, struct pci_cap_saved_state *new_cap)
{
    hlist_add_head(&new_cap->next, &pci_dev->saved_cap_space);
}

/**
 * @brief 为指定能力的寄存器保存区分配缓冲区
 *
 * @details 先按标准能力或扩展能力定位能力位置；设备不支持该能力时
 *          直接返回成功（无需保存），否则分配“状态头 + 数据区”并挂入
 *          设备的保存链表。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] cap 能力 ID（标准能力或扩展能力）
 * @param[in] extended 为真时按扩展能力查找
 * @param[in] size 需要保存的寄存器数据区大小（字节）
 *
 * @return 成功返回 0，设备不支持该能力也返回 0，内存不足返回 -ENOMEM
 */
static int _pci_add_cap_save_buffer(struct pci_dev *dev, uint16_t cap, bool extended, uint32_t size)
{
    int                         pos;
    struct pci_cap_saved_state *save_state;

    if (extended) {
        pos = pci_find_ext_capability(dev, cap);
    } else {
        pos = pci_find_capability(dev, cap);
    }

    if (pos <= 0) {
        return 0;
    }

    save_state = kzalloc(sizeof(*save_state) + size, GFP_KERNEL);

    if (!save_state) {
        return -ENOMEM;
    }

    save_state->cap.cap_nr       = cap;
    save_state->cap.cap_extended = extended;
    save_state->cap.size         = size;
    pci_add_saved_cap(dev, save_state);

    return 0;
}

/**
 * @brief 为标准能力分配寄存器保存缓冲区
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] cap 标准能力 ID
 * @param[in] size 数据区大小（字节）
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */

int pci_add_cap_save_buffer(struct pci_dev *dev, char cap, uint32_t size)
{
    return _pci_add_cap_save_buffer(dev, cap, false, size);
}

/**
 * @brief 为扩展能力分配寄存器保存缓冲区
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] cap 扩展能力 ID
 * @param[in] size 数据区大小（字节）
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */

int pci_add_ext_cap_save_buffer(struct pci_dev *dev, uint16_t cap, uint32_t size)
{
    return _pci_add_cap_save_buffer(dev, cap, true, size);
}

/**
 * @brief 预分配设备状态保存所需的各类缓冲区
 *
 * @details 依次为 PCI Express 能力和 PCI-X 能力分配保存缓冲区，任一
 *          失败仅打印错误而不中断流程，最后分配虚拟通道（VC）的保存
 *          缓冲区。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_allocate_cap_save_buffers(struct pci_dev *dev)
{
    int error;

    error = pci_add_cap_save_buffer(dev, PCI_CAP_ID_EXP, PCI_EXP_SAVE_REGS * sizeof(uint16_t));

    if (error) {
        dev_err(&dev->dev, "unable to preallocate PCI Express save buffer\n");
    }

    error = pci_add_cap_save_buffer(dev, PCI_CAP_ID_PCIX, sizeof(uint16_t));

    if (error) {
        dev_err(&dev->dev, "unable to preallocate PCI-X save buffer\n");
    }

    pci_allocate_vc_save_buffers(dev);
}

/**
 * @brief 释放设备已分配的能力保存缓冲区
 *
 * @details 遍历 @c saved_cap_space 链表逐个释放状态节点。
 *
 * @param[in] dev 目标 PCI 设备
 */

void pci_free_cap_save_buffers(struct pci_dev *dev)
{
    struct pci_cap_saved_state *tmp;
    struct hlist_node          *n;

    hlist_for_each_entry_safe(tmp, n, &dev->saved_cap_space, next) kfree(tmp);
}

/**
 * @brief 根据上下游能力配置桥的 ARI 转发
 *
 * @details 仅对位于总线 0 功能 0 的 PCIe 设备生效。若上游桥支持 ARI
 *          且设备自身实现 ARI 扩展能力，则置位桥的 ARI 转发使能；否则
 *          清除该使能位，并同步桥的 @c ari_enabled 标志。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @note 全局开关 @c pcie_ari_disabled 为真时不做任何处理。
 */
void pci_configure_ari(struct pci_dev *dev)
{
    uint32_t        cap;
    struct pci_dev *bridge;

    if (pcie_ari_disabled || !pci_is_pcie(dev) || dev->devfn) {
        return;
    }

    bridge = dev->bus->self;

    if (!bridge) {
        return;
    }

    pcie_capability_read_dword(bridge, PCI_EXP_DEVCAP2, &cap);

    if (!(cap & PCI_EXP_DEVCAP2_ARI)) {
        return;
    }

    if (pci_find_ext_capability(dev, PCI_EXT_CAP_ID_ARI)) {
        pcie_capability_set_word(bridge, PCI_EXP_DEVCTL2, PCI_EXP_DEVCTL2_ARI);
        bridge->ari_enabled = 1;
    } else {
        pcie_capability_clear_word(bridge, PCI_EXP_DEVCTL2, PCI_EXP_DEVCTL2_ARI);
        bridge->ari_enabled = 0;
    }
}

static int pci_acs_enable;

/**
 * @brief 请求在支持时启用 ACS
 *
 * @details 置位全局使能标志，使后续 pci_enable_acs() 真正执行配置。
 */
void pci_request_acs(void)
{
    pci_acs_enable = 1;
}

/**
 * @brief 使用标准 ACS 扩展能力使能访问控制
 *
 * @details 读取 ACS 能力寄存器与当前控制寄存器，把硬件支持且与
 *          P2P 隔离相关的源校验、请求重定向、完成重定向和上游转发
 *          四类控制位置位后写回。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 成功返回 0，设备无 ACS 扩展能力返回 -ENODEV
 */
static int pci_std_enable_acs(struct pci_dev *dev)
{
    int      pos;
    uint16_t cap;
    uint16_t ctrl;

    pos = pci_find_ext_capability(dev, PCI_EXT_CAP_ID_ACS);

    if (!pos) {
        return -ENODEV;
    }

    pci_read_config_word(dev, pos + PCI_ACS_CAP, &cap);
    pci_read_config_word(dev, pos + PCI_ACS_CTRL, &ctrl);

    /* Source Validation */
    ctrl |= (cap & PCI_ACS_SV);

    /* P2P Request Redirect */
    ctrl |= (cap & PCI_ACS_RR);

    /* P2P Completion Redirect */
    ctrl |= (cap & PCI_ACS_CR);

    /* Upstream Forwarding */
    ctrl |= (cap & PCI_ACS_UF);

    pci_write_config_word(dev, pos + PCI_ACS_CTRL, ctrl);

    return 0;
}

/**
 * @brief 在硬件支持时为设备启用 ACS
 *
 * @details 全局请求标志未置位时直接返回；否则先尝试标准 ACS 配置，
 *          标准能力路径不适用时再交给设备专用的 ACS 修正逻辑。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_enable_acs(struct pci_dev *dev)
{
    if (!pci_acs_enable) {
        return;
    }

    if (!pci_std_enable_acs(dev)) {
        return;
    }

    pci_dev_specific_enable_acs(dev);
}

/**
 * @brief 检查 ACS 控制寄存器是否已置位指定标志
 *
 * @details 能力字段中缺失的特性可视为硬连线上使能，因此先按能力位
 *          过滤请求标志（并保留出向控制位），再要求控制寄存器包含
 *          全部待检查位。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] acs_flags 待检查的 ACS 标志集合
 *
 * @return 全部标志已使能返回 true，否则返回 false
 */

static bool pci_acs_flags_enabled(struct pci_dev *pdev, uint16_t acs_flags)
{
    int      pos;
    uint16_t cap, ctrl;

    pos = pci_find_ext_capability(pdev, PCI_EXT_CAP_ID_ACS);

    if (!pos) {
        return false;
    }

    /*
     * Except for egress control, capabilities are either required
     * or only required if controllable.  Features missing from the
     * capability field can therefore be assumed as hard-wired enabled.
     */
    pci_read_config_word(pdev, pos + PCI_ACS_CAP, &cap);
    acs_flags &= (cap | PCI_ACS_EC);

    pci_read_config_word(pdev, pos + PCI_ACS_CTRL, &ctrl);
    return (ctrl & acs_flags) == acs_flags;
}

/**
 * @brief 判断设备是否满足指定的 ACS 隔离要求
 *
 * @details 先查询设备专用 ACS 规则；无专用结论时按 PCIe 类型分类：
 *          非 PCIe 设备以及 PCIe 到 PCI/PCI-X 桥、RC 事件收集器一律
 *          不支持；下行端口与根端口直接检查 ACS 寄存器；端点、上行
 *          端口等仅在多功能设备上检查；其余单功能设备视为无需 ACS
 *          而返回 true。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] acs_flags 要求具备的 ACS 标志
 *
 * @return 满足要求返回 true，否则返回 false
 */
bool pci_acs_enabled(struct pci_dev *pdev, uint16_t acs_flags)
{
    int ret;

    ret = pci_dev_specific_acs_enabled(pdev, acs_flags);

    if (ret >= 0) {
        return ret > 0;
    }

    /*
     * Conventional PCI and PCI-X devices never support ACS, either
     * effectively or actually.  The shared bus topology implies that
     * any device on the bus can receive or snoop DMA.
     */
    if (!pci_is_pcie(pdev)) {
        return false;
    }

    switch (pci_pcie_type(pdev)) {
        /*
         * PCI/X-to-PCIe bridges are not specifically mentioned by the spec,
         * but since their primary interface is PCI/X, we conservatively
         * handle them as we would a non-PCIe device.
         */
        case PCI_EXP_TYPE_PCIE_BRIDGE:

        /*
         * PCIe 3.0, 6.12.1 excludes ACS on these devices.  "ACS is never
         * applicable... must never implement an ACS Extended Capability...".
         * This seems arbitrary, but we take a conservative interpretation
         * of this statement.
         */
        case PCI_EXP_TYPE_PCI_BRIDGE:
        case PCI_EXP_TYPE_RC_EC:
            return false;

        /*
         * PCIe 3.0, 6.12.1.1 specifies that downstream and root ports should
         * implement ACS in order to indicate their peer-to-peer capabilities,
         * regardless of whether they are single- or multi-function devices.
         */
        case PCI_EXP_TYPE_DOWNSTREAM:
        case PCI_EXP_TYPE_ROOT_PORT:
            return pci_acs_flags_enabled(pdev, acs_flags);

        /*
         * PCIe 3.0, 6.12.1.2 specifies ACS capabilities that should be
         * implemented by the remaining PCIe types to indicate peer-to-peer
         * capabilities, but only when they are part of a multifunction
         * device.  The footnote for section 6.12 indicates the specific
         * PCIe types included here.
         */
        case PCI_EXP_TYPE_ENDPOINT:
        case PCI_EXP_TYPE_UPSTREAM:
        case PCI_EXP_TYPE_LEG_END:
        case PCI_EXP_TYPE_RC_END:
            if (!pdev->multifunction) {
                break;
            }

            return pci_acs_flags_enabled(pdev, acs_flags);
        default:
            break;
    }

    /*
     * PCIe 3.0, 6.12.1.3 specifies no ACS capabilities are applicable
     * to single function devices with the exception of downstream ports.
     */
    return true;
}

/**
 * @brief 检查从起始设备到指定上游设备的整条路径的 ACS
 *
 * @details 自起始设备沿总线逐级向上检查 ACS 能力；到达根总线时仅当
 *          未指定终止设备才算满足，途中任一设备不满足即返回 false。
 *
 * @param[in] start 起始（下游）设备
 * @param[in] end 终止（上游）设备，为 NULL 表示一直检查到根总线
 * @param[in] acs_flags 要求具备的 ACS 标志
 *
 * @return 整条路径满足要求返回 true，否则返回 false
 */
bool pci_acs_path_enabled(struct pci_dev *start, struct pci_dev *end, uint16_t acs_flags)
{
    struct pci_dev *pdev, *parent = start;

    do {
        pdev = parent;

        if (!pci_acs_enabled(pdev, acs_flags)) {
            return false;
        }

        if (pci_is_root_bus(pdev->bus)) {
            return (end == NULL);
        }

        parent = pdev->bus->self;
    } while (pdev != end);

    return true;
}
#else

/**
 * @brief 未启用 PCI 电源管理时的初始化空实现
 *
 * @param[in] dev PCI 设备，未使用
 */
void pci_pm_init(struct pci_dev *dev) {}

/**
 * @brief 未启用 PCI 电源管理时释放能力状态缓存的空实现
 *
 * @param[in] dev PCI 设备，未使用
 */
void pci_free_cap_save_buffers(struct pci_dev *dev) {}

/**
 * @brief 未启用 PCI 电源管理时分配能力状态缓存的空实现
 *
 * @param[in] dev PCI 设备，未使用
 */
void pci_allocate_cap_save_buffers(struct pci_dev *dev) {}

/**
 * @brief 未启用 PCI 电源管理时配置 ARI 的空实现
 *
 * @param[in] dev PCI 设备，未使用
 */
void pci_configure_ari(struct pci_dev *dev) {}

/**
 * @brief 未启用 PCI 电源管理时启用 ACS 的空实现
 *
 * @param[in] dev PCI 设备，未使用
 */
void pci_enable_acs(struct pci_dev *dev) {}

#endif /* CONFIG_PCI_PM */

/**
 * @brief 对桥后设备的 INTx 引脚执行一级交换
 *
 * @details 按设备所在槽位号对中断引脚做模 4 轮转，符合 PCI 到 PCI
 *          桥规范对插卡桥后设备的要求；ARI 使能时槽位号固定按 0 处理。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] pin 当前中断引脚（1 至 4 分别对应 INTA 至 INTD）
 *
 * @return 交换后的中断引脚编号
 */
uint8_t pci_swizzle_interrupt_pin(const struct pci_dev *dev, uint8_t pin)
{
    int slot;

    if (pci_ari_enabled(dev->bus)) {
        slot = 0;
    } else {
        slot = PCI_SLOT(dev->devfn);
    }

    return (((pin - 1) + slot) % 4) + 1;
}

/**
 * @brief 求设备中断引脚一路交换到根总线后的结果
 *
 * @details 逐级经过上游桥执行引脚交换，直到设备所挂总线为根总线，
 *          同时通过 @p bridge 返回根总线对应的设备。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[out] bridge 返回根总线设备
 *
 * @return 交换后的中断引脚编号，设备未配置引脚时返回 -1
 */

int pci_get_interrupt_pin(struct pci_dev *dev, struct pci_dev **bridge)
{
    uint8_t pin;

    pin = dev->pin;

    if (!pin) {
        return -1;
    }

    while (!pci_is_root_bus(dev->bus)) {
        pin = pci_swizzle_interrupt_pin(dev, pin);
        dev = dev->bus->self;
    }

    *bridge = dev;
    return pin;
}

/**
 * @brief 把 INTx 引脚一路交换到根桥
 *
 * @details 沿上游桥逐级执行引脚交换，并通过 @p pinp 就地更新引脚值。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in,out] pinp 指向中断引脚值的指针，返回时更新为根总线侧引脚
 *
 * @return 根总线上的设备槽位号
 */
uint8_t pci_common_swizzle(struct pci_dev *dev, uint8_t *pinp)
{
    uint8_t pin = *pinp;

    while (!pci_is_root_bus(dev->bus)) {
        pin = pci_swizzle_interrupt_pin(dev, pin);
        dev = dev->bus->self;
    }

    *pinp = pin;
    return PCI_SLOT(dev->devfn);
}

/**
 * @brief 释放单个 BAR 占用的 I/O 或内存区域
 *
 * @details 长度为 0 的 BAR 直接忽略；按资源标志分别调用 I/O 或内存
 *          区域释放接口，并在设备的托管记录中清除该 BAR 的占用位。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bar BAR 序号
 */
void pci_release_region(struct pci_dev *pdev, int bar)
{
    struct pci_device_resource *dr;

    if (pci_resource_len(pdev, bar) == 0) {
        return;
    }

    if (pci_resource_flags(pdev, bar) & IORESOURCE_IO) {
        release_region(pci_resource_start(pdev, bar), pci_resource_len(pdev, bar));
    } else if (pci_resource_flags(pdev, bar) & IORESOURCE_MEM) {
        release_mem_region(pci_resource_start(pdev, bar), pci_resource_len(pdev, bar));
    }

    dr = find_pci_dr(pdev);

    if (dr) {
        dr->region_mask &= ~(1 << bar);
    }
}

EXPORT_SYMBOL(pci_release_region);

/**
 * @brief 申请单个 BAR 对应的 I/O 或内存区域
 *
 * @details 长度为 0 的 BAR 视为成功；否则按资源标志申请 I/O 或内存
 *          区域，成功后若存在托管记录则置位该 BAR 的占用位。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bar BAR 序号
 * @param[in] res_name 资源所有者名称
 * @param[in] exclusive 为真时按独占方式申请内存区域
 *
 * @return 成功返回 0，区域已被占用返回 -EBUSY
 */
static int __pci_request_region(struct pci_dev *pdev, int bar, const char *res_name, int exclusive)
{
    struct pci_device_resource *dr;

    if (pci_resource_len(pdev, bar) == 0) {
        return 0;
    }

    if (pci_resource_flags(pdev, bar) & IORESOURCE_IO) {
        if (!request_region(pci_resource_start(pdev, bar), pci_resource_len(pdev, bar), res_name)) {
            goto err_out;
        }
    } else if (pci_resource_flags(pdev, bar) & IORESOURCE_MEM) {
        if (!__request_mem_region(pci_resource_start(pdev, bar), pci_resource_len(pdev, bar), res_name, exclusive)) {
            goto err_out;
        }
    }

    dr = find_pci_dr(pdev);

    if (dr) {
        dr->region_mask |= 1 << bar;
    }

    return 0;

err_out:
    dev_warn(&pdev->dev, "BAR %d: can't reserve %pR\n", bar, &pdev->resource[bar]);
    return -EBUSY;
}

/**
 * @brief 以共享方式申请单个 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bar BAR 序号
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，区域已被占用返回 -EBUSY
 */
int pci_request_region(struct pci_dev *pdev, int bar, const char *res_name)
{
    return __pci_request_region(pdev, bar, res_name, 0);
}

EXPORT_SYMBOL(pci_request_region);

/**
 * @brief 以独占方式申请单个 BAR 区域
 *
 * @details 与 pci_request_region() 的区别在于内存区域标记为独占，
 *          用户空间不得再通过 /dev/mem 或 sysfs 映射。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bar BAR 序号
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，区域已被占用返回 -EBUSY
 */
int pci_request_region_exclusive(struct pci_dev *pdev, int bar, const char *res_name)
{
    return __pci_request_region(pdev, bar, res_name, IORESOURCE_EXCLUSIVE);
}

EXPORT_SYMBOL(pci_request_region_exclusive);

/**
 * @brief 释放掩码指定的若干 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bars BAR 位掩码，置位表示需要释放
 */
void pci_release_selected_regions(struct pci_dev *pdev, int bars)
{
    int i;

    for (i = 0; i < 6; i++) {
        if (bars & (1 << i)) {
            pci_release_region(pdev, i);
        }
    }
}

EXPORT_SYMBOL(pci_release_selected_regions);

/**
 * @brief 按掩码申请若干 BAR 区域
 *
 * @details 逐个申请掩码置位的 BAR；任一失败时回滚此前已成功申请的
 *          BAR 区域后返回错误。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bars BAR 位掩码
 * @param[in] res_name 资源所有者名称
 * @param[in] excl 为真时按独占方式申请内存区域
 *
 * @return 成功返回 0，任一区域申请失败返回 -EBUSY
 */

static int __pci_request_selected_regions(struct pci_dev *pdev, int bars, const char *res_name, int excl)
{
    int i;

    for (i = 0; i < 6; i++) {
        if (bars & (1 << i)) {
            if (__pci_request_region(pdev, i, res_name, excl)) {
                goto err_out;
            }
        }
    }

    return 0;

err_out:

    while (--i >= 0) {
        if (bars & (1 << i)) {
            pci_release_region(pdev, i);
        }
    }

    return -EBUSY;
}

/**
 * @brief 以共享方式申请掩码指定的 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bars BAR 位掩码
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，任一区域申请失败返回 -EBUSY
 */
int pci_request_selected_regions(struct pci_dev *pdev, int bars, const char *res_name)
{
    return __pci_request_selected_regions(pdev, bars, res_name, 0);
}

EXPORT_SYMBOL(pci_request_selected_regions);

/**
 * @brief 以独占方式申请掩码指定的 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] bars BAR 位掩码
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，任一区域申请失败返回 -EBUSY
 */

int pci_request_selected_regions_exclusive(struct pci_dev *pdev, int bars, const char *res_name)
{
    return __pci_request_selected_regions(pdev, bars, res_name, IORESOURCE_EXCLUSIVE);
}

EXPORT_SYMBOL(pci_request_selected_regions_exclusive);

/**
 * @brief 释放设备全部六个 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 */

void pci_release_regions(struct pci_dev *pdev)
{
    pci_release_selected_regions(pdev, (1 << 6) - 1);
}

EXPORT_SYMBOL(pci_release_regions);

/**
 * @brief 以共享方式申请设备全部六个 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，任一区域申请失败返回 -EBUSY
 */
int pci_request_regions(struct pci_dev *pdev, const char *res_name)
{
    return pci_request_selected_regions(pdev, ((1 << 6) - 1), res_name);
}

EXPORT_SYMBOL(pci_request_regions);

/**
 * @brief 以独占方式申请设备全部六个 BAR 区域
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] res_name 资源所有者名称
 *
 * @return 成功返回 0，任一区域申请失败返回 -EBUSY
 */
int pci_request_regions_exclusive(struct pci_dev *pdev, const char *res_name)
{
    return pci_request_selected_regions_exclusive(pdev, ((1 << 6) - 1), res_name);
}

EXPORT_SYMBOL(pci_request_regions_exclusive);

/**
 * @brief 把内存映射 I/O 空间映射到虚拟地址空间
 *
 * @details 校验资源确为 I/O 空间且地址范围不超过 @c IO_SPACE_LIMIT，
 *          随后按设备内存属性把物理区间映射到 @c PCI_IOBASE 起始的
 *          虚拟窗口。仅提供内存映射 I/O 的架构才可使用。
 *
 * @param[in] res 描述 I/O 空间的资源
 * @param[in] phys_addr 待映射区间的 CPU 物理地址
 *
 * @return 成功返回 0，参数非法返回 -EINVAL，架构不支持时返回 -ENODEV
 */
int __weak pci_remap_iospace(const struct resource *res, phys_addr_t phys_addr)
{
#if defined(PCI_IOBASE) && defined(CONFIG_MMU)
    uint64_t vaddr = (uint64_t)PCI_IOBASE + res->start;

    if (!(res->flags & IORESOURCE_IO)) {
        return -EINVAL;
    }

    if (res->end > IO_SPACE_LIMIT) {
        return -EINVAL;
    }

    return ioremap_page_range(vaddr, vaddr + resource_size(res), phys_addr, pgprot_device(PAGE_KERNEL));
#else
    /* this architecture does not have memory mapped I/O space,
       so this function should never be called */
    WARN_ONCE(1, "This architecture does not support memory mapped I/O\n");
    return -ENODEV;
#endif
}

/**
 * @brief 置位或清除设备的命令寄存器总线主控位
 *
 * @details 仅当目标值与当前值不同时才写回配置空间，并同步设备的
 *          @c is_busmaster 标志。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] enable 为真表示使能总线主控
 */

static void __pci_set_master(struct pci_dev *dev, bool enable)
{
    uint16_t old_cmd, cmd;

    pci_read_config_word(dev, PCI_COMMAND, &old_cmd);

    if (enable) {
        cmd = old_cmd | PCI_COMMAND_MASTER;
    } else {
        cmd = old_cmd & ~PCI_COMMAND_MASTER;
    }

    if (cmd != old_cmd) {
        dev_dbg(&dev->dev, "%s bus mastering\n", enable ? "enabling" : "disabling");
        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }

    dev->is_busmaster = enable;
}

/**
 * @brief 处理 @c pci= 内核启动参数（默认实现）
 *
 * @details 架构可提供同名强符号覆盖此默认实现。
 *
 * @param[in] str 启动参数字符串
 *
 * @return 原样返回传入的字符串
 */
char *__weak __init pcibios_setup(char *str)
{
    return str;
}

/**
 * @brief 使能设备总线主控时的架构相关设置（默认实现）
 *
 * @details PCIe 设备不适用延迟定时器，直接返回；PCI 设备在延迟定时器
 *          小于 16 或大于架构上限时，把它调整为 64 与
 *          @c pcibios_max_latency 中较小者。
 *
 * @param[in] dev 目标 PCI 设备
 */
void __weak pcibios_set_master(struct pci_dev *dev)
{
    uint8_t lat;

    /* The latency timer doesn't apply to PCIe (either Type 0 or Type 1) */
    if (pci_is_pcie(dev)) {
        return;
    }

    pci_read_config_byte(dev, PCI_LATENCY_TIMER, &lat);

    if (lat < 16) {
        lat = (64 <= pcibios_max_latency) ? 64 : pcibios_max_latency;
    } else if (lat > pcibios_max_latency) {
        lat = pcibios_max_latency;
    } else {
        return;
    }

    pci_write_config_byte(dev, PCI_LATENCY_TIMER, lat);
}

/**
 * @brief 使能设备的总线主控能力
 *
 * @details 先置位命令寄存器的总线主控位，再调用架构钩子完成延迟
 *          定时器等平台相关设置。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_set_master(struct pci_dev *dev)
{
    __pci_set_master(dev, true);
    pcibios_set_master(dev);
}

EXPORT_SYMBOL(pci_set_master);

/**
 * @brief 关闭设备的总线主控能力
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_clear_master(struct pci_dev *dev)
{
    __pci_set_master(dev, false);
}

EXPORT_SYMBOL(pci_clear_master);

/**
 * @brief 确保设备的缓存行大小寄存器被正确编程
 *
 * @details 当前值已是目标值的整数倍时无需改动；否则写入目标值并回读
 *          校验，失败时打印提示。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 成功返回 0，全局行大小未设置或不匹配返回 -EINVAL
 */
int pci_set_cacheline_size(struct pci_dev *dev)
{
    uint8_t cacheline_size;

    if (!pci_cache_line_size) {
        return -EINVAL;
    }

    /* Validate current setting: the PCI_CACHE_LINE_SIZE must be
       equal to or multiple of the right value. */
    pci_read_config_byte(dev, PCI_CACHE_LINE_SIZE, &cacheline_size);

    if (cacheline_size >= pci_cache_line_size && (cacheline_size % pci_cache_line_size) == 0) {
        return 0;
    }

    /* Write the correct value. */
    pci_write_config_byte(dev, PCI_CACHE_LINE_SIZE, pci_cache_line_size);
    /* Read it back. */
    pci_read_config_byte(dev, PCI_CACHE_LINE_SIZE, &cacheline_size);

    if (cacheline_size == pci_cache_line_size) {
        return 0;
    }

    dev_printk(KERN_DEBUG, &dev->dev, "cache line size of %d is not supported\n", pci_cache_line_size << 2);

    return -EINVAL;
}

EXPORT_SYMBOL_GPL(pci_set_cacheline_size);

/**
 * @brief 使能设备的内存写无效（MWI）事务
 *
 * @details 先校正缓存行大小，再置位命令寄存器中的 Memory-Write-
 *          Invalidate 位。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 成功返回 0，缓存行大小设置失败时返回其错误码；
 *         编译时定义 @c PCI_DISABLE_MWI 则直接返回 0
 */
int pci_set_mwi(struct pci_dev *dev)
{
#ifdef PCI_DISABLE_MWI
    return 0;
#else
    int      rc;
    uint16_t cmd;

    rc = pci_set_cacheline_size(dev);

    if (rc) {
        return rc;
    }

    pci_read_config_word(dev, PCI_COMMAND, &cmd);

    if (!(cmd & PCI_COMMAND_INVALIDATE)) {
        dev_dbg(&dev->dev, "enabling Mem-Wr-Inval\n");
        cmd |= PCI_COMMAND_INVALIDATE;
        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }

    return 0;
#endif
}

EXPORT_SYMBOL(pci_set_mwi);

/**
 * @brief 尝试使能 MWI 事务，调用者无需检查返回值
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 成功返回 0，失败返回错误码；@c PCI_DISABLE_MWI 时恒返回 0
 */
int pci_try_set_mwi(struct pci_dev *dev)
{
#ifdef PCI_DISABLE_MWI
    return 0;
#else
    return pci_set_mwi(dev);
#endif
}

EXPORT_SYMBOL(pci_try_set_mwi);

/**
 * @brief 关闭设备的内存写无效（MWI）事务
 *
 * @details 命令寄存器中该位已置位时才写回清除。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_clear_mwi(struct pci_dev *dev)
{
#ifndef PCI_DISABLE_MWI
    uint16_t cmd;

    pci_read_config_word(dev, PCI_COMMAND, &cmd);

    if (cmd & PCI_COMMAND_INVALIDATE) {
        cmd &= ~PCI_COMMAND_INVALIDATE;
        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }

#endif
}

EXPORT_SYMBOL(pci_clear_mwi);

/**
 * @brief 使能或屏蔽设备的 INTx 中断
 *
 * @details 通过命令寄存器的 INTx 屏蔽位控制；值发生变化时写回配置
 *          空间，并在存在托管记录时首次保存原始屏蔽状态以便驱动解绑
 *          后恢复。
 *
 * @param[in] pdev 目标 PCI 设备
 * @param[in] enable 非零表示使能 INTx，零表示屏蔽
 */
void pci_intx(struct pci_dev *pdev, int enable)
{
    uint16_t pci_command, new;

    pci_read_config_word(pdev, PCI_COMMAND, &pci_command);

    if (enable) {
        new = pci_command & ~PCI_COMMAND_INTX_DISABLE;
    } else {
        new = pci_command | PCI_COMMAND_INTX_DISABLE;
    }

    if (new != pci_command) {
        struct pci_device_resource *dr;

        pci_write_config_word(pdev, PCI_COMMAND, new);

        dr = find_pci_dr(pdev);

        if (dr && !dr->restore_intx) {
            dr->restore_intx = 1;
            dr->orig_intx    = !enable;
        }
    }
}

EXPORT_SYMBOL_GPL(pci_intx);

/**
 * @brief 探测设备是否支持通过命令寄存器屏蔽 INTx
 *
 * @details 在配置访问加锁的前提下翻转 INTx 屏蔽位并回读，验证硬件
 *          是否真正接受该位；已知屏蔽有缺陷的设备直接判定为不支持。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 支持屏蔽返回 true，否则返回 false
 */
bool pci_intx_mask_supported(struct pci_dev *dev)
{
    bool     mask_supported = false;
    uint16_t orig, new;

    if (dev->broken_intx_masking) {
        return false;
    }

    pci_cfg_access_lock(dev);

    pci_read_config_word(dev, PCI_COMMAND, &orig);
    pci_write_config_word(dev, PCI_COMMAND, orig ^ PCI_COMMAND_INTX_DISABLE);
    pci_read_config_word(dev, PCI_COMMAND, &new);

    /*
     * There's no way to protect against hardware bugs or detect them
     * reliably, but as long as we know what the value should be, let's
     * go ahead and check it.
     */
    if ((new ^ orig) & ~PCI_COMMAND_INTX_DISABLE) {
        dev_err(&dev->dev, "Command register changed from 0x%x to 0x%x: driver or hardware bug?\n", orig, new);
    } else if ((new ^ orig) & PCI_COMMAND_INTX_DISABLE) {
        mask_supported = true;
        pci_write_config_word(dev, PCI_COMMAND, orig);
    }

    pci_cfg_access_unlock(dev);
    return mask_supported;
}

EXPORT_SYMBOL_GPL(pci_intx_mask_supported);

/**
 * @brief 根据中断挂起状态设置或清除 INTx 屏蔽位
 *
 * @details 用一次 32 位读取出命令寄存器与状态寄存器，检查状态寄存器
 *          的中断挂起位：屏蔽时要求确有中断挂起，解除屏蔽时要求中断
 *          已不挂起，条件不满足则不做修改并返回 false。条件满足时按
 *          @p mask 更新命令寄存器中的 INTx 屏蔽位。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] mask 为真表示屏蔽 INTx，为假表示解除屏蔽
 *
 * @return 屏蔽位已按预期处理返回 true，条件不满足未处理返回 false
 */

static bool pci_check_and_set_intx_mask(struct pci_dev *dev, bool mask)
{
    struct pci_bus *bus          = dev->bus;
    bool            mask_updated = true;
    uint32_t        cmd_status_dword;
    uint16_t        origcmd, newcmd;
    uint64_t        flags;
    bool            irq_pending;

    /*
     * We do a single dword read to retrieve both command and status.
     * Document assumptions that make this possible.
     */
    BUILD_BUG_ON(PCI_COMMAND % 4);
    BUILD_BUG_ON(PCI_COMMAND + 2 != PCI_STATUS);

    raw_spin_lock_irq_save(&pci_lock, flags);

    bus->ops->read(bus, dev->devfn, PCI_COMMAND, 4, &cmd_status_dword);

    irq_pending = (cmd_status_dword >> 16) & PCI_STATUS_INTERRUPT;

    /*
     * Check interrupt status register to see whether our device
     * triggered the interrupt (when masking) or the next IRQ is
     * already pending (when unmasking).
     */
    if (mask != irq_pending) {
        mask_updated = false;
        goto done;
    }

    origcmd = cmd_status_dword;
    newcmd  = origcmd & ~PCI_COMMAND_INTX_DISABLE;

    if (mask) {
        newcmd |= PCI_COMMAND_INTX_DISABLE;
    }

    if (newcmd != origcmd) {
        bus->ops->write(bus, dev->devfn, PCI_COMMAND, 2, newcmd);
    }

done:
    raw_spin_unlock_irq_restore(&pci_lock, flags);

    return mask_updated;
}

/**
 * @brief 设备有中断挂起时屏蔽其 INTx
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 已屏蔽返回 true，无中断挂起未屏蔽返回 false
 */
bool pci_check_and_mask_intx(struct pci_dev *dev)
{
    return pci_check_and_set_intx_mask(dev, true);
}

EXPORT_SYMBOL_GPL(pci_check_and_mask_intx);

/**
 * @brief 设备无中断挂起时解除其 INTx 屏蔽
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 已解除屏蔽返回 true，仍有中断挂起而保持屏蔽返回 false
 */
bool pci_check_and_unmask_intx(struct pci_dev *dev)
{
    return pci_check_and_set_intx_mask(dev, false);
}

EXPORT_SYMBOL_GPL(pci_check_and_unmask_intx);

/**
 * @brief 关闭设备的 MSI 与 MSI-X 能力
 *
 * @details 直接按能力 ID 定位能力结构并清除使能位，不依赖
 *          @c CONFIG_PCI_MSI 与设备缓存的能力偏移，因此可在 MSI 未
 *          编译进内核时使用。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_msi_off(struct pci_dev *dev)
{
    int      pos;
    uint16_t control;

    /*
     * This looks like it could go in msi.c, but we need it even when
     * CONFIG_PCI_MSI=n.  For the same reason, we can't use
     * dev->msi_cap or dev->msix_cap here.
     */
    pos = pci_find_capability(dev, PCI_CAP_ID_MSI);

    if (pos) {
        pci_read_config_word(dev, pos + PCI_MSI_FLAGS, &control);
        control &= ~PCI_MSI_FLAGS_ENABLE;
        pci_write_config_word(dev, pos + PCI_MSI_FLAGS, control);
    }

    pos = pci_find_capability(dev, PCI_CAP_ID_MSIX);

    if (pos) {
        pci_read_config_word(dev, pos + PCI_MSIX_FLAGS, &control);
        control &= ~PCI_MSIX_FLAGS_ENABLE;
        pci_write_config_word(dev, pos + PCI_MSIX_FLAGS, control);
    }
}

EXPORT_SYMBOL_GPL(pci_msi_off);

/**
 * @brief 设置设备 DMA 单次传输的最大段长度
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] size 最大段长度（字节）
 *
 * @return 成功返回 0，参数非法返回错误码
 */

int pci_set_dma_max_seg_size(struct pci_dev *dev, uint32_t size)
{
    return dma_set_max_seg_size(&dev->dev, size);
}

EXPORT_SYMBOL(pci_set_dma_max_seg_size);

/**
 * @brief 设置设备 DMA 传输的段边界
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] mask 段边界掩码
 *
 * @return 成功返回 0，参数非法返回错误码
 */

int pci_set_dma_seg_boundary(struct pci_dev *dev, uint64_t mask)
{
    return dma_set_seg_boundary(&dev->dev, mask);
}

EXPORT_SYMBOL(pci_set_dma_seg_boundary);

/**
 * @brief 等待设备完成待处理的 PCIe 事务
 *
 * @details 非 PCIe 设备无需等待，直接视为成功；PCIe 设备则轮询设备
 *          状态寄存器的“事务挂起”位。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 无待处理事务或等待成功返回 1，等待超时返回 0
 */
int pci_wait_for_pending_transaction(struct pci_dev *dev)
{
    if (!pci_is_pcie(dev)) {
        return 1;
    }

    return pci_wait_for_pending(dev, pci_pcie_cap(dev) + PCI_EXP_DEVSTA, PCI_EXP_DEVSTA_TRPND);
}

EXPORT_SYMBOL(pci_wait_for_pending_transaction);

/**
 * @brief 通过 PCIe 功能级复位（FLR）复位设备
 *
 * @details 设备能力寄存器未声明 FLR 支持时返回 -ENOTTY；探测模式下
 *          仅报告可复位。实际复位前先等待待处理事务完成，再置位设备
 *          控制寄存器的 BCR-FLR 位并等待 100 毫秒。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，不支持 FLR 返回 -ENOTTY
 */

static int pcie_flr(struct pci_dev *dev, int probe)
{
    uint32_t cap;

    pcie_capability_read_dword(dev, PCI_EXP_DEVCAP, &cap);

    if (!(cap & PCI_EXP_DEVCAP_FLR)) {
        return -ENOTTY;
    }

    if (probe) {
        return 0;
    }

    if (!pci_wait_for_pending_transaction(dev)) {
        dev_err(&dev->dev, "timed out waiting for pending transaction; performing function level reset anyway\n");
    }

    pcie_capability_set_word(dev, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_BCR_FLR);
    msleep(100);
    return 0;
}

/**
 * @brief 通过高级特性能力中的 FLR 位复位设备
 *
 * @details 能力结构须同时声明事务挂起与功能级复位支持；实际复位前
 *          等待事务挂起位清除，然后向 AF 控制寄存器写入 FLR 触发位
 *          并等待 100 毫秒。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，不支持该复位方式返回 -ENOTTY
 */

static int pci_af_flr(struct pci_dev *dev, int probe)
{
    int     pos;
    uint8_t cap;

    pos = pci_find_capability(dev, PCI_CAP_ID_AF);

    if (!pos) {
        return -ENOTTY;
    }

    pci_read_config_byte(dev, pos + PCI_AF_CAP, &cap);

    if (!(cap & PCI_AF_CAP_TP) || !(cap & PCI_AF_CAP_FLR)) {
        return -ENOTTY;
    }

    if (probe) {
        return 0;
    }

    /*
     * Wait for Transaction Pending bit to clear.  A word-aligned test
     * is used, so we use the conrol offset rather than status and shift
     * the test bit to match.
     */
    if (!pci_wait_for_pending(dev, pos + PCI_AF_CTRL, PCI_AF_STATUS_TP << 8)) {
        dev_err(&dev->dev, "timed out waiting for pending transaction; performing AF function level reset anyway\n");
    }

    pci_write_config_byte(dev, pos + PCI_AF_CTRL, PCI_AF_CTRL_FLR);
    msleep(100);
    return 0;
}

#ifdef CONFIG_PCI_PM
/**
 * @brief 通过 D3hot 到 D0 的电源状态往返复位设备
 *
 * @details 设备需具备 PM 能力且未置位“复位后无需软复位”标志；仅当前
 *          处于 D0 的设备可用此方式复位。实际复位时先切到 D3hot，等待
 *          设备规定的 D3 延时，再切回 D0 并再次等待延时。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，不支持该方式返回 -ENOTTY，设备不在 D0 返回 -EINVAL
 */
static int pci_pm_reset(struct pci_dev *dev, int probe)
{
    uint16_t csr;

    if (!dev->pm_cap) {
        return -ENOTTY;
    }

    pci_read_config_word(dev, dev->pm_cap + PCI_PM_CTRL, &csr);

    if (csr & PCI_PM_CTRL_NO_SOFT_RESET) {
        return -ENOTTY;
    }

    if (probe) {
        return 0;
    }

    if (dev->current_state != PCI_D0) {
        return -EINVAL;
    }

    csr &= ~PCI_PM_CTRL_STATE_MASK;
    csr |= PCI_D3hot;
    pci_write_config_word(dev, dev->pm_cap + PCI_PM_CTRL, csr);
    pci_dev_d3_sleep(dev);

    csr &= ~PCI_PM_CTRL_STATE_MASK;
    csr |= PCI_D0;
    pci_write_config_word(dev, dev->pm_cap + PCI_PM_CTRL, csr);
    pci_dev_d3_sleep(dev);

    return 0;
}
#else
/**
 * @brief 电源管理复位在未启用 PM 时的空实现
 *
 * @details 未定义 @c CONFIG_PCI_PM 时始终报告成功，实际不会改变设备
 *          电源状态。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持
 *
 * @return 恒返回 @c VMM_OK
 */

static int pci_pm_reset(struct pci_dev *dev, int probe)
{
    return VMM_OK;
}
#endif /* CONFIG_PCI_PM */

/**
 * @brief 通过桥控制寄存器复位桥的次级总线
 *
 * @details 置位总线复位位并保持 2 毫秒（规范最小值 1 毫秒的两倍），
 *          随后清除该位，再等待 1 秒以满足传统 PCI 的复位恢复时间。
 *
 * @param[in] dev 桥设备
 */

void pci_reset_secondary_bus(struct pci_dev *dev)
{
    uint16_t ctrl;

    pci_read_config_word(dev, PCI_BRIDGE_CONTROL, &ctrl);
    ctrl |= PCI_BRIDGE_CTL_BUS_RESET;
    pci_write_config_word(dev, PCI_BRIDGE_CONTROL, ctrl);
    /*
     * PCI spec v3.0 7.6.4.2 requires minimum Trst of 1ms.  Double
     * this to 2ms to ensure that we meet the minimum requirement.
     */
    msleep(2);

    ctrl &= ~PCI_BRIDGE_CTL_BUS_RESET;
    pci_write_config_word(dev, PCI_BRIDGE_CONTROL, ctrl);

    /*
     * Trhfa for conventional PCI is 2^25 clock cycles.
     * Assuming a minimum 33MHz clock this results in a 1s
     * delay before we can consider subordinate devices to
     * be re-initialized.  PCIe has some ways to shorten this,
     * but we don't make use of them yet.
     */
    ssleep(1);
}

/**
 * @brief 复位次级总线的架构钩子（默认实现）
 *
 * @details 默认直接调用 pci_reset_secondary_bus()，架构可覆盖以实现
 *          平台专用的复位流程。
 *
 * @param[in] dev 桥设备
 */

void __weak pcibios_reset_secondary_bus(struct pci_dev *dev)
{
    pci_reset_secondary_bus(dev);
}

/**
 * @brief 复位 PCI 桥的次级总线
 *
 * @details 经由架构钩子执行，次级总线上的设备复位后处于上电初始状态。
 *
 * @param[in] dev 桥设备
 */
void pci_reset_bridge_secondary_bus(struct pci_dev *dev)
{
    pcibios_reset_secondary_bus(dev);
}

EXPORT_SYMBOL_GPL(pci_reset_bridge_secondary_bus);

/**
 * @brief 通过复位父桥上除本设备外的唯一设备来复位目标设备
 *
 * @details 仅当设备不在根总线、自身不是桥且父桥上只有该设备时可用；
 *          实际复位调用父桥的次级总线复位。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，不满足前置条件返回 -ENOTTY
 */

static int pci_parent_bus_reset(struct pci_dev *dev, int probe)
{
    struct pci_dev *pdev;

    if (pci_is_root_bus(dev->bus) || dev->subordinate || !dev->bus->self) {
        return -ENOTTY;
    }

    list_for_each_entry(pdev, &dev->bus->devices, bus_list) if (pdev != dev) return -ENOTTY;

    if (probe) {
        return 0;
    }

    pci_reset_bridge_secondary_bus(dev->bus->self);

    return 0;
}

#ifdef CONFIG_PCI_HOTPLUG
/**
 * @brief 通过热插拔槽位回调复位槽内设备
 *
 * @details 先增加槽位所属模块的引用计数，调用槽位的复位回调后再释放
 *          引用；槽位未提供复位回调时返回 -ENOTTY。
 *
 * @param[in] hotplug 热插拔槽位
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 槽位回调的返回值，参数无效或模块引用失败返回 -ENOTTY
 */

static int pci_reset_hotplug_slot(struct hotplug_slot *hotplug, int probe)
{
    int rc = -ENOTTY;

    if (!hotplug || !try_module_get(hotplug->ops->owner)) {
        return rc;
    }

    if (hotplug->ops->reset_slot) {
        rc = hotplug->ops->reset_slot(hotplug, probe);
    }

    module_put(hotplug->ops->owner);

    return rc;
}
#else
/**
 * @brief 热插拔槽位复位在未启用热插拔时的空实现
 *
 * @details 未定义 @c CONFIG_PCI_HOTPLUG 时始终报告成功。
 *
 * @param[in] hotplug 热插拔槽位
 * @param[in] probe 非零表示仅探测是否支持
 *
 * @return 恒返回 @c VMM_OK
 */

static int pci_reset_hotplug_slot(struct hotplug_slot *hotplug, int probe)
{
    return VMM_OK;
}
#endif

/**
 * @brief 通过设备所在热插拔槽位复位设备
 *
 * @details 设备自身为桥、未关联槽位或同槽位还有其他设备时不可单独
 *          复位，返回 -ENODEV；否则交给槽位的热插拔复位逻辑。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，不满足前置条件返回 -ENODEV
 */

static int pci_dev_reset_slot_function(struct pci_dev *dev, int probe)
{
    struct pci_dev *pdev;

    if (dev->subordinate || !dev->slot) {
        return -ENODEV;
    }

    list_for_each_entry(pdev, &dev->bus->devices, bus_list) if (pdev != dev && pdev->slot == dev->slot) return -ENODEV;

    return pci_reset_hotplug_slot(dev->slot->hotplug, probe);
}

/**
 * @brief 依次尝试各种复位方式复位单个设备
 *
 * @details 复位顺序为：设备专用复位、PCIe FLR、高级特性 FLR、PM
 *          电源状态往返、热插拔槽位复位、父桥次级总线复位；前一种
 *          方式报告“不适用”时继续尝试下一种。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，全部方式均不适用时返回相应错误码
 *
 * @note 进入函数前会做可睡眠检查，调用者需处于可睡眠上下文。
 */

static int __pci_dev_reset(struct pci_dev *dev, int probe)
{
    int rc;

    might_sleep();

    rc = pci_dev_specific_reset(dev, probe);

    if (rc != -ENODEV) {
        goto done;
    }

    rc = pcie_flr(dev, probe);

    if (rc != -ENODEV) {
        goto done;
    }

    rc = pci_af_flr(dev, probe);

    if (rc != -ENODEV) {
        goto done;
    }

    rc = pci_pm_reset(dev, probe);

    if (rc != -ENOTTY) {
        goto done;
    }

    rc = pci_dev_reset_slot_function(dev, probe);

    if (rc != -ENODEV) {
        goto done;
    }

    rc = pci_parent_bus_reset(dev, probe);
done:
    return rc;
}

/**
 * @brief 同时锁定设备配置访问与设备锁
 *
 * @details 设备锁同时阻塞电源管理挂起与驱动探测等操作。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void pci_dev_lock(struct pci_dev *dev)
{
    pci_cfg_access_lock(dev);
    /* block PM suspend, driver probe, etc. */
    device_lock(&dev->dev);
}

/**
 * @brief 非阻塞地同时获取配置访问锁与设备锁
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 加锁成功返回 1，存在竞争返回 0
 */
static int pci_dev_trylock(struct pci_dev *dev)
{
    if (pci_cfg_access_trylock(dev)) {
        if (device_trylock(&dev->dev)) {
            return 1;
        }

        pci_cfg_access_unlock(dev);
    }

    return 0;
}

/**
 * @brief 释放设备锁与配置访问锁
 *
 * @param[in] dev 目标 PCI 设备
 */

static void pci_dev_unlock(struct pci_dev *dev)
{
    device_unlock(&dev->dev);
    pci_cfg_access_unlock(dev);
}

/**
 * @brief 通知设备驱动即将复位或复位已完成
 *
 * @details 设备已绑定驱动且驱动注册了错误处理回调时才调用其
 *          @c reset_notify 钩子。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] prepare 为真表示即将复位，为假表示复位完成
 */
static void pci_reset_notify(struct pci_dev *dev, bool prepare)
{
    const struct pci_error_handlers *err_handler = dev->driver ? dev->driver->err_handler : NULL;

    if (err_handler && err_handler->reset_notify) {
        err_handler->reset_notify(dev, prepare);
    }
}

/**
 * @brief 复位前保存设备状态并禁用设备
 *
 * @details 先通知驱动，再把设备切回 D0（复位后 PM 寄存器默认为 D0，
 *          简单恢复无法可靠回到非 D0 状态），保存配置状态，最后清空
 *          命令寄存器以禁用 MMIO/I/O 与总线主控，仅保留 INTx 屏蔽位。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void pci_dev_save_and_disable(struct pci_dev *dev)
{
    pci_reset_notify(dev, true);

    /*
     * Wake-up device prior to save.  PM registers default to D0 after
     * reset and a simple register restore doesn't reliably return
     * to a non-D0 state anyway.
     */
    pci_set_power_state(dev, PCI_D0);

    pci_save_state(dev);
    /*
     * Disable the device by clearing the Command register, except for
     * INTx-disable which is set.  This not only disables MMIO and I/O port
     * BARs, but also prevents the device from being Bus Master, preventing
     * DMA from the device including MSI/MSI-X interrupts.  For PCI 2.3
     * compliant devices, INTx-disable prevents legacy interrupts.
     */
    pci_write_config_word(dev, PCI_COMMAND, PCI_COMMAND_INTX_DISABLE);
}

/**
 * @brief 复位后恢复设备配置状态并通知驱动
 *
 * @details 先恢复此前保存的配置状态，再通知驱动复位已完成。
 *
 * @param[in] dev 目标 PCI 设备
 */

static void pci_dev_restore(struct pci_dev *dev)
{
    pci_restore_state(dev);
    pci_reset_notify(dev, false);
}

/**
 * @brief 在设备锁保护下复位单个设备功能
 *
 * @details 非探测模式下先获取设备锁与配置访问锁，执行复位后再释放。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 复位结果，成功返回 0
 */

static int pci_dev_reset(struct pci_dev *dev, int probe)
{
    int rc;

    if (!probe) {
        pci_dev_lock(dev);
    }

    rc = __pci_dev_reset(dev, probe);

    if (!probe) {
        pci_dev_unlock(dev);
    }

    return rc;
}

/**
 * @brief 复位单个 PCI 设备功能
 *
 * @details 设备必须仍能响应配置空间访问，且调用时应假定该功能未被
 *          使用；复位会使配置空间内容变为随机值，调用者需自行重新
 *          初始化 MSI、总线主控、BAR 及 I/O、内存解码等。
 *
 * @param[in] dev 待复位的 PCI 设备
 *
 * @return 复位成功返回 0，设备不支持单功能复位返回负错误码
 */
int __pci_reset_function(struct pci_dev *dev)
{
    return pci_dev_reset(dev, 0);
}

EXPORT_SYMBOL_GPL(__pci_reset_function);

/**
 * @brief 在已持有设备锁时复位单个 PCI 设备功能
 *
 * @details 与 __pci_reset_function() 相同，但调用者需自行持有设备锁，
 *          函数内部不再加锁。
 *
 * @param[in] dev 待复位的 PCI 设备
 *
 * @return 复位成功返回 0，设备不支持单功能复位返回负错误码
 */
int __pci_reset_function_locked(struct pci_dev *dev)
{
    return __pci_dev_reset(dev, 0);
}

EXPORT_SYMBOL_GPL(__pci_reset_function_locked);

/**
 * @brief 探测设备是否支持单功能复位
 *
 * @details 不实际执行复位，仅判定可用性。
 *
 * @param[in] dev 待探测的 PCI 设备
 *
 * @return 支持复位返回 0，不支持返回负错误码
 */
int pci_probe_reset_function(struct pci_dev *dev)
{
    return pci_dev_reset(dev, 1);
}

/**
 * @brief 静默并复位单个 PCI 设备功能
 *
 * @details 与 __pci_reset_function() 的区别在于复位前后会保存并恢复
 *          设备状态；先探测支持性，再禁用设备、执行复位并恢复。
 *
 * @param[in] dev 待复位的 PCI 设备
 *
 * @return 复位成功返回 0，设备不支持单功能复位返回负错误码
 */
int pci_reset_function(struct pci_dev *dev)
{
    int rc;

    rc = pci_dev_reset(dev, 1);

    if (rc) {
        return rc;
    }

    pci_dev_save_and_disable(dev);

    rc = pci_dev_reset(dev, 0);

    pci_dev_restore(dev);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_reset_function);

/**
 * @brief 尝试静默并复位单个 PCI 设备功能
 *
 * @details 流程同 pci_reset_function()，但使用非阻塞加锁，无法获取
 *          设备锁时不执行复位。
 *
 * @param[in] dev 待复位的 PCI 设备
 *
 * @return 复位成功返回 0，无法加锁返回 -EAGAIN，不支持复位返回其他
 *         负错误码
 */
int pci_try_reset_function(struct pci_dev *dev)
{
    int rc;

    rc = pci_dev_reset(dev, 1);

    if (rc) {
        return rc;
    }

    pci_dev_save_and_disable(dev);

    if (pci_dev_trylock(dev)) {
        rc = __pci_dev_reset(dev, 0);
        pci_dev_unlock(dev);
    } else {
        rc = -EAGAIN;
    }

    pci_dev_restore(dev);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_try_reset_function);

/**
 * @brief 自顶向下锁定总线及其下级总线上的所有设备
 *
 * @details 递归处理桥后的次级总线。
 *
 * @param[in] bus 起始总线
 */
static void pci_bus_lock(struct pci_bus *bus)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        pci_dev_lock(dev);

        if (dev->subordinate) {
            pci_bus_lock(dev->subordinate);
        }
    }
}

/**
 * @brief 自底向上解锁总线及其下级总线上的所有设备
 *
 * @details 与 pci_bus_lock() 的加锁顺序相反，先解锁桥后设备再解锁
 *          桥本身。
 *
 * @param[in] bus 起始总线
 */
static void pci_bus_unlock(struct pci_bus *bus)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        if (dev->subordinate) {
            pci_bus_unlock(dev->subordinate);
        }

        pci_dev_unlock(dev);
    }
}

/**
 * @brief 非阻塞地锁定总线上的所有设备
 *
 * @details 任一设备或下级总线加锁失败时，回滚已持有的锁并返回 0。
 *
 * @param[in] bus 起始总线
 *
 * @return 全部加锁成功返回 1，存在竞争返回 0
 */
static int pci_bus_trylock(struct pci_bus *bus)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        if (!pci_dev_trylock(dev)) {
            goto unlock;
        }

        if (dev->subordinate) {
            if (!pci_bus_trylock(dev->subordinate)) {
                pci_dev_unlock(dev);
                goto unlock;
            }
        }
    }
    return 1;

unlock:
    list_for_each_entry_continue_reverse(dev, &bus->devices, bus_list)
    {
        if (dev->subordinate) {
            pci_bus_unlock(dev->subordinate);
        }

        pci_dev_unlock(dev);
    }
    return 0;
}

/**
 * @brief 锁定槽位内设备及其下级总线
 *
 * @details 仅处理属于该槽位的设备，桥后总线整棵加锁。
 *
 * @param[in] slot 目标槽位
 */
static void pci_slot_lock(struct pci_slot *slot)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        pci_dev_lock(dev);

        if (dev->subordinate) {
            pci_bus_lock(dev->subordinate);
        }
    }
}

/**
 * @brief 解锁槽位内设备及其下级总线
 *
 * @details 先解锁下级总线再解锁槽位内设备。
 *
 * @param[in] slot 目标槽位
 */
static void pci_slot_unlock(struct pci_slot *slot)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        if (dev->subordinate) {
            pci_bus_unlock(dev->subordinate);
        }

        pci_dev_unlock(dev);
    }
}

/**
 * @brief 非阻塞地锁定槽位内设备及其下级总线
 *
 * @details 任一设备或下级总线加锁失败时回滚已持有的锁。
 *
 * @param[in] slot 目标槽位
 *
 * @return 全部加锁成功返回 1，存在竞争返回 0
 */
static int pci_slot_trylock(struct pci_slot *slot)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        if (!pci_dev_trylock(dev)) {
            goto unlock;
        }

        if (dev->subordinate) {
            if (!pci_bus_trylock(dev->subordinate)) {
                pci_dev_unlock(dev);
                goto unlock;
            }
        }
    }
    return 1;

unlock:
    list_for_each_entry_continue_reverse(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        if (dev->subordinate) {
            pci_bus_unlock(dev->subordinate);
        }

        pci_dev_unlock(dev);
    }
    return 0;
}

/**
 * @brief 自顶向下保存并禁用总线上的所有设备
 *
 * @details 递归处理桥后的次级总线。
 *
 * @param[in] bus 起始总线
 */
static void pci_bus_save_and_disable(struct pci_bus *bus)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        pci_dev_save_and_disable(dev);

        if (dev->subordinate) {
            pci_bus_save_and_disable(dev->subordinate);
        }
    }
}

/**
 * @brief 自顶向下恢复总线上的所有设备
 *
 * @details 父桥必须先恢复，之后才能访问其下级设备。
 *
 * @param[in] bus 起始总线
 */
static void pci_bus_restore(struct pci_bus *bus)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &bus->devices, bus_list)
    {
        pci_dev_restore(dev);

        if (dev->subordinate) {
            pci_bus_restore(dev->subordinate);
        }
    }
}

/**
 * @brief 保存并禁用槽位内设备
 *
 * @details 仅处理属于该槽位的设备，桥后总线整棵保存并禁用。
 *
 * @param[in] slot 目标槽位
 */
static void pci_slot_save_and_disable(struct pci_slot *slot)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        pci_dev_save_and_disable(dev);

        if (dev->subordinate) {
            pci_bus_save_and_disable(dev->subordinate);
        }
    }
}

/**
 * @brief 恢复槽位内设备
 *
 * @details 仅处理属于该槽位的设备，桥后总线整棵恢复。
 *
 * @param[in] slot 目标槽位
 */
static void pci_slot_restore(struct pci_slot *slot)
{
    struct pci_dev *dev;

    list_for_each_entry(dev, &slot->bus->devices, bus_list)
    {
        if (!dev->slot || dev->slot != slot) {
            continue;
        }

        pci_dev_restore(dev);

        if (dev->subordinate) {
            pci_bus_restore(dev->subordinate);
        }
    }
}

/**
 * @brief 通过槽位的热插拔回调复位槽位
 *
 * @details 非探测模式下先锁定槽位内所有设备，复位后解锁。
 *
 * @param[in] slot 目标槽位
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 槽位为空返回 -ENOTTY，否则返回槽位复位回调的结果
 */

static int pci_slot_reset(struct pci_slot *slot, int probe)
{
    int rc;

    if (!slot) {
        return -ENOTTY;
    }

    if (!probe) {
        pci_slot_lock(slot);
    }

    might_sleep();

    rc = pci_reset_hotplug_slot(slot->hotplug, probe);

    if (!probe) {
        pci_slot_unlock(slot);
    }

    return rc;
}

/**
 * @brief 探测槽位是否支持复位
 *
 * @param[in] slot 待探测的槽位
 *
 * @return 支持复位返回 0，不支持返回负错误码
 */
int pci_probe_reset_slot(struct pci_slot *slot)
{
    return pci_slot_reset(slot, 1);
}

EXPORT_SYMBOL_GPL(pci_probe_reset_slot);

/**
 * @brief 复位 PCI 槽位
 *
 * @details 先探测支持性，再保存并禁用槽位内设备、执行复位并恢复状态。
 *          槽位复位通常应优先于总线复位尝试，可避免热插拔等误事件。
 *
 * @param[in] slot 待复位的槽位
 *
 * @return 复位成功返回 0，失败返回非零错误码
 */
int pci_reset_slot(struct pci_slot *slot)
{
    int rc;

    rc = pci_slot_reset(slot, 1);

    if (rc) {
        return rc;
    }

    pci_slot_save_and_disable(slot);

    rc = pci_slot_reset(slot, 0);

    pci_slot_restore(slot);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_reset_slot);

/**
 * @brief 尝试复位 PCI 槽位
 *
 * @details 流程同 pci_reset_slot()，但使用非阻塞加锁。
 *
 * @param[in] slot 待复位的槽位
 *
 * @return 复位成功返回 0，无法加锁返回 -EAGAIN，不支持复位返回其他
 *         负错误码
 */
int pci_try_reset_slot(struct pci_slot *slot)
{
    int rc;

    rc = pci_slot_reset(slot, 1);

    if (rc) {
        return rc;
    }

    pci_slot_save_and_disable(slot);

    if (pci_slot_trylock(slot)) {
        might_sleep();
        rc = pci_reset_hotplug_slot(slot->hotplug, 0);
        pci_slot_unlock(slot);
    } else {
        rc = -EAGAIN;
    }

    pci_slot_restore(slot);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_try_reset_slot);

/**
 * @brief 在总线锁保护下复位总线
 *
 * @details 仅对由桥引导的总线可用；实际复位通过复位桥的次级总线完成。
 *
 * @param[in] bus 目标总线
 * @param[in] probe 非零表示仅探测是否支持，不执行复位
 *
 * @return 成功返回 0，总线无上游桥返回 -ENOTTY
 */

static int pci_bus_reset(struct pci_bus *bus, int probe)
{
    if (!bus->self) {
        return -ENOTTY;
    }

    if (probe) {
        return 0;
    }

    pci_bus_lock(bus);

    might_sleep();

    pci_reset_bridge_secondary_bus(bus->self);

    pci_bus_unlock(bus);

    return 0;
}

/**
 * @brief 探测总线是否支持复位
 *
 * @param[in] bus 待探测的总线
 *
 * @return 支持复位返回 0，不支持返回负错误码
 */
int pci_probe_reset_bus(struct pci_bus *bus)
{
    return pci_bus_reset(bus, 1);
}

EXPORT_SYMBOL_GPL(pci_probe_reset_bus);

/**
 * @brief 复位总线及其所有下级总线
 *
 * @details 先探测支持性，再保存并禁用整棵设备树、执行复位并恢复状态。
 *
 * @param[in] bus 待复位的顶层总线
 *
 * @return 复位成功返回 0，失败返回非零错误码
 */
int pci_reset_bus(struct pci_bus *bus)
{
    int rc;

    rc = pci_bus_reset(bus, 1);

    if (rc) {
        return rc;
    }

    pci_bus_save_and_disable(bus);

    rc = pci_bus_reset(bus, 0);

    pci_bus_restore(bus);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_reset_bus);

/**
 * @brief 尝试复位总线及其所有下级总线
 *
 * @details 流程同 pci_reset_bus()，但使用非阻塞加锁。
 *
 * @param[in] bus 待复位的顶层总线
 *
 * @return 复位成功返回 0，无法加锁返回 -EAGAIN，不支持复位返回其他
 *         负错误码
 */
int pci_try_reset_bus(struct pci_bus *bus)
{
    int rc;

    rc = pci_bus_reset(bus, 1);

    if (rc) {
        return rc;
    }

    pci_bus_save_and_disable(bus);

    if (pci_bus_trylock(bus)) {
        might_sleep();
        pci_reset_bridge_secondary_bus(bus->self);
        pci_bus_unlock(bus);
    } else {
        rc = -EAGAIN;
    }

    pci_bus_restore(bus);

    return rc;
}

EXPORT_SYMBOL_GPL(pci_try_reset_bus);

/**
 * @brief 读取 PCI-X 设备设计的最大内存读字节数
 *
 * @details 从 PCI-X 状态寄存器取出最大读字节数字段，换算为字节数
 *          （512 字节乘以 2 的字段次幂）。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 最大内存读字节数，设备不支持 PCI-X 或读取失败返回 -EINVAL
 */
int pcix_get_max_mmrbc(struct pci_dev *dev)
{
    int      cap;
    uint32_t stat;

    cap = pci_find_capability(dev, PCI_CAP_ID_PCIX);

    if (!cap) {
        return -EINVAL;
    }

    if (pci_read_config_dword(dev, cap + PCI_X_STATUS, &stat)) {
        return -EINVAL;
    }

    return 512 << ((stat & PCI_X_STATUS_MAX_READ) >> 21);
}

EXPORT_SYMBOL(pcix_get_max_mmrbc);

/**
 * @brief 读取 PCI-X 设备当前配置的最大内存读字节数
 *
 * @details 从 PCI-X 命令寄存器取出最大读字节数字段并换算为字节数。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 当前最大内存读字节数，设备不支持 PCI-X 或读取失败返回 -EINVAL
 */
int pcix_get_mmrbc(struct pci_dev *dev)
{
    int      cap;
    uint16_t cmd;

    cap = pci_find_capability(dev, PCI_CAP_ID_PCIX);

    if (!cap) {
        return -EINVAL;
    }

    if (pci_read_config_word(dev, cap + PCI_X_CMD, &cmd)) {
        return -EINVAL;
    }

    return 512 << ((cmd & PCI_X_CMD_MAX_READ) >> 2);
}

EXPORT_SYMBOL(pcix_get_mmrbc);

/**
 * @brief 设置 PCI-X 设备的最大内存读字节数
 *
 * @details 参数须为 512 至 4096 之间的 2 的幂；请求值超过设备设计的
 *          最大值时返回 -E2BIG。若总线标记了禁止增大 MMRBC，则不允许
 *          上调；值发生变化时更新命令寄存器对应字段。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] mmrbc 期望的最大内存读字节数
 *
 * @return 成功返回 0，参数非法返回 -EINVAL，超出设备能力返回 -E2BIG，
 *         总线禁止或写入失败返回 -EIO
 */
int pcix_set_mmrbc(struct pci_dev *dev, int mmrbc)
{
    int      cap;
    uint32_t stat, v, o;
    uint16_t cmd;

    if (mmrbc < 512 || mmrbc > 4096 || !is_power_of_2(mmrbc)) {
        return -EINVAL;
    }

    v   = ffs(mmrbc) - 10;

    cap = pci_find_capability(dev, PCI_CAP_ID_PCIX);

    if (!cap) {
        return -EINVAL;
    }

    if (pci_read_config_dword(dev, cap + PCI_X_STATUS, &stat)) {
        return -EINVAL;
    }

    if (v > (stat & PCI_X_STATUS_MAX_READ) >> 21) {
        return -E2BIG;
    }

    if (pci_read_config_word(dev, cap + PCI_X_CMD, &cmd)) {
        return -EINVAL;
    }

    o = (cmd & PCI_X_CMD_MAX_READ) >> 2;

    if (o != v) {
        if (v > o && (dev->bus->bus_flags & PCI_BUS_FLAGS_NO_MMRBC)) {
            return -EIO;
        }

        cmd &= ~PCI_X_CMD_MAX_READ;
        cmd |= v << 2;

        if (pci_write_config_word(dev, cap + PCI_X_CMD, cmd)) {
            return -EIO;
        }
    }

    return 0;
}

EXPORT_SYMBOL(pcix_set_mmrbc);

/**
 * @brief 读取 PCIe 设备的最大内存读请求大小
 *
 * @details 从设备控制寄存器取出读请求字段，换算为字节数。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 最大内存读请求字节数
 */
int pcie_get_readrq(struct pci_dev *dev)
{
    uint16_t ctl;

    pcie_capability_read_word(dev, PCI_EXP_DEVCTL, &ctl);

    return 128 << ((ctl & PCI_EXP_DEVCTL_READRQ) >> 12);
}

EXPORT_SYMBOL(pcie_get_readrq);

/**
 * @brief 设置 PCIe 设备的最大内存读请求大小
 *
 * @details 参数须为 128 至 4096 之间的 2 的幂；总线配置为性能模式时，
 *          请求值会被限制到设备的最大负载大小以内，避免 Root Complex
 *          产生无法处理的更大请求。最终以读改写方式更新设备控制寄存器。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] rq 期望的最大内存读请求字节数
 *
 * @return 成功返回 0，参数非法返回 -EINVAL，配置写入失败返回其错误码
 */
int pcie_set_readrq(struct pci_dev *dev, int rq)
{
    uint16_t v;

    if (rq < 128 || rq > 4096 || !is_power_of_2(rq)) {
        return -EINVAL;
    }

    /*
     * If using the "performance" PCIe config, we clamp the
     * read rq size to the max packet size to prevent the
     * host bridge generating requests larger than we can
     * cope with
     */
    if (pcie_bus_config == PCIE_BUS_PERFORMANCE) {
        int mps = pcie_get_mps(dev);

        if (mps < rq) {
            rq = mps;
        }
    }

    v = (ffs(rq) - 8) << 12;

    return pcie_capability_clear_and_set_word(dev, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_READRQ, v);
}

EXPORT_SYMBOL(pcie_set_readrq);

/**
 * @brief 读取 PCIe 设备的最大负载大小（MPS）
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 最大负载大小（字节）
 */
int pcie_get_mps(struct pci_dev *dev)
{
    uint16_t ctl;

    pcie_capability_read_word(dev, PCI_EXP_DEVCTL, &ctl);

    return 128 << ((ctl & PCI_EXP_DEVCTL_PAYLOAD) >> 5);
}

EXPORT_SYMBOL(pcie_get_mps);

/**
 * @brief 设置 PCIe 设备的最大负载大小（MPS）
 *
 * @details 参数须为 128 至 4096 之间的 2 的幂，且不得超过设备能力
 *          寄存器声明的上限；以读改写方式更新设备控制寄存器。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] mps 期望的最大负载大小（字节）
 *
 * @return 成功返回 0，参数非法或超出设备上限返回 -EINVAL，写入失败
 *         返回其错误码
 */
int pcie_set_mps(struct pci_dev *dev, int mps)
{
    uint16_t v;

    if (mps < 128 || mps > 4096 || !is_power_of_2(mps)) {
        return -EINVAL;
    }

    v = ffs(mps) - 8;

    if (v > dev->pcie_mpss) {
        return -EINVAL;
    }

    v <<= 5;

    return pcie_capability_clear_and_set_word(dev, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_PAYLOAD, v);
}

EXPORT_SYMBOL(pcie_set_mps);

/**
 * @brief 求设备链路上最小的一条链路速率与宽度
 *
 * @details 自设备出发沿上游桥逐级读取链路状态寄存器，取各级速率与
 *          宽度的最小值。
 *
 * @param[in] dev 起始 PCI 设备
 * @param[out] speed 返回最小链路速率
 * @param[out] width 返回最小链路宽度
 *
 * @return 成功返回 0，读取链路状态失败返回其错误码
 *
 * @note 初值时把速率与宽度置为未知值，比较时依赖枚举值的排序。
 */
int pcie_get_minimum_link(struct pci_dev *dev, enum pci_bus_speed *speed, enum pcie_link_width *width)
{
    int ret;

    *speed = PCI_SPEED_UNKNOWN;
    *width = PCIE_LNK_WIDTH_UNKNOWN;

    while (dev) {
        uint16_t             lnksta;
        enum pci_bus_speed   next_speed;
        enum pcie_link_width next_width;

        ret = pcie_capability_read_word(dev, PCI_EXP_LNKSTA, &lnksta);

        if (ret) {
            return ret;
        }

        next_speed = pcie_link_speed[lnksta & PCI_EXP_LNKSTA_CLS];
        next_width = (lnksta & PCI_EXP_LNKSTA_NLW) >> PCI_EXP_LNKSTA_NLW_SHIFT;

        if (next_speed < *speed) {
            *speed = next_speed;
        }

        if (next_width < *width) {
            *width = next_width;
        }

        dev = dev->bus->self;
    }

    return 0;
}

EXPORT_SYMBOL(pcie_get_minimum_link);

/**
 * @brief 按资源类型生成 BAR 位掩码
 *
 * @details 遍历设备全部资源，凡资源标志与 @p flags 有交集者即在结果
 *          中置位对应 BAR。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] flags 待筛选的资源类型标志
 *
 * @return BAR 位掩码
 */
int pci_select_bars(struct pci_dev *dev, uint64_t flags)
{
    int i, bars = 0;

    for (i = 0; i < PCI_NUM_RESOURCES; i++) {
        if (pci_resource_flags(dev, i) & flags) {
            bars |= (1 << i);
        }
    }

    return bars;
}

EXPORT_SYMBOL(pci_select_bars);

/**
 * @brief 查询资源编号对应的 BAR 在配置空间中的位置
 *
 * @details 普通资源返回 @c PCI_BASE_ADDRESS_0 起的偏移，ROM 资源返回
 *          设备记录的 ROM BAR 寄存器偏移，SR-IOV 等设备专用资源则
 *          交由 pci_iov_resource_bar() 解析。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] resno 资源编号
 * @param[out] type 返回 BAR 类型
 *
 * @return 成功返回 BAR 寄存器偏移，无法解析时打印错误并返回 0
 */
int pci_resource_bar(struct pci_dev *dev, int resno, enum pci_bar_type *type)
{
    int reg;

    if (resno < PCI_ROM_RESOURCE) {
        *type = pci_bar_unknown;
        return PCI_BASE_ADDRESS_0 + 4 * resno;
    } else if (resno == PCI_ROM_RESOURCE) {
        *type = pci_bar_mem32;
        return dev->rom_base_reg;
    } else if (resno < PCI_BRIDGE_RESOURCES) {
        /* device specific resource */
        *type = pci_bar_unknown;
        reg   = pci_iov_resource_bar(dev, resno);

        if (reg) {
            return reg;
        }
    }

    dev_err(&dev->dev, "BAR %d: invalid resource\n", resno);
    return 0;
}

/* Some architectures require additional programming to enable VGA */
static arch_set_vga_state_t arch_set_vga_state;

/**
 * @brief 注册架构专用的 VGA 状态设置回调
 *
 * @param[in] func 回调函数，传入 NULL 表示注销
 */

void __init pci_register_set_vga_state(arch_set_vga_state_t func)
{
    arch_set_vga_state = func; /* NULL disables */
}

/**
 * @brief 调用架构专用的 VGA 解码状态设置
 *
 * @details 未注册架构回调时视为成功。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] decode 为真表示使能解码
 * @param[in] command_bits 需要变更的命令寄存器位
 * @param[in] flags VGA 状态变更标志
 *
 * @return 架构回调的返回值，未注册时返回 0
 */

static int pci_set_vga_state_arch(struct pci_dev *dev, bool decode, uint32_t command_bits, uint32_t flags)
{
    if (arch_set_vga_state) {
        return arch_set_vga_state(dev, decode, command_bits, flags);
    }

    return 0;
}

/**
 * @brief 设置设备及其上游桥的 VGA 解码状态
 *
 * @details 先调用架构专用钩子；随后按 @p flags 决定是否修改设备命令
 *          寄存器中的解码位，以及是否沿总线向上修改各桥桥控制寄存器
 *          中的 VGA 使能位。
 *
 * @param[in] dev 目标 PCI 设备
 * @param[in] decode 为真表示使能解码
 * @param[in] command_bits 设备命令寄存器中需变更的位（I/O、内存）
 * @param[in] flags 变更范围标志
 *
 * @return 成功返回 0，架构钩子失败返回其错误码
 *
 * @note @p command_bits 只允许包含 I/O 与内存解码位，否则触发告警。
 */
int pci_set_vga_state(struct pci_dev *dev, bool decode, uint32_t command_bits, uint32_t flags)
{
    struct pci_bus *bus;
    struct pci_dev *bridge;
    uint16_t        cmd;
    int             rc;

    WARN_ON((flags & PCI_VGA_STATE_CHANGE_DECODES) && (command_bits & ~(PCI_COMMAND_IO | PCI_COMMAND_MEMORY)));

    /* ARCH specific VGA enables */
    rc = pci_set_vga_state_arch(dev, decode, command_bits, flags);

    if (rc) {
        return rc;
    }

    if (flags & PCI_VGA_STATE_CHANGE_DECODES) {
        pci_read_config_word(dev, PCI_COMMAND, &cmd);

        if (decode == true) {
            cmd |= command_bits;
        } else {
            cmd &= ~command_bits;
        }

        pci_write_config_word(dev, PCI_COMMAND, cmd);
    }

    if (!(flags & PCI_VGA_STATE_CHANGE_BRIDGE)) {
        return 0;
    }

    bus = dev->bus;

    while (bus) {
        bridge = bus->self;

        if (bridge) {
            pci_read_config_word(bridge, PCI_BRIDGE_CONTROL, &cmd);

            if (decode == true) {
                cmd |= PCI_BRIDGE_CTL_VGA;
            } else {
                cmd &= ~PCI_BRIDGE_CTL_VGA;
            }

            pci_write_config_word(bridge, PCI_BRIDGE_CONTROL, cmd);
        }

        bus = bus->parent;
    }

    return 0;
}

/**
 * @brief 判断 PCI 设备当前是否存在
 *
 * @details 以零超时读取设备的厂商 ID，读取成功即认为设备在位。
 *
 * @param[in] pdev 目标 PCI 设备
 *
 * @return 设备在位返回 true，否则返回 false
 */

bool pci_device_is_present(struct pci_dev *pdev)
{
    uint32_t v;

    return pci_bus_read_dev_vendor_id(pdev->bus, pdev->devfn, &v, 0);
}

EXPORT_SYMBOL_GPL(pci_device_is_present);

#define RESOURCE_ALIGNMENT_PARAM_SIZE COMMAND_LINE_SIZE
static char resource_alignment_param[RESOURCE_ALIGNMENT_PARAM_SIZE] = {0};
static DEFINE_SPINLOCK(resource_alignment_lock);

/**
 * @brief 查询用户为设备指定的资源对齐要求
 *
 * @details 解析全局对齐参数字符串，支持“对齐阶数@域:总线:槽位.功能”
 *          与“域:总线:槽位.功能”两种写法；匹配到设备时返回 2 的
 *          阶数次幂，未指定阶数则按页大小对齐。
 *
 * @param[in] dev 目标 PCI 设备
 *
 * @return 对齐字节数，未指定或解析失败返回 0
 */
static resource_size_t pci_specified_resource_alignment(struct pci_dev *dev)
{
    int             seg, bus, slot, func, align_order, count;
    resource_size_t align = 0;
    char           *p;

    spin_lock(&resource_alignment_lock);
    p = resource_alignment_param;

    while (*p) {
        count = 0;

        if (sscanf(p, "%d%n", &align_order, &count) == 1 && p[count] == '@') {
            p += count + 1;
        } else {
            align_order = -1;
        }

        if (sscanf(p, "%x:%x:%x.%x%n", &seg, &bus, &slot, &func, &count) != 4) {
            seg = 0;

            if (sscanf(p, "%x:%x.%x%n", &bus, &slot, &func, &count) != 3) {
                /* Invalid format */
                printk(KERN_ERR "PCI: Can't parse resource_alignment parameter: %s\n", p);
                break;
            }
        }

        p += count;

        if (seg == pci_domain_nr(dev->bus) && bus == dev->bus->number && slot == PCI_SLOT(dev->devfn) && func == PCI_FUNC(dev->devfn)) {
            if (align_order == -1) {
                align = PAGE_SIZE;
            } else {
                align = 1 << align_order;
            }

            /* Found */
            break;
        }

        if (*p != ';' && *p != ',') {
            /* End of param or invalid format */
            break;
        }

        p++;
    }

    spin_unlock(&resource_alignment_lock);
    return align;
}

/**
 * @brief 按启动参数要求为设备重新分配对齐的内存资源
 *
 * @details 对匹配 @c pci=resource_alignment= 参数的设备关闭内存解码，
 *          把小于对齐要求的资源尺寸向上取整并标记为未分配，以便随后
 *          由资源分配器重新分配；若设备是 PCI 桥，还一并清空其桥窗口。
 *
 * @param[in] dev 目标 PCI 设备
 */
void pci_reassigndev_resource_alignment(struct pci_dev *dev)
{
    int              i;
    struct resource *r;
    resource_size_t  align, size;
    uint16_t         command;

    /* check if specified PCI is target device to reassign */
    align = pci_specified_resource_alignment(dev);

    if (!align) {
        return;
    }

    if (dev->hdr_type == PCI_HEADER_TYPE_NORMAL && (dev->class >> 8) == PCI_CLASS_BRIDGE_HOST) {
        dev_warn(&dev->dev, "Can't reassign resources to host bridge.\n");
        return;
    }

    dev_info(&dev->dev, "Disabling memory decoding and releasing memory resources.\n");
    pci_read_config_word(dev, PCI_COMMAND, &command);
    command &= ~PCI_COMMAND_MEMORY;
    pci_write_config_word(dev, PCI_COMMAND, command);

    for (i = 0; i < PCI_BRIDGE_RESOURCES; i++) {
        r = &dev->resource[i];

        if (!(r->flags & IORESOURCE_MEM)) {
            continue;
        }

        size = resource_size(r);

        if (size < align) {
            size = align;
            dev_info(&dev->dev, "Rounding up size of resource #%d to %#llx.\n", i, (uint64_t)size);
        }

        r->flags |= IORESOURCE_UNSET;
        r->end   = size - 1;
        r->start = 0;
    }

    /* Need to disable bridge's resource window,
     * to enable the kernel to reassign new resource
     * window later on.
     */
    if (dev->hdr_type == PCI_HEADER_TYPE_BRIDGE && (dev->class >> 8) == PCI_CLASS_BRIDGE_PCI) {
        for (i = PCI_BRIDGE_RESOURCES; i < PCI_NUM_RESOURCES; i++) {
            r = &dev->resource[i];

            if (!(r->flags & IORESOURCE_MEM)) {
                continue;
            }

            r->flags |= IORESOURCE_UNSET;
            r->end   = resource_size(r) - 1;
            r->start = 0;
        }

        pci_disable_bridge_window(dev);
    }
}

#ifdef CONFIG_PCI_DOMAINS
/**
 * @brief 保存用户指定的资源对齐参数
 *
 * @details 长度超过缓冲区容量时截断，加锁写入全局参数字符串并补零。
 *
 * @param[in] buf 参数文本
 * @param[in] count 文本长度
 *
 * @return 实际接受的字符数
 */

static ssize_t pci_set_resource_alignment_param(const char *buf, size_t count)
{
    if (count > RESOURCE_ALIGNMENT_PARAM_SIZE - 1) {
        count = RESOURCE_ALIGNMENT_PARAM_SIZE - 1;
    }

    spin_lock(&resource_alignment_lock);
    strncpy(resource_alignment_param, buf, count);
    resource_alignment_param[count] = '\0';
    spin_unlock(&resource_alignment_lock);
    return count;
}

/**
 * @brief 关闭 PCI 域支持
 *
 * @details 清除全局域支持标志，供启动参数解析使用。
 */

static void pci_no_domains(void)
{
    pci_domains_supported = 0;
}

static atomic_t __domain_nr = ATOMIC_INIT(-1);

/**
 * @brief 分配一个新的 PCI 域号
 *
 * @details 对全局原子计数自增并返回，计数初值为 -1，因此首个域号为 0。
 *
 * @return 新分配的域号
 */

int pci_get_new_domain_nr(void)
{
    return atomic_inc_return(&__domain_nr);
}
#endif

/**
 * @brief 判断架构是否可访问 PCI 扩展配置空间（默认实现）
 *
 * @details 默认返回可访问，架构可提供强符号覆盖。
 *
 * @return 可访问返回 1，否则返回 0
 */
int __weak pci_ext_cfg_avail(void)
{
    return 1;
}

/**
 * @brief 修正 CardBus 桥的默认弱符号实现
 *
 * @details 默认不做任何修正；需要平台特殊处理时由架构代码提供强符号覆盖。
 *
 * @param[in] bus 待处理的 PCI 总线，未使用
 */
void __weak pci_fixup_cardbus(struct pci_bus *bus) {}

EXPORT_SYMBOL(pci_fixup_cardbus);

#if 0
/**
 * @brief 解析 @c pci= 内核启动参数
 *
 * @details 按逗号拆分参数，逐项识别 MSI、AER、资源重分配、域、ARI、
 *          CardBus 窗口尺寸、资源对齐、ECRC、热插拔尺寸、PCIe 总线
 *          调优模式与全扫描等开关，无法识别的选项打印错误。
 *
 * @param[in] str 启动参数字符串
 *
 * @return 恒返回 0
 *
 * @note 该函数目前位于 @c \#if 0 区块中，未参与编译。
 */

static int __init pci_setup(char *str)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (str) {
        char *k = strchr(str, ',');

        if (k)
            *k++ = 0;

        if (*str && (str = pcibios_setup(str)) && *str) {
            if (!strcmp(str, "nomsi")) {
                pci_no_msi();
            } else if (!strcmp(str, "noaer")) {
                pci_no_aer();
            } else if (!strncmp(str, "realloc=", 8)) {
                pci_realloc_get_opt(str + 8);
            } else if (!strncmp(str, "realloc", 7)) {
                pci_realloc_get_opt("on");
            } else if (!strcmp(str, "nodomains")) {
                pci_no_domains();
            } else if (!strncmp(str, "noari", 5)) {
                pcie_ari_disabled = true;
            } else if (!strncmp(str, "cbiosize=", 9)) {
                pci_cardbus_io_size = memparse(str + 9, &str);
            } else if (!strncmp(str, "cbmemsize=", 10)) {
                pci_cardbus_mem_size = memparse(str + 10, &str);
            } else if (!strncmp(str, "resource_alignment=", 19)) {
                pci_set_resource_alignment_param(str + 19,
                                                 strlen(str + 19));
            } else if (!strncmp(str, "ecrc=", 5)) {
                pcie_ecrc_get_policy(str + 5);
            } else if (!strncmp(str, "hpiosize=", 9)) {
                pci_hotplug_io_size = memparse(str + 9, &str);
            } else if (!strncmp(str, "hpmemsize=", 10)) {
                pci_hotplug_mem_size = memparse(str + 10, &str);
            } else if (!strncmp(str, "pcie_bus_tune_off", 17)) {
                pcie_bus_config = PCIE_BUS_TUNE_OFF;
            } else if (!strncmp(str, "pcie_bus_safe", 13)) {
                pcie_bus_config = PCIE_BUS_SAFE;
            } else if (!strncmp(str, "pcie_bus_perf", 13)) {
                pcie_bus_config = PCIE_BUS_PERFORMANCE;
            } else if (!strncmp(str, "pcie_bus_peer2peer", 18)) {
                pcie_bus_config = PCIE_BUS_PEER2PEER;
            } else if (!strncmp(str, "pcie_scan_all", 13)) {
                pci_add_flags(PCI_SCAN_ALL_PCIE_DEVS);
            } else {
                printk(KERN_ERR "PCI: Unknown option `%s'\n",
                       str);
            }
        }

        str = k;
    }

    return 0;
}
vmm_early_param("pci", pci_setup);
#endif
