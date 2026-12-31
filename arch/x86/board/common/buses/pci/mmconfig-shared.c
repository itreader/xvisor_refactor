/**
 * mmconfig-shared.c - Low-level direct PCI config space access via
 *                     MMCONFIG - common code between i386 and x86-64.
 *
 * This code does:
 * - known chipset handling
 * - ACPI decoding and validation
 *
 * Per-architecture code takes care of the mappings and accesses
 * themselves.
 *
 * @file mmconfig-shared.c
 * @brief MMCONFIG 直连 PCI 配置空间访问的平台无关公共代码
 *
 * @details 维护全局 MMCONFIG 区域链表 pci_mmcfg_list，负责区域的分配、
 *          排序插入、查找与释放；先按已知芯片组表（Intel E7520、Intel 945、
 *          AMD Family 10h、nVidia MCP55）探测北桥的 MMCONFIG 支持，探测
 *          失败时解析 ACPI MCFG 表登记区域；再通过 ACPI 主板资源或 E820
 *          映射校验各地址区间确已被保留，未通过的区域全部丢弃。
 *          同时提供 MMCONFIG 早期/晚期初始化入口，以及供主机桥热插拔使用的
 *          pci_mmconfig_insert / pci_mmconfig_delete；真正的地址映射与读写
 *          访问由 mmconfig_32.c、mmconfig_64.c 等架构相关文件实现。
 *
 * 本文件为 Linux 内核 PCI 框架（arch/x86/pci/mmconfig-shared.c）的派生作品。
 */

#include <asm/acpi.h>
#include <asm/e820.h>
#include <asm/pci_x86.h>
#include <linux/bitmap.h>
#include <linux/dmi.h>
#include <linux/init.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/rculist.h>
#include <linux/sfi_acpi.h>
#include <linux/slab.h>

/** @brief 打印 MMCONFIG 相关信息时统一使用的日志前缀 */
#define PREFIX "PCI: "

/**
 * @name MMCONFIG 全局状态与锁
 * @{
 */
/* Indicate if the mmcfg resources have been placed into the resource table. */
/** @brief MMCONFIG 区域资源是否已挂入 iomem 资源树（即系统已进入运行状态） */
static bool pci_mmcfg_running_state;
/** @brief 架构层 MMCONFIG 映射初始化是否失败，失败后不再接受新增区域 */
static bool pci_mmcfg_arch_init_failed;
/** @brief 保护 pci_mmcfg_list 链表与区域增删操作的全局互斥锁 */
static DEFINE_MUTEX(pci_mmcfg_lock);
/** @} */

/** @brief 全局 MMCONFIG 区域链表头，各区域按段号与起始总线号升序串联 */
LIST_HEAD(pci_mmcfg_list);

/**
 * @brief 移除并释放一个 MMCONFIG 区域
 *
 * @param[in] cfg 待移除的 MMCONFIG 区域指针
 *
 * @note 若其资源已挂入资源树则先释放资源，随后将其摘出 pci_mmcfg_list
 *       链表并释放区域结构本身
 */
static void __init pci_mmconfig_remove(struct pci_mmcfg_region *cfg)
{
    if (cfg->res.parent) {
        release_resource(&cfg->res);
    }

    list_del(&cfg->list);
    kfree(cfg);
}

/**
 * @brief 释放全部已登记的 MMCONFIG 区域
 *
 * @note 先释放架构层的 MMCONFIG 映射，再遍历 pci_mmcfg_list 逐个移除区域
 */
static void __init free_all_mmcfg(void)
{
    struct pci_mmcfg_region *cfg, *tmp;

    pci_mmcfg_arch_free();
    list_for_each_entry_safe(cfg, tmp, &pci_mmcfg_list, list) pci_mmconfig_remove(cfg);
}

/**
 * @brief 将 MMCONFIG 区域按序插入全局链表
 *
 * @param[in] new 待插入的 MMCONFIG 区域指针
 *
 * @note 链表按 PCI 段号和起始总线号升序排列；使用 RCU 版本的插入接口，
 *       调用者需持有 pci_mmcfg_lock
 */
static void list_add_sorted(struct pci_mmcfg_region *new)
{
    struct pci_mmcfg_region *cfg;

    /* keep list sorted by segment and starting bus number */
    list_for_each_entry_rcu(cfg, &pci_mmcfg_list, list)
    {
        if (cfg->segment > new->segment || (cfg->segment == new->segment && cfg->start_bus >= new->start_bus)) {
            list_add_tail_rcu(&new->list, &cfg->list);
            return;
        }
    }
    list_add_tail_rcu(&new->list, &pci_mmcfg_list);
}

/**
 * @brief 分配并初始化一个 MMCONFIG 区域描述结构
 *
 * @param[in] segment PCI 段号
 * @param[in] start   起始总线号
 * @param[in] end     结束总线号
 * @param[in] addr    MMCONFIG 区域物理基地址
 *
 * @return 成功返回新建的 MMCONFIG 区域指针，地址为 0 或内存不足返回 NULL
 *
 * @note 仅填充区域及其 resource 成员（资源名形如
 *       "PCI MMCONFIG %04x [bus %02x-%02x]"），不将其加入链表也不做映射
 */
static struct pci_mmcfg_region *pci_mmconfig_alloc(int segment, int start, int end, uint64_t addr)
{
    struct pci_mmcfg_region *new;
    struct resource *res;

    if (addr == 0) {
        return NULL;
    }

    new = kzalloc(sizeof(*new), GFP_KERNEL);

    if (!new) {
        return NULL;
    }

    new->address   = addr;
    new->segment   = segment;
    new->start_bus = start;
    new->end_bus   = end;

    res            = &new->res;
    res->start     = addr + PCI_MMCFG_BUS_OFFSET(start);
    res->end       = addr + PCI_MMCFG_BUS_OFFSET(end + 1) - 1;
    res->flags     = IORESOURCE_MEM | IORESOURCE_BUSY;
    snprintf(new->name, PCI_MMCFG_RESOURCE_NAME_LEN, "PCI MMCONFIG %04x [bus %02x-%02x]", segment, start, end);
    res->name = new->name;

    return new;
}

/**
 * @brief 分配一个 MMCONFIG 区域并加入全局链表
 *
 * @param[in] segment PCI 段号
 * @param[in] start   起始总线号
 * @param[in] end     结束总线号
 * @param[in] addr    MMCONFIG 区域物理基地址
 *
 * @return 成功返回新建的 MMCONFIG 区域指针，分配失败返回 NULL
 *
 * @note 成功时在持有 pci_mmcfg_lock 的情况下按序插入链表并打印区域信息
 */
static struct pci_mmcfg_region *__init pci_mmconfig_add(int segment, int start, int end, uint64_t addr)
{
    struct pci_mmcfg_region *new;

    new = pci_mmconfig_alloc(segment, start, end, addr);

    if (new) {
        mutex_lock(&pci_mmcfg_lock);
        list_add_sorted(new);
        mutex_unlock(&pci_mmcfg_lock);

        pr_info(
            PREFIX "MMCONFIG for domain %04x [bus %02x-%02x] at %pR "
                   "(base %#lx)\n",
            segment, start, end, &new->res, (uint64_t)addr);
    }

    return new;
}

/**
 * @brief 查找覆盖指定段和总线号的 MMCONFIG 区域
 *
 * @param[in] segment 待匹配的 PCI 段号
 * @param[in] bus     待匹配的总线号
 *
 * @return 命中返回该 MMCONFIG 区域指针，未找到返回 NULL
 *
 * @note 以 RCU 方式遍历 pci_mmcfg_list，链表由 list_add_sorted 按段号和
 *       起始总线号排序；调用方需保证查找期间区域不会被并发释放
 */
struct pci_mmcfg_region *pci_mmconfig_lookup(int segment, int bus)
{
    struct pci_mmcfg_region *cfg;

    list_for_each_entry_rcu(cfg, &pci_mmcfg_list, list) if (cfg->segment == segment && cfg->start_bus <= bus && bus <= cfg->end_bus) return cfg;

    return NULL;
}

/**
 * @brief 探测 Intel E7520 芯片组的 MMCONFIG 区域
 *
 * @note 读取 PCI 配置空间偏移 0xce 的窗口寄存器，高 4 位有效且非全 0/全 F
 *       时，以 win << 16 作为物理基地址登记覆盖总线 0-255 的区域
 *
 * @return 成功返回芯片组名称字符串，未启用或区域登记失败返回 NULL
 */
static const char *__init pci_mmcfg_e7520(void)
{
    uint32_t win;
    raw_pci_ops->read(0, 0, PCI_DEVFN(0, 0), 0xce, 2, &win);

    win = win & 0xf000;

    if (win == 0x0000 || win == 0xf000) {
        return NULL;
    }

    if (pci_mmconfig_add(0, 0, 255, win << 16) == NULL) {
        return NULL;
    }

    return "Intel Corporation E7520 Memory Controller Hub";
}

/**
 * @brief 探测 Intel 945 系列芯片组的 PCIEXBAR MMCONFIG 区域
 *
 * @note 读取配置空间偏移 0x48 的 PCIEXBAR 寄存器：位 0 为使能位，
 *       位 1-2 表示区域大小（256M/128M/64M，其它值无效）。受勘误 2 影响，
 *       基地址必须 256MB 对齐且不能落在 APIC 及其相邻寄存器所在的
 *       0xf0000000 之上地址
 *
 * @return 成功返回芯片组名称字符串，未启用、编码非法或登记失败返回 NULL
 */
static const char *__init pci_mmcfg_intel_945(void)
{
    uint32_t pciexbar, mask = 0, len = 0;

    raw_pci_ops->read(0, 0, PCI_DEVFN(0, 0), 0x48, 4, &pciexbar);

    /* Enable bit */
    if (!(pciexbar & 1)) {
        return NULL;
    }

    /* Size bits */
    switch ((pciexbar >> 1) & 3) {
        case 0:
            mask = 0xf0000000U;
            len  = 0x10000000U;
            break;

        case 1:
            mask = 0xf8000000U;
            len  = 0x08000000U;
            break;

        case 2:
            mask = 0xfc000000U;
            len  = 0x04000000U;
            break;

        default:
            return NULL;
    }

    /* Errata #2, things break when not aligned on a 256Mb boundary */
    /* Can only happen in 64M/128M mode */

    if ((pciexbar & mask) & 0x0fffffffU) {
        return NULL;
    }

    /* Don't hit the APIC registers and their friends */
    if ((pciexbar & mask) >= 0xf0000000U) {
        return NULL;
    }

    if (pci_mmconfig_add(0, 0, (len >> 20) - 1, pciexbar & mask) == NULL) {
        return NULL;
    }

    return "Intel Corporation 945G/GZ/P/PL Express Memory Controller Hub";
}

/**
 * @brief 探测 AMD Family 10h 北桥的 MMIO 配置空间区域
 *
 * @note 需 pci_probe 置位 PCI_CHECK_ENABLE_AMD_MMCONF。从
 *       MSR_FAM10H_MMIO_CONF_BASE 读出基地址与总线范围位数，总线位数超过
 *       8 位的部分折算为段数，逐个段以 base + (1 << 28) * i 登记区域；
 *       任一段登记失败即回滚全部区域
 *
 * @return 成功返回北桥名称字符串，未启用、MSR 读取失败或登记失败返回 NULL
 */
static const char *__init pci_mmcfg_amd_fam10h(void)
{
    uint32_t low, high, address;
    uint64_t base, msr;
    int      i;
    unsigned segnbits = 0, busnbits, end_bus;

    if (!(pci_probe & PCI_CHECK_ENABLE_AMD_MMCONF)) {
        return NULL;
    }

    address = MSR_FAM10H_MMIO_CONF_BASE;

    if (rdmsr_safe(address, &low, &high)) {
        return NULL;
    }

    msr = high;
    msr <<= 32;
    msr |= low;

    /* mmconfig is not enable */
    if (!(msr & FAM10H_MMIO_CONF_ENABLE)) {
        return NULL;
    }

    base     = msr & (FAM10H_MMIO_CONF_BASE_MASK << FAM10H_MMIO_CONF_BASE_SHIFT);

    busnbits = (msr >> FAM10H_MMIO_CONF_BUSRANGE_SHIFT) & FAM10H_MMIO_CONF_BUSRANGE_MASK;

    /*
     * only handle bus 0 ?
     * need to skip it
     */
    if (!busnbits) {
        return NULL;
    }

    if (busnbits > 8) {
        segnbits = busnbits - 8;
        busnbits = 8;
    }

    end_bus = (1 << busnbits) - 1;

    for (i = 0; i < (1 << segnbits); i++) {
        if (pci_mmconfig_add(i, 0, end_bus, base + (1 << 28) * i) == NULL) {
            free_all_mmcfg();
            return NULL;
        }
    }

    return "AMD Family 10h NB";
}

static bool __initdata mcp55_checked;

/**
 * @brief 探测 nVidia MCP55 芯片组的扩展配置空间区域
 *
 * @note 仅在 ACPI 被禁用、pci_mmcfg_list 为空（即未被 AMD Family 10h
 *       探测占用）且本函数尚未检查过时执行。扫描全部 256 条总线，匹配
 *       NVIDIA 厂商、设备号 0x0369 的北桥，读取配置空间偏移 0x90 的寄存器：
 *       位 31 为使能位，位 28-29 给出区域大小索引，由此还原起始/结束总线号
 *       与可能超过 4GB 的物理基地址
 *
 * @return 至少登记成功一个区域时返回芯片组名称字符串，否则返回 NULL
 */
static const char *__init pci_mmcfg_nvidia_mcp55(void)
{
    int bus;
    int mcp55_mmconf_found                                                  = 0;

    static const uint32_t extcfg_regnum      __initconst                    = 0x90;
    static const uint32_t extcfg_regsize     __initconst                    = 4;
    static const uint32_t extcfg_enable_mask __initconst                    = 1 << 31;
    static const uint32_t extcfg_start_mask  __initconst                    = 0xff << 16;
    static const int extcfg_start_shift      __initconst                    = 16;
    static const uint32_t extcfg_size_mask   __initconst                    = 0x3 << 28;
    static const int extcfg_size_shift       __initconst                    = 28;
    static const int                         extcfg_sizebus[] __initconst   = {0x100, 0x80, 0x40, 0x20};
    static const uint32_t                    extcfg_base_mask[] __initconst = {0x7ff8, 0x7ffc, 0x7ffe, 0x7fff};
    static const int extcfg_base_lshift      __initconst                    = 25;

    /*
     * do check if amd fam10h already took over
     */
    if (!acpi_disabled || !list_empty(&pci_mmcfg_list) || mcp55_checked) {
        return NULL;
    }

    mcp55_checked = true;

    for (bus = 0; bus < 256; bus++) {
        uint64_t base;
        uint32_t l, extcfg;
        uint16_t vendor, device;
        int      start, size_index, end;

        raw_pci_ops->read(0, bus, PCI_DEVFN(0, 0), 0, 4, &l);
        vendor = l & 0xffff;
        device = (l >> 16) & 0xffff;

        if (PCI_VENDOR_ID_NVIDIA != vendor || 0x0369 != device) {
            continue;
        }

        raw_pci_ops->read(0, bus, PCI_DEVFN(0, 0), extcfg_regnum, extcfg_regsize, &extcfg);

        if (!(extcfg & extcfg_enable_mask)) {
            continue;
        }

        size_index = (extcfg & extcfg_size_mask) >> extcfg_size_shift;
        base       = extcfg & extcfg_base_mask[size_index];
        /* base could > 4G */
        base <<= extcfg_base_lshift;
        start = (extcfg & extcfg_start_mask) >> extcfg_start_shift;
        end   = start + extcfg_sizebus[size_index] - 1;

        if (pci_mmconfig_add(0, start, end, base) == NULL) {
            continue;
        }

        mcp55_mmconf_found++;
    }

    if (!mcp55_mmconf_found) {
        return NULL;
    }

    return "nVidia MCP55";
}

/**
 * @brief 已知芯片组北桥的匹配与探测描述项
 *
 * @details 每一项描述一个已知支持 MMCONFIG 的北桥：先读取指定总线/设备功能号
 *          配置空间偏移 0 处的厂商 ID 与设备 ID，与 vendor、device 均匹配时
 *          调用 probe 回调登记该芯片组的 MMCONFIG 区域。
 */
struct pci_mmcfg_hostbridge_probe {
    uint32_t bus;                   /**< 北桥所在的 PCI 总线号 */
    uint32_t devfn;                 /**< 北桥的设备号与功能号组合（PCI_DEVFN 编码） */
    uint32_t vendor;                /**< 期望匹配的厂商 ID */
    uint32_t device;                /**< 期望匹配的设备 ID */
    const char *(*probe)(void);     /**< 芯片组专属探测回调，返回芯片组名称或 NULL */
};

/** @brief 已知芯片组北桥探测表，按总线/设备号及厂商、设备 ID 匹配 */
static const struct pci_mmcfg_hostbridge_probe pci_mmcfg_probes[] __initconst = {
    {0,    PCI_DEVFN(0,    0), PCI_VENDOR_ID_INTEL,  PCI_DEVICE_ID_INTEL_E7520_MCH, pci_mmcfg_e7520       },
    {0,    PCI_DEVFN(0,    0), PCI_VENDOR_ID_INTEL,  PCI_DEVICE_ID_INTEL_82945G_HB, pci_mmcfg_intel_945   },
    {0,    PCI_DEVFN(0x18, 0), PCI_VENDOR_ID_AMD,    0x1200,                        pci_mmcfg_amd_fam10h  },
    {0xff, PCI_DEVFN(0,    0), PCI_VENDOR_ID_AMD,    0x1200,                        pci_mmcfg_amd_fam10h  },
    {0,    PCI_DEVFN(0,    0), PCI_VENDOR_ID_NVIDIA, 0x0369,                        pci_mmcfg_nvidia_mcp55},
};

/**
 * @brief 修正 MMCONFIG 区域中异常的结束总线号
 *
 * @note 遍历按序排列的 pci_mmcfg_list：结束总线号小于起始总线号时将其修正为
 *       255；与后继区域重叠时把结束总线号收缩为后继区域起始总线号减 1。
 *       到达链表尾节点时跳出，避免访问链表头
 */
static void __init pci_mmcfg_check_end_bus_number(void)
{
    struct pci_mmcfg_region *cfg, *cfgx;

    /* Fixup overlaps */
    list_for_each_entry(cfg, &pci_mmcfg_list, list)
    {
        if (cfg->end_bus < cfg->start_bus) {
            cfg->end_bus = 255;
        }

        /* Don't access the list head ! */
        if (cfg->list.next == &pci_mmcfg_list) {
            break;
        }

        cfgx = list_entry(cfg->list.next, typeof(*cfg), list);

        if (cfg->end_bus >= cfgx->start_bus) {
            cfg->end_bus = cfgx->start_bus - 1;
        }
    }
}

/**
 * @brief 按已知芯片组表探测北桥的 MMCONFIG 支持
 *
 * @note raw_pci_ops 为空时无法访问配置空间，直接返回失败。
 *       探测前会先释放已有区域，逐项比对厂商 ID 与设备 ID 后调用对应的
 *       探测回调登记区域，命中则打印芯片组名称，最后修正结束总线号
 *
 * @return 探测得到至少一个 MMCONFIG 区域返回非 0，否则返回 0
 */
static int __init pci_mmcfg_check_hostbridge(void)
{
    uint32_t    l;
    uint32_t    bus, devfn;
    uint16_t    vendor, device;
    int         i;
    const char *name;

    if (!raw_pci_ops) {
        return 0;
    }

    free_all_mmcfg();

    for (i = 0; i < ARRAY_SIZE(pci_mmcfg_probes); i++) {
        bus   = pci_mmcfg_probes[i].bus;
        devfn = pci_mmcfg_probes[i].devfn;
        raw_pci_ops->read(0, bus, devfn, 0, 4, &l);
        vendor = l & 0xffff;
        device = (l >> 16) & 0xffff;

        name   = NULL;

        if (pci_mmcfg_probes[i].vendor == vendor && pci_mmcfg_probes[i].device == device) {
            name = pci_mmcfg_probes[i].probe();
        }

        if (name) {
            pr_info(PREFIX "%s with MMCONFIG support\n", name);
        }
    }

    /* some end_bus_number is crazy, fix it */
    pci_mmcfg_check_end_bus_number();

    return !list_empty(&pci_mmcfg_list);
}

/**
 * @brief 检查单个 ACPI 资源项是否完整包含 MMCONFIG 区域
 *
 * @param[in] res  待检查的 ACPI 资源项
 * @param[in] data 遍历上下文，实际指向描述 MMCONFIG 区域的 struct resource
 *
 * @return 区域被覆盖时返回 AE_CTRL_TERMINATE 以终止遍历，
 *         需要继续检查下一项时返回 AE_OK
 *
 * @note 支持 FIXED_MEMORY32、ADDRESS32、ADDRESS64 三类内存资源；
 *       覆盖条件为区域起始不小于资源起始且区域结束小于资源结束，
 *       命中时把 mcfg_res 的 flags 置 1 作为结果标志
 */
static acpi_status check_mcfg_resource(struct acpi_resource *res, void *data)
{
    struct resource               *mcfg_res = data;
    struct acpi_resource_address64 address;
    acpi_status                    status;

    if (res->type == ACPI_RESOURCE_TYPE_FIXED_MEMORY32) {
        struct acpi_resource_fixed_memory32 *fixmem32 = &res->data.fixed_memory32;

        if (!fixmem32) {
            return AE_OK;
        }

        if ((mcfg_res->start >= fixmem32->address) && (mcfg_res->end < (fixmem32->address + fixmem32->address_length))) {
            mcfg_res->flags = 1;
            return AE_CTRL_TERMINATE;
        }
    }

    if ((res->type != ACPI_RESOURCE_TYPE_ADDRESS32) && (res->type != ACPI_RESOURCE_TYPE_ADDRESS64)) {
        return AE_OK;
    }

    status = acpi_resource_to_address64(res, &address);

    if (ACPI_FAILURE(status) || (address.address_length <= 0) || (address.resource_type != ACPI_MEMORY_RANGE)) {
        return AE_OK;
    }

    if ((mcfg_res->start >= address.minimum) && (mcfg_res->end < (address.minimum + address.address_length))) {
        mcfg_res->flags = 1;
        return AE_CTRL_TERMINATE;
    }

    return AE_OK;
}

/**
 * @brief 遍历 ACPI 主板设备的 _CRS 资源以判定 MMCONFIG 区域是否被保留
 *
 * @param[in]     handle  当前 ACPI 设备句柄
 * @param         lvl     设备树遍历层级（本函数不使用）
 * @param[in,out] context 遍历上下文，实际指向描述 MMCONFIG 区域的 struct resource，
 *                         命中保留区域时其 flags 被置 1
 * @param         rv      回调输出参数（本函数不使用）
 *
 * @return 已被保留（flags 非 0）时返回 AE_CTRL_TERMINATE 停止遍历，
 *         否则返回 AE_OK 继续遍历下一个设备
 */
static acpi_status find_mboard_resource(acpi_handle handle, uint32_t lvl, void *context, void **rv)
{
    struct resource *mcfg_res = context;

    acpi_walk_resources(handle, METHOD_NAME__CRS, check_mcfg_resource, context);

    if (mcfg_res->flags) {
        return AE_CTRL_TERMINATE;
    }

    return AE_OK;
}

/**
 * @brief 依据 ACPI 主板资源判定地址区间是否已被保留
 *
 * @param[in] start     区间起始物理地址
 * @param[in] end       区间结束物理地址（不含，内部按 end - 1 处理）
 * @param     not_used  保留参数，仅为匹配 check_reserved_t 签名，函数体不使用
 *
 * @return 区间被 ACPI 保留返回非 0（flags 值），未被保留返回 0
 *
 * @note 先查 PNP0C01（系统主板）资源，未命中再查 PNP0C02（父总线保留资源）
 */
static int is_acpi_reserved(uint64_t start, uint64_t end, unsigned not_used)
{
    struct resource mcfg_res;

    mcfg_res.start = start;
    mcfg_res.end   = end - 1;
    mcfg_res.flags = 0;

    acpi_get_devices("PNP0C01", find_mboard_resource, &mcfg_res, NULL);

    if (!mcfg_res.flags) {
        acpi_get_devices("PNP0C02", find_mboard_resource, &mcfg_res, NULL);
    }

    return mcfg_res.flags;
}

/** @brief 地址区间保留性检查回调类型，返回非 0 表示 [start, end) 已被保留 */
typedef int (*check_reserved_t)(uint64_t start, uint64_t end, unsigned type);

/**
 * @brief 校验 MMCONFIG 区域是否被保留，并按实际保留大小收缩区域
 *
 * @param[in]     is_reserved 保留性检查回调，如 is_acpi_reserved、e820_all_mapped
 * @param[in,out] cfg         待校验的 MMCONFIG 区域，校验通过且大小被缩减时
 *                            其 end_bus、res.end 与名称会被同步更新
 * @param[in]     dev         报告用的设备指针，为 NULL 时改用启动期 pr_info 打印
 * @param[in]     with_e820   非 0 表示日志中的保留来源为 E820，为 0 表示
 *                            ACPI 主板资源；仅影响打印文案，判定由回调完成
 *
 * @return 区域被保留返回 1，缩小到 16MB 以下仍未被保留返回 0
 *
 * @note 从区域当前大小开始逐次折半调用回调，直到判定为已保留或大小
 *       小于 16MB（每 1MB 对应一条总线，16MB 即至少覆盖 16 条总线）
 */
static int __ref is_mmconf_reserved(check_reserved_t is_reserved, struct pci_mmcfg_region *cfg, struct device *dev, int with_e820)
{
    uint64_t addr     = cfg->res.start;
    uint64_t size     = resource_size(&cfg->res);
    uint64_t old_size = size;
    int      num_buses;
    char    *method = with_e820 ? "E820" : "ACPI motherboard resources";

    while (!is_reserved(addr, addr + size, E820_RESERVED)) {
        size >>= 1;

        if (size < (16UL << 20)) {
            break;
        }
    }

    if (size < (16UL << 20) && size != old_size) {
        return 0;
    }

    if (dev) {
        dev_info(dev, "MMCONFIG at %pR reserved in %s\n", &cfg->res, method);
    } else {
        pr_info(PREFIX "MMCONFIG at %pR reserved in %s\n", &cfg->res, method);
    }

    if (old_size != size) {
        /* update end_bus */
        cfg->end_bus = cfg->start_bus + ((size >> 20) - 1);
        num_buses    = cfg->end_bus - cfg->start_bus + 1;
        cfg->res.end = cfg->res.start + PCI_MMCFG_BUS_OFFSET(num_buses) - 1;
        snprintf(cfg->name, PCI_MMCFG_RESOURCE_NAME_LEN, "PCI MMCONFIG %04x [bus %02x-%02x]", cfg->segment, cfg->start_bus, cfg->end_bus);

        if (dev) {
            dev_info(
                dev,
                "MMCONFIG "
                "at %pR (base %#lx) (size reduced!)\n",
                &cfg->res, (uint64_t)cfg->address);
        } else {
            pr_info(
                PREFIX "MMCONFIG for %04x [bus%02x-%02x] "
                       "at %pR (base %#lx) (size reduced!)\n",
                cfg->segment, cfg->start_bus, cfg->end_bus, &cfg->res, (uint64_t)cfg->address);
        }
    }

    return 1;
}

/**
 * @brief 按启动阶段选择合适的依据校验 MMCONFIG 区域的保留性
 *
 * @param[in] dev   报告用的设备指针，为 NULL 时使用启动期日志
 * @param[in] cfg   待校验的 MMCONFIG 区域
 * @param[in] early 非 0 表示处于早期启动阶段，跳过 ACPI 主板资源检查
 *
 * @return 区域被认定可用返回非 0，明确未被保留返回 0
 *
 * @note 校验顺序为：非早期且未禁用 ACPI 时先查 ACPI 主板资源；
 *       已进入运行状态（pci_mmcfg_running_state）时直接认为可用，
 *       因为 e820_all_mapped 属于 __init 代码；否则在 raw_pci_ops
 *       可用（配置空间访问类型为 1）时改查 E820
 */
static int __ref pci_mmcfg_check_reserved(struct device *dev, struct pci_mmcfg_region *cfg, int early)
{
    if (!early && !acpi_disabled) {
        if (is_mmconf_reserved(is_acpi_reserved, cfg, dev, 0)) {
            return 1;
        }

        if (dev) {
            dev_info(
                dev,
                FW_INFO "MMCONFIG at %pR not reserved in "
                        "ACPI motherboard resources\n",
                &cfg->res);
        } else {
            pr_info(
                FW_INFO PREFIX "MMCONFIG at %pR not reserved in "
                               "ACPI motherboard resources\n",
                &cfg->res);
        }
    }

    /*
     * e820_all_mapped() is marked as __init.
     * All entries from ACPI MCFG table have been checked at boot time.
     * For MCFG information constructed from hotpluggable host bridge's
     * _CBA method, just assume it's reserved.
     */
    if (pci_mmcfg_running_state) {
        return 1;
    }

    /* Don't try to do this check unless configuration
       type 1 is available. how about type 2 ?*/
    if (raw_pci_ops) {
        return is_mmconf_reserved(e820_all_mapped, cfg, dev, 1);
    }

    return 0;
}

/**
 * @brief 丢弃未被正确保留的 MMCONFIG 区域
 *
 * @param[in] early 非 0 表示处于早期启动阶段，传递给区域保留性校验
 *
 * @note 逐个校验 pci_mmcfg_list 中的区域，只要有一个未被保留就打印
 *       "not using MMCONFIG"、释放全部区域并返回
 */
static void __init pci_mmcfg_reject_broken(int early)
{
    struct pci_mmcfg_region *cfg;

    list_for_each_entry(cfg, &pci_mmcfg_list, list)
    {
        if (pci_mmcfg_check_reserved(NULL, cfg, early) == 0) {
            pr_info(PREFIX "not using MMCONFIG\n");
            free_all_mmcfg();
            return;
        }
    }
}

/**
 * @brief 校验 ACPI MCFG 表中的单个配置区域表项
 *
 * @param[in] mcfg MCFG 表头，用于读取 OEM 厂商 ID 和表的修订版本
 * @param[in] cfg  待校验的 MCFG 区域表项
 *
 * @return 表项可用返回 0；基地址超过 4GB 且机型不被接受时返回 -EINVAL
 *
 * @note 基地址低于 4GB 直接通过；OEM ID 为 "SGI" 的机型放行；
 *       表修订版本不小于 1 且 BIOS 日期不早于 2010 年时同样放行，
 *       其余情况打印错误并拒绝该表项
 */
static int __init acpi_mcfg_check_entry(struct acpi_table_mcfg *mcfg, struct acpi_mcfg_allocation *cfg)
{
    int year;

    if (cfg->address < 0xFFFFFFFF) {
        return 0;
    }

    if (!strncmp(mcfg->header.oem_id, "SGI", 3)) {
        return 0;
    }

    if (mcfg->header.revision >= 1) {
        if (dmi_get_date(DMI_BIOS_DATE, &year, NULL, NULL) && year >= 2010) {
            return 0;
        }
    }

    pr_err(
        PREFIX "MCFG region for %04x [bus %02x-%02x] at %#llx "
               "is above 4GB, ignored\n",
        cfg->pci_segment, cfg->start_bus_number, cfg->end_bus_number, cfg->address);
    return -EINVAL;
}

/**
 * @brief 解析 ACPI MCFG 表并登记其中的全部 MMCONFIG 区域
 *
 * @param[in] header ACPI 表头，实际指向 MCFG 表；为 NULL 时直接失败
 *
 * @return 全部表项登记成功返回 0；参数无效返回 -EINVAL；
 *         无有效表项或某表项校验失败返回 -ENODEV；内存不足返回 -ENOMEM
 *
 * @note 先释放已有区域，再由表长度推算区域表项个数，逐项校验并调用
 *       pci_mmconfig_add 登记；任一步失败都会回滚已登记的全部区域
 */
static int __init pci_parse_mcfg(struct acpi_table_header *header)
{
    struct acpi_table_mcfg      *mcfg;
    struct acpi_mcfg_allocation *cfg_table, *cfg;
    uint64_t                     i;
    int                          entries;

    if (!header) {
        return -EINVAL;
    }

    mcfg = (struct acpi_table_mcfg *)header;

    /* how many config structures do we have */
    free_all_mmcfg();
    entries = 0;
    i       = header->length - sizeof(struct acpi_table_mcfg);

    while (i >= sizeof(struct acpi_mcfg_allocation)) {
        entries++;
        i -= sizeof(struct acpi_mcfg_allocation);
    }

    if (entries == 0) {
        pr_err(PREFIX "MMCONFIG has no entries\n");
        return -ENODEV;
    }

    cfg_table = (struct acpi_mcfg_allocation *)&mcfg[1];

    for (i = 0; i < entries; i++) {
        cfg = &cfg_table[i];

        if (acpi_mcfg_check_entry(mcfg, cfg)) {
            free_all_mmcfg();
            return -ENODEV;
        }

        if (pci_mmconfig_add(cfg->pci_segment, cfg->start_bus_number, cfg->end_bus_number, cfg->address) == NULL) {
            pr_warn(PREFIX "no memory for MCFG entries\n");
            free_all_mmcfg();
            return -ENOMEM;
        }
    }

    return 0;
}

/**
 * @brief 完成 MMCONFIG 的公共初始化流程
 *
 * @param[in] early 非 0 表示处于早期启动阶段，传递给区域保留性校验
 *
 * @note 丢弃未被保留的区域后，若链表为空则不做任何事；pcibios_last_bus
 *       尚未确定时，取段号为 0 的区域的结束总线号作为 PCI 最后总线号；
 *       架构层映射失败时释放全部区域并置位 pci_mmcfg_arch_init_failed，
 *       成功时把 pci_probe 的探测方式改为 PCI_PROBE_MMCONF
 */
static void __init __pci_mmcfg_init(int early)
{
    pci_mmcfg_reject_broken(early);

    if (list_empty(&pci_mmcfg_list)) {
        return;
    }

    if (pcibios_last_bus < 0) {
        const struct pci_mmcfg_region *cfg;

        list_for_each_entry(cfg, &pci_mmcfg_list, list)
        {
            if (cfg->segment) {
                break;
            }

            pcibios_last_bus = cfg->end_bus;
        }
    }

    if (pci_mmcfg_arch_init()) {
        pci_probe = (pci_probe & ~PCI_PROBE_MASK) | PCI_PROBE_MMCONF;
    } else {
        free_all_mmcfg();
        pci_mmcfg_arch_init_failed = true;
    }
}

/** @brief 标记是否已通过已知芯片组探测到北桥，供晚期初始化判断是否重复解析 */
static int __initdata known_bridge;

/**
 * @brief MMCONFIG 早期初始化入口
 *
 * @note pci_probe 未置位 PCI_PROBE_MMCONF 时不做任何事。优先按已知芯片组
 *       表探测北桥，命中则记录 known_bridge；探测不到再解析 ACPI MCFG 表。
 *       两条路径最后都以早期标志（early 为 1）执行公共初始化流程
 */
void __init pci_mmcfg_early_init(void)
{
    if (pci_probe & PCI_PROBE_MMCONF) {
        if (pci_mmcfg_check_hostbridge()) {
            known_bridge = 1;
        } else {
            acpi_sfi_table_parse(ACPI_SIG_MCFG, pci_parse_mcfg);
        }

        __pci_mmcfg_init(1);
    }
}

/**
 * @brief MMCONFIG 晚期初始化入口
 *
 * @note MMCONFIG 被禁用或早期阶段已识别出已知北桥时直接返回；
 *       仅当 pci_probe 在 PCI_PROBE_MASK 内还置有非 MMCONF 的其它探测方式
 *       （说明尚未启用 MMCONFIG）时，重新解析 ACPI MCFG 表并以
 *       非早期标志（early 为 0）执行公共初始化流程
 */
void __init pci_mmcfg_late_init(void)
{
    /* MMCONFIG disabled */
    if ((pci_probe & PCI_PROBE_MMCONF) == 0) {
        return;
    }

    if (known_bridge) {
        return;
    }

    /* MMCONFIG hasn't been enabled yet, try again */
    if (pci_probe & PCI_PROBE_MASK & ~PCI_PROBE_MMCONF) {
        acpi_sfi_table_parse(ACPI_SIG_MCFG, pci_parse_mcfg);
        __pci_mmcfg_init(0);
    }
}

/**
 * @brief 晚期把 MMCONFIG 区域插入 iomem 资源树
 *
 * @return 未启用 MMCONFIG 因而跳过插入时返回 1，完成插入处理返回 0
 *
 * @note 执行即把 pci_mmcfg_running_state 置位，之后的保留性校验将直接
 *       认为区域可用；仅对尚未挂接父资源（res.parent 为空）的区域调用
 *       insert_resource
 */
static int __init pci_mmcfg_late_insert_resources(void)
{
    struct pci_mmcfg_region *cfg;

    pci_mmcfg_running_state = true;

    /* If we are not using MMCONFIG, don't insert the resources. */
    if ((pci_probe & PCI_PROBE_MMCONF) == 0) {
        return 1;
    }

    /*
     * 尝试把 MMCONFIG 区域插入 iomem 资源树。注意区域资源的 flags 在
     * pci_mmconfig_alloc 中已固定带有 IORESOURCE_BUSY，因此这里只插入
     * 尚未挂接父资源的区域，避免与已经登记的资源重复插入。
     */

    list_for_each_entry(cfg, &pci_mmcfg_list, list) if (!cfg->res.parent) insert_resource(&iomem_resource, &cfg->res);

    return 0;
}

/*
 * 在 PCI 初始化之后再插入 MMCONFIG 资源，以便容纳那些申报尺寸偏大、
 * 实际与其它系统资源冲突的错误 MCFG 表。
 */
late_initcall(pci_mmcfg_late_insert_resources);

/**
 * @brief 为热插拔主机桥新增 MMCONFIG 区域信息
 *
 * @param[in] dev   报告使用该区域信息的目标设备
 * @param[in] seg   PCI 段号
 * @param[in] start 起始总线号
 * @param[in] end   结束总线号
 * @param[in] addr  MMCONFIG 区域物理基地址
 *
 * @return 成功登记并映射返回 0；未启用 MMCONFIG 或架构层初始化失败返回
 *         -ENODEV；总线号区间非法或基地址为 0 返回 -EINVAL；
 *         该段已有覆盖起始总线的区域返回 -EEXIST；内存不足返回 -ENOMEM；
 *         区域未通过保留性校验、资源冲突或映射失败返回 -EBUSY
 *
 * @note 全程持有 pci_mmcfg_lock。登记前复用 pci_mmconfig_alloc 构造区域，
 *       依次做保留性校验、（运行状态下）插入 iomem 资源树、架构层映射，
 *       任一环节失败都释放区域并保持链表不变
 */
int pci_mmconfig_insert(struct device *dev, uint16_t seg, uint8_t start, uint8_t end, phys_addr_t addr)
{
    int                      rc;
    struct resource         *tmp = NULL;
    struct pci_mmcfg_region *cfg;

    if (!(pci_probe & PCI_PROBE_MMCONF) || pci_mmcfg_arch_init_failed) {
        return -ENODEV;
    }

    if (start > end) {
        return -EINVAL;
    }

    mutex_lock(&pci_mmcfg_lock);
    cfg = pci_mmconfig_lookup(seg, start);

    if (cfg) {
        if (cfg->end_bus < end) {
            dev_info(
                dev,
                FW_INFO "MMCONFIG for "
                        "domain %04x [bus %02x-%02x] "
                        "only partially covers this bridge\n",
                cfg->segment, cfg->start_bus, cfg->end_bus);
        }

        mutex_unlock(&pci_mmcfg_lock);
        return -EEXIST;
    }

    if (!addr) {
        mutex_unlock(&pci_mmcfg_lock);
        return -EINVAL;
    }

    rc  = -EBUSY;
    cfg = pci_mmconfig_alloc(seg, start, end, addr);

    if (cfg == NULL) {
        dev_warn(dev, "fail to add MMCONFIG (out of memory)\n");
        rc = -ENOMEM;
    } else if (!pci_mmcfg_check_reserved(dev, cfg, 0)) {
        dev_warn(dev, FW_BUG "MMCONFIG %pR isn't reserved\n", &cfg->res);
    } else {
        /* Insert resource if it's not in boot stage */
        if (pci_mmcfg_running_state) {
            tmp = insert_resource_conflict(&iomem_resource, &cfg->res);
        }

        if (tmp) {
            dev_warn(
                dev,
                "MMCONFIG %pR conflicts with "
                "%s %pR\n",
                &cfg->res, tmp->name, tmp);
        } else if (pci_mmcfg_arch_map(cfg)) {
            dev_warn(dev, "fail to map MMCONFIG %pR.\n", &cfg->res);
        } else {
            list_add_sorted(cfg);
            dev_info(dev, "MMCONFIG at %pR (base %#lx)\n", &cfg->res, (uint64_t)addr);
            cfg = NULL;
            rc  = 0;
        }
    }

    if (cfg) {
        if (cfg->res.parent) {
            release_resource(&cfg->res);
        }

        kfree(cfg);
    }

    mutex_unlock(&pci_mmcfg_lock);

    return rc;
}

/**
 * @brief 删除主机桥对应的 MMCONFIG 区域信息
 *
 * @param[in] seg   PCI 段号
 * @param[in] start 起始总线号
 * @param[in] end   结束总线号
 *
 * @return 找到并删除匹配区域返回 0，未找到完全匹配的区域返回 -ENOENT
 *
 * @note 全程持有 pci_mmcfg_lock。命中时先以 RCU 方式摘出链表并
 *       synchronize_rcu 等待既有读者结束，再解除架构层映射、
 *       释放已挂接的资源并释放区域结构
 */
int pci_mmconfig_delete(uint16_t seg, uint8_t start, uint8_t end)
{
    struct pci_mmcfg_region *cfg;

    mutex_lock(&pci_mmcfg_lock);

    list_for_each_entry_rcu(cfg, &pci_mmcfg_list, list) if (cfg->segment == seg && cfg->start_bus == start && cfg->end_bus == end)
    {
        list_del_rcu(&cfg->list);
        synchronize_rcu();
        pci_mmcfg_arch_unmap(cfg);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cfg->res.parent) {
            release_resource(&cfg->res);
        }

        mutex_unlock(&pci_mmcfg_lock);
        kfree(cfg);
        return 0;
    }

    mutex_unlock(&pci_mmcfg_lock);

    return -ENOENT;
}
