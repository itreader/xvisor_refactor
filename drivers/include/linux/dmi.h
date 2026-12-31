/**
 * @file dmi.h
 * @brief DMI/SMBIOS 桌面管理接口的 Linux 兼容层头文件。
 *
 * 声明按 DMI 系统标识表匹配机型、读取 BIOS/系统信息字符串、遍历 SMBIOS 记录
 * 以及查询设备枚举等接口。启用 CONFIG_DMI 时给出转发到真实实现的外部原型，
 * 未启用时以返回固定值的静态内联退化桩替代，保证调用方无需条件编译。
 * 本文件不含独立版权横幅，故文件级注释块置于源码最前。
 */
#ifndef __DMI_H__
#define __DMI_H__

#include <linux/list.h>
#include <linux/mod_devicetable.h>

/* enum dmi_field is in mod_devicetable.h */

/** @brief DMI 设备类型枚举，用于 dmi_find_device 的类别筛选 */
enum dmi_device_type {
    DMI_DEVICE_TYPE_ANY = 0,
    DMI_DEVICE_TYPE_OTHER,
    DMI_DEVICE_TYPE_UNKNOWN,
    DMI_DEVICE_TYPE_VIDEO,
    DMI_DEVICE_TYPE_SCSI,
    DMI_DEVICE_TYPE_ETHERNET,
    DMI_DEVICE_TYPE_TOKENRING,
    DMI_DEVICE_TYPE_SOUND,
    DMI_DEVICE_TYPE_PATA,
    DMI_DEVICE_TYPE_SATA,
    DMI_DEVICE_TYPE_SAS,
    DMI_DEVICE_TYPE_IPMI           = -1,
    DMI_DEVICE_TYPE_OEM_STRING     = -2,
    DMI_DEVICE_TYPE_DEVICE_ONBOARD = -3,
};

enum dmi_entry_type {
    DMI_ENTRY_BIOS = 0,
    DMI_ENTRY_SYSTEM,
    DMI_ENTRY_BASEBOARD,
    DMI_ENTRY_CHASSIS,
    DMI_ENTRY_PROCESSOR,
    DMI_ENTRY_MEM_CONTROLLER,
    DMI_ENTRY_MEM_MODULE,
    DMI_ENTRY_CACHE,
    DMI_ENTRY_PORT_CONNECTOR,
    DMI_ENTRY_SYSTEM_SLOT,
    DMI_ENTRY_ONBOARD_DEVICE,
    DMI_ENTRY_OEMSTRINGS,
    DMI_ENTRY_SYSCONF,
    DMI_ENTRY_BIOS_LANG,
    DMI_ENTRY_GROUP_ASSOC,
    DMI_ENTRY_SYSTEM_EVENT_LOG,
    DMI_ENTRY_PHYS_MEM_ARRAY,
    DMI_ENTRY_MEM_DEVICE,
    DMI_ENTRY_32_MEM_ERROR,
    DMI_ENTRY_MEM_ARRAY_MAPPED_ADDR,
    DMI_ENTRY_MEM_DEVICE_MAPPED_ADDR,
    DMI_ENTRY_BUILTIN_POINTING_DEV,
    DMI_ENTRY_PORTABLE_BATTERY,
    DMI_ENTRY_SYSTEM_RESET,
    DMI_ENTRY_HW_SECURITY,
    DMI_ENTRY_SYSTEM_POWER_CONTROLS,
    DMI_ENTRY_VOLTAGE_PROBE,
    DMI_ENTRY_COOLING_DEV,
    DMI_ENTRY_TEMP_PROBE,
    DMI_ENTRY_ELECTRICAL_CURRENT_PROBE,
    DMI_ENTRY_OOB_REMOTE_ACCESS,
    DMI_ENTRY_BIS_ENTRY,
    DMI_ENTRY_SYSTEM_BOOT,
    DMI_ENTRY_MGMT_DEV,
    DMI_ENTRY_MGMT_DEVICE_COMPONENT,
    DMI_ENTRY_MGMT_DEVICE_THRES,
    DMI_ENTRY_MEM_CHANNEL,
    DMI_ENTRY_IPMI_DEV,
    DMI_ENTRY_SYS_POWER_SUPPLY,
    DMI_ENTRY_ADDITIONAL,
    DMI_ENTRY_ONBOARD_DEVICE_EXT,
    DMI_ENTRY_MGMT_CONTROLLER_HOST,
    DMI_ENTRY_INACTIVE     = 126,
    DMI_ENTRY_END_OF_TABLE = 127,
};

struct dmi_header {
    uint8_t  type;
    uint8_t  length;
    uint16_t handle;
};

struct dmi_device {
    list_head_t list;
    int         type;
    const char *name;
    void       *device_data; /* Type specific data */
};

#ifdef CONFIG_DMI

struct dmi_dev_onboard {
    struct dmi_device dev;
    int               instance;
    int               segment;
    int               bus;
    int               devfn;
};

extern int                      dmi_check_system(const struct dmi_system_id *list);
const struct dmi_system_id     *dmi_first_match(const struct dmi_system_id *list);
extern const char              *dmi_get_system_info(int field);
extern const struct dmi_device *dmi_find_device(int type, const char *name, const struct dmi_device *from);
extern void                     dmi_scan_machine(void);
extern bool                     dmi_get_date(int field, int *yearp, int *monthp, int *dayp);
extern int                      dmi_name_in_vendors(const char *str);
extern int                      dmi_name_in_serial(const char *str);
extern int                      dmi_available;
extern int                      dmi_walk(void (*decode)(const struct dmi_header *, void *), void *private_data);
extern bool                     dmi_match(enum dmi_field f, const char *str);

#else

/**
 * @brief 未启用 DMI 时按系统标识表检查机型的桩
 *
 * 真实实现会逐条遍历 `list`，对每条调用其匹配回调，返回匹配条目数。
 *
 * @param[in] list 以空结尾的 dmi_system_id 表，本实现未使用
 * @return 恒为 0，表示没有任何机型条目命中
 */
static inline int dmi_check_system(const struct dmi_system_id *list)
{
    return 0;
}

/**
 * @brief 未启用 DMI 时读取系统信息字符串的桩
 *
 * @param[in] field dmi_field 字段编号，本实现未使用
 * @return 恒为 NULL，调用方须自行处理"信息不可用"
 */
static inline const char *dmi_get_system_info(int field)
{
    return NULL;
}

/**
 * @brief 未启用 DMI 时枚举 DMI 设备的桩
 *
 * 真实实现按类型与名字过滤，并以 `from` 作为游标继续向后查找。
 *
 * @param[in] type 设备类型，DMI_DEVICE_TYPE_ANY 表示不过滤，本实现未使用
 * @param[in] name 设备名，为空表示不过滤，本实现未使用
 * @param[in] from 上次返回的条目，用于续查，本实现未使用
 * @return 恒为 NULL，表示没有设备
 */
static inline const struct dmi_device *dmi_find_device(int type, const char *name, const struct dmi_device *from)
{
    return NULL;
}

/**
 * @brief 未启用 DMI 时扫描 SMBIOS 表的桩
 *
 * 真实实现会在启动阶段定位并解析 SMBIOS 结构表，本桩不做任何事，
 * 因此 dmi_available 恒为 0。
 */
static inline void dmi_scan_machine(void)
{
    return;
}

/**
 * @brief 未启用 DMI 时读取 BIOS 日期的桩
 *
 * 为了不让调用方读到未初始化数据，非空的出参仍会被清零。
 *
 * @param[in]  field  dmi_field 字段编号，本实现未使用
 * @param[out] yearp  年，可为 NULL；本实现置 0
 * @param[out] monthp 月，可为 NULL；本实现置 0
 * @param[out] dayp   日，可为 NULL；本实现置 0
 * @return 恒为 false，表示日期不可用
 */
static inline bool dmi_get_date(int field, int *yearp, int *monthp, int *dayp)
{
    if (yearp) {
        *yearp = 0;
    }

    if (monthp) {
        *monthp = 0;
    }

    if (dayp) {
        *dayp = 0;
    }

    return false;
}

/**
 * @brief 未启用 DMI 时在厂商字符串中查找子串的桩
 *
 * @param[in] s 待查找的子串，本实现未使用
 * @return 恒为 0，表示未命中
 */
static inline int dmi_name_in_vendors(const char *s)
{
    return 0;
}

/**
 * @brief 未启用 DMI 时在序列号字符串中查找子串的桩
 *
 * @param[in] s 待查找的子串，本实现未使用
 * @return 恒为 0，表示未命中
 */
static inline int dmi_name_in_serial(const char *s)
{
    return 0;
}

#define dmi_available 0

/**
 * @brief 未启用 DMI 时遍历 SMBIOS 记录的桩
 *
 * 真实实现会对每条 SMBIOS 结构调用一次 `decode` 回调。
 *
 * @param[in] decode       结构回调，本实现不会被调用
 * @param[in] private_data 透传给回调的私有数据，本实现未使用
 * @return 恒为 -1，表示遍历失败
 */
static inline int dmi_walk(void (*decode)(const struct dmi_header *, void *), void *private_data)
{
    return -1;
}

/**
 * @brief 未启用 DMI 时比较 DMI 字段值的桩
 *
 * @param[in] f   要比较的 dmi_field 字段
 * @param[in] str 期望值，本实现未使用
 * @return 恒为 false，表示不匹配
 */
static inline bool dmi_match(enum dmi_field f, const char *str)
{
    return false;
}

/**
 * @brief 未启用 DMI 时返回首个命中条目的桩
 *
 * 真实实现等价于 dmi_check_system 的"找到第一条即停止"版本。
 *
 * @param[in] list 以空结尾的 dmi_system_id 表，本实现未使用
 * @return 恒为 NULL，表示没有条目命中
 */
static inline const struct dmi_system_id */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









dmi_first_match(const struct dmi_system_id *list)
{
    return NULL;
}

#endif

#endif /* __DMI_H__ */
