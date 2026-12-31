/**
 * @file drivers/include/linux/pm_runtime.h
 * @brief 中文简要说明
 */
/*
 * pm_runtime.h - Device run-time power management helper functions.
 *
 * Copyright (C) 2009 Rafael J. Wysocki <rjw@sisk.pl>
 *
 * This file is released under the GPLv2.
 */

/**
 * @file pm_runtime.h
 * @author Rafael J. Wysocki (rjw@sisk.pl)
 * @brief 设备运行时电源管理（runtime PM）的请求标志与驱动侧内联入口
 *
 * @details 本文件从 Linux 内核移植，是"驱动侧调用运行时 PM"的唯一门面：真正的
 *          状态机实现（`__pm_runtime_idle()`、`__pm_runtime_suspend()`、
 *          `__pm_runtime_resume()`、`__pm_runtime_set_status()`、
 *          `__pm_runtime_disable()`、`__pm_runtime_use_autosuspend()`、
 *          `pm_schedule_suspend()`、`pm_runtime_barrier()` 等）在 PM core 里，
 *          本仓源码树不含该实现文件，`drivers/base/` 下没有 `power/runtime.c`，
 *          因此这些符号只有 extern 声明或退化桩。文件内容分三段：
 *          第一段是 rpmflags 参数的 `RPM_*` 标志位；
 *          第二段是 `CONFIG_PM_RUNTIME` 打开时的外部符号声明加上一批直接读写
 *          `dev->power` 各字段的内联（使用计数、状态查询、last_busy 时间戳）；
 *          第三段是同名内联的退化桩；两段之外还有一组与配置无关的薄封装，
 *          它们只负责把 `RPM_ASYNC`、`RPM_NOWAIT`、`RPM_GET_PUT`、`RPM_AUTO`
 *          这几个位组合好再转调 `__pm_*`。
 *          按职责可把接口分为六类：
 *          - 使用计数：pm_runtime_get_noresume() 与 pm_runtime_put_noidle() 只加/减
 *            usage_count 而不触发任何动作；pm_runtime_get()、pm_runtime_get_sync()、
 *            pm_runtime_put() 系列带 `RPM_GET_PUT`，一次调用同时改计数并请求状态迁移。
 *          - 同步请求：pm_runtime_idle()、pm_runtime_suspend()、pm_runtime_resume()
 *            以 rpmflags 为 0 转调，会等待回调执行完毕。
 *          - 异步请求：pm_request_idle()、pm_request_resume()、
 *            pm_request_autosuspend() 带 `RPM_ASYNC`，只把请求投递给 PM core 的工作队列。
 *          - 延迟与屏障：pm_schedule_suspend() 按毫秒延迟安排挂起，
 *            pm_runtime_barrier() 等待某设备上已排队的请求全部结束，
 *            pm_runtime_mark_last_busy() 把 last_busy 刷成当前 jiffies 以重新起算自动挂起计时。
 *          - 自动挂起：pm_runtime_autosuspend() 与 pm_runtime_put_autosuspend()、
 *            pm_runtime_put_sync_autosuspend()、pm_request_autosuspend() 带 `RPM_AUTO`，
 *            使用 autosuspend_delay 而不是立即挂起；
 *            pm_runtime_use_autosuspend()、pm_runtime_dont_use_autosuspend()、
 *            pm_runtime_set_autosuspend_delay() 与 pm_runtime_autosuspend_expiration()
 *            负责开关、设置延迟和查询到期时刻。
 *          - 使能与回调：pm_runtime_enable()、pm_runtime_disable() 增减 disable_depth，
 *            pm_runtime_allow()、pm_runtime_forbid() 控制是否允许用户态接口触发，
 *            pm_runtime_no_callbacks() 声明设备无运行时 PM 回调，
 *            pm_generic_runtime_idle()、pm_generic_runtime_suspend()、
 *            pm_generic_runtime_resume() 是回调缺失时总线层使用的通用实现，
 *            pm_runtime_irq_safe() 声明可在中断上下文调用。
 *          `CONFIG_PM_RUNTIME` 关闭时（本仓当前构建即如此，没有任何配置项打开它）这些
 *          入口退化成"什么都不做/直接给固定结果"的桩：resume 类恒返回 1 表示按成功处理，
 *          idle 与 suspend 类恒返回 `-ENOSYS` 表示运行时 PM 不可用，
 *          设置状态与屏障类恒返回 0，autosuspend 到期时刻恒为 0，
 *          所有查询类恒返回 false，返回 void 的桩是空实现。
 *          关于 `SET_RUNTIME_PM_OPS`、`SET_SYSTEM_SLEEP_PM_OPS` 一类回调表组装宏的分工：
 *          原 Linux 把它们放在 `<linux/pm.h>` 里填充 `struct dev_pm_ops` 的
 *          runtime_idle、runtime_suspend、runtime_resume 与系统睡眠回调字段，
 *          与本文件的"运行时请求入口"互不重叠；本仓的 `pm.h` 只是占位文件，
 *          既没有 `struct dev_pm_ops` 也没有这两个宏（全树仅在 `drivers/i2c/i2c-core.c`
 *          的 `#if 0` 块里出现过一次 `SET_RUNTIME_PM_OPS`），
 *          所以这里的 `pm_generic_runtime_*` 实际只是声明与桩，无回调表可挂。
 *          命名需特别注意：本文件的 `RPM_ASYNC`、`RPM_NOWAIT`、`RPM_GET_PUT`、`RPM_AUTO`
 *          是"请求标志位"，而 `<linux/pm.h>` 的 RPM_ACTIVE、RPM_RESUMING、RPM_SUSPENDED、
 *          RPM_SUSPENDING 是"设备运行时状态"，`RPM_REQ_*` 是"待处理的请求类型"，
 *          三者共用 RPM 前缀但含义完全不同。
 *
 * @note 本仓的 `struct device` 由 `<linux/device.h>` 里的宏映射到 `vmm_device`，
 *       而 `vmm_device` 并没有 power 成员（无 usage_count、runtime_status、disable_depth、
 *       child_count、ignore_children、run_wake、no_callbacks、last_busy 等字段），
 *       且本树未定义 `ACCESS_ONCE`，`__pm_*` 与 `pm_generic_runtime_*` 也无实现，
 *       故 `CONFIG_PM_RUNTIME` 打开的那一段内联在当前源码树里无法编译，
 *       实际生效的始终是退化桩那一段。属代码现状，本批仅登记不改。
 */

#ifndef _LINUX_PM_RUNTIME_H
#define _LINUX_PM_RUNTIME_H

#include <linux/device.h>
#include <linux/notifier.h>
#include <linux/pm.h>

#include <linux/jiffies.h>

/** @name 运行时 PM 的请求标志位（rpmflags 参数的按位取值）
 *  @{
 */
#define RPM_ASYNC 0x01                 /**< 请求异步执行：只把请求排入队列，不等待回调完成 */
#define RPM_NOWAIT                                                                                                                                   \
    0x02               /**< 同一设备上有并发的状态变更正在执行时不等待                                                                                                  \
               请求立即返回 */
#define RPM_GET_PUT                                                                                                                                  \
    0x04               /**< 本次调用同时递增或递减                                                                                                    \
               usage_count 使用计数 */
#define RPM_AUTO 0x08  /**< 挂起请求使用 autosuspend_delay 延迟，而不是立即挂起 */
/**@}*/

#ifdef CONFIG_PM_RUNTIME

/**
 * @brief 运行时 PM 专用的有序工作队列（PM core 内部使用）
 *
 * @details PM core 把 `pm_request_*` 一类的异步请求排进本队列，由工作项串行处理，
 *          从而保证同一设备的状态迁移按提交顺序执行；驱动侧一般只读取、不创建。
 *          实体在 PM core 的运行时实现里，本仓源码树没有对应 `.c`。
 *
 * @note 本符号只在 `CONFIG_PM_RUNTIME` 打开的分支声明，退化桩那一段没有同名定义，
 *       因此关闭运行时 PM 时任何引用 `pm_wq` 的代码都会编译失败。属代码现状，
 *       本批仅登记不改。
 */
extern struct workqueue_struct *pm_wq;

/**
 * @brief 请求设备进入空闲状态的内部入口
 *
 * @details 检查 usage_count 是否已降到 0，若是则触发设备所属总线的 runtime_idle()
 *          回调（必要时继续挂起）；`RPM_ASYNC` 表示只把请求排入 pm_wq 后立即返回，
 *          `RPM_NOWAIT` 表示已有并发的状态变更时不再等待而直接放弃，
 *          `RPM_GET_PUT` 表示在请求前先减 1 使用计数。本文件里的 pm_runtime_idle()、
 *          pm_request_idle()、pm_runtime_put()、pm_runtime_put_sync() 都转调本入口，
 *          差别只在传入的 rpmflags。
 *
 * @param[in] dev      要请求进入空闲状态的设备
 * @param[in] rpmflags `RPM_ASYNC`、`RPM_NOWAIT`、`RPM_GET_PUT`、`RPM_AUTO` 的按位组合
 *
 * @return 请求被执行或设备已处于目标状态返回 0；请求被并发状态变更抢先而放弃返回
 *         `-EAGAIN`；回调失败或状态不允许返回其它负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 `-ENOSYS`。
 *       属代码现状，本批仅登记不改。
 */
extern int      __pm_runtime_idle(struct device *dev, int rpmflags);

/**
 * @brief 请求设备挂起的内部入口
 *
 * @details 在 usage_count 为 0 且子设备均已挂起的前提下调用总线的 runtime_suspend()
 *          回调，并把 runtime_status 迁移到 RPM_SUSPENDED；带 `RPM_AUTO` 时改为按
 *          autosuspend_delay 计算延迟，通过 pm_schedule_suspend() 排队而不是立即挂起。
 *          pm_runtime_suspend()、pm_runtime_autosuspend()、pm_request_autosuspend()、
 *          pm_runtime_put_autosuspend()、pm_runtime_put_sync_suspend()、
 *          pm_runtime_put_sync_autosuspend() 都转调本入口。
 *
 * @param[in] dev      要请求挂起的设备
 * @param[in] rpmflags `RPM_ASYNC`、`RPM_NOWAIT`、`RPM_GET_PUT`、`RPM_AUTO` 的按位组合
 *
 * @return 挂起成功或已处于挂起状态返回 0；本次因 `RPM_AUTO` 只安排了延迟返回 1；
 *         设备仍在使用中或正在挂起返回负错误码（如 `-EAGAIN`、`-EBUSY`）
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 `-ENOSYS`。
 *       属代码现状，本批仅登记不改。
 */
extern int      __pm_runtime_suspend(struct device *dev, int rpmflags);

/**
 * @brief 请求设备恢复（唤醒到工作状态）的内部入口
 *
 * @details 把 runtime_status 从 RPM_SUSPENDED 迁移到 RPM_RESUMING，调用总线的
 *          runtime_resume() 回调，成功后置为 RPM_ACTIVE；父设备会先被恢复。
 *          `RPM_ASYNC` 只排队并立即返回，`RPM_GET_PUT` 表示在恢复前先加 1 使用计数。
 *          pm_runtime_resume()、pm_request_resume()、pm_runtime_get()、
 *          pm_runtime_get_sync() 都转调本入口。
 *
 * @param[in] dev      要恢复的设备
 * @param[in] rpmflags `RPM_ASYNC`、`RPM_NOWAIT`、`RPM_GET_PUT` 的按位组合
 *
 * @return 已处于 RPM_ACTIVE 返回 0；本次调用真正把状态迁移到 RPM_ACTIVE 返回 1；
 *         正在恢复中返回 `-EINPROGRESS`，回调失败返回其它负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 1，即"视为成功但没有
 *       任何动作"。属代码现状，本批仅登记不改。
 */
extern int      __pm_runtime_resume(struct device *dev, int rpmflags);

/**
 * @brief 安排 delay 毫秒后对设备执行自动挂起
 *
 * @details 把挂起请求作为延迟工作项排入 pm_wq；若在延迟期间 usage_count 变为非 0，
 *          或 last_busy 时间戳被 pm_runtime_mark_last_busy() 刷新，
 *          则排队会被取消。`__pm_runtime_suspend()` 带 `RPM_AUTO` 时最终也走本入口。
 *
 * @param[in] dev   要安排延迟挂起的设备
 * @param[in] delay 挂起延迟，单位毫秒；为 0 表示尽快执行
 *
 * @return 成功排队返回 0；设备不可挂起（使用中、已禁用或已有排队请求）返回负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 `-ENOSYS`。
 *       属代码现状，本批仅登记不改。
 */
extern int      pm_schedule_suspend(struct device *dev, uint32_t delay);
/**
 * @brief 直接设置设备运行时 PM 状态的内部入口
 *
 * @details 不做任何回调调用，只把 runtime_status 改成指定值并相应维护父设备的
 *          child_count 计数；用于探测阶段或状态与实际不一致时的"对账"，
 *          例如驱动自己已上电后调用 pm_runtime_set_active() 声明为已激活。
 *
 * @param[in] dev    要改变运行时状态的设备
 * @param[in] status 新状态，取 pm.h 头文件里的 RPM_ACTIVE 或 RPM_SUSPENDED
 *
 * @return 状态设置成功返回 0；设备有请求正在处理或状态非法返回负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 0（不做任何事）。
 *       属代码现状，本批仅登记不改。
 */
extern int      __pm_runtime_set_status(struct device *dev, uint32_t status);

/**
 * @brief 等待某设备上所有已排队的运行时 PM 请求结束
 *
 * @details 反复处理 pm_wq 中面向该设备的挂起/恢复工作项，直到队列里没有针对它的
 *          未完成请求为止；用于在读取配置空间等敏感操作前把异步请求"排空"，
 *          如 drivers/pci/pci.c 的 pci_config_pm_runtime_get() 在 pm_runtime_get_noresume()
 *          之后调用本接口。
 *
 * @param[in] dev 要等待其排队请求结束的设备
 *
 * @return 队列已排空返回 0；等待期间发现设备状态仍不允许返回负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 0。
 *       属代码现状，本批仅登记不改。
 */
extern int      pm_runtime_barrier(struct device *dev);

/**
 * @brief 打开一个设备的运行时 PM 支持
 *
 * @details 把 disable_depth 减 1（降到 0 时运行时 PM 才真正生效），
 *          并在计数归零时按需重新计算 idle 计时。探测函数在成功初始化设备后
 *          必须调用它，否则 pm_runtime_suspended() 一类的查询恒为假。
 *
 * @param[in] dev 要启用运行时 PM 的设备
 */
extern void     pm_runtime_enable(struct device *dev);

/**
 * @brief 关闭一个设备的运行时 PM 支持的内部入口
 *
 * @details 把 disable_depth 加 1；check_resume 为真时，如果设备当前仍是激活态，
 *          会尝试同步挂起一次，以免禁用后设备停留在非预期状态。
 *          驱动卸载路径上的 pm_runtime_disable() 以真值转调本入口。
 *
 * @param[in] dev          要禁用运行时 PM 的设备
 * @param[in] check_resume 是否在禁用前检查并挂起仍处激活态的设备
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时的桩形参名写作 c（与声明处的
 *       check_resume 不一致）且忽略该参数。属代码现状，本批仅登记不改。
 */
extern void     __pm_runtime_disable(struct device *dev, bool check_resume);

/**
 * @brief 允许对设备做运行时电源控制（含自动挂起）
 *
 * @details 与 pm_runtime_forbid() 相反：撤掉"不做自动挂起"的标记，并释放 forbid 时
 *          额外占住的那份使用计数，使设备重新参与运行时 PM 的断电决策。
 *
 * @param[in] dev 要恢复运行时 PM 控制权的设备
 */
extern void     pm_runtime_allow(struct device *dev);

/**
 * @brief 禁止对设备做运行时电源控制（含自动挂起）
 *
 * @details 给设备打上"不做自动挂起"的标记，并额外占住一份使用计数，
 *          于是使用计数永不归零、PM core 不会再为它安排挂起；
 *          用于调试或必须常开的设备，需与 pm_runtime_allow() 成对使用。
 *
 * @param[in] dev 要禁止运行时 PM 控制权的设备
 */
extern void     pm_runtime_forbid(struct device *dev);
/**
 * @brief 设备未提供 runtime_idle() 回调时的通用实现
 *
 * @details 总线类型在驱动没有填 runtime_idle 字段时使用本函数（配合
 *          SET_RUNTIME_PM_OPS 一类的回调表组装宏），其语义是"空闲后请求挂起"，
 *          即转调 pm_request_idle() 走异步挂起。
 *
 * @param[in] dev 进入空闲状态的设备
 *
 * @return 挂起请求提交成功返回 0，否则返回负错误码
 *
 * @note 只有声明、本仓无定义，且本仓没有 struct dev_pm_ops 与
 *       SET_RUNTIME_PM_OPS 宏，故本函数当前无处可挂；运行时 PM 关闭时同名内联
 *       恒返回 0。属代码现状，本批仅登记不改。
 */
extern int      pm_generic_runtime_idle(struct device *dev);

/**
 * @brief 设备未提供 runtime_suspend() 回调时的通用实现
 *
 * @details 让总线层的通用挂起动作生效（不做设备私有的下电动作），
 *          驱动只需注册 runtime_resume() 或完全不注册运行时回调时用它占位，
 *          例如 drivers/i2c/i2c-core.c 里被 `#if 0` 屏蔽的回调表就填了本符号。
 *
 * @param[in] dev 要挂起的设备
 *
 * @return 挂起成功返回 0；需要设备私有挂起动作或出错时返回负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 0。
 *       属代码现状，本批仅登记不改。
 */
extern int      pm_generic_runtime_suspend(struct device *dev);

/**
 * @brief 设备未提供 runtime_resume() 回调时的通用实现
 *
 * @details 与 pm_generic_runtime_suspend() 配对，只做总线层的通用上电/恢复动作，
 *          不回调驱动私有实现。
 *
 * @param[in] dev 要恢复的设备
 *
 * @return 恢复成功返回 0，否则返回负错误码
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 0。
 *       属代码现状，本批仅登记不改。
 */
extern int      pm_generic_runtime_resume(struct device *dev);

/**
 * @brief 声明设备没有任何运行时 PM 回调
 *
 * @details 把 no_callbacks 标记置位，此后 PM core 只维护 usage_count 与
 *          runtime_status，不再调用 runtime_idle/suspend/resume 三个回调；
 *          适用于纯软件设备或电源由父设备统一管理的设备。
 *          配合 pm_runtime_callbacks_present() 查询。
 *
 * @param[in] dev 要声明无运行时回调的设备
 */
extern void     pm_runtime_no_callbacks(struct device *dev);

/**
 * @brief 声明可在中断上下文中对该设备做运行时 PM 操作
 *
 * @details 置位 irq_safe 标记后，PM core 会用自旋锁而不是互斥锁保护该设备的电源
 *          状态，并在使用计数归零时连带增加父设备的计数，从而允许驱动在中断处理里
 *          安全地调用 pm_runtime_get_sync() 一类的同步接口。
 *
 * @param[in] dev 要声明为中断安全的设备
 */
extern void     pm_runtime_irq_safe(struct device *dev);

/**
 * @brief 打开或关闭设备自动挂起的内部入口
 *
 * @details 设置 use_autosuspend 标记：为真时 pm_runtime_put() 一类的放电动作会按
 *          autosuspend_delay 延迟执行，为假时立即请求挂起。
 *          带 `RPM_AUTO` 的请求只在打开自动挂起时才按延迟处理。
 *
 * @param[in] dev 要改变自动挂起开关的设备
 * @param[in] use 为真表示启用自动挂起，为假表示关闭
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时的桩不做任何事。
 *       属代码现状，本批仅登记不改。
 */
extern void     __pm_runtime_use_autosuspend(struct device *dev, bool use);

/**
 * @brief 设置设备的自动挂起延迟
 *
 * @details 写入 autosuspend_delay（毫秒），最后一次 busy 时间戳加上该延迟即为
 *          自动挂起的到期时刻，可由 pm_runtime_autosuspend_expiration() 查询。
 *
 * @param[in] dev   要设置自动挂起延迟的设备
 * @param[in] delay 自动挂起延迟，单位毫秒；负值表示不自动挂起
 */
extern void     pm_runtime_set_autosuspend_delay(struct device *dev, int delay);

/**
 * @brief 查询设备自动挂起的到期时刻
 *
 * @details 仅当设备已启用自动挂起、处于挂起状态且 usage_count 为 0 时，
 *          返回 last_busy 加上 autosuspend_delay 得到的 jiffies 时刻，
 *          供延迟工作与调度决策使用。
 *
 * @param[in] dev 要查询自动挂起到期时刻的设备
 *
 * @return 到期时刻（以 jiffies 计）；设备未启用自动挂起或不宜挂起时返回 0
 *
 * @note 只有声明、本仓无定义；运行时 PM 关闭时同名内联恒返回 0。
 *       属代码现状，本批仅登记不改。
 */
extern uint64_t pm_runtime_autosuspend_expiration(struct device *dev);

/**
 * @brief 累计统计设备"处于挂起的最大时长"
 *
 * @details PM core 在设备每次挂起后用本次挂起时长 delta_ns 更新
 *          max_time_suspended_ns 统计量，供功耗分析与调度器估算唤醒代价。
 *
 * @param[in] dev      要更新统计量的设备
 * @param[in] delta_ns 本次挂起持续的时间，单位纳秒
 *
 * @note 该接口只有 extern 声明：本仓无定义，且 `CONFIG_PM_RUNTIME` 关闭的那一段
 *       退化桩里也没有它的同名内联（同段的 `pm_runtime_autosuspend_expiration()`
 *       等都有桩），因此无论开关如何，调用它都会链接失败。属代码现状，本批仅登记不改。
 */
extern void     pm_runtime_update_max_time_suspended(struct device *dev, int64_t delta_ns);

/**
 * @brief 判断设备的子设备是否都可视为已挂起
 *
 * @details 只要 ignore_children 字段置位（父设备不必等子设备，如某些 PCI 桥），
 *          或 child_count 原子计数为 0，就认为子设备一侧不阻碍挂起；
 *          PM core 在挂起父设备前用本判断确认没有子设备仍依赖父设备供电。
 *
 * @param[in] dev 要检查其子设备状态的设备
 *
 * @return 子设备可视为全部挂起返回 true，仍有未挂起的子设备返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本实现读 dev->power 的 ignore_children 与 child_count 字段，而本仓
 *       struct device（映射到 vmm_device）没有 power 成员，且 child_count 需按
 *       原子量读取。属代码现状，本批仅登记不改。
 */
static inline bool pm_children_suspended(struct device *dev)
{
    return dev->power.ignore_children || !atomic_read(&dev->power.child_count);
}

/**
 * @brief 只增加设备的使用计数，不请求恢复（不唤醒设备）
 *
 * @details 对 usage_count 做原子加 1，既不排 resume 请求也不调用总线的
 *          runtime_resume() 回调，因此适用于"调用方确信设备已在工作中、
 *          只想临时阻止它被自动挂起"的场景，如
 *          drivers/pci/pci.c 的 pci_config_pm_runtime_get() 读配置空间前的做法。
 *          与之配对的是 pm_runtime_put_noidle()，两者都只动计数、不动状态。
 *
 * @param[in] dev 要增加使用计数的设备
 *
 * @note 运行时 PM 关闭时的桩是空实现，计数不会变化，配对使用也不会失衡。
 *       本实现依赖 dev->power 的 usage_count 字段，本仓设备结构无该成员。
 *       属代码现状，本批仅登记不改。
 */
static inline void pm_runtime_get_noresume(struct device *dev)
{
    atomic_inc(&dev->power.usage_count);
}

/**
 * @brief 只减少设备的使用计数，不请求进入空闲状态
 *
 * @details 用 atomic_add_unless 在计数不等于 0 时减 1，从而保证计数不会被减成负数；
 *          本函数不会在计数归零时触发 runtime_idle() 回调，也不会安排挂起，
 *          因此只能与 pm_runtime_get_noresume() 配对使用，
 *          或在驱动自己已经显式请求过挂起/恢复时使用。
 *
 * @param[in] dev 要减少使用计数的设备
 *
 * @note atomic_add_unless 的返回值（本次是否真的减了）被丢弃，调用方无法据此判断
 *       计数原本是否为 0；计数已为 0 时本函数静默返回。属代码现状，本批仅登记不改。
 */
static inline void pm_runtime_put_noidle(struct device *dev)
{
    atomic_add_unless(&dev->power.usage_count, -1, 0);
}

/**
 * @brief 读取设备的"可用运行时 PM 唤醒系统"标记
 *
 * @details run_wake 字段表示该设备不仅由运行时 PM 管理，而且被允许在挂起状态下
 *          把系统唤醒（例如网卡收到魔术包、USB 检测到插入）；
 *          drivers/pci/pci-driver.c 的 pci_dev_run_wake() 会逐层查询父设备，
 *          最终通过本接口读取设备上的标记。
 *
 * @param[in] dev 要查询唤醒能力的设备
 *
 * @return 设备被标记为可用运行时 PM 唤醒返回 true，否则返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本实现读 dev->power 的 run_wake 字段，本仓设备结构无 power 成员。
 *       属代码现状，本批仅登记不改。
 */
static inline bool device_run_wake(struct device *dev)
{
    return dev->power.run_wake;
}

/**
 * @brief 设置设备的"可用运行时 PM 唤醒系统"标记
 *
 * @details 把 run_wake 字段直接写成 enable，与 device_run_wake() 配对；
 *          由总线的设置唤醒接口（如 PCI 的 pci_pm_runtime_set_wake 一类逻辑）
 *          在确认设备硬件支持唤醒后调用。
 *
 * @param[in] dev    要设置唤醒标记的设备
 * @param[in] enable 为真表示允许该设备用运行时 PM 唤醒系统，为假表示取消允许
 *
 * @note 本函数只是无锁的直接赋值，既不校验设备是否真的具备唤醒能力，
 *       也不检查 enable 参数的取值合法性；运行时 PM 关闭时的桩会忽略两个形参、
 *       什么都不做。属代码现状，本批仅登记不改。
 */
static inline void device_set_run_wake(struct device *dev, bool enable)
{
    dev->power.run_wake = enable;
}

/**
 * @brief 判断设备在运行时 PM 看来是否已挂起且受管
 *
 * @details 两个条件都要满足：runtime_status 字段为 RPM_SUSPENDED，且 disable_depth
 *          字段为 0（即 pm_runtime_enable() 已生效、未被 pm_runtime_disable() 屏蔽）。
 *          驱动在访问设备前用本判断决定是否需要先调 pm_runtime_get_sync() 唤醒。
 *
 * @param[in] dev 要查询运行时挂起状态的设备
 *
 * @return 设备已挂起且运行时 PM 处于启用状态返回 true，否则返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本实现读 dev->power 的 runtime_status 与 disable_depth 字段，本仓设备结构
 *       无 power 成员。属代码现状，本批仅登记不改。
 */
static inline bool pm_runtime_suspended(struct device *dev)
{
    return dev->power.runtime_status == RPM_SUSPENDED && !dev->power.disable_depth;
}

/**
 * @brief 仅看状态字段判断设备是否处于挂起状态
 *
 * @details 与 pm_runtime_suspended() 的差别在于不检查 disable_depth：
 *          即使设备的运行时 PM 已被禁用，只要状态字段仍是 RPM_SUSPENDED 就返回真。
 *          用于系统睡眠/冻结路径等"只关心状态位本身"的判断。
 *
 * @param[in] dev 要查询运行时状态字段是否为挂起的设备
 *
 * @return 状态字段为 RPM_SUSPENDED 返回 true，否则返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本实现读 dev->power 的 runtime_status 字段，本仓设备结构无 power 成员。
 *       属代码现状，本批仅登记不改。
 */
static inline bool pm_runtime_status_suspended(struct device *dev)
{
    return dev->power.runtime_status == RPM_SUSPENDED;
}

/**
 * @brief 判断设备的运行时 PM 是否处于启用状态
 *
 * @details 只看 disable_depth 字段是否为 0：pm_runtime_enable() 使其减 1、
 *          pm_runtime_disable() 使其加 1，计数为 0 才表示设备的运行时 PM 真正生效。
 *
 * @param[in] dev 要查询运行时 PM 使能状态的设备
 *
 * @return 运行时 PM 已启用（禁用深度为 0）返回 true，仍处于禁用计数中返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本实现读 dev->power 的 disable_depth 字段，本仓设备结构无 power 成员。
 *       属代码现状，本批仅登记不改。
 */
static inline bool pm_runtime_enabled(struct device *dev)
{
    return !dev->power.disable_depth;
}

/**
 * @brief 判断设备是否具备可被调用的运行时 PM 回调
 *
 * @details 只反映 no_callbacks 标记：驱动或总线调用 pm_runtime_no_callbacks() 后
 *          本接口返回假，此时 PM core 仍维护使用计数与状态字段，但不会再调用
 *          runtime_idle、runtime_suspend、runtime_resume 三个回调。
 *
 * @param[in] dev 要查询运行时回调存在性的设备
 *
 * @return 设备有运行时 PM 回调返回 true，已被声明为无回调返回 false；
 *         运行时 PM 关闭时的桩恒返回 false
 *
 * @note 本仓既没有 struct dev_pm_ops 也没有 SET_RUNTIME_PM_OPS 宏，
 *       因此"回调存在"在当前树里没有实际载体；本实现读的 dev->power 成员也不存在。
 *       属代码现状，本批仅登记不改。
 */
static inline bool pm_runtime_callbacks_present(struct device *dev)
{
    return !dev->power.no_callbacks;
}

/**
 * @brief 把设备的"最后一次忙碌"时间戳刷新为当前时刻
 *
 * @details 将 last_busy 字段写成当前 jiffies，自动挂起的延迟窗口从此刻重新起算；
 *          驱动的常规用法是：完成一次 I/O 后先调用本函数，再调用
 *          pm_runtime_put_autosuspend()，使设备在真正空闲满 autosuspend_delay
 *          之后才被挂起。
 *
 * @param[in] dev 要刷新最后忙碌时间戳的设备
 *
 * @note 写侧依赖 `ACCESS_ONCE` 宏，而本仓源码树没有定义该宏（只有
 *       READ_ONCE/WRITE_ONCE 一类写法或完全没有）；同时本函数写的 dev->power
 *       成员在本仓设备结构中不存在。属代码现状，本批仅登记不改。
 */
static inline void pm_runtime_mark_last_busy(struct device *dev)
{
    ACCESS_ONCE(dev->power.last_busy) = jiffies;
}

#else  /* !CONFIG_PM_RUNTIME */

/**
 * @brief 空闲请求入口的退化桩（运行时 PM 未编译进来时）
 *
 * @details 不做任何事、也不读 dev 的任何字段，直接报告"运行时 PM 不可用"；
 *          因此上层薄封装 pm_runtime_idle()、pm_request_idle()、pm_runtime_put()、
 *          pm_runtime_put_sync() 在关闭配置下同样返回该错误码。
 *
 * @param[in] dev      要请求进入空闲状态的设备，本桩未使用
 * @param[in] rpmflags 请求标志位组合，本桩未使用
 *
 * @return 恒返回 `-ENOSYS`，表示本内核未实现运行时电源管理
 */
static inline int __pm_runtime_idle(struct device *dev, int rpmflags)
{
    return -ENOSYS;
}

/**
 * @brief 挂起请求入口的退化桩（运行时 PM 未编译进来时）
 *
 * @details 不触发任何挂起动作为设备保持上电；pm_runtime_suspend()、
 *          pm_runtime_autosuspend()、pm_request_autosuspend()、
 *          pm_runtime_put_autosuspend()、pm_runtime_put_sync_suspend()、
 *          pm_runtime_put_sync_autosuspend() 在关闭配置下都得到本桩的固定返回值。
 *
 * @param[in] dev      要请求挂起的设备，本桩未使用
 * @param[in] rpmflags 请求标志位组合，本桩未使用
 *
 * @return 恒返回 `-ENOSYS`，表示运行时电源管理不可用，设备并未被挂起
 */
static inline int __pm_runtime_suspend(struct device *dev, int rpmflags)
{
    return -ENOSYS;
}

/**
 * @brief 恢复请求入口的退化桩（运行时 PM 未编译进来时）
 *
 * @details 不做任何事，但给出"按成功处理"的结果：设备本就一直是上电状态，
 *          无需恢复。pm_runtime_resume()、pm_request_resume()、pm_runtime_get()、
 *          pm_runtime_get_sync() 在关闭配置下都转调本桩。
 *
 * @param[in] dev      要恢复的设备，本桩未使用
 * @param[in] rpmflags 请求标志位组合，本桩未使用
 *
 * @return 恒返回 1，即"状态已由其它值迁到 RPM_ACTIVE"这一档成功值；
 *         只把 0 当成功的调用方会把它误判为失败。属代码现状，本批仅登记不改。
 */
static inline int __pm_runtime_resume(struct device *dev, int rpmflags)
{
    return 1;
}

/**
 * @brief 延迟挂起安排的退化桩（运行时 PM 未编译进来时）
 *
 * @details 不排任何延迟工作，设备保持上电；带 `RPM_AUTO` 的自动挂起请求最终也
 *          依赖本接口，关闭配置后一并失效。
 *
 * @param[in] dev   要安排延迟挂起的设备，本桩未使用
 * @param[in] delay 挂起延迟毫秒数，本桩未使用
 *
 * @return 恒返回 `-ENOSYS`，表示无法安排延迟挂起
 */
static inline int pm_schedule_suspend(struct device *dev, uint32_t delay)
{
    return -ENOSYS;
}

/**
 * @brief 设置运行时状态的内部入口的退化桩（运行时 PM 未编译进来时）
 *
 * @details 不写任何字段，等价于"设置永远成功"；pm_runtime_set_active() 会把本桩的
 *          结果直接回传，pm_runtime_set_suspended() 则丢弃它。
 *
 * @param[in] dev    要改变运行时状态的设备，本桩未使用
 * @param[in] status 期望的新状态（RPM_ACTIVE 或 RPM_SUSPENDED），本桩未使用
 *
 * @return 恒返回 0，表示状态设置成功
 */
static inline int __pm_runtime_set_status(struct device *dev, uint32_t status)
{
    return 0;
}

/**
 * @brief 排队请求屏障的退化桩（运行时 PM 未编译进来时）
 *
 * @details 既然从不排异步请求，也就无可等待的东西，直接返回成功；
 *          drivers/pci/pci.c 的 pci_config_pm_runtime_get() 在关闭配置下
 *          调用本桩等价于空操作。
 *
 * @param[in] dev 要等待其排队请求结束的设备，本桩未使用
 *
 * @return 恒返回 0，表示该设备没有待完成的运行时 PM 请求
 */
static inline int pm_runtime_barrier(struct device *dev)
{
    return 0;
}

/**
 * @brief 启用设备运行时 PM 的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：不改 disable_depth，也不触发任何状态重算，
 *          于是 pm_runtime_enabled() 一类的查询在关闭配置下恒为假。
 *
 * @param[in] dev 要启用运行时 PM 的设备，本桩未使用
 */
static inline void pm_runtime_enable(struct device *dev) {}

/**
 * @brief 禁用设备运行时 PM 的内部入口的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：既不改 disable_depth，也不做"禁用前是否需先挂起"的检查，
 *          因此形参被完全忽略；上层的 pm_runtime_disable() 同样什么都不发生。
 *
 * @param[in] dev 要禁用运行时 PM 的设备，本桩未使用
 * @param[in] c   是否在禁用前检查并挂起仍处激活态的设备，本桩未使用
 *
 * @note 形参名 c 与声明处的 check_resume 不一致，且本桩忽略它。
 *       属代码现状，本批仅登记不改。
 */
static inline void __pm_runtime_disable(struct device *dev, bool c) {}

/**
 * @brief 恢复设备运行时电源控制的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：不撤销"不做自动挂起"的标记，也不释放对应的使用计数。
 *
 * @param[in] dev 要恢复运行时 PM 控制权的设备，本桩未使用
 */
static inline void pm_runtime_allow(struct device *dev) {}

/**
 * @brief 禁止设备运行时电源控制的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：设备本来就一直上电，因此"禁止自动挂起"无需做任何事，
 *          与 pm_runtime_allow() 的桩一样成对地保持空操作。
 *
 * @param[in] dev 要禁止运行时 PM 控制权的设备，本桩未使用
 */
static inline void pm_runtime_forbid(struct device *dev) {}

/**
 * @brief 子设备挂起判断的退化桩（运行时 PM 未编译进来时）
 *
 * @details 没有使用计数与 child_count 需要跟踪，也无从判断，固定回答"子设备并未
 *          全部挂起"；由于本桩段内 pm_runtime_suspended() 等查询同样恒为假，
 *          运行时 PM 的整套判定在关闭配置下都不参与决策。
 *
 * @param[in] dev 要检查其子设备状态的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool pm_children_suspended(struct device *dev)
{
    return false;
}

/**
 * @brief 只加使用计数的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：没有 usage_count 可加，设备因而不受"被占用"保护，
 *          但因为挂起请求本身也恒失败，设备事实上始终处于上电状态。
 *
 * @param[in] dev 要增加使用计数的设备，本桩未使用
 */
static inline void pm_runtime_get_noresume(struct device *dev) {}

/**
 * @brief 只减使用计数的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：与 pm_runtime_get_noresume() 的桩成对，两者都不改变任何状态，
 *          因此关闭配置下加减计数不会失衡，也不会触发空闲或挂起请求。
 *
 * @param[in] dev 要减少使用计数的设备，本桩未使用
 */
static inline void pm_runtime_put_noidle(struct device *dev) {}

/**
 * @brief 读取设备唤醒标记的退化桩（运行时 PM 未编译进来时）
 *
 * @details 没有 run_wake 字段可读，且运行时 PM 不参与唤醒决策，
 *          故固定回答"该设备不能用运行时 PM 唤醒系统"；
 *          drivers/pci/pci-driver.c 的 pci_dev_run_wake() 因此在关闭配置下恒为假。
 *
 * @param[in] dev 要查询唤醒标记的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool device_run_wake(struct device *dev)
{
    return false;
}

/**
 * @brief 设置设备唤醒标记的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：既不记录 enable 的值，也不做任何硬件侧的唤醒使能，
 *          与 device_run_wake() 的桩配合，读取结果永远为假。
 *
 * @param[in] dev    要设置唤醒标记的设备，本桩未使用
 * @param[in] enable 是否允许该设备用运行时 PM 唤醒系统，本桩未使用
 */
static inline void device_set_run_wake(struct device *dev, bool enable) {}

/**
 * @brief 运行时挂起状态查询的退化桩（运行时 PM 未编译进来时）
 *
 * @details 没有 runtime_status 与 disable_depth 可查，固定回答"未挂起"：
 *          与关闭配置下设备一直上电的事实一致，依赖它的"访问前先唤醒"分支
 *          因此不会额外调用恢复接口。
 *
 * @param[in] dev 要查询运行时挂起状态的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool pm_runtime_suspended(struct device *dev)
{
    return false;
}

/**
 * @brief 仅看状态字段的挂起查询的退化桩（运行时 PM 未编译进来时）
 *
 * @details 与 pm_runtime_suspended() 的桩一样恒为假；本桩段内两者没有区别，
 *          因为连状态字段都不存在，也就无所谓是否检查禁用深度。
 *
 * @param[in] dev 要查询运行时状态字段的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool pm_runtime_status_suspended(struct device *dev)
{
    return false;
}

/**
 * @brief 运行时 PM 使能状态查询的退化桩（运行时 PM 未编译进来时）
 *
 * @details 没有 disable_depth 可查，固定回答"未启用"，与 pm_runtime_enable() 的桩
 *          什么都不做相一致。
 *
 * @param[in] dev 要查询运行时 PM 使能状态的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool pm_runtime_enabled(struct device *dev)
{
    return false;
}

/**
 * @brief 通用空闲回调的退化桩（运行时 PM 未编译进来时）
 *
 * @details 直接报告成功，等价于"设备空闲后不需要做任何事"；总线层把本符号当作
 *          驱动未提供 runtime_idle() 时的默认实现使用。
 *
 * @param[in] dev 进入空闲状态的设备，本桩未使用
 *
 * @return 恒返回 0，表示空闲处理成功
 */
static inline int pm_generic_runtime_idle(struct device *dev)
{
    return 0;
}

/**
 * @brief 通用挂起回调的退化桩（运行时 PM 未编译进来时）
 *
 * @details 直接报告成功，即"不做任何设备私有下电动作也算挂起完成"；
 *          drivers/i2c/i2c-core.c 中的通用回调表（位于 `#if 0` 内）填的就是本符号。
 *
 * @param[in] dev 要挂起的设备，本桩未使用
 *
 * @return 恒返回 0，表示挂起处理成功
 */
static inline int pm_generic_runtime_suspend(struct device *dev)
{
    return 0;
}

/**
 * @brief 通用恢复回调的退化桩（运行时 PM 未编译进来时）
 *
 * @details 直接报告成功，与 pm_generic_runtime_suspend() 的桩配对：
 *          关闭运行时 PM 后设备一直上电，恢复自然无需动作。
 *
 * @param[in] dev 要恢复的设备，本桩未使用
 *
 * @return 恒返回 0，表示恢复处理成功
 */
static inline int pm_generic_runtime_resume(struct device *dev)
{
    return 0;
}

/**
 * @brief 声明设备无运行时 PM 回调的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：没有 no_callbacks 标记可置位；由于本桩段内
 *          pm_runtime_callbacks_present() 恒为假，"无回调"其实已经是默认结论。
 *
 * @param[in] dev 要声明无运行时回调的设备，本桩未使用
 */
static inline void pm_runtime_no_callbacks(struct device *dev) {}

/**
 * @brief 声明设备可中断安全操作的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：既不切换锁类型，也不额外占用父设备计数；
 *          关闭运行时 PM 后所有接口本就只是返回固定值，不存在睡眠问题。
 *
 * @param[in] dev 要声明为中断安全的设备，本桩未使用
 */
static inline void pm_runtime_irq_safe(struct device *dev) {}

/**
 * @brief 运行时回调存在性查询的退化桩（运行时 PM 未编译进来时）
 *
 * @details 没有 no_callbacks 标记可查，固定回答"没有回调"，
 *          与关闭配置下从不调用 runtime_idle/suspend/resume 的事实一致。
 *
 * @param[in] dev 要查询运行时回调存在性的设备，本桩未使用
 *
 * @return 恒返回 false
 */
static inline bool pm_runtime_callbacks_present(struct device *dev)
{
    return false;
}

/**
 * @brief 刷新最后忙碌时间戳的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：没有 last_busy 字段可写，自动挂起的计时因此无从谈起，
 *          与 pm_runtime_autosuspend_expiration() 的桩恒返回 0 相呼应。
 *
 * @param[in] dev 要刷新最后忙碌时间戳的设备，本桩未使用
 */
static inline void pm_runtime_mark_last_busy(struct device *dev) {}

/**
 * @brief 自动挂起开关的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：use_autosuspend 标记无处可存，上层
 *          pm_runtime_use_autosuspend() 与 pm_runtime_dont_use_autosuspend()
 *          在关闭配置下都退化为无操作。
 *
 * @param[in] dev 要改变自动挂起开关的设备，本桩未使用
 * @param[in] use 是否启用自动挂起，本桩未使用
 */
static inline void __pm_runtime_use_autosuspend(struct device *dev, bool use) {}

/**
 * @brief 自动挂起延迟设置的退化桩（运行时 PM 未编译进来时）
 *
 * @details 空实现：autosuspend_delay 字段无处可写，因此带 `RPM_AUTO` 的请求
 *          在关闭配置下只剩"转调挂起入口并拿到 `-ENOSYS`"这一种结果。
 *
 * @param[in] dev   要设置自动挂起延迟的设备，本桩未使用
 * @param[in] delay 自动挂起延迟毫秒数，本桩未使用
 */
static inline void pm_runtime_set_autosuspend_delay(struct device *dev, int delay) {}

/**
 * @brief 自动挂起到期时刻查询的退化桩（运行时 PM 未编译进来时）
 *
 * @details 既没有 last_busy 也没有 autosuspend_delay，无法算出到期时刻，
 *          按"没有待到的自动挂起"回答。
 *
 * @param[in] dev 要查询自动挂起到期时刻的设备，本桩未使用
 *
 * @return 恒返回 0，表示不存在自动挂起的到期时刻
 */
static inline uint64_t pm_runtime_autosuspend_expiration(struct device *dev)
{
    return 0;
}

#endif /* !CONFIG_PM_RUNTIME */

/**
 * @brief 同步请求设备进入空闲状态
 *
 * @details 以 rpmflags 为 0 转调 `__pm_runtime_idle()`：不使用 `RPM_ASYNC`，
 *          因此会等待空闲处理（以及由此引发的挂起）真正结束；也不带 `RPM_GET_PUT`，
 *          不改变使用计数。运行时 PM 关闭时落到退化桩、返回 `-ENOSYS`。
 *
 * @param[in] dev 要请求进入空闲状态的设备
 *
 * @return 处理成功或设备本就空闲返回 0；设备仍在使用中或回调失败返回负错误码；
 *         运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_idle(struct device *dev)
{
    return __pm_runtime_idle(dev, 0);
}

/**
 * @brief 同步请求设备挂起
 *
 * @details 以 rpmflags 为 0 转调 `__pm_runtime_suspend()`：立即挂起而不按
 *          autosuspend_delay 延迟，且等待挂起回调跑完，也不改使用计数。
 *
 * @param[in] dev 要挂起的设备
 *
 * @return 挂起成功或本就处于挂起状态返回 0；设备仍在使用中、状态不允许或
 *         回调失败返回负错误码；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_suspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, 0);
}

/**
 * @brief 同步请求设备自动挂起（按自动挂起延迟）
 *
 * @details 带 `RPM_AUTO` 转调 `__pm_runtime_suspend()`：只有设备已连续空闲满
 *          autosuspend_delay 才真正挂起，否则只是维持/更新延迟排队；
 *          前提是驱动已用 pm_runtime_use_autosuspend() 打开自动挂起。
 *
 * @param[in] dev 要请求自动挂起的设备
 *
 * @return 已挂起返回 0；本次只安排了延迟挂起返回 1；未到空闲条件或出错返回负错误码；
 *         运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_autosuspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, RPM_AUTO);
}

/**
 * @brief 同步恢复设备到工作状态
 *
 * @details 以 rpmflags 为 0 转调 `__pm_runtime_resume()`：等待 runtime_resume() 回调
 *          结束，必要时先恢复父设备，但不改使用计数。
 *
 * @param[in] dev 要恢复的设备
 *
 * @return 设备已处于 RPM_ACTIVE 返回 0；本次真正把状态迁到 RPM_ACTIVE 返回 1；
 *         正在恢复中返回 `-EINPROGRESS`，回调失败返回其它负错误码；
 *         运行时 PM 关闭时恒返回 1
 */
static inline int pm_runtime_resume(struct device *dev)
{
    return __pm_runtime_resume(dev, 0);
}

/**
 * @brief 异步请求设备进入空闲状态
 *
 * @details 带 `RPM_ASYNC` 转调 `__pm_runtime_idle()`：只把空闲请求排入 PM core 的
 *          工作队列便返回，调用处可在中断上下文等不能睡眠的路径使用；
 *          与 pm_runtime_idle() 的区别仅在于是否等待。
 *
 * @param[in] dev 要请求进入空闲状态的设备
 *
 * @return 请求成功入队返回 0；队列满、设备已有排队请求或不允许该请求返回负错误码；
 *         运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_request_idle(struct device *dev)
{
    return __pm_runtime_idle(dev, RPM_ASYNC);
}

/**
 * @brief 异步请求设备恢复
 *
 * @details 带 `RPM_ASYNC` 转调 `__pm_runtime_resume()`：只排队、不等 runtime_resume()
 *          回调跑完，也不改使用计数；调用方若随后就要访问设备，应改用
 *          pm_runtime_get_sync() 一类的同步接口。
 *
 * @param[in] dev 要请求恢复的设备
 *
 * @return 请求成功入队返回 0；设备状态或队列不允许该请求返回负错误码；
 *         运行时 PM 关闭时恒返回 1
 */
static inline int pm_request_resume(struct device *dev)
{
    return __pm_runtime_resume(dev, RPM_ASYNC);
}

/**
 * @brief 异步请求设备自动挂起
 *
 * @details 带 `RPM_ASYNC | RPM_AUTO` 转调 `__pm_runtime_suspend()`：把"按
 *          autosuspend_delay 延迟挂起"的请求排队后立即返回，是驱动结束一次访问后
 *          最常用的放手方式之一；不改使用计数（要连计数一起减请用
 *          pm_runtime_put_autosuspend()）。
 *
 * @param[in] dev 要请求自动挂起的设备
 *
 * @return 请求成功入队返回 0；已有排队请求或设备不宜挂起返回负错误码；
 *         运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_request_autosuspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, RPM_ASYNC | RPM_AUTO);
}

/**
 * @brief 增加使用计数并异步请求恢复设备
 *
 * @details 带 `RPM_GET_PUT | RPM_ASYNC` 转调 `__pm_runtime_resume()`：先把
 *          usage_count 加 1，再把恢复请求排入队列就返回，不等待回调完成。
 *          适合"稍后才会真正用到设备"的预占场景；紧接着就要访问设备时应用
 *          pm_runtime_get_sync()。
 *
 * @param[in] dev 要占用并请求恢复的设备
 *
 * @return 计数已增加且请求处理完毕或已入队返回 0 或 1；出错返回负错误码，
 *         此时计数会被回退；运行时 PM 关闭时恒返回 1
 */
static inline int pm_runtime_get(struct device *dev)
{
    return __pm_runtime_resume(dev, RPM_GET_PUT | RPM_ASYNC);
}

/**
 * @brief 增加使用计数并同步恢复设备（会等待）
 *
 * @details 带 `RPM_GET_PUT` 转调 `__pm_runtime_resume()`：先加 usage_count，再同步
 *          恢复设备并等待所有已排队的恢复请求结束，返回后设备一定处于 RPM_ACTIVE
 *          （除非出错）。这是驱动访问硬件前的标准入口，如
 *          drivers/pci/pci.c 的 pci_config_pm_runtime_get() 对父设备的使用方法。
 *
 * @param[in] dev 要占用并恢复的设备
 *
 * @return 设备原本已是 RPM_ACTIVE 返回 0；本次调用把它恢复到 RPM_ACTIVE 返回 1；
 *         runtime_resume() 失败时计数被回退并返回负错误码；运行时 PM 关闭时恒返回 1
 */
static inline int pm_runtime_get_sync(struct device *dev)
{
    return __pm_runtime_resume(dev, RPM_GET_PUT);
}

/**
 * @brief 减少使用计数并异步请求设备进入空闲
 *
 * @details 带 `RPM_GET_PUT | RPM_ASYNC` 转调 `__pm_runtime_idle()`：先减 usage_count，
 *          再把空闲请求排入队列后立即返回；计数归零后是否真的断电由 PM core 决定。
 *          与 pm_runtime_get() 配对使用。
 *
 * @param[in] dev 要释放占用并请求空闲的设备
 *
 * @return 计数已减且请求处理或入队成功返回 0；计数为 0 时不做减法、
 *         请求本身失败返回负错误码；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_put(struct device *dev)
{
    return __pm_runtime_idle(dev, RPM_GET_PUT | RPM_ASYNC);
}

/**
 * @brief 减少使用计数并异步请求按延迟自动挂起
 *
 * @details 带 `RPM_GET_PUT | RPM_ASYNC | RPM_AUTO` 转调 `__pm_runtime_suspend()`：
 *          先减 usage_count，再排一个"等空闲满 autosuspend_delay 后挂起"的延迟请求
 *          并立即返回；这是驱动结束一次 I/O 后的典型放手方式，通常紧跟在
 *          pm_runtime_mark_last_busy() 之后调用。
 *
 * @param[in] dev 要释放占用并安排自动挂起的设备
 *
 * @return 计数已减且延迟请求安排成功返回 0；本次只更新了排队而未真正挂起返回 1；
 *         出错返回负错误码；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_put_autosuspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, RPM_GET_PUT | RPM_ASYNC | RPM_AUTO);
}

/**
 * @brief 减少使用计数并同步请求设备进入空闲
 *
 * @details 带 `RPM_GET_PUT` 转调 `__pm_runtime_idle()`：先减 usage_count，
 *          再同步执行空闲处理并等待其结束（不带 `RPM_ASYNC`），
 *          因此可能连带完成一次挂起；不能在中断上下文调用。
 *          与 pm_runtime_get_sync() 配对使用。
 *
 * @param[in] dev 要释放占用并请求空闲的设备
 *
 * @return 空闲处理完成或设备本就不需处理返回 0；计数已为 0 而未做减法、
 *         或回调失败返回负错误码；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_put_sync(struct device *dev)
{
    return __pm_runtime_idle(dev, RPM_GET_PUT);
}

/**
 * @brief 减少使用计数并同步挂起设备（不走自动挂起延迟）
 *
 * @details 带 `RPM_GET_PUT`（不含 `RPM_AUTO`）转调 `__pm_runtime_suspend()`：
 *          先减 usage_count，再立即同步挂起而不等空闲满延迟；
 *          用于系统睡眠等必须确定断电的场合。
 *
 * @param[in] dev 要释放占用并立即挂起的设备
 *
 * @return 挂起成功返回 0；设备仍被其它使用者占用而只减了计数返回负错误码
 *         （如 `-EAGAIN`）；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_put_sync_suspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, RPM_GET_PUT);
}

/**
 * @brief 减少使用计数并同步执行自动挂起
 *
 * @details 带 `RPM_GET_PUT | RPM_AUTO`（不含 `RPM_ASYNC`）转调
 *          `__pm_runtime_suspend()`：先减 usage_count，再按 autosuspend_delay
 *          判断是否已空闲到点，并在需要时等待挂起真正完成。
 *          与 pm_runtime_put_autosuspend() 的区别只在同步与异步。
 *
 * @param[in] dev 要释放占用并同步自动挂起的设备
 *
 * @return 已挂起返回 0；未到自动挂起时刻、仅维持排队返回 1；
 *         出错返回负错误码；运行时 PM 关闭时恒返回 `-ENOSYS`
 */
static inline int pm_runtime_put_sync_autosuspend(struct device *dev)
{
    return __pm_runtime_suspend(dev, RPM_GET_PUT | RPM_AUTO);
}

/**
 * @brief 把设备的运行时状态直接声明为已激活
 *
 * @details 以 RPM_ACTIVE 转调 `__pm_runtime_set_status()`：不调用任何回调，
 *          只改状态字段并同步父设备的 child_count；用于探测阶段——驱动已自己上电，
 *          必须在 pm_runtime_enable() 之前把状态"对齐"，否则首次挂起会被跳过。
 *
 * @param[in] dev 要声明为已激活状态的设备
 *
 * @return 设置成功返回 0；设备有正在处理的请求或状态不允许返回负错误码；
 *         运行时 PM 关闭时恒返回 0
 */
static inline int pm_runtime_set_active(struct device *dev)
{
    return __pm_runtime_set_status(dev, RPM_ACTIVE);
}

/**
 * @brief 把设备的运行时状态直接声明为已挂起
 *
 * @details 以 RPM_SUSPENDED 转调 `__pm_runtime_set_status()`：不触发回调，只把状态
 *          对齐到"已断电"，常用于探测失败或驱动自行断电后的收尾。
 *
 * @param[in] dev 要声明为挂起状态的设备
 *
 * @note 本函数返回 void，把 `__pm_runtime_set_status()` 的返回值直接丢弃，
 *       因此状态设置失败时调用方毫无感知；与之相对的
 *       pm_runtime_set_active() 却回传错误码，两者不对称。
 *       属代码现状，本批仅登记不改。
 */
static inline void pm_runtime_set_suspended(struct device *dev)
{
    __pm_runtime_set_status(dev, RPM_SUSPENDED);
}

/**
 * @brief 关闭设备的运行时 PM 支持
 *
 * @details 以 check_resume 为真转调 `__pm_runtime_disable()`：把 disable_depth 加 1，
 *          并在设备仍处激活态时尝试先同步挂起一次，避免禁用后设备停留在意外状态；
 *          驱动的移除函数与 pm_runtime_enable() 成对调用本函数。
 *
 * @param[in] dev 要禁用运行时 PM 的设备
 */
static inline void pm_runtime_disable(struct device *dev)
{
    __pm_runtime_disable(dev, true);
}

/**
 * @brief 打开设备的自动挂起
 *
 * @details 以 use 为真转调 `__pm_runtime_use_autosuspend()`，此后带 `RPM_AUTO` 的
 *          请求（pm_runtime_autosuspend()、pm_runtime_put_autosuspend()、
 *          pm_request_autosuspend() 等）会按 autosuspend_delay 延迟挂起；
 *          应与 pm_runtime_set_autosuspend_delay() 一起设置好延迟。
 *
 * @param[in] dev 要启用自动挂起的设备
 */
static inline void pm_runtime_use_autosuspend(struct device *dev)
{
    __pm_runtime_use_autosuspend(dev, true);
}

/**
 * @brief 关闭设备的自动挂起
 *
 * @details 以 use 为假转调 `__pm_runtime_use_autosuspend()`，此后同样的 `RPM_AUTO`
 *          请求不再等待 autosuspend_delay，而是按立即挂起处理；
 *          驱动卸载或改用手动电源控制前应调用本函数，
 *          与 pm_runtime_use_autosuspend() 成对。
 *
 * @param[in] dev 要禁用自动挂起的设备
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void pm_runtime_dont_use_autosuspend(struct device *dev)
{
    __pm_runtime_use_autosuspend(dev, false);
}

#endif
