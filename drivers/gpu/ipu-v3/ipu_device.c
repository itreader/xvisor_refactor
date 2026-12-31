/**
 * @file drivers/gpu/ipu-v3/ipu_device.c
 * @brief 中文简要说明
 */
/*
 * Copyright 2008-2014 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * The code contained herein is licensed under the GNU General Public
 * License. You may obtain a copy of the GNU General Public License
 * Version 2 or later at the following locations:
 *
 * http://www.opensource.org/licenses/gpl-license.html
 * http://www.gnu.org/copyleft/gpl.html
 *
 * @file ipu_device.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief IPUv3 设备接口：任务队列管理、IPU/VDOA 资源仲裁与字符设备操作
 *
 * @note 自第 45 行起的 \#if 0 关闭了整个遗留任务层（含 fmt_to_bpp()、
 *       ipu_check_task()、ipu_queue_task() 以及字符设备 fops），当前实际
 *       参与编译的仅有 register_ipu_device() 与 unregister_ipu_device()。
 *
 * @ingroup IPU
 */

#include <vmm_device_driver.h>
#include <vmm_heap.h>
#include <vmm_mutex.h>

#include "ipu_param_mem.h"
#include "ipu_prv.h"
#include "ipu_regs.h"

#define IPU_PP_CH_VF        (IPU_TASK_ID_VF - 1)
#define IPU_PP_CH_PP        (IPU_TASK_ID_PP - 1)
#define MAX_PP_CH           (IPU_TASK_ID_MAX - 1)
#define VDOA_DEF_TIMEOUT_MS (HZ / 2)

struct ipu_channel_tabel {
    vmm_mutex_t lock;
    uint8_t     used[MXC_IPU_MAX_NUM][MAX_PP_CH];
    uint8_t     vdoa_used;
};

static vmm_class_t             *ipu_class = NULL;
static int                      max_ipu_no;
static struct ipu_channel_tabel ipu_ch_tbl;

#if 0
#include <linux/clk.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ipu-v3.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/time.h>
#include <linux/types.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include <asm/cacheflush.h>
#include <asm/outercache.h>

#include "vdoa.h"

#define CHECK_RETCODE(cont, str, err, label, ret)                                                                                                    \
    do {                                                                                                                                             \
        if (cont) {                                                                                                                                  \
            dev_err(                                                                                                                                 \
                t->dev,                                                                                                                              \
                "ERR:[0x%p]-no:0x%x " #str " ret:%d,"                                                                                                \
                "line:%d\n",                                                                                                                         \
                t, t->task_no, ret, __LINE__);                                                                                                       \
            if (ret != -EACCES) {                                                                                                                    \
                t->state = err;                                                                                                                      \
                goto label;                                                                                                                          \
            }                                                                                                                                        \
        }                                                                                                                                            \
    } while (0)

#define CHECK_RETCODE_CONT(cont, str, err, ret)                                                                                                      \
    do {                                                                                                                                             \
        if (cont) {                                                                                                                                  \
            dev_err(                                                                                                                                 \
                t->dev,                                                                                                                              \
                "ERR:[0x%p]-no:0x%x" #str " ret:%d,"                                                                                                 \
                "line:%d\n",                                                                                                                         \
                t, t->task_no, ret, __LINE__);                                                                                                       \
            if (ret != -EACCES) {                                                                                                                    \
                if (t->state == STATE_OK)                                                                                                            \
                    t->state = err;                                                                                                                  \
            }                                                                                                                                        \
        }                                                                                                                                            \
    } while (0)

#undef DBG_IPU_PERF
#ifdef DBG_IPU_PERF
#define CHECK_PERF(ts)                                                                                                                               \
    do {                                                                                                                                             \
        getnstimeofday(ts);                                                                                                                          \
    } while (0)

#define DECLARE_PERF_VAR                                                                                                                             \
    struct timespec ts_queue;                                                                                                                        \
    struct timespec ts_dotask;                                                                                                                       \
    struct timespec ts_waitirq;                                                                                                                      \
    struct timespec ts_sche;                                                                                                                         \
    struct timespec ts_rel;                                                                                                                          \
    struct timespec ts_frame

#define PRINT_TASK_STATISTICS                                                                                                                        \
    do {                                                                                                                                             \
        ts_queue   = timespec_sub(tsk->ts_dotask, tsk->ts_queue);                                                                                    \
        ts_dotask  = timespec_sub(tsk->ts_waitirq, tsk->ts_dotask);                                                                                  \
        ts_waitirq = timespec_sub(tsk->ts_inirq, tsk->ts_waitirq);                                                                                   \
        ts_sche    = timespec_sub(tsk->ts_wakeup, tsk->ts_inirq);                                                                                    \
        ts_rel     = timespec_sub(tsk->ts_rel, tsk->ts_wakeup);                                                                                      \
        ts_frame   = timespec_sub(tsk->ts_rel, tsk->ts_queue);                                                                                       \
        dev_dbg(                                                                                                                                     \
            tsk->dev,                                                                                                                                \
            "[0x%p] no-0x%x, ts_q:%ldus, ts_do:%ldus,"                                                                                               \
            "ts_waitirq:%ldus,ts_sche:%ldus, ts_rel:%ldus,"                                                                                          \
            "ts_frame: %ldus\n",                                                                                                                     \
            tsk, tsk->task_no, ts_queue.tv_nsec / NSEC_PER_USEC + ts_queue.tv_sec * USEC_PER_SEC,                                                    \
            ts_dotask.tv_nsec / NSEC_PER_USEC + ts_dotask.tv_sec * USEC_PER_SEC,                                                                     \
            ts_waitirq.tv_nsec / NSEC_PER_USEC + ts_waitirq.tv_sec * USEC_PER_SEC, ts_sche.tv_nsec / NSEC_PER_USEC + ts_sche.tv_sec * USEC_PER_SEC,  \
            ts_rel.tv_nsec / NSEC_PER_USEC + ts_rel.tv_sec * USEC_PER_SEC, ts_frame.tv_nsec / NSEC_PER_USEC + ts_frame.tv_sec * USEC_PER_SEC);       \
        if ((ts_frame.tv_nsec / NSEC_PER_USEC + ts_frame.tv_sec * USEC_PER_SEC) > 80000)                                                             \
            dev_dbg(tsk->dev, "ts_frame larger than 80ms [0x%p] no-0x%x.\n", tsk, tsk->task_no);                                                     \
    } while (0)
#else
#define CHECK_PERF(ts)
#define DECLARE_PERF_VAR
#define PRINT_TASK_STATISTICS
#endif

/* Strucutures and variables for exporting MXC IPU as device*/
typedef enum {
    STATE_OK = 0,
    STATE_QUEUE,
    STATE_IN_PROGRESS,
    STATE_ERR,
    STATE_TIMEOUT,
    STATE_RES_TIMEOUT,
    STATE_NO_IPU,
    STATE_NO_IRQ,
    STATE_IPU_BUSY,
    STATE_IRQ_FAIL,
    STATE_IRQ_TIMEOUT,
    STATE_ENABLE_CHAN_FAIL,
    STATE_DISABLE_CHAN_FAIL,
    STATE_SEL_BUF_FAIL,
    STATE_INIT_CHAN_FAIL,
    STATE_LINK_CHAN_FAIL,
    STATE_UNLINK_CHAN_FAIL,
    STATE_INIT_CHAN_BUF_FAIL,
    STATE_INIT_CHAN_BAND_FAIL,
    STATE_SYS_NO_MEM,
    STATE_VDOA_IRQ_TIMEOUT,
    STATE_VDOA_IRQ_FAIL,
    STATE_VDOA_TASK_FAIL,
} ipu_state_t;

enum {
    INPUT_CHAN_VDI_P = 1,
    INPUT_CHAN,
    INPUT_CHAN_VDI_N,
};

struct ipu_state_msg {
    int state;
    char *msg;
} state_msg[] = {
    {STATE_OK, "ok"},
    {STATE_QUEUE, "split queue"},
    {STATE_IN_PROGRESS, "split in progress"},
    {STATE_ERR, "error"},
    {STATE_TIMEOUT, "split task timeout"},
    {STATE_RES_TIMEOUT, "wait resource timeout"},
    {STATE_NO_IPU, "no ipu found"},
    {STATE_NO_IRQ, "no irq found for task"},
    {STATE_IPU_BUSY, "ipu busy"},
    {STATE_IRQ_FAIL, "request irq failed"},
    {STATE_IRQ_TIMEOUT, "wait for irq timeout"},
    {STATE_ENABLE_CHAN_FAIL, "ipu enable channel fail"},
    {STATE_DISABLE_CHAN_FAIL, "ipu disable channel fail"},
    {STATE_SEL_BUF_FAIL, "ipu select buf fail"},
    {STATE_INIT_CHAN_FAIL, "ipu init channel fail"},
    {STATE_LINK_CHAN_FAIL, "ipu link channel fail"},
    {STATE_UNLINK_CHAN_FAIL, "ipu unlink channel fail"},
    {STATE_INIT_CHAN_BUF_FAIL, "ipu init channel buffer fail"},
    {STATE_INIT_CHAN_BAND_FAIL, "ipu init channel band mode fail"},
    {STATE_SYS_NO_MEM, "sys no mem: -ENOMEM"},
    {STATE_VDOA_IRQ_TIMEOUT, "wait for vdoa irq timeout"},
    {STATE_VDOA_IRQ_FAIL, "vdoa irq fail"},
    {STATE_VDOA_TASK_FAIL, "vdoa task fail"},
};

struct stripe_setting {
    uint32_t iw;
    uint32_t ih;
    uint32_t ow;
    uint32_t oh;
    uint32_t outh_resize_ratio;
    uint32_t outv_resize_ratio;
    uint32_t i_left_pos;
    uint32_t i_right_pos;
    uint32_t i_top_pos;
    uint32_t i_bottom_pos;
    uint32_t o_left_pos;
    uint32_t o_right_pos;
    uint32_t o_top_pos;
    uint32_t o_bottom_pos;
    uint32_t rl_split_line;
    uint32_t ud_split_line;
};

struct task_set {
#define NULL_MODE                0x0
#define IC_MODE                  0x1
#define ROT_MODE                 0x2
#define VDI_MODE                 0x4
#define IPU_PREPROCESS_MODE_MASK (IC_MODE | ROT_MODE | VDI_MODE)
    /* VDOA_MODE means this task use vdoa, and VDOA has two modes:
     * BAND MODE and non-BAND MODE. Non-band mode will do transfer data
     * to memory. BAND mode needs hareware sync with IPU, it is used default
     * if connected to VDIC.
     */
#define VDOA_MODE                0x8
#define VDOA_BAND_MODE           0x10
    uint8_t mode;
#define IC_VF                    0x1
#define IC_PP                    0x2
#define ROT_VF                   0x4
#define ROT_PP                   0x8
#define VDI_VF                   0x10
#define VDOA_ONLY                0x20
    uint8_t task;
#define NO_SPLIT                 0x0
#define RL_SPLIT                 0x1
#define UD_SPLIT                 0x2
#define LEFT_STRIPE              0x1
#define RIGHT_STRIPE             0x2
#define UP_STRIPE                0x4
#define DOWN_STRIPE              0x8
#define SPLIT_MASK               0xF
    uint8_t split_mode;
    uint8_t band_lines;
    ipu_channel_t ic_chan;
    ipu_channel_t rot_chan;
    ipu_channel_t vdi_ic_p_chan;
    ipu_channel_t vdi_ic_n_chan;

    uint32_t i_off;
    uint32_t i_uoff;
    uint32_t i_voff;
    uint32_t istride;

    uint32_t ov_off;
    uint32_t ov_uoff;
    uint32_t ov_voff;
    uint32_t ovstride;

    uint32_t ov_alpha_off;
    uint32_t ov_alpha_stride;

    uint32_t o_off;
    uint32_t o_uoff;
    uint32_t o_voff;
    uint32_t ostride;

    uint32_t r_fmt;
    uint32_t r_width;
    uint32_t r_height;
    uint32_t r_stride;
    dma_addr_t r_paddr;

    struct stripe_setting sp_setting;
};

struct ipu_split_task {
    struct ipu_task task;
    struct ipu_task_entry *parent_task;
    struct ipu_task_entry *child_task;
    uint32_t task_no;
};

struct ipu_task_entry {
    struct ipu_input input;
    struct ipu_output output;

    bool overlay_en;
    struct ipu_overlay overlay;
#define DEF_TIMEOUT_MS           1000
#define DEF_DELAY_MS             20
    int timeout;
    int irq;

    uint8_t task_id;
    uint8_t ipu_id;
    uint8_t task_in_list;
    uint8_t split_done;
    struct mutex split_lock;
    struct mutex vdic_lock;
    wait_queue_head_t split_waitq;

    list_head_t node;
    list_head_t split_list;
    struct ipu_soc *ipu;
    struct device *dev;
    struct task_set set;
    wait_queue_head_t task_waitq;
    struct completion irq_comp;
    struct kref refcount;
    ipu_state_t state;
    uint32_t task_no;
    atomic_t done;
    atomic_t res_free;
    atomic_t res_get;

    struct ipu_task_entry *parent;
    char *vditmpbuf[2];
    uint32_t old_save_lines;
    uint32_t old_size;
    bool buf1filled;
    bool buf0filled;

    vdoa_handle_t vdoa_handle;
    struct vdoa_output_mem {
        void *vaddr;
        dma_addr_t paddr;
        int size;
    } vdoa_dma;

#ifdef DBG_IPU_PERF
    struct timespec ts_queue;
    struct timespec ts_dotask;
    struct timespec ts_waitirq;
    struct timespec ts_inirq;
    struct timespec ts_wakeup;
    struct timespec ts_rel;
#endif
};

struct ipu_thread_data {
    struct ipu_soc *ipu;
    uint32_t    id;
    uint32_t    is_vdoa;
};

struct ipu_alloc_list {
    list_head_t list;
    dma_addr_t phy_addr;
    void *cpu_addr;
    uint32_t size;
    void *file_index;
};

static LIST_HEAD(ipu_alloc_list);
static DEFINE_MUTEX(ipu_alloc_lock);
static LIST_HEAD(ipu_task_list);
static DEFINE_SPINLOCK(ipu_task_list_lock);
static DECLARE_WAIT_QUEUE_HEAD(thread_waitq);
static DECLARE_WAIT_QUEUE_HEAD(res_waitq);
static atomic_t req_cnt;
static atomic_t file_index = ATOMIC_INIT(1);
static int major;
static int thread_id;
static atomic_t frame_no;
static struct device *ipu_dev;
static int debug;
module_param(debug, int, 0600);
#ifdef DBG_IPU_PERF
static struct timespec ts_frame_max;
static uint32_t ts_frame_avg;
static atomic_t frame_cnt;
#endif

/**
 * @brief 判断任务是否需要按三场方式做 VDI 去隔行
 *
 * @details 条件为任务模式含 VDI_MODE 且输入运动模式不是 HIGH_MOTION。
 *          低/中运动时 VDI 需要前一帧、当前帧、后一帧共三个场；
 *          高运动时只做简单的两场插值，后续缓冲区分配与通道选择也随之不同。
 *
 * @param[in] t 任务条目
 *
 * @return 需要三场处理返回 true，否则返回 false
 */

static bool deinterlace_3_field(struct ipu_task_entry *t)
{
    return ((t->set.mode & VDI_MODE) &&
            (t->input.deinterlace.motion != HIGH_MOTION));
}

/**
 * @brief 计算 tiled NV12 隔行输入中单个场的缓冲区大小
 *
 * @details 以输入宽度和输入高度的一半（场高）调用 TILED_NV12_FRAME_SIZE
 *          得到大小，并按页对齐，以满足 VPU 硬件对输出缓冲区的对齐要求。
 *
 * @param[in] t 任务条目，读取 input.width 与 input.height
 *
 * @return 页对齐后的单场缓冲区字节数
 */

static uint32_t tiled_filed_size(struct ipu_task_entry *t)
{
    uint32_t field_size;

    /* note: page_align is required by VPU hw ouput buffer */
    field_size = TILED_NV12_FRAME_SIZE(t->input.width, t->input.height/2);
    return field_size;
}

/**
 * @brief 判断任务是否只需 IPU 预处理通道（IC 或 VDI）
 *
 * @details 先用 IPU_PREPROCESS_MODE_MASK 取出 IC/ROT/VDI 三位，再判断结果
 *          是否恰为 IC_MODE 或 VDI_MODE，即不含 ROT_MODE。
 *
 * @param[in] mode task_set.mode 位掩码
 *
 * @return 仅 IC/VDI 模式返回 true，否则返回 false
 */

static bool only_ic(uint8_t mode)
{
    mode = mode & IPU_PREPROCESS_MODE_MASK;
    return ((mode == IC_MODE) || (mode == VDI_MODE));
}

/**
 * @brief 判断任务是否只需旋转通道
 *
 * @details 屏蔽预处理模式位后判断是否恰为 ROT_MODE。
 *
 * @param[in] mode task_set.mode 位掩码
 *
 * @return 仅旋转模式返回 true，否则返回 false
 */

static bool only_rot(uint8_t mode)
{
    mode = mode & IPU_PREPROCESS_MODE_MASK;
    return (mode == ROT_MODE);
}

/**
 * @brief 判断任务是否需要 IC/VDI 与旋转通道级联
 *
 * @details 屏蔽预处理模式位后判断是否为 IC_MODE|ROT_MODE 或
 *          VDI_MODE|ROT_MODE。
 *
 * @param[in] mode task_set.mode 位掩码
 *
 * @return 需要级联返回 true，否则返回 false
 */

static bool ic_and_rot(uint8_t mode)
{
    mode = mode & IPU_PREPROCESS_MODE_MASK;
    return ((mode == (IC_MODE | ROT_MODE)) ||
            (mode == (VDI_MODE | ROT_MODE)));
}

/**
 * @brief 判断任务是否需要拆分或本身即为拆分出的子任务
 *
 * @details 父任务由 split_mode 不为 NO_SPLIT 判定；子任务的 task_no
 *          低 4 位记录条带类型（左右/上下），非零即说明是拆分产生的子任务。
 *
 * @param[in] t 任务条目
 *
 * @return 需要拆分或为拆分子任务时返回 true，否则返回 false
 */

static bool need_split(struct ipu_task_entry *t)
{
    return ((t->set.split_mode != NO_SPLIT) || (t->task_no & SPLIT_MASK));
}

/**
 * @brief 查询像素格式的平均每像素位数
 *
 * @details 16 位：RGB565、YUYV/UYVY、YUV422P/YVU422P；24 位：RGB/BGR24、
 *          YUV444 与 YUV444P；32 位：各 32 位 RGB 格式；12 位：
 *          YUV420P/YVU420P/YUV420P2/NV12。未列出的格式（含 tiled 格式与
 *          GENERIC）按 8 位处理。
 *
 * @param[in] pixelformat IPU 像素格式编码
 *
 * @return 平均每像素位数
 *
 * @note 未识别格式返回 8 而非报错，调用者需自行保证格式合法。
 *       属代码现状，本批仅登记不改。
 */

uint32_t fmt_to_bpp(uint32_t pixelformat)
{
    uint32_t bpp;

    switch (pixelformat) {
    case IPU_PIX_FMT_RGB565:

    /*interleaved 422*/
    case IPU_PIX_FMT_YUYV:
    case IPU_PIX_FMT_UYVY:

    /*non-interleaved 422*/
    case IPU_PIX_FMT_YUV422P:
    case IPU_PIX_FMT_YVU422P:
        bpp = 16;
        break;

    case IPU_PIX_FMT_BGR24:
    case IPU_PIX_FMT_RGB24:
    case IPU_PIX_FMT_YUV444:
    case IPU_PIX_FMT_YUV444P:
        bpp = 24;
        break;

    case IPU_PIX_FMT_BGR32:
    case IPU_PIX_FMT_BGRA32:
    case IPU_PIX_FMT_RGB32:
    case IPU_PIX_FMT_RGBA32:
    case IPU_PIX_FMT_ABGR32:
        bpp = 32;
        break;

    /*non-interleaved 420*/
    case IPU_PIX_FMT_YUV420P:
    case IPU_PIX_FMT_YVU420P:
    case IPU_PIX_FMT_YUV420P2:
    case IPU_PIX_FMT_NV12:
        bpp = 12;
        break;

    default:
        bpp = 8;
        break;
    }

    return bpp;
}
EXPORT_SYMBOL_GPL(fmt_to_bpp);

/**
 * @brief 判断像素格式所属的色彩空间
 *
 * @details RGB 类格式归为 RGB_CS；YUV 类格式（含 tiled NV12/NV12F）
 *          归为 YUV_CS；其余返回 NULL_CS。
 *
 * @param[in] fmt IPU 像素格式编码
 *
 * @return RGB_CS、YUV_CS 或 NULL_CS
 */

cs_t colorspaceofpixel(int fmt)
{
    switch (fmt) {
    case IPU_PIX_FMT_RGB565:
    case IPU_PIX_FMT_BGR24:
    case IPU_PIX_FMT_RGB24:
    case IPU_PIX_FMT_BGRA32:
    case IPU_PIX_FMT_BGR32:
    case IPU_PIX_FMT_RGBA32:
    case IPU_PIX_FMT_RGB32:
    case IPU_PIX_FMT_ABGR32:
        return RGB_CS;
        break;

    case IPU_PIX_FMT_UYVY:
    case IPU_PIX_FMT_YUYV:
    case IPU_PIX_FMT_YUV420P2:
    case IPU_PIX_FMT_YUV420P:
    case IPU_PIX_FMT_YVU420P:
    case IPU_PIX_FMT_YVU422P:
    case IPU_PIX_FMT_YUV422P:
    case IPU_PIX_FMT_YUV444:
    case IPU_PIX_FMT_YUV444P:
    case IPU_PIX_FMT_NV12:
    case IPU_PIX_FMT_TILED_NV12:
    case IPU_PIX_FMT_TILED_NV12F:
        return YUV_CS;
        break;

    default:
        return NULL_CS;
    }
}
EXPORT_SYMBOL_GPL(colorspaceofpixel);

/**
 * @brief 判断输入输出格式之间是否需要色彩空间转换
 *
 * @details 先分别取得两种格式的色彩空间：任一无法识别时返回 -1；
 *          两者不同返回 1；相同返回 0。check_task() 依据返回值决定
 *          是否置位 IC_MODE。
 *
 * @param[in] ifmt 输入像素格式
 * @param[in] ofmt 输出像素格式
 *
 * @return -1 表示格式未知，1 表示需要 CSC，0 表示不需要
 */

int need_csc(int ifmt, int ofmt)
{
    cs_t ics, ocs;

    ics = colorspaceofpixel(ifmt);
    ocs = colorspaceofpixel(ofmt);

    if ((ics == NULL_CS) || (ocs == NULL_CS))
        return -1;
    else if (ics != ocs)
        return 1;

    return 0;
}
EXPORT_SYMBOL_GPL(need_csc);

/**
 * @brief 查询 SoC 允许的最大输入宽度
 *
 * @details 经 VDOA 通路的输入上限为 8192 像素，直接经 IPU 的输入为 4096。
 *
 * @param[in] is_vdoa 非 0 表示输入经 VDOA 通道
 *
 * @return 最大输入宽度（像素）
 */

static int soc_max_in_width(uint32_t is_vdoa)
{
    return is_vdoa ? 8192 : 4096;
}

/**
 * @brief 查询 VDI 通道允许的最大输入宽度
 *
 * @return IPU_MAX_VDI_IN_WIDTH（像素）
 */

static int soc_max_vdi_in_width(void)
{
    return IPU_MAX_VDI_IN_WIDTH;
}
/**
 * @brief 查询 SoC 允许的最大输入高度
 *
 * @return 4096（像素）
 */

static int soc_max_in_height(void)
{
    return 4096;
}

/**
 * @brief 查询单个输出条带的最大宽度
 *
 * @details 注释给出的典型值为 mx51/mx53/mx6q 上的 1024。输出宽于该值时
 *          check_task() 会启用左右拆分。
 *
 * @return 最大输出宽度（像素）
 */

static int soc_max_out_width(void)
{
    /* mx51/mx53/mx6q is 1024*/
    return 1024;
}

/**
 * @brief 查询单个输出条带的最大高度
 *
 * @details 注释给出的典型值为 mx51/mx53/mx6q 上的 1024。输出高于该值时
 *          check_task() 会启用上下拆分。
 *
 * @return 最大输出高度（像素）
 */

static int soc_max_out_height(void)
{
    /* mx51/mx53/mx6q is 1024*/
    return 1024;
}

/**
 * @brief 按模块参数 debug 打印任务的全部参数
 *
 * @details debug 为 0 时立即返回。打印输入/输出的格式、整体尺寸、裁剪矩形、
 *          缓冲区物理地址以及各通道偏移与跨度；去隔行使能时额外打印
 *          paddr_n（低/中运动）或提示高运动；叠加使能时打印叠加层参数、
 *          局部 alpha 缓冲或全局 alpha 值、colorkey 值；最后打印
 *          task_id、mode 掩码与 task_no。仅用于调试，不修改任务状态。
 *
 * @param[in] t 任务条目
 */

static void dump_task_info(struct ipu_task_entry *t)
{
    if (!debug)
        return;

    dev_dbg(t->dev, "[0x%p]input:\n", (void *)t);
    dev_dbg(t->dev, "[0x%p]\tformat = 0x%x\n", (void *)t, t->input.format);
    dev_dbg(t->dev, "[0x%p]\twidth = %d\n", (void *)t, t->input.width);
    dev_dbg(t->dev, "[0x%p]\theight = %d\n", (void *)t, t->input.height);
    dev_dbg(t->dev, "[0x%p]\tcrop.w = %d\n", (void *)t, t->input.crop.w);
    dev_dbg(t->dev, "[0x%p]\tcrop.h = %d\n", (void *)t, t->input.crop.h);
    dev_dbg(t->dev, "[0x%p]\tcrop.pos.x = %d\n",
            (void *)t, t->input.crop.pos.x);
    dev_dbg(t->dev, "[0x%p]\tcrop.pos.y = %d\n",
            (void *)t, t->input.crop.pos.y);
    dev_dbg(t->dev, "[0x%p]input buffer:\n", (void *)t);
    dev_dbg(t->dev, "[0x%p]\tpaddr = 0x%x\n", (void *)t, t->input.paddr);
    dev_dbg(t->dev, "[0x%p]\ti_off = 0x%x\n", (void *)t, t->set.i_off);
    dev_dbg(t->dev, "[0x%p]\ti_uoff = 0x%x\n", (void *)t, t->set.i_uoff);
    dev_dbg(t->dev, "[0x%p]\ti_voff = 0x%x\n", (void *)t, t->set.i_voff);
    dev_dbg(t->dev, "[0x%p]\tistride = %d\n", (void *)t, t->set.istride);

    if (t->input.deinterlace.enable) {
        dev_dbg(t->dev, "[0x%p]deinterlace enabled with:\n", (void *)t);

        if (t->input.deinterlace.motion != HIGH_MOTION) {
            dev_dbg(t->dev, "[0x%p]\tlow/medium motion\n", (void *)t);
            dev_dbg(t->dev, "[0x%p]\tpaddr_n = 0x%x\n",
                    (void *)t, t->input.paddr_n);
        } else
            dev_dbg(t->dev, "[0x%p]\thigh motion\n", (void *)t);
    }

    dev_dbg(t->dev, "[0x%p]output:\n", (void *)t);
    dev_dbg(t->dev, "[0x%p]\tformat = 0x%x\n", (void *)t, t->output.format);
    dev_dbg(t->dev, "[0x%p]\twidth = %d\n", (void *)t, t->output.width);
    dev_dbg(t->dev, "[0x%p]\theight = %d\n", (void *)t, t->output.height);
    dev_dbg(t->dev, "[0x%p]\tcrop.w = %d\n", (void *)t, t->output.crop.w);
    dev_dbg(t->dev, "[0x%p]\tcrop.h = %d\n", (void *)t, t->output.crop.h);
    dev_dbg(t->dev, "[0x%p]\tcrop.pos.x = %d\n",
            (void *)t, t->output.crop.pos.x);
    dev_dbg(t->dev, "[0x%p]\tcrop.pos.y = %d\n",
            (void *)t, t->output.crop.pos.y);
    dev_dbg(t->dev, "[0x%p]\trotate = %d\n", (void *)t, t->output.rotate);
    dev_dbg(t->dev, "[0x%p]output buffer:\n", (void *)t);
    dev_dbg(t->dev, "[0x%p]\tpaddr = 0x%x\n", (void *)t, t->output.paddr);
    dev_dbg(t->dev, "[0x%p]\to_off = 0x%x\n", (void *)t, t->set.o_off);
    dev_dbg(t->dev, "[0x%p]\to_uoff = 0x%x\n", (void *)t, t->set.o_uoff);
    dev_dbg(t->dev, "[0x%p]\to_voff = 0x%x\n", (void *)t, t->set.o_voff);
    dev_dbg(t->dev, "[0x%p]\tostride = %d\n", (void *)t, t->set.ostride);

    if (t->overlay_en) {
        dev_dbg(t->dev, "[0x%p]overlay:\n", (void *)t);
        dev_dbg(t->dev, "[0x%p]\tformat = 0x%x\n",
                (void *)t, t->overlay.format);
        dev_dbg(t->dev, "[0x%p]\twidth = %d\n",
                (void *)t, t->overlay.width);
        dev_dbg(t->dev, "[0x%p]\theight = %d\n",
                (void *)t, t->overlay.height);
        dev_dbg(t->dev, "[0x%p]\tcrop.w = %d\n",
                (void *)t, t->overlay.crop.w);
        dev_dbg(t->dev, "[0x%p]\tcrop.h = %d\n",
                (void *)t, t->overlay.crop.h);
        dev_dbg(t->dev, "[0x%p]\tcrop.pos.x = %d\n",
                (void *)t, t->overlay.crop.pos.x);
        dev_dbg(t->dev, "[0x%p]\tcrop.pos.y = %d\n",
                (void *)t, t->overlay.crop.pos.y);
        dev_dbg(t->dev, "[0x%p]overlay buffer:\n", (void *)t);
        dev_dbg(t->dev, "[0x%p]\tpaddr = 0x%x\n",
                (void *)t, t->overlay.paddr);
        dev_dbg(t->dev, "[0x%p]\tov_off = 0x%x\n",
                (void *)t, t->set.ov_off);
        dev_dbg(t->dev, "[0x%p]\tov_uoff = 0x%x\n",
                (void *)t, t->set.ov_uoff);
        dev_dbg(t->dev, "[0x%p]\tov_voff = 0x%x\n",
                (void *)t, t->set.ov_voff);
        dev_dbg(t->dev, "[0x%p]\tovstride = %d\n",
                (void *)t, t->set.ovstride);

        if (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL) {
            dev_dbg(t->dev, "[0x%p]local alpha enabled with:\n",
                    (void *)t);
            dev_dbg(t->dev, "[0x%p]\tpaddr = 0x%x\n",
                    (void *)t, t->overlay.alpha.loc_alp_paddr);
            dev_dbg(t->dev, "[0x%p]\tov_alpha_off = 0x%x\n",
                    (void *)t, t->set.ov_alpha_off);
            dev_dbg(t->dev, "[0x%p]\tov_alpha_stride = %d\n",
                    (void *)t, t->set.ov_alpha_stride);
        } else
            dev_dbg(t->dev, "[0x%p]globle alpha enabled with value 0x%x\n",
                    (void *)t, t->overlay.alpha.gvalue);

        if (t->overlay.colorkey.enable)
            dev_dbg(t->dev, "[0x%p]colorkey enabled with value 0x%x\n",
                    (void *)t, t->overlay.colorkey.value);
    }

    dev_dbg(t->dev, "[0x%p]want task_id = %d\n", (void *)t, t->task_id);
    dev_dbg(t->dev, "[0x%p]want task mode is 0x%x\n",
            (void *)t, t->set.mode);
    dev_dbg(t->dev, "[0x%p]\tIC_MODE = 0x%x\n", (void *)t, IC_MODE);
    dev_dbg(t->dev, "[0x%p]\tROT_MODE = 0x%x\n", (void *)t, ROT_MODE);
    dev_dbg(t->dev, "[0x%p]\tVDI_MODE = 0x%x\n", (void *)t, VDI_MODE);
    dev_dbg(t->dev, "[0x%p]\tTask_no = 0x%x\n\n\n", (void *)t, t->task_no);
}

/**
 * @brief 打印任务检查错误码对应的可读原因
 *
 * @details 覆盖 IPU_CHECK_ERR_INPUT_CROP 至 IPU_CHECK_ERR_H_DOWNSIZE_OVER
 *          之间的各错误码；未列出的错误码不输出任何内容。
 *
 * @param[in] dev 用于输出的设备
 * @param[in] err check_task() 返回的错误码
 */

static void dump_check_err(struct device *dev, int err)
{
    switch (err) {
    case IPU_CHECK_ERR_INPUT_CROP:
        dev_err(dev, "input crop setting error\n");
        break;

    case IPU_CHECK_ERR_OUTPUT_CROP:
        dev_err(dev, "output crop setting error\n");
        break;

    case IPU_CHECK_ERR_OVERLAY_CROP:
        dev_err(dev, "overlay crop setting error\n");
        break;

    case IPU_CHECK_ERR_INPUT_OVER_LIMIT:
        dev_err(dev, "input over limitation\n");
        break;

    case IPU_CHECK_ERR_OVERLAY_WITH_VDI:
        dev_err(dev, "do not support overlay with deinterlace\n");
        break;

    case IPU_CHECK_ERR_OV_OUT_NO_FIT:
        dev_err(dev,
                "width/height of overlay and ic output should be same\n");
        break;

    case IPU_CHECK_ERR_PROC_NO_NEED:
        dev_err(dev, "no ipu processing need\n");
        break;

    case IPU_CHECK_ERR_SPLIT_INPUTW_OVER:
        dev_err(dev, "split mode input width overflow\n");
        break;

    case IPU_CHECK_ERR_SPLIT_INPUTH_OVER:
        dev_err(dev, "split mode input height overflow\n");
        break;

    case IPU_CHECK_ERR_SPLIT_OUTPUTW_OVER:
        dev_err(dev, "split mode output width overflow\n");
        break;

    case IPU_CHECK_ERR_SPLIT_OUTPUTH_OVER:
        dev_err(dev, "split mode output height overflow\n");
        break;

    case IPU_CHECK_ERR_SPLIT_WITH_ROT:
        dev_err(dev, "not support split mode with rotation\n");
        break;

    case IPU_CHECK_ERR_W_DOWNSIZE_OVER:
        dev_err(dev, "horizontal downsizing ratio overflow\n");
        break;

    case IPU_CHECK_ERR_H_DOWNSIZE_OVER:
        dev_err(dev, "vertical downsizing ratio overflow\n");
        break;

    default:
        break;
    }
}

/**
 * @brief 打印任务检查产生的警告位
 *
 * @details 逐位检查输入、输出、叠加层的 U/V 偏移是否 8 字节对齐，
 *          任一不对齐即输出一条警告。
 *
 * @param[in] dev 用于输出的设备
 * @param[in] warn check_task() 返回的 IPU_CHECK_WARN_* 位掩码
 */

static void dump_check_warn(struct device *dev, int warn)
{
    if (warn & IPU_CHECK_WARN_INPUT_OFFS_NOT8ALIGN)
        dev_warn(dev, "input u/v offset not 8 align\n");

    if (warn & IPU_CHECK_WARN_OUTPUT_OFFS_NOT8ALIGN)
        dev_warn(dev, "output u/v offset not 8 align\n");

    if (warn & IPU_CHECK_WARN_OVERLAY_OFFS_NOT8ALIGN)
        dev_warn(dev, "overlay u/v offset not 8 align\n");
}

/**
 * @brief 校验并补全裁剪矩形
 *
 * @details 宽或高为 0 时直接报错。tiled NV12/NV12F 格式要求裁剪宽高与
 *          起始坐标都按 MB 对齐（IPU_PIX_FMT_TILED_NV12_MBALIGN），且
 *          裁剪范围不得超出画面；裁剪宽高均为 0 时表示取整帧，此时把
 *          起始坐标清零、宽高置为整帧并再次检查对齐。
 *          其他格式允许右/下边界超出画面 16 像素的余量，随后把宽高
 *          向下截断为 8 的整数倍。最终宽或高为 0 视为非法。
 *
 * @param[in,out] crop 待校验的裁剪矩形，必要时被补全或向下取整
 * @param[in] width 缓冲区宽度（像素）
 * @param[in] height 缓冲区高度（像素）
 * @param[in] fmt 像素格式
 *
 * @return 成功返回 0，参数非法返回 -EINVAL
 */

static int set_crop(struct ipu_crop *crop, int width, int height, int fmt)
{
    if ((width == 0) || (height == 0)) {
        pr_err("Invalid param: width=%d, height=%d\n", width, height);
        return -EINVAL;
    }

    if ((IPU_PIX_FMT_TILED_NV12 == fmt) ||
            (IPU_PIX_FMT_TILED_NV12F == fmt)) {
        if (crop->w || crop->h) {
            if (((crop->w + crop->pos.x) > width)
                    || ((crop->h + crop->pos.y) > height)
                    || (0 != (crop->w % IPU_PIX_FMT_TILED_NV12_MBALIGN))
                    || (0 != (crop->h % IPU_PIX_FMT_TILED_NV12_MBALIGN))
                    || (0 != (crop->pos.x % IPU_PIX_FMT_TILED_NV12_MBALIGN))
                    || (0 != (crop->pos.y % IPU_PIX_FMT_TILED_NV12_MBALIGN))
               ) {
                pr_err("set_crop error MB align.\n");
                return -EINVAL;
            }
        } else {
            crop->pos.x = 0;
            crop->pos.y = 0;
            crop->w = width;
            crop->h = height;

            if ((0 != (crop->w % IPU_PIX_FMT_TILED_NV12_MBALIGN))
                    || (0 != (crop->h % IPU_PIX_FMT_TILED_NV12_MBALIGN))) {
                pr_err("set_crop error w/h MB align.\n");
                return -EINVAL;
            }
        }
    } else {
        if (crop->w || crop->h) {
            if (((crop->w + crop->pos.x) > (width + 16))
                    || ((crop->h + crop->pos.y) > height + 16)) {
                pr_err("set_crop error exceeds width/height.\n");
                return -EINVAL;
            }
        } else {
            crop->pos.x = 0;
            crop->pos.y = 0;
            crop->w = width;
            crop->h = height;
        }

        crop->w -= crop->w%8;
        crop->h -= crop->h%8;
    }

    if ((crop->w == 0) || (crop->h == 0)) {
        pr_err("Invalid crop param: crop.w=%d, crop.h=%d\n",
               crop->w, crop->h);
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 根据裁剪起点计算各分量偏移与行跨度
 *
 * @details off 为裁剪起点相对缓冲区首地址的偏移；uoff/voff 为色度分量
 *          相对同一首地址的偏移（分平面格式按整帧平面排布计算，NV12 的
 *          色度平面紧跟在亮度平面之后，故只有 uoff）；stride 统一取
 *          宽度乘以该格式的每像素字节数。
 *          tiled NV12 按 16x16 宏块排布，偏移为行号乘跨度加宏块序号乘
 *          宏块内像素数；tiled NV12F 为隔行变体，宏块内像素数减半。
 *          未识别的格式按打包格式处理，偏移乘以每像素字节数。
 *
 * @param[in] fmt 像素格式
 * @param[in] width 缓冲区宽度（像素）
 * @param[in] height 缓冲区高度（像素）
 * @param[in] pos_x 裁剪起始 X 坐标
 * @param[in] pos_y 裁剪起始 Y 坐标
 * @param[out] off 亮度/打包数据偏移
 * @param[out] uoff U（Cb）分量偏移
 * @param[out] voff V（Cr）分量偏移，NV12 不写该值
 * @param[out] stride 行跨度（字节）
 */

static void update_offset(uint32_t fmt,
                          uint32_t width, uint32_t height,
                          uint32_t pos_x, uint32_t pos_y,
                          int *off, int *uoff, int *voff, int *stride)
{
    /* NOTE: u v offset should based on start point of off*/
    switch (fmt) {
    case IPU_PIX_FMT_YUV420P2:
    case IPU_PIX_FMT_YUV420P:
        *off = pos_y * width + pos_x;
        *uoff = (width * (height - pos_y) - pos_x)
                + (width/2) * (pos_y/2) + pos_x/2;
        /* In case height is odd, round up to even */
        *voff = *uoff + (width/2) * ((height+1)/2);
        break;

    case IPU_PIX_FMT_YVU420P:
        *off = pos_y * width + pos_x;
        *voff = (width * (height - pos_y) - pos_x)
                + (width/2) * (pos_y/2) + pos_x/2;
        /* In case height is odd, round up to even */
        *uoff = *voff + (width/2) * ((height+1)/2);
        break;

    case IPU_PIX_FMT_YVU422P:
        *off = pos_y * width + pos_x;
        *voff = (width * (height - pos_y) - pos_x)
                + (width/2) * pos_y + pos_x/2;
        *uoff = *voff + (width/2) * height;
        break;

    case IPU_PIX_FMT_YUV422P:
        *off = pos_y * width + pos_x;
        *uoff = (width * (height - pos_y) - pos_x)
                + (width/2) * pos_y + pos_x/2;
        *voff = *uoff + (width/2) * height;
        break;

    case IPU_PIX_FMT_YUV444P:
        *off = pos_y * width + pos_x;
        *uoff = width * height;
        *voff = width * height * 2;
        break;

    case IPU_PIX_FMT_NV12:
        *off = pos_y * width + pos_x;
        *uoff = (width * (height - pos_y) - pos_x)
                + width * (pos_y/2) + pos_x;
        break;

    case IPU_PIX_FMT_TILED_NV12:
        /*
         * tiled format, progressive:
         * assuming that line is aligned with MB height (aligned to 16)
         * offset = line * stride + (pixel / MB_width) * pixels_in_MB
         * = line * stride + (pixel / 16) * 256
         * = line * stride + pixel * 16
         */
        *off = pos_y * width + (pos_x << 4);
        *uoff = ALIGN(width * height, SZ_4K) + (*off >> 1) - *off;
        break;

    case IPU_PIX_FMT_TILED_NV12F:
        /*
         * tiled format, interlaced:
         * same as above, only number of pixels in MB is 128,
         * instead of 256
         */
        *off = (pos_y >> 1) * width + (pos_x << 3);
        *uoff = ALIGN(width * height/2, SZ_4K) + (*off >> 1) - *off;
        break;

    default:
        *off = (pos_y * width + pos_x) * fmt_to_bpp(fmt)/8;
        break;
    }

    *stride = width * bytes_per_pixel(fmt);
}

/**
 * @brief 计算拆分条带的输入/输出尺寸、位置与缩放比
 *
 * @details 旋转角度达到 90 度及以上时直接返回 IPU_CHECK_ERR_SPLIT_WITH_ROT。
 *          左右拆分时调用 ipu_calc_stripes_sizes() 计算等宽条带，单条带
 *          宽度上限在 VDI 拆分时取 soc_max_vdi_in_width()，否则取
 *          soc_max_out_width()，随后校验输入条带不超过原宽加 16、输出条带
 *          不超过原宽或单条带上限、且输出条带缩放比不超过 8 倍。
 *          上下拆分同理，以高度为输入、上限取 soc_max_out_height() 并置
 *          垂直标志。非拆分方向则整帧作为一个条带、缩放比置 0。
 *
 * @param[in] t 任务条目，结果写入 set.sp_setting
 * @param[in] vdi_split 非 0 表示本次拆分是因 VDI 输入超宽而触发
 *
 * @return IPU_CHECK_OK 表示成功，否则返回正的 IPU_CHECK_ERR_* 错误码
 */

static int update_split_setting(struct ipu_task_entry *t, bool vdi_split)
{
    struct stripe_param left_stripe;
    struct stripe_param right_stripe;
    struct stripe_param up_stripe;
    struct stripe_param down_stripe;
    uint32_t iw, ih, ow, oh;
    uint32_t max_width;
    int ret;

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT)
        return IPU_CHECK_ERR_SPLIT_WITH_ROT;

    iw = t->input.crop.w;
    ih = t->input.crop.h;

    ow = t->output.crop.w;
    oh = t->output.crop.h;

    memset(&left_stripe, 0, sizeof(left_stripe));
    memset(&right_stripe, 0, sizeof(right_stripe));
    memset(&up_stripe, 0, sizeof(up_stripe));
    memset(&down_stripe, 0, sizeof(down_stripe));

    if (t->set.split_mode & RL_SPLIT) {
        /*
         * We do want equal strips: initialize stripes in case
         * calc_stripes returns before actually doing the calculation
         */
        left_stripe.input_width = iw / 2;
        left_stripe.output_width = ow / 2;
        right_stripe.input_column = iw / 2;
        right_stripe.output_column = ow / 2;

        if (vdi_split)
            max_width = soc_max_vdi_in_width();
        else
            max_width = soc_max_out_width();

        ret = ipu_calc_stripes_sizes(iw,
                                     ow,
                                     max_width,
                                     (((uint64_t)1) << 32), /* 32bit for fractional*/
                                     1, /* equal stripes */
                                     t->input.format,
                                     t->output.format,
                                     &left_stripe,
                                     &right_stripe);

        if (ret < 0)
            return IPU_CHECK_ERR_W_DOWNSIZE_OVER;
        else if (ret)
            dev_dbg(t->dev, "Warn: no:0x%x,calc_stripes ret:%d\n",
                    t->task_no, ret);

        t->set.sp_setting.iw = left_stripe.input_width;
        t->set.sp_setting.ow = left_stripe.output_width;
        t->set.sp_setting.outh_resize_ratio = left_stripe.irr;
        t->set.sp_setting.i_left_pos = left_stripe.input_column;
        t->set.sp_setting.o_left_pos = left_stripe.output_column;
        t->set.sp_setting.i_right_pos = right_stripe.input_column;
        t->set.sp_setting.o_right_pos = right_stripe.output_column;
    } else {
        t->set.sp_setting.iw = iw;
        t->set.sp_setting.ow = ow;
        t->set.sp_setting.outh_resize_ratio = 0;
        t->set.sp_setting.i_left_pos = 0;
        t->set.sp_setting.o_left_pos = 0;
        t->set.sp_setting.i_right_pos = 0;
        t->set.sp_setting.o_right_pos = 0;
    }

    if ((t->set.sp_setting.iw + t->set.sp_setting.i_right_pos) > (iw+16))
        return IPU_CHECK_ERR_SPLIT_INPUTW_OVER;

    if (((t->set.sp_setting.ow + t->set.sp_setting.o_right_pos) > ow)
            || (t->set.sp_setting.ow > soc_max_out_width()))
        return IPU_CHECK_ERR_SPLIT_OUTPUTW_OVER;

    if (rounddown(t->set.sp_setting.ow, 8) * 8 <=
            rounddown(t->set.sp_setting.iw, 8))
        return IPU_CHECK_ERR_W_DOWNSIZE_OVER;

    if (t->set.split_mode & UD_SPLIT) {
        /*
         * We do want equal strips: initialize stripes in case
         * calc_stripes returns before actually doing the calculation
         */
        up_stripe.input_width = ih / 2;
        up_stripe.output_width = oh / 2;
        down_stripe.input_column = ih / 2;
        down_stripe.output_column = oh / 2;
        ret = ipu_calc_stripes_sizes(ih,
                                     oh,
                                     soc_max_out_height(),
                                     (((uint64_t)1) << 32), /* 32bit for fractional*/
                                     0x1 | 0x2, /* equal stripes and vertical */
                                     t->input.format,
                                     t->output.format,
                                     &up_stripe,
                                     &down_stripe);

        if (ret < 0)
            return IPU_CHECK_ERR_H_DOWNSIZE_OVER;
        else if (ret)
            dev_err(t->dev, "Warn: no:0x%x,calc_stripes ret:%d\n",
                    t->task_no, ret);

        t->set.sp_setting.ih = up_stripe.input_width;
        t->set.sp_setting.oh = up_stripe.output_width;
        t->set.sp_setting.outv_resize_ratio = up_stripe.irr;
        t->set.sp_setting.i_top_pos = up_stripe.input_column;
        t->set.sp_setting.o_top_pos = up_stripe.output_column;
        t->set.sp_setting.i_bottom_pos = down_stripe.input_column;
        t->set.sp_setting.o_bottom_pos = down_stripe.output_column;
    } else {
        t->set.sp_setting.ih = ih;
        t->set.sp_setting.oh = oh;
        t->set.sp_setting.outv_resize_ratio = 0;
        t->set.sp_setting.i_top_pos = 0;
        t->set.sp_setting.o_top_pos = 0;
        t->set.sp_setting.i_bottom_pos = 0;
        t->set.sp_setting.o_bottom_pos = 0;
    }

    /* downscale case: enforce limits */
    if (((t->set.sp_setting.ih + t->set.sp_setting.i_bottom_pos) > (ih))
            && (t->set.sp_setting.ih >= t->set.sp_setting.oh))
        return IPU_CHECK_ERR_SPLIT_INPUTH_OVER;
    /* upscale case: relax limits because ipu_calc_stripes_sizes() may
       create input stripe that falls just outside of the input window */
    else if ((t->set.sp_setting.ih + t->set.sp_setting.i_bottom_pos)
             > (ih+16))
        return IPU_CHECK_ERR_SPLIT_INPUTH_OVER;

    if (((t->set.sp_setting.oh + t->set.sp_setting.o_bottom_pos) > oh)
            || (t->set.sp_setting.oh > soc_max_out_height()))
        return IPU_CHECK_ERR_SPLIT_OUTPUTH_OVER;

    if (rounddown(t->set.sp_setting.oh, 8) * 8 <=
            rounddown(t->set.sp_setting.ih, 8))
        return IPU_CHECK_ERR_H_DOWNSIZE_OVER;

    return IPU_CHECK_OK;
}

/**
 * @brief 校验任务参数并推导执行模式与拆分方式
 *
 * @details 依次完成：
 *          - 拒绝 tiled 格式的叠加层/输出，以及未开去隔行的 tiled NV12F 输入；
 *          - 用 set_crop() 规整输入、输出裁剪框，并用 update_offset() 算出偏移；
 *          - 旋转 90 度及以上时先交换输出裁剪宽高，再检查缩小比例不得达到 8 倍；
 *          - tiled 输入限制最大尺寸，且只允许等尺寸转换为 NV12/YUYV；
 *          - 叠加层不允许与去隔行同时使用，裁剪尺寸须与（旋转后的）输出一致，
 *            并计算叠加层偏移；局部 alpha 时按叠加层宽度计算 alpha 跨度和偏移；
 *          - 依据缩放、CSC、翻转、格式变化、叠加、去隔行、tiled 输入推导
 *            mode（IC/ROT/VDI/VDOA/VDOA_BAND）；
 *          - 输出超出单条带上限或 VDI 输入超宽时选择左右/上下拆分，调整超时
 *            下限并调用 update_split_setting()；
 *          - 恢复之前交换的裁剪宽高，若最终无任何处理需求则报
 *            IPU_CHECK_ERR_PROC_NO_NEED，否则检查 U/V 偏移的对齐告警位。
 *          debug 打开时打印错误或告警的可读信息。
 *
 * @param[in,out] t 任务条目，裁剪框、mode、split_mode、偏移与超时会被就地更新
 *
 * @return IPU_CHECK_OK、告警位组合，或大于 IPU_CHECK_ERR_MIN 的错误码
 */

static int check_task(struct ipu_task_entry *t)
{
    int tmp;
    int ret = IPU_CHECK_OK;
    int timeout;
    bool vdi_split = false;
    int ocw, och;

    if ((IPU_PIX_FMT_TILED_NV12 == t->overlay.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->overlay.format) ||
            (IPU_PIX_FMT_TILED_NV12 == t->output.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->output.format) ||
            ((IPU_PIX_FMT_TILED_NV12F == t->input.format) &&
             !t->input.deinterlace.enable)) {
        ret = IPU_CHECK_ERR_NOT_SUPPORT;
        goto done;
    }

    /* check input */
    ret = set_crop(&t->input.crop, t->input.width, t->input.height,
                   t->input.format);

    if (ret < 0) {
        ret = IPU_CHECK_ERR_INPUT_CROP;
        goto done;
    } else
        update_offset(t->input.format, t->input.width, t->input.height,
                      t->input.crop.pos.x, t->input.crop.pos.y,
                      &t->set.i_off, &t->set.i_uoff,
                      &t->set.i_voff, &t->set.istride);

    /* check output */
    ret = set_crop(&t->output.crop, t->output.width, t->output.height,
                   t->output.format);

    if (ret < 0) {
        ret = IPU_CHECK_ERR_OUTPUT_CROP;
        goto done;
    } else
        update_offset(t->output.format,
                      t->output.width, t->output.height,
                      t->output.crop.pos.x, t->output.crop.pos.y,
                      &t->set.o_off, &t->set.o_uoff,
                      &t->set.o_voff, &t->set.ostride);

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
        /*
         * Cache output width and height and
         * swap them so that we may check
         * downsize overflow correctly.
         */
        ocw = t->output.crop.h;
        och = t->output.crop.w;
    } else {
        ocw = t->output.crop.w;
        och = t->output.crop.h;
    }

    if (ocw * 8 <= t->input.crop.w) {
        ret = IPU_CHECK_ERR_W_DOWNSIZE_OVER;
        goto done;
    }

    if (och * 8 <= t->input.crop.h) {
        ret = IPU_CHECK_ERR_H_DOWNSIZE_OVER;
        goto done;
    }

    if ((IPU_PIX_FMT_TILED_NV12 == t->input.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->input.format)) {
        if ((t->input.crop.w > soc_max_in_width(1)) ||
                (t->input.crop.h > soc_max_in_height())) {
            ret = IPU_CHECK_ERR_INPUT_OVER_LIMIT;
            goto done;
        }

        /* output fmt: NV12 and YUYV, now don't support resize */
        if (((IPU_PIX_FMT_NV12 != t->output.format) &&
                (IPU_PIX_FMT_YUYV != t->output.format)) ||
                (t->input.crop.w != t->output.crop.w) ||
                (t->input.crop.h != t->output.crop.h)) {
            ret = IPU_CHECK_ERR_NOT_SUPPORT;
            goto done;
        }
    }

    /* check overlay if there is */
    if (t->overlay_en) {
        if (t->input.deinterlace.enable) {
            ret = IPU_CHECK_ERR_OVERLAY_WITH_VDI;
            goto done;
        }

        ret = set_crop(&t->overlay.crop, t->overlay.width,
                       t->overlay.height, t->overlay.format);

        if (ret < 0) {
            ret = IPU_CHECK_ERR_OVERLAY_CROP;
            goto done;
        } else {
            ocw = t->output.crop.w;
            och = t->output.crop.h;

            if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
                ocw = t->output.crop.h;
                och = t->output.crop.w;
            }

            if ((t->overlay.crop.w != ocw) ||
                    (t->overlay.crop.h != och)) {
                ret = IPU_CHECK_ERR_OV_OUT_NO_FIT;
                goto done;
            }

            update_offset(t->overlay.format,
                          t->overlay.width, t->overlay.height,
                          t->overlay.crop.pos.x, t->overlay.crop.pos.y,
                          &t->set.ov_off, &t->set.ov_uoff,
                          &t->set.ov_voff, &t->set.ovstride);

            if (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL) {
                t->set.ov_alpha_stride = t->overlay.width;
                t->set.ov_alpha_off = t->overlay.crop.pos.y *
                                      t->overlay.width + t->overlay.crop.pos.x;
            }
        }
    }

    /* input overflow? */
    if (!((IPU_PIX_FMT_TILED_NV12 == t->input.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->input.format))) {
        if ((t->input.crop.w > soc_max_in_width(0)) ||
                (t->input.crop.h > soc_max_in_height())) {
            ret = IPU_CHECK_ERR_INPUT_OVER_LIMIT;
            goto done;
        }
    }

    /* check task mode */
    t->set.mode = NULL_MODE;
    t->set.split_mode = NO_SPLIT;

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
        /*output swap*/
        tmp = t->output.crop.w;
        t->output.crop.w = t->output.crop.h;
        t->output.crop.h = tmp;
    }

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT)
        t->set.mode |= ROT_MODE;

    /*need resize or CSC?*/
    if ((t->input.crop.w != t->output.crop.w) ||
            (t->input.crop.h != t->output.crop.h) ||
            need_csc(t->input.format, t->output.format))
        t->set.mode |= IC_MODE;

    /*need flip?*/
    if ((t->set.mode == NULL_MODE) && (t->output.rotate > IPU_ROTATE_NONE))
        t->set.mode |= IC_MODE;

    /*need IDMAC do format(same color space)?*/
    if ((t->set.mode == NULL_MODE) && (t->input.format != t->output.format))
        t->set.mode |= IC_MODE;

    /*overlay support*/
    if (t->overlay_en)
        t->set.mode |= IC_MODE;

    /*deinterlace*/
    if (t->input.deinterlace.enable) {
        t->set.mode &= ~IC_MODE;
        t->set.mode |= VDI_MODE;
    }

    if ((IPU_PIX_FMT_TILED_NV12 == t->input.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->input.format)) {
        if (t->set.mode & ROT_MODE) {
            ret = IPU_CHECK_ERR_NOT_SUPPORT;
            goto done;
        }

        t->set.mode |= VDOA_MODE;

        if (IPU_PIX_FMT_TILED_NV12F == t->input.format)
            t->set.mode |= VDOA_BAND_MODE;

        t->set.mode &= ~IC_MODE;
    }

    if ((t->set.mode & (IC_MODE | VDI_MODE)) &&
            (IPU_PIX_FMT_TILED_NV12F != t->input.format)) {
        if (t->output.crop.w > soc_max_out_width())
            t->set.split_mode |= RL_SPLIT;

        if (t->output.crop.h > soc_max_out_height())
            t->set.split_mode |= UD_SPLIT;

        if (!t->set.split_mode && (t->set.mode & VDI_MODE) &&
                (t->input.crop.w > soc_max_vdi_in_width())) {
            t->set.split_mode |= RL_SPLIT;
            vdi_split = true;
        }

        if (t->set.split_mode) {
            if ((t->set.split_mode == RL_SPLIT) ||
                    (t->set.split_mode == UD_SPLIT))
                timeout = DEF_TIMEOUT_MS * 2 + DEF_DELAY_MS;
            else
                timeout = DEF_TIMEOUT_MS * 4 + DEF_DELAY_MS;

            if (t->timeout < timeout)
                t->timeout = timeout;

            ret = update_split_setting(t, vdi_split);

            if (ret > IPU_CHECK_ERR_MIN)
                goto done;
        }
    }

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
        /*output swap*/
        tmp = t->output.crop.w;
        t->output.crop.w = t->output.crop.h;
        t->output.crop.h = tmp;
    }

    if (t->set.mode == NULL_MODE) {
        ret = IPU_CHECK_ERR_PROC_NO_NEED;
        goto done;
    }

    if ((t->set.i_uoff % 8) || (t->set.i_voff % 8))
        ret |= IPU_CHECK_WARN_INPUT_OFFS_NOT8ALIGN;

    if ((t->set.o_uoff % 8) || (t->set.o_voff % 8))
        ret |= IPU_CHECK_WARN_OUTPUT_OFFS_NOT8ALIGN;

    if (t->overlay_en && ((t->set.ov_uoff % 8) || (t->set.ov_voff % 8)))
        ret |= IPU_CHECK_WARN_OVERLAY_OFFS_NOT8ALIGN;

done:

    /* dump msg */
    if (debug) {
        if (ret > IPU_CHECK_ERR_MIN)
            dump_check_err(t->dev, ret);
        else if (ret != IPU_CHECK_OK)
            dump_check_warn(t->dev, ret);
    }

    return ret;
}

/**
 * @brief 在 check_task() 之后补齐任务类型与 VDOA 相关设置
 *
 * @details 检查失败（返回值大于 IPU_CHECK_ERR_MIN）时返回 -EINVAL。
 *          含 VDI_MODE 时固定使用 VF 任务号并置 VDI_VF 位，若同时需要旋转
 *          再置 ROT_VF；模式恰为 VDOA_MODE 时要求此前未选中任何 IPU 任务，
 *          然后置 VDOA_ONLY；带 VDOA_BAND_MODE 时把 band_lines 预设为 3
 *          （即 8 行一条带，以节省带宽缓冲）。最后按 debug 开关打印任务信息。
 *
 * @param[in,out] t 任务条目
 *
 * @return 成功返回 0，检查失败或 VDOA 任务冲突返回 -EINVAL
 */

static int prepare_task(struct ipu_task_entry *t)
{
    int ret = 0;

    ret = check_task(t);

    if (ret > IPU_CHECK_ERR_MIN)
        return -EINVAL;

    if (t->set.mode & VDI_MODE) {
        t->task_id = IPU_TASK_ID_VF;
        t->set.task = VDI_VF;

        if (t->set.mode & ROT_MODE)
            t->set.task |= ROT_VF;
    }

    if (VDOA_MODE == t->set.mode) {
        if (t->set.task != 0) {
            dev_err(t->dev, "ERR: vdoa only task:0x%x, [0x%p].\n",
                    t->set.task, t);
            return -EINVAL;
        }

        t->set.task |= VDOA_ONLY;
    }

    if (VDOA_BAND_MODE & t->set.mode) {
        /* to save band size: 1<<3 = 8 lines */
        t->set.band_lines = 3;
    }

    dump_task_info(t);

    return ret;
}

/**
 * @brief 查询指定 IPU 的 VF 或 PP 通路是否仍被占用
 *
 * @details VF 通路同时检查 VDI+PRP VF 通道、PRP VF 通道与 VF 旋转通道；
 *          PP 通路检查 PP 通道与 PP 旋转通道。任一通道状态非零即视为忙。
 *
 * @param[in] ipu IPU 实例
 * @param[in] is_vf 非 0 查询 VF 通路，0 查询 PP 通路
 *
 * @return 非 0 表示忙，0 表示空闲
 */

static uint32_t ic_vf_pp_is_busy(struct ipu_soc *ipu, bool is_vf)
{
    uint32_t    status;
    uint32_t    status_vf;
    uint32_t    status_rot;

    if (is_vf) {
        status = ipu_channel_status(ipu, MEM_VDI_PRP_VF_MEM);
        status_vf = ipu_channel_status(ipu, MEM_PRP_VF_MEM);
        status_rot = ipu_channel_status(ipu, MEM_ROT_VF_MEM);
        return status || status_vf || status_rot;
    } else {
        status = ipu_channel_status(ipu, MEM_PP_MEM);
        status_rot = ipu_channel_status(ipu, MEM_ROT_PP_MEM);
        return status || status_rot;
    }
}

/**
 * @brief 在资源表中尝试为非阻塞地申请 VDOA 与 IPU 通道
 *
 * @details 全程持有 ipu_ch_tbl.lock。需要 VDOA 时：已有句柄则视为已持有，
 *          否则在 vdoa_used 空闲时置位并调用 vdoa_get_handle()，已被占用则
 *          直接失败；VDOA_ONLY 任务只申请 VDOA 后即返回。
 *          随后先扫描各 IPU 的 VF 槽位，VDI 任务只占槽位，IC/ROT 任务同时
 *          置 task_id 与 IC_VF/ROT_VF；VF 全忙时再扫描 PP 槽位并置
 *          IC_PP/ROT_PP。成功后记录 ipu、ipu_id、dev，并递增 res_get
 *          用于发现重复申请（计数到 2 时打印错误）。
 *
 * @param[in,out] t 任务条目，成功时就地记录所分配的 IPU 与任务号
 *
 * @return 非 0 表示申请成功；VDOA 任务要求 VDOA 与 IPU 都申请成功
 *
 * @note ipu_get_soc() 返回错误指针时仅打印日志，仍会把该指针写入 t->ipu
 *       并解引用 ipu->dev。属代码现状，本批仅登记不改。
 */

static int _get_vdoa_ipu_res(struct ipu_task_entry *t)
{
    int     i;
    struct ipu_soc  *ipu;
    uint8_t     *used;
    uint32_t    found_ipu = 0;
    uint32_t    found_vdoa = 0;
    struct ipu_channel_tabel    *tbl = &ipu_ch_tbl;

    mutex_lock(&tbl->lock);

    if (t->set.mode & VDOA_MODE) {
        if (NULL != t->vdoa_handle)
            found_vdoa = 1;
        else {
            found_vdoa = tbl->vdoa_used ? 0 : 1;

            if (found_vdoa) {
                tbl->vdoa_used = 1;
                vdoa_get_handle(&t->vdoa_handle);
            } else
                /* first get vdoa->ipu resource sequence */
                goto out;

            if (t->set.task & VDOA_ONLY)
                goto out;
        }
    }

    for (i = 0; i < max_ipu_no; i++) {
        ipu = ipu_get_soc(i);

        if (IS_ERR(ipu))
            dev_err(t->dev, "no:0x%x,found_vdoa:%d, ipu:%d\n",
                    t->task_no, found_vdoa, i);

        used = &tbl->used[i][IPU_PP_CH_VF];

        if (t->set.mode & VDI_MODE) {
            if (0 == *used) {
                *used = 1;
                found_ipu = 1;
                break;
            }
        } else if ((t->set.mode & IC_MODE) || only_rot(t->set.mode)) {
            if (0 == *used) {
                t->task_id = IPU_TASK_ID_VF;

                if (t->set.mode & IC_MODE)
                    t->set.task |= IC_VF;

                if (t->set.mode & ROT_MODE)
                    t->set.task |= ROT_VF;

                *used = 1;
                found_ipu = 1;
                break;
            }
        } else
            dev_err(t->dev, "no:0x%x,found_vdoa:%d, mode:0x%x\n",
                    t->task_no, found_vdoa, t->set.mode);
    }

    if (found_ipu)
        goto next;

    for (i = 0; i < max_ipu_no; i++) {
        ipu = ipu_get_soc(i);

        if (IS_ERR(ipu))
            dev_err(t->dev, "no:0x%x,found_vdoa:%d, ipu:%d\n",
                    t->task_no, found_vdoa, i);

        if ((t->set.mode & IC_MODE) || only_rot(t->set.mode)) {
            used = &tbl->used[i][IPU_PP_CH_PP];

            if (0 == *used) {
                t->task_id = IPU_TASK_ID_PP;

                if (t->set.mode & IC_MODE)
                    t->set.task |= IC_PP;

                if (t->set.mode & ROT_MODE)
                    t->set.task |= ROT_PP;

                *used = 1;
                found_ipu = 1;
                break;
            }
        }
    }

next:

    if (found_ipu) {
        t->ipu = ipu;
        t->ipu_id = i;
        t->dev = ipu->dev;

        if (atomic_inc_return(&t->res_get) == 2)
            dev_err(t->dev,
                    "ERR no:0x%x,found_vdoa:%d,get ipu twice\n",
                    t->task_no, found_vdoa);
    }

out:
    dev_dbg(t->dev,
            "%s:no:0x%x,found_vdoa:%d, found_ipu:%d\n",
            __func__, t->task_no, found_vdoa, found_ipu);
    mutex_unlock(&tbl->lock);

    if (t->set.task & VDOA_ONLY)
        return found_vdoa;
    else if (t->set.mode & VDOA_MODE)
        return found_vdoa && found_ipu;
    else
        return found_ipu;
}

/**
 * @brief 归还 _get_vdoa_ipu_res() 申请到的 VDOA 与 IPU 通道
 *
 * @details 在资源表锁内：若任务使用 VDOA 且资源表中确实被占用，则清除
 *          vdoa_used、调用 vdoa_put_handle() 并清除对应 IPU 的 vdoa_en；
 *          若为仅 VDOA 的任务则到此为止。否则清除
 *          used[ipu_id][task_id - 1] 槽位，并递增 res_free 以发现重复归还
 *          （计数到 2 时打印错误）。资源表未被占用却带着句柄时同样打印错误。
 *
 * @param[in,out] tsk 任务条目，句柄与占用标记会被清除
 * @param[in] vdoa_only 非 0 表示只归还 VDOA、不归还 IPU 槽位
 */

static void put_vdoa_ipu_res(struct ipu_task_entry *tsk, int vdoa_only)
{
    int ret;
    int rel_vdoa = 0, rel_ipu = 0;
    struct ipu_channel_tabel    *tbl = &ipu_ch_tbl;

    mutex_lock(&tbl->lock);

    if (tsk->set.mode & VDOA_MODE) {
        if (!tbl->vdoa_used && tsk->vdoa_handle)
            dev_err(tsk->dev,
                    "ERR no:0x%x,vdoa not used,mode:0x%x\n",
                    tsk->task_no, tsk->set.mode);

        if (tbl->vdoa_used && tsk->vdoa_handle) {
            tbl->vdoa_used = 0;
            vdoa_put_handle(&tsk->vdoa_handle);

            if (tsk->ipu)
                tsk->ipu->vdoa_en = 0;

            rel_vdoa = 1;

            if (vdoa_only || (tsk->set.task & VDOA_ONLY))
                goto out;
        }
    }

    tbl->used[tsk->ipu_id][tsk->task_id - 1] = 0;
    rel_ipu = 1;
    ret = atomic_inc_return(&tsk->res_free);

    if (ret == 2)
        dev_err(tsk->dev,
                "ERR no:0x%x,rel_vdoa:%d,put ipu twice\n",
                tsk->task_no, rel_vdoa);

out:
    dev_dbg(tsk->dev,
            "%s:no:0x%x,rel_vdoa:%d, rel_ipu:%d\n",
            __func__, tsk->task_no, rel_vdoa, rel_ipu);
    mutex_unlock(&tbl->lock);
}

/**
 * @brief 申请 VDOA/IPU 资源，失败时阻塞等待其他任务释放
 *
 * @details 先调用一次 _get_vdoa_ipu_res()；失败则清空 ipu_id（置 -1）与
 *          ipu，递增 req_cnt 后在 res_waitq 上等待，条件仍是重新尝试申请，
 *          超时时间为 timeout 减 DEF_DELAY_MS。超时则置
 *          STATE_RES_TIMEOUT 并返回 0；被唤醒后检查是否真的拿到 IPU，
 *          并递减 req_cnt（计数为负说明配对错误）。拿到资源后打印调试信息。
 *
 * @param[in,out] t 任务条目
 *
 * @return 1 表示成功获得资源，0 表示超时或失败
 */

static int get_vdoa_ipu_res(struct ipu_task_entry *t)
{
    int     ret;
    uint32_t    found = 0;

    found = _get_vdoa_ipu_res(t);

    if (!found) {
        t->ipu_id = -1;
        t->ipu = NULL;
        /* blocking to get resource */
        ret = atomic_inc_return(&req_cnt);
        dev_dbg(t->dev,
                "wait_res:no:0x%x,req_cnt:%d\n", t->task_no, ret);
        ret = wait_event_timeout(res_waitq, _get_vdoa_ipu_res(t),
                                 msecs_to_jiffies(t->timeout - DEF_DELAY_MS));

        if (ret == 0) {
            dev_err(t->dev, "ERR[0x%p,no-0x%x] wait_res timeout:%dms!\n",
                    t, t->task_no, t->timeout - DEF_DELAY_MS);
            ret = -ETIMEDOUT;
            t->state = STATE_RES_TIMEOUT;
            goto out;
        } else {
            if (!(t->set.task & VDOA_ONLY) && (!t->ipu))
                dev_err(t->dev,
                        "ERR[no-0x%x] can not get ipu!\n",
                        t->task_no);

            ret = atomic_read(&req_cnt);

            if (ret > 0)
                ret = atomic_dec_return(&req_cnt);
            else
                dev_err(t->dev,
                        "ERR[no-0x%x] req_cnt:%d mismatch!\n",
                        t->task_no, ret);

            dev_dbg(t->dev, "no-0x%x,[0x%p],req_cnt:%d, got_res!\n",
                    t->task_no, t, ret);
            found = 1;
        }
    }

out:
    return found;
}

/**
 * @brief 由用户态任务描述创建内部任务条目
 *
 * @details 零初始化分配 ipu_task_entry，初始化引用计数，默认 dev 为全局
 *          ipu_dev、ipu_id 为 -1；复制输入、输出与叠加层（仅叠加使能时），
 *          超时小于等于 DEF_TIMEOUT_MS 时提升为 DEF_TIMEOUT_MS。
 *
 * @param[in] task 用户态传入的任务描述
 *
 * @return 成功返回任务条目指针，内存不足返回 ERR_PTR(-ENOMEM)
 *
 * @note state 字段类型为 ipu_state_t 枚举，这里却写入负的 -EINVAL，
 *       而多处日志直接用 state 作为 state_msg[] 的下标，可能越界读取。
 *       属代码现状，本批仅登记不改。
 */

static struct ipu_task_entry *create_task_entry(struct ipu_task *task)
{
    struct ipu_task_entry *tsk;

    tsk = kzalloc(sizeof(struct ipu_task_entry), GFP_KERNEL);

    if (!tsk)
        return ERR_PTR(-ENOMEM);

    kref_init(&tsk->refcount);
    tsk->state = -EINVAL;
    tsk->ipu_id = -1;
    tsk->dev = ipu_dev;
    tsk->input = task->input;
    tsk->output = task->output;
    tsk->overlay_en = task->overlay_en;

    if (tsk->overlay_en)
        tsk->overlay = task->overlay;

    if (task->timeout > DEF_TIMEOUT_MS)
        tsk->timeout = task->timeout;
    else
        tsk->timeout = DEF_TIMEOUT_MS;

    return tsk;
}

/**
 * @brief 任务条目引用计数归零时的释放回调
 *
 * @details 由 kref_put() 调用，通过 container_of() 由 refcount 反查
 *          ipu_task_entry 并 kfree() 整块内存。
 *
 * @param[in] ref 指向任务条目内嵌的 kref
 */

static void task_mem_free(struct kref *ref)
{
    struct ipu_task_entry *tsk =
        container_of(ref, struct ipu_task_entry, refcount);
    kfree(tsk);
}

/**
 * @brief 为拆分条带创建一个子任务条目并入队到父任务的拆分链表
 *
 * @details 以 sp_task->task 创建任务条目，继承条带编号后调用
 *          prepare_task() 做参数检查；成功后记录父任务、复制父任务已算好的
 *          条带设置，把子任务加入 parent->split_list 并把状态置为
 *          STATE_QUEUE。
 *
 * @param[in,out] sp_task 拆分任务描述，成功后 child_task 指向新条目
 *
 * @return 成功返回 0，创建或检查失败返回相应负错误码
 *
 * @note 失败路径直接 kfree() 子任务，但 sp_task->child_task 仍指向已释放
 *       的对象，queue_split_task() 的错误日志会再次解引用它。
 *       属代码现状，本批仅登记不改。
 */

int create_split_child_task(struct ipu_split_task *sp_task)
{
    int ret = 0;
    struct ipu_task_entry *tsk;

    tsk = create_task_entry(&sp_task->task);

    if (IS_ERR(tsk))
        return PTR_ERR(tsk);

    sp_task->child_task = tsk;
    tsk->task_no = sp_task->task_no;

    ret = prepare_task(tsk);

    if (ret < 0)
        goto err;

    tsk->parent = sp_task->parent_task;
    tsk->set.sp_setting = sp_task->parent_task->set.sp_setting;

    list_add(&tsk->node, &tsk->parent->split_list);
    dev_dbg(tsk->dev, "[0x%p] sp_tsk Q list,no-0x%x\n", tsk, tsk->task_no);
    tsk->state = STATE_QUEUE;
    CHECK_PERF(&tsk->ts_queue);
err:
    return ret;
}

/**
 * @brief 检查拆分任务数组中是否已有子任务完成
 *
 * @details 在父任务的 split_lock 保护下顺序扫描前 num 个子任务，找到第一个
 *          split_done 置位的条目即返回。该函数被用作 wait_event_timeout()
 *          的唤醒条件，因此每次判断都会重新取锁。
 *
 * @param[in] sp_task 拆分任务数组
 * @param[in] parent 父任务，提供 split_lock
 * @param[in] num 子任务个数
 * @param[out] idx 找到时写入完成子任务的下标，未找到时为 -EINVAL
 *
 * @return 找到已完成的子任务返回 1，否则返回 0
 */

static inline int sp_task_check_done(struct ipu_split_task *sp_task,
                                     struct ipu_task_entry *parent, int num, int *idx)
{
    int i;
    int ret = 0;
    struct ipu_task_entry *tsk;
    struct mutex *lock = &parent->split_lock;

    *idx = -EINVAL;
    mutex_lock(lock);

    for (i = 0; i < num; i++) {
        tsk = sp_task[i].child_task;

        if (tsk && tsk->split_done) {
            *idx = i;
            ret = 1;
            goto out;
        }
    }

out:
    mutex_unlock(lock);
    return ret;
}

/**
 * @brief 填充一个拆分条带的子任务描述并创建其子任务条目
 *
 * @details 把条带标志或进 task_no 低 4 位，从父任务复制输入、输出、叠加层与
 *          task_id；超时按拆分份数均分（左右/上下拆分为二分之一，四象限为
 *          四分之一）。条带宽高取自父任务算好的 sp_setting；旋转 90 度及以上
 *          时输出宽高对调，并交换左右/上下分割线的对应关系。
 *          随后按条带标志累加输入、叠加层与输出的起始坐标；输出坐标的修正
 *          再按 8 种旋转/翻转模式分别处理（垂直翻转、水平翻转、180 度、
 *          90 度右转及其两种镜像、90 度左转），默认分支打印错误。
 *
 * @param[in] stripe 条带标志组合（LEFT/RIGHT/UP/DOWN_STRIPE）
 * @param[in,out] sp_task 拆分任务描述，任务参数被就地填写
 *
 * @return 创建成功返回 0，失败返回 create_split_child_task() 的错误码
 */

static int create_split_task(
    int stripe,
    struct ipu_split_task *sp_task)
{
    struct ipu_task *task = &(sp_task->task);
    struct ipu_task_entry *t = sp_task->parent_task;
    int ret;

    sp_task->task_no |= stripe;

    task->input = t->input;
    task->output = t->output;
    task->overlay_en = t->overlay_en;

    if (task->overlay_en)
        task->overlay = t->overlay;

    task->task_id = t->task_id;

    if ((t->set.split_mode == RL_SPLIT) ||
            (t->set.split_mode == UD_SPLIT))
        task->timeout = t->timeout / 2;
    else
        task->timeout = t->timeout / 4;

    task->input.crop.w = t->set.sp_setting.iw;
    task->input.crop.h = t->set.sp_setting.ih;

    if (task->overlay_en) {
        task->overlay.crop.w = t->set.sp_setting.ow;
        task->overlay.crop.h = t->set.sp_setting.oh;
    }

    if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
        task->output.crop.w = t->set.sp_setting.oh;
        task->output.crop.h = t->set.sp_setting.ow;
        t->set.sp_setting.rl_split_line = t->set.sp_setting.o_bottom_pos;
        t->set.sp_setting.ud_split_line = t->set.sp_setting.o_right_pos;

    } else {
        task->output.crop.w = t->set.sp_setting.ow;
        task->output.crop.h = t->set.sp_setting.oh;
        t->set.sp_setting.rl_split_line = t->set.sp_setting.o_right_pos;
        t->set.sp_setting.ud_split_line = t->set.sp_setting.o_bottom_pos;
    }

    if (stripe & LEFT_STRIPE)
        task->input.crop.pos.x += t->set.sp_setting.i_left_pos;
    else if (stripe & RIGHT_STRIPE)
        task->input.crop.pos.x += t->set.sp_setting.i_right_pos;

    if (stripe & UP_STRIPE)
        task->input.crop.pos.y += t->set.sp_setting.i_top_pos;
    else if (stripe & DOWN_STRIPE)
        task->input.crop.pos.y += t->set.sp_setting.i_bottom_pos;

    if (task->overlay_en) {
        if (stripe & LEFT_STRIPE)
            task->overlay.crop.pos.x += t->set.sp_setting.o_left_pos;
        else if (stripe & RIGHT_STRIPE)
            task->overlay.crop.pos.x += t->set.sp_setting.o_right_pos;

        if (stripe & UP_STRIPE)
            task->overlay.crop.pos.y += t->set.sp_setting.o_top_pos;
        else if (stripe & DOWN_STRIPE)
            task->overlay.crop.pos.y += t->set.sp_setting.o_bottom_pos;
    }

    switch (t->output.rotate) {
    case IPU_ROTATE_NONE:
        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_left_pos;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_right_pos;

        if (stripe & UP_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_top_pos;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_bottom_pos;

        break;

    case IPU_ROTATE_VERT_FLIP:
        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_left_pos;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_right_pos;

        if (stripe & UP_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_top_pos - t->set.sp_setting.oh;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_bottom_pos - t->set.sp_setting.oh;

        break;

    case IPU_ROTATE_HORIZ_FLIP:
        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_left_pos - t->set.sp_setting.ow;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_right_pos - t->set.sp_setting.ow;

        if (stripe & UP_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_top_pos;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_bottom_pos;

        break;

    case IPU_ROTATE_180:
        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_left_pos - t->set.sp_setting.ow;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_right_pos - t->set.sp_setting.ow;

        if (stripe & UP_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_top_pos - t->set.sp_setting.oh;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_bottom_pos - t->set.sp_setting.oh;

        break;

    case IPU_ROTATE_90_RIGHT:
        if (stripe & UP_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_top_pos - t->set.sp_setting.oh;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_bottom_pos - t->set.sp_setting.oh;

        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_left_pos;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_right_pos;

        break;

    case IPU_ROTATE_90_RIGHT_HFLIP:
        if (stripe & UP_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_top_pos;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_bottom_pos;

        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_left_pos;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.y += t->set.sp_setting.o_right_pos;

        break;

    case IPU_ROTATE_90_RIGHT_VFLIP:
        if (stripe & UP_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_top_pos - t->set.sp_setting.oh;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.x =
                t->output.crop.pos.x + t->output.crop.w
                - t->set.sp_setting.o_bottom_pos - t->set.sp_setting.oh;

        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_left_pos - t->set.sp_setting.ow;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_right_pos - t->set.sp_setting.ow;

        break;

    case IPU_ROTATE_90_LEFT:
        if (stripe & UP_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_top_pos;
        else if (stripe & DOWN_STRIPE)
            task->output.crop.pos.x += t->set.sp_setting.o_bottom_pos;

        if (stripe & LEFT_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_left_pos - t->set.sp_setting.ow;
        else if (stripe & RIGHT_STRIPE)
            task->output.crop.pos.y =
                t->output.crop.pos.y + t->output.crop.h
                - t->set.sp_setting.o_right_pos - t->set.sp_setting.ow;

        break;

    default:
        dev_err(t->dev, "ERR:should not be here\n");
        break;
    }

    ret = create_split_child_task(sp_task);

    if (ret < 0)
        dev_err(t->dev, "ERR:create_split_child_task() ret:%d\n", ret);

    return ret;
}

/**
 * @brief 初始化拆分环境并按拆分模式创建全部子任务
 *
 * @details 先初始化父任务的 split_lock、vdic_lock、split_waitq 与
 *          split_list，再清零子任务数组并写入父任务指针与 task_no。
 *          左右、上下拆分各创建 2 个条带（顺序为右/左、下/上），四象限拆分
 *          创建 4 个条带（右下、左下、右上、左上）。任一条带创建失败即跳转
 *          清理；全部成功时逐条打印调试信息。
 *          清理路径对已创建的子任务 kfree() 并把父任务状态置为 STATE_ERR。
 *
 * @param[in,out] t 父任务条目
 * @param[out] sp_task 子任务描述数组，长度至少为 size
 * @param[in] size 需要创建的子任务个数（2 或 4）
 *
 * @return 全部成功返回 0，否则返回首个失败条带的错误码
 */

static int queue_split_task(struct ipu_task_entry *t,
                            struct ipu_split_task *sp_task, uint32_t size)
{
    int err[4];
    int ret = 0;
    int i, j;
    struct ipu_task_entry *tsk = NULL;
    struct mutex *lock = &t->split_lock;
    struct mutex *vdic_lock = &t->vdic_lock;

    dev_dbg(t->dev, "Split task 0x%p, no-0x%x, size:%d\n",
            t, t->task_no, size);
    mutex_init(lock);
    mutex_init(vdic_lock);
    init_waitqueue_head(&t->split_waitq);
    INIT_LIST_HEAD(&t->split_list);

    for (j = 0; j < size; j++) {
        memset(&sp_task[j], 0, sizeof(*sp_task));
        sp_task[j].parent_task = t;
        sp_task[j].task_no = t->task_no;
    }

    if (t->set.split_mode == RL_SPLIT) {
        i = 0;
        err[i] = create_split_task(RIGHT_STRIPE, &sp_task[i]);

        if (err[i] < 0)
            goto err_start;

        i = 1;
        err[i] = create_split_task(LEFT_STRIPE, &sp_task[i]);
    } else if (t->set.split_mode == UD_SPLIT) {
        i = 0;
        err[i] = create_split_task(DOWN_STRIPE, &sp_task[i]);

        if (err[i] < 0)
            goto err_start;

        i = 1;
        err[i] = create_split_task(UP_STRIPE, &sp_task[i]);
    } else {
        i = 0;
        err[i] = create_split_task(RIGHT_STRIPE | DOWN_STRIPE, &sp_task[i]);

        if (err[i] < 0)
            goto err_start;

        i = 1;
        err[i] = create_split_task(LEFT_STRIPE | DOWN_STRIPE, &sp_task[i]);

        if (err[i] < 0)
            goto err_start;

        i = 2;
        err[i] = create_split_task(RIGHT_STRIPE | UP_STRIPE, &sp_task[i]);

        if (err[i] < 0)
            goto err_start;

        i = 3;
        err[i] = create_split_task(LEFT_STRIPE | UP_STRIPE, &sp_task[i]);
    }

err_start:

    for (j = 0; j < (i + 1); j++) {
        if (err[j] < 0) {
            if (sp_task[j].child_task)
                dev_err(t->dev,
                        "sp_task[%d],no-0x%x fail state:%d, queue err:%d.\n",
                        j, sp_task[j].child_task->task_no,
                        sp_task[j].child_task->state, err[j]);

            goto err_exit;
        }

        dev_dbg(t->dev, "[0x%p] sp_task[%d], no-0x%x state:%s, queue ret:%d.\n",
                sp_task[j].child_task, j, sp_task[j].child_task->task_no,
                state_msg[sp_task[j].child_task->state].msg, err[j]);
    }

    return ret;

err_exit:

    for (j = 0; j < (i + 1); j++) {
        if (err[j] < 0 && !ret)
            ret = err[j];

        tsk = sp_task[j].child_task;

        if (!tsk)
            continue;

        kfree(tsk);
    }

    t->state = STATE_ERR;
    return ret;

}

/**
 * @brief 为一个 tiled 输入通道配置 VDOA 参数并初始化通道缓冲区
 *
 * @details 输出格式仅支持 YUYV 与 NV12。三场去隔行且输入为 tiled NV12F 时，
 *          按 ch_type 分别取前一帧、当前帧、后一帧地址（基址加一个场大小），
 *          场高取裁剪高度的一半，并置 interlaced/scan_order；渐进式 tiled NV12
 *          只在 INPUT_CHAN 下取整帧地址。条带模式要求 band_lines 为 3/4/5，
 *          否则报错，取值转换为每条约 1 至 32 行。
 *          随后反查本 IPU 在全局表中的编号填入 VDOA 参数（VDOA_ONLY 任务
 *          固定使用 0），并按输出格式设置像素格式、跨度与输出缓冲大小。
 *          非条带模式只允许 VDOA_ONLY 任务，直接以输出缓冲区作为 VDOA 目标。
 *          调用 vdoa_setup() 后取回 VDOA 输出缓冲，非 VDOA_ONLY 任务再用它
 *          初始化 IPU 通道缓冲区，条带模式下再设置通道条带行数。
 *
 * @param[in] ipu IPU 实例，VDOA_ONLY 任务可为 NULL
 * @param[in] t 任务条目
 * @param[in] channel 需要初始化的 IPU 通道
 * @param[in] ch_type 输入通道类型（INPUT_CHAN/INPUT_CHAN_VDI_P/_VDI_N）
 *
 * @return 成功返回 0，参数不合法或下游调用失败返回负错误码
 */

static int init_tiled_buf(struct ipu_soc *ipu, struct ipu_task_entry *t,
                          ipu_channel_t channel, uint32_t ch_type)
{
    int ret = 0;
    int i;
    uint32_t ipu_fmt;
    dma_addr_t inbuf_base = 0;
    uint32_t field_size;
    struct vdoa_params param;
    struct vdoa_ipu_buf buf;
    struct ipu_soc *ipu_idx;
    uint32_t ipu_stride, obuf_size;
    uint32_t height, width;
    ipu_buffer_t type;

    if ((IPU_PIX_FMT_YUYV != t->output.format) &&
            (IPU_PIX_FMT_NV12 != t->output.format)) {
        dev_err(t->dev, "ERR:[0x%d] output format\n", t->task_no);
        return -EINVAL;
    }

    memset(&param, 0, sizeof(param));

    /* init channel tiled bufs */
    if (deinterlace_3_field(t) &&
            (IPU_PIX_FMT_TILED_NV12F == t->input.format)) {
        field_size = tiled_filed_size(t);

        if (INPUT_CHAN_VDI_P == ch_type) {
            inbuf_base = t->input.paddr + field_size;
            param.vfield_buf.prev_veba = inbuf_base + t->set.i_off;
        } else if (INPUT_CHAN == ch_type) {
            inbuf_base = t->input.paddr_n;
            param.vfield_buf.cur_veba = inbuf_base + t->set.i_off;
        } else if (INPUT_CHAN_VDI_N == ch_type) {
            inbuf_base = t->input.paddr_n + field_size;
            param.vfield_buf.next_veba = inbuf_base + t->set.i_off;
        } else
            return -EINVAL;

        height = t->input.crop.h >> 1; /* field format for vdoa */
        width = t->input.crop.w;
        param.vfield_buf.vubo = t->set.i_uoff;
        param.interlaced = 1;
        param.scan_order = 1;
        type = IPU_INPUT_BUFFER;
    } else if ((IPU_PIX_FMT_TILED_NV12 == t->input.format) &&
               (INPUT_CHAN == ch_type)) {
        height = t->input.crop.h;
        width = t->input.crop.w;
        param.vframe_buf.veba = t->input.paddr + t->set.i_off;
        param.vframe_buf.vubo = t->set.i_uoff;
        type = IPU_INPUT_BUFFER;
    } else
        return -EINVAL;

    param.band_mode = (t->set.mode & VDOA_BAND_MODE) ? 1 : 0;

    if (param.band_mode && (t->set.band_lines != 3) &&
            (t->set.band_lines != 4) && (t->set.band_lines != 5))
        return -EINVAL;
    else if (param.band_mode)
        param.band_lines = (1 << t->set.band_lines);

    for (i = 0; i < max_ipu_no; i++) {
        ipu_idx = ipu_get_soc(i);

        if (!IS_ERR(ipu_idx) && ipu_idx == ipu)
            break;
    }

    if (t->set.task & VDOA_ONLY)
        /* dummy, didn't need ipu res */
        i = 0;

    if (max_ipu_no == i) {
        dev_err(t->dev, "ERR:[0x%p] get ipu num\n", t);
        return -EINVAL;
    }

    param.ipu_num = i;
    param.vpu_stride = t->input.width;
    param.height = height;
    param.width = width;

    if (IPU_PIX_FMT_NV12 == t->output.format)
        param.pfs = VDOA_PFS_NV12;
    else
        param.pfs = VDOA_PFS_YUYV;

    ipu_fmt = (param.pfs == VDOA_PFS_YUYV) ? IPU_PIX_FMT_YUYV :
              IPU_PIX_FMT_NV12;
    ipu_stride = param.width * bytes_per_pixel(ipu_fmt);
    obuf_size = PAGE_ALIGN(param.width * param.height *
                           fmt_to_bpp(ipu_fmt)/8);
    dev_dbg(t->dev, "band_mode:%d, band_lines:%d\n",
            param.band_mode, param.band_lines);

    if (!param.band_mode) {
        /* note: if only for tiled -> raster convert and
           no other post-processing, we don't need alloc buf
           and use output buffer directly.
        */
        if (t->set.task & VDOA_ONLY)
            param.ieba0 = t->output.paddr;
        else {
            dev_err(t->dev, "ERR:[0x%d] vdoa task\n", t->task_no);
            return -EINVAL;
        }
    } else {
        if (IPU_PIX_FMT_TILED_NV12F != t->input.format) {
            dev_err(t->dev, "ERR [0x%d] vdoa task\n", t->task_no);
            return -EINVAL;
        }
    }

    ret = vdoa_setup(t->vdoa_handle, &param);

    if (ret)
        goto done;

    vdoa_get_output_buf(t->vdoa_handle, &buf);

    if (t->set.task & VDOA_ONLY)
        goto done;

    ret = ipu_init_channel_buffer(ipu,
                                  channel,
                                  type,
                                  ipu_fmt,
                                  width,
                                  height,
                                  ipu_stride,
                                  IPU_ROTATE_NONE,
                                  buf.ieba0,
                                  buf.ieba1,
                                  0,
                                  buf.iubo,
                                  0);

    if (ret < 0) {
        t->state = STATE_INIT_CHAN_BUF_FAIL;
        goto done;
    }

    if (param.band_mode) {
        ret = ipu_set_channel_bandmode(ipu, channel,
                                       type, t->set.band_lines);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BAND_FAIL;
            goto done;
        }
    }

done:
    return ret;
}

/**
 * @brief 按 tiled 输入格式初始化全部输入通道缓冲区
 *
 * @details tiled NV12 只需初始化 IC 输入通道；tiled NV12F（隔行）需要初始化
 *          当前场、前一场、后一场三个通道。其他格式视为参数错误。
 *
 * @param[in] ipu IPU 实例
 * @param[in] t 任务条目
 *
 * @return 成功返回 0，格式不支持或下游失败返回负错误码
 */

static int init_tiled_ch_bufs(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    int ret = 0;

    if (IPU_PIX_FMT_TILED_NV12 == t->input.format) {
        ret = init_tiled_buf(ipu, t, t->set.ic_chan, INPUT_CHAN);
        CHECK_RETCODE(ret < 0, "init tiled_ch", t->state, done, ret);
    } else if (IPU_PIX_FMT_TILED_NV12F == t->input.format) {
        ret = init_tiled_buf(ipu, t, t->set.ic_chan, INPUT_CHAN);
        CHECK_RETCODE(ret < 0, "init tiled_ch-c", t->state, done, ret);
        ret = init_tiled_buf(ipu, t, t->set.vdi_ic_p_chan,
                             INPUT_CHAN_VDI_P);
        CHECK_RETCODE(ret < 0, "init tiled_ch-p", t->state, done, ret);
        ret = init_tiled_buf(ipu, t, t->set.vdi_ic_n_chan,
                             INPUT_CHAN_VDI_N);
        CHECK_RETCODE(ret < 0, "init tiled_ch-n", t->state, done, ret);
    } else {
        ret = -EINVAL;
        dev_err(t->dev, "ERR[no-0x%x] invalid fmt:0x%x!\n",
                t->task_no, t->input.format);
    }

done:
    return ret;
}

/**
 * @brief 初始化 IC/VDI 通道及其全部输入、叠加与输出缓冲区
 *
 * @details 若任务同时需要旋转，IC 的输出先落到中间旋转缓冲（r_* 字段），
 *          否则直接落到最终输出缓冲；两种情况的格式、宽高、跨度与旋转参数
 *          分别取自 set 中的对应字段。
 *          随后填写 mem_prp_vf_mem 参数：输入/输出尺寸与格式、运动模式、
 *          条带缩放比；叠加使能时补充图形格式、图形合成、全局/局部 alpha
 *          与 colorkey；去隔行使能时按 field_fmt 选择顶场或底场，并按
 *          RATE_EN 取出帧序号。
 *          非 VDOA_ONLY 任务初始化 IC 通道，三场去隔行时再初始化前一场与
 *          后一场通道；tiled 输入交由 init_tiled_ch_bufs() 处理，普通输入则
 *          根据顶/底场与帧序号在 paddr、paddr_n 之间挑选当前、前、后场地址。
 *          之后依次初始化叠加图形缓冲、局部 alpha 缓冲与（非 VDOA_ONLY 时的）
 *          输出缓冲；条带模式且为 VDI_VF 任务时把 MEM_VDOA_MEM 链接到 IC 通道。
 *          任一阶段失败都会把具体状态写入 t->state 并返回。
 *
 * @param[in] ipu IPU 实例
 * @param[in] t 任务条目
 *
 * @return 成功返回 0，否则返回底层调用的负错误码
 */

static int init_ic(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    int ret = 0;
    ipu_channel_params_t params;
    dma_addr_t inbuf = 0, ovbuf = 0, ov_alp_buf = 0;
    dma_addr_t inbuf_p = 0, inbuf_n = 0;
    dma_addr_t outbuf = 0;
    int out_uoff = 0, out_voff = 0, out_rot;
    int out_w = 0, out_h = 0, out_stride;
    int out_fmt;
    uint32_t vdi_frame_idx = 0;

    memset(&params, 0, sizeof(params));

    /* is it need link a rot channel */
    if (ic_and_rot(t->set.mode)) {
        outbuf = t->set.r_paddr;
        out_w = t->set.r_width;
        out_h = t->set.r_height;
        out_stride = t->set.r_stride;
        out_fmt = t->set.r_fmt;
        out_uoff = 0;
        out_voff = 0;
        out_rot = IPU_ROTATE_NONE;
    } else {
        outbuf = t->output.paddr + t->set.o_off;
        out_w = t->output.crop.w;
        out_h = t->output.crop.h;
        out_stride = t->set.ostride;
        out_fmt = t->output.format;
        out_uoff = t->set.o_uoff;
        out_voff = t->set.o_voff;
        out_rot = t->output.rotate;
    }

    /* settings */
    params.mem_prp_vf_mem.in_width = t->input.crop.w;
    params.mem_prp_vf_mem.out_width = out_w;
    params.mem_prp_vf_mem.in_height = t->input.crop.h;
    params.mem_prp_vf_mem.out_height = out_h;
    params.mem_prp_vf_mem.in_pixel_fmt = t->input.format;
    params.mem_prp_vf_mem.out_pixel_fmt = out_fmt;
    params.mem_prp_vf_mem.motion_sel = t->input.deinterlace.motion;

    params.mem_prp_vf_mem.outh_resize_ratio =
        t->set.sp_setting.outh_resize_ratio;
    params.mem_prp_vf_mem.outv_resize_ratio =
        t->set.sp_setting.outv_resize_ratio;

    if (t->overlay_en) {
        params.mem_prp_vf_mem.in_g_pixel_fmt = t->overlay.format;
        params.mem_prp_vf_mem.graphics_combine_en = 1;

        if (t->overlay.alpha.mode == IPU_ALPHA_MODE_GLOBAL)
            params.mem_prp_vf_mem.global_alpha_en = 1;
        else if (t->overlay.alpha.loc_alp_paddr)
            params.mem_prp_vf_mem.alpha_chan_en = 1;

        /* otherwise, alpha bending per pixel is used. */
        params.mem_prp_vf_mem.alpha = t->overlay.alpha.gvalue;

        if (t->overlay.colorkey.enable) {
            params.mem_prp_vf_mem.key_color_en = 1;
            params.mem_prp_vf_mem.key_color = t->overlay.colorkey.value;
        }
    }

    if (t->input.deinterlace.enable) {
        if (t->input.deinterlace.field_fmt & IPU_DEINTERLACE_FIELD_MASK)
            params.mem_prp_vf_mem.field_fmt =
                IPU_DEINTERLACE_FIELD_BOTTOM;
        else
            params.mem_prp_vf_mem.field_fmt =
                IPU_DEINTERLACE_FIELD_TOP;

        if (t->input.deinterlace.field_fmt & IPU_DEINTERLACE_RATE_EN)
            vdi_frame_idx = t->input.deinterlace.field_fmt &
                            IPU_DEINTERLACE_RATE_FRAME1;
    }

    if (t->set.mode & VDOA_MODE)
        ipu->vdoa_en = 1;

    /* init channels */
    if (!(t->set.task & VDOA_ONLY)) {
        ret = ipu_init_channel(ipu, t->set.ic_chan, &params);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_FAIL;
            goto done;
        }
    }

    if (deinterlace_3_field(t)) {
        ret = ipu_init_channel(ipu, t->set.vdi_ic_p_chan, &params);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_FAIL;
            goto done;
        }

        ret = ipu_init_channel(ipu, t->set.vdi_ic_n_chan, &params);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_FAIL;
            goto done;
        }
    }

    /* init channel bufs */
    if ((IPU_PIX_FMT_TILED_NV12 == t->input.format) ||
            (IPU_PIX_FMT_TILED_NV12F == t->input.format)) {
        ret = init_tiled_ch_bufs(ipu, t);

        if (ret < 0)
            goto done;
    } else {
        if ((deinterlace_3_field(t)) &&
                (IPU_PIX_FMT_TILED_NV12F != t->input.format)) {
            if (params.mem_prp_vf_mem.field_fmt ==
                    IPU_DEINTERLACE_FIELD_TOP) {
                if (vdi_frame_idx) {
                    inbuf_p = t->input.paddr + t->set.istride +
                              t->set.i_off;
                    inbuf = t->input.paddr_n + t->set.i_off;
                    inbuf_n = t->input.paddr_n + t->set.istride +
                              t->set.i_off;
                    params.mem_prp_vf_mem.field_fmt =
                        IPU_DEINTERLACE_FIELD_BOTTOM;
                } else {
                    inbuf_p = t->input.paddr + t->set.i_off;
                    inbuf = t->input.paddr + t->set.istride + t->set.i_off;
                    inbuf_n = t->input.paddr_n + t->set.i_off;
                }
            } else {
                if (vdi_frame_idx) {
                    inbuf_p = t->input.paddr + t->set.i_off;
                    inbuf = t->input.paddr_n + t->set.istride + t->set.i_off;
                    inbuf_n = t->input.paddr_n + t->set.i_off;
                    params.mem_prp_vf_mem.field_fmt =
                        IPU_DEINTERLACE_FIELD_TOP;
                } else {
                    inbuf_p = t->input.paddr + t->set.istride +
                              t->set.i_off;
                    inbuf = t->input.paddr + t->set.i_off;
                    inbuf_n = t->input.paddr_n + t->set.istride +
                              t->set.i_off;
                }
            }
        } else {
            if (t->input.deinterlace.enable) {
                if (params.mem_prp_vf_mem.field_fmt ==
                        IPU_DEINTERLACE_FIELD_TOP) {
                    if (vdi_frame_idx) {
                        inbuf = t->input.paddr + t->set.istride + t->set.i_off;
                        params.mem_prp_vf_mem.field_fmt =
                            IPU_DEINTERLACE_FIELD_BOTTOM;
                    } else
                        inbuf = t->input.paddr + t->set.i_off;
                } else {
                    if (vdi_frame_idx) {
                        inbuf = t->input.paddr + t->set.i_off;
                        params.mem_prp_vf_mem.field_fmt =
                            IPU_DEINTERLACE_FIELD_TOP;
                    } else
                        inbuf = t->input.paddr + t->set.istride + t->set.i_off;
                }
            } else
                inbuf = t->input.paddr + t->set.i_off;
        }

        if (t->overlay_en)
            ovbuf = t->overlay.paddr + t->set.ov_off;
    }

    if (t->overlay_en && (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL))
        ov_alp_buf = t->overlay.alpha.loc_alp_paddr
                     + t->set.ov_alpha_off;

    if ((IPU_PIX_FMT_TILED_NV12 != t->input.format) &&
            (IPU_PIX_FMT_TILED_NV12F != t->input.format)) {
        ret = ipu_init_channel_buffer(ipu,
                                      t->set.ic_chan,
                                      IPU_INPUT_BUFFER,
                                      t->input.format,
                                      t->input.crop.w,
                                      t->input.crop.h,
                                      t->set.istride,
                                      IPU_ROTATE_NONE,
                                      inbuf,
                                      0,
                                      0,
                                      t->set.i_uoff,
                                      t->set.i_voff);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }
    }

    if (deinterlace_3_field(t) &&
            (IPU_PIX_FMT_TILED_NV12F != t->input.format)) {
        ret = ipu_init_channel_buffer(ipu,
                                      t->set.vdi_ic_p_chan,
                                      IPU_INPUT_BUFFER,
                                      t->input.format,
                                      t->input.crop.w,
                                      t->input.crop.h,
                                      t->set.istride,
                                      IPU_ROTATE_NONE,
                                      inbuf_p,
                                      0,
                                      0,
                                      t->set.i_uoff,
                                      t->set.i_voff);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }

        ret = ipu_init_channel_buffer(ipu,
                                      t->set.vdi_ic_n_chan,
                                      IPU_INPUT_BUFFER,
                                      t->input.format,
                                      t->input.crop.w,
                                      t->input.crop.h,
                                      t->set.istride,
                                      IPU_ROTATE_NONE,
                                      inbuf_n,
                                      0,
                                      0,
                                      t->set.i_uoff,
                                      t->set.i_voff);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }
    }

    if (t->overlay_en) {
        ret = ipu_init_channel_buffer(ipu,
                                      t->set.ic_chan,
                                      IPU_GRAPH_IN_BUFFER,
                                      t->overlay.format,
                                      t->overlay.crop.w,
                                      t->overlay.crop.h,
                                      t->set.ovstride,
                                      IPU_ROTATE_NONE,
                                      ovbuf,
                                      0,
                                      0,
                                      t->set.ov_uoff,
                                      t->set.ov_voff);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }
    }

    if (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL) {
        ret = ipu_init_channel_buffer(ipu,
                                      t->set.ic_chan,
                                      IPU_ALPHA_IN_BUFFER,
                                      IPU_PIX_FMT_GENERIC,
                                      t->overlay.crop.w,
                                      t->overlay.crop.h,
                                      t->set.ov_alpha_stride,
                                      IPU_ROTATE_NONE,
                                      ov_alp_buf,
                                      0,
                                      0,
                                      0, 0);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }
    }

    if (!(t->set.task & VDOA_ONLY)) {
        ret = ipu_init_channel_buffer(ipu,
                                      t->set.ic_chan,
                                      IPU_OUTPUT_BUFFER,
                                      out_fmt,
                                      out_w,
                                      out_h,
                                      out_stride,
                                      out_rot,
                                      outbuf,
                                      0,
                                      0,
                                      out_uoff,
                                      out_voff);

        if (ret < 0) {
            t->state = STATE_INIT_CHAN_BUF_FAIL;
            goto done;
        }
    }

    if ((t->set.mode & VDOA_BAND_MODE) && (t->set.task & VDI_VF)) {
        ret = ipu_link_channels(ipu, MEM_VDOA_MEM, t->set.ic_chan);
        CHECK_RETCODE(ret < 0, "ipu_link_ch vdoa_ic",
                      STATE_LINK_CHAN_FAIL, done, ret);
    }

done:
    return ret;
}

/**
 * @brief 解除 VDOA 与 IC 的链接并销毁 IC/VDI 通道
 *
 * @details 条带模式且为 VDI_VF 任务时先解除 MEM_VDOA_MEM 到 IC 通道的链接
 *          （失败仅记录状态，不中断流程），再销毁 IC 通道；三场去隔行时
 *          继续销毁前一场与后一场通道。
 *
 * @param[in] ipu IPU 实例
 * @param[in] t 任务条目
 */

static void uninit_ic(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    int ret;

    if ((t->set.mode & VDOA_BAND_MODE) && (t->set.task & VDI_VF)) {
        ret = ipu_unlink_channels(ipu, MEM_VDOA_MEM, t->set.ic_chan);
        CHECK_RETCODE_CONT(ret < 0, "ipu_unlink_ch vdoa_ic",
                           STATE_UNLINK_CHAN_FAIL, ret);
    }

    ipu_uninit_channel(ipu, t->set.ic_chan);

    if (deinterlace_3_field(t)) {
        ipu_uninit_channel(ipu, t->set.vdi_ic_p_chan);
        ipu_uninit_channel(ipu, t->set.vdi_ic_n_chan);
    }
}

/**
 * @brief 初始化旋转通道及其输入、输出缓冲区
 *
 * @details 先初始化旋转通道；若任务同时含 IC/VDI，输入取自中间缓冲 r_*
 *          （偏移为 0），否则取自原始输入缓冲及其偏移。输出缓冲使用最终
 *          输出地址与偏移，旋转角度在输入缓冲区上设置，输出缓冲区不再旋转。
 *
 * @param[in] ipu IPU 实例
 * @param[in] t 任务条目
 *
 * @return 成功返回 0，通道或缓冲区初始化失败返回负错误码
 */

static int init_rot(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    int ret = 0;
    dma_addr_t inbuf = 0, outbuf = 0;
    int in_uoff = 0, in_voff = 0;
    int in_fmt, in_width, in_height, in_stride;

    /* init channel */
    ret = ipu_init_channel(ipu, t->set.rot_chan, NULL);

    if (ret < 0) {
        t->state = STATE_INIT_CHAN_FAIL;
        goto done;
    }

    /* init channel buf */
    /* is it need link to a ic channel */
    if (ic_and_rot(t->set.mode)) {
        in_fmt = t->set.r_fmt;
        in_width = t->set.r_width;
        in_height = t->set.r_height;
        in_stride = t->set.r_stride;
        inbuf = t->set.r_paddr;
        in_uoff = 0;
        in_voff = 0;
    } else {
        in_fmt = t->input.format;
        in_width = t->input.crop.w;
        in_height = t->input.crop.h;
        in_stride = t->set.istride;
        inbuf = t->input.paddr + t->set.i_off;
        in_uoff = t->set.i_uoff;
        in_voff = t->set.i_voff;
    }

    outbuf = t->output.paddr + t->set.o_off;

    ret = ipu_init_channel_buffer(ipu,
                                  t->set.rot_chan,
                                  IPU_INPUT_BUFFER,
                                  in_fmt,
                                  in_width,
                                  in_height,
                                  in_stride,
                                  t->output.rotate,
                                  inbuf,
                                  0,
                                  0,
                                  in_uoff,
                                  in_voff);

    if (ret < 0) {
        t->state = STATE_INIT_CHAN_BUF_FAIL;
        goto done;
    }

    ret = ipu_init_channel_buffer(ipu,
                                  t->set.rot_chan,
                                  IPU_OUTPUT_BUFFER,
                                  t->output.format,
                                  t->output.crop.w,
                                  t->output.crop.h,
                                  t->set.ostride,
                                  IPU_ROTATE_NONE,
                                  outbuf,
                                  0,
                                  0,
                                  t->set.o_uoff,
                                  t->set.o_voff);

    if (ret < 0) {
        t->state = STATE_INIT_CHAN_BUF_FAIL;
        goto done;
    }

done:
    return ret;
}

/**
 * @brief 销毁任务使用的旋转通道
 *
 * @param[in] ipu IPU 实例
 * @param[in] t 任务条目
 */

static void uninit_rot(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    ipu_uninit_channel(ipu, t->set.rot_chan);
}

/**
 * @brief 为任务挑选用于等待处理完成的 IPU 中断号
 *
 * @details 仅 IC/VDI 模式使用 IC 通道，否则使用旋转通道；再按通道类型映射到
 *          对应的输出 EOF 中断：VF 旋转、PP 旋转、VF（含 VDI+PRF VF）输出、
 *          PP 输出、VDIC 输出。其余通道返回 -EINVAL。
 *
 * @param[in] t 任务条目
 *
 * @return 非负中断号，无法映射时返回 -EINVAL
 */

static int get_irq(struct ipu_task_entry *t)
{
    int irq;
    ipu_channel_t chan;

    if (only_ic(t->set.mode))
        chan = t->set.ic_chan;
    else
        chan = t->set.rot_chan;

    switch (chan) {
    case MEM_ROT_VF_MEM:
        irq = IPU_IRQ_PRP_VF_ROT_OUT_EOF;
        break;

    case MEM_ROT_PP_MEM:
        irq = IPU_IRQ_PP_ROT_OUT_EOF;
        break;

    case MEM_VDI_PRP_VF_MEM:
    case MEM_PRP_VF_MEM:
        irq = IPU_IRQ_PRP_VF_OUT_EOF;
        break;

    case MEM_PP_MEM:
        irq = IPU_IRQ_PP_OUT_EOF;
        break;

    case MEM_VDI_MEM:
        irq = IPU_IRQ_VDIC_OUT_EOF;
        break;

    default:
        irq = -EINVAL;
    }

    return irq;
}

/**
 * @brief 通道输出 EOF 中断处理函数
 *
 * @details dev_id 即等待该中断的任务条目：记录中断到达时刻（性能统计开启时）
 *          后完成其 irq_comp，唤醒在 do_task() 中等待的线程。不读取硬件状态，
 *          也不做其他处理。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 任务条目指针
 *
 * @return IRQ_HANDLED
 */

static irqreturn_t task_irq_handler(int irq, void *dev_id)
{
    struct ipu_task_entry *prev_tsk = dev_id;

    CHECK_PERF(&prev_tsk->ts_inirq);
    complete(&prev_tsk->irq_comp);
    dev_dbg(prev_tsk->dev, "[0x%p] no-0x%x in-irq!",
            prev_tsk, prev_tsk->task_no);

    return IRQ_HANDLED;
}

/**
 * @brief 拼接去隔行上下拆分后位于画面中缝的两个半帧
 *
 * @details 上下拆分时每半帧只输出一半行，需要把两个子任务各自产生的中缝
 *          区域互换拼接。函数在父任务的 vdic_lock 保护下工作：
 *          - 由 task_no 低 4 位取出条带类型，高位移出帧号；
 *          - 行宽在打包 YUV（YUYV/UYVY）时按整像素字节计算，否则取裁剪宽度；
 *          - 需搬移行数为（输出裁剪高减上下分割线）的一半，非正数则报错返回；
 *          - 需要搬移的字节数或行数变化时重新分配父任务的两块临时缓冲；
 *          - 输出缓冲位于有效页时用 page_address 取虚拟地址，否则 ioremap_nocache；
 *          - UP/DOWN 及带 LEFT 的条带使用 buf0，带 RIGHT 的条带使用 buf1：
 *            第一次到达的子任务把中缝半帧搬到临时缓冲并置位 filled 标志，
 *            第二次到达的子任务把缓冲内容写回中缝另一侧，随后清除标志；
 *            搬移前后分别对源、目的区域做 dmac 与 outer cache 刷新。
 *          使用 ioremap 得到的地址在结束时 iounmap。
 *
 * @param[in] ipu IPU 实例（未使用）
 * @param[in] t 拆分出的子任务条目
 */
static void vdi_split_process(struct ipu_soc *ipu, struct ipu_task_entry *t)
{
    uint32_t vdi_size;
    uint32_t vdi_save_lines;
    uint32_t stripe_mode;
    uint32_t task_no;
    uint32_t i, offset_addr;
    uint32_t line_size;
    unsigned char  *base_off;
    struct ipu_task_entry *parent = t->parent;
    struct mutex *lock = &parent->vdic_lock;

    if (!parent) {
        dev_err(t->dev, "ERR[0x%x]invalid parent\n", t->task_no);
        return;
    }

    mutex_lock(lock);
    stripe_mode = t->task_no & 0xf;
    task_no = t->task_no >> 4;

    /* Save both luma and chroma part for interleaved YUV(e.g. YUYV).
     * Save luma part for non-interleaved and partial-interleaved
     * YUV format (e.g NV12 and YV12). */
    if (t->output.format == IPU_PIX_FMT_YUYV ||
            t->output.format == IPU_PIX_FMT_UYVY)
        line_size = t->output.crop.w * fmt_to_bpp(t->output.format)/8;
    else
        line_size = t->output.crop.w;

    vdi_save_lines = (t->output.crop.h - t->set.sp_setting.ud_split_line)/2;
    vdi_size = vdi_save_lines * line_size;

    if (vdi_save_lines <= 0) {
        dev_err(t->dev, "[0x%p] vdi_save_line error\n", (void *)t);
        mutex_unlock(lock);
        return;
    }

    /*check vditmpbuf buffer have alloced or buffer size is changed */
    if ((vdi_save_lines != parent->old_save_lines) ||
            (vdi_size != parent->old_size)) {
        if (parent->vditmpbuf[0] != NULL)
            kfree(parent->vditmpbuf[0]);

        if (parent->vditmpbuf[1] != NULL)
            kfree(parent->vditmpbuf[1]);

        parent->vditmpbuf[0] = kmalloc(vdi_size, GFP_KERNEL);

        if (parent->vditmpbuf[0] == NULL) {
            dev_err(t->dev,
                    "[0x%p]Falied Alloc vditmpbuf[0]\n", (void *)t);
            mutex_unlock(lock);
            return;
        }

        memset(parent->vditmpbuf[0], 0, vdi_size);

        parent->vditmpbuf[1] = kmalloc(vdi_size, GFP_KERNEL);

        if (parent->vditmpbuf[1] == NULL) {
            dev_err(t->dev,
                    "[0x%p]Falied Alloc vditmpbuf[1]\n", (void *)t);
            mutex_unlock(lock);
            return;
        }

        memset(parent->vditmpbuf[1], 0, vdi_size);

        parent->old_save_lines = vdi_save_lines;
        parent->old_size = vdi_size;
    }

    if (pfn_valid(t->output.paddr >> PAGE_SHIFT)) {
        base_off = page_address(pfn_to_page(t->output.paddr >> PAGE_SHIFT));
        base_off += t->output.paddr & ((1 << PAGE_SHIFT) - 1);
    } else {
        base_off = (char *)ioremap_nocache(t->output.paddr,
                                           t->output.width * t->output.height *
                                           fmt_to_bpp(t->output.format)/8);
    }

    if (base_off == NULL) {
        dev_err(t->dev, "ERR[0x%p]Failed get virtual address\n", t);
        mutex_unlock(lock);
        return;
    }

    /* UP stripe or UP&LEFT stripe */
    if ((stripe_mode == UP_STRIPE) ||
            (stripe_mode == (UP_STRIPE | LEFT_STRIPE))) {
        if (!parent->buf0filled) {
            offset_addr = t->set.o_off +
                          t->set.sp_setting.ud_split_line*t->set.ostride;
            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + vdi_size);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + vdi_size);

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(parent->vditmpbuf[0] + i*line_size,
                       base_off + offset_addr +
                       i*t->set.ostride, line_size);

            parent->buf0filled = true;
        } else {
            offset_addr = t->set.o_off + (t->output.crop.h -
                                          vdi_save_lines) * t->set.ostride;

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(base_off + offset_addr + i*t->set.ostride,
                       parent->vditmpbuf[0] + i*line_size, line_size);

            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + i*t->set.ostride);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + i*t->set.ostride);
            parent->buf0filled = false;
        }
    }
    /*Down stripe or Down&Left stripe*/
    else if ((stripe_mode == DOWN_STRIPE) ||
             (stripe_mode == (DOWN_STRIPE | LEFT_STRIPE))) {
        if (!parent->buf0filled) {
            offset_addr = t->set.o_off + vdi_save_lines*t->set.ostride;
            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + vdi_size);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + vdi_size);

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(parent->vditmpbuf[0] + i*line_size,
                       base_off + offset_addr + i*t->set.ostride,
                       line_size);

            parent->buf0filled = true;
        } else {
            offset_addr = t->set.o_off;

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(base_off + offset_addr + i*t->set.ostride,
                       parent->vditmpbuf[0] + i*line_size,
                       line_size);

            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + i*t->set.ostride);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + i*t->set.ostride);
            parent->buf0filled = false;
        }
    }
    /*Up&Right stripe*/
    else if (stripe_mode == (UP_STRIPE | RIGHT_STRIPE)) {
        if (!parent->buf1filled) {
            offset_addr = t->set.o_off +
                          t->set.sp_setting.ud_split_line*t->set.ostride;
            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + vdi_size);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + vdi_size);

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(parent->vditmpbuf[1] + i*line_size,
                       base_off + offset_addr + i*t->set.ostride,
                       line_size);

            parent->buf1filled = true;
        } else {
            offset_addr = t->set.o_off +
                          (t->output.crop.h - vdi_save_lines)*t->set.ostride;

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(base_off + offset_addr + i*t->set.ostride,
                       parent->vditmpbuf[1] + i*line_size,
                       line_size);

            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + i*t->set.ostride);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + i*t->set.ostride);
            parent->buf1filled = false;
        }
    }
    /*Down stripe or Down&Right stript*/
    else if (stripe_mode == (DOWN_STRIPE | RIGHT_STRIPE)) {
        if (!parent->buf1filled) {
            offset_addr = t->set.o_off + vdi_save_lines*t->set.ostride;
            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + vdi_save_lines*t->set.ostride);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + vdi_save_lines*t->set.ostride);

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(parent->vditmpbuf[1] + i*line_size,
                       base_off + offset_addr + i*t->set.ostride,
                       line_size);

            parent->buf1filled = true;
        } else {
            offset_addr = t->set.o_off;

            for (i = 0; i < vdi_save_lines; i++)
                memcpy(base_off + offset_addr + i*t->set.ostride,
                       parent->vditmpbuf[1] + i*line_size,
                       line_size);

            dmac_flush_range(base_off + offset_addr,
                             base_off + offset_addr + vdi_save_lines*t->set.ostride);
            outer_flush_range(t->output.paddr + offset_addr,
                              t->output.paddr + offset_addr + vdi_save_lines*t->set.ostride);
            parent->buf1filled = false;
        }
    }

    if (!pfn_valid(t->output.paddr >> PAGE_SHIFT))
        iounmap(base_off);

    mutex_unlock(lock);
}

/**
 * @brief 释放任务占用的中断、DMA 缓冲、通道及临时资源
 *
 * @details 去隔行使能、任务成功且条带含上下方向时，先调用
 *          vdi_split_process() 完成中缝拼接；随后释放中断、释放 VDOA 输出
 *          DMA 缓冲，并按模式关闭通道：仅 IC 时关 IC 与三场的 P/N 通道，
 *          仅旋转时关旋转通道，IC+旋转时先解链接再依次关旋转、IC 与 P/N。
 *          关闭过程中的错误仅通过 CHECK_RETCODE_CONT 记录状态，不中断流程；
 *          最后销毁相应通道并做性能统计。
 *
 * @param[in] t 任务条目
 * @param[in] fail 非 0 表示任务已失败，跳过去隔行拼接
 *
 * @note 函数末尾无条件把 t->state 置为 STATE_OK，会覆盖前面
 *       STATE_DISABLE_CHAN_FAIL / STATE_UNLINK_CHAN_FAIL 的记录。
 *       属代码现状，本批仅登记不改。
 */

static void do_task_release(struct ipu_task_entry *t, int fail)
{
    int ret;
    struct ipu_soc *ipu = t->ipu;

    if (t->input.deinterlace.enable && !fail &&
            (t->task_no & (UP_STRIPE | DOWN_STRIPE)))
        vdi_split_process(ipu, t);

    ipu_free_irq(ipu, t->irq, t);

    if (t->vdoa_dma.vaddr)
        dma_free_coherent(t->dev,
                          t->vdoa_dma.size,
                          t->vdoa_dma.vaddr,
                          t->vdoa_dma.paddr);

    if (only_ic(t->set.mode)) {
        ret = ipu_disable_channel(ipu, t->set.ic_chan, true);
        CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch only_ic",
                           STATE_DISABLE_CHAN_FAIL, ret);

        if (deinterlace_3_field(t)) {
            ret = ipu_disable_channel(ipu, t->set.vdi_ic_p_chan,
                                      true);
            CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch only_ic_p",
                               STATE_DISABLE_CHAN_FAIL, ret);
            ret = ipu_disable_channel(ipu, t->set.vdi_ic_n_chan,
                                      true);
            CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch only_ic_n",
                               STATE_DISABLE_CHAN_FAIL, ret);
        }
    } else if (only_rot(t->set.mode)) {
        ret = ipu_disable_channel(ipu, t->set.rot_chan, true);
        CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch only_rot",
                           STATE_DISABLE_CHAN_FAIL, ret);
    } else if (ic_and_rot(t->set.mode)) {
        ret = ipu_unlink_channels(ipu, t->set.ic_chan, t->set.rot_chan);
        CHECK_RETCODE_CONT(ret < 0, "ipu_unlink_ch",
                           STATE_UNLINK_CHAN_FAIL, ret);
        ret = ipu_disable_channel(ipu, t->set.rot_chan, true);
        CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch ic_and_rot-rot",
                           STATE_DISABLE_CHAN_FAIL, ret);
        ret = ipu_disable_channel(ipu, t->set.ic_chan, true);
        CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch ic_and_rot-ic",
                           STATE_DISABLE_CHAN_FAIL, ret);

        if (deinterlace_3_field(t)) {
            ret = ipu_disable_channel(ipu, t->set.vdi_ic_p_chan,
                                      true);
            CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch icrot-ic-p",
                               STATE_DISABLE_CHAN_FAIL, ret);
            ret = ipu_disable_channel(ipu, t->set.vdi_ic_n_chan,
                                      true);
            CHECK_RETCODE_CONT(ret < 0, "ipu_disable_ch icrot-ic-n",
                               STATE_DISABLE_CHAN_FAIL, ret);
        }
    }

    if (only_ic(t->set.mode))
        uninit_ic(ipu, t);
    else if (only_rot(t->set.mode))
        uninit_rot(ipu, t);
    else if (ic_and_rot(t->set.mode)) {
        uninit_ic(ipu, t);
        uninit_rot(ipu, t);
    }

    t->state = STATE_OK;
    CHECK_PERF(&t->ts_rel);
    return;
}

/**
 * @brief 执行仅由 VDOA 完成的 tiled 到光栅格式转换任务
 *
 * @details 以 NULL 作为 IPU 实例初始化 tiled 通道缓冲区（内部只配置 VDOA，
 *          输出直接写入任务给定的输出缓冲），随后启动 VDOA 并按默认超时
 *          VDOA_DEF_TIMEOUT_MS 等待完成，最后停止 VDOA。成功时状态置
 *          STATE_OK，任一步失败则记录对应状态。
 *
 * @param[in] t 任务条目
 */

static void do_task_vdoa_only(struct ipu_task_entry *t)
{
    int ret;

    ret = init_tiled_ch_bufs(NULL, t);
    CHECK_RETCODE(ret < 0, "do_vdoa_only", STATE_ERR, out, ret);
    ret = vdoa_start(t->vdoa_handle, VDOA_DEF_TIMEOUT_MS);
    vdoa_stop(t->vdoa_handle);
    CHECK_RETCODE(ret < 0, "vdoa_wait4complete, do_vdoa_only",
                  STATE_VDOA_IRQ_TIMEOUT, out, ret);

    t->state = STATE_OK;
out:
    return;
}

/**
 * @brief 在单个 IPU 上完成一次任务的通道配置、启动与等待
 *
 * @details 任务没有绑定 IPU 时直接置 STATE_NO_IPU 返回。初始化完成量并打印
 *          任务信息后：
 *          - 依据任务位选择 IC 通道（PP、VF、VDI+PRP VF，条带模式用
 *            MEM_VDI_MEM，三场时另选 P/N 通道）与旋转通道；
 *          - 按 task_id 检查对应通路是否忙，忙则置 STATE_IPU_BUSY，非法
 *            task_id 直接报错返回；随后取得中断号；
 *          - 按模式配置通道：仅 IC 调 init_ic()，仅旋转调 init_rot()，
 *            IC+旋转则先按旋转角度确定中间缓冲宽高与大小（必要时重分配
 *            ipu->rot_dma 对应槽位）再初始化两个通道并互链；
 *          - 申请中断后使能通道，并按模式选择输出、叠加图形、局部 alpha、
 *            输入缓冲区（三场去隔行用 ipu_select_multi_vdi_buffer 一次性
 *            选择多场）；
 *          - 需要拆分时先把状态置为 STATE_IN_PROGRESS；条带模式下启动 VDOA；
 *          - 在 irq_comp 上等待中断，超时时间为 timeout 减 DEF_DELAY_MS。
 *          各阶段失败均跳转到统一的 chan_rel 标签，停止 VDOA 后调用
 *          do_task_release()，并以状态是否达到 STATE_ERR 作为失败标志。
 *
 * @param[in] t 任务条目
 *
 * @note 通道配置阶段失败时同样会走到 chan_rel 并调用 do_task_release()，
 *       此时中断尚未申请、通道也未使能，仍会执行 ipu_free_irq() 与
 *       关通道/销毁通道操作。属代码现状，本批仅登记不改。
 */

static void do_task(struct ipu_task_entry *t)
{
    int r_size;
    int irq;
    int ret;
    uint32_t busy;
    struct ipu_soc *ipu = t->ipu;

    CHECK_PERF(&t->ts_dotask);

    if (!ipu) {
        t->state = STATE_NO_IPU;
        return;
    }

    init_completion(&t->irq_comp);
    dev_dbg(ipu->dev, "[0x%p]Do task no:0x%x: id %d\n", (void *)t,
            t->task_no, t->task_id);
    dump_task_info(t);

    if (t->set.task & IC_PP) {
        t->set.ic_chan = MEM_PP_MEM;
        dev_dbg(ipu->dev, "[0x%p]ic channel MEM_PP_MEM\n", (void *)t);
    } else if (t->set.task & IC_VF) {
        t->set.ic_chan = MEM_PRP_VF_MEM;
        dev_dbg(ipu->dev, "[0x%p]ic channel MEM_PRP_VF_MEM\n", (void *)t);
    } else if (t->set.task & VDI_VF) {
        if (t->set.mode & VDOA_BAND_MODE) {
            t->set.ic_chan = MEM_VDI_MEM;

            if (deinterlace_3_field(t)) {
                t->set.vdi_ic_p_chan = MEM_VDI_MEM_P;
                t->set.vdi_ic_n_chan = MEM_VDI_MEM_N;
            }

            dev_dbg(ipu->dev, "[0x%p]ic ch MEM_VDI_MEM\n",
                    (void *)t);
        } else {
            t->set.ic_chan = MEM_VDI_PRP_VF_MEM;

            if (deinterlace_3_field(t)) {
                t->set.vdi_ic_p_chan = MEM_VDI_PRP_VF_MEM_P;
                t->set.vdi_ic_n_chan = MEM_VDI_PRP_VF_MEM_N;
            }

            dev_dbg(ipu->dev,
                    "[0x%p]ic ch MEM_VDI_PRP_VF_MEM\n", t);
        }
    }

    if (t->set.task & ROT_PP) {
        t->set.rot_chan = MEM_ROT_PP_MEM;
        dev_dbg(ipu->dev, "[0x%p]rot channel MEM_ROT_PP_MEM\n", (void *)t);
    } else if (t->set.task & ROT_VF) {
        t->set.rot_chan = MEM_ROT_VF_MEM;
        dev_dbg(ipu->dev, "[0x%p]rot channel MEM_ROT_VF_MEM\n", (void *)t);
    }

    if (t->task_id == IPU_TASK_ID_VF)
        busy = ic_vf_pp_is_busy(ipu, true);
    else if (t->task_id == IPU_TASK_ID_PP)
        busy = ic_vf_pp_is_busy(ipu, false);
    else {
        dev_err(ipu->dev, "ERR[no:0x%x]ipu task_id:%d invalid!\n",
                t->task_no, t->task_id);
        return;
    }

    if (busy) {
        dev_err(ipu->dev, "ERR[0x%p-no:0x%x]ipu task_id:%d busy!\n",
                (void *)t, t->task_no, t->task_id);
        t->state = STATE_IPU_BUSY;
        return;
    }

    irq = get_irq(t);

    if (irq < 0) {
        t->state = STATE_NO_IRQ;
        return;
    }

    t->irq = irq;

    /* channel setup */
    if (only_ic(t->set.mode)) {
        dev_dbg(t->dev, "[0x%p]only ic mode\n", (void *)t);
        ret = init_ic(ipu, t);
        CHECK_RETCODE(ret < 0, "init_ic only_ic",
                      t->state, chan_setup, ret);
    } else if (only_rot(t->set.mode)) {
        dev_dbg(t->dev, "[0x%p]only rot mode\n", (void *)t);
        ret = init_rot(ipu, t);
        CHECK_RETCODE(ret < 0, "init_rot only_rot",
                      t->state, chan_setup, ret);
    } else if (ic_and_rot(t->set.mode)) {
        int rot_idx = (t->task_id == IPU_TASK_ID_VF) ? 0 : 1;

        dev_dbg(t->dev, "[0x%p]ic + rot mode\n", (void *)t);
        t->set.r_fmt = t->output.format;

        if (t->output.rotate >= IPU_ROTATE_90_RIGHT) {
            t->set.r_width = t->output.crop.h;
            t->set.r_height = t->output.crop.w;
        } else {
            t->set.r_width = t->output.crop.w;
            t->set.r_height = t->output.crop.h;
        }

        t->set.r_stride = t->set.r_width *
                          bytes_per_pixel(t->set.r_fmt);
        r_size = PAGE_ALIGN(t->set.r_width * t->set.r_height
                            * fmt_to_bpp(t->set.r_fmt)/8);

        if (r_size > ipu->rot_dma[rot_idx].size) {
            dev_dbg(t->dev, "[0x%p]realloc rot buffer\n", (void *)t);

            if (ipu->rot_dma[rot_idx].vaddr)
                dma_free_coherent(t->dev,
                                  ipu->rot_dma[rot_idx].size,
                                  ipu->rot_dma[rot_idx].vaddr,
                                  ipu->rot_dma[rot_idx].paddr);

            ipu->rot_dma[rot_idx].size = r_size;
            ipu->rot_dma[rot_idx].vaddr = dma_alloc_coherent(t->dev,
                                          r_size,
                                          &ipu->rot_dma[rot_idx].paddr,
                                          GFP_DMA | GFP_KERNEL);
            CHECK_RETCODE(ipu->rot_dma[rot_idx].vaddr == NULL,
                          "ic_and_rot", STATE_SYS_NO_MEM,
                          chan_setup, -ENOMEM);
        }

        t->set.r_paddr = ipu->rot_dma[rot_idx].paddr;

        dev_dbg(t->dev, "[0x%p]rotation:\n", (void *)t);
        dev_dbg(t->dev, "[0x%p]\tformat = 0x%x\n", (void *)t, t->set.r_fmt);
        dev_dbg(t->dev, "[0x%p]\twidth = %d\n", (void *)t, t->set.r_width);
        dev_dbg(t->dev, "[0x%p]\theight = %d\n", (void *)t, t->set.r_height);
        dev_dbg(t->dev, "[0x%p]\tpaddr = 0x%x\n", (void *)t, t->set.r_paddr);
        dev_dbg(t->dev, "[0x%p]\trstride = %d\n", (void *)t, t->set.r_stride);

        ret = init_ic(ipu, t);
        CHECK_RETCODE(ret < 0, "init_ic ic_and_rot",
                      t->state, chan_setup, ret);
        ret = init_rot(ipu, t);
        CHECK_RETCODE(ret < 0, "init_rot ic_and_rot",
                      t->state, chan_setup, ret);
        ret = ipu_link_channels(ipu, t->set.ic_chan,
                                t->set.rot_chan);
        CHECK_RETCODE(ret < 0, "ipu_link_ch ic_and_rot",
                      STATE_LINK_CHAN_FAIL, chan_setup, ret);
    } else {
        dev_err(t->dev, "ERR [0x%p]do task: should not be here\n", t);
        t->state = STATE_ERR;
        return;
    }

    ret = ipu_request_irq(ipu, irq, task_irq_handler, 0, NULL, t);
    CHECK_RETCODE(ret < 0, "ipu_req_irq",
                  STATE_IRQ_FAIL, chan_setup, ret);

    /* enable/start channel */
    if (only_ic(t->set.mode)) {
        ret = ipu_enable_channel(ipu, t->set.ic_chan);
        CHECK_RETCODE(ret < 0, "ipu_enable_ch only_ic",
                      STATE_ENABLE_CHAN_FAIL, chan_en, ret);

        if (deinterlace_3_field(t)) {
            ret = ipu_enable_channel(ipu, t->set.vdi_ic_p_chan);
            CHECK_RETCODE(ret < 0, "ipu_enable_ch only_ic_p",
                          STATE_ENABLE_CHAN_FAIL, chan_en, ret);
            ret = ipu_enable_channel(ipu, t->set.vdi_ic_n_chan);
            CHECK_RETCODE(ret < 0, "ipu_enable_ch only_ic_n",
                          STATE_ENABLE_CHAN_FAIL, chan_en, ret);
        }

        ret = ipu_select_buffer(ipu, t->set.ic_chan, IPU_OUTPUT_BUFFER,
                                0);
        CHECK_RETCODE(ret < 0, "ipu_sel_buf only_ic",
                      STATE_SEL_BUF_FAIL, chan_buf, ret);

        if (t->overlay_en) {
            ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                    IPU_GRAPH_IN_BUFFER, 0);
            CHECK_RETCODE(ret < 0, "ipu_sel_buf only_ic_g",
                          STATE_SEL_BUF_FAIL, chan_buf, ret);

            if (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL) {
                ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                        IPU_ALPHA_IN_BUFFER, 0);
                CHECK_RETCODE(ret < 0, "ipu_sel_buf only_ic_a",
                              STATE_SEL_BUF_FAIL, chan_buf,
                              ret);
            }
        }

        if (!(t->set.mode & VDOA_BAND_MODE)) {
            if (deinterlace_3_field(t))
                ipu_select_multi_vdi_buffer(ipu, 0);
            else {
                ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                        IPU_INPUT_BUFFER, 0);
                CHECK_RETCODE(ret < 0, "ipu_sel_buf only_ic_i",
                              STATE_SEL_BUF_FAIL, chan_buf, ret);
            }
        }
    } else if (only_rot(t->set.mode)) {
        ret = ipu_enable_channel(ipu, t->set.rot_chan);
        CHECK_RETCODE(ret < 0, "ipu_enable_ch only_rot",
                      STATE_ENABLE_CHAN_FAIL, chan_en, ret);
        ret = ipu_select_buffer(ipu, t->set.rot_chan,
                                IPU_OUTPUT_BUFFER, 0);
        CHECK_RETCODE(ret < 0, "ipu_sel_buf only_rot_o",
                      STATE_SEL_BUF_FAIL, chan_buf, ret);
        ret = ipu_select_buffer(ipu, t->set.rot_chan,
                                IPU_INPUT_BUFFER, 0);
        CHECK_RETCODE(ret < 0, "ipu_sel_buf only_rot_i",
                      STATE_SEL_BUF_FAIL, chan_buf, ret);
    } else if (ic_and_rot(t->set.mode)) {
        ret = ipu_enable_channel(ipu, t->set.rot_chan);
        CHECK_RETCODE(ret < 0, "ipu_enable_ch ic_and_rot-rot",
                      STATE_ENABLE_CHAN_FAIL, chan_en, ret);
        ret = ipu_enable_channel(ipu, t->set.ic_chan);
        CHECK_RETCODE(ret < 0, "ipu_enable_ch ic_and_rot-ic",
                      STATE_ENABLE_CHAN_FAIL, chan_en, ret);

        if (deinterlace_3_field(t)) {
            ret = ipu_enable_channel(ipu, t->set.vdi_ic_p_chan);
            CHECK_RETCODE(ret < 0, "ipu_enable_ch ic_and_rot-p",
                          STATE_ENABLE_CHAN_FAIL, chan_en, ret);
            ret = ipu_enable_channel(ipu, t->set.vdi_ic_n_chan);
            CHECK_RETCODE(ret < 0, "ipu_enable_ch ic_and_rot-n",
                          STATE_ENABLE_CHAN_FAIL, chan_en, ret);
        }

        ret = ipu_select_buffer(ipu, t->set.rot_chan,
                                IPU_OUTPUT_BUFFER, 0);
        CHECK_RETCODE(ret < 0, "ipu_sel_buf ic_and_rot-rot-o",
                      STATE_SEL_BUF_FAIL, chan_buf, ret);

        if (t->overlay_en) {
            ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                    IPU_GRAPH_IN_BUFFER, 0);
            CHECK_RETCODE(ret < 0, "ipu_sel_buf ic_and_rot-ic-g",
                          STATE_SEL_BUF_FAIL, chan_buf, ret);

            if (t->overlay.alpha.mode == IPU_ALPHA_MODE_LOCAL) {
                ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                        IPU_ALPHA_IN_BUFFER, 0);
                CHECK_RETCODE(ret < 0, "ipu_sel_buf icrot-ic-a",
                              STATE_SEL_BUF_FAIL,
                              chan_buf, ret);
            }
        }

        ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                IPU_OUTPUT_BUFFER, 0);
        CHECK_RETCODE(ret < 0, "ipu_sel_buf ic_and_rot-ic-o",
                      STATE_SEL_BUF_FAIL, chan_buf, ret);

        if (deinterlace_3_field(t))
            ipu_select_multi_vdi_buffer(ipu, 0);
        else {
            ret = ipu_select_buffer(ipu, t->set.ic_chan,
                                    IPU_INPUT_BUFFER, 0);
            CHECK_RETCODE(ret < 0, "ipu_sel_buf ic_and_rot-ic-i",
                          STATE_SEL_BUF_FAIL, chan_buf, ret);
        }
    }

    if (need_split(t))
        t->state = STATE_IN_PROGRESS;

    if (t->set.mode & VDOA_BAND_MODE) {
        ret = vdoa_start(t->vdoa_handle, VDOA_DEF_TIMEOUT_MS);
        CHECK_RETCODE(ret < 0, "vdoa_wait4complete, do_vdoa_band",
                      STATE_VDOA_IRQ_TIMEOUT, chan_rel, ret);
    }

    CHECK_PERF(&t->ts_waitirq);
    ret = wait_for_completion_timeout(&t->irq_comp,
                                      msecs_to_jiffies(t->timeout - DEF_DELAY_MS));
    CHECK_PERF(&t->ts_wakeup);
    CHECK_RETCODE(ret == 0, "wait_for_comp_timeout",
                  STATE_IRQ_TIMEOUT, chan_rel, ret);
    dev_dbg(t->dev, "[0x%p] no-0x%x ipu irq done!", t, t->task_no);

chan_rel:
chan_buf:
chan_en:
chan_setup:

    if (t->set.mode & VDOA_BAND_MODE)
        vdoa_stop(t->vdoa_handle);

    do_task_release(t, t->state >= STATE_ERR);
    return;
}

/**
 * @brief 把超宽去隔行输入拆成左右两半分别经 VDOA 处理
 *
 * @details 输入宽度大于 VDI 上限时使用：注释说明暂不支持裁剪，因此把裁剪
 *          起点清零，输入/输出裁剪宽取输入宽度的一半、高取整帧高。
 *          随后循环两次，分别处理左右两半：累加裁剪起始 X 坐标后重新校验
 *          裁剪框并重算输入、输出偏移，再调用 do_task() 执行。裁剪校验失败
 *          时状态置为 STATE_ERR 并退出。
 *
 * @param[in,out] t 任务条目，两次循环会改写裁剪与偏移
 *
 * @note 校验输出裁剪时传入的宽度是 t->input.width，而重算偏移时使用的是
 *       t->output.width，两处取值不一致。属代码现状，本批仅登记不改。
 */

static void do_task_vdoa_vdi(struct ipu_task_entry *t)
{
    int i;
    int ret;
    uint32_t stripe_width;

    /* FIXME: crop mode not support now */
    stripe_width = t->input.width >> 1;
    t->input.crop.pos.x = 0;
    t->input.crop.pos.y = 0;
    t->input.crop.w = stripe_width;
    t->input.crop.h = t->input.height;
    t->output.crop.w = stripe_width;
    t->output.crop.h = t->input.height;

    for (i = 0; i < 2; i++) {
        t->input.crop.pos.x = t->input.crop.pos.x + i * stripe_width;
        t->output.crop.pos.x = t->output.crop.pos.x + i * stripe_width;
        /* check input */
        ret = set_crop(&t->input.crop, t->input.width, t->input.height,
                       t->input.format);

        if (ret < 0) {
            ret = STATE_ERR;
            goto done;
        } else
            update_offset(t->input.format,
                          t->input.width, t->input.height,
                          t->input.crop.pos.x,
                          t->input.crop.pos.y,
                          &t->set.i_off, &t->set.i_uoff,
                          &t->set.i_voff, &t->set.istride);

        dev_dbg(t->dev, "i_off:0x%x, i_uoff:0x%x, istride:%d.\n",
                t->set.i_off, t->set.i_uoff, t->set.istride);
        /* check output */
        ret = set_crop(&t->output.crop, t->input.width,
                       t->output.height, t->output.format);

        if (ret < 0) {
            ret = STATE_ERR;
            goto done;
        } else
            update_offset(t->output.format,
                          t->output.width, t->output.height,
                          t->output.crop.pos.x,
                          t->output.crop.pos.y,
                          &t->set.o_off, &t->set.o_uoff,
                          &t->set.o_voff, &t->set.ostride);

        dev_dbg(t->dev, "o_off:0x%x, o_uoff:0x%x, ostride:%d.\n",
                t->set.o_off, t->set.o_uoff, t->set.ostride);

        do_task(t);
    }

    return;
done:
    dev_err(t->dev, "ERR %s set_crop.\n", __func__);
    t->state = ret;
    return;
}

/**
 * @brief 取得资源后按任务类型分派执行，并通知等待中的父任务
 *
 * @details 调用 get_vdoa_ipu_res() 申请 VDOA/IPU 资源，失败只打印错误并返回。
 *          成功后按类型分派：VDOA_ONLY 任务交给 do_task_vdoa_only()；
 *          条带模式下宽度超过 VDI 上限的 tiled NV12F 任务交给
 *          do_task_vdoa_vdi() 分两半处理；其余交给 do_task()。执行完毕归还
 *          资源。状态非 STATE_OK 时打印状态描述。
 *          若当前任务是拆分出的子任务，则在父任务 split_lock 保护下置
 *          split_done 并唤醒父任务的 split_waitq。
 *
 * @param[in] t 任务条目
 */

static void get_res_do_task(struct ipu_task_entry *t)
{
    uint32_t    found;
    uint32_t    split_child;
    struct mutex    *lock;

    found = get_vdoa_ipu_res(t);

    if (!found) {
        dev_err(t->dev, "ERR:[0x%p] no-0x%x can not get res\n",
                t, t->task_no);
        return;
    } else {
        if (t->set.task & VDOA_ONLY)
            do_task_vdoa_only(t);
        else if ((IPU_PIX_FMT_TILED_NV12F == t->input.format) &&
                 (t->set.mode & VDOA_BAND_MODE) &&
                 (t->input.crop.w > soc_max_vdi_in_width()))
            do_task_vdoa_vdi(t);
        else
            do_task(t);

        put_vdoa_ipu_res(t, 0);
    }

    if (t->state != STATE_OK) {
        dev_err(t->dev, "ERR:[0x%p] no-0x%x state: %s\n",
                t, t->task_no, state_msg[t->state].msg);
    }

    split_child = need_split(t) && t->parent;

    if (split_child) {
        lock = &t->parent->split_lock;
        mutex_lock(lock);
        t->split_done = 1;
        mutex_unlock(lock);
        wake_up(&t->parent->split_waitq);
    }

    return;
}

/**
 * @brief 等待全部拆分子任务完成并回收其资源
 *
 * @details 按子任务个数循环在 parent->split_waitq 上等待
 *          sp_task_check_done() 报告的完成事件，超时时间为父任务 timeout 减
 *          DEF_DELAY_MS。超时则记录 -ETIMEDOUT，并打印各 IPU 的 VF/PP 忙状态
 *          以及每个子任务的完成标志、状态、是否仍在链表上，便于定位。
 *          每等到一个子任务就清除其 split_done 并打印状态。
 *          最后统一清理：仍在全局任务链表上的子任务在自旋锁保护下摘除，
 *          状态异常者打印错误，然后对每个子任务执行 kref_put()；释放父任务
 *          的两块去隔行临时缓冲；按是否超时把父任务状态置为 STATE_TIMEOUT
 *          或 STATE_OK。
 *
 * @param[in] parent 父任务条目
 * @param[in] sp_task 子任务描述数组
 * @param[in] size 子任务个数
 */

static void wait_split_task_complete(struct ipu_task_entry *parent,
                                     struct ipu_split_task *sp_task, uint32_t size)
{
    struct ipu_task_entry *tsk = NULL;
    int ret = 0, rc;
    int j, idx = -1;
    uint64_t flags;
    struct mutex *lock = &parent->split_lock;
    int k, busy_vf, busy_pp;
    struct ipu_soc *ipu;
    DECLARE_PERF_VAR;

    for (j = 0; j < size; j++) {
        rc = wait_event_timeout(
                 parent->split_waitq,
                 sp_task_check_done(sp_task, parent, size, &idx),
                 msecs_to_jiffies(parent->timeout - DEF_DELAY_MS));

        if (!rc) {
            dev_err(parent->dev,
                    "ERR:[0x%p] no-0x%x, split_task timeout,j:%d,"
                    "size:%d.\n",
                    parent, parent->task_no, j, size);
            ret = -ETIMEDOUT;
            goto out;
        } else {
            if (idx < 0) {
                dev_err(parent->dev,
                        "ERR:[0x%p] no-0x%x, invalid task idx:%d\n",
                        parent, parent->task_no, idx);
                continue;
            }

            tsk = sp_task[idx].child_task;
            mutex_lock(lock);

            if (!tsk->split_done || !tsk->ipu)
                dev_err(tsk->dev,
                        "ERR:no-0x%x,split not done:%d/null ipu:0x%p\n",
                        tsk->task_no, tsk->split_done, tsk->ipu);

            tsk->split_done = 0;
            mutex_unlock(lock);

            dev_dbg(tsk->dev,
                    "[0x%p] no-0x%x sp_tsk[%d] done,state:%d.\n",
                    tsk, tsk->task_no, idx, tsk->state);
#ifdef DBG_IPU_PERF
            CHECK_PERF(&tsk->ts_rel);
            PRINT_TASK_STATISTICS;
#endif
        }
    }

out:

    if (ret == -ETIMEDOUT) {
        /* debug */
        for (k = 0; k < max_ipu_no; k++) {
            ipu = ipu_get_soc(k);

            if (IS_ERR(ipu)) {
                dev_err(parent->dev, "no:0x%x, null ipu:%d\n",
                        parent->task_no, k);
            } else {
                busy_vf = ic_vf_pp_is_busy(ipu, true);
                busy_pp = ic_vf_pp_is_busy(ipu, false);
                dev_err(parent->dev,
                        "ERR:ipu[%d] busy_vf:%d, busy_pp:%d.\n",
                        k, busy_vf, busy_pp);
            }
        }

        for (k = 0; k < size; k++) {
            tsk = sp_task[k].child_task;

            if (!tsk)
                continue;

            dev_err(parent->dev,
                    "ERR: sp_task[%d][0x%p] no-0x%x done:%d,"
                    "state:%s,on_list:%d, ipu:0x%p,timeout!\n",
                    k, tsk, tsk->task_no, tsk->split_done,
                    state_msg[tsk->state].msg, tsk->task_in_list,
                    tsk->ipu);
        }
    }

    for (j = 0; j < size; j++) {
        tsk = sp_task[j].child_task;

        if (!tsk)
            continue;

        spin_lock_irq_save(&ipu_task_list_lock, flags);

        if (tsk->task_in_list) {
            list_del(&tsk->node);
            tsk->task_in_list = 0;
            dev_dbg(tsk->dev,
                    "[0x%p] no-0x%x,id:%d sp_tsk timeout list_del.\n",
                    tsk, tsk->task_no, tsk->task_id);
        }

        spin_unlock_irq_restore(&ipu_task_list_lock, flags);

        if (!tsk->ipu)
            continue;

        if (tsk->state != STATE_OK) {
            dev_err(tsk->dev,
                    "ERR:[0x%p] no-0x%x,id:%d, sp_tsk state: %s\n",
                    tsk, tsk->task_no, tsk->task_id,
                    state_msg[tsk->state].msg);
        }

        kref_put(&tsk->refcount, task_mem_free);
    }

    kfree(parent->vditmpbuf[0]);
    kfree(parent->vditmpbuf[1]);

    if (ret < 0)
        parent->state = STATE_TIMEOUT;
    else
        parent->state = STATE_OK;

    return;
}

/**
 * @brief 从全局任务链表头部取出一个待执行任务
 *
 * @details 在 ipu_task_list_lock 保护下判断链表是否非空，并取第一个条目：
 *          仅当其 task_in_list 为真时摘链、把指针写入 *t 并 kref_get()；
 *          否则打印“不在链表上”的错误，*t 保持 NULL。
 *          函数返回的是“链表非空”这一事实，调用者仍需检查 *t。
 *
 * @param[out] t 取出的任务条目，未取到时为 NULL
 * @param[in] thread_id 当前线程编号，仅用于日志
 *
 * @return 非 0 表示链表非空（不代表一定取到任务），0 表示链表为空
 */

static inline int find_task(struct ipu_task_entry **t, int thread_id)
{
    int found;
    uint64_t flags;
    struct ipu_task_entry *tsk;
    list_head_t *task_list = &ipu_task_list;

    *t = NULL;
    spin_lock_irq_save(&ipu_task_list_lock, flags);
    found = !list_empty(task_list);

    if (found) {
        tsk = list_first_entry(task_list, struct ipu_task_entry, node);

        if (tsk->task_in_list) {
            list_del(&tsk->node);
            tsk->task_in_list = 0;
            *t = tsk;
            kref_get(&tsk->refcount);
            dev_dbg(tsk->dev,
                    "thread_id:%d,[0x%p] task_no:0x%x,mode:0x%x list_del\n",
                    thread_id, tsk, tsk->task_no, tsk->set.mode);
        } else
            dev_err(tsk->dev,
                    "thread_id:%d,task_no:0x%x,mode:0x%x not on list_del\n",
                    thread_id, tsk->task_no, tsk->set.mode);
    }

    spin_unlock_irq_restore(&ipu_task_list_lock, flags);

    return found;
}

/**
 * @brief IPU/VDOA 任务处理内核线程主循环
 *
 * @details 线程启动时递增全局 thread_id 作为自身编号，设置为 SCHED_FIFO
 *          并以 MAX_USER_RT_PRIO/2 - 1 的优先级运行（低于中断线程）；非 VDOA
 *          线程还被绑定到第一个在线 CPU。
 *          主循环中等待 thread_waitq 上的任务：
 *          - 需要拆分且无父任务时作为拆分父任务：按拆分模式创建 2 或 4 个子
 *            任务，把它们挂到全局链表，先摘出第一个由本线程执行，唤醒其他
 *            线程分担剩余子任务，必要时主动 schedule 让出 CPU 以便其他线程
 *            申请资源，最后等待全部子任务完成；
 *          - 其余任务（含拆分出的子任务）直接调用 get_res_do_task()。
 *          非子任务完成后递增 done 并唤醒任务等待队列；每轮结束都
 *          kref_put() 释放本线程持有的引用。
 *
 * @param[in] argv 指向 ipu_thread_data 的线程参数
 *
 * @return 线程退出时返回 0
 */

static int ipu_task_thread(void *argv)
{
    struct ipu_task_entry *tsk;
    struct ipu_task_entry *sp_tsk0;
    struct ipu_split_task sp_task[4];
    /* priority lower than irq_thread */
    const struct sched_param param = {
        .sched_priority = MAX_USER_RT_PRIO/2 - 1,
    };
    int ret;
    int curr_thread_id;
    uint32_t size;
    uint64_t flags;
    uint32_t cpu;
    struct cpumask cpu_mask;
    struct ipu_thread_data *data = (struct ipu_thread_data *)argv;

    thread_id++;
    curr_thread_id = thread_id;
    sched_setscheduler(current, SCHED_FIFO, &param);

    if (!data->is_vdoa) {
        cpu = cpumask_first(cpu_online_mask);
        cpumask_set_cpu(cpu, &cpu_mask);
        ret = sched_setaffinity(data->ipu->thread[data->id]->pid,
                                &cpu_mask);

        if (ret < 0) {
            pr_err("%s: sched_setaffinity fail:%d.\n", __func__, ret);
        }

        pr_debug("%s: sched_setaffinity cpu:%d.\n", __func__, cpu);
    }

    while (!kthread_should_stop()) {
        int split_fail = 0;
        int split_parent;
        int split_child;

        wait_event_interruptible(thread_waitq, find_task(&tsk, curr_thread_id));

        if (!tsk) {
            pr_err("thread:%d can not find task.\n",
                   curr_thread_id);
            continue;
        }

        /* note: other threads run split child task */
        split_parent = need_split(tsk) && !tsk->parent;
        split_child = need_split(tsk) && tsk->parent;

        if (split_parent) {
            if ((tsk->set.split_mode == RL_SPLIT) ||
                    (tsk->set.split_mode == UD_SPLIT))
                size = 2;
            else
                size = 4;

            ret = queue_split_task(tsk, sp_task, size);

            if (ret < 0) {
                split_fail = 1;
            } else {
                list_head_t *pos;

                spin_lock_irq_save(&ipu_task_list_lock, flags);

                sp_tsk0 = list_first_entry(&tsk->split_list,
                                           struct ipu_task_entry, node);
                list_del(&sp_tsk0->node);

                list_for_each(pos, &tsk->split_list) {
                    struct ipu_task_entry *tmp;

                    tmp = list_entry(pos,
                                     struct ipu_task_entry, node);
                    tmp->task_in_list = 1;
                    dev_dbg(tmp->dev,
                            "[0x%p] no-0x%x,id:%d sp_tsk "
                            "add_to_list.\n", tmp,
                            tmp->task_no, tmp->task_id);
                }
                /* add to global list */
                list_splice(&tsk->split_list, &ipu_task_list);

                spin_unlock_irq_restore(&ipu_task_list_lock,
                                        flags);

                /* let the parent thread do the first sp_task */
                /* FIXME: ensure the correct sequence for split
                    4size: 5/6->9/a*/
                if (!sp_tsk0)
                    dev_err(tsk->dev,
                            "ERR: no-0x%x,can not get split_tsk0\n",
                            tsk->task_no);

                wake_up_interruptible(&thread_waitq);
                get_res_do_task(sp_tsk0);
                dev_dbg(sp_tsk0->dev,
                        "thread:%d complete tsk no:0x%x.\n",
                        curr_thread_id, sp_tsk0->task_no);
                ret = atomic_read(&req_cnt);

                if (ret > 0) {
                    wake_up(&res_waitq);
                    dev_dbg(sp_tsk0->dev,
                            "sp_tsk0 sche thread:%d no:0x%x,"
                            "req_cnt:%d\n", curr_thread_id,
                            sp_tsk0->task_no, ret);
                    /* For other threads to get_res */
                    schedule();
                }
            }
        } else
            get_res_do_task(tsk);

        /* wait for all 4 sp_task finished here or timeout
            and then release all resources */
        if (split_parent && !split_fail)
            wait_split_task_complete(tsk, sp_task, size);

        if (!split_child) {
            atomic_inc(&tsk->done);
            wake_up(&tsk->task_waitq);
        }

        dev_dbg(tsk->dev, "thread:%d complete tsk no:0x%x-[0x%p].\n",
                curr_thread_id, tsk->task_no, tsk);
        ret = atomic_read(&req_cnt);

        if (ret > 0) {
            wake_up(&res_waitq);
            dev_dbg(tsk->dev, "sche thread:%d no:0x%x,req_cnt:%d\n",
                    curr_thread_id, tsk->task_no, ret);
            /* note: give cpu to other threads to get_res */
            schedule();
        }

        kref_put(&tsk->refcount, task_mem_free);
    }

    pr_info("ERR %s exit.\n", __func__);
    return 0;
}

/**
 * @brief 校验用户任务并把规整后的参数回写给用户
 *
 * @details 由任务描述创建内部条目后调用 check_task()，随后把条目中被补全或
 *          调整过的输入、输出、叠加层参数复制回调用者的任务结构，使调用者
 *          能看到最终的裁剪框与超时设置；打印任务信息后释放条目。
 *
 * @param[in,out] task 用户任务描述，成功时被规整后的参数覆盖
 *
 * @return check_task() 的检查结果（0、告警位或错误码），创建失败返回负错误码
 */

int ipu_check_task(struct ipu_task *task)
{
    struct ipu_task_entry *tsk;
    int ret = 0;

    tsk = create_task_entry(task);

    if (IS_ERR(tsk))
        return PTR_ERR(tsk);

    ret = check_task(tsk);

    task->input = tsk->input;
    task->output = tsk->output;
    task->overlay = tsk->overlay;
    dump_task_info(tsk);

    kref_put(&tsk->refcount, task_mem_free);

    if (ret != 0)
        pr_debug("%s ret:%d.\n", __func__, ret);

    return ret;
}
EXPORT_SYMBOL_GPL(ipu_check_task);

/**
 * @brief 提交任务到全局队列并等待其执行完成
 *
 * @details 创建任务条目并调用 prepare_task() 完成检查与模式推导；需要拆分时
 *          预先初始化各阶段性能计时点。任务号由全局帧号递增后左移 4 位得到
 *          （低 4 位留给条带标志），初始化任务等待队列后把条目加入全局链表
 *          并唤醒工作线程。
 *          随后在任务等待队列上等待 done 计数，超时为任务自身的 timeout；
 *          超时返回 -ETIMEDOUT，执行状态非 STATE_OK 返回 -ECANCELED，
 *          否则返回 0。结束后若条目仍在链表中则摘除，按需打印性能统计，
 *          最后释放条目引用。
 *
 * @param[in] task 用户任务描述
 *
 * @return 0 表示成功；超时、被取消或准备失败时返回相应负错误码
 */

int ipu_queue_task(struct ipu_task *task)
{
    struct ipu_task_entry *tsk;
    uint64_t flags;
    int ret;
    uint32_t tmp_task_no;
    DECLARE_PERF_VAR;

    tsk = create_task_entry(task);

    if (IS_ERR(tsk))
        return PTR_ERR(tsk);

    CHECK_PERF(&tsk->ts_queue);
    ret = prepare_task(tsk);

    if (ret < 0)
        goto done;

    if (need_split(tsk)) {
        CHECK_PERF(&tsk->ts_dotask);
        CHECK_PERF(&tsk->ts_waitirq);
        CHECK_PERF(&tsk->ts_inirq);
        CHECK_PERF(&tsk->ts_wakeup);
    }

    /* task_no last four bits for split task type*/
    tmp_task_no = atomic_inc_return(&frame_no);
    tsk->task_no = tmp_task_no << 4;
    init_waitqueue_head(&tsk->task_waitq);

    spin_lock_irq_save(&ipu_task_list_lock, flags);
    list_add_tail(&tsk->node, &ipu_task_list);
    tsk->task_in_list = 1;
    dev_dbg(tsk->dev, "[0x%p,no-0x%x] list_add_tail\n", tsk, tsk->task_no);
    spin_unlock_irq_restore(&ipu_task_list_lock, flags);
    wake_up_interruptible(&thread_waitq);

    ret = wait_event_timeout(tsk->task_waitq, atomic_read(&tsk->done),
                             msecs_to_jiffies(tsk->timeout));

    if (0 == ret) {
        /* note: the timeout should larger than the internal timeout!*/
        ret = -ETIMEDOUT;
        dev_err(tsk->dev, "ERR: [0x%p] no-0x%x, timeout:%dms!\n",
                tsk, tsk->task_no, tsk->timeout);
    } else {
        if (STATE_OK != tsk->state) {
            dev_err(tsk->dev, "ERR: [0x%p] no-0x%x,state %d: %s\n",
                    tsk, tsk->task_no, tsk->state,
                    state_msg[tsk->state].msg);
            ret = -ECANCELED;
        } else
            ret = 0;
    }

    spin_lock_irq_save(&ipu_task_list_lock, flags);

    if (tsk->task_in_list) {
        list_del(&tsk->node);
        tsk->task_in_list = 0;
        dev_dbg(tsk->dev, "[0x%p] no:0x%x list_del\n",
                tsk, tsk->task_no);
    }

    spin_unlock_irq_restore(&ipu_task_list_lock, flags);

#ifdef DBG_IPU_PERF
    CHECK_PERF(&tsk->ts_rel);
    PRINT_TASK_STATISTICS;

    if (ts_frame_avg == 0)
        ts_frame_avg = ts_frame.tv_nsec / NSEC_PER_USEC +
                       ts_frame.tv_sec * USEC_PER_SEC;
    else
        ts_frame_avg = (ts_frame_avg + ts_frame.tv_nsec / NSEC_PER_USEC
                        + ts_frame.tv_sec * USEC_PER_SEC)/2;

    if (timespec_compare(&ts_frame, &ts_frame_max) > 0)
        ts_frame_max = ts_frame;

    atomic_inc(&frame_cnt);

    if ((atomic_read(&frame_cnt) %  1000) == 0)
        pr_debug("ipu_dev: max frame time:%ldus, avg frame time:%dus,"
                 "frame_cnt:%d\n", ts_frame_max.tv_nsec / NSEC_PER_USEC
                 + ts_frame_max.tv_sec * USEC_PER_SEC,
                 ts_frame_avg, atomic_read(&frame_cnt));

#endif
done:

    if (ret < 0)
        dev_err(tsk->dev, "ERR: no-0x%x,ipu_queue_task err:%d\n",
                tsk->task_no, ret);

    kref_put(&tsk->refcount, task_mem_free);

    return ret;
}
EXPORT_SYMBOL_GPL(ipu_queue_task);

/**
 * @brief 字符设备打开回调
 *
 * @details 递增全局 file_index 并把结果作为该打开实例的标识存入
 *          file->private_data，供分配记录与关闭时按实例回收内存使用。
 *
 * @param[in] inode inode（未使用）
 * @param[in,out] file 文件对象
 *
 * @return 恒为 0
 */

static int mxc_ipu_open(struct inode *inode, struct file *file)
{
    file->private_data = (void *)atomic_inc_return(&file_index);
    return 0;
}

/**
 * @brief 字符设备 ioctl 回调
 *
 * @details 支持四个命令：
 *          - IPU_CHECK_TASK：拷入任务描述、调用 ipu_check_task() 后把结果拷回；
 *          - IPU_QUEUE_TASK：拷入任务描述并调用 ipu_queue_task() 同步执行；
 *          - IPU_ALLOC：按用户给定大小申请一致性 DMA 内存，记录所属打开实例
 *            并加入全局分配链表，最后把物理地址返回给用户；
 *          - IPU_FREE：按物理地址在链表中查找并释放对应分配。
 *          未知命令直接返回 0。用户态拷贝失败返回 -EFAULT。
 *
 * @param[in] file 文件对象，private_data 为打开实例标识
 * @param[in] cmd ioctl 命令
 * @param[in] arg 用户态参数地址
 *
 * @return 0 或命令执行结果，失败时返回负错误码
 *
 * @note IPU_ALLOC 用未对齐的 size 调用 dma_alloc_coherent()，而记录、释放和
 *       mmap 使用的是 PAGE_ALIGN 后的 mem->size，申请与释放长度不一致。
 *       属代码现状，本批仅登记不改。
 */

static long mxc_ipu_ioctl(struct file *file,
                          uint32_t cmd, uint64_t arg)
{
    int __user *argp = (void __user *)arg;
    int ret = 0;

    switch (cmd) {
    case IPU_CHECK_TASK:
    {
        struct ipu_task task;

        if (copy_from_user
                (&task, (struct ipu_task *) arg,
                 sizeof(struct ipu_task)))
            return -EFAULT;

        ret = ipu_check_task(&task);

        if (copy_to_user((struct ipu_task *) arg,
                         &task, sizeof(struct ipu_task)))
            return -EFAULT;

        break;
    }

    case IPU_QUEUE_TASK:
    {
        struct ipu_task task;

        if (copy_from_user
                (&task, (struct ipu_task *) arg,
                 sizeof(struct ipu_task)))
            return -EFAULT;

        ret = ipu_queue_task(&task);
        break;
    }

    case IPU_ALLOC:
    {
        int size;
        struct ipu_alloc_list *mem;

        mem = kzalloc(sizeof(*mem), GFP_KERNEL);

        if (mem == NULL)
            return -ENOMEM;

        if (get_user(size, argp))
            return -EFAULT;

        mem->size = PAGE_ALIGN(size);

        mem->cpu_addr = dma_alloc_coherent(ipu_dev, size,
                                           &mem->phy_addr,
                                           GFP_DMA | GFP_KERNEL);

        if (mem->cpu_addr == NULL) {
            kfree(mem);
            return -ENOMEM;
        }

        mem->file_index = file->private_data;
        mutex_lock(&ipu_alloc_lock);
        list_add(&mem->list, &ipu_alloc_list);
        mutex_unlock(&ipu_alloc_lock);

        dev_dbg(ipu_dev, "allocated %d bytes @ 0x%08X\n",
                mem->size, mem->phy_addr);

        if (put_user(mem->phy_addr, argp))
            return -EFAULT;

        break;
    }

    case IPU_FREE:
    {
        uint64_t offset;
        struct ipu_alloc_list *mem;

        if (get_user(offset, argp))
            return -EFAULT;

        ret = -EINVAL;
        mutex_lock(&ipu_alloc_lock);
        list_for_each_entry(mem, &ipu_alloc_list, list) {
            if (mem->phy_addr == offset) {
                list_del(&mem->list);
                dma_free_coherent(ipu_dev,
                                  mem->size,
                                  mem->cpu_addr,
                                  mem->phy_addr);
                kfree(mem);
                ret = 0;
                break;
            }
        }
        mutex_unlock(&ipu_alloc_lock);

        if (0 == ret)
            dev_dbg(ipu_dev, "free %d bytes @ 0x%08X\n",
                    mem->size, mem->phy_addr);

        break;
    }

    default:
        break;
    }

    return ret;
}

/**
 * @brief 把 IPU_ALLOC 申请的 DMA 缓冲区映射到用户空间
 *
 * @details 以 vma 的页偏移换算出的物理地址在全局分配链表中查找记录；
 *          未找到或映射长度超过记录大小时返回 -EINVAL。找到后把页属性改为
 *          write-combine，并用 remap_pfn_range() 建立映射，失败返回 -ENOBUFS。
 *
 * @param[in] file 文件对象（未使用）
 * @param[in,out] vma 虚拟内存区域
 *
 * @return 成功返回 0，否则返回 -EINVAL 或 -ENOBUFS
 */

static int mxc_ipu_mmap(struct file *file, struct vm_area_struct *vma)
{
    bool found = false;
    uint32_t len;
    uint64_t offset = vma->vm_pgoff << PAGE_SHIFT;
    struct ipu_alloc_list *mem;

    mutex_lock(&ipu_alloc_lock);
    list_for_each_entry(mem, &ipu_alloc_list, list) {
        if (offset == mem->phy_addr) {
            found = true;
            len = mem->size;
            break;
        }
    }
    mutex_unlock(&ipu_alloc_lock);

    if (!found)
        return -EINVAL;

    if (vma->vm_end - vma->vm_start > len)
        return -EINVAL;

    vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);

    if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff,
                        vma->vm_end - vma->vm_start,
                        vma->vm_page_prot)) {
        printk(KERN_ERR
               "mmap failed!\n");
        return -ENOBUFS;
    }

    return 0;
}

/**
 * @brief 字符设备关闭回调，回收该打开实例仍持有的 DMA 内存
 *
 * @details 在分配锁保护下遍历全局分配链表，把 file_index 与当前实例一致且
 *          地址非空的记录摘链、释放一致性 DMA 内存并释放记录本身；最后递减
 *          全局 file_index。
 *
 * @param[in] inode inode（未使用）
 * @param[in] file 文件对象
 *
 * @return 恒为 0
 */

static int mxc_ipu_release(struct inode *inode, struct file *file)
{
    struct ipu_alloc_list *mem;
    struct ipu_alloc_list *n;

    mutex_lock(&ipu_alloc_lock);
    list_for_each_entry_safe(mem, n, &ipu_alloc_list, list) {
        if ((mem->cpu_addr != 0) &&
                (file->private_data == mem->file_index)) {
            list_del(&mem->list);
            dma_free_coherent(ipu_dev,
                              mem->size,
                              mem->cpu_addr,
                              mem->phy_addr);
            dev_dbg(ipu_dev, "rel-free %d bytes @ 0x%08X\n",
                    mem->size, mem->phy_addr);
            kfree(mem);
        }
    }
    mutex_unlock(&ipu_alloc_lock);
    atomic_dec(&file_index);

    return 0;
}

static struct file_operations mxc_ipu_fops = {
    .owner = THIS_MODULE,
    .open = mxc_ipu_open,
    .mmap = mxc_ipu_mmap,
    .release = mxc_ipu_release,
    .unlocked_ioctl = mxc_ipu_ioctl,
};
#endif /* 0 */

/**
 * @brief 注册一个 IPU 实例的设备接口
 *
 * @details 首次调用（ipu_class 为空）时分配并注册名为 "mxc_ipu" 的设备类，
 *          同时初始化通道占用表锁；随后把全局 IPU 数量更新为 id 加一。
 *          字符设备创建、每个 IPU 两个任务线程的创建及其失败回滚路径均被
 *          \#if 0 关闭，因此当前只完成类注册与计数。
 *
 * @param[in] ipu IPU 实例（当前未使用）
 * @param[in] id IPU 编号，最大编号加一即为全局实例数
 *
 * @return 成功返回 0，类分配失败返回负错误码
 */

int register_ipu_device(struct ipu_soc *ipu, int id)
{
    int ret = 0;
#if 0
    static int idx;
    static struct ipu_thread_data thread_data[5];
#endif /* 0 */

#if 0

    if (!major) {
#else

    if (!ipu_class) {
#endif /* 0 */
#if 0
        major = register_chrdev(0, "mxc_ipu", &mxc_ipu_fops);

        if (major < 0) {
            printk(KERN_ERR "Unable to register mxc_ipu as a char device\n");
            ret = major;
            goto register_cdev_fail;
        }

#endif /* 0 */
        ipu_class = vmm_zalloc(sizeof(vmm_class_t));

        if (VMM_IS_ERR_OR_NULL(ipu_class)) {
            ret = VMM_PTR_ERR(ipu_class);
#if 0
            goto ipu_class_fail;
#else
            return ret;
#endif /* 0 */
        }

        strncpy(ipu_class->name, "mxc_ipu", sizeof(ipu_class->name));
        vmm_device_driver_register_class(ipu_class);

#if 0
        ipu_dev = device_create(ipu_class, NULL, MKDEV(major, 0),
                                NULL, "mxc_ipu");

        if (VMM_IS_ERR_OR_NULL(ipu_dev)) {
            ret = VMM_PTR_ERR(ipu_dev);
            goto dev_create_fail;
        }

        ipu_dev->dma_mask = kmalloc(sizeof(*ipu_dev->dma_mask), GFP_KERNEL);
        *ipu_dev->dma_mask = DMA_BIT_MASK(32);
        ipu_dev->coherent_dma_mask = DMA_BIT_MASK(32);
#endif /* 0 */

        INIT_MUTEX(&ipu_ch_tbl.lock);
    }

    max_ipu_no = ++id;
#if 0
    ipu->rot_dma[0].size = 0;
    ipu->rot_dma[1].size = 0;

    thread_data[idx].ipu = ipu;
    thread_data[idx].id = 0;
    thread_data[idx].is_vdoa = 0;
    ipu->thread[0] = kthread_run(ipu_task_thread, &thread_data[idx++],
                                 "ipu%d_task", id);

    if (IS_ERR(ipu->thread[0])) {
        ret = PTR_ERR(ipu->thread[0]);
        goto kthread0_fail;
    }

    thread_data[idx].ipu = ipu;
    thread_data[idx].id = 1;
    thread_data[idx].is_vdoa = 0;
    ipu->thread[1] = kthread_run(ipu_task_thread, &thread_data[idx++],
                                 "ipu%d_task", id);

    if (IS_ERR(ipu->thread[1])) {
        ret = PTR_ERR(ipu->thread[1]);
        goto kthread1_fail;
    }

#endif /* 0 */

    return ret;

#if 0
kthread1_fail:
    kthread_stop(ipu->thread[0]);
kthread0_fail:

    if (id == 0)
        device_destroy(ipu_class, MKDEV(major, 0));

dev_create_fail:

    if (id == 0) {
        class_destroy(ipu_class);
    }

ipu_class_fail:

    if (id == 0)
        unregister_chrdev(major, "mxc_ipu");

register_cdev_fail:
    return ret;
#endif /* 0 */
}

/**
 * @brief 注销 IPU 实例的设备接口
 *
 * @details 若设备类已注册则调用 vmm_device_driver_unregister_class() 注销。
 *          停止任务线程、释放旋转 DMA 缓冲以及销毁字符设备的代码均被
 *          \#if 0 关闭，因此当前只做类注销。
 *
 * @param[in] ipu IPU 实例（未使用）
 * @param[in] id IPU 编号（未使用）
 */

void unregister_ipu_device(struct ipu_soc *ipu, int id)
{
#if 0
    int i;

    kthread_stop(ipu->thread[0]);
    kthread_stop(ipu->thread[1]);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < 2; i++) {
        if (ipu->rot_dma[i].vaddr)
            dma_free_coherent(ipu_dev,
                              ipu->rot_dma[i].size,
                              ipu->rot_dma[i].vaddr,
                              ipu->rot_dma[i].paddr);
    }

#endif /* 0 */

#if 0

    if (major) {
#else

    if (ipu_class) {
#endif /* 0 */
#if 0
        device_destroy(ipu_class, MKDEV(major, 0));
#endif /* 0 */
        vmm_device_driver_unregister_class(ipu_class);
#if 0
        unregister_chrdev(major, "mxc_ipu");
        major = 0;
#endif /* 0 */
    }
}
