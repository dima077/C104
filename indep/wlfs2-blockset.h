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

#ifndef I_WLFS2_BADBLOCKMAP_H_
#define I_WLFS2_BADBLOCKMAP_H_

#include "wlfs-types.h"

typedef struct BlockSetStruct *BlockSet;
typedef struct {
    fdbool used : 1;
    fdbool done : 1;
    
    size_t idx;
    Block  last;
} BlockSetIterator;

#define BSITERATOR_INIT	{false}

extern int bs_add(BlockSet set, Block block);
extern BlockSet bs_alloc(Block size_hint, fdbool max_value_known,
			 Block max_value);
extern void bs_free(BlockSet set);
extern void bs_setmaxvalue(BlockSet set, Block max_value);
extern fdbool bs_query(BlockSet set, Block block);

extern Block bs_iterate(BlockSet map, BlockSetIterator *iter);
extern Block bs_count(BlockSet map);

extern fdbool bs_test(int vigor);

#endif /* I_WLFS2_BADBLOCKMAP_H_ */
