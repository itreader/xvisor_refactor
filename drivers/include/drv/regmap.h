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
 * @file regmap.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Regmap framework header.
 *
 * The source has been largely adapted from Linux
 * include/linux/regmap.h
 *
 * Register map access API
 *
 * Copyright 2011 Wolfson Microelectronics plc
 *
 * Author: Mark Brown <broonie@opensource.wolfsonmicro.com>
 *
 * The original code is licensed under the GPL.
 */

#ifndef __REGMAP_H_
#define __REGMAP_H_

#include <vmm_error.h>
#include <vmm_types.h>
struct vmm_device;
typedef struct vmm_device vmm_device_t;

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;
struct regmap;

#define regmap_update_bits(map, reg, mask, val) regmap_update_bits_base(map, reg, mask, val, NULL, false, false)

#define regmap_write_bits(map, reg, mask, val)  regmap_update_bits_base(map, reg, mask, val, NULL, false, true)

#ifdef CONFIG_REGMAP

enum regmap_endian {
    /* Unspecified -> 0 -> Backwards compatible default */
    REGMAP_ENDIAN_DEFAULT = 0,
    REGMAP_ENDIAN_BIG,
    REGMAP_ENDIAN_LITTLE,
    REGMAP_ENDIAN_NATIVE,
};

/**
 * struct regmap_range - A register range, used for access related checks
 *                       (readable/writeable/volatile/precious checks)
 *
 * @range_min: address of first register
 * @range_max: address of last register
 */
struct regmap_range {
    uint32_t range_min;
    uint32_t range_max;
};

#define regmap_reg_range(low, high)                                                                                                                  \
    {                                                                                                                                                \
        .range_min = low, .range_max = high,                                                                                                         \
    }

/**
 * struct regmap_access_table - A table of register ranges for access checks
 *
 * @yes_ranges : pointer to an array of regmap ranges used as "yes ranges"
 * @n_yes_ranges: size of the above array
 * @no_ranges: pointer to an array of regmap ranges used as "no ranges"
 * @n_no_ranges: size of the above array
 *
 * A table of ranges including some yes ranges and some no ranges.
 * If a register belongs to a no_range, the corresponding check function
 * will return false. If a register belongs to a yes range, the corresponding
 * check function will return true. "no_ranges" are searched first.
 */
struct regmap_access_table {
    const struct regmap_range *yes_ranges;
    uint32_t                   n_yes_ranges;
    const struct regmap_range *no_ranges;
    uint32_t                   n_no_ranges;
};

typedef void (*regmap_lock)(void *);
typedef void (*regmap_unlock)(void *);

/**
 * struct regmap_config - Configuration for the register map of a device.
 *
 * @name: Optional name of the regmap. Useful when a device has multiple
 *        register regions.
 *
 * @reg_bits: Number of bits in a register address, mandatory.
 * @reg_stride: The register address stride. Valid register addresses are a
 *              multiple of this value. If set to 0, a value of 1 will be
 *              used.
 * @pad_bits: Number of bits of padding between register and value.
 * @val_bits: Number of bits in a register value, mandatory.
 *
 * @lock:     Optional lock callback (overrides regmap's default lock
 *        function, based on spinlock or mutex).
 * @unlock:   As above for unlocking.
 * @lock_arg:     this field is passed as the only argument of lock/unlock
 *        functions (ignored in case regular lock/unlock functions
 *        are not overridden).
 * @reg_read:     Optional callback that if filled will be used to perform
 *                all the reads from the registers. Should only be provided for
 *        devices whose read operation cannot be represented as a simple
 *        read operation on a bus such as SPI, I2C, etc. Most of the
 *        devices do not need this.
 * @reg_write:    Same as above for writing.
 * @fast_io:      Register IO is fast. Use a spinlock instead of a mutex
 *            to perform locking. This field is ignored if custom lock/unlock
 *            functions are used (see fields lock/unlock of struct regmap_config).
 *        This field is a duplicate of a similar file in
 *        'struct regmap_bus' and serves exact same purpose.
 *         Use it only for "no-bus" cases.
 * @max_register: Optional, specifies the maximum valid register address.
 */
struct regmap_config {
    const char *name;

    int reg_bits;
    int reg_stride;
    int pad_bits;
    int val_bits;

    bool (*writeable_reg)(vmm_device_t *dev, uint32_t reg);
    bool (*readable_reg)(vmm_device_t *dev, uint32_t reg);
    bool (*volatile_reg)(vmm_device_t *dev, uint32_t reg);
    bool (*precious_reg)(vmm_device_t *dev, uint32_t reg);
    regmap_lock   lock;
    regmap_unlock unlock;
    void         *lock_arg;

    int (*reg_read)(void *context, uint32_t reg, uint32_t *val);
    int (*reg_write)(void *context, uint32_t reg, uint32_t val);

    bool fast_io;

    uint32_t                          max_register;
    const struct regmap_access_table *wr_table;
    const struct regmap_access_table *rd_table;
    const struct regmap_access_table *volatile_table;
    const struct regmap_access_table *precious_table;

    uint64_t read_flag_mask;
    uint64_t write_flag_mask;

    bool use_single_rw;
    bool can_multi_write;

    enum regmap_endian reg_format_endian;
    enum regmap_endian val_format_endian;
};

typedef int (*regmap_hw_write)(void *context, const void *data, size_t count);
typedef int (*regmap_hw_gather_write)(void *context, const void *reg, size_t reg_len, const void *val, size_t val_len);
typedef int (*regmap_hw_read)(void *context, const void *reg_buf, size_t reg_size, void *val_buf, size_t val_size);
typedef int (*regmap_hw_reg_read)(void *context, uint32_t reg, uint32_t *val);
typedef int (*regmap_hw_reg_write)(void *context, uint32_t reg, uint32_t val);
typedef int (*regmap_hw_reg_update_bits)(void *context, uint32_t reg, uint32_t mask, uint32_t val);
typedef void (*regmap_hw_free_context)(void *context);

/**
 * struct regmap_bus - Description of a hardware bus for the register map
 *                     infrastructure.
 *
 * @fast_io: Register IO is fast. Use a spinlock instead of a mutex
 *       to perform locking. This field is ignored if custom lock/unlock
 *       functions are used (see fields lock/unlock of
 *       struct regmap_config).
 * @write: Write operation.
 * @gather_write: Write operation with split register/value, return VMM_ERR_NOTSUPP
 *                if not implemented  on a given device.
 * @read: Read operation.  Data is returned in the buffer used to transmit
 *         data.
 * @reg_write: Write a single register value to the given register address. This
 *             write operation has to complete when returning from the function.
 * @reg_update_bits: Update bits operation to be used against volatile
 *                   registers, intended for devices supporting some mechanism
 *                   for setting clearing bits without having to
 *                   read/modify/write.
 * @reg_read: Read a single register value from a given register address.
 * @free_context: Free context.
 * @reg_format_endian_default: Default endianness for formatted register
 *     addresses. Used when the regmap_config specifies DEFAULT. If this is
 *     DEFAULT, BIG is assumed.
 * @val_format_endian_default: Default endianness for formatted register
 *     values. Used when the regmap_config specifies DEFAULT. If this is
 *     DEFAULT, BIG is assumed.
 * @max_raw_read: Max raw read size that can be used on the bus.
 * @max_raw_write: Max raw write size that can be used on the bus.
 */
struct regmap_bus {
    bool                      fast_io;
    regmap_hw_write           write;
    regmap_hw_gather_write    gather_write;
    regmap_hw_read            read;
    regmap_hw_reg_write       reg_write;
    regmap_hw_reg_read        reg_read;
    regmap_hw_reg_update_bits reg_update_bits;
    regmap_hw_free_context    free_context;
    uint8_t                   read_flag_mask;
    enum regmap_endian        reg_format_endian_default;
    enum regmap_endian        val_format_endian_default;
    size_t                    max_raw_read;
    size_t                    max_raw_write;
};

/*
 * __regmap_init functions.
 *
 * These functions take a lock key and name parameter, and should not be called
 * directly. Instead, use the regmap_init macros that generate a key and name
 * for each call.
 */
struct regmap *__regmap_init(vmm_device_t *dev, const struct regmap_bus *bus, void *bus_context, const struct regmap_config *config);
struct regmap *__regmap_init_mmio_clock(vmm_device_t *dev, const char *clock_id, void *regs, const struct regmap_config *config);
struct regmap *__devm_regmap_init(vmm_device_t *dev, const struct regmap_bus *bus, void *bus_context, const struct regmap_config *config);
struct regmap *__devm_regmap_init_mmio_clock(vmm_device_t *dev, const char *clock_id, void *regs, const struct regmap_config *config);

/**
 * regmap_init() - Initialise register map
 *
 * @dev: Device that will be interacted with
 * @bus: Bus-specific callbacks to use with device
 * @bus_context: Data passed to bus-specific callbacks
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer to
 * a struct regmap.  This function should generally not be called
 * directly, it should be called by bus-specific init functions.
 */
#define regmap_init(dev, bus, bus_context, config) __regmap_init(dev, bus, bus_context, config)
int regmap_attach_dev(vmm_device_t *dev, struct regmap *map, const struct regmap_config *config);

/**
 * regmap_init_mmio_clock() - Initialise register map with register clock
 *
 * @dev: Device that will be interacted with
 * @clock_id: register clock consumer ID
 * @regs: Pointer to memory-mapped IO region
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer to
 * a struct regmap.
 */
#define regmap_init_mmio_clock(dev, clock_id, regs, config)      __regmap_init_mmio_clock(dev, clock_id, regs, config)

/**
 * regmap_init_mmio() - Initialise register map
 *
 * @dev: Device that will be interacted with
 * @regs: Pointer to memory-mapped IO region
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer to
 * a struct regmap.
 */
#define regmap_init_mmio(dev, regs, config)                      regmap_init_mmio_clock(dev, NULL, regs, config)

/**
 * devm_regmap_init() - Initialise managed register map
 *
 * @dev: Device that will be interacted with
 * @bus: Bus-specific callbacks to use with device
 * @bus_context: Data passed to bus-specific callbacks
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer
 * to a struct regmap.  This function should generally not be called
 * directly, it should be called by bus-specific init functions.  The
 * map will be automatically freed by the device management code.
 */
#define devm_regmap_init(dev, bus, bus_context, config)          __devm_regmap_init(dev, bus, bus_context, config)

/**
 * devm_regmap_init_mmio_clock() - Initialise managed register map with clock
 *
 * @dev: Device that will be interacted with
 * @clock_id: register clock consumer ID
 * @regs: Pointer to memory-mapped IO region
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer
 * to a struct regmap.  The regmap will be automatically freed by the
 * device management code.
 */
#define devm_regmap_init_mmio_clock(dev, clock_id, regs, config) __devm_regmap_init_mmio_clock(dev, clock_id, regs, config)

/**
 * devm_regmap_init_mmio() - Initialise managed register map
 *
 * @dev: Device that will be interacted with
 * @regs: Pointer to memory-mapped IO region
 * @config: Configuration for register map
 *
 * The return value will be an VMM_ERR_RR_PTR() on error or a valid pointer
 * to a struct regmap.  The regmap will be automatically freed by the
 * device management code.
 */
#define devm_regmap_init_mmio(dev, regs, config)                 devm_regmap_init_mmio_clock(dev, NULL, regs, config)

void regmap_exit(struct regmap *map);

struct regmap *dev_get_regmap(vmm_device_t *dev, const char *name);

vmm_device_t *regmap_get_device(struct regmap *map);

int regmap_write(struct regmap *map, uint32_t reg, uint32_t val);

int regmap_raw_write(struct regmap *map, uint32_t reg, const void *val, size_t val_len);

int regmap_bulk_write(struct regmap *map, uint32_t reg, const void *val, size_t val_count);

int regmap_read(struct regmap *map, uint32_t reg, uint32_t *val);

int regmap_raw_read(struct regmap *map, uint32_t reg, void *val, size_t val_len);

int regmap_bulk_read(struct regmap *map, uint32_t reg, void *val, size_t val_count);

int regmap_update_bits_base(struct regmap *map, uint32_t reg, uint32_t mask, uint32_t val, bool *change, bool async, bool force);

int regmap_get_val_bytes(struct regmap *map);

int regmap_get_max_register(struct regmap *map);

int regmap_get_reg_stride(struct regmap *map);

bool   regmap_can_raw_write(struct regmap *map);
size_t regmap_get_raw_read_max(struct regmap *map);
size_t regmap_get_raw_write_max(struct regmap *map);

int regmap_parse_val(struct regmap *map, const void *buf, uint32_t *val);

/**
 * @brief 判断单个寄存器地址是否落在给定的访问区间之内。
 *
 * 把 reg 与 range 所指的两个边界比较：只有同时不小于 range_min 且不大于 range_max
 * 才算命中，供 readable、writeable、volatile、precious 等访问检查函数复用。
 *
 * @param[in] reg 待检查的寄存器地址
 * @param[in] range 指向 regmap_range 区间描述符的指针
 * @return 地址落在闭区间内返回真，否则返回假
 */
static inline bool regmap_reg_in_range(uint32_t reg, const struct regmap_range *range)
{
    return reg >= range->range_min && reg <= range->range_max;
}

bool regmap_reg_in_ranges(uint32_t reg, const struct regmap_range *ranges, uint32_t nranges);

#else

/*
 * These stubs should only ever be called by generic code which has
 * regmap based facilities, if they ever get called at runtime
 * something is going wrong and something probably needs to select
 * REGMAP.
 */

/**
 * @brief 向单个寄存器写入一个完整数值（未启用 REGMAP 时的退化桩）。
 *
 * 正常构建里该接口按配置的 val_bits 对 val 编码后经总线落到 reg 所指寄存器；本头
 * 的未启用分支不具备此能力，只登记一次 WARN_ON 便直接失败，不发起任何总线访问。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 被写入的寄存器地址，退化桩下被忽略
 * @param[in] val 待写入的寄存器数值，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID，表示当前构建不具备 regmap 能力
 */
static inline int regmap_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 以原始字节流方式向某寄存器起始的连续区域写入指定长度数据（退化桩）。
 *
 * 与按单值写的 regmap_write 不同，它跳过按值宽度的切分，把 val 指向的 val_len 个
 * 字节一次性交给总线；本分支仅触发 WARN_ON 并返回错误，既不读取也不发送任何字节。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 连续写入的起始寄存器地址，退化桩下被忽略
 * @param[in] val 待发送数据缓冲区，退化桩下被忽略
 * @param[in] val_len 待发送数据的字节长度，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_raw_write(struct regmap *map, uint32_t reg, const void *val, size_t val_len)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 按值元素个数批量写入自 reg 起的一组寄存器（退化桩）。
 *
 * 它把 val 视作 val_count 个值元素，依寄存器步长逐个落到连续寄存器，区别于
 * raw_write 的按字节计长；本分支只登记 WARN_ON 并返回错误。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 批量写入的起始寄存器地址，退化桩下被忽略
 * @param[in] val 存放若干值元素的源缓冲区，退化桩下被忽略
 * @param[in] val_count 值元素个数而非字节数，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_bulk_write(struct regmap *map, uint32_t reg, const void *val, size_t val_count)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 从单个寄存器读取一个完整数值（退化桩）。
 *
 * 正常构建下读取 reg 所指寄存器并按 val_bits 解码后写回 val 出参；本分支只触发
 * WARN_ON 并返回错误，出参 val 不会被改动。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 被读取的寄存器地址，退化桩下被忽略
 * @param[out] val 回存读回数值的目的指针，退化桩下保持不被写入
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_read(struct regmap *map, uint32_t reg, uint32_t *val)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 以原始字节流方式读取自 reg 起始的连续 val_len 个字节（退化桩）。
 *
 * 对应 raw_write 的读侧：不做值宽度切分，直接让总线把 val_len 个字节填入 val 缓冲；
 * 本分支仅登记 WARN_ON 并失败返回，缓冲区内容保持不变。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 连续读取的起始寄存器地址，退化桩下被忽略
 * @param[out] val 接收原始字节的目的缓冲区，退化桩下不被填充
 * @param[in] val_len 期望读取的字节长度，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_raw_read(struct regmap *map, uint32_t reg, void *val, size_t val_len)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 按值元素个数批量读取自 reg 起的一组寄存器（退化桩）。
 *
 * 与 raw_read 的按字节计长相对，它按 val_count 个值元素配合寄存器步长逐个采集到
 * val 缓冲；本分支只触发 WARN_ON 并返回错误，不执行任何读操作。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 批量读取的起始寄存器地址，退化桩下被忽略
 * @param[out] val 接收若干值元素的目的缓冲区，退化桩下不被填充
 * @param[in] val_count 期望读取的值元素个数而非字节数，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_bulk_read(struct regmap *map, uint32_t reg, void *val, size_t val_count)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 读改写或强制写位的基础实现，支持异步路径与是否回传变化（退化桩）。
 *
 * 正常构建里它先读 reg，用 mask 挑选需改动的位、以 val 填入，再依 force 决定新旧值
 * 相同时是否仍写回、依 async 决定是否走延迟刷出的缓存路径，并在 change 非空时回报
 * 位是否真的改变；regmap_update_bits 与 regmap_write_bits 两个宏正是分别以 force 为
 * 假和为真调用本函数。本分支只登记 WARN_ON 并失败返回，不触碰 map 也不写 change。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] reg 被更新的目标寄存器地址，退化桩下被忽略
 * @param[in] mask 需改动位的掩码，退化桩下被忽略
 * @param[in] val 掩码范围内要写入的新值，退化桩下被忽略
 * @param[out] change 可选出参，回传位是否发生改变，退化桩下不被写入
 * @param[in] async 是否走异步缓存写入路径，退化桩下被忽略
 * @param[in] force 即便新旧值相同是否仍强制写回，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_update_bits_base(struct regmap *map, uint32_t reg, uint32_t mask, uint32_t val, bool *change, bool async, bool force)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 查询单个寄存器值以字节为单位的宽度（退化桩）。
 *
 * 正常构建由 val_bits 换算成字节数，供批量与原始接口切分缓冲；本分支只触发 WARN_ON
 * 并返回错误，不给出任何长度。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_get_val_bytes(struct regmap *map)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 查询映射允许的最大有效寄存器地址（退化桩）。
 *
 * 正常构建返回配置里的 max_register 作为地址上界校验依据；本分支仅登记 WARN_ON 并
 * 失败返回，不提供任何边界。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_get_max_register(struct regmap *map)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 查询寄存器地址步长（退化桩）。
 *
 * 正常构建返回配置的 reg_stride，为 0 时按 1 处理，决定合法地址的对齐倍数；本分支
 * 只触发 WARN_ON 并返回错误。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @return 恒返回 VMM_ERR_INVALID
 */
static inline int regmap_get_reg_stride(struct regmap *map)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

/**
 * @brief 从原始字节缓冲里按总线字节序解析出一个寄存器值（退化桩）。
 *
 * 正常构建依据 map 的值端序把 buf 指向的若干字节还原成 val 出参，常在 raw_read 之后
 * 用于解码；本分支只登记 WARN_ON 并失败返回，出参 val 保持不被写回。
 *
 * @param[in] map 目标寄存器映射对象，退化桩下被忽略
 * @param[in] buf 存放已格式化字节序列的源缓冲，退化桩下不被解析
 * @param[out] val 接收解析结果的目的指针，退化桩下不被写入
 * @return 恒返回 VMM_ERR_INVALID
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int regmap_parse_val(struct regmap *map, const void *buf, uint32_t *val)
{
    WARN_ON(1);
    return VMM_ERR_INVALID;
}

#endif

#endif /* __REGMAP_H_ */
