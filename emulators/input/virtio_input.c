/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file virtio_input.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于VirtIO的虚拟输入设备模拟器，向客户机提供键盘与鼠标事件。
 */

#include <libs/stringlib.h>
#include <vio/vmm_keymaps.h>
#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_input.h>
#include <vio/vmm_virtual_input.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/* For defines related to linux-style event types and events */
#include <drv/input.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define MODULE_DESC               "VirtIO Input Emulator"
#define MODULE_AUTHOR             "Anup Patel"
#define MODULE_LICENSE            "GPL"
#define MODULE_IPRIORITY          (VMM_VIRTIO_IPRIORITY + VMM_VINPUT_IPRIORITY + 1)
#define MODULE_INIT               virtio_input_init
#define MODULE_EXIT               virtio_input_exit

/** @brief 虚拟队列深度（每队列描述符数） */
#define VIRTIO_INPUT_QUEUE_SIZE   128
/** @name 虚拟队列索引
 * @{
 */
#define VIRTIO_INPUT_EVENT_QUEUE  0   /**< 事件队列：宿主向客户机投递输入事件 */
#define VIRTIO_INPUT_STATUS_QUEUE 1   /**< 状态队列：客户机向宿主发送LED等状态事件 */
#define VIRTIO_INPUT_NUM_QUEUES   2   /**< 队列总数 */
/** @} */

/**
 * @brief VirtIO输入设备私有数据
 */
struct virtio_input_device {
    struct vmm_virtio_device *vdev; /**< 对应的VirtIO设备实例 */

    struct vmm_virtio_queue vqs[VIRTIO_INPUT_NUM_QUEUES]; /**< 事件/状态两个虚拟队列 */
    struct vmm_virtio_iovec event_iov[VIRTIO_INPUT_QUEUE_SIZE];  /**< 事件队列描述符散聚段缓存 */
    struct vmm_virtio_iovec status_iov[VIRTIO_INPUT_QUEUE_SIZE]; /**< 状态队列描述符散聚段缓存 */
    uint64_t                features; /**< 客户机已协商特性位图 */

    struct vmm_virtio_input_config config; /**< 对客户机可见的配置空间 */

    vmm_spinlock_t event_lock;             /**< 保护事件构造与投递的自旋锁 */
    int            event_vkeycode_offset;  /**< 扩展扫描码（EMUL0前缀）键码偏移 */
    int            event_buttons_state;    /**< 鼠标按键上次状态掩码 */

    struct vmm_vkeyboard *vkbd; /**< 关联的虚拟键盘设备 */
    struct vmm_vmouse    *vmou; /**< 关联的虚拟鼠标设备 */
};

/**
 * @brief 获取宿主端（虚拟后端）支持的特性位
 * @param dev VirtIO设备指针（未使用）
 * @return 64位特性掩码，包含VIRTIO_F_VERSION_1与RING_F_EVENT_IDX
 * @details RING_F_INDIRECT_DESC暂未启用（位于禁用分支中）。
 */
static uint64_t virtio_input_get_host_features(struct vmm_virtio_device *dev)
{
    return 1ULL << VMM_VIRTIO_F_VERSION_1 | 1UL << VMM_VIRTIO_RING_F_EVENT_IDX;
#if 0
    | 1UL << VMM_VIRTIO_RING_F_INDIRECT_DESC;
#endif
}

/**
 * @brief 记录客户机驱动协商的特性位
 * @param dev      VirtIO设备指针
 * @param select   特性字序号（0或1，选择64位特性的低/高32位；更大值直接返回）
 * @param features 该32位字的客户机特性位
 */
static void virtio_input_set_guest_features(struct vmm_virtio_device *dev, uint32_t select, uint32_t features)
{
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s select=%d features=0x%x\n", __func__, dev->name, select, features);

    if (1 < select) {
        return;
    }

    videv->features &= ~((uint64_t)UINT_MAX << (select * 32));
    videv->features |= ((uint64_t)features << (select * 32));
}

/**
 * @brief 建立（初始化）指定虚拟队列
 * @param dev       VirtIO设备指针
 * @param vq        虚拟队列索引（仅事件队列0或状态队列1有效）
 * @param page_size 客户机页大小
 * @param align     环形缓冲对齐要求
 * @param pfn       队列环形缓冲所在客户机物理页号
 * @return 成功返回VMM_OK；队列索引非法返回VMM_ERR_INVALID，否则为建立错误码
 */
static int virtio_input_init_vq(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn)
{
    int                         rc;
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s vq=%d page_size=0x%x align=0x%x pfn=0x%x\n", __func__, dev->name, vq, page_size, align, pfn);

    switch (vq) {
        case VIRTIO_INPUT_EVENT_QUEUE:
        case VIRTIO_INPUT_STATUS_QUEUE:
            rc = vmm_virtio_queue_setup(&videv->vqs[vq], dev->guest, pfn, page_size, VIRTIO_INPUT_QUEUE_SIZE, align);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief 获取虚拟队列环形缓冲的客户机物理页号
 * @param dev VirtIO设备指针
 * @param vq  虚拟队列索引
 * @return 队列索引合法时返回该队列的PFN（或错误码）；非法索引返回VMM_ERR_INVALID
 */
static int virtio_input_get_pfn_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                         rc;
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s vq=%d\n", __func__, dev->name, vq);

    switch (vq) {
        case VIRTIO_INPUT_EVENT_QUEUE:
        case VIRTIO_INPUT_STATUS_QUEUE:
            rc = vmm_virtio_queue_guest_pfn(&videv->vqs[vq]);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief 获取虚拟队列深度
 * @param dev VirtIO设备指针（未使用）
 * @param vq  虚拟队列索引
 * @return 合法索引返回VIRTIO_INPUT_QUEUE_SIZE，非法索引返回0
 */
static int virtio_input_get_size_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int rc;

    DPRINTF("%s: dev=%s vq=%d\n", __func__, dev->name, vq);

    switch (vq) {
        case VIRTIO_INPUT_EVENT_QUEUE:
        case VIRTIO_INPUT_STATUS_QUEUE:
            rc = VIRTIO_INPUT_QUEUE_SIZE;
            break;

        default:
            rc = 0;
            break;
    };

    return rc;
}

/**
 * @brief 设置虚拟队列深度
 * @param dev  VirtIO设备指针（未使用）
 * @param vq   虚拟队列索引（未使用）
 * @param size 请求的队列深度
 * @return 直接返回传入的size（不支持动态调整，队列深度固定）
 */
static int virtio_input_set_size_vq(struct vmm_virtio_device *dev, uint32_t vq, int size)
{
    DPRINTF("%s: dev=%s vq=%d size=%d\n", __func__, dev->name, vq, size);

    /* FIXME: dynamic */
    return size;
}

/**
 * @brief 将输入事件数组逐条写入客户机事件队列
 * @param videv        VirtIO输入设备私有数据
 * @param events       待写入的输入事件数组
 * @param events_count 事件条数
 * @details 逐条取出可用描述符并写入一个事件，取iovec失败、描述符为空或
 *          写入长度不足时提前返回；循环结束后若队列要求信号则通知客户机。
 * @note 调用前必须持有videv->event_lock。
 */
static void __virtio_input_do_events(struct virtio_input_device *videv, struct vmm_virtio_input_event *events, int events_count)
{
    uint16_t                  head;
    int                       rc, i = 0;
    uint32_t                  iov_cnt, total_len, wr_len;
    struct vmm_virtio_device *dev = videv->vdev;
    struct vmm_virtio_queue  *vq  = &videv->vqs[VIRTIO_INPUT_EVENT_QUEUE];
    struct vmm_virtio_iovec  *iov = videv->event_iov;

    DPRINTF("%s: dev=%s events_count=%d\n", __func__, dev->name, events_count);

    while ((i < events_count) && vmm_virtio_queue_available(vq)) {
        head = iov_cnt = total_len = wr_len = 0;

        rc                                  = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf(
                "%s: failed to get iovec for event[%d] "
                "(error %d)\n",
                __func__, i, rc);
            return;
        }

        DPRINTF("%s: dev=%s iov_cnt=%d total_len=%d\n", __func__, dev->name, iov_cnt, total_len);

        if (iov_cnt == 0) {
            vmm_printf("%s: empty iovec for event[%d]\n", __func__, i);
            return;
        }

        wr_len = vmm_virtio_buf_to_iovec_write(dev, iov, iov_cnt, &events[i], sizeof(*events));

        if (wr_len != sizeof(*events)) {
            vmm_printf("%s: failed to write event[%d]\n", __func__, i);
            return;
        }

        vmm_virtio_queue_set_used_elem(vq, head, wr_len);

        i++;
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, VIRTIO_INPUT_EVENT_QUEUE);
    }
}

/**
 * @brief 键盘事件回调（注册给虚拟键盘设备）
 * @param vkbd     虚拟键盘指针
 * @param vkeycode 扫描码（含SCANCODE_EMUL0扩展前缀与SCANCODE_UP释放位）
 * @param vkey     虚拟键值（仅用于调试输出，不参与事件构造）
 * @details 将扫描码折算为EV_KEY事件（按下置1、释放置0）并追加EV_SYN事件后
 *          写入事件队列；遇到EMUL0前缀时仅记录扩展键码偏移。
 */
static void virtio_input_keyboard_event(struct vmm_vkeyboard *vkbd, int vkeycode, int vkey)
{
    irq_flags_t                   flags;
    int                           vkeyvalue, cnt = 0;
    struct vmm_virtio_input_event events[2];
    struct virtio_input_device   *videv = vmm_vkeyboard_private(vkbd);

    DPRINTF("%s: dev=%s vkeycode=0x%x vkey=%d\n", __func__, videv->vdev->name, vkeycode, vkey);

    vmm_spin_lock_irq_save(&videv->event_lock, flags);

    if (vkeycode == SCANCODE_EMUL0) {
        videv->event_vkeycode_offset = SCANCODE_KEYCODEMASK + 1;
        goto done;
    }

    vkeyvalue = (vkeycode & SCANCODE_UP) ? 0 : 1;
    vkeycode  = vkeycode & SCANCODE_KEYCODEMASK;
    vkeycode += videv->event_vkeycode_offset;
    videv->event_vkeycode_offset = 0;

    events[cnt].type             = vmm_cpu_to_le16(EV_KEY);
    events[cnt].code             = vmm_cpu_to_le16((uint16_t)vkeycode);
    events[cnt].value            = vmm_cpu_to_le32((uint32_t)vkeyvalue);
    cnt++;

    events[cnt].type  = vmm_cpu_to_le16(EV_SYN);
    events[cnt].code  = 0;
    events[cnt].value = 0;
    cnt++;

    __virtio_input_do_events(videv, events, cnt);

done:
    vmm_spin_unlock_irq_restore(&videv->event_lock, flags);
}

/**
 * @brief 鼠标事件回调（注册给虚拟鼠标设备）
 * @param vmou          虚拟鼠标指针
 * @param dx            水平位移
 * @param dy            垂直位移
 * @param dz            滚轮位移
 * @param buttons_state 当前按键状态掩码
 * @details 先按dx/dy/dz生成EV_REL位移事件；与上次状态比较，对发生变化的
 *          左/中/右键分别生成EV_KEY事件并记录新按键状态；最后追加EV_SYN
 *          事件统一写入事件队列。
 */
static void virtio_input_mouse_event(struct vmm_vmouse *vmou, int dx, int dy, int dz, int buttons_state)
{
    uint32_t                      value;
    irq_flags_t                   flags;
    int                           buttons_change, cnt = 0;
    struct vmm_virtio_input_event events[7];
    struct virtio_input_device   *videv = vmm_vmouse_private(vmou);

    DPRINTF("%s: dev=%s dx=%d dy=%d dz=%d buttons_state=%d\n", __func__, videv->vdev->name, dx, dy, dz, buttons_state);

    vmm_spin_lock_irq_save(&videv->event_lock, flags);

    events[cnt].type  = vmm_cpu_to_le16(EV_REL);
    events[cnt].code  = vmm_cpu_to_le16(REL_X);
    events[cnt].value = vmm_cpu_to_le32((uint32_t)dx);
    cnt++;

    events[cnt].type  = vmm_cpu_to_le16(EV_REL);
    events[cnt].code  = vmm_cpu_to_le16(REL_Y);
    events[cnt].value = vmm_cpu_to_le32((uint32_t)dy);
    cnt++;

    events[cnt].type  = vmm_cpu_to_le16(EV_REL);
    events[cnt].code  = vmm_cpu_to_le16(REL_Z);
    events[cnt].value = vmm_cpu_to_le32((uint32_t)dz);
    cnt++;

    buttons_change = videv->event_buttons_state ^ buttons_state;

    if (buttons_change) {
        if (buttons_change & VMM_MOUSE_LBUTTON) {
            value             = (buttons_state & VMM_MOUSE_LBUTTON) ? 1 : 0;
            events[cnt].type  = vmm_cpu_to_le16(EV_KEY);
            events[cnt].code  = vmm_cpu_to_le16(BTN_LEFT);
            events[cnt].value = vmm_cpu_to_le32(value);
            cnt++;
        }

        if (buttons_change & VMM_MOUSE_MBUTTON) {
            value             = (buttons_state & VMM_MOUSE_MBUTTON) ? 1 : 0;
            events[cnt].type  = vmm_cpu_to_le16(EV_KEY);
            events[cnt].code  = vmm_cpu_to_le16(BTN_MIDDLE);
            events[cnt].value = vmm_cpu_to_le32(value);
            cnt++;
        }

        if (buttons_change & VMM_MOUSE_RBUTTON) {
            value             = (buttons_state & VMM_MOUSE_RBUTTON) ? 1 : 0;
            events[cnt].type  = vmm_cpu_to_le16(EV_KEY);
            events[cnt].code  = vmm_cpu_to_le16(BTN_RIGHT);
            events[cnt].value = vmm_cpu_to_le32(value);
            cnt++;
        }

        videv->event_buttons_state = buttons_state;
    }

    events[cnt].type  = vmm_cpu_to_le16(EV_SYN);
    events[cnt].code  = 0;
    events[cnt].value = 0;
    cnt++;

    __virtio_input_do_events(videv, events, cnt);

    vmm_spin_unlock_irq_restore(&videv->event_lock, flags);
}

/**
 * @brief 处理客户机经状态队列发来的输入状态事件
 * @param dev    VirtIO设备指针
 * @param videv  VirtIO输入设备私有数据
 * @details 逐个读取状态队列描述符中的事件；对EV_LED事件按LED_NUML/CAPSL/SCROLLL
 *          映射到数字/大写/滚动锁定LED掩码并置位或清零，结束时更新虚拟键盘
 *          LED状态，回填已用链并在需要时通知客户机。
 */
static void virtio_input_do_status(struct vmm_virtio_device *dev, struct virtio_input_device *videv)
{
    uint16_t                      head;
    int                           rc, ledstate, ledmask;
    uint32_t                      i, iov_cnt, total_len, rd_len;
    struct vmm_virtio_queue      *vq  = &videv->vqs[VIRTIO_INPUT_STATUS_QUEUE];
    struct vmm_virtio_iovec      *iov = videv->status_iov;
    struct vmm_virtio_input_event event;

    DPRINTF("%s: dev=%s\n", __func__, dev->name);

    ledstate = vmm_vkeyboard_get_ledstate(videv->vkbd);

    while (vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        DPRINTF("%s: dev=%s iov_cnt=%d total_len=%d\n", __func__, dev->name, iov_cnt, total_len);

        for (i = 0; i < iov_cnt; i++) {
            rd_len = vmm_virtio_iovec_to_buf_read(dev, &iov[i], 1, &event, sizeof(event));

            if (rd_len != sizeof(event)) {
                vmm_printf("%s: failed to read event%d\n", __func__, i);
                continue;
            }

            event.type  = vmm_le16_to_cpu(event.type);
            event.code  = vmm_le16_to_cpu(event.code);
            event.value = vmm_le16_to_cpu(event.value);

            DPRINTF("%s: dev=%s type=0x%x code=0x%x value=0x%x\n", __func__, dev->name, event.type, event.code, event.value);

            if (event.type == EV_LED) {
                switch (event.code) {
                    case LED_NUML:
                        ledmask = VMM_NUM_LOCK_LED;
                        break;

                    case LED_CAPSL:
                        ledmask = VMM_CAPS_LOCK_LED;
                        break;

                    case LED_SCROLLL:
                        ledmask = VMM_SCROLL_LOCK_LED;
                        break;

                    default:
                        ledmask = 0;
                        break;
                }

                if (event.value) {
                    ledstate |= ledmask;
                } else {
                    ledstate &= ~ledmask;
                }
            }
        }

        vmm_virtio_queue_set_used_elem(vq, head, total_len);
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, VIRTIO_INPUT_STATUS_QUEUE);
    }

    vmm_vkeyboard_set_ledstate(videv->vkbd, ledstate);
}

/**
 * @brief 客户机敲击（kick）指定虚拟队列的处理入口
 * @param dev VirtIO设备指针
 * @param vq  虚拟队列索引
 * @return 状态队列索引返回VMM_OK（已处理状态事件）；其余索引（含事件队列）返回VMM_ERR_INVALID
 */
static int virtio_input_notify_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                         rc    = VMM_OK;
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s vq=%d\n", __func__, dev->name, vq);

    switch (vq) {
        case VIRTIO_INPUT_STATUS_QUEUE:
            virtio_input_do_status(dev, videv);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief 设备状态变更回调
 * @param dev        VirtIO设备指针（未使用）
 * @param new_status 新设备状态（未使用）
 * @details 本模拟器无需响应状态变更。
 */
static void virtio_input_status_changed(struct vmm_virtio_device *dev, uint32_t new_status)
{
    /* Nothing to do here. */
}

/**
 * @brief 按配置选择项刷新输入设备配置空间
 * @param videv VirtIO输入设备私有数据
 * @details 先清空cfg->u与size，再按select/subsel填充：ID_NAME填设备名、
 *          ID_SERIAL填序列号（二者subsel非0时不填）；EV_BITS按subsel填充
 *          EV_KEY/EV_REL/EV_LED支持的事件位图；DEVIDS/PROP_BITS/ABS_INFO暂不支持。
 */
static void virtio_input_update_config(struct virtio_input_device *videv)
{
    uint32_t                        i;
    struct vmm_virtio_input_config *cfg = &videv->config;

    /* First clear the config */
    memset(&cfg->u, 0, sizeof(cfg->u));
    cfg->size = 0;

    switch (cfg->select) {
        case VMM_VIRTIO_INPUT_CFG_ID_NAME:
            if (cfg->subsel) {
                break;
            }

            /* Set name in u.string */
            strcpy(cfg->u.string, "Xvisor VirtIO Input");
            cfg->size = strlen(cfg->u.string);
            break;

        case VMM_VIRTIO_INPUT_CFG_ID_SERIAL:
            if (cfg->subsel) {
                break;
            }

            /* Set serial in u.string */
            strcpy(cfg->u.string, "0000-0000-0000-0000");
            cfg->size = strlen(cfg->u.string);
            break;

        case VMM_VIRTIO_INPUT_CFG_EV_BITS:

            /* Set supported events in u.bitmap */
            switch (cfg->subsel) {
                case EV_KEY:
                    for (i = 0; i < KEY_CNT; i++) {
                        cfg->u.bitmap[i / 8] |= (1U << i % 8);
                    }

                    cfg->size = KEY_CNT / 8;
                    break;

                case EV_REL:
                    cfg->u.bitmap[REL_X / 8] |= (1U << REL_X % 8);
                    cfg->u.bitmap[REL_Y / 8] |= (1U << REL_Y % 8);
                    cfg->u.bitmap[REL_Z / 8] |= (1U << REL_Z % 8);
                    cfg->size = REL_CNT / 8;
                    break;

                case EV_LED:
                    cfg->u.bitmap[LED_NUML / 8] |= (1U << LED_NUML % 8);
                    cfg->u.bitmap[LED_CAPSL / 8] |= (1U << LED_CAPSL % 8);
                    cfg->u.bitmap[LED_SCROLLL / 8] |= (1U << LED_SCROLLL % 8);
                    cfg->size = LED_CNT / 8;
                    break;

                default:
                    break;
            };

            break;

        case VMM_VIRTIO_INPUT_CFG_ID_DEVIDS:
        case VMM_VIRTIO_INPUT_CFG_PROP_BITS:
        case VMM_VIRTIO_INPUT_CFG_ABS_INFO:
        default:
            /* No DEVIDS, PROP_BITS, ABS_INFO for now */
            break;
    }
}

/**
 * @brief 读取设备配置空间（virtio_input_config）
 * @param dev     VirtIO设备指针
 * @param offset  配置空间起始偏移
 * @param dst     输出缓冲区
 * @param dst_len 读取长度
 * @return 成功返回VMM_OK；读取范围超出配置长度返回VMM_ERR_INVALID
 */
static int virtio_input_read_config(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len)
{
    struct virtio_input_device *videv = dev->emu_data;
    uint32_t                    i, src_len = sizeof(videv->config);
    uint8_t                    *src = (uint8_t *)&videv->config;

    DPRINTF("%s: dev=%s offset=%d dst=%p dst_len=%d\n", __func__, dev->name, offset, dst, dst_len);

    if (sizeof(videv->config) < (offset + dst_len)) {
        return VMM_ERR_INVALID;
    }

    for (i = 0; (i < dst_len) && ((offset + i) < src_len); i++) {
        *((uint8_t *)dst + i) = src[offset + i];
    }

    return VMM_OK;
}

/**
 * @brief 写入设备配置空间（仅支持单字节写select/subsel字段）
 * @param dev     VirtIO设备指针
 * @param offset  写入偏移（仅select或subsel字段合法）
 * @param src     源数据指针
 * @param src_len 写入长度（必须为1字节）
 * @return 成功返回VMM_OK并刷新配置；长度非1或偏移非法返回VMM_ERR_INVALID
 */
static int virtio_input_write_config(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len)
{
    uint8_t                     data8;
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s offset=%d src=%p src_len=%d\n", __func__, dev->name, offset, src, src_len);

    if (src_len != sizeof(uint8_t)) {
        return VMM_ERR_INVALID;
    }

    data8 = *((uint8_t *)src);

    switch (offset) {
        case offsetof(struct vmm_virtio_input_config, select):
            videv->config.select = data8;
            virtio_input_update_config(videv);
            break;

        case offsetof(struct vmm_virtio_input_config, subsel):
            videv->config.subsel = data8;
            virtio_input_update_config(videv);
            break;

        default:
            return VMM_ERR_INVALID;
    };

    return VMM_OK;
}

/**
 * @brief 复位设备
 * @param dev VirtIO设备指针
 * @return 成功返回VMM_OK；事件或状态队列清理失败时返回其错误码
 * @details 重置配置选择项并刷新配置，清理事件/状态两个队列，
 *          并在自旋锁保护下清零扩展键码偏移与鼠标按键状态。
 */
static int virtio_input_reset(struct vmm_virtio_device *dev)
{
    int                         rc;
    irq_flags_t                 flags;
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s\n", __func__, dev->name);

    videv->config.select = VMM_VIRTIO_INPUT_CFG_UNSET;
    videv->config.subsel = 0, virtio_input_update_config(videv);

    rc                   = vmm_virtio_queue_cleanup(&videv->vqs[VIRTIO_INPUT_EVENT_QUEUE]);

    if (rc) {
        return rc;
    }

    rc = vmm_virtio_queue_cleanup(&videv->vqs[VIRTIO_INPUT_STATUS_QUEUE]);

    if (rc) {
        return rc;
    }

    vmm_spin_lock_irq_save(&videv->event_lock, flags);
    videv->event_vkeycode_offset = 0;
    videv->event_buttons_state   = 0;
    vmm_spin_unlock_irq_restore(&videv->event_lock, flags);

    return VMM_OK;
}

/**
 * @brief 创建VirtIO输入设备时的连接回调
 * @param dev VirtIO设备指针
 * @param emu VirtIO模拟器（驱动侧ops）指针（仅调试输出使用）
 * @return 成功返回VMM_OK；私有数据分配失败返回VMM_ERR_NOMEM，
 *         键盘或鼠标设备创建失败返回VMM_ERR_FAIL（并回滚已创建资源）
 * @details 分配私有数据并初始化事件锁，按"设备名/keyboard"与"设备名/mouse"
 *          分别创建虚拟键盘和虚拟鼠标，回调指向本模拟器的按键/鼠标事件函数。
 */
static int virtio_input_connect(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu)
{
    char                        name[VMM_FIELD_NAME_SIZE];
    struct virtio_input_device *videv;

    DPRINTF("%s: dev=%s emu=%s\n", __func__, dev->name, emu->name);

    videv = vmm_zalloc(sizeof(struct virtio_input_device));

    if (!videv) {
        vmm_printf("Failed to allocate virtio input device\n");
        return VMM_ERR_NOMEM;
    }

    videv->vdev = dev;

    INIT_SPIN_LOCK(&videv->event_lock);

    vmm_snprintf(name, VMM_FIELD_NAME_SIZE, "%s/keyboard", dev->name);
    videv->vkbd = vmm_vkeyboard_create(name, virtio_input_keyboard_event, videv);

    if (!videv->vkbd) {
        vmm_printf("Failed to create virtio input keyboard\n");
        vmm_free(videv);
        return VMM_ERR_FAIL;
    }

    vmm_snprintf(name, VMM_FIELD_NAME_SIZE, "%s/mouse", dev->name);
    videv->vmou = vmm_vmouse_create(name, TRUE, virtio_input_mouse_event, videv);

    if (!videv->vmou) {
        vmm_printf("Failed to create virtio input mouse\n");
        vmm_vkeyboard_destroy(videv->vkbd);
        vmm_free(videv);
        return VMM_ERR_FAIL;
    }

    dev->emu_data = videv;

    return VMM_OK;
}

/**
 * @brief 销毁VirtIO输入设备时的断开回调
 * @param dev VirtIO设备指针
 * @details 销毁虚拟鼠标与虚拟键盘并释放私有数据。
 */
static void virtio_input_disconnect(struct vmm_virtio_device *dev)
{
    struct virtio_input_device *videv = dev->emu_data;

    DPRINTF("%s: dev=%s\n", __func__, dev->name);

    vmm_vmouse_destroy(videv->vmou);
    vmm_vkeyboard_destroy(videv->vkbd);
    vmm_free(videv);
}

/** @brief 本模拟器匹配的设备ID表（仅VirtIO输入设备） */
struct vmm_virtio_device_id virtio_input_emu_id[] = {
    {.type = VMM_VIRTIO_ID_INPUT},
    {},
};

/** @brief VirtIO输入模拟器操作表，注册到VirtIO核心 */
struct vmm_virtio_emulator virtio_input = {
    .name               = "virtio_input",
    .id_table           = virtio_input_emu_id,

    /* VirtIO operations */
    .get_host_features  = virtio_input_get_host_features,
    .set_guest_features = virtio_input_set_guest_features,
    .init_vq            = virtio_input_init_vq,
    .get_pfn_vq         = virtio_input_get_pfn_vq,
    .get_size_vq        = virtio_input_get_size_vq,
    .set_size_vq        = virtio_input_set_size_vq,
    .notify_vq          = virtio_input_notify_vq,
    .status_changed     = virtio_input_status_changed,

    /* Emulator operations */
    .read_config        = virtio_input_read_config,
    .write_config       = virtio_input_write_config,
    .reset              = virtio_input_reset,
    .connect            = virtio_input_connect,
    .disconnect         = virtio_input_disconnect,
};

/**
 * @brief 模块初始化：注册VirtIO输入模拟器
 * @return vmm_virtio_register_emulator的注册结果（成功为VMM_OK）
 */
static int __init virtio_input_init(void)
{
    return vmm_virtio_register_emulator(&virtio_input);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit virtio_input_exit(void)
{
    vmm_virtio_unregister_emulator(&virtio_input);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
