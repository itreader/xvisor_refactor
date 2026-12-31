/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_version.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VMM 版本号定义
 *
 * @details 版本号取自 OpenConf 生成的 CONFIG_MAJOR、CONFIG_MINOR 和
 *          CONFIG_RELEASE；配置了 CONFIG_GITDESC 时还会提供 git 描述串。
 */
#ifndef _VMM_VERSION_H__
#define _VMM_VERSION_H__

/** @name 版本标识
 * @{
 */
#define VMM_NAME            "Xvisor"       /**< 产品名称字符串 */
#define VMM_VERSION_MAJOR   CONFIG_MAJOR   /**< 主版本号 */
#define VMM_VERSION_MINOR   CONFIG_MINOR   /**< 次版本号 */
#define VMM_VERSION_RELEASE CONFIG_RELEASE /**< 发布版本号 */
#ifdef CONFIG_GITDESC
#define VMM_VERSION_GITDESC CONFIG_GITDESC /**< git 版本描述字符串（通常为 git describe 输出） */
#endif
/** @} */

#endif
