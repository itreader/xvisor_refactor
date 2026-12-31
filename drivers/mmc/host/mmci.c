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
 * @file mmci.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM PrimeCell MultiMedia Card Interface - PL180
 *
 * The source has been largely adapted from u-boot:
 * drivers/mmc/arm_pl180_mmci.c
 *
 * ARM PrimeCell MultiMedia Card Interface - PL180
 *
 * Copyright (C) ST-Ericsson SA 2010
 *
 * Author: Ulf Hansson <ulf.hansson@stericsson.com>
 * Author: Martin Lundholm <martin.xa.lundholm@stericsson.com>
 * Ported to drivers/mmc/ by: Matt Waddel <matt.waddel@linaro.org>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mmc/mmc_core.h>
#include <libs/bitops.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_platform.h>

#include <linux/amba/bus.h>

#include "mmci.h"

#define MODULE_DESC      "PL180 MMCI Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      mmci_driver_init
#define MODULE_EXIT      mmci_driver_exit

#undef MMCI_DEBUG

#ifdef MMCI_DEBUG
#define debug(x...) vmm_printf(x)
#else
#define debug(x...)
#endif

/**
 * @brief 轮询等待命令发送完成并检查错误
 *
 * @details 依据命令是否有响应选择等待 CMDREND 或 CMDSENT，同时始终
 *          监视 CTIMEOUT 与 CCRCFAIL。检测到任一状态后写 status_clear
 *          清除这些位；若为超时返回 TIMEDOUT，若为 CRC 失败且命令要求
 *          CRC 校验则返回 ILSEQ。成功且有响应时读取 4 个响应寄存器。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in,out] cmd 命令描述，成功时写回 response[]
 *
 * @return VMM_OK 表示成功，VMM_ERR_TIMEDOUT 表示超时，VMM_ERR_ILSEQ
 *         表示响应 CRC 错误
 */
static int mmci_wait_for_command_end(struct mmc_host *mmc, struct mmc_cmd *cmd)
{
    uint32_t          hoststatus, statusmask;
    struct mmci_host *host = mmc_private(mmc);

    statusmask             = SDI_STA_CTIMEOUT | SDI_STA_CCRCFAIL;

    if ((cmd->resp_type & MMC_RSP_PRESENT)) {
        statusmask |= SDI_STA_CMDREND;
    } else {
        statusmask |= SDI_STA_CMDSENT;
    }

    do {
        hoststatus = vmm_readl(&host->base->status) & statusmask;
    } while (!hoststatus);

    vmm_writel(statusmask, &host->base->status_clear);

    if (hoststatus & SDI_STA_CTIMEOUT) {
        debug("%s: CMD%d time out\n", __func__, cmd->cmdidx);
        return VMM_ERR_TIMEDOUT;
    } else if ((hoststatus & SDI_STA_CCRCFAIL) && (cmd->resp_type & MMC_RSP_CRC)) {
        vmm_printf("%s: CMD%d CRC error\n", __func__, cmd->cmdidx);
        return VMM_ERR_ILSEQ;
    }

    if (cmd->resp_type & MMC_RSP_PRESENT) {
        cmd->response[0] = vmm_readl(&host->base->response0);
        cmd->response[1] = vmm_readl(&host->base->response1);
        cmd->response[2] = vmm_readl(&host->base->response2);
        cmd->response[3] = vmm_readl(&host->base->response3);
        debug(
            "%s: CMD%d response[0]:0x%08X, response[1]:0x%08X, "
            "response[2]:0x%08X, response[3]:0x%08X\n",
            __func__, cmd->cmdidx, cmd->response[0], cmd->response[1], cmd->response[2], cmd->response[3]);
    }

    return VMM_OK;
}

/**
 * @brief 向 PL180 发送一条命令
 *
 * @details 组装命令字：命令索引、CPSMEN 使能位，有响应时置 WAITRESP，
 *          期望 136 位长响应时再置 LONGRESP。写参数后延时
 *          COMMAND_REG_DELAY 再写命令寄存器，然后等待完成。成功后按
 *          命令类型做后续处理：CMD2 之后把 RCA 置为 10，CMD3 之后关闭
 *          开漏输出改用推挽驱动。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in,out] cmd 待发送命令，成功时填回响应
 *
 * @return 命令发送结果，0 表示成功
 */
static int mmci_command(struct mmc_host *mmc, struct mmc_cmd *cmd)
{
    int               result;
    uint32_t          sdi_cmd, sdi_pwr;
    struct mmci_host *host = mmc_private(mmc);

    sdi_cmd                = ((cmd->cmdidx & SDI_CMD_CMDINDEX_MASK) | SDI_CMD_CPSMEN);

    if (cmd->resp_type) {
        sdi_cmd |= SDI_CMD_WAITRESP;

        if (cmd->resp_type & MMC_RSP_136) {
            sdi_cmd |= SDI_CMD_LONGRESP;
        }
    }

    vmm_writel((uint32_t)cmd->cmdarg, &host->base->argument);
    vmm_udelay(COMMAND_REG_DELAY);
    vmm_writel(sdi_cmd, &host->base->command);
    result = mmci_wait_for_command_end(mmc, cmd);

    /* After CMD2 set RCA to a none zero value. */
    if ((result == 0) && (cmd->cmdidx == MMC_CMD_ALL_SEND_CID)) {
        mmc->card->rca = 10;
    }

    /* After CMD3 open drain is switched off and push pull is used. */
    if ((result == 0) && (cmd->cmdidx == MMC_CMD_SET_RELATIVE_ADDR)) {
        sdi_pwr = vmm_readl(&host->base->power) & ~SDI_PWR_OPD;
        vmm_writel(sdi_pwr, &host->base->power);
    }

    return result;
}

/**
 * @brief 从 FIFO 读取接收数据
 *
 * @details 只要还没出现错误且剩余长度不少于一个字，就在 RXDAVL 有效
 *          时从 FIFO 取一个字。数据取完后进入第二阶段，等待
 *          DBCKEND/DTIMEOUT/DCRCFAIL/RXOVERR 之一。随后按状态返回
 *          超时、CRC 错误或 FIFO 溢出错误；正常时清除全部中断状态位，
 *          若仍有未读完的字节则报告 IO 错误。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[out] dest 接收缓冲区
 * @param[in] blkcount 块数
 * @param[in] blksize 块大小（字节）
 *
 * @return VMM_OK 表示成功；否则为 TIMEDOUT、ILSEQ 或 IO 错误
 */
static int mmci_read_bytes(struct mmc_host *mmc, uint32_t *dest, uint32_t blkcount, uint32_t blksize)
{
    uint32_t         *tempbuff  = dest;
    uint64_t          xfercount = (uint64_t)blkcount * blksize;
    struct mmci_host *host      = mmc_private(mmc);
    uint32_t          status, status_err;

    debug("%s: read_bytes: blkcount=%u blksize=%u\n", __func__, blkcount, blksize);

    status     = vmm_readl(&host->base->status);
    status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_RXOVERR);

    while ((!status_err) && (xfercount >= sizeof(uint32_t))) {
        if (status & SDI_STA_RXDAVL) {
            *(tempbuff) = vmm_readl(&host->base->fifo);
            tempbuff++;
            xfercount -= sizeof(uint32_t);
        }

        status     = vmm_readl(&host->base->status);
        status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_RXOVERR);
    }

    status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_DBCKEND | SDI_STA_RXOVERR);

    while (!status_err) {
        status     = vmm_readl(&host->base->status);
        status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_DBCKEND | SDI_STA_RXOVERR);
    }

    if (status & SDI_STA_DTIMEOUT) {
        vmm_printf(
            "%s: Read data timed out, "
            "xfercount: %llu, status: 0x%08X\n",
            __func__, xfercount, status);
        return VMM_ERR_TIMEDOUT;
    } else if (status & SDI_STA_DCRCFAIL) {
        vmm_printf("%s: Read data bytes CRC error: 0x%x\n", __func__, status);
        return VMM_ERR_ILSEQ;
    } else if (status & SDI_STA_RXOVERR) {
        vmm_printf("%s: Read data RX overflow error\n", __func__);
        return VMM_ERR_IO;
    }

    vmm_writel(SDI_ICR_MASK, &host->base->status_clear);

    if (xfercount) {
        vmm_printf("%s: Read data error, xfercount: %llu\n", __func__, xfercount);
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 向 FIFO 写入待发送数据
 *
 * @details 在无错误且仍有数据时，若 TXFIFOBW 表明 FIFO 可写，则剩余
 *          数据足够一个突发时按 SDI_FIFO_BURST_SIZE 个字批量写入，
 *          否则逐字写入。数据写完后等待 DBCKEND/DTIMEOUT/DCRCFAIL，
 *          按状态返回超时或 CRC 错误；正常时清除中断状态位，若仍有
 *          剩余字节则报告 IO 错误。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in] src 发送缓冲区
 * @param[in] blkcount 块数
 * @param[in] blksize 块大小（字节）
 *
 * @return VMM_OK 表示成功；否则为 TIMEDOUT、ILSEQ 或 IO 错误
 */
static int mmci_write_bytes(struct mmc_host *mmc, uint32_t *src, uint32_t blkcount, uint32_t blksize)
{
    int               i;
    uint32_t         *tempbuff  = src;
    uint64_t          xfercount = (uint64_t)blkcount * blksize;
    struct mmci_host *host      = mmc_private(mmc);
    uint32_t          status, status_err;

    debug("%s: write_bytes: blkcount=%u blksize=%u\n", __func__, blkcount, blksize);

    status     = vmm_readl(&host->base->status);
    status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT);

    while (!status_err && xfercount) {
        if (status & SDI_STA_TXFIFOBW) {
            if (xfercount >= SDI_FIFO_BURST_SIZE * sizeof(uint32_t)) {
                for (i = 0; i < SDI_FIFO_BURST_SIZE; i++) {
                    vmm_writel(*(tempbuff + i), &host->base->fifo);
                }

                tempbuff += SDI_FIFO_BURST_SIZE;
                xfercount -= SDI_FIFO_BURST_SIZE * sizeof(uint32_t);
            } else {
                while (xfercount >= sizeof(uint32_t)) {
                    vmm_writel(*(tempbuff), &host->base->fifo);
                    tempbuff++;
                    xfercount -= sizeof(uint32_t);
                }
            }
        }

        status     = vmm_readl(&host->base->status);
        status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT);
    }

    status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_DBCKEND);

    while (!status_err) {
        status     = vmm_readl(&host->base->status);
        status_err = status & (SDI_STA_DCRCFAIL | SDI_STA_DTIMEOUT | SDI_STA_DBCKEND);
    }

    if (status & SDI_STA_DTIMEOUT) {
        vmm_printf(
            "%s: Write data timed out, "
            "xfercount:%llu,status:0x%08X\n",
            __func__, xfercount, status);
        return VMM_ERR_TIMEDOUT;
    } else if (status & SDI_STA_DCRCFAIL) {
        vmm_printf("%s: Write data CRC error\n", __func__);
        return VMM_ERR_ILSEQ;
    }

    vmm_writel(SDI_ICR_MASK, &host->base->status_clear);

    if (xfercount) {
        vmm_printf("%s: Write data error, xfercount:%llu", __func__, xfercount);
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 执行一次带数据的命令传输
 *
 * @details 先按控制器版本设置块长：v1 写 log2(blocksize) 到 DBLKSIZE，
 *          v2 直接写字节数到 DBLOCKSIZE。置数据使能与 busy 模式，写入
 *          超时与数据长度。读方向先设 DTDIR_IN 再发命令，命令成功后
 *          从 FIFO 收数据；写方向先发命令再启动数据通道并写 FIFO。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in,out] cmd 命令
 * @param[in] data 数据传输描述
 *
 * @return VMM_OK 表示成功，否则为命令或数据阶段的错误码
 */
static int mmci_data_transfer(struct mmc_host *mmc, struct mmc_cmd *cmd, struct mmc_data *data)
{
    int               error     = VMM_ERR_TIMEDOUT;
    struct mmci_host *host      = mmc_private(mmc);
    uint32_t          blksz     = 0;
    uint32_t          data_ctrl = 0;
    uint32_t          data_len  = (uint32_t)(data->blocks * data->blocksize);

    if (!host->version2) {
        blksz = (ffs(data->blocksize) - 1);
        data_ctrl |= ((blksz << 4) & SDI_DCTRL_DBLKSIZE_MASK);
    } else {
        blksz = data->blocksize;
        data_ctrl |= (blksz << SDI_DCTRL_DBLOCKSIZE_V2_SHIFT);
    }

    data_ctrl |= SDI_DCTRL_DTEN | SDI_DCTRL_BUSYMODE;

    vmm_writel(SDI_DTIMER_DEFAULT, &host->base->datatimer);
    vmm_writel(data_len, &host->base->datalength);
    vmm_udelay(DATA_REG_DELAY);

    if (data->flags & MMC_DATA_READ) {
        data_ctrl |= SDI_DCTRL_DTDIR_IN;
        vmm_writel(data_ctrl, &host->base->datactrl);

        error = mmci_command(mmc, cmd);

        if (error) {
            return error;
        }

        error = mmci_read_bytes(mmc, (uint32_t *)data->dest, (uint32_t)data->blocks, (uint32_t)data->blocksize);
    } else if (data->flags & MMC_DATA_WRITE) {
        error = mmci_command(mmc, cmd);

        if (error) {
            return error;
        }

        vmm_writel(data_ctrl, &host->base->datactrl);
        error = mmci_write_bytes(mmc, (uint32_t *)data->src, (uint32_t)data->blocks, (uint32_t)data->blocksize);
    }

    return error;
}

/**
 * @brief 主机请求入口
 *
 * @details 有数据时走 mmci_data_transfer，否则只发送命令。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in,out] cmd 命令
 * @param[in] data 数据传输描述，可为 NULL
 *
 * @return 0 表示成功，否则为底层错误码
 */
static int mmci_request(struct mmc_host *mmc, struct mmc_cmd *cmd, struct mmc_data *data)
{
    if (data) {
        return mmci_data_transfer(mmc, cmd, data);
    } else {
        return mmci_command(mmc, cmd);
    }
}

/**
 * @brief 设置总线时钟与位宽
 *
 * @details 时钟部分：目标频率达到或超过 f_max 时直接取 f_max，
 *          否则按 clock_in/ios->clock - 2 估算分频值，再逐次增大分频
 *          使实际频率不超过目标，最后夹到硬件分频位宽范围并把实际
 *          频率写回 ios->clock（分频值 + 2 为实际除数）。位宽部分支持
 *          1/4/8 位，非法值只打印错误并沿用原设置。最后写时钟寄存器
 *          并延时等待生效。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in,out] ios 总线参数，时钟字段会被改写为实际值
 *
 * @return 恒返回 0
 */
static int mmci_set_ios(struct mmc_host *mmc, struct mmc_ios *ios)
{
    struct mmci_host *host = mmc_private(mmc);
    uint32_t          sdi_clockcr;

    sdi_clockcr = vmm_readl(&host->base->clock);

    /* Ramp up the clock rate */
    if (ios->clock) {
        uint32_t clkdiv = 0;
        uint32_t tmp_clock;

        if (ios->clock >= mmc->f_max) {
            clkdiv     = 0;
            ios->clock = mmc->f_max;
        } else {
            clkdiv = udiv32(host->clock_in, ios->clock) - 2;
        }

        tmp_clock = udiv32(host->clock_in, (clkdiv + 2));

        while (tmp_clock > ios->clock) {
            clkdiv++;
            tmp_clock = udiv32(host->clock_in, (clkdiv + 2));
        }

        if (clkdiv > SDI_CLKCR_CLKDIV_MASK) {
            clkdiv = SDI_CLKCR_CLKDIV_MASK;
        }

        tmp_clock  = udiv32(host->clock_in, (clkdiv + 2));
        ios->clock = tmp_clock;
        sdi_clockcr &= ~(SDI_CLKCR_CLKDIV_MASK);
        sdi_clockcr |= clkdiv;
    }

    /* Set the bus width */
    if (ios->bus_width) {
        uint32_t buswidth = 0;

        switch (ios->bus_width) {
            case 1:
                buswidth |= SDI_CLKCR_WIDBUS_1;
                break;

            case 4:
                buswidth |= SDI_CLKCR_WIDBUS_4;
                break;

            case 8:
                buswidth |= SDI_CLKCR_WIDBUS_8;
                break;

            default:
                vmm_printf("%s: Invalid bus width: %d\n", __func__, ios->bus_width);
                break;
        }

        sdi_clockcr &= ~(SDI_CLKCR_WIDBUS_MASK);
        sdi_clockcr |= buswidth;
    }

    vmm_writel(sdi_clockcr, &host->base->clock);
    vmm_udelay(CLK_CHANGE_DELAY);

    return 0;
}

/**
 * @brief 卡初始化阶段设置电源寄存器
 *
 * @details 枚举阶段 MMCI 使用开漏驱动，因此直接写入探测时由设备
 *          数据决定的初始电源值 pwr_init。
 *
 * @param[in] mmc MMC 主机控制器
 * @param[in] card 正在初始化的卡（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int mmci_init_card(struct mmc_host *mmc, struct mmc_card *card)
{
    struct mmci_host *host = mmc_private(mmc);

    /* MMCI uses open drain drivers in the enumeration phase */
    vmm_writel(host->pwr_init, &host->base->power);

    return VMM_OK;
}

/**
 * @brief 命令中断处理函数
 *
 * @details 当前实现不使用中断（驱动采用轮询方式），因此只返回已处理；
 *          注册它是为了占用并在卸载时释放该中断线。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的数据（未使用）
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t mmci_cmd_irq_handler(int irq_no, void *dev)
{
    /* FIXME: For now, we don't use interrupt */

    return VMM_IRQ_HANDLED;
}

/**
 * @brief PIO 中断处理函数
 *
 * @details 当前实现不使用中断（驱动采用轮询方式），因此只返回已处理。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的数据（未使用）
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t mmci_pio_irq_handler(int irq_no, void *dev)
{
    /* FIXME: For now, we don't use interrupt */

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 探测并注册 PL180 MMCI 主机控制器
 *
 * @details 先匹配设备 ID 以取得型号相关的参数数组，分配 host 后映射
 *          寄存器，解析并注册命令中断；若存在第二路中断则再注册 PIO
 *          中断并把 singleirq 置 0。随后从 devid->data 中取出电源、
 *          分频、电压、能力、输入时钟、最小/最大时钟、最大块数与版本
 *          标志，写入初始电源与分频，屏蔽全部中断，并填充 mmc_host 的
 *          能力与 ops（send_cmd/set_ios/init_card 有效，卡检测与写保护
 *          为空）。注册成功后把 mmc 存入 dev->private。
 *
 * @param[in] dev 匹配 "arm,pl180" 或 "arm,pl180v2" 的设备
 *
 * @return VMM_OK 表示成功；匹配、分配、映射、中断注册或注册主机失败
 *         时返回相应错误码
 */
static int mmci_driver_probe(vmm_device_t *dev)
{
    int                                  rc;
    uint32_t                             sdi;
    virtual_addr_t                       base;
    physical_addr_t                      basepa;
    struct mmc_host                     *mmc;
    struct mmci_host                    *host;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        rc = VMM_ERR_NODEV;
        goto free_nothing;
    }

    mmc = mmc_alloc_host(sizeof(struct mmci_host), dev);

    if (!mmc) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    host = mmc_private(mmc);

    rc   = vmm_device_tree_request_regmap(dev->of_node, &base, 0, "PL180 MMCI");

    if (rc) {
        goto free_host;
    }

    host->base = (struct sdi_registers *)base;

    host->irq0 = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!host->irq0) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(host->irq0, dev->name, mmci_cmd_irq_handler, mmc))) {
        goto free_reg;
    }

    host->irq1 = vmm_device_tree_irq_parse_map(dev->of_node, 1);

    if (host->irq1) {
        if ((rc = vmm_host_irq_register(host->irq1, dev->name, mmci_pio_irq_handler, mmc))) {
            goto free_irq0;
        }

        host->singleirq = 0;
    } else {
        host->singleirq = 1;
    }

    /* Retrive matching data */
    host->pwr_init    = ((const uint32_t *)devid->data)[0];
    host->clkdiv_init = ((const uint32_t *)devid->data)[1];
    host->voltages    = ((const uint32_t *)devid->data)[2];
    host->caps        = ((const uint32_t *)devid->data)[3];
    host->clock_in    = ((const uint32_t *)devid->data)[4];
    host->clock_min   = ((const uint32_t *)devid->data)[5];
    host->clock_max   = ((const uint32_t *)devid->data)[6];
    host->b_max       = ((const uint32_t *)devid->data)[7];
    host->version2    = ((const uint32_t *)devid->data)[8];

    /* Initialize power and clock divider */
    vmm_writel(host->pwr_init, &host->base->power);
    vmm_writel(host->clkdiv_init, &host->base->clock);
    vmm_udelay(CLK_CHANGE_DELAY);

    /* Disable interrupts */
    sdi = vmm_readl(&host->base->mask0) & ~SDI_MASK0_MASK;
    vmm_writel(sdi, &host->base->mask0);

    /* Setup mmc host configuration */
    mmc->caps          = host->caps;
    mmc->voltages      = host->voltages;
    mmc->f_min         = host->clock_min;
    mmc->f_max         = host->clock_max;
    mmc->b_max         = host->b_max;

    /* Setup mmc host operations */
    mmc->ops.send_cmd  = mmci_request;
    mmc->ops.set_ios   = mmci_set_ios;
    mmc->ops.init_card = mmci_init_card;
    mmc->ops.get_cd    = NULL;
    mmc->ops.get_wp    = NULL;

    /* Print mmc host banner */
    vmm_device_tree_regaddr(dev->of_node, &basepa, 0);
    vmm_linfo(
        dev->name, "PL%03x manf %x rev%u at 0x%08llx irq %d,%d (pio)\n", amba_part(dev), amba_manf(dev), amba_rev(dev), (uint64_t)basepa, host->irq0,
        host->irq1);

    /* Add mmc host */
    rc = mmc_add_host(mmc);

    if (rc) {
        vmm_lerror(dev->name, "MMC add host failed (error %d)\n", rc);
        goto free_irq1;
    }

    dev->private = mmc;

    return VMM_OK;

free_irq1:

    if (!host->singleirq) {
        vmm_host_irq_unregister(host->irq1, mmc);
    }

free_irq0:
    vmm_host_irq_unregister(host->irq0, mmc);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)host->base, 0);
free_host:
    mmc_free_host(mmc);
free_nothing:
    return rc;
}

/**
 * @brief 卸载 PL180 MMCI 主机控制器
 *
 * @details mmc 与私有数据均有效时，先移除主机，再清零屏蔽、命令与
 *          数据控制寄存器以停止控制器，随后按需注销 PIO 中断、注销
 *          命令中断、释放寄存器映射与 host 内存，最后清空 dev->private。
 *
 * @param[in] dev 已绑定的设备
 *
 * @return 恒返回 VMM_OK
 */
static int mmci_driver_remove(vmm_device_t *dev)
{
    struct mmc_host  *mmc  = dev->private;
    struct mmci_host *host = mmc_private(mmc);

    if (mmc && host) {
        mmc_remove_host(mmc);

        vmm_writel(0, &host->base->mask0);
        vmm_writel(0, &host->base->mask1);
        vmm_writel(0, &host->base->command);
        vmm_writel(0, &host->base->datactrl);

        if (!host->singleirq) {
            vmm_host_irq_unregister(host->irq1, mmc);
        }

        vmm_host_irq_unregister(host->irq0, mmc);
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)host->base, 0);
        mmc_free_host(mmc);
        dev->private = NULL;
    }

    return VMM_OK;
}

static uint32_t mmci_v1[] = {
    INIT_PWR,                                        /* pwr_init */
    SDI_CLKCR_CLKDIV_INIT_V1 | SDI_CLKCR_CLKEN,      /* clkdiv_init */
    VOLTAGE_WINDOW_MMC,                              /* voltages */
    MMC_CAP_MODE_4BIT,                               /* caps */
    ARM_MCLK,                                        /* clock_in */
    ARM_MCLK / (2 * (SDI_CLKCR_CLKDIV_INIT_V1 + 1)), /* clock_min */
    6250000,                                         /* clock_max */
    128,                                             /* b_max */
    0,                                               /* version2 */
};

static uint32_t mmci_v2[] = {
    SDI_PWR_OPD | SDI_PWR_PWRCTRL_ON,                               /* pwr_init */
    SDI_CLKCR_CLKDIV_INIT_V2 | SDI_CLKCR_CLKEN | SDI_CLKCR_HWFC_EN, /* clkdiv_init */
    VOLTAGE_WINDOW_MMC,                                             /* voltages */
    MMC_CAP_MODE_8BIT | MMC_CAP_MODE_HS | MMC_CAP_MODE_HS_52MHz,    /* caps */
    ARM_MCLK,                                                       /* clock_in */
    ARM_MCLK / (2 + SDI_CLKCR_CLKDIV_INIT_V2),                      /* clock_min */
    ARM_MCLK / 2,                                                   /* clock_max */
    128,                                                            /* b_max */
    1,                                                              /* version2 */
};

static struct vmm_device_tree_nodeid mmci_devid_table[] = {
    {.compatible = "arm,pl180", .data = &mmci_v1},
    {.compatible = "arm,pl180v2", .data = &mmci_v2},
    {/* end of list */},
};

static vmm_driver_t mmci_driver = {
    .name        = "pl180_mmci",
    .match_table = mmci_devid_table,
    .probe       = mmci_driver_probe,
    .remove      = mmci_driver_remove,
};

/**
 * @brief 驱动模块初始化入口
 *
 * @details 向设备模型注册 mmci_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */
static int __init mmci_driver_init(void)
{
    return vmm_device_driver_register_driver(&mmci_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit mmci_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&mmci_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
