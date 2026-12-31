/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file core.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief MMC/SD/SDIO core framework implementation
 *
 * The source has been largely adapted from u-boot:
 * drivers/mmc/mmc.c
 *
 * Copyright 2008,2010 Freescale Semiconductor, Inc
 * Andy Fleming
 *
 * Based (loosely) on the Linux code
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mmc/mmc_core.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#include "core.h"

#define MODULE_NAME      mmc_core
#define MODULE_DESC      "MMC/SD/SDIO Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY MMC_CORE_IPRIORITY
#define MODULE_INIT      mmc_core_init
#define MODULE_EXIT      mmc_core_exit

/*
 *  Debugging related defines
 */
#undef CONFIG_MMC_TRACE

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/*
 * Set block count limit because of 16 bit register limit on some hardware
 */
#ifndef CONFIG_SYS_MMC_MAX_BLK_COUNT
#define CONFIG_SYS_MMC_MAX_BLK_COUNT 65535
#endif

/*
 * Protected list of mmc hosts.
 */
static DEFINE_MUTEX(mmc_host_list_mutex);
static LIST_HEAD(mmc_host_list);
static uint32_t mmc_host_count;

/**
 * @brief 把传输长度按 4 字节向上对齐
 *
 * @details 部分控制器在非 4 字节对齐的传输长度下会退化到 PIO 或触发
 *          缺陷，因此统一把长度向上取整到 4 的倍数。当前实现不考虑
 *          控制器差异，固定按 32 位对齐。
 *
 * @param[in] card 参与传输的卡（本实现未使用）
 * @param[in] size 原始传输字节数
 *
 * @return 对齐后的字节数（可能大于原值）
 */
uint32_t mmc_align_data_size(struct mmc_card *card, uint32_t size)
{
    /*
     * FIXME: We don't have a system for the controller to tell
     * the core about its problems yet, so for now we just 32-bit
     * align the size.
     */
    size = ((size + 3) / 4) * 4;

    return size;
}

/**
 * @brief 把 host->ios 下发给主机控制器
 *
 * @details 若主机实现了 set_ios 回调则调用，否则返回不支持。内部函数，
 *          供各 mmc_set_* 封装调用。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return set_ios 的返回值；未实现回调时返回 VMM_ERR_NOTSUPP
 */
static int __mmc_set_ios(struct mmc_host *host)
{
    if (host->ops.set_ios) {
        return host->ops.set_ios(host, &host->ios);
    }

    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 设置总线时钟频率
 *
 * @details 非关闭状态下把目标频率夹在 [f_min, f_max] 区间内；随后把
 *          频率与 disable 标志写入 ios 并下发。disable 为真时不夹取，
 *          由控制器据此关闭时钟输出。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] clock 目标频率（Hz）
 * @param[in] disable 是否关闭时钟
 *
 * @return set_ios 的结果，0 表示成功
 */
int mmc_set_clock(struct mmc_host *host, uint32_t clock, bool disable)
{
    if (!disable) {
        if (clock > host->f_max) {
            clock = host->f_max;
        }

        if (clock < host->f_min) {
            clock = host->f_min;
        }
    }

    host->ios.clock         = clock;
    host->ios.clock_disable = disable;
    return __mmc_set_ios(host);
}

/**
 * @brief 设置总线位宽
 *
 * @details 更新 ios.bus_width 并下发；合法性由控制器检查。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] width 总线位宽（1/4/8）
 *
 * @return set_ios 的结果，0 表示成功
 */
int mmc_set_bus_width(struct mmc_host *host, uint32_t width)
{
    host->ios.bus_width = width;
    return __mmc_set_ios(host);
}

/**
 * @brief 设置信号电压
 *
 * @details 更新 ios.signal_voltage 并下发。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] voltage 目标信号电压
 *
 * @return set_ios 的结果，0 表示成功
 */
int mmc_set_signal_voltage(struct mmc_host *host, enum mmc_voltage voltage)
{
    host->ios.signal_voltage = voltage;
    return __mmc_set_ios(host);
}

/**
 * @brief 把信号电压枚举换算为毫伏
 *
 * @details 支持 0V、3.3V、1.8V、1.2V 四种取值，其余返回错误。
 *
 * @param[in] voltage 信号电压枚举
 *
 * @return 对应的毫伏数值；取值非法时返回 VMM_ERR_INVALID
 */
int mmc_signal_voltage_to_mv(enum mmc_voltage voltage)
{
    switch (voltage) {
        case MMC_SIGNAL_VOLTAGE_000:
            return 0;

        case MMC_SIGNAL_VOLTAGE_330:
            return 3300;

        case MMC_SIGNAL_VOLTAGE_180:
            return 1800;

        case MMC_SIGNAL_VOLTAGE_120:
            return 1200;
        default:
            break;
    }

    return VMM_ERR_INVALID;
}

/**
 * @brief 把主机置于初始化状态
 *
 * @details 先尝试 3.3V 信号电压，失败再退到 1.8V，两者都失败则返回
 *          错误；随后把位宽设为 1 位、时钟设为最低（参数 1 会被夹到
 *          f_min）。用于卡识别前的准备。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 0 表示成功，否则为电压设置或 set_ios 的错误码
 */
int mmc_set_initial_state(struct mmc_host *host)
{
    int err;

    /* First try to set 3.3V. If it fails set to 1.8V */
    err = mmc_set_signal_voltage(host, MMC_SIGNAL_VOLTAGE_330);

    if (err != 0) {
        err = mmc_set_signal_voltage(host, MMC_SIGNAL_VOLTAGE_180);
    }

    if (err != 0) {
        return err;
    }

    mmc_set_bus_width(host, 1);
    mmc_set_clock(host, 1, FALSE);

    return 0;
}

/**
 * @brief 调用主机的卡初始化回调
 *
 * @details 主机实现 init_card 时调用之，否则视为成功（不要求所有主机
 *          都提供该回调）。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] card 待初始化的卡
 *
 * @return 回调结果；未实现回调时返回 VMM_OK
 */
int mmc_init_card(struct mmc_host *host, struct mmc_card *card)
{
    if (host->ops.init_card) {
        return host->ops.init_card(host, card);
    }

    return VMM_OK;
}

/**
 * @brief 查询卡检测状态
 *
 * @details 主机实现 get_cd 时返回其检测结果；未实现时返回
 *          VMM_ERR_NOTSUPP，调用方据此改用发送状态命令的方式判断。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 1 表示有卡、0 表示无卡；未实现时返回 VMM_ERR_NOTSUPP
 */
int mmc_getcd(struct mmc_host *host)
{
    if (host->ops.get_cd) {
        return host->ops.get_cd(host);
    }

    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 执行主机调谐
 *
 * @details 主机实现 execute_tuning 时转调，否则返回不支持。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] opcode 调谐使用的命令码
 *
 * @return 调谐结果；未实现回调时返回 VMM_ERR_NOTSUPP
 */
int mmc_execute_tuning(struct mmc_host *host, uint32_t opcode)
{
    if (host->ops.execute_tuning) {
        return host->ops.execute_tuning(host, opcode);
    }

    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 通过主机控制器发送命令
 *
 * @details 未实现 send_cmd 回调时直接返回失败。开启 CONFIG_MMC_TRACE
 *          时会打印命令参数、响应内容（R2 还会按字节倒序转储）以及
 *          返回值；否则仅转调 send_cmd。backup 变量在此分支中未被使用。
 *
 * @param[in] host MMC 主机控制器
 * @param[in,out] cmd 命令与响应
 * @param[in] data 数据传输描述，可为 NULL
 *
 * @return send_cmd 的返回值；无回调时返回 VMM_ERR_FAIL
 */
int mmc_send_cmd(struct mmc_host *host, struct mmc_cmd *cmd, struct mmc_data *data)
{
    int             ret;
    struct mmc_data backup;

    if (!host->ops.send_cmd) {
        return VMM_ERR_FAIL;
    }

    memset(&backup, 0, sizeof(backup));

#ifdef CONFIG_MMC_TRACE
    int      i;
    uint8_t *ptr;

    vmm_printf("CMD_SEND:%d\n", cmd->cmdidx);
    vmm_printf("\t\tARG\t\t\t 0x%08X\n", cmd->cmdarg);
    ret = host->ops.send_cmd(host, cmd, data);

    switch (cmd->resp_type) {
        case MMC_RSP_NONE:
            vmm_printf("\t\tMMC_RSP_NONE\n");
            break;

        case MMC_RSP_R1:
            vmm_printf("\t\tMMC_RSP_R1,5,6,7 \t 0x%08X \n", cmd->response[0]);
            break;

        case MMC_RSP_R1b:
            vmm_printf("\t\tMMC_RSP_R1b\t\t 0x%08X \n", cmd->response[0]);
            break;

        case MMC_RSP_R2:
            vmm_printf("\t\tMMC_RSP_R2\t\t 0x%08X \n", cmd->response[0]);
            vmm_printf("\t\t          \t\t 0x%08X \n", cmd->response[1]);
            vmm_printf("\t\t          \t\t 0x%08X \n", cmd->response[2]);
            vmm_printf("\t\t          \t\t 0x%08X \n", cmd->response[3]);
            vmm_printf("\n");
            vmm_printf("\t\t\t\t\tDUMPING DATA\n");

            for (i = 0; i < 4; i++) {
                int j;
                vmm_printf("\t\t\t\t\t%03d - ", i * 4);
                ptr = (uint8_t *)&cmd->response[i];
                ptr += 3;

                for (j = 0; j < 4; j++) {
                    vmm_printf("%02X ", *ptr--);
                }

                vmm_printf("\n");
            }

            break;

        case MMC_RSP_R3:
            vmm_printf("\t\tMMC_RSP_R3,4\t\t 0x%08X \n", cmd->response[0]);
            break;

        default:
            vmm_printf("\t\tERROR MMC rsp not supported\n");
            break;
    }

    vmm_printf("CMD_RET:%d\n", ret);
#else
    ret = host->ops.send_cmd(host, cmd, data);
#endif
    return ret;
}

/**
 * @brief 轮询发送 SEND_STATUS 直到卡就绪
 *
 * @details 非 SPI 模式下以 card->rca << 16 作为参数。循环发送命令：
 *          成功且响应显示可接收数据并不处于编程状态时break；响应中的
 *          错误位被置位时立即返回失败；发送失败则重试，重试 5 次后
 *          返回错误。每次间隔 1ms，最多循环 timeout 次。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] card 目标卡
 * @param[in] timeout 最大轮询次数
 *
 * @return VMM_OK 表示就绪；状态错误或重试耗尽返回相应错误码，
 *         轮询结束仍未就绪返回 VMM_ERR_TIMEDOUT
 *
 * @note 循环条件为 while (timeout--)，成功 break 时 timeout 可能正好为
 *       0，此时会被后面的 timeout <= 0 误判为超时；属代码现状，本批
 *       仅登记不改。
 */
int mmc_send_status(struct mmc_host *host, struct mmc_card *card, int timeout)
{
    struct mmc_cmd cmd;
    int            err, retries = 5;
#ifdef CONFIG_MMC_TRACE
    uint32_t status;
#endif

    cmd.cmdidx    = MMC_CMD_SEND_STATUS;
    cmd.resp_type = MMC_RSP_R1;

    if (!mmc_host_is_spi(host)) {
        cmd.cmdarg = card->rca << 16;
    }

    do {
        err = mmc_send_cmd(host, &cmd, NULL);

        if (!err) {
            if ((cmd.response[0] & MMC_STATUS_RDY_FOR_DATA) && (cmd.response[0] & MMC_STATUS_CURR_STATE) != MMC_STATE_PRG) {
                break;
            } else if (cmd.response[0] & MMC_STATUS_MASK) {
                vmm_printf("Status Error: 0x%08X\n", cmd.response[0]);
                return VMM_ERR_FAIL;
            }
        } else if (--retries < 0) {
            return err;
        }

        vmm_udelay(1000);
    } while (timeout--);

#ifdef CONFIG_MMC_TRACE
    status = (cmd.response[0] & MMC_STATUS_CURR_STATE) >> 9;
    vmm_printf("CURR STATE:%d\n", status);
#endif

    if (timeout <= 0) {
        vmm_printf("Timeout waiting card ready\n");
        return VMM_ERR_TIMEDOUT;
    }

    return VMM_OK;
}

/**
 * @brief 发送 GO_IDLE_STATE 使卡进入空闲状态
 *
 * @details 先延时 1ms 等待电源稳定，发送无响应命令 CMD0（参数 0），
 *          成功后再延时 2ms 让卡完成状态切换。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 0 表示成功，否则为命令发送错误码
 */
int mmc_go_idle(struct mmc_host *host)
{
    int            err;
    struct mmc_cmd cmd;

    vmm_udelay(1000);

    cmd.cmdidx    = MMC_CMD_GO_IDLE_STATE;
    cmd.cmdarg    = 0;
    cmd.resp_type = MMC_RSP_NONE;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    vmm_udelay(2000);

    return VMM_OK;
}

/**
 * @brief 处理卡拔出（或强制卸载）
 *
 * @details host 为空返回失败；无卡时视为成功。有卡时若已注册块设备
 *          则先注销再释放，随后释放卡结构并清空 host->card。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return VMM_OK 表示完成（含本来无卡的情形），VMM_ERR_FAIL 表示
 *         host 为空
 */
static int __mmc_detect_card_removed(struct mmc_host *host)
{
    int rc = VMM_OK;

    if (!host) {
        return VMM_ERR_FAIL;
    }

    if (!host->card) {
        rc = VMM_OK;
        goto unplug_done;
    }

    /* FIXME: Need to wait for pending IO on mmc card */
    if (host->card->block_device) {
        vmm_block_device_unregister(host->card->block_device);
    }

    if (host->card->block_device) {
        vmm_block_device_free(host->card->block_device);
    }

    vmm_free(host->card);
    host->card = NULL;

unplug_done:
    return rc;
}

/**
 * @brief 依次尝试按 SDIO、SD/MMC 顺序识别新插入的卡
 *
 * @details 先尝试 SDIO 功能初始化，成功即返回；否则尝试 SD/MMC 初始化，
 *          成功返回；两者都失败返回 IO 错误。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 0 表示识别并挂接成功，VMM_ERR_IO 表示两种方式都失败
 */
static int __mmc_detect_card_inserted(struct mmc_host *host)
{
    /* SDIO probe followed by SD and MMC probe */
    if (!__sdio_attach(host)) {
        return 0;
    }

    if (!__mmc_sd_attach(host)) {
        return 0;
    }

    return VMM_ERR_IO;
}

/**
 * @brief 检查并处理卡的插拔变化
 *
 * @details 读取卡检测状态 rc。已有卡时：若主机不支持检测（NOTSUPP），
 *          用 SEND_STATUS 探测，失败即认为卡已拔出；若检测为无卡则
 *          直接卸载。无卡时：主机不支持检测或检测到有卡，则尝试挂接
 *          新卡。调用者需持有 host->lock。
 *
 * @param[in] host MMC 主机控制器
 */
static void __mmc_detect_card_change(struct mmc_host *host)
{
    int rc, timeout = 1000;

    if (!host) {
        return;
    }

    rc = mmc_getcd(host);

    if (host->card) {
        if (rc == VMM_ERR_NOTSUPP) {
            if (mmc_send_status(host, host->card, timeout)) {
                __mmc_detect_card_removed(host);
            }
        } else if (rc == 0) {
            __mmc_detect_card_removed(host);
        }
    } else {
        if ((rc == VMM_ERR_NOTSUPP) || (rc > 0)) {
            __mmc_detect_card_inserted(host);
        }
    }
}

/**
 * @brief 块层工作项：检测卡变化并按需重新排程
 *
 * @details 在 host->lock 保护下执行一次插拔检测；若主机声明
 *          MMC_CAP_NEEDS_POLL，则重新启动 1 秒的轮询定时器，形成周期
 *          检测。
 *
 * @param[in] brq 块请求队列（未使用）
 * @param[in] private mmc_host 指针
 */
static void mmc_host_poll(vmm_block_request_queue_t *brq, void *private)
{
    struct mmc_host *host = private;

    vmm_mutex_lock(&host->lock);
    __mmc_detect_card_change(host);
    vmm_mutex_unlock(&host->lock);

    if (host->caps & MMC_CAP_NEEDS_POLL) {
        /* Poll again after 1 seconds */
        vmm_timer_event_start(&host->poll_ev, 1000000000LL);
    }
}

/**
 * @brief 轮询定时器到期回调
 *
 * @details 由定时器事件反查 mmc_host，并把 mmc_host_poll 投递到块请求
 *          队列的工作上下文执行，避免在定时器上下文里操作卡。
 *
 * @param[in] ev 到期的定时器事件
 */
static void mmc_host_poll_event_handler(vmm_timer_event_t *ev)
{
    struct mmc_host *host = container_of(ev, struct mmc_host, poll_ev);

    vmm_block_request_queue_queue_work(host->brq, mmc_host_poll, host);
}

/**
 * @brief 块层读请求处理
 *
 * @details 在 host->lock 保护下调用 __mmc_sd_bread 读取请求的 LBA 与
 *          块数；读出的块数与请求块数一致才算成功。
 *
 * @param[in] brq 块请求队列（未使用）
 * @param[in] r 块请求
 * @param[in] private mmc_host 指针
 *
 * @return VMM_OK 表示全部块读取成功，否则返回 VMM_ERR_IO
 */
static int mmc_block_request_queue_read(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    uint32_t         cnt;
    int              rc   = VMM_OK;
    struct mmc_host *host = private;

    vmm_mutex_lock(&host->lock);
    cnt = __mmc_sd_bread(host, host->card, r->lba, r->bcnt, r->data);

    if (cnt == r->bcnt) {
        rc = VMM_OK;
    } else {
        rc = VMM_ERR_IO;
    }

    vmm_mutex_unlock(&host->lock);

    return rc;
}

/**
 * @brief 块层写请求处理
 *
 * @details 在 host->lock 保护下调用 __mmc_sd_bwrite 写入请求的 LBA 与
 *          块数；写出的块数与请求块数一致才算成功。
 *
 * @param[in] brq 块请求队列（未使用）
 * @param[in] r 块请求
 * @param[in] private mmc_host 指针
 *
 * @return VMM_OK 表示全部块写入成功，否则返回 VMM_ERR_IO
 */
static int mmc_block_request_queue_write(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    uint32_t         cnt;
    int              rc   = VMM_OK;
    struct mmc_host *host = private;

    vmm_mutex_lock(&host->lock);
    cnt = __mmc_sd_bwrite(host, host->card, r->lba, r->bcnt, r->data);

    if (cnt == r->bcnt) {
        rc = VMM_OK;
    } else {
        rc = VMM_ERR_IO;
    }

    vmm_mutex_unlock(&host->lock);

    return rc;
}

/**
 * @brief 块层请求中止处理
 *
 * @details 当前实现为空操作，直接返回成功。
 *
 * @param[in] brq 块请求队列（未使用）
 * @param[in] r 待中止请求（未使用）
 * @param[in] private 私有数据（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int mmc_block_request_queue_abort(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    /* Nothing to do here. */
    return VMM_OK;
}

/**
 * @brief 块层缓存刷新处理
 *
 * @details 当前实现为空操作；MMC 写请求已在写路径中等待完成，无需额外
 *          刷新。
 *
 * @param[in] brq 块请求队列（未使用）
 * @param[in] private 私有数据（未使用）
 */
static void mmc_block_request_queue_flush(vmm_block_request_queue_t *brq, void *private)
{
    /* Nothing to do here. */
}

/**
 * @brief 安排一次延时卡检测
 *
 * @details 启动 host->poll_ev 定时器，在 msecs 毫秒后触发轮询工作项。
 *          GPIO 卡检测中断即通过该接口做消抖后的检测。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] msecs 延时毫秒数
 *
 * @return 定时器启动结果，0 表示成功；host 为空时返回 VMM_ERR_FAIL
 */
int mmc_detect_card_change(struct mmc_host *host, uint64_t msecs)
{
    if (!host) {
        return VMM_ERR_FAIL;
    }

    return vmm_timer_event_start(&host->poll_ev, (uint64_t)msecs * 1000000ULL);
}

VMM_ERR_XPORT_SYMBOL(mmc_detect_card_change);

/**
 * @brief 分配并初始化一个 MMC 主机控制器
 *
 * @details 一次性分配 mmc_host 与 extra 字节私有区并清零；初始化链表
 *          节点、关联设备、槽位互斥与 CD 中断号（置为无效）、轮询定时
 *          器事件（回调为 mmc_host_poll_event_handler）以及主机互斥锁。
 *
 * @param[in] extra 紧随 mmc_host 之后的私有数据字节数
 * @param[in] dev 关联的设备
 *
 * @return 成功返回 host 指针；内存不足返回 NULL
 */
struct mmc_host *mmc_alloc_host(int extra, vmm_device_t *dev)
{
    struct mmc_host *host;

    host = vmm_zalloc(sizeof(struct mmc_host) + extra);

    if (!host) {
        return NULL;
    }

    INIT_LIST_HEAD(&host->link);
    host->dev = dev;

    INIT_MUTEX(&host->slot.lock);
    host->slot.cd_irq = VMM_ERR_INVALID;

    host->brq         = NULL;
    INIT_TIMER_EVENT(&host->poll_ev, mmc_host_poll_event_handler, host);

    INIT_MUTEX(&host->lock);

    return host;
}

VMM_ERR_XPORT_SYMBOL(mmc_alloc_host);

static vmm_block_request_queue_ops_t mmc_rq_ops = {
    .read  = mmc_block_request_queue_read,
    .write = mmc_block_request_queue_write,
    .abort = mmc_block_request_queue_abort,
    .flush = mmc_block_request_queue_flush};

/**
 * @brief 注册 MMC 主机到核心框架
 *
 * @details 校验 host 非空且未注册，补全默认最大块数与 LEGACY 能力，
 *          并按 8 位蕴含 4/1 位、4 位蕴含 1 位的规则展开能力位；若连
 *          1 位都不支持则失败。调用主机 init 回调后，在全局互斥保护下
 *          以 "mmcN" 创建块请求队列并加入主机链表。随后立即尝试挂接
 *          卡（失败视为无卡而忽略），必要时启动 1 秒轮询。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return VMM_OK 表示成功；参数非法、能力不足、init 失败或队列创建
 *         失败时返回相应错误码
 */
int mmc_add_host(struct mmc_host *host)
{
    int  rc;
    char name[32];

    if (!host || host->brq) {
        return VMM_ERR_FAIL;
    }

    if (!host->b_max) {
        host->b_max = CONFIG_SYS_MMC_MAX_BLK_COUNT;
    }

    /* We assume that MMC host always supports SD/MMC legacy modes */
    host->caps |= MMC_CAP_MODE_LEGACY;

    if (host->caps & MMC_CAP_MODE_8BIT) {
        /* 8-bit mode imply 4-bit and 1-bit modes are available. */
        host->caps |= MMC_CAP_MODE_4BIT;
        host->caps |= MMC_CAP_MODE_1BIT;
    } else if (host->caps & MMC_CAP_MODE_4BIT) {
        /* 4-bit mode imply 1-bit mode is available. */
        host->caps |= MMC_CAP_MODE_1BIT;
    } else if (!(host->caps & MMC_CAP_MODE_1BIT)) {
        /* MMC host must atleast provide 1-bit mode */
        return VMM_ERR_INVALID;
    }

    if (host->ops.init) {
        rc = host->ops.init(host, 0);

        if (rc) {
            return rc;
        }
    }

    vmm_mutex_lock(&mmc_host_list_mutex);

    vmm_snprintf(name, 32, "mmc%d", mmc_host_count);
    host->brq = vmm_block_request_queue_create(name, 128, FALSE, &mmc_rq_ops, host);

    if (!host->brq) {
        vmm_mutex_unlock(&mmc_host_list_mutex);
        return VMM_ERR_FAIL;
    }

    host->host_num = mmc_host_count;
    mmc_host_count++;
    list_add_tail(&host->link, &mmc_host_list);

    vmm_mutex_unlock(&mmc_host_list_mutex);

    /* Make an attempt to detect mmc card
     * Note: If it fails then it means there is not card connected so
     * we ignore failures.
     */
    vmm_mutex_lock(&host->lock);
    __mmc_detect_card_inserted(host);
    vmm_mutex_unlock(&host->lock);

    /* Start polling timer event if required */
    if (host->caps & MMC_CAP_NEEDS_POLL) {
        vmm_timer_event_start(&host->poll_ev, 1000000000LL);
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(mmc_add_host);

/**
 * @brief 从核心框架注销 MMC 主机
 *
 * @details host 为空或未注册时直接返回；否则停止轮询定时器，在
 *          host->lock 下卸载当前卡，再在全局互斥保护下从链表移除、
 *          计数减一并销毁块请求队列。
 *
 * @param[in] host MMC 主机控制器
 */
void mmc_remove_host(struct mmc_host *host)
{
    if (!host || !host->brq) {
        return;
    }

    vmm_timer_event_stop(&host->poll_ev);

    vmm_mutex_lock(&host->lock);
    __mmc_detect_card_removed(host);
    vmm_mutex_unlock(&host->lock);

    vmm_mutex_lock(&mmc_host_list_mutex);

    list_del(&host->link);
    mmc_host_count--;

    vmm_block_request_queue_destroy(host->brq);
    host->brq = NULL;

    vmm_mutex_unlock(&mmc_host_list_mutex);
}

VMM_ERR_XPORT_SYMBOL(mmc_remove_host);

/**
 * @brief 释放 MMC 主机控制器内存
 *
 * @details host 为空时直接返回；否则调用 vmm_free 释放。调用前应先
 *          通过 mmc_remove_host 完成注销。
 *
 * @param[in] host MMC 主机控制器
 */
void mmc_free_host(struct mmc_host *host)
{
    if (!host) {
        return;
    }

    vmm_free(host);
}

VMM_ERR_XPORT_SYMBOL(mmc_free_host);

/**
 * @brief 核心模块初始化入口
 *
 * @details 向设备模型注册 sdio 总线；注册失败时打印错误并返回。
 *
 * @return 注册结果，VMM_OK 表示成功
 */
static int __init mmc_core_init(void)
{
    int rc;

    rc = vmm_device_driver_register_bus(&sdio_bus_type);

    if (rc) {
        vmm_printf("sdio bus register failed (%d)\n", rc);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit mmc_core_exit(void)
{
    int rc;

    rc = vmm_device_driver_unregister_bus(&sdio_bus_type);

    if (rc) {
        vmm_printf("sdio bus un-register failed (%d)\n", rc);
    }

    return;
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
