/**
 * @file arch/common/include/generic_default_terminal.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_GENERIC_DEFTERM_H__
#define __ARCH_GENERIC_DEFTERM_H__

#include <vmm_types.h>

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

/**
 * Representation of default_terminal operations
 * NOTE: all callbacks are mandatory
 */
struct default_terminal_ops {
    int (*putc)(uint8_t ch);
    int (*getc)(uint8_t *ch);
    int (*init)(vmm_device_tree_node_t *node);
};

/**
 * Set the initial default_terminal operations.
 * The initial default_terminal operations will be used when arch_default_terminal_init()
 * is not able to find console device based on /chosen DT node.
 */
void default_terminal_set_initial_ops(struct default_terminal_ops *initial_ops);

#endif
