/**
 * @file drivers/input/mouse/hgpk.h
 * @brief 中文简要说明
 */
/*
 * OLPC HGPK (XO-1) touchpad PS/2 mouse driver
 */

/**
 * @file hgpk.h
 * @brief OLPC XO-1 手写键盘板（HGPK）扩展的内部接口
 *
 * @details HGPK 面板把两块 sensing 区域合并在一个 PS/2 端口后面：整块触摸式的
 *          GlideSensor 与压感式的 PenTablet，两者靠 `HGPK_GS`、`HGPK_PT` 两个内部
 *          设备标识区分，工作模式由 `enum hgpk_mode` 描述，设备型号由
 *          `enum hgpk_model_t` 描述。
 *          该设备固件会周期性吐出一段无意义的"spew"数据，`enum hgpk_spew_flag`
 *          与 `SPEW_WATCH_COUNT` 用于识别这种爆发并触发重新校准；
 *          `struct hgpk_data` 保存每设备的模式、绝对坐标、抖动检测计数与延迟
 *          重新校准工作项。`CONFIG_MOUSE_PS2_OLPC` 打开时声明模块级入口
 *          `hgpk_module_init()` 与协议入口 `hgpk_detect()`、`hgpk_init()`（实现在
 *          配套的 hgpk 源文件中，本仓库当前未包含）；关闭时降级为空桩或返回
 *          `-ENODEV` 的桩。
 */

#ifndef _HGPK_H
#define _HGPK_H

/** @brief 一次 PS/2 标识查询可能返回的两个内部设备编号：滑动手势板与手写板 */
#define HGPK_GS 0xff        /* The GlideSensor */
#define HGPK_PT 0xcf        /* The PenTablet */

/** @brief 按固件回答识别出的 HGPK 硬件批次，从预批量到 C1 量产版依次递增 */
enum hgpk_model_t {
    HGPK_MODEL_PREA = 0x0a, /* pre-B1s */
    HGPK_MODEL_A    = 0x14, /* found on B1s, PT disabled in hardware */
    HGPK_MODEL_B    = 0x28, /* B2s, has capacitance issues */
    HGPK_MODEL_C    = 0x3c,
    HGPK_MODEL_D    = 0x50, /* C1, mass production */
};

/** @brief 数据包异常爆发（spew）状态的判定阶段，从正常到正在重新校准依次推进 */
enum hgpk_spew_flag {
    NO_SPEW,
    MAYBE_SPEWING,
    SPEW_DETECTED,
    RECALIBRATING,
};

#define SPEW_WATCH_COUNT 42 /* at 12ms/packet, this is 1/2 second */

/** @brief 设备当前对外呈现的工作模式：普通鼠标、GlideSensor 绝对模式或手写板绝对模式 */
enum hgpk_mode {
    HGPK_MODE_MOUSE,
    HGPK_MODE_GLIDESENSOR,
    HGPK_MODE_PENTABLET,
    HGPK_MODE_INVALID
};

/**
 * @brief HGPK 驱动挂在 `psmouse->private` 上的每设备状态
 *
 * - psmouse：反查回所属 psmouse 设备的指针
 * - mode：当前生效的工作模式
 * - powered：设备是否已上电并被驱动接管
 * - spew_flag：数据爆发检测所处的阶段
 * - spew_count, x_tally, y_tally：连续可疑数据包计数与横纵方向上的累计值
 * - recalib_window：判定"多久内重复出现算一次爆发"的时间窗口长度
 * - recalib_wq：到期后触发重新校准的延迟工作项
 * - abs_x, abs_y：上一包解出的绝对坐标，用于去重与抖动判断
 * - dupe_count：连续收到完全相同数据包的次数
 * - xbigj, ybigj, xlast, ylast：大幅跳变计数与上一包坐标，用于抖动检测
 * - xsaw_secondary, ysaw_secondary：横纵方向上已观察到次级跳变的标记
 */
struct hgpk_data {
    struct psmouse     *psmouse;
    enum hgpk_mode      mode;
    bool                powered;
    enum hgpk_spew_flag spew_flag;
    int                 spew_count, x_tally, y_tally; /* spew detection */
    uint64_t            recalib_window;
    struct delayed_work recalib_wq;
    int                 abs_x, abs_y;
    int                 dupe_count;
    int                 xbigj, ybigj, xlast, ylast;     /* jumpiness detection */
    int                 xsaw_secondary, ysaw_secondary; /* jumpiness detection */
};

#ifdef CONFIG_MOUSE_PS2_OLPC
/**
 * @brief 模块加载阶段执行一次 HGPK 准备工作（由 `psmouse-base.c` 的模块初始化调用）
 */
void hgpk_module_init(void);
/**
 * @brief 探测端口后面的设备是否为 HGPK 组合面板（实现在配套的 hgpk 源文件）
 *
 * 用 `HGPK_GS`、`HGPK_PT` 两个内部设备标识与设备对话并核对回答，确认固件确实
 * 支持 HGPK 私有命令集。
 *
 * @param[in] psmouse        待探测的 psmouse 设备
 * @param[in] set_properties 为真时把厂商、名称等信息登记进 `psmouse`，为假时只做探测
 * @return 0 表示识别为 HGPK 设备；负的错误码表示设备不响应或标识不符
 */
int  hgpk_detect(struct psmouse *psmouse, bool set_properties);
/**
 * @brief 激活 HGPK 私有协议，注册绝对坐标能力并装上包处理回调
 *
 * 分配 `struct hgpk_data`、切换设备到 GlideSensor 模式、填写绝对轴参数、
 * 初始化延迟重新校准工作项，并设置 psmouse 的处理与断开、重连回调。
 *
 * @param[in,out] psmouse 已被 `hgpk_detect()` 识别为 HGPK 的设备
 * @return 0 表示激活成功；负的错误码表示内存申请或模式切换失败
 */
int  hgpk_init(struct psmouse *psmouse);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_OLPC` 时的空实现：模块加载阶段不做任何事
 */
static inline void hgpk_module_init(void) {}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_OLPC` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENODEV，表示当前内核未编译 HGPK 支持
 */
static inline int hgpk_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENODEV;
}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_OLPC` 时的空实现：激活恒失败
 *
 * @param[in] psmouse 目标 psmouse 设备，本桩不使用
 * @return 恒返回 -ENODEV，表示当前内核未编译 HGPK 支持
 */
static inline int hgpk_init(struct psmouse *psmouse)
{
    return -ENODEV;
}
#endif

#endif
