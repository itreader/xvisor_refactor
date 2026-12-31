/**
 * @file clock.h
 * @brief Versatile 平台基于 ICST 时钟发生器的时钟描述接口
 *
 * @details 定义 Versatile/RealView 板上描述一路时钟所需的 struct clk（当前
 *          频率、操作回调、ICST 参数表与 VCO 控制寄存器地址）及其回调表
 *          struct clock_ops，并声明基于 ICST307/ICST525 参数的频率换算入口
 *          icst_clock_set() 与 icst_clock_round()。ICST 参数与换算原语见
 *          arch/arm/board/common/include/icst.h。
 *          本头文件以 VERSATILE_CLOCK_H 作为包含保护宏；上述两个函数在本
 *          仓库内仅有声明、无实现。
 */
#ifndef VERSATILE_CLOCK_H
#define VERSATILE_CLOCK_H

#include <icst.h>

/** @brief 时钟操作回调表前向声明，定义见下方 struct clock_ops */
struct clock_ops;

/**
 * @brief 一路 Versatile 平台时钟的描述
 *
 * @details 用于将 ICST 时钟发生器的一个输出通道抽象成可换算、可设置的时钟
 *          对象，换算结果按 ops->setvco() 下发到 vcoreg 指向的寄存器。
 */
struct clk {
    uint64_t                  rate;     /**< 当前输出频率，单位 Hz */
    const struct clock_ops   *ops;      /**< 该时钟的换算与设置回调 */
    const struct icst_params *params;   /**< 芯片相关的 ICST 参数表（参考频率、VCO 上下限、分频范围） */
    void                     *vcoreg;   /**< VCO 控制寄存器的映射地址 */
};

/**
 * @brief 时钟换算与硬件设置回调
 *
 * @details 由具体平台时钟实现填充三个回调；本仓库内没有对应的 Versatile
 *          实现文件，接口保留自原始板级代码。
 */
struct clock_ops {
    long (*round)(struct clk *, uint64_t);       /**< 返回可合成的最接近频率，单位 Hz */
    int (*set)(struct clk *, uint64_t);          /**< 将时钟设置为期望频率，成功返回 0 */
    void (*setvco)(struct clk *, struct icst_vco); /**< 把一组 VCO 分频值写入硬件寄存器 */
};

/**
 * @brief 将 ICST 时钟设置为期望频率
 *
 * @param clk 目标时钟，提供 ICST 参数表与 ops 回调
 * @param rate 期望的输出频率，单位 Hz
 *
 * @details 由 icst_hz_to_vco() 求出最接近该频率的分频设置，用
 *          icst_hz() 回算实际频率并写回 clk->rate，最后通过
 *          ops->setvco() 把分频值下发到硬件。
 * @note 本仓库内仅有声明、无实现。
 * @return 成功返回 0
 */
int  icst_clock_set(struct clk *, uint64_t);

/**
 * @brief 计算 ICST 时钟实际可达到的最接近频率
 *
 * @param clk 目标时钟，提供 ICST 参数表
 * @param rate 期望的输出频率，单位 Hz
 *
 * @details 仅做换算而不写硬件：先用 icst_hz_to_vco() 反求分频设置，
 *          再用 icst_hz() 得到该设置对应的真实频率。
 * @note 本仓库内仅有声明、无实现。
 * @return 返回可合成的实际频率，单位 Hz
 */
long icst_clock_round(struct clk *, uint64_t);

#endif
