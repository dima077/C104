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

#ifndef I_WLFS2_CLUSTERLIST_H_
#define I_WLFS2_CLUSTERLIST_H_

#include <stdlib.h>
#include <stdint.h>

#include "wlfs-types.h"

typedef struct ClusterListStruct {
    struct CListChunkStruct *head;
    struct CListChunkStruct *tail;
    
    Cluster entries;
    Cluster chunks;
} ClusterList;

#define CL_INIT	{ 0 }

extern fdbool cl_add(ClusterList *cl, Cluster c, ClusterGeneration g);
extern Cluster cl_count(const ClusterList *cl) __attribute__((__pure__));
extern fdbool cl_findnewest(ClusterList *cl, Cluster *c, ClusterGeneration *g);
extern fdbool cl_findoldest(ClusterList *cl, Cluster *c, ClusterGeneration *g);
extern fdbool cl_find(ClusterList *cl, ClusterGeneration g, Cluster *c);
extern fdbool cl_findnext(ClusterList *cl, ClusterGeneration g,
			  Cluster *nc, Cluster *ng);
extern fdbool cl_findprev(ClusterList *cl, ClusterGeneration g,
			  Cluster *pc, Cluster *pg);
extern void cl_free(ClusterList *cl);
extern fdbool cl_remove(ClusterList *cl, ClusterGeneration g);
extern fdbool cl_subtractlist(ClusterList *from, ClusterList *sub);
extern fdbool cl_addlist(ClusterList *to, ClusterList *add);

extern fdbool cl_test(int vigor);

#endif /* I_WLFS2_CLUSTERLIST_H_ */
