/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file simple_frame_buffer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件读取简易帧缓冲（SimpleFB）描述寄存器的访问器
 *
 * @details 本文件是 "basic" 裸机测试镜像在**客户机侧**的访问器集合，它不注册
 *          设备，也不含读写回调或设备描述符；对端是 hypervisor 里的简易帧缓冲
 *          模拟器（`emulators/display/simple_frame_buffer.c`，设备树
 *          compatible 为 "simple_frame_buffer-0.1"，`type` 为 "display"）。
 *          模拟器向客户机呈现一段只读的帧缓冲描述寄存器：魔术字、厂商标识、
 *          接口版本、显示模式名（0x10~0x4c 共 16 个寄存器，每个寄存器只输出
 *          一个字节）、宽度、高度、行跨度以及帧缓冲基址的高/低 32 位；
 *          模拟器侧的写回调对任何偏移都返回 VMM_ERR_NOTSUPP，因此本文件只用
 *          `arch_readl()` 做 32 位读，64 位量由相邻两个寄存器拼接而成。
 *          形参 `base` 是寄存器窗口在客户机地址空间中的基址，由板级头文件的
 *          常量给出（arm64 virt-v8 为 0x09002000，riscv virt32/virt64 为
 *          0x10002000），须与设备树中该节点的 `reg` 一致。
 *          实际被使用的只有 `simple_frame_buffer_fdt_fixup()`：它在引导期把
 *          读到的模式名与几何参数写入设备树里 compatible 为
 *          "simple-framebuffer" 的节点，供客户机 Linux 的 simple-framebuffer
 *          驱动直接使用。
 * @note 模拟器 probe 读取设备树 `stride` 属性时把值误写进了 `height` 字段
 *       （已在模拟器侧 `simple_frame_buffer_emulator_probe()` 的 `@note` 登记），
 *       因此显式提供 `stride` 的配置探测必然失败；对客户机而言，能读到的 0x54
 *       是高度、0x58 是按「宽度×每像素字节数」算出的行跨度。属代码现状，
 *       本批仅登记不改。
 */

#include <arch_io.h>
#include <display/simple_frame_buffer.h>
#include <libfdt/fdt_support.h>

/** @name 帧缓冲描述寄存器偏移（相对 `base`，每项都是 4 字节寄存器；模拟器侧的 0x0c 保留寄存器本文件未定义偏移）
 *  @{ */
#define SIMPLE_FRAME_BUFFER_MAGIC_OFFSET      0x00 /**< 魔术字，模拟器固定返回 0xa4a297a6（注释记作 "virt"） */
#define SIMPLE_FRAME_BUFFER_VENDOR_OFFSET     0x04 /**< 厂商标识，模拟器固定返回 0x52535658，小端按字节读作 "XVSR" */
#define SIMPLE_FRAME_BUFFER_VERSION_OFFSET    0x08 /**< 接口版本，取自设备树匹配项的 data（"simple_frame_buffer-0.1" 对应 1） */
#define SIMPLE_FRAME_BUFFER_MODE_OFFSET       0x10 /**< 显示模式名首寄存器；0x10~0x4c 共 16 个寄存器，每个的低 8 位是一个字符 */
#define SIMPLE_FRAME_BUFFER_WIDTH_OFFSET      0x50 /**< 帧缓冲宽度（像素） */
#define SIMPLE_FRAME_BUFFER_HEIGHT_OFFSET     0x54 /**< 帧缓冲高度（像素） */
#define SIMPLE_FRAME_BUFFER_STRIDE_OFFSET     0x58 /**< 帧缓冲行跨度（字节） */
#define SIMPLE_FRAME_BUFFER_FB_BASE_MS_OFFSET 0x5c /**< 帧缓冲在客户机物理地址空间中的基址高 32 位 */
#define SIMPLE_FRAME_BUFFER_FB_BASE_LS_OFFSET 0x60 /**< 帧缓冲在客户机物理地址空间中的基址低 32 位 */
/**@}*/

/**
 * @brief 读取帧缓冲描述区的魔术字
 *
 * @details 对 `base` + 0x00 做一次 32 位 MMIO 读。模拟器返回常量 0xa4a297a6，
 *          与 vminfo 信息页用的是同一个值，只能用于确认设备存在，不区分
 *          具体设备类型；接口版本需另用 `simple_frame_buffer_version()` 获取。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位魔术字
 * @note 本仓库的 basic 测试镜像目前没有调用者。属代码现状，本批仅登记不改。
 */
uint32_t simple_frame_buffer_magic(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_MAGIC_OFFSET));
}

/**
 * @brief 读取帧缓冲描述区的厂商标识
 *
 * @details 对 `base` + 0x04 做一次 32 位 MMIO 读。模拟器返回常量 0x52535658，
 *          其字节（小端序）依次为 'X'、'V'、'S'、'R'，即标识 "XVSR"。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位厂商标识
 * @note 本仓库的 basic 测试镜像目前没有调用者。属代码现状，本批仅登记不改。
 */
uint32_t simple_frame_buffer_vendor(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_VENDOR_OFFSET));
}

/**
 * @brief 读取帧缓冲描述区的接口版本号
 *
 * @details 对 `base` + 0x08 做一次 32 位 MMIO 读。该值由模拟器在 probe 时取自
 *          设备树匹配项的 `data`（compatible "simple_frame_buffer-0.1" 对应 1），
 *          之后不再变化。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位接口版本号
 * @note 本仓库的 basic 测试镜像目前没有调用者；本驱动也不校验版本，只按固定
 *       偏移访问。属代码现状，本批仅登记不改。
 */
uint32_t simple_frame_buffer_version(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_VERSION_OFFSET));
}

/**
 * @brief 逐寄存器读出显示模式名
 *
 * @details 模式名在模拟器侧是 `char mode[16]`，对外呈现为 0x10~0x4c 的 16 个
 *          32 位寄存器，每个寄存器只有低 8 位是一个字符，其余位为 0。本函数
 *          先把 `mode_size` 截到最大 16，再从 `base + 0x10` 起以 `len * 0x4`
 *          为步长逐个 `arch_readl()`，取低字节写入 `mode[len]`；循环固定跑满
 *          `mode_size` 次，不会因读到名字里的结束符而提前停止（模拟器对短名字
 *          后面的字节补 0）。最后把 `mode[mode_size - 1]` 强制写成 NUL 终止符，
 *          也就是说缓冲区最后一格不会保留刚读到的字符，可容纳的有效字符数是
 *          `mode_size - 1`。
 * @param[in]  base      帧缓冲寄存器窗口在客户机地址空间中的基址
 * @param[out] mode      存放模式名的缓冲区，容量至少 `mode_size` 字节；为空时
 *                       不做任何 MMIO 读
 * @param[in]  mode_size `mode` 的容量（字节），大于 16 时按 16 处理；为 0 时
 *                       不做任何 MMIO 读
 * @return 实际读取的寄存器个数（等于截断后的 `mode_size`）；`mode` 为空或
 *         `mode_size` 为 0 时返回 0
 * @note 返回值不是字符串长度，而是「按容量取的字节数」：模式名短于
 *       `mode_size - 1` 时调用方仍需自行取有效长度。
 *       `simple_frame_buffer_fdt_fixup()` 直接把本返回值当属性长度写入设备树，
 *       因此 "format" 属性固定为 16 字节、尾部含补 0。属代码现状，
 *       本批仅登记不改。
 */
uint32_t simple_frame_buffer_mode(virtual_addr_t base, char *mode, uint32_t mode_size)
{
    uint32_t       len;
    virtual_addr_t mbase = base + SIMPLE_FRAME_BUFFER_MODE_OFFSET;

    if (!mode || !mode_size) {
        return 0;
    }

    if (mode_size > 16) {
        mode_size = 16;
    }

    len = 0;

    while (len < mode_size) {
        mode[len] = arch_readl((void *)(mbase + len * 0x4)) & 0xff;
        len++;
    }

    mode[mode_size - 1] = '\0';

    return len;
}

/**
 * @brief 读取帧缓冲宽度（像素）
 *
 * @details 对 `base` + 0x50 做一次 32 位 MMIO 读。模拟器侧的值来自设备树
 *          `width` 属性（缺省 1600），或在匹配宿主机 fbdev 时取其虚拟分辨率
 *          横向像素数；对客户机只读。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 帧缓冲宽度（像素）
 */
uint32_t simple_frame_buffer_width(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_WIDTH_OFFSET));
}

/**
 * @brief 读取帧缓冲高度（像素）
 *
 * @details 对 `base` + 0x54 做一次 32 位 MMIO 读。模拟器侧的值来自设备树
 *          `height` 属性（缺省 900），或在匹配宿主机 fbdev 时取其虚拟分辨率
 *          纵向像素数；对客户机只读。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 帧缓冲高度（像素）
 * @note 模拟器 probe 读设备树 `stride` 属性时把取到的值写进了 `height` 字段，
 *       不过那条分支随后会因 `stride` 仍为 0 而使探测失败、设备根本不会创建，
 *       所以成功注册的设备上本函数读到的仍是真正的高度。属代码现状，
 *       本批仅登记不改。
 */
uint32_t simple_frame_buffer_height(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_HEIGHT_OFFSET));
}

/**
 * @brief 读取帧缓冲行跨度（字节）
 *
 * @details 对 `base` + 0x58 做一次 32 位 MMIO 读，即相邻两行起点之间的字节数，
 *          客户机用它和宽度、位深一起定位某个像素的偏移。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 帧缓冲行跨度（字节）
 * @note 由于模拟器把设备树 `stride` 属性的值误写进 `height`（见文件头 `@note`），
 *       能成功注册的设备上该寄存器恒等于「宽度×每像素字节数」，即客户机读不到
 *       设备树里显式配置的跨距。属代码现状，本批仅登记不改。
 */
uint32_t simple_frame_buffer_stride(virtual_addr_t base)
{
    return arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_STRIDE_OFFSET));
}

/**
 * @brief 读取帧缓冲在客户机物理地址空间中的基址
 *
 * @details 先读 `base` + 0x5c 取高 32 位，再读 `base` + 0x60 取低 32 位，
 *          以「高 32 位左移 32 后与低 32 位按位或」拼成 64 位结果并转成
 *          `physical_addr_t`。模拟器只在客户机地址空间初始化事件（INIT）里
 *          按设备树 `base` 属性校验通过后填写这两个寄存器（并置
 *          `fb_base_avail` 为真），校验不通过时它们保持 `vmm_zalloc` 的初值 0。
 * @param[in] base 帧缓冲寄存器窗口在客户机地址空间中的基址
 * @return 帧缓冲的客户机物理基址；模拟器尚未解析成功时为 0
 * @note 两次 `arch_readl()` 之间没有原子性保证，且返回 0 无法区分「未解析」
 *       与「基址确实为 0」。本仓库的 basic 测试镜像目前没有调用者——
 *       `simple_frame_buffer_fdt_fixup()` 只修复格式与几何参数，不写显存 `reg`。
 *       属代码现状，本批仅登记不改。
 */
physical_addr_t simple_frame_buffer_fb_base(virtual_addr_t base)
{
    uint32_t ms = arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_FB_BASE_MS_OFFSET));
    uint32_t ls = arch_readl((void *)(base + SIMPLE_FRAME_BUFFER_FB_BASE_LS_OFFSET));

    return (physical_addr_t)(((uint64_t)ms << 32) | ((uint64_t)ls));
}

/**
 * @brief 用帧缓冲寄存器内容修补设备树中的 simple-framebuffer 节点
 *
 * @details 流程：先用 16 字节的栈缓冲区读出显示模式名（`simple_frame_buffer_mode()`
 *          返回的是按容量取的字节数，这里恒为 16），返回 0 时直接结束；随后读
 *          宽度、高度、行跨度，对设备树里所有 compatible 含 "simple-framebuffer"
 *          的节点写入四个属性：`format`（16 字节的原始模式名，尾部含补 0）、
 *          `width`、`height`、`stride`（后三者由 `do_fixup_by_compat_u32()`
 *          转成大端的一个 32 位单元）。四处调用都把 `create` 传为非 0，故属性
 *          原本不存在时会新建。魔术字、版本与帧缓冲基址不在修复范围内，节点的
 *          `reg` 等属性须由设备树模板预先给好。
 * @param[in]     base     帧缓冲寄存器窗口在客户机地址空间中的基址
 * @param[in,out] fdt_addr 待修补的设备树 blob，需具备可写余量
 * @note `if (!mode_len)` 的提前返回在当前调用方式下不会发生（传入的缓冲区
 *       固定 16 字节），只是防御性写法。
 * @note 传给 `format` 的长度是固定的 16 字节而非「模式名长度加 1」；因缓冲区
 *       末字节被强制写成结束符，属性仍是合法字符串，只是尾部带补 0。
 *       另外 `fdt_addr` 未判空即交给 fixup 例程，而 `do_fixup_by_compat()`
 *       对非 `FDT_ERR_NOTFOUND` 错误码无法终止循环的缺陷已在其自身注释里登记。
 *       以上均属代码现状，本批仅登记不改。
 */
void simple_frame_buffer_fdt_fixup(virtual_addr_t base, void *fdt_addr)
{
    char     mode[16];
    uint32_t width, height, stride, mode_len;

    mode_len = simple_frame_buffer_mode(base, mode, sizeof(mode));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!mode_len) {
        return;
    }

    width  = simple_frame_buffer_width(base);
    height = simple_frame_buffer_height(base);
    stride = simple_frame_buffer_stride(base);

    do_fixup_by_compat(fdt_addr, "simple-framebuffer", "format", mode, mode_len, 1);
    do_fixup_by_compat_u32(fdt_addr, "simple-framebuffer", "width", width, 1);
    do_fixup_by_compat_u32(fdt_addr, "simple-framebuffer", "height", height, 1);
    do_fixup_by_compat_u32(fdt_addr, "simple-framebuffer", "stride", stride, 1);
}
