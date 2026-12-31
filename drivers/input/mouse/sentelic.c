/**
 * @file drivers/input/mouse/sentelic.c
 * @brief 中文简要说明
 */
/*-
 * Finger Sensing Pad PS/2 mouse driver.
 *
 * Copyright (C) 2005-2007 Asia Vital Components Co., Ltd.
 * Copyright (C) 2005-2012 Tai-hwa Liang, Sentelic Corporation.
 *
 *   This program is free software; you can redistribute it and/or
 *   modify it under the terms of the GNU General Public License
 *   as published by the Free Software Foundation; either version 2
 *   of the License, or (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <linux/ctype.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/jiffies.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>

#include "psmouse.h"
#include "sentelic.h"

/*
 * Timeout for FSP PS/2 command only (in milliseconds).
 */
#define FSP_CMD_TIMEOUT   200
#define FSP_CMD_TIMEOUT2  30

#define GET_ABS_X(packet) ((packet[1] << 2) | ((packet[3] >> 2) & 0x03))
#define GET_ABS_Y(packet) ((packet[2] << 2) | (packet[3] & 0x03))

/** Driver version. */
static const char fsp_drv_ver[] = "1.1.0-K";

/**
 * @brief 规避采样率取值：必要时把待发送的寄存器值做高低半字节交换
 *
 * @details 若 reg_val 恰为 10、20、40、60、80、100、200 之一（这些值会被固件
 *          误当作 PS/2 采样率命令），返回交换半字节后的 (reg_val >> 4) |
 *          (reg_val << 4)；否则原样返回。调用方会配合专用前缀发送交换后的值，
 *          硬件才不会把它当命令。
 *
 * @param[in] reg_val 待检查的字节
 *
 * @return 需要交换时返回交换结果，否则返回原值
 */
static unsigned char fsp_test_swap_cmd(unsigned char reg_val)
{
    switch (reg_val) {
        case 10:
        case 20:
        case 40:
        case 60:
        case 80:
        case 100:
        case 200:
            /*
             * The requested value being sent to FSP matched to possible
             * sample rates, swap the given value such that the hardware
             * wouldn't get confused.
             */
            return (reg_val >> 4) | (reg_val << 4);

        default:
            return reg_val; /* swap isn't necessary */
    }
}

/**
 * @brief 规避特定命令：必要时把待发送的寄存器值按位取反
 *
 * @details 若 reg_val 为 0xe9、0xee、0xf2、0xff 之一（与 FSP 的部分命令字冲突），
 *          返回 ~reg_val；否则原样返回。调用方会改为发送取反值并加上专用前缀。
 *
 * @param[in] reg_val 待检查的字节
 *
 * @return 需要取反时返回其按位取反值，否则返回原值
 */
static unsigned char fsp_test_invert_cmd(unsigned char reg_val)
{
    switch (reg_val) {
        case 0xe9:
        case 0xee:
        case 0xf2:
        case 0xff:
            /*
             * The requested value being sent to FSP matched to certain
             * commands, inverse the given value such that the hardware
             * wouldn't get confused.
             */
            return ~reg_val;

        default:
            return reg_val; /* inversion isn't necessary */
    }
}

/**
 * @brief 读取 FSP 的一个寄存器
 *
 * @details 先把设备置为非活动态并进入命令序列，依次发送 0xf3、0x66、0x88、
 *          0xf3 作为读寄存器前缀；随后视 reg_addr 的取值选择地址编码方式：
 *          需取反时发 0x68、需交换半字节时发 0xcc、否则发 0x66，再发送编码后的
 *          地址并用 GETINFO 取回 3 字节响应，其中第 3 字节即寄存器值。结束时统一
 *          退出命令序列并重新激活设备。首、末两个 0xf3 的发送失败会直接判为
 *          失败，中间几个字节的发送结果不检查。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] reg_addr 寄存器地址
 * @param[out] reg_val 接收读到的寄存器值
 *
 * @return 0 成功，-1 表示进入命令序列失败或 GETINFO 失败
 *
 * @note 失败路径上仍会把未赋值的 *reg_val 交给 psmouse_dbg 打印。属代码现状，
 *       本批仅登记不改。
 */

static int fsp_reg_read(struct psmouse *psmouse, int reg_addr, int *reg_val)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[3];
    unsigned char  addr;
    int            rc = -1;

    /*
     * We need to shut off the device and switch it into command
     * mode so we don't confuse our protocol handler. We don't need
     * to do that for writes because sysfs set helper does this for
     * us.
     */
    psmouse_deactivate(psmouse);

    ps2_begin_command(ps2dev);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    /* should return 0xfe(request for resending) */
    ps2_sendbyte(ps2dev, 0x66, FSP_CMD_TIMEOUT2);
    /* should return 0xfc(failed) */
    ps2_sendbyte(ps2dev, 0x88, FSP_CMD_TIMEOUT2);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    if ((addr = fsp_test_invert_cmd(reg_addr)) != reg_addr) {
        ps2_sendbyte(ps2dev, 0x68, FSP_CMD_TIMEOUT2);
    } else if ((addr = fsp_test_swap_cmd(reg_addr)) != reg_addr) {
        /* swapping is required */
        ps2_sendbyte(ps2dev, 0xcc, FSP_CMD_TIMEOUT2);
        /* expect 0xfe */
    } else {
        /* swapping isn't necessary */
        ps2_sendbyte(ps2dev, 0x66, FSP_CMD_TIMEOUT2);
        /* expect 0xfe */
    }

    /* should return 0xfc(failed) */
    ps2_sendbyte(ps2dev, addr, FSP_CMD_TIMEOUT);

    if (__ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO) < 0) {
        goto out;
    }

    *reg_val = param[2];
    rc       = 0;

out:
    ps2_end_command(ps2dev);
    psmouse_activate(psmouse);
    psmouse_dbg(psmouse, "READ REG: 0x%02x is 0x%02x (rc = %d)\n", reg_addr, *reg_val, rc);
    return rc;
}

/**
 * @brief 写入 FSP 的一个寄存器
 *
 * @details 进入命令序列后先发 0xf3，再按 reg_addr 选择地址编码前缀（需取反发
 *          0x74、需交换发 0x77、否则发 0x55）并发送编码后的地址；接着再发
 *          0xf3，按 reg_val 选择数值编码前缀（需取反发 0x47、需交换发 0x44、
 *          否则发 0x33）并发送编码后的值。首、末两个 0xf3 的失败会返回 -1，
 *          中间字节的发送结果不检查；全部发送完成即认为成功。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] reg_addr 寄存器地址
 * @param[in] reg_val 待写入的值
 *
 * @return 0 成功，-1 表示命令序列起始或中间 0xf3 发送失败
 */

static int fsp_reg_write(struct psmouse *psmouse, int reg_addr, int reg_val)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  v;
    int            rc = -1;

    ps2_begin_command(ps2dev);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    if ((v = fsp_test_invert_cmd(reg_addr)) != reg_addr) {
        /* inversion is required */
        ps2_sendbyte(ps2dev, 0x74, FSP_CMD_TIMEOUT2);
    } else {
        if ((v = fsp_test_swap_cmd(reg_addr)) != reg_addr) {
            /* swapping is required */
            ps2_sendbyte(ps2dev, 0x77, FSP_CMD_TIMEOUT2);
        } else {
            /* swapping isn't necessary */
            ps2_sendbyte(ps2dev, 0x55, FSP_CMD_TIMEOUT2);
        }
    }

    /* write the register address in correct order */
    ps2_sendbyte(ps2dev, v, FSP_CMD_TIMEOUT2);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    if ((v = fsp_test_invert_cmd(reg_val)) != reg_val) {
        /* inversion is required */
        ps2_sendbyte(ps2dev, 0x47, FSP_CMD_TIMEOUT2);
    } else if ((v = fsp_test_swap_cmd(reg_val)) != reg_val) {
        /* swapping is required */
        ps2_sendbyte(ps2dev, 0x44, FSP_CMD_TIMEOUT2);
    } else {
        /* swapping isn't necessary */
        ps2_sendbyte(ps2dev, 0x33, FSP_CMD_TIMEOUT2);
    }

    /* write the register value in correct order */
    ps2_sendbyte(ps2dev, v, FSP_CMD_TIMEOUT2);
    rc = 0;

out:
    ps2_end_command(ps2dev);
    psmouse_dbg(psmouse, "WRITE REG: 0x%02x to 0x%02x (rc = %d)\n", reg_addr, reg_val, rc);
    return rc;
}

/**
 * @brief 打开或关闭 FSP 的寄存器写时钟门控
 *
 * @details 先读 SYSCTL1 寄存器，按 enable 置位或清除 FSP_BIT_EN_REG_CLK；只有
 *          新值与读回值不同才真正写回，以减少不必要的硬件访问。读或写失败均
 *          返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] enable true 表示允许写寄存器，false 表示关闭门控
 *
 * @return 0 成功（含无需写入的情况），-1 读写寄存器失败
 */
static int fsp_reg_write_enable(struct psmouse *psmouse, bool enable)
{
    int v, nv;

    if (fsp_reg_read(psmouse, FSP_REG_SYSCTL1, &v) == -1) {
        return -1;
    }

    if (enable) {
        nv = v | FSP_BIT_EN_REG_CLK;
    } else {
        nv = v & ~FSP_BIT_EN_REG_CLK;
    }

    /* only write if necessary */
    if (nv != v) {
        if (fsp_reg_write(psmouse, FSP_REG_SYSCTL1, nv) == -1) {
            return -1;
        }
    }

    return 0;
}

#if 0
/**
 * @brief 读取 FSP 当前页寄存器的值（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 把设备置为非活动态后进入命令序列，依次发送 0xf3、0x66、0x88、
 *          0xf3、0x83、0x88，再用 GETINFO 读回 3 字节响应，取第 3 字节作为页
 *          寄存器值。结束时统一退出命令序列并重新激活设备。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] reg_val 接收页寄存器值
 *
 * @return 0 成功，-1 表示命令发送或读取失败
 */

static int fsp_page_reg_read(struct psmouse *psmouse, int *reg_val)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char param[3];
    int rc = -1;

    psmouse_deactivate(psmouse);

    ps2_begin_command(ps2dev);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0)
        goto out;

    ps2_sendbyte(ps2dev, 0x66, FSP_CMD_TIMEOUT2);
    ps2_sendbyte(ps2dev, 0x88, FSP_CMD_TIMEOUT2);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0)
        goto out;

    ps2_sendbyte(ps2dev, 0x83, FSP_CMD_TIMEOUT2);
    ps2_sendbyte(ps2dev, 0x88, FSP_CMD_TIMEOUT2);

    /* get the returned result */
    if (__ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO))
        goto out;

    *reg_val = param[2];
    rc = 0;

out:
    ps2_end_command(ps2dev);
    psmouse_activate(psmouse);
    psmouse_dbg(psmouse,
                "READ PAGE REG: 0x%02x (rc = %d)\n",
                *reg_val, rc);
    return rc;
}
#endif

/**
 * @brief 写入 FSP 的页寄存器（用于切换后续寄存器读写的页）
 *
 * @details 进入命令序列后发送 0xf3、0x38、0x88、0xf3，再按 reg_val 选择数值
 *          编码前缀（需取反发 0x47、需交换发 0x44、否则发 0x33）并发送编码后
 *          的值；首末两个 0xf3 发送失败返回 -1，其余发送结果不检查，发送完成即
 *          认为成功。结束时退出命令序列。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] reg_val 待写入的页寄存器值
 *
 * @return 0 成功，-1 表示 0xf3 发送失败
 */

static int fsp_page_reg_write(struct psmouse *psmouse, int reg_val)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  v;
    int            rc = -1;

    ps2_begin_command(ps2dev);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    ps2_sendbyte(ps2dev, 0x38, FSP_CMD_TIMEOUT2);
    ps2_sendbyte(ps2dev, 0x88, FSP_CMD_TIMEOUT2);

    if (ps2_sendbyte(ps2dev, 0xf3, FSP_CMD_TIMEOUT) < 0) {
        goto out;
    }

    if ((v = fsp_test_invert_cmd(reg_val)) != reg_val) {
        ps2_sendbyte(ps2dev, 0x47, FSP_CMD_TIMEOUT2);
    } else if ((v = fsp_test_swap_cmd(reg_val)) != reg_val) {
        /* swapping is required */
        ps2_sendbyte(ps2dev, 0x44, FSP_CMD_TIMEOUT2);
    } else {
        /* swapping isn't necessary */
        ps2_sendbyte(ps2dev, 0x33, FSP_CMD_TIMEOUT2);
    }

    ps2_sendbyte(ps2dev, v, FSP_CMD_TIMEOUT2);
    rc = 0;

out:
    ps2_end_command(ps2dev);
    psmouse_dbg(psmouse, "WRITE PAGE REG: to 0x%02x (rc = %d)\n", reg_val, rc);
    return rc;
}

/**
 * @brief 读取 FSP 的硬件版本寄存器
 *
 * @details 调用 fsp_reg_read 读 FSP_REG_VERSION，失败时统一返回 -EIO。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] version 接收版本字节
 *
 * @return 0 成功，-EIO 读取失败
 */

static int fsp_get_version(struct psmouse *psmouse, int *version)
{
    if (fsp_reg_read(psmouse, FSP_REG_VERSION, version)) {
        return -EIO;
    }

    return 0;
}

/**
 * @brief 读取 FSP 的硬件修订寄存器
 *
 * @details 调用 fsp_reg_read 读 FSP_REG_REVISION，失败时统一返回 -EIO。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] rev 接收修订号
 *
 * @return 0 成功，-EIO 读取失败
 */

static int fsp_get_revision(struct psmouse *psmouse, int *rev)
{
    if (fsp_reg_read(psmouse, FSP_REG_REVISION, rev)) {
        return -EIO;
    }

    return 0;
}

/**
 * @brief 读取 FSP 的出厂序列号（仅 Cx 及以后硬件提供）
 *
 * @details 先把页寄存器切到 FSP_PAGE_0B，再依次读取 SN0、SN1、SN2 三个字节，
 *          拼成 (v0 << 16) | (v1 << 8) | v2 写入 sn；无论成功与否，退出前都会
 *          把页寄存器恢复为 FSP_PAGE_DEFAULT。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] sn 接收 24 位序列号
 *
 * @return 0 成功，-EIO 表示切页或任一字节读取失败
 */

static int fsp_get_sn(struct psmouse *psmouse, int *sn)
{
    int v0, v1, v2;
    int rc = -EIO;

    /* production number since Cx is available at: 0x0b40 ~ 0x0b42 */
    if (fsp_page_reg_write(psmouse, FSP_PAGE_0B)) {
        goto out;
    }

    if (fsp_reg_read(psmouse, FSP_REG_SN0, &v0)) {
        goto out;
    }

    if (fsp_reg_read(psmouse, FSP_REG_SN1, &v1)) {
        goto out;
    }

    if (fsp_reg_read(psmouse, FSP_REG_SN2, &v2)) {
        goto out;
    }

    *sn = (v0 << 16) | (v1 << 8) | v2;
    rc  = 0;
out:
    fsp_page_reg_write(psmouse, FSP_PAGE_DEFAULT);
    return rc;
}

/**
 * @brief 由 TMOD 状态寄存器推断触摸板支持的按键组合
 *
 * @details 读取 FSP_REG_TMOD_STATUS，取其 bit5:4 作为索引（0～3）查静态表：
 *          0x16 表示左中右加前进/后退及上下滚动，0x06 表示左中右加上下左右
 *          滚动，0x04 表示左中右加上下滚动，0x02 表示仅左中右。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] btn 接收查表得到的能力编码
 *
 * @return 0 成功，-EIO 读取失败
 */

static int fsp_get_buttons(struct psmouse *psmouse, int *btn)
{
    static const int buttons[] = {
        0x16, /* Left/Middle/Right/Forward/Backward & Scroll Up/Down */
        0x06, /* Left/Middle/Right & Scroll Up/Down/Right/Left */
        0x04, /* Left/Middle/Right & Scroll Up/Down */
        0x02, /* Left/Middle/Right */
    };
    int val;

    if (fsp_reg_read(psmouse, FSP_REG_TMOD_STATUS, &val) == -1) {
        return -EIO;
    }

    *btn = buttons[(val & 0x30) >> 4];
    return 0;
}

/**
 * @brief 打开或关闭 FSP 的 on-pad 命令标签（OPC tag）输出
 *
 * @details 先读 FSP_REG_OPC_QDOWN，按 enable 置位或清除 FSP_BIT_EN_OPC_TAG；
 *          仅当值发生变化时才在临时打开寄存器写时钟门控后写回，随后立即关闭
 *          门控。写回失败时打印错误并统一返回 -EIO。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] enable true 表示启用 OPC 标签
 *
 * @return 0 成功，-EIO 表示读取或写入失败
 */
static int fsp_opc_tag_enable(struct psmouse *psmouse, bool enable)
{
    int v, nv;
    int res = 0;

    if (fsp_reg_read(psmouse, FSP_REG_OPC_QDOWN, &v) == -1) {
        psmouse_err(psmouse, "Unable get OPC state.\n");
        return -EIO;
    }

    if (enable) {
        nv = v | FSP_BIT_EN_OPC_TAG;
    } else {
        nv = v & ~FSP_BIT_EN_OPC_TAG;
    }

    /* only write if necessary */
    if (nv != v) {
        fsp_reg_write_enable(psmouse, true);
        res = fsp_reg_write(psmouse, FSP_REG_OPC_QDOWN, nv);
        fsp_reg_write_enable(psmouse, false);
    }

    if (res != 0) {
        psmouse_err(psmouse, "Unable to enable OPC tag.\n");
        res = -EIO;
    }

    return res;
}

/**
 * @brief 打开或关闭触摸板上的纵向滚动区
 *
 * @details 读取 ONPAD_CTL 后先把 enable 记入 pad->vscroll；启用时置位
 *          FSP_BIT_FIX_VSCR 与 FSP_BIT_ONPAD_ENABLE，禁用时只清除
 *          FSP_BIT_FIX_VSCR（ONPAD_ENABLE 保持不变），然后写回寄存器。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] enable 是否启用纵向滚动
 *
 * @return 0 成功，-EIO 读写失败
 */

static int fsp_onpad_vscr(struct psmouse *psmouse, bool enable)
{
    struct fsp_data *pad = psmouse->private;
    int              val;

    if (fsp_reg_read(psmouse, FSP_REG_ONPAD_CTL, &val)) {
        return -EIO;
    }

    pad->vscroll = enable;

    if (enable) {
        val |= (FSP_BIT_FIX_VSCR | FSP_BIT_ONPAD_ENABLE);
    } else {
        val &= ~FSP_BIT_FIX_VSCR;
    }

    if (fsp_reg_write(psmouse, FSP_REG_ONPAD_CTL, val)) {
        return -EIO;
    }

    return 0;
}

/**
 * @brief 打开或关闭触摸板上的横向滚动区
 *
 * @details 读取 ONPAD_CTL 与 SYSCTL5 后把 enable 记入 pad->hscroll。启用时置位
 *          FSP_BIT_FIX_HSCR 与 FSP_BIT_ONPAD_ENABLE，并在 SYSCTL5 中置位
 *          FSP_BIT_EN_MSID6；禁用时清除 FSP_BIT_FIX_HSCR，并清掉
 *          FSP_BIT_EN_MSID6、MSID7、MSID8。随后先写 ONPAD_CTL、再写 SYSCTL5，
 *          以重新配置水平滚动包输出。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] enable 是否启用横向滚动
 *
 * @return 0 成功，-EIO 读写失败
 */

static int fsp_onpad_hscr(struct psmouse *psmouse, bool enable)
{
    struct fsp_data *pad = psmouse->private;
    int              val, v2;

    if (fsp_reg_read(psmouse, FSP_REG_ONPAD_CTL, &val)) {
        return -EIO;
    }

    if (fsp_reg_read(psmouse, FSP_REG_SYSCTL5, &v2)) {
        return -EIO;
    }

    pad->hscroll = enable;

    if (enable) {
        val |= (FSP_BIT_FIX_HSCR | FSP_BIT_ONPAD_ENABLE);
        v2 |= FSP_BIT_EN_MSID6;
    } else {
        val &= ~FSP_BIT_FIX_HSCR;
        v2 &= ~(FSP_BIT_EN_MSID6 | FSP_BIT_EN_MSID7 | FSP_BIT_EN_MSID8);
    }

    if (fsp_reg_write(psmouse, FSP_REG_ONPAD_CTL, val)) {
        return -EIO;
    }

    /* reconfigure horizontal scrolling packet output */
    if (fsp_reg_write(psmouse, FSP_REG_SYSCTL5, v2)) {
        return -EIO;
    }

    return 0;
}

#if 0
/**
 * @brief 通过 sysfs 写入任意寄存器的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 文本格式为 "寄存器 值"（均为十六进制）：先用 simple_strtoul 解析
 *          寄存器号，要求后随空格且不超过 0xff；再解析空格后的值，同样要求不
 *          超过 0xff。随后临时打开寄存器写门控、调用 fsp_reg_write 写寄存器，
 *          再关闭门控。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 形如 "ab cd" 的十六进制文本
 * @param[in] count buf 的有效长度
 *
 * @return 参数非法时返回 -EINVAL，解析失败返回对应错误码；正常路径恒返回 count
 *
 * @note 写入结果已算入 retval，但函数最终仍无条件返回 count，未把写失败
 *       （-EIO）反馈给调用者。属代码现状，本批仅登记不改。
 */
static ssize_t fsp_attr_set_setreg(struct psmouse *psmouse, void *data,
                                   const char *buf, size_t count)
{
    int reg, val;
    char *rest;
    ssize_t retval;

    reg = simple_strtoul(buf, &rest, 16);

    if (rest == buf || *rest != ' ' || reg > 0xff)
        return -EINVAL;

    retval = kstrtoint(rest + 1, 16, &val);

    if (retval)
        return retval;

    if (val > 0xff)
        return -EINVAL;

    if (fsp_reg_write_enable(psmouse, true))
        return -EIO;

    retval = fsp_reg_write(psmouse, reg, val) < 0 ? -EIO : count;

    fsp_reg_write_enable(psmouse, false);

    return count;
}

PSMOUSE_DEFINE_WO_ATTR(setreg, S_IWUSR, NULL, fsp_attr_set_setreg);

/**
 * @brief 显示最近一次寄存器读取结果的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 把 pad->last_reg 与 pad->last_val 以 "%02x%02x\n" 的十六进制格式
 *          写入 buf，两者由 fsp_attr_set_getreg 在读取成功后更新。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t fsp_attr_show_getreg(struct psmouse *psmouse,
                                    void *data, char *buf)
{
    struct fsp_data *pad = psmouse->private;

    return sprintf(buf, "%02x%02x\n", pad->last_reg, pad->last_val);
}

/**
 * @brief 触发一次寄存器读取的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 以十六进制解析寄存器号，大于 0xff 返回 -EINVAL；随后调用 fsp_reg_read
 *          读取该寄存器，失败返回 -EIO；成功时把寄存器号与读到的值记入
 *          pad->last_reg 与 pad->last_val，供 fsp_attr_show_getreg 展示。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 十六进制寄存器号文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count；参数非法返回 -EINVAL；读取失败返回 -EIO
 */
static ssize_t fsp_attr_set_getreg(struct psmouse *psmouse, void *data,
                                   const char *buf, size_t count)
{
    struct fsp_data *pad = psmouse->private;
    int reg, val, err;

    err = kstrtoint(buf, 16, &reg);

    if (err)
        return err;

    if (reg > 0xff)
        return -EINVAL;

    if (fsp_reg_read(psmouse, reg, &val))
        return -EIO;

    pad->last_reg = reg;
    pad->last_val = val;

    return count;
}

PSMOUSE_DEFINE_ATTR(getreg, S_IWUSR | S_IRUGO, NULL,
                    fsp_attr_show_getreg, fsp_attr_set_getreg);

/**
 * @brief 显示页寄存器当前值的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 调用 fsp_page_reg_read 读取页寄存器，失败返回 -EIO；成功时以
 *          "%02x\n" 的十六进制格式写入 buf。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数，或 -EIO
 */

static ssize_t fsp_attr_show_pagereg(struct psmouse *psmouse,
                                     void *data, char *buf)
{
    int val = 0;

    if (fsp_page_reg_read(psmouse, &val))
        return -EIO;

    return sprintf(buf, "%02x\n", val);
}

/**
 * @brief 写入页寄存器的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 以十六进制解析输入，大于 0xff 返回 -EINVAL；随后调用
 *          fsp_page_reg_write 写页寄存器，失败返回 -EIO，成功返回 count。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 十六进制页寄存器值文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count；参数非法返回 -EINVAL；写入失败返回 -EIO
 */

static ssize_t fsp_attr_set_pagereg(struct psmouse *psmouse, void *data,
                                    const char *buf, size_t count)
{
    int val, err;

    err = kstrtoint(buf, 16, &val);

    if (err)
        return err;

    if (val > 0xff)
        return -EINVAL;

    if (fsp_page_reg_write(psmouse, val))
        return -EIO;

    return count;
}

PSMOUSE_DEFINE_ATTR(page, S_IWUSR | S_IRUGO, NULL,
                    fsp_attr_show_pagereg, fsp_attr_set_pagereg);

/**
 * @brief 显示纵向滚动开关状态的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 把 pad->vscroll 以十进制加换行写入 buf。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t fsp_attr_show_vscroll(struct psmouse *psmouse,
                                     void *data, char *buf)
{
    struct fsp_data *pad = psmouse->private;

    return sprintf(buf, "%d\n", pad->vscroll);
}

/**
 * @brief 设置纵向滚动开关的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 以十进制解析输入，大于 1 返回 -EINVAL；随后调用 fsp_onpad_vscr
 *          下发设置。硬件操作的返回值被忽略，函数恒返回 count。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 十进制 0/1 文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count；解析失败返回错误码；取值大于 1 返回 -EINVAL
 */

static ssize_t fsp_attr_set_vscroll(struct psmouse *psmouse, void *data,
                                    const char *buf, size_t count)
{
    uint32_t val;
    int err;

    err = kstrtouint(buf, 10, &val);

    if (err)
        return err;

    if (val > 1)
        return -EINVAL;

    fsp_onpad_vscr(psmouse, val);

    return count;
}

PSMOUSE_DEFINE_ATTR(vscroll, S_IWUSR | S_IRUGO, NULL,
                    fsp_attr_show_vscroll, fsp_attr_set_vscroll);

/**
 * @brief 显示横向滚动开关状态的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 把 pad->hscroll 以十进制加换行写入 buf。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t fsp_attr_show_hscroll(struct psmouse *psmouse,
                                     void *data, char *buf)
{
    struct fsp_data *pad = psmouse->private;

    return sprintf(buf, "%d\n", pad->hscroll);
}

/**
 * @brief 设置横向滚动开关的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 以十进制解析输入，大于 1 返回 -EINVAL；随后调用 fsp_onpad_hscr
 *          下发设置。硬件操作的返回值被忽略，函数恒返回 count。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 十进制 0/1 文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count；解析失败返回错误码；取值大于 1 返回 -EINVAL
 */

static ssize_t fsp_attr_set_hscroll(struct psmouse *psmouse, void *data,
                                    const char *buf, size_t count)
{
    uint32_t val;
    int err;

    err = kstrtouint(buf, 10, &val);

    if (err)
        return err;

    if (val > 1)
        return -EINVAL;

    fsp_onpad_hscr(psmouse, val);

    return count;
}

PSMOUSE_DEFINE_ATTR(hscroll, S_IWUSR | S_IRUGO, NULL,
                    fsp_attr_show_hscroll, fsp_attr_set_hscroll);

/**
 * @brief 显示驱动标志位的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 依据 pad->flags 是否置有 FSPDRV_FLAG_EN_OPC，输出 'C'（启用 on-pad
 *          点击）或 'c'（过滤 on-pad 点击），并附加换行。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t fsp_attr_show_flags(struct psmouse *psmouse,
                                   void *data, char *buf)
{
    struct fsp_data *pad = psmouse->private;

    return sprintf(buf, "%c\n",
                   pad->flags & FSPDRV_FLAG_EN_OPC ? 'C' : 'c');
}

/**
 * @brief 逐字符设置驱动标志位的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 遍历 buf 的每个字符：'C' 置位 FSPDRV_FLAG_EN_OPC，'c' 清除该标志，
 *          其他字符立即返回 -EINVAL（已处理的字符不会回滚）；全部合法时返回
 *          count。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 由 'C'/'c' 组成的文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count，遇到非法字符返回 -EINVAL
 */

static ssize_t fsp_attr_set_flags(struct psmouse *psmouse, void *data,
                                  const char *buf, size_t count)
{
    struct fsp_data *pad = psmouse->private;
    size_t i;

    for (i = 0; i < count; i++) {
        switch (buf[i]) {
        case 'C':
            pad->flags |= FSPDRV_FLAG_EN_OPC;
            break;

        case 'c':
            pad->flags &= ~FSPDRV_FLAG_EN_OPC;
            break;

        default:
            return -EINVAL;
        }
    }

    return count;
}

PSMOUSE_DEFINE_ATTR(flags, S_IWUSR | S_IRUGO, NULL,
                    fsp_attr_show_flags, fsp_attr_set_flags);

/**
 * @brief 显示驱动版本的回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 以 "Sentelic FSP kernel module %s\n" 的格式把 fsp_drv_ver 写入 buf。
 *
 * @param[in] psmouse 目标设备，本函数未使用
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t fsp_attr_show_ver(struct psmouse *psmouse,
                                 void *data, char *buf)
{
    return sprintf(buf, "Sentelic FSP kernel module %s\n", fsp_drv_ver);
}

PSMOUSE_DEFINE_RO_ATTR(ver, S_IRUGO, NULL, fsp_attr_show_ver);

static struct attribute *fsp_attributes[] = {
    &psmouse_attr_setreg.dattr.attr,
    &psmouse_attr_getreg.dattr.attr,
    &psmouse_attr_page.dattr.attr,
    &psmouse_attr_vscroll.dattr.attr,
    &psmouse_attr_hscroll.dattr.attr,
    &psmouse_attr_flags.dattr.attr,
    &psmouse_attr_ver.dattr.attr,
    NULL
};

static struct attribute_group fsp_attribute_group = {
    .attrs = fsp_attributes,
};
#endif

#ifdef FSP_DEBUG
/**
 * @brief 调试输出一个 FSP 数据包并统计每秒包数（仅在定义 FSP_DEBUG 时编译）
 *
 * @details 按 packet[0] 高 2 位的类型字段把包标记为 Absolute、Normal、Notify、
 *          Normal-OPC 或 UNKNOWN，绝对包还会用 GET_ABS_X/GET_ABS_Y 解出坐标。
 *          随后把累计包数加一，打印当前毫秒时间、类型、4 个字节与坐标；当距上次
 *          统计超过 1000 ms 时额外打印这段时间内的包数并清零计数。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] packet 已凑满的 4 字节数据包
 */

static void fsp_packet_debug(struct psmouse *psmouse, unsigned char packet[])
{
    static uint32_t ps2_packet_cnt;
    static uint32_t ps2_last_second;
    uint32_t        jiffies_msec;
    const char     *packet_type = "UNKNOWN";
    unsigned short  abs_x = 0, abs_y = 0;

    /* Interpret & dump the packet data. */
    switch (packet[0] >> FSP_PKT_TYPE_SHIFT) {
        case FSP_PKT_TYPE_ABS:
            packet_type = "Absolute";
            abs_x       = GET_ABS_X(packet);
            abs_y       = GET_ABS_Y(packet);
            break;

        case FSP_PKT_TYPE_NORMAL:
            packet_type = "Normal";
            break;

        case FSP_PKT_TYPE_NOTIFY:
            packet_type = "Notify";
            break;

        case FSP_PKT_TYPE_NORMAL_OPC:
            packet_type = "Normal-OPC";
            break;
        default:
            break;
    }

    ps2_packet_cnt++;
    jiffies_msec = jiffies_to_msecs(jiffies);
    psmouse_dbg(
        psmouse,
        "%08dms %s packets: %02x, %02x, %02x, %02x; "
        "abs_x: %d, abs_y: %d\n",
        jiffies_msec, packet_type, packet[0], packet[1], packet[2], packet[3], abs_x, abs_y);

    if (jiffies_msec - ps2_last_second > 1000) {
        psmouse_dbg(psmouse, "PS/2 packets/sec = %d\n", ps2_packet_cnt);
        ps2_packet_cnt  = 0;
        ps2_last_second = jiffies_msec;
    }
}
#else

/**
 * @brief 未启用报文调试输出时的空实现
 *
 * @param[in] psmouse PS/2 设备，未使用
 * @param[in] packet  原始报文，未使用
 */
static void fsp_packet_debug(struct psmouse *psmouse, unsigned char packet[]) {}
#endif

/**
 * @brief 选择 MT 槽并上报其触点的按下/抬起状态与坐标
 *
 * @details 先通过 input_mt_slot 切到指定槽，再以 MT_TOOL_FINGER 上报槽状态；
 *          active 为真时继续上报 ABS_MT_POSITION_X 与 ABS_MT_POSITION_Y，为假
 *          时只上报抬起。
 *
 * @param[in,out] dev 输入设备
 * @param[in] slot 槽序号
 * @param[in] active 触点是否处于按下状态
 * @param[in] x 触点横坐标（active 为假时忽略）
 * @param[in] y 触点纵坐标（active 为假时忽略）
 */

static void fsp_set_slot(input_device_t *dev, int slot, bool active, uint32_t x, uint32_t y)
{
    input_mt_slot(dev, slot);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, active);

    if (active) {
        input_report_abs(dev, ABS_MT_POSITION_X, x);
        input_report_abs(dev, ABS_MT_POSITION_Y, y);
    }
}

/**
 * @brief FSP 协议入口：凑满 4 字节后解析并上报输入事件
 *
 * @details pktcnt 小于 4 时返回 @c PSMOUSE_GOOD_DATA 继续等待。凑满后先做调试
 *          输出，再按 packet[0] 高 2 位的类型分发：
 *          - 绝对包：先对 (0x48|0x49, 0, 0) 的抬指噪声包清掉 packet[3] 低 4 位，
 *            避免光标跳到左上角；解出 abs_x/abs_y。若置有 MFMC 位则按两指处理：
 *            第二指包依据 last_mt_fgr 修补"第一指抬起但 MFMC 位未清"的固件缺陷
 *            （降级为单指并释放槽 0），第一指包则修补相反情形（释放槽 1），
 *            然后更新对应槽；否则按 SFAC 单指处理：清掉 on-pad 左键位（交给
 *            用户态）、重置 last_mt_fgr、仅在 x/y 均非零时认定有手指，并释放
 *            槽 1。随后按条件上报 ABS_X/ABS_Y、左右键、BTN_TOUCH 及单指/双指
 *            工具键。
 *          - NORMAL_OPC：未启用 OPC 标志时清掉左键位，然后落穿到普通包处理；
 *          - 普通包：若 packet[3] 非零，把其中的滚轮/水平滚动位翻译成
 *            button_status 并写回 packet[3] 作为相对位移输出，同时算出左右滚动
 *            标志；随后上报 REL_WHEEL、REL_HWHEEL、BTN_BACK/BTN_FORWARD、左中
 *            右键，并由字节 0 的符号位扩展出 REL_X、REL_Y 上报。
 *          最后 input_sync 并返回 @c PSMOUSE_FULL_PACKET。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return @c PSMOUSE_GOOD_DATA（未凑满）或 @c PSMOUSE_FULL_PACKET（已处理）
 */

static psmouse_ret_t fsp_process_byte(struct psmouse *psmouse)
{
    input_device_t  *dev           = psmouse->dev;
    struct fsp_data *ad            = psmouse->private;
    unsigned char   *packet        = psmouse->packet;
    unsigned char    button_status = 0, lscroll = 0, rscroll = 0;
    unsigned short   abs_x, abs_y, fgrs                      = 0;
    int              rel_x, rel_y;

    if (psmouse->pktcnt < 4) {
        return PSMOUSE_GOOD_DATA;
    }

    /*
     * Full packet accumulated, process it
     */

    fsp_packet_debug(psmouse, packet);

    switch (psmouse->packet[0] >> FSP_PKT_TYPE_SHIFT) {
        case FSP_PKT_TYPE_ABS:

            if ((packet[0] == 0x48 || packet[0] == 0x49) && packet[1] == 0 && packet[2] == 0) {
                /*
                 * Ignore coordinate noise when finger leaving the
                 * surface, otherwise cursor may jump to upper-left
                 * corner.
                 */
                packet[3] &= 0xf0;
            }

            abs_x = GET_ABS_X(packet);
            abs_y = GET_ABS_Y(packet);

            if (packet[0] & FSP_PB0_MFMC) {
                /*
                 * MFMC packet: assume that there are two fingers on
                 * pad
                 */
                fgrs = 2;

                /* MFMC packet */
                if (packet[0] & FSP_PB0_MFMC_FGR2) {
                    /* 2nd finger */
                    if (ad->last_mt_fgr == 2) {
                        /*
                         * workaround for buggy firmware
                         * which doesn't clear MFMC bit if
                         * the 1st finger is up
                         */
                        fgrs = 1;
                        fsp_set_slot(dev, 0, false, 0, 0);
                    }

                    ad->last_mt_fgr = 2;

                    fsp_set_slot(dev, 1, fgrs == 2, abs_x, abs_y);
                } else {
                    /* 1st finger */
                    if (ad->last_mt_fgr == 1) {
                        /*
                         * workaround for buggy firmware
                         * which doesn't clear MFMC bit if
                         * the 2nd finger is up
                         */
                        fgrs = 1;
                        fsp_set_slot(dev, 1, false, 0, 0);
                    }

                    ad->last_mt_fgr = 1;
                    fsp_set_slot(dev, 0, fgrs != 0, abs_x, abs_y);
                }
            } else {
                /* SFAC packet */
                if ((packet[0] & (FSP_PB0_LBTN | FSP_PB0_PHY_BTN)) == FSP_PB0_LBTN) {
                    /* On-pad click in SFAC mode should be handled
                     * by userspace.  On-pad clicks in MFMC mode
                     * are real clickpad clicks, and not ignored.
                     */
                    packet[0] &= ~FSP_PB0_LBTN;
                }

                /* no multi-finger information */
                ad->last_mt_fgr = 0;

                if (abs_x != 0 && abs_y != 0) {
                    fgrs = 1;
                }

                fsp_set_slot(dev, 0, fgrs > 0, abs_x, abs_y);
                fsp_set_slot(dev, 1, false, 0, 0);
            }

            if (fgrs == 1 || (fgrs == 2 && !(packet[0] & FSP_PB0_MFMC_FGR2))) {
                input_report_abs(dev, ABS_X, abs_x);
                input_report_abs(dev, ABS_Y, abs_y);
            }

            input_report_key(dev, BTN_LEFT, packet[0] & 0x01);
            input_report_key(dev, BTN_RIGHT, packet[0] & 0x02);
            input_report_key(dev, BTN_TOUCH, fgrs);
            input_report_key(dev, BTN_TOOL_FINGER, fgrs == 1);
            input_report_key(dev, BTN_TOOL_DOUBLETAP, fgrs == 2);
            break;

        case FSP_PKT_TYPE_NORMAL_OPC:

            /* on-pad click, filter it if necessary */
            if ((ad->flags & FSPDRV_FLAG_EN_OPC) != FSPDRV_FLAG_EN_OPC) {
                packet[0] &= ~FSP_PB0_LBTN;
            }

            /* fall through */

        case FSP_PKT_TYPE_NORMAL:

            /* normal packet */
            /* special packet data translation from on-pad packets */
            if (packet[3] != 0) {
                if (packet[3] & BIT(0)) {
                    button_status |= 0x01; /* wheel down */
                }

                if (packet[3] & BIT(1)) {
                    button_status |= 0x0f; /* wheel up */
                }

                if (packet[3] & BIT(2)) {
                    button_status |= BIT(4); /* horizontal left */
                }

                if (packet[3] & BIT(3)) {
                    button_status |= BIT(5); /* horizontal right */
                }

                /* push back to packet queue */
                if (button_status != 0) {
                    packet[3] = button_status;
                }

                rscroll = (packet[3] >> 4) & 1;
                lscroll = (packet[3] >> 5) & 1;
            }

            /*
             * Processing wheel up/down and extra button events
             */
            input_report_rel(dev, REL_WHEEL, (int)(packet[3] & 8) - (int)(packet[3] & 7));
            input_report_rel(dev, REL_HWHEEL, lscroll - rscroll);
            input_report_key(dev, BTN_BACK, lscroll);
            input_report_key(dev, BTN_FORWARD, rscroll);

            /*
             * Standard PS/2 Mouse
             */
            input_report_key(dev, BTN_LEFT, packet[0] & 1);
            input_report_key(dev, BTN_MIDDLE, (packet[0] >> 2) & 1);
            input_report_key(dev, BTN_RIGHT, (packet[0] >> 1) & 1);

            rel_x = packet[1] ? (int)packet[1] - (int)((packet[0] << 4) & 0x100) : 0;
            rel_y = packet[2] ? (int)((packet[0] << 3) & 0x100) - (int)packet[2] : 0;

            input_report_rel(dev, REL_X, rel_x);
            input_report_rel(dev, REL_Y, rel_y);
            break;
        default:
            break;
    }

    input_sync(dev);

    return PSMOUSE_FULL_PACKET;
}

/**
 * @brief 激活 FSP 的扩展协议模式
 *
 * @details 先按标准流程连续发送采样率 200、200、80 进入 Intellimouse 模式，再用
 *          GETID 确认返回 0x04（4 字节包格式），否则报错返回 -EIO。随后按硬件
 *          版本分两路：
 *          - C0 之前的旧硬件：读 SYSCTL5，调用 fsp_get_buttons 取按键能力，
 *            清掉 MSID7/MSID8/AUTO_MSID8 与 EN_PKT_G0 以确保不在绝对模式；若
 *            能力为 0x06（带水平滚动）则置 MSID6，写回 SYSCTL5；启用 OPC 标签
 *            （失败仅告警），打开 OPC 标志，并启用纵向与横向滚动区。
 *          - Cx/Dx 新硬件：写 SWC1，一次性使能单指/双指绝对坐标、抬指输出与
 *            绝对坐标转换位。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 0 成功，-EIO 表示模式切换或寄存器访问失败
 */

static int fsp_activate_protocol(struct psmouse *psmouse)
{
    struct fsp_data *pad    = psmouse->private;
    struct ps2dev   *ps2dev = &psmouse->ps2dev;
    unsigned char    param[2];
    int              val;

    /*
     * Standard procedure to enter FSP Intellimouse mode
     * (scrolling wheel, 4th and 5th buttons)
     */
    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 200;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);
    param[0] = 80;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE);

    ps2_command(ps2dev, param, PSMOUSE_CMD_GETID);

    if (param[0] != 0x04) {
        psmouse_err(psmouse, "Unable to enable 4 bytes packet format.\n");
        return -EIO;
    }

    if (pad->ver < FSP_VER_STL3888_C0) {
        /* Preparing relative coordinates output for older hardware */
        if (fsp_reg_read(psmouse, FSP_REG_SYSCTL5, &val)) {
            psmouse_err(psmouse, "Unable to read SYSCTL5 register.\n");
            return -EIO;
        }

#if 0

        if (fsp_get_buttons(psmouse, &pad->buttons)) {
#else

        if (fsp_get_buttons(psmouse, (int *)&pad->buttons)) {
#endif
            psmouse_err(psmouse, "Unable to retrieve number of buttons.\n");
            return -EIO;
        }

        val &= ~(FSP_BIT_EN_MSID7 | FSP_BIT_EN_MSID8 | FSP_BIT_EN_AUTO_MSID8);
        /* Ensure we are not in absolute mode */
        val &= ~FSP_BIT_EN_PKT_G0;

        if (pad->buttons == 0x06) {
            /* Left/Middle/Right & Scroll Up/Down/Right/Left */
            val |= FSP_BIT_EN_MSID6;
        }

        if (fsp_reg_write(psmouse, FSP_REG_SYSCTL5, val)) {
            psmouse_err(psmouse, "Unable to set up required mode bits.\n");
            return -EIO;
        }

        /*
         * Enable OPC tags such that driver can tell the difference
         * between on-pad and real button click
         */
        if (fsp_opc_tag_enable(psmouse, true)) {
            psmouse_warn(psmouse, "Failed to enable OPC tag mode.\n");
        }

        /* enable on-pad click by default */
        pad->flags |= FSPDRV_FLAG_EN_OPC;

        /* Enable on-pad vertical and horizontal scrolling */
        fsp_onpad_vscr(psmouse, true);
        fsp_onpad_hscr(psmouse, true);
    }

    else {
        /* Enable absolute coordinates output for Cx/Dx hardware */
        if (fsp_reg_write(
                psmouse, FSP_REG_SWC1, FSP_BIT_SWC1_EN_ABS_1F | FSP_BIT_SWC1_EN_ABS_2F | FSP_BIT_SWC1_EN_FUP_OUT | FSP_BIT_SWC1_EN_ABS_CON)) {
            psmouse_err(psmouse, "Unable to enable absolute coordinates output.\n");
            return -EIO;
        }
    }

    return 0;
}

/**
 * @brief 按硬件版本登记输入设备的按键与坐标轴能力
 *
 * @details C0 之前的旧硬件走相对模式：登记 BTN_MIDDLE、BTN_BACK、BTN_FORWARD
 *          与 REL_WHEEL、REL_HWHEEL。Cx/Dx 新硬件走绝对模式：置 EV_ABS、清
 *          EV_REL，登记 BTN_TOUCH、BTN_TOOL_FINGER、BTN_TOOL_DOUBLETAP 与
 *          INPUT_PROPERTIES_SEMI_MT，以 967×711（扫描线数乘 64 再减 57）作为
 *          ABS_X/ABS_Y 与 MT 位置轴量程，并初始化 2 个 MT 槽。
 *
 * @param[in,out] psmouse psmouse 设备
 *
 * @return 恒返回 0
 */

static int fsp_set_input_params(struct psmouse *psmouse)
{
    input_device_t  *dev = psmouse->dev;
    struct fsp_data *pad = psmouse->private;

    if (pad->ver < FSP_VER_STL3888_C0) {
        __set_bit(BTN_MIDDLE, dev->keybit);
        __set_bit(BTN_BACK, dev->keybit);
        __set_bit(BTN_FORWARD, dev->keybit);
        __set_bit(REL_WHEEL, dev->relbit);
        __set_bit(REL_HWHEEL, dev->relbit);
    } else {
        /*
         * Hardware prior to Cx performs much better in relative mode;
         * hence, only enable absolute coordinates output as well as
         * multi-touch output for the newer hardware.
         *
         * Maximum coordinates can be computed as:
         *
         *  number of scanlines * 64 - 57
         *
         * where number of X/Y scanline lines are 16/12.
         */
        int abs_x = 967, abs_y = 711;

        __set_bit(EV_ABS, dev->evbit);
        __clear_bit(EV_REL, dev->evbit);
        __set_bit(BTN_TOUCH, dev->keybit);
        __set_bit(BTN_TOOL_FINGER, dev->keybit);
        __set_bit(BTN_TOOL_DOUBLETAP, dev->keybit);
        __set_bit(INPUT_PROPERTIES_SEMI_MT, dev->propbit);

        input_set_abs_params(dev, ABS_X, 0, abs_x, 0, 0);
        input_set_abs_params(dev, ABS_Y, 0, abs_y, 0, 0);
        input_mt_init_slots(dev, 2, 0);
        input_set_abs_params(dev, ABS_MT_POSITION_X, 0, abs_x, 0, 0);
        input_set_abs_params(dev, ABS_MT_POSITION_Y, 0, abs_y, 0, 0);
    }

    return 0;
}

/**
 * @brief 读取设备 ID 寄存器判断是否为 Sentelic FSP
 *
 * @details 读 FSP_REG_DEVICE_ID，读取失败返回 -EIO；值不为 0x01 返回 -ENODEV。
 *          判定成功且 set_properties 为真时登记厂商 "Sentelic" 与名称
 *          "FingerSensingPad"。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] set_properties 是否把厂商与名称写入 psmouse
 *
 * @return 0 表示是 FSP，-ENODEV 表示 ID 不匹配，-EIO 表示读取失败
 */

int fsp_detect(struct psmouse *psmouse, bool set_properties)
{
    int id;

    if (fsp_reg_read(psmouse, FSP_REG_DEVICE_ID, &id)) {
        return -EIO;
    }

    if (id != 0x01) {
        return -ENODEV;
    }

    if (set_properties) {
        psmouse->vendor = "Sentelic";
        psmouse->name   = "FingerSensingPad";
    }

    return 0;
}

/**
 * @brief 关闭 FSP 的 OPC 标签与纵向、横向滚动区，恢复默认状态
 *
 * @details 依次调用 fsp_opc_tag_enable(false)、fsp_onpad_vscr(false)、
 *          fsp_onpad_hscr(false)，各步骤的返回值均忽略。该函数同时作为
 *          psmouse 的 cleanup 回调与断开流程的一部分。
 *
 * @param[in] psmouse psmouse 设备
 */

static void fsp_reset(struct psmouse *psmouse)
{
    fsp_opc_tag_enable(psmouse, false);
    fsp_onpad_vscr(psmouse, false);
    fsp_onpad_hscr(psmouse, false);
}

/**
 * @brief FSP 断开回调：恢复设备默认状态并释放私有数据
 *
 * @details 移除 sysfs 属性组的动作被 \#if 0 屏蔽；实际先调用 fsp_reset 关闭
 *          OPC 标签与滚动区，再释放 psmouse->private。与部分其他协议不同，这里
 *          没有把 private 指针置空。
 *
 * @param[in,out] psmouse psmouse 设备
 */

static void fsp_disconnect(struct psmouse *psmouse)
{
#if 0
    sysfs_remove_group(&psmouse->ps2dev.serio->dev.kobj,
                       &fsp_attribute_group);
#endif

    fsp_reset(psmouse);
    kfree(psmouse->private);
}

/**
 * @brief FSP 重连回调：重新探测并激活扩展协议
 *
 * @details 依次执行 fsp_detect（不登记属性）、fsp_get_version 与
 *          fsp_activate_protocol；探测或读版本失败返回 -ENODEV，激活失败返回
 *          -EIO，全部成功返回 0。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 0 成功，-ENODEV 表示设备不再匹配，-EIO 表示激活失败
 */

static int fsp_reconnect(struct psmouse *psmouse)
{
    int version;

    if (fsp_detect(psmouse, 0)) {
        return -ENODEV;
    }

    if (fsp_get_version(psmouse, &version)) {
        return -ENODEV;
    }

    if (fsp_activate_protocol(psmouse)) {
        return -EIO;
    }

    return 0;
}

/**
 * @brief 初始化 Sentelic FSP 触摸板并登记协议回调
 *
 * @details 先读硬件版本与修订号，任一失败返回 -ENODEV；版本不低于 C0 时尝试
 *          读取序列号（失败不致命，sn 保持 0）。打印硬件版本、修订号、序列号与
 *          驱动版本后，分配并清零 fsp_data 挂到 psmouse->private（失败返回
 *          -ENOMEM），记录版本与修订号，设置协议处理函数 fsp_process_byte、
 *          disconnect/reconnect/cleanup 回调与 4 字节包长。接着激活扩展协议、
 *          登记输入设备参数，创建 sysfs 属性组（实际被 \#if 0 禁用，error 恒为
 *          0）；任一步失败都跳到 err_out 释放私有数据、把 private 置空并返回
 *          该错误码。
 *
 * @param[in,out] psmouse psmouse 设备
 *
 * @return 0 成功；-ENODEV 读版本失败；-ENOMEM 内存不足；其余为激活协议或参数
 *         登记返回的错误码
 */

int fsp_init(struct psmouse *psmouse)
{
    struct fsp_data *private;
    int ver, rev, sn = 0;
    int error;

    if (fsp_get_version(psmouse, &ver) || fsp_get_revision(psmouse, &rev)) {
        return -ENODEV;
    }

    if (ver >= FSP_VER_STL3888_C0) {
        /* firmware information is only available since C0 */
        fsp_get_sn(psmouse, &sn);
    }

    psmouse_info(psmouse, "Finger Sensing Pad, hw: %d.%d.%d, sn: %x, sw: %s\n", ver >> 4, ver & 0x0F, rev, sn, fsp_drv_ver);

    psmouse->private = private = kzalloc(sizeof(struct fsp_data), GFP_KERNEL);

    if (!private) {
        return -ENOMEM;
    }

    private->ver              = ver;
    private->rev              = rev;

    psmouse->protocol_handler = fsp_process_byte;
    psmouse->disconnect       = fsp_disconnect;
    psmouse->reconnect        = fsp_reconnect;
    psmouse->cleanup          = fsp_reset;
    psmouse->pktsize          = 4;

    error                     = fsp_activate_protocol(psmouse);

    if (error) {
        goto err_out;
    }

    /* Set up various supported input event bits */
    error = fsp_set_input_params(psmouse);

    if (error) {
        goto err_out;
    }

#if 0
    error = sysfs_create_group(&psmouse->ps2dev.serio->dev.kobj,
                               &fsp_attribute_group);
#else
    error = 0;
#/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









endif

    if (error) {
        psmouse_err(psmouse, "Failed to create sysfs attributes (%d)", error);
        goto err_out;
    }

    return 0;

err_out:
    kfree(psmouse->private);
    psmouse->private = NULL;
    return error;
}
