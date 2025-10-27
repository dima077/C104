/* $Id: nand.h 108305 2008-05-29 23:56:26Z persson $ */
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

#ifndef I__NAND_H
#define I__NAND_H

#include <INTEGRITY.h>
#include "bsp.h"

typedef struct NandPartStruct NandPart;
typedef struct NandChipInterfaceStruct NandChipInterface;
typedef struct NandBoardInterfaceStruct NandBoardInterface;

/***************************************************************************/
/* Functions specific to a NAND flash chip *********************************/
/***************************************************************************/

/* Read len bytes, starting with byte start_byte, from the specified page
   in the specified block. */
typedef void     (*NandReadPageFunc)  (const NandPart* part, uint32_t block,
				       uint32_t page, uint32_t start_byte,
				       uint32_t len, uint8_t* data,
                                       Boolean first_read, Boolean last_read);

/* Write len bytes, starting with byte start_byte, to the specified page
   in the specified block. */
typedef Error    (*NandWritePageFunc) (NandPart* part, uint32_t block,
				       uint32_t page, uint32_t start_byte,
				       uint32_t len, const uint8_t* data,
                                       Boolean first_write, Boolean last_write);

/* Erase a block */
typedef Error    (*NandEraseBlockFunc)(NandPart* part, uint32_t block);

/* Check to see if a block is bad, assuming that the block has not been
   modified since it left the factory */
typedef Boolean  (*NandBadBlockFunc)  (const NandPart* part, uint32_t block);

/* Get the size of a block in pages */
typedef uint32_t (*NandBlockSizeFunc) (const NandPart* part, uint32_t block);

/* Get the size of a page in bytes, not including the spare area */
typedef uint32_t (*NandPageSizeFunc)  (const NandPart* part, uint32_t block);

/* Get the size of the spare area for each page, in bytes */
typedef uint32_t (*NandSpareSizeFunc) (const NandPart* part, uint32_t block);

/* Get the maximum number of bad blocks allowed on this part by the data
   sheet  (Returns ~0 if the answer is unknown) */
typedef uint32_t (*NandMaxBadFunc)    (const NandPart* part);

/* Check to see if this is the correct driver for a chip with the given
   manufacturer and device IDs */
typedef Boolean  (*NandMatchFunc)     (NandChipInterface* chip,
                                       uint8_t manufacturer, uint8_t device);

/* Initialize the driver */
typedef Error    (*NandInitializeFunc)(NandPart* part);


/***************************************************************************/
/* Board-specific functions for interfacing with a NAND flash chip *********/
/***************************************************************************/

/* Read a number of data bytes from the part, leaving CLE and ALE low */
typedef Error    (*NandReadDataFunc)  (const NandPart* part, uint8_t* data,
                                       uint32_t len);

/* Write a number of data bytes to the part, leaving CLE and ALE low */
typedef Error    (*NandWriteDataFunc) (const NandPart* part,
                                       const uint8_t* data, uint32_t len);

/* Write a single command byte to the part (with CLE high and ALE low) */
typedef Error    (*NandWriteCmdFunc)  (const NandPart* part, uint8_t cmd);

/* Write an address (with multiple bytes) to the part (with CLE low and
   ALE high */
typedef Error    (*NandWriteAddrFunc) (const NandPart* part,
                                       const uint8_t* addr, uint32_t len);

/* Check if the device is still busy */
typedef Boolean  (*NandBusyFunc)      (const NandPart* part);

/* Enable or disable the chip enable line for this chip.  This function must
   have a mutex to prevent two different users from trying to use a chip at
   the same time.  When one task enables a chip, it must have exclusive
   access to the chip until it disables it. */
typedef void     (*NandChipEnableFunc)(const NandPart* part, Boolean enable);

/* Initialize the board-level driver */
typedef void     (*NandBoardInitFunc) (NandBoardInterface* physical);


struct NandChipInterfaceStruct {
    NandReadPageFunc   read_page;
    NandWritePageFunc  write_page;
    NandEraseBlockFunc erase_block;
    NandBadBlockFunc   bad_block;
    NandBlockSizeFunc  block_size;
    NandPageSizeFunc   page_size;
    NandSpareSizeFunc  spare_size;
    NandMaxBadFunc     max_bad_blocks;
    NandMatchFunc      is_match;
    NandInitializeFunc initialize;
    uint32_t           pages_per_block;
    uint32_t           bytes_per_page;
    uint32_t           spare_bytes;
    Address            user_data;
};

struct NandBoardInterfaceStruct {
    NandReadDataFunc   read_data;
    NandWriteDataFunc  write_data;
    NandWriteCmdFunc   write_cmd;
    NandWriteAddrFunc  write_addr;
    NandBusyFunc       busy;
    NandChipEnableFunc chip_enable;
    NandBoardInitFunc  initialize;
    const char*        device_name;
    Address            user_data;
};

struct NandPartStruct {
    NandChipInterface chip;
    NandBoardInterface physical;
    uint32_t blocks;
    uint8_t manufacturer_id;
    uint8_t device_id;
};

/* Initializes all board interfaces in the BSP.  Should be called once before
   calling nand_initialize() or nand_initialize_by_name(). */
void nand_initialize_board_interfaces(void);

/* Initializes a NAND part.  Tries to automatically detect the flash chip
   type. */
Error nand_initialize(NandPart* part, NandBoardInterface* physical);

/* Finds a NAND board interface with the given name.  Returns NULL if none
   are found. */
NandBoardInterface* nand_get_board_interface_by_name(const char* nand_name);

/* Initializes a NAND part, looking for a part with the given name.  Tries to
   automatically detect the flash chip type. */
Error nand_initialize_by_name(NandPart* part, const char* nand_name);

/* Gets the size of the pages in a specific block, in bytes.  (This does not
   include the spare area.) */
static INLINE uint32_t nand_get_page_size(const NandPart* part, uint32_t block)
{
    Assert(block < part->blocks);
    return part->chip.page_size(part, block);
}

/* Gets the size of the spare area per page in a specific block, in bytes. */
static INLINE uint32_t nand_get_spare_size(const NandPart* part, uint32_t block)
{
    Assert(block < part->blocks);
    return part->chip.spare_size(part, block);
}

/* Gets the number of pages in a specific block. */
static INLINE uint32_t nand_get_block_size(const NandPart* part, uint32_t block)
{
    Assert(block < part->blocks);
    return part->chip.block_size(part, block);
}

/* Gets the number of blocks in the part. */
static INLINE uint32_t nand_get_num_blocks(const NandPart* part)
{
    return part->blocks;
}

/* Reads a page (or part of a page) from the flash device.  If first_read is
   true, then this is the first read in a sequence of reads from the same
   flash part, page, and block (with no intervening calls to other nand_*
   functions).  If last_read is true, then this is the last read in a
   sequence of reads.  If there is only one read in the sequence, then
   both first_read and last_read should be true. */
static INLINE void nand_read_page(const NandPart* part, uint32_t block,
				  uint32_t page, uint32_t start_byte,
				  uint32_t len, uint8_t* data,
				  Boolean first_read, Boolean last_read)
{
    Assert(block < part->blocks);
    part->chip.read_page(part, block, page, start_byte, len, data,
                         first_read, last_read);
}

/* Writes a page (or part of a page) to the flash device.  If first_write is
   true, then this is the first write in a sequence of writes to the same
   flash part, page, and block (with no intervening calls to other nand_*
   functions).  If last_write is true, then this is the last write in a
   sequence of writes.  If there is only one write in the sequence, then
   both first_write and last_write should be true. */
static INLINE Error nand_write_page(NandPart* part, uint32_t block,
				    uint32_t page, uint32_t start_byte,
				    uint32_t len, const uint8_t* data,
				    Boolean first_write, Boolean last_write)
{
    Assert(block < part->blocks);
    return part->chip.write_page(part, block, page, start_byte, len, data,
                                 first_write, last_write);
}

/* Erases a block of data */
static INLINE Error nand_erase_block(NandPart* part, uint32_t block)
{
    Assert(block < part->blocks);
    return part->chip.erase_block(part, block);
}

/* Get the maximum number of bad blocks that this part can develop, according
   to its data sheet  (Returns ~0 if the answer is unknown) */
static INLINE uint32_t nand_get_max_bad_blocks(const NandPart* part)
{
    return part->chip.max_bad_blocks(part);
}


/* The following functions are intended for use by the chip functions
   only... not by random users */
/* Reads data bytes from a nand part */
static INLINE void nand_read_data(const NandPart* part, uint8_t* data,
                                  uint32_t len)
{
    part->physical.read_data(part, data, len);
}

/* Writes data bytes to a nand part */
static INLINE void nand_write_data(const NandPart* part, const uint8_t* data,
                                   uint32_t len)
{
    part->physical.write_data(part, data, len);
}

/* Writes a multi-byte address to a nand part */
static INLINE void nand_write_addr(const NandPart* part, const uint8_t* addr,
                                   uint32_t len)
{
    part->physical.write_addr(part, addr, len);
}

/* Writes a command byte to a nand part */
static INLINE void nand_write_cmd(const NandPart* part, uint8_t cmd)
{
    part->physical.write_cmd(part, cmd);
}

/* Checks to see if a nand part is busy */
static INLINE Boolean nand_is_busy(const NandPart* part)
{
    return part->physical.busy(part);
}

/* Enables or disables the chip enable for a nand part */
static INLINE void nand_set_chip_enable(const NandPart* part, Boolean enable)
{
    part->physical.chip_enable(part, enable);
}

/* Checks to see if a nand block is bad, assuming the block has not been
   modified since it left the factory */
static INLINE Boolean nand_block_is_bad(const NandPart* part, uint32_t block)
{
    Assert(block < part->blocks);
    return part->chip.bad_block(part, block);
}

#endif


