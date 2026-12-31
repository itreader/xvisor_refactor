/**
 * @file tests/arm32/virt-v7/basic/arm_plat.h
 * @brief 中文简要说明
 */
#ifndef __ARM_PLAT_H__
#define __ARM_PLAT_H__

#define VIRT_V7_NOR_FLASH           (0x00000000)
#define VIRT_V7_NOR_FLASH_SIZE      (0x01000000)
#define VIRT_V7_GIC                 (0x08000000)
#define VIRT_V7_GIC_SIZE            (0x00020000)
#define VIRT_V7_UART0               (0x09000000)
#define VIRT_V7_VMINFO              (0x09001000)
#define VIRT_V7_SIMPLE_FRAME_BUFFER (0x09002000)
#define VIRT_V7_VIRTIO_NET          (0x0A000000)
#define VIRT_V7_VIRTIO_NET_SIZE     (0x00001000)
#define VIRT_V7_VIRTIO_BLK          (0x0A001000)
#define VIRT_V7_VIRTIO_BLK_SIZE     (0x00001000)
#define VIRT_V7_VIRTIO_CON          (0x0A002000)
#define VIRT_V7_VIRTIO_CON_SIZE     (0x00001000)
#define VIRT_V7_VIRTIO_RPMSG        (0x0A003000)
#define VIRT_V7_VIRTIO_RPMSG_SIZE   (0x00001000)
#define VIRT_V7_VIRTIO_INPUT        (0x0A004000)
#define VIRT_V7_VIRTIO_INPUT_SIZE   (0x00001000)
#define VIRT_V7_PCI                 (0x10000000)
#define VIRT_V7_PCI_SIZE            (0x30000000)
#define VIRT_V7_RAM0                (0x40000000)
#define VIRT_V7_RAM0_SIZE           (0x06000000)

#define VIRT_V7_GIC_DIST            (VIRT_V7_GIC + 0x00000)
#define VIRT_V7_GIC_CPU             (VIRT_V7_GIC + 0x10000)

/*
 * Interrupts.
 */
#define IRQ_VIRT_V7_VIRT_TIMER      27
#define IRQ_VIRT_V7_PHYS_TIMER      30

#define IRQ_VIRT_V7_UART0           33
#define IRQ_VIRT_V7_VIRTIO_NET      48
#define IRQ_VIRT_V7_VIRTIO_BLK      49
#define IRQ_VIRT_V7_VIRTIO_CON      50
#define IRQ_VIRT_V7_VIRTIO_RPMSG    51
#define IRQ_VIRT_V7_VIRTIO_INPUT    52

#define IRQ_VIRT_V7_GIC_START       16
#define NR_IRQS_VIRT_V7             128
#define NR_GIC_VIRT_V7              1

#define IRQ_VIRT_TIMER              IRQ_VIRT_V7_VIRT_TIMER

#endif
