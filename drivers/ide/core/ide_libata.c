/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file ide_libata.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief IDE ATA framework
 */

#include <asm/io.h>
#include <drv/ide/ata.h>
#include <drv/ide/ide.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_timer.h>
#include <vmm_types.h>

/**
 * @brief 向 ATA 通道寄存器写一个字节
 *
 * @details 按寄存器编号换算端口：小于 0x08 用 base，0x08 到 0x0B 用 base 偏移
 *          6，0x0C 到 0x0D 用 ctrl 偏移 0x0A，0x0E 到 0x15 用 bmide 偏移
 *          0x0E，更大的编号直接忽略。访问 0x08 到 0x0B 这组寄存器前后，会向
 *          控制寄存器写入 0x80 | int_en 与 int_en，临时屏蔽并恢复中断。
 *
 * @param[in] channel ATA 通道
 * @param[in] reg ATA 寄存器编号（0x00 到 0x15）
 * @param[in] data 要写入的字节
 */

static void ide_write(struct ide_channel *channel, uint8_t reg, uint8_t data)
{
    int port;

    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, 0x80 | channel->int_en);
    }

    if (reg < 0x08) {
        port = channel->base + reg - 0x00;
    } else if (reg < 0x0c) {
        port = channel->base + reg - 0x06;
    } else if (reg < 0x0e) {
        port = channel->ctrl + reg - 0x0a;
    } else if (reg < 0x16) {
        port = channel->bmide + reg - 0x0e;
    } else {
        return; /* Unkown IO port ??? */
    }

    outb(data, port);

    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, channel->int_en);
    }
}

/**
 * @brief 从 ATA 通道寄存器读一个字节
 *
 * @details 端口换算规则与 ide_write() 相同；访问 0x08 到 0x0B 这组寄存器前后
 *          同样临时屏蔽并恢复中断。编号超出 0x15 时不访问硬件。
 *
 * @param[in] channel ATA 通道
 * @param[in] reg ATA 寄存器编号（0x00 到 0x15）
 *
 * @return 读到的字节；未知寄存器编号返回 0
 */

static uint8_t ide_read(struct ide_channel *channel, uint8_t reg)
{
    uint8_t result = 0; /* Assume it will work. */

    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, 0x80 | channel->int_en);
    }

    if (reg < 0x08) {
        result = inb(channel->base + reg - 0x00);
    } else if (reg < 0x0C) {
        result = inb(channel->base + reg - 0x06);
    } else if (reg < 0x0E) {
        result = inb(channel->ctrl + reg - 0x0A);
    } else if (reg < 0x16) {
        result = inb(channel->bmide + reg - 0x0E);
    }

    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, channel->int_en);
    }

    return result;
}

/**
 * @brief 打印并翻译 IDE 错误码
 *
 * @details err 为 0 时直接返回。err 为 1（设备故障）、3（读不到数据）、
 *          4（写保护）时打印对应信息并返回固定错误码；err 为 2 时读取错误
 *          寄存器，按其中置位的错误位打印具体原因（地址标记、介质错误、命令
 *          中止、ID 未找到、不可纠正错误、坏扇区等），多个位同时置位时以最后
 *          匹配的一位对应的错误码为准。最后追加打印通道、主从与设备型号。
 *
 * @param[in] drive 出错的 IDE 驱动器，用于取通道号、主从号与型号
 * @param[in] err 待解释的错误码（0 到 4）
 *
 * @return 翻译后的错误码；0 表示无错误
 */

unsigned char ide_print_error(struct ide_drive *drive, unsigned char err)
{
    if (err == 0) {
        return err;
    }

    vmm_printf("IDE:");

    if (err == 1) {
        vmm_printf("- Device Fault\n     ");
        err = 19;
    } else if (err == 2) {
        unsigned char st = ide_read(drive->channel, ATA_REG_ERROR);

        if (st & ATA_ER_AMNF) {
            vmm_printf("- No Address Mark Found\n     ");
            err = 7;
        }

        if (st & ATA_ER_TK0NF) {
            vmm_printf("- No Media or Media Error\n     ");
            err = 3;
        }

        if (st & ATA_ER_ABRT) {
            vmm_printf("- Command Aborted\n     ");
            err = 20;
        }

        if (st & ATA_ER_MCR) {
            vmm_printf("- No Media or Media Error\n     ");
            err = 3;
        }

        if (st & ATA_ER_IDNF) {
            vmm_printf("- ID mark not Found\n     ");
            err = 21;
        }

        if (st & ATA_ER_MC) {
            vmm_printf("- No Media or Media Error\n     ");
            err = 3;
        }

        if (st & ATA_ER_UNC) {
            vmm_printf("- Uncorrectable Data Error\n     ");
            err = 22;
        }

        if (st & ATA_ER_BBK) {
            vmm_printf("- Bad Sectors\n     ");
            err = 13;
        }
    } else if (err == 3) {
        vmm_printf("- Reads Nothing\n     ");
        err = 23;
    } else if (err == 4) {
        vmm_printf("- Write Protected\n     ");
        err = 8;
    }

    vmm_printf(
        "- [%s %s] %s\n",
        /* Use the channel as an index into the array */
        (const char *[]){"Primary", "Secondary"}[drive->channel->id],
        /* Same as above, using the drive */
        (const char *[]){"Master", "Slave"}[drive->drive], drive->model);

    return err;
}

/**
 * @brief 从 ATA 数据端口批量读取双字
 *
 * @details 端口换算与中断屏蔽/恢复逻辑同 ide_write()，数据用 insl 以双字为
 *          单位搬入 buffer。
 *
 * @param[in] channel ATA 通道
 * @param[in] reg ATA 寄存器编号
 * @param[out] buffer 接收缓冲区
 * @param[in] quads 要读取的双字个数
 */

static void ide_read_buffer(struct ide_channel *channel, uint8_t reg, void *buffer, uint32_t quads)
{
    /* WARNING: This code contains a serious bug. The inline assembly
     * trashes ES and ESP for all of the code the compiler generates
     * between the inline assembly blocks.
     */
    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, 0x80 | channel->int_en);
    }

    if (reg < 0x08) {
        insl(channel->base + reg - 0x00, buffer, quads);
    } else if (reg < 0x0C) {
        insl(channel->base + reg - 0x06, buffer, quads);
    } else if (reg < 0x0E) {
        insl(channel->ctrl + reg - 0x0A, buffer, quads);
    } else if (reg < 0x16) {
        insl(channel->bmide + reg - 0x0E, buffer, quads);
    }

    if (reg > 0x07 && reg < 0x0C) {
        ide_write(channel, ATA_REG_CONTROL, channel->int_en);
    }
}

/**
 * @brief 轮询等待 ATA 设备就绪并可选地检查错误
 *
 * @details 先连读 4 次备用状态寄存器凑出约 400 纳秒延时，然后忙等状态寄存器
 *          的 BSY 位清零（无超时）；advanced_check 非 0 时再检查 ERR、DF 与
 *          DRQ，任一异常立即返回。
 *
 * @param[in] channel ATA 通道
 * @param[in] advanced_check 非 0 表示需要检查错误与 DRQ，0 表示只等 BSY 清零
 *
 * @return 0 表示就绪；1 表示设备故障；2 表示 ERR 置位；3 表示 DRQ 未置位
 */

static uint8_t ide_polling(struct ide_channel *channel, uint32_t advanced_check)
{
    int i;

    /* Delay 400 nanosecond for BSY to be set: */
    /* Reading the Alternate Status port wastes 100ns; loop four times. */
    for (i = 0; i < 4; i++) {
        ide_read(channel, ATA_REG_ALTSTATUS);
    }

    /* Wait for BSY to be cleared: */
    while (ide_read(channel, ATA_REG_STATUS) & ATA_SR_BSY) {
    }

    if (advanced_check) {
        unsigned char state = ide_read(channel, ATA_REG_STATUS);

        /* Check For Errors: */
        if (state & ATA_SR_ERR) {
            return 2;
        }

        /* Check If Device fault: */
        if (state & ATA_SR_DF) {
            return 1;
        }

        /* Check DRQ:
         * BSY = 0; DF = 0; ERR = 0 so we should check for DRQ now.
         */
        if ((state & ATA_SR_DRQ) == 0) {
            return 3;
        }
    }

    return 0;
}

/**
 * @brief 以 PIO 方式读写 ATA 设备的若干扇区
 *
 * @details 按 LBA 选择寻址方式：大于等于 0x10000000 用 LBA48（高 32 位地址
 *          寄存器固定写 0，实际可用范围仍是 32 位），驱动器支持 LBA 时用
 *          LBA28，否则退化为 CHS 换算。随后等待 BSY 清零、选择主/从设备、写入
 *          扇区计数与地址寄存器，再按寻址方式、是否 DMA 与读写方向选择 ATA
 *          命令并下发。读方向每个扇区先做完整轮询再以 insw 读 256 个字；写
 *          方向每扇区只等 BSY 后 outsw，最后下发 CACHE FLUSH 再等一次 BSY。
 *          use_dma 仅影响命令字的选择，函数并未编程总线主控寄存器，数据传输
 *          始终走 PIO。
 *
 * @param[in] drive 目标 IDE 驱动器
 * @param[in] direction ATA_READ 表示读，ATA_WRITE 表示写
 * @param[in] use_dma 为真时选择 DMA 命令（传输仍为 PIO）
 * @param[in] lba 起始逻辑块地址
 * @param[in] numsects 扇区数
 * @param[in,out] buffer 数据缓冲区，按扇区依次前进
 *
 * @return 0 表示成功；1 表示设备故障或命令组合无效；2、3 为 ide_polling()
 *         返回的错误状态
 */

static uint8_t ide_ata_access(struct ide_drive *drive, uint8_t direction, bool use_dma, uint64_t lba, uint32_t numsects, void *buffer)
{
    uint8_t             lba_mode;                /* 0: CHS, 1:LBA28, 2: LBA48 */
    uint8_t             dma = (use_dma) ? 1 : 0; /* 0: No DMA, 1: DMA */
    uint8_t             cmd;
    uint8_t             lba_io[6];
    struct ide_channel *channel  = drive->channel;
    uint32_t            slavebit = drive->drive;
    uint32_t            bus      = channel->base;
    /* Almost every ATA drive has a sector-size of 512-byte */
    uint32_t            words    = 256;
    unsigned short      cyl, i;
    unsigned char       head, sect, err;

    /* Select one from LBA28, LBA48 or CHS */
    if (lba >= 0x10000000) {
        /* giving a wrong LBA. LBA48: */
        lba_mode  = 2;
        lba_io[0] = (lba & 0x000000FF) >> 0;
        lba_io[1] = (lba & 0x0000FF00) >> 8;
        lba_io[2] = (lba & 0x00FF0000) >> 16;
        lba_io[3] = (lba & 0xFF000000) >> 24;
        /* LBA28 is integer, so 32-bits are enough to access 2TB. */
        lba_io[4] = 0;
        /* LBA28 is integer, so 32-bits are enough to access 2TB. */
        lba_io[5] = 0;
        /* Lower 4-bits of HDDEVSEL are not used here. */
        head      = 0;
    } else if (drive->capabilities & 0x200) { /* Drive supports LBA? */
        /* LBA28: */
        lba_mode  = 1;
        lba_io[0] = (lba & 0x00000FF) >> 0;
        lba_io[1] = (lba & 0x000FF00) >> 8;
        lba_io[2] = (lba & 0x0FF0000) >> 16;
        lba_io[3] = 0;
        lba_io[4] = 0;
        lba_io[5] = 0;
        head      = (lba & 0xF000000) >> 24;
    } else {
        /* CHS */
        lba_mode  = 0;
        sect      = (lba % 63) + 1;
        cyl       = (lba + 1 - sect) / (16 * 63);
        lba_io[0] = sect;
        lba_io[1] = (cyl >> 0) & 0xFF;
        lba_io[2] = (cyl >> 8) & 0xFF;
        lba_io[3] = 0;
        lba_io[4] = 0;
        lba_io[5] = 0;
        /* Head number is written to HDDEVSEL lower 4-bits. */
        head      = (lba + 1 - sect) % (16 * 63) / (63);
    }

    /* Wait if the drive is busy; */
    while (ide_read(channel, ATA_REG_STATUS) & ATA_SR_BSY) {
        /* Wait if busy. */
    }

    /* Select Drive from the controller; */
    if (lba_mode == 0) {
        ide_write(channel, ATA_REG_HDDEVSEL, 0xA0 | (slavebit << 4) | head);
    } else {
        ide_write(channel, ATA_REG_HDDEVSEL, 0xE0 | (slavebit << 4) | head);
    }

    /* Write Parameters; */
    if (lba_mode == 2) {
        ide_write(channel, ATA_REG_SECCOUNT1, 0);
        ide_write(channel, ATA_REG_LBA3, lba_io[3]);
        ide_write(channel, ATA_REG_LBA4, lba_io[4]);
        ide_write(channel, ATA_REG_LBA5, lba_io[5]);
    }

    ide_write(channel, ATA_REG_SECCOUNT0, numsects);
    ide_write(channel, ATA_REG_LBA0, lba_io[0]);
    ide_write(channel, ATA_REG_LBA1, lba_io[1]);
    ide_write(channel, ATA_REG_LBA2, lba_io[2]);

    if (lba_mode == 0 && dma == 0 && direction == 0) {
        cmd = ATA_CMD_READ_PIO;
    } else if (lba_mode == 1 && dma == 0 && direction == 0) {
        cmd = ATA_CMD_READ_PIO;
    } else if (lba_mode == 2 && dma == 0 && direction == 0) {
        cmd = ATA_CMD_READ_PIO_EXT;
    } else if (lba_mode == 0 && dma == 1 && direction == 0) {
        cmd = ATA_CMD_READ_DMA;
    } else if (lba_mode == 1 && dma == 1 && direction == 0) {
        cmd = ATA_CMD_READ_DMA;
    } else if (lba_mode == 2 && dma == 1 && direction == 0) {
        cmd = ATA_CMD_READ_DMA_EXT;
    } else if (lba_mode == 0 && dma == 0 && direction == 1) {
        cmd = ATA_CMD_WRITE_PIO;
    } else if (lba_mode == 1 && dma == 0 && direction == 1) {
        cmd = ATA_CMD_WRITE_PIO;
    } else if (lba_mode == 2 && dma == 0 && direction == 1) {
        cmd = ATA_CMD_WRITE_PIO_EXT;
    } else if (lba_mode == 0 && dma == 1 && direction == 1) {
        cmd = ATA_CMD_WRITE_DMA;
    } else if (lba_mode == 1 && dma == 1 && direction == 1) {
        cmd = ATA_CMD_WRITE_DMA;
    } else if (lba_mode == 2 && dma == 1 && direction == 1) {
        cmd = ATA_CMD_WRITE_DMA_EXT;
    } else {
        return 1; /* Device Fault */
    }

    ide_write(channel, ATA_REG_COMMAND, cmd);

    if (direction == 0) {
        /* PIO Read. */
        for (i = 0; i < numsects; i++) {
            if ((err = ide_polling(channel, 1))) {
                /* Polling, set error and exit if there is. */
                return err;
            }

            insw(bus, buffer, words);
            buffer += words * sizeof(uint16_t);
        }
    } else {
        /* PIO Write. */
        for (i = 0; i < numsects; i++) {
            ide_polling(channel, 0);
            outsw(bus, buffer, words);
            buffer += words * sizeof(uint16_t);
        }

        ide_write(channel, ATA_REG_COMMAND, (char[]){ATA_CMD_CACHE_FLUSH, ATA_CMD_CACHE_FLUSH, ATA_CMD_CACHE_FLUSH_EXT}[lba_mode]);
        ide_polling(channel, 0);
    }

    return 0;
}

/**
 * @brief 等待 IDE 通道中断
 *
 * @details 阻塞在该驱动器的 dev_intr 完成量上，由 ATA 中断处理函数触发；
 *          调用者必须处于可睡眠的线程上下文。
 *
 * @param[in] drive 目标 IDE 驱动器
 */

void ide_wait_irq(struct ide_drive *drive)
{
    vmm_completion_wait(&drive->dev_intr);
}

/**
 * @brief 以 PIO 方式读取一个 ATAPI（如光驱）扇区
 *
 * @details 只支持单扇区读取。先设置 int_en 并写控制寄存器放开中断，构造
 *          READ_12 包（含 32 位 LBA 与扇区数），选择设备并延时 400 纳秒，
 *          清零特性寄存器、写入 2048 字节的传输长度，下发 PACKET 命令并轮询；
 *          然后用 rep outsw 把 12 字节命令包送入数据端口，等待中断并轮询后以
 *          insw 读 1024 个字，最后再等一次中断并等待 BSY 与 DRQ 清零。
 *
 * @param[in] drive 目标 ATAPI 驱动器
 * @param[in] lba 起始逻辑块地址（ATAPI 扇区为 2048 字节）
 * @param[in] numsects 扇区数，必须为 1
 * @param[out] buffer 接收缓冲区
 *
 * @return VMM_OK 表示读取成功；numsects 大于 1 返回 VMM_ERR_OPNOTSUPP；轮询
 *         失败时返回 ide_polling() 的正数错误编码（1 到 3），供
 *         ide_print_error() 解释
 */

static int ide_atapi_read(struct ide_drive *drive, uint32_t lba, uint32_t numsects, void *buffer)
{
    struct ide_channel *channel  = drive->channel;
    uint32_t            slavebit = drive->drive;
    uint32_t            bus      = channel->base;
    /* ATAPI drives have a sector size of 2048 bytes. */
    uint32_t            words    = 1024;
    unsigned char       err;
    int                 i;
    uint8_t             atapi_packet[12] = {0};

    if (numsects > 1) {
        return VMM_ERR_OPNOTSUPP;
    }

    /* Enable IRQ */
    ide_write(channel, ATA_REG_CONTROL, channel->int_en = 0);

    /* Setup SCSI Packet */
    atapi_packet[0]  = ATAPI_CMD_READ_12;
    atapi_packet[1]  = 0x0;
    atapi_packet[2]  = (lba >> 24) & 0xFF;
    atapi_packet[3]  = (lba >> 16) & 0xFF;
    atapi_packet[4]  = (lba >> 8) & 0xFF;
    atapi_packet[5]  = (lba >> 0) & 0xFF;
    atapi_packet[6]  = 0x0;
    atapi_packet[7]  = 0x0;
    atapi_packet[8]  = 0x0;
    atapi_packet[9]  = numsects;
    atapi_packet[10] = 0x0;
    atapi_packet[11] = 0x0;

    /* Select the drive */
    ide_write(channel, ATA_REG_HDDEVSEL, slavebit << 4);

    /* Delay 400 nanoseconds for select to complete */
    for (i = 0; i < 4; i++) {
        /* Reading the Alternate Status port wastes 100ns. */
        ide_read(channel, ATA_REG_ALTSTATUS);
    }

    /* Inform the Controller that we use PIO mode */
    ide_write(channel, ATA_REG_FEATURES, 0);

    /* Tell the Controller the size of buffer */
    /* Lower Byte of Sector Size. */
    ide_write(channel, ATA_REG_LBA1, (words * 2) & 0xFF);
    /* Upper Byte of Sector Size. */
    ide_write(channel, ATA_REG_LBA2, (words * 2) >> 8);

    /* Send the Packet Command */
    ide_write(channel, ATA_REG_COMMAND, ATA_CMD_PACKET);

    /* Waiting for the driver to finish or return an error code */
    err = ide_polling(channel, 1);

    if (err) {
        return err;
    }

    /* Sending the packet data */
    asm("rep   outsw" : : "c"(6), "d"(bus), "S"(atapi_packet));

    /* Receiving Data */
    for (i = 0; i < numsects; i++) {
        ide_wait_irq(drive);  // Wait for an IRQ.
        err = ide_polling(channel, 1);

        if (err) {
            return err;  // Polling and return if error.
        }

        insw(bus, buffer, words);
        buffer += words * sizeof(uint16_t);
    }

    /* Waiting for an IRQ */
    ide_wait_irq(drive);

    /* Waiting for BSY & DRQ to clear */
    while (ide_read(channel, ATA_REG_STATUS) & (ATA_SR_BSY | ATA_SR_DRQ)) {
    }

    return VMM_OK;
}

/**
 * @brief 向 IDE 驱动器写扇区
 *
 * @details 先校验驱动器存在且主从号合法；ATA 设备还要校验写入范围不超过
 *          驱动器容量。校验通过后仅对 ATA 设备调用 ide_ata_access()，出错时
 *          打印错误并返回 0。ATAPI 设备不支持写，会以初始的“设备故障”错误
 *          走失败路径。
 *
 * @param[in] drive 目标 IDE 驱动器
 * @param[in] lba 起始逻辑块地址
 * @param[in] numsects 扇区数
 * @param[in] buffer 源数据缓冲区
 *
 * @return 成功返回实际写入的扇区数；参数非法、越界或底层出错返回 0
 */

uint32_t ide_write_sectors(struct ide_drive *drive, uint64_t lba, uint32_t numsects, const void *buffer)
{
    /* Check if the drive presents: */
    if (drive->drive > 3 || drive->present == 0) {
        return 0;
    }

    /* Check if inputs are valid: */
    else if (((lba + numsects) > drive->size) && (drive->type == IDE_ATA)) {
        return 0;
    }

    /* Read in PIO Mode through Polling & IRQs: */
    else {
        uint8_t err = 1; /* Device Fault */

        if (drive->type == IDE_ATA) {
            err = ide_ata_access(drive, ATA_WRITE, FALSE, lba, numsects, (void *)buffer);
        }

        if (err) {
            ide_print_error(drive, err);
            return 0;
        }

        return numsects;
    }

    return numsects;
}

VMM_ERR_XPORT_SYMBOL_GPL(ide_write_sectors);

/**
 * @brief 从 IDE 驱动器读扇区
 *
 * @details 先校验驱动器存在且主从号合法；ATA 设备还要校验读取范围不超过
 *          容量。ATA 设备一次调用 ide_ata_access() 完成；ATAPI 设备逐扇区调用
 *          ide_atapi_read()。最后统一把错误码交给 ide_print_error() 打印。
 *
 * @param[in] drive 目标 IDE 驱动器
 * @param[in] lba 起始逻辑块地址
 * @param[in] numsects 扇区数
 * @param[out] buffer 接收缓冲区
 *
 * @return 恒返回请求的扇区数 numsects，即使实际读取失败
 *
 * @note 失败时仍返回 numsects，调用方无法从返回值感知读错误；ATAPI 逐扇区
 *       循环中 buffer 未按扇区前进，多个扇区会反复覆盖同一缓冲区；属代码
 *       现状，本批仅登记不改。
 */

uint32_t ide_read_sectors(struct ide_drive *drive, uint64_t lba, uint32_t numsects, void *buffer)
{
    int i;

    /* Check if the drive presents: */
    if (drive->drive > 3 || drive->present == 0) {
        return 0;
    }

    /* Check if inputs are valid: */
    else if (((lba + numsects) > drive->size) && (drive->type == IDE_ATA)) {
        return 0;
    }

    /* Read in PIO Mode through Polling & IRQs: */
    else {
        uint8_t err = 1; /* Device Fault */

        if (drive->type == IDE_ATA) {
            err = ide_ata_access(drive, ATA_READ, FALSE, lba, numsects, buffer);
        } else if (drive->type == IDE_ATAPI) {
            for (i = 0; i < numsects; i++) {
                err = ide_atapi_read(drive, lba + i, 1, buffer);
            }
        }

        ide_print_error(drive, err);
    }

    return numsects;
}

VMM_ERR_XPORT_SYMBOL_GPL(ide_read_sectors);

/**
 * @brief 探测并初始化 IDE 主机控制器上的所有设备
 *
 * @details 先为两个通道设置编号与中断使能标志，并由 bar0 到 bar3 计算通道的
 *          命令块与控块端口（对应 BAR 为 0 时回退到传统端口 0x1F0/0x3F6 与
 *          0x170/0x376），由 bar4 计算总线主控端口；随后关闭两个通道的中断。
 *          然后对两个通道的主、从位置逐个执行：选择设备、下发 IDENTIFY、
 *          轮询状态直到就绪或出错；出错时按 0x14EB/0x6996 签名判定 ATAPI 并
 *          改发 IDENTIFY PACKET；读取 256 字的识别数据，填写设备存在标志、
 *          类型、所属通道、主从号、签名、能力、命令集、读写回调，按命令集
 *          第 26 位选择 48 位或 28 位容量字段，ATAPI 固定按 2048 字节块与
 *          650MB 容量处理，最后按字交换得到型号字符串。
 *
 * @param[in,out] controller 已填好 bar0 到 bar4 的主机控制器，探测结果写入其
 *                ide_channels 与 ide_drives
 *
 * @return 恒为 VMM_OK
 *
 * @note 变量 type 只在函数入口初始化为 IDE_ATA，探测循环内除识别出 ATAPI 外
 *       不再重置，同一控制器上先出现 ATAPI 设备后，其后识别成功的 ATA 设备
 *       也会被标记为 ATAPI 并按 650MB 处理，属代码现状，本批仅登记不改。
 */

int ide_initialize(struct ide_host_controller *controller)
{
    int              i, j, k, count = 0;
    uint8_t          err, type = IDE_ATA;
    volatile uint8_t status;
    uint8_t          ide_buf[512];

    controller->ide_channels[ATA_PRIMARY].id       = ATA_PRIMARY;
    controller->ide_channels[ATA_PRIMARY].int_en   = 1;
    controller->ide_channels[ATA_SECONDARY].id     = ATA_SECONDARY;
    controller->ide_channels[ATA_SECONDARY].int_en = 1;

    /* Detect I/O Ports which interface IDE Controller: */
    controller->ide_channels[ATA_PRIMARY].base     = (controller->bar0 & 0xFFFFFFFC) + 0x1F0 * (!controller->bar0);
    controller->ide_channels[ATA_PRIMARY].ctrl     = (controller->bar1 & 0xFFFFFFFC) + 0x3F6 * (!controller->bar1);
    controller->ide_channels[ATA_SECONDARY].base   = (controller->bar2 & 0xFFFFFFFC) + 0x170 * (!controller->bar2);
    controller->ide_channels[ATA_SECONDARY].ctrl   = (controller->bar3 & 0xFFFFFFFC) + 0x376 * (!controller->bar3);
    controller->ide_channels[ATA_PRIMARY].bmide    = (controller->bar4 & 0xFFFFFFFC) + 0;  // Bus Master IDE
    controller->ide_channels[ATA_SECONDARY].bmide  = (controller->bar4 & 0xFFFFFFFC) + 8;  // Bus Master IDE

    /* Disable IRQs: */
    ide_write(&controller->ide_channels[ATA_PRIMARY], ATA_REG_CONTROL, 2);
    ide_write(&controller->ide_channels[ATA_SECONDARY], ATA_REG_CONTROL, 2);

    /* Detect ATA-ATAPI Devices: */
    for (i = 0; i < MAX_IDE_CHANNELS; i++) {
        for (j = 0; j < MAX_IDE_DRIVES_PER_CHAN; j++) {
            /* Assuming that no drive here. */
            controller->ide_drives[count].present = 0;

            /* Select Drive: */
            ide_write(&controller->ide_channels[i], ATA_REG_HDDEVSEL, 0xA0 | (j << 4));

            /* Wait 1ms for drive select to work. */
            vmm_mdelay(1);

            /* Send ATA Identify Command: */
            ide_write(&controller->ide_channels[i], ATA_REG_COMMAND, ATA_CMD_IDENTIFY);

            /* This function should be implemented in your OS.
             * which waits for 1 ms.
             */
            vmm_mdelay(1);

            /* Polling: */
            if (ide_read(&controller->ide_channels[i], ATA_REG_STATUS) == 0) {
                /* If Status = 0, No Device. */
                continue;
            }

            while (1) {
                err    = 0;
                status = ide_read(&controller->ide_channels[i], ATA_REG_STATUS);

                if ((status & ATA_SR_ERR)) {
                    err = 1;
                    break;
                } /* If Err, Device is not ATA. */

                if (!(status & ATA_SR_BSY) && (status & ATA_SR_DRQ)) {
                    break;
                }
            }

            /* Probe for ATAPI device */
            if (err != 0) {
                uint8_t cl = ide_read(&controller->ide_channels[i], ATA_REG_LBA1);
                uint8_t ch = ide_read(&controller->ide_channels[i], ATA_REG_LBA2);

                if (cl == 0x14 && ch == 0xeb) {
                    type = IDE_ATAPI;
                } else if (cl == 0x69 && ch == 0x96) {
                    type = IDE_ATAPI;
                } else {
                    /* Unknown type */
                    continue;
                }

                ide_write(&controller->ide_channels[i], ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);

                vmm_mdelay(1);
            }

            /* Read Identification Space of the Device: */
            ide_read_buffer(&controller->ide_channels[i], ATA_REG_DATA, (void *)ide_buf, 128);

            /* Read Device Parameters: */
            controller->ide_drives[count].present            = 1;
            controller->ide_drives[count].type               = type;
            controller->ide_drives[count].channel            = &controller->ide_channels[i];
            controller->ide_drives[count].drive              = j;
            controller->ide_drives[count].signature          = *((unsigned short *)(ide_buf + ATA_IDENT_DEVICETYPE));
            controller->ide_drives[count].capabilities       = *((unsigned short *)(ide_buf + ATA_IDENT_CAPABILITIES));
            controller->ide_drives[count].cmd_set            = *((uint32_t *)(ide_buf + ATA_IDENT_COMMANDSETS));
            controller->ide_drives[count].io_ops.block_read  = ide_read_sectors;
            controller->ide_drives[count].io_ops.block_write = ide_write_sectors;

            /* Get Size: */
            if (controller->ide_drives[count].cmd_set & (1 << 26)) {
                /* Device uses 48-Bit Addressing: */
                controller->ide_drives[count].size          = *((uint32_t *)(ide_buf + ATA_IDENT_MAX_LBA_EXT));
                controller->ide_drives[count].lba48_enabled = 1;
            } else {
                /* Device uses CHS or 28-bit Addressing: */
                controller->ide_drives[count].size          = *((uint32_t *)(ide_buf + ATA_IDENT_MAX_LBA));
                controller->ide_drives[count].lba48_enabled = 0;
            }

            controller->ide_drives[count].block_size = 512;

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (type == IDE_ATAPI) {
                /* CDROM have block size of 2048 */
                controller->ide_drives[count].block_size = 2048;
                /* Force 650MB */
                controller->ide_drives[count].size       = 1331200;
            }

            /* String indicates model of device
             * (like Western Digital HDD and SONY DVD-RW...)
             */
            for (k = 0; k < 40; k += 2) {
                controller->ide_drives[count].model[k]     = ide_buf[ATA_IDENT_MODEL + k + 1];
                controller->ide_drives[count].model[k + 1] = ide_buf[ATA_IDENT_MODEL + k];
            }

            /* Terminate String. */
            controller->ide_drives[count].model[40] = 0;

            count++;
        }
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL_GPL(ide_initialize);
