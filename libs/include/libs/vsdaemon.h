/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file vsdaemon.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief vserial 守护进程库接口
 */

#ifndef __VSDAEMON_H__
#define __VSDAEMON_H__

#include <libs/list.h>
#include <vio/vmm_vserial.h>
#include <vmm_limits.h>
#include <vmm_threads.h>
#include <vmm_types.h>

#define VSDAEMON_IPRIORITY (VMM_VSERIAL_IPRIORITY + 1)

struct vsdaemon;

struct vsdaemon_transport {
    /* list head */
    double_list_t head;

    /* usage count */
    uint32_t use_count;

    /* transport name */
    char name[VMM_FIELD_NAME_SIZE];

    /* operations */
    int (*setup)(struct vsdaemon *vsd, int argc, char **argv);
    void (*cleanup)(struct vsdaemon *vsd);
    int (*main_loop)(struct vsdaemon *vsd);
    void (*receive_char)(struct vsdaemon *vsd, uint8_t ch);
};

struct vsdaemon {
    /* list head */
    double_list_t head;

    /* daemon name */
    char name[VMM_FIELD_NAME_SIZE];

    /* transport pointer */
    struct vsdaemon_transport *trans;

    /* vserial port */
    struct vmm_vserial *vser;

    /* underlying thread */
    vmm_thread_t *thread;

    /* transport specific data */
    void *trans_data;
};

/**
 * @brief 设置 vsdaemon 的传输层私有数据
 *
 * @param[out] vsd  守护进程实例，为 NULL 时直接返回
 * @param[in]  data 传输层私有数据指针
 */
static inline void vsdaemon_transport_set_data(struct vsdaemon *vsd, void *data)
{
    if (vsd) {
        vsd->trans_data = data;
    }
}

/**
 * @brief 获取 vsdaemon 的传输层私有数据
 *
 * @param[in] vsd 守护进程实例
 *
 * @return 传输层私有数据指针；vsd 为 NULL 时返回 NULL
 */
static inline void *vsdaemon_transport_get_data(struct vsdaemon *vsd)
{
    return (vsd) ? vsd->trans_data : NULL;
}

/** Register vsdaemon transport */
int vsdaemon_transport_register(struct vsdaemon_transport *trans);

/** Unregister vsdaemon transport */
int vsdaemon_transport_unregister(struct vsdaemon_transport *trans);

/** Get vsdaemon transport based on index */
struct vsdaemon_transport *vsdaemon_transport_get(int index);

/** Count vsdaemon transports */
uint32_t vsdaemon_transport_count(void);

/** Create vsdaemon instance */
int vsdaemon_create(const char *transport_name, const char *vserial_name, const char *daemon_name, int argc, char **argv);

/** Destroy vsdaemon instance */
int vsdaemon_destroy(const char *daemon_name);

/** Get vsdaemon based on index */
struct vsdaemon *vsdaemon_get(int index);

/** Count vsdaemon instances */
uint32_t vsdaemon_count(void);

#endif /* __VSDAEMON_H__ */
