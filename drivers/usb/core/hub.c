/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file hub.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for USB hub device framework
 */

#include <arch_atomic.h>
#include <vmm_cache.h>
#include <vmm_completion.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_threads.h>
#include <vmm_timer.h>

#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <libs/unaligned.h>

#include <drv/usb.h>
#include <drv/usb/ch11.h>

#undef DEBUG

#if defined(DEBUG)
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define USB_BUFSIZ 512

#ifndef USB_HUB_MIN_POWER_ON_DELAY
#define USB_HUB_MIN_POWER_ON_DELAY 100
#endif

/** Representation of Hub instance */
struct usb_hub_device {
    double_list_t             head;
    bool                      configured;
    struct usb_device        *dev;
    struct usb_interface     *intf;
    struct usb_hub_descriptor desc;
};

/*
 * ==================== USB Hub Worker Routines ====================
 */

/* Protected Hub work list and Hub worker thread */
static vmm_thread_t *usb_hub_worker_thread;
static LIST_HEAD(usb_hub_work_list);
static DEFINE_SPINLOCK(usb_hub_work_list_lock);
static DECLARE_COMPLETION(usb_hub_work_avail);

/* Hub work instance */
struct usb_hub_work {
    double_list_t head;
    bool          freeup;
    int (*work_func)(struct usb_hub_work *);
    struct usb_device *dev;
};

/**
 * @brief 就地初始化一个 hub 工作项
 *
 * @details 初始化链表节点，记录回调函数、释放标志与关联的 USB 设备。freeup 为
 *      TRUE 表示工作项由堆分配、处理完需释放；栈上或静态工作项应传 FALSE。
 *
 * @param[out] work 待初始化的工作项。
 * @param[in] func 工作处理函数。
 * @param[in] freeup 处理完成后是否释放 work。
 * @param[in] dev 该工作关联的 USB 设备，可为 NULL。
 */

static void usb_hub_init_work(struct usb_hub_work *work, int (*func)(struct usb_hub_work *), bool freeup, struct usb_device *dev)
{
    INIT_LIST_HEAD(&work->head);
    work->work_func = func;
    work->freeup    = freeup;
    work->dev       = dev;
}

/**
 * @brief 从堆上分配一个 hub 工作项
 *
 * @details vmm_zalloc() 分配后调用 usb_hub_init_work()，freeup 固定为 TRUE，
 *      因此处理完成后会自动释放。
 *
 * @param[in] func 工作处理函数。
 * @param[in] dev 该工作关联的 USB 设备，可为 NULL。
 *
 * @return 成功返回初始化好的工作项；内存不足返回 NULL。
 */

static struct usb_hub_work *usb_hub_alloc_work(int (*func)(struct usb_hub_work *), struct usb_device *dev)
{
    struct usb_hub_work *work;

    work = vmm_zalloc(sizeof(struct usb_hub_work));

    if (!work) {
        return NULL;
    }

    usb_hub_init_work(work, func, TRUE, dev);

    return work;
}

/**
 * @brief 释放一个 hub 工作项
 *
 * @details 仅当 work 非空且其 freeup 为 TRUE 时调用 vmm_free()；对栈上或
 *      静态工作项调用是安全的空操作。
 *
 * @param[in] work 待释放的工作项，可为 NULL。
 */

static void usb_hub_free_work(struct usb_hub_work *work)
{
    if (!work || !work->freeup) {
        return;
    }

    vmm_free(work);
}

/**
 * @brief 把工作项挂到 hub 工作队列并唤醒工作线程
 *
 * @details work 为空直接返回；未设置处理函数的工作项会被立即释放而不是入队。
 *      否则在关闭中断的自旋锁保护下重新初始化链表节点、追加到全局
 *      usb_hub_work_list 尾部，然后完成 usb_hub_work_avail 完成量唤醒
 *      usb_hub_worker_main()。
 *
 * @param[in] work 要排队的工作项。
 */

static void usb_hub_queue_work(struct usb_hub_work *work)
{
    irq_flags_t flags;

    if (!work) {
        return;
    }

    if (!work->work_func) {
        usb_hub_free_work(work);
        return;
    }

    vmm_spin_lock_irq_save(&usb_hub_work_list_lock, flags);

    INIT_LIST_HEAD(&work->head);
    list_add_tail(&work->head, &usb_hub_work_list);

    vmm_spin_unlock_irq_restore(&usb_hub_work_list_lock, flags);

    vmm_completion_complete(&usb_hub_work_avail);
};

/**
 * @brief 丢弃工作队列中的全部工作项
 *
 * @details 在关闭中断的自旋锁保护下反复 list_pop() 取队首，逐个
 *      usb_hub_free_work()；正在执行的工作项不受影响。
 */

static void usb_hub_flush_all_work(void)
{
    irq_flags_t          flags;
    double_list_t       *l;
    struct usb_hub_work *work;

    vmm_spin_lock_irq_save(&usb_hub_work_list_lock, flags);

    while (!list_empty(&usb_hub_work_list)) {
        l    = list_pop(&usb_hub_work_list);
        work = list_entry(l, struct usb_hub_work, head);

        usb_hub_free_work(work);
    }

    vmm_spin_unlock_irq_restore(&usb_hub_work_list_lock, flags);
}

/**
 * @brief 丢弃某个 USB 设备相关的所有待处理工作
 *
 * @details 反复扫描 usb_hub_work_list，每次只摘除第一个 work->dev 等于 dev 的
 *      节点，解锁后释放，再重新扫描，直到没有匹配项。采用“每次重新加锁扫描”
 *      避免长时间持锁，也避免与工作线程并发释放冲突。
 *
 * @param[in] dev 目标 USB 设备。
 */

static void usb_hub_flush_dev_work(struct usb_device *dev)
{
    bool                 found;
    irq_flags_t          flags;
    double_list_t       *l;
    struct usb_hub_work *work;

    for (;;) {
        found = FALSE;
        work  = NULL;

        vmm_spin_lock_irq_save(&usb_hub_work_list_lock, flags);

        list_for_each(l, &usb_hub_work_list)
        {
            work = list_entry(l, struct usb_hub_work, head);

            if (work->dev == dev) {
                list_del(&work->head);
                found = TRUE;
                break;
            }
        }

        vmm_spin_unlock_irq_restore(&usb_hub_work_list_lock, flags);

        if (!found) {
            break;
        }

        usb_hub_free_work(work);
    }
}

/**
 * @brief hub 工作线程主循环
 *
 * @details 无限循环等待 usb_hub_work_avail 完成量，被唤醒后在锁内从队列取出
 *      一个工作项；队列为空则继续等待。取出后调用 work_func 执行，失败打印
 *      错误，最后按 freeup 标志释放工作项。
 *
 * @param[in] data 创建线程时传入的参数，本实现未使用。
 *
 * @return 永不返回；线程被 vmm_threads_stop() 终止。
 */

static int usb_hub_worker_main(void *data)
{
    int                  err;
    irq_flags_t          flags;
    double_list_t       *l;
    struct usb_hub_work *work;

    for (;;) {
        vmm_completion_wait(&usb_hub_work_avail);

        work = NULL;
        vmm_spin_lock_irq_save(&usb_hub_work_list_lock, flags);

        if (!list_empty(&usb_hub_work_list)) {
            l    = list_pop(&usb_hub_work_list);
            work = list_entry(l, struct usb_hub_work, head);
        }

        vmm_spin_unlock_irq_restore(&usb_hub_work_list_lock, flags);

        if (!work) {
            continue;
        }

        err = work->work_func(work);

        if (err) {
            vmm_printf("%s: Work failed (error %d)\n", __func__, err);
        }

        usb_hub_free_work(work);
    }

    return VMM_OK;
}

/*
 * ==================== USB Hub Management Routines ====================
 */

/* Protected list of all usb hubs. */
static DEFINE_MUTEX(usb_hub_list_lock);
static LIST_HEAD(usb_hub_list);

/**
 * @brief 分配一个 hub 设备实例
 *
 * @details vmm_zalloc() 清零后初始化链表节点，并把 configured 置为 FALSE。
 *
 * @return 成功返回新实例；内存不足返回 NULL。
 */

static struct usb_hub_device *usb_hub_alloc(void)
{
    struct usb_hub_device *hub;

    hub = vmm_zalloc(sizeof(struct usb_hub_device));

    if (!hub) {
        return NULL;
    }

    INIT_LIST_HEAD(&hub->head);
    hub->configured = FALSE;

    return hub;
}

/**
 * @brief 把已配置的 hub 加入全局 hub 链表
 *
 * @details 在 usb_hub_list_lock 保护下先 usb_ref_device() 固定 hub->dev，再把
 *      节点追加到 usb_hub_list，保证 hub 在链表期间设备对象不被释放。
 *
 * @param[in,out] hub 已配置完成的 hub 实例。
 */

static void usb_hub_add(struct usb_hub_device *hub)
{
    vmm_mutex_lock(&usb_hub_list_lock);
    usb_ref_device(hub->dev);
    list_add_tail(&hub->head, &usb_hub_list);
    vmm_mutex_unlock(&usb_hub_list_lock);
}

/**
 * @brief 从全局链表移除 hub 并解除设备引用
 *
 * @details 在 usb_hub_list_lock 保护下摘除链表节点并 usb_dref_device()，与
 *      usb_hub_add() 的引用成对释放。
 *
 * @param[in,out] hub 要移除的 hub 实例。
 */

static void usb_hub_remove(struct usb_hub_device *hub)
{
    vmm_mutex_lock(&usb_hub_list_lock);
    list_del(&hub->head);
    usb_dref_device(hub->dev);
    vmm_mutex_unlock(&usb_hub_list_lock);
}

/**
 * @brief 按设备查找已注册的 hub 实例
 *
 * @details 在 usb_hub_list_lock 保护下遍历全局链表，比较 thub->dev 与 dev。
 *
 * @param[in] dev 目标 USB 设备。
 * @param[in] intf 目标接口，本实现未参与比较。
 *
 * @return 匹配的 hub 实例；未找到返回 NULL。
 *
 * @note 由于忽略 intf，同一设备上若有多个 hub 接口只会返回第一个匹配项。
 */

static struct usb_hub_device *usb_hub_find(struct usb_device *dev, struct usb_interface *intf)
{
    double_list_t         *l;
    struct usb_hub_device *thub, *hub = NULL;

    vmm_mutex_lock(&usb_hub_list_lock);

    list_for_each(l, &usb_hub_list)
    {
        thub = list_entry(l, struct usb_hub_device, head);

        if (thub->dev == dev) {
            hub = thub;
            break;
        }
    }

    vmm_mutex_unlock(&usb_hub_list_lock);

    return hub;
}

/**
 * @brief 按序号获取全局链表中的 hub
 *
 * @details index 为负直接返回 NULL；否则在 usb_hub_list_lock 保护下遍历，
 *      返回第 index 个节点（从 0 开始）。
 *
 * @param[in] index hub 序号。
 *
 * @return 对应 hub 实例；序号越界或为负返回 NULL。
 */

static struct usb_hub_device *usb_hub_get(int index)
{
    double_list_t         *l;
    struct usb_hub_device *thub, *hub = NULL;

    if (index < 0) {
        return NULL;
    }

    vmm_mutex_lock(&usb_hub_list_lock);

    list_for_each(l, &usb_hub_list)
    {
        thub = list_entry(l, struct usb_hub_device, head);

        if (!index) {
            hub = thub;
            break;
        }

        index--;
    }

    vmm_mutex_unlock(&usb_hub_list_lock);

    return hub;
}

/**
 * @brief 统计当前已注册的 hub 数量
 *
 * @details 在 usb_hub_list_lock 保护下遍历 usb_hub_list 计数。
 *
 * @return 链表中的 hub 个数。
 */

static uint32_t usb_hub_count(void)
{
    uint32_t       ret = 0;
    double_list_t *l;

    vmm_mutex_lock(&usb_hub_list_lock);

    list_for_each(l, &usb_hub_list)
    {
        ret++;
    }

    vmm_mutex_unlock(&usb_hub_list_lock);

    return ret;
}

/**
 * @brief 释放 hub 实例内存
 *
 * @details 直接 vmm_free()，不做链表摘除或设备引用释放，调用者必须先
 *      usb_hub_remove()。
 *
 * @param[in] hub 待释放的 hub 实例。
 */

static void usb_hub_free(struct usb_hub_device *hub)
{
    vmm_free(hub);
}

/**
 * @brief 打印设备的一个可选字符串字段
 *
 * @details 字符串为空或首字符为 NUL 时静默返回，否则以“设备名: 字段 = 值”
 *      格式输出，用于枚举时展示产品名、厂商名与序列号。
 *
 * @param[in] udev 目标设备，提供设备名。
 * @param[in] id 字段标签。
 * @param[in] string 字段内容，可为 NULL。
 */

static void show_string(struct usb_device *udev, char *id, char *string)
{
    if (!string || string[0] == '\0') {
        return;
    }

    vmm_printf("%s: %s = %s\n", udev->dev.name, id, string);
}

/**
 * @brief 打印新发现的 USB 设备信息
 *
 * @details 根据 udev->speed 选择 super-speed、high-speed、low-speed 或
 *     默认的 full-speed 字符串，输出设备名、VID/PID，并依次打印
 *     Product、Manufacturer、SerialNumber（show_string 会跳过空串）。
 *
 * @param[in] udev 已读取描述符的 USB 设备。
 */

static void usb_announce_device(struct usb_device *udev)
{
    const char *speed_str = NULL;

    switch (udev->speed) {
        case USB_SPEED_SUPER:
            speed_str = "super-speed";
            break;

        case USB_SPEED_HIGH:
            speed_str = "high-speed";
            break;

        case USB_SPEED_LOW:
            speed_str = "low-speed";
            break;

        default:
            speed_str = "full-speed";
            break;
    };

    vmm_printf(
        "%s: New USB %s device found, "
        "idVendor=%04x, idProduct=%04x\n",
        udev->dev.name, speed_str, vmm_le16_to_cpu(udev->descriptor.idVendor), vmm_le16_to_cpu(udev->descriptor.idProduct));

    show_string(udev, "Product", udev->product);

    show_string(udev, "Manufacturer", udev->manufacturer);

    show_string(udev, "SerialNumber", udev->serial);
}

/**
 * @brief 向设备发送 SET_ADDRESS 标准请求
 *
 * @details 使用默认控制管道 usb_snddefctrl()，地址放在 wValue，无数据阶段，
 *     超时为 USB_CNTL_TIMEOUT（100 ms）。
 *
 * @param[in,out] dev 目标 USB 设备。
 * @param[in] addr 待分配的 7 位设备地址。
 *
 * @return usb_control_msg() 的结果，成功为非负值，失败为负错误码。
 */

static int usb_set_address(struct usb_device *dev, uint8_t addr)
{
    DPRINTF("%s: set address %d\n", __func__, addr);
    return usb_control_msg(dev, usb_snddefctrl(dev), USB_REQ_SET_ADDRESS, 0, addr, 0, NULL, 0, NULL, USB_CNTL_TIMEOUT);
}

/**
 * @brief 向设备发送 SET_CONFIGURATION 标准请求
 *
 * @details 使用端点 0 的发送管道，配置值放在 wValue，无数据阶段。请求成功后
 *     清零 dev->toggle[0] 与 dev->toggle[1]，使后续批量传输从 DATA0 重新开始。
 *
 * @param[in,out] dev 目标 USB 设备。
 * @param[in] configuration 配置值。
 *
 * @return 请求失败时返回底层错误码；成功返回 VMM_OK。
 */

static int usb_set_configuration(struct usb_device *dev, int configuration)
{
    int res;

    DPRINTF("%s: set configuration %d\n", __func__, configuration);

    /* set setup command */
    res = usb_control_msg(dev, usb_sndctrlpipe(dev, 0), USB_REQ_SET_CONFIGURATION, 0, configuration, 0, NULL, 0, NULL, USB_CNTL_TIMEOUT);

    if (res) {
        return res;
    }

    dev->toggle[0] = 0;
    dev->toggle[1] = 0;

    return VMM_OK;
}

/**
 * @brief 从一个端点描述符更新设备的最大包长表
 *
 * @details 取 bEndpointAddress 的低 4 位作为端点号。控制端点被视为双向，
 *     同时写入 epmaxpacketout 与 epmaxpacketin；非控制端点按方向只更新
 *     对应方向，且仅当新值更大时才覆盖。GCC 4.x 内联该循环会生成错误代码，
 *     因此单独成函数。
 *
 * @param[in,out] dev 目标 USB 设备，保存 epmaxpacketout/epmaxpacketin 表。
 * @param[in] if_idx 接口在 dev->config.intf[] 中的下标。
 * @param[in] ep_idx 端点在接口 ep_desc[] 中的下标。
 */
static void usb_set_maxpacket_ep(struct usb_device *dev, int if_idx, int ep_idx)
{
    int                             b;
    uint16_t                        ep_wMaxPacketSize;
    struct usb_endpoint_descriptor *ep;

    ep                = &dev->config.intf[if_idx].ep_desc[ep_idx];

    b                 = ep->bEndpointAddress & USB_ENDPOINT_NUMBER_MASK;
    ep_wMaxPacketSize = get_unaligned(&ep->wMaxPacketSize);

    if ((ep->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_CONTROL) {
        /* Control => bidirectional */
        dev->epmaxpacketout[b] = ep_wMaxPacketSize;
        dev->epmaxpacketin[b]  = ep_wMaxPacketSize;
        DPRINTF("%s: ##Control EP epmaxpacketout/in[%d] = %d\n", __func__, b, dev->epmaxpacketin[b]);
    } else {
        if ((ep->bEndpointAddress & 0x80) == 0) {
            /* OUT Endpoint */
            if (ep_wMaxPacketSize > dev->epmaxpacketout[b]) {
                dev->epmaxpacketout[b] = ep_wMaxPacketSize;
                DPRINTF("%s: ##EP epmaxpacketout[%d] = %d\n", __func__, b, dev->epmaxpacketout[b]);
            }
        } else {
            /* IN Endpoint */
            if (ep_wMaxPacketSize > dev->epmaxpacketin[b]) {
                dev->epmaxpacketin[b] = ep_wMaxPacketSize;
                DPRINTF("%s: ##EP epmaxpacketin[%d] = %d\n", __func__, b, dev->epmaxpacketin[b]);
            }
        } /* if out */
    } /* if control */
}

/**
 * @brief 遍历配置中的所有接口与端点，汇总最大包长
 *
 * @details 外层按 dev->config.desc.bNumInterfaces，内层按每个接口的
 *     desc.bNumEndpoints 调用 usb_set_maxpacket_ep()。
 *
 * @param[in,out] dev 目标 USB 设备。
 *
 * @return 始终返回 VMM_OK。
 */
static int usb_set_maxpacket(struct usb_device *dev)
{
    int i, ii;

    for (i = 0; i < dev->config.desc.bNumInterfaces; i++) {
        for (ii = 0; ii < dev->config.intf[i].desc.bNumEndpoints; ii++) {
            usb_set_maxpacket_ep(dev, i, ii);
        }
    }

    return VMM_OK;
}

/**
 * @brief 解析配置描述符及其后的接口、端点描述符
 *
 * @details 首个描述符必须是 USB_DT_CONFIG，否则返回 VMM_ERR_INVALID。把配置
 *     描述符按 bLength 复制到 dev->config，转换 wTotalLength，然后从
 *     bLength 处开始线性遍历：遇到新的 bInterfaceNumber 时初始化
 *     vmm_device（名称形如 dev-intfN）、复制描述符并把 num_altsetting 置 1；
 *     同一接口号再次出现时只累加 num_altsetting。端点描述符复制到接口的
 *     ep_desc[] 并转换 wMaxPacketSize；USB_DT_SS_ENDPOINT_COMP 复制到
 *     ss_ep_comp_desc[]。未知类型遇到 bLength 为 0 时提前返回，DEBUG 编译
 *     下还会按字节打印描述符。
 *
 * @param[out] dev 目标设备，其结果写入 dev->configno 与 dev->config。
 * @param[in] buffer 包含完整配置描述符集合的缓冲。
 * @param[in] cfgno 配置编号，记录到 dev->configno。
 *
 * @return 解析成功返回 VMM_OK；首描述符类型错误返回 VMM_ERR_INVALID。
 *
 * @note 属代码现状，本批仅登记不改：接口数、端点数与各描述符 bLength 均未
 *     与 USB_MAXINTERFACES、USB_MAXENDPOINTS 及数组容量比较，恶意或损坏的
 *     描述符可造成 dev->config 内部数组越界，并使遍历越过 wTotalLength。
 */
static int usb_parse_config(struct usb_device *dev, uint8_t *buffer, int cfgno)
{
    uint16_t                        ep_wMaxPacketSize;
    int                             index, ifno, epno, curr_if_num;
    struct usb_descriptor_header   *head;
    struct usb_endpoint_descriptor *ep_desc;
    struct usb_interface           *ifp = NULL;

    ifno                                = -1;
    epno                                = -1;
    curr_if_num                         = -1;

    dev->configno                       = cfgno;
    head                                = (struct usb_descriptor_header *)&buffer[0];

    if (head->bDescriptorType != USB_DT_CONFIG) {
        vmm_printf("%s: Invalid USB_CONFIG_DESC type=0x%x\n", __func__, head->bDescriptorType);
        return VMM_ERR_INVALID;
    }

    memcpy(&dev->config, buffer, buffer[0]);
    dev->config.desc.wTotalLength = vmm_le16_to_cpu(dev->config.desc.wTotalLength);
    dev->config.no_of_intf        = 0;

    /* Ok the first entry must be a configuration entry,
     * now process the others */
    index                         = dev->config.desc.bLength;
    head                          = (struct usb_descriptor_header *)&buffer[index];

    while ((index + 1) < dev->config.desc.wTotalLength) {
        switch (head->bDescriptorType) {
            case USB_DT_INTERFACE:
                if (((struct usb_interface_descriptor *)&buffer[index])->bInterfaceNumber != curr_if_num) {
                    /* this is a new interface, copy new desc */
                    ifno = dev->config.no_of_intf;
                    ifp  = &dev->config.intf[ifno];
                    vmm_device_driver_initialize_device(&ifp->dev);
                    vmm_snprintf(ifp->dev.name, sizeof(ifp->dev.name), "%s-intf%d", dev->dev.name, ifno);
                    ifp->dev.parent = &dev->dev;
                    ifp->dev.bus    = &usb_bus_type;
                    ifp->dev.type   = &usb_interface_type;
                    dev->config.no_of_intf++;
                    memcpy(&ifp->desc, &buffer[index], sizeof(ifp->desc));
                    ifp->no_of_ep       = 0;
                    ifp->num_altsetting = 1;
                    curr_if_num         = ifp->desc.bInterfaceNumber;
                } else {
                    /* found alternate setting for the interface */
                    if (ifno >= 0) {
                        ifp = &dev->config.intf[ifno];
                        ifp->num_altsetting++;
                    }
                }

                break;

            case USB_DT_ENDPOINT:
                epno    = dev->config.intf[ifno].no_of_ep;
                ifp     = &dev->config.intf[ifno];
                ep_desc = &ifp->ep_desc[epno];
                /* found an endpoint */
                ifp->no_of_ep++;
                memcpy(ep_desc, &buffer[index], sizeof(*ep_desc));
                ep_wMaxPacketSize = get_unaligned(&ep_desc->wMaxPacketSize);
                put_unaligned(vmm_le16_to_cpu(ep_wMaxPacketSize), &ep_desc->wMaxPacketSize);
                DPRINTF("%s: ifnum=%d ep=%d\n", __func__, ifno, epno);
                break;

            case USB_DT_SS_ENDPOINT_COMP:
                ifp = &dev->config.intf[ifno];
                memcpy(&ifp->ss_ep_comp_desc[epno], &buffer[index], sizeof(ifp->ss_ep_comp_desc[epno]));
                break;

            default:
                if (head->bLength == 0) {
                    return VMM_OK;
                }

                DPRINTF("%s: unknown description type : 0x%x\n", __func__, head->bDescriptorType);

#ifdef DEBUG
                {
                    unsigned char *ch = (unsigned char *)head;
                    int            i;

                    for (i = 0; i < head->bLength; i++) {
                        DPRINTF("%02X ", *ch++);
                    }

                    DPRINTF("\n\n\n");
                }
#endif
                break;
        };

        index += head->bLength;

        head = (struct usb_descriptor_header *)&buffer[index];
    }

    return VMM_OK;
}

/**
 * @brief 读取 hub 类描述符
 *
 * @details GET_DESCRIPTOR 请求，bmRequestType 为 USB_DIR_IN 与 USB_RT_HUB，
 *     wValue 为 USB_DT_HUB 左移 8 位，读取 size 字节到 data。
 *
 * @param[in] dev hub 设备。
 * @param[out] data 接收描述符的缓冲。
 * @param[in] size 请求读取的字节数。
 *
 * @return usb_control_msg() 的结果。
 */

static int usb_hub_get_descriptor(struct usb_device *dev, void *data, int size)
{
    return usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_DIR_IN | USB_RT_HUB, USB_DT_HUB << 8, 0, data, size, NULL, USB_CNTL_TIMEOUT);
}

/**
 * @brief 清除 hub 端口的一个特性
 *
 * @details CLEAR_FEATURE 请求，bmRequestType 为 USB_RT_PORT，wValue 为特性
 *     选择子，wIndex 为 1 起始的端口号，无数据阶段。
 *
 * @param[in] dev hub 设备。
 * @param[in] port 端口号，调用者传入从 1 开始的值。
 * @param[in] feature 端口特性选择子，如 USB_PORT_FEAT_POWER。
 *
 * @return usb_control_msg() 的结果。
 */

static int usb_hub_clear_port_feature(struct usb_device *dev, int port, int feature)
{
    return usb_control_msg(dev, usb_sndctrlpipe(dev, 0), USB_REQ_CLEAR_FEATURE, USB_RT_PORT, feature, port, NULL, 0, NULL, USB_CNTL_TIMEOUT);
}

/**
 * @brief 设置 hub 端口的一个特性
 *
 * @details SET_FEATURE 请求，bmRequestType 为 USB_RT_PORT，wValue 为特性
 *     选择子，wIndex 为 1 起始的端口号，无数据阶段。
 *
 * @param[in] dev hub 设备。
 * @param[in] port 端口号，调用者传入从 1 开始的值。
 * @param[in] feature 端口特性选择子。
 *
 * @return usb_control_msg() 的结果。
 */

static int usb_hub_set_port_feature(struct usb_device *dev, int port, int feature)
{
    return usb_control_msg(dev, usb_sndctrlpipe(dev, 0), USB_REQ_SET_FEATURE, USB_RT_PORT, feature, port, NULL, 0, NULL, USB_CNTL_TIMEOUT);
}

/**
 * @brief 读取 hub 类状态
 *
 * @details GET_STATUS 请求，bmRequestType 为 USB_DIR_IN 与 USB_RT_HUB，
 *     读取 sizeof(struct usb_hub_status) 字节到 data。
 *
 * @param[in] dev hub 设备。
 * @param[out] data 至少可容纳 struct usb_hub_status 的缓冲。
 *
 * @return usb_control_msg() 的结果。
 */

static int usb_hub_get_status(struct usb_device *dev, void *data)
{
    return usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_STATUS, USB_DIR_IN | USB_RT_HUB, 0, 0, data, sizeof(struct usb_hub_status), NULL, USB_CNTL_TIMEOUT);
}

/**
 * @brief 读取指定端口的状态
 *
 * @details GET_STATUS 请求，bmRequestType 为 USB_DIR_IN 与 USB_RT_PORT，
 *     wIndex 为 1 起始的端口号。请求长度使用 sizeof(struct usb_hub_status)，
 *     与 struct usb_port_status 同为 4 字节。
 *
 * @param[in] dev hub 设备。
 * @param[in] port 端口号，调用者传入从 1 开始的值。
 * @param[out] data 接收端口状态的缓冲。
 *
 * @return usb_control_msg() 的结果。
 */

static int usb_hub_get_port_status(struct usb_device *dev, int port, void *data)
{
    return usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_STATUS, USB_DIR_IN | USB_RT_PORT, 0, port, data, sizeof(struct usb_hub_status), NULL,
        USB_CNTL_TIMEOUT);
}

/**
 * @brief 把端口状态中的速度位转换成可读字符串
 *
 * @details 仅掩码 USB_PORT_STAT_LOW_SPEED 与 USB_PORT_STAT_HIGH_SPEED：
 *     两位均置位（0x600，super-speed 编码）返回 5 Gb/s，仅高速度位返回
 *     480 Mb/s，仅低速度位返回 1.5 Mb/s，其余返回 12 Mb/s。
 *
 * @param[in] portstatus 端口状态字。
 *
 * @return 指向静态字符串的速度描述。
 */

static inline const char *usb_hub_portspeed(int portstatus)
{
    char *speed_str;
    int   portmask = (USB_PORT_STAT_LOW_SPEED | USB_PORT_STAT_HIGH_SPEED);

    switch (portstatus & portmask) {
        case USB_PORT_STAT_SUPER_SPEED:
            speed_str = "5 Gb/s";
            break;

        case USB_PORT_STAT_HIGH_SPEED:
            speed_str = "480 Mb/s";
            break;

        case USB_PORT_STAT_LOW_SPEED:
            speed_str = "1.5 Mb/s";
            break;

        default:
            speed_str = "12 Mb/s";
            break;
    }

    return speed_str;
}

/**
 * @brief 复位并启用一个 hub 端口
 *
 * @details 最多尝试 5 次：置位 USB_PORT_FEAT_RESET，等待 200 ms，读取端口
 *     状态。若连接发生变化或已无连接则失败；若端口已 ENABLE 则跳出，否则
 *     再等 200 ms 重试。成功后清除 C_RESET 并把最终状态写入 portstat。
 *
 * @param[in] dev hub 设备。
 * @param[in] port 从 0 开始的端口下标，发送请求时使用 port + 1。
 * @param[out] portstat 成功时写入端口状态字。
 *
 * @return 成功返回 VMM_OK；分配失败返回 VMM_ERR_NOMEM；读取状态失败返回
 *     底层错误码；连接丢失或超过重试次数返回 VMM_ERR_FAIL。
 *
 * @note 属代码现状，本批仅登记不改：连接变化或连接丢失的失败分支直接返回
 *     VMM_ERR_FAIL，未释放已分配的 portsts，造成内存泄漏。
 */

static int usb_hub_port_reset(struct usb_device *dev, int port, unsigned short *portstat)
{
#define MAX_TRIES 5
    int                     err, tries;
    struct usb_port_status *portsts;
    unsigned short          portstatus, portchange;

    portsts = vmm_zalloc(sizeof(struct usb_port_status));

    if (!portsts) {
        return VMM_ERR_NOMEM;
    }

    DPRINTF("%s: resetting port %d...\n", __func__, port);

    for (tries = 0; tries < MAX_TRIES; tries++) {
        usb_hub_set_port_feature(dev, port + 1, USB_PORT_FEAT_RESET);
        vmm_mdelay(200);

        err = usb_hub_get_port_status(dev, port + 1, portsts);

        if (err < 0) {
            vmm_printf("%s: get_port_status failed error=%d\n", __func__, err);
            vmm_free(portsts);
            return err;
        }

        portstatus = vmm_le16_to_cpu(portsts->wPortStatus);
        portchange = vmm_le16_to_cpu(portsts->wPortChange);

        DPRINTF("%s: portstatus 0x%x, change 0x%x, %s\n", __func__, portstatus, portchange, usb_hub_portspeed(portstatus));

        DPRINTF(
            "%s: STAT_C_CONNECTION = %d STAT_CONNECTION = %d"
            " USB_PORT_STAT_ENABLE %d\n",
            __func__, (portchange & USB_PORT_STAT_C_CONNECTION) ? 1 : 0, (portstatus & USB_PORT_STAT_CONNECTION) ? 1 : 0,
            (portstatus & USB_PORT_STAT_ENABLE) ? 1 : 0);

        if ((portchange & USB_PORT_STAT_C_CONNECTION) || !(portstatus & USB_PORT_STAT_CONNECTION)) {
            return VMM_ERR_FAIL;
        }

        if (portstatus & USB_PORT_STAT_ENABLE) {
            break;
        }

        vmm_mdelay(200);
    }

    if (tries == MAX_TRIES) {
        vmm_printf(
            "%s: Cannot enable port %i after %i retries, "
            "disabling port.\n",
            __func__, port + 1, MAX_TRIES);
        vmm_printf("%s: Maybe the USB cable is bad?\n", __func__);
        vmm_free(portsts);
        return VMM_ERR_FAIL;
    }

    usb_hub_clear_port_feature(dev, port + 1, USB_PORT_FEAT_C_RESET);
    *portstat = portstatus;

    vmm_free(portsts);

    return VMM_OK;
}

/**
 * @brief 重新给 hub 的所有端口上电
 *
 * @details 分配状态缓冲并引用设备；先对所有端口清除 USB_PORT_FEAT_POWER，
 *     等待 bPwrOn2PwrGood 乘 2 毫秒后再读回状态确认，然后对所有端口置位
 *     POWER，最后等待至少 USB_HUB_MIN_POWER_ON_DELAY 与电源稳定时间中的
 *     较大者。任何读状态失败都会提前释放资源返回。
 *
 * @param[in,out] hub 已解析描述符的 hub 设备，使用 hub->dev 与端口数。
 */

static void usb_hub_power_on(struct usb_hub_device *hub)
{
    int                     i, ret;
    uint16_t                portstatus;
    struct usb_device      *dev         = hub->dev;
    uint32_t                pgood_delay = hub->desc.bPwrOn2PwrGood * 2;
    struct usb_port_status *portsts;

    portsts = vmm_zalloc(sizeof(struct usb_port_status));

    if (!portsts) {
        DPRINTF("%s: port status alloc failed\n", __func__);
        return;
    }

    usb_ref_device(dev);

    /* Disable power to the ports */
    DPRINTF("%s: disabling power on all ports\n", __func__);

    for (i = 0; i < dev->maxchild; i++) {
        ret = usb_hub_clear_port_feature(dev, i + 1, USB_PORT_FEAT_POWER);
        DPRINTF("%s: port %d returns %d\n", __func__, i + 1, ret);
    }

    /* Wait at least 2*bPwrOn2PwrGood for PP to change */
    vmm_mdelay(pgood_delay);

    for (i = 0; i < dev->maxchild; i++) {
        ret = usb_hub_get_port_status(dev, i + 1, portsts);

        if (ret < 0) {
            DPRINTF("%s: port %d get_port_status failed\n", __func__, i + 1);
            vmm_free(portsts);
            usb_dref_device(dev);
            return;
        }

        /* Check to confirm the state of Port Power:
         * xHCI says "After modifying PP, s/w shall read
         * PP and confirm that it has reached the desired state
         * before modifying it again, undefined behavior may occur
         * if this procedure is not followed".
         * EHCI doesn't say anything like this, but no harm in keeping
         * this.
         */
        portstatus = vmm_le16_to_cpu(portsts->wPortStatus);

        if (portstatus & (USB_PORT_STAT_POWER << 1)) {
            DPRINTF("%s: port %d power change failed\n", __func__, i + 1);
            vmm_free(portsts);
            usb_dref_device(dev);
            return;
        }
    }

    /* Enable power to the ports */
    DPRINTF("%s: enabling power on all ports\n", __func__);

    for (i = 0; i < dev->maxchild; i++) {
        ret = usb_hub_set_port_feature(dev, i + 1, USB_PORT_FEAT_POWER);
        DPRINTF("%s: port %d returns %d\n", __func__, i + 1, ret);
    }

    /* Wait for power to become stable */
    if (pgood_delay < USB_HUB_MIN_POWER_ON_DELAY) {
        vmm_mdelay(USB_HUB_MIN_POWER_ON_DELAY);
    } else {
        vmm_mdelay(pgood_delay);
    }

    vmm_free(portsts);
    usb_dref_device(dev);
}

/**
 * @brief 初始化并注册一个 hub 设备
 *
 * @details 先读 4 字节 hub 描述符取得 bLength，再按
 *     min(bLength, sizeof(struct usb_hub_descriptor)) 读取完整描述符，复制到
 *     hub->desc 并转换 wHubCharacteristics；以 0xff 初始化 DeviceRemovable 与
 *     PortPwrCtrlMask 后按位图覆盖，设置 dev->maxchild，打印供电模式、复合
 *     设备、过流保护等特性；读取 hub 状态、给端口上电，最后置
 *     hub->configured 并加入全局 hub 列表。失败路径释放 hub 与缓冲。
 *
 * @param[in,out] dev hub 设备，读取后设置 maxchild。
 * @param[in] intf hub 所绑定的接口。
 *
 * @return 成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；控制传输失败或状态
 *     过大返回底层错误码或 VMM_ERR_FAIL。
 *
 * @note 属代码现状，本批仅登记不改：完整描述符的第二次读取虽用 length 限长，
 *     但 memcpy 仍按设备报告的 descriptor->bLength 复制到固定大小的
 *     hub->desc，bLength 超过 sizeof(struct usb_hub_descriptor) 时会越界；
 *     同时未校验 bNbrPorts 不超过 USB_MAXCHILDREN，dev->maxchild 过大将使
 *     后续 children[] 访问越界。
 */

static int usb_hub_configure(struct usb_device *dev, struct usb_interface *intf)
{
    int                    i, length, err = VMM_OK;
    uint8_t               *bitmap, *buffer;
    uint16_t               hubCharacteristics;
    struct usb_hub_device *hub;
#ifdef DEBUG
    struct usb_hub_status *hubsts;
#endif
    struct usb_hub_descriptor *descriptor;

    buffer = vmm_zalloc(USB_BUFSIZ);

    if (!buffer) {
        return VMM_ERR_NOMEM;
    }

    usb_ref_device(dev);

    /* Allocate Hub device */
    hub = usb_hub_alloc();

    if (hub == NULL) {
        err = VMM_ERR_NOMEM;
        goto done;
    }

    hub->dev  = dev;
    hub->intf = intf;

    /* Get Hub descriptor */
    err       = usb_hub_get_descriptor(dev, buffer, 4);

    if (err < 0) {
        DPRINTF("%s: failed to get hub descriptor error %d\n", __func__, err);
        usb_hub_free(hub);
        goto done;
    }

    descriptor = (struct usb_hub_descriptor *)buffer;

    length     = min_t(int, descriptor->bLength, sizeof(struct usb_hub_descriptor));

    err        = usb_hub_get_descriptor(dev, buffer, length);

    if (err < 0) {
        DPRINTF("%s: failed to get hub descriptor error %d\n", __func__, err);
        usb_hub_free(hub);
        goto done;
    }

    memcpy(&hub->desc, buffer, descriptor->bLength);

    /* Adjust 16bit values */
    hubCharacteristics = get_unaligned(&descriptor->wHubCharacteristics);
    put_unaligned(vmm_le16_to_cpu(hubCharacteristics), &hub->desc.wHubCharacteristics);

    /* Set the bitmap */
    /* Devices not removable by default */
    bitmap = (uint8_t *)&hub->desc.u.hs.DeviceRemovable[0];
    memset(bitmap, 0xff, (USB_MAXCHILDREN + 1 + 7) / 8);
    bitmap = (uint8_t *)&hub->desc.u.hs.PortPwrCtrlMask[0];
    memset(bitmap, 0xff, (USB_MAXCHILDREN + 1 + 7) / 8); /* PowerMask = 1B */

    for (i = 0; i < ((hub->desc.bNbrPorts + 1 + 7) / 8); i++) {
        hub->desc.u.hs.DeviceRemovable[i] = descriptor->u.hs.DeviceRemovable[i];
    }

    for (i = 0; i < ((hub->desc.bNbrPorts + 1 + 7) / 8); i++) {
        hub->desc.u.hs.PortPwrCtrlMask[i] = descriptor->u.hs.PortPwrCtrlMask[i];
    }

    dev->maxchild = descriptor->bNbrPorts;
    DPRINTF("%s: %d ports detected on %s\n", __func__, dev->maxchild, dev->dev.name);

    hubCharacteristics = get_unaligned(&hub->desc.wHubCharacteristics);

    switch (hubCharacteristics & HUB_CHAR_LPSM) {
        case 0x00:
            DPRINTF("%s: ganged power switching\n", __func__);
            break;

        case 0x01:
            DPRINTF("%s: individual port power switching\n", __func__);
            break;

        case 0x02:
        case 0x03:
            DPRINTF("%s: reserved power switching mode\n", __func__);
            break;
        default:
            break;
    }

    if (hubCharacteristics & HUB_CHAR_COMPOUND) {
        DPRINTF("%s: part of a compound device\n", __func__);
    } else {
        DPRINTF("%s: standalone hub\n", __func__);
    }

    switch (hubCharacteristics & HUB_CHAR_OCPM) {
        case 0x00:
            DPRINTF("%s: global over-current protection\n", __func__);
            break;

        case 0x08:
            DPRINTF("%s: individual port over-current protection\n", __func__);
            break;

        case 0x10:
        case 0x18:
            DPRINTF("%s: no over-current protection\n", __func__);
            break;
        default:
            break;
    }

    DPRINTF("%s: power on to power good time: %dms\n", __func__, descriptor->bPwrOn2PwrGood * 2);
    DPRINTF("%s: hub controller current requirement: %dmA\n", __func__, descriptor->bHubContrCurrent);

    for (i = 0; i < dev->maxchild; i++) {
        DPRINTF("%s: port %d is%s removable\n", __func__, i + 1, hub->desc.u.hs.DeviceRemovable[(i + 1) / 8] & (1 << ((i + 1) % 8)) ? " not" : "");
    }

    if (sizeof(struct usb_hub_status) > USB_BUFSIZ) {
        DPRINTF("%s: failed to get Status too long: %d\n", __func__, descriptor->bLength);
        usb_hub_free(hub);
        err = VMM_ERR_FAIL;
        goto done;
    }

    err = usb_hub_get_status(dev, buffer);

    if (err < 0) {
        DPRINTF("%s: failed to get status error %d\n", __func__, err);
        usb_hub_free(hub);
        goto done;
    }

#ifdef DEBUG
    hubsts = (struct usb_hub_status *)buffer;
#endif

    DPRINTF(
        "%s: get_hub_status returned status 0x%x, change 0x%x\n", __func__, vmm_le16_to_cpu(hubsts->wHubStatus), vmm_le16_to_cpu(hubsts->wHubChange));
    DPRINTF("%s: local power source is %s\n", __func__, (vmm_le16_to_cpu(hubsts->wHubStatus) & HUB_STATUS_LOCAL_POWER) ? "lost (inactive)" : "good");
    DPRINTF("%s: %sover-current condition exists\n", __func__, (vmm_le16_to_cpu(hubsts->wHubStatus) & HUB_STATUS_OVERCURRENT) ? "" : "no ");

    /* Power-on the hub */
    usb_hub_power_on(hub);

    /* Mark hub as configured */
    hub->configured = TRUE;

    /* Add hub to gobal list */
    usb_hub_add(hub);

done:
    usb_dref_device(dev);
    vmm_free(buffer);

    return err;
}

/**
 * @brief 枚举 hub 端口上新插入的设备
 *
 * @details 要求设备仍处于 USB_STATE_NOTATTACHED，否则直接失败。先在地址 0
 *     读取 8 字节设备描述符，按 bMaxPacketSize0（低速固定 8，其余先按 64）
 *     设置端点 0 的最大包长与 PACKET_SIZE 枚举；校验 bMaxPacketSize0 只能为
 *     8/16/32/64。把状态推进到 ATTACHED；若有父 hub，则在 children[] 中查找
 *     本设备所在端口并再次复位该端口。随后置 POWERED，用分配的设备号发送
 *     SET_ADDRESS，等待 10 ms 后置 ADDRESS，读取完整设备描述符并转换多字节
 *     字段，读取并解析配置、汇总最大包长、下发 SET_CONFIGURATION，再按需读取
 *     厂商、产品与序列号字符串，置 CONFIGURED，打印公告信息，向设备模型注册
 *     设备及所有接口，最后对非根 hub 设备发送 USB_DEVICE_ADD 通知。
 *
 * @param[in,out] parent 设备所连接的父 hub，根 hub 枚举时为 NULL。
 * @param[in,out] dev 待枚举的设备，函数会更新其描述符、状态、包长与配置。
 *
 * @return 成功返回 VMM_OK；状态不符返回 VMM_ERR_INVALID；内存不足返回
 *     VMM_ERR_NOMEM；描述符读取、配置读取或设置失败时返回底层错误码；
 *     bMaxPacketSize0 非法返回 VMM_ERR_IO；找不到端口或端口复位失败返回
 *     VMM_ERR_FAIL。
 */

static int usb_hub_detect_new_device(struct usb_device *parent, struct usb_device *dev)
{
    uint32_t              i;
    uint8_t              *tmpbuf, addr;
    uint16_t              portstatus;
    int                   err, port = -1;
    enum usb_device_state state;

    usb_ref_device(dev);

    /* Sanity check on device state */
    state = usb_get_device_state(dev);

    if (state != USB_STATE_NOTATTACHED) {
        usb_dref_device(dev);
        return VMM_ERR_INVALID;
    }

    /* Alloc buffer for temporary read/writes */
    tmpbuf = vmm_zalloc(USB_BUFSIZ);

    if (!tmpbuf) {
        usb_dref_device(dev);
        return VMM_ERR_NOMEM;
    }

    /* We still haven't set the Address yet */
    addr        = dev->devnum;
    dev->devnum = 0;

    /* This is a Windows scheme of initialization sequence, with double
     * reset of the device (Linux uses the same sequence)
     * Some equipment is said to work only with such init sequence; this
     * patch is based on the work by Alan Stern:
     * http://sourceforge.net/mailarchive/forum.php?
     * thread_id=5729457&forum_id=5398
     */

    /*
     * send 64-byte GET-DEVICE-DESCRIPTOR request.  Since the descriptor is
     * only 18 bytes long, this will terminate with a short packet.  But if
     * the maxpacket size is 8 or 16 the device may be waiting to transmit
     * some more, or keeps on retransmitting the 8 byte header.
     */

    if (dev->speed == USB_SPEED_LOW) {
        dev->descriptor.bMaxPacketSize0 = 8;
        dev->maxpacketsize              = PACKET_SIZE_8;
    } else {
        dev->descriptor.bMaxPacketSize0 = 64;
        dev->maxpacketsize              = PACKET_SIZE_64;
    }

    dev->epmaxpacketin[0]  = dev->descriptor.bMaxPacketSize0;
    dev->epmaxpacketout[0] = dev->descriptor.bMaxPacketSize0;

    err                    = usb_get_descriptor(dev, USB_DT_DEVICE, 0, tmpbuf, 8);

    if (err) {
        vmm_printf("%s: usb_get_descriptor() failed\n", __func__);
        dev->devnum = addr;
        goto done;
    }

    memcpy(&dev->descriptor, tmpbuf, sizeof(dev->descriptor));

    dev->epmaxpacketin[0]  = dev->descriptor.bMaxPacketSize0;
    dev->epmaxpacketout[0] = dev->descriptor.bMaxPacketSize0;

    switch (dev->descriptor.bMaxPacketSize0) {
        case 8:
            dev->maxpacketsize = PACKET_SIZE_8;
            break;

        case 16:
            dev->maxpacketsize = PACKET_SIZE_16;
            break;

        case 32:
            dev->maxpacketsize = PACKET_SIZE_32;
            break;

        case 64:
            dev->maxpacketsize = PACKET_SIZE_64;
            break;

        default:
            vmm_printf("%s: invalid max packet size\n", __func__);
            err         = VMM_ERR_IO;
            dev->devnum = addr;
            goto done;
    }

    /* Mark device as attached */
    usb_set_device_state(dev, USB_STATE_ATTACHED);

    /* Find the port number we're at */
    if (parent) {
        int         j;
        irq_flags_t flags;

        vmm_spin_lock_irq_save(&parent->children_lock, flags);

        for (j = 0; j < parent->maxchild; j++) {
            if (parent->children[j] == dev) {
                port = j;
                break;
            }
        }

        vmm_spin_unlock_irq_restore(&parent->children_lock, flags);

        if (port < 0) {
            vmm_printf("%s: cannot locate device's port.\n", __func__);
            dev->devnum = addr;
            err         = VMM_ERR_FAIL;
            goto done;
        }

        /* reset the port for the second time */
        err = usb_hub_port_reset(parent, port, &portstatus);

        if (err) {
            vmm_printf("%s: couldn't reset port %d\n", __func__, port);
            dev->devnum = addr;
            goto done;
        }
    }

    /* Mark device as powered */
    usb_set_device_state(dev, USB_STATE_POWERED);

    err         = usb_set_address(dev, addr); /* set address */
    dev->devnum = addr;                       /* fail or success we restore back devnum */

    if (err < 0) {
        vmm_printf(
            "%s: device not accepting new address %" PRIu32 " "
            "(err=%d)\n",
            __func__, addr, err);
        goto done;
    }

    vmm_mdelay(10); /* Let the SET_ADDRESS settle */

    /* Mark device as address set */
    usb_set_device_state(dev, USB_STATE_ADDRESS);

    err = usb_get_descriptor(dev, USB_DT_DEVICE, 0, tmpbuf, sizeof(dev->descriptor));

    if (err) {
        vmm_printf(
            "%s: unable to get device descriptor "
            "(error=%d)\n",
            __func__, err);
        goto done;
    }

    memcpy(&dev->descriptor, tmpbuf, sizeof(dev->descriptor));

    /* Correct LE values */
    dev->descriptor.bcdUSB    = vmm_le16_to_cpu(dev->descriptor.bcdUSB);
    dev->descriptor.idVendor  = vmm_le16_to_cpu(dev->descriptor.idVendor);
    dev->descriptor.idProduct = vmm_le16_to_cpu(dev->descriptor.idProduct);
    dev->descriptor.bcdDevice = vmm_le16_to_cpu(dev->descriptor.bcdDevice);

    /* Only support for one config for now */
    err                       = usb_get_configuration_no(dev, tmpbuf, 0);

    if (err < 0) {
        vmm_printf(
            "%s: Cannot read configuration, "
            "skipping device %04x:%04x\n",
            __func__, dev->descriptor.idVendor, dev->descriptor.idProduct);
        goto done;
    }

    usb_parse_config(dev, tmpbuf, 0);
    usb_set_maxpacket(dev);

    /* We set the default configuration here */
    err = usb_set_configuration(dev, dev->config.desc.bConfigurationValue);

    if (err) {
        vmm_printf(
            "%s: failed to set default configuration "
            "error=%d\n",
            __func__, err);
        goto done;
    }

    /* Read device strings */
    memset(dev->manufacturer, 0, sizeof(dev->manufacturer));
    memset(dev->product, 0, sizeof(dev->product));
    memset(dev->serial, 0, sizeof(dev->serial));

    if (dev->descriptor.iManufacturer) {
        usb_string(dev, dev->descriptor.iManufacturer, dev->manufacturer, sizeof(dev->manufacturer));
    }

    if (dev->descriptor.iProduct) {
        usb_string(dev, dev->descriptor.iProduct, dev->product, sizeof(dev->product));
    }

    if (dev->descriptor.iSerialNumber) {
        usb_string(dev, dev->descriptor.iSerialNumber, dev->serial, sizeof(dev->serial));
    }

    /* Set device state to configured */
    usb_set_device_state(dev, USB_STATE_CONFIGURED);

    /* Inform everyone about new USB device */
    usb_announce_device(dev);

    /* Register new device to devdrv */
    vmm_device_driver_register_device(&dev->dev);

    /* Register interface devices to devdrv */
    for (i = 0; i < dev->config.no_of_intf; i++) {
        vmm_device_driver_register_device(&dev->config.intf[i].dev);
    }

    /* Inform everyone about new non-root-hub device */
    if (dev->dev.parent) {
        usb_notify_add_device(dev);
    }

done:
    /* Free temporary buffer */
    vmm_free(tmpbuf);

    /* Free the device this will decrease reference count */
    usb_dref_device(dev);

    return err;
}

/**
 * @brief 递归断开一个设备及其全部子设备
 *
 * @details 在 children_lock 保护下遍历子设备，先解锁再递归处理，避免递归
 *     期间持有父锁；遍历完成后把 maxchild 清零。随后把设备状态置为
 *     NOTATTACHED（会递归标记子树），注销所有接口设备，对非根设备发送
 *     USB_DEVICE_REMOVE，注销设备模型节点，冲刷与该设备相关的 hub 工作，
 *     最后递减设备引用计数。
 *
 * @param[in,out] dev 待断开的设备。
 */

static void usb_recursively_disconnect(struct usb_device *dev)
{
    int                   i;
    irq_flags_t           flags;
    struct usb_interface *intf;

    /* Disconnect the child devices first */
    vmm_spin_lock_irq_save(&dev->children_lock, flags);

    for (i = 0; i < dev->maxchild; ++i) {
        if (!dev->children[i]) {
            continue;
        }

        vmm_spin_unlock_irq_restore(&dev->children_lock, flags);
        usb_recursively_disconnect(dev->children[i]);
        vmm_spin_lock_irq_save(&dev->children_lock, flags);
    }

    dev->maxchild = 0;
    vmm_spin_unlock_irq_restore(&dev->children_lock, flags);

    /* Mark device as not attached */
    usb_set_device_state(dev, USB_STATE_NOTATTACHED);

    /* Unregister interface devices from devdrv */
    for (i = 0; i < dev->config.no_of_intf; i++) {
        intf = &dev->config.intf[i];
        vmm_device_driver_unregister_device(&intf->dev);
    }

    /* Inform everyone about removed non-root-hub devices */
    if (dev->dev.parent) {
        usb_notify_remove_device(dev);
    }

    /* Unregister from devdrv */
    vmm_device_driver_unregister_device(&dev->dev);

    /* Flush all HUB work related to this USB device */
    usb_hub_flush_dev_work(dev);

    /* Free the device */
    usb_dref_device(dev);
}

/**
 * @brief 处理 hub 端口的连接或使能变化
 *
 * @details 先清除 C_CONNECTION 变化位；若既无连接变化也无使能变化则直接
 *     返回。若端口原有子设备且当前已无连接，则递归断开旧设备。否则等待
 *     200 ms 后复位端口，再等待 200 ms，分配新的 usb_device，依据端口状态中的
 *     低速/高速位确定速度，把设备登记到父设备的 children[port]，最后交给
 *     usb_hub_detect_new_device() 枚举；枚举失败时递减引用、清空槽位并清除
 *     端口 ENABLE。
 *
 * @param[in,out] hub 端口所属的 hub。
 * @param[in] portsts 本次读取到的端口状态。
 * @param[in] port 从 0 开始的端口下标。
 *
 * @note 属代码现状，本批仅登记不改：usb_alloc_device() 可能返回 NULL，
 *     这里未检查便写入 usb->speed，存在空指针解引用；此外
 *     usb_alloc_device() 把设备放在 children[port]，随后又令
 *     usb->portnum = port + 1，而 usb_release_device() 直接用 portnum 作为
 *     父设备 children[] 的下标，导致释放时清错槽位（末端口还会越界），枚举
 *     失败路径同样会误清相邻端口。
 */

static void usb_hub_port_connect_change(struct usb_hub_device *hub, struct usb_port_status *portsts, int port)
{
    uint16_t           portstatus, portchange;
    uint16_t           portmask = (USB_PORT_STAT_LOW_SPEED | USB_PORT_STAT_HIGH_SPEED);
    irq_flags_t        flags;
    struct usb_device *usb;
    struct usb_device *dev = hub->dev;

    usb_ref_device(dev);

    portstatus = vmm_le16_to_cpu(portsts->wPortStatus);
    portchange = vmm_le16_to_cpu(portsts->wPortChange);

    DPRINTF(
        "%s: dev %s port %d status 0x%x, change 0x%x, %s\n", __func__, dev->dev.name, port + 1, portstatus, portchange,
        usb_hub_portspeed(portstatus));

    /* Clear the connection change status */
    usb_hub_clear_port_feature(dev, port + 1, USB_PORT_FEAT_C_CONNECTION);

    /* Skip if no connection change */
    if (!(portchange & USB_PORT_STAT_C_CONNECTION) && !(portchange & USB_PORT_STAT_C_ENABLE)) {
        goto done;
    }

    /* Disconnect any existing devices under this port */
    vmm_spin_lock_irq_save(&dev->children_lock, flags);

    if (dev->children[port] && !(portstatus & USB_PORT_STAT_CONNECTION)) {
        usb = dev->children[port];
        vmm_spin_unlock_irq_restore(&dev->children_lock, flags);
        usb_recursively_disconnect(usb);
        goto done;
    }

    vmm_spin_unlock_irq_restore(&dev->children_lock, flags);

    /* Wait for clear connection to finish */
    vmm_msleep(200);

    /* Reset the port */
    if (usb_hub_port_reset(dev, port, &portstatus) < 0) {
        vmm_printf("%s: cannot reset port %i!?\n", __func__, port + 1);
        goto done;
    }

    /* Wait for reset to finish */
    vmm_msleep(200);

    /* Allocate a new device struct for it */
    usb = usb_alloc_device(dev, dev->hcd, port);

    /* Determine device speed */
    switch (portstatus & portmask) {
        case USB_PORT_STAT_SUPER_SPEED:
            usb->speed = USB_SPEED_SUPER;
            break;

        case USB_PORT_STAT_HIGH_SPEED:
            usb->speed = USB_SPEED_HIGH;
            break;

        case USB_PORT_STAT_LOW_SPEED:
            usb->speed = USB_SPEED_LOW;
            break;

        default:
            usb->speed = USB_SPEED_FULL;
            break;
    }

    /* Update parent childer list */
    vmm_spin_lock_irq_save(&dev->children_lock, flags);
    dev->children[port] = usb;
    vmm_spin_unlock_irq_restore(&dev->children_lock, flags);
    usb->portnum = port + 1;

    /* Run it through the hoops (find a driver, etc) */
    if (usb_hub_detect_new_device(dev, usb) < 0) {
        /* Woops, disable the port */
        usb_dref_device(usb);
        vmm_spin_lock_irq_save(&dev->children_lock, flags);
        dev->children[port] = NULL;
        vmm_spin_unlock_irq_restore(&dev->children_lock, flags);
        DPRINTF("%s: disabling port %d\n", __func__, port + 1);
        usb_hub_clear_port_feature(dev, port + 1, USB_PORT_FEAT_ENABLE);
    }

done:
    usb_dref_device(dev);
}

/**
 * @brief 轮询一个 hub 的所有端口状态并处理变化
 *
 * @details hub 未配置时返回 VMM_ERR_INVALID。逐个读取端口状态，单个端口读取
 *     失败只跳过该端口。连接变化交给 usb_hub_port_connect_change()；使能变化
 *     清除 C_ENABLE；检测到挂起状态时清除 SUSPEND；过流变化清除
 *     C_OVER_CURRENT 并重新给所有端口上电；复位变化清除 C_RESET。
 *
 * @param[in,out] hub 待轮询的 hub。
 *
 * @return 未配置时返回 VMM_ERR_INVALID，其余情况返回 VMM_OK。
 */

static int usb_hub_poll_status(struct usb_hub_device *hub)
{
    int                                        i, err;
    uint16_t                                   portstatus, portchange;
    struct usb_device                         *dev = hub->dev;
    struct usb_port_status __cacheline_aligned portsts;

    if (!hub->configured) {
        vmm_printf("%s: Hub not configured\n", __func__);
        return VMM_ERR_INVALID;
    }

    usb_ref_device(dev);

    for (i = 0; i < dev->maxchild; i++) {
        err = usb_hub_get_port_status(dev, i + 1, &portsts);

        if (err < 0) {
            DPRINTF("%s: dev %s port %d get_port_status failed\n", __func__, dev->dev.name, i + 1);
            continue;
        }

        portstatus = vmm_le16_to_cpu(portsts.wPortStatus);
        portchange = vmm_le16_to_cpu(portsts.wPortChange);

        DPRINTF("%s: dev %s port %d status 0x%x change 0x%x\n", __func__, dev->dev.name, i + 1, portstatus, portchange);

        if (portchange & USB_PORT_STAT_C_CONNECTION) {
            DPRINTF("%s: dev %s port %d connection change\n", __func__, dev->dev.name, i + 1);
            usb_hub_port_connect_change(hub, &portsts, i);
        }

        if (portchange & USB_PORT_STAT_C_ENABLE) {
            DPRINTF("%s: dev %s port %d enable change\n", __func__, dev->dev.name, i + 1);
            usb_hub_clear_port_feature(dev, i + 1, USB_PORT_FEAT_C_ENABLE);
        }

        if (portstatus & USB_PORT_STAT_SUSPEND) {
            DPRINTF("%s: dev %s port %d suspend change\n", __func__, dev->dev.name, i + 1);
            usb_hub_clear_port_feature(dev, i + 1, USB_PORT_FEAT_SUSPEND);
        }

        if (portchange & USB_PORT_STAT_C_OVERCURRENT) {
            DPRINTF("%s: dev %s port %d over-current change\n", __func__, dev->dev.name, i + 1);
            usb_hub_clear_port_feature(dev, i + 1, USB_PORT_FEAT_C_OVER_CURRENT);
            usb_hub_power_on(hub);
        }

        if (portchange & USB_PORT_STAT_C_RESET) {
            DPRINTF("%s: dev %s port %d reset change\n", __func__, dev->dev.name, i + 1);
            usb_hub_clear_port_feature(dev, i + 1, USB_PORT_FEAT_C_RESET);
        }
    }

    usb_dref_device(dev);

    return VMM_OK;
}

/*
 * ==================== USB Hub Monitor Work ====================
 */

#define USB_HUB_MON_EVENT_NSECS 2000000000ULL
static struct usb_hub_work usb_hub_mon_work;
static vmm_timer_event_t   usb_hub_mon_event;

/**
 * @brief hub 周期性监控工作项的处理函数
 *
 * @details 统计当前 hub 数量并按下标逐个取出、轮询；遇到空指针提前结束。
 *     无论各 hub 轮询结果如何，最后都重新启动 2 秒的监控定时器。
 *
 * @param[in] work 工作项本身，函数未使用其字段。
 *
 * @return 始终返回 VMM_OK。
 */

static int usb_hub_mon_work_func(struct usb_hub_work *work)
{
    int                    i, err;
    uint32_t               count = usb_hub_count();
    struct usb_hub_device *hub;

    for (i = 0; i < count; i++) {
        hub = usb_hub_get(i);

        if (!hub) {
            break;
        }

        err = usb_hub_poll_status(hub);

        if (err) {
            vmm_printf("%s: Hub status poll failed (error %d)\n", __func__, err);
        }
    }

    vmm_timer_event_start(&usb_hub_mon_event, USB_HUB_MON_EVENT_NSECS);

    return VMM_OK;
}

/**
 * @brief hub 监控定时器到期回调
 *
 * @details 把静态的 usb_hub_mon_work 放入 hub 工作队列，由 hubd 线程执行实际
 *     轮询。
 *
 * @param[in] ev 到期的定时器事件，未使用。
 */

static void usb_hub_mon_event_func(vmm_timer_event_t *ev)
{
    usb_hub_queue_work(&usb_hub_mon_work);
}

/**
 * @brief hub 驱动探测回调
 *
 * @details 依次校验接口类为 USB_CLASS_HUB、子类为 0 或 1、恰好一个端点、
 *     端点为 IN 方向且传输类型为中断；任一条件不满足返回 VMM_ERR_NODEV。
 *     校验通过后打印发现信息并调用 usb_hub_configure()。
 *
 * @param[in,out] intf 待探测的接口，成功后其 hub 被配置。
 * @param[in] id 匹配到的设备 ID，未使用。
 *
 * @return 不匹配返回 VMM_ERR_NODEV；否则返回 usb_hub_configure() 的结果。
 */

static int usb_hub_driver_probe(struct usb_interface *intf, const struct usb_device_id *id)
{
    struct usb_device              *dev = interface_to_usbdev(intf);
    struct usb_endpoint_descriptor *ep  = &intf->ep_desc[0];

    /* Is it a hub? */
    if (intf->desc.bInterfaceClass != USB_CLASS_HUB) {
        return VMM_ERR_NODEV;
    }

    /* Some hubs have a subclass of 1, which AFAICT according to the */
    /*  specs is not defined, but it works */
    if ((intf->desc.bInterfaceSubClass != 0) && (intf->desc.bInterfaceSubClass != 1)) {
        return VMM_ERR_NODEV;
    }

    /* Multiple endpoints? What kind of mutant ninja-hub is this? */
    if (intf->desc.bNumEndpoints != 1) {
        return VMM_ERR_NODEV;
    }

    /* Output endpoint? Curiousier and curiousier.. */
    if (!(ep->bEndpointAddress & USB_DIR_IN)) {
        return VMM_ERR_NODEV;
    }

    /* If it's not an interrupt endpoint, we'd better punt! */
    if ((ep->bmAttributes & 3) != 3) {
        return VMM_ERR_NODEV;
    }

    /* We found a hub */
    vmm_printf("%s: USB hub found\n", intf->dev.name);

    /* Configure the hub */
    return usb_hub_configure(dev, intf);
}

/**
 * @brief hub 驱动断开回调
 *
 * @details 按设备与接口查找 hub 实例，找到后从全局链表摘除并释放其内存；
 *     未找到则直接返回。
 *
 * @param[in] intf 正在断开的接口。
 */

static void usb_hub_driver_disconnect(struct usb_interface *intf)
{
    struct usb_hub_device *hub = usb_hub_find(interface_to_usbdev(intf), intf);

    if (!hub) {
        return;
    }

    /* Remove the hub from global list */
    usb_hub_remove(hub);

    /* Free the hub */
    usb_hub_free(hub);
}

static const struct usb_device_id usb_hub_driver_id_table[] = {
    {.match_flags = USB_DEVICE_ID_MATCH_DEVICE_CLASS, .bDeviceClass = USB_CLASS_HUB},
    {.match_flags = USB_DEVICE_ID_MATCH_INT_CLASS, .bInterfaceClass = USB_CLASS_HUB},
    {}  /* Terminating entry */
};

static struct usb_driver usb_hub_driver = {
    .name       = "usb_hub",
    .id_table   = usb_hub_driver_id_table,
    .probe      = usb_hub_driver_probe,
    .disconnect = usb_hub_driver_disconnect,
};

/**
 * @brief 新设备枚举工作项的处理函数
 *
 * @details 从 work->dev 取得设备，若其设备模型有父节点则转换为 usb_device
 *     作为父 hub，否则父 hub 为 NULL（根 hub 情形），然后调用
 *     usb_hub_detect_new_device()。
 *
 * @param[in] work 携带目标设备的工作项。
 *
 * @return 枚举结果，含义同 usb_hub_detect_new_device()。
 */

static int usb_new_device_work(struct usb_hub_work *work)
{
    struct usb_device *dev    = work->dev;
    struct usb_device *parent = (dev->dev.parent) ? to_usb_device(dev->dev.parent) : NULL;

    return usb_hub_detect_new_device(parent, dev);
}

/**
 * @brief 异步启动新设备枚举
 *
 * @details 为 usb_new_device_work 分配工作项并投入 hub 工作队列；分配失败时
 *     静默放弃。
 *
 * @param[in,out] dev 待枚举的设备。
 */

static void usb_new_device(struct usb_device *dev)
{
    struct usb_hub_work *w;

    w = usb_hub_alloc_work(usb_new_device_work, dev);

    if (w) {
        usb_hub_queue_work(w);
    }
}

/**
 * @brief 设备断开工作项的处理函数
 *
 * @details 仅当设备状态为 USB_STATE_NOTATTACHED 时才执行递归断开，否则返回
 *     VMM_ERR_INVALID，避免重复或错误地拆除仍连接的设备。
 *
 * @param[in] work 携带目标设备的工作项。
 *
 * @return 成功返回 VMM_OK；状态不符返回 VMM_ERR_INVALID。
 */

static int usb_disconnect_work(struct usb_hub_work *work)
{
    struct usb_device *dev = work->dev;

    /* Sanity check on device state */
    if (usb_get_device_state(dev) != USB_STATE_NOTATTACHED) {
        return VMM_ERR_INVALID;
    }

    /* recursively disconnect this device and all child devices */
    usb_recursively_disconnect(dev);

    return VMM_OK;
}

/**
 * @brief 异步启动设备断开流程
 *
 * @details 为 usb_disconnect_work 分配工作项并投入 hub 工作队列；分配失败时
 *     静默放弃。
 *
 * @param[in,out] dev 待断开的设备。
 */

static void usb_disconnect(struct usb_device *dev)
{
    struct usb_hub_work *w;

    w = usb_hub_alloc_work(usb_disconnect_work, dev);

    if (w) {
        usb_hub_queue_work(w);
    }
}

/**
 * @brief 处理 USB 核心事件通知
 *
 * @details 只关心没有父设备的根 hub：收到 USB_DEVICE_ADD 时异步枚举该根 hub，
 *     收到 USB_DEVICE_REMOVE 时异步断开它，两种情况都返回 NOTIFY_OK；其他
 *     事件或非根设备返回 NOTIFY_DONE。
 *
 * @param[in] nb 通知块本身，未使用。
 * @param[in] event 事件编号，如 USB_DEVICE_ADD、USB_DEVICE_REMOVE。
 * @param[in,out] data 事件关联的 usb_device。
 *
 * @return NOTIFY_OK 表示事件已处理，NOTIFY_DONE 表示不关心。
 */

static int usb_hub_notifier_call(vmm_notifier_block_t *nb, uint64_t event, void *data)
{
    int                ret = NOTIFY_DONE;
    struct usb_device *dev;

    /* We only care about root hub devices */
    switch (event) {
        case USB_DEVICE_ADD:
            dev = data;

            if (!dev->dev.parent) {
                usb_new_device(dev);
                ret = NOTIFY_OK;
            }

            break;

        case USB_DEVICE_REMOVE:
            dev = data;

            if (!dev->dev.parent) {
                usb_disconnect(dev);
                ret = NOTIFY_OK;
            }

            break;

        default:
            break;
    };

    return ret;
}

static vmm_notifier_block_t usb_hub_nb = {
    .notifier_call = usb_hub_notifier_call,
};

/**
 * @brief 初始化 USB hub 子系统
 *
 * @details 注册 hub 驱动，创建并启动名为 hubd 的工作线程，初始化 2 秒周期的
 *     监控工作项与定时器，最后注册根 hub 事件通知。
 *
 * @return 全部成功返回 VMM_OK；驱动注册失败返回其错误码；线程创建失败返回
 *     VMM_ERR_FAIL。
 *
 * @note 属代码现状，本批仅登记不改：线程创建失败时直接返回，未调用
 *     usb_deregister() 撤销已注册的 hub 驱动。
 */

int __init usb_hub_init(void)
{
    int rc;

    /* Register hub driver */
    rc = usb_register(&usb_hub_driver);

    if (rc) {
        return rc;
    }

    /* Create hub worker thread */
    usb_hub_worker_thread = vmm_threads_create("hubd", usb_hub_worker_main, NULL, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!usb_hub_worker_thread) {
        return VMM_ERR_FAIL;
    }

    vmm_threads_start(usb_hub_worker_thread);

    /* Initialize hub monitor work */
    usb_hub_init_work(&usb_hub_mon_work, usb_hub_mon_work_func, FALSE, NULL);
    INIT_TIMER_EVENT(&usb_hub_mon_event, usb_hub_mon_event_func, NULL);
    vmm_timer_event_start(&usb_hub_mon_event, USB_HUB_MON_EVENT_NSECS);

    /* Register event notifier */
    usb_register_notify(&usb_hub_nb);

    return VMM_OK;
}

/**
 * @brief 反初始化 USB hub 子系统
 *
 * @details 依次注销事件通知、停止监控定时器、停止并销毁 hubd 线程、冲刷所有
 *     待处理工作项，最后注销 hub 驱动。
 */

void __exit usb_hub_exit(void)
{
    /* Unregister event notifier */
    usb_unregister_notify(&usb_hub_nb);

    /* Stop hub monitor work */
    vmm_timer_event_stop(&usb_hub_mon_event);

    /* Destroy hub worker thread */
    if (usb_hub_worker_thread) {
        vmm_threads_stop(usb_hub_worker_thread);
        vmm_threads_destroy(usb_hub_worker_thread);
    }

    /* Flush all pending work */
    usb_hub_flush_all_work();

    /* Unregister hub driver */
    usb_deregister(&usb_hub_driver);
}
