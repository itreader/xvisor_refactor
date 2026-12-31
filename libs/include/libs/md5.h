/**
 * @file libs/include/libs/md5.h
 * @brief 中文简要说明
 */
#ifndef __MD5_H
#define __MD5_H

#include <vmm_types.h>

typedef struct md5_context {
    uint32_t buf[4];
    uint32_t bits[2];
    uint8_t  in[64];
} md5_context_t;

extern void md5_init(struct md5_context *ctxt);
extern void md5_update(struct md5_context *ctx, uint8_t *buf, uint32_t len);
extern void md5_final(uint8_t digest[16], struct md5_context *ctx);
extern void md5_transform(uint32_t buf[4], uint32_t in[16]);

#endif /* !__MD5_H */
