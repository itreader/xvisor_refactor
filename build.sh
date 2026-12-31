#!/bin/bash

#=====================================================#
#  Xvisor 编译脚本 — 支持多板子选择
#
#  用法:
#    ./build.sh [选项] [板子名称]
#
#  支持的板子:
#    generic-v8   (默认) ARM64 通用 virt 平台
#    generic-v7   ARM32 VE 平台
#    rk3399       Rockchip RK3399 (含PCIe)
#    x86_64       x86_64 通用平台
#    riscv-32     RISC-V 32位
#    riscv-64     RISC-V 64位
#
#  选项:
#    --clean      仅清理构建产物，不编译
#    --help, -h   显示帮助信息
#
#  示例:
#    ./build.sh              # 默认编译 generic-v8
#    ./build.sh rk3399       # 编译 RK3399
#    ./build.sh --clean      # 清理
#=====================================================#

#############prepare uboot################
if [ ! -d "./environment" ]; then
  mkdir environment
fi

#cd environment
#if [ ! -f "./u-boot-2020.01.tar.bz2" ];then
#    wget ftp://ftp.denx.de/pub/u-boot/u-boot-2020.01.tar.bz2
#    tar vxf u-boot-2020.01.tar.bz2
#fi


#=====================#
#  参数解析
#=====================#

show_help() {
    echo ""
    echo "用法: ./build.sh [选项] [板子名称]"
    echo ""
    echo "支持的板子:"
    echo "  generic-v8   (默认) ARM64 通用 virt 平台"
    echo "  generic-v7   ARM32 VE 平台"
    echo "  rk3399       Rockchip RK3399 (含PCIe)"
    echo "  x86_64       x86_64 通用平台"
    echo "  riscv-32     RISC-V 32位"
    echo "  riscv-64     RISC-V 64位"
    echo ""
    echo "选项:"
    echo "  --clean      仅清理构建产物，不编译"
    echo "  --help, -h   显示此帮助信息"
    echo ""
    exit 0
}

BOARD=""
CLEAN_ONLY=0

for arg in "$@"; do
    case "$arg" in
        --help|-h)
            show_help
            ;;
        --clean)
            CLEAN_ONLY=1
            ;;
        *)
            BOARD="$arg"
            ;;
    esac
done

####################清理函数#################

clean_build() {
    echo "[clean] 清理构建产物..."
    rm -rf build/
    find . -name "*.o" -not -path "./linux-7.0.12/*" | xargs rm -f 2>/dev/null
    find . -name "*.sh" | xargs chmod a+x 2>/dev/null
    find . -name "*.py" | xargs chmod a+x 2>/dev/null
    rm -f tools/openconf/conf
    rm -f tools/openconf/.depend
    rm -f tools/openconf/lex.zconf.c
    rm -f tools/openconf/zconf.hash.c
}

# --clean 模式: 仅清理后退出
if [ $CLEAN_ONLY -eq 1 ]; then
    clean_build
    echo "[clean] 清理完成"
    exit 0
fi

#=====================#
#  板子选择
#=====================#

# 板子名称 → (架构, defconfig, 测试目录, mkimage地址) 的映射
case "$BOARD" in
    ""|generic-v8|GENERIC-V8)
        ARCH_NAME="arm"
        DEFCONFIG="generic-v8-defconfig"
        TEST_DIR="tests/arm64/virt-v8/basic"
        CROSS_COMPILE_VAL="aarch64-linux-gnu-"
        LOAD_ADDR="0x00080000"
        ENTRY_ADDR="0x00080000"
        IMG_NAME="Xvisor"
        ;;
    generic-v7|GENERIC-V7)
        ARCH_NAME="arm"
        DEFCONFIG="generic-v7-ve-defconfig"
        TEST_DIR="tests/arm32/vexpress-a15/basic"
        CROSS_COMPILE_VAL="arm-linux-gnueabihf-"
        LOAD_ADDR="0x00080000"
        ENTRY_ADDR="0x00080000"
        IMG_NAME="Xvisor"
        ;;
    rk3399|RK3399)
        ARCH_NAME="arm"
        DEFCONFIG="rk3399-defconfig"
        TEST_DIR="tests/arm64/virt-v8/basic"
        CROSS_COMPILE_VAL="aarch64-linux-gnu-"
        LOAD_ADDR="0x00080000"
        ENTRY_ADDR="0x00080000"
        IMG_NAME="Xvisor-RK3399"
        ;;
    x86_64|X86_64)
        ARCH_NAME="x86"
        DEFCONFIG="x86_64_generic-defconfig"
        TEST_DIR=""
        CROSS_COMPILE_VAL=""
        LOAD_ADDR=""
        ENTRY_ADDR=""
        IMG_NAME="Xvisor-x86_64"
        ;;
    riscv-32|RISCV-32)
        ARCH_NAME="riscv"
        DEFCONFIG="generic-32b-defconfig"
        TEST_DIR=""
        CROSS_COMPILE_VAL="riscv32-unknown-linux-gnu-"
        LOAD_ADDR=""
        ENTRY_ADDR=""
        IMG_NAME="Xvisor-riscv32"
        ;;
    riscv-64|RISCV-64)
        ARCH_NAME="riscv"
        DEFCONFIG="generic-64b-defconfig"
        TEST_DIR=""
        CROSS_COMPILE_VAL="riscv64-unknown-linux-gnu-"
        LOAD_ADDR=""
        ENTRY_ADDR=""
        IMG_NAME="Xvisor-riscv64"
        ;;
    *)
        echo "错误: 未知的板子名称 '$BOARD'"
        echo "运行 ./build.sh --help 查看支持的板子"
        exit 1
        ;;
esac

# 若预设交叉编译器不存在，自动回退到常见替代命名（如 riscv64-unknown-linux-gnu- -> riscv64-linux-gnu-）
if ! command -v "${CROSS_COMPILE_VAL}gcc" >/dev/null 2>&1; then
    ALT_CROSS="${CROSS_COMPILE_VAL%-unknown-linux-gnu-}-linux-gnu-"
    if [ "$ALT_CROSS" != "$CROSS_COMPILE_VAL" ] && command -v "${ALT_CROSS}gcc" >/dev/null 2>&1; then
        echo "[build] 提示: ${CROSS_COMPILE_VAL}gcc 不存在，改用 ${ALT_CROSS}gcc"
        CROSS_COMPILE_VAL="$ALT_CROSS"
    fi
fi

export ARCH=$ARCH_NAME
export CROSS_COMPILE=$CROSS_COMPILE_VAL

defconfig_path="arch/$ARCH_NAME/configs/$DEFCONFIG"
if [ ! -f "$defconfig_path" ]; then
    echo "错误: defconfig 文件不存在: $defconfig_path"
    exit 1
fi

echo "====================================="
echo "  板子: $BOARD"
echo "  架构: $ARCH_NAME"
echo "  配置: $DEFCONFIG"
echo "====================================="


####################build XVisor#################

VERBOSE_INFO=0

clean_build

# 使用选择的 defconfig
echo "[build] 配置: make ARCH=$ARCH_NAME $DEFCONFIG"
make ARCH=$ARCH_NAME $DEFCONFIG VERBOSE=${VERBOSE_INFO}

# 编译
echo "[build] 编译中..."
make VERBOSE=${VERBOSE_INFO}

# 生成 uImage (仅 ARM)
if [ -n "$LOAD_ADDR" ]; then
    mkimage -A arm64 -O linux -T kernel -C none \
        -a $LOAD_ADDR -e $ENTRY_ADDR \
        -n $IMG_NAME \
        -d build/vmm.bin build/uvmm.bin
    echo "[build] 生成 build/uvmm.bin"
fi

# 编译测试用例
if [ -n "$TEST_DIR" ] && [ -d "$TEST_DIR" ]; then
    echo "[build] 编译测试: $TEST_DIR"
    make -C $TEST_DIR VERBOSE=${VERBOSE_INFO}
fi

echo ""
echo "====================================="
echo "  编译完成!"
echo "  板子: $BOARD"
echo "  产物: build/vmm.bin"
if [ -n "$LOAD_ADDR" ]; then
    echo "  UImage: build/uvmm.bin"
fi
echo "====================================="
echo ""
