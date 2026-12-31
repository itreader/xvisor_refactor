/**
 * @file linux/io.h
 * @brief 设备树/驱动侧使用的 IO 映射与物理-虚拟地址转换封装
 *
 * 在 `asm/io.h` 之上补齐 Linux 驱动惯用名：`ioremap` 直接别名到
 * `vmm_host_iomap`，`virt_to_phys` 以语句表达式封装宿主查询宏，
 * `phys_to_virt()` 提供带失败判断的反向转换。
 */

#ifndef _LINUX_IO_H_
#define _LINUX_IO_H_

#include <asm/io.h>

#define __devinit

#define ioremap         (void __iomem *)vmm_host_iomap
#define ioremap_nocache (void __iomem *)vmm_host_iomap

#define virt_to_phys(virt)                                                                                                                           \
    ({                                                                                                                                               \
        physical_addr_t __pa = 0;                                                                                                                    \
        do {                                                                                                                                         \
            vmm_host_virtualAddr_to_physicalAddr(virt, &__pa);                                                                                       \
        } while (0);                                                                                                                                 \
        (void *)(__pa);                                                                                                                              \
    })

/**
 * @brief 把宿主物理地址转换成本地虚拟地址
 *
 * 通过 `vmm_host_physicalAddr_to_virtualAddr()` 查询宿主地址空间；
 * 与 `virt_to_phys()` 宏不同，本函数会检查转换结果。
 *
 * @param[in] pa 宿主物理地址
 * @return 转换成功返回对应虚拟地址指针，失败返回 NULL
 */
static inline void */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
phys_to_virt(physical_addr_t pa)
{
    int            rc = VMM_OK;
    virtual_addr_t va = 0;

    if ((rc = vmm_host_physicalAddr_to_virtualAddr(pa, &va))) {
        return NULL;
    }

    return (void *)va;
}

#endif /* _LINUX_IO_H_ */
