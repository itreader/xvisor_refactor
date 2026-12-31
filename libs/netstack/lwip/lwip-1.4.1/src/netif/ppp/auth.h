/**
 * @file libs/netstack/lwip/lwip-1.4.1/src/netif/ppp/auth.h
 * @brief 中文简要说明
 */
/*
 * pppd.h - PPP daemon global declarations.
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
 */

#ifndef AUTH_H
#define AUTH_H

/***********************
*** PUBLIC FUNCTIONS ***
***********************/

/* we are starting to use the link */
void link_required(int);

/* we are finished with the link */
void link_terminated(int);

/* the LCP layer has left the Opened state */
void link_down(int);

/* the link is up; authenticate now */
void link_established(int);

/* a network protocol has come up */
void np_up(int, u16_t);

/* a network protocol has gone down */
void np_down(int, u16_t);

/* a network protocol no longer needs link */
void np_finished(int, u16_t);

/* peer failed to authenticate itself */
void auth_peer_fail(int, u16_t);

/* peer successfully authenticated itself */
void auth_peer_success(int, u16_t, char *, int);

/* we failed to authenticate ourselves */
void auth_withpeer_fail(int, u16_t);

/* we successfully authenticated ourselves */
void auth_withpeer_success(int, u16_t);

/* check authentication options supplied */
void auth_check_options(void);

/* check what secrets we have */
void auth_reset(int);

/* Check peer-supplied username/password */
uint8_t check_passwd(int, char *, int, char *, int, char **, int *);

/* get "secret" for chap */
int get_secret(int, char *, char *, char *, int *, int);

/* check if IP address is authorized */
int auth_ip_addr(int, u32_t);

/* check if IP address is unreasonable */
int bad_ip_adrs(u32_t);

#endif /* AUTH_H */
