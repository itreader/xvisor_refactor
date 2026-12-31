/**
 * @file libs/include/libs/sha256.h
 * @brief 中文简要说明
 */
#ifndef __SHA_256_H_
#define __SHA_256_H_

#include <vmm_types.h>

typedef struct sha256_context {
    uint8_t  data[64];
    uint32_t datalen;
    uint32_t bitlen[2];
    uint32_t state[8];
} sha256_context_t;

#define SHA256_DIGEST_LEN 32
typedef uint8_t sha256_digest_t[SHA256_DIGEST_LEN];

void sha256_init(struct sha256_context *ctx);
void sha256_update(struct sha256_context *ctx, uint8_t data[], uint32_t len);
void sha256_final(sha256_digest_t digest, struct sha256_context *ctx);

#endif /* __SHA_256_H_ */
