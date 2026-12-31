/**
 * @file clcd.h
 * @brief Versatile 平台 CLCD（彩色 LCD 控制器）驱动接口声明
 *
 * @details 声明 arch/arm/board/common/versatile/clcd.c 提供的三个板级入口：
 *          按名称查预置面板、为帧缓冲准备显存、移除时释放显存，由 amba-clcd
 *          驱动在 Versatile 板上调用。
 *          接口涉及的 struct clcd_panel、struct clcd_fb 及其寄存器位宏
 *          （TIM2_*、CNTL_*、CLCD_CAP_*）定义在 linux/amba/clcd.h，本头文件
 *          不自行包含，使用方需先包含该头文件。
 *          本头文件以 VERSATILE_CLCD_H 作为包含保护宏。
 */
#ifndef VERSATILE_CLCD_H
#define VERSATILE_CLCD_H

/**
 * @brief 按名称查找 Versatile CLCD 预置面板
 *
 * @param name 面板模式名称（如 "VGA"、"XVGA" 等）
 *
 * @return 找到时返回对应 clcd_panel 结构指针；未找到时返回 NULL
 */
struct clcd_panel *versatile_clcd_get_panel(const char *);
/**
 * @brief 为 CLCD 帧缓冲设置显存（DMA 或设备树指定内存）
 *
 * @param fb 待初始化的 CLCD 帧缓冲设备
 * @param framesize 帧缓冲所需字节数
 *
 * @return 成功返回 0；节点缺少 of_node 时返回 VMM_ERR_INVALID，
 *         显存分配、地址转换或映射失败时返回相应错误码
 */
int                versatile_clcd_setup_dma(struct clcd_fb *, uint64_t);
/**
 * @brief 移除 CLCD 时释放其帧缓冲占用的页
 *
 * @param fb 待移除的 CLCD 帧缓冲设备
 */
void               versatile_clcd_remove(struct clcd_fb *);

#endif
