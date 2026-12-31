/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file fat_control.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief FAT 控制功能实现（引导扇区解析、FAT 表缓存与簇链管理）
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_wall_clock.h>

#include "fat_control.h"

/**
 * @brief 把 FAT 缓存中的一个脏扇区写回所有 FAT 副本
 *
 * @details 缓存槽 index 未标记脏时直接返回。否则对 number_of_fat 份 FAT
 *          逐一计算目标字节偏移：
 *          (first_fat_sector + i * sectors_per_fat) * bytes_per_sector
 *          + fat_cache_num[index] * bytes_per_sector，
 *          把该槽缓存的一整个扇区写入。全部副本写成功后才清除脏标志，
 *          任一副本短写则立即返回错误并保留脏标志。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] index 缓存槽下标，取值 [0, FAT_TABLE_CACHE_SIZE)
 *
 * @return 非脏或写回成功返回 VMM_OK；短写返回 VMM_ERR_IO
 *
 * @details 本函数不自行加锁，调用者必须持有 fat_cache_lock。
 */
static int __fatfs_control_flush_fat_cache(fatfs_control_t *ctrl, uint32_t index)
{
    uint32_t i, sect_num;
    uint64_t fat_base, len;

    if (!ctrl->fat_cache_dirty[index]) {
        return VMM_OK;
    }

    for (i = 0; i < ctrl->number_of_fat; i++) {
        fat_base = ((uint64_t)ctrl->first_fat_sector + (i * ctrl->sectors_per_fat)) * ctrl->bytes_per_sector;
        sect_num = ctrl->fat_cache_num[index];
        len      = vmm_block_device_write(
            ctrl->block_device, &ctrl->fat_cache_buf[index * ctrl->bytes_per_sector], fat_base + sect_num * ctrl->bytes_per_sector,
            ctrl->bytes_per_sector);

        if (len != ctrl->bytes_per_sector) {
            return VMM_ERR_IO;
        }
    }

    ctrl->fat_cache_dirty[index] = FALSE;

    return VMM_OK;
}

/**
 * @brief 在 FAT 缓存中查找指定扇区
 *
 * @details 线性比较每个缓存槽记录的 fat_cache_num 与 sect_num，缓存槽与
 *          扇区号并非固定映射，因此必须逐槽查找。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] sect_num FAT 区域内的扇区号
 *
 * @return 命中返回缓存槽下标；未命中返回 -1
 */
static int __fatfs_control_find_fat_cache(fatfs_control_t *ctrl, uint32_t sect_num)
{
    int index;

    for (index = 0; index < FAT_TABLE_CACHE_SIZE; index++) {
        if (ctrl->fat_cache_num[index] == sect_num) {
            return index;
        }
    }

    return -1;
}

/**
 * @brief 确保指定 FAT 扇区已装入缓存
 *
 * @details 先调用 __fatfs_control_find_fat_cache() 判断缓存命中，命中直接
 *          返回。未命中时以 fat_cache_victim 作为轮转 victim（自增到
 *          FAT_TABLE_CACHE_SIZE 后回绕到 0），先写回该槽的脏数据，再从
 *          第一份 FAT 的 first_fat_sector * bytes_per_sector +
 *          sect_num * bytes_per_sector 处读入一整个扇区，最后更新该槽记录
 *          的扇区号。各 FAT 副本内容一致，因此只从第一份读取。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] sect_num 需要装入的 FAT 扇区号
 *
 * @return 命中或装入成功返回 VMM_OK；写回脏数据失败返回其错误码；读取
 *         不完整返回 VMM_ERR_IO
 *
 * @details 本函数不自行加锁，调用者必须持有 fat_cache_lock。
 */
static int __fatfs_control_load_fat_cache(fatfs_control_t *ctrl, uint32_t sect_num)
{
    int      rc;
    uint32_t index;
    uint64_t fat_base, len;

    if (-1 < __fatfs_control_find_fat_cache(ctrl, sect_num)) {
        return VMM_OK;
    }

    index = ctrl->fat_cache_victim;
    ctrl->fat_cache_victim++;

    if (ctrl->fat_cache_victim == FAT_TABLE_CACHE_SIZE) {
        ctrl->fat_cache_victim = 0;
    }

    rc = __fatfs_control_flush_fat_cache(ctrl, index);

    if (rc) {
        return rc;
    }

    fat_base = (uint64_t)ctrl->first_fat_sector * ctrl->bytes_per_sector;
    len      = vmm_block_device_read(
        ctrl->block_device, &ctrl->fat_cache_buf[index * ctrl->bytes_per_sector], fat_base + sect_num * ctrl->bytes_per_sector,
        ctrl->bytes_per_sector);

    if (len != ctrl->bytes_per_sector) {
        return VMM_ERR_IO;
    }

    ctrl->fat_cache_num[index] = sect_num;

    return VMM_OK;
}

/**
 * @brief 从 FAT 缓存读取一个表项
 *
 * @details pos 是 FAT 区域内的字节偏移：若已超过
 *          sectors_per_fat * bytes_per_sector 则返回 0。否则按
 *          sect_num = pos / bytes_per_sector、sect_off = pos % bytes_per_sector
 *          换算，调用 __fatfs_control_load_fat_cache() 保证扇区在缓存中，
 *          再查出槽号，从槽内 sect_off 处取出表项：FAT12/FAT16 取 2 字节，
 *          FAT32 取 4 字节，按小端顺序放入 buf。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[out] buf 输出缓冲区，至少 4 字节
 * @param[in] pos FAT 区域内的字节偏移
 *
 * @return 实际拷贝的字节数（2 或 4）；越界、装入失败或类型未知返回 0
 *
 * @details 本函数不自行加锁，调用者必须持有 fat_cache_lock。
 */
static uint32_t __fatfs_control_read_fat_cache(fatfs_control_t *ctrl, uint8_t *buf, uint32_t pos)
{
    int      rc, index;
    uint32_t ret, sect_num, sect_off;

    if ((ctrl->sectors_per_fat * ctrl->bytes_per_sector) <= pos) {
        return 0;
    }

    sect_num = udiv32(pos, ctrl->bytes_per_sector);
    sect_off = pos - (sect_num * ctrl->bytes_per_sector);

    rc       = __fatfs_control_load_fat_cache(ctrl, sect_num);

    if (rc) {
        return 0;
    }

    index = __fatfs_control_find_fat_cache(ctrl, sect_num);

    if (index < 0) {
        return 0;
    }

    index = (index * ctrl->bytes_per_sector) + sect_off;

    switch (ctrl->type) {
        case FAT_TYPE_12:
        case FAT_TYPE_16:
            ret    = 2;
            buf[0] = ctrl->fat_cache_buf[index + 0];
            buf[1] = ctrl->fat_cache_buf[index + 1];
            break;

        case FAT_TYPE_32:
            ret    = 4;
            buf[0] = ctrl->fat_cache_buf[index + 0];
            buf[1] = ctrl->fat_cache_buf[index + 1];
            buf[2] = ctrl->fat_cache_buf[index + 2];
            buf[3] = ctrl->fat_cache_buf[index + 3];
            break;

        default:
            ret = 0;
            break;
    };

    return ret;
}

/**
 * @brief 把表项写回 FAT 缓存并标记脏
 *
 * @details 偏移换算与边界判断同 __fatfs_control_read_fat_cache()。保证目标
 *          扇区已装入缓存后，按 FAT 类型把 buf 中的 2 字节（FAT12/FAT16）
 *          或 4 字节（FAT32）写到槽内对应偏移，并把该槽标记为脏；真正写回
 *          设备由 __fatfs_control_flush_fat_cache() 完成。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] buf 待写入的表项数据
 * @param[in] pos FAT 区域内的字节偏移
 *
 * @return 实际写入缓存的字节数（2 或 4）；越界、装入失败或类型未知返回 0
 *
 * @details 本函数不自行加锁，调用者必须持有 fat_cache_lock。
 */
static uint32_t __fatfs_control_write_fat_cache(fatfs_control_t *ctrl, uint8_t *buf, uint32_t pos)
{
    int      rc, index, cache_buf_index;
    uint32_t ret, sect_num, sect_off;

    if ((ctrl->sectors_per_fat * ctrl->bytes_per_sector) <= pos) {
        return 0;
    }

    sect_num = udiv32(pos, ctrl->bytes_per_sector);
    sect_off = pos - (sect_num * ctrl->bytes_per_sector);

    rc       = __fatfs_control_load_fat_cache(ctrl, sect_num);

    if (rc) {
        return 0;
    }

    index = __fatfs_control_find_fat_cache(ctrl, sect_num);

    if (index < 0) {
        return 0;
    }

    cache_buf_index = (index * ctrl->bytes_per_sector) + sect_off;

    switch (ctrl->type) {
        case FAT_TYPE_12:
        case FAT_TYPE_16:
            ret                                      = 2;
            ctrl->fat_cache_buf[cache_buf_index + 0] = buf[0];
            ctrl->fat_cache_buf[cache_buf_index + 1] = buf[1];
            break;

        case FAT_TYPE_32:
            ret                                      = 4;
            ctrl->fat_cache_buf[cache_buf_index + 0] = buf[0];
            ctrl->fat_cache_buf[cache_buf_index + 1] = buf[1];
            ctrl->fat_cache_buf[cache_buf_index + 2] = buf[2];
            ctrl->fat_cache_buf[cache_buf_index + 3] = buf[3];
            break;

        default:
            ret = 0;
            break;
    };

    ctrl->fat_cache_dirty[index] = TRUE;

    return ret;
}

/**
 * @brief 返回当前 FAT 类型的第一个有效数据簇号
 *
 * @details FAT12/FAT16/FAT32 的保留簇 0 与 1 不可用于数据，因此有效簇从
 *          各自的 RESERVED1_CLUSTER + 1 开始，本实现三种类型均得到 2。
 *
 * @param[in] ctrl FAT 控制结构
 *
 * @return 第一个有效簇号；类型未知返回 0
 */
static uint32_t __fatfs_control_first_valid_cluster(fatfs_control_t *ctrl)
{
    switch (ctrl->type) {
        case FAT_TYPE_12:
            return FAT12_RESERVED1_CLUSTER + 1;
            break;

        case FAT_TYPE_16:
            return FAT16_RESERVED1_CLUSTER + 1;
            break;

        case FAT_TYPE_32:
            return FAT32_RESERVED1_CLUSTER + 1;
            break;
        default:
            break;
    };

    return 0x0;
}

/**
 * @brief 返回当前 FAT 类型的最后一个有效数据簇号
 *
 * @details FAT12/FAT16/FAT32 分别以 RESERVED2_CLUSTER - 1 为上界，即在
 *          坏簇与结束标记等保留值之前。
 *
 * @param[in] ctrl FAT 控制结构
 *
 * @return 最后一个有效簇号；类型未知返回 0
 */
static uint32_t __fatfs_control_last_valid_cluster(fatfs_control_t *ctrl)
{
    switch (ctrl->type) {
        case FAT_TYPE_12:
            return FAT12_RESERVED2_CLUSTER - 1;
            break;

        case FAT_TYPE_16:
            return FAT16_RESERVED2_CLUSTER - 1;
            break;

        case FAT_TYPE_32:
            return FAT32_RESERVED2_CLUSTER - 1;
            break;
        default:
            break;
    };

    return 0x0;
}

/**
 * @brief 判断簇号是否为有效数据簇
 *
 * @details 按 FAT 类型检查 cl 是否落在
 *          [RESERVED1_CLUSTER + 1, RESERVED2_CLUSTER - 1] 区间内；位于保留
 *          区间、坏簇区或结束标记区的簇号均判为无效。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] cl 待检查的簇号
 *
 * @return 有效返回 TRUE，否则返回 FALSE；类型未知时返回 TRUE
 */
static bool __fatfs_control_valid_cluster(fatfs_control_t *ctrl, uint32_t cl)
{
    switch (ctrl->type) {
        case FAT_TYPE_12:
            if ((cl <= FAT12_RESERVED1_CLUSTER) || (FAT12_RESERVED2_CLUSTER <= cl)) {
                return FALSE;
            }

            break;

        case FAT_TYPE_16:
            if ((cl <= FAT16_RESERVED1_CLUSTER) || (FAT16_RESERVED2_CLUSTER <= cl)) {
                return FALSE;
            }

            break;

        case FAT_TYPE_32:
            if ((cl <= FAT32_RESERVED1_CLUSTER) || (FAT32_RESERVED2_CLUSTER <= cl)) {
                return FALSE;
            }

            break;
        default:
            break;
    };

    return TRUE;
}

/**
 * @brief 读取簇链中下一个簇号
 *
 * @details 先校验 clust 有效，再按类型计算该簇 FAT 表项的字节偏移：
 *          FAT12 为 clust * 12 / 8（奇数簇为 (clust - 1) * 12 / 8 + 1），
 *          FAT16 为 clust * 2，FAT32 为 clust * 4；通过
 *          __fatfs_control_read_fat_cache() 读出 2 或 4 字节后按小端拼成
 *          fat_entry。FAT12 奇数簇右移 4 位取出高 12 位，偶数簇与 0xFFF
 *          相与取出低 12 位。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 当前簇号
 * @param[out] next 返回下一簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK；簇号无效返回 VMM_ERR_INVALID；类型未知返回
 *         VMM_ERR_NOENT；读取长度不足返回 VMM_ERR_IO
 */
static int __fatfs_control_get_next_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t *next)
{
    uint8_t  fat_entry_b[4];
    uint32_t fat_entry, fat_off, fat_len, len;

    if (!__fatfs_control_valid_cluster(ctrl, clust)) {
        return VMM_ERR_INVALID;
    }

    switch (ctrl->type) {
        case FAT_TYPE_12:
            if (clust % 2) {
                fat_off = (clust - 1) * 12 / 8 + 1;
            } else {
                fat_off = clust * 12 / 8;
            }

            fat_len = 2;
            break;

        case FAT_TYPE_16:
            fat_off = clust * 2;
            fat_len = 2;
            break;

        case FAT_TYPE_32:
            fat_off = clust * 4;
            fat_len = 4;
            break;

        default:
            return VMM_ERR_NOENT;
    };

    len = __fatfs_control_read_fat_cache(ctrl, &fat_entry_b[0], fat_off);

    if (len != fat_len) {
        return VMM_ERR_IO;
    }

    if (fat_len == 2) {
        fat_entry = ((uint32_t)fat_entry_b[1] << 8) | ((uint32_t)fat_entry_b[0]);
    } else {
        fat_entry =
            ((uint32_t)fat_entry_b[3] << 24) | ((uint32_t)fat_entry_b[2] << 16) | ((uint32_t)fat_entry_b[1] << 8) | ((uint32_t)fat_entry_b[0]);
    }

    if (ctrl->type == FAT_TYPE_12) {
        if (clust % 2) {
            fat_entry >>= 4;
        } else {
            fat_entry &= 0xFFF;
        }
    }

    if (next) {
        *next = fat_entry;
    }

    return VMM_OK;
}

/**
 * @brief 设置簇链中下一个簇号
 *
 * @details 校验 clust 后按类型计算 FAT 表项偏移并写缓存。FAT12 因为表项
 *          只占 12 位，先读出包含该表项的 16 位字，保留属于相邻表项的低
 *          4 位（奇数簇）或清零低 12 位（偶数簇），再并入 next 的低 12 位，
 *          最后拆回两个字节；FAT16/FAT32 直接写入 next 的低 16/32 位。
 *          写入后相应缓存槽被标记为脏。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 当前簇号
 * @param[in] next 下一簇号，0 表示空闲，LAST_CLUSTER 表示链尾
 *
 * @return 成功返回 VMM_OK；簇号无效返回 VMM_ERR_INVALID；类型未知返回
 *         VMM_ERR_NOENT；读写长度不足返回 VMM_ERR_IO
 */
static int __fatfs_control_set_next_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t next)
{
    uint8_t  fat_entry_b[4];
    uint32_t fat_entry, fat_off, fat_len, len;

    if (!__fatfs_control_valid_cluster(ctrl, clust)) {
        return VMM_ERR_INVALID;
    }

    switch (ctrl->type) {
        case FAT_TYPE_12:
            if (clust % 2) {
                fat_off = (clust - 1) * 12 / 8 + 1;
            } else {
                fat_off = clust * 12 / 8;
            }

            fat_len = 2;
            len     = __fatfs_control_read_fat_cache(ctrl, &fat_entry_b[0], fat_off);

            if (len != fat_len) {
                return VMM_ERR_IO;
            }

            fat_entry = ((uint32_t)fat_entry_b[1] << 8) | fat_entry_b[0];

            if (clust % 2) {
                fat_entry &= ~0xFFF0;
                fat_entry |= (next & 0xFFF) << 4;
            } else {
                fat_entry &= ~0xFFF;
                fat_entry |= (next & 0xFFF);
            }

            fat_entry_b[1] = (fat_entry >> 8) & 0xFF;
            fat_entry_b[0] = (fat_entry) & 0xFF;
            break;

        case FAT_TYPE_16:
            fat_off        = clust * 2;
            fat_len        = 2;
            fat_entry      = next & 0xFFFF;
            fat_entry_b[1] = (fat_entry >> 8) & 0xFF;
            fat_entry_b[0] = (fat_entry) & 0xFF;
            break;

        case FAT_TYPE_32:
            fat_off        = clust * 4;
            fat_len        = 4;
            fat_entry      = next & 0xFFFFFFFF;
            fat_entry_b[3] = (fat_entry >> 24) & 0xFF;
            fat_entry_b[2] = (fat_entry >> 16) & 0xFF;
            fat_entry_b[1] = (fat_entry >> 8) & 0xFF;
            fat_entry_b[0] = (fat_entry) & 0xFF;
            break;

        default:
            return VMM_ERR_NOENT;
    };

    len = __fatfs_control_write_fat_cache(ctrl, &fat_entry_b[0], fat_off);

    if (len != fat_len) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 把指定簇标记为簇链结尾
 *
 * @details 校验簇号后，按 FAT 类型调用 __fatfs_control_set_next_cluster()
 *          写入对应的结束标记 FAT12_LAST_CLUSTER、FAT16_LAST_CLUSTER 或
 *          FAT32_LAST_CLUSTER。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 需要标记为结尾的簇号
 *
 * @return 成功返回 VMM_OK；簇号或类型无效返回 VMM_ERR_INVALID；其余为
 *         写缓存时的错误码
 */
static int __fatfs_control_set_last_cluster(fatfs_control_t *ctrl, uint32_t clust)
{
    int rc;

    if (!__fatfs_control_valid_cluster(ctrl, clust)) {
        return VMM_ERR_INVALID;
    }

    switch (ctrl->type) {
        case FAT_TYPE_12:
            rc = __fatfs_control_set_next_cluster(ctrl, clust, FAT12_LAST_CLUSTER);
            break;

        case FAT_TYPE_16:
            rc = __fatfs_control_set_next_cluster(ctrl, clust, FAT16_LAST_CLUSTER);
            break;

        case FAT_TYPE_32:
            rc = __fatfs_control_set_next_cluster(ctrl, clust, FAT32_LAST_CLUSTER);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief 沿簇链前进 pos 步，求第 pos 个后继簇
 *
 * @details 先把 *next 初始化为起始簇 clust，然后循环 pos 次，每次调用
 *          __fatfs_control_get_next_cluster() 前进一个簇并更新 *next。
 *          每一步结束后都校验新簇号有效性，遇到空闲簇、坏簇或结束标记
 *          即返回错误。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 起始簇号
 * @param[in] pos 需要前进的簇数
 * @param[out] next 返回目标簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK；起始或中途簇号无效返回 VMM_ERR_INVALID；其余
 *         为读取 FAT 表项的错误码
 */
static int __fatfs_control_nth_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t pos, uint32_t *next)
{
    int      rc;
    uint32_t i;

    if (next) {
        *next = clust;
    }

    if (!__fatfs_control_valid_cluster(ctrl, clust)) {
        return VMM_ERR_INVALID;
    }

    for (i = 0; i < pos; i++) {
        rc = __fatfs_control_get_next_cluster(ctrl, clust, &clust);

        if (rc) {
            return rc;
        }

        if (next) {
            *next = clust;
        }

        if (!__fatfs_control_valid_cluster(ctrl, clust)) {
            return VMM_ERR_INVALID;
        }
    }

    return VMM_OK;
}

/**
 * @brief 为文件分配首个数据簇
 *
 * @details 从 first_valid_cluster 到 last_valid_cluster 线性扫描，读取每个
 *          簇的 FAT 表项，找到值为 0（空闲）的簇后调用
 *          __fatfs_control_set_last_cluster() 把它标记为链尾。本实现不维护
 *          空闲簇计数，每次分配都遍历 FAT 查找。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[out] newclust 返回分配到的簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK；没有空闲簇返回 VMM_ERR_NOTAVAIL；其余为读取或
 *         写入 FAT 表项的错误码
 */
static int __fatfs_control_alloc_first_cluster(fatfs_control_t *ctrl, uint32_t *newclust)
{
    int      rc;
    bool     found;
    uint32_t current, next, first, last;

    found = FALSE;
    first = __fatfs_control_first_valid_cluster(ctrl);
    last  = __fatfs_control_last_valid_cluster(ctrl);

    for (current = first; current <= last; current++) {
        rc = __fatfs_control_get_next_cluster(ctrl, current, &next);

        if (rc) {
            return rc;
        }

        if (next == 0x0) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        return VMM_ERR_NOTAVAIL;
    }

    rc = __fatfs_control_set_last_cluster(ctrl, current);

    if (rc) {
        return rc;
    }

    if (newclust) {
        *newclust = current;
    }

    return VMM_OK;
}

/**
 * @brief 在指定簇所处的簇链末尾追加一个空闲簇
 *
 * @details 先校验 clust，然后沿簇链走到最后一个有效簇（其后继不再是有效
 *          簇）。接着从 clust + 1 开始循环扫描（越过 last 后回绕到 first），
 *          直到回到 clust 为止，寻找 FAT 表项为 0 的空闲簇；找到后把它标记
 *          为链尾，并把原链尾的后继指向它。本实现同样不维护空闲簇计数。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 簇链中任意有效簇
 * @param[out] newclust 返回新追加的簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK；起始簇号无效返回 VMM_ERR_INVALID；没有空闲簇
 *         返回 VMM_ERR_NOTAVAIL；其余为读写 FAT 表项的错误码
 *
 * @note 成功路径写入的是 *newclust = clust（原链尾），而不是新分配的
 *       current；调用者 fat_node.c 用该值清零新簇数据区，会误清原链尾簇，
 *       新簇反而未被初始化。属代码现状，本批仅登记不改。
 */
static int __fatfs_control_append_free_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t *newclust)
{
    int      rc;
    bool     found;
    uint32_t current, next, first, last;

    if (!__fatfs_control_valid_cluster(ctrl, clust)) {
        return VMM_ERR_INVALID;
    }

    rc = __fatfs_control_get_next_cluster(ctrl, clust, &next);

    if (rc) {
        return rc;
    }

    while (__fatfs_control_valid_cluster(ctrl, next)) {
        clust = next;

        rc    = __fatfs_control_get_next_cluster(ctrl, clust, &next);

        if (rc) {
            return rc;
        }
    }

    found   = FALSE;
    first   = __fatfs_control_first_valid_cluster(ctrl);
    last    = __fatfs_control_last_valid_cluster(ctrl);
    current = clust + 1;

    for (;;) {
        if (clust == current) {
            break;
        }

        rc = __fatfs_control_get_next_cluster(ctrl, current, &next);

        if (rc) {
            return rc;
        }

        if (next == 0x0) {
            found = TRUE;
            break;
        }

        current++;

        if (current > last) {
            current = first;
        }
    }

    if (!found) {
        return VMM_ERR_NOTAVAIL;
    }

    rc = __fatfs_control_set_last_cluster(ctrl, current);

    if (rc) {
        return rc;
    }

    rc = __fatfs_control_set_next_cluster(ctrl, clust, current);

    if (rc) {
        return rc;
    }

    if (newclust) {
        *newclust = clust;
    }

    return VMM_OK;
}

/**
 * @brief 释放从指定簇开始的整条簇链
 *
 * @details 从 clust 开始沿链前进：先读出后继簇，再把当前簇的 FAT 表项写 0
 *          标记为空闲，随后以保存的后继继续，直到遇到非有效簇（链尾或
 *          空闲）为止。只修改 FAT 表，不清零数据区，也不维护空闲簇计数。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 待释放链的首簇
 *
 * @return 成功返回 VMM_OK；其余为读取或写入 FAT 表项的错误码
 */
static int __fatfs_control_truncate_clusters(fatfs_control_t *ctrl, uint32_t clust)
{
    int      rc;
    uint32_t current, next = clust;

    while (__fatfs_control_valid_cluster(ctrl, next)) {
        current = next;

        rc      = __fatfs_control_get_next_cluster(ctrl, current, &next);

        if (rc) {
            return rc;
        }

        rc = __fatfs_control_set_next_cluster(ctrl, current, 0x0);

        if (rc) {
            return rc;
        }
    }

    return VMM_OK;
}

/**
 * @brief 把 FAT 时间字段打包为时间戳
 *
 * @details FAT 时间中的年份以 1980 为基准，这里加上 1980 后交给
 *          vmm_wall_clock_mktime() 换算为日历时间并截断为 32 位。
 *
 * @param[in] year 相对 1980 的年份偏移
 * @param[in] mon 月份
 * @param[in] day 日
 * @param[in] hour 时
 * @param[in] min 分
 * @param[in] sec 秒
 *
 * @return 打包后的 32 位时间值
 */
uint32_t fatfs_pack_timestamp(uint32_t year, uint32_t mon, uint32_t day, uint32_t hour, uint32_t min, uint32_t sec)
{
    return (uint32_t)vmm_wall_clock_mktime(1980 + year, mon, day, hour, min, sec);
}

/**
 * @brief 获取当前本地时间并转换为 FAT 时间字段
 *
 * @details 通过 vmm_wall_clock_get_local_time() 与 vmm_wall_clock_mkinfo()
 *          取得本地时间，再按 FAT 约定输出：年份减去 1980，其余字段原样
 *          输出。各输出指针均可为 NULL，表示调用者不关心该字段。
 *
 * @param[out] year 返回相对 1980 的年份偏移，可为 NULL
 * @param[out] mon 返回月份，可为 NULL
 * @param[out] day 返回日，可为 NULL
 * @param[out] hour 返回时，可为 NULL
 * @param[out] min 返回分，可为 NULL
 * @param[out] sec 返回秒，可为 NULL
 */
void fatfs_current_timestamp(uint32_t *year, uint32_t *mon, uint32_t *day, uint32_t *hour, uint32_t *min, uint32_t *sec)

{
    vmm_time_value_t tv;
    vmm_time_info_t  ti;

    vmm_wall_clock_get_local_time(&tv);
    vmm_wall_clock_mkinfo(tv.tv_sec, 0, &ti);

    if (year) {
        *year = ti.tm_year + 1900 - 1980;
    }

    if (mon) {
        *mon = ti.tm_month;
    }

    if (day) {
        *day = ti.tm_month_of_day;
    }

    if (hour) {
        *hour = ti.tm_hour;
    }

    if (min) {
        *min = ti.tm_minute;
    }

    if (sec) {
        *sec = ti.tm_second;
    }
}

/**
 * @brief 判断簇号是否有效（对外接口）
 *
 * @details 直接转调内部实现 __fatfs_control_valid_cluster()，不涉及 FAT
 *          缓存，因此无需加锁。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 待检查的簇号
 *
 * @return 有效返回 TRUE，否则返回 FALSE
 */
bool fatfs_control_valid_cluster(fatfs_control_t *ctrl, uint32_t clust)
{
    return __fatfs_control_valid_cluster(ctrl, clust);
}

/**
 * @brief 沿簇链前进 pos 步（对外接口）
 *
 * @details 在 fat_cache_lock 保护下调用 __fatfs_control_nth_cluster()，
 *          保证簇链遍历期间 FAT 缓存不被其他 CPU 修改。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 起始簇号
 * @param[in] pos 需要前进的簇数
 * @param[out] next 返回目标簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK，否则返回内部实现的错误码
 */
int fatfs_control_nth_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t pos, uint32_t *next)
{
    int rc;

    vmm_mutex_lock(&ctrl->fat_cache_lock);
    rc = __fatfs_control_nth_cluster(ctrl, clust, pos, next);
    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    return rc;
}

/**
 * @brief 把簇标记为链尾（对外接口）
 *
 * @details 在 fat_cache_lock 保护下调用 __fatfs_control_set_last_cluster()。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 需要标记的簇号
 *
 * @return 成功返回 VMM_OK，否则返回内部实现的错误码
 */
int fatfs_control_set_last_cluster(fatfs_control_t *ctrl, uint32_t clust)
{
    int rc;

    vmm_mutex_lock(&ctrl->fat_cache_lock);
    rc = __fatfs_control_set_last_cluster(ctrl, clust);
    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    return rc;
}

/**
 * @brief 分配首个数据簇（对外接口）
 *
 * @details 在 fat_cache_lock 保护下调用
 *          __fatfs_control_alloc_first_cluster()。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[out] newclust 返回分配到的簇号，可为 NULL
 *
 * @return 成功返回 VMM_OK，否则返回内部实现的错误码
 */
int fatfs_control_alloc_first_cluster(fatfs_control_t *ctrl, uint32_t *newclust)
{
    int rc;

    vmm_mutex_lock(&ctrl->fat_cache_lock);
    rc = __fatfs_control_alloc_first_cluster(ctrl, newclust);
    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    return rc;
}

/**
 * @brief 在簇链末尾追加空闲簇（对外接口）
 *
 * @details 在 fat_cache_lock 保护下调用
 *          __fatfs_control_append_free_cluster()。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 簇链中任意有效簇
 * @param[out] newclust 返回追加结果，可为 NULL
 *
 * @return 成功返回 VMM_OK，否则返回内部实现的错误码
 */
int fatfs_control_append_free_cluster(fatfs_control_t *ctrl, uint32_t clust, uint32_t *newclust)
{
    int rc;

    vmm_mutex_lock(&ctrl->fat_cache_lock);
    rc = __fatfs_control_append_free_cluster(ctrl, clust, newclust);
    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    return rc;
}

/**
 * @brief 释放整条簇链（对外接口）
 *
 * @details 在 fat_cache_lock 保护下调用 __fatfs_control_truncate_clusters()。
 *
 * @param[in] ctrl FAT 控制结构
 * @param[in] clust 待释放链的首簇
 *
 * @return 成功返回 VMM_OK，否则返回内部实现的错误码
 */
int fatfs_control_truncate_clusters(fatfs_control_t *ctrl, uint32_t clust)
{
    int rc;

    vmm_mutex_lock(&ctrl->fat_cache_lock);
    rc = __fatfs_control_truncate_clusters(ctrl, clust);
    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    return rc;
}

/**
 * @brief 同步 FAT 缓存与块设备缓存
 *
 * @details 分两个阶段：先在 fat_cache_lock 保护下遍历全部
 *          FAT_TABLE_CACHE_SIZE 个缓存槽，对每个槽调用
 *          __fatfs_control_flush_fat_cache() 写回脏扇区；释放锁后再调用
 *          vmm_block_device_flush_cache() 刷新块设备请求队列。
 *
 * @param[in] ctrl FAT 控制结构
 *
 * @return 全部写回并刷新成功返回 VMM_OK；任一缓存槽写回失败或块设备刷新
 *         失败返回对应错误码
 */
int fatfs_control_sync(fatfs_control_t *ctrl)
{
    int rc, index;

    /* Flush entire FAT sector cache */
    vmm_mutex_lock(&ctrl->fat_cache_lock);

    for (index = 0; index < FAT_TABLE_CACHE_SIZE; index++) {
        rc = __fatfs_control_flush_fat_cache(ctrl, index);

        if (rc) {
            vmm_mutex_unlock(&ctrl->fat_cache_lock);
            return rc;
        }
    }

    vmm_mutex_unlock(&ctrl->fat_cache_lock);

    /* Flush cached data in device request queue */
    rc = vmm_block_device_flush_cache(ctrl->block_device);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 初始化 FAT 控制结构
 *
 * @details 从设备字节偏移 FAT_BOOTSECTOR_OFFSET（0）读取引导扇区，解析
 *          bytes_per_sector、sectors_per_cluster、number_of_fat、
 *          total_sectors（先取 16 位字段，为 0 再取 32 位字段）等参数；
 *          计算 FAT 区起始扇区 first_fat_sector、FAT 区扇区数、根目录区
 *          扇区数（根目录项数 * 32 向上取整到扇区）、数据区起始扇区与数据
 *          簇数。按数据簇数阈值 4085 与 65525 判定 FAT12/FAT16/FAT32，并用
 *          引导扇区中的文件系统类型字符串校验。FAT32 会重新计算
 *          sectors_per_fat、根目录簇等派生信息。最后初始化 fat_cache_lock，
 *          清空脏标志，把缓存槽扇区号初始化为 0 到
 *          FAT_TABLE_CACHE_SIZE - 1，分配缓存缓冲区并从第一份 FAT 起始
 *          偏移连续预读 FAT_TABLE_CACHE_SIZE 个扇区。
 *
 * @param[in,out] ctrl 待初始化的控制结构
 * @param[in] block_device 底层块设备
 *
 * @return 成功返回 VMM_OK；引导扇区读取不完整或缓存预读失败返回
 *         VMM_ERR_IO；扇区大小或每簇扇区数为 0、FAT 类型字符串不符或类型
 *         未知返回 VMM_ERR_NOSYS；缓存缓冲区分配失败返回 VMM_ERR_NOMEM
 */
int fatfs_control_init(fatfs_control_t *ctrl, vmm_block_device_t *block_device)
{
    uint32_t           i;
    uint64_t           rlen;
    fat_boot_sector_t *bsec = &ctrl->bsec;

    /* Read boot sector from block device */
    rlen                    = vmm_block_device_read(block_device, (uint8_t *)bsec, FAT_BOOTSECTOR_OFFSET, sizeof(fat_boot_sector_t));

    if (rlen != sizeof(fat_boot_sector_t)) {
        return VMM_ERR_IO;
    }

    /* Save underlying block device pointer */
    ctrl->block_device        = block_device;

    /* Get bytes_per_sector and sector_per_cluster */
    ctrl->bytes_per_sector    = __le16(bsec->bytes_per_sector);
    ctrl->sectors_per_cluster = bsec->sectors_per_cluster;

    /* Sanity check bytes_per_sector and sector_per_cluster */
    if (!ctrl->bytes_per_sector || !ctrl->sectors_per_cluster) {
        return VMM_ERR_NOSYS;
    }

    /* Frequently required info */
    ctrl->number_of_fat     = bsec->number_of_fat;
    ctrl->bytes_per_cluster = ctrl->sectors_per_cluster * ctrl->bytes_per_sector;
    ctrl->total_sectors     = __le16(bsec->total_sectors_16);

    if (!ctrl->total_sectors) {
        ctrl->total_sectors = __le32(bsec->total_sectors_32);
    }

    /* Calculate derived info assuming FAT12/FAT16 */
    ctrl->first_fat_sector   = __le16(bsec->reserved_sector_count);
    ctrl->sectors_per_fat    = __le16(bsec->sectors_per_fat);
    ctrl->fat_sectors        = ctrl->number_of_fat * ctrl->sectors_per_fat;

    ctrl->first_root_sector  = ctrl->first_fat_sector + ctrl->fat_sectors;
    ctrl->root_sectors       = (__le16(bsec->root_entry_count) * 32) + (ctrl->bytes_per_sector - 1);
    ctrl->root_sectors       = udiv32(ctrl->root_sectors, ctrl->bytes_per_sector);
    ctrl->first_root_cluster = 0;

    ctrl->first_data_sector  = ctrl->first_root_sector + ctrl->root_sectors;
    ctrl->data_sectors       = ctrl->total_sectors - ctrl->first_data_sector;
    ctrl->data_clusters      = udiv32(ctrl->data_sectors, ctrl->sectors_per_cluster);

    /* Determine FAT type */
    if (ctrl->data_clusters < 4085) {
        ctrl->type = FAT_TYPE_12;
    } else if (ctrl->data_clusters < 65525) {
        ctrl->type = FAT_TYPE_16;
    } else {
        ctrl->type = FAT_TYPE_32;
    }

    /* FAT type sanity check */
    switch (ctrl->type) {
        case FAT_TYPE_12:
            if (memcmp(bsec->ext.e16.fs_type, "FAT12", 5)) {
                return VMM_ERR_NOSYS;
            }

            break;

        case FAT_TYPE_16:
            if (memcmp(bsec->ext.e16.fs_type, "FAT16", 5)) {
                return VMM_ERR_NOSYS;
            }

            break;

        case FAT_TYPE_32:
            if (memcmp(bsec->ext.e32.fs_type, "FAT32", 5)) {
                return VMM_ERR_NOSYS;
            }

            break;

        default:
            return VMM_ERR_NOSYS;
    }

    /* For FAT32, recompute derived info */
    if (ctrl->type == FAT_TYPE_32) {
        ctrl->first_fat_sector   = __le16(bsec->reserved_sector_count);
        ctrl->sectors_per_fat    = __le32(bsec->ext.e32.sectors_per_fat);
        ctrl->fat_sectors        = ctrl->number_of_fat * ctrl->sectors_per_fat;

        ctrl->first_root_sector  = 0;
        ctrl->root_sectors       = 0;
        ctrl->first_root_cluster = __le32(bsec->ext.e32.root_directory_cluster);

        ctrl->first_data_sector  = ctrl->first_fat_sector + ctrl->fat_sectors;
        ctrl->data_sectors       = ctrl->total_sectors - ctrl->first_data_sector;
        ctrl->data_clusters      = udiv32(ctrl->data_sectors, ctrl->sectors_per_cluster);
    }

    /* Initialize fat cache */
    INIT_MUTEX(&ctrl->fat_cache_lock);
    ctrl->fat_cache_victim = 0;

    for (i = 0; i < FAT_TABLE_CACHE_SIZE; i++) {
        ctrl->fat_cache_dirty[i] = FALSE;
        ctrl->fat_cache_num[i]   = i;
    }

    ctrl->fat_cache_buf = vmm_zalloc(FAT_TABLE_CACHE_SIZE * ctrl->bytes_per_sector);

    if (!ctrl->fat_cache_buf) {
        return VMM_ERR_NOMEM;
    }

    /* Load fat cache */
    rlen = vmm_block_device_read(
        ctrl->block_device, ctrl->fat_cache_buf, ctrl->first_fat_sector * ctrl->bytes_per_sector, FAT_TABLE_CACHE_SIZE * ctrl->bytes_per_sector);

    if (rlen != (FAT_TABLE_CACHE_SIZE * ctrl->bytes_per_sector)) {
        vmm_free(ctrl->fat_cache_buf);
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 释放 FAT 控制结构占用的缓存
 *
 * @details 只释放 fat_cache_buf，不写回脏缓存槽，也不释放 ctrl 本身。
 *
 * @param[in] ctrl FAT 控制结构
 *
 * @return 始终返回 VMM_OK
 *
 * @note 若调用前未执行 fatfs_control_sync()，缓存中的脏 FAT 扇区会被直接
 *       丢弃。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int fatfs_control_exit(fatfs_control_t *ctrl)
{
    vmm_free(ctrl->fat_cache_buf);

    return VMM_OK;
}
