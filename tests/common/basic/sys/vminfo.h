/**
 * @file tests/common/basic/sys/vminfo.h
 * @brief 中文简要说明
 */
#ifndef __VMINFO_H__
#define __VMINFO_H__

#include <arch_types.h>

uint32_t        vminfo_magic(virtual_addr_t base);
uint32_t        vminfo_vendor(virtual_addr_t base);
uint32_t        vminfo_version(virtual_addr_t base);
uint32_t        vminfo_vcpu_count(virtual_addr_t base);
uint32_t        vminfo_boot_delay(virtual_addr_t base);
uint64_t        vminfo_clocksource_freq(virtual_addr_t base);
uint64_t        vminfo_clock_chip_freq(virtual_addr_t base);
physical_addr_t vminfo_ram_base(virtual_addr_t base, uint32_t bank);
physical_size_t vminfo_ram_size(virtual_addr_t base, uint32_t bank);

#endif
