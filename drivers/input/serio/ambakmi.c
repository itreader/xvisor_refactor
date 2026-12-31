/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file ambakmi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM PrimeCell AMBA KMI（PL050）控制器的 serio 端口驱动
 *        （AMBA Keyboard/Mouse Interface Controller）
 *
 * @details 本文件把 ARM PL050 PS/2 键盘/鼠标控制器注册成一个 serio 端口，使上层
 *          PS/2 设备驱动（libps2 及 atkbd、psmouse 之类）能以统一的端口模型收发
 *          PS/2 波形。控制器提供 6 个 8 位寄存器（偏移见 linux/amba/kmi.h）：
 *          KMICR 控制、KMISTAT 状态、KMIDATA 数据、KMICLKDIV 分频、KMIIR 中断，
 *          本驱动通过 KMI_BASE 宏（即 kmi->base）以 readb、writeb 访问。
 *          职责划分：
 *          1) 设备匹配：amba_kmi_devid_table 声明兼容 arm,pl050 与 ambakmi 两种
 *             设备树 compatible，amba_kmi_driver 把 probe、remove 指向本文件的
 *             amba_kmi_driver_probe、amba_kmi_driver_remove；
 *          2) 端口创建：探测时分配 amba_kmi_port 与 serio 结构，登记 write、open、
 *             close 三个回调，申请寄存器映射、参考时钟（名为 KMIREFCLK）与中断号，
 *             最后 serio_register_port 对外公布端口，标识类型固定为 SERIO_8042；
 *          3) 收发路径：amba_kmi_open 使能时钟、按参考时钟算出分频值写入
 *             KMICLKDIV、使能控制器并打开接收中断；amba_kmi_write 轮询
 *             KMISTAT_TXEMPTY 后把字节写入 KMIDATA，最多等约 100 毫秒；
 *             amba_kmi_int 在接收中断里把 KMIDATA 的字节经 serio_interrupt 上抛；
 *             amba_kmi_close 关控制器、释放中断并关闭时钟；
 *          4) 模块生命周期：amba_kmi_driver_init、amba_kmi_driver_exit 由
 *             VMM_DECLARE_MODULE 作为 MODULE_INIT、MODULE_EXIT 调用，负责驱动的
 *             注册与注销。
 *          与上游 Linux 版本的差异在于端口资源改用 Xvisor 的 vmm_device 与设备树
 *          接口获取，寄存器基址为 regmap 返回的虚拟地址，且发送使用本地 udelay
 *          轮询而非中断驱动。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/serio/ambakmi.c
 *
 *  Copyright (C) 2000-2003 Deep Blue Solutions Ltd.
 *  Copyright (C) 2002 Russell King.
 *
 * The original code is licensed under the GPL.
 */
#include <linux/amba/bus.h>
#include <linux/amba/kmi.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>

#include <asm/io.h>
#include <asm/irq.h>

#define MODULE_DESC      "AMBA KMI Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIO_IPRIORITY + 1)
#define MODULE_INIT      amba_kmi_driver_init
#define MODULE_EXIT      amba_kmi_driver_exit

#define KMI_BASE         (kmi->base)

/** @brief 一个 PL050 KMI 端口的私有描述块，作为 serio 的 port_data 挂到端口上 */
struct amba_kmi_port {
    struct serio *io;
    struct clk   *clk;
    void         *base;
    uint32_t      irq;
    uint32_t      divisor;
    uint32_t      open;
};

/**
 * @brief KMI 接收中断处理：把控制器收到的每个字节上抛给 serio 核心
 *
 * @details dev 指向本端口的 amba_kmi_port。先读一次 KMIIR 取中断状态，只要
 *          KMIIR_RXINTR 置位就从 KMIDATA 取一个字节，调用 serio_interrupt 交给
 *          当前挂在该端口上的 PS/2 驱动（此处不附带任何错误标志，第 3 个参数恒为
 *          0），然后重新读 KMIIR 并把 handled 记为 IRQ_HANDLED；循环直到接收中断
 *          撤去。发送中断（KMIIR_TXINTR）完全不在这里处理，因为 amba_kmi_open
 *          只使能了接收中断。
 *
 * @param[in] irq_no 触发的中断号，实现中未使用
 * @param[in] dev    中断登记时传入的 amba_kmi_port 指针（即 serio 的 port_data）
 * @return 进入过至少一次接收分支时为 IRQ_HANDLED，否则为 IRQ_NONE，
 *         后者会让中断核心把该次中断记为未处理（spurious）
 *
 * @note irq_no 是死参数；while 循环没有次数上限，也不校验 KMISTAT_RXFULL，
 *       若硬件持续置位接收中断且读数据无法撤除该位，将在中断上下文无限自旋；
 *       读到的奇偶、帧错误信息被丢弃，serio_interrupt 总是收到无标志的正常字节。
 *       属代码现状，本批仅登记不改。
 */

static irqreturn_t amba_kmi_int(int irq_no, void *dev)
{
    struct amba_kmi_port *kmi     = dev;
    uint32_t              status  = readb(KMIIR);
    int                   handled = IRQ_NONE;

    while (status & KMIIR_RXINTR) {
        serio_interrupt(kmi->io, readb(KMIDATA), 0);
        status  = readb(KMIIR);
        handled = IRQ_HANDLED;
    }

    return handled;
}

/**
 * @brief 向 KMI 发送寄存器写入一个 PS/2 字节，轮询等待发送寄存器腾空
 *
 * @details 从 io->port_data 取回本端口私有块。以 timeleft = 10000 为预算循环检查
 *          KMISTAT 的 KMISTAT_TXEMPTY 位，每次未腾空就 udelay 10 微秒并递减预算，
 *          因此最长约等待 100 毫秒；只要预算尚未耗尽（即观测到发送寄存器为空）就把
 *          val 写入 KMIDATA 启动发送；若预算被减到 0 仍不见空，则放弃写入。
 *          该函数作为 serio 端口的 write 回调，被 libps2 的 ps2_sendbyte 经
 *          serio_write 调用，后者只以返回值是否为 0 判定写入成功。
 *
 * @param[in] io  待发送的 serio 端口，其 port_data 指向 amba_kmi_port
 * @param[in] val 要发给 PS/2 设备的字节
 * @return 0 表示字节已写入数据寄存器；SERIO_TIMEOUT（值为 1）表示等待发送寄存器
 *         腾空超时，本次发送被丢弃
 *
 * @note 轮询期间不持任何锁也不关中断，多个发送者并发时可能同时通过 TXEMPTY 检查
 *       而交错写入；超时返回的是正值 SERIO_TIMEOUT 而非负错误码，调用方只能按
 *       "非 0 即失败"理解；写入后不检查 KMISTAT_TXBUSY，也无法获知线路上的
 *       仲裁或奇偶结果。属代码现状，本批仅登记不改。
 */

static int amba_kmi_write(struct serio *io, unsigned char val)
{
    struct amba_kmi_port *kmi      = io->port_data;
    uint32_t              timeleft = 10000; /* timeout in 100ms */

    while ((readb(KMISTAT) & KMISTAT_TXEMPTY) == 0 && --timeleft) {
        udelay(10);
    }

    if (timeleft) {
        writeb(val, KMIDATA);
    }

    return timeleft ? 0 : SERIO_TIMEOUT;
}

/**
 * @brief 打开 KMI 端口：使能参考时钟、配置分频、注册中断并开启接收
 *
 * @details 由 serio 核心在 PS/2 驱动调用 serio_open 时转入。步骤：
 *          1) clock_prepare_enable 打开 KMIREFCLK 参考时钟，失败则直接跳到 out
 *             返回该错误码；
 *          2) 用 clock_get_rate 得到的频率（单位 Hz）按"频率除以 8000000 再减 1"
 *             算出分频值写入 KMICLKDIV，使控制器内部得到 8 兆赫的工作时钟，随后向
 *             KMICR 写 KMICR_EN 使能 KMI；
 *          3) request_irq 以 io->name 为名登记 amba_kmi_int，priv 传 kmi；失败时
 *             打印 KERN_ERR 日志、向 KMICR 写 0 关闭控制器，跳到 clock_disable
 *             关闭时钟后返回错误码；
 *          4) 中断注册成功后再向 KMICR 写 KMICR_EN 与 KMICR_RXINTREN 的组合，
 *             即正式使能接收中断，保证中断处理函数就绪前不会收到中断。
 *          成功返回 0；两条失败路径都做了对应的反向清理。
 *
 * @param[in] io 待打开的 serio 端口，其 port_data 指向 amba_kmi_port
 * @return 0 表示端口已可用；非 0 为失败码（时钟使能错误、request_irq 的错误码），
 *         失败时控制器已处于关闭且时钟已关闭（request_irq 路径）或未开启（时钟路径）
 *
 * @note 分频计算存在无符号下溢：当参考时钟低于 8 兆赫时时钟频率整除结果为 0，
 *       减 1 得到全 1 值，写入 8 位的 KMICLKDIV 后既超出手册规定的 0 到 15 范围，
 *       也没有任何校验或告警；高主频同样会被 writeb 截断。
 *       kmi->open 与 kmi->divisor 两个成员从未被读写，重复调用本函数不做已打开判定，
 *       会二次 request_irq 并直接失败。属代码现状，本批仅登记不改。
 */

static int amba_kmi_open(struct serio *io)
{
    struct amba_kmi_port *kmi = io->port_data;
    uint32_t              divisor;
    int                   ret;

    ret = clock_prepare_enable(kmi->clk);

    if (ret) {
        goto out;
    }

    divisor = clock_get_rate(kmi->clk) / 8000000 - 1;
    writeb(divisor, KMICLKDIV);
    writeb(KMICR_EN, KMICR);

    ret = request_irq(kmi->irq, amba_kmi_int, 0, io->name, kmi);

    if (ret) {
        printk(KERN_ERR "kmi: failed to claim IRQ%d\n", kmi->irq);
        writeb(0, KMICR);
        goto clock_disable;
    }

    writeb(KMICR_EN | KMICR_RXINTREN, KMICR);

    return 0;

clock_disable:
    clock_disable_unprepare(kmi->clk);
out:
    return ret;
}

/**
 * @brief 关闭 KMI 端口：先停控制器再释放中断与参考时钟
 *
 * @details 三步收尾，顺序上先断硬件再断资源：向 KMICR 写 0 撤销使能位与接收中断
 *          使能位，使硬件不再产生新中断；free_irq 以 kmi 为匹配键释放 amba_kmi_int
 *          所占用的中断；clock_disable_unprepare 关闭并反准备 KMIREFCLK。
 *          由 serio 核心在驱动 serio_close 或端口注销时调用。
 *
 * @param[in] io 待关闭的 serio 端口，其 port_data 指向 amba_kmi_port
 *
 * @note 与 amba_kmi_open 不同，本函数不判断端口是否真的打开过，也不清除任何私有
 *       状态（kmi->open 本就未被使用）；free_irq 之后控制器虽已停机，但寄存器映射
 *       与时钟对象要等 remove 路径才释放。属代码现状，本批仅登记不改。
 */

static void amba_kmi_close(struct serio *io)
{
    struct amba_kmi_port *kmi = io->port_data;

    writeb(0, KMICR);

    free_irq(kmi->irq, kmi);
    clock_disable_unprepare(kmi->clk);
}

/**
 * @brief 设备树匹配到 PL050 节点后创建并注册 KMI 的 serio 端口
 *
 * @details 执行顺序与各自的失败出口：
 *          1) 用 kzalloc 分别分配私有块 amba_kmi_port 与端口对象 serio，任一为空
 *             记 ret 为 -ENOMEM 并跳到 out（out 分支对两个指针都做了非空判断，
 *             因此不会解引用空指针，也不会漏放已成功分配的那块）；
 *          2) 填端口标识与方法表：id.type 置为 SERIO_8042，write、open、close 分别
 *             指向 amba_kmi_write、amba_kmi_open、amba_kmi_close；
 *          3) 用 strlcpy 把设备名复制到 io->name 与 io->phys（两个缓冲区均为 32
 *             字节），只要复制长度达到缓冲区大小即认为溢出，记 -EOVERFLOW 跳 out，
 *             即本驱动不接受被截断的端口名；
 *          4) 建立双向关联 io->port_data = kmi、kmi->io = io，并把端口设备的父设备
 *             指向 dev；
 *          5) vmm_device_tree_request_regmap 取设备树第 0 个 reg 区并映射为虚拟地址
 *             写入 kmi->base，资源名 "AMBA KMI"；失败统一改写为 -ENOMEM 跳 out；
 *          6) clock_get 按连接名 "KMIREFCLK" 取得参考时钟，返回错误指针时用 PTR_ERR
 *             取回错误码并跳 unmap（该标签会先撤销第 5 步的映射）；
 *          7) irq_of_parse_and_map 解析设备树第 0 个中断并映射为本地中断号，得到 0
 *             视为失败，记 -EFAIL 跳 unmap；
 *          8) 用 vmm_device_driver_set_data 把 kmi 挂在设备上供 remove 取回，最后
 *             serio_register_port 公布端口（异步完成实际注册），返回 VMM_OK。
 *          注意 unmap 与 out 是两个错开层级的清理标签，保证只释放真正获取过的资源，
 *          但中断和时钟是在 open 时才申请、由 close 释放，故探测阶段无需回收它们。
 *
 * @param[in] dev 匹配到本驱动的 PL050 设备对象，其 of_node 提供 reg 与中断信息
 * @return VMM_OK 表示端口已创建并注册；-ENOMEM、-EOVERFLOW、-EFAIL 或时钟返回的
 *         错误码表示探测失败，此时已按获取顺序反向释放资源
 *
 * @note 端口的 id.proto、id.id、id.extra 三个标识字段依赖 kzalloc 保持为 0，而不是
 *       通配值 SERIO_ANY，因此只能匹配 id 表中这几项写 SERIO_ANY 的驱动；start、
 *       stop、rescan、disconnect 回调一律未提供；regmap 申请失败被统一改写成
 *       -ENOMEM，原始错误码丢失；注册端口后若匹配驱动未能打开端口，本函数已返回
 *       成功，探测结果并不反映设备实际可用性。属代码现状，本批仅登记不改。
 */

static int amba_kmi_driver_probe(vmm_device_t *dev)
{
    struct amba_kmi_port *kmi;
    struct serio         *io;
    int                   ret;

    kmi = kzalloc(sizeof(struct amba_kmi_port), GFP_KERNEL);
    io  = kzalloc(sizeof(struct serio), GFP_KERNEL);

    if (!kmi || !io) {
        ret = -ENOMEM;
        goto out;
    }

    io->id.type = SERIO_8042;
    io->write   = amba_kmi_write;
    io->open    = amba_kmi_open;
    io->close   = amba_kmi_close;

    if (strlcpy(io->name, dev->name, sizeof(io->name)) >= sizeof(io->name)) {
        ret = -EOVERFLOW;
        goto out;
    }

    if (strlcpy(io->phys, dev->name, sizeof(io->phys)) >= sizeof(io->phys)) {
        ret = -EOVERFLOW;
        goto out;
    }

    io->port_data  = kmi;
    io->dev.parent = dev;

    kmi->io        = io;
    ret            = vmm_device_tree_request_regmap(dev->of_node, (virtual_addr_t *)&kmi->base, 0, "AMBA KMI");

    if (ret) {
        ret = -ENOMEM;
        goto out;
    }

    kmi->clk = clock_get(dev, "KMIREFCLK");

    if (IS_ERR(kmi->clk)) {
        ret = PTR_ERR(kmi->clk);
        goto unmap;
    }

    kmi->irq = irq_of_parse_and_map(dev->of_node, 0);

    if (!kmi->irq) {
        ret = -EFAIL;
        goto unmap;
    }

    vmm_device_driver_set_data(dev, kmi);

    serio_register_port(kmi->io);

    return VMM_OK;

unmap:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)kmi->base, 0);
out:

    if (kmi) {
        kfree(kmi);
    }

    if (io) {
        kfree(io);
    }

    return ret;
}

/**
 * @brief 设备与驱动解除绑定时撤销 KMI 端口并释放探测阶段取得的资源
 *
 * @details 先从设备私有数据取回探测时保存的 amba_kmi_port，并立即把设备上的指针
 *          清空，避免后续再次取用到已失效的对象；serio_unregister_port 负责注销
 *          端口，其间会经由 serio 核心调用 close 回调关闭控制器、释放中断并停时钟，
 *          最终释放端口对象；随后依次 clock_put 归还参考时钟引用、
 *          vmm_device_tree_regunmap_release 撤销寄存器映射并释放 "AMBA KMI" 资源名，
 *          最后 kfree 释放私有块本身。
 *
 * @param[in] dev 正在与本驱动解绑的 PL050 设备对象
 * @return 恒为 VMM_OK，实现不反馈任何注销失败
 *
 * @note 未对取回的 kmi 做空指针判断：设备若从未成功探测（私有数据为空）却走到
 *       remove，会在解引用 kmi->io 时崩溃；serio_unregister_port 无返回值可查，
 *       注销失败无从察觉。属代码现状，本批仅登记不改。
 */

static int amba_kmi_driver_remove(vmm_device_t *dev)
{
    struct amba_kmi_port *kmi = (struct amba_kmi_port *)vmm_device_driver_get_data(dev);

    vmm_device_driver_set_data(dev, NULL);

    serio_unregister_port(kmi->io);
    clock_put(kmi->clk);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)kmi->base, 0);
    kfree(kmi);

    return VMM_OK;
}

/** @brief 本驱动可匹配的设备树 compatible 列表：PL050 与通用的 ambakmi 标识 */
static struct vmm_device_tree_nodeid amba_kmi_devid_table[] = {
    {.compatible = "arm,pl050"},
    {.compatible = "ambakmi"},
    {/* end of list */},
};

/** @brief 提交给设备核心的 KMI 驱动对象，把探测与注销入口挂到上述匹配表上 */
static vmm_driver_t amba_kmi_driver = {
    .name        = "kmi-pl050",
    .match_table = amba_kmi_devid_table,
    .probe       = amba_kmi_driver_probe,
    .remove      = amba_kmi_driver_remove,
};

/**
 * @brief 模块加载入口：把 KMI 驱动挂入虚拟设备核心的驱动总线
 *
 * @details 只做一件事——用 vmm_device_driver_register_driver 注册静态对象
 *          amba_kmi_driver（名称 kmi-pl050，匹配表为 arm,pl050 与 ambakmi）。
 *          注册成功后设备核心会遍历设备树，对每个命中节点调用
 *          amba_kmi_driver_probe。由 VMM_DECLARE_MODULE 作为 MODULE_INIT 调用。
 *
 * @return 透传 vmm_device_driver_register_driver 的结果：VMM_OK 表示注册成功，
 *         VMM_ERR_FAIL 等错误码表示注册失败
 */

static int __init amba_kmi_driver_init(void)
{
    return vmm_device_driver_register_driver(&amba_kmi_driver);
}

/**
 * @brief 模块卸载入口：把 KMI 驱动从驱动总线摘除
 *
 * @details 调用 vmm_device_driver_unregister_driver 注销 amba_kmi_driver，注销过程
 *          中设备核心会对每个已绑定的设备执行 remove，即转入
 *          amba_kmi_driver_remove 完成端口注销与资源释放。
 *          由 VMM_DECLARE_MODULE 作为 MODULE_EXIT 调用。
 *
 * @note 注销函数的返回值（VMM_ERR_FAIL 等）被直接丢弃，卸载失败对调用方不可见。
 *       属代码现状，本批仅登记不改。
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit amba_kmi_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&amba_kmi_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
