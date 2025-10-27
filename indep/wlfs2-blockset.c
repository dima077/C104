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

#include "wlfs-types.h"
#include <stdlib.h>
#include <stddef.h>
#include <limits.h>
#include <string.h>

#include "wlfs2-blockset.h"
#include "wlfs2-memory.h"
#include "wlfs_splay.h"

static wlfs_pool blockset_pool;
static wlfs_pool blockset_node_pool;

#define INVALID_BLOCK	((Block)~0ull)

#define NODE_ENTRIES		(2048)
#define NODE_FOR_VALUE(v)	((v)/NODE_ENTRIES)
#define BASE_FROM_NODE(n)	((n)*NODE_ENTRIES)
#define OFFSET_FROM_VALUE(v)	((v)%NODE_ENTRIES)
#define TYPE_BITS(type)		(sizeof(type) * CHAR_BIT)
#define ROUND_UP_DIVIDE(n,d)	(((n)+(d)-1)/(d))
#define BIT_IS_SET(set, bit)	(!!(((set)[(bit) / TYPE_BITS(bitset_t)])&\
                                    (1u << ((bit) % TYPE_BITS(bitset_t)))))

typedef uint_fast8_t bitset_t;

typedef struct BlockSetSplayNodeStruct {
    struct BlockSetSplayNodeStruct *SplayLeft;
    struct BlockSetSplayNodeStruct *SplayRight;
    struct BlockSetSplayNodeStruct *SplayUp;

    Block	base;
    bitset_t	bitset[ROUND_UP_DIVIDE(NODE_ENTRIES, TYPE_BITS(bitset_t))];
} BlockSetSplayNode;

static SignedValue BlockSetSplayFunction(Address First, Address Second)
{
    const Block *base1 = (const Block *)First;
    const Block *base2 = (const Block *)Second;

    if (*base1 < *base2)
	return -1;
    else if (*base1 == *base2)
	return 0;
    else
	return 1;
}

const struct SplayDriverStruct BlockSetSplayDriver = {
    offsetof(BlockSetSplayNode, SplayLeft),
    offsetof(BlockSetSplayNode, SplayRight),
    offsetof(BlockSetSplayNode, SplayUp),
    offsetof(BlockSetSplayNode, base),
    BlockSetSplayFunction
};

struct BlockSetStruct {
    size_t	 entries;
    struct SplayStruct  table_splay;

    fdbool	 max_value_known;
    Block	 max_value;

    /* Stats */
    Block	 queries;
    Block	 adds;
};

static int bs_initialize(BlockSet set, Block size_hint, fdbool max_value_known,
			 Block max_value);
static void bs_cleanup(BlockSet set);
static BlockSetSplayNode *bs_findnode(BlockSet set, Block block, fdbool alloc);

/* quickie inline functions for type checking */
static INLINE BlockSetSplayNode *FindBSSNInSplayTree(SplayDriver TheDriver,
						     SplayTree TheTree,
						     Block Key)
{
    return (BlockSetSplayNode*)FindInSplayTree(TheDriver, TheTree,
					       (Address)&Key);
}

static INLINE void InsertBSSNIntoSplayTree(SplayDriver TheDriver,
					   SplayTree TheTree,
					   BlockSetSplayNode *Item)
{
    InsertIntoSplayTree(TheDriver, TheTree, (Address)Item);
}

static INLINE void DeleteBSSNFromSplayTree(SplayDriver TheDriver,
					   SplayTree TheTree,
					   BlockSetSplayNode *Item)
{
    Block Key = Item->base;
    DeleteFromSplayTree(TheDriver, TheTree, (Address)&Key);
}

static INLINE BlockSetSplayNode *GetSplayTreeRootAsBSSN(SplayDriver TheDriver,
							SplayTree TheTree)
{
    return (BlockSetSplayNode*)GetSplayTreeRoot(TheDriver, TheTree);
}

static INLINE BlockSetSplayNode *FindFirstBSSNInSplayTree(SplayDriver TheDriver,
							  SplayTree TheTree)
{
    return (BlockSetSplayNode*)FindFirstInSplayTree(TheDriver, TheTree);
}

static INLINE BlockSetSplayNode *FindNextBSSNInSplayTree(SplayDriver TheDriver,
							 SplayTree TheTree,
							 Block Key)
{
    return (BlockSetSplayNode*)FindNextInSplayTree(TheDriver, TheTree,
						   (Address)&Key);
}

static BlockSetSplayNode *bs_findnode(BlockSet set, Block block, fdbool alloc)
{
    Block key = NODE_FOR_VALUE(block);
    BlockSetSplayNode *ret;

    ret = FindBSSNInSplayTree(&BlockSetSplayDriver, &set->table_splay, key);
    if (!ret && alloc) {
	/* No such node. Allocate and add. */
	ret = wlfs_pool_alloc(&blockset_node_pool);
	WlfsAssert(ret != NULL);

	ret->base = key;
	memset(ret->bitset, 0, sizeof(ret->bitset));

	InsertBSSNIntoSplayTree(&BlockSetSplayDriver, &set->table_splay, ret);
    }

    WlfsAssert(ret != NULL || !alloc);
    return ret;
}

fdbool wlfs_bs_initialize_memory(void)
{
    if (!wlfs_pool_init_for_type(&blockset_pool, "BlockSet",
				 struct BlockSetStruct, 0, true, true))
	return false;
    if (!wlfs_pool_init_for_type(&blockset_node_pool, "BlockSetSplayNode",
				 BlockSetSplayNode, 0, true, true))
	return false;

    return true;
}

BlockSet bs_alloc(Block size_hint, fdbool max_value_known, Block max_value)
{
    BlockSet ret;

    ret = wlfs_pool_alloc(&blockset_pool);
    if (!ret)
	return NULL;

    if (bs_initialize(ret, size_hint, max_value_known, max_value) < 0) {
	wlfs_pool_free(&blockset_pool, ret);
	return NULL;
    }
    
    return ret;
}

void bs_free(BlockSet set)
{
    bs_cleanup(set);
    wlfs_pool_free(&blockset_pool, set);
}

static int bs_initialize(BlockSet set, Block size_hint, fdbool max_value_known,
			 Block max_value)
{
    const struct BlockSetStruct bs_zero = {0};

    *set = bs_zero;

    set->max_value_known = max_value_known;
    set->max_value       = max_value_known ? max_value : 0;
    
    if (!size_hint) {
	size_hint = 100;
    } else {
	/* Try to make sure bbm_grow() will never be called if no more than
	 * size_hint entries are bbm_add()ed. We may fail in this goal if we
	 * can't allocate this much upfront. */
	 size_hint = size_hint * 3 / 2 + 1;
    }
    set->entries = 0;
    set->adds = 0;
    set->queries = 0;

    InitializeSplayTree(&BlockSetSplayDriver, &set->table_splay);

    return 0;
}

static void bs_cleanup(BlockSet set)
{
    BlockSetSplayNode *node;

    while ((node = GetSplayTreeRootAsBSSN(&BlockSetSplayDriver,
					  &set->table_splay)) != NULL) {
	DeleteBSSNFromSplayTree(&BlockSetSplayDriver, &set->table_splay, node);
	wlfs_pool_free(&blockset_node_pool, node);
    }
}

void bs_setmaxvalue(BlockSet set, Block max_value)
{
    /* We don't use this information yet. */
    set->max_value_known = true;
    set->max_value       = max_value;
}

int bs_add(BlockSet set, Block block)
{
    size_t idx;
    BlockSetSplayNode *node;

    set->adds++;
    WlfsAssert(block != INVALID_BLOCK);
    WlfsAssert(set->max_value_known == true);
    WlfsAssert(!set->max_value_known || block <= set->max_value);

    node = bs_findnode(set, block, true);
    WlfsAssert(node != NULL);
    idx = OFFSET_FROM_VALUE(block);
    if (!BIT_IS_SET(node->bitset, idx))
	set->entries++;
    node->bitset[idx / TYPE_BITS(bitset_t)] |=
	(1u << (idx % TYPE_BITS(bitset_t)));
    
    return 0;
}

fdbool bs_query(BlockSet set, Block block)
{
    size_t idx;
    BlockSetSplayNode *node;

    set->queries++;

    WlfsAssert(block != INVALID_BLOCK);
    WlfsAssert(set->max_value_known == true);
    if (set->max_value_known && block > set->max_value)
	return false;

    node = bs_findnode(set, block, false);
    if (!node)
	return false;

    idx = OFFSET_FROM_VALUE(block);
    return BIT_IS_SET(node->bitset, idx);
}

Block bs_iterate(BlockSet set, BlockSetIterator *iter)
{
    size_t idx;
    BlockSetSplayNode *node;
    Block curblock;

    if (!iter->used) {
	iter->done = false;
	node = FindFirstBSSNInSplayTree(&BlockSetSplayDriver,
					&set->table_splay);
	curblock = BASE_FROM_NODE(node->base);
    } else {
	node = FindBSSNInSplayTree(&BlockSetSplayDriver,
				   &set->table_splay,
				   NODE_FOR_VALUE(iter->last));
	WlfsAssert(node != NULL);
	
	curblock = iter->last + 1;
	if (NODE_FOR_VALUE(curblock) != NODE_FOR_VALUE(iter->last)) {
	    node = FindNextBSSNInSplayTree(&BlockSetSplayDriver,
					   &set->table_splay,
					   NODE_FOR_VALUE(iter->last));
	    if (node)
		curblock = BASE_FROM_NODE(node->base);
	    else
		curblock = 0;
	}
    }

    if (!node) {
	WlfsAssert(iter->done == true);
	return 0;
    }

    WlfsAssert(node->base == NODE_FOR_VALUE(curblock));
    idx = OFFSET_FROM_VALUE(curblock);

    /* Search through the bitset for the next block */
    while (!BIT_IS_SET(node->bitset, idx)) {
	curblock++;
	idx++;
	
	if (NODE_FOR_VALUE(curblock) != node->base) {
	    node = FindNextBSSNInSplayTree(&BlockSetSplayDriver,
					   &set->table_splay,
					   NODE_FOR_VALUE(iter->last));
	    if (!node)
		break;
	    
	    curblock = BASE_FROM_NODE(node->base);
	    idx = OFFSET_FROM_VALUE(curblock);
	}
    }

    if (!node) {
	iter->done = true;
	return 0;
    }

    iter->used = true;
    iter->last = curblock;
    return curblock;
}

Block bs_count(BlockSet set)
{
    return set->entries;
}

#if defined(WLFS_BUILD_SELFTESTS)

#define CHECK_TRUE(expr) do { if (!(expr)) goto fail; } while (0)
#define CHECK_FALSE(expr) do { if (expr) goto fail; } while (0)
fdbool bs_test(int vigor)
{
    BlockSet set;
    Block i;
    Block bits = 0;
    BlockSetIterator iter = BSITERATOR_INIT;

    set = bs_alloc(sizeof(Block) * CHAR_BIT, true, ~((Block)0));
    CHECK_TRUE(set != NULL);

    for (i = 0; i < sizeof(Block) * CHAR_BIT; i++) {
	CHECK_TRUE(bs_add(set, 1ull << i) == 0);
    }
    for (i = 0; i < sizeof(Block) * CHAR_BIT; i++) {
	CHECK_TRUE(bs_query(set, 1ull << i));
	if (i > 1)
	    CHECK_FALSE(bs_query(set, (1ull << i) - 1));
	if (i > 0)
	    CHECK_FALSE(bs_query(set, (1ull << i) + 1));
    }

    CHECK_TRUE(bs_count(set) == sizeof(Block) * CHAR_BIT);
    for (i = 0; i < sizeof(Block) * CHAR_BIT; i++) {
	Block b;
	int bit;

	b = bs_iterate(set, &iter);
	bit = ffsull(b);
	CHECK_TRUE(bit != 0);
	CHECK_TRUE(b == (1ull << (bit - 1)));

	CHECK_TRUE((bits & b) == 0);
	bits ^= b;
    }
    CHECK_TRUE(bits == ((Block)~0ull));

    bs_free(set);
    return true;
    
fail:
    if (set)
	bs_free(set);
    
    return false;
}

#endif /* defined(WLFS_BUILD_SELFTESTS) */
