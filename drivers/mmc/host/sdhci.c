/**
 * Copyright (c) 2013 Anup Patel.
 * All rights reserved.
 *
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski to add the card detection and write
 * protect checking support from a pin or the SDHCI controller register.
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
 * @file sdhci.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Secure Digital Host Controller Interface driver framework
 *
 * The source has been largely adapted from u-boot:
 * drivers/mmc/sdhci.c
 *
 * Copyright 2011, Marvell Semiconductor Inc.
 * Lei Wen <leiwen@marvell.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mmc/sdhci.h>
#include <drv/mmc/slot-gpio.h>
#include <libs/bitops.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC        "SDHCI Driver"
#define MODULE_AUTHOR      "Anup Patel"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   (SDHCI_IPRIORITY)
#define MODULE_INIT        sdhci_module_init
#define MODULE_EXIT        sdhci_module_exit

#define SDHCI_SAMPLE_COUNT 5
#define SDHCI_DMA_MAX_BUF  (16 * 1024)

/**
 * @brief 同时清除并置位 SDHCI 的中断使能与信号使能位
 * @details 读改写 SDHCI_INT_ENABLE 与 SDHCI_SIGNAL_ENABLE 两个寄存器：
 *          先按 clear 掩码清零，再按 set 掩码置位。前者决定控制器是否
 *          记录中断状态，后者决定是否向主机输出中断信号。
 * @param[in] host SDHCI 主机
 * @param[in] clear 需要清除的中断位掩码
 * @param[in] set 需要置位的中断位掩码
 * @return 无
 */
static void sdhci_clear_set_irqs(struct sdhci_host *host, uint32_t clear, uint32_t set)
{
    uint32_t ier;

    ier = sdhci_readl(host, SDHCI_INT_ENABLE);
    ier &= ~clear;
    ier |= set;
    sdhci_writel(host, ier, SDHCI_INT_ENABLE);

    ier = sdhci_readl(host, SDHCI_SIGNAL_ENABLE);
    ier &= ~clear;
    ier |= set;
    sdhci_writel(host, ier, SDHCI_SIGNAL_ENABLE);
}

/**
 * @brief 使能（解除屏蔽）指定的 SDHCI 中断
 * @details 以 clear 为 0、set 为 irqs 调用 sdhci_clear_set_irqs。
 * @param[in] host SDHCI 主机
 * @param[in] irqs 需要使能的中断位掩码
 * @return 无
 */
static void sdhci_unmask_irqs(struct sdhci_host *host, uint32_t irqs)
{
    sdhci_clear_set_irqs(host, 0, irqs);
}

/**
 * @brief 屏蔽指定的 SDHCI 中断
 * @details 以 clear 为 irqs、set 为 0 调用 sdhci_clear_set_irqs。
 * @param[in] host SDHCI 主机
 * @param[in] irqs 需要屏蔽的中断位掩码
 * @return 无
 */
static void sdhci_mask_irqs(struct sdhci_host *host, uint32_t irqs)
{
    sdhci_clear_set_irqs(host, irqs, 0);
}

/**
 * @brief 使能或关闭 SDHCI 原生插拔卡检测中断
 * @details 带 SDHCI_QUIRK_BROKEN_CARD_DETECTION 的主机直接返回。否则读取
 *          当前卡存在状态：卡在位时关注“拔出”中断，卡不在位时关注
 *          “插入”中断，再按 enable 决定使能还是屏蔽该中断。
 * @param[in] host SDHCI 主机
 * @param[in] enable 非 0 表示使能插拔检测，0 表示屏蔽
 * @return 无
 */
static void sdhci_set_card_detection(struct sdhci_host *host, bool enable)
{
    uint32_t present, irqs;

    if (host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) {
        return;
    }

    present = sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT;
    irqs    = present ? SDHCI_INT_CARD_REMOVE : SDHCI_INT_CARD_INSERT;

    if (enable) {
        sdhci_unmask_irqs(host, irqs);
    } else {
        sdhci_mask_irqs(host, irqs);
    }
}

/**
 * @brief 使能 SDHCI 原生插拔卡检测中断
 * @details 以 enable 为真调用 sdhci_set_card_detection。
 * @param[in] host SDHCI 主机
 * @return 无
 */
static void sdhci_enable_card_detection(struct sdhci_host *host)
{
    sdhci_set_card_detection(host, TRUE);
}

#if 0
/**
 * @brief 关闭 SDHCI 原生插拔卡检测中断
 * @details 以 enable 为假调用 sdhci_set_card_detection。该函数当前位于
 *          \#if 0 条件编译块中，未被编译进目标文件。
 * @param[in] host SDHCI 主机
 * @return 无
 */
static void sdhci_disable_card_detection(struct sdhci_host *host)
{
    sdhci_set_card_detection(host, FALSE);
}
#endif

/**
 * @brief 按指定掩码复位 SDHCI 控制器
 * @details 带 SDHCI_QUIRK_NO_CARD_NO_RESET 的主机在卡不在位时直接返回。
 *          否则把 mask 写入 SDHCI_SOFTWARE_RESET，并最多等待 100 ms
 *          （100 次 1 ms 延时）直到对应复位位自动清零；超时仅打印错误
 *          并返回，不向上层报告失败。
 * @param[in] host SDHCI 主机
 * @param[in] mask 复位类型掩码，如 SDHCI_RESET_ALL、SDHCI_RESET_CMD 等
 * @return 无
 * @note 复位超时仅打印日志不上报错误，属代码现状，本批仅登记不改。
 */
static void sdhci_reset(struct sdhci_host *host, uint8_t mask)
{
    uint32_t timeout;

    if (host->quirks & SDHCI_QUIRK_NO_CARD_NO_RESET) {
        if (!(sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT)) {
            return;
        }
    }

    /* Wait max 100 ms */
    timeout = 100;
    sdhci_writeb(host, mask, SDHCI_SOFTWARE_RESET);

    while (sdhci_readb(host, SDHCI_SOFTWARE_RESET) & mask) {
        if (timeout == 0) {
            vmm_printf("%s: Reset 0x%x never completed.\n", __func__, mask);
            return;
        }

        timeout--;
        vmm_udelay(1000);
    }
}

/**
 * @brief 初始化 SDHCI 控制器
 * @details soft 非 0 时只复位命令与数据通路，否则执行全复位。随后把
 *          SDHCI_INT_ENABLE 设为命令与数据中断集合；若控制器支持 SDMA，
 *          则只向主机信号使能命令中断，数据完成由 DMA 中断通知；不支持
 *          SDMA 时信号使能保持全屏蔽，改由 PIO 轮询。
 * @param[in] mmc 对应的 MMC 主机
 * @param[in] soft 非 0 表示软复位（仅命令与数据通路）
 * @return 始终返回 VMM_OK
 */
static int sdhci_init(struct mmc_host *mmc, int soft)
{
    struct sdhci_host *host = mmc_private(mmc);

    if (soft) {
        sdhci_reset(host, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
    } else {
        sdhci_reset(host, SDHCI_RESET_ALL);
    }

    /* Enable only interrupts served by the SD controller */
    sdhci_writel(host, SDHCI_INT_DATA_MASK | SDHCI_INT_CMD_MASK, SDHCI_INT_ENABLE);

    if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
        /* Mask all sdhci interrupt sources, except commands */
        sdhci_writel(host, SDHCI_INT_CMD_MASK, SDHCI_SIGNAL_ENABLE);
    } else {
        /* Mask all sdhci interrupt sources */
        sdhci_writel(host, 0x0, SDHCI_SIGNAL_ENABLE);
    }

    return 0;
}

/**
 * @brief 从控制器读取命令响应并写入命令结构
 * @details 136 位长响应存放在 4 个响应寄存器中，且 CRC 已被剥离，需要
 *          逐字左移 8 位，并把前一个寄存器的最高字节拼到低 8 位；短响应
 *          则直接读取第一个响应寄存器。
 * @param[in] host SDHCI 主机
 * @param[out] cmd 用于存放响应数据的命令结构
 * @return 无
 */
static void sdhci_cmd_done(struct sdhci_host *host, struct mmc_cmd *cmd)
{
    int i;

    if (cmd->resp_type & MMC_RSP_136) {
        /* CRC is stripped so we need to do some shifting. */
        for (i = 0; i < 4; i++) {
            cmd->response[i] = sdhci_readl(host, SDHCI_RESPONSE + (3 - i) * 4) << 8;

            if (i != 3) {
                cmd->response[i] |= sdhci_readb(host, SDHCI_RESPONSE + (3 - i) * 4 - 1);
            }
        }
    } else {
        cmd->response[0] = sdhci_readl(host, SDHCI_RESPONSE);
    }
}

/**
 * @brief 等待 SDMA 数据传输完成
 * @details 以 100000000 为超时值等待 host->wait_dma 完成量，数据中断处理
 *          函数会将其完成。若等待超时则打印日志并返回超时错误，其他
 *          返回值一律被转换为 VMM_OK。
 * @param[in] host SDHCI 主机
 * @param[in] data 本次传输的数据描述，本实现未使用
 * @return VMM_OK 或 VMM_ERR_TIMEDOUT
 * @note 除超时外的等待错误被忽略并返回成功，属代码现状，本批仅登记不改。
 */
static int sdhci_transfer_dma(struct sdhci_host *host, struct mmc_data *data)
{
    int      rc      = VMM_OK;
    uint64_t timeout = 100000000LL;

    rc               = vmm_completion_wait_timeout(&host->wait_dma, &timeout);

    if (VMM_ERR_TIMEDOUT == rc) {
        vmm_printf("%s: Transfer data timeout (%" PRId64 ")\n", __func__, timeout);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 以 PIO 方式搬运一个数据块
 * @details 按 4 字节步长遍历块大小，读方向从 SDHCI_BUFFER 读入
 *          data->dest，写方向把数据写入 SDHCI_BUFFER。实现中读写两个
 *          方向都使用 data->dest 作为缓冲区指针。
 * @param[in] host SDHCI 主机
 * @param[in,out] data 数据描述，读时写入 dest，写时从 dest 取数
 * @return 无
 * @note 写方向应使用 data->src 而非 data->dest，属代码现状，本批仅登记不改。
 */
static void sdhci_transfer_pio(struct sdhci_host *host, struct mmc_data *data)
{
    int      i;
    uint8_t *offs;

    for (i = 0; i < data->blocksize; i += 4) {
        offs = data->dest + i;

        if (data->flags == MMC_DATA_READ) {
            *(uint32_t *)offs = sdhci_readl(host, SDHCI_BUFFER);
        } else {
            sdhci_writel(host, *(uint32_t *)offs, SDHCI_BUFFER);
        }
    }
}

/**
 * @brief 以 PIO 轮询方式完成整个数据传输
 * @details 循环读取 SDHCI_INT_STATUS：出现错误位立即返回失败；当缓冲区
 *          就绪中断与 PRESENT_STATE 中的对应标志同时成立时，清除该中断、
 *          调用 sdhci_transfer_pio 搬运一个块并推进 data->dest，块计数达到
 *          data->blocks 后结束；否则每次最多等待 1000000 次、每次 10 us，
 *          超时返回 VMM_ERR_TIMEDOUT。收到 SDHCI_INT_DATA_END 时结束循环。
 * @param[in] host SDHCI 主机
 * @param[in,out] data 数据描述，dest 指针在传输过程中被推进
 * @param[in] start_addr 起始地址，本实现未使用
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_FAIL 或 VMM_ERR_TIMEDOUT
 */
static int sdhci_transfer_data(struct sdhci_host *host, struct mmc_data *data, uint32_t start_addr)
{
    uint32_t stat, rdy, mask, timeout, block = 0;

    timeout = 1000000;
    rdy     = SDHCI_INT_SPACE_AVAIL | SDHCI_INT_DATA_AVAIL;
    mask    = SDHCI_DATA_AVAILABLE | SDHCI_SPACE_AVAILABLE;

    do {
        stat = sdhci_readl(host, SDHCI_INT_STATUS);

        if (stat & SDHCI_INT_ERROR) {
            vmm_printf("%s: Error detected in status(0x%X)!\n", __func__, stat);
            return VMM_ERR_FAIL;
        }

        if (stat & rdy) {
            if (!(sdhci_readl(host, SDHCI_PRESENT_STATE) & mask)) {
                continue;
            }

            sdhci_writel(host, rdy, SDHCI_INT_STATUS);
            sdhci_transfer_pio(host, data);
            data->dest += data->blocksize;

            if (++block >= data->blocks) {
                break;
            }
        }

        if (timeout-- > 0) {
            vmm_udelay(10);
        } else {
            vmm_printf("%s: Transfer data timeout\n", __func__);
            return VMM_ERR_TIMEDOUT;
        }
    } while (!(stat & SDHCI_INT_DATA_END));

    return VMM_OK;
}

/**
 * @brief 向 SDHCI 控制器下发一条命令（可带数据阶段）
 * @details 流程为：检查卡在位（带 BROKEN_CARD_DETECTION 怪癖时假定在位）；
 *          清全部中断状态并最多等待 10 ms 让命令/数据抑制位释放（停止
 *          传输命令不等待数据抑制位，超时会复位命令通路）；根据响应类型
 *          与数据方向组装命令标志与传输模式，支持 SDMA 时把数据拷贝到
 *          对齐缓冲区、计算物理地址写入 SDHCI_DMA_ADDRESS 并置 DMA 模式；
 *          写入参数与命令寄存器后，SDMA 模式等待命令完成量，否则轮询
 *          中断状态最多 10000 次；最后等待 DMA 完成或走 PIO 传输，读方向
 *          的 SDMA 结束后把结果拷回 data->dest。
 *          失败时复位命令与数据通路，并根据是否出现超时位返回
 *          VMM_ERR_TIMEDOUT 或 VMM_ERR_IO。
 * @param[in] mmc 对应的 MMC 主机
 * @param[in] cmd 要发送的命令
 * @param[in] data 数据阶段描述，无数据阶段时为 NULL
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_IO 或 VMM_ERR_TIMEDOUT
 * @note 成功路径在 data 为 NULL 时仍访问 data->flags，存在空指针解引用，
 *       属代码现状，本批仅登记不改。
 */
int sdhci_send_command(struct mmc_host *mmc, struct mmc_cmd *cmd, struct mmc_data *data)
{
    bool               present;
    uint32_t           mask, flags, mode;
    int                ret = 0, trans_bytes = 0;
    uint32_t           retry = 10000, stat = 0;
    uint64_t           timeout;
    physical_addr_t    dma_addr;
    struct sdhci_host *host = mmc_private(mmc);

    /* If polling, assume that the card is always present. */
    if (host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) {
        present = TRUE;
    } else {
        present = sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT;
    }

    /* If card not present then return error */
    if (!present) {
        return VMM_ERR_IO;
    }

    /* Wait max 10 ms */
    timeout = 10;

    sdhci_writel(host, SDHCI_INT_ALL_MASK, SDHCI_INT_STATUS);
    mask = SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT;

    /* We shouldn't wait for data inihibit for stop commands, even
       though they might use busy signaling */
    if (cmd->cmdidx == MMC_CMD_STOP_TRANSMISSION) {
        mask &= ~SDHCI_DATA_INHIBIT;
    }

    while (sdhci_readl(host, SDHCI_PRESENT_STATE) & mask) {
        if (timeout == 0) {
            vmm_printf(
                "%s: Controller never released "
                "inhibit bit(s).\n",
                __func__);
            sdhci_reset(host, SDHCI_RESET_CMD);

            return VMM_ERR_IO;
        }

        timeout--;
        vmm_udelay(1000);
    }

    mask = SDHCI_INT_RESPONSE;

    if (!(cmd->resp_type & MMC_RSP_PRESENT)) {
        flags = SDHCI_CMD_RESP_NONE;
    } else if (cmd->resp_type & MMC_RSP_136) {
        flags = SDHCI_CMD_RESP_LONG;
    } else if (cmd->resp_type & MMC_RSP_BUSY) {
        flags = SDHCI_CMD_RESP_SHORT_BUSY;
        mask |= SDHCI_INT_DATA_END;
    } else {
        flags = SDHCI_CMD_RESP_SHORT;
    }

    if (cmd->resp_type & MMC_RSP_CRC) {
        flags |= SDHCI_CMD_CRC;
    }

    if (cmd->resp_type & MMC_RSP_OPCODE) {
        flags |= SDHCI_CMD_INDEX;
    }

    if (data) {
        flags |= SDHCI_CMD_DATA;
    }

    /* Set Transfer mode regarding to data flag */
    if (data != 0) {
        sdhci_writeb(host, 0xe, SDHCI_TIMEOUT_CONTROL);
        mode        = SDHCI_TRNS_BLK_CNT_EN;
        trans_bytes = data->blocks * data->blocksize;

        if (data->blocks > 1) {
            mode |= SDHCI_TRNS_MULTI;
        }

        if (data->flags == MMC_DATA_READ) {
            mode |= SDHCI_TRNS_READ;
        }

        if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
            uint32_t ctrl;

            if (data->flags != MMC_DATA_READ) {
                memcpy(host->aligned_buffer, data->src, trans_bytes);
            }

            sdhci_unmask_irqs(host, SDHCI_INT_ADMA_ERROR | SDHCI_INT_ACMD12ERR | SDHCI_INT_DATA_TIMEOUT | SDHCI_INT_DMA_END);

            ctrl = sdhci_readl(host, SDHCI_HOST_CONTROL);
            ctrl &= ~SDHCI_CTRL_DMA_MASK;
            ctrl |= SDHCI_CTRL_SDMA;
            sdhci_writel(host, ctrl, SDHCI_HOST_CONTROL);

            dma_addr = 0x0;
            ret      = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)host->aligned_buffer, &dma_addr);
            BUG_ON(ret);
            sdhci_writel(host, (uint32_t)dma_addr, SDHCI_DMA_ADDRESS);
            mode |= SDHCI_TRNS_DMA;

            vmm_flush_cache_range((virtual_addr_t)host->aligned_buffer, (virtual_addr_t)host->aligned_buffer + trans_bytes);
        }

        sdhci_writew(host, SDHCI_MAKE_BLKSZ(SDHCI_DEFAULT_BOUNDARY_ARG, data->blocksize), SDHCI_BLOCK_SIZE);
        sdhci_writew(host, data->blocks, SDHCI_BLOCK_COUNT);
        sdhci_writew(host, mode, SDHCI_TRANSFER_MODE);
        REINIT_COMPLETION(&host->wait_dma);
    }

    sdhci_writel(host, cmd->cmdarg, SDHCI_ARGUMENT);

    sdhci_writew(host, SDHCI_MAKE_CMD(cmd->cmdidx, flags), SDHCI_COMMAND);

    if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
        /* Wait max 12 ms */
        timeout = 12000000;
        ret     = vmm_completion_wait_timeout(&host->wait_command, &timeout);

        if (VMM_ERR_TIMEDOUT == ret) {
            if (host->quirks & SDHCI_QUIRK_BROKEN_R1B) {
                return VMM_OK;
            } else {
                vmm_printf(
                    "%s: Status update timeout on CMD%d, arg "
                    "0x%08x!\n",
                    __func__, cmd->cmdidx, cmd->cmdarg);
                return VMM_ERR_TIMEDOUT;
            }
        }

        sdhci_cmd_done(host, cmd);
        sdhci_writel(host, mask, SDHCI_INT_STATUS);
    } else {
        do {
            stat = sdhci_readl(host, SDHCI_INT_STATUS);

            if (stat & SDHCI_INT_ERROR) {
                break;
            }

            if (--retry == 0) {
                break;
            }
        } while ((stat & mask) != mask);

        if (retry == 0) {
            if (host->quirks & SDHCI_QUIRK_BROKEN_R1B) {
                return VMM_OK;
            } else {
                vmm_printf(
                    "%s: Status update timeout on CMD%d, arg "
                    "0x%08x!\n",
                    __func__, cmd->cmdidx, cmd->cmdarg);
                return VMM_ERR_TIMEDOUT;
            }
        }

        if ((stat & (SDHCI_INT_ERROR | mask)) == mask) {
            sdhci_cmd_done(host, cmd);
            sdhci_writel(host, mask, SDHCI_INT_STATUS);
        } else {
            ret = VMM_ERR_FAIL;
        }
    }

    if (!ret && data) {
        if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
            ret = sdhci_transfer_dma(host, data);
        } else {
            uint32_t start_addr = (virtual_addr_t)data->dest;

            if (data->flags != MMC_DATA_READ) {
                start_addr = (virtual_addr_t)data->src;
            }

            ret = sdhci_transfer_data(host, data, start_addr);
        }
    }

    if (host->quirks & SDHCI_QUIRK_WAIT_SEND_CMD) {
        vmm_udelay(1000);
    }

    stat = sdhci_readl(host, SDHCI_INT_STATUS);
    sdhci_writel(host, SDHCI_INT_ALL_MASK, SDHCI_INT_STATUS);

    if (!ret) {
        if ((host->sdhci_caps & SDHCI_CAN_DO_SDMA) && (data->flags == MMC_DATA_READ)) {
            memcpy(data->dest, host->aligned_buffer, trans_bytes);
        }

        return VMM_OK;
    }

    sdhci_reset(host, SDHCI_RESET_CMD);
    sdhci_reset(host, SDHCI_RESET_DATA);

    if (stat & SDHCI_INT_TIMEOUT) {
        return VMM_ERR_TIMEDOUT;
    } else {
        return VMM_ERR_IO;
    }
}

/**
 * @brief 设置 SDHCI 总线时钟频率
 * @details 若主机提供了 ops.set_clock 回调则直接交给它处理并返回。否则
 *          先关闭时钟控制寄存器；clock 为 0 时直接返回。若提供了
 *          ops.set_delay 回调则先调用。随后按控制器版本计算分频值：
 *          3.00 及以上版本分频值必须是 2 的倍数，上限 SDHCI_MAX_DIV_SPEC_300；
 *          2.00 版本分频值必须是 2 的幂，上限 SDHCI_MAX_DIV_SPEC_200；
 *          目标频率由 mmc->f_max 除以分频值得到。分频值右移一位后拆成
 *          低 8 位与高 2 位写入时钟控制寄存器，并置内部时钟使能，最多
 *          等待 20 ms 直到内部时钟稳定，最后置卡时钟使能。
 * @param[in] mmc 对应的 MMC 主机
 * @param[in] clock 目标时钟频率，0 表示关闭时钟
 * @return VMM_OK 表示成功，内部时钟未稳定时返回 VMM_ERR_FAIL
 */
static int sdhci_set_clock(struct mmc_host *mmc, uint32_t clock)
{
    struct sdhci_host *host = (struct sdhci_host *)mmc->private;
    uint32_t           div, clk, timeout;

    if (host->ops.set_clock) {
        host->ops.set_clock(host, clock);
        return VMM_OK;
    }

    sdhci_writew(host, 0, SDHCI_CLOCK_CONTROL);

    if (clock == 0) {
        return VMM_OK;
    }

    if (host->ops.set_delay) {
        host->ops.set_delay(host);
    }

    if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
        /* Version 3.00 divisors must be a multiple of 2. */
        if (mmc->f_max <= clock) {
            div = 1;
        } else {
            for (div = 2; div < SDHCI_MAX_DIV_SPEC_300; div += 2) {
                if (udiv32(mmc->f_max, div) <= clock) {
                    break;
                }
            }
        }
    } else {
        /* Version 2.00 divisors must be a power of 2. */
        for (div = 1; div < SDHCI_MAX_DIV_SPEC_200; div *= 2) {
            if (udiv32(mmc->f_max, div) <= clock) {
                break;
            }
        }
    }

    div >>= 1;

    clk = (div & SDHCI_DIV_MASK) << SDHCI_DIVIDER_SHIFT;
    clk |= ((div & SDHCI_DIV_HI_MASK) >> SDHCI_DIV_MASK_LEN) << SDHCI_DIVIDER_HI_SHIFT;
    clk |= SDHCI_CLOCK_INT_EN;
    sdhci_writew(host, clk, SDHCI_CLOCK_CONTROL);

    /* Wait max 20 ms */
    timeout = 20;

    while (!((clk = sdhci_readw(host, SDHCI_CLOCK_CONTROL)) & SDHCI_CLOCK_INT_STABLE)) {
        if (timeout == 0) {
            vmm_printf("%s: Internal clock never stabilised.\n", __func__);
            return VMM_ERR_FAIL;
        }

        timeout--;
        vmm_udelay(1000);
    }

    clk |= SDHCI_CLOCK_CARD_EN;
    sdhci_writew(host, clk, SDHCI_CLOCK_CONTROL);

    return VMM_OK;
}

/**
 * @brief 设置 SDHCI 的供电电压
 * @details power 为 0xFFFF 时视为无效值，按关电处理。否则把 power 作为
 *          电压位序号换算成电压值，匹配 1.8 V、3.0 V、3.3 V 三档之一并
 *          得到对应的电源控制编码；无匹配或无效值时向电源控制寄存器写 0
 *          关电。带 SDHCI_QUIRK_NO_SIMULT_VDD_AND_POWER 怪癖时先单独写
 *          一次电压编码，再置 SDHCI_POWER_ON 写第二次。
 * @param[in] host SDHCI 主机
 * @param[in] power 电压位序号，0xFFFF 表示无效
 * @return 无
 */
static void sdhci_set_power(struct sdhci_host *host, uint16_t power)
{
    uint8_t pwr = 0;

    if (power != 0xFFFF) {
        switch (1 << power) {
            case MMC_VDD_165_195:
                pwr = SDHCI_POWER_180;
                break;

            case MMC_VDD_29_30:
            case MMC_VDD_30_31:
                pwr = SDHCI_POWER_300;
                break;

            case MMC_VDD_32_33:
            case MMC_VDD_33_34:
                pwr = SDHCI_POWER_330;
                break;
            default:
                break;
        }
    }

    if (pwr == 0) {
        sdhci_writeb(host, 0, SDHCI_POWER_CONTROL);
        return;
    }

    if (host->quirks & SDHCI_QUIRK_NO_SIMULT_VDD_AND_POWER) {
        sdhci_writeb(host, pwr, SDHCI_POWER_CONTROL);
    }

    pwr |= SDHCI_POWER_ON;

    sdhci_writeb(host, pwr, SDHCI_POWER_CONTROL);
}

/**
 * @brief 按 MMC 核心请求配置 SDHCI 总线
 * @details 若提供 ops.set_control_reg 回调则先调用；时钟变化时调用
 *          sdhci_set_clock；随后读改写 SDHCI_HOST_CONTROL 设置总线宽度
 *          （8 位、4 位、1 位，8 位仅 3.00 及以上版本支持），时钟高于
 *          26 MHz 时置高速位，带 SDHCI_QUIRK_NO_HISPD_BIT 怪癖时清除
 *          高速位；最后若提供 ops.set_ios_post 回调则调用。
 * @param[in] mmc 对应的 MMC 主机
 * @param[in] ios 目标总线时序参数
 * @return 始终返回 0
 * @note 忽略了 sdhci_set_clock 的返回值，属代码现状，本批仅登记不改。
 */
static int sdhci_set_ios(struct mmc_host *mmc, struct mmc_ios *ios)
{
    uint32_t           ctrl;
    struct sdhci_host *host = mmc_private(mmc);

    if (host->ops.set_control_reg) {
        host->ops.set_control_reg(host);
    }

    if (ios->clock != host->clock) {
        sdhci_set_clock(mmc, ios->clock);
    }

    /* Set bus width */
    ctrl = sdhci_readb(host, SDHCI_HOST_CONTROL);

    if (ios->bus_width == 8) {
        ctrl &= ~SDHCI_CTRL_4BITBUS;

        if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
            ctrl |= SDHCI_CTRL_8BITBUS;
        }
    } else {
        if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
            ctrl &= ~SDHCI_CTRL_8BITBUS;
        }

        if (ios->bus_width == 4) {
            ctrl |= SDHCI_CTRL_4BITBUS;
        } else {
            ctrl &= ~SDHCI_CTRL_4BITBUS;
        }
    }

    if (ios->clock > 26000000) {
        ctrl |= SDHCI_CTRL_HISPD;
    } else {
        ctrl &= ~SDHCI_CTRL_HISPD;
    }

    if (host->quirks & SDHCI_QUIRK_NO_HISPD_BIT) {
        ctrl &= ~SDHCI_CTRL_HISPD;
    }

    sdhci_writeb(host, ctrl, SDHCI_HOST_CONTROL);

    /* If available, call the driver specific "post" set_ios() function */
    if (host->ops.set_ios_post) {
        host->ops.set_ios_post(host);
    }

    return 0;
}

/**
 * @brief 检测卡是否在位
 * @details 带 SDHCI_QUIRK_BROKEN_CARD_DETECTION 怪癖或主机声明
 *          MMC_CAP_NONREMOVABLE 时返回 VMM_ERR_NOTSUPP，表示由核心轮询
 *          或视为常驻。否则尝试插槽 GPIO 检测，最后退回到读取
 *          PRESENT_STATE 的卡存在位。
 * @param[in] mmc 对应的 MMC 主机
 * @return 1 表示卡在位，0 表示不在位，VMM_ERR_NOTSUPP 表示不支持检测
 * @note 插槽 GPIO 的判断条件写成“GPIO 值非法时走 GPIO 分支”，与
 *       预期相反，属代码现状，本批仅登记不改。
 */
static int sdhci_get_cd(struct mmc_host *mmc)
{
    struct sdhci_host *host    = mmc_private(mmc);
    int                gpio_cd = mmc_gpio_get_cd(mmc);

    /* If polling/nonremovable, assume that the card is always present. */
    if ((host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) || (host->mmc->caps & MMC_CAP_NONREMOVABLE)) {
        return VMM_ERR_NOTSUPP;
    }

    /* Try slot gpio detect */
    if (!(gpio_cd >= 0)) {
        return !!gpio_cd;
    }

    /* Host native card detect */
    return !!(sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT);
}

/**
 * @brief 单次采样写保护状态
 * @details 若提供 ops.get_wp 回调则用其返回值，否则读取 PRESENT_STATE 的
 *          写保护位并取反得到只读标志；带
 *          SDHCI_QUIRK_INVERTED_WRITE_PROTECT 怪癖时再把结果取反。
 * @param[in] host SDHCI 主机
 * @return 非 0 表示只读，0 表示可写
 */
static int sdhci_check_wp(struct sdhci_host *host)
{
    int is_readonly;

    if (host->ops.get_wp) {
        is_readonly = host->ops.get_wp(host);
    } else {
        is_readonly = !(sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_WRITE_PROTECT);
    }

    /* This quirk needs to be replaced by a callback-function later */
    return host->quirks & SDHCI_QUIRK_INVERTED_WRITE_PROTECT ? !is_readonly : is_readonly;
}

/**
 * @brief 获取卡的写保护状态
 * @details 不带 SDHCI_QUIRK_UNSTABLE_RO_DETECT 怪癖时直接返回单次采样
 *          结果。带该怪癖时连续采样 SDHCI_SAMPLE_COUNT 次、每次间隔
 *          30 ms，若只读次数超过采样数的一半即判定为只读并提前返回。
 * @param[in] mmc 对应的 MMC 主机
 * @return 1 表示只读，0 表示可写
 */
static int sdhci_get_wp(struct mmc_host *mmc)
{
    int                i, ro_count;
    struct sdhci_host *host = mmc_private(mmc);

    if (!(host->quirks & SDHCI_QUIRK_UNSTABLE_RO_DETECT)) {
        return sdhci_check_wp(host);
    }

    ro_count = 0;

    for (i = 0; i < SDHCI_SAMPLE_COUNT; i++) {
        if (sdhci_check_wp(host)) {
            if (++ro_count > SDHCI_SAMPLE_COUNT / 2) {
                return 1;
            }
        }

        vmm_msleep(30);
    }

    return 0;
}

/**
 * @brief 上电并完成 SDHCI 侧卡的初始化
 * @details 按 mmc->voltages 中最高电压位调用 sdhci_set_power 上电。带
 *          SDHCI_QUIRK_BROKEN_CARD_DETECTION 怪癖时向 SDHCI_HOST_CONTROL
 *          写入卡检测测试位，然后忙等 PRESENT_STATE 同时满足卡在位、
 *          状态稳定与检测引脚电平等条件。
 * @param[in] mmc 对应的 MMC 主机
 * @param[in] card 正在初始化的卡，本实现未使用
 * @return 始终返回 VMM_OK
 * @note 等待卡状态稳定的循环没有超时，异常情况下可能永久阻塞，
 *       属代码现状，本批仅登记不改。
 */
static int sdhci_init_card(struct mmc_host *mmc, struct mmc_card *card)
{
    struct sdhci_host *host = mmc_private(mmc);

    sdhci_set_power(host, fls(mmc->voltages) - 1);

    if (host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) {
        uint32_t status;

        sdhci_writel(host, SDHCI_CTRL_CD_TEST_INS | SDHCI_CTRL_CD_TEST, SDHCI_HOST_CONTROL);

        status = sdhci_readl(host, SDHCI_PRESENT_STATE);

        while ((!(status & SDHCI_CARD_PRESENT)) || (!(status & SDHCI_CARD_STATE_STABLE)) || (!(status & SDHCI_CARD_DETECT_PIN_LEVEL))) {
            status = sdhci_readl(host, SDHCI_PRESENT_STATE);
        }
    }

    return VMM_OK;
}

/**
 * @brief 命令完成中断处理
 * @details 完成 host->wait_command 完成量，唤醒等待命令完成的发送流程。
 * @param[in] host SDHCI 主机
 * @param[in] intmask 触发的中断位，本实现未使用
 * @return 无
 */
static void sdhci_cmd_irq(struct sdhci_host *host, uint32_t intmask)
{
    vmm_completion_complete(&host->wait_command);
}

/**
 * @brief 数据传输完成中断处理
 * @details 完成 host->wait_dma 完成量，唤醒等待 DMA 完成的发送流程。
 * @param[in] host SDHCI 主机
 * @param[in] intmask 触发的中断位，本实现未使用
 * @return 无
 */
static void sdhci_data_irq(struct sdhci_host *host, uint32_t intmask)
{
    vmm_completion_complete(&host->wait_dma);
}

/**
 * @brief SDHCI 中断服务例程
 * @details 读取中断状态；状态为 0 或全 1 时视为伪中断。插拔卡中断会
 *          根据当前卡状态切换屏蔽/使能另一方向的中断以避免中断风暴，并
 *          通知 MMC 核心有卡状态变化；命令中断与数据中断分别清除状态并
 *          完成对应完成量；总线电源错误打印告警；剩余未识别中断位打印
 *          “Unexpected interrupt”后清除。
 * @param[in] irq_no 中断号，本实现未使用
 * @param[in] dev 注册中断时传入的设备指针，即 struct sdhci_host
 * @return VMM_IRQ_HANDLED 或 VMM_IRQ_NONE
 */
static vmm_irq_return_t sdhci_irq_handler(int irq_no, void *dev)
{
    uint32_t           intmask;
    vmm_irq_return_t   result;
    struct sdhci_host *host = dev;

    intmask                 = sdhci_readl(host, SDHCI_INT_STATUS);

    if (!intmask || intmask == 0xffffffff) {
        result = VMM_IRQ_NONE;
        goto out;
    }

    if (intmask & (SDHCI_INT_CARD_INSERT | SDHCI_INT_CARD_REMOVE)) {
        uint32_t present = sdhci_readl(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT;

        /*
         * There is a observation on i.mx esdhc.  INSERT bit will be
         * immediately set again when it gets cleared, if a card is
         * inserted.  We have to mask the irq to prevent interrupt
         * storm which will freeze the system.  And the REMOVE gets
         * the same situation.
         *
         * More testing are needed here to ensure it works for other
         * platforms though.
         */
        sdhci_mask_irqs(host, present ? SDHCI_INT_CARD_INSERT : SDHCI_INT_CARD_REMOVE);
        sdhci_unmask_irqs(host, present ? SDHCI_INT_CARD_REMOVE : SDHCI_INT_CARD_INSERT);

        sdhci_writel(host, intmask & (SDHCI_INT_CARD_INSERT | SDHCI_INT_CARD_REMOVE), SDHCI_INT_STATUS);
        intmask &= ~(SDHCI_INT_CARD_INSERT | SDHCI_INT_CARD_REMOVE);

        mmc_detect_card_change(host->mmc, 200);
    }

    if (intmask & SDHCI_INT_CMD_MASK) {
        sdhci_writel(host, intmask & SDHCI_INT_CMD_MASK, SDHCI_INT_STATUS);
        sdhci_cmd_irq(host, intmask & SDHCI_INT_CMD_MASK);
    }

    if (intmask & (SDHCI_INT_DATA_MASK | SDHCI_INT_DMA_END)) {
        if (!(intmask & SDHCI_INT_DATA_MASK)) {
            vmm_printf("DMA ended, transfer not complete!\n");
        }

        sdhci_writel(host, intmask & (SDHCI_INT_DATA_MASK | SDHCI_INT_DMA_END), SDHCI_INT_STATUS);
        sdhci_data_irq(host, intmask & SDHCI_INT_DATA_MASK);
    }

    intmask &= ~(SDHCI_INT_CMD_MASK | SDHCI_INT_DATA_MASK);

    intmask &= ~SDHCI_INT_ERROR;

    if (intmask & SDHCI_INT_BUS_POWER) {
        vmm_printf("%s: Card is consuming too much power!\n", mmc_hostname(host->mmc));
        sdhci_writel(host, SDHCI_INT_BUS_POWER, SDHCI_INT_STATUS);
    }

    intmask &= ~SDHCI_INT_BUS_POWER;

    if (intmask) {
        vmm_printf("SDHCI: Unexpected interrupt 0x%08x\n", intmask);
        sdhci_writel(host, intmask, SDHCI_INT_STATUS);
    }

    result = VMM_IRQ_HANDLED;

out:
    return result;
}

/**
 * @brief 分配并初始化一个 SDHCI 主机
 * @details 通过 mmc_alloc_host 分配 sizeof(struct sdhci_host) 加上 extra
 *          字节的私有区，随后填充 mmc、dev 字段并初始化命令与 DMA
 *          两个完成量。
 * @param[in] dev 关联的设备
 * @param[in] extra 驱动私有数据额外字节数
 * @return 成功返回 SDHCI 主机指针，内存不足时返回 NULL
 */
struct sdhci_host *sdhci_alloc_host(vmm_device_t *dev, int extra)
{
    struct mmc_host   *mmc;
    struct sdhci_host *host;

    mmc = mmc_alloc_host(sizeof(struct sdhci_host) + extra, dev);

    if (!mmc) {
        return NULL;
    }

    host      = mmc_private(mmc);
    host->mmc = mmc;
    host->dev = dev;
    INIT_COMPLETION(&host->wait_command);
    INIT_COMPLETION(&host->wait_dma);

    return host;
}

VMM_ERR_XPORT_SYMBOL(sdhci_alloc_host);

/**
 * @brief 注册 SDHCI 主机到 MMC 核心
 * @details 读取控制器版本与能力寄存器，3.00 及以上版本还会读取能力
 *          寄存器 1 中的时钟倍频；未指定最高时钟时由能力寄存器推算，
 *          仍未得到有效值则报错返回。未指定最低时钟时按版本用最高时钟
 *          除以对应最大分频值得到。随后填充 mmc->ops 回调、时钟范围、
 *          支持的电压集合与能力标志（高速、位宽、UHS、HS200 等），并在
 *          支持 SDMA 时分配对齐的 DMA 缓冲区、按 16 KB 上限修正最大
 *          块数。若指定了中断号则注册中断处理函数，否则加
 *          BROKEN_CARD_DETECTION 怪癖改为轮询。最后打印控制器信息、
 *          调用 mmc_add_host 并使能插拔卡检测；任一失败路径按已完成的
 *          步骤回收中断与 DMA 缓冲区。
 * @param[in] host 已由 sdhci_alloc_host 分配的 SDHCI 主机
 * @return VMM_OK 表示成功，否则返回相应的错误码
 * @note 中断注册时传入的设备指针为 host，而失败与移除路径注销时传入
 *       的是 mmc，指针不一致可能导致注销失败，属代码现状，本批仅登记不改。
 */
int sdhci_add_host(struct sdhci_host *host)
{
    int              rc;
    const char      *ver;
    physical_addr_t  iopaddr;
    struct mmc_host *mmc = host->mmc;

    if (host->quirks & SDHCI_QUIRK_REG32_RW) {
        host->sdhci_version = sdhci_readl(host, SDHCI_HOST_VERSION - 2) >> 16;
    } else {
        host->sdhci_version = sdhci_readw(host, SDHCI_HOST_VERSION);
    }

    host->sdhci_caps = sdhci_readl(host, SDHCI_CAPABILITIES);

    if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
        host->sdhci_caps_1 = sdhci_readl(host, SDHCI_CAPABILITIES_1);
        host->clock_mul    = (host->sdhci_caps_1 & SDHCI_CLOCK_MUL_MASK) >> SDHCI_CLOCK_MUL_SHIFT;
    } else {
        host->sdhci_caps_1 = 0;
        host->clock_mul    = 0;
    }

    if (host->max_clock == 0) {
        if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
            host->max_clock = (host->sdhci_caps & SDHCI_CLOCK_V3_BASE_MASK) >> SDHCI_CLOCK_BASE_SHIFT;
        } else {
            host->max_clock = (host->sdhci_caps & SDHCI_CLOCK_BASE_MASK) >> SDHCI_CLOCK_BASE_SHIFT;
        }

        host->max_clock *= 1000000;

        if (host->clock_mul) {
            host->max_clock *= host->clock_mul;
        }
    }

    if (host->max_clock == 0) {
        vmm_printf("%s: Hardware doesn't specify base clock frequency\n", __func__);
        rc = VMM_ERR_INVALID;
        goto free_nothing;
    }

    if (host->min_clock == 0) {
        if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
            host->min_clock = host->max_clock / SDHCI_MAX_DIV_SPEC_300;
        } else {
            host->min_clock = host->max_clock / SDHCI_MAX_DIV_SPEC_200;
        }
    }

    mmc->ops.init      = sdhci_init;
    mmc->ops.send_cmd  = sdhci_send_command;
    mmc->ops.set_ios   = sdhci_set_ios;
    mmc->ops.init_card = sdhci_init_card;
    mmc->ops.get_cd    = sdhci_get_cd;
    mmc->ops.get_wp    = sdhci_get_wp;
    mmc->f_max         = host->max_clock;
    mmc->f_min         = host->min_clock;

    mmc->voltages      = 0;

    if (host->sdhci_caps & SDHCI_CAN_VDD_330) {
        mmc->voltages |= MMC_VDD_32_33 | MMC_VDD_33_34;
    }

    if (host->sdhci_caps & SDHCI_CAN_VDD_300) {
        mmc->voltages |= MMC_VDD_29_30 | MMC_VDD_30_31;
    }

    if (host->sdhci_caps & SDHCI_CAN_VDD_180) {
        mmc->voltages |= MMC_VDD_165_195;
    }

    if (host->quirks & SDHCI_QUIRK_BROKEN_VOLTAGE) {
        mmc->voltages |= host->voltages;
    }

    mmc->caps = MMC_CAP_MODE_HS | MMC_CAP_MODE_HS_52MHz | MMC_CAP_MODE_4BIT;

    if (SDHCI_GET_VERSION(host) >= SDHCI_SPEC_300) {
        if (host->sdhci_caps & SDHCI_CAN_DO_8BIT) {
            mmc->caps |= MMC_CAP_MODE_8BIT;
        }
    }

    if (host->quirks & SDHCI_QUIRK_NO_HISPD_BIT) {
        mmc->caps &= ~(MMC_CAP_MODE_HS | MMC_CAP_MODE_HS_52MHz);
    }

    if (host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) {
        mmc->caps |= MMC_CAP_NEEDS_POLL;
    }

    if (!(mmc->voltages & MMC_VDD_165_195) || (host->quirks2 & SDHCI_QUIRK2_NO_1_8_V)) {
        host->sdhci_caps_1 &= ~(SDHCI_SUPPORT_SDR104 | SDHCI_SUPPORT_SDR50 | SDHCI_SUPPORT_DDR50);
    }

    if (host->sdhci_caps_1 & (SDHCI_SUPPORT_SDR104 | SDHCI_SUPPORT_SDR50 | SDHCI_SUPPORT_DDR50)) {
        mmc->caps |= MMC_CAP_MODE_UHS_SDR12 | MMC_CAP_MODE_UHS_SDR25;
    }

    if (host->sdhci_caps_1 & SDHCI_SUPPORT_SDR104) {
        mmc->caps |= MMC_CAP_MODE_UHS_SDR104 | MMC_CAP_MODE_UHS_SDR50;
        /*
         * SD3.0: SDR104 is supported so (for eMMC) the caps2
         * field can be promoted to support HS200.
         */
        mmc->caps |= MMC_CAP_MODE_HS200;
    } else if (host->sdhci_caps_1 & SDHCI_SUPPORT_SDR50) {
        mmc->caps |= MMC_CAP_MODE_UHS_SDR50;
    }

    if (host->sdhci_caps_1 & SDHCI_SUPPORT_DDR50) {
        mmc->caps |= MMC_CAP_MODE_UHS_DDR50;
    }

    if (host->mmc_caps) {
        mmc->caps |= host->mmc_caps;
    }

    if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
        /* Note: host aligned buffer must be 8-byte aligned */
        host->aligned_buffer = (uint8_t *)vmm_dma_malloc(VMM_SIZE_TO_PAGE(SDHCI_DMA_MAX_BUF) * VMM_PAGE_SIZE);

        if (host->mmc->b_max > (SDHCI_DMA_MAX_BUF) / 512) {
            /*
             * FIXME: Avoid hard-coded block size, but we do not
             * know the blocksize yet.
             */
            host->mmc->b_max = (SDHCI_DMA_MAX_BUF) / 512;
        }

        if (!host->aligned_buffer) {
            vmm_printf("%s: host buffer alloc failed!!!\n", __func__);
            rc = VMM_ERR_NOMEM;
            goto free_nothing;
        }

        if ((host->quirks & SDHCI_QUIRK_32BIT_DMA_ADDR) && (((virtual_addr_t)host->aligned_buffer) & 0x7)) {
            vmm_printf(
                "%s: host buffer not aligned to "
                "8-byte boundary!!!\n",
                __func__);
            rc = VMM_ERR_FAIL;
            goto free_host_buffer;
        }
    }

    if (host->irq > 0) {
        if ((rc = vmm_host_irq_register(host->irq, mmc_hostname(mmc), sdhci_irq_handler, host))) {
            goto free_host_buffer;
        }
    } else {
        host->quirks |= SDHCI_QUIRK_BROKEN_CARD_DETECTION;
    }

    switch (SDHCI_GET_VERSION(host)) {
        case SDHCI_SPEC_100:
            ver = "v1";
            break;

        case SDHCI_SPEC_200:
            ver = "v2";
            break;

        case SDHCI_SPEC_300:
            ver = "v3";
            break;

        default:
            ver = "unknown version";
            break;
    };

    if ((rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)host->ioaddr, &iopaddr))) {
        goto free_host_irq;
    }

    vmm_linfo(
        mmc_hostname(mmc), "SDHCI controller %s at 0x%lx irq %d [%s]\n", ver, (uint64_t)iopaddr, host->irq,
        (host->sdhci_caps & SDHCI_CAN_DO_SDMA) ? "DMA" : "PIO");

    rc = mmc_add_host(mmc);

    if (rc) {
        vmm_lerror(mmc_hostname(mmc), "MMC add host failed (error %d)\n", rc);
        goto free_host_irq;
    }

    sdhci_enable_card_detection(host);

    return VMM_OK;

free_host_irq:

    if (host->irq > 0) {
        vmm_host_irq_unregister(host->irq, mmc);
    }

free_host_buffer:

    if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
        vmm_dma_free(host->aligned_buffer);
        host->aligned_buffer = NULL;
    }

free_nothing:
    return rc;
}

VMM_ERR_XPORT_SYMBOL(sdhci_add_host);

/**
 * @brief 从 MMC 核心移除 SDHCI 主机并释放资源
 * @details 依次调用 mmc_remove_host、注销中断（若已注册），并在支持
 *          SDMA 时释放对齐的 DMA 缓冲区。
 * @param[in] host SDHCI 主机
 * @param[in] dead 非 0 表示控制器已失效，本实现未使用
 * @return 无
 */
void sdhci_remove_host(struct sdhci_host *host, int dead)
{
    struct mmc_host *mmc = host->mmc;

    mmc_remove_host(mmc);

    if (host->irq > 0) {
        vmm_host_irq_unregister(host->irq, mmc);
    }

    if (host->sdhci_caps & SDHCI_CAN_DO_SDMA) {
        vmm_dma_free(host->aligned_buffer);
        host->aligned_buffer = NULL;
    }
}

VMM_ERR_XPORT_SYMBOL(sdhci_remove_host);

/**
 * @brief 释放 SDHCI 主机内存
 * @details 通过 mmc_free_host 释放 host->mmc 指向的主机对象，SDHCI 私有区
 *          随之一并释放。
 * @param[in] host SDHCI 主机
 * @return 无
 */
void sdhci_free_host(struct sdhci_host *host)
{
    mmc_free_host(host->mmc);
}

VMM_ERR_XPORT_SYMBOL(sdhci_free_host);

/**
 * @brief SDHCI 框架模块初始化入口
 * @details 框架本身无需额外初始化，直接返回成功。
 * @return 始终返回 VMM_OK
 */
static int __init sdhci_module_init(void)
{
    /* Nothing to do here. */
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sdhci_module_exit(void)
{
    /* Nothing to do here. */
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
