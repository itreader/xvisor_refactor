/**
 * @file drivers/include/drv/ide/ide_core.h
 * @brief 中文简要说明
 */
#ifndef __IDE_CORE_H_
#define __IDE_CORE_H_

#include <block/vmm_block_device.h>
#include <drv/ide/ata.h>
#include <drv/ide/ide.h>
#include <libs/list.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_mutex.h>
#include <vmm_threads.h>
#include <vmm_types.h>

#define IDE_CORE_IPRIORITY (VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)

struct ide_drive_io {
    double_list_t        head;
    vmm_request_t       *r;
    vmm_request_queue_t *rq;
};

#endif /* __IDE_CORE_H_ */
