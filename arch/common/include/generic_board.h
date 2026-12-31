/**
 * @file arch/common/include/generic_board.h
 * @brief 中文简要说明
 */
#ifndef __GENERIC_BOARD_H__
#define __GENERIC_BOARD_H__

#include <vmm_char_device.h>
#include <vmm_device_tree.h>
#include <vmm_limits.h>

struct generic_board {
    char name[VMM_FIELD_NAME_SIZE];
    int (*early_init)(vmm_device_tree_node_t *node);
    int (*final_init)(vmm_device_tree_node_t *node);
    void (*print_info)(vmm_char_device_t *cdev);
};

/* declare nodeid table based initialization for generic board */
#define GENERIC_BOARD_DECLARE(name, compat, inst) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "generic_board", "", "", compat, inst)

#endif
