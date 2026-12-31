/**
 * @file libs/netstack/lwip/port/include/arch/cc.h
 * @brief 中文简要说明
 */

#ifndef __LWIP_CC_H_
#define __LWIP_CC_H_

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

/** Common types */
typedef uint8_t        u8_t;
typedef uint16_t       u16_t;
typedef uint32_t       u32_t;
typedef int8_t         s8_t;
typedef int16_t        s16_t;
typedef int32_t        s32_t;
typedef virtual_addr_t mem_ptr_t;

/** Printf formatting macros */
#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#define SZT_F "u"

/** Endianness macros */
#if !defined(CONFIG_CPU_BE)
#define BYTE_ORDER             LITTLE_ENDIAN
#define LWIP_PLATFORM_BYTESWAP 1
#define LWIP_PLATFORM_HTONS(x) vmm_cpu_to_be16(x)
#define LWIP_PLATFORM_HTONL(x) vmm_cpu_to_be32(x)
#else
#define BYTE_ORDER BIG_ENDIAN
#endif

/** Structure packing macros */
#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_FIELD(x) x
#define PACK_STRUCT_STRUCT   __packed
#define PACK_STRUCT_END

/** Debug macros */
#define LWIP_PLATFORM_DIAG(x)    vmm_printf x
#define LWIP_PLATFORM_ASSERT(x)  vmm_panic(x)

/** Light-weight protection */
#define SYS_ARCH_DECL_PROTECT(x) DEFINE_SPINLOCK(x)
#define SYS_ARCH_PROTECT(x)      vmm_spin_lock(&x)
#define SYS_ARCH_UNPROTECT(x)    vmm_spin_unlock(&x)

/** Use lwIP provided error codes */
#define LWIP_PROVIDE_ERRNO

#define LWIP_ERR_T int

#endif /* __LWIP_CC_H_ */
