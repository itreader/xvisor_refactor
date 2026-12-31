/**
 * @file libs/netstack/lwip/lwip-1.4.1/src/netif/ppp/magic.h
 * @brief 中文简要说明
 */
/*
 * magic.h - PPP Magic Number definitions.
 *
 * Copyright (c) 1989 Carnegie Mellon University.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted
 * provided that the above copyright notice and this paragraph are
 * duplicated in all such forms and that any documentation,
 * advertising materials, and other materials related to such
 * distribution and use acknowledge that the software was developed
 * by Carnegie Mellon University.  The name of the
 * University may not be used to endorse or promote products derived
 * from this software without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, WITHOUT LIMITATION, THE IMPLIED
 * WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR A PARTICULAR PURPOSE.
 *
 * $Id: magic.h,v 1.3 2010/01/18 20:49:43 goldsimon Exp $
 */

#ifndef MAGIC_H
#define MAGIC_H

/* Initialize the magic number generator */
void magicInit(void);

/* Returns the next magic number */
u32_t magic(void);

#endif /* MAGIC_H */
