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
 * @file vmm_virtual_display.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟显示子系统头文件
 *
 * @details 虚拟显示子系统由 vmm_virtual_display 和 vmm_surface 两类对象组成。
 *          GUI 渲染守护进程（VNC、帧缓冲等）创建 vmm_surface 实例，并将其
 *          添加/绑定到 vmm_virtual_display 实例；一个 vmm_virtual_display
 *          可以关联多个 vmm_surface。GUI 渲染守护进程还会调用
 *          vmm_virtual_display_one_update() 周期性地把 vmm_surface 与
 *          vmm_virtual_display 同步。
 *          显示（或帧缓冲）模拟器创建 vmm_virtual_display 实例来模拟虚拟显示，
 *          并通过 vmm_virtual_display_surface_xxx() 系列接口向 vmm_surface
 *          通知虚拟显示内容的变化。
 */

#ifndef __VMM_VDISPLAY_H_
#define __VMM_VDISPLAY_H_

#include <libs/list.h>
#include <vmm_limits.h>
#include <vmm_manager.h>
#include <vmm_notifier.h>
#include <vmm_types.h>

/** @brief 虚拟显示子系统模块初始化优先级 */
#define VMM_VDISPLAY_IPRIORITY     0

/** @name 虚拟显示通知事件
 * @brief 虚拟显示生命周期通知事件
 * @{
 */
/** @brief 虚拟显示已创建，事件数据的 data 指向新建的 vmm_virtual_display */
#define VMM_VDISPLAY_EVENT_CREATE  0x01
/** @brief 虚拟显示即将销毁，事件数据的 data 指向待销毁的 vmm_virtual_display */
#define VMM_VDISPLAY_EVENT_DESTROY 0x02
/** @} */

/**
 * @brief 虚拟显示通知事件数据
 */
struct vmm_virtual_display_event {
    void *data; /**< 事件关联的对象；创建/销毁事件中指向对应的 vmm_virtual_display */
};

/**
 * @brief 注册虚拟显示客户端
 *
 * 把通知器块注册到虚拟显示子系统的阻塞通知器链，用于接收
 * VMM_VDISPLAY_EVENT_CREATE 和 VMM_VDISPLAY_EVENT_DESTROY 事件。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回负值错误码
 */
int vmm_virtual_display_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销虚拟显示客户端
 *
 * 把通知器块从虚拟显示子系统的阻塞通知器链中移除。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回负值错误码
 */
int vmm_virtual_display_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 像素格式描述
 *
 * 描述像素在帧缓冲区中的存储位宽、颜色分量掩码、分量移位和分量位数。
 */
struct vmm_pixelformat {
    uint8_t  bits_per_pixel; /**< 每像素占用的存储位数；vmm_pixelformat_init_default() 会把 15 bpp 规范化为 16 */
    uint8_t  bytes_per_pixel; /**< 每像素占用的字节数，按 bits_per_pixel 向上取整 */
    uint8_t  depth; /**< 颜色深度（位）；32 bpp 格式不含填充位，记为 24 */
    uint32_t rmask; /**< 红色分量在像素值中的位掩码 */
    uint32_t gmask; /**< 绿色分量在像素值中的位掩码 */
    uint32_t bmask; /**< 蓝色分量在像素值中的位掩码 */
    uint32_t amask; /**< alpha 分量在像素值中的位掩码，0 表示无 alpha 分量 */
    uint8_t  rshift; /**< 红色分量在像素值中的起始位偏移 */
    uint8_t  gshift; /**< 绿色分量在像素值中的起始位偏移 */
    uint8_t  bshift; /**< 蓝色分量在像素值中的起始位偏移 */
    uint8_t  ashift; /**< alpha 分量在像素值中的起始位偏移 */
    uint8_t  rmax; /**< 红色分量最大值 */
    uint8_t  gmax; /**< 绿色分量最大值 */
    uint8_t  bmax; /**< 蓝色分量最大值 */
    uint8_t  amax; /**< alpha 分量最大值 */
    uint8_t  rbits; /**< 红色分量占用的位数 */
    uint8_t  gbits; /**< 绿色分量占用的位数 */
    uint8_t  bbits; /**< 蓝色分量占用的位数 */
    uint8_t  abits; /**< alpha 分量占用的位数 */
};

/**
 * @brief 初始化默认像素格式
 *
 * 先清零整个结构，再按 bpp 设置常见布局：15 bpp 按 RGB555 处理，并把
 * bits_per_pixel 改为 16（depth 仍为 15）；16 bpp 为 RGB565；24 bpp 为
 * RGB888；32 bpp 为 XRGB8888（depth 为 24，amask 为 0）。其他 bpp 仅设置
 * 位宽、字节数和 depth，颜色掩码保持为 0。pf 为 NULL 时直接返回。
 *
 * @param pf 待初始化的像素格式
 * @param bpp 每像素位数，支持 15、16、24、32
 */
void vmm_pixelformat_init_default(struct vmm_pixelformat *pf, int bpp);

/**
 * @brief 初始化不同字节序的像素格式
 *
 * 与 vmm_pixelformat_init_default() 的区别在于颜色分量的排列顺序：
 * 24 bpp 时红色位于最低字节（rmask 为 0x000000FF、bmask 为 0x00FF0000）；
 * 32 bpp 时红色位于 bits 8-15（rmask 为 0x0000FF00、bmask 为 0xFF000000），
 * 且 amask 为 0，但 amax 和 abits 仍分别被设为 255 和 8。仅处理 24 和
 * 32 bpp，其他 bpp 只设置位宽、字节数和 depth。pf 为 NULL 时直接返回。
 *
 * @param pf 待初始化的像素格式
 * @param bpp 每像素位数，仅 24、32 会被设置为具体布局
 */
void vmm_pixelformat_init_different_endian(struct vmm_pixelformat *pf, int bpp);

struct vmm_surface;

/**
 * @brief 显示表面操作集
 *
 * 所有回调均为可选，除 read8/read16/read32 返回读到的像素值外均无返回值。
 * refresh、gfx_* 和 text_* 回调由虚拟显示框架在持有对应虚拟显示的
 * surface_list_lock 自旋锁时调用，实现中不得睡眠。其中 gfx_update 由
 * vmm_virtual_display_surface_gfx_update() 调用，vmm_virtual_display_surface_gfx_copy()
 * 在缺少 gfx_copy 时也会退化为调用它；vmm_virtual_display_one_update() 调用的是
 * 虚拟显示操作集的 gfx_update，不经过本操作集。
 * write8/read8/write16/read16/write32/read32 由 vmm_surface_write8() 等
 * 内联封装直接调用，封装函数本身不加锁。
 */
struct vmm_surface_ops {
    void (*write8)(struct vmm_surface *s, uint8_t *dst, uint8_t val); /**< 向表面地址 dst 写入 8 位像素值；未实现时由封装函数直接写内存 */
    uint8_t (*read8)(struct vmm_surface *s, uint8_t *src); /**< 从表面地址 src 读取 8 位像素值；未实现时由封装函数直接读内存 */
    void (*write16)(struct vmm_surface *s, uint16_t *dst, uint16_t val); /**< 向表面地址 dst 写入 16 位像素值；未实现时由封装函数直接写内存 */
    uint16_t (*read16)(struct vmm_surface *s, uint16_t *src); /**< 从表面地址 src 读取 16 位像素值；未实现时由封装函数直接读内存 */
    void (*write32)(struct vmm_surface *s, uint32_t *dst, uint16_t val); /**< 向表面地址 dst 写入 32 位像素；val 的类型实际为 uint16_t；未实现时封装函数执行 *dst = val */
    uint16_t (*read32)(struct vmm_surface *s, uint32_t *src); /**< 从表面地址 src 读取 32 位像素；返回类型实际为 uint16_t；未实现时封装函数返回 *src */

    void (*refresh)(struct vmm_surface *s); /**< 刷新整个表面内容，由 vmm_virtual_display_surface_refresh() 调用 */
    void (*gfx_clear)(struct vmm_surface *s); /**< 清空图形表面，由 vmm_virtual_display_surface_gfx_clear() 调用 */
    void (*gfx_update)(struct vmm_surface *s, int x, int y, int w, int h); /**< 通知图形表面 (x,y,w,h) 区域已变化，由 vmm_virtual_display_surface_gfx_update() 调用；surface_gfx_copy 缺少 gfx_copy 时会退化为调用本回调 */
    void (*gfx_resize)(struct vmm_surface *s, int w, int h); /**< 将图形表面尺寸调整为 w×h，由 vmm_virtual_display_surface_gfx_resize() 调用 */
    void (*gfx_copy)(struct vmm_surface *s, int src_x, int src_y, int dst_x, int dst_y, int w, int h); /**< 从 (src_x,src_y) 到 (dst_x,dst_y) 复制 w×h 的图形区域；未实现但实现了 gfx_update 时，框架仅对目标区域调用 gfx_update */

    void (*text_clear)(struct vmm_surface *s); /**< 清空文本表面，由 vmm_virtual_display_surface_text_clear() 调用 */
    void (*text_cursor)(struct vmm_surface *s, int x, int y); /**< 设置文本光标位置，由 vmm_virtual_display_surface_text_cursor() 调用 */
    void (*text_resize)(struct vmm_surface *s, int w, int h); /**< 将文本表面尺寸调整为 w×h，由 vmm_virtual_display_surface_text_resize() 调用 */
    void (*text_update)(struct vmm_surface *s, int x, int y, int w, int h); /**< 通知文本表面 (x,y,w,h) 区域已变化，由 vmm_virtual_display_surface_text_update() 调用 */
};

/** @name 显示表面标志位
 * @brief 显示表面的内部状态标志
 * @{
 */
/** @brief 表面像素数据使用大端字节序；CONFIG_CPU_BE 下由 vmm_surface_init() 自动置位 */
#define VMM_SURFACE_BIG_ENDIAN_FLAG 0x01
/** @brief 表面结构体由 vmm_surface_alloc() 分配，vmm_surface_free() 仅释放带此标志的表面 */
#define VMM_SURFACE_ALLOCED_FLAG    0x02
/** @} */

/**
 * @brief 显示表面
 *
 * 描述一块由调用者提供的帧缓冲区及其像素格式；表面可被添加到某个
 * vmm_virtual_display 的 surface_list 中。
 */
struct vmm_surface {
    double_list_t                 head;                      /**< 挂入虚拟显示 surface_list 的链表节点 */
    char                          name[VMM_FIELD_NAME_SIZE]; /**< 表面名称，同一虚拟显示内必须唯一 */
    void                         *data;                      /**< 帧缓冲区起始地址，由调用者提供，框架不分配也不释放 */
    uint32_t                      data_size;                 /**< 帧缓冲区字节数，初始化时须不小于 width*height*pf.bytes_per_pixel */
    int                           height;                    /**< 表面高度（像素） */
    int                           width;                     /**< 表面宽度（像素） */
    uint32_t                      flags;                     /**< 表面标志位，取 VMM_SURFACE_xxx_FLAG 的组合 */
    struct vmm_pixelformat        pf;                        /**< 像素格式 */
    const struct vmm_surface_ops *ops;                       /**< 表面操作集 */
    void *private;                                           /**< 私有数据；vmm_surface_init() 当前忽略传入的 private 参数，固定置为 NULL */
};

/**
 * @brief 获取显示表面的私有数据
 * @param s 显示表面指针
 * @return 私有数据指针，s 为 NULL 或 s->private 为 NULL 时返回 NULL
 */
static inline void *vmm_surface_private(struct vmm_surface *s)
{
    return (s) ? s->private : NULL;
}

/**
 * @brief 向表面数据写入 8 位值
 *
 * 表面提供了 ops->write8 时调用该回调，否则直接执行 *dst = v。
 *
 * @param s 显示表面指针
 * @param dst 目标地址
 * @param v 写入值
 */
static inline void vmm_surface_write8(struct vmm_surface *s, uint8_t *dst, uint8_t v)
{
    if (s && s->ops && s->ops->write8) {
        s->ops->write8(s, dst, v);
    } else {
        *dst = v;
    }
}

/**
 * @brief 从表面数据读取 8 位值
 *
 * 表面提供了 ops->read8 时调用该回调，否则直接返回 *src。
 *
 * @param s 显示表面指针
 * @param src 源地址
 * @return 读取到的值
 */
static inline uint8_t vmm_surface_read8(struct vmm_surface *s, uint8_t *src)
{
    if (s && s->ops && s->ops->read8) {
        return s->ops->read8(s, src);
    } else {
        return *src;
    }
}

/**
 * @brief 向表面数据写入 16 位值
 *
 * 表面提供了 ops->write16 时调用该回调，否则直接执行 *dst = v。
 *
 * @param s 显示表面指针
 * @param dst 目标地址
 * @param v 写入值
 */
static inline void vmm_surface_write16(struct vmm_surface *s, uint16_t *dst, uint16_t v)
{
    if (s && s->ops && s->ops->write16) {
        s->ops->write16(s, dst, v);
    } else {
        *dst = v;
    }
}

/**
 * @brief 从表面数据读取 16 位值
 *
 * 表面提供了 ops->read16 时调用该回调，否则直接返回 *src。
 *
 * @param s 显示表面指针
 * @param src 源地址
 * @return 读取到的值
 */
static inline uint16_t vmm_surface_read16(struct vmm_surface *s, uint16_t *src)
{
    if (s && s->ops && s->ops->read16) {
        return s->ops->read16(s, src);
    } else {
        return *src;
    }
}

/**
 * @brief 向表面数据写入 32 位值
 *
 * 表面提供了 ops->write32 时调用该回调，否则直接执行 *dst = v。
 * 注意：v 以及回调的 val 参数类型均为 uint16_t，与函数名中的 32 位
 * 并不一致，这里沿用现有接口签名。
 *
 * @param s 显示表面指针
 * @param dst 目标地址
 * @param v 写入值
 */
static inline void vmm_surface_write32(struct vmm_surface *s, uint32_t *dst, uint16_t v)
{
    if (s && s->ops && s->ops->write32) {
        s->ops->write32(s, dst, v);
    } else {
        *dst = v;
    }
}

/**
 * @brief 从表面数据读取 32 位值
 *
 * 表面提供了 ops->read32 时调用该回调，否则直接返回 *src。
 * 注意：回调返回类型为 uint16_t，封装函数将其扩展后作为 uint32_t 返回。
 *
 * @param s 显示表面指针
 * @param src 源地址
 * @return 读取到的值
 */
static inline uint32_t vmm_surface_read32(struct vmm_surface *s, uint32_t *src)
{
    if (s && s->ops && s->ops->read32) {
        return s->ops->read32(s, src);
    } else {
        return *src;
    }
}

/**
 * @brief 从客户机内存更新表面数据
 *
 * 从客户机物理地址 gphys 开始按行读取像素数据，每块最多读取 256 字节，
 * 经像素转换回调 fn 转换后写入表面的帧缓冲区。cols 和 rows 会分别裁剪
 * 到表面宽度和高度；first_row 必须位于 [0, 裁剪后的行数) 内，否则直接
 * 返回。某次客户机内存读取返回的长度小于请求长度时，该块数据被跳过，
 * 不调用 fn。dest_row_pitch 或 dest_col_pitch 为负时，起始目标地址会
 * 相应调整，以支持从右到左或从下到上的填充顺序。
 * 若 s、guest、first_row 或 last_row 为 NULL，或 rows/cols 非正、
 * src_width 非正、dest_row_pitch 为 0，则直接返回且不修改 last_row。
 *
 * @param s 目标显示表面
 * @param guest 源数据所属的客户机
 * @param gphys 源数据在客户机中的起始物理地址
 * @param cols 源区域宽度（像素），超过表面宽度时被裁剪
 * @param rows 源区域高度（像素），超过表面高度时被裁剪
 * @param src_width 源数据每行的字节数
 * @param dest_row_pitch 目标缓冲区相邻行之间的字节数，负值表示反向填充
 * @param dest_col_pitch 目标缓冲区相邻像素之间的字节数，负值表示反向填充；并作为 deststep 原样传给 fn
 * @param fn 像素转换回调，参数依次为表面、fn_private、目标地址、源数据、本块像素数、目标像素间距；vmm_surface_update() 不检查其是否为 NULL
 * @param fn_private 传给 fn 的私有数据
 * @param first_row 起始行号（从 0 开始），仅作为输入
 * @param last_row 输出参数，完整处理时写入循环结束后的行索引（等于裁剪后的行数）；提前返回时不修改
 */
void vmm_surface_update(
    struct vmm_surface *s, struct vmm_guest *guest, physical_addr_t gphys, int cols, /* 宽度（像素）。 */
    int rows,                                                                        /* 高度（像素）。 */
    int src_width,                                                                   /* 源数据每行字节数。 */
    int dest_row_pitch,                                                              /* 目标缓冲区相邻行之间的字节数。 */
    int dest_col_pitch,                                                              /* 目标缓冲区相邻像素之间的字节数。 */
    void (*fn)(struct vmm_surface *s, void *private, uint8_t *dst, const uint8_t *src, int width, int deststep), void *fn_private,
    int *first_row,                                                                  /* 仅输入。 */
    int *last_row);                                                                  /* 仅输出。 */

/**
 * @brief 初始化调用者提供的显示表面
 *
 * 校验参数并填充表面结构，帧缓冲区 data 由调用者提供，不会被复制或分配。
 * 宽高非正、data_size 小于 width*height*pf->bytes_per_pixel，或名称长度
 * 超出 name 字段容量时返回 VMM_ERR_INVALID。CONFIG_CPU_BE 下还会自动
 * 追加 VMM_SURFACE_BIG_ENDIAN_FLAG。
 * 注意：private 参数当前未被使用，函数会把 s->private 置为 NULL。
 *
 * @param s 待初始化的显示表面
 * @param name 表面名称，会被复制到 s->name
 * @param data 帧缓冲区起始地址
 * @param data_size 帧缓冲区字节数
 * @param height 表面高度（像素），必须为正
 * @param width 表面宽度（像素），必须为正
 * @param flags 表面标志位
 * @param pf 像素格式，会被复制到 s->pf
 * @param ops 表面操作集
 * @param private 私有数据指针，当前未使用
 * @return 成功返回 VMM_OK；s、name、data、pf 或 ops 为 NULL 时返回 VMM_ERR_FAIL；
 *         宽高、缓冲区大小或名称长度非法时返回 VMM_ERR_INVALID
 */
int vmm_surface_init(
    struct vmm_surface *s, const char *name, void *data, uint32_t data_size, int height, int width, uint32_t flags, struct vmm_pixelformat *pf,
    const struct vmm_surface_ops *ops, void *private);

/**
 * @brief 分配并初始化新的显示表面
 *
 * 仅分配 struct vmm_surface 自身，帧缓冲区仍由调用者通过 data 提供。
 * 内部以 flags | VMM_SURFACE_ALLOCED_FLAG 调用 vmm_surface_init()，因此
 * 返回的表面可以由 vmm_surface_free() 释放。private 参数会传给
 * vmm_surface_init()，但该函数当前会忽略它。
 *
 * @param name 表面名称
 * @param data 帧缓冲区起始地址
 * @param data_size 帧缓冲区字节数
 * @param height 表面高度（像素）
 * @param width 表面宽度（像素）
 * @param flags 表面标志位
 * @param pf 像素格式
 * @param ops 表面操作集
 * @param private 私有数据指针，当前被 vmm_surface_init() 忽略
 * @return 成功返回显示表面指针；内存分配失败或初始化失败返回 NULL
 */
struct vmm_surface *vmm_surface_alloc(
    const char *name, void *data, uint32_t data_size, int height, int width, uint32_t flags, struct vmm_pixelformat *pf,
    const struct vmm_surface_ops *ops, void *private);

/**
 * @brief 释放显示表面
 *
 * 仅当表面带有 VMM_SURFACE_ALLOCED_FLAG（即由 vmm_surface_alloc() 分配）
 * 时才释放结构体内存。该函数不会释放 data 指向的帧缓冲区，也不会把表面
 * 从虚拟显示的 surface_list 中摘除，调用者应先调用
 * vmm_virtual_display_del_surface()。
 *
 * @param s 显示表面指针；为 NULL 或未带分配标志时不做任何操作
 */
void vmm_surface_free(struct vmm_surface *s);

/**
 * @brief 获取给定表面的行步长
 * @param s 显示表面指针
 * @return 返回行步长（字节），表面为空返回 0
 */
static inline int vmm_surface_stride(struct vmm_surface *s)
{
    return (s) ? s->width * s->pf.bytes_per_pixel : 0;
}

/**
 * @brief 获取显示表面的数据指针
 * @param s 显示表面指针
 * @return 帧缓冲区指针，表面为空返回 NULL
 */
static inline void *vmm_surface_data(struct vmm_surface *s)
{
    return (s) ? s->data : NULL;
}

/**
 * @brief 获取给定表面的宽度
 * @param s 显示表面指针
 * @return 返回宽度（像素），表面为空返回 0
 */
static inline int vmm_surface_width(struct vmm_surface *s)
{
    return (s) ? s->width : 0;
}

/**
 * @brief 获取给定表面的高度
 * @param s 显示表面指针
 * @return 返回高度（像素），表面为空返回 0
 */
static inline int vmm_surface_height(struct vmm_surface *s)
{
    return (s) ? s->height : 0;
}

/**
 * @brief 获取给定表面的每像素位数
 * @param s 显示表面指针
 * @return 返回每像素位数，表面为空返回 0
 */
static inline int vmm_surface_bits_per_pixel(struct vmm_surface *s)
{
    return (s) ? s->pf.bits_per_pixel : 0;
}

/**
 * @brief 获取给定表面的每像素字节数
 *
 * 由 pf.bits_per_pixel 向上取整除以 8 计算，不使用 pf.bytes_per_pixel。
 *
 * @param s 显示表面指针
 * @return 返回每像素字节数，表面为空返回 0
 */
static inline int vmm_surface_bytes_per_pixel(struct vmm_surface *s)
{
    return (((s) ? s->pf.bits_per_pixel : 0) + 7) / 8;
}

struct vmm_virtual_display;

/**
 * @brief 虚拟显示操作集
 *
 * 由显示（或帧缓冲）模拟器实现，供虚拟显示框架回调。gfx_pixeldata 返回
 * VMM_OK 或负错误码，其余回调无返回值。invalidate 和 text_update 调用时
 * 不持有 surface_list_lock；gfx_update 直接经
 * vmm_virtual_display_one_update() 调用时不持锁，但经
 * vmm_virtual_display_update() 调用时持有 surface_list_lock，实现中不得
 * 依赖可睡眠操作或反向获取该锁。
 */
struct vmm_virtual_display_ops {
    void (*invalidate)(struct vmm_virtual_display *vdis); /**< 使虚拟显示内容失效；由 vmm_virtual_display_invalidate() 调用，无返回值 */
    int (*gfx_pixeldata)(struct vmm_virtual_display *vdis, struct vmm_pixelformat *pf, uint32_t *rows, uint32_t *cols, physical_addr_t *pa); /**< 获取图形显示信息：填写像素格式 pf、行数 rows、列数 cols 和帧缓冲区主机物理地址 pa；由 vmm_virtual_display_get_pixeldata() 调用，成功返回 VMM_OK，失败返回负值错误码 */
    void (*gfx_update)(struct vmm_virtual_display *vdis, struct vmm_surface *s); /**< 通知虚拟显示表面 s 的内容已更新；由 vmm_virtual_display_one_update() 调用，无返回值 */
    void (*text_update)(struct vmm_virtual_display *vdis, uint64_t *text); /**< 通知虚拟显示文本数据已更新，text 指向 8 字节字符数据；由 vmm_virtual_display_text_update() 调用，无返回值 */
};

/**
 * @brief 虚拟显示实例
 */
struct vmm_virtual_display {
    double_list_t                         head;                      /**< 挂入全局虚拟显示链表的节点 */
    char                                  name[VMM_FIELD_NAME_SIZE]; /**< 名称，全局唯一 */
    vmm_spinlock_t                        surface_list_lock;         /**< 保护 surface_list 的自旋锁 */
    double_list_t                         surface_list;              /**< 已添加的表面链表，元素类型为 struct vmm_surface */
    const struct vmm_virtual_display_ops *ops;                       /**< 显示操作集，创建后保持不变 */
    void *private;                                                   /**< 私有数据，由创建者指定 */
};

/**
 * @brief 获取虚拟显示的像素格式和帧缓冲信息
 *
 * 调用 vdis->ops->gfx_pixeldata 填写输出参数；操作集未实现该回调时返回
 * VMM_ERR_OPNOTSUPP，任一参数为 NULL 时返回 VMM_ERR_FAIL。
 *
 * @param vdis 虚拟显示设备指针
 * @param pf 用于返回像素格式
 * @param rows 用于返回显示行数
 * @param cols 用于返回显示列数
 * @param pa 用于返回帧缓冲区主机物理地址
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_FAIL；未实现 gfx_pixeldata 返回 VMM_ERR_OPNOTSUPP；回调返回的错误码原样返回
 */
int vmm_virtual_display_get_pixeldata(
    struct vmm_virtual_display *vdis, struct vmm_pixelformat *pf, uint32_t *rows, uint32_t *cols, physical_addr_t *pa);

/**
 * @brief 对指定表面触发一次显示更新
 *
 * vdis 和 s 非空且 ops->gfx_update 存在时直接调用该回调；本函数不获取
 * surface_list_lock，调用者需自行保证表面属于该虚拟显示。
 *
 * @param vdis 虚拟显示设备指针
 * @param s 显示表面指针
 */
void vmm_virtual_display_one_update(struct vmm_virtual_display *vdis, struct vmm_surface *s);

/**
 * @brief 更新虚拟显示的所有表面
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，对每个表面调用
 * vmm_virtual_display_one_update()。
 *
 * @param vdis 虚拟显示设备指针
 */
void vmm_virtual_display_update(struct vmm_virtual_display *vdis);

/**
 * @brief 使虚拟显示内容失效
 *
 * 若 ops->invalidate 存在则调用该回调；本函数不获取 surface_list_lock。
 *
 * @param vdis 虚拟显示设备指针
 */
void vmm_virtual_display_invalidate(struct vmm_virtual_display *vdis);

/**
 * @brief 更新虚拟显示的文本内容
 *
 * vdis 和 chardata 非空且 ops->text_update 存在时调用该回调。
 *
 * @param vdis 虚拟显示设备指针
 * @param chardata 指向 8 字节字符数据的指针
 */
void vmm_virtual_display_text_update(struct vmm_virtual_display *vdis, uint64_t *chardata);

/**
 * @brief 刷新虚拟显示的所有表面
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，对每个表面调用
 * ops->refresh（若存在）。
 *
 * @param vdis 虚拟显示设备指针
 */
void vmm_virtual_display_surface_refresh(struct vmm_virtual_display *vdis);

/**
 * @brief 清除虚拟显示的所有图形表面
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，对每个表面调用
 * ops->gfx_clear（若存在）。
 *
 * @param vdis 虚拟显示设备指针
 */
void vmm_virtual_display_surface_gfx_clear(struct vmm_virtual_display *vdis);

/**
 * @brief 更新虚拟显示所有图形表面的指定区域
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list。对每个表面先把
 * x、y 限制到 [0, 表面宽/高] 范围，把 w、h 分别限制为不超过 width-x、
 * height-y，再调用 ops->gfx_update。
 *
 * @param vdis 虚拟显示设备指针
 * @param x 区域左上角 X 坐标
 * @param y 区域左上角 Y 坐标
 * @param w 区域宽度（像素）
 * @param h 区域高度（像素）
 */
void vmm_virtual_display_surface_gfx_update(struct vmm_virtual_display *vdis, int x, int y, int w, int h);

/**
 * @brief 调整虚拟显示所有图形表面的尺寸
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，把 w、h 限制为
 * 不小于 0 后调用 ops->gfx_resize（若存在）。
 *
 * @param vdis 虚拟显示设备指针
 * @param w 新的宽度（像素）
 * @param h 新的高度（像素）
 */
void vmm_virtual_display_surface_gfx_resize(struct vmm_virtual_display *vdis, int w, int h);

/**
 * @brief 复制虚拟显示所有图形表面的矩形区域
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list。对每个表面分别
 * 按源坐标和目标坐标把矩形裁剪到表面范围内，再取两者允许宽高的较小值
 * 调用 ops->gfx_copy；未实现 gfx_copy 但实现了 gfx_update 时，退化为
 * 对目标区域调用 gfx_update。
 *
 * @param vdis 虚拟显示设备指针
 * @param src_x 源矩形左上角 X 坐标
 * @param src_y 源矩形左上角 Y 坐标
 * @param dst_x 目标矩形左上角 X 坐标
 * @param dst_y 目标矩形左上角 Y 坐标
 * @param w 矩形宽度（像素）
 * @param h 矩形高度（像素）
 */
void vmm_virtual_display_surface_gfx_copy(struct vmm_virtual_display *vdis, int src_x, int src_y, int dst_x, int dst_y, int w, int h);

/**
 * @brief 清除虚拟显示的所有文本表面
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，对每个表面调用
 * ops->text_clear（若存在）。
 *
 * @param vdis 虚拟显示设备指针
 */
void vmm_virtual_display_surface_text_clear(struct vmm_virtual_display *vdis);

/**
 * @brief 设置虚拟显示所有文本表面的光标位置
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，把 x、y 原样传给
 * 每个表面的 ops->text_cursor（若存在），不做坐标裁剪。
 *
 * @param vdis 虚拟显示设备指针
 * @param x 光标 X 坐标
 * @param y 光标 Y 坐标
 */
void vmm_virtual_display_surface_text_cursor(struct vmm_virtual_display *vdis, int x, int y);

/**
 * @brief 更新虚拟显示所有文本表面的指定区域
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，把 x、y、w、h
 * 原样传给每个表面的 ops->text_update（若存在），不做坐标裁剪。
 *
 * @param vdis 虚拟显示设备指针
 * @param x 区域左上角 X 坐标
 * @param y 区域左上角 Y 坐标
 * @param w 区域宽度（像素）
 * @param h 区域高度（像素）
 */
void vmm_virtual_display_surface_text_update(struct vmm_virtual_display *vdis, int x, int y, int w, int h);

/**
 * @brief 调整虚拟显示所有文本表面的尺寸
 *
 * 在持有 surface_list_lock 的情况下遍历 surface_list，把 w、h 原样传给
 * 每个表面的 ops->text_resize（若存在），不做数值裁剪。
 *
 * @param vdis 虚拟显示设备指针
 * @param w 新的宽度（像素）
 * @param h 新的高度（像素）
 */
void vmm_virtual_display_surface_text_resize(struct vmm_virtual_display *vdis, int w, int h);

/**
 * @brief 向虚拟显示添加表面
 *
 * 在持有 surface_list_lock 的情况下按名称检查是否已有同名表面；不存在
 * 则把表面追加到 surface_list 尾部。本函数不复制表面，也不分配其帧
 * 缓冲区。
 *
 * @param vdis 虚拟显示设备指针
 * @param s 显示表面指针
 * @return 成功返回 VMM_OK；vdis 或 s 为 NULL 返回 VMM_ERR_INVALID；同名表面已存在返回 VMM_ERR_EXIST
 */
int vmm_virtual_display_add_surface(struct vmm_virtual_display *vdis, struct vmm_surface *s);

/**
 * @brief 从虚拟显示删除表面
 *
 * 在持有 surface_list_lock 的情况下按名称查找并摘除表面；不会释放表面
 * 结构体或其帧缓冲区。
 *
 * @param vdis 虚拟显示设备指针
 * @param s 显示表面指针，仅使用其名称进行匹配
 * @return 成功返回 VMM_OK；vdis 或 s 为 NULL 返回 VMM_ERR_INVALID；未找到同名表面返回 VMM_ERR_NOTAVAIL
 */
int vmm_virtual_display_del_surface(struct vmm_virtual_display *vdis, struct vmm_surface *s);

/**
 * @brief 创建虚拟显示
 *
 * 要求 name 和 ops 非空，名称在全局虚拟显示列表中唯一且长度不超过名称
 * 字段容量。成功后初始化 surface_list 和 surface_list_lock，保存 ops 和
 * private，并在释放全局链表锁后广播 VMM_VDISPLAY_EVENT_CREATE 事件。
 *
 * @param name 虚拟显示名称
 * @param ops 虚拟显示操作集，调用者需保证其在实例生命周期内有效
 * @param private 私有数据指针
 * @return 成功返回虚拟显示指针；name 或 ops 为 NULL、名称重复、名称过长或内存分配失败时返回 NULL
 */
struct vmm_virtual_display *vmm_virtual_display_create(const char *name, const struct vmm_virtual_display_ops *ops, void *private);

/**
 * @brief 销毁虚拟显示
 *
 * 先广播 VMM_VDISPLAY_EVENT_DESTROY 事件（此时尚未从全局链表移除），
 * 再清空 surface_list（仅摘除，不释放表面），最后从全局链表移除并释放
 * 虚拟显示结构体。
 *
 * @param vdis 虚拟显示设备指针
 * @return 成功返回 VMM_OK；vdis 为 NULL 或全局链表为空时返回 VMM_ERR_FAIL；
 *         全局链表中未找到同名实例时返回 VMM_ERR_NOTAVAIL
 */
int vmm_virtual_display_destroy(struct vmm_virtual_display *vdis);

/**
 * @brief 获取虚拟显示的私有上下文
 * @param vdis 虚拟显示设备指针
 * @return 私有数据指针，虚拟显示为 NULL 时返回 NULL
 */
static inline void *vmm_virtual_display_private(struct vmm_virtual_display *vdis)
{
    return (vdis) ? vdis->private : NULL;
}

/**
 * @brief 按名称查找虚拟显示
 *
 * 在全局虚拟显示链表中查找。返回的指针不带引用计数，调用者需自行与
 * vmm_virtual_display_destroy() 同步。
 *
 * @param name 虚拟显示名称
 * @return 成功返回虚拟显示指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_virtual_display *vmm_virtual_display_find(const char *name);

/**
 * @brief 遍历虚拟显示
 *
 * 在持有全局虚拟显示链表锁的情况下依次调用 fn。start 非空时，从指针
 * 等于 start 的实例开始（包含该实例）；start 不在链表中时不调用任何
 * 回调。fn 返回非 0 时停止遍历并返回该值。回调执行期间持有全局互斥锁，
 * 应避免长时间阻塞，也不得调用会获取同一把锁的接口（如 create、destroy、
 * find、count）。
 *
 * @param start 遍历起始实例指针，NULL 表示从链表头开始
 * @param data 传给 fn 的用户自定义数据
 * @param fn 遍历回调，返回 0 继续遍历，返回非 0 停止遍历
 * @return 全部遍历完成返回 VMM_OK；fn 为 NULL 返回 VMM_ERR_INVALID；否则返回 fn 最后返回的非 0 值
 */
int vmm_virtual_display_iterate(struct vmm_virtual_display *start, void *data, int (*fn)(struct vmm_virtual_display *vdis, void *data));

/**
 * @brief 获取虚拟显示的数量
 *
 * 在持有全局虚拟显示链表锁的情况下统计链表节点数。
 *
 * @return 返回当前虚拟显示数量
 */
uint32_t vmm_virtual_display_count(void);

#endif /* __VMM_VDISPLAY_H_ */
