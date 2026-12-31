/**
 * @file arch/include/arch_board.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_BOARD_H__
#define _ARCH_BOARD_H__

#include <vmm_types.h>

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/** Print board specific information */
void arch_board_print_info(vmm_char_device_t *cdev);

/**
 * Board nascent init
 *
 * Only Host addr_space, Heap, and Device tree available.
 */
int arch_board_nascent_init(void);

/**
 * Board early init
 *
 * Only Host addr_space, Heap, Device tree, Per-CPU areas, CPU hotplug,
 * and Host IRQ available.
 */
int arch_board_early_init(void);

/**
 * Board final init
 *
 * Almost all initialization (including builtin module) done. Only
 * driver probing remains which has to be done by this function.
 */
int arch_board_final_init(void);

#endif
