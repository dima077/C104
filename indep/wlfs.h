/*
 *                      Copyright 2000-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

#ifndef I_FLASH_DEV_H_
#define I_FLASH_DEV_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "flash_chip.h"
#include "wlfs2-blockset.h"

typedef uint_least64_t	LBN;
typedef struct WlfsImageStruct WlfsImage;

extern WlfsImage *wlfs_open(FlashDevice *flash, size_t gc_thresh);
extern int wlfs_format(FlashDevice *flash, LBN spareslots,
		       uint_least64_t spareblocks, BlockSet known_bad_blocks);
extern void wlfs_close(WlfsImage *dev);

extern LBN wlfs_numsectors(WlfsImage *dev);
extern ssize_t wlfs_readblock(WlfsImage *dev, void *buf, LBN devblock);
extern ssize_t wlfs_writeblock(WlfsImage *dev, const void *buf,
			       LBN devblock);
extern ssize_t wlfs_verifyblock(WlfsImage *dev, const void *buf,
				LBN devblock);

extern void wlfs_set_cookie(WlfsImage *dev, void *cookie);
extern void wlfs_set_critsec_functions(WlfsImage *dev,
				       int (*enter_critsec)(void *),
				       void (*exit_critsec)(void *));
extern void wlfs_break_critsec(WlfsImage *dev);

extern int wlfs_runselftests(int vigor);

#ifdef __cplusplus
}
#endif
    
#endif /* I_FLASH_DEV_H_ */
