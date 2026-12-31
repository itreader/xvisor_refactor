#!/bin/bash
# 全仓库 C 源码格式化（面向 MISRA-C:2012）
#
# 风格由 .clang-format 决定（InsertBraces=true 满足 MISRA 15.6，
# SortIncludes=Never 保持裸机代码的 include 顺序依赖）。
#
# 用法:
#   ./format_all.sh            仅 clang-format
#   ./format_all.sh --astyle   额外先跑一遍 astyle（与 clang-format 规则冲突，默认关闭）
#
# 依赖: sudo apt install clang-format

config="./.clang-format"
astyle_config="./astyle.config"
run_astyle=0
[ "$1" = "--astyle" ] && run_astyle=1

# 排除说明：
#   build/                     构建产物目录
#   arm_asm_macro.h            纯 ARM 汇编宏定义，clang-format 会破坏语法
#   tools/openconf/*.c         flex/bison 生成的文件，构建时自动重新生成
readarray -t files < <(find ./ -type f \( -name "*.c" -o -name "*.h" \) \
    -not -path "./build/*" -not -path "./.git/*" \
    -not -name "arm_asm_macro.h" \
    -not -path "./tools/openconf/lex.zconf.c" \
    -not -path "./tools/openconf/zconf.hash.c" \
    | sort)

echo "待格式化文件数: ${#files[@]}"

for f in "${files[@]}"; do
    [ $run_astyle -eq 1 ] && astyle -n --options="${astyle_config}" "$f"
    if clang-format --style=file:"$config" -i "$f" 2>/dev/null; then
        continue
    fi
    # 少数头文件会被 clang-format 误判为 Objective-C，改用 C 语言假定重试
    if clang-format --style=file:"$config" -assume-filename=x.c <"$f" >"$f.tmp"; then
        cat "$f.tmp" >"$f"
    else
        echo "格式化失败: $f"
    fi
    rm -f "$f.tmp"
done

echo "完成"
