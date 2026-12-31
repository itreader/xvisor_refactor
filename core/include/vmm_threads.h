/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file vmm_threads.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hypervisor 线程管理接口
 *
 * @details 每个 Hypervisor 线程绑定一个孤儿 VCPU，线程入口函数在该
 *          VCPU 上下文中执行；线程的启动、停止、休眠和唤醒分别对应
 *          其 VCPU 的踢醒、复位、暂停和恢复操作。
 */
#ifndef __VMM_THREADS_H__
#define __VMM_THREADS_H__

#include <vmm_manager.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 线程最高优先级，取值同 VMM_VCPU_MAX_PRIORITY */
#define VMM_THREAD_MAX_PRIORITY    VMM_VCPU_MAX_PRIORITY

/** @brief 线程最低优先级，取值同 VMM_VCPU_MIN_PRIORITY */
#define VMM_THREAD_MIN_PRIORITY    VMM_VCPU_MIN_PRIORITY

/** @brief 线程默认优先级，取值同 VMM_VCPU_DEF_PRIORITY */
#define VMM_THREAD_DEF_PRIORITY    VMM_VCPU_DEF_PRIORITY

/** @brief 线程默认时间片（纳秒），取值同 VMM_VCPU_DEF_TIME_SLICE */
#define VMM_THREAD_DEF_TIME_SLICE  VMM_VCPU_DEF_TIME_SLICE

/** @brief 线程默认截止时间（纳秒），取值同 VMM_VCPU_DEF_DEADLINE */
#define VMM_THREAD_DEF_DEADLINE    VMM_VCPU_DEF_DEADLINE

/** @brief 线程默认周期（纳秒），取值同 VMM_VCPU_DEF_PERIODICITY */
#define VMM_THREAD_DEF_PERIODICITY VMM_VCPU_DEF_PERIODICITY

/**
 * @brief 线程生命周期状态
 *
 * 由线程所绑定 VCPU 的调度状态转换而来。
 */
enum vmm_thread_states {
    VMM_THREAD_STATE_CREATED  = 0, /**< 已创建（VCPU 处于复位状态） */
    VMM_THREAD_STATE_RUNNING  = 1, /**< 运行中（VCPU 就绪或正在运行） */
    VMM_THREAD_STATE_SLEEPING = 2, /**< 休眠中（VCPU 已暂停） */
    VMM_THREAD_STATE_STOPPED  = 3  /**< 已停止（VCPU 已停止） */
};

/**
 * @brief Hypervisor 线程
 *
 * 描述运行在孤儿 VCPU 上的线程，包括入口函数、私有数据以及
 * 调度所用的时间片、截止时间和周期。
 */
typedef struct vmm_thread {
    double_list_t head;              /**< 活动线程链表节点 */
    vmm_vcpu_t   *vcpu_on_thread;    /**< 线程绑定的孤儿 VCPU */
    int (*thread_func)(void *udata); /**< 线程入口函数，udata 为 tdata */
    void    *tdata;                  /**< 传给线程入口函数的私有数据 */
    int      thread_ret_value;       /**< 线程入口函数的返回值 */
    uint64_t thread_nanoseconds;     /**< 线程时间片（纳秒） */
    uint64_t thread_deadline;        /**< 线程截止时间（纳秒），不小于时间片 */
    uint64_t thread_periodicity;     /**< 线程周期（纳秒），不小于截止时间 */
} vmm_thread_t;

/**
 * @brief 启动线程
 *
 * 通过踢醒线程绑定的 VCPU 使其进入调度。
 *
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；thread_info 为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 踢醒操作的错误码
 */
int vmm_threads_start(vmm_thread_t *thread_info);

/**
 * @brief 停止线程
 *
 * 复位线程绑定的 VCPU。
 *
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；thread_info 为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 复位操作的错误码
 */
int vmm_threads_stop(vmm_thread_t *thread_info);

/**
 * @brief 使线程休眠
 *
 * 暂停线程绑定的 VCPU。
 *
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；thread_info 为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 暂停操作的错误码
 */
int vmm_threads_sleep(vmm_thread_t *thread_info);

/**
 * @brief 唤醒休眠的线程
 *
 * 恢复线程绑定的 VCPU。
 *
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；thread_info 为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 恢复操作的错误码
 */
int vmm_threads_wakeup(vmm_thread_t *thread_info);

/**
 * @brief 获取线程 ID
 *
 * @param thread_info 线程指针
 * @return 线程 ID（即其 VCPU 的 ID）；thread_info 为空时返回 0
 */
uint32_t vmm_threads_get_id(vmm_thread_t *thread_info);

/**
 * @brief 获取线程优先级
 *
 * @param thread_info 线程指针
 * @return 线程优先级（即其 VCPU 的优先级）；thread_info 为空时返回 0
 */
uint8_t vmm_threads_get_priority(vmm_thread_t *thread_info);

/**
 * @brief 获取线程名称
 *
 * @param dst 接收名称的缓冲区，长度至少为 VMM_FIELD_NAME_SIZE
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；dst 或 thread_info 为空时返回 VMM_ERR_FAIL
 */
int vmm_threads_get_name(char *dst, vmm_thread_t *thread_info);

/**
 * @brief 获取线程状态
 *
 * 将 VCPU 状态映射为线程状态：复位对应 CREATED，就绪/运行对应
 * RUNNING，暂停对应 SLEEPING，停止对应 STOPPED。
 *
 * @param thread_info 线程指针
 * @return 状态值（enum vmm_thread_states）；thread_info 为空或
 *         VCPU 状态未知时返回 -1
 */
int vmm_threads_get_state(vmm_thread_t *thread_info);

/**
 * @brief 获取线程当前所在的主机 CPU
 *
 * @param thread_info 线程指针
 * @param host_cpu 输出主机 CPU 编号
 * @return VMM_OK 表示成功；任一参数为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 查询操作的错误码
 */
int vmm_threads_get_hcpu(vmm_thread_t *thread_info, uint32_t *host_cpu);

/**
 * @brief 将线程迁移到指定主机 CPU
 *
 * @param thread_info 线程指针
 * @param host_cpu 目标主机 CPU 编号
 * @return VMM_OK 表示成功；thread_info 为空时返回 VMM_ERR_FAIL；
 *         否则返回 VCPU 迁移操作的错误码
 */
int vmm_thread_set_hcpu(vmm_thread_t *thread_info, uint32_t host_cpu);

/**
 * @brief 获取线程的 CPU 亲和性掩码
 *
 * @param thread_info 线程指针
 * @return 亲和性掩码指针；thread_info 为空时返回 NULL
 */
const vmm_cpumask_t *vmm_threads_get_affinity(vmm_thread_t *thread_info);

/**
 * @brief 设置线程的 CPU 亲和性
 *
 * 先将亲和性掩码与在线 CPU 掩码求交集校验，交集为空则拒绝；
 * 随后先绑定全部在线 CPU，再设置目标掩码。
 *
 * @param thread_info 线程指针
 * @param cpu_mask 目标 CPU 亲和性掩码
 * @return VMM_OK 表示成功；参数为空返回 VMM_ERR_FAIL；掩码与在线
 *         CPU 无交集返回 VMM_ERR_INVALID；否则返回 VCPU 亲和性
 *         设置的错误码
 */
int vmm_threads_set_affinity(vmm_thread_t *thread_info, const vmm_cpumask_t *cpu_mask);

/**
 * @brief 根据线程 ID 查找线程
 *
 * @param thread_id 线程 ID（即其 VCPU 的 ID）
 * @return 匹配的线程指针；未找到时返回 NULL
 */
vmm_thread_t *vmm_threads_id2thread(uint32_t thread_id);

/**
 * @brief 根据索引查找线程
 *
 * @param index 线程在活动链表中的索引，从 0 开始
 * @return 对应线程指针；index 为负数或越界时返回 NULL
 */
vmm_thread_t *vmm_threads_index2thread(int index);

/**
 * @brief 获取线程数量
 * @return 当前活动线程数量
 */
uint32_t vmm_threads_count(void);

/**
 * @brief 创建具有明确截止时间和周期的线程
 *
 * 创建一个绑定孤儿 VCPU 的线程。时间片为 0 时线程结构体保存的值
 * 会取默认时间片，但孤儿 VCPU 创建要求时间片非 0，因此时间片为 0
 * 时创建失败。截止时间小于时间片、周期小于截止时间时，按较大值
 * 修正后保存在线程结构体中。
 *
 * @param thread_name 线程名称，不能为空
 * @param thread_fn 线程入口函数，不能为空；返回 int 作为线程返回值
 * @param thread_data 传给线程入口函数的私有数据，可为 NULL
 * @param thread_priority 线程优先级，须在 VMM_THREAD_MIN_PRIORITY 与
 *                        VMM_THREAD_MAX_PRIORITY 之间
 * @param thread_nsecs 线程时间片（纳秒），必须非 0
 * @param thread_deadline 线程截止时间（纳秒），小于时间片时按时间片处理
 * @param thread_periodicity 线程周期（纳秒），小于截止时间时按截止时间处理
 * @return 新建线程指针；参数无效、优先级越界或资源不足时返回 NULL
 */
vmm_thread_t *vmm_threads_create_rt(
    const char *thread_name, int (*thread_fn)(void *udata), void *thread_data, uint8_t thread_priority, uint64_t thread_nsecs,
    uint64_t thread_deadline, uint64_t thread_periodicity);

/**
 * @brief 创建一个新线程
 *
 * 以时间片的 10 倍作为截止时间、时间片的 100 倍作为周期，
 * 调用 vmm_threads_create_rt 创建线程。
 *
 * @param thread_name 线程名称，不能为空
 * @param thread_fn 线程入口函数，不能为空；返回 int 作为线程返回值
 * @param thread_data 传给线程入口函数的私有数据，可为 NULL
 * @param thread_priority 线程优先级，须在 VMM_THREAD_MIN_PRIORITY 与
 *                        VMM_THREAD_MAX_PRIORITY 之间
 * @param thread_nsecs 线程时间片（纳秒），必须非 0
 * @return 新建线程指针；参数无效、优先级越界或资源不足时返回 NULL
 */
static inline vmm_thread_t *vmm_threads_create(
    const char *thread_name, int (*thread_fn)(void *udata), void *thread_data, uint8_t thread_priority, uint64_t thread_nsecs)
{
    return vmm_threads_create_rt(thread_name, thread_fn, thread_data, thread_priority, thread_nsecs, thread_nsecs * 10, thread_nsecs * 100);
}

/**
 * @brief 销毁线程
 *
 * 从活动线程链表摘除线程、销毁其孤儿 VCPU 并释放线程结构体；
 * 若孤儿 VCPU 销毁失败则直接返回错误码，不再释放结构体。
 *
 * @param thread_info 线程指针
 * @return VMM_OK 表示成功；thread_info 为空返回 VMM_ERR_FAIL；
 *         否则返回孤儿 VCPU 销毁操作的错误码
 */
int vmm_threads_destroy(vmm_thread_t *thread_info);

/**
 * @brief 初始化线程子系统
 *
 * 清零线程控制结构，并从设备树 chosen 节点的 affinity 属性读取
 * 默认 CPU 亲和性（忽略超出 CONFIG_CPU_COUNT 的项），最后初始化
 * 锁和活动线程链表。
 *
 * @return VMM_OK
 */
int vmm_threads_init(void);

#endif /* __VMM_THREADS_H__ */
