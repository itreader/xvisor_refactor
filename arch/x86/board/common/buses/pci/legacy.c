/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file legacy.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * All the work under arch/x86/board/common/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * legacy.c - traditional, old school PCI bus probing
 */
#include <asm/pci_x86.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/pci.h>

extern struct pci_bus *pcibios_scan_root(int);

/**
 * @brief 传统探测方式下补扫对等主桥所在的总线
 *
 * @details 当 PCI BIOS 上报的末总线号 pcibios_last_bus 落在 1-0xff 时，对
 *          0 到该编号的每条总线调用 pcibios_scan_specific_bus()，以发现
 *          路由表未覆盖的对等主桥；总线号非法时直接返回。
 */
static void pcibios_fixup_peer_bridges(void)
{
    int n;

    if (pcibios_last_bus <= 0 || pcibios_last_bus > 0xff) {
        return;
    }

    DBG("PCI: Peer bridge fixup\n");

    for (n = 0; n <= pcibios_last_bus; n++) {
        pcibios_scan_specific_bus(n);
    }
}

/**
 * @brief 传统方式探测 PCI 硬件
 *
 * @details 在缺少 PCI BIOS 或平台不支持 PCI 时打印提示并直接返回；
 *          否则扫描根总线 0、初始化资源并挂载总线上的设备。
 *
 * @return 恒返回 0，表示不向上层报告错误
 */
int __init pci_legacy_init(void)
{
    struct pci_bus *root_bus;

    if (!raw_pci_ops) {
        printk("PCI: System does not support PCI\n");
        return 0;
    }

    printk("PCI: Probing PCI hardware\n");
    root_bus = pcibios_scan_root(0);

    /* init the resources */
    pcibios_init();

    pci_bus_add_devices(root_bus);

    return 0;
}

/**
 * @brief 扫描指定编号的 PCI 总线以发现对等主机桥下的设备
 *
 * @details 若该总线已被扫描过则直接返回；否则遍历该总线上的设备
 *          功能号，读取厂商 ID，一旦发现有效设备即调用 pcibios_scan_root
 *          完成总线扫描并返回。
 *
 * @param busn 待扫描的 PCI 总线编号
 */
void pcibios_scan_specific_bus(int busn)
{
    int      devfn;
    uint32_t l;

    if (pci_find_bus(0, busn)) {
        return;
    }

    for (devfn = 0; devfn < 256; devfn += 8) {
        if (!raw_pci_read(0, busn, devfn, PCI_VENDOR_ID, 2, &l) && l != 0x0000 && l != 0xffff) {
            DBG("Found device at %02x:%02x [%04x]\n", busn, devfn, l);
            printk(KERN_INFO "PCI: Discovered peer bus %02x\n", busn);
            pcibios_scan_root(busn);
            return;
        }
    }
}

EXPORT_SYMBOL_GPL(pcibios_scan_specific_bus);

/**
 * @brief 子系统初始化入口：探测传统 PCI 并修正对等主机桥
 *
 * @details 先调用 pci_legacy_init 完成根总线探测，再通过
 *          pcibios_fixup_peer_bridges 扫描其余对等总线。
 *          被注释掉的 x86_init.pci 回调为 Linux 原始实现，此处未启用。
 *
 * @return 恒返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int __init pci_subsys_init(void)
{
#if 0

    /*
     * The init function returns an non zero value when
     * pci_legacy_init should be invoked.
     */
    if (x86_init.pci.init())
#endif
    pci_legacy_init();

    pcibios_fixup_peer_bridges();
#if 0
    x86_init.pci.init_irq();
#endif

    return 0;
}
#if 0
subsys_initcall(pci_subsys_init);
#endif
