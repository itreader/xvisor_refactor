/**
 * @file emulators/display/drawfn.c
 * @brief 中文简要说明
 */

#include <vio/vmm_pixel_ops.h>
#include <vio/vmm_virtual_display.h>
#include <vmm_error.h>
#include <vmm_host_io.h>

#include "drawfn.h"

#define SURFACE_BITS 8
#include "drawfn_template.h"
#define SURFACE_BITS 15
#include "drawfn_template.h"
#define SURFACE_BITS 16
#include "drawfn_template.h"
#define SURFACE_BITS 24
#include "drawfn_template.h"
#define SURFACE_BITS 32
#include "drawfn_template.h"
