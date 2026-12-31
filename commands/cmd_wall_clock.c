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
 * @file cmd_wall_clock.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief wall_clock 命令的实现
 *
 * @details 提供 `wall_clock` 命令行子命令，用于读取和设置虚拟管理程序的壁钟
 * （wall-clock）本地时间与时区。子命令包括 `help`、`get_time`、
 * `set_time <hour>:<min>:<sec> <day> <month> <year> [+/-<tz_hour>:<tz_min>]`、
 * `get_timezone`、`set_timezone +/-<tz_hour>:<tz_min>`，底层调用
 * `vmm_wall_clock_get_timeofday()`、`vmm_wall_clock_set_local_time()`、
 * `vmm_wall_clock_set_timezone()` 等核心接口。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_wall_clock.h>

#define MODULE_DESC      "Command wall_clock"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_wall_clock_init
#define MODULE_EXIT      cmd_wall_clock_exit

/**
 * @brief 输出 `wall_clock` 命令的用法帮助
 *
 * @details 除子命令格式外，还说明各取值范围：时 0..23、分/秒 0..59、日 0..31、
 * 月为 jan..dec 三字母缩写、年须大于 1970，以及时区的时/分含义。
 *
 * @param[in] cdev 接收帮助文本的输出字符设备（终端）
 */
static void cmd_wall_clock_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   wall_clock help\n");
    vmm_cdev_printf(cdev, "   wall_clock get_time\n");
    vmm_cdev_printf(
        cdev, "   wall_clock set_time <hour>:<min>:<sec> "
              "<day> <month> <year> [+/-<tz_hour>:<tz_min>]\n");
    vmm_cdev_printf(cdev, "   wall_clock get_timezone\n");
    vmm_cdev_printf(cdev, "   wall_clock set_timezone +/-<tz_hour>:<tz_min>\n");
    vmm_cdev_printf(cdev, "Note:\n");
    vmm_cdev_printf(cdev, "   <hour>    = any value between 0..23\n");
    vmm_cdev_printf(cdev, "   <minute>  = any value between 0..59\n");
    vmm_cdev_printf(cdev, "   <second>  = any value between 0..59\n");
    vmm_cdev_printf(cdev, "   <day>     = any value between 0..31\n");
    vmm_cdev_printf(
        cdev, "   <month>   = Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|"
              "Sep|Oct|Nov|Dec\n");
    vmm_cdev_printf(cdev, "   <year>    = any value greater than 1970\n");
    vmm_cdev_printf(cdev, "   <tz_hour> = timezone hour\n");
    vmm_cdev_printf(cdev, "   <tz_min>  = timezone minutes\n");
}

/**
 * @brief 读取并打印当前壁钟时间与所在时区
 *
 * @details 调用 `vmm_wall_clock_get_timeofday()` 取得当前时间值与时区，再以
 * `vmm_wall_clock_mkinfo(tv.tv_sec, 0, &ti)` 将秒数换算为日历字段（偏移传 0，
 * 打印的时刻为 UTC）。输出顺序：星期缩写（按 `tm_week_of_day` 0..6 对应
 * Sun..Sat）、月份缩写（按 `tm_month` 0..11 对应 Jan..Dec）、日与时:分:秒、
 * 时区（按 `tz_minutes_greenwich` 打印 UTC/UTC±h:m，负值先取反）、年份
 * （`tm_year + 1900`）。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @return 成功返回 VMM_OK；读取失败时打印错误并透传
 *         `vmm_wall_clock_get_timeofday()` 的错误码
 *
 * @note 星期/月份 switch 的 default 分支打印错误后仍继续打印后续字段，
 * 正常换算结果不会落入 default；年份用 `%ld`（有符号 long 格式）打印
 * `uint32_t` 表达式的值，属于格式符类型不匹配。本批为纯注释批次，未修改该代码。
 */
static int cmd_wall_clock_get_time(vmm_char_device_t *cdev)
{
    int              rc;
    vmm_time_info_t  ti;
    vmm_time_value_t tv;
    vmm_timezone_t   tz;

    rc = vmm_wall_clock_get_timeofday(&tv, &tz);

    if (rc) {
        vmm_cdev_printf(cdev, "Error: get_time failed\n");
        return rc;
    }

    vmm_wall_clock_mkinfo(tv.tv_sec, 0, &ti);

    switch (ti.tm_week_of_day) {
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

    switch (ti.tm_month) {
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

    vmm_cdev_printf(cdev, "%2d %d:%d:%d ", ti.tm_month_of_day, ti.tm_hour, ti.tm_minute, ti.tm_second);

    if (tz.tz_minutes_greenwich == 0) {
        vmm_cdev_printf(cdev, "UTC ");
    } else if (tz.tz_minutes_greenwich < 0) {
        tz.tz_minutes_greenwich *= -1;
        vmm_cdev_printf(cdev, "UTC-%d:%d ", tz.tz_minutes_greenwich / 60, tz.tz_minutes_greenwich % 60);
    } else {
        vmm_cdev_printf(cdev, "UTC+%d:%d ", tz.tz_minutes_greenwich / 60, tz.tz_minutes_greenwich % 60);
    }

    vmm_cdev_printf(cdev, "%ld", ti.tm_year + 1900);

    vmm_cdev_printf(cdev, "\n");

    return VMM_OK;
}

/**
 * @brief 设置壁钟本地时间（可附带时区）
 *
 * @details 对应 `wall_clock set_time <hour>:<min>:<sec> <day> <month> <year>
 * [+/-<tz_hour>:<tz_min>]`，调用方已把 `argv` 平移 2 位，故：
 * - `targv[0]`：时刻，逐字符扫描 `hh:mm:ss`，冒号切换字段、数字按十进制累积，
 *   第三个冒号之后的数字被忽略；
 * - `targv[1]`：日期，`atoi` 解析；
 * - `targv[2]`：月份，先 `str2lower` 转小写再匹配 jan..dec 缩写（映射 0..11）；
 *   匹配失败则按 `atoi` 十进制解析并减 1（假定用户输入 1..12）；
 * - `targv[3]`：年份，`atoi` 解析后减 1900；
 * - `targv[4]`（仅 `targc > 4` 时）：时区串，解析方式与
 *   `cmd_wall_clock_set_timezone()` 相同（借用 `tz_dsttime` 暂存小时段），
 *   解析成功后先调用 `vmm_wall_clock_set_timezone()` 设置时区。
 *
 * 最后用 `vmm_wall_clock_mktime()` 把各字段换算为自 1970 年起的秒数
 * （年加回 1900、月加回 1），`tv_nsec` 置 0，调用
 * `vmm_wall_clock_set_local_time()` 生效。
 *
 * @param[in] cdev  接收输出文本的字符设备（终端）
 * @param[in] targc 平移后的参数个数（由 `cmd_wall_clock_exec` 传入 `argc - 2`，
 *                  至少为 4）
 * @param[in] targv 平移后的参数数组（由 `cmd_wall_clock_exec` 传入 `&argv[2]`）
 * @return 成功返回 VMM_OK；时区或时间设置失败时打印错误并透传对应核心接口的
 *         错误码
 *
 * @note 各字段均无范围校验：月份缩写不匹配且非数字时 `atoi` 返回 0，减 1 后
 * 存入 `uint32_t` 的 `tm_month` 发生回绕，传给 `vmm_wall_clock_mktime()` 的
 * `tm_month + 1` 又回绕为 0；年份同理按无符号数参与换算。
 * 本批为纯注释批次，未修改该代码。
 */
static int cmd_wall_clock_set_time(vmm_char_device_t *cdev, int targc, char **targv)
{
    int              rc;
    char            *s;
    vmm_time_info_t  ti;
    vmm_time_value_t tv;
    vmm_timezone_t   tz;

    if (targc > 4) {
        s                       = targv[4];
        rc                      = 0;
        tz.tz_minutes_greenwich = 0;
        tz.tz_dsttime           = 0;

        if (*s == '-' || *s == '+') {
            s++;
        }

        while (*s) {
            if (*s == ':') {
                rc++;
            } else if ('0' <= *s && *s <= '9') {
                switch (rc) {
                    case 0:
                        tz.tz_dsttime = tz.tz_dsttime * 10 + (*s - '0');
                        break;

                    case 1:
                        tz.tz_minutes_greenwich = tz.tz_minutes_greenwich * 10 + (*s - '0');
                        break;

                    default:
                        break;
                };
            }

            s++;
        }

        rc = 0;
        tz.tz_minutes_greenwich += tz.tz_dsttime * 60;
        tz.tz_dsttime = 0;
        s             = targv[4];

        if (*s == '-') {
            tz.tz_minutes_greenwich *= -1;
        }

        if ((rc = vmm_wall_clock_set_timezone(&tz))) {
            vmm_cdev_printf(cdev, "Error: set_timezone failed\n");
            return rc;
        }
    }

    s            = targv[0];
    rc           = 0;
    ti.tm_hour   = 0;
    ti.tm_minute = 0;
    ti.tm_second = 0;

    while (*s) {
        if (*s == ':') {
            rc++;
        } else if ('0' <= *s && *s <= '9') {
            switch (rc) {
                case 0:
                    ti.tm_hour = ti.tm_hour * 10 + (*s - '0');
                    break;

                case 1:
                    ti.tm_minute = ti.tm_minute * 10 + (*s - '0');
                    break;

                case 2:
                    ti.tm_second = ti.tm_second * 10 + (*s - '0');
                    break;

                default:
                    break;
            };
        }

        s++;
    }

    rc                 = 0;
    ti.tm_month_of_day = atoi(targv[1]);
    str2lower(targv[2]);

    if (strcmp(targv[2], "jan") == 0) {
        ti.tm_month = 0;
    } else if (strcmp(targv[2], "feb") == 0) {
        ti.tm_month = 1;
    } else if (strcmp(targv[2], "mar") == 0) {
        ti.tm_month = 2;
    } else if (strcmp(targv[2], "apr") == 0) {
        ti.tm_month = 3;
    } else if (strcmp(targv[2], "may") == 0) {
        ti.tm_month = 4;
    } else if (strcmp(targv[2], "jun") == 0) {
        ti.tm_month = 5;
    } else if (strcmp(targv[2], "jul") == 0) {
        ti.tm_month = 6;
    } else if (strcmp(targv[2], "aug") == 0) {
        ti.tm_month = 7;
    } else if (strcmp(targv[2], "sep") == 0) {
        ti.tm_month = 8;
    } else if (strcmp(targv[2], "oct") == 0) {
        ti.tm_month = 9;
    } else if (strcmp(targv[2], "nov") == 0) {
        ti.tm_month = 10;
    } else if (strcmp(targv[2], "dec") == 0) {
        ti.tm_month = 11;
    } else {
        ti.tm_month = atoi(targv[2]);
        /* Directly entered month will have range 1-12. */
        ti.tm_month--;
    }

    ti.tm_year = atoi(targv[3]) - 1900;

    tv.tv_sec  = vmm_wall_clock_mktime(ti.tm_year + 1900, ti.tm_month + 1, ti.tm_month_of_day, ti.tm_hour, ti.tm_minute, ti.tm_second);
    tv.tv_nsec = 0;

    if ((rc = vmm_wall_clock_set_local_time(&tv))) {
        vmm_cdev_printf(cdev, "Error: set_local_time failed\n");
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 读取并打印当前壁钟时区
 *
 * @details 调用 `vmm_wall_clock_get_timezone()`，按 `tz_minutes_greenwich`
 * 打印：0 打印 UTC；负值取反后打印 `UTC-h:m`；正值打印 `UTC+h:m`
 * （h/m 由总分钟数除以、模 60 得到）。夏令时字段不参与打印。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @return 成功返回 VMM_OK；读取失败时打印错误并透传
 *         `vmm_wall_clock_get_timezone()` 的错误码
 */
static int cmd_wall_clock_get_timezone(vmm_char_device_t *cdev)
{
    int            rc;
    vmm_timezone_t tz;

    if ((rc = vmm_wall_clock_get_timezone(&tz))) {
        vmm_cdev_printf(cdev, "Error: get_timezone failed\n");
        return rc;
    }

    if (tz.tz_minutes_greenwich == 0) {
        vmm_cdev_printf(cdev, "UTC\n");
    } else if (tz.tz_minutes_greenwich < 0) {
        tz.tz_minutes_greenwich *= -1;
        vmm_cdev_printf(cdev, "UTC-%d:%d\n", tz.tz_minutes_greenwich / 60, tz.tz_minutes_greenwich % 60);
    } else {
        vmm_cdev_printf(cdev, "UTC+%d:%d\n", tz.tz_minutes_greenwich / 60, tz.tz_minutes_greenwich % 60);
    }

    return VMM_OK;
}

/**
 * @brief 解析时区字符串并设置壁钟时区
 *
 * @details 对应 `wall_clock set_timezone +/-<tz_hour>:<tz_min>`。逐字符扫描
 * `tzstr`：跳过可选的前导 `+`/`-`；冒号切换到下一字段；数字段按十进制累积，
 * 第一段（小时）先借 `tz_dsttime` 字段暂存，第二段（分钟）存入
 * `tz_minutes_greenwich`，第三段之后的数字被忽略。扫描完成后
 * `tz_minutes_greenwich += 暂存小时 * 60` 并清零 `tz_dsttime`，若原始首字符
 * 为 `-` 则整体取负。最后调用 `vmm_wall_clock_set_timezone()` 生效（核心层会
 * 按新旧时区差同步调整当前时间秒数）。字符串无范围校验。
 *
 * @param[in] cdev  接收输出文本的字符设备（终端）
 * @param[in] tzstr 时区字符串，形如 `+05:30` 或 `-08:00`
 * @return 成功返回 VMM_OK；设置失败时打印错误并透传
 *         `vmm_wall_clock_set_timezone()` 的错误码
 */
static int cmd_wall_clock_set_timezone(vmm_char_device_t *cdev, char *tzstr)
{
    int            rc;
    char          *s;
    vmm_timezone_t tz;

    s                       = tzstr;
    rc                      = 0;
    tz.tz_minutes_greenwich = 0;
    tz.tz_dsttime           = 0;

    if (*s == '-' || *s == '+') {
        s++;
    }

    while (*s) {
        if (*s == ':') {
            rc++;
        } else if ('0' <= *s && *s <= '9') {
            switch (rc) {
                case 0:
                    tz.tz_dsttime = tz.tz_dsttime * 10 + (*s - '0');
                    break;

                case 1:
                    tz.tz_minutes_greenwich = tz.tz_minutes_greenwich * 10 + (*s - '0');
                    break;

                default:
                    break;
            };
        }

        s++;
    }

    rc = 0;
    tz.tz_minutes_greenwich += tz.tz_dsttime * 60;
    tz.tz_dsttime = 0;
    s             = tzstr;

    if (*s == '-') {
        tz.tz_minutes_greenwich *= -1;
    }

    if ((rc = vmm_wall_clock_set_timezone(&tz))) {
        vmm_cdev_printf(cdev, "Error: set_timezone failed\n");
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief `wall_clock` 命令的分发入口
 *
 * @details 按 `argc` 与 `argv[1]` 分发子命令：
 * - `wall_clock help`（argc == 2）：打印用法；
 * - `wall_clock get_time`：读取当前时间（不限附加参数个数）；
 * - `wall_clock get_timezone`：读取当前时区（不限附加参数个数）；
 * - `wall_clock set_time <hour>:<min>:<sec> <day> <month> <year>
 *   [+/-<tz_hour>:<tz_min>]`（argc >= 6）：以 `argc - 2`/`&argv[2]` 平移传入；
 * - `wall_clock set_timezone +/-<tz_hour>:<tz_min>`（argc == 3）：直接传
 *   `argv[2]` 字符串。
 *
 * 数值与日期均按子处理函数的逐字符/`atoi` 方式解析，解析失败不单独报错。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 各子命令处理函数的返回值透传；argc < 2、子命令未知或必需参数不足
 *         时打印用法并返回 VMM_ERR_FAIL
 */
static int cmd_wall_clock_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_wall_clock_usage(cdev);
            return VMM_OK;
        }
    }

    if (argc < 2) {
        cmd_wall_clock_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "get_time") == 0) {
        return cmd_wall_clock_get_time(cdev);
    } else if ((strcmp(argv[1], "set_time") == 0) && argc >= 6) {
        return cmd_wall_clock_set_time(cdev, argc - 2, &argv[2]);
    } else if (strcmp(argv[1], "get_timezone") == 0) {
        return cmd_wall_clock_get_timezone(cdev);
    } else if ((strcmp(argv[1], "set_timezone") == 0) && argc == 3) {
        return cmd_wall_clock_set_timezone(cdev, argv[2]);
    }

    cmd_wall_clock_usage(cdev);
    return VMM_ERR_FAIL;
}

/** @brief `wall_clock` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_wall_clock = {
    .name  = "wall_clock",                             /**< 命令名称 */
    .desc  = "wall-clock commands",                   /**< 命令描述：壁钟命令 */
    .usage = cmd_wall_clock_usage,                    /**< 用法输出回调 */
    .exec  = cmd_wall_clock_exec,                     /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `wall_clock` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_wall_clock_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_wall_clock);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_wall_clock_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_wall_clock);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
