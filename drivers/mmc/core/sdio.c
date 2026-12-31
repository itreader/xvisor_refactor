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
 * @file sdio.c
 * @author Pramod Kanni (kanni.pramod@gmail.com)
 * @brief SDIO card enumeration framework
 *
 * The source has been largely adapted from linux:
 * drivers/mmc/core/sdio.c
 *
 * Copyright 2006-2007 Pierre Ossman
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <linux/jiffies.h>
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
#include "sdio_bus.h"
#include "sdio_io.h"

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/**
 * @brief 解析 MANFID 元组（厂商与设备号）
 *
 * @details 从元组数据中取小端 16 位厂商号与设备号；若解析的是某个功能
 *          的 CIS 则写入 func，否则写入卡的公共 CIS 字段。size 未校验，
 *          由 cis_tpl_parse 保证至少 4 字节。
 *
 * @param[in,out] card MMC 卡
 * @param[in,out] func SDIO 功能，NULL 表示公共 CIS
 * @param[in] buf 元组数据
 * @param[in] size 元组长度（未使用）
 *
 * @return 恒返回 0
 */
static int cistpl_manfid(struct mmc_card *card, struct sdio_func *func, const unsigned char *buf, unsigned size)
{
    uint32_t vendor, device;

    /* TPLMID_MANF */
    vendor = buf[0] | (buf[1] << 8);

    /* TPLMID_CARD */
    device = buf[2] | (buf[3] << 8);

    if (func) {
        func->vendor = vendor;
        func->device = device;
    } else {
        card->cis.vendor = vendor;
        card->cis.device = device;
    }

    return 0;
}

static const unsigned char speed_val[16] = {0, 10, 12, 13, 15, 20, 25, 30, 35, 40, 45, 50, 55, 60, 70, 80};
static const uint32_t      speed_unit[8] = {10000, 100000, 1000000, 10000000, 0, 0, 0, 0};

typedef int(tpl_parse_t)(struct mmc_card *, struct sdio_func *, const unsigned char *, unsigned);

struct cis_tpl {
    unsigned char code;
    unsigned char min_size;
    tpl_parse_t  *parse;
};

/**
 * @brief 在元组解析表中查找并解析一个 CIS 元组
 *
 * @details 线性查找 code 对应的表项：找不到时返回 VMM_ERR_NOENT；找到
 *          后校验长度不小于 min_size，否则返回 VMM_ERR_INVALID；表项有
 *          解析函数则调用之，没有则返回 VMM_ERR_ILSEQ 表示“已知但不
 *          解析”。除 ILSEQ 与 NOENT 外的错误会打印带元组名、编码与长度
 *          的错误日志。
 *
 * @param[in,out] card MMC 卡
 * @param[in,out] func SDIO 功能，可为 NULL
 * @param[in] tpl_descr 元组描述名，用于日志
 * @param[in] tpl 解析表
 * @param[in] tpl_count 解析表项数
 * @param[in] code 元组编码
 * @param[in] buf 元组数据
 * @param[in] size 元组数据长度
 *
 * @return 0 表示解析成功；否则为 NOENT、ILSEQ、INVALID 或解析函数
 *         返回的错误码
 */
static int cis_tpl_parse(
    struct mmc_card *card, struct sdio_func *func, const char *tpl_descr, const struct cis_tpl *tpl, int tpl_count, unsigned char code,
    const unsigned char *buf, unsigned size)
{
    int i, ret;

    /* look for a matching code in the table */
    for (i = 0; i < tpl_count; i++, tpl++) {
        if (tpl->code == code) {
            break;
        }
    }

    if (i < tpl_count) {
        if (size >= tpl->min_size) {
            if (tpl->parse) {
                ret = tpl->parse(card, func, buf, size);
            } else {
                ret = VMM_ERR_ILSEQ; /* known tuple, not parsed */
            }
        } else {
            /* invalid tuple */
            ret = VMM_ERR_INVALID;
        }

        if (ret && ret != VMM_ERR_ILSEQ && ret != VMM_ERR_NOENT) {
            vmm_lerror("%s: bad %s tuple 0x%02x (%u bytes)\n", mmc_hostname(card->host), tpl_descr, code, size);
        }
    } else {
        /* unknown tuple */
        ret = VMM_ERR_NOENT;
    }

    return ret;
}

/**
 * @brief 解析公共 CIS 中的 FUNCE 元组（0 型）
 *
 * @details 该类型只对功能 0（公共 CIS）有效，传入 func 非空即报错。
 *          读取 FN0 的块大小，并用最高传输速率字节拆成“数值索引”与
 *          “单位索引”查表相乘得到 max_dtr。
 *
 * @param[in,out] card MMC 卡，写入 cis.blksize 与 cis.max_dtr
 * @param[in] func SDIO 功能，必须为 NULL
 * @param[in] buf 元组数据
 * @param[in] size 元组长度（未使用）
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示被错误地用于功能 CIS
 */
static int cistpl_funce_common(struct mmc_card *card, struct sdio_func *func, const unsigned char *buf, unsigned size)
{
    /* Only valid for the common CIS (function 0) */
    if (func) {
        return VMM_ERR_INVALID;
    }

    /* TPLFE_FN0_BLK_SIZE */
    card->cis.blksize = buf[1] | (buf[2] << 8);

    /* TPLFE_MAX_TRAN_SPEED */
    card->cis.max_dtr = speed_val[(buf[3] >> 3) & 15] * speed_unit[buf[3] & 7];

    DPRINTF("%s : max transfer speed (%d)\n", card->cis.max_dtr);

    return 0;
}

/**
 * @brief 解析功能 CIS 中的 FUNCE 元组（1 型）
 *
 * @details 只对功能 1..7 有效。最小长度随 SDIO 规范版本不同（1.00 为
 *          28 字节，其余为 42 字节）。读取最大块大小；1.1 及以上版本
 *          还读取使能超时（单位 10ms），1.00 版本退化为 1 秒。
 *
 * @param[in] card MMC 卡（未使用）
 * @param[in,out] func SDIO 功能，写入 max_blocksize 与 enable_timeout
 * @param[in] buf 元组数据
 * @param[in] size 元组长度
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示 func 为空或长度不足
 */
static int cistpl_funce_func(struct mmc_card *card, struct sdio_func *func, const unsigned char *buf, unsigned size)
{
    unsigned vsn;
    unsigned min_size;

    /* Only valid for the individual function's CIS (1-7) */
    if (!func) {
        return VMM_ERR_INVALID;
    }

    /*
     * This tuple has a different length depending on the SDIO spec
     * version.
     */
    vsn      = func->card->cccr.sdio_vsn;
    min_size = (vsn == SDIO_SDIO_REV_1_00) ? 28 : 42;

    if (size < min_size) {
        return VMM_ERR_INVALID;
    }

    /* TPLFE_MAX_BLK_SIZE */
    func->max_blocksize = buf[12] | (buf[13] << 8);

    /* TPLFE_ENABLE_TIMEOUT_VAL, present in ver 1.1 and above */
    if (vsn > SDIO_SDIO_REV_1_00) {
        func->enable_timeout = (buf[28] | (buf[29] << 8)) * 10;
    } else {
        func->enable_timeout = jiffies_to_msecs(HZ);
    }

    return 0;
}

/*
 * Known TPLFE_TYPEs table for CISTPL_FUNCE tuples.
 *
 * Note that, unlike PCMCIA, CISTPL_FUNCE tuples are not parsed depending
 * on the TPLFID_FUNCTION value of the previous CISTPL_FUNCID as on SDIO
 * TPLFID_FUNCTION is always hardcoded to 0x0C.
 */
static const struct cis_tpl cis_tpl_funce_list[] = {
    {0x00, 4, cistpl_funce_common},
    {0x01, 0, cistpl_funce_func},
    {0x04, 1 + 1 + 6,
     /* CISTPL_FUNCE_LAN_NODE_ID */},
};

/**
 * @brief 解析 FUNCE 元组的外层入口
 *
 * @details 长度不足 1 字节直接失败；否则以首字节作为 TPLFE_TYPE 在
 *          cis_tpl_funce_list 中查找具体解析函数。
 *
 * @param[in,out] card MMC 卡
 * @param[in,out] func SDIO 功能，可为 NULL
 * @param[in] buf 元组数据
 * @param[in] size 元组长度
 *
 * @return 0 表示成功，否则为长度或子解析函数的错误码
 */
static int cistpl_funce(struct mmc_card *card, struct sdio_func *func, const unsigned char *buf, unsigned size)
{
    if (size < 1) {
        return VMM_ERR_INVALID;
    }

    return cis_tpl_parse(card, func, "CISTPL_FUNCE", cis_tpl_funce_list, array_size(cis_tpl_funce_list), buf[0], buf, size);
}

/* Known TPL_CODEs table for CIS tuples */
static const struct cis_tpl cis_tpl_list[] = {
    {0x15, 3, /* cistpl_vers_1 */},
    {0x20, 4, cistpl_manfid},
    {0x21, 2, /* cistpl_funcid */},
    {0x22, 0, cistpl_funce},
};

/**
 * @brief 读取并解析一段 CIS 链
 *
 * @details 先从 FBR 的 CIS 指针（3 个字节，小端拼成地址）得到起始偏移；
 *          然后逐个读取元组编码与长度：0xff 表示结束，0x00 为空项直接
 *          跳过，长度 0xff 也表示结束。对每个元组分配临时缓冲读入数据并
 *          调用 cis_tpl_parse，未知或未解析的元组会被丢弃并继续；其他
 *          结果（成功或真正的错误）都会结束循环。
 *
 * @param[in,out] card MMC 卡
 * @param[in] func SDIO 功能，NULL 表示公共 CIS
 *
 * @return 0 表示读取到结束标记；否则返回 IO、内存或解析错误码
 */
static int sdio_read_cis(struct mmc_card *card, struct sdio_func *func)
{
    int ret;
    struct sdio_func_tuple *this;
    unsigned i, ptr = 0;

    /*
     * Note that this works for the common CIS (function number 0) as
     * well as a function's CIS * since SDIO_CCCR_CIS and SDIO_FBR_CIS
     * have the same offset.
     */
    for (i = 0; i < 3; i++) {
        unsigned char x, fn;

        if (func) {
            fn = func->num;
        } else {
            fn = 0;
        }

        ret = mmc_io_rw_direct(card, 0, 0, SDIO_FBR_BASE(fn) + SDIO_FBR_CIS + i, 0, &x);

        if (ret) {
            return ret;
        }

        ptr |= x << (i * 8);
    }

    do {
        unsigned char tpl_code, tpl_link;

        ret = mmc_io_rw_direct(card, 0, 0, ptr++, 0, &tpl_code);

        if (ret) {
            break;
        }

        /* 0xff means we're done */
        if (tpl_code == 0xff) {
            break;
        }

        /* null entries have no link field or data */
        if (tpl_code == 0x00) {
            continue;
        }

        ret = mmc_io_rw_direct(card, 0, 0, ptr++, 0, &tpl_link);

        if (ret) {
            break;
        }

        /* a size of 0xff also means we're done */
        if (tpl_link == 0xff) {
            break;
        }

        this = vmm_malloc(sizeof(*this) + tpl_link);

        if (!this) {
            return VMM_ERR_NOMEM;
        }

        for (i = 0; i < tpl_link; i++) {
            ret = mmc_io_rw_direct(card, 0, 0, ptr + i, 0, &this->data[i]);

            if (ret) {
                break;
            }
        }

        if (ret) {
            vmm_free(this);
            break;
        }

        /* Try to parse the CIS tuple */
        ret = cis_tpl_parse(card, func, "CIS", cis_tpl_list, array_size(cis_tpl_list), tpl_code, this->data, tpl_link);

        if (ret == VMM_ERR_ILSEQ || ret == VMM_ERR_NOENT) {
            /*
             * The tuple is unknown or known but not parsed.
             */
            vmm_free(this);

            /* keep on analyzing tuples */
            ret = 0;
        } else {
            /*
             * We don't need the tuple anymore if it was
             * successfully parsed by the SDIO core or if it is
             * not going to be queued for a driver.
             */
            vmm_free(this);
        }

        ptr += tpl_link;
    } while (!ret);

    return ret;
}

/**
 * @brief 读取卡的公共 CIS
 *
 * @details 以 func 为 NULL 调用 sdio_read_cis。
 *
 * @param[in,out] card MMC 卡
 *
 * @return 0 表示成功，否则为读取或解析错误码
 */
int sdio_read_common_cis(struct mmc_card *card)
{
    return sdio_read_cis(card, NULL);
}

/**
 * @brief 读取某个功能的 CIS
 *
 * @details 读取成功后，若该功能未在 CIS 中给出厂商/设备号，则从卡的
 *          公共 CIS 复制一份，因为功能级 ID 是可选的。
 *
 * @param[in,out] func SDIO 功能
 *
 * @return 0 表示成功，否则为读取或解析错误码
 */
int sdio_read_func_cis(struct sdio_func *func)
{
    int ret;

    ret = sdio_read_cis(func->card, func);

    if (ret) {
        return ret;
    }

    /*
     * Vendor/device id is optional for function CIS, so
     * copy it from the card structure as needed.
     */
    if (func->vendor == 0) {
        func->vendor = func->card->cis.vendor;
        func->device = func->card->cis.device;
    }

    return 0;
}

/**
 * @brief 发送 IO_SEND_OP_COND 并解析卡能力
 *
 * @details 先发 CMD0 让卡进入空闲，再发 SD_IO_SEND_OP_COND（R4 响应）。
 *          随后的循环本意是反复协商工作电压直到响应置位 busy 位，但当前
 *          实现只要一次发送成功就无条件 break，因此实际只协商一次。
 *          SPI 模式下再读一次 OCR。最后由响应填写卡的版本、OCR、高容量
 *          标志与 RCA。
 *
 * @param[in] host MMC 主机控制器
 * @param[out] card MMC 卡，写入 ocr、high_capacity、rca 等字段
 *
 * @return VMM_OK 表示成功；命令失败返回其错误码，轮询超时返回
 *         VMM_ERR_TIMEDOUT
 *
 * @note 循环体中的 else 分支总是 break，使 OCR_BUSY 轮询与超时判断
 *       失效；属代码现状，本批仅登记不改。
 */
static int sdio_send_io_op_cond(struct mmc_host *host, struct mmc_card *card)
{
    int            err;
    int            timeout = 10;
    struct mmc_cmd cmd;

    /* Some cards seem to need this */
    mmc_go_idle(host);

    /* Asking to the card its capabilities */
    cmd.cmdidx      = SD_IO_SEND_OP_COND;
    cmd.resp_type   = MMC_RSP_R4;
    cmd.cmdarg      = 0;
    cmd.response[0] = 0;

    err             = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    vmm_udelay(1000);

    do {
        cmd.cmdidx    = SD_IO_SEND_OP_COND;
        cmd.resp_type = MMC_RSP_R4;
        cmd.cmdarg    = (mmc_host_is_spi(host) ? 0 : (host->voltages & (cmd.response[0] & OCR_VOLTAGE_MASK)) | (cmd.response[0] & OCR_ACCESS_MODE));

        if (host->caps & MMC_CAP_MODE_HC) {
            cmd.cmdarg |= OCR_HCS;
        }

        cmd.response[0] = 0;

        err             = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        } else {
            break;
        }

        vmm_udelay(1000);
    } while (!(cmd.response[0] & OCR_BUSY) && timeout--);

    if (timeout <= 0) {
        return VMM_ERR_TIMEDOUT;
    }

    if (mmc_host_is_spi(host)) { /* read OCR for spi */
        cmd.cmdidx    = MMC_CMD_SPI_READ_OCR;
        cmd.resp_type = MMC_RSP_R3;
        cmd.cmdarg    = 0;

        err           = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }
    }

    card->version       = MMC_VERSION_UNKNOWN;
    card->ocr           = cmd.response[0];
    card->high_capacity = ((card->ocr & OCR_HCS) == OCR_HCS);
    card->rca           = 0;

    return VMM_OK;
}

/**
 * @brief 读取功能的基本信息寄存器（FBR）
 *
 * @details 读 STD_IF 的低 4 位作为功能类别；若为 0x0f 表示需要扩展
 *          编码，再读 STD_IF_EXT 覆盖。结果写入 func->class。
 *
 * @param[out] func SDIO 功能
 *
 * @return 0 表示成功，否则为 IO 读写错误码
 */
static int sdio_read_fbr(struct sdio_func *func)
{
    int           ret;
    unsigned char data;

    ret = mmc_io_rw_direct(func->card, 0, 0, SDIO_FBR_BASE(func->num) + SDIO_FBR_STD_IF, 0, &data);

    if (ret) {
        goto out;
    }

    data &= 0x0f;

    if (data == 0x0f) {
        ret = mmc_io_rw_direct(func->card, 0, 0, SDIO_FBR_BASE(func->num) + SDIO_FBR_STD_IF_EXT, 0, &data);

        if (ret) {
            goto out;
        }
    }

    func->class = data;
    DPRINTF("sdio_read_fbr : function class (%x)\n", func->class);

out:
    return ret;
}

/**
 * @brief 读取并解析卡的 CCCR 能力寄存器
 *
 * @details 先清零 cccr 结构，读 CCCR 版本号：结构版本高于 3.00 视为
 *          无法识别。随后按版本逐级读取能力：基本能力给出多块、低速、
 *          宽总线标志；1.10 及以上读取电源控制中的 SMPC；1.20 及以上
 *          读取速度寄存器，在 3.00 且 OCR 表明支持 1.8V 时进入 UHS 分支
 *          读取 UHS 与驱动强度并记录 sd3_drv_type；不支持 UHS 时按 SHS
 *          位判断是否高速（对应 50MHz 或 25MHz）。
 *
 * @param[out] card MMC 卡，写入 cccr、sda_spec3、sw_caps 等
 * @param[in] ocr 卡的 OCR 值，用于判断 1.8V 支持
 *
 * @return 0 表示成功，否则为版本非法或 IO 读写错误码
 */
static int sdio_read_cccr(struct mmc_card *card, uint32_t ocr)
{
    int           ret;
    int           cccr_vsn;
    int           uhs = ocr & R4_18V_PRESENT;
    unsigned char data;
    unsigned char speed;

    memset(&card->cccr, 0, sizeof(struct sdio_cccr));

    ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_CCCR, 0, &data);

    if (ret) {
        goto out;
    }

    cccr_vsn = data & 0x0f;

    if (cccr_vsn > SDIO_CCCR_REV_3_00) {
        vmm_lerror("%s: unrecognised CCCR structure version %d\n", mmc_hostname(card->host), cccr_vsn);
        return VMM_ERR_INVALID;
    }

    card->cccr.sdio_vsn = (data & 0xf0) >> 4;

    ret                 = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_CAPS, 0, &data);

    if (ret) {
        goto out;
    }

    if (data & SDIO_CCCR_CAP_SMB) {
        card->cccr.multi_block = 1;
    }

    if (data & SDIO_CCCR_CAP_LSC) {
        card->cccr.low_speed = 1;
    }

    if (data & SDIO_CCCR_CAP_4BLS) {
        card->cccr.wide_bus = 1;
    }

    if (cccr_vsn >= SDIO_CCCR_REV_1_10) {
        ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_POWER, 0, &data);

        if (ret) {
            goto out;
        }

        if (data & SDIO_POWER_SMPC) {
            card->cccr.high_power = 1;
        }
    }

    if (cccr_vsn >= SDIO_CCCR_REV_1_20) {
        ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_SPEED, 0, &speed);

        if (ret) {
            goto out;
        }

        card->sda_spec3            = 0;
        card->sw_caps.sd3_bus_mode = 0;
        card->sw_caps.sd3_drv_type = 0;

        if (cccr_vsn >= SDIO_CCCR_REV_3_00 && uhs) {
            card->sda_spec3 = 1;
            ret             = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_UHS, 0, &data);

            if (ret) {
                goto out;
            }

            ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_DRIVE_STRENGTH, 0, &data);

            if (ret) {
                goto out;
            }

            if (data & SDIO_DRIVE_SDTA) {
                card->sw_caps.sd3_drv_type |= SD_DRIVER_TYPE_A;
            }

            if (data & SDIO_DRIVE_SDTC) {
                card->sw_caps.sd3_drv_type |= SD_DRIVER_TYPE_C;
            }

            if (data & SDIO_DRIVE_SDTD) {
                card->sw_caps.sd3_drv_type |= SD_DRIVER_TYPE_D;
            }
        }

        /* if no uhs mode ensure we check for high speed */
        if (!card->sw_caps.sd3_bus_mode) {
            if (speed & SDIO_SPEED_SHS) {
                card->cccr.high_speed    = 1;
                card->sw_caps.hs_max_dtr = 50000000;
            } else {
                card->cccr.high_speed    = 0;
                card->sw_caps.hs_max_dtr = 25000000;
            }
        }
    }

out:
    return ret;
}

/**
 * @brief 尝试把卡切换到 4 位总线
 *
 * @details 主机不支持高速模式时不处理；卡为低速且不支持宽总线时也
 *          不处理。否则读 IF 寄存器，若宽度字段为保留值则告警，然后
 *          写入 4 位配置。
 *
 * @param[in] card MMC 卡
 *
 * @return 1 表示已成功切换，0 表示无需切换，负值为 IO 错误码
 */
static int sdio_enable_wide(struct mmc_card *card)
{
    int     ret;
    uint8_t ctrl;

    if (!(card->host->caps & MMC_CAP_MODE_HS)) {
        return 0;
    }

    if (card->cccr.low_speed && !card->cccr.wide_bus) {
        return 0;
    }

    ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_IF, 0, &ctrl);

    if (ret) {
        return ret;
    }

    if ((ctrl & SDIO_BUS_WIDTH_MASK) == SDIO_BUS_WIDTH_RESERVED) {
        vmm_lwarning("%s: SDIO_CCCR_IF is invalid: 0x%02x\n", mmc_hostname(card->host), ctrl);
    }

    /* set as 4-bit bus width */
    ctrl &= ~SDIO_BUS_WIDTH_MASK;
    ctrl |= SDIO_BUS_WIDTH_4BIT;

    ret = mmc_io_rw_direct(card, 1, 0, SDIO_CCCR_IF, ctrl, NULL);

    if (ret) {
        return ret;
    }

    return 1;
}

/**
 * @brief 按需断开卡检测上拉电阻
 *
 * @details 仅当卡带有 MMC_QUIRK_DISABLE_CD 时，置位 IF 寄存器的
 *          CD_DISABLE 位，从而关闭卡检测并省电。
 *
 * @param[in] card MMC 卡
 *
 * @return 0 表示成功或无需处理，否则为 IO 读写错误码
 */
static int sdio_disable_cd(struct mmc_card *card)
{
    int     ret;
    uint8_t ctrl;

    if (!(card->quirks & MMC_QUIRK_DISABLE_CD)) {
        return 0;
    }

    ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_IF, 0, &ctrl);

    if (ret) {
        return ret;
    }

    ctrl |= SDIO_BUS_CD_DISABLE;

    return mmc_io_rw_direct(card, 1, 0, SDIO_CCCR_IF, ctrl, NULL);
}

/**
 * @brief 对纯 SDIO 卡启用 4 位总线
 *
 * @details 非 MMC_TYPE_SDIO 的卡直接返回 0。sdio_enable_wide 返回正值
 *          表示切换成功，此时调用 mmc_set_bus_width 把主机也切到 4 位，
 *          并把结果归一化为 0。
 *
 * @param[in] card MMC 卡
 *
 * @return 0 表示成功，否则为 sdio_enable_wide 的错误码
 */
static int sdio_enable_4bit_bus(struct mmc_card *card)
{
    int err;

    if (card->type == MMC_TYPE_SDIO) {
        err = sdio_enable_wide(card);
    } else {
        return 0;
    }

    if (err > 0) {
        mmc_set_bus_width(card->host, MMC_BUS_WIDTH_4);
        err = 0;
    }

    return err;
}

/**
 * @brief 打开或关闭卡的高速模式
 *
 * @details 主机或卡不支持高速时返回 0。否则读速度寄存器，按 enable
 *          置位或清除 EHS 位后写回。
 *
 * @param[in] card MMC 卡
 * @param[in] enable 非 0 表示启用高速
 *
 * @return 1 表示已修改，0 表示不支持，负值为 IO 错误码
 */
static int sdio_switch_hs(struct mmc_card *card, int enable)
{
    int     ret;
    uint8_t speed;

    if (!(card->host->caps & MMC_CAP_MODE_HS)) {
        return 0;
    }

    if (!card->cccr.high_speed) {
        return 0;
    }

    ret = mmc_io_rw_direct(card, 0, 0, SDIO_CCCR_SPEED, 0, &speed);

    if (ret) {
        return ret;
    }

    if (enable) {
        speed |= SDIO_SPEED_EHS;
    } else {
        speed &= ~SDIO_SPEED_EHS;
    }

    ret = mmc_io_rw_direct(card, 1, 0, SDIO_CCCR_SPEED, speed, NULL);

    if (ret) {
        return ret;
    }

    return 1;
}

/**
 * @brief 启用 SDIO/复合卡的高速模式
 *
 * @details 调用 sdio_switch_hs 打开高速；纯 SDIO 卡直接返回其结果，
 *          复合卡同样返回该结果（当前实现两条分支行为一致）。
 *
 * @param[in] card MMC 卡
 *
 * @return 1 表示已启用高速，0 表示不支持，负值为错误码
 */
static int sdio_enable_hs(struct mmc_card *card)
{
    int ret;

    ret = sdio_switch_hs(card, true);

    if (ret <= 0 || card->type == MMC_TYPE_SDIO) {
        return ret;
    }

    return ret;
}

/**
 * @brief 取得卡支持的最大传输时钟
 *
 * @details 返回公共 CIS 中解析出的 max_dtr。
 *
 * @param[in] card MMC 卡
 *
 * @return 最大传输速率（Hz）
 */
static unsigned sdio_get_max_clock(struct mmc_card *card)
{
    return card->cis.max_dtr;
}

/**
 * @brief 卸载主机上的 SDIO 卡及其全部功能
 *
 * @details host 或其 card 为空属于编程错误，直接 BUG。随后遍历已初始
 *          化的功能，逐个从设备模型注销并清空槽位，最后清空 host->card。
 *
 * @param[in] host MMC 主机控制器
 */
static void sdio_remove(struct mmc_host *host)
{
    int i;

    BUG_ON(!host);
    BUG_ON(!host->card);

    for (i = 0; i < host->card->sdio_funcs; i++) {
        if (host->card->sdio_func[i]) {
            sdio_remove_func(host->card->sdio_func[i]);
            host->card->sdio_func[i] = NULL;
        }
    }

    host->card = NULL;
}

/**
 * @brief 初始化（但不注册）一个 SDIO 功能
 *
 * @details 功能号超过 SDIO_MAX_FUNCS 属于编程错误。分配功能结构后设置
 *          功能号：非标准 SDIO 卡直接从卡 CIS 复制厂商、设备号与块大小；
 *          标准卡则读取 FBR 与功能 CIS。成功后挂到 card->sdio_func[fn-1]，
 *          失败则释放功能结构。
 *
 * @param[in,out] card MMC 卡
 * @param[in] fn 功能号（1 起）
 *
 * @return 0 表示成功，否则为分配、读取或解析错误码
 */
static int sdio_init_func(struct mmc_card *card, uint32_t fn)
{
    int               ret;
    struct sdio_func *func;

    BUG_ON(fn > SDIO_MAX_FUNCS);

    func = sdio_alloc_func(card);

    if (VMM_IS_ERR(func)) {
        return VMM_PTR_ERR(func);
    }

    func->num = fn;

    if (!(card->quirks & MMC_QUIRK_NONSTD_SDIO)) {
        ret = sdio_read_fbr(func);

        if (ret) {
            goto fail;
        }

        ret = sdio_read_func_cis(func);

        if (ret) {
            goto fail;
        }
    } else {
        func->vendor        = func->card->cis.vendor;
        func->device        = func->card->cis.device;
        func->max_blocksize = func->card->cis.blksize;
    }

    card->sdio_func[fn - 1] = func;

    return 0;

fail:
    /*
     * It is okay to remove the function here even though we hold
     * the host lock as we haven't registered the device yet.
     */
    sdio_remove_func(func);
    return ret;
}

/**
 * @brief 按 SDIO 协议完成一次卡识别与功能注册
 *
 * @details 若主机已有卡则直接成功返回。否则先复位控制器并发送 CMD0，
 *          分配卡结构后执行 IO_SEND_OP_COND 协商电压；确认卡在位并设置
 *          最小位宽/时钟；要求 OCR 不包含 MEMORY_PRESENT（否则不是纯
 *          SDIO 卡）；调用主机 init_card；非 SPI 模式下发送 CMD3 取得
 *          RCA；随后读取 CCCR、公共 CIS、按需关闭卡检测、启用高速与
 *          4 位总线，并按 OCR 中的功能数量逐个初始化与注册功能。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return VMM_OK 表示成功；失败时释放卡结构并返回相应错误码
 *
 * @note sdio_enable_hs 成功时返回 1，而此处把非 0 一律当作错误，
 *       会使支持高速的 SDIO 卡识别失败；属代码现状，本批仅登记不改。
 */
int __sdio_attach(struct mmc_host *host)
{
    int              rc = VMM_OK;
    struct mmc_card *card;
    int              i, funcs;
    struct mmc_cmd   cmd;

    if (!host) {
        return VMM_ERR_FAIL;
    }

    /* If card instance available then do nothing */
    if (host->card) {
        rc = VMM_OK;
        goto detect_done;
    }

    sdio_reset(host);
    /* Reset mmc card */
    rc = mmc_go_idle(host);

    if (rc) {
        DPRINTF("sdio_attach: mmc_go_idle failed:%d\n", rc);
        goto detect_done;
    }

    /* Allocate new card instance */
    host->card = vmm_zalloc(sizeof(struct mmc_card));

    if (!host->card) {
        rc = VMM_ERR_NOMEM;
        goto detect_done;
    }

    card          = host->card;
    card->host    = host;
    card->version = MMC_VERSION_UNKNOWN;

    /* send io op cond */
    rc            = sdio_send_io_op_cond(host, host->card);

    if (rc) {
        goto removecard;
    }

    /* init card, also take care of voltage selection */
    /* Attempt to detect sdio card */
    if (!mmc_getcd(host)) {
        rc = VMM_ERR_NOTAVAIL;
        goto removecard;
    }

    /* Set minimum bus_width and minimum clock */
    mmc_set_bus_width(host, 1);
    mmc_set_clock(host, 1, TRUE);

    if (!(card->ocr & R4_MEMORY_PRESENT)) {
        card->type = MMC_TYPE_SDIO;
    } else {
        /* This is not a SDIO card */
        DPRINTF("sdio_attach: R4_MEMORY_PRESENT, may not be SDIO card\n");
        rc = VMM_ERR_IO;
        goto removecard;
    }

    /* host specific card init */
    rc = mmc_init_card(host, host->card);

    if (rc) {
        DPRINTF("sdio_attach: host contrl drvr init_card failed:%d\n", rc);
        goto removecard;
    }

    if (!mmc_host_is_spi(host)) { /* cmd not supported in spi */
        cmd.cmdidx    = SD_CMD_SEND_RELATIVE_ADDR;
        cmd.cmdarg    = card->rca << 16;
        cmd.resp_type = MMC_RSP_R6;
        rc            = mmc_send_cmd(host, &cmd, NULL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
            DPRINTF("sdio_attach: send relative address failed:%d\n", rc);
            goto removecard;
        }

        card->rca = (cmd.response[0] >> 16) & 0xffff;
    }

    /*
     * Read the common registers.
     */
    rc = sdio_read_cccr(card, card->ocr);

    if (rc) {
        DPRINTF("sdio_attach: read cccr failed:%d\n", rc);
        goto removecard;
    }

    /*
     * Read the common CIS tuples.
     */
    rc = sdio_read_common_cis(card);

    if (rc) {
        DPRINTF("sdio_attach: read common cis failed:%d\n", rc);
        goto removecard;
    }

    /*
     * If needed, disconnect card detection pull-up resistor.
     */
    rc = sdio_disable_cd(card);

    if (rc) {
        DPRINTF("sdio_attach: sdio disable card-detect failed:%d\n", rc);
        goto removecard;
    }

    /* Initialization sequence for UHS-I cards */
    /* Only if card supports 1.8v and UHS signaling */
    if ((card->ocr & R4_18V_PRESENT) && card->sw_caps.sd3_bus_mode) {
        DPRINTF("sdio_attach: UHS-I mode is not supported yet.\n");
    }

    /*
     * Switch to high-speed by default.
     */
    rc = sdio_enable_hs(card);

    if (rc) {
        DPRINTF("sdio_attach: sdio enable high-speed failed:%d\n", rc);
        goto removecard;
    }

    /*
     * Change to the card's maximum speed.
     */
    mmc_set_clock(host, sdio_get_max_clock(card), TRUE);

    /*
     * Switch to wider bus (if supported).
     */
    rc = sdio_enable_4bit_bus(card);

    if (rc) {
        DPRINTF("sdio_attach: sdio enable high-speed failed:%d\n", rc);
        goto removecard;
    }

    /* init sdio funcs */
    /*
     * The number of functions on the card is encoded inside
     * the ocr.
     */
    funcs            = (card->ocr & 0x70000000) >> 28;
    card->sdio_funcs = 0;

    /* Initialize (but don't add) all present functions. */
    for (i = 0; i < funcs; i++, card->sdio_funcs++) {
        rc = sdio_init_func(host->card, i + 1);

        if (rc) {
            DPRINTF("sdio_attach: sdio init func:%d failed:%d\n", i, rc);
            goto removecard;
        }
    }

    /* add sdio funcs */
    for (i = 0; i < funcs; i++) {
        rc = sdio_add_func(host->card->sdio_func[i]);

        if (rc) {
            DPRINTF("sdio_attach: sdio add func:%d failed:%d\n", i, rc);
            goto removefunc;
        }
    }

    rc = VMM_OK;
    goto detect_done;

removefunc:
    sdio_remove(host);

removecard:
    vmm_free(host->card);
    host->card = NULL;

detect_done:
    return rc;
}
