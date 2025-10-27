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

#ifndef I_WLFS_PHYSICAL_H_
#define I_WLFS_PHYSICAL_H_

#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include "wlfs.h"
#include "wlfs-port.h"
#include "wlfs-types.h"
#include "flash_chip.h"
#include "wlfs2-blockset.h"

typedef struct PhysicalStorageStruct PhysicalStorage;

extern PhysicalStorage *phys_makephys(FlashDevice *flash,
				     LogBlockCount min_cluster_slots,
				     BlockSet bbm, BlockSet bcm);
extern void phys_freephys(PhysicalStorage *pPS);
extern void phys_setgenerations(PhysicalStorage *pPS,
				ClusterGeneration next_data_gen,
				ClusterGeneration next_dir_gen,
				ClusterGeneration next_erased_gen);

extern ssize_t phys_getSlotEntry(PhysicalStorage *psl, Cluster cluster,
				    Slot slot, const void **viewpayload,
				    LBN *viewmeta, LogBlockType *viewtype,
				    const void **view_cookie);
extern ssize_t phys_releaseSlotEntry(PhysicalStorage *psl, Cluster cluster,
				    Slot slot, const void *viewpayload,
				    LBN viewmeta, LogBlockType viewtype,
				    const void *view_cookie, fdbool cache_it);

extern Cluster phys_clustercount(const PhysicalStorage *pPS);
extern LogBlockCount phys_totalslotcount(const PhysicalStorage *pPS);
extern Slot phys_clusterslotcount(const PhysicalStorage *pPS) __attribute__((__pure__));

extern void phys_performbadblockscan(PhysicalStorage *pPS);
extern fdbool phys_slotiserased(PhysicalStorage *pPS, Cluster cluster, Slot slot);
extern fdbool phys_clusterforblock(PhysicalStorage *pPS, Block block,
				   Cluster *cluster);

extern LogBlockCount phys_formatcluster(PhysicalStorage *pPS, Cluster cluster,
					LogBlockCount spare_slots,
					Cluster spare_clusters,
					size_t logblocksize,
					ClusterType type,
					ImageGeneration imagegen,
					ClusterGeneration *newgen);
extern fdbool phys_readclusterheader(PhysicalStorage *pPS, Cluster cluster,
				     LogBlockCount *spare_slots,
				     Cluster *spare_clusters,
				     size_t *logblocksize,
				     ClusterType *type, ClusterGeneration *cg,
				     ImageGeneration *ig,
				     fdbool *stale_cluster);

extern fdbool phys_writeslot(PhysicalStorage *pPS, Cluster cluster, Slot slot,
			     const void *data, LBN blocknum, LogBlockType type);
extern fdbool phys_writeslot_delayed(PhysicalStorage *pPS, Cluster cluster,
				     Slot slot, const void *data, LBN blocknum,
				     LogBlockType type);
extern fdbool phys_flush_delayed_writes(PhysicalStorage *pPS);
extern fdbool phys_getSlotInfo(PhysicalStorage *pPS, Cluster cluster, Slot slot,
			     LBN *blocknum, LogBlockType *blocktype,
			     fdbool *allzero);
extern Block phys_lastnewbadblock(PhysicalStorage *pPS);

/* Trivial convenience wrappers */

static INLINE ClusterType phys_clustertype(PhysicalStorage *pPS, Cluster cluster)
{
    ClusterType ret;

    phys_readclusterheader(pPS, cluster, NULL, NULL, NULL, &ret, NULL, NULL, NULL);
    
    return ret;
}

static INLINE ClusterGeneration phys_clustergeneration(PhysicalStorage *pPS, Cluster cluster)
{
    ClusterGeneration ret;

    phys_readclusterheader(pPS, cluster, NULL, NULL, NULL, NULL, &ret, NULL, NULL);

    return ret;
}

#endif /* I_WLFS_PHYSICAL_H_ */
