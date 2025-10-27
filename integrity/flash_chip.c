/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <INTEGRITY.h>

#include "flash_device.h"
#include "flash_chip.h"
#include "wlfs-port.h"
#include "nand.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>
#include <errno.h>

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

typedef enum FlashTypeEnum
{
    TYPE_NAND,
    TYPE_NOR
} FlashType;

typedef struct NandInfoStruct
{
    NandPart nand;
    Block part_first;    /* The first block used on this part */
    Block part_last;     /* The last block used on this part */
    Block overall_first; /* The overall block number that refers
                            to the first block on this part */
} NandInfo;

struct FlashDeviceStruct
{
    NandInfo *nand_info;
    Block num_blocks;
    Value num_parts;
    FlashType type;
};

/* Retrieves the nand info that corresponds to a particular block */
static NandInfo *wlfs2_flash_lookup_nand_info(const FlashDevice *flash, Block block, Block *new_block)
{
    Value i;

    if (block > flash->num_blocks)
    {
        WlfsAssert(0);

        return NULL;
    }

    for (i = flash->num_parts - 1; i > 0; i--)
    {
        if (block >= flash->nand_info[i].overall_first)
            break;
    }

    *new_block = block - flash->nand_info[i].overall_first + flash->nand_info[i].part_first;
    WlfsAssert(*new_block <= flash->nand_info[i].part_last);
    WlfsAssert(*new_block >= flash->nand_info[i].part_first);
    WlfsAssert(block >= flash->nand_info[i].overall_first);
    WlfsAssert(i == flash->num_parts - 1 || block < flash->nand_info[i + 1].overall_first);

    return &flash->nand_info[i];
}


void wlfs2_flash_close(FlashDevice *flash)
{
    WlfsAssert(flash);

    if (flash)
    {
        free(flash->nand_info);
        free(flash);
    }
}

int wlfs2_flash_eraseblock(FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        if (nand_erase_block(&ni->nand, block) == Success)
            return 0;
        else
            return -1;
    }
    else
    {
        WlfsAssert(0);

        return -1;
    }
}

int wlfs2_flash_writevec_paged(FlashDevice *flash, Block orig_block, FlashPage page, FlashIOVector *vec, int count)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        Error err;
        int i;
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        for (i = 0; i < count; i++)
        {
            err = nand_write_page(&ni->nand, block, page, vec[i].offset, vec[i].len, vec[i].buf, i == 0, i == count - 1);

            if (err != Success)
                return -1;
        }

        return 0;
    }
    else
    {
        WlfsAssert(0);

        return -1;
    }
}

void wlfs2_flash_readvec_paged(FlashDevice *flash, Block orig_block, FlashPage page, FlashIOVector *vec, int count)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        int i;
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        for (i = 0; i < count; i++)
            nand_read_page(&ni->nand, block, page, vec[i].offset, vec[i].len, vec[i].buf, i == 0, i == count - 1);
    }
    else
        WlfsAssert(0);
}

int wlfs2_flash_write_nonpaged(FlashDevice *flash, const void *src, size_t len, Block orig_block, FlashOffset offset)
{
    WlfsAssert(0);

    return 0;
}

void wlfs2_flash_read_nonpaged(FlashDevice *flash, void *dst, size_t len, Block orig_block, FlashOffset offset)
{
    WlfsAssert(0);
}

Block wlfs2_flash_num_blocks(const FlashDevice *flash)
{
    if (flash->type == TYPE_NAND)
        return flash->num_blocks;
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

FlashOffset wlfs2_flash_block_size(const FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        return ((FlashOffset) nand_get_page_size(&ni->nand, block) + nand_get_spare_size(&ni->nand, block)) * nand_get_block_size(&ni->nand, block);
    }
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

/* Convenience adapters -- all for non-paged only */

uint8_t wlfs2_flash_read8(FlashDevice *flash, Block block, FlashOffset offset)
{
    uint8_t ret;

    wlfs2_flash_read_nonpaged(flash, &ret, sizeof(ret), block, offset);

    return ret;
}

uint16_t wlfs2_flash_read16(FlashDevice *flash, Block block, FlashOffset offset)
{
    uint16_t ret;

    wlfs2_flash_read_nonpaged(flash, &ret, sizeof(ret), block, offset);

    return ret;
}

uint32_t wlfs2_flash_read32(FlashDevice *flash, Block block, FlashOffset offset)
{
    uint32_t ret;

    wlfs2_flash_read_nonpaged(flash, &ret, sizeof(ret), block, offset);

    return ret;
}

void wlfs2_flash_write8(FlashDevice *flash, Block block, FlashOffset offset, uint8_t value)
{
    wlfs2_flash_write_nonpaged(flash, &value, sizeof(value), block, offset);
}

void wlfs2_flash_write16(FlashDevice *flash, Block block, FlashOffset offset, uint16_t value)
{
    wlfs2_flash_write_nonpaged(flash, &value, sizeof(value), block, offset);
}

void wlfs2_flash_write32(FlashDevice *flash, Block block, FlashOffset offset, uint32_t value)
{
    wlfs2_flash_write_nonpaged(flash, &value, sizeof(value), block, offset);
}

int wlfs2_flash_block_locked(const FlashDevice *flash, Block orig_block)
{
    if (flash->type == TYPE_NAND)
        return 0;
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

void wlfs2_flash_unlock_block(const FlashDevice *flash, Block orig_block)
{
    if (flash->type == TYPE_NAND)
    {
    }
    else
        WlfsAssert(0);
}

int wlfs2_flash_is_paged(const FlashDevice *flash)
{
    if (flash->type == TYPE_NAND)
        return 1;
    else if (flash->type == TYPE_NOR)
        return 0;
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

FlashOffset wlfs2_flash_page_size(const FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        return nand_get_page_size(&ni->nand, block);
    }
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

FlashOffset wlfs2_flash_spare_size(const FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        return nand_get_spare_size(&ni->nand, block);
    }
    else
    {
        WlfsAssert(0);

        return 0;
    }
}


FlashPage wlfs2_flash_page_count(const FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        return nand_get_block_size(&ni->nand, block);
    }
    else
    {
        WlfsAssert(0);

        return 0;
    }
}

Block wlfs2_flash_max_bad_blocks(const FlashDevice *flash)
{
    Block total = 0;
    Value i, j;

    for (i = 0; i < flash->num_parts; i++)
    {
        for (j = 0; j < i; j++)
        {
            /* Check to see if these two devices are the same.  (They should be the same if and only if their device_name members point to the same string in memory.) */
            if (flash->nand_info[i].nand.physical.device_name == flash->nand_info[j].nand.physical.device_name)
                break;
        }

        if (j == i)
        {
            /* If this is the first time we have encountered this device,
               then add this to the number of bad blocks */
            Block temp = nand_get_max_bad_blocks(&flash->nand_info[i].nand);

            /* If the value for any part is unknown, then the total is
               unknown */
            if (temp == ~(Block) 0)
                return ~(Block) 0;

            total += temp;
        }
    }

    return total;
}


extern int wlfs2_flash_block_is_bad(const FlashDevice *flash, Block orig_block)
{
    Block block;

    if (flash->type == TYPE_NAND)
    {
        NandInfo *ni = wlfs2_flash_lookup_nand_info(flash, orig_block, &block);

        return nand_block_is_bad(&ni->nand, block);
    }
    else
    {
        WlfsAssert(0);

        return 0;
    }
}


/* Returns the number of instances for a given user that are present in
   the flash ranges */
Value wlfs2_flash_count_user_instances(Value user)
{
    const FlashDeviceRange *fdr;
    Address num_ranges, i;
    Value max_instance = 0;
    Boolean found      = false;

    /* First get the flash device ranges */
    if (User_GetFlashDeviceRanges)
        fdr = User_GetFlashDeviceRanges(&num_ranges);
    else if (BSP_GetFlashDeviceRanges)
        fdr = BSP_GetFlashDeviceRanges(&num_ranges);
    else
        return 0;

    /* Search through the ranges for a match */
    for (i = 0; i < num_ranges; i++)
    {
        if (fdr[i].User == user)
        {
            if (!found)
            {
                max_instance = fdr[i].UserInstance;
                found        = true;
            }
            else if (max_instance < fdr[i].UserInstance)
                max_instance = fdr[i].UserInstance;
        }
    }

    if (!found)
        return 0;
    else
        return max_instance + 1;
}


/* Checks to see if there is an flash device range entry with a given
   instance number.  (When NOR support is added, this should return true for instance 0 if the appropriate linker sections are present.) */
Boolean wlfs2_flash_instance_exists(Value instance)
{
    const FlashDeviceRange *fdr;
    Address num_ranges, i;

    /* First get the flash device ranges */
    if (User_GetFlashDeviceRanges)
        fdr = User_GetFlashDeviceRanges(&num_ranges);
    else if (BSP_GetFlashDeviceRanges)
        fdr = BSP_GetFlashDeviceRanges(&num_ranges);
    else
        return false;

    /* Search through the ranges for a match */
    for (i = 0; i < num_ranges; i++)
    {
        if (fdr[i].User == FlashUser_WLFS2 && fdr[i].UserInstance == instance)
            return true;
    }

    return false;
}


/* Opens a FlashDevice for WLFS2.  If one of the GetFlashDeviceRanges functions
   is available, it looks for the flash range(s) with the appropriate instance
   number. */
FlashDevice *wlfs2_flash_open(Value instance)
{
    Error err;
    FlashDevice *ret;
    const FlashDeviceRange *fdr;
    Address num_ranges, num_ranges_used, i;
    Boolean is_nand;

    /* First get the flash device ranges */
    if (User_GetFlashDeviceRanges)
        fdr = User_GetFlashDeviceRanges(&num_ranges);
    else if (BSP_GetFlashDeviceRanges)
        fdr = BSP_GetFlashDeviceRanges(&num_ranges);
    else
        return NULL;

    /* Count how many ranges are for WLFS2 and have this instance number */
    num_ranges_used = 0;

    for (i = 0; i < num_ranges; i++)
    {
        if (fdr[i].User == FlashUser_WLFS2 && fdr[i].UserInstance == instance)
        {
            num_ranges_used++;

            if (num_ranges_used == 1)
            {
                /* If this is the first range we've found, record whether this
                   is a nand range or not */
                if (fdr[i].NandDeviceName != NULL)
                    is_nand = true;
                else
                    is_nand = false;
            }
            else
            {
                /* If this is not the first range, check that the type matches
                   the earlier ranges */
                if ((fdr[i].NandDeviceName == NULL && is_nand) || (fdr[i].NandDeviceName != NULL && !is_nand))
                {
                    console_printf("WLFS2: Error: Flash ranges for instance %d"
                                   " are not all the same type\n",
                                   instance);

                    return NULL;
                }
            }
        }
    }

    /* If there were no appropriate ranges, fail */
    if (num_ranges_used == 0)
        return NULL;

    /* allocate space for the flash device */
    ret = (FlashDevice *) calloc(1, sizeof(*ret));

    if (!ret)
        return ret;

    ret->num_parts = num_ranges_used;

    if (is_nand)
    {
        ret->type = TYPE_NAND;

        /* allocate space for the nand information */
        ret->nand_info = (NandInfo *) calloc(num_ranges_used, sizeof(NandInfo));

        if (!ret->nand_info)
        {
            free(ret);

            return NULL;
        }

        ret->num_blocks = 0;

        /* Now initialize all the nand devices */
        num_ranges_used = 0;

        for (i = 0; i < num_ranges; i++)
        {
            if (fdr[i].User == FlashUser_WLFS2 && fdr[i].UserInstance == instance)
            {
                NandInfo *ni = &ret->nand_info[num_ranges_used];
                NandBoardInterface *board;

                /* Initialize the nand part */
                board = nand_get_board_interface_by_name(fdr[i].NandDeviceName);

                if (!board)
                {
                    console_printf("WLFS2: Error: Could not find NAND device "
                                   "named '%s'\n",
                                   fdr[i].NandDeviceName);
                    free(ret->nand_info);
                    free(ret);

                    return NULL;
                }

                err = nand_initialize(&ni->nand, board);

                if (err != Success)
                {
                    console_printf("WLFS2: Error: Chip manufacturer or device "
                                   "ID unknown (device %s)\n",
                                   fdr[i].NandDeviceName);
                    free(ret->nand_info);
                    free(ret);

                    return NULL;
                }

                /* Set up the nand information for this part */
                ni->part_first = fdr[i].FirstSector;

                if (~fdr[i].LastSector == 0)
                    ni->part_last = nand_get_num_blocks(&ni->nand) - 1;
                else
                    ni->part_last = fdr[i].LastSector;

                ni->overall_first = ret->num_blocks;

                /* Check the first and last blocks to make sure they are
                   legal for this part */
                if (ni->part_last >= nand_get_num_blocks(&ni->nand))
                {
                    console_printf("WLFS2: Error: Flash range %d has illegal "
                                   "LastSector value\n",
                                   i);
                    free(ret->nand_info);
                    free(ret);

                    return NULL;
                }

                if (ni->part_first >= nand_get_num_blocks(&ni->nand))
                {
                    console_printf("WLFS2: Error: Flash range %d has illegal "
                                   "FirstSector value\n",
                                   i);
                    free(ret->nand_info);
                    free(ret);

                    return NULL;
                }

                if (ni->part_last < ni->part_first)
                {
                    console_printf("WLFS2: Error: In flash range %d, the "
                                   "LastSector value is smaller than the\n"
                                   "              FirstSector value\n",
                                   i);
                    free(ret->nand_info);
                    free(ret);

                    return NULL;
                }

                /* Update the number of blocks in the part */
                ret->num_blocks += ni->part_last - ni->part_first + 1;

                num_ranges_used++;
            }
        }
    }
    else
    {
        ret->type = TYPE_NOR;

        WlfsAssert(0);

        return NULL;
    }

    return ret;
}


