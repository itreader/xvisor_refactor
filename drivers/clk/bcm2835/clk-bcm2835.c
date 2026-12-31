/**
 * @file drivers/clk/bcm2835/clk-bcm2835.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2010 Broadcom
 * Copyright (C) 2012 Stephen Warren
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/**
 * @file clk-bcm2835.c
 * @brief Broadcom BCM2835 固定频率时钟注册
 *
 * 把 sys_pclk、apb_pclk、uart0_pclk、uart1_pclk 四个固定频率根时钟注册进
 * 时钟框架，并为两个 UART 建立时钟别名；本文件不做门控与调频。
 */

#include <linux/clk-provider.h>
#include <linux/clk/bcm2835.h>
#include <linux/clkdev.h>
#include <linux/of.h>

/**
 * @brief 注册 BCM2835 的固定频率时钟与两个 UART 别名
 *
 * 这些时钟目前一律当固定频率处理：它们未必都是根时钟、也许多数可以开关，
 * 但在摸清硬件之前只能先这样注册。
 *
 * 依次以 CLK_IS_ROOT 注册四个根时钟：sys_pclk 250 MHz、apb_pclk 126 MHz、
 * uart0_pclk 3 MHz、uart1_pclk 125 MHz；每次注册失败只打印错误并继续往下走。
 * uart0_pclk 与 uart1_pclk 注册后还分别以 20201000.uart 与 20215000.uart
 * 为设备名建立时钟别名。函数没有返回值。
 *
 * @note 两个别名登记在注册失败时仍会拿错误指针去调用 clock_register_clockdev，
 *       失败分支没有提前返回。属代码现状，本批仅登记不改。
 */
void __init bcm2835_init_clocks(void)
{
    struct clk *clk;
    int         ret;

    clk = clock_register_fixed_rate(NULL, "sys_pclk", NULL, CLK_IS_ROOT, 250000000);

    if (IS_ERR(clk)) {
        pr_err("sys_pclk not registered\n");
    }

    clk = clock_register_fixed_rate(NULL, "apb_pclk", NULL, CLK_IS_ROOT, 126000000);

    if (IS_ERR(clk)) {
        pr_err("apb_pclk not registered\n");
    }

    clk = clock_register_fixed_rate(NULL, "uart0_pclk", NULL, CLK_IS_ROOT, 3000000);

    if (IS_ERR(clk)) {
        pr_err("uart0_pclk not registered\n");
    }

    ret = clock_register_clockdev(clk, NULL, "20201000.uart");

    if (ret) {
        pr_err("uart0_pclk alias not registered\n");
    }

    clk = clock_register_fixed_rate(NULL, "uart1_pclk", NULL, CLK_IS_ROOT, 125000000);

    if (IS_ERR(clk)) {
        pr_err("uart1_pclk not registered\n");
    }

    ret = clock_register_clockdev(clk, NULL, "20215000.uart");

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret) {
        pr_err("uart1_pclk alias not registered\n");
    }
}
