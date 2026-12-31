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
 * @file vmm_cpumask.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 掩码管理接口
 *
 * @details 基于位图提供 CPU 集合的表示与操作，包括常量 CPU 掩码、
 *          系统级 possible/present/online/active 掩码、CPU 遍历宏、
 *          CPU 选择宏以及掩码集合运算函数。
 *
 * 本头文件主要改编自：
 * linux-xxx/include/linux/cpumask.h
 *
 * 原始代码采用 GPL 许可证。
 */

#ifndef __VMM_CPUMASK_H__
#define __VMM_CPUMASK_H__

#include <vmm_types.h>
#include <libs/bitmap.h>

/**
 * @brief CPU 掩码
 *
 * 使用 CONFIG_CPU_COUNT 位的位图表示一组 CPU，第 n 位对应 CPU n。
 */
struct vmm_cpumask {
    DECLARE_BITMAP(bits, CONFIG_CPU_COUNT); /**< CPU 位图，第 n 位对应 CPU n */
};

typedef struct vmm_cpumask vmm_cpumask_t;

/* CONFIG_CPU_COUNT 可能很大，使用运行时上限更高效；并且并非所有位都已分配。 */
extern int vmm_cpu_count;

/**
 * @brief 获取 CPU 掩码的位图数组
 *
 * @param maskp CPU 掩码指针
 * @return 指向内部位图数组的指针
 *
 * 只有前 vmm_cpu_count 位是有效的；以宏实现可保持 const 正确性。
 */
#define vmm_cpumask_bits(maskp) ((maskp)->bits)

/**
 * @brief 将位图数组转换为 vmm_cpumask_t 指针
 *
 * @param bitmap 位图数组
 * @return 指向同一内存的 CPU 掩码指针
 *
 * 通过 __check_is_bitmap() 在编译期检查参数类型，可用于常量初始化。
 */
#define to_cpumask(bitmap)      ((vmm_cpumask_t *)(1 ? (bitmap) : (void *)sizeof(__check_is_bitmap(bitmap))))

/**
 * @brief 编译期类型检查辅助函数，仅供 to_cpumask 宏使用
 *
 * @param bitmap 位图数组
 * @return 恒返回 1
 */
static inline int __check_is_bitmap(const uint64_t *bitmap)
{
    return 1;
}

/*
 * “仅单比特置位”常量 CPU 掩码的特殊数据结构。
 *
 * 预先为每个可能的位位置生成掩码，并在左右两侧留出足够的填充，
 * 然后返回经过适当偏移的常量指针。
 */
extern const uint64_t cpu_bit_bitmap[BITS_PER_LONG + 1][BITS_TO_LONGS(CONFIG_CPU_COUNT)];

/**
 * @brief 获取仅包含指定 CPU 的常量 CPU 掩码
 *
 * 从 cpu_bit_bitmap 中取出一行，并按 cpu 所属的字位置进行偏移，
 * 从而得到仅该 CPU 位被置位的常量掩码。
 *
 * @param cpu CPU 编号，必须小于 CONFIG_CPU_COUNT
 * @return 指向仅该 CPU 置位的常量 CPU 掩码
 */
static inline const vmm_cpumask_t *get_cpu_mask(uint32_t cpu)
{
    const uint64_t *p = cpu_bit_bitmap[1 + cpu % BITS_PER_LONG];
    p -= cpu / BITS_PER_LONG;
    return to_cpumask(p);
}

/**
 * @brief 获取仅包含指定 CPU 的 CPU 掩码
 *
 * @param cpu CPU 编号，必须小于 CONFIG_CPU_COUNT
 * @return 指向仅该 CPU 置位的常量 CPU 掩码
 */
#define vmm_cpumask_of(cpu) (get_cpu_mask(cpu))

/**
 * @brief 获取 CPU 掩码占用的字节大小
 *
 * @return 保存 CONFIG_CPU_COUNT 个 CPU 位所需的字节数（按 long 对齐）
 */
static inline size_t vmm_cpumask_size(void)
{
    /* FIXME: 一旦去掉所有 cpumask 赋值，这里可以改为 vmm_cpu_count。 */
    return BITS_TO_LONGS(CONFIG_CPU_COUNT) * sizeof(long);
}

/**
 * @brief CPU 位图最后一个 long 的有效位掩码
 *
 * 用于清除最后一块 long 中超出 CONFIG_CPU_COUNT 的位。
 */
#define VMM_CPU_MASK_LAST_WORD BITMAP_LAST_WORD_MASK(CONFIG_CPU_COUNT)

/** @name CPU 位图初始值宏
 *
 * 用于静态初始化 DECLARE_BITMAP() 声明的位图数组。当
 * CONFIG_CPU_COUNT 不超过一个 long 的位数时只需设置最后一个字，
 * 否则需要展开前面的所有字。
 * @{
 */
#if CONFIG_CPU_COUNT <= BITS_PER_LONG
/** @brief 所有有效位均置位的位图初始化值 */
#define VMM_CPU_BITS_ALL                                                                                                                             \
    {                                                                                                                                                \
        [BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = VMM_CPU_MASK_LAST_WORD                                                                               \
    }

#else /* CONFIG_CPU_COUNT > BITS_PER_LONG */

/** @brief 所有有效位均置位的位图初始化值（多字展开） */
#define VMM_CPU_BITS_ALL                                                                                                                             \
    {                                                                                                                                                \
        [0 ... BITS_TO_LONGS(CONFIG_CPU_COUNT) - 2] = ~0UL, [BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = VMM_CPU_MASK_LAST_WORD                           \
    }
#endif /* CONFIG_CPU_COUNT > BITS_PER_LONG */

/** @brief 所有位均清零的位图初始化值 */
#define VMM_CPU_BITS_NONE                                                                                                                            \
    {                                                                                                                                                \
        [0 ... BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = 0UL                                                                                            \
    }

/** @brief 仅 CPU0 置位的位图初始化值 */
#define VMM_CPU_BITS_CPU0                                                                                                                            \
    {                                                                                                                                                \
        [0] = 1UL                                                                                                                                    \
    }

/**
 * @brief 所有有效位均置位的 CPU 掩码复合字面量
 *
 * 当 CONFIG_CPU_COUNT 不超过一个 long 的位数时只需设置最后一个字，
 * 否则需要展开前面的所有字。
 */
#if CONFIG_CPU_COUNT <= BITS_PER_LONG

#define VMM_CPU_MASK_ALL                                                                                                                             \
    (vmm_cpumask_t)                                                                                                                                  \
    {                                                                                                                                                \
        {                                                                                                                                            \
            [BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = VMM_CPU_MASK_LAST_WORD                                                                           \
        }                                                                                                                                            \
    }

#else

/** @brief 所有有效位均置位的 CPU 掩码复合字面量（多字展开） */
#define VMM_CPU_MASK_ALL                                                                                                                             \
    (vmm_cpumask_t)                                                                                                                                  \
    {                                                                                                                                                \
        {                                                                                                                                            \
            [0 ... BITS_TO_LONGS(CONFIG_CPU_COUNT) - 2] = ~0UL, [BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = VMM_CPU_MASK_LAST_WORD                       \
        }                                                                                                                                            \
    }

#endif

/** @brief 所有位均清零的 CPU 掩码复合字面量 */
#define VMM_CPU_MASK_NONE                                                                                                                            \
    (vmm_cpumask_t)                                                                                                                                  \
    {                                                                                                                                                \
        {                                                                                                                                            \
            [0 ... BITS_TO_LONGS(CONFIG_CPU_COUNT) - 1] = 0UL                                                                                        \
        }                                                                                                                                            \
    }

/** @brief 仅 CPU0 置位的 CPU 掩码复合字面量 */
#define VMM_CPU_MASK_CPU0                                                                                                                            \
    (vmm_cpumask_t)                                                                                                                                  \
    {                                                                                                                                                \
        {                                                                                                                                            \
            [0] = 1UL                                                                                                                                \
        }                                                                                                                                            \
    }
/** @} */

/*
 * 以下系统级 CPU 掩码描述 possible、present、online 和 active 四种 CPU 集合。
 *
 *     cpu_possible_mask - 第 cpu 位置位表示 CPU 可能存在于系统中
 *     cpu_present_mask  - 第 cpu 位置位表示 CPU 当前存在（已安装）
 *     cpu_online_mask   - 第 cpu 位置位表示 CPU 可用于调度
 *     cpu_active_mask   - 第 cpu 位置位表示 CPU 可用于任务迁移
 *
 * 这些掩码的具体内容由 vmm_init_cpu_*() 和 vmm_set_cpu_*() 维护。
 * 在单核构建（CONFIG_CPU_COUNT == 1）下，相关查询宏直接假定 CPU0
 * 在线，不读取掩码内容。
 */

/** @brief possible CPU 掩码：第 n 位置位表示 CPU n 可能存在于系统中 */
extern const vmm_cpumask_t *const cpu_possible_mask;
/** @brief online CPU 掩码：第 n 位置位表示 CPU n 可被调度 */
extern const vmm_cpumask_t *const cpu_online_mask;
/** @brief present CPU 掩码：第 n 位置位表示 CPU n 当前存在（已安装） */
extern const vmm_cpumask_t *const cpu_present_mask;
/** @brief active CPU 掩码：第 n 位置位表示 CPU n 可用于任务迁移 */
extern const vmm_cpumask_t *const cpu_active_mask;

/** @name 系统 CPU 数量与状态查询宏
 *
 * CONFIG_CPU_COUNT > 1 时，数量宏返回对应系统 CPU 掩码中置位的个数，
 * 状态宏测试指定 CPU 位；单核构建下数量宏恒返回 1，状态宏等价于
 * 判断 cpu 是否为 0，均不读取掩码内容。
 * @{
 */
#if CONFIG_CPU_COUNT > 1
/** @brief 返回在线 CPU 数量 */
#define vmm_num_online_cpus()   vmm_cpumask_weight(cpu_online_mask)
/** @brief 返回 possible CPU 数量 */
#define vmm_num_possible_cpus() vmm_cpumask_weight(cpu_possible_mask)
/** @brief 返回 present CPU 数量 */
#define vmm_num_present_cpus()  vmm_cpumask_weight(cpu_present_mask)
/** @brief 返回 active CPU 数量 */
#define vmm_num_active_cpus()   vmm_cpumask_weight(cpu_active_mask)
/** @brief 判断指定 CPU 是否在线 */
#define vmm_cpu_online(cpu)     vmm_cpumask_test_cpu((cpu), cpu_online_mask)
/** @brief 判断指定 CPU 是否可能存在于系统中 */
#define vmm_cpu_possible(cpu)   vmm_cpumask_test_cpu((cpu), cpu_possible_mask)
/** @brief 判断指定 CPU 是否当前存在（已安装） */
#define vmm_cpu_present(cpu)    vmm_cpumask_test_cpu((cpu), cpu_present_mask)
/** @brief 判断指定 CPU 是否处于活动状态 */
#define vmm_cpu_active(cpu)     vmm_cpumask_test_cpu((cpu), cpu_active_mask)
#else
/** @brief 单核构建下在线 CPU 数量恒为 1 */
#define vmm_num_online_cpus()   1U
/** @brief 单核构建下 possible CPU 数量恒为 1 */
#define vmm_num_possible_cpus() 1U
/** @brief 单核构建下 present CPU 数量恒为 1 */
#define vmm_num_present_cpus()  1U
/** @brief 单核构建下 active CPU 数量恒为 1 */
#define vmm_num_active_cpus()   1U
/** @brief 单核构建下仅 CPU0 在线 */
#define vmm_cpu_online(cpu)     ((cpu) == 0)
/** @brief 单核构建下仅 CPU0 可能存在 */
#define vmm_cpu_possible(cpu)   ((cpu) == 0)
/** @brief 单核构建下仅 CPU0 当前存在 */
#define vmm_cpu_present(cpu)    ((cpu) == 0)
/** @brief 单核构建下仅 CPU0 处于活动状态 */
#define vmm_cpu_active(cpu)     ((cpu) == 0)
#endif
/** @} */

/* 校验传给 vmm_cpumask_* 操作符的 CPU 参数 */
/**
 * @brief 校验 CPU 编号并原样返回
 *
 * 仅在定义了 CONFIG_DEBUG_PER_CPU_MAPS 时检查 cpu 是否小于
 * vmm_cpu_count，越界时触发一次警告；随后原样返回 cpu。
 *
 * @param cpu CPU 编号
 * @return 传入的 CPU 编号
 */
static inline uint32_t vmm_cpumask_check(uint32_t cpu)
{
#ifdef CONFIG_DEBUG_PER_CPU_MAPS
    WARN_ON_ONCE(cpu >= vmm_cpu_count);
#endif /* CONFIG_DEBUG_PER_CPU_MAPS */
    return cpu;
}

#if CONFIG_CPU_COUNT == 1
/* 单核构建：假定所有掩码均为 "1"。 */
/**
 * @brief 单核构建下获取第一个置位 CPU 编号
 *
 * @param srcp CPU 掩码指针（未使用）
 * @return 恒返回 0
 */
static inline uint32_t vmm_cpumask_first(const vmm_cpumask_t *srcp)
{
    return 0;
}

/* n 的合法输入为 -1 和 0。 */
/**
 * @brief 单核构建下获取指定 CPU 之后的下一个置位 CPU 编号
 *
 * @param n 起始 CPU 编号（仅 -1 和 0 有效）
 * @param srcp CPU 掩码指针（未使用）
 * @return n + 1
 */
static inline uint32_t vmm_cpumask_next(int n, const vmm_cpumask_t *srcp)
{
    return n + 1;
}

/**
 * @brief 单核构建下获取指定 CPU 之后的下一个未置位 CPU 编号
 *
 * @param n 起始 CPU 编号
 * @param srcp CPU 掩码指针（未使用）
 * @return n + 1
 */
static inline uint32_t vmm_cpumask_next_zero(int n, const vmm_cpumask_t *srcp)
{
    return n + 1;
}

/**
 * @brief 单核构建下获取两个掩码交集中指定 CPU 之后的下一个 CPU 编号
 *
 * @param n 起始 CPU 编号
 * @param srcp 第一个 CPU 掩码指针（未使用）
 * @param andp 第二个 CPU 掩码指针（未使用）
 * @return n + 1
 */
static inline uint32_t vmm_cpumask_next_and(int n, const vmm_cpumask_t *srcp, const vmm_cpumask_t *andp)
{
    return n + 1;
}

/* cpu 必须是合法 CPU，即 0，因此没有其他选择。 */
/**
 * @brief 单核构建下获取除指定 CPU 外的任意 CPU 编号
 *
 * @param mask CPU 掩码指针（未使用）
 * @param cpu 要排除的 CPU 编号（只能是 0）
 * @return 恒返回 1
 */
static inline uint32_t vmm_cpumask_any_but(const vmm_cpumask_t *mask, uint32_t cpu)
{
    return 1;
}

/** @name 单核 CPU 遍历宏
 *
 * 单核构建下掩码参数不参与运算，三个宏都只遍历 CPU0 一次，
 * 循环结束后 cpu 为 1。
 * @{
 */
/** @brief 遍历唯一的 CPU0（掩码参数未使用） */
#define for_each_cpu(cpu, mask)          for ((cpu) = 0; (cpu) < 1; (cpu)++, (void)mask)
/** @brief 遍历补集，单核下同样只遍历 CPU0（掩码参数未使用） */
#define for_each_cpu_not(cpu, mask)      for ((cpu) = 0; (cpu) < 1; (cpu)++, (void)mask)
/** @brief 遍历两个掩码的交集，单核下只遍历 CPU0（掩码参数未使用） */
#define for_each_cpu_and(cpu, mask, and) for ((cpu) = 0; (cpu) < 1; (cpu)++, (void)mask, (void) and)
/** @} */
#else
/**
 * @brief 获取 CPU 掩码中第一个置位的 CPU 编号
 *
 * @param srcp CPU 掩码指针
 * @return 第一个置位 CPU 的编号；没有置位时返回 vmm_cpu_count
 */
static inline uint32_t vmm_cpumask_first(const vmm_cpumask_t *srcp)
{
    return find_first_bit(vmm_cpumask_bits(srcp), vmm_cpu_count);
}

/**
 * @brief 获取 CPU 掩码中指定 CPU 之后的下一个置位 CPU 编号
 *
 * @param n 起始 CPU 编号（-1 表示从头开始查找）
 * @param srcp CPU 掩码指针
 * @return 大于 n 的第一个置位 CPU 编号；没有置位时返回 vmm_cpu_count
 */
static inline uint32_t vmm_cpumask_next(int n, const vmm_cpumask_t *srcp)
{
    /* -1 在这里是合法参数。 */
    if (n != -1)
        vmm_cpumask_check(n);

    return find_next_bit(vmm_cpumask_bits(srcp), vmm_cpu_count, n + 1);
}

/**
 * @brief 获取 CPU 掩码中指定 CPU 之后的下一个未置位 CPU 编号
 *
 * @param n 起始 CPU 编号（-1 表示从头开始查找）
 * @param srcp CPU 掩码指针
 * @return 大于 n 的第一个未置位 CPU 编号；没有未置位时返回 vmm_cpu_count
 */
static inline uint32_t vmm_cpumask_next_zero(int n, const vmm_cpumask_t *srcp)
{
    /* -1 在这里是合法参数。 */
    if (n != -1)
        vmm_cpumask_check(n);

    return find_next_zero_bit(vmm_cpumask_bits(srcp), vmm_cpu_count, n + 1);
}

/**
 * @brief 获取两个 CPU 掩码交集中指定 CPU 之后的下一个 CPU 编号
 *
 * @param n 起始 CPU 编号（-1 表示从头开始查找）
 * @param src1p 第一个 CPU 掩码指针
 * @param src2p 第二个 CPU 掩码指针
 * @return 大于 n 且在两个掩码中均置位的 CPU 编号；不存在时返回 vmm_cpu_count
 */
uint32_t vmm_cpumask_next_and(int n, const vmm_cpumask_t *, const vmm_cpumask_t *);

/**
 * @brief 从 CPU 掩码中返回除指定 CPU 外的任意 CPU 编号
 *
 * @param mask CPU 掩码指针
 * @param cpu 要排除的 CPU 编号
 * @return 掩码内除 cpu 外的任一 CPU 编号；不存在时返回 vmm_cpu_count
 */
uint32_t vmm_cpumask_any_but(const vmm_cpumask_t *mask, uint32_t cpu);

/** @name 多核 CPU 遍历宏
 *
 * 以 cpu 为迭代变量遍历满足条件的 CPU；循环结束后 cpu 的值大于等于
 * vmm_cpu_count。掩码参数在每次迭代中都会重新读取。
 * @{
 */
/**
 * @brief 遍历 CPU 掩码中的每个 CPU
 *
 * @param cpu 整数迭代变量
 * @param mask CPU 掩码指针
 */
#define for_each_cpu(cpu, mask)          for ((cpu) = -1; (cpu) = vmm_cpumask_next((cpu), (mask)), (cpu) < vmm_cpu_count;)

/**
 * @brief 遍历 CPU 掩码补集中的每个 CPU
 *
 * @param cpu 整数迭代变量
 * @param mask CPU 掩码指针
 */
#define for_each_cpu_not(cpu, mask)      for ((cpu) = -1; (cpu) = vmm_cpumask_next_zero((cpu), (mask)), (cpu) < vmm_cpu_count;)

/**
 * @brief 遍历两个 CPU 掩码交集中的每个 CPU
 *
 * @param cpu 整数迭代变量
 * @param mask 第一个 CPU 掩码指针
 * @param and 第二个 CPU 掩码指针
 *
 * 许多场景可借此省去临时 CPU 掩码，等价于：
 *  vmm_cpumask_t tmp;
 *  vmm_cpumask_and(&tmp, &mask, &and);
 *  for_each_cpu(cpu, &tmp)
 *      ...
 */
#define for_each_cpu_and(cpu, mask, and) for ((cpu) = -1; (cpu) = vmm_cpumask_next_and((cpu), (mask), (and)), (cpu) < vmm_cpu_count;)
/** @} */
#endif /* SMP */

/** @name CPU 掩码位操作
 *
 * 对单个 CPU 位进行设置、清除或测试。所有操作只访问前 vmm_cpu_count 位。
 * @{
 */
/**
 * @brief 在 CPU 掩码中设置指定 CPU 位
 *
 * @param cpu 要设置的 CPU 编号
 * @param dstp 目标 CPU 掩码指针
 */
static inline void vmm_cpumask_set_cpu(uint32_t cpu, vmm_cpumask_t *dstp)
{
    set_bit(vmm_cpumask_check(cpu), vmm_cpumask_bits(dstp));
}

/**
 * @brief 在 CPU 掩码中清除指定 CPU 位
 *
 * @param cpu 要清除的 CPU 编号
 * @param dstp 目标 CPU 掩码指针
 */
static inline void vmm_cpumask_clear_cpu(int cpu, vmm_cpumask_t *dstp)
{
    clear_bit(vmm_cpumask_check(cpu), vmm_cpumask_bits(dstp));
}

/**
 * @brief 测试指定 CPU 是否在 CPU 掩码中置位
 *
 * @param cpu CPU 编号（应小于 vmm_cpu_count）
 * @param cpumask CPU 掩码指针
 * @return 置位返回非零，否则返回 0
 *
 * 以宏实现，不做 static inline 类型检查。
 */
#define vmm_cpumask_test_cpu(cpu, cpumask) test_bit(vmm_cpumask_check(cpu), vmm_cpumask_bits((cpumask)))

/**
 * @brief 原子地测试并设置 CPU 掩码中的指定 CPU 位
 *
 * @param cpu CPU 编号
 * @param cpumask CPU 掩码指针
 * @return 该位原来的值：原来置位返回非零，原来清零返回 0
 */
static inline int vmm_cpumask_test_and_set_cpu(int cpu, vmm_cpumask_t *cpumask)
{
    return test_and_set_bit(vmm_cpumask_check(cpu), vmm_cpumask_bits(cpumask));
}

/**
 * @brief 原子地测试并清除 CPU 掩码中的指定 CPU 位
 *
 * @param cpu CPU 编号
 * @param cpumask CPU 掩码指针
 * @return 该位原来的值：原来置位返回非零，原来清零返回 0
 */
static inline int vmm_cpumask_test_and_clear_cpu(int cpu, vmm_cpumask_t *cpumask)
{
    return test_and_clear_bit(vmm_cpumask_check(cpu), vmm_cpumask_bits(cpumask));
}

/**
 * @brief 设置 CPU 掩码中的所有有效位
 *
 * @param dstp 目标 CPU 掩码指针
 */
static inline void vmm_cpumask_setall(vmm_cpumask_t *dstp)
{
    bitmap_fill(vmm_cpumask_bits(dstp), vmm_cpu_count);
}

/**
 * @brief 清除 CPU 掩码中的所有位
 *
 * @param dstp 目标 CPU 掩码指针
 */
static inline void vmm_cpumask_clear(vmm_cpumask_t *dstp)
{
    bitmap_zero(vmm_cpumask_bits(dstp), vmm_cpu_count);
}
/** @} */

/** @name CPU 掩码集合运算
 *
 * 以 vmm_cpu_count 位为范围对输入掩码进行运算，结果写入 dstp；
 * dstp 可以与某个输入掩码相同。若返回值为 int，则表示结果是否非空。
 * @{
 */
/**
 * @brief 计算两个 CPU 掩码的交集（*dstp = *src1p & *src2p）
 *
 * @param dstp 目标 CPU 掩码指针
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 * @return 交集非空返回非零，否则返回 0
 */
static inline int vmm_cpumask_and(vmm_cpumask_t *dstp, const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    return bitmap_and(vmm_cpumask_bits(dstp), vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 计算两个 CPU 掩码的并集（*dstp = *src1p | *src2p）
 *
 * @param dstp 目标 CPU 掩码指针
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 */
static inline void vmm_cpumask_or(vmm_cpumask_t *dstp, const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    bitmap_or(vmm_cpumask_bits(dstp), vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 计算两个 CPU 掩码的异或（*dstp = *src1p ^ *src2p）
 *
 * @param dstp 目标 CPU 掩码指针
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 */
static inline void vmm_cpumask_xor(vmm_cpumask_t *dstp, const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    bitmap_xor(vmm_cpumask_bits(dstp), vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 计算第一个掩码与第二个掩码补集的交集（*dstp = *src1p & ~*src2p）
 *
 * @param dstp 目标 CPU 掩码指针
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 * @return 结果非空返回非零，否则返回 0
 */
static inline int vmm_cpumask_andnot(vmm_cpumask_t *dstp, const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    return bitmap_andnot(vmm_cpumask_bits(dstp), vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 对 CPU 掩码按位取反
 *
 * @param dstp 目标 CPU 掩码指针
 * @param srcp 输入 CPU 掩码指针
 */
static inline void vmm_cpumask_complement(vmm_cpumask_t *dstp, const vmm_cpumask_t *srcp)
{
    bitmap_complement(vmm_cpumask_bits(dstp), vmm_cpumask_bits(srcp), vmm_cpu_count);
}

/**
 * @brief 判断两个 CPU 掩码是否相等（*src1p == *src2p）
 *
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 * @return 相等返回 true，否则返回 false
 */
static inline bool vmm_cpumask_equal(const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    return bitmap_equal(vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 判断两个 CPU 掩码是否有交集（(*src1p & *src2p) != 0）
 *
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 * @return 有交集返回 true，否则返回 false
 */
static inline bool vmm_cpumask_intersects(const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    return bitmap_intersects(vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 判断第一个掩码是否为第二个掩码的子集（(*src1p & ~*src2p) == 0）
 *
 * @param src1p 第一个输入 CPU 掩码指针
 * @param src2p 第二个输入 CPU 掩码指针
 * @return 是子集返回非零，否则返回 0
 */
static inline int vmm_cpumask_subset(const vmm_cpumask_t *src1p, const vmm_cpumask_t *src2p)
{
    return bitmap_subset(vmm_cpumask_bits(src1p), vmm_cpumask_bits(src2p), vmm_cpu_count);
}

/**
 * @brief 检查 CPU 掩码是否为空（无 CPU 位置位）
 *
 * @param srcp 输入 CPU 掩码指针
 * @return 为空返回 true，否则返回 false
 */
static inline bool vmm_cpumask_empty(const vmm_cpumask_t *srcp)
{
    return bitmap_empty(vmm_cpumask_bits(srcp), vmm_cpu_count);
}

/**
 * @brief 判断 CPU 掩码是否在所有有效位上全部置位
 *
 * @param srcp 输入 CPU 掩码指针
 * @return 全部置位返回 true，否则返回 false
 */
static inline bool vmm_cpumask_full(const vmm_cpumask_t *srcp)
{
    return bitmap_full(vmm_cpumask_bits(srcp), vmm_cpu_count);
}

/**
 * @brief 统计 CPU 掩码中置位的数量
 *
 * @param srcp 输入 CPU 掩码指针
 * @return 置位个数
 */
static inline uint32_t vmm_cpumask_weight(const vmm_cpumask_t *srcp)
{
    return bitmap_weight(vmm_cpumask_bits(srcp), vmm_cpu_count);
}

/**
 * @brief 将 CPU 掩码按位右移
 *
 * @param dstp 目标 CPU 掩码指针
 * @param srcp 输入 CPU 掩码指针
 * @param n 右移位数
 */
static inline void vmm_cpumask_shift_right(vmm_cpumask_t *dstp, const vmm_cpumask_t *srcp, int n)
{
    bitmap_shift_right(vmm_cpumask_bits(dstp), vmm_cpumask_bits(srcp), n, vmm_cpu_count);
}

/**
 * @brief 将 CPU 掩码按位左移
 *
 * @param dstp 目标 CPU 掩码指针
 * @param srcp 输入 CPU 掩码指针
 * @param n 左移位数
 */
static inline void vmm_cpumask_shift_left(vmm_cpumask_t *dstp, const vmm_cpumask_t *srcp, int n)
{
    bitmap_shift_left(vmm_cpumask_bits(dstp), vmm_cpumask_bits(srcp), n, vmm_cpu_count);
}

/**
 * @brief 复制 CPU 掩码
 *
 * @param dstp 目标 CPU 掩码指针
 * @param srcp 源 CPU 掩码指针
 */
static inline void vmm_cpumask_copy(vmm_cpumask_t *dstp, const vmm_cpumask_t *srcp)
{
    bitmap_copy(vmm_cpumask_bits(dstp), vmm_cpumask_bits(srcp), vmm_cpu_count);
}
/** @} */

/** @name CPU 选择宏
 *
 * 从掩码中返回一个 CPU 编号；若不存在满足条件的 CPU，则返回
 * vmm_cpu_count 或更大的值（单核构建下的返回值见各宏说明）。
 * @{
 */
/**
 * @brief 从 CPU 掩码中挑选一个 CPU
 *
 * @param srcp 输入 CPU 掩码
 * @return 第一个置位 CPU 的编号；多核构建下没有置位时返回 vmm_cpu_count
 */
#define vmm_cpumask_any(srcp)               vmm_cpumask_first(srcp)

/**
 * @brief 返回两个 CPU 掩码交集中的第一个 CPU
 *
 * @param src1p 第一个输入 CPU 掩码
 * @param src2p 第二个输入 CPU 掩码
 * @return 交集中第一个置位 CPU 的编号；多核构建下没有置位时返回 vmm_cpu_count
 *
 * 另请参阅 vmm_cpumask_next_and()。
 */
#define vmm_cpumask_first_and(src1p, src2p) vmm_cpumask_next_and(-1, (src1p), (src2p))

/**
 * @brief 从两个 CPU 掩码的交集中挑选一个 CPU
 *
 * @param mask1 第一个输入 CPU 掩码
 * @param mask2 第二个输入 CPU 掩码
 * @return 交集中第一个置位 CPU 的编号；多核构建下没有置位时返回 vmm_cpu_count
 */
#define vmm_cpumask_any_and(mask1, mask2)   vmm_cpumask_first_and((mask1), (mask2))
/** @} */

/**
 * @brief 所有 CPU 均置位的位图
 *
 * 在结构体成员初始化器中经常需要使用 cpu_all_mask，因此它必须表示
 * 地址而不是指针。
 */
extern const DECLARE_BITMAP(cpu_all_bits, CONFIG_CPU_COUNT);
/** @brief 所有 CPU 均置位的掩码 */
#define cpu_all_mask               to_cpumask(cpu_all_bits)

/* cpu_bit_bitmap 的前部实际是未置位的填充。 */
/** @brief 所有 CPU 均未置位的掩码 */
#define cpu_none_mask              to_cpumask(cpu_bit_bitmap[0])

/** @name 按系统 CPU 掩码遍历 CPU 的宏
 *
 * 以 cpu 为迭代变量，分别遍历 possible、online 或 present CPU 集合；
 * 遍历规则与 for_each_cpu() 相同。
 * @{
 */
/** @brief 遍历 possible CPU 掩码中的每个 CPU */
#define for_each_possible_cpu(cpu) for_each_cpu((cpu), cpu_possible_mask)
/** @brief 遍历 online CPU 掩码中的每个 CPU */
#define for_each_online_cpu(cpu)   for_each_cpu((cpu), cpu_online_mask)
/** @brief 遍历 present CPU 掩码中的每个 CPU */
#define for_each_present_cpu(cpu)  for_each_cpu((cpu), cpu_present_mask)
/** @} */

/* 供体系结构启动代码修改通常为常量的系统 CPU 掩码 */
/** @name 系统 CPU 掩码维护接口
 *
 * 这些函数用于在启动过程中设置系统级 possible、present、online 和
 * active 掩码中的 CPU 位，或直接用给定掩码初始化对应掩码。
 * @{
 */
/**
 * @brief 设置指定 CPU 在 possible 掩码中的状态
 *
 * @param cpu CPU 编号
 * @param possible true 表示置位（可能存在于系统中），false 表示清除
 */
void vmm_set_cpu_possible(uint32_t cpu, bool possible);
/**
 * @brief 设置指定 CPU 在 present 掩码中的状态
 *
 * @param cpu CPU 编号
 * @param present true 表示置位（已安装），false 表示清除
 */
void vmm_set_cpu_present(uint32_t cpu, bool present);
/**
 * @brief 设置指定 CPU 在 online 掩码中的状态
 *
 * @param cpu CPU 编号
 * @param online true 表示置位（在线），false 表示清除
 */
void vmm_set_cpu_online(uint32_t cpu, bool online);
/**
 * @brief 设置指定 CPU 在 active 掩码中的状态
 *
 * @param cpu CPU 编号
 * @param active true 表示置位（活动），false 表示清除
 */
void vmm_set_cpu_active(uint32_t cpu, bool active);
/**
 * @brief 用指定掩码初始化 CPU present 掩码
 *
 * @param src 源 CPU 掩码
 */
void vmm_init_cpu_present(const vmm_cpumask_t *src);
/**
 * @brief 用指定掩码初始化 CPU possible 掩码
 *
 * @param src 源 CPU 掩码
 */
void vmm_init_cpu_possible(const vmm_cpumask_t *src);
/**
 * @brief 用指定掩码初始化 CPU online 掩码
 *
 * @param src 源 CPU 掩码
 */
void vmm_init_cpu_online(const vmm_cpumask_t *src);
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











#endif /* __VMM_CPUMASK_H__ */
