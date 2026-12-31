/**
 * Copyright (c) 2016 Pramod Kanni.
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
 * @file sdio_io.c
 * @author Pramod Kanni (kanni.pramod@gmail.com)
 * @brief SDIO interface input-output operations
 *
 * The source has been largely adapted from linux:
 * drivers/mmc/core/sdio_io.c & drivers/mmc/core/sdio_ops.c
 *
 * Copyright 2006-2007, 2007-2008 Pierre Ossman
 *
 * This linux code was extracted from:
 * git://github.com/raspberrypi/linux.git master
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <linux/jiffies.h>
#include <linux/printk.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#include <drv/mmc/mmc_core.h>
#include <drv/mmc/sdio.h>
#include <drv/mmc/sdio_func.h>
#include <drv/mmc/sdio_ids.h>

#include "core.h"
#include "sdio_io.h"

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

/**
 * @brief 在指定主机上执行一次 SDIO 直接读写（CMD52）
 * @details 按 SDIO 规范组装 SD_IO_RW_DIRECT 命令参数：bit31 为读写方向，
 *          bit28 起为功能号，bit27 为 RAW 标志（仅写且需要回读时置位），
 *          bit9 起为寄存器地址，低 8 位为写入数据。命令使用 R1 响应。
 *          发送成功后，非 SPI 模式下会解析 R5 响应中的错误位并转换为
 *          对应的 VMM 错误码；SPI 模式认为主机驱动已报告错误，不再检查。
 *          若需要回读，则从响应中取出数据字节（SPI 取 bit15:8，否则取低 8 位）。
 * @param[in] host 目标 MMC 主机
 * @param[in] write 非 0 表示写，0 表示读
 * @param[in] fn SDIO 功能号，取值 0 到 7
 * @param[in] addr 功能内寄存器地址，必须位于 17 位地址空间内
 * @param[in] in 要写入的数据字节（读操作时被忽略）
 * @param[out] out 非 NULL 时用于返回读取到的数据字节
 * @return VMM_OK 表示成功，否则返回命令发送错误或 R5 响应解析出的错误码
 */
static int mmc_io_rw_direct_host(struct mmc_host *host, int write, unsigned fn, unsigned addr, uint8_t in, uint8_t *out)
{
    struct mmc_cmd cmd = {0};
    int            err;

    BUG_ON(!host);
    BUG_ON(fn > 7);

#ifdef CONFIG_MMC_TRACE
    DPRINTF("%s : write=%d fn=%d addr=%x in=0x%x\n", __func__, write, fn, addr, in);
#endif

    /* sanity check */
    if (addr & ~0x1FFFF) {
        return VMM_ERR_INVALID;
    }

    cmd.cmdidx = SD_IO_RW_DIRECT;
    cmd.cmdarg = write ? 0x80000000 : 0x00000000;
    cmd.cmdarg |= fn << 28;
    cmd.cmdarg |= (write && out) ? 0x08000000 : 0x00000000;
    cmd.cmdarg |= addr << 9;
    cmd.cmdarg |= in;
    cmd.resp_type = MMC_RSP_R1;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    if (mmc_host_is_spi(host)) {
        /* host driver already reported errors */
    } else {
        if (cmd.response[0] & R5_ERROR) {
            DPRINTF("%s : error R5_ERROR\n", __func__);
            err = VMM_ERR_IO;
            goto finish;
        }

        if (cmd.response[0] & R5_FUNCTION_NUMBER) {
            DPRINTF("%s : error R5_FUNCTION_NUMBER\n", __func__);
            err = VMM_ERR_INVALID;
            goto finish;
        }

        if (cmd.response[0] & R5_OUT_OF_RANGE) {
            DPRINTF("%s : error R5_OUT_OF_RANGE\n", __func__);
            err = VMM_ERR_RANGE;
            goto finish;
        }
    }

    if (out) {
        if (mmc_host_is_spi(host)) {
            *out = (cmd.response[0] >> 8) & 0xFF;
        } else {
            *out = cmd.response[0] & 0xFF;
        }
    }

finish:
    return err;
}

/**
 * @brief 对 SDIO 卡执行一次直接读写（CMD52）
 * @details 以卡对象携带的主机为参数，直接转发给 mmc_io_rw_direct_host 完成
 *          命令组包、发送与 R5 响应解析。
 * @param[in] card 目标 SDIO 卡
 * @param[in] write 非 0 表示写，0 表示读
 * @param[in] fn SDIO 功能号，取值 0 到 7
 * @param[in] addr 功能内寄存器地址
 * @param[in] in 要写入的数据字节（读操作时被忽略）
 * @param[out] out 非 NULL 时用于返回读取到的数据字节
 * @return VMM_OK 表示成功，否则返回底层命令执行错误码
 */
int mmc_io_rw_direct(struct mmc_card *card, int write, unsigned fn, unsigned addr, uint8_t in, uint8_t *out)
{
    BUG_ON(!card);
    return mmc_io_rw_direct_host(card->host, write, fn, addr, in, out);
}

/**
 * @brief 对 SDIO 卡执行一次扩展读写（CMD53）
 * @details 组装 SD_IO_RW_EXTENDED 命令：bit31 为方向，bit28 起为功能号，
 *          bit26 为地址自增标志，bit9 起为地址；blocks 为 0 时按字节模式
 *          在低 9 位填写字节数（512 字节编码为 0），否则置 bit27 并在低
 *          9 位填写块数。数据阶段通过 struct mmc_data 描述缓冲区、块大小
 *          与方向，块数至少为 1。
 *          传输结束后，若未启用自动 CMD12、非 SPI 且多块传输，则补发
 *          CMD12 停止传输；CMD12 成功时直接结束并跳过状态查询，失败则
 *          与非 SPI 模式下的 R5 错误位一起累积到返回值中。最后通过
 *          mmc_send_status 等待卡进入就绪状态。
 * @param[in] card 目标 SDIO 卡
 * @param[in] write 非 0 表示写，0 表示读
 * @param[in] fn SDIO 功能号，取值 0 到 7
 * @param[in] addr 功能内起始地址
 * @param[in] incr_addr 非 0 表示传输过程中地址自动递增
 * @param[in,out] buf 数据缓冲区，写操作时作为源，读操作时作为目的
 * @param[in] blocks 块数，0 表示字节模式
 * @param[in] blksz 字节模式下的字节数或块模式下的块大小
 * @return VMM_OK 表示成功，否则返回命令、数据或状态查询的错误码
 * @note 返回值由多处错误累积而成，可能出现多个错误码按位或的结果，
 *       属代码现状，本批仅登记不改。
 */
int mmc_io_rw_extended(struct mmc_card *card, int write, unsigned fn, unsigned addr, int incr_addr, uint8_t *buf, unsigned blocks, unsigned blksz)
{
    struct mmc_cmd  cmd     = {0};
    struct mmc_data data    = {{0}};
    int             timeout = 1000;
    int             err;

    BUG_ON(!card);
    BUG_ON(fn > 7);
    WARN_ON(blksz == 0);

    /* sanity check */
    if (addr & ~0x1FFFF) {
        return VMM_ERR_INVALID;
    }

#ifdef CONFIG_MMC_TRACE
    DPRINTF("%s: write=%d fn=%d start=0x%x blocks=%d blocksize=%d\n", __func__, write, fn, addr, blocks, blksz);
#endif

    cmd.cmdidx = SD_IO_RW_EXTENDED;
    cmd.cmdarg = write ? 0x80000000 : 0x00000000;
    cmd.cmdarg |= fn << 28;
    cmd.cmdarg |= incr_addr ? 0x04000000 : 0x00000000;
    cmd.cmdarg |= addr << 9;

    if (blocks == 0) {
        cmd.cmdarg |= (blksz == 512) ? 0 : blksz; /* byte mode */
    } else {
        cmd.cmdarg |= 0x08000000 | blocks;        /* block mode */
    }

    cmd.resp_type = MMC_RSP_R1;

    if (write) {
        data.src = buf;
    } else {
        data.dest = buf;
    }

    data.blocksize = blksz;
    /* Code in host drivers/fwk assumes that "blocks" always is >=1 */
    data.blocks    = blocks ? blocks : 1;
    data.flags     = write ? MMC_DATA_WRITE : MMC_DATA_READ;

    err            = mmc_send_cmd(card->host, &cmd, &data);

    if (err) {
        DPRINTF("%s : flags=%s blocks=%d blksize=%d err=%d\n", __func__, write ? "WRITE" : "READ", blocks, blksz, err);
    }

    if (mmc_host_is_spi(card->host)) {
        /* host driver already reported errors */
    } else {
        if (cmd.response[0] & R5_ERROR) {
            DPRINTF("%s : error=R5_ERROR\n", __func__);
            err = VMM_ERR_IO;
        }

        if (cmd.response[0] & R5_FUNCTION_NUMBER) {
            DPRINTF("%s : error=R5_FUNCTION_NUMBER\n", __func__);
            err = VMM_ERR_INVALID;
        }

        if (cmd.response[0] & R5_OUT_OF_RANGE) {
            DPRINTF("%s : error=R5_OUT_OF_RANGE\n", __func__);
            err = VMM_ERR_RANGE;
        }
    }

    /* SPI multiblock writes terminate using a special
     * token, not a STOP_TRANSMISSION request.
     */
    if (!(card->host->caps2 & MMC_CAP2_AUTO_CMD12) && !mmc_host_is_spi(card->host) && blocks > 1) {
        cmd.cmdidx    = MMC_CMD_STOP_TRANSMISSION;
        cmd.cmdarg    = 0;
        cmd.resp_type = MMC_RSP_R1b;
        err |= mmc_send_cmd(card->host, &cmd, NULL);

        if (err) {
            DPRINTF(
                "%s : CMD12 flags=%s"
                " blocks=%d blocksize=%d err=%d\n",
                __func__, write ? "WRITE" : "READ", blocks, blksz, err);
        } else {
            goto finish;
        }
    }

    /* Waiting for the ready status */
    err |= mmc_send_status(card->host, card, timeout);

    if (err) {
        DPRINTF(
            "%s : mmc_send_status : flags=%s"
            " blocks=%d blocksize=%d err=%d\n",
            __func__, write ? "WRITE" : "READ", blocks, blksz, err);
    }

finish:
    return err;
}

/**
 * @brief 复位 SDIO 卡
 * @details 按 SDIO 简化规范 2.0 的 4.4 节，先读取 CCCR 的 ABORT 寄存器，
 *          读取失败时以 0x08 作为初始值，否则在读出值上置位 0x08
 *          （RES 位），再写回同一寄存器以触发复位。
 * @param[in] host 目标 MMC 主机
 * @return VMM_OK 表示写寄存器成功，否则返回读写命令的错误码
 */
int sdio_reset(struct mmc_host *host)
{
    int     ret;
    uint8_t abort;

    /* SDIO Simplified Specification V2.0, 4.4 Reset for SDIO */

    ret = mmc_io_rw_direct_host(host, 0, 0, SDIO_CCCR_ABORT, 0, &abort);

    if (ret) {
        abort = 0x08;
    } else {
        abort |= 0x08;
    }

    ret = mmc_io_rw_direct_host(host, 1, 0, SDIO_CCCR_ABORT, abort, NULL);
    return ret;
}

/**
 * @brief 使能一个 SDIO 功能
 * @details 先读取 CCCR 的 IOEx 寄存器并置位该功能的使能位，再写回；
 *          随后在 func->enable_timeout 毫秒的超时窗口内轮询 IORx 寄存器，
 *          直到对应功能位被硬件置起表示上电完成。轮询期间一旦读寄存器
 *          失败立即返回；超时则返回 VMM_ERR_TIME。
 * @param[in] func 要使其能的 SDIO 功能
 * @return VMM_OK 表示功能已就绪，否则返回寄存器访问错误或 VMM_ERR_TIME
 */
int sdio_enable_func(struct sdio_func *func)
{
    int           ret;
    unsigned char reg;
    uint64_t      timeout;

    BUG_ON(!func);
    BUG_ON(!func->card);

    DPRINTF("SDIO: Enabling device %s...\n", sdio_func_id(func));

    ret = mmc_io_rw_direct(func->card, 0, 0, SDIO_CCCR_IOEx, 0, &reg);

    if (ret) {
        goto err;
    }

    reg |= 1 << func->num;

    ret = mmc_io_rw_direct(func->card, 1, 0, SDIO_CCCR_IOEx, reg, NULL);

    if (ret) {
        goto err;
    }

    timeout = jiffies + msecs_to_jiffies(func->enable_timeout);

    for (;;) {
        ret = mmc_io_rw_direct(func->card, 0, 0, SDIO_CCCR_IORx, 0, &reg);

        if (ret) {
            goto err;
        }

        if (reg & (1 << func->num)) {
            break;
        }

        ret = VMM_ERR_TIME;

        if (time_after(jiffies, timeout)) {
            goto err;
        }
    }

    DPRINTF("SDIO: Enabled device %s\n", sdio_func_id(func));

    return 0;

err:
    DPRINTF("SDIO: Failed to enable device %s\n", sdio_func_id(func));
    return ret;
}

VMM_ERR_XPORT_SYMBOL(sdio_enable_func);

/**
 * @brief 禁用一个 SDIO 功能
 * @details 读取 CCCR 的 IOEx 寄存器，清除该功能对应的使能位后写回，
 *          使该功能下电，之后对其寄存器的访问将失败，直至重新使能。
 * @param[in] func 要禁用的 SDIO 功能
 * @return VMM_OK 表示成功，否则统一返回 VMM_ERR_IO
 * @note 失败路径丢弃了底层实际错误码而统一返回 VMM_ERR_IO，
 *       属代码现状，本批仅登记不改。
 */
int sdio_disable_func(struct sdio_func *func)
{
    int           ret;
    unsigned char reg;

    BUG_ON(!func);
    BUG_ON(!func->card);

    pr_debug("SDIO: Disabling device %s...\n", sdio_func_id(func));

    ret = mmc_io_rw_direct(func->card, 0, 0, SDIO_CCCR_IOEx, 0, &reg);

    if (ret) {
        goto err;
    }

    reg &= ~(1 << func->num);

    ret = mmc_io_rw_direct(func->card, 1, 0, SDIO_CCCR_IOEx, reg, NULL);

    if (ret) {
        goto err;
    }

    pr_debug("SDIO: Disabled device %s\n", sdio_func_id(func));

    return 0;

err:
    pr_debug("SDIO: Failed to disable device %s\n", sdio_func_id(func));
    return VMM_ERR_IO;
}

VMM_ERR_XPORT_SYMBOL(sdio_disable_func);

/**
 * @brief 设置 SDIO 功能的块大小
 * @details 先校验请求值不超过主机支持的最大块大小；blksz 为 0 时取功能
 *          自身最大块大小、主机最大块大小与 512 三者中的最小值作为默认值。
 *          随后将该值拆成低字节与高字节，分别写入该功能 FBR 的块大小
 *          寄存器（偏移 SDIO_FBR_BLKSIZE 与加 1 的地址）。全部写成功后
 *          更新 func->cur_blocksize。
 * @param[in] func 目标 SDIO 功能
 * @param[in] blksz 新的块大小，0 表示使用默认值
 * @return VMM_OK 表示成功；块大小超过主机能力时返回 VMM_ERR_INVALID，
 *         否则返回 FBR 寄存器写入的错误码
 */
int sdio_set_block_size(struct sdio_func *func, unsigned blksz)
{
    int ret;

    if (blksz > func->card->host->max_block_size) {
        return VMM_ERR_INVALID;
    }

    if (blksz == 0) {
        blksz = min(func->max_blocksize, func->card->host->max_block_size);
        blksz = min(blksz, 512u);
    }

    ret = mmc_io_rw_direct(func->card, 1, 0, SDIO_FBR_BASE(func->num) + SDIO_FBR_BLKSIZE, blksz & 0xff, NULL);

    if (ret) {
        return ret;
    }

    ret = mmc_io_rw_direct(func->card, 1, 0, SDIO_FBR_BASE(func->num) + SDIO_FBR_BLKSIZE + 1, (blksz >> 8) & 0xff, NULL);

    if (ret) {
        return ret;
    }

    func->cur_blocksize = blksz;
    return 0;
}

VMM_ERR_XPORT_SYMBOL(sdio_set_block_size);

/**
 * @brief 计算字节模式单次传输允许的最大字节数
 * @details 以主机最大块大小为上限，若卡带有 MMC_QUIRK_BLKSZ_FOR_BYTE_MODE
 *          则再受当前块大小限制，否则受功能最大块大小限制；若卡带有
 *          MMC_QUIRK_BROKEN_BYTE_MODE_512 则以 511 为上限，正常情况下
 *          以 512（字节模式的上限）为上限。
 * @param[in] func 目标 SDIO 功能
 * @return 字节模式单次传输的最大字节数
 */
static inline uint32_t sdio_max_byte_size(struct sdio_func *func)
{
    unsigned mval = func->card->host->max_block_size;

    if (func->card->quirks & MMC_QUIRK_BLKSZ_FOR_BYTE_MODE) {
        mval = min(mval, func->cur_blocksize);
    } else {
        mval = min(mval, func->max_blocksize);
    }

    if (func->card->quirks & MMC_QUIRK_BROKEN_BYTE_MODE_512) {
        return min(mval, 511u);
    }

    return min(mval, 512u); /* maximum size for byte mode */
}

/**
 * @brief 将 SDIO 传输长度调整为对控制器更优的取值
 * @details 先用 mmc_align_data_size 让控制器有机会调整长度；若结果仍能
 *          用一次字节模式传输完成则直接返回。当功能支持多块传输时，
 *          若长度已按当前块大小对齐则返回；否则向上取整到块边界并再次
 *          交控制器对齐，若仍为单请求则返回该值，否则把余数单独对齐，
 *          在余数可一次字节传输完成时返回“整块部分加对齐后余数”。
 *          不支持多块传输时，检查控制器能否接受最大字节块大小并按该
 *          粒度补齐长度。所有尝试都不合适时返回原始长度。
 * @param[in] func 目标 SDIO 功能
 * @param[in] size 原始传输字节数
 * @return 调整后的传输字节数，可能等于原始长度
 */
uint32_t sdio_align_size(struct sdio_func *func, uint32_t size)
{
    uint32_t orig_sz;
    uint32_t block_sz, byte_sz;
    unsigned chunk_sz;

    orig_sz = size;

    /*
     * Do a first check with the controller, in case it
     * wants to increase the size up to a point where it
     * might need more than one block.
     */
    size    = mmc_align_data_size(func->card, size);

    /*
     * If we can still do this with just a byte transfer, then
     * we're done.
     */
    if (size <= sdio_max_byte_size(func)) {
        return size;
    }

    if (func->card->cccr.multi_block) {
        /*
         * Check if the transfer is already block aligned
         */
        if (umod32(size, func->cur_blocksize) == 0) {
            return size;
        }

        /*
         * Realign it so that it can be done with one request,
         * and recheck if the controller still likes it.
         */
        block_sz = udiv32((size + func->cur_blocksize - 1), func->cur_blocksize) * func->cur_blocksize;
        block_sz = mmc_align_data_size(func->card, block_sz);

        /*
         * This value is only good if it is still just
         * one request.
         */
        if (umod32(block_sz, func->cur_blocksize) == 0) {
            return block_sz;
        }

        /*
         * We failed to do one request, but at least try to
         * pad the remainder properly.
         */
        byte_sz = mmc_align_data_size(func->card, umod32(size, func->cur_blocksize));

        if (byte_sz <= sdio_max_byte_size(func)) {
            block_sz = udiv32(size, func->cur_blocksize);
            return block_sz * func->cur_blocksize + byte_sz;
        }
    } else {
        /*
         * We need multiple requests, so first check that the
         * controller can handle the chunk size;
         */
        chunk_sz = mmc_align_data_size(func->card, sdio_max_byte_size(func));

        if (chunk_sz == sdio_max_byte_size(func)) {
            /*
             * Fix up the size of the remainder (if any)
             */
            byte_sz = umod32(orig_sz, chunk_sz);

            if (byte_sz) {
                byte_sz = mmc_align_data_size(func->card, byte_sz);
            }

            return udiv32(orig_sz, chunk_sz) * chunk_sz + byte_sz;
        }
    }

    /*
     * The controller is simply incapable of transferring the size
     * we want in decent manner, so just return the original size.
     */
    return orig_sz;
}

VMM_ERR_XPORT_SYMBOL(sdio_align_size);

/**
 * @brief 把任意长度的 SDIO 数据传输拆分为若干 CMD53 命令
 * @details 当功能支持多块传输且长度超过字节模式上限时，先以块模式发送：
 *          每次取“剩余长度除以当前块大小”的块数，并受主机最大块数与
 *          IO_RW_EXTENDED 的 511 块上限约束，逐次调用 mmc_io_rw_extended，
 *          成功后推进缓冲区，地址自增模式下同时推进地址。
 *          剩余不足一个块的部分改用字节模式发送，每次长度不超过
 *          sdio_max_byte_size，以 blocks 为 0 调用 mmc_io_rw_extended。
 * @param[in] func 目标 SDIO 功能
 * @param[in] write 非 0 表示写，0 表示读
 * @param[in] addr 功能内起始地址
 * @param[in] incr_addr 非 0 表示地址随传输递增，0 表示固定地址（FIFO）
 * @param[in,out] buf 数据缓冲区
 * @param[in] size 需要传输的总字节数
 * @return VMM_OK 表示全部传输成功，否则返回首个失败命令的错误码
 */
static int sdio_io_rw_ext_helper(struct sdio_func *func, int write, unsigned addr, int incr_addr, uint8_t *buf, unsigned size)
{
    unsigned remainder = size;
    unsigned max_blocks;
    int      ret;

    /* Do the bulk of the transfer using block mode (if supported). */
    if (func->card->cccr.multi_block && (size > sdio_max_byte_size(func))) {
        /* Blocks per command is limited by host count, host transfer
         * size and the maximum for IO_RW_EXTENDED of 511 blocks. */
        max_blocks = min(func->card->host->max_block_count, 511u);

        while (remainder >= func->cur_blocksize) {
            unsigned blocks;

            blocks = udiv32(remainder, func->cur_blocksize);

            if (blocks > max_blocks) {
                blocks = max_blocks;
            }

            size = blocks * func->cur_blocksize;

            ret  = mmc_io_rw_extended(func->card, write, func->num, addr, incr_addr, buf, blocks, func->cur_blocksize);

            if (ret) {
                return ret;
            }

            remainder -= size;
            buf += size;

            if (incr_addr) {
                addr += size;
            }
        }
    }

    /* Write the remainder using byte mode. */
    while (remainder > 0) {
        size = min(remainder, sdio_max_byte_size(func));

        /* Indicate byte mode by setting "blocks" = 0 */
        ret  = mmc_io_rw_extended(func->card, write, func->num, addr, incr_addr, buf, 0, size);

        if (ret) {
            return ret;
        }

        remainder -= size;
        buf += size;

        if (incr_addr) {
            addr += size;
        }
    }

    return 0;
}

/**
 * @brief 从 SDIO 功能地址空间读取一个字节
 * @details 通过 CMD52 读取 func->num 号功能中指定地址的寄存器。
 * @param[in] func 目标 SDIO 功能
 * @param[in] addr 要读取的地址
 * @param[out] err_ret 非 NULL 时先清零，失败时写入错误码
 * @return 读取到的字节；读取失败时返回 0xFF
 */
uint8_t sdio_readb(struct sdio_func *func, uint32_t addr, int *err_ret)
{
    int     ret;
    uint8_t val;

    BUG_ON(!func);

    if (err_ret) {
        *err_ret = 0;
    }

    ret = mmc_io_rw_direct(func->card, 0, func->num, addr, 0, &val);

    if (ret) {
        if (err_ret) {
            *err_ret = ret;
        }

        return 0xFF;
    }

    return val;
}

VMM_ERR_XPORT_SYMBOL(sdio_readb);

/**
 * @brief 向 SDIO 功能地址空间写入一个字节
 * @details 通过 CMD52 把字节 b 写入 func->num 号功能中指定地址的寄存器。
 * @param[in] func 目标 SDIO 功能
 * @param[in] b 要写入的字节
 * @param[in] addr 要写入的地址
 * @param[out] err_ret 非 NULL 时写入本次传输的错误码（成功为 0）
 * @return 无
 */
void sdio_writeb(struct sdio_func *func, uint8_t b, uint32_t addr, int *err_ret)
{
    int ret;

    BUG_ON(!func);

    ret = mmc_io_rw_direct(func->card, 1, func->num, addr, b, NULL);

    if (err_ret) {
        *err_ret = ret;
    }
}

VMM_ERR_XPORT_SYMBOL(sdio_writeb);

/**
 * @brief 写一个字节后立即回读同一地址（RAW 操作）
 * @details 按 SDIO 规范以单条 CMD52 完成“读后写”语义：置位写方向与 RAW
 *          标志，把 write_byte 写入指定地址，同时从响应中取回该地址的
 *          数据。该函数未对 func 做空指针检查。
 * @param[in] func 目标 SDIO 功能
 * @param[in] write_byte 要写入的字节
 * @param[in] addr 目标地址
 * @param[out] err_ret 非 NULL 时写入本次传输的错误码
 * @return 读取到的字节；失败时返回 0xFF
 */
uint8_t sdio_writeb_readb(struct sdio_func *func, uint8_t write_byte, uint32_t addr, int *err_ret)
{
    int     ret;
    uint8_t val;

    ret = mmc_io_rw_direct(func->card, 1, func->num, addr, write_byte, &val);

    if (err_ret) {
        *err_ret = ret;
    }

    if (ret) {
        val = 0xff;
    }

    return val;
}

VMM_ERR_XPORT_SYMBOL(sdio_writeb_readb);

/**
 * @brief 从 SDIO 功能地址空间批量读取数据
 * @details 以地址递增方式调用 sdio_io_rw_ext_helper，按块模式与字节模式
 *          组合完成 count 字节的读取。
 * @param[in] func 目标 SDIO 功能
 * @param[out] dst 接收数据的缓冲区
 * @param[in] addr 起始地址
 * @param[in] count 要读取的字节数
 * @return VMM_OK 表示成功，否则返回传输错误码
 */
int sdio_memcpy_fromio(struct sdio_func *func, void *dst, uint32_t addr, int count)
{
    return sdio_io_rw_ext_helper(func, 0, addr, 1, dst, count);
}

VMM_ERR_XPORT_SYMBOL(sdio_memcpy_fromio);

/**
 * @brief 向 SDIO 功能地址空间批量写入数据
 * @details 以地址递增方式调用 sdio_io_rw_ext_helper，按块模式与字节模式
 *          组合完成 count 字节的写入。
 * @param[in] func 目标 SDIO 功能
 * @param[in] addr 起始地址
 * @param[in] src 包含待写数据的缓冲区
 * @param[in] count 要写入的字节数
 * @return VMM_OK 表示成功，否则返回传输错误码
 */
int sdio_memcpy_toio(struct sdio_func *func, uint32_t addr, void *src, int count)
{
    return sdio_io_rw_ext_helper(func, 1, addr, 1, src, count);
}

VMM_ERR_XPORT_SYMBOL(sdio_memcpy_toio);

/**
 * @brief 从 SDIO 功能的固定地址（FIFO）连续读取数据
 * @details 以地址不自增方式调用 sdio_io_rw_ext_helper，适用于 FIFO 类
 *          寄存器：所有数据都从同一地址读出。
 * @param[in] func 目标 SDIO 功能
 * @param[out] dst 接收数据的缓冲区
 * @param[in] addr FIFO 寄存器地址
 * @param[in] count 要读取的字节数
 * @return VMM_OK 表示成功，否则返回传输错误码
 */
int sdio_readsb(struct sdio_func *func, void *dst, uint32_t addr, int count)
{
    return sdio_io_rw_ext_helper(func, 0, addr, 0, dst, count);
}

VMM_ERR_XPORT_SYMBOL(sdio_readsb);

/**
 * @brief 向 SDIO 功能的固定地址（FIFO）连续写入数据
 * @details 以地址不自增方式调用 sdio_io_rw_ext_helper，适用于 FIFO 类
 *          寄存器：所有数据都写入同一地址。
 * @param[in] func 目标 SDIO 功能
 * @param[in] addr FIFO 寄存器地址
 * @param[in] src 包含待写数据的缓冲区
 * @param[in] count 要写入的字节数
 * @return VMM_OK 表示成功，否则返回传输错误码
 */
int sdio_writesb(struct sdio_func *func, uint32_t addr, void *src, int count)
{
    return sdio_io_rw_ext_helper(func, 1, addr, 0, src, count);
}

VMM_ERR_XPORT_SYMBOL(sdio_writesb);

/**
 * @brief 从 SDIO 功能地址空间读取一个 16 位整数
 * @details 通过 sdio_memcpy_fromio 把 2 个字节读到 func->tmpbuf，再用
 *          strncpy 复制到局部变量返回。代码中保留了按小端转换的 TODO，
 *          当前未做字节序转换。
 * @param[in] func 目标 SDIO 功能
 * @param[in] addr 要读取的地址
 * @param[out] err_ret 非 NULL 时先清零，失败时写入错误码
 * @return 读取到的 16 位值；失败时返回 0xFFFF
 * @note 使用 strncpy 拷贝二进制数据，遇到 0 字节会用 0 填充剩余字节，
 *       且未做小端到 CPU 字节序的转换，属代码现状，本批仅登记不改。
 */
uint16_t sdio_readw(struct sdio_func *func, uint32_t addr, int *err_ret)
{
    int      ret;
    uint16_t val;

    if (err_ret) {
        *err_ret = 0;
    }

    ret = sdio_memcpy_fromio(func, func->tmpbuf, addr, 2);

    if (ret) {
        if (err_ret) {
            *err_ret = ret;
        }

        return 0xFFFF;
    }

    // TODO : print val
    // return vmm_le16_to_cpu((__le16 *)func->tmpbuf);
    strncpy((char *)&val, (char *)func->tmpbuf, 2);
    return val;
}

VMM_ERR_XPORT_SYMBOL(sdio_readw);

/**
 * @brief 向 SDIO 功能地址空间写入一个 16 位整数
 * @details 把 b 转换为小端后放入 func->tmpbuf，再通过 sdio_memcpy_toio
 *          写入 2 个字节。
 * @param[in] func 目标 SDIO 功能
 * @param[in] b 要写入的 16 位值
 * @param[in] addr 要写入的地址
 * @param[out] err_ret 非 NULL 时写入本次传输的错误码
 * @return 无
 */
void sdio_writew(struct sdio_func *func, uint16_t b, uint32_t addr, int *err_ret)
{
    int ret;

    *(__le16 *)func->tmpbuf = vmm_cpu_to_le16(b);

    ret                     = sdio_memcpy_toio(func, addr, func->tmpbuf, 2);

    if (err_ret) {
        *err_ret = ret;
    }
}

VMM_ERR_XPORT_SYMBOL(sdio_writew);

/**
 * @brief 从 SDIO 功能地址空间读取一个 32 位整数
 * @details 通过 sdio_memcpy_fromio 把 4 个字节读到 func->tmpbuf，再用
 *          strncpy 复制到局部变量返回。代码中保留了按小端转换的 TODO，
 *          当前未做字节序转换。
 * @param[in] func 目标 SDIO 功能
 * @param[in] addr 要读取的地址
 * @param[out] err_ret 非 NULL 时先清零，失败时写入错误码
 * @return 读取到的 32 位值；失败时返回 0xFFFFFFFF
 * @note 使用 strncpy 拷贝二进制数据，遇到 0 字节会用 0 填充剩余字节，
 *       且未做小端到 CPU 字节序的转换，属代码现状，本批仅登记不改。
 */
uint32_t sdio_readl(struct sdio_func *func, uint32_t addr, int *err_ret)
{
    int      ret;
    uint32_t val;

    if (err_ret) {
        *err_ret = 0;
    }

    ret = sdio_memcpy_fromio(func, func->tmpbuf, addr, 4);

    if (ret) {
        if (err_ret) {
            *err_ret = ret;
        }

        return 0xFFFFFFFF;
    }

    // TODO : print val
    // return (uint32_t)vmm_le32_to_cpu((__le32 *)func->tmpbuf);
    strncpy((char *)&val, (char *)func->tmpbuf, 4);
    return val;
}

VMM_ERR_XPORT_SYMBOL(sdio_readl);

/**
 * @brief 向 SDIO 功能地址空间写入一个 32 位整数
 * @details 把 b 转换为小端后放入 func->tmpbuf，再通过 sdio_memcpy_toio
 *          写入 4 个字节。
 * @param[in] func 目标 SDIO 功能
 * @param[in] b 要写入的 32 位值
 * @param[in] addr 要写入的地址
 * @param[out] err_ret 非 NULL 时写入本次传输的错误码
 * @return 无
 */
void sdio_writel(struct sdio_func *func, uint32_t b, uint32_t addr, int *err_ret)
{
    int ret;

    *(__le32 *)func->tmpbuf = vmm_cpu_to_le32(b);

    ret                     = sdio_memcpy_toio(func, addr, func->tmpbuf, 4);

    if (err_ret) {
        *err_ret = ret;
    }
}

VMM_ERR_XPORT_SYMBOL(sdio_writel);

/**
 * @brief 从 SDIO 功能 0 的地址空间读取一个字节
 * @details 通过 CMD52 直接访问功能号 0（CCCR/FBR 所在功能）指定地址的
 *          寄存器，用于读取卡级配置信息。
 * @param[in] func 该卡上的任一 SDIO 功能，仅使用其 card 成员
 * @param[in] addr 要读取的地址
 * @param[out] err_ret 非 NULL 时先清零，失败时写入错误码
 * @return 读取到的字节；读取失败时返回 0xFF
 */
unsigned char sdio_f0_readb(struct sdio_func *func, uint32_t addr, int *err_ret)
{
    int           ret;
    unsigned char val;

    BUG_ON(!func);

    if (err_ret) {
        *err_ret = 0;
    }

    ret = mmc_io_rw_direct(func->card, 0, 0, addr, 0, &val);

    if (ret) {
        if (err_ret) {
            *err_ret = ret;
        }

        return 0xFF;
    }

    return val;
}

VMM_ERR_XPORT_SYMBOL(sdio_f0_readb);

/**
 * @brief 向 SDIO 功能 0 的地址空间写入一个字节
 * @details 设计意图是仅允许写厂商自定义的 CCCR 寄存器（0xF0 到 0xFF），
 *          并借助 MMC_QUIRK_LENIENT_FN0 放宽该限制；实际条件表达式在
 *          地址超出范围且卡带有 LENIENT_FN0 怪癖时才拒绝写入。通过
 *          CMD52 以功能号 0 完成写操作。
 * @param[in] func 该卡上的任一 SDIO 功能，仅使用其 card 成员
 * @param[in] b 要写入的字节
 * @param[in] addr 要写入的地址
 * @param[out] err_ret 非 NULL 时写入 VMM_ERR_INVALID 或传输错误码
 * @return 无
 * @note 越界检查条件缺少取反，导致设置 LENIENT_FN0 时反而拒绝 0xF0 到
 *       0xFF 之外的写入，与怪癖语义相反，属代码现状，本批仅登记不改。
 */
void sdio_f0_writeb(struct sdio_func *func, unsigned char b, uint32_t addr, int *err_ret)
{
    int ret;

    BUG_ON(!func);

    if ((addr < 0xF0 || addr > 0xFF) && (func->card->quirks & MMC_QUIRK_LENIENT_FN0)) {
        if (err_ret) {
            *err_ret = VMM_ERR_INVALID;
        }

        return;
    }

    ret = mmc_io_rw_direct(func->card, 1, 0, addr, b, NULL);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (err_ret) {
        *err_ret = ret;
    }
}

VMM_ERR_XPORT_SYMBOL(sdio_f0_writeb);
