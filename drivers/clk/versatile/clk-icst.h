/**
 * @file drivers/clk/versatile/clk-icst.h
 * @brief 中文简要说明
 */
#include <asm/hardware/icst.h>

/**
 * @file clk-icst.h
 * @brief ICST VCO 时钟驱动的内部接口
 *
 * 定义 ICST 时钟描述符与注册函数，供各 ARM 参考设计板的时钟驱动复用。
 */

/**
 * @struct clock_icst_desc
 * @brief ICST VCO 时钟的静态描述
 *
 * - params：ICST 参数表，注册时会被克隆
 * - vco_offset：VCO 控制寄存器相对映射基址的偏移
 * - lock_offset：VCO 解锁/加锁寄存器相对映射基址的偏移
 */
struct clock_icst_desc {
    const struct icst_params *params;
    uint32_t                  vco_offset;
    uint32_t                  lock_offset;
};

/**
 * @brief 注册一个 ICST VCO 时钟
 *
 * @param[in] dev         归属设备，可为 NULL
 * @param[in] desc        ICST 描述符
 * @param[in] name        时钟名
 * @param[in] parent_name 父时钟名；为 NULL 时按根时钟注册
 * @param[in] base        寄存器块基址
 * @return 时钟句柄；失败返回错误指针
 */
struct clk *icst_clock_register(
    struct device *dev, const struct clock_icst_desc *desc, const char *name, const char *parent_name, void __iomem *base);
