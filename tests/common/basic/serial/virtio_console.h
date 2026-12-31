/**
 * @file tests/common/basic/serial/virtio_console.h
 * @brief 中文简要说明
 */

#ifndef __VIRTIO_CONSOLE_H_
#define __VIRTIO_CONSOLE_H_

#include <arch_types.h>

/* VirtIO MMIO */
#define VIRTIO_MMIO_DEVICE_ID        0x008
#define VIRTIO_MMIO_HOST_FEATURES    0x010
#define VIRTIO_MMIO_CONFIG           0x100

/* VirtIO Console */
#define VIRTIO_ID_CONSOLE            3

/* VirtIO Console Feature bits */
#define VIRTIO_CONSOLE_F_SIZE        0
#define VIRTIO_CONSOLE_F_MULTIPORT   1
#define VIRTIO_CONSOLE_F_EMERG_WRITE 2

struct virtio_console_config {
    /* colums of the screens */
    uint16_t cols;
    /* rows of the screens */
    uint16_t rows;
    /* max. number of ports this device can hold */
    uint32_t max_nr_ports;
    /* emergency write register */
    uint32_t emerg_wr;
} __attribute__((packed));

void virtio_console_printch(virtual_addr_t base, char ch);
bool virtio_console_can_getch(virtual_addr_t base);
char virtio_console_getch(virtual_addr_t base);
int  virtio_console_init(virtual_addr_t base);

#endif /* __VIRTIO_CONSOLE_H_ */
