/**
 * @file drivers/clk/versatile/clk-vexpress.c
 * @brief 中文简要说明
 */
/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * Copyright (C) 2012 ARM Limited
 */

/**
 * @file clk-vexpress.c
 * @brief Versatile Express 主板固定时钟与 SP810 定时器时钟初始化
 *
 * 注册 dummy APB 时钟、24MHz/32kHz/1MHz 固定时钟及其设备别名，并为
 * SP810 的四个定时器通道注册二选一多路复用器。
 */

#include <linux/amba/sp810.h>
#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/err.h>
#include <linux/vexpress.h>

/**
 * @brief SP810 四个定时器通道的时钟句柄
 */
static struct clk *vexpress_sp810_timerclken[4];
/**
 * @brief 保护 SP810 SCCTRL 中定时器选择位读改写的自旋锁
 */
static DEFINE_SPINLOCK(vexpress_sp810_lock);

/**
 * @brief 为 SP810 的四个定时器通道注册二选一多路复用器
 *
 * @details 每个通道使用 SCCTRL 中对应的一位，在两个固定父时钟名之间选择，
 *          并设 CLK_SET_RATE_NO_REPARENT 防止调频时自动换父。基址为空时
 *          触发 WARN 并返回；注册失败会中止循环，剩余槽位保持 NULL。
 *
 * @param[in] base SP810 系统控制器寄存器基址
 */
static void __init vexpress_sp810_init(void __iomem *base)
{
    int i;

    if (WARN_ON(!base)) {
        return;
    }

    for (i = 0; i < ARRAY_SIZE(vexpress_sp810_timerclken); i++) {
        char        name[12];
        const char *parents[] = {
            "v2m:refclk32khz", /* REFCLK */
            "v2m:refclk1mhz"   /* TIMCLK */
        };

        snprintf(name, ARRAY_SIZE(name), "timerclken%d", i);

        vexpress_sp810_timerclken[i] = clock_register_mux(
            NULL, name, parents, 2, CLK_SET_RATE_NO_REPARENT, base + SCCTRL, SCCTRL_TIMERENnSEL_SHIFT(i), 1, 0, &vexpress_sp810_lock);

        if (WARN_ON(IS_ERR(vexpress_sp810_timerclken[i]))) {
            break;
        }
    }
}

/*
 * 使用 24MHz 参考时钟的外设设备名列表。
 */
static const char *const vexpress_clock_24mhz_periphs[] __initconst = {"mb:uart0", "mb:uart1", "mb:uart2", "mb:uart3",
                                                                       "mb:mmci",  "mb:kmi0",  "mb:kmi1"};

/**
 * @brief 注册主板固定时钟并完成 SP810 定时器时钟接线
 *
 * @details 依次注册 dummy APB 时钟、24MHz 主时钟及其外设别名、32kHz 看门狗
 *          时钟、1MHz 定时器父时钟；随后初始化四个 SP810 多路复用器，
 *          统一把父时钟设为 1MHz，并把前两个通道登记为 SP804 定时器时钟。
 *
 * @param[in] sp810_base SP810 系统控制器寄存器基址
 *
 * @note 各注册与设置调用的返回值只用 WARN_ON 记录，失败后仍继续使用
 *       可能无效的时钟句柄。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void __init vexpress_clock_init(void __iomem *sp810_base)
{
    struct clk *clk;
    int         i;

    clk = clock_register_fixed_rate(NULL, "dummy_apb_pclk", NULL, CLK_IS_ROOT, 0);
    WARN_ON(clock_register_clockdev(clk, "apb_pclk", NULL));

    clk = clock_register_fixed_rate(NULL, "v2m:clock_24mhz", NULL, CLK_IS_ROOT, 24000000);

    for (i = 0; i < ARRAY_SIZE(vexpress_clock_24mhz_periphs); i++) {
        WARN_ON(clock_register_clockdev(clk, NULL, vexpress_clock_24mhz_periphs[i]));
    }

    clk = clock_register_fixed_rate(NULL, "v2m:refclk32khz", NULL, CLK_IS_ROOT, 32768);
    WARN_ON(clock_register_clockdev(clk, NULL, "v2m:wdt"));

    clk = clock_register_fixed_rate(NULL, "v2m:refclk1mhz", NULL, CLK_IS_ROOT, 1000000);

    vexpress_sp810_init(sp810_base);

    for (i = 0; i < ARRAY_SIZE(vexpress_sp810_timerclken); i++) {
        WARN_ON(clock_set_parent(vexpress_sp810_timerclken[i], clk));
    }

    WARN_ON(clock_register_clockdev(vexpress_sp810_timerclken[0], "v2m-timer0", "sp804"));
    WARN_ON(clock_register_clockdev(vexpress_sp810_timerclken[1], "v2m-timer1", "sp804"));
}
