/**
 * @file tools/openconf/openconf_const.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2002 Roman Zippel <zippel@linux-m68k.org>
 * Released under the terms of the GNU GPL v2.0.
 */

/**
 * @file openconf_const.h
 * @author Roman Zippel (zippel@linux-m68k.org)
 * @brief OpenConf 配置器的包名、环境变量名与默认文件名常量表。
 *
 * @details 本文件把散落在 `confdata.c`、`mconf.c` 里的字符串常量集中一处，
 * 分三类：
 *  - 包与本地化：`OPENCONF_PACKAGE` 用于 gettext 消息域，`OPENCONF_LOCALEDIR`
 *    是翻译文件搜索目录；
 *  - 环境变量名：`OPENCONF_*_ENVNAME` 是运行期可覆盖各项路径的开关，
 *    `confdata.c` 与 `mconf.c` 依次读取它们来决定读哪个 `Kconfig` 入口、
 *    把 `.config` 存到哪里、生成哪个 `openconf.conf` 与 `openconf.h`；
 *  - 默认值：`OPENCONF_*_DEFAULT` 在对应环境变量缺失时使用，
 *    其中 `OPENCONF_ALLCONFIG_*` 是给 `all*config` 目标预置的配置文件名。
 *
 * 这些宏全是纯字符串字面量，不参与 hypervisor 编译产物，只在构建期生效。
 *
 * @note 环境变量名前缀由上游 Kconf 的 `KCONFIG_` 改写而来，与工程内其它
 *    `OPENCONF_` 宏共享前缀，因此检索时容易与 `openconf.h` 里的类型宏混淆。
 *    属代码现状，本批仅登记不改。
 */

#ifndef OPENCONF_CONST_H
#define OPENCONF_CONST_H

/**
 * @name 包名与本地化目录
 *  @{
 */
#define OPENCONF_PACKAGE                  "openconf" /**< gettext 消息域与错误提示里使用的程序名 */
#define OPENCONF_LOCALEDIR                "/usr/share/locale" /**< 翻译文件（`*.mo`）搜索根目录 */
/**@}*/

/**
 * @name 环境变量名
 *
 * 配置器在启动时按这些名字查询环境，以便在不改构建脚本的情况下重定位
 * 各个输入/输出文件；名称本身带 `OPENCONF_` 前缀，避免与其它工具的变量冲突。
 *  @{
 */
#define OPENCONF_PROJECT_ENVNAME          "OPENCONF_PROJECT" /**< 工程名，影响生成的头部注释 */
#define OPENCONF_VERSION_ENVNAME          "OPENCONF_VERSION"
#define OPENCONF_INPUT_ENVNAME            "OPENCONF_INPUT"
#define OPENCONF_CONFIG_ENVNAME           "OPENCONF_CONFIG"
#define OPENCONF_TMPDIR_ENVNAME           "OPENCONF_TMPDIR"
#define OPENCONF_AUTOCONFIG_ENVNAME       "OPENCONF_AUTOCONFIG"
#define OPENCONF_AUTOHEADER_ENVNAME       "OPENCONF_AUTOHEADER"
#define OPENCONF_OVERWRITECONFIG_ENVNAME  "OPENCONF_OVERWRITECONFIG"
#define OPENCONF_NOTIMESTAMP_ENVNAME      "OPENCONF_NOTIMESTAMP"
#define OPENCONF_ALLCONFIG_ENVNAME        "OPENCONF_ALLCONFIG"
#define OPENCONF_NOSILENTUPDATE_ENVNAME   "OPENCONF_NOSILENTUPDATE"
#define OPENCONF_SRCTREE_ENVNAME          "OPENCONF_SRCTREE"
#define OPENCONF_MENUCONFIG_MODE_ENVNAME  "OPENCONF_MENUCONFIG_MODE"
#define OPENCONF_MENUCONFIG_COLOR_ENVNAME "OPENCONF_MENUCONFIG_COLOR" /**< 配色方案选择（如背景色/前景色设置） */
/**@}*/

/**
 * @name 各配置项的默认值
 *
 * 对应环境变量未设置时使用；文件名都是相对构建目录解释的。
 *  @{
 */
#define OPENCONF_PROJECT_DEFAULT          "Sample Project" /**< 未指定工程名时的占位名 */
#define OPENCONF_VERSION_DEFAULT          "1.0"
#define OPENCONF_INPUT_DEFAULT            "openconf.cfg"
#define OPENCONF_CONFIG_DEFAULT           ".config"
#define OPENCONF_TMPDIR_DEFAULT           "./tmp"
#define OPENCONF_AUTOCONFIG_DEFAULT       "openconf.conf"
#define OPENCONF_AUTOHEADER_DEFAULT       "openconf.h"
#define OPENCONF_ALLCONFIG_ALL            "all.config"
#define OPENCONF_ALLCONFIG_ALLNO          "allno.config"
#define OPENCONF_ALLCONFIG_ALLMOD         "allmod.config"
#define OPENCONF_ALLCONFIG_ALLYES         "allyes.config"
#define OPENCONF_ALLCONFIG_ALLRANDOM      "allrandom.config" /**< `allrandom` 目标的预置配置文件名 */
/**@}*/

#ifndef PATH_MAX
#define PATH_MAX 1024                                          /**< 路径缓冲长度上限，宿主头文件未定义时兜底 */
#endif

#endif /* OPENCONF_CONST_H */
