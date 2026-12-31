/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file fw_cfg.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief 固件配置（fw_cfg）模拟器接口定义
 *
 * @details 定义 fw_cfg 条目的 key 编号、读/写通道与架构位掩码、文件目录表
 *          结构，以及向客户机登记各类配置条目（字节块、字符串、16/32/64
 *          位数值、带回调条目与文件条目）的导出接口。
 *
 * This file has been largely adapted from qemu/include/hw/nvram/fw_cfg.h
 * Name of original author isn't mentioned but probably its the same
 * Author who wrote qemu/hw/nvram/fw_cfg.c
 */

#ifndef FW_CFG_H
#define FW_CFG_H

#include <vmm_types.h>

/**
 * @name 传统（legacy）fw_cfg 条目编号
 * @{
 */
#define FW_CFG_SIGNATURE      0x00 /**< 签名字段，固件据此识别 fw_cfg 存在 */
#define FW_CFG_ID             0x01 /**< 接口能力 ID */
#define FW_CFG_UUID           0x02 /**< 系统 UUID */
#define FW_CFG_RAM_SIZE       0x03 /**< 游客内存大小 */
#define FW_CFG_NOGRAPHIC      0x04 /**< 是否禁用图形 */
#define FW_CFG_NB_CPUS        0x05 /**< 已分配 vCPU 数量 */
#define FW_CFG_MACHINE_ID     0x06 /**< 机器类型编号 */
#define FW_CFG_KERNEL_ADDR    0x07 /**< 内核加载地址 */
#define FW_CFG_KERNEL_SIZE    0x08 /**< 内核镜像大小 */
#define FW_CFG_KERNEL_CMDLINE 0x09 /**< 内核命令行 */
#define FW_CFG_INITRD_ADDR    0x0a /**< initrd 加载地址 */
#define FW_CFG_INITRD_SIZE    0x0b /**< initrd 大小 */
#define FW_CFG_BOOT_DEVICE    0x0c /**< 引导设备 */
#define FW_CFG_NUMA           0x0d /**< NUMA 拓扑信息 */
#define FW_CFG_BOOT_MENU      0x0e /**< 引导菜单延时 */
#define FW_CFG_MAX_CPUS       0x0f /**< 支持的最大 vCPU 数 */
#define FW_CFG_KERNEL_ENTRY   0x10 /**< 内核入口地址 */
#define FW_CFG_KERNEL_DATA    0x11 /**< 内核镜像数据 */
#define FW_CFG_INITRD_DATA    0x12 /**< initrd 数据 */
#define FW_CFG_CMDLINE_ADDR   0x13 /**< 命令行存放地址 */
#define FW_CFG_CMDLINE_SIZE   0x14 /**< 命令行长度 */
#define FW_CFG_CMDLINE_DATA   0x15 /**< 命令行内容 */
#define FW_CFG_SETUP_ADDR     0x16 /**< Linux 16 位 setup 段加载地址 */
#define FW_CFG_SETUP_SIZE     0x17 /**< setup 段大小 */
#define FW_CFG_SETUP_DATA     0x18 /**< setup 段内容 */
#define FW_CFG_FILE_DIR       0x19 /**< 文件目录表 */
/** @} */

/**
 * @name 文件条目槽位与 key 修饰位
 * @{
 */
#define FW_CFG_FILE_FIRST     0x20 /**< 文件条目起始编号 */
#define FW_CFG_FILE_SLOTS     0x10 /**< 可用于文件的条目数量 */
#define FW_CFG_MAX_ENTRY      (FW_CFG_FILE_FIRST + FW_CFG_FILE_SLOTS) /**< 条目编号上界 */

#define FW_CFG_WRITE_CHANNEL  0x4000 /**< key 中的写通道标志位 */
#define FW_CFG_ARCH_LOCAL     0x8000 /**< key 中的架构私有条目标志位 */
#define FW_CFG_ENTRY_MASK     ~(FW_CFG_WRITE_CHANNEL | FW_CFG_ARCH_LOCAL) /**< 剥离修饰位后的条目索引掩码 */

#define FW_CFG_INVALID        0xffff /**< 表示当前未选中任何条目 */

#define FW_CFG_MAX_FILE_PATH  56 /**< 文件名缓冲区长度（含结尾 '\0'） */
/** @} */

/**
 * @brief          fw_cfg 文件目录中的一项
 *
 * @details        汇总在 fw_cfg_files 的柔性数组中，供固件按 select 读取文件。
 */
typedef struct fw_cfg_file {
    uint32_t size;   /* file size */ /**< 文件数据长度（字节） */
    uint16_t select; /* write this to 0x510 to read it */ /**< 读取该文件时应写入选择口的条目编号 */
    uint16_t reserved; /**< 保留字段，恒为 0 */
    char     name[FW_CFG_MAX_FILE_PATH]; /**< 文件名，以 '\0' 结尾 */
} fw_cfg_file_t;

/**
 * @brief          fw_cfg 文件目录表
 *
 * @details        本身也作为一个条目（FW_CFG_FILE_DIR）暴露给固件读取。
 */
typedef struct fw_cfg_files {
    uint32_t      count; /**< 目录中的文件条目数量 */
    fw_cfg_file_t f[]; /**< 柔性数组：各文件条目 */
} fw_cfg_files_t;

/** @brief 写通道数据写满时触发的回调类型 */
typedef void (*FWCfgCallback)(void *opaque, uint8_t *data);

/** @brief 条目被选中或偏移变化时的读回调类型 */
typedef void (*FWCfgReadCallback)(void *opaque, uint32_t offset);

/* Forward declarations */
/** @brief fw_cfg 模拟器状态（前向声明，定义在 fw_cfg.c 内） */
struct fw_cfg_state;
typedef struct fw_cfg_state fw_cfg_state_t;

/**
 * @brief          以原始字节登记一个只读条目
 *
 */
int fw_cfg_add_bytes(fw_cfg_state_t *s, uint16_t key, void *data, size_t len);

/**
 * @brief          以字符串形式登记条目（含结尾 '\0'）
 *
 *
 */
int fw_cfg_add_string(fw_cfg_state_t *s, uint16_t key, const char *value);

/**
 * @brief          以 16 位小端数值登记条目
 *
 */
int fw_cfg_add_i16(fw_cfg_state_t *s, uint16_t key, uint16_t value);

/**
 * @brief          以 32 位小端数值登记条目
 *
 *
 */
int fw_cfg_add_i32(fw_cfg_state_t *s, uint16_t key, uint32_t value);

/**
 * @brief          以 64 位小端数值登记条目
 *
 */
int fw_cfg_add_i64(fw_cfg_state_t *s, uint16_t key, uint64_t value);

/**
 * @brief          登记一个写通道条目并安装写满回调
 *
 *
 */
int fw_cfg_add_callback(fw_cfg_state_t *s, uint16_t key, FWCfgCallback callback, void *callback_opaque, void *data, size_t len);

/**
 * @brief          以文件形式登记一个只读条目并更新文件目录表
 *
 */
int fw_cfg_add_file(fw_cfg_state_t *s, const char *filename, void *data, size_t len);

/**
 * @brief          以文件形式登记条目并安装读回调
 *
 *
 */
int fw_cfg_add_file_callback(fw_cfg_state_t *s, const char *filename, FWCfgReadCallback callback, void *callback_opaque, void *data, size_t len);
#endif
