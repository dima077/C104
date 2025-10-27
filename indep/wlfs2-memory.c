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
#include <string.h>
#include <limits.h>

#include "wlfs2-memory.h"

#ifndef WLFS2_SLAB_SIZE
#define WLFS2_SLAB_SIZE 16384
#endif

typedef struct wlfs_slab_elem_struct wlfs_slab_elem;

struct wlfs_slab_header_struct
{
    wlfs_pool *pool;
    wlfs_slab_header *next_slab;
    wlfs_slab_elem *first_free_elem;
    size_t color;
    size_t free_elems;
};

struct wlfs_slab_elem_struct
{
    wlfs_slab_header *slab;
    struct wlfs_slab_elem_struct *next_free_elem;
};

/* Reject any requests for memory before wlfs_memory_init() has been called by
 * starting up with a heap_limit of zero */
static fdbool heap_limit_set = true;
static size_t heap_limit     = 0;
static size_t heap_usage     = 0;
static wlfs_mutex heap_stats_lock;
static wlfs_mutex free_slabs_lock;
static wlfs_slab_header *free_slabs = NULL;
static unsigned color_counter       = 0;

static wlfs_mutex all_pools_lock;
static wlfs_pool *all_pools = NULL;

typedef fdbool (*memory_init_func)(void);

static wlfs_pool pool_malloc2048 = 
{
    "malloc_2048",
    2048,
    WLFS_MAXIMUM_ALIGNMENT,
    true,
    true,
};

static wlfs_pool pool_malloc8192 = 
{
    "malloc_8192",
    8192,
    WLFS_MAXIMUM_ALIGNMENT,
    true,
    true,
};

static wlfs_pool *malloc_pools[] = 
{
    &pool_malloc2048,
    &pool_malloc8192,
    NULL
};

#define ELEM_PAYLOAD(e) ((char *) (e) + ((e)->slab->pool->elemslotsize - (e)->slab->pool->elemsz))
#define PAYLOAD_ELEM(pool, payload) ((wlfs_slab_elem *) ((char *) (payload) - ((pool)->elemslotsize - (pool)->elemsz)))

extern fdbool wlfs_bs_initialize_memory(void);
extern fdbool wlfs_cl_initialize_memory(void);
extern fdbool wlfs_phys_initialize_memory(void);
extern fdbool wlfs_logical_initialize_memory(void);

static memory_init_func memory_init_functions[] = 
{
    wlfs_bs_initialize_memory,
    wlfs_cl_initialize_memory,
    wlfs_phys_initialize_memory,
    wlfs_logical_initialize_memory,
    NULL
};

static INLINE size_t roundup(size_t x, size_t align)
{
    if ((x % align) == 0)
        return x;

    return x + (align - (x % align));
}

static INLINE size_t objects_per_slab(const wlfs_pool *pool, const wlfs_slab_header *slab)
{
    return (WLFS2_SLAB_SIZE - pool->headersize - slab->color) / (pool->elemslotsize);
}

static INLINE void DEBUG_fill_mem(void *dst, size_t len, const void *pat, size_t plen)
{

#ifdef WLFS2_MEMORY_DEBUG

    uint8_t *dst8       = dst;
    const uint8_t *pat8 = pat;
    size_t i;

    for (i = 0; i < len; i++)
        dst8[i] = pat8[i % plen];

#endif

}

static INLINE fdbool DEBUG_check_mem(const void *dst, size_t len, const void *pat, size_t plen)
{

#ifdef WLFS2_MEMORY_DEBUG

    const uint8_t *dst8 = dst;
    const uint8_t *pat8 = pat;
    size_t i;

    for (i = 0; i < len; i++)
    {
        if (dst8[i] != pat8[i % plen])
            return false;
    }

#endif

    return true;
}

static wlfs_slab_header *wlfs_get_a_slab(wlfs_pool *pool)
{
    wlfs_slab_header *slab = NULL;
    size_t offset;
    size_t stride;

    wlfs_mutex_acquire(&free_slabs_lock);

    if (free_slabs)
    {
        slab       = free_slabs;
        free_slabs = slab->next_slab;
        wlfs_mutex_release(&free_slabs_lock);
    }
    else
    {
        wlfs_mutex_release(&free_slabs_lock);

        wlfs_mutex_acquire(&heap_stats_lock);

        if (heap_limit_set)
        {
            if (heap_usage + WLFS2_SLAB_SIZE >= heap_limit)
                goto heap_fail;
        }

        slab = calloc(1, WLFS2_SLAB_SIZE);

        if (!slab)
            goto heap_fail;
        else
            heap_usage += WLFS2_SLAB_SIZE;

        wlfs_mutex_release(&heap_stats_lock);
    }

    /* Format the slab. I intentionally fail to lock on the increment of the
     * global color_counter, since any value it can hold is valid and it is not
     * strictly necessary that it increment or change value at all. */
    slab->pool            = pool;
    slab->color           = (color_counter++ % 8) * sz_max(pool->elemalign, WLFS_ALIGN_FOR_TYPE(wlfs_slab_elem));
    slab->first_free_elem = NULL;
    slab->free_elems      = 0;

    stride = pool->elemslotsize;

    for (offset = slab->color + pool->headersize; offset + stride <= WLFS2_SLAB_SIZE; offset += stride)
    {
        wlfs_slab_elem *elem = (wlfs_slab_elem *) (((char *) slab) + offset);

        elem->slab = slab;

        DEBUG_fill_mem(ELEM_PAYLOAD(elem) + sizeof(void *), pool->elemsz - sizeof(void *), "\xde\xad\xbe\xef", 4);

        if (!slab->first_free_elem)
            slab->first_free_elem = (wlfs_slab_elem *) (((char *) slab) + offset);

        if (offset + 2 * stride > WLFS2_SLAB_SIZE)
            elem->next_free_elem = NULL;
        else
            elem->next_free_elem = (wlfs_slab_elem *) (((char *) slab) + offset + stride);

        slab->free_elems++;
    }

    WlfsAssert(slab->free_elems == objects_per_slab(pool, slab));
    WlfsAssert(slab->first_free_elem != NULL);

    return slab;

heap_fail:
    wlfs_mutex_release(&heap_stats_lock);

    return NULL;
}

static void wlfs_return_a_slab(wlfs_pool *pool, wlfs_slab_header *slab)
{
    pool->free_elems -= slab->free_elems;
    pool->num_elems -= objects_per_slab(pool, slab);

    wlfs_mutex_acquire(&free_slabs_lock);
    slab->next_slab = free_slabs;
    free_slabs      = slab;
    wlfs_mutex_release(&free_slabs_lock);
}

static fdbool wlfs_pool_init_internal(wlfs_pool *pool, size_t preallocate)
{
    pool->first_slab = NULL;
    pool->free_elems = 0;
    pool->num_elems  = 0;

    pool->elemslotsize = pool->elemsz + roundup(offsetof(wlfs_slab_elem, next_free_elem), pool->elemalign);
    pool->headersize   = roundup(sizeof(wlfs_slab_header), pool->elemalign);
    pool->headersize   = roundup(pool->headersize, WLFS_ALIGN_FOR_TYPE(wlfs_slab_elem));

    while (pool->free_elems < preallocate)
    {
        wlfs_slab_header *slab;

        slab = wlfs_get_a_slab(pool);

        if (!slab)
            /* We tried to preallocate everything, but we failed. */
            break;
        slab->next_slab  = pool->first_slab;
        pool->first_slab = slab;
        pool->free_elems += slab->free_elems;
        pool->num_elems += slab->free_elems;
    }

    if (pool->free_elems < preallocate)
    {
        /* We failed preallocation. Free any slabs we allocated. */

        while (pool->first_slab)
        {
            wlfs_slab_header *slab = pool->first_slab;

            pool->first_slab = slab->next_slab;

            wlfs_return_a_slab(pool, slab);
        }

        return false;
    }

    if (pool->shared)
        pool->mutex = wlfs_mutex_create();

    wlfs_mutex_acquire(&all_pools_lock);

    pool->next_pool = all_pools;
    all_pools       = pool;

    wlfs_mutex_release(&all_pools_lock);

    return true;
}

fdbool wlfs_memory_init(fdbool set_heap_limit, size_t the_heap_limit)
{
    wlfs_pool **which_malloc_pool;
    memory_init_func *f;

    heap_limit_set = set_heap_limit;

    if (set_heap_limit)
        heap_limit = the_heap_limit;

    heap_stats_lock = wlfs_mutex_create();
    free_slabs_lock = wlfs_mutex_create();
    all_pools_lock  = wlfs_mutex_create();

    for (which_malloc_pool = malloc_pools; *which_malloc_pool; which_malloc_pool++)
        wlfs_pool_init_internal(*which_malloc_pool, 0);

    for (f = memory_init_functions; *f; f++)
    {
        if (!(*f)())
            return false;
    }

    return true;
}

struct malloc_header_struct
{
    size_t size;
    size_t pool_size;
    fdbool from_malloc : 1;
};

void *wlfs_malloc(size_t sz)
{
    void *ret = NULL;
    struct malloc_header_struct *hdr;
    char *tmp;
    wlfs_pool **which;
    const size_t header_size = roundup(sizeof(*hdr), WLFS_MAXIMUM_ALIGNMENT);

    for (which = malloc_pools; !ret && *which; which++)
    {
        if ((*which)->elemsz < (sz + header_size))
            continue;

        ret = wlfs_pool_alloc(*which);

        if (ret)
            break;
    }

    if (!ret)
    {
        wlfs_mutex_acquire(&heap_stats_lock);

        if (heap_limit_set)
        {
            if (heap_usage + sz >= heap_limit)
                goto heap_fail;
        }

        ret = malloc(sz + header_size);

        if (!ret)
            goto heap_fail;

        heap_usage += sz;
        wlfs_mutex_release(&heap_stats_lock);
    }

    WlfsAssert(sizeof(*hdr) <= header_size);

    hdr       = ret;
    hdr->size = sz;

    if (*which)
        hdr->pool_size = (*which)->elemsz;

    hdr->from_malloc = !(*which);

    /* Use a temporary char * so that pointer arithmetic is well-defined. */
    tmp = ret;
    tmp += header_size;
    ret = tmp;

    return ret;

heap_fail:
    wlfs_mutex_release(&heap_stats_lock);

    return NULL;
}

void *wlfs_calloc(size_t nmemb, size_t sz)
{
    void *ret;

    ret = wlfs_malloc(nmemb * sz);

    if (ret)
        memset(ret, 0, sz * nmemb);

    return ret;
}

void wlfs_free(void *mem)
{
    char *tmp = mem;
    struct malloc_header_struct *hdr;
    const size_t header_size = roundup(sizeof(*hdr), WLFS_MAXIMUM_ALIGNMENT);
    wlfs_pool **which;

    hdr = (struct malloc_header_struct *) (tmp - header_size);

    if (hdr->from_malloc)
    {
        wlfs_mutex_acquire(&heap_stats_lock);
        heap_usage -= hdr->size;
        free(hdr);
        wlfs_mutex_release(&heap_stats_lock);

        return;
    }

    for (which = malloc_pools; *which && (*which)->elemsz != hdr->pool_size; which++)
        ;

    WlfsAssert(*which != NULL);

    wlfs_pool_free(*which, hdr);
}

fdbool wlfs_pool_init(wlfs_pool *pool, const char *name, size_t elemsz, size_t elemalign, size_t preallocate, fdbool may_grow, fdbool shared)
{
    pool->name      = name;
    pool->elemsz    = elemsz;
    pool->elemalign = elemalign;
    pool->may_grow  = may_grow;
    pool->shared    = shared;

    if (preallocate == 0 && !may_grow)
        wlfs_dbprintf("Useless pool creation for empty pool \"%s\" which may not grow\n", name);

    return wlfs_pool_init_internal(pool, preallocate);
}

void wlfs_pool_destroy(wlfs_pool *pool)
{
    wlfs_slab_header *slab;

    /* Destroying a shared pool is never allowed. */
    WlfsAssert(!pool->shared);

    for (slab = pool->first_slab; slab && slab->next_slab; slab = slab->next_slab)
    {
        /* Assert that everything was free'd before the pool was destroyed. */
        WlfsAssert(slab->free_elems == objects_per_slab(pool, slab));
    }

    WlfsAssert(pool->free_elems == pool->num_elems);

    if (slab)
    {
        WlfsAssert(slab->free_elems == objects_per_slab(pool, slab));

        wlfs_mutex_acquire(&free_slabs_lock);

        /* Place the whole slab list onto the free list en masse */
        slab->next_slab = free_slabs;
        free_slabs      = pool->first_slab;

        wlfs_mutex_release(&free_slabs_lock);
    }

    pool->first_slab = NULL;

    wlfs_mutex_acquire(&all_pools_lock);

    {
        wlfs_pool **pp;
        wlfs_pool *p;

        WlfsAssert(all_pools != NULL);

        for (pp = &all_pools, p = all_pools; p->next_pool; p = p->next_pool)
        {
            if (p == pool)
                break;

            pp = &p->next_pool;
        }

        WlfsAssert(p == pool);
        *pp = pool->next_pool;
    }

    wlfs_mutex_release(&all_pools_lock);
}

void *wlfs_pool_alloc(wlfs_pool *pool)
{
    wlfs_slab_header *slab;
    wlfs_slab_elem *elem;

    if (pool->shared)
        wlfs_mutex_acquire(&pool->mutex);

    /* Find a slab with free elements */
    for (slab = pool->first_slab; slab && !slab->first_free_elem; slab = slab->next_slab)
        ;

    if (!slab)
    {
        if (!pool->may_grow)
            goto fail;

        slab = wlfs_get_a_slab(pool);

        if (!slab)
            goto fail;

        slab->next_slab  = pool->first_slab;
        pool->first_slab = slab;
        pool->free_elems += slab->free_elems;
        pool->num_elems += slab->free_elems;
    }

    WlfsAssert(slab != NULL);
    WlfsAssert(slab->first_free_elem != NULL);

    elem                  = slab->first_free_elem;
    slab->first_free_elem = elem->next_free_elem;
    slab->free_elems--;
    pool->free_elems--;

    if (pool->shared)
        wlfs_mutex_release(&pool->mutex);

    WlfsAssert(DEBUG_check_mem(ELEM_PAYLOAD(elem) + sizeof(void *), pool->elemsz - sizeof(void *), "\xde\xad\xbe\xef", 4));
    DEBUG_fill_mem(ELEM_PAYLOAD(elem) + sizeof(void *), pool->elemsz - sizeof(void *), "", 1);

    /* Ensure returned object is zeroed */
    memset(&elem->next_free_elem, 0, sizeof(elem->next_free_elem));

    return ELEM_PAYLOAD(elem);

fail:
    if (pool->shared)
        wlfs_mutex_release(&pool->mutex);

    return false;
}

void wlfs_pool_free(wlfs_pool *pool, void *mem)
{
    wlfs_slab_elem *elem = PAYLOAD_ELEM(pool, mem);
    wlfs_slab_header *slab;

    slab = elem->slab;
    WlfsAssert(slab != NULL);

    DEBUG_fill_mem(mem, pool->elemsz, "\xde\xad\xbe\xef", 4);

    if (pool->shared)
        wlfs_mutex_acquire(&pool->mutex);

    elem->next_free_elem  = slab->first_free_elem;
    slab->first_free_elem = elem;
    slab->free_elems++;
    pool->free_elems++;

    if (pool->shared)
        wlfs_mutex_release(&pool->mutex);
}

