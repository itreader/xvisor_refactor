/**
 * @file drivers/include/linux/mtd/cfi.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 include/linux/mtd/cfi.h
 *
 * Copyright © 2000-2010 David Woodhouse <dwmw2@infradead.org> et al.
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
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * @file cfi.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Common Flash Interface (CFI) header
 */

#ifndef __MTD_CFI_H__
#define __MTD_CFI_H__

#include <linux/bug.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/mtd/cfi_endian.h>
#include <linux/mtd/flashchip.h>
#include <linux/mtd/map.h>
#include <linux/types.h>

#if 0
#ifdef CONFIG_MTD_CFI_I1
#define cfi_interleave(cfi)      1
#define cfi_interleave_is_1(cfi) (cfi_interleave(cfi) == 1)
#else
#define cfi_interleave_is_1(cfi) (0)
#endif

#ifdef CONFIG_MTD_CFI_I2
#ifdef cfi_interleave
#undef cfi_interleave
#define cfi_interleave(cfi) ((cfi)->interleave)
#else
#define cfi_interleave(cfi) 2
#endif
#define cfi_interleave_is_2(cfi) (cfi_interleave(cfi) == 2)
#else
#define cfi_interleave_is_2(cfi) (0)
#endif

#ifdef CONFIG_MTD_CFI_I4
#ifdef cfi_interleave
#undef cfi_interleave
#define cfi_interleave(cfi) ((cfi)->interleave)
#else
#define cfi_interleave(cfi) 4
#endif
#define cfi_interleave_is_4(cfi) (cfi_interleave(cfi) == 4)
#else
#define cfi_interleave_is_4(cfi) (0)
#endif

#ifdef CONFIG_MTD_CFI_I8
#ifdef cfi_interleave
#undef cfi_interleave
#define cfi_interleave(cfi) ((cfi)->interleave)
#else
#define cfi_interleave(cfi) 8
#endif
#define cfi_interleave_is_8(cfi) (cfi_interleave(cfi) == 8)
#else
#define cfi_interleave_is_8(cfi) (0)
#endif

#ifndef cfi_interleave
#warning No CONFIG_MTD_CFI_Ix selected. No NOR chip support can work.
/**
 * @brief 未选中任何 CONFIG_MTD_CFI_Ix 交错配置时的兜底实现。
 * @param[in] cfi 指向 cfi_private 的指针，此兜底版本不予使用
 * @return 恒不返回：先调用 BUG 触发内核错误，后面的 return 0 仅为满足签名
 */
static inline int cfi_interleave(void *cfi)
{
    BUG();
    return 0;
}
#endif
#endif /* 0 */

/**
 * @brief 判断给定交错度是否为当前内核配置所支持。
 * @param[in] i 待检查的交错度，取值为 1、2、4 或 8
 * @return 对应的 CONFIG_MTD_CFI_Ix 已开启且等于 i 时返回 1，其余含 default 分支返回 0
 *
 * 用 switch 逐项匹配 1、2、4、8，每个 case 由各自的 CONFIG_MTD_CFI_Ix 宏保护，
 * 未开启的分支在编译期被剔除。
 */
static inline int cfi_interleave_supported(int i)
{
    switch (i) {
#ifdef CONFIG_MTD_CFI_I1

        case 1:
#endif
#ifdef CONFIG_MTD_CFI_I2
        case 2:
#endif
#ifdef CONFIG_MTD_CFI_I4
        case 4:
#endif
#ifdef CONFIG_MTD_CFI_I8
        case 8:
#endif
            return 1;

        default:
            return 0;
    }
}

/* NB: these values must represents the number of bytes needed to meet the
 *     device type (x8, x16, x32).  Eg. a 32 bit device is 4 x 8 bytes.
 *     These numbers are used in calculations.
 */
#define CFI_DEVICETYPE_X8              (8 / 8)
#define CFI_DEVICETYPE_X16             (16 / 8)
#define CFI_DEVICETYPE_X32             (32 / 8)
#define CFI_DEVICETYPE_X64             (64 / 8)

/* Device Interface Code Assignments from the "Common Flash Memory Interface
 * Publication 100" dated December 1, 2001.
 */
#define CFI_INTERFACE_X8_ASYNC         0x0000
#define CFI_INTERFACE_X16_ASYNC        0x0001
#define CFI_INTERFACE_X8_BY_X16_ASYNC  0x0002
#define CFI_INTERFACE_X32_ASYNC        0x0003
#define CFI_INTERFACE_X16_BY_X32_ASYNC 0x0005
#define CFI_INTERFACE_NOT_ALLOWED      0xffff

/* NB: We keep these structures in memory in HOST byteorder, except
 * where individually noted.
 */

/* Basic Query Structure */
struct cfi_ident {
    uint8_t  qry[3];
    uint16_t P_ID;
    uint16_t P_ADR;
    uint16_t A_ID;
    uint16_t A_ADR;
    uint8_t  VccMin;
    uint8_t  VccMax;
    uint8_t  VppMin;
    uint8_t  VppMax;
    uint8_t  WordWriteTimeoutTyp;
    uint8_t  BufWriteTimeoutTyp;
    uint8_t  BlockEraseTimeoutTyp;
    uint8_t  ChipEraseTimeoutTyp;
    uint8_t  WordWriteTimeoutMax;
    uint8_t  BufWriteTimeoutMax;
    uint8_t  BlockEraseTimeoutMax;
    uint8_t  ChipEraseTimeoutMax;
    uint8_t  DevSize;
    uint16_t InterfaceDesc;
    uint16_t MaxBufWriteSize;
    uint8_t  NumEraseRegions;
    uint32_t EraseRegionInfo[0]; /* Not host ordered */
} __attribute__((packed));

/* Extended Query Structure for both PRI and ALT */

struct cfi_extquery {
    uint8_t pri[3];
    uint8_t MajorVersion;
    uint8_t MinorVersion;
} __attribute__((packed));

/* Vendor-Specific PRI for Intel/Sharp Extended Command Set (0x0001) */

struct cfi_pri_intelext {
    uint8_t  pri[3];
    uint8_t  MajorVersion;
    uint8_t  MinorVersion;
    uint32_t FeatureSupport; /* if bit 31 is set then an additional uint32_t feature
                    block follows - FIXME - not currently supported */
    uint8_t  SuspendCmdSupport;
    uint16_t BlkStatusRegMask;
    uint8_t  VccOptimal;
    uint8_t  VppOptimal;
    uint8_t  NumProtectionFields;
    uint16_t ProtRegAddr;
    uint8_t  FactProtRegSize;
    uint8_t  UserProtRegSize;
    uint8_t  extra[0];
} __attribute__((packed));

struct cfi_intelext_otpinfo {
    uint32_t ProtRegAddr;
    uint16_t FactGroups;
    uint8_t  FactProtRegSize;
    uint16_t UserGroups;
    uint8_t  UserProtRegSize;
} __attribute__((packed));

struct cfi_intelext_blockinfo {
    uint16_t NumIdentBlocks;
    uint16_t BlockSize;
    uint16_t MinBlockEraseCycles;
    uint8_t  BitsPerCell;
    uint8_t  BlockCap;
} __attribute__((packed));

struct cfi_intelext_regioninfo {
    uint16_t                      NumIdentPartitions;
    uint8_t                       NumOpAllowed;
    uint8_t                       NumOpAllowedSimProgMode;
    uint8_t                       NumOpAllowedSimEraMode;
    uint8_t                       NumBlockTypes;
    struct cfi_intelext_blockinfo BlockTypes[1];
} __attribute__((packed));

struct cfi_intelext_programming_regioninfo {
    uint8_t ProgRegShift;
    uint8_t Reserved1;
    uint8_t ControlValid;
    uint8_t Reserved2;
    uint8_t ControlInvalid;
    uint8_t Reserved3;
} __attribute__((packed));

/* Vendor-Specific PRI for AMD/Fujitsu Extended Command Set (0x0002) */

struct cfi_pri_amdstd {
    uint8_t pri[3];
    uint8_t MajorVersion;
    uint8_t MinorVersion;
    uint8_t SiliconRevision; /* bits 1-0: Address Sensitive Unlock */
    uint8_t EraseSuspend;
    uint8_t BlkProt;
    uint8_t TmpBlkUnprotect;
    uint8_t BlkProtUnprot;
    uint8_t SimultaneousOps;
    uint8_t BurstMode;
    uint8_t PageMode;
    uint8_t VppMin;
    uint8_t VppMax;
    uint8_t TopBottom;
} __attribute__((packed));

/* Vendor-Specific PRI for Atmel chips (command set 0x0002) */

struct cfi_pri_atmel {
    uint8_t pri[3];
    uint8_t MajorVersion;
    uint8_t MinorVersion;
    uint8_t Features;
    uint8_t BottomBoot;
    uint8_t BurstMode;
    uint8_t PageMode;
} __attribute__((packed));

struct cfi_pri_query {
    uint8_t  NumFields;
    uint32_t ProtField[1]; /* Not host ordered */
} __attribute__((packed));

struct cfi_bri_query {
    uint8_t  PageModeReadCap;
    uint8_t  NumFields;
    uint32_t ConfField[1]; /* Not host ordered */
} __attribute__((packed));

#define P_ID_NONE              0x0000
#define P_ID_INTEL_EXT         0x0001
#define P_ID_AMD_STD           0x0002
#define P_ID_INTEL_STD         0x0003
#define P_ID_AMD_EXT           0x0004
#define P_ID_WINBOND           0x0006
#define P_ID_ST_ADV            0x0020
#define P_ID_MITSUBISHI_STD    0x0100
#define P_ID_MITSUBISHI_EXT    0x0101
#define P_ID_SST_PAGE          0x0102
#define P_ID_SST_OLD           0x0701
#define P_ID_INTEL_PERFORMANCE 0x0200
#define P_ID_INTEL_DATA        0x0210
#define P_ID_RESERVED          0xffff

#define CFI_MODE_CFI           1
#define CFI_MODE_JEDEC         0

#if 0
struct cfi_private {
    uint16_t cmdset;
    void *cmdset_private;
    int interleave;
    int device_type;
    int cfi_mode;       /* Are we a JEDEC device pretending to be CFI? */
    int addr_unlock1;
    int addr_unlock2;
    struct mtd_info *(*cmdset_setup)(struct map_info *);
    struct cfi_ident *cfiq; /* For now only one. We insist that all devs
                  must be of the same type. */
    int mfr, id;
    int numchips;
    map_word sector_erase_cmd;
    uint64_t chipshift; /* Because they're of the same type */
    const char *im_name;     /* inter_module name for cmdset_setup */
    struct flchip chips[0];  /* per-chip data structure for each chip */
};

/**
 * @brief 依据器件宽度与交错度把 CFI 命令偏移换算成实际的命令物理地址。
 * @param[in] cmd_ofs 命令的逻辑偏移（命令序列里与几何无关的地址，如 0x555、0x2aa）
 * @param[in] map     目标映射，提供 bankwidth
 * @param[in] cfi     CFI 私有数据，提供 device_type 与 interleave
 * @return 换算后的物理命令地址
 *
 * 物理地址等于 (cmd_ofs * device_type) * interleave。当器件宽度乘交错度大于总线
 * 宽度（宽器件挂在窄总线的兼容模式），且命令偏移低字节等于 0xaa 时，再按
 * (device_type 右移一位) * interleave 置上对应字节通道的低位，使命令落到正确的字节。
 */
static inline uint32_t cfi_build_cmd_addr(uint32_t cmd_ofs,
        struct map_info *map, struct cfi_private *cfi)
{
    unsigned bankwidth = map_bankwidth(map);
    unsigned interleave = cfi_interleave(cfi);
    unsigned type = cfi->device_type;
    uint32_t addr;

    addr = (cmd_ofs * type) * interleave;

    /* Modify the unlock address if we are in compatibility mode.
     * For 16bit devices on 8 bit busses
     * and 32bit devices on 16 bit busses
     * set the low bit of the alternating bit sequence of the address.
     */
    if (((type * interleave) > bankwidth) && ((cmd_ofs & 0xff) == 0xaa))
        addr |= (type >> 1)*interleave;

    return  addr;
}

/**
 * @brief 按总线宽度与交错度把一个 CFI 命令复制填充到整个 map_word。
 * @param[in] cmd  要下发的单器件命令值
 * @param[in] map  目标映射，提供 bankwidth 及是否为大总线宽
 * @param[in] cfi  CFI 私有数据，提供 interleave
 * @return 每个 word 都已填好命令位模式的 map_word
 *
 * 先由 bankwidth 与 interleave 求出 chip_mode（单器件字节数）与 chips_per_word
 * （一个 64 位里含几颗芯片）；用 chip_mode 经 cpu_to_cfi16 或 cpu_to_cfi32 定出
 * 单器件的命令位模式，再按 chips_per_word 逐级左移把该模式复制填满，最后写入
 * val 的每个 word。常见配置下这些分支基本被编译器优化掉。
 */
static inline map_word cfi_build_cmd(uint64_t cmd, struct map_info *map, struct cfi_private *cfi)
{
    map_word val = { {0} };
    int wordwidth, words_per_bus, chip_mode, chips_per_word;
    uint64_t onecmd;
    int i;

    /* We do it this way to give the compiler a fighting chance
       of optimising away all the crap for 'bankwidth' larger than
       an uint64_t, in the common case where that support is
       disabled */
    if (map_bankwidth_is_large(map)) {
        wordwidth = sizeof(uint64_t);
        words_per_bus = (map_bankwidth(map)) / wordwidth; // i.e. normally 1
    } else {
        wordwidth = map_bankwidth(map);
        words_per_bus = 1;
    }

    chip_mode = map_bankwidth(map) / cfi_interleave(cfi);
    chips_per_word = wordwidth * cfi_interleave(cfi) / map_bankwidth(map);

    /* First, determine what the bit-pattern should be for a single
       device, according to chip mode and endianness... */
    switch (chip_mode) {
    default:
        BUG();

    case 1:
        onecmd = cmd;
        break;

    case 2:
        onecmd = cpu_to_cfi16(map, cmd);
        break;

    case 4:
        onecmd = cpu_to_cfi32(map, cmd);
        break;
    }

    /* Now replicate it across the size of an uint64_t, or
       just to the bus width as appropriate */
    switch (chips_per_word) {
    default:
        BUG();
#if BITS_PER_LONG >= 64

    case 8:
        onecmd |= (onecmd << (chip_mode * 32));
#endif

    case 4:
        onecmd |= (onecmd << (chip_mode * 16));

    case 2:
        onecmd |= (onecmd << (chip_mode * 8));

    case 1:
        ;
    }

    /* And finally, for the multi-word case, replicate it
       in all words in the structure */
    for (i=0; i < words_per_bus; i++) {
        val.x[i] = onecmd;
    }

    return val;
}
#define CMD(x) cfi_build_cmd((x), map, cfi)


/**
 * @brief 把一次总线读取的 map_word 状态值还原合并为单个 CPU 端整数。
 * @param[in] val 从 map 读回的原始状态字
 * @param[in] map 目标映射，决定总线宽度
 * @param[in] cfi CFI 私有数据，决定交错度
 * @return 合并并按设备宽度换序后的状态值
 *
 * 先按 chip_mode 与 chips_per_word 把各 word 或在一起，再逐级右移把复制到 64 位
 * 里的位模式折叠回来，最后按 chip_mode 调 cfi16_to_cpu 或 cfi32_to_cpu 把 CFI
 * 字节序转成主机字节序。
 */
static inline uint64_t cfi_merge_status(map_word val, struct map_info *map,
                                        struct cfi_private *cfi)
{
    int wordwidth, words_per_bus, chip_mode, chips_per_word;
    uint64_t onestat, res = 0;
    int i;

    /* We do it this way to give the compiler a fighting chance
       of optimising away all the crap for 'bankwidth' larger than
       an uint64_t, in the common case where that support is
       disabled */
    if (map_bankwidth_is_large(map)) {
        wordwidth = sizeof(uint64_t);
        words_per_bus = (map_bankwidth(map)) / wordwidth; // i.e. normally 1
    } else {
        wordwidth = map_bankwidth(map);
        words_per_bus = 1;
    }

    chip_mode = map_bankwidth(map) / cfi_interleave(cfi);
    chips_per_word = wordwidth * cfi_interleave(cfi) / map_bankwidth(map);

    onestat = val.x[0];

    /* Or all status words together */
    for (i=1; i < words_per_bus; i++) {
        onestat |= val.x[i];
    }

    res = onestat;

    switch(chips_per_word) {
    default:
        BUG();
#if BITS_PER_LONG >= 64

    case 8:
        res |= (onestat >> (chip_mode * 32));
#endif

    case 4:
        res |= (onestat >> (chip_mode * 16));

    case 2:
        res |= (onestat >> (chip_mode * 8));

    case 1:
        ;
    }

    /* Last, determine what the bit-pattern should be for a single
       device, according to chip mode and endianness... */
    switch (chip_mode) {
    case 1:
        break;

    case 2:
        res = cfi16_to_cpu(map, res);
        break;

    case 4:
        res = cfi32_to_cpu(map, res);
        break;

    default:
        BUG();
    }

    return res;
}

#define MERGESTATUS(x) cfi_merge_status((x), map, cfi)


/**
 * @brief 向某片 flash 的一个 bank 下发一条 CFI 命令。
 * @param[in]  cmd      要下发的命令字节
 * @param[in]  cmd_addr 命令的逻辑地址偏移（命令序列里与几何无关的地址）
 * @param[in]  base     flash 在线性地址空间的基址
 * @param[in]  map      目标映射
 * @param[in]  cfi      CFI 私有数据
 * @param[in]  type     器件类型，随命令下发使用
 * @param[out] prev_val 非空时回填写命令之前该地址上的旧值，可为空指针
 * @return 命令实际写入位置相对 base 的偏移，即 addr 减 base
 *
 * 先用 cfi_build_cmd_addr 把 cmd_addr 换算成物理地址并加上 base，用 cfi_build_cmd
 * 生成命令字 val；若 prev_val 非空则先 map_read 保存旧值，随后 map_write 写入命令，
 * 读旧值在前、写命令在后不可颠倒。
 */
static inline uint32_t cfi_send_gen_cmd(uint8_t cmd, uint32_t cmd_addr, uint32_t base,
                                        struct map_info *map, struct cfi_private *cfi,
                                        int type, map_word *prev_val)
{
    map_word val;
    uint32_t addr = base + cfi_build_cmd_addr(cmd_addr, map, cfi);
    val = cfi_build_cmd(cmd, map, cfi);

    if (prev_val)
        *prev_val = map_read(map, addr);

    map_write(map, val, addr);

    return addr - base;
}

/**
 * @brief 从查询地址读取一个字节，即 CFI 查询命令序列的响应。
 * @param[in] map  目标映射
 * @param[in] addr 查询地址
 * @return 读回的字节；16 位与更宽总线经相应换序后取其低字节
 */
static inline uint8_t cfi_read_query(struct map_info *map, uint32_t addr)
{
    map_word val = map_read(map, addr);

    if (map_bankwidth_is_1(map)) {
        return val.x[0];
    } else if (map_bankwidth_is_2(map)) {
        return cfi16_to_cpu(map, val.x[0]);
    } else {
        /* No point in a 64-bit byteswap since that would just be
           swapping the responses from different chips, and we are
           only interested in one chip (a representative sample) */
        return cfi32_to_cpu(map, val.x[0]);
    }
}

/**
 * @brief 从查询地址读取 16 位值，即 CFI 查询命令序列的响应。
 * @param[in] map  目标映射
 * @param[in] addr 查询地址
 * @return 8 位总线仅返回低字节（对 val.x[0] 掩掉高 8 位）；16 位总线经 cfi16_to_cpu；
 *         更宽总线经 cfi32_to_cpu
 */
static inline uint16_t cfi_read_query16(struct map_info *map, uint32_t addr)
{
    map_word val = map_read(map, addr);

    if (map_bankwidth_is_1(map)) {
        return val.x[0] & 0xff;
    } else if (map_bankwidth_is_2(map)) {
        return cfi16_to_cpu(map, val.x[0]);
    } else {
        /* No point in a 64-bit byteswap since that would just be
           swapping the responses from different chips, and we are
           only interested in one chip (a representative sample) */
        return cfi32_to_cpu(map, val.x[0]);
    }
}

/**
 * @brief 延时若干微秒，按量级选择睡眠或忙等。
 * @param[in] us 需要延时的微秒数
 *
 * 当 us 大于等于 1000 时用 (us+999)/1000 向上取整换算成毫秒并调 msleep；
 * 否则调 udelay 忙等再 cond_resched 让出 CPU。
 */
static inline void cfi_udelay(int us)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (us >= 1000) {
        msleep((us+999)/1000);
    } else {
        udelay(us);
        cond_resched();
    }
}

int __xipram cfi_qry_present(struct map_info *map, uint32_t base,
                             struct cfi_private *cfi);
int __xipram cfi_qry_mode_on(uint32_t base, struct map_info *map,
                             struct cfi_private *cfi);
void __xipram cfi_qry_mode_off(uint32_t base, struct map_info *map,
                               struct cfi_private *cfi);

struct cfi_extquery *cfi_read_pri(struct map_info *map, uint16_t addr, uint16_t size,
                                  const char* name);
struct cfi_fixup {
    uint16_t mfr;
    uint16_t id;
    void (*fixup)(struct mtd_info *mtd);
};
#endif /* 0 */

#define CFI_MFR_ANY          0xFFFF
#define CFI_ID_ANY           0xFFFF
#define CFI_MFR_CONTINUATION 0x007F

#define CFI_MFR_AMD          0x0001
#define CFI_MFR_AMIC         0x0037
#define CFI_MFR_ATMEL        0x001F
#define CFI_MFR_EON          0x001C
#define CFI_MFR_FUJITSU      0x0004
#define CFI_MFR_HYUNDAI      0x00AD
#define CFI_MFR_INTEL        0x0089
#define CFI_MFR_MACRONIX     0x00C2
#define CFI_MFR_NEC          0x0010
#define CFI_MFR_PMC          0x009D
#define CFI_MFR_SAMSUNG      0x00EC
#define CFI_MFR_SHARP        0x00B0
#define CFI_MFR_SST          0x00BF
#define CFI_MFR_ST           0x0020 /* STMicroelectronics */
#define CFI_MFR_TOSHIBA      0x0098
#define CFI_MFR_WINBOND      0x00DA

#if 0
void cfi_fixup(struct mtd_info *mtd, struct cfi_fixup* fixups);

typedef int (*varsize_frob_t)(struct map_info *map, struct flchip *chip,
                              uint64_t addr, int len, void *thunk);

int cfi_varsize_frob(struct mtd_info *mtd, varsize_frob_t frob,
                     loff_t ofs, size_t len, void *thunk);
#endif

#endif /* __MTD_CFI_H__ */
