/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 drivers/spi/spi-bitbang.c
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 * @file spi-bitbang.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief polling/bitbanging SPI master controller driver utilities
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#include <linux/spi/spi.h>
#include <linux/spi/spi_bitbang.h>

/*----------------------------------------------------------------------*/

/*
 * FIRST PART (OPTIONAL):  word-at-a-time spi_transfer support.
 * Use this for GPIO or shift-register level hardware APIs.
 *
 * spi_bitbang_cs is in spi_device->controller_state, which is unavailable
 * to glue code.  These bitbang setup() and cleanup() routines are always
 * used, though maybe they're called from controller-aware code.
 *
 * chipselect() and friends may use spi_device->controller_data and
 * controller registers as appropriate.
 *
 *
 * NOTE:  SPI controller pins can often be used as GPIO pins instead,
 * which means you could use a bitbang driver either to get hardware
 * working quickly, or testing for differences that aren't speed related.
 */

struct spi_bitbang_cs {
    unsigned nsecs; /* (clock cycle time)/2 */
    uint32_t (*txrx_word)(struct spi_device *spi, unsigned nsecs, uint32_t word, uint8_t bits);
    unsigned (*txrx_bufs)(
        struct spi_device *, uint32_t (*txrx_word)(struct spi_device *spi, unsigned nsecs, uint32_t word, uint8_t bits), unsigned,
        struct spi_transfer *);
};

/**
 * @brief 以 8 位字为单位执行一次 spi_transfer
 *
 * @details 循环直到 len 字节全部处理完：有发送缓冲区时取出一个字节，
 *          调用 txrx_word 完成一次全双工字传输，有接收缓冲区时写回结果。
 *          tx_buf / rx_buf 允许为 NULL（只发或只收）。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] txrx_word 字传输回调
 * @param[in] ns 半周期延时（纳秒），由回调使用
 * @param[in,out] t 传输描述，tx_buf/rx_buf/len/bits_per_word 被使用
 *
 * @return 实际传输的字节数（等于 t->len）
 */

static unsigned bitbang_txrx_8(
    struct spi_device *spi, uint32_t (*txrx_word)(struct spi_device *spi, unsigned nsecs, uint32_t word, uint8_t bits), unsigned ns,
    struct spi_transfer *t)
{
    unsigned       bits  = t->bits_per_word;
    unsigned       count = t->len;
    const uint8_t *tx    = t->tx_buf;
    uint8_t       *rx    = t->rx_buf;

    while (likely(count > 0)) {
        uint8_t word = 0;

        if (tx) {
            word = *tx++;
        }

        word = txrx_word(spi, ns, word, bits);

        if (rx) {
            *rx++ = word;
        }

        count -= 1;
    }

    return t->len - count;
}

/**
 * @brief 以 16 位字为单位执行一次 spi_transfer
 *
 * @details 每次处理 2 字节，循环条件为剩余长度大于 1，保证不会越界访问
 *          半字；余数字节不传输。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] txrx_word 字传输回调
 * @param[in] ns 半周期延时（纳秒）
 * @param[in,out] t 传输描述
 *
 * @return 实际传输的字节数，即 t->len 减去剩余未处理的字节
 */

static unsigned bitbang_txrx_16(
    struct spi_device *spi, uint32_t (*txrx_word)(struct spi_device *spi, unsigned nsecs, uint32_t word, uint8_t bits), unsigned ns,
    struct spi_transfer *t)
{
    unsigned        bits  = t->bits_per_word;
    unsigned        count = t->len;
    const uint16_t *tx    = t->tx_buf;
    uint16_t       *rx    = t->rx_buf;

    while (likely(count > 1)) {
        uint16_t word = 0;

        if (tx) {
            word = *tx++;
        }

        word = txrx_word(spi, ns, word, bits);

        if (rx) {
            *rx++ = word;
        }

        count -= 2;
    }

    return t->len - count;
}

/**
 * @brief 以 32 位字为单位执行一次 spi_transfer
 *
 * @details 每次处理 4 字节，循环条件为剩余长度大于 3；不足 4 字节的尾部
 *          不传输。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] txrx_word 字传输回调
 * @param[in] ns 半周期延时（纳秒）
 * @param[in,out] t 传输描述
 *
 * @return 实际传输的字节数，即 t->len 减去剩余未处理的字节
 */

static unsigned bitbang_txrx_32(
    struct spi_device *spi, uint32_t (*txrx_word)(struct spi_device *spi, unsigned nsecs, uint32_t word, uint8_t bits), unsigned ns,
    struct spi_transfer *t)
{
    unsigned        bits  = t->bits_per_word;
    unsigned        count = t->len;
    const uint32_t *tx    = t->tx_buf;
    uint32_t       *rx    = t->rx_buf;

    while (likely(count > 3)) {
        uint32_t word = 0;

        if (tx) {
            word = *tx++;
        }

        word = txrx_word(spi, ns, word, bits);

        if (rx) {
            *rx++ = word;
        }

        count -= 4;
    }

    return t->len - count;
}

/**
 * @brief 根据传输参数的位宽选择逐字收发例程并计算半周期延时
 *
 * @details 位宽优先取 t->bits_per_word，为 0 时回退到 spi->bits_per_word；
 *          不大于 8、16、32 位时分别选择 bitbang_txrx_8/16/32，超过 32 位
 *          返回 -EINVAL。时钟优先取 t->speed_hz，为 0 时回退到
 *          spi->max_speed_hz；nsecs = (1e9 / 2) / hz，若该值超过
 *          MAX_UDELAY_MS 对应的纳秒上限则返回 -EINVAL。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] t 传输描述，可为 NULL（此时全部使用设备默认值）
 *
 * @return 0 表示成功；位宽或延时超范围返回 -EINVAL
 */

int spi_bitbang_setup_transfer(struct spi_device *spi, struct spi_transfer *t)
{
    struct spi_bitbang_cs *cs = spi->controller_state;
    uint8_t                bits_per_word;
    uint32_t               hz;

    if (t) {
        bits_per_word = t->bits_per_word;
        hz            = t->speed_hz;
    } else {
        bits_per_word = 0;
        hz            = 0;
    }

    /* spi_transfer level calls that work per-word */
    if (!bits_per_word) {
        bits_per_word = spi->bits_per_word;
    }

    if (bits_per_word <= 8) {
        cs->txrx_bufs = bitbang_txrx_8;
    } else if (bits_per_word <= 16) {
        cs->txrx_bufs = bitbang_txrx_16;
    } else if (bits_per_word <= 32) {
        cs->txrx_bufs = bitbang_txrx_32;
    } else {
        return -EINVAL;
    }

    /* nsecs = (clock period)/2 */
    if (!hz) {
        hz = spi->max_speed_hz;
    }

    if (hz) {
        cs->nsecs = udiv64((1000000000 / 2), hz);

        if (cs->nsecs > (MAX_UDELAY_MS * 1000 * 1000)) {
            return -EINVAL;
        }
    }

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bitbang_setup_transfer);

/**
 * @brief 逐字 I/O 模式的默认 setup 实现
 *
 * @details 若 spi->controller_state 为空则分配并挂上 spi_bitbang_cs；
 *          按 SPI_CPOL|SPI_CPHA 从 bitbang->txrx_word 表中选择字传输回调，
 *          缺失则返回 -EINVAL；随后调用 setup_transfer 计算延时参数。
 *          最后在 bitbang->lock 保护下，若控制器空闲则先取消片选并延时
 *          半个时钟周期。
 *
 * @param[in] spi 目标 SPI 设备
 *
 * @return 0 表示成功；内存不足返回 -ENOMEM，参数非法返回 -EINVAL，
 *         或透传 setup_transfer 的错误码
 */
int spi_bitbang_setup(struct spi_device *spi)
{
    struct spi_bitbang_cs *cs = spi->controller_state;
    struct spi_bitbang    *bitbang;
    int                    retval;
    uint64_t               flags;

    bitbang = spi_master_get_devdata(spi->master);

    if (!cs) {
        cs = kzalloc(sizeof(*cs), GFP_KERNEL);

        if (!cs) {
            return -ENOMEM;
        }

        spi->controller_state = cs;
    }

    /* per-word shift register access, in hardware or bitbanging */
    cs->txrx_word = bitbang->txrx_word[spi->mode & (SPI_CPOL | SPI_CPHA)];

    if (!cs->txrx_word) {
        return -EINVAL;
    }

    retval = bitbang->setup_transfer(spi, NULL);

    if (retval < 0) {
        return retval;
    }

    dev_dbg(&spi->dev, "%s, %u nsec/bit\n", __func__, 2 * cs->nsecs);

    /* NOTE we _need_ to call chipselect() early, ideally with adapter
     * setup, unless the hardware defaults cooperate to avoid confusion
     * between normal (active low) and inverted chipselects.
     */

    /* deselect chip (low or high) */
    spin_lock_irq_save(&bitbang->lock, flags);

    if (!bitbang->busy) {
        bitbang->chipselect(spi, BITBANG_CS_INACTIVE);
        ndelay(cs->nsecs);
    }

    spin_unlock_irq_restore(&bitbang->lock, flags);

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bitbang_setup);

/**
 * @brief 逐字 I/O 模式的默认 cleanup 实现：释放设备控制器状态
 *
 * @param[in] spi 目标 SPI 设备，其 controller_state 被释放
 */
void spi_bitbang_cleanup(struct spi_device *spi)
{
    kfree(spi->controller_state);
}

EXPORT_SYMBOL_GPL(spi_bitbang_cleanup);

/**
 * @brief 默认的逐字传输入口，转调当前选定的 txrx_bufs 例程
 *
 * @details 从 controller_state 取出 nsecs 与 txrx_word，调用 txrx_bufs。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] t 传输描述
 *
 * @return txrx_bufs 返回的实际传输字节数
 */

static int spi_bitbang_bufs(struct spi_device *spi, struct spi_transfer *t)
{
    struct spi_bitbang_cs *cs    = spi->controller_state;
    unsigned               nsecs = cs->nsecs;

    return cs->txrx_bufs(spi, cs->txrx_word, nsecs, t);
}

/*----------------------------------------------------------------------*/

/**
 * @brief 消息队列开始处理前调用，标记控制器忙
 *
 * @details 在 bitbang->lock 保护下置 busy = 1，避免 setup 期间并发操作片选。
 *
 * @param[in] spi SPI 控制器
 *
 * @return 恒为 0
 */

static int spi_bitbang_prepare_hardware(struct spi_master *spi)
{
    struct spi_bitbang *bitbang;
    uint64_t            flags;

    bitbang = spi_master_get_devdata(spi);

    spin_lock_irq_save(&bitbang->lock, flags);
    bitbang->busy = 1;
    spin_unlock_irq_restore(&bitbang->lock, flags);

    return 0;
}

/**
 * @brief 逐条执行一条 spi_message 中的全部 spi_transfer
 *
 * @details 实现要点：
 *          1. 遍历 m->transfers，若某 transfer 指定了 speed_hz 或
 *             bits_per_word 则先调用 setup_transfer 更新参数；
 *          2. cs_change 为真时先激活片选并延时；
 *          3. 校验 tx_buf/rx_buf 至少有一个，否则以 -EINVAL 结束；
 *          4. 调用 txrx_bufs 传输，累加 actual_length；返回值不等于
 *             t->len 时，若为非负则转为 -EREMOTEIO 并终止；
 *          5. 处理 delay_usecs，并在需要时于消息中途短暂取消片选；
 *          6. 结束后视情况取消片选，调用 spi_finalize_current_message。
 *          延时使用固定的 100 纳秒（代码中的 FIXME 已注明该值不准确）。
 *
 * @param[in] master SPI 控制器
 * @param[in,out] m 待处理的消息，status 与 actual_length 会被更新
 *
 * @return 0 表示全部传输成功，否则为负错误码
 */

static int spi_bitbang_transfer_one(struct spi_master *master, struct spi_message *m)
{
    struct spi_bitbang  *bitbang;
    unsigned             nsecs;
    struct spi_transfer *t = NULL;
    unsigned             cs_change;
    int                  status;
    int                  do_setup = -1;
    struct spi_device   *spi      = m->spi;

    bitbang                       = spi_master_get_devdata(master);

    /* FIXME this is made-up ... the correct value is known to
     * word-at-a-time bitbang code, and presumably chipselect()
     * should enforce these requirements too?
     */
    nsecs                         = 100;

    cs_change                     = 1;
    status                        = 0;

    list_for_each_entry(t, &m->transfers, transfer_list)
    {

        /* override speed or wordsize? */
        if (t->speed_hz || t->bits_per_word) {
            do_setup = 1;
        }

        /* init (-1) or override (1) transfer params */
        if (do_setup != 0) {
            status = bitbang->setup_transfer(spi, t);

            if (status < 0) {
                break;
            }

            if (do_setup == -1) {
                do_setup = 0;
            }
        }

        /* set up default clock polarity, and activate chip;
         * this implicitly updates clock and spi modes as
         * previously recorded for this device via setup().
         * (and also deselects any other chip that might be
         * selected ...)
         */
        if (cs_change) {
            bitbang->chipselect(spi, BITBANG_CS_ACTIVE);
            ndelay(nsecs);
        }

        cs_change = t->cs_change;

        if (!t->tx_buf && !t->rx_buf && t->len) {
            status = -EINVAL;
            break;
        }

        /* transfer data.  the lower level code handles any
         * new dma mappings it needs. our caller always gave
         * us dma-safe buffers.
         */
        if (t->len) {
            /* REVISIT dma API still needs a designated
             * DMA_ADDR_INVALID; ~0 might be better.
             */
            if (!m->is_dma_mapped) {
                t->rx_dma = t->tx_dma = 0;
            }

            status = bitbang->txrx_bufs(spi, t);
        }

        if (status > 0) {
            m->actual_length += status;
        }

        if (status != t->len) {
            /* always report some kind of error */
            if (status >= 0) {
                status = -EREMOTEIO;
            }

            break;
        }

        status = 0;

        /* protocol tweaks before next transfer */
        if (t->delay_usecs) {
            udelay(t->delay_usecs);
        }

        if (cs_change && !list_is_last(&t->transfer_list, &m->transfers)) {
            /* sometimes a short mid-message deselect of the chip
             * may be needed to terminate a mode or command
             */
            ndelay(nsecs);
            bitbang->chipselect(spi, BITBANG_CS_INACTIVE);
            ndelay(nsecs);
        }
    }

    m->status = status;

    /* normally deactivate chipselect ... unless no error and
     * cs_change has hinted that the next message will probably
     * be for this chip too.
     */
    if (!(status == 0 && cs_change)) {
        ndelay(nsecs);
        bitbang->chipselect(spi, BITBANG_CS_INACTIVE);
        ndelay(nsecs);
    }

    spi_finalize_current_message(master);

    return status;
}

/**
 * @brief 消息队列处理完毕后调用，清除控制器忙标志
 *
 * @details 在 bitbang->lock 保护下置 busy = 0。
 *
 * @param[in] spi SPI 控制器
 *
 * @return 恒为 0
 */

static int spi_bitbang_unprepare_hardware(struct spi_master *spi)
{
    struct spi_bitbang *bitbang;
    uint64_t            flags;

    bitbang = spi_master_get_devdata(spi);

    spin_lock_irq_save(&bitbang->lock, flags);
    bitbang->busy = 0;
    spin_unlock_irq_restore(&bitbang->lock, flags);

    return 0;
}

/*----------------------------------------------------------------------*/

/**
 * @brief 启动一个轮询/位翻转（bitbang）SPI 控制器驱动
 *
 * @details 实现要点：
 *          1. 校验 master 与 chipselect 回调非空，否则返回 -EINVAL；
 *          2. 初始化 bitbang->lock；未指定 mode_bits 时补上
 *             SPI_CPOL | SPI_CPHA | bitbang->flags；
 *          3. 若控制器已自带 transfer 回调则拒绝重复接管；
 *          4. 安装 prepare/unprepare/transfer_one_message 三个回调；
 *          5. 未提供 txrx_bufs 时启用默认的逐字路径，并在 master 未指定
 *             setup 时安装 spi_bitbang_setup / spi_bitbang_cleanup；
 *          6. 调用 spi_register_master 注册控制器。
 *
 * @param[in,out] bitbang 驱动私有结构，回调与 master 字段会被使用
 *
 * @return 恒为 0
 *
 * @note spi_register_master 失败时虽然调用了 spi_master_put，但仍返回 0，
 *       调用者无法感知注册失败。
 */
int spi_bitbang_start(struct spi_bitbang *bitbang)
{
    struct spi_master *master = bitbang->master;
    int                ret;

    if (!master || !bitbang->chipselect) {
        return -EINVAL;
    }

    spin_lock_init(&bitbang->lock);

    if (!master->mode_bits) {
        master->mode_bits = SPI_CPOL | SPI_CPHA | bitbang->flags;
    }

    if (master->transfer || master->transfer_one_message) {
        return -EINVAL;
    }

    master->prepare_transfer_hardware   = spi_bitbang_prepare_hardware;
    master->unprepare_transfer_hardware = spi_bitbang_unprepare_hardware;
    master->transfer_one_message        = spi_bitbang_transfer_one;

    if (!bitbang->txrx_bufs) {
        bitbang->use_dma   = 0;
        bitbang->txrx_bufs = spi_bitbang_bufs;

        if (!master->setup) {
            if (!bitbang->setup_transfer) {
                bitbang->setup_transfer = spi_bitbang_setup_transfer;
            }

            master->setup   = spi_bitbang_setup;
            master->cleanup = spi_bitbang_cleanup;
        }
    }

    /* driver may get busy before register() returns, especially
     * if someone registered boardinfo for devices
     */
    ret = spi_register_master(spi_master_get(master));

    if (ret) {
        spi_master_put(master);
    }

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bitbang_start);

/**
 * @brief 停止 bitbang 控制器并注销 SPI master
 *
 * @details 调用 spi_unregister_master 注销 bitbang->master。
 *
 * @param[in] bitbang 驱动私有结构
 *
 * @return 恒为 0
 */
int spi_bitbang_stop(struct spi_bitbang *bitbang)
{
    spi_unregister_master(bitbang->master);

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bitbang_stop);

#if 0
MODULE_LICENSE("GPL");
#endif /* 0 */
