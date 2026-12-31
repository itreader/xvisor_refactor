/**
 * @file libs/include/libs/scsi_disk.h
 * @brief 中文简要说明
 */

#ifndef __SCSI_DISK_H__
#define __SCSI_DISK_H__

#include <block/vmm_block_device.h>
#include <block/vmm_block_request_queue.h>
#include <libs/scsi.h>
#include <vmm_types.h>

#define SCSI_DISK_IPRIORITY (SCSI_IPRIORITY + VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)

struct scsi_disk {
    unsigned short blks_per_xfer;

    struct scsi_transport *tr;
    void                  *tr_private;

    struct scsi_info info;

    vmm_block_device_t        *block_device;
    vmm_block_request_queue_t *brq;
};

struct scsi_disk *scsi_create_disk(
    const char *name, uint32_t lun, uint32_t max_pending, unsigned short blks_per_xfer, vmm_device_t *dev, struct scsi_transport *tr,
    void *tr_private);

int scsi_destroy_disk(struct scsi_disk *disk);

#endif /* __SCSI_DISK_H__ */
