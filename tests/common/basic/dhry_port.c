/**
 * @file tests/common/basic/dhry_port.c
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
 *  File:       dhry_port.c (for portability)
 *
 *  Date:       Aug 15, 2011
 *
 *  Author:     Anup Patel (anup@brainfault.org)
 *
 ****************************************************************************
 */

/**
 * @file dhry_port.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Dhrystone 2.1 基准的可移植层实现
 * @details 把标准 Dhrystone 源码需要的分配、计时、字符串与打印操作，接到
 *          basic 测试固件自己的例程上：内存来自 `basic_malloc()` 的 bump 堆，
 *          时间来自板级定时器（纳秒换算成微秒），字符串来自 `basic_string.c`，
 *          打印来自 `basic_puts()`。因此基准结果只依赖板级定时器精度，
 *          不依赖任何 C 运行库。
 */

#include "dhry_port.h"
#include <arch_board.h>
#include <basic_heap.h>
#include <basic_stdio.h>
#include <basic_string.h>

extern uint8_t _heap_start;             /**< 堆底符号：本文件未直接引用，实际由 basic_heap.c 使用 */

/**
 * @brief 为 Dhrystone 分配一块内存
 *
 * @details 薄封装，转发到 `basic_malloc()`，由该函数负责把长度向上对齐到
 *          8 字节并推进全局分配游标。
 * @param[in] size 需要的字节数
 * @return 新分配区域的起始地址（分配游标推进前的值）
 * @note `dhry_1.c` 拿到返回值后立即写成员（`Ptr_Glob->Ptr_Comp = ...`），
 *       从不判空；`basic_malloc()` 本身也不检查堆上界，所以越界只会静默
 *       破坏后续内存。属代码现状，本批仅登记不改。
 */
void *dhry_malloc(uint32_t size)
{
    return basic_malloc(size);
}

/**
 * @brief 取得基准测试的时间戳（微秒）
 *
 * @details 读板级定时器的纳秒计数 `arch_board_timer_timestamp()`，再用
 *          `arch_udiv64()` 整除 1000 换算成微秒。
 * @return 当前定时器时刻，单位为微秒（相对定时器启动点，非墙上时间）
 * @note 整除会丢掉不足 1 微秒的部分，两次相邻采样的差值即为
 *       `dhry_iter_per_sec()` 使用的时长；返回值是"时刻"而非"时长"。
 */
TimeStamp dhry_timestamp(void)
{
    return arch_udiv64(arch_board_timer_timestamp(), 1000);
}

/**
 * @brief 把 Dhrystone 的时长换算为微秒
 *
 * @details 本移植层在 `dhry_timestamp()` 里已经做过纳秒到微秒的除法，
 *          所以这里只是恒等返回，不做任何缩放。
 * @param[in] UserTime 由 `dhry_timestamp()` 两次采样相减得到的时长，单位已是微秒
 * @return 与 `UserTime` 完全相同的数值（截断到 `long` 之后）
 * @note 返回类型 `long` 比 `TimeStamp`（`uint64_t`）窄，时长超过
 *       `LONG_MAX` 微秒时会截断成错误值（32 位平台约 2147 秒即 36 分钟）。
 *       属代码现状，本批仅登记不改。
 */
long dhry_to_microsecs(TimeStamp UserTime)
{
    return UserTime;
}

/**
 * @brief 计算 Dhrystone 每秒迭代次数（DHPs）
 *
 * @details 按 `(TimeStamp)Number_Of_Runs * 1000000 / UserTime` 求值：分子是
 *          "迭代数 × 1e6"，分母是已经用掉的微秒数，故商即每秒迭代数，
 *          除法由 `arch_udiv64()`（内部 `do_udiv64()`）完成。
 * @param[in] UserTime       本次基准消耗的时长，单位微秒，作除数
 * @param[in] Number_Of_Runs 实际完成的迭代次数
 * @return 每秒迭代次数（截断到 `long`）
 * @note 未检查 `UserTime` 是否为 0：`do_udiv64()` 对除数为 0 的处理由架构
 *       实现决定，arm32 的软件实现直接 `for (;;)` 死循环；当前唯一的调用者
 *       `dhry_main()` 用 `Too_Small_Time`（1e6 微秒）过滤掉了该情形。
 *       另外 `Number_Of_Runs` 是 `int`，为负时被强转成巨大的无符号数得到
 *       荒谬结果，返回值同样存在 `uint64_t` 到 `long` 的截断。
 *       属代码现状，本批仅登记不改。
 */
long dhry_iter_per_sec(TimeStamp UserTime, int Number_Of_Runs)
{
    return arch_udiv64(((TimeStamp)Number_Of_Runs * (TimeStamp)1000000), UserTime);
}

/**
 * @brief 比较两个字符串
 *
 * @details 薄封装，转发到 `basic_strcmp()`：逐字节比较，遇到第一个不同的
 *          字节时返回二者（按 `unsigned char` 取值）之差。形参名 `dst`/`src`
 *          只是沿用 Dhrystone 的写法，比较本身并不写入任何缓冲区。
 * @param[in] dst 参与比较的左操作数，须以 NUL 结尾
 * @param[in] src 参与比较的右操作数，须以 NUL 结尾
 * @return 相等时 0；`dst` 小于 `src` 时为负；`dst` 大于 `src` 时为正
 */
int dhry_strcmp(char *dst, char *src)
{
    return basic_strcmp(dst, src);
}

/**
 * @brief 拷贝以 NUL 结尾的字符串
 *
 * @details 薄封装，转发到 `basic_strcpy()` 逐字节复制 `src`（含结尾 NUL）
 *          到 `dst`，返回值被丢弃——Dhrystone 只需要副作用。
 * @param[in,out] dst 目标缓冲区，容量必须不小于 `strlen(src) + 1`
 * @param[in]     src 源字符串，只读
 *
 * @note 本层与 `basic_strcpy()` 都不做长度校验，也不处理区间重叠；
 *       Dhrystone 内部的 `Str_30`（`char[31]`）恰好能装下它使用的固定串。
 *       属代码现状，本批仅登记不改。
 */
void dhry_strcpy(char *dst, char *src)
{
    basic_strcpy(dst, src);
}

/**
 * @brief 打印单个字符
 *
 * @details 把 `ch` 放进 2 字节数组并补上 NUL，再交给 `basic_puts()` 输出，
 *          即经由板级串口写出；不会做任何转义或宽度处理。
 * @param[in] ch 待输出的字符，按原始字节送串口
 */
void dhry_printc(char ch)
{
    char tmp[2];
    tmp[0] = ch;
    tmp[1] = '\0';
    basic_puts(tmp);
}

/**
 * @brief 打印一个字符串
 *
 * @details 薄封装，转发到 `basic_puts()` 逐字符送串口，直到遇到 NUL。
 * @param[in] str 待输出的字符串，须以 NUL 结尾且不可为 `NULL`
 *
 * @note `basic_puts()` 会对 `str` 直接解引用取首字节，没有判空，传 `NULL`
 *       会立即解引用空指针。属代码现状，本批仅登记不改。
 */
void dhry_prints(char *str)
{
    basic_puts(str);
}

/**
 * @brief 以十进制打印一个整数
 *
 * @details 用 128 字节的栈缓冲区承载 `basic_int2str()` 的输出（最长 11 个
 *          字符加 NUL，含负号），再用 `basic_puts()` 送串口；无宽度、无分隔符。
 * @param[in] val 待输出的十进制整数
 *
 * @note `basic_int2str()` 对 `INT_MIN` 会先算 `-src`（仍是 `INT_MIN`，是有符号
 *       溢出），于是 `val % 10` 得到负数并以负下标读取静态表 `intchars[]`，
 *       打出的数字取自相邻内存。属代码现状，本批仅登记不改。
 */
void dhry_printi(int val)
{
    char tmp[128];
    basic_int2str(tmp, val);
    basic_puts(tmp);
}

/**
 * @brief 以十进制打印一个 64 位无符号整数
 *
 * @details 用 128 字节的栈缓冲区承载 `basic_ulonglong2str()` 的输出（最多
 *          20 个十进制位加 NUL），再用 `basic_puts()` 送串口；值为 0 时
 *          输出单个 `0`。
 * @param[in] val 待输出的 64 位无符号整数
 *
 * @note 传给 `basic_ulonglong2str()` 的 `(uint64_t)val` 是与形参同类型的
 *       空转换，不改变任何语义。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void dhry_printl(uint64_t val)
{
    char tmp[128];
    basic_ulonglong2str(tmp, (uint64_t)val);
    basic_puts(tmp);
}
