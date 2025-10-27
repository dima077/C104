/*
 *                         Copyright 2003-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <stdlib.h>
#include <stddef.h>

#define WLFS2_SPLAY_NO_NAMESPACE_ADAPTERS

#include "wlfs-port.h"
#include "wlfs_splay.h"


#ifndef Assert
#define Assert(x) WlfsAssert(x)
#endif

#define LEFT(x) (*LEFTPTR(x))
#define RIGHT(x) (*RIGHTPTR(x))
#define UP(x) (*UPPTR(x))
#define LEFTPTR(x) ((Address *) (((Address) x) + TheDriver->LeftOffset))
#define RIGHTPTR(x) ((Address *) (((Address) x) + TheDriver->RightOffset))
#define UPPTR(x) ((Address *) (((Address) x) + TheDriver->UpOffset))
#define COMPARE(x, y) (TheDriver->SplayFunction(x, y))

static void Rotate(SplayDriver TheDriver, SplayTree TheTree, Address Item)
{
    Address Parent;

    Assert(UP(Item) != 0);
    Parent = UP(Item);

    /* Rotate so that parent becomes a child of item */
    if (LEFT(Parent) == Item)
    {
        Assert(LEFT(Parent) == Item);

        if (RIGHT(Item))
            UP(RIGHT(Item)) = Parent;

        LEFT(Parent) = RIGHT(Item);
        RIGHT(Item)  = Parent;
    }
    else
    {
        Assert(RIGHT(Parent) == Item);

        if (LEFT(Item))
            UP(LEFT(Item)) = Parent;

        RIGHT(Parent) = LEFT(Item);
        LEFT(Item)    = Parent;
    }

    /* Now link Parent's parent to Item instead */
    if (UP(Parent))
    {
        if (LEFT(UP(Parent)) == Parent)
            LEFT(UP(Parent)) = Item;
        else
            RIGHT(UP(Parent)) = Item;
    }
    else
        TheTree->Root = Item;

    /* And finally adjust Parent and Item's UP pointers */
    UP(Item)   = UP(Parent);
    UP(Parent) = Item;

    /* Assert that the parent is one (and only one) child of item */
    Assert((Parent == LEFT(UP(Parent))) != (Parent == RIGHT(UP(Parent))));

    /* Assert that Item's children point up to Item */
    Assert(!LEFT(Item) || (UP(LEFT(Item)) == Item));
    Assert(!RIGHT(Item) || (UP(RIGHT(Item)) == Item));

    /* Assert that Parent's children point up to Parent */
    Assert(!LEFT(Parent) || (UP(LEFT(Parent)) == Parent));
    Assert(!RIGHT(Parent) || (UP(RIGHT(Parent)) == Parent));
}

static void DoOneSplay(SplayDriver TheDriver, SplayTree TheTree, Address Item)
{
    Address P  = 0;
    Address GP = 0;

    P = UP(Item);
    Assert(P != 0);
    GP = UP(P);

    if (P && !GP)
    {
        /* Parent but no grandparent, so rotate Item */
        Rotate(TheDriver, TheTree, Item);
    }
    else if (P && GP && ((Item == LEFT(P)) == (P == LEFT(GP))))
    {
        /* Has parent and grandparent, and both Item and Parent are either
         * left children or right children, so rotate Parent and then
         * rotate Item */
        Rotate(TheDriver, TheTree, P);
        Rotate(TheDriver, TheTree, Item);
    }
    else
    {
        Assert(P);
        Assert(GP);
        Assert((Item == LEFT(P)) != (P == LEFT(GP)));

        /* Has parent and grandparent, and Item and Parent are not children of
         * the same direction, so rotate Item and then rotate Item again */
        Rotate(TheDriver, TheTree, Item);
        Rotate(TheDriver, TheTree, Item);
    }
}

static void Splay(SplayDriver TheDriver, SplayTree TheTree, Address Key)
{
    Address Item = TheTree->Root;

    if (!Item)
        return;

    for (;;)
    {
        SignedValue comp = COMPARE(Item + TheDriver->KeyOffset, Key);

        if (comp == 0)
            break;
        else if (comp < 0)
        {
            /* Item is smaller than the key; try to go right */
            if (RIGHT(Item))
                Item = RIGHT(Item);
            else
            {
                /* Can't go right, we must be done. */
                break;
            }
        }
        else /* comp > 0 */
        {
            /* Item is larger than the key; try to go left */
            if (LEFT(Item))
                Item = LEFT(Item);
            else
            {
                /* Can't go left, we must be done. */
                break;
            }
        }
    }

    /* Since the tree wasn't empty, we must have found something */
    Assert(Item != 0);

    /* Repeatedly splay the item until it's at the root */
    while (TheTree->Root != Item)
        DoOneSplay(TheDriver, TheTree, Item);
}

static void Split(SplayDriver TheDriver, SplayTree TheTree, SplayTree LeftTree, SplayTree RightTree, Address Key)
{
    /* Splitting an empty tree is trivial */
    if (!TheTree->Root)
    {
        LeftTree->Root  = 0;
        RightTree->Root = 0;

        return;
    }

    if (COMPARE(TheTree->Root + TheDriver->KeyOffset, Key) <= 0)
    {
        /* The root goes into the left subtree */
        if (RIGHT(TheTree->Root))
            Assert(COMPARE(RIGHT(TheTree->Root) + TheDriver->KeyOffset, Key) > 0);

        LeftTree->Root  = TheTree->Root;
        RightTree->Root = RIGHT(TheTree->Root);

        RIGHT(LeftTree->Root) = 0;

        if (RightTree->Root)
            UP(RightTree->Root) = 0;
    }
    else
    {
        /* The root goes into the right subtree */
        if (LEFT(TheTree->Root))
            Assert(COMPARE(LEFT(TheTree->Root) + TheDriver->KeyOffset, Key) <= 0);

        RightTree->Root = TheTree->Root;
        LeftTree->Root  = LEFT(TheTree->Root);

        LEFT(RightTree->Root) = 0;

        if (LeftTree->Root)
            UP(LeftTree->Root) = 0;
    }
}

static void Join(SplayDriver TheDriver, SplayTree TheTree, SplayTree OtherTree)
{
    if (OtherTree->Root)
    {
        Assert(LEFT(OtherTree->Root) == 0);
        LEFT(OtherTree->Root) = TheTree->Root;

        if (TheTree->Root)
            UP(TheTree->Root) = OtherTree->Root;

        TheTree->Root = OtherTree->Root;
    }
    else
    {
        /* Nothing to do */
    }
}

Address __Wlfs2FindInSplayTree(SplayDriver TheDriver, SplayTree TheTree, Address Key)
{
    if (!TheTree->Root)
        return 0;

    Splay(TheDriver, TheTree, Key);

    if (TheDriver->SplayFunction(TheTree->Root + TheDriver->KeyOffset, Key) == 0)
        return TheTree->Root;
    else
        return 0;
}

Address __Wlfs2GetSplayTreeRoot(SplayDriver TheDriver, SplayTree TheTree)
{
    return TheTree->Root;
}

Address __Wlfs2FindFirstInSplayTree(SplayDriver TheDriver, SplayTree TheTree)
{
    Address Item;

    if (!TheTree->Root)
        return 0;

    /* Find the first item */
    for (Item = TheTree->Root; LEFT(Item) != 0; Item = LEFT(Item))
        ;

    Splay(TheDriver, TheTree, Item + TheDriver->KeyOffset);

    return Item;
}

Address __Wlfs2FindNextInSplayTree(SplayDriver TheDriver, SplayTree TheTree, Address Key)
{
    Address Item;

    Splay(TheDriver, TheTree, Key);

    if (!TheTree->Root)
        return 0;

    if (!RIGHT(TheTree->Root))
        return 0;

    /* Find the next item */
    for (Item = RIGHT(TheTree->Root); LEFT(Item) != 0; Item = LEFT(Item))
        ;

    Splay(TheDriver, TheTree, Item + TheDriver->KeyOffset);

    return Item;
}

void __Wlfs2InsertIntoSplayTree(SplayDriver TheDriver, SplayTree TheTree, Address Item)
{
    struct SplayStruct LeftTree, RightTree;
    Address Key = Item + TheDriver->KeyOffset;

    Splay(TheDriver, TheTree, Key);

    if (TheTree->Root && COMPARE(TheTree->Root + TheDriver->KeyOffset, Key) == 0)
        /* Already in the tree */
        return;

    /* Split the tree and put the new node at the root */
    Split(TheDriver, TheTree, &LeftTree, &RightTree, Key);
    LEFT(Item) = LeftTree.Root;

    if (LeftTree.Root)
        UP(LeftTree.Root) = Item;

    RIGHT(Item) = RightTree.Root;

    if (RightTree.Root)
        UP(RightTree.Root) = Item;

    TheTree->Root = Item;
    UP(Item)      = 0;
}

void __Wlfs2DeleteFromSplayTree(SplayDriver TheDriver, SplayTree TheTree, Address Key)
{
    struct SplayStruct LeftTree, RightTree;

    if (!TheTree->Root)
        return;

    Splay(TheDriver, TheTree, Key);

    if (COMPARE(TheTree->Root + TheDriver->KeyOffset, Key) != 0)
        /* Not in the tree */
        return;

    /* Remove the root node and join the children */
    LeftTree.Root  = LEFT(TheTree->Root);
    RightTree.Root = RIGHT(TheTree->Root);

    if (LeftTree.Root)
        UP(LeftTree.Root) = 0;

    if (RightTree.Root)
        UP(RightTree.Root) = 0;

    /* Bring the smallest element of RightTree up to the root */
    Splay(TheDriver, &RightTree, Key);

    /* And join the two trees */
    Join(TheDriver, &LeftTree, &RightTree);
    *TheTree = LeftTree;
}
