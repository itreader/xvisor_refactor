/**
 * @file tests/common/basic/libfdt/fdt_support.h
 * @brief 中文简要说明
 */
/*
 * (C) Copyright 2007
 * Gerald Van Baren, Custom IDEAS, vanbaren@cideas.com
 *
 * See file CREDITS for list of people who contributed to this
 * project.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston,
 * MA 02111-1307 USA
 */

/**
 * @file fdt_support.h
 * @author Gerald Van Baren (Custom IDEAS, vanbaren@cideas.com)
 * @brief 设备树 fixup 辅助接口（basic 测试镜像使用）的头文件
 *
 * @details 在 libfdt 之上声明引导期"修补"设备树所需的例程：向 /chosen、
 *          /memory、/aliases 等节点写入 bootargs、initrd 地址、reg 等属性。
 *          这些接口多数直接调用 libfdt 的读写函数，因此传入的 `fdt`/`blob`
 *          必须是有可写余量的 blob；节点偏移（`nodeoffset`）是结构块内的
 *          字节偏移，属性长度（`len`、`plen`）以字节计，而需要写入的数值
 *          属性值统一由被调用方用 `cpu_to_fdt32`/`cpu_to_fdt64` 转成大端。
 *          `force` 参数表示即使属性已存在也要覆盖。错误码沿用 libfdt 约定：
 *          负数的绝对值取自 `FDT_ERR_*`。本文件中的内联函数编译进 "basic"
 *          裸机测试镜像，供其引导阶段的设备树 fixup 使用。
 */
#ifndef __FDT_SUPPORT_H
#define __FDT_SUPPORT_H

#include <basic_string.h>
#include <libfdt/fdt.h>
#include <libfdt/libfdt_env.h>

/**
 * @brief  把十六进制字符串解析为 64 位无符号数
 *
 * @details 名字沿用 U-Boot 设备树代码中的 `strtoul`，但与标准 C 库的
 *          `strtoul` 语义不同：实现只调用 `basic_hexstr2ulonglong`，
 *          因此恒按 16 进制解析，`ptr`、`ign` 两个参数被完全忽略，
 *          结果通过 `value` 输出而非返回值（函数本身为 void）。
 *
 * @param[in]  s     待解析的十六进制字符串
 * @param[in]  ptr   未使用（保留以匹配原接口签名）
 * @param[in]  ign   未使用（原接口中代表进制基数）
 * @param[out] value 输出解析得到的 64 位数值
 */
static void inline strtoul(char *s, void *ptr, int ign, uint64_t *value)
{
    *value = basic_hexstr2ulonglong(s);
}

uint32_t fdt_getprop_u32_default(const void *fdt, const char *path, const char *prop, const uint32_t dflt);
int      fdt_chosen(void *fdt, int force, char *linux_cmdline);
int      fdt_initrd(void *fdt, uint64_t initrd_start, uint64_t initrd_end, int force);
void     do_fixup_by_path(void *fdt, const char *path, const char *prop, const void *val, int len, int create);
void     do_fixup_by_path_u32(void *fdt, const char *path, const char *prop, uint32_t val, int create);

/**
 * @brief  按路径把某属性设置为给定字符串
 *
 * @details 转调 `do_fixup_by_path`，写入长度取 `strlen(status) + 1`，
 *          即把结尾的 '\0' 一并存入属性；`create` 固定为 1，因此属性
 *          不存在时会被创建。失败只在 `do_fixup_by_path` 内部打印告警，
 *          本函数不返回错误码。
 *
 * @param[in] fdt   可写的设备树 blob
 * @param[in] path  节点路径（绝对路径或以别名开头）
 * @param[in] prop  属性名
 * @param[in] status 以 '\0' 结尾的属性值字符串
 */
static inline void do_fixup_by_path_string(void *fdt, const char *path, const char *prop, const char *status)
{
    do_fixup_by_path(fdt, path, prop, status, strlen(status) + 1, 1);
}

void do_fixup_by_prop(void *fdt, const char *pname, const void *pval, int plen, const char *prop, const void *val, int len, int create);
void do_fixup_by_prop_u32(void *fdt, const char *pname, const void *pval, int plen, const char *prop, uint32_t val, int create);
void do_fixup_by_compat(void *fdt, const char *compat, const char *prop, const void *val, int len, int create);
void do_fixup_by_compat_u32(void *fdt, const char *compat, const char *prop, uint32_t val, int create);
int  fdt_fixup_memory(void *blob, uint64_t start, uint64_t size);
int  fdt_fixup_memory_banks(void *blob, uint64_t start[], uint64_t size[], int banks);
void fdt_fixup_ethernet(void *fdt);
int  fdt_find_and_setprop(void *fdt, const char *node, const char *prop, const void *val, int len, int create);
void fdt_fixup_qe_firmware(void *fdt);

#ifdef CONFIG_OF_BOARD_SETUP
void ft_board_setup(void *blob, bd_t *bd);
void ft_cpu_setup(void *blob, bd_t *bd);
void ft_pci_setup(void *blob, bd_t *bd);
#endif

void set_working_fdt_addr(void *addr);
int  fdt_resize(void *blob);
int  fdt_increase_size(void *fdt, int add_len);

int fdt_fixup_nor_flash_size(void *blob);

void     fdt_fixup_mtdparts(void *fdt, void *node_info, int node_info_size);
void     fdt_del_node_and_alias(void *blob, const char *alias);
uint64_t fdt_translate_address(void *blob, int node_offset, const uint32_t *in_addr);
int      fdt_node_offset_by_compat_reg(void *blob, const char *compat, uint64_t compat_off);
int      fdt_alloc_phandle(void *blob);
int      fdt_set_phandle(void *fdt, int nodeoffset, uint32_t phandle);
uint32_t fdt_create_phandle(void *fdt, int nodeoffset);
int      fdt_add_edid(void *blob, const char *compat, unsigned char *buf);

int      fdt_verify_alias_address(void *fdt, int anode, const char *alias, uint64_t addr);
uint64_t fdt_get_base_address(void *fdt, int node);

/**
 * @brief 节点 status 属性的取值集合
 *
 * @details 由 `fdt_set_node_status` 转换成相应的字符串写入节点的 "status"
 *          属性；仅 `FDT_STATUS_FAIL_ERROR_CODE` 会用到附带的错误码，
 *          生成形如 "fail-<error_code>" 的字符串。
 */
enum fdt_status {
    FDT_STATUS_OKAY,             /**< "okay"：节点启用 */
    FDT_STATUS_DISABLED,         /**< "disabled"：节点禁用 */
    FDT_STATUS_FAIL,             /**< "fail"：节点初始化失败 */
    FDT_STATUS_FAIL_ERROR_CODE,  /**< "fail-<error_code>"：带错误码的失败 */
};

int fdt_set_node_status(void *fdt, int nodeoffset, enum fdt_status status, uint32_t error_code);

/**
 * @brief  把节点 status 设为 "okay"
 *
 * @details 转调 `fdt_set_node_status`，状态为 `FDT_STATUS_OKAY`、
 *          错误码固定为 0。
 *
 * @param[in] fdt       可写的设备树 blob
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return `fdt_set_node_status` 的返回值：0 成功，负值为错误码
 */
static inline int fdt_status_okay(void *fdt, int nodeoffset)
{
    return fdt_set_node_status(fdt, nodeoffset, FDT_STATUS_OKAY, 0);
}

/**
 * @brief  把节点 status 设为 "disabled"
 *
 * @details 转调 `fdt_set_node_status`，状态为 `FDT_STATUS_DISABLED`、
 *          错误码固定为 0。
 *
 * @param[in] fdt       可写的设备树 blob
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return `fdt_set_node_status` 的返回值：0 成功，负值为错误码
 */
static inline int fdt_status_disabled(void *fdt, int nodeoffset)
{
    return fdt_set_node_status(fdt, nodeoffset, FDT_STATUS_DISABLED, 0);
}

int fdt_set_status_by_alias(void *fdt, const char *alias, enum fdt_status status, uint32_t error_code);

/**
 * @brief  按别名把目标节点 status 设为 "okay"
 *
 * @details 转调 `fdt_set_status_by_alias`，状态为 `FDT_STATUS_OKAY`、
 *          错误码固定为 0。
 *
 * @param[in] fdt   可写的设备树 blob
 * @param[in] alias 别名名，或等价的节点路径（由 `fdt_path_offset` 解析）
 *
 * @return `fdt_set_status_by_alias` 的返回值：0 成功，负值为路径解析
 *         或属性写入的错误码
 */
static inline int fdt_status_okay_by_alias(void *fdt, const char *alias)
{
    return fdt_set_status_by_alias(fdt, alias, FDT_STATUS_OKAY, 0);
}

/**
 * @brief  按别名把目标节点 status 设为 "disabled"
 *
 * @details 转调 `fdt_set_status_by_alias`，状态为 `FDT_STATUS_DISABLED`、
 *          错误码固定为 0。
 *
 * @param[in] fdt   可写的设备树 blob
 * @param[in] alias 别名名，或等价的节点路径（由 `fdt_path_offset` 解析）
 *
 * @return `fdt_set_status_by_alias` 的返回值：0 成功，负值为路径解析
 *         或属性写入的错误码
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int fdt_status_disabled_by_alias(void *fdt, const char *alias)
{
    return fdt_set_status_by_alias(fdt, alias, FDT_STATUS_DISABLED, 0);
}

#endif /* ifndef __FDT_SUPPORT_H */
