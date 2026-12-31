/**
 * @file drivers/include/video/vga.h
 * @brief 中文简要说明
 */
/*
 * linux/include/video/vga.h -- standard VGA chipset interaction
 *
 * Copyright 1999 Jeff Garzik <jgarzik@pobox.com>
 *
 * Copyright history from vga16fb.c:
 *  Copyright 1999 Ben Pfaff and Petr Vandrovec
 *  Based on VGA info at http://www.osdever.net/FreeVGA/home.htm
 *  Based on VESA framebuffer (c) 1998 Gerd Knorr
 *
 * This file is subject to the terms and conditions of the GNU General
 * Public License.  See the file COPYING in the main directory of this
 * archive for more details.
 *
 */

/**
 * @file vga.h
 * @brief VGA 芯片组交互接口的 Linux 兼容层头文件
 *
 * @details 本头文件把 Linux 的 include/video/vga.h 引入 Xvisor 主机侧，
 *          为 VGA/framebuffer 兼容代码（如 vesafb、vga16 类驱动）提供
 *          一套同名同形的访问接口，内容包括：
 *          1）寄存器端口与索引常量——CRT 控制器、属性控制器、图形
 *             控制器、序列器、杂项输出寄存器以及 PEL 调色板寄存器的
 *             数据口与索引口地址，各控制器的寄存器数量上限、常用位
 *             掩码与状态保存选项（VGA_SAVE 系列）。
 *          2）两类访问通道——基于端口 I/O 的 inb_p/outb_p/outw，以及
 *             基于 MMIO 基址加偏移的 readb/writeb/writew；统一入口
 *             vga_r、vga_w、vga_w_fast 依据 regbase 是否为空在两条
 *             通道之间分派。
 *          3）按控制器分类的读写辅助——每组都有通用（带 regbase）、
 *             纯端口、纯 MMIO 三个版本，写入路径在定义了
 *             VGA_OUTW_WRITE 时改用一次 16 位合并写。
 *          4）状态保存与恢复的载体 struct vgastate 及外部声明的
 *             save_vga、restore_vga 两个入口。
 *          所有辅助函数均为无锁的裸访问：索引寄存器写入与数据寄存器
 *          访问是两次独立操作，调用方需自行串行化，否则并发访问会
 *          互相破坏索引状态。
 */

#ifndef __linux_video_vga_h__
#define __linux_video_vga_h__

#include <asm/byteorder.h>
#include <asm/io.h>
#include <asm/vga.h>
#include <linux/types.h>

/* Some of the code below is taken from SVGAlib.  The original,
   unmodified copyright notice for that code is below. */
/* VGAlib version 1.2 - (c) 1993 Tommy Frandsen                    */
/*                                                                 */
/* This library is free software; you can redistribute it and/or   */
/* modify it without any restrictions. This library is distributed */
/* in the hope that it will be useful, but without any warranty.   */

/* Multi-chipset support Copyright 1993 Harm Hanemaayer */
/* partially copyrighted (C) 1993 by Hartmut Schirmer */

/* VGA data register ports */
#define VGA_CRT_DC                   0x3D5 /* CRT Controller Data Register - color emulation */
#define VGA_CRT_DM                   0x3B5 /* CRT Controller Data Register - mono emulation */
#define VGA_ATT_R                    0x3C1 /* Attribute Controller Data Read Register */
#define VGA_ATT_W                    0x3C0 /* Attribute Controller Data Write Register */
#define VGA_GFX_D                    0x3CF /* Graphics Controller Data Register */
#define VGA_SEQ_D                    0x3C5 /* Sequencer Data Register */
#define VGA_MIS_R                    0x3CC /* Misc Output Read Register */
#define VGA_MIS_W                    0x3C2 /* Misc Output Write Register */
#define VGA_FTC_R                    0x3CA /* Feature Control Read Register */
#define VGA_IS1_RC                   0x3DA /* Input Status Register 1 - color emulation */
#define VGA_IS1_RM                   0x3BA /* Input Status Register 1 - mono emulation */
#define VGA_PEL_D                    0x3C9 /* PEL Data Register */
#define VGA_PEL_MSK                  0x3C6 /* PEL mask register */

/* EGA-specific registers */
#define EGA_GFX_E0                   0x3CC /* Graphics enable processor 0 */
#define EGA_GFX_E1                   0x3CA /* Graphics enable processor 1 */

/* VGA index register ports */
#define VGA_CRT_IC                   0x3D4 /* CRT Controller Index - color emulation */
#define VGA_CRT_IM                   0x3B4 /* CRT Controller Index - mono emulation */
#define VGA_ATT_IW                   0x3C0 /* Attribute Controller Index & Data Write Register */
#define VGA_GFX_I                    0x3CE /* Graphics Controller Index */
#define VGA_SEQ_I                    0x3C4 /* Sequencer Index */
#define VGA_PEL_IW                   0x3C8 /* PEL Write Index */
#define VGA_PEL_IR                   0x3C7 /* PEL Read Index */

/* standard VGA indexes max counts */
#define VGA_CRT_C                    0x19 /* Number of CRT Controller Registers */
#define VGA_ATT_C                    0x15 /* Number of Attribute Controller Registers */
#define VGA_GFX_C                    0x09 /* Number of Graphics Controller Registers */
#define VGA_SEQ_C                    0x05 /* Number of Sequencer Registers */
#define VGA_MIS_C                    0x01 /* Number of Misc Output Register */

/* VGA misc register bit masks */
#define VGA_MIS_COLOR                0x01
#define VGA_MIS_ENB_MEM_ACCESS       0x02
#define VGA_MIS_DCLK_28322_720       0x04
#define VGA_MIS_ENB_PLL_LOAD         (0x04 | 0x08)
#define VGA_MIS_SEL_HIGH_PAGE        0x20

/* VGA CRT controller register indices */
#define VGA_CRTC_H_TOTAL             0
#define VGA_CRTC_H_DISP              1
#define VGA_CRTC_H_BLANK_START       2
#define VGA_CRTC_H_BLANK_END         3
#define VGA_CRTC_H_SYNC_START        4
#define VGA_CRTC_H_SYNC_END          5
#define VGA_CRTC_V_TOTAL             6
#define VGA_CRTC_OVERFLOW            7
#define VGA_CRTC_PRESET_ROW          8
#define VGA_CRTC_MAX_SCAN            9
#define VGA_CRTC_CURSOR_START        0x0A
#define VGA_CRTC_CURSOR_END          0x0B
#define VGA_CRTC_START_HI            0x0C
#define VGA_CRTC_START_LO            0x0D
#define VGA_CRTC_CURSOR_HI           0x0E
#define VGA_CRTC_CURSOR_LO           0x0F
#define VGA_CRTC_V_SYNC_START        0x10
#define VGA_CRTC_V_SYNC_END          0x11
#define VGA_CRTC_V_DISP_END          0x12
#define VGA_CRTC_OFFSET              0x13
#define VGA_CRTC_UNDERLINE           0x14
#define VGA_CRTC_V_BLANK_START       0x15
#define VGA_CRTC_V_BLANK_END         0x16
#define VGA_CRTC_MODE                0x17
#define VGA_CRTC_LINE_COMPARE        0x18
#define VGA_CRTC_REGS                VGA_CRT_C

/* VGA CRT controller bit masks */
#define VGA_CR11_LOCK_CR0_CR7        0x80 /* lock writes to CR0 - CR7 */
#define VGA_CR17_H_V_SIGNALS_ENABLED 0x80

/* VGA attribute controller register indices */
#define VGA_ATC_PALETTE0             0x00
#define VGA_ATC_PALETTE1             0x01
#define VGA_ATC_PALETTE2             0x02
#define VGA_ATC_PALETTE3             0x03
#define VGA_ATC_PALETTE4             0x04
#define VGA_ATC_PALETTE5             0x05
#define VGA_ATC_PALETTE6             0x06
#define VGA_ATC_PALETTE7             0x07
#define VGA_ATC_PALETTE8             0x08
#define VGA_ATC_PALETTE9             0x09
#define VGA_ATC_PALETTEA             0x0A
#define VGA_ATC_PALETTEB             0x0B
#define VGA_ATC_PALETTEC             0x0C
#define VGA_ATC_PALETTED             0x0D
#define VGA_ATC_PALETTEE             0x0E
#define VGA_ATC_PALETTEF             0x0F
#define VGA_ATC_MODE                 0x10
#define VGA_ATC_OVERSCAN             0x11
#define VGA_ATC_PLANE_ENABLE         0x12
#define VGA_ATC_PEL                  0x13
#define VGA_ATC_COLOR_PAGE           0x14

#define VGA_AR_ENABLE_DISPLAY        0x20

/* VGA sequencer register indices */
#define VGA_SEQ_RESET                0x00
#define VGA_SEQ_CLOCK_MODE           0x01
#define VGA_SEQ_PLANE_WRITE          0x02
#define VGA_SEQ_CHARACTER_MAP        0x03
#define VGA_SEQ_MEMORY_MODE          0x04

/* VGA sequencer register bit masks */
#define VGA_SR01_CHAR_CLK_8DOTS      0x01 /* bit 0: character clocks 8 dots wide are generated */
#define VGA_SR01_SCREEN_OFF          0x20 /* bit 5: Screen is off */
#define VGA_SR02_ALL_PLANES          0x0F /* bits 3-0: enable access to all planes */
#define VGA_SR04_EXT_MEM             0x02 /* bit 1: allows complete mem access to 256K */
#define VGA_SR04_SEQ_MODE            0x04 /* bit 2: directs system to use a sequential addressing mode */
#define VGA_SR04_CHN_4M              0x08 /* bit 3: selects modulo 4 addressing for CPU access to display memory */

/* VGA graphics controller register indices */
#define VGA_GFX_SR_VALUE             0x00
#define VGA_GFX_SR_ENABLE            0x01
#define VGA_GFX_COMPARE_VALUE        0x02
#define VGA_GFX_DATA_ROTATE          0x03
#define VGA_GFX_PLANE_READ           0x04
#define VGA_GFX_MODE                 0x05
#define VGA_GFX_MISC                 0x06
#define VGA_GFX_COMPARE_MASK         0x07
#define VGA_GFX_BIT_MASK             0x08

/* VGA graphics controller bit masks */
#define VGA_GR06_GRAPHICS_MODE       0x01

/* macro for composing an 8-bit VGA register index and value
 * into a single 16-bit quantity */
#define VGA_OUT16VAL(v, r)           (((v) << 8) | (r))

/* decide whether we should enable the faster 16-bit VGA register writes */
#ifdef __LITTLE_ENDIAN
#define VGA_OUTW_WRITE
#endif

/* VGA State Save and Restore */
#define VGA_SAVE_FONT0 1    /* save/restore plane 2 fonts   */
#define VGA_SAVE_FONT1 2    /* save/restore plane 3 fonts   */
#define VGA_SAVE_TEXT  4    /* save/restore plane 0/1 fonts */
#define VGA_SAVE_FONTS 7    /* save/restore all fonts   */
#define VGA_SAVE_MODE  8    /* save/restore video mode      */
#define VGA_SAVE_CMAP  16   /* save/restore color map/DAC   */

/**
 * @struct vgastate
 * @brief VGA 状态保存与恢复的上下文
 *
 * @details 调用方填写本结构描述目标 VGA 设备的窗口与要保存的状态
 *          范围，save_vga 与 restore_vga 据此分配 vidstate 缓冲区并
 *          逐项搬运寄存器内容与文本模式字体。
 *
 * - vgabase：MMIO 寄存器基址；为空指针时改走端口 I/O 访问
 * - membase：VGA 窗口物理基址，为 0 表示使用默认的 0xA000
 * - memsize：VGA 窗口大小，为 0 表示使用默认的 64K
 * - flags：需要保存或恢复的状态位组合，取自 VGA_SAVE 系列宏
 * - depth：当前 framebuffer 色深，仅做记录，不影响寄存器搬运
 * - num_attr：要保存的属性控制器寄存器个数，为 0 使用默认值
 * - num_crtc：要保存的 CRT 控制器寄存器个数，为 0 使用默认值
 * - num_gfx：要保存的图形控制器寄存器个数，为 0 使用默认值
 * - num_seq：要保存的序列器寄存器个数，为 0 使用默认值
 * - vidstate：由保存路径分配、供恢复路径使用的寄存器与字体缓冲区
 */
struct vgastate {
    void __iomem *vgabase;  /* mmio base, if supported         */
    uint64_t      membase;  /* VGA window base, 0 for default - 0xA000 */
    uint32_t      memsize;  /* VGA window size, 0 for default 64K      */
    uint32_t      flags;    /* what state[s] to save (see VGA_SAVE_*)  */
    uint32_t      depth;    /* current fb depth, not important     */
    uint32_t      num_attr; /* number of att registers, 0 for default  */
    uint32_t      num_crtc; /* number of crt registers, 0 for default  */
    uint32_t      num_gfx;  /* number of gfx registers, 0 for default  */
    uint32_t      num_seq;  /* number of seq registers, 0 for default  */
    void         *vidstate;
};

/**
 * @brief 保存当前 VGA 状态到 state 所指缓冲区
 *
 * @param[in,out] state 描述目标设备与待保存状态范围的上下文
 * @return 成功返回 0，负值表示错误（如内存分配失败）
 */
extern int save_vga(struct vgastate *state);

/**
 * @brief 把 state 中保存的 VGA 状态写回设备
 *
 * @param[in] state 含已保存状态的上下文，其 vidstate 必须已由保存
 *                  路径填好
 * @return 成功返回 0，负值表示错误
 */
extern int restore_vga(struct vgastate *state);

/*
 * 通用 VGA 端口读写
 */

/**
 * @brief 从 VGA 端口读取一个字节
 *
 * @details 直接落到带等待的端口读 inb_p，因此每次访问都会插入一段
 *          延迟以适应老式 VGA 芯片组的时序要求。
 *
 * @note 端口号不做范围校验，也不涉及任何锁或屏障，索引口与数据口的
 *       组合访问需调用方串行。属代码现状，本批仅登记不改。
 *
 * @param[in] port 端口 I/O 地址
 * @return 读到的 8 位寄存器值
 */
static inline unsigned char vga_io_r(unsigned short port)
{
    return inb_p(port);
}

/**
 * @brief 向 VGA 端口写入一个字节
 *
 * @details 使用带等待的端口写 outb_p，参数顺序与惯用的地址、数据
 *          顺序一致。
 *
 * @param[in] port 端口 I/O 地址
 * @param[in] val 待写入的 8 位值
 */
static inline void vga_io_w(unsigned short port, unsigned char val)
{
    outb_p(val, port);
}

/**
 * @brief 用一次 16 位端口写同时送索引与数据
 *
 * @details 通过 VGA_OUT16VAL 把 reg 放低字节、val 放高字节合成一个
 *          16 位量，再以 outw 写入索引端口，从而省掉第二次端口写。
 *          仅在定义了 VGA_OUTW_WRITE（即小端目标）时才会被上层写
 *          辅助函数选中。
 *
 * @note 字节在 16 位量中的位置隐含依赖小端序；本接口不带 outb_p
 *       那样的等待延迟。属代码现状，本批仅登记不改。
 *
 * @param[in] port 索引端口的 I/O 地址
 * @param[in] reg 寄存器索引，写入端口低字节
 * @param[in] val 寄存器数据，写入端口高字节
 */
static inline void vga_io_w_fast(unsigned short port, unsigned char reg, unsigned char val)
{
    outw(VGA_OUT16VAL(val, reg), port);
}

/**
 * @brief 从 MMIO 映射的 VGA 寄存器区读取一个字节
 *
 * @details 把 port 视为相对 regbase 的字节偏移，调用 readb 取值。
 *
 * @note 偏移不做上界校验，越界即读到映射区之外的地址；调用方须保证
 *       regbase 已映射且覆盖该偏移。属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] port 相对基址的寄存器偏移（沿用端口号数值）
 * @return 读到的 8 位寄存器值
 */
static inline unsigned char vga_mm_r(void __iomem *regbase, unsigned short port)
{
    return readb(regbase + port);
}

/**
 * @brief 向 MMIO 映射的 VGA 寄存器区写入一个字节
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] port 相对基址的寄存器偏移（沿用端口号数值）
 * @param[in] val 待写入的 8 位值
 */
static inline void vga_mm_w(void __iomem *regbase, unsigned short port, unsigned char val)
{
    writeb(val, regbase + port);
}

/**
 * @brief 用一次 16 位 MMIO 写同时送索引与数据
 *
 * @details 与 vga_io_w_fast 相同的 VGA_OUT16VAL 打包方式，只是目标
 *          地址改为 regbase 加 port 的 MMIO 地址，写入用 writew。
 *
 * @note 同样隐含依赖小端序，且不附加端口等待。属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] port 相对基址的寄存器偏移（沿用端口号数值）
 * @param[in] reg 寄存器索引，位于 16 位值的低字节
 * @param[in] val 寄存器数据，位于 16 位值的高字节
 */
static inline void vga_mm_w_fast(void __iomem *regbase, unsigned short port, unsigned char reg, unsigned char val)
{
    writew(VGA_OUT16VAL(val, reg), regbase + port);
}

/**
 * @brief 读一个 VGA 寄存器，按基址自动选择访问通道
 *
 * @details regbase 非空时走 MMIO 偏移读，为空时退化为端口 I/O 读，
 *          两者都只取一个字节。
 *
 * @note 两条通道对 port 的解释并不相同：MMIO 路径把它当作基址相对
 *       偏移，端口路径把它当作真实 I/O 端口号，因此调用方传入的数值
 *       必须与所选通道匹配。属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] port 端口号或相对基址的偏移
 * @return 读到的 8 位寄存器值
 */
static inline unsigned char vga_r(void __iomem *regbase, unsigned short port)
{
    if (regbase) {
        return vga_mm_r(regbase, port);
    } else {
        return vga_io_r(port);
    }
}

/**
 * @brief 写一个 VGA 寄存器，按基址自动选择访问通道
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] port 端口号或相对基址的偏移
 * @param[in] val 待写入的 8 位值
 */
static inline void vga_w(void __iomem *regbase, unsigned short port, unsigned char val)
{
    if (regbase) {
        vga_mm_w(regbase, port, val);
    } else {
        vga_io_w(port, val);
    }
}

/**
 * @brief 用一次 16 位合并写同时送索引与数据，按基址选择通道
 *
 * @details 基址非空时调用 MMIO 的快速写，否则调用端口快速写，两者的
 *          打包方式一致，都只在定义了 VGA_OUTW_WRITE 时被上层写辅助
 *          函数使用。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] port 索引端口号或相对基址的索引寄存器偏移
 * @param[in] reg 寄存器索引，位于 16 位值的低字节
 * @param[in] val 寄存器数据，位于 16 位值的高字节
 */
static inline void vga_w_fast(void __iomem *regbase, unsigned short port, unsigned char reg, unsigned char val)
{
    if (regbase) {
        vga_mm_w_fast(regbase, port, reg, val);
    } else {
        vga_io_w_fast(port, reg, val);
    }
}

/*
 * VGA CRT 控制器寄存器读写
 */

/**
 * @brief 读取 CRT 控制器的某个寄存器
 *
 * @details 先向 CRT 索引口写 reg 选择寄存器，再从 CRT 数据口读出并
 *          返回，两次访问之间没有屏障或延时。
 *
 * @note 固定使用彩色仿真端口组（索引 0x3D4、数据 0x3D5），单色仿真
 *       机器上端口选择会不对；索引与数据组合非原子，并发读会互相
 *       破坏游标。属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg CRT 控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_rcrt(void __iomem *regbase, unsigned char reg)
{
    vga_w(regbase, VGA_CRT_IC, reg);
    return vga_r(regbase, VGA_CRT_DC);
}

/**
 * @brief 写 CRT 控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时按索引与数据打包成 16 位一次写完，
 *          否则先向索引口写 reg、再向数据口写 val。
 *
 * @note 两次写路径同样非原子，也不检查 CRT 是否被锁定（寄存器 0x11
 *       的锁定位），并发写会互相覆盖索引。属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg CRT 控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_wcrt(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_w_fast(regbase, VGA_CRT_IC, reg, val);
#else
    vga_w(regbase, VGA_CRT_IC, reg);
    vga_w(regbase, VGA_CRT_DC, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用端口 I/O 读取 CRT 控制器的某个寄存器
 *
 * @details 向彩色仿真的 CRT 索引端口写 reg 后从数据端口读回，等价于
 *          以空基址调用通用接口，但不再做通道判断。
 *
 * @note 固定使用彩色仿真端口组，单色仿真机器需调用方自行换端口；
 *       索引写与数据读非原子且无屏障。属代码现状，本批仅登记不改。
 *
 * @param[in] reg CRT 控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_io_rcrt(unsigned char reg)
{
    vga_io_w(VGA_CRT_IC, reg);
    return vga_io_r(VGA_CRT_DC);
}

/**
 * @brief 仅用端口 I/O 写 CRT 控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时用一次 16 位合并端口写送索引与
 *          数据，否则分两次字节写。
 *
 * @note 同样固定使用彩色仿真端口组，且不检查 CRT 寄存器是否被锁定。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] reg CRT 控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_io_wcrt(unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_io_w_fast(VGA_CRT_IC, reg, val);
#else
    vga_io_w(VGA_CRT_IC, reg);
    vga_io_w(VGA_CRT_DC, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用 MMIO 读取 CRT 控制器的某个寄存器
 *
 * @details 向基址加 CRT 索引偏移写 reg，再从基址加 CRT 数据偏移读回，
 *          两个偏移沿用彩色仿真的端口号数值。
 *
 * @note 偏移未做上界校验，也不区分单色仿真的另一组端口。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg CRT 控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_mm_rcrt(void __iomem *regbase, unsigned char reg)
{
    vga_mm_w(regbase, VGA_CRT_IC, reg);
    return vga_mm_r(regbase, VGA_CRT_DC);
}

/**
 * @brief 仅用 MMIO 写 CRT 控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时以一次 16 位 writew 同时送索引与
 *          数据到索引偏移处，否则分两次 writeb 写索引和数据偏移。
 *
 * @note 两次写路径非原子，也不检查 CRT 锁定位。属代码现状，本批仅
 *       登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg CRT 控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_mm_wcrt(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_mm_w_fast(regbase, VGA_CRT_IC, reg, val);
#else
    vga_mm_w(regbase, VGA_CRT_IC, reg);
    vga_mm_w(regbase, VGA_CRT_DC, val);
#endif /* VGA_OUTW_WRITE */
}

/*
 * VGA 序列器寄存器读写
 */

/**
 * @brief 读取序列器的某个寄存器
 *
 * @details 先写序列器索引寄存器选中 reg，再读序列器数据寄存器返回，
 *          访问通道由 regbase 决定。
 *
 * @note 索引写与数据读之间无锁无屏障，并发访问会互相破坏索引状态。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 序列器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_rseq(void __iomem *regbase, unsigned char reg)
{
    vga_w(regbase, VGA_SEQ_I, reg);
    return vga_r(regbase, VGA_SEQ_D);
}

/**
 * @brief 写序列器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时把索引与数据打包成 16 位一次写完，
 *          否则先写索引寄存器再写数据寄存器。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 序列器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_wseq(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_w_fast(regbase, VGA_SEQ_I, reg, val);
#else
    vga_w(regbase, VGA_SEQ_I, reg);
    vga_w(regbase, VGA_SEQ_D, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用端口 I/O 读取序列器的某个寄存器
 *
 * @details 向序列器索引端口写 reg 后从数据端口读回，不做通道判断。
 *
 * @param[in] reg 序列器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_io_rseq(unsigned char reg)
{
    vga_io_w(VGA_SEQ_I, reg);
    return vga_io_r(VGA_SEQ_D);
}

/**
 * @brief 仅用端口 I/O 写序列器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时用一次 16 位合并端口写送索引与
 *          数据，否则分两次字节写。
 *
 * @note 合并写路径不附加字节写那样的等待延迟。属代码现状，本批仅
 *       登记不改。
 *
 * @param[in] reg 序列器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_io_wseq(unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_io_w_fast(VGA_SEQ_I, reg, val);
#else
    vga_io_w(VGA_SEQ_I, reg);
    vga_io_w(VGA_SEQ_D, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用 MMIO 读取序列器的某个寄存器
 *
 * @details 向基址加序列器索引偏移写 reg，再从基址加序列器数据偏移
 *          读回。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 序列器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_mm_rseq(void __iomem *regbase, unsigned char reg)
{
    vga_mm_w(regbase, VGA_SEQ_I, reg);
    return vga_mm_r(regbase, VGA_SEQ_D);
}

/**
 * @brief 仅用 MMIO 写序列器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时以一次 16 位 writew 同时送索引与
 *          数据到索引偏移处，否则分两次 writeb 写索引和数据偏移。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 序列器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_mm_wseq(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_mm_w_fast(regbase, VGA_SEQ_I, reg, val);
#else
    vga_mm_w(regbase, VGA_SEQ_I, reg);
    vga_mm_w(regbase, VGA_SEQ_D, val);
#endif /* VGA_OUTW_WRITE */
}

/*
 * VGA 图形控制器寄存器读写
 */

/**
 * @brief 读取图形控制器的某个寄存器
 *
 * @details 先写图形控制器索引寄存器选中 reg，再读其数据寄存器返回，
 *          访问通道由 regbase 决定。
 *
 * @note 索引写与数据读非原子，也不含复位属性控制器触发器的读操作。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 图形控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_rgfx(void __iomem *regbase, unsigned char reg)
{
    vga_w(regbase, VGA_GFX_I, reg);
    return vga_r(regbase, VGA_GFX_D);
}

/**
 * @brief 写图形控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时把索引与数据打包成 16 位一次写完，
 *          否则先写索引寄存器再写数据寄存器。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 图形控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_wgfx(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_w_fast(regbase, VGA_GFX_I, reg, val);
#else
    vga_w(regbase, VGA_GFX_I, reg);
    vga_w(regbase, VGA_GFX_D, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用端口 I/O 读取图形控制器的某个寄存器
 *
 * @details 向图形索引端口写 reg 后从图形数据端口读回，不做通道判断。
 *
 * @param[in] reg 图形控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_io_rgfx(unsigned char reg)
{
    vga_io_w(VGA_GFX_I, reg);
    return vga_io_r(VGA_GFX_D);
}

/**
 * @brief 仅用端口 I/O 写图形控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时用一次 16 位合并端口写送索引与
 *          数据，否则分两次字节写。
 *
 * @param[in] reg 图形控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_io_wgfx(unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_io_w_fast(VGA_GFX_I, reg, val);
#else
    vga_io_w(VGA_GFX_I, reg);
    vga_io_w(VGA_GFX_D, val);
#endif /* VGA_OUTW_WRITE */
}

/**
 * @brief 仅用 MMIO 读取图形控制器的某个寄存器
 *
 * @details 向基址加图形索引偏移写 reg，再从基址加图形数据偏移读回。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 图形控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_mm_rgfx(void __iomem *regbase, unsigned char reg)
{
    vga_mm_w(regbase, VGA_GFX_I, reg);
    return vga_mm_r(regbase, VGA_GFX_D);
}

/**
 * @brief 仅用 MMIO 写图形控制器的某个寄存器
 *
 * @details 定义了 VGA_OUTW_WRITE 时以一次 16 位 writew 同时送索引与
 *          数据到索引偏移处，否则分两次 writeb 写索引和数据偏移。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 图形控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_mm_wgfx(void __iomem *regbase, unsigned char reg, unsigned char val)
{
#ifdef VGA_OUTW_WRITE
    vga_mm_w_fast(regbase, VGA_GFX_I, reg, val);
#else
    vga_mm_w(regbase, VGA_GFX_I, reg);
    vga_mm_w(regbase, VGA_GFX_D, val);
#endif /* VGA_OUTW_WRITE */
}

/*
 * VGA 属性控制器寄存器读写
 */

/**
 * @brief 读取属性控制器的某个寄存器
 *
 * @details 先向属性索引兼写端口写 reg，再从属性数据读端口取回数值。
 *
 * @note 属性控制器有一路索引/数据触发器，硬件要求先读输入状态寄存器
 *       才能复位其状态；本接口不做该复位，读写顺序完全依赖调用方。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 属性控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_rattr(void __iomem *regbase, unsigned char reg)
{
    vga_w(regbase, VGA_ATT_IW, reg);
    return vga_r(regbase, VGA_ATT_R);
}

/**
 * @brief 写属性控制器的某个寄存器
 *
 * @details 先向属性索引兼写端口写 reg 选择寄存器，再向属性数据写端口
 *          写 val；与其他控制器不同，这里没有 16 位合并写的可能。
 *
 * @note 属性写端口与索引端口地址相同（0x3C0），写入内容依赖触发器
 *       的当前状态，接口本身不复位触发器也不校验 reg 是否越界。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址，为空指针表示使用端口 I/O
 * @param[in] reg 属性控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_wattr(void __iomem *regbase, unsigned char reg, unsigned char val)
{
    vga_w(regbase, VGA_ATT_IW, reg);
    vga_w(regbase, VGA_ATT_W, val);
}

/**
 * @brief 仅用端口 I/O 读取属性控制器的某个寄存器
 *
 * @details 向属性索引兼写端口写 reg，再从属性数据读端口取回数值。
 *
 * @param[in] reg 属性控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_io_rattr(unsigned char reg)
{
    vga_io_w(VGA_ATT_IW, reg);
    return vga_io_r(VGA_ATT_R);
}

/**
 * @brief 仅用端口 I/O 写属性控制器的某个寄存器
 *
 * @details 两次带等待的字节写：先写索引兼写端口选寄存器，再写数据
 *          端口送数值。
 *
 * @note 同样不复位属性控制器的索引/数据触发器。属代码现状，本批仅
 *       登记不改。
 *
 * @param[in] reg 属性控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
static inline void vga_io_wattr(unsigned char reg, unsigned char val)
{
    vga_io_w(VGA_ATT_IW, reg);
    vga_io_w(VGA_ATT_W, val);
}

/**
 * @brief 仅用 MMIO 读取属性控制器的某个寄存器
 *
 * @details 向基址加属性索引偏移写 reg，再从基址加属性数据读偏移取回。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 属性控制器寄存器索引
 * @return 该寄存器的 8 位值
 */
static inline unsigned char vga_mm_rattr(void __iomem *regbase, unsigned char reg)
{
    vga_mm_w(regbase, VGA_ATT_IW, reg);
    return vga_mm_r(regbase, VGA_ATT_R);
}

/**
 * @brief 仅用 MMIO 写属性控制器的某个寄存器
 *
 * @details 两次 writeb：先写属性索引兼写偏移选寄存器，再写属性数据
 *          写偏移送数值，两者偏移数值相同（均为 0x3C0）。
 *
 * @note 偏移未做上界校验，也不复位属性控制器触发器。属代码现状，
 *       本批仅登记不改。
 *
 * @param[in] regbase MMIO 寄存器基址
 * @param[in] reg 属性控制器寄存器索引
 * @param[in] val 待写入该寄存器的 8 位值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void vga_mm_wattr(void __iomem *regbase, unsigned char reg, unsigned char val)
{
    vga_mm_w(regbase, VGA_ATT_IW, reg);
    vga_mm_w(regbase, VGA_ATT_W, val);
}

#endif /* __linux_video_vga_h__ */
