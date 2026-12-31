/**
 * @file libs/include/libs/stack_trace.h
 * @brief 中文简要说明
 */

#ifndef __STACKTRACE__
#define __STACKTRACE__
#include <vmm_types.h>

struct stack_trace {
    uint32_t  nr_entries;
    uint32_t  max_entries;
    uint64_t *entries;
    int       skip; /* input argument: how many entries to skip */
};

void dump_stack_trace(void);

#endif /* __STACKTRACE__ */
