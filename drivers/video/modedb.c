/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file modedb.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Standard video mode database management
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/modedb.c
 *
 *  Copyright (C) 1999 Geert Uytterhoeven
 *
 *  2001 - Documented with DocBook
 *  - Brad Douglas <brad@neruo.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#undef DEBUG

#define name_matches(v, s, l) ((v).name && !strncmp((s), (v).name, (l)) && strlen((v).name) == (l))
#define res_matches(v, x, y)  ((v).xres == (x) && (v).yres == (y))

#ifdef DEBUG
#define DPRINTK(fmt, args...) vmm_printf("modedb %s: " fmt, __func__, ##args)
#else
#define DPRINTK(fmt, args...)
#endif

const char *fb_mode_option;

/*
 *  Standard video mode definitions (taken from XFree86)
 */

static const struct fb_videomode modedb[] = {

    /* 640x400 @ 70 Hz, 31.5 kHz hsync */
    {NULL, 70,  640,  400,  39721, 40,  24,  39,  9,  96,  2,  0,                                            FB_VMODE_NONINTERLACED},

    /* 640x480 @ 60 Hz, 31.5 kHz hsync */
    {NULL, 60,  640,  480,  39721, 40,  24,  32,  11, 96,  2,  0,                                            FB_VMODE_NONINTERLACED},

    /* 800x600 @ 56 Hz, 35.15 kHz hsync */
    {NULL, 56,  800,  600,  27777, 128, 24,  22,  1,  72,  2,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 87 Hz interlaced, 35.5 kHz hsync */
    {NULL, 87,  1024, 768,  22271, 56,  24,  33,  8,  160, 8,  0,                                            FB_VMODE_INTERLACED   },

    /* 640x400 @ 85 Hz, 37.86 kHz hsync */
    {NULL, 85,  640,  400,  31746, 96,  32,  41,  1,  64,  3,  FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED},

    /* 640x480 @ 72 Hz, 36.5 kHz hsync */
    {NULL, 72,  640,  480,  31746, 144, 40,  30,  8,  40,  3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 640x480 @ 75 Hz, 37.50 kHz hsync */
    {NULL, 75,  640,  480,  31746, 120, 16,  16,  1,  64,  3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 800x600 @ 60 Hz, 37.8 kHz hsync */
    {NULL, 60,  800,  600,  25000, 88,  40,  23,  1,  128, 4,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 640x480 @ 85 Hz, 43.27 kHz hsync */
    {NULL, 85,  640,  480,  27777, 80,  56,  25,  1,  56,  3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 89 Hz interlaced, 44 kHz hsync */
    {NULL, 89,  1152, 864,  15384, 96,  16,  110, 1,  216, 10, 0,                                            FB_VMODE_INTERLACED   },
    /* 800x600 @ 72 Hz, 48.0 kHz hsync */
    {NULL, 72,  800,  600,  20000, 64,  56,  23,  37, 120, 6,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 60 Hz, 48.4 kHz hsync */
    {NULL, 60,  1024, 768,  15384, 168, 8,   29,  3,  144, 6,  0,                                            FB_VMODE_NONINTERLACED},

    /* 640x480 @ 100 Hz, 53.01 kHz hsync */
    {NULL, 100, 640,  480,  21834, 96,  32,  36,  8,  96,  6,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 60 Hz, 53.5 kHz hsync */
    {NULL, 60,  1152, 864,  11123, 208, 64,  16,  4,  256, 8,  0,                                            FB_VMODE_NONINTERLACED},

    /* 800x600 @ 85 Hz, 55.84 kHz hsync */
    {NULL, 85,  800,  600,  16460, 160, 64,  36,  16, 64,  5,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 70 Hz, 56.5 kHz hsync */
    {NULL, 70,  1024, 768,  13333, 144, 24,  29,  3,  136, 6,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 87 Hz interlaced, 51 kHz hsync */
    {NULL, 87,  1280, 1024, 12500, 56,  16,  128, 1,  216, 12, 0,                                            FB_VMODE_INTERLACED   },

    /* 800x600 @ 100 Hz, 64.02 kHz hsync */
    {NULL, 100, 800,  600,  14357, 160, 64,  30,  4,  64,  6,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 76 Hz, 62.5 kHz hsync */
    {NULL, 76,  1024, 768,  11764, 208, 8,   36,  16, 120, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 70 Hz, 62.4 kHz hsync */
    {NULL, 70,  1152, 864,  10869, 106, 56,  20,  1,  160, 10, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 61 Hz, 64.2 kHz hsync */
    {NULL, 61,  1280, 1024, 9090,  200, 48,  26,  1,  184, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1400x1050 @ 60Hz, 63.9 kHz hsync */
    {NULL, 60,  1400, 1050, 9259,  136, 40,  13,  1,  112, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1400x1050 @ 75,107 Hz, 82,392 kHz +hsync +vsync*/
    {NULL, 75,  1400, 1050, 7190,  120, 56,  23,  10, 112, 13, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1400x1050 @ 60 Hz, ? kHz +hsync +vsync*/
    {NULL, 60,  1400, 1050, 9259,  128, 40,  12,  0,  112, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 85 Hz, 70.24 kHz hsync */
    {NULL, 85,  1024, 768,  10111, 192, 32,  34,  14, 160, 6,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 78 Hz, 70.8 kHz hsync */
    {NULL, 78,  1152, 864,  9090,  228, 88,  32,  0,  84,  12, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 70 Hz, 74.59 kHz hsync */
    {NULL, 70,  1280, 1024, 7905,  224, 32,  28,  8,  160, 8,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1600x1200 @ 60Hz, 75.00 kHz hsync */
    {NULL, 60,  1600, 1200, 6172,  304, 64,  46,  1,  192, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 84 Hz, 76.0 kHz hsync */
    {NULL, 84,  1152, 864,  7407,  184, 312, 32,  0,  128, 12, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 74 Hz, 78.85 kHz hsync */
    {NULL, 74,  1280, 1024, 7407,  256, 32,  34,  3,  144, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1024x768 @ 100Hz, 80.21 kHz hsync */
    {NULL, 100, 1024, 768,  8658,  192, 32,  21,  3,  192, 10, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 76 Hz, 81.13 kHz hsync */
    {NULL, 76,  1280, 1024, 7407,  248, 32,  34,  3,  104, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1600x1200 @ 70 Hz, 87.50 kHz hsync */
    {NULL, 70,  1600, 1200, 5291,  304, 64,  46,  1,  192, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1152x864 @ 100 Hz, 89.62 kHz hsync */
    {NULL, 100, 1152, 864,  7264,  224, 32,  17,  2,  128, 19, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 85 Hz, 91.15 kHz hsync */
    {NULL, 85,  1280, 1024, 6349,  224, 64,  44,  1,  160, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1600x1200 @ 75 Hz, 93.75 kHz hsync */
    {NULL, 75,  1600, 1200, 4938,  304, 64,  46,  1,  192, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1680x1050 @ 60 Hz, 65.191 kHz hsync */
    {NULL, 60,  1680, 1050, 6848,  280, 104, 30,  3,  176, 6,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1600x1200 @ 85 Hz, 105.77 kHz hsync */
    {NULL, 85,  1600, 1200, 4545,  272, 16,  37,  4,  192, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1280x1024 @ 100 Hz, 107.16 kHz hsync */
    {NULL, 100, 1280, 1024, 5502,  256, 32,  26,  7,  128, 15, 0,                                            FB_VMODE_NONINTERLACED},

    /* 1800x1440 @ 64Hz, 96.15 kHz hsync  */
    {NULL, 64,  1800, 1440, 4347,  304, 96,  46,  1,  192, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1800x1440 @ 70Hz, 104.52 kHz hsync  */
    {NULL, 70,  1800, 1440, 4000,  304, 96,  46,  1,  192, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 512x384 @ 78 Hz, 31.50 kHz hsync */
    {NULL, 78,  512,  384,  49603, 48,  16,  16,  1,  64,  3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 512x384 @ 85 Hz, 34.38 kHz hsync */
    {NULL, 85,  512,  384,  45454, 48,  16,  16,  1,  64,  3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 320x200 @ 70 Hz, 31.5 kHz hsync, 8:5 aspect ratio */
    {NULL, 70,  320,  200,  79440, 16,  16,  20,  4,  48,  1,  0,                                            FB_VMODE_DOUBLE       },

    /* 320x240 @ 60 Hz, 31.5 kHz hsync, 4:3 aspect ratio */
    {NULL, 60,  320,  240,  79440, 16,  16,  16,  5,  48,  1,  0,                                            FB_VMODE_DOUBLE       },

    /* 320x240 @ 72 Hz, 36.5 kHz hsync */
    {NULL, 72,  320,  240,  63492, 16,  16,  16,  4,  48,  2,  0,                                            FB_VMODE_DOUBLE       },

    /* 400x300 @ 56 Hz, 35.2 kHz hsync, 4:3 aspect ratio */
    {NULL, 56,  400,  300,  55555, 64,  16,  10,  1,  32,  1,  0,                                            FB_VMODE_DOUBLE       },

    /* 400x300 @ 60 Hz, 37.8 kHz hsync */
    {NULL, 60,  400,  300,  50000, 48,  16,  11,  1,  64,  2,  0,                                            FB_VMODE_DOUBLE       },

    /* 400x300 @ 72 Hz, 48.0 kHz hsync */
    {NULL, 72,  400,  300,  40000, 32,  24,  11,  19, 64,  3,  0,                                            FB_VMODE_DOUBLE       },

    /* 480x300 @ 56 Hz, 35.2 kHz hsync, 8:5 aspect ratio */
    {NULL, 56,  480,  300,  46176, 80,  16,  10,  1,  40,  1,  0,                                            FB_VMODE_DOUBLE       },

    /* 480x300 @ 60 Hz, 37.8 kHz hsync */
    {NULL, 60,  480,  300,  41858, 56,  16,  11,  1,  80,  2,  0,                                            FB_VMODE_DOUBLE       },

    /* 480x300 @ 63 Hz, 39.6 kHz hsync */
    {NULL, 63,  480,  300,  40000, 56,  16,  11,  1,  80,  2,  0,                                            FB_VMODE_DOUBLE       },

    /* 480x300 @ 72 Hz, 48.0 kHz hsync */
    {NULL, 72,  480,  300,  33386, 40,  24,  11,  19, 80,  3,  0,                                            FB_VMODE_DOUBLE       },

    /* 1920x1200 @ 60 Hz, 74.5 Khz hsync */
    {NULL, 60,  1920, 1200, 5177,  128, 336, 1,   38, 208, 3,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1152x768, 60 Hz, PowerBook G4 Titanium I and II */
    {NULL, 60,  1152, 768,  14047, 158, 26,  29,  3,  136, 6,  FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED},

    /* 1366x768, 60 Hz, 47.403 kHz hsync, WXGA 16:9 aspect ratio */
    {NULL, 60,  1366, 768,  13806, 120, 10,  14,  3,  32,  5,  0,                                            FB_VMODE_NONINTERLACED},

    /* 1280x800, 60 Hz, 47.403 kHz hsync, WXGA 16:10 aspect ratio */
    {NULL, 60,  1280, 800,  12048, 200, 64,  24,  1,  136, 3,  0,                                            FB_VMODE_NONINTERLACED},

    /* 720x576i @ 50 Hz, 15.625 kHz hsync (PAL RGB) */
    {NULL, 50,  720,  576,  74074, 64,  16,  39,  5,  64,  5,  0,                                            FB_VMODE_INTERLACED   },

    /* 800x520i @ 50 Hz, 15.625 kHz hsync (PAL RGB) */
    {NULL, 50,  800,  520,  58823, 144, 64,  72,  28, 80,  5,  0,                                            FB_VMODE_INTERLACED   },

    /* 864x480 @ 60 Hz, 35.15 kHz hsync */
    {NULL, 60,  864,  480,  27777, 1,   1,   1,   1,  0,   0,  0,                                            FB_VMODE_NONINTERLACED},
};

#ifdef CONFIG_FB_MODE_HELPERS
const struct fb_videomode cea_modes[64] = {
    /* #1: 640x480p@59.94/60Hz */
    [1] =
        {
             NULL,                   60,
             640,                 480,
             39722,                  48,
             16,                     33,
             10,                     96,
             2,                      0,
             FB_VMODE_NONINTERLACED,                            0,
             },
    /* #3: 720x480p@59.94/60Hz */
    [3] =
        {
             NULL,                      60,
             720,                480,
             37037,                    60,
             16,                  30,
             9,                     62,
             6,                      0,
             FB_VMODE_NONINTERLACED,                                                 0,
             },
    /* #5: 1920x1080i@59.94/60Hz */
    [5] =
        {
             NULL, 60,
             1920,                   1080,
             13763,                   148,
             88,                   15,
             2,                  44,
             5,                     FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT,
             FB_VMODE_INTERLACED,                                                 0,
             },
    /* #7: 720(1440)x480iH@59.94/60Hz */
    [7] =
        {
             NULL,                      60,
             1440, 480,
             18554 /*37108*/,
             114,                                           38,
             15, 4,
             124,                                       3,
             0,                                             FB_VMODE_INTERLACED,
             0, },
    /* #9: 720(1440)x240pH@59.94/60Hz */
    [9] =
        {
             NULL,                     60,
             1440,              240,
             18554, 114,
             38,                  16,
             4,                   124,
             3,                   0,
             FB_VMODE_NONINTERLACED,                                             0,
             },
    /* #18: 720x576pH@50Hz */
    [18] =
        {
             NULL,                     50,
             720,                   576,
             37037,                      68,
             12, 39,
             5,                      64,
             5,                   0,
             FB_VMODE_NONINTERLACED,                                               0,
             },
    /* #19: 1280x720p@50Hz */
    [19] =
        {
             NULL,                  50,
             1280,                  720,
             13468,                      220,
             440,                      20,
             5, 40,
             5,                      FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT,
             FB_VMODE_NONINTERLACED,                                              0,
             },
    /* #20: 1920x1080i@50Hz */
    [20] =
        {
             NULL,                   50,
             1920,               1080,
             13480,                    148,
             528,                      15,
             5,                      528,
             5, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT,
             FB_VMODE_INTERLACED,                                                 0,
             },
    /* #32: 1920x1080p@23.98/24Hz */
    [32] =
        {
             NULL,                   24,
             1920,                1080,
             13468,                  148,
             638,                    36,
             4,                      44,
             5,                      FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT,
             FB_VMODE_NONINTERLACED,                               0,
             },
    /* #35: (2880)x480p4x@59.94/60Hz */
    [35] =
        {
             NULL,                      60,
             2880,                480,
             9250,                   240,
             64,                  30,
             9,                    248,
             6,                      0,
             FB_VMODE_NONINTERLACED,                                                 0,
             },
};

const struct fb_videomode vesa_modes[] = {
    /* 0 640x350-85 VESA */
    {NULL, 85, 640,  350,  31746, 96,  32,  60,  32, 64,  3, FB_SYNC_HOR_HIGH_ACT,                         FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 1 640x400-85 VESA */
    {NULL, 85, 640,  400,  31746, 96,  32,  41,  01, 64,  3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 2 720x400-85 VESA */
    {NULL, 85, 721,  400,  28169, 108, 36,  42,  01, 72,  3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 3 640x480-60 VESA */
    {NULL, 60, 640,  480,  39682, 48,  16,  33,  10, 96,  2, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 4 640x480-72 VESA */
    {NULL, 72, 640,  480,  31746, 128, 24,  29,  9,  40,  2, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 5 640x480-75 VESA */
    {NULL, 75, 640,  480,  31746, 120, 16,  16,  01, 64,  3, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 6 640x480-85 VESA */
    {NULL, 85, 640,  480,  27777, 80,  56,  25,  01, 56,  3, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 7 800x600-56 VESA */
    {NULL, 56, 800,  600,  27777, 128, 24,  22,  01, 72,  2, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 8 800x600-60 VESA */
    {NULL, 60, 800,  600,  25000, 88,  40,  23,  01, 128, 4, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 9 800x600-72 VESA */
    {NULL, 72, 800,  600,  20000, 64,  56,  23,  37, 120, 6, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 10 800x600-75 VESA */
    {NULL, 75, 800,  600,  20202, 160, 16,  21,  01, 80,  3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 11 800x600-85 VESA */
    {NULL, 85, 800,  600,  17761, 152, 32,  27,  01, 64,  3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 12 1024x768i-43 VESA */
    {NULL, 43, 1024, 768,  22271, 56,  8,   41,  0,  176, 8, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_INTERLACED,    FB_MODE_IS_VESA},
    /* 13 1024x768-60 VESA */
    {NULL, 60, 1024, 768,  15384, 160, 24,  29,  3,  136, 6, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 14 1024x768-70 VESA */
    {NULL, 70, 1024, 768,  13333, 144, 24,  29,  3,  136, 6, 0,                                            FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 15 1024x768-75 VESA */
    {NULL, 75, 1024, 768,  12690, 176, 16,  28,  1,  96,  3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 16 1024x768-85 VESA */
    {NULL, 85, 1024, 768,  10582, 208, 48,  36,  1,  96,  3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 17 1152x864-75 VESA */
    {NULL, 75, 1152, 864,  9259,  256, 64,  32,  1,  128, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 18 1280x960-60 VESA */
    {NULL, 60, 1280, 960,  9259,  312, 96,  36,  1,  112, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 19 1280x960-85 VESA */
    {NULL, 85, 1280, 960,  6734,  224, 64,  47,  1,  160, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 20 1280x1024-60 VESA */
    {NULL, 60, 1280, 1024, 9259,  248, 48,  38,  1,  112, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 21 1280x1024-75 VESA */
    {NULL, 75, 1280, 1024, 7407,  248, 16,  38,  1,  144, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 22 1280x1024-85 VESA */
    {NULL, 85, 1280, 1024, 6349,  224, 64,  44,  1,  160, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 23 1600x1200-60 VESA */
    {NULL, 60, 1600, 1200, 6172,  304, 64,  46,  1,  192, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 24 1600x1200-65 VESA */
    {NULL, 65, 1600, 1200, 5698,  304, 64,  46,  1,  192, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 25 1600x1200-70 VESA */
    {NULL, 70, 1600, 1200, 5291,  304, 64,  46,  1,  192, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 26 1600x1200-75 VESA */
    {NULL, 75, 1600, 1200, 4938,  304, 64,  46,  1,  192, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 27 1600x1200-85 VESA */
    {NULL, 85, 1600, 1200, 4357,  304, 64,  46,  1,  192, 3, FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT, FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 28 1792x1344-60 VESA */
    {NULL, 60, 1792, 1344, 4882,  328, 128, 46,  1,  200, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 29 1792x1344-75 VESA */
    {NULL, 75, 1792, 1344, 3831,  352, 96,  69,  1,  216, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 30 1856x1392-60 VESA */
    {NULL, 60, 1856, 1392, 4580,  352, 96,  43,  1,  224, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 31 1856x1392-75 VESA */
    {NULL, 75, 1856, 1392, 3472,  352, 128, 104, 1,  224, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 32 1920x1440-60 VESA */
    {NULL, 60, 1920, 1440, 4273,  344, 128, 56,  1,  200, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
    /* 33 1920x1440-75 VESA */
    {NULL, 75, 1920, 1440, 3367,  352, 144, 56,  1,  224, 3, FB_SYNC_VERT_HIGH_ACT,                        FB_VMODE_NONINTERLACED, FB_MODE_IS_VESA},
};
#endif /* CONFIG_FB_MODE_HELPERS */

/**
 * @brief 用驱动回调试算一个显示模式是否可用
 *
 * @details 把 @p mode 的分辨率、时序参数、同步极性与 @p bpp 写入 @p var，
 *          并把虚拟分辨率与偏移复位为零，临时置上
 *          @c FB_ACTIVATE_TEST 后调用驱动的 @c fb_check_var 校验，
 *          返回后再清除该测试标志，避免影响后续正式设置。驱动未提供
 *          @c fb_check_var 时视为该模式可用。注意 @p var 会被就地改写。
 *
 * @param[in,out] var 试算用的显示参数，函数会整体覆盖其时序字段
 * @param[in] info 目标帧缓冲信息，提供 @c fb_check_var 回调
 * @param[in] mode 待试算的显示模式
 * @param[in] bpp 试算使用的每像素位数
 *
 * @return 0 表示驱动接受该模式，非 0 为驱动返回的错误码
 */

static int fb_try_mode(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info, const struct fb_videomode *mode, uint32_t bpp)
{
    int err = 0;

    DPRINTK("Trying mode %s %dx%d-%d@%d\n", mode->name ? mode->name : "noname", mode->xres, mode->yres, bpp, mode->refresh);
    var->xres           = mode->xres;
    var->yres           = mode->yres;
    var->xres_virtual   = mode->xres;
    var->yres_virtual   = mode->yres;
    var->xoffset        = 0;
    var->yoffset        = 0;
    var->bits_per_pixel = bpp;
    var->activate |= FB_ACTIVATE_TEST;
    var->pixclock     = mode->pixclock;
    var->left_margin  = mode->left_margin;
    var->right_margin = mode->right_margin;
    var->upper_margin = mode->upper_margin;
    var->lower_margin = mode->lower_margin;
    var->hsync_len    = mode->hsync_len;
    var->vsync_len    = mode->vsync_len;
    var->sync         = mode->sync;
    var->vmode        = mode->vmode;

    if (info->fbops->fb_check_var) {
        err = info->fbops->fb_check_var(var, info);
    }

    var->activate &= ~FB_ACTIVATE_TEST;
    return err;
}

/**
 * @brief 按用户描述符查找一个可用的显示模式
 *
 * @details 描述符支持两种形式：@c xres x yres 加可选后缀（@c M 用 CVT
 *          计算时序、@c R 缩减消隐、@c m 加边距、@c i 隔行、@c -bpp、
 *          以及 at 符号后接刷新率），或直接给出模式名加可选 @c -bpp
 *          或 at 符号加刷新率。
 *          函数从字符串末尾向前扫描解析各字段，遇到非法字符或字段次序
 *          错误即停止解析。若指定了 @c M 则先按 CVT 生成模式并试算，
 *          失败再回退到模式表。随后在模式表中按名称或分辨率匹配，未指定
 *          刷新率时：使用自定义表且显示器能力完整则取最高刷新率，否则
 *          取最接近 60Hz 者；命中多个时取刷新率最接近的一个。仍失败则
 *          在表中挑选分辨率最接近且不小于请求值的模式（过小的模式会被
 *          惩罚加分）。最后依次尝试默认模式与表中任一可用模式。
 *
 * @param[in,out] var 输出所用的显示参数，函数不会预先清零
 * @param[in] info 目标帧缓冲信息，提供校验回调与显示器能力
 * @param[in] mode_option 模式描述符，为 NULL 时改用全局 @c fb_mode_option
 * @param[in] db 候选模式表，为 NULL 时使用内置 @c modedb
 * @param[in] dbsize 模式表项数，@p db 为 NULL 时忽略
 * @param[in] default_mode 兜底默认模式，为 NULL 时取 @p db 首项
 * @param[in] default_bpp 兜底每像素位数，为 0 时取 8
 *
 * @return 0 表示失败，1 表示使用指定模式，2 表示使用指定模式但忽略刷新率，
 *         3 表示使用默认模式，4 表示回退到表中任一可用模式，5 表示使用
 *         表中分辨率最接近的模式
 */

int fb_find_mode(
    struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info, const char *mode_option, const struct fb_videomode *db, uint32_t dbsize,
    const struct fb_videomode *default_mode, uint32_t default_bpp)
{
    int i;

    /* Set up defaults */
    if (!db) {
        db     = modedb;
        dbsize = array_size(modedb);
    }

    if (!default_mode) {
        default_mode = &db[0];
    }

    if (!default_bpp) {
        default_bpp = 8;
    }

    /* Did the user specify a video mode? */
    if (!mode_option) {
        mode_option = fb_mode_option;
    }

    if (mode_option) {
        const char *name          = mode_option;
        uint32_t    namelen       = strlen(name);
        int         res_specified = 0, bpp_specified = 0, refresh_specified = 0;
        uint32_t    xres = 0, yres = 0, bpp = default_bpp, refresh = 0;
        int         yres_specified = 0, cvt = 0, rb = 0, interlace = 0, margins = 0;
        uint32_t    best, diff, tdiff;

        for (i = namelen - 1; i >= 0; i--) {
            switch (name[i]) {
                case '@':
                    namelen = i;

                    if (!refresh_specified && !bpp_specified && !yres_specified) {
                        refresh           = strtoul(&name[i + 1], NULL, 0);
                        refresh_specified = 1;

                        if (cvt || rb) {
                            cvt = 0;
                        }
                    } else {
                        goto done;
                    }

                    break;

                case '-':
                    namelen = i;

                    if (!bpp_specified && !yres_specified) {
                        bpp           = strtoul(&name[i + 1], NULL, 0);
                        bpp_specified = 1;

                        if (cvt || rb) {
                            cvt = 0;
                        }
                    } else {
                        goto done;
                    }

                    break;

                case 'x':
                    if (!yres_specified) {
                        yres           = strtoul(&name[i + 1], NULL, 0);
                        yres_specified = 1;
                    } else {
                        goto done;
                    }

                    break;

                case '0' ... '9':
                    break;

                case 'M':
                    if (!yres_specified) {
                        cvt = 1;
                    }

                    break;

                case 'R':
                    if (!cvt) {
                        rb = 1;
                    }

                    break;

                case 'm':
                    if (!cvt) {
                        margins = 1;
                    }

                    break;

                case 'i':
                    if (!cvt) {
                        interlace = 1;
                    }

                    break;

                default:
                    goto done;
            }
        }

        if (i < 0 && yres_specified) {
            xres          = strtoul(name, NULL, 0);
            res_specified = 1;
        }

    done:

        if (cvt) {
            struct fb_videomode cvt_mode;
            int                 ret;

            DPRINTK(
                "CVT mode %dx%d@%dHz%s%s%s\n", xres, yres, (refresh) ? refresh : 60, (rb) ? " reduced blanking" : "",
                (margins) ? " with margins" : "", (interlace) ? " interlaced" : "");

            memset(&cvt_mode, 0, sizeof(cvt_mode));
            cvt_mode.xres    = xres;
            cvt_mode.yres    = yres;
            cvt_mode.refresh = (refresh) ? refresh : 60;

            if (interlace) {
                cvt_mode.vmode |= FB_VMODE_INTERLACED;
            } else {
                cvt_mode.vmode &= ~FB_VMODE_INTERLACED;
            }

            ret = fb_find_mode_cvt(&cvt_mode, margins, rb);

            if (!ret && !fb_try_mode(var, info, &cvt_mode, bpp)) {
                DPRINTK("modedb CVT: CVT mode ok\n");
                return 1;
            }

            DPRINTK("CVT mode invalid, getting mode from database\n");
        }

        DPRINTK("Trying specified video mode%s %ix%i\n", refresh_specified ? "" : " (ignoring refresh rate)", xres, yres);

        if (!refresh_specified) {
            /*
             * If the caller has provided a custom mode database and a
             * valid monspecs structure, we look for the mode with the
             * highest refresh rate.  Otherwise we play it safe it and
             * try to find a mode with a refresh rate closest to the
             * standard 60 Hz.
             */
            if (db != modedb && info->monspecs.vfmin && info->monspecs.vfmax && info->monspecs.hfmin && info->monspecs.hfmax &&
                info->monspecs.dclkmax) {
                refresh = 1000;
            } else {
                refresh = 60;
            }
        }

        diff = -1;
        best = -1;

        for (i = 0; i < dbsize; i++) {
            if ((name_matches(db[i], name, namelen) || (res_specified && res_matches(db[i], xres, yres))) && !fb_try_mode(var, info, &db[i], bpp)) {
                if (refresh_specified && db[i].refresh == refresh) {
                    return 1;
                } else {
                    if (abs(db[i].refresh - refresh) < diff) {
                        diff = abs(db[i].refresh - refresh);
                        best = i;
                    }
                }
            }
        }

        if (best != -1) {
            fb_try_mode(var, info, &db[best], bpp);
            return (refresh_specified) ? 2 : 1;
        }

        diff = 2 * (xres + yres);
        best = -1;
        DPRINTK("Trying best-fit modes\n");

        for (i = 0; i < dbsize; i++) {
            DPRINTK("Trying %ix%i\n", db[i].xres, db[i].yres);

            if (!fb_try_mode(var, info, &db[i], bpp)) {
                tdiff = abs(db[i].xres - xres) + abs(db[i].yres - yres);

                /*
                 * Penalize modes with resolutions smaller
                 * than requested.
                 */
                if (xres > db[i].xres || yres > db[i].yres) {
                    tdiff += xres + yres;
                }

                if (diff > tdiff) {
                    diff = tdiff;
                    best = i;
                }
            }
        }

        if (best != -1) {
            fb_try_mode(var, info, &db[best], bpp);
            return 5;
        }
    }

    DPRINTK("Trying default video mode\n");

    if (!fb_try_mode(var, info, default_mode, default_bpp)) {
        return 3;
    }

    DPRINTK("Trying all modes\n");

    for (i = 0; i < dbsize; i++) {
        if (!fb_try_mode(var, info, &db[i], default_bpp)) {
            return 4;
        }
    }

    DPRINTK("No valid mode found\n");
    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_find_mode);

/**
 * @brief 把帧缓冲显示参数转换为显示模式
 *
 * @details 复制分辨率、像素时钟、各边距、同步宽度、极性与 @c vmode
 *          （仅保留 @c FB_VMODE_MASK 内的位），并把 @c flag 标记为
 *          @c FB_MODE_IS_FROM_VAR。像素时钟非零时再反算刷新率：由行总数
 *          （隔行减半、双扫翻倍）与像素时钟依次得到行频与场频。
 *
 * @param[out] mode 输出的显示模式
 * @param[in] var 输入的显示参数
 *
 * @return 无
 */
void frame_buffer_var_to_videomode(struct fb_videomode *mode, const struct frame_buffer_var_screeninfo *var)
{
    uint32_t pixclock, hfreq, htotal, vtotal;

    mode->name         = NULL;
    mode->xres         = var->xres;
    mode->yres         = var->yres;
    mode->pixclock     = var->pixclock;
    mode->hsync_len    = var->hsync_len;
    mode->vsync_len    = var->vsync_len;
    mode->left_margin  = var->left_margin;
    mode->right_margin = var->right_margin;
    mode->upper_margin = var->upper_margin;
    mode->lower_margin = var->lower_margin;
    mode->sync         = var->sync;
    mode->vmode        = var->vmode & FB_VMODE_MASK;
    mode->flag         = FB_MODE_IS_FROM_VAR;
    mode->refresh      = 0;

    if (!var->pixclock) {
        return;
    }

    pixclock = PICOS2KHZ(var->pixclock) * 1000;

    htotal   = var->xres + var->right_margin + var->hsync_len + var->left_margin;
    vtotal   = var->yres + var->lower_margin + var->vsync_len + var->upper_margin;

    if (var->vmode & FB_VMODE_INTERLACED) {
        vtotal /= 2;
    }

    if (var->vmode & FB_VMODE_DOUBLE) {
        vtotal *= 2;
    }

    hfreq         = udiv32(pixclock, htotal);
    mode->refresh = udiv32(hfreq, vtotal);
}

VMM_ERR_XPORT_SYMBOL(frame_buffer_var_to_videomode);

/**
 * @brief 把显示模式转换为帧缓冲显示参数
 *
 * @details 复制分辨率、时序参数、同步极性与 @c vmode（屏蔽掉
 *          @c FB_VMODE_MASK 之外的标志），并把虚拟分辨率设为实际分辨率、
 *          偏移清零；颜色位域等其它字段保持原值不变。
 *
 * @param[out] var 输出的显示参数
 * @param[in] mode 输入的显示模式
 *
 * @return 无
 */
void fb_videomode_to_var(struct frame_buffer_var_screeninfo *var, const struct fb_videomode *mode)
{
    var->xres         = mode->xres;
    var->yres         = mode->yres;
    var->xres_virtual = mode->xres;
    var->yres_virtual = mode->yres;
    var->xoffset      = 0;
    var->yoffset      = 0;
    var->pixclock     = mode->pixclock;
    var->left_margin  = mode->left_margin;
    var->right_margin = mode->right_margin;
    var->upper_margin = mode->upper_margin;
    var->lower_margin = mode->lower_margin;
    var->hsync_len    = mode->hsync_len;
    var->vsync_len    = mode->vsync_len;
    var->sync         = mode->sync;
    var->vmode        = mode->vmode & FB_VMODE_MASK;
}

VMM_ERR_XPORT_SYMBOL(fb_videomode_to_var);

/**
 * @brief 判断两个显示模式的时间参数是否完全一致
 *
 * @details 逐项比较分辨率、像素时钟、水平/垂直同步宽度、四个边距、
 *          同步极性与 @c vmode；不比较名称、刷新率与标志位。
 *
 * @param[in] mode1 待比较的模式
 * @param[in] mode2 待比较的模式
 *
 * @return 非 0 表示一致，0 表示不一致
 */
int fb_mode_is_equal(const struct fb_videomode *mode1, const struct fb_videomode *mode2)
{
    return (
        mode1->xres == mode2->xres && mode1->yres == mode2->yres && mode1->pixclock == mode2->pixclock && mode1->hsync_len == mode2->hsync_len &&
        mode1->vsync_len == mode2->vsync_len && mode1->left_margin == mode2->left_margin && mode1->right_margin == mode2->right_margin &&
        mode1->upper_margin == mode2->upper_margin && mode1->lower_margin == mode2->lower_margin && mode1->sync == mode2->sync &&
        mode1->vmode == mode2->vmode);
}

VMM_ERR_XPORT_SYMBOL(fb_mode_is_equal);

/**
 * @brief 在模式链表中查找不小于请求分辨率且最接近的模式
 *
 * @details 遍历 @p head，仅在 @c xres 与 @c yres 都不小于 @p var 请求值
 *          的条目中挑选“宽高差之和”最小者；差值相同时选刷新率更高的一个。
 *          调用者需保证链表中所有模式均已校验可用。
 *
 * @param[in] var 请求的显示参数，只用其 @c xres 与 @c yres 两个字段
 * @param[in] head 模式链表头
 *
 * @return 选中的模式指针，无合适模式时为 NULL
 */
const struct fb_videomode *fb_find_best_mode(const struct frame_buffer_var_screeninfo *var, double_list_t *head)
{
    list_head_t         *pos;
    struct fb_modelist  *modelist;
    struct fb_videomode *mode, *best = NULL;
    uint32_t             diff = -1;

    list_for_each(pos, head)
    {
        uint32_t d;

        modelist = list_entry(pos, struct fb_modelist, list);
        mode     = &modelist->mode;

        if (mode->xres >= var->xres && mode->yres >= var->yres) {
            d = (mode->xres - var->xres) + (mode->yres - var->yres);

            if (diff > d) {
                diff = d;
                best = mode;
            } else if (diff == d && best && mode->refresh > best->refresh) {
                best = mode;
            }
        }
    }
    return best;
}

VMM_ERR_XPORT_SYMBOL(fb_find_best_mode);

/**
 * @brief 在模式链表中查找分辨率最接近的模式
 *
 * @details 允许模式比请求值更大或更小，以宽高差的绝对值之和衡量距离，
 *          距离相同时再比较刷新率差值的绝对值，取更接近者。
 *
 * @param[in] mode 请求的模式，只用其分辨率与刷新率
 * @param[in] head 模式链表头
 *
 * @return 选中的模式指针，链表为空时为 NULL
 */
const struct fb_videomode *fb_find_nearest_mode(const struct fb_videomode *mode, double_list_t *head)
{
    list_head_t         *pos;
    struct fb_modelist  *modelist;
    struct fb_videomode *cmode, *best = NULL;
    uint32_t             diff = -1, diff_refresh = -1;

    list_for_each(pos, head)
    {
        uint32_t d;

        modelist = list_entry(pos, struct fb_modelist, list);
        cmode    = &modelist->mode;

        d        = abs(cmode->xres - mode->xres) + abs(cmode->yres - mode->yres);

        if (diff > d) {
            diff         = d;
            diff_refresh = abs(cmode->refresh - mode->refresh);
            best         = cmode;
        } else if (diff == d) {
            d = abs(cmode->refresh - mode->refresh);

            if (diff_refresh > d) {
                diff_refresh = d;
                best         = cmode;
            }
        }
    }

    return best;
}

VMM_ERR_XPORT_SYMBOL(fb_find_nearest_mode);

/**
 * @brief 在模式链表中查找与显示参数完全匹配的模式
 *
 * @details 先把 @p var 转成 @c fb_videomode，再逐个用
 *          @c fb_mode_is_equal 与链表条目比较，返回第一个完全一致者。
 *
 * @param[in] var 待匹配的显示参数
 * @param[in] head 模式链表头
 *
 * @return 匹配到的模式指针，未找到时为 NULL
 */
const struct fb_videomode *fb_match_mode(const struct frame_buffer_var_screeninfo *var, double_list_t *head)
{
    double_list_t       *pos;
    struct fb_modelist  *modelist;
    struct fb_videomode *m, mode;

    frame_buffer_var_to_videomode(&mode, var);
    list_for_each(pos, head)
    {
        modelist = list_entry(pos, struct fb_modelist, list);
        m        = &modelist->mode;

        if (fb_mode_is_equal(m, &mode)) {
            return m;
        }
    }
    return NULL;
}

VMM_ERR_XPORT_SYMBOL(fb_match_mode);

/**
 * @brief 向模式链表追加一个模式（去重）
 *
 * @details 先遍历链表，若已存在参数完全相同的模式则不做任何操作；
 *          否则分配 @c fb_modelist 节点、复制模式内容并插入到 @p head。
 *
 * @param[in] mode 待添加的模式
 * @param[in,out] head 模式链表头
 *
 * @return 0 表示已存在或添加成功，@c VMM_ERR_NOMEM 表示内存不足
 */
int fb_add_videomode(const struct fb_videomode *mode, double_list_t *head)
{
    double_list_t       *pos;
    struct fb_modelist  *modelist;
    struct fb_videomode *m;
    int                  found = 0;

    list_for_each(pos, head)
    {
        modelist = list_entry(pos, struct fb_modelist, list);
        m        = &modelist->mode;

        if (fb_mode_is_equal(m, mode)) {
            found = 1;
            break;
        }
    }

    if (!found) {
        modelist = vmm_malloc(sizeof(struct fb_modelist));

        if (!modelist) {
            return VMM_ERR_NOMEM;
        }

        modelist->mode = *mode;
        list_add(&modelist->list, head);
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_add_videomode);

/**
 * @brief 从模式链表中删除所有匹配的模式
 *
 * @details 使用安全遍历逐个比较，凡与 @p mode 参数完全一致的节点都会被
 *          从链表摘除并释放，因此同一模式的多份副本会被一并清除。
 *
 * @param[in] mode 待删除的模式
 * @param[in,out] head 模式链表头
 *
 * @return 无
 */
void fb_delete_videomode(const struct fb_videomode *mode, double_list_t *head)
{
    double_list_t       *pos, *n;
    struct fb_modelist  *modelist;
    struct fb_videomode *m;

    list_for_each_safe(pos, n, head)
    {
        modelist = list_entry(pos, struct fb_modelist, list);
        m        = &modelist->mode;

        if (fb_mode_is_equal(m, mode)) {
            list_del(pos);
            vmm_free(pos);
        }
    }
}

VMM_ERR_XPORT_SYMBOL(fb_delete_videomode);

/**
 * @brief 销毁整个模式链表并释放全部节点
 *
 * @details 使用安全遍历逐个摘除节点并释放其内存，结束后链表头被置为
 *          空链状态但本身不被释放。
 *
 * @param[in,out] head 待清空的模式链表头
 *
 * @return 无
 */
void fb_destroy_modelist(double_list_t *head)
{
    double_list_t *pos, *n;

    list_for_each_safe(pos, n, head)
    {
        list_del(pos);
        vmm_free(pos);
    }
}

VMM_ERR_XPORT_SYMBOL(fb_destroy_modelist);

/**
 * @brief 把模式数组整体转换为模式链表
 *
 * @details 先初始化 @p head 为空链，再按顺序调用 @c fb_add_videomode
 *          逐个添加；任一次添加失败（内存不足）即中止，已添加的条目
 *          保留在链表中。
 *
 * @param[in] modedb 模式数组
 * @param[in] num 数组项数
 * @param[in,out] head 模式链表头，内容会被重置
 *
 * @return 无
 */
void fb_videomode_to_modelist(const struct fb_videomode *modedb, int num, double_list_t *head)
{
    int i;

    INIT_LIST_HEAD(head);

    for (i = 0; i < num; i++) {
        if (fb_add_videomode(&modedb[i], head)) {
            return;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(fb_videomode_to_modelist);

/**
 * @brief 依据显示器能力从模式链表中挑选首选的显示模式
 *
 * @details 链表为空时直接返回 NULL。遍历时记录第一个模式与第一个带
 *          @c FB_MODE_IS_FIRST 标志的详细模式：若 @c specs->misc 含
 *          @c FB_MISC_1ST_DETAIL 则优先返回该详细模式；否则在显示器给出
 *          物理尺寸时按 7200/254 换算成请求分辨率并调用
 *          @c fb_find_best_mode 挑选不小于该尺寸的最接近模式；再退化为
 *          详细模式；最终兜底返回链表中的第一个模式。
 *
 * @param[in] specs 显示器能力集，提供首选模式标志与物理尺寸
 * @param[in] head 模式链表头
 *
 * @return 选中的模式指针，链表为空时为 NULL
 */

const struct fb_videomode *fb_find_best_display(const struct fb_monspecs *specs, double_list_t *head)
{
    double_list_t             *pos;
    struct fb_modelist        *modelist;
    const struct fb_videomode *m, *m1 = NULL, *md = NULL, *best = NULL;
    int                        first = 0;

    if (!head->prev || !head->next || list_empty(head)) {
        goto finished;
    }

    /* get the first detailed mode and the very first mode */
    list_for_each(pos, head)
    {
        modelist = list_entry(pos, struct fb_modelist, list);
        m        = &modelist->mode;

        if (!first) {
            m1    = m;
            first = 1;
        }

        if (m->flag & FB_MODE_IS_FIRST) {
            md = m;
            break;
        }
    }

    /* first detailed timing is preferred */
    if (specs->misc & FB_MISC_1ST_DETAIL) {
        best = md;
        goto finished;
    }

    /* find best mode based on display width and height */
    if (specs->max_x && specs->max_y) {
        struct frame_buffer_var_screeninfo var;

        memset(&var, 0, sizeof(struct frame_buffer_var_screeninfo));
        var.xres = (specs->max_x * 7200) / 254;
        var.yres = (specs->max_y * 7200) / 254;
        m        = fb_find_best_mode(&var, head);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (m) {
            best = m;
            goto finished;
        }
    }

    /* use first detailed mode */
    if (md) {
        best = md;
        goto finished;
    }

    /* last resort, use the very first mode */
    best = m1;
finished:
    return best;
}

VMM_ERR_XPORT_SYMBOL(fb_find_best_display);
