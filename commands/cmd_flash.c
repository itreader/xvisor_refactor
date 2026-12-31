/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file cmd_flash.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Flash（MTD）读写与擦除命令
 *
 * @details 向管理终端提供 `flash` 命令，把 Linux MTD 风格的 `struct mtd_info`
 *          封装成命令行操作：`list` 枚举 `mtd_get_device()` 返回的所有设备，
 *          `read` 按分页读出并 hex dump，`write` 把命令行给出的十六进制字节串
 *          写入指定偏移，`erase` 逐块擦除并在每块前询问确认。
 *          参数解析由 `flash_args_common()`/`flash_args()` 完成，交互确认由
 *          `flash_question()` 完成；子命令表为 `command[]`，入口为
 *          `cmd_flash_exec`。
 */

#include <linux/mtd/mtd.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command Flash"      /**< 模块描述 */
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski" /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                /**< 模块许可证 */
#define MODULE_IPRIORITY 0                    /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_flash_init        /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_flash_exit        /**< 模块退出函数名 */
/**@}*/

static void cmd_flash_usage(vmm_char_device_t *cdev);

/**
 * @brief 列举系统中已注册的 MTD 设备（`flash list`）
 *
 * @details 从 0 开始反复调用 `mtd_get_device(i++)`，直到返回 NULL 为止，
 *          逐个打印设备名。
 *
 * @param[in] cdev  接收输出的字符设备
 * @param[in] argc  未使用
 * @param[in] argv  未使用
 * @return 固定返回 VMM_OK（无设备时只打印提示）
 *
 * @note 打印用的 `i` 在取值后已自增，因此设备号显示比真实编号大 1
 *       （第一个设备显示为 "MTD 1"）。属代码现状，本批仅登记不改。
 */
static int cmd_flash_list(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    uint32_t         i   = 0;
    struct mtd_info *mtd = NULL;

    mtd                  = mtd_get_device(i++);

    if (!mtd) {
        vmm_cdev_printf(cdev, "No MTD device registered\n");
    }

    while (mtd) {
        vmm_cdev_printf(cdev, "MTD %d: %s\n", i, mtd->name);
        mtd = mtd_get_device(i++);
    }

    return VMM_OK;
}

/**
 * @brief 一次 flash 操作所需的全部参数
 *
 * @details 由 `flash_args_common()`/`flash_args()` 填充，随后被
 *          `cmd_flash_read()`、`flash_erase()` 等按块循环消费。
 */
typedef struct flash_op {
    struct mtd_info *mtd;      /**< 目标 MTD 设备 */
    int              id;       /**< 命令行给出的设备编号 */
    off_t            offset;   /**< 起始偏移（擦除时会被向下对齐到块边界） */
    size_t           len;      /**< 剩余待处理长度，循环中递减 */
    uint8_t         *buf;      /**< 读/写数据缓冲 */
    size_t           buf_len;  /**< 单次传输长度，上限为 VMM_PAGE_SIZE */
} flash_op;

#define DUMP_COUNT 8                            /**< `dump_buf()` 每行打印的字节数 */

/**
 * @brief 以每行 8 字节的格式 dump 读到的缓冲内容
 *
 * @details 只要剩余字节数严格大于 DUMP_COUNT 就打印一整行 8 个字节，
 *          地址列使用 `idx + op->offset`；循环结束后若仍有剩余字节，
 *          先打印地址再逐个打印字节。
 *
 * @param[in]     cdev 接收输出的字符设备
 * @param[in,out] op   提供 `buf`、`buf_len`、`len` 与 `offset`；不修改其内容
 *
 * @note 收尾行的字节循环条件写成 `idx < op->len` 而非 `idx < op->buf_len`。
 *       当一次读入的 `len` 大于缓冲长度 `buf_len` 时（`buf_len` 被截断到
 *       VMM_PAGE_SIZE），会越界读取 `op->buf` 之后的内存。属代码现状，
 *       本批仅登记不改。
 * @note 剩余字节数恰好等于 8 时不会被上面的整行循环打印，而是走收尾分支，
 *       输出格式与整行一致但多一个空格分隔。
 */
static void dump_buf(vmm_char_device_t *cdev, flash_op *op)
{
    size_t idx = 0;

    while ((op->buf_len - idx) > DUMP_COUNT) {
        vmm_cdev_printf(
            cdev,
            "0x%08X: 0x%02X 0x%02X 0x%02X 0x%02X "
            "0x%02X 0x%02X 0x%02X 0x%02X\n",
            idx + op->offset, op->buf[idx], op->buf[idx + 1], op->buf[idx + 2], op->buf[idx + 3], op->buf[idx + 4], op->buf[idx + 5],
            op->buf[idx + 6], op->buf[idx + 7]);
        idx += DUMP_COUNT;
    }

    if (op->buf_len - idx) {
        vmm_cdev_printf(cdev, "0x%08X:", idx + op->offset);

        while (idx < op->len) {
            vmm_cdev_printf(cdev, " 0x%02X", op->buf[idx++]);
        }

        vmm_cdev_printf(cdev, "\n");
    }
}

/**
 * @brief 解析 flash 命令的公共参数（设备号与偏移）
 *
 * @details 先把 `op` 整体清零，然后要求 `argc >= 3`；用 `atoi(argv[2])` 取 MTD
 *          设备号并经 `mtd_get_device()` 换取 `struct mtd_info`，设备不存在时
 *          返回 VMM_ERR_NODEV；偏移默认 0，若给出 `argv[3]` 则用
 *          `strtoull(argv[3], NULL, 0)` 解析（支持 0x 前缀与八进制）。
 *
 * @param[in]     cdev  接收错误输出的字符设备
 * @param[in]     argc  参数个数
 * @param[in]     argv  参数数组，argv[1] 为子命令名
 * @param[out]    op    填充 `id`、`mtd`、`offset`（其余字段被清零）
 * @return 成功返回 VMM_OK；参数不足返回 VMM_ERR_FAIL；设备不存在返回 VMM_ERR_NODEV
 */
static int flash_args_common(vmm_char_device_t *cdev, int argc, char **argv, flash_op *op)
{
    memset(op, 0, sizeof(flash_op));

    if (argc < 3) {
        cmd_flash_usage(cdev);
        return VMM_ERR_FAIL;
    }

    op->id = atoi(argv[2]);

    if (NULL == (op->mtd = mtd_get_device(op->id))) {
        vmm_cdev_printf(cdev, "MTD device id %d does not exists\n", op->id);
        return VMM_ERR_NODEV;
    }

    op->offset = 0;

    if (argc >= 4) {
        op->offset = strtoull(argv[3], NULL, 0);
    }

    return VMM_OK;
}

/**
 * @brief 在公共参数之上再解析长度并换算单次传输长度
 *
 * @details 复用 `flash_args_common()` 后：若给出 `argv[4]` 则用
 *          `strtoull(argv[4], NULL, 0)` 作为长度，并要求其不小于 1；否则按设备
 *          类型取默认长度——NAND 取 `mtd->write_size`（一页），其它（NOR）取
 *          `mtd->erase_size`（一块）。最后把 `buf_len` 设为长度与 VMM_PAGE_SIZE
 *          的较小者，作为单次元缓冲大小。
 *
 * @param[in]     cdev 接收错误输出的字符设备
 * @param[in]     argc 参数个数
 * @param[in]     argv 参数数组
 * @param[out]    op   追加填充 `len` 与 `buf_len`
 * @return 成功返回 VMM_OK；长度非法或公共参数错误时返回对应错误码
 *
 * @note 长度非法时打印用的是 `%d` 而 `op->len` 为 `size_t`，格式与实参宽度不符。
 *       属代码现状，本批仅登记不改。
 */
static int flash_args(vmm_char_device_t *cdev, int argc, char **argv, flash_op *op)
{
    int err = 0;

    if (VMM_OK != (err = flash_args_common(cdev, argc, argv, op))) {
        return err;
    }

    if (argc >= 5) {
        op->len = strtoull(argv[4], NULL, 0);

        if (1 > op->len) {
            vmm_cdev_printf(cdev, "Ucorrect length %d\n", op->len);
            return VMM_ERR_FAIL;
        }
    } else {
        if (MTD_NANDFLASH == op->mtd->type) {
            op->len = op->mtd->write_size;
        } else {
            op->len = op->mtd->erase_size;
        }
    }

    op->buf_len = op->len;

    if (VMM_PAGE_SIZE < op->buf_len) {
        op->buf_len = VMM_PAGE_SIZE;
    }

    return VMM_OK;
}

/**
 * @brief 读出并 dump 一段 flash 内容（`flash read <ID> [offset] [length]`）
 *
 * @details 用 `flash_args()` 得到设备、偏移与长度后分配 `buf_len` 字节的缓冲，
 *          然后按 `buf_len` 为单位循环调用
 *          `mtd_read(mtd, offset, buf_len, &retlen, buf)`：若驱动实际返回的
 *          `retlen` 小于请求长度，就把 `buf_len` 与 `len` 同时收缩到 `retlen`
 *          （视为到达设备末尾），再交给 `dump_buf()` 打印，最后推进偏移并递减
 *          剩余长度，直到 `len` 归零。
 *
 * @param[in] cdev  接收输出的字符设备
 * @param[in] argc  参数个数
 * @param[in] argv  参数数组
 * @return 成功返回 VMM_OK；参数解析失败、内存不足或读失败时返回对应错误码
 *         （读失败时缓冲已被释放）
 *
 * @note 若驱动返回 `retlen == 0`（例如偏移已越过设备末尾），`buf_len` 会被置 0，
 *       `op.len -= 0` 使 `while (op.len)` 无法推进，循环不会结束。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_flash_read(vmm_char_device_t *cdev, int argc, char **argv)
{
    int      err    = 0;
    size_t   retlen = 0;
    flash_op op;

    if (VMM_OK != (err = flash_args(cdev, argc, argv, &op))) {
        return err;
    }

    if (NULL == (op.buf = vmm_malloc(op.buf_len))) {
        vmm_cdev_printf(cdev, "Failed to allocate read buffer\n");
        return VMM_ERR_NOMEM;
    }

    while (op.len) {
        vmm_cdev_printf(cdev, "Reading flash %s from 0x%08X 0x%X bytes\n", op.mtd->name, op.offset, op.buf_len);

        if (0 != (err = mtd_read(op.mtd, op.offset, op.buf_len, &retlen, op.buf))) {
            vmm_cdev_printf(cdev, "Failed to read the mtd device %s\n", op.mtd->name);
            vmm_free(op.buf);
            return err;
        }

        if (retlen < op.buf_len) {
            op.buf_len = retlen;
            op.len     = op.buf_len;
        }

        dump_buf(cdev, &op);
        op.offset += op.buf_len;
        op.len -= op.buf_len;
    }

    vmm_free(op.buf);

    return VMM_OK;
}

/**
 * @brief 擦除完成回调：向发起命令的字符设备打印 "Done"
 *
 * @details `mtd_erase()` 是同步语义下仍会调用 `instr->callback()` 的接口
 *          （见 `drivers/mtd/mtdcore.c` 与 `drivers/mtd/devices/m25p80.c`），
 *          本回调通过 `info->private` 里存放的字符设备指针找回输出目标。
 *
 * @param[in] info 擦除请求描述，使用其中的 `private`（即 `vmm_char_device_t *`）
 */
static void flash_erase_cb(struct erase_info *info)
{
    vmm_char_device_t *cdev = (vmm_char_device_t *)info->private;

    vmm_cdev_printf(cdev, "Done\n");
}

/**
 * @brief 询问用户是否继续（破坏性操作前的确认）
 *
 * @details 打印 `Continue [Y/n]?` 后用 `vmm_cgetc(cdev, FALSE)` 读取一个字符，
 *          直接回车、'y' 或 'Y' 视为确认。
 *
 * @param[in] cdev 提问并接收输入的字符设备
 * @return 确认返回 1，其它输入返回 0
 *
 * @note 回显用的是 `vmm_printf()` 写到系统控制台，而非传入的 `cdev`，
 *       通过 telnet 等远程终端交互时换行不会回显到该终端。
 *       属代码现状，本批仅登记不改。
 */
static int flash_question(vmm_char_device_t *cdev)
{
    char ans = 0;

    vmm_cdev_printf(cdev, "Continue [Y/n]?\n");
    ans = vmm_cgetc(cdev, FALSE);
    vmm_printf("\n");
    return (ans == '\n') || (ans == 'y') || (ans == 'Y');
}

/**
 * @brief 按块擦除 flash，每块擦除前询问确认
 *
 * @details 先要求 `op->len` 与擦除块大小对齐（`op->len & erase_size_mask` 必须为
 *          0），再把 `op->offset` 向下对齐到块边界。随后在 `while (op->len)`
 *          循环里逐块处理：`mtd_block_isbad()` 命中坏块时打印提示并跳过
 *          （推进一个块）；否则打印将要擦除的块并调用 `flash_question()`，
 *          用户拒绝则跳过；确认后用 `struct erase_info` 描述本次擦除
 *          （`addr` = 当前偏移，`len` = 剩余总长度，`private` = 字符设备，
 *          `callback` = `flash_erase_cb`）并调用 `mtd_erase()`。
 *
 * @param[in]     cdev 接收提示与读取确认输入的字符设备
 * @param[in,out] op   读写 `offset`/`len`（跳过坏块或拒绝确认时推进）
 * @return 长度未对齐时返回 VMM_ERR_FAIL；其余情况固定返回 VMM_OK
 *
 * @note 擦除分支既不推进 `op->offset` 也不递减 `op->len`，且未检查 `mtd_erase()`
 *       的返回值，因此一次确认成功后 `while (op->len)` 不会退出（死循环）。
 *       属代码现状，本批仅登记不改。
 * @note 传给 `mtd_erase()` 的 `info.len` 是"剩余总长度"而不是一个擦除块的大小，
 *       与逐块确认的提示语义不一致。属代码现状，本批仅登记不改。
 */
static int flash_erase(vmm_char_device_t *cdev, flash_op *op)
{
    struct erase_info info;

    if (op->len & op->mtd->erase_size_mask) {
        vmm_cdev_printf(
            cdev,
            "Uncorrect length 0x%X, a block size is "
            "0x%08X\n",
            op->len, op->mtd->erase_size);
        return VMM_ERR_FAIL;
    }

    op->offset &= ~op->mtd->erase_size_mask;

    while (op->len) {
        if (mtd_block_isbad(op->mtd, op->offset)) {
            vmm_cdev_printf(
                cdev,
                "%s block at 0x%08X is bad, "
                "skipping...",
                op->mtd->name, op->offset);
            op->offset += op->mtd->erase_size;
            op->len -= op->mtd->erase_size;
            continue;
        }

        vmm_cdev_printf(
            cdev,
            "This will erasing the %s block at "
            "0x%08X\n",
            op->mtd->name, op->offset);

        if (!flash_question(cdev)) {
            vmm_cdev_printf(cdev, "Skipping...\n");
            op->offset += op->mtd->erase_size;
            op->len -= op->mtd->erase_size;
            continue;
        }

        vmm_cdev_printf(cdev, "Erasing...\n");
        memset(&info, 0, sizeof(struct erase_info));
        info.mtd      = op->mtd;
        info.addr     = op->offset;
        info.len      = op->len;
        info.private  = (uint64_t)cdev;
        info.callback = flash_erase_cb;
        vmm_printf("Sizeof %zu, Addr 0x%p, cb 0x%p\n", sizeof(struct erase_info), &info, info.callback);
        mtd_erase(op->mtd, &info);
    }

    return VMM_OK;
}

/**
 * @brief `flash erase <ID> [offset] [length]` 的子命令入口
 *
 * @param[in] cdev 接收提示与读取确认输入的字符设备
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组
 * @return 固定返回 VMM_OK（见下方说明），实际擦除结果不作为返回值
 *
 * @note 两个失败分支都 `return err`，而 `err` 初始化为 VMM_OK 且从未被赋值，
 *       因此参数解析失败或擦除失败时本命令仍报告成功；
 *       `flash_erase()` 的错误码同样被丢弃。属代码现状，本批仅登记不改。
 */
static int cmd_flash_erase(vmm_char_device_t *cdev, int argc, char **argv)
{
    int      err = VMM_OK;
    flash_op op;

    if (VMM_OK != flash_args(cdev, argc, argv, &op)) {
        return err;
    }

    if (VMM_OK != flash_erase(cdev, &op)) {
        return err;
    }

    return VMM_OK;
}

/**
 * @brief `flash write <ID> <offset> <bytes> ...` 的子命令入口
 *
 * @details 用 `flash_args_common()` 解析设备与偏移（不解析长度），先提示写入前
 *          对应块必须已擦除并经 `flash_question()` 确认；再把 `argv[4..argc-1]`
 *          逐个按十六进制 `strtoull()` 取低 8 位装入临时缓冲区，边装边打印，
 *          最后一次性调用 `mtd_write()` 写入 `argc - 4` 字节并释放缓冲区。
 *
 * @param[in]     cdev 接收提示与读取确认输入的字符设备
 * @param[in]     argc 参数个数，`argc - 4` 为待写入字节个数
 * @param[in]     argv 参数数组：`argv[1]` 为子命令名，`argv[2]` 为设备 ID，
 *                     `argv[3]` 为偏移，`argv[4]` 起为十六进制数据字节
 * @return 参数解析失败返回 `flash_args_common()` 的错误码；用户拒绝或无数据时
 *         返回 VMM_OK；成功写入返回 VMM_OK；仅内存分配失败返回 VMM_ERR_NOMEM
 *
 * @note 缓冲区按 `vmm_malloc(argc - 5)` 分配，写入循环却按
 *       `for (idx = 0; idx < argc - 4; ++idx)` 访问 `buf[argc - 4]` 之前的
 *       全部元素，即比分配大小多写 1 字节，存在堆溢出。
 *       属代码现状，本批仅登记不改。
 * @note `mtd_write()` 失败只打印提示，函数仍返回初值 `err`（VMM_OK）；
 *       写入实际长度 `retlen` 也未被使用。属代码现状，本批仅登记不改。
 */
static int cmd_flash_write(vmm_char_device_t *cdev, int argc, char **argv)
{
    int      err    = VMM_OK;
    int      idx    = 0;
    size_t   retlen = 0;
    flash_op op;
    uint8_t *buf = NULL;

    if (VMM_OK != (err = flash_args_common(cdev, argc, argv, &op))) {
        return err;
    }

    vmm_cdev_printf(
        cdev,
        "Before writing, the %s block at 0x%08X must have "
        "been erased?\n",
        op.mtd->name, op.offset & ~op.mtd->erase_size_mask);

    if (!flash_question(cdev)) {
        vmm_cdev_printf(cdev, "Exiting...\n");
        return VMM_OK;
    }

    if (argc - 4 <= 0) {
        vmm_cdev_printf(cdev, "Nothing to write, exiting\n");
        return VMM_OK;
    }

    if (NULL == (buf = vmm_malloc(argc - 5))) {
        return VMM_ERR_NOMEM;
    }

    for (idx = 0; idx < argc - 4; ++idx) {
        buf[idx] = strtoull(argv[idx + 4], NULL, 16);
        vmm_cdev_printf(cdev, "Writing at 0x%08X 0x%02X\n", op.offset + idx, buf[idx]);
    }

    if (0 != mtd_write(op.mtd, op.offset, argc - 4, &retlen, buf)) {
        vmm_cdev_printf(cdev, "Failed to write %s at 0x%08X\n", op.mtd->name, op.offset);
    }

    vmm_free(buf);

    return err;
}

/**
 * @brief 输出 `flash` 命令的用法说明
 *
 * @details 依次打印 `read`、`erase`、`write`、`list` 四个子命令的语法，
 *          供 `flash help`、未知子命令以及全局 `help flash` 复用。
 *
 * @param[in] cdev 输出目标字符设备
 */
static void cmd_flash_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(
        cdev, "   flash read <ID> [offset] [length] - Read flash "
              "device 'ID' \n"
              "  from 'offset' (0 by default), up to 'length' bytes "
              "(a page size for NAND, a block size for NOR) by "
              "default)\n");
    vmm_cdev_printf(
        cdev, "   flash erase <ID> [offset] [length] - Erase "
              "flash device 'ID' \n"
              "  from 'offset' (0 by default), up to 'length' bytes "
              "(the length should be block aligned)\n");
    vmm_cdev_printf(
        cdev, "   flash write <ID> <offset> <bytes> ... - Write "
              "on flash device 'ID' \n"
              "  at 'offset' the given bytes given in hexadecimal format"
              "\n");
    vmm_cdev_printf(cdev, "   flash list - List flash device with their ID\n");
}

/**
 * @brief `flash help` 的子命令入口
 *
 * @param[in] cdev 输出目标字符设备
 * @param[in] argc 未使用
 * @param[in] argv 未使用
 * @return 固定返回 VMM_OK
 */
static int cmd_flash_help(vmm_char_device_t *cdev, int __unused argc, char __unused **argv)
{
    cmd_flash_usage(cdev);
    return VMM_OK;
}

/** @brief `flash` 子命令表项（匿名结构体） */
static const struct {
    char *name;                                         /**< 子命令名，末尾以 NULL 结束 */
    int (*function)(vmm_char_device_t *, int, char **); /**< 子命令处理函数 */
} command[] = {
    {"help",  cmd_flash_help },
    {"list",  cmd_flash_list },
    {"read",  cmd_flash_read },
    {"write", cmd_flash_write},
    {"erase", cmd_flash_erase},
    {NULL,    NULL           },
};

/**
 * @brief `flash` 命令总入口：按 `argv[1]` 分发到子命令表
 *
 * @details 顺序遍历 `command[]`，用 `strcmp()` 精确匹配 `argv[1]`
 *          （区分大小写），命中后原样把 `argc`/`argv` 交给子命令处理函数并把
 *          其返回值作为本命令的返回值。
 *
 * @param[in] cdev 输出目标字符设备
 * @param[in] argc 参数个数，`argc <= 1` 表示只输入了 `flash`
 * @param[in] argv 参数数组，`argv[1]` 为子命令名
 * @return 命中子命令时返回该子命令的返回值；未带子命令或名字未知时打印用法并
 *         返回 VMM_ERR_FAIL
 */
static int cmd_flash_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int index = 0;

    if (argc <= 1) {
        goto fail;
    }

    while (command[index].name) {
        if (strcmp(argv[1], command[index].name) == 0) {
            return command[index].function(cdev, argc, argv);
        }

        index++;
    }

fail:
    cmd_flash_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief 注册到命令管理器的 `flash` 命令描述符 */
static vmm_command_t cmd_flash = {
    .name  = "flash",
    .desc  = "control commands for flash operations",
    .usage = cmd_flash_usage,
    .exec  = cmd_flash_exec,
};

/**
 * @brief 模块初始化：把 `flash` 命令注册进命令管理器
 *
 * @return 返回 `vmm_command_manager_register_cmd()` 的结果
 */
static int __init cmd_flash_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_flash);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_flash_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_flash);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
