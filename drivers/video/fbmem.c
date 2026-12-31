/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file fbmem.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Frame buffer management framework
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/fbmem.c
 *
 *  Copyright (C) 1994 Martin Schaller
 *
 *  2001 - Documented with DocBook
 *  - Brad Douglas <brad@neruo.com>
 *
 * The original code is licensed under the GPL.
 */

#include <arch_atomic.h>
#include <drv/frame_buffer.h>
#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_NAME      fb
#define MODULE_DESC      "Frame Buffer Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY FB_CLASS_IPRIORITY
#define MODULE_INIT      fb_init
#define MODULE_EXIT      fb_exit

#define FBPIXMAPSIZE     (1024 * 8)

/**
 * @brief 增加帧缓冲设备的引用计数
 *
 * @details 对 @c count 原子加 1；@p frame_buffer_info 为 NULL 时直接返回，
 *          因此调用者无需先判空。该计数在 @c fb_register 中初始化为 1，
 *          并由 @c fb_open/@c fb_release 成对增减。
 *
 * @param[in] frame_buffer_info 帧缓冲设备，可为 NULL
 */

static void get_frame_buffer_info(struct frame_buffer_info *frame_buffer_info)
{
    if (!frame_buffer_info) {
        return;
    }

    arch_atomic_add(&frame_buffer_info->count, 1);
}

/**
 * @brief 减少帧缓冲设备引用计数并在归零时销毁设备
 *
 * @details 原子减 1 后若结果非 0 直接返回；归零时调用驱动提供的
 *          @c fb_destroy 回调释放驱动侧资源，@c fb_destroy 为空则什么也不做。
 *          本函数不检查 @p frame_buffer_info 是否为空。
 *
 * @param[in] frame_buffer_info 帧缓冲设备
 */

static void put_frame_buffer_info(struct frame_buffer_info *frame_buffer_info)
{
    if (arch_atomic_sub_return(&frame_buffer_info->count, 1)) {
        return;
    }

    if (frame_buffer_info->fbops->fb_destroy) {
        frame_buffer_info->fbops->fb_destroy(frame_buffer_info);
    }
}

/**
 * @brief 依据 CPU 字节序与 FOREIGN_ENDIAN 标志推导并校验 BE_MATH 标志
 *
 * @details 取出 @c FBINFO_FOREIGN_ENDIAN 并清除该位；在
 *          @c CONFIG_CPU_BE 下，非外部端序时置 @c FBINFO_BE_MATH，在小端
 *          构建下则相反：外部端序时才置该位。随后比较结果与
 *          @c fb_be_math(fi) 是否一致，不一致则打印提示并返回
 *          @c VMM_ERR_NOSYS，提示用户打开相应的大小端配置项。
 *
 * @param[in,out] fi 待检查的帧缓冲设备，标志位会被就地修改
 *
 * @return @c VMM_OK 表示一致；@c VMM_ERR_NOSYS 表示配置不支持该端序
 *
 * @note 属代码现状，本批仅登记不改：@c fb_be_math 在本树中就是读取
 *       @c FBINFO_BE_MATH 位，故两个不一致分支恒不成立，端序不匹配的
 *       检测实际失效。
 */

static int fb_check_foreignness(struct frame_buffer_info *fi)
{
    const bool foreign_endian = fi->flags & FBINFO_FOREIGN_ENDIAN;

    fi->flags &= ~FBINFO_FOREIGN_ENDIAN;

#ifdef CONFIG_CPU_BE
    fi->flags |= foreign_endian ? 0 : FBINFO_BE_MATH;
#else
    fi->flags |= foreign_endian ? FBINFO_BE_MATH : 0;
#endif /* CONFIG_CPU_BE */

    if (fi->flags & FBINFO_BE_MATH && !fb_be_math(fi)) {
        vmm_printf(
            "%s: enable CONFIG_FB_BIG_ENDIAN to "
            "support this framebuffer\n",
            fi->fix.id);
        return VMM_ERR_NOSYS;
    } else if (!(fi->flags & FBINFO_BE_MATH) && fb_be_math(fi)) {
        vmm_printf(
            "%s: enable CONFIG_FB_LITTLE_ENDIAN to "
            "support this framebuffer\n",
            fi->fix.id);
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

/**
 * @brief 判断两个地址区间（aperture）是否重叠
 *
 * @details 仅判定两种情形：两者基址完全相同，或通用区间基址落在硬件区间
 *          [base, base+size) 内部。反向包含（通用区间覆盖硬件区间起点）
 *          以及区间大小为零等情形不在判断范围内，因此是保守的单向检测。
 *
 * @param[in] gen 通用（驱动声明）地址区间
 * @param[in] hw 硬件（固件已有）地址区间
 *
 * @return true 表示重叠，false 表示不重叠
 */

static bool apertures_overlap(struct aperture *gen, struct aperture *hw)
{
    /* is the generic aperture base the same as the HW one */
    if (gen->base == hw->base) {
        return true;
    }

    /* is the generic aperture base inside the hw base->hw base+size */
    if (gen->base > hw->base && gen->base < hw->base + hw->size) {
        return true;
    }

    return false;
}

/**
 * @brief 遍历两组地址区间集合判断是否存在任意重叠
 *
 * @details 任一组为 NULL 即返回 FALSE。否则对硬件集合与通用集合做双重
 *          循环，逐对打印区间基址/长度并调用 @c apertures_overlap 判定，
 *          一旦重叠立即返回 TRUE。调试打印在生产路径也会输出。
 *
 * @param[in] gena 通用地址区间集合
 * @param[in] hwa 硬件地址区间集合
 *
 * @return TRUE 表示存在重叠，FALSE 表示无重叠或某组为空
 */

static bool fb_do_apertures_overlap(struct apertures_struct *gena, struct apertures_struct *hwa)
{
    int i, j;

    if (!hwa || !gena) {
        return FALSE;
    }

    for (i = 0; i < hwa->count; ++i) {
        struct aperture *h = &hwa->ranges[i];

        for (j = 0; j < gena->count; ++j) {
            struct aperture *g = &gena->ranges[j];
            vmm_printf(
                "checking generic (%llx %llx) vs hw (%llx %llx)\n", (uint64_t)g->base, (uint64_t)g->size, (uint64_t)h->base, (uint64_t)h->size);

            if (apertures_overlap(g, h)) {
                return TRUE;
            }
        }
    }

    return FALSE;
}

/**
 * @brief 校验驱动上报的 blit 能力是否覆盖通知链请求
 *
 * @details 以 @c FB_EVENT_GET_REQ 事件把清零后的请求结构广播给通知链，
 *          由接收者填写所需的 x/y 范围与长度；再调用驱动 @c fb_get_caps
 *          取得实际能力。若驱动能力未覆盖请求的 x、y 位（按请求掩码比较）
 *          或长度不足，则判定失败。@c FB_ACTIVATE_ALL 时请求的 flags 置 1。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] var 目标显示变量，传给 @c fb_get_caps 参考
 * @param[in] activate 激活标志
 *
 * @return 0 表示能力满足；@c VMM_ERR_INVALID 表示不满足
 */

static int fb_check_caps(struct frame_buffer_info *info, struct frame_buffer_var_screeninfo *var, uint32_t activate)
{
    struct fb_event     event;
    struct fb_blit_caps caps, fbcaps;
    int                 err = 0;

    memset(&caps, 0, sizeof(caps));
    memset(&fbcaps, 0, sizeof(fbcaps));
    caps.flags = (activate & FB_ACTIVATE_ALL) ? 1 : 0;
    event.info = info;
    event.data = &caps;
    fb_notifier_call_chain(FB_EVENT_GET_REQ, &event);
    info->fbops->fb_get_caps(info, &fbcaps, var);

    if (((fbcaps.x ^ caps.x) & caps.x) || ((fbcaps.y ^ caps.y) & caps.y) || (fbcaps.len < caps.len)) {
        err = VMM_ERR_INVALID;
    }

    return err;
}

/**
 * @brief 校验显示变量，未提供驱动回调时视为通过
 *
 * @details 转调 @c fbops->fb_check_var，驱动可在此修正 @p var。
 *
 * @param[in] info 帧缓冲设备
 * @param[in,out] var 待校验/修正的显示变量
 *
 * @return 0 表示通过；否则为驱动返回的错误码
 */

int fb_check_var(struct frame_buffer_info *info, struct frame_buffer_var_screeninfo *var)
{
    if (!info->fbops->fb_check_var) {
        return VMM_OK;
    }

    return info->fbops->fb_check_var(var, info);
}

VMM_ERR_XPORT_SYMBOL(fb_check_var);

/**
 * @brief 应用新的显示变量，必要时删除模式、校验能力并重新设置硬件
 *
 * @details 三种路径：
 *          1) @c FB_ACTIVATE_INV_MODE：把 @p var 与当前 var 转为 video mode
 *          比较，若不同则广播 @c FB_EVENT_MODE_DELETE，通知链未拦截时再从
 *          modelist 删除该模式；
 *          2) 变量发生变化或 @c FB_ACTIVATE_FORCE：先经 @c fb_check_var
 *          （驱动无该回调时直接把当前 var 复制回 @p var 并返回）；
 *          3) 仅当激活方式为 @c FB_ACTIVATE_NOW 时才真正下发：查询 blit
 *          能力、备份旧 var 后调用 @c fb_set_par，失败则回滚 var 并打印
 *          错误；成功则执行 pan、重设调色板、把新模式加入 modelist，若
 *          带 @c FBINFO_MISC_USEREVENT 则清除该标志并广播模式变更事件
 *          （@c FB_ACTIVATE_ALL 时用 ALL 版本）。
 *          其他激活方式（如 TEST）只做校验，不改硬件。
 *
 * @param[in] info 帧缓冲设备
 * @param[in,out] var 目标显示变量
 *
 * @return 0 表示成功；否则为校验、能力检查或设置硬件失败的错误码
 */

int fb_set_var(struct frame_buffer_info *info, struct frame_buffer_var_screeninfo *var)
{
    int flags = info->flags;
    int ret   = 0;

    if (var->activate & FB_ACTIVATE_INV_MODE) {
        struct fb_videomode mode1, mode2;

        frame_buffer_var_to_videomode(&mode1, var);
        frame_buffer_var_to_videomode(&mode2, &info->var);
        /* make sure we don't delete the videomode of current var */
        ret = fb_mode_is_equal(&mode1, &mode2);

        if (!ret) {
            struct fb_event event;

            event.info = info;
            event.data = &mode1;
            ret        = fb_notifier_call_chain(FB_EVENT_MODE_DELETE, &event);
        }

        if (!ret) {
            fb_delete_videomode(&mode1, &info->modelist);
        }

        ret = (ret) ? VMM_ERR_INVALID : 0;
        goto done;
    }

    if ((var->activate & FB_ACTIVATE_FORCE) || memcmp(&info->var, var, sizeof(struct frame_buffer_var_screeninfo))) {
        uint32_t activate = var->activate;

        if (!info->fbops->fb_check_var) {
            memcpy(var, &info->var, sizeof(*var));
            goto done;
        }

        ret = info->fbops->fb_check_var(var, info);

        if (ret) {
            goto done;
        }

        if ((var->activate & FB_ACTIVATE_MASK) == FB_ACTIVATE_NOW) {
            struct frame_buffer_var_screeninfo old_var;
            struct fb_videomode                mode;

            if (info->fbops->fb_get_caps) {
                ret = fb_check_caps(info, var, activate);

                if (ret) {
                    goto done;
                }
            }

            memcpy(&old_var, &info->var, sizeof(old_var));
            memcpy(&info->var, var, sizeof(info->var));

            if (info->fbops->fb_set_par) {
                ret = info->fbops->fb_set_par(info);

                if (ret) {
                    memcpy(&info->var, &old_var, sizeof(info->var));
                    vmm_printf(
                        "detected fb_set_par error,"
                        " error code: %d\n",
                        ret);
                    goto done;
                }
            }

            fb_pan_display(info, &info->var);
            fb_set_cmap(&info->cmap, info);
            frame_buffer_var_to_videomode(&mode, &info->var);

            if (info->modelist.prev && info->modelist.next && !list_empty(&info->modelist)) {
                ret = fb_add_videomode(&mode, &info->modelist);
            }

            if (!ret && (flags & FBINFO_MISC_USEREVENT)) {
                struct fb_event event;
                int             evnt = (activate & FB_ACTIVATE_ALL) ? FB_EVENT_MODE_CHANGE_ALL : FB_EVENT_MODE_CHANGE;

                info->flags &= ~FBINFO_MISC_USEREVENT;
                event.info = info;
                event.data = &mode;
                fb_notifier_call_chain(evnt, &event);
            }
        }
    }

done:
    return ret;
}

VMM_ERR_XPORT_SYMBOL(fb_set_var);

/**
 * @brief 查询帧缓冲当前使用的显存区间
 *
 * @details 把 @c fix 中的物理起始地址与长度复制给调用者。
 *
 * @param[in] info 帧缓冲设备
 * @param[out] start 返回显存物理起始地址
 * @param[out] len 返回显存长度（字节）
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 表示任一参数为空
 */

int fb_get_smem(struct frame_buffer_info *info, uint64_t *start, uint32_t *len)
{
    if (!info || !start || !len) {
        return VMM_ERR_INVALID;
    }

    *start = info->fix.smem_start;
    *len   = info->fix.smem_len;

    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_get_smem);

/**
 * @brief 请求驱动切换帧缓冲使用的显存
 *
 * @details 转调 @c fbops->fb_set_smem；驱动未实现该回调时返回
 *          @c VMM_ERR_OPNOTSUPP。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] start 新显存物理起始地址
 * @param[in] len 新显存长度（字节）
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 表示 @p info 为空；
 *         @c VMM_ERR_OPNOTSUPP 表示驱动不支持
 */

int fb_set_smem(struct frame_buffer_info *info, uint64_t start, uint32_t len)
{
    if (!info) {
        return VMM_ERR_INVALID;
    }

    if (info->fbops->fb_set_smem) {
        return info->fbops->fb_set_smem(info, start, len);
    }

    return VMM_ERR_OPNOTSUPP;
}

VMM_ERR_XPORT_SYMBOL(fb_set_smem);

/**
 * @brief 校验并执行画面平移（pan）
 *
 * @details 先按 fix 中的步进校验偏移：yoffset 非 0 时，若为
 *          @c FB_VMODE_YWRAP 则要求 @c ywrapstep 非 0 且能整除 yoffset，
 *          否则要求 @c ypanstep 非 0 且整除 yoffset；xoffset 非 0 时同理
 *          要求 @c xpanstep。任一不满足、或驱动无 @c fb_pan_display、或
 *          偏移超出虚拟分辨率与可见分辨率之差，均返回
 *          @c VMM_ERR_INVALID。校验通过后调用驱动回调，成功则更新
 *          @c info->var 的 xoffset/yoffset 并按需同步 @c FB_VMODE_YWRAP 位。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] var 含目标 xoffset/yoffset 与 vmode 的变量
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 表示参数越界或驱动不支持；
 *         否则为驱动回调返回的错误码
 */

int fb_pan_display(struct frame_buffer_info *info, struct frame_buffer_var_screeninfo *var)
{
    struct frame_buffer_fix_screeninfo *fix  = &info->fix;
    uint32_t                            yres = info->var.yres;
    int                                 err  = 0;

    if (var->yoffset > 0) {
        if (var->vmode & FB_VMODE_YWRAP) {
            if (!fix->ywrapstep || umod32(var->yoffset, fix->ywrapstep)) {
                err = VMM_ERR_INVALID;
            } else {
                yres = 0;
            }
        } else if (!fix->ypanstep || umod32(var->yoffset, fix->ypanstep)) {
            err = VMM_ERR_INVALID;
        }
    }

    if (var->xoffset > 0 && (!fix->xpanstep || umod32(var->xoffset, fix->xpanstep))) {
        err = VMM_ERR_INVALID;
    }

    if (err || !info->fbops->fb_pan_display || var->yoffset > info->var.yres_virtual - yres ||
        var->xoffset > info->var.xres_virtual - info->var.xres) {
        return VMM_ERR_INVALID;
    }

    if ((err = info->fbops->fb_pan_display(var, info))) {
        return err;
    }

    info->var.xoffset = var->xoffset;
    info->var.yoffset = var->yoffset;

    if (var->vmode & FB_VMODE_YWRAP) {
        info->var.vmode |= FB_VMODE_YWRAP;
    } else {
        info->var.vmode &= ~FB_VMODE_YWRAP;
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_pan_display);

/**
 * @brief 消隐或唤醒显示，并向通知链广播事件
 *
 * @details 先把 @p blank 限制在 @c FB_BLANK_POWERDOWN 以内（超出按
 *          POWERDOWN 处理）。若驱动实现 @c fb_blank 则调用；返回 0 时
 *          以 @c FB_EVENT_BLANK 事件携带实际使用的 @p blank 值广播给
 *          通知链（例如背光驱动据此联动）。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] blank 消隐级别（@c FB_BLANK_UNBLANK 表示唤醒）
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 表示驱动未实现回调；
 *         否则为驱动返回的错误码
 */

int fb_blank(struct frame_buffer_info *info, int blank)
{
    int ret = VMM_ERR_INVALID;

    if (blank > FB_BLANK_POWERDOWN) {
        blank = FB_BLANK_POWERDOWN;
    }

    if (info->fbops->fb_blank) {
        ret = info->fbops->fb_blank(blank, info);
    }

    if (!ret) {
        struct fb_event event;

        event.info = info;
        event.data = &blank;
        fb_notifier_call_chain(FB_EVENT_BLANK, &event);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(fb_blank);

/**
 * @brief 加锁帧缓冲设备并确认其仍然有效
 *
 * @details 获取 @c info->lock；若此时 @c fbops 已被清空（设备注销中），
 *          立即解锁并返回 0，调用者应放弃后续操作。
 *
 * @param[in] info 帧缓冲设备
 *
 * @return 1 表示加锁成功且设备有效（调用者负责解锁）；0 表示设备已失效
 *         且锁已释放
 */

int lock_frame_buffer_info(struct frame_buffer_info *info)
{
    vmm_mutex_lock(&info->lock);

    if (!info->fbops) {
        vmm_mutex_unlock(&info->lock);
        return 0;
    }

    return 1;
}

VMM_ERR_XPORT_SYMBOL(lock_frame_buffer_info);

/**
 * @brief 释放帧缓冲设备的锁
 *
 * @param[in] info 帧缓冲设备
 */

void unlock_frame_buffer_info(struct frame_buffer_info *info)
{
    vmm_mutex_unlock(&info->lock);
}

VMM_ERR_XPORT_SYMBOL(unlock_frame_buffer_info);

/**
 * @brief 设置帧缓冲的挂起/运行状态
 *
 * @details 先加锁并确认设备有效（无效则直接返回，锁已由加锁函数释放）；
 *          非 0 的 @p state 置 @c FBINFO_STATE_SUSPENDED，否则置
 *          @c FBINFO_STATE_RUNNING，最后解锁。仅更新状态，不直接操作硬件。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] state 非 0 表示挂起，0 表示运行
 */

void fb_set_suspend(struct frame_buffer_info *info, int state)
{
    if (!lock_frame_buffer_info(info)) {
        return;
    }

    if (state) {
        info->state = FBINFO_STATE_SUSPENDED;
    } else {
        info->state = FBINFO_STATE_RUNNING;
    }

    unlock_frame_buffer_info(info);
}

VMM_ERR_XPORT_SYMBOL(fb_set_suspend);

/**
 * @brief 计算当前显示模式的颜色深度
 *
 * @details 单色视觉（@c FB_VISUAL_MONO01/MONO10）固定为 1；否则当红、绿、
 *          蓝三个通道位宽相同且偏移也相同时，视为每个分量使用相同位数，
 *          直接返回该位宽；否则返回三者位宽之和。
 *
 * @param[in] var 显示变量，提供各通道位宽与偏移
 * @param[in] fix 固定信息，提供视觉类型
 *
 * @return 颜色深度（位）
 */

int fb_get_color_depth(struct frame_buffer_var_screeninfo *var, struct frame_buffer_fix_screeninfo *fix)
{
    int depth = 0;

    if (fix->visual == FB_VISUAL_MONO01 || fix->visual == FB_VISUAL_MONO10) {
        depth = 1;
    } else {
        if (var->green.length == var->blue.length && var->green.length == var->red.length && var->green.offset == var->blue.offset &&
            var->green.offset == var->red.offset) {
            depth = var->green.length;
        } else {
            depth = var->green.length + var->red.length + var->blue.length;
        }
    }

    return depth;
}

VMM_ERR_XPORT_SYMBOL(fb_get_color_depth);

/**
 * @brief 打开帧缓冲：保存前一个使用者的画面并登记新使用者
 *
 * @details @p info 为空返回 @c VMM_ERR_FAIL。加锁后先广播
 *          @c FB_EVENT_OPENED，若用户链表非空则调用表头使用者的
 *          @c save 回调保存其画面；随后递增设备引用计数并调用驱动
 *          @c fb_open（本树无用户态，固定传 user=0）。驱动成功时分配
 *          @c fb_user 记录 @p save/@p restore/@p private 并头插到用户链表；
 *          内存不足或驱动失败则回滚引用计数。全过程持设备锁，成功返回 0。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] save 本使用者的画面保存回调，可为 NULL
 * @param[in] restore 本使用者的画面恢复回调，可为 NULL
 * @param[in] private 传给上述回调的私有数据
 *
 * @return 0 表示成功；@c VMM_ERR_FAIL 表示 @p info 为空；
 *         @c VMM_ERR_NOMEM 表示分配使用者记录失败；其余为驱动错误码
 */

int fb_open(
    struct frame_buffer_info *info, void (*save)(struct frame_buffer_info *, void *), void (*restore)(struct frame_buffer_info *, void *),
    void *private)
{
    int             res = 0;
    struct fb_event event;
    struct fb_user *user;

    if (!info) {
        return VMM_ERR_FAIL;
    }

    /* Lock frame buffer */
    vmm_mutex_lock(&info->lock);

    /* Call notifier chain */
    event.info = info;
    fb_notifier_call_chain(FB_EVENT_OPENED, &event);

    /* Call save routine of previous user */
    if (!list_empty(&info->user_list)) {
        user = list_first_entry(&info->user_list, struct fb_user, head);

        if (user->save) {
            user->save(info, user->private);
        }
    }

    /* Increment open refcount */
    get_frame_buffer_info(info);

    /* Call driver specific open routine */
    if (info->fbops->fb_open) {
        /* Note: we don't have userspace so,
         * always call fb_open with user=0
         */
        res = info->fbops->fb_open(info, 0);
    }

    if (!res) {
        /* Add new user instance to user list */
        user = vmm_zalloc(sizeof(struct fb_user));

        if (!user) {
            res = VMM_ERR_NOMEM;
        } else {
            INIT_LIST_HEAD(&user->head);
            user->save    = save;
            user->restore = restore;
            user->private = private;
            list_add(&user->head, &info->user_list);
        }
    }

    if (res) {
        /* Decrement open refcount */
        put_frame_buffer_info(info);
    }

    /* Unlock frame buffer */
    vmm_mutex_unlock(&info->lock);

    return res;
}

VMM_ERR_XPORT_SYMBOL(fb_open);

/**
 * @brief 关闭帧缓冲：注销使用者并恢复上一个使用者的画面
 *
 * @details @p info 为空返回 @c VMM_ERR_FAIL。加锁后调用驱动 @c fb_release
 *          （固定 user=0），递减引用计数，从用户链表尾部弹出一个
 *          @c fb_user 并释放；若链表仍有使用者，则调用其 @c restore 回调
 *          恢复画面；最后广播 @c FB_EVENT_RELEASED 并解锁。本函数恒返回
 *          @c VMM_OK，不传播驱动 @c fb_release 的返回值。
 *
 * @param[in] info 帧缓冲设备
 *
 * @return @c VMM_OK 表示成功；@c VMM_ERR_FAIL 表示 @p info 为空
 */

int fb_release(struct frame_buffer_info *info)
{
    struct fb_event event;
    struct fb_user *user;

    if (!info) {
        return VMM_ERR_FAIL;
    }

    /* Lock frame buffer */
    vmm_mutex_lock(&info->lock);

    /* Call driver specific release routine */
    if (info->fbops->fb_release) {
        /* Note: we don't have userspace so,
         * always call fb_release with user=0
         */
        info->fbops->fb_release(info, 0);
    }

    /* Decrement open refcount */
    put_frame_buffer_info(info);

    /* Delete current user from user list */
    if (!list_empty(&info->user_list)) {
        user = list_entry(list_pop(&info->user_list), struct fb_user, head);
        vmm_free(user);
    }

    /* Call restore routine of previous user */
    if (!list_empty(&info->user_list)) {
        user = list_first_entry(&info->user_list, struct fb_user, head);

        if (user->restore) {
            user->restore(info, user->private);
        }
    }

    /* Call notifier chain */
    event.info = info;
    fb_notifier_call_chain(FB_EVENT_RELEASED, &event);

    /* Unlock frame buffer */
    vmm_mutex_unlock(&info->lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(fb_release);

/**
 * @brief 分配帧缓冲设备及其驱动私有数据区
 *
 * @details 分配 @c sizeof(struct frame_buffer_info) 加 @p size 字节的连续
 *          内存（@p size 非 0 时先按机器字长向上补齐设备结构，保证私有区
 *          对齐），清零后把 @c par 指向私有区起点，并记录父设备。返回的
 *          结构尚未注册，需由调用者填充后调用 @c fb_register。
 *
 * @param[in] size 驱动私有数据字节数，可为 0
 * @param[in] parent 父设备，可为 NULL
 *
 * @return 成功返回清零后的帧缓冲设备；内存不足返回 NULL
 */

struct frame_buffer_info *fb_alloc(size_t size, vmm_device_t *parent)
{
#define BYTES_PER_LONG (BITS_PER_LONG / 8)
#define PADDING        (BYTES_PER_LONG - (sizeof(struct frame_buffer_info) % BYTES_PER_LONG))
    int                       frame_buffer_info_size = sizeof(struct frame_buffer_info);
    struct frame_buffer_info *info;
    char                     *p;

    if (size) {
        frame_buffer_info_size += PADDING;
    }

    p = vmm_zalloc(frame_buffer_info_size + size);

    if (!p) {
        return NULL;
    }

    info = (struct frame_buffer_info *)p;

    if (size) {
        info->par = p + frame_buffer_info_size;
    }

    info->dev.parent = parent;

    return info;
#undef PADDING
#undef BYTES_PER_LONG
}

VMM_ERR_XPORT_SYMBOL(fb_alloc);

/**
 * @brief 释放帧缓冲设备及其 aperture 表
 *
 * @details @p info 为空时直接返回；否则先释放 @c apertures（若非空），
 *          再释放设备结构本身。不负责注销设备或销毁 modelist。
 *
 * @param[in] info 帧缓冲设备，可为 NULL
 */

void fb_free(struct frame_buffer_info *info)
{
    if (!info) {
        return;
    }

    if (info->apertures) {
        vmm_free(info->apertures);
    }

    vmm_free(info);
}

VMM_ERR_XPORT_SYMBOL(fb_free);

#define VGA_FB_PHYS 0xA0000

/**
 * @brief 注销与给定地址区间冲突的固件帧缓冲
 *
 * @details 反复扫描全部帧缓冲，对带 @c FBINFO_MISC_FIRMWARE 标志者，
 *          若其 aperture 集合与 @p a 重叠，或在 @p primary 为真且其首个
 *          区间基址为 VGA 显存 0xA0000 时，打印冲突信息并 @c fb_unregister
 *          注销该固件帧缓冲。由于注销会改变设备数量，外层循环在每轮记录
 *          是否还有移除动作，直到一轮内无任何移除才结束。
 *
 * @param[in] a 新驱动的地址区间集合
 * @param[in] name 新驱动名称，仅用于日志
 * @param[in] primary 是否为主显示设备（启用 VGA 地址特殊判定）
 */

void fb_remove_conflicting_framebuffers(struct apertures_struct *a, const char *name, bool primary)
{
    uint32_t                  i, count;
    bool                      not_removed;
    struct frame_buffer_info *info;

    /* check all firmware fbs and kick off if the base addr overlaps */
    for (;;) {
        not_removed = TRUE;
        count       = fb_count();

        for (i = 0; i < count; i++) {
            struct apertures_struct *gen_aper;

            info = fb_get(i);

            if (!(info->flags & FBINFO_MISC_FIRMWARE)) {
                continue;
            }

            gen_aper = info->apertures;

            if (fb_do_apertures_overlap(gen_aper, a) || (primary && gen_aper && gen_aper->count && gen_aper->ranges[0].base == VGA_FB_PHYS)) {

                vmm_printf(
                    "fb: conflicting fb hw usage "
                    "%s vs %s - removing generic driver\n",
                    name, info->fix.id);
                fb_unregister(info);
                not_removed = FALSE;
            }
        }

        if (not_removed) {
            break;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(fb_remove_conflicting_framebuffers);

static vmm_class_t fb_class = {
    .name = FB_CLASS_NAME,
};

/**
 * @brief 注册帧缓冲设备，使其出现在 fb 类中并广播事件
 *
 * @details 校验设备与 @c fbops 非空、检查端序一致性，并先移除冲突的固件
 *          帧缓冲。随后把引用计数置 1，初始化用户链表与互斥锁；若未提供
 *          pixmap 则分配 @c FBPIXMAPSIZE 缓冲并设置默认对齐参数，清零
 *          pixmap 偏移，为空的 blit_x/blit_y 填满全 1；初始化 modelist 并
 *          加入当前模式的 video mode；以 “fb” 加类设备编号生成设备名，
 *          初始化并注册设备，成功后在持锁状态下广播
 *          @c FB_EVENT_FB_REGISTERED。失败路径仅释放默认 pixmap。
 *
 * @param[in] info 已填充完毕的帧缓冲设备
 *
 * @return @c VMM_OK 表示成功；@c VMM_ERR_FAIL 表示参数为空或端序检查
 *         失败；@c VMM_ERR_OVERFLOW 表示设备名过长；其余为设备注册错误码
 */

int fb_register(struct frame_buffer_info *info)
{
    int                 rc;
    struct fb_event     event;
    struct fb_videomode mode;

    if (info == NULL) {
        return VMM_ERR_FAIL;
    }

    if (info->fbops == NULL) {
        return VMM_ERR_FAIL;
    }

    if ((rc = fb_check_foreignness(info))) {
        return rc;
    }

    fb_remove_conflicting_framebuffers(info->apertures, info->fix.id, FALSE);

    arch_atomic_write(&info->count, 1);
    INIT_LIST_HEAD(&info->user_list);
    INIT_MUTEX(&info->lock);

    if (info->pixmap.addr == NULL) {
        info->pixmap.addr = vmm_malloc(FBPIXMAPSIZE);

        if (info->pixmap.addr) {
            info->pixmap.size         = FBPIXMAPSIZE;
            info->pixmap.buf_align    = 1;
            info->pixmap.scan_align   = 1;
            info->pixmap.access_align = 32;
            info->pixmap.flags        = FB_PIXMAP_DEFAULT;
        }
    }

    info->pixmap.offset = 0;

    if (!info->pixmap.blit_x) {
        info->pixmap.blit_x = ~(uint32_t)0;
    }

    if (!info->pixmap.blit_y) {
        info->pixmap.blit_y = ~(uint32_t)0;
    }

    if (!info->modelist.prev || !info->modelist.next) {
        INIT_LIST_HEAD(&info->modelist);
    }

    frame_buffer_var_to_videomode(&mode, &info->var);
    fb_add_videomode(&mode, &info->modelist);

    vmm_snprintf(info->name, sizeof(info->name), "fb%d", vmm_device_driver_class_device_count(&fb_class));

    vmm_device_driver_initialize_device(&info->dev);

    if (strlcpy(info->dev.name, info->name, sizeof(info->dev.name)) >= sizeof(info->dev.name)) {
        rc = VMM_ERR_OVERFLOW;
        goto free_pixmap;
    }

    info->dev.class = &fb_class;
    vmm_device_driver_set_data(&info->dev, info);

    rc = vmm_device_driver_register_device(&info->dev);

    if (rc) {
        goto free_pixmap;
    }

    vmm_mutex_lock(&info->lock);
    event.info = info;
    fb_notifier_call_chain(FB_EVENT_FB_REGISTERED, &event);
    vmm_mutex_unlock(&info->lock);

    return VMM_OK;

free_pixmap:

    if (info->pixmap.flags & FB_PIXMAP_DEFAULT) {
        vmm_free(info->pixmap.addr);
    }

    return rc;
}

VMM_ERR_XPORT_SYMBOL(fb_register);

/**
 * @brief 注销帧缓冲设备并释放其框架侧资源
 *
 * @details @p info 为空返回 @c VMM_ERR_FAIL。先注销设备（失败则原样
 *          返回），再释放框架分配的默认 pixmap、销毁 modelist，最后广播
 *          @c FB_EVENT_FB_UNREGISTERED。本函数不释放 @c info 本身，需
 *          调用者另行 @c fb_free。
 *
 * @param[in] info 要注销的帧缓冲设备
 *
 * @return 0 表示成功；@c VMM_ERR_FAIL 表示 @p info 为空；
 *         否则为设备注销失败的错误码
 */

int fb_unregister(struct frame_buffer_info *info)
{
    int             rc;
    struct fb_event event;

    if (info == NULL) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_driver_unregister_device(&info->dev);

    if (rc) {
        return rc;
    }

    if (info->pixmap.addr && (info->pixmap.flags & FB_PIXMAP_DEFAULT)) {
        vmm_free(info->pixmap.addr);
    }

    fb_destroy_modelist(&info->modelist);

    event.info = info;
    fb_notifier_call_chain(FB_EVENT_FB_UNREGISTERED, &event);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(fb_unregister);

/**
 * @brief 按设备名查找帧缓冲设备
 *
 * @details 在 fb 类中按名称查找设备，再取回注册时保存的帧缓冲指针。
 *
 * @param[in] name 设备名（如 “fb0”）
 *
 * @return 找到返回帧缓冲设备指针，否则返回 NULL
 */

struct frame_buffer_info *fb_find(const char *name)
{
    vmm_device_t *dev;

    dev = vmm_device_driver_class_find_device_by_name(&fb_class, name);

    if (!dev) {
        return NULL;
    }

    return vmm_device_driver_get_data(dev);
}

VMM_ERR_XPORT_SYMBOL(fb_find);

struct fb_iterate_priv {
    void *data;
    int (*fn)(struct frame_buffer_info *info, void *data);
};

/**
 * @brief 类迭代回调：把单个设备转换为帧缓冲设备后交给用户回调
 *
 * @details 从设备驱动数据取回 @c frame_buffer_info，再以用户回调及其
 *          上下文调用；返回值直接决定类迭代是否继续。
 *
 * @param[in] dev 当前类设备
 * @param[in] data 指向 @c struct fb_iterate_priv 的迭代上下文
 *
 * @return 用户回调的返回值，非 0 时终止迭代
 */

static int __fb_iterate(vmm_device_t *dev, void *data)
{
    struct fb_iterate_priv   *p    = data;
    struct frame_buffer_info *info = vmm_device_driver_get_data(dev);

    return p->fn(info, p->data);
}

/**
 * @brief 遍历 fb 类中的帧缓冲设备
 *
 * @details @p fn 为空返回 @c VMM_ERR_INVALID。以 @p start 对应设备为起点
 *          （NULL 表示从第一个设备开始），把 @p data 与 @p fn 打包后交给
 *          类遍历接口；用户回调返回非 0 时遍历提前结束。
 *
 * @param[in] start 遍历起点设备，NULL 表示从头开始
 * @param[in] data 传给用户回调的上下文
 * @param[in] fn 对每个设备调用的回调
 *
 * @return 遍历接口的返回值（通常为 0 或用户回调的提前终止值）；
 *         @c VMM_ERR_INVALID 表示 @p fn 为空
 */

int fb_iterate(struct frame_buffer_info *start, void *data, int (*fn)(struct frame_buffer_info *info, void *data))
{
    vmm_device_t          *st = (start) ? &start->dev : NULL;
    struct fb_iterate_priv p;

    if (!fn) {
        return VMM_ERR_INVALID;
    }

    p.data = data;
    p.fn   = fn;

    return vmm_device_driver_class_device_iterate(&fb_class, st, &p, __fb_iterate);
}

VMM_ERR_XPORT_SYMBOL(fb_iterate);

struct fb_get_priv {
    int                       num;
    struct frame_buffer_info *info;
};

/**
 * @brief 类迭代回调：按序号记录目标帧缓冲设备
 *
 * @details 上下文中的 @c num 表示“还需要跳过多少个设备”。当它为 0 时
 *          记录当前设备指针，随后统一自减（因此后续设备不会再命中）。
 *          恒返回 @c VMM_OK，保证遍历走完全部设备。
 *
 * @param[in] info 当前帧缓冲设备
 * @param[in,out] data 指向 @c struct fb_get_priv 的上下文
 *
 * @return 恒为 @c VMM_OK
 */

static int __fb_get(struct frame_buffer_info *info, void *data)
{
    struct fb_get_priv *p = data;

    if (!p->num) {
        p->info = info;
    }

    p->num--;

    return VMM_OK;
}

/**
 * @brief 按序号获取帧缓冲设备
 *
 * @details 从第一个设备开始遍历，取第 @p num 个（从 0 计）设备。序号
 *          超出范围时返回 NULL。设备指针无额外引用计数。
 *
 * @param[in] num 设备序号，从 0 开始
 *
 * @return 对应帧缓冲设备指针，越界返回 NULL
 */

struct frame_buffer_info *fb_get(int num)
{
    struct fb_get_priv p = {.num = num, .info = NULL};

    fb_iterate(NULL, &p, __fb_get);

    return p.info;
}

VMM_ERR_XPORT_SYMBOL(fb_get);

/**
 * @brief 统计已注册的帧缓冲设备数量
 *
 * @return fb 类中的设备个数
 */

uint32_t fb_count(void)
{
    return vmm_device_driver_class_device_count(&fb_class);
}

VMM_ERR_XPORT_SYMBOL(fb_count);

/**
 * @brief 模块初始化入口：注册 fb 设备类
 *
 * @return 0 表示成功；否则为类注册失败的错误码
 */

static int __init fb_init(void)
{
    return vmm_device_driver_register_class(&fb_class);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit fb_exit(void)
{
    vmm_device_driver_unregister_class(&fb_class);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
