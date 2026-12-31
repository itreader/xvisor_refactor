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
 * @file message.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Implementation of usb device message APIs
 */

#include <drv/usb.h>
#include <drv/usb/hcd.h>
#include <vmm_cache.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#undef DEBUG

#if defined(DEBUG)
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define USB_BUFSIZ 512

/**
 * @brief 同步消息接口的 URB 完成回调
 *
 * @details 各同步封装（usb_control_msg 等）把栈上的 vmm_completion_t 挂在
 *      urb->context 上，本回调只做 vmm_completion_complete()，唤醒正在等待的
 *      调用线程。
 *
 * @param[in] u 已完成的 URB，其 context 必须是 vmm_completion_t 指针。
 */

static void urb_request_complete(struct urb *u)
{
    vmm_completion_t *uc = u->context;

    vmm_completion_complete(uc);
}

/**
 * @brief 同步发送一次控制传输
 *
 * @details 在栈上构造 usb_ctrlrequest（多字节字段转小端）、URB 与完成量，用
 *      usb_fill_control_urb() 填充后直接 usb_hcd_submit_urb() 提交，然后等待
 *      完成：timeout 小于 1 时无限等待，否则按 timeout 毫秒换算成纳秒调用
 *      vmm_completion_wait_timeout()。返回后检查 URB 的 status 与
 *      actual_length，把结果回填给调用者。
 *
 * @param[in] dev 目标设备。
 * @param[in] pipe 控制管道（通常 usb_sndctrlpipe/usb_rcvctrlpipe）。
 * @param[in] request 请求码 bRequest。
 * @param[in] requesttype bRequestType（方向、类型、接收者）。
 * @param[in] value wValue。
 * @param[in] index wIndex。
 * @param[in,out] data 数据缓冲，可为 NULL。
 * @param[in] size 数据长度，写入 wLength。
 * @param[out] actual_length 可选，返回实际传输字节数。
 * @param[in] timeout 超时毫秒数，小于 1 表示一直等待。
 *
 * @return VMM_OK 表示传输成功；提交失败返回 HCD 错误码；等待失败返回超时/
 *      唤醒错误码；URB 状态为负时返回该状态。
 *
 * @note 属代码现状，本批仅登记不改：等待超时后直接返回，没有 usb_unlink_urb()
 *      撤销仍挂在 HCD 队列中的 URB，而 URB、setup 包与完成量都在本函数栈上，
 *      超时返回后 HCD 可能访问已失效的栈内存。
 */

int usb_control_msg(
    struct usb_device *dev, uint32_t pipe, uint8_t request, uint8_t requesttype, uint16_t value, uint16_t index, void *data, uint16_t size,
    int *actual_length, int timeout)
{
    int                                        rc;
    uint64_t                                   tout;
    struct urb                                 u;
    vmm_completion_t                           uc;
    struct usb_ctrlrequest __cacheline_aligned setup;

    DPRINTF(
        "%s: pipe=0x%X request=0x%X requesttype=0x%X value=0x%X "
        "index=0x%X data=0x%p size=0x%X timeout=0x%x\n",
        __func__, pipe, request, requesttype, value, index, data, size, timeout);

    /* Initialize setup packet */
    setup.bRequestType = requesttype;
    setup.bRequest     = request;
    setup.wValue       = vmm_cpu_to_le16(value);
    setup.wIndex       = vmm_cpu_to_le16(index);
    setup.wLength      = vmm_cpu_to_le16(size);

    /* Initialize URB */
    usb_init_urb(&u);

    /* Initialize URB completion */
    INIT_COMPLETION(&uc);

    /* Fill URB */
    usb_fill_control_urb(&u, dev, pipe, (uint8_t *)&setup, data, size, urb_request_complete, &uc);

    /* Submit URB */
    rc = usb_hcd_submit_urb(&u);

    if (rc) {
        return rc;
    }

    /* Wait for completion */
    if (timeout < 1) {
        vmm_completion_wait(&uc);
        rc = VMM_OK;
    } else {
        tout = timeout * 1000000ULL;
        rc   = vmm_completion_wait_timeout(&uc, &tout);
    }

    if (rc) {
        return rc;
    }

    /* If URB failed then return status */
    if (u.status < 0) {
        return u.status;
    }

    /* Return actual transfer length */
    if (actual_length) {
        *actual_length = u.actual_length;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_control_msg);

/**
 * @brief 同步发送一次中断传输
 *
 * @details 在栈上初始化 URB 与完成量，用 usb_fill_int_urb() 按 interval 填充
 *      中断管道后提交，并无限期等待完成；返回时若有 URB 状态错误则上抛。
 *
 * @param[in] dev 目标设备。
 * @param[in] pipe 中断管道。
 * @param[in,out] data 数据缓冲。
 * @param[in] len 数据长度。
 * @param[in] interval 轮询间隔，单位由 HCD 解释。
 *
 * @return VMM_OK 表示成功；否则为提交错误码或 URB 的负状态。
 */

int usb_interrupt_msg(struct usb_device *dev, uint32_t pipe, void *data, int len, int interval)
{
    int              rc;
    struct urb       u;
    vmm_completion_t uc;

    DPRINTF("%s: pipe=0x%X data=0x%p len=0x%X interval=0x%X\n", __func__, pipe, data, len, interval);

    /* Initialize URB */
    usb_init_urb(&u);

    /* Initialize URB completion */
    INIT_COMPLETION(&uc);

    /* Fill Interrupt URB */
    usb_fill_int_urb(&u, dev, pipe, data, len, urb_request_complete, &uc, interval);

    /* Submit URB */
    rc = usb_hcd_submit_urb(&u);

    if (rc) {
        return rc;
    }

    /* Wait for completion */
    vmm_completion_wait(&uc);

    /* If URB failed then return status */
    if (u.status < 0) {
        return u.status;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_interrupt_msg);

/**
 * @brief 同步发送一次批量传输
 *
 * @details 与 usb_control_msg() 相同的等待模型：栈上 URB + 完成量，填充批量
 *      管道后提交，timeout 小于 1 时无限等待，否则按毫秒换算纳秒限时等待；
 *      成功后回填 actual_length。
 *
 * @param[in] dev 目标设备。
 * @param[in] pipe 批量管道。
 * @param[in,out] data 数据缓冲。
 * @param[in] len 数据长度。
 * @param[out] actual_length 可选，返回实际传输字节数。
 * @param[in] timeout 超时毫秒数，小于 1 表示一直等待。
 *
 * @return VMM_OK 表示成功；否则为提交/等待错误码或 URB 的负状态。
 *
 * @note 属代码现状，本批仅登记不改：与 usb_control_msg() 相同，超时后未撤销
 *      URB，HCD 之后可能访问已退栈的 URB 与完成量。
 */

int usb_bulk_msg(struct usb_device *dev, uint32_t pipe, void *data, int len, int *actual_length, int timeout)
{
    int              rc;
    uint64_t         tout;
    struct urb       u;
    vmm_completion_t uc;

    DPRINTF("%s: pipe=0x%X data=0x%p len=0x%X timeout=0x%X\n", __func__, pipe, data, len, timeout);

    /* Initialize URB */
    usb_init_urb(&u);

    /* Initialize URB completion */
    INIT_COMPLETION(&uc);

    /* Fill Bulk URB */
    usb_fill_bulk_urb(&u, dev, pipe, data, len, urb_request_complete, &uc);

    /* Submit URB */
    rc = usb_hcd_submit_urb(&u);

    if (rc) {
        return rc;
    }

    /* Wait for completion */
    if (timeout < 1) {
        vmm_completion_wait(&uc);
        rc = VMM_OK;
    } else {
        tout = timeout * 1000000ULL;
        rc   = vmm_completion_wait_timeout(&uc, &tout);
    }

    if (rc) {
        return rc;
    }

    /* If URB failed then return status */
    if (u.status < 0) {
        return u.status;
    }

    /* Return actual transfer length */
    if (actual_length) {
        *actual_length = u.actual_length;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_bulk_msg);

/**
 * @brief 查询某管道对应端点的最大包长
 *
 * @details 按管道方向选择 epmaxpacketin 或 epmaxpacketout 数组，用管道中
 *      bits 15..18 的端点号作下标取值；数组由设备枚举时按端点描述符填充。
 *
 * @param[in] dev 目标设备。
 * @param[in] pipe 已编码方向与端点号的管道。
 *
 * @return 该端点的最大包长（字节）；端点号超出 0..15 时行为未定义。
 */
int usb_maxpacket(struct usb_device *dev, uint32_t pipe)
{
    /* direction is out -> use emaxpacket out */
    if ((pipe & USB_DIR_IN) == 0) {
        return dev->epmaxpacketout[((pipe >> 15) & 0xf)];
    } else {
        return dev->epmaxpacketin[((pipe >> 15) & 0xf)];
    }
}

VMM_ERR_XPORT_SYMBOL(usb_maxpacket);

/**
 * @brief 读取设备的标准描述符
 *
 * @details 以 USB_REQ_GET_DESCRIPTOR、方向 IN、接收者设备发送控制传输，
 *      wValue 由描述符类型左移 8 位加索引组成，wIndex 固定为 0。
 *
 * @param[in] dev 目标设备。
 * @param[in] desctype 描述符类型（USB_DT_DEVICE 等）。
 * @param[in] descindex 同类描述符的索引。
 * @param[out] buf 接收缓冲区。
 * @param[in] size 期望读取的字节数。
 *
 * @return VMM_OK 表示成功；否则为控制传输的错误码。
 */

int usb_get_descriptor(struct usb_device *dev, uint8_t desctype, uint8_t descindex, void *buf, int size)
{
    return usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_DIR_IN, (desctype << 8) + descindex, 0, buf, size, NULL, USB_CNTL_TIMEOUT);
}

VMM_ERR_XPORT_SYMBOL(usb_get_descriptor);

/**
 * @brief 带重试地读取一个字符串描述符
 *
 * @details 最多尝试 3 次 GET_DESCRIPTOR(STRING) 控制传输：成功时把实际读取
 *      长度（由 actual_length 输出）作为结果返回，失败则重试。部分设备首次
 *      访问会失败，因此需要重试。
 *
 * @param[in] dev 目标设备。
 * @param[in] langid 语言 ID，写入 wIndex。
 * @param[in] index 字符串描述符索引。
 * @param[out] buf 接收缓冲区。
 * @param[in] size 期望读取的字节数。
 *
 * @return 成功返回实际读取的字节数；三次都失败时返回最后一次的错误码。
 */

static int usb_get_string(struct usb_device *dev, unsigned short langid, unsigned char index, void *buf, int size)
{
    int i, result, len = 0;

    for (i = 0; i < 3; ++i) {
        /* some devices are flaky */
        result = usb_control_msg(
            dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_DIR_IN, (USB_DT_STRING << 8) + index, langid, buf, size, &len,
            USB_CNTL_TIMEOUT);

        if (result == VMM_OK) {
            result = len;
            break;
        }
    }

    return result;
}

/**
 * @brief 修正部分设备返回的畸形字符串描述符
 *
 * @details 描述符前两个字节（长度与类型）都为 0 时，从头按 UTF-16LE 逐字符
 *      扫描，遇到不可打印字符或非零高字节即停止；若找到的有效长度大于 2，
 *      就把描述符首字节与 *length 都改写为该长度。
 *
 * @param[in,out] buf 字符串描述符缓冲。
 * @param[in,out] length 描述符当前长度，可能被改小。
 */

static void usb_try_string_workarounds(unsigned char *buf, int *length)
{
    int newlength, oldlength = *length;

    for (newlength = 2; newlength + 1 < oldlength; newlength += 2) {
        if (!vmm_is_printable(buf[newlength]) || buf[newlength + 1]) {
            break;
        }
    }

    if (newlength > 2) {
        buf[0]  = newlength;
        *length = newlength;
    }
}

/**
 * @brief 读取并规整一个字符串描述符
 *
 * @details 先按 255 字节尝试读取；结果不足 2 字节时改读 2 字节取长度，再按该
 *      长度重读。成功（rc >= 2）后：若前两字节全 0 则调用
 *      usb_try_string_workarounds() 修正；若描述符自报长度小于实际读取长度则
 *      截断；最后把长度向下取偶。不足 2 字节的结果统一返回 -1。
 *
 * @param[in] dev 目标设备。
 * @param[in] langid 语言 ID。
 * @param[in] index 字符串索引，0 表示取语言 ID 表。
 * @param[out] buf 至少 255 字节的缓冲区，返回规整后的描述符。
 *
 * @return 成功返回规整后的长度（偶数且不小于 2）；失败返回 -1。
 */

static int usb_string_sub(struct usb_device *dev, uint32_t langid, uint32_t index, unsigned char *buf)
{
    int rc;

    /* Try to read the string descriptor by asking for the maximum
     * possible number of bytes */
    rc = usb_get_string(dev, langid, index, buf, 255);

    /* If that failed try to read the descriptor length, then
     * ask for just that many bytes */
    if (rc < 2) {
        rc = usb_get_string(dev, langid, index, buf, 2);

        if (rc == 2) {
            rc = usb_get_string(dev, langid, index, buf, buf[0]);
        }
    }

    if (rc >= 2) {
        if (!buf[0] && !buf[1]) {
            usb_try_string_workarounds(buf, &rc);
        }

        /* There might be extra junk at the end of the descriptor */
        if (buf[0] < rc) {
            rc = buf[0];
        }

        rc = rc - (rc & 1); /* force a multiple of two */
    }

    if (rc < 2) {
        rc = -1;
    }

    return rc;
}

/**
 * @brief 读取字符串描述符并转换为 ASCII 字符串
 *
 * @details 参数校验后分配 512 字节临时缓冲；设备尚未确定语言 ID 时先读
 *      描述符 0，取其第一个语言 ID 缓存到 dev->string_langid，并置
 *      have_langid。随后读取目标字符串，把 UTF-16LE 逐字符转成单字节：高字节
 *      非 0 的字符用 '?' 代替，输出始终以 0 结尾且至少保留一个字节给结尾符。
 *
 * @param[in] dev 目标设备。
 * @param[in] index 字符串描述符索引，必须非 0。
 * @param[out] buf 输出缓冲，至少 size 字节。
 * @param[in] size 输出缓冲大小。
 *
 * @return 成功返回写入的字符数；index 为 0、buf 为空或 size 为 0 返回
 *      VMM_ERR_INVALID；内存不足返回 VMM_ERR_NOMEM；读取失败返回负值。
 */

int usb_string(struct usb_device *dev, int index, char *buf, size_t size)
{
    int            err;
    uint32_t       u, idx;
    unsigned char *tbuf, *mybuf;

    if (size <= 0 || !buf || !index) {
        return VMM_ERR_INVALID;
    }

    mybuf = vmm_malloc(USB_BUFSIZ);

    if (!mybuf) {
        return VMM_ERR_NOMEM;
    }

    buf[0] = 0;
    tbuf   = &mybuf[0];

    /* get langid for strings if it's not yet known */
    if (!dev->have_langid) {
        err = usb_string_sub(dev, 0, 0, tbuf);

        if (err < 0) {
            DPRINTF(
                "%s: error getting string descriptor 0 "
                "(error=%d)\n",
                __func__, err);
            goto done;
        } else if (tbuf[0] < 4) {
            DPRINTF("%s: string descriptor 0 too short\n", __func__);
            err = VMM_ERR_INVALID;
            goto done;
        } else {
            dev->have_langid   = -1;
            dev->string_langid = tbuf[2] | (tbuf[3] << 8);
            /* always use the first langid listed */
            DPRINTF(
                "%s: USB device number %d default "
                "language ID 0x%x\n",
                __func__, dev->devnum, dev->string_langid);
        }
    }

    err = usb_string_sub(dev, dev->string_langid, index, tbuf);

    if (err < 0) {
        goto done;
    }

    size--; /* leave room for trailing NULL char in output buffer */

    for (idx = 0, u = 2; u < err; u += 2) {
        if (idx >= size) {
            break;
        }

        if (tbuf[u + 1]) {    /* high byte */
            buf[idx++] = '?'; /* non-ASCII character */
        } else {
            buf[idx++] = tbuf[u];
        }
    }

    buf[idx] = 0;

    err      = idx;

done:
    vmm_free(mybuf);
    return err;
}

VMM_ERR_XPORT_SYMBOL(usb_string);

/**
 * @brief 为接口选择备用设置（alternate setting）
 *
 * @details 先在 dev->config.intf[] 中按 bInterfaceNumber 找到接口；找不到则
 *      打印错误并返回 VMM_ERR_INVALID。若该接口只有一种备用设置，按 USB 2.0
 *      规范 9.4.10 直接返回成功（避免对只支持一种设置的设备发 SET_INTERFACE
 *      导致 STALL）。否则发送 SET_INTERFACE 控制请求，wValue 为 alternate、
 *      wIndex 为 ifnum。
 *
 * @param[in] dev 目标设备。
 * @param[in] ifnum 接口号。
 * @param[in] alternate 目标备用设置编号。
 *
 * @return VMM_OK 表示成功（含单设置直接返回的情形）；否则为控制传输错误码。
 *
 * @note 属代码现状，本批仅登记不改：请求成功后没有把新的备用设置写回
 *      intf->act_altsetting，接口状态与实际硬件配置不一致。
 */

int usb_set_interface(struct usb_device *dev, int ifnum, int alternate)
{
    struct usb_interface *intf = NULL;
    int                   ret, i;

    for (i = 0; i < dev->config.desc.bNumInterfaces; i++) {
        if (dev->config.intf[i].desc.bInterfaceNumber == ifnum) {
            intf = &dev->config.intf[i];
            break;
        }
    }

    if (!intf) {
        vmm_printf("%s: selecting invalid interface %d", __func__, ifnum);
        return VMM_ERR_INVALID;
    }

    /* We should return now for devices with only one alternate setting.
     * According to 9.4.10 of the Universal Serial Bus Specification
     * Revision 2.0 such devices can return with a STALL. This results in
     * some USB sticks timeouting during initialization and then being
     * unusable in U-Boot.
     */
    if (intf->num_altsetting == 1) {
        return VMM_OK;
    }

    ret = usb_control_msg(
        dev, usb_sndctrlpipe(dev, 0), USB_REQ_SET_INTERFACE, USB_RECIP_INTERFACE, alternate, ifnum, NULL, 0, NULL, USB_CNTL_TIMEOUT * 5);

    if (ret < 0) {
        return ret;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_set_interface);

/**
 * @brief 读取指定配置的完整配置描述符
 *
 * @details 先读 9 字节配置描述符头取得 wTotalLength，若超过 USB_BUFSIZ 则打印
 *      错误并返回 VMM_ERR_NOMEM；否则按总长度重新读取完整的配置、接口与端点
 *      描述符链到调用者缓冲区。
 *
 * @param[in] dev 目标设备。
 * @param[out] buffer 接收缓冲，容量至少 USB_BUFSIZ。
 * @param[in] cfgno 配置索引。
 *
 * @return 成功返回实际读取的字节数；描述符读取失败返回其错误码；配置过长
 *      返回 VMM_ERR_NOMEM。
 */

int usb_get_configuration_no(struct usb_device *dev, uint8_t *buffer, int cfgno)
{
    int                           result;
    uint32_t                      tmp;
    struct usb_config_descriptor *config;

    config = (struct usb_config_descriptor *)&buffer[0];
    result = usb_get_descriptor(dev, USB_DT_CONFIG, cfgno, buffer, 9);

    if (result < 0) {
        vmm_printf("%s: unable to get descriptor, error %d\n", __func__, result);
        return result;
    }

    tmp = vmm_le16_to_cpu(config->wTotalLength);

    if (tmp > USB_BUFSIZ) {
        vmm_printf("%s: failed to get descriptor - too long: %d\n", __func__, tmp);
        return VMM_ERR_NOMEM;
    }

    result = usb_get_descriptor(dev, USB_DT_CONFIG, cfgno, buffer, tmp);
    DPRINTF("%s: cfgno %d, result %d, wLength %d\n", __func__, cfgno, result, tmp);

    return result;
}

VMM_ERR_XPORT_SYMBOL(usb_get_configuration_no);

/**
 * @brief 读取类特定描述符
 *
 * @details 以 USB_RECIP_INTERFACE | USB_DIR_IN 的方向与接收者发送
 *      GET_DESCRIPTOR，wValue 为类型左移 8 位加 id，wIndex 为接口号。
 *
 * @param[in] dev 目标设备。
 * @param[in] ifnum 接口号。
 * @param[in] type 类描述符类型。
 * @param[in] id 描述符索引。
 * @param[out] buf 接收缓冲区。
 * @param[in] size 读取长度。
 *
 * @return VMM_OK 表示成功；否则为控制传输的错误码。
 */

int usb_get_class_descriptor(struct usb_device *dev, int ifnum, uint8_t type, uint8_t id, void *buf, uint32_t size)
{
    return usb_control_msg(
        dev, usb_rcvctrlpipe(dev, 0), USB_REQ_GET_DESCRIPTOR, USB_RECIP_INTERFACE | USB_DIR_IN, (type << 8) + id, ifnum, buf, size, NULL,
        USB_CNTL_TIMEOUT);
}

VMM_ERR_XPORT_SYMBOL(usb_get_class_descriptor);

/**
 * @brief 清除端点 HALT 特性并复位数据翻转
 *
 * @details 由管道取出端点号与方向拼成 wIndex，发送 CLEAR_FEATURE
 *      (ENDPOINT_HALT, 值 0) 控制请求；成功后调用 usb_endpoint_running() 恢复
 *      端点，并用 usb_settoggle() 把数据翻转位置 0。按注释说明，不读取端点
 *      状态确认复位结果，以免部分设备因此挂死。
 *
 * @param[in] dev 目标设备。
 * @param[in] pipe 要清除的端点所在管道。
 *
 * @return VMM_OK 表示清除成功；否则为控制传输的错误码。
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int usb_clear_halt(struct usb_device *dev, uint32_t pipe)
{
    int result;
    int endp = usb_pipeendpoint(pipe) | (usb_pipein(pipe) << 7);

    result   = usb_control_msg(dev, usb_sndctrlpipe(dev, 0), USB_REQ_CLEAR_FEATURE, USB_RECIP_ENDPOINT, 0, endp, NULL, 0, NULL, USB_CNTL_TIMEOUT * 3);

    /* don't clear if failed */
    if (result < 0) {
        return result;
    }

    /* NOTE: we do not get status and verify reset was successful
     * as some devices are reported to lock up upon this check..
     */

    usb_endpoint_running(dev, usb_pipeendpoint(pipe), usb_pipeout(pipe));

    /* toggle is reset on clear */
    usb_settoggle(dev, usb_pipeendpoint(pipe), usb_pipeout(pipe), 0);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(usb_clear_halt);
