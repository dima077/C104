/*
 *                      Copyright 2000-2008
 *                    Green Hills Software, Inc.
 * *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 * */

#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>

#include "wlfs-port.h"
#include "wlfs.h"
#include "wlfs-types.h"
#include "wlfs2-ecc.h"
#include "wlfs2-physical.h"
#include "wlfs2-logical.h"
#include "wlfs2-clusterlist.h"
#include "wlfs_splay.h"
#include "wlfs2-memory.h"

/* WLFSv2 logical storage layer private routines */

static void *alloc_slotBuffer(WlfsImage *pImage);
static struct logview_cookie_struct *alloc_slotEntry(WlfsImage *pImage);
static void free_slotBuffer(WlfsImage *pImage, void *buf);
static void freeSlotEntry(WlfsImage *pImage, struct logview_cookie_struct *cookie);
static LogBlockCount num_log_slots(const WlfsImage *pImage, LogBlockType type);
static INLINE uint64_t pack_physaddr_for_dirent(PhysAddr pa);
static ssize_t wlfs_getSlotEntry(WlfsImage *pImage, LBN devblock, LogBlockType type, const void **pSlotEntry, const void **view_cookie);
static fdbool wlfs_append_to_log(WlfsImage *pImage, Cluster *c, Slot *s, const void *buf, LogBlockType type, LBN lbn, fdbool doing_gc);
static void wlfs_apply_deferred_updates(WlfsImage *pImage);
static fdbool wlfs_isLogicalBlockDataEqual(WlfsImage *flash, const void *buf, LBN logblock, LogBlockType type);
static void wlfs_get_erased_cluster_no_gc(WlfsImage *pImage, ClusterType type, PhysAddr *clusteraddr);
static INLINE size_t wlfs_logicalBlockSize(WlfsImage *pImage);
static ssize_t wlfs_releaseSlotEntry(WlfsImage *pImage, LBN devblock, LogBlockType type, const void *pSlotEntry, const void *view_cookie);
static fdbool wlfs_find_latest_slot_for_lbn(WlfsImage *pImage, Cluster c, ClusterGeneration g, Slot minslot, LBN which, LogBlockType type, PhysAddr *paddr, fdbool *allzero);
static fdbool wlfs_schedule_deferred_update(WlfsImage *pImage, LogBlockType type, LBN lbn, size_t offset, uint64_t value);
static void wlfs_set_readonly(WlfsImage *pImage);
static fdbool wlfs_should_tree_sync(WlfsImage *pImage, LogBlockType type);
static void wlfs_update_bbm(WlfsImage *pImage, Block b);
static void wlfs_update_trees(WlfsImage *pImage);
static fdbool wlfs_resolveLogicalBlock(WlfsImage *pImage, LBN devblock, LogBlockType type, Cluster *cluster, Slot *slot, ClusterGeneration *gen, fdbool transient, fdbool *allzero);
static INLINE int wlfs_isValidLogicalBlock(const WlfsImage *pImage, LBN devblock, LogBlockType type);
static int dummy_enter_critsec(void *);
static void dummy_exit_critsec(void *);

static int dummy_enter_critsec(void *cookie)
{
    /* Return 0 to indicate critical section entered successfully */
    return 0;
}

static void dummy_exit_critsec(void *cookie)
{
    /* Nothing to do */
}


#define ENTER_CRITICAL_SECTION(pImage) \
    { \
	if (!setjmp((pImage)->critsec_env) && \
	    !((pImage)->enter_critsec((pImage)->cookie))) { \

#define EXIT_CRITICAL_SECTION(pImage, status) \
	    (pImage)->exit_critsec((pImage)->cookie); \
	    *(status) = 0; \
	} else { \
	    *(status) = -1; \
	} \
    }



wlfs_pool wlfs_image_pool;

fdbool wlfs_logical_initialize_memory(void)
{
    return wlfs_pool_init_for_type(&wlfs_image_pool, "WlfsImage", WlfsImage, 0, true, true);
}


static SignedValue TranslationSplayFunction(Address First, Address Second)
{
    struct logical_address_struct *devblock1, *devblock2;
    LBN value1, value2;

    devblock1 = (struct logical_address_struct *) First;
    devblock2 = (struct logical_address_struct *) Second;

    value1 = (((LBN) devblock1->type) << 48) | (devblock1->lbn);
    value2 = (((LBN) devblock2->type) << 48) | (devblock2->lbn);

    if (value1 < value2)
        return -1;
    else if (value1 == value2)
        return 0;
    else
        return 1;
}

static const struct SplayDriverStruct TranslationSplayDriver = {
    offsetof(translation, SplayLeft),
    offsetof(translation, SplayRight),
    offsetof(translation, SplayUp),
    offsetof(translation, logaddr),
    TranslationSplayFunction
};

static void touch_translation(WlfsImage *pImage, translation *trans)
{
    /* pull to the front of the lru list */
    if (pImage->lru_head == trans)
    {
        /* Nothing to do */
    }
    else
    {
        translation *prev = trans->lru_prev;
        translation *next = trans->lru_next;

        if (!next)
            pImage->lru_tail = prev;
        else
            next->lru_prev = prev;

        prev->lru_next = next;

        trans->lru_prev         = NULL;
        trans->lru_next         = pImage->lru_head;
        pImage->lru_head->lru_prev = trans;
        pImage->lru_head           = trans;
    }
}

static void free_translation(WlfsImage *pImage, translation *trans)
{
    if (!trans->entry_valid)
    {
        /* Just return because it's already invalid */
        return;
    }

    trans->entry_valid = false;
    DeleteFromSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) &trans->logaddr);
}

static void fix_translation(WlfsImage *pImage, translation *trans, LBN devblock, LogBlockType type)
{
    DeleteFromSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) &trans->logaddr);
    trans->logaddr.lbn  = devblock;
    trans->logaddr.type = type;
    DeleteFromSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) &trans->logaddr);
    InsertIntoSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) trans);
}

static translation *allocate_translation(WlfsImage *pImage, LBN devblock, LogBlockType type)
{
    translation *trans;

    /* Grab the top off of the LRU list */
    trans = pImage->lru_tail;

    free_translation(pImage, trans);
    fix_translation(pImage, trans, devblock, type);

    return trans;
}

static translation *get_translation(WlfsImage *pImage, LBN devblock, LogBlockType type, fdbool mark_valid)
{
    translation *trans;
    struct logical_address_struct addr = { 0 };

    addr.lbn  = devblock;
    addr.type = type;

    /* See if it's in the cache already. */
    trans = (translation *) FindInSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) &addr);

    if (trans && trans->entry_valid)
        return trans;

    /* It's not in the cache, so we need to go find it */

    /* First, find a free translation */
    trans               = allocate_translation(pImage, devblock, type);
    trans->logaddr.lbn  = devblock;
    trans->logaddr.type = type;
    trans->location.clusterNumber   = 0;
    trans->location.slotNumber   = 0;
    trans->location.g   = 0;
    trans->isValid        = false;
    trans->entry_valid  = mark_valid;

    return trans;
}

static int initialize_translation(WlfsImage *pImage, size_t cache_entries)
{
    int i;

    pImage->translation_cache = wlfs_calloc(cache_entries, sizeof(translation));

    if (!pImage->translation_cache)
        return -1;

    InitializeSplayTree(&TranslationSplayDriver, &pImage->translation_splay);

    pImage->lru_head = &pImage->translation_cache[0];
    pImage->lru_tail = &pImage->translation_cache[cache_entries - 1];

    for (i = 0; i < cache_entries; i++)
    {
        pImage->translation_cache[i].lru_next = &pImage->translation_cache[i + 1];
        pImage->translation_cache[i].lru_prev = &pImage->translation_cache[i - 1];
    }

    pImage->lru_head->lru_prev = NULL;
    pImage->lru_tail->lru_next = NULL;

    return 0;
}

static void wlfs_set_readonly(WlfsImage *pImage)
{
    pImage->read_only = true;
}

static INLINE size_t wlfs_logicalBlockSize(WlfsImage *pImage)
{
    return pImage->logblocksize;
}

static struct logview_cookie_struct *alloc_slotEntry(WlfsImage *pImage)
{
    int bit;

    if (!pImage->free_cookies)
        return NULL;

    bit = ffsul(pImage->free_cookies) - 1;
    pImage->free_cookies &= ~(1ul << bit);

    return &pImage->view_cookies[bit];
}

static void freeSlotEntry(WlfsImage *pImage, struct logview_cookie_struct *cookie)
{
    int which;

    which = cookie - pImage->view_cookies;
    pImage->free_cookies |= (1ul << which);
}

static void *alloc_slotBuffer(WlfsImage *pImage)
{
    return wlfs_pool_alloc(&pImage->view_pool);
}

static void free_slotBuffer(WlfsImage *pImage, void *buf)
{
    wlfs_pool_free(&pImage->view_pool, buf);
}

static fdbool wlfs_resolveLogicalBlock(WlfsImage *pImage, LBN devblock, LogBlockType type, Cluster *cluster, Slot *slot, ClusterGeneration *gen, fdbool transient, fdbool *allzero)
{
    Log *curlog;
    ClusterList *cl;
    BlockSet lbn_set;
    Cluster c;
    ClusterGeneration g;
    fdbool found = false;
    PhysAddr paddr;
    translation *trans;

    /* First check the log's translation cache */
    trans = get_translation(pImage, devblock, type, false);
    WlfsAssert(trans != NULL);

    if (trans->isValid)
    {
        if (!transient)
            touch_translation(pImage, trans);

        *cluster = trans->location.clusterNumber;
        *slot    = trans->location.slotNumber;
        *gen     = trans->location.g;

        if (allzero)
            phys_checkslot(pImage->pPS, *cluster, *slot, NULL, NULL, allzero);

        return true;
    }

    if (trans->entry_valid && !trans->isValid)
    {
        /* We found a negative cache entry */
        return false;
    }

    curlog  = &pImage->datalog;
    cl      = &pImage->datalog.log_clusters;
    lbn_set = (type == LogBlockTypeData) ? curlog->data_lbn_set : curlog->meta_lbn_set;

    if (type == LogBlockTypeDirectory || bs_query(lbn_set, devblock))
    {
        /* First scan backwards within the appropriate current log segment */
        if (cl_findnewest(cl, &c, &g))
        {
            while (!found)
            {
                Slot minslot = 0;

                if (c == curlog->sync_point.clusterNumber)
                    minslot = curlog->sync_point.slotNumber;

                if (wlfs_find_latest_slot_for_lbn(pImage, c, g, minslot, devblock, type, &paddr, allzero))
                {
                    found = true;
                    break;
                }

                if (!cl_findprev(cl, g, &c, &g))
                    break;
            }
        }

        /* This LBN is in the lbn set for the log, so we'd better have found it. */
        WlfsAssert(found == true);
    }

    if (found)
    {
        touch_translation(pImage, trans);
        trans->location    = paddr;
        trans->isValid       = true;
        trans->entry_valid = true;
    }

    /* We didn't find it that way, so now we need to traverse the directory
     * tree. */
    if (!found)
    {
        if (wlfs_lookup_translation_node(pImage, devblock, type, &paddr, NULL, NULL, NULL, 0, NULL))
            found = true;
    }

    if (!found)
    {
        *gen = *cluster = *slot = 0;
        trans->isValid            = false;
        trans->entry_valid      = true;

        return false;
    }

    *cluster = paddr.clusterNumber;
    *gen     = paddr.g;
    *slot    = paddr.slotNumber;

    if (allzero)
        phys_checkslot(pImage->pPS, *cluster, *slot, NULL, NULL, allzero);

    return true;
}

static ssize_t wlfs_getSlotEntry(WlfsImage *pImage, LBN devblock, LogBlockType type, const void **pSlotEntry, const void **view_cookie)
{
    ssize_t ret;
    Cluster c;
    Slot s;
    ClusterGeneration g;
    struct logview_cookie_struct *cookie = alloc_slotEntry(pImage);

    if (!cookie)
        return -1;

    if (!wlfs_isValidLogicalBlock(pImage, devblock, type))
        return -1;

    if (!wlfs_resolveLogicalBlock(pImage, devblock, type, &c, &s, &g, true, NULL))
    {
        void *ourbuf;

        /* The block doesn't exist in flash, so return a zero-filled pSlotEntry */
        cookie->we_alloced    = true;
        cookie->has_phys_view = false;

        ourbuf = alloc_slotBuffer(pImage);

        if (!ourbuf)
        {
            freeSlotEntry(pImage, cookie);

            return -1;
        }

        memset(ourbuf, 0, wlfs_logicalBlockSize(pImage));

        *pSlotEntry        = ourbuf;
        *view_cookie = cookie;

        return wlfs_logicalBlockSize(pImage);
    }

    /* We got a translation, so get a hold of the pSlotEntry from the physical layer */
    ret = phys_acquireslotview(pImage->pPS, c, s, &cookie->phys_payload, &cookie->phys_meta, &cookie->phys_type, &cookie->physview_cookie);

    if (ret != wlfs_logicalBlockSize(pImage))
        goto fail;

    WlfsAssert(cookie->phys_meta == devblock);
    WlfsAssert(cookie->phys_type == type);

    cookie->we_alloced    = false;
    cookie->has_phys_view = true;
    cookie->cluster       = c;
    cookie->slot          = s;
    cookie->gen           = g;

    *pSlotEntry        = cookie->phys_payload;
    *view_cookie = cookie;

    return wlfs_logicalBlockSize(pImage);

fail:
    if (cookie)
        freeSlotEntry(pImage, cookie);

    return -1;
}

static ssize_t wlfs_releaseSlotEntry(WlfsImage *pImage, LBN devblock, LogBlockType type, const void *pSlotEntry, const void *view_cookie)
{
    /* Cast const away since it was just to keep outsiders from poking */
    struct logview_cookie_struct *cookie = (void *) view_cookie;

    if (cookie->we_alloced)
    {
        /* Cast away const-ness */
        free_slotBuffer(pImage, (void *) pSlotEntry);
    }

    if (cookie->has_phys_view)
        phys_releaseslotview(pImage->pPS, cookie->cluster, cookie->slot, cookie->phys_payload, cookie->phys_meta, cookie->phys_type, cookie->physview_cookie, false);

    freeSlotEntry(pImage, cookie);

    return 0;
}

static LogBlockCount num_log_slots(const WlfsImage *pImage, LogBlockType type)
{
    switch (type)
    {
        case LogBlockTypeData:
            WlfsAssert(pImage->total_slots - pImage->spare_slots - pImage->directory_slots - (pImage->rootnode->max_meta_LBN + 2) - pImage->bad_block_slots - pImage->min_free_slots == pImage->num_data_LBNs);

            return pImage->num_data_LBNs;

        case LogBlockTypeMetadata:
            return pImage->rootnode->max_meta_LBN + 1;

        case LogBlockTypeDirectory:
            return 1;

        default:
            /* We've covered all known types of logical blocks. This should
             * never happen. */
            WlfsAssert(false);
    };

    return 0;
}

/* Return true iff devblock is a valid logical block number for cluster type
 * type */
static INLINE int wlfs_isValidLogicalBlock(const WlfsImage *pImage, LBN devblock, LogBlockType type)
{
    if (devblock >= num_log_slots(pImage, type))
        return false;
    else
        return true;
}

static fdbool wlfs_isLogicalBlockDataEqual(WlfsImage *flash, const void *buf, LBN logblock, LogBlockType type)
{
    const void *bview;
    ssize_t len;
    fdbool ret;
    const void *cookie;

    len = wlfs_getSlotEntry(flash, logblock, type, &bview, &cookie);

    if (len < 0)
        return false;

    ret = !memcmp(buf, bview, len) ? true : false;

    wlfs_releaseSlotEntry(flash, logblock, type, bview, cookie);

    return ret;
}

void wlfs_close(WlfsImage *pImage)
{
    WlfsAssert(!pImage->format_only || pImage->free_cookies == ~0);

    if (!pImage->format_only)
    {
        wlfs_releaseSlotEntry(pImage, 0, LogBlockTypeDirectory, pImage->rootview, pImage->rootviewcookie);
        wlfs_free(pImage->translation_cache);

        WlfsAssert(pImage->free_cookies == ~0);

        phys_freephys(pImage->pPS);
        bs_free(pImage->bbm);

        cl_free(&pImage->all_data_clusters);
        cl_free(&pImage->all_dir_clusters);
        cl_free(&pImage->live_dir_clusters);
        cl_free(&pImage->dead_dir_clusters);
        cl_free(&pImage->open_data_clusters);
        cl_free(&pImage->closed_data_clusters);
        cl_free(&pImage->erased_clusters);

        cl_free(&pImage->datalog.log_clusters);

        bs_free(pImage->datalog.data_lbn_set);
        bs_free(pImage->datalog.meta_lbn_set);
    }

    wlfs_pool_destroy(&pImage->view_pool);
    bs_free(pImage->bcm);

    wlfs_pool_free(&wlfs_image_pool, pImage);
}

fdbool wlfs_lookup_translation_node(WlfsImage *pImage, LBN logblock, LogBlockType type, PhysAddr *missing_node, size_t *missing_node_level, size_t *missing_node_index, const PhysAddr *head, size_t treedepth, PhysAddr *parent)
{
    PhysAddr curnode = { 0, 0, 0 };
    size_t cur_level = 0;
    size_t depth;

    if (head != NULL)
    {
        curnode = *head;
        depth   = treedepth;
    }
    else if (type == LogBlockTypeData)
    {
        curnode = pImage->data_tree_head;
        depth   = pImage->data_tree_depth;
    }
    else
    {
        WlfsAssert(type == LogBlockTypeMetadata);
        curnode = pImage->meta_tree_head;
        depth   = pImage->meta_tree_depth;
    }

    while (cur_level < depth)
    {
        size_t idx = ((logblock / exponentiate(DMAP_NODE_ENTRIES(pImage->pPS), depth - cur_level - 1)) % DMAP_NODE_ENTRIES(pImage->pPS));
        const uint64_t *dirents;
        const void *node;
        LBN nodemeta;
        LogBlockType nodetype;
        const void *nodecookie;
        PhysAddr nextnode;

        curnode.slotNumber = idx / DMAP_SLOT_ENTRIES;
        idx %= DMAP_SLOT_ENTRIES;

        if (missing_node)
            *missing_node = curnode;

        if (missing_node_level)
            *missing_node_level = cur_level;

        if (missing_node_index)
            *missing_node_index = idx;

        if (pack_physaddr_for_dirent(curnode) == ~0)
            return false;

        if (phys_acquireslotview(pImage->pPS, curnode.clusterNumber, curnode.slotNumber, &node, &nodemeta, &nodetype, &nodecookie) < (ssize_t) pImage->logblocksize)
            return false;

        dirents = node;

        nextnode = unpack_physaddr_from_dirent(dirents[idx]);
        phys_releaseslotview(pImage->pPS, curnode.clusterNumber, curnode.slotNumber, node, nodemeta, nodetype, nodecookie, true);

        if (parent)
            *parent = curnode;

        curnode = nextnode;
        cur_level++;
    }

    if (missing_node)
        *missing_node = curnode;

    if (pack_physaddr_for_dirent(curnode) == ~0)
        return false;

    return true;
}

static fdbool wlfs_should_tree_sync(WlfsImage *pImage, LogBlockType type)
{
    if (pImage->tree_update_in_progress)
        return false;

    /* The rationale here is that we should do a tree sync when our translation
     * cache is not large enough to hold translations for every logical block
     * in the log. That way re-writing the tree should still be cheap as all
     * our translations should be cached. We also build in a couple clusters
     * of slack so that we can absorb some GC operations.
     */
    if (type == LogBlockTypeData || type == LogBlockTypeMetadata)
        if (0)
            return pImage->datalog.length >= pImage->cache_entries;
        else
            return ((bs_count(pImage->datalog.data_lbn_set) + bs_count(pImage->datalog.meta_lbn_set) + 1) >= pImage->cache_entries);

    else if (type == LogBlockTypeDirectory)
        return false;

    /* We should never, ever get here */
    WlfsAssert(false);

    return false;
}

static LogBlockCount wlfs_compute_update_cost(WlfsImage *pImage, LogBlockType type, BlockSet *update_sets)
{
    const Log *thelog = &pImage->datalog;
    size_t depth      = (type == LogBlockTypeData) ? pImage->data_tree_depth : pImage->meta_tree_depth;
    size_t level;
    LogBlockCount cost = 0;
    BlockSet last      = (type == LogBlockTypeData) ? thelog->data_lbn_set : thelog->meta_lbn_set;
    LBN maxvalue       = num_log_slots(pImage, type) - 1;

    update_sets[depth] = last;

    for (level = depth; level; level--)
    {
        BlockSet current;
        Block i, count;
        BlockSetIterator iter = BSITERATOR_INIT;

        count = bs_count(last);

        current = bs_alloc(bs_count(last) / DMAP_NODE_ENTRIES(pImage->pPS), true, maxvalue / DMAP_NODE_ENTRIES(pImage->pPS));

        for (i = 0; i < count; i++)
            bs_add(current, bs_iterate(last, &iter) / DMAP_NODE_ENTRIES(pImage->pPS));

        cost += bs_count(current);
        maxvalue /= DMAP_NODE_ENTRIES(pImage->pPS);

        update_sets[level - 1] = last = current;
    }

    return cost;
}

static void wlfs_perform_gc(WlfsImage *pImage)
{
    Cluster c;
    ClusterGeneration g;
    PhysAddr victim;
    fdbool found;
    Slot vs;
    LogBlockCount slots_freed = phys_clusterslotcount(pImage->pPS);

    WlfsAssert((cl_count(&pImage->erased_clusters) + cl_count(&pImage->open_data_clusters) + bs_count(pImage->bcm)) * phys_clusterslotcount(pImage->pPS) - pImage->datalog.head.slotNumber - pImage->bad_block_slots == pImage->free_slots);

    /* First look for dead directory clusters that we can scavenge. */
    while (cl_findoldest(&pImage->dead_dir_clusters, &c, &g))
    {
        cl_remove(&pImage->dead_dir_clusters, g);
        cl_remove(&pImage->all_dir_clusters, g);

        wlfs_dbprintf("Beginning GC (");
        if (phys_formatcluster(pImage->pPS, c, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, ClusterTypeErased, pImage->igen, &g) > 0)
        {
            /* We successfully reformatted a dead directory cluster. Put it
             * in the erased cluster pool. */
            cl_add(&pImage->erased_clusters, c, g);
            pImage->free_slots += phys_clusterslotcount(pImage->pPS);
            wlfs_dbprintf("%llu slots freed)\n", slots_freed);

            return;
        }
        else
        {
            /* We need to update the BBM */
            wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));
        }
    }

    /* We were unable to quickly GC a dead directory cluster. Time to do a real
     * GC operation. */

    wlfs_dbprintf("Beginning GC ("); /* First, choose a victim cluster. This can be any data cluster at all * except for the log head. At this time, we just choose the oldest data * cluster. This scheme deterministically enforces wear-leveling. Another * scheme may be desirable at a later date. */
    found = cl_findoldest(&pImage->all_data_clusters, &c, &g);
    WlfsAssert(found == true);
    victim.clusterNumber = c;
    victim.g = g;
    victim.slotNumber = 0;
    wlfs_dbprintf("victim cluster %llu generation %llu. ", victim.clusterNumber, victim.g); /* The victim must never be the head of the data log. */
    WlfsAssert(victim.clusterNumber != pImage->datalog.head.clusterNumber && victim.g != pImage->datalog.head.g);

    for (vs = 0; vs < phys_clusterslotcount(pImage->pPS); vs++)
    {
        LBN lbn;
        LogBlockType type;
        const void *pSlotEntry, *cookie;
        Cluster actual_c;
        ClusterGeneration actual_g;
        Slot actual_s;

        if (phys_acquireslotview(pImage->pPS, victim.clusterNumber, vs, &pSlotEntry, &lbn, &type, &cookie) < 0)
            continue;

        found = wlfs_resolveLogicalBlock(pImage, lbn, type, &actual_c, &actual_s, &actual_g, true, NULL);

        /* We may have taken advantage of the fact that the block was full of
         * zeroes when we re-wrote the tree, and just pretended the block has
         * never existed. In this case found will be false and we should not
         * move the victim since we know it's stale.
         */
        if (found && actual_c == victim.clusterNumber && actual_s == vs)
        {
            if (0)
                wlfs_dbprintf("    Found valid logical block (%llu, %u) in slot %u. Evacuating.\n", lbn, type, vs);

            if (!wlfs_append_to_log(pImage, NULL, NULL, pSlotEntry, type, lbn, true))
            {
                wlfs_dbprintf("failed to write)\n");

                return;
            }

            slots_freed--;
        }

        phys_releaseslotview(pImage->pPS, victim.clusterNumber, vs, pSlotEntry, lbn, type, cookie, false);
    }

    /* Remove the victim from any lists it might be on */
    cl_remove(&pImage->all_data_clusters, victim.g);
    cl_remove(&pImage->open_data_clusters, victim.g);
    cl_remove(&pImage->closed_data_clusters, victim.g);
    cl_remove(&pImage->datalog.log_clusters, victim.g);

    /* We've now evacuated all the data. Erase the victim and place it back into
     * the erased cluster pool. */
    if (phys_formatcluster(pImage->pPS, victim.clusterNumber, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, ClusterTypeErased, pImage->igen, &g) != 0)
    {
        cl_add(&pImage->erased_clusters, victim.clusterNumber, g);
        pImage->free_slots += phys_clusterslotcount(pImage->pPS);
    }
    else
    {
        /* The cluster went bad while we erased it. It's now marked bad.
         * Schedule a BBM update */
        wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));
        pImage->free_slots += phys_clusterslotcount(pImage->pPS);
    }

    wlfs_dbprintf("%llu slots freed)\n", slots_freed);
}

static INLINE Cluster wlfs_minimum_ecp_clusters(WlfsImage *pImage)
{
    return 1 + (pImage->bad_block_slots / phys_clusterslotcount(pImage->pPS)) - bs_count(pImage->bcm) + (pImage->rootnode->data_tree_nodes + pImage->rootnode->meta_tree_nodes);
}

static void wlfs_replenish_ecp(WlfsImage *pImage)
{
    /* Ensure that the erased cluster pool represents at least
     * pImage->bad_block_slots - bs_count(pImage->bcm) * phys_clusterslotcount(pImage->pPS)
     * slots */

    Cluster desired_clusters = wlfs_minimum_ecp_clusters(pImage);

    while (cl_count(&pImage->erased_clusters) < desired_clusters)
    {
        Cluster c;
        ClusterGeneration g;

        /* First look for dead directory clusters that we can scavenge. */
        while (cl_findoldest(&pImage->dead_dir_clusters, &c, &g))
        {
            cl_remove(&pImage->dead_dir_clusters, g);
            cl_remove(&pImage->all_dir_clusters, g);

            if (phys_formatcluster(pImage->pPS, c, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, ClusterTypeErased, pImage->igen, &g) > 0)
            {
                /* We successfully reformatted a dead directory cluster. Put it
                 * in the erased cluster pool. */
                cl_add(&pImage->erased_clusters, c, g);
                pImage->free_slots += phys_clusterslotcount(pImage->pPS);
                goto outer_next;
            }
            else
            {
                /* We need to update the in-flash BBM */
                wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));
                desired_clusters = wlfs_minimum_ecp_clusters(pImage);
                pImage->free_slots += phys_clusterslotcount(pImage->pPS);
            }
        }

        /* Do the required replenishment via garbage collection. */
        wlfs_perform_gc(pImage);
    outer_next:
        /* ISO C requires there to be a statement here. ; is a statment */
        ;
    }

    while (pImage->free_slots < pImage->min_free_slots)
        wlfs_perform_gc(pImage);

    WlfsAssert(cl_count(&pImage->erased_clusters) >= desired_clusters);
    WlfsAssert(cl_count(&pImage->erased_clusters) * phys_clusterslotcount(pImage->pPS) >= pImage->bad_block_slots - (bs_count(pImage->bcm) * phys_clusterslotcount(pImage->pPS)));
}

static void wlfs_get_erased_cluster_no_gc(WlfsImage *pImage, ClusterType type, PhysAddr *clusteraddr)
{
    Cluster nc;
    ClusterGeneration ng;
    fdbool next_found = false;

    while (!next_found)
    {
        fdbool found_oldest;

        /* We need to grab a pre-erased cluster and add it to the log. */
        found_oldest = cl_findoldest(&pImage->erased_clusters, &nc, &ng);

        /* It is an error to call this function with an empty ECP. */
        WlfsAssert(found_oldest == true);
        cl_remove(&pImage->erased_clusters, ng);
        next_found = true;

        /* Make sure we don't select a known bad cluster */
        if (bs_query(pImage->bcm, nc))
        {
            next_found = false;
            continue;
        }

        WlfsAssert(next_found);

        if (phys_formatcluster(pImage->pPS, nc, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, type, pImage->igen, &ng) == 0)
        {
            /* Failed to erase or write the cluster. It's now marked
             * bad */
            WlfsAssert(bs_query(pImage->bcm, nc) == true);

            wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));
            next_found = false;
            continue;
        }

        clusteraddr->clusterNumber = nc;
        clusteraddr->slotNumber = 0;
        clusteraddr->g = ng;
    }

    if (type != ClusterTypeData)
        pImage->free_slots -= phys_clusterslotcount(pImage->pPS);
}

static fdbool wlfs_update_one_tree(WlfsImage *pImage, LogBlockType type, const PhysAddr *root, int tree_depth, BlockSet *blockset_stack, ClusterList *new_dead, ClusterList *new_live)
{
    int depth;
    const PhysAddr *old_head = (type == LogBlockTypeData) ? &pImage->data_tree_head : &pImage->meta_tree_head;
    uint64_t *mapslot;

    mapslot = alloc_slotBuffer(pImage);

    for (depth = 0; depth < tree_depth; depth++)
    {
        /* Handle each cluster which needs rewriting at this depth */
        BlockSetIterator iter = BSITERATOR_INIT;
        Slot j;
        Block i;

        for (i = 0; i < bs_count(blockset_stack[depth]); i++)
        {
            LBN index_lbn;
            Block which;
            PhysAddr where;
            PhysAddr old_where;

            which     = bs_iterate(blockset_stack[depth], &iter);
            index_lbn = exponentiate(DMAP_NODE_ENTRIES(pImage->pPS), tree_depth - depth) * which;

            wlfs_lookup_translation_node(pImage, index_lbn, type, &where, NULL, NULL, root, tree_depth, NULL);

            /* Construct a lookup into the old tree such that we get the
             * which'th node at this depth. */
            index_lbn = which;
            wlfs_lookup_translation_node(pImage, index_lbn, type, &old_where, NULL, NULL, old_head, depth, NULL);

            wlfs_dbprintf(".");

            for (j = 0; j < phys_clusterslotcount(pImage->pPS); j++)
            {
                int k;
                const void *oldslotview;
                const uint64_t *oldslot;
                LBN oldmeta;
                LogBlockType oldtype;
                const void *oldcookie;

                if (phys_acquireslotview(pImage->pPS, old_where.clusterNumber, old_where.slotNumber + j, &oldslotview, &oldmeta, &oldtype, &oldcookie) < 0)
                {
                    /* This is very bad. The tree has been corrupted beyond
                     * our ability to error-correct it. It would be possible for
                     * an offline tool to rebuild the tree, assuming it's the
                     * only thing that's been corrupted. But we will not build
                     * that functionality into the online code at this time. */
                    wlfs_printf("WLFS2 Error: Directory tree corrupt. Disabling"
                                " writes.\n");
                    wlfs_set_readonly(pImage);
                    free_slotBuffer(pImage, mapslot);

                    return false;
                }

                oldslot = oldslotview;

                for (k = 0; k < DMAP_SLOT_ENTRIES; k++)
                {
                    Block pseudo_lbn;

                    pseudo_lbn = which * DMAP_SLOT_ENTRIES * phys_clusterslotcount(pImage->pPS) + j * DMAP_SLOT_ENTRIES + k;

                    if (bs_query(blockset_stack[depth + 1], pseudo_lbn))
                    {
                        if (depth == tree_depth - 1)
                        {
                            fdbool found;
                            Cluster c;
                            Slot s;
                            ClusterGeneration g;
                            PhysAddr pa;
                            fdbool allzero;

                            found = wlfs_resolveLogicalBlock(pImage, pseudo_lbn, type, &c, &s, &g, false, &allzero);
                            WlfsAssert(found == true);
                            pa.clusterNumber = c;
                            pa.slotNumber = s;
                            pa.g = g;

                            if (!allzero)
                                mapslot[k] = pack_physaddr_for_dirent(pa);
                            else
                            {
                                translation *trans;

                                mapslot[k]         = ~((uint64_t) 0);
                                trans              = get_translation(pImage, pseudo_lbn, type, false);
                                trans->entry_valid = true;
                                trans->isValid       = false;
                            }
                        }
                        else
                        {
                            PhysAddr child;
                            PhysAddr old_child;

                            old_child   = unpack_physaddr_from_dirent(oldslot[k]);
                            old_child.g = phys_clustergeneration(pImage->pPS, old_child.clusterNumber);

                            /* Allocate a new child */
                            wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeDirectory, &child);
                            cl_add(new_live, child.clusterNumber, child.g);

                            /* Mark the old child for removal */
                            cl_add(new_dead, old_child.clusterNumber, old_child.g);

                            /* Record the new child */
                            mapslot[k] = pack_physaddr_for_dirent(child);
                        }
                    }
                    else
                        mapslot[k] = oldslot[k];
                }

                phys_releaseslotview(pImage->pPS, old_where.clusterNumber, old_where.slotNumber + j, oldslotview, oldmeta, oldtype, oldcookie, false);

                if (!phys_writeslot_delayed(pImage->pPS, where.clusterNumber, where.slotNumber + j, mapslot, ~0ull, LogBlockTypeNotALogBlock))
                {
                    free_slotBuffer(pImage, mapslot);

                    return false;
                }
            }

            if (!phys_flush_delayed_writes(pImage->pPS))
            {
                free_slotBuffer(pImage, mapslot);

                return false;
            }
        }
    }

    free_slotBuffer(pImage, mapslot);

    return true;
}

static INLINE PhysAddr next_phys(WlfsImage *pImage, const PhysAddr *addr)
{
    PhysAddr ret;

    if (addr->slotNumber == phys_clusterslotcount(pImage->pPS))
    {
        Cluster c;
        ClusterGeneration g = addr->g;

        WlfsAssert(cl_findnext(&pImage->datalog.log_clusters, g, &c, &g) == true);
        ret.slotNumber = 0;
        ret.clusterNumber = c;
        ret.g = g;
    }
    else
    {
        ret = *addr;
        ret.slotNumber++;
    }

    return ret;
}

static void wlfs_update_select_extent_and_prep_cache(WlfsImage *pImage, PhysAddr *end_of_extent)
{
    translation *oldest_trans = NULL;
    fdbool log_exhausted      = false;
    fdbool cache_exhausted    = false;
    PhysAddr scanaddr         = pImage->datalog.sync_point;

    bs_free(pImage->datalog.data_lbn_set);
    bs_free(pImage->datalog.meta_lbn_set);
    pImage->datalog.data_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeData) - 1);
    pImage->datalog.meta_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeMetadata) - 1);

    for (scanaddr = pImage->datalog.sync_point; !log_exhausted && !cache_exhausted; scanaddr = next_phys(pImage, &scanaddr))
    {
        LBN lbn;
        LogBlockType type;
        struct logical_address_struct addr = { 0 };
        translation *trans;

        if (scanaddr.slotNumber == phys_clusterslotcount(pImage->pPS))
            continue;

        if (scanaddr.clusterNumber == pImage->datalog.head.clusterNumber && scanaddr.slotNumber == pImage->datalog.head.slotNumber)
        {
            log_exhausted = true;
            break;
        }

        if (!phys_checkslot(pImage->pPS, scanaddr.clusterNumber, scanaddr.slotNumber, &lbn, &type, NULL))
            continue;

        /* We found a slot. Update our translation cache entry for it. */
        addr.lbn  = lbn;
        addr.type = type;

        trans = (translation *) FindInSplayTree(&TranslationSplayDriver, &pImage->translation_splay, (Address) &addr);

        if (!trans || !trans->entry_valid)
        {
            if (pImage->lru_tail == oldest_trans)
            {
                /* If we would consume the oldest translation we've processed,
                 * we need to finish */
                cache_exhausted = true;
                break;
            }
            else
            {
                trans               = allocate_translation(pImage, lbn, type);
                trans->logaddr.lbn  = lbn;
                trans->logaddr.type = type;
                trans->entry_valid  = true;
            }
        }

        if (!oldest_trans)
            oldest_trans = trans;
        else if (trans == oldest_trans && oldest_trans->lru_prev != NULL)
            /* If we're about to touch the oldest translation, make our notion
             * of the oldest translation the next-oldest if there is one. */
            oldest_trans = oldest_trans->lru_prev;

        trans->location = scanaddr;
        trans->isValid    = true;
        touch_translation(pImage, trans);

        if (type == LogBlockTypeData)
            bs_add(pImage->datalog.data_lbn_set, lbn);
        else if (type == LogBlockTypeMetadata)
            bs_add(pImage->datalog.meta_lbn_set, lbn);
    }

    WlfsAssert(log_exhausted || cache_exhausted);

    *end_of_extent = scanaddr;
}

static void wlfs_rescan_log(WlfsImage *pImage)
{
    PhysAddr scanaddr = pImage->datalog.sync_point;

    bs_free(pImage->datalog.data_lbn_set);
    bs_free(pImage->datalog.meta_lbn_set);
    pImage->datalog.data_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeData) - 1);
    pImage->datalog.meta_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeMetadata) - 1);

    pImage->datalog.length = 0;

    for (scanaddr = pImage->datalog.sync_point; !(scanaddr.clusterNumber == pImage->datalog.head.clusterNumber && scanaddr.slotNumber == pImage->datalog.head.slotNumber); scanaddr = next_phys(pImage, &scanaddr))
    {
        LBN lbn;
        LogBlockType type;
        translation *trans;

        if (scanaddr.slotNumber == phys_clusterslotcount(pImage->pPS))
            continue;

        pImage->datalog.length++;

        if (!phys_checkslot(pImage->pPS, scanaddr.clusterNumber, scanaddr.slotNumber, &lbn, &type, NULL))
            continue;

        trans           = get_translation(pImage, lbn, type, true);
        trans->location = scanaddr;
        trans->isValid    = true;
        touch_translation(pImage, trans);

        if (type == LogBlockTypeData)
            bs_add(pImage->datalog.data_lbn_set, lbn);
        else if (type == LogBlockTypeMetadata)
            bs_add(pImage->datalog.meta_lbn_set, lbn);
    }
}

static void wlfs_update_trees(WlfsImage *pImage)
{
    Cluster clusters_needed;
    BlockSet blockset_stack[MAX_TREE_DEPTH + 1] = { NULL };
    Block i;
    PhysAddr new_data_root;
    PhysAddr new_meta_root;
    ClusterList new_dead_dir_clusters = CL_INIT;
    ClusterList new_live_dir_clusters = CL_INIT;
    Cluster live_dir_cluster_count    = cl_count(&pImage->live_dir_clusters);
    RootNode *new_root;
    PhysAddr sync_point = pImage->datalog.head;

    WlfsAssert(!pImage->read_only);

    WlfsAssert(!pImage->tree_update_in_progress);
    pImage->tree_update_in_progress = true;

    new_root = alloc_slotBuffer(pImage);
    WlfsAssert(new_root != NULL);
    *new_root = *pImage->rootnode;

    wlfs_dbprintf("Beginning directory tree update ");

    WlfsAssert(cl_count(&pImage->erased_clusters) >= (pImage->rootnode->data_tree_nodes + pImage->rootnode->meta_tree_nodes));

    if (bs_count(pImage->datalog.data_lbn_set) + bs_count(pImage->datalog.meta_lbn_set) + 1 > pImage->cache_entries)
        wlfs_update_select_extent_and_prep_cache(pImage, &sync_point);
    else
        sync_point = pImage->datalog.head;

    /* Claim synchronization with the log in its current state so that
     * any GC, etc. which takes place appending the new root node ends up
     * in the new log segment */
    new_root->sync_cluster    = sync_point.clusterNumber;
    new_root->sync_generation = sync_point.g;
    new_root->sync_slot       = sync_point.slotNumber;

    /*** First update the data tree ***/

    /* Compute the update sets for every level */
    clusters_needed = wlfs_compute_update_cost(pImage, LogBlockTypeData, blockset_stack);

    if (clusters_needed > 0)
    {
        fdbool successful;

        do
        {
            ClusterList tentative_new_live = CL_INIT;
            ClusterList tentative_new_dead = CL_INIT;

            wlfs_dbprintf("|");

            /* Allocate the new root cluster */
            wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeDirectory, &new_data_root);
            cl_add(&tentative_new_live, new_data_root.clusterNumber, new_data_root.g);
            cl_add(&tentative_new_dead, pImage->data_tree_head.clusterNumber, pImage->data_tree_head.g);

            successful = wlfs_update_one_tree(pImage, LogBlockTypeData, &new_data_root, pImage->data_tree_depth, blockset_stack, &tentative_new_dead, &tentative_new_live);

            if (!successful)
            {
                /* Place the parts of the tree we re-wrote into the dead
                 * cluster pool and replenish the ECP */
                cl_addlist(&pImage->dead_dir_clusters, &tentative_new_live);
                wlfs_replenish_ecp(pImage);
            }
            else
            {
                cl_addlist(&new_live_dir_clusters, &tentative_new_live);
                cl_addlist(&new_dead_dir_clusters, &tentative_new_dead);
            }

            cl_free(&tentative_new_live);
            cl_free(&tentative_new_dead);
        }

        while (!successful);
    }
    else
        new_data_root = pImage->data_tree_head;

    blockset_stack[pImage->data_tree_depth] = NULL;

    /* Clear out the update stack before the next update */
    for (i = 0; i <= pImage->data_tree_depth; i++)
    {
        if (blockset_stack[i])
            bs_free(blockset_stack[i]);

        blockset_stack[i] = NULL;
    }

    /*** Then update the metadata tree ***/

    /* Compute the update sets for every level */
    clusters_needed = wlfs_compute_update_cost(pImage, LogBlockTypeMetadata, blockset_stack);

    if (clusters_needed > 0)
    {
        fdbool successful;

        do
        {
            ClusterList tentative_new_live = CL_INIT;
            ClusterList tentative_new_dead = CL_INIT;

            wlfs_dbprintf("|");

            /* Allocate the new root cluster */
            wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeDirectory, &new_meta_root);
            cl_add(&tentative_new_live, new_data_root.clusterNumber, new_meta_root.g);
            cl_add(&tentative_new_dead, pImage->meta_tree_head.clusterNumber, pImage->meta_tree_head.g);

            successful = wlfs_update_one_tree(pImage, LogBlockTypeMetadata, &new_meta_root, pImage->meta_tree_depth, blockset_stack, &tentative_new_dead, &tentative_new_live);

            if (!successful)
            {
                /* Place the parts of the tree we re-wrote into the dead
                 * cluster pool and replenish the ECP */
                cl_addlist(&pImage->dead_dir_clusters, &tentative_new_live);
                wlfs_replenish_ecp(pImage);
            }
            else
            {
                cl_addlist(&new_live_dir_clusters, &tentative_new_live);
                cl_addlist(&new_dead_dir_clusters, &tentative_new_dead);
            }

            cl_free(&tentative_new_live);
            cl_free(&tentative_new_dead);
        }

        while (!successful);
    }
    else
        new_meta_root = pImage->meta_tree_head;

    blockset_stack[pImage->meta_tree_depth] = NULL;

    /* Clear out the update stack again */
    for (i = 0; i <= pImage->meta_tree_depth; i++)
    {
        if (blockset_stack[i])
            bs_free(blockset_stack[i]);

        blockset_stack[i] = NULL;
    }

    pImage->data_tree_head = new_data_root;
    pImage->meta_tree_head = new_meta_root;

    WlfsAssert(sync_point.clusterNumber == new_root->sync_cluster && sync_point.slotNumber == new_root->sync_slot && sync_point.g == new_root->sync_generation);

    wlfs_dbprintf(" done.\n");

    /* Then write the new root node */
    {
        Cluster c;
        ClusterGeneration g;

        new_root->data_tree_head = pack_physaddr_for_dirent(new_data_root);
        new_root->meta_tree_head = pack_physaddr_for_dirent(new_meta_root);

        if (wlfs_append_to_log(pImage, NULL, NULL, new_root, LogBlockTypeDirectory, 0, false))
        {
            /* Log clusters starting at the sync point stay in the log */
            g = new_root->sync_generation;
            cl_find(&pImage->datalog.log_clusters, g, &c);

            /* Remove all the older ones */
            while (cl_findprev(&pImage->datalog.log_clusters, g, &c, &g))
                cl_remove(&pImage->datalog.log_clusters, g);

            pImage->datalog.sync_point = sync_point;

            /* We should only be trading old live clusters for new live clusters, so
             * the new dead list should be the same size as the new live list */
            WlfsAssert(cl_count(&new_dead_dir_clusters) == cl_count(&new_live_dir_clusters));
        }
        else
        {
            const ClusterList initcl = CL_INIT;

            /* If we failed to write the new root, then all the "new dead"
             * directory clusters should remain live, and all "new live"
             * directory clusters should become dead. */
            cl_free(&new_dead_dir_clusters);
            new_dead_dir_clusters = initcl;
            cl_addlist(&new_dead_dir_clusters, &new_live_dir_clusters);
            cl_free(&new_live_dir_clusters);
            new_live_dir_clusters = initcl;
        }

        free_slotBuffer(pImage, new_root);

        /* Recompute the block sets and length */
        wlfs_rescan_log(pImage);

        /* Refresh the root node pSlotEntry */
        wlfs_releaseSlotEntry(pImage, 0, LogBlockTypeDirectory, pImage->rootview, pImage->rootviewcookie);
        wlfs_getSlotEntry(pImage, 0, LogBlockTypeDirectory, &pImage->rootview, &pImage->rootviewcookie);
        pImage->rootnode = (const RootNode *) pImage->rootview;
    }

    /* And finally update the cluster lists and the log */

    cl_subtractlist(&pImage->live_dir_clusters, &new_dead_dir_clusters);
    cl_addlist(&pImage->dead_dir_clusters, &new_dead_dir_clusters);
    cl_addlist(&pImage->live_dir_clusters, &new_live_dir_clusters);
    cl_addlist(&pImage->all_dir_clusters, &new_live_dir_clusters);
    cl_free(&new_dead_dir_clusters);
    cl_free(&new_live_dir_clusters);

    /* Assert that the live directory cluster set neither grew nor shrank. */
    WlfsAssert(cl_count(&pImage->live_dir_clusters) == live_dir_cluster_count);

    pImage->tree_update_in_progress = false;

    /* Now that there are new dead clusters, replenish the ECP */
    wlfs_replenish_ecp(pImage);

    wlfs_dbprintf("    Root node rewritten and ECP replenished.\n");
}

static void wlfs_extend_the_log(WlfsImage *pImage, fdbool doing_gc)
{
    PhysAddr new_cluster;

    while (!doing_gc && cl_count(&pImage->erased_clusters) <= wlfs_minimum_ecp_clusters(pImage) && pImage->datalog.head.slotNumber == phys_clusterslotcount(pImage->pPS))
        wlfs_perform_gc(pImage);

    if (pImage->datalog.head.slotNumber == phys_clusterslotcount(pImage->pPS))
    {
        wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeData, &new_cluster);

        /* Move the previous cluster onto the closed cluster list */
        cl_remove(&pImage->open_data_clusters, pImage->datalog.head.g);
        cl_add(&pImage->closed_data_clusters, pImage->datalog.head.clusterNumber, pImage->datalog.head.g);

        /* Add the cluster onto the cluster list for the log and
         * move it onto the open cluster list of the appropriate
         * type. */
        cl_add(&pImage->datalog.log_clusters, new_cluster.clusterNumber, new_cluster.g);
        cl_add(&pImage->open_data_clusters, new_cluster.clusterNumber, new_cluster.g);
        cl_add(&pImage->all_data_clusters, new_cluster.clusterNumber, new_cluster.g);

        /* Set the log head to the beginning of the new cluster */
        pImage->datalog.head = new_cluster;
    }
}

static fdbool wlfs_append_to_log(
    WlfsImage *pImage, Cluster *pCluster, Slot *pSlot, const void *pBuffer, LogBlockType blockType, LBN lbn, fdbool isGarbageCollectionActive)
{
    fdbool ret;
    Log *pTheLog;

    if (pImage->read_only)
        return false;

    /* Ensure space availability */
    if (!isGarbageCollectionActive)
    {
        WlfsAssert(pImage->free_slots >= pImage->min_free_slots);

        if (pImage->free_slots == pImage->min_free_slots)
        {
            /* We need to garbage collect */
            wlfs_perform_gc(pImage);
        }
    }

    pTheLog = &pImage->datalog;

    /* If the log is getting too long we want to do a tree-sync to bring its
     * length back down to zero so finding things doesn't take too long */
    while (!isGarbageCollectionActive && wlfs_should_tree_sync(pImage, blockType))
        wlfs_update_trees(pImage);

    /* Ensure that the log head is within a valid cluster (it may be pointing * just past the last slot in some cluster).
     */
    WlfsAssert(pTheLog->head.slotNumber <= phys_clusterslotcount(pImage->pPS));

    if (pTheLog->head.slotNumber == phys_clusterslotcount(pImage->pPS))
    {
        /* We need to move forward within the log or tack a new cluster
         * onto the log */
        wlfs_extend_the_log(pImage, isGarbageCollectionActive);
    }

    /* If this is a data write, assert that there's now enough space available */
    WlfsAssert(isGarbageCollectionActive || pImage->free_slots > pImage->min_free_slots);

    if (blockType == LogBlockTypeData)
        bs_add(pTheLog->data_lbn_set, lbn);
    else if (blockType == LogBlockTypeMetadata)
        bs_add(pTheLog->meta_lbn_set, lbn);

    /* Write the data into the log head */
    do
    {
        if (pCluster)
            *pCluster = pTheLog->head.clusterNumber;

        if (pSlot)
            *pSlot = pTheLog->head.slotNumber;

        /* We could run out of bad block space during this loop. */
        if (pImage->read_only)
            return false;

        ret = phys_writeslot(pImage->pPS, pTheLog->head.clusterNumber, pTheLog->head.slotNumber, pBuffer, lbn, blockType);

        if (!ret)
        {
            /* The write failed. We need to mark the cluster bad and bring in a
             * spare cluster if we have one available. We then need to copy all
             * the data from the current head cluster into the new spare
             * cluster and retry the write */
            fdbool moved = true;
            PhysAddr newcluster;

            /* Schedule a BBM update for the now-bad cluster */
            wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));

            /* We could just have run out of bad block space. */
            if (pImage->read_only)
                return false;

            /* Keep trying to move until we successfully grab an erased cluster
             * and move all data from the new bad cluster into it. */
            do
            {
                Slot slot;

                moved = true;

                /* If we've completely exhausted the erased cluster pool then
                 * we must have as many bad clusters as we can handle. At this
                 * point we just have to go read-only. */
                if (cl_count(&pImage->erased_clusters) == 0)
                {
                    wlfs_set_readonly(pImage);

                    return false;
                }

                wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeData, &newcluster);

                for (slot = 0; slot < pTheLog->head.slotNumber; slot++)
                {
                    const void *pSlotEntry, *viewcookie;
                    LBN viewmeta;
                    LogBlockType viewtype;

                    if (phys_acquireslotview(pImage->pPS, pTheLog->head.clusterNumber, slot, &pSlotEntry, &viewmeta, &viewtype, &viewcookie) < 0)
                        continue;

                    if (!phys_writeslot(pImage->pPS, newcluster.clusterNumber, slot, pSlotEntry, viewmeta, viewtype))
                    {
                        /* Schedule a BBM update for the now-bad cluster */
                        wlfs_update_bbm(pImage, phys_lastnewbadblock(pImage->pPS));
                        moved = false;
                        break;
                    }

                    phys_releaseslotview(pImage->pPS, pTheLog->head.clusterNumber, slot, pSlotEntry, viewmeta, viewtype, viewcookie, false);
                }
            }

            while (moved == false);

            /* We did the whole move successfully. Adjust the log info
             * accordingly. */
            cl_remove(&pImage->all_data_clusters   , pTheLog->head.g);
            cl_remove(&pImage->open_data_clusters  , pTheLog->head.g);
            cl_remove(&pImage->closed_data_clusters, pTheLog->head.g);
            cl_remove(&pTheLog->log_clusters       , pTheLog->head.g);

            pTheLog->head.g = newcluster.g;
            pTheLog->head.clusterNumber = newcluster.clusterNumber;

            cl_add(&pTheLog->log_clusters     , newcluster.clusterNumber, newcluster.g);
            cl_add(&pImage->all_data_clusters , newcluster.clusterNumber, newcluster.g);
            cl_add(&pImage->open_data_clusters, newcluster.clusterNumber, newcluster.g);

            /* And go around again to retry the write */
            WlfsAssert(!ret);
        }
        else
        {
            translation *trans = get_translation(pImage, lbn, blockType, true);

            /* Update the translation */
            trans->location   = pTheLog->head;
            trans->isValid    = true;
            touch_translation(pImage, trans);

            /* Account for the slot we just used */
            pImage->free_slots--;
        }
    }

    while (!ret);

    /* Advance the log head. It was in a valid slot before, so at worst it is
     * now one past the last slot in the cluster and we'll leave fixing it up
     * until the next wlfs_append_to_log call(). */
    pTheLog->head.slotNumber++;
    pTheLog->length++;

    return true;
}

static fdbool wlfs_find_latest_slot_for_lbn(WlfsImage *pImage, Cluster c, ClusterGeneration g, Slot minslot, LBN which, LogBlockType type, PhysAddr *paddr, fdbool *allzero)
{
    Slot slots = phys_clusterslotcount(pImage->pPS);
    Slot i;

    /* Scan backwards through the slots looking for the one we want. */
    for (i = 0; i < slots; i++)
    {
        Slot s = slots - i - 1;
        LBN curlbn;
        LogBlockType curtype;

        if (s < minslot)
            return false;

        if (!phys_checkslot(pImage->pPS, c, s, &curlbn, &curtype, allzero))
            continue;

        if (curlbn == which && curtype == type)
        {
            if (paddr)
            {
                paddr->clusterNumber = c;
                paddr->slotNumber = s;
                paddr->g = g;
            }

            return true;
        }
    }

    return false;
}

typedef void (*visit_function)(WlfsImage *pImage, PhysAddr here, int depth);

static void wlfs_mark_dir_cluster_live(WlfsImage *pImage, PhysAddr here, int depth)
{
    if (!cl_find(&pImage->live_dir_clusters, here.g, NULL))
    {
        cl_add(&pImage->live_dir_clusters, here.clusterNumber, here.g);
        cl_remove(&pImage->dead_dir_clusters, here.g);
    }
}

static fdbool wlfs_traverse_tree(WlfsImage *pImage, PhysAddr rootnode, int depth, LogBlockCount tree_leaf_data_described, visit_function callback)
{
    struct traversal_state
    {
        LogBlockCount nodes_at_level;
        LogBlockCount nodes_at_next_level;
        LogBlockCount entry_within_node;
        PhysAddr node;

        fdbool view_valid;
        const void *viewpayload;
        LBN viewmeta;
        LogBlockType viewtype;
        const void *view_cookie;
    } traversal_stack[MAX_TREE_DEPTH] = { { 0 } };
    struct traversal_state *state;
    int traversal_depth;
    int tree_depth;

    tree_depth                                          = depth;
    traversal_depth                                     = 0;
    traversal_stack[0].node                             = rootnode;
    traversal_stack[0].entry_within_node                = 0;
    traversal_stack[tree_depth - 1].nodes_at_next_level = tree_leaf_data_described;

    /* Figure out nodes_at_next_level and nodes_at_level for each
     * recursion depth in advance */
    for (traversal_depth = 0; traversal_depth < tree_depth; traversal_depth++)
    {
        int which                             = tree_depth - traversal_depth - 1;
        traversal_stack[which].nodes_at_level = DMAP_NODES(pImage->pPS, traversal_stack[which].nodes_at_next_level);

        if (which > 0)
            traversal_stack[which - 1].nodes_at_next_level = traversal_stack[which].nodes_at_level;
    }

    traversal_depth = 0;

    while (1)
    {
        state = &traversal_stack[traversal_depth];

        (*callback)(pImage, state->node, traversal_depth);

        if (state->entry_within_node >= state->nodes_at_next_level || traversal_depth == tree_depth - 1)
        {
            if (state->view_valid)
            {
                ssize_t ret = phys_releaseslotview(pImage->pPS, state->node.clusterNumber, state->node.slotNumber, state->viewpayload, state->viewmeta, state->viewtype, state->view_cookie, true);
                WlfsAssert(ret >= 0);
                state->view_valid = false;
            }

            /* We've completed this node. Move up. */
            traversal_depth--;

            if (traversal_depth < 0)
                break;

            state = &traversal_stack[traversal_depth];

            state->entry_within_node++;

            if (state->entry_within_node % 64 == 0)
            {
                ssize_t ret;

                WlfsAssert(state->view_valid);
                ret = phys_releaseslotview(pImage->pPS, state->node.clusterNumber, state->node.slotNumber, state->viewpayload, state->viewmeta, state->viewtype, state->view_cookie, true);
                WlfsAssert(ret >= 0);
                state->view_valid = false;
                state->node.slotNumber++;
            }

            if (state->node.slotNumber == phys_clusterslotcount(pImage->pPS))
            {
                ssize_t ret;

                WlfsAssert(state->view_valid);
                ret = phys_releaseslotview(pImage->pPS, state->node.clusterNumber, state->node.slotNumber, state->viewpayload, state->viewmeta, state->viewtype, state->view_cookie, true);
                WlfsAssert(ret >= 0);
                state->view_valid = false;
            }

            continue;
        }

        if (!state->view_valid)
        {
            ssize_t ret = phys_acquireslotview(pImage->pPS, state->node.clusterNumber, state->node.slotNumber, &state->viewpayload, &state->viewmeta, &state->viewtype, &state->view_cookie);

            if (ret < 0)
                goto fail;

            state->view_valid = true;
        }

        WlfsAssert(state->view_valid);

        {
            /* Look into the pSlotEntry and traverse down a level */
            struct traversal_state *next_state = state + 1;

            next_state->node   = unpack_physaddr_from_dirent(((uint64_t *) state->viewpayload)[state->entry_within_node % 64]);
            next_state->node.g = phys_clustergeneration(pImage->pPS, next_state->node.clusterNumber);

            next_state->entry_within_node = 0;
        }

        traversal_depth++;
        state = &traversal_stack[traversal_depth];
    }

    return true;
fail:
    for (traversal_depth = 0; traversal_depth < tree_depth; traversal_depth++)
    {
        state = &traversal_stack[traversal_depth];

        if (state->view_valid)
        {
            ssize_t ret;
            ret = phys_releaseslotview(pImage->pPS, state->node.clusterNumber, state->node.slotNumber, state->viewpayload, state->viewmeta, state->viewtype, state->view_cookie, true);
            WlfsAssert(ret >= 0);
            state->view_valid = false;
        }
    }

    return false;
}

static void wlfs_update_bbm(WlfsImage *pImage, Block badb)
{
    Block idx;
    LBN lbn;

    /* If we encountered a bad block when we've already used up all the space
     * reserved for bad blocks, enter read-only mode. */
    if (bs_count(pImage->bcm) * phys_clusterslotcount(pImage->pPS) >= pImage->bad_block_slots)
    {
        wlfs_set_readonly(pImage);

        return;
    }


    /* Allocate an index into the BBM */
    idx = pImage->next_bbm_index++;
    lbn = (idx / BBMAP_NODE_ENTRIES) + pImage->rootnode->bbm_start;

    if (!wlfs_schedule_deferred_update(pImage, LogBlockTypeMetadata, lbn, idx, badb))
        wlfs_printf("Warning! Could not update bad block map to include bad block %llu\n", (unsigned long long) badb);

    return;
}

static void wlfs_do_apply_deferred_updates(WlfsImage *pImage)
{
    size_t first_update = 0;
    uint64_t *newbuf;

    WlfsAssert(pImage->num_updates > 0);

    newbuf = alloc_slotBuffer(pImage);
    WlfsAssert(newbuf != NULL);

    while (first_update < pImage->num_updates)
    {
        const void *origview, *origcookie;
        const uint64_t *origbuf;
        LBN lbn           = pImage->update_list[first_update].laddr.lbn;
        LogBlockType type = pImage->update_list[first_update].laddr.type;
        int i;

        if (wlfs_getSlotEntry(pImage, lbn, type, &origview, &origcookie) < 0)
            WlfsAssert(false);

        origbuf = origview;

        for (i = 0; i < BBMAP_NODE_ENTRIES; i++)
            newbuf[i] = origbuf[i];

        if (wlfs_releaseSlotEntry(pImage, lbn, type, origview, origcookie) < 0)
            WlfsAssert(false);

        for (i = 0; i < pImage->num_updates; i++)
        {
            if (!pImage->update_list[i].valid || pImage->update_list[i].laddr.lbn != lbn || pImage->update_list[i].laddr.type != type)
                continue;

            WlfsAssert(pImage->update_list[i].valid == true);
            WlfsAssert(pImage->update_list[i].laddr.lbn == lbn);
            WlfsAssert(pImage->update_list[i].laddr.type == type);
            WlfsAssert(pImage->update_list[i].offset < BBMAP_NODE_ENTRIES);

            newbuf[pImage->update_list[i].offset] = pImage->update_list[i].value;
            pImage->update_list[i].valid          = false;
        }

        /* Write the updated entry. Note that this could generate further
         * updates. */
        wlfs_append_to_log(pImage, NULL, NULL, newbuf, type, lbn, false);

        WlfsAssert(pImage->update_list[first_update].valid == false);

        while (first_update < pImage->num_updates && !pImage->update_list[first_update].valid)
            first_update++;
    }

    free_slotBuffer(pImage, newbuf);
    WlfsAssert(first_update == pImage->num_updates);
    pImage->num_updates = 0;

    WlfsAssert(pImage->num_updates == 0);
}

static INLINE void wlfs_apply_deferred_updates(WlfsImage *pImage)
{
    if (pImage->num_updates)
        wlfs_do_apply_deferred_updates(pImage);
}

static fdbool wlfs_schedule_deferred_update(WlfsImage *pImage, LogBlockType type, LBN lbn, size_t offset, uint64_t value)
{
    if (pImage->num_updates == MAX_UPDATES)
    {
        wlfs_printf("Warning. Dropped deferred update due to limit of %u updates.\n", MAX_UPDATES);

        return false;
    }

    pImage->update_list[pImage->num_updates].laddr.type = type;
    pImage->update_list[pImage->num_updates].laddr.lbn  = lbn;
    pImage->update_list[pImage->num_updates].offset     = offset;
    pImage->update_list[pImage->num_updates].value      = value;
    pImage->update_list[pImage->num_updates].valid      = true;
    pImage->num_updates++;

    return true;
}

/* WLFSv2 logical storage layer public interface routines */

#define CHECK_NON_NULL(expr, label) do { if (!(expr)) goto label; } while (0)
#define CHECK_TRUE(expr, label) CHECK_NON_NULL((expr), label)
#define CHECK_NON_NEG(expr, label) do { if ((expr) < 0) goto label; } while (0)

WlfsImage *wlfs_open(FlashDevice *flash, size_t gc_thresh)
{
    WlfsImage *pImage;
    ImageGeneration the_image_generation = 0;
    Cluster num_clusters;
    Cluster scanc;
    Cluster mc, omc;
    ClusterGeneration mgen, omgen;
    PhysAddr paddr;
    fdbool root_found                 = false;
    fdbool geom_found                 = false;
    const ClusterList initcl          = CL_INIT;
    ClusterList no_header_clusters    = CL_INIT;
    ClusterList old_clusters          = CL_INIT;
    ClusterGeneration fake_generation = 0;
    LBN dummylbn;
    LogBlockType dummytype;
    fdbool view_pool_inited     = false;
    fdbool root_view_is_logical = false;

    wlfs_ecc_init();

    CHECK_NON_NULL(pImage = wlfs_pool_alloc(&wlfs_image_pool), fail);
    memset(pImage, 0, sizeof(*pImage));
    CHECK_NON_NULL(pImage->bbm = bs_alloc(0, true, wlfs2_flash_num_blocks(flash) - 1), fail);
    CHECK_NON_NULL(pImage->bcm = bs_alloc(0, true, wlfs2_flash_num_blocks(flash) - 1), fail);
    CHECK_NON_NULL(pImage->pPS = phys_makephys(flash, MIN_CLUSTER_SLOTS, pImage->bbm, pImage->bcm), fail);
    bs_setmaxvalue(pImage->bcm, phys_clustercount(pImage->pPS) - 1);

    pImage->all_data_clusters    = initcl;
    pImage->open_data_clusters   = initcl;
    pImage->closed_data_clusters = initcl;
    pImage->all_dir_clusters     = initcl;
    pImage->live_dir_clusters    = initcl;
    pImage->dead_dir_clusters    = initcl;
    pImage->erased_clusters      = initcl;

    pImage->datalog.log_clusters = initcl;
    pImage->datalog.data_lbn_set = NULL;
    pImage->datalog.meta_lbn_set = NULL;
    pImage->datalog.length       = 0;

    pImage->cookie                  = NULL;
    pImage->enter_critsec           = dummy_enter_critsec;
    pImage->exit_critsec            = dummy_exit_critsec;
    pImage->tree_update_in_progress = false;
    pImage->format_only             = false;
    pImage->read_only               = false;
    pImage->num_updates             = 0;
    pImage->total_slots             = 0;
    pImage->free_slots              = 0;
    pImage->max_cluster_slots       = phys_clusterslotcount(pImage->pPS);
    WlfsAssert(phys_clusterslotcount(pImage->pPS) >= MIN_CLUSTER_SLOTS);

    /* Scan all device clusters looking for the root node */
    num_clusters = phys_clustercount(pImage->pPS);
do_over:
    for (scanc = 0; scanc < num_clusters; scanc++)
    {
        fdbool ret;
        fdbool stale;
        LogBlockCount spare_slots;
        Cluster spare_clusters;
        size_t logblocksize;
        ClusterType type;
        ClusterGeneration gen;
        ImageGeneration igen;

        pImage->total_slots += phys_clusterslotcount(pImage->pPS);

        ret = phys_readclusterheader(pImage->pPS, scanc, &spare_slots, &spare_clusters, &logblocksize, &type, &gen, &igen, &stale);

        if (!ret)
        {
            CHECK_TRUE(cl_add(&no_header_clusters, scanc, fake_generation++), fail);
            continue;
        }

        if (stale)
        {
            /* There was a cluster whose header information was inconsistent,
             * possibly due to a flash array geometry change. Don't attempt any
             * further manipulation of this image. */
            wlfs_dbprintf("wlfs_open: Found a cluster with incorrect geometry. Returning failure.\n");
            goto fail;
        }

        if (igen > the_image_generation)
        {
            the_image_generation = igen;
            geom_found           = false;

            cl_free(&pImage->all_data_clusters);
            cl_free(&pImage->all_dir_clusters);
            cl_free(&pImage->live_dir_clusters);
            cl_free(&pImage->dead_dir_clusters);
            cl_free(&pImage->open_data_clusters);
            cl_free(&pImage->closed_data_clusters);
            cl_free(&pImage->erased_clusters);
            cl_free(&no_header_clusters);
            cl_free(&old_clusters);

            pImage->all_data_clusters    = initcl;
            pImage->open_data_clusters   = initcl;
            pImage->closed_data_clusters = initcl;
            pImage->all_dir_clusters     = initcl;
            pImage->live_dir_clusters    = initcl;
            pImage->dead_dir_clusters    = initcl;
            pImage->erased_clusters      = initcl;
            no_header_clusters        = initcl;
            old_clusters              = initcl;

            pImage->total_slots = 0;
            pImage->igen        = the_image_generation;

            /* Start the loop over with our new-found image generation */
            goto do_over;
        }
        else if (igen < the_image_generation)
        {
            cl_add(&old_clusters, scanc, fake_generation++);
            continue;
        }

        if (type != ClusterTypeData && type != ClusterTypeDirectory && type != ClusterTypeErased)
        {
            wlfs_printf("wlfs_open: Unrecognized cluster type 0x%x found.\n", type);
            goto fail;
        }

        if (logblocksize != 512)
        {
            wlfs_printf("wlfs_open: Logical block sizes other than 512 not supported. Found %d\n", logblocksize);
            goto fail;
        }

        if (!geom_found)
        {
            pImage->logblocksize    = logblocksize;
            pImage->spare_slots     = spare_slots;
            pImage->spare_clusters  = spare_clusters;
            pImage->bad_block_slots = spare_clusters * phys_clusterslotcount(pImage->pPS);
            pImage->min_free_slots  = phys_clusterslotcount(pImage->pPS);
            geom_found           = true;
        }
        else
        {
            if (logblocksize != pImage->logblocksize)
            {
                wlfs_printf("wlfs_open: Image inconsistent. Claims logblocksize of both %d and %d\n", logblocksize, pImage->logblocksize);
                goto fail;
            }

            if (spare_slots != pImage->spare_slots)
            {
                wlfs_printf("wlfs_open: Image inconsistent. Claims spare_slots of both %llu and %llu\n", spare_slots, pImage->spare_slots);
                goto fail;
            }

            if (spare_clusters != pImage->spare_clusters)
            {
                wlfs_printf("wlfs_open: Image inconsistent. Claims spare_clusters of both %llu and %llu\n", spare_clusters, pImage->spare_clusters);
                goto fail;
            }
        }

        ret = phys_slotiserased(pImage->pPS, scanc, phys_clusterslotcount(pImage->pPS) - 1);

        if (ret)
        {
            /* We've potentially found the end of a log; this cluster is not
             * full.
             */
            if (type == ClusterTypeData)
                CHECK_TRUE(cl_add(&pImage->open_data_clusters, scanc, gen), fail);
        }
        else
        {
            if (type == ClusterTypeData)
                CHECK_TRUE(cl_add(&pImage->closed_data_clusters, scanc, gen), fail);
        }

        if (type == ClusterTypeData)
            CHECK_TRUE(cl_add(&pImage->all_data_clusters, scanc, gen), fail);
        else if (type == ClusterTypeDirectory)
            CHECK_TRUE(cl_add(&pImage->all_dir_clusters, scanc, gen), fail);
        else if (type == ClusterTypeErased)
            CHECK_TRUE(cl_add(&pImage->erased_clusters, scanc, gen), fail);

        if (type != ClusterTypeErased && phys_slotiserased(pImage->pPS, scanc, 0))
        {
            /* Nothing needs to be done here, but log a message. If we need to
             * do anything we'll cover it later when we find places for non-bad
             * no header clusters to live. */
            wlfs_dbprintf("Empty non-ClusterTypeErased cluster (%llu, %llu) of type %u found\n", scanc, gen, type);
        }
    }

    /* These clasification conditions must hold even if there's no valid image
     * here. */
    WlfsAssert(cl_count(&pImage->all_data_clusters) + cl_count(&pImage->all_dir_clusters) + cl_count(&pImage->erased_clusters) + cl_count(&no_header_clusters) + cl_count(&old_clusters) == phys_clustercount(pImage->pPS));
    WlfsAssert(cl_count(&pImage->open_data_clusters) + cl_count(&pImage->closed_data_clusters) == cl_count(&pImage->all_data_clusters));

    if (!geom_found)
        goto fail;

    {
        /* Update the physical layer's notion of the next generation numbers */
        ClusterGeneration dg, dirg, eg;

        CHECK_TRUE(cl_findnewest(&pImage->all_data_clusters, NULL, &dg), fail);
        CHECK_TRUE(cl_findnewest(&pImage->all_dir_clusters, NULL, &dirg), fail);
        CHECK_TRUE(cl_findnewest(&pImage->erased_clusters, NULL, &eg), fail);

        phys_setgenerations(pImage->pPS, dg + 1, dirg + 1, eg + 1);
    }

    pImage->free_cookies = ~0;
    CHECK_TRUE(wlfs_pool_init(&pImage->view_pool, "WlfsImageViews", pImage->logblocksize, WLFS_MAXIMUM_ALIGNMENT, MAX_VIEWS, false, false), fail);
    view_pool_inited = true;

    /* We've now collected information about all the clusters in the system.
     * We need to find the head of the current log segment by going
     * to the most recent non-emtpy open data cluster and scanning backwards
     * to find a valid slot with LBN 0 and LogBlockTypeDirectory. */
    if (!cl_findnewest(&pImage->closed_data_clusters, &mc, &mgen))
    {
        mc   = 0;
        mgen = 0;
    }

    /* See if the first open metadata cluster has the root node in it. */
    if (cl_findnext(&pImage->open_data_clusters, mgen, &omc, &omgen))
    {
        if (wlfs_find_latest_slot_for_lbn(pImage, omc, omgen, 0, 0, LogBlockTypeDirectory, &paddr, NULL))
            root_found = true;
    }

    if (!root_found)
    {
        if (!cl_findnewest(&pImage->all_data_clusters, &mc, &mgen))
            mc = mgen = 0;
    }

    /* If we didn't find it, keep looking backward through the closed metadata
     * clusters */
    while (!root_found)
    {
        if (wlfs_find_latest_slot_for_lbn(pImage, mc, mgen, 0, 0, LogBlockTypeDirectory, &paddr, NULL))
        {
            root_found = true;
            break;
        }

        if (!cl_findprev(&pImage->all_data_clusters, mgen, &mc, &mgen))
            break;
    }

    if (!root_found)
    {
        wlfs_printf("wlfs_open: Unable to locate mapping directory root.\n");
        goto fail;
    }

    /* We've now found our root node. Acquire a pSlotEntry of it. */
    CHECK_NON_NEG(phys_acquireslotview(pImage->pPS, paddr.clusterNumber, paddr.slotNumber, &pImage->rootview, &dummylbn, &dummytype, &pImage->rootviewcookie), fail);

    WlfsAssert(dummylbn == 0);
    WlfsAssert(dummytype == LogBlockTypeDirectory);

    pImage->rootnode = (const RootNode *) pImage->rootview;

    pImage->datalog.sync_point.clusterNumber = pImage->rootnode->sync_cluster;
    pImage->datalog.sync_point.g = pImage->rootnode->sync_generation;
    pImage->datalog.sync_point.slotNumber = pImage->rootnode->sync_slot;
    pImage->datalog.log_clusters = initcl;

    pImage->data_tree_head   = unpack_physaddr_from_dirent(pImage->rootnode->data_tree_head);
    pImage->data_tree_head.g = phys_clustergeneration(pImage->pPS, pImage->data_tree_head.clusterNumber);
    pImage->meta_tree_head   = unpack_physaddr_from_dirent(pImage->rootnode->meta_tree_head);
    pImage->meta_tree_head.g = phys_clustergeneration(pImage->pPS, pImage->meta_tree_head.clusterNumber);
    pImage->data_tree_depth  = pImage->rootnode->data_tree_depth;
    pImage->meta_tree_depth  = pImage->rootnode->meta_tree_depth;

    pImage->directory_slots = (pImage->rootnode->data_tree_nodes + pImage->rootnode->meta_tree_nodes) * phys_clusterslotcount(pImage->pPS) * 2;

    pImage->num_data_LBNs = pImage->total_slots - pImage->spare_slots - pImage->directory_slots - (pImage->rootnode->max_meta_LBN + 2) - pImage->bad_block_slots - pImage->min_free_slots;

    CHECK_NON_NULL(pImage->datalog.data_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeData)), fail);
    CHECK_NON_NULL(pImage->datalog.meta_lbn_set = bs_alloc(0, true, num_log_slots(pImage, LogBlockTypeMetadata)), fail);

    /* Compute the live and dead cluster sets. */
    {
        fdbool good_cluster;
        Cluster c;
        ClusterGeneration g;

        /* Initially mark all known directory clusters as dead. */
        for (good_cluster = cl_findoldest(&pImage->all_dir_clusters, &c, &g); good_cluster; good_cluster = cl_findnext(&pImage->all_dir_clusters, g, &c, &g))
            CHECK_TRUE(cl_add(&pImage->dead_dir_clusters, c, g), fail);

        /* Then traverse the directory trees to discover all live directory
         * clusters. */

        /* First do the data tree */
        CHECK_TRUE(wlfs_traverse_tree(pImage, pImage->data_tree_head, pImage->data_tree_depth, num_log_slots(pImage, LogBlockTypeData), wlfs_mark_dir_cluster_live), fail);

        /* Then the metadata tree */
        CHECK_TRUE(wlfs_traverse_tree(pImage, pImage->meta_tree_head, pImage->meta_tree_depth, num_log_slots(pImage, LogBlockTypeMetadata), wlfs_mark_dir_cluster_live), fail);

        /* Assert that what we've implemented is in fact a classification */
        WlfsAssert(cl_count(&pImage->live_dir_clusters) + cl_count(&pImage->dead_dir_clusters) == cl_count(&pImage->all_dir_clusters));
    }

    /* The current log starts at the sync point and continues until the last
     * open cluster */
    {
        Cluster c;
        ClusterGeneration g;

        g = pImage->datalog.sync_point.g;

        if (cl_find(&pImage->closed_data_clusters, g, &c) || cl_findnext(&pImage->closed_data_clusters, g, &c, &g))
        {
            while (cl_find(&pImage->closed_data_clusters, g, &c))
            {
                CHECK_TRUE(cl_add(&pImage->datalog.log_clusters, c, g), fail);

                if (!cl_findnext(&pImage->closed_data_clusters, g, &c, &g))
                    break;
            }
        }

        if (cl_find(&pImage->open_data_clusters, g, &c) || cl_findnext(&pImage->open_data_clusters, g, &c, &g))
        {
            while (cl_find(&pImage->open_data_clusters, g, &c))
            {
                CHECK_TRUE(cl_add(&pImage->datalog.log_clusters, c, g), fail);

                if (!cl_findnext(&pImage->open_data_clusters, g, &c, &g))
                    break;
            }
        }
    }

    pImage->cache_entries = DMAP_NODE_ENTRIES(pImage->pPS);

    while (pImage->cache_entries > phys_clusterslotcount(pImage->pPS))
    {
        if (initialize_translation(pImage, pImage->cache_entries) == 0)
            break;

        pImage->cache_entries /= 2;
    }

    if (pImage->cache_entries <= phys_clusterslotcount(pImage->pPS))
    {
        wlfs_printf("Insufficent memory available for translation cache\n");
        goto fail;
    }

    if (pImage->cache_entries < DMAP_NODE_ENTRIES(pImage->pPS))
        wlfs_dbprintf("Using %u instead of %u cache entries due to heap shortage.\n", (size_t) pImage->cache_entries, (size_t) DMAP_NODE_ENTRIES(pImage->pPS));

    /* Compute the current free slot count by scanning the outstanding data
     * log. We should also find the log head while we're at it.
     */
    {
        Cluster c;
        ClusterGeneration g;
        Slot s;
        Slot scan_slot;
        LBN scan_lbn;
        LogBlockType scan_type;

        CHECK_TRUE(cl_findnewest(&pImage->datalog.log_clusters, &c, &g), fail);

        /* We've iterated over all the log clusters. (c,g) is now the final
         * cluster in the log, and we need to count as free the slots
         * which have not yet been written */
        s = phys_clusterslotcount(pImage->pPS) - 1;

        while (phys_slotiserased(pImage->pPS, c, s))
        {
            if (!s)
                break;

            s--;
        }

        if (!phys_slotiserased(pImage->pPS, c, s))
            s++;

        pImage->datalog.head.clusterNumber = c;
        pImage->datalog.head.g = g;
        pImage->datalog.head.slotNumber = s;

        /* Figure out the set of lbns in the data log and metadata log */
        /* Since we're scanning forward we can also safely use this to prime the
         * translation cache. */
        {
            fdbool good_cluster;

            for (good_cluster = cl_findoldest(&pImage->datalog.log_clusters, &c, &g); good_cluster; good_cluster = cl_findnext(&pImage->datalog.log_clusters, g, &c, &g))
            {
                Slot start = 0;
                Slot end   = phys_clusterslotcount(pImage->pPS);

                if (c == pImage->datalog.sync_point.clusterNumber)
                    start = pImage->datalog.sync_point.slotNumber;

                if (c == pImage->datalog.head.clusterNumber)
                    end = pImage->datalog.head.slotNumber;

                for (scan_slot = start; scan_slot < end; scan_slot++)
                {
                    translation *trans;

                    if (!phys_checkslot(pImage->pPS, c, scan_slot, &scan_lbn, &scan_type, NULL))
                        continue;

                    /* Update the translation for this LBN */
                    trans = get_translation(pImage, scan_lbn, scan_type, true);
                    touch_translation(pImage, trans);
                    trans->location.clusterNumber = c;
                    trans->location.g = g;
                    trans->location.slotNumber = scan_slot;
                    trans->isValid      = true;

                    if (scan_type == LogBlockTypeData)
                        CHECK_NON_NEG(bs_add(pImage->datalog.data_lbn_set, scan_lbn), fail);
                    else if (scan_type == LogBlockTypeMetadata)
                        CHECK_NON_NEG(bs_add(pImage->datalog.meta_lbn_set, scan_lbn), fail);
                    pImage->datalog.length++;
                }
            }
        }
    }

    /* We now have everything in place that we need in order to do
     * logical-to-physical translation and read logical blocks. We can now read
     * in the bad block map. */

    {
        LBN lbn          = pImage->rootnode->bbm_start;
        const void *pSlotEntry = NULL, *viewcookie;
        const uint64_t *map;
        uint64_t entries;
        size_t idx;

        /* Read the bad block map header node. */
        CHECK_NON_NEG(wlfs_getSlotEntry(pImage, lbn, LogBlockTypeMetadata, &pSlotEntry, &viewcookie), fail);

        map = pSlotEntry;

        entries = 0;
        idx     = 0;

        while (lbn < (pImage->rootnode->bbm_start + pImage->rootnode->bbm_blocks))
        {
            Block thebadblock;
            Cluster thebadcluster;
            ClusterGeneration g;
            ImageGeneration ig;
            ClusterType type;

            if (idx == wlfs_logicalBlockSize(pImage) / sizeof(uint64_t))
            {
                if (lbn + 1 >= (pImage->rootnode->bbm_start + pImage->rootnode->bbm_blocks))
                    break;

                /* Release the pSlotEntry of the previous block */
                CHECK_NON_NEG(wlfs_releaseSlotEntry(pImage, lbn, LogBlockTypeMetadata, pSlotEntry, viewcookie), fail);

                lbn++;

                CHECK_NON_NEG(wlfs_getSlotEntry(pImage, lbn, LogBlockTypeMetadata, &pSlotEntry, &viewcookie), fail);

                map = pSlotEntry;
                idx = 0;
            }

            if (map[idx] == BBMAP_ENTRY_INVALID)
            {
                idx++;
                continue;
            }

            thebadblock = map[idx];

            if (phys_clusterforblock(pImage->pPS, thebadblock, &thebadcluster))
            {
                /* Make sure no bad clusters are in any of the cluster lists. */
                if (phys_readclusterheader(pImage->pPS, thebadcluster, NULL, NULL, NULL, &type, &g, &ig, NULL) && ig == the_image_generation)
                {
                    if (type == ClusterTypeData)
                    {
                        CHECK_TRUE(cl_remove(&pImage->all_data_clusters, g), fail);
                        CHECK_TRUE(cl_remove(&pImage->open_data_clusters, g), fail);
                        CHECK_TRUE(cl_remove(&pImage->closed_data_clusters, g), fail);
                        CHECK_TRUE(cl_remove(&pImage->datalog.log_clusters, g), fail);
                    }
                    else if (type == ClusterTypeDirectory)
                    {
                        CHECK_TRUE(cl_remove(&pImage->all_dir_clusters, g), fail);
                        CHECK_TRUE(cl_remove(&pImage->live_dir_clusters, g), fail);
                        CHECK_TRUE(cl_remove(&pImage->dead_dir_clusters, g), fail);
                    }
                    else if (type == ClusterTypeErased)
                        CHECK_TRUE(cl_remove(&pImage->erased_clusters, g), fail);
                }

                CHECK_NON_NEG(bs_add(pImage->bcm, thebadcluster), fail);
            }

            CHECK_NON_NEG(bs_add(pImage->bbm, thebadblock), fail);

            idx++;
            entries++;
        }

        pImage->next_bbm_index = entries;

        CHECK_NON_NEG(wlfs_releaseSlotEntry(pImage, lbn, LogBlockTypeMetadata, pSlotEntry, viewcookie), fail);
    }

    /* Iterate over the no-header clusters. If any of them are not in the bad
     * block list then reformat and reclasify them as appropriate.
     */
    {
        fdbool good_cluster;
        Cluster c;
        ClusterGeneration g;

        for (good_cluster = cl_findoldest(&no_header_clusters, &c, &g); good_cluster; good_cluster = cl_findnext(&no_header_clusters, g, &c, &g))
        {
            ClusterGeneration ng;

            if (bs_query(pImage->bcm, c))
                continue;

            if (cl_count(&pImage->open_data_clusters) == 0 && pImage->datalog.head.slotNumber == phys_clusterslotcount(pImage->pPS))
            {
                /* This cluster isn't bad and we are supposed to have an open
                 * data cluster at the head of the log, but we don't. Tack this
                 * onto the log. */
                phys_formatcluster(pImage->pPS, c, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, ClusterTypeData, pImage->igen, &ng);
                CHECK_TRUE(cl_add(&pImage->open_data_clusters, c, ng), fail);
                CHECK_TRUE(cl_add(&pImage->all_data_clusters, c, ng), fail);
                CHECK_TRUE(cl_add(&pImage->datalog.log_clusters, c, ng), fail);

                pImage->datalog.head.clusterNumber = c;
                pImage->datalog.head.g = ng;
                pImage->datalog.head.slotNumber = 0;

                continue;
            }

            /* We don't have anything special to do here, so format this
             * cluster as an erased cluster and place it into the erased cluster
             * pool. */
            phys_formatcluster(pImage->pPS, c, pImage->spare_slots, pImage->spare_clusters, pImage->logblocksize, ClusterTypeErased, pImage->igen, &ng);
            CHECK_TRUE(cl_add(&pImage->erased_clusters, c, ng), fail);
        }
    }

    /* Determine the free slot count */

    /* A valid image either has an open data cluster or has an erased cluster
     * we can use to create one. */
    if (cl_count(&pImage->open_data_clusters) + cl_count(&pImage->erased_clusters) == 0)
        goto fail;

    /* If we have no open data cluster at the end of the log rectify that
     * situation now. */
    if (cl_count(&pImage->open_data_clusters) == 0)
    {
        PhysAddr newcluster;
        wlfs_get_erased_cluster_no_gc(pImage, ClusterTypeData, &newcluster);

        CHECK_TRUE(cl_add(&pImage->datalog.log_clusters, newcluster.clusterNumber, newcluster.g), fail);
        CHECK_TRUE(cl_add(&pImage->open_data_clusters, newcluster.clusterNumber, newcluster.g), fail);
        CHECK_TRUE(cl_add(&pImage->all_data_clusters, newcluster.clusterNumber, newcluster.g), fail);

        WlfsAssert(newcluster.slotNumber == 0);
        pImage->datalog.head = newcluster;
    }

    /* There must be at most 1 open data cluster. For the purposes of free slot
     * computation, assume there is always exactly one such cluster to cover
     * corner cases that can arise due to unexpected shutdown. */
    if (cl_count(&pImage->open_data_clusters) != 1)
        goto fail;

    pImage->free_slots = (cl_count(&pImage->erased_clusters) + cl_count(&pImage->open_data_clusters)) * phys_clusterslotcount(pImage->pPS);
    pImage->free_slots -= (pImage->bad_block_slots - bs_count(pImage->bcm) * phys_clusterslotcount(pImage->pPS));
    pImage->free_slots -= pImage->datalog.head.slotNumber;

    if (bs_count(pImage->bcm) * phys_clusterslotcount(pImage->pPS) > pImage->bad_block_slots)
    {
        /* If there are more bad clusters than we have space for, this isn't
         * really a valid image. */
        goto fail;
    }

    /* Now that we've set up the full translation machinery, discard our
     * direct physical pSlotEntry of the root and trade it for a logical pSlotEntry */
    CHECK_NON_NEG(phys_releaseslotview(pImage->pPS, paddr.clusterNumber, paddr.slotNumber, pImage->rootview, 0, LogBlockTypeDirectory, pImage->rootviewcookie, false), fail);

    pImage->rootnode        = NULL;
    root_view_is_logical = true;

    CHECK_NON_NEG(wlfs_getSlotEntry(pImage, 0, LogBlockTypeDirectory, &pImage->rootview, &pImage->rootviewcookie), fail);

    pImage->rootnode = (const RootNode *) pImage->rootview;

    /* Ensure that the ECP is in good shape. */
    wlfs_replenish_ecp(pImage);

    /* Handle any deferred operations (BBM updates, etc.) */
    wlfs_apply_deferred_updates(pImage);

    wlfs_dbprintf("wlfs_open summary:\n"
                  "\ttotal_slots = %llu\n"
                  "\tspare_slots     = %llu\n"
                  "\tdirectory_slots = %llu\n"
                  "\tbad_block_slots = %llu\n"
                  "\tmin_free_slots  = %llu\n"
                  "\tmax_meta_LBN    = %llu\n"
                  "\tmax_data_LBN    = %llu\n",
                  pImage->total_slots, pImage->spare_slots, pImage->directory_slots, pImage->bad_block_slots, pImage->min_free_slots, pImage->rootnode->max_meta_LBN, num_log_slots(pImage, LogBlockTypeData) - 1);

    return pImage;

fail:
    if (!pImage)
        return NULL;

    if (pImage->rootnode)
    {
        if (root_view_is_logical)
            wlfs_releaseSlotEntry(pImage, 0, LogBlockTypeDirectory, pImage->rootview, pImage->rootviewcookie);
        else
            phys_releaseslotview(pImage->pPS, paddr.clusterNumber, paddr.slotNumber, pImage->rootview, 0, LogBlockTypeDirectory, pImage->rootviewcookie, false);
    }

    cl_free(&pImage->all_data_clusters);
    cl_free(&pImage->open_data_clusters);
    cl_free(&pImage->closed_data_clusters);
    cl_free(&pImage->all_dir_clusters);
    cl_free(&pImage->erased_clusters);
    cl_free(&pImage->datalog.log_clusters);

    if (view_pool_inited)
        wlfs_pool_destroy(&pImage->view_pool);

    if (pImage->pPS)
        phys_freephys(pImage->pPS);

    if (pImage->datalog.data_lbn_set)
        bs_free(pImage->datalog.data_lbn_set);

    if (pImage->datalog.meta_lbn_set)
        bs_free(pImage->datalog.meta_lbn_set);

    if (pImage->bcm)
        bs_free(pImage->bcm);

    if (pImage->bbm)
        bs_free(pImage->bbm);

    if (pImage)
        wlfs_pool_free(&wlfs_image_pool, pImage);

    return NULL;
}

LBN wlfs_numsectors(WlfsImage *pImage)
{
    return num_log_slots(pImage, LogBlockTypeData);
}

ssize_t wlfs_readblock(WlfsImage *pImage, void *buf, LBN devblock)
{
    const void *bview;
    ssize_t len;
    const void *cookie;
    int cs_status;

    len = wlfs_getSlotEntry(pImage, devblock, LogBlockTypeData, &bview, &cookie);

    if (len < 0)
        return len;

    ENTER_CRITICAL_SECTION(pImage);
    memcpy(buf, bview, len);
    EXIT_CRITICAL_SECTION(pImage, &cs_status);

    wlfs_releaseSlotEntry(pImage, devblock, LogBlockTypeData, bview, cookie);

    if (cs_status != 0)
        return -1;
    else
        return len;
}

ssize_t wlfs_writeblock(WlfsImage *pImage, const void *buf, LBN devblock)
{
    fdbool ret    = false;
    int cs_status = 0;
    void *tmpbuf;

    /* Allocate a temporary buffer to make dealing with critical section
     * breaking easier. */
    tmpbuf = alloc_slotBuffer(pImage);
    WlfsAssert(tmpbuf != NULL);

    ENTER_CRITICAL_SECTION(pImage);
    memcpy(tmpbuf, buf, wlfs_logicalBlockSize(pImage));
    EXIT_CRITICAL_SECTION(pImage, &cs_status);

    if (cs_status == 0)
    {
        /*if (!wlfs_comparelogblock(pImage, buf, devblock, LogBlockTypeData))*/
        ret = wlfs_append_to_log(pImage, NULL, NULL, buf, LogBlockTypeData, devblock, false);

        /*else
            ret = true;*/
    }
    else
        ret = false;

    free_slotBuffer(pImage, tmpbuf);

    /* Handle any deferred operations (BBM updates, etc.) */
    wlfs_apply_deferred_updates(pImage);

    if (ret)
        return wlfs_logicalBlockSize(pImage);
    else
        return -1;
}

ssize_t wlfs_verifyblock(WlfsImage *pImage, const void *buf, LBN devblock)
{
    /* Bounds-check */
    if (!wlfs_isValidLogicalBlock(pImage, devblock, LogBlockTypeData))
    {
        errno = EINVAL;

        return -1;
    }

    /* Just an adapter function around wlfs_compareblock which gives
     * read()/write()-type return value */
    if (wlfs_isLogicalBlockDataEqual(pImage, buf, devblock, LogBlockTypeData) == true)
        return 0;
    else
        return -1;
}

/* Critical section handling */
void wlfs_set_cookie(WlfsImage *pImage, void *cookie)
{
    pImage->cookie = cookie;
}

void wlfs_set_critsec_functions(WlfsImage *pImage, int (*enter_critsec)(void *), void (*exit_critsec)(void *))
{
    pImage->enter_critsec = enter_critsec;
    pImage->exit_critsec  = exit_critsec;
}

void wlfs_break_critsec(WlfsImage *pImage)
{
    longjmp(pImage->critsec_env, 1);
}

/* Self tests */
int wlfs_runselftests(int vigor)
{
#if defined(WLFS_BUILD_SELFTESTS)
    if (!cl_test(vigor))
        return 0;

    if (!bs_test(vigor))
        return 0;

    if (!wlfs_ecc_test(vigor))
        return 0;

#endif /* defined(WLFS_BUILD_SELFTESTS) */

    return 1;
}


