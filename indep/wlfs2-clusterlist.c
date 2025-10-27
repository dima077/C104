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

#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "wlfs-types.h"
#include "wlfs2-clusterlist.h"
#include "wlfs2-memory.h"

/* This is for assertions which should always hold but are expensive to check
 * and are generally turned off in a standard production build. */
#if defined(STRICT_CL_CHECKING)
# define StrictAssert	 WlfsAssert
# define AssertConsistent(cl) StrictAssert(cl_consistent(cl))
#else
# define StrictAssert(x) ((void)(x))
# define AssertConsistent(cl) do { (void)(cl); } while (0)
#endif

typedef struct CListChunkStruct CListChunk;

struct chunk_entry {
    ClusterGeneration	firstg;
    Cluster		firstc;
    ClusterGeneration	run_length;
};

struct CListChunkStruct {
    CListChunk *next;
    CListChunk *prev;

    size_t num_entries;
    size_t which;

    struct chunk_entry entries[64];
};

static wlfs_pool cl_chunk_pool;

fdbool wlfs_cl_initialize_memory(void)
{
    return wlfs_pool_init_for_type(&cl_chunk_pool, "CListChunk", CListChunk,
				   0, true, true);
}

#if defined(STRICT_CL_CHECKING) || defined(WLFS_BUILD_SELFTESTS)
static fdbool cl_consistent(const ClusterList *cl);
#endif

static INLINE Cluster LAST_CLUSTER(const struct chunk_entry *e) {
    return e->firstc + e->run_length - 1;
}

static INLINE ClusterGeneration LAST_GENERATION(const struct chunk_entry *e) {
    return e->firstg + e->run_length - 1;
}

static INLINE fdbool WITHIN(ClusterGeneration g, const struct chunk_entry *e) {
    return (e->firstg <= g && g <= LAST_GENERATION(e));
}

static INLINE Cluster GENERATION_CLUSTER(const struct chunk_entry *e,
					 ClusterGeneration g)
{
    WlfsAssert(WITHIN(g, e));
    return e->firstc + (g - e->firstg);
}

static void clist_insert_chunk(ClusterList *cl, CListChunk *ch)
{
    CListChunk *pc;

    cl->chunks++;
    
    if (!cl->head) {
	ch->next = ch->prev = NULL;
	cl->head = cl->tail = ch;
	return;
    }

    /* Find the chunk in the list which should succede ch */
    for (pc = cl->head;
	 pc && pc->num_entries &&
	 pc->entries[0].firstg < ch->entries[0].firstg;
	 pc = pc->next)
	;
    
    if (pc == NULL) {
	cl->tail->next = ch;
	ch->prev = cl->tail;
	ch->next = NULL;

	cl->tail = ch;
    } else if (pc == cl->head) {
	cl->head->prev = ch;
	ch->next = cl->head;
	ch->prev = NULL;

	cl->head = ch;
    } else {
	ch->prev = pc->prev;
	ch->next = pc;

	WlfsAssert(ch->prev && ch->next);

	ch->next->prev = ch;
	ch->prev->next = ch;
    }
}

static CListChunk *get_a_chunk(void)
{
    CListChunk *ret;

    ret = wlfs_pool_alloc(&cl_chunk_pool);
    if(!ret)
        return NULL;
    WlfsAssert(ret != NULL);

    ret->num_entries = 0;
#if defined(CHECKED_BUILD)
    memset(ret->entries, 0, sizeof(ret->entries));
#endif

    return ret;
}

/* Return true if the place where g should go is within ch. Set ch->which to
 * the entry number where g should go. This doesn't necessarily imply that g is
 * currently within ch. If it is not then ch->entries[which] will not contain
 * g.
 */
static int find_within_chunk(CListChunk *ch, ClusterGeneration g,
			     fdbool adding)
{
    size_t first, last;
    unsigned int endslop = adding ? 1 : 0;

    first = 0;
    last = ch->num_entries - 1;

    if (g < ch->entries[first].firstg) {
	ch->which = 0;
	return -1;
    }
    if (g >= ch->entries[last].firstg + ch->entries[last].run_length + endslop)
	return 1;

    while (last > first) {
	size_t midp = first + (last - first) / 2;
	const struct chunk_entry *e = &ch->entries[midp];

	if (g < e->firstg) {
	    last = midp - 1;
	} else if (g > LAST_GENERATION(e) + endslop) {
	    /* The condition intentionally leaves room for this generation at
	     * the end if we're adding an entry */
	    first = midp + 1;
	} else {
	    WlfsAssert(g >= e->firstg);
	    WlfsAssert(g <= LAST_GENERATION(e) + 1);
	    first = last = midp;
	}
    }

    while (g < ch->entries[first].firstg) {
	WlfsAssert(first > 0);
	first--;
    }
    ch->which = first;
    return 0;
}

static CListChunk *find_within_sublist(ClusterGeneration g,
				       CListChunk *start, CListChunk *end,
				       int direction, fdbool adding)
{
    WlfsAssert(!start == !end); /* Either start and end are both NULL or both not */
    WlfsAssert(direction != 0);

    if (!start)
	return NULL;

    do {
	int whichway;
	
	whichway = find_within_chunk(start, g, adding);
	whichway = (direction > 0) ? whichway : -whichway;

	if (whichway == 0)
	    return start;
	else if (whichway < 0) {
	    start->which = (direction > 0) ? 0 : start->num_entries - 1;
	    return start;
	} else if (whichway > 0) {
	    CListChunk *next;
	    if (direction > 0)
		next = start->next;
	    else
		next = start->prev;
	    
	    if (!next) {
		start->which = (direction > 0) ? start->num_entries - 1 : 0;
		return start;
	    } else {
		start = next;
	    }
	}
    } while (start != ((direction > 0) ? end->next : end->prev));

    return NULL;
}

static INLINE CListChunk *find_chunk_for_add(ClusterList *cl, ClusterGeneration g)
{
    return find_within_sublist(g, cl->head, cl->tail, 1, true);
}

static INLINE CListChunk *find_chunk(ClusterList *cl, ClusterGeneration g)
{
    return find_within_sublist(g, cl->head, cl->tail, 1, false);
}

static INLINE CListChunk *find_chunk_from_end(ClusterList *cl, ClusterGeneration g)
{
    return find_within_sublist(g, cl->tail, cl->head, -1, false);
}

/* The cl_* functions implement an insertion-sorted run list ordered by
 * ClusterGeneration. The run list is stored as a doubly-linked chunk list
 * which allows for relatively efficient insertion and deletion without
 * large per-entry overhead. */

fdbool cl_add(ClusterList *cl, Cluster c, ClusterGeneration g)
{
    CListChunk *thechunk;
    size_t which;
    struct chunk_entry *e;

    AssertConsistent(cl);
    
    thechunk = find_chunk_for_add(cl, g);
    if (!thechunk) {
	thechunk = get_a_chunk();
	if (!thechunk)
	    return false;

	cl->entries++;
	thechunk->num_entries = 1;
	thechunk->entries[0].firstc     = c;
	thechunk->entries[0].firstg     = g;
	thechunk->entries[0].run_length = 1;
	
	clist_insert_chunk(cl, thechunk);

	AssertConsistent(cl);

	return true;
    }

    WlfsAssert(thechunk);

    which = thechunk->which;
    e = &thechunk->entries[which];
    
    /* We found a chunk which corresponds to that generation. We haven't yet
     * ensured that there's room in this chunk. */
    if (g >= e->firstg && g <= LAST_GENERATION(e)) {
	/* The thing was already here. */
	WlfsAssert(c - e->firstc == g - e->firstg);
	AssertConsistent(cl);
	return true;
    }

    cl->entries++;
    
    /* thechunk->which indicates the entry where g should go. But g is not
     * currently there, so we need to add it. */

    /* First see if g can be tacked onto the end of the entry at which */
    if (g == LAST_GENERATION(e) + 1 && c == LAST_CLUSTER(e) + 1) {
	/* Append this to the run */
	e->run_length++;

	/* See if the next entry can be coalesced onto this one */
	if (which < thechunk->num_entries - 1) {
	    if (thechunk->entries[which + 1].firstg == g+1 &&
		thechunk->entries[which + 1].firstc == c+1) {

		e->run_length += thechunk->entries[which + 1].run_length;
		memmove(e + 1,	e + 2,
			(thechunk->num_entries - (which + 2)) * sizeof(*e));
		thechunk->num_entries--;
	    }
	}

	AssertConsistent(cl);
	return true;
    }

    /* We need to make a new entry. Make sure there's room. */
    if (thechunk->num_entries == DIM(thechunk->entries)) {
	/* Need to split the entry or add one after. */
	CListChunk *newchunk;

	newchunk = get_a_chunk();
        if(!newchunk) {
            cl->entries--;
            return false;
        }

	if (g < e->firstg) {
	    WlfsAssert(which == 0);
	    
	    /* We need to prepend this entry. */
	    newchunk->num_entries = 1;
	    newchunk->prev = thechunk->prev;
	    newchunk->next = thechunk;
	    thechunk->prev = newchunk;
	    if (newchunk->prev)
		newchunk->prev->next = newchunk;
	    else
		cl->head = newchunk;

	    cl->chunks++;
	    thechunk = newchunk;
	    e = &thechunk->entries[0];

	    /* Fall through to fill in 'e' */
	} else if (which == thechunk->num_entries - 1) {
	    /* We need to append this entry */
	    newchunk->num_entries = 1;
	    newchunk->next = thechunk->next;
	    newchunk->prev = thechunk;
	    thechunk->next = newchunk;
	    if (newchunk->next)
		newchunk->next->prev = newchunk;
	    else
		cl->tail = newchunk;

	    cl->chunks++;
	    thechunk = newchunk;
	    e = &thechunk->entries[0];

	    /* Fall through to fill in 'e' */
	} else {
	    /* We need to insert this entry into the middle somewhere
	     * by splitting. */

	    which++;
	    e++;
	    
	    newchunk->num_entries = thechunk->num_entries - which;
	    memcpy(&newchunk->entries[0], &thechunk->entries[which],
		   newchunk->num_entries * sizeof(*e));
	    thechunk->num_entries = which + 1;
#if defined(CHECKED_BUILD)
	    memset(thechunk->entries + thechunk->num_entries, 0,
		   (DIM(thechunk->entries) - thechunk->num_entries) * sizeof(*e));
#endif

	    newchunk->next = thechunk->next;
	    newchunk->prev = thechunk;
	    thechunk->next = newchunk;
	    if (newchunk->next)
		newchunk->next->prev = newchunk;
	    else
		cl->tail = newchunk;

	    cl->chunks++;

	    /* Fall through to fill in 'e' */
	}
    } else {
	/* See if the next entry can be coalesced onto this one */
	if (e->firstg == g+1 &&
	    e->firstc == c+1) {

	    e->run_length++;
	    e->firstg--;
	    e->firstc--;

	    AssertConsistent(cl);
	    return true;
	}

	if (g < e->firstg) {
	    WlfsAssert(which == 0);
	} else {
	    e++;
	    which++;
	}
	memmove(e + 1, e, (thechunk->num_entries - which) * sizeof(*e));
	thechunk->num_entries++;

	/* Fall through to fill in 'e' */
    }

    e->firstc     = c;
    e->firstg     = g;
    e->run_length = 1;
    
    AssertConsistent(cl);
    return true;
}

fdbool cl_findnewest(ClusterList *cl, Cluster *c, ClusterGeneration *g)
{
    CListChunk *ch;

    AssertConsistent(cl);
    for (ch = cl->tail; ch; ch = ch->prev) {
	if (ch->num_entries) {
	    struct chunk_entry *e = &ch->entries[ch->num_entries - 1];
	    
	    if (c) *c = LAST_CLUSTER(e);
	    if (g) *g = LAST_GENERATION(e);

	    return true;
	}
    }
    
    
    return false;
}

fdbool cl_findoldest(ClusterList *cl, Cluster *c, ClusterGeneration *g)
{
    CListChunk *ch;

    AssertConsistent(cl);
    for (ch = cl->head; ch; ch = ch->next) {
	if (ch->num_entries) {
	    struct chunk_entry *e = &ch->entries[0];
	    
	    if (c) *c = e->firstc;
	    if (g) *g = e->firstg;

	    return true;
	}
    }
    
    
    return false;
}

fdbool cl_find(ClusterList *cl, ClusterGeneration g, Cluster *c)
{
    CListChunk *ch;
    struct chunk_entry *e;

    AssertConsistent(cl);
    ch = find_chunk(cl, g);
    if (!ch)
	return false;
    
    e = &ch->entries[ch->which];

    if (WITHIN(g, e)) {
	if (c) *c = GENERATION_CLUSTER(e, g);
	return true;
    }

    return false;
}

static void remove_entry(ClusterList *cl, CListChunk *ch, size_t which)
{
    if (which < (ch->num_entries - 1)) {
	memmove(&ch->entries[which], &ch->entries[which + 1],
		(ch->num_entries - 1 - which) * sizeof *ch->entries);
    }
    if (--ch->num_entries)
	return;

    /* This chunk is empty, splice it out of the list */
    if (!ch->prev) {
	/* This is the head (or head and tail). */
	WlfsAssert(ch == cl->head);
	cl->head = ch->next;
	if (cl->head) {
	    cl->head->prev = NULL;
	} else {
	    cl->tail = cl->head;
	}
    } else if (!ch->next) {
	/* This is the tail. */
	WlfsAssert(ch == cl->tail);
	ch->prev->next = NULL;
	cl->tail = ch->prev;
    } else {
	/* This is in the middle somewhere */
	ch->prev->next = ch->next;
	ch->next->prev = ch->prev;
    }

    cl->chunks--;

    wlfs_pool_free(&cl_chunk_pool, ch);
}

fdbool cl_remove(ClusterList *cl, ClusterGeneration g)
{
    CListChunk *ch;
    struct chunk_entry *e;

    AssertConsistent(cl);
    ch = find_chunk(cl, g);
    if (!ch) {
	/* It's not here in the first place, so the postcondition is met. */
	AssertConsistent(cl);
	return true;
    }

    e = &ch->entries[ch->which];

    if (!WITHIN(g, e)) {
	/* It's not here in the first place, so the postcondition is met. */
	AssertConsistent(cl);
	return true;
    }

    WlfsAssert(WITHIN(g, e));

    if (g == e->firstg) {
	/* First entry in a run, adjust the run forward. */
	e->firstg++;
	e->firstc++;
	e->run_length--;

	cl->entries--;

	/* Remove the run if it's now empty */
	if (!e->run_length)
	    remove_entry(cl, ch, ch->which);
    } else if (g == LAST_GENERATION(e)) {
	/* Last entry in a run. Bump run_length down. */
	e->run_length--;
	cl->entries--;

	/* Kill the entry if !run_length */
	if (!e->run_length)
	    remove_entry(cl, ch, ch->which);
    } else {
	/* We're somewhere in the middle of a run. Split the entry in twain
	 * around our generation number, possibly creating a whole new chunk if
	 * necessary */
	struct chunk_entry *e2;

	if (ch->num_entries == DIM(ch->entries)) {
	    /* The chunk is full so we need to split it into two chunks. This
	     * can fail if we run out of memory. */

	    CListChunk *newchunk = get_a_chunk();
	    if (!newchunk)
		return false;

	    newchunk->num_entries = ch->num_entries - ch->which;
	    newchunk->next = ch->next;
	    newchunk->prev = ch;
	    ch->next = newchunk;
	    if (!newchunk->next)
		cl->tail = newchunk;
	    else
		newchunk->next->prev = newchunk;

	    memcpy(&newchunk->entries[0],
		   &ch->entries[ch->which],
		   newchunk->num_entries * sizeof *ch->entries);

	    cl->chunks++;
	    ch->num_entries = ch->which + 1;
	    e2 = &newchunk->entries[0];
	} else {
	    /* There's room in the chunk to break this into two runs. */
	    long int to_move = ch->num_entries - 1 - ch->which;
	    WlfsAssert(to_move >= 0);

	    if (to_move)
		memmove(&ch->entries[ch->which + 2],
			&ch->entries[ch->which + 1],
			to_move * sizeof *ch->entries);

	    ch->num_entries++;
	    
	    /* Duplicate the run */
	    e2 = e + 1;
	}
	
	*e2 = *e;
	e->run_length = g - e->firstg;
	e2->firstg += e->run_length + 1;
	e2->firstc += e->run_length + 1;
	e2->run_length -= e->run_length + 1;

	cl->entries--;
    }

    AssertConsistent(cl);
    return true;
}

fdbool cl_findnext(ClusterList *cl, ClusterGeneration g,
		   Cluster *nc, Cluster *ng)
{
    CListChunk *ch;

    AssertConsistent(cl);
    ch = find_chunk(cl, g);

    if (!ch)
	return false;

    while (1) {
	const struct chunk_entry *e = &ch->entries[ch->which];
	const ClusterGeneration lastgen = LAST_GENERATION(e);
	
	if (e->firstg > g) {
	    *nc = e->firstc;
	    *ng = e->firstg;
	    return true;
	} else if (e->firstg <= g && g < lastgen) {
	    *ng = g + 1;
	    *nc = GENERATION_CLUSTER(e, g + 1);
	    return true;
	} else {
	    WlfsAssert(g >= lastgen);
	    if (ch->which < ch->num_entries - 1) {
		ch->which++;
	    } else {
		ch = ch->next;
		if (!ch)
		    return false;
		ch->which = 0;
	    }
	}
    }
}

fdbool cl_findprev(ClusterList *cl, ClusterGeneration g,
		   Cluster *pc, Cluster *pg)
{
    CListChunk *ch;

    AssertConsistent(cl);
    ch = find_chunk_from_end(cl, g);

    if (!ch)
	return false;

    while (1) {
	const struct chunk_entry * const e = &ch->entries[ch->which];
	const ClusterGeneration lastgen = LAST_GENERATION(e);
	
	if (g > lastgen) {
	    *pg = lastgen;
	    *pc = LAST_CLUSTER(e);
	    return true;
	} else if (e->firstg < g && g <= lastgen) {
	    *pg = g - 1;
	    *pc = GENERATION_CLUSTER(e, g - 1);
	    return true;
	} else {
	    WlfsAssert(g <= e->firstg);
	    if (ch->which > 0) {
		ch->which--;
	    } else {
		ch = ch->prev;
		if (!ch)
		    return false;
		ch->which = ch->num_entries - 1;
	    }
	}
    }
}

Cluster cl_count(const ClusterList *cl)
{
    AssertConsistent(cl);
    return cl->entries;
}

void cl_free(ClusterList *cl)
{
    AssertConsistent(cl);

    while (cl->head) {
	CListChunk *ch;

	ch = cl->head;
	cl->head = ch->next;

	wlfs_pool_free(&cl_chunk_pool, ch);
    }
}

#if defined(STRICT_CL_CHECKING) || defined(WLFS_BUILD_SELFTESTS)
static fdbool cl_consistent(const ClusterList *cl)
{
    CListChunk *ch;
    size_t counted_entries = 0;
    size_t counted_chunks = 0;
    ClusterGeneration previous = 0;

    for (ch = cl->head; ch != NULL; ch = ch->next) {
	size_t i;
	
	counted_chunks++;
	for (i = 0; i < ch->num_entries; i++) {
	    struct chunk_entry *e = &ch->entries[i];

	    if (counted_entries != 0) {
		if (e->firstg <= previous)
		    return false;
	    }
	    
	    counted_entries += e->run_length;
	    previous = LAST_GENERATION(e);
	}

        if(ch->next != NULL && ch->next->prev != ch)
            return false;

        if(ch->next == NULL && ch != cl->tail)
            return false;
    }

    if (cl->entries != counted_entries)
	return false;
    if (cl->chunks != counted_chunks)
	return false;

    return true;
}
#endif /* defined(STRICT_CL_CHECKING) || defined(WLFS_BUILD_SELFTESTS) */

fdbool cl_subtractlist(ClusterList *from, ClusterList *sub)
{
    Cluster c;
    ClusterGeneration g;
    fdbool good;

    /* Iterate over all elements of sub removing each from from */
    for (good = cl_findoldest(sub, &c, &g);
	 good;
	 good = cl_findnext(sub, g, &c, &g)) {
	
	if (!cl_remove(from, g))
	    return false;
    }

    return true;
}

fdbool cl_addlist(ClusterList *to, ClusterList *add)
{
    Cluster c;
    ClusterGeneration g;
    fdbool good;

    /* Iterate over all elements of add adding each to to */
    for (good = cl_findoldest(add, &c, &g);
	 good;
	 good = cl_findnext(add, g, &c, &g)) {
	
	if (!cl_add(to, c, g))
	    return false;
    }

    return true;
}

#if defined(WLFS_BUILD_SELFTESTS)

#define CHECK_TRUE(expr) do { if (!(expr)) goto fail; } while (0)
#define CHECK_FALSE(expr) do { if (expr) goto fail; } while (0)
fdbool cl_test(int vigor)
{
    ClusterList testcl = CL_INIT;
    ClusterList *cl = &testcl;
    Cluster C;
    ClusterGeneration G;
    int i;

    /* Construct a list which should have a single run (1, 1, 3) */
    CHECK_TRUE(cl_add(cl, 1, 1));
    CHECK_TRUE(cl_add(cl, 2, 2));
    CHECK_TRUE(cl_add(cl, 3, 3));
    CHECK_TRUE(cl_consistent(cl));

    /* Remove middle, last, first to catch all the main cases of cl_remove
     * when chunk splitting is not required. */
    CHECK_TRUE(cl_remove(cl, 2)); CHECK_FALSE(cl_find(cl, 2, &C));
    CHECK_TRUE(cl_remove(cl, 3)); CHECK_FALSE(cl_find(cl, 3, &C));
    CHECK_TRUE(cl_remove(cl, 1)); CHECK_FALSE(cl_find(cl, 1, &C));

    /* Repopulate the list. */
    CHECK_TRUE(cl_add(cl, 1, 1));
    CHECK_TRUE(cl_add(cl, 2, 2));
    CHECK_TRUE(cl_add(cl, 3, 3));

    CHECK_TRUE(cl_find(cl, 1, &C));
    CHECK_TRUE(cl_find(cl, 2, &C));
    CHECK_TRUE(cl_find(cl, 3, &C));
    CHECK_FALSE(cl_find(cl, 4, &C));

    /* Remove in a different order to test remove_entry */
    CHECK_TRUE(cl_remove(cl, 2)); CHECK_FALSE(cl_find(cl, 2, &C));
    CHECK_TRUE(cl_remove(cl, 1)); CHECK_FALSE(cl_find(cl, 1, &C));
    CHECK_TRUE(cl_remove(cl, 3)); CHECK_FALSE(cl_find(cl, 3, &C));

    /* Repopulate the list. */
    CHECK_TRUE(cl_add(cl, 1, 1));
    CHECK_TRUE(cl_add(cl, 2, 2));
    CHECK_TRUE(cl_add(cl, 3, 3));
    /* Add 64 non-continuous entries to fill the list entry */
    for (i = 0; i < DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 4 + 2 * i;
	CHECK_TRUE(cl_add(cl, to_add, to_add));
    }
    /* Remove 2 to force a split */
    CHECK_TRUE(cl_remove(cl, 2));
    for (i = 0; i < DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 4 + 2 * i;
	CHECK_TRUE(cl_find(cl, to_add, &C));
	CHECK_FALSE(cl_find(cl, to_add + 1, &C));
    }

    /* Add 64 more entries which fill in the gaps */
    for (i = 0; i < DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 5 + 2 * i;
	CHECK_TRUE(cl_add(cl, to_add, to_add));
    }
    CHECK_TRUE(cl_find(cl, 8, &C));
    CHECK_TRUE(cl_find(cl, 9, &C));

    /* Remove all the even entries 4 and up */
    for (i = 0; i < DIM(testcl.head->entries); i++) {
	ClusterGeneration to_remove = 4 + 2 * i;
	CHECK_TRUE(cl_remove(cl, to_remove));
    }
    CHECK_FALSE(cl_find(cl, 8, &C));
    CHECK_TRUE(cl_find(cl, 9, &C));
    
    /* Remove all the odd entries 5 and up */
    for (i = 0; i < DIM(testcl.head->entries); i++) {
	ClusterGeneration to_remove = 5 + 2 * i;
	CHECK_TRUE(cl_remove(cl, to_remove));
    }
    CHECK_TRUE(cl_remove(cl, 1));
    CHECK_TRUE(cl_remove(cl, 3));

    CHECK_TRUE(cl->chunks == 0);
    CHECK_TRUE(cl->entries == 0);
    CHECK_TRUE(cl->head == NULL);
    CHECK_TRUE(cl->tail == NULL);

    /* Repopulate the list. */
    CHECK_TRUE(cl_add(cl, 1, 1));
    CHECK_TRUE(cl_add(cl, 2, 2));
    CHECK_TRUE(cl_add(cl, 3, 3));
    /* Add 128 non-continuous entries to fill two chunks */
    for (i = 0; i < 2*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 4 + 2 * i;
	CHECK_TRUE(cl_add(cl, to_add, to_add));
    }
    /* Remove 2 to force a split */
    CHECK_TRUE(cl_remove(cl, 2));
    for (i = 0; i < 2*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 4 + 2 * i;
	CHECK_TRUE(cl_find(cl, to_add, &C));
	CHECK_FALSE(cl_find(cl, to_add + 1, &C));
    }
    /* Remove the rest of the entries */
    CHECK_TRUE(cl_remove(cl, 1));
    CHECK_TRUE(cl_remove(cl, 3));
    for (i = 0; i < 2*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_remove = 4 + 2 * i;
	CHECK_TRUE(cl_remove(cl, to_remove));
    }

    CHECK_TRUE(cl->chunks == 0);
    CHECK_TRUE(cl->entries == 0);
    CHECK_TRUE(cl->head == NULL);
    CHECK_TRUE(cl->tail == NULL);

    /* Add 256 disjoint entries */
    for (i = 0; i < 4*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 2 * i;
	CHECK_TRUE(cl_add(cl, to_add, to_add));
	CHECK_TRUE(cl_consistent(cl));
	CHECK_TRUE(cl_find(cl, to_add, &C));
	CHECK_TRUE(C == to_add);
    }

    /* Add 256 more entries which fill in the gaps in generation space but which
     * have non-matching clusters. */
    for (i = 0; i < 4*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = 1 + 2 * i;
	CHECK_TRUE(cl_add(cl, to_add + 2, to_add));
	CHECK_TRUE(cl_consistent(cl));
	CHECK_TRUE(cl_find(cl, to_add, &C));
	CHECK_TRUE(C == to_add + 2);
    }

    /* Test cl_findnewest and cl_findprev */
    CHECK_TRUE(cl_findnewest(cl, &C, &G) && C == 513 && G == 511);
    for (i = 1; i < 8*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_compare = (8*DIM(testcl.head->entries) - 1) - i;
	CHECK_TRUE(cl_findprev(cl, G, &C, &G));
	CHECK_TRUE(G == to_compare);
	if (to_compare % 2 == 1)
	    CHECK_TRUE(C == to_compare + 2);
	else
	    CHECK_TRUE(C == to_compare);
    }
    
    /* Test that cl_prev and cl_next return each other */
    for (i = 1; i < 8*DIM(testcl.head->entries) - 1; i++) {
	Cluster this_C;
	ClusterGeneration this_G = i;
	
	CHECK_TRUE(cl_find(cl, this_G, &this_C));
	CHECK_TRUE(cl_findprev(cl, this_G, &C, &G));
	CHECK_TRUE(G == this_G - 1);
	CHECK_TRUE(cl_findnext(cl, G, &C, &G));
	CHECK_TRUE(G == this_G);
	CHECK_TRUE(C == this_C);
	CHECK_TRUE(cl_findnext(cl, G, &C, &G));
	CHECK_TRUE(G == this_G + 1);
	CHECK_TRUE(cl_findprev(cl, G, &C, &G));
	CHECK_TRUE(G == this_G);
	CHECK_TRUE(C == this_C);
    }

    /* Remove all 512 entries in reverse order */
    for (i = 0; i < 8*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_remove = (8*DIM(testcl.head->entries) - 1) - i;
	CHECK_TRUE(cl_remove(cl, to_remove));
	CHECK_TRUE(cl_consistent(cl));
	CHECK_FALSE(cl_find(cl, to_remove, &C));
    }

    /* Add all 512 entries back in reverse order */
    for (i = 0; i < 8*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_add = (8*DIM(testcl.head->entries) - 1) - i;
	CHECK_TRUE(cl_add(cl, to_add, to_add));
	CHECK_TRUE(cl_consistent(cl));
	CHECK_TRUE(cl_find(cl, to_add, &C));
    }

    /* Test that cl_prev and cl_next return each other */
    for (i = 1; i < 8*DIM(testcl.head->entries) - 1; i++) {
	CHECK_TRUE(cl_find(cl, i, &C));
	CHECK_TRUE(C == i);
	CHECK_TRUE(cl_findprev(cl, i, &C, &G));
	CHECK_TRUE(C == i - 1);
	CHECK_TRUE(G == i - 1);
	CHECK_TRUE(cl_findnext(cl, G, &C, &G));
	CHECK_TRUE(C == i);
	CHECK_TRUE(G == i);
	CHECK_TRUE(cl_findnext(cl, G, &C, &G));
	CHECK_TRUE(C == i + 1);
	CHECK_TRUE(G == i + 1);
	CHECK_TRUE(cl_findprev(cl, G, &C, &G));
	CHECK_TRUE(C == i);
	CHECK_TRUE(G == i);
    }

    /* Remove all 512 entries in forward order */
    for (i = 0; i < 8*DIM(testcl.head->entries); i++) {
	ClusterGeneration to_remove = i;
	CHECK_TRUE(cl_remove(cl, to_remove));
	CHECK_TRUE(cl_consistent(cl));
	CHECK_FALSE(cl_find(cl, to_remove, &C));
    }

    CHECK_TRUE(cl_add(cl, 16, 1013));
    CHECK_TRUE(cl_add(cl, 1013, 974));
    CHECK_TRUE(cl_remove(cl, 1013));
    CHECK_TRUE(cl_remove(cl, 974));
    
    cl_free(cl);
    return true;
fail:
    cl_free(cl);
    
    return false;
}

#endif /* defined(WLFS_BUILD_SELFTESTS) */
