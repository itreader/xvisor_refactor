/**
 * Generic driver for memory-mapped GPIO controllers.
 *
 * Copyright 2008 MontaVista Software, Inc.
 * Copyright 2008,2010 Anton Vorontsov <cbouatmailru@gmail.com>
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 *
 * @file gpio-mmio.c
 * @brief 通用内存映射 GPIO 控制器驱动：数据/置位/清除寄存器与方向控制
 *
 * ....``.```~~~~````.`.`.`.`.```````'',,,.........`````......`.......
 * ...``                                                         ```````..
 * ..The simplest form of a GPIO controller that the driver supports is``
 *  `.just a single "data" register, where GPIO state can be read and/or `
 *    `,..written. ,,..``~~~~ .....``.`.`.~~.```.`.........``````.```````
 *        `````````
                                    ___
_/~~|___/~|   . ```~~~~~~       ___/___\___     ,~.`.`.`.`````.~~...,,,,...
__________|~$@~~~        %~    /o*o*o*o*o*o\   .. Implementing such a GPIO .
o        `                     ~~~~\___/~~~~    ` controller in FPGA is ,.`
                                                 `....trivial..'~`.```.```
 *                                                    ```````
 *  .```````~~~~`..`.``.``.
 * .  The driver supports  `...       ,..```.`~~~```````````````....````.``,,
 * .   big-endian notation, just`.  .. A bit more sophisticated controllers ,
 *  . register the device with -be`. .with a pair of set/clear-bit registers ,
 *   `.. suffix.  ```~~`````....`.`   . affecting the data register and the .`
 *     ``.`.``...```                  ```.. output pins are also supported.`
 *                        ^^             `````.`````````.,``~``~``~~``````
 *                                                   .                  ^^
 *   ,..`.`.`...````````````......`.`.`.`.`.`..`.`.`..
 * .. The expectation is that in at least some cases .    ,-~~~-,
 *  .this will be used with roll-your-own ASIC/FPGA .`     \   /
 *  .logic in Verilog or VHDL. ~~~`````````..`````~~`       \ /
 *  ..````````......```````````                             \\o_
 *                                                           |
 *                              ^^                          / \
 *
 *           ...`````~~`.....``.`..........``````.`.``.```........``.
 *            `  8, 16, 32 and 64 bits registers are supported, and``.
 *            . the number of GPIOs is determined by the width of   ~
 *             .. the registers. ,............```.`.`..`.`.~~~.`.`.`~
 *               `.......````.```
 */

#include <linux/bitops.h>
#include <linux/bug.h>
#include <linux/compiler.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/gpio/driver.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/log2.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/types.h>

/**
 * @brief 以 8 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据，仅低 8 位有效
 */

static void bgpio_write8(void __iomem *reg, uint64_t data)
{
    writeb(data, reg);
}

/**
 * @brief 以 8 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read8(void __iomem *reg)
{
    return readb(reg);
}

/**
 * @brief 以 16 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据，仅低 16 位有效
 */

static void bgpio_write16(void __iomem *reg, uint64_t data)
{
    writew(data, reg);
}

/**
 * @brief 以 16 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read16(void __iomem *reg)
{
    return readw(reg);
}

/**
 * @brief 以 32 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据，仅低 32 位有效
 */

static void bgpio_write32(void __iomem *reg, uint64_t data)
{
    writel(data, reg);
}

/**
 * @brief 以 32 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read32(void __iomem *reg)
{
    return readl(reg);
}

#if BITS_PER_LONG >= 64
/**
 * @brief 以 64 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据
 */

static void bgpio_write64(void __iomem *reg, uint64_t data)
{
    writeq(data, reg);
}

/**
 * @brief 以 64 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read64(void __iomem *reg)
{
    return readq(reg);
}
#endif /* BITS_PER_LONG >= 64 */

/**
 * @brief 以大端 16 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据，仅低 16 位有效
 */

static void bgpio_write16be(void __iomem *reg, uint64_t data)
{
    iowrite16be(data, reg);
}

/**
 * @brief 以大端 16 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read16be(void __iomem *reg)
{
    return ioread16be(reg);
}

/**
 * @brief 以大端 32 位宽度写寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 * @param[in] data 待写数据，仅低 32 位有效
 */

static void bgpio_write32be(void __iomem *reg, uint64_t data)
{
    iowrite32be(data, reg);
}

/**
 * @brief 以大端 32 位宽度读寄存器
 *
 * @param[in] reg 寄存器虚拟地址
 *
 * @return 读到的寄存器值
 */

static uint64_t bgpio_read32be(void __iomem *reg)
{
    return ioread32be(reg);
}

/**
 * @brief 把引脚号转换为数据位掩码（小端位序）
 *
 * @details 0 号引脚对应最低位，即掩码为 1 左移引脚号。
 *
 * @param[in] gc GPIO 芯片（未使用）
 * @param[in] pin 引脚号
 *
 * @return 该引脚对应的单比特掩码
 *
 * @note 表达式 `1 << pin` 以有符号 int 参与移位，引脚号不小于 31 时
 *       移入符号位属未定义行为。属代码现状，本批仅登记不改。
 */

static uint64_t bgpio_pin2mask(struct gpio_chip *gc, uint32_t pin)
{
    return 1 << pin;
}

/**
 * @brief 把引脚号转换为数据位掩码（大端位序）
 *
 * @details 寄存器按大端解释，0 号引脚对应寄存器最高位，因此掩码为
 *          1 左移（位宽减一减引脚号）。
 *
 * @param[in] gc GPIO 芯片，提供 bgpio_bits 位宽
 * @param[in] pin 引脚号
 *
 * @return 该引脚对应的单比特掩码
 */

static uint64_t bgpio_pin2mask_be(struct gpio_chip *gc, uint32_t pin)
{
    return 1 << (gc->bgpio_bits - 1 - pin);
}

/**
 * @brief 读取引脚电平（输出方向时读 set 寄存器）
 *
 * @details 方向位为 1 表示输出，此时从 set 寄存器回读实际输出值；
 *          输入方向则读数据寄存器。仅在设置了
 *          BGPIOF_READ_OUTPUT_REG_SET 时才会安装为本回调。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 引脚电平（0 或 1）
 */

static int bgpio_get_set(struct gpio_chip *gc, uint32_t gpio)
{
    uint64_t pinmask = gc->pin2mask(gc, gpio);

    if (gc->bgpio_dir & pinmask) {
        return !!(gc->read_reg(gc->reg_set) & pinmask);
    } else {
        return !!(gc->read_reg(gc->reg_dat) & pinmask);
    }
}

/**
 * @brief 从数据寄存器读取引脚电平
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 引脚电平（0 或 1）
 */

static int bgpio_get(struct gpio_chip *gc, uint32_t gpio)
{
    return !!(gc->read_reg(gc->reg_dat) & gc->pin2mask(gc, gpio));
}

/**
 * @brief 只读控制器的置值空实现
 *
 * @details 带 BGPIOF_NO_OUTPUT 标志时安装，任何置值请求都被忽略。
 *
 * @param[in] gc GPIO 芯片（未使用）
 * @param[in] gpio 引脚号（未使用）
 * @param[in] val 期望电平（未使用）
 */

static void bgpio_set_none(struct gpio_chip *gc, uint32_t gpio, int val) {}

/**
 * @brief 通过单一数据寄存器设置引脚电平
 *
 * @details 在自旋锁保护下更新影子值 bgpio_data 的对应位，再把整字写回
 *          数据寄存器，避免读改写竞争。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平，非 0 表示高电平
 */

static void bgpio_set(struct gpio_chip *gc, uint32_t gpio, int val)
{
    uint64_t mask = gc->pin2mask(gc, gpio);
    uint64_t flags;

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    if (val) {
        gc->bgpio_data |= mask;
    } else {
        gc->bgpio_data &= ~mask;
    }

    gc->write_reg(gc->reg_dat, gc->bgpio_data);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);
}

/**
 * @brief 通过置位/清除寄存器对设置引脚电平
 *
 * @details 高电平向 set 寄存器写掩码，低电平向 clr 寄存器写掩码，
 *          无需读改写。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平，非 0 表示高电平
 */

static void bgpio_set_with_clear(struct gpio_chip *gc, uint32_t gpio, int val)
{
    uint64_t mask = gc->pin2mask(gc, gpio);

    if (val) {
        gc->write_reg(gc->reg_set, mask);
    } else {
        gc->write_reg(gc->reg_clr, mask);
    }
}

/**
 * @brief 通过单一 set 寄存器设置引脚电平
 *
 * @details 在自旋锁保护下更新影子值，再把完整影子值写入 set 寄存器。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平，非 0 表示高电平
 */

static void bgpio_set_set(struct gpio_chip *gc, uint32_t gpio, int val)
{
    uint64_t mask = gc->pin2mask(gc, gpio);
    uint64_t flags;

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    if (val) {
        gc->bgpio_data |= mask;
    } else {
        gc->bgpio_data &= ~mask;
    }

    gc->write_reg(gc->reg_set, gc->bgpio_data);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);
}

/**
 * @brief 把批量置值请求拆成置位与清除两个掩码
 *
 * @details 逐个检查 mask 中的位，同时清除 mask 中已处理的位；bits 中对
 *          应位为 1 的引脚归入 set_mask，否则归入 clear_mask。
 *
 * @param[in] gc GPIO 芯片，提供位宽与位序
 * @param[in,out] mask 待处理引脚掩码，处理过程中被清空
 * @param[in] bits 目标电平位图
 * @param[out] set_mask 需要置高的引脚掩码
 * @param[out] clear_mask 需要拉低的引脚掩码
 */

static void bgpio_multiple_get_masks(struct gpio_chip *gc, uint64_t *mask, uint64_t *bits, uint64_t *set_mask, uint64_t *clear_mask)
{
    int i;

    *set_mask   = 0;
    *clear_mask = 0;

    for (i = 0; i < gc->bgpio_bits; i++) {
        if (*mask == 0) {
            break;
        }

        if (__test_and_clear_bit(i, mask)) {
            if (test_bit(i, bits)) {
                *set_mask |= gc->pin2mask(gc, i);
            } else {
                *clear_mask |= gc->pin2mask(gc, i);
            }
        }
    }
}

/**
 * @brief 在单个寄存器上批量设置引脚电平
 *
 * @details 自旋锁保护下把置位/清除掩码合并进影子值，再把整字写入指定
 *          寄存器。
 *
 * @param[in] gc GPIO 芯片
 * @param[in,out] mask 待处理引脚掩码，处理过程中被清空
 * @param[in] bits 目标电平位图
 * @param[in] reg 目标寄存器
 */

static void bgpio_set_multiple_single_reg(struct gpio_chip *gc, uint64_t *mask, uint64_t *bits, void __iomem *reg)
{
    uint64_t flags;
    uint64_t set_mask, clear_mask;

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    bgpio_multiple_get_masks(gc, mask, bits, &set_mask, &clear_mask);

    gc->bgpio_data |= set_mask;
    gc->bgpio_data &= ~clear_mask;

    gc->write_reg(reg, gc->bgpio_data);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);
}

/**
 * @brief 在数据寄存器上批量设置引脚电平
 *
 * @param[in] gc GPIO 芯片
 * @param[in,out] mask 待处理引脚掩码，处理过程中被清空
 * @param[in] bits 目标电平位图
 */

static void bgpio_set_multiple(struct gpio_chip *gc, uint64_t *mask, uint64_t *bits)
{
    bgpio_set_multiple_single_reg(gc, mask, bits, gc->reg_dat);
}

/**
 * @brief 在 set 寄存器上批量设置引脚电平
 *
 * @param[in] gc GPIO 芯片
 * @param[in,out] mask 待处理引脚掩码，处理过程中被清空
 * @param[in] bits 目标电平位图
 */

static void bgpio_set_multiple_set(struct gpio_chip *gc, uint64_t *mask, uint64_t *bits)
{
    bgpio_set_multiple_single_reg(gc, mask, bits, gc->reg_set);
}

/**
 * @brief 通过置位/清除寄存器对批量设置引脚电平
 *
 * @details 拆出置位与清除掩码后分别写入 set 与 clr 寄存器，掩码为 0 时
 *          跳过对应写操作。
 *
 * @param[in] gc GPIO 芯片
 * @param[in,out] mask 待处理引脚掩码，处理过程中被清空
 * @param[in] bits 目标电平位图
 */

static void bgpio_set_multiple_with_clear(struct gpio_chip *gc, uint64_t *mask, uint64_t *bits)
{
    uint64_t set_mask, clear_mask;

    bgpio_multiple_get_masks(gc, mask, bits, &set_mask, &clear_mask);

    if (set_mask) {
        gc->write_reg(gc->reg_set, set_mask);
    }

    if (clear_mask) {
        gc->write_reg(gc->reg_clr, clear_mask);
    }
}

/**
 * @brief 无方向寄存器控制器的输入方向切换空实现
 *
 * @param[in] gc GPIO 芯片（未使用）
 * @param[in] gpio 引脚号（未使用）
 *
 * @return 始终返回 0
 */

static int bgpio_simple_dir_in(struct gpio_chip *gc, uint32_t gpio)
{
    return 0;
}

/**
 * @brief 只读控制器的输出方向回调
 *
 * @details 带 BGPIOF_NO_OUTPUT 且没有方向寄存器时安装，任何输出请求
 *          都返回错误。
 *
 * @param[in] gc GPIO 芯片（未使用）
 * @param[in] gpio 引脚号（未使用）
 * @param[in] val 期望电平（未使用）
 *
 * @return 始终返回 @c -EINVAL
 */

static int bgpio_dir_out_err(struct gpio_chip *gc, uint32_t gpio, int val)
{
    return -EINVAL;
}

/**
 * @brief 无方向寄存器控制器的输出方向切换
 *
 * @details 先把电平写入数据寄存器，即视为切换到输出。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平
 *
 * @return 始终返回 0
 */

static int bgpio_simple_dir_out(struct gpio_chip *gc, uint32_t gpio, int val)
{
    gc->set(gc, gpio, val);

    return 0;
}

/**
 * @brief 通过输出方向寄存器把引脚切为输入
 *
 * @details 方向寄存器中 1 表示输出，故清除对应位后写回。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 始终返回 0
 */

static int bgpio_dir_in(struct gpio_chip *gc, uint32_t gpio)
{
    uint64_t flags;

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    gc->bgpio_dir &= ~gc->pin2mask(gc, gpio);
    gc->write_reg(gc->reg_dir, gc->bgpio_dir);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);

    return 0;
}

/**
 * @brief 查询引脚方向（方向位 1 表示输出）
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 输出方向返回 0，输入方向返回 1
 */

static int bgpio_get_dir(struct gpio_chip *gc, uint32_t gpio)
{
    /* Return 0 if output, 1 of input */
    return !(gc->read_reg(gc->reg_dir) & gc->pin2mask(gc, gpio));
}

/**
 * @brief 通过输出方向寄存器把引脚切为输出
 *
 * @details 先写电平，再在自旋锁保护下置位方向寄存器中对应位。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平
 *
 * @return 始终返回 0
 */

static int bgpio_dir_out(struct gpio_chip *gc, uint32_t gpio, int val)
{
    uint64_t flags;

    gc->set(gc, gpio, val);

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    gc->bgpio_dir |= gc->pin2mask(gc, gpio);
    gc->write_reg(gc->reg_dir, gc->bgpio_dir);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);

    return 0;
}

/**
 * @brief 通过输入方向寄存器把引脚切为输入
 *
 * @details 输入方向寄存器中 1 表示输入，故置位对应位后写回。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 始终返回 0
 */

static int bgpio_dir_in_inv(struct gpio_chip *gc, uint32_t gpio)
{
    uint64_t flags;

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    gc->bgpio_dir |= gc->pin2mask(gc, gpio);
    gc->write_reg(gc->reg_dir, gc->bgpio_dir);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);

    return 0;
}

/**
 * @brief 通过输入方向寄存器把引脚切为输出
 *
 * @details 先写电平，再清除输入方向寄存器中的对应位。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 * @param[in] val 期望电平
 *
 * @return 始终返回 0
 */

static int bgpio_dir_out_inv(struct gpio_chip *gc, uint32_t gpio, int val)
{
    uint64_t flags;

    gc->set(gc, gpio, val);

    spin_lock_irq_save(&gc->bgpio_lock, flags);

    gc->bgpio_dir &= ~gc->pin2mask(gc, gpio);
    gc->write_reg(gc->reg_dir, gc->bgpio_dir);

    spin_unlock_irq_restore(&gc->bgpio_lock, flags);

    return 0;
}

/**
 * @brief 查询引脚方向（输入方向寄存器中 1 表示输入）
 *
 * @param[in] gc GPIO 芯片
 * @param[in] gpio 引脚号
 *
 * @return 输出方向返回 0，输入方向返回 1
 */

static int bgpio_get_dir_inv(struct gpio_chip *gc, uint32_t gpio)
{
    /* Return 0 if output, 1 if input */
    return !!(gc->read_reg(gc->reg_dir) & gc->pin2mask(gc, gpio));
}

/**
 * @brief 按寄存器位宽与字节序安装读写访问器
 *
 * @details 依据 bgpio_bits 选择 8/16/32/64 位访问函数；16/32 位在
 *          byte_be 为真时改用大端版本。64 位大端不受支持，直接报错。
 *          位序由 bit_be 决定，用于选择 pin2mask 实现。
 *
 * @param[in] dev 用于打印错误信息的设备
 * @param[in] gc GPIO 芯片
 * @param[in] bit_be 是否大端位序
 * @param[in] byte_be 是否大端字节序
 *
 * @return 成功返回 0；位宽不受支持或 64 位大端返回 @c -EINVAL
 */

static int bgpio_setup_accessors(struct device *dev, struct gpio_chip *gc, bool bit_be, bool byte_be)
{

    switch (gc->bgpio_bits) {
        case 8:
            gc->read_reg  = bgpio_read8;
            gc->write_reg = bgpio_write8;
            break;

        case 16:
            if (byte_be) {
                gc->read_reg  = bgpio_read16be;
                gc->write_reg = bgpio_write16be;
            } else {
                gc->read_reg  = bgpio_read16;
                gc->write_reg = bgpio_write16;
            }

            break;

        case 32:
            if (byte_be) {
                gc->read_reg  = bgpio_read32be;
                gc->write_reg = bgpio_write32be;
            } else {
                gc->read_reg  = bgpio_read32;
                gc->write_reg = bgpio_write32;
            }

            break;
#if BITS_PER_LONG >= 64

        case 64:
            if (byte_be) {
                dev_err(dev, "64 bit big endian byte order unsupported\n");
                return -EINVAL;
            } else {
                gc->read_reg  = bgpio_read64;
                gc->write_reg = bgpio_write64;
            }

            break;
#endif /* BITS_PER_LONG >= 64 */

        default:
            dev_err(dev, "unsupported data width %u bits\n", gc->bgpio_bits);
            return -EINVAL;
    }

    gc->pin2mask = bit_be ? bgpio_pin2mask_be : bgpio_pin2mask;

    return 0;
}

/**
 * @brief 按寄存器组合安装置值与读取回调
 *
 * @details dat 必须存在。set 与 clr 同时存在时按置位/清除对处理；
 *          只有 set 时按单一 set 寄存器处理；带 BGPIOF_NO_OUTPUT 时使用
 *          空置值实现；否则按单一数据寄存器读改写处理。读取回调在
 *          允许且需要回读输出寄存器时选用 bgpio_get_set()。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] dat 数据寄存器
 * @param[in] set 置位寄存器，可为 NULL
 * @param[in] clr 清除寄存器，可为 NULL
 * @param[in] flags 控制器标志
 *
 * @return dat 为空返回 @c -EINVAL，否则返回 0
 */
static int bgpio_setup_io(struct gpio_chip *gc, void __iomem *dat, void __iomem *set, void __iomem *clr, uint64_t flags)
{
    gc->reg_dat = dat;

    if (!gc->reg_dat) {
        return -EINVAL;
    }

    if (set && clr) {
        gc->reg_set      = set;
        gc->reg_clr      = clr;
        gc->set          = bgpio_set_with_clear;
        gc->set_multiple = bgpio_set_multiple_with_clear;
    } else if (set && !clr) {
        gc->reg_set      = set;
        gc->set          = bgpio_set_set;
        gc->set_multiple = bgpio_set_multiple_set;
    } else if (flags & BGPIOF_NO_OUTPUT) {
        gc->set          = bgpio_set_none;
        gc->set_multiple = NULL;
    } else {
        gc->set          = bgpio_set;
        gc->set_multiple = bgpio_set_multiple;
    }

    if (!(flags & BGPIOF_UNREADABLE_REG_SET) && (flags & BGPIOF_READ_OUTPUT_REG_SET)) {
        gc->get = bgpio_get_set;
    } else {
        gc->get = bgpio_get;
    }

    return 0;
}

/**
 * @brief 按方向寄存器配置安装方向回调
 *
 * @details dirout 中 1 表示输出，dirin 中 1 表示输入，两者只能给出一个；
 *          都没有时使用无需方向寄存器的简单实现，带 BGPIOF_NO_OUTPUT
 *          时输出回调固定返回错误。
 *
 * @param[in] gc GPIO 芯片
 * @param[in] dirout 输出方向寄存器，可为 NULL
 * @param[in] dirin 输入方向寄存器，可为 NULL
 * @param[in] flags 控制器标志
 *
 * @return 成功返回 0；同时给出 dirout 与 dirin 返回 @c -EINVAL
 */

static int bgpio_setup_direction(struct gpio_chip *gc, void __iomem *dirout, void __iomem *dirin, uint64_t flags)
{
    if (dirout && dirin) {
        return -EINVAL;
    } else if (dirout) {
        gc->reg_dir          = dirout;
        gc->direction_output = bgpio_dir_out;
        gc->direction_input  = bgpio_dir_in;
        gc->get_direction    = bgpio_get_dir;
    } else if (dirin) {
        gc->reg_dir          = dirin;
        gc->direction_output = bgpio_dir_out_inv;
        gc->direction_input  = bgpio_dir_in_inv;
        gc->get_direction    = bgpio_get_dir_inv;
    } else {
        if (flags & BGPIOF_NO_OUTPUT) {
            gc->direction_output = bgpio_dir_out_err;
        } else {
            gc->direction_output = bgpio_simple_dir_out;
        }

        gc->direction_input = bgpio_simple_dir_in;
    }

    return 0;
}

/**
 * @brief 校验请求的引脚号是否在芯片范围内
 *
 * @param[in] chip GPIO 芯片
 * @param[in] gpio_pin 引脚号
 *
 * @return 引脚合法返回 0，越界返回 @c -EINVAL
 */

static int bgpio_request(struct gpio_chip *chip, unsigned gpio_pin)
{
    if (gpio_pin < chip->ngpio) {
        return 0;
    }

    return -EINVAL;
}

/**
 * @brief 初始化一个内存映射 GPIO 芯片
 *
 * @details 要求 size 为以字节计、2 的幂的寄存器宽度，换算出的位宽不得
 *          超过 BITS_PER_LONG。随后初始化锁、标签、编号与请求回调，
 *          依次建立 I/O 访问器、寄存器读写函数与方向回调，最后把
 *          data、set、dir 寄存器的当前值读入影子变量。
 *
 * @param[in,out] gc 待初始化的 GPIO 芯片
 * @param[in] dev 父设备，用于取得标签
 * @param[in] size 单个寄存器宽度（字节）
 * @param[in] dat 数据寄存器
 * @param[in] set 置位寄存器，可为 NULL
 * @param[in] clr 清除寄存器，可为 NULL
 * @param[in] dirout 输出方向寄存器，可为 NULL
 * @param[in] dirin 输入方向寄存器，可为 NULL
 * @param[in] flags 控制器标志
 *
 * @return 成功返回 0；尺寸非法或各项建立失败时返回对应错误码
 */

int bgpio_init(
    struct gpio_chip *gc, struct device *dev, uint64_t size, void __iomem *dat, void __iomem *set, void __iomem *clr, void __iomem *dirout,
    void __iomem *dirin, uint64_t flags)
{
    int ret;

    if (!is_power_of_2(size)) {
        return -EINVAL;
    }

    gc->bgpio_bits = size * 8;

    if (gc->bgpio_bits > BITS_PER_LONG) {
        return -EINVAL;
    }

    spin_lock_init(&gc->bgpio_lock);
    gc->parent  = dev;
    gc->label   = dev_name(dev);
    gc->base    = -1;
    gc->ngpio   = gc->bgpio_bits;
    gc->request = bgpio_request;

    ret         = bgpio_setup_io(gc, dat, set, clr, flags);

    if (ret) {
        return ret;
    }

    ret = bgpio_setup_accessors(dev, gc, flags & BGPIOF_BIG_ENDIAN, flags & BGPIOF_BIG_ENDIAN_BYTE_ORDER);

    if (ret) {
        return ret;
    }

    ret = bgpio_setup_direction(gc, dirout, dirin, flags);

    if (ret) {
        return ret;
    }

    gc->bgpio_data = gc->read_reg(gc->reg_dat);

    if (gc->set == bgpio_set_set && !(flags & BGPIOF_UNREADABLE_REG_SET)) {
        gc->bgpio_data = gc->read_reg(gc->reg_set);
    }

    if (gc->reg_dir && !(flags & BGPIOF_UNREADABLE_REG_DIR)) {
        gc->bgpio_dir = gc->read_reg(gc->reg_dir);
    }

    return ret;
}

EXPORT_SYMBOL_GPL(bgpio_init);

#if IS_ENABLED(CONFIG_GPIO_GENERIC_PLATFORM)

#if 0

/**
 * @brief 按名称映射平台设备的 MMIO 资源
 *
 * @details 取指定名称的内存资源，校验其大小与期望值一致，申请资源区域
 *          并完成映射。
 *
 * @param[in] pdev 平台设备
 * @param[in] name 资源名
 * @param[in] sane_sz 期望的资源大小
 *
 * @return 成功返回映射后的虚拟地址；资源不存在返回 NULL；大小不符、
 *         区域被占用或映射失败时返回错误指针
 *
 * @note 该函数位于 @c \#if 0 中，函数体的 `*err = 0;` 还引用了未声明
 *       的标识符，从未参与编译。属代码现状，本批仅登记不改。
 */

static void __iomem *bgpio_map(struct platform_device *pdev,
                               const char *name,
                               resource_size_t sane_sz)
{
    struct device *dev = &pdev->dev;
    struct resource *r;
    resource_size_t start;
    resource_size_t size;
    void __iomem *ret;

    *err = 0;

    r = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);

    if (!r)
        return NULL;

    size = resource_size(r);

    if (size != sane_sz)
        return ERR_PTR(-EINVAL);

    start = r->start;

    if (!devm_request_mem_region(dev, start, size, r->name))
        return ERR_PTR(-EBUSY);

    ret = devm_ioremap(dev, start, size);

    if (!ret)
        return ERR_PTR(-ENOMEM);

    return ret;
}

#ifdef CONFIG_OF
static const struct of_device_id bgpio_of_match[] = {
    { .compatible = "brcm,bcm6345-gpio" },
    { .compatible = "wd,mbl-gpio" },
    { }
};
MODULE_DEVICE_TABLE(of, bgpio_of_match);

/**
 * @brief 从设备树解析通用 GPIO 的平台数据
 *
 * @details 仅当设备匹配内建 compatible 表时解析：分配平台数据、把基址
 *          设为动态分配，并根据设备树属性补充大端字节序与只读标志。
 *
 * @param[in] pdev 平台设备
 * @param[in,out] flags 控制器标志，按设备树属性追加
 *
 * @return 不匹配返回 NULL；内存不足返回错误指针；否则返回平台数据
 *
 * @note 该函数位于 @c \#if 0 中，未参与编译。属代码现状，本批仅登记不改。
 */

static struct bgpio_pdata *bgpio_parse_dt(struct platform_device *pdev,
        uint64_t *flags)
{
    struct bgpio_pdata *pdata;

    if (!of_match_device(bgpio_of_match, &pdev->dev))
        return NULL;

    pdata = devm_kzalloc(&pdev->dev, sizeof(struct bgpio_pdata),
                         GFP_KERNEL);

    if (!pdata)
        return ERR_PTR(-ENOMEM);

    pdata->base = -1;

    if (of_device_is_big_endian(pdev->dev.of_node))
        *flags |= BGPIOF_BIG_ENDIAN_BYTE_ORDER;

    if (of_property_read_bool(pdev->dev.of_node, "no-output"))
        *flags |= BGPIOF_NO_OUTPUT;

    return pdata;
}
#else
/**
 * @brief 未启用设备树时的平台数据解析桩
 *
 * @param[in] pdev 平台设备（未使用）
 * @param[in,out] flags 控制器标志（未使用）
 *
 * @return 始终返回 NULL
 *
 * @note 该函数位于 @c \#if 0 中，未参与编译。属代码现状，本批仅登记不改。
 */

static struct bgpio_pdata *bgpio_parse_dt(struct platform_device *pdev,
        uint64_t *flags)
{
    return NULL;
}
#endif /* CONFIG_OF */

/**
 * @brief 平台设备的通用 GPIO 探测
 *
 * @details 解析设备树或平台数据取得标志，按名称映射 dat/set/clr/
 *          dirout/dirin 五组寄存器，初始化 gpio_chip 后用平台数据覆盖
 *          标签、基址与引脚数，最后注册芯片。
 *
 * @param[in] pdev 平台设备
 *
 * @return 成功返回 0，否则返回映射、初始化或注册的错误码
 *
 * @note 该函数位于 @c \#if 0 中，未参与编译。属代码现状，本批仅登记不改。
 */

static int bgpio_pdev_probe(struct platform_device *pdev)
{
    struct device *dev = &pdev->dev;
    struct resource *r;
    void __iomem *dat;
    void __iomem *set;
    void __iomem *clr;
    void __iomem *dirout;
    void __iomem *dirin;
    uint64_t size;
    uint64_t flags = 0;
    int err;
    struct gpio_chip *gc;
    struct bgpio_pdata *pdata;

    pdata = bgpio_parse_dt(pdev, &flags);

    if (IS_ERR(pdata))
        return PTR_ERR(pdata);

    if (!pdata) {
        pdata = dev_get_platdata(dev);
        flags = pdev->id_entry->driver_data;
    }

    r = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dat");

    if (!r)
        return -EINVAL;

    size = resource_size(r);

    dat = bgpio_map(pdev, "dat", size);

    if (IS_ERR(dat))
        return PTR_ERR(dat);

    set = bgpio_map(pdev, "set", size);

    if (IS_ERR(set))
        return PTR_ERR(set);

    clr = bgpio_map(pdev, "clr", size);

    if (IS_ERR(clr))
        return PTR_ERR(clr);

    dirout = bgpio_map(pdev, "dirout", size);

    if (IS_ERR(dirout))
        return PTR_ERR(dirout);

    dirin = bgpio_map(pdev, "dirin", size);

    if (IS_ERR(dirin))
        return PTR_ERR(dirin);

    gc = devm_kzalloc(&pdev->dev, sizeof(*gc), GFP_KERNEL);

    if (!gc)
        return -ENOMEM;

    err = bgpio_init(gc, dev, size, dat, set, clr, dirout, dirin, flags);

    if (err)
        return err;

    if (pdata) {
        if (pdata->label)
            gc->label = pdata->label;

        gc->base = pdata->base;

        if (pdata->ngpio > 0)
            gc->ngpio = pdata->ngpio;
    }

    platform_set_drvdata(pdev, gc);

    return gpiochip_add(gc);
}

/**
 * @brief 平台设备的通用 GPIO 注销
 *
 * @param[in] pdev 平台设备
 *
 * @return gpiochip_remove() 的返回值
 *
 * @note 该函数位于 @c \#if 0 中，未参与编译。属代码现状，本批仅登记不改。
 */

static int bgpio_pdev_remove(struct platform_device *pdev)
{
    struct gpio_chip *gc = platform_get_drvdata(pdev);

    return gpiochip_remove(gc);
}

static const struct platform_device_id bgpio_id_table[] = {
    { "basic-mmio-gpio", },
    { "basic-mmio-gpio-be", },
    {},
};
MODULE_DEVICE_TABLE(platform, bgpio_id_table);

static struct platform_driver bgpio_driver = {
    .driver = {
        .name = "basic-mmio-gpio",
    },
    .id_table = bgpio_id_table,
    .probe = bgpio_pdev_probe,
    .remove = bgpio_pdev_remove,
};

module_platform_driver(bgpio_driver);

#else

/**
 * @brief 按名称映射设备树中的 MMIO 寄存器
 *
 * @details 先确认设备树中存在该名称的寄存器集合，再按名称映射。名称
 *          不存在时返回 NULL，表示该组寄存器为可选配置。
 *
 * @param[in] dev 设备
 * @param[in] name 寄存器名
 *
 * @return 成功返回虚拟地址；寄存器集合不存在返回 NULL；映射失败返回
 *         错误指针
 */

static void *bgpio_map(vmm_device_t *dev, const char *name)
{
    int            rc;
    virtual_addr_t ret;

    rc = vmm_device_tree_regname_to_regset(dev->of_node, name);

    if (rc < 0) {
        return NULL;
    }

    rc = vmm_device_tree_regmap_byname(dev->of_node, &ret, name);

    if (rc) {
        return VMM_ERR_RR_PTR(rc);
    }

    return (void *)ret;
}

/**
 * @brief 解除按名称映射的 MMIO 寄存器
 *
 * @param[in] dev 设备
 * @param[in] reg 寄存器虚拟地址，为 NULL 时直接返回
 * @param[in] name 寄存器名
 */

static void bgpio_unmap(vmm_device_t *dev, void *reg, const char *name)
{
    virtual_addr_t regva = (virtual_addr_t)reg;

    if (!reg) {
        return;
    }

    vmm_device_tree_regunmap_byname(dev->of_node, regva, name);
}

static struct vmm_device_tree_nodeid bgpio_of_match[] = {
    {.compatible = "brcm,bcm6345-gpio"},
    {.compatible = "wd,mbl-gpio"},
    {.compatible = "bgpio,generic"},
    {/* end of list */},
};

/**
 * @brief 从设备树解析通用 GPIO 的平台数据
 *
 * @details 分配设备托管内存并把基址设为动态分配，再根据设备树属性
 *          补充大端字节序与只读标志。
 *
 * @param[in] dev 设备
 * @param[in,out] flags 控制器标志，按设备树属性追加
 *
 * @return 成功返回平台数据，内存不足返回错误指针
 */

static struct bgpio_pdata *bgpio_parse_dt(vmm_device_t *dev, uint64_t *flags)
{
    struct bgpio_pdata *pdata;

    pdata = vmm_devm_zalloc(dev, sizeof(struct bgpio_pdata));

    if (!pdata) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    pdata->base = -1;

    if (vmm_device_tree_is_reg_big_endian(dev->of_node)) {
        *flags |= BGPIOF_BIG_ENDIAN_BYTE_ORDER;
    }

    if (vmm_device_tree_getattr(dev->of_node, "no-output")) {
        *flags |= BGPIOF_NO_OUTPUT;
    }

    return pdata;
}

/**
 * @brief 通用 GPIO 设备探测
 *
 * @details 解析设备树取得标志，以 dat 资源的尺寸作为寄存器宽度，按名称
 *          映射 dat/set/clr/dirout/dirin，初始化 gpio_chip 后用平台数据
 *          覆盖标签、基址与引脚数，最后注册芯片。
 *
 * @param[in] dev 设备
 *
 * @return 成功返回 0；映射、初始化或注册失败时返回对应错误码
 *
 * @note bgpio_parse_dt() 只会返回有效指针或错误指针，`if (!pdata)` 分支
 *       不可达；该分支还会把 `of_node->system_data` 直接当作
 *       @c bgpio_pdata 使用而不做类型校验。属代码现状，本批仅登记不改。
 */

static int bgpio_probe(vmm_device_t *dev)
{
    int                 err;
    void               *dat;
    void               *set;
    void               *clr;
    void               *dirout;
    void               *dirin;
    physical_size_t     size  = 0;
    uint64_t            flags = 0;
    struct gpio_chip   *gc;
    struct bgpio_pdata *pdata;

    pdata = bgpio_parse_dt(dev, &flags);

    if (VMM_IS_ERR(pdata)) {
        return VMM_PTR_ERR(pdata);
    }

    if (!pdata) {
        pdata = dev->of_node->system_data;
    }

    err = vmm_device_tree_regname_to_regset(dev->of_node, "dat");

    if (err < 0) {
        return err;
    }

    err = vmm_device_tree_regsize(dev->of_node, &size, err);

    if (err) {
        return err;
    }

    dat = bgpio_map(dev, "dat");

    if (VMM_IS_ERR(dat)) {
        return VMM_PTR_ERR(dat);
    }

    set = bgpio_map(dev, "set");

    if (VMM_IS_ERR(set)) {
        return VMM_PTR_ERR(set);
    }

    clr = bgpio_map(dev, "clr");

    if (VMM_IS_ERR(clr)) {
        return VMM_PTR_ERR(clr);
    }

    dirout = bgpio_map(dev, "dirout");

    if (VMM_IS_ERR(dirout)) {
        return VMM_PTR_ERR(dirout);
    }

    dirin = bgpio_map(dev, "dirin");

    if (VMM_IS_ERR(dirin)) {
        return VMM_PTR_ERR(dirin);
    }

    gc = vmm_devm_zalloc(dev, sizeof(*gc));

    if (!gc) {
        return VMM_ERR_NOMEM;
    }

    err = bgpio_init(gc, dev, size, dat, set, clr, dirout, dirin, flags);

    if (err) {
        return err;
    }

    if (pdata) {
        if (pdata->label) {
            gc->label = pdata->label;
        }

        gc->base = pdata->base;

        if (pdata->ngpio > 0) {
            gc->ngpio = pdata->ngpio;
        }
    }

    vmm_device_driver_set_data(dev, gc);

    return gpiochip_add(gc);
}

/**
 * @brief 通用 GPIO 设备注销
 *
 * @details 注销 gpiochip，并按名称解除 dat/set/clr 以及实际存在的
 *          dirout 或 dirin 寄存器映射。
 *
 * @param[in] dev 设备
 *
 * @return 始终返回 @c VMM_OK
 *
 * @note gpiochip_remove() 的返回值被忽略。属代码现状，本批仅登记不改。
 */

static int bgpio_remove(vmm_device_t *dev)
{
    struct gpio_chip *gc = vmm_device_driver_get_data(dev);

    gpiochip_remove(gc);

    bgpio_unmap(dev, gc->reg_dat, "dat");
    bgpio_unmap(dev, gc->reg_set, "set");
    bgpio_unmap(dev, gc->reg_clr, "clr");

    if (vmm_device_tree_regname_to_regset(dev->of_node, "dirout") >= 0) {
        bgpio_unmap(dev, gc->reg_dir, "dirout");
    } else if (vmm_device_tree_regname_to_regset(dev->of_node, "dirin") >= 0) {
        bgpio_unmap(dev, gc->reg_dir, "dirin");
    }

    return VMM_OK;
}

static vmm_driver_t bgpio_driver = {
    .name        = "bgpio",
    .match_table = bgpio_of_match,
    .probe       = bgpio_probe,
    .remove      = bgpio_remove,
};

/**
 * @brief 驱动初始化入口：注册通用 GPIO 驱动
 *
 * @return vmm_device_driver_register_driver() 的返回值
 */

static int __init bgpio_driver_init(void)
{
    return vmm_device_driver_register_driver(&bgpio_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit bgpio_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&bgpio_driver);
}

VMM_DECLARE_MODULE("Generic GPIO driver", "Anup Patel", "GPL", 1, bgpio_driver_init, bgpio_driver_exit);

#endif

#endif /* CONFIG_GPIO_GENERIC_PLATFORM */

#if 0
MODULE_DESCRIPTION("Driver for basic memory-mapped GPIO controllers");
MODULE_AUTHOR("Anton Vorontsov <cbouatmailru@gmail.com>");
MODULE_LICENSE("GPL");
#endif
