/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file libauth.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief 用户认证实现
 */

#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_error.h>
#include <vmm_heap.h>

#ifdef CONFIG_LIBAUTH_DEFAULT_USER
extern const char     libs_common_libauth_passwd_data_start[];
extern const uint64_t libs_common_libauth_passwd_data_size;
#endif

#ifdef CONFIG_LIBAUTH_USE_MD5_PASSWD
#include <libs/md5.h>
typedef uint8_t hash_digest_t[16];
#define HASH_LEN 16
#endif

#if CONFIG_LIBAUTH_USE_SHA256_PASSWD
#include <libs/sha256.h>
typedef sha256_digest_t hash_digest_t;
#define HASH_LEN SHA256_DIGEST_LEN
#endif

/* Current user */
#define VFS_LOAD_BUF_SZ 256

/**
 * @brief 把十六进制摘要字符串解析成二进制摘要
 *
 * @details 先逐字符校验必须是十六进制数字 (0-9、a-f、A-F),
 *          再每两个字符合并为一个字节写入 digest。
 *
 * @param[in] digest_str 十六进制摘要字符串
 * @param[in] digest_str_len 字符串长度
 * @param[out] digest 输出的二进制摘要缓冲区
 * @param[in] dlen 输出缓冲区的字节容量
 *
 * @return VMM_OK 表示解析成功, 否则返回 VMM_ERR_FAIL
 *
 * @note 未校验 digest_str_len 是否为偶数, 为奇数时会读取 digest_str[i+1]
 *       越过字符串末尾; 容量不足时也是先写入部分字节再报错。
 *       属代码现状，本批仅登记不改。
 */

static int string_to_digest(const char *digest_str, size_t digest_str_len, uint8_t *digest, uint32_t dlen)
{
    int     i, j;
    uint8_t dval;

    /* Convert to lower and validate */
    for (i = 0; i < digest_str_len; i++) {
        if (!isalnum(digest_str[i])) {
            return VMM_ERR_FAIL;
        }

        if (isalpha(digest_str[i])) {
            if ((tolower(digest_str[i]) < 'a') || (tolower(digest_str[i]) > 'f')) {
                return VMM_ERR_FAIL;
            }
        }
    }

    for (i = 0, j = 0; i < digest_str_len; j++, i += 2) {
        dval = 0;

        if (isalpha(digest_str[i])) {
            dval = (((tolower(digest_str[i]) - 'a') + 10) << 4);
        } else {
            dval = (digest_str[i] - '0') << 4;
        }

        if (isalpha(digest_str[i + 1])) {
            dval |= ((tolower(digest_str[i + 1]) - 'a') + 10);
        } else {
            dval |= (digest_str[i + 1] - '0');
        }

        if (j < dlen) {
            digest[j] = dval;
        } else {
            /* digest buffer can't be smaller than
               required: better fail */
            return VMM_ERR_FAIL;
        }
    }

    return VMM_OK;
}

/**
 * @brief 从一条口令记录中取出指定用户的摘要
 *
 * @details 记录以 ':' 分隔, 首字段为用户名, 紧随其后的字段是该用户的
 *          十六进制摘要; 用户名命中后把后续字段交给 string_to_digest() 解析。
 *
 * @param[in,out] auth_entry 口令记录缓冲区, 会被 strtok_r() 就地切分
 * @param[in] user 待匹配的用户名
 * @param[out] dst_hash 输出摘要缓冲区
 * @param[in] dst_len 输出缓冲区容量
 *
 * @return VMM_OK 表示找到并成功解析, 否则返回 VMM_ERR_FAIL
 *
 * @note 用户名比较为 strncmp(auth_entry, user, auth_tok_len), 只比较记录
 *       字段长度个字符, 当字段比 user 短时 (例如记录写成 "roo") 也会被判
 *       为匹配, 存在认证绕过风险。属代码现状，本批仅登记不改。
 */

static int process_auth_entry(char *auth_entry, const char *user, uint8_t *dst_hash, uint32_t dst_len)
{
    char       *auth_token, *auth_save;
    const char *auth_delim = ":";
    uint32_t    centry = 0, found = 0, auth_tok_len;

    for (auth_token = strtok_r(auth_entry, auth_delim, &auth_save); auth_token; auth_token = strtok_r(NULL, auth_delim, &auth_save)) {
        auth_tok_len = strlen(auth_token);

        if (!centry) {
            if (!strncmp(auth_entry, user, auth_tok_len)) {
                found = 1;
            }
        } else {
            if (found) {
                return string_to_digest(auth_token, strlen(auth_token), dst_hash, dst_len);
            }
        }

        centry++;
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 在口令文件中查找指定用户的摘要
 *
 * @details 打开 CONFIG_LIBAUTH_FILE 指向的普通文件, 按 256 字节分块读取,
 *          块尾不完整的行通过回退文件偏移留到下一块重读, 然后逐行跳过
 *          以 '#' 开头的注释行, 交给 process_auth_entry() 解析。
 *
 * @param[in] user 用户名
 * @param[out] dst_hash 输出摘要缓冲区
 * @param[in] dst_len 输出缓冲区容量
 *
 * @return 找到并解析成功时返回 VMM_OK, 否则返回 VMM_ERR_FAIL
 *
 * @note 匹配成功时直接返回而未调用 vfs_close(fd), 会泄漏文件描述符;
 *       另外若整块数据中没有换行符, 回溯循环会让 end 下溢并访问 buf[-1]。
 *       属代码现状，本批仅登记不改。
 */

static int get_user_hash(const char *user, uint8_t *dst_hash, uint32_t dst_len)
{
    int         fd, rc;
    uint32_t    len;
    size_t      buf_rd;
    char        buf[VFS_LOAD_BUF_SZ];
    struct stat st;
    uint32_t    tok_len;
    char       *token, *save;
    const char *delim = "\n";
    uint32_t    end, cleanup = 0;
    const char *path = CONFIG_LIBAUTH_FILE;

    fd               = vfs_open(path, O_RDONLY, 0);

    if (fd < 0) {
        return VMM_ERR_FAIL;
    }

    rc = vfs_fstat(fd, &st);

    if (rc) {
        vfs_close(fd);
        return VMM_ERR_FAIL;
    }

    if (!(st.st_mode & S_IFREG)) {
        vfs_close(fd);
        return VMM_ERR_FAIL;
    }

    len = st.st_size;

    while (len) {
        memset(buf, 0, sizeof(buf));

        buf_rd = (len < VFS_LOAD_BUF_SZ) ? len : VFS_LOAD_BUF_SZ;
        buf_rd = vfs_read(fd, buf, buf_rd);

        if (buf_rd < 1) {
            break;
        }

        end = buf_rd - 1;

        while (buf[end] != '\n') {
            buf[end] = 0;
            end--;
            cleanup++;
        }

        if (cleanup) {
            vfs_lseek(fd, (buf_rd - cleanup), SEEK_SET);
            cleanup = 0;
        }

        for (token = strtok_r(buf, delim, &save); token; token = strtok_r(NULL, delim, &save)) {
            tok_len = strlen(token);

            if (*token != '#' && *token != '\n') {
                if (process_auth_entry(token, user, dst_hash, dst_len) == VMM_OK) {
                    return VMM_OK;
                }
            }

            len -= (tok_len + 1);
        }
    }

    rc = vfs_close(fd);

    if (rc) {
        return VMM_ERR_FAIL;
    }

    return VMM_ERR_FAIL;
}

#if CONFIG_LIBAUTH_USE_MD5_PASSWD
/**
 * @brief 用 MD5 计算字符串的摘要
 *
 * @param[in] str 以 '\0' 结尾的待摘要字符串
 * @param[out] sig 输出的 16 字节 MD5 摘要
 *
 * @note 仅在 CONFIG_LIBAUTH_USE_MD5_PASSWD 配置下参与编译。
 */

static void calculate_hash(char *str, hash_digest_t sig)
{
    struct md5_context md5c;

    md5_init(&md5c);
    md5_update(&md5c, (uint8_t *)str, strlen(str));
    md5_final(sig, &md5c);
}
#elif CONFIG_LIBAUTH_USE_SHA256_PASSWD
/**
 * @brief 用 SHA-256 计算字符串的摘要
 *
 * @param[in] str 以 '\0' 结尾的待摘要字符串
 * @param[out] sig 输出的 SHA-256 摘要
 *
 * @note 仅在 CONFIG_LIBAUTH_USE_SHA256_PASSWD 配置下参与编译。
 */

static void calculate_hash(char *str, hash_digest_t sig)
{
    struct sha256_context sha256c;

    sha256_init(&sha256c);
    sha256_update(&sha256c, (uint8_t *)str, strlen(str));
    sha256_final(sig, &sha256c);
}
#else
#error "No hash selected for password hashing."
#endif

/**
 * @brief 校验用户名与明文口令是否匹配
 *
 * @details 先对口令做哈希, 然后依次尝试内置默认用户摘要和口令文件中
 *          该用户的摘要, 逐字节比较两者是否一致。
 *
 * @param[in] user 用户名
 * @param[in] passwd 待校验的明文口令
 *
 * @return 匹配时返回 VMM_OK, 否则返回 VMM_ERR_FAIL
 *
 * @note 默认用户名的比较同样只比较 strlen(user) 个字符, 用户名比默认
 *       用户名短时也可能命中; 摘要比较为逐字节提前返回, 存在时序差异。
 *       属代码现状，本批仅登记不改。
 */

int authenticate_user(const char *user, char *passwd)
{
    hash_digest_t passwd_sig, match_against;
    int           i;

    calculate_hash(passwd, passwd_sig);

    memset(match_against, 0, sizeof(match_against));

#if CONFIG_LIBAUTH_DEFAULT_USER

    if (!strncmp(user, CONFIG_LIBAUTH_DEFAULT_USERNAME, strlen(user))) {
        if (string_to_digest(
                libs_common_libauth_passwd_data_start, libs_common_libauth_passwd_data_size, (uint8_t *)&match_against, sizeof(match_against)) !=
            VMM_OK) {
            return VMM_ERR_FAIL;
        }

        for (i = 0; i < HASH_LEN; i++) {
            if (match_against[i] != passwd_sig[i]) {
                return VMM_ERR_FAIL;
            }
        }

        return VMM_OK;
    }

#endif

    if (get_user_hash(user, (uint8_t *)&match_against, sizeof(match_against)) == VMM_OK) {
        for (i = 0; i < HASH_LEN; i++) {
            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (match_against[i] != passwd_sig[i]) {
                return VMM_ERR_FAIL;
            }
        }

        return VMM_OK;
    }

    return VMM_ERR_FAIL;
}
