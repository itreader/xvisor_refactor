/**
 * @file drivers/mmc/core/sdio_bus.h
 * @brief 中文简要说明
 */

#ifndef __MMC_CORE_SDIO_BUS_H__
#define __MMC_CORE_SDIO_BUS_H__

struct sdio_func *sdio_alloc_func(struct mmc_card *card);
int               sdio_add_func(struct sdio_func *func);
void              sdio_remove_func(struct sdio_func *func);

int  sdio_register_bus(void);
void sdio_unregister_bus(void);

#endif
