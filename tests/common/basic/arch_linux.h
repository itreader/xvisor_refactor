/**
 * @file tests/common/basic/arch_linux.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_LINUX_H__
#define __ARCH_LINUX_H__

#include <arch_types.h>

void arch_start_linux_prep(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size);

void arch_start_linux_jump(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size);

#endif
