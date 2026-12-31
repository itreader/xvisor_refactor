/**
 * Copyright (c) 2014 Himanshu Chauhan.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file sha256.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief SHA-256 哈希算法的实现
 *
 * Derivative work of
 * https://github.com/B-Con/crypto-algorithms/blob/master/sha256_test.c
 *
 * There is no specific licensing giving in original source.
 */

#include <libs/sha256.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

/* DBL_INT_ADD treats two unsigned ints a and b as one 64-bit integer and adds c to it */
#define DBL_INT_ADD(a, b, c)                                                                                                                         \
    if (a > 0xffffffff - (c))                                                                                                                        \
        ++b;                                                                                                                                         \
    a += c;
#define ROTLEFT(a, b)  (((a) << (b)) | ((a) >> (32 - (b))))
#define ROTRIGHT(a, b) (((a) >> (b)) | ((a) << (32 - (b))))

#define CH(x, y, z)    (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z)   (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)         (ROTRIGHT(x, 2) ^ ROTRIGHT(x, 13) ^ ROTRIGHT(x, 22))
#define EP1(x)         (ROTRIGHT(x, 6) ^ ROTRIGHT(x, 11) ^ ROTRIGHT(x, 25))
#define SIG0(x)        (ROTRIGHT(x, 7) ^ ROTRIGHT(x, 18) ^ ((x) >> 3))
#define SIG1(x)        (ROTRIGHT(x, 17) ^ ROTRIGHT(x, 19) ^ ((x) >> 10))

static uint32_t k[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
                         0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
                         0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
                         0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
                         0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
                         0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
                         0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

/**
 * @brief SHA-256 压缩函数：处理一个 64 字节数据块
 *
 * @details 先把 16 个字节按大端拼成 16 个 32 位字 m[0..15]，再用 SIG1/SIG0
 *          把消息扩展为 64 个 32 位字；随后从 ctx->state 取出 a~h，执行 64 轮
 *          压缩（EP0/EP1/CH/MAJ 与常量表 k[]），最后把 a~h 累加回 ctx->state，
 *          得到更新后的 8 个链值。
 *
 * @param[in,out] ctx SHA-256 上下文，state[] 为 8 个链值
 * @param[in] data 待处理的 64 字节数据块（大端字节序）
 *
 * @note 拼装消息字时写的是 data[j] << 24：uint8_t 会被整型提升为 int，
 *       当该字节 >= 0x80 时左移 24 位超出 int 可表示范围，属有符号溢出
 *       （未定义行为）。属代码现状，本批仅登记不改。
 */
static void sha256_transform(struct sha256_context *ctx, uint8_t data[])
{
    uint32_t a, b, c, d, e, f, g, h, i, j, t1, t2, m[64];

    for (i = 0, j = 0; i < 16; ++i, j += 4) {
        m[i] = (data[j] << 24) | (data[j + 1] << 16) | (data[j + 2] << 8) | (data[j + 3]);
    }

    for (; i < 64; ++i) {
        m[i] = SIG1(m[i - 2]) + m[i - 7] + SIG0(m[i - 15]) + m[i - 16];
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (i = 0; i < 64; ++i) {
        t1 = h + EP1(e) + CH(e, f, g) + k[i] + m[i];
        t2 = EP0(a) + MAJ(a, b, c);
        h  = g;
        g  = f;
        f  = e;
        e  = d + t1;
        d  = c;
        c  = b;
        b  = a;
        a  = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

/**
 * @brief 初始化 SHA-256 计算上下文
 *
 * @details 把缓冲区长度 datalen 与 64 位比特计数 bitlen[0]（低 32 位）、
 *          bitlen[1]（高 32 位）清零，并把 8 个状态字 state[] 置为 SHA-256
 *          规范规定的初始常量。
 *
 * @param[out] ctx 待初始化的 SHA-256 上下文
 */
void sha256_init(struct sha256_context *ctx)
{
    ctx->datalen   = 0;
    ctx->bitlen[0] = 0;
    ctx->bitlen[1] = 0;
    ctx->state[0]  = 0x6a09e667;
    ctx->state[1]  = 0xbb67ae85;
    ctx->state[2]  = 0x3c6ef372;
    ctx->state[3]  = 0xa54ff53a;
    ctx->state[4]  = 0x510e527f;
    ctx->state[5]  = 0x9b05688c;
    ctx->state[6]  = 0x1f83d9ab;
    ctx->state[7]  = 0x5be0cd19;
}

/**
 * @brief 把一段数据追加到 SHA-256 摘要计算中
 *
 * @details 逐字节写入上下文的 64 字节缓冲区，datalen 累加；每当缓冲区凑满
 *          64 字节就调用一次 sha256_transform()，用 DBL_INT_ADD 把 64 位比特
 *          计数加 512，并把 datalen 归零。
 *
 * @param[in,out] ctx SHA-256 计算上下文
 * @param[in] data 待处理的数据
 * @param[in] len 数据长度（字节）
 */
void sha256_update(struct sha256_context *ctx, uint8_t data[], uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len; ++i) {
        ctx->data[ctx->datalen] = data[i];
        ctx->datalen++;

        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            DBL_INT_ADD(ctx->bitlen[0], ctx->bitlen[1], 512);
            ctx->datalen = 0;
        }
    }
}

/**
 * @brief 结束计算并输出 32 字节 SHA-256 摘要
 *
 * @details 追加 0x80 后补零：datalen 小于 56 时补到第 56 字节，否则先把当前块
 *          补满并做一次变换、再清零下一块的第 0~55 字节；随后把消息总比特数
 *          以大端写入 data[56..63]，再做一次变换；最后把 8 个状态字按大端
 *          顺序（每次右移 24/16/8/0 位）逐字节填入 digest，共 32 字节。
 *
 * @param[out] digest 输出的 32 字节摘要缓冲区（SHA256_DIGEST_LEN 字节）
 * @param[in,out] ctx SHA-256 计算上下文
 */
void sha256_final(sha256_digest_t digest, struct sha256_context *ctx)
{
    uint32_t i;
    uint8_t *hash = (uint8_t *)digest;

    i             = ctx->datalen;

    // Pad whatever data is left in the buffer.
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;

        while (i < 56) {
            ctx->data[i++] = 0x00;
        }
    } else {
        ctx->data[i++] = 0x80;

        while (i < 64) {
            ctx->data[i++] = 0x00;
        }

        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }

    // Append to the padding the total message's length in bits and transform.
    DBL_INT_ADD(ctx->bitlen[0], ctx->bitlen[1], ctx->datalen * 8);
    ctx->data[63] = ctx->bitlen[0];
    ctx->data[62] = ctx->bitlen[0] >> 8;
    ctx->data[61] = ctx->bitlen[0] >> 16;
    ctx->data[60] = ctx->bitlen[0] >> 24;
    ctx->data[59] = ctx->bitlen[1];
    ctx->data[58] = ctx->bitlen[1] >> 8;
    ctx->data[57] = ctx->bitlen[1] >> 16;
    ctx->data[56] = ctx->bitlen[1] >> 24;
    sha256_transform(ctx, ctx->data);

    // Since this implementation uses little endian byte ordering and SHA uses big endian,
    // reverse all the bytes when copying the final state to the output hash.
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < 4; ++i) {
        hash[i]      = (ctx->state[0] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 4]  = (ctx->state[1] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 8]  = (ctx->state[2] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 12] = (ctx->state[3] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 16] = (ctx->state[4] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 20] = (ctx->state[5] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 24] = (ctx->state[6] >> (24 - i * 8)) & 0x000000ff;
        hash[i + 28] = (ctx->state[7] >> (24 - i * 8)) & 0x000000ff;
    }
}
