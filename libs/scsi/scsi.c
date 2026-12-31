/**
 * Copyright (C) 2014 Anup Patel.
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
 * @file scsi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief SCSI 通用命令库
 *
 * This file is partly adapted from u-boot sources:
 * <u-boot>/common/usb_storage.c
 *
 * (C) Copyright 2001
 * Denis Peter, MPL AG Switzerland
 *
 * SPDX-License-Identifier: GPL-2.0+
 */

#include <libs/scsi.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "SCSI Generic Library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SCSI_IPRIORITY)
#define MODULE_INIT      NULL
#define MODULE_EXIT      NULL

#undef _DEBUG
#ifdef _DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/* direction table -- this indicates the direction of the data
 * transfer for each command code -- a 1 indicates input
 */
const unsigned char scsi_direction[256 / 8] = {0x28, 0x81, 0x14, 0x14, 0x20, 0x01, 0x90, 0x77, 0x0C, 0x20, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
                                               0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
VMM_ERR_XPORT_SYMBOL(scsi_direction);

/**
 * @brief 发送 INQUIRY 命令读取标准查询数据
 *
 * @details 要求 srb->data 非空且 datalen 不少于 36 字节，然后最多重试 5 次
 *          发送 12 字节 CDB，仅请求 36 字节标准查询数据；无论成败都会把
 *          srb->datalen 恢复为调用前的值。
 *
 * @param[in,out] srb SCSI 请求块，命令字段与数据长度会被临时改写
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示成功；参数非法返回 VMM_ERR_INVALID；重试耗尽返回
 *         VMM_ERR_FAIL；其余为传输层错误码
 */

int scsi_inquiry(struct scsi_request *srb, struct scsi_transport *tr, void *private)
{
    int      retry, rc = VMM_OK;
    uint64_t datalen;

    if (!srb || !srb->data || (srb->datalen < 36) || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    datalen = srb->datalen;
    retry   = 5;

    do {
        memset(&srb->cmd, 0, sizeof(srb->cmd));
        srb->cmd[0]  = SCSI_INQUIRY;
        srb->cmd[1]  = srb->lun << 5;
        srb->cmd[4]  = 36;
        srb->datalen = 36;
        srb->cmdlen  = 12;
        rc           = tr->transport(srb, tr, private);
        DPRINTF("%s: inquiry returns %d\n", __func__, rc);

        if (rc == VMM_OK) {
            break;
        }
    } while (--retry);

    srb->datalen = datalen;

    if (!retry) {
        vmm_printf("%s: error in inquiry\n", __func__);
        return VMM_ERR_FAIL;
    }

    return rc;
}

VMM_ERR_XPORT_SYMBOL(scsi_inquiry);

/**
 * @brief 发送 REQUEST SENSE 命令获取上次命令的感知数据
 *
 * @details 使用按缓存行对齐的临时缓冲区承载感知数据，避免非对齐访问；
 *          命令完成后恢复 srb 原有的 data/datalen，并把感知数据拷贝回
 *          srb->sense_buf。
 *
 * @param[in,out] srb SCSI 请求块，临时改写命令、数据指针与长度
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return 传输层返回的错误码，VMM_OK 表示成功
 */

int scsi_request_sense(struct scsi_request *srb, struct scsi_transport *tr, void *private)
{
    int                               rc;
    unsigned char                    *data;
    uint64_t                          datalen;
    unsigned char __cacheline_aligned sense_buf[sizeof(srb->sense_buf)];

    if (!srb || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    data    = srb->data;
    datalen = srb->datalen;
    memset(&srb->cmd, 0, sizeof(srb->cmd));
    memset(&srb->sense_buf, 0, sizeof(srb->sense_buf));
    srb->cmd[0]  = SCSI_REQ_SENSE;
    srb->cmd[1]  = srb->lun << 5;
    srb->cmd[4]  = sizeof(srb->sense_buf);
    srb->datalen = sizeof(srb->sense_buf);
    srb->data    = &sense_buf[0];
    srb->cmdlen  = 12;
    rc           = tr->transport(srb, tr, private);
    srb->data    = data;
    srb->datalen = datalen;
    memcpy(srb->sense_buf, sense_buf, sizeof(srb->sense_buf));
    DPRINTF("%s: request sense returned %02X %02X %02X\n", srb->sense_buf[2], srb->sense_buf[12], srb->sense_buf[13]);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(scsi_request_sense);

/**
 * @brief 轮询 TEST UNIT READY 直到设备就绪
 *
 * @details 发送不带数据的 TEST UNIT READY，失败时再发送 REQUEST SENSE；
 *          若感知键为 0x02 且 ASC 为 0x3a（介质不存在）立即返回
 *          VMM_ERR_NODEV，否则延时 100ms 后继续重试。退出时恢复 srb 的
 *          data/datalen。
 *
 * @param[in,out] srb SCSI 请求块，临时改写命令与数据字段
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示设备就绪；VMM_ERR_INVALID 表示参数非法；
 *         VMM_ERR_NODEV 表示介质不存在；其余为传输层或感知命令错误码
 *
 * @note 重试计数采用 do...while(retries--) 的后置自减，初值 10 时实际最多
 *       执行 11 次尝试，与通常理解的“重试 10 次”存在一次偏差。属代码现状，本批仅登记不改。
 */

int scsi_test_unit_ready(struct scsi_request *srb, struct scsi_transport *tr, void *private)
{
    int            rc = VMM_ERR_FAIL, retries = 10;
    unsigned char *data;
    uint64_t       datalen;

    if (!srb || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    data    = srb->data;
    datalen = srb->datalen;

    do {
        memset(&srb->cmd, 0, sizeof(srb->cmd));
        srb->cmd[0]  = SCSI_TST_U_RDY;
        srb->cmd[1]  = srb->lun << 5;
        srb->data    = NULL;
        srb->datalen = 0;
        srb->cmdlen  = 12;
        rc           = tr->transport(srb, tr, private);

        if (rc == VMM_OK) {
            break;
        }

        rc = scsi_request_sense(srb, tr, private);

        if (rc != VMM_OK) {
            return rc;
        }

        /*
         * Check the Key Code Qualifier, if it matches
         * "Not Ready - medium not present"
         * (the sense Key equals 0x2 and the ASC is 0x3a)
         * return immediately as the medium being absent won't change
         * unless there is a user action.
         */
        if ((srb->sense_buf[2] == 0x02) && (srb->sense_buf[12] == 0x3a)) {
            rc = VMM_ERR_NODEV;
            break;
        }

        vmm_mdelay(100);
        rc = VMM_ERR_FAIL;
    } while (retries--);

    srb->data    = data;
    srb->datalen = datalen;

    return rc;
}

VMM_ERR_XPORT_SYMBOL(scsi_test_unit_ready);

/**
 * @brief 发送 READ CAPACITY(10) 命令读取设备容量
 *
 * @details 要求 srb->data 非空且 datalen 至少 8 字节；循环使用初值为 3 的
 *          重试计数，成功后提前退出，退出时恢复 srb->datalen。
 *
 * @param[in,out] srb SCSI 请求块，临时改写命令与数据长度
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示成功；参数非法返回 VMM_ERR_INVALID；重试耗尽返回
 *         VMM_ERR_FAIL；其余为传输层错误码
 */

int scsi_read_capacity(struct scsi_request *srb, struct scsi_transport *tr, void *private)
{
    int      rc = VMM_ERR_FAIL, retry = 3;
    uint64_t datalen;

    if (!srb || !srb->data || (srb->datalen < 8) || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    datalen = srb->datalen;

    do {
        memset(&srb->cmd, 0, sizeof(srb->cmd));
        srb->cmd[0]  = SCSI_RD_CAPAC;
        srb->cmd[1]  = srb->lun << 5;
        srb->datalen = 8;
        srb->cmdlen  = 12;
        rc           = tr->transport(srb, tr, private);

        if (rc == VMM_OK) {
            break;
        }

        rc = VMM_ERR_FAIL;
    } while (retry--);

    srb->datalen = datalen;

    return rc;
}

VMM_ERR_XPORT_SYMBOL(scsi_read_capacity);

/**
 * @brief 构造并发送 READ(10) 命令
 *
 * @details 填充 12 字节 CDB 中的 LUN、起始 LBA（4 字节大端）和块数，
 *          数据缓冲区与传输长度沿用 srb 中已设置的值。
 *
 * @param[in,out] srb SCSI 请求块，命令字段会被改写
 * @param[in] start 起始逻辑块地址
 * @param[in] blocks 本次传输的块数
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示成功；参数非法返回 VMM_ERR_INVALID；其余为传输层错误码
 */

int scsi_read10(struct scsi_request *srb, uint64_t start, unsigned short blocks, struct scsi_transport *tr, void *private)
{
    if (!srb || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    memset(&srb->cmd, 0, sizeof(srb->cmd));
    srb->cmd[0] = SCSI_READ10;
    srb->cmd[1] = srb->lun << 5;
    srb->cmd[2] = ((unsigned char)(start >> 24)) & 0xff;
    srb->cmd[3] = ((unsigned char)(start >> 16)) & 0xff;
    srb->cmd[4] = ((unsigned char)(start >> 8)) & 0xff;
    srb->cmd[5] = ((unsigned char)(start)) & 0xff;
    srb->cmd[7] = ((unsigned char)(blocks >> 8)) & 0xff;
    srb->cmd[8] = (unsigned char)blocks & 0xff;
    srb->cmdlen = 12;
    DPRINTF("%s: start %lx blocks %x\n", __func__, start, blocks);

    return tr->transport(srb, tr, private);
}

VMM_ERR_XPORT_SYMBOL(scsi_read10);

/**
 * @brief 构造并发送 WRITE(10) 命令
 *
 * @details 填充 12 字节 CDB 中的 LUN、起始 LBA（4 字节大端）和块数，
 *          数据缓冲区与传输长度沿用 srb 中已设置的值。
 *
 * @param[in,out] srb SCSI 请求块，命令字段会被改写
 * @param[in] start 起始逻辑块地址
 * @param[in] blocks 本次传输的块数
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示成功；参数非法返回 VMM_ERR_INVALID；其余为传输层错误码
 */

int scsi_write10(struct scsi_request *srb, uint64_t start, unsigned short blocks, struct scsi_transport *tr, void *private)
{
    if (!srb || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    memset(&srb->cmd, 0, sizeof(srb->cmd));
    srb->cmd[0] = SCSI_WRITE10;
    srb->cmd[1] = srb->lun << 5;
    srb->cmd[2] = ((unsigned char)(start >> 24)) & 0xff;
    srb->cmd[3] = ((unsigned char)(start >> 16)) & 0xff;
    srb->cmd[4] = ((unsigned char)(start >> 8)) & 0xff;
    srb->cmd[5] = ((unsigned char)(start)) & 0xff;
    srb->cmd[7] = ((unsigned char)(blocks >> 8)) & 0xff;
    srb->cmd[8] = (unsigned char)blocks & 0xff;
    srb->cmdlen = 12;
    DPRINTF("%s: start %lx blocks %x\n", __func__, start, blocks);

    return tr->transport(srb, tr, private);
}

VMM_ERR_XPORT_SYMBOL(scsi_write10);

/**
 * @brief 复位 SCSI 传输层
 *
 * @param[in] tr SCSI 传输层操作集合，必须提供 reset 回调
 * @param[in] private 传给复位回调的私有参数
 *
 * @return VMM_OK 表示成功；tr 为空或未提供 reset 回调时返回
 *         VMM_ERR_INVALID；其余为复位回调的返回值
 */

int scsi_reset(struct scsi_transport *tr, void *private)
{
    if (!tr || !tr->reset) {
        return VMM_ERR_INVALID;
    }

    return tr->reset(tr, private);
}

VMM_ERR_XPORT_SYMBOL(scsi_reset);

/**
 * @brief 查询 SCSI 设备信息并填充 scsi_info
 *
 * @details 依次执行 INQUIRY、TEST UNIT READY 和 READ CAPACITY，解析
 *          厂商/产品/版本字符串、容量（块数为最后 LBA 加一）与块大小；
 *          默认只读，外设类型为 0x00/0x0C/0x0E/0x0F 时置为可读写，
 *          最后在提供时调用 info_fixup 回调修正信息。
 *
 * @param[out] info 输出的设备信息，进入时会被清零
 * @param[in] lun 逻辑单元号
 * @param[in] tr SCSI 传输层操作集合
 * @param[in] private 传给传输层的私有参数
 *
 * @return VMM_OK 表示成功；参数非法返回 VMM_ERR_INVALID；其余为各子命令的错误码
 */

int scsi_get_info(struct scsi_info *info, uint32_t lun, struct scsi_transport *tr, void *private)
{
    int                               rc;
    uint32_t                         *cap;
    unsigned char __cacheline_aligned buf[64];
    struct scsi_request               srb;

    if (!info || !tr || !tr->transport) {
        return VMM_ERR_INVALID;
    }

    memset(info, 0, sizeof(*info));

    INIT_SCSI_REQUEST(&srb, lun, &buf, sizeof(buf));
    rc = scsi_inquiry(&srb, tr, private);

    if (rc) {
        return rc;
    }

    info->lun             = lun;
    info->perph_qualifier = (buf[0] & 0xE0) >> 5;
    info->perph_type      = buf[0] & 0x1F;
    info->removable       = (buf[1] & 0x80) ? TRUE : FALSE;

    memcpy(&info->vendor[0], (const void *)&buf[8], 8);
    memcpy(&info->product[0], (const void *)&buf[16], 16);
    memcpy(&info->revision[0], (const void *)&buf[32], 4);
    info->vendor[8]   = 0;
    info->product[16] = 0;
    info->revision[4] = 0;

    INIT_SCSI_REQUEST(&srb, lun, NULL, 0);
    rc = scsi_test_unit_ready(&srb, tr, private);

    if (rc) {
        return rc;
    }

    INIT_SCSI_REQUEST(&srb, lun, buf, sizeof(buf));
    rc = scsi_read_capacity(&srb, tr, private);

    if (rc) {
        return rc;
    }

    cap            = (uint32_t *)buf;
    cap[0]         = vmm_cpu_to_be32(cap[0]);
    cap[1]         = vmm_cpu_to_be32(cap[1]);

    info->capacity = cap[0] + 1;
    info->blksz    = cap[1];

    info->readonly = TRUE;

    switch (info->perph_type) {
        case 0x00:
        case 0x0C:
        case 0x0E:
        case 0x0F:
            info->readonly = FALSE;
            break;

        default:
            break;
    };

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (tr->info_fixup) {
        tr->info_fixup(info, tr, private);
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(scsi_get_info);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
