/**
 * @file drivers/input/serio/i8042-io.h
 * @brief 中文简要说明
 */
#ifndef _I8042_IO_H
#define _I8042_IO_H

/*
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file i8042-io.h
 * @brief 通过 IO 端口访问 8042 键盘控制器的内联读写原语与平台适配声明
 *
 * @details 本头文件是 i8042 驱动的平台相关底座，被 drivers/input/serio/i8042.h
 *          在选用传统 IO 端口访问方式时包含。它提供三类内容：
 *          1) 端口物理标识：I8042_KBD_PHYS_DESC、I8042_AUX_PHYS_DESC、
 *             I8042_MUX_PHYS_DESC 三个字符串模板，分别给出键盘口、辅助口（鼠标）
 *             和多路复用口的 sysfs 风格路径名；
 *          2) 中断号来源：按体系结构选择键盘与辅助端口的 IRQ。Alpha 下键盘为 1、
 *             辅助口依据 RTC 端口位置在 9 与 12 之间取（Jensen 机型特殊）；ARM 与
 *             SH Cayman 交由 asm/irq.h 提供；PowerPC 用全局变量 of_i8042_kbd_irq 与
 *             of_i8042_aux_irq；其余平台沿用 PC/AT 惯例的 1 与 12；
 *          3) 寄存器编号与访问原语：命令寄存器与状态寄存器共用端口 0x64（写为命令、
 *             读为状态），数据端口为 0x60。据此给出四个内联函数
 *             i8042_read_data、i8042_read_status、i8042_write_data、
 *             i8042_write_command，全部走 inb、outb（本仓库里即 vmm_inb、vmm_outb）
 *             访问宿主机 IO 空间；另有 i8042_platform_init 与 i8042_platform_exit
 *             负责平台层的资源检查与释放。
 *          由于寄存器值只有 8 位宽，读函数返回 int 时高位恒为 0，调用方需在读取后
 *          自行判断状态位；写函数的参数类型是 int，实际只取低 8 位。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/serio/i8042-io.h
 */

/*
 * Names.
 */

#define I8042_KBD_PHYS_DESC "isa0060/serio0"
#define I8042_AUX_PHYS_DESC "isa0060/serio1"
#define I8042_MUX_PHYS_DESC "isa0060/serio%d"

/*
 * IRQs.
 */

#ifdef __alpha__
#define I8042_KBD_IRQ 1
#define I8042_AUX_IRQ (RTC_PORT(0) == 0x170 ? 9 : 12) /* Jensen is special */
#elif defined(__arm__)
/* defined in include/asm-arm/arch-xxx/irqs.h */
#include <asm/irq.h>
#elif defined(CONFIG_SH_CAYMAN)
#include <asm/irq.h>
#elif defined(CONFIG_PPC)
extern int of_i8042_kbd_irq;
extern int of_i8042_aux_irq;
#define I8042_KBD_IRQ of_i8042_kbd_irq
#define I8042_AUX_IRQ of_i8042_aux_irq
#else
#define I8042_KBD_IRQ 1
#define I8042_AUX_IRQ 12
#endif

/*
 * Register numbers.
 */

#define I8042_COMMAND_REG 0x64
#define I8042_STATUS_REG  0x64
#define I8042_DATA_REG    0x60

/**
 * @brief 读取 8042 控制器的数据端口（端口号 0x60）
 *
 * @details 用 inb 从 I8042_DATA_REG 取一个字节。读该端口即取走控制器缓冲的内容：
 *          可能是外设（键盘、鼠标）上传的扫描码，也可能是上一条控制器命令的
 *          响应字节。调用前应确认状态寄存器的输出缓冲区满位已置起，否则读到的是
 *          无意义数据。
 *
 * @return 数据端口的 8 位内容，以 int 形式返回（高 24 位恒为 0）
 */
static inline int i8042_read_data(void)
{
    return inb(I8042_DATA_REG);
}

/**
 * @brief 读取 8042 控制器的状态寄存器（端口号 0x64）
 *
 * @details 用 inb 从 I8042_STATUS_REG 取状态字节。与命令寄存器共用 0x64 端口，
 *          区别在于这里是读操作：返回的各状态位告知输出缓冲区是否已满（可读数据）、
 *          输入缓冲区是否空闲（可写命令或参数）、以及奇偶错、超时、辅助口标志等，
 *          是 i8042_wait_read、i8042_wait_write 一类轮询循环的观测对象。
 *
 * @return 状态寄存器的 8 位内容，以 int 形式返回；本函数不对任何状态位作解释
 */
static inline int i8042_read_status(void)
{
    return inb(I8042_STATUS_REG);
}

/**
 * @brief 向 8042 控制器的数据端口（端口号 0x60）写入一个字节
 *
 * @details 用 outb 把 val 的低 8 位写入 I8042_DATA_REG。该写操作既用于将控制器命令
 *          的参数送入数据缓冲区，也用于把字节转发给外设（例如向键盘发命令）。
 *          与读端口一样不带任何握手：调用方必须先确认输入缓冲区为空，否则字节会
 *          丢失或覆盖尚未取走的数据。
 *
 * @param[in] val 待写入数据端口的字节；形参为 int，超出低 8 位的部分由 outb 丢弃
 */
static inline void i8042_write_data(int val)
{
    outb(val, I8042_DATA_REG);
}

/**
 * @brief 向 8042 控制器的命令寄存器（端口号 0x64）写入一个命令字节
 *
 * @details 用 outb 把 val 的低 8 位写入 I8042_COMMAND_REG。写该端口会被控制器解释
 *          为命令码（例如自检、开关键盘或辅助口、置与取输入端口输出、自环测试等），
 *          其后需要的参数改用 i8042_write_data 送入。同样不带握手，调用方须先确认
 *          输入缓冲区为空。
 *
 * @param[in] val 待下发的命令字节；形参为 int，超出低 8 位的部分由 outb 丢弃
 */
static inline void i8042_write_command(int val)
{
    outb(val, I8042_COMMAND_REG);
}

/**
 * @brief 平台侧的 8042 初始化：在真正访问 IO 端口前做一次可用性确认
 *
 * @details 由 i8042 驱动在启动早期调用。当前唯一参与编译的检查位于 CONFIG_PPC
 *          分支：用 check_legacy_ioport 确认数据端口所在的传统 IO 区域是否存在，
 *          不存在则返回 -ENODEV，让驱动放弃接管该控制器——这是因为某些机器上
 *          直接触碰该区域会造成严重后果。函数体内保留了原有的注释说明。
 *          其下还有一段用 `#if 0` 屏蔽的代码，原意是在非 SH、Alpha、MIPS 平台上
 *          request_region 保留从 0x60 起的 16 字节端口区域（失败返回 -EBUSY），
 *          并把全局的重置标志置 1，本仓库中它们均不参与编译。
 *
 * @return 恒为 0（视为成功）；只有启用 CONFIG_PPC 且传统 IO 检查不通过时才返回
 *         -ENODEV
 *
 * @note 由于端口区域保留逻辑被 `#if 0` 关闭，本函数对实际参与编译的平台是纯空操作，
 *       "触碰数据端口可能有害"的防护并不存在；被屏蔽代码里的重置标志赋值也随之
 *       消失；CONFIG_PPC 分支引用的 check_legacy_ioport 在本仓库没有任何定义，
 *       一旦真的启用该配置将无法编译。属代码现状，本批仅登记不改。
 */
static inline int i8042_platform_init(void)
{
    /*
     * On some platforms touching the i8042 data register region can do really
     * bad things. Because of this the region is always reserved on such boxes.
     */
#if defined(CONFIG_PPC)
    if (check_legacy_ioport(I8042_DATA_REG)) {
        return -ENODEV;
    }

#endif
#if 0
#if !defined(__sh__) && !defined(__alpha__) && !defined(__mips__)

    if (!request_region(I8042_DATA_REG, 16, "i8042"))
        return -EBUSY;

#endif
    i8042_reset = 1;
#endif

    return 0;
}

/**
 * @brief 平台侧的 8042 收尾：释放初始化时取得的平台资源
 *
 * @details 与 i8042_platform_init 成对，在驱动注销时调用。原实现应在此
 *          release_region 归还数据端口起的 16 字节区域（同样排除 SH 与 Alpha 平台），
 *          但该调用整体位于 `#if 0` 中，因此当前函数体为空，直接返回。
 *
 * @note 释放逻辑被 `#if 0` 关闭后，本函数不再做任何事情；由于 init 侧的保留动作
 *       同样未生效，两端恰好对称，不构成实际泄漏，但也意味着平台资源生命周期在
 *       本配置下完全未受管理。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void i8042_platform_exit(void)
{
#if 0
#if !defined(__sh__) && !defined(__alpha__)
    release_region(I8042_DATA_REG, 16);
#endif
#endif
}

#endif /* _I8042_IO_H */
