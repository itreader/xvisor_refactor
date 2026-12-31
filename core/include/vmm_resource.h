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
 * @file vmm_resource.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 任意资源（含I/O内存和I/O端口）管理
 * host IO space and host memory space.
 *
 * This header has been largely adapted from Linux sources:
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  linux/include/linux/ioport.h
 *
 * ioport.h Definitions of routines for detecting, reserving and
 *      allocating system resources.
 *
 * Authors: Linus Torvalds
 */

#ifndef __VMM_RESOURCE_H__
#define __VMM_RESOURCE_H__

#include <vmm_types.h>

struct vmm_device;
struct vmm_resource;

typedef struct vmm_device   vmm_device_t;
typedef struct vmm_resource vmm_resource_t;

/*
 * Resources are tree-like, allowing
 * nesting etc..
 */
/**
 * @brief 资源结构，描述 I/O 内存或 I/O 端口资源的地址范围与标志
 *
 * @details 资源以树形组织：parent 指向所属父资源，sibling 链接同一父资源下
 *          的下一个资源，child 指向第一个子资源。I/O 端口资源和 I/O 内存
 *          资源分别挂在 vmm_hostio_resource 与 vmm_hostmem_resource 之下。
 */
struct vmm_resource {
    resource_size_t      start;   /**< 起始地址（含） */
    resource_size_t      end;     /**< 结束地址（含） */
    const char          *name;    /**< 资源名称 */
    uint64_t             flags;   /**< VMM_IORESOURCE_* 标志位 */
    struct vmm_resource *parent;  /**< 父资源节点（根资源为 NULL） */
    struct vmm_resource *sibling; /**< 同一父资源下的下一个兄弟资源 */
    struct vmm_resource *child;   /**< 第一个子资源节点 */
};

/*
 * IO resources have these defined flags.
 */
/** @name 资源类型与通用标志
 * @{
 */
/** @brief 总线相关的低位标志掩码 */
#define VMM_IORESOURCE_BITS             0x000000ff /* Bus-specific bits */

/** @brief 资源类型字段掩码 */
#define VMM_IORESOURCE_TYPE_BITS        0x00001f00 /* Resource type */
/** @brief PCI/ISA I/O 端口资源类型 */
#define VMM_IORESOURCE_IO               0x00000100 /* PCI/ISA I/O ports */
/** @brief 内存映射（MMIO）资源类型 */
#define VMM_IORESOURCE_MEM              0x00000200
/** @brief 设备寄存器偏移资源类型 */
#define VMM_IORESOURCE_REG              0x00000300 /* Register offsets */
/** @brief 中断号资源类型 */
#define VMM_IORESOURCE_IRQ              0x00000400
/** @brief DMA 通道资源类型 */
#define VMM_IORESOURCE_DMA              0x00000800
/** @brief 总线号资源类型 */
#define VMM_IORESOURCE_BUS              0x00001000

/** @brief 可预取资源，读取无副作用 */
#define VMM_IORESOURCE_PREFETCH         0x00002000 /* No side effects */
/** @brief 资源只读 */
#define VMM_IORESOURCE_READONLY         0x00004000
/** @brief 资源可缓存 */
#define VMM_IORESOURCE_CACHEABLE        0x00008000
/** @brief 资源以范围长度描述 */
#define VMM_IORESOURCE_RANGELENGTH      0x00010000
/** @brief 资源可被影子副本覆盖 */
#define VMM_IORESOURCE_SHADOWABLE       0x00020000

/** @brief size 字段表示对齐值 */
#define VMM_IORESOURCE_SIZEALIGN        0x00040000 /* size indicates alignment */
/** @brief start 字段表示对齐值 */
#define VMM_IORESOURCE_STARTALIGN       0x00080000 /* start field is alignment */

/** @brief 64 位内存资源 */
#define VMM_IORESOURCE_MEM_64           0x00100000
/** @brief 由桥设备转发的窗口资源 */
#define VMM_IORESOURCE_WINDOW           0x00200000 /* forwarded by bridge */
/** @brief 资源由软件复用（多个使用者共享） */
#define VMM_IORESOURCE_MUXED            0x00400000 /* Resource is software muxed */

/** @brief 独占资源，用户态不得映射 */
#define VMM_IORESOURCE_EXCLUSIVE        0x08000000 /* Userland may not map this resource */
/** @brief 资源当前被禁用 */
#define VMM_IORESOURCE_DISABLED         0x10000000
/** @brief 尚未为资源分配地址 */
#define VMM_IORESOURCE_UNSET            0x20000000 /* No address assigned yet */
/** @brief 地址由系统自动分配 */
#define VMM_IORESOURCE_AUTO             0x40000000
/** @brief 资源已被驱动标记为占用 */
#define VMM_IORESOURCE_BUSY             0x80000000 /* Driver has marked this resource busy */
/** @} */

/* PnP IRQ specific bits (VMM_IORESOURCE_BITS) */
/** @name PnP 中断标志
 * @{
 */
/** @brief 上升沿触发 */
#define VMM_IORESOURCE_IRQ_HIGHEDGE     (1 << 0)
/** @brief 下降沿触发 */
#define VMM_IORESOURCE_IRQ_LOWEDGE      (1 << 1)
/** @brief 高电平触发 */
#define VMM_IORESOURCE_IRQ_HIGHLEVEL    (1 << 2)
/** @brief 低电平触发 */
#define VMM_IORESOURCE_IRQ_LOWLEVEL     (1 << 3)
/** @brief 中断可共享 */
#define VMM_IORESOURCE_IRQ_SHAREABLE    (1 << 4)
/** @brief 中断可选，允许未连接 */
#define VMM_IORESOURCE_IRQ_OPTIONAL     (1 << 5)
/** @} */

/* PnP DMA specific bits (VMM_IORESOURCE_BITS) */
/** @name PnP DMA 标志
 * @{
 */
/** @brief DMA 传输宽度掩码 */
#define VMM_IORESOURCE_DMA_TYPE_MASK    (3 << 0)
/** @brief 8 位 DMA */
#define VMM_IORESOURCE_DMA_8BIT         (0 << 0)
/** @brief 支持 8/16 位 DMA */
#define VMM_IORESOURCE_DMA_8AND16BIT    (1 << 0)
/** @brief 16 位 DMA */
#define VMM_IORESOURCE_DMA_16BIT        (2 << 0)

/** @brief DMA 主设备 */
#define VMM_IORESOURCE_DMA_MASTER       (1 << 2)
/** @brief 字节传输 */
#define VMM_IORESOURCE_DMA_BYTE         (1 << 3)
/** @brief 字传输 */
#define VMM_IORESOURCE_DMA_WORD         (1 << 4)

/** @brief DMA 速度掩码 */
#define VMM_IORESOURCE_DMA_SPEED_MASK   (3 << 6)
/** @brief 兼容速度 */
#define VMM_IORESOURCE_DMA_COMPATIBLE   (0 << 6)
/** @brief A 型速度 */
#define VMM_IORESOURCE_DMA_TYPEA        (1 << 6)
/** @brief B 型速度 */
#define VMM_IORESOURCE_DMA_TYPEB        (2 << 6)
/** @brief F 型速度 */
#define VMM_IORESOURCE_DMA_TYPEF        (3 << 6)
/** @} */

/* PnP memory I/O specific bits (VMM_IORESOURCE_BITS) */
/** @name PnP 内存标志
 * @{
 */
/** @brief 内存可写（与 VMM_IORESOURCE_READONLY 互斥） */
#define VMM_IORESOURCE_MEM_WRITEABLE    (1 << 0) /* dup: VMM_IORESOURCE_READONLY */
/** @brief 内存可缓存 */
#define VMM_IORESOURCE_MEM_CACHEABLE    (1 << 1) /* dup: VMM_IORESOURCE_CACHEABLE */
/** @brief 以范围长度描述内存 */
#define VMM_IORESOURCE_MEM_RANGELENGTH  (1 << 2) /* dup: VMM_IORESOURCE_RANGELENGTH */
/** @brief 内存总线宽度掩码 */
#define VMM_IORESOURCE_MEM_TYPE_MASK    (3 << 3)
/** @brief 8 位内存 */
#define VMM_IORESOURCE_MEM_8BIT         (0 << 3)
/** @brief 16 位内存 */
#define VMM_IORESOURCE_MEM_16BIT        (1 << 3)
/** @brief 支持 8/16 位内存 */
#define VMM_IORESOURCE_MEM_8AND16BIT    (2 << 3)
/** @brief 32 位内存 */
#define VMM_IORESOURCE_MEM_32BIT        (3 << 3)
/** @brief 内存可影子化 */
#define VMM_IORESOURCE_MEM_SHADOWABLE   (1 << 5) /* dup: VMM_IORESOURCE_SHADOWABLE */
/** @brief 扩展 ROM 内存 */
#define VMM_IORESOURCE_MEM_EXPANSIONROM (1 << 6)
/** @} */

/* PnP I/O specific bits (VMM_IORESOURCE_BITS) */
/** @name PnP I/O 标志
 * @{
 */
/** @brief 16 位 I/O 地址译码 */
#define VMM_IORESOURCE_IO_16BIT_ADDR    (1 << 0)
/** @brief I/O 地址固定，不可重定位 */
#define VMM_IORESOURCE_IO_FIXED         (1 << 1)
/** @} */

/* PCI ROM control bits (VMM_IORESOURCE_BITS) */
/** @name PCI ROM 控制标志
 * @{
 */
/** @brief ROM 已使能 */
#define VMM_IORESOURCE_ROM_ENABLE       (1 << 0) /* ROM is enabled, same as PCI_ROM_ADDRESS_ENABLE */
/** @brief ROM 被复制到 C000:0 影子区 */
#define VMM_IORESOURCE_ROM_SHADOW       (1 << 1) /* ROM is copy at C000:0 */
/** @brief ROM 为已分配的副本，资源字段被覆盖 */
#define VMM_IORESOURCE_ROM_COPY         (1 << 2) /* ROM is alloc'd copy, resource field overlaid */
/** @brief ROM 为 BIOS 副本，资源字段被覆盖 */
#define VMM_IORESOURCE_ROM_BIOS_COPY    (1 << 3) /* ROM is BIOS copy, resource field overlaid */
/** @} */

/* PCI control bits.  Shares VMM_IORESOURCE_BITS with above PCI ROM.  */
/** @brief 不允许移动该资源 */
#define VMM_IORESOURCE_PCI_FIXED        (1 << 4) /* Do not move resource */

/* helpers to define resources */
/** @name 资源静态定义辅助宏
 * @{
 */
/** @brief 用起始地址、大小、名称和标志静态定义资源 */
#define DEFINE_RES_NAMED(_start, _size, _name, _flags)                                                                                               \
    {                                                                                                                                                \
        .start = (_start), .end = (_start) + (_size) - 1, .name = (_name), .flags = (_flags),                                                        \
    }

/** @brief 静态定义命名 I/O 端口资源 */
#define DEFINE_RES_IO_NAMED(_start, _size, _name)  DEFINE_RES_NAMED((_start), (_size), (_name), VMM_IORESOURCE_IO)
/** @brief 静态定义匿名 I/O 端口资源 */
#define DEFINE_RES_IO(_start, _size)               DEFINE_RES_IO_NAMED((_start), (_size), NULL)

/** @brief 静态定义命名内存资源 */
#define DEFINE_RES_MEM_NAMED(_start, _size, _name) DEFINE_RES_NAMED((_start), (_size), (_name), VMM_IORESOURCE_MEM)
/** @brief 静态定义匿名内存资源 */
#define DEFINE_RES_MEM(_start, _size)              DEFINE_RES_MEM_NAMED((_start), (_size), NULL)

/** @brief 静态定义命名中断资源（大小为 1） */
#define DEFINE_RES_IRQ_NAMED(_irq, _name)          DEFINE_RES_NAMED((_irq), 1, (_name), VMM_IORESOURCE_IRQ)
/** @brief 静态定义匿名中断资源（大小为 1） */
#define DEFINE_RES_IRQ(_irq)                       DEFINE_RES_IRQ_NAMED((_irq), NULL)

/** @brief 静态定义命名 DMA 通道资源（大小为 1） */
#define DEFINE_RES_DMA_NAMED(_dma, _name)          DEFINE_RES_NAMED((_dma), 1, (_name), VMM_IORESOURCE_DMA)
/** @brief 静态定义匿名 DMA 通道资源（大小为 1） */
#define DEFINE_RES_DMA(_dma)                       DEFINE_RES_DMA_NAMED((_dma), NULL)
/** @} */

/* PC/ISA/whatever - the normal PC address spaces: IO and memory */
/** @brief 主机 I/O 端口资源树的根节点 */
extern vmm_resource_t vmm_hostio_resource;
/** @brief 主机内存资源树的根节点 */
extern vmm_resource_t vmm_hostmem_resource;

/**
 * @brief 请求资源并返回冲突的资源
 *
 * @details 在写锁保护下把 new 插入 root 下的资源树；若与已有资源冲突，
 *          返回第一个冲突的资源节点而不插入。
 *
 * @param root 资源树的根节点
 * @param new 待请求的资源
 * @return 成功返回 NULL；冲突时返回与之冲突的资源指针
 */
vmm_resource_t *vmm_request_resource_conflict(vmm_resource_t *root, vmm_resource_t *new);

/**
 * @brief 请求资源
 *
 * @param root 资源树的根节点
 * @param new 待请求的资源
 * @return 成功返回 VMM_OK；与已有资源冲突返回 VMM_ERR_BUSY
 */
int vmm_request_resource(vmm_resource_t *root, vmm_resource_t *new);

/**
 * @brief 从父资源中释放资源
 *
 * @param new 待释放的资源，必须已挂在某个父资源下
 * @return 成功返回 VMM_OK；资源不在其父节点的子链中返回 VMM_ERR_INVALID
 */
int vmm_release_resource(vmm_resource_t *new);

/**
 * @brief 递归释放资源的所有子资源
 *
 * @details 在写锁保护下摘下 new 的整个子资源链并递归处理每个子资源；
 *          子资源的 start 被复位为 0、end 恢复为原大小减 1，flags 保留。
 *
 * @param new 待释放子资源的资源节点
 */
void vmm_release_child_resources(vmm_resource_t *new);

/**
 * @brief 遍历指定页帧范围内的系统内存区域
 *
 * @details 仅在未定义 CONFIG_ARCH_HAS_WALK_MEMORY 时由本函数提供实现；
 *          对范围内每个 "System RAM" 资源按页帧调用 func。
 *
 * @param start_pfn 起始页帧号
 * @param nr_pages 要遍历的页数
 * @param arg 透传给 func 的用户参数
 * @param func 回调函数，参数为（起始页帧号、页数、arg）
 * @return 回调返回非 0 时返回该值；未找到匹配区域时返回 -1
 */
int vmm_walk_system_ram_range(uint64_t start_pfn, uint64_t nr_pages, void *arg, int (*func)(uint64_t, uint64_t, void *));

/**
 * @brief 遍历指定地址范围内的系统内存资源
 *
 * @param start 搜索起始物理地址（含）
 * @param end 搜索结束物理地址（不含）
 * @param arg 透传给 func 的用户参数
 * @param func 回调函数，参数为（起始地址、结束地址、arg）
 * @return 回调返回非 0 时返回该值；未找到匹配资源时返回 -1
 */
int vmm_walk_system_ram_res(uint64_t start, uint64_t end, void *arg, int (*func)(uint64_t, uint64_t, void *));

/**
 * @brief 遍历主机内存资源树中匹配名称和标志的资源
 *
 * @param name 资源名称，NULL 表示不按名称过滤
 * @param flags 需要精确匹配的资源标志
 * @param start 搜索起始物理地址（含）
 * @param end 搜索结束物理地址（不含）
 * @param arg 透传给 func 的用户参数
 * @param func 回调函数，参数为（起始地址、结束地址、arg）
 * @return 回调返回非 0 时返回该值；未找到匹配资源时返回 -1
 */
int vmm_walk_hostmem_res(char *name, uint64_t flags, uint64_t start, uint64_t end, void *arg, int (*func)(uint64_t, uint64_t, void *));

/**
 * @brief 遍历资源树中的每个资源节点并调用回调
 *
 * @details 先以层级 0 调用 root 的回调，随后深度优先遍历其下资源，
 *          每个资源附带相对 root 的层级。
 *
 * @param root 资源树的根节点
 * @param arg 透传给 func 的用户参数
 * @param func 回调函数，参数为（名称、起始地址、结束地址、标志、层级、arg）
 * @return root 回调返回非 0 时直接返回该值；否则返回子资源回调的结果，
 *         参数无效或无子资源可遍历时返回 -1
 */
int vmm_walk_tree_res(
    vmm_resource_t *root, void *arg, int (*func)(const char *name, uint64_t start, uint64_t end, uint64_t flags, int level, void *arg));

/**
 * @brief 插入资源并返回冲突的资源
 *
 * @details 在写锁保护下把 new 插入 parent；必要时把与其重叠的兄弟资源
 *          收拢为 new 的子资源。
 *
 * @param parent 父资源节点
 * @param new 待插入的资源
 * @return 成功返回 NULL；存在无法合并的冲突时返回冲突的资源指针
 */
vmm_resource_t *vmm_insert_resource_conflict(vmm_resource_t *parent, vmm_resource_t *new);

/**
 * @brief 插入资源
 *
 * @param parent 父资源节点
 * @param new 待插入的资源
 * @return 成功返回 VMM_OK；存在无法合并的冲突返回 VMM_ERR_BUSY
 */
int vmm_insert_resource(vmm_resource_t *parent, vmm_resource_t *new);

/**
 * @brief 扩展资源范围以容纳冲突资源后重新插入
 *
 * @param root 资源树的根节点
 * @param new 待插入的资源；已设置 parent 时直接返回
 */
void vmm_insert_resource_expand_to_fit(vmm_resource_t *root, vmm_resource_t *new);

/**
 * @brief 在资源树中分配满足范围和对齐要求的空闲区间
 *
 * @details 若 new 已挂在资源树上（parent 非 NULL），则以新约束重新分配；
 *          alignf 为 NULL 时使用 simple_align_resource。
 *
 * @param root 资源树的根节点
 * @param new 待分配的资源，成功时其 start/end 被更新
 * @param size 要分配的字节数
 * @param min 可用区间的最小起始地址
 * @param max 可用区间的最大结束地址
 * @param align 对齐字节数
 * @param alignf 自定义对齐回调，NULL 表示使用默认实现
 * @param alignf_data 透传给 alignf 的用户参数
 * @return 成功返回 VMM_OK；无满足条件的空闲区间或请求冲突返回 VMM_ERR_BUSY
 */
int vmm_allocate_resource(
    vmm_resource_t *root, vmm_resource_t *new, resource_size_t size, resource_size_t min, resource_size_t max, resource_size_t align,
    resource_size_t (*alignf)(void *, const vmm_resource_t *, resource_size_t, resource_size_t), void *alignf_data);

/**
 * @brief 在资源树中按起始地址查找资源
 *
 * @param root 资源树的根节点
 * @param start 要查找的起始地址
 * @return 找到返回起始地址匹配的直接子资源指针；未找到返回 NULL
 */
vmm_resource_t *vmm_lookup_resource(vmm_resource_t *root, resource_size_t start);

/**
 * @brief 调整资源的起始地址和大小
 *
 * @param res 待调整的资源
 * @param start 新的起始地址
 * @param size 新的大小（字节数）
 * @return 成功返回 VMM_OK；超出父资源范围或与兄弟/子资源重叠时返回 VMM_ERR_BUSY
 */
int vmm_adjust_resource(vmm_resource_t *res, resource_size_t start, resource_size_t size);

/**
 * @brief 获取资源的对齐要求
 *
 * @param res 资源指针
 * @return 设置 VMM_IORESOURCE_SIZEALIGN 时返回资源大小；设置
 *         VMM_IORESOURCE_STARTALIGN 时返回起始地址；否则返回 0
 */
resource_size_t vmm_resource_alignment(vmm_resource_t *res);

/**
 * @brief 获取资源覆盖的字节数
 *
 * @param res 资源指针
 * @return 资源大小，即 end - start + 1
 */
static inline resource_size_t vmm_resource_size(const vmm_resource_t *res)
{
    return res->end - res->start + 1;
}

/**
 * @brief 获取资源类型
 *
 * @param res 资源指针
 * @return 资源 flags 中的类型位（VMM_IORESOURCE_TYPE_BITS）
 */
static inline uint64_t vmm_resource_type(const vmm_resource_t *res)
{
    return res->flags & VMM_IORESOURCE_TYPE_BITS;
}

/* True iff r1 completely contains r2 */
/**
 * @brief 判断资源 r1 是否完全包含资源 r2
 *
 * @param r1 外层资源
 * @param r2 内层资源
 * @return 两者类型相同、均未标记 UNSET 且 r1 覆盖 r2 时返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_resource_contains(vmm_resource_t *r1, vmm_resource_t *r2)
{
    if (vmm_resource_type(r1) != vmm_resource_type(r2)) {
        return FALSE;
    }

    if ((r1->flags & VMM_IORESOURCE_UNSET) || (r2->flags & VMM_IORESOURCE_UNSET)) {
        return FALSE;
    }

    return r1->start <= r2->start && r1->end >= r2->end;
}

/**
 * @brief 预留资源区域并在冲突时自动拆分
 *
 * @details 请求区间超出 root 范围时会被裁剪并打印警告，完全不相交时放弃。
 *
 * @param root 资源树的根节点
 * @param start 预留起始地址（含）
 * @param end 预留结束地址（含）
 * @param name 新预留资源的名称
 */
void vmm_reserve_region_with_split(vmm_resource_t *root, resource_size_t start, resource_size_t end, const char *name);

/**
 * @brief 请求 I/O 或内存区域（底层实现）
 *
 * @details 分配资源节点并插入 parent；遇到非 BUSY 的冲突时下沉到冲突节点，
 *          对 MUXED 冲突则等待其他使用者释放后重试。
 *
 * @param parent 资源树的根节点
 * @param start 区域起始地址
 * @param n 区域大小（字节数）
 * @param name 资源名称
 * @param flags 附加的资源标志（如 VMM_IORESOURCE_EXCLUSIVE）
 * @return 成功返回新资源指针；内存不足或请求冲突返回 NULL
 */
vmm_resource_t *__vmm_request_region(vmm_resource_t *parent, resource_size_t start, resource_size_t n, const char *name, int flags);

/* Convenience shorthand with allocation */
/** @name 区域请求辅助宏
 * @{
 */
/** @brief 请求主机 I/O 端口区域（非独占） */
#define vmm_request_region(start, n, name)               __vmm_request_region(&vmm_hostio_resource, (start), (n), (name), 0)
/** @brief 请求可软件复用的 I/O 端口区域 */
#define vmm_request_muxed_region(start, n, name)         __vmm_request_region(&vmm_hostio_resource, (start), (n), (name), VMM_IORESOURCE_MUXED)
/** @brief 按 excl 指定是否独占地请求主机内存区域 */
#define __vmm_request_mem_region(start, n, name, excl)   __vmm_request_region(&vmm_hostmem_resource, (start), (n), (name), excl)
/** @brief 请求主机内存区域（非独占） */
#define vmm_request_mem_region(start, n, name)           __vmm_request_region(&vmm_hostmem_resource, (start), (n), (name), 0)
/** @brief 独占请求主机内存区域 */
#define vmm_request_mem_region_exclusive(start, n, name) __vmm_request_region(&vmm_hostmem_resource, (start), (n), (name), VMM_IORESOURCE_EXCLUSIVE)
/** @brief 修改已请求区域的名称 */
#define vmm_rename_region(region, newname)                                                                                                           \
    do {                                                                                                                                             \
        (region)->name = (newname);                                                                                                                  \
    } while (0)
/** @} */

/**
 * @brief 检查区域是否可请求（不实际占用）
 *
 * @param parent 资源树的根节点
 * @param start 区域起始地址
 * @param n 区域大小（字节数）
 * @return 区域可用返回 VMM_OK；不可用返回 VMM_ERR_BUSY
 */
int __vmm_check_region(vmm_resource_t *, resource_size_t, resource_size_t);

/**
 * @brief 释放 I/O 或内存区域（底层实现）
 *
 * @details 在 parent 及其非 BUSY 子节点中查找与 [start, start + n - 1]
 *          完全匹配的 BUSY 资源并释放；找不到时打印警告。
 *
 * @param parent 资源树的根节点
 * @param start 区域起始地址
 * @param n 区域大小（字节数）
 */
void __vmm_release_region(vmm_resource_t *, resource_size_t, resource_size_t);

/* Compatibility cruft */
/** @name 区域释放与检查辅助宏
 * @{
 */
/** @brief 释放主机 I/O 端口区域 */
#define vmm_release_region(start, n)     __vmm_release_region(&vmm_hostio_resource, (start), (n))
/** @brief 检查主机内存区域是否可请求 */
#define vmm_check_mem_region(start, n)   __vmm_check_region(&vmm_hostmem_resource, (start), (n))
/** @brief 释放主机内存区域 */
#define vmm_release_mem_region(start, n) __vmm_release_region(&vmm_hostmem_resource, (start), (n))
/** @} */

#ifdef CONFIG_MEMORY_HOTREMOVE
/**
 * @brief 释放内存区域并调整被部分覆盖的资源
 *
 * @details 仅处理设置了 VMM_IORESOURCE_MEM 的 BUSY 资源；根据重叠情况
 *          释放整个资源、收缩起始或结束边界，或拆分为两个资源。
 *
 * @param parent 资源树的根节点
 * @param start 要释放的起始地址
 * @param size 要释放的大小（字节数）
 * @return 成功返回 VMM_OK；地址范围非法或未找到匹配资源返回
 *         VMM_ERR_INVALID；边界调整失败返回 VMM_ERR_BUSY；拆分所需内存
 *         不足返回 VMM_ERR_NOMEM
 */
int vmm_release_mem_region_adjustable(vmm_resource_t *, resource_size_t, resource_size_t);
#endif

/*
 * Managed region resource
 */

/**
 * @brief 以托管方式请求设备资源
 *
 * @details 请求成功后把资源登记到设备资源列表，设备销毁时自动释放。
 *
 * @param dev 设备指针
 * @param root 资源树的根节点
 * @param new 待请求的资源
 * @return 成功返回 VMM_OK；托管记录分配失败返回 VMM_ERR_NOMEM；
 *         资源冲突返回 VMM_ERR_BUSY
 */
int vmm_devm_request_resource(vmm_device_t *dev, vmm_resource_t *root, vmm_resource_t *new);

/**
 * @brief 释放以托管方式请求的设备资源
 *
 * @param dev 设备指针
 * @param new 待释放的资源
 */
void vmm_devm_release_resource(vmm_device_t *dev, vmm_resource_t *new);

/** @name 托管区域请求辅助宏
 * @{
 */
/** @brief 以托管方式请求主机 I/O 端口区域 */
#define vmm_devm_request_region(dev, start, n, name)     __vmm_devm_request_region(dev, &vmm_hostio_resource, (start), (n), (name))
/** @brief 以托管方式请求主机内存区域 */
#define vmm_devm_request_mem_region(dev, start, n, name) __vmm_devm_request_region(dev, &vmm_hostmem_resource, (start), (n), (name))
/** @} */

/**
 * @brief 以托管方式请求 I/O 或内存区域（底层实现）
 *
 * @param dev 设备指针
 * @param parent 资源树的根节点
 * @param start 区域起始地址
 * @param n 区域大小（字节数）
 * @param name 资源名称
 * @return 成功返回新资源指针；内存不足或请求冲突返回 NULL
 */
vmm_resource_t *__vmm_devm_request_region(vmm_device_t *dev, vmm_resource_t *parent, resource_size_t start, resource_size_t n, const char *name);

/** @name 托管区域释放辅助宏
 * @{
 */
/** @brief 释放托管的 I/O 端口区域 */
#define vmm_devm_release_region(dev, start, n)     __vmm_devm_release_region(dev, &vmm_hostio_resource, (start), (n))
/** @brief 释放托管的内存区域 */
#define vmm_devm_release_mem_region(dev, start, n) __vmm_devm_release_region(dev, &vmm_hostmem_resource, (start), (n))
/** @} */

/**
 * @brief 释放以托管方式请求的 I/O 或内存区域（底层实现）
 *
 * @param dev 设备指针
 * @param parent 资源树的根节点
 * @param start 区域起始地址
 * @param n 区域大小（字节数）
 */
void __vmm_devm_release_region(vmm_device_t *dev, vmm_resource_t *parent, resource_size_t start, resource_size_t n);

/**
 * @brief 检查主机内存映射是否跨越多个资源
 *
 * @param addr 映射起始地址
 * @param size 映射大小（字节数）
 * @return 映射位于单个资源内返回 VMM_OK；跨越多个资源返回 -1 并打印警告
 */
int vmm_hostmem_map_sanity_check(resource_size_t addr, uint64_t size);

/**
 * @brief 检查地址所在页是否被独占资源占用
 *
 * @param addr 要检查的地址（内部按页对齐）
 * @return 所在页属于 BUSY 且 EXCLUSIVE 的资源时返回 1；否则返回 0
 *         （未启用严格检查时恒返回 0）
 */
int vmm_hostmem_is_exclusive(uint64_t addr);

/* True if any part of r1 overlaps r2 */
/**
 * @brief 判断两个资源是否有地址重叠
 *
 * @param r1 第一个资源
 * @param r2 第二个资源
 * @return 两个资源的地址区间存在交集时返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_resource_overlaps(vmm_resource_t *r1, vmm_resource_t *r2)
{
    return (r1->start <= r2->end && r1->end >= r2->start);
}

#endif
