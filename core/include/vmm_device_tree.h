/**
 * Copyright (c) 2010 Anup Patel.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file vmm_device_tree.h
 * @author Anup Patel (anup@brainfault.org)
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief 设备树（Device Tree）访问接口
 *
 * @details 定义设备树节点、属性的内存表示，属性值类型，节点 ID 匹配表，
 *          以及属性读写、节点查找/遍历/增删、phandle 解析、中断与寄存器
 *          资源解析等接口。节点由设备树核心动态分配并以引用计数管理生命
 *          周期，属性由所属节点拥有；返回节点指针的查找接口通常已增加引用
 *          计数，调用者用完后必须调用 vmm_device_tree_dref_node() 释放。
 */
#ifndef __VMM_DEVICE_TREE_H_
#define __VMM_DEVICE_TREE_H_

#include <libs/list.h>
#include <libs/xref.h>
#include <vmm_compiler.h>
#include <vmm_limits.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @name 节点路径分隔符
 * @{
 */
#define VMM_DEVICE_TREE_PATH_SEPARATOR              '/' /**< 路径分隔符字符 */
#define VMM_DEVICE_TREE_PATH_SEPARATOR_STRING       "/" /**< 路径分隔符字符串 */
/** @} */

/** @name 通用节点属性名
 * @{
 */
#define VMM_DEVICE_TREE_MODEL_ATTR_NAME             "model" /**< 根节点型号描述属性名 */
#define VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME       "device_type" /**< 设备类型属性名 */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU         "cpu" /**< device_type 取值：主机 CPU */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_GUEST       "guest" /**< device_type 取值：客户机 */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_VCPU        "vcpu" /**< device_type 取值：虚拟 CPU */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_RAM         "ram" /**< device_type 取值：RAM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_ALLOCED_RAM "alloced_ram" /**< device_type 取值：动态分配的 RAM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_COLORED_RAM "colored_ram" /**< device_type 取值：带缓存着色的 RAM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_SHARED_RAM  "shared_ram" /**< device_type 取值：共享 RAM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_ROM         "rom" /**< device_type 取值：ROM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_ALLOCED_ROM "alloced_rom" /**< device_type 取值：动态分配的 ROM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_COLORED_ROM "colored_rom" /**< device_type 取值：带缓存着色的 ROM */
#define VMM_DEVICE_TREE_DEVICE_TYPE_VAL_SHARED_ROM  "shared_rom" /**< device_type 取值：共享 ROM */
/** @} */

/** @name 通用设备属性名
 * @{
 */
#define VMM_DEVICE_TREE_COMPATIBLE_ATTR_NAME        "compatible" /**< 兼容性字符串列表属性名 */
#define VMM_DEVICE_TREE_DMA_COHERENT_ATTR_NAME      "dma-coherent" /**< DMA 一致性标志属性名 */
#define VMM_DEVICE_TREE_CLOCK_FREQ_ATTR_NAME        "clock-frequency" /**< 时钟频率（Hz）属性名 */
#define VMM_DEVICE_TREE_CLOCKS_ATTR_NAME            "clocks" /**< 时钟引用（phandle）列表属性名 */
#define VMM_DEVICE_TREE_CLOCK_NAMES_ATTR_NAME       "clock-names" /**< 时钟名称列表属性名 */
#define VMM_DEVICE_TREE_CLOCK_OUT_NAMES_ATTR_NAME   "clock-output-names" /**< 输出时钟名称列表属性名 */
#define VMM_DEVICE_TREE_REG_ATTR_NAME               "reg" /**< 寄存器地址/长度列表属性名 */
#define VMM_DEVICE_TREE_REG_NAMES_ATTR_NAME         "reg-names" /**< 寄存器区域名称列表属性名 */
#define VMM_DEVICE_TREE_VIRTUAL_REG_ATTR_NAME       "virtual-reg" /**< 虚拟地址形式的寄存器区域属性名 */
#define VMM_DEVICE_TREE_RANGES_ATTR_NAME            "ranges" /**< 父总线地址转换表属性名 */
#define VMM_DEVICE_TREE_BIG_ENDIAN_ATTR_NAME        "big-endian" /**< 寄存器使用大端序的标志属性名 */
#define VMM_DEVICE_TREE_NATIVE_ENDIAN_ATTR_NAME     "native-endian" /**< 寄存器使用本机端序的标志属性名 */
#define VMM_DEVICE_TREE_ADDR_CELLS_ATTR_NAME        "#address-cells" /**< 子节点地址单元数属性名 */
#define VMM_DEVICE_TREE_SIZE_CELLS_ATTR_NAME        "#size-cells" /**< 子节点大小单元数属性名 */
#define VMM_DEVICE_TREE_PHANDLE_ATTR_NAME           "phandle" /**< 节点 phandle 属性名 */
/** @} */

/** @brief 设备模拟调试标志属性名（取值为 VMM_DEVICE_EMULATE_DEBUG_xxx 位掩码） */
#define VMM_DEVICE_TREE_DEBUG_ATTR_NAME             "debug"

/** @name chosen 节点及其属性名
 * @{
 */
#define VMM_DEVICE_TREE_CHOSEN_NODE_NAME            "chosen" /**< chosen 节点名 */
#define VMM_DEVICE_TREE_CONSOLE_ATTR_NAME           "console" /**< 控制台设备路径属性名 */
#define VMM_DEVICE_TREE_STDOUT_ATTR_NAME            "stdout-path" /**< 标准输出设备路径属性名 */
#define VMM_DEVICE_TREE_RTCDEV_ATTR_NAME            "rtcdev" /**< RTC 设备路径属性名 */
#define VMM_DEVICE_TREE_BOOTARGS_ATTR_NAME          "bootargs" /**< 启动参数属性名 */
#define VMM_DEVICE_TREE_BOOTCMD_ATTR_NAME           "bootcmd" /**< 引导命令属性名 */
/** @} */

/** @brief aliases 节点名 */
#define VMM_DEVICE_TREE_ALIASES_NODE_NAME           "aliases"

/** @name VMM 配置节点名
 * @{
 */
#define VMM_DEVICE_TREE_VMMINFO_NODE_NAME           "vmm" /**< vmm 节点名（Xvisor 全局配置） */
#define VMM_DEVICE_TREE_VMMNET_NODE_NAME            "net" /**< vmm/net 节点名 */
#define VMM_DEVICE_TREE_NETSTACK_NODE_NAME          "hoststack" /**< vmm/net/hoststack 节点名（主机协议栈配置） */
/** @} */

/** @name 内存节点及其属性名
 * @{
 */
#define VMM_DEVICE_TREE_MEMORY_NODE_NAME            "memory" /**< memory 节点名 */
#define VMM_DEVICE_TREE_MEMORY_PHYS_ADDR_ATTR_NAME  "physical_addr" /**< 主机物理内存起始地址属性名 */
#define VMM_DEVICE_TREE_MEMORY_PHYS_SIZE_ATTR_NAME  "physical_size" /**< 主机物理内存大小属性名 */
#define VMM_DEVICE_TREE_RESERVED_MEMORY_NODE_NAME   "reserved-memory" /**< 预留内存节点名 */
/** @} */

/** @name CPU 节点及其属性名
 * @{
 */
#define VMM_DEVICE_TREE_CPUS_NODE_NAME              "cpus" /**< cpus 节点名 */
#define VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME        "interrupts" /**< 中断描述列表属性名 */
#define VMM_DEVICE_TREE_INTERRUPT_CNTRL_ATTR_NAME   "interrupt-controller" /**< 中断控制器标志属性名 */
#define VMM_DEVICE_TREE_ENABLE_METHOD_ATTR_NAME     "enable-method" /**< CPU 启动方式属性名 */
#define VMM_DEVICE_TREE_CPU_CLEAR_ADDR_ATTR_NAME    "cpu-clear-addr" /**< CPU 复位/清除地址属性名 */
#define VMM_DEVICE_TREE_CPU_RELEASE_ADDR_ATTR_NAME  "cpu-release-addr" /**< CPU 释放（启动）地址属性名 */
/** @} */

/** @name 客户机与 VCPU 节点名
 * @{
 */
#define VMM_DEVICE_TREE_GUESTINFO_NODE_NAME         "guests" /**< guests 节点名（所有客户机配置的父节点） */
#define VMM_DEVICE_TREE_VCPUS_NODE_NAME             "vcpus" /**< vcpus 节点名（客户机下全部 VCPU 的父节点） */
#define VMM_DEVICE_TREE_VCPU_TEMPLATE_NODE_NAME     "vcpu_template" /**< vcpu_template 节点名（VCPU 默认配置模板） */
/** @} */

/** @name 客户机端序、VCPU 与地址空间配置属性名
 * @{
 */
#define VMM_DEVICE_TREE_ENDIANNESS_ATTR_NAME        "endianness" /**< 客户机端序属性名 */
#define VMM_DEVICE_TREE_ENDIANNESS_VAL_BIG          "big" /**< endianness 取值：大端 */
#define VMM_DEVICE_TREE_ENDIANNESS_VAL_LITTLE       "little" /**< endianness 取值：小端 */
#define VMM_DEVICE_TREE_START_PC_ATTR_NAME          "start_pc" /**< 客户机起始 PC 属性名 */
#define VMM_DEVICE_TREE_PRIORITY_ATTR_NAME          "priority" /**< VCPU 优先级属性名 */
#define VMM_DEVICE_TREE_TIME_SLICE_ATTR_NAME        "time_slice" /**< VCPU 时间片（纳秒）属性名 */
#define VMM_DEVICE_TREE_DEADLINE_ATTR_NAME          "deadline" /**< VCPU 截止时间属性名 */
#define VMM_DEVICE_TREE_PERIODICITY_ATTR_NAME       "periodicity" /**< VCPU 周期性属性名 */
#define VMM_DEVICE_TREE_ADDRSPACE_NODE_NAME         "addr_space" /**< addr_space 节点名（客户机地址空间配置） */
#define VMM_DEVICE_TREE_GUESTIRQCNT_ATTR_NAME       "guest_irq_count" /**< 客户机中断数量上限属性名 */
/** @} */

/** @name 客户机地址空间映射属性名
 * @{
 */
#define VMM_DEVICE_TREE_MANIFEST_TYPE_ATTR_NAME     "manifest_type" /**< 映射类型属性名 */
#define VMM_DEVICE_TREE_MANIFEST_TYPE_VAL_REAL      "real" /**< manifest_type 取值：真实地址映射 */
#define VMM_DEVICE_TREE_MANIFEST_TYPE_VAL_VIRTUAL   "virtual" /**< manifest_type 取值：虚拟地址映射 */
#define VMM_DEVICE_TREE_MANIFEST_TYPE_VAL_ALIAS     "alias" /**< manifest_type 取值：别名地址映射 */
#define VMM_DEVICE_TREE_ADDRESS_TYPE_ATTR_NAME      "address_type" /**< 地址空间类型属性名 */
#define VMM_DEVICE_TREE_ADDRESS_TYPE_VAL_MEMORY     "memory" /**< address_type 取值：内存空间 */
#define VMM_DEVICE_TREE_ADDRESS_TYPE_VAL_IO         "io" /**< address_type 取值：I/O 空间 */
#define VMM_DEVICE_TREE_GUEST_PHYS_ATTR_NAME        "guest_physical_addr" /**< 客户机物理地址属性名 */
#define VMM_DEVICE_TREE_HOST_PHYS_ATTR_NAME         "host_physical_addr" /**< 主机物理地址属性名 */
#define VMM_DEVICE_TREE_ALIAS_PHYS_ATTR_NAME        "alias_physical_addr" /**< 别名物理地址属性名 */
#define VMM_DEVICE_TREE_PHYS_SIZE_ATTR_NAME         "physical_size" /**< 区域大小属性名 */
#define VMM_DEVICE_TREE_ALIGN_ORDER_ATTR_NAME       "align_order" /**< 分配对齐阶数属性名（按 2 的幂对齐） */
#define VMM_DEVICE_TREE_FIRST_COLOR_ATTR_NAME       "first_color" /**< 缓存着色起始颜色属性名 */
#define VMM_DEVICE_TREE_NUM_COLORS_ATTR_NAME        "num_colors" /**< 缓存着色颜色数量属性名 */
#define VMM_DEVICE_TREE_SHARED_MEM_ATTR_NAME        "shared_mem" /**< 共享内存对象名称属性名 */
#define VMM_DEVICE_TREE_MAP_ORDER_ATTR_NAME         "map_order" /**< 客户机物理地址映射阶数属性名 */
#define VMM_DEVICE_TREE_SWITCH_ATTR_NAME            "switch" /**< 设备切换标识属性名，由具体设备模拟器解释 */
#define VMM_DEVICE_TREE_DOMAIN_ATTR_NAME            "domain" /**< rpmsg 域名称属性名 */
#define VMM_DEVICE_TREE_NODE_ADDR_ATTR_NAME         "node_addr" /**< rpmsg 节点地址属性名 */
#define VMM_DEVICE_TREE_NODE_NS_NAME_ATTR_NAME      "node_ns_name" /**< rpmsg 节点名称空间属性名 */
#define VMM_DEVICE_TREE_BLKDEV_ATTR_NAME            "blkdev" /**< 块设备标识属性名 */
/** @} */

/** @name VCPU 与 VMM 线程绑定属性名
 * @{
 */
#define VMM_DEVICE_TREE_VCPU_AFFINITY_ATTR_NAME     "affinity" /**< VCPU 绑定的主机 CPU 列表属性名 */
#define VMM_DEVICE_TREE_VCPU_POWEROFF_ATTR_NAME     "poweroff" /**< VCPU 关机控制标志属性名 */
#define VMM_DEVICE_TREE_NO_CHILD_PROBE_ATTR_NAME    "no-child-probe" /**< 禁止探测子节点的标志属性名 */
#define VMM_DEVICE_TREE_THREADS_AFFINITY_ATTR_NAME  "threads_affinity" /**< VMM 线程绑定的主机 CPU 列表属性名 */
/** @} */

/**
 * @brief 设备树属性值类型
 *
 * UINT32～PHYSSIZE 为字面量类型，vmm_device_tree_isliteral() 对它们返回
 * TRUE，其单元大小由 vmm_device_tree_literal_size() 给出；STRING 和
 * BYTEARRAY 按原始字节序列保存。
 */
enum vmm_device_tree_attrypes {
    VMM_DEVICE_TREE_ATTRTYPE_UINT32    = 0, /**< 32 位无符号整数（属性中可含多个元素） */
    VMM_DEVICE_TREE_ATTRTYPE_UINT64    = 1, /**< 64 位无符号整数（属性中可含多个元素） */
    VMM_DEVICE_TREE_ATTRTYPE_VIRTADDR  = 2, /**< 虚拟地址（virtual_addr_t） */
    VMM_DEVICE_TREE_ATTRTYPE_VIRTSIZE  = 3, /**< 虚拟大小（virtual_size_t） */
    VMM_DEVICE_TREE_ATTRTYPE_PHYSADDR  = 4, /**< 物理地址（physical_addr_t） */
    VMM_DEVICE_TREE_ATTRTYPE_PHYSSIZE  = 5, /**< 物理大小（physical_size_t） */
    VMM_DEVICE_TREE_ATTRTYPE_STRING    = 6, /**< 以 NUL 结尾的字符串，多个字符串按 NUL 分隔 */
    VMM_DEVICE_TREE_ATTRTYPE_BYTEARRAY = 7, /**< 原始字节数组 */
    VMM_DEVICE_TREE_MAX_ATTRTYPE       = 8  /**< 属性类型数量上限（非法的类型值） */
};

/**
 * @brief 设备树属性
 *
 * 由 vmm_device_tree_setattr() 动态分配并挂入所属节点的 attr_list，
 * 属性删除或节点释放时一并释放。
 */
struct vmm_device_tree_attr {
    double_list_t head;                            /**< 属性链表的链表节点，挂入所属节点的 attr_list */
    char          name[VMM_FIELD_SHORT_NAME_SIZE]; /**< 属性名称 */
    uint32_t      type;                            /**< 属性值类型（VMM_DEVICE_TREE_ATTRTYPE_xxx） */
    void         *value;                           /**< 属性值缓冲区，由 vmm_malloc 分配；len 为 0 时为 NULL */
    uint32_t      len;                             /**< 属性值的字节长度 */
};

/**
 * @brief 设备树节点 ID
 *
 * 用于按名称、device_type 和 compatible 的组合匹配节点。各字符串为空串时
 * 表示该字段不参与匹配；三个字段全为空串的条目作为匹配表的结束标志。
 */
typedef struct vmm_device_tree_nodeid {
    char        name[VMM_FIELD_SHORT_NAME_SIZE]; /**< 节点名称匹配串；空串表示不按名称匹配 */
    char        type[VMM_FIELD_TYPE_SIZE];       /**< device_type 匹配串；空串表示不按设备类型匹配 */
    char        compatible[VMM_FIELD_COMPAT_SIZE]; /**< compatible 匹配串；空串表示不按兼容性匹配 */
    const void *data;                            /**< 关联的附加数据指针，内容与生命周期由定义表项的代码保证 */
} vmm_device_tree_nodeid_t;

/** @brief 节点 ID 表项签名，用于在 __nidtbl 段中识别有效表项 */
#define VMM_DEVICE_TREE_NIDTBL_SIGNATURE 0xDEADF001

/**
 * @brief 节点 ID 表条目
 *
 * 由 VMM_DEVICE_TREE_NIDTBL_ENTRY 在编译期放入 __nidtbl 段，启动时由
 * vmm_device_tree_init() 扫描并复制到内部表中。
 */
struct vmm_device_tree_nidtable_entry {
    uint32_t                 signature; /**< 表项签名（VMM_DEVICE_TREE_NIDTBL_SIGNATURE） */
    char                     subsys[VMM_FIELD_SHORT_NAME_SIZE]; /**< 表项所属子系统名称，用于按子系统过滤 */
    vmm_device_tree_nodeid_t nodeid; /**< 节点匹配信息 */
};

#ifndef __VMM_MODULES__

/**
 * @brief 定义编译期节点 ID 表项
 *
 * 在 __nidtbl 段中生成一个带签名的 struct vmm_device_tree_nidtable_entry，
 * 由 vmm_device_tree_init() 在启动时扫描并复制到内部节点 ID 表。
 *
 * @param nid 表项变量名后缀，宏据此生成变量 __<nid>
 * @param _subsys 所属子系统名称
 * @param _name 节点名称匹配串（可为空串）
 * @param _type device_type 匹配串（可为空串）
 * @param _compat compatible 匹配串（可为空串）
 * @param _data 关联的附加数据指针
 */
#define VMM_DEVICE_TREE_NIDTBL_ENTRY(nid, _subsys, _name, _type, _compat, _data)                                                                     \
    __nidtbl struct vmm_device_tree_nidtable_entry __##nid = {                                                                                       \
        .signature         = VMM_DEVICE_TREE_NIDTBL_SIGNATURE,                                                                                       \
        .subsys            = (_subsys),                                                                                                              \
        .nodeid.name       = (_name),                                                                                                                \
        .nodeid.type       = (_type),                                                                                                                \
        .nodeid.compatible = (_compat),                                                                                                              \
        .nodeid.data       = (_data),                                                                                                                \
    }

#else

/**
 * @brief 定义编译期节点 ID 表项（模块构建下的空实现）
 *
 * 定义 __VMM_MODULES__ 时本宏展开为空，不向 __nidtbl 段添加任何表项。
 */
#define VMM_DEVICE_TREE_NIDTBL_ENTRY(nodeid, _subsys, _name, _type, _compat, _data)

#endif

/**
 * @brief 设备树节点
 *
 * 节点由 vmm_device_tree_addnode() 动态分配，通过 parent/child_list 组成
 * 树形结构，通过 attr_list 保存属性；节点由 ref_count 管理生命周期，
 * 计数归零时释放全部属性并从父节点摘除，子节点需经
 * vmm_device_tree_delnode() 递归删除。
 */
struct vmm_device_tree_node {
    /* Private fields */
    double_list_t                head; /**< 挂入父节点 child_list 的链表节点 */
    vmm_rwlock_t                 attr_lock; /**< 保护 attr_list 的读写锁 */
    double_list_t                attr_list; /**< 属性链表头（元素类型为 struct vmm_device_tree_attr） */
    vmm_rwlock_t                 child_lock; /**< 保护 child_list 的读写锁 */
    double_list_t                child_list; /**< 子节点链表头（元素类型为本结构体） */
    struct xref                  ref_count;  /**< 引用计数，归零时释放节点 */
    /* Public fields */
    char                         name[VMM_FIELD_SHORT_NAME_SIZE]; /**< 节点名称 */
    struct vmm_device_tree_node *parent;                          /**< 父节点指针，根节点为 NULL；非 NULL 时持有父节点的一个引用 */
    void                        *system_data;                     /**< 板级/架构代码用于向设备驱动传递平台数据的指针 */
    void *private;                                                /**< 通用私有数据指针，供调用者自行使用 */
};

typedef struct vmm_device_tree_node vmm_device_tree_node_t;

/** @brief phandle 参数数组的最大长度 */
#define VMM_MAX_PHANDLE_ARGS 8

/**
 * @brief phandle 解析结果，保存被引用节点及其附加参数
 */
struct vmm_device_tree_phandle_args {
    vmm_device_tree_node_t *np; /**< 解析得到的节点指针；成功解析时已增加引用计数，用完后需 dref */
    int                     args_count; /**< args 中有效参数的个数 */
    uint32_t                args[VMM_MAX_PHANDLE_ARGS]; /**< phandle 引用附带的参数，已转换为主机字节序 */
};

/**
 * @brief 判断属性类型是否为字面量类型
 *
 * @param attrtype 属性类型（VMM_DEVICE_TREE_ATTRTYPE_xxx）
 * @return UINT32、UINT64、VIRTADDR、VIRTSIZE、PHYSADDR、PHYSSIZE 返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_isliteral(uint32_t attrtype);

/**
 * @brief 获取字面量属性类型的单元大小
 *
 * @param attrtype 属性类型（VMM_DEVICE_TREE_ATTRTYPE_xxx）
 * @return 该类型单个元素的字节大小；非字面量类型返回 0
 */
uint32_t vmm_device_tree_literal_size(uint32_t attrtype);

/**
 * @brief 根据属性名称推测属性类型
 *
 * 按属性名与设备树已知属性名（model、compatible、reg、interrupts 等）的
 * 对应关系猜测类型，用于从扁平设备树导入属性时确定类型。
 *
 * @param name 属性名称
 * @return 推测出的属性类型（VMM_DEVICE_TREE_ATTRTYPE_xxx）；name 为 NULL
 *         或未知属性名时返回 VMM_DEVICE_TREE_ATTRTYPE_BYTEARRAY
 */
uint32_t vmm_device_tree_estimate_attrtype(const char *name);

/**
 * @brief 获取指定属性的原始值指针
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @return 属性值缓冲区首地址；node/attrib 为 NULL、属性不存在或属性无值时返回 NULL。
 *         指针归属性所有，在属性被删除或节点释放前有效
 */
const void *vmm_device_tree_attrval(const vmm_device_tree_node_t *node, const char *attrib);

/**
 * @brief 获取指定属性的值长度
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @return 属性值的字节长度；node/attrib 为 NULL 或属性不存在时返回 0
 */
uint32_t vmm_device_tree_attrlen(const vmm_device_tree_node_t *node, const char *attrib);

/**
 * @brief 检查设备树节点是否至少具有一个属性
 *
 * @param node 设备树节点指针
 * @return 节点有效且属性链表非空返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_have_attr(const vmm_device_tree_node_t *node);

/**
 * @brief 获取设备树节点的下一个属性
 *
 * @param node 设备树节点指针
 * @param current 当前属性指针；NULL 表示获取第一个属性
 * @return 下一个属性指针，遍历结束或参数无效时返回 NULL。属性归节点所有，
 *         在节点释放或属性删除前有效
 */
struct vmm_device_tree_attr *vmm_device_tree_next_attr(const vmm_device_tree_node_t *node, struct vmm_device_tree_attr *current);

/**
 * @brief 遍历设备树节点的每个属性
 *
 * @param attr 迭代变量（struct vmm_device_tree_attr *）
 * @param node 设备树节点指针
 */
#define vmm_device_tree_for_each_attr(attr, node)                                                                                                    \
    for (attr = vmm_device_tree_next_attr(node, NULL); attr; attr = vmm_device_tree_next_attr(node, attr))

/**
 * @brief 设置设备树节点的指定属性
 *
 * 属性不存在时新建，存在时更新类型和值。属性值按 len 字节拷贝；随后在
 * value_is_be 为 FALSE 时按 type 对应的单元宽度，把每个字面量单元从主机
 * 字节序转换为设备树使用的大端序，为 TRUE 时假定 value 已是设备树格式
 * 并原样拷贝（节点复制时使用）。
 *
 * @param node 设备树节点指针
 * @param name 属性名称
 * @param value 属性值数据指针；len 为 0 时可为 NULL
 * @param type 属性值类型（VMM_DEVICE_TREE_ATTRTYPE_xxx）
 * @param len 属性值的字节长度
 * @param value_is_be 属性值是否已按大端序（设备树格式）准备
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，内存不足返回 VMM_ERR_NOMEM
 */
int vmm_device_tree_setattr(vmm_device_tree_node_t *node, const char *name, void *value, uint32_t type, uint32_t len, bool value_is_be);

/**
 * @brief 按名称获取属性结构
 *
 * @param node 设备树节点指针
 * @param name 属性名称
 * @return 属性结构指针；node/name 为 NULL 或属性不存在时返回 NULL
 */
struct vmm_device_tree_attr *vmm_device_tree_getattr(const vmm_device_tree_node_t *node, const char *name);

/**
 * @brief 删除设备树节点的指定属性
 *
 * 释放属性值和属性结构本身。
 *
 * @param node 设备树节点指针
 * @param name 要删除的属性名称
 * @return 成功返回 VMM_OK；参数非法或属性不存在返回 VMM_ERR_FAIL
 */
int vmm_device_tree_delattr(vmm_device_tree_node_t *node, const char *name);

/**
 * @brief 从指定属性中读取索引处的 8 位无符号整数
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @param index 字节索引（从 0 开始）
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，属性无值或索引越界返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u8_atindex(const vmm_device_tree_node_t *node, const char *attrib, uint8_t *out, int index);

/**
 * @brief 从指定属性中读取 8 位无符号整数数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 字节）
 * @param size 期望读取的字节数
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，属性长度不足返回 VMM_ERR_NOTAVAIL
 *
 * @note 当前实现按属性实际长度拷贝而非按 size 拷贝，当属性长度大于 size
 *       时会写越界；调用者应确保 out 至少可容纳属性实际长度。
 */
int vmm_device_tree_read_u8_array(const vmm_device_tree_node_t *node, const char *attrib, uint8_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个 8 位无符号整数
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_u8(const vmm_device_tree_node_t *node, const char *attrib, uint8_t *out)
{
    return vmm_device_tree_read_u8_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的 16 位无符号整数
 *
 * 属性中不足 16 位的尾部单元按实际字节数读取，16 位单元按大端序转换。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @param index 16 位单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK；参数非法或单元大小异常返回 VMM_ERR_INVALID/VMM_ERR_FAIL，
 *         属性无值或索引越界返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u16_atindex(const vmm_device_tree_node_t *node, const char *attrib, uint16_t *out, int index);

/**
 * @brief 从指定属性中读取 16 位无符号整数数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 16 位单元）
 * @param size 期望读取的 16 位单元个数
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，属性中元素不足返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u16_array(const vmm_device_tree_node_t *node, const char *attrib, uint16_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个 16 位无符号整数
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_u16(const vmm_device_tree_node_t *node, const char *attrib, uint16_t *out)
{
    return vmm_device_tree_read_u16_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的 32 位无符号整数
 *
 * 属性中不足 32 位的尾部单元按实际字节数读取，16/32 位单元按大端序转换。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @param index 32 位单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK；参数非法或单元大小异常返回 VMM_ERR_INVALID/VMM_ERR_FAIL，
 *         属性无值或索引越界返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u32_atindex(const vmm_device_tree_node_t *node, const char *attrib, uint32_t *out, int index);

/**
 * @brief 从指定属性中读取 32 位无符号整数数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 32 位单元）
 * @param size 期望读取的 32 位单元个数
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，属性中元素不足返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u32_array(const vmm_device_tree_node_t *node, const char *attrib, uint32_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个 32 位无符号整数
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_u32(const vmm_device_tree_node_t *node, const char *attrib, uint32_t *out)
{
    return vmm_device_tree_read_u32_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的 64 位无符号整数
 *
 * 属性中不足 64 位的尾部单元按实际字节数读取，16/32/64 位单元按大端序转换。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @param index 64 位单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK；参数非法或单元大小异常返回 VMM_ERR_INVALID/VMM_ERR_FAIL，
 *         属性无值或索引越界返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u64_atindex(const vmm_device_tree_node_t *node, const char *attrib, uint64_t *out, int index);

/**
 * @brief 从指定属性中读取 64 位无符号整数数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 64 位单元）
 * @param size 期望读取的 64 位单元个数
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID，属性中元素不足返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_tree_read_u64_array(const vmm_device_tree_node_t *node, const char *attrib, uint64_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个 64 位无符号整数
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回读取结果的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_u64(const vmm_device_tree_node_t *node, const char *attrib, uint64_t *out)
{
    return vmm_device_tree_read_u64_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的物理地址
 *
 * 按 physical_addr_t 的宽度转发到对应的 u32/u64 读取接口。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回物理地址的输出指针
 * @param index physical_addr_t 单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_physaddr_atindex(const vmm_device_tree_node_t *node, const char *attrib, physical_addr_t *out, int index);

/**
 * @brief 从指定属性中读取物理地址数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 physical_addr_t 单元）
 * @param size 期望读取的 physical_addr_t 单元个数
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_physaddr_array(const vmm_device_tree_node_t *node, const char *attrib, physical_addr_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个物理地址
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回物理地址的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_physaddr(const vmm_device_tree_node_t *node, const char *attrib, physical_addr_t *out)
{

    return vmm_device_tree_read_physaddr_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的物理大小
 *
 * 按 physical_size_t 的宽度转发到对应的 u32/u64 读取接口。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回物理大小的输出指针
 * @param index physical_size_t 单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_physsize_atindex(const vmm_device_tree_node_t *node, const char *attrib, physical_size_t *out, int index);

/**
 * @brief 从指定属性中读取物理大小数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 physical_size_t 单元）
 * @param size 期望读取的 physical_size_t 单元个数
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_physsize_array(const vmm_device_tree_node_t *node, const char *attrib, physical_size_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个物理大小
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回物理大小的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_physsize(const vmm_device_tree_node_t *node, const char *attrib, physical_size_t *out)
{

    return vmm_device_tree_read_physsize_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的虚拟地址
 *
 * 按 virtual_addr_t 的宽度转发到对应的 u32/u64 读取接口。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回虚拟地址的输出指针
 * @param index virtual_addr_t 单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_virtaddr_atindex(const vmm_device_tree_node_t *node, const char *attrib, virtual_addr_t *out, int index);

/**
 * @brief 从指定属性中读取虚拟地址数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 virtual_addr_t 单元）
 * @param size 期望读取的 virtual_addr_t 单元个数
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_virtaddr_array(const vmm_device_tree_node_t *node, const char *attrib, virtual_addr_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个虚拟地址
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回虚拟地址的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_virtaddr(const vmm_device_tree_node_t *node, const char *attrib, virtual_addr_t *out)
{

    return vmm_device_tree_read_virtaddr_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取索引处的虚拟大小
 *
 * 按 virtual_size_t 的宽度转发到对应的 u32/u64 读取接口。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回虚拟大小的输出指针
 * @param index virtual_size_t 单元的索引（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_virtsize_atindex(const vmm_device_tree_node_t *node, const char *attrib, virtual_size_t *out, int index);

/**
 * @brief 从指定属性中读取虚拟大小数组
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 目标缓冲区（至少可容纳 size 个 virtual_size_t 单元）
 * @param size 期望读取的 virtual_size_t 单元个数
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_read_virtsize_array(const vmm_device_tree_node_t *node, const char *attrib, virtual_size_t *out, size_t size);

/**
 * @brief 从指定属性中读取一个虚拟大小
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回虚拟大小的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_device_tree_read_virtsize(const vmm_device_tree_node_t *node, const char *attrib, virtual_size_t *out)
{
    return vmm_device_tree_read_virtsize_array(node, attrib, out, 1);
}

/**
 * @brief 从指定属性中读取字符串值
 *
 * 返回属性值缓冲区起始处的字符串（设备树字符串属性以 NUL 结尾），指针
 * 指向属性内部存储，其生命周期与属性值一致，调用者不应修改或释放。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param out 用于返回字符串指针的输出参数
 * @return 成功返回 VMM_OK，参数无效、属性不存在或属性无值时返回错误码
 */
int vmm_device_tree_read_string(const vmm_device_tree_node_t *node, const char *attrib, const char **out);

/**
 * @brief 在字符串列表属性中查找指定字符串
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param string 待匹配的字符串
 * @return 找到时返回该字符串在列表中的索引（从 0 开始），未找到或属性无效时返回负的错误码
 */
int vmm_device_tree_match_string(vmm_device_tree_node_t *node, const char *attrib, const char *string);

/**
 * @brief 统计字符串列表属性中的字符串数量
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @return 成功时返回字符串数量，属性无效或格式错误时返回负的错误码
 */
int vmm_device_tree_count_strings(vmm_device_tree_node_t *node, const char *attrib);

/**
 * @brief 获取字符串列表属性中指定索引处的字符串
 *
 * 返回的字符串指针指向属性内部存储，其生命周期与属性值一致。
 *
 * @param node 设备树节点指针
 * @param attrib 属性名称
 * @param index 字符串索引（从 0 开始，不能为负）
 * @param out 用于返回字符串指针的输出参数
 * @return 成功时返回字符串长度（不含结尾 NUL），失败时返回负的错误码
 */
int vmm_device_tree_string_index(vmm_device_tree_node_t *node, const char *attrib, int index, const char **out);

/**
 * @brief 获取 u32 属性遍历位置上的元素
 *
 * cur 为 NULL 时返回属性首元素；cur 位于属性范围内时返回 cur 本身，并将
 * 该元素的值写入 val；cur 超出范围时返回 NULL。
 *
 * @param attr 属性结构体指针
 * @param cur 当前遍历位置指针，NULL 表示从头开始
 * @param val 用于返回元素值的输出指针，可为 NULL
 * @return 元素指针，属性无效或位置越界时返回 NULL
 *
 * @note 当前实现使用 ret = cur++ 只递增了局部指针副本，返回的仍是 cur，
 *       因此 vmm_device_tree_for_each_u32() 以返回值推进游标时无法前进。
 */
const uint32_t *vmm_device_tree_next_u32(struct vmm_device_tree_attr *attr, const uint32_t *cur, uint32_t *val);

/**
 * @brief 获取字符串列表属性中的下一个字符串
 *
 * @param attr 属性结构体指针
 * @param cur 当前字符串指针，NULL 表示从头开始
 * @return 下一个字符串指针，遍历结束或参数无效时返回 NULL
 */
const char *vmm_device_tree_next_string(struct vmm_device_tree_attr *attr, const char *cur);

/**
 * @brief 遍历属性中的全部 u32 元素
 *
 * 宏展开为一个 for 循环：attr 保存取得的属性指针，p 为当前元素指针，
 * u 在每次迭代中保存当前元素值。属性不存在时循环不执行。
 *
 * @note 受 vmm_device_tree_next_u32() 当前实现限制，属性非空时传入的游标
 *       会被原样返回，循环将反复处理首个元素，无法遍历后续元素。
 */
#define vmm_device_tree_for_each_u32(np, attrname, attr, p, u)                                                                                       \
    for (attr = vmm_device_tree_getattr(np, attrname), p = vmm_device_tree_next_u32(attr, NULL, &u); p; p = vmm_device_tree_next_u32(attr, p, &u))

/**
 * @brief 遍历属性中的全部字符串
 *
 * 宏展开为一个 for 循环：attr 保存取得的属性指针，s 为当前字符串指针。
 * 属性不存在时循环不执行。
 */
#define vmm_device_tree_for_each_string(np, attrname, attr, s)                                                                                       \
    for (attr = vmm_device_tree_getattr(np, attrname), s = vmm_device_tree_next_string(attr, NULL); s; s = vmm_device_tree_next_string(attr, s))

/**
 * @brief 获取设备树节点的完整路径
 *
 * 将节点从根开始的路径写入 out（根节点的路径为 "/"），缓冲区不足时返回错误。
 *
 * @param out 用于返回路径字符串的缓冲区
 * @param out_len 输出缓冲区的最大长度
 * @param node 设备树节点指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_getpath(char *out, size_t out_len, const vmm_device_tree_node_t *node);

/**
 * @brief 根据相对路径获取设备树节点的子节点
 *
 * 返回的节点已增加引用计数，调用者使用完毕后必须调用
 * vmm_device_tree_dref_node() 释放。
 *
 * @param node 起始设备树节点指针
 * @param path 相对于 node 的路径字符串
 * @return 找到时返回子节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_getchild(vmm_device_tree_node_t *node, const char *path);

/**
 * @brief 根据绝对路径查找设备树节点
 *
 * 返回的节点已增加引用计数，调用者使用完毕后必须调用
 * vmm_device_tree_dref_node() 释放。
 *
 * @param path 绝对路径字符串；NULL 表示返回根节点
 * @return 找到时返回节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_getnode(const char *path);

/**
 * @brief 将设备树节点与节点 ID 匹配表进行比较
 *
 * @param matches 节点 ID 匹配表指针
 * @param node 设备树节点指针
 * @return 匹配时返回匹配表中的表项指针，否则返回 NULL
 */
const vmm_device_tree_nodeid_t *vmm_device_tree_match_node(const vmm_device_tree_nodeid_t *matches, const vmm_device_tree_node_t *node);

/**
 * @brief 从指定节点开始查找第一个与匹配表匹配的节点
 *
 * 先检查 node 自身，再递归检查其所有后代；node 为 NULL 时从根节点开始。
 * 返回的节点已增加引用计数，调用者使用完毕后必须调用
 * vmm_device_tree_dref_node() 释放。
 *
 * @param node 起始设备树节点指针，NULL 表示从根节点开始
 * @param matches 节点 ID 匹配表指针
 * @return 找到时返回节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_find_matching(vmm_device_tree_node_t *node, const vmm_device_tree_nodeid_t *matches);

/**
 * @brief 遍历所有匹配的节点并对每个匹配项调用回调
 *
 * node 为 NULL 时从根节点开始；遍历包含 node 自身及其所有后代。回调
 * found 的参数依次为当前节点、匹配到的节点 ID 表项和 found_data。
 * 回调执行期间节点引用有效，回调返回后调用者不应继续持有该指针。
 *
 * @param node 起始设备树节点，NULL 表示从根节点开始
 * @param matches 节点 ID 匹配表指针，NULL 时直接返回
 * @param found 匹配节点的回调函数，NULL 时直接返回
 * @param found_data 传递给回调的用户数据指针
 */
void vmm_device_tree_iterate_matching(
    vmm_device_tree_node_t *node, const vmm_device_tree_nodeid_t                                         *matches,
    void (*found)(vmm_device_tree_node_t *node, const vmm_device_tree_nodeid_t *match, void *data), void *found_data);

/**
 * @brief 查找具有指定设备类型和兼容字符串的节点
 *
 * 从 node（NULL 表示根节点）开始查找，包含 node 自身及其后代。返回的
 * 节点已增加引用计数，调用者使用完毕后必须调用 vmm_device_tree_dref_node()
 * 释放。
 *
 * @param node 起始设备树节点，NULL 表示从根节点开始
 * @param device_type 设备类型字符串，NULL 表示不限制类型
 * @param compatible 兼容字符串
 * @return 找到时返回节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_find_compatible(vmm_device_tree_node_t *node, const char *device_type, const char *compatible);

/**
 * @brief 检查设备树节点是否具有指定的兼容字符串
 *
 * @param node 设备树节点指针
 * @param compatible 兼容字符串
 * @return 具有该兼容字符串返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_is_compatible(const vmm_device_tree_node_t *node, const char *compatible);

/**
 * @brief 根据 phandle 值查找设备树节点
 *
 * 从根节点开始递归查找 phandle 属性等于指定值的节点。返回的节点已增加
 * 引用计数，调用者使用完毕后必须调用 vmm_device_tree_dref_node() 释放。
 *
 * @param phandle phandle 句柄值
 * @return 找到时返回节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_find_node_by_phandle(uint32_t phandle);

/**
 * @brief 解析 phandle 列表属性中指定索引处引用的节点
 *
 * 等价于以固定参数个数 0 调用 phandle 列表解析接口，适用于属性中只包含
 * phandle 而不带参数的场景。返回的节点已增加引用计数，调用者使用完毕后
 * 必须调用 vmm_device_tree_dref_node() 释放。
 *
 * @param node 设备树节点指针
 * @param phandle_name phandle 列表属性名称
 * @param index 列表项索引（从 0 开始，不能为负）
 * @return 成功返回节点指针（已增加引用计数），失败返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_parse_phandle(const vmm_device_tree_node_t *node, const char *phandle_name, int index);

/**
 * @brief 解析 phandle 列表属性中指定索引处的节点及其参数
 *
 * 用于解析由 phandle 及其参数单元组成的列表。cells_name 指定提供者节点
 * 中描述参数单元数量的属性名，每个 phandle 后面的参数个数由该属性决定。
 *
 * 示例：
 *   phandle1: node1 { #list-cells = <2>; }
 *   phandle2: node2 { #list-cells = <1>; }
 *   node3 { list = <&phandle1 1 2 &phandle2 3>; }
 * 调用 vmm_device_tree_parse_phandle_with_args(node3, "list", "#list-cells", 1, &out)
 * 可得到 node2。
 *
 * 成功时 out->np 指向解析到的节点（已增加引用计数），调用者使用完毕后必须
 * 调用 vmm_device_tree_dref_node() 释放；out 为 NULL 时只进行解析校验。
 *
 * @param node 设备树节点指针
 * @param list_name phandle 列表属性名称
 * @param cells_name 描述参数单元数量的属性名称
 * @param index 列表项索引（从 0 开始，不能为负）
 * @param out 用于返回解析结果的输出结构，可为 NULL
 * @return 成功返回 VMM_OK，索引为负返回 VMM_ERR_INVALID，列表项为空或不存在返回 VMM_ERR_NOENT，其它失败返回错误码
 *
 * @note 参数单元数超过 VMM_MAX_PHANDLE_ARGS 时按 VMM_MAX_PHANDLE_ARGS 截断。
 */
int vmm_device_tree_parse_phandle_with_args(
    const vmm_device_tree_node_t *node, const char *list_name, const char *cells_name, int index, struct vmm_device_tree_phandle_args *out);

/**
 * @brief 解析 phandle 列表属性中指定索引处的节点及其固定数量参数
 *
 * 与 vmm_device_tree_parse_phandle_with_args() 类似，但每个 phandle 后面的
 * 参数个数固定为 cells_count，不从提供者节点读取单元数量属性。
 *
 * 示例：
 *   phandle1: node1 { }
 *   phandle2: node2 { }
 *   node3 { list = <&phandle1 0 2 &phandle2 2 3>; }
 * 调用 vmm_device_tree_parse_phandle_with_fixed_args(node3, "list", 2, 1, &out)
 * 可得到 node2。
 *
 * 成功时 out->np 指向解析到的节点（已增加引用计数），调用者使用完毕后必须
 * 调用 vmm_device_tree_dref_node() 释放；out 为 NULL 时只进行解析校验。
 *
 * @param node 设备树节点指针
 * @param list_name phandle 列表属性名称
 * @param cells_count 每个 phandle 后面的固定参数单元个数
 * @param index 列表项索引（从 0 开始，不能为负）
 * @param out 用于返回解析结果的输出结构，可为 NULL
 * @return 成功返回 VMM_OK，索引为负返回 VMM_ERR_INVALID，列表项为空或不存在返回 VMM_ERR_NOENT，其它失败返回错误码
 *
 * @note 参数单元数超过 VMM_MAX_PHANDLE_ARGS 时按 VMM_MAX_PHANDLE_ARGS 截断。
 */
int vmm_device_tree_parse_phandle_with_fixed_args(
    const vmm_device_tree_node_t *node, const char *list_name, int cells_count, int index, struct vmm_device_tree_phandle_args *out);

/**
 * @brief 统计 phandle 列表属性中的条目数量
 *
 * 逐个解析列表项，参数单元数量由 cells_name 指定的属性确定。空 phandle
 * 条目也会计入数量。
 *
 * @param node 设备树节点指针
 * @param list_name 列表属性名称
 * @param cells_name 描述参数单元数量的属性名称
 * @return 成功返回条目数量，失败返回负的错误码
 */
int vmm_device_tree_count_phandle_with_args(const vmm_device_tree_node_t *node, const char *list_name, const char *cells_name);

/**
 * @brief 增加设备树节点的引用计数
 *
 * @param node 设备树节点指针
 * @return 传入的节点指针；node 为 NULL 时返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_ref_node(vmm_device_tree_node_t *node);

/**
 * @brief 减少设备树节点的引用计数，计数归零时释放节点
 *
 * 节点被释放时会释放其全部属性并从父节点的子节点链表中摘除；子节点不会
 * 随节点释放自动递归释放，应先通过 vmm_device_tree_delnode() 删除。
 * 调用后不应再使用该节点指针，除非调用者还持有其它引用。
 *
 * @param node 设备树节点指针，可为 NULL
 */
void vmm_device_tree_dref_node(vmm_device_tree_node_t *node);

/**
 * @brief 检查设备树节点是否拥有子节点
 *
 * @param node 设备树节点指针
 * @return 拥有子节点返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_have_child(const vmm_device_tree_node_t *node);

/**
 * @brief 获取设备树节点的下一个子节点
 *
 * 返回的子节点已增加引用计数；若 current 非 NULL，函数在返回前会释放
 * current 的引用，因此循环中无需再手动释放上一轮的子节点。
 *
 * @param node 父设备树节点指针
 * @param current 当前子节点，NULL 表示获取第一个子节点
 * @return 下一个子节点指针（已增加引用计数），没有更多子节点时返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_next_child(const vmm_device_tree_node_t *node, vmm_device_tree_node_t *current);

/**
 * @brief 遍历设备树节点的所有子节点
 *
 * 宏展开为一个 for 循环，child 在每次迭代中指向当前子节点并持有其引用。
 * 若需要在循环中途跳出，必须在跳出前对当前 child 调用
 * vmm_device_tree_dref_node()，否则会泄漏引用。
 */
#define vmm_device_tree_for_each_child(child, node)                                                                                                  \
    for (child = vmm_device_tree_next_child(node, NULL); child; child = vmm_device_tree_next_child(node, child))

/**
 * @brief 按名称查找子节点
 *
 * 名称比较不区分大小写。返回的子节点已增加引用计数，调用者使用完毕后
 * 必须调用 vmm_device_tree_dref_node() 释放。
 *
 * @param node 父设备树节点指针
 * @param name 子节点名称
 * @return 找到时返回子节点指针（已增加引用计数），否则返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_get_child_by_name(vmm_device_tree_node_t *node, const char *name);

/**
 * @brief 在设备树中创建新的子节点
 *
 * parent 为 NULL 时使用根节点作为父节点，根节点不存在时新节点不会挂入
 * 任何父节点。若同级已存在同名节点则创建失败。新节点的名称超长时会被
 * 截断（不保证以 NUL 结尾）。新节点初始引用计数为 1，由设备树内部持有，
 * 调用者不应释放该初始引用。
 *
 * @param parent 父设备树节点，NULL 表示根节点
 * @param name 新节点名称
 * @return 成功返回新节点指针，名称为空、同名节点已存在或内存不足时返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_addnode(vmm_device_tree_node_t *parent, const char *name);

/**
 * @brief 将源节点及其属性、子节点递归复制到目标父节点下
 *
 * src 不能是 parent 本身或其祖先节点，否则会形成环并返回错误。复制使用
 * 新建节点，属性值按原有类型和长度复制。
 *
 * @param parent 目标父设备树节点
 * @param name 新节点名称
 * @param src 源设备树节点
 * @return 成功返回 VMM_OK，参数无效、src 为 parent 的祖先、同名节点已存在或复制失败时返回错误码
 */
int vmm_device_tree_copynode(vmm_device_tree_node_t *parent, const char *name, vmm_device_tree_node_t *src);

/**
 * @brief 递归删除指定节点
 *
 * 先递归删除所有子节点，再释放节点自身的引用；引用计数归零时节点会从
 * 父节点的子节点链表中摘除并释放。若仍有其它引用，节点暂不释放。
 *
 * @param node 待删除的设备树节点指针
 * @return 成功返回 VMM_OK，node 为 NULL 或子节点删除失败时返回错误码
 */
int vmm_device_tree_delnode(vmm_device_tree_node_t *node);

/**
 * @brief 获取设备树节点的时钟频率
 *
 * 读取节点的 "clock-frequency" 属性（Hz）。
 *
 * @param node 设备树节点指针
 * @param clock_freq 用于返回时钟频率值的输出指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_clock_frequency(vmm_device_tree_node_t *node, uint32_t *clock_freq);

/**
 * @brief 获取设备树节点描述的中断数量
 *
 * 优先按 "interrupts-extended" 属性统计；否则根据中断父节点的
 * "#interrupt-cells" 和 "interrupts" 属性长度换算。
 *
 * @param node 设备树节点指针
 * @return 中断数量；无法解析时返回 0
 */
uint32_t vmm_device_tree_irq_count(vmm_device_tree_node_t *node);

/**
 * @brief 查找设备树节点的中断控制器父节点
 *
 * 沿 "interrupt-parent" 属性逐级向上查找（没有该属性时回退到父节点），
 * 直到节点具备 "#interrupt-cells" 属性。返回的节点已增加引用计数，调用者
 * 使用完毕后必须调用 vmm_device_tree_dref_node() 释放。
 *
 * @param child 起始子设备树节点指针
 * @return 中断控制器父节点指针（已增加引用计数），未找到时返回 NULL
 */
vmm_device_tree_node_t *vmm_device_tree_irq_find_parent(vmm_device_tree_node_t *child);

/**
 * @brief 解析设备树节点的第 index 个中断描述
 *
 * 优先解析 "interrupts-extended" 属性；否则结合 "interrupts" 属性与中断
 * 父节点的 "#interrupt-cells" 解析。若找不到中断父节点，则直接把
 * "interrupts" 中该索引处的单元值作为唯一参数返回，并将 out_irq->np 置为
 * NULL。成功时 out_irq 中的参数已转换为 CPU 字节序；若 out_irq->np 非
 * NULL，则其指向的节点已增加引用计数，调用者使用完毕后必须调用
 * vmm_device_tree_dref_node() 释放。
 *
 * @param device 设备树节点指针
 * @param index 中断属性数组中的索引位置
 * @param out_irq 用于返回解析后的中断描述
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_irq_parse_one(vmm_device_tree_node_t *device, int index, struct vmm_device_tree_phandle_args *out_irq);

/**
 * @brief 查找绑定指定设备树节点的主机中断域
 *
 * @param dev 设备树节点指针
 * @return 匹配的主机中断域指针，未找到时返回 NULL
 */
struct vmm_host_irq_domain *vmm_device_tree_irq_domain_find(vmm_device_tree_node_t *dev);

/**
 * @brief 解析设备树节点的中断并映射为主机中断号
 *
 * @param dev 设备树节点指针
 * @param index 中断属性数组中的索引位置
 * @return 成功返回主机中断号，解析或映射失败时返回 0
 */
uint32_t vmm_device_tree_irq_parse_map(vmm_device_tree_node_t *dev, int index);

/**
 * @brief 检查设备树节点是否可用
 *
 * 节点没有 "status" 属性时视为可用；存在该属性时仅当值为 "okay" 或
 * "ok" 才视为可用，其余取值（包括 "disabled"）均视为不可用。
 *
 * @param node 设备树节点指针
 * @return 可用返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_is_available(const vmm_device_tree_node_t *node);

/**
 * @brief 获取设备树别名的 ID
 *
 * 在 "/aliases" 节点中查找指向 node 且名称以 stem 开头的别名，返回别名
 * 名称末尾的数字部分。
 *
 * @param node 设备树节点指针
 * @param stem 别名前缀字符串
 * @return 成功返回别名 ID（大于等于 0），"/aliases" 不存在或未找到匹配别名时返回负的错误码
 */
int vmm_device_tree_alias_get_id(vmm_device_tree_node_t *node, const char *stem);

/**
 * @brief 获取设备树节点指定寄存器集的大小
 *
 * 根据父节点的 "#address-cells" 和 "#size-cells" 从 "reg" 属性中解析
 * 第 regset 个寄存器集的大小，结果以字节为单位。
 *
 * @param node 设备树节点指针
 * @param size 用于返回寄存器集大小的输出指针
 * @param regset 寄存器集索引号（从 0 开始）
 * @return 成功返回 VMM_OK；节点使用 "virtual-reg" 时返回 VMM_ERR_NOTAVAIL；其它失败返回错误码
 */
int vmm_device_tree_regsize(vmm_device_tree_node_t *node, physical_size_t *size, int regset);

/**
 * @brief 获取设备树节点指定寄存器集的物理地址
 *
 * 从 "reg" 属性解析第 regset 个寄存器集的地址，并沿父节点的 "ranges"
 * 属性进行地址转换。
 *
 * @param node 设备树节点指针
 * @param addr 用于返回物理地址的输出指针
 * @param regset 寄存器集索引号（从 0 开始）
 * @return 成功返回 VMM_OK；节点使用 "virtual-reg" 时返回 VMM_ERR_NOTAVAIL；其它失败返回错误码
 */
int vmm_device_tree_regaddr(vmm_device_tree_node_t *node, physical_addr_t *addr, int regset);

/**
 * @brief 将设备树节点的寄存器映射到虚拟地址空间
 *
 * 若节点存在 "virtual-reg" 属性，则直接返回该属性中第 regset 个虚拟地址；
 * 否则根据 "reg" 属性得到物理地址和大小，并调用 vmm_host_iomap() 建立映射。
 *
 * @param node 设备树节点指针
 * @param addr 用于返回虚拟地址的输出指针
 * @param regset 寄存器集索引号（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_regmap(vmm_device_tree_node_t *node, virtual_addr_t *addr, int regset);

/**
 * @brief 取消设备树节点寄存器的虚拟地址映射
 *
 * 节点存在 "virtual-reg" 属性时无需映射，直接返回 VMM_OK；否则校验虚拟
 * 地址对应的映射大小与寄存器集大小一致后调用 vmm_host_iounmap()。
 *
 * @param node 设备树节点指针
 * @param addr 待取消映射的虚拟地址
 * @param regset 寄存器集索引号（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_regunmap(vmm_device_tree_node_t *node, virtual_addr_t addr, int regset);

/**
 * @brief 根据寄存器名称查找对应的寄存器集索引
 *
 * 在节点的 "reg-names" 字符串列表中查找 regname。
 *
 * @param node 设备树节点指针
 * @param regname 寄存器名称字符串
 * @return 找到时返回寄存器集索引（大于等于 0），失败返回负的错误码
 */
int vmm_device_tree_regname_to_regset(vmm_device_tree_node_t *node, const char *regname);

/**
 * @brief 按寄存器名称映射设备树寄存器区域
 *
 * 先通过 "reg-names" 找到寄存器集索引，再调用
 * vmm_device_tree_regmap() 建立映射。
 *
 * @param node 设备树节点指针
 * @param addr 用于返回虚拟地址的输出指针
 * @param regname 寄存器名称字符串
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_regmap_byname(vmm_device_tree_node_t *node, virtual_addr_t *addr, const char *regname);

/**
 * @brief 按寄存器名称取消映射设备树寄存器区域
 *
 * 先通过 "reg-names" 找到寄存器集索引，再调用
 * vmm_device_tree_regunmap() 取消映射。
 *
 * @param node 设备树节点指针
 * @param addr 待取消映射的虚拟地址
 * @param regname 寄存器名称字符串
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_regunmap_byname(vmm_device_tree_node_t *node, virtual_addr_t addr, const char *regname);

/**
 * @brief 请求并映射设备树节点的寄存器资源到虚拟地址
 *
 * 根据 "reg" 属性得到物理地址和大小，先调用 vmm_request_mem_region()
 * 声明资源，再调用 vmm_host_iomap() 建立映射。节点使用 "virtual-reg"
 * 时直接返回 VMM_ERR_INVALID。
 *
 * @param node 设备树节点指针
 * @param addr 用于返回虚拟地址的输出指针
 * @param regset 寄存器集索引号（从 0 开始）
 * @param resname 资源名称字符串
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_request_regmap(vmm_device_tree_node_t *node, virtual_addr_t *addr, int regset, const char *resname);

/**
 * @brief 取消映射并释放设备树寄存器资源
 *
 * 校验映射大小后调用 vmm_host_iounmap() 取消映射，再调用
 * vmm_release_mem_region() 释放资源。节点使用 "virtual-reg" 时返回
 * VMM_ERR_INVALID。
 *
 * @param node 设备树节点指针
 * @param addr 待取消映射的虚拟地址
 * @param regset 寄存器集索引号（从 0 开始）
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_device_tree_regunmap_release(vmm_device_tree_node_t *node, virtual_addr_t addr, int regset);

/**
 * @brief 检查设备树节点的寄存器是否使用大端字节序
 *
 * 节点存在 "big-endian" 属性时返回 TRUE；当编译配置 CONFIG_CPU_BE
 * （大端 CPU）且节点存在 "native-endian" 属性时也返回 TRUE。
 *
 * @param node 设备树节点指针
 * @return 使用大端字节序返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_is_reg_big_endian(vmm_device_tree_node_t *node);

/**
 * @brief 检查设备树节点是否标记为 DMA 一致性设备
 *
 * @param node 设备树节点指针
 * @return 节点存在 "dma-coherent" 属性时返回 TRUE，否则返回 FALSE
 */
bool vmm_device_tree_is_dma_coherent(vmm_device_tree_node_t *node);

/**
 * @brief 初始化设备树预留内存
 *
 * 查找 "/reserved-memory" 节点，遍历其子节点并把每个 "reg" 区间通过
 * vmm_host_ram_reserve() 预留。预留失败会被忽略，函数始终返回 VMM_OK。
 *
 * @return 始终返回 VMM_OK
 */
int vmm_device_tree_reserved_memory_init(void);

/**
 * @brief 获取设备树节点 ID 表的表项数量
 *
 * @return 节点 ID 表项数量
 */
uint32_t vmm_device_tree_nidtable_count(void);

/**
 * @brief 按索引获取节点 ID 表项
 *
 * 返回的表项指向设备树内部存储，调用者不应释放。
 *
 * @param index 表项索引
 * @return 表项指针，索引越界时返回 NULL
 */
struct vmm_device_tree_nidtable_entry *vmm_device_tree_nidtable_get(int index);

/**
 * @brief 创建设备树节点 ID 匹配表
 *
 * 从节点 ID 表中筛选出属于 subsys 子系统的表项，复制为一个以全零表项
 * 结尾的匹配表。subsys 为 NULL 时包含所有表项。返回的匹配表由调用者
 * 通过 vmm_device_tree_nidtable_destroy_matches() 释放。
 *
 * @param subsys 子系统名称字符串，NULL 表示不筛选
 * @return 成功返回匹配表指针，没有匹配项或内存不足时返回 NULL
 */
const vmm_device_tree_nodeid_t *vmm_device_tree_nidtable_create_matches(const char *subsys);

/**
 * @brief 销毁设备树节点 ID 匹配表
 *
 * @param matches 由 vmm_device_tree_nidtable_create_matches() 返回的匹配表指针，可为 NULL
 */
void vmm_device_tree_nidtable_destroy_matches(const vmm_device_tree_nodeid_t *matches);

/**
 * @brief 初始化设备树
 *
 * 清零设备树控制结构，调用 arch_device_tree_populate() 填充板级设备树，
 * 然后扫描架构相关的 NodeID 表区域，按签名复制有效的表项。没有 NodeID
 * 表时直接返回 VMM_OK。
 *
 * @return 成功返回 VMM_OK，填充设备树或分配内存失败时返回错误码
 */
int vmm_device_tree_init(void);

#endif /* __VMM_DEVICE_TREE_H_ */
