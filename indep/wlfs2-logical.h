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

#ifndef I_WLFS2_LOGICAL_H_
#define I_WLFS2_LOGICAL_H_

#include <limits.h>
#include <setjmp.h>

#include "flash_chip.h"
#include "wlfs2-physical.h"
#include "wlfs2-clusterlist.h"
#include "wlfs2-memory.h"
#include "wlfs_splay.h"

#define MIN_CLUSTER_SLOTS	31

/* This is motivated by the fact that at the smallest supported cluster size of
 * 16KB, the directory tree has degree 1984. (1984 ** 5) > (2 ** 48) and we
 * are limited to supporting 48-bit cluster numbers so the tree cannot possibly
 * be more than five levels deep */
#define MAX_TREE_DEPTH		5

#ifndef MAX_UPDATES
# define MAX_UPDATES		64
#endif

#define DMAP_NODE_ENTRY_SIZE	8
#define DMAP_SLOT_ENTRIES	(512/8)
#define DMAP_NODE_ENTRIES(p)	(DMAP_SLOT_ENTRIES*phys_clusterslotcount(p))
#define BBMAP_NODE_ENTRY_SIZE	8
#define BBMAP_NODE_ENTRIES	(512/BBMAP_NODE_ENTRY_SIZE)

#define DMAP_NODES(p, n)	(((n) + DMAP_NODE_ENTRIES(p) -1) / DMAP_NODE_ENTRIES(p))
#define BBMAP_NODES(n)		(((n) + BBMAP_NODE_ENTRIES -1) / BBMAP_NODE_ENTRIES)

#define BBMAP_ENTRY_INVALID	(~(uint64_t)0)

struct logview_cookie_struct {
    fdbool		 we_alloced;
    fdbool		 has_phys_view;
    Cluster		 cluster;
    Slot		 slot;
    ClusterGeneration	 gen;
    const void		*phys_payload;
    LBN			 phys_meta;
    LogBlockType	 phys_type;
    const void		*physview_cookie;
};

#define MAX_VIEWS	(sizeof(unsigned long) * CHAR_BIT)

typedef struct {
    ClusterGeneration	g;
    Cluster		clusterNumber : 48;
    Slot		slotNumber : 16;
} PhysAddr;

typedef struct root_node_struct RootNode;

struct root_node_struct {
    uint64_t	sync_cluster;
    uint64_t	sync_generation;
    uint16_t	sync_slot;
    uint16_t	reserved[3];
    
    uint64_t	data_tree_head;
    uint64_t	meta_tree_head;
    uint64_t	data_tree_nodes;
    uint64_t	meta_tree_nodes;
    uint32_t	data_tree_depth;
    uint32_t	meta_tree_depth;

    uint64_t	max_meta_LBN;
    uint64_t	bbm_start;
    uint64_t	bbm_blocks;

    uint64_t	reserved2[64 - 11];
};

typedef struct outstanding_log_struct {
    PhysAddr		sync_point;
    PhysAddr		head;
    LogBlockCount	length;
    ClusterList		log_clusters;
    BlockSet		data_lbn_set;
    BlockSet		meta_lbn_set;
} Log;

struct logical_address_struct {
    LBN		 lbn;
    LogBlockType type;
};

struct deferred_update_struct {
    struct logical_address_struct	laddr;
    size_t				offset;
    uint64_t				value;
    fdbool				valid : 1;
};

typedef struct translation_struct {
    struct logical_address_struct logaddr;
    fdbool	 isValid       : 1;
    fdbool	 entry_valid : 1;
    PhysAddr	 location;

    struct translation_struct *lru_next;
    struct translation_struct *lru_prev;
    
    struct translation_struct *SplayLeft;
    struct translation_struct *SplayRight;
    struct translation_struct *SplayUp;
} translation;

struct WlfsImageStruct {
    FlashDevice		*flash;
    PhysicalStorage	*psl;
    ImageGeneration	 igen;

    size_t		 logblocksize;

    fdbool		 tree_update_in_progress : 1;
    fdbool		 read_only               : 1;
    fdbool		 format_only             : 1;
    struct {
	PhysAddr log_start;
	PhysAddr log_head;
	Cluster  log_numclusters;
	PhysAddr directory_start;
	PhysAddr directory_head;
	Cluster  directory_numclusters;
    }			 format_data;

    /* Space accounting */
    LogBlockCount	 spare_slots;
    LogBlockCount	 max_cluster_slots;
    LogBlockCount	 directory_slots;
    LogBlockCount	 total_slots;
    LogBlockCount	 free_slots;
    LogBlockCount	 bad_block_slots;
    LogBlockCount	 min_free_slots;
    Cluster		 spare_clusters;
    LogBlockCount	 num_data_LBNs;

    ClusterList		 all_data_clusters;
    ClusterList		 all_dir_clusters;
    ClusterList		 live_dir_clusters;
    ClusterList		 dead_dir_clusters;
    ClusterList		 open_data_clusters;
    ClusterList		 closed_data_clusters;
    ClusterList		 erased_clusters;

    Log			 datalog;
    
    /* Bad block/cluster info */
    BlockSet		 bbm;	/* Bad block map */
    BlockSet		 bcm;	/* Bad cluster map */
    Block		 next_bbm_index;

    struct deferred_update_struct update_list[MAX_UPDATES];
    size_t		 num_updates;

    /* Translation information */
    PhysAddr		 data_tree_head;
    PhysAddr		 meta_tree_head;
    size_t		 data_tree_depth;
    size_t		 meta_tree_depth;

    const void 		*rootview;
    const void		*rootviewcookie;
    const RootNode	*rootnode;

    size_t		 cache_entries;
    translation		*translation_cache;
    struct SplayStruct	 translation_splay;
    translation		*lru_head;
    translation		*lru_tail;

    /* View buffer storage */
    wlfs_pool		 view_pool;

    unsigned long	 free_cookies;
    struct logview_cookie_struct view_cookies[MAX_VIEWS];

    /* Critical section management */
    jmp_buf		 critsec_env;
    void		*cookie;
    int			(*enter_critsec)(void *);
    void		(*exit_critsec)(void *);
};

static INLINE uint64_t pack_physaddr_for_dirent(PhysAddr pa)
{
    uint64_t ppa;

    if ((Cluster)(~pa.clusterNumber) == 0 && (Slot)(~pa.slotNumber) == 0)
	return ~0ull;
    
    ppa = (((pa.clusterNumber & 0x0000ffffffffffffULL) << 16) |
	   ((pa.slotNumber & 0xffff) << 0));

    return ppa;
}

static INLINE PhysAddr unpack_physaddr_from_dirent(uint64_t ppa)
{
    PhysAddr pa;

    pa.slotNumber = (ppa & 0xffff);
    pa.clusterNumber = (ppa >> 16) & 0x0000ffffffffffffULL;
    pa.g = 0;

    return pa;
}

static INLINE LBN exponentiate(size_t x, size_t y)
{
    LBN ret = 1;

    while (y--) {
	ret *= x;
    }

    return ret;
}

extern fdbool wlfs_lookup_translation_node(WlfsImage *pImage, LBN logblock,
					   LogBlockType type,
					   PhysAddr *missing_node,
					   size_t *missing_node_level,
					   size_t *missing_node_index,
					   const PhysAddr *head,
					   size_t depth,
					   PhysAddr *parent);

extern wlfs_pool wlfs_image_pool;

#endif /* I_WLFS2_LOGICAL_H_ */
