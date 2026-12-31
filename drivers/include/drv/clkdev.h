/**
 * @file drivers/include/drv/clkdev.h
 * @brief 中文简要说明
 */
#ifndef __CLKDEV_H__
#define __CLKDEV_H__

#include <vmm_compiler.h>
#include <vmm_types.h>

struct clk;
struct clock_hw;
struct vmm_device;
typedef struct vmm_device vmm_device_t;

struct clock_lookup {
    list_head_t      node;
    const char      *dev_id;
    const char      *con_id;
    struct clk      *clk;
    struct clock_hw *clock_hw;
};

#define CLKDEV_INIT(d, n, c)                                                                                                                         \
    {                                                                                                                                                \
        .dev_id = d, .con_id = n, .clk = c,                                                                                                          \
    }

struct clock_lookup *clkdev_alloc(struct clk *clk, const char *con_id, const char *dev_fmt, ...) __printf(3, 4);
struct clock_lookup *clkdev_hw_alloc(struct clock_hw *hw, const char *con_id, const char *dev_fmt, ...) __printf(3, 4);

void clkdev_add(struct clock_lookup *cl);
void clkdev_drop(struct clock_lookup *cl);

struct clock_lookup *clkdev_create(struct clk *clk, const char *con_id, const char *dev_fmt, ...) __printf(3, 4);
struct clock_lookup *clkdev_hw_create(struct clock_hw *hw, const char *con_id, const char *dev_fmt, ...) __printf(3, 4);

void clkdev_add_table(struct clock_lookup *, size_t);
int  clock_add_alias(const char *, const char *, const char *, vmm_device_t *);

int clock_register_clockdev(struct clk *, const char *, const char *);
int clock_hw_register_clockdev(struct clock_hw *, const char *, const char *);

#ifdef CONFIG_COMMON_CLK
int  __clock_get(struct clk *clk);
void __clock_put(struct clk *clk);
#endif

#endif
