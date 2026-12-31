/**
 * @file tests/common/basic/display/simple_frame_buffer.h
 * @brief 中文简要说明
 */
#ifndef __SIMPLE_FRAME_BUFFER_H__
#define __SIMPLE_FRAME_BUFFER_H__

#include <arch_types.h>

uint32_t        simple_frame_buffer_magic(virtual_addr_t base);
uint32_t        simple_frame_buffer_vendor(virtual_addr_t base);
uint32_t        simple_frame_buffer_version(virtual_addr_t base);
uint32_t        simple_frame_buffer_mode(virtual_addr_t base, char *mode, uint32_t mode_size);
uint32_t        simple_frame_buffer_width(virtual_addr_t base);
uint32_t        simple_frame_buffer_height(virtual_addr_t base);
uint32_t        simple_frame_buffer_stride(virtual_addr_t base);
physical_addr_t simple_frame_buffer_fb_base(virtual_addr_t base);
void            simple_frame_buffer_fdt_fixup(virtual_addr_t base, void *fdt_addr);

#endif
