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
 * @file vmm_virtual_input.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟键盘与虚拟鼠标接口
 *
 * @details 定义虚拟输入设备对象、键盘 LED 状态处理器和创建/销毁通知，
 *          并提供按键事件与鼠标事件的注入接口及查找、遍历、计数接口。
 *          虚拟输入设备由输入模拟器（如 PS/2、VirtIO 输入）创建，显示
 *          后端或命令通过 vmm_vkeyboard_event()/vmm_vmouse_event() 注入事件。
 */

#ifndef __VMM_VINPUT_H_
#define __VMM_VINPUT_H_

#include <libs/list.h>
#include <vmm_limits.h>
#include <vmm_notifier.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 虚拟输入子系统模块初始化优先级 */
#define VMM_VINPUT_IPRIORITY              0

/** @name 虚拟输入通知事件
 * @{
 */
/** @brief 虚拟键盘创建事件，事件数据为新键盘指针 */
#define VMM_VINPUT_EVENT_CREATE_KEYBOARD  0x01
/** @brief 虚拟键盘销毁事件，事件数据为待销毁键盘指针 */
#define VMM_VINPUT_EVENT_DESTROY_KEYBOARD 0x02
/** @brief 虚拟鼠标创建事件，事件数据为新鼠标指针 */
#define VMM_VINPUT_EVENT_CREATE_MOUSE     0x03
/** @brief 虚拟鼠标销毁事件，事件数据为待销毁鼠标指针 */
#define VMM_VINPUT_EVENT_DESTROY_MOUSE    0x04

/** @} */

/**
 * @brief 虚拟输入通知事件负载
 *
 * 创建或销毁键盘/鼠标时通过阻塞通知链广播，data 指向对应的
 * struct vmm_vkeyboard 或 struct vmm_vmouse 对象。
 */
struct vmm_virtual_input_event {
    void *data; /**< 事件关联的 vmm_vkeyboard 或 vmm_vmouse 指针 */
};

/**
 * @brief 注册虚拟输入客户端
 *
 * 客户端会收到虚拟键盘/鼠标的创建与销毁事件；底层使用阻塞通知链，
 * 必须在进程上下文中调用。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_virtual_input_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销虚拟输入客户端
 *
 * 必须在进程上下文中调用，且不得在通知器回调内部调用。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_virtual_input_unregister_client(vmm_notifier_block_t *nb);

/** @name 键盘 LED 状态位
 * @{
 */
/** @brief 滚动锁定 LED */
#define VMM_SCROLL_LOCK_LED (1 << 0)
/** @brief 数字锁定 LED */
#define VMM_NUM_LOCK_LED    (1 << 1)
/** @brief 大写锁定 LED */
#define VMM_CAPS_LOCK_LED   (1 << 2)
/** @} */

struct vmm_vkeyboard;

/**
 * @brief 虚拟键盘 LED 状态处理器
 *
 * 处理器挂入 struct vmm_vkeyboard 的 led_handler_list。LED 状态变化时，
 * led_change 在持有键盘 ledstate_lock 且关闭中断的上下文中被调用，
 * 因此回调中不得睡眠。
 */
struct vmm_vkeyboard_led_handler {
    double_list_t head; /**< 挂入键盘 LED 处理器链表的节点 */
    /**
     * @brief LED 状态变化回调
     *
     * 参数依次为所属虚拟键盘、新的 LED 状态位图（由 VMM_*_LOCK_LED
     * 组合而成）和注册时传入的私有数据。
     */
    void (*led_change)(struct vmm_vkeyboard *vkbd, int ledstate, void *private);
    void *private; /**< 注册时传入的私有数据，原样传给 led_change */
};

/**
 * @brief 虚拟键盘设备
 *
 * 维护按键事件回调、LED 状态及其处理器链表，并作为全局键盘链表的节点。
 */
struct vmm_vkeyboard {
    double_list_t  head;                      /**< 挂入全局键盘链表的节点 */
    char           name[VMM_FIELD_NAME_SIZE]; /**< 键盘名称，全局唯一 */
    vmm_spinlock_t ledstate_lock;             /**< 保护 ledstate 与 led_handler_list 的自旋锁 */
    int            ledstate;                  /**< 当前 LED 状态位图，由 VMM_*_LOCK_LED 组合 */
    double_list_t  led_handler_list;          /**< 已注册的 LED 状态处理器链表 */
    /**
     * @brief 按键事件回调
     *
     * 参数依次为所属虚拟键盘、键码和虚拟键值，由
     * vmm_vkeyboard_event() 调用；可为 NULL。
     */
    void (*kbd_event)(struct vmm_vkeyboard *vkbd, int vkeycode, int vkey);
    void *private; /**< 私有数据，供创建者保存自身上下文 */
};

/**
 * @brief 创建虚拟键盘
 *
 * 名称必须非 NULL 且不能与已注册键盘重名。创建成功后键盘被加入全局
 * 链表，并广播 VMM_VINPUT_EVENT_CREATE_KEYBOARD 事件。
 *
 * @param name 键盘名称，拷贝到对象内部；过长时创建失败
 * @param kbd_event 按键事件回调；为 NULL 时键盘仍可创建，但
 *                  vmm_vkeyboard_event() 将返回 VMM_ERR_INVALID
 * @param private 私有数据，可通过 vmm_vkeyboard_private() 获取
 * @return 成功返回虚拟键盘指针；名称为 NULL、重名、内存不足或名称过长
 *         时返回 NULL
 */
struct vmm_vkeyboard *vmm_vkeyboard_create(const char *name, void (*kbd_event)(struct vmm_vkeyboard *, int, int), void *private);

/**
 * @brief 销毁虚拟键盘
 *
 * 先广播 VMM_VINPUT_EVENT_DESTROY_KEYBOARD 事件，释放全部 LED 状态
 * 处理器，再按名称从全局链表中摘除并释放键盘。传入指针仅用于取名称
 * 和广播事件，实际释放的是链表中同名对象。
 *
 * @param vkbd 虚拟键盘设备指针
 * @return 成功返回 VMM_OK；vkbd 为 NULL 或全局键盘链表为空返回
 *         VMM_ERR_FAIL；未找到同名键盘返回 VMM_ERR_NOTAVAIL
 */
int vmm_vkeyboard_destroy(struct vmm_vkeyboard *vkbd);

/**
 * @brief 获取虚拟键盘的私有上下文
 *
 * @param vkbd 虚拟键盘设备指针
 * @return 私有数据指针；vkbd 为 NULL 时返回 NULL
 */
static inline void *vmm_vkeyboard_private(struct vmm_vkeyboard *vkbd)
{
    return (vkbd) ? vkbd->private : NULL;
}

/**
 * @brief 向虚拟键盘注入按键事件
 *
 * 直接调用键盘注册的 kbd_event 回调，不做按键状态跟踪。
 *
 * @param vkbd 虚拟键盘设备指针
 * @param vkeycode 键码（扫描码，使用 SCANCODE_* 位定义）
 * @param vkey 虚拟键值（VKEY 索引），原样传给 kbd_event
 * @return 成功返回 VMM_OK；vkbd 为 NULL 或未注册 kbd_event 返回
 *         VMM_ERR_INVALID
 */
int vmm_vkeyboard_event(struct vmm_vkeyboard *vkbd, int vkeycode, int vkey);

/**
 * @brief 注册虚拟键盘 LED 状态处理器
 *
 * 以 (led_change, private) 组合判重；注册后键盘 LED 状态每次变化都会
 * 回调该处理器。
 *
 * @param vkbd 虚拟键盘设备指针
 * @param led_change LED 状态变化回调
 * @param private 传给回调的私有数据，同时参与判重
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_INVALID；相同
 *         回调与私有数据组合已存在返回 VMM_ERR_EXIST；内存不足返回
 *         VMM_ERR_NOMEM
 */
int vmm_vkeyboard_add_led_handler(struct vmm_vkeyboard *vkbd, void (*led_change)(struct vmm_vkeyboard *, int, void *), void *private);

/**
 * @brief 注销虚拟键盘 LED 状态处理器
 *
 * 以 (led_change, private) 组合查找并移除处理器。
 *
 * @param vkbd 虚拟键盘设备指针
 * @param led_change LED 状态变化回调
 * @param private 注册时提供的私有数据
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_INVALID；未找到
 *         匹配的处理器返回 VMM_ERR_NOTAVAIL
 */
int vmm_vkeyboard_del_led_handler(struct vmm_vkeyboard *vkbd, void (*led_change)(struct vmm_vkeyboard *, int, void *), void *private);

/**
 * @brief 设置虚拟键盘的 LED 状态
 *
 * 在 ledstate_lock 保护下更新 ledstate，然后依次调用所有已注册处理器
 * 的 led_change 回调；vkbd 为 NULL 时直接返回。
 *
 * @param vkbd 虚拟键盘设备指针
 * @param ledstate 新的 LED 状态位图（VMM_*_LOCK_LED 组合）
 */
void vmm_vkeyboard_set_ledstate(struct vmm_vkeyboard *vkbd, int ledstate);

/**
 * @brief 获取虚拟键盘的 LED 状态
 *
 * @param vkbd 虚拟键盘设备指针
 * @return 当前 LED 状态位图；vkbd 为 NULL 时返回 0
 */
int vmm_vkeyboard_get_ledstate(struct vmm_vkeyboard *vkbd);

/**
 * @brief 按名称查找虚拟键盘
 *
 * @param name 键盘名称
 * @return 成功返回虚拟键盘指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_vkeyboard *vmm_vkeyboard_find(const char *name);

/**
 * @brief 遍历虚拟键盘
 *
 * 从 start 开始（含 start）依次调用 fn，回调返回非 0 时提前结束遍历。
 * 回调在持有全局键盘链表互斥锁期间调用，不得再调用会获取该锁的接口。
 *
 * @param start 遍历起始键盘，NULL 表示从链表头开始
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为键盘与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL
 *         返回 VMM_ERR_INVALID
 */
int vmm_vkeyboard_iterate(struct vmm_vkeyboard *start, void *data, int (*fn)(struct vmm_vkeyboard *vkbd, void *data));

/**
 * @brief 获取虚拟键盘的数量
 *
 * @return 全局键盘链表中的键盘数量
 */
uint32_t vmm_vkeyboard_count(void);

/** @name 鼠标按键位
 * @{
 */
/** @brief 左键 */
#define VMM_MOUSE_LBUTTON 0x01
/** @brief 右键 */
#define VMM_MOUSE_RBUTTON 0x02
/** @brief 中键 */
#define VMM_MOUSE_MBUTTON 0x04

/** @} */

/**
 * @brief 虚拟鼠标设备
 *
 * 维护坐标模式、图形显示参数、累计/绝对位置以及鼠标事件回调，并作为
 * 全局鼠标链表的节点。
 */
struct vmm_vmouse {
    double_list_t head;                      /**< 挂入全局鼠标链表的节点 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 鼠标名称，全局唯一 */
    bool          absolute;                  /**< TRUE 表示绝对坐标模式，FALSE 表示相对位移模式 */
    uint32_t      graphics_width;            /**< 图形显示区宽度（像素），相对模式下用于旋转变换 */
    uint32_t      graphics_height;           /**< 图形显示区高度（像素），相对模式下用于旋转变换 */
    uint32_t      graphics_rotation;         /**< 图形旋转角度，仅 0/90/180/270 有效 */
    int           abs_x;                     /**< 绝对坐标模式下为 X 坐标，否则为累计 X 位移 */
    int           abs_y;                     /**< 绝对坐标模式下为 Y 坐标，否则为累计 Y 位移 */
    int           abs_z;                     /**< 绝对坐标模式下为 Z 坐标，否则为累计 Z 位移 */
    /**
     * @brief 鼠标事件回调
     *
     * 参数依次为所属虚拟鼠标、坐标变换后的 X/Y/Z 分量和按键状态
     * （VMM_MOUSE_* 位组合），由 vmm_vmouse_event() 调用；可为 NULL。
     */
    void (*mouse_event)(struct vmm_vmouse *vmou, int dx, int dy, int dz, int buttons_state);
    void *private; /**< 私有数据，供创建者保存自身上下文 */
};

/**
 * @brief 创建虚拟鼠标
 *
 * 名称必须非 NULL 且不能与已注册鼠标重名。图形尺寸、旋转角度和绝对
 * 位置均初始化为 0；创建成功后加入全局链表并广播
 * VMM_VINPUT_EVENT_CREATE_MOUSE 事件。
 *
 * @param name 鼠标名称，拷贝到对象内部；过长时创建失败
 * @param absolute TRUE 表示绝对坐标模式，FALSE 表示相对位移模式
 * @param mouse_event 鼠标事件回调；可为 NULL
 * @param private 私有数据，可通过 vmm_vmouse_private() 获取
 * @return 成功返回虚拟鼠标指针；名称为 NULL、重名、内存不足或名称过长
 *         时返回 NULL
 */
struct vmm_vmouse *vmm_vmouse_create(
    const char *name, bool absolute, void (*mouse_event)(struct vmm_vmouse *vmou, int dx, int dy, int dz, int buttons_state), void *private);

/**
 * @brief 销毁虚拟鼠标
 *
 * 先广播 VMM_VINPUT_EVENT_DESTROY_MOUSE 事件，再按名称从全局链表中
 * 摘除并释放鼠标。传入指针仅用于取名称和广播事件，实际释放的是链表中
 * 同名对象。
 *
 * @param vmou 虚拟鼠标设备指针
 * @return 成功返回 VMM_OK；vmou 为 NULL 或全局鼠标链表为空返回
 *         VMM_ERR_FAIL；未找到同名鼠标返回 VMM_ERR_NOTAVAIL
 */
int vmm_vmouse_destroy(struct vmm_vmouse *vmou);

/**
 * @brief 获取虚拟鼠标的私有上下文
 *
 * @param vmou 虚拟鼠标设备指针
 * @return 私有数据指针；vmou 为 NULL 时返回 NULL
 */
static inline void *vmm_vmouse_private(struct vmm_vmouse *vmou)
{
    return (vmou) ? vmou->private : NULL;
}

/**
 * @brief 向虚拟鼠标注入鼠标事件
 *
 * 绝对坐标模式下把 dx/dy/dz 直接写入 abs_x/abs_y/abs_z，相对模式下
 * 累加到这三个字段。随后按 graphics_rotation 对 dx/dy 做旋转变换并
 * 调用 mouse_event，dz 与 buttons_state 原样传递。未提供 mouse_event
 * 时直接返回 VMM_OK。
 *
 * @param vmou 虚拟鼠标设备指针
 * @param dx X 方向坐标或位移增量
 * @param dy Y 方向坐标或位移增量
 * @param dz Z 方向坐标或位移增量（滚轮）
 * @param buttons_state 按键状态位图（VMM_MOUSE_* 组合）
 * @return 成功返回 VMM_OK；vmou 为 NULL 返回 VMM_ERR_INVALID
 *
 * @note 旋转角度不是 0/90/180/270 时不会调用 mouse_event，但仍返回
 *       VMM_OK。
 */
int vmm_vmouse_event(struct vmm_vmouse *vmou, int dx, int dy, int dz, int buttons_state);

/**
 * @brief 复位虚拟鼠标的累计位置
 *
 * 仅把 abs_x、abs_y、abs_z 清零，不修改坐标模式、图形参数和事件回调。
 *
 * @param vmou 虚拟鼠标设备指针；为 NULL 时直接返回
 */
void vmm_vmouse_reset(struct vmm_vmouse *vmou);

/**
 * @brief 获取虚拟鼠标的绝对 X 坐标
 *
 * @param vmou 虚拟鼠标设备指针
 * @return abs_x 字段值；vmou 为 NULL 时返回 0
 */
int vmm_vmouse_absolute_x(struct vmm_vmouse *vmou);

/**
 * @brief 获取虚拟鼠标的绝对 Y 坐标
 *
 * @param vmou 虚拟鼠标设备指针
 * @return abs_y 字段值；vmou 为 NULL 时返回 0
 */
int vmm_vmouse_absolute_y(struct vmm_vmouse *vmou);

/**
 * @brief 获取虚拟鼠标的绝对 Z 坐标
 *
 * @param vmou 虚拟鼠标设备指针
 * @return abs_z 字段值；vmou 为 NULL 时返回 0
 */
int vmm_vmouse_absolute_z(struct vmm_vmouse *vmou);

/**
 * @brief 检查虚拟鼠标是否为绝对坐标模式
 *
 * @param vmou 虚拟鼠标设备指针
 * @return absolute 字段值；vmou 为 NULL 时返回 TRUE（按绝对模式处理）
 */
bool vmm_vmouse_is_absolute(struct vmm_vmouse *vmou);

/**
 * @brief 设置虚拟鼠标的图形宽度
 *
 * @param vmou 虚拟鼠标设备指针；为 NULL 时忽略
 * @param width 图形宽度（像素）
 */
void vmm_vmouse_set_graphics_width(struct vmm_vmouse *vmou, uint32_t width);

/**
 * @brief 获取虚拟鼠标的图形宽度
 *
 * @param vmou 虚拟鼠标设备指针
 * @return 图形宽度（像素）；vmou 为 NULL 时返回 0
 */
uint32_t vmm_vmouse_get_graphics_width(struct vmm_vmouse *vmou);

/**
 * @brief 设置虚拟鼠标的图形高度
 *
 * @param vmou 虚拟鼠标设备指针；为 NULL 时忽略
 * @param height 图形高度（像素）
 */
void vmm_vmouse_set_graphics_height(struct vmm_vmouse *vmou, uint32_t height);

/**
 * @brief 获取虚拟鼠标的图形高度
 *
 * @param vmou 虚拟鼠标设备指针
 * @return 图形高度（像素）；vmou 为 NULL 时返回 0
 */
uint32_t vmm_vmouse_get_graphics_height(struct vmm_vmouse *vmou);

/**
 * @brief 设置虚拟鼠标的图形旋转角度
 *
 * 仅接受 0、90、180、270 四个值，其它值及 vmou 为 NULL 时忽略。
 *
 * @param vmou 虚拟鼠标设备指针
 * @param rotation 旋转角度（度）
 */
void vmm_vmouse_set_graphics_rotation(struct vmm_vmouse *vmou, uint32_t rotation);

/**
 * @brief 获取虚拟鼠标的图形旋转角度
 *
 * @param vmou 虚拟鼠标设备指针
 * @return 旋转角度（度）；vmou 为 NULL 时返回 0
 */
uint32_t vmm_vmouse_get_graphics_rotation(struct vmm_vmouse *vmou);

/**
 * @brief 按名称查找虚拟鼠标
 *
 * @param name 鼠标名称
 * @return 成功返回虚拟鼠标指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_vmouse *vmm_vmouse_find(const char *name);

/**
 * @brief 遍历虚拟鼠标
 *
 * 从 start 开始（含 start）依次调用 fn，回调返回非 0 时提前结束遍历。
 * 回调在持有全局鼠标链表互斥锁期间调用，不得再调用会获取该锁的接口。
 *
 * @param start 遍历起始鼠标，NULL 表示从链表头开始
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为鼠标与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL
 *         返回 VMM_ERR_INVALID
 */
int vmm_vmouse_iterate(struct vmm_vmouse *start, void *data, int (*fn)(struct vmm_vmouse *vmou, void *data));

/**
 * @brief 获取虚拟鼠标的数量
 *
 * @return 全局鼠标链表中的鼠标数量
 */
uint32_t vmm_vmouse_count(void);

#endif /* __VMM_VINPUT_H_ */
