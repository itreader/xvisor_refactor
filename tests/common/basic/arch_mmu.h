/**
 * @file tests/common/basic/arch_mmu.h
 * @brief 中文简要说明
 */

#ifndef __ARCH_MMU_H__
#define __ARCH_MMU_H__

#include <arch_types.h>

void arch_mmu_section_test(uint32_t *total, uint32_t *pass, uint32_t *fail);
void arch_mmu_page_test(uint32_t *total, uint32_t *pass, uint32_t *fail);
bool arch_mmu_is_enabled(void);
void arch_mmu_setup(void);
void arch_mmu_cleanup(void);

#endif /* __ARCH_MMU_H__ */
