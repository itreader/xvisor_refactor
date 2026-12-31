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
 * @file mmc.c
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
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#include "core.h"

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

struct mode_width_tuning {
    enum mmc_bus_mode mode;
    uint32_t          widths;
    uint32_t          tuning;
};

/**
 * @brief 判断总线模式是否为双沿（DDR）模式
 * @details MMC DDR52、UHS DDR50 与 HS400 采用双沿采样，被视为 DDR 模式，
 *          其余模式返回假。
 * @param[in] mode 总线模式
 * @return 真表示 DDR 模式
 */
static bool mmc_is_mode_ddr(enum mmc_bus_mode mode)
{
    if (mode == MMC_DDR_52) {
        return TRUE;
    } else if (mode == UHS_DDR50) {
        return TRUE;
    } else if (mode == MMC_HS_400) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/**
 * @brief 取得总线模式的可读名称
 * @details 按枚举值从静态名称表中取出对应的“模式（频率）”字符串；枚举
 *          越界时返回 "Unknown mode"。
 * @param[in] mode 总线模式
 * @return 指向常量字符串的名称
 */
static const char *mmc_mode_name(enum mmc_bus_mode mode)
{
    static const char *const names[] = {
        [MMC_LEGACY] = "MMC legacy (25MHz)",    [SD_LEGACY] = "SD Legacy (25MHz)",    [MMC_HS] = "MMC High Speed (26MHz)",
        [SD_HS] = "SD High Speed (50MHz)",      [UHS_SDR12] = "UHS SDR12 (25MHz)",    [UHS_SDR25] = "UHS SDR25 (50MHz)",
        [UHS_SDR50] = "UHS SDR50 (100MHz)",     [UHS_SDR104] = "UHS SDR104 (208MHz)", [UHS_DDR50] = "UHS DDR50 (50MHz)",
        [MMC_HS_52] = "MMC High Speed (52MHz)", [MMC_DDR_52] = "MMC DDR52 (52MHz)",   [MMC_HS_200] = "HS200 (200MHz)",
        [MMC_HS_400] = "HS400 (200MHz)",
    };

    if (mode >= MMC_MODES_END) {
        return "Unknown mode";
    } else {
        return names[mode];
    }
}

/**
 * @brief 取得总线模式对应的时钟频率
 * @details 传统 MMC 模式返回卡初始化阶段从 CSD 解析出的 legacy_speed；
 *          其他模式查静态频率表得到频率，模式越界时返回 0。
 * @param[in] card 目标卡
 * @param[in] mode 总线模式
 * @return 频率（Hz），越界时为 0
 */
static uint32_t mmc_mode2freq(struct mmc_card *card, enum mmc_bus_mode mode)
{
    static const int freqs[] = {
        [MMC_LEGACY] = 25000000,  [SD_LEGACY] = 25000000,   [MMC_HS] = 26000000,      [SD_HS] = 50000000,      [MMC_HS_52] = 52000000,
        [MMC_DDR_52] = 52000000,  [UHS_SDR12] = 25000000,   [UHS_SDR25] = 50000000,   [UHS_SDR50] = 100000000, [UHS_DDR50] = 50000000,
        [UHS_SDR104] = 208000000, [MMC_HS_200] = 200000000, [MMC_HS_400] = 200000000,
    };

    if (mode == MMC_LEGACY) {
        return card->legacy_speed;
    } else if (mode >= MMC_MODES_END) {
        return 0;
    } else {
        return freqs[mode];
    }
}

/**
 * @brief 记录卡当前选定的总线模式
 * @details 把模式、对应频率、是否 DDR 以及名称写入卡对象。
 * @param[in,out] card 目标卡
 * @param[in] mode 选定的总线模式
 * @return 始终返回 0
 */
static int mmc_select_mode(struct mmc_card *card, enum mmc_bus_mode mode)
{
    card->selected_mode = mode;
    card->tran_speed    = mmc_mode2freq(card, mode);
    card->ddr_mode      = mmc_is_mode_ddr(mode);
    card->mode_name     = mmc_mode_name(mode);
    DPRINTF("selecting mode %s (freq : %d MHz)\n", mmc_mode_name(mode), card->tran_speed / 1000000);
    return 0;
}

/**
 * @brief 由能力位推导总线位宽
 * @details 依次检查 8 位、4 位、1 位能力位并返回相应位宽；都不具备时
 *          返回 0。
 * @param[in] cap 能力位集合
 * @return 位宽（8、4、1）或 0
 */
static int mmc_bus_width(uint32_t cap)
{
    if (cap & MMC_CAP_MODE_8BIT) {
        return 8;
    }

    if (cap & MMC_CAP_MODE_4BIT) {
        return 4;
    }

    if (cap & MMC_CAP_MODE_1BIT) {
        return 1;
    }

    DPRINTF("invalid bus width capability 0x%x\n", cap);
    return 0;
}

/* frequency bases */
/* divided by 10 to be nice to platforms without floating point */
static const int fbase[] = {
    10000,
    100000,
    1000000,
    10000000,
};

/* Multiplier values for TRAN_SPEED.  Multiplied by 10 to be nice
 * to platforms without floating point.
 */
static const int multipliers[] = {
    0, /* reserved */
    10, 12, 13, 15, 20, 25, 30, 35, 40, 45, 50, 55, 60, 70, 80,
};

/**
 * @brief 设置卡的块长度（CMD16）
 * @details 以 R1 响应发送 SET_BLOCKLEN 命令，参数为块长度。
 * @param[in] host 目标主机
 * @param[in] len 块长度（字节）
 * @return VMM_OK 表示成功，否则返回命令错误码
 */
static int __mmc_set_blocklen(struct mmc_host *host, int len)
{
    struct mmc_cmd cmd;

    cmd.cmdidx    = MMC_CMD_SET_BLOCKLEN;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = len;

    return mmc_send_cmd(host, &cmd, NULL);
}

/**
 * @brief 写入一段连续的块
 * @details 按块数选择单块或多块写命令；高容量卡直接以块号作为参数，
 *          否则以起始块号乘以写块长度作为字节地址。数据阶段使用卡的写块
 *          长度与写方向。命令成功后，若未启用自动 CMD12、非 SPI 且为多块
 *          传输，则补发停止传输命令；随后等待卡就绪。任一步失败返回 0，
 *          全部成功返回实际写入的块数。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] start 起始块号（或字节地址）
 * @param[in] blkcnt 块数
 * @param[in] src 源数据缓冲区
 * @return 成功返回块数，失败返回 0
 */
static uint32_t __mmc_write_blocks(struct mmc_host *host, struct mmc_card *card, uint64_t start, uint32_t blkcnt, const void *src)
{
    struct mmc_cmd  cmd;
    struct mmc_data data;
    int             timeout = 1000;

    DPRINTF("%s: start=0x%llx blkcnt=%d\n", __func__, (uint64_t)start, blkcnt);

    if (blkcnt > 1) {
        cmd.cmdidx = MMC_CMD_WRITE_MULTIPLE_BLOCK;
    } else {
        cmd.cmdidx = MMC_CMD_WRITE_SINGLE_BLOCK;
    }

    if (card->high_capacity) {
        cmd.cmdarg = start;
    } else {
        cmd.cmdarg = start * card->write_bl_len;
    }

    cmd.resp_type  = MMC_RSP_R1;

    data.src       = src;
    data.blocks    = blkcnt;
    data.blocksize = card->write_bl_len;
    data.flags     = MMC_DATA_WRITE;

    if (mmc_send_cmd(host, &cmd, &data)) {
        return 0;
    }

    /* SPI multiblock writes terminate using a special
     * token, not a STOP_TRANSMISSION request.
     */
    if (!(host->caps2 & MMC_CAP2_AUTO_CMD12) && !mmc_host_is_spi(host) && blkcnt > 1) {
        cmd.cmdidx    = MMC_CMD_STOP_TRANSMISSION;
        cmd.cmdarg    = 0;
        cmd.resp_type = MMC_RSP_R1b;

        if (mmc_send_cmd(host, &cmd, NULL)) {
            return 0;
        }
    }

    /* Waiting for the ready status */
    if (mmc_send_status(host, card, timeout)) {
        return 0;
    }

    return blkcnt;
}

/**
 * @brief 按主机单次最大块数分批写入
 * @details 先设置卡的写块长度，然后循环：每批取剩余块数与主机 b_max 的
 *          较小值调用 __mmc_write_blocks，成功后推进块号与缓冲区指针，
 *          直到全部写完。任一批失败返回 0，全部成功返回总块数。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] start 起始块号
 * @param[in] blkcnt 总块数
 * @param[in] src 源数据缓冲区
 * @return 成功返回总块数，失败返回 0
 */
uint32_t __mmc_sd_bwrite(struct mmc_host *host, struct mmc_card *card, uint64_t start, uint32_t blkcnt, const void *src)
{
    uint32_t cur, blocks_todo = blkcnt;

    if (__mmc_set_blocklen(host, card->write_bl_len)) {
        return 0;
    }

    do {
        cur = (blocks_todo > host->b_max) ? host->b_max : blocks_todo;

        if (__mmc_write_blocks(host, card, start, cur, src) != cur) {
            return 0;
        }

        blocks_todo -= cur;
        start += cur;
        src += cur * card->write_bl_len;
    } while (blocks_todo > 0);

    return blkcnt;
}

/**
 * @brief 读取一段连续的块
 * @details 按块数选择单块或多块读命令；高容量卡直接以块号作为参数，否则
 *          以起始块号乘以读块长度作为字节地址。数据阶段使用卡的读块长度
 *          与读方向。命令成功后，若未启用自动 CMD12 且为多块传输，则补发
 *          停止传输命令。任一步失败返回 0，成功返回读取的块数。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[out] dst 目的缓冲区
 * @param[in] start 起始块号（或字节地址）
 * @param[in] blkcnt 块数
 * @return 成功返回块数，失败返回 0
 */
static uint32_t __mmc_read_blocks(struct mmc_host *host, struct mmc_card *card, void *dst, uint64_t start, uint32_t blkcnt)
{
    struct mmc_cmd  cmd;
    struct mmc_data data;

    DPRINTF("%s: start=0x%llx blkcnt=%d\n", __func__, (uint64_t)start, blkcnt);

    if (blkcnt > 1) {
        cmd.cmdidx = MMC_CMD_READ_MULTIPLE_BLOCK;
    } else {
        cmd.cmdidx = MMC_CMD_READ_SINGLE_BLOCK;
    }

    if (card->high_capacity) {
        cmd.cmdarg = start;
    } else {
        cmd.cmdarg = start * card->read_bl_len;
    }

    cmd.resp_type  = MMC_RSP_R1;

    data.dest      = dst;
    data.blocks    = blkcnt;
    data.blocksize = card->read_bl_len;
    data.flags     = MMC_DATA_READ;

    if (mmc_send_cmd(host, &cmd, &data)) {
        return 0;
    }

    if (!(host->caps2 & MMC_CAP2_AUTO_CMD12) && (blkcnt > 1)) {
        cmd.cmdidx    = MMC_CMD_STOP_TRANSMISSION;
        cmd.cmdarg    = 0;
        cmd.resp_type = MMC_RSP_R1b;

        if (mmc_send_cmd(host, &cmd, NULL)) {
            return 0;
        }
    }

    return blkcnt;
}

/**
 * @brief 按主机单次最大块数分批读取
 * @details 块数为 0 时直接返回 0；否则先设置卡的读块长度，然后循环：
 *          每批取剩余块数与主机 b_max 的较小值调用 __mmc_read_blocks，
 *          成功后推进块号与缓冲区指针，直到全部读完。任一批失败返回 0，
 *          全部成功返回总块数。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] start 起始块号
 * @param[in] blkcnt 总块数
 * @param[out] dst 目的缓冲区
 * @return 成功返回总块数，失败或块数为 0 时返回 0
 */
uint32_t __mmc_sd_bread(struct mmc_host *host, struct mmc_card *card, uint64_t start, uint32_t blkcnt, void *dst)
{
    uint32_t cur, blocks_todo = blkcnt;

    if (blkcnt == 0) {
        return 0;
    }

    if (__mmc_set_blocklen(host, card->read_bl_len)) {
        return 0;
    }

    do {
        cur = (blocks_todo > host->b_max) ? host->b_max : blocks_todo;

        if (__mmc_read_blocks(host, card, dst, start, cur) != cur) {
            return 0;
        }

        blocks_todo -= cur;
        start += cur;
        dst += cur * card->read_bl_len;
    } while (blocks_todo > 0);

    return blkcnt;
}

/**
 * @brief 发送 SD 功能切换命令（CMD6）
 * @details 参数高位置 1 后先置全部功能位，再把指定功能组的 4 位替换为
 *          目标值；数据阶段读取 64 字节的切换状态到 resp。mode 区分
 *          查询支持能力与真正切换。
 * @param[in] host 目标主机
 * @param[in] mode 切换模式（查询或切换）
 * @param[in] group 功能组号
 * @param[in] value 组内目标值
 * @param[out] resp 接收 64 字节切换状态的缓冲区
 * @return VMM_OK 表示成功，否则返回命令错误码
 */
static int __sd_switch(struct mmc_host *host, int mode, int group, uint8_t value, uint8_t *resp)
{
    struct mmc_cmd  cmd;
    struct mmc_data data;

    /* Switch the frequency */
    cmd.cmdidx    = SD_CMD_SWITCH_FUNC;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = (mode << 31) | 0xffffff;
    cmd.cmdarg &= ~(0xf << (group * 4));
    cmd.cmdarg |= value << (group * 4);

    data.dest      = resp;
    data.blocksize = 64;
    data.blocks    = 1;
    data.flags     = MMC_DATA_READ;

    return mmc_send_cmd(host, &cmd, &data);
}

/**
 * @brief 读取 SD 卡能力并解析支持的总线模式
 * @details 初始能力设为传统 SD 模式，SPI 模式直接返回。随后发送
 *          APP_CMD 与 ACMD51 读取 8 字节 SCR（最多重试 3 次），由 SCR 的
 *          规范版本字段确定 SD 1.0/1.10/2/3，并由 SCR 的位宽位补充 4 位
 *          能力。SD 1.0 不支持切换，直接返回。其余卡发送 CMD6 查询功能，
 *          在高速功能忙时最多重试 4 次，据返回状态补充高速能力；版本低于
 *          3.0 的卡不支持 UHS，直接返回；否则解析总线模式字段，按位补充
 *          SDR104、SDR50、SDR25、SDR12 与 DDR50 能力。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡，能力位写入 card->caps
 * @return VMM_OK 表示成功，否则返回命令错误码
 */
static int __sd_get_capabilities(struct mmc_host *host, struct mmc_card *card)
{
    int             err;
    struct mmc_cmd  cmd;
    uint32_t        scr[2];
    uint32_t        switch_status[16];
    uint32_t        sd3_bus_mode;
    struct mmc_data data;
    int             timeout;

    card->caps = MMC_CAP_MODE(SD_LEGACY);

    if (mmc_host_is_spi(host)) {
        return VMM_OK;
    }

    /* Read the SCR to find out if this card supports higher speeds */
    cmd.cmdidx    = MMC_CMD_APP_CMD;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = card->rca << 16;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    cmd.cmdidx    = SD_CMD_APP_SEND_SCR;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = 0;

    timeout       = 3;

retry_scr:
    data.dest      = (uint8_t *)scr;
    data.blocksize = 8;
    data.blocks    = 1;
    data.flags     = MMC_DATA_READ;

    err            = mmc_send_cmd(host, &cmd, &data);

    if (err) {
        if (timeout--) {
            goto retry_scr;
        }

        return err;
    }

    card->scr[0] = vmm_be32_to_cpu(scr[0]);
    card->scr[1] = vmm_be32_to_cpu(scr[1]);

    switch ((card->scr[0] >> 24) & 0xf) {
        case 0:
            card->version = SD_VERSION_1_0;
            break;

        case 1:
            card->version = SD_VERSION_1_10;
            break;

        case 2:
            card->version = SD_VERSION_2;

            if ((card->scr[0] >> 15) & 0x1) {
                card->version = SD_VERSION_3;
            }

            break;

        default:
            card->version = SD_VERSION_1_0;
            break;
    };

    if (card->scr[0] & SD_DATA_4BIT) {
        card->caps |= MMC_CAP_MODE_4BIT;
    }

    /* Version 1.0 doesn't support switching */
    if (card->version == SD_VERSION_1_0) {
        return VMM_OK;
    }

    timeout = 4;

    while (timeout--) {
        err = __sd_switch(host, SD_SWITCH_CHECK, 0, 1, (uint8_t *)switch_status);

        if (err) {
            return err;
        }

        /* The high-speed function is busy.  Try again */
        if (!(vmm_be32_to_cpu(switch_status[7]) & SD_HIGHSPEED_BUSY)) {
            break;
        }
    }

    /* If high-speed isn't supported, we return */
    if (vmm_be32_to_cpu(switch_status[3]) & SD_HIGHSPEED_SUPPORTED) {
        card->caps |= MMC_CAP_MODE(SD_HS);
    }

    /* Version before 3.0 don't support UHS modes */
    if (card->version < SD_VERSION_3) {
        return 0;
    }

    sd3_bus_mode = vmm_be32_to_cpu(switch_status[3]) >> 16 & 0x1f;

    if (sd3_bus_mode & SD_MODE_UHS_SDR104) {
        card->caps |= MMC_CAP_MODE(UHS_SDR104);
    }

    if (sd3_bus_mode & SD_MODE_UHS_SDR50) {
        card->caps |= MMC_CAP_MODE(UHS_SDR50);
    }

    if (sd3_bus_mode & SD_MODE_UHS_SDR25) {
        card->caps |= MMC_CAP_MODE(UHS_SDR25);
    }

    if (sd3_bus_mode & SD_MODE_UHS_SDR12) {
        card->caps |= MMC_CAP_MODE(UHS_SDR12);
    }

    if (sd3_bus_mode & SD_MODE_UHS_DDR50) {
        card->caps |= MMC_CAP_MODE(UHS_DDR50);
    }

    return 0;
}

/**
 * @brief 设置 SD 卡的总线位宽
 * @details 仅接受 4 位或 1 位，其他值返回 VMM_ERR_INVALID。先发送
 *          APP_CMD，再发送 ACMD6，4 位时参数为 2，1 位时参数为 0。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] w 目标位宽
 * @return VMM_OK 表示成功，否则返回命令错误码或 VMM_ERR_INVALID
 */
static int __sd_select_bus_width(struct mmc_host *host, struct mmc_card *card, int w)
{
    int            err;
    struct mmc_cmd cmd;

    if ((w != 4) && (w != 1)) {
        return VMM_ERR_INVALID;
    }

    cmd.cmdidx    = MMC_CMD_APP_CMD;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = card->rca << 16;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    cmd.cmdidx    = SD_CMD_APP_SET_BUS_WIDTH;
    cmd.resp_type = MMC_RSP_R1;

    if (w == 4) {
        cmd.cmdarg = 2;
    } else if (w == 1) {
        cmd.cmdarg = 0;
    }

    err = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    return 0;
}

/**
 * @brief 通过 CMD6 设置 SD 卡的总线速度模式
 * @details 把总线模式映射为 CMD6 的功能组 1 取值，发送切换命令后检查
 *          返回状态中实际生效的值是否与请求一致，不一致时返回
 *          VMM_ERR_NOTSUPP。不支持的模式返回 VMM_ERR_INVALID。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] mode 目标总线模式
 * @return VMM_OK 表示成功，否则返回错误码
 */
static int __sd_set_card_speed(struct mmc_host *host, struct mmc_card *card, enum mmc_bus_mode mode)
{
    int      err, speed;
    uint32_t switch_status[16];

    switch (mode) {
        case SD_LEGACY:
            speed = UHS_SDR12_BUS_SPEED;
            break;

        case SD_HS:
            speed = HIGH_SPEED_BUS_SPEED;
            break;

        case UHS_SDR12:
            speed = UHS_SDR12_BUS_SPEED;
            break;

        case UHS_SDR25:
            speed = UHS_SDR25_BUS_SPEED;
            break;

        case UHS_SDR50:
            speed = UHS_SDR50_BUS_SPEED;
            break;

        case UHS_DDR50:
            speed = UHS_DDR50_BUS_SPEED;
            break;

        case UHS_SDR104:
            speed = UHS_SDR104_BUS_SPEED;
            break;

        default:
            return VMM_ERR_INVALID;
    }

    err = __sd_switch(host, SD_SWITCH_SWITCH, 0, speed, (uint8_t *)switch_status);

    if (err) {
        return err;
    }

    if (((vmm_be32_to_cpu(switch_status[4]) >> 24) & 0xF) != speed) {
        return VMM_ERR_NOTSUPP;
    }

    return 0;
}

/**
 * @brief 读取 SD 状态寄存器（ACMD13）
 * @details 先发送 APP_CMD，再读取 64 字节 SSR（最多重试 3 次），把 16 个
 *          字从大端转换后解析分配单元大小、擦除超时与擦除偏移：分配单元
 *          索引不超过 9 或卡版本为 3.0 时，按索引取分配单元大小，并在
 *          擦除大小与擦除超时均非 0 时计算擦除时间（毫秒）与擦除偏移；
 *          否则打印分配单元大小无效的提示。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡，状态写入 card->ssr
 * @return VMM_OK 表示成功，否则返回命令错误码
 */
static int __sd_read_ssr(struct mmc_host *host, struct mmc_card *card)
{
    static const uint32_t sd_au_size[] = {
        0,           SZ_16K / 512, SZ_32K / 512, SZ_64K / 512,          SZ_128K / 512, SZ_256K / 512,          SZ_512K / 512, SZ_1M / 512,
        SZ_2M / 512, SZ_4M / 512,  SZ_8M / 512,  (SZ_8M + SZ_4M) / 512, SZ_16M / 512,  (SZ_16M + SZ_8M) / 512, SZ_32M / 512,  SZ_64M / 512,
    };
    int             err, i;
    struct mmc_cmd  cmd;
    uint32_t        ssr[16];
    struct mmc_data data;
    int             timeout = 3;
    uint32_t        au, eo, et, es;

    cmd.cmdidx    = MMC_CMD_APP_CMD;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = card->rca << 16;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    cmd.cmdidx    = SD_CMD_APP_SD_STATUS;
    cmd.resp_type = MMC_RSP_R1;
    cmd.cmdarg    = 0;

retry_ssr:
    data.dest      = (uint8_t *)ssr;
    data.blocksize = 64;
    data.blocks    = 1;
    data.flags     = MMC_DATA_READ;

    err            = mmc_send_cmd(host, &cmd, &data);

    if (err) {
        if (timeout--) {
            goto retry_ssr;
        }

        return err;
    }

    for (i = 0; i < 16; i++) {
        ssr[i] = vmm_be32_to_cpu(ssr[i]);
    }

    au = (ssr[2] >> 12) & 0xF;

    if ((au <= 9) || (card->version == SD_VERSION_3)) {
        card->ssr.au = sd_au_size[au];
        es           = (ssr[3] >> 24) & 0xFF;
        es |= (ssr[2] & 0xFF) << 8;
        et = (ssr[3] >> 18) & 0x3F;

        if (es && et) {
            eo                      = (ssr[3] >> 16) & 0x3;
            card->ssr.erase_timeout = udiv32((et * 1000), es);
            card->ssr.erase_offset  = eo * 1000;
        }
    } else {
        DPRINTF("Invalid Allocation Unit Size.\n");
    }

    return 0;
}

static const struct mode_width_tuning sd_modes_by_pref[] = {
    {.mode = UHS_SDR104, .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT, .tuning = MMC_CMD_SEND_TUNING_BLOCK},
    {
     .mode   = UHS_SDR50,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = UHS_DDR50,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = UHS_SDR25,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = SD_HS,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = UHS_SDR12,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = SD_LEGACY,
     .widths = MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     }
};

#define for_each_sd_mode_by_pref(caps, mwt)                                                                                                          \
    for (mwt = sd_modes_by_pref; mwt < sd_modes_by_pref + array_size(sd_modes_by_pref); mwt++)                                                       \
        if (caps & MMC_CAP_MODE(mwt->mode))

/**
 * @brief 为 SD 卡选择最佳总线模式与位宽
 * @details 取卡能力与主机能力的交集；若卡未在 OCR 中声明支持 1.8 V 切换，
 *          则去掉全部 UHS 能力。随后按优先级遍历预设的模式表（SDR104、
 *          SDR50、DDR50、SDR25、高速、SDR12、传统），对每个候选模式再
 *          按 4 位、1 位顺序尝试：先配置卡与主机的位宽，再设置卡速度模式、
 *          记录模式并设置主机时钟，必要时执行调优，最后读取 SSR 验证。
 *          任一步失败即回退到传统模式并尝试下一种组合，全部失败返回
 *          VMM_ERR_NOTSUPP。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_NOTSUPP
 */
static int __sd_select_mode_and_width(struct mmc_host *host, struct mmc_card *card)
{
    int                             err;
    uint32_t                        widths[] = {MMC_CAP_MODE_4BIT, MMC_CAP_MODE_1BIT};
    const struct mode_width_tuning *mwt;
    bool                            uhs_en = (card->ocr & OCR_S18R) ? TRUE : FALSE;
    uint32_t                        caps;

    DPRINTF("Host capabilities = 0x%08x\n", host->caps);
    DPRINTF("Card capabilities = 0x%08x\n", card->caps);

    /* Restrict card's capabilities by what the host can do */
    caps = card->caps & host->caps;

    if (!uhs_en) {
        caps &= ~MMC_CAP_MODE_UHS;
    }

    for_each_sd_mode_by_pref(caps, mwt)
    {
        uint32_t *w;

        DPRINTF("Trying mode %s (at %d MHz)\n", mmc_mode_name(mwt->mode), mmc_mode2freq(card, mwt->mode) / 1000000);

        for (w = widths; w < widths + array_size(widths); w++) {
            if (!(*w & caps & mwt->widths)) {
                continue;
            }

            DPRINTF("Trying width %d\n", mmc_bus_width(*w));

            /* configure the bus width (card + host) */
            err = __sd_select_bus_width(host, card, mmc_bus_width(*w));

            if (err) {
                goto error;
            }

            mmc_set_bus_width(host, mmc_bus_width(*w));

            /* configure the bus mode (card) */
            err = __sd_set_card_speed(host, card, mwt->mode);

            if (err) {
                goto error;
            }

            /* configure the bus mode (host) */
            mmc_select_mode(card, mwt->mode);
            mmc_set_clock(host, card->tran_speed, FALSE);

            /* execute tuning if needed */
            if (mwt->tuning && !mmc_host_is_spi(host)) {
                err = mmc_execute_tuning(host, mwt->tuning);

                if (err) {
                    DPRINTF("tuning failed\n");
                    goto error;
                }
            }

            err = __sd_read_ssr(host, card);

            if (err) {
                DPRINTF("unable to read ssr\n");
            }

            if (!err) {
                return 0;
            }

        error:
            /* revert to a safer bus speed */
            mmc_select_mode(card, SD_LEGACY);
            mmc_set_clock(host, card->tran_speed, FALSE);
        }
    }

    DPRINTF("unable to select a mode\n");
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 发送 MMC 切换命令（CMD6）并等待就绪
 * @details 以“写字节”访问方式、指定索引与值组装参数，使用 R1b 响应发送
 *          命令，成功后等待卡退出忙状态。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] set 命令集，本实现未使用（访问方式被硬编码为写字节）
 * @param[in] index 要切换的扩展 CSD 字节索引
 * @param[in] value 目标值
 * @return VMM_OK 表示成功，否则返回命令或状态查询错误码
 * @note 参数 set 未被使用，命令集字段始终为 0，属代码现状，
 *       本批仅登记不改。
 */
static int __mmc_switch(struct mmc_host *host, struct mmc_card *card, uint8_t set, uint8_t index, uint8_t value)
{
    struct mmc_cmd cmd;
    int            timeout = 1000;
    int            ret;

    cmd.cmdidx    = MMC_CMD_SWITCH;
    cmd.resp_type = MMC_RSP_R1b;
    cmd.cmdarg    = (MMC_SWITCH_MODE_WRITE_BYTE << 24) | (index << 16) | (value << 8);

    ret           = mmc_send_cmd(host, &cmd, NULL);

    /* Waiting for the ready status */
    if (!ret) {
        ret = mmc_send_status(host, card, timeout);
    }

    return ret;
}

/**
 * @brief 读取 512 字节扩展 CSD（CMD8）
 * @details 以单块读方式发送 SEND_EXT_CSD 命令，数据读入调用者提供的
 *          512 字节缓冲区。
 * @param[in] host 目标主机
 * @param[out] ext_csd 接收扩展 CSD 的缓冲区
 * @return VMM_OK 表示成功，否则返回命令错误码
 */
static int __mmc_send_ext_csd(struct mmc_host *host, uint8_t *ext_csd)
{
    struct mmc_cmd  cmd;
    struct mmc_data data;

    /* Get the Card Status Register */
    cmd.cmdidx     = MMC_CMD_SEND_EXT_CSD;
    cmd.resp_type  = MMC_RSP_R1;
    cmd.cmdarg     = 0;

    data.dest      = ext_csd;
    data.blocks    = 1;
    data.blocksize = 512;
    data.flags     = MMC_DATA_READ;

    return mmc_send_cmd(host, &cmd, &data);
}

/**
 * @brief 由扩展 CSD 解析 MMC 卡支持的总线模式
 * @details 初始能力设为 1 位与传统模式，SPI 模式直接返回；版本低于 4.0
 *          不支持高速，也直接返回。此后补充 4 位与 8 位能力，并根据扩展
 *          CSD 的卡类型字节补充 HS200、HS400、DDR52/HS52 与 HS 能力。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡，能力位写入 card->caps
 * @return VMM_OK 表示成功，扩展 CSD 缺失时返回 VMM_ERR_NOTSUPP
 */
static int __mmc_get_capabilities(struct mmc_host *host, struct mmc_card *card)
{
    uint8_t *ext_csd = &card->ext_csd[0];
    uint8_t  cardtype;

    card->caps = MMC_CAP_MODE_1BIT | MMC_CAP_MODE(MMC_LEGACY);

    if (mmc_host_is_spi(host)) {
        return VMM_OK;
    }

    /* Only version 4 supports high-speed */
    if (card->version < MMC_VERSION_4) {
        return VMM_OK;
    }

    if (!ext_csd) {
        DPRINTF("No ext_csd found!\n"); /* this should enver happen */
        return VMM_ERR_NOTSUPP;
    }

    card->caps |= MMC_CAP_MODE_4BIT | MMC_CAP_MODE_8BIT;

    cardtype               = ext_csd[EXT_CSD_CARD_TYPE];
    card->ext_csd_cardtype = cardtype;

    if (cardtype & (EXT_CSD_CARD_TYPE_HS200_1_2V | EXT_CSD_CARD_TYPE_HS200_1_8V)) {
        card->caps |= MMC_CAP_MODE(MMC_HS_200);
    }

    if (cardtype & (EXT_CSD_CARD_TYPE_HS400_1_2V | EXT_CSD_CARD_TYPE_HS400_1_8V)) {
        card->caps |= MMC_CAP_MODE(MMC_HS_400);
    }

    if (cardtype & EXT_CSD_CARD_TYPE_52) {
        if (cardtype & EXT_CSD_CARD_TYPE_DDR_52) {
            card->caps |= MMC_CAP_MODE(MMC_DDR_52);
        }

        card->caps |= MMC_CAP_MODE(MMC_HS_52);
    }

    if (cardtype & EXT_CSD_CARD_TYPE_26) {
        card->caps |= MMC_CAP_MODE(MMC_HS);
    }

    return VMM_OK;
}

/**
 * @brief 通过扩展 CSD 设置 MMC 卡的时序模式
 * @details 把总线模式映射为 HS_TIMING 的取值后发送切换命令；对 HS 与
 *          HS52 模式还会回读扩展 CSD，确认时序位已被卡接受，未生效时
 *          返回 VMM_ERR_NOTSUPP。不支持的模式返回 VMM_ERR_INVALID。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @param[in] mode 目标总线模式
 * @return VMM_OK 表示成功，否则返回错误码
 */
static int __mmc_set_card_speed(struct mmc_host *host, struct mmc_card *card, enum mmc_bus_mode mode)
{
    int     err;
    int     speed_bits;
    uint8_t test_csd[MMC_MAX_BLOCK_LEN];

    memset(test_csd, 0, sizeof(test_csd));

    switch (mode) {
        case MMC_HS:
        case MMC_HS_52:
        case MMC_DDR_52:
            speed_bits = EXT_CSD_TIMING_HS;
            break;

        case MMC_HS_200:
            speed_bits = EXT_CSD_TIMING_HS200;
            break;

        case MMC_HS_400:
            speed_bits = EXT_CSD_TIMING_HS400;
            break;

        case MMC_LEGACY:
            speed_bits = EXT_CSD_TIMING_LEGACY;
            break;

        default:
            return VMM_ERR_INVALID;
    }

    err = __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_HS_TIMING, speed_bits);

    if (err) {
        return err;
    }

    if ((mode == MMC_HS) || (mode == MMC_HS_52)) {
        /* Now check to see that it worked */
        err = __mmc_send_ext_csd(host, &test_csd[0]);

        if (err) {
            return err;
        }

        /* No high-speed support */
        if (!test_csd[EXT_CSD_HS_TIMING]) {
            return VMM_ERR_NOTSUPP;
        }
    }

    return 0;
}

/**
 * @brief 回读扩展 CSD 并校验只读字段
 * @details 版本低于 4.0 的卡直接返回成功；否则重新读取扩展 CSD，与缓存
 *          的扩展 CSD 比较分区支持、高容量写保护组大小、修订号、高容量
 *          擦除组大小与扇区计数，全部一致返回成功，否则返回 VMM_ERR_IO。
 *          该检查用于确认当前总线模式下的传输正确。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @return VMM_OK 表示一致，否则返回错误码
 */
static int __mmc_read_and_compare_ext_csd(struct mmc_host *host, struct mmc_card *card)
{
    int            err;
    const uint8_t *ext_csd = &card->ext_csd[0];
    uint8_t        test_csd[MMC_MAX_BLOCK_LEN];

    if (card->version < MMC_VERSION_4) {
        return 0;
    }

    memset(test_csd, 0, sizeof(test_csd));

    err = __mmc_send_ext_csd(host, &test_csd[0]);

    if (err) {
        return err;
    }

    /* Only compare read only fields */
    if (ext_csd[EXT_CSD_PARTITIONING_SUPPORT] == test_csd[EXT_CSD_PARTITIONING_SUPPORT] &&
        ext_csd[EXT_CSD_HC_WP_GRP_SIZE] == test_csd[EXT_CSD_HC_WP_GRP_SIZE] && ext_csd[EXT_CSD_REV] == test_csd[EXT_CSD_REV] &&
        ext_csd[EXT_CSD_HC_ERASE_GRP_SIZE] == test_csd[EXT_CSD_HC_ERASE_GRP_SIZE] &&
        memcmp(&ext_csd[EXT_CSD_SEC_CNT], &test_csd[EXT_CSD_SEC_CNT], 4) == 0) {
        return 0;
    }

    return VMM_ERR_IO;
}

/**
 * @brief 按总线模式选择可用的最低信号电压
 * @details 依据模式与卡类型构造卡支持的电压掩码：HS200/HS400 依据 1.8 V
 *          与 1.2 V 卡类型位，DDR52 依据 DDR 1.8 V 与 1.2 V 位，其余模式
 *          只支持 3.3 V。随后在卡支持掩码与允许掩码的交集中，从最低位
 *          （最低电压）开始逐个尝试设置信号电压，成功即返回；全部失败
 *          返回 VMM_ERR_NOTSUPP。
 * @param[in] host 目标主机
 * @param[in] ext_csd_cardtype 扩展 CSD 中的卡类型字节
 * @param[in] mode 目标总线模式
 * @param[in] allowed_mask 允许使用的电压掩码
 * @return VMM_OK 表示设置成功，否则返回 VMM_ERR_NOTSUPP
 */
static int __mmc_set_lowest_voltage(struct mmc_host *host, uint8_t ext_csd_cardtype, enum mmc_bus_mode mode, uint32_t allowed_mask)
{
    uint32_t card_mask = 0;

    switch (mode) {
        case MMC_HS_400:
        case MMC_HS_200:
            if (ext_csd_cardtype & (EXT_CSD_CARD_TYPE_HS200_1_8V | EXT_CSD_CARD_TYPE_HS400_1_8V)) {
                card_mask |= MMC_SIGNAL_VOLTAGE_180;
            }

            if (ext_csd_cardtype & (EXT_CSD_CARD_TYPE_HS200_1_2V | EXT_CSD_CARD_TYPE_HS400_1_2V)) {
                card_mask |= MMC_SIGNAL_VOLTAGE_120;
            }

            break;

        case MMC_DDR_52:
            if (ext_csd_cardtype & EXT_CSD_CARD_TYPE_DDR_1_8V) {
                card_mask |= MMC_SIGNAL_VOLTAGE_330 | MMC_SIGNAL_VOLTAGE_180;
            }

            if (ext_csd_cardtype & EXT_CSD_CARD_TYPE_DDR_1_2V) {
                card_mask |= MMC_SIGNAL_VOLTAGE_120;
            }

            break;

        default:
            card_mask |= MMC_SIGNAL_VOLTAGE_330;
            break;
    }

    while (card_mask & allowed_mask) {
        enum mmc_voltage best_match;

        best_match = 1 << (ffs(card_mask & allowed_mask) - 1);

        if (!mmc_set_signal_voltage(host, best_match)) {
            return 0;
        }

        allowed_mask &= ~best_match;
    }

    return VMM_ERR_NOTSUPP;
}

static const struct mode_width_tuning mmc_modes_by_pref[] = {
    {.mode = MMC_HS_400, .widths = MMC_CAP_MODE_8BIT, .tuning = MMC_CMD_SEND_TUNING_BLOCK_HS200},
    {.mode = MMC_HS_200, .widths = MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT, .tuning = MMC_CMD_SEND_TUNING_BLOCK_HS200},
    {
     .mode   = MMC_DDR_52,
     .widths = MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT,
     },
    {
     .mode   = MMC_HS_52,
     .widths = MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = MMC_HS,
     .widths = MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     },
    {
     .mode   = MMC_LEGACY,
     .widths = MMC_CAP_MODE_8BIT | MMC_CAP_MODE_4BIT | MMC_CAP_MODE_1BIT,
     }
};

#define for_each_mmc_mode_by_pref(caps, mwt)                                                                                                         \
    for (mwt = mmc_modes_by_pref; mwt < mmc_modes_by_pref + array_size(mmc_modes_by_pref); mwt++)                                                    \
        if (caps & MMC_CAP_MODE(mwt->mode))

static const struct ext_csd_bus_width {
    uint32_t cap;
    bool     is_ddr;
    uint32_t ext_csd_bits;
} ext_csd_bus_width[] = {
    {MMC_CAP_MODE_8BIT, TRUE,  EXT_CSD_DDR_BUS_WIDTH_8},
    {MMC_CAP_MODE_4BIT, TRUE,  EXT_CSD_DDR_BUS_WIDTH_4},
    {MMC_CAP_MODE_8BIT, FALSE, EXT_CSD_BUS_WIDTH_8    },
    {MMC_CAP_MODE_4BIT, FALSE, EXT_CSD_BUS_WIDTH_4    },
    {MMC_CAP_MODE_1BIT, FALSE, EXT_CSD_BUS_WIDTH_1    },
};

/**
 * @brief HS400 模式的切换流程
 * @details 先切到 HS200 时序并设置主机时钟，执行 HS200 调优；随后回退到
 *          HS 时序并以 HS 频率设置主机时钟，切换卡的 8 位 DDR 总线宽度，
 *          再切到 HS400 时序，最后记录 HS400 模式并设置主机时钟。
 * @param[in] host 目标主机
 * @param[in] card 目标卡
 * @return VMM_OK 表示成功，否则返回错误码
 * @note 回退到 HS 时序时未检查 __mmc_set_card_speed 的返回值，
 *       属代码现状，本批仅登记不改。
 */
static int __mmc_select_hs400(struct mmc_host *host, struct mmc_card *card)
{
    int err;

    /* Set timing to HS200 for tuning */
    err = __mmc_set_card_speed(host, card, MMC_HS_200);

    if (err) {
        return err;
    }

    /* configure the bus mode (host) */
    mmc_select_mode(card, MMC_HS_200);
    mmc_set_clock(host, card->tran_speed, FALSE);

    /* execute tuning if needed */
    err = mmc_execute_tuning(host, MMC_CMD_SEND_TUNING_BLOCK_HS200);

    if (err) {
        DPRINTF("tuning failed\n");
        return err;
    }

    /* Set back to HS */
    __mmc_set_card_speed(host, card, MMC_HS);
    mmc_set_clock(host, mmc_mode2freq(card, MMC_HS), FALSE);

    err = __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_BUS_WIDTH, EXT_CSD_BUS_WIDTH_8 | EXT_CSD_DDR_FLAG);

    if (err) {
        return err;
    }

    err = __mmc_set_card_speed(host, card, MMC_HS_400);

    if (err) {
        return err;
    }

    mmc_select_mode(card, MMC_HS_400);
    err = mmc_set_clock(host, card->tran_speed, FALSE);

    if (err) {
        return err;
    }

    return 0;
}

#define for_each_supported_width(caps, ddr, ecbv)                                                                                                    \
    for (ecbv = ext_csd_bus_width; ecbv < ext_csd_bus_width + array_size(ext_csd_bus_width); ecbv++)                                                 \
        if ((ddr == ecbv->is_ddr) && (caps & ecbv->cap))

/**
 * @brief 为 MMC 卡选择最佳总线模式与位宽
 * @details 取卡能力与主机能力的交集，版本低于 4.0 直接返回成功，并把主机
 *          时钟降回传统频率。随后按优先级遍历模式表（HS400、HS200、DDR52、
 *          HS52、HS、传统），对每个模式的每种可用位宽（DDR 与非 DDR 分别
 *          匹配）尝试：先保存并设置最低可用信号电压，切换卡的总线宽度，
 *          设置主机位宽；HS400 走专用流程，其余模式设置卡速度、必要时
 *          再次切换 DDR 位宽、记录模式并设置主机时钟，需要时执行调优；
 *          最后回读扩展 CSD 校验。失败时恢复原电压、把卡与主机退回 1 位
 *          传统模式后继续尝试，全部失败返回 VMM_ERR_NOTSUPP。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_NOTSUPP 等错误码
 */
static int __mmc_select_mode_and_width(struct mmc_host *host, struct mmc_card *card)
{
    int                             err;
    uint32_t                        card_caps;
    uint8_t                        *ext_csd = &card->ext_csd[0];
    const struct mode_width_tuning *mwt;
    const struct ext_csd_bus_width *ecbw;

    DPRINTF("Host capabilities = 0x%08x\n", host->caps);
    DPRINTF("Card capabilities = 0x%08x\n", card->caps);

    /* Restrict card's capabilities by what the host can do */
    card_caps = card->caps & host->caps;

    /* Only version 4 of MMC supports wider bus widths */
    if (card->version < MMC_VERSION_4) {
        return 0;
    }

    if (!ext_csd) {
        DPRINTF("No ext_csd found!\n"); /* this should enver happen */
        return VMM_ERR_NOTSUPP;
    }

    mmc_set_clock(host, card->legacy_speed, FALSE);

    for_each_mmc_mode_by_pref(card_caps, mwt)
    {
        for_each_supported_width(card_caps & mwt->widths, mmc_is_mode_ddr(mwt->mode), ecbw)
        {
            enum mmc_voltage old_voltage;
            DPRINTF(
                "Trying mode %s width %d (at %d MHz)\n", mmc_mode_name(mwt->mode), mmc_bus_width(ecbw->cap),
                mmc_mode2freq(card, mwt->mode) / 1000000);

            old_voltage = host->ios.signal_voltage;
            err         = __mmc_set_lowest_voltage(host, card->ext_csd_cardtype, mwt->mode, MMC_ALL_SIGNAL_VOLTAGE);

            if (err) {
                continue;
            }

            /* configure the bus width (card + host) */
            err = __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_BUS_WIDTH, ecbw->ext_csd_bits & ~EXT_CSD_DDR_FLAG);

            if (err) {
                goto error;
            }

            mmc_set_bus_width(host, mmc_bus_width(ecbw->cap));

            if (mwt->mode == MMC_HS_400) {
                err = __mmc_select_hs400(host, card);

                if (err) {
                    DPRINTF("Select HS400 failed %d\n", err);
                    goto error;
                }
            } else {
                /* configure the bus speed (card) */
                err = __mmc_set_card_speed(host, card, mwt->mode);

                if (err) {
                    goto error;
                }

                /*
                 * configure the bus width AND the ddr mode
                 * (card). The host side will be taken care
                 * of in the next step
                 */
                if (ecbw->ext_csd_bits & EXT_CSD_DDR_FLAG) {
                    err = __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_BUS_WIDTH, ecbw->ext_csd_bits);

                    if (err) {
                        goto error;
                    }
                }

                /* configure the bus mode (host) */
                mmc_select_mode(card, mwt->mode);
                mmc_set_clock(host, card->tran_speed, FALSE);

                /* execute tuning if needed */
                if (mwt->tuning) {
                    err = mmc_execute_tuning(host, mwt->tuning);

                    if (err) {
                        DPRINTF("tuning failed\n");
                        goto error;
                    }
                }
            }

            /* do a transfer to check the configuration */
            err = __mmc_read_and_compare_ext_csd(host, card);

            if (!err) {
                return 0;
            }

        error:
            mmc_set_signal_voltage(host, old_voltage);
            /* if an error occured, revert to a safer bus mode */
            __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_BUS_WIDTH, EXT_CSD_BUS_WIDTH_1);
            mmc_select_mode(card, MMC_LEGACY);
            mmc_set_bus_width(host, 1);
        }
    }

    DPRINTF("unable to select a mode\n");

    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 按分区号选择卡的当前容量
 * @details 分区 0 使用用户分区容量；分区 1 与 2 使用引导分区容量；分区 3
 *          使用 RPMB 分区容量；分区 4 到 7 使用对应通用分区容量；其他
 *          分区号返回 VMM_ERR_INVALID。
 * @param[in,out] card 目标卡，容量写入 card->capacity
 * @param[in] part_num 分区号
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_INVALID
 */
static int __mmc_set_capacity(struct mmc_card *card, int part_num)
{
    switch (part_num) {
        case 0:
            card->capacity = card->capacity_user;
            break;

        case 1:
        case 2:
            card->capacity = card->capacity_boot;
            break;

        case 3:
            card->capacity = card->capacity_rpmb;
            break;

        case 4:
        case 5:
        case 6:
        case 7:
            card->capacity = card->capacity_gp[part_num - 4];
            break;

        default:
            return VMM_ERR_INVALID;
    }

    return VMM_OK;
}

/**
 * @brief 解析扩展 CSD 并完成 MMC 4.x 卡的启动配置
 * @details 对 SD 卡或版本低于 4.0 的卡直接返回。清零并读取扩展 CSD，由
 *          修订号映射卡版本；4.2 及以上版本按扇区计数计算用户容量（仅当
 *          容量超过 2 GiB 时采用）。随后解析分区设置完成标志、分区支持、
 *          分区配置、分区属性、引导与 RPMB 容量、四个通用分区容量以及
 *          增强用户区大小与起始地址（高容量卡需换算为字节）。若存在分区
 *          则置位 ERASE_GROUP_DEF 并按高容量擦除组大小或 CSD 计算擦除组
 *          大小（分区完成且高容量时重新计算用户容量），最后记录写保护组
 *          大小与写重定位设置。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回读取或切换命令的错误码
 */
static int __mmc_startup_v4(struct mmc_host *host, struct mmc_card *card)
{
    int                   err, i;
    uint64_t              capacity;
    bool                  has_parts = FALSE;
    bool                  part_completed;
    uint8_t              *ext_csd        = &card->ext_csd[0];
    static const uint32_t mmc_versions[] = {MMC_VERSION_4,    MMC_VERSION_4_1, MMC_VERSION_4_2, MMC_VERSION_4_3, MMC_VERSION_4_4,
                                            MMC_VERSION_4_41, MMC_VERSION_4_5, MMC_VERSION_5_0, MMC_VERSION_5_1};

    if (IS_SD(card) || (card->version < MMC_VERSION_4)) {
        return 0;
    }

    memset(card->ext_csd, 0, sizeof(card->ext_csd));

    /* check ext_csd version and capacity */
    err = __mmc_send_ext_csd(host, ext_csd);

    if (err) {
        return err;
    }

    if (ext_csd[EXT_CSD_REV] >= array_size(mmc_versions)) {
        return VMM_ERR_INVALID;
    }

    card->version = mmc_versions[ext_csd[EXT_CSD_REV]];

    if (card->version >= MMC_VERSION_4_2) {
        /*
         * According to the JEDEC Standard, the value of
         * ext_csd's capacity is valid if the value is more
         * than 2GB
         */
        capacity = ext_csd[EXT_CSD_SEC_CNT] << 0 | ext_csd[EXT_CSD_SEC_CNT + 1] << 8 | ext_csd[EXT_CSD_SEC_CNT + 2] << 16 |
                   ext_csd[EXT_CSD_SEC_CNT + 3] << 24;
        capacity *= MMC_MAX_BLOCK_LEN;

        if ((capacity >> 20) > 2 * 1024) {
            card->capacity_user = capacity;
        }
    }

    /* The partition data may be non-zero but it is only
     * effective if PARTITION_SETTING_COMPLETED is set in
     * EXT_CSD, so ignore any data if this bit is not set,
     * except for enabling the high-capacity group size
     * definition (see below).
     */
    part_completed     = !!(ext_csd[EXT_CSD_PARTITION_SETTING] & EXT_CSD_PARTITION_SETTING_COMPLETED);

    /* store the partition info of emmc */
    card->part_support = ext_csd[EXT_CSD_PARTITIONING_SUPPORT];

    if ((ext_csd[EXT_CSD_PARTITIONING_SUPPORT] & PART_SUPPORT) || ext_csd[EXT_CSD_BOOT_MULT]) {
        card->part_config = ext_csd[EXT_CSD_PART_CONF];
    }

    if (part_completed && (ext_csd[EXT_CSD_PARTITIONING_SUPPORT] & ENHNCD_SUPPORT)) {
        card->part_attr = ext_csd[EXT_CSD_PARTITIONS_ATTRIBUTE];
    }

    card->capacity_boot = ext_csd[EXT_CSD_BOOT_MULT] << 17;

    card->capacity_rpmb = ext_csd[EXT_CSD_RPMB_MULT] << 17;

    for (i = 0; i < 4; i++) {
        int      idx  = EXT_CSD_GP_SIZE_MULT + i * 3;
        uint32_t mult = (ext_csd[idx + 2] << 16) + (ext_csd[idx + 1] << 8) + ext_csd[idx];

        if (mult) {
            has_parts = true;
        }

        if (!part_completed) {
            continue;
        }

        card->capacity_gp[i] = mult;
        card->capacity_gp[i] *= ext_csd[EXT_CSD_HC_ERASE_GRP_SIZE];
        card->capacity_gp[i] *= ext_csd[EXT_CSD_HC_WP_GRP_SIZE];
        card->capacity_gp[i] <<= 19;
    }

    if (part_completed) {
        card->enh_user_size = (ext_csd[EXT_CSD_ENH_SIZE_MULT + 2] << 16) + (ext_csd[EXT_CSD_ENH_SIZE_MULT + 1] << 8) + ext_csd[EXT_CSD_ENH_SIZE_MULT];
        card->enh_user_size *= ext_csd[EXT_CSD_HC_ERASE_GRP_SIZE];
        card->enh_user_size *= ext_csd[EXT_CSD_HC_WP_GRP_SIZE];
        card->enh_user_size <<= 19;
        card->enh_user_start = (ext_csd[EXT_CSD_ENH_START_ADDR + 3] << 24) + (ext_csd[EXT_CSD_ENH_START_ADDR + 2] << 16) +
                               (ext_csd[EXT_CSD_ENH_START_ADDR + 1] << 8) + ext_csd[EXT_CSD_ENH_START_ADDR];

        if (card->high_capacity) {
            card->enh_user_start <<= 9;
        }
    }

    /*
     * Host needs to enable ERASE_GRP_DEF bit if device is
     * partitioned. This bit will be lost every time after a reset
     * or power off. This will affect erase size.
     */
    if (part_completed) {
        has_parts = TRUE;
    }

    if ((ext_csd[EXT_CSD_PARTITIONING_SUPPORT] & PART_SUPPORT) && (ext_csd[EXT_CSD_PARTITIONS_ATTRIBUTE] & PART_ENH_ATTRIB)) {
        has_parts = TRUE;
    }

    if (has_parts) {
        err = __mmc_switch(host, card, EXT_CSD_CMD_SET_NORMAL, EXT_CSD_ERASE_GROUP_DEF, 1);

        if (err) {
            return err;
        }

        ext_csd[EXT_CSD_ERASE_GROUP_DEF] = 1;
    }

    if (ext_csd[EXT_CSD_ERASE_GROUP_DEF] & 0x01) {
        /* Read out group size from ext_csd */
        card->erase_grp_size = ext_csd[EXT_CSD_HC_ERASE_GRP_SIZE] * 1024;

        /*
         * if high capacity and partition setting completed
         * SEC_COUNT is valid even if it is smaller than 2 GiB
         * JEDEC Standard JESD84-B45, 6.2.4
         */
        if (card->high_capacity && part_completed) {
            capacity = (ext_csd[EXT_CSD_SEC_CNT]) | (ext_csd[EXT_CSD_SEC_CNT + 1] << 8) | (ext_csd[EXT_CSD_SEC_CNT + 2] << 16) |
                       (ext_csd[EXT_CSD_SEC_CNT + 3] << 24);
            capacity *= MMC_MAX_BLOCK_LEN;
            card->capacity_user = capacity;
        }
    } else {
        /* Calculate the group size from the csd value. */
        int erase_gsz, erase_gmul;

        erase_gsz            = (card->csd[2] & 0x00007c00) >> 10;
        erase_gmul           = (card->csd[2] & 0x000003e0) >> 5;
        card->erase_grp_size = (erase_gsz + 1) * (erase_gmul + 1);
    }

    card->hc_wp_grp_size = 1024 * ext_csd[EXT_CSD_HC_ERASE_GRP_SIZE] * ext_csd[EXT_CSD_HC_WP_GRP_SIZE];

    card->wr_rel_set     = ext_csd[EXT_CSD_WR_REL_SET];

    return 0;
}

/**
 * @brief 完成 SD/MMC 卡的启动初始化
 * @details 依次：SPI 模式下按需打开 CRC 校验；读取 CID（SPI 用专用命令）；
 *          非 SPI 时设置或读取相对地址；读取 CSD 并查询状态；保存 CSD，
 *          未知版本时由 CSD 结构字段推断版本；由 CSD 计算传统模式频率、
 *          DSR 支持、读写块长度；由 CSD 计算用户容量并清零引导、RPMB 与
 *          通用分区容量；把块长度限制在 512 字节以内；按需发送 SET_DSR；
 *          非 SPI 时选中卡使其进入传输状态。随后设置擦除组大小与分区
 *          配置，调用 __mmc_startup_v4 与 __mmc_set_capacity，并按卡类型
 *          获取能力、选择模式与位宽，记录最佳模式，DDR 模式下把读写块
 *          长度固定为 512 字节。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回相应错误码
 */
static int __mmc_startup(struct mmc_host *host, struct mmc_card *card)
{
    int            err, i;
    uint32_t       mult, freq;
    uint64_t       cmult, csize;
    struct mmc_cmd cmd;
    int            timeout = 1000;

    if (!host || !card) {
        return VMM_ERR_FAIL;
    }

#ifdef CONFIG_MMC_SPI_CRC_ON

    if (mmc_host_is_spi(host)) { /* enable CRC check for spi */
        cmd.cmdidx    = MMC_CMD_SPI_CRC_ON_OFF;
        cmd.resp_type = MMC_RSP_R1;
        cmd.cmdarg    = 1;
        err           = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }
    }

#endif

    /* Put the Card in Identify Mode */
    cmd.cmdidx    = mmc_host_is_spi(host) ? MMC_CMD_SEND_CID : MMC_CMD_ALL_SEND_CID; /* cmd not supported in spi */
    cmd.resp_type = MMC_RSP_R2;
    cmd.cmdarg    = 0;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    memcpy(card->cid, cmd.response, 16);

    /*
     * For MMC cards, set the Relative Address.
     * For SD cards, get the Relatvie Address.
     * This also puts the cards into Standby State
     */
    if (!mmc_host_is_spi(host)) { /* cmd not supported in spi */
        cmd.cmdidx    = SD_CMD_SEND_RELATIVE_ADDR;
        cmd.cmdarg    = card->rca << 16;
        cmd.resp_type = MMC_RSP_R6;
        err           = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }

        if (IS_SD(card)) {
            card->rca = (cmd.response[0] >> 16) & 0xffff;
        }
    }

    /* Get the card-specific data */
    cmd.cmdidx    = MMC_CMD_SEND_CSD;
    cmd.resp_type = MMC_RSP_R2;
    cmd.cmdarg    = card->rca << 16;
    err           = mmc_send_cmd(host, &cmd, NULL);

    if (!err) {
        err = mmc_send_status(host, card, timeout);
    }

    if (err) {
        return err;
    }

    /* Save card-specific data */
    card->csd[0] = cmd.response[0];
    card->csd[1] = cmd.response[1];
    card->csd[2] = cmd.response[2];
    card->csd[3] = cmd.response[3];

    if (card->version == MMC_VERSION_UNKNOWN) {
        int version = (cmd.response[0] >> 26) & 0xf;

        switch (version) {
            case 0:
                card->version = MMC_VERSION_1_2;
                break;

            case 1:
                card->version = MMC_VERSION_1_4;
                break;

            case 2:
                card->version = MMC_VERSION_2_2;
                break;

            case 3:
                card->version = MMC_VERSION_3;
                break;

            case 4:
                card->version = MMC_VERSION_4;
                break;

            default:
                card->version = MMC_VERSION_1_2;
                break;
        };
    }

    /* Determine card parameters */
    freq               = fbase[(cmd.response[0] & 0x7)];
    mult               = multipliers[((cmd.response[0] >> 3) & 0xf)];

    card->legacy_speed = freq * mult;
    mmc_select_mode(card, MMC_LEGACY);

    card->dsr_imp     = ((cmd.response[1] >> 12) & 0x1);
    card->read_bl_len = 1 << ((cmd.response[1] >> 16) & 0xf);

    if (IS_SD(card)) {
        card->write_bl_len = card->read_bl_len;
    } else {
        card->write_bl_len = 1 << ((cmd.response[3] >> 22) & 0xf);
    }

    if (card->high_capacity) {
        csize = (card->csd[1] & 0x3f) << 16 | (card->csd[2] & 0xffff0000) >> 16;
        cmult = 8;
    } else {
        csize = (card->csd[1] & 0x3ff) << 2 | (card->csd[2] & 0xc0000000) >> 30;
        cmult = (card->csd[2] & 0x00038000) >> 15;
    }

    card->capacity_user = (csize + 1) << (cmult + 2);
    card->capacity_user *= card->read_bl_len;
    card->capacity_boot = 0;
    card->capacity_rpmb = 0;

    for (i = 0; i < 4; i++) {
        card->capacity_gp[i] = 0;
    }

    if (card->read_bl_len > 512) {
        card->read_bl_len = 512;
    }

    if (card->write_bl_len > 512) {
        card->write_bl_len = 512;
    }

    if ((card->dsr_imp) && (0xffffffff != card->dsr)) {
        cmd.cmdidx    = MMC_CMD_SET_DSR;
        cmd.cmdarg    = (card->dsr & 0xffff) << 16;
        cmd.resp_type = MMC_RSP_NONE;

        if (mmc_send_cmd(host, &cmd, NULL)) {
            vmm_printf("MMC: SET_DSR failed\n");
        }
    }

    /* Select the card, and put it into Transfer Mode */
    if (!mmc_host_is_spi(host)) { /* cmd not supported in spi */
        cmd.cmdidx    = MMC_CMD_SELECT_CARD;
        cmd.resp_type = MMC_RSP_R1;
        cmd.cmdarg    = card->rca << 16;
        err           = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }
    }

    /* For SD, its erase group is always one sector */
    card->erase_grp_size = 1;
    card->part_config    = MMCPART_NOAVAILABLE;

    /* Startup MMCv4 card */
    err                  = __mmc_startup_v4(host, card);

    if (err) {
        return err;
    }

    /* Set card capacity based on current partition */
    err = __mmc_set_capacity(card, card->part_num);

    if (err) {
        return err;
    }

    /* Change card frequency and update capablities */
    if (IS_SD(card)) {
        err = __sd_get_capabilities(host, card);

        if (err) {
            return err;
        }

        err = __sd_select_mode_and_width(host, card);
    } else {
        err = __mmc_get_capabilities(host, card);

        if (err) {
            return err;
        }

        err = __mmc_select_mode_and_width(host, card);
    }

    if (err) {
        return err;
    }

    card->best_mode = card->selected_mode;

    /* Fix the block length for DDR mode */
    if (card->ddr_mode) {
        card->read_bl_len  = 512;
        card->write_bl_len = 512;
    }

    return VMM_OK;
}

/**
 * @brief 发送 SD 卡的 ACMD41 查询工作条件
 * @details 最多尝试 10 轮，每轮先发 APP_CMD，再发 ACMD41，参数为为主机
 *          支持电压与 0xff8000 的交集（SPI 模式下为 0），版本 2 的卡还要
 *          置 HCS 位。若卡已上电却不报告任何有效电压则判定不是 SD 卡。
 *          每轮之间延时 10 ms，直到卡置起忙位或次数用尽。超时返回
 *          VMM_ERR_TIMEDOUT；SPI 模式还需用专用命令读取 OCR。最后记录
 *          OCR、高容量标志并把相对地址清零，非版本 2 的卡版本降为 1.0。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回错误码
 * @note 若卡恰好在最后一次循环中完成上电，循环退出后 timeout 已减为 0，
 *       仍会被判为超时，属代码现状，本批仅登记不改。
 */
static int __sd_send_op_cond(struct mmc_host *host, struct mmc_card *card)
{
    int            err;
    int            timeout = 10;
    struct mmc_cmd cmd;

    do {
        cmd.cmdidx    = MMC_CMD_APP_CMD;
        cmd.resp_type = MMC_RSP_R1;
        cmd.cmdarg    = 0;

        err           = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }

        cmd.cmdidx      = SD_CMD_APP_SEND_OP_COND;
        cmd.resp_type   = MMC_RSP_R3;
        cmd.response[0] = 0;

        /*
         * Most cards do not answer if some reserved bits
         * in the ocr are set. However, Some controller
         * can set bit 7 (reserved for low voltages), but
         * how to manage low voltages SD card is not yet
         * specified.
         */
        cmd.cmdarg      = mmc_host_is_spi(host) ? 0 : (host->voltages & 0xff8000);

        if (card->version == SD_VERSION_2) {
            cmd.cmdarg |= OCR_HCS;
        }

        err = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
        }

        /* If card is powered-up then check whether
         * it has any valid voltages as-per SD spec
         */
        if (!mmc_host_is_spi(host) && (cmd.response[0] & OCR_BUSY) && !(cmd.response[0] & OCR_VOLTAGE_MASK)) {
            /* No valid voltages hence this is not a SD card */
            return VMM_ERR_NODEV;
        }

        vmm_udelay(10000);
    } while ((!(cmd.response[0] & OCR_BUSY)) && timeout--);

    if (timeout <= 0) {
        return VMM_ERR_TIMEDOUT;
    }

    if (card->version != SD_VERSION_2) {
        card->version = SD_VERSION_1_0;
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

    card->ocr           = cmd.response[0];
    card->high_capacity = ((card->ocr & OCR_HCS) == OCR_HCS);
    card->rca           = 0;

    return VMM_OK;
}

/**
 * @brief 发送 MMC 卡的 CMD1 查询工作条件
 * @details 先发送 CMD0 使卡进入空闲状态，再发一次 CMD1 获取初始 OCR 并
 *          延时 1 ms。随后循环发送 CMD1（参数取主机电压与卡报告电压的
 *          交集，SPI 模式为 0，主机支持高容量时置 HCS 位），每次延时
 *          1 ms，最多 10 轮，直到卡置起忙位。超时返回 VMM_ERR_TIMEDOUT；
 *          SPI 模式还需用专用命令读取 OCR。最后记录未知版本、OCR、高容量
 *          标志并清零相对地址。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示成功，否则返回错误码
 * @note 与 __sd_send_op_cond 相同，最后一次循环中完成上电时会被误判为
 *       超时，属代码现状，本批仅登记不改。
 */
int mmc_send_op_cond(struct mmc_host *host, struct mmc_card *card)
{
    int            err;
    int            timeout = 10;
    struct mmc_cmd cmd;

    /* Some cards seem to need this */
    mmc_go_idle(host);

    /* Asking to the card its capabilities */
    cmd.cmdidx      = MMC_CMD_SEND_OP_COND;
    cmd.resp_type   = MMC_RSP_R3;
    cmd.cmdarg      = 0;
    cmd.response[0] = 0;

    err             = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    vmm_udelay(1000);

    do {
        cmd.cmdidx    = MMC_CMD_SEND_OP_COND;
        cmd.resp_type = MMC_RSP_R3;
        cmd.cmdarg    = (mmc_host_is_spi(host) ? 0 : (host->voltages & (cmd.response[0] & OCR_VOLTAGE_MASK)) | (cmd.response[0] & OCR_ACCESS_MODE));

        if (host->caps & MMC_CAP_MODE_HC) {
            cmd.cmdarg |= OCR_HCS;
        }

        cmd.response[0] = 0;

        err             = mmc_send_cmd(host, &cmd, NULL);

        if (err) {
            return err;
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
 * @brief 发送 CMD8 探测 SD 2.0 卡
 * @details 参数中的电压位根据主机是否支持 2.7 到 3.6 V 设置，并附带
 *          0xAA 校验图样；使用 R7 响应。响应低 8 位不等于 0xAA 时返回
 *          VMM_ERR_IO，否则把卡版本记为 SD 2.0。
 * @param[in] host 目标主机
 * @param[in,out] card 目标卡
 * @return VMM_OK 表示是 SD 2.0 卡，否则返回错误码
 */
int mmc_send_if_cond(struct mmc_host *host, struct mmc_card *card)
{
    int            err;
    struct mmc_cmd cmd;

    cmd.cmdidx    = SD_CMD_SEND_IF_COND;
    /* We set the bit if the host supports voltages between 2.7 and 3.6 V */
    cmd.cmdarg    = ((host->voltages & 0xff8000) != 0) << 8 | 0xaa;
    cmd.resp_type = MMC_RSP_R7;

    err           = mmc_send_cmd(host, &cmd, NULL);

    if (err) {
        return err;
    }

    if ((cmd.response[0] & 0xff) != 0xaa) {
        return VMM_ERR_IO;
    } else {
        card->version = SD_VERSION_2;
    }

    return VMM_OK;
}

/**
 * @brief 检测并挂载 SD/MMC 卡，创建对应块设备
 * @details 主机已有卡对象时直接返回；否则分配卡对象并初始化版本与频率。
 *          依次检查卡检测、执行主机侧卡初始化、设置传统模式与初始状态、
 *          发送 CMD0 复位并清零分区号；随后用 CMD8 探测 SD 2.0，再发送
 *          ACMD41，若超时或报告无设备则改走 MMC 的 CMD1 流程；之后执行
 *          通用启动流程。成功后分配块设备，用 CID 组装厂商、序列号、
 *          产品名与版本描述（剔除不可打印字符），设置块大小（取读写块
 *          长度的较大值）、起始扇区与总块数，挂接主机请求队列并注册块
 *          设备，最后打印模式、位宽与容量信息。失败时按已完成的步骤
 *          释放块设备、卡对象。
 * @param[in] host 目标主机
 * @return VMM_OK 表示挂载成功，否则返回相应错误码
 */
int __mmc_sd_attach(struct mmc_host *host)
{
    int                 i, rc = VMM_OK;
    char                str[16];
    struct mmc_card    *card;
    vmm_block_device_t *block_device;

    if (!host) {
        return VMM_ERR_FAIL;
    }

    /* If mmc card instance available then do nothing */
    if (host->card) {
        rc = VMM_OK;
        goto detect_done;
    }

    /* Allocate new mmc card instance */
    host->card = vmm_zalloc(sizeof(struct mmc_card));

    if (!host->card) {
        rc = VMM_ERR_NOMEM;
        goto detect_done;
    }

    card               = host->card;
    card->version      = MMC_VERSION_UNKNOWN;
    card->legacy_speed = host->f_min;

    /* Attempt to detect mmc card */
    if (!mmc_getcd(host)) {
        rc = VMM_ERR_NOTAVAIL;
        goto detect_freecard_fail;
    }

    /* Do mmc host specific mmc card init */
    rc = mmc_init_card(host, host->card);

    if (rc) {
        goto detect_freecard_fail;
    }

    /* Set initial mmc host and mmc card state */
    mmc_select_mode(host->card, MMC_LEGACY);
    mmc_set_initial_state(host);

    /* Reset card */
    rc = mmc_go_idle(host);

    if (rc) {
        goto detect_freecard_fail;
    }

    /* The internal partition reset to user partition(0) at every CMD0 */
    host->card->part_num = 0;

    /* Test for SD version 2 */
    rc                   = mmc_send_if_cond(host, host->card);

    /* Now try to get the SD card's operating condition */
    rc                   = __sd_send_op_cond(host, host->card);

    /* If the command timed out, we check for MMC card */
    if ((rc == VMM_ERR_TIMEDOUT) || (rc == VMM_ERR_NODEV)) {
        rc = mmc_send_op_cond(host, host->card);

        if (rc) {
            goto detect_freecard_fail;
        }
    } else if (rc) {
        goto detect_freecard_fail;
    }

    /* Startup mmc/sd card */
    rc = __mmc_startup(host, host->card);

    if (rc) {
        goto detect_freecard_fail;
    }

    /* Allocate new block device instance */
    card->block_device = vmm_block_device_alloc();

    if (!card->block_device) {
        rc = VMM_ERR_NOMEM;
        goto detect_freecard_fail;
    }

    block_device = card->block_device;

    /* Setup block device instance */
    memset(str, 0, sizeof(str));
    str[0] = (card->cid[0] & 0xff);
    str[1] = ((card->cid[1] >> 24) & 0xff);
    str[2] = ((card->cid[1] >> 16) & 0xff);
    str[3] = ((card->cid[1] >> 8) & 0xff);
    str[4] = (card->cid[1] & 0xff);
    str[5] = ((card->cid[2] >> 24) & 0xff);

    for (i = 0; i < 6; i++) {
        if (!vmm_is_printable(str[i])) {
            str[i] = '\0';
        }
    }

    vmm_snprintf(block_device->name, sizeof(block_device->name), "mmc%d", host->host_num);
    vmm_snprintf(
        block_device->desc, sizeof(block_device->desc),
        "%s-%d.%d Manufacturer=%06x Serial=%04x%04x "
        "Product=%c%c%c%c%c%c Rev=%d.%d",
        IS_SD(host->card) ? "SD" : "MMC", EXTRACT_SDMMC_MAJOR_VERSION(host->card->version), EXTRACT_SDMMC_MINOR_VERSION(host->card->version),
        (card->cid[0] >> 24), (card->cid[2] & 0xffff), ((card->cid[3] >> 16) & 0xffff), str[0], str[1], str[2], str[3], str[4], str[5],
        ((card->cid[2] >> 20) & 0xf), ((card->cid[2] >> 16) & 0xf));
    block_device->dev.parent = host->dev;
    block_device->flags      = VMM_BLOCK_DEVICE_RW;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (card->read_bl_len < card->write_bl_len) {
        block_device->block_size = card->write_bl_len;
    } else {
        block_device->block_size = card->read_bl_len;
    }

    block_device->start_lba  = 0;
    block_device->num_blocks = udiv64(card->capacity, block_device->block_size);

    /* Setup request queue for block device instance */
    block_device->rq         = vmm_block_request_queue_to_rq(host->brq);

    /* Register block device instance */
    rc                       = vmm_block_device_register(card->block_device);

    if (rc) {
        goto detect_freebdev_fail;
    }

    /* Print banner */
    vmm_linfo(block_device->name, "using %s mode and %dbit bus-width\n", host->card->mode_name, mmc_bus_width(host->card->caps));
    vmm_linfo(block_device->name, "capacity %" PRIu64 " blocks of %d bytes\n", block_device->num_blocks, block_device->block_size);
    vmm_linfo(block_device->name, "%s\n", block_device->desc);

    rc = VMM_OK;
    goto detect_done;

detect_freebdev_fail:
    vmm_block_device_free(host->card->block_device);
detect_freecard_fail:
    vmm_free(host->card);
    host->card = NULL;
detect_done:
    return rc;
}
