/**
 * Exceptions for specific devices. Usually work-arounds for fatal design flaws.
 *
 * @file fixup.c
 * @brief 常见 PCI 设备缺陷（quirk）修正集合
 *
 * @details 汇集针对特定厂商/芯片组的 PCI 配置空间修正：i450NX 与 i450GX
 *          多桥次级总线扫描、UMC IDE 延迟、NCR53c810 潜后期、Intel PIIX4
 *          ACPI 挂死、VIA 北桥内存写队列定时器、Intel 82801 透明桥识别、
 *          nForce2 C1 Halt 断连、Intel MCH 根端口禁用 ASPM、启动显卡 ROM
 *          阴影标记、MSI K8T Neo2-FIR 板载声卡、东芝 TSB43AB22/A OHCI-1394、
 *          Cyrix 5530 早期内存写入、Siemens 中断控制器、AMD SB600 HPET BAR
 *          以及 Twinhead 保留区等。
 *
 *          每个修正函数通过 DECLARE_PCI_FIXUP_HEADER / RESUME / FINAL /
 *          EARLY 等宏登记到 PCI 修正表段，由 PCI 核心在枚举、恢复、探测等
 *          阶段按厂商 ID、设备 ID 或设备类别自动调用。
 *
 * 本文件为 Linux 内核 PCI 框架（arch/x86/pci/fixup.c）的派生作品。
 */

#include <asm/hpet.h>
#include <asm/pci_x86.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/pci.h>
#include <linux/vgaarb.h>

/**
 * @brief i450NX 修正（fixup）：查找并扫描所有 PXB 上的次级总线
 * @param d 指向 i450NX 宿主桥设备的指针
 */
static void pci_fixup_i450nx(struct pci_dev *d)
{
    /*
     * i450NX -- Find and scan all secondary buses on all PXB's.
     */
    int     pxb, reg;
    uint8_t busno, suba, subb;

    dev_warn(&d->dev, "Searching for i450NX host bridges\n");
    reg = 0xd0;

    for (pxb = 0; pxb < 2; pxb++) {
        pci_read_config_byte(d, reg++, &busno);
        pci_read_config_byte(d, reg++, &suba);
        pci_read_config_byte(d, reg++, &subb);
        dev_dbg(&d->dev, "i450NX PXB %d: %02x/%02x/%02x\n", pxb, busno, suba, subb);

        if (busno) {
            pcibios_scan_root(busno); /* Bus A */
        }

        if (suba < subb) {
            pcibios_scan_root(suba + 1); /* Bus B */
        }
    }

    pcibios_last_bus = -1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82451NX, pci_fixup_i450nx);

/**
 * @brief i450GX/i450KX 修正（fixup）：查找并扫描次级总线
 * @param d 指向 i450GX 宿主桥设备的指针
 */
static void pci_fixup_i450gx(struct pci_dev *d)
{
    /*
     * i450GX and i450KX -- Find and scan all secondary buses.
     * (called separately for each PCI bridge found)
     */
    uint8_t busno;
    pci_read_config_byte(d, 0x4a, &busno);
    dev_info(&d->dev, "i440KX/GX host bridge; secondary bus %02x\n", busno);
    pcibios_scan_root(busno);
    pcibios_last_bus = -1;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82454GX, pci_fixup_i450gx);

/**
 * @brief UM8886BF IDE 控制器修正（fixup）：修正错误的区域类型标志位
 * @param d 指向 UM8886BF IDE 设备的指针
 */
static void pci_fixup_umc_ide(struct pci_dev *d)
{
    /*
     * UM8886BF IDE controller sets region type bits incorrectly,
     * therefore they look like memory despite of them being I/O.
     */
    int i;

    dev_warn(&d->dev, "Fixing base address flags\n");

    for (i = 0; i < 4; i++) {
        d->resource[i].flags |= PCI_BASE_ADDRESS_SPACE_IO;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_UMC, PCI_DEVICE_ID_UMC_UM8886BF, pci_fixup_umc_ide);

/**
 * @brief NCR 53C810 修正（fixup）：将类代码修正为 SCSI 存储设备
 * @param d 指向 NCR 53C810 设备的指针
 */
static void pci_fixup_ncr53c810(struct pci_dev *d)
{
    /*
     * NCR 53C810 returns class code 0 (at least on some systems).
     * Fix class to be PCI_CLASS_STORAGE_SCSI
     */
    if (!d->class) {
        dev_warn(&d->dev, "Fixing NCR 53C810 class code\n");
        d->class = PCI_CLASS_STORAGE_SCSI << 8;
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_NCR, PCI_DEVICE_ID_NCR_53C810, pci_fixup_ncr53c810);

/**
 * @brief SiS 5597/5598 修正（fixup）：将最大延迟计时器限制为 32 以避免死锁
 * @param d 指向 SiS 芯片组设备的指针
 */
static void pci_fixup_latency(struct pci_dev *d)
{
    /*
     *  SiS 5597 and 5598 chipsets require latency timer set to
     *  at most 32 to avoid lockups.
     */
    dev_dbg(&d->dev, "Setting max latency to 32\n");
    pcibios_max_latency = 32;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_5597, pci_fixup_latency);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SI, PCI_DEVICE_ID_SI_5598, pci_fixup_latency);

/**
 * @brief PIIX4 ACPI 设备修正（fixup）：设置硬接线的 IRQ9
 * @param d 指向 PIIX4 ACPI 设备的指针
 */
static void pci_fixup_piix4_acpi(struct pci_dev *d)
{
    /*
     * PIIX4 ACPI device: hardwired IRQ9
     */
    d->irq = 9;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_82371AB_3, pci_fixup_piix4_acpi);

/*
 * Addresses issues with problems in the memory write queue timer in
 * certain VIA Northbridges.  This bugfix is per VIA's specifications,
 * except for the KL133/KM133: clearing bit 5 on those Northbridges seems
 * to trigger a bug in its integrated ProSavage video card, which
 * causes screen corruption.  We only clear bits 6 and 7 for that chipset,
 * until VIA can provide us with definitive information on why screen
 * corruption occurs, and what exactly those bits do.
 *
 * VIA 8363,8622,8361 Northbridges:
 *  - bits  5, 6, 7 at offset 0x55 need to be turned off
 * VIA 8367 (KT266x) Northbridges:
 *  - bits  5, 6, 7 at offset 0x95 need to be turned off
 * VIA 8363 rev 0x81/0x84 (KL133/KM133) Northbridges:
 *  - bits     6, 7 at offset 0x55 need to be turned off
 */

/** @brief VIA 8363 北桥 KL133 版本的修订号，仅需关闭 bit 6、7 */
#define VIA_8363_KL133_REVISION_ID 0x81
/** @brief VIA 8363 北桥 KM133 版本的修订号，仅需关闭 bit 6、7 */
#define VIA_8363_KM133_REVISION_ID 0x84

/**
 * @brief VIA 北桥内存写队列定时器缺陷（quirk）修正（fixup）
 * @param d 指向 VIA 北桥设备的指针
 */
static void pci_fixup_via_northbridge_bug(struct pci_dev *d)
{
    uint8_t v;
    int     where = 0x55;
    int     mask  = 0x1f; /* clear bits 5, 6, 7 by default */

    if (d->device == PCI_DEVICE_ID_VIA_8367_0) {
        /* fix pci bus latency issues resulted by NB bios error
           it appears on bug free^Wreduced kt266x's bios forces
           NB latency to zero */
        pci_write_config_byte(d, PCI_LATENCY_TIMER, 0);

        where = 0x95; /* the memory write queue timer register is
                different for the KT266x's: 0x95 not 0x55 */
    } else if (d->device == PCI_DEVICE_ID_VIA_8363_0 && (d->revision == VIA_8363_KL133_REVISION_ID || d->revision == VIA_8363_KM133_REVISION_ID)) {
        mask = 0x3f;  /* clear only bits 6 and 7; clearing bit 5
                 causes screen corruption on the KL133/KM133 */
    }

    pci_read_config_byte(d, where, &v);

    if (v & ~mask) {
        dev_warn(
            &d->dev, "Disabling VIA memory write queue (PCI ID %04x, rev %02x): [%02x] %02x & %02x -> %02x\n", d->device, d->revision, where, v, mask,
            v & mask);
        v &= mask;
        pci_write_config_byte(d, where, v);
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8363_0, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8622, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8361, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8367_0, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8363_0, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8622, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8361, pci_fixup_via_northbridge_bug);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8367_0, pci_fixup_via_northbridge_bug);

/*
 * For some reasons Intel decided that certain parts of their
 * 815, 845 and some other chipsets must look like PCI-to-PCI bridges
 * while they are obviously not. The 82801 family (AA, AB, BAM/CAM,
 * BA/CA/DB and E) PCI bridges are actually HUB-to-PCI ones, according
 * to Intel terminology. These devices do forward all addresses from
 * system to PCI bus no matter what are their window settings, so they are
 * "transparent" (or subtractive decoding) from programmers point of view.
 */
/**
 * @brief 将 Intel 82801 系列 HUB-to-PCI 桥标记为透明（减法式解码）桥
 * @param dev 指向 PCI 桥设备的指针
 */
static void pci_fixup_transparent_bridge(struct pci_dev *dev)
{
    if ((dev->device & 0xff00) == 0x2400) {
        dev->transparent = 1;
    }
}

DECLARE_PCI_FIXUP_CLASS_HEADER(PCI_VENDOR_ID_INTEL, PCI_ANY_ID, PCI_CLASS_BRIDGE_PCI, 8, pci_fixup_transparent_bridge);

/*
 * Fixup for C1 Halt Disconnect problem on nForce2 systems.
 *
 * From information provided by "Allen Martin" <AMartin@nvidia.com>:
 *
 * A hang is caused when the CPU generates a very fast CONNECT/HALT cycle
 * sequence.  Workaround is to set the SYSTEM_IDLE_TIMEOUT to 80 ns.
 * This allows the state-machine and timer to return to a proper state within
 * 80 ns of the CONNECT and probe appearing together.  Since the CPU will not
 * issue another HALT within 80 ns of the initial HALT, the failure condition
 * is avoided.
 */
/**
 * @brief nForce2 C1 Halt 断连问题修正（fixup）：将 SYSTEM_IDLE_TIMEOUT 设为 80ns
 * @param dev 指向 nForce2 北桥设备的指针
 */
static void pci_fixup_nforce2(struct pci_dev *dev)
{
    uint32_t val;

    /*
     * Chip  Old value   New value
     * C17   0x1F0FFF01  0x1F01FF01
     * C18D  0x9F0FFF01  0x9F01FF01
     *
     * Northbridge chip version may be determined by
     * reading the PCI revision ID (0xC1 or greater is C18D).
     */
    pci_read_config_dword(dev, 0x6c, &val);

    /*
     * Apply fixup if needed, but don't touch disconnect state
     */
    if ((val & 0x00FF0000) != 0x00010000) {
        dev_warn(&dev->dev, "nForce2 C1 Halt Disconnect fixup\n");
        pci_write_config_dword(dev, 0x6c, (val & 0xFF00FFFF) | 0x00010000);
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_NFORCE2, pci_fixup_nforce2);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_NVIDIA, PCI_DEVICE_ID_NVIDIA_NFORCE2, pci_fixup_nforce2);

/* Max PCI Express root ports */
/** @brief Intel MCH 支持的 PCI Express 根端口最大数量 */
#define MAX_PCIEROOT 6
/** @brief 各根端口下每个设备的 ASPM 控制寄存器偏移缓存（按 GET_INDEX 索引） */
static int quirk_aspm_offset[MAX_PCIEROOT << 3];

/** @brief 由根端口设备 ID 与设备功能号换算 quirk_aspm_offset 数组下标 */
#define GET_INDEX(a, b) ((((a) - PCI_DEVICE_ID_INTEL_MCH_PA) << 3) + ((b) & 7))

/**
 * @brief quirk 用配置空间读取：直接转发到原始 PCI 配置读取
 * @param bus 目标 PCI 总线
 * @param devfn 设备/功能号
 * @param where 配置寄存器偏移
 * @param size 访问字节数
 * @param value 读出的配置值输出指针
 * @return 返回 raw_pci_read 的执行结果（PCIBIOS 状态码）
 */
static int quirk_pcie_aspm_read(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t *value)
{
    return raw_pci_read(pci_domain_nr(bus), bus->number, devfn, where, size, value);
}

/*
 * Replace the original pci bus ops for write with a new one that will filter
 * the request to insure ASPM cannot be enabled.
 */
/**
 * @brief quirk 用配置空间写入：过滤 ASPM 控制位后再写入，确保 ASPM 无法开启
 * @param bus 目标 PCI 总线
 * @param devfn 设备/功能号
 * @param where 配置寄存器偏移
 * @param size 访问字节数
 * @param value 待写入的配置值
 * @return 返回 raw_pci_write 的执行结果（PCIBIOS 状态码）
 */
static int quirk_pcie_aspm_write(struct pci_bus *bus, uint32_t devfn, int where, int size, uint32_t value)
{
    uint8_t offset;

    offset = quirk_aspm_offset[GET_INDEX(bus->self->device, devfn)];

    if ((offset) && (where == offset)) {
        value = value & ~PCI_EXP_LNKCTL_ASPMC;
    }

    return raw_pci_write(pci_domain_nr(bus), bus->number, devfn, where, size, value);
}

/**
 * @brief 屏蔽 ASPM 控制位写入的配置空间访问操作集
 *
 * @details 替换根端口下游总线的 pci_ops，读路径原样转发，写路径在目标偏移
 *          与该设备缓存的 ASPM 链路控制寄存器偏移一致时清除 PCI_EXP_LNKCTL_ASPMC
 *          位，使 BIOS/驱动无法通过配置空间重新开启 ASPM。
 */
static struct pci_ops quirk_pcie_aspm_ops = {
    .read  = quirk_pcie_aspm_read,
    .write = quirk_pcie_aspm_write,
};

/*
 * Prevents PCI Express ASPM (Active State Power Management) being enabled.
 *
 * Save the register offset, where the ASPM control bits are located,
 * for each PCI Express device that is in the device list of
 * the root port in an array for fast indexing. Replace the bus ops
 * with the modified one.
 */
/**
 * @brief 禁用 PCI Express ASPM 的根端口缺陷（quirk）修正（fixup）
 * @param pdev 指向 Intel MCH 根端口设备的指针
 */
static void pcie_rootport_aspm_quirk(struct pci_dev *pdev)
{
    int             i;
    struct pci_bus *pbus;
    struct pci_dev *dev;

    if ((pbus = pdev->subordinate) == NULL) {
        return;
    }

    /*
     * Check if the DID of pdev matches one of the six root ports. This
     * check is needed in the case this function is called directly by the
     * hot-plug driver.
     */
    if ((pdev->device < PCI_DEVICE_ID_INTEL_MCH_PA) || (pdev->device > PCI_DEVICE_ID_INTEL_MCH_PC1)) {
        return;
    }

    if (list_empty(&pbus->devices)) {
        /*
         * If no device is attached to the root port at power-up or
         * after hot-remove, the pbus->devices is empty and this code
         * will set the offsets to zero and the bus ops to parent's bus
         * ops, which is unmodified.
         */
        for (i = GET_INDEX(pdev->device, 0); i <= GET_INDEX(pdev->device, 7); ++i) {
            quirk_aspm_offset[i] = 0;
        }

        pci_bus_set_ops(pbus, pbus->parent->ops);
    } else {
        /*
         * If devices are attached to the root port at power-up or
         * after hot-add, the code loops through the device list of
         * each root port to save the register offsets and replace the
         * bus ops.
         */
        list_for_each_entry(dev, &pbus->devices, bus_list)
            /* There are 0 to 8 devices attached to this bus */
            quirk_aspm_offset[GET_INDEX(pdev->device, dev->devfn)] = dev->pcie_cap + PCI_EXP_LNKCTL;

        pci_bus_set_ops(pbus, &quirk_pcie_aspm_ops);
        dev_info(&pbus->dev, "writes to ASPM control bits will be ignored\n");
    }
}

DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PA, pcie_rootport_aspm_quirk);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PA1, pcie_rootport_aspm_quirk);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PB, pcie_rootport_aspm_quirk);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PB1, pcie_rootport_aspm_quirk);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PC, pcie_rootport_aspm_quirk);
DECLARE_PCI_FIXUP_FINAL(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_INTEL_MCH_PC1, pcie_rootport_aspm_quirk);

/*
 * Fixup to mark boot BIOS video selected by BIOS before it changes
 *
 * From information provided by "Jon Smirl" <jonsmirl@gmail.com>
 *
 * The standard boot ROM sequence for an x86 machine uses the BIOS
 * to select an initial video card for boot display. This boot video
 * card will have it's BIOS copied to C0000 in system RAM.
 * IORESOURCE_ROM_SHADOW is used to associate the boot video
 * card with this copy. On laptops this copy has to be used since
 * the main ROM may be compressed or combined with another image.
 * See pci_map_rom() for use of this flag. Before marking the device
 * with IORESOURCE_ROM_SHADOW check if a vga_default_device is already set
 * by either arch cde or vga-arbitration, if so only apply the fixup to this
 * already determined primary video card.
 */

/**
 * @brief 标记 BIOS 选定的启动显卡设备并为其 ROM 资源设置阴影（shadow）标志
 * @param pdev 指向 VGA 显示设备的指针
 */
static void pci_fixup_video(struct pci_dev *pdev)
{
    struct pci_dev *bridge;
    struct pci_bus *bus;
    uint16_t        config;

    /* Is VGA routed to us? */
    bus = pdev->bus;

    while (bus) {
        bridge = bus->self;

        /*
         * From information provided by
         * "David Miller" <davem@davemloft.net>
         * The bridge control register is valid for PCI header
         * type BRIDGE, or CARDBUS. Host to PCI controllers use
         * PCI header type NORMAL.
         */
        if (bridge && (pci_is_bridge(bridge))) {
            pci_read_config_word(bridge, PCI_BRIDGE_CONTROL, &config);

            if (!(config & PCI_BRIDGE_CTL_VGA)) {
                return;
            }
        }

        bus = bus->parent;
    }

    if (!vga_default_device() || pdev == vga_default_device()) {
        pci_read_config_word(pdev, PCI_COMMAND, &config);

        if (config & (PCI_COMMAND_IO | PCI_COMMAND_MEMORY)) {
            pdev->resource[PCI_ROM_RESOURCE].flags |= IORESOURCE_ROM_SHADOW;
            dev_printk(KERN_DEBUG, &pdev->dev, "Video device with shadowed ROM\n");
        }
    }
}

DECLARE_PCI_FIXUP_CLASS_FINAL(PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_DISPLAY_VGA, 8, pci_fixup_video);

/** @brief MSI K8T Neo2-FIR 主板的 DMI 匹配表，用于判定修正是否生效 */
static const struct dmi_system_id msi_k8t_dmi_table[] = {
    {
     .ident = "MSI-K8T-Neo2Fir",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "MSI"),
                DMI_MATCH(DMI_PRODUCT_NAME, "MS-6702E"),
            }, },
    {                        }
};

/*
 * The AMD-Athlon64 board MSI "K8T Neo2-FIR" disables the onboard sound
 * card if a PCI-soundcard is added.
 *
 * The BIOS only gives options "DISABLED" and "AUTO". This code sets
 * the corresponding register-value to enable the soundcard.
 *
 * The soundcard is only enabled, if the mainborad is identified
 * via DMI-tables and the soundcard is detected to be off.
 */
/**
 * @brief MSI K8T Neo2-FIR 主板修正（fixup）：强制启用板载声卡
 * @param dev 指向 VIA 8237 南桥设备的指针
 */
static void pci_fixup_msi_k8t_onboard_sound(struct pci_dev *dev)
{
    unsigned char val;

    if (!dmi_check_system(msi_k8t_dmi_table)) {
        return; /* only applies to MSI K8T Neo2-FIR */
    }

    pci_read_config_byte(dev, 0x50, &val);

    if (val & 0x40) {
        pci_write_config_byte(dev, 0x50, val & (~0x40));

        /* verify the change for status output */
        pci_read_config_byte(dev, 0x50, &val);

        if (val & 0x40) {
            dev_info(
                &dev->dev, "Detected MSI K8T Neo2-FIR; "
                           "can't enable onboard soundcard!\n");
        } else {
            dev_info(
                &dev->dev, "Detected MSI K8T Neo2-FIR; "
                           "enabled onboard soundcard\n");
        }
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, pci_fixup_msi_k8t_onboard_sound);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_VIA, PCI_DEVICE_ID_VIA_8237, pci_fixup_msi_k8t_onboard_sound);

/*
 * Some Toshiba laptops need extra code to enable their TI TSB43AB22/A.
 *
 * We pretend to bring them out of full D3 state, and restore the proper
 * IRQ, PCI cache line size, and BARs, otherwise the device won't function
 * properly.  In some cases, the device will generate an interrupt on
 * the wrong IRQ line, causing any devices sharing the line it's
 * *supposed* to use to be disabled by the kernel's IRQ debug code.
 */
/** @brief 前置修正中保存的 TSB43AB22/A 缓存行长度寄存器原值，供后置修正恢复 */
static uint16_t toshiba_line_size;

/** @brief 需要启用 OHCI-1394 修正的东芝笔记本 DMI 匹配表（PS5、PSM4、A40 系列） */
static const struct dmi_system_id toshiba_ohci1394_dmi_table[] = {
    {
     .ident = "Toshiba PS5 based laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_VERSION, "PS5"),
            }, },
    {
     .ident = "Toshiba PSM4 based laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_VERSION, "PSM4"),
            }, },
    {
     .ident = "Toshiba A40 based laptop",
     .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_VERSION, "PSA40U"),
            }, },
    {                                  }
};

/**
 * @brief 东芝笔记本 OHCI1394 前置修正（fixup）：记录设备状态与缓存行大小
 * @param dev 指向 TI TSB43AB22/A 设备的指针
 */
static void pci_pre_fixup_toshiba_ohci1394(struct pci_dev *dev)
{
    if (!dmi_check_system(toshiba_ohci1394_dmi_table)) {
        return; /* only applies to certain Toshibas (so far) */
    }

    dev->current_state = PCI_D3cold;
    pci_read_config_word(dev, PCI_CACHE_LINE_SIZE, &toshiba_line_size);
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_TI, 0x8032, pci_pre_fixup_toshiba_ohci1394);

/**
 * @brief 东芝笔记本 OHCI1394 后置修正（fixup）：恢复 IRQ、缓存行大小与基地址寄存器
 * @param dev 指向 TI TSB43AB22/A 设备的指针
 */
static void pci_post_fixup_toshiba_ohci1394(struct pci_dev *dev)
{
    if (!dmi_check_system(toshiba_ohci1394_dmi_table)) {
        return; /* only applies to certain Toshibas (so far) */
    }

    /* Restore config space on Toshiba laptops */
    pci_write_config_word(dev, PCI_CACHE_LINE_SIZE, toshiba_line_size);
    pci_read_config_byte(dev, PCI_INTERRUPT_LINE, (uint8_t *)&dev->irq);
    pci_write_config_dword(dev, PCI_BASE_ADDRESS_0, pci_resource_start(dev, 0));
    pci_write_config_dword(dev, PCI_BASE_ADDRESS_1, pci_resource_start(dev, 1));
}

DECLARE_PCI_FIXUP_ENABLE(PCI_VENDOR_ID_TI, 0x8032, pci_post_fixup_toshiba_ohci1394);

/*
 * Prevent the BIOS trapping accesses to the Cyrix CS5530A video device
 * configuration space.
 */
/**
 * @brief Cyrix CS5530A 早期修正（fixup）：清除视频配置陷阱位，防止 BIOS 截获配置访问
 * @param dev 指向 Cyrix 5530 设备的指针
 */
static void pci_early_fixup_cyrix_5530(struct pci_dev *dev)
{
    uint8_t r;
    /* clear 'F4 Video Configuration Trap' bit */
    pci_read_config_byte(dev, 0x42, &r);
    r &= 0xfd;
    pci_write_config_byte(dev, 0x42, r);
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_CYRIX, PCI_DEVICE_ID_CYRIX_5530_LEGACY, pci_early_fixup_cyrix_5530);
DECLARE_PCI_FIXUP_RESUME(PCI_VENDOR_ID_CYRIX, PCI_DEVICE_ID_CYRIX_5530_LEGACY, pci_early_fixup_cyrix_5530);

/*
 * Siemens Nixdorf AG FSC Multiprocessor Interrupt Controller:
 * prevent update of the BAR0, which doesn't look like a normal BAR.
 */
/**
 * @brief 西门子 Nixdorf 多处理器中断控制器修正（fixup）：固定 BAR0 资源禁止更新
 * @param dev 指向中断控制器设备的指针
 */
static void pci_siemens_interrupt_controller(struct pci_dev *dev)
{
    dev->resource[0].flags |= IORESOURCE_PCI_FIXED;
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_SIEMENS, 0x0015, pci_siemens_interrupt_controller);

/*
 * SB600: Disable BAR1 on device 14.0 to avoid HPET resources from
 * confusing the PCI engine:
 */
/**
 * @brief SB600 修正（fixup）：置位 PM 寄存器 0x55 的第 7 位以禁用 HPET BAR1
 * @param dev 指向 ATI SB600 设备的指针
 */
static void sb600_disable_hpet_bar(struct pci_dev *dev)
{
    uint8_t val;

    /*
     * The SB600 and SB700 both share the same device
     * ID, but the PM register 0x55 does something different
     * for the SB700, so make sure we are dealing with the
     * SB600 before touching the bit:
     */

    pci_read_config_byte(dev, 0x08, &val);

    if (val < 0x2F) {
        outb(0x55, 0xCD6);
        val = inb(0xCD7);

        /* Set bit 7 in PM register 0x55 */
        outb(0x55, 0xCD6);
        outb(val | 0x80, 0xCD7);
    }
}

DECLARE_PCI_FIXUP_EARLY(PCI_VENDOR_ID_ATI, 0x4385, sb600_disable_hpet_bar);

#ifdef CONFIG_HPET_TIMER
/**
 * @brief SB600 HPET 修正（fixup）：将指向 HPET 地址的 BAR1 标记为不可移动
 * @param dev 指向 ATI SB600 设备的指针
 */
static void sb600_hpet_quirk(struct pci_dev *dev)
{
    struct resource *r = &dev->resource[1];

    if (r->flags & IORESOURCE_MEM && r->start == hpet_address) {
        r->flags |= IORESOURCE_PCI_FIXED;
        dev_info(&dev->dev, "reg 0x14 contains HPET; making it immovable\n");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_ATI, 0x4385, sb600_hpet_quirk);
#endif

/*
 * Twinhead H12Y needs us to block out a region otherwise we map devices
 * there and any access kills the box.
 *
 *   See: https://bugzilla.kernel.org/show_bug.cgi?id=10231
 *
 * Match off the LPC and svid/sdid (older kernels lose the bridge subvendor)
 */
/**
 * @brief Twinhead H12Y 修正（fixup）：保留危险内存区域，避免访问导致死机
 * @param dev 指向 Intel LPC 接口设备的指针
 */
static void twinhead_reserve_killing_zone(struct pci_dev *dev)
{
    if (dev->subsystem_vendor == 0x14FF && dev->subsystem_device == 0xA003) {
        pr_info("Reserving memory on Twinhead H12Y\n");
        request_mem_region(0xFFB00000, 0x100000, "twinhead");
    }
}

DECLARE_PCI_FIXUP_HEADER(PCI_VENDOR_ID_INTEL, 0x27B9, twinhead_reserve_killing_zone);
