/* $Id: smartmedia.c 108305 2008-05-29 23:56:26Z persson $ */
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

/* The following functions were written for the K9D1G08V0M/A-SSB0 and
   K9S1208V0M/A-SSB0 SmartMedia cards.  They have not been tested on
   any other SmartMedia cards, but should be easily adaptable to other
   SmartMedia cards. */

#include "nand.h"

char __ghsautoimport_nand_smartmedia;

static void smartmedia_create_address(const NandPart* part, uint32_t block,
        uint32_t page, uint32_t column, uint8_t* a)
{
    uint32_t row = block*part->chip.pages_per_block + page;

    Assert(block < part->blocks);
    Assert(page < part->chip.pages_per_block);
    Assert(column <= 0xff);

    a[0] = column;
    a[1] = row & 0xff;
    a[2] = (row >> 8) & 0xff;
    a[3] = (row >> 16) & (part->blocks == 8192?0x3:0x1);
}

/* Note that this card does not support random reads and writes, so
   no use is made of the first_read and last_read parameters */
static void smartmedia_read_page(const NandPart* part, uint32_t block,
        uint32_t page, uint32_t start_byte, uint32_t len, uint8_t* data,
        Boolean first_read, Boolean last_read)
{
    uint8_t a[4];
#ifdef CHECKED_BUILD
    uint32_t page_size = nand_get_page_size(part, block) +
        nand_get_spare_size(part, block);

    Assert(start_byte < page_size);
    Assert(start_byte+len <= page_size);
    Assert(page_size == 528);
#endif

    /* Enable the chip */
    nand_set_chip_enable(part, true);

    /* Get the address to send to the chip (only pass the lower 8 bits of the
       column; the rest gets passed in the command byte) */
    smartmedia_create_address(part, block, page, start_byte&0xff, a);

    /* Wait for the chip to become ready */
    while(nand_is_busy(part));

    /* Write command byte:
           00h - Read, starting in the first 256 columns of the page
           01h - Read, starting in the last 256 columns of the page
           50h - Read, starting in the spare area of the page */
    if(start_byte < 256)
        nand_write_cmd(part, 0x00);
    else if(start_byte < 512)
        nand_write_cmd(part, 0x01);
    else
        nand_write_cmd(part, 0x50);

    /* Write the address */
    nand_write_addr(part, a, 4);

    /* Wait until device is ready */
    while(nand_is_busy(part));

    /* Read the data */
    nand_read_data(part, data, len);

    /* Disable the chip */
    nand_set_chip_enable(part, false);
}

/* Note that this card does not support random reads and writes, so
   no use is made of the first_write and last_write parameters */
static Error smartmedia_write_page(NandPart* part, uint32_t block,
        uint32_t page, uint32_t start_byte, uint32_t len, const uint8_t* data,
        Boolean first_write, Boolean last_write)
{
    uint8_t a[4], status;
#ifdef CHECKED_BUILD
    uint32_t page_size = nand_get_page_size(part, block) +
        nand_get_spare_size(part, block);

    Assert(start_byte < page_size);
    Assert(start_byte+len <= page_size);
    Assert(page_size == 528);
#endif

    /* Enable the chip */
    nand_set_chip_enable(part, true);

    /* Get the address to send to the chip (only pass the lower 8 bits of the
       column; the rest gets passed in the command byte) */
    smartmedia_create_address(part, block, page, start_byte&0xff, a);

    /* Wait for the chip to become ready */
    while(nand_is_busy(part));

    /* Start with a read command to select the correct portion of the page:
           00h - Start in the first 256 columns of the page
           01h - Start in the last 256 columns of the page
           50h - Start in the spare area of the page */
    if(start_byte < 256)
        nand_write_cmd(part, 0x00);
    else if(start_byte < 512)
        nand_write_cmd(part, 0x01);
    else
        nand_write_cmd(part, 0x50);

    /* Send the page program command */
    nand_write_cmd(part, 0x80);

    /* Write the address */
    nand_write_addr(part, a, 4);

    /* Write the data */
    nand_write_data(part, data, len);

    /* Send command to start the actual programming operation: */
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

static Error smartmedia_erase_block(NandPart* part, uint32_t block)
{
    uint8_t a[4], status;

    /* Enable the chip */
    nand_set_chip_enable(part, true);

    /* Get the address to send to the chip */
    smartmedia_create_address(part, block, 0, 0, a);

    /* Wait for the chip to become ready */
    while(nand_is_busy(part));

    /* Send the block erase command */
    nand_write_cmd(part, 0x60);

    /* Write the address */
    nand_write_addr(part, a+1, 3);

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

static Boolean smartmedia_bad_block(const NandPart* part, uint32_t block)
{
    uint8_t byte517;

    /* Read column address 517 to see if this block is bad. */
    nand_read_page(part, block, 0, 517, 1, &byte517, true, true);

    /* If the byte is erased, then the block is good, otherwise it is bad. */
    if(byte517==0xff)
        return false;
    else
        return true;
}

static uint32_t smartmedia_page_size(const NandPart* part, uint32_t block)
{
    return part->chip.bytes_per_page;
}

static uint32_t smartmedia_spare_size(const NandPart* part, uint32_t block)
{
    return part->chip.spare_bytes;
}

static uint32_t smartmedia_block_size(const NandPart* part, uint32_t block)
{
    return part->chip.pages_per_block;
}

static uint32_t smartmedia_max_bad_blocks(const NandPart* part)
{
    if(part->manufacturer_id == 0xec)
    {
        switch(part->device_id)
        {
            case 0x76:
                return 70;
            case 0x79:
                return 140;
        }
    }
    return ~(uint32_t)0;
}


static Boolean smartmedia_is_match(NandChipInterface* chip,
                                   uint8_t manufacturer, uint8_t device)
{
    if(manufacturer == 0xec)
    {
        if(device == 0x76 || device == 0x79)
            return true;
    }
    return false;
}

static Error smartmedia_initialize(NandPart* part)
{
    if(part->manufacturer_id == 0xec)
    {
        if(part->device_id == 0x76 || part->device_id == 0x79)
        {
            /* K9S1208V0x */
            /* K9D1G08V0x */
            part->chip.bytes_per_page = 512;
            part->chip.spare_bytes = 16;
            part->chip.pages_per_block = 32;
            part->blocks = (part->device_id == 0x76)?4096:8192;
            return Success;
        }
    }
    return Failure;
}
            
NandChipInterface __ghsentry_nand_chip_smartmedia = {
    smartmedia_read_page,  smartmedia_write_page, smartmedia_erase_block,
    smartmedia_bad_block,  smartmedia_block_size, smartmedia_page_size,
    smartmedia_spare_size, smartmedia_max_bad_blocks,
    smartmedia_is_match,   smartmedia_initialize,
};
