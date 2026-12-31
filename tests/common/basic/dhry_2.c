/**
 * @file tests/common/basic/dhry_2.c
 * @brief 中文简要说明
 */
/*
 ****************************************************************************
 *
 *                   "DHRYSTONE" Benchmark Program
 *                   -----------------------------
 *
 *  Version:    C, Version 2.1
 *
 *  File:       dhry_2.c (part 3 of 3)
 *
 *  Date:       May 25, 1988
 *
 *  Author:     Reinhold P. Weicker
 *
 ****************************************************************************
 */

/**
 * @file dhry_2.c
 * @author Reinhold P. Weicker (original) / Anup Patel (portability fixes)
 * @brief Dhrystone 2.1 基准测试的过程实现：`Proc_6`~`Proc_8` 与 `Func_1`~`Func_3`。
 *
 * @details 本文件是官方三段源码中的第 3 段，只提供被 `dhry_1.c` 的 `dhry_main()`
 * 调用的过程与函数，没有入口。设计上刻意让每个过程覆盖一类典型 C 操作：
 *  - `Proc_6()`：枚举赋值、`switch` 多分支与条件组合；
 *  - `Proc_7()`：纯算术，用两次加法模拟一次乘法依赖链；
 *  - `Proc_8()`：一维/二维数组下标运算与写入，是基准里访存压力最大的过程；
 *  - `Func_1()`：字符比较后返回枚举值，用来打断控制流；
 *  - `Func_2()`：字符串比较、`while` 循环与布尔返回，覆盖库调用；
 *  - `Func_3()`：仅做枚举相等判断，供 `Proc_6()` 调用。
 * 各过程均使用 K&R 旧式定义（形参名写在括号内、类型写在签名与函数体之间），
 * 这是为兼容 1988 年前后的 C 编译器而保留的原貌。文件内的 `REG` 兜底定义与
 * `dhry_1.c` 中的同名定义配对，保证两处编译单元里 `REG` 要么都是 `register`，
 * 要么都是空展开。
 *
 * @note 字符串操作统一走 `dhry_port.h` 提供的 `dhry_strcmp()` 等移植桩，
 * 而非标准库 `strcmp()`，以便在裸机固件中避免依赖 libc。属代码现状，本批仅登记不改。
 */

#include "dhry.h"
#include "dhry_port.h"

#ifndef REG
#define REG
/* REG becomes defined as empty */
/* i.e. no register variables   */
#endif

extern int  Int_Glob;
extern char Ch_1_Glob;

/* forward declaration necessary */
Boolean Func_3(Enumeration Enum_Par_Val);

/** @brief 枚举转换过程：先把入参枚举写入出参，再依 `Func_3()` 结果和 `switch` 分支覆盖它。
 *
 * @details 官方注释约定本过程在主路径中执行一次，且 `Enum_Val_Par == Ident_3`，
 * 最终 `*Enum_Ref_Par` 变为 `Ident_2`。具体顺序为：先 `*Enum_Ref_Par = Enum_Val_Par`，
 * 再用 `!Func_3(Enum_Val_Par)` 判定（主路径为假，不写 `Ident_4`），
 * 最后按 `Enum_Val_Par` 落到 `case Ident_3` 写入 `Ident_2`。
 * 其余 `case` 分别覆盖：`Ident_1` 原值回写、`Ident_2` 依 `Int_Glob > 100` 二选一、
 * `Ident_5` 写 `Ident_3`。
 *
 * @param[in] Enum_Val_Par 源枚举值，决定 `switch` 走哪个分支。
 * @param[out] Enum_Ref_Par 出参，返回转换后的枚举值；函数先以入参初始化它。
 * @note `case Ident_4` 分支体只有 `break`，不改写出参，因而保留前面赋的入参原值；
 *     该行为由 `Proc_6()` 顶部注释隐含，并非笔误。属代码现状，本批仅登记不改。
 */void Proc_6(Enum_Val_Par, Enum_Ref_Par)
    /*********************************/
    /* executed once */
    /* Enum_Val_Par == Ident_3, Enum_Ref_Par becomes Ident_2 */

    Enumeration Enum_Val_Par;
Enumeration *Enum_Ref_Par;
{
    *Enum_Ref_Par = Enum_Val_Par;

    if (!Func_3(Enum_Val_Par)) {
        /* then, not executed */
        *Enum_Ref_Par = Ident_4;
    }

    switch (Enum_Val_Par) {
        case Ident_1:
            *Enum_Ref_Par = Ident_1;
            break;

        case Ident_2:
            if (Int_Glob > 100) {
                /* then */
                *Enum_Ref_Par = Ident_1;
            } else {
                *Enum_Ref_Par = Ident_4;
            }

            break;

        case Ident_3: /* executed */
            *Enum_Ref_Par = Ident_2;
            break;

        case Ident_4:
            break;

        case Ident_5:
            *Enum_Ref_Par = Ident_3;
            break;
        default:
            break;
    } /* switch */
} /* Proc_6 */

/** @brief 纯算术过程：以 `Int_1_Par_Val + 2 + Int_2_Par_Val` 的和写出参，覆盖整型加法与指针写。
 *
 * @details 在主循环里被调用三次，官方期望结果依次为 7、17、18，
 * 对应入参 (2, 3)、(10, 5)、(6, 10) 三组。
 *
 * @param[in] Int_1_Par_Val 第一个加数，先加 2 存入局部量。
 * @param[in] Int_2_Par_Val 第二个加数，与局部量相加后写出参。
 * @param[out] Int_Par_Ref 结果出参；本过程不读取其原值。
 */void Proc_7(Int_1_Par_Val, Int_2_Par_Val, Int_Par_Ref)
    /**********************************************/
    /* executed three times                                      */
    /* first call:      Int_1_Par_Val == 2, Int_2_Par_Val == 3,  */
    /*                  Int_Par_Ref becomes 7                    */
    /* second call:     Int_1_Par_Val == 10, Int_2_Par_Val == 5, */
    /*                  Int_Par_Ref becomes 17                   */
    /* third call:      Int_1_Par_Val == 6, Int_2_Par_Val == 10, */
    /*                  Int_Par_Ref becomes 18                   */
    One_Fifty Int_1_Par_Val;
One_Fifty  Int_2_Par_Val;
One_Fifty *Int_Par_Ref;
{
    One_Fifty Int_Loc;

    Int_Loc      = Int_1_Par_Val + 2;
    *Int_Par_Ref = Int_2_Par_Val + Int_Loc;
} /* Proc_7 */

/** @brief 数组访问过程：对一维、二维全局数组按下标重复读写，并把 `Int_Glob` 固定为 5。
 *
 * @details 以 `Int_Loc = Int_1_Par_Val + 5` 为基址，依次完成：
 * `Arr_1_Par_Ref[Int_Loc] = Int_2_Par_Val`、把该值复制到 `Int_Loc + 1`、
 * 在 `Int_Loc + 30` 处写回基址；然后对 `Arr_2_Par_Ref[Int_Loc][Int_Loc]` 与
 * `[Int_Loc][Int_Loc + 1]` 各写一次基址，再让 `Arr_2_Par_Ref[Int_Loc][Int_Loc - 1]` 自增 1，
 * 最后在 `[Int_Loc + 20][Int_Loc]` 处复制一维数组的值。
 * 官方约定本过程执行一次，`Int_1_Par_Val == 3`、`Int_2_Par_Val == 7`。
 *
 * @param[out] Arr_1_Par_Ref 一维数组（`One_Fifty`，50 项），被写入三个下标位置。
 * @param[in,out] Arr_2_Par_Ref 二维数组（`Arr_2_Dim`，50x50），既有赋值也有读后自增。
 * @param[in] Int_1_Par_Val 基址来源，加 5 后参与所有下标计算。
 * @param[in] Int_2_Par_Val 写入一维数组的数值。
 * @note 下标 `Int_Loc`、`Int_Loc + 30`、`Int_Loc + 20` 完全由入参决定，
 *     函数自身不做边界检查；`Int_1_Par_Val` 超过约 115 时 `Int_Loc + 30` 将越过
 *     `Arr_1_Glob[50]` 的容量（基准固定传 3，实际不触发）。属代码现状，本批仅登记不改。
 */void Proc_8(Arr_1_Par_Ref, Arr_2_Par_Ref, Int_1_Par_Val, Int_2_Par_Val)
    /*********************************************************************/
    /* executed once      */
    /* Int_Par_Val_1 == 3 */
    /* Int_Par_Val_2 == 7 */
    Arr_1_Dim Arr_1_Par_Ref;
Arr_2_Dim Arr_2_Par_Ref;
int       Int_1_Par_Val;
int       Int_2_Par_Val;
{
    REG One_Fifty Int_Index;
    REG One_Fifty Int_Loc;

    Int_Loc                     = Int_1_Par_Val + 5;
    Arr_1_Par_Ref[Int_Loc]      = Int_2_Par_Val;
    Arr_1_Par_Ref[Int_Loc + 1]  = Arr_1_Par_Ref[Int_Loc];
    Arr_1_Par_Ref[Int_Loc + 30] = Int_Loc;

    for (Int_Index = Int_Loc; Int_Index <= Int_Loc + 1; ++Int_Index) {
        Arr_2_Par_Ref[Int_Loc][Int_Index] = Int_Loc;
    }

    Arr_2_Par_Ref[Int_Loc][Int_Loc - 1] += 1;
    Arr_2_Par_Ref[Int_Loc + 20][Int_Loc] = Arr_1_Par_Ref[Int_Loc];
    Int_Glob                             = 5;
} /* Proc_8 */

/** @brief 字符比较函数：比较两个大写字母，不等返回 `Ident_1`，相等则写全局并返回 `Ident_2`。
 *
 * @details 通过局部别名 `Ch_2_Loc = Ch_1_Loc` 引入一次多余赋值，用来覆盖
 * 字符型变量的复制与比较。官方注释给出三次调用的实参对，均使两字符不等，
 * 因此走 `return (Ident_1)` 路径。
 *
 * @param[in] Ch_1_Par_Val 第一个字符。
 * @param[in] Ch_2_Par_Val 第二个字符，仅参与比较。
 * @return 两字符不等时为 `Ident_1`；相等时为 `Ident_2`，同时把 `Ch_1_Glob` 改写为该字符。
 * @note 返回值类型是 `Enumeration` 而非布尔，调用方（`Func_2()` 与 `dhry_main()`）
 *     都以 `== Ident_1` 的方式把它当谓词使用，语义依赖具体枚举常量取值。
 *     属代码现状，本批仅登记不改。
 */Enumeration Func_1(Ch_1_Par_Val, Ch_2_Par_Val)
/*************************************************/
/* executed three times                                         */
/* first call:      Ch_1_Par_Val == 'H', Ch_2_Par_Val == 'R'    */
/* second call:     Ch_1_Par_Val == 'A', Ch_2_Par_Val == 'C'    */
/* third call:      Ch_1_Par_Val == 'B', Ch_2_Par_Val == 'C'    */

Capital_Letter Ch_1_Par_Val;
Capital_Letter Ch_2_Par_Val;
{
    Capital_Letter Ch_1_Loc;
    Capital_Letter Ch_2_Loc;

    Ch_1_Loc = Ch_1_Par_Val;
    Ch_2_Loc = Ch_1_Loc;

    if (Ch_2_Loc != Ch_2_Par_Val) {
        /* then, executed */
        return (Ident_1);
    } else /* not executed */
    {
        Ch_1_Glob = Ch_1_Loc;
        return (Ident_2);
    }
} /* Func_1 */

/** @brief 字符串比较函数：以两个 30 字节字符串为对象，覆盖循环、函数调用、字符比较与库函数调用。
 *
 * @details 从 `Int_Loc = 2` 开始进入 `while (Int_Loc <= 2)`；循环体内调用
 * `Func_1(Str_1_Par_Ref[Int_Loc], Str_2_Par_Ref[Int_Loc + 1])`，
 * 返回 `Ident_1` 时把 `Ch_Loc` 置 `A` 并使 `Int_Loc` 变为 3，从而退出循环（官方注释称
 * 循环体恰好执行一次）。随后两个 `if` 分别考察 `Ch_Loc` 落在 `W`~`Z` 区间和等于 `R`，
 * 官方路径下都不成立；最后调用 `dhry_strcmp()`，其结果不大于 0 时返回假。
 * 官方约定两串为 `DHRYSTONE PROGRAM, 1'ST STRING` 与 `2'ND STRING`，比较结果为负，
 * 故返回 `false`；`dhry_main()` 取反后使 `Bool_Glob == 1`。
 *
 * @param[in] Str_1_Par_Ref 第一个字符串缓冲区（`Str_30`，即 30 字节数组）。
 * @param[in] Str_2_Par_Ref 第二个字符串缓冲区。
 * @return 布尔结果；在官方期望路径下为假。
 * @note 局部 `Ch_Loc` 未初始化即参与后续比较：若 `Func_1()` 的返回不等于 `Ident_1`，
 *     `while` 循环条件不会改变而成为死循环，且退出后读到的仍是未定义值。
 *     `dhry_strcmp()` 按 C 字符串处理，而 `Str_30` 只有 30 字节，
 *     17 字符的测试串恰好留得出结束符；若传入被填满 30 字节的缓冲区则可能越界读。
 *     属代码现状，本批仅登记不改。
 */Boolean Func_2(Str_1_Par_Ref, Str_2_Par_Ref)
/*************************************************/
/* executed once */
/* Str_1_Par_Ref == "DHRYSTONE PROGRAM, 1'ST STRING" */
/* Str_2_Par_Ref == "DHRYSTONE PROGRAM, 2'ND STRING" */

Str_30 Str_1_Par_Ref;
Str_30 Str_2_Par_Ref;
{
    REG One_Thirty Int_Loc;
    Capital_Letter Ch_Loc;

    Int_Loc = 2;

    while (Int_Loc <= 2) { /* loop body executed once */
        if (Func_1(Str_1_Par_Ref[Int_Loc], Str_2_Par_Ref[Int_Loc + 1]) == Ident_1)
        /* then, executed */
        {
            Ch_Loc = 'A';
            Int_Loc += 1;
        } /* if, while */
    }

    if (Ch_Loc >= 'W' && Ch_Loc < 'Z') {
        /* then, not executed */
        Int_Loc = 7;
    }

    if (Ch_Loc == 'R') {
        /* then, not executed */
        return (true);
    } else /* executed */
    {
        if (dhry_strcmp(Str_1_Par_Ref, Str_2_Par_Ref) > 0)
        /* then, not executed */
        {
            Int_Loc += 7;
            Int_Glob = Int_Loc;
            return (true);
        } else { /* executed */
            return (false);
        }
    } /* if Ch_Loc */
} /* Func_2 */

/** @brief 谓词函数：判断枚举参数是否等于 `Ident_3`，只覆盖一次赋值与一次相等比较。
 *
 * @details 经局部别名 `Enum_Loc` 中转后与 `Ident_3` 比较，供 `Proc_6()` 取反使用。
 * 文件顶部另有 ANSI 原型声明，因此本过程虽为 K&R 旧式定义仍能在调用点做类型检查。
 *
 * @param[in] Enum_Par_Val 待判别的枚举值。
 * @return 等于 `Ident_3` 时为真，其余为假。
 */Boolean     Func_3(Enum_Par_Val)
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










/* executed once        */
/* Enum_Par_Val == Ident_3 */
Enumeration Enum_Par_Val;
{
    Enumeration Enum_Loc;

    Enum_Loc = Enum_Par_Val;

    if (Enum_Loc == Ident_3) {
        /* then, executed */
        return (true);
    } else { /* not executed */
        return (false);
    }
} /* Func_3 */
