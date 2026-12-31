/**
 * @file clk-factors.h
 * @brief 全志（sunxi）可调因子时钟的数据结构声明
 *
 * 只放因子时钟的配置描述、时钟对象与操作集声明；实现见 clk-factors.c，
 * 各 SoC 的因子取法见 clk-sunxi.c。
 */

#ifndef __MACH_SUNXI_CLK_FACTORS_H
#define __MACH_SUNXI_CLK_FACTORS_H

#include <linux/clk-provider.h>
#include <linux/clkdev.h>

/**
 * @brief 表示某个因子在该时钟上不适用的宽度取值
 *
 * 取 0，与位宽为 0 的字段共用同一编码：反算频率时看到它就跳过该因子并沿用
 * 默认值，因此不支持把某个真实存在的 0 位宽字段表达出来。
 */
#define SUNXI_FACTORS_NOT_APPLICABLE (0)

/**
 * @struct clock_factors_config
 * @brief 因子时钟四个因子在寄存器中的位置描述
 *
 * 每个因子用移位加宽度两个字节描述，宽度等于 SUNXI_FACTORS_NOT_APPLICABLE
 * 表示该因子不参与运算。
 * - nshift：n 因子在寄存器中的移位
 * - nwidth：n 因子的位宽
 * - kshift：k 因子在寄存器中的移位
 * - kwidth：k 因子的位宽
 * - mshift：m 因子在寄存器中的移位
 * - mwidth：m 因子的位宽
 * - pshift：p 因子在寄存器中的移位
 * - pwidth：p 因子的位宽
 */
struct clock_factors_config {
    uint8_t nshift;
    uint8_t nwidth;
    uint8_t kshift;
    uint8_t kwidth;
    uint8_t mshift;
    uint8_t mwidth;
    uint8_t pshift;
    uint8_t pwidth;
};

/**
 * @struct clock_factors
 * @brief 全志可调因子时钟
 *
 * 位段布局与取因子算法都由外部注入，本结构只把它们与寄存器基址绑在一起。
 * - hw：硬件时钟句柄
 * - reg：因子字段所在寄存器
 * - config：四个因子的移位与宽度描述
 * - get_factors：由目标频率反推因子的回调，rate 为输入输出参数，n、k、m、p
 *   为可选的输出指针
 * - lock：可选的寄存器保护锁，为空时设频路径不加锁
 */
struct clock_factors {
    struct clock_hw              hw;
    void __iomem                *reg;
    struct clock_factors_config *config;
    void (*get_factors)(uint32_t *rate, uint32_t parent, uint8_t *n, uint8_t *k, uint8_t *m, uint8_t *p);
    spinlock_t *lock;
};

/**
 * @brief 因子时钟的时钟操作集
 *
 * 定义在 clk-factors.c，注册因子时钟时作为 init.ops 传入。
 */
extern const struct clock_ops clock_factors_ops;
#endif
