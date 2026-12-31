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
 * @file vminfo.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件读取客户机/虚拟机信息（Guest/VM Info）页的寄存器访问器
 *
 * @details 本文件是 "basic" 裸机测试镜像在**客户机侧**的访问器集合，它没有
 *          注册任何设备，也不含读写回调或设备描述符；对端是 hypervisor 里的
 *          vminfo 模拟器（`emulators/sys/vminfo.c`，设备树 compatible 为
 *          "vminfo-0.1"，`type` 为 "sys"）。该模拟器向客户机呈现一块只读
 *          信息页，本文件用 `arch_readl()` 按 4 字节寄存器逐个读取：
 *          魔术字、厂商标识、接口版本、VCPU 数量、启动延时、时钟源频率、
 *          时钟芯片频率以及最多 4 段（bank 0~3）客户机 RAM 的基址与大小，
 *          其中 64 位量由相邻的高 32 位（MS）与低 32 位（LS）寄存器拼接而成。
 *          信息页对客户机只读——模拟器侧的写回调对任何偏移都返回
 *          VMM_ERR_NOTSUPP，所以本文件不提供任何写入口。
 *          形参 `base` 是信息页寄存器窗口在客户机地址空间中的基址，由各板级
 *          头文件的常量给出（arm32 virt-v7/arm64 virt-v8 为 0x09001000，
 *          vexpress-a15 为 0x40000000，riscv virt32/virt64 为 0x10001000），
 *          必须与设备树中 vminfo 节点的 `reg` 一致。
 * @note 下文偏移常量与模拟器 `vminfo_emulator_read()` 的 `case` 标签一一对应；
 *       模拟器另把 0x14 与 0x28~0x3c 作为保留寄存器可读，本文件未为其定义
 *       偏移，也没有访问入口。两侧任一侧改动偏移都会读到错误字段。
 */

#include <arch_io.h>
#include <sys/vminfo.h>

/** @name 信息页标识与控制字段偏移（相对 `base`，每项都是 4 字节寄存器）
 *  @{ */
#define VMINFO_MAGIC_OFFSET               0x00 /**< 魔术字，模拟器固定返回 0xa4a297a6（注释记作 "virt"），用于识别信息页 */
#define VMINFO_VENDOR_OFFSET              0x04 /**< 厂商标识，模拟器固定返回 0x52535658，小端按字节读作 "XVSR" */
#define VMINFO_VERSION_OFFSET             0x08 /**< 信息页接口版本，取自设备树匹配项的 data（"vminfo-0.1" 对应 1） */
#define VMINFO_VCPU_COUNT_OFFSET          0x0c /**< 客户机 VCPU 数量，模拟器在 probe 时快照 `guest->vcpu_count` */
#define VMINFO_BOOT_DELAY_OFFSET          0x10 /**< 自动启动倒计时长（单位：秒），0xffffffff 表示禁用 autoboot */
#define VMINFO_CLOCKSOURCE_FREQ_MS_OFFSET 0x18 /**< 时钟源频率高 32 位，模拟器侧恒返回 0 */
#define VMINFO_CLOCKSOURCE_FREQ_LS_OFFSET 0x1c /**< 时钟源频率低 32 位，取自宿主 `vmm_timer_clocksource_frequency()` */
#define VMINFO_CLOCKCHIP_FREQ_MS_OFFSET   0x20 /**< 时钟芯片频率高 32 位，模拟器侧恒返回 0 */
#define VMINFO_CLOCKCHIP_FREQ_LS_OFFSET   0x24 /**< 时钟芯片频率低 32 位，取自宿主 `vmm_timer_clock_chip_frequency()` */
/**@}*/

/** @name RAM 段寄存器布局偏移（bank 0 起始地址 + 段内子偏移）
 *  @{ */
#define VMINFO_RAM0_OFFSET                0x40 /**< RAM bank 0 的首寄存器偏移，每段占 0x10 字节，故 bank N 起始为 0x40+N*0x10 */

#define VMINFO_RAMx_BASE_MS_OFFSET        0x00 /**< 段内子偏移：本段 RAM 基址的高 32 位 */
#define VMINFO_RAMx_BASE_LS_OFFSET        0x04 /**< 段内子偏移：本段 RAM 基址的低 32 位 */
#define VMINFO_RAMx_SIZE_MS_OFFSET        0x08 /**< 段内子偏移：本段 RAM 大小的高 32 位 */
#define VMINFO_RAMx_SIZE_LS_OFFSET        0x0c /**< 段内子偏移：本段 RAM 大小的低 32 位 */
/**@}*/

/** @name 按 bank 编号计算 RAM 段寄存器绝对偏移
 *  @{ */
#define VMINFO_RAM_BASE_MS_OFFSET(bank)   (VMINFO_RAM0_OFFSET + (bank) * 0x10 + VMINFO_RAMx_BASE_MS_OFFSET) /**< 第 bank 段 RAM 基址高 32 位的绝对偏移 */
#define VMINFO_RAM_BASE_LS_OFFSET(bank)   (VMINFO_RAM0_OFFSET + (bank) * 0x10 + VMINFO_RAMx_BASE_LS_OFFSET) /**< 第 bank 段 RAM 基址低 32 位的绝对偏移 */
#define VMINFO_RAM_SIZE_MS_OFFSET(bank)   (VMINFO_RAM0_OFFSET + (bank) * 0x10 + VMINFO_RAMx_SIZE_MS_OFFSET) /**< 第 bank 段 RAM 大小高 32 位的绝对偏移 */
#define VMINFO_RAM_SIZE_LS_OFFSET(bank)   (VMINFO_RAM0_OFFSET + (bank) * 0x10 + VMINFO_RAMx_SIZE_LS_OFFSET) /**< 第 bank 段 RAM 大小低 32 位的绝对偏移 */
/**@}*/

/**
 * @brief 读取信息页的魔术字
 *
 * @details 对 `base` + 0x00 做一次 32 位 MMIO 读。模拟器侧返回常量
 *          0xa4a297a6，用来确认映射到该地址的设备确实是 vminfo 信息页；
 *          该值与接口版本无关，版本需另用 `vminfo_version()` 获取。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位魔术字
 * @note 本仓库的 basic 测试镜像（含各板级 `arch_board.c`）目前没有调用者，
 *       该访问器仅作为驱动 API 提供。属代码现状，本批仅登记不改。
 */
uint32_t vminfo_magic(virtual_addr_t base)
{
    return arch_readl((void *)(base + VMINFO_MAGIC_OFFSET));
}

/**
 * @brief 读取信息页的厂商标识
 *
 * @details 对 `base` + 0x04 做一次 32 位 MMIO 读。模拟器侧返回常量
 *          0x52535658，其字节序（小端）依次为 'X'、'V'、'S'、'R'，
 *          即厂商标识 "XVSR"。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位厂商标识
 * @note 本仓库的 basic 测试镜像目前没有调用者。属代码现状，本批仅登记不改。
 */
uint32_t vminfo_vendor(virtual_addr_t base)
{
    return arch_readl((void *)(base + VMINFO_VENDOR_OFFSET));
}

/**
 * @brief 读取信息页的接口版本号
 *
 * @details 对 `base` + 0x08 做一次 32 位 MMIO 读。该值由模拟器在 probe 时
 *          取自设备树匹配项的 `data`（compatible "vminfo-0.1" 对应 1），
 *          之后不再变化，因此可用于判断信息页布局是否与驱动假设一致。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 读到的 32 位接口版本号
 * @note 本仓库的 basic 测试镜像目前没有调用者；驱动本身也不校验版本号，
 *       只按固定偏移访问。属代码现状，本批仅登记不改。
 */
uint32_t vminfo_version(virtual_addr_t base)
{
    return arch_readl((void *)(base + VMINFO_VERSION_OFFSET));
}

/**
 * @brief 读取客户机的 VCPU 数量
 *
 * @details 对 `base` + 0x0c 做一次 32 位 MMIO 读。模拟器在 probe 阶段把
 *          `guest->vcpu_count` 写入该字段，此后不再更新，故读到的是设备
 *          创建时刻的 VCPU 数；板级代码用它作为遍历创建 `/cpus/cpu@N`
 *          节点的循环上界。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 客户机 VCPU 数量
 */
uint32_t vminfo_vcpu_count(virtual_addr_t base)
{
    return arch_readl((void *)(base + VMINFO_VCPU_COUNT_OFFSET));
}

/**
 * @brief 读取自动启动（autoboot）倒计时时长
 *
 * @details 对 `base` + 0x10 做一次 32 位 MMIO 读。模拟器在 probe 时读取
 *          设备树节点的 `boot_delay` 属性，属性缺失时写入 0xffffffff。
 *          `basic_main()` 把该值当作「剩余秒数」逐秒递减并打印提示：
 *          期间按键则中止倒计时进入命令行，递减到 0 则执行 `autoexec`；
 *          读到 0xffffffff 时视为禁用 autoboot，不进入倒计时。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 倒计时长（秒）；0xffffffff 表示禁用 autoboot
 */
uint32_t vminfo_boot_delay(virtual_addr_t base)
{
    return arch_readl((void *)(base + VMINFO_BOOT_DELAY_OFFSET));
}

/**
 * @brief 读取客户机时钟源（clocksource）频率
 *
 * @details 先读 `base` + 0x18 取高 32 位，再读 `base` + 0x1c 取低 32 位，
 *          以「高 32 位左移 32 后与低 32 位按位或」拼成 64 位返回值。
 *          模拟器侧的高 32 位寄存器恒返回 0，低 32 位是宿主机
 *          `vmm_timer_clocksource_frequency()` 的结果，故实际有效频率上限
 *          为 32 位；RISC-V 板级代码把返回值截断成 `uint32_t` 后写入
 *          设备树的 `timebase-frequency`。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 拼合后的时钟源频率（单位：Hz），频率值不超过 32 位时高 32 位恒 0
 * @note 两次 `arch_readl()` 之间没有原子性保证；由于模拟器侧高 32 位恒为 0、
 *       低 32 位在每次读取时现场取值，拼合结果不会出现「跨新旧值」的问题，
 *       代价是超过 32 位的频率无法表达。二者均属代码现状，本批仅登记不改。
 */
uint64_t vminfo_clocksource_freq(virtual_addr_t base)
{
    uint32_t ms, ls;

    ms = arch_readl((void *)(base + VMINFO_CLOCKSOURCE_FREQ_MS_OFFSET));
    ls = arch_readl((void *)(base + VMINFO_CLOCKSOURCE_FREQ_LS_OFFSET));

    return (((uint64_t)ms << 32) | ((uint64_t)ls));
}

/**
 * @brief 读取客户机时钟芯片（clock chip）频率
 *
 * @details 先读 `base` + 0x20 取高 32 位，再读 `base` + 0x24 取低 32 位，
 *          拼法与 `vminfo_clocksource_freq()` 相同。模拟器侧高 32 位恒返回 0，
 *          低 32 位是宿主机 `vmm_timer_clock_chip_frequency()` 的结果，即
 *          周期性事件（clock event）源的计数频率，单位 Hz。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @return 拼合后的时钟芯片频率（单位：Hz）
 * @note 本仓库的 basic 测试镜像目前没有调用者——各板级只使用
 *       `vminfo_clocksource_freq()` 作为时间基准。属代码现状，本批仅登记不改。
 */
uint64_t vminfo_clock_chip_freq(virtual_addr_t base)
{
    uint32_t ms, ls;

    ms = arch_readl((void *)(base + VMINFO_CLOCKCHIP_FREQ_MS_OFFSET));
    ls = arch_readl((void *)(base + VMINFO_CLOCKCHIP_FREQ_LS_OFFSET));

    return (((uint64_t)ms << 32) | ((uint64_t)ls));
}

/**
 * @brief 读取指定 RAM 段（bank）在客户机物理地址空间中的基址
 *
 * @details 先用 `VMINFO_RAM_BASE_MS_OFFSET(bank)` 与
 *          `VMINFO_RAM_BASE_LS_OFFSET(bank)` 算出该段的两个寄存器偏移
 *          （即 `0x40 + bank*0x10 + 0x00` 与 `+0x04`），依次读出高 32 位 `ms`
 *          和低 32 位 `ls`，再拼成 64 位结果并转成 `physical_addr_t`。
 *          `bank` 只支持 0~3，越界时不发起任何 MMIO 读、直接返回 0。
 *          信息页里各段的基址/大小由模拟器在客户机地址空间初始化事件
 *          （INIT）中按设备树 `ram0_base`~`ram3_base` 属性查找内存区域后
 *          填写，区域不存在时保持 `vmm_zalloc` 的初值 0。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @param[in] bank RAM 段编号，仅 0~3 有效（等于 4 或更大时返回 0）
 * @return 该段 RAM 的客户机物理基址；`bank` 越界或模拟器未填写时为 0
 * @note 返回值 0 同时可能表示「段不存在」和「基址确实为 0」，驱动无法区分；
 *       现有调用者只有各板级的 `arch_board_ram_start()`，且一律传 bank 0。
 *       属代码现状，本批仅登记不改。
 */
physical_addr_t vminfo_ram_base(virtual_addr_t base, uint32_t bank)
{
    uint32_t ms, ls;

    if (4 <= bank) {
        return 0;
    }

    ms = arch_readl((void *)(base + VMINFO_RAM_BASE_MS_OFFSET(bank)));
    ls = arch_readl((void *)(base + VMINFO_RAM_BASE_LS_OFFSET(bank)));

    return (physical_addr_t)(((uint64_t)ms << 32) | ((uint64_t)ls));
}

/**
 * @brief 读取指定 RAM 段（bank）的容量
 *
 * @details 用 `VMINFO_RAM_SIZE_MS_OFFSET(bank)` 与
 *          `VMINFO_RAM_SIZE_LS_OFFSET(bank)` 算出该段两个寄存器偏移
 *          （即 `0x40 + bank*0x10 + 0x08` 与 `+0x0c`），依次读高 32 位和低
 *          32 位后拼成 64 位结果并转成 `physical_size_t`。`bank` 只支持
 *          0~3，越界时不发起 MMIO 读、直接返回 0。
 *          模拟器填写该字段时用的是「区域末尾 - 段基址」
 *          （`VMM_REGION_GPHYS_END(reg) - paddr`），因此它是从设备树给定的
 *          `ramN_base` 起算到内存区域结束的可用量，而不是整个内存区域的大小。
 * @param[in] base vminfo 信息页寄存器窗口在客户机地址空间中的基址
 * @param[in] bank RAM 段编号，仅 0~3 有效（等于 4 或更大时返回 0）
 * @return 该段 RAM 的容量（单位：字节）；`bank` 越界或模拟器未填写时为 0
 * @note 与 `vminfo_ram_base()` 同样是两次非原子的 32 位读；现有调用者只有
 *       各板级的 `arch_board_ram_size()`，且一律传 bank 0。属代码现状，
 *       本批仅登记不改。
 */
physical_size_t vminfo_ram_size(virtual_addr_t base, uint32_t bank)
{
    uint32_t ms, ls;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (4 <= bank) {
        return 0;
    }

    ms = arch_readl((void *)(base + VMINFO_RAM_SIZE_MS_OFFSET(bank)));
    ls = arch_readl((void *)(base + VMINFO_RAM_SIZE_LS_OFFSET(bank)));

    return (physical_size_t)(((uint64_t)ms << 32) | ((uint64_t)ls));
}
