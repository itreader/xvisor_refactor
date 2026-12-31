/**
 * @file arch/x86/board/common/include/x86_debug_log.h
 * @brief 中文简要说明
 */

#ifndef __X86_DEBUG_LOG_H
#define __X86_DEBUG_LOG_H

enum {
    X86_DEBUG_LOG_LVL_ERR,
    X86_DEBUG_LOG_LVL_INFO,
    X86_DEBUG_LOG_LVL_DEBUG,
    X86_DEBUG_LOG_LVL_VERBOSE
};

#define DECLARE_X86_DEBUG_LOG_SUBSYS_LEVEL(subsys)     int vmm_debug_##subsys##_log_lvl

#define DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(subsys, lvl) DECLARE_X86_DEBUG_LOG_SUBSYS_LEVEL(subsys) __read_mostly = lvl

#define X86_DEBUG_LOG_SUBSYS_LEVEL(subsys)             vmm_debug_##subsys##_log_lvl

#define X86_DEBUG_LOG(subsys, lvl, fmt, args...)                                                                                                     \
    do {                                                                                                                                             \
        extern DECLARE_X86_DEBUG_LOG_SUBSYS_LEVEL(subsys);                                                                                           \
        if (X86_DEBUG_LOG_##lvl <= X86_DEBUG_LOG_SUBSYS_LEVEL(subsys)) {                                                                             \
            vmm_printf(fmt, ##args);                                                                                                                 \
        }                                                                                                                                            \
    } while (0);

#endif
