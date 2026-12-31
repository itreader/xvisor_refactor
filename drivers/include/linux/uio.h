/**
 * @file drivers/include/linux/uio.h
 * @brief 中文简要说明
 */
#ifndef __LINUX_UIO_H
#define __LINUX_UIO_H

#include <vmm_types.h>

struct kvec {
    void  *iov_base; /* and that should *never* hold a userland pointer */
    size_t iov_len;
};

#endif /* !__LINUX_UIO_H */
