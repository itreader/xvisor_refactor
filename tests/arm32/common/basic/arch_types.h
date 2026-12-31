/**
 * @file tests/arm32/common/basic/arch_types.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_TYPES_H__
#define __ARCH_TYPES_H__

typedef char           int8_t;
typedef short          int16_t;
typedef int            int32_t;
typedef unsigned char  uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int   uint32_t;
typedef uint64_t       size_t;
typedef uint32_t bool;
typedef uint64_t ulong;

/** Boolean macros */
#define TRUE         1
#define FALSE        0
#define NULL         ((void *)0)

#define stringify(s) tostring(s)
#define tostring(s)  #s

typedef long long int64_t;
typedef uint64_t  uint64_t;
typedef uint32_t  irq_flags_t;
typedef uint32_t  virtual_addr_t;
typedef uint32_t  virtual_size_t;
typedef uint32_t  physical_addr_t;
typedef uint32_t  physical_size_t;

typedef struct {
    volatile long counter;
} atomic_t;

struct pt_regs {
    uint32_t cpsr;     // Current Program Status
    uint32_t gpr[13];  // R0 - R12
    uint32_t sp;
    uint32_t lr;
    uint32_t pc;
} __attribute((packed));

#define _swab32(x)                                                                                                                                   \
    ((uint32_t)((((uint32_t)(x) & (uint32_t)0x000000ffU) << 24) | (((uint32_t)(x) & (uint32_t)0x0000ff00U) << 8) |                                   \
                (((uint32_t)(x) & (uint32_t)0x00ff0000U) >> 8) | (((uint32_t)(x) & (uint32_t)0xff000000U) >> 24)))

#define _swab64(x)                                                                                                                                   \
    ((uint64_t)((((uint64_t)(x) & (uint64_t)0x00000000000000ffULL) << 56) | (((uint64_t)(x) & (uint64_t)0x000000000000ff00ULL) << 40) |              \
                (((uint64_t)(x) & (uint64_t)0x0000000000ff0000ULL) << 24) | (((uint64_t)(x) & (uint64_t)0x00000000ff000000ULL) << 8) |               \
                (((uint64_t)(x) & (uint64_t)0x000000ff00000000ULL) >> 8) | (((uint64_t)(x) & (uint64_t)0x0000ff0000000000ULL) >> 24) |               \
                (((uint64_t)(x) & (uint64_t)0x00ff000000000000ULL) >> 40) | (((uint64_t)(x) & (uint64_t)0xff00000000000000ULL) >> 56)))

#define cpu_to_be32(x)  _swab32(x)
#define cpu_to_be64(x)  _swab64(x)
#define be32_to_cpu(x)  _swab32(x)
#define be64_to_cpu(x)  _swab64(x)
#define be32_to_cpup(x) _swab32(*(x))

#define max(a, b)       ((a) < (b) ? (b) : (a))

#define PRu64           "%llx"

#endif /* __ARCH_TYPES_H__ */
