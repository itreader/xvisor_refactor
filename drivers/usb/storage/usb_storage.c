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
 * @file usb_storage.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief USB mass storage device driver
 */

#include <libs/bitmap.h>
#include <libs/scsi_disk.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#include <drv/usb.h>

#define MODULE_DESC        "USB Storage Driver"
#define MODULE_AUTHOR      "Anup Patel"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   (SCSI_DISK_IPRIORITY + USB_CORE_IPRIORITY + 1)
#define MODULE_INIT        usb_storage_init
#define MODULE_EXIT        usb_storage_exit

#define US_MAX_PENDING     128
#define US_BLKS_PER_XFER   16
#define US_MAX_LUNS        4

#define US_MAX_DISKS       32

/* Sub STORAGE Classes */
#define US_SC_RBC          1 /* Typically, flash devices */
#define US_SC_8020         2 /* CD-ROM */
#define US_SC_QIC          3 /* QIC-157 Tapes */
#define US_SC_UFI          4 /* Floppy */
#define US_SC_8070         5 /* Removable media */
#define US_SC_SCSI         6 /* Transparent */
#define US_SC_MIN          US_SC_RBC
#define US_SC_MAX          US_SC_SCSI

/* STORAGE Protocols */
#define US_PR_CB           1    /* Control/Bulk w/o interrupt */
#define US_PR_CBI          0    /* Control/Bulk/Interrupt */
#define US_PR_BULK         0x50 /* bulk only */

/* CBI style */
#define US_CBI_ADSC        0

/* BULK only */
#define US_BBB_RESET       0xff
#define US_BBB_GET_MAX_LUN 0xfe

/* Command Block Wrapper */
struct usb_storage_bbb_cbw {
    uint32_t dCBWSignature;
#define CBWSIGNATURE 0x43425355
    uint32_t dCBWTag;
    uint32_t dCBWDataTransferLength;
    uint8_t  bCBWFlags;
#define CBWFLAGS_OUT 0x00
#define CBWFLAGS_IN  0x80
    uint8_t bCBWLUN;
    uint8_t bCDBLength;
#define CBWCDBLENGTH 16
    uint8_t CBWCDB[CBWCDBLENGTH];
};

#define UMASS_BBB_CBW_SIZE 31

/* Command Status Wrapper */
struct usb_storage_bbb_csw {
    uint32_t dCSWSignature;
#define CSWSIGNATURE 0x53425355
    uint32_t dCSWTag;
    uint32_t dCSWDataResidue;
    uint8_t  bCSWStatus;
#define CSWSTATUS_GOOD   0x0
#define CSWSTATUS_FAILED 0x1
#define CSWSTATUS_PHASE  0x2
};

#define UMASS_BBB_CSW_SIZE 13

struct usb_storate_lun {
    int               disk_num;
    unsigned char     lun;
    struct scsi_disk *disk;
};

struct usb_storage {
    struct usb_device     *dev;
    struct usb_interface  *intf;
    struct scsi_transport *tr;

    unsigned char ep_in;       /* in endpoint */
    unsigned char ep_out;      /* out ....... */
    unsigned char ep_int;      /* interrupt . */
    uint32_t      irqpipe;     /* pipe for release_irq */
    unsigned char irqmaxp;     /* max packed for irq Pipe */
    unsigned char irqinterval; /* Intervall for IRQ Pipe */

    uint32_t CBWTag;

    uint32_t               luns_count;
    struct usb_storate_lun luns[US_MAX_LUNS];
};

static vmm_spinlock_t us_disk_bmap_lock;
static DECLARE_BITMAP(us_disk_bmap, US_MAX_DISKS);

/**
 * @brief 从全局位图中分配一个可用的 SCSI 磁盘编号
 *
 * @details us_disk_bmap 中置位的比特表示“可用”，因此顺序扫描第一个置位的
 *      比特，将其清零并返回下标。位图操作在 us_disk_bmap_lock 的中断安全
 *      保护下完成。
 *
 * @return 成功返回 0..US_MAX_DISKS-1 的磁盘编号；无空闲编号时返回
 *      VMM_ERR_NOTAVAIL。
 */

static int usb_storage_alloc_disk_num(void)
{
    int         i, disk_num = VMM_ERR_NOTAVAIL;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&us_disk_bmap_lock, flags);

    for (i = 0; i < US_MAX_DISKS; i++) {
        if (bitmap_isset(us_disk_bmap, i)) {
            disk_num = i;
            bitmap_clearbit(us_disk_bmap, i);
            break;
        }
    }

    vmm_spin_unlock_irq_restore(&us_disk_bmap_lock, flags);

    return disk_num;
}

/**
 * @brief 归还一个 SCSI 磁盘编号
 *
 * @details 先把编号置回 us_disk_bmap 的对应比特（置位表示可用），操作在
 *      us_disk_bmap_lock 保护下完成。编号越界时静默返回，不做任何处理。
 *
 * @param[in] disk_num 要归还的磁盘编号，负值或超出 US_MAX_DISKS 时被忽略。
 */

static void usb_storage_free_disk_num(int disk_num)
{
    irq_flags_t flags;

    if ((disk_num < 0) || (US_MAX_DISKS <= disk_num)) {
        return;
    }

    vmm_spin_lock_irq_save(&us_disk_bmap_lock, flags);
    bitmap_setbit(us_disk_bmap, disk_num);
    vmm_spin_unlock_irq_restore(&us_disk_bmap_lock, flags);
}

/**
 * @brief 执行 USB 大容量存储 BBB 协议的复位恢复流程
 *
 * @details 按规范 5.3.4 的顺序完成三步：先以类请求 US_BBB_RESET 通知设备
 *      Bulk-Only Mass Storage Reset，等待 150ms 后清除 Bulk-In 端点的 HALT，
 *      再等待 150ms 后清除 Bulk-Out 端点的 HALT，每步之间都留出较长恢复时间。
 *      任一步失败立即返回其错误码，后续步骤不再执行。
 *
 * @param[in] tr SCSI 传输层描述，本函数不使用。
 * @param[in] private 指向 struct usb_storage 的私有数据。
 *
 * @return VMM_OK 表示三步复位全部成功；否则为失败步骤的错误码。
 *
 * @note 属代码现状，本批仅登记不改：复位失败时没有按协议建议对设备做端口
 *      复位（port reset），仅把错误上抛给调用者。
 */

static int usb_storage_BBB_reset(struct scsi_transport *tr, void *private)
{
    int                 rc;
    struct usb_storage *us = private;

    /*
     * Reset recovery (5.3.4 in Universal Serial Bus Mass Storage Class)
     *
     * For Reset Recovery the host shall issue in the following order:
     * a) a Bulk-Only Mass Storage Reset
     * b) a Clear Feature HALT to the Bulk-In endpoint
     * c) a Clear Feature HALT to the Bulk-Out endpoint
     *
     * This is done in 3 steps.
     *
     * If the reset doesn't succeed, the device should be port reset.
     *
     * This comment stolen from FreeBSD's /sys/dev/usb/umass.c.
     */
    rc                     = usb_control_msg(
        us->dev, usb_sndctrlpipe(us->dev, 0), US_BBB_RESET, USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0, us->intf->desc.bInterfaceNumber, NULL, 0, NULL,
        USB_CNTL_TIMEOUT * 5);

    if (rc) {
        return rc;
    }

    /* long wait for reset */
    vmm_msleep(150);

    /* clear halt on input end-point */
    rc = usb_clear_halt(us->dev, usb_rcvbulkpipe(us->dev, us->ep_in));

    if (rc) {
        return rc;
    }

    /* long wait for clear halt */
    vmm_msleep(150);

    /* clear halt on output end-point */
    rc = usb_clear_halt(us->dev, usb_sndbulkpipe(us->dev, us->ep_out));

    if (rc) {
        return rc;
    }

    /* long wait for clear halt */
    vmm_msleep(150);

    return VMM_OK;
}

/**
 * @brief 组装并发送 BBB 协议的 Command Block Wrapper
 *
 * @details 校验 SCSI 命令长度不超过 16 字节后，在栈上填充 31 字节 CBW：
 *      签名 CBWSIGNATURE、自增的 dCBWTag、数据长度、由命令方向位推导的
 *      bCBWFlags（读为 IN、写为 OUT）、LUN 与命令长度，并拷贝命令本身。随后
 *      通过 Bulk-Out 管道同步发送。
 *
 * @param[in] srb 待下发的 SCSI 请求，提供 cmd/cmdlen/lun/datalen/data。
 * @param[in,out] us 存储实例，发送成功后其 CBWTag 自增。
 *
 * @return VMM_OK 表示 CBW 发送成功；命令过长返回 VMM_ERR_INVALID；否则为
 *      usb_bulk_msg() 的错误码。
 */
static int usb_storage_BBB_comdat(struct scsi_request *srb, struct usb_storage *us)
{
    int                                            actlen;
    uint32_t                                       pipe;
    struct usb_storage_bbb_cbw __cacheline_aligned cbw;

    /* sanity checks */
    if (srb->cmdlen > CBWCDBLENGTH) {
        return VMM_ERR_INVALID;
    }

    /* always OUT to the ep */
    pipe                       = usb_sndbulkpipe(us->dev, us->ep_out);

    cbw.dCBWSignature          = vmm_cpu_to_le32(CBWSIGNATURE);
    cbw.dCBWTag                = vmm_cpu_to_le32(us->CBWTag++);
    cbw.dCBWDataTransferLength = vmm_cpu_to_le32(srb->datalen);
    cbw.bCBWFlags              = SCSI_CMD_DIRECTION(srb->cmd[0]) ? CBWFLAGS_IN : CBWFLAGS_OUT;
    cbw.bCBWLUN                = srb->lun;
    cbw.bCDBLength             = srb->cmdlen;
    /* copy the command data into the CBW command data buffer */
    /* DST SRC LEN!!! */
    memcpy(cbw.CBWCDB, srb->cmd, srb->cmdlen);

    return usb_bulk_msg(us->dev, pipe, &cbw, UMASS_BBB_CBW_SIZE, &actlen, USB_CNTL_TIMEOUT * 5);
}

/**
 * @brief 清除 BBB 设备指定端点的 STALL 状态
 *
 * @details 以标准请求 USB_REQ_CLEAR_FEATURE、接收者 USB_RECIP_ENDPOINT、特性值
 *      0（ENDPOINT_HALT）向端点 endpt 发送控制传输。
 *
 * @param[in] us 存储实例，用其 usb_device 构造默认管道。
 * @param[in] endpt 目标端点地址（含方向位）。
 *
 * @return VMM_OK 表示清除成功；否则为 usb_control_msg() 的错误码。
 */
static int usb_storage_BBB_clear_endpt_stall(struct usb_storage *us, uint8_t endpt)
{
    /* ENDPOINT_HALT = 0, so set value to 0 */
    return usb_control_msg(
        us->dev, usb_sndctrlpipe(us->dev, 0), USB_REQ_CLEAR_FEATURE, USB_RECIP_ENDPOINT, 0, endpt, NULL, 0, NULL, USB_CNTL_TIMEOUT * 5);
}

/**
 * @brief 以 BBB 协议完成一次 SCSI 命令的完整传输
 *
 * @details 分三个阶段：命令阶段发送 CBW，失败则做复位恢复；数据阶段在
 *      datalen 非 0 时按命令方向选 Bulk-In/Out 传输，出现 STALL 时先清端点
 *      HALT 再继续状态阶段，其他错误则复位并返回；状态阶段读取 13 字节 CSW，
 *      STALL 时清 HALT 并最多重试一次。最后校验 CSW 签名、回显的 tag（等于
 *      CBWTag-1）、状态值不超过 CSWSTATUS_PHASE、实际长度不超过请求长度；
 *      PHASE 错误、传输异常或命令失败时分别返回 VMM_ERR_IO。
 *
 * @param[in] srb SCSI 请求，提供命令、数据缓冲、长度与 LUN。
 * @param[in] tr SCSI 传输层描述，复位时回传。
 * @param[in] private 指向 struct usb_storage 的私有数据。
 *
 * @return VMM_OK 表示命令成功完成；否则返回 VMM_ERR_IO 或底层 USB 传输错误。
 *
 * @note CSWSTATUS_FAILED 表示命令本身被设备拒绝，此时只返回 VMM_ERR_IO 而
 *      不触发复位恢复，这是有意的处理差异。
 */

static int usb_storage_BBB_transport(struct scsi_request *srb, struct scsi_transport *tr, void *private)
{
    int                                            rc, retry;
    int                                            actlen, data_actlen;
    uint32_t                                       ep, pipe;
    struct usb_storage                            *us = private;
    struct usb_storage_bbb_csw __cacheline_aligned csw;

    /* COMMAND phase */
    rc = usb_storage_BBB_comdat(srb, us);

    if (rc < 0) {
        usb_storage_BBB_reset(tr, us);
        return rc;
    }

    /* Wait here for data to be ready */
    vmm_msleep(5);

    /* DATA phase + error handling */
    data_actlen = 0;

    /* no data, go immediately to the STATUS phase */
    if (srb->datalen == 0) {
        goto st;
    }

    pipe = SCSI_CMD_DIRECTION(srb->cmd[0]) ? usb_rcvbulkpipe(us->dev, us->ep_in) : usb_sndbulkpipe(us->dev, us->ep_out);
    ep   = SCSI_CMD_DIRECTION(srb->cmd[0]) ? us->ep_in : us->ep_out;
    rc   = usb_bulk_msg(us->dev, pipe, srb->data, srb->datalen, &data_actlen, USB_CNTL_TIMEOUT * 5);

    /* special handling of STALL in DATA phase */
    if (rc < 0) {
        /* clear the STALL on the endpoint */
        rc = usb_storage_BBB_clear_endpt_stall(us, ep);

        if (rc >= 0) {
            /* continue on to STATUS phase */
            goto st;
        }
    }

    if (rc < 0) {
        usb_storage_BBB_reset(tr, us);
        return rc;
    }

    /* STATUS phase + error handling */
st:
    retry = 0;
again:
    rc = usb_bulk_msg(us->dev, usb_rcvbulkpipe(us->dev, us->ep_in), &csw, UMASS_BBB_CSW_SIZE, &actlen, USB_CNTL_TIMEOUT * 5);

    /* special handling of STALL in STATUS phase */
    if ((rc < 0) && (retry < 1)) {
        /* clear the STALL on the endpoint */
        rc = usb_storage_BBB_clear_endpt_stall(us, us->ep_in);

        if (rc >= 0 && (retry++ < 1)) {
            /* do a retry */
            goto again;
        }
    }

    if (rc < 0) {
        usb_storage_BBB_reset(tr, us);
        return rc;
    }

    /* misuse pipe to get the residue */
    pipe = vmm_le32_to_cpu(csw.dCSWDataResidue);

    if ((pipe == 0) && (srb->datalen != 0) && (srb->datalen - data_actlen != 0)) {
        pipe = srb->datalen - data_actlen;
    }

    if (CSWSIGNATURE != vmm_le32_to_cpu(csw.dCSWSignature)) {
        usb_storage_BBB_reset(tr, us);
        return VMM_ERR_IO;
    } else if ((us->CBWTag - 1) != vmm_le32_to_cpu(csw.dCSWTag)) {
        usb_storage_BBB_reset(tr, us);
        return VMM_ERR_IO;
    } else if (csw.bCSWStatus > CSWSTATUS_PHASE) {
        usb_storage_BBB_reset(tr, us);
        return VMM_ERR_IO;
    } else if (csw.bCSWStatus == CSWSTATUS_PHASE) {
        usb_storage_BBB_reset(tr, us);
        return VMM_ERR_IO;
    } else if (data_actlen > srb->datalen) {
        return VMM_ERR_IO;
    } else if (csw.bCSWStatus == CSWSTATUS_FAILED) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 修正特定 USB 存储设备的厂商与产品名
 *
 * @details 针对 VID 0x0424、PID 0x223a 的 SMSC Flash Controller，把 SCSI 信息
 *      中的 vendor 改写为 "SMSC"、product 改写为 "Flash Controller"，其他设备
 *      不做修改。字符串按目标缓冲区大小截断拷贝。
 *
 * @param[in,out] info 待修正的 SCSI 设备信息。
 * @param[in] tr SCSI 传输层描述，本函数不使用。
 * @param[in] private 指向 struct usb_storage 的私有数据。
 */

static void usb_storage_info_fixup(struct scsi_info *info, struct scsi_transport *tr, void *private)
{
    struct usb_storage *us = private;

    if ((us->dev->descriptor.idVendor == 0x0424) && (us->dev->descriptor.idProduct == 0x223a)) {
        strncpy(info->vendor, "SMSC", sizeof(info->vendor));
        strncpy(info->product, "Flash Controller", sizeof(info->product));
    }
}

/**
 * @brief 通过类请求查询设备的 LUN 数量
 *
 * @details 向接口 ifnum 发送 US_BBB_GET_MAX_LUN 类请求（IN，1 字节），设备返回
 *      的是最大 LUN 索引；读取成功且 len 大于 0 时写入 *max_luns。
 *
 * @param[in] dev 目标 USB 设备。
 * @param[in] ifnum 接口号。
 * @param[out] max_luns 输出最大 LUN 索引，可为 NULL。
 *
 * @return VMM_OK 表示查询成功；否则为 usb_control_msg() 的错误码（设备不支持
 *      该请求时通常返回 STALL 对应的错误）。
 */

static int usb_storage_max_luns(struct usb_device *dev, int ifnum, unsigned char *max_luns)
{
    int                               rc, len;
    unsigned char __cacheline_aligned result;

    rc = usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), US_BBB_GET_MAX_LUN, USB_TYPE_CLASS | USB_RECIP_INTERFACE | USB_DIR_IN, 0, ifnum, &result, sizeof(result), &len,
        USB_CNTL_TIMEOUT * 5);

    if (rc) {
        return rc;
    }

    if (max_luns && (len > 0)) {
        *max_luns = result;
    }

    return VMM_OK;
}

/**
 * @brief USB 大容量存储驱动的接口探测回调
 *
 * @details 依次查询最大 LUN、按 alt 0 设置接口、分配存储实例并 usb_ref_device()
 *      固定设备；随后遍历接口端点，记录 Bulk-In、Bulk-Out（必需）与可选的
 *      中断端点及其中断管道参数，CBI 协议缺少中断端点即失败；把 LUN 数限制在
 *      US_MAX_LUNS 内，为每个 LUN 分配磁盘编号并 scsi_create_disk() 创建
 *      "usbdiskN" 磁盘，最后把实例挂到接口数据上。
 *
 * @param[in] intf 被探测的 USB 接口。
 * @param[in] id 匹配到的设备 ID，driver_info 指向该接口使用的 scsi_transport。
 *
 * @return VMM_OK 表示探测成功；否则返回失败步骤的错误码，且已创建的磁盘、
 *      设备引用与实例内存均已回滚。
 *
 * @note 属代码现状，本批仅登记不改：GET_MAX_LUN 请求失败会直接导致整个 probe
 *      失败，因此不支持该请求的单 LUN 设备无法被本驱动识别。
 */

static int usb_storage_probe(struct usb_interface *intf, const struct usb_device_id *id)
{
    int rc = VMM_OK;
    ;
    uint32_t                        i, lun;
    char                            name[VMM_FIELD_NAME_SIZE];
    unsigned char                   max_luns = 0;
    struct usb_storage             *us;
    struct usb_endpoint_descriptor *ep_desc;
    struct usb_device              *dev = interface_to_usbdev(intf);
    struct scsi_disk               *disk;
    struct scsi_transport          *tr = (struct scsi_transport *)id->driver_info;

    /* Get number of LUNs */
    rc                                 = usb_storage_max_luns(dev, intf->desc.bInterfaceNumber, &max_luns);

    if (rc) {
        goto fail;
    }

    /* Update curent settings of usb interface */
    rc = usb_set_interface(dev, intf->desc.bInterfaceNumber, 0);

    if (rc) {
        goto fail;
    }

    /* Alloc usb storage instance */
    us = vmm_zalloc(sizeof(*us));

    if (!us) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    usb_ref_device(dev);
    us->dev  = dev;
    us->intf = intf;
    us->tr   = tr;

    /*
     * We are expecting a minimum of 2 endpoints - in and out (bulk).
     * An optional interrupt is OK (necessary for CBI protocol).
     * We will ignore any others.
     */
    for (i = 0; i < intf->desc.bNumEndpoints; i++) {
        ep_desc = &intf->ep_desc[i];

        /* is it an BULK endpoint? */
        if ((ep_desc->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_BULK) {
            if (ep_desc->bEndpointAddress & USB_DIR_IN) {
                us->ep_in = ep_desc->bEndpointAddress & USB_ENDPOINT_NUMBER_MASK;
            } else {
                us->ep_out = ep_desc->bEndpointAddress & USB_ENDPOINT_NUMBER_MASK;
            }
        }

        /* is it an interrupt endpoint? */
        if ((ep_desc->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_INT) {
            us->ep_int      = ep_desc->bEndpointAddress & USB_ENDPOINT_NUMBER_MASK;
            us->irqinterval = ep_desc->bInterval;
        }
    }

    /* Do some basic sanity checks, and bail if we find a problem */
    if (!us->ep_in || !us->ep_out || (intf->desc.bInterfaceProtocol == US_PR_CBI && !us->ep_int)) {
        rc = VMM_ERR_NODEV;
        goto fail_free_device;
    }

    /* we had found an interrupt endpoint, prepare irq pipe
     * set up the IRQ pipe and handler
     */
    if (us->ep_int) {
        us->irqinterval = (us->irqinterval > 0) ? us->irqinterval : 255;
        us->irqpipe     = usb_rcvintpipe(us->dev, us->ep_int);
        us->irqmaxp     = usb_maxpacket(us->dev, us->irqpipe);
    }

    /* Save number of LUNs */
    us->luns_count = max_luns + 1;

    if (us->luns_count > US_MAX_LUNS) {
        us->luns_count = US_MAX_LUNS;
    }

    /* Create SCSI disk for each LUN */
    vmm_printf("%s: USB Mass Storage Device\n", intf->dev.name);

    for (lun = 0; lun < us->luns_count; lun++) {
        rc = usb_storage_alloc_disk_num();

        if (rc < 0) {
            goto fail_free_disks;
        }

        us->luns[lun].disk_num = rc;
        us->luns[lun].lun      = lun;
        vmm_snprintf(name, sizeof(name), "usbdisk%d", us->luns[lun].disk_num);
        disk = scsi_create_disk(name, lun, US_MAX_PENDING, US_BLKS_PER_XFER, &us->intf->dev, us->tr, us);

        if (VMM_IS_ERR_OR_NULL(disk)) {
            rc = VMM_PTR_ERR(disk);
            usb_storage_free_disk_num(us->luns[lun].disk_num);
            goto fail_free_disks;
        }

        us->luns[lun].disk = disk;
        vmm_printf("%s: Created SCSI Disk %s\n", intf->dev.name, name);
    }

    /* Set usb interface data */
    interface_set_data(intf, us);

    return VMM_OK;

fail_free_disks:

    for (lun = 0; lun < us->luns_count; lun++) {
        if (us->luns[lun].disk) {
            usb_storage_free_disk_num(us->luns[lun].disk_num);
            scsi_destroy_disk(us->luns[lun].disk);
            us->luns[lun].disk = NULL;
        }
    }

fail_free_device:
    usb_dref_device(us->dev);
    vmm_free(us);
fail:
    return rc;
}

/**
 * @brief USB 大容量存储驱动的接口断开回调
 *
 * @details 先清空接口私有数据，再遍历所有 LUN：归还原磁盘编号、销毁对应
 *      scsi_disk；然后 usb_dref_device() 释放 probe 时取得的设备引用，最后
 *      释放存储实例。
 *
 * @param[in] intf 正在断开的 USB 接口，其私有数据必须是 probe 成功时挂上的
 *      struct usb_storage。
 */

static void usb_storage_disconnect(struct usb_interface *intf)
{
    uint32_t            lun;
    struct usb_storage *us = interface_get_data(intf);

    /* Clear usb interface data */
    interface_set_data(intf, NULL);

    /* Destroy SCSI disk of each LUN */
    for (lun = 0; lun < us->luns_count; lun++) {
        if (us->luns[lun].disk) {
            usb_storage_free_disk_num(us->luns[lun].disk_num);
            scsi_destroy_disk(us->luns[lun].disk);
            us->luns[lun].disk = NULL;
        }
    }

    /* Free the USB device */
    usb_dref_device(us->dev);

    /* Free usb storage instance */
    vmm_free(us);
}

static struct scsi_transport bulk = {
    .name       = "Bulk/Bulk/Bulk",
    .transport  = usb_storage_BBB_transport,
    .reset      = usb_storage_BBB_reset,
    .info_fixup = usb_storage_info_fixup,
};

static const struct usb_device_id usb_storage_products[] = {
    {
     USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE, US_SC_SCSI, US_PR_BULK),
     .driver_info = (uint64_t)&bulk,
     },
    {
     USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE, US_SC_UFI, US_PR_BULK),
     .driver_info = (uint64_t)&bulk,
     },
    {
     USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE, US_SC_8070, US_PR_BULK),
     .driver_info = (uint64_t)&bulk,
     },
    {}, /* END */
};

static struct usb_driver usb_storage_driver = {
    .name       = "usb_storage",
    .id_table   = usb_storage_products,
    .probe      = usb_storage_probe,
    .disconnect = usb_storage_disconnect,
};

/**
 * @brief USB 存储驱动模块初始化
 *
 * @details 初始化磁盘编号位图的自旋锁，把位图全部置位表示所有编号可用，然后
 *      向 USB 核心注册 usb_storage 驱动（id_table 覆盖 BBB 协议的 SCSI、UFI、
 *      8070 三类子类）。
 *
 * @return usb_register() 的返回值，VMM_OK 表示注册成功。
 */

static int __init usb_storage_init(void)
{
    INIT_SPIN_LOCK(&us_disk_bmap_lock);
    bitmap_fill(us_disk_bmap, US_MAX_DISKS);
    return usb_register(&usb_storage_driver);
}

/**
 * @brief USB 存储驱动模块卸载
 *
 * @details 从 USB 核心注销 usb_storage 驱动，之后不再有新的接口被 probe；
 *      已连接的接口会由 USB 核心依次触发 disconnect 释放。
 */

static void __exit usb_storage_exit(void)
{
    usb_deregister(&usb_storage_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
