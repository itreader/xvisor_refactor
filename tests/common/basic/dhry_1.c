/**
 * @file tests/common/basic/dhry_1.c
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
 *  File:       dhry_1.c (part 2 of 3)
 *
 *  Date:       May 25, 1988
 *
 *  Updated By: Anup Patel (anup@brainfault.org) for portablity.
 *
 *  Author:     Reinhold P. Weicker
 *
 ****************************************************************************
 */

/**
 * @file dhry_1.c
 * @author Reinhold P. Weicker (original) / Anup Patel (portability fixes)
 * @brief Dhrystone 2.1 基准测试的主体部分：全局数据、驱动过程与结果打印。
 *
 * @details 本文件是官方 "DHRYSTONE" Benchmark Program（C, Version 2.1）三段源码
 * 中的第 2 段，配合 `dhry.h`（类型与原型）与 `dhry_2.c`（`Proc_6`~`Func_3`）使用。
 * 它承担三件事：
 *  - 定义基准用到的全部全局变量（`Ptr_Glob`、`Int_Glob`、`Arr_1_Glob` 等），
 *    `dhry.h` 只以 `extern` 声明它们，链接后由 `tests/common/basic/basic_main.c`
 *    一类的入口调用 `dhry_main()`；
 *  - 用 `dhry_malloc()` 构造两个 `Rec_Type` 记录和互为指向的循环指针链，
 *    然后按固定顺序调用各过程，每轮的动作序列与官方期望值严格对应；
 *  - 通过 `dhry_timestamp()` 取起止时间戳，换算每次循环的微秒数、每秒
 *    Dhrystone 次数，并按 `1757` Dhrystones/s 等于 1 VAX MIPS 的系数折算 MIPS。
 *
 * 所有输入输出都不直接用 stdio，而是走 `dhry_port.h` 提供的 `dhry_prints()`、
 * `dhry_printi()`、`dhry_malloc()`、`dhry_strcpy()`、`dhry_sdiv32()` 等移植桩，
 * 因此本文件在裸机固件里也能跑。
 *
 * @note 官方源码里的 `Number_Of_Runs` 由键盘输入或命令行参数决定，本移植版改为
 * 形参 `iterations`；期望值全部以硬编码字符串打印，程序本身不做实际值与期望值的
 * 比较，测试结果需要人工阅读串口输出。属代码现状，本批仅登记不改。
 */

#include "dhry.h"
#include "dhry_port.h"

/**
 * @name Dhrystone 全局变量
 *
 * 基准测试的可写数据集，由本文件定义、`dhry.h` 以 `extern` 声明、`dhry_2.c`
 * 直接引用。这些指针与记录字段共同构成被测代码的堆访问模式。
 *  @{
 */
Rec_Pointer Ptr_Glob, Next_Ptr_Glob;               /**< 主记录及其后继记录，二者指针互指形成环 */
int         Int_Glob;                              /**< 全局整数，被 `Proc_8` 置 5、被 `Proc_2` 参与减法 */
Boolean     Bool_Glob;                             /**< 全局布尔，`Proc_5` 清零、`Proc_4` 与 `dhry_main` 置位 */
char        Ch_1_Glob, Ch_2_Glob;                  /**< 全局字符，`Proc_5` 置 `A`、`Proc_4` 置 `B`，用于分支覆盖 */
int         Arr_1_Glob[50];                        /**< 一维整数数组，充当 `Proc_8` 的数组写入目标 */
int         Arr_2_Glob[50][50];                    /**< 二维整数数组，基准前预先置 `Arr_2_Glob[8][7] = 10` */
/**@}*/

#ifndef REG
Boolean Reg = false;                               /**< 未使用 `register` 修饰符，供结果页打印说明 */
#define REG                                        /**< 空展开，使 `REG 类型 变量` 退化为普通声明 */
/* REG becomes defined as empty */
/* i.e. no register variables   */
#else
Boolean Reg = true;                                /**< 外部已定义 `REG`，即编译时启用了寄存器变量 */
#endif

/**
 * @name 计时与统计量
 *
 * 由 `dhry_timestamp()` 与 `dhry_port.h` 的换算桩填充，仅用于打印吞吐量。
 *  @{
 */
TimeStamp Begin_Time, End_Time, User_Time;         /**< 循环起始、结束时间戳及二者差值（单位由移植桩决定） */
long      Microseconds, Dhrystones_Per_Second;     /**< 单次 Dhrystone 的微秒数与每秒 Dhrystone 次数 */
/**@}*/

/* end of variables for time measurement */

/* forward declaration necessary */
void        Proc_1(REG Rec_Pointer Ptr_Val_Par);
void        Proc_2(One_Fifty *Int_Par_Ref);
void        Proc_3(Rec_Pointer *Ptr_Ref_Par);
void        Proc_4();
void        Proc_5();
void        Proc_6(Enumeration Enum_Val_Par, Enumeration *Enum_Ref_Par);
void        Proc_7(One_Fifty Int_1_Par_Val, One_Fifty Int_2_Par_Val, One_Fifty *Int_Par_Ref);
void        Proc_8(Arr_1_Dim Arr_1_Par_Ref, Arr_2_Dim Arr_2_Par_Ref, int Int_1_Par_Val, int Int_2_Par_Val);
Enumeration Func_1(Capital_Letter Ch_1_Par_Val, Capital_Letter Ch_2_Par_Val);
Boolean     Func_2(Str_30 Str_1_Par_Ref, Str_30 Str_2_Par_Ref);

/** @brief 运行 Dhrystone 基准：初始化记录与字符串，循环指定次数执行标准过程序列，最后打印期望值对照与吞吐量。
 *
 * @details 执行分为四段：
 *  1. 初始化：`Number_Of_Runs = iterations`；`dhry_malloc()` 申请两个 `Rec_Type`，
 *     令 `Ptr_Glob->Ptr_Comp = Next_Ptr_Glob` 并把 `Discr`、`Enum_Comp`、`Int_Comp`、
 *     `Str_Comp` 置为官方约定的值；随后 `dhry_strcpy()` 准备 `Str_1_Loc`，并显式写入
 *     `Arr_2_Glob[8][7] = 10`（官方发布版遗漏的初始化，不写则读到未定义值）。
 *  2. 计时起点：`Begin_Time = dhry_timestamp()`。
 *  3. 主循环（`Run_Index` 从 1 到 `Number_Of_Runs`）按固定顺序调用
 *     `Proc_5`、`Proc_4`、`Func_2`、`Proc_7`（while 内）、`Proc_8`、`Proc_1`、`Proc_2`，
 *     并用 `Func_1` 的返回值与 `Enum_Loc` 比较来决定 `for (Ch_Index ...)` 内的分支是否执行
 *     （官方路径下该分支不执行）；算术部分使用 `dhry_sdiv32()` 而非 `/`，以适配无除法指令的目标。
 *  4. 收尾：`End_Time = dhry_timestamp()`，逐项打印实际值与硬编码期望值，再算出
 *     `Microseconds`、`Dhrystones_Per_Second`，并以 `Dhrystones_Per_Second / 1757`
 *     给出 VAX MIPS 参考值；`User_Time` 小于 `Too_Small_Time` 时只提示增加循环次数。
 *
 * @param[in] iterations 基准主循环执行次数，直接作为 `Number_Of_Runs` 使用。
 * @note 未检查 `dhry_malloc()` 的返回值，堆不足时后续解引用会直接踩空指针；
 *     `iterations` 为 0 时仍会做除法换算，且打印出的期望值不会与实际值比较，
 *     因此基准是否通过完全依赖人工阅读串口输出。属代码现状，本批仅登记不改。
 */
void dhry_main(int iterations)
/*****/

/* main program, corresponds to procedures        */
/* Main and Proc_0 in the Ada version             */
{
    One_Fifty     Int_1_Loc;
    REG One_Fifty Int_2_Loc;
    One_Fifty     Int_3_Loc;
    REG char      Ch_Index;
    Enumeration   Enum_Loc;
    Str_30        Str_1_Loc;
    Str_30        Str_2_Loc;
    REG int       Run_Index;
    REG int       Number_Of_Runs;

    /* Initializations */
    Number_Of_Runs                    = iterations;
    Next_Ptr_Glob                     = (Rec_Pointer)dhry_malloc(sizeof(Rec_Type));
    Ptr_Glob                          = (Rec_Pointer)dhry_malloc(sizeof(Rec_Type));

    Ptr_Glob->Ptr_Comp                = Next_Ptr_Glob;
    Ptr_Glob->Discr                   = Ident_1;
    Ptr_Glob->variant.var_1.Enum_Comp = Ident_3;
    Ptr_Glob->variant.var_1.Int_Comp  = 40;
    dhry_strcpy(Ptr_Glob->variant.var_1.Str_Comp, "DHRYSTONE PROGRAM, SOME STRING");
    dhry_strcpy(Str_1_Loc, "DHRYSTONE PROGRAM, 1'ST STRING");

    Arr_2_Glob[8][7] = 10;
    /* Was missing in published program. Without this statement,    */
    /* Arr_2_Glob [8][7] would have an undefined value.             */
    /* Warning: With 16-Bit processors and Number_Of_Runs > 32000,  */
    /* overflow may occur for this array element.                   */

    dhry_prints("\n");
    dhry_prints("Dhrystone Benchmark, Version 2.1 (Language: C)\n");
    dhry_prints("\n");

    if (Reg) {
        dhry_prints("Program compiled with 'register' attribute\n");
        dhry_prints("\n");
    } else {
        dhry_prints("Program compiled without 'register' attribute\n");
        dhry_prints("\n");
    }

    dhry_prints("Execution starts, ");
    dhry_printi(Number_Of_Runs);
    dhry_prints(" runs through Dhrystone\n");

    /***************/
    /* Start timer */
    /***************/

    Begin_Time = dhry_timestamp();

    for (Run_Index = 1; Run_Index <= Number_Of_Runs; ++Run_Index) {

        Proc_5();
        Proc_4();
        /* Ch_1_Glob == 'A', Ch_2_Glob == 'B', Bool_Glob == true */
        Int_1_Loc = 2;
        Int_2_Loc = 3;
        dhry_strcpy(Str_2_Loc, "DHRYSTONE PROGRAM, 2'ND STRING");
        Enum_Loc  = Ident_2;
        Bool_Glob = !Func_2(Str_1_Loc, Str_2_Loc);

        /* Bool_Glob == 1 */
        while (Int_1_Loc < Int_2_Loc) /* loop body executed once */
        {
            Int_3_Loc = 5 * Int_1_Loc - Int_2_Loc;
            /* Int_3_Loc == 7 */
            Proc_7(Int_1_Loc, Int_2_Loc, &Int_3_Loc);
            /* Int_3_Loc == 7 */
            Int_1_Loc += 1;
        } /* while */

        /* Int_1_Loc == 3, Int_2_Loc == 3, Int_3_Loc == 7 */
        Proc_8(Arr_1_Glob, Arr_2_Glob, Int_1_Loc, Int_3_Loc);
        /* Int_Glob == 5 */
        Proc_1(Ptr_Glob);

        for (Ch_Index = 'A'; Ch_Index <= Ch_2_Glob; ++Ch_Index)
        /* loop body executed twice */
        {
            if (Enum_Loc == Func_1(Ch_Index, 'C'))
            /* then, not executed */
            {
                Proc_6(Ident_1, &Enum_Loc);
                dhry_strcpy(Str_2_Loc, "DHRYSTONE PROGRAM, 3'RD STRING");
                Int_2_Loc = Run_Index;
                Int_Glob  = Run_Index;
            }
        }

        /* Int_1_Loc == 3, Int_2_Loc == 3, Int_3_Loc == 7 */
        Int_2_Loc = Int_2_Loc * Int_1_Loc;
        Int_1_Loc = dhry_sdiv32(Int_2_Loc, Int_3_Loc);
        Int_2_Loc = 7 * (Int_2_Loc - Int_3_Loc) - Int_1_Loc;
        /* Int_1_Loc == 1, Int_2_Loc == 13, Int_3_Loc == 7 */
        Proc_2(&Int_1_Loc);
        /* Int_1_Loc == 5 */

    } /* loop "for Run_Index" */

    /**************/
    /* Stop timer */
    /**************/

    End_Time = dhry_timestamp();

    dhry_prints("Execution ends\n");
    dhry_prints("\n");
    dhry_prints("Final values of the variables used in the benchmark:\n");
    dhry_prints("\n");
    dhry_prints("Int_Glob:            ");
    dhry_printi(Int_Glob);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(5);
    dhry_prints("\n");
    dhry_prints("Bool_Glob:           ");
    dhry_printi(Bool_Glob);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(1);
    dhry_prints("\n");
    dhry_prints("Ch_1_Glob:           ");
    dhry_printc(Ch_1_Glob);
    dhry_prints("\n");
    dhry_prints("        should be:   A\n");
    dhry_prints("Ch_2_Glob:           ");
    dhry_printc(Ch_2_Glob);
    dhry_prints("\n");
    dhry_prints("        should be:   B\n");
    dhry_prints("Arr_1_Glob[8]:       ");
    dhry_printi(Arr_1_Glob[8]);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(7);
    dhry_prints("\n");
    dhry_prints("Arr_2_Glob[8][7]:    ");
    dhry_printi(Arr_2_Glob[8][7]);
    dhry_prints("\n");
    dhry_prints("        should be:   Number_Of_Runs + 10\n");
    dhry_prints("Ptr_Glob->\n");
    dhry_prints("  Ptr_Comp:          ");
    dhry_printl((uint64_t)Ptr_Glob->Ptr_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   (implementation-dependent)\n");
    dhry_prints("  Discr:             ");
    dhry_printi(Ptr_Glob->Discr);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(0);
    dhry_prints("\n");
    dhry_prints("  Enum_Comp:         ");
    dhry_printi(Ptr_Glob->variant.var_1.Enum_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(2);
    dhry_prints("\n");
    dhry_prints("  Int_Comp:          ");
    dhry_printi(Ptr_Glob->variant.var_1.Int_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(17);
    dhry_prints("\n");
    dhry_prints("  Str_Comp:          ");
    dhry_prints(Ptr_Glob->variant.var_1.Str_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   DHRYSTONE PROGRAM, SOME STRING\n");
    dhry_prints("Next_Ptr_Glob->\n");
    dhry_prints("  Ptr_Comp:          ");
    dhry_printl((uint64_t)Next_Ptr_Glob->Ptr_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   (implementation-dependent), same as above\n");
    dhry_prints("  Discr:             ");
    dhry_printi(Next_Ptr_Glob->Discr);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(0);
    dhry_prints("\n");
    dhry_prints("  Enum_Comp:         ");
    dhry_printi(Next_Ptr_Glob->variant.var_1.Enum_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(1);
    dhry_prints("\n");
    dhry_prints("  Int_Comp:          ");
    dhry_printi(Next_Ptr_Glob->variant.var_1.Int_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(18);
    dhry_prints("\n");
    dhry_prints("  Str_Comp:          ");
    dhry_prints(Next_Ptr_Glob->variant.var_1.Str_Comp);
    dhry_prints("\n");
    dhry_prints("        should be:   DHRYSTONE PROGRAM, SOME STRING\n");
    dhry_prints("Int_1_Loc:           ");
    dhry_printi(Int_1_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(5);
    dhry_prints("\n");
    dhry_prints("Int_2_Loc:           ");
    dhry_printi(Int_2_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(13);
    dhry_prints("\n");
    dhry_prints("Int_3_Loc:           ");
    dhry_printi(Int_3_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(7);
    dhry_prints("\n");
    dhry_prints("Enum_Loc:            ");
    dhry_printi(Enum_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   ");
    dhry_printi(1);
    dhry_prints("\n");
    dhry_prints("Str_1_Loc:           ");
    dhry_prints(Str_1_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   DHRYSTONE PROGRAM, 1'ST STRING\n");
    dhry_prints("Str_2_Loc:           ");
    dhry_prints(Str_2_Loc);
    dhry_prints("\n");
    dhry_prints("        should be:   DHRYSTONE PROGRAM, 2'ND STRING\n");
    dhry_prints("\n");

    User_Time = End_Time - Begin_Time;

    if (User_Time < Too_Small_Time) {
        dhry_prints("Measured time too small to obtain meaningful results\n");
        dhry_prints("Please increase number of runs\n");
        dhry_prints("\n");
    } else {
        Microseconds          = dhry_to_microsecs(User_Time);
        Dhrystones_Per_Second = dhry_iter_per_sec(User_Time, Number_Of_Runs);
        dhry_prints("Microseconds for one run through Dhrystone: ");
        dhry_printi(Microseconds);
        dhry_prints(" \n");
        dhry_prints("Dhrystones per Second:                      ");
        dhry_printi(Dhrystones_Per_Second);
        dhry_prints(" \n");
        dhry_prints("Dhrystones MIPS:                            ");
        dhry_printi(dhry_sdiv32(Dhrystones_Per_Second, 1757));
        dhry_prints(" \n");
        dhry_prints("\n");
    }
}

/** @brief 复制并改写记录：把 `Ptr_Glob` 的内容搬到后继记录，再按判别式分支更新指针与整型字段。
 *
 * @details 先用 `structassign()` 把 `*Ptr_Glob` 整体赋给 `Ptr_Val_Par->Ptr_Comp` 所指记录；
 * 局部别名 `Next_Record` 在入口就固定为 `Ptr_Val_Par->Ptr_Comp`，因此后续对
 * `Next_Record->Ptr_Comp` 的改写不会影响 `Ptr_Val_Par->Ptr_Comp` 本身。
 * 随后把 `variant.var_1.Int_Comp` 置 5 并同步给 `Next_Record`，再调用 `Proc_3()`
 * 间接触发对 `Ptr_Glob->Ptr_Comp` 的写操作。由于 `Discr` 在基准初始化时就是 `Ident_1`，
 * 实际走 `if` 分支：置 `Int_Comp = 6`、用 `Proc_6()` 转换 `Enum_Comp`、把 `Ptr_Comp`
 * 重新指回 `Ptr_Glob->Ptr_Comp`，最后用 `Proc_7()` 把 `Int_Comp` 改写为算术结果。
 *
 * @param[in] Ptr_Val_Par 待处理记录的指针；本过程只读取其指向的内容并写回该记录及其后继。
 * @note 本函数为 K&R 旧式定义，形参类型写在签名之后，`REG` 修饰只在 `dhry_1.c` 顶部的原型里出现。
 *     `else` 分支的 `structassign(*Ptr_Val_Par, *Ptr_Val_Par->Ptr_Comp)` 在基准的固定初值下
 *     永不执行，属官方源码为覆盖两条路径而保留的写法。属代码现状，本批仅登记不改。
 */void Proc_1(Ptr_Val_Par)
    /******************/

    REG Rec_Pointer Ptr_Val_Par;
/* executed once */
{
    REG Rec_Pointer Next_Record = Ptr_Val_Par->Ptr_Comp;
    /* == Ptr_Glob_Next */
    /* Local variable, initialized with Ptr_Val_Par->Ptr_Comp,    */
    /* corresponds to "rename" in Ada, "with" in Pascal           */

    structassign(*Ptr_Val_Par->Ptr_Comp, *Ptr_Glob);
    Ptr_Val_Par->variant.var_1.Int_Comp = 5;
    Next_Record->variant.var_1.Int_Comp = Ptr_Val_Par->variant.var_1.Int_Comp;
    Next_Record->Ptr_Comp               = Ptr_Val_Par->Ptr_Comp;
    Proc_3(&Next_Record->Ptr_Comp);

    /* Ptr_Val_Par->Ptr_Comp->Ptr_Comp
                        == Ptr_Glob->Ptr_Comp */
    if (Next_Record->Discr == Ident_1)
    /* then, executed */
    {
        Next_Record->variant.var_1.Int_Comp = 6;
        Proc_6(Ptr_Val_Par->variant.var_1.Enum_Comp, &Next_Record->variant.var_1.Enum_Comp);
        Next_Record->Ptr_Comp = Ptr_Glob->Ptr_Comp;
        Proc_7(Next_Record->variant.var_1.Int_Comp, 10, &Next_Record->variant.var_1.Int_Comp);
    } else { /* not executed */
        structassign(*Ptr_Val_Par, *Ptr_Val_Par->Ptr_Comp);
    }
} /* Proc_1 */

/** @brief 通过指针形参做定点算术：以 `*Int_Par_Ref + 10` 为起点，减去全局 `Int_Glob` 后写回。
 *
 * @details 循环体写作 `do { ... } while (Enum_Loc != Ident_1)`，退出条件依赖 `if` 分支内
 * 对局部 `Enum_Loc` 的赋值；基准约定进入本过程时 `Ch_1_Glob` 已由 `Proc_5()` 置为 `A`，
 * 故循环体恰好执行一次：`Int_Loc -= 1`，`*Int_Par_Ref = Int_Loc - Int_Glob`。
 * 按官方注释，`*Int_Par_Ref` 入口为 1，出口为 5（`Int_Glob` 此前已被 `Proc_8()` 置 5）。
 *
 * @param[in,out] Int_Par_Ref 指向调用方局部整数的指针，读初值并写回算术结果。
 * @note `Enum_Loc` 未初始化即参与 `while` 条件判断；若 `Ch_1_Glob` 不等于 `A`，
 *     分支不执行、`Enum_Loc` 永不被赋值，循环条件恒真而陷入死循环。该前提仅由基准调用
 *     序列（`Proc_5()` 先置 `Ch_1_Glob = 'A'`）保证。属代码现状，本批仅登记不改。
 */void Proc_2(Int_Par_Ref)
    /******************/
    /* executed once */
    /* *Int_Par_Ref == 1, becomes 4 */

    One_Fifty *Int_Par_Ref;
{
    One_Fifty   Int_Loc;
    Enumeration Enum_Loc;

    Int_Loc = *Int_Par_Ref + 10;

    do { /* executed once */
        if (Ch_1_Glob == 'A')
        /* then, executed */
        {
            Int_Loc -= 1;
            *Int_Par_Ref = Int_Loc - Int_Glob;
            Enum_Loc     = Ident_1;
        } /* if */
    } while (Enum_Loc != Ident_1); /* true */
} /* Proc_2 */

/** @brief 改写二级指针指向的记录指针，并对全局记录的结构字段做一次算术更新。
 *
 * @details 当全局 `Ptr_Glob` 非空时，把 `*Ptr_Ref_Par` 指向 `Ptr_Glob->Ptr_Comp`；
 * 随后无条件调用 `Proc_7(10, Int_Glob, &Ptr_Glob->variant.var_1.Int_Comp)`，
 * 把 `Int_Glob + 20` 的结果写回全局记录字段。本过程刻意不检查 `Ptr_Ref_Par` 自身是否为空。
 *
 * @param[in,out] Ptr_Ref_Par 记录指针变量的地址，由 `Proc_1()` 传入 `&Next_Record->Ptr_Comp`。
 * @note `Ptr_Glob == Null` 时只跳过指针赋值，仍会解引用 `Ptr_Glob` 传给 `Proc_7()`；
 *     即判空保护并不完整。属代码现状，本批仅登记不改。
 */void Proc_3(Ptr_Ref_Par)
    /******************/
    /* executed once */
    /* Ptr_Ref_Par becomes Ptr_Glob */

    Rec_Pointer *Ptr_Ref_Par;

{
    if (Ptr_Glob != Null) {
        /* then, executed */
        *Ptr_Ref_Par = Ptr_Glob->Ptr_Comp;
    }

    Proc_7(10, Int_Glob, &Ptr_Glob->variant.var_1.Int_Comp);
} /* Proc_3 */

/** @brief 无参数过程：仅用全局字符变量构造布尔值并累积到 `Bool_Glob`，同时把 `Ch_2_Glob` 置 `B`。
 *
 * @details 在每轮主循环里紧跟 `Proc_5()` 之后执行，用来覆盖赋值、逻辑或和全局写这三类操作。
 *
 * @note 定义写作 `Proc_4()` 空参数列表（K&R 旧式，等价于不检查参数的旧原型），
 *     与 `dhry_1.c` 顶部 `void Proc_4();` 一致；编译器不会拒绝带实参的调用。
 *     属代码现状，本批仅登记不改。
 */void Proc_4() /* without parameters */
/*******/
/* executed once */
{
    Boolean Bool_Loc;

    Bool_Loc  = Ch_1_Glob == 'A';
    Bool_Glob = Bool_Loc | Bool_Glob;
    Ch_2_Glob = 'B';
} /* Proc_4 */

/** @brief 无参数过程：复位全局标志，为下一轮循环准备 `Ch_1_Glob = 'A'`、`Bool_Glob = false`。
 *
 * @details 每轮主循环第一个执行的过程。它把 `Ch_1_Glob` 置 `A`，从而让后续 `Proc_2()`、
 * `Proc_4()` 的 `if` 判定走官方期望分支；同时清零 `Bool_Glob`，使 `Func_2()` 结果能真正决定其值。
 *
 * @note 与 `Proc_4()` 同样是 K&R 空参数列表写法，不构成功能问题，登记备查。
 *     属代码现状，本批仅登记不改。
 */void Proc_5() /* without parameters */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










/* executed once */
{
    Ch_1_Glob = 'A';
    Bool_Glob = false;
} /* Proc_5 */

/* Procedure for the assignment of structures,          */
/* if the C compiler doesn't support this feature       */
#ifdef NOSTRUCTASSIGN
memcpy(d, s, l) register char *d;
register char *s;
register int   l;
{
    while (l--) {
        *d++ = *s++;
    }
}
#endif
