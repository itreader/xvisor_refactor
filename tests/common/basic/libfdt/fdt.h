/**
 * @file fdt.h
 * @author David Gibson (IBM Corporation) / Gerald Van Baren
 * @brief 扁平设备树（Flattened Device Tree）二进制格式的布局常量与结构定义。
 *
 * @details 本文件是 libfdt 的最底层格式描述，随 Xvisor 的客户机测试固件
 * （`tests/common/basic/libfdt`）收录，被 `libfdt.h` 与 `fdt.c` 包含。
 * 它只回答两个问题：blob 的头部长什么样、结构块里的标记（tag）取值是多少。
 *
 * 一个 FDT blob 由三段组成，位置由 `struct fdt_header` 里的偏移字段指明：
 * 内存保留表（`off_mem_rsvmap`）、结构块（`off_device_tree_struct`）和
 * 字符串块（`off_device_tree_strings`）。结构块本身是标记流：
 * `FDT_BEGIN_NODE` 带节点名，其后是该节点的 `FDT_PROP` 属性，
 * `FDT_END_NODE` 收尾，`FDT_NOP` 用于占位，整个流以 `FDT_END` 结束。
 * 属性名不存原文，只存字符串块内的偏移 `nameoff`。
 *
 * 所有 32/64 位字段一律按大端存储，与宿主机字节序的转换由
 * `libfdt_env.h` 的 `fdt32_to_cpu()` 等宏负责。
 * `FDT_V1_SIZE`~`FDT_V17_SIZE` 给出各版本头部的字节长度，
 * 读取方据此判断 `last_comp_version` 允许访问哪些字段。
 *
 * @note 本文件在 `__ASSEMBLY__` 下只保留宏，结构体定义被整体跳过，
 *    因此汇编源文件可以安全包含它。属代码现状，本批仅登记不改。
 */

#ifndef _FDT_H
#define _FDT_H

#ifndef __ASSEMBLY__

/**
 * @brief FDT blob 的头部，全部字段为大端 32 位整数。
 *
 * @details 头部之后可能紧跟内存保留表，偏移由 `off_mem_rsvmap` 给出；
 * 三个 `size_*`/`off_*` 字段合起来足以定位 blob 内的每一段。
 */
struct fdt_header {
    uint32_t magic;                   /**< 魔数，固定为 `FDT_MAGIC` */
    uint32_t totalsize;               /**< 整个 blob 的总字节数 */
    uint32_t off_device_tree_struct;  /**< 结构块相对头部的偏移 */
    uint32_t off_device_tree_strings; /**< 字符串块相对头部的偏移 */
    uint32_t off_mem_rsvmap;          /**< 内存保留表相对头部的偏移 */
    uint32_t version;                 /**< 本 blob 使用的格式版本 */
    uint32_t last_comp_version;       /**< 与之兼容的最低格式版本 */

    /* version 2 fields below */
    uint32_t boot_cpuid_phys; /**< 建议引导时使用的物理 CPU 号（版本 2 起） */
    /* version 3 fields below */
    uint32_t size_device_tree_strings; /**< 字符串块的字节长度（版本 3 起） */

    /* version 17 fields below */
    uint32_t size_device_tree_struct; /**< 结构块的字节长度（版本 17 起） */
};

/**
 * @brief 内存保留表的一项：一段引导期不得被客户机占用的物理内存。
 *
 * @details 表以 `address` 与 `size` 均为 0 的项结束，由固件或 hypervisor
 * 在传递设备树时保留相应区域（如运行时服务代码所在的内存）。
 */
struct fdt_reserve_entry {
    uint64_t address;                 /**< 保留区物理起始地址（大端） */
    uint64_t size;                    /**< 保留区字节长度（大端） */
};

/**
 * @brief 结构块里的节点起始标记。
 *
 * @details `tag` 为 `FDT_BEGIN_NODE`，紧随其后的是以 NUL 结尾的节点名，
 * 名字长度向上对齐到 `FDT_TAGSIZE`。
 */
struct fdt_node_header {
    uint32_t tag;                     /**< 固定为 `FDT_BEGIN_NODE` */
    char     name[0];                 /**< 节点名首地址（零长度数组，GNU 扩展写法） */
};

/**
 * @brief 结构块里的属性标记。
 *
 * @details `tag` 为 `FDT_PROP`，`len` 给出属性值字节数，`nameoff` 是属性名在
 * 字符串块中的偏移；属性值从 `data` 起连续存放并对齐到 `FDT_TAGSIZE`。
 */
struct fdt_property {
    uint32_t tag;                     /**< 固定为 `FDT_PROP` */
    uint32_t len;                     /**< 属性值长度（字节） */
    uint32_t nameoff;                 /**< 属性名在字符串块内的偏移 */
    char     data[0];                 /**< 属性值首地址（零长度数组，GNU 扩展写法） */
};

#endif                            /* !__ASSEMBLY */

/**
 * @name FDT 魔数与标记取值
 *
 * 结构块里每个标记都是一个大端 32 位字，`FDT_TAGSIZE` 是标记宽度，
 * 也是名字与属性值的对齐粒度。
 *  @{
 */
#define FDT_MAGIC      0xd00dfeed /**< blob 魔数，读作 "d00d feed"；后续 8 字节分别是版本与总长 */
#define FDT_TAGSIZE    sizeof(uint32_t) /**< 单个标记/对齐单元的字节宽度 */

#define FDT_BEGIN_NODE 0x1        /* Start node: full name */
#define FDT_END_NODE   0x2        /* End node */
#define FDT_PROP                                                                                                                                     \
    0x3                           /* Property: name off,                                                                                             \
                             size, content */
#define FDT_NOP              0x4  /* nop */
#define FDT_END              0x9

#define FDT_V1_SIZE          (7 * sizeof(uint32_t))
#define FDT_V2_SIZE          (FDT_V1_SIZE + sizeof(uint32_t))
#define FDT_V3_SIZE          (FDT_V2_SIZE + sizeof(uint32_t))
#define FDT_V16_SIZE         FDT_V3_SIZE /**< 版本 16 与版本 3 头部等长 */
#define FDT_V17_SIZE         (FDT_V16_SIZE + sizeof(uint32_t)) /**< 版本 17 起追加结构块长度字段 */
/**@}*/

/* adding a ramdisk needs 0x44 bytes in version 2008.10 */
#define FDT_RAMDISK_OVERHEAD 0x80 /**< 为插入 initrd 相关属性预留的头部扩容字节数（取整到 128） */
#endif /* _FDT_H */
