/**
 * @file arch/include/arch_atomic64.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_ATOMIC64_H__
#define _ARCH_ATOMIC64_H__

#include <vmm_compiler.h>
#include <vmm_types.h>

/** Atomic64 operations required by VMM core */
uint64_t arch_atomic64_read(atomic64_t *atom);
void     arch_atomic64_write(atomic64_t *atom, uint64_t value);
void     arch_atomic64_add(atomic64_t *atom, uint64_t value);
uint64_t arch_atomic64_add_return(atomic64_t *atom, uint64_t value);
void     arch_atomic64_sub(atomic64_t *atom, uint64_t value);
uint64_t arch_atomic64_sub_return(atomic64_t *atom, uint64_t value);
uint64_t arch_atomic64_xchg(atomic64_t *atom, uint64_t newval);
uint64_t arch_atomic64_cmpxchg(atomic64_t *atom, uint64_t oldval, uint64_t newval);

/** Derived Atomic64 operations required by VMM core
 *  NOTE: Architecture specific code does not provide
 *  this operations.
 */
#define arch_atomic64_inc(atom) arch_atomic64_add(atom, 1)
#define arch_atomic64_dec(atom) arch_atomic64_sub(atom, 1)

#endif
