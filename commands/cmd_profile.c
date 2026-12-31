/**
 * Copyright (c) 2011 Jean-Christophe Dubois.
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
 * @file cmd_profile.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief profile 命令的实现
 *
 * @details 解析 `profile help|start|stop|status|dump` 子命令，驱动性能分析器
 *          （profiler）启停，并按调用次数、累计耗时、平均每次耗时或符号名
 *          排序打印内核符号的统计结果。
 */

#include <arch_atomic.h>
#include <arch_atomic64.h>
#include <libs/kallsyms.h>
#include <libs/libsort.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_profiler.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC      "Command profile"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_profile_init
#define MODULE_EXIT      cmd_profile_exit

static bool cmd_profile_updated = FALSE;

/**
 * @brief 打印 profile 命令的用法说明
 * @param[out] cdev  接收输出文本的终端字符设备
 */
static void cmd_profile_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: \n");
    vmm_cdev_printf(cdev, "   profile help\n");
    vmm_cdev_printf(cdev, "   profile start\n");
    vmm_cdev_printf(cdev, "   profile stop\n");
    vmm_cdev_printf(cdev, "   profile status\n");
    vmm_cdev_printf(cdev, "   profile dump [name|count|total_time|single_time]\n");
}

/**
 * @brief 处理 `profile help`：输出用法后返回
 * @param[in] cdev   接收输出文本的终端字符设备
 * @param[in] dummy  未使用的占位参数
 * @return 固定返回 VMM_OK
 */
static int cmd_profile_help(vmm_char_device_t *cdev, char *dummy)
{
    cmd_profile_usage(cdev);

    return VMM_OK;
}

/**
 * @brief 处理 `profile status`：报告性能分析器的运行状态
 * @param[in] cdev   接收输出文本的终端字符设备
 * @param[in] dummy  未使用的占位参数
 * @return 固定返回 VMM_OK
 *
 * @details 依据 vmm_profiler_isactive() 打印 "running" 或 "not running"。
 */
static int cmd_profile_status(vmm_char_device_t *cdev, char *dummy)
{
    if (vmm_profiler_isactive()) {
        vmm_cdev_printf(cdev, "profile function is running\n");
    } else {
        vmm_cdev_printf(cdev, "profile function is not running\n");
    }

    return VMM_OK;
}

/**
 * @brief 按符号名排序的比较器（smoothsort 的 `less` 回调）
 * @param[in] m  指向 vmm_profiler_stat 统计数组的基址
 * @param[in] a  被比较的左侧元素下标
 * @param[in] b  被比较的右侧元素下标
 * @return 当 a 的符号名按字典序小于 b 时返回 1，否则返回 0
 *
 * @details 取各自 counter[0].index 展开成符号名后比较；由于 `less(a,b)` 在 a<b
 *          时为真，最终排序结果为符号名逆序（Z 到 A）。
 */
static int cmd_profile_name_cmp(void *m, size_t a, size_t b)
{
    int                       retval = 0;
    struct vmm_profiler_stat *ptr    = m;
    char                      name_a[KSYM_NAME_LEN], name_b[KSYM_NAME_LEN];

    name_a[0] = name_b[0] = name_a[KSYM_NAME_LEN - 1] = name_b[KSYM_NAME_LEN - 1] = 0;

    kallsyms_expand_symbol(kallsyms_get_symbol_offset(ptr[a].counter[0].index), name_a);
    kallsyms_expand_symbol(kallsyms_get_symbol_offset(ptr[b].counter[0].index), name_b);

    retval = strncmp(name_a, name_b, KSYM_NAME_LEN) < 0 ? 1 : 0;

    return retval;
}

/**
 * @brief 汇总某符号所有计数器槽位的调用次数
 * @param[in] ptr  指向单个符号 vmm_profiler_stat 的指针
 * @return VMM_PROFILE_ARRAY_SIZE 个计数器 count 字段之和
 */
static uint32_t cmd_profile_compute_count(struct vmm_profiler_stat *ptr)
{
    int      i;
    uint32_t count = 0;

    for (i = 0; i < VMM_PROFILE_ARRAY_SIZE; i++) {
        count += arch_atomic_read(&ptr->counter[i].count);
    }

    return count;
}

/**
 * @brief 按总调用次数排序的比较器（`less` 回调）
 * @param[in] m  指向 vmm_profiler_stat 统计数组的基址
 * @param[in] a  被比较的左侧元素下标
 * @param[in] b  被比较的右侧元素下标
 * @return a 的总次数小于 b 时返回 1；次数相等且二者 counter[0] 均非空时回退到
 *         cmd_profile_name_cmp()；其余情况返回 0
 */
static int cmd_profile_count_cmp(void *m, size_t a, size_t b)
{
    struct vmm_profiler_stat *ptr     = m;
    uint32_t                  count_a = cmd_profile_compute_count(&ptr[a]);
    uint32_t                  count_b = cmd_profile_compute_count(&ptr[b]);

    if (count_a < count_b) {
        return 1;
    } else if ((count_a == count_b) && arch_atomic_read(&ptr[a].counter[0].count) && arch_atomic_read(&ptr[b].counter[0].count)) {
        return cmd_profile_name_cmp(m, a, b);
    } else {
        return 0;
    }
}

/**
 * @brief 汇总某符号所有被调用计数器槽位的累计耗时
 * @param[in] ptr  指向单个符号 vmm_profiler_stat 的指针
 * @return 所有 count 非零槽位的 total_time 之和（纳秒）
 */
static uint64_t cmd_profile_compute_total_time(struct vmm_profiler_stat *ptr)
{
    int      i;
    uint64_t time = 0;

    for (i = 0; i < VMM_PROFILE_ARRAY_SIZE; i++) {
        if (arch_atomic_read(&ptr->counter[i].count)) {
            time += arch_atomic64_read(&ptr->counter[i].total_time);
        }
    }

    return time;
}

/**
 * @brief 按累计总耗时排序的比较器（`less` 回调）
 * @param[in] m  指向 vmm_profiler_stat 统计数组的基址
 * @param[in] a  被比较的左侧元素下标
 * @param[in] b  被比较的右侧元素下标
 * @return a 的总耗时小于 b 时返回 1；相等且二者 counter[0] 均非空时回退到
 *         cmd_profile_name_cmp()；其余情况返回 0
 */
static int cmd_profile_total_time_cmp(void *m, size_t a, size_t b)
{
    struct vmm_profiler_stat *ptr    = m;
    uint64_t                  time_a = cmd_profile_compute_total_time(&ptr[a]);
    uint64_t                  time_b = cmd_profile_compute_total_time(&ptr[b]);

    if (time_a < time_b) {
        return 1;
    } else if ((time_a == time_b) && arch_atomic_read(&ptr[a].counter[0].count) && arch_atomic_read(&ptr[b].counter[0].count)) {
        return cmd_profile_name_cmp(m, a, b);
    } else {
        return 0;
    }
}

/**
 * @brief 计算某符号平均每次调用的耗时
 * @param[in] ptr  指向单个符号 vmm_profiler_stat 的指针
 * @return 总次数非零时返回「累计耗时 / 总次数」（纳秒）；总次数为零时返回 0
 */
static uint64_t cmd_profile_compute_time_per_call(struct vmm_profiler_stat *ptr)
{
    uint64_t time  = 0;
    uint64_t count = cmd_profile_compute_count(ptr);

    if (count) {
        time = cmd_profile_compute_total_time(ptr);
        time = udiv64(time, count);
    }

    return time;
}

/**
 * @brief 按平均每次调用耗时排序的比较器（`less` 回调）
 * @param[in] m  指向 vmm_profiler_stat 统计数组的基址
 * @param[in] a  被比较的左侧元素下标
 * @param[in] b  被比较的右侧元素下标
 * @return a 的平均耗时小于 b 时返回 1；相等且二者 counter[0] 均非空时回退到
 *         cmd_profile_name_cmp()；其余情况返回 0
 *
 * @note 代码层面可疑点：此处用 `int` 局部变量接收 cmd_profile_compute_time_per_call()
 *       返回的 uint64_t 纳秒值，超过 int 范围会被截断，可能影响排序精度（仅记录，未改动）。
 */
static int cmd_profile_time_per_call_cmp(void *m, size_t a, size_t b)
{
    struct vmm_profiler_stat *ptr    = m;
    int                       time_a = cmd_profile_compute_time_per_call(&ptr[a]);
    int                       time_b = cmd_profile_compute_time_per_call(&ptr[b]);

    if (time_a < time_b) {
        return 1;
    } else if ((time_a == time_b) && arch_atomic_read(&ptr[a].counter[0].count) && arch_atomic_read(&ptr[b].counter[0].count)) {
        return cmd_profile_name_cmp(m, a, b);
    } else {
        return 0;
    }
}

/**
 * @brief 交换统计数组中两个元素（smoothsort 的 `swap` 回调）
 * @param[in,out] m  指向 vmm_profiler_stat 统计数组的基址
 * @param[in]     a  待交换的左侧元素下标
 * @param[in]     b  待交换的右侧元素下标
 */
static void cmd_profile_swap(void *m, size_t a, size_t b)
{
    struct vmm_profiler_stat  tmp;
    struct vmm_profiler_stat *ptr = m;

    tmp                           = ptr[a];
    ptr[a]                        = ptr[b];
    ptr[b]                        = tmp;
}

/**
 * @brief 逐符号回填统计信息（kallsyms_on_each_symbol 的遍历回调）
 * @param[in]     data  指向 vmm_profiler_stat 统计数组的基址，作为回调私有数据传入
 * @param[in]     name  kallsyms 提供的符号名字符串（本函数未使用）
 * @param[in]     addr  符号起始地址，用于换算其在 kallsyms 中的下标
 * @return 固定返回 VMM_OK
 *
 * @details 依据 addr 求出符号下标 index，把该符号每个计数器槽位的 index 字段
 *          填好；对 count 非零的槽位重算 time_per_call = total_time / count，
 *          否则置 0；最后把「其它调用者」槽位（VMM_PROFILE_ARRAY_SIZE-1）的
 *          parent_index 标记为 VMM_PROFILE_OTHER_PARENT。
 */
static int cmd_profile_stat_update(void *data, const char *name, uint64_t addr)
{
    int                       i, count;
    struct vmm_profiler_stat *ptr   = data;
    uint32_t                  index = kallsyms_get_symbol_pos(addr, NULL, NULL);

    ptr += index;

    for (i = 0; i < VMM_PROFILE_ARRAY_SIZE; i++) {
        ptr->counter[i].index = index;
        count                 = arch_atomic_read(&ptr->counter[i].count);

        /* 计算平均每次调用耗时 time_per_call = 累计耗时 / 调用次数 */
        if (count) {
            arch_atomic64_write(&ptr->counter[i].time_per_call, udiv64(arch_atomic64_read(&ptr->counter[i].total_time), count));
        } else {
            arch_atomic64_write(&ptr->counter[i].time_per_call, 0);
        }
    }

    /* 将最后一个槽位标记为“其它调用者”聚合计数器 */
    ptr->counter[VMM_PROFILE_ARRAY_SIZE - 1].parent_index = VMM_PROFILE_OTHER_PARENT;

    return VMM_OK;
}

static const struct {
    char *name;
    int (*function)(void *, size_t, size_t);
} const filters[] = {
    {"count",       cmd_profile_count_cmp        },
    {"total_time",  cmd_profile_total_time_cmp   },
    {"single_time", cmd_profile_time_per_call_cmp},
    {"name",        cmd_profile_name_cmp         },
    {NULL,          NULL                         },
};

/**
 * @brief 将纳秒数换算成微秒并对 uint32_t 上限饱和
 * @param[in] count  以纳秒计的时间值
 * @return 超过 uint32_t 微秒上限时返回 0xffffffff，否则返回 count/1000
 */
static uint32_t ns_to_micros(uint64_t count)
{
    if (count > ((uint64_t)0xffffffff * 1000)) {
        return 0xffffffff;
    } else {
        return (uint32_t)udiv64(count, 1000);
    }
}

/**
 * @brief 处理 `profile dump [过滤方式]`：排序并打印统计明细
 * @param[in] cdev         接收输出文本的终端字符设备
 * @param[in] filter_mode  过滤方式字符串，可为 name/count/total_time/single_time；
 *                         为 NULL 时默认按 count 排序，非法值则打印用法并失败
 * @return 成功返回 VMM_OK；统计数组为空、性能分析器仍在运行、过滤方式非法
 *         时返回 VMM_ERR_FAIL
 *
 * @details 首次调用时通过 kallsyms_on_each_symbol() 回填统计数据（由静态变量
 *          cmd_profile_updated 缓存，避免重复回填），随后用对应的 `less` 比较器
 *          和 cmd_profile_swap() 做平滑排序，再逐符号逐计数器打印
 *          「父符号 -> 符号 次数/总次数 耗时/总耗时 平均/总平均」（单位微秒），
 *          无父符号的调用者显示为 `[other]`。
 *
 * @note cmd_profile_updated 为文件级静态缓存：dump 之后若符号表发生变化不会自动
 *       失效，仅在 profile start 时被重置为 FALSE。
 */
static int cmd_profile_dump(vmm_char_device_t *cdev, char *filter_mode)
{
    int index                                   = 0;
    int (*cmp_function)(void *, size_t, size_t) = cmd_profile_count_cmp;
    struct vmm_profiler_stat *stat_array        = vmm_profiler_get_stat_array();

    if (stat_array == NULL) {
        vmm_cdev_printf(cdev, "Profiler stat pointer is NULL\n");
        return VMM_ERR_FAIL;
    }

    if (vmm_profiler_isactive()) {
        vmm_cdev_printf(cdev, "Can't dump while profiler is active\n");
        return VMM_ERR_FAIL;
    }

    if (filter_mode != NULL) {
        cmp_function = NULL;

        while (filters[index].name) {
            if (strcmp(filter_mode, filters[index].name) == 0) {
                cmp_function = filters[index].function;
                break;
            }

            index++;
        }
    }

    if (cmp_function == NULL) {
        cmd_profile_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (!cmd_profile_updated) {
        kallsyms_on_each_symbol(cmd_profile_stat_update, stat_array);
        cmd_profile_updated = TRUE;
    }

    libsort_smoothsort(stat_array, 0, kallsyms_num_syms, cmp_function, cmd_profile_swap);

    for (index = 0; index < kallsyms_num_syms; index++) {
        int                       i;
        struct vmm_profiler_stat *ptr           = &stat_array[index];
        uint32_t                  total_count   = cmd_profile_compute_count(ptr);
        uint64_t                  time_per_call = cmd_profile_compute_time_per_call(ptr);
        uint64_t                  total_time    = cmd_profile_compute_total_time(ptr);

        for (i = 0; i < VMM_PROFILE_ARRAY_SIZE; i++) {
            vmm_profiler_counter_t *cnt   = &ptr->counter[i];
            uint32_t                count = arch_atomic_read(&cnt->count);

            if (count) {
                char name[KSYM_NAME_LEN], parent[KSYM_NAME_LEN];

                name[0] = name[KSYM_NAME_LEN - 1] = 0;
                parent[0] = parent[KSYM_NAME_LEN - 1] = 0;

                kallsyms_expand_symbol(kallsyms_get_symbol_offset(cnt->index), name);

                if (stat_array[index].counter[i].parent_index != VMM_PROFILE_OTHER_PARENT) {
                    kallsyms_expand_symbol(kallsyms_get_symbol_offset(cnt->parent_index), parent);
                } else {
                    strcpy(parent, "[other]");
                }

                vmm_cdev_printf(
                    cdev, "%30s -> %-30s %8u/%-8u %10u/%-10u %10u/%-10u\n", parent, name, count, total_count,
                    ns_to_micros(arch_atomic64_read(&cnt->total_time)), ns_to_micros(total_time),
                    ns_to_micros(arch_atomic64_read(&cnt->time_per_call)), ns_to_micros(time_per_call));
            }
        }
    }

    return VMM_OK;
}

/**
 * @brief 处理 "profile start"：清零统计更新标记并启动采样器
 * @param[in] cdev   输出用的字符设备（未使用）
 * @param[in] dummy  子命令参数（未使用）
 * @return 透传 `vmm_profiler_start()` 的返回值
 * @details `cmd_profile_updated` 置 FALSE 后，下一次 dump 会重新从采样器拉取统计。
 */
static int cmd_profile_start(vmm_char_device_t *cdev, char *dummy)
{
    cmd_profile_updated = FALSE;
    return vmm_profiler_start();
}

/**
 * @brief 处理 "profile stop"：停止采样器
 * @param[in] cdev   输出用的字符设备（未使用）
 * @param[in] dummy  子命令参数（未使用）
 * @return 透传 `vmm_profiler_stop()` 的返回值
 * @note 不清 `cmd_profile_updated`，因此 stop 之后仍可 dump 已缓存的统计。
 */
static int cmd_profile_stop(vmm_char_device_t *cdev, char *dummy)
{
    return vmm_profiler_stop();
}

/**
 * @brief profile 子命令表
 *
 * @details 以 { NULL, NULL } 结尾，`cmd_profile_exec()` 按名字线性匹配。
 */
static const struct {
    char *name;                                         /**< 子命令名，用户输入 argv[1] */
    int (*function)(vmm_char_device_t *, char *);       /**< 子命令处理函数 */
} const command[] = {
    {"help",   cmd_profile_help  },
    {"start",  cmd_profile_start },
    {"stop",   cmd_profile_stop  },
    {"status", cmd_profile_status},
    {"dump",   cmd_profile_dump  },
    {NULL,     NULL              },
};

/**
 * @brief profile 命令的入口：按子命令名分发到 command[] 中的处理函数
 *
 * @details 命令行用法为 `profile <subcommand> [param]`：argv[1] 与子命令表逐项
 *          整词比较，命中即以 (cdev, param) 调用其处理函数并透传返回值；
 *          argv[2] 仅在 argc==3 时作为 param 传入，其余子命令忽略该参数。
 *
 * @param[in] cdev  执行命令的字符设备，用于输出用法与统计
 * @param[in] argc  参数个数（含命令名本身）
 * @param[in] argv  参数数组，argv[0] 为 "profile"
 * @return 命中子命令时透传其返回值；参数过多或未匹配到子命令时打印用法并返回 VMM_ERR_FAIL
 *
 * @note argc>3 走 fail 分支；本函数在 argc<=1 时仍解引用 argv[1]，而命令管理器
 *       只填充 argv[0..argc-1]（argv 为未初始化栈数组），因此单独输入 "profile"
 *       会以未定义指针参与 strcmp。属代码层面问题，本批仅登记不改。
 */
static int cmd_profile_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    char *param = NULL;
    int   index = 0;

    if (argc > 3) {
        goto fail;
    }

    if (argc == 3) {
        param = argv[2];
    }

    while (command[index].name) {
        if (strcmp(argv[1], command[index].name) == 0) {
            return command[index].function(cdev, param);
        }

        index++;
    }

fail:
    cmd_profile_usage(cdev);
    return VMM_ERR_FAIL;
}

static vmm_command_t cmd_profile = {
    .name  = "profile",
    .desc  = "profile related commands",
    .usage = cmd_profile_usage,
    .exec  = cmd_profile_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 profile 命令
 * @return 透传 `vmm_command_manager_register_cmd(&cmd_profile)` 的返回值
 */
static int __init cmd_profile_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_profile);
}

/**
 * @brief 模块退出：从命令管理器注销 profile 命令
 * @details 注销静态对象 `cmd_profile`，不释放其内存。
 */
static void __exit cmd_profile_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_profile);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
