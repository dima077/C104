/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

#ifndef I_WLFS_SPLAY_H_
#define I_WLFS_SPLAY_H_

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SplayStruct {
    Address Root; /* Root item of tree */
} *SplayTree;

typedef const struct SplayDriverStruct {
    Address LeftOffset; /* Offset of pointer to left child (in bytes) */
    Address RightOffset; /* Right */
    Address UpOffset; /* Up */
    Address KeyOffset; /* Key */
    SignedValue (*SplayFunction)(const Address, const Address);
    /* -1 if first < second, 0 if =, 1 otherwise */
} *SplayDriver;

/* Namespaced implementation functions */

/* To initialize tree data structure, just make sure all elements are 0.
 * We provide an inline function anyway. */
static INLINE void __Wlfs2InitializeSplayTree(SplayDriver TheDriver, SplayTree TheTree) {
    TheTree->Root = 0;
}

extern Address __Wlfs2FindInSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				      Address Key);
extern void __Wlfs2InsertIntoSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				       Address Item);
extern void __Wlfs2DeleteFromSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				       Address Key);
extern Address __Wlfs2GetSplayTreeRoot(SplayDriver TheDriver, SplayTree TheTree);
extern Address __Wlfs2FindFirstInSplayTree(SplayDriver TheDriver,
					   SplayTree TheTree);
extern Address __Wlfs2FindNextInSplayTree(SplayDriver TheDriver,
					  SplayTree TheTree, Address Key);

#ifndef WLFS2_SPLAY_NO_NAMESPACE_ADAPTERS
/* inline stubs with non-namespaced names calling through to namespaced
 * functions */
static INLINE void InitializeSplayTree(SplayDriver TheDriver, SplayTree TheTree)
{
    __Wlfs2InitializeSplayTree(TheDriver, TheTree);
}

static INLINE Address FindInSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				      Address Key)
{
    return __Wlfs2FindInSplayTree(TheDriver, TheTree, Key);
}

static INLINE void InsertIntoSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				       Address Item)
{
    __Wlfs2InsertIntoSplayTree(TheDriver, TheTree, Item);
}

static INLINE void DeleteFromSplayTree(SplayDriver TheDriver, SplayTree TheTree,
				       Address Key)
{
    __Wlfs2DeleteFromSplayTree(TheDriver, TheTree, Key);
}

static INLINE Address GetSplayTreeRoot(SplayDriver TheDriver, SplayTree TheTree)
{
    return __Wlfs2GetSplayTreeRoot(TheDriver, TheTree);
}

static INLINE Address FindFirstInSplayTree(SplayDriver TheDriver,
					   SplayTree TheTree)
{
    return __Wlfs2FindFirstInSplayTree(TheDriver, TheTree);
}

static INLINE Address FindNextInSplayTree(SplayDriver TheDriver,
					  SplayTree TheTree, Address Key)
{
    return __Wlfs2FindNextInSplayTree(TheDriver, TheTree, Key);
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* I_WLFS_SPLAY_H_ */
