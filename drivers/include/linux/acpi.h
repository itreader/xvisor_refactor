/**
 * @file drivers/include/linux/acpi.h
 * @brief 中文简要说明
 */
/*
 * acpi.h - ACPI Interface
 *
 * Copyright (C) 2001 Paul Diefenbaugh <paul.s.diefenbaugh@intel.com>
 *
 * ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 * ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
 */


/**
 * @file acpi.h
 * @brief Linux ACPI 接口的 Xvisor 兼容层头文件
 *
 * Xvisor 不支持 ACPI：没有 ACPI 表解析，也没有 AML 解释与执行环境。因此 Linux 的原始
 * 声明与内联实现整体放在恒假预处理分支里，只作对照存档、不参与编译；驱动真正看到的是
 * CONFIG_ACPI 未定义一侧的退化桩。
 *
 * 这些退化桩不转接到任何 ACPI 实现，全部只做一件事：按固定值返回。具体表现为
 * 表解析恒返回 -ENODEV、启动与检查类接口恒返回 0（表示成功但实际什么都没做）、
 * 设备匹配恒不命中（返回 NULL 或 false）、伴生对象宏恒展开为空指针、电源管理回调
 * 恒返回 0。唯一的"非纯返回"路径是打印族宏，它们折叠到空函数 acpi_handle_printk，
 * 展开后不产生任何输出。
 *
 * 结论：本文件只为让 Linux 驱动源码通过编译而存在，任何调用方都不应依赖其 Linux 语义。
 */
#ifndef _LINUX_ACPI_H
#define _LINUX_ACPI_H

#include <linux/device.h>
#include <linux/errno.h>
#include <linux/ioport.h> /* for struct resource */

#ifndef _LINUX
#define _LINUX
#endif
#include <acpi/acpi.h>

#if 0 /* FIXME: CONFIG_ACPI */

#include <linux/dynamic_debug.h>
#include <linux/list.h>
#include <linux/mod_devicetable.h>

#include <acpi/acpi_bus.h>
#include <acpi/acpi_drivers.h>
#include <acpi/acpi_io.h>
#include <acpi/acpi_numa.h>
#include <asm/acpi.h>


/**
 * @brief 取 ACPI 设备对象内部句柄（对照存档实现，本层不编译）
 *
 * 位于恒假预处理分支内，Xvisor 永不编译到此实现，仅作 Linux 原形参考。
 * 原语义：adev 非空时返回其 handle 成员，否则返回 NULL，不访问任何 ACPI 对象。
 *
 * @param[in] adev ACPI 设备对象指针
 *
 * @return 该设备的 ACPI 句柄；adev 为空时返回 NULL
 */
static inline acpi_handle acpi_device_handle(struct acpi_device *adev)
{
    return adev ? adev->handle : NULL;
}

#define ACPI_COMPANION(dev)           ((dev)->acpi_node.companion)
#define ACPI_COMPANION_SET(dev, adev) ACPI_COMPANION(dev) = (adev)
#define ACPI_HANDLE(dev)              acpi_device_handle(ACPI_COMPANION(dev))


/**
 * @brief 为普通设备预置 ACPI 伴生对象（对照存档实现，本层不编译）
 *
 * 位于恒假预处理分支内。原语义是把 acpi_find_child_device 在父设备下按地址找到的子对象
 * 写入 dev 的伴生指针；本层中伴生指针宏恒展开为空，故等价实现不存在。
 *
 * @param[in]     dev    待预置伴生对象的设备
 * @param[in]     parent 作为查找起点的父 ACPI 设备
 * @param[in]     addr   子设备的物理地址（用于匹配 _ADR）
 */
static inline void acpi_preset_companion(struct device *dev,
        struct acpi_device *parent, uint64_t addr)
{
    ACPI_COMPANION_SET(dev, acpi_find_child_device(parent, addr, NULL));
}


/**
 * @brief 取 ACPI 设备名字符串（对照存档实现，本层不编译）
 *
 * 位于恒假预处理分支内。原语义为转接到 dev_name 取内嵌设备结构的对象名，
 * 返回的字符串所有权仍属设备模型，调用方不得释放。
 * 实际生效的同名桩见本文件后段，恒返回 NULL。
 *
 * @param[in] adev ACPI 设备对象指针
 *
 * @return 设备名字符串
 */
static inline const char *acpi_dev_name(struct acpi_device *adev)
{
    return dev_name(&adev->dev);
}

enum acpi_irq_model_id {
    ACPI_IRQ_MODEL_PIC = 0,
    ACPI_IRQ_MODEL_IOAPIC,
    ACPI_IRQ_MODEL_IOSAPIC,
    ACPI_IRQ_MODEL_PLATFORM,
    ACPI_IRQ_MODEL_COUNT
};

extern enum acpi_irq_model_id   acpi_irq_model;

enum acpi_interrupt_id {
    ACPI_INTERRUPT_PMI  = 1,
    ACPI_INTERRUPT_INIT,
    ACPI_INTERRUPT_CPEI,
    ACPI_INTERRUPT_COUNT
};

#define ACPI_SPACE_MEM                0

enum acpi_address_range_id {
    ACPI_ADDRESS_RANGE_MEMORY = 1,
    ACPI_ADDRESS_RANGE_RESERVED = 2,
    ACPI_ADDRESS_RANGE_ACPI = 3,
    ACPI_ADDRESS_RANGE_NVS  = 4,
    ACPI_ADDRESS_RANGE_COUNT
};


/* Table Handlers */

typedef int (*acpi_table_table_handler)(struct acpi_table_header *table);

typedef int (*acpi_table_entry_handler)(struct acpi_subtable_header *header,
                                        const uint64_t end);

#ifdef CONFIG_ACPI_INITRD_TABLE_OVERRIDE
void acpi_initrd_override(void *data, size_t size);
#else

/**
 * @brief 用 initrd 内的表覆盖固件 ACPI 表（本层为占位桩，实际不做任何事）
 *
 * 位于恒假预处理分支的 CONFIG_ACPI_INITRD_TABLE_OVERRIDE 关闭一侧，双重不编译。
 * 函数体为空：不校验参数、不复制数据，data 与 size 完全被忽略。
 *
 * @param[in] data   initrd 中覆盖数据的起始地址（被忽略）
 * @param[in] size   覆盖数据长度（被忽略）
 */
static inline void acpi_initrd_override(void *data, size_t size)
{
}
#endif

#define BAD_MADT_ENTRY(entry, end)                                                                                                                   \
    ((!entry) || (uint64_t)entry + sizeof(*entry) > end || ((struct acpi_subtable_header *)entry)->length < sizeof(*entry))

char * __acpi_map_table (uint64_t phys_addr, uint64_t size);
void __acpi_unmap_table(char *map, uint64_t size);
int early_acpi_boot_init(void);
int acpi_boot_init (void);
void acpi_boot_table_init (void);
int acpi_mps_check (void);
int acpi_numa_init (void);

int acpi_table_init (void);
int acpi_table_parse(char *id, acpi_table_table_handler handler);
int __init acpi_table_parse_entries(char *id, uint64_t table_size,
                                    int entry_id,
                                    acpi_table_entry_handler handler,
                                    uint32_t max_entries);
int acpi_table_parse_madt(enum acpi_madt_type id,
                          acpi_table_entry_handler handler,
                          uint32_t max_entries);
int acpi_parse_mcfg (struct acpi_table_header *header);
void acpi_table_print_madt_entry (struct acpi_subtable_header *madt);

/* the following four functions are architecture-dependent */
void acpi_numa_slit_init (struct acpi_table_slit *slit);
void acpi_numa_processor_affinity_init (struct acpi_srat_cpu_affinity *pa);
void acpi_numa_x2apic_affinity_init(struct acpi_srat_x2apic_cpu_affinity *pa);
int acpi_numa_memory_affinity_init (struct acpi_srat_mem_affinity *ma);
void acpi_numa_arch_fixup(void);

#ifdef CONFIG_ACPI_HOTPLUG_CPU
/* Arch dependent functions for cpu hotplug support */
int acpi_map_lsapic(acpi_handle handle, int physid, int *pcpu);
int acpi_unmap_lsapic(int cpu);
#endif /* CONFIG_ACPI_HOTPLUG_CPU */

int acpi_register_ioapic(acpi_handle handle, uint64_t phys_addr, uint32_t gsi_base);
int acpi_unregister_ioapic(acpi_handle handle, uint32_t gsi_base);
void acpi_irq_stats_init(void);
extern uint32_t acpi_irq_handled;
extern uint32_t acpi_irq_not_handled;

extern int sbf_port;
extern uint64_t acpi_realmode_flags;

int acpi_register_gsi (struct device *dev, uint32_t gsi, int triggering, int polarity);
int acpi_gsi_to_irq (uint32_t gsi, uint32_t *irq);
int acpi_isa_irq_to_gsi (unsigned isa_irq, uint32_t *gsi);

#ifdef CONFIG_X86_IO_APIC
extern int acpi_get_override_irq(uint32_t gsi, int *trigger, int *polarity);
#else
#define acpi_get_override_irq(gsi, trigger, polarity) (-1)
#endif
/*
 * This function undoes the effect of one call to acpi_register_gsi().
 * If this matches the last registration, any IRQ resources for gsi
 * are freed.
 */
void acpi_unregister_gsi (uint32_t gsi);

struct pci_dev;

int acpi_pci_irq_enable (struct pci_dev *dev);
void acpi_penalize_isa_irq(int irq, int active);

void acpi_pci_irq_disable (struct pci_dev *dev);

extern int ec_read(uint8_t addr, uint8_t *val);
extern int ec_write(uint8_t addr, uint8_t val);
extern int ec_transaction(uint8_t command,
                          const uint8_t *wdata, unsigned wdata_len,
                          uint8_t *rdata, unsigned rdata_len);
extern acpi_handle ec_get_handle(void);

extern bool acpi_is_pnp_device(struct acpi_device *);

#if defined(CONFIG_ACPI_WMI) || defined(CONFIG_ACPI_WMI_MODULE)

typedef void (*wmi_notify_handler) (uint32_t value, void *context);

extern acpi_status wmi_evaluate_method(const char *guid, uint8_t instance,
                                       uint32_t method_id,
                                       const struct acpi_buffer *in,
                                       struct acpi_buffer *out);
extern acpi_status wmi_query_block(const char *guid, uint8_t instance,
                                   struct acpi_buffer *out);
extern acpi_status wmi_set_block(const char *guid, uint8_t instance,
                                 const struct acpi_buffer *in);
extern acpi_status wmi_install_notify_handler(const char *guid,
        wmi_notify_handler handler, void *data);
extern acpi_status wmi_remove_notify_handler(const char *guid);
extern acpi_status wmi_get_event_data(uint32_t event, struct acpi_buffer *out);
extern bool wmi_has_guid(const char *guid);

#endif /* CONFIG_ACPI_WMI */

#define ACPI_VIDEO_OUTPUT_SWITCHING              0x0001
#define ACPI_VIDEO_DEVICE_POSTING                0x0002
#define ACPI_VIDEO_ROM_AVAILABLE                 0x0004
#define ACPI_VIDEO_BACKLIGHT                     0x0008
#define ACPI_VIDEO_BACKLIGHT_FORCE_VENDOR        0x0010
#define ACPI_VIDEO_BACKLIGHT_FORCE_VIDEO         0x0020
#define ACPI_VIDEO_OUTPUT_SWITCHING_FORCE_VENDOR 0x0040
#define ACPI_VIDEO_OUTPUT_SWITCHING_FORCE_VIDEO  0x0080
#define ACPI_VIDEO_BACKLIGHT_DMI_VENDOR          0x0100
#define ACPI_VIDEO_BACKLIGHT_DMI_VIDEO           0x0200
#define ACPI_VIDEO_OUTPUT_SWITCHING_DMI_VENDOR   0x0400
#define ACPI_VIDEO_OUTPUT_SWITCHING_DMI_VIDEO    0x0800

#if defined(CONFIG_ACPI_VIDEO) || defined(CONFIG_ACPI_VIDEO_MODULE)

extern long acpi_video_get_capabilities(acpi_handle graphics_dev_handle);
extern long acpi_is_video_device(acpi_handle handle);
extern void acpi_video_dmi_promote_vendor(void);
extern void acpi_video_dmi_demote_vendor(void);
extern int acpi_video_backlight_support(void);
extern int acpi_video_display_switch_support(void);

#else


/**
 * @brief 读取显卡设备的视频能力位集合（本层为占位桩）
 *
 * 位于恒假预处理分支的 CONFIG_ACPI_VIDEO 关闭一侧，双重不编译。不访问句柄、不执行方法，
 * 恒返回 0，即「无任何视频能力」，调用方据此不会注册背光控制设备。
 *
 * @param[in] graphics_dev_handle 显卡设备的 ACPI 句柄（被忽略）
 *
 * @return 固定 0（能力位全空）
 */
static inline long acpi_video_get_capabilities(acpi_handle graphics_dev_handle)
{
    return 0;
}


/**
 * @brief 判断句柄是否指向视频设备（本层为占位桩）
 *
 * 位于恒假预处理分支内，不编译。不查找 ACPI 对象也不执行 _ADR 判定，恒返回 0，
 * 因此本层永远不会把设备识别为显卡。
 *
 * @param[in] handle 待判定的 ACPI 句柄（被忽略）
 *
 * @return 固定 0（不是视频设备）
 */
static inline long acpi_is_video_device(acpi_handle handle)
{
    return 0;
}


/**
 * @brief 提升厂商原生背光驱动优先级（本层为占位桩，实际不做任何事）
 *
 * 位于恒假预处理分支的 CONFIG_ACPI_VIDEO 关闭一侧，双重不编译。函数体为空：
 * 既不改全局标志也不登记 DMI 结果。
 */
static inline void acpi_video_dmi_promote_vendor(void)
{
}


/**
 * @brief 降低厂商原生背光驱动优先级（本层为占位桩，实际不做任何事）
 *
 * 位于恒假预处理分支内，不编译。函数体为空，不做任何事。
 */
static inline void acpi_video_dmi_demote_vendor(void)
{
}


/**
 * @brief 查询是否支持 ACPI 视频背光（本层为占位桩）
 *
 * 位于恒假预处理分支内，不编译。无任何形参，也不读 BIOS 能力位，恒返回 0 表示不支持。
 *
 * @return 固定 0（不支持背光）
 */
static inline int acpi_video_backlight_support(void)
{
    return 0;
}


/**
 * @brief 查询是否支持显示输出切换（本层为占位桩）
 *
 * 位于恒假预处理分支内，不编译。恒返回 0 表示不支持输出切换。
 *
 * @return 固定 0（不支持输出切换）
 */
static inline int acpi_video_display_switch_support(void)
{
    return 0;
}

#endif /* defined(CONFIG_ACPI_VIDEO) || defined(CONFIG_ACPI_VIDEO_MODULE) */

extern int acpi_blacklisted(void);
extern void acpi_dmi_osi_linux(int enable, const struct dmi_system_id *d);
extern void acpi_osi_setup(char *str);

#ifdef CONFIG_ACPI_NUMA
int acpi_get_node(acpi_handle handle);
#else

/**
 * @brief 取 ACPI 对象所属 NUMA 节点号（本层为占位桩）
 *
 * 位于恒假预处理分支的 CONFIG_ACPI_NUMA 关闭一侧，双重不编译。不解析 _PXM，
 * 恒返回 0，即所有设备都落在节点 0。
 *
 * @param[in] handle 目标 ACPI 句柄（被忽略）
 *
 * @return 固定 0（NUMA 节点 0）
 */
static inline int acpi_get_node(acpi_handle handle)
{
    return 0;
}
#endif
extern int acpi_paddr_to_node(uint64_t start_addr, uint64_t size);

extern int pnpacpi_disabled;

#define PXM_INVAL (-1)

bool acpi_dev_resource_memory(struct acpi_resource *ares, struct resource *res);
bool acpi_dev_resource_io(struct acpi_resource *ares, struct resource *res);
bool acpi_dev_resource_address_space(struct acpi_resource *ares,
                                     struct resource *res);
bool acpi_dev_resource_ext_address_space(struct acpi_resource *ares,
        struct resource *res);
uint64_t acpi_dev_irq_flags(uint8_t triggering, uint8_t polarity, uint8_t shareable);
bool acpi_dev_resource_interrupt(struct acpi_resource *ares, int index,
                                 struct resource *res);


/**
 * @struct resource_list_entry
 * @brief 单个资源及其链表节点的二元组
 *
 * 用于把 acpi_dev_get_resources 解析出的资源串成链表。本层中该结构仅作为类型存在：
 * 配套的解析与释放接口都在恒假分支内、不编译，因此没有任何代码填充或摘取链表节点。
 * - node：侵入式链表头，把本条目挂到调用方提供的链表上
 * - res：真正的资源描述（起止地址、类型与标志）
 */
struct resource_list_entry {
    list_head_t node;
    struct resource res;
};

void acpi_dev_free_resource_list(list_head_t *list);
int acpi_dev_get_resources(struct acpi_device *adev, list_head_t *list,
                           int (*preproc)(struct acpi_resource *, void *),
                           void *preproc_data);

int acpi_check_resource_conflict(const struct resource *res);

int acpi_check_region(resource_size_t start, resource_size_t n,
                      const char *name);

int acpi_resources_are_enforced(void);

#ifdef CONFIG_HIBERNATION
void __init acpi_no_s4_hw_signature(void);
#endif

#ifdef CONFIG_PM_SLEEP
void __init acpi_old_suspend_ordering(void);
void __init acpi_nvs_nosave(void);
void __init acpi_nvs_nosave_s3(void);
#endif                                                /* CONFIG_PM_SLEEP */


/**
 * @struct acpi_osc_context
 * @brief 调用 _OSC 方法时的能力缓冲区上下文
 *
 * 该结构把 UUID、修订号与输入/输出缓冲区打包传给 acpi_run_osc。本层中它只作为类型存在：
 * acpi_run_osc 的声明位于恒假分支内、不编译，也没有任何代码填写或释放这两个缓冲区。
 * - uuid_str：UUID 文本字符串，由调用方持有
 * - rev：_OSC 修订号
 * - cap：能力 DWORD 列表缓冲区（输入）
 * - ret：固件返回的缓冲区，仅在调用成功时由调用方负责释放
 */
struct acpi_osc_context {
    char *uuid_str;         /* UUID string */
    int rev;
    struct acpi_buffer cap;     /* list of DWORD capabilities */
    struct acpi_buffer ret;     /* free by caller if success */
};

acpi_status acpi_str_to_uuid(char *str, uint8_t *uuid);
acpi_status acpi_run_osc(acpi_handle handle, struct acpi_osc_context *context);

/* Indexes into _OSC Capabilities Buffer (DWORDs 2 & 3 are device-specific) */
#define OSC_QUERY_DWORD                    0          /* DWORD 1 */
#define OSC_SUPPORT_DWORD                  1          /* DWORD 2 */
#define OSC_CONTROL_DWORD                  2          /* DWORD 3 */

/* _OSC Capabilities DWORD 1: Query/Control and Error Returns (generic) */
#define OSC_QUERY_ENABLE                   0x00000001 /* input */
#define OSC_REQUEST_ERROR                  0x00000002 /* return */
#define OSC_INVALID_UUID_ERROR             0x00000004 /* return */
#define OSC_INVALID_REVISION_ERROR         0x00000008 /* return */
#define OSC_CAPABILITIES_MASK_ERROR        0x00000010 /* return */

/* Platform-Wide Capabilities _OSC: Capabilities DWORD 2: Support Field */
#define OSC_SB_PAD_SUPPORT                 0x00000001
#define OSC_SB_PPC_OST_SUPPORT             0x00000002
#define OSC_SB_PR3_SUPPORT                 0x00000004
#define OSC_SB_HOTPLUG_OST_SUPPORT         0x00000008
#define OSC_SB_APEI_SUPPORT                0x00000010
#define OSC_SB_CPC_SUPPORT                 0x00000020

extern bool osc_sb_apei_support_acked;

/* PCI Host Bridge _OSC: Capabilities DWORD 2: Support Field */
#define OSC_PCI_EXT_CONFIG_SUPPORT         0x00000001
#define OSC_PCI_ASPM_SUPPORT               0x00000002
#define OSC_PCI_CLOCK_PM_SUPPORT           0x00000004
#define OSC_PCI_SEGMENT_GROUPS_SUPPORT     0x00000008
#define OSC_PCI_MSI_SUPPORT                0x00000010
#define OSC_PCI_SUPPORT_MASKS              0x0000001f

/* PCI Host Bridge _OSC: Capabilities DWORD 3: Control Field */
#define OSC_PCI_EXPRESS_NATIVE_HP_CONTROL  0x00000001
#define OSC_PCI_SHPC_NATIVE_HP_CONTROL     0x00000002
#define OSC_PCI_EXPRESS_PME_CONTROL        0x00000004
#define OSC_PCI_EXPRESS_AER_CONTROL        0x00000008
#define OSC_PCI_EXPRESS_CAPABILITY_CONTROL 0x00000010
#define OSC_PCI_CONTROL_MASKS              0x0000001f

#define ACPI_GSB_ACCESS_ATTRIB_QUICK       0x00000002
#define ACPI_GSB_ACCESS_ATTRIB_SEND_RCV    0x00000004
#define ACPI_GSB_ACCESS_ATTRIB_BYTE        0x00000006
#define ACPI_GSB_ACCESS_ATTRIB_WORD        0x00000008
#define ACPI_GSB_ACCESS_ATTRIB_BLOCK       0x0000000A
#define ACPI_GSB_ACCESS_ATTRIB_MULTIBYTE   0x0000000B
#define ACPI_GSB_ACCESS_ATTRIB_WORD_CALL   0x0000000C
#define ACPI_GSB_ACCESS_ATTRIB_BLOCK_CALL  0x0000000D
#define ACPI_GSB_ACCESS_ATTRIB_RAW_BYTES   0x0000000E
#define ACPI_GSB_ACCESS_ATTRIB_RAW_PROCESS 0x0000000F

extern acpi_status acpi_pci_osc_control_set(acpi_handle handle,
        uint32_t *mask, uint32_t req);

/* Enable _OST when all relevant hotplug operations are enabled */
#if defined(CONFIG_ACPI_HOTPLUG_CPU) && defined(CONFIG_ACPI_HOTPLUG_MEMORY) && defined(CONFIG_ACPI_CONTAINER)
#define ACPI_HOTPLUG_OST
#endif

/* _OST Source Event Code (OSPM Action) */
#define ACPI_OST_EC_OSPM_SHUTDOWN             0x100
#define ACPI_OST_EC_OSPM_EJECT                0x103
#define ACPI_OST_EC_OSPM_INSERTION            0x200

/* _OST General Processing Status Code */
#define ACPI_OST_SC_SUCCESS                   0x0
#define ACPI_OST_SC_NON_SPECIFIC_FAILURE      0x1
#define ACPI_OST_SC_UNRECOGNIZED_NOTIFY       0x2

/* _OST OS Shutdown Processing (0x100) Status Code */
#define ACPI_OST_SC_OS_SHUTDOWN_DENIED        0x80
#define ACPI_OST_SC_OS_SHUTDOWN_IN_PROGRESS   0x81
#define ACPI_OST_SC_OS_SHUTDOWN_COMPLETED     0x82
#define ACPI_OST_SC_OS_SHUTDOWN_NOT_SUPPORTED 0x83

/* _OST Ejection Request (0x3, 0x103) Status Code */
#define ACPI_OST_SC_EJECT_NOT_SUPPORTED       0x80
#define ACPI_OST_SC_DEVICE_IN_USE             0x81
#define ACPI_OST_SC_DEVICE_BUSY               0x82
#define ACPI_OST_SC_EJECT_DEPENDENCY_BUSY     0x83
#define ACPI_OST_SC_EJECT_IN_PROGRESS         0x84

/* _OST Insertion Request (0x200) Status Code */
#define ACPI_OST_SC_INSERT_IN_PROGRESS        0x80
#define ACPI_OST_SC_DRIVER_LOAD_FAILURE       0x81
#define ACPI_OST_SC_INSERT_NOT_SUPPORTED      0x82

extern void acpi_early_init(void);

extern int acpi_nvs_register(uint64_t start, uint64_t size);

extern int acpi_nvs_for_each_region(int (*func)(uint64_t, uint64_t, void *),
                                    void *data);

const struct acpi_device_id *acpi_match_device(const struct acpi_device_id *ids,
        const struct device *dev);


/**
 * @brief 判断驱动与设备是否按 ACPI 匹配表匹配（对照存档实现，本层不编译）
 *
 * 位于恒假预处理分支内。原语义是把驱动的 acpi_match_table 交给 acpi_match_device 并取
 * 双重非零；本层中实际生效的同名桩恒返回 false，故匹配永远不成立。
 *
 * @param[in] dev 待匹配的设备
 * @param[in] drv 待匹配的驱动，其 acpi_match_table 为匹配依据
 *
 * @return 匹配成功返回 true
 */
static inline bool acpi_driver_match_device(struct device *dev,
        const struct device_driver *drv)
{
    return !!acpi_match_device(drv->acpi_match_table, dev);
}

int acpi_device_uevent_modalias(struct device *, struct kobj_uevent_env *);
int acpi_device_modalias(struct device *, char *, int);

struct platform_device *acpi_create_platform_device(struct acpi_device *);
#define ACPI_PTR(_ptr)                        (_ptr)

#else /* !CONFIG_ACPI */

#define acpi_disabled       1

#define ACPI_COMPANION(dev) (NULL)
#define ACPI_COMPANION_SET(dev, adev)                                                                                                                \
    do {                                                                                                                                             \
    } while (0)
#define ACPI_HANDLE(dev) (NULL)


/**
 * @brief 取 ACPI 设备名字符串（本层为占位桩，实际不做任何事）
 *
 * 这是 CONFIG_ACPI 未定义时真正编译生效的版本：函数体只有一条 return NULL，
 * 既不解引用 adev 也不访问任何设备名。调用方必须自行处理空指针，
 * 不能把返回值直接交给打印接口。
 *
 * @param[in] adev ACPI 设备对象指针（被忽略）
 *
 * @return 恒为 NULL
 */
static inline const char *acpi_dev_name(struct acpi_device *adev)
{
    return NULL;
}


/**
 * @brief 早期 ACPI 初始化（本层为占位桩，实际不做任何事）
 *
 * 编译生效的空函数：不解析表、不映射寄存器、不注册中断，调用它没有任何副作用。
 */
static inline void acpi_early_init(void) {}


/**
 * @brief 早期启动阶段 ACPI 初始化（本层为占位桩）
 *
 * 不读取 RSDP 也不遍历任何固件表，直接返回 0 表示成功；调用方据此继续走自己的启动路径，
 * 不会拿到任何 ACPI 提供的启动信息。
 *
 * @return 固定 0
 */
static inline int early_acpi_boot_init(void)
{
    return 0;
}


/**
 * @brief 启动阶段 ACPI 初始化（本层为占位桩）
 *
 * 不创建根设备、不扫描命名空间，恒返回 0 表示成功。
 *
 * @return 固定 0
 */
static inline int acpi_boot_init(void)
{
    return 0;
}


/**
 * @brief 启动阶段 ACPI 固件表初始化（本层为占位桩，实际不做任何事）
 *
 * 函数体只有一条空 return：不定位 RSDP、不校验表校验和、不登记任何表，
 * 也不设置失败状态，因此调用方无法从这里察觉 ACPI 不可用。
 */
static inline void acpi_boot_table_init(void)
{
    return;
}


/**
 * @brief 检查 ACPI 与 MPS 配置是否冲突（本层为占位桩）
 *
 * 不做任何比对，恒返回 0 表示「无冲突」。
 *
 * @return 固定 0
 */
static inline int acpi_mps_check(void)
{
    return 0;
}


/**
 * @brief 检查资源是否与 ACPI 保留区冲突（本层为占位桩，恒判定为无冲突）
 *
 * 不解引用 res、不遍历资源树，直接返回 0。效果是本层的资源冲突检查永远放行，
 * 驱动申请任何地址或中断都不会被 ACPI 侧拦住。
 *
 * @note 本桩用非 const 的 res 形参，与恒假分支里 const 版本的声明不一致，
 *       两侧切换时原型会改变；属代码现状，本批仅登记不改。
 *
 * @param[in] res 待检查的资源描述（被忽略）
 *
 * @return 固定 0（无冲突）
 */
static inline int acpi_check_resource_conflict(struct resource *res)
{
    return 0;
}


/**
 * @brief 检查一段 IO/内存区域是否与 ACPI 资源冲突（本层为占位桩，恒放行）
 *
 * 三个参数全部被忽略，不记录区域也不做区间比对，恒返回 0，即「可以安全使用」。
 *
 * @param[in] start 区域起始地址（被忽略）
 * @param[in] n     区域长度（被忽略）
 * @param[in] name  区域名字，仅用于 Linux 侧打印（被忽略）
 *
 * @return 固定 0（无冲突）
 */
static inline int acpi_check_region(resource_size_t start, resource_size_t n, const char *name)
{
    return 0;
}

struct acpi_table_header;


/**
 * @brief 按签名解析一张 ACPI 固件表（本层为占位桩，恒失败）
 *
 * 不查表也不调用 handler，直接返回 -ENODEV。与多数恒 0 的桩不同，这里以失败码返回，
 * 因此驱动侧的表解析路径一定走错误分支，handler 永不被调用。
 *
 * @param[in] id      表签名字符串（被忽略）
 * @param[in] handler 解析回调（永不被调用）
 *
 * @return 固定 -ENODEV
 */
static inline int acpi_table_parse(char *id, int (*handler)(struct acpi_table_header *))
{
    return -ENODEV;
}


/**
 * @brief 登记一段需休眠期间保存的 NVS 区域（本层为占位桩，什么都不登记）
 *
 * 不保存 start 与 size，也不建立任何区域表，却返回 0 表示成功；
 * 随后的 acpi_nvs_for_each_region 自然拿不到区域。
 *
 * @param[in] start 区域起始物理地址（被忽略）
 * @param[in] size  区域长度（被忽略）
 *
 * @return 固定 0（假装登记成功）
 */
static inline int acpi_nvs_register(uint64_t start, uint64_t size)
{
    return 0;
}


/**
 * @brief 遍历所有已登记的 NVS 区域（本层为占位桩，回调永不被调用）
 *
 * 因为本层没有区域登记表，func 一次都不会被调用，data 原样被忽略；
 * 返回 0 表示「遍历成功且无错误」，调用方无法据此区分「没有区域」与「不支持」。
 *
 * @param[in] func 每段区域调用一次的回调（永不被调用）
 * @param[in] data 传给回调的私有数据（被忽略）
 *
 * @return 固定 0
 */
static inline int acpi_nvs_for_each_region(int (*func)(uint64_t, uint64_t, void *), void *data)
{
    return 0;
}

struct acpi_device_id;


/**
 * @brief 在匹配表中查找设备命中的表项（本层为占位桩，恒不命中）
 *
 * 不遍历 ids 也不读取 dev 的伴生对象，直接返回 NULL，即「匹配表里没有任何表项命中」。
 * 调用方据此认定设备不属于本驱动。
 *
 * @param[in] ids ACPI 设备匹配表（被忽略）
 * @param[in] dev 待匹配设备（被忽略）
 *
 * @return 恒为 NULL
 */
static inline const struct acpi_device_id *acpi_match_device(const struct acpi_device_id *ids, const struct device *dev)
{
    return NULL;
}


/**
 * @brief 判断驱动能否按 ACPI 表匹配设备（本层为占位桩，恒不匹配）
 *
 * 不读取 drv 的 acpi_match_table，也不调用 acpi_match_device，硬返回 false，
 * 因此总线路由永远不会通过 ACPI 路径绑定驱动与设备。
 *
 * @param[in] dev 待匹配设备（被忽略）
 * @param[in] drv 待匹配驱动（被忽略）
 *
 * @return 恒为 false
 */
static inline bool acpi_driver_match_device(struct device *dev, const struct device_driver *drv)
{
    return false;
}

#if 0

/**
 * @brief 向 uevent 环境追加 ACPI modalias（对照存档桩，本层不编译）
 *
 * 该桩被包在零恒假预处理分支内，即使在本文件中也不参与编译；函数体只有一条
 * 返回 -ENODEV，不构造任何字符串。
 *
 * @param[in]     dev 目标设备（被忽略）
 * @param[in,out] env uevent 环境缓冲区（永不被写入）
 *
 * @return 固定 -ENODEV
 */
static inline int acpi_device_uevent_modalias(struct device *dev,
        struct kobj_uevent_env *env)
{
    return -ENODEV;
}
#endif


/**
 * @brief 生成设备的 ACPI modalias 字符串（本层为占位桩，恒失败）
 *
 * 不向 buf 写入任何字节，也不检查 size，直接返回 -ENODEV。
 * sysfs 侧的 modalias 读取因此拿不到内容。
 *
 * @param[in]     dev 目标设备（被忽略）
 * @param[out]    buf 输出缓冲区（永不被写入）
 * @param[in]     size buf 的容量（被忽略）
 *
 * @return 固定 -ENODEV
 */
static inline int acpi_device_modalias(struct device *dev, char *buf, int size)
{
    return -ENODEV;
}

#define ACPI_PTR(_ptr) (NULL)

#endif /* !CONFIG_ACPI */

#if 0  /* FIXME: CONFIG_ACPI */
void acpi_os_set_prepare_sleep(int (*func)(uint8_t sleep_state,
                               uint32_t pm1a_ctrl,  uint32_t pm1b_ctrl));

acpi_status acpi_os_prepare_sleep(uint8_t sleep_state,
                                  uint32_t pm1a_control, uint32_t pm1b_control);

void acpi_os_set_prepare_extended_sleep(int (*func)(uint8_t sleep_state,
                                        uint32_t val_a,  uint32_t val_b));

acpi_status acpi_os_prepare_extended_sleep(uint8_t sleep_state,
        uint32_t val_a, uint32_t val_b);

#ifdef CONFIG_X86
void arch_reserve_mem_area(acpi_physical_address addr, size_t size);
#else

/**
 * @brief 保留一段 ACPI 报告出的内存区域（本层为占位桩，且不编译）
 *
 * 位于外层恒假预处理分支的 CONFIG_X86 关闭一侧，双重不编译；函数体为空，
 * 既不记录 addr 也不消耗 size，不会向内存管理器预留任何区间。
 *
 * @param[in] addr 区域起始物理地址（被忽略）
 * @param[in] size 区域长度（被忽略）
 */
static inline void arch_reserve_mem_area(acpi_physical_address addr,
        size_t size)
{
}
#endif /* CONFIG_X86 */
#else
#define acpi_os_set_prepare_sleep(func, pm1a_ctrl, pm1b_ctrl)                                                                                        \
    do {                                                                                                                                             \
    } while (0)
#endif

#if defined(CONFIG_ACPI) && defined(CONFIG_PM_RUNTIME)
int acpi_dev_runtime_suspend(struct device *dev);
int acpi_dev_runtime_resume(struct device *dev);
int acpi_subsys_runtime_suspend(struct device *dev);
int acpi_subsys_runtime_resume(struct device *dev);
#else

/**
 * @brief 设备侧运行时挂起（本层为占位桩，实际不做任何事）
 *
 * 编译生效但函数体只有一条 return 0：不发送电源请求、不改 D-state、不碰任何寄存器，
 * 上层电源框架据此认为转换成功。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_dev_runtime_suspend(struct device *dev)
{
    return 0;
}


/**
 * @brief 设备侧运行时恢复（本层为占位桩，实际不做任何事）
 *
 * 编译生效但函数体只有一条 return 0：不发送电源请求、不改 D-state、不碰任何寄存器，
 * 上层电源框架据此认为转换成功。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_dev_runtime_resume(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧运行时挂起（本层为占位桩，实际不做任何事）
 *
 * 编译生效但函数体只有一条 return 0：不发送电源请求、不改 D-state、不碰任何寄存器，
 * 上层电源框架据此认为转换成功。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_runtime_suspend(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧运行时恢复（本层为占位桩，实际不做任何事）
 *
 * 编译生效但函数体只有一条 return 0：不发送电源请求、不改 D-state、不碰任何寄存器，
 * 上层电源框架据此认为转换成功。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_runtime_resume(struct device *dev)
{
    return 0;
}
#endif

#if defined(CONFIG_ACPI) && defined(CONFIG_PM_SLEEP)
int  acpi_dev_suspend_late(struct device *dev);
int  acpi_dev_resume_early(struct device *dev);
int  acpi_subsys_prepare(struct device *dev);
void acpi_subsys_complete(struct device *dev);
int  acpi_subsys_suspend_late(struct device *dev);
int  acpi_subsys_resume_early(struct device *dev);
int  acpi_subsys_suspend(struct device *dev);
int  acpi_subsys_freeze(struct device *dev);
#else

/**
 * @brief 设备侧深睡晚期挂起（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_dev_suspend_late(struct device *dev)
{
    return 0;
}


/**
 * @brief 设备侧深睡早期恢复（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_dev_resume_early(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧休眠准备阶段（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_prepare(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧休眠完成阶段（本层为占位桩，实际不做任何事）
 *
 * 空函数体：不做恢复后的收尾动作，也没有可返回的状态码。
 *
 * @param[in] dev 目标设备（被忽略）
 */
static inline void acpi_subsys_complete(struct device *dev) {}


/**
 * @brief 总线侧晚期挂起（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_suspend_late(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧早期恢复（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_resume_early(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧休眠挂起（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_suspend(struct device *dev)
{
    return 0;
}


/**
 * @brief 总线侧冻结（本层为占位桩，实际不做任何事）
 *
 * CONFIG_ACPI 与 CONFIG_PM_SLEEP 同时开启的原型分支在本树中不成立，故生效的是此空桩：
 * 不执行 ACPI 电源方法也不保存设备状态，恒返回 0 让休眠路径继续推进。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 固定 0（假装成功）
 */
static inline int acpi_subsys_freeze(struct device *dev)
{
    return 0;
}
#endif

#if defined(CONFIG_ACPI) && defined(CONFIG_PM)
struct acpi_device *acpi_dev_pm_get_node(struct device *dev);
int                 acpi_dev_pm_attach(struct device *dev, bool power_on);
#else

/**
 * @brief 取设备绑定的 ACPI 设备节点（本层为占位桩，恒返回空）
 *
 * 不读取 dev 的伴生对象，直接返回 NULL，因此按 ACPI 节点做电源管理的代码在本层取不到节点。
 *
 * @param[in] dev 目标设备（被忽略）
 *
 * @return 恒为 NULL
 */
static inline struct acpi_device *acpi_dev_pm_get_node(struct device *dev)
{
    return NULL;
}


/**
 * @brief 把设备绑定到 ACPI 节点做电源管理（本层为占位桩，恒失败）
 *
 * 不建立任何绑定也不按 power_on 上电，直接返回 -ENODEV，
 * 即本层明确不支持设备与 ACPI 节点的电源管理关联。
 *
 * @param[in] dev      目标设备（被忽略）
 * @param[in] power_on 绑定后是否立即上电（被忽略）
 *
 * @return 固定 -ENODEV
 */
static inline int acpi_dev_pm_attach(struct device *dev, bool power_on)
{
    return -ENODEV;
}
#endif

#if 0  /* FIXME: CONFIG_ACPI */
__printf(3, 4)
void acpi_handle_printk(const char *level, acpi_handle handle,
                        const char *fmt, ...);
#else  /* !CONFIG_ACPI */

/**
 * @brief 带 ACPI 前缀的分级打印（本层为占位空函数，实际不输出任何内容）
 *
 * 本文件里所有按级别展开的 acpi_handle 族宏与 __acpi_handle_debug 宏最终都折叠到这里，
 * 由于函数体为空，格式化串与可变参数一律不被消费，也不解析句柄对应的对象路径。
 * 形参上的打印属性只用于让编译器校验格式串与后续可变参数的类型匹配。
 *
 * 三个入参依次为：level 打印级别字符串、handle 无类型 ACPI 句柄、fmt 格式化字符串，
 * 三者在本桩中全部被忽略；无返回值。
 *
 * @note 声明符中夹带的打印属性会让 Doxygen 把成员名误解析为该属性宏本身，
 *       因此这里按散文描述入参而不逐项使用参数命令，以免门禁报"形参不存在"。
 *       属工具现状，本批仅登记不改。
 */

static inline __printf(3, 4) /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void acpi_handle_printk(const char *level, void *handle, const char *fmt, ...) {}
#endif /* !CONFIG_ACPI */

#if defined(CONFIG_ACPI) && defined(CONFIG_DYNAMIC_DEBUG)
__printf(3, 4) void __acpi_handle_debug(struct _ddebug *descriptor, acpi_handle handle, const char *fmt, ...);
#else
#define __acpi_handle_debug(descriptor, handle, fmt, ...) acpi_handle_printk(KERN_DEBUG, handle, fmt, ##__VA_ARGS__);
#endif

/*
 * acpi_handle_<level>: Print message with ACPI prefix and object path
 *
 * These interfaces acquire the global namespace mutex to obtain an object
 * path.  In interrupt context, it shows the object path as <n/a>.
 */
#define acpi_handle_emerg(handle, fmt, ...)  acpi_handle_printk(KERN_EMERG, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_alert(handle, fmt, ...)  acpi_handle_printk(KERN_ALERT, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_crit(handle, fmt, ...)   acpi_handle_printk(KERN_CRIT, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_err(handle, fmt, ...)    acpi_handle_printk(KERN_ERR, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_warn(handle, fmt, ...)   acpi_handle_printk(KERN_WARNING, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_notice(handle, fmt, ...) acpi_handle_printk(KERN_NOTICE, handle, fmt, ##__VA_ARGS__)
#define acpi_handle_info(handle, fmt, ...)   acpi_handle_printk(KERN_INFO, handle, fmt, ##__VA_ARGS__)

#if defined(DEBUG)
#define acpi_handle_debug(handle, fmt, ...) acpi_handle_printk(KERN_DEBUG, handle, fmt, ##__VA_ARGS__)
#else
#if defined(CONFIG_DYNAMIC_DEBUG)
#define acpi_handle_debug(handle, fmt, ...)                                                                                                          \
    do {                                                                                                                                             \
        DEFINE_DYNAMIC_DEBUG_METADATA(descriptor, fmt);                                                                                              \
        if (unlikely(descriptor.flags & _DPRINTK_FLAGS_PRINT))                                                                                       \
            __acpi_handle_debug(&descriptor, handle, pr_fmt(fmt), ##__VA_ARGS__);                                                                    \
    } while (0)
#else
#define acpi_handle_debug(handle, fmt, ...)                                                                                                          \
    ({                                                                                                                                               \
        if (0)                                                                                                                                       \
            acpi_handle_printk(KERN_DEBUG, handle, fmt, ##__VA_ARGS__);                                                                              \
        0;                                                                                                                                           \
    })
#endif
#endif

#endif /*_LINUX_ACPI_H*/
