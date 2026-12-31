/**
 * @file drivers/pinctrl/bcm/pinctrl-bcm2835.c
 * @brief 中文简要说明
 */
/*
 * Driver for Broadcom BCM2835 GPIO unit (pinctrl + GPIO)
 *
 * Copyright (C) 2012 Chris Boot, Simon Arlott, Stephen Warren
 *
 * This driver is inspired by:
 * pinctrl-nomadik.c, please see original file for copyright information
 * pinctrl-tegra.c, please see original file for copyright information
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
 */

/**
 * @file pinctrl-bcm2835.c
 * @brief BCM2835 GPIO 控制器的引脚控制与 GPIO 驱动（Xvisor 移植版）
 *
 * @details 本文件把 Broadcom BCM2835 的 GPIO 单元同时接到两侧框架上：对
 *          pinctrl 框架暴露分组、复用（mux）与引脚配置（pinconf）回调，对
 *          GPIO 框架暴露一个 gpio_chip，并为通用事件中断提供中断控制器回调。
 *          寄存器布局与关键流程如下：
 *
 *          - 功能选择：GPFSEL0 起始的每 4 字节寄存器容纳 10 个引脚，每引脚占
 *            3 位域，FSEL_REG 与 FSEL_SHIFT 分别给出 bank 偏移与域内移位。
 *            备用功能编码为 2 到 7，其中 ALT5 对应取值 2、ALT4 对应取值 3，
 *            与数值大小顺序并不一致，只能靠 bcm2835_functions 表还原名称。
 *            功能切换总是先中转 GPIO_IN，唯一例外是原值与目标值已相等时提前
 *            返回；GPFSEL 的写入是读-改-写，同寄存器内其余 9 个引脚的位域由
 *            读出的旧值回填。
 *            方向选择复用同一组位域：输入取值 0、输出取值 1，因此
 *            gpio_in 与 gpio_out 在硬件上是两个可独立复用的功能。
 *          - 电平输出：GPSET0 与 GPCLR0 是分体寄存器，对某位写 1 即置位或清零，
 *            写 0 无副作用，因此 bcm2835_gpio_set_bit 不做读-改-写，也就不会与
 *            同 bank 其他引脚的并发写互相覆盖。GPLEV0 为只读的引脚实际电平。
 *          - 上下拉：没有可查询的位域，只能通过外设总线异步序列配置：先写
 *            GPPUD 选择模式，等待约 150 微秒，再把目标位写进对应 bank 的
 *            GPPUDCLK0 锁存，再等待约 150 微秒，最后把 GPPUDCLK 清零。该序列
 *            不加锁，也不校验所假设的时钟频率。
 *          - 事件中断：GPEDS 记录事件状态（写 1 清除），GPREN、GPFEN、GPHEN、
 *            GPLEN、GPAREN、GPAFEN 六组寄存器分别使能上升沿、下降沿、高电平、
 *            低电平、异步上升沿与异步下降沿检测；本驱动只使用前四组。54 个
 *            GPIO 分成 bank0（0 到 31）与 bank1（32 到 53）两个寄存器 bank，
 *            而 3 条中断线按组划分：第 0 组覆盖 GPIO 0 到 27，第 1 组跨
 *            bank0 高 4 位与 bank1 低 14 位、覆盖 GPIO 28 到 45，第 2 组覆盖
 *            GPIO 46 到 53，因此一次中断可能需要扫描两个 bank。
 *          - 中断模式：按组（irq 数组与 irq_data 表，每条中断线一个回调，用
 *            irqgroup 区分掩码）与按引脚（irq_domain 线性映射 54 个 hwirq，
 *            配 irq_chip 的使能、屏蔽、类型与应答回调，并用 enabled_irq_map
 *            位图记录每 bank 内已使能的引脚）两种方式并存。
 *          - 边沿检测：类型切换利用"配置函数按 irq_type 数组内容选择寄存器"
 *            这一点，临时把数组改成对侧类型，从而只关或只开半边寄存器。
 *          - 模块入口：以 Xvisor 的模块声明宏注册驱动，probe 里映射寄存器、
 *            建立中断域、清零事件检测标志、申请 3 条中断线、登记 gpio_chip、
 *            注册 pinctrl 描述符并挂上 gpio range。
 *
 * @note gpiochip_get_data 在本文件里被重新定义为 container_of 表达式并在宏体
 *       末尾带一个分号，因此所有使用它的初始化语句展开后都会多出一条空语句；
 *       C 语法允许，功能不受影响，属代码现状，本批仅登记不改。
 */

#if 0  // Non existing includes
#include <linux/irqdesc.h>
#endif

#include <asm-generic/bug.h>
#include <linux/bitmap.h>
#include <linux/bug.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/driver.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irq_domain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/types.h>

// undef DEBUG to suppress debug output
/*#define DEBUG*/
#undef DEBUG

#ifdef DEBUG
#define DPRINTF(fmt, ...) vmm_printf("\t[%s] " fmt, __PRETTY_FUNCTION__, ##__VA_ARGS__)
#else
#define DPRINTF(fmt, ...)
#endif

#define MODULE_DESC             "Rasberry Pi3 pinctrl driver"
#define MODULE_AUTHOR           "Vincent Bonnevalle"
#define MODULE_LICENSE          "GPL"
#define MODULE_IPRIORITY        (2)
#define MODULE_INIT             bcm2835_pinctrl_init
#define MODULE_EXIT             bcm2835_pinctrl_exit

/* Required for some functions, avoid modifying those functions */
#define gpiochip_get_data(chip) container_of(chip, struct bcm2835_pinctrl, gpio_chip);

#define MODULE_NAME             "pinctrl-bcm2835"
#define BCM2835_NUM_GPIOS       54
#define BCM2835_NUM_BANKS       2
#define BCM2835_NUM_IRQS        3

#define BCM2835_PIN_BITMAP_SZ   DIV_ROUND_UP(BCM2835_NUM_GPIOS, sizeof(uint64_t) * 8)

/* GPIO register offsets */
#define GPFSEL0                 0x0  /* Function Select */
#define GPSET0                  0x1c /* Pin Output Set */
#define GPCLR0                  0x28 /* Pin Output Clear */
#define GPLEV0                  0x34 /* Pin Level */
#define GPEDS0                  0x40 /* Pin Event Detect Status */
#define GPREN0                  0x4c /* Pin Rising Edge Detect Enable */
#define GPFEN0                  0x58 /* Pin Falling Edge Detect Enable */
#define GPHEN0                  0x64 /* Pin High Detect Enable */
#define GPLEN0                  0x70 /* Pin Low Detect Enable */
#define GPAREN0                 0x7c /* Pin Async Rising Edge Detect */
#define GPAFEN0                 0x88 /* Pin Async Falling Edge Detect */
#define GPPUD                   0x94 /* Pin Pull-up/down Enable */
#define GPPUDCLK0               0x98 /* Pin Pull-up/down Enable Clock */

#define FSEL_REG(p)             (GPFSEL0 + (((p) / 10) * 4))
#define FSEL_SHIFT(p)           (((p) % 10) * 3)
#define GPIO_REG_OFFSET(p)      ((p) / 32)
#define GPIO_REG_SHIFT(p)       ((p) % 32)

/**
 * @brief 中断域的操作表，只提供一个最朴素的下标翻译回调
 *
 * 转换回调指向"把设备树给出的单元素下标直接当作硬件中断号"的实现，正好配合
 * 探测阶段建立的线性映射域；表里被注释掉的一行是本工程另备的一套转换入口。
 * 本表没有登记映射与撤销映射的回调，因此中断域只做单向的编号换算。
 */
const struct vmm_host_irq_domain_ops irq_domain_simple_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
    /* .xlate = extirq_xlate, */
};

/**
 * @enum bcm2835_pinconf_param
 * @brief 本驱动支持的 pinconf 参数种类
 *
 * 打包时高位放参数号、低位放取值，见 BCM2835_PINCONF_PACK。目前只有
 * PULL 一项，因此该枚举只有一个成员，未列出的参数在 bcm2835_pinconf_set
 * 里一律按非法参数拒绝。
 */
enum bcm2835_pinconf_param {
    /* argument: bcm2835_pinconf_pull */
    BCM2835_PINCONF_PARAM_PULL,
};

/**
 * @enum bcm2835_pinconf_pull
 * @brief 上下拉模式的取值，直接写进 GPPUD 寄存器的低两位
 *
 * 依次为零驱（既不上拉也不下拉）、下拉、上拉；取值 3 未被命名，
 * 但 bcm2835_pinconf_set 只把 GPPUD 的低两位掩掉 arg，写入 3 也能通过。
 */
enum bcm2835_pinconf_pull {
    BCM2835_PINCONFIG_PULL_NONE,
    BCM2835_PINCONFIG_PULL_DOWN,
    BCM2835_PINCONFIG_PULL_UP,
};

#define BCM2835_PINCONF_PACK(_param_, _arg_) ((_param_) << 16 | (_arg_))
#define BCM2835_PINCONF_UNPACK_PARAM(_conf_) ((_conf_) >> 16)
#define BCM2835_PINCONF_UNPACK_ARG(_conf_)   ((_conf_) & 0xffff)

/**
 * @struct bcm2835_gpio_irqdata
 * @brief 一条 GPIO 中断线的回调参数
 *
 * - pc：该中断线所属的驱动实例，即中断处理程序要访问的控制器上下文
 * - irqgroup：中断线编号，取 0 到 2，决定处理程序扫描哪个 bank 以及用哪段
 *   掩码筛掉不属于本组的引脚
 */
struct bcm2835_gpio_irqdata {
    struct bcm2835_pinctrl *pc;
    int                     irqgroup;
};

/**
 * @struct bcm2835_pinctrl
 * @brief BCM2835 GPIO 单元的驱动实例，同时承载 pinctrl、gpio_chip 与中断控制器三份身份
 *
 * - dev：拥有本实例的设备，dev_dbg 与各类资源分配都挂在它上面
 * - base：寄存器组的映射基址，后续所有偏移都按寄存器手册以字节计
 * - irq：3 条 GPIO 中断线在宿主中断控制器上的编号，解析失败时为 0
 * - enabled_irq_map：每 bank 一个 64 位位图，记录该 bank 内已使能的引脚位；
 *   注释假定每 bank 独占一个字以省去更细的锁，实际读写仍在自旋锁下进行
 * - irq_type：按 GPIO 号存放的当前触发类型，是事件使能寄存器选路的唯一依据
 * - pctl_dev：pinctrl_register 返回的控制器句柄，也用作 drvdata 的反查目标
 * - irq_domain：GPIO 号到 Linux 中断号的线性映射域，容量为 54 个 hwirq
 * - gpio_chip：由静态模板 bcm2835_gpio_chip 复制而来，再补上父设备与设备节点
 * - gpio_range：登记给 pinctrl 框架的 GPIO 编号区间，用于把复用请求转回本驱动
 * - irq_data：每中断线一份的回调参数表，与 irq 数组同下标
 * - gpio_desc：本意是存放每引脚的 gpio 描述符指针，但数组长度写成了中断线条数
 *   而非引脚数，且整个 probe 过程从未赋值
 * - irq_lock：每 bank 一把自旋锁，保护位图与事件使能寄存器的成对修改
 */
struct bcm2835_pinctrl {
    struct device *dev;
    void __iomem  *base;
    int            irq[BCM2835_NUM_IRQS];

    /* note: locking assumes each bank will have its own uint64_t */
    uint64_t enabled_irq_map[BCM2835_NUM_BANKS];
    uint32_t irq_type[BCM2835_NUM_GPIOS];

    pinctrl_device_t         *pctl_dev;
    struct irq_domain        *irq_domain;
    struct gpio_chip          gpio_chip;
    struct pinctrl_gpio_range gpio_range;

    struct bcm2835_gpio_irqdata irq_data[BCM2835_NUM_IRQS];
    struct gpio_desc           *gpio_desc[BCM2835_NUM_IRQS];
    spinlock_t                  irq_lock[BCM2835_NUM_BANKS];
};

/**
 * @brief 从中断线数据里取出 gpio_chip，再借它的回调换算硬件中断号
 *
 * 中断线数据指向的芯片私有数据其实是 gpio_chip 地址；本函数调用该芯片的
 * to_irq 回调，期望得到本 irq_data 所描述引脚的中断号。实际传入的引脚偏移
 * 被写死为 0，因此不论哪一路中断数据都只会得到 GPIO 0 映射出的中断号。
 * 下游的使能、屏蔽、类型与应答回调都依赖本函数取引脚号。
 *
 * @param[in] d 中断框架给出的每中断线数据，本函数只用它取芯片私有数据
 *
 * @return GPIO 0 对应的中断号；尚未建立映射时为 0
 *
 * @note 偏移常量 0 使换算结果与请求的引脚号脱钩，本文件内所有中断回调因此
 *       都只能操作第 0 号引脚；属代码现状，本批仅登记不改。
 */
static inline irq_hw_number_t irqd_to_hw_irq(struct irq_data *d)
{
    struct gpio_chip *gc = irq_data_get_irq_chip_data(d);
    return gc->to_irq(gc, 0);
}

// FIXME should work (work in gpiolib.c)
/*static struct lock_class_key gpio_lock_class;*/

/* pins are just named GPIO0..GPIO53 */
#define BCM2835_GPIO_PIN(a) PINCTRL_PIN(a, "gpio" #a)

/**
 * @brief 全部引脚的描述符表，共五十四项，名字统一为 gpio 加编号
 *
 * 原注释说明引脚就叫 GPIO0 到 GPIO53。表项由上面的生成宏批量展开，每项只给出
 * 引脚号与名字，不含功能信息，因为功能名另有独立的一张表；名字的拼成依赖宏
 * 参数字面量的字符串化能力。数组下标即引脚号，多处回调都直接用引脚号索引它。
 */
static struct pinctrl_pin_desc bcm2835_gpio_pins[] = {
    BCM2835_GPIO_PIN(0),  BCM2835_GPIO_PIN(1),  BCM2835_GPIO_PIN(2),  BCM2835_GPIO_PIN(3),  BCM2835_GPIO_PIN(4),  BCM2835_GPIO_PIN(5),
    BCM2835_GPIO_PIN(6),  BCM2835_GPIO_PIN(7),  BCM2835_GPIO_PIN(8),  BCM2835_GPIO_PIN(9),  BCM2835_GPIO_PIN(10), BCM2835_GPIO_PIN(11),
    BCM2835_GPIO_PIN(12), BCM2835_GPIO_PIN(13), BCM2835_GPIO_PIN(14), BCM2835_GPIO_PIN(15), BCM2835_GPIO_PIN(16), BCM2835_GPIO_PIN(17),
    BCM2835_GPIO_PIN(18), BCM2835_GPIO_PIN(19), BCM2835_GPIO_PIN(20), BCM2835_GPIO_PIN(21), BCM2835_GPIO_PIN(22), BCM2835_GPIO_PIN(23),
    BCM2835_GPIO_PIN(24), BCM2835_GPIO_PIN(25), BCM2835_GPIO_PIN(26), BCM2835_GPIO_PIN(27), BCM2835_GPIO_PIN(28), BCM2835_GPIO_PIN(29),
    BCM2835_GPIO_PIN(30), BCM2835_GPIO_PIN(31), BCM2835_GPIO_PIN(32), BCM2835_GPIO_PIN(33), BCM2835_GPIO_PIN(34), BCM2835_GPIO_PIN(35),
    BCM2835_GPIO_PIN(36), BCM2835_GPIO_PIN(37), BCM2835_GPIO_PIN(38), BCM2835_GPIO_PIN(39), BCM2835_GPIO_PIN(40), BCM2835_GPIO_PIN(41),
    BCM2835_GPIO_PIN(42), BCM2835_GPIO_PIN(43), BCM2835_GPIO_PIN(44), BCM2835_GPIO_PIN(45), BCM2835_GPIO_PIN(46), BCM2835_GPIO_PIN(47),
    BCM2835_GPIO_PIN(48), BCM2835_GPIO_PIN(49), BCM2835_GPIO_PIN(50), BCM2835_GPIO_PIN(51), BCM2835_GPIO_PIN(52), BCM2835_GPIO_PIN(53),
};

/* one pin per group */
static const char *const bcm2835_gpio_groups[] = {
    "gpio0",  "gpio1",  "gpio2",  "gpio3",  "gpio4",  "gpio5",  "gpio6",  "gpio7",  "gpio8",  "gpio9",  "gpio10", "gpio11", "gpio12", "gpio13",
    "gpio14", "gpio15", "gpio16", "gpio17", "gpio18", "gpio19", "gpio20", "gpio21", "gpio22", "gpio23", "gpio24", "gpio25", "gpio26", "gpio27",
    "gpio28", "gpio29", "gpio30", "gpio31", "gpio32", "gpio33", "gpio34", "gpio35", "gpio36", "gpio37", "gpio38", "gpio39", "gpio40", "gpio41",
    "gpio42", "gpio43", "gpio44", "gpio45", "gpio46", "gpio47", "gpio48", "gpio49", "gpio50", "gpio51", "gpio52", "gpio53",
};

/**
 * @enum bcm2835_fsel
 * @brief 功能选择位域的七个合法编码、功能表长度与位域掩码
 *
 * 输入取零、输出取一，两者与方向请求共用同一组 3 位域；其余六个是备用功能。
 * 枚举名里的数字与数值并不成顺序——名为 alt4 的成员取三、名为 alt5 的成员取二。
 * 计数八用作功能名表的表长，掩码七用于从 GPFSEL 寄存器里取出单个引脚的位域。
 */
enum bcm2835_fsel {
    BCM2835_FSEL_GPIO_IN  = 0,
    BCM2835_FSEL_GPIO_OUT = 1,
    BCM2835_FSEL_ALT0     = 4,
    BCM2835_FSEL_ALT1     = 5,
    BCM2835_FSEL_ALT2     = 6,
    BCM2835_FSEL_ALT3     = 7,
    BCM2835_FSEL_ALT4     = 3,
    BCM2835_FSEL_ALT5     = 2,
    BCM2835_FSEL_COUNT    = 8,
    BCM2835_FSEL_MASK     = 0x7,
};

static const char *const bcm2835_functions[BCM2835_FSEL_COUNT] = {
    [BCM2835_FSEL_GPIO_IN] = "gpio_in", [BCM2835_FSEL_GPIO_OUT] = "gpio_out", [BCM2835_FSEL_ALT0] = "alt0", [BCM2835_FSEL_ALT1] = "alt1",
    [BCM2835_FSEL_ALT2] = "alt2",       [BCM2835_FSEL_ALT3] = "alt3",         [BCM2835_FSEL_ALT4] = "alt4", [BCM2835_FSEL_ALT5] = "alt5",
};

#if 0  // suppress unused warnings
static const char * const irq_type_names[] = {
    [IRQ_TYPE_NONE] = "none",
    [IRQ_TYPE_EDGE_RISING] = "edge-rising",
    [IRQ_TYPE_EDGE_FALLING] = "edge-falling",
    [IRQ_TYPE_EDGE_BOTH] = "edge-both",
    [IRQ_TYPE_LEVEL_HIGH] = "level-high",
    [IRQ_TYPE_LEVEL_LOW] = "level-low",
};
#endif

/**
 * @brief 从寄存器映射基址按偏移读出一个 32 位寄存器值
 *
 * 全文件唯一的读取入口，直接落到 readl，不加锁、不检查偏移范围，也不区分
 * 只写寄存器；调用方需自行把 bank 增量（GPIO_REG_OFFSET 乘 4）加进偏移。
 *
 * @param[in] pc  驱动实例，提供寄存器映射基址
 * @param[in] reg 相对基址的字节偏移，通常为偏移宏与 bank 增量之和
 *
 * @return 该寄存器的当前内容
 */
static inline uint32_t bcm2835_gpio_rd(struct bcm2835_pinctrl *pc, unsigned reg)
{
    return readl(pc->base + reg);
}

/**
 * @brief 向寄存器映射基址加偏移处写入一个 32 位值
 *
 * 全文件唯一的写入入口，直接落到 writel，不加锁也不做读回确认。对 GPSET、
 * GPCLR 与 GPEDS 这类"写 1 有效、写 0 无副作用"的寄存器，调用方只写入位掩码
 * 即可完成单边操作；对 GPPUDCLK 一类普通寄存器则靠写入 0 来撤销时钟脉冲。
 *
 * @param[in] pc  驱动实例，提供寄存器映射基址
 * @param[in] reg 相对基址的字节偏移
 * @param[in] val 要写入的 32 位内容
 */
static inline void bcm2835_gpio_wr(struct bcm2835_pinctrl *pc, unsigned reg, uint32_t val)
{
    writel(val, pc->base + reg);
}

/**
 * @brief 从寄存器映射基址按偏移读出给定引脚的那一位
 *
 * 先把寄存器偏移推进到 bit 所在的 bank，即加上 GPIO_REG_OFFSET 乘 4，再读该
 * 32 位寄存器并按 GPIO_REG_SHIFT 取出对应位。由于一次只读一个 bank，传入的
 * bit 既可以是 bank 内位序，也可以是绝对 GPIO 号，两种解释在同一 bank 内一致。
 *
 * @param[in] pc  驱动实例
 * @param[in] reg 该组寄存器第 0 bank 的偏移，如 GPLEV0 或 GPEDS0
 * @param[in] bit 位号，用于同时决定 bank 与 bank 内移位
 *
 * @return 该位的值，只能是 0 或 1
 */
static inline int bcm2835_gpio_get_bit(struct bcm2835_pinctrl *pc, unsigned reg, unsigned bit)
{
    reg += GPIO_REG_OFFSET(bit) * 4;
    return (bcm2835_gpio_rd(pc, reg) >> GPIO_REG_SHIFT(bit)) & 1;
}

/**
 * @brief 在分体置位或清零寄存器中把给定引脚那一位写成一
 *
 * 原注释强调这不是读-改-写周期：寄存器偏移同样先推进到 bit 所在 bank，随后
 * 只写入单个 BIT 值，同 bank 其他位全部写 0。对 GPSET0、GPCLR0 与 GPEDS0 这类
 * 单边寄存器，写 0 不产生任何动作，因而无需读出旧值，也不会覆盖并发操作的
 * 其他引脚；反过来说，用它操作普通读写寄存器会把其他位清零。
 *
 * @param[in] pc  驱动实例
 * @param[in] reg 单边置位类寄存器第 0 bank 的偏移，如 GPSET0、GPCLR0 或 GPEDS0
 * @param[in] bit 位号，决定 bank 增量与被写入的那一位
 */
static inline void bcm2835_gpio_set_bit(struct bcm2835_pinctrl *pc, unsigned reg, unsigned bit)
{
    reg += GPIO_REG_OFFSET(bit) * 4;
    bcm2835_gpio_wr(pc, reg, BIT(GPIO_REG_SHIFT(bit)));
}

/**
 * @brief 读出某个引脚当前的功能选择位域
 *
 * 从 FSEL_REG 给出的 GPFSEL 寄存器读回整值，右移 FSEL_SHIFT 后按 3 位掩码取值，
 * 结果直接当作 bcm2835_fsel 枚举返回；随后用该值索引 bcm2835_functions 打印调试
 * 信息。读-改-写序列不受锁保护，同一寄存器内另一引脚的配置可能落在读与写之间。
 *
 * @param[in] pc  驱动实例，提供寄存器基址与调试设备
 * @param[in] pin 引脚号 0 到 53，用于选定 GPFSEL 寄存器与位域位置
 *
 * @return 该引脚的当前功能编码；由于掩码只有 3 位，返回值恒落在 0 到 7 之间
 */
static inline enum bcm2835_fsel bcm2835_pinctrl_fsel_get(struct bcm2835_pinctrl *pc, unsigned pin)
{
    uint32_t          val    = bcm2835_gpio_rd(pc, FSEL_REG(pin));
    enum bcm2835_fsel status = (val >> FSEL_SHIFT(pin)) & BCM2835_FSEL_MASK;

    dev_dbg(pc->dev, "get %08x (%u => %s)\n", val, pin, bcm2835_functions[status]);

    return status;
}

/**
 * @brief 把某个引脚的功能切换成给定编码，必要时中转输入功能
 *
 * 先读出该引脚所在的 GPFSEL 寄存器并取出旧的 3 位域值：
 * 旧值与目标相等时立即返回，不产生任何写入；若旧值与目标都不是 gpio_in，
 * 则先清掉该位域并写入 gpio_in，把中间值整寄存器写回，再从同一个寄存器变量
 * 出发清位域、写入目标功能并第二次写回。也就是说除提前返回外，本函数至少
 * 写一次寄存器，两侧都非输入时写两次，两次写入之间引脚会短暂处于输入态。
 * 整个过程由读-改-写构成，不使用锁，同一寄存器里另外 9 个引脚的位域由读出
 * 的旧值回填。
 *
 * @param[in] pc   驱动实例，提供寄存器基址与调试设备
 * @param[in] pin  引脚号 0 到 53，决定 GPFSEL 寄存器与 3 位域移位
 * @param[in] fsel 目标功能编码，取 bcm2835_fsel 中的输入、输出或某个备用功能
 */
static inline void bcm2835_pinctrl_fsel_set(struct bcm2835_pinctrl *pc, unsigned pin, enum bcm2835_fsel fsel)
{
    uint32_t          val = bcm2835_gpio_rd(pc, FSEL_REG(pin));
    enum bcm2835_fsel cur = (val >> FSEL_SHIFT(pin)) & BCM2835_FSEL_MASK;

    dev_dbg(pc->dev, "read %08x (%u => %s)\n", val, pin, bcm2835_functions[cur]);

    if (cur == fsel) {
        return;
    }

    if (cur != BCM2835_FSEL_GPIO_IN && fsel != BCM2835_FSEL_GPIO_IN) {
        /* always transition through GPIO_IN */
        val &= ~(BCM2835_FSEL_MASK << FSEL_SHIFT(pin));
        val |= BCM2835_FSEL_GPIO_IN << FSEL_SHIFT(pin);

        dev_dbg(pc->dev, "trans %08x (%u <= %s)\n", val, pin, bcm2835_functions[BCM2835_FSEL_GPIO_IN]);
        bcm2835_gpio_wr(pc, FSEL_REG(pin), val);
    }

    val &= ~(BCM2835_FSEL_MASK << FSEL_SHIFT(pin));
    val |= fsel << FSEL_SHIFT(pin);

    dev_dbg(pc->dev, "write %08x (%u <= %s)\n", val, pin, bcm2835_functions[fsel]);
    bcm2835_gpio_wr(pc, FSEL_REG(pin), val);
}

/**
 * @brief 把芯片内某偏移处的 GPIO 配成输入方向
 *
 * 本函数不直接写寄存器，而是用芯片基号加偏移换算出全局 GPIO 编号，交给
 * pinctrl_gpio_direction_input；框架再按已登记的 gpio range 找回本驱动挂在
 * bcm2835_pmx_ops 上的 gpio_set_direction 回调，最终由 bcm2835_pinctrl_fsel_set
 * 把该引脚的功能位域写成输入编码，构成一次跨框架的回环。
 *
 * @param[in] chip   gpio_chip 实例，其基号在本驱动中固定为 0
 * @param[in] offset 芯片内引脚偏移，取值 0 到 53
 *
 * @return pinctrl 框架的返回值；找不到对应区间或目标功能不可用时为负错误码
 */
static int bcm2835_gpio_direction_input(struct gpio_chip *chip, unsigned offset)
{
    return pinctrl_gpio_direction_input(chip->base + offset);
}

/**
 * @brief 读取某个 GPIO 引脚的当前实际电平
 *
 * 用本文件自带的 gpiochip_get_data 宏（展开为 container_of）取回驱动实例，
 * 再从 GPLEV0 这组只读电平寄存器中取出偏移对应的位；偏移超过 31 时自动落到
 * bank1。宏体末尾自带分号，因此初始化语句后会多出一条空语句。
 *
 * @param[in] chip   gpio_chip 实例，用于反查驱动实例
 * @param[in] offset 芯片内引脚偏移，同时充当 bank 与位序的来源
 *
 * @return 引脚电平，0 或 1
 */
static int bcm2835_gpio_get(struct gpio_chip *chip, unsigned offset)
{
    struct bcm2835_pinctrl *pc = gpiochip_get_data(chip);

    return bcm2835_gpio_get_bit(pc, GPLEV0, offset);
}

/**
 * @brief 依据功能选择位域报告某个 GPIO 当前的方向
 *
 * 用 container_of 取回驱动实例后读取该引脚的 GPFSEL 位域：编码大于输出取值
 * 意味着落在某个备用功能上，硬件没有明确的方向语义，直接报参数非法；否则把
 * 是否等于输入编码这一布尔结果作为方向返回，即输入返回 1、输出返回 0。
 *
 * @param[in] chip   gpio_chip 实例，用于反查驱动实例
 * @param[in] offset 芯片内引脚偏移，同时用作 GPFSEL 的引脚号
 *
 * @return 输入方向返回 1，输出方向返回 0，处于备用功能时返回负无效参数错误码
 */
static int bcm2835_gpio_get_direction(struct gpio_chip *chip, uint32_t offset)
{
    struct bcm2835_pinctrl *pc   = container_of(chip, struct bcm2835_pinctrl, gpio_chip);
    enum bcm2835_fsel       fsel = bcm2835_pinctrl_fsel_get(pc, offset);

    /* Alternative function doesn't clearly provide a direction */
    if (fsel > BCM2835_FSEL_GPIO_OUT) {
        return -EINVAL;
    }

    return (fsel == BCM2835_FSEL_GPIO_IN);
}

/**
 * @brief 驱动某个 GPIO 引脚输出给定电平
 *
 * 取回驱动实例后，按 value 是否为非零选择 GPSET0 还是 GPCLR0 这组分体寄存器，
 * 只写入偏移对应的那一个 BIT。由于分体寄存器写 0 无副作用，本操作既不需要
 * 读出旧值，也不会影响同一 bank 内其他引脚的输出状态。
 *
 * @param[in] chip   gpio_chip 实例，用于反查驱动实例
 * @param[in] offset 芯片内引脚偏移，决定 bank 与被置位的位序
 * @param[in] value  目标电平，非零置高、零置低，具体数值本身不被使用
 */
static void bcm2835_gpio_set(struct gpio_chip *chip, unsigned offset, int value)
{
    struct bcm2835_pinctrl *pc = gpiochip_get_data(chip);

    bcm2835_gpio_set_bit(pc, value ? GPSET0 : GPCLR0, offset);
}

/**
 * @brief 先把输出电平准备好，再把 GPIO 配成输出方向
 *
 * 调试宏（默认关闭）打印芯片标签、偏移与取值；随后直接复用本文件的
 * bcm2835_gpio_set 写入 GPSET 或 GPCLR，最后用芯片基号加偏移调用
 * pinctrl_gpio_direction_output，经由 gpio range 回环到复用侧把功能位域写成
 * 输出编码。先置电平再切输出，可避免方向切换瞬间产生不确定的电平毛刺。
 *
 * @param[in] chip   gpio_chip 实例，同时提供标签与基号
 * @param[in] offset 芯片内引脚偏移，取值 0 到 53
 * @param[in] value  切换为输出前要先驱动的电平，非零为高
 *
 * @return pinctrl 框架设置方向的返回值
 */
static int bcm2835_gpio_direction_output(struct gpio_chip *chip, unsigned offset, int value)
{
    DPRINTF("gpio %s at offset %u : val=%d\n", chip->label, offset, value);
    bcm2835_gpio_set(chip, offset, value);
    return pinctrl_gpio_direction_output(chip->base + offset);
}

/**
 * @brief 查询某个 GPIO 偏移在中断域里已经建立的中断号
 *
 * 用 container_of 取回驱动实例，再到 probe 建立的线性中断域里查该偏移对应的
 * 映射。这里用的是只查不建的 find_mapping，因此偏移尚未映射时返回 0 而不是
 * 现场分配；中断域由 probe 一次性为 0 到 53 全部建好，正常使用下都能查到。
 * gpio_chip 的 to_irq 回调与本函数的反向换算 irqd_to_hw_irq 互为配对。
 *
 * @param[in] gc     gpio_chip 实例，用于反查驱动实例
 * @param[in] offset 芯片内引脚偏移，直接充当中断域的 hwirq 编号
 *
 * @return 已映射的 Linux 中断号；未建立映射时为 0
 */
static int bcm2835_gpio_to_irq(struct gpio_chip *gc, unsigned offset)
{
    struct bcm2835_pinctrl *port = container_of(gc, struct bcm2835_pinctrl, gpio_chip);

    return vmm_host_irq_domain_find_mapping(port->irq_domain, offset);
}

/**
 * @brief 释放某个 GPIO 的功能占用，并先放掉框架为该引脚分配的描述符
 *
 * 原注释说明本函数抄自 raspbian 的 gpiolib 实现。它先用 container_of 取回驱动
 * 实例，再用 BUG_ON 拦住不小于引脚总数 54 的偏移（注意拦不住合法的较大偏移与
 * 数组长度不匹配的问题），然后把该偏移位置的 gpio_desc 交给
 * gpiochip_free_own_desc 释放，最后调用通用的 gpiochip_generic_free 解除功能占用。
 * 本函数被登记在静态模板 bcm2835_gpio_chip 的 free 槽位上。
 *
 * @param[in] chip   gpio_chip 实例，用于反查驱动实例并转发给通用释放路径
 * @param[in] offset 芯片内引脚偏移，同时用作 gpio_desc 数组的下标
 *
 * @note gpio_desc 数组的长度是中断线条数 3，而这里的下标取值范围是 0 到 53；
 *       偏移不小于 3 时读到数组之外的指针，且 probe 从未给该数组填写过任何
 *       描述符。属代码现状，本批仅登记不改。
 */
static void bcm2835_gpiochip_generic_free(struct gpio_chip *chip, unsigned offset)
{
    struct bcm2835_pinctrl *port = container_of(chip, struct bcm2835_pinctrl, gpio_chip);
    BUG_ON(offset >= BCM2835_NUM_GPIOS);
    gpiochip_free_own_desc(port->gpio_desc[offset]);
    gpiochip_generic_free(chip, offset);
}

static struct gpio_chip bcm2835_gpio_chip = {
    .label            = MODULE_NAME,
    .owner            = THIS_MODULE,
    .request          = gpiochip_generic_request,
    .free             = bcm2835_gpiochip_generic_free,
    .direction_input  = bcm2835_gpio_direction_input,
    .direction_output = bcm2835_gpio_direction_output,
    .get_direction    = bcm2835_gpio_get_direction,
    .get              = bcm2835_gpio_get,
    .set              = bcm2835_gpio_set,
    .to_irq           = bcm2835_gpio_to_irq,
    .base             = 0,
    .ngpio            = BCM2835_NUM_GPIOS,
    .can_sleep        = false,
};

/**
 * @brief 扫描一个寄存器 bank 内已使能且已锁存的 GPIO 事件并逐个派发
 *
 * 原注释的疑问是这样做是否是正确的实现方式，在此保留。流程为：读取 GPEDS0
 * 加 bank 乘 4 处的中断事件状态寄存器，先与调用方给的掩码相与、再与该 bank
 * 的已使能位图相与，然后用按位遍历宏在低 32 位内逐位处理，把位序换算回绝对
 * GPIO 号（bank 乘 32 加位序），到线性中断域里查该引脚映射出的中断号；只有
 * 结果不等于全 1 的无映射哨兵值时才调用通用中断派发入口，否则该事件被直接
 * 丢弃。本函数只读状态寄存器，不写 GPEDS，清除动作留给中断线的应答或屏蔽回调。
 *
 * @param[in] pc    驱动实例，提供寄存器基址、已使能位图与中断域
 * @param[in] bank  bank 编号，0 覆盖 GPIO 0 到 31，1 覆盖 GPIO 32 到 53
 * @param[in] mask  本中断组在该 bank 内负责的引脚位掩码，与状态寄存器按位对齐
 *
 * @return 过滤后仍留有任一事件位时返回 1，否则返回 0；该判据来自过滤后的事件
 *         集合，并不代表实际派发过中断
 */
static int bcm2835_gpio_irq_handle_bank(struct bcm2835_pinctrl *pc, uint32_t bank, uint32_t mask)
{
    uint64_t events;
    unsigned offset;
    unsigned gpio;
    uint32_t irq;

    events = bcm2835_gpio_rd(pc, GPEDS0 + bank * 4);
    events &= mask;
    events &= pc->enabled_irq_map[bank];
    for_each_set_bit(offset, &events, 32)
    {
        gpio = (32 * bank) + offset;

        irq  = vmm_host_irq_domain_find_mapping(pc->irq_domain, gpio);

        if (irq != UINT_MAX) {
            vmm_host_generic_irq_exec(irq);
        }
    }

    return (events != 0);
}

/**
 * @brief 一条 GPIO 中断线的中断处理程序，按中断组决定扫描哪些 bank 的哪些位
 *
 * 入参 irq 从未被读取，分发依据是回调参数里的组号：第 0 组只扫 bank0 的低
 * 28 位，覆盖 GPIO 0 到 27；第 1 组把 bank0 的高 4 位与 bank1 的低 14 位两次
 * 扫描结果按位或，覆盖跨 bank 的 GPIO 28 到 45；第 2 组只扫 bank1 的位 14 到
 * 21，覆盖 GPIO 46 到 53。组号超出 0 到 2 时落到默认分支，不做任何扫描。
 * 三条中断线都以共享方式申请，因此必须能报告"不属于本设备"以便让出中断。
 *
 * @param[in] irq     触发本次回调的中断线编号，函数体未使用
 * @param[in] dev_id  申请中断时登记的回调参数，指向中断线数据表的某一项
 *
 * @return 任一子扫描报告有事件时返回已处理标记，否则返回未处理标记
 */
static irqreturn_t bcm2835_gpio_irq_handler(int irq, void *dev_id)
{
    struct bcm2835_gpio_irqdata *irqdata = dev_id;
    struct bcm2835_pinctrl      *pc      = irqdata->pc;
    int                          handled = 0;

    switch (irqdata->irqgroup) {
        case 0: /* IRQ0 covers GPIOs 0-27 */
            handled = bcm2835_gpio_irq_handle_bank(pc, 0, 0x0fffffff);
            break;

        case 1: /* IRQ1 covers GPIOs 28-45 */
            handled = bcm2835_gpio_irq_handle_bank(pc, 0, 0xf0000000) | bcm2835_gpio_irq_handle_bank(pc, 1, 0x00003fff);
            break;

        case 2: /* IRQ2 covers GPIOs 46-53 */
            handled = bcm2835_gpio_irq_handle_bank(pc, 1, 0x003fc000);
            break;
        default:
            break;
    }

    return handled ? IRQ_HANDLED : IRQ_NONE;
}

/**
 * @brief 以读-改-写方式设置某个事件使能寄存器中给定引脚的那一位
 *
 * 先把寄存器偏移推进到 offset 所在的 bank（加 GPIO_REG_OFFSET 乘 4），读出整值，
 * enable 为真时把 GPIO_REG_SHIFT 对应的位或进去、为假时把该位清掉，最后整值
 * 写回。同 bank 其余引脚的使能位由读出的旧值回填，因此本函数不是单边操作，
 * 并发修改同一寄存器的其他位会互相覆盖，需要调用方持锁。enable 为假只关闭
 * 本次 reg 所指定的那一类检测，不等于关掉该引脚的全部中断源。
 *
 * @param[in] pc     驱动实例，提供寄存器基址
 * @param[in] reg    该类检测寄存器第 0 bank 的偏移，如 GPREN0 或 GPHEN0
 * @param[in] offset 位号，既决定 bank 增量也决定被操作的那一位
 * @param[in] enable 置位为真，清位为假
 */
static inline void __bcm2835_gpio_irq_config(struct bcm2835_pinctrl *pc, unsigned reg, unsigned offset, bool enable)
{
    uint32_t value;
    reg += GPIO_REG_OFFSET(offset) * 4;
    value = bcm2835_gpio_rd(pc, reg);

    if (enable) {
        value |= BIT(GPIO_REG_SHIFT(offset));
    } else {
        value &= ~(BIT(GPIO_REG_SHIFT(offset)));
    }

    bcm2835_gpio_wr(pc, reg, value);
}

/**
 * @brief 按引脚当前记录的触发类型把开或关的动作路由到对应事件使能寄存器
 *
 * 原注释称这是给中断处理程序用的快速路径。它查类型数组：上升沿写 GPREN、
 * 下降沿写 GPFEN、双边沿对 GPREN 与 GPFEN 各做一次、高电平写 GPHEN、低电平写
 * GPLEN；未列出的取值走默认分支，不碰任何硬件。真正的寄存器读改写由底层
 * 函数完成，本函数只负责选路与组合。
 *
 * @param[in] pc     驱动实例，提供按引脚号存放的触发类型数组
 * @param[in] offset 位号，既作类型数组的下标，也决定 bank 与被操作的位
 * @param[in] enable 打开或关闭该类型的检测，原样透传给底层函数
 *
 * @note 异步上升沿与异步下降沿两个使能寄存器虽然备有偏移宏，本文件的选路
 *       分支却从未引用它们，类型取值里也没有对应的边沿模式，因此这两类硬件
 *       检测能力未被使用。属代码现状，本批仅登记不改。
 */
static void bcm2835_gpio_irq_config(struct bcm2835_pinctrl *pc, unsigned offset, bool enable)
{
    switch (pc->irq_type[offset]) {
        case IRQ_TYPE_EDGE_RISING:
            __bcm2835_gpio_irq_config(pc, GPREN0, offset, enable);
            break;

        case IRQ_TYPE_EDGE_FALLING:
            __bcm2835_gpio_irq_config(pc, GPFEN0, offset, enable);
            break;

        case IRQ_TYPE_EDGE_BOTH:
            __bcm2835_gpio_irq_config(pc, GPREN0, offset, enable);
            __bcm2835_gpio_irq_config(pc, GPFEN0, offset, enable);
            break;

        case IRQ_TYPE_LEVEL_HIGH:
            __bcm2835_gpio_irq_config(pc, GPHEN0, offset, enable);
            break;

        case IRQ_TYPE_LEVEL_LOW:
            __bcm2835_gpio_irq_config(pc, GPLEN0, offset, enable);
            break;
        default:
            break;
    }
}

/**
 * @brief 使能一路 GPIO 引脚的事件中断
 *
 * 从芯片私有数据取回驱动实例，把中断线数据的硬件号拆成 bank 内位序与 bank
 * 号（模 32 与除以 32），取该 bank 的自旋锁并保存中断状态；随后在已使能位图
 * 中把该位置一，再按引脚当前登记的触发类型写一遍事件使能寄存器，最后放锁
 * 并恢复中断状态。位图与硬件使能寄存器在同一个临界区内成对修改。本函数同时
 * 被登记为中断芯片的解屏蔽回调。
 *
 * @param[in] data 中断框架给出的每中断线数据，提供芯片私有数据与硬件号
 */
static void bcm2835_gpio_irq_enable(struct irq_data *data)
{
    struct bcm2835_pinctrl *pc     = irq_data_get_irq_chip_data(data);
    unsigned                gpio   = irqd_to_hw_irq(data);
    unsigned                offset = GPIO_REG_SHIFT(gpio);
    unsigned                bank   = GPIO_REG_OFFSET(gpio);
    uint64_t                flags;

    spin_lock_irq_save(&pc->irq_lock[bank], flags);
    set_bit(offset, &pc->enabled_irq_map[bank]);
    bcm2835_gpio_irq_config(pc, gpio, true);
    spin_unlock_irq_restore(&pc->irq_lock[bank], flags);
}

/**
 * @brief 关闭一路 GPIO 引脚的事件中断，并清掉关闭前已锁存的事件
 *
 * 同样先由硬件号拆出 bank 与位序，再取该 bank 的自旋锁并保存中断状态。顺序
 * 是：按当前类型清掉使能位，接着向 GPEDS 对应位写一以撤销在关闭事件源之前
 * 已经锁存的事件状态（原注释即为此说明），最后清掉已使能位图中的该位。三步
 * 全部在临界区内完成。本函数同时被登记为中断芯片的屏蔽回调，因此电平型处理
 * 路径的每次屏蔽都会顺带清除一次事件状态。
 *
 * @param[in] data 中断框架给出的每中断线数据
 */
static void bcm2835_gpio_irq_disable(struct irq_data *data)
{
    struct bcm2835_pinctrl *pc     = irq_data_get_irq_chip_data(data);
    unsigned                gpio   = irqd_to_hw_irq(data);
    unsigned                offset = GPIO_REG_SHIFT(gpio);
    unsigned                bank   = GPIO_REG_OFFSET(gpio);
    uint64_t                flags;

    spin_lock_irq_save(&pc->irq_lock[bank], flags);
    bcm2835_gpio_irq_config(pc, gpio, false);
    /* Clear events that were latched prior to clearing event sources */
    bcm2835_gpio_set_bit(pc, GPEDS0, gpio);
    clear_bit(offset, &pc->enabled_irq_map[bank]);
    spin_unlock_irq_restore(&pc->irq_lock[bank], flags);
}

/**
 * @brief 在引脚尚未使能时只登记触发类型，不触碰任何硬件
 *
 * 六个受支持的类型取值（无类型、上升沿、下降沿、双边沿、高电平、低电平）
 * 统统只写进按引脚号存放的类型数组，等真正使能时再由选路函数一次性落到
 * 对应的使能寄存器；其余取值直接返回参数非法且不登记。因为不动硬件，本路径
 * 是使能前设置类型的快速做法。
 *
 * @param[in] pc     驱动实例，提供类型数组
 * @param[in] offset 类型数组的下标；调用方传入的是绝对 GPIO 号而非 bank 内位序
 * @param[in] type   期望的触发类型编码
 *
 * @return 登记成功返回 0，类型超出支持范围返回负无效参数错误码
 */
static int __bcm2835_gpio_irq_set_type_disabled(struct bcm2835_pinctrl *pc, unsigned offset, uint32_t type)
{
    switch (type) {
        case IRQ_TYPE_NONE:
        case IRQ_TYPE_EDGE_RISING:
        case IRQ_TYPE_EDGE_FALLING:
        case IRQ_TYPE_EDGE_BOTH:
        case IRQ_TYPE_LEVEL_HIGH:
        case IRQ_TYPE_LEVEL_LOW:
            pc->irq_type[offset] = type;
            break;

        default:
            return -EINVAL;
    }

    return 0;
}

/**
 * @brief 在引脚已经使能时重配触发类型，必要时先关后开或只动半边
 *
 * 原注释称这是重配中断类型的慢路径。它利用"选路函数按类型数组内容挑寄存器"
 * 这一点，靠临时改写数组来只操作单边寄存器：
 * 无类型时仅在旧值不同才关；上升沿与下降沿若旧值是双边沿，先把数组改成对侧
 * 类型再关，从而只关掉多余的那一半，其余旧值不同的情形按先关、改数组、再开
 * 三步走；双边沿若旧值是某一个单边沿，先把数组改成对侧类型再开，只补开缺失
 * 的那一半，旧值既非双边沿也非单边沿时同样走先关后开；两种电平只在旧值不同
 * 时先关旧再开新。默认分支返回参数非法，硬件保持原状。
 *
 * @param[in] pc     驱动实例，提供类型数组与寄存器基址
 * @param[in] offset 类型数组的下标；调用方传入的是绝对 GPIO 号
 * @param[in] type   期望的触发类型编码
 *
 * @return 重配成功返回 0，类型超出支持范围返回负无效参数错误码
 */
static int __bcm2835_gpio_irq_set_type_enabled(struct bcm2835_pinctrl *pc, unsigned offset, uint32_t type)
{
    switch (type) {
        case IRQ_TYPE_NONE:
            if (pc->irq_type[offset] != type) {
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
            }

            break;

        case IRQ_TYPE_EDGE_RISING:
            if (pc->irq_type[offset] == IRQ_TYPE_EDGE_BOTH) {
                /* RISING already enabled, disable FALLING */
                pc->irq_type[offset] = IRQ_TYPE_EDGE_FALLING;
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
            } else if (pc->irq_type[offset] != type) {
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
                bcm2835_gpio_irq_config(pc, offset, true);
            }

            break;

        case IRQ_TYPE_EDGE_FALLING:
            if (pc->irq_type[offset] == IRQ_TYPE_EDGE_BOTH) {
                /* FALLING already enabled, disable RISING */
                pc->irq_type[offset] = IRQ_TYPE_EDGE_RISING;
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
            } else if (pc->irq_type[offset] != type) {
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
                bcm2835_gpio_irq_config(pc, offset, true);
            }

            break;

        case IRQ_TYPE_EDGE_BOTH:
            if (pc->irq_type[offset] == IRQ_TYPE_EDGE_RISING) {
                /* RISING already enabled, enable FALLING too */
                pc->irq_type[offset] = IRQ_TYPE_EDGE_FALLING;
                bcm2835_gpio_irq_config(pc, offset, true);
                pc->irq_type[offset] = type;
            } else if (pc->irq_type[offset] == IRQ_TYPE_EDGE_FALLING) {
                /* FALLING already enabled, enable RISING too */
                pc->irq_type[offset] = IRQ_TYPE_EDGE_RISING;
                bcm2835_gpio_irq_config(pc, offset, true);
                pc->irq_type[offset] = type;
            } else if (pc->irq_type[offset] != type) {
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
                bcm2835_gpio_irq_config(pc, offset, true);
            }

            break;

        case IRQ_TYPE_LEVEL_HIGH:
        case IRQ_TYPE_LEVEL_LOW:
            if (pc->irq_type[offset] != type) {
                bcm2835_gpio_irq_config(pc, offset, false);
                pc->irq_type[offset] = type;
                bcm2835_gpio_irq_config(pc, offset, true);
            }

            break;

        default:
            return -EINVAL;
    }

    return 0;
}

/**
 * @brief 设置一路 GPIO 的触发类型，并统一给该中断号装上电平型处理程序
 *
 * 原注释留下两条待办：验证本实现是否正确、以及按取值选择处理程序。流程为：
 * 取回驱动实例并由硬件号拆出 bank 与位序，取该 bank 的自旋锁并保存中断状态；
 * 查已使能位图，该位已置起时走需要重配硬件的慢路径，否则走只登记类型的快
 * 路径，两者都可能在类型非法时返回错误。随后为硬件号求出的中断映射无条件
 * 安装电平型处理程序；原方案中"含边沿位则装边沿处理程序、否则装电平处理程序"
 * 的四行代码被整段注释掉，因此请求上升沿、下降沿或双边沿时装上的仍是电平型
 * 处理程序。最后放锁并返回上一步类型设置的结果。
 *
 * @param[in] data 中断框架给出的每中断线数据，提供芯片私有数据与硬件号
 * @param[in] type 期望的触发类型编码，非法值不会被登记也不会写硬件
 *
 * @return 类型设置路径的返回值：合法类型返回 0，非法类型返回负无效参数错误码
 *
 * @note 本函数每次被调用都重新为该引脚求中断映射并覆盖其处理程序，映射结果
 *       未做失败检查；求映射与设处理程序这两个可能睡眠的动作发生在持有自旋锁、
 *       关闭本地中断的临界区内；登记的类型只影响事件使能寄存器，边沿类型与
 *       电平类型共用同一个电平型处理程序。均属代码现状，本批仅登记不改。
 */
static int bcm2835_gpio_irq_set_type(struct irq_data *data, uint32_t type)
{
    struct bcm2835_pinctrl *pc     = irq_data_get_irq_chip_data(data);
    unsigned                gpio   = irqd_to_hw_irq(data);
    unsigned                offset = GPIO_REG_SHIFT(gpio);
    unsigned                bank   = GPIO_REG_OFFSET(gpio);
    uint64_t                flags;
    int                     ret;

    spin_lock_irq_save(&pc->irq_lock[bank], flags);

    if (test_bit(offset, &pc->enabled_irq_map[bank])) {
        ret = __bcm2835_gpio_irq_set_type_enabled(pc, gpio, type);
    } else {
        ret = __bcm2835_gpio_irq_set_type_disabled(pc, gpio, type);
    }

    /*if (type & IRQ_TYPE_EDGE_BOTH)*/
    /*irq_set_handler_locked(data, handle_edge_irq);*/
    /*else*/
    /*irq_set_handler_locked(data, handle_level_irq);*/
    int irq = irq_create_mapping(pc->irq_domain, gpio);
    vmm_host_irq_set_handler(irq, vmm_handle_level_irq);

    spin_unlock_irq_restore(&pc->irq_lock[bank], flags);

    return ret;
}

/**
 * @brief 应答一路 GPIO 中断，即清除它已经锁存的事件状态
 *
 * 从芯片私有数据取回驱动实例，把中断线数据的硬件号当位号传给单边写入口，
 * 向 GPEDS 这组事件状态寄存器只写入对应的那一个 BIT；写一即清除该位的事件，
 * 其余位写零无副作用，因此不需要读-改-写，也不会误清同 bank 其他引脚的待处理
 * 事件。本函数不加锁。
 *
 * @param[in] data 中断框架给出的每中断线数据
 */
static void bcm2835_gpio_irq_ack(struct irq_data *data)
{
    struct bcm2835_pinctrl *pc   = irq_data_get_irq_chip_data(data);
    unsigned                gpio = irqd_to_hw_irq(data);

    bcm2835_gpio_set_bit(pc, GPEDS0, gpio);
}

static struct irq_chip bcm2835_gpio_irq_chip = {
    .name         = MODULE_NAME,
    .irq_enable   = bcm2835_gpio_irq_enable,
    .irq_disable  = bcm2835_gpio_irq_disable,
    .irq_set_type = bcm2835_gpio_irq_set_type,
    .irq_ack      = bcm2835_gpio_irq_ack,
    .irq_mask     = bcm2835_gpio_irq_disable,
    .irq_unmask   = bcm2835_gpio_irq_enable,
};

/**
 * @brief 报告本控制器的分组个数
 *
 * 直接返回分组名数组的条目数，也就是五十四；本驱动采用每引脚一组的方案，
 * 分组即 gpio0 到 gpio53。控制器句柄未被使用，因为分组表是文件静态的。
 *
 * @param[in] pctldev 发起查询的 pin controller 句柄，函数体未读取
 *
 * @return 分组数量，恒为引脚总数
 */
static int bcm2835_pctl_get_groups_count(pinctrl_device_t *pctldev)
{
    return ARRAY_SIZE(bcm2835_gpio_groups);
}

/**
 * @brief 返回给定序号分组的名称字符串
 *
 * 以序号直接索引静态分组名数组，数组内容是 gpio0 到 gpio53。这里不检查序号
 * 是否越界，超出五十三的序号会读到数组之外的指针。
 *
 * @param[in] pctldev  发起查询的 pin controller 句柄，函数体未读取
 * @param[in] selector 分组序号，与引脚号一一对应
 *
 * @return 指向分组名字符串的指针
 */
static const char *bcm2835_pctl_get_group_name(pinctrl_device_t *pctldev, unsigned selector)
{
    return bcm2835_gpio_groups[selector];
}

/**
 * @brief 给出某个分组所包含的引脚号
 *
 * 本驱动每分组恰好一个引脚，因此把引脚描述符数组第 selector 项里的 number
 * 字段地址交给出参，并把数量写成一。交出的指针指向静态数组内部，调用方不得
 * 释放；序号未做越界检查。
 *
 * @param[in]  pctldev  发起查询的 pin controller 句柄，函数体未读取
 * @param[in]  selector 分组序号，同时用作引脚描述符数组的下标
 * @param[out] pins     接收引脚号数组首地址的出参，此处指向单个整数
 * @param[out] num_pins 接收引脚数量的出参，恒被写成一
 *
 * @return 恒返回零，表示查询成功
 */
static int bcm2835_pctl_get_group_pins(pinctrl_device_t *pctldev, unsigned selector, const unsigned **pins, unsigned *num_pins)
{
    *pins     = &bcm2835_gpio_pins[selector].number;
    *num_pins = 1;

    return 0;
}

#if 0  // unused, so commented out to suppress warnings
/**
 * @brief 把一个引脚的功能、电平与中断信息写成一行调试文本（位于零恒假预处理分支内，不参与编译）
 *
 * 从控制器句柄取回驱动实例后，读该引脚的功能编码并索引功能名表、读只读电平
 * 寄存器得出高或低的字样、再查中断域里该引脚映射出的中断号，最后按"功能名、
 * 高低电平、中断号与类型名"的顺序输出一行。触发类型名取自同样被放在零恒假
 * 分支里的类型名表，所以这段实现若要启用必须连同那张表一起恢复，并把中断号
 * 查询换成本文件其余地方使用的映射查询入口。注册它的操作表里对应条目也被
 * 注释掉了。
 *
 * @param[in] pctldev 发起查询的 pin controller 句柄，用于取回驱动实例
 * @param[in] s       接收文本的序列文件，由调试节点提供
 * @param[in] offset  引脚号，用于查功能编码、实际电平与中断映射
 */
static void bcm2835_pctl_pin_dbg_show(pinctrl_device_t *pctldev,
                                      struct seq_file *s,
                                      unsigned offset)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);
    enum bcm2835_fsel fsel = bcm2835_pinctrl_fsel_get(pc, offset);
    const char *fname = bcm2835_functions[fsel];
    int value = bcm2835_gpio_get_bit(pc, GPLEV0, offset);
    int irq = irq_find_mapping(pc->irq_domain, offset);

    seq_printf(s, "function %s in %s; irq %d (%s)",
               fname, value ? "hi" : "lo",
               irq, irq_type_names[pc->irq_type[offset]]);
}
#endif

/**
 * @brief 释放由设备树解析生成的整张映射表
 *
 * 逐个检查条目类型，凡属引脚配置类的条目都额外释放它的配置数组——那是
 * 上下拉翻译函数里为每条配置单独分配的；整张表最后统一释放。本函数既是
 * 操作表里的设备树释放回调，也被映射生成函数的错误出口直接调用。
 *
 * @param[in] pctldev  登记该映射表的 pin controller 句柄，函数体未读取
 * @param[in] maps     待释放的映射表数组
 * @param[in] num_maps 映射表条目数量，决定遍历范围
 */
static void bcm2835_pctl_device_tree_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *maps, unsigned num_maps)
{
    int i;

    for (i = 0; i < num_maps; i++) {
        if (maps[i].type == PIN_MAP_TYPE_CONFIGS_PIN) {
            kfree(maps[i].data.configs.configs);
        }
    }

    kfree(maps);
}

/**
 * @brief 把设备树给出的一个功能编号翻译成一条复用映射条目
 *
 * 先检查编号是否小于功能名表的长度，越界时打印节点全名与非法编号并返回参数
 * 非法；合法时在当前条目里填入"组到功能"的复用类型，组名取该引脚号对应的
 * 分组名（每引脚一组，故下标即引脚号），功能名取功能名表的对应项，然后把
 * 出参指针前移一格，供调用方填写下一条条目。
 *
 * @param[in]     pc   驱动实例，仅用于打印错误信息中的设备
 * @param[in]     np   正在解析的设备树子节点，仅用于打印节点全名
 * @param[in]     pin  引脚号，用于选出与之同名的分组
 * @param[in]     fnum 设备树里的功能编号，合法取值零到七
 * @param[in,out] maps 指向当前写入位置的映射表指针，成功填写后前移一格
 *
 * @return 填写成功返回零，功能编号越界返回负无效参数错误码
 */
static int bcm2835_pctl_device_tree_node_to_map_func(
    struct bcm2835_pinctrl *pc, struct device_node *np, uint32_t pin, uint32_t fnum, struct pinctrl_map **maps)
{
    struct pinctrl_map *map = *maps;

    if (fnum >= ARRAY_SIZE(bcm2835_functions)) {
        dev_err(pc->dev, "%s: invalid brcm,function %d\n", of_node_full_name(np), fnum);
        return -EINVAL;
    }

    map->type              = PIN_MAP_TYPE_MUX_GROUP;
    map->data.mux.group    = bcm2835_gpio_groups[pin];
    map->data.mux.function = bcm2835_functions[fnum];
    (*maps)++;

    return 0;
}

/**
 * @brief 把设备树给出的一个上下拉取值翻译成一条引脚配置映射条目
 *
 * 先检查取值是否超过最高档二，非法时打印节点全名与取值并返回
 * 参数非法；随后为一条配置分配一块零初始化的配置数组，把参数号放高位、上下拉
 * 取值放低位打包进去，再在当前条目里填入"引脚配置"类型、以引脚名作为归属对象、
 * 带上刚分配的配置数组与数量一，最后把出参指针前移一格。配置数组的所有权
 * 移交映射表，由映射释放函数负责回收。
 *
 * @param[in]     pc    驱动实例，仅用于打印错误信息中的设备
 * @param[in]     np    正在解析的设备树子节点，仅用于打印节点全名
 * @param[in]     pin   引脚号，用于取出该引脚的名字作为配置归属
 * @param[in]     pull  设备树里的上下拉取值，零为关闭、一为下拉、二为上拉
 * @param[in,out] maps  指向当前写入位置的映射表指针，成功填写后前移一格
 *
 * @return 填写成功返回零，取值非法返回负无效参数错误码，配置数组分配失败
 *         返回负内存不足错误码
 */
static int bcm2835_pctl_device_tree_node_to_map_pull(
    struct bcm2835_pinctrl *pc, struct device_node *np, uint32_t pin, uint32_t pull, struct pinctrl_map **maps)
{
    struct pinctrl_map *map = *maps;
    uint64_t           *configs;

    if (pull > 2) {
        dev_err(pc->dev, "%s: invalid brcm,pull %d\n", of_node_full_name(np), pull);
        return -EINVAL;
    }

    configs = kzalloc(sizeof(*configs), GFP_KERNEL);

    if (!configs) {
        return -ENOMEM;
    }

    configs[0]                     = BCM2835_PINCONF_PACK(BCM2835_PINCONF_PARAM_PULL, pull);

    map->type                      = PIN_MAP_TYPE_CONFIGS_PIN;
    map->data.configs.group_or_pin = bcm2835_gpio_pins[pin].name;
    map->data.configs.configs      = configs;
    map->data.configs.num_configs  = 1;
    (*maps)++;

    return 0;
}

/**
 * @brief 把一个设备树子节点解析成整张引脚映射表
 *
 * 依次取出三个属性：引脚列表必须存在，功能列表与上下拉列表至少要有一个，否则
 * 打印节点全名并返回参数非法。三个属性的条目数都由字节长度除以四得出；功能
 * 或上下拉的条目数大于一又不等于引脚数时同样报错返回，因为两者要么给一个
 * 全体共享的值、要么逐引脚给出。每引脚需要的条目数由实际存在的属性个数决定，
 * 随后按引脚数乘每引脚条目数分配一块零初始化的整张表，再逐个引脚读出引脚号
 * （不小于描述符数组长度即报错）、可选的功能号与可选的上下拉值，交给两个
 * 翻译函数填写条目并前移写指针。任一步失败都跳到统一出口，把整张表连同其中
 * 已分配的配置数组一起交给释放函数回收，再返回失败原因；成功时把表首地址与
 * 条目数交给出参。
 *
 * @param[in]  pctldev  正在解析设备树的 pin controller 句柄，用于取回驱动实例
 * @param[in]  np       被解析的设备树子节点，携带上述三个属性
 * @param[out] map      接收分配好的映射表首地址
 * @param[out] num_maps 接收映射表的条目数量，等于引脚数乘每引脚条目数
 *
 * @return 成功返回零；属性缺失或长度不匹配返回负无效参数错误码，整张表分配
 *         失败返回负内存不足错误码，属性读取失败返回该读取接口给出的错误码
 *
 * @note 条目数由属性字节长度向下取整除以四得出，属性若不是三十二位单元数组
 *       或长度不为四的倍数时不会被察觉；错误出口按整张表的条目数遍历释放，
 *       尚未填写的条目完全依赖零初始化才不会被误判成带配置数组的条目。
 *       属代码现状，本批仅登记不改。
 */
static int bcm2835_pctl_device_tree_node_to_map(pinctrl_device_t *pctldev, struct device_node *np, struct pinctrl_map **map, unsigned *num_maps)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);
    struct property        *pins, *funcs, *pulls;
    int                     num_pins, num_funcs, num_pulls, maps_per_pin;
    struct pinctrl_map     *maps, *cur_map;
    int                     i, err;
    uint32_t                pin = 0, func = 0, pull = 0;

    pins = of_find_property(np, "brcm,pins", NULL);

    if (!pins) {
        dev_err(pc->dev, "%s: missing brcm,pins property\n", of_node_full_name(np));
        return -EINVAL;
    }

    funcs = of_find_property(np, "brcm,function", NULL);
    pulls = of_find_property(np, "brcm,pull", NULL);

    if (!funcs && !pulls) {
        dev_err(pc->dev, "%s: neither brcm,function nor brcm,pull specified\n", of_node_full_name(np));
        return -EINVAL;
    }

    num_pins  = pins->len / 4;
    num_funcs = funcs ? (funcs->len / 4) : 0;
    num_pulls = pulls ? (pulls->len / 4) : 0;

    if (num_funcs > 1 && num_funcs != num_pins) {
        dev_err(pc->dev, "%s: brcm,function must have 1 or %d entries\n", of_node_full_name(np), num_pins);
        return -EINVAL;
    }

    if (num_pulls > 1 && num_pulls != num_pins) {
        dev_err(pc->dev, "%s: brcm,pull must have 1 or %d entries\n", of_node_full_name(np), num_pins);
        return -EINVAL;
    }

    maps_per_pin = 0;

    if (num_funcs) {
        maps_per_pin++;
    }

    if (num_pulls) {
        maps_per_pin++;
    }

    cur_map = maps = kzalloc(num_pins * maps_per_pin * sizeof(*maps), GFP_KERNEL);

    if (!maps) {
        return -ENOMEM;
    }

    for (i = 0; i < num_pins; i++) {
        err = of_property_read_u32_index(np, "brcm,pins", i, &pin);

        if (err) {
            goto out;
        }

        if (pin >= ARRAY_SIZE(bcm2835_gpio_pins)) {
            dev_err(pc->dev, "%s: invalid brcm,pins value %d\n", of_node_full_name(np), pin);
            err = -EINVAL;
            goto out;
        }

        if (num_funcs) {
            err = of_property_read_u32_index(np, "brcm,function", (num_funcs > 1) ? i : 0, &func);

            if (err) {
                goto out;
            }

            err = bcm2835_pctl_device_tree_node_to_map_func(pc, np, pin, func, &cur_map);

            if (err) {
                goto out;
            }
        }

        if (num_pulls) {
            err = of_property_read_u32_index(np, "brcm,pull", (num_pulls > 1) ? i : 0, &pull);

            if (err) {
                goto out;
            }

            err = bcm2835_pctl_device_tree_node_to_map_pull(pc, np, pin, pull, &cur_map);

            if (err) {
                goto out;
            }
        }
    }

    *map      = maps;
    *num_maps = num_pins * maps_per_pin;

    return 0;

out:
    bcm2835_pctl_device_tree_free_map(pctldev, maps, num_pins * maps_per_pin);
    return err;
}

static const struct pinctrl_ops bcm2835_pctl_ops = {
    .get_groups_count = bcm2835_pctl_get_groups_count,
    .get_group_name   = bcm2835_pctl_get_group_name,
    .get_group_pins   = bcm2835_pctl_get_group_pins,
    /*.pin_dbg_show = bcm2835_pctl_pin_dbg_show,*/
    .dt_node_to_map   = bcm2835_pctl_device_tree_node_to_map,
    .dt_free_map      = bcm2835_pctl_device_tree_free_map,
};

/**
 * @brief 释放某引脚上占用的复用功能，做法是把功能位域改回输入编码
 *
 * 从控制器句柄取回驱动实例，调用功能切换入口把该引脚写成输入方向，从而
 * 既放弃任何备用功能也停止驱动输出。原注释即指出"通过设为输入来禁用"。
 *
 * @param[in] pctldev 发起释放的 pin controller 句柄，用于取回驱动实例
 * @param[in] offset  引脚号，决定 GPFSEL 寄存器与位域位置
 *
 * @return 恒返回零；功能切换本身不报告失败
 */
static int bcm2835_pmx_free(pinctrl_device_t *pctldev, unsigned offset)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);

    /* disable by setting to GPIO_IN */
    bcm2835_pinctrl_fsel_set(pc, offset, BCM2835_FSEL_GPIO_IN);
    return 0;
}

/**
 * @brief 报告本控制器提供的功能个数
 *
 * 返回功能名表的长度，也就是八个：输入与输出各占一个槽位，其余六个槽位是
 * 备用功能。功能名表按编码做指定初始化，输入与输出占用数值零和一，两个
 * 数值较小的备用功能则被排在末尾的槽位上。
 *
 * @param[in] pctldev 发起查询的 pin controller 句柄，函数体未读取
 *
 * @return 功能数量，恒为功能名表的条目数
 */
static int bcm2835_pmx_get_functions_count(pinctrl_device_t *pctldev)
{
    return BCM2835_FSEL_COUNT;
}

/**
 * @brief 返回给定功能序号对应的功能名
 *
 * 以功能序号直接索引静态功能名表，序号同时就是写入 GPFSEL 的功能编码，因此
 * 名称与硬件编码在这里是同一套编号。不检查序号是否落在表长之内。
 *
 * @param[in] pctldev  发起查询的 pin controller 句柄，函数体未读取
 * @param[in] selector 功能序号，兼作功能编码
 *
 * @return 指向功能名字符串的指针，序号越界时为表外的指针
 */
static const char *bcm2835_pmx_get_function_name(pinctrl_device_t *pctldev, unsigned selector)
{
    return bcm2835_functions[selector];
}

/**
 * @brief 报告某个功能可用的分组集合
 *
 * 原注释说明每个引脚都能做每个功能，因此不论请求哪个功能，交出的都是完整的
 * 分组名数组与全五十四组的数量；出参指向静态数组，调用方不得释放。功能序号
 * 不参与任何计算，因而也没有越界检查。
 *
 * @param[in]  pctldev    发起查询的 pin controller 句柄，函数体未读取
 * @param[in]  selector   功能序号，本函数不使用其数值
 * @param[out] groups     接收分组名数组首地址的出参
 * @param[out] num_groups 接收分组数量的出参，恒被写成全部引脚数
 *
 * @return 恒返回零，表示查询成功
 */
static int bcm2835_pmx_get_function_groups(pinctrl_device_t *pctldev, unsigned selector, const char *const **groups, unsigned *const num_groups)
{
    /* every pin can do every function */
    *groups     = bcm2835_gpio_groups;
    *num_groups = ARRAY_SIZE(bcm2835_gpio_groups);

    return 0;
}

#if 0  // unused, so commented out to suppress warnings
/**
 * @brief 按功能序号与分组序号直接切换引脚功能（位于零恒假预处理分支内，不参与编译）
 *
 * 从控制器句柄取回驱动实例后，把分组序号当引脚号、功能序号当目标功能编码交给
 * 功能切换入口，随后一律返回零而不做任何检查。由于本驱动每分组恰好一个引脚，
 * "分组序号即引脚号"的假设在这里成立。操作表中登记它的那一行已被注释掉，
 * 位置由带成功码返回的复用入口顶替。
 *
 * @param[in] pctldev        发起设置的 pin controller 句柄，用于取回驱动实例
 * @param[in] func_selector  功能序号，作为目标功能编码写入功能位域
 * @param[in] group_selector 分组序号，同时被当作引脚号使用
 *
 * @return 恒返回零
 */
static int bcm2835_pmx_set(pinctrl_device_t *pctldev,
                           unsigned func_selector,
                           unsigned group_selector)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);

    bcm2835_pinctrl_fsel_set(pc, group_selector, func_selector);
    return 0;
}
#endif

/**
 * @brief GPIO 功能被释放时把引脚退回输入编码
 *
 * 复用侧的 GPIO 释放回调：编号区间出参未被读取，只把区间内偏移交给功能切换
 * 入口写成输入方向（原注释指出"通过设为输入来禁用"）。引脚于是既不再占用
 * 备用功能，也不再驱动输出电平，但寄存器里已写入的输出数据仍保留。
 *
 * @param[in] pctldev 发起释放的 pin controller 句柄，用于取回驱动实例
 * @param[in] range   本次释放所属的 GPIO 编号区间，函数体未读取
 * @param[in] offset  区间内偏移，本驱动的区间基号为零，故等于全局 GPIO 号
 */
static void bcm2835_pmx_gpio_disable_free(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);

    /* disable by setting to GPIO_IN */
    bcm2835_pinctrl_fsel_set(pc, offset, BCM2835_FSEL_GPIO_IN);
}

/**
 * @brief 按请求的方向把引脚功能位域写成输入或输出编码
 *
 * GPIO 侧的方向请求最终落在这里：由 input 布尔值在两个方向编码之间选一个，
 * 交给功能切换入口写回同一组 GPFSEL 寄存器。因为切换会中转输入态，请求输出
 * 而旧值是备用功能时会出现先写输入、再写输出的两次写入。区间与偏移都不做
 * 检查，返回值恒为成功。
 *
 * @param[in] pctldev 发起请求的 pin controller 句柄，用于取回驱动实例
 * @param[in] range   本次请求所属的 GPIO 编号区间，函数体未读取
 * @param[in] offset  区间内偏移，等于全局 GPIO 号
 * @param[in] input   为真请求输入方向，为假请求输出方向
 *
 * @return 恒返回零
 */
static int bcm2835_pmx_gpio_set_direction(pinctrl_device_t *pctldev, struct pinctrl_gpio_range *range, unsigned offset, bool input)
{
    struct bcm2835_pinctrl *pc   = pinctrl_dev_get_drvdata(pctldev);
    enum bcm2835_fsel       fsel = input ? BCM2835_FSEL_GPIO_IN : BCM2835_FSEL_GPIO_OUT;

    bcm2835_pinctrl_fsel_set(pc, offset, fsel);

    return 0;
}

/**
 * @brief 把某个分组的引脚切到指定功能，并返回框架要求的成功码
 *
 * 从控制器句柄取回驱动实例，按"分组序号即引脚号、功能序号即目标功能编码"的
 * 约定调用功能切换入口，由它决定是否中转输入态并写回 GPFSEL 的 3 位域。这里
 * 不再对功能序号做范围校验，超出的高位会被 3 位掩码截掉。
 *
 * @param[in] pctldev  发起复用的 pin controller 句柄，用于取回驱动实例
 * @param[in] selector 功能序号，原样作为功能编码写入 3 位域
 * @param[in] group    分组序号，同时被当作引脚号使用
 *
 * @return 恒返回框架定义的成功码，不反映寄存器写入的结果
 *
 * @note 功能序号未校验即写入位域，且分组到引脚的换算是靠"每分组一引脚"这一
 *       前提而非真正的分组展开；操作表里登记该回调的行旁留有未完成待办注释。
 *       属代码现状，本批仅登记不改。
 */
static int bcm2835_pmx_set_mux(pinctrl_device_t *pctldev, unsigned selector, unsigned group)
{
    struct bcm2835_pinctrl *pc = pinctrl_dev_get_drvdata(pctldev);

    bcm2835_pinctrl_fsel_set(pc, group, selector);

    return VMM_OK;
}

static const struct pinmux_ops bcm2835_pmx_ops = {
    .free                = bcm2835_pmx_free,
    .get_functions_count = bcm2835_pmx_get_functions_count,
    .get_function_name   = bcm2835_pmx_get_function_name,
    .get_function_groups = bcm2835_pmx_get_function_groups,
    .set_mux             = bcm2835_pmx_set_mux,  // TODO
    /*.set_mux = bcm2835_pmx_set,*/
    .gpio_disable_free   = bcm2835_pmx_gpio_disable_free,
    .gpio_set_direction  = bcm2835_pmx_gpio_set_direction,
};

/**
 * @brief 读回某个引脚当前的配置（硬件没有读回路径，本实现恒报不支持）
 *
 * 原注释说明无法从硬件读回配置：上下拉只能靠外设总线的异步脉冲序列写入，
 * 模式寄存器与时钟寄存器都不提供可查询的位域，驱动里也没有影子数组记录已
 * 应用过的取值。因此本函数除返回不支持错误码外不做任何事，出参保持调用方
 * 给的原值，控制器句柄、引脚号与出参三者都不被读取。
 *
 * @param[in]     pctldev 发起查询的 pin controller 句柄，函数体未读取
 * @param[in]     pin     引脚号，函数体未读取
 * @param[in,out] config  本应接收配置值的出参，本函数不会写入
 *
 * @return 恒返回不支持操作错误码
 *
 * @note 由于配置读回不可用，任何依赖查询上下拉状态的接口（例如调试输出与
 *       状态汇总）都拿不到真实值。属代码现状，本批仅登记不改。
 */
static int bcm2835_pinconf_get(pinctrl_device_t *pctldev, unsigned pin, uint64_t *config)
{
    /* No way to read back config in HW */
    return -ENOTSUPP;
}

/**
 * @brief 逐条应用引脚配置，当前只支持用异步脉冲序列设置上下拉
 *
 * 对每条打包好的配置先拆出高位的参数号与低位的取值：参数号不是上下拉时立即
 * 返回参数非法，此前已经应用的条目不回退。参数号合法时把引脚号拆成 bank 与
 * 位序，然后执行外设总线的四步序列——向模式寄存器写入取值掩掉高位后的两位，
 * 等待一百五十微秒；把目标位写进对应 bank 的时钟寄存器，再等待一百五十微秒；
 * 最后把时钟寄存器写成零撤销脉冲。原注释指出手册只说要等一百五十个周期却没
 * 说明是什么时钟的周期，这里按一兆赫兹的慢速假设折算成微秒。
 *
 * @param[in] pctldev     发起配置的 pin controller 句柄，用于取回驱动实例
 * @param[in] pin         引脚号，决定时钟寄存器的 bank 与被选通的位
 * @param[in] configs     打包配置值数组，高位为参数号、低位为参数取值
 * @param[in] num_configs 配置数组的条目数，决定遍历次数
 *
 * @return 全部条目都应用成功返回零，遇到未知参数返回负无效参数错误码
 *
 * @note 整个序列既不持锁也不与事件使能寄存器的读改写互斥，两处对同一 bank
 *       并发配置上下拉会互相打断时钟脉冲；取值只保留低两位，未被定义的模式三
 *       同样可以写入；每条配置都要重复两次一百五十微秒的忙等，条目多时会长时间
 *       占用调用上下文；参数号错误时提前返回，已生效的前几条配置不会撤销。
 *       属代码现状，本批仅登记不改。
 */
static int bcm2835_pinconf_set(pinctrl_device_t *pctldev, unsigned pin, uint64_t *configs, unsigned num_configs)
{
    struct bcm2835_pinctrl    *pc = pinctrl_dev_get_drvdata(pctldev);
    enum bcm2835_pinconf_param param;
    uint16_t                   arg;
    uint32_t                   off, bit;
    int                        i;

    for (i = 0; i < num_configs; i++) {
        param = BCM2835_PINCONF_UNPACK_PARAM(configs[i]);
        arg   = BCM2835_PINCONF_UNPACK_ARG(configs[i]);

        if (param != BCM2835_PINCONF_PARAM_PULL) {
            return -EINVAL;
        }

        off = GPIO_REG_OFFSET(pin);
        bit = GPIO_REG_SHIFT(pin);

        bcm2835_gpio_wr(pc, GPPUD, arg & 3);
        /*
         * Docs say to wait 150 cycles, but not of what. We assume a
         * 1 MHz clock here, which is pretty slow...
         */
        udelay(150);
        bcm2835_gpio_wr(pc, GPPUDCLK0 + (off * 4), BIT(bit));
        udelay(150);
        bcm2835_gpio_wr(pc, GPPUDCLK0 + (off * 4), 0);
    } /* for each config */

    return 0;
}

static const struct pinconf_ops bcm2835_pinconf_ops = {
    .pin_config_get = bcm2835_pinconf_get,
    .pin_config_set = bcm2835_pinconf_set,
};

static struct pinctrl_desc bcm2835_pinctrl_desc = {
    .name    = MODULE_NAME,
    .pins    = bcm2835_gpio_pins,
    .npins   = ARRAY_SIZE(bcm2835_gpio_pins),
    .pctlops = &bcm2835_pctl_ops,
    .pmxops  = &bcm2835_pmx_ops,
    .confops = &bcm2835_pinconf_ops,
    .owner   = THIS_MODULE,
};

static struct pinctrl_gpio_range bcm2835_pinctrl_gpio_range = {
    .name  = MODULE_NAME,
    .npins = BCM2835_NUM_GPIOS,
};

/**
 * @brief 探测回调：建立驱动实例，把引脚控制、GPIO 芯片与中断控制器三份身份全部登记好
 *
 * 由设备驱动框架在设备节点与匹配表命中后调用，依次完成注册与中断两大块工作：
 * 先用两条断言校验引脚数组与分组数组的长度都等于宏定义的引脚总数，再分配并
 * 清零一个驱动实例、把它写进设备的驱动数据；随后按设备树里第 0 号寄存器区域
 * 请求映射得到寄存器基址（走的是本文件自带的映射接口，取自内核版本的那条路径
 * 被放在零恒假分支里）。接着从静态模板复制出 GPIO 芯片并补上父设备与设备节点，
 * 建立一个覆盖全部引脚号的线性中断域，为每个引脚号创建映射并把中断芯片、
 * 电平型处理程序与驱动实例装到该中断号上。之后按 bank 清零六组事件使能寄存器、
 * 读回事件状态寄存器并逐位写一以撤销遗留事件、初始化每 bank 的自旋锁。再为
 * 三条 GPIO 中断线各自解析中断号、填好中断线数据、按设备名加组号拼出名字并
 * 以共享方式申请中断处理程序；解析到零号中断时停止申请后面的线。最后把 GPIO
 * 芯片加入芯片链表、注册静态引脚描述符得到控制器句柄（注册失败会先移除芯片）、
 * 复制 GPIO 编号区间并把芯片基号与芯片指针填进去，再把区间登记给控制器。
 *
 * @param[in] dev 探测到的设备，提供设备节点、驱动数据槽位与内存回收域
 *
 * @return 成功返回框架定义的成功码；实例分配失败、中断域建立失败、名称分配
 *         失败、申请中断失败与芯片添加失败返回相应的负错误码，引脚控制器注册
 *         失败返回由错误指针解出的负错误码，寄存器映射失败走统一出口释放实例
 *         后返回该映射接口的错误码
 *
 * @note 各错误出口并不对称：只有寄存器映射失败会经由统一出口释放实例，中断域
 *       建立失败、名称分配失败、申请中断失败与芯片添加失败都直接返回，既不
 *       释放实例也不撤销已经建立的中断域和此前几条已经申请成功的中断线；
 *       统一出口用的是设备管理框架的立即释放接口，与它本身的自动回收语义重复；
 *       中断号解析为零只跳出循环，本函数仍报告探测成功。均属代码现状，
 *       本批仅登记不改。
 */
static int bcm2835_pinctrl_probe(vmm_device_t *dev)
{
    struct device_node     *np = dev->of_node;
    struct bcm2835_pinctrl *pc;
#if 0
    struct resource iomem;
#endif
    int err, i;
    BUG_ON(ARRAY_SIZE(bcm2835_gpio_pins) != BCM2835_NUM_GPIOS);
    BUG_ON(ARRAY_SIZE(bcm2835_gpio_groups) != BCM2835_NUM_GPIOS);

    DPRINTF("Initialising bcm2835_pinctrl\n");
    /* Init the pinctrl struct used internally */
    pc = devm_kzalloc(dev, sizeof(*pc), GFP_KERNEL);

    if (!pc) {
        return -ENOMEM;
    }

    DPRINTF("Calling dev_set_drvdata(dev<%s>, pc)\n", dev->name);
    /* Update the driver so that it will have a pointer to the gpio_chip struct */
    dev_set_drvdata(dev, pc);
    pc->dev = dev;

#if 0
    err = of_address_to_resource(np, 0, &iomem);

    if (err) {
        dev_err(dev, "could not get IO memory\n");
        return err;
    }

    pc->base = devm_ioremap_resource(dev, &iomem);

    if (IS_ERR(pc->base))
        return PTR_ERR(pc->base);

#else
    DPRINTF("Requesting a mapping of the registers\n");
    /* Map the register to pc->base */
    err = vmm_device_tree_request_regmap(np, (virtual_addr_t *)&pc->base, 0, "BCM GPIO");

    if (VMM_OK != err) {
        dev_err(dev, "fail to map registers from the device tree\n");
        goto out_regmap;
    }

#endif

    /* Init the gpio_chip with the required function/values */
    pc->gpio_chip         = bcm2835_gpio_chip;
    pc->gpio_chip.parent  = dev;
    pc->gpio_chip.of_node = np;

    /* Init irq  */
    pc->irq_domain        = irq_domain_add_linear(np, BCM2835_NUM_GPIOS, &irq_domain_simple_ops, NULL);

    if (!pc->irq_domain) {
        dev_err(dev, "could not create IRQ domain\n");
        return -ENOMEM;
    }

    /* Maps the irq on the gpios */
    for (i = 0; i < BCM2835_NUM_GPIOS; i++) {
        // FIXME : stuff from raspbian driver should work : find why it doesn't
        int irq = irq_create_mapping(pc->irq_domain, i);
#if 0
        irq_set_lockdep_class(irq,
                              &gpiochip_irq_lock_class);
        irq_set_chip_and_handler(irq,
                                 &bcm2835_gpio_irq_chip,
                                 vmm_handle_level_irq);
        irq_set_chip_data(irq, pc);
#else
        vmm_host_irq_set_chip(irq, &bcm2835_gpio_irq_chip);
        vmm_host_irq_set_handler(irq, vmm_handle_level_irq);
        vmm_host_irq_set_chip_data(irq, pc);
#endif
    }

    /* Clear the flags and init the spin lock */
    for (i = 0; i < BCM2835_NUM_BANKS; i++) {
        uint64_t events;
        unsigned offset;

        /* clear event detection flags */
        bcm2835_gpio_wr(pc, GPREN0 + i * 4, 0);
        bcm2835_gpio_wr(pc, GPFEN0 + i * 4, 0);
        bcm2835_gpio_wr(pc, GPHEN0 + i * 4, 0);
        bcm2835_gpio_wr(pc, GPLEN0 + i * 4, 0);
        bcm2835_gpio_wr(pc, GPAREN0 + i * 4, 0);
        bcm2835_gpio_wr(pc, GPAFEN0 + i * 4, 0);

        /* clear all the events */
        events = bcm2835_gpio_rd(pc, GPEDS0 + i * 4);
        for_each_set_bit(offset, &events, 32) bcm2835_gpio_wr(pc, GPEDS0 + i * 4, BIT(offset));

        spin_lock_init(&pc->irq_lock[i]);
    }

    /* Request irq for the gpios */
    for (i = 0; i < BCM2835_NUM_IRQS; i++) {
        int   len;
        char *name;
        pc->irq[i] = irq_of_parse_and_map(np, i);

        if (pc->irq[i] == 0) {
            break;
        }

        pc->irq_data[i].pc       = pc;
        pc->irq_data[i].irqgroup = i;

        len                      = strlen(dev_name(pc->dev)) + 16;
        name                     = devm_kzalloc(pc->dev, len, GFP_KERNEL);

        if (!name) {
            return -ENOMEM;
        }

        snprintf(name, len, "%s:bank%d", dev_name(pc->dev), i);

        // XXX Is it normal that we just drop the device argument compared to the raspbian version ?
        err = request_irq(pc->irq[i], bcm2835_gpio_irq_handler, IRQF_SHARED, name, &pc->irq_data[i]);

        if (err) {
            dev_err(dev, "unable to request IRQ %d\n", pc->irq[i]);
            return err;
        }
    }

    /* Add the gpio chip to list of gpio chips */
    err = gpiochip_add(&pc->gpio_chip);

    if (err) {
        dev_err(dev, "could not add GPIO chip\n");
        return err;
    }

    /* Set up the callback for `gpio list` command
     * This is required (for now) because the default function
     * check a flag that is not set (it may mean that there is something missing)
     */

    DPRINTF("Calling pinctrl_register with %d pins\n", bcm2835_pinctrl_desc.npins);
    /* Register the pins */
    pc->pctl_dev = pinctrl_register(&bcm2835_pinctrl_desc, dev, pc);
    DPRINTF("pc->pctl_dev=%p\n", pc->pctl_dev);

    if (IS_ERR(pc->pctl_dev)) {
        gpiochip_remove(&pc->gpio_chip);
        return PTR_ERR(pc->pctl_dev);
    }

    DPRINTF("Setting gpio_range\n");
    /* Set the gpio range */
    pc->gpio_range      = bcm2835_pinctrl_gpio_range;
    pc->gpio_range.base = pc->gpio_chip.base;
    pc->gpio_range.gc   = &pc->gpio_chip;
    DPRINTF("Adding gpio_range (&gpio_range=%p, pctl_dev=%p)\n", &pc->gpio_range, pc->pctl_dev);
    pinctrl_add_gpio_range(pc->pctl_dev, &pc->gpio_range);

    DPRINTF("Everything went well !\n");
    return VMM_OK;
out_regmap:
    devm_kfree(dev, pc);
    dev_err(dev, "%s failed with errno %d\n", __func__, err);
    return err;
}

/**
 * @brief 移除回调：注销引脚控制器与 GPIO 芯片，撤掉驱动对外的两份身份
 *
 * 用平台驱动数据辅助宏取回探测阶段登记的驱动实例，先注销引脚控制器句柄
 * （框架据此摘掉此前登记的编号区间与设备树映射），再移除 GPIO 芯片，使这些
 * GPIO 编号不再指向本驱动。寄存器映射与实例内存都由设备管理框架在设备下线时
 * 回收，本函数不做显式释放，也不清掉任何硬件寄存器。
 *
 * @param[in] dev 正在下线的设备，用于取回驱动实例
 *
 * @return 恒返回零，两个注销步骤都不上报失败
 *
 * @note 探测阶段以共享方式申请的 GPIO 中断线、建立的线性中断域以及仍保持
 *       开启的事件使能位都没有在这里撤销，实例里的中断号数组也没有复位；
 *       若下线后硬件仍有电平变化，残留的使能位仍会置起事件状态。属代码现状，
 *       本批仅登记不改。
 */
static int bcm2835_pinctrl_remove(vmm_device_t *dev)
{
    struct bcm2835_pinctrl *pc = platform_get_drvdata(dev);

    pinctrl_unregister(pc->pctl_dev);
    gpiochip_remove(&pc->gpio_chip);

    return 0;
}

#if 0  // unused, so commented out to suppress warnings
static const struct of_device_id bcm2835_pinctrl_match[] = {
    { .compatible = "brcm,bcm2835-gpio" },
    {}
};
#endif

static const struct vmm_device_tree_nodeid bcm2835_pinctrl_match[] = {
    {
     .compatible = "brcm,bcm2835-gpio",
     },
    {/* sentinel */}
};

static vmm_driver_t bcm2835_pinctrl_driver = {
    .name        = "bcm2835-pinctrl",
    .match_table = bcm2835_pinctrl_match,
    .probe       = bcm2835_pinctrl_probe,
    .remove      = bcm2835_pinctrl_remove,
};

/**
 * @brief 模块加载入口：把本驱动的静态描述符登记进设备驱动框架
 *
 * 由文件末尾的模块声明宏指定的初始化回调。它不带任何参数，只是把静态定义的
 * 驱动描述符（含名字、设备树兼容匹配表、探测回调与移除回调）交给设备驱动
 * 注册接口；注册接口随后按匹配表里的兼容字符串去匹配设备节点并触发探测。
 *
 * @return 驱动注册接口的返回值，注册成功时为零
 */
static int __init bcm2835_pinctrl_init(void)
{
    return vmm_device_driver_register_driver(&bcm2835_pinctrl_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit bcm2835_pinctrl_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm2835_pinctrl_driver);
}

#if 0
MODULE_DEVICE_TABLE(of, bcm2835_pinctrl_match);
#endif

#if 0
static struct platform_driver bcm2835_pinctrl_driver = {
    .probe = bcm2835_pinctrl_probe,
    .remove = bcm2835_pinctrl_remove,
    .driver = {
        .name = MODULE_NAME,
        .owner = THIS_MODULE,
        .of_match_table = bcm2835_pinctrl_match,
    },
};
module_platform_driver(bcm2835_pinctrl_driver);
#endif
#if 0
MODULE_AUTHOR("Chris Boot, Simon Arlott, Stephen Warren");
MODULE_DESCRIPTION("BCM2835 Pin control driver");
MODULE_LICENSE("GPL");
#endif

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
