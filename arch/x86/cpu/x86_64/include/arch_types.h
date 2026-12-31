/**
 * @file arch/x86/cpu/x86_64/include/arch_types.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_TYPES_H__
#define _ARCH_TYPES_H__

typedef char           int8_t;
typedef short          int16_t;
typedef int            int32_t;
typedef unsigned char  uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int   uint32_t;
#ifndef CONFIG_64BIT
typedef long long          int64_t;
typedef unsigned long long uint64_t;
#else
typedef long          int64_t;
typedef unsigned long uint64_t;
#endif

typedef uint32_t bool;
/*
 * Most 32 bit architectures use "uint32_t" size_t,
 * and all 64 bit architectures use "uint64_t" size_t.
 */
#ifndef CONFIG_64BIT
typedef int        size_t;
typedef signed int ssize_t;
#else
typedef long        size_t;
typedef signed long ssize_t;
#endif
typedef signed int       off_t;
typedef signed long long loff_t;

typedef int64_t  time64_t;
typedef uint64_t timeu64_t;

/* unsigned long of architecture word size (XLEN) */
typedef unsigned long ulong;

/** cpu specific types */
typedef uint64_t irq_flags_t;
typedef uint64_t virtual_addr_t; /* 64-bit virtual addresses */
typedef uint64_t virtual_size_t;
typedef uint64_t physical_addr_t;
typedef uint64_t physical_size_t;

#define __ARCH_PRIADDR_PREFIX  "l"
#define __ARCH_PRIADDR_DIGITS  "16"
#define __ARCH_PRISIZE_PREFIX  "l"
#define __ARCH_PRIPADDR_PREFIX "l"
#define __ARCH_PRIPADDR_DIGITS "16"
#define __ARCH_PRIPSIZE_PREFIX "l"
#define __ARCH_PRI64_PREFIX    "l"

typedef struct {
    volatile long counter;
} atomic_t;

typedef struct {
    volatile long counter;
} atomic64_t;

typedef struct {
    volatile long lock;
} arch_spinlock_t;

#define ARCH_ATOMIC_INIT(_lptr, val) (_lptr)->counter = (val)

#define ARCH_ATOMIC_INITIALIZER(val)                                                                                                                 \
    {                                                                                                                                                \
        .counter = (val),                                                                                                                            \
    }

#define ARCH_ATOMIC64_INIT(_lptr, val) (_lptr)->counter = (val)

#define ARCH_ATOMIC64_INITIALIZER(val)                                                                                                               \
    {                                                                                                                                                \
        .counter = (val),                                                                                                                            \
    }

#define __ARCH_SPIN_UNLOCKED       0

/* FIXME: Need memory barrier for this. */
#define ARCH_SPIN_LOCK_INIT(_lptr) (_lptr)->lock = __ARCH_SPIN_UNLOCKED

#define ARCH_SPIN_LOCK_INITIALIZER                                                                                                                   \
    {                                                                                                                                                \
        .lock = __ARCH_SPIN_UNLOCKED,                                                                                                                \
    }

typedef struct {
    volatile long lock;
} arch_rwlock_t;

#define __ARCH_RW_LOCKED         0x80000000
#define __ARCH_RW_UNLOCKED       0

/* FIXME: Need memory barrier for this. */
#define ARCH_RW_LOCK_INIT(_lptr) (_lptr)->lock = __ARCH_RW_UNLOCKED

#define ARCH_RW_LOCK_INITIALIZER                                                                                                                     \
    {                                                                                                                                                \
        .lock = __ARCH_RW_UNLOCKED,                                                                                                                  \
    }

#define ARCH_BITS_PER_LONG      64
#define ARCH_BITS_PER_LONG_LONG 64

#endif /* _ARCH_TYPES_H__ */
