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
 * @file vmm_virtio_block.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 块设备协议定义
 *
 * @details 定义块设备特性位、配置空间、请求头、命令类型、丢弃/写零
 *          请求结构和状态码，布局与 VirtIO 规范及 Linux uapi 一致。
 *
 * This header has been derived from linux kernel source:
 * <linux_source>/include/uapi/linux/virtio_block.h
 *
 * The original header is BSD licensed.
 */

/* This header is BSD licensed so anyone can use the definitions to implement
 * compatible drivers/servers.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of IBM nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL IBM OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#ifndef __VMM_VIRTIO_BLK_H__
#define __VMM_VIRTIO_BLK_H__

#include <vmm_types.h>

/** @name 块设备特性位
 * @{
 */
#define VMM_VIRTIO_BLK_F_SIZE_MAX     1  /**< 设备通过 config.size_max 报告单段最大字节数 */
#define VMM_VIRTIO_BLK_F_SEG_MAX      2  /**< 设备通过 config.seg_max 报告单请求最大段数 */
#define VMM_VIRTIO_BLK_F_GEOMETRY     4  /**< config.geometry 提供传统磁盘几何信息 */
#define VMM_VIRTIO_BLK_F_RO           5  /**< 磁盘只读 */
#define VMM_VIRTIO_BLK_F_BLK_SIZE     6  /**< config.block_size 提供逻辑块大小（字节） */
#define VMM_VIRTIO_BLK_F_TOPOLOGY     10 /**< config 提供物理块指数、对齐等拓扑信息 */
#define VMM_VIRTIO_BLK_F_MQ           12 /**< 支持多个 virtqueue，config.num_queues 给出队列数 */
#define VMM_VIRTIO_BLK_F_DISCARD      13 /**< 支持 DISCARD 命令及对应的 config 参数 */
#define VMM_VIRTIO_BLK_F_WRITE_ZEROES 14 /**< 支持 WRITE ZEROES 命令及对应的 config 参数 */
/** @} */

/** @name 传统兼容与缓存控制特性位
 *
 * 这些宏与 Linux uapi 一样放在 VMM_VIRTIO_BLK_NO_LEGACY 条件编译块内，
 * 但其中只有 BARRIER 和 SCSI 是仅遗留接口支持的传统特性；
 * FLUSH 与 CONFIG_WCE 仍是现行特性（Xvisor 模拟器实现了 FLUSH）。
 * @{
 */
#ifndef VMM_VIRTIO_BLK_NO_LEGACY
#define VMM_VIRTIO_BLK_F_BARRIER    0  /**< 传统特性：主机支持屏障操作（仅遗留接口） */
#define VMM_VIRTIO_BLK_F_SCSI       7  /**< 传统特性：支持 SCSI 命令透传（仅遗留接口） */
#define VMM_VIRTIO_BLK_F_FLUSH      9  /**< 支持 FLUSH 缓存刷新命令 */
#define VMM_VIRTIO_BLK_F_CONFIG_WCE 11 /**< config.wce 可写，用于控制写回缓存模式 */
/** @brief VMM_VIRTIO_BLK_F_FLUSH 的旧名称（已废弃） */
#define VMM_VIRTIO_BLK_F_WCE        VMM_VIRTIO_BLK_F_FLUSH
#endif                                /* !VMM_VIRTIO_BLK_NO_LEGACY */
/** @} */

/** @brief GET_ID 命令返回的设备标识字符串字节数上限 */
#define VMM_VIRTIO_BLK_ID_BYTES 20

/**
 * @brief VirtIO 块设备配置空间
 *
 * @details capacity 始终有效，其余字段仅在对应特性协商后有效；
 *          结构按 1 字节对齐打包。
 */
struct vmm_virtio_block_config {
    uint64_t capacity; /**< 设备容量，单位 512 字节扇区 */
    uint32_t size_max; /**< 单段最大字节数（仅当 F_SIZE_MAX 协商） */
    uint32_t seg_max; /**< 单请求最大段数（仅当 F_SEG_MAX 协商） */

    /**
     * @brief VirtIO 块设备几何信息
     */
    struct vmm_virtio_block_geometry {
        uint16_t cylinders; /**< 柱面数 */
        uint8_t  heads;     /**< 磁头数 */
        uint8_t  sectors;   /**< 每磁道扇区数 */
    } geometry;             /**< 几何参数（仅当 F_GEOMETRY 协商） */

    uint32_t block_size; /**< 逻辑块大小（字节，仅当 F_BLK_SIZE 协商） */

    uint8_t  physical_block_exp; /**< 每个逻辑块对应的物理块数的 2 为底指数（TOPOLOGY） */
    uint8_t  alignment_offset; /**< 分区对齐偏移，单位逻辑块（TOPOLOGY） */
    uint16_t min_io_size; /**< 无性能损失的最小 I/O 大小，单位逻辑块（TOPOLOGY） */
    uint32_t opt_io_size; /**< 建议的持续 I/O 大小，单位逻辑块（TOPOLOGY） */

    uint8_t wce;    /**< 写缓存模式：0 为 writethrough，1 为 writeback（F_CONFIG_WCE） */
    uint8_t unused; /**< 填充字节 */

    uint16_t num_queues; /**< 队列数（仅当 F_MQ 协商） */

    uint32_t max_discard_sectors; /**< 单个 discard 段的最大扇区数（512 字节扇区） */
    uint32_t max_discard_seg; /**< 单个 DISCARD 命令的最大段数 */
    uint32_t discard_sector_alignment; /**< DISCARD 请求必须按该扇区数对齐 */

    uint32_t max_write_zeroes_sectors; /**< 单个 write zeroes 段的最大扇区数（512 字节扇区） */
    uint32_t max_write_zeroes_seg; /**< 单个 WRITE ZEROES 命令的最大段数 */
    uint8_t  write_zeroes_may_unmap; /**< 置位表示设备支持在 WRITE ZEROES 中使用 UNMAP 标志释放扇区 */

    uint8_t unused1[3]; /**< 尾部填充 */
} __attribute__((packed));

/**
 * @name 块设备命令类型
 *
 * 命令类型字段中既有表示传输方向的取值，也有独立的命令值和可组合标志：
 * VMM_VIRTIO_BLK_T_OUT 可与 VMM_VIRTIO_BLK_T_SCSI_CMD 或
 * VMM_VIRTIO_BLK_T_BARRIER 组合；VMM_VIRTIO_BLK_T_FLUSH 是独立命令，
 * 不能与其他标志组合。
 * @{
 */
/* 以下两个命令值用于定义传输方向。 */
#define VMM_VIRTIO_BLK_T_IN           0  /**< 从设备读取数据（设备写入客户机缓冲区） */
#define VMM_VIRTIO_BLK_T_OUT          1  /**< 向设备写入数据 */

/* 该位表示 SCSI 命令，而非实际的读或写。 */
#define VMM_VIRTIO_BLK_T_SCSI_CMD     2  /**< 与 T_OUT 组合时表示 SCSI 命令透传 */

/* 缓存刷新命令 */
#define VMM_VIRTIO_BLK_T_FLUSH        4  /**< 刷新设备写缓存 */

/* 获取设备 ID 命令 */
#define VMM_VIRTIO_BLK_T_GET_ID       8  /**< 读取设备标识字符串，长度上限 VMM_VIRTIO_BLK_ID_BYTES */

/* 丢弃（discard）命令 */
#define VMM_VIRTIO_BLK_T_DISCARD      11 /**< 丢弃（discard）指定扇区范围 */

/* 写零（write zeroes）命令 */
#define VMM_VIRTIO_BLK_T_WRITE_ZEROES 13 /**< 将指定扇区范围写零 */

/* 在该操作之前插入屏障。 */
#define VMM_VIRTIO_BLK_T_BARRIER      0x80000000 /**< 标志位：在该操作之前插入屏障 */
/** @} */

/* 设备读取的 scatter-gather 列表的第一个元素。 */
/**
 * @brief VirtIO 块设备请求输出头
 *
 * @details 位于请求描述符链的首个描述符中，描述请求类型与起始扇区。
 */
struct vmm_virtio_block_outhdr {
    /* 取值 VMM_VIRTIO_BLK_T_* */
    uint32_t type;   /**< 命令类型，取 VMM_VIRTIO_BLK_T_* 或其组合 */
    /* I/O 优先级。 */
    uint32_t ioprio; /**< I/O 优先级；Xvisor 块设备模拟器忽略该字段 */
    /* 起始扇区（即 512 字节偏移）。 */
    uint64_t sector; /**< 起始扇区号，单位 512 字节扇区 */
} __attribute__((packed));

/* 释放（unmap）该范围，仅对写零命令有效。 */
/** @brief WRITE ZEROES 范围标志：允许设备释放（unmap）该范围，仅对写零命令有效 */
#define VMM_VIRTIO_BLK_WRITE_ZEROES_FLAG_UNMAP 0x00000001

/* 每个请求的丢弃/写零范围。 */
/**
 * @brief VirtIO 块设备丢弃/写零范围
 *
 * @details DISCARD 与 WRITE ZEROES 命令逐个使用该结构描述待处理范围，
 *          一个命令可包含多个这样的范围。
 */
struct virtio_block_discard_write_zeroes {
    /* 丢弃/写零范围的起始扇区。 */
    uint64_t sector;      /**< 范围起始扇区号，单位 512 字节扇区 */
    /* 丢弃/写零的扇区数。 */
    uint32_t num_sectors; /**< 范围长度，单位 512 字节扇区 */
    /* 该范围的标志。 */
    uint32_t flags;       /**< 范围标志；当前仅定义 VMM_VIRTIO_BLK_WRITE_ZEROES_FLAG_UNMAP */
} __attribute__((packed));

/**
 * @brief VirtIO SCSI 命令响应头
 *
 * @details 仅在 SCSI 命令透传（VMM_VIRTIO_BLK_T_SCSI_CMD）时使用，
 *          当前 Xvisor 块设备模拟器未实现该命令。
 */
struct vmm_virtio_scsi_inhdr {
    uint32_t errors;    /**< SCSI 错误计数 */
    uint32_t data_len;  /**< 实际传输的数据长度（字节） */
    uint32_t sense_len; /**< sense 数据长度（字节） */
    uint32_t residual;  /**< 未传输的剩余字节数 */
} __attribute__((packed));

/**
 * @name 块设备请求状态码
 * @{
 */
/* 设备写入的 scatter-gather 列表的最后一个字节。 */
#define VMM_VIRTIO_BLK_S_OK     0 /**< 请求成功 */
#define VMM_VIRTIO_BLK_S_IOERR  1 /**< 设备 I/O 错误 */
#define VMM_VIRTIO_BLK_S_UNSUPP 2 /**< 不支持该请求 */
/** @} */

#endif /* __VMM_VIRTIO_BLK_H__ */
