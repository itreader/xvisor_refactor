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
 * @file cmd_rtcdev.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief `rtcdev` 命令（RTC 设备控制）的实现
 *
 * @details 向命令管理器注册 `rtcdev` 命令，提供 `help`、`list`、
 * `sync_wall_clock <rtc_name>`、`sync_device <rtc_name>`、
 * `get_time <rtc_name>`、`set_time <rtc_name> <hour>:<min>:<sec> <day>
 * <month> <year>` 六个子命令。RTC 设备通过 `drivers/rtc/rtc-dev.c` 的
 * `rtc_device_find()`、`rtc_device_iterate()`（遍历 `rtc_class` 设备类）访问，
 * 时间读写走 `rtc_device_get_time()`/`rtc_device_set_time()`（最终调用驱动
 * `ops->read_time`/`ops->set_time`），与虚拟 CPU 使用的挂钟（wall clock）之间
 * 由 `rtc_device_sync_wall_clock()`/`rtc_device_sync_device()` 双向同步。
 * RTC 保存的是 UTC/GMT 时间，年月日的合法性由 `rtc_valid_tm()` 校验。
 * 模块初始化优先级取 `RTC_DEVICE_CLASS_IPRIORITY + 1`，保证 RTC 设备类先于
 * 本命令注册。
 */

#include <drv/rtc.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command rtcdev"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (RTC_DEVICE_CLASS_IPRIORITY + 1)
#define MODULE_INIT      cmd_rtcdev_init
#define MODULE_EXIT      cmd_rtcdev_exit

/**
 * @brief 输出 `rtcdev` 命令的用法帮助
 *
 * @details 打印 6 条用法示例，并附说明：RTC 以 UTC/GMT 时区保存时间，
 * `<hour>` 0..23、`<min>`/`<sec>` 0..59、`<day>` 0..31、`<month>` 取
 * Jan..Dec 三个字母（也可给数字）、`<year>` 大于 1970。该函数同时被
 * `cmd_rtcdev_exec()` 在参数不符时复用，并作为命令描述符的 `usage` 回调。
 *
 * @param[in] cdev 接收帮助文本的字符设备（终端）
 *
 * @note 帮助文本给出的 `<day>` 下限 0 与 `<year>` 下限 1970 与
 * `rtc_valid_tm()` 的实际校验（日 1..当月天数、年 ≥ 1970）并不完全一致。
 */
static void cmd_rtcdev_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   rtcdev help\n");
    vmm_cdev_printf(cdev, "   rtcdev list\n");
    vmm_cdev_printf(cdev, "   rtcdev sync_wall_clock <rtc_name>\n");
    vmm_cdev_printf(cdev, "   rtcdev sync_device <rtc_name>\n");
    vmm_cdev_printf(cdev, "   rtcdev get_time <rtc_name>\n");
    vmm_cdev_printf(
        cdev, "   rtcdev set_time <rtc_name> "
              "<hour>:<min>:<sec> <day> <month> <year>\n");
    vmm_cdev_printf(cdev, "Note:\n");
    vmm_cdev_printf(
        cdev, "   RTC devices keep track of "
              "time in UTC/GMT timezone only\n");
    vmm_cdev_printf(cdev, "   <hour>    = any value between 0..23\n");
    vmm_cdev_printf(cdev, "   <minute>  = any value between 0..59\n");
    vmm_cdev_printf(cdev, "   <second>  = any value between 0..59\n");
    vmm_cdev_printf(cdev, "   <day>     = any value between 0..31\n");
    vmm_cdev_printf(
        cdev, "   <month>   = Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|"
              "Sep|Oct|Nov|Dec\n");
    vmm_cdev_printf(cdev, "   <year>    = any value greater than 1970\n");
}

/**
 * @brief RTC 设备列表遍历的行回调
 *
 * @details 供 `rtc_device_iterate()` 使用，把 `data` 还原为输出字符设备。
 * 设备路径列的取法：若该 RTC 设备有父设备且父设备带设备树节点，则用
 * `vmm_device_tree_getpath()` 把自根开始的完整路径写入 `path`（256 字节）；
 * 取路径失败时改写为 `----- (error <错误码>)`，无父设备或无设备树节点时填
 * `-----`。最后按 "RTC 名称 / 设备路径" 两列打印一行。
 *
 * @param[in] rd   当前被迭代的 RTC 设备
 * @param[in] data 调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK，即不中断迭代
 *
 * @note 回调执行期间 `rtc_device_iterate()` 持有 `rtc_class` 的互斥锁，且
 * 核心层不对 `rd` 取引用，故回调只能做打印，不得阻塞或注销设备。
 */
static int cmd_rtcdev_list_iter(struct rtc_device *rd, void *data)
{
    int                rc;
    char               path[256];
    vmm_char_device_t *cdev = data;

    if (rd->dev.parent && rd->dev.parent->of_node) {
        rc = vmm_device_tree_getpath(path, sizeof(path), rd->dev.parent->of_node);

        if (rc) {
            vmm_snprintf(path, sizeof(path), "----- (error %d)", rc);
        }
    } else {
        strcpy(path, "-----");
    }

    vmm_cdev_printf(cdev, " %-24s %-53s\n", rd->name, path);

    return VMM_OK;
}

/**
 * @brief 打印系统中全部 RTC 设备的列表表格
 *
 * @details 先输出表头分隔线、表头（Name / Device Path）与分隔线，再以
 * `start` 为 NULL 调用 `rtc_device_iterate()` 遍历 `rtc_class` 下的所有 RTC
 * 设备，逐行交给 `cmd_rtcdev_list_iter()` 打印，最后输出表尾分隔线。
 * 迭代返回值未检查。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_rtcdev_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-24s %-53s\n", "Name", "Device Path");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    rtc_device_iterate(NULL, cdev, cmd_rtcdev_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief 用指定 RTC 设备的时间同步壁钟（wall clock）
 *
 * @details 对应 `rtcdev sync_wall_clock <rtc_name>`。先用 `rtc_device_find()`
 * 按名查找 RTC 设备（在 `rtc_class` 互斥锁内匹配设备名，返回时不持锁也不取
 * 引用），找不到则打印错误。随后调用 `rtc_device_sync_wall_clock()`：读取
 * RTC 的 `rtc_time`，保存壁钟当前时区，用 `vmm_wall_clock_mktime()` 把 RTC
 * 的年月日时分秒折算为自 1970-01-01 起的秒数，先以 UTC 时区（偏移 0、无
 * 夏令时）通过 `vmm_wall_clock_set_timeofday()` 写入壁钟，再用
 * `vmm_wall_clock_set_timezone()` 把原时区设回（该调用会按时区偏移相应平移
 * 壁钟秒数）。整体效果是把 RTC 视为 UTC 时间源刷新壁钟。
 *
 * @param[in] cdev 接收错误文本的字符设备（终端）
 * @param[in] name RTC 设备名称
 * @return 成功返回 VMM_OK；设备不存在打印错误并返回 VMM_ERR_FAIL；否则透传
 *         `rtc_device_sync_wall_clock()` 的错误码（设备无 `read_time` 回调、
 *         壁钟读写失败时为 VMM_ERR_FAIL 或底层错误）
 */
static int cmd_rtcdev_sync_wall_clock(vmm_char_device_t *cdev, const char *name)
{
    int                rc;
    struct rtc_device *rtc = rtc_device_find(name);

    if (!rtc) {
        vmm_cdev_printf(cdev, "Error: cannot find rtc %s\n", name);
        return VMM_ERR_FAIL;
    }

    rc = rtc_device_sync_wall_clock(rtc);

    if (rc) {
        vmm_cdev_printf(
            cdev,
            "Error: sync_wall_clock failed "
            "for rtc %s\n",
            name);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 用壁钟时间反向同步指定 RTC 设备
 *
 * @details 对应 `rtcdev sync_device <rtc_name>`。同样先 `rtc_device_find()`
 * 查找设备，找不到则打印错误。随后调用 `rtc_device_sync_device()`：用
 * `vmm_wall_clock_get_timeofday()` 取壁钟本地时间与当前时区，减去时区偏移得到
 * UTC 秒数，再由 `rtc_time_to_tm()` 分解成 `rtc_time`（含 `tm_week_of_day`），
 * 最后通过 `rtc_device_set_time()` 交给驱动 `ops->set_time` 写入硬件。整体
 * 效果是把壁钟时间换算为 UTC 后写回 RTC，与
 * `cmd_rtcdev_sync_wall_clock()` 方向相反。
 *
 * @param[in] cdev 接收错误文本的字符设备（终端）
 * @param[in] name RTC 设备名称
 * @return 成功返回 VMM_OK；设备不存在打印错误并返回 VMM_ERR_FAIL；否则透传
 *         `rtc_device_sync_device()` 的错误码（设备无 `set_time` 回调或壁钟
 *         读取失败时返回相应错误）
 */
static int cmd_rtcdev_sync_device(vmm_char_device_t *cdev, const char *name)
{
    int                rc;
    struct rtc_device *rtc = rtc_device_find(name);

    if (!rtc) {
        vmm_cdev_printf(cdev, "Error: cannot find rtc %s\n", name);
        return VMM_ERR_FAIL;
    }

    rc = rtc_device_sync_device(rtc);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: sync_device failed for rtc %s\n", name);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 读取并打印 RTC 设备当前时间
 *
 * @details 对应 `rtcdev get_time <rtc_name>`。先 `rtc_device_find()` 查找设备，
 * 再调用 `rtc_device_get_time()`（内部转发到驱动 `ops->read_time`，设备为空、
 * 无该回调或回调失败均返回 `VMM_ERR_FAIL`）填入 `rtc_time`；读失败时打印错误
 * 并透传错误码。打印顺序为：把 `tm_week_of_day`（0=周日..6=周六）翻译成
 * Sun..Sat、把 `tm_month`（0=Jan..11=Dec）翻译成月份缩写，再输出
 * "月内日 时:分:秒 UTC 年"，其中年按 `tm_year + 1900` 还原；星期或月份越界时
 * 打印 `Error: Invalid day of week` / `Error: Invalid month`，但不中断，后续
 * 日期字段照常输出。
 *
 * @param[in] cdev 接收时间文本的字符设备（终端）
 * @param[in] name RTC 设备名称
 * @return 成功返回 VMM_OK（即使星期或月份字段越界、已打印错误提示，仍返回
 *         VMM_OK）；设备不存在或读取失败返回 VMM_ERR_FAIL 或底层错误码
 */
static int cmd_rtcdev_get_time(vmm_char_device_t *cdev, const char *name)
{
    int                rc;
    struct rtc_time    tm;
    struct rtc_device *rtc = rtc_device_find(name);

    if (!rtc) {
        vmm_cdev_printf(cdev, "Error: cannot find rtc %s\n", name);
        return VMM_ERR_FAIL;
    }

    rc = rtc_device_get_time(rtc, &tm);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: get_time failed for rtc %s\n", name);
        return rc;
    }

    switch (tm.tm_week_of_day) {
        case 0:
            vmm_cdev_printf(cdev, "%s ", "Sun");
            break;

        case 1:
            vmm_cdev_printf(cdev, "%s ", "Mon");
            break;

        case 2:
            vmm_cdev_printf(cdev, "%s ", "Tue");
            break;

        case 3:
            vmm_cdev_printf(cdev, "%s ", "Wed");
            break;

        case 4:
            vmm_cdev_printf(cdev, "%s ", "Thu");
            break;

        case 5:
            vmm_cdev_printf(cdev, "%s ", "Fri");
            break;

        case 6:
            vmm_cdev_printf(cdev, "%s ", "Sat");
            break;

        default:
            vmm_cdev_printf(cdev, "Error: Invalid day of week\n");
    };

    switch (tm.tm_month) {
        case 0:
            vmm_cdev_printf(cdev, "%s ", "Jan");
            break;

        case 1:
            vmm_cdev_printf(cdev, "%s ", "Feb");
            break;

        case 2:
            vmm_cdev_printf(cdev, "%s ", "Mar");
            break;

        case 3:
            vmm_cdev_printf(cdev, "%s ", "Apr");
            break;

        case 4:
            vmm_cdev_printf(cdev, "%s ", "May");
            break;

        case 5:
            vmm_cdev_printf(cdev, "%s ", "Jun");
            break;

        case 6:
            vmm_cdev_printf(cdev, "%s ", "Jul");
            break;

        case 7:
            vmm_cdev_printf(cdev, "%s ", "Aug");
            break;

        case 8:
            vmm_cdev_printf(cdev, "%s ", "Sep");
            break;

        case 9:
            vmm_cdev_printf(cdev, "%s ", "Oct");
            break;

        case 10:
            vmm_cdev_printf(cdev, "%s ", "Nov");
            break;

        case 11:
            vmm_cdev_printf(cdev, "%s ", "Dec");
            break;

        default:
            vmm_cdev_printf(cdev, "Error: Invalid month\n");
    };

    vmm_cdev_printf(cdev, "%2d %d:%d:%d UTC %d", tm.tm_month_of_day, tm.tm_hour, tm.tm_minute, tm.tm_second, tm.tm_year + 1900);

    vmm_cdev_printf(cdev, "\n");

    return VMM_OK;
}

/**
 * @brief 解析参数并把 RTC 设备的时间设置为指定日期时间
 *
 * @details 对应 `rtcdev set_time <rtc_name> <hour>:<min>:<sec> <day> <month>
 * <year>`（调用方保证此处 `targv[0]`..`targv[3]` 依次为时间串、日、月、年）。
 * 流程：
 * - `rtc_device_find()` 找不到设备则打印错误并失败；
 * - 手工扫描 `targv[0]`：遇到 `:` 就切换到下一字段，数字字符按
 *   `值 * 10 + (字符 - '0')` 累加，依次填入 `tm_hour`、`tm_minute`、
 *   `tm_second`（三个字段先清零）；不含 `:` 时整串都累加进小时，出现第 4 个
 *   字段后的数字被丢弃，非数字字符被静默忽略，因此不像 `strtol` 那样能发现
 *   非法输入；
 * - `tm_month_of_day = atoi(targv[1])`；对 `targv[2]` 先 `str2lower()` 就地
 *   转小写（会修改命令管理器的参数缓冲），匹配 jan..dec 得到 0..11，否则退化为
 *   `atoi(targv[2])`；`tm_year = atoi(targv[3]) - 1900`；
 * - 用 `rtc_valid_tm()` 校验（要求 `tm_year >= 70`、`0 <= tm_month < 12`、
 *   `1 <= tm_month_of_day <= 当月天数`、时 < 24、分/秒 < 60），不通过打印
 *   `Error: invalid date-time` 并失败；
 * - 最后调用 `rtc_device_set_time()`，由驱动 `ops->set_time` 写入硬件。
 *
 * @param[in] cdev  接收错误文本的字符设备（终端）
 * @param[in] name  RTC 设备名称
 * @param[in] targc 时间参数个数；本函数未使用它，个数由调用方 `argc == 7`
 *                  这一条件保证
 * @param[in] targv 时间参数数组（日、月、年、时间串，均按字符串解析）
 * @return 成功返回 VMM_OK；设备不存在或日期时间非法返回 VMM_ERR_FAIL；否则
 *         透传 `rtc_device_set_time()` 的错误码（驱动无 `set_time` 回调时
 *         为 VMM_ERR_FAIL）
 *
 * @note 局部变量 `tm` 未初始化，本函数只赋值了时、分、秒、月内日、月、年六个
 * 字段，`tm_week_of_day` 与 `tm_year_of_day` 保留栈上的随机值就交给驱动。
 * `drivers/rtc/rtc-pl031.c` 的 `pl031_stv2_tm_to_time()` 会因 wday 超出
 * `-1..6` 直接返回 `VMM_ERR_INVALID`（设置失败且行为不确定），
 * `emulators/rtc/mc146818rtc.c` 则把 `tm_week_of_day + 1` 原样写入 CMOS 星期
 * 寄存器。属代码现状，本批为纯注释批次，未修改该代码。
 */
static int cmd_rtcdev_set_time(vmm_char_device_t *cdev, const char *name, int targc, char **targv)
{
    int                rc;
    char              *s;
    struct rtc_time    tm;
    struct rtc_device *rtc = rtc_device_find(name);

    if (!rtc) {
        vmm_cdev_printf(cdev, "Error: cannot find rtc %s\n", name);
        return VMM_ERR_FAIL;
    }

    s            = targv[0];
    rc           = 0;
    tm.tm_hour   = 0;
    tm.tm_minute = 0;
    tm.tm_second = 0;

    while (*s) {
        if (*s == ':') {
            rc++;
        } else if ('0' <= *s && *s <= '9') {
            switch (rc) {
                case 0:
                    tm.tm_hour = tm.tm_hour * 10 + (*s - '0');
                    break;

                case 1:
                    tm.tm_minute = tm.tm_minute * 10 + (*s - '0');
                    break;

                case 2:
                    tm.tm_second = tm.tm_second * 10 + (*s - '0');
                    break;

                default:
                    break;
            };
        }

        s++;
    }

    rc                 = 0;
    tm.tm_month_of_day = atoi(targv[1]);
    str2lower(targv[2]);

    if (strcmp(targv[2], "jan") == 0) {
        tm.tm_month = 0;
    } else if (strcmp(targv[2], "feb") == 0) {
        tm.tm_month = 1;
    } else if (strcmp(targv[2], "mar") == 0) {
        tm.tm_month = 2;
    } else if (strcmp(targv[2], "apr") == 0) {
        tm.tm_month = 3;
    } else if (strcmp(targv[2], "may") == 0) {
        tm.tm_month = 4;
    } else if (strcmp(targv[2], "jun") == 0) {
        tm.tm_month = 5;
    } else if (strcmp(targv[2], "jul") == 0) {
        tm.tm_month = 6;
    } else if (strcmp(targv[2], "aug") == 0) {
        tm.tm_month = 7;
    } else if (strcmp(targv[2], "sep") == 0) {
        tm.tm_month = 8;
    } else if (strcmp(targv[2], "oct") == 0) {
        tm.tm_month = 9;
    } else if (strcmp(targv[2], "nov") == 0) {
        tm.tm_month = 10;
    } else if (strcmp(targv[2], "dec") == 0) {
        tm.tm_month = 11;
    } else {
        tm.tm_month = atoi(targv[2]);
    }

    tm.tm_year = atoi(targv[3]) - 1900;

    if (!rtc_valid_tm(&tm)) {
        vmm_cdev_printf(cdev, "Error: invalid date-time\n");
        return VMM_ERR_FAIL;
    }

    rc = rtc_device_set_time(rtc, &tm);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: set_time failed for rtc %s\n", name);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief `rtcdev` 命令的分发入口
 *
 * @details `argv[0]` 是命令名 `rtcdev`，`argv[1]` 是子命令，`argv[2]` 是 RTC
 * 设备名。分发规则：
 * - `rtcdev help`、`rtcdev list` 要求 `argc == 2`，分别打印用法或设备列表，
 *   返回 VMM_OK；
 * - `argc < 3`（包括只输入 `rtcdev`）打印用法并返回 VMM_ERR_FAIL；
 * - `sync_wall_clock`、`sync_device`、`get_time` 只要 `argc >= 3` 即接受，
 *   取 `argv[2]` 为设备名，其后的多余参数被忽略；
 * - `set_time` 要求 `argc == 7`（设备名之外恰好 4 个时间参数：时间串、日、月、
 *   年），以 `argc - 3` 和 `&argv[3]` 交给处理函数；参数个数不符则落到最后的
 *   用法打印分支；
 * - 其他子命令名打印用法并返回 VMM_ERR_FAIL。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 透传各子命令处理函数的返回值；用法不符返回 VMM_ERR_FAIL
 */
static int cmd_rtcdev_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_rtcdev_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_rtcdev_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        cmd_rtcdev_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "sync_wall_clock") == 0) {
        return cmd_rtcdev_sync_wall_clock(cdev, argv[2]);
    } else if (strcmp(argv[1], "sync_device") == 0) {
        return cmd_rtcdev_sync_device(cdev, argv[2]);
    } else if (strcmp(argv[1], "get_time") == 0) {
        return cmd_rtcdev_get_time(cdev, argv[2]);
    } else if ((strcmp(argv[1], "set_time") == 0) && argc == 7) {
        return cmd_rtcdev_set_time(cdev, argv[2], argc - 3, &argv[3]);
    }

    cmd_rtcdev_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `rtcdev` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_rtcdev = {
    .name  = "rtcdev",                   /**< 命令名称 */
    .desc  = "rtc device commands",      /**< 命令描述：RTC 设备命令 */
    .usage = cmd_rtcdev_usage,           /**< 用法输出回调 */
    .exec  = cmd_rtcdev_exec,            /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `rtcdev` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_rtcdev_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_rtcdev);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_rtcdev_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_rtcdev);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
