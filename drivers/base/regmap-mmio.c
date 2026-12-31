/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file regmap-mmio.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 寄存器映射（regmap）框架的 MMIO 后端实现。
 *
 * The source has been largely adapted from Linux
 * drivers/base/regmap.c
 *
 * Register map access API - MMIO support
 *
 * Copyright (c) 2012, NVIDIA CORPORATION.  All rights reserved.
 *
 * The original code is licensed under the GPL.
 */

#include <drv/clk.h>
#include <drv/regmap.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include "regmap_internal.h"

struct regmap_mmio_context {
    void       *regs;
    unsigned    val_bytes;
    struct clk *clk;

    void (*reg_write)(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val);
    uint32_t (*reg_read)(struct regmap_mmio_context *ctx, uint32_t reg);
};

/**
 * @brief 校验寄存器地址位宽是否受 MMIO 后端支持
 *
 * @details 允许 8、16、32 位，CONFIG_64BIT 下额外允许 64 位。
 *
 * @param[in] reg_bits 寄存器地址位宽
 *
 * @return 0 表示支持；其他位宽返回 VMM_ERR_INVALID
 */

static int regmap_mmio_regbits_check(size_t reg_bits)
{
    switch (reg_bits) {
        case 8:
        case 16:
        case 32:
#ifdef CONFIG_64BIT
        case 64:
#endif
            return 0;

        default:
            return VMM_ERR_INVALID;
    }
}

/**
 * @brief 计算给定数据位宽下允许的最小寄存器步长
 *
 * @details 8 位数据时返回 0（核心层把 0 视为 1），16/32 位分别返回
 *          2/4，CONFIG_64BIT 下 64 位返回 8。
 *
 * @param[in] val_bits 寄存器数据位宽
 *
 * @return 最小步长（字节）；位宽不受支持时返回 VMM_ERR_INVALID（负值）
 */

static int regmap_mmio_get_min_stride(size_t val_bits)
{
    int min_stride;

    switch (val_bits) {
        case 8:
            /* The core treats 0 as 1 */
            min_stride = 0;
            return 0;

        case 16:
            min_stride = 2;
            break;

        case 32:
            min_stride = 4;
            break;
#ifdef CONFIG_64BIT

        case 64:
            min_stride = 8;
            break;
#endif

        default:
            return VMM_ERR_INVALID;
    }

    return min_stride;
}

/**
 * @brief 以 8 位宽度写 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write8(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_writeb(val, ctx->regs + reg);
}

/**
 * @brief 以小端 16 位宽度写 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write16le(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_writew(val, ctx->regs + reg);
}

/**
 * @brief 以大端 16 位宽度写 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write16be(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_out_be16(ctx->regs + reg, val);
}

/**
 * @brief 以小端 32 位宽度写 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write32le(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_writel(val, ctx->regs + reg);
}

/**
 * @brief 以大端 32 位宽度写 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write32be(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_out_be32(ctx->regs + reg, val);
}

#ifdef CONFIG_64BIT
/**
 * @brief 以小端 64 位宽度写 MMIO 寄存器（仅 CONFIG_64BIT）
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 */

static void regmap_mmio_write64le(struct regmap_mmio_context *ctx, uint32_t reg, uint32_t val)
{
    vmm_writeq(val, ctx->regs + reg);
}
#endif

/**
 * @brief regmap_bus 的写回调：必要时开时钟后执行一次 MMIO 写
 *
 * @details ctx->clk 有效时先 clock_enable，写完成后 clock_disable，
 *          从而在两次访问之间关闭设备时钟以省电。
 *
 * @param[in] context 指向 struct regmap_mmio_context
 * @param[in] reg 寄存器偏移
 * @param[in] val 待写入的值
 *
 * @return 0 表示成功；使能时钟失败时返回该错误码
 */

static int regmap_mmio_write(void *context, uint32_t reg, uint32_t val)
{
    struct regmap_mmio_context *ctx = context;
    int                         ret;

    if (!VMM_IS_ERR(ctx->clk)) {
        ret = clock_enable(ctx->clk);

        if (ret < 0) {
            return ret;
        }
    }

    ctx->reg_write(ctx, reg, val);

    if (!VMM_IS_ERR(ctx->clk)) {
        clock_disable(ctx->clk);
    }

    return 0;
}

/**
 * @brief 以 8 位宽度读 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read8(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_readb(ctx->regs + reg);
}

/**
 * @brief 以小端 16 位宽度读 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read16le(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_readw(ctx->regs + reg);
}

/**
 * @brief 以大端 16 位宽度读 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read16be(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_in_be16(ctx->regs + reg);
}

/**
 * @brief 以小端 32 位宽度读 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read32le(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_readl(ctx->regs + reg);
}

/**
 * @brief 以大端 32 位宽度读 MMIO 寄存器
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read32be(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_in_be32(ctx->regs + reg);
}

#ifdef CONFIG_64BIT
/**
 * @brief 以小端 64 位宽度读 MMIO 寄存器（仅 CONFIG_64BIT）
 *
 * @param[in] ctx MMIO 上下文，提供寄存器基址
 * @param[in] reg 寄存器偏移
 *
 * @return 读到的值
 */

static uint32_t regmap_mmio_read64le(struct regmap_mmio_context *ctx, uint32_t reg)
{
    return vmm_readq(ctx->regs + reg);
}
#endif

/**
 * @brief regmap_bus 的读回调：必要时开时钟后执行一次 MMIO 读
 *
 * @details ctx->clk 有效时先 clock_enable，读取完成后 clock_disable。
 *
 * @param[in] context 指向 struct regmap_mmio_context
 * @param[in] reg 寄存器偏移
 * @param[out] val 读出的值
 *
 * @return 0 表示成功；使能时钟失败时返回该错误码
 */

static int regmap_mmio_read(void *context, uint32_t reg, uint32_t *val)
{
    struct regmap_mmio_context *ctx = context;
    int                         ret;

    if (!VMM_IS_ERR(ctx->clk)) {
        ret = clock_enable(ctx->clk);

        if (ret < 0) {
            return ret;
        }
    }

    *val = ctx->reg_read(ctx, reg);

    if (!VMM_IS_ERR(ctx->clk)) {
        clock_disable(ctx->clk);
    }

    return 0;
}

/**
 * @brief 释放 MMIO 上下文的回调
 *
 * @details 若持有有效时钟则先 clock_unprepare 再 clock_put，最后释放
 *          上下文内存。
 *
 * @param[in] context 指向 struct regmap_mmio_context
 */

static void regmap_mmio_free_context(void *context)
{
    struct regmap_mmio_context *ctx = context;

    if (!VMM_IS_ERR(ctx->clk)) {
        clock_unprepare(ctx->clk);
        clock_put(ctx->clk);
    }

    vmm_free(context);
}

static const struct regmap_bus regmap_mmio = {
    .fast_io                   = true,
    .reg_write                 = regmap_mmio_write,
    .reg_read                  = regmap_mmio_read,
    .free_context              = regmap_mmio_free_context,
    .val_format_endian_default = REGMAP_ENDIAN_LITTLE,
};

/**
 * @brief 根据配置生成 MMIO 上下文并选定读写函数
 *
 * @details 实现要点：
 *          1. 校验 reg_bits，pad_bits 必须为 0，val_bits 对应最小步长
 *             且 config->reg_stride 不得小于该步长；
 *          2. 分配上下文，记录基址与 val_bytes，clk 先置为 ERR_PTR(NODEV)；
 *          3. 按 regmap_get_val_endian 的结果与 CPU 字节序选择小端/大端
 *             的 8/16/32（64 位下还有 64）位读写函数；
 *          4. clock_id 非空时获取时钟并 clock_prepare。
 *          任一步失败都释放上下文并返回错误指针。
 *
 * @param[in] dev 使用该 regmap 的设备
 * @param[in] clock_id 访问寄存器时需使能的时钟名，可为 NULL
 * @param[in] regs 寄存器块基址（已映射的虚拟地址）
 * @param[in] config regmap 配置
 *
 * @return 成功返回上下文指针；失败返回经 VMM_ERR_RR_PTR 包装的错误码
 */

static struct regmap_mmio_context *regmap_mmio_gen_context(vmm_device_t *dev, const char *clock_id, void *regs, const struct regmap_config *config)
{
    struct regmap_mmio_context *ctx;
    int                         min_stride;
    int                         ret;

    ret = regmap_mmio_regbits_check(config->reg_bits);

    if (ret) {
        return VMM_ERR_RR_PTR(ret);
    }

    if (config->pad_bits) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    min_stride = regmap_mmio_get_min_stride(config->val_bits);

    if (min_stride < 0) {
        return VMM_ERR_RR_PTR(min_stride);
    }

    if (config->reg_stride < min_stride) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    ctx = vmm_zalloc(sizeof(*ctx));

    if (!ctx) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    ctx->regs      = regs;
    ctx->val_bytes = config->val_bits / 8;
    ctx->clk       = VMM_ERR_RR_PTR(VMM_ERR_NODEV);

    switch (regmap_get_val_endian(dev, &regmap_mmio, config)) {
        case REGMAP_ENDIAN_DEFAULT:
        case REGMAP_ENDIAN_LITTLE:
#ifdef CONFIG_CPU_LE
        case REGMAP_ENDIAN_NATIVE:
#endif
            switch (config->val_bits) {
                case 8:
                    ctx->reg_read  = regmap_mmio_read8;
                    ctx->reg_write = regmap_mmio_write8;
                    break;

                case 16:
                    ctx->reg_read  = regmap_mmio_read16le;
                    ctx->reg_write = regmap_mmio_write16le;
                    break;

                case 32:
                    ctx->reg_read  = regmap_mmio_read32le;
                    ctx->reg_write = regmap_mmio_write32le;
                    break;
#ifdef CONFIG_64BIT

                case 64:
                    ctx->reg_read  = regmap_mmio_read64le;
                    ctx->reg_write = regmap_mmio_write64le;
                    break;
#endif

                default:
                    ret = VMM_ERR_INVALID;
                    goto err_free;
            }

            break;

        case REGMAP_ENDIAN_BIG:
#ifdef CONFIG_CPU_BE
        case REGMAP_ENDIAN_NATIVE:
#endif
            switch (config->val_bits) {
                case 8:
                    ctx->reg_read  = regmap_mmio_read8;
                    ctx->reg_write = regmap_mmio_write8;
                    break;

                case 16:
                    ctx->reg_read  = regmap_mmio_read16be;
                    ctx->reg_write = regmap_mmio_write16be;
                    break;

                case 32:
                    ctx->reg_read  = regmap_mmio_read32be;
                    ctx->reg_write = regmap_mmio_write32be;
                    break;

                default:
                    ret = VMM_ERR_INVALID;
                    goto err_free;
            }

            break;

        default:
            ret = VMM_ERR_INVALID;
            goto err_free;
    }

    if (clock_id == NULL) {
        return ctx;
    }

    ctx->clk = clock_get(dev, clock_id);

    if (VMM_IS_ERR(ctx->clk)) {
        ret = VMM_PTR_ERR(ctx->clk);
        goto err_free;
    }

    ret = clock_prepare(ctx->clk);

    if (ret < 0) {
        clock_put(ctx->clk);
        goto err_free;
    }

    return ctx;

err_free:
    vmm_free(ctx);

    return VMM_ERR_RR_PTR(ret);
}

/**
 * @brief 创建一个带时钟管理的 MMIO 后端 regmap
 *
 * @details 先生成 MMIO 上下文，再以 regmap_mmio 作为 bus 调用
 *          __regmap_init 完成 regmap 的公共初始化。
 *
 * @param[in] dev 使用该 regmap 的设备
 * @param[in] clock_id 访问时需使能的时钟名，可为 NULL
 * @param[in] regs 寄存器块基址
 * @param[in] config regmap 配置
 *
 * @return 成功返回 regmap 指针；失败返回错误码指针
 */

struct regmap *__regmap_init_mmio_clock(vmm_device_t *dev, const char *clock_id, void *regs, const struct regmap_config *config)
{
    struct regmap_mmio_context *ctx;

    ctx = regmap_mmio_gen_context(dev, clock_id, regs, config);

    if (VMM_IS_ERR(ctx)) {
        return VMM_ERR_RR_CAST(ctx);
    }

    return __regmap_init(dev, &regmap_mmio, ctx, config);
}

VMM_ERR_XPORT_SYMBOL(__regmap_init_mmio_clock);

/**
 * @brief 创建设备托管的带时钟管理 MMIO regmap
 *
 * @details 与 __regmap_init_mmio_clock 相同，但通过 __devm_regmap_init
 *          注册到设备资源管理，设备销毁时自动释放。
 *
 * @param[in] dev 使用该 regmap 的设备
 * @param[in] clock_id 访问时需使能的时钟名，可为 NULL
 * @param[in] regs 寄存器块基址
 * @param[in] config regmap 配置
 *
 * @return 成功返回 regmap 指针；失败返回错误码指针
 */

struct regmap */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









__devm_regmap_init_mmio_clock(vmm_device_t *dev, const char *clock_id, void *regs, const struct regmap_config *config)
{
    struct regmap_mmio_context *ctx;

    ctx = regmap_mmio_gen_context(dev, clock_id, regs, config);

    if (VMM_IS_ERR(ctx)) {
        return VMM_ERR_RR_CAST(ctx);
    }

    return __devm_regmap_init(dev, &regmap_mmio, ctx, config);
}

VMM_ERR_XPORT_SYMBOL(__devm_regmap_init_mmio_clock);
