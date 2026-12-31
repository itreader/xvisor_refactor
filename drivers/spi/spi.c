/**
 * @file drivers/spi/spi.c
 * @brief 中文简要说明
 */
/*
 * SPI init/core code
 *
 * Copyright (C) 2005 David Brownell
 * Copyright (C) 2008 Secret Lab Technologies Ltd.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * Modified by Jimmy Durand Wesolowski for Xvisor.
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
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file spi.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief SPI driver core source file
 */

#include <linux/acpi.h>
#include <linux/cache.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/kmod.h>
#include <linux/kthread.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/of_irq.h>
#include <linux/pm_runtime.h>
#include <linux/sched/rt.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>

#if 0
#define CREATE_TRACE_POINTS
#include <trace/events/spi.h>
#endif

/**
 * @brief spi_device 的设备释放回调
 *
 * @details 若控制器提供了 cleanup 回调则先调用它清理设备控制器状态，
 *          再递减 master 引用计数并释放 spi_device 内存。
 *
 * @param[in] dev 内嵌于 spi_device 的设备对象
 */

static void spi_device_release(struct device *dev)
{
    struct spi_device *spi = to_spi_device(dev);

    /* spi masters may cleanup for released devices */
    if (spi->master->cleanup) {
        spi->master->cleanup(spi);
    }

    spi_master_put(spi->master);
    kfree(spi);
}

/**
 * @brief 在驱动的 id_table 中按 modalias 查找匹配项
 *
 * @details 逐项比较 sdev->modalias 与 id->name，直到遇到 name 为空字符的
 *          哨兵项为止。
 *
 * @param[in] id 驱动 id_table 起始地址
 * @param[in] sdev 待匹配的 SPI 设备
 *
 * @return 匹配到的表项指针；未匹配返回 NULL
 */

static const struct spi_device_id *spi_match_id(const struct spi_device_id *id, const struct spi_device *sdev)
{
    while (id->name[0]) {
        if (!strcmp(sdev->modalias, id->name)) {
            return id;
        }

        id++;
    }

    return NULL;
}

/**
 * @brief 获取 SPI 设备在驱动 id_table 中匹配的条目
 *
 * @details 由设备当前绑定的驱动取出 id_table，再调用 spi_match_id 匹配。
 *
 * @param[in] sdev 已绑定驱动的 SPI 设备
 *
 * @return 匹配到的表项指针；未匹配返回 NULL
 *
 * @note 未检查驱动的 id_table 是否为空，驱动不提供 id_table 时会解引用
 *       空指针。
 */

const struct spi_device_id *spi_get_device_id(const struct spi_device *sdev)
{
    const struct spi_driver *sdrv = to_spi_driver(sdev->dev.driver);

    return spi_match_id(sdrv->id_table, sdev);
}

EXPORT_SYMBOL_GPL(spi_get_device_id);

/**
 * @brief SPI 总线的设备/驱动匹配函数
 *
 * @details 依次尝试：设备树（OF）匹配；驱动提供 id_table 时按 modalias
 *          查表；最后退化为比较 modalias 与驱动名。
 *
 * @param[in] dev 设备
 * @param[in] drv 驱动
 *
 * @return 匹配返回 1，不匹配返回 0
 */

static int spi_match_device(struct device *dev, struct device_driver *drv)
{
    const struct spi_device *spi  = to_spi_device(dev);
    const struct spi_driver *sdrv = to_spi_driver(drv);

    /* Attempt an OF style match */
    if (of_driver_match_device(dev, drv)) {
        return 1;
    }

    if (sdrv->id_table) {
        return !!spi_match_id(sdrv->id_table, spi);
    }

    return strcmp(spi->modalias, drv->name) == 0;
}

#if 0
/**
 * @brief 生成 SPI 设备的 uevent 环境变量
 *
 * @details 向环境变量中加入 "MODALIAS=" 前缀加设备 modalias 的条目。
 *
 * @param[in] dev 设备
 * @param[out] env 待填充的 uevent 环境
 *
 * @return 恒为 0
 *
 * @note 该函数整体位于 \#if 0 中，当前未被编译。
 */

static int spi_uevent(struct device *dev, struct kobj_uevent_env *env)
{
    const struct spi_device     *spi = to_spi_device(dev);

    add_uevent_var(env, "MODALIAS=%s%s", SPI_MODULE_PREFIX, spi->modalias);
    return 0;
}
#endif

struct bus_type spi_bus_type = {
    .name  = "spi",
    .match = spi_match_device,
};
EXPORT_SYMBOL_GPL(spi_bus_type);

/**
 * @brief SPI 驱动 probe 的包装函数
 *
 * @details 启用 CONFIG_ACPI 时先把设备挂到 ACPI 电源管理上，再调用驱动
 *          自身的 probe；probe 失败时解除 ACPI 关联。
 *
 * @param[in] dev 待 probe 的设备
 *
 * @return 驱动 probe 的返回值
 */

static int spi_drv_probe(struct device *dev)
{
    const struct spi_driver *sdrv = to_spi_driver(dev->driver);
    struct spi_device       *spi  = to_spi_device(dev);
    int                      ret;
#ifdef CONFIG_ACPI
    acpi_dev_pm_attach(&spi->dev, true);
#endif /* CONFIG_ACPI */
    ret = sdrv->probe(spi);
#ifdef CONFIG_ACPI

    if (ret) {
        acpi_dev_pm_detach(&spi->dev, true);
    }

#endif /* CONFIG_ACPI */
    return ret;
}

/**
 * @brief SPI 驱动 remove 的包装函数
 *
 * @details 调用驱动自身的 remove，之后再解除 ACPI 电源管理关联。
 *
 * @param[in] dev 待移除的设备
 *
 * @return 驱动 remove 的返回值
 */

static int spi_drv_remove(struct device *dev)
{
    const struct spi_driver *sdrv = to_spi_driver(dev->driver);
    struct spi_device       *spi  = to_spi_device(dev);
    int                      ret;
    ret = sdrv->remove(spi);
#ifdef CONFIG_ACPI
    acpi_dev_pm_detach(&spi->dev, true);
#endif /* CONFIG_ACPI */
    return ret;
}

#if 0
/**
 * @brief SPI 驱动 shutdown 的包装函数
 *
 * @details 直接转调 sdrv->shutdown。
 *
 * @param[in] dev 设备
 *
 * @note 该函数整体位于 \#if 0 中，当前未被编译。
 */

static void spi_drv_shutdown(struct device *dev)
{
    const struct spi_driver *sdrv = to_spi_driver(dev->driver);
    sdrv->shutdown(to_spi_device(dev));
}
#endif /* 0 */

/**
 * @brief 向 SPI 总线注册一个驱动
 *
 * @details 把驱动的 bus 设为 spi_bus_type；若驱动提供 probe/remove，则把
 *          它们替换为带 ACPI 处理的包装函数，最后调用 driver_register。
 *
 * @param[in,out] sdrv 待注册的 SPI 驱动
 *
 * @return driver_register 的返回值，0 表示成功
 */
int spi_register_driver(struct spi_driver *sdrv)
{
    sdrv->driver.bus = &spi_bus_type;

    if (sdrv->probe) {
        sdrv->driver.probe = spi_drv_probe;
    }

    if (sdrv->remove) {
        sdrv->driver.remove = spi_drv_remove;
    }

#if 0

    if (sdrv->shutdown)
        sdrv->driver.shutdown = spi_drv_shutdown;

#endif /* 0 */
    return driver_register(&sdrv->driver);
}

EXPORT_SYMBOL_GPL(spi_register_driver);

/*-------------------------------------------------------------------------*/

/* SPI devices should normally not be created by SPI device drivers; that
 * would make them board-specific.  Similarly with SPI master drivers.
 * Device registration normally goes into like arch/.../mach.../board-YYY.c
 * with other readonly (flashable) information about mainboard devices.
 */

struct boardinfo {
    list_head_t           list;
    struct spi_board_info board_info;
};

static LIST_HEAD(board_list);
static LIST_HEAD(spi_master_list);

/*
 * Used to protect add/del opertion for board_info list and
 * spi_master list, and their matching process
 */
static DEFINE_MUTEX(board_lock);

/**
 * @brief 分配一个尚未注册的 spi_device
 *
 * @details 先给 master 增加引用，再分配并零初始化 spi_device，设置其父
 *          设备、总线类型与释放回调，cs_gpio 置为 -ENOENT。
 *          失败时会回退 master 引用。
 *
 * @param[in] master 该设备所属的 SPI 控制器
 *
 * @return 成功返回新设备指针；失败返回 NULL
 */
struct spi_device *spi_alloc_device(struct spi_master *master)
{
    struct spi_device *spi;
    struct device     *dev = master->dev.parent;

    if (!spi_master_get(master)) {
        return NULL;
    }

    spi = kzalloc(sizeof(*spi), GFP_KERNEL);

    if (!spi) {
        dev_err(dev, "cannot alloc spi_device\n");
        spi_master_put(master);
        return NULL;
    }

    device_initialize(&spi->dev);
    spi->master      = master;
    spi->dev.parent  = &master->dev;
    spi->dev.bus     = &spi_bus_type;
    spi->dev.release = spi_device_release;
    spi->cs_gpio     = -ENOENT;
    return spi;
}

EXPORT_SYMBOL_GPL(spi_alloc_device);

/**
 * @brief 设置 SPI 设备的设备名
 *
 * @details 使用 "<master 设备名>.<片选号>" 的格式通过 dev_set_name 命名。
 *
 * @param[in] spi SPI 设备
 */

static void spi_dev_set_name(struct spi_device *spi)
{
#if 0
    struct acpi_device *adev = ACPI_COMPANION(&spi->dev);

    if (adev) {
        dev_set_name(&spi->dev, "spi-%s", acpi_dev_name(adev));
        return;
    }

#endif /* 0 */

    dev_set_name(&spi->dev, "%s.%u", dev_name(&spi->master->dev), spi->chip_select);
}

/**
 * @brief 把 spi_alloc_device 分配的设备注册到 SPI 总线
 *
 * @details 实现要点：
 *          1. 校验片选号小于 master->num_chipselect；
 *          2. 生成设备名，并加 spi_add_lock 防止并发添加同一片选；
 *          3. 若总线上已存在同名设备则返回 -EBUSY；
 *          4. 若 master 提供 cs_gpios 则取出该通道的 GPIO 号；
 *          5. 调用 spi_setup 应用默认模式，再 device_add 注册设备，
 *             注册成功后可立即与驱动绑定。
 *
 * @param[in,out] spi 待注册的设备
 *
 * @return 0 表示成功；片选非法返回 -EINVAL，片选被占用返回 -EBUSY，
 *         其余为 spi_setup/device_add 的错误码
 */
int spi_add_device(struct spi_device *spi)
{
    static DEFINE_MUTEX(spi_add_lock);
    struct spi_master *master = spi->master;
    struct device     *dev    = master->dev.parent;
    struct device     *d;
    int                status;

    /* Chipselects are numbered 0..max; validate. */
    if (spi->chip_select >= master->num_chipselect) {
        dev_err(dev, "cs%d >= max %d\n", spi->chip_select, master->num_chipselect);
        return -EINVAL;
    }

    /* Set the bus ID string */
    spi_dev_set_name(spi);

    /* We need to make sure there's no other device with this
     * chipselect **BEFORE** we call setup(), else we'll trash
     * its configuration.  Lock against concurrent add() calls.
     */
    mutex_lock(&spi_add_lock);

    d = bus_find_device_by_name(&spi_bus_type, NULL, dev_name(&spi->dev));

    if (d != NULL) {
        dev_err(dev, "chipselect %d already in use (by %s)\n", spi->chip_select, d->name);
        put_device(d);
        status = -EBUSY;
        goto done;
    }

    if (master->cs_gpios) {
        spi->cs_gpio = master->cs_gpios[spi->chip_select];
    }

    /* Drivers may modify this initial i/o setup, but will
     * normally rely on the device being setup.  Devices
     * using SPI_CS_HIGH can't coexist well otherwise...
     */
    status = spi_setup(spi);

    if (status < 0) {
        dev_err(dev, "can't setup %s, status %d\n", dev_name(&spi->dev), status);
        goto done;
    }

    /* Device may be bound to an active driver when this returns */
    status = device_add(&spi->dev);

    if (status < 0) {
        dev_err(dev, "can't add %s, status %d\n", dev_name(&spi->dev), status);
    } else {
        dev_dbg(dev, "registered child %s\n", dev_name(&spi->dev));
    }

done:
    mutex_unlock(&spi_add_lock);
    return status;
}

EXPORT_SYMBOL_GPL(spi_add_device);

/**
 * @brief 依据板级描述信息创建一个 SPI 设备
 *
 * @details 分配 spi_device 后把 chip 中的片选、最大频率、模式、中断号、
 *          modalias 与 controller_data 复制过去，再调用 spi_add_device
 *          注册；注册失败则释放设备并返回 NULL。
 *
 * @param[in] master 设备所属的 SPI 控制器
 * @param[in] chip 板级设备描述
 *
 * @return 成功返回新设备指针；失败返回 NULL
 */
struct spi_device *spi_new_device(struct spi_master *master, struct spi_board_info *chip)
{
    struct spi_device *proxy;
    int                status;

    /* NOTE:  caller did any chip->bus_num checks necessary.
     *
     * Also, unless we change the return value convention to use
     * error-or-pointer (not NULL-or-pointer), troubleshootability
     * suggests syslogged diagnostics are best here (ugh).
     */

    proxy = spi_alloc_device(master);

    if (!proxy) {
        return NULL;
    }

    WARN_ON(strlen(chip->modalias) >= sizeof(proxy->modalias));

    proxy->chip_select  = chip->chip_select;
    proxy->max_speed_hz = chip->max_speed_hz;
    proxy->mode         = chip->mode;
    proxy->irq          = chip->irq;
    strlcpy(proxy->modalias, chip->modalias, sizeof(proxy->modalias));
    /* proxy->dev.platform_data = (void *) chip->platform_data; */
    proxy->controller_data  = chip->controller_data;
    proxy->controller_state = NULL;

    status                  = spi_add_device(proxy);

    if (status < 0) {
        spi_dev_put(proxy);
        return NULL;
    }

    return proxy;
}

EXPORT_SYMBOL_GPL(spi_new_device);

/**
 * @brief 针对某个板级设备描述尝试在给定控制器上创建设备
 *
 * @details 仅当 master->bus_num 与 bi->bus_num 相等时调用 spi_new_device；
 *          创建失败会打印错误信息。
 *
 * @param[in] master SPI 控制器
 * @param[in] bi 板级设备描述
 */

static void spi_match_master_to_boardinfo(struct spi_master *master, struct spi_board_info *bi)
{
    struct spi_device *dev;

    if (master->bus_num != bi->bus_num) {
        return;
    }

    dev = spi_new_device(master, bi);

    if (!dev) {
        dev_err(master->dev.parent, "can't create new device for %s\n", bi->modalias);
    }
}

#if 0
/**
 * @brief 注册一组板级 SPI 设备描述
 *
 * @details 一次性分配 n 个 boardinfo，逐个复制描述并挂入全局 board_list，
 *          同时尝试匹配已注册的控制器以立即创建设备。
 *
 * @param[in] info 设备描述数组
 * @param[in] n 数组元素个数
 *
 * @return 0 表示成功；内存不足返回 -ENOMEM
 *
 * @note 该函数整体位于 \#if 0 中，当前未被编译。
 */
int spi_register_board_info(struct spi_board_info const *info, unsigned n)
{
    struct boardinfo *bi;
    int i;

    bi = kzalloc(n * sizeof(*bi), GFP_KERNEL);

    if (!bi)
        return -ENOMEM;

    for (i = 0; i < n; i++, bi++, info++) {
        struct spi_master *master;

        memcpy(&bi->board_info, info, sizeof(*info));
        mutex_lock(&board_lock);
        list_add_tail(&bi->list, &board_list);
        list_for_each_entry(master, &spi_master_list, list)
        spi_match_master_to_boardinfo(master, &bi->board_info);
        mutex_unlock(&board_lock);
    }

    return 0;
}
#endif

/**
 * @brief 选中或释放 SPI 片选
 *
 * @details 若设备使用 SPI_CS_HIGH 则先对 enable 取反；随后优先使用
 *          cs_gpio（GPIO 号有效时）驱动片选，否则调用控制器的 set_cs
 *          回调。注意两处都把取反后的信号再取反一次后传给底层，以匹配
 *          低有效片选的语义。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] enable true 表示选中，false 表示释放
 */

static void spi_set_cs(struct spi_device *spi, bool enable)
{
    if (spi->mode & SPI_CS_HIGH) {
        enable = !enable;
    }

    if (spi->cs_gpio >= 0) {
        gpio_set_value(spi->cs_gpio, !enable);
    } else if (spi->master->set_cs) {
        spi->master->set_cs(spi, !enable);
    }
}

/**
 * @brief transfer_one_message 的默认实现
 *
 * @details 先选中片选，逐条执行 msg 中的 transfer：
 *          1. 重置 xfer_completion 后调用 transfer_one，返回正值表示异步，
 *             需等待完成量；
 *          2. 若 msg->status 不再是 -EINPROGRESS 说明出错，立即跳出；
 *          3. 处理 delay_usecs，并按 cs_change 决定是否翻转/保持片选；
 *          4. 累加 actual_length。
 *          结束后按需释放片选，未赋值的 msg->status 用返回值填充，最后
 *          调用 spi_finalize_current_message。
 *
 * @param[in] master SPI 控制器
 * @param[in,out] msg 待处理消息
 *
 * @return 0 表示成功，否则为负错误码
 */
static int spi_transfer_one_message(struct spi_master *master, struct spi_message *msg)
{
    struct spi_transfer *xfer;
    bool                 cur_cs  = true;
    bool                 keep_cs = false;
    int                  ret     = 0;

    spi_set_cs(msg->spi, true);

    list_for_each_entry(xfer, &msg->transfers, transfer_list)
    {
#if 0
        trace_spi_transfer_start(msg, xfer);
#endif

        REINIT_COMPLETION(&master->xfer_completion);

        ret = master->transfer_one(master, msg->spi, xfer);

        if (ret < 0) {
            dev_err(&msg->spi->dev, "SPI transfer failed: %d\n", ret);
            goto out;
        }

        if (ret > 0) {
            wait_for_completion(&master->xfer_completion);
        }

#if 0
        trace_spi_transfer_stop(msg, xfer);
#endif

        if (msg->status != -EINPROGRESS) {
            goto out;
        }

        if (xfer->delay_usecs) {
            udelay(xfer->delay_usecs);
        }

        if (xfer->cs_change) {
            if (list_is_last(&xfer->transfer_list, &msg->transfers)) {
                keep_cs = true;
            } else {
                cur_cs = !cur_cs;
                spi_set_cs(msg->spi, cur_cs);
            }
        }

        msg->actual_length += xfer->len;
    }

out:

    if (ret != 0 || !keep_cs) {
        spi_set_cs(msg->spi, false);
    }

    if (msg->status == -EINPROGRESS) {
        msg->status = ret;
    }

    spi_finalize_current_message(master);

    return ret;
}

/**
 * @brief 通知核心层当前 transfer 已完成
 *
 * @details 完成 master->xfer_completion，唤醒 spi_transfer_one_message 中
 *          的等待者。
 *
 * @param[in] master SPI 控制器
 */
void spi_finalize_current_transfer(struct spi_master *master)
{
    complete(&master->xfer_completion);
}

EXPORT_SYMBOL_GPL(spi_finalize_current_transfer);

/**
 * @brief 消息队列的工作线程函数
 *
 * @details 实现要点：
 *          1. 在 queue_lock 保护下检查队列与 running 状态；队列空或已停止
 *             时，若控制器忙则清除 busy、调用 unprepare_transfer_hardware
 *             并释放自动运行时电源管理引用，然后返回；
 *          2. 已有 cur_msg 在处理则直接返回；
 *          3. 从队首取出消息并从队列摘除，必要时置 busy 并获取运行时 PM；
 *          4. 首次忙碌时调用 prepare_transfer_hardware；
 *          5. 调用 prepare_message，成功置 cur_msg_prepared；
 *          6. 调用 transfer_one_message 执行传输。
 *
 * @param[in] work 内嵌于 master 的工作项
 *
 * @note prepare_transfer_hardware 失败时直接返回，没有结束当前消息，
 *       cur_msg 会一直被占用而阻塞后续队列处理。
 */
static void spi_pump_messages(vmm_work_t *work)
{
    struct spi_master *master = container_of(work, struct spi_master, pump_messages);
    uint64_t           flags;
    bool               was_busy = false;
    int                ret;

    /* Lock queue and check for queue work */
    spin_lock_irq_save(&master->queue_lock, flags);

    if (list_empty(&master->queue) || !master->running) {
        if (!master->busy) {
            spin_unlock_irq_restore(&master->queue_lock, flags);
            return;
        }

        master->busy = false;
        spin_unlock_irq_restore(&master->queue_lock, flags);

        if (master->unprepare_transfer_hardware && master->unprepare_transfer_hardware(master)) {
            dev_err(&master->dev, "failed to unprepare transfer hardware\n");
        }

        if (master->auto_runtime_pm) {
            pm_runtime_mark_last_busy(master->dev.parent);
            pm_runtime_put_autosuspend(master->dev.parent);
        }

        /* trace_spi_master_idle(master); */
        return;
    }

    /* Make sure we are not already running a message */
    if (master->cur_msg) {
        spin_unlock_irq_restore(&master->queue_lock, flags);
        return;
    }

    /* Extract head of queue */
    master->cur_msg = list_entry(master->queue.next, struct spi_message, queue);

    list_del_init(&master->cur_msg->queue);

    if (master->busy) {
        was_busy = true;
    } else {
        master->busy = true;
    }

    spin_unlock_irq_restore(&master->queue_lock, flags);

    if (!was_busy && master->auto_runtime_pm) {
        ret = pm_runtime_get_sync(master->dev.parent);

        if (ret < 0) {
            dev_err(&master->dev, "Failed to power device: %d\n", ret);
            return;
        }
    }

#if 0

    if (!was_busy)
        trace_spi_master_busy(master);

#endif

    if (!was_busy && master->prepare_transfer_hardware) {
        ret = master->prepare_transfer_hardware(master);

        if (ret) {
            dev_err(&master->dev, "failed to prepare transfer hardware\n");

            if (master->auto_runtime_pm) {
                pm_runtime_put(master->dev.parent);
            }

            return;
        }
    }

#if 0
    trace_spi_message_start(master->cur_msg);
#endif

    if (master->prepare_message) {
        ret = master->prepare_message(master, master->cur_msg);

        if (ret) {
            dev_err(&master->dev, "failed to prepare message: %d\n", ret);
            master->cur_msg->status = ret;
            spi_finalize_current_message(master);
            return;
        }

        master->cur_msg_prepared = true;
    }

    ret = master->transfer_one_message(master, master->cur_msg);

    if (ret) {
        dev_err(&master->dev, "failed to transfer one message from queue\n");
        return;
    }
}

/**
 * @brief 初始化控制器的消息队列与泵线程
 *
 * @details 初始化 queue 链表与 queue_lock，running/busy 置为 false；
 *          按 master->rt 选择工作队列优先级（实时为 VMM_VCPU_MAX_PRIORITY-1，
 *          否则为 VMM_VCPU_DEF_PRIORITY）创建工作队列，并绑定
 *          spi_pump_messages 工作项。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 恒为 0
 */

static int spi_init_queue(struct spi_master *master)
{
    uint8_t param = VMM_VCPU_MAX_PRIORITY - 1;

    INIT_LIST_HEAD(&master->queue);
    spin_lock_init(&master->queue_lock);

    master->running = false;
    master->busy    = false;

    /*
     * Master config will indicate if this controller should run the
     * message pump with high (realtime) priority to reduce the transfer
     * latency on the bus by minimising the delay between a transfer
     * request and the scheduling of the message pump thread. Without this
     * setting the message pump thread will remain at default priority.
     */
    if (master->rt) {
        dev_info(&master->dev, "will run message pump with realtime priority\n");
        master->worker = vmm_workqueue_create(master->dev.name, param);
    } else {
        master->worker = vmm_workqueue_create(master->dev.name, VMM_VCPU_DEF_PRIORITY);
    }

    INIT_WORK(&master->pump_messages, spi_pump_messages);

    return 0;
}

/**
 * @brief 查询队列中下一条待处理消息
 *
 * @details 在 queue_lock 保护下返回队首消息，但不出队。
 *
 * @param[in] master SPI 控制器
 *
 * @return 队首消息指针；队列为空返回 NULL
 */
struct spi_message *spi_get_next_queued_message(struct spi_master *master)
{
    struct spi_message *next;
    uint64_t            flags;

    /* get a pointer to the next message, if any */
    spin_lock_irq_save(&master->queue_lock, flags);

    if (list_empty(&master->queue)) {
        next = NULL;
    } else {
        next = list_entry(master->queue.next, struct spi_message, queue);
    }

    spin_unlock_irq_restore(&master->queue_lock, flags);

    return next;
}

EXPORT_SYMBOL_GPL(spi_get_next_queued_message);

/**
 * @brief 结束当前消息并回收相关状态
 *
 * @details 在 queue_lock 保护下把 cur_msg 取出并置空，同时调度泵线程处理
 *          后续消息；随后若消息曾经 prepare 过则调用 unprepare_message，
 *          清 cur_msg_prepared、把 mesg->state 置空，最后调用消息的
 *          complete 回调通知提交者。
 *
 * @param[in,out] master SPI 控制器
 */
void spi_finalize_current_message(struct spi_master *master)
{
    struct spi_message *mesg;
    uint64_t            flags;
    int                 ret;

    spin_lock_irq_save(&master->queue_lock, flags);
    mesg            = master->cur_msg;
    master->cur_msg = NULL;

    vmm_workqueue_schedule_work(master->worker, &master->pump_messages);
    spin_unlock_irq_restore(&master->queue_lock, flags);

    if (master->cur_msg_prepared && master->unprepare_message) {
        ret = master->unprepare_message(master, mesg);

        if (ret) {
            dev_err(&master->dev, "failed to unprepare message: %d\n", ret);
        }
    }

    master->cur_msg_prepared = false;

    mesg->state              = NULL;

    if (mesg->complete) {
        mesg->complete(mesg->context);
    }

#if 0
    trace_spi_message_done(mesg);
#endif
}

EXPORT_SYMBOL_GPL(spi_finalize_current_message);

/**
 * @brief 启动消息队列
 *
 * @details 在 queue_lock 保护下检查是否已在运行或正忙，是则返回 -EBUSY；
 *          否则置 running、清 cur_msg，然后调度泵线程。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示启动成功；重复启动返回 -EBUSY
 */

static int spi_start_queue(struct spi_master *master)
{
    uint64_t flags;

    spin_lock_irq_save(&master->queue_lock, flags);

    if (master->running || master->busy) {
        spin_unlock_irq_restore(&master->queue_lock, flags);
        return -EBUSY;
    }

    master->running = true;
    master->cur_msg = NULL;
    spin_unlock_irq_restore(&master->queue_lock, flags);

    vmm_workqueue_schedule_work(master->worker, &master->pump_messages);

    return 0;
}

/**
 * @brief 停止消息队列并等待当前工作结束
 *
 * @details 最多轮询 500 次（每次释放锁后睡眠 10 毫秒），等待队列为空且
 *          控制器不忙；超时仍有未完成工作时返回 -EBUSY，否则把 running
 *          置为 false。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示已停止；超时返回 -EBUSY
 */

static int spi_stop_queue(struct spi_master *master)
{
    uint64_t flags;
    unsigned limit = 500;
    int      ret   = 0;

    spin_lock_irq_save(&master->queue_lock, flags);

    /*
     * This is a bit lame, but is optimized for the common execution path.
     * A wait_queue on the master->busy could be used, but then the common
     * execution path (pump_messages) would be required to call wake_up or
     * friends on every SPI message. Do this instead.
     */
    while ((!list_empty(&master->queue) || master->busy) && limit--) {
        spin_unlock_irq_restore(&master->queue_lock, flags);
        msleep(10);
        spin_lock_irq_save(&master->queue_lock, flags);
    }

    if (!list_empty(&master->queue) || master->busy) {
        ret = -EBUSY;
    } else {
        master->running = false;
    }

    spin_unlock_irq_restore(&master->queue_lock, flags);

    if (ret) {
        dev_warn(&master->dev, "could not stop message queue\n");
        return ret;
    }

    return ret;
}

/**
 * @brief 销毁消息队列
 *
 * @details 先调用 spi_stop_queue 停止队列，失败则打印错误并直接返回；
 *          成功则销毁工作队列并把 worker 置空。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示成功；停止队列或销毁工作队列失败时返回对应错误码
 */

static int spi_destroy_queue(struct spi_master *master)
{
    int ret;

    ret = spi_stop_queue(master);

    /*
     * flush_kthread_worker will block until all work is done.
     * If the reason that stop_queue timed out is that the work will never
     * finish, then it does no good to call flush/stop thread, so
     * return anyway.
     */
    if (ret) {
        dev_err(&master->dev, "problem destroying queue\n");
        return ret;
    }

    ret = vmm_workqueue_destroy(master->worker);

    if (ret) {
        return ret;
    }

    master->worker = NULL;

    return 0;
}

/**
 * @brief 队列化的传输入口，把消息排队后由泵线程执行
 *
 * @details 在 queue_lock 保护下：队列未运行时返回 -ESHUTDOWN；否则清零
 *          actual_length、把 status 置为 -EINPROGRESS，将消息追加到队尾，
 *          若控制器空闲则立即调度泵线程。
 *
 * @param[in] spi 发起传输的 SPI 设备
 * @param[in,out] msg 待排队消息
 *
 * @return 0 表示已入队；队列已关闭返回 -ESHUTDOWN
 */
static int spi_queued_transfer(struct spi_device *spi, struct spi_message *msg)
{
    struct spi_master *master = spi->master;
    uint64_t           flags;

    spin_lock_irq_save(&master->queue_lock, flags);

    if (!master->running) {
        spin_unlock_irq_restore(&master->queue_lock, flags);
        return -ESHUTDOWN;
    }

    msg->actual_length = 0;
    msg->status        = -EINPROGRESS;

    list_add_tail(&msg->queue, &master->queue);

    if (!master->busy) {
        vmm_workqueue_schedule_work(master->worker, &master->pump_messages);
    }

    spin_unlock_irq_restore(&master->queue_lock, flags);
    return 0;
}

/**
 * @brief 为控制器启用队列化传输
 *
 * @details 置 queued 标志、把 transfer 指向 spi_queued_transfer；若控制器
 *          未提供 transfer_one_message，则安装默认实现
 *          spi_transfer_one_message；随后初始化并启动队列，失败时销毁
 *          队列并返回错误。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示成功，否则为队列初始化/启动的错误码
 */

static int spi_master_initialize_queue(struct spi_master *master)
{
    int ret;

    master->queued   = true;
    master->transfer = spi_queued_transfer;

    if (!master->transfer_one_message) {
        master->transfer_one_message = spi_transfer_one_message;
    }

    /* Initialize and start queue */
    ret = spi_init_queue(master);

    if (ret) {
        dev_err(&master->dev, "problem initializing queue\n");
        goto err_init_queue;
    }

    ret = spi_start_queue(master);

    if (ret) {
        dev_err(&master->dev, "problem starting queue\n");
        goto err_start_queue;
    }

    return 0;

err_start_queue:
err_init_queue:
    spi_destroy_queue(master);
    return ret;
}

/*-------------------------------------------------------------------------*/

#if defined(CONFIG_OF)
/**
 * @brief 遍历设备树子节点为控制器注册 SPI 设备
 *
 * @details 对每个可用子节点：
 *          1. 分配 spi_device，modalias 取节点名 "@" 之前的部分；
 *          2. 读取 "reg" 作为片选号，读取 "spi-max-frequency" 作为最大
 *             频率，任一缺失则放弃该节点；
 *          3. 依据 "spi-cpha"/"spi-cpol"/"spi-cs-high"/"spi-3wire" 属性
 *             设置模式位；
 *          4. 依据 "spi-tx-bus-width"/"spi-rx-bus-width"（1/2/4）设置
 *             单线/双线/四线模式，其他宽度报错并跳过；
 *          5. 解析中断号、记录设备树节点，最后调用 spi_add_device 注册。
 *
 * @param[in] master 已完成注册的 SPI 控制器
 */
static void of_register_spi_devices(struct spi_master *master)
{
    struct spi_device  *spi;
    struct device_node *nc;
    const char         *pos;
    int                 rc;
    uint32_t            value;

    if (!master->dev.of_node) {
        return;
    }

    for_each_available_child_of_node(master->dev.of_node, nc)
    {
        /* Alloc an spi_device */
        spi = spi_alloc_device(master);

        if (!spi) {
            dev_err(&master->dev, "spi_device alloc error for %s\n", nc->name);
            spi_dev_put(spi);
            continue;
        }

#if 0 /* FIXME: */

        /* Select device driver */
        if (of_modalias_node(nc, spi->modalias,
                             sizeof(spi->modalias)) < 0) {
            dev_err(&master->dev, "cannot find modalias for %s\n",
                    nc->full_name);
            spi_dev_put(spi);
            continue;
        }

#else
        pos = strchr(nc->name, '@');

        if (!pos) {
            strncpy(spi->modalias, nc->name, sizeof(spi->modalias));
        } else {
            if (pos - nc->name > sizeof(spi->modalias)) {
                pos = nc->name + sizeof(spi->modalias) - 1;
            }

            strncpy(spi->modalias, nc->name, pos - nc->name);
        }

#endif /* 1 */

        /* Device address */
        rc = of_property_read_u32(nc, "reg", &value);

        if (rc) {
            dev_err(&master->dev, "%s has no valid 'reg' property (%d)\n", nc->name, rc);
            spi_dev_put(spi);
            continue;
        }

        spi->chip_select = value;

        /* Mode (clock phase/polarity/etc.) */
        if (of_find_property(nc, "spi-cpha", NULL)) {
            spi->mode |= SPI_CPHA;
        }

        if (of_find_property(nc, "spi-cpol", NULL)) {
            spi->mode |= SPI_CPOL;
        }

        if (of_find_property(nc, "spi-cs-high", NULL)) {
            spi->mode |= SPI_CS_HIGH;
        }

        if (of_find_property(nc, "spi-3wire", NULL)) {
            spi->mode |= SPI_3WIRE;
        }

        /* Device DUAL/QUAD mode */
        if (!of_property_read_u32(nc, "spi-tx-bus-width", &value)) {
            switch (value) {
                case 1:
                    break;

                case 2:
                    spi->mode |= SPI_TX_DUAL;
                    break;

                case 4:
                    spi->mode |= SPI_TX_QUAD;
                    break;

                default:
                    dev_err(&master->dev, "spi-tx-bus-width %d not supported\n", value);
                    spi_dev_put(spi);
                    continue;
            }
        }

        if (!of_property_read_u32(nc, "spi-rx-bus-width", &value)) {
            switch (value) {
                case 1:
                    break;

                case 2:
                    spi->mode |= SPI_RX_DUAL;
                    break;

                case 4:
                    spi->mode |= SPI_RX_QUAD;
                    break;

                default:
                    dev_err(&master->dev, "spi-rx-bus-width %d not supported\n", value);
                    spi_dev_put(spi);
                    continue;
            }
        }

        /* Device speed */
        rc = of_property_read_u32(nc, "spi-max-frequency", &value);

        if (rc) {
            dev_err(&master->dev, "%s has no valid 'spi-max-frequency' property (%d)\n", nc->name, rc);
            spi_dev_put(spi);
            continue;
        }

        spi->max_speed_hz = value;

        /* IRQ */
        spi->irq          = irq_of_parse_and_map(nc, 0);

        /* Store a pointer to the node in the device structure */
        of_node_get(nc);
        spi->dev.of_node = nc;

        /* Register the new device */
#if 0 /* FIXME: */
        request_module("%s%s", SPI_MODULE_PREFIX, spi->modalias);
#endif
        rc = spi_add_device(spi);

        if (rc) {
            dev_err(&master->dev, "spi_device register error %s\n", nc->name);
            spi_dev_put(spi);
        }
    }
}
#else

/**
 * @brief 未启用设备树时注册 SPI 从设备的空实现
 *
 * @param[in] master SPI 主控制器，未使用
 */
static void of_register_spi_devices(struct spi_master *master) {}
#endif

#ifdef CONFIG_ACPI
/**
 * @brief ACPI 资源回调：解析 SPI 串行总线与中断资源
 *
 * @details 遇到 SERIAL_BUS 类型的 SPI 资源时，取出片选号、连接速率，并
 *          按时钟相位/极性、设备极性设置 CPHA/CPOL/CS_HIGH；遇到非串行
 *          总线资源且设备尚未取得中断时，尝试取第一个中断资源。
 *          总是返回 1 让 ACPI 核心跳过该资源。
 *
 * @param[in] ares 当前 ACPI 资源
 * @param[in,out] data 指向待填充的 spi_device
 *
 * @return 恒为 1
 */

static int acpi_spi_add_resource(struct acpi_resource *ares, void *data)
{
    struct spi_device *spi = data;

    if (ares->type == ACPI_RESOURCE_TYPE_SERIAL_BUS) {
        struct acpi_resource_spi_serialbus *sb;

        sb = &ares->data.spi_serial_bus;

        if (sb->type == ACPI_RESOURCE_SERIAL_TYPE_SPI) {
            spi->chip_select  = sb->device_selection;
            spi->max_speed_hz = sb->connection_speed;

            if (sb->clock_phase == ACPI_SPI_SECOND_PHASE) {
                spi->mode |= SPI_CPHA;
            }

            if (sb->clock_polarity == ACPI_SPI_START_HIGH) {
                spi->mode |= SPI_CPOL;
            }

            if (sb->device_polarity == ACPI_SPI_ACTIVE_HIGH) {
                spi->mode |= SPI_CS_HIGH;
            }
        }
    } else if (spi->irq < 0) {
        struct resource r;

        if (acpi_dev_resource_interrupt(ares, 0, &r)) {
            spi->irq = r.start;
        }
    }

    /* Always tell the ACPI core to skip this resource */
    return 1;
}

/**
 * @brief ACPI 命名空间遍历回调：为匹配的设备创建 SPI 设备
 *
 * @details 校验设备存在且状态正常后分配 spi_device，设置 ACPI 伴随设备
 *          并把 irq 置 -1，然后收集 ACPI 资源；若未得到有效速率则放弃。
 *          成功时置 adev 的 ignore_parent、用 HID 作为 modalias 并调用
 *          spi_add_device 注册，注册失败则回滚 ignore_parent 并释放设备。
 *
 * @param[in] handle ACPI 句柄
 * @param[in] level 遍历层级（未使用）
 * @param[in] data 指向 spi_master
 * @param[out] return_value 未使用
 *
 * @return 恒为 AE_OK；内存不足时返回 AE_NO_MEMORY
 */

static acpi_status acpi_spi_add_device(acpi_handle handle, uint32_t level, void *data, void **return_value)
{
    struct spi_master  *master = data;
    list_head_t         resource_list;
    struct acpi_device *adev;
    struct spi_device  *spi;
    int                 ret;

    if (acpi_bus_get_device(handle, &adev)) {
        return AE_OK;
    }

    if (acpi_bus_get_status(adev) || !adev->status.present) {
        return AE_OK;
    }

    spi = spi_alloc_device(master);

    if (!spi) {
        dev_err(&master->dev, "failed to allocate SPI device for %s\n", dev_name(&adev->dev));
        return AE_NO_MEMORY;
    }

    ACPI_COMPANION_SET(&spi->dev, adev);
    spi->irq = -1;

    INIT_LIST_HEAD(&resource_list);
    ret = acpi_dev_get_resources(adev, &resource_list, acpi_spi_add_resource, spi);
    acpi_dev_free_resource_list(&resource_list);

    if (ret < 0 || !spi->max_speed_hz) {
        spi_dev_put(spi);
        return AE_OK;
    }

    adev->power.flags.ignore_parent = true;
    strlcpy(spi->modalias, acpi_device_hid(adev), sizeof(spi->modalias));

    if (spi_add_device(spi)) {
        adev->power.flags.ignore_parent = false;
        dev_err(&master->dev, "failed to add SPI device %s from ACPI\n", dev_name(&adev->dev));
        spi_dev_put(spi);
    }

    return AE_OK;
}

/**
 * @brief 通过 ACPI 枚举控制器下的 SPI 从设备
 *
 * @details 取父设备的 ACPI 句柄，若不存在则直接返回；否则以深度 1 遍历
 *          命名空间，对每个设备调用 acpi_spi_add_device，遍历失败时打印
 *          警告。
 *
 * @param[in] master SPI 控制器
 */

static void acpi_register_spi_devices(struct spi_master *master)
{
    acpi_status status;
    acpi_handle handle;

    handle = ACPI_HANDLE(master->dev.parent);

    if (!handle) {
        return;
    }

    status = acpi_walk_namespace(ACPI_TYPE_DEVICE, handle, 1, acpi_spi_add_device, NULL, master, NULL);

    if (ACPI_FAILURE(status)) {
        dev_warn(&master->dev, "failed to enumerate SPI slaves\n");
    }
}
#else

/**
 * @brief 未启用 ACPI 时注册 SPI 从设备的空实现
 *
 * @param[in] master SPI 主控制器，未使用
 */
static inline void acpi_register_spi_devices(struct spi_master *master) {}
#endif /* CONFIG_ACPI */

/**
 * @brief spi_master 的设备释放回调
 *
 * @details 由设备对象反查所属 master 并释放其内存。
 *
 * @param[in] dev 内嵌于 spi_master 的设备对象
 */

static void spi_master_release(struct device *dev)
{
    struct spi_master *master;

    master = container_of(dev, struct spi_master, dev);
    kfree(master);
}

#if 0
static struct class spi_master_class = {
#else
static vmm_class_t spi_master_class = {
#endif
    .name    = "spi_master",
    .release = spi_master_release,
};

/**
 * @brief 分配一个 spi_master 控制器
 *
 * @details 一次性分配 size 字节驱动私有数据加 master 结构，初始化设备
 *          对象，bus_num 置 -1、num_chipselect 置 1，挂到 spi_master_class
 *          并增加父设备引用，私有数据指针通过 spi_master_set_devdata 设置。
 *
 * @param[in] dev 控制器的父设备
 * @param[in] size 驱动私有数据大小（字节）
 *
 * @return 成功返回 master 指针；dev 为空或内存不足返回 NULL
 */
struct spi_master *spi_alloc_master(struct device *dev, unsigned size)
{
    struct spi_master *master;

    if (!dev) {
        return NULL;
    }

    master = kzalloc(size + sizeof(*master), GFP_KERNEL);

    if (!master) {
        return NULL;
    }

    device_initialize(&master->dev);
    master->bus_num        = -1;
    master->num_chipselect = 1;
    master->dev.class      = &spi_master_class;
    get_device(dev);
    master->dev.parent = dev;
    spi_master_set_devdata(master, &master[1]);

    return master;
}

EXPORT_SYMBOL_GPL(spi_alloc_master);

#ifdef CONFIG_OF
/**
 * @brief 从设备树读取控制器的片选 GPIO 配置
 *
 * @details 读取 "cs-gpios" 属性个数并与 num_chipselect 取较大者；
 *          属性不存在（0 或 -ENOENT）时直接成功，其他负值作为错误返回；
 *          否则分配 cs_gpios 数组，先全部填 -ENOENT，再逐个解析 GPIO。
 *
 * @param[in,out] master SPI 控制器，cs_gpios 与 num_chipselect 被更新
 *
 * @return 0 表示成功；属性格式错误或内存不足返回负错误码
 */

static int of_spi_register_master(struct spi_master *master)
{
    int                 nb, i, *cs;
    struct device_node *np = master->dev.of_node;

    if (!np) {
        return 0;
    }

    nb                     = of_gpio_named_count(np, "cs-gpios");
    master->num_chipselect = max_t(int, nb, master->num_chipselect);

    /* Return error only for an incorrectly formed cs-gpios property */
    if (nb == 0 || nb == -ENOENT) {
        return 0;
    } else if (nb < 0) {
        return nb;
    }

    cs               = devm_kzalloc(&master->dev, sizeof(int) * master->num_chipselect, GFP_KERNEL);
    master->cs_gpios = cs;

    if (!master->cs_gpios) {
        return -ENOMEM;
    }

    for (i = 0; i < master->num_chipselect; i++) {
        cs[i] = -ENOENT;
    }

    for (i = 0; i < nb; i++) {
        cs[i] = of_get_named_gpio(np, "cs-gpios", i);
    }

    return 0;
}
#else
/**
 * @brief 未启用 CONFIG_OF 时的空实现
 *
 * @param[in] master SPI 控制器（未使用）
 *
 * @return 恒为 0
 */

static int of_spi_register_master(struct spi_master *master)
{
    return 0;
}
#endif

/**
 * @brief 注册一个 SPI 控制器
 *
 * @details 实现要点：
 *          1. 校验父设备与设备树片选配置，num_chipselect 不能为 0；
 *          2. 初始化总线锁、bus_lock_flag 与 xfer_completion；
 *          3. 以 "spi<bus_num>" 为名 device_add；
 *          4. 控制器未自带 transfer 时初始化并启动消息队列；
 *          5. 把控制器挂入 spi_master_list，并为已登记的板级描述创建
 *             设备；
 *          6. 最后从设备树与 ACPI 枚举从设备。
 *
 * @param[in,out] master 由 spi_alloc_master 得到并已初始化的控制器
 *
 * @return 0 表示成功，否则为负错误码
 */
int spi_register_master(struct spi_master *master)
{
    struct device    *dev = master->dev.parent;
    struct boardinfo *bi;
    int               status = -ENODEV;
    /* int          dynamic = 0; */

    if (!dev) {
        return -ENODEV;
    }

    status = of_spi_register_master(master);

    if (status) {
        return status;
    }

    /* even if it's just one always-selected device, there must
     * be at least one chipselect
     */
    if (master->num_chipselect == 0) {
        return -EINVAL;
    }

    spin_lock_init(&master->bus_lock_spinlock);
    mutex_init(&master->bus_lock_mutex);
    master->bus_lock_flag = 0;
    init_completion(&master->xfer_completion);

    /* register the device, then userspace will see it.
     * registration fails if the bus ID is in use.
     */
    dev_set_name(&master->dev, "spi%u", master->bus_num);
    status = device_add(&master->dev);

    if (status < 0) {
        vmm_printf("Failed to add device\n");
        goto done;
    }

    dev_dbg(dev, "registered master %s\n", dev_name(&master->dev));

    /* If we're using a queued driver, start the queue */
    if (master->transfer) {
        dev_info(dev, "master is unqueued, this is deprecated\n");
    } else {
        status = spi_master_initialize_queue(master);

        if (status) {
            vmm_printf("Failed to initialize queue\n");
            device_del(&master->dev);
            goto done;
        }
    }

    mutex_lock(&board_lock);
    list_add_tail(&master->list, &spi_master_list);
    list_for_each_entry(bi, &board_list, list) spi_match_master_to_boardinfo(master, &bi->board_info);
    mutex_unlock(&board_lock);

    /* Register devices from the device tree and ACPI */
    of_register_spi_devices(master);
    acpi_register_spi_devices(master);
done:
    return status;
}

EXPORT_SYMBOL_GPL(spi_register_master);

/**
 * @brief 设备托管资源的释放回调：注销 SPI 控制器
 *
 * @details res 指向保存 master 指针的槽位，取出后调用
 *          spi_unregister_master。
 *
 * @param[in] dev 设备（未使用）
 * @param[in] res 指向 master 指针的资源
 */

static void devm_spi_unregister(struct device *dev, void *res)
{
    spi_unregister_master(*(struct spi_master **)res);
}

/**
 * @brief 注册一个由设备托管的 SPI 控制器
 *
 * @details 先分配资源槽，再调用 spi_register_master；成功则把 master
 *          记入槽位并挂到设备资源列表（设备销毁时自动注销），失败则释放
 *          资源槽。
 *
 * @param[in] dev 管理该控制器的设备
 * @param[in] master 已初始化的控制器
 *
 * @return 0 表示成功，否则为负错误码
 */
int devm_spi_register_master(struct device *dev, struct spi_master *master)
{
    struct spi_master **ptr;
    int                 ret;

    ptr = device_resource_alloc(devm_spi_unregister, sizeof(*ptr), GFP_KERNEL);

    if (!ptr) {
        return -ENOMEM;
    }

    ret = spi_register_master(master);

    if (!ret) {
        *ptr = master;
        device_resource_add(dev, ptr);
    } else {
        device_resource_free(ptr);
    }

    return ret;
}

EXPORT_SYMBOL_GPL(devm_spi_register_master);

/**
 * @brief 设备遍历回调：注销单个 SPI 子设备
 *
 * @details 把 dev 转为 spi_device 后调用 spi_unregister_device。
 *
 * @param[in] dev 待注销的子设备
 * @param[in] null 未使用的上下文参数
 *
 * @return 恒为 0
 */

static int __unregister(struct device *dev, void *null)
{
    spi_unregister_device(to_spi_device(dev));
    return 0;
}

/**
 * @brief 注销 SPI 控制器
 *
 * @details 队列化控制器先销毁消息队列；随后在 board_lock 保护下从
 *          spi_master_list 摘除，遍历 child_list 注销全部子设备，最后
 *          device_unregister 释放控制器设备。
 *
 * @param[in,out] master 待注销的控制器
 */
void spi_unregister_master(struct spi_master *master)
{
    struct device *child = NULL;

    if (master->queued) {
        if (spi_destroy_queue(master)) {
            dev_err(&master->dev, "queue remove failed\n");
        }
    }

    mutex_lock(&board_lock);
    list_del(&master->list);
    mutex_unlock(&board_lock);

    list_for_each_entry(child, &master->dev.child_list, child_head)
    {
        __unregister(child, NULL);
    }
    device_unregister(&master->dev);
}

EXPORT_SYMBOL_GPL(spi_unregister_master);

/**
 * @brief 控制器挂起：停止消息队列
 *
 * @details 非队列化控制器直接返回 0；否则调用 spi_stop_queue 停止队列。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示成功；停止队列失败返回其错误码
 */

int spi_master_suspend(struct spi_master *master)
{
    int ret;

    /* Basically no-ops for non-queued masters */
    if (!master->queued) {
        return 0;
    }

    ret = spi_stop_queue(master);

    if (ret) {
        dev_err(&master->dev, "queue stop failed\n");
    }

    return ret;
}

EXPORT_SYMBOL_GPL(spi_master_suspend);

/**
 * @brief 控制器恢复：重新启动消息队列
 *
 * @details 非队列化控制器直接返回 0；否则调用 spi_start_queue。
 *
 * @param[in,out] master SPI 控制器
 *
 * @return 0 表示成功；启动队列失败返回其错误码
 */

int spi_master_resume(struct spi_master *master)
{
    int ret;

    if (!master->queued) {
        return 0;
    }

    ret = spi_start_queue(master);

    if (ret) {
        dev_err(&master->dev, "queue restart failed\n");
    }

    return ret;
}

EXPORT_SYMBOL_GPL(spi_master_resume);

/**
 * @brief 按总线号匹配控制器的设备回调
 *
 * @details 由 dev 反查 spi_master 并比较 bus_num 与 data 指向的编号。
 *
 * @param[in] dev 候选设备
 * @param[in] data 指向待查找的 bus_num
 *
 * @return 匹配返回 1，否则返回 0
 */

static int __spi_master_match(struct device *dev, void *data)
{
    struct spi_master *m;
    const uint16_t    *bus_num = data;

    m                          = container_of(dev, struct spi_master, dev);
    return m->bus_num == *bus_num;
}

/**
 * @brief 按总线号查找 SPI 控制器
 *
 * @details 在 spi_master_class 中按 bus_num 查找设备，找到后由其反查
 *          master。
 *
 * @param[in] bus_num 控制器总线号
 *
 * @return 找到返回 master 指针（带引用，调用者需释放）；未找到返回 NULL
 */
struct spi_master *spi_busnum_to_master(uint16_t bus_num)
{
    struct device     *dev;
    struct spi_master *master = NULL;

    dev                       = vmm_device_driver_class_find_device(&spi_master_class, &bus_num, __spi_master_match);

    if (dev) {
        master = container_of(dev, struct spi_master, dev);
    }

    /* reference got in class_find_device */
    return master;
}

EXPORT_SYMBOL_GPL(spi_busnum_to_master);

/*-------------------------------------------------------------------------*/

/* Core methods for SPI master protocol drivers.  Some of the
 * other core methods are currently defined as inline functions.
 */

/**
 * @brief 校验并应用 SPI 设备的模式、位宽与时钟设置
 *
 * @details 实现要点：
 *          1. 禁止同时选择 TX（或 RX）的 DUAL 与 QUAD；
 *          2. SPI_3WIRE 模式下禁止任何 DUAL/QUAD 模式；
 *          3. 模式位必须被 master->mode_bits 覆盖，否则返回 -EINVAL；
 *          4. 位宽为 0 时默认 8 位；
 *          5. 调用 master->setup 应用设置，并打印调试信息。
 *
 * @param[in,out] spi 待配置的 SPI 设备
 *
 * @return 0 表示成功；参数不受支持或控制器 setup 失败返回负错误码
 */
int spi_setup(struct spi_device *spi)
{
    unsigned bad_bits;
    int      status = 0;

    /* check mode to prevent that DUAL and QUAD set at the same time
     */
    if (((spi->mode & SPI_TX_DUAL) && (spi->mode & SPI_TX_QUAD)) || ((spi->mode & SPI_RX_DUAL) && (spi->mode & SPI_RX_QUAD))) {
        dev_err(&spi->dev, "setup: can not select dual and quad at the same time\n");
        return -EINVAL;
    }

    /* if it is SPI_3WIRE mode, DUAL and QUAD should be forbidden
     */
    if ((spi->mode & SPI_3WIRE) && (spi->mode & (SPI_TX_DUAL | SPI_TX_QUAD | SPI_RX_DUAL | SPI_RX_QUAD))) {
        return -EINVAL;
    }

    /* help drivers fail *cleanly* when they need options
     * that aren't supported with their current master
     */
    bad_bits = spi->mode & ~spi->master->mode_bits;

    if (bad_bits) {
        dev_err(&spi->dev, "setup: unsupported mode bits %x\n", bad_bits);
        return -EINVAL;
    }

    if (!spi->bits_per_word) {
        spi->bits_per_word = 8;
    }

    if (spi->master->setup) {
        status = spi->master->setup(spi);
    }

    dev_dbg(
        &spi->dev, "setup mode %d, %s%s%s%s%u bits/w, %u Hz max --> %d\n", (int)(spi->mode & (SPI_CPOL | SPI_CPHA)),
        (spi->mode & SPI_CS_HIGH) ? "cs_high, " : "", (spi->mode & SPI_LSB_FIRST) ? "lsb, " : "", (spi->mode & SPI_3WIRE) ? "3wire, " : "",
        (spi->mode & SPI_LOOP) ? "loopback, " : "", spi->bits_per_word, spi->max_speed_hz, status);

    return status;
}

EXPORT_SYMBOL_GPL(spi_setup);

/**
 * @brief 异步传输的公共实现
 *
 * @details 实现要点：
 *          1. 记录 message->spi，校验 transfer 链表非空且提供了 complete
 *             回调，否则返回 -EINVAL；
 *          2. 半双工控制器或 SPI_3WIRE 设备下，禁止同一 transfer 同时带
 *             收发缓冲区，并按 SPI_MASTER_NO_TX/NO_RX 校验方向；
 *          3. 逐条补全 transfer 的默认参数：未指定位宽时取设备位宽，
 *             未指定频率时取设备频率并按控制器上限截断，校验位宽掩码、
 *             控制器最小/最大频率，补全 tx_nbits/rx_nbits 并校验单/双/四
 *             线模式与设备模式是否一致；
 *          4. 把 status 置为 -EINPROGRESS 后交给 master->transfer。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待提交的消息
 *
 * @return 0 表示已提交；参数非法返回 -EINVAL；其余为控制器 transfer 的
 *         返回值
 */

static int __spi_async(struct spi_device *spi, struct spi_message *message)
{
    struct spi_master   *master = spi->master;
    struct spi_transfer *xfer;

    message->spi = spi;

    /* trace_spi_message_submit(message); */

    if (list_empty(&message->transfers)) {
        return -EINVAL;
    }

    if (!message->complete) {
        return -EINVAL;
    }

    /* Half-duplex links include original MicroWire, and ones with
     * only one data pin like SPI_3WIRE (switches direction) or where
     * either MOSI or MISO is missing.  They can also be caused by
     * software limitations.
     */
    if ((master->flags & SPI_MASTER_HALF_DUPLEX) || (spi->mode & SPI_3WIRE)) {
        unsigned flags = master->flags;

        list_for_each_entry(xfer, &message->transfers, transfer_list)
        {
            if (xfer->rx_buf && xfer->tx_buf) {
                return -EINVAL;
            }

            if ((flags & SPI_MASTER_NO_TX) && xfer->tx_buf) {
                return -EINVAL;
            }

            if ((flags & SPI_MASTER_NO_RX) && xfer->rx_buf) {
                return -EINVAL;
            }
        }
    }

    /**
     * Set transfer bits_per_word and max speed as spi device default if
     * it is not set for this transfer.
     * Set transfer tx_nbits and rx_nbits as single transfer default
     * (SPI_NBITS_SINGLE) if it is not set for this transfer.
     */
    list_for_each_entry(xfer, &message->transfers, transfer_list)
    {
        message->frame_length += xfer->len;

        if (!xfer->bits_per_word) {
            xfer->bits_per_word = spi->bits_per_word;
        }

        if (!xfer->speed_hz) {
            xfer->speed_hz = spi->max_speed_hz;

            if (master->max_speed_hz && xfer->speed_hz > master->max_speed_hz) {
                xfer->speed_hz = master->max_speed_hz;
            }
        }

        if (master->bits_per_word_mask) {
            /* Only 32 bits fit in the mask */
            if (xfer->bits_per_word > 32) {
                return -EINVAL;
            }

            if (!(master->bits_per_word_mask & BIT(xfer->bits_per_word - 1))) {
                return -EINVAL;
            }
        }

        if (xfer->speed_hz && master->min_speed_hz && xfer->speed_hz < master->min_speed_hz) {
            return -EINVAL;
        }

        if (xfer->speed_hz && master->max_speed_hz && xfer->speed_hz > master->max_speed_hz) {
            return -EINVAL;
        }

        if (xfer->tx_buf && !xfer->tx_nbits) {
            xfer->tx_nbits = SPI_NBITS_SINGLE;
        }

        if (xfer->rx_buf && !xfer->rx_nbits) {
            xfer->rx_nbits = SPI_NBITS_SINGLE;
        }

        /* check transfer tx/rx_nbits:
         * 1. keep the value is not out of single, dual and quad
         * 2. keep tx/rx_nbits is contained by mode in spi_device
         * 3. if SPI_3WIRE, tx/rx_nbits should be in single
         */
        if (xfer->tx_buf) {
            if (xfer->tx_nbits != SPI_NBITS_SINGLE && xfer->tx_nbits != SPI_NBITS_DUAL && xfer->tx_nbits != SPI_NBITS_QUAD) {
                return -EINVAL;
            }

            if ((xfer->tx_nbits == SPI_NBITS_DUAL) && !(spi->mode & (SPI_TX_DUAL | SPI_TX_QUAD))) {
                return -EINVAL;
            }

            if ((xfer->tx_nbits == SPI_NBITS_QUAD) && !(spi->mode & SPI_TX_QUAD)) {
                return -EINVAL;
            }

            if ((spi->mode & SPI_3WIRE) && (xfer->tx_nbits != SPI_NBITS_SINGLE)) {
                return -EINVAL;
            }
        }

        /* check transfer rx_nbits */
        if (xfer->rx_buf) {
            if (xfer->rx_nbits != SPI_NBITS_SINGLE && xfer->rx_nbits != SPI_NBITS_DUAL && xfer->rx_nbits != SPI_NBITS_QUAD) {
                return -EINVAL;
            }

            if ((xfer->rx_nbits == SPI_NBITS_DUAL) && !(spi->mode & (SPI_RX_DUAL | SPI_RX_QUAD))) {
                return -EINVAL;
            }

            if ((xfer->rx_nbits == SPI_NBITS_QUAD) && !(spi->mode & SPI_RX_QUAD)) {
                return -EINVAL;
            }

            if ((spi->mode & SPI_3WIRE) && (xfer->rx_nbits != SPI_NBITS_SINGLE)) {
                return -EINVAL;
            }
        }
    }

    message->status = -EINPROGRESS;
    return master->transfer(spi, message);
}

/**
 * @brief 提交一条异步 SPI 消息
 *
 * @details 在 bus_lock_spinlock 保护下检查总线是否被独占：已加锁则返回
 *          -EBUSY，否则调用 __spi_async 提交。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待提交消息，必须提供 complete 回调
 *
 * @return 0 表示已提交；总线被独占返回 -EBUSY；其余为提交错误码
 */
int spi_async(struct spi_device *spi, struct spi_message *message)
{
    struct spi_master *master = spi->master;
    int                ret;
    uint64_t           flags;

    spin_lock_irq_save(&master->bus_lock_spinlock, flags);

    if (master->bus_lock_flag) {
        ret = -EBUSY;
    } else {
        ret = __spi_async(spi, message);
    }

    spin_unlock_irq_restore(&master->bus_lock_spinlock, flags);

    return ret;
}

EXPORT_SYMBOL_GPL(spi_async);

/**
 * @brief 在已持有总线独占锁的前提下提交异步消息
 *
 * @details 在 bus_lock_spinlock 保护下直接调用 __spi_async，不检查
 *          bus_lock_flag，供 spi_sync_locked 等已加锁的调用者使用。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待提交消息
 *
 * @return 提交结果，0 表示成功
 */
int spi_async_locked(struct spi_device *spi, struct spi_message *message)
{
    struct spi_master *master = spi->master;
    int                ret;
    uint64_t           flags;

    spin_lock_irq_save(&master->bus_lock_spinlock, flags);

    ret = __spi_async(spi, message);

    spin_unlock_irq_restore(&master->bus_lock_spinlock, flags);

    return ret;
}

EXPORT_SYMBOL_GPL(spi_async_locked);

/*-------------------------------------------------------------------------*/

/**
 * @brief spi_message 的完成回调，唤醒同步等待者
 *
 * @param[in] arg 指向等待用的完成量
 */

static void spi_complete(void *arg)
{
    complete(arg);
}

/**
 * @brief 同步传输的公共实现
 *
 * @details 在栈上声明完成量并挂到 message 的 complete/context；未持有总线
 *          锁时先获取 bus_lock_mutex，随后调用 spi_async_locked 提交，
 *          再释放互斥锁；提交成功后阻塞等待完成量并取出 message->status。
 *          返回前清除 message->context。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待执行消息
 * @param[in] bus_locked 非 0 表示调用者已持有总线锁，跳过互斥锁操作
 *
 * @return 0 表示成功，否则为错误码
 */

static int __spi_sync(struct spi_device *spi, struct spi_message *message, int bus_locked)
{
    DECLARE_COMPLETION(done);
    int                status;
    struct spi_master *master = spi->master;

    message->complete         = spi_complete;
    message->context          = &done;

    if (!bus_locked) {
        mutex_lock(&master->bus_lock_mutex);
    }

    status = spi_async_locked(spi, message);

    if (!bus_locked) {
        mutex_unlock(&master->bus_lock_mutex);
    }

    if (status == 0) {
        wait_for_completion(&done);
        status = message->status;
    }

    message->context = NULL;
    return status;
}

/**
 * @brief 同步（阻塞）执行一条 SPI 消息
 *
 * @details 以未加锁方式调用 __spi_sync，内部会获取总线互斥锁并等待传输
 *          完成。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待执行消息
 *
 * @return 0 表示成功，否则为错误码
 */
int spi_sync(struct spi_device *spi, struct spi_message *message)
{
    return __spi_sync(spi, message, 0);
}

EXPORT_SYMBOL_GPL(spi_sync);

/**
 * @brief 在已独占总线的前提下同步执行一条 SPI 消息
 *
 * @details 以加锁方式调用 __spi_sync，调用前必须先执行 spi_bus_lock，
 *          结束后用 spi_bus_unlock 释放。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in,out] message 待执行消息
 *
 * @return 0 表示成功，否则为错误码
 */
int spi_sync_locked(struct spi_device *spi, struct spi_message *message)
{
    return __spi_sync(spi, message, 1);
}

EXPORT_SYMBOL_GPL(spi_sync_locked);

/**
 * @brief 获取 SPI 总线的独占锁
 *
 * @details 先获取 bus_lock_mutex（持有到 spi_bus_unlock 为止），再在
 *          bus_lock_spinlock 保护下置 bus_lock_flag，使 spi_async 在锁
 *          释放前返回 -EBUSY。
 *
 * @param[in,out] master 要独占的 SPI 控制器
 *
 * @return 恒为 0
 */
int spi_bus_lock(struct spi_master *master)
{
    uint64_t flags;

    mutex_lock(&master->bus_lock_mutex);

    spin_lock_irq_save(&master->bus_lock_spinlock, flags);
    master->bus_lock_flag = 1;
    spin_unlock_irq_restore(&master->bus_lock_spinlock, flags);

    /* mutex remains locked until spi_bus_unlock is called */

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bus_lock);

/**
 * @brief 释放 SPI 总线的独占锁
 *
 * @details 清除 bus_lock_flag 并释放 bus_lock_mutex。
 *
 * @param[in,out] master 已独占的 SPI 控制器
 *
 * @return 恒为 0
 */
int spi_bus_unlock(struct spi_master *master)
{
    master->bus_lock_flag = 0;

    mutex_unlock(&master->bus_lock_mutex);

    return 0;
}

EXPORT_SYMBOL_GPL(spi_bus_unlock);

/* portable code must never pass more than 32 bytes */
#define SPI_BUFSIZ 32

static uint8_t *buf;

/**
 * @brief 先写后读的半双工同步传输
 *
 * @details 实现要点：
 *          1. 总长度不超过 SPI_BUFSIZ 且能拿到静态锁时使用全局 buf，
 *             否则另行分配带 GFP_DMA 的临时缓冲区；
 *          2. 构造最多两条 transfer（写与读），把 txbuf 复制进缓冲区，
 *             接收缓冲紧接在其后；
 *          3. 调用 spi_sync 执行，成功后把接收数据复制到 rxbuf；
 *          4. 使用静态缓冲区时释放静态锁，否则释放临时缓冲区。
 *
 * @param[in] spi 目标 SPI 设备
 * @param[in] txbuf 待发送数据，可为 NULL（n_tx 为 0 时）
 * @param[in] n_tx 发送字节数
 * @param[out] rxbuf 接收缓冲区
 * @param[in] n_rx 接收字节数
 *
 * @return 0 表示成功；内存不足返回 -ENOMEM；其余为传输错误码
 */
int spi_write_then_read(struct spi_device *spi, const void *txbuf, unsigned n_tx, void *rxbuf, unsigned n_rx)
{
    static DEFINE_MUTEX(lock);

    int                 status;
    struct spi_message  message;
    struct spi_transfer x[2];
    uint8_t            *local_buf;

    /* Use preallocated DMA-safe buffer if we can.  We can't avoid
     * copying here, (as a pure convenience thing), but we can
     * keep heap costs out of the hot path unless someone else is
     * using the pre-allocated buffer or the transfer is too large.
     */
    if ((n_tx + n_rx) > SPI_BUFSIZ || !mutex_trylock(&lock)) {
        local_buf = kmalloc(max((unsigned)SPI_BUFSIZ, n_tx + n_rx), GFP_KERNEL | GFP_DMA);

        if (!local_buf) {
            return -ENOMEM;
        }
    } else {
        local_buf = buf;
    }

    spi_message_init(&message);
    memset(x, 0, sizeof(x));

    if (n_tx) {
        x[0].len = n_tx;
        spi_message_add_tail(&x[0], &message);
    }

    if (n_rx) {
        x[1].len = n_rx;
        spi_message_add_tail(&x[1], &message);
    }

    memcpy(local_buf, txbuf, n_tx);
    x[0].tx_buf = local_buf;
    x[1].rx_buf = local_buf + n_tx;

    /* do the i/o */
    status      = spi_sync(spi, &message);

    if (status == 0) {
        memcpy(rxbuf, x[1].rx_buf, n_rx);
    }

    if (x[0].tx_buf == buf) {
        mutex_unlock(&lock);
    } else {
        kfree(local_buf);
    }

    return status;
}

EXPORT_SYMBOL_GPL(spi_write_then_read);

/**
 * @brief SPI 核心子系统初始化
 *
 * @details 分配 SPI_BUFSIZ 字节的全局 DMA 安全缓冲区，注册 spi_bus_type
 *          总线与 spi_master_class 类；任一步失败都会回退已完成的动作。
 *
 * @return 0 表示成功，否则为负错误码
 */

static int __init spi_init(void)
{
    int status;

    buf = kmalloc(SPI_BUFSIZ, GFP_KERNEL);

    if (!buf) {
        status = -ENOMEM;
        goto err0;
    }

    status = bus_register(&spi_bus_type);

    if (status < 0) {
        goto err1;
    }

    status = class_register(&spi_master_class);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (status < 0) {
        goto err2;
    }

    return 0;

err2:
    bus_unregister(&spi_bus_type);
err1:
    kfree(buf);
    buf = NULL;
err0:
    return status;
}

/* board_info is normally registered in arch_initcall(),
 * but even essential drivers wait till later
 *
 * REVISIT only boardinfo really needs static linking. the rest (device and
 * driver registration) _could_ be dynamically linked (modular) ... costs
 * include needing to have boardinfo data structures be much more public.
 */
#if 0
postcore_initcall(spi_init);
#endif

VMM_DECLARE_MODULE("SPI master driver", "Jimmy Durand Wesolowski", "GPL", SPI_IPRIORITY, spi_init, NULL);
