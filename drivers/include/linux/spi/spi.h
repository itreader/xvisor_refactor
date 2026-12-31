/**
 * @file drivers/include/linux/spi/spi.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 include/linux/spi/spi.h
 *
 * Copyright (C) 2005 David Brownell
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
 * @file spi.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief SPI driver header
 */

#ifndef __LINUX_SPI_H
#define __LINUX_SPI_H

#include <linux/completion.h>
#include <linux/device.h>
#include <linux/kthread.h>
#include <linux/mod_devicetable.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>

/* Xvisor module init priority level */
#define SPI_IPRIORITY 1

/*
 * INTERFACES between SPI master-side drivers and SPI infrastructure.
 * (There's no SPI slave support for Linux yet...)
 */
extern struct bus_type spi_bus_type;

/**
 * @struct spi_device
 * @brief 主侧代理，代表一个挂在某个 master 上的 SPI 从设备
 *
 * - dev：设备模型对该设备的表示
 * - master：该设备所使用的 SPI 控制器
 * - max_speed_hz：本芯片在本板上的最高时钟频率，设备驱动可修改；
 *   每次传输可用 spi_transfer.speed_hz 覆盖此值
 * - chip_select：片选编号，用于区分同一 master 下的不同芯片
 * - mode：SPI 模式，决定数据如何被时钟采样与移出，设备驱动可修改；
 *   片选的"低有效"默认值可用 SPI_CS_HIGH 覆盖，每个字的"MSB 优先"默认值
 *   可用 SPI_LSB_FIRST 覆盖
 * - bits_per_word：一次传输由一个或多个字组成，字长如 8 或 12 位；
 *   内存中的字长取 2 的幂字节数（例如 20 位采样用 32 位存放）；
 *   设备驱动可修改，或保留默认 0 表示协议字就是 8 位字节；
 *   每次传输可用 spi_transfer.bits_per_word 覆盖此值
 * - irq：负值，或传给 request_irq() 用于接收本设备中断的号码
 * - controller_state：控制器的运行时状态
 * - controller_data：与板相关的控制器定义，例如 FIFO 初始化参数，
 *   来自 board_info.controller_data
 * - modalias：本设备所用驱动的名字或其别名；出现在 sysfs 的 modalias
 *   属性中，也用于驱动冷插拔与热插拔的 uevent
 * - cs_gpio：片选线的 GPIO 编号（可选，不使用 GPIO 线时为 -ENOENT）
 *
 * 一个 spi_device 用于在 SPI 从设备（通常是独立芯片）与 CPU 内存之间交换数据。
 *
 * 在 dev 中，platform_data 用于保存关于该设备的信息，这些信息对设备的协议
 * 驱动有意义而对控制器无意义。一个例子是某个功能略有差异的芯片型号的标识；
 * 另一个例子是本板如何连接该芯片引脚的信息。
 */
struct spi_device {
    struct device      dev;
    struct spi_master *master;
    uint32_t           max_speed_hz;
    uint8_t            chip_select;
    uint16_t           mode;
#define SPI_CPHA      0x01    /* clock phase */
#define SPI_CPOL      0x02    /* clock polarity */
#define SPI_MODE_0    (0 | 0) /* (original MicroWire) */
#define SPI_MODE_1    (0 | SPI_CPHA)
#define SPI_MODE_2    (SPI_CPOL | 0)
#define SPI_MODE_3    (SPI_CPOL | SPI_CPHA)
#define SPI_CS_HIGH   0x04  /* chipselect active high? */
#define SPI_LSB_FIRST 0x08  /* per-word bits-on-wire */
#define SPI_3WIRE     0x10  /* SI/SO signals shared */
#define SPI_LOOP      0x20  /* loopback mode */
#define SPI_NO_CS     0x40  /* 1 dev/bus, no chipselect */
#define SPI_READY     0x80  /* slave pulls low to pause */
#define SPI_TX_DUAL   0x100 /* transmit with 2 wires */
#define SPI_TX_QUAD   0x200 /* transmit with 4 wires */
#define SPI_RX_DUAL   0x400 /* receive with 2 wires */
#define SPI_RX_QUAD   0x800 /* receive with 4 wires */
    uint8_t bits_per_word;
    int     irq;
    void   *controller_state;
    void   *controller_data;
    char    modalias[SPI_NAME_SIZE];
    int     cs_gpio; /* chip select gpio */

    /*
     * likely need more hooks for more protocol options affecting how
     * the controller talks to each chip, like:
     *  - memory packing (12 bit samples into low bits, others zeroed)
     *  - priority
     *  - drop chipselect after each word
     *  - chipselect delays
     *  - ...
     */
};

/**
 * @brief 由通用 device 指针取得对应的 spi_device
 *
 * dev 为空时返回 NULL，否则用 container_of 从 dev 成员反推出外层 spi_device。
 *
 * @param[in] dev 指向 struct device 的指针，通常是 spi_device.dev
 * @return 对应的 spi_device，dev 为空时返回 NULL
 */
static inline struct spi_device *to_spi_device(struct device *dev)
{
    return dev ? container_of(dev, struct spi_device, dev) : NULL;
}

/* most drivers won't need to care about device refcounting */
/**
 * @brief 增加 spi_device 的引用计数
 *
 * 仅当 spi 非空且 get_device() 成功递增底层 device 引用时才返回。
 *
 * @param[in] spi 目标 spi_device
 * @return 递增成功返回 spi 自身，spi 为空或递增失败返回 NULL
 */
static inline struct spi_device *spi_dev_get(struct spi_device *spi)
{
    return (spi && get_device(&spi->dev)) ? spi : NULL;
}

/**
 * @brief 释放 spi_device 的一个引用
 *
 * spi 非空时对底层 device 调用 put_device()，引用归零会触发设备的注销清理。
 *
 * @param[in] spi 目标 spi_device，为空时不做任何事
 */
static inline void spi_dev_put(struct spi_device *spi)
{
    if (spi) {
        put_device(&spi->dev);
    }
}

/* ctldata is for the bus_master driver's runtime state */
/**
 * @brief 取回总线驱动挂在设备上的运行时状态
 *
 * 直接返回 spi_device.controller_state，不做 NULL 检查。
 *
 * @param[in] spi 目标 spi_device
 * @return controller_state 指针
 */
static inline void *spi_get_ctldata(struct spi_device *spi)
{
    return spi->controller_state;
}

/**
 * @brief 保存总线驱动挂在设备上的运行时状态
 *
 * 把 state 写入 spi_device.controller_state，供后续 spi_get_ctldata() 取回。
 *
 * @param[in] spi   目标 spi_device
 * @param[in] state 要保存的控制器运行时状态指针
 */
static inline void spi_set_ctldata(struct spi_device *spi, void *state)
{
    spi->controller_state = state;
}

/* device driver data */

/**
 * @brief 为 spi_device 绑定驱动私有数据
 *
 * 透传到 dev_set_drvdata()，数据挂在 spi_device.dev 上。
 *
 * @param[in] spi  目标 spi_device
 * @param[in] data 驱动私有数据指针
 */
static inline void spi_set_drvdata(struct spi_device *spi, void *data)
{
    dev_set_drvdata(&spi->dev, data);
}

/**
 * @brief 取回 spi_device 上绑定的驱动私有数据
 *
 * 透传到 dev_get_drvdata()，从 spi_device.dev 读取。
 *
 * @param[in] spi 目标 spi_device
 * @return 此前用 spi_set_drvdata() 保存的私有数据指针
 */
static inline void *spi_get_drvdata(struct spi_device *spi)
{
    return dev_get_drvdata(&spi->dev);
}

struct spi_message;
struct spi_transfer;

/**
 * @struct spi_driver
 * @brief 主侧的"协议"驱动
 *
 * - id_table：本驱动支持的 SPI 设备列表
 * - probe：把本驱动绑定到 spi_device 上；驱动可据此确认设备确实存在，
 *   并配置那些系统初始配置阶段不需要、此时才需确定的特性（如 bits_per_word）
 * - remove：把本驱动从 spi_device 上解绑
 * - shutdown：系统状态切换（关机/停机、kexec 等）期间使用的标准 shutdown 回调
 * - suspend：系统状态切换期间使用的标准 suspend 回调
 * - resume：系统状态切换期间使用的标准 resume 回调
 * - driver：SPI 设备驱动应初始化该结构的 name 与 owner 字段
 *
 * 这代表一类通过 SPI 消息与链路另一端硬件交互的设备驱动，称为"协议"驱动
 * 是因为它经由消息工作，而不是直接操作 SPI 硬件（底层 SPI 控制器驱动正是为
 * 了传递这些消息才去操作硬件的）。这类协议由所支持设备的规格书定义。
 *
 * 通常这些设备协议代表驱动所支持的最低层接口，其上还会支持更高层接口，例如
 * MTD、网络、MMC、RTC、文件系统字符设备节点与硬件监控等框架。
 */
struct spi_driver {
    const struct spi_device_id *id_table;
    int (*probe)(struct spi_device *spi);
    int (*remove)(struct spi_device *spi);
    void (*shutdown)(struct spi_device *spi);
    int (*suspend)(struct spi_device *spi, pm_message_t mesg);
    int (*resume)(struct spi_device *spi);
    struct device_driver driver;
};

/**
 * @brief 由通用 device_driver 指针取得对应的 spi_driver
 *
 * drv 为空时返回 NULL，否则用 container_of 从 driver 成员反推出外层 spi_driver。
 *
 * @param[in] drv 指向 struct device_driver 的指针，通常是 spi_driver.driver
 * @return 对应的 spi_driver，drv 为空时返回 NULL
 */
static inline struct spi_driver *to_spi_driver(struct device_driver *drv)
{
    return drv ? container_of(drv, struct spi_driver, driver) : NULL;
}

extern int spi_register_driver(struct spi_driver *sdrv);

/**
 * @brief 注销 SPI 驱动，是 spi_register_driver() 的逆操作
 *
 * sdrv 非空时对 &sdrv->driver 调用 driver_unregister()。可睡眠上下文调用。
 *
 * @param[in] sdrv 要注销的驱动
 */
static inline void spi_unregister_driver(struct spi_driver *sdrv)
{
    if (sdrv) {
        driver_unregister(&sdrv->driver);
    }
}

#if 0
/**
 * module_spi_driver() - Helper macro for registering a SPI driver
 * @__spi_driver: spi_driver struct
 *
 * Helper macro for SPI drivers which do not do anything special in module
 * init/exit. This eliminates a lot of boilerplate. Each module may only
 * use this macro once, and calling it replaces module_init() and module_exit()
 */
#define module_spi_driver(__spi_driver) module_driver(__spi_driver, spi_register_driver, spi_unregister_driver)
#endif

/**
 * @struct spi_master
 * @brief 与 SPI 主控制器交互的接口
 *
 * - dev：本驱动的 device 接口
 * - list：与全局 spi_master 链表相连的链点
 * - bus_num：板级（常常也是 SoC 级）的控制器编号
 * - num_chipselect：片选用于区分各个 SPI 从设备，编号从 0 到 num_chipselect；
 *   每个从设备有一根片选线，但常见的是并非每根片选都接了从设备
 * - dma_alignment：控制器对 DMA 缓冲区对齐的约束
 * - mode_bits：本控制器驱动能理解的 spi_device.mode 标志位
 * - bits_per_word_mask：指示驱动支持哪些 bits_per_word 值的掩码；第 n 位表示
 *   支持 bits_per_word 为 n+1。设置后 SPI 核心会拒绝带不受支持 bits_per_word
 *   的传输；未设置则忽略此值，校验完全交给具体驱动
 * - min_speed_hz：支持的最低传输速率
 * - max_speed_hz：支持的最高传输速率
 * - flags：与本驱动相关的其它约束
 * - bus_lock_spinlock：SPI 总线加锁用的自旋锁
 * - bus_lock_mutex：SPI 总线加锁用的互斥锁
 * - bus_lock_flag：指示 SPI 总线已被独占锁定
 * - setup：更新某设备的 SPI 控制器所用的设备模式与时钟记录，协议代码可调用它；
 *   若请求了无法识别或不受支持的模式则必须失败；除非该设备上尚有挂起的传输，
 *   否则调用总是安全的
 * - transfer：把一条消息加入控制器的传输队列
 * - cleanup：释放控制器专有状态
 * - queued：本 master 是否提供内部消息队列
 * - worker：消息泵的工作队列结构
 * - worker_task：消息泵工作线程对应的 task 指针
 * - pump_messages：把消息泵上的工作排入调度的工作项
 * - queue_lock：同步访问消息队列的自旋锁
 * - queue：消息队列
 * - cur_msg：当前正在传输的消息
 * - cur_msg_prepared：表示已对当前在传消息调用过 spi_prepare_message()
 * - xfer_completion：由核心的 transfer_one_message() 使用
 * - busy：消息泵是否正忙
 * - running：消息泵是否在运行
 * - rt：本队列是否被设置为以实时任务运行
 * - auto_runtime_pm：核心应在硬件已就绪期间持有运行时 PM 引用，
 *   并使用 spi_device 的父设备来做这件事
 * - prepare_transfer_hardware：即将有消息到达队列，子系统据此请求驱动准备传输硬件
 * - transfer_one_message：子系统调用驱动传输单条消息，其间到来的消息先排队；
 *   驱动完成该消息后必须调用 spi_finalize_current_message()，子系统才能发起下一次传输
 * - unprepare_transfer_hardware：当前队列上已无消息，子系统据此通知驱动可以让硬件松弛
 * - set_cs：置起或放下片选，true 表示置起；可能在中断上下文中被调用
 * - prepare_message：让控制器准备传输单条消息，例如做 DMA 映射；在线程上下文中调用
 * - transfer_one：传输单个 spi_transfer；驱动完成该传输后必须调用
 *   spi_finalize_current_transfer()，子系统才能发起下一次传输
 * - unprepare_message：撤销 prepare_message() 所做的一切工作
 * - cs_gpios：用作片选线的 GPIO 数组，每个 CS 一个；对于不由 GPIO 而是由 SPI
 *   控制器自身驱动的片选线，对应元素可为 -ENOENT
 *
 * 每个 SPI 主控制器可与一个或多个 spi_device 子设备通信。这些子设备构成一条
 * 小总线，共享 MOSI、MISO 与 SCK 信号，但不共享片选信号。每个设备可被配置成
 * 使用不同的时钟频率，因为这些共享信号在芯片未被选中时是被忽略的。
 *
 * SPI 控制器的驱动通过一条 spi_message 事务队列来管理对这些设备的访问，在 CPU
 * 内存与 SPI 从设备之间复制数据。对每条入队的消息，它在事务完成时调用该消息的
 * 完成回调。
 */
struct spi_master {
    struct device dev;

    list_head_t list;

    /* other than negative (== assign one dynamically), bus_num is fully
     * board-specific.  usually that simplifies to being SOC-specific.
     * example:  one SOC has three SPI controllers, numbered 0..2,
     * and one board's schematics might show it using SPI-2.  software
     * would normally use bus_num=2 for that controller.
     */
    int16_t bus_num;

    /* chipselects will be integral to many controllers; some others
     * might use board-specific GPIOs.
     */
    uint16_t num_chipselect;

    /* some SPI controllers pose alignment requirements on DMAable
     * buffers; let protocol drivers know about these requirements.
     */
    uint16_t dma_alignment;

    /* spi_device.mode flags understood by this controller driver */
    uint16_t mode_bits;

    /* bitmask of supported bits_per_word for transfers */
    uint32_t bits_per_word_mask;
#define SPI_BPW_MASK(bits)           BIT((bits) - 1)
#define SPI_BIT_MASK(bits)           (((bits) == 32) ? ~0U : (BIT(bits) - 1))
#define SPI_BPW_RANGE_MASK(min, max) (SPI_BIT_MASK(max) - SPI_BIT_MASK(min - 1))

    /* limits on transfer speed */
    uint32_t min_speed_hz;
    uint32_t max_speed_hz;

    /* other constraints relevant to this driver */
    uint16_t flags;
#define SPI_MASTER_HALF_DUPLEX BIT(0) /* can't do full duplex */
#define SPI_MASTER_NO_RX       BIT(1) /* can't do buffer read */
#define SPI_MASTER_NO_TX       BIT(2) /* can't do buffer write */

    /* lock and mutex for SPI bus locking */
    spinlock_t   bus_lock_spinlock;
    struct mutex bus_lock_mutex;

    /* flag indicating that the SPI bus is locked for exclusive use */
    bool bus_lock_flag;

    /* Setup mode and clock, etc (spi driver may call many times).
     *
     * IMPORTANT:  this may be called when transfers to another
     * device are active.  DO NOT UPDATE SHARED REGISTERS in ways
     * which could break those transfers.
     */
    int (*setup)(struct spi_device *spi);

    /* bidirectional bulk transfers
     *
     * + The transfer() method may not sleep; its main role is
     *   just to add the message to the queue.
     * + For now there's no remove-from-queue operation, or
     *   any other request management
     * + To a given spi_device, message queueing is pure fifo
     *
     * + The master's main job is to process its message queue,
     *   selecting a chip then transferring data
     * + If there are multiple spi_device children, the i/o queue
     *   arbitration algorithm is unspecified (round robin, fifo,
     *   priority, reservations, preemption, etc)
     *
     * + Chipselect stays active during the entire message
     *   (unless modified by spi_transfer.cs_change != 0).
     * + The message transfers use clock and SPI mode parameters
     *   previously established by setup() for this device
     */
    int (*transfer)(struct spi_device *spi, struct spi_message *mesg);

    /* called on release() to free memory provided by spi_master */
    void (*cleanup)(struct spi_device *spi);

    /*
     * These hooks are for drivers that want to use the generic
     * master transfer queueing mechanism. If these are used, the
     * transfer() function above must NOT be specified by the driver.
     * Over time we expect SPI drivers to be phased over to this API.
     */
    bool queued;
#if 0
    struct kthread_worker       kworker;
    struct task_struct      *kworker_task;
    struct kthread_work     pump_messages;
#else
    struct vmm_workqueue *worker;
    vmm_work_t            pump_messages;
#endif
    spinlock_t          queue_lock;
    list_head_t         queue;
    struct spi_message *cur_msg;
    bool                busy;
    bool                running;
    bool                rt;
    bool                auto_runtime_pm;
    bool                cur_msg_prepared;
    struct completion   xfer_completion;

    int (*prepare_transfer_hardware)(struct spi_master *master);
    int (*transfer_one_message)(struct spi_master *master, struct spi_message *mesg);
    int (*unprepare_transfer_hardware)(struct spi_master *master);
    int (*prepare_message)(struct spi_master *master, struct spi_message *message);
    int (*unprepare_message)(struct spi_master *master, struct spi_message *message);

    /*
     * These hooks are for drivers that use a generic implementation
     * of transfer_one_message() provied by the core.
     */
    void (*set_cs)(struct spi_device *spi, bool enable);
    int (*transfer_one)(struct spi_master *master, struct spi_device *spi, struct spi_transfer *transfer);

    /* gpio chip select */
    int *cs_gpios;
};

/**
 * @brief 取回 master 的 dev 上绑定的驱动私有数据
 *
 * 透传到 dev_get_drvdata()，从 spi_master.dev 读取。
 *
 * @param[in] master 目标 spi_master
 * @return dev_set_drvdata() 此前保存的私有数据指针
 */
static inline void *spi_master_get_devdata(struct spi_master *master)
{
    return dev_get_drvdata(&master->dev);
}

/**
 * @brief 为 master 的 dev 绑定驱动私有数据
 *
 * 透传到 dev_set_drvdata()，数据挂在 spi_master.dev 上。
 *
 * @param[in] master 目标 spi_master
 * @param[in] data   驱动私有数据指针
 */
static inline void spi_master_set_devdata(struct spi_master *master, void *data)
{
    dev_set_drvdata(&master->dev, data);
}

/**
 * @brief 增加 spi_master 的引用计数
 *
 * master 为空时直接返回 NULL；否则对底层 device 调用 get_device() 后返回 master。
 *
 * @param[in] master 目标 spi_master
 * @return master 自身；传入 NULL 时返回 NULL
 */
static inline struct spi_master *spi_master_get(struct spi_master *master)
{
    if (!master) {
        return NULL;
    }

    get_device(&master->dev);
    return master;
}

/**
 * @brief 释放 spi_master 的一个引用
 *
 * master 非空时对底层 device 调用 put_device()。
 *
 * @param[in] master 目标 spi_master，为空时不做任何事
 */
static inline void spi_master_put(struct spi_master *master)
{
    if (master) {
        put_device(&master->dev);
    }
}

/* PM calls that need to be issued by the driver */
extern int spi_master_suspend(struct spi_master *master);
extern int spi_master_resume(struct spi_master *master);

/* Calls the driver make to interact with the message queue */
extern struct spi_message *spi_get_next_queued_message(struct spi_master *master);
extern void                spi_finalize_current_message(struct spi_master *master);
extern void                spi_finalize_current_transfer(struct spi_master *master);

/* the spi driver core manages memory for the spi_master classdev */
extern struct spi_master *spi_alloc_master(struct device *host, unsigned size);

extern int  spi_register_master(struct spi_master *master);
extern int  devm_spi_register_master(struct device *dev, struct spi_master *master);
extern void spi_unregister_master(struct spi_master *master);

extern struct spi_master *spi_busnum_to_master(uint16_t busnum);

/*---------------------------------------------------------------------------*/

/*
 * I/O INTERFACE between SPI controller and protocol drivers
 *
 * Protocol drivers use a queue of spi_messages, each transferring data
 * between the controller and memory buffers.
 *
 * The spi_messages themselves consist of a series of read+write transfer
 * segments.  Those segments always read the same number of bits as they
 * write; but one or the other is easily ignored by passing a null buffer
 * pointer.  (This is unlike most types of I/O API, because SPI hardware
 * is full duplex.)
 *
 * NOTE:  Allocation of spi_transfer and spi_message memory is entirely
 * up to the protocol driver, which guarantees the integrity of both (as
 * well as the data buffers) for as long as the message is queued.
 */

/**
 * @struct spi_transfer
 * @brief 一对读/写缓冲区，代表 SPI 消息中的一个传输段
 *
 * - tx_buf：要写出的数据（dma 安全的内存）或 NULL
 * - rx_buf：要读入的数据（dma 安全的内存）或 NULL
 * - tx_dma：当 spi_message.is_dma_mapped 为真时 tx_buf 的 DMA 地址
 * - rx_dma：当 spi_message.is_dma_mapped 为真时 rx_buf 的 DMA 地址
 * - tx_nbits：写方向使用的位宽；为 0 时使用默认值（SPI_NBITS_SINGLE）
 * - rx_nbits：读方向使用的位宽；为 0 时使用默认值（SPI_NBITS_SINGLE）
 * - len：rx 与 tx 缓冲区的长度（按字节计）
 * - speed_hz：本次传输选用不同于设备默认的速率；为 0 时使用来自 spi_device 的默认值
 * - bits_per_word：本次传输选用不同于设备默认的位宽；为 0 时使用来自 spi_device 的默认值
 * - cs_change：影响本次传输结束后的片选状态
 * - delay_usecs：本次传输结束后、（可选地）改变片选状态之前、以及开始下一次传输或
 *   结束整条 spi_message 之前要延迟的微秒数
 * - transfer_list：各传输段经由 spi_message.transfers 串接成序列
 *
 * SPI 传输总是写出与读入相同数目的字节。协议驱动应当总是提供 rx_buf 和/或
 * tx_buf。某些情况下它们还可提供所传输数据的 DMA 地址；当底层驱动使用 DMA 时，
 * 这样可减少开销。
 *
 * 若发送缓冲区为空，则在填充 rx_buf 时会移出零；若接收缓冲区为空，则移入的数据
 * 会被丢弃。只移出（或移入）len 个字节。移出不足一个字是错误（例如在字长为 16 或
 * 20 位时移出 3 个字节：前者每字 2 字节，后者每字 4 字节）。
 *
 * 内存中的数据值总是按 CPU 本机字节序存放，由线上的字节序（除 SPI_LSB_FIRST 外
 * 为大端）转换而来。例如当 bits_per_word 为 16 时，缓冲区长 2N 字节（len 等于
 * 2N），按 CPU 字节序存放 N 个 16 位字。
 *
 * 当 SPI 传输的字长不是 8 的 2 的幂倍时，内存中的字会带有额外位。协议驱动看到的
 * 内存字总是右对齐的，因此未定义（rx）或未使用（tx）的位总是最高位。
 *
 * 所有 SPI 传输都以相应片选有效开始。通常片选会一直保持选中直到消息中最后一个传输
 * 结束。驱动可用 cs_change 影响片选信号。
 *
 * (i) 若该传输不是消息中的最后一个，此标志用于让片选在消息中途短暂变为无效。以
 * 这种方式翻转片选，可能是终结一个芯片命令所必需的，从而让单条 spi_message 把一整
 * 组芯片事务合在一起完成。
 *
 * (ii) 当该传输是消息中的最后一个时，芯片可以一直保持选中直到下一次传输。对于没有
 * 其它消息阻塞的多设备 SPI 总线，这只是一个性能提示：向另一个设备发起消息会解除
 * 本设备的选中。但在其它情况下这可用来保证正确性。有些设备的协议事务由一连串
 * spi_message 提交构成，其中一条消息的内容取决于前几条消息的结果，而整段事务在
 * 片选变为无效时结束。
 *
 * 当 SPI 可按 1x、2x 或 4x 传输时，可通过 tx_nbits 与 rx_nbits 从设备获得该传输
 * 信息。双向传输时两者都应设置。用户可把传输模式设为 SPI_NBITS_SINGLE(1x)、
 * SPI_NBITS_DUAL(2x) 与 SPI_NBITS_QUAD(4x) 以支持这三种传输。
 *
 * 把 spi_message（及其 spi_transfer）提交给下层的代码负责其内存管理。对你没有
 * 显式设置的每个字段都零初始化，以隔离未来 API 变更。提交消息及其传输后，在完成
 * 回调之前不要去碰它们。
 */
struct spi_transfer {
    /* it's ok if tx_buf == rx_buf (right?)
     * for MicroWire, one buffer must be null
     * buffers must work with dma_*map_single() calls, unless
     *   spi_message.is_dma_mapped reports a pre-existing mapping
     */
    const void *tx_buf;
    void       *rx_buf;
    unsigned    len;

    dma_addr_t tx_dma;
    dma_addr_t rx_dma;

    unsigned cs_change : 1;
    uint8_t  tx_nbits;
    uint8_t  rx_nbits;
#define SPI_NBITS_SINGLE 0x01 /* 1bit transfer */
#define SPI_NBITS_DUAL   0x02 /* 2bits transfer */
#define SPI_NBITS_QUAD   0x04 /* 4bits transfer */
    uint8_t  bits_per_word;
    uint16_t delay_usecs;
    uint32_t speed_hz;

    list_head_t transfer_list;
};

/**
 * @struct spi_message
 * @brief 一段多传输段的 SPI 事务
 *
 * - transfers：本事务中各传输段的链表
 * - spi：本事务所入队到的 SPI 设备
 * - is_dma_mapped：为真表示调用方已为每个传输缓冲区同时提供了 DMA 与 CPU 虚拟地址
 * - complete：用于报告事务完成的回调
 * - context：调用 complete() 时传给它的参数
 * - actual_length：所有成功段中累计传输的总字节数
 * - status：成功为 0，否则为负的错误码
 * - queue：供当前持有该消息的驱动使用
 * - state：供当前持有该消息的驱动使用
 *
 * 一个 spi_message 用于执行一串原子的数据传输，每个传输由一个 struct spi_transfer
 * 表示。所谓"原子"是指在该序列完成之前，其它 spi_message 都不能占用该 SPI 总线。
 * 在某些系统上，这样的多个序列可作为单次编程好的 DMA 传输执行。在所有系统上，这些
 * 消息都是入队的，可能在其它设备的事务之后才完成。发往同一 spi_device 的消息总是
 * 按 FIFO 顺序执行。
 *
 * 把 spi_message（及其 spi_transfer）提交给下层的代码负责其内存管理。对你没有显式
 * 设置的每个字段都零初始化，以隔离未来 API 变更。提交消息及其传输后，在完成回调之前
 * 不要去碰它们。
 */
struct spi_message {
    list_head_t transfers;

    struct spi_device *spi;

    unsigned is_dma_mapped : 1;

    /* REVISIT:  we might want a flag affecting the behavior of the
     * last transfer ... allowing things like "read 16 bit length L"
     * immediately followed by "read L bytes".  Basically imposing
     * a specific message scheduling algorithm.
     *
     * Some controller drivers (message-at-a-time queue processing)
     * could provide that as their default scheduling algorithm.  But
     * others (with multi-message pipelines) could need a flag to
     * tell them about such special cases.
     */

    /* completion is reported through a callback */
    void (*complete)(void *context);
    void    *context;
    unsigned frame_length;
    unsigned actual_length;
    int      status;

    /* for optional use by whatever driver currently owns the
     * spi_message ...  between calls to spi_async and then later
     * complete(), that's the spi_master controller driver.
     */
    list_head_t queue;
    void       *state;
};

/**
 * @brief 零初始化一条 spi_message 并把 transfers 头置成空链
 *
 * memset 整条消息后用 INIT_LIST_HEAD 初始化传输段链表。
 *
 * @param[in] m 要初始化的 spi_message
 */
static inline void spi_message_init(struct spi_message *m)
{
    memset(m, 0, sizeof *m);
    INIT_LIST_HEAD(&m->transfers);
}

/**
 * @brief 把一个传输段追加到消息传输链表的末尾
 *
 * 用 list_add_tail 将 t 的 transfer_list 挂到 m 的 transfers 尾部。
 *
 * @param[in] t 要追加的 spi_transfer
 * @param[in] m 目标 spi_message
 */
static inline void spi_message_add_tail(struct spi_transfer *t, struct spi_message *m)
{
    list_add_tail(&t->transfer_list, &m->transfers);
}

/**
 * @brief 把一个传输段从其所在消息链表中摘除
 *
 * 对 t 的 transfer_list 调用 list_del()。
 *
 * @param[in] t 要摘除的 spi_transfer
 */
static inline void spi_transfer_del(struct spi_transfer *t)
{
    list_del(&t->transfer_list);
}

/**
 * @brief 初始化 spi_message 并把一段传输数组逐个追加进去
 *
 * 先 spi_message_init()，再对数组中每个元素调用 spi_message_add_tail()。
 *
 * @param[in] m         要初始化的 spi_message
 * @param[in] xfers     spi_transfer 数组
 * @param[in] num_xfers 数组中的元素个数
 */
static inline void spi_message_init_with_transfers(struct spi_message *m, struct spi_transfer *xfers, uint32_t num_xfers)
{
    uint32_t i;

    spi_message_init(m);

    for (i = 0; i < num_xfers; ++i) {
        spi_message_add_tail(&xfers[i], m);
    }
}

/* It's fine to embed message and transaction structures in other data
 * structures so long as you don't free them while they're in use.
 */

/**
 * @brief 一次性分配一条消息及其内嵌的若干传输段
 *
 * 用 kzalloc 分配一段连续内存，容纳一个 spi_message 加上 ntrans 个紧随其后的
 * spi_transfer；分配成功时初始化 transfers 头，并把每个内嵌传输段追加到链表。
 * 返回的内存须由调用方用 spi_message_free() 释放。
 *
 * @param[in] ntrans 要内嵌的传输段个数
 * @param[in] flags  内存分配的 GFP 标志
 * @return 分配并初始化好的 spi_message，内存不足时返回 NULL
 */
static inline struct spi_message *spi_message_alloc(unsigned ntrans, gfp_t flags)
{
    struct spi_message *m;

    m = kzalloc(sizeof(struct spi_message) + ntrans * sizeof(struct spi_transfer), flags);

    if (m) {
        unsigned             i;
        struct spi_transfer *t = (struct spi_transfer *)(m + 1);

        INIT_LIST_HEAD(&m->transfers);

        for (i = 0; i < ntrans; i++, t++) {
            spi_message_add_tail(t, m);
        }
    }

    return m;
}

/**
 * @brief 释放由 spi_message_alloc() 分配的消息
 *
 * 直接 kfree()；由于传输段与消息共用同一次分配的连续内存，一次释放即可。
 * 不得在消息仍被使用时调用。
 *
 * @param[in] m 要释放的 spi_message
 */
static inline void spi_message_free(struct spi_message *m)
{
    kfree(m);
}

extern int spi_setup(struct spi_device *spi);
extern int spi_async(struct spi_device *spi, struct spi_message *message);
extern int spi_async_locked(struct spi_device *spi, struct spi_message *message);

/*---------------------------------------------------------------------------*/

/* All these synchronous SPI transfer routines are utilities layered
 * over the core async transfer primitive.  Here, "synchronous" means
 * they will sleep uninterruptibly until the async transfer completes.
 */

extern int spi_sync(struct spi_device *spi, struct spi_message *message);
extern int spi_sync_locked(struct spi_device *spi, struct spi_message *message);
extern int spi_bus_lock(struct spi_master *master);
extern int spi_bus_unlock(struct spi_master *master);

/**
 * @brief SPI 同步写
 *
 * 用单个只写传输段（tx_buf 为 buf，len 为 len）组成一条消息并交给 spi_sync()。
 * 只能由可睡眠的上下文调用。
 *
 * @param[in] spi 要写入数据的设备
 * @param[in] buf 数据缓冲区
 * @param[in] len 数据缓冲区大小
 * @return 成功返回 0，否则返回 spi_sync() 的负错误码
 */
static inline int spi_write(struct spi_device *spi, const void *buf, size_t len)
{
    struct spi_transfer t = {
        .tx_buf = buf,
        .len    = len,
    };
    struct spi_message m;

    spi_message_init(&m);
    spi_message_add_tail(&t, &m);
    return spi_sync(spi, &m);
}

/**
 * @brief SPI 同步读
 *
 * 用单个只读传输段（rx_buf 为 buf，len 为 len）组成一条消息并交给 spi_sync()。
 * 只能由可睡眠的上下文调用。
 *
 * @param[in]     spi 要读出数据的设备
 * @param[out]    buf 存放读出数据的缓冲区
 * @param[in]     len 数据缓冲区大小
 * @return 成功返回 0，否则返回 spi_sync() 的负错误码
 */
static inline int spi_read(struct spi_device *spi, void *buf, size_t len)
{
    struct spi_transfer t = {
        .rx_buf = buf,
        .len    = len,
    };
    struct spi_message m;

    spi_message_init(&m);
    spi_message_add_tail(&t, &m);
    return spi_sync(spi, &m);
}

/**
 * @brief 同步执行一组 SPI 传输
 *
 * 用给定 spi_transfer 数组构造一条消息（spi_message_init_with_transfers()）后交给
 * spi_sync()。更细的语义见 spi_sync()。只能由可睡眠的上下文调用。
 *
 * @param[in] spi       要交换数据的设备
 * @param[in] xfers     spi_transfer 数组
 * @param[in] num_xfers 数组中的元素个数
 * @return 成功返回 0，否则返回 spi_sync() 的负错误码
 */
static inline int spi_sync_transfer(struct spi_device *spi, struct spi_transfer *xfers, uint32_t num_xfers)
{
    struct spi_message msg;

    spi_message_init_with_transfers(&msg, xfers, num_xfers);

    return spi_sync(spi, &msg);
}

/* this copies txbuf and rxbuf data; for small transfers only! */
extern int spi_write_then_read(struct spi_device *spi, const void *txbuf, unsigned n_tx, void *rxbuf, unsigned n_rx);

/**
 * @brief SPI 同步写 8 位随后读 8 位
 *
 * 调 spi_write_then_read()，先移出 cmd 这 1 字节，再读回 1 字节。
 * 只能由可睡眠的上下文调用。
 *
 * @param[in] spi 要交换数据的设备
 * @param[in] cmd 读回之前要先写出的命令字节
 * @return 设备返回的（无符号）8 位数值；出错时返回 spi_write_then_read() 的负错误码
 */
static inline ssize_t spi_w8r8(struct spi_device *spi, uint8_t cmd)
{
    ssize_t status;
    uint8_t result;

    status = spi_write_then_read(spi, &cmd, 1, &result, 1);

    /* return negative errno or unsigned value */
    return (status < 0) ? status : result;
}

/**
 * @brief SPI 同步写 8 位随后读 16 位
 *
 * 调 spi_write_then_read()，先移出 cmd 这 1 字节，再读回 2 字节。读回的数值按线上
 * 字节序返回，至少在某些情形下是大端。只能由可睡眠的上下文调用。
 *
 * @param[in] spi 要交换数据的设备
 * @param[in] cmd 读回之前要先写出的命令字节
 * @return 设备返回的（无符号）16 位数值；出错时返回 spi_write_then_read() 的负错误码
 */
static inline ssize_t spi_w8r16(struct spi_device *spi, uint8_t cmd)
{
    ssize_t  status;
    uint16_t result;

    status = spi_write_then_read(spi, &cmd, 1, (uint8_t *)&result, 2);

    /* return negative errno or unsigned value */
    return (status < 0) ? status : result;
}

/**
 * @brief SPI 同步写 8 位随后按大端读 16 位
 *
 * 与 spi_w8r16() 类似，但把读回的 16 位数据字从大端转换为本机字节序后返回。
 * 先调 spi_write_then_read() 移出 cmd 这 1 字节、读回 2 字节；status 为负时直接返回
 * status，否则返回 be16_to_cpu(result)。只能由可睡眠的上下文调用。
 *
 * @param[in] spi 要交换数据的设备
 * @param[in] cmd 读回之前要先写出的命令字节
 * @return 按本机字节序的（无符号）16 位数值；出错时返回负错误码
 */
static inline ssize_t spi_w8r16be(struct spi_device *spi, uint8_t cmd)

{
    ssize_t status;
    __be16  result;

    status = spi_write_then_read(spi, &cmd, 1, &result, 2);

    if (status < 0) {
        return status;
    }

    return be16_to_cpu(result);
}

/*---------------------------------------------------------------------------*/

/*
 * INTERFACE between board init code and SPI infrastructure.
 *
 * No SPI driver ever sees these SPI device table segments, but
 * it's how the SPI core (or adapters that get hotplugged) grows
 * the driver model tree.
 *
 * As a rule, SPI devices can't be probed.  Instead, board init code
 * provides a table listing the devices which are present, with enough
 * information to bind and set up the device's driver.  There's basic
 * support for nonstatic configurations too; enough to handle adding
 * parport adapters, or microcontrollers acting as USB-to-SPI bridges.
 */

/**
 * @struct spi_board_info
 * @brief 板级用于创建一个 SPI 设备的模板
 *
 * - modalias：初始化 spi_device.modalias，用来标识驱动
 * - platform_data：初始化 spi_device.platform_data，其中存放的内容由驱动决定
 * - controller_data：初始化 spi_device.controller_data，某些控制器需要关于硬件
 *   设置的提示，例如 DMA
 * - irq：初始化 spi_device.irq，取决于板的接线方式
 * - max_speed_hz：初始化 spi_device.max_speed_hz，依据芯片数据手册与板级信号质量
 *   问题所限定的范围
 * - bus_num：标识哪个 spi_master 作为该 spi_device 的父设备；spi_new_device()
 *   不使用它，其余情况下取决于板的接线
 * - chip_select：初始化 spi_device.chip_select，取决于板的接线方式
 * - mode：初始化 spi_device.mode，依据芯片数据手册、板级接线（有些器件同时支持
 *   3WIRE 与标准模式），以及片选通路上是否存在反相器
 *
 * 向设备树添加新 SPI 设备时，这些结构充当部分设备模板。它们保存那些驱动不一定
 * 能自行确定的信息；probe() 能够确立的信息（如默认传输字长）不在这里。
 *
 * 这些结构用在两处。其主要角色是存放在板级设备描述符表中，这些表在板级初始化的
 * 早期被声明，随后（晚得多时）在该控制器驱动初始化后用于填充控制器的设备树。次要
 * （且非典型）的角色是作为 spi_new_device() 的参数，这种调用发生在某些动态板级
 * 配置模型里控制器驱动已经活动之后。
 */
struct spi_board_info {
    /* the device name and module name are coupled, like platform_bus;
     * "modalias" is normally the driver name.
     *
     * platform_data goes to spi_device.dev.platform_data,
     * controller_data goes to spi_device.controller_data,
     * irq is copied too
     */
    char        modalias[SPI_NAME_SIZE];
    const void *platform_data;
    void       *controller_data;
    int         irq;

    /* slower signaling on noisy or low voltage boards */
    uint32_t max_speed_hz;

    /* bus_num is board specific and matches the bus_num of some
     * spi_master that will probably be registered later.
     *
     * chip_select reflects how this chip is wired to that master;
     * it's less than num_chipselect.
     */
    uint16_t bus_num;
    uint16_t chip_select;

    /* mode becomes spi_device.mode, and is essential for chips
     * where the default of SPI_CS_HIGH = 0 is wrong.
     */
    uint16_t mode;

    /* ... may need additional spi_device chip config data here.
     * avoid stuff protocol drivers can set; but include stuff
     * needed to behave without being bound to a driver:
     *  - quirks like clock rate mattering when not selected
     */
};

#ifdef CONFIG_SPI
extern int spi_register_board_info(struct spi_board_info const *info, unsigned n);
#else
/* board init code may ignore whether SPI is configured or not */
/**
 * @brief 未启用 SPI 时 spi_register_board_info() 的退化桩
 *
 * 入参被忽略，直接返回 0。
 *
 * @param[in] info 板级设备描述符数组（未使用）
 * @param[in] n    数组元素个数（未使用）
 * @return 恒返回 0
 */
static inline int spi_register_board_info(struct spi_board_info const *info, unsigned n)
{
    return 0;
}
#endif

/* If you're hotplugging an adapter with devices (parport, usb, etc)
 * use spi_new_device() to describe each device.  You can also call
 * spi_unregister_device() to start making that device vanish, but
 * normally that would be handled by spi_unregister_master().
 *
 * You can also use spi_alloc_device() and spi_add_device() to use a two
 * stage registration sequence for each spi_device.  This gives the caller
 * some more control over the spi_device structure before it is registered,
 * but requires that caller to initialize fields that would otherwise
 * be defined using the board info.
 */
extern struct spi_device *spi_alloc_device(struct spi_master *master);

extern int spi_add_device(struct spi_device *spi);

extern struct spi_device *spi_new_device(struct spi_master *, struct spi_board_info *);

/**
 * @brief 注销一个 SPI 设备，使其开始消失
 *
 * spi 非空时对 &spi->dev 调用 device_unregister()；通常这一步会由
 * spi_unregister_master() 统一处理。
 *
 * @param[in] spi 要注销的设备，为空时不做任何事
 */
static inline void spi_unregister_device(struct spi_device *spi)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (spi) {
        device_unregister(&spi->dev);
    }
}

extern const struct spi_device_id *spi_get_device_id(const struct spi_device *sdev);

#endif /* __LINUX_SPI_H */
