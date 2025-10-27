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

static PhysAddr wlfs_format_alloc_cluster(WlfsImage *dev, ClusterType type);
static PhysAddr wlfs_format_alloc_slot(WlfsImage *dev, LogBlockType type);
static WlfsImage *wlfs_open_for_formatting(PhysicalStorage *psl, BlockSet bbm, BlockSet bcm, Cluster log_start, Cluster num_log_clusters, Cluster directory_start, Cluster num_directory_clusters, size_t data_tree_depth, size_t meta_tree_depth);

static PhysAddr wlfs_format_alloc_cluster(WlfsImage *dev, ClusterType type)
{
    PhysAddr ret;

    WlfsAssert(type == ClusterTypeDirectory);

    /* This is not at all an appropriate run-time allocation implementation,
     * so don't even let us try. */
    WlfsAssert(dev->format_only);

    ret = dev->format_data.directory_head;

    while (bs_query(dev->bcm, ret.c))
        ret.c++;

    dev->format_data.directory_head.g++;
    dev->format_data.directory_head.c++;

    while (bs_query(dev->bcm, dev->format_data.directory_head.c))
        dev->format_data.directory_head.c++;

    if (dev->format_data.directory_head.g == dev->format_data.directory_head.g + dev->format_data.directory_numclusters)
    {
        /* This can never happen because we already should have ensured enough
         * space was available. */
        WlfsAssert(false);
    }

    WlfsAssert(dev->format_data.directory_head.g > ret.g && dev->format_data.directory_head.c > ret.c && dev->format_data.directory_head.s == ret.s && ret.s == 0);

    return ret;
}

static PhysAddr wlfs_format_alloc_slot(WlfsImage *dev, LogBlockType type)
{
    PhysAddr ret;
    Slot slots_per_cluster;

    WlfsAssert(type == LogBlockTypeMetadata || type == LogBlockTypeDirectory);

    /* This is not at all an appropriate run-time allocation implementation,
     * so don't even let us try. */
    WlfsAssert(dev->format_only);

    ret = dev->format_data.log_head;

    while (bs_query(dev->bcm, ret.c))
        ret.c++;

    slots_per_cluster = phys_clusterslotcount(dev->psl);
    dev->format_data.log_head.s++;

    if (dev->format_data.log_head.s == slots_per_cluster - 1)
    {
        dev->format_data.log_head.s = 0;
        dev->format_data.log_head.c++;
        dev->format_data.log_head.g++;
    }

    while (bs_query(dev->bcm, dev->format_data.log_head.c))
        dev->format_data.log_head.c++;

    if (dev->format_data.log_head.g == dev->format_data.log_start.g + dev->format_data.log_numclusters)
    {
        /* This can never happen because we already should have ensured enough
         * space was available. */
        WlfsAssert(false);
    }

    WlfsAssert(dev->format_data.log_head.g > ret.g || dev->format_data.log_head.c > ret.c || dev->format_data.log_head.s > ret.s);

    return ret;
}

static WlfsImage *wlfs_open_for_formatting(PhysicalStorage *psl, BlockSet bbm, BlockSet bcm, Cluster log_start, Cluster num_log_clusters, Cluster directory_start, Cluster num_directory_clusters, size_t data_tree_depth, size_t meta_tree_depth)
{
    WlfsImage *dev;
    size_t logblocksize;
    LogBlockCount spare_slots;
    Cluster spare_clusters;
    ClusterType ct;
    ClusterGeneration cg;
    ImageGeneration ig;

    dev = wlfs_pool_alloc(&wlfs_image_pool);

    dev->psl = psl;
    dev->bbm = bbm;
    dev->bcm = bcm;

    dev->format_only = true;

    phys_readclusterheader(psl, directory_start, &spare_slots, &spare_clusters, &logblocksize, &ct, &cg, &ig, NULL);
    WlfsAssert(ct == ClusterTypeDirectory);

    dev->igen = ig;

    dev->free_cookies = ~0;
    wlfs_pool_init(&dev->view_pool, "WlfsImageView", logblocksize, WLFS_MAXIMUM_ALIGNMENT, MAX_VIEWS, false, false);

    dev->format_data.log_start.c     = log_start;
    dev->format_data.log_start.g     = 0;
    dev->format_data.log_start.s     = 0;
    dev->format_data.log_head        = dev->format_data.log_start;
    dev->format_data.log_numclusters = num_log_clusters;

    dev->format_data.directory_start.c     = directory_start;
    dev->format_data.directory_start.g     = 0;
    dev->format_data.directory_start.s     = 0;
    dev->format_data.directory_head        = dev->format_data.directory_start;
    dev->format_data.directory_numclusters = num_directory_clusters;

    return dev;
}

static void compute_metadata_size(PhysicalStorage *psl, LogBlockCount spareslots, Block spareblocks, LBN *max_meta_lbn, size_t *data_levels, size_t *meta_levels, LogBlockCount *dir_slots_needed, LogBlockCount *meta_slots_needed)
{
    Block max_bad_blocks;
    LogBlockCount numslots;
    LogBlockCount data_directory_blocks = 0;
    LogBlockCount meta_directory_blocks = 0;
    LogBlockCount blocks_at_level       = 0;

    /* We need enough bad block map entries for all the blocks in spareblocks
     * slots to end up going bad. */
    max_bad_blocks = spareblocks;
    *max_meta_lbn  = BBMAP_NODES(max_bad_blocks) - 1;

    *data_levels    = 0;
    numslots        = phys_totalslotcount(psl) - spareslots - phys_clusterslotcount(psl) * spareblocks;
    blocks_at_level = numslots;

    while (blocks_at_level > 1)
    {
        blocks_at_level = DMAP_NODES(psl, blocks_at_level);
        data_directory_blocks += blocks_at_level;
        (*data_levels)++;
    }

    /* Now figure out how many tree nodes we'll need to describe the bad block
     * map logical blocks and the root node.
     */
    *meta_levels    = 0;
    blocks_at_level = *max_meta_lbn + 1;

    if (blocks_at_level == 1)
        (*meta_levels)++;

    while (blocks_at_level > 1)
    {
        blocks_at_level = DMAP_NODES(psl, blocks_at_level);
        meta_directory_blocks += blocks_at_level;
        (*meta_levels)++;
    }

    *meta_slots_needed = *max_meta_lbn + 1;
    *dir_slots_needed  = (data_directory_blocks + meta_directory_blocks + sz_max(*data_levels, *meta_levels)) * phys_clusterslotcount(psl);
}

/* Returns 0 on success, -1 on failure */
int wlfs_format(FlashDevice *flash, LBN spareslots, uint_least64_t spareblocks, BlockSet known_bad_blocks)
{
    PhysicalStorage *psl;
    Cluster num_clusters;
    Cluster c;
    LogBlockCount num_slots;
    BlockSet bbm;
    BlockSet bcm;
    ClusterType current_cluster_type = ClusterTypeDirectory;
    LogBlockCount num_dir_slots_needed;
    LogBlockCount num_dir_slots_formatted    = 0;
    LogBlockCount num_data_slots_needed      = 0;
    LogBlockCount num_data_slots_formatted   = 0;
    LogBlockCount num_erased_slots_formatted = 0;
    LBN max_metadata_LBN;
    Cluster first_good_dir_cluster    = 0;
    Cluster first_good_erased_cluster = 0;
    Cluster first_good_data_cluster   = 0;
    Cluster num_dir_clusters          = 0;
    Cluster num_data_clusters         = 0;
    size_t header_numspares;
    size_t data_levels, meta_levels;
    ImageGeneration igen = 0;
    fdbool found_igen    = false;

    wlfs_ecc_init();

    bbm = bs_alloc(0, true, wlfs2_flash_num_blocks(flash) - 1);
    bcm = bs_alloc(0, true, wlfs2_flash_num_blocks(flash) - 1);

    psl = phys_makephys(flash, MIN_CLUSTER_SLOTS, bbm, bcm);

    if (psl == NULL)
    {
        wlfs_printf("Error: Unable to initialize physical storage layer.\n");

        return -1;
    }

    num_slots = phys_totalslotcount(psl);

    if (spareslots == ~0)
        spareslots = num_slots / 16;

    /* Potentially adjust maximum value downward now that we know how many
     * clusters there actually are. */
    bs_setmaxvalue(bcm, phys_clustercount(psl));

    /* Compute the best-known bad block map and bad cluster map */
    {
        WlfsImage *old_image = NULL;

        if (!known_bad_blocks)
        {
            old_image = wlfs_open(flash, ~(size_t) 0);

            if (old_image)
            {
                known_bad_blocks = old_image->bbm;
                WlfsAssert(known_bad_blocks != NULL);
            }
            else
            {
                phys_performbadblockscan(psl);
                WlfsAssert(known_bad_blocks == NULL);
            }
        }

        if (known_bad_blocks)
        {
            Block badb;
            Block i;
            BlockSetIterator iter = BSITERATOR_INIT;

            /* Compose the bad block map and bad cluster map from the input BBM */
            for (i = 0; i < bs_count(known_bad_blocks); i++)
            {
                Cluster badc;

                badb = bs_iterate(known_bad_blocks, &iter);

                bs_add(bbm, badb);

                if (phys_clusterforblock(psl, badb, &badc))
                    bs_add(bcm, badc);
            }
        }

        if (old_image)
        {
            known_bad_blocks = NULL;
            wlfs_close(old_image);
        }
    }

    /* In the header we want numspares to be the original numspares count plus
     * the number of slots lost to blocks we know to be bad. The true spare
     * count at any time is the initial spare count from the header minus the
     * number of slots lost to the current bad block list. So if we discover
     * more bad slots during our formatting the effective spare count will be
     * reduced but the format will be self-consistent.
     */
    header_numspares = spareslots;

    if (spareblocks == ~0)
    {
        /* If we haven't been specifically asked for a quantity of bad blocks to
         * tolerate, make the total twice the initial amount */
        spareblocks = 2 * bs_count(bbm);
    }

    num_clusters = phys_clustercount(psl);
    compute_metadata_size(psl, spareslots, spareblocks, &max_metadata_LBN, &data_levels, &meta_levels, &num_dir_slots_needed, &num_data_slots_needed);

    /* Determine the maximum image generation in the flash, so we can use a
     * larger one. */
    for (c = 0; c < num_clusters; c++)
    {
        ImageGeneration this_cluster_igen;

        if (!phys_readclusterheader(psl, c, NULL, NULL, NULL, NULL, NULL, &this_cluster_igen, NULL))
            continue;

        if (!found_igen)
        {
            found_igen = true;
            igen       = this_cluster_igen;
        }
        else if (this_cluster_igen > igen)
            igen = this_cluster_igen;
    }

    if (found_igen)
        igen++;

    /* igen == 0 iff we didn't find a generation at all */
    WlfsAssert(found_igen || igen == 0);
    WlfsAssert(igen != 0 || !found_igen);

    /* Format the flash sectors, accumulating bad block information as we go */
    for (c = 0; c < num_clusters; c++)
    {
        LogBlockCount formattedslots;

        formattedslots = phys_formatcluster(psl, c, header_numspares, spareblocks, 512, current_cluster_type, igen, NULL);

        if (first_good_dir_cluster == c && ((current_cluster_type == ClusterTypeDirectory && !formattedslots) || current_cluster_type != ClusterTypeDirectory))
            first_good_dir_cluster++;

        if (first_good_erased_cluster == c && ((current_cluster_type == ClusterTypeErased && !formattedslots) || current_cluster_type != ClusterTypeErased))
            first_good_erased_cluster++;

        if (first_good_data_cluster == c && ((current_cluster_type == ClusterTypeData && !formattedslots) || current_cluster_type != ClusterTypeData))
            first_good_data_cluster++;

        if (formattedslots != 0)
        {
            if (current_cluster_type == ClusterTypeDirectory)
            {
                num_dir_clusters++;
                num_dir_slots_formatted += formattedslots;
            }
            else if (current_cluster_type == ClusterTypeData)
            {
                num_data_clusters++;
                num_data_slots_formatted += formattedslots;
            }
            else
            {
                WlfsAssert(current_cluster_type == ClusterTypeErased);
                num_erased_slots_formatted += formattedslots;
            }
        }

        if (num_dir_slots_formatted < num_dir_slots_needed)
            current_cluster_type = ClusterTypeDirectory;
        else if (num_data_slots_formatted < num_data_slots_needed)
            current_cluster_type = ClusterTypeData;
        else
            current_cluster_type = ClusterTypeErased;
    }

    WlfsAssert(spareslots >= header_numspares);

    if (bs_count(bcm) > spareblocks)
    {
        wlfs_printf("Error: Too many bad blocks for the requested spare block count.\n");

        return -1;
    }

    if (num_slots < spareslots)
    {
        wlfs_printf("Error: Too many bad blocks for the requested spare slot count.\n");

        return -1;
    }

    /* Now that we've formatted the flash, we need to lay down an initial
     * directory mapping tree and an initial bad block map. */

    {
        uint64_t map[BBMAP_NODE_ENTRIES] = { 0 };
        Block num_bb                     = bs_count(bbm);
        LogBlockCount max_data_slots;
        WlfsImage *dev;
        RootNode root;
        PhysAddr rootaddr;
        Cluster data_tree_nodes = 0, meta_tree_nodes = 0;

        /* First write out the initial mapping directory as follows:
         * * Write the full tree top-down, since we can then use flash to help us
         * know where things are. At each interior node look in its parent node
         * to find where we ought to place this interior node, allocate space
         * for all the child nodes and then write out the interior node.
         */
        dev = wlfs_open_for_formatting(psl, bbm, bcm, first_good_data_cluster, num_data_clusters, first_good_dir_cluster, num_dir_clusters, data_levels, meta_levels);

        max_data_slots = phys_totalslotcount(psl) - spareslots - phys_clusterslotcount(psl) * spareblocks - num_data_slots_needed - phys_clusterslotcount(psl) - 1 - num_dir_slots_needed;

        {
            size_t level;
            LogBlockCount nodes_at_level, nodes_at_next_level;
            LogBlockCount pages_at_level;
            LBN curpage;
            LBN i;

            dev->data_tree_head  = wlfs_format_alloc_cluster(dev, ClusterTypeDirectory);
            dev->data_tree_depth = data_levels;
            dev->meta_tree_depth = meta_levels;

            nodes_at_level = 1;

            for (level = 0; level < data_levels; level++)
            {
                nodes_at_level      = max_data_slots;
                nodes_at_next_level = 0;

                for (i = data_levels; i > level; i--)
                {
                    nodes_at_next_level = nodes_at_level;
                    nodes_at_level      = DMAP_NODES(dev->psl, nodes_at_level);
                }

                WlfsAssert(nodes_at_next_level > 0);
                WlfsAssert(nodes_at_level > 0);
                pages_at_level = nodes_at_level * phys_clusterslotcount(dev->psl);
                data_tree_nodes += nodes_at_level;

                for (curpage = 0; curpage < pages_at_level; curpage++)
                {
                    PhysAddr curphys;

                    wlfs_lookup_translation_node(dev, curpage * DMAP_SLOT_ENTRIES * exponentiate(DMAP_NODE_ENTRIES(dev->psl), (data_levels - level - 1)), LogBlockTypeData, &curphys, NULL, NULL, NULL, 0, NULL);

                    if (level == data_levels - 1)
                    {
                        for (i = 0; i < DIM(map); i++)
                            map[i] = ~0;
                    }
                    else
                    {
                        for (i = 0; i < DIM(map); i++)
                        {
                            if (curpage * DIM(map) + i >= nodes_at_next_level)
                                map[i] = ~0;
                            else
                            {
                                PhysAddr child;

                                child  = wlfs_format_alloc_cluster(dev, ClusterTypeDirectory);
                                map[i] = pack_physaddr_for_dirent(child);
                            }
                        }
                    }

                    /* Write out the node. */
                    phys_writeslot(dev->psl, curphys.c, curphys.s, map, ~0ull, LogBlockTypeNotALogBlock);
                }
            }

            dev->meta_tree_head = wlfs_format_alloc_cluster(dev, ClusterTypeDirectory);

            nodes_at_level = 1;

            for (level = 0; level < meta_levels; level++)
            {
                nodes_at_level      = max_metadata_LBN + 1;
                nodes_at_next_level = 0;

                for (i = meta_levels; i > level; i--)
                {
                    nodes_at_next_level = nodes_at_level;
                    nodes_at_level      = DMAP_NODES(dev->psl, nodes_at_level);
                }

                WlfsAssert(nodes_at_next_level > 0);
                WlfsAssert(nodes_at_level > 0);
                pages_at_level = nodes_at_level * phys_clusterslotcount(dev->psl);
                meta_tree_nodes += nodes_at_level;

                for (curpage = 0; curpage < pages_at_level; curpage++)
                {
                    PhysAddr curphys;

                    wlfs_lookup_translation_node(dev, curpage * DMAP_SLOT_ENTRIES * exponentiate(DMAP_NODE_ENTRIES(dev->psl), (meta_levels - level - 1)), LogBlockTypeMetadata, &curphys, NULL, NULL, NULL, 0, NULL);

                    if (level == meta_levels - 1)
                    {
                        /* Don't allocate space for the bad block map here. Just
                         * write it into the metadata log later */
                        for (i = 0; i < DIM(map); i++)
                            map[i] = ~0;
                    }
                    else
                    {
                        for (i = 0; i < DIM(map); i++)
                        {
                            if (curpage * DIM(map) + i >= nodes_at_next_level)
                                map[i] = ~0;
                            else
                            {
                                PhysAddr child;

                                child  = wlfs_format_alloc_cluster(dev, ClusterTypeDirectory);
                                map[i] = pack_physaddr_for_dirent(child);
                            }
                        }
                    }

                    /* Write out the node. */
                    phys_writeslot(dev->psl, curphys.c, curphys.s, map, ~0ull, LogBlockTypeNotALogBlock);
                }
            }
        }

        /* Then write out the initial bad block map placing the BBM data in the
         * slots allocated for it while writing out the mapping directory above
         */
        {
            LBN lbn               = 0;
            BlockSetIterator iter = BSITERATOR_INIT;
            unsigned int entry    = 0;
            Block i;

            for (i = 0; i < BBMAP_NODE_ENTRIES; i++)
                map[i] = BBMAP_ENTRY_INVALID;

            for (i = 0; i < num_bb; i++)
            {
                map[entry++] = bs_iterate(bbm, &iter);

                if (entry == DIM(map) || i == (num_bb - 1))
                {
                    PhysAddr paddr;

                    paddr = wlfs_format_alloc_slot(dev, LogBlockTypeMetadata);
                    phys_writeslot(dev->psl, paddr.c, paddr.s, map, lbn, LogBlockTypeMetadata);
                    lbn++;

                    for (entry = 0; entry < DIM(map); entry++)
                        map[entry] = BBMAP_ENTRY_INVALID;

                    entry = 0;
                }
            }

            for (i = 0; i < BBMAP_NODE_ENTRIES; i++)
                map[i] = BBMAP_ENTRY_INVALID;

            while (lbn <= max_metadata_LBN)
            {
                PhysAddr paddr;

                paddr = wlfs_format_alloc_slot(dev, LogBlockTypeMetadata);
                phys_writeslot(dev->psl, paddr.c, paddr.s, map, lbn, LogBlockTypeMetadata);
                lbn++;
            }
        }

        /* Finally, write out directory LBN 0 to complete the formatting
         * operation. */
        {
            int i;
            ClusterGeneration sync_generation;

            WlfsAssert(sizeof(root) == 512);

            rootaddr = wlfs_format_alloc_slot(dev, LogBlockTypeDirectory);

            phys_readclusterheader(psl, first_good_data_cluster, NULL, NULL, NULL, NULL, &sync_generation, NULL, NULL);
            root.sync_cluster    = first_good_data_cluster;
            root.sync_generation = sync_generation;
            root.sync_slot       = 0;

            for (i = 0; i < DIM(root.reserved); i++)
                root.reserved[i] = 0;

            for (i = 0; i < DIM(root.reserved2); i++)
                root.reserved2[i] = 0;

            root.data_tree_head  = pack_physaddr_for_dirent(dev->data_tree_head);
            root.meta_tree_head  = pack_physaddr_for_dirent(dev->meta_tree_head);
            root.data_tree_depth = data_levels;
            root.meta_tree_depth = meta_levels;
            root.data_tree_nodes = data_tree_nodes;
            root.meta_tree_nodes = meta_tree_nodes;

            root.max_meta_LBN = max_metadata_LBN;
            root.bbm_start    = 0;
            root.bbm_blocks   = max_metadata_LBN + 1;

            phys_writeslot(dev->psl, rootaddr.c, rootaddr.s, &root, 0, LogBlockTypeDirectory);
        }

        /* Then close our temporary image structure */
        wlfs_close(dev);
    }


    phys_freephys(psl);

    bs_free(bbm);

    return 0;
}


