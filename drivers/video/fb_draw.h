/**
 * @file fb_draw.h
 * @brief 帧缓冲软件绘图辅助内联函数（像素模式展开、位掩码与像素反序）
 */

#ifndef _FB_DRAW_H
#define _FB_DRAW_H

#include <drv/frame_buffer.h>

/**
 * @brief 按掩码合成两个值
 *
 * @details 等价于 @c (a & mask) | (b & ~mask)，即掩码选中的位取自
 *          @p a，其余位取自 @p b。绘图代码用它把新像素写回目标字而
 *          保留掩码之外的原有内容。
 *
 * @param[in] a 掩码内位的来源值
 * @param[in] b 掩码外位的来源值
 * @param[in] mask 选择掩码
 *
 * @return 合成后的值
 */

static inline uint64_t comp(uint64_t a, uint64_t b, uint64_t mask)
{
    return ((a ^ b) & mask) ^ b;
}

/*
 *  Create a pattern with the given pixel's color
 */

#if BITS_PER_LONG == 64
/**
 * @brief 把单个像素颜色展开成整字重复模式（64 位字长版本）
 *
 * @details 依据每像素位数 @p bpp 选取特定的常数乘数，使 @p pixel 的
 *          低位按 @p bpp 间隔重复填满整个 64 位字，从而得到可直接
 *          整字写入的填充模式。支持 1/2/4/8/12/16/24/32 位像素格式，
 *          其余取值视为不可恢复错误并调用 @c vmm_panic。
 *
 * @param[in] bpp 每像素位数
 * @param[in] pixel 已换算为硬件格式的像素颜色值
 *
 * @return 展开后的 64 位重复模式
 */

static inline uint64_t pixel_to_pat(uint32_t bpp, uint32_t pixel)
{
    switch (bpp) {
        case 1:
            return 0xfffffffffffffffful * pixel;

        case 2:
            return 0x5555555555555555ul * pixel;

        case 4:
            return 0x1111111111111111ul * pixel;

        case 8:
            return 0x0101010101010101ul * pixel;

        case 12:
            return 0x1001001001001001ul * pixel;

        case 16:
            return 0x0001000100010001ul * pixel;

        case 24:
            return 0x0001000001000001ul * pixel;

        case 32:
            return 0x0000000100000001ul * pixel;

        default:
            vmm_panic("pixel_to_pat(): unsupported pixelformat\n");
    }
}
#else
/**
 * @brief 把单个像素颜色展开成整字重复模式（32 位字长版本）
 *
 * @details 与 64 位版本语义相同，但常数乘数按 32 位字长选取，结果仍以
 *          64 位类型返回以便调用者统一处理；实际上只有低 32 位包含有效
 *          重复模式。支持 1/2/4/8/12/16/24/32 位像素格式，其余取值
 *          调用 @c vmm_panic 终止。
 *
 * @param[in] bpp 每像素位数
 * @param[in] pixel 已换算为硬件格式的像素颜色值
 *
 * @return 展开后的重复模式（低 32 位有效）
 */

static inline uint64_t pixel_to_pat(uint32_t bpp, uint32_t pixel)
{
    switch (bpp) {
        case 1:
            return 0xfffffffful * pixel;

        case 2:
            return 0x55555555ul * pixel;

        case 4:
            return 0x11111111ul * pixel;

        case 8:
            return 0x01010101ul * pixel;

        case 12:
            return 0x01001001ul * pixel;

        case 16:
            return 0x00010001ul * pixel;

        case 24:
            return 0x01000001ul * pixel;

        case 32:
            return 0x00000001ul * pixel;

        default:
            vmm_panic("pixel_to_pat(): unsupported pixelformat\n");
    }
}
#endif

#ifdef CONFIG_FB_CFB_REV_PIXELS_IN_BYTE
#if BITS_PER_LONG == 64
#define REV_PIXELS_MASK1 0x5555555555555555ul
#define REV_PIXELS_MASK2 0x3333333333333333ul
#define REV_PIXELS_MASK4 0x0f0f0f0f0f0f0f0ful
#else
#define REV_PIXELS_MASK1 0x55555555ul
#define REV_PIXELS_MASK2 0x33333333ul
#define REV_PIXELS_MASK4 0x0f0f0f0ful
#endif

/**
 * @brief 按字节内像素反序掩码翻转一个机器字中的像素排列
 *
 * @details 当帧缓冲声明 @c FB_NONSTD_REV_PIX_IN_B 时，字节内的低 bpp
 *          个像素是反序存放的，本函数据此分三级做镜像：掩码 bit0 时
 *          相邻 1 位互换，bit1 时相邻 2 位互换，(@c bswapmask & 3) 非零
 *          时再做相邻 4 位互换，每一级都用 @c comp 在掩码内交换。仅当
 *          定义了 @c CONFIG_FB_CFB_REV_PIXELS_IN_BYTE 时才编入该实现。
 *
 * @param[in] val 待翻转的机器字
 * @param[in] bswapmask 像素反序掩码，由 @c fb_compute_bswapmask 生成
 *
 * @return 翻转后的机器字
 *
 * @note 判断是否做 4 位互换时用的是 @c bswapmask & 3，而同级常量是
 *       @c REV_PIXELS_MASK4，通常应为 @c bswapmask & 4；现写法下 4bpp
 *       反序像素不会做 4 位互换。属代码现状，本批仅登记不改。
 */

static inline uint64_t fb_rev_pixels_in_long(uint64_t val, uint32_t bswapmask)
{
    if (bswapmask & 1) {
        val = comp(val >> 1, val << 1, REV_PIXELS_MASK1);
    }

    if (bswapmask & 2) {
        val = comp(val >> 2, val << 2, REV_PIXELS_MASK2);
    }

    if (bswapmask & 3) {
        val = comp(val >> 4, val << 4, REV_PIXELS_MASK4);
    }

    return val;
}

/**
 * @brief 生成从指定位偏移到字尾的 32 位掩码
 *
 * @details 无像素反序（@p bswapmask 为 0）时直接把全 1 右移 @p index
 *          位。存在像素反序时，掩码需按字节内的像素排列重建：先取一个
 *          已定位的字节掩码，按反序掩码分别做低位/高位移位后拼接，
 *          必要时再并入相邻字节的掩码。x86 架构下移位量超过 31 会出错，
 *          因此额外限制只在 @c index+bswapmask 小于 32 时并入。
 *
 * @param[in] p 帧缓冲信息，提供像素序与字节序相关参数
 * @param[in] index 起始位偏移
 * @param[in] bswapmask 像素反序掩码
 *
 * @return 覆盖 [index, 32) 位的掩码
 */

static inline uint32_t fb_shifted_pixels_mask_u32(struct frame_buffer_info *p, uint32_t index, uint32_t bswapmask)
{
    uint32_t mask;

    if (!bswapmask) {
        mask = FB_SHIFT_HIGH(p, ~(uint32_t)0, index);
    } else {
        mask = 0xff << FB_LEFT_POS(p, 8);
        mask = FB_SHIFT_LOW(p, mask, index & (bswapmask)) & mask;
        mask = FB_SHIFT_HIGH(p, mask, index & ~(bswapmask));
#if defined(__i386__) || defined(__x86_64__)

        /* Shift argument is limited to 0 - 31 on x86 based CPU's */
        if (index + bswapmask < 32)
#endif
            mask |= FB_SHIFT_HIGH(p, ~(uint32_t)0, (index + bswapmask) & ~(bswapmask));
    }

    return mask;
}

/**
 * @brief 生成从指定位偏移到字尾的机器字长掩码
 *
 * @details 与 @c fb_shifted_pixels_mask_u32 算法一致，只是按
 *          @c BITS_PER_LONG 生成掩码；x86 架构下同样把并入相邻字节掩码
 *          的条件限制在 @c index+bswapmask 小于 @c BITS_PER_LONG 时。
 *
 * @param[in] p 帧缓冲信息，提供像素序与字节序相关参数
 * @param[in] index 起始位偏移
 * @param[in] bswapmask 像素反序掩码
 *
 * @return 覆盖 [index, BITS_PER_LONG) 位的掩码
 */

static inline uint64_t fb_shifted_pixels_mask_long(struct frame_buffer_info *p, uint32_t index, uint32_t bswapmask)
{
    uint64_t mask;

    if (!bswapmask) {
        mask = FB_SHIFT_HIGH(p, ~0UL, index);
    } else {
        mask = 0xff << FB_LEFT_POS(p, 8);
        mask = FB_SHIFT_LOW(p, mask, index & (bswapmask)) & mask;
        mask = FB_SHIFT_HIGH(p, mask, index & ~(bswapmask));
#if defined(__i386__) || defined(__x86_64__)

        /* Shift argument is limited to 0 - 31 on x86 based CPU's */
        if (index + bswapmask < BITS_PER_LONG)
#endif
            mask |= FB_SHIFT_HIGH(p, ~0UL, (index + bswapmask) & ~(bswapmask));
    }

    return mask;
}

/**
 * @brief 计算帧缓冲的字节内像素反序掩码
 *
 * @details 仅当每像素位数小于 8 且 @c var.nonstd 带有
 *          @c FB_NONSTD_REV_PIX_IN_B 标志时才需要反序处理，此时返回
 *          @c 8 - bpp（1bpp 得 7、2bpp 得 6、4bpp 得 4），位移量恰好
 *          对应一个字节内的像素分组；其它情况返回 0 表示无需反序。
 *
 * @param[in] info 帧缓冲信息
 *
 * @return 像素反序掩码，0 表示正常像素序
 */

static inline uint32_t fb_compute_bswapmask(struct frame_buffer_info *info)
{
    uint32_t bswapmask = 0;
    unsigned bpp       = info->var.bits_per_pixel;

    if ((bpp < 8) && (info->var.nonstd & FB_NONSTD_REV_PIX_IN_B)) {
        /*
         * Reversed order of pixel layout in bytes
         * works only for 1, 2 and 4 bpp
         */
        bswapmask = 7 - bpp + 1;
    }

    return bswapmask;
}

#else /* CONFIG_FB_CFB_REV_PIXELS_IN_BYTE */

/**
 * @brief 未启用 CONFIG_FB_CFB_REV_PIXELS_IN_BYTE 时的空实现
 *
 * @details 该配置关闭时不存在字节内像素反序格式，函数原样返回输入，
 *          使上层绘图代码无需条件编译即可调用。
 *
 * @param[in] val 待处理的值
 * @param[in] bswapmask 像素反序掩码（本实现忽略）
 *
 * @return 与 @p val 相同的值
 */

static inline uint64_t fb_rev_pixels_in_long(uint64_t val, uint32_t bswapmask)
{
    return val;
}

#define fb_shifted_pixels_mask_u32(p, i, b)  FB_SHIFT_HIGH((p), ~(uint32_t)0, (i))
#define fb_shifted_pixels_mask_long(p, i, b) FB_SHIFT_HIGH((p), ~0UL, (i))
#define fb_compute_bswapmask(...)            0

#endif /* CONFIG_FB_CFB_REV_PIXELS_IN_BYTE */

#if BITS_PER_LONG == 64
#define le_long_to_cpu vmm_le64_to_cpu
#define cpu_to_le_long vmm_cpu_to_le64
#else
#define le_long_to_cpu vmm_le32_to_cpu
#define cpu_to_le_long vmm_cpu_to_le32
#endif

/**
 * @brief 在指定宽度内循环左移一个机器字
 *
 * @details 仅保留 @p word 的低 @p x 位参与循环，结果为
 *          @c (word << shift) | (word >> (x - shift))。填充矩形时用它把
 *          整字像素模式旋转到与目标起始位对齐的位置。
 *
 * @param[in] word 待旋转的字
 * @param[in] shift 左移位数，应小于 @p x
 * @param[in] x 循环位宽（通常为每像素位数）
 *
 * @return 循环左移后的字
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline uint64_t rolx(uint64_t word, uint32_t shift, uint32_t x)
{
    return (word << shift) | (word >> (x - shift));
}

#endif /* FB_DRAW_H */
