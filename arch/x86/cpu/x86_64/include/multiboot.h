/**
 *  multiboot.h - Multiboot header file.
 *  Copyright (C) 1999,2003,2007,2008,2009,2010  Free Software Foundation, Inc.
 *
 *  Permission is hereby granted, free of charge, to any person obtaining a copy
 *  of this software and associated documentation files (the "Software"), to
 *  deal in the Software without restriction, including without limitation the
 *  rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 *  sell copies of the Software, and to permit persons to whom the Software is
 *  furnished to do so, subject to the following conditions:
 *
 *  The above copyright notice and this permission notice shall be included in
 *  all copies or substantial portions of the Software.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL ANY
 *  DEVELOPER OR DISTRIBUTOR BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 *  WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
 *  IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * @file multiboot.h
 * @brief Multiboot 1.x 协议的头签名、请求标志、信息结构与常量定义
 *
 * @details Xvisor 作为被 GRUB 等 Multiboot 兼容引导程序加载的宿主内核，需要
 *          按本文件描述的结构解析引导交接信息：struct multiboot_header 是
 *          内核镜像中供引导程序搜索的固定签名头（魔数、请求标志、校验和，
 *          以及可选的 a.out 装载地址与视频模式字段）；struct multiboot_info
 *          由引导程序在 %eax 中给出指针，其 flags 位决定内存上下界、命令行、
 *          模块表、内存映射、驱动信息、配置表、引导器名称、APM 与视频
 *          （VBE、帧缓冲）等字段是否有效。MAX_CMD_LINE 等宏给出 Xvisor 解析
 *          命令行与引导信息时使用的缓冲区尺寸。
 *
 * 原始文件来自 GNU Multiboot 参考实现，本仓库仅按需调整。
 */

#ifndef MULTIBOOT_HEADER
#define MULTIBOOT_HEADER                1

/** @name Multiboot 搜索、魔数与对齐常量
 * @{
 */
#define MULTIBOOT_SEARCH                8192    /**< 从镜像起始开始搜索 Multiboot 头的最大字节数 */
#define MULTIBOOT_HEADER_ALIGN          4       /**< 搜索 Multiboot 头时的对齐步长（字节） */

#define MULTIBOOT_HEADER_MAGIC          0x1BADB002 /**< 内核镜像中 Multiboot 头的魔数字段取值 */

#define MULTIBOOT_BOOTLOADER_MAGIC      0x2BADB002 /**< 引导程序移交控制权时置于 %eax 的魔数 */

#define MULTIBOOT_MOD_ALIGN             0x00001000 /**< 引导模块（module）的对齐要求（4KB） */

#define MULTIBOOT_INFO_ALIGN            0x00000004 /**< struct multiboot_info 的对齐要求（字节） */
/** @} */

/** @name Multiboot 头 flags 字段：镜像请求标志
 * @{
 */
#define MULTIBOOT_PAGE_ALIGN            0x00000001 /**< 请求所有引导模块按 4KB 页边界对齐 */
#define MULTIBOOT_MEMORY_INFO           0x00000002 /**< 请求传递基本内存上下界信息 */
#define MULTIBOOT_VIDEO_MODE            0x00000004 /**< 请求传递视频模式信息 */
#define MULTIBOOT_AOUT_KLUDGE           0x00010000 /**< 请求使用头中的地址字段（header_addr 等） */
/** @} */

/** @name Multiboot 信息结构 flags 字段：字段有效性标志
 * @{
 */
#define MULTIBOOT_INFO_MEMORY           0x00000001 /**< mem_lower 与 mem_upper 有效 */
#define MULTIBOOT_INFO_BOOTDEV          0x00000002 /**< boot_device 有效 */
#define MULTIBOOT_INFO_CMDLINE          0x00000004 /**< cmdline 有效 */
#define MULTIBOOT_INFO_MODS             0x00000008 /**< mods_count 与 mods_addr 有效 */

/* 下面两位互斥 */
#define MULTIBOOT_INFO_AOUT_SYMS        0x00000010 /**< a.out 符号表有效（与下一位互斥） */
#define MULTIBOOT_INFO_ELF_SHDR         0X00000020 /**< ELF 段头表有效（与上一位互斥） */

#define MULTIBOOT_INFO_MEM_MAP          0x00000040 /**< mmap_length 与 mmap_addr 有效 */
#define MULTIBOOT_INFO_DRIVE_INFO       0x00000080 /**< drives_length 与 drives_addr 有效 */
#define MULTIBOOT_INFO_CONFIG_TABLE     0x00000100 /**< config_table 有效 */
#define MULTIBOOT_INFO_BOOT_LOADER_NAME 0x00000200 /**< boot_loader_name 有效 */
#define MULTIBOOT_INFO_APM_TABLE        0x00000400 /**< apm_table 有效 */

#define MULTIBOOT_INFO_VBE_INFO         0x00000800 /**< VBE 控制与信息块字段有效 */
#define MULTIBOOT_INFO_FRAMEBUFFER_INFO 0x00001000 /**< 帧缓冲相关字段有效 */
/** @} */

/** @name Xvisor 启动参数缓冲尺寸与头组合宏
 * @{
 */
#define MAX_CMD_LINE                    1024    /**< 内核命令行字符串的最大字节数 */
#define MAX_CMD_LINE_WORDS              256     /**< 命令行按空格拆分后的最大词数 */

#define MAX_BOOTINFO_SIZE               4096    /**< 解析引导信息时使用的缓冲区字节数 */
#define MAX_BOOTINFO_WORDS              1024    /**< 引导信息缓冲区按字划分的最大个数 */

#define MULTIBOOT_HEADER_FLAGS          (MULTIBOOT_PAGE_ALIGN | MULTIBOOT_MEMORY_INFO | MULTIBOOT_AOUT_KLUDGE | MULTIBOOT_VIDEO_MODE) /**< Xvisor 头中实际请求的标志组合 */
#define MULTIBOOT_CHECKSUM              -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS) /**< 与魔数及标志相加后须模 2^32 归零的校验和 */
/** @} */

#if !defined(__ASSEMBLY__)

/** @name 结构体字段使用的定宽类型别名
 * @{
 */
typedef unsigned char  multiboot_u8;   /**< 8 位无符号类型 */
typedef unsigned short multiboot_u16;  /**< 16 位无符号类型 */
typedef uint32_t       multiboot_u32;  /**< 32 位无符号类型 */
typedef uint64_t       multiboot_u64;  /**< 64 位无符号类型 */
/** @} */

/**
 * @brief Multiboot 头：内核镜像中供引导程序搜索的固定签名结构
 *
 * @details 引导程序在镜像前 MULTIBOOT_SEARCH 字节内按 MULTIBOOT_HEADER_ALIGN
 *          步长查找 magic 字段；flags 与 checksum 相加须与 magic 模 2^32 归零。
 *          后两组字段分别仅在 MULTIBOOT_AOUT_KLUDGE、MULTIBOOT_VIDEO_MODE
 *          置位时被解析。
 */
struct multiboot_header {
    /* Must be MULTIBOOT_MAGIC - see above.  */
    multiboot_u32 magic;

    /* Feature flags.  */
    multiboot_u32 flags;

    /* The above fields plus this one must equal 0 mod 2^32. */
    multiboot_u32 checksum;

    /* These are only valid if MULTIBOOT_AOUT_KLUDGE is set.  */
    multiboot_u32 header_addr;
    multiboot_u32 load_addr;
    multiboot_u32 load_end_addr;
    multiboot_u32 bss_end_addr;
    multiboot_u32 entry_addr;

    /* These are only valid if MULTIBOOT_VIDEO_MODE is set.  */
    multiboot_u32 mode_type;
    multiboot_u32 width;
    multiboot_u32 height;
    multiboot_u32 depth;
};

/** @brief a.out 内核的符号表描述（信息结构 u 联合的候选成员） */
struct multiboot_aout_symbol_table {
    multiboot_u32 tabsize;
    multiboot_u32 strsize;
    multiboot_u32 addr;
    multiboot_u32 reserved;
};
/** @brief struct multiboot_aout_symbol_table 的类型别名 */
typedef struct multiboot_aout_symbol_table multiboot_aout_symbol_table_t;

/** @brief ELF 内核的段头表位置与规模描述（信息结构 u 联合的候选成员） */
struct multiboot_elf_section_header_table {
    multiboot_u32 num;
    multiboot_u32 size;
    multiboot_u32 addr;
    multiboot_u32 shndx;
};
/** @brief struct multiboot_elf_section_header_table 的类型别名 */
typedef struct multiboot_elf_section_header_table multiboot_elf_section_header_table_t;

/**
 * @brief Multiboot 信息结构：引导程序交给内核的全部启动元数据
 *
 * @details 引导程序把本结构的物理地址放在 %eax 中跳转到内核入口；其 flags
 *          成员逐位指示后续字段是否有效（见 MULTIBOOT_INFO_* 宏）：
 *          bit0 内存上下界、bit1 引导设备、bit2 命令行、bit3 模块表、
 *          bit4 与 bit5 分别为 a.out 符号表和 ELF 段头表（互斥，共用 u 联合）、
 *          bit6 内存映射、bit7 驱动信息、bit8 配置表、bit9 引导器名称、
 *          bit10 APM 表、bit11 VBE 信息、bit12 帧缓冲信息。
 *          除 flags 外的字段均为物理/线性地址或长度，指向引导程序保留的内存。
 */
struct multiboot_info {
    /* Multiboot info version number */
    multiboot_u32 flags;

    /* Available memory from BIOS */
    multiboot_u32 mem_lower;
    multiboot_u32 mem_upper;

    /* "root" partition */
    multiboot_u32 boot_device;

    /* Kernel command line */
    multiboot_u32 cmdline;

    /* Boot-Module list */
    multiboot_u32 mods_count;
    multiboot_u32 mods_addr;

    union {
        multiboot_aout_symbol_table_t        aout_sym;
        multiboot_elf_section_header_table_t elf_sec;
    } u;

    /* Memory Mapping buffer */
    multiboot_u32 mmap_length;
    multiboot_u32 mmap_addr;

    /* Drive Info buffer */
    multiboot_u32 drives_length;
    multiboot_u32 drives_addr;

    /* ROM configuration table */
    multiboot_u32 config_table;

    /* Boot Loader Name */
    multiboot_u32 boot_loader_name;

    /* APM table */
    multiboot_u32 apm_table;

    /* Video */
    multiboot_u32 vbe_control_info;
    multiboot_u32 vbe_mode_info;
    multiboot_u16 vbe_mode;
    multiboot_u16 vbe_interface_seg;
    multiboot_u16 vbe_interface_off;
    multiboot_u16 vbe_interface_len;

    multiboot_u64 framebuffer_addr;
    multiboot_u32 framebuffer_pitch;
    multiboot_u32 framebuffer_width;
    multiboot_u32 framebuffer_height;
    multiboot_u8  framebuffer_bpp;
#define MULTIBOOT_FRAMEBUFFER_TYPE_INDEXED  0       /**< 帧缓冲为调色板索引模式 */
#define MULTIBOOT_FRAMEBUFFER_TYPE_RGB      1       /**< 帧缓冲为 RGB 真彩模式 */
#define MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT 2       /**< 帧缓冲为 EGA 文本模式 */
    multiboot_u8 framebuffer_type;

    union {
        struct {
            multiboot_u32 framebuffer_palette_addr;
            multiboot_u16 framebuffer_palette_num_colors;
        };

        struct {
            multiboot_u8 framebuffer_red_field_position;
            multiboot_u8 framebuffer_red_mask_size;
            multiboot_u8 framebuffer_green_field_position;
            multiboot_u8 framebuffer_green_mask_size;
            multiboot_u8 framebuffer_blue_field_position;
            multiboot_u8 framebuffer_blue_mask_size;
        };
    };
};
/** @brief struct multiboot_info 的类型别名 */
typedef struct multiboot_info multiboot_info_t;

/** @brief 帧缓冲调色板的一项（RGB 三分量各 8 位） */
struct multiboot_color {
    multiboot_u8 red;
    multiboot_u8 green;
    multiboot_u8 blue;
};

/**
 * @brief 内存映射条目：一段物理地址区间及其用途类型
 *
 * @details 引导程序把若干条目紧密排列在 mmap_addr 处，总长度为 mmap_length；
 *          每条以 size 指明本条目自身字节数，故遍历时须按 size 递增而非固定步长。
 */
struct multiboot_mmap_entry {
    multiboot_u32 size;
    multiboot_u64 addr;
    multiboot_u64 len;
#define MULTIBOOT_MEMORY_AVAILABLE        1       /**< 该区间可用作普通 RAM */
#define MULTIBOOT_MEMORY_RESERVED         2       /**< 该区间被固件保留，不可使用 */
#define MULTIBOOT_MEMORY_ACPI_RECLAIMABLE 3       /**< ACPI 数据区，操作系统启动后可回收 */
#define MULTIBOOT_MEMORY_NVS              4       /**< ACPI 未使用保留区（NVS） */
#define MULTIBOOT_MEMORY_BADRAM           5       /**< 检测到的坏内存，禁止使用 */
    multiboot_u32 type;
} __attribute__((packed));
/** @brief struct multiboot_mmap_entry 的类型别名 */
typedef struct multiboot_mmap_entry multiboot_memory_map_t;

/**
 * @brief 引导模块（module）表项
 *
 * @details 引导程序按 MULTIBOOT_MOD_ALIGN 对齐装载每个模块，
 *          mod_start 与 mod_end 给出其占用的物理内存闭开区间。
 */
struct multiboot_mod_list {
    /* the memory used goes from bytes 'mod_start' to 'mod_end-1' inclusive */
    multiboot_u32 mod_start;
    multiboot_u32 mod_end;

    /* Module command line */
    multiboot_u32 cmdline;

    /* padding to take it to 16 bytes (must be zero) */
    multiboot_u32 pad;
};
/** @brief struct multiboot_mod_list 的类型别名 */
typedef struct multiboot_mod_list multiboot_module_t;

/** @brief APM BIOS 调用入口信息（代码段、偏移与属性） */
struct multiboot_apm_info {
    multiboot_u16 version;
    multiboot_u16 cseg;
    multiboot_u32 offset;
    multiboot_u16 cseg_16;
    multiboot_u16 dseg;
    multiboot_u16 flags;
    multiboot_u16 cseg_len;
    multiboot_u16 cseg_16_len;
    multiboot_u16 dseg_len;
};

#endif /* ! __ASSEMBLY__ */

#endif /* ! MULTIBOOT_HEADER */
