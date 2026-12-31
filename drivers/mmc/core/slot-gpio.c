/**
 * @file drivers/mmc/core/slot-gpio.c
 * @brief 中文简要说明
 */
/*
 * Generic GPIO card-detect helper
 *
 * Copyright (C) 2011, Guennadi Liakhovetski <g.liakhovetski@gmx.de>
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * @file slot-gpio.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Generic GPIO card-detect helper
 */

#include <drv/mmc/mmc_core.h>
#include <drv/mmc/slot-gpio.h>
#include <vmm_host_irq.h>

#include <linux/err.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/slab.h>

struct mmc_gpio {
    int   ro_gpio;
    int   cd_gpio;
    char *ro_label;
    char  cd_label[0];
};

/**
 * @brief 卡检测 GPIO 中断处理函数
 *
 * @details 卡检测引脚电平变化时被调用，不直接处理事件，而是安排一次
 *          200ms（msecs_to_jiffies 换算）延时后的卡检测，以滤除机械
 *          抖动。真正的插入/拔出识别在 mmc_detect_card_change 中完成。
 *
 * @param[in] irq_no 触发的中断号（本实现未使用）
 * @param[in] dev_id 注册时传入的 mmc_host 指针
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
vmm_irq_return_t mmc_gpio_cd_irqt(int irq_no, void *dev_id)
{
    /* Schedule a card detection after a debounce timeout */
    struct mmc_host *host = dev_id;

    /* if (host->ops.card_event) */
    /*  host->ops.card_event(host); */

    mmc_detect_card_change(host, msecs_to_jiffies(200));
    return VMM_IRQ_HANDLED;
}

/**
 * @brief 惰性分配槽位 GPIO 私有上下文
 *
 * @details 在 host->slot.lock 保护下检查 handler_private，已存在则直接
 *          复用。首次调用时用 devm_kzalloc 一次性分配上下文与两段标签
 *          字符串（"<设备名> cd" 与 "<设备名> ro"），把两个 GPIO 号初始
 *          化为 -EINVAL 并挂到 host 上。由设备模型在设备销毁时自动释放。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 0 表示上下文可用，-ENOMEM 表示分配失败
 */
static int mmc_gpio_alloc(struct mmc_host *host)
{
    size_t           len = strlen(dev_name(host->dev)) + 4;
    struct mmc_gpio *ctx;

    mutex_lock(&host->slot.lock);

    ctx = host->slot.handler_private;

    if (!ctx) {
        /*
         * devm_kzalloc() can be called after device_initialize(), even
         * before device_add(), i.e., between mmc_alloc_host() and
         * mmc_add_host()
         */
        ctx = devm_kzalloc(host->dev, sizeof(*ctx) + 2 * len, GFP_KERNEL);

        if (ctx) {
            ctx->ro_label = ctx->cd_label + len;
            snprintf(ctx->cd_label, len, "%s cd", dev_name(host->dev));
            snprintf(ctx->ro_label, len, "%s ro", dev_name(host->dev));
            ctx->cd_gpio               = -EINVAL;
            ctx->ro_gpio               = -EINVAL;
            host->slot.handler_private = ctx;
        }
    }

    mutex_unlock(&host->slot.lock);

    return ctx ? 0 : -ENOMEM;
}

/**
 * @brief 读取写保护（只读）开关状态
 *
 * @details 上下文不存在或 GPIO 无效时返回 -ENOSYS，表示不支持软件读取。
 *          否则读取 GPIO 电平：低电平视为写保护生效，再根据
 *          MMC_CAP2_RO_ACTIVE_HIGH 决定是否取反，最终 1 表示只读。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 1 表示写保护，0 表示可写，负值表示无法读取
 */
int mmc_gpio_get_ro(struct mmc_host *host)
{
    struct mmc_gpio *ctx = host->slot.handler_private;

    if (!ctx || !gpio_is_valid(ctx->ro_gpio)) {
        return -ENOSYS;
    }

    return !gpio_get_value_cansleep(ctx->ro_gpio) ^ !!(host->caps2 & MMC_CAP2_RO_ACTIVE_HIGH);
}

EXPORT_SYMBOL(mmc_gpio_get_ro);

/**
 * @brief 读取卡检测引脚状态
 *
 * @details 上下文不存在或 GPIO 无效时返回 -ENOSYS。否则读取 GPIO 电平，
 *          低电平视为有卡，再按 MMC_CAP2_CD_ACTIVE_HIGH 决定是否取反。
 *
 * @param[in] host MMC 主机控制器
 *
 * @return 1 表示有卡，0 表示无卡，负值表示无法读取
 */
int mmc_gpio_get_cd(struct mmc_host *host)
{
    struct mmc_gpio *ctx = host->slot.handler_private;

    if (!ctx || !gpio_is_valid(ctx->cd_gpio)) {
        return -ENOSYS;
    }

    return !gpio_get_value_cansleep(ctx->cd_gpio) ^ !!(host->caps2 & MMC_CAP2_CD_ACTIVE_HIGH);
}

EXPORT_SYMBOL(mmc_gpio_get_cd);

/**
 * @brief 申请写保护检测 GPIO
 *
 * @details 校验 GPIO 号有效后确保上下文已分配，再以输入方向申请该
 *          GPIO 并记录到 ctx->ro_gpio。申请成功后由调用者负责在需要时
 *          调用 mmc_gpio_free_ro 释放。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] gpio 写保护检测使用的 GPIO 号
 *
 * @return 0 表示成功；GPIO 无效返回 -EINVAL，其余为分配或申请的错误码
 */
int mmc_gpio_request_ro(struct mmc_host *host, uint32_t gpio)
{
    struct mmc_gpio *ctx;
    int              ret;

    if (!gpio_is_valid(gpio)) {
        return -EINVAL;
    }

    ret = mmc_gpio_alloc(host);

    if (ret < 0) {
        return ret;
    }

    ctx = host->slot.handler_private;

    /* ret = devm_gpio_request_one(host->dev, gpio, GPIOF_DIR_IN, */
    /*              ctx->ro_label); */
    ret = gpio_request_one(gpio, GPIOF_DIR_IN, ctx->ro_label);

    if (ret < 0) {
        return ret;
    }

    ctx->ro_gpio = gpio;

    return 0;
}

EXPORT_SYMBOL(mmc_gpio_request_ro);

/**
 * @brief 申请卡检测 GPIO 并可选择中断或轮询方式
 *
 * @details 先确保上下文存在，以输入方向申请 GPIO；debounce 非 0 时
 *          设置硬件消抖。随后把 GPIO 映射为中断号：若驱动声明
 *          MMC_CAP_NEEDS_POLL，则强制放弃中断改用轮询。中断可用时
 *          设置为双边沿触发并注册 mmc_gpio_cd_irqt。任何一步失败都
 *          把中断号置为负值，最终置 MMC_CAP_NEEDS_POLL 让上层轮询。
 *
 * @param[in] host MMC 主机控制器
 * @param[in] gpio 卡检测使用的 GPIO 号
 * @param[in] debounce 消抖时间（微秒），0 表示不设置
 *
 * @return 恒在成功路径返回 0（即使退化为轮询）；GPIO 申请、消抖设置
 *         失败时返回对应错误码
 *
 * @note 中断注册失败时不再返回错误，而是静默切换为轮询模式。
 */
int mmc_gpio_request_cd(struct mmc_host *host, uint32_t gpio, uint32_t debounce)
{
    struct mmc_gpio *ctx;
    int              irq = gpio_to_irq(gpio);
    int              ret;

    ret = mmc_gpio_alloc(host);

    if (ret < 0) {
        return ret;
    }

    ctx = host->slot.handler_private;

    /* ret = devm_gpio_request_one(host->dev, gpio, GPIOF_DIR_IN, */
    /*              ctx->cd_label); */
    ret = gpio_request_one(gpio, GPIOF_DIR_IN, ctx->cd_label);

    if (ret < 0) {
        /*
         * don't bother freeing memory. It might still get used by other
         * slot functions, in any case it will be freed, when the device
         * is destroyed.
         */
        return ret;
    }

    if (debounce) {
        ret = gpio_set_debounce(gpio, debounce);

        if (ret < 0) {
            return ret;
        }
    }

    /*
     * Even if gpio_to_irq() returns a valid IRQ number, the platform might
     * still prefer to poll, e.g., because that IRQ number is already used
     * by another unit and cannot be shared.
     */
    if (irq >= 0 && host->caps & MMC_CAP_NEEDS_POLL) {
        irq = -EINVAL;
    }

    if (irq >= 0) {
        /* ret = devm_request_threaded_irq(host->dev, irq, */
        /*  NULL, mmc_gpio_cd_irqt, */
        /*  IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING | IRQF_ONESHOT, */
        /*  ctx->cd_label, host); */
        ret = vmm_host_irq_set_type(irq, VMM_IRQ_TYPE_EDGE_BOTH);

        if (ret < 0) {
            irq = ret;
        }

        ret = vmm_host_irq_register(irq, host->dev->name, mmc_gpio_cd_irqt, host);

        if (ret < 0) {
            irq = ret;
        }
    }

    host->slot.cd_irq = irq;

    if (irq < 0) {
        host->caps |= MMC_CAP_NEEDS_POLL;
    }

    ctx->cd_gpio = gpio;

    return 0;
}

EXPORT_SYMBOL(mmc_gpio_request_cd);

/**
 * @brief 释放写保护检测 GPIO
 *
 * @details 上下文缺失或 GPIO 无效时直接返回；否则先清空记录的 GPIO 号
 *          再调用 gpio_free 释放，避免重复释放。
 *
 * @param[in] host MMC 主机控制器
 */
void mmc_gpio_free_ro(struct mmc_host *host)
{
    struct mmc_gpio *ctx = host->slot.handler_private;
    int              gpio;

    if (!ctx || !gpio_is_valid(ctx->ro_gpio)) {
        return;
    }

    gpio         = ctx->ro_gpio;
    ctx->ro_gpio = -EINVAL;

    /* devm_gpio_free(host->dev, gpio); */
    gpio_free(gpio);
}

EXPORT_SYMBOL(mmc_gpio_free_ro);

/**
 * @brief 释放卡检测 GPIO 及其中断
 *
 * @details 上下文缺失或 GPIO 无效时直接返回；若之前注册过卡检测中断，
 *          先注销中断并把 cd_irq 置为 -EINVAL，然后清空 GPIO 号并
 *          调用 gpio_free 释放。
 *
 * @param[in] host MMC 主机控制器
 */
void mmc_gpio_free_cd(struct mmc_host *host)
{
    struct mmc_gpio *ctx = host->slot.handler_private;
    int              gpio;

    if (!ctx || !gpio_is_valid(ctx->cd_gpio)) {
        return;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (host->slot.cd_irq >= 0) {
        vmm_host_irq_unregister(host->slot.cd_irq, host);
        host->slot.cd_irq = -EINVAL;
    }

    gpio         = ctx->cd_gpio;
    ctx->cd_gpio = -EINVAL;

    /* devm_gpio_free(host->dev, gpio); */
    gpio_free(gpio);
}

EXPORT_SYMBOL(mmc_gpio_free_cd);
