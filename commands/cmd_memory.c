/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file cmd_memory.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief memory 命令的实现
 *
 * @details 提供 `memory` 命令行子命令：`dump8`/`dump16`/`dump32` 与
 *          `iodump8`/`iodump16`/`iodump32` 按指定单元宽度逐页读取主机物理
 *          内存并以十六进制打印；`crc32`/`md5`/`sha256` 对一段物理地址范围
 *          计算校验值或摘要；`modify8`/`modify16`/`modify32` 向物理地址连续
 *          写入若干数值；`copy` 在两段物理地址之间按页分块复制。dump 类操作
 *          通过处理器间中断（IPI）投递到目标主机 CPU 上执行，以获得该 CPU
 *          视角下的地址映射结果。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#if CONFIG_CRYPTO_HASH_MD5
#include <libs/md5.h>
#endif

#if CONFIG_CRYPTO_HASH_SHA256
#include <libs/sha256.h>
#endif

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command memory"    /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"        /**< 模块作者 */
#define MODULE_LICENSE   "GPL"               /**< 模块许可证 */
#define MODULE_IPRIORITY 0                   /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_memory_init     /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_memory_exit     /**< 模块退出函数名 */
/**@}*/

/** @brief 标准 CRC-32（反序多项式 `0xEDB88320`）按字节查表法的 256 项查找表 */
static uint32_t crc32_tab[] = {
    0x00000000, 0x77073096, 0xee0e612c, 0x990951ba, 0x076dc419, 0x706af48f, 0xe963a535, 0x9e6495a3, 0x0edb8832, 0x79dcb8a4, 0xe0d5e91e, 0x97d2d988,
    0x09b64c2b, 0x7eb17cbd, 0xe7b82d07, 0x90bf1d91, 0x1db71064, 0x6ab020f2, 0xf3b97148, 0x84be41de, 0x1adad47d, 0x6ddde4eb, 0xf4d4b551, 0x83d385c7,
    0x136c9856, 0x646ba8c0, 0xfd62f97a, 0x8a65c9ec, 0x14015c4f, 0x63066cd9, 0xfa0f3d63, 0x8d080df5, 0x3b6e20c8, 0x4c69105e, 0xd56041e4, 0xa2677172,
    0x3c03e4d1, 0x4b04d447, 0xd20d85fd, 0xa50ab56b, 0x35b5a8fa, 0x42b2986c, 0xdbbbc9d6, 0xacbcf940, 0x32d86ce3, 0x45df5c75, 0xdcd60dcf, 0xabd13d59,
    0x26d930ac, 0x51de003a, 0xc8d75180, 0xbfd06116, 0x21b4f4b5, 0x56b3c423, 0xcfba9599, 0xb8bda50f, 0x2802b89e, 0x5f058808, 0xc60cd9b2, 0xb10be924,
    0x2f6f7c87, 0x58684c11, 0xc1611dab, 0xb6662d3d, 0x76dc4190, 0x01db7106, 0x98d220bc, 0xefd5102a, 0x71b18589, 0x06b6b51f, 0x9fbfe4a5, 0xe8b8d433,
    0x7807c9a2, 0x0f00f934, 0x9609a88e, 0xe10e9818, 0x7f6a0dbb, 0x086d3d2d, 0x91646c97, 0xe6635c01, 0x6b6b51f4, 0x1c6c6162, 0x856530d8, 0xf262004e,
    0x6c0695ed, 0x1b01a57b, 0x8208f4c1, 0xf50fc457, 0x65b0d9c6, 0x12b7e950, 0x8bbeb8ea, 0xfcb9887c, 0x62dd1ddf, 0x15da2d49, 0x8cd37cf3, 0xfbd44c65,
    0x4db26158, 0x3ab551ce, 0xa3bc0074, 0xd4bb30e2, 0x4adfa541, 0x3dd895d7, 0xa4d1c46d, 0xd3d6f4fb, 0x4369e96a, 0x346ed9fc, 0xad678846, 0xda60b8d0,
    0x44042d73, 0x33031de5, 0xaa0a4c5f, 0xdd0d7cc9, 0x5005713c, 0x270241aa, 0xbe0b1010, 0xc90c2086, 0x5768b525, 0x206f85b3, 0xb966d409, 0xce61e49f,
    0x5edef90e, 0x29d9c998, 0xb0d09822, 0xc7d7a8b4, 0x59b33d17, 0x2eb40d81, 0xb7bd5c3b, 0xc0ba6cad, 0xedb88320, 0x9abfb3b6, 0x03b6e20c, 0x74b1d29a,
    0xead54739, 0x9dd277af, 0x04db2615, 0x73dc1683, 0xe3630b12, 0x94643b84, 0x0d6d6a3e, 0x7a6a5aa8, 0xe40ecf0b, 0x9309ff9d, 0x0a00ae27, 0x7d079eb1,
    0xf00f9344, 0x8708a3d2, 0x1e01f268, 0x6906c2fe, 0xf762575d, 0x806567cb, 0x196c3671, 0x6e6b06e7, 0xfed41b76, 0x89d32be0, 0x10da7a5a, 0x67dd4acc,
    0xf9b9df6f, 0x8ebeeff9, 0x17b7be43, 0x60b08ed5, 0xd6d6a3e8, 0xa1d1937e, 0x38d8c2c4, 0x4fdff252, 0xd1bb67f1, 0xa6bc5767, 0x3fb506dd, 0x48b2364b,
    0xd80d2bda, 0xaf0a1b4c, 0x36034af6, 0x41047a60, 0xdf60efc3, 0xa867df55, 0x316e8eef, 0x4669be79, 0xcb61b38c, 0xbc66831a, 0x256fd2a0, 0x5268e236,
    0xcc0c7795, 0xbb0b4703, 0x220216b9, 0x5505262f, 0xc5ba3bbe, 0xb2bd0b28, 0x2bb45a92, 0x5cb36a04, 0xc2d7ffa7, 0xb5d0cf31, 0x2cd99e8b, 0x5bdeae1d,
    0x9b64c2b0, 0xec63f226, 0x756aa39c, 0x026d930a, 0x9c0906a9, 0xeb0e363f, 0x72076785, 0x05005713, 0x95bf4a82, 0xe2b87a14, 0x7bb12bae, 0x0cb61b38,
    0x92d28e9b, 0xe5d5be0d, 0x7cdcefb7, 0x0bdbdf21, 0x86d3d2d4, 0xf1d4e242, 0x68ddb3f8, 0x1fda836e, 0x81be16cd, 0xf6b9265b, 0x6fb077e1, 0x18b74777,
    0x88085ae6, 0xff0f6a70, 0x66063bca, 0x11010b5c, 0x8f659eff, 0xf862ae69, 0x616bffd3, 0x166ccf45, 0xa00ae278, 0xd70dd2ee, 0x4e048354, 0x3903b3c2,
    0xa7672661, 0xd06016f7, 0x4969474d, 0x3e6e77db, 0xaed16a4a, 0xd9d65adc, 0x40df0b66, 0x37d83bf0, 0xa9bcae53, 0xdebb9ec5, 0x47b2cf7f, 0x30b5ffe9,
    0xbdbdf21c, 0xcabac28a, 0x53b39330, 0x24b4a3a6, 0xbad03605, 0xcdd70693, 0x54de5729, 0x23d967bf, 0xb3667a2e, 0xc4614ab8, 0x5d681b02, 0x2a6f2b94,
    0xb40bbe37, 0xc30c8ea1, 0x5a05df1b, 0x2d02ef8d};

/**
 * @brief 输出 memory 命令的用法帮助文本
 *
 * 逐行打印各子命令语法；`md5`/`sha256` 两行仅在对应哈希配置
 * （`CONFIG_CRYPTO_HASH_MD5`/`CONFIG_CRYPTO_HASH_SHA256`）开启时输出。
 *
 * @param[in] cdev 输出帮助文本的目标字符设备（终端）
 */
static void cmd_memory_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage: ");
    vmm_cdev_printf(cdev, "   memory help\n");
    vmm_cdev_printf(cdev, "   memory dump8    <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory dump16   <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory dump32   <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory iodump8  <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory iodump16 <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory iodump32 <phys_addr> <count> [<host_cpu>]\n");
    vmm_cdev_printf(cdev, "   memory crc32    <phys_addr> <count>\n");
#if CONFIG_CRYPTO_HASH_MD5
    vmm_cdev_printf(cdev, "   memory md5      <phys_addr> <count>\n");
#endif
#if CONFIG_CRYPTO_HASH_SHA256
    vmm_cdev_printf(cdev, "   memory sha256   <phys_addr> <count>\n");
#endif
    vmm_cdev_printf(
        cdev, "   memory modify8  <phys_addr> "
              "<val0> <val1> ...\n");
    vmm_cdev_printf(
        cdev, "   memory modify16 <phys_addr> "
              "<val0> <val1> ...\n");
    vmm_cdev_printf(
        cdev, "   memory modify32 <phys_addr> "
              "<val0> <val1> ...\n");
    vmm_cdev_printf(
        cdev, "   memory copy     <phys_addr> <src_phys_addr> "
              "<byte_count>\n");
}

/** @brief memory dump 异步请求描述结构 */
struct memory_dump_request {
    vmm_char_device_t *cdev;  /**< 输出 dump 结果的字符设备（终端） */
    physical_addr_t    addr;  /**< 起始主机物理地址（执行时按 `wsz` 向下对齐） */
    uint32_t           wsz;   /**< 单个数据单元的字节宽度（1、2 或 4） */
    uint32_t           wcnt;  /**< 待 dump 的数据单元个数 */
    bool               io;    /**< TRUE 表示按 IO 区域映射读取，FALSE 按普通内存映射 */
    bool               done;  /**< 目标 CPU 执行完毕后置 TRUE，供发起方轮询判定 */
};

/**
 * @brief 在目标主机 CPU 上执行一次分页内存 dump（IPI 回调）
 *
 * @details 先把 `addr` 按 `wsz` 向下对齐，打印区间头和当前 CPU 编号；随后
 *          逐单元读取：每次跨越页边界时先解除旧页映射再映射新页（单页
 *          `VMM_PAGE_SIZE`），按 `wsz` 取 1/2/4 字节分别以 `%02x`/`%04x`/
 *          `%08x` 格式打印；每 16 字节换行并打印当前地址前缀。结束（或出错
 *          跳转到 `done`）后解除最后的映射并将 `dreq->done` 置 TRUE。
 *
 * @param[in,out] arg0 指向 `struct memory_dump_request` 的指针（读取请求参数，
 *                     回写 `done` 标志）
 * @param[in] arg1 预留参数，当前未使用
 * @param[in] arg2 预留参数，当前未使用
 *
 * @note 缺陷：循环内跨页重新映射时，非 `io` 分支（else）也调用了
 *       `vmm_host_iomap()`，与首次映射对非 `io` 使用
 *       `vmm_host_memory_map(..., VMM_MEMORY_FLAGS_NORMAL)` 不一致，导致
 *       普通内存 dump 从第二页起改用 IO 属性映射。属代码现状，本批为纯注释
 *       批次，未修改该代码。
 */
static void memory_dump_func(void *arg0, void *arg1, void *arg2)
{
    struct memory_dump_request *dreq = arg0;
    virtual_addr_t              page_va, addr_offset;
    vmm_char_device_t          *cdev = dreq->cdev;
    physical_addr_t             addr = dreq->addr;
    physical_addr_t             page_pa;
    uint32_t                    wsz  = dreq->wsz;
    uint32_t                    wcnt = dreq->wcnt;
    bool                        io   = dreq->io;
    bool                        page_mapped;
    int                         rc;
    uint32_t                    w;

    addr = addr - (addr & (wsz - 1));
    vmm_cdev_printf(
        cdev,
        "Host physical memory "
        "0x%" PRIPADDR " - 0x%" PRIPADDR " seen by CPU%d:",
        addr, (addr + wsz * wcnt), vmm_smp_processor_id());
    w       = 0;
    page_pa = addr - (addr & VMM_PAGE_MASK);

    if (io) {
        page_va = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
    } else {
        page_va = vmm_host_memory_map(page_pa, VMM_PAGE_SIZE, VMM_MEMORY_FLAGS_NORMAL);
    }

    page_mapped = TRUE;

    while (w < wcnt) {
        if (page_pa != (addr - (addr & VMM_PAGE_MASK))) {
            if (page_mapped) {
                if (io) {
                    rc = vmm_host_iounmap(page_va);
                } else {
                    rc = vmm_host_memory_unmap(page_va);
                }

                page_mapped = FALSE;

                if (rc) {
                    vmm_cdev_printf(
                        cdev,
                        "Error: Failed to unmap memory "
                        "(error %d).\n",
                        rc);
                    goto done;
                }
            }

            page_pa = addr - (addr & VMM_PAGE_MASK);

            if (io) {
                page_va = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
            } else {
                page_va = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
            }

            page_mapped = TRUE;
        }

        if (!(w * wsz & 0x0000000F)) {
            vmm_cdev_printf(cdev, "\n%" PRIPADDR ":", addr);
        }

        addr_offset = (addr & VMM_PAGE_MASK);

        switch (wsz) {
            case 1:
                vmm_cdev_printf(cdev, " %02x", *((uint8_t *)(page_va + addr_offset)));
                break;

            case 2:
                vmm_cdev_printf(cdev, " %04x", *((uint16_t *)(page_va + addr_offset)));
                break;

            case 4:
                vmm_cdev_printf(cdev, " %08x", *((uint32_t *)(page_va + addr_offset)));
                break;

            default:
                break;
        };

        addr += wsz;

        w++;
    }

    vmm_cdev_printf(cdev, "\n");

done:

    if (page_mapped) {
        if (io) {
            rc = vmm_host_iounmap(page_va);
        } else {
            rc = vmm_host_memory_unmap(page_va);
        }

        page_mapped = FALSE;

        if (rc) {
            vmm_cdev_printf(
                cdev,
                "Error: Failed to unmap memory"
                " (error %d).\n",
                rc);
        }
    }

    dreq->done = TRUE;
}

/**
 * @brief 发起一次主机物理内存 dump 并等待其完成
 *
 * @details 若 `host_cpu` 非负且在线，则把 dump 投递到该 CPU；否则投递到
 *          当前 CPU。通过 `vmm_smp_ipi_async_call()` 异步调用
 *          `memory_dump_func()`（未开启 SMP 时该接口退化为同步调用），随后
 *          以 1000000000 纳秒（约 1 秒）为期限轮询 `dreq->done`，期间反复
 *          让出调度。完成后释放请求内存。
 *
 * @param[in] cdev     输出 dump 结果的字符设备（终端）
 * @param[in] addr     起始主机物理地址
 * @param[in] wsz      单个数据单元的字节宽度（1、2 或 4）
 * @param[in] wcnt     待 dump 的数据单元个数
 * @param[in] io       TRUE 表示按 IO 区域读取，FALSE 按普通内存读取
 * @param[in] host_cpu 目标主机 CPU 编号；负数或离线的编号被忽略并回退到当前 CPU
 *
 * @return 成功返回 VMM_OK；请求内存分配失败返回 VMM_ERR_NOMEM；
 *         超过 1 秒期限仍未完成返回 VMM_ERR_TIMEDOUT
 *
 * @note 缺陷：VMM_ERR_TIMEDOUT 路径直接返回而不释放 `dreq`（因目标 CPU 上的
 *       回调可能仍在使用该内存），此时请求内存永久泄漏。属代码现状，本批为
 *       纯注释批次，未修改该代码。
 */
static int cmd_memory_dump(vmm_char_device_t *cdev, physical_addr_t addr, uint32_t wsz, uint32_t wcnt, bool io, int host_cpu)
{
    struct memory_dump_request *dreq;
    const vmm_cpumask_t        *cmask;
    uint64_t                    tstamp;

    if (host_cpu >= 0 && vmm_cpu_online(host_cpu)) {
        cmask = vmm_cpumask_of(host_cpu);
    } else {
        cmask = vmm_cpumask_of(vmm_smp_processor_id());
    }

    dreq = vmm_zalloc(sizeof(*dreq));

    if (!dreq) {
        return VMM_ERR_NOMEM;
    }

    dreq->cdev = cdev;
    dreq->addr = addr;
    dreq->wsz  = wsz;
    dreq->wcnt = wcnt;
    dreq->io   = io;
    dreq->done = FALSE;

    vmm_smp_ipi_async_call(cmask, memory_dump_func, dreq, NULL, NULL);
    tstamp = vmm_timer_timestamp() + 1000000000ULL;

    while (!dreq->done) {
        if (tstamp < vmm_timer_timestamp()) {
            break;
        }

        vmm_scheduler_yield();
    }

    if (dreq->done) {
        vmm_free(dreq);
    } else {
        return VMM_ERR_TIMEDOUT;
    }

    return VMM_OK;
}

/**
 * @brief 计算一段主机物理内存的 CRC32 校验值并打印
 *
 * @details 从 `addr` 起逐字节读取 `wcnt` 个字节，用 `crc32_tab` 查表法
 *          （初值与结果均按位取反）累加 CRC；按页映射内存，跨页时先解除旧页
 *          映射再映射新页；打印区间头及最终 `%08x` 格式的校验值。整个函数
 *          始终以 `vmm_host_iomap()`（IO 属性）映射内存，不区分普通内存与
 *          IO 区域。
 *
 * @param[in] cdev 输出结果的字符设备（终端）
 * @param[in] addr 起始主机物理地址
 * @param[in] wcnt 参与计算的字节数
 *
 * @return 成功返回 VMM_OK；解除页映射失败时透传底层错误码
 */
static int cmd_memory_crc32(vmm_char_device_t *cdev, physical_addr_t addr, uint32_t wcnt)
{
    int             rc;
    uint32_t        w, crc = 0;
    bool            page_mapped;
    virtual_addr_t  page_va, addr_offset;
    physical_addr_t page_pa;

    vmm_cdev_printf(cdev, "CRC32 for 0x%" PRIPADDR " - 0x%" PRIPADDR ":\n", addr, (addr + wcnt));

    w           = 0;
    crc         = crc ^ ~0U;
    page_pa     = addr - (addr & VMM_PAGE_MASK);
    page_va     = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
    page_mapped = TRUE;

    while (w < wcnt) {
        if (page_pa != (addr - (addr & VMM_PAGE_MASK))) {
            if (page_mapped) {
                rc = vmm_host_iounmap(page_va);

                if (rc) {
                    vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
                    return rc;
                }

                page_mapped = FALSE;
            }

            page_pa     = addr - (addr & VMM_PAGE_MASK);
            page_va     = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
            page_mapped = TRUE;
        }

        addr_offset = (addr & VMM_PAGE_MASK);
        crc         = crc32_tab[(crc ^ *((uint8_t *)(page_va + addr_offset))) & 0xFF] ^ (crc >> 8);
        addr += 1;
        w++;
    }

    crc = crc ^ ~0U;
    vmm_cdev_printf(cdev, "%08x\n", crc);

    if (page_mapped) {
        rc = vmm_host_iounmap(page_va);

        if (rc) {
            vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
            return rc;
        }

        page_mapped = FALSE;
    }

    return VMM_OK;
}

#if CONFIG_CRYPTO_HASH_MD5
/**
 * @brief 计算一段主机物理内存的 MD5 摘要并打印（需 `CONFIG_CRYPTO_HASH_MD5`）
 *
 * @details 将 `addr` 向下对齐到页首后一次性映射 `wcnt` 字节（IO 属性），
 *          用 `md5_init`/`md5_update`/`md5_final` 计算 16 字节摘要并逐字节
 *          打印，最后解除映射。
 *
 * @param[in] cdev 输出结果的字符设备（终端）
 * @param[in] addr 起始主机物理地址
 * @param[in] wcnt 参与计算的字节数
 *
 * @return 成功返回 VMM_OK；解除映射失败时透传底层错误码；映射返回 0 时
 *         打印错误并返回 VMM_ERR_NOMEM
 *
 * @note 缺陷一：`md5_update()` 直接从映射起点（页对齐地址
 *       `addr & ~VMM_PAGE_MASK`）开始计算，未加页内偏移；当 `addr` 非页对齐
 *       时，实际被摘要的区间与打印的区间 `addr` 至 `addr + wcnt` 不一致。
 * @note 缺陷二：打印摘要使用 `%x` 而非 `%02x`，字节值小于 0x10 时高位零被
 *       省略，输出的摘要字符串长度不确定。
 *       均属代码现状，本批为纯注释批次，未修改该代码。
 */
static int cmd_memory_md5(vmm_char_device_t *cdev, physical_addr_t addr, uint32_t wcnt)
{
    int                rc, i;
    uint8_t            signature[16];
    struct md5_context md5c;
    virtual_addr_t     page_va;
    physical_addr_t    page_pa;

    vmm_cdev_printf(cdev, "MD5 digest for 0x%" PRIPADDR " - 0x%" PRIPADDR ":\n", addr, (addr + wcnt));

    page_pa = addr - (addr & VMM_PAGE_MASK);
    page_va = vmm_host_iomap(page_pa, wcnt);

    if (!page_va) {
        vmm_cdev_printf(cdev, "Error: Failed to map memory.\n");
        return VMM_ERR_NOMEM;
    }

    md5_init(&md5c);
    md5_update(&md5c, (uint8_t *)page_va, wcnt);
    md5_final(signature, &md5c);

    for (i = 0; i < 16; i++) {
        vmm_cdev_printf(cdev, "%x", signature[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    rc = vmm_host_iounmap(page_va);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
        return rc;
    }

    return VMM_OK;
}
#endif

#if CONFIG_CRYPTO_HASH_SHA256
/**
 * @brief 计算一段主机物理内存的 SHA-256 摘要并打印（需 `CONFIG_CRYPTO_HASH_SHA256`）
 *
 * @details 流程与 `cmd_memory_md5()` 相同：页对齐后一次性映射 `wcnt` 字节
 *          （IO 属性），经 `sha256_init`/`sha256_update`/`sha256_final` 得到
 *          `SHA256_DIGEST_LEN`（32）字节摘要并逐字节打印，最后解除映射。
 *
 * @param[in] cdev 输出结果的字符设备（终端）
 * @param[in] addr 起始主机物理地址
 * @param[in] wcnt 参与计算的字节数
 *
 * @return 成功返回 VMM_OK；解除映射失败时透传底层错误码；映射返回 0 时
 *         打印错误并返回 VMM_ERR_NOMEM
 *
 * @note 缺陷一：`sha256_update()` 直接从映射起点（页对齐地址）开始计算，
 *       未加页内偏移；当 `addr` 非页对齐时，实际被摘要的区间与打印的区间
 *       `addr` 至 `addr + wcnt` 不一致。
 * @note 缺陷二：打印摘要使用 `%x` 而非 `%02x`，输出的摘要字符串长度不确定。
 *       均属代码现状，本批为纯注释批次，未修改该代码。
 */
static int cmd_memory_sha256(vmm_char_device_t *cdev, physical_addr_t addr, uint32_t wcnt)
{
    int                   rc, i;
    sha256_digest_t       digest;
    struct sha256_context sha256c;
    virtual_addr_t        page_va;
    physical_addr_t       page_pa;

    vmm_cdev_printf(cdev, "SHA-256 digest for 0x%" PRIPADDR " - 0x%" PRIPADDR ":\n", addr, (addr + wcnt));

    page_pa = addr - (addr & VMM_PAGE_MASK);
    page_va = vmm_host_iomap(page_pa, wcnt);

    if (!page_va) {
        vmm_cdev_printf(cdev, "Error: Failed to map memory.\n");
        return VMM_ERR_NOMEM;
    }

    sha256_init(&sha256c);
    sha256_update(&sha256c, (uint8_t *)page_va, wcnt);
    sha256_final(digest, &sha256c);

    for (i = 0; i < SHA256_DIGEST_LEN; i++) {
        vmm_cdev_printf(cdev, "%x", digest[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    rc = vmm_host_iounmap(page_va);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
        return rc;
    }

    return VMM_OK;
}
#endif

/**
 * @brief 向主机物理内存连续写入若干数值（modify8/16/32 的实现）
 *
 * @details `addr` 先按 `wsz` 向下对齐；以 `vmm_host_iomap()`（IO 属性）按页
 *          映射内存，跨页时先解除旧页映射再映射新页。每个 `valv[w]` 字符串
 *          用 `strtoul(..., NULL, 0)` 解析（自动识别十进制/`0x` 前缀十六进制/
 *          八进制），再截断为 `wsz` 宽度写入对应地址；`wsz` 为 1/2/4 之外的
 *          值时静默跳过写入但仍推进地址。副作用：直接修改主机物理内存内容。
 *
 * @param[in] cdev  输出错误信息的字符设备（终端）
 * @param[in] addr  起始主机物理地址
 * @param[in] wsz   单个数据单元的字节宽度（1、2 或 4）
 * @param[in] valc  待写入的数值个数
 * @param[in] valv  数值字符串数组，共 `valc` 项
 *
 * @return 成功返回 VMM_OK；解除页映射失败时打印错误并透传底层错误码
 */
static int cmd_memory_modify(vmm_char_device_t *cdev, physical_addr_t addr, uint32_t wsz, int valc, char **valv)
{
    int             rc, w = 0;
    bool            page_mapped;
    virtual_addr_t  page_va, addr_offset;
    physical_addr_t page_pa;
    addr        = addr - (addr & (wsz - 1));
    page_pa     = addr - (addr & VMM_PAGE_MASK);
    page_va     = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
    page_mapped = TRUE;

    while (w < valc) {
        if (page_pa != (addr - (addr & VMM_PAGE_MASK))) {
            if (page_mapped) {
                rc = vmm_host_iounmap(page_va);

                if (rc) {
                    vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
                    return rc;
                }

                page_mapped = FALSE;
            }

            page_pa     = addr - (addr & VMM_PAGE_MASK);
            page_va     = vmm_host_iomap(page_pa, VMM_PAGE_SIZE);
            page_mapped = TRUE;
        }

        addr_offset = (addr & VMM_PAGE_MASK);

        switch (wsz) {
            case 1:
                *((uint8_t *)(page_va + addr_offset)) = (uint8_t)strtoul(valv[w], NULL, 0);
                break;

            case 2:
                *((uint16_t *)(page_va + addr_offset)) = (uint16_t)strtoul(valv[w], NULL, 0);
                break;

            case 4:
                *((uint32_t *)(page_va + addr_offset)) = (uint32_t)strtoul(valv[w], NULL, 0);
                break;

            default:
                break;
        };

        addr += wsz;

        w++;
    }

    if (page_mapped) {
        rc = vmm_host_iounmap(page_va);

        if (rc) {
            vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
            return rc;
        }

        page_mapped = FALSE;
    }

    return VMM_OK;
}

/**
 * @brief 在两段主机物理地址之间按页分块复制字节（copy 子命令的实现）
 *
 * @details 源、目的分别以 `vmm_host_iomap()`（IO 属性）各维持一页映射，
 *          地址跨页时先解除旧页映射再映射新页。每轮复制长度取页内剩余空间
 *          较小一侧（按页内偏移较大者计算）与剩余未复制字数的较小值，用
 *          `memcpy()` 拷贝；结束后打印实际复制的字节数（十进制与十六进制）。
 *          副作用：目的物理内存区域内容被覆盖。
 *
 * @param[in] cdev  输出结果的字符设备（终端）
 * @param[in] daddr 目的起始主机物理地址
 * @param[in] saddr 源起始主机物理地址
 * @param[in] bcnt  待复制的字节数
 *
 * @return 成功返回 VMM_OK；任一页解除映射失败时打印错误并透传底层错误码
 */
static int cmd_memory_copy(vmm_char_device_t *cdev, physical_addr_t daddr, physical_addr_t saddr, uint32_t bcnt)
{
    int             rc;
    uint32_t        b = 0, b2copy;
    bool            dpage_mapped, spage_mapped;
    virtual_addr_t  dva, dpage_va, sva, spage_va;
    physical_addr_t dpage_pa, spage_pa;
    dpage_pa     = daddr - (daddr & VMM_PAGE_MASK);
    dpage_va     = vmm_host_iomap(dpage_pa, VMM_PAGE_SIZE);
    dpage_mapped = TRUE;
    spage_pa     = saddr - (saddr & VMM_PAGE_MASK);
    spage_va     = vmm_host_iomap(spage_pa, VMM_PAGE_SIZE);
    spage_mapped = TRUE;

    while (b < bcnt) {
        if (dpage_pa != (daddr - (daddr & VMM_PAGE_MASK))) {
            if (dpage_mapped) {
                rc = vmm_host_iounmap(dpage_va);

                if (rc) {
                    vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
                    return rc;
                }

                dpage_mapped = FALSE;
            }

            dpage_pa     = daddr - (daddr & VMM_PAGE_MASK);
            dpage_va     = vmm_host_iomap(dpage_pa, VMM_PAGE_SIZE);
            dpage_mapped = TRUE;
        }

        dva = dpage_va + (virtual_addr_t)(daddr & VMM_PAGE_MASK);

        if (spage_pa != (saddr - (saddr & VMM_PAGE_MASK))) {
            if (spage_mapped) {
                rc = vmm_host_iounmap(spage_va);

                if (rc) {
                    vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
                    return rc;
                }

                spage_mapped = FALSE;
            }

            spage_pa     = saddr - (saddr & VMM_PAGE_MASK);
            spage_va     = vmm_host_iomap(spage_pa, VMM_PAGE_SIZE);
            spage_mapped = TRUE;
        }

        sva = spage_va + (virtual_addr_t)(saddr & VMM_PAGE_MASK);

        if ((daddr & VMM_PAGE_MASK) < (saddr & VMM_PAGE_MASK)) {
            b2copy = VMM_PAGE_SIZE - (uint32_t)(saddr & VMM_PAGE_MASK);
        } else {
            b2copy = VMM_PAGE_SIZE - (uint32_t)(daddr & VMM_PAGE_MASK);
        }

        b2copy = ((bcnt - b) < b2copy) ? (bcnt - b) : b2copy;
        memcpy((void *)dva, (void *)sva, b2copy);
        b += b2copy;
        daddr += b2copy;
        saddr += b2copy;
    }

    vmm_cdev_printf(cdev, "Copied %d (0x%x) bytes.\n", b, b);

    if (dpage_mapped) {
        rc = vmm_host_iounmap(dpage_va);

        if (rc) {
            vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
            return rc;
        }

        dpage_mapped = FALSE;
    }

    if (spage_mapped) {
        rc = vmm_host_iounmap(spage_va);

        if (rc) {
            vmm_cdev_printf(cdev, "Error: Failed to unmap memory.\n");
            return rc;
        }

        spage_mapped = FALSE;
    }

    return VMM_OK;
}

/**
 * @brief `memory` 命令的主入口：解析并分发各子命令
 *
 * @details 语法：`memory help`；`memory [io]dump8|16|32 <phys_addr> <count> [<host_cpu>]`；
 *          `memory crc32 <phys_addr> <count>`；`memory md5|sha256 <phys_addr> <count>`
 *          （按配置启用）；`memory modify8|16|32 <phys_addr> <val0> <val1> ...`；
 *          `memory copy <phys_addr> <src_phys_addr> <byte_count>`。
 *          除 `help` 要求 `argc` 恰为 2 外，其余子命令要求 `argc >= 4`
 *          （`copy` 要求 `argc > 4`）。地址与计数一律用 `strtoull(..., NULL, 0)`
 *          按自动进制解析，但计数存入 `uint32_t` 变量，超过 32 位会被截断；
 *          `<host_cpu>` 用 `atoi()` 解析，缺省为 -1。副作用由被调函数完成
 *          （读取/写入物理内存、打印结果）。
 *
 * @param[in] cdev 输出结果或用法文本的字符设备（终端）
 * @param[in] argc 参数个数（含命令名）
 * @param[in] argv 参数数组，`argv[1]` 为子命令，`argv[2]` 为物理地址
 *
 * @return 成功或透传子命令处理函数的返回值；参数不足、未知子命令或
 *         `copy` 缺少参数时打印用法并返回 VMM_ERR_FAIL
 */
static int cmd_memory_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    uint32_t        tmp;
    int             host_cpu;
    physical_addr_t addr, src_addr;

    if (argc < 2) {
        cmd_memory_usage(cdev);
        return VMM_ERR_FAIL;
    } else {
        if (argc == 2) {
            if (strcmp(argv[1], "help") == 0) {
                cmd_memory_usage(cdev);
                return VMM_OK;
            } else {
                cmd_memory_usage(cdev);
                return VMM_ERR_FAIL;
            }
        } else if (argc < 4) {
            cmd_memory_usage(cdev);
            return VMM_ERR_FAIL;
        }
    }

    addr = (physical_addr_t)strtoull(argv[2], NULL, 0);

    if (strcmp(argv[1], "dump8") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 1, (uint32_t)tmp, FALSE, host_cpu);
    } else if (strcmp(argv[1], "dump16") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 2, (uint32_t)tmp, FALSE, host_cpu);
    } else if (strcmp(argv[1], "dump32") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 4, (uint32_t)tmp, FALSE, host_cpu);
    } else if (strcmp(argv[1], "iodump8") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 1, (uint32_t)tmp, TRUE, host_cpu);
    } else if (strcmp(argv[1], "iodump16") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 2, (uint32_t)tmp, TRUE, host_cpu);
    } else if (strcmp(argv[1], "iodump32") == 0) {
        tmp      = strtoull(argv[3], NULL, 0);
        host_cpu = (4 < argc) ? atoi(argv[4]) : -1;
        return cmd_memory_dump(cdev, addr, 4, (uint32_t)tmp, TRUE, host_cpu);
    } else if (strcmp(argv[1], "crc32") == 0) {
        tmp = strtoull(argv[3], NULL, 0);
        return cmd_memory_crc32(cdev, addr, (uint32_t)tmp);
#if CONFIG_CRYPTO_HASH_MD5
    } else if (strcmp(argv[1], "md5") == 0) {
        tmp = strtoull(argv[3], NULL, 0);
        return cmd_memory_md5(cdev, addr, (uint32_t)tmp);
#endif
#if CONFIG_CRYPTO_HASH_SHA256
    } else if (strcmp(argv[1], "sha256") == 0) {
        tmp = strtoull(argv[3], NULL, 0);
        return cmd_memory_sha256(cdev, addr, (uint32_t)tmp);
#endif
    } else if (strcmp(argv[1], "modify8") == 0) {
        return cmd_memory_modify(cdev, addr, 1, argc - 3, &argv[3]);
    } else if (strcmp(argv[1], "modify16") == 0) {
        return cmd_memory_modify(cdev, addr, 2, argc - 3, &argv[3]);
    } else if (strcmp(argv[1], "modify32") == 0) {
        return cmd_memory_modify(cdev, addr, 4, argc - 3, &argv[3]);
    } else if (strcmp(argv[1], "copy") == 0 && argc > 4) {
        src_addr = (physical_addr_t)strtoull(argv[3], NULL, 0);
        tmp      = strtoul(argv[4], NULL, 0);
        return cmd_memory_copy(cdev, addr, src_addr, tmp);
    }

    cmd_memory_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `memory` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_memory = {
    .name  = "memory",               /**< 命令名 */
    .desc  = "memory manipulation commands", /**< 命令简介 */
    .usage = cmd_memory_usage,        /**< 用法输出回调 */
    .exec  = cmd_memory_exec,         /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：注册 `memory` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的结果，成功返回 VMM_OK
 */
static int __init cmd_memory_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_memory);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_memory_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_memory);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
