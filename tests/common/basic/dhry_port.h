/**
 * @file tests/common/basic/dhry_port.h
 * @brief 中文简要说明
 */
/*
 ****************************************************************************
 *
 *                   "DHRYSTONE" Portability Section
 *                   -------------------------------
 *
 *  Version:    C, Version 2.1
 *
 *  File:       dhry_port.h (for portability)
 *
 *  Date:       Aug 15, 2011
 *
 *  Author:     Anup Patel (anup@brainfault.org)
 *
 ****************************************************************************
 */

/**
 * @file dhry_port.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Dhrystone 基准的移植层：把官方依赖的 libc 与 UNIX 计时调用替换为固件侧桩函数。
 *
 * @details 官方 C 版本在测量循环内用 `strcpy`/`strcmp`，循环外用 `printf`/`scanf`，
 * 并用 Berkeley UNIX 的 `times()` 或 `time()` 取时间戳。本文件把这些外部依赖收敛成
 * 一组 `dhry_` 前缀的接口，由 `tests/common/basic/dhry_port.c` 之类的实现提供，
 * 使基准可以在裸机固件里运行：
 *  - 内存分配走 `dhry_malloc()`，输出走 `dhry_prints()`/`dhry_printi()` 等；
 *  - 整数除法走 `dhry_sdiv32()`，转调架构无关的 `arch_sdiv32()`，避免链接 libgcc
 *    的软除法；
 *  - 计时走 `dhry_timestamp()`，返回 `TimeStamp`（64 位），再用
 *    `dhry_to_microsecs()`/`dhry_iter_per_sec()` 换算成微秒与每秒 Dhrystone 数。
 * 同时本文件把 `REG` 定义为 `register`，因此 `dhry.h`、`dhry_1.c` 里的
 * `#ifndef REG` 兼容分支实际不会生效，`Boolean Reg` 恒为真。
 */

#ifndef __DHRY_PORT_H_
#define __DHRY_PORT_H_

#include <arch_math.h>

/**
 * @name 移植层配置与换算宏
 *  @{
 */
#define REG register                               /**< 启用寄存器变量，等价于官方的 `-DREG=register` 编译选项 */

typedef uint64_t TimeStamp;                        /**< 时间戳类型，由 `dhry_timestamp()` 以 64 位计数返回 */

#define Too_Small_Time    (TimeStamp)1000000       /**< 有效测量下限：总耗时小于该值时只提示增加循环次数 */

#define dhry_sdiv32(v, d) arch_sdiv32((v), (d))    /**< 32 位有符号除法，转调架构层实现以免依赖 libgcc */
/**@}*/

/** @brief 为基准的测试记录分配可读写内存（实现见移植桩，通常落到 `basic_malloc()`）。 */
void     *dhry_malloc(uint32_t size);
/** @brief 读取当前时间戳，单位为微秒，用作基准起止点（实现见 `dhry_port.c`）。 */
TimeStamp dhry_timestamp(void);
/** @brief 把 `dhry_timestamp()` 差值换算成微秒数，用于打印单次 Dhrystone 耗时。 */
long      dhry_to_microsecs(TimeStamp UserTime);
/** @brief 由总耗时与循环次数换算每秒 Dhrystone 次数（Dhrystones/s）。 */
long      dhry_iter_per_sec(TimeStamp UserTime, int Number_Of_Runs);
/** @brief 字符串比较桩，替代官方在测量循环内使用的 `strcmp()`。 */
int       dhry_strcmp(char *dst, char *src);
/** @brief 字符串复制桩，替代官方在测量循环内使用的 `strcpy()`。 */
void      dhry_strcpy(char *dst, char *src);
/** @brief 输出单个字符到固件控制台。 */
void      dhry_printc(char ch);
/** @brief 输出以 `NUL` 结尾的字符串，替代官方循环外的 `printf()`。 */
void      dhry_prints(char *str);
/** @brief 以十进制输出 `int` 值，用于打印实际值与期望值。 */
void      dhry_printi(int val);
/** @brief 以十进制输出 64 位值，用于打印可能超出 32 位的统计量。 */
void      dhry_printl(uint64_t val);

#endif /* __DHRY_PORT_H_ */
