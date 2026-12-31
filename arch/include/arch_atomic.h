/**
 * @file arch/include/arch_atomic.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_ATOMIC_H__
#define _ARCH_ATOMIC_H__

#include <vmm_compiler.h>
#include <vmm_types.h>

/** Atomic operations required by VMM core */
long arch_atomic_read(atomic_t *atom);
void arch_atomic_write(atomic_t *atom, long value);
void arch_atomic_add(atomic_t *atom, long value);
long arch_atomic_add_return(atomic_t *atom, long value);
void arch_atomic_sub(atomic_t *atom, long value);
long arch_atomic_sub_return(atomic_t *atom, long value);
long arch_atomic_xchg(atomic_t *atom, long newval);
long arch_atomic_cmpxchg(atomic_t *atom, long oldval, long newval);

/** Derived Atomic operations required by VMM core
 *  NOTE: Architecture specific code does not provide
 *  this operations.
 */
#define arch_atomic_inc(atom) arch_atomic_add(atom, 1)
#define arch_atomic_dec(atom) arch_atomic_sub(atom, 1)

static inline long arch_atomic_dec_if_positive(atomic_t *atom)
{
    long c, old, dec;
    c = arch_atomic_read(atom);

    for (;;) {
        dec = c - 1;

        if (unlikely(dec < 0)) {
            break;
        }

        old = arch_atomic_cmpxchg(atom, c, dec);

        if (likely(old == c)) {
            break;
        }

        c = old;
    }

    return dec;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline int atomic_add_unless(atomic_t *atom, int a, int u)
{
    int c, old;

    c = arch_atomic_read(atom);

    while (c != u && (old = arch_atomic_cmpxchg((atom), c, c + a)) != c) {
        c = old;
    }

    return c != u;
}

#endif
