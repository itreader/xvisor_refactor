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
 * @file vmm_keymaps.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 键盘映射接口定义
 *
 * @details 提供键盘布局解析、keysym 到中间扫描码转换，以及虚拟键
 *          名称、编号和扫描码之间的相互查询。
 *
 * The header has been largely adapted from QEMU sources:
 * ui/keymaps.h
 *
 * QEMU keysym to keycode conversion using rdesktop keymaps
 *
 * Copyright (c) 2004 Johannes Schindelin
 *
 * The original source is licensed under GPL.
 */

/*
 * VNC 服务器、GUI 渲染等守护进程使用 vmm_keymaps API 把按键事件
 * （keysym）转换为中间扫描码（keycode），再通过 vmm_virtual_input API
 * 把中间扫描码传给客户机模拟键盘设备，最终使客户机操作系统收到
 * 虚拟按键事件。
 *
 * 上述流程如下图所示：
 *
 * -------------             ----------------            --------------
 * |  Daemon   |   Using     |              |   Using    |    Guest   |
 * | Key Press |============>| Intermediate |===========>|  Key Press |
 * |   Event   | vmm_keymaps |   Scancode   |            |    Event   |
 * -------------             ----------------            --------------
 *                            vmm_virtual_input
 *
 * 中间扫描码（keycode）的格式如下：
 *
 *  ---------------------------------------------
 *  | Bits[11:8] |  Bit[7]   |    Bits[6:0]      |
 *  | Modifiers  |  Status   |    KeyCode        |
 *  ---------------------------------------------
 *
 *  KeyCode   = 按键位置/编号
 *  Status    = 按键状态：Up (=1) 或 Down (=0)
 *  Modifiers = SHIFT、CTRL、ALT、ALTGR 修饰键状态
 *
 * 注意：Bit[7] 与 SCANCODE_GREY 共用同一位。布局表产生的键码用该位
 * 标记需要 0xE0 前缀的扩展键；注入释放事件时则用 SCANCODE_UP 将
 * 该位置 1。
 */

#ifndef __VMM_KEYMAPS_H_
#define __VMM_KEYMAPS_H_

#include <vmm_types.h>

/**
 * @brief 键名到 keysym 的映射条目
 *
 * @details 以数组形式提供查询表，数组最后一项的 name 必须为 NULL。
 */
struct vmm_name2keysym {
    const char *name;   /**< 键名（通常为 X11 keysym 名称） */
    int         keysym; /**< 对应的 X11 keysym 数值 */
};

/**
 * @brief 整数闭区间链表节点
 *
 * @details 用于表示一组不连续的区间；vmm_keymap_layout 使用两个这样的
 *          链表分别记录小键盘键码范围，以及受 NumLock 影响的小键盘按键
 *          的 keysym 范围。
 */
struct vmm_key_range {
    int                   start; /**< 区间起始值（含） */
    int                   end;   /**< 区间结束值（含） */
    struct vmm_key_range *next;  /**< 下一个区间节点，NULL 表示链表结束 */
};

/** @brief keysym2keycode 直接索引表的大小；小于该值的 keysym 直接查表 */
#define VMM_MAX_NORMAL_KEYCODE 512
/** @brief keysym2keycode_extra 数组的最大条目数，用于 keysym >= 512 的映射 */
#define VMM_MAX_EXTRA_COUNT    256

/**
 * @brief 键盘映射布局
 *
 * @details 保存某个语言的 keysym 到中间扫描码映射，以及解析布局文件
 *          时识别出的小键盘键码范围和受 NumLock 影响按键的 keysym 范围。
 */
struct vmm_keymap_layout {
    uint16_t keysym2keycode[VMM_MAX_NORMAL_KEYCODE]; /**< 直接索引表：下标为 keysym，值为中间扫描码，0 表示未映射 */

    /**
     * @brief 大于等于 VMM_MAX_NORMAL_KEYCODE 的 keysym 映射条目
     */
    struct {
        int      keysym;  /**< keysym 数值 */
        uint16_t keycode; /**< 对应的中间扫描码 */
    } keysym2keycode_extra[VMM_MAX_EXTRA_COUNT]; /**< 额外映射项，前 extra_count 项有效 */

    int                   extra_count;   /**< keysym2keycode_extra 中有效条目数 */
    struct vmm_key_range *keypad_range;  /**< 小键盘键码区间链表 */
    struct vmm_key_range *numlock_range; /**< 受 NumLock 影响的小键盘按键的 keysym 区间链表 */
};

/** @name 中间扫描码位定义
 * @{
 */
/* 不含修饰位的扫描码 */
#define SCANCODE_KEYMASK     0xff  /**< 低 8 位掩码，包含键码与 grey/释放位 */
/* 不含 grey 位和释放位的扫描码 */
#define SCANCODE_KEYCODEMASK 0x7f  /**< 键码掩码，去掉 grey/释放位 */

/* “grey” 键通常需要 0xe0 前缀 */
#define SCANCODE_GREY        0x80  /**< 扩展（grey）键标志，注入前需发送 SCANCODE_EMUL0 前缀 */
#define SCANCODE_EMUL0       0xE0  /**< 扩展键前缀；键盘注入时作为独立事件先于带 SCANCODE_GREY 的键发送 */
/* 释放标志 */
#define SCANCODE_UP          0x80  /**< 按键释放标志，与 SCANCODE_GREY 共用 bit 7 */

/* 未通过其他途径识别时使用的附加修饰位 */
#define SCANCODE_SHIFT       0x100 /**< 修饰位：SHIFT */
#define SCANCODE_CTRL        0x200 /**< 修饰位：CTRL */
#define SCANCODE_ALT         0x400 /**< 修饰位：ALT */
#define SCANCODE_ALTGR       0x800 /**< 修饰位：ALTGR */
/** @} */

/**
 * @brief 解析并分配键盘映射布局
 *
 * @details 根据 lang 选择按键映射文件并逐行解析 keysym 与键码的对应
 *          关系，文件中的 include 指令会被递归解析。table 是名称到
 *          keysym 的查询表，以 name 为 NULL 的条目结束。
 *
 * @param table 键名到 keysym 的映射表（以 NULL 名称结尾）
 * @param lang 键盘布局语言标识，用于选择映射文件
 * @return 成功返回新分配的布局指针；映射文件不存在或内存分配失败
 *         返回 NULL
 */
struct vmm_keymap_layout *vmm_keymap_alloc_layout(const struct vmm_name2keysym *table, const char *lang);
/**
 * @brief 释放键盘映射布局
 *
 * @details 依次释放 keypad_range、numlock_range 链表以及布局本身。
 *
 * @param layout 由 vmm_keymap_alloc_layout() 返回的布局指针，不能为 NULL
 */
void                      vmm_keymap_free_layout(struct vmm_keymap_layout *layout);
/**
 * @brief 将 keysym 转换为中间扫描码
 *
 * @details keysym 小于 VMM_MAX_NORMAL_KEYCODE 时直接查表，表中值为 0
 *          时打印警告；否则在 keysym2keycode_extra 中线性查找，此时若
 *          定义了 XK_ISO_Left_Tab，则先将其等价为 XK_Tab 再查找。
 *
 * @param layout 键盘映射布局指针，不能为 NULL
 * @param keysym 待转换的 keysym 数值
 * @return 成功返回中间扫描码（可能带修饰位和 grey 位）；未找到返回 0
 */
int                       vmm_keysym2scancode(struct vmm_keymap_layout *layout, int keysym);
/**
 * @brief 判断扫描码是否属于小键盘区域
 *
 * @details 遍历 keypad_range 链表，检查 keycode 是否落在任一闭区间内。
 *
 * @param layout 键盘映射布局指针，不能为 NULL
 * @param keycode 中间扫描码
 * @return 属于小键盘返回 TRUE，否则返回 FALSE
 */
bool                      vmm_keycode_is_keypad(struct vmm_keymap_layout *layout, int keycode);
/**
 * @brief 判断 keysym 是否为受 NumLock 影响的小键盘按键
 *
 * @details 遍历 numlock_range 链表，检查 keysym 是否落在任一闭区间内。
 *          该链表中的 keysym 来自布局文件里带 numlock 标记的小键盘按键。
 *
 * @param layout 键盘映射布局指针，不能为 NULL
 * @param keysym keysym 数值
 * @return 是受 NumLock 影响的小键盘按键返回 TRUE，否则返回 FALSE
 */
bool                      vmm_keysym_is_numlock(struct vmm_keymap_layout *layout, int keysym);

/* 虚拟键 */
/**
 * @brief 虚拟键编号
 *
 * @details 枚举值同时用作名称表 vmm_vkey_lookup 和扫描码表
 *          vmm_vkey_defs 的下标。STOP（106）至 COMPOSE（120）在
 *          vmm_vkey_defs 中没有赋值，vmm_vkey2vkeycode() 对这些键
 *          返回 0。
 */
enum vmm_vkey {
    VMM_VKEY_SHIFT         = 0,   /**< 左 Shift */
    VMM_VKEY_SHIFT_R       = 1,   /**< 右 Shift */
    VMM_VKEY_ALT           = 2,   /**< 左 Alt */
    VMM_VKEY_ALT_R         = 3,   /**< 右 Alt */
    VMM_VKEY_ALTGR         = 4,   /**< 左 AltGr */
    VMM_VKEY_ALTGR_R       = 5,   /**< 右 AltGr */
    VMM_VKEY_CTRL          = 6,   /**< 左 Ctrl */
    VMM_VKEY_CTRL_R        = 7,   /**< 右 Ctrl */
    VMM_VKEY_MENU          = 8,   /**< 菜单键 */
    VMM_VKEY_ESC           = 9,   /**< Esc 键 */
    VMM_VKEY_1             = 10,  /**< 主键盘数字 1 */
    VMM_VKEY_2             = 11,  /**< 主键盘数字 2 */
    VMM_VKEY_3             = 12,  /**< 主键盘数字 3 */
    VMM_VKEY_4             = 13,  /**< 主键盘数字 4 */
    VMM_VKEY_5             = 14,  /**< 主键盘数字 5 */
    VMM_VKEY_6             = 15,  /**< 主键盘数字 6 */
    VMM_VKEY_7             = 16,  /**< 主键盘数字 7 */
    VMM_VKEY_8             = 17,  /**< 主键盘数字 8 */
    VMM_VKEY_9             = 18,  /**< 主键盘数字 9 */
    VMM_VKEY_0             = 19,  /**< 主键盘数字 0 */
    VMM_VKEY_MINUS         = 20,  /**< 减号/下划线键 */
    VMM_VKEY_EQUAL         = 21,  /**< 等号/加号键 */
    VMM_VKEY_BACKSPACE     = 22,  /**< 退格键 */
    VMM_VKEY_TAB           = 23,  /**< 制表键 */
    VMM_VKEY_Q             = 24,  /**< 字母 Q */
    VMM_VKEY_W             = 25,  /**< 字母 W */
    VMM_VKEY_E             = 26,  /**< 字母 E */
    VMM_VKEY_R             = 27,  /**< 字母 R */
    VMM_VKEY_T             = 28,  /**< 字母 T */
    VMM_VKEY_Y             = 29,  /**< 字母 Y */
    VMM_VKEY_U             = 30,  /**< 字母 U */
    VMM_VKEY_I             = 31,  /**< 字母 I */
    VMM_VKEY_O             = 32,  /**< 字母 O */
    VMM_VKEY_P             = 33,  /**< 字母 P */
    VMM_VKEY_BRACKET_LEFT  = 34,  /**< 左方括号/左花括号键 */
    VMM_VKEY_BRACKET_RIGHT = 35,  /**< 右方括号/右花括号键 */
    VMM_VKEY_RET           = 36,  /**< 回车键 */
    VMM_VKEY_A             = 37,  /**< 字母 A */
    VMM_VKEY_S             = 38,  /**< 字母 S */
    VMM_VKEY_D             = 39,  /**< 字母 D */
    VMM_VKEY_F             = 40,  /**< 字母 F */
    VMM_VKEY_G             = 41,  /**< 字母 G */
    VMM_VKEY_H             = 42,  /**< 字母 H */
    VMM_VKEY_J             = 43,  /**< 字母 J */
    VMM_VKEY_K             = 44,  /**< 字母 K */
    VMM_VKEY_L             = 45,  /**< 字母 L */
    VMM_VKEY_SEMICOLON     = 46,  /**< 分号/冒号键 */
    VMM_VKEY_APOSTROPHE    = 47,  /**< 单引号/双引号键 */
    VMM_VKEY_GRAVE_ACCENT  = 48,  /**< 反引号/波浪号键 */
    VMM_VKEY_BACKSLASH     = 49,  /**< 反斜杠/竖线键 */
    VMM_VKEY_Z             = 50,  /**< 字母 Z */
    VMM_VKEY_X             = 51,  /**< 字母 X */
    VMM_VKEY_C             = 52,  /**< 字母 C */
    VMM_VKEY_V             = 53,  /**< 字母 V */
    VMM_VKEY_B             = 54,  /**< 字母 B */
    VMM_VKEY_N             = 55,  /**< 字母 N */
    VMM_VKEY_M             = 56,  /**< 字母 M */
    VMM_VKEY_COMMA         = 57,  /**< 逗号/小于号键 */
    VMM_VKEY_DOT           = 58,  /**< 句点/大于号键 */
    VMM_VKEY_SLASH         = 59,  /**< 斜杠/问号键 */
    VMM_VKEY_ASTERISK      = 60,  /**< 星号键（扫描码 0x37，与 KP_MULTIPLY 相同） */
    VMM_VKEY_SPC           = 61,  /**< 空格键 */
    VMM_VKEY_CAPS_LOCK     = 62,  /**< 大写锁定键 */
    VMM_VKEY_F1            = 63,  /**< 功能键 F1 */
    VMM_VKEY_F2            = 64,  /**< 功能键 F2 */
    VMM_VKEY_F3            = 65,  /**< 功能键 F3 */
    VMM_VKEY_F4            = 66,  /**< 功能键 F4 */
    VMM_VKEY_F5            = 67,  /**< 功能键 F5 */
    VMM_VKEY_F6            = 68,  /**< 功能键 F6 */
    VMM_VKEY_F7            = 69,  /**< 功能键 F7 */
    VMM_VKEY_F8            = 70,  /**< 功能键 F8 */
    VMM_VKEY_F9            = 71,  /**< 功能键 F9 */
    VMM_VKEY_F10           = 72,  /**< 功能键 F10 */
    VMM_VKEY_NUM_LOCK      = 73,  /**< 数字锁定键 */
    VMM_VKEY_SCROLL_LOCK   = 74,  /**< 滚动锁定键 */
    VMM_VKEY_KP_DIVIDE     = 75,  /**< 小键盘除号键 */
    VMM_VKEY_KP_MULTIPLY   = 76,  /**< 小键盘乘号键 */
    VMM_VKEY_KP_SUBTRACT   = 77,  /**< 小键盘减号键 */
    VMM_VKEY_KP_ADD        = 78,  /**< 小键盘加号键 */
    VMM_VKEY_KP_ENTER      = 79,  /**< 小键盘回车键 */
    VMM_VKEY_KP_DECIMAL    = 80,  /**< 小键盘小数点键 */
    VMM_VKEY_SYSRQ         = 81,  /**< Print Screen/SysRq 键 */
    VMM_VKEY_KP_0          = 82,  /**< 小键盘数字 0 */
    VMM_VKEY_KP_1          = 83,  /**< 小键盘数字 1 */
    VMM_VKEY_KP_2          = 84,  /**< 小键盘数字 2 */
    VMM_VKEY_KP_3          = 85,  /**< 小键盘数字 3 */
    VMM_VKEY_KP_4          = 86,  /**< 小键盘数字 4 */
    VMM_VKEY_KP_5          = 87,  /**< 小键盘数字 5 */
    VMM_VKEY_KP_6          = 88,  /**< 小键盘数字 6 */
    VMM_VKEY_KP_7          = 89,  /**< 小键盘数字 7 */
    VMM_VKEY_KP_8          = 90,  /**< 小键盘数字 8 */
    VMM_VKEY_KP_9          = 91,  /**< 小键盘数字 9 */
    VMM_VKEY_LESS          = 92,  /**< 小于号键（ISO 键盘） */
    VMM_VKEY_F11           = 93,  /**< 功能键 F11 */
    VMM_VKEY_F12           = 94,  /**< 功能键 F12 */
    VMM_VKEY_PRINT         = 95,  /**< Print Screen 键 */
    VMM_VKEY_HOME          = 96,  /**< Home 键 */
    VMM_VKEY_PGUP          = 97,  /**< Page Up 键 */
    VMM_VKEY_PGDN          = 98,  /**< Page Down 键 */
    VMM_VKEY_END           = 99,  /**< End 键 */
    VMM_VKEY_LEFT          = 100, /**< 左方向键 */
    VMM_VKEY_UP            = 101, /**< 上方向键 */
    VMM_VKEY_DOWN          = 102, /**< 下方向键 */
    VMM_VKEY_RIGHT         = 103, /**< 右方向键 */
    VMM_VKEY_INSERT        = 104, /**< Insert 键 */
    VMM_VKEY_DELETE        = 105, /**< Delete 键 */
    VMM_VKEY_STOP          = 106, /**< Stop 键（无扫描码映射） */
    VMM_VKEY_AGAIN         = 107, /**< Again 键（无扫描码映射） */
    VMM_VKEY_PROPS         = 108, /**< Props 键（无扫描码映射） */
    VMM_VKEY_UNDO          = 109, /**< Undo 键（无扫描码映射） */
    VMM_VKEY_FRONT         = 110, /**< Front 键（无扫描码映射） */
    VMM_VKEY_COPY          = 111, /**< Copy 键（无扫描码映射） */
    VMM_VKEY_OPEN          = 112, /**< Open 键（无扫描码映射） */
    VMM_VKEY_PASTE         = 113, /**< Paste 键（无扫描码映射） */
    VMM_VKEY_FIND          = 114, /**< Find 键（无扫描码映射） */
    VMM_VKEY_CUT           = 115, /**< Cut 键（无扫描码映射） */
    VMM_VKEY_LF            = 116, /**< Line Feed 键（无扫描码映射） */
    VMM_VKEY_HELP          = 117, /**< Help 键（无扫描码映射） */
    VMM_VKEY_META_L        = 118, /**< 左 Meta 键（无扫描码映射） */
    VMM_VKEY_META_R        = 119, /**< 右 Meta 键（无扫描码映射） */
    VMM_VKEY_COMPOSE       = 120, /**< Compose 键（无扫描码映射） */
    VMM_VKEY_MAX           = 121, /**< 虚拟键数量，同时作为无效键的返回值 */
};

/**
 * @brief 将虚拟键名称转换为虚拟键编号
 *
 * @details 在名称表 vmm_vkey_lookup 中进行区分大小写的精确匹配。
 *
 * @param key 虚拟键名称字符串，不能为 NULL
 * @return 找到返回 VMM_VKEY_* 枚举值（0..VMM_VKEY_MAX-1）；
 *         未找到返回 VMM_VKEY_MAX
 */
int vmm_vkeyname2vkey(const char *key);
/**
 * @brief 将扫描码转换为虚拟键编号
 *
 * @details 从 0 开始扫描 vmm_vkey_defs 表，返回首个扫描码相同的虚拟键。
 *          多个虚拟键可能共用同一扫描码（例如 ASTERISK 与
 *          KP_MULTIPLY），此时返回编号较小的那个。
 *
 * @note 表中未赋值的虚拟键（STOP 至 COMPOSE）对应值为 0，因此查询
 *       vkeycode 为 0 时会命中 VMM_VKEY_STOP 而不是返回 VMM_VKEY_MAX。
 *
 * @param vkeycode 扫描码（不含释放位）
 * @return 找到返回 VMM_VKEY_* 枚举值；未找到返回 VMM_VKEY_MAX
 */
int vmm_vkeycode2vkey(int vkeycode);
/**
 * @brief 将虚拟键编号转换为扫描码
 *
 * @details 仅当 vkey 位于 0..VMM_VKEY_MAX-1 范围内时查表；表中未赋值
 *          的虚拟键（STOP 至 COMPOSE）对应值为 0。
 *
 * @param vkey 虚拟键编号
 * @return 成功返回扫描码（可能带 grey 位）；vkey 越界或无映射返回 0
 */
int vmm_vkey2vkeycode(int vkey);

#endif /* __VMM_KEYMAPS_H_ */
