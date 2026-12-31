/**
 * @file drivers/i2c/i2c-boardinfo.c
 * @brief 中文简要说明
 */
/*
 * i2c-boardinfo.c - collect pre-declarations of I2C devices
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301 USA.
 */

#include <linux/export.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/rwsem.h>
#include <linux/slab.h>

#include "i2c-core.h"

/* These symbols are exported ONLY FOR the i2c core.
 * No other users will be supported.
 */
DECLARE_RWSEM(__i2c_board_lock);
EXPORT_SYMBOL_GPL(__i2c_board_lock);

LIST_HEAD(__i2c_board_list);
EXPORT_SYMBOL_GPL(__i2c_board_list);

int __i2c_first_dynamic_bus_num;
EXPORT_SYMBOL_GPL(__i2c_first_dynamic_bus_num);

/**
 * @brief 静态登记属于某个 I2C 总线的板级设备描述
 *
 * @details 实现要点：
 *          - 在 __i2c_board_lock 写锁保护下执行；
 *          - 若 busnum 不小于当前首个动态总线号，则把动态总线号后移到 busnum+1，
 *            从而为该总线预留编号，使其不参与动态分配；
 *          - 为 info 中每个描述符分配 struct i2c_devinfo 并复制描述符内容，
 *            追加到全局链表 __i2c_board_list 尾部，待适配器注册后再创建设备；
 *          - len 为 0 时只预留总线号；任一分配失败即返回 -ENOMEM，
 *            此前已登记的描述符仍保留。
 *          调用者需在适配器驱动注册前调用（属于 __init 段）。
 *
 * @param[in] busnum 设备所属的 I2C 总线号
 * @param[in] info 设备描述符数组，内容被逐项复制（内嵌指针不会被深拷贝）
 * @param[in] len 描述符个数，可为 0 以仅预留总线号
 *
 * @return 0 表示成功，-ENOMEM 表示内存分配失败
 *
 * @note 本函数已登记为 __init，只在初始化阶段可用。
 */
int __init i2c_register_board_info(int busnum, struct i2c_board_info const *info, unsigned len)
{
    int status;

    down_write(&__i2c_board_lock);

    /* dynamic bus numbers will be assigned after the last static one */
    if (busnum >= __i2c_first_dynamic_bus_num) {
        __i2c_first_dynamic_bus_num = busnum + 1;
    }

    for (status = 0; len; len--, info++) {
        struct i2c_devinfo *devinfo;

        devinfo = kzalloc(sizeof(*devinfo), GFP_KERNEL);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!devinfo) {
            pr_debug("i2c-core: can't register boardinfo!\n");
            status = -ENOMEM;
            break;
        }

        devinfo->busnum     = busnum;
        devinfo->board_info = *info;
        list_add_tail(&devinfo->list, &__i2c_board_list);
    }

    up_write(&__i2c_board_lock);

    return status;
}
