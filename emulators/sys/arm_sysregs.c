/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file arm_sysregs.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Realview/Versatile/VExpress 系统寄存器模拟器。
 * @details 本源文件模拟 ARM 系统寄存器（sysctl）。
 *
 * The source has been largely adapted from QEMU 1.0.xx hw/misc/arm_sysctl.c
 *
 * Status and system control registers for ARM RealView/Versatile boards.
 *
 * Copyright (c) 2006-2007 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC               "ARM Sysregs Emulator"
#define MODULE_AUTHOR             "Anup Patel"
#define MODULE_LICENSE            "GPL"
#define MODULE_IPRIORITY          0
#define MODULE_INIT               arm_sysregs_emulator_init
#define MODULE_EXIT               arm_sysregs_emulator_exit

#define LOCK_VALUE                0x0000a05f /**< RESETCTL 写保护解锁 magic 值 */

/** @name 各平台 SYS_ID / PROC_ID 复位默认值
 * @{
 */
#define REALVIEW_SYSID_PBA8       0x01780500 /**< Realview PB-A8 的 SYS_ID */
#define REALVIEW_PROCID_PBA8      0x0e000000 /**< Realview PB-A8 的 PROC_ID */
#define REALVIEW_SYSID_EB11MP     0xc1400400 /**< Realview EB-MPCore 的 SYS_ID */
#define REALVIEW_PROCID_EB11MP    0x06000000 /**< Realview EB-MPCore 的 PROC_ID */
#define VEXPRESS_SYSID_CA9        0x1190f500 /**< VExpress A9 的 SYS_ID */
#define VEXPRESS_PROCID_CA9       0x0c000191 /**< VExpress A9 的 PROC_ID */
#define VEXPRESS_SYSID_CA15       0x1190f500 /**< VExpress A15 的 SYS_ID（与 A9 相同） */
#define VEXPRESS_PROCID_CA15      0x14000237 /**< VExpress A15 的 PROC_ID */
#define VERSATILEPB_SYSID_ARM926  0x41008004 /**< VersatilePB 的 SYS_ID */
#define VERSATILEPB_PROCID_ARM926 0x00000000 /**< VersatilePB 的 PROC_ID */
/** @} */

/* The PB926 actually uses a different format for
 * its SYS_ID register. Fortunately the bits which are
 * board type on later boards are distinct.
 */
/** @name SYS_ID 中高 12 位提取出的板型编号
 * @{
 */
#define BOARD_ID_PB926            0x0100 /**< PB926 板型 */
#define BOARD_ID_EB               0x0140 /**< EB-MPCore 板型 */
#define BOARD_ID_PBA8             0x0178 /**< PB-A8 板型 */
#define BOARD_ID_PBX              0x0182 /**< PBX 板型 */
#define BOARD_ID_VEXPRESS         0x0190 /**< VExpress 板型 */
/** @} */

/**
 * @brief ARM 系统寄存器模拟器状态
 */
struct arm_sysregs {
    struct vmm_guest *guest;        /**< 所属客户机 */
    vmm_rwlock_t      lock;         /**< 状态读写锁 */
    uint64_t          ref_100hz;    /**< 100Hz 计时计数器复位时刻 */
    uint64_t          ref_24mhz;    /**< 24MHz 计时计数器复位时刻 */
    uint32_t          mux_in_irq[2]; /**< 输入 CLCD 复用中断号（0:写保护 1:通用） */
    uint32_t          mux_out_irq;  /**< CLCD 复用输出中断号 */

    uint32_t  sys_id;               /**< SYS_ID 系统标识寄存器值 */
    uint32_t  leds;                 /**< LED 寄存器值 */
    uint32_t  lockval;              /**< LOCK 写保护寄存器值 */
    uint32_t  cfgdata1;             /**< CFGDATA1 通用配置数据寄存器值 */
    uint32_t  cfgdata2;             /**< CFGDATA2 通用配置数据寄存器值 */
    uint32_t  flags;                /**< FLAGS 软件标志寄存器值 */
    uint32_t  nvflags;              /**< NVFLAGS 非易失标志寄存器值 */
    uint32_t  resetlevel;           /**< RESETCTL 复位控制寄存器值 */
    uint32_t  proc_id;              /**< PROCID0 处理器标识寄存器值 */
    uint32_t  sys_mci;              /**< MCI 卡状态寄存器值 */
    uint32_t  sys_cfgdata;          /**< VExpress SYS_CFGDATA 寄存器值 */
    uint32_t  sys_cfgctrl;          /**< VExpress SYS_CFGCTRL 寄存器值 */
    uint32_t  sys_cfgstat;          /**< VExpress SYS_CFGSTAT 寄存器值 */
    uint32_t  sys_clcd;             /**< CLCD 显示复用/标识寄存器值 */
    uint32_t  mb_clock[6];          /**< 主板各振荡器频率（Hz） */
    uint32_t *db_clock;             /**< 子板各振荡器当前频率数组（Hz） */
    uint32_t  db_num_vsensors;      /**< 子板电压传感器数量 */
    uint32_t *db_voltage;           /**< 子板各电压传感器读数数组（uV） */
    uint32_t  db_num_clocks;        /**< 子板振荡器数量 */
    uint32_t *db_clock_reset;       /**< 子板振荡器复位默认值数组（Hz） */
};

/**
 * @brief 从 SYS_ID 中提取板型编号
 * @param s 系统寄存器状态指针
 * @return (sys_id >> 16) & 0xfff 得到的板型编号
 */
static int board_id(struct arm_sysregs *s)
{
    /* Extract the board ID field from the SYS_ID register value */
    return (s->sys_id >> 16) & 0xfff;
}

/**
 * @brief 读取系统寄存器
 * @param s 系统寄存器状态指针
 * @param offset 相对设备基址的字节偏移（按 4 字节对齐译码）
 * @param dst 输出参数，写入读出的寄存器值
 * @return 成功返回 VMM_OK；读取未知偏移，或在非 VExpress 板上读
 *         SYS_CFGDATA/SYS_CFGCTRL/SYS_CFGSTAT 时返回 VMM_ERR_FAIL
 * @details 100HZ/24MHz 计数器由复位时刻与当前时间戳之差换算得到；
 *          RESETCTL 在 VExpress 上保留恒读 0；PROCID1 恒读 0xff000000；
 *          未实现的寄存器多数恒读 0（RAZ）。
 */
static int arm_sysregs_reg_read(struct arm_sysregs *s, uint32_t offset, uint32_t *dst)
{
    int      rc = VMM_OK;
    uint64_t tdiff;

    vmm_read_lock(&s->lock);

    switch (offset & ~0x3) {
        case 0x00: /* ID */
            *dst = s->sys_id;
            break;

        case 0x04: /* SW */
            /* General purpose hardware switches.
            We don't have a useful way of exposing these to the user.  */
            *dst = 0;
            break;

        case 0x08: /* LED */
            *dst = s->leds;
            break;

        case 0x20: /* LOCK */
            *dst = s->lockval;
            break;

        case 0x0c: /* OSC0 */
        case 0x10: /* OSC1 */
        case 0x14: /* OSC2 */
        case 0x18: /* OSC3 */
        case 0x1c: /* OSC4 */
            *dst = 0;
            break;

        case 0x24: /* 100HZ */
            tdiff = vmm_timer_timestamp() - s->ref_100hz;
            *dst  = udiv64(tdiff, 10000000);
            break;

        case 0x28: /* CFGDATA1 */
            *dst = s->cfgdata1;
            break;

        case 0x2c: /* CFGDATA2 */
            *dst = s->cfgdata2;
            break;

        case 0x30: /* FLAGS */
            *dst = s->flags;
            break;

        case 0x38: /* NVFLAGS */
            *dst = s->nvflags;
            break;

        case 0x40: /* RESETCTL */
            if (board_id(s) == BOARD_ID_VEXPRESS) {
                /* reserved: RAZ/WI */
                *dst = 0;
            } else {
                *dst = s->resetlevel;
            }

            break;

        case 0x44: /* PCICTL */
            *dst = 1;
            break;

        case 0x48: /* MCI */
            *dst = s->sys_mci;
            break;

        case 0x4c: /* FLASH */
            *dst = 0;
            break;

        case 0x50: /* CLCD */
            *dst = s->sys_clcd;
            break;

        case 0x54: /* CLCDSER */
            *dst = 0;
            break;

        case 0x58: /* BOOTCS */
            *dst = 0;
            break;

        case 0x5c: /* 24MHz */
            tdiff = vmm_timer_timestamp() - s->ref_24mhz;
            /* Note: What we want is the below value
             * *dst = udiv64(tdiff * 24, 1000);
             * In integer arithmetic division by constant can be simplified
             * (a * 24) / 1000
             * = a * (24 / 1000)
             * = a * (3 / 125)
             * = a * (3 / 128) * (128 / 125)
             * = a * (3 / 128) + a * (3 / 128) * (3 / 125)
             * ~ a * (3 / 128) + a * (3 / 128) * (3 / 128)
             * ~ (a * 3) >> 7 + (a * 9) >> 14
             */
            tdiff = ((tdiff * 3) >> 7) + ((tdiff * 9) >> 14);
            *dst  = tdiff;
            break;

        case 0x60: /* MISC */
            *dst = 0;
            break;

        case 0x84: /* PROCID0 */
            *dst = s->proc_id;
            break;

        case 0x88: /* PROCID1 */
            *dst = 0xff000000;
            break;

        case 0x64: /* DMAPSR0 */
        case 0x68: /* DMAPSR1 */
        case 0x6c: /* DMAPSR2 */
        case 0x70: /* IOSEL */
        case 0x74: /* PLDCTL */
        case 0x80: /* BUSID */
        case 0x8c: /* OSCRESET0 */
        case 0x90: /* OSCRESET1 */
        case 0x94: /* OSCRESET2 */
        case 0x98: /* OSCRESET3 */
        case 0x9c: /* OSCRESET4 */
        case 0xc0: /* SYS_TEST_OSC0 */
        case 0xc4: /* SYS_TEST_OSC1 */
        case 0xc8: /* SYS_TEST_OSC2 */
        case 0xcc: /* SYS_TEST_OSC3 */
        case 0xd0: /* SYS_TEST_OSC4 */
            *dst = 0;
            break;

        case 0xa0: /* SYS_CFGDATA */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
            } else {
                *dst = s->sys_cfgdata;
            }

            break;

        case 0xa4: /* SYS_CFGCTRL */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
            } else {
                *dst = s->sys_cfgctrl;
            }

            break;

        case 0xa8: /* SYS_CFGSTAT */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
            } else {
                *dst = s->sys_cfgstat;
            }

            break;

        case 0xd8: /* PLDCTL1 */
            *dst = 0;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    vmm_read_unlock(&s->lock);

    return rc;
}

/** @name SYS_CFGCTRL 功能码定义
 * @{
 */
#define SYS_CFG_OSC      1  /**< 振荡器（时钟）读写 */
#define SYS_CFG_VOLT     2  /**< 电压传感器读数 */
#define SYS_CFG_AMP      3  /**< 放大器 */
#define SYS_CFG_TEMP     4  /**< 温度传感器 */
#define SYS_CFG_RESET    5  /**< 复位控制 */
#define SYS_CFG_SCC      6  /**< SCC 串行配置控制器 */
#define SYS_CFG_MUXFPGA  7  /**< 视频输出复用选择 */
#define SYS_CFG_SHUTDOWN 8  /**< 关机请求 */
#define SYS_CFG_REBOOT   9  /**< 重启请求 */
#define SYS_CFG_DVIMODE  11 /**< DVI 模式选择 */
#define SYS_CFG_POWER    12 /**< 电源控制 */
#define SYS_CFG_ENERGY   13 /**< 能量计量 */
/** @} */

/** @name SYS_CFGCTRL site 字段取值定义
 * @{
 */
#define SYS_CFG_SITE_MB  0  /**< 主板（motherboard） */
#define SYS_CFG_SITE_DB1 1  /**< 1 号子板（daughterboard 1） */
#define SYS_CFG_SITE_DB2 2  /**< 2 号子板（daughterboard 2） */
/** @} */

/**
 * @brief 处理 VExpress SYS_CFGCTRL 的读操作
 * @param s 系统寄存器状态指针
 * @param dcc SYS_CFGCTRL 的 DCC 字段（位 [29:26]）
 * @param function SYS_CFGCTRL 的 function 字段（位 [25:20]）
 * @param site SYS_CFGCTRL 的 site 字段（位 [17:16]）
 * @param position SYS_CFGCTRL 的 position 字段（位 [15:12]）
 * @param device SYS_CFGCTRL 的 device 字段（位 [11:0]）
 * @param val 输出参数，成功时写入读出的数据
 * @return 成功返回 TRUE；不支持的组合或功能未实现时打印提示并返回 FALSE
 * @details 仅支持 DCC 0、stack position 0、主板/1 号子板；
 *          VOLT 返回子板电压或主板 VIO 3.3V，OSC 返回主板/子板时钟频率。
 */
static bool vexpress_cfgctrl_read(
    struct arm_sysregs *s, uint32_t dcc, uint32_t function, uint32_t site, uint32_t position, uint32_t device, uint32_t *val)
{
    /* We don't support anything other than DCC 0, board stack position 0
     * or sites other than motherboard/daughterboard:
     */
    if (dcc != 0 || position != 0 || (site != SYS_CFG_SITE_MB && site != SYS_CFG_SITE_DB1)) {
        goto cfgctrl_unimp;
    }

    switch (function) {
        case SYS_CFG_VOLT:
            if (site == SYS_CFG_SITE_DB1 && device < s->db_num_vsensors) {
                *val = s->db_voltage[device];
                return TRUE;
            }

            if (site == SYS_CFG_SITE_MB && device == 0) {
                /* There is only one motherboard voltage sensor:
                 * VIO : 3.3V : bus voltage between mother and
                 * daughterboard
                 */
                *val = 3300000;
                return TRUE;
            }

            break;

        case SYS_CFG_OSC:
            if (site == SYS_CFG_SITE_MB && device < sizeof(s->mb_clock)) {
                /* motherboard clock */
                *val = s->mb_clock[device];
                return TRUE;
            }

            if (site == SYS_CFG_SITE_DB1 && device < s->db_num_clocks) {
                /* daughterboard clock */
                *val = s->db_clock[device];
                return TRUE;
            }

            break;

        default:
            break;
    };

cfgctrl_unimp:
    vmm_printf(
        "%s: Unimplemented SYS_CFGCTRL read of function "
        "0x%x DCC 0x%x site 0x%x position 0x%x device 0x%x\n",
        __func__, function, dcc, site, position, device);

    return FALSE;
}

/**
 * @brief 处理 VExpress SYS_CFGCTRL 的写操作
 * @param s 系统寄存器状态指针
 * @param dcc SYS_CFGCTRL 的 DCC 字段（位 [29:26]）
 * @param function SYS_CFGCTRL 的 function 字段（位 [25:20]）
 * @param site SYS_CFGCTRL 的 site 字段（位 [17:16]）
 * @param position SYS_CFGCTRL 的 position 字段（位 [15:12]）
 * @param device SYS_CFGCTRL 的 device 字段（位 [11:0]）
 * @param val 要写入的数据
 * @return 成功返回 TRUE；不支持的组合或功能未实现时打印提示并返回 FALSE
 * @details OSC 写入主板/子板时钟频率；SHUTDOWN/REBOOT 分别发起客户机
 *          关机/重启请求；MUXFPGA 与 DVIMODE 视为无操作直接返回 TRUE。
 */
static bool vexpress_cfgctrl_write(
    struct arm_sysregs *s, uint32_t dcc, uint32_t function, uint32_t site, uint32_t position, uint32_t device, uint32_t val)
{
    /* We don't support anything other than DCC 0, board stack position 0
     * or sites other than motherboard/daughterboard:
     */
    if (dcc != 0 || position != 0 || (site != SYS_CFG_SITE_MB && site != SYS_CFG_SITE_DB1)) {
        goto cfgctrl_unimp;
    }

    switch (function) {
        case SYS_CFG_OSC:
            if (site == SYS_CFG_SITE_MB && device < sizeof(s->mb_clock)) {
                /* motherboard clock */
                s->mb_clock[device] = val;
                return TRUE;
            }

            if (site == SYS_CFG_SITE_DB1 && device < s->db_num_clocks) {
                /* daughterboard clock */
                s->db_clock[device] = val;
                return TRUE;
            }

            break;

        case SYS_CFG_MUXFPGA:
            if (site == SYS_CFG_SITE_MB && device == 0) {
                /* Select whether video output comes from motherboard
                 * or daughterboard: ignore it as Xvisor doesn't
                 * support this.
                 */
                return TRUE;
            }

            break;

        case SYS_CFG_SHUTDOWN:
            if (site == SYS_CFG_SITE_MB && device == 0) {
                vmm_manager_guest_shutdown_request(s->guest);
                return TRUE;
            }

            break;

        case SYS_CFG_REBOOT:
            if (site == SYS_CFG_SITE_MB && device == 0) {
                vmm_manager_guest_reboot_request(s->guest);
                return TRUE;
            }

            break;

        case SYS_CFG_DVIMODE:
            if (site == SYS_CFG_SITE_MB && device == 0) {
                /* Selecting DVI mode is meaningless for Xvisor:
                 * we will always display the output correctly
                 * according to the pixel height/width programmed
                 * into the CLCD controller.
                 */
                return TRUE;
            }

            break;

        default:
            break;
    };

cfgctrl_unimp:
    vmm_printf(
        "%s: Unimplemented SYS_CFGCTRL write of function "
        "0x%x DCC 0x%x site 0x%x position 0x%x device 0x%x\n",
        __func__, function, dcc, site, position, device);

    return FALSE;
}

/**
 * @brief 写入系统寄存器
 * @param s 系统寄存器状态指针
 * @param offset 相对设备基址的字节偏移（按 4 字节对齐译码）
 * @param regmask 需保留的旧值位掩码；一般寄存器新值 = (旧值 & regmask) | regval
 * @param regval 写入值（部分寄存器如 FLAGSSET/NVFLAGSSET 按位或、忽略 regmask）
 * @return 成功返回 VMM_OK；写入未知偏移，或在非 VExpress 板上写
 *         SYS_CFGDATA/SYS_CFGCTRL/SYS_CFGSTAT 时返回 VMM_ERR_FAIL
 * @details LOCK 写入 magic 值 0x0000a05f 方可解锁 RESETCTL；写 RESETCTL
 *          特定位置位会触发客户机重启（板型相关）；写 SYS_CFGCTRL 的
 *          start 位（bit31）会同步执行一次 CFG 读/写并把结果记入
 *          SYS_CFGSTAT；CLCD 写会更新显示复用并可触发 mux 输出中断。
 */
static int arm_sysregs_reg_write(struct arm_sysregs *s, uint32_t offset, uint32_t regmask, uint32_t regval)
{
    int rc = VMM_OK;

    vmm_write_lock(&s->lock);

    switch (offset & ~0x3) {
        case 0x08: /* LED */
            s->leds &= regmask;
            s->leds |= regval;
            break;

        case 0x0c: /* OSC0 */
        case 0x10: /* OSC1 */
        case 0x14: /* OSC2 */
        case 0x18: /* OSC3 */
        case 0x1c: /* OSC4 */
            /* ??? */
            break;

        case 0x20: /* LOCK */
            s->lockval &= regmask;

            if (regval == LOCK_VALUE) {
                s->lockval = regval;
            } else {
                s->lockval = regval & 0x7fff;
            }

            break;

        case 0x28: /* CFGDATA1 */
            /* ??? Need to implement this.  */
            s->cfgdata1 &= regmask;
            s->cfgdata1 |= regval;
            break;

        case 0x2c: /* CFGDATA2 */
            /* ??? Need to implement this.  */
            s->cfgdata2 &= regmask;
            s->cfgdata2 |= regval;
            break;

        case 0x30: /* FLAGSSET */
            s->flags |= regval;
            break;

        case 0x34: /* FLAGSCLR */
            s->flags &= ~regval;
            break;

        case 0x38: /* NVFLAGSSET */
            s->nvflags |= regval;
            break;

        case 0x3c: /* NVFLAGSCLR */
            s->nvflags &= ~regval;
            break;

        case 0x40: /* RESETCTL */
            switch (board_id(s)) {
                case BOARD_ID_PB926:
                    if (s->lockval == LOCK_VALUE) {
                        s->resetlevel &= regmask;
                        s->resetlevel |= regval;

                        if (s->resetlevel & 0x100) {
                            vmm_manager_guest_reboot_request(s->guest);
                        }
                    }

                    break;

                case BOARD_ID_PBX:
                case BOARD_ID_PBA8:
                    if (s->lockval == LOCK_VALUE) {
                        s->resetlevel &= regmask;
                        s->resetlevel |= regval;

                        if (s->resetlevel & 0x04) {
                            vmm_manager_guest_reboot_request(s->guest);
                        }
                    }

                    break;

                case BOARD_ID_EB:
                    if (s->lockval == LOCK_VALUE) {
                        s->resetlevel &= regmask;
                        s->resetlevel |= regval;

                        if (s->resetlevel & 0x08) {
                            vmm_manager_guest_reboot_request(s->guest);
                        }
                    }

                    break;

                case BOARD_ID_VEXPRESS:
                default:
                    /* reserved: RAZ/WI */
                    break;
            };

            break;

        case 0x44: /* PCICTL */
            /* nothing to do.  */
            break;

        case 0x4c: /* FLASH */
        case 0x50: /* CLCD */
            switch (board_id(s)) {
                case BOARD_ID_PB926:
                    /* On 926 bits 13:8 are R/O, bits 1:0 control
                     * the mux that defines how to interpret the PL110
                     * graphics format, and other bits are r/w but we
                     * don't implement them to do anything.
                     */
                    s->sys_clcd &= 0x3f00;
                    s->sys_clcd |= regval & ~0x3f00;
                    vmm_device_emulate_emulate_irq(s->guest, s->mux_out_irq, regval & 0x3);
                    break;

                case BOARD_ID_EB:
                    /* The EB is the same except that there is no mux since
                     * the EB has a PL111.
                     */
                    s->sys_clcd &= 0x3f00;
                    s->sys_clcd |= regval & ~0x3f00;
                    break;

                case BOARD_ID_PBA8:
                case BOARD_ID_PBX:
                    /* On PBA8 and PBX bit 7 is r/w and all other bits
                     * are either r/o or RAZ/WI.
                     */
                    s->sys_clcd &= (1 << 7);
                    s->sys_clcd |= regval & ~(1 << 7);
                    break;

                case BOARD_ID_VEXPRESS:
                default:
                    /* On VExpress this register is unimplemented
                     * and will RAZ/WI */
                    break;
            };

            break;

        case 0x54: /* CLCDSER */
        case 0x64: /* DMAPSR0 */
        case 0x68: /* DMAPSR1 */
        case 0x6c: /* DMAPSR2 */
        case 0x70: /* IOSEL */
        case 0x74: /* PLDCTL */
        case 0x80: /* BUSID */
        case 0x84: /* PROCID0 */
        case 0x88: /* PROCID1 */
        case 0x8c: /* OSCRESET0 */
        case 0x90: /* OSCRESET1 */
        case 0x94: /* OSCRESET2 */
        case 0x98: /* OSCRESET3 */
        case 0x9c: /* OSCRESET4 */
            break;

        case 0xa0: /* SYS_CFGDATA */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
                break;
            }

            s->sys_cfgdata &= regmask;
            s->sys_cfgdata |= regval;
            break;

        case 0xa4: /* SYS_CFGCTRL */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
                break;
            }

            /* Undefined bits [19:18] are RAZ/WI, and writing to
             * the start bit just triggers the action; it always
             * reads as zero.
             */
            s->sys_cfgctrl &= regmask;
            s->sys_cfgctrl |= regval & ~(3 << 18);

            if (s->sys_cfgctrl & (1 << 31)) {
                /* Start bit set -- actually do something */
                uint32_t dcc      = (s->sys_cfgctrl >> 26) & 0xF;
                uint32_t function = (s->sys_cfgctrl >> 20) & 0x3F;
                uint32_t site     = (s->sys_cfgctrl >> 16) & 0x3;
                uint32_t position = (s->sys_cfgctrl >> 12) & 0xF;
                uint32_t device   = (s->sys_cfgctrl >> 0) & 0xFFF;
                s->sys_cfgstat    = 1; /* complete */

                if (s->sys_cfgctrl & (1 << 30)) {
                    if (!vexpress_cfgctrl_write(s, dcc, function, site, position, device, s->sys_cfgdata)) {
                        s->sys_cfgstat |= 2; /* error */
                    }
                } else {
                    uint32_t val;

                    if (!vexpress_cfgctrl_read(s, dcc, function, site, position, device, &val)) {
                        s->sys_cfgstat |= 2; /* error */
                    } else {
                        s->sys_cfgdata = val;
                    }
                }
            }

            s->sys_cfgctrl &= ~(1 << 31);
            break;

        case 0xa8: /* SYS_CFGSTAT */
            if (board_id(s) != BOARD_ID_VEXPRESS) {
                rc = VMM_ERR_FAIL;
                break;
            }

            s->sys_cfgstat &= regmask;
            s->sys_cfgstat |= regval & 3;
            break;

        case 0xd8: /* PLDCTL1 */
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    vmm_write_unlock(&s->lock);

    return rc;
}

/**
 * @brief 设备模拟器 8 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的低 8 位
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static int arm_sysregs_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = arm_sysregs_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 16 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的低 16 位
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static int arm_sysregs_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = arm_sysregs_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 32 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的 32 位寄存器值
 * @return 同 arm_sysregs_reg_read 的返回值
 */
static int arm_sysregs_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return arm_sysregs_reg_read(edev->private, offset, dst);
}

/**
 * @brief 设备模拟器 8 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的低 8 位数据（regmask 为 0xFFFFFF00，仅低字节生效）
 * @return 同 arm_sysregs_reg_write 的返回值
 */
static int arm_sysregs_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return arm_sysregs_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 设备模拟器 16 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的低 16 位数据（regmask 为 0xFFFF0000，仅低半字生效）
 * @return 同 arm_sysregs_reg_write 的返回值
 */
static int arm_sysregs_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return arm_sysregs_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 设备模拟器 32 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的 32 位数据（regmask 为 0，全字覆盖写入）
 * @return 同 arm_sysregs_reg_write 的返回值
 */
static int arm_sysregs_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return arm_sysregs_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 设备模拟器复位回调
 * @param edev 被模拟设备指针
 * @return 恒返回 VMM_OK
 * @details 重新采样 100Hz/24MHz 计数基准时刻，清零 LED/LOCK/CFGDATA/FLAGS/
 *          RESETCTL，恢复主板振荡器默认频率，子板振荡器从复位值恢复；
 *          非 VExpress 板 CLCD 标识置为 0x1f（VGA），VExpress 保持 0。
 */
static int arm_sysregs_emulator_reset(vmm_emulate_device_t *edev)
{
    int                 i;
    struct arm_sysregs *s = edev->private;

    vmm_write_lock(&s->lock);

    s->ref_100hz   = vmm_timer_timestamp();
    s->ref_24mhz   = s->ref_100hz;

    s->leds        = 0;
    s->lockval     = 0;
    s->cfgdata1    = 0;
    s->cfgdata2    = 0;
    s->flags       = 0;
    s->resetlevel  = 0;
    /* Motherboard oscillators (in Hz) */
    s->mb_clock[0] = 50000000; /* Static memory clock: 50MHz */
    s->mb_clock[1] = 23750000; /* motherboard CLCD clock: 23.75MHz */
    s->mb_clock[2] = 24000000; /* IO FPGA peripheral clock: 24MHz */
    s->mb_clock[3] = 24000000; /* IO FPGA reserved clock: 24MHz */
    s->mb_clock[4] = 24000000; /* System bus global clock: 24MHz */
    s->mb_clock[5] = 24000000; /* IO FPGA reserved clock: 24MHz */

    /* Daughterboard oscillators: reset from property values */
    for (i = 0; i < s->db_num_clocks; i++) {
        s->db_clock[i] = s->db_clock_reset[i];
    }

    if (board_id(s) == BOARD_ID_VEXPRESS) {
        /* On VExpress this register will RAZ/WI */
        s->sys_clcd = 0;
    } else {
        /* All others: CLCDID 0x1f, indicating VGA */
        s->sys_clcd = 0x1f00;
    }

    vmm_write_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 中断处理回调：更新 MCI 卡状态寄存器的写保护/插拔位
 * @param irq 触发的虚拟中断号
 * @param cpu 触发中断的 CPU 编号（本实现未使用）
 * @param level 中断电平，非零表示有效
 * @param opaque 注册时传入的私有数据，即系统寄存器状态指针
 * @note mux_in_irq[0] 对应写保护位（PB926/EB 为 SYS_MCI 的 bit2，其余板为
 *       bit1），mux_in_irq[1] 对应 SYS_MCI 的 bit0。
 */
static void arm_sysregs_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    int                 bit;
    struct arm_sysregs *s = opaque;

    vmm_write_lock(&s->lock);

    if (s->mux_in_irq[0] == irq) {
        /* For PB926 and EB write-protect is bit 2 of SYS_MCI;
         * for all later boards it is bit 1.
         */
        bit = 2;

        if ((board_id(s) == BOARD_ID_PB926) || (board_id(s) == BOARD_ID_EB)) {
            bit = 4;
        }

        s->sys_mci &= ~bit;

        if (level) {
            s->sys_mci |= bit;
        }
    } else if (s->mux_in_irq[1] == irq) {
        s->sys_mci &= ~1;

        if (level) {
            s->sys_mci |= 1;
        }
    }

    vmm_write_unlock(&s->lock);
}

/** @brief 系统寄存器内置中断控制器（处理 MCI 卡状态输入中断） */
struct vmm_device_emulation_irqchip arm_sysregs_irqchip = {
    .name   = "ARM_SYSREGS",
    .handle = arm_sysregs_irq_handle,
};

/**
 * @brief 设备模拟器探测回调：匹配设备树节点后创建系统寄存器实例
 * @param guest 所属客户机指针
 * @param edev 被模拟设备指针，成功后写回 edev->private
 * @param eid 匹配的设备树节点标识，其 data 指向 sys_id/proc_id/子板电压/
 *            子板时钟等配置字数组
 * @return 成功返回 VMM_OK；内存分配或设备树属性（mux_in_irq、mux_out_irq）
 *         读取失败时返回相应错误码
 */
static int arm_sysregs_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 i, j, rc = VMM_OK;
    struct arm_sysregs *s;

    s = vmm_zalloc(sizeof(struct arm_sysregs));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto arm_sysregs_emulator_probe_done;
    }

    s->guest = guest;
    INIT_RW_LOCK(&s->lock);
    s->ref_100hz = vmm_timer_timestamp();
    s->ref_24mhz = s->ref_100hz;

    if (eid->data) {
        i                  = 0;
        s->sys_id          = ((uint32_t *)eid->data)[i++];
        s->proc_id         = ((uint32_t *)eid->data)[i++];
        s->db_num_vsensors = ((uint32_t *)eid->data)[i++];

        if (s->db_num_vsensors) {
            s->db_voltage = vmm_zalloc(sizeof(uint32_t) * s->db_num_vsensors);

            if (!s->db_voltage) {
                rc = VMM_ERR_NOMEM;
                goto arm_sysregs_emulator_probe_freestate_fail;
            }

            for (j = 0; j < s->db_num_vsensors; j++) {
                s->db_voltage[j] = ((uint32_t *)eid->data)[i++];
            }
        }

        s->db_num_clocks = ((uint32_t *)eid->data)[i++];

        if (s->db_num_clocks) {
            s->db_clock = vmm_zalloc(sizeof(uint32_t) * s->db_num_clocks);

            if (!s->db_clock) {
                rc = VMM_ERR_NOMEM;
                goto arm_sysregs_emulator_probe_freevolt_fail;
            }

            s->db_clock_reset = vmm_zalloc(sizeof(uint32_t) * s->db_num_clocks);

            if (!s->db_clock_reset) {
                vmm_free(s->db_clock);
                s->db_clock = NULL;
                rc          = VMM_ERR_NOMEM;
                goto arm_sysregs_emulator_probe_freevolt_fail;
            }

            for (j = 0; j < s->db_num_clocks; j++) {
                s->db_clock_reset[j] = ((uint32_t *)eid->data)[i++];
            }
        }
    }

    rc = vmm_device_tree_read_u32_array(edev->node, "mux_in_irq", s->mux_in_irq, array_size(s->mux_in_irq));

    if (rc) {
        goto arm_sysregs_emulator_probe_freeclock_fail;
    }

    rc = vmm_device_tree_read_u32(edev->node, "mux_out_irq", &s->mux_out_irq);

    if (rc) {
        goto arm_sysregs_emulator_probe_freeclock_fail;
    }

    vmm_device_emulate_register_irqchip(guest, s->mux_in_irq[0], &arm_sysregs_irqchip, s);
    vmm_device_emulate_register_irqchip(guest, s->mux_in_irq[1], &arm_sysregs_irqchip, s);

    edev->private = s;

    goto arm_sysregs_emulator_probe_done;

arm_sysregs_emulator_probe_freeclock_fail:

    if (s->db_clock) {
        vmm_free(s->db_clock);
    }

    if (s->db_clock_reset) {
        vmm_free(s->db_clock_reset);
    }

arm_sysregs_emulator_probe_freevolt_fail:

    if (s->db_voltage) {
        vmm_free(s->db_voltage);
    }

arm_sysregs_emulator_probe_freestate_fail:
    vmm_free(s);
arm_sysregs_emulator_probe_done:
    return rc;
}

/**
 * @brief 设备模拟器移除回调：注销中断芯片并释放实例资源
 * @param edev 被模拟设备指针
 * @return 成功返回 VMM_OK；edev->private 为空时返回 VMM_ERR_FAIL
 */
static int arm_sysregs_emulator_remove(vmm_emulate_device_t *edev)
{
    struct arm_sysregs *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_device_emulate_unregister_irqchip(s->guest, s->mux_in_irq[0], &arm_sysregs_irqchip, s);
    vmm_device_emulate_unregister_irqchip(s->guest, s->mux_in_irq[1], &arm_sysregs_irqchip, s);

    if (s->db_clock) {
        vmm_free(s->db_clock);
    }

    if (s->db_clock_reset) {
        vmm_free(s->db_clock_reset);
    }

    if (s->db_voltage) {
        vmm_free(s->db_voltage);
    }

    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

static uint32_t versatilepb_sysids[] = {
    /* === VersatilePB === */
    /* sys_id */ VERSATILEPB_SYSID_ARM926,
    /* proc_id */ VERSATILEPB_PROCID_ARM926,
    /* len-db-voltage */ 0,
    /* len-db-clock */ 0,
};

static uint32_t realview_ebmpcore_sysids[] = {
    /* === Realview-EB-MPCore === */
    /* sys_id */ REALVIEW_SYSID_EB11MP,
    /* proc_id */ REALVIEW_PROCID_EB11MP,
    /* len-db-voltage */ 0,
    /* len-db-clock */ 0,
};

static uint32_t realview_pba8_sysids[] = {
    /* === Realview-PB-aA8 === */
    /* sys_id */ REALVIEW_SYSID_PBA8,
    /* proc_id */ REALVIEW_PROCID_PBA8,
    /* len-db-voltage */ 0,
    /* len-db-clock */ 0,
};

static uint32_t vexpress_a9_sysids[] = {
    /* === VExpress-A9 === */
    /* sys_id */ VEXPRESS_SYSID_CA9,
    /* proc_id */ VEXPRESS_PROCID_CA9,
    /* len-db-voltage */ 6,
    /* db-voltage */ 1000000, /* VD10 : 1.0V : SoC internal logic voltage */
    /* db-voltage */ 1000000, /* VD10_S2 : 1.0V : PL310, L2 cache, RAM, non-PL310 logic */
    /* db-voltage */ 1000000, /* VD10_S3 : 1.0V : Cortex-A9, cores, MPEs, SCU, PL310 logic */
    /* db-voltage */ 1800000, /* VCC1V8 : 1.8V : DDR2 SDRAM, test chip DDR2 I/O supply */
    /* db-voltage */ 900000,  /* DDR2VTT : 0.9V : DDR2 SDRAM VTT termination voltage */
    /* db-voltage */ 3300000, /* VCC3V3 : 3.3V : local board supply for misc external logic */
    /* len-db-clock */ 3,
    /* db-clock */ 45000000,  /* AMBA AXI ACLK: 45MHz */
    /* db-clock */ 23750000,  /* daughterboard CLCD clock: 23.75MHz */
    /* db-clock */ 66670000,  /* Test chip reference clock: 66.67MHz */
};

static uint32_t vexpress_a15_sysids[] = {
    /* === VExpress-A15 === */
    /* sys_id */ VEXPRESS_SYSID_CA15,
    /* proc_id */ VEXPRESS_PROCID_CA15,
    /* len-db-voltage */ 1,
    /* db-voltage */ 900000, /* Vcore: 0.9V : CPU core voltage */
    /* len-db-clock */ 9,
    /* db-clock */ 60000000, /* OSCCLK0: 60MHz : CPU_CLK reference */
    /* db-clock */ 0,        /* OSCCLK1: reserved */
    /* db-clock */ 0,        /* OSCCLK2: reserved */
    /* db-clock */ 0,        /* OSCCLK3: reserved */
    /* db-clock */ 40000000, /* OSCCLK4: 40MHz : external AXI master clock */
    /* db-clock */ 23750000, /* OSCCLK5: 23.75MHz : HDLCD PLL reference */
    /* db-clock */ 50000000, /* OSCCLK6: 50MHz : static memory controller clock */
    /* db-clock */ 60000000, /* OSCCLK7: 60MHz : SYSCLK reference */
    /* db-clock */ 40000000, /* OSCCLK8: 40MHz : DDR2 PLL reference */
};

static struct vmm_device_tree_nodeid arm_sysregs_emuid_table[] = {
    {.type = "sys", .compatible = "versatilepb,arm926", .data = &versatilepb_sysids[0]},
    {.type = "sys", .compatible = "realview,eb-mpcore", .data = &realview_ebmpcore_sysids[0]},
    {.type = "sys", .compatible = "realview,pb-a8", .data = &realview_pba8_sysids[0]},
    {.type = "sys", .compatible = "vexpress,a9", .data = &vexpress_a9_sysids[0]},
    {.type = "sys", .compatible = "vexpress,a15", .data = &vexpress_a15_sysids[0]},
    {/* end of list */},
};

static vmm_emulator_t arm_sysregs_emulator = {
    .name        = "arm_sysregs",
    .match_table = arm_sysregs_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = arm_sysregs_emulator_probe,
    .read8       = arm_sysregs_emulator_read8,
    .write8      = arm_sysregs_emulator_write8,
    .read16      = arm_sysregs_emulator_read16,
    .write16     = arm_sysregs_emulator_write16,
    .read32      = arm_sysregs_emulator_read32,
    .write32     = arm_sysregs_emulator_write32,
    .reset       = arm_sysregs_emulator_reset,
    .remove      = arm_sysregs_emulator_remove,
};

/**
 * @brief 模块初始化：注册 ARM 系统寄存器模拟器
 * @return 同 vmm_device_emulate_register_emulator 的返回值
 */
static int __init arm_sysregs_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&arm_sysregs_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit arm_sysregs_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&arm_sysregs_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
