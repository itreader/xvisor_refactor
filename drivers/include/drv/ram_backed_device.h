/**
 * @file drivers/include/drv/ram_backed_device.h
 * @brief 中文简要说明
 */

#ifndef __RBD_H_
#define __RBD_H_

#include <block/vmm_block_device.h>
#include <libs/list.h>
#include <vmm_types.h>

#define RBD_IPRIORITY  (VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)
#define RBD_BLOCK_SIZE 512

/* RAM backed device (RBD) context */
struct ram_backed_device {
    double_list_t       head;
    vmm_block_device_t *block_device;
    physical_addr_t     addr;
    physical_size_t     size;
};

/** Create RBD instance */
struct ram_backed_device *ram_backed_device_create(const char *name, physical_addr_t pa, physical_size_t size, bool ignore_overlap);

/** Destroy RBD instance */
void ram_backed_device_destroy(struct ram_backed_device *d);

/** Find a RBD instance with given name */
struct ram_backed_device *ram_backed_device_find(const char *name);

/** Get RBD instance with given index */
struct ram_backed_device *ram_backed_device_get(int index);

/** Count number of RBD instances */
uint32_t ram_backed_device_count(void);

#endif /* __RBD_H_ */
