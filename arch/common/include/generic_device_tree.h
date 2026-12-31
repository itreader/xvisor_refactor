/**
 * @file arch/common/include/generic_device_tree.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_GENERIC_DEVICE_TREE_H__
#define __ARCH_GENERIC_DEVICE_TREE_H__

#include <vmm_types.h>

/** Virtual address of FDT or DTB */
extern virtual_addr_t device_tree_virt;

/** Virtual address of first FDT or DTB page */
extern virtual_addr_t device_tree_virt_base;

/** Physical address of first FDT or DTB page */
extern physical_addr_t device_tree_phys_base;

/** Virtual size of all FDT or DTB pages */
extern virtual_size_t device_tree_virt_size;

#endif
