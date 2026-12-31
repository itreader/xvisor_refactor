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
 * @file md5.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief MD5 hash related defines
 *
 * Taken from https://www.fourmilab.ch/md5/md5.tar.gz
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
