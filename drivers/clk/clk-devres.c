/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file clk-devres.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief generic clocking devres APIs
 *
 * Adapted from linux/drivers/clk/clk-devres.c
 *
 * The original source is licensed under GPL.
 */

#include <drv/clk.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/**
 * @brief 设备资源释放回调：归还一个时钟引用
 *
 * 资源槽里存的是时钟句柄本身（类型为指向 clk 的指针），取出后调用 clock_put
 * 递减引用计数；引用归零时由时钟核心释放句柄。资源框架在设备销毁或显式
 * 释放资源时调用本回调，因此调用方不需要再手工 clock_put。
 *
 * @param[in] dev 资源所属设备，本回调未使用
 * @param[in] res 指向保存时钟句柄的资源槽
 */
static void devm_clock_release(vmm_device_t *dev, void *res)
{
    clock_put(*(struct clk **)res);
}

/**
 * @brief 获取时钟并把释放责任托管给设备资源框架
 *
 * 先向资源框架申请一块只够放一个 clk 指针的资源槽，申请失败直接返回 NOMEM
 * 错误指针；然后用 clock_get 取时钟。取到有效句柄时把句柄写进槽并登记资源，
 * 设备销毁时由 devm_clock_release 自动 clock_put；取失败时立即释放资源槽并
 * 把原始错误指针原样返回。分配与登记分成两步，保证失败路径不会留下空槽。
 *
 * @param[in] dev 申请时钟的设备，同时作为资源的宿主
 * @param[in] id 连接名，可为 NULL 表示取该设备的第一个时钟
 * @return 成功返回带一次引用的时钟句柄；失败返回错误指针（资源槽申请失败
 *         为 VMM_ERR_NOMEM，否则为 clock_get 的错误码）
 */
struct clk *devm_clock_get(vmm_device_t *dev, const char *id)
{
    struct clk **ptr, *clk;

    ptr = vmm_device_resource_alloc(devm_clock_release, sizeof(*ptr));

    if (!ptr) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    clk = clock_get(dev, id);

    if (!VMM_IS_ERR(clk)) {
        *ptr = clk;
        vmm_device_resource_add(dev, ptr);
    } else {
        vmm_device_resource_free(ptr);
    }

    return clk;
}

VMM_ERR_XPORT_SYMBOL(devm_clock_get);

/**
 * @struct clock_bulk_device_resource
 * @brief 批量时钟的托管资源，记录调用方表地址与表项个数
 *
 * 该结构只保存指针而不复制时钟表，因此调用方提供的 clock_bulk_data 数组
 * 必须一直有效到资源被释放为止。
 * - clks：调用方传入的批量时钟描述表首地址
 * - num_clocks：表项个数，释放时原样传给 clock_bulk_put
 */
struct clock_bulk_device_resource {
    struct clock_bulk_data *clks;
    int                     num_clocks;
};

/**
 * @brief 设备资源释放回调：归还整批时钟引用
 *
 * 把资源槽造型为批量时钟资源结构，按其中记录的个数调用 clock_bulk_put
 * 逆序释放全部时钟，并把表项里的句柄逐个置空。表本身归调用方所有，本回调
 * 不释放表内存。
 *
 * @param[in] dev 资源所属设备，本回调未使用
 * @param[in] res 指向 clock_bulk_device_resource 的资源槽
 */
static void devm_clock_bulk_release(vmm_device_t *dev, void *res)
{
    struct clock_bulk_device_resource *devres = res;

    clock_bulk_put(devres->num_clocks, devres->clks);
}

/**
 * @brief 批量获取时钟并把释放责任托管给设备资源框架
 *
 * 先申请资源槽，失败返回 NOMEM；再调用 clock_bulk_get 逐项取时钟，成功后
 * 把调用方的表地址与表项个数记录进资源并登记，失败时释放资源槽并返回
 * clock_bulk_get 的错误码（此时 clock_bulk_get 已经回收了部分获取的引用）。
 *
 * @param[in] dev 申请时钟的设备，同时作为资源的宿主
 * @param[in] num_clocks 表项个数
 * @param[in,out] clks 批量时钟描述表，成功时每项句柄有效，失败时全为 NULL
 * @return 0 表示全部获取成功；否则返回失败项的错误码或资源槽申请失败的
 *         VMM_ERR_NOMEM
 */
int devm_clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks)
{
    struct clock_bulk_device_resource *devres;
    int                                ret;

    devres = vmm_device_resource_alloc(devm_clock_bulk_release, sizeof(*devres));

    if (!devres) {
        return VMM_ERR_NOMEM;
    }

    ret = clock_bulk_get(dev, num_clocks, clks);

    if (!ret) {
        devres->clks       = clks;
        devres->num_clocks = num_clocks;
        vmm_device_resource_add(dev, devres);
    } else {
        vmm_device_resource_free(devres);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(devm_clock_bulk_get);

/**
 * @brief 资源匹配回调：判断资源槽里是否保存了指定时钟
 *
 * 把资源槽造型为 clk 指针的指针，与 data 中的句柄做指针相等比较。槽本身为
 * 空或槽内句柄为空属于异常状态，用 WARN_ON 报出来并返回 0，避免把空指针
 * 当成匹配结果。
 *
 * @param[in] dev 资源所属设备，本回调未使用
 * @param[in] res 指向保存时钟句柄的资源槽
 * @param[in] data 要查找的时钟句柄
 * @return 1 表示匹配，0 表示不匹配或资源槽无效
 */
static int devm_clock_match(vmm_device_t *dev, void *res, void *data)
{
    struct clk **c = res;

    if (!c || !*c) {
        WARN_ON(!c || !*c);
        return 0;
    }

    return *c == data;
}

/**
 * @brief 提前释放一个由 devm 托管的时钟
 *
 * 借资源框架的 release 接口按 devm_clock_match 找到保存该时钟的资源槽，
 * 匹配成功后由框架调用 devm_clock_release 完成 clock_put 并回收资源槽；
 * 找不到匹配资源时 release 返回非 0，用 WARN_ON 暴露这类不配对调用。
 *
 * @param[in] dev 资源所属设备
 * @param[in] clk 要归还的时钟句柄
 */
void devm_clock_put(vmm_device_t *dev, struct clk *clk)
{
    int ret;

    ret = vmm_device_resource_release(dev, devm_clock_release, devm_clock_match, clk);

    WARN_ON(ret);
}

VMM_ERR_XPORT_SYMBOL(devm_clock_put);

/**
 * @brief 从设备树节点取时钟并把释放责任托管给设备资源框架
 *
 * 与 devm_clock_get 结构相同，只是时钟来源换成 of_clock_get_by_name，直接
 * 在传入的 np 上按 con_id 解析 clocks 与 clock-names 属性；dev 仅用于挂接
 * 资源，不参与时钟查找。成功时把句柄写入资源槽并登记，失败时释放槽并返回
 * 原始错误指针（含 PROBE_DEFER，调用方可据此延迟探测）。
 *
 * @param[in] dev 资源宿主设备
 * @param[in] np 提供 clocks 属性的设备树节点
 * @param[in] con_id 连接名，可为 NULL 表示取第一个时钟
 * @return 成功返回带一次引用的时钟句柄；失败返回错误指针
 */
struct clk *devm_get_clock_from_child(vmm_device_t *dev, vmm_device_tree_node_t *np, const char *con_id)
{
    struct clk **ptr, *clk;

    ptr = vmm_device_resource_alloc(devm_clock_release, sizeof(*ptr));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!ptr) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    clk = of_clock_get_by_name(np, con_id);

    if (!VMM_IS_ERR(clk)) {
        *ptr = clk;
        vmm_device_resource_add(dev, ptr);
    } else {
        vmm_device_resource_free(ptr);
    }

    return clk;
}

VMM_ERR_XPORT_SYMBOL(devm_get_clock_from_child);
