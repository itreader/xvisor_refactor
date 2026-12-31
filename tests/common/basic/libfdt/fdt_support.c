/**
 * @file tests/common/basic/libfdt/fdt_support.c
 * @brief 中文简要说明
 */
/*
 * (C) Copyright 2007
 * Gerald Van Baren, Custom IDEAS, vanbaren@cideas.com
 *
 * Copyright 2010-2011 Freescale Semiconductor, Inc.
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
 * @file fdt_support.c
 * @author Gerald Van Baren (Custom IDEAS, vanbaren@cideas.com)
 * @author Freescale Semiconductor, Inc.
 * @brief 面向引导流程的设备树 fixup 例程（basic 测试镜像中的副本）
 *
 * @details 本文件在 libfdt 读写接口之上实现 "basic" 裸机客户测试镜像引导
 *          Linux 前所需的设备树修补：写 /chosen 的 bootargs、initrd 起止
 *          地址与 stdout 路径，写 /memory 的 reg，更新 phandle、status，
 *          以及把设备树地址翻译成 CPU 物理地址。约定：节点/属性偏移是
 *          结构块内的字节偏移，`len`/`plen` 是字节数；写入的数值属性统一
 *          用 `cpu_to_fdt32`/`cpu_to_fdt64` 转成大端，读出的用
 *          `fdt32_to_cpu`/`fdt64_to_cpu` 还原。`force` 为真表示即使属性已
 *          存在也覆盖；`create` 为真表示属性不存在时创建。错误码沿用
 *          libfdt 约定，即负数且绝对值取自 `FDT_ERR_*`；`#ifdef` 保护的
 *          CONFIG_OF_STDOUT_VIA_ALIAS、CONFIG_FDT_FIXUP_NOR_FLASH_SIZE、
 *          CONFIG_FDT_FIXUP_PARTITIONS、CONFIG_VIDEO 等开关在本仓库中
 *          均未定义，相应分支不参与编译。
 */
#undef DEBUG
#define debug_printf(...)

#include <arch_types.h>
#include <basic_stdio.h>
#include <basic_string.h>
#include <libfdt/fdt.h>
#include <libfdt/fdt_support.h>
#include <libfdt/libfdt.h>

/**
 * @brief  按掩码对齐（本文件私有实现）
 *
 * @details 展开为 `(x & ~a)`，只把 `a` 当作要清除的位掩码使用，目前仅
 *          `fdt_resize` 以 `a = 0x1000` 调用一处。
 *
 * @note 该定义与其它处的 `ALIGN`（向上对齐到 2 的幂）语义不同：
 *       `~0x1000` 只清掉 bit12，低 12 位原样保留，因此 `fdt_resize`
 *       得到的并不是页对齐大小；操作数 `x` 也未加括号，展开时存在
 *       优先级风险。属代码现状，本批仅登记不改。
 */
#define ALIGN(x, a) (x & ~a)

/**
 * @brief  读取某节点的一个 32 位属性，缺失时返回默认值
 *
 * @details 用 `fdt_path_offset` 定位 `path`，再用 `fdt_getprop` 取属性
 *          （`lenp` 传 NULL，因此不校验长度），直接取首个 cell 并用
 *          `fdt32_to_cpu` 转成本机字节序返回；长度不足 4 字节的属性会
 *          连同其后的填充字节一起被读出。
 *
 * @param[in] fdt  设备树 blob 首地址
 * @param[in] path 节点路径（绝对路径或以别名开头）
 * @param[in] prop 属性名
 * @param[in] dflt 节点、属性不存在或读取失败时返回的默认值
 *
 * @return 属性值（本机字节序）；节点路径非法或属性缺失时返回 `dflt`
 */
uint32_t fdt_getprop_u32_default(const void *fdt, const char *path, const char *prop, const uint32_t dflt)
{
    const uint32_t *val;
    int             off;

    off = fdt_path_offset(fdt, path);

    if (off < 0) {
        return dflt;
    }

    val = fdt_getprop(fdt, off, prop, NULL);

    if (val) {
        return fdt32_to_cpu(*val);
    } else {
        return dflt;
    }
}

/**
 * @brief  按节点路径查找节点并设置其属性
 *
 * @details 先 `fdt_path_offset` 定位节点，路径非法时把负错误码原样返回；
 *          若 `create` 为 0 且同名属性不存在则静默返回 0（不做任何修改）；
 *          其余情况调用 `fdt_setprop` 写入 `len` 字节的 `val`。属性值按
 *          原始字节存入 blob，不做字节序转换，数值属性需由调用方自行
 *          转成大端。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] node   节点路径
 * @param[in] prop   属性名
 * @param[in] val    属性值缓冲区（可为 NULL，配合 `len` 为 0 写空属性）
 * @param[in] len    属性值的字节数
 * @param[in] create 非 0 表示属性不存在时创建
 *
 * @return 0 表示成功或未执行修改；负值为 `fdt_path_offset` 或
 *         `fdt_setprop` 的错误码
 */
int fdt_find_and_setprop(void *fdt, const char *node, const char *prop, const void *val, int len, int create)
{
    int nodeoff = fdt_path_offset(fdt, node);

    if (nodeoff < 0) {
        return nodeoff;
    }

    if ((!create) && (fdt_get_property(fdt, nodeoff, prop, 0) == NULL)) {
        return 0; /* create flag not set; so exit quietly */
    }

    return fdt_setprop(fdt, nodeoff, prop, val, len);
}

#ifdef CONFIG_OF_STDOUT_VIA_ALIAS

#ifdef CONFIG_SERIAL_MULTI
/**
 * @brief  由当前控制台设备名推导设备树别名中使用的串口名
 *
 * @details 取 stdout 对应的串口设备名 `stdio_devices[stdout]->name`：
 *          若它在字典序上大于 "serial"（例如 "serial1"），整体拷入
 *          `sername`；若去掉首字符后的串（例如 "eserial" 去掉 'e'）大于
 *          "serial"，则从第二个字符起再拷一次，从而优先保留带序号的形式。
 *          两次拷贝都以 `maxlen` 为长度上限；调用方传入
 *          `sizeof(sername) - 1`，配合数组的零初始化保证结尾仍为 '\0'。
 *
 * @param[out] sername 输出串口名的缓冲区
 * @param[in]  maxlen  `sername` 可写入的字节数
 *
 * @note 本分支受未定义的 CONFIG_SERIAL_MULTI 保护，且其引用的
 *       `stdio_devices`、`stdout` 在本仓库中均无声明，一旦开启该开关
 *       将无法编译，属代码现状，本批仅登记不改。
 */
static void fdt_fill_multisername(char *sername, size_t maxlen)
{
    const char *outname = stdio_devices[stdout]->name;

    if (strcmp(outname, "serial") > 0) {
        strncpy(sername, outname, maxlen);
    }

    /* eserial? */
    if (strcmp(outname + 1, "serial") > 0) {
        strncpy(sername, outname + 1, maxlen);
    }
}
#else
/**
 * @brief  多串口命名支持的空实现
 *
 * @details 未开启 CONFIG_SERIAL_MULTI 时不推导串口名，`sername` 保持
 *          调用方给出的初值（通常为全 0），由调用方自行回退。
 *
 * @param[out] sername 未使用
 * @param[in]  maxlen  未使用
 */
static inline void fdt_fill_multisername(char *sername, size_t maxlen) {}
#endif /* CONFIG_SERIAL_MULTI */

/**
 * @brief  依据串口别名写入 /chosen 的 "linux,stdout-path" 属性
 *
 * @details 先由 `fdt_fill_multisername` 推导串口名，名为空时回退为
 *          "serial(CONFIG_CONS_INDEX-1)"；再定位 "/aliases" 节点，读取该
 *          串口名对应的属性值（即内核控制台路径），把这段 `len` 字节的
 *          路径拷到临时缓冲后写入 `chosenoff` 节点的
 *          "linux,stdout-path" 属性。别名属性缺失时把 `fdt_getprop` 通过
 *          `len` 输出的负错误码作为本函数结果；临时缓冲分配失败时返回
 *          -FDT_ERR_NOSPACE。结果为负时打印告警。
 *
 * @param[in] fdt       可写的设备树 blob
 * @param[in] chosenoff "/chosen" 节点在结构块内的字节偏移
 *
 * @return 0 表示已写入或无需写入；负值为路径解析、属性读写的错误码
 *         （如 -FDT_ERR_NOTFOUND、-FDT_ERR_NOSPACE）
 *
 * @note 未定义 CONFIG_CONS_INDEX 时整个函数体被裁掉，恒返回 0；开启后
 *       其使用的 `malloc`/`free` 在本仓库中没有声明（仅有
 *       `basic_malloc`），该分支无法编译。属性值本可直接传给
 *       `fdt_setprop`，此处多一次拷贝。均属代码现状，本批仅登记不改。
 */
static int fdt_fixup_stdout(void *fdt, int chosenoff)
{
    int err = 0;
#ifdef CONFIG_CONS_INDEX
    int         node;
    char        sername[9] = {0};
    const char *path;

    fdt_fill_multisername(sername, sizeof(sername) - 1);

    if (!sername[0]) {
        sprintf(sername, "serial%d", CONFIG_CONS_INDEX - 1);
    }

    err = node = fdt_path_offset(fdt, "/aliases");

    if (node >= 0) {
        int len;
        path = fdt_getprop(fdt, node, sername, &len);

        if (path) {
            char *p = malloc(len);
            err     = -FDT_ERR_NOSPACE;

            if (p) {
                memcpy(p, path, len);
                err = fdt_setprop(fdt, chosenoff, "linux,stdout-path", p, len);
                free(p);
            }
        } else {
            err = len;
        }
    }

#endif

    if (err < 0) {
        printf("WARNING: could not set linux,stdout-path %s.\n", fdt_strerror(err));
    }

    return err;
}
#endif

/**
 * @brief  写入 /chosen 的 initrd 起止地址属性
 *
 * @details 定位 "/chosen"，不存在时打印错误并透传其负错误码；
 *          `initrd_start` 或 `initrd_end` 为 0 时视为无 initrd，直接返回
 *          0。随后用 `fdt_num_mem_rsv` 取得保留表项数并遍历，若已有以
 *          `initrd_start` 为地址的表项则删除。最后当 "linux,initrd-start"
 *          不存在或 `force` 为真时，用 `cpu_to_be64` 把两个地址各按 8
 *          字节写入 "linux,initrd-start" 与 "linux,initrd-end"，任一写入
 *          失败即打印告警并返回该错误码。地址与长度单位都是字节。
 *
 * @param[in] fdt          可写的设备树 blob
 * @param[in] initrd_start initrd 的起始地址（本机字节序）
 * @param[in] initrd_end   initrd 的结束地址（本机字节序，原样写入属性）
 * @param[in] force        非 0 表示属性已存在也覆盖
 *
 * @return 0 表示成功或无需处理；负值为 "/chosen" 缺失或属性写入失败的
 *         错误码
 *
 * @note 添加保留表的 `fdt_add_mem_rsv` 调用被 `#if 0` 整段屏蔽，因此本
 *       函数对保留表只删不加，initrd 占用的内存不会登记进保留表；循环里
 *       `fdt_get_mem_rsv`、`fdt_del_mem_rsv` 的返回值未作检查，下标 `j`
 *       在循环结束后也不再使用。均属代码现状，本批仅登记不改。
 */
int fdt_initrd(void *fdt, uint64_t initrd_start, uint64_t initrd_end, int force)
{
    int         nodeoffset;
    int         err, j, total;
    uint64_t    tmp;
    const char *path;
    uint64_t    addr, size;

    /* Find the "chosen" node.  */
    nodeoffset = fdt_path_offset(fdt, "/chosen");

    /* If there is no "chosen" node in the blob return */
    if (nodeoffset < 0) {
        printf("fdt_initrd: %s\n", fdt_strerror(nodeoffset));
        return nodeoffset;
    }

    /* just return if initrd_start/end aren't valid */
    if ((initrd_start == 0) || (initrd_end == 0)) {
        return 0;
    }

    total = fdt_num_mem_rsv(fdt);

    /*
     * Look for an existing entry and update it.  If we don't find
     * the entry, we will j be the next available slot.
     */
    for (j = 0; j < total; j++) {
        err = fdt_get_mem_rsv(fdt, j, &addr, &size);

        if (addr == initrd_start) {
            fdt_del_mem_rsv(fdt, j);
            break;
        }
    }

#if 0
    err = fdt_add_mem_rsv(fdt, initrd_start, initrd_end - initrd_start);

    if (err < 0) {
        printf("fdt_initrd: %s\n", fdt_strerror(err));
        return err;
    }

#endif

    path = fdt_getprop(fdt, nodeoffset, "linux,initrd-start", NULL);

    if ((path == NULL) || force) {
        tmp = cpu_to_be64(initrd_start);
        err = fdt_setprop(fdt, nodeoffset, "linux,initrd-start", &tmp, sizeof(tmp));

        if (err < 0) {
            printf(
                "WARNING: "
                "could not set linux,initrd-start %s.\n",
                fdt_strerror(err));
            return err;
        }

        tmp = cpu_to_be64(initrd_end);
        err = fdt_setprop(fdt, nodeoffset, "linux,initrd-end", &tmp, sizeof(tmp));

        if (err < 0) {
            printf("WARNING: could not set linux,initrd-end %s.\n", fdt_strerror(err));

            return err;
        }
    }

    return 0;
}

/**
 * @brief  建立并填充 /chosen 节点的 bootargs 与 stdout 路径
 *
 * @details 先 `fdt_check_header`；"/chosen" 不存在时用 `fdt_add_subnode`
 *          在根节点（偏移 0）下创建。当 "bootargs" 不存在或 `force` 为真
 *          时，写入 `strlen(linux_cmdline) + 1` 字节（含终止符）的命令行。
 *          其后在 CONFIG_OF_STDOUT_VIA_ALIAS / OF_STDOUT_PATH 开关下按需
 *          补写 "linux,stdout-path" 字符串属性，长度同样含终止符。
 *          注意创建 "/chosen" 之后原节点偏移会随 blob 重排而改变，因此
 *          后续属性都以新取得的 `nodeoffset` 为准。
 *
 * @param[in] fdt          可写的设备树 blob
 * @param[in] force        非 0 表示已存在的属性也要覆盖
 * @param[in] linux_cmdline 传给内核的命令行字符串（以 '\0' 结尾）
 *
 * @return 0 表示成功；负值为表头检查、建节点或写属性的错误码
 *
 * @note `linux_cmdline` 未做 NULL 检查，直接用于 `printf` 与 `strlen`，
 *       传空指针会解引用越界。属性写入失败时只打印告警，最终返回的 `err`
 *       取决于最后一个分支是否执行。均属代码现状，本批仅登记不改。
 */
int fdt_chosen(void *fdt, int force, char *linux_cmdline)
{
    int         nodeoffset;
    int         err;
    //  char* str;      /* used to set string properties */
    const char *path;

    err = fdt_check_header(fdt);

    if (err < 0) {
        printf("fdt_chosen: %s\n", fdt_strerror(err));
        return err;
    }

    /*
     * Find the "chosen" node.
     */
    nodeoffset = fdt_path_offset(fdt, "/chosen");

    /*
     * If there is no "chosen" node in the blob, create it.
     */
    if (nodeoffset < 0) {
        /*
         * Create a new node "/chosen" (offset 0 is root level)
         */
        nodeoffset = fdt_add_subnode(fdt, 0, "chosen");

        if (nodeoffset < 0) {
            printf("WARNING: could not create /chosen %s.\n", fdt_strerror(nodeoffset));
            return nodeoffset;
        }
    }

    /*
     * Create /chosen properites that don't exist in the fdt.
     * If the property exists, update it only if the "force" parameter
     * is true.
     */
    //  str = getenv("bootargs");
    //  if (str != NULL)
    {
        printf("Trying to set new bootargs: %s\n", linux_cmdline);
        path = fdt_getprop(fdt, nodeoffset, "bootargs", NULL);

        if ((path == NULL) || force) {
            err = fdt_setprop(fdt, nodeoffset, "bootargs", linux_cmdline, strlen(linux_cmdline) + 1);

            if (err < 0) {
                printf("WARNING: could not set bootargs %s.\n", fdt_strerror(err));
            }
        }
    }

#ifdef CONFIG_OF_STDOUT_VIA_ALIAS
    path = fdt_getprop(fdt, nodeoffset, "linux,stdout-path", NULL);

    if ((path == NULL) || force) {
        err = fdt_fixup_stdout(fdt, nodeoffset);
    }

#endif

#ifdef OF_STDOUT_PATH
    path = fdt_getprop(fdt, nodeoffset, "linux,stdout-path", NULL);

    if ((path == NULL) || force) {
        err = fdt_setprop(fdt, nodeoffset, "linux,stdout-path", OF_STDOUT_PATH, strlen(OF_STDOUT_PATH) + 1);

        if (err < 0) {
            printf("WARNING: could not set linux,stdout-path %s.\n", fdt_strerror(err));
        }
    }

#endif

    return err;
}

/**
 * @brief  按路径设置属性，失败时打印告警
 *
 * @details 是 `fdt_find_and_setprop` 的无返回值封装：`rc` 非 0（含负错误码）
 *          时打印路径、属性名和 `fdt_strerror(rc)`。属性值按原始字节写入，
 *          长度 `len` 以字节计；数值属性应由调用方先转成大端，或使用
 *          `do_fixup_by_path_u32`。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] path   节点路径
 * @param[in] prop   属性名
 * @param[in] val    属性值缓冲区
 * @param[in] len    属性值的字节数
 * @param[in] create 非 0 表示属性不存在时创建
 */
void do_fixup_by_path(void *fdt, const char *path, const char *prop, const void *val, int len, int create)
{
#if defined(DEBUG)
    int i;
    debug_printf("Updating property '%s/%s' = ", path, prop);

    for (i = 0; i < len; i++) {
        debug_printf(" %.2x", *(uint8_t *)(val + i));
    }

    debug_printf("\n");
#endif
    int rc = fdt_find_and_setprop(fdt, path, prop, val, len, create);

    if (rc) {
        printf("Unable to update property %s:%s, err=%s\n", path, prop, fdt_strerror(rc));
    }
}

/**
 * @brief  按路径把一个 32 位单元属性写入设备树
 *
 * @details 先 `cpu_to_fdt32(val)` 转成大端，再以其地址和 `sizeof(val)`
 *          （固定 4 字节）转调 `do_fixup_by_path`，就地复用形参 `val`
 *          存放转换结果。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] path   节点路径
 * @param[in] prop   属性名
 * @param[in] val    要写入的 32 位值（本机字节序，函数内部转成大端）
 * @param[in] create 非 0 表示属性不存在时创建
 */
void do_fixup_by_path_u32(void *fdt, const char *path, const char *prop, uint32_t val, int create)
{
    val = cpu_to_fdt32(val);
    do_fixup_by_path(fdt, path, prop, &val, sizeof(val), create);
}

/**
 * @brief  为所有匹配 "pname/pval" 的节点设置指定属性
 *
 * @details 先用 `fdt_node_offset_by_prop_value(fdt, -1, pname, pval, plen)`
 *          取得第一个匹配节点，逐个用 `fdt_setprop` 写入 `prop`（`len`
 *          字节原始内容，不做字节序转换）；`create` 为 0 时只更新已存在
 *          的属性。随后以当前节点偏移为起点继续查找下一个匹配节点，
 *          直到结果为 -FDT_ERR_NOTFOUND。`pval` 与 `plen` 描述的是 blob 中
 *          的存储形式（be32 单元、字节长度），因为比较按字节进行。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] pname  用于筛选节点的属性名
 * @param[in] pval   用于筛选节点的属性值（blob 内的原始字节形式）
 * @param[in] plen   `pval` 的字节数
 * @param[in] prop   要写入的属性名
 * @param[in] val    要写入的属性值缓冲区
 * @param[in] len    `val` 的字节数
 * @param[in] create 非 0 表示目标属性不存在时也创建
 *
 * @note 循环仅以 -FDT_ERR_NOTFOUND 作为终止条件：当扫描返回其它负错误码
 *       （如 -FDT_ERR_BADMAGIC、-FDT_ERR_BADOFFSET）时，该负值会被当作
 *       起始偏移再次传入 `fdt_node_offset_by_prop_value`，而该函数对负
 *       偏移是回到树头重新扫描，循环因此无法结束，并可能反复改写同一节点；
 *       `fdt_setprop` 的返回值也未被检查。属代码现状，本批仅登记不改。
 */
void do_fixup_by_prop(void *fdt, const char *pname, const void *pval, int plen, const char *prop, const void *val, int len, int create)
{
    int off;
#if defined(DEBUG)
    int i;
    debug_printf("Updating property '%s' = ", prop);

    for (i = 0; i < len; i++) {
        debug_printf(" %.2x", *(uint8_t *)(val + i));
    }

    debug_printf("\n");
#endif
    off = fdt_node_offset_by_prop_value(fdt, -1, pname, pval, plen);

    while (off != -FDT_ERR_NOTFOUND) {
        if (create || (fdt_get_property(fdt, off, prop, 0) != NULL)) {
            fdt_setprop(fdt, off, prop, val, len);
        }

        off = fdt_node_offset_by_prop_value(fdt, off, pname, pval, plen);
    }
}

/**
 * @brief  为所有匹配 "pname/pval" 的节点写入一个 32 位单元属性
 *
 * @details 先 `cpu_to_fdt32(val)` 转成大端，再以 `do_fixup_by_prop` 写入，
 *          新属性长度硬编码为 4 字节（即一个 cell 的宽度）。筛选条件
 *          `pname`/`pval`/`plen` 原样透传，仍按 blob 内的原始字节比较。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] pname  用于筛选节点的属性名
 * @param[in] pval   用于筛选节点的属性值（blob 内的原始字节形式）
 * @param[in] plen   `pval` 的字节数
 * @param[in] prop   要写入的属性名
 * @param[in] val    要写入的 32 位值（本机字节序，函数内部转成大端）
 * @param[in] create 非 0 表示目标属性不存在时也创建
 */
void do_fixup_by_prop_u32(void *fdt, const char *pname, const void *pval, int plen, const char *prop, uint32_t val, int create)
{
    val = cpu_to_fdt32(val);
    do_fixup_by_prop(fdt, pname, pval, plen, prop, &val, 4, create);
}

/**
 * @brief  为所有 compatible 匹配的节点写入指定属性
 *
 * @details 用 `fdt_node_offset_by_compatible(fdt, -1, compat)` 依次取得
 *          "compatible" 属性中包含 `compat` 串的节点，`create` 为 0 时只
 *          更新已存在的属性，否则用 `fdt_setprop` 写入 `len` 字节的原始
 *          内容；随后以当前偏移为起点继续查找下一个匹配节点，直到返回
 *          -FDT_ERR_NOTFOUND。局部变量 `off` 先被置为 -1 但随即被覆盖。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] compat 要匹配的 compatible 字符串
 * @param[in] prop   要写入的属性名
 * @param[in] val    要写入的属性值缓冲区
 * @param[in] len    `val` 的字节数
 * @param[in] create 非 0 表示目标属性不存在时也创建
 *
 * @note 与 `do_fixup_by_prop` 相同，循环只识别 -FDT_ERR_NOTFOUND；
 *       `fdt_node_offset_by_compatible` 返回其它负错误码（如
 *       -FDT_ERR_BADMAGIC）时会被当作起点再次扫描，循环不能终止，
 *       且 `fdt_setprop` 的返回值未检查。属代码现状，本批仅登记不改。
 */
void do_fixup_by_compat(void *fdt, const char *compat, const char *prop, const void *val, int len, int create)
{
    int off = -1;
#if defined(DEBUG)
    int i;
    debug_printf("Updating property '%s' = ", prop);

    for (i = 0; i < len; i++) {
        debug_printf(" %.2x", *(uint8_t *)(val + i));
    }

    debug_printf("\n");
#endif
    off = fdt_node_offset_by_compatible(fdt, -1, compat);

    while (off != -FDT_ERR_NOTFOUND) {
        if (create || (fdt_get_property(fdt, off, prop, 0) != NULL)) {
            fdt_setprop(fdt, off, prop, val, len);
        }

        off = fdt_node_offset_by_compatible(fdt, off, compat);
    }
}

/**
 * @brief  为所有 compatible 匹配的节点写入一个 32 位单元属性
 *
 * @details 先 `cpu_to_fdt32(val)` 转成大端，再以 `do_fixup_by_compat`
 *          写入，新属性长度硬编码为 4 字节（一个 cell）。
 *
 * @param[in] fdt    可写的设备树 blob
 * @param[in] compat 要匹配的 compatible 字符串
 * @param[in] prop   要写入的属性名
 * @param[in] val    要写入的 32 位值（本机字节序，函数内部转成大端）
 * @param[in] create 非 0 表示目标属性不存在时也创建
 */
void do_fixup_by_compat_u32(void *fdt, const char *compat, const char *prop, uint32_t val, int create)
{
    val = cpu_to_fdt32(val);
    do_fixup_by_compat(fdt, compat, prop, &val, 4, create);
}

/**
 * @brief  取根节点 "#...-cells" 属性对应的单元宽度（字节）
 *
 * @details 在根节点（偏移 0）读取名为 `nr_cells_name` 的属性（如
 *          "#address-cells"、"#size-cells"），用 `fdt32_to_cpu` 还原其
 *          be32 值：值为 2 时返回 8 字节（64 位 cell），其余情形（属性
 *          缺失、值为 1 或其它）一律返回 4 字节。
 *
 * @param[in] blob          设备树 blob 首地址
 * @param[in] nr_cells_name 属性名，形如 "#address-cells"
 *
 * @return 单元宽度，单位为字节（4 或 8）
 */
static int get_cells_len(void *blob, char *nr_cells_name)
{
    const uint32_t *cell;

    cell = fdt_getprop(blob, 0, nr_cells_name, NULL);

    if (cell && fdt32_to_cpu(*cell) == 2) {
        return 8;
    }

    return 4;
}

/**
 * @brief  按大端序把整数写成 4 或 8 字节的 cell
 *
 * @details 起始移位量为 `(size - 1) * 8`，每轮取 `val` 的一个字节写入
 *          `addr` 后把移位量减 8，即先写最高有效字节（MSB first），共写
 *          `size` 字节。`size` 的单位是字节（不是 cell 个数），取值由
 *          `get_cells_len` 决定，应为 4 或 8。
 *
 * @param[out] addr 输出缓冲区起始地址，需可容纳 `size` 字节
 * @param[in]  val  待写入的数值（本机字节序）
 * @param[in]  size 写入的字节数（4 或 8），同时作为循环次数
 *
 * @note 未校验 `size`：为 0 或负值时移位量为负，`val >> shift` 属未定义
 *       行为且不写入任何字节；大于 8 时会继续写入高位补出的 0 并越界写。
 *       属代码现状，本批仅登记不改。
 */
static void write_cell(uint8_t *addr, uint64_t val, int size)
{
    int shift = (size - 1) * 8;

    while (size-- > 0) {
        *addr++ = (val >> shift) & 0xff;
        shift -= 8;
    }
}

/**
 * @brief  建立 /memory 节点并写入多 bank 的 reg 属性
 *
 * @details 先 `fdt_check_header`；"/memory" 不存在时 `fdt_add_subnode` 创建
 *          （创建失败即返回该错误码，但只打印告警）。随后把
 *          "device_type" 设为 "memory"（长度 `sizeof("memory")`，含
 *          终止符）。用 `get_cells_len` 取根节点 "#address-cells"、
 *          "#size-cells" 的单元宽度（4 或 8 字节），对每个 bank 依次
 *          用 `write_cell` 以 `start[bank]`、`size[bank]` 的大端形式填入
 *          临时缓冲，累计长度 `len` 即为 reg 的字节数，最后写入 "reg"。
 *          `start`/`size` 数组与地址、大小单位都是字节。
 *
 * @param[in] blob   可写的设备树 blob
 * @param[in] start  各 memory bank 起始地址数组（本机字节序），长度为 `banks`
 * @param[in] size   各 memory bank 大小数组（字节，本机字节序），长度为 `banks`
 * @param[in] banks  bank 个数
 *
 * @return 0 表示成功；负值为表头检查、建节点或写属性的错误码
 *
 * @note 临时缓冲 `tmp[banks * 16]` 是变长数组，`banks` 未做校验：为 0 时
 *       依赖编译器对零长度数组的扩展，为负时数组长度非法；`banks * 16`
 *       在 `banks` 很大时也可能溢出。数组长度恰好容纳每 bank 8+8 字节，
 *       无冗余。均属代码现状，本批仅登记不改。
 */
int fdt_fixup_memory_banks(void *blob, uint64_t start[], uint64_t size[], int banks)
{
    int     err, nodeoffset;
    int     addr_cell_len, size_cell_len, len;
    uint8_t tmp[banks * 16]; /* Up to 64-bit address + 64-bit size */
    int     bank;

    err = fdt_check_header(blob);

    if (err < 0) {
        printf("%s: %s\n", __FUNCTION__, fdt_strerror(err));
        return err;
    }

    /* update, or add and update /memory node */
    nodeoffset = fdt_path_offset(blob, "/memory");

    if (nodeoffset < 0) {
        nodeoffset = fdt_add_subnode(blob, 0, "memory");

        if (nodeoffset < 0) {
            printf("WARNING: could not create /memory: %s.\n", fdt_strerror(nodeoffset));
        }

        return nodeoffset;
    }

    err = fdt_setprop(blob, nodeoffset, "device_type", "memory", sizeof("memory"));

    if (err < 0) {
        printf("WARNING: could not set %s %s.\n", "device_type", fdt_strerror(err));
        return err;
    }

    addr_cell_len = get_cells_len(blob, "#address-cells");
    size_cell_len = get_cells_len(blob, "#size-cells");

    for (bank = 0, len = 0; bank < banks; bank++) {
        write_cell(tmp + len, start[bank], addr_cell_len);
        len += addr_cell_len;

        write_cell(tmp + len, size[bank], size_cell_len);
        len += size_cell_len;
    }

    err = fdt_setprop(blob, nodeoffset, "reg", tmp, len);

    if (err < 0) {
        printf("WARNING: could not set %s %s.\n", "reg", fdt_strerror(err));
        return err;
    }

    return 0;
}

/**
 * @brief  以单 bank 方式建立 /memory 节点的 reg 属性
 *
 * @details 取 `start`、`size` 两个形参的地址组成长度为 1 的数组，转调
 *          `fdt_fixup_memory_banks`，即只描述一段连续内存。
 *
 * @param[in] blob  可写的设备树 blob
 * @param[in] start 内存起始地址（字节，本机字节序）
 * @param[in] size  内存大小（字节，本机字节序）
 *
 * @return `fdt_fixup_memory_banks` 的返回值：0 成功，负值为错误码
 */
int fdt_fixup_memory(void *blob, uint64_t start, uint64_t size)
{
    return fdt_fixup_memory_banks(blob, &start, &size, 1);
}

/**
 * @brief  把 blob 头部声明的总长收缩为实际占用长度并保留少量余量
 *
 * @details `blob` 为空时直接返回 0。先遍历内存保留表，删除地址等于
 *          `blob` 自身的那一项（即本 blob 占用的保留区）；再按
 *          "字符串块结束位置 + 5 个 `struct fdt_reserve_entry`"（供 blob
 *          自身与 initrd 起止各表项复用）估算实际字节数，做页对齐处理后
 *          扣掉 `blob` 在页内的偏移，得到不跨页的总长，用
 *          `fdt_set_totalsize` 写回头部（内部转 be32），最后把
 *          "blob 自身 + 新总长"重新登记进保留表。
 *
 * @param[in] blob 可写的设备树 blob
 *
 * @return 新的总长（字节）；`blob` 为空返回 0；登记保留区失败时返回
 *         `fdt_add_mem_rsv` 的负错误码
 *
 * @note 三处已证实的问题：一是页对齐使用的本文件私有 `ALIGN(x, a)` 展开为
 *       `x & ~a`，`~0x1000` 只清 bit12 而非低 12 位，结果并非页对齐；
 *       二是循环中 `fdt_get_mem_rsv`、`fdt_del_mem_rsv` 的返回值和读出的
 *       `size` 均未使用；三是 `actualsize` 为 `uint32_t`，作为 `int`
 *       返回时超过 INT_MAX 会变成负数而被误判为错误码。均属代码现状，
 *       本批仅登记不改。
 */
int fdt_resize(void *blob)
{
    int      i;
    uint64_t addr, size;
    int      total, ret;
    uint32_t actualsize;

    if (!blob) {
        return 0;
    }

    total = fdt_num_mem_rsv(blob);

    for (i = 0; i < total; i++) {
        fdt_get_mem_rsv(blob, i, &addr, &size);

        if (addr == (uint64_t)blob) {
            fdt_del_mem_rsv(blob, i);
            break;
        }
    }

    /*
     * Calculate the actual size of the fdt
     * plus the size needed for 5 fdt_add_mem_rsv, one
     * for the fdt itself and 4 for a possible initrd
     * ((initrd-start + initrd-end) * 2 (name & value))
     */
    actualsize = fdt_off_device_tree_strings(blob) + fdt_size_device_tree_strings(blob) + 5 * sizeof(struct fdt_reserve_entry);

    /* Make it so the fdt ends on a page boundary */
    actualsize = ALIGN((actualsize + (((uint64_t)blob) & 0xfff)), 0x1000);
    actualsize = actualsize - ((uint64_t)blob & 0xfff);

    /* Change the fdt header to reflect the correct size */
    fdt_set_totalsize(blob, actualsize);

    /* Add the new reservation */
    ret = fdt_add_mem_rsv(blob, (uint64_t)blob, actualsize);

    if (ret < 0) {
        return ret;
    }

    return actualsize;
}

#ifdef CONFIG_FDT_FIXUP_NOR_FLASH_SIZE
/**
 * @brief  返回指定片选上 NOR FLASH 的容量（弱实现默认版本）
 *
 * @details 默认按"片选与 flash_info[] 下标 1:1 对应"处理，直接给出
 *          `flash_info[cs].size`。同一片选上挂多片不同容量 FLASH 时，
 *          板级代码需覆盖本函数并利用 `idx` 区分片号。
 *
 * @param[in] cs  片选号，同时用作 `flash_info[]` 的下标
 * @param[in] idx 同一片选内的 FLASH 序号
 *
 * @return 该 FLASH 银行的容量（字节）
 *
 * @note 默认实现完全忽略 `idx`，且未校验 `cs` 是否越出 `flash_info[]`；
 *       `flash_info_t` 在本仓库中亦无声明，而 CONFIG_FDT_FIXUP_NOR_FLASH_SIZE
 *       未定义，整个分支不参与编译。均属代码现状，本批仅登记不改。
 */
uint32_t __flash_get_bank_size(int cs, int idx)
{
    extern flash_info_t flash_info[];

    /*
     * As default, a simple 1:1 mapping is provided. Boards with
     * a different mapping need to supply a board specific mapping
     * routine.
     */
    return flash_info[cs].size;
}

/**
 * @brief  `__flash_get_bank_size` 的弱符号别名，供板级代码覆盖
 *
 * @details 通过 `__attribute__((weak, alias(...)))` 指向上面的默认实现，
 *          板级文件定义同名强符号时链接器选用板级版本。
 *
 * @param[in] cs  片选号
 * @param[in] idx 同一片选内的 FLASH 序号
 *
 * @return 该 FLASH 银行的容量（字节）
 */
uint32_t flash_get_bank_size(int cs, int idx) __attribute__((weak, alias("__flash_get_bank_size")));

/**
 * @brief  用实际 FLASH 容量刷新 NOR FLASH 节点 reg 属性中的大小字段
 *
 * @details 依次以 "cfi-flash"、"jedec-flash" 两个 compatible 串扫描节点，
 *          对每个匹配节点用 `fdt_get_property_w` 取得 "reg" 属性，按
 *          "地址单元 + 大小单元 + 片选号"三个 cell 一组的布局原地改写每
 *          组第三个 cell（`reg[2]`）为 `flash_get_bank_size(reg[0], idx)`，
 *          最后用 `fdt_setprop` 把同样长度 `len` 的 reg 写回。`len` 是
 *          属性值的字节数。用于 FLASH 容量不固定的板型。
 *
 * @param[in] blob 可写的设备树 blob
 *
 * @return 恒为 0（未使用错误码，未发现节点时也返回 0）
 *
 * @note 已证实的问题：元组宽度写作 `3 * sizeof(reg)`，而 `reg` 是指针，
 *       在 arm64/riscv64 上得到 24 而非 3 个 be32 单元的 12 字节，导致
 *       只有一半的 reg 元组被更新；`reg[0]`（片选号）与写回的容量都未经
 *       `fdt32_to_cpu`/`cpu_to_fdt32` 转换，与 blob 的大端存储不符；扫描
 *       循环同样只识别 -FDT_ERR_NOTFOUND，其它负错误码会造成不终止的循环。
 *       本函数位于未定义的 CONFIG_FDT_FIXUP_NOR_FLASH_SIZE 分支内。
 *       均属代码现状，本批仅登记不改。
 */
int fdt_fixup_nor_flash_size(void *blob)
{
    char                 compat[][16] = {"cfi-flash", "jedec-flash"};
    int                  off;
    int                  len;
    struct fdt_property *prop;
    uint32_t            *reg, *reg2;
    int                  i;

    for (i = 0; i < 2; i++) {
        off = fdt_node_offset_by_compatible(blob, -1, compat[i]);

        while (off != -FDT_ERR_NOTFOUND) {
            int idx;

            /*
             * Found one compatible node, so fixup the size
             * int its reg properties
             */
            prop = fdt_get_property_w(blob, off, "reg", &len);

            if (prop) {
                int tuple_size = 3 * sizeof(reg);

                /*
                 * There might be multiple reg-tuples,
                 * so loop through them all
                 */
                reg = reg2 = (uint32_t *)&prop->data[0];

                for (idx = 0; idx < (len / tuple_size); idx++) {
                    /*
                     * Update size in reg property
                     */
                    reg[2] = flash_get_bank_size(reg[0], idx);

                    /*
                     * Point to next reg tuple
                     */
                    reg += 3;
                }

                fdt_setprop(blob, off, "reg", reg2, len);
            }

            /* Move to next compatible node */
            off = fdt_node_offset_by_compatible(blob, off, compat[i]);
        }
    }

    return 0;
}
#endif

/**
 * @brief  就地把 blob 的总容量扩大若干字节
 *
 * @details 取 `fdt_totalsize`（be32 转本机字节序）加上 `add_len` 得到新
 *          总长，再调用 `fdt_open_into(fdt, fdt, newlen)` 原地重开：三块
 *          布局不合规时该调用会把内存保留表/结构块/字符串块重排并搬回
 *          `fdt` 起始处。节点与属性偏移是结构块内的相对偏移，扩容后仍然
 *          有效（`fdt_node_set_part_info` 等处正是靠这一点重试），但此前
 *          取到的 blob 内部指针（如 `fdt_getprop` 的返回值）可能失效。
 *          要求调用者保证 `fdt` 之后的实际内存确实多出 `add_len` 字节。
 *
 * @param[in] fdt     可写的设备树 blob
 * @param[in] add_len 新增的可用字节数
 *
 * @return 0 表示成功；负值为 `fdt_open_into` 的错误码（如
 *         -FDT_ERR_NOSPACE、-FDT_ERR_BADMAGIC、-FDT_ERR_BADVERSION、
 *         -FDT_ERR_BADSTATE）
 */
int fdt_increase_size(void *fdt, int add_len)
{
    int newlen;

    newlen = fdt_totalsize(fdt) + add_len;

    /* Open in place with a new len */
    return fdt_open_into(fdt, fdt, newlen);
}

#ifdef CONFIG_FDT_FIXUP_PARTITIONS
#include <jffs2/load_kernel.h>
#include <mtd_node.h>

/**
 * @brief MTD 分区节点 "reg" 属性的两个 cell
 *
 * @details 成员在写入前由调用方用 `cpu_to_fdt32` 转成大端，故为
 *          `uint32_t` 而非 `be32` 类型。
 */
struct reg_cell {
    uint32_t r0; /**< 分区在 FLASH 中的偏移地址（大端 cell，字节） */
    uint32_t r1; /**< 分区大小（大端 cell，字节） */
};

/**
 * @brief  删除指定节点下的所有直接子节点
 *
 * @details 以 `fdt_next_node` 带深度游标扫描，命中深度为 1 的第一个直接
 *          子节点后用 `fdt_del_node` 删除（删除会使后续偏移变化），随即把
 *          深度游标复位为 0、游标回到 `parent_offset` 重新扫描，如此反复
 *          直到该节点不再有子节点。`fdt_get_name` 的长度输出参数此处传 0。
 *
 * @param[in] blob          设备树 blob（内部转成非 const 指针后执行删除）
 * @param[in] parent_offset 父节点在结构块内的字节偏移
 *
 * @return 0 表示完成；负值为 `fdt_del_node` 的错误码
 *
 * @note `blob` 形参是 `const void *` 却通过 `(void *)blob` 脱去 const
 *       执行写操作；扫描因 `fdt_next_node` 返回除 -FDT_ERR_NOTFOUND 之外的
 *       错误（如 -FDT_ERR_BADOFFSET）而提前结束时也返回 0，错误被吞掉。
 *       均属代码现状，本批仅登记不改。
 */
int fdt_del_subnodes(const void *blob, int parent_offset)
{
    int off, ndepth;
    int ret;

    for (ndepth = 0, off = fdt_next_node(blob, parent_offset, &ndepth); (off >= 0) && (ndepth > 0); off = fdt_next_node(blob, off, &ndepth)) {
        if (ndepth == 1) {
            debug_printf("delete %s: offset: %x\n", fdt_get_name(blob, off, 0), off);
            ret = fdt_del_node((void *)blob, off);

            if (ret < 0) {
                printf("Can't delete node: %s\n", fdt_strerror(ret));
                return ret;
            } else {
                ndepth = 0;
                off    = parent_offset;
            }
        }
    }

    return 0;
}

/**
 * @brief  删除 FLASH 节点下已有的分区子节点
 *
 * @details 取 `parent_offset` 的第一个子节点：若它带有 "label" 属性，判定
 *          这里是 partition 层，调用 `fdt_del_subnodes` 删掉全部直接子
 *          节点；若没有 "label"，说明中间还隔着一层总线节点（形如
 *          `nand {};`），递归进入该子节点再判断；若根本没有子节点则什么
 *          也不做。
 *
 * @param[in] blob          可写的设备树 blob
 * @param[in] parent_offset FLASH 控制器节点在结构块内的字节偏移
 *
 * @return 0 表示完成或无需处理；负值为 `fdt_del_subnodes` 的错误码
 *
 * @note 判定条件写作 `off > 0`，当 `fdt_next_node` 返回 -FDT_ERR_NOTFOUND
 *       以外的负错误码时同样落到 `return 0`，错误被吞掉；递归没有层数
 *       上限。均属代码现状，本批仅登记不改。
 */
int fdt_del_partitions(void *blob, int parent_offset)
{
    const void *prop;
    int         ndepth = 0;
    int         off;
    int         ret;

    off = fdt_next_node(blob, parent_offset, &ndepth);

    if (off > 0 && ndepth == 1) {
        prop = fdt_getprop(blob, off, "label", NULL);

        if (prop == NULL) {
            /*
             * Could not find label property, nand {}; node?
             * Check subnode, delete partitions there if any.
             */
            return fdt_del_partitions(blob, off);
        } else {
            ret = fdt_del_subnodes(blob, parent_offset);

            if (ret < 0) {
                printf("Can't remove subnodes: %s\n", fdt_strerror(ret));
                return ret;
            }
        }
    }

    return 0;
}

/**
 * @brief  依据 MTD 设备信息为 FLASH 节点重建 partition 子节点
 *
 * @details 先 `fdt_del_partitions` 清掉旧分区；若第一个直接子节点是中间
 *          总线层（`nand {};` 形式）则把 `parent_offset` 下移一层。随后用
 *          `list_for_each_prev` 反向遍历 `dev->parts`，对每个分区
 *          `sprintf` 出 "partition@偏移" 形式的节点名并
 *          `fdt_add_subnode` 创建，再按需写入：`mask_flags` 的 bit0
 *          （MTD_WRITEABLE_CMD）置位时创建空的 "read_only" 属性；
 *          "reg" 用 `struct reg_cell` 存两个 cell，均经 `cpu_to_fdt32`
 *          转大端，即分区偏移与大小（字节）；"label" 用
 *          `fdt_setprop_string` 写入分区名（含终止符）。每一步遇到
 *          -FDT_ERR_NOSPACE 都调用 `fdt_increase_size(blob, 512)` 扩容
 *          后重试同一操作，扩容失败跳到 `err_size`，属性写入失败跳到
 *          `err_prop`，两者都打印 `fdt_strerror` 后透传错误码。
 *
 * @param[in] blob          可写的设备树 blob
 * @param[in] parent_offset FLASH 控制器节点在结构块内的字节偏移
 * @param[in] dev           MTD 设备，提供 `parts` 分区链表
 *
 * @return 0 表示全部写入成功；负值为删除、建节点或写属性的错误码
 *
 * @note `-FDT_ERR_NOSPACE` 的重试路径复用扩容前的 `parent_offset`/`newoff`：
 *       `fdt_open_into(fdt, fdt, ...)` 把结构块整体搬回 blob 起始处，而偏移
 *       是结构块内的相对值，因此这些偏移在扩容后仍然有效；但只要扩容持续
 *       成功而写入仍返回 NOSPACE，`goto` 重试就会反复执行。本分支引用的
 *       `jffs2/load_kernel.h`、`mtd_node.h` 在本仓库中不存在，
 *       CONFIG_FDT_FIXUP_PARTITIONS 也未定义，故不参与编译。均属代码现状，
 *       本批仅登记不改。
 */
int fdt_node_set_part_info(void *blob, int parent_offset, struct mtd_device *dev)
{
    list_head_t      *pentry;
    struct part_info *part;
    struct reg_cell   cell;
    int               off, ndepth = 0;
    int               part_num, ret;
    char              buf[64];

    ret = fdt_del_partitions(blob, parent_offset);

    if (ret < 0) {
        return ret;
    }

    /*
     * Check if it is nand {}; subnode, adjust
     * the offset in this case
     */
    off = fdt_next_node(blob, parent_offset, &ndepth);

    if (off > 0 && ndepth == 1) {
        parent_offset = off;
    }

    part_num = 0;
    list_for_each_prev(pentry, &dev->parts)
    {
        int newoff;

        part = list_entry(pentry, struct part_info, link);

        debug_printf("%2d: %-20s0x%08x\t0x%08x\t%d\n", part_num, part->name, part->size, part->offset, part->mask_flags);

        sprintf(buf, "partition@%x", part->offset);
    add_sub:
        ret = fdt_add_subnode(blob, parent_offset, buf);

        if (ret == -FDT_ERR_NOSPACE) {
            ret = fdt_increase_size(blob, 512);

            if (!ret) {
                goto add_sub;
            } else {
                goto err_size;
            }
        } else if (ret < 0) {
            printf("Can't add partition node: %s\n", fdt_strerror(ret));
            return ret;
        }

        newoff = ret;

        /* Check MTD_WRITEABLE_CMD flag */
        if (part->mask_flags & 1) {
        add_ro:
            ret = fdt_setprop(blob, newoff, "read_only", NULL, 0);

            if (ret == -FDT_ERR_NOSPACE) {
                ret = fdt_increase_size(blob, 512);

                if (!ret) {
                    goto add_ro;
                } else {
                    goto err_size;
                }
            } else if (ret < 0) {
                goto err_prop;
            }
        }

        cell.r0 = cpu_to_fdt32(part->offset);
        cell.r1 = cpu_to_fdt32(part->size);
    add_reg:
        ret = fdt_setprop(blob, newoff, "reg", &cell, sizeof(cell));

        if (ret == -FDT_ERR_NOSPACE) {
            ret = fdt_increase_size(blob, 512);

            if (!ret) {
                goto add_reg;
            } else {
                goto err_size;
            }
        } else if (ret < 0) {
            goto err_prop;
        }

    add_label:
        ret = fdt_setprop_string(blob, newoff, "label", part->name);

        if (ret == -FDT_ERR_NOSPACE) {
            ret = fdt_increase_size(blob, 512);

            if (!ret) {
                goto add_label;
            } else {
                goto err_size;
            }
        } else if (ret < 0) {
            goto err_prop;
        }

        part_num++;
    }
    return 0;
err_size:
    printf("Can't increase blob size: %s\n", fdt_strerror(ret));
    return ret;
err_prop:
    printf("Can't add property: %s\n", fdt_strerror(ret));
    return ret;
}

/**
 * @brief  按 mtdparts 环境变量为 NOR/NAND 节点重建分区信息
 *
 * @details 先看环境变量 "mtdparts" 是否存在并 `mtdparts_init()`，任一失败
 *          直接返回。随后遍历调用方提供的 `node_info` 数组（本形参声明为
 *          `void *`，内部再转成 `struct node_info *`），对每个表项以其
 *          compatible 串从树头开始扫描匹配节点：每匹配到一个节点就用
 *          `device_find(ni[i].type, idx++)` 取同类型的第 `idx` 个 MTD
 *          设备，交由 `fdt_node_set_part_info` 写分区子节点；该调用返回
 *          非 0 时立即整体退出，不做后续节点的处理。
 *
 * @param[in] blob           可写的设备树 blob
 * @param[in] node_info      `struct node_info` 数组首地址，每项含 MTD 设备
 *                           类型与 compatible 串，例如
 *                           `{ "cfi-flash", MTD_DEVICE_TYPE_NOR }`
 * @param[in] node_info_size `node_info` 的元素个数（由 `ARRAY_SIZE` 之类
 *                           宏得到），不是字节数
 *
 * @note 扫描循环同样只识别 -FDT_ERR_NOTFOUND，其它负错误码会造成不终止的
 *       循环；`getenv`、`mtdparts_init`、`device_find` 及相关头文件在本
 *       仓库中不存在，CONFIG_FDT_FIXUP_PARTITIONS 未定义故本分支不参与
 *       编译。均属代码现状，本批仅登记不改。
 */
void fdt_fixup_mtdparts(void *blob, void *node_info, int node_info_size)
{
    struct node_info  *ni = node_info;
    struct mtd_device *dev;
    char              *parts;
    int                i, idx;
    int                noff;

    parts = getenv("mtdparts");

    if (!parts) {
        return;
    }

    if (mtdparts_init() != 0) {
        return;
    }

    for (i = 0; i < node_info_size; i++) {
        idx  = 0;
        noff = fdt_node_offset_by_compatible(blob, -1, ni[i].compat);

        while (noff != -FDT_ERR_NOTFOUND) {
            debug_printf("%s: %s, mtd dev type %d\n", fdt_get_name(blob, noff, 0), ni[i].compat, ni[i].type);
            dev = device_find(ni[i].type, idx++);

            if (dev) {
                if (fdt_node_set_part_info(blob, noff, dev)) {
                    return; /* return on error */
                }
            }

            /* Jump to next flash node */
            noff = fdt_node_offset_by_compatible(blob, noff, ni[i].compat);
        }
    }
}
#endif

/**
 * @brief  删除一个节点及其在 /aliases 中的同名属性
 *
 * @details 先用 `fdt_path_offset` 把 `alias` 当作路径解析，非法或找不到
 *          时直接返回；否则 `fdt_del_node` 删除该子树，再定位 "/aliases"
 *          并用 `fdt_delprop` 删除其中的同名别名属性。注意同一字符串先作
 *          路径、后作属性名使用，二者须同名才有意义。
 *
 * @param[in] blob  可写的设备树 blob
 * @param[in] alias 待删除的节点路径，同时也是 "/aliases" 中的属性名
 *
 * @note 第二次 `fdt_path_offset` 的返回值未经检查便传给 `fdt_delprop`，
 *       没有 "/aliases" 节点时以负偏移调用删除接口（仅返回错误码，
 *       不改动 blob）。属代码现状，本批仅登记不改。
 */
void fdt_del_node_and_alias(void *blob, const char *alias)
{
    int off = fdt_path_offset(blob, alias);

    if (off < 0) {
        return;
    }

    fdt_del_node(blob, off);

    off = fdt_path_offset(blob, "/aliases");
    fdt_delprop(blob, off, alias);
}

/**
 * @brief  把若干个 be32 cell 拼成一个 64 位大数
 *
 * @details 每读一个 cell 先把累加值左移 32 位，再或上
 * `be32_to_cpu(*cell)` 转换后的值，即 cell 按"高位在前"的顺序排列。
 * `size` 的单位是 cell 个数（不是字节数），因此 `size` 为 2 时得到 8 字节
 * 大数，为 1 时相当于一次 `be32_to_cpu`。
 *
 * @param[in] cell 指向 be32 cell 数组的常量指针
 * @param[in] size 参与拼接的 cell 个数
 *
 * @return 拼合后的 64 位数值（本机字节序）
 *
 * @note `size` 大于 2 时高位会被移出 64 位而丢失；`size` 为 0 时循环不执行、
 *       直接返回 0，但为负值时 `while (size--)` 的条件值仍为非 0，会一路
 *       向后读取 cell 直到整型下溢，形成越界读。调用方需自行保证 cell 个数
 *       与 `size` 一致。属代码现状，本批仅登记不改。
 */
static inline uint64_t of_read_number(const uint32_t *cell, int size)
{
    uint64_t r = 0;

    while (size--) {
        r = (r << 32) | be32_to_cpu(*cell);
        cell++;
    }

    return r;
}

/** @name 设备树地址翻译常量与校验宏
 *
 * 地址翻译只处理最多 4 个 be32 cell 的地址，翻译失败统一以全 1 的
 * 64 位值表示；`OF_CHECK_COUNTS` 用来判断 "#address-cells" 与
 * "#size-cells" 的取值是否在本实现支持的范围内。
 * @{
 */
#define OF_MAX_ADDR_CELLS       4    /**< 支持的最大地址 cell 个数 */
#define OF_BAD_ADDR             ((uint64_t) - 1) /**< 翻译失败时的无效地址标记 */
#define OF_CHECK_COUNTS(na, ns) ((na) > 0 && (na) <= OF_MAX_ADDR_CELLS && (ns) > 0) /**< 校验地址/大小 cell 个数是否合法 */
/** @} */

/* 调试打印工具 */
#ifdef DEBUG
/**
 * @brief  以十六进制逐 cell 打印一个设备树地址
 *
 * @details 先输出前缀串 `s`，随后按 cell 顺序打印 `na` 个 32 位值
 *          （`%08x`，以指针自增方式前进，不做字节序转换），最后换行。
 *          `na` 的单位是 cell 个数。
 *
 * @param[in] s    打印前缀说明
 * @param[in] addr 指向 be32 cell 序列的常量指针
 * @param[in] na   打印的 cell 个数
 */
static void of_dump_addr(const char *s, const uint32_t *addr, int na)
{
    printf("%s", s);

    while (na--) {
        printf(" %08x", *(addr++));
    }

    printf("\n");
}
#else
/**
 * @brief  地址打印的空实现
 *
 * @details 文件开头已 `#undef DEBUG`，因此本副本实际编译的是这个版本，
 *          不产生任何输出。
 *
 * @param[in] s    未使用
 * @param[in] addr 未使用
 * @param[in] na   未使用
 */
static void of_dump_addr(const char *s, const uint32_t *addr, int na) {}
#endif

/**
 * @brief 按总线类型划分的地域翻译回调集合
 *
 * @details 每种总线提供"读取 cell 个数""按 ranges 匹配""把偏移写回地址
 *          cell"三个钩子，`__of_translate_address` 逐级上溯时依次调用。
 *          本副本只在 `of_busses` 中登记了 default 一种。
 */
struct of_bus {
    const char *name;      /**< 总线名，仅用于调试打印 */
    const char *addresses; /**< 存放地址的属性名，default 总线用 "reg" */
    void (*count_cells)(void *blob, int parentoffset, int *addrc, int *sizec); /**< 读节点 "#address-cells"/"#size-cells" 的 cell 个数，属性缺失时给默认值 */
    uint64_t (*map)(uint32_t *addr, const uint32_t *range, int na, int ns, int pna); /**< 用一条大端 ranges 元组把子总线地址换算成区间内偏移，不命中返回 `OF_BAD_ADDR` */
    int (*translate)(uint32_t *addr, uint64_t offset, int na); /**< 把区间内偏移累加进 `na` 个地址 cell 并原地改写 */
};

/**
 * @brief  default 总线的 cell 个数读取（通用总线）
 *
 * @details 在 `parentoffset` 节点读取 "#address-cells" 与 "#size-cells"，
 *          用 `be32_to_cpup` 把 be32 属性值转成本机整数后写入输出参数；
 *          属性不存在时按设备树惯例取默认值：地址 2 个 cell、大小 1 个
 *          cell。两个输出参数均可为 NULL，此时不读取对应属性。
 *
 * @param[in]  blob         设备树 blob 首地址
 * @param[in]  parentoffset 节点在结构块内的字节偏移
 * @param[out] addrc        输出地址 cell 个数
 * @param[out] sizec        输出大小 cell 个数
 */
static void of_bus_default_count_cells(void *blob, int parentoffset, int *addrc, int *sizec)
{
    const uint32_t *prop;

    if (addrc) {
        prop = fdt_getprop(blob, parentoffset, "#address-cells", NULL);

        if (prop) {
            *addrc = be32_to_cpup((uint32_t *)prop);
        } else {
            *addrc = 2;
        }
    }

    if (sizec) {
        prop = fdt_getprop(blob, parentoffset, "#size-cells", NULL);

        if (prop) {
            *sizec = be32_to_cpup((uint32_t *)prop);
        } else {
            *sizec = 1;
        }
    }
}

/**
 * @brief  default 总线的 ranges 元组匹配，把子总线地址换算成区间内偏移
 *
 * @details 一条 ranges 元组按"子总线地址 `na` 个 cell + 父总线地址 `pna`
 *          个 cell + 大小 `ns` 个 cell"排列，全部是 be32。本函数用
 *          `of_read_number` 取出区间起点 `cp`（元组起始处）、区间大小 `s`
 *          （自 `range + na + pna` 起）与待翻译地址 `da`，当 `da` 落在
 *          [`cp`, `cp` + `s`) 内时返回偏移 `da - cp`。
 *
 * @param[in] addr  子总线地址 cell 序列（be32）
 * @param[in] range 当前 ranges 元组首地址（be32）
 * @param[in] na    子总线地址 cell 个数
 * @param[in] ns    大小 cell 个数
 * @param[in] pna   父总线地址 cell 个数
 *
 * @return 区间内偏移（本机字节序）；地址不在本区间内时返回 `OF_BAD_ADDR`
 */
static uint64_t of_bus_default_map(uint32_t *addr, const uint32_t *range, int na, int ns, int pna)
{
    uint64_t cp, s, da;

    cp = of_read_number(range, na);
    s  = of_read_number(range + na + pna, ns);
    da = of_read_number(addr, na);

    debug_printf("OF: default map, cp=" PRu64 ", s=" PRu64 ", da=" PRu64 "\n", cp, s, da);

    if (da < cp || da >= (cp + s)) {
        return OF_BAD_ADDR;
    }

    return da - cp;
}

/**
 * @brief  default 总线的地址回写：把区间内偏移累加进父总线地址 cell
 *
 * @details 先用 `of_read_number` 还原 `addr` 中 `na` 个 cell 表示的数值
 *          `a`，随后 `memset` 清空这 `na * 4` 字节，把 `a + offset` 拆回
 *          cell：`na` 大于 1 时高 32 位写入 `addr[na - 2]`，低 32 位写入
 *          `addr[na - 1]`。
 *
 * @param[in,out] addr   父总线地址 cell 序列，改写后就地生效
 * @param[in]     offset 区间内偏移（本机字节序，字节）
 * @param[in]     na     父总线地址 cell 个数
 *
 * @return 恒为 0（表示改写完成，无失败路径）
 *
 * @note 两个 cell 是按本机字节序直接赋值的，缺少 `cpu_to_fdt32`（本副本
 *       的 `be32_to_cpu`/`of_read_number` 一律按大端解析存储单元），因此在
 *       小端目标上回写的地址会在下一轮读取时被再次字节交换，得到错误的
 *       父总线地址。属代码现状，本批仅登记不改。
 */
static int of_bus_default_translate(uint32_t *addr, uint64_t offset, int na)
{
    uint64_t a = of_read_number(addr, na);
    memset(addr, 0, na * 4);
    a += offset;

    if (na > 1) {
        addr[na - 2] = a >> 32;
    }

    addr[na - 1] = a & 0xffffffffu;

    return 0;
}

/**
 * @brief  总线翻译回调表
 *
 * @details 本副本只登记 default 一种总线，`__of_translate_address` 始终以
 *          `of_busses[0]` 作为当前总线和父总线，故其它总线类型（如 PCI）
 *          的专用翻译规则并未移植。
 */
static struct of_bus of_busses[] = {
    /* Default */
    {
     .name        = "default",
     .addresses   = "reg",
     .count_cells = of_bus_default_count_cells,
     .map         = of_bus_default_map,
     .translate   = of_bus_default_translate,
     },
};

/**
 * @brief  向上穿越一层总线，完成一级地址翻译
 *
 * @details 读取父节点的 `rprop`（通常为 "ranges"）属性。属性不存在或长度
 *          为 0 时按规范应视为不可翻译，但这里沿用 Linux 的做法，把它
 *          当作空 ranges 处理，即该层做 1:1 翻译：`offset` 直接取子总线
 *          地址，父地址 cell 清零。否则把 `rlen` 除以 4 换算成 cell 数，
 *          以 `rone = na + pna + ns` 为一组元组宽度逐条调用 `bus->map`，
 *          命中后用 `memcpy` 把元组中的父总线地址（`pna` 个 cell，仍为
 *          大端）拷回 `addr`；最后调用 `pbus->translate` 把区间偏移累加到
 *          父地址上。
 *
 * @param[in]  blob   设备树 blob 首地址
 * @param[in]  parent 父节点在结构块内的字节偏移
 * @param[in]  bus    当前（子）总线的翻译回调
 * @param[in]  pbus   父总线的翻译回调
 * @param[in,out] addr 子总线地址 cell 序列，成功时被改写为父总线地址
 * @param[in]  na     子总线地址 cell 个数
 * @param[in]  ns     大小 cell 个数
 * @param[in]  pna    父总线地址 cell 个数
 * @param[in]  rprop  ranges 属性名，例如 "ranges" 或 "pci-address"
 *
 * @return 0 表示翻译成功并改写 `addr`；1 表示所有元组都不匹配
 *         （注意这不是 `FDT_ERR_*` 错误码）
 *
 * @note `fdt_getprop` 失败时 `rlen` 携带的是负错误码，本函数与"属性缺失"
 *       一样按 1:1 翻译处理，读取错误被掩盖。属代码现状，本批仅登记不改。
 */
static int of_translate_one(
    void *blob, int parent, struct of_bus *bus, struct of_bus *pbus, uint32_t *addr, int na, int ns, int pna, const char *rprop)
{
    const uint32_t *ranges;
    int             rlen;
    int             rone;
    uint64_t        offset = OF_BAD_ADDR;

    /* Normally, an absence of a "ranges" property means we are
     * crossing a non-translatable boundary, and thus the addresses
     * below the current not cannot be converted to CPU physical ones.
     * Unfortunately, while this is very clear in the spec, it's not
     * what Apple understood, and they do have things like /uni-n or
     * /ht nodes with no "ranges" property and a lot of perfectly
     * useable mapped devices below them. Thus we treat the absence of
     * "ranges" as equivalent to an empty "ranges" property which means
     * a 1:1 translation at that level. It's up to the caller not to try
     * to translate addresses that aren't supposed to be translated in
     * the first place. --BenH.
     */
    ranges                 = (uint32_t *)fdt_getprop(blob, parent, rprop, &rlen);

    if (ranges == NULL || rlen == 0) {
        offset = of_read_number(addr, na);
        memset(addr, 0, pna * 4);
        debug_printf("OF: no ranges, 1:1 translation\n");
        goto finish;
    }

    debug_printf("OF: walking ranges...\n");

    /* Now walk through the ranges */
    rlen /= 4;
    rone = na + pna + ns;

    for (; rlen >= rone; rlen -= rone, ranges += rone) {
        offset = bus->map(addr, ranges, na, ns, pna);

        if (offset != OF_BAD_ADDR) {
            break;
        }
    }

    if (offset == OF_BAD_ADDR) {
        debug_printf("OF: not found !\n");
        return 1;
    }

    memcpy(addr, ranges + na, 4 * pna);

finish:
    of_dump_addr("OF: parent translation for:", addr, pna);
    debug_printf("OF: with offset: " PRu64 "\n", offset);

    /* Translate it into parent bus space */
    return pbus->translate(addr, offset, pna);
}

/**
 * @brief  把设备树中的地址翻译成 CPU 物理地址
 *
 * @details 从 `node_offset` 的父节点开始逐级上溯：每层用当前总线的
 *          `count_cells` 取 `na`/`ns`，经 `OF_CHECK_COUNTS` 校验后把
 *          `in_addr` 的前 `na * 4` 字节拷进本地 `addr`（最多
 *          `OF_MAX_ADDR_CELLS` 个 cell）；随后取父节点的 `pna`/`pns`，
 *          调用 `of_translate_one` 施加本层的 ranges 映射，并把父总线的
 *          cell 个数作为下一轮的 `na`/`ns`。到达根节点（父偏移为负）时，
 *          用 `of_read_number` 把 `addr` 中的 cell 汇总成结果。
 *          约定：某一层的 "#size-cells" 为 0（即 `ns` 为 0，未通过
 *          `OF_CHECK_COUNTS`）意味着该层不可翻译，本函数放弃并返回无效
 *          地址；这不是规范明文的规定，而是沿用 IBM 等厂商的传统做法。
 *
 * @param[in] blob        设备树 blob 首地址
 * @param[in] node_offset 持有待翻译地址的节点在结构块内的字节偏移
 * @param[in] in_addr     指向该节点 "reg" 之类属性中的地址 cell 序列（be32）
 * @param[in] rprop       上层用来做映射的属性名，通常为 "ranges"
 *
 * @return CPU 物理地址（本机字节序）；任一环节失败时返回 `OF_BAD_ADDR`
 *         （全 1 的 64 位值）
 */
uint64_t __of_translate_address(void *blob, int node_offset, const uint32_t *in_addr, const char *rprop)
{
    int            parent;
    struct of_bus *bus, *pbus;
    uint32_t       addr[OF_MAX_ADDR_CELLS];
    int            na, ns, pna, pns;
    uint64_t       result = OF_BAD_ADDR;

    debug_printf("OF: ** translation for device %s **\n", fdt_get_name(blob, node_offset, NULL));

    /* Get parent & match bus type */
    parent = fdt_parent_offset(blob, node_offset);

    if (parent < 0) {
        goto bail;
    }

    bus = &of_busses[0];

    /* Cound address cells & copy address locally */
    bus->count_cells(blob, parent, &na, &ns);

    if (!OF_CHECK_COUNTS(na, ns)) {
        printf("%s: Bad cell count for %s\n", __FUNCTION__, fdt_get_name(blob, node_offset, NULL));
        goto bail;
    }

    memcpy(addr, in_addr, na * 4);

    debug_printf("OF: bus is %s (na=%d, ns=%d) on %s\n", bus->name, na, ns, fdt_get_name(blob, parent, NULL));
    of_dump_addr("OF: translating address:", addr, na);

    /* Translate */
    for (;;) {
        /* Switch to parent bus */
        node_offset = parent;
        parent      = fdt_parent_offset(blob, node_offset);

        /* If root, we have finished */
        if (parent < 0) {
            debug_printf("OF: reached root node\n");
            result = of_read_number(addr, na);
            break;
        }

        /* Get new parent bus and counts */
        pbus = &of_busses[0];
        pbus->count_cells(blob, parent, &pna, &pns);

        if (!OF_CHECK_COUNTS(pna, pns)) {
            printf("%s: Bad cell count for %s\n", __FUNCTION__, fdt_get_name(blob, node_offset, NULL));
            break;
        }

        debug_printf("OF: parent bus is %s (na=%d, ns=%d) on %s\n", pbus->name, pna, pns, fdt_get_name(blob, parent, NULL));

        /* Apply bus translation */
        if (of_translate_one(blob, node_offset, bus, pbus, addr, na, ns, pna, rprop)) {
            break;
        }

        /* Complete the move up one level */
        na  = pna;
        ns  = pns;
        bus = pbus;

        of_dump_addr("OF: one level translation:", addr, na);
    }

bail:

    return result;
}

/**
 * @brief  按 "ranges" 属性把节点的地址单元翻译成 CPU 物理地址
 *
 * @details `__of_translate_address` 的薄封装，只把每层用于映射的属性名
 *          固定为 "ranges"（其它属性名如 "pci-address" 需直接调用底层
 *          函数）。翻译过程与失败语义完全继承被调函数。
 *
 * @param[in] blob        设备树 blob 首地址
 * @param[in] node_offset 持有待翻译地址的节点在结构块内的字节偏移
 * @param[in] in_addr     指向该节点 "reg" 属性中的地址 cell 序列（be32
 *                        单元，个数不少于父总线 "#address-cells"）
 *
 * @return CPU 物理地址（本机字节序）；父节点非法、单元个数不合法或
 *         ranges 无匹配时返回 `OF_BAD_ADDR`（全 1 的 64 位值），
 *         调用者需自行识别该哨兵值
 */
uint64_t fdt_translate_address(void *blob, int node_offset, const uint32_t *in_addr)
{
    return __of_translate_address(blob, node_offset, in_addr, "ranges");
}

/**
 * @brief  查找 compatible 匹配且 reg 翻译后等于给定物理地址的节点
 *
 * @details 用 `fdt_node_offset_by_compatible(fdt, -1, compat)` 依次遍历
 *          "compatible" 含 `compat` 的节点；对每个节点读取 "reg"
 *          （`len` 只用于接收长度，未参与判断），把 reg 首地址交给
 *          `fdt_translate_address` 沿 `ranges` 逐级翻译成 CPU 物理地址，
 *          与 `compat_off` 相等即返回该节点偏移。无 "reg" 属性的节点被
 *          跳过，继续查找下一个匹配节点。
 *
 * @param[in] blob       设备树 blob 首地址
 * @param[in] compat     要匹配的 compatible 字符串
 * @param[in] compat_off 目标 CPU 物理地址（名为 offset，实为翻译后的
 *                       地址，本机字节序）
 *
 * @return 命中节点的字节偏移（非负）；无命中返回 -FDT_ERR_NOTFOUND；
 *         `fdt_node_offset_by_compatible` 返回其它负错误码时行为见下方
 *         说明
 *
 * @note 循环只把 -FDT_ERR_NOTFOUND 当作终止条件：一旦扫描返回
 *       -FDT_ERR_BADMAGIC、-FDT_ERR_BADOFFSET 等其它负值，该值会被当作
 *       起始偏移再次传入 `fdt_node_offset_by_compatible`，而负偏移会
 *       使 `fdt_next_node` 跳过入参校验、从结构块头重新扫描，循环因此
 *       无法结束；翻译失败返回的 `OF_BAD_ADDR`（全 1）也会被当作正常
 *       地址参与比较。均属代码现状，本批仅登记不改。
 */
int fdt_node_offset_by_compat_reg(void *blob, const char *compat, uint64_t compat_off)
{
    int len, off = fdt_node_offset_by_compatible(blob, -1, compat);

    while (off != -FDT_ERR_NOTFOUND) {
        uint32_t *reg = (uint32_t *)fdt_getprop(blob, off, "reg", &len);

        if (reg) {
            if (compat_off == fdt_translate_address(blob, off, reg)) {
                return off;
            }
        }

        off = fdt_node_offset_by_compatible(blob, off, compat);
    }

    return -FDT_ERR_NOTFOUND;
}

/**
 * @brief  返回 blob 中下一个未被占用的 phandle 值
 *
 * @details 以 `fdt_next_node(blob, -1, NULL)` 从结构块起点开始深度优先
 *          遍历每一个节点（`depth` 传 NULL 表示不维护深度），用
 *          `fdt_get_phandle` 取各节点 phandle 的最大值（无 phandle 的
 *          节点贡献 0），最后返回最大值 +1。`max()` 宏在本仓库中取两个
 *          操作数的较大者，且两个操作数各求值一次。
 *
 * @param[in] blob 设备树 blob 首地址
 *
 * @return 可用的新 phandle（本机字节序）；blob 中没有任何 phandle 时
 *         返回 1
 *
 * @note 返回值类型是 `int` 而非 `uint32_t`：当已有最大 phandle 为
 *       0xffffffff 时 +1 溢出为 0，而 0 是非法 phandle；遍历过程不检查
 *       表头，也不处理 `fdt_next_node` 因 blob 损坏提前返回错误的可能，
 *       时间复杂度为 O(节点数 x 属性数)。均属代码现状，本批仅登记不改。
 */
int fdt_alloc_phandle(void *blob)
{
    int offset, phandle = 0;

    for (offset = fdt_next_node(blob, -1, NULL); offset >= 0; offset = fdt_next_node(blob, offset, NULL)) {
        phandle = max(phandle, fdt_get_phandle(blob, offset));
    }

    return phandle + 1;
}

/**
 * @brief  为指定节点写入 phandle（同时写兼容用的 "linux,phandle"）
 *
 * @details `#ifdef DEBUG` 分支（本文件开头已 `#undef DEBUG`，默认不参与
 *          编译）先用 `fdt_node_offset_by_phandle` 检查 `phandle` 是否已被
 *          别的节点占用；若占用则用 `fdt_get_path` 取两个节点路径打印后
 *          返回 -FDT_ERR_BADPHANDLE。随后两次调用
 *          `fdt_setprop_cell`（内部 `cpu_to_fdt32` 后按 4 字节写入）：
 *          先写标准的 "phandle"，失败即返回；再写为兼容老内核保留的
 *          "linux,phandle"，其结果作为本函数的返回值。
 *
 * @param[in] fdt       可写的设备树 blob
 * @param[in] nodeoffset 节点在结构块内的字节偏移（须指向 FDT_BEGIN_NODE）
 * @param[in] phandle   要设置的 phandle 值（本机字节序，须全局唯一；
 *                      0 与 0xffffffff 为非法值）
 *
 * @return 0 表示两个属性均已写入；负值为 -FDT_ERR_BADPHANDLE（仅 DEBUG
 *         分支）或 `fdt_setprop_cell` 的错误码（如 -FDT_ERR_NOSPACE、
 *         -FDT_ERR_BADOFFSET）
 *
 * @note 两次写入之间 blob 会重排，第二次写入失败时节点会只留下
 *       "phandle"，状态不完整；`phandle` 为 0 或 0xffffffff 时本函数不做
 *       拦截（非 DEBUG 分支），只在后续按 phandle 查找时被
 *       `fdt_node_offset_by_phandle` 判为 -FDT_ERR_BADPHANDLE。
 *       均属代码现状，本批仅登记不改。
 */
int fdt_set_phandle(void *fdt, int nodeoffset, uint32_t phandle)
{
    int ret;

#ifdef DEBUG
    int off = fdt_node_offset_by_phandle(fdt, phandle);

    if ((off >= 0) && (off != nodeoffset)) {
        char buf[64];

        fdt_get_path(fdt, nodeoffset, buf, sizeof(buf));
        printf("Trying to update node %s with phandle %u ", buf, phandle);

        fdt_get_path(fdt, off, buf, sizeof(buf));
        printf("that already exists in node %s.\n", buf);
        return -FDT_ERR_BADPHANDLE;
    }

#endif

    ret = fdt_setprop_cell(fdt, nodeoffset, "phandle", phandle);

    if (ret < 0) {
        return ret;
    }

    /*
     * For now, also set the deprecated "linux,phandle" property, so that we
     * don't break older kernels.
     */
    ret = fdt_setprop_cell(fdt, nodeoffset, "linux,phandle", phandle);

    return ret;
}

/**
 * @brief  取得（必要时创建）指定节点的 phandle 值
 *
 * @details 先用 `fdt_get_phandle` 读节点现有的 phandle（该函数依次查
 *          "phandle"、"linux,phandle"，长度不是 4 或属性缺失时返回 0）。
 *          返回 0 即认为没有 phandle，于是 `fdt_alloc_phandle` 取全局
 *          最大值 +1，再 `fdt_set_phandle` 同时写入 "phandle" 与
 *          "linux,phandle"（写入时由 `fdt_setprop_cell` 转成 be32）。
 *          已有 phandle 的节点不会被改动。
 *
 * @param[in] fdt        可写的设备树 blob
 * @param[in] nodeoffset 节点在结构块内的字节偏移
 *
 * @return 该节点的 phandle（本机字节序，范围 1..最大值+1）；节点本无
 *         phandle 且写入失败时返回 0
 *
 * @note 返回 0 有两种含义——"已存在的 phandle 恰为 0/无 phandle 且创建
 *       失败"与"节点偏移非法"，调用者无法区分；`fdt_get_phandle` 对非法
 *       偏移同样返回 0，于是会继续走创建分支并由 `fdt_set_phandle` 报错。
 *       属代码现状，本批仅登记不改。
 */
uint32_t fdt_create_phandle(void *fdt, int nodeoffset)
{
    /* see if there is a phandle already */
    int phandle = fdt_get_phandle(fdt, nodeoffset);

    /* if we got 0, means no phandle so create one */
    if (phandle == 0) {
        int ret;

        phandle = fdt_alloc_phandle(fdt);
        ret     = fdt_set_phandle(fdt, nodeoffset, phandle);

        if (ret < 0) {
            printf("Can't set phandle %u: %s\n", phandle, fdt_strerror(ret));
            return 0;
        }
    }

    return phandle;
}

/**
 * @brief  把节点的 "status" 属性设为指定状态对应的字符串
 *
 * @details `nodeoffset` 为负（调用者传入的错误码）时原样返回，不做任何
 *          修改。否则按 `status` 分支用 `fdt_setprop_string`（宏，写入
 *          `strlen + 1` 字节，含终止符）写入 "okay"、"disabled"、"fail"；
 *          `FDT_STATUS_FAIL_ERROR_CODE` 先用 `sprintf` 拼出
 *          "fail-<error_code>" 再写入。default 分支打印非法值并返回 -1。
 *          属性不存在时会被创建，写入会使 blob 内后续节点偏移发生变化。
 *
 * @param[in] fdt        可写的设备树 blob
 * @param[in] nodeoffset 节点在结构块内的字节偏移；负值表示透传错误
 * @param[in] status     目标状态，`enum fdt_status` 的四个取值之一
 * @param[in] error_code 仅 `FDT_STATUS_FAIL_ERROR_CODE` 使用，拼进
 *                       "fail-%d" 字符串；其它分支未使用
 *
 * @return 0 表示成功；负值为 `fdt_setprop_string` 的错误码
 *         （如 -FDT_ERR_NOSPACE）；`status` 非法或 `nodeoffset` 为负时
 *         分别返回 -1 与该负偏移
 *
 * @note `buf` 只有 16 字节而格式串是 "fail-%d"：`error_code` 以有符号
 *       `%d` 打印，最高位为 1 时输出 11 个字符（如
 *       "fail--2147483648"），加终止符共 17 字节会溢出栈缓冲；
 *       default 分支返回的 -1 不是 `FDT_ERR_*` 编码，`fdt_strerror`
 *       会把它判为 -FDT_ERR_BADVALUE。均属代码现状，本批仅登记不改。
 */
int fdt_set_node_status(void *fdt, int nodeoffset, enum fdt_status status, uint32_t error_code)
{
    char buf[16];
    int  ret = 0;

    if (nodeoffset < 0) {
        return nodeoffset;
    }

    switch (status) {
        case FDT_STATUS_OKAY:
            ret = fdt_setprop_string(fdt, nodeoffset, "status", "okay");
            break;

        case FDT_STATUS_DISABLED:
            ret = fdt_setprop_string(fdt, nodeoffset, "status", "disabled");
            break;

        case FDT_STATUS_FAIL:
            ret = fdt_setprop_string(fdt, nodeoffset, "status", "fail");
            break;

        case FDT_STATUS_FAIL_ERROR_CODE:
            sprintf(buf, "fail-%d", error_code);
            ret = fdt_setprop_string(fdt, nodeoffset, "status", buf);
            break;

        default:
            printf("Invalid fdt status: %x\n", status);
            ret = -1;
            break;
    }

    return ret;
}

/**
 * @brief  按别名（或路径）设置目标节点的 "status" 属性
 *
 * @details 先 `fdt_path_offset(fdt, alias)` 解析入参：以 '/' 开头按绝对
 *          路径逐级查找，否则把首段当作 `/aliases` 中的别名再递归解析；
 *          解析失败得到的负错误码原样传给 `fdt_set_node_status`，后者对
 *          负偏移直接透传，因此路径非法时不会修改任何属性。
 *
 * @param[in] fdt        可写的设备树 blob
 * @param[in] alias      节点别名名或绝对路径
 * @param[in] status     目标状态，取值见 `enum fdt_status`
 * @param[in] error_code 仅 `FDT_STATUS_FAIL_ERROR_CODE` 使用，用于拼出
 *                       "fail-<error_code>" 字符串；其它取值下未使用
 *
 * @return 0 表示成功；负值为 `fdt_path_offset`
 *         （如 -FDT_ERR_BADPATH）或 `fdt_set_node_status` 的错误码
 */
int fdt_set_status_by_alias(void *fdt, const char *alias, enum fdt_status status, uint32_t error_code)
{
    int offset = fdt_path_offset(fdt, alias);

    return fdt_set_node_status(fdt, offset, status, error_code);
}

#if defined(CONFIG_VIDEO)
/**
 * @brief  给 compatible 匹配的第一个显示节点写入 128 字节 EDID 属性
 *
 * @details 用 `fdt_node_offset_by_compatible(blob, -1, compat)` 只取第一个
 *          匹配节点（不遍历其余同名 compatible 的节点），把 `edid_buf`
 *          的前 128 字节写入该节点的 "edid" 属性。空间不足
 *          （-FDT_ERR_NOSPACE）时调用 `fdt_increase_size(blob, 512)`
 *          扩容后 `goto add_edid` 重试一次、两次…直到成功或扩容也失败
 *          （转 `err_size` 打印并透传扩容的错误码）；其它负值直接打印后
 *          返回。未找到匹配节点时什么都不做，返回 0。
 *
 * @param[in] blob     可写的设备树 blob
 * @param[in] compat   要匹配的 compatible 字符串
 * @param[in] edid_buf EDID 数据缓冲区（函数按 128 字节读取，不看其真实长度）
 *
 * @return 0 表示已写入或无需写入；负值为 `fdt_setprop` 的写入错误码或
 *         `fdt_increase_size` 的扩容错误码
 *
 * @note EDID 长度硬编码为 128 且无长度入参，缓冲区不足 128 字节时会越界
 *       读；`blob` 未做 `fdt_check_header`，`fdt_node_offset_by_compatible`
 *       返回 -FDT_ERR_NOTFOUND 之外的负错误码（如 -FDT_ERR_BADMAGIC）时
 *       仍会被当作节点偏移传给 `fdt_setprop`。均属代码现状，
 *       本批仅登记不改。
 */
int fdt_add_edid(void *blob, const char *compat, unsigned char *edid_buf)
{
    int noff;
    int ret;

    noff = fdt_node_offset_by_compatible(blob, -1, compat);

    if (noff != -FDT_ERR_NOTFOUND) {
        debug_printf("%s: %s\n", fdt_get_name(blob, noff, 0), compat);
    add_edid:
        ret = fdt_setprop(blob, noff, "edid", edid_buf, 128);

        if (ret == -FDT_ERR_NOSPACE) {
            ret = fdt_increase_size(blob, 512);

            if (!ret) {
                goto add_edid;
            } else {
                goto err_size;
            }
        } else if (ret < 0) {
            printf("Can't add property: %s\n", fdt_strerror(ret));
            return ret;
        }
    }

    return 0;
err_size:
    printf("Can't increase blob size: %s\n", fdt_strerror(ret));
    return ret;
}
#endif

/**
 * @brief  校验某别名指向的设备其 CPU 物理地址与给定值是否一致
 *
 * @details 在 `/aliases` 节点（`anode`）里读取名为 `alias` 的属性，其值
 *          是目标节点的路径；路径不存在时视为"无需校验"。随后
 *          `fdt_path_offset` 定位目标节点、`fdt_getprop` 取其 "reg"
 *          属性，再用 `fdt_translate_address` 沿 `ranges` 逐级翻译成
 *          CPU 物理地址，与 `addr` 比较；不一致（或翻译失败得到
 *          `OF_BAD_ADDR`）时打印告警。每一步失败都会打印相应的 Warning。
 *
 * @param[in] fdt   设备树 blob 首地址
 * @param[in] anode `/aliases` 节点在结构块内的字节偏移
 * @param[in] alias 要检查的别名属性名（不是路径）
 * @param[in] addr  调用方认为该设备应有的 CPU 物理地址
 *
 * @return 1 表示一致或该别名不存在（不算失败）；0 表示别名指向的节点
 *         非法、节点无 "reg" 属性或地址不匹配
 *
 * @note `fdt_getprop` 输出的 `len` 从未参与判断："reg" 短于父总线
 *       "#address-cells" 要求的单元数时，`fdt_translate_address` 仍会
 *       越读其后字节。本函数返回的是 0/1 布尔量而非 libfdt 错误码。
 *       均属代码现状，本批仅登记不改。
 */
int fdt_verify_alias_address(void *fdt, int anode, const char *alias, uint64_t addr)
{
    const char     *path;
    const uint32_t *reg;
    int             node, len;
    uint64_t        dt_addr;

    path = fdt_getprop(fdt, anode, alias, NULL);

    if (!path) {
        /* If there's no such alias, then it's not a failure */
        return 1;
    }

    node = fdt_path_offset(fdt, path);

    if (node < 0) {
        printf(
            "Warning: device tree alias '%s' points to invalid "
            "node %s.\n",
            alias, path);
        return 0;
    }

    reg = fdt_getprop(fdt, node, "reg", &len);

    if (!reg) {
        printf("Warning: device tree node '%s' has no address.\n", path);
        return 0;
    }

    dt_addr = fdt_translate_address(fdt, node, reg);

    if (addr != dt_addr) {
        printf(
            "Warning: U-Boot configured device %s at address " PRu64 ",\n"
            " but the device tree has it address " PRu64 ".\n",
            alias, addr, dt_addr);
        return 0;
    }

    return 1;
}

/**
 * @brief  取 SOC / PCI 桥节点在其父总线空间中的基地址
 *
 * @details 先用 `fdt_getprop` 读节点的 "#address-cells"（长度经 `size`
 *          输出），属性存在且恰为 4 字节时把它的值作为 `naddr`，否则按
 *          规范默认 `naddr = 2`。再读节点的 "ranges"：不存在时直接返回 0；
 *          存在时跳过第一个 range 元组开头的 `naddr` 个"孩子地址"cell，
 *          把紧随其后的"父地址"cell 当作该节点的 "reg" 值交给
 *          `fdt_translate_address` 逐层向上翻译，得到的是第一个元组
 *          父侧基地址对应的 CPU 物理地址。
 *
 * @param[in] fdt  设备树 blob 首地址
 * @param[in] node 节点在结构块内的字节偏移
 *
 * @return 翻译后的基地址（本机字节序）；节点没有 "ranges" 属性时返回 0
 *
 * @note `naddr` 取的是 `*prop` 的原始 be32 存储值，未做 `fdt32_to_cpu`
 *       转换：本仓库的字节序宏在小端环境恒做交换，因此
 *       "#address-cells" = 2 会被读成 0x02000000，`prop + naddr`
 *       随即越出 blob；返回 0 既可能表示"无 ranges"，也可能表示基地址
 *       真是 0，调用者无法区分；"ranges" 短于一个元组时同样会越界读。
 *       均属代码现状，本批仅登记不改。
 */
uint64_t fdt_get_base_address(void *fdt, int node)
{
    int             size;
    uint32_t        naddr;
    const uint32_t *prop;

    prop = fdt_getprop(fdt, node, "#address-cells", &size);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (prop && size == 4) {
        naddr = *prop;
    } else {
        naddr = 2;
    }

    prop = fdt_getprop(fdt, node, "ranges", &size);

    return prop ? fdt_translate_address(fdt, node, prop + naddr) : 0;
}
