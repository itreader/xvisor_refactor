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
 * @file input-mt.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Input Multitouch Library
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/input-mt.c
 *
 * Copyright (c) 2008-2010 Henrik Rydberg
 *
 * The original code is licensed under the GPL.
 */

#include <drv/input/mt.h>
#include <libs/bitops.h>
#include <libs/mathlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define TRKID_SGN ((TRKID_MAX + 1) >> 1)

/**
 * @brief 把一个 MT 轴的量程信息复制到对应的单点轴
 *
 * @details 仅当 dev->absinfo 存在且 src 已在 dev->absbit 中登记时才动作：把
 *          absinfo[src] 整份复制到 absinfo[dst]，并在 absbit 中置位 dst，使
 *          上层可继续用 ABS_X/ABS_Y/ABS_PRESSURE 做单点兼容上报。不复制时
 *          目标轴保持原状。
 *
 * @param[in,out] dev 输入设备
 * @param[in] dst 目标轴码（如 ABS_X）
 * @param[in] src 源轴码（如 ABS_MT_POSITION_X）
 */

static void copy_abs(input_device_t *dev, uint32_t dst, uint32_t src)
{
    if (dev->absinfo && test_bit(src, dev->absbit)) {
        dev->absinfo[dst] = dev->absinfo[src];
        dev->absbit[BIT_WORD(dst)] |= BIT_MASK(dst);
    }
}

/**
 * @brief 为输入设备初始化多点触控槽位与能力位
 *
 * @details num_slots 为 0 时直接返回 0（表示不使用 MT）。若 dev->mt 已存在，
 *          只在槽数相同的情况下返回 0，槽数不同返回 VMM_ERR_INVALID，即允许
 *          重复调用但不容许改变槽数。首次初始化时分配 input_mt 与槽数组，登记
 *          ABS_MT_SLOT（0～num_slots-1）与 ABS_MT_TRACKING_ID（0～TRKID_MAX）
 *          两个轴，并按 flags 配置能力：
 *          - INPUT_MT_POINTER 或 INPUT_MT_DIRECT：打开 EV_KEY 与 BTN_TOUCH，
 *            并用 copy_abs 把 MT 位置/压力轴的量程复制到 ABS_X、ABS_Y、
 *            ABS_PRESSURE；
 *          - INPUT_MT_POINTER：按槽数打开 BTN_TOOL_FINGER/DOUBLETAP，并在
 *            槽数不少于 3/4/5 时追加 TRIPLETAP/QUADTAP/QUINTTAP，同时置
 *            INPUT_PROPERTIES_POINTER；
 *          - INPUT_MT_DIRECT：置 INPUT_PROPERTIES_DIRECT；
 *          - INPUT_MT_TRACK：额外分配 num_slots 平方的代价矩阵供内核跟踪。
 *          最后把所有槽的 ABS_MT_TRACKING_ID 置 -1（空闲），并把 mt 挂到
 *          dev->mt。任一次内存分配失败都返回 VMM_ERR_NOMEM。
 *
 * @param[in,out] dev 输入设备
 * @param[in] num_slots 触控槽数量
 * @param[in] flags INPUT_MT_* 标志组合
 *
 * @return 0 成功；VMM_ERR_INVALID 表示已初始化且槽数不一致；
 *         VMM_ERR_NOMEM 表示内存不足
 */

int input_mt_init_slots(input_device_t *dev, uint32_t num_slots, uint32_t flags)
{
    struct input_mt *mt = dev->mt;
    int              i;

    if (!num_slots) {
        return 0;
    }

    if (mt) {
        return mt->num_slots != num_slots ? VMM_ERR_INVALID : 0;
    }

    mt = vmm_zalloc(sizeof(*mt) + num_slots * sizeof(*mt->slots));

    if (!mt) {
        goto err_mem;
    }

    mt->num_slots = num_slots;
    mt->flags     = flags;
    input_set_abs_params(dev, ABS_MT_SLOT, 0, num_slots - 1, 0, 0);
    input_set_abs_params(dev, ABS_MT_TRACKING_ID, 0, TRKID_MAX, 0, 0);

    if (flags & (INPUT_MT_POINTER | INPUT_MT_DIRECT)) {
        __set_bit(EV_KEY, dev->evbit);
        __set_bit(BTN_TOUCH, dev->keybit);

        copy_abs(dev, ABS_X, ABS_MT_POSITION_X);
        copy_abs(dev, ABS_Y, ABS_MT_POSITION_Y);
        copy_abs(dev, ABS_PRESSURE, ABS_MT_PRESSURE);
    }

    if (flags & INPUT_MT_POINTER) {
        __set_bit(BTN_TOOL_FINGER, dev->keybit);
        __set_bit(BTN_TOOL_DOUBLETAP, dev->keybit);

        if (num_slots >= 3) {
            __set_bit(BTN_TOOL_TRIPLETAP, dev->keybit);
        }

        if (num_slots >= 4) {
            __set_bit(BTN_TOOL_QUADTAP, dev->keybit);
        }

        if (num_slots >= 5) {
            __set_bit(BTN_TOOL_QUINTTAP, dev->keybit);
        }

        __set_bit(INPUT_PROPERTIES_POINTER, dev->propbit);
    }

    if (flags & INPUT_MT_DIRECT) {
        __set_bit(INPUT_PROPERTIES_DIRECT, dev->propbit);
    }

    if (flags & INPUT_MT_TRACK) {
        uint32_t n2 = num_slots * num_slots;
        mt->red     = vmm_zalloc(n2 * sizeof(*mt->red));

        if (!mt->red) {
            goto err_mem;
        }
    }

    /* Mark slots as 'unused' */
    for (i = 0; i < num_slots; i++) {
        input_mt_set_value(&mt->slots[i], ABS_MT_TRACKING_ID, -1);
    }

    dev->mt = mt;
    return 0;
err_mem:
    vmm_free(mt);
    return VMM_ERR_NOMEM;
}

VMM_ERR_XPORT_SYMBOL(input_mt_init_slots);

/**
 * @brief 释放输入设备的多点触控槽位资源
 *
 * @details 若 dev->mt 非空，先释放其跟踪代价矩阵 red 再释放 mt 本身，最后把
 *          dev->mt 置空；重复调用是安全的（空指针检查）。已登记到 absbit/
 *          keybit/propbit 的能力位不会被撤销。
 *
 * @param[in,out] dev 输入设备
 */

void input_mt_destroy_slots(input_device_t *dev)
{
    if (dev->mt) {
        vmm_free(dev->mt->red);
        vmm_free(dev->mt);
    }

    dev->mt = NULL;
}

VMM_ERR_XPORT_SYMBOL(input_mt_destroy_slots);

/**
 * @brief 上报当前槽位的触点状态（按下/抬起与工具类型）
 *
 * @details 未初始化 MT 时直接返回。先把 mt->slots[mt->slot] 的 frame 记为当前
 *          帧号，表示本帧该槽有更新。active 为假时只上报 ABS_MT_TRACKING_ID=-1
 *          并返回，标记触点离开。active 为真时读取该槽已有跟踪 ID：若 ID 为负
 *          （原本空闲）或工具类型与期望不同，则通过 input_mt_new_trkid 分配新
 *          ID，然后依次上报 ABS_MT_TRACKING_ID 与 ABS_MT_TOOL_TYPE。
 *
 * @param[in,out] dev 输入设备
 * @param[in] tool_type 触点工具类型（如 MT_TOOL_FINGER）
 * @param[in] active true 表示触点按下，false 表示抬起
 *
 * @note 工具类型总是被上报，是否真正输出由输入核心按 absbit 过滤。
 */

void input_mt_report_slot_state(input_device_t *dev, uint32_t tool_type, bool active)
{
    struct input_mt      *mt = dev->mt;
    struct input_mt_slot *slot;
    int                   id;

    if (!mt) {
        return;
    }

    slot        = &mt->slots[mt->slot];
    slot->frame = mt->frame;

    if (!active) {
        input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, -1);
        return;
    }

    id = input_mt_get_value(slot, ABS_MT_TRACKING_ID);

    if (id < 0 || input_mt_get_value(slot, ABS_MT_TOOL_TYPE) != tool_type) {
        id = input_mt_new_trkid(mt);
    }

    input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, id);
    input_event(dev, EV_ABS, ABS_MT_TOOL_TYPE, tool_type);
}

VMM_ERR_XPORT_SYMBOL(input_mt_report_slot_state);

/**
 * @brief 按触点数量上报五指工具按键
 *
 * @details 对 BTN_TOOL_FINGER、BTN_TOOL_DOUBLETAP、BTN_TOOL_TRIPLETAP、
 *          BTN_TOOL_QUADTAP、BTN_TOOL_QUINTTAP 依次上报 count 是否分别等于
 *          1～5 的布尔值，即同一时刻只有一个工具键为按下态；count 为 0 或大于
 *          5 时五个键全为抬起。
 *
 * @param[in,out] dev 输入设备
 * @param[in] count 当前活动触点数量
 */

void input_mt_report_finger_count(input_device_t *dev, int count)
{
    input_event(dev, EV_KEY, BTN_TOOL_FINGER, count == 1);
    input_event(dev, EV_KEY, BTN_TOOL_DOUBLETAP, count == 2);
    input_event(dev, EV_KEY, BTN_TOOL_TRIPLETAP, count == 3);
    input_event(dev, EV_KEY, BTN_TOOL_QUADTAP, count == 4);
    input_event(dev, EV_KEY, BTN_TOOL_QUINTTAP, count == 5);
}

VMM_ERR_XPORT_SYMBOL(input_mt_report_finger_count);

/**
 * @brief 用最早的触点做传统单点指针（BTN_TOUCH/ABS_X/ABS_Y/ABS_PRESSURE）模拟
 *
 * @details 未初始化 MT 时直接返回。遍历全部槽统计活动触点数量 count，并以
 *          mt->trkid 为基准、借助 TRKID_SGN 半程回绕比较挑出跟踪 ID "最早" 的
 *          活动槽 oldest（ID 之差落在半程之外即视为更新）。随后上报
 *          BTN_TOUCH=count>0；use_count 为真时再调用 input_mt_report_finger_count
 *          上报手指数。若存在 oldest，则把其 ABS_MT_POSITION_X/Y 复制为
 *          ABS_X/ABS_Y，设备支持 ABS_MT_PRESSURE 时同步 ABS_PRESSURE；否则在
 *          支持压力轴时把 ABS_PRESSURE 归零。
 *
 * @param[in,out] dev 输入设备
 * @param[in] use_count 是否同时用工具键模拟手指数
 */

void input_mt_report_pointer_emulation(input_device_t *dev, bool use_count)
{
    struct input_mt      *mt = dev->mt;
    struct input_mt_slot *oldest;
    int                   oldid, count, i;

    if (!mt) {
        return;
    }

    oldest = 0;
    oldid  = mt->trkid;
    count  = 0;

    for (i = 0; i < mt->num_slots; ++i) {
        struct input_mt_slot *ps = &mt->slots[i];
        int                   id = input_mt_get_value(ps, ABS_MT_TRACKING_ID);

        if (id < 0) {
            continue;
        }

        if ((id - oldid) & TRKID_SGN) {
            oldest = ps;
            oldid  = id;
        }

        count++;
    }

    input_event(dev, EV_KEY, BTN_TOUCH, count > 0);

    if (use_count) {
        input_mt_report_finger_count(dev, count);
    }

    if (oldest) {
        int x = input_mt_get_value(oldest, ABS_MT_POSITION_X);
        int y = input_mt_get_value(oldest, ABS_MT_POSITION_Y);

        input_event(dev, EV_ABS, ABS_X, x);
        input_event(dev, EV_ABS, ABS_Y, y);

        if (test_bit(ABS_MT_PRESSURE, dev->absbit)) {
            int p = input_mt_get_value(oldest, ABS_MT_PRESSURE);
            input_event(dev, EV_ABS, ABS_PRESSURE, p);
        }
    } else {
        if (test_bit(ABS_MT_PRESSURE, dev->absbit)) {
            input_event(dev, EV_ABS, ABS_PRESSURE, 0);
        }
    }
}

VMM_ERR_XPORT_SYMBOL(input_mt_report_pointer_emulation);

/**
 * @brief 结束一个 MT 帧：清理本帧未更新的槽并做指针模拟
 *
 * @details 未初始化 MT 时直接返回。若 flags 含 INPUT_MT_DROP_UNUSED，则遍历
 *          所有槽，把 frame 不等于当前帧号（本帧未被 report_slot_state 触碰）
 *          的槽切为当前槽并上报 ABS_MT_TRACKING_ID=-1，相当于自动抬指。随后
 *          按 flags 是否含 INPUT_MT_POINTER 决定是否带手指数调用
 *          input_mt_report_pointer_emulation，最后把 mt->frame 自增进入下一帧。
 *
 * @param[in,out] dev 输入设备
 */

void input_mt_sync_frame(input_device_t *dev)
{
    struct input_mt      *mt = dev->mt;
    struct input_mt_slot *s;

    if (!mt) {
        return;
    }

    if (mt->flags & INPUT_MT_DROP_UNUSED) {
        for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
            if (s->frame == mt->frame) {
                continue;
            }

            input_mt_slot(dev, s - mt->slots);
            input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, -1);
        }
    }

    input_mt_report_pointer_emulation(dev, (mt->flags & INPUT_MT_POINTER));

    mt->frame++;
}

VMM_ERR_XPORT_SYMBOL(input_mt_sync_frame);

/**
 * @brief 对代价矩阵的一行或一列做一次对偶归约
 *
 * @details 在 [begin, end) 内以 step 为步长找出最小值 f 与次小值 s（只有一个
 *          元素时 s 取 f+1），取二者中值 c=(f+s+1)/2。c 为 0、或 c 为正而 eq
 *          为假时不做任何修改并返回 0；s 为负时把 c 加倍；然后把区间内所有
 *          元素统一减去 c。返回非 0 表示本次调整后该方向仍未收敛、需要再迭代，
 *          返回 0 表示本方向已稳定。
 *
 * @param[in,out] begin 区间首元素
 * @param[in] step 元素步长（按行或按列遍历）
 * @param[in] end 区间尾后位置
 * @param[in] eq 是否允许正值中值参与归约
 *
 * @return 非 0 表示仍需继续迭代，0 表示本次未产生需要继续调整的变化
 */

static int adjust_dual(int *begin, int step, int *end, int eq)
{
    int f, *p, s, c;

    if (begin == end) {
        return 0;
    }

    f = *begin;
    p = begin + step;
    s = p == end ? f + 1 : *p;

    for (; p != end; p += step) {
        if (*p < f) {
            s = f, f = *p;
        } else if (*p < s) {
            s = *p;
        }
    }

    c = (f + s + 1) / 2;

    if (c == 0 || (c > 0 && !eq)) {
        return 0;
    }

    if (s < 0) {
        c *= 2;
    }

    for (p = begin; p != end; p += step) {
        *p -= c;
    }

    return (c < s && s <= 0) || (f >= 0 && f < c);
}

/**
 * @brief 迭代归约代价矩阵，使最优分配对应的代价元素变为负数
 *
 * @details 最多迭代 nrc 轮：每轮先对第一维的每个起点调用 adjust_dual（步长
 *          nr、终点 w+i+nrc、eq 取 nr<=nc），再对第二维的每个起点调用
 *          adjust_dual（步长 1、终点 w+i+nr、eq 取 nc<=nr），并累加两次调整的
 *          返回值；累加和为 0 说明矩阵已收敛，提前结束。归约完成后，
 *          input_mt_set_slots 只需挑选负代价元素即可得到最优槽位分配。
 *
 * @param[in,out] w 代价矩阵，由 input_mt_set_matrix 按行优先填充
 * @param[in] nr 第一维大小（调用处为 num_pos），同时作为行内步长
 * @param[in] nc 第二维大小（调用处为活动槽数）
 * @param[in] nrc 元素总数 nr*nc，同时作为最大迭代轮数
 */

static void find_reduced_matrix(int *w, int nr, int nc, int nrc)
{
    int i, k, sum;

    for (k = 0; k < nrc; k++) {
        for (i = 0; i < nr; i++) {
            adjust_dual(w + i, nr, w + i + nrc, nr <= nc);
        }

        sum = 0;

        for (i = 0; i < nrc; i += nr) {
            sum += adjust_dual(w + i, 1, w + i + nr, nc <= nr);
        }

        if (!sum) {
            break;
        }
    }
}

/**
 * @brief 按活动槽与目标位置的距离平方填充代价矩阵
 *
 * @details 依次取每个活动槽的 ABS_MT_POSITION_X/Y，与 pos 中每个位置计算
 *          dx*dx+dy*dy 并按行优先顺序写入 mt->red，同时用 w 指针推进。非活动
 *          槽不占行，因此矩阵行数等于活动槽数、列数等于 num_pos。
 *
 * @param[in] mt 多点触控状态，red 为输出矩阵
 * @param[in] pos 目标位置数组
 * @param[in] num_pos 位置个数
 *
 * @return 实际写入的元素个数（活动槽数 × num_pos）
 */

static int input_mt_set_matrix(struct input_mt *mt, const struct input_mt_pos *pos, int num_pos)
{
    const struct input_mt_pos *p;
    struct input_mt_slot      *s;
    int                       *w = mt->red;
    int                        x, y;

    for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
        if (!input_mt_is_active(s)) {
            continue;
        }

        x = input_mt_get_value(s, ABS_MT_POSITION_X);
        y = input_mt_get_value(s, ABS_MT_POSITION_Y);

        for (p = pos; p != pos + num_pos; p++) {
            int dx = x - p->x, dy = y - p->y;
            *w++ = dx * dx + dy * dy;
        }
    }

    return w - mt->red;
}

/**
 * @brief 依据已归约的代价矩阵给出每个位置对应的槽号
 *
 * @details 先把 slots 的 num_pos 项全部置 -1。然后按与 input_mt_set_matrix 相同
 *          的顺序遍历活动槽与位置：代价元素为负表示该槽是该位置的最优匹配，
 *          于是把槽号写入对应位置（后面的匹配可以覆盖前面的）。最后再遍历
 *          一次空闲槽，把仍未匹配（值为 -1）的位置依次分配给空闲槽，保证
 *          新触点也能落到槽位上。
 *
 * @param[in] mt 多点触控状态
 * @param[out] slots 长度为 num_pos 的槽号输出数组
 * @param[in] num_pos 位置个数
 */

static void input_mt_set_slots(struct input_mt *mt, int *slots, int num_pos)
{
    struct input_mt_slot *s;
    int                  *w = mt->red, *p;

    for (p = slots; p != slots + num_pos; p++) {
        *p = -1;
    }

    for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
        if (!input_mt_is_active(s)) {
            continue;
        }

        for (p = slots; p != slots + num_pos; p++) {
            if (*w++ < 0) {
                *p = s - mt->slots;
            }
        }
    }

    for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
        if (input_mt_is_active(s)) {
            continue;
        }

        for (p = slots; p != slots + num_pos; p++) {
            if (*p < 0) {
                *p = s - mt->slots;
                break;
            }
        }
    }
}

/**
 * @brief 为新一帧的触点位置分配最优槽位
 *
 * @details 要求设备已初始化 MT 且启用了 INPUT_MT_TRACK（red 非空），否则返回
 *          VMM_ERR_NXIO；num_pos 超过槽数返回 VMM_ERR_INVALID；num_pos 小于 1
 *          时不做事直接返回 0。正常路径先建立距离平方代价矩阵，再迭代归约，
 *          最后据负代价元素填充 slots。
 *
 * @param[in] dev 输入设备
 * @param[out] slots 长度为 num_pos 的槽号输出数组
 * @param[in] pos 本帧各触点的位置
 * @param[in] num_pos 位置个数，须在 0～槽数之间
 *
 * @return 0 成功；VMM_ERR_NXIO 表示未启用内核跟踪；VMM_ERR_INVALID 表示位置
 *         数超过槽数
 */

int input_mt_assign_slots(input_device_t *dev, int *slots, const struct input_mt_pos *pos, int num_pos)
{
    struct input_mt *mt = dev->mt;
    int              nrc;

    if (!mt || !mt->red) {
        return VMM_ERR_NXIO;
    }

    if (num_pos > mt->num_slots) {
        return VMM_ERR_INVALID;
    }

    if (num_pos < 1) {
        return 0;
    }

    nrc = input_mt_set_matrix(mt, pos, num_pos);
    find_reduced_matrix(mt->red, num_pos, sdiv32(nrc, num_pos), nrc);
    input_mt_set_slots(mt, slots, num_pos);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(input_mt_assign_slots);

/**
 * @brief 按驱动自定义 key 查找或分配触点槽
 *
 * @details 未初始化 MT 时返回 -1。先在所有活动槽中查找 key 相同的槽并返回其
 *          序号；未找到则取第一个空闲槽，写入 key 后返回其序号；若所有槽都被
 *          占用则返回 -1。未活动槽的 key 不会被查找命中。
 *
 * @param[in,out] dev 输入设备
 * @param[in] key 驱动自定义的触点标识
 *
 * @return 命中的槽号；无可用槽时返回 -1
 */

int input_mt_get_slot_by_key(input_device_t *dev, int key)
{
    struct input_mt      *mt = dev->mt;
    struct input_mt_slot *s;

    if (!mt) {
        return -1;
    }

    for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
        if (input_mt_is_active(s) && s->key == key) {
            return s - mt->slots;
        }
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (s = mt->slots; s != mt->slots + mt->num_slots; s++) {
        if (!input_mt_is_active(s)) {
            s->key = key;
            return s - mt->slots;
        }
    }

    return -1;
}

VMM_ERR_XPORT_SYMBOL(input_mt_get_slot_by_key);
