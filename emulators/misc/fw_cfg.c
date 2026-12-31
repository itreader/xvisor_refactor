/**
 *
 * Copyright (c) 2014 Himanshu Chauhan
 * All rights reserved.
 *
 * QEMU Firmware configuration device emulation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 * Original Copyright:
 * Copyright (c) 2008 Gleb Natapov
 *
 * Adapted for Xvisor from qemu/hw/nvram/fw_cfg.c
 *
 * @file fw_cfg.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief QEMU 风格固件配置（fw_cfg）模拟器
 *
 * @details 本源文件模拟 QEMU 的 fw_cfg 引导配置接口：guest 通过两个
 *          I/O 端口（偏移 0 的控制口选择条目 key，偏移 1 的数据口按字节
 *          读写当前条目）读取签名、CPU 数、引导菜单等固件配置项，也可
 *          向写通道条目提交数据并在写满后触发回调。条目分为普通架构、
 *          本地架构两组，每组又区分读通道与写通道，文件类条目由
 *          FW_CFG_FILE_DIR 目录表统一索引。
 */

#include <emu/fw_cfg.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name fw_cfg 接口尺寸与设备命名
 *  @{
 */
#define FW_CFG_SIZE      2                  /**< 模拟设备 I/O 窗口大小（字节），当前实现未使用 */
#define FW_CFG_DATA_SIZE 1                  /**< 数据窗口宽度（字节），当前实现未使用 */
#define FW_CFG_NAME      "fw_cfg"           /**< 设备名称 */
#define FW_CFG_PATH      "/machine/" FW_CFG_NAME /**< 设备在机型树中的路径，当前实现未使用 */
/** @} */

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "Firmware Configuration Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (0)
#define MODULE_INIT      fwcfg_emulator_init
#define MODULE_EXIT      fwcfg_emulator_exit

/**
 * @brief fw_cfg 条目描述：一个 key 对应的数据缓冲区及其回调
 *
 * @details 读通道条目使用 read_callback（每次读取字节时通知），
 *          写通道条目使用 callback（缓冲区被写满时通知）。
 */
typedef struct fw_cfg_entry {
    uint32_t          len;             /**< 数据缓冲区长度（字节） */
    uint8_t          *data;            /**< 数据缓冲区指针，NULL 表示条目未登记 */
    void             *callback_opaque; /**< 传给回调的不透明参数 */
    FWCfgCallback     callback;        /**< 写通道回调：条目写满时触发 */
    FWCfgReadCallback read_callback;   /**< 读通道回调：每次读取字节前触发 */
} fw_cfg_entry_t;

/**
 * @brief fw_cfg 模拟器状态
 *
 * @details entries 第一维由 key 的 FW_CFG_ARCH_LOCAL 位决定（0 为公共
 *          架构条目，1 为本地架构条目），第二维为掩掉通道/架构位后的
 *          条目索引；files 为懒分配的 FW_CFG_FILE_DIR 文件目录表。
 */
struct fw_cfg_state {
    uint32_t        ctl_iobase, data_iobase; /**< 控制口与数据口基地址（当前实现未使用） */
    fw_cfg_entry_t  entries[2][FW_CFG_MAX_ENTRY]; /**< 条目表：[架构][索引] */
    fw_cfg_files_t *files;                   /**< 文件目录表，首次添加文件时分配 */
    uint16_t        cur_entry;               /**< 当前选中的 key，未命中时为 FW_CFG_INVALID */
    uint32_t        cur_offset;              /**< 当前条目内的读写偏移 */
};

/**
 * @brief          登记"引导失败等待"文件，提示固件延时后再重启
 *
 * @details        以 4 字节数据（值为 5，单位秒）注册 etc/boot-fail-wait
 *                 条目，供 guest 固件在引导失败时读取重启等待时间。
 *
 * @param[in,out]  s fw_cfg 状态指针
 */
static void fw_cfg_reboot(fw_cfg_state_t *s)
{
    /* 引导失败后 5 秒重启 */
    uint32_t reboot_time = 5;
    fw_cfg_add_file(s, "etc/boot-fail-wait", &reboot_time, 4);
}

/**
 * @brief          向当前选中的写通道条目写入一个字节
 *
 * @details        仅当 cur_entry 带有 FW_CFG_WRITE_CHANNEL 标志、条目登记了
 *                 写回调且 cur_offset 尚未到达条目末尾时才写入；一旦写满
 *                 e->len 字节，即以条目数据触发回调并把偏移复位为 0。
 *
 * @param[in,out]  s     fw_cfg 状态指针
 * @param[in]      value 写入数据窗口的 8 位数据
 */
static void fw_cfg_write(fw_cfg_state_t *s, uint8_t value)
{
    int             arch = !!(s->cur_entry & FW_CFG_ARCH_LOCAL);
    fw_cfg_entry_t *e    = &s->entries[arch][s->cur_entry & FW_CFG_ENTRY_MASK];

    if (s->cur_entry & FW_CFG_WRITE_CHANNEL && e->callback && s->cur_offset < e->len) {
        e->data[s->cur_offset++] = value;

        if (s->cur_offset == e->len) {
            e->callback(e->callback_opaque, e->data);
            s->cur_offset = 0;
        }
    }
}

/**
 * @brief          选中指定 key 的条目并复位条目内偏移
 *
 * @param[in,out]  s   fw_cfg 状态指针
 * @param[in]      key 待选中的条目编号（含架构位与写通道位）
 *
 * @return         1 表示选中成功；0 表示索引超出 FW_CFG_MAX_ENTRY，
 *                 此时 cur_entry 被置为 FW_CFG_INVALID
 */
static int fw_cfg_select(fw_cfg_state_t *s, uint16_t key)
{
    int ret;

    s->cur_offset = 0;

    if ((key & FW_CFG_ENTRY_MASK) >= FW_CFG_MAX_ENTRY) {
        s->cur_entry = FW_CFG_INVALID;
        ret          = 0;
    } else {
        s->cur_entry = key;
        ret          = 1;
    }

    return ret;
}

/**
 * @brief          读取当前选中条目的下一个字节
 *
 * @details        若条目登记了读回调，则在取出字节前以当前偏移调用该回调，
 *                 便于宿主按需刷新条目内容（例如动态填充的文件数据）。
 *
 * @param[in,out]  s fw_cfg 状态指针
 *
 * @return         条目中的下一个字节；条目为 FW_CFG_INVALID、未登记数据
 *                 或偏移已越过条目末尾时返回 0
 */
static uint8_t fw_cfg_read(fw_cfg_state_t *s)
{
    int             arch = !!(s->cur_entry & FW_CFG_ARCH_LOCAL);
    fw_cfg_entry_t *e    = &s->entries[arch][s->cur_entry & FW_CFG_ENTRY_MASK];
    uint8_t         ret;

    if (s->cur_entry == FW_CFG_INVALID || !e->data || s->cur_offset >= e->len) {
        ret = 0;
    } else {
        if (e->read_callback) {
            e->read_callback(e->callback_opaque, s->cur_offset);
        }

        ret = e->data[s->cur_offset++];
    }

    return ret;
}

/**
 * @brief          数据窗口读接口：取出当前条目的下一个字节
 *
 * @param[in]      opaque fw_cfg 状态指针（模拟设备私有数据）
 * @param[in]      addr   被访问的地址（实现忽略，读取位置由 cur_offset 决定）
 *
 * @return         fw_cfg_read 返回的字节零扩展为 uint64_t
 */
static uint64_t fw_cfg_data_mem_read(void *opaque, physical_addr_t addr)
{
    return fw_cfg_read(opaque);
}

/**
 * @brief          数据窗口写接口：向当前写通道条目写入一个字节
 *
 * @param[in]      opaque fw_cfg 状态指针（模拟设备私有数据）
 * @param[in]      value  写入值，低 8 位有效，高位被截断
 */
static void fw_cfg_data_mem_write(void *opaque, uint64_t value)
{
    fw_cfg_write(opaque, (uint8_t)value);
}

/**
 * @brief          控制窗口写接口：以写入值作为 key 选中条目
 *
 * @param[in]      opaque fw_cfg 状态指针（模拟设备私有数据）
 * @param[in]      value  条目 key，低 16 位有效，高位被截断
 */
static void fw_cfg_ctl_mem_write(void *opaque, uint64_t value)
{
    fw_cfg_select(opaque, (uint16_t)value);
}

/**
 * @brief          登记一个带读回调的条目
 *
 * @details        条目数据缓冲区由调用方持有，本函数仅保存指针不复制内容；
 *                 每次 guest 读取该条目字节前都会调用 callback。
 *
 * @param[in,out]  s               fw_cfg 状态指针
 * @param[in]      key             条目编号（含架构位与写通道位）
 * @param[in]      callback        读回调，可为 NULL
 * @param[in]      callback_opaque 传给读回调的不透明参数
 * @param[in]      data            条目数据缓冲区指针
 * @param[in]      len             缓冲区长度（字节），截断为 32 位保存
 *
 * @return         VMM_OK 表示登记成功；VMM_ERR_FAIL 表示参数校验未通过
 *
 * @note           越界判断使用 `key >= FW_CFG_MAX_ENTRY && len > 0xffffffff`，
 *                 逻辑与预期（应为 ||）不符，实际几乎不会返回失败，见代码问题报告。
 */
static int fw_cfg_add_bytes_read_callback(fw_cfg_state_t *s, uint16_t key, FWCfgReadCallback callback, void *callback_opaque, void *data, size_t len)
{
    int arch = !!(key & FW_CFG_ARCH_LOCAL);

    key &= FW_CFG_ENTRY_MASK;

    if (key >= FW_CFG_MAX_ENTRY && len > 0xffffffff) {
        return VMM_ERR_FAIL;
    }

    s->entries[arch][key].data            = data;
    s->entries[arch][key].len             = (uint32_t)len;
    s->entries[arch][key].read_callback   = callback;
    s->entries[arch][key].callback_opaque = callback_opaque;

    return VMM_OK;
}

/**
 * @brief          登记一个不带读回调的条目
 *
 * @param[in,out]  s   fw_cfg 状态指针
 * @param[in]      key 条目编号
 * @param[in]      data 条目数据缓冲区指针（由调用方持有）
 * @param[in]      len  缓冲区长度（字节）
 *
 * @return         透传 fw_cfg_add_bytes_read_callback 的返回码
 */
int fw_cfg_add_bytes(fw_cfg_state_t *s, uint16_t key, void *data, size_t len)
{
    return fw_cfg_add_bytes_read_callback(s, key, NULL, NULL, data, len);
}

/**
 * @brief          以字符串形式登记条目
 *
 * @details        复制长度取 strlen(value)+1，即包含结尾 '\0'；
 *                 拷贝缓冲区由 vmm_zalloc 分配，交由条目持有。
 *
 * @param[in,out]  s     fw_cfg 状态指针
 * @param[in]      key   条目编号
 * @param[in]      value 以 '\0' 结尾的字符串，不可为 NULL
 *
 * @return         透传 fw_cfg_add_bytes 的返回码
 *
 * @note           未检查 vmm_zalloc 的分配结果，内存不足时 memcpy 会解引用空指针。
 */
int fw_cfg_add_string(fw_cfg_state_t *s, uint16_t key, const char *value)
{
    size_t   size     = strlen(value) + 1;
    uint8_t *data_dup = vmm_zalloc(size);

    memcpy(data_dup, value, size);

    return fw_cfg_add_bytes(s, key, data_dup, size);
}

/**
 * @brief          以 16 位小端数值登记条目
 *
 * @param[in,out]  s     fw_cfg 状态指针
 * @param[in]      key   条目编号
 * @param[in]      value 主机字节序的 16 位数值，内部转换为客户机可读的小端序
 *
 * @return         透传 fw_cfg_add_bytes 的返回码
 *
 * @note           未检查 vmm_zalloc 的分配结果。
 */
int fw_cfg_add_i16(fw_cfg_state_t *s, uint16_t key, uint16_t value)
{
    uint16_t *copy;

    copy  = vmm_zalloc(sizeof(value));
    *copy = vmm_cpu_to_le16(value);
    return fw_cfg_add_bytes(s, key, copy, sizeof(value));
}

/**
 * @brief          以 32 位小端数值登记条目
 *
 * @param[in,out]  s     fw_cfg 状态指针
 * @param[in]      key   条目编号
 * @param[in]      value 主机字节序的 32 位数值，内部转换为客户机可读的小端序
 *
 * @return         透传 fw_cfg_add_bytes 的返回码
 *
 * @note           未检查 vmm_zalloc 的分配结果。
 */
int fw_cfg_add_i32(fw_cfg_state_t *s, uint16_t key, uint32_t value)
{
    uint32_t *copy;

    copy  = vmm_zalloc(sizeof(value));
    *copy = vmm_cpu_to_le32(value);
    return fw_cfg_add_bytes(s, key, copy, sizeof(value));
}

/**
 * @brief          以 64 位小端数值登记条目
 *
 * @param[in,out]  s     fw_cfg 状态指针
 * @param[in]      key   条目编号
 * @param[in]      value 主机字节序的 64 位数值，内部转换为客户机可读的小端序
 *
 * @return         透传 fw_cfg_add_bytes 的返回码
 *
 * @note           未检查 vmm_zalloc 的分配结果。
 */
int fw_cfg_add_i64(fw_cfg_state_t *s, uint16_t key, uint64_t value)
{
    uint64_t *copy;

    copy  = vmm_zalloc(sizeof(value));
    *copy = vmm_cpu_to_le64(value);
    return fw_cfg_add_bytes(s, key, copy, sizeof(value));
}

/**
 * @brief          登记一个写通道条目并安装写满回调
 *
 * @details        与 fw_cfg_add_bytes_read_callback 的区别在于安装的是
 *                 fw_cfg_write 使用的 callback（写通道），因此 key 必须带
 *                 FW_CFG_WRITE_CHANNEL 位；条目被写满 len 字节后，回调会以
 *                 callback_opaque 和条目缓冲区为参数被调用。
 *
 * @param[in,out]  s               fw_cfg 状态指针
 * @param[in]      key             条目编号，必须包含 FW_CFG_WRITE_CHANNEL 位
 * @param[in]      callback        写满回调
 * @param[in]      callback_opaque 传给写满回调的不透明参数
 * @param[in]      data            条目数据缓冲区指针（由调用方持有）
 * @param[in]      len             缓冲区长度（字节），截断为 32 位保存
 *
 * @return         VMM_OK 表示登记成功；VMM_ERR_FAIL 表示 key 不是写通道
 *                 或参数校验未通过
 *
 * @note           越界判断同样使用 && 连接两个条件，实际几乎不会返回失败。
 */
int fw_cfg_add_callback(fw_cfg_state_t *s, uint16_t key, FWCfgCallback callback, void *callback_opaque, void *data, size_t len)
{
    int arch = !!(key & FW_CFG_ARCH_LOCAL);

    if (!(key & FW_CFG_WRITE_CHANNEL)) {
        return VMM_ERR_FAIL;
    }

    key &= FW_CFG_ENTRY_MASK;

    if (key >= FW_CFG_MAX_ENTRY && len > 0xffffffff) {
        return VMM_ERR_FAIL;
    }

    s->entries[arch][key].data            = data;
    s->entries[arch][key].len             = (uint32_t)len;
    s->entries[arch][key].callback_opaque = callback_opaque;
    s->entries[arch][key].callback        = callback;

    return VMM_OK;
}

/**
 * @brief          以文件形式登记一个可读条目并更新文件目录表
 *
 * @details        首次调用时分配 FW_CFG_FILE_DIR 目录表并把表本身注册为条目；
 *                 随后把文件放入首个空闲槽位（key = FW_CFG_FILE_FIRST + index），
 *                 写入文件名、大端长度与供 guest 选择的 key 值，最后把目录
 *                 count 自增并以大端保存。若目录中已存在同名文件，则仅打印
 *                 重复提示并直接返回，不再更新该槽位的长度与 select 字段。
 *
 * @param[in,out]  s               fw_cfg 状态指针
 * @param[in]      filename        文件路径名，写入目录项的 name 字段
 * @param[in]      callback        读回调，可为 NULL
 * @param[in]      callback_opaque 传给读回调的不透明参数
 * @param[in]      data            文件内容缓冲区指针（由调用方持有）
 * @param[in]      len             文件长度（字节）
 *
 * @return         VMM_OK 表示登记成功（含同名文件被忽略的情况）；
 *                 VMM_ERR_FAIL 表示文件槽位 FW_CFG_FILE_SLOTS 已用尽
 *
 * @note           文件名以 strcpy 写入定长 56 字节的 name 字段，超长将越界。
 */
int fw_cfg_add_file_callback(fw_cfg_state_t *s, const char *filename, FWCfgReadCallback callback, void *callback_opaque, void *data, size_t len)
{
    int    i, index;
    size_t dsize;

    if (!s->files) {
        dsize    = sizeof(uint32_t) + sizeof(fw_cfg_file_t) * FW_CFG_FILE_SLOTS;
        s->files = vmm_zalloc(dsize);
        fw_cfg_add_bytes(s, FW_CFG_FILE_DIR, s->files, dsize);
    }

    index = vmm_be32_to_cpu(s->files->count);

    if (index >= FW_CFG_FILE_SLOTS) {
        return VMM_ERR_FAIL;
    }

    fw_cfg_add_bytes_read_callback(s, FW_CFG_FILE_FIRST + index, callback, callback_opaque, data, len);

    strcpy(s->files->f[index].name, filename);

    for (i = 0; i < index; i++) {
        if (strcmp(s->files->f[index].name, s->files->f[i].name) == 0) {
            vmm_printf("%s: Duplicate entry\n", __func__);
            return VMM_OK;
        }
    }

    s->files->f[index].size   = vmm_cpu_to_be32(len);
    s->files->f[index].select = vmm_cpu_to_be16(FW_CFG_FILE_FIRST + index);

    s->files->count           = vmm_cpu_to_be32(index + 1);

    return VMM_OK;
}

/**
 * @brief          以文件形式登记一个不带读回调的可读条目
 *
 * @param[in,out]  s        fw_cfg 状态指针
 * @param[in]      filename 文件路径名
 * @param[in]      data     文件内容缓冲区指针（由调用方持有）
 * @param[in]      len      文件长度（字节）
 *
 * @return         透传 fw_cfg_add_file_callback 的返回码
 */
int fw_cfg_add_file(fw_cfg_state_t *s, const char *filename, void *data, size_t len)
{
    return fw_cfg_add_file_callback(s, filename, NULL, NULL, data, len);
}

/**
 * @brief          模拟设备 8 位读回调：读取数据窗口的当前字节
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移（fw_cfg 读实现忽略该值）
 * @param[out]     dst    读出字节存放地址
 *
 * @return         恒为 VMM_OK
 *
 * @note           16/32 位读同样只消耗一个字节，不是一次完整的宽寄存器读。
 */
static int fwcfg_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    /* 读取当前选中条目的下一个字节 */
    *dst = fw_cfg_data_mem_read(edev->private, offset);

    return VMM_OK;
}

/**
 * @brief          模拟设备 16 位读回调：取一个字节并零扩展后写出
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移（fw_cfg 读实现忽略该值）
 * @param[out]     dst    读出值存放地址，高 8 位恒为 0
 *
 * @return         恒为 VMM_OK
 */
static int fwcfg_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    /* 仅消耗一个字节，高字节为 0 */
    *dst = (uint16_t)fw_cfg_data_mem_read(edev->private, offset);

    return VMM_OK;
}

/**
 * @brief          模拟设备 32 位读回调：取一个字节并零扩展后写出
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移（fw_cfg 读实现忽略该值）
 * @param[out]     dst    读出值存放地址，高 24 位恒为 0
 *
 * @return         恒为 VMM_OK
 */
static int fwcfg_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    /* 仅消耗一个字节，高 24 位为 0 */
    *dst = (uint32_t)fw_cfg_data_mem_read(edev->private, offset);
    return VMM_OK;
}

/**
 * @brief          模拟设备 8 位写回调：按偏移分派到控制口或数据口
 *
 * @details        偏移 0 视为控制口，用写入值选中条目；偏移 1 视为数据口，
 *                 向当前写通道条目写入一个字节。
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移，仅 0（控制）与 1（数据）有效
 * @param[in]      src    写入的 8 位数据
 *
 * @return         VMM_OK 表示写入被接受；VMM_ERR_FAIL 表示偏移超出窗口
 */
static int fwcfg_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    switch (offset) {
        case 0:
            fw_cfg_ctl_mem_write(edev->private, src);
            break;

        case 1:
            fw_cfg_data_mem_write(edev->private, src);
            break;

        default:
            return VMM_ERR_FAIL;
    }

    /* 其余情况不产生副作用，直接忽略 */
    return VMM_OK;
}

/**
 * @brief          模拟设备 16 位写回调：按偏移分派到控制口或数据口
 *
 * @details        偏移 0 时整个 16 位值作为 key 选中条目；偏移 1 时仅低 8 位
 *                 写入数据窗口一次。
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移，仅 0（控制）与 1（数据）有效
 * @param[in]      src    写入的 16 位数据
 *
 * @return         VMM_OK 表示写入被接受；VMM_ERR_FAIL 表示偏移超出窗口
 */
static int fwcfg_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    switch (offset) {
        case 0:
            fw_cfg_ctl_mem_write(edev->private, src);
            break;

        case 1:
            fw_cfg_data_mem_write(edev->private, src);
            break;

        default:
            return VMM_ERR_FAIL;
    }

    /* 其余情况不产生副作用，直接忽略 */
    return VMM_OK;
}

/**
 * @brief          模拟设备 32 位写回调：按偏移分派到控制口或数据口
 *
 * @details        偏移 0 时整个 32 位值截断为 16 位 key 选中条目；偏移 1 时
 *                 仅最低字节写入数据窗口一次。
 *
 * @param[in]      edev   模拟设备实例，其 private 为 fw_cfg 状态指针
 * @param[in]      offset 设备窗口内偏移，仅 0（控制）与 1（数据）有效
 * @param[in]      src    写入的 32 位数据
 *
 * @return         VMM_OK 表示写入被接受；VMM_ERR_FAIL 表示偏移超出窗口
 */
static int fwcfg_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    switch (offset) {
        case 0:
            fw_cfg_ctl_mem_write(edev->private, src);
            break;

        case 1:
            fw_cfg_data_mem_write(edev->private, src);
            break;

        default:
            return VMM_ERR_FAIL;
    }

    /* 其余情况不产生副作用，直接忽略 */
    return VMM_OK;
}

/**
 * @brief          模拟设备复位回调：把当前条目重新选回 key 0（签名）
 *
 * @param[in]      edev 模拟设备实例，其 private 为 fw_cfg 状态指针
 *
 * @return         恒为 VMM_OK（未检查 fw_cfg_select 的选中结果）
 */
static int fwcfg_emulator_reset(vmm_emulate_device_t *edev)
{
    fw_cfg_select(edev->private, 0);

    return VMM_OK;
}

/**
 * @brief          模拟设备探测回调：分配状态并预置固定固件配置项
 *
 * @details        依次登记签名 "QEMU"、无图形设备（FW_CFG_NOGRAPHIC=1）、
 *                 CPU 数 1、关闭引导菜单，并注册引导失败重启等待文件，
 *                 最后把状态挂到 edev->private。
 *
 * @param[in]      guest 宿主客户机实例（本实现未使用）
 * @param[in,out]  edev  模拟设备实例，成功后 private 指向新建状态
 * @param[in]      eid   设备树匹配项（本实现未使用）
 *
 * @return         VMM_OK 表示探测成功；VMM_ERR_NOMEM 表示状态分配失败
 */
static int fwcfg_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    fw_cfg_state_t *s;

    s = vmm_zalloc(sizeof(fw_cfg_state_t));

    if (!s) {
        return VMM_ERR_NOMEM;
    }

    fw_cfg_add_bytes(s, FW_CFG_SIGNATURE, (char *)"QEMU", 4);
    fw_cfg_add_i16(s, FW_CFG_NOGRAPHIC, 1);

    /* SMP 待办：支持多处理器后需改为实际 vCPU 数 */
    fw_cfg_add_i16(s, FW_CFG_NB_CPUS, 1);
    /* 不显示引导菜单 */
    fw_cfg_add_i16(s, FW_CFG_BOOT_MENU, 0);
    fw_cfg_reboot(s);

    edev->private = s;

    return VMM_OK;
}

/**
 * @brief          模拟设备移除回调：释放 fw_cfg 状态并清空私有指针
 *
 * @param[in,out]  edev 模拟设备实例
 *
 * @return         恒为 VMM_OK
 *
 * @note           仅释放状态结构本身，条目引用的外部缓冲区与目录表不会被释放。
 */
static int fwcfg_emulator_remove(vmm_emulate_device_t *edev)
{
    if (edev->private) {
        vmm_free(edev->private);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：以 type="misc" 且 compatible="fwcfg" 命中本模拟器 */
static struct vmm_device_tree_nodeid fwcfg_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "fwcfg",
     },
    {/* 列表结束 */                     },
};

/** @brief fw_cfg 模拟器对象：声明名称、匹配表、字节序及各读写/复位/移除回调 */
static vmm_emulator_t fwcfg_emulator = {
    .name        = "fwcfg",
    .match_table = fwcfg_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = fwcfg_emulator_probe,
    .read8       = fwcfg_emulator_read8,
    .write8      = fwcfg_emulator_write8,
    .read16      = fwcfg_emulator_read16,
    .write16     = fwcfg_emulator_write16,
    .read32      = fwcfg_emulator_read32,
    .write32     = fwcfg_emulator_write32,
    .reset       = fwcfg_emulator_reset,
    .remove      = fwcfg_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 fw_cfg 模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码
 */
static int __init fwcfg_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&fwcfg_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit fwcfg_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&fwcfg_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
