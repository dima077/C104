/* $Id: k9f1g.c 108305 2008-05-29 23:56:26Z persson $ */
/*
 *                          Copyright 2004-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

/* Chip interface functions for the K9F1G08xOM family of nand flash chips */

#include "nand.h"

char __ghsautoimport_nand_k9f1gxxx0m;

static void K9F1G08x0M_create_address(const NandPart* part, uint32_t block,
        uint32_t page, uint32_t column, uint8_t* a)
{
    uint32_t row = block*part->chip.pages_per_block + page;

    Assert(block < part->blocks);
    Assert(page < part->chip.pages_per_block);
    Assert(column <= 0xfff);


    a[0] = column & 0xff;
    a[1] = (column >> 8) & 0xf;
    a[2] = row & 0xff;
    a[3] = (row >> 8) & 0xff;
}

static void K9F1G08x0M_read_page(const NandPart* part, uint32_t block,
        uint32_t page, uint32_t start_byte, uint32_t len, uint8_t* data,
        Boolean first_read, Boolean last_read)
{
    uint8_t a[4];
#ifdef CHECKED_BUILD
    uint32_t page_size = nand_get_page_size(part, block) +
        nand_get_spare_size(part, block);

    Assert(start_byte < page_size);
    Assert(start_byte+len <= page_size);
    Assert(page_size == 2048+64);
#endif

    /* Get the address to send to the chip */
    K9F1G08x0M_create_address(part, block, page, start_byte, a);

    if(first_read)
    {
        /* On the first read, enable the chip and write the whole address */

        /* Enable the chip */
        nand_set_chip_enable(part, true);

        /* Wait for the chip to become ready */
        while(nand_is_busy(part));

        /* Write command byte for read: */
        nand_write_cmd(part, 0x00);

        /* Write the address */
        nand_write_addr(part, a, 4);

        /* Write second command to start read: */
        nand_write_cmd(part, 0x30);
    }
    else
    {
        /* On subsequent reads, output only the column address: */

        nand_write_cmd(part, 0x05);
        nand_write_addr(part, a, 2);
        nand_write_cmd(part, 0xe0);
    }

    /* Wait until device is ready */
    while(nand_is_busy(part));

    /* Read the data */
    nand_read_data(part, data, len);

    if(last_read)
    {
        /* Disable the chip after the last read */
        nand_set_chip_enable(part, false);
    }
}


static Error K9F1G08x0M_write_page(NandPart* part, uint32_t block,
        uint32_t page, uint32_t start_byte, uint32_t len, const uint8_t* data,
        Boolean first_write, Boolean last_write)
{
    uint8_t a[4], status;
#ifdef CHECKED_BUILD
    uint32_t page_size = nand_get_page_size(part, block) +
        nand_get_spare_size(part, block);

    Assert(start_byte < page_size);
    Assert(start_byte+len <= page_size);
    Assert(page_size == 2048+64);
#endif

    /* Get the address to send to the chip */
    K9F1G08x0M_create_address(part, block, page, start_byte, a);

    if(first_write)
    {
        /* On the first read, enable the chip and write the whole address */

        /* Enable the chip */
        nand_set_chip_enable(part, true);

        /* Wait for the chip to become ready */
        while(nand_is_busy(part));

        /* Send the page program command */
        nand_write_cmd(part, 0x80);

        /* Write the address */
        nand_write_addr(part, a, 4);
    }
    else
    {
        /* On subsequent writes, only send the column address */

        nand_write_cmd(part, 0x85);
        nand_write_addr(part, a, 2);
    }

    /* Write the data */
    nand_write_data(part, data, len);

    if(last_write)
    {
        /* If this is the last write, send the command to start the actual
           programming */
        nand_write_cmd(part, 0x10);

        /* Wait until device is done */
        while(nand_is_busy(part));

        /* Read status register */
        nand_write_cmd(part, 0x70);
        nand_read_data(part, &status, 1);

        /* Disable the chip */
        nand_set_chip_enable(part, false);

        /* And set the return value based on whether the write succeeded */
        if(status & 0x01)
            return Failure;
        else
            return Success;
    }
    else
    {
        return Success;
    }
}


static Error K9F1G08x0M_erase_block(NandPart* part, uint32_t block)
{
    uint8_t a[4], status;

    /* Enable the chip */
    nand_set_chip_enable(part, true);

    /* Get the address to send to the chip */
    K9F1G08x0M_create_address(part, block, 0, 0, a);

    /* Wait for the chip to become ready */
    while(nand_is_busy(part));

    /* Send the block erase command */
    nand_write_cmd(part, 0x60);

    /* Write the address */
    nand_write_addr(part, a+2, 2);

    /* Send the command to start the actual erase operation */
    nand_write_cmd(part, 0xd0);

    /* Wait until device is done */
    while(nand_is_busy(part));

    /* Read status register */
    nand_write_cmd(part, 0x70);
    nand_read_data(part, &status, 1);

    /* Disable the chip */
    nand_set_chip_enable(part, false);

    /* And set the return value based on whether the erase succeeded */
    if(status & 0x01)
        return Failure;
    else
        return Success;
}


static Boolean K9F1G08x0M_bad_block(const NandPart* part, uint32_t block)
{
    uint8_t byte2048;

    /* Read column address 2048 of the first two pages in the block to see
       if the block is bad */
    nand_read_page(part, block, 0, 2048, 1, &byte2048, true, true);

    /* If the byte is not erased, then the block is bad */
    if(byte2048!=0xff)
        return true;

    nand_read_page(part, block, 1, 2048, 1, &byte2048, true, true);

    /* If the byte is not erased, then the page is bad */
    if(byte2048!=0xff)
        return true;

    return false;
}


static uint32_t K9F1G08x0M_page_size(const NandPart* part, uint32_t block)
{
    return part->chip.bytes_per_page;
}


static uint32_t K9F1G08x0M_spare_size(const NandPart* part, uint32_t block)
{
    return part->chip.spare_bytes;
}


static uint32_t K9F1G08x0M_block_size(const NandPart* part, uint32_t block)
{
    return part->chip.pages_per_block;
}


static uint32_t K9F1G08x0M_max_bad_blocks(const NandPart* part)
{
    return 20;
}


static Boolean K9F1G08x0M_is_match(NandChipInterface* chip,
                                   uint8_t manufacturer, uint8_t device)
{
    if(manufacturer == 0xec)
    {
        if(device == 0xf1)
            return true;
    }
    return false;
}

static Error K9F1G08x0M_initialize(NandPart* part)
{
    part->chip.user_data = 0;

    if(part->manufacturer_id == 0xec)
    {
        if(part->device_id == 0xf1)
        {
            /* K9F1G08U0M */
            part->chip.bytes_per_page = 2048;
            part->chip.spare_bytes = 64;
            part->chip.pages_per_block = 64;
            part->blocks = 1024;
            return Success;
        }
    }
    return Failure;
}
            
NandChipInterface __ghsentry_nand_chip_K9F1G08x0M = {
    K9F1G08x0M_read_page,  K9F1G08x0M_write_page, K9F1G08x0M_erase_block,
    K9F1G08x0M_bad_block,  K9F1G08x0M_block_size, K9F1G08x0M_page_size,
    K9F1G08x0M_spare_size, K9F1G08x0M_max_bad_blocks,
    K9F1G08x0M_is_match,   K9F1G08x0M_initialize,
};
