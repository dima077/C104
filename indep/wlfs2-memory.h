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

#ifndef I_WLFS2_MEMORY_H_
#define I_WLFS2_MEMORY_H_

#include "wlfs-types.h"

typedef struct wlfs_pool_struct wlfs_pool;
typedef struct wlfs_slab_header_struct wlfs_slab_header;

struct wlfs_pool_struct {
    const char		*name;
    size_t		 elemsz;
    size_t		 elemalign;
    fdbool		 may_grow;
    fdbool		 shared;

    size_t		 elemslotsize;
    size_t		 headersize;
    wlfs_slab_header	*first_slab;
    size_t		 free_elems;
    size_t		 num_elems;
    wlfs_mutex		 mutex;
    wlfs_pool		*next_pool;
};

extern fdbool wlfs_memory_init(fdbool set_heap_limit,
			       size_t heap_limit);

extern void *wlfs_malloc(size_t sz);
extern void *wlfs_calloc(size_t nmemb, size_t sz);
extern void wlfs_free(void *mem);

#define wlfs_pool_init_for_type(p, n, t, pre, grow, shared) \
    wlfs_pool_init((p), (n), sizeof(t), WLFS_ALIGN_FOR_TYPE(t), pre, grow, shared)
extern fdbool wlfs_pool_init(wlfs_pool *pool, const char *name,
			     size_t elemsz, size_t elemalign,
			     size_t preallocate, fdbool may_grow,
			     fdbool shared);
extern void wlfs_pool_destroy(wlfs_pool *pool);
extern void *wlfs_pool_alloc(wlfs_pool *pool);
extern void wlfs_pool_free(wlfs_pool *pool, void *mem);

#endif /* I_WLFS2_MEMORY_H_ */
