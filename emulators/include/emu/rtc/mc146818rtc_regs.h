/**
 * @file emulators/include/emu/rtc/mc146818rtc_regs.h
 * @brief 中文简要说明
 */
/*
 * QEMU MC146818 RTC emulation
 *
 * Copyright (c) 2003-2004 Fabrice Bellard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

/**
 * @file           mc146818rtc_regs.h
 * @brief          MC146818（CMOS）RTC 的寄存器索引与位域常量
 * @details        给出 RTC 时间/报警寄存器编号、A/B/C/D 四个控制寄存器及其
 *                 位定义、PC 平台 CMOS 扩展布局，以及 RTC 使用的 ISA 中断号。
 * @author         Fabrice Bellard（源自 QEMU MC146818 RTC 模拟）
 */
#ifndef RTC_REGS_H
#define RTC_REGS_H

/**
 * @name RTC 中断号
 * @{
 */
#define RTC_ISA_IRQ               8 /**< RTC 在 ISA/PIC 上占用的中断号 */
/** @} */

/**
 * @name 时间与报警寄存器索引（CMOS 偏移 0..9）
 * @{
 */
#define RTC_SECONDS               0 /**< 秒 */
#define RTC_SECONDS_ALARM         1 /**< 报警秒 */
#define RTC_MINUTES               2 /**< 分 */
#define RTC_MINUTES_ALARM         3 /**< 报警分 */
#define RTC_HOURS                 4 /**< 时 */
#define RTC_HOURS_ALARM           5 /**< 报警时 */
#define RTC_ALARM_DONT_CARE       0xC0 /**< 报警字段“不匹配”标记位（bit6|bit7） */
#define RTC_DAY_OF_WEEK           6 /**< 星期 */
#define RTC_DAY_OF_MONTH          7 /**< 日期 */
#define RTC_MONTH                 8 /**< 月 */
#define RTC_YEAR                  9 /**< 年（两位 BCD） */
/** @} */

/**
 * @name 控制寄存器 A/B/C/D 的 CMOS 索引
 * @{
 */
#define RTC_REG_A                 10 /**< A 寄存器：分频、方波输出与更新周期模式 */
#define RTC_REG_B                 11 /**< B 寄存器：中断使能、夏令时、BLOCK/SET、数据格式 */
#define RTC_REG_C                 12 /**< C 寄存器：中断请求标志位，读取即清零 */
#define RTC_REG_D                 13 /**< D 寄存器：RAM 有效性标志（恒为 0） */
/** @} */

/* PC cmos mappings */
/**
 * @name PC 平台 CMOS 扩展字段
 * @{
 */
#define RTC_CENTURY               0x32 /**< PC CMOS 中本世纪年份偏移（高位内存拷贝区之后） */
#define RTC_IBM_PS2_CENTURY_BYTE  0x37 /**< IBM PS/2 机型存放世纪字的位置 */
/** @} */

/**
 * @name 寄存器 A 位定义
 * @{
 */
#define REG_A_UIP                 0x80 /**< Update-in-progress：一次寄存器更新周期正在进行 */
/** @} */

/**
 * @name 寄存器 B 位定义
 * @{
 */
#define REG_B_SET                 0x80 /**< BLOCK/SET：冻结更新与计数，供软件写入时间 */
#define REG_B_PIE                 0x40 /**< Periodic interrupt enable：周期中断使能 */
#define REG_B_AIE                 0x20 /**< Alarm interrupt enable：报警中断使能 */
#define REG_B_UIE                 0x10 /**< Update-ended interrupt enable：更新结束中断使能 */
#define REG_B_SQWE                0x08 /**< Square wave output enable：方波输出使能 */
#define REG_B_DM                  0x04 /**< Data mode：1 为二进制，0 为 BCD */
#define REG_B_24H                 0x02 /**< 24 小时模式：1 为 24 小时制，0 为 12 小时制 */
/** @} */

/**
 * @name 寄存器 C 位定义
 * @{
 */
#define REG_C_UF                  0x10 /**< Update-ended flag：更新结束标志 */
#define REG_C_IRQF                0x80 /**< Interrupt request flag：已向 PIC 发出中断 */
#define REG_C_PF                  0x40 /**< Periodic flag：周期中断标志 */
#define REG_C_AF                  0x20 /**< Alarm flag：报警匹配标志 */
#define REG_C_MASK                0x70 /**< PF|AF|UF 三个标志位的合集（不含 IRQF） */
/** @} */

/* Xvisor's CMOS Memory Map. Similar to Bochs and Qemu */
/**
 * @name Xvisor CMOS 内存映射（与 Bochs/QEMU 兼容，按需扩展）
 * @{
 */
#define RTC_REG_SHUTDOWN_STATUS   0x0f /**< 关机/休眠状态字节 */
#define RTC_REG_FD_DRIVE_TYPE     0x10 /**< 软盘驱动器类型 */
/***********************************/
/* CMOS Memory Map. Fill as needed */
/***********************************/
#define RTC_REG_BASE_MEM_LO       0x15 /**< 基本内存大小低 8 位（KB） */
#define RTC_REG_BASE_MEM_HI       0x16 /**< 基本内存大小高 8 位（KB） */
#define RTC_REG_EXT_MEM_LO        0x17 /* in K */ /**< 扩展内存大小低 8 位（KB） */
#define RTC_REG_EXT_MEM_HI        0x18 /**< 扩展内存大小高 8 位（KB） */

#define RTC_REG_EXT_MEM_LO_COPY   0x30 /**< 扩展内存大小低 8 位的副本 */
#define RTC_REG_EXT_MEM_HI_COPY   0x31 /**< 扩展内存大小高 8 位的副本 */

#define RTC_REG_EXT_MEM_64K_LO    0x34 /**< 64KB 以上扩展内存低 8 位 */
#define RTC_REG_EXT_MEM_64K_HI    0x35 /**< 64KB 以上扩展内存高 8 位 */

#define RTC_REG_EXT_MEM_ABV_4GB_1 0x5b /**< 4GB 以上扩展内存，第 1 字节 */
#define RTC_REG_EXT_MEM_ABV_4GB_2 0x5c /**< 4GB 以上扩展内存，第 2 字节 */
#define RTC_REG_EXT_MEM_ABV_4GB_3 0x5d /**< 4GB 以上扩展内存，第 3 字节 */

#define RTC_REG_NR_PROCESSORS     0x5f /**< 游客可见处理器个数 */
/** @} */

#endif
