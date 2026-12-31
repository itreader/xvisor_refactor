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
 * @file simple_frame_buffer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 简易帧缓冲（simple_frame_buffer）显示模拟器。
 * @details 该模拟器向客户机呈现一段只读的帧缓冲描述寄存器（魔数、厂商、
 *          版本、显示模式名、宽、高、stride 以及帧缓冲基址的高/低 32 位），
 *          客户机 Linux 的 simple-framebuffer/platform-framebuffer 驱动可
 *          据此直接映射显存。模拟器侧把它接到虚拟显示子系统：
 *          invalidate 清空画布，pixeldata 把帧缓冲映射到宿主机物理地址，
 *          update 通过 drawfn 例程把脏行位块拷贝到帧缓冲并刷新对应区域。
 *          显示模式（r5g6b5/a8r8g8b8 等）与字节序由设备树属性 mode、
 *          order 决定，也可在使能 CONFIG_FB 时匹配宿主机 fbdev 的当前模式。
 *          客户机地址空间事件用于（重新）解析 base 属性并设置 fb_base。
 */

#include <drv/frame_buffer.h>
#include <libs/stringlib.h>
#include <vio/vmm_pixel_ops.h>
#include <vio/vmm_virtual_display.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>

#include "drawfn.h"

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC                     "Simple Framebuffer Emulator"
#define MODULE_AUTHOR                   "Anup Patel"
#define MODULE_LICENSE                  "GPL"
#define MODULE_IPRIORITY                (VMM_VDISPLAY_IPRIORITY + 1)
#define MODULE_INIT                     simple_frame_buffer_emulator_init
#define MODULE_EXIT                     simple_frame_buffer_emulator_exit

/** @name 帧缓冲寄存器固定标识值
 *  @{
 */
#define SIMPLE_FRAME_BUFFER_MAGIC       0xa4a297a6 /* virt */ /**< 魔数，供客户机驱动识别本设备 */
#define SIMPLE_FRAME_BUFFER_VENDOR      0x52535658 /* XVSR */ /**< 厂商标识，小端读作字符串 "XVSR" */
#define SIMPLE_FRAME_BUFFER_VERSION_0_1 0x00000001            /**< 接口版本 0.1，与设备树 compatible 后缀对应 */
/** @} */

/**
 * @brief 简易帧缓冲模拟器状态
 *
 * @details 保存寄存器镜像（标识值、模式名、宽高、stride、帧缓冲基址）、
 *          由模式名解析出的 drawfn 绘制参数，以及关联的虚拟显示设备和
 *          客户机地址空间通知块。除 fb_base_avail/基址在事件回调中更新外，
 *          寄存器值在 probe 后基本只读；所有访问由 `lock` 自旋锁保护。
 */
struct simple_frame_buffer_state {
    vmm_emulate_device_t       *edev;            /**< 关联的模拟设备实例 */
    struct vmm_guest           *guest;           /**< 拥有该设备的客户机 */
    struct vmm_virtual_display *vdis;            /**< 关联的虚拟显示设备 */
    vmm_notifier_block_t        nb;              /**< 客户机地址空间事件通知块 */
    vmm_spinlock_t              lock;            /**< 保护本结构的自旋锁 */
    uint32_t                    magic;           /**< 魔数寄存器（只读） */
    uint32_t                    vendor;          /**< 厂商寄存器（只读） */
    uint32_t                    version;         /**< 版本寄存器，取自匹配项 eid->data */
    uint32_t                    reserved;        /**< 保留寄存器，恒为 0（vmm_zalloc 清零） */
    char                        mode[16];        /**< 显示模式名，每 32 位寄存器输出一字节（0x10~0x4c） */
    uint32_t                    bits_per_pixel;  /**< 每像素位数（16/24/32） */
    uint32_t                    bytes_per_pixel; /**< 每像素字节数，用于计算默认 stride */
    enum drawfn_bppmode         bppmode;         /**< drawfn 位宽模式 */
    enum drawfn_format          format;          /**< drawfn 颜色分量顺序（RGB/BGR） */
    enum drawfn_order           order;           /**< drawfn 像素排列顺序 */
    uint32_t                    width;           /**< 帧缓冲宽度（像素） */
    uint32_t                    height;          /**< 帧缓冲高度（像素） */
    uint32_t                    stride;          /**< 帧缓冲行跨度（字节） */
    bool                        fb_base_avail;   /**< 帧缓冲基址是否已由地址空间事件解析成功 */
    physical_addr_t             fb_base;         /**< 帧缓冲在客户机物理地址空间中的基址 */
    uint32_t                    fb_base_ms;      /**< 基址高 32 位寄存器 */
    uint32_t                    fb_base_ls;      /**< 基址低 32 位寄存器 */
};

/**
 * @brief          使整个虚拟显示画布失效
 *
 * @details        清空虚拟显示的 gfx 表面，用于模式切换或客户机重建显存
 *                 内容后强制全屏重绘。
 *
 * @param[in]      vdis 触发失效的虚拟显示设备
 */
static void simple_frame_buffer_display_invalidate(struct vmm_virtual_display *vdis)
{
    vmm_virtual_display_surface_gfx_clear(vdis);
}

/**
 * @brief          向虚拟显示子系统提供帧缓冲的像素数据位置
 *
 * @details        先确认基址已解析（fb_base_avail），再按 height*stride
 *                 的大小把客户机物理地址 fb_base 映射为宿主机物理地址，
 *                 并要求该区域同时具备 REAL、MEMORY、IS_RAM 属性、且映射
 *                 出的宿主大小不小于请求大小。全部满足时按 bits_per_pixel
 *                 初始化默认像素格式，输出行数=height、列数=width、
 *                 物理地址=宿主物理地址。
 *
 * @param[in]      vdis  请求像素数据的虚拟显示设备，其 private 指向状态
 * @param[out]     pf    输出默认像素格式
 * @param[out]     rows  输出行数（帧缓冲高度）
 * @param[out]     cols  输出列数（帧缓冲宽度）
 * @param[out]     pa    输出帧缓冲的宿主机物理地址
 *
 * @return         成功返回 VMM_OK；基址不可用返回 VMM_ERR_NOTAVAIL；
 *                 地址映射失败透传其错误码；区域属性不合法或映射尺寸
 *                 不足返回 VMM_ERR_INVALID
 */
static int simple_frame_buffer_display_pixeldata(
    struct vmm_virtual_display *vdis, struct vmm_pixelformat *pf, uint32_t *rows, uint32_t *cols, physical_addr_t *pa)
{
    int                               rc;
    uint32_t                          flags;
    physical_addr_t                   gpa, hpa;
    physical_size_t                   gsz, hsz;
    struct simple_frame_buffer_state *s = vmm_virtual_display_private(vdis);

    if (!s->fb_base_avail) {
        return VMM_ERR_NOTAVAIL;
    }

    gpa = s->fb_base;
    gsz = s->height * s->stride;
    rc  = vmm_guest_physical_map(s->guest, gpa, gsz, &hpa, &hsz, &flags);

    if (rc) {
        return rc;
    }

    if (!(flags & VMM_REGION_REAL) || !(flags & VMM_REGION_MEMORY) || !(flags & VMM_REGION_IS_RAM)) {
        return VMM_ERR_INVALID;
    }

    if (hsz < gsz) {
        return VMM_ERR_INVALID;
    }

    vmm_pixelformat_init_default(pf, s->bits_per_pixel);
    *rows = s->height;
    *cols = s->width;
    *pa   = hpa;

    return VMM_OK;
}

/**
 * @brief          把显示表面的脏区域刷入客户机帧缓冲
 *
 * @details        按表面色深选择 drawfn 函数表与目标像素宽度（16→2、
 *                 24→3、32→4 字节），色深不合法时打印错误并直接返回；
 *                 随后在锁保护下取出帧缓冲描述（基址、宽、高、stride 及
 *                 drawfn 的位宽/格式/顺序模式），解锁后以 stride 为源行宽、
 *                 目标行宽为"每像素字节数×宽度"调用 vmm_surface_update
 *                 完成位块拷贝，得到脏行区间 [first, last]；若 first 非负，
 *                 则通知虚拟显示刷新该区间对应的 gfx 区域。
 *
 * @param[in]      vdis 需要刷新的虚拟显示设备，其 private 指向状态
 * @param[in]      sf   待刷新的显示表面（保存客户机或宿主侧绘制的像素）
 *
 * @note           位块拷贝在锁外进行，依赖期间帧缓冲描述保持不变。
 * @note           未校验 fb_base_avail，基址尚未解析时仍会以 fb_base
 *                 （此时为 0）发起拷贝。
 */
static void simple_frame_buffer_display_update(struct vmm_virtual_display *vdis, struct vmm_surface *sf)
{
    drawfn                           *fntable;
    physical_addr_t                   gphys;
    int                               width, height, first, last;
    int                               dest_width, src_width;
    enum drawfn_format                fmt;
    enum drawfn_order                 order;
    enum drawfn_bppmode               bppmode;
    struct simple_frame_buffer_state *s = vmm_virtual_display_private(vdis);

    switch (vmm_surface_bits_per_pixel(sf)) {
        case 16:
            fntable    = drawfn_surface_fntable_16;
            dest_width = 2;
            break;

        case 24:
            fntable    = drawfn_surface_fntable_24;
            dest_width = 3;
            break;

        case 32:
            fntable    = drawfn_surface_fntable_32;
            dest_width = 4;
            break;

        default:
            vmm_printf("%s: Bad surface color depth\n", __func__);
            return;
    };

    vmm_spin_lock(&s->lock);

    src_width = s->stride;

    dest_width *= s->width;

    width   = s->width;

    height  = s->height;

    gphys   = s->fb_base;

    bppmode = s->bppmode;

    fmt     = s->format;

    order   = s->order;

    vmm_spin_unlock(&s->lock);

    first = 0;

    vmm_surface_update(
        sf, s->guest, gphys, width, height, src_width, dest_width, 0, fntable[DRAWFN_FNTABLE_INDEX(fmt, order, bppmode)], NULL, &first, &last);

    if (first >= 0) {
        vmm_virtual_display_surface_gfx_update(vdis, 0, first, width, last - first + 1);
    }
}

/**
 * @brief          读取帧缓冲描述寄存器
 *
 * @details        在锁保护下按 32 位偏移返回寄存器镜像：
 *                 0x00 魔数、0x04 厂商、0x08 版本、0x0c 保留；
 *                 0x10~0x4c 为模式名 mode[] 的逐字节内容（每寄存器一字节）；
 *                 0x50 宽度、0x54 高度、0x58 行跨度、
 *                 0x5c 帧缓冲基址高 32 位、0x60 帧缓冲基址低 32 位。
 *                 其他偏移不写出 dst。
 *
 * @param[in]      edev   模拟设备实例，edev->private 指向帧缓冲状态
 * @param[in]      offset 设备窗口内的字节偏移
 * @param[out]     dst    存放读取到的 32 位寄存器值
 * @param[in]      size   本次访问宽度（本实现未使用，一律按 32 位处理）
 *
 * @return         命中已定义寄存器返回 VMM_OK；偏移未知返回 VMM_ERR_FAIL
 */
static int simple_frame_buffer_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    int                               rc = VMM_OK;
    struct simple_frame_buffer_state *s  = edev->private;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* MAGIC */
            *dst = s->magic;
            break;

        case 0x04: /* VENDOR */
            *dst = s->vendor;
            break;

        case 0x08: /* VERSION */
            *dst = s->version;
            break;

        case 0x0c: /* RESERVED */
            *dst = s->reserved;
            break;

        case 0x10: /* MODEx */
        case 0x14:
        case 0x18:
        case 0x1c:
        case 0x20:
        case 0x24:
        case 0x28:
        case 0x2c:
        case 0x30:
        case 0x34:
        case 0x38:
        case 0x3c:
        case 0x40:
        case 0x44:
        case 0x48:
        case 0x4c:
            *dst = (uint32_t)s->mode[(offset - 0x10) >> 2];
            break;

        case 0x50: /* WIDTH */
            *dst = s->width;
            break;

        case 0x54: /* HEIGHT */
            *dst = s->height;
            break;

        case 0x58: /* STRIDE */
            *dst = s->stride;
            break;

        case 0x5c: /* FB_BASE_MS */
            *dst = s->fb_base_ms;
            break;

        case 0x60: /* FB_BASE_LS */
            *dst = s->fb_base_ls;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写帧缓冲描述寄存器（不支持）
 *
 * @details        所有寄存器对客户机只读，帧缓冲内容只能通过显示表面
 *                 刷新的方式改动，故任何写请求一律拒绝。
 *
 * @param[in]      edev    模拟设备实例（本实现未使用）
 * @param[in]      offset  设备窗口内的字节偏移（本实现未使用）
 * @param[in]      regmask 写入位掩码（本实现未使用）
 * @param[in]      regval  待写入的寄存器值（本实现未使用）
 * @param[in]      size    本次访问宽度（本实现未使用）
 *
 * @return         恒为 VMM_ERR_NOTSUPP
 */
static int simple_frame_buffer_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size)
{
    /* We don't allow writes */
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief          复位帧缓冲模拟设备
 *
 * @details        寄存器均为启动时确定的只读值，复位无需清理状态。
 *
 * @param[in]      edev 模拟设备实例（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int simple_frame_buffer_emulator_reset(vmm_emulate_device_t *edev)
{
    /* Nothing to do here. */
    return VMM_OK;
}

/** @brief 虚拟显示回调表：把失效、像素数据获取、表面刷新操作接到本模拟器 */
static struct vmm_virtual_display_ops simple_frame_buffer_ops = {
    .invalidate    = simple_frame_buffer_display_invalidate,
    .gfx_pixeldata = simple_frame_buffer_display_pixeldata,
    .gfx_update    = simple_frame_buffer_display_update,
};

/**
 * @brief          客户机地址空间事件通知回调
 *
 * @details        只处理 VMM_GUEST_ADDRESS_SPACE_EVENT_INIT 事件，且事件所属
 *                 客户机必须是自己服务的 guest；满足条件时重新从设备树
 *                 读取 base 属性作为帧缓冲基址，确认该基址落在客户机的
 *                 内存区域内、且区域尾部可用长度不小于 height*stride，
 *                 随后填写 fb_base_ms/fb_base_ls 并置 fb_base_avail 为真。
 *                 任一条件不满足只打印告警，寄存器中的基址保持旧值。
 *
 * @param[in]      nb   通知块，实际内嵌于帧缓冲状态结构中
 * @param[in]      evt  地址空间事件类型
 * @param[in]      data 事件数据（vmm_guest_address_space_event，含 guest）
 *
 * @return         与本模拟器无关的事件返回 NOTIFY_DONE；已处理（含失败）
 *                 的事件返回 NOTIFY_OK
 */
static int simple_frame_buffer_guest_address_space_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    int                                   rc;
    physical_addr_t                       paddr;
    physical_size_t                       psize;
    struct vmm_region                    *reg;
    struct vmm_guest_address_space_event *edata = data;
    struct simple_frame_buffer_state     *s     = container_of(nb, struct simple_frame_buffer_state, nb);

    if (evt != VMM_GUEST_ADDRESS_SPACE_EVENT_INIT) {
        /* We are only interested in unregister events so,
         * don't care about this event.
         */
        return NOTIFY_DONE;
    }

    if (s->guest != edata->guest) {
        /* We are only interested in events for our guest */
        return NOTIFY_DONE;
    }

    rc = vmm_device_tree_read_physaddr(s->edev->node, "base", &s->fb_base);

    if (rc) {
        vmm_printf("%s: guest=%s fb base not available\n", __func__, s->guest->name);
        goto done;
    }

    reg = vmm_guest_find_region(s->guest, s->fb_base, VMM_REGION_MEMORY, FALSE);

    if (!reg) {
        vmm_printf(
            "%s: guest=%s region not found for "
            "fb_base=0x%" PRIPADDR "\n",
            __func__, s->guest->name, s->fb_base);
        goto done;
    }

    paddr = s->fb_base;
    psize = VMM_REGION_GPHYS_END(reg) - s->fb_base;

    if (psize < (s->height * s->stride)) {
        vmm_printf("%s: guest=%s invalid fb region size\n", __func__, s->guest->name);
        goto done;
    }

    s->fb_base_ms    = ((uint64_t)paddr >> 32) & 0xffffffff;
    s->fb_base_ls    = paddr & 0xffffffff;
    s->fb_base_avail = TRUE;

done:
    return NOTIFY_OK;
}

/**
 * @brief          探测并创建简易帧缓冲模拟设备
 *
 * @details        流程如下：
 *                 1. 分配并清零状态结构，登记 edev/guest 与自旋锁，写入
 *                    魔数、厂商标识以及取自匹配项 eid->data 的版本号；
 *                 2. 若使能 CONFIG_FB 且设备树含 match_fbdev 属性，则查找
 *                    宿主机同名 fbdev 的最佳模式，用其虚拟分辨率与位深推导
 *                    模式名（16→r5g6b5、24→r8g8b8、32→a8r8g8b8）；
 *                 3. 上一步未得到模式名时，改由设备树读取 width、height、
 *                    mode，缺省为 1600x900 的 a8r8g8b8；
 *                 4. 解析 mode 字符串得到 bits_per_pixel、bytes_per_pixel 及
 *                    drawfn 的位宽与 RGB/BGR 格式，未知模式视为非法；
 *                 5. 解析可选的 order 属性（lblp/bbbp/bblp），缺省 lblp；
 *                 6. 确定行跨度 stride 并检查其不小于 width*bytes_per_pixel，
 *                    未提供该属性时按 width*bytes_per_pixel 计算；
 *                 7. 用 "guest名/节点名" 作为虚拟显示名称，注册客户机地址
 *                    空间事件客户端，再创建虚拟显示设备，最后把状态挂到
 *                    edev->private。
 *                 失败时按到达的阶段依次注销客户端或释放状态。
 *
 * @note           步骤 6 存在缺陷：读取设备树 stride 属性时把取到的值写入了
 *                 height 字段，stride 字段始终未被赋值。因此设备树提供 stride
 *                 属性时，后续检查会拿初值 0 与 width*bytes_per_pixel 比较，
 *                 探测必然以 VMM_ERR_INVALID 失败；只有不写该属性（走默认计算
 *                 分支）才能正常探测。
 *
 * @param[in]      guest  拥有该设备的客户机
 * @param[in,out]  edev   模拟设备实例，成功后 private 指向新建状态
 * @param[in]      eid    命中的设备树匹配项，其 data 提供接口版本号
 *
 * @return         成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；模式或
 *                 行跨度属性非法返回 VMM_ERR_INVALID；显示名称超长返回
 *                 VMM_ERR_OVERFLOW；客户端注册失败透传其错误码
 */
static int simple_frame_buffer_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int         rc = VMM_OK;
    char        name[64];
    const char *str = NULL;
#if defined(CONFIG_FB)
    const char                        *tmp = NULL;
    struct frame_buffer_info          *info;
    const struct fb_videomode         *info_mode;
    struct frame_buffer_var_screeninfo info_var;
#endif
    struct simple_frame_buffer_state *s;

    s = vmm_zalloc(sizeof(struct simple_frame_buffer_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto simple_frame_buffer_emulator_probe_fail;
    }

    s->edev  = edev;
    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    s->magic   = SIMPLE_FRAME_BUFFER_MAGIC;
    s->vendor  = SIMPLE_FRAME_BUFFER_VENDOR;
    s->version = (uint32_t)((uint64_t)eid->data);

#if defined(CONFIG_FB)
    rc = vmm_device_tree_read_string(edev->node, "match_fbdev", &tmp);

    if (rc == VMM_OK) {
        info = fb_find(tmp);

        if (!info) {
            goto skip_match;
        }

        info_mode = fb_find_best_mode(&info->var, &info->modelist);

        if (!info_mode) {
            goto skip_match;
        }

        fb_videomode_to_var(&info_var, info_mode);

        s->width  = info_var.xres_virtual;
        s->height = info_var.yres_virtual;

        str       = NULL;

        switch (info->var.bits_per_pixel) {
            case 16:
                str = "r5g6b5";
                break;

            case 24:
                str = "r8g8b8";
                break;

            case 32:
                str = "a8r8g8b8";
                break;

            default:
                break;
        };
    }

skip_match:
#endif

    if (!str) {
        rc = vmm_device_tree_read_u32(edev->node, "width", &s->width);

        if (rc) {
            /* Default width 1600 pixels */
            s->width = 1600;
        }

        rc = vmm_device_tree_read_u32(edev->node, "height", &s->height);

        if (rc) {
            /* Default height 900 pixels */
            s->height = 900;
        }

        str = NULL;
        rc  = vmm_device_tree_read_string(edev->node, "mode", &str);

        if (rc) {
            /* Default video mode 32bit */
            str = "a8r8g8b8";
        }
    }

    if (!str) {
        rc = VMM_ERR_INVALID;
        goto simple_frame_buffer_emulator_probe_freestate_fail;
    }

    if (strcmp(str, "r5g6b5") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 16;
        s->bytes_per_pixel = 2;
        s->bppmode         = DRAWFN_BPP_16;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "x1r5g5b5") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 16;
        s->bytes_per_pixel = 2;
        s->bppmode         = DRAWFN_BPP_16_565;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "a1r5g5b5") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 16;
        s->bytes_per_pixel = 2;
        s->bppmode         = DRAWFN_BPP_16_565;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "r8g8b8") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 24;
        s->bytes_per_pixel = 4;
        s->bppmode         = DRAWFN_BPP_32;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "x8r8g8b8") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 32;
        s->bytes_per_pixel = 4;
        s->bppmode         = DRAWFN_BPP_32;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "a8r8g8b8") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 32;
        s->bytes_per_pixel = 4;
        s->bppmode         = DRAWFN_BPP_32;
        s->format          = DRAWFN_FORMAT_RGB;
    } else if (strcmp(str, "a8b8g8r8") == 0) {
        strncpy(s->mode, str, sizeof(s->mode));
        s->bits_per_pixel  = 32;
        s->bytes_per_pixel = 4;
        s->bppmode         = DRAWFN_BPP_32;
        s->format          = DRAWFN_FORMAT_BGR;
    } else {
        rc = VMM_ERR_INVALID;
        goto simple_frame_buffer_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_string(edev->node, "order", &str);

    if (!rc) {
        if (strcmp(str, "lblp") == 0) {
            s->order = DRAWFN_ORDER_LBLP;
        } else if (strcmp(str, "bbbp") == 0) {
            s->order = DRAWFN_ORDER_BBBP;
        } else if (strcmp(str, "bblp") == 0) {
            s->order = DRAWFN_ORDER_BBLP;
        } else {
            rc = VMM_ERR_INVALID;
            goto simple_frame_buffer_emulator_probe_freestate_fail;
        }
    } else {
        s->order = DRAWFN_ORDER_LBLP;
    }

    if (vmm_device_tree_read_u32(edev->node, "stride", &s->height)) {
        s->stride = s->width * s->bytes_per_pixel;
    } else {
        if (s->stride < (s->width * s->bytes_per_pixel)) {
            rc = VMM_ERR_INVALID;
            goto simple_frame_buffer_emulator_probe_freestate_fail;
        }
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto simple_frame_buffer_emulator_probe_freestate_fail;
    }

    s->nb.notifier_call = &simple_frame_buffer_guest_address_space_notification;
    s->nb.priority      = 0;
    rc                  = vmm_guest_address_space_register_client(&s->nb);

    if (rc) {
        goto simple_frame_buffer_emulator_probe_freestate_fail;
    }

    s->vdis = vmm_virtual_display_create(name, &simple_frame_buffer_ops, s);

    if (!s->vdis) {
        rc = VMM_ERR_NOMEM;
        goto simple_frame_buffer_emulator_probe_unreg_client_fail;
    }

    edev->private = s;

    return VMM_OK;

simple_frame_buffer_emulator_probe_unreg_client_fail:
    vmm_guest_address_space_unregister_client(&s->nb);
simple_frame_buffer_emulator_probe_freestate_fail:
    vmm_free(s);
simple_frame_buffer_emulator_probe_fail:
    return rc;
}

/**
 * @brief          移除简易帧缓冲模拟设备
 *
 * @details        销毁关联的虚拟显示设备、注销客户机地址空间事件客户端，
 *                 最后释放状态结构。
 *
 * @param[in,out]  edev  模拟设备实例，其 private 指向待释放的状态
 *
 * @return         成功返回 VMM_OK；private 为空（探测未成功）返回
 *                 VMM_ERR_FAIL
 */
static int simple_frame_buffer_emulator_remove(vmm_emulate_device_t *edev)
{
    int                               rc = VMM_OK;
    struct simple_frame_buffer_state *s  = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_virtual_display_destroy(s->vdis);
    vmm_guest_address_space_unregister_client(&s->nb);
    vmm_free(s);

    return rc;
}

/** @brief 设备树匹配表：type="display"、compatible="simple_frame_buffer-0.1"，data 携带接口版本 0.1 */
static struct vmm_device_tree_nodeid simple_frame_buffer_emuid_table[] = {
    {
     .type       = "display",
     .compatible = "simple_frame_buffer-0.1",
     .data       = (void *)SIMPLE_FRAME_BUFFER_VERSION_0_1,
     },
    {/* 列表结束 */},
};

/**
 * @brief 帧缓冲模拟器对象：由 VMM_DECLARE_EMULATOR_SIMPLE 生成，声明名称、
 *        匹配表、小端字节序及探测/移除/复位/读/写回调
 */
VMM_DECLARE_EMULATOR_SIMPLE(
    simple_frame_buffer_emulator, "simple_frame_buffer", simple_frame_buffer_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    simple_frame_buffer_emulator_probe, simple_frame_buffer_emulator_remove, simple_frame_buffer_emulator_reset, NULL,
    simple_frame_buffer_emulator_read, simple_frame_buffer_emulator_write);

/**
 * @brief          模块初始化：向设备模拟框架注册简易帧缓冲模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码
 */
static int __init simple_frame_buffer_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&simple_frame_buffer_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit simple_frame_buffer_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&simple_frame_buffer_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
