#!/bin/bash

#=====================================================#
#  Xvisor Raspberry Pi 4 一键构建脚本
#
#  参考: docs/arm/bcm2838-raspi4.txt
#
#  用法:
#    ./build_raspi4.sh [选项]
#
#  选项:
#    --linux-dir DIR      Linux 内核源码目录 (用于编译 guest Linux)
#    --rootfs FILE        BusyBox 根文件系统镜像路径 (rootfs.img)
#    --sd-mount DIR       SD 卡挂载点 (编译完成后自动复制文件)
#    --cross-compile STR  交叉编译器前缀 (默认: aarch64-linux-gnu-)
#    --no-linux           不构建 guest Linux (仅 Basic Firmware)
#    --no-disk            不创建 disk image
#    --clean              仅清理构建产物
#    --help, -h           显示帮助信息
#
#  示例:
#    # 最简构建 (仅 Xvisor + Basic Firmware)
#    ./build_raspi4.sh
#
#    # 带 guest Linux 构建
#    ./build_raspi4.sh --linux-dir /path/to/linux
#
#    # 带 rootfs 构建完整 disk
#    ./build_raspi4.sh --linux-dir /path/to/linux --rootfs /path/to/rootfs.img
#
#    # 构建并复制到 SD 卡
#    ./build_raspi4.sh --sd-mount /media/user/boot
#=====================================================#

set -e

#=====================#
#  默认参数
#=====================#

XVISOR_DIR="$(cd "$(dirname "$0")" && pwd)"
CROSS_COMPILE="aarch64-linux-gnu-"
LINUX_DIR=""
ROOTFS_IMG=""
SD_MOUNT=""
BUILD_LINUX=1
BUILD_DISK=1
CLEAN_ONLY=0
VERBOSE_INFO=0

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

info()  { echo -e "${GREEN}[INFO]${NC} $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC} $*"; }
error() { echo -e "${RED}[ERROR]${NC} $*"; }

#=====================#
#  参数解析
#=====================#

show_help() {
    echo ""
    echo "用法: ./build_raspi4.sh [选项]"
    echo ""
    echo "选项:"
    echo "  --linux-dir DIR      Linux 内核源码目录"
    echo "  --rootfs FILE        BusyBox 根文件系统镜像路径"
    echo "  --sd-mount DIR       SD 卡挂载点"
    echo "  --cross-compile STR  交叉编译器前缀 (默认: aarch64-linux-gnu-)"
    echo "  --no-linux           不构建 guest Linux"
    echo "  --no-disk            不创建 disk image"
    echo "  --clean              仅清理构建产物"
    echo "  --help, -h           显示帮助信息"
    echo ""
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --help|-h)
            show_help
            ;;
        --linux-dir)
            LINUX_DIR="$2"
            shift 2
            ;;
        --rootfs)
            ROOTFS_IMG="$2"
            shift 2
            ;;
        --sd-mount)
            SD_MOUNT="$2"
            shift 2
            ;;
        --cross-compile)
            CROSS_COMPILE="$2"
            shift 2
            ;;
        --no-linux)
            BUILD_LINUX=0
            shift
            ;;
        --no-disk)
            BUILD_DISK=0
            shift
            ;;
        --clean)
            CLEAN_ONLY=1
            shift
            ;;
        *)
            error "未知选项: $1"
            echo "运行 ./build_raspi4.sh --help 查看帮助"
            exit 1
            ;;
    esac
done

#=====================#
#  清理函数
#=====================#

clean_build() {
    info "清理构建产物..."
    cd "$XVISOR_DIR"
    rm -rf build/
    find . -name "*.o" -not -path "./linux-7.0.12/*" | xargs rm -f 2>/dev/null
    find . -name "*.sh" | xargs chmod a+x 2>/dev/null
    find . -name "*.py" | xargs chmod a+x 2>/dev/null
    rm -f tools/openconf/conf
    rm -f tools/openconf/.depend
    rm -f tools/openconf/lex.zconf.c
    rm -f tools/openconf/zconf.hash.c
}

if [ $CLEAN_ONLY -eq 1 ]; then
    clean_build
    info "清理完成"
    exit 0
fi

#=====================#
#  环境检查
#=====================#

check_tool() {
    if ! command -v "$1" &> /dev/null; then
        error "工具 '$1' 未安装，请先安装"
        return 1
    fi
}

info "检查构建工具..."
check_tool "${CROSS_COMPILE}gcc" || { error "请安装交叉编译器: ${CROSS_COMPILE}gcc"; exit 1; }
check_tool "make"
check_tool "dtc"
check_tool "mkimage"
check_tool "genext2fs" || warn "genext2fs 未安装，将跳过 disk image 创建"; BUILD_DISK=0

if [ -n "$LINUX_DIR" ] && [ ! -d "$LINUX_DIR" ]; then
    error "Linux 源码目录不存在: $LINUX_DIR"
    exit 1
fi

if [ -n "$ROOTFS_IMG" ] && [ ! -f "$ROOTFS_IMG" ]; then
    error "rootfs.img 文件不存在: $ROOTFS_IMG"
    exit 1
fi

#=====================#
#  构建配置
#=====================#

export ARCH=arm
export CROSS_COMPILE

BUILD_DIR="${XVISOR_DIR}/build"
DISK_DIR="${BUILD_DIR}/disk"
TEST_DIR="tests/arm64/virt-v8"
DTB_DIR="arch/arm/dts"

info "====================================="
info "  Xvisor Raspberry Pi 4 构建"
info "====================================="
info "  Xvisor 目录: $XVISOR_DIR"
info "  交叉编译器: $CROSS_COMPILE"
[ -n "$LINUX_DIR" ] && info "  Linux 目录: $LINUX_DIR"
[ -n "$ROOTFS_IMG" ] && info "  rootfs.img: $ROOTFS_IMG"
[ -n "$SD_MOUNT" ] && info "  SD 卡挂载点: $SD_MOUNT"
info "====================================="

#=====================#
#  Step 1: 构建 Xvisor
#=====================#

info "[Step 1] 构建 Xvisor..."

clean_build

info "配置: generic-v8-defconfig"
make ARCH=arm generic-v8-defconfig VERBOSE=${VERBOSE_INFO}

info "编译 Xvisor..."
make VERBOSE=${VERBOSE_INFO}

info "生成 uvmm.bin..."
mkimage -A arm64 -O linux -T kernel -C none \
    -a 0x00080000 -e 0x00080000 \
    -n "Xvisor RPi4" \
    -d build/vmm.bin build/uvmm.bin

info "生成 DTB..."
# DTB 由 make 自动编译，检查是否生成
DTB_FILE="${BUILD_DIR}/${DTB_DIR}/broadcom/bcm2838-rpi-4-b.dtb"
if [ ! -f "$DTB_FILE" ]; then
    warn "DTB 文件未自动生成，尝试手动编译..."
    dtc -q -I dts -O dtb -o "$DTB_FILE" "${XVISOR_DIR}/${DTB_DIR}/broadcom/bcm2838-rpi-4-b.dts" 2>/dev/null || \
    dtc -q -I dts -O dtb -o "$DTB_FILE" "${XVISOR_DIR}/${DTB_DIR}/broadcom/bcm2838.dtsi" 2>/dev/null || \
    warn "DTB 编译失败，可能需要手动处理"
fi

#=====================#
#  Step 2: 构建 Basic Firmware
#=====================#

info "[Step 2] 构建 Basic Firmware..."
make -C ${TEST_DIR}/basic VERBOSE=${VERBOSE_INFO}

#=====================#
#  Step 3: 构建 Guest Linux (可选)
#=====================#

LINUX_IMAGE=""
LINUX_DTB=""

if [ $BUILD_LINUX -eq 1 ] && [ -n "$LINUX_DIR" ]; then
    info "[Step 3] 构建 Guest Linux..."

    LINUX_BUILD_DIR="${BUILD_DIR}/linux_build"
    mkdir -p "$LINUX_BUILD_DIR"

    # 配置 Linux
    info "配置 Linux..."
    LINUX_DEFCONFIG="tmp-virt-v8_defconfig"
    cp "${LINUX_DIR}/arch/arm64/configs/defconfig" \
       "${LINUX_DIR}/arch/arm64/configs/${LINUX_DEFCONFIG}" 2>/dev/null || true

    if [ -f "${XVISOR_DIR}/${TEST_DIR}/linux/linux_extra.config" ]; then
        "${XVISOR_DIR}/tests/common/scripts/update-linux-defconfig.sh" \
            -p "${LINUX_DIR}/arch/arm64/configs/${LINUX_DEFCONFIG}" \
            -f "${XVISOR_DIR}/${TEST_DIR}/linux/linux_extra.config" 2>/dev/null || \
            warn "update-linux-defconfig.sh 执行失败，使用默认 defconfig"
    fi

    make -C "$LINUX_DIR" O="$LINUX_BUILD_DIR" ARCH=arm64 ${LINUX_DEFCONFIG} VERBOSE=${VERBOSE_INFO}

    # 编译 Linux
    info "编译 Linux..."
    make -C "$LINUX_DIR" O="$LINUX_BUILD_DIR" ARCH=arm64 Image dtbs VERBOSE=${VERBOSE_INFO}

    LINUX_IMAGE="${LINUX_BUILD_DIR}/arch/arm64/boot/Image"
    LINUX_DTB="${LINUX_BUILD_DIR}/arch/arm64/boot/dts/broadcom/bcm2711-rpi-4-b.dtb"

    if [ ! -f "$LINUX_IMAGE" ]; then
        error "Linux Image 编译失败: $LINUX_IMAGE"
        exit 1
    fi
    info "Linux Image: $LINUX_IMAGE"
else
    info "[Step 3] 跳过 Guest Linux 构建"
fi

#=====================#
#  Step 4: 创建 Disk Image (可选)
#=====================#

if [ $BUILD_DISK -eq 1 ]; then
    info "[Step 4] 创建 Disk Image..."

    # 清理旧的 disk 目录
    rm -rf "$DISK_DIR"
    mkdir -p "${DISK_DIR}/tmp"
    mkdir -p "${DISK_DIR}/system"

    # 复制 banner 和 logo
    cp -f "${XVISOR_DIR}/docs/banner/roman.txt" "${DISK_DIR}/system/banner.txt" 2>/dev/null || true
    cp -f "${XVISOR_DIR}/docs/logo/xvisor_logo_name.ppm" "${DISK_DIR}/system/logo.ppm" 2>/dev/null || true

    # 创建 guest 目录
    mkdir -p "${DISK_DIR}/images/arm64/virt-v8"

    # 编译 guest DTB
    info "编译 guest DTB..."
    dtc -q -I dts -O dtb \
        -o "${DISK_DIR}/images/arm64/virt-v8-guest.dtb" \
        "${XVISOR_DIR}/${TEST_DIR}/virt-v8-guest.dts"

    # 复制 firmware
    cp -f "${BUILD_DIR}/${TEST_DIR}/basic/firmware.bin" \
          "${DISK_DIR}/images/arm64/virt-v8/firmware.bin"

    # 复制 nor_flash.list 和 cmdlist
    cp -f "${XVISOR_DIR}/${TEST_DIR}/linux/nor_flash.list" \
          "${DISK_DIR}/images/arm64/virt-v8/nor_flash.list"
    cp -f "${XVISOR_DIR}/${TEST_DIR}/linux/cmdlist" \
          "${DISK_DIR}/images/arm64/virt-v8/cmdlist" 2>/dev/null || true

    # 复制 xscript
    cp -f "${XVISOR_DIR}/${TEST_DIR}/xscript/one_novgic_guest_virt-v8.xscript" \
          "${DISK_DIR}/boot.xscript"

    # 复制 Linux Image 和 DTB (如果有)
    if [ -n "$LINUX_IMAGE" ] && [ -f "$LINUX_IMAGE" ]; then
        cp -f "$LINUX_IMAGE" "${DISK_DIR}/images/arm64/virt-v8/Image"
        if [ -n "$LINUX_DTB" ] && [ -f "$LINUX_DTB" ]; then
            cp -f "$LINUX_DTB" "${DISK_DIR}/images/arm64/virt-v8/virt-v8.dtb"
        fi
    fi

    # 复制 rootfs (如果有)
    if [ -n "$ROOTFS_IMG" ] && [ -f "$ROOTFS_IMG" ]; then
        cp -f "$ROOTFS_IMG" "${DISK_DIR}/images/arm64/virt-v8/rootfs.img"
    fi

    # 生成 disk image
    info "生成 disk.img (32MB)..."
    genext2fs -B 1024 -b 32768 -d "$DISK_DIR" "${BUILD_DIR}/disk.img"

    # 生成 udisk.img
    info "生成 udisk.img..."
    mkimage -A arm64 -O linux -T ramdisk \
        -a 0x00000000 \
        -n "Xvisor Ramdisk" \
        -d "${BUILD_DIR}/disk.img" "${BUILD_DIR}/udisk.img"

    info "Disk Image 创建完成"
else
    info "[Step 4] 跳过 Disk Image 创建"
fi

#=====================#
#  Step 5: 生成 boot.scr (可选)
#=====================#

info "[Step 5] 生成 boot.scr..."

BOOT_CMD="${BUILD_DIR}/boot.cmd"
cat > "$BOOT_CMD" << 'EOF'
mmc dev 0:0
ext4load mmc 0:2 0x200000 uvmm.bin
ext4load mmc 0:2 0x800000 bcm2838-rpi-4-b.dtb
ext4load mmc 0:2 0x2000000 udisk.img
bootm 0x200000 0x2000000 0x800000
EOF

mkimage -C none -A arm64 -T script \
    -d "$BOOT_CMD" "${BUILD_DIR}/boot.scr" 2>/dev/null && \
    info "boot.scr 生成完成" || \
    warn "boot.scr 生成失败 (非致命)"

#=====================#
#  Step 6: 复制到 SD 卡 (可选)
#=====================#

if [ -n "$SD_MOUNT" ]; then
    if [ ! -d "$SD_MOUNT" ]; then
        error "SD 卡挂载点不存在: $SD_MOUNT"
    else
        info "[Step 6] 复制文件到 SD 卡: $SD_MOUNT"
        cp -f "${BUILD_DIR}/uvmm.bin" "$SD_MOUNT/" && info "  uvmm.bin"
        cp -f "$DTB_FILE" "$SD_MOUNT/" 2>/dev/null && info "  bcm2838-rpi-4-b.dtb"
        if [ -f "${BUILD_DIR}/udisk.img" ]; then
            cp -f "${BUILD_DIR}/udisk.img" "$SD_MOUNT/" && info "  udisk.img"
        fi
        if [ -f "${BUILD_DIR}/boot.scr" ]; then
            cp -f "${BUILD_DIR}/boot.scr" "$SD_MOUNT/" && info "  boot.scr"
        fi
        info "文件复制完成"
    fi
else
    info "[Step 6] 跳过 SD 卡复制 (使用 --sd-mount 指定挂载点)"
fi

#=====================#
#  构建完成
#=====================#

echo ""
info "====================================="
info "  Raspberry Pi 4 构建完成!"
info "====================================="
info "  产物目录: ${BUILD_DIR}/"
info "    uvmm.bin       - U-Boot 兼容的 Xvisor 内核"
info "    bcm2838-rpi-4-b.dtb - 设备树"
[ $BUILD_DISK -eq 1 ] && info "    udisk.img      - U-Boot 兼容的 ramdisk"
[ $BUILD_DISK -eq 1 ] && info "    disk.img       - 原始 disk image"
info "    boot.scr       - U-Boot 自动启动脚本"
info ""
info "  SD 卡部署步骤:"
info "    1. 将文件复制到 SD 卡 data 分区"
info "    2. 在 U-Boot 中执行:"
info "       mmc dev 0:0"
info "       ext4load mmc 0:2 0x200000 uvmm.bin"
info "       ext4load mmc 0:2 0x800000 bcm2838-rpi-4-b.dtb"
info "       ext4load mmc 0:2 0x2000000 udisk.img"
info "       bootm 0x200000 0x2000000 0x800000"
info "    或使用自动生成的 boot.scr 实现自动启动"
info ""
info "  Xvisor 交互:"
info "    XVisor# guest kick guest0"
info "    XVisor# vserial bind guest0/uart0"
info "    [guest0/uart0] basic# autoexec"
info "====================================="
