/*
 *                      Copyright 2003-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

#ifndef I_FLASH_CHIP_H_
#define I_FLASH_CHIP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdlib.h>
#include <stdint.h>
#include <sys/types.h>
#include "wlfs-port.h"
#include "wlfs-types.h"

typedef struct FlashDeviceStruct	 FlashDevice;
#if defined(LARGE_FLASH)
typedef uint_least64_t			 FlashOffset;
#else
typedef uint_least32_t			 FlashOffset;
#endif
typedef uint_least32_t                   FlashPage;

#if defined(__linux__) || defined(__APPLE__)
/* These file-based versions only make sense in a simulated environment */
extern FlashDevice *wlfs2_flash_open(const char *name, size_t blocksize, size_t num_blocks);
extern FlashDevice *wlfs2_flash_open_nand(const char *name, size_t pagesize, size_t blocksize, size_t num_blocks);
#elif defined(__INTEGRITY) || defined(__UVELOSITY)
extern Value wlfs2_flash_count_user_instances(Value user);
extern Boolean wlfs2_flash_instance_exists(Value instance);
extern FlashDevice *wlfs2_flash_open(Value instance);
#endif
extern void wlfs2_flash_close(FlashDevice *flash);

typedef struct FlashIOVectorStruct {
    void *buf;
    size_t len;
    FlashOffset offset;
} FlashIOVector;

extern int wlfs2_flash_eraseblock(FlashDevice *flash, Block block);
static INLINE int wlfs2_flash_write_paged(FlashDevice *flash, void *src,
					  size_t len, Block block,
					  FlashPage page, FlashOffset offset);
extern int wlfs2_flash_writevec_paged(FlashDevice *flash, Block block,
				      FlashPage page, FlashIOVector* vec,
				      int count);
static INLINE void wlfs2_flash_read_paged(FlashDevice *flash, void *dst,
					  size_t len, Block block,
					  FlashPage page, FlashOffset offset);
extern void wlfs2_flash_readvec_paged(FlashDevice *flash, Block block,
				      FlashPage page, FlashIOVector* vec,
				      int count);
extern int wlfs2_flash_write_nonpaged(FlashDevice *flash, const void *src,
				      size_t len, Block block,
				      FlashOffset offset);
extern void wlfs2_flash_read_nonpaged(FlashDevice *flash, void *dst, size_t len,
				      Block block, FlashOffset offset);

extern Block wlfs2_flash_num_blocks(const FlashDevice *flash);
/* Returns the size of a block, including the spare areas, if any */
extern FlashOffset wlfs2_flash_block_size(const FlashDevice *flash, Block block);
extern int wlfs2_flash_block_locked(const FlashDevice *flash, Block block);
extern void wlfs2_flash_unlock_block(const FlashDevice *flash, Block block);

extern uint8_t  wlfs2_flash_read8 (FlashDevice *flash, Block block,
				   FlashOffset offset);
extern uint16_t wlfs2_flash_read16(FlashDevice *flash, Block block,
				   FlashOffset offset);
extern uint32_t wlfs2_flash_read32(FlashDevice *flash, Block block,
				   FlashOffset offset);

extern void wlfs2_flash_write8 (FlashDevice *flash, Block block,
				FlashOffset offset, uint8_t value);
extern void wlfs2_flash_write16(FlashDevice *flash, Block block,
				FlashOffset offset, uint16_t value);
extern void wlfs2_flash_write32(FlashDevice *flash, Block block,
				FlashOffset offset, uint32_t value);

extern int wlfs2_flash_is_paged(const FlashDevice *flash);
/* Returns the size of a page, not including the spare area */
extern FlashOffset wlfs2_flash_page_size(const FlashDevice *flash, Block block);
/* Returns the size of the spare area per page */
extern FlashOffset wlfs2_flash_spare_size(const FlashDevice *flash, Block block);
/* Returns the number of pages in a specific block */
extern FlashPage wlfs2_flash_page_count(const FlashDevice *flash, Block block);
/* Returns the maximum number of bad blocks that this device can have,
   according to its data sheet */
extern Block wlfs2_flash_max_bad_blocks(const FlashDevice *flash);

extern int wlfs2_flash_block_is_bad(const FlashDevice *flash, Block block);


static INLINE int wlfs2_flash_write_paged(FlashDevice *flash, void *src,
					  size_t len, Block block,
					  FlashPage page, FlashOffset offset) {
    FlashIOVector vec;

    vec.buf = src;
    vec.len = len;
    vec.offset = offset;

    return wlfs2_flash_writevec_paged(flash, block, page, &vec, 1);
}

static INLINE void wlfs2_flash_read_paged(FlashDevice *flash, void *dst,
					  size_t len, Block block,
					  FlashPage page, FlashOffset offset) {
    FlashIOVector vec;

    vec.buf = dst;
    vec.len = len;
    vec.offset = offset;

    wlfs2_flash_readvec_paged(flash, block, page, &vec, 1);
}


#ifdef __cplusplus
}
#endif

#endif /* I_FLASH_CHIP_H_ */
