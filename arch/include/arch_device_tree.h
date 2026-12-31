/**
 * @file arch/include/arch_device_tree.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_DEVICE_TREE_H__
#define _ARCH_DEVICE_TREE_H__

#include <vmm_types.h>

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

/** Setup/Configure/Parse RAM banks
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_ram_bank_setup(void);

/** Get RAM bank count
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_ram_bank_count(uint32_t *bank_count);

/** Get start physical address of RAM bank
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_ram_bank_start(uint32_t bank, physical_addr_t *addr);

/** Get physical size of RAM bank
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_ram_bank_size(uint32_t bank, physical_size_t *size);

/** Count reserved RAM areas
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_reserve_count(uint32_t *count);

/** Get reserved RAM area physical address
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_reserve_addr(uint32_t index, physical_addr_t *addr);

/** Get reserved RAM area physical size
 *  Note: This function will be called before populating device tree
 */
int arch_device_tree_reserve_size(uint32_t index, physical_size_t *size);

/** Populate device tree */
int arch_device_tree_populate(vmm_device_tree_node_t **root);

#endif
