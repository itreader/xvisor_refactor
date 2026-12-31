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
 * @file vexpress-sysreg.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM Versatile Express sysreg driver
 *
 * Adapted from linux/drivers/mfd/vexpres-sysreg.c
 *
 * Copyright (C) 2012 ARM Limited
 *
 * The original source is licensed under GPL.
 */

#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#include <linux/vexpress.h>

#define MODULE_DESC      "VExpress Sysreg Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      vexpress_sysreg_init
#define MODULE_EXIT      vexpress_sysreg_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/* We really don't require fancy timer based
 * polling for vexpress_sysreg_config_func_exec()
 * (like Linux) instead we use normal polling loop.
 *
 * Enable the below option for explicity using
 * timer based polling loop.
 */
#undef USE_TIMER_BASED_CONFIG_EXEC

#define SYS_ID                  0x000
#define SYS_SW                  0x004
#define SYS_LED                 0x008
#define SYS_100HZ               0x024
#define SYS_FLAGS               0x030
#define SYS_FLAGSSET            0x030
#define SYS_FLAGSCLR            0x034
#define SYS_NVFLAGS             0x038
#define SYS_NVFLAGSSET          0x038
#define SYS_NVFLAGSCLR          0x03c
#define SYS_MCI                 0x048
#define SYS_FLASH               0x04c
#define SYS_CFGSW               0x058
#define SYS_24MHZ               0x05c
#define SYS_MISC                0x060
#define SYS_DMA                 0x064
#define SYS_PROCID0             0x084
#define SYS_PROCID1             0x088
#define SYS_CFGDATA             0x0a0
#define SYS_CFGCTRL             0x0a4
#define SYS_CFGSTAT             0x0a8

#define SYS_HBI_MASK            0xfff
#define SYS_ID_HBI_SHIFT        16
#define SYS_PROCIDx_HBI_SHIFT   0

#define SYS_LED_LED(n)          (1 << (n))

#define SYS_MCI_CARDIN          (1 << 0)
#define SYS_MCI_WPROT           (1 << 1)

#define SYS_FLASH_WPn           (1 << 0)

#define SYS_MISC_MASTERSITE     (1 << 14)

#define SYS_CFGCTRL_START       (1 << 31)
#define SYS_CFGCTRL_WRITE       (1 << 30)
#define SYS_CFGCTRL_DCC(n)      (((n) & 0xf) << 26)
#define SYS_CFGCTRL_FUNC(n)     (((n) & 0x3f) << 20)
#define SYS_CFGCTRL_SITE(n)     (((n) & 0x3) << 16)
#define SYS_CFGCTRL_POSITION(n) (((n) & 0xf) << 12)
#define SYS_CFGCTRL_DEVICE(n)   (((n) & 0xfff) << 0)

#define SYS_CFGSTAT_ERR         (1 << 1)
#define SYS_CFGSTAT_COMPLETE    (1 << 0)

static void         *vexpress_sysreg_base;
static vmm_device_t *vexpress_sysreg_dev;
static int           vexpress_master_site;

/**
 * @brief 设置 VExpress 系统标志寄存器
 *
 * @details 先向 SYS_FLAGSCLR 写全 1 清除全部标志，再向 SYS_FLAGSSET 写入 data。
 *
 * @param[in] data 需要置位的标志位图
 */

void vexpress_flags_set(uint32_t data)
{
    vmm_writel(~0, vexpress_sysreg_base + SYS_FLAGSCLR);
    vmm_writel(data, vexpress_sysreg_base + SYS_FLAGSSET);
}

/**
 * @brief 读取指定站点的处理器 ID 寄存器
 *
 * @details site 为 VEXPRESS_SITE_MASTER 时替换为实际主站点；
 *          DB1 站点读 SYS_PROCID0，其余站点读 SYS_PROCID1。
 *
 * @param[in] site 站点编号（VEXPRESS_SITE_*）
 *
 * @return 处理器 ID 寄存器原始值
 */

uint32_t vexpress_get_procid(int site)
{
    if (site == VEXPRESS_SITE_MASTER) {
        site = vexpress_master_site;
    }

    return vmm_readl(vexpress_sysreg_base + (site == VEXPRESS_SITE_DB1 ? SYS_PROCID0 : SYS_PROCID1));
}

/**
 * @brief 读取指定站点的主板标识（HBI）
 *
 * @details 主板（MB）站点从 SYS_ID 的高 16 位起取 12 位 HBI；
 *          MASTER、DB1、DB2 站点则从对应 PROCID 寄存器取低 12 位。
 *
 * @param[in] site 站点编号（VEXPRESS_SITE_*）
 *
 * @return HBI 值；站点非法时返回全 1（~0）
 */

uint32_t vexpress_get_hbi(int site)
{
    uint32_t id;

    switch (site) {
        case VEXPRESS_SITE_MB:
            id = vmm_readl(vexpress_sysreg_base + SYS_ID);
            return (id >> SYS_ID_HBI_SHIFT) & SYS_HBI_MASK;

        case VEXPRESS_SITE_MASTER:
        case VEXPRESS_SITE_DB1:
        case VEXPRESS_SITE_DB2:
            id = vexpress_get_procid(site);
            return (id >> SYS_PROCIDx_HBI_SHIFT) & SYS_HBI_MASK;
        default:
            break;
    }

    return ~0;
}

/**
 * @brief 取得 24MHz 时钟控制寄存器地址
 *
 * @return sysreg 基址加 SYS_24MHZ 偏移
 */

void *vexpress_get_24mhz_clock_base(void)
{
    return vexpress_sysreg_base + SYS_24MHZ;
}

/**
 * @brief 自当前节点向上查找 32 位属性
 *
 * @details 从 node 开始逐级向父节点查找名为 name 的 u32 属性，
 *          找到即写入 val 并返回；找不到时 val 保持调用者传入的内容不变。
 *
 * @param[in] node 起始设备树节点，可为 NULL
 * @param[in] name 属性名
 * @param[out] val 属性值输出
 */

static void vexpress_sysreg_find_prop(vmm_device_tree_node_t *node, const char *name, uint32_t *val)
{
    while (node) {
        if (vmm_device_tree_read_u32(node, name, val) == VMM_OK) {
            return;
        }

        node = node->parent;
    }
}

/**
 * @brief 解析设备或节点所属的站点编号
 *
 * @details 实现要点：
 *          - 同时给出 dev 与 node 时要求 dev->of_node == node；
 *          - 有节点时向上查找 "arm,vexpress,site" 属性；
 *          - 无节点且设备名以 "ct:" 开头时视为 MASTER 站点；
 *          - 结果若为 MASTER 则替换为探测到的实际主站点。
 *
 * @param[in] dev 设备指针，可为 NULL
 * @param[in] node 设备树节点，可为 NULL
 *
 * @return 站点编号；无法确定时为 0
 */

unsigned __vexpress_get_site(vmm_device_t *dev, vmm_device_tree_node_t *node)
{
    uint32_t site = 0;

    WARN_ON(dev && node && dev->of_node != node);

    if (dev && !node) {
        node = dev->of_node;
    }

    if (node) {
        vexpress_sysreg_find_prop(node, "arm,vexpress,site", &site);
    } else if (dev && strncmp(dev->name, "ct:", 3) == 0) {
        site = VEXPRESS_SITE_MASTER;
    }

    if (site == VEXPRESS_SITE_MASTER) {
        site = vexpress_master_site;
    }

    return site;
}

struct vexpress_sysreg_config_func {
    uint32_t template;
    uint32_t device;
};

static struct vexpress_config_bridge *vexpress_sysreg_config_bridge;
static vmm_timer_event_t              vexpress_sysreg_config_timer;
static uint32_t                      *vexpress_sysreg_config_data;
static int                            vexpress_sysreg_config_tries;

/**
 * @brief 为配置访问创建功能句柄
 *
 * @details 实现要点：
 *          - 由 dev 补齐 node，向上查找 "arm,vexpress,site"、
 *            "arm,vexpress,position"、"arm,vexpress,dcc" 属性；
 *          - 读取两项数组 "arm,vexpress-sysreg,func"（第 0 项为功能号、
 *            第 1 项为设备号），读取失败或无节点时返回 NULL；
 *          - 分配句柄并把 DCC、功能号、站点（MASTER 换成实际主站点）、
 *            位置编码进 template，设备号单独保存。
 *
 * @param[in] dev 设备指针，可为 NULL
 * @param[in] node 设备树节点，可为 NULL
 *
 * @return 成功返回句柄，失败返回 NULL
 *
 * @note 属代码现状，本批仅登记不改：site 变量未初始化，
 *       若节点上没有 "arm,vexpress,site" 属性，会把栈上的随机值编入 template。
 */

static void *vexpress_sysreg_config_func_get(vmm_device_t *dev, vmm_device_tree_node_t *node)
{
    struct vexpress_sysreg_config_func *config_func;
    uint32_t                            site;
    uint32_t                            position = 0;
    uint32_t                            dcc      = 0;
    uint32_t                            func_device[2];
    int                                 err = VMM_ERR_FAULT;

    if (dev && !node) {
        node = dev->of_node;
    }

    if (node) {
        vexpress_sysreg_find_prop(node, "arm,vexpress,site", &site);
        vexpress_sysreg_find_prop(node, "arm,vexpress,position", &position);
        vexpress_sysreg_find_prop(node, "arm,vexpress,dcc", &dcc);
        err = vmm_device_tree_read_u32_array(node, "arm,vexpress-sysreg,func", func_device, array_size(func_device));
    }

    if (err) {
        return NULL;
    }

    config_func = vmm_zalloc(sizeof(*config_func));

    if (!config_func) {
        return NULL;
    }

    config_func->template = SYS_CFGCTRL_DCC(dcc);
    config_func->template |= SYS_CFGCTRL_FUNC(func_device[0]);
    config_func->template |= SYS_CFGCTRL_SITE(site == VEXPRESS_SITE_MASTER ? vexpress_master_site : site);
    config_func->template |= SYS_CFGCTRL_POSITION(position);
    config_func->device |= func_device[1];

    DPRINTF("%s: func 0x%p = 0x%x, %d\n", vexpress_sysreg_dev->name, config_func, config_func->template, config_func->device);

    return config_func;
}

/**
 * @brief 释放配置访问功能句柄
 *
 * @param[in] func 由 vexpress_sysreg_config_func_get() 返回的句柄
 */

static void vexpress_sysreg_config_func_put(void *func)
{
    vmm_free(func);
}

/**
 * @brief 执行一次 sysreg 配置访问
 *
 * @details 实现要点：
 *          - 基址为空返回 VMM_ERR_NOENT；CFGCTRL 的 START 位仍置位时返回
 *            VMM_ERR_BUSY，避免覆盖进行中的命令；
 *          - 由 START、读写方向、功能模板与（设备号 + offset）组成命令字；
 *          - 读操作先用 0xdeadbeef 填充数据作为“哨兵”；
 *          - 依次写 CFGDATA、清 CFGSTAT、写 CFGCTRL 并执行内存屏障；
 *          - 未启用定时器轮询（当前编译配置）时原地轮询 CFGSTAT，
 *            完成后对读操作取回 CFGDATA；ERR 置位则返回 VMM_ERR_INVALID。
 *
 * @param[in] func 功能句柄
 * @param[in] offset 相对设备号的偏移
 * @param[in] write 非 0 表示写操作，0 表示读操作
 * @param[in,out] data 写操作时为待写数据，读操作时为读出数据
 *
 * @return VEXPRESS_CONFIG_STATUS_DONE 表示完成，或错误码
 */

static int vexpress_sysreg_config_func_exec(void *func, int offset, bool write, uint32_t *data)
{
    int                                 status;
    struct vexpress_sysreg_config_func *config_func = func;
    uint32_t                            command;

    if (WARN_ON(!vexpress_sysreg_base)) {
        return VMM_ERR_NOENT;
    }

    command = vmm_readl(vexpress_sysreg_base + SYS_CFGCTRL);

    if (WARN_ON(command & SYS_CFGCTRL_START)) {
        return VMM_ERR_BUSY;
    }

    command = SYS_CFGCTRL_START;
    command |= write ? SYS_CFGCTRL_WRITE : 0;
    command |= config_func->template;
    command |= SYS_CFGCTRL_DEVICE(config_func->device + offset);

    /* Use a canary for reads */
    if (!write) {
        *data = 0xdeadbeef;
    }

    DPRINTF("%s: command %x, data %x\n", vexpress_sysreg_dev->name, command, *data);
    vmm_writel(*data, vexpress_sysreg_base + SYS_CFGDATA);
    vmm_writel(0, vexpress_sysreg_base + SYS_CFGSTAT);
    vmm_writel(command, vexpress_sysreg_base + SYS_CFGCTRL);
    arch_smp_mb();

#ifdef USE_TIMER_BASED_CONFIG_EXEC

    if (vexpress_sysreg_dev) {
#else

    if (0) {
#endif

        /* Schedule completion check */
        if (!write) {
            vexpress_sysreg_config_data = data;
        }

        vexpress_sysreg_config_tries = 100;
        vmm_timer_event_start(&vexpress_sysreg_config_timer, 100000);
        status = VEXPRESS_CONFIG_STATUS_WAIT;
    } else {
        /* Early execution, no timer available, have to spin */
        uint32_t cfgstat;

        do {
            arch_smp_mb(); /* FIXME: cpu_relax(); */
            cfgstat = vmm_readl(vexpress_sysreg_base + SYS_CFGSTAT);
        } while (!cfgstat);

        if (!write && (cfgstat & SYS_CFGSTAT_COMPLETE)) {
            *data = vmm_readl(vexpress_sysreg_base + SYS_CFGDATA);
        }

        status = VEXPRESS_CONFIG_STATUS_DONE;

        if (cfgstat & SYS_CFGSTAT_ERR) {
            status = VMM_ERR_INVALID;
        }
    }

    return status;
}

struct vexpress_config_bridge_info vexpress_sysreg_config_bridge_info = {
    .name      = "vexpress-sysreg",
    .func_get  = vexpress_sysreg_config_func_get,
    .func_put  = vexpress_sysreg_config_func_put,
    .func_exec = vexpress_sysreg_config_func_exec,
};

/**
 * @brief 定时轮询检查配置访问是否完成
 *
 * @details 读取 CFGSTAT：ERR 置位或重试次数（初始 100 次）耗尽时判定失败；
 *          未完成则每 50ms 重新启动定时器继续轮询；完成后对读操作取回数据，
 *          最后调用 vexpress_config_complete() 通知桥层。
 *
 * @param[in] ev 定时器事件（未使用）
 *
 * @note 仅在使用定时器轮询（USE_TIMER_BASED_CONFIG_EXEC）时才会被调度，
 *       当前源码中该宏被 undef，本函数实际不会执行。
 */

static void vexpress_sysreg_config_complete(vmm_timer_event_t *ev)
{
    int      status  = VEXPRESS_CONFIG_STATUS_DONE;
    uint32_t cfgstat = vmm_readl(vexpress_sysreg_base + SYS_CFGSTAT);

    if (cfgstat & SYS_CFGSTAT_ERR) {
        status = VMM_ERR_INVALID;
    }

    if (!vexpress_sysreg_config_tries--) {
        status = VMM_ERR_TIMEDOUT;
    }

    if (status < 0) {
        vmm_printf("%s: error %d\n", vexpress_sysreg_dev->name, status);
    } else if (!(cfgstat & SYS_CFGSTAT_COMPLETE)) {
        vmm_timer_event_start(&vexpress_sysreg_config_timer, 50000);
        return;
    }

    if (vexpress_sysreg_config_data) {
        *vexpress_sysreg_config_data = vmm_readl(vexpress_sysreg_base + SYS_CFGDATA);
        DPRINTF("%s: read data %x\n", vexpress_sysreg_dev->name, *vexpress_sysreg_config_data);
        vexpress_sysreg_config_data = NULL;
    }

    vexpress_config_complete(vexpress_sysreg_config_bridge, status);
}

/**
 * @brief 依据硬件状态完成 sysreg 配置桥初始化
 *
 * @details 读取 SYS_MISC 的 MASTERSITE 位确定主站点（置位为 DB2，否则 DB1），
 *          然后以给定节点注册 sysreg 配置桥；基址未建立时直接返回。
 *
 * @param[in] node 配置桥对应的设备树节点，可为 NULL
 */

void vexpress_sysreg_setup(vmm_device_tree_node_t *node)
{
    if (WARN_ON(!vexpress_sysreg_base)) {
        return;
    }

    if (vmm_readl(vexpress_sysreg_base + SYS_MISC) & SYS_MISC_MASTERSITE) {
        vexpress_master_site = VEXPRESS_SITE_DB2;
    } else {
        vexpress_master_site = VEXPRESS_SITE_DB1;
    }

    vexpress_sysreg_config_bridge = vexpress_config_bridge_register(node, &vexpress_sysreg_config_bridge_info);
    WARN_ON(!vexpress_sysreg_config_bridge);
}

/**
 * @brief 使用给定映射地址完成 sysreg 早期初始化
 *
 * @details 记录基址后立即调用 vexpress_sysreg_setup(NULL) 注册配置桥。
 *
 * @param[in] base sysreg 寄存器映射基址
 */

void __init vexpress_sysreg_early_init(void *base)
{
    vexpress_sysreg_base = base;
    vexpress_sysreg_setup(NULL);
}

/**
 * @brief 从设备树完成 sysreg 早期初始化
 *
 * @details 基址已建立时直接返回；否则查找 compatible 为 "arm,vexpress-sysreg"
 *          的节点，映射第 0 个寄存器区域，记录基址并注册配置桥，最后释放
 *          节点引用。映射失败时仅打印错误。
 *
 * @note 属代码现状，本批仅登记不改：映射失败时未释放查找得到的节点引用。
 */

void __init vexpress_sysreg_of_early_init(void)
{
    int                     err;
    virtual_addr_t          base_va;
    vmm_device_tree_node_t *node;

    if (vexpress_sysreg_base) {
        return;
    }

    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,vexpress-sysreg");

    if (node) {
        err = vmm_device_tree_request_regmap(node, &base_va, 0, "VExpress Sysreg");

        if (err) {
            vmm_printf("%s: Faild to map registers (err %d)\n", __func__, err);
            return;
        }

        vexpress_sysreg_base = (void *)base_va;
        vexpress_sysreg_setup(node);
        vmm_device_tree_dref_node(node);
    }
}

#if 0 /* FIXME: #ifdef CONFIG_GPIOLIB */

#define VEXPRESS_SYSREG_GPIO(_name, _reg, _value)                                                                                                    \
    [VEXPRESS_GPIO_##_name] = {                                                                                                                      \
        .reg   = _reg,                                                                                                                               \
        .value = _reg##_##_value,                                                                                                                    \
    }

static struct vexpress_sysreg_gpio {
    uint64_t reg;
    uint32_t value;
} vexpress_sysreg_gpios[] = {
    VEXPRESS_SYSREG_GPIO(MMC_CARDIN,    SYS_MCI,    CARDIN),
    VEXPRESS_SYSREG_GPIO(MMC_WPROT,     SYS_MCI,    WPROT),
    VEXPRESS_SYSREG_GPIO(FLASH_WPn,     SYS_FLASH,  WPn),
    VEXPRESS_SYSREG_GPIO(LED0,      SYS_LED,    LED(0)),
    VEXPRESS_SYSREG_GPIO(LED1,      SYS_LED,    LED(1)),
    VEXPRESS_SYSREG_GPIO(LED2,      SYS_LED,    LED(2)),
    VEXPRESS_SYSREG_GPIO(LED3,      SYS_LED,    LED(3)),
    VEXPRESS_SYSREG_GPIO(LED4,      SYS_LED,    LED(4)),
    VEXPRESS_SYSREG_GPIO(LED5,      SYS_LED,    LED(5)),
    VEXPRESS_SYSREG_GPIO(LED6,      SYS_LED,    LED(6)),
    VEXPRESS_SYSREG_GPIO(LED7,      SYS_LED,    LED(7)),
};

/**
 * @brief 配置 sysreg GPIO 为输入方向
 *
 * @details sysreg 上的这些位只能读回状态，方向配置无需编程，直接返回成功。
 *
 * @param[in] chip GPIO 芯片（未使用）
 * @param[in] offset GPIO 编号（未使用）
 *
 * @return 始终返回 0
 *
 * @note 本函数位于源码的 \#if 0 块中，随 GPIOLIB 支持一起被禁用。
 */

static int vexpress_sysreg_gpio_direction_input(struct gpio_chip *chip,
        unsigned offset)
{
    return 0;
}

/**
 * @brief 读取 sysreg GPIO 的输入值
 *
 * @details 按编号取出该 GPIO 对应的寄存器偏移与位掩码，读取寄存器后取该位。
 *
 * @param[in] chip GPIO 芯片（未使用）
 * @param[in] offset GPIO 编号
 *
 * @return 该位为 1 时返回 1，否则返回 0
 *
 * @note 本函数位于源码的 \#if 0 块中，随 GPIOLIB 支持一起被禁用。
 */

static int vexpress_sysreg_gpio_get(struct gpio_chip *chip,
                                    unsigned offset)
{
    struct vexpress_sysreg_gpio *gpio = &vexpress_sysreg_gpios[offset];
    uint32_t reg_value = readl(vexpress_sysreg_base + gpio->reg);

    return !!(reg_value & gpio->value);
}

/**
 * @brief 设置 sysreg GPIO 的输出值
 *
 * @details 按编号取出寄存器偏移与位掩码，读改写该位：value 非 0 置位，
 *          否则清位，然后写回寄存器。
 *
 * @param[in] chip GPIO 芯片（未使用）
 * @param[in] offset GPIO 编号
 * @param[in] value 非 0 置位，0 清位
 *
 * @note 本函数位于源码的 \#if 0 块中，随 GPIOLIB 支持一起被禁用。
 */

static void vexpress_sysreg_gpio_set(struct gpio_chip *chip,
                                     unsigned offset, int value)
{
    struct vexpress_sysreg_gpio *gpio = &vexpress_sysreg_gpios[offset];
    uint32_t reg_value = readl(vexpress_sysreg_base + gpio->reg);

    if (value)
        reg_value |= gpio->value;
    else
        reg_value &= ~gpio->value;

    writel(reg_value, vexpress_sysreg_base + gpio->reg);
}

/**
 * @brief 配置 sysreg GPIO 为输出并设置初值
 *
 * @details 直接调用 vexpress_sysreg_gpio_set() 写入初值。
 *
 * @param[in] chip GPIO 芯片
 * @param[in] offset GPIO 编号
 * @param[in] value 输出初值
 *
 * @return 始终返回 0
 *
 * @note 本函数位于源码的 \#if 0 块中，随 GPIOLIB 支持一起被禁用。
 */

static int vexpress_sysreg_gpio_direction_output(struct gpio_chip *chip,
        unsigned offset, int value)
{
    vexpress_sysreg_gpio_set(chip, offset, value);

    return 0;
}

static struct gpio_chip vexpress_sysreg_gpio_chip = {
    .label = "vexpress-sysreg",
    .direction_input = vexpress_sysreg_gpio_direction_input,
    .direction_output = vexpress_sysreg_gpio_direction_output,
    .get = vexpress_sysreg_gpio_get,
    .set = vexpress_sysreg_gpio_set,
    .ngpio = ARRAY_SIZE(vexpress_sysreg_gpios),
    .base = 0,
};

#define VEXPRESS_SYSREG_GREEN_LED(_name, _default_trigger, _gpio)                                                                                    \
    {                                                                                                                                                \
        .name = "v2m:green:" _name, .default_trigger = _default_trigger, .gpio = VEXPRESS_GPIO_##_gpio,                                              \
    }

struct gpio_led vexpress_sysreg_leds[] = {
    VEXPRESS_SYSREG_GREEN_LED("user1",  "heartbeat",    LED0),
    VEXPRESS_SYSREG_GREEN_LED("user2",  "mmc0",     LED1),
    VEXPRESS_SYSREG_GREEN_LED("user3",  "cpu0",     LED2),
    VEXPRESS_SYSREG_GREEN_LED("user4",  "cpu1",     LED3),
    VEXPRESS_SYSREG_GREEN_LED("user5",  "cpu2",     LED4),
    VEXPRESS_SYSREG_GREEN_LED("user6",  "cpu3",     LED5),
    VEXPRESS_SYSREG_GREEN_LED("user7",  "cpu4",     LED6),
    VEXPRESS_SYSREG_GREEN_LED("user8",  "cpu5",     LED7),
};

struct gpio_led_platform_data vexpress_sysreg_leds_pdata = {
    .num_leds = ARRAY_SIZE(vexpress_sysreg_leds),
    .leds = vexpress_sysreg_leds,
};

#endif

/**
 * @brief VExpress sysreg 驱动探测
 *
 * @details 基址尚未建立时映射第 0 个寄存器区域并调用 vexpress_sysreg_setup()
 *          注册配置桥；随后初始化配置访问用的定时器事件并记录设备指针，
 *          供调试输出使用。GPIO 芯片与 LED 注册代码当前被 \#if 0 禁用。
 *
 * @param[in] dev 匹配 "arm,vexpress-sysreg" 的设备
 *
 * @return 0 表示成功，否则为映射错误码或 VMM_ERR_FAULT
 */

static int vexpress_sysreg_probe(vmm_device_t *dev)
{
    int            err;
    virtual_addr_t base_va;

    if (!vexpress_sysreg_base) {
        err = vmm_device_tree_request_regmap(dev->of_node, &base_va, 0, "VExpress Sysreg");

        if (err) {
            return err;
        }

        vexpress_sysreg_base = (void *)base_va;
        vexpress_sysreg_setup(dev->of_node);
    }

    if (!vexpress_sysreg_base) {
        vmm_printf("%s: Failed to obtain base address!\n", __func__);
        return VMM_ERR_FAULT;
    }

    INIT_TIMER_EVENT(&vexpress_sysreg_config_timer, vexpress_sysreg_config_complete, NULL);

    vexpress_sysreg_dev = dev;

#if 0 /* FIXME: #ifdef CONFIG_GPIOLIB */
    vexpress_sysreg_gpio_chip.dev = &pdev->dev;
    err = gpiochip_add(&vexpress_sysreg_gpio_chip);

    if (err) {
        vexpress_config_bridge_unregister(
            vexpress_sysreg_config_bridge);
        dev_err(&pdev->dev, "Failed to register GPIO chip! (%d)\n",
                err);
        return err;
    }

    platform_device_register_data(vexpress_sysreg_dev, "leds-gpio",
                                  PLATFORM_DEVID_AUTO, &vexpress_sysreg_leds_pdata,
                                  sizeof(vexpress_sysreg_leds_pdata));
#endif

    return 0;
}

/**
 * @brief VExpress sysreg 驱动移除
 *
 * @details 当前不做清理，基址、配置桥与定时器事件保持有效。
 *
 * @param[in] dev 待移除的设备（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int vexpress_sysreg_remove(vmm_device_t *dev)
{
    /* Nothing to do here for now. */
    return VMM_OK;
}

static const struct vmm_device_tree_nodeid vexpress_sysreg_match[] = {
    {
     .compatible = "arm,vexpress-sysreg",
     },
    {},
};

static vmm_driver_t vexpress_sysreg_driver = {
    .name        = "vexpress_sysreg",
    .match_table = vexpress_sysreg_match,
    .probe       = vexpress_sysreg_probe,
    .remove      = vexpress_sysreg_remove,
};

/**
 * @brief VExpress sysreg 驱动模块初始化
 *
 * @details 向设备驱动框架注册 vexpress_sysreg_driver。
 *          调用前需由板级早期初始化调用 vexpress_sysreg_of_early_init()
 *          或 vexpress_sysreg_early_init() 建立基址与配置桥。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init vexpress_sysreg_init(void)
{
    /* Note: vexpress_sysreg_of_early_init() must be called
     * from arch_board_early_init() or arch_cpu_early_init()
     * before we reach here.
     */
    return vmm_device_driver_register_driver(&vexpress_sysreg_driver);
}

/**
 * @brief VExpress sysreg 驱动模块卸载
 *
 * @details 从设备驱动框架注销 vexpress_sysreg_driver。
 */

static void __exit vexpress_sysreg_exit(void)
{
    vmm_device_driver_unregister_driver(&vexpress_sysreg_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
