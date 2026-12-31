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
 * @file irq.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief PCI 中断丢失的报告与处理建议
 *
 * All the work under drivers/pci/ is a derived work from Linux's
 * PCI Framework. The following is the commit ID from which it has
 * been derived.
 *
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 * PCI IRQ failure handing code
 *
 * Copyright (c) 2008 James Bottomley <James.Bottomley@HansenPartnership.com>
 */

#include <linux/acpi.h>
#include <linux/device.h>
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/pci.h>

/**
 * @brief 记录一次中断路由异常并触发告警
 *
 * @details 取设备父节点作为桥，打印父子标识与原因，最后触发一次 WARN，
 *          便于把潜在的错误路由与驱动自身问题区分开。
 *
 * @param[in] pdev   报告中断丢失的设备
 * @param[in] reason 人类可读的原因说明
 *
 * @note 设备没有父节点时，to_pci_dev 会返回 NULL，随后打印父设备名会
 *       解引用空指针。属代码现状，本批仅登记不改。
 */
static void pci_note_irq_problem(struct pci_dev *pdev, const char *reason)
{
    struct pci_dev *parent = to_pci_dev(pdev->dev.parent);

    dev_err(&pdev->dev, "Potentially misrouted IRQ (Bridge %s %04x:%04x)\n", dev_name(&parent->dev), parent->vendor, parent->devid);
    dev_err(&pdev->dev, "%s\n", reason);
    dev_err(&pdev->dev, "Please report to linux-kernel@vger.kernel.org\n");
    WARN_ON(1);
}

/**
 * @brief 按中断模式给出“中断丢失”的排查建议
 *
 * @details 若设备启用了 MSI-X 或 MSI，记录路由异常并分别建议关闭对应的
 *          中断模式；否则记录一条无法定位原因的信息。返回值只作为建议，
 *          调用方可以不采纳。
 *
 * @param[in] pdev 丢失中断的设备
 * @return 建议的处理方式枚举
 *
 * @note ACPI 误路由分支整体位于零恒假预处理块内，因此永远不会返回
 *       关闭 ACPI 的建议。属代码现状，本批仅登记不改。
 */
enum pci_lost_interrupt_reason pci_lost_interrupt(struct pci_dev *pdev)
{
    if (pdev->msi_enabled || pdev->msix_enabled) {
        enum pci_lost_interrupt_reason ret;

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (pdev->msix_enabled) {
            pci_note_irq_problem(pdev, "MSIX routing failure");
            ret = PCI_LOST_IRQ_DISABLE_MSIX;
        } else {
            pci_note_irq_problem(pdev, "MSI routing failure");
            ret = PCI_LOST_IRQ_DISABLE_MSI;
        }

        return ret;
    }

#ifdef CONFIG_ACPI
#if 0

    if (!(acpi_disabled || acpi_noirq)) {
        pci_note_irq_problem(pdev, "Potential ACPI misrouting please reboot with acpi=noirq");
        /* currently no way to fix acpi on the fly */
        return PCI_LOST_IRQ_DISABLE_ACPI;
    }

#endif
#endif
    pci_note_irq_problem(pdev, "unknown cause (not MSI or ACPI)");
    return PCI_LOST_IRQ_NO_INFORMATION;
}

EXPORT_SYMBOL(pci_lost_interrupt);
